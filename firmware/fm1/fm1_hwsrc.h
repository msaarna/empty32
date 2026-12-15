/* FM-1 hardware sample-rate converter (JL_SRC at 0x14300) for stereo
 * 32,000 Hz -> 44,117.647 Hz (exact 272 -> 375 ratio, 24-tap hardware filter),
 * with a bounded 2 ms timeout and automatic fixed-point software linear-interp
 * fallback so firmware can never hang if JL_SRC is unclocked.
 *
 * Pipelined asynchronously with ALNK0 DMA halves: the ISR harvests the output
 * produced during the previous half (~0 cycles wait), pulls fresh 32 kHz input
 * from la_out_read(), kicks off JL_SRC for the next half, and returns.
 */
#ifndef FM1_HWSRC_H
#define FM1_HWSRC_H

#include <stdint.h>
#include <string.h>
#include "fm1_time.h"

#define JL_SRC_BASE     0x14300u
#define JL_SRC_CON0     (*(volatile uint32_t *)(JL_SRC_BASE + 0x00u))
#define JL_SRC_CON1     (*(volatile uint32_t *)(JL_SRC_BASE + 0x04u))
#define JL_SRC_CON2     (*(volatile uint32_t *)(JL_SRC_BASE + 0x08u))
#define JL_SRC_CON3     (*(volatile uint32_t *)(JL_SRC_BASE + 0x0Cu))
#define JL_SRC_IDAT_ADR (*(volatile uint32_t *)(JL_SRC_BASE + 0x10u))
#define JL_SRC_IDAT_LEN (*(volatile uint32_t *)(JL_SRC_BASE + 0x14u))
#define JL_SRC_ODAT_ADR (*(volatile uint32_t *)(JL_SRC_BASE + 0x18u))
#define JL_SRC_ODAT_LEN (*(volatile uint32_t *)(JL_SRC_BASE + 0x1Cu))
#define JL_SRC_FLTB_ADR (*(volatile uint32_t *)(JL_SRC_BASE + 0x20u))

#define JL_SRC_IN_RATE  272u
#define JL_SRC_OUT_RATE 375u
#define JL_SRC_STEP_Q16 47536u   /* round(272 * 65536 / 375) */

typedef struct {
    int16_t        fltb[2u * 24u] __attribute__((aligned(4)));  /* 24-tap x 2 ch history */
    const int16_t *pending_in;
    int16_t       *pending_out;
    uint32_t       pending_in_n;
    uint32_t       pending_out_n;
    uint32_t       sw_phase_q16;
    int16_t        sw_prev[2];
    uint32_t       runs;
    uint32_t       short_outs;
    uint8_t        busy;
    uint8_t        sw_fallback;
} fm1_hwsrc_t;

static inline void fm1_hwsrc_init(fm1_hwsrc_t *s)
{
    memset(s, 0, sizeof *s);
    JL_SRC_CON0 = 0x41u;                                  /* clear done, stereo (ch-1 = 1), phase=0, off=0 */
    JL_SRC_CON1 = (JL_SRC_OUT_RATE << 16) | JL_SRC_IN_RATE;
    JL_SRC_CON2 = (1u << 16) | 2u;                        /* interleaved stereo in:  ch_step=1, smp_step=2 */
    JL_SRC_CON3 = (1u << 16) | 2u;                        /* interleaved stereo out: ch_step=1, smp_step=2 */
    JL_SRC_FLTB_ADR = (uint32_t)(uintptr_t)s->fltb;
}

static inline void fm1_hwsrc_sw_run(fm1_hwsrc_t *s, uint32_t *ileft, uint32_t *oleft)
{
    const int16_t *in = s->pending_in;
    int16_t *out = s->pending_out;
    uint32_t in_n = s->pending_in_n;
    uint32_t out_n = s->pending_out_n;
    uint32_t ph = s->sw_phase_q16;
    int32_t pl = s->sw_prev[0], pr = s->sw_prev[1];
    uint32_t ii = 0, oi = 0;

    while (oi < out_n) {
        while (ph >= 65536u) {
            if (ii >= in_n) goto done;
            pl = in[2u * ii];
            pr = in[2u * ii + 1u];
            ii++;
            ph -= 65536u;
        }
        if (ii >= in_n) break;
        int32_t nl = in[2u * ii];
        int32_t nr = in[2u * ii + 1u];
        int32_t f = (int32_t)(ph >> 1);                   /* Q15 fraction */
        out[2u * oi]      = (int16_t)(pl + (((nl - pl) * f) >> 15));
        out[2u * oi + 1u] = (int16_t)(pr + (((nr - pr) * f) >> 15));
        oi++;
        ph += JL_SRC_STEP_Q16;
    }
done:
    s->sw_phase_q16 = ph;
    s->sw_prev[0] = (int16_t)pl;
    s->sw_prev[1] = (int16_t)pr;
    if (ileft) *ileft = in_n - ii;
    if (oleft) *oleft = out_n - oi;
}

static inline void fm1_hwsrc_start(fm1_hwsrc_t *s, const int16_t *in_stereo, uint32_t in_frames,
                                   int16_t *out_stereo, uint32_t out_frames)
{
    s->pending_in    = in_stereo;
    s->pending_out   = out_stereo;
    s->pending_in_n  = in_frames;
    s->pending_out_n = out_frames;
    s->busy = 1;
    s->runs++;
    if (s->sw_fallback)
        return;
    uint32_t keep = JL_SRC_CON0 & ((0x1FFFFu << 8) | (31u << 26));
    JL_SRC_IDAT_ADR = (uint32_t)(uintptr_t)in_stereo;
    JL_SRC_IDAT_LEN = in_frames;
    JL_SRC_ODAT_ADR = (uint32_t)(uintptr_t)out_stereo;
    JL_SRC_ODAT_LEN = out_frames;
    __asm__ volatile("csync" ::: "memory");
    JL_SRC_CON0 = keep | 1u | 0x40u | 0x08u;              /* stereo + clear done + start */
}

static inline void fm1_hwsrc_finish(fm1_hwsrc_t *s, uint32_t *ileft, uint32_t *oleft)
{
    if (!s->busy) {
        if (ileft) *ileft = 0;
        if (oleft) *oleft = 0;
        return;
    }
    if (!s->sw_fallback) {
        uint32_t t0 = fm1_ticks();
        while (!(JL_SRC_CON0 & 0x80u)) {
            if ((uint32_t)(fm1_ticks() - t0) > 2000u * FM1_TICKS_PER_US) {
                s->sw_fallback = 1;
                break;
            }
        }
    }
    if (s->sw_fallback) {
        fm1_hwsrc_sw_run(s, ileft, oleft);
        s->busy = 0;
        return;
    }
    __asm__ volatile("csync" ::: "memory");
    if (ileft) *ileft = JL_SRC_IDAT_LEN;
    if (oleft) *oleft = JL_SRC_ODAT_LEN;
    uint32_t keep = JL_SRC_CON0 & ((0x1FFFFu << 8) | (31u << 26));
    JL_SRC_CON0 = keep | 1u | 0x40u;                      /* clear done, keep phase & offset */
    s->busy = 0;
}

#endif
