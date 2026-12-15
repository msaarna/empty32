/* EMPTY-32 SysEx-controlled real-hardware performance telemetry capture.
 *
 * Non-commercial SysEx protocol (Mfg ID 0x7D, tag "E2" = 0x45 0x32):
 *   Host -> Device:
 *     F0 7D 45 32 01 [per_lo7 per_hi7] F7    START capture (14-bit period_ms, default 200)
 *     F0 7D 45 32 02 F7                      STOP capture & dump HDR + REC* + END
 *     F0 7D 45 32 03 F7                      PING (reply immediately with live HDR)
 *     F0 7D 45 32 04 <ui_mode> [lat] F7      SET mode (0=MT,1=GM,2=AUTO) & optional latency
 *
 *   Device -> Host (all bytes between F0..F7 strictly 7-bit):
 *     F0 7D 45 32 41 <for_cmd> <lo7> <hi7> F7       ACK
 *     F0 7D 45 32 42 <pack7(fm1_bench_hdr_t)> F7    Session header (64 raw bytes)
 *     F0 7D 45 32 43 <pack7(idx_u16 + recs[])> F7   Record chunk (up to 6 x 24 B)
 *     F0 7D 45 32 44 <pack7(n_recs_u16 + crc16)> F7 Dump end + CRC-16/XMODEM
 *
 * Zero heap, zero floats, zero 64-bit divisions. Capture buffer uses 12 KiB SRAM.
 */
#ifndef FM1_BENCH_H
#define FM1_BENCH_H

#include <stdint.h>
#include <string.h>

#define FM1_BENCH_VER      1u
#define FM1_BENCH_MAX_RECS 200u
#define FM1_BENCH_CHUNK    7u       /* 2 + 7*20 = 142 B -> 163 7-bit -> 57 USB pkts (< SXQ=64) */

/* Flag bits in fm1_bench_hdr_t.flags */
enum {
    BENCH_HF_OVERFLOW = 1u << 0,
    BENCH_HF_CLK_STK  = 1u << 1,
    BENCH_HF_CPU1_ON  = 1u << 2,
    BENCH_HF_SW_SRC   = 1u << 3,
    BENCH_HF_LAT_PLAY = 1u << 4,
    BENCH_HF_MODE_GM  = 1u << 5,
    BENCH_HF_BANK_OK  = 1u << 6,
    BENCH_HF_FLASH_OK = 1u << 7
};

/* Flag bits in fm1_bench_rec_t.flags */
enum {
    BENCH_RF_CPU1_ON   = 1u << 0,
    BENCH_RF_SW_SRC    = 1u << 1,
    BENCH_RF_LATE_HALF = 1u << 2,
    BENCH_RF_THROTTLED = 1u << 3,
    BENCH_RF_MODE_GM   = 1u << 4,
    BENCH_RF_SX_DROP   = 1u << 5,
    BENCH_RF_SRC_SHORT = 1u << 6,
    BENCH_RF_MIDI_OVF  = 1u << 7
};

typedef struct {
    uint16_t ver;
    uint16_t period_ms;
    uint16_t n_records;
    uint16_t flags;
    uint32_t duration_ms;
    uint32_t clk_sys;
    uint32_t clk_pll1_0;
    uint32_t cpu1_jobs;
    uint16_t cpu1_gave_up;
    uint16_t cpu1_rejected;
    uint32_t total_blocks;
    uint32_t total_halves;
    uint32_t total_underruns;
    uint32_t late_halves;
    uint32_t src_short_outs;
    uint32_t max_isr_us;
    uint32_t usb_midi_ev;
    uint32_t usb_sysex_ev;
    uint16_t sx_drops;
    uint16_t midi_ovfs;
    uint16_t out_gain_mt;
    uint16_t out_gain_gm;
} fm1_bench_hdr_t;

typedef struct {
    uint32_t t_ms;
    uint16_t cpu_x10;       /* render_sum_us / (blocks * 10), i.e. 0.1% CPU units */
    uint16_t render_max_us;
    uint16_t midi_max_us;
    uint16_t ui_max_us;
    uint16_t min_fill;
    uint8_t  underruns;
    uint8_t  max_partials;
    uint8_t  max_qx;
    uint8_t  peak_hi;       /* 128 = 0 dBFS (2^23), 96 = -2.5 dBFS knee, 255 = >= +6 dBFS */
    uint8_t  lim_pct;       /* 0..100 % of samples hitting soft limiter in this window */
    uint8_t  flags;
} fm1_bench_rec_t;

typedef char bench_hdr_size_ok[sizeof(fm1_bench_hdr_t) == 68u ? 1 : -1];
typedef char bench_rec_size_ok[sizeof(fm1_bench_rec_t) == 20u ? 1 : -1];

extern uint32_t la_qx_readers_used(void);

static struct {
    uint8_t  active;
    uint8_t  overflow;
    uint16_t period_ms;
    uint16_t n_recs;
    uint32_t start_ms;
    uint32_t win_start_ms;
    /* Baseline counters at session start */
    uint32_t base_blocks, base_halves, base_underruns, base_late_halves;
    uint32_t base_src_short, base_usb_ev, base_usb_sx, base_sx_drops, base_midi_ovf;
    uint32_t base_cpu1_jobs, base_cpu1_rej;
    uint32_t sess_max_isr_us;
    /* Baseline counters at current window start */
    uint32_t w_base_underruns, w_base_late, w_base_sx_drops, w_base_src_short, w_base_midi_ovf;
    /* Current window accumulators */
    uint32_t w_render_sum_us;
    uint16_t w_blocks;
    uint16_t w_render_max_us;
    uint16_t w_midi_max_us;
    uint16_t w_ui_max_us;
    uint16_t w_min_fill;
    uint8_t  w_max_partials;
    uint8_t  w_max_qx;
    uint8_t  w_throttled;
    /* ISR-updated audio level / limiter counters (reset per window under cli) */
    volatile uint32_t isr_peak_pre;
    volatile uint32_t isr_lim_hits;
    volatile uint32_t isr_lim_tot;
    volatile uint32_t isr_max_us;
    /* Stored periodic records (12 KiB) */
    fm1_bench_rec_t recs[FM1_BENCH_MAX_RECS];
} g_bench;

static uint8_t g_bench_raw[2u + FM1_BENCH_CHUNK * sizeof(fm1_bench_rec_t)];
static uint8_t g_bench_wire[8u + 180u];

/* Hooks implemented in main.c */
static void fm1_bench_apply_mode(uint8_t ui_mode, uint8_t latency_opt);
static void fm1_bench_fill_hdr(fm1_bench_hdr_t *h, uint32_t now_ms);
static void fm1_bench_read_live(uint32_t *underruns, uint32_t *fill, uint32_t *late,
                                uint32_t *sx_drops, uint32_t *src_short, uint32_t *midi_ovf,
                                uint8_t *flags_out);

static void bench_tx_wait_idle(void)
{
    uint32_t t0 = ota_now_ms();
    while (so_w != so_r) {
        fm1_wdt_feed();
        if (!*(volatile uint8_t *)&usb.config || ota_now_ms() - t0 > 200u)
            break;
    }
}

static __attribute__((noinline)) void bench_send_packed(uint8_t cmd, const void *raw, uint32_t raw_len)
{
    uint32_t w = 0;
    g_bench_wire[w++] = 0xF0u;
    g_bench_wire[w++] = 0x7Du;
    g_bench_wire[w++] = 0x45u;
    g_bench_wire[w++] = 0x32u;
    g_bench_wire[w++] = (uint8_t)(cmd & 0x7Fu);
    if (raw_len)
        w += ota_pack7((const uint8_t *)raw, raw_len, g_bench_wire + w);
    g_bench_wire[w++] = 0xF7u;
    ota_wire_send(g_bench_wire, w);
    bench_tx_wait_idle();
}

static void bench_send_ack(uint8_t for_cmd, uint16_t val)
{
    uint8_t pkt[9] = {
        0xF0u, 0x7Du, 0x45u, 0x32u, 0x41u,
        (uint8_t)(for_cmd & 0x7Fu),
        (uint8_t)(val & 0x7Fu),
        (uint8_t)((val >> 7) & 0x7Fu),
        0xF7u
    };
    ota_wire_send(pkt, sizeof pkt);
    bench_tx_wait_idle();
}

static __attribute__((noinline)) void bench_reset_window(uint32_t now_ms)
{
    uint32_t ur, fill, late, sxd, shrt, movf;
    uint8_t fl;
    fm1_bench_read_live(&ur, &fill, &late, &sxd, &shrt, &movf, &fl);
    (void)fl;
    g_bench.win_start_ms     = now_ms;
    g_bench.w_base_underruns = ur;
    g_bench.w_base_late      = late;
    g_bench.w_base_sx_drops  = sxd;
    g_bench.w_base_src_short = shrt;
    g_bench.w_base_midi_ovf  = movf;
    g_bench.w_render_sum_us  = 0;
    g_bench.w_blocks         = 0;
    g_bench.w_render_max_us  = 0;
    g_bench.w_midi_max_us    = 0;
    g_bench.w_ui_max_us      = 0;
    g_bench.w_min_fill       = (uint16_t)(fill > 65535u ? 65535u : fill);
    g_bench.w_max_partials   = 0;
    g_bench.w_max_qx         = 0;
    g_bench.w_throttled      = 0;

    uint32_t f = irq_save();
    g_bench.isr_peak_pre = 0;
    g_bench.isr_lim_hits = 0;
    g_bench.isr_lim_tot  = 0;
    irq_restore(f);
}

static __attribute__((noinline)) void bench_flush_window(uint32_t now_ms)
{
    uint32_t ur, fill, late, sxd, shrt, movf;
    uint8_t fl = 0;
    fm1_bench_read_live(&ur, &fill, &late, &sxd, &shrt, &movf, &fl);

    uint32_t f = irq_save();
    uint32_t pk = g_bench.isr_peak_pre;
    uint32_t lh = g_bench.isr_lim_hits;
    uint32_t lt = g_bench.isr_lim_tot;
    g_bench.isr_peak_pre = 0;
    g_bench.isr_lim_hits = 0;
    g_bench.isr_lim_tot  = 0;
    irq_restore(f);

    if (g_bench.n_recs >= FM1_BENCH_MAX_RECS) {
        g_bench.overflow = 1;
    } else {
        fm1_bench_rec_t *r = &g_bench.recs[g_bench.n_recs++];
        uint32_t dur = ur - g_bench.w_base_underruns;
        uint32_t p_scaled = pk >> 16;               /* 2^23 (0 dBFS) -> 128; 2^24 (+6 dBFS) -> 256 */
        if (p_scaled > 255u) p_scaled = 255u;
        uint32_t lpct = lt ? ((lh * 100u + (lt >> 1)) / lt) : 0u;
        if (lpct > 100u) lpct = 100u;

        if (late > g_bench.w_base_late)      fl |= BENCH_RF_LATE_HALF;
        if (g_bench.w_throttled)             fl |= BENCH_RF_THROTTLED;
        if (sxd  > g_bench.w_base_sx_drops)  fl |= BENCH_RF_SX_DROP;
        if (shrt > g_bench.w_base_src_short) fl |= BENCH_RF_SRC_SHORT;
        if (movf > g_bench.w_base_midi_ovf)  fl |= BENCH_RF_MIDI_OVF;

        /* 1 block = 1000 us budget, so render_sum_us / blocks is exact 0.1% CPU units (0..1000 = 0.0..100.0%). */
        uint32_t cx10 = g_bench.w_blocks ? (g_bench.w_render_sum_us / g_bench.w_blocks) : 0u;
        if (cx10 > 65535u) cx10 = 65535u;
        r->t_ms          = now_ms - g_bench.start_ms;
        r->cpu_x10       = (uint16_t)cx10;
        r->render_max_us = g_bench.w_render_max_us;
        r->midi_max_us   = g_bench.w_midi_max_us;
        r->ui_max_us     = g_bench.w_ui_max_us;
        r->min_fill      = g_bench.w_min_fill;
        r->underruns     = (uint8_t)(dur > 255u ? 255u : dur);
        r->max_partials  = g_bench.w_max_partials;
        r->max_qx        = g_bench.w_max_qx;
        r->peak_hi       = (uint8_t)p_scaled;
        r->lim_pct       = (uint8_t)lpct;
        r->flags         = fl;
    }

    bench_reset_window(now_ms);
}

static inline void fm1_bench_note_render(uint32_t us, uint32_t fill, uint32_t partials, uint32_t qx, int throttled)
{
    if (!g_bench.active) return;
    g_bench.w_render_sum_us += us;
    if (g_bench.w_blocks < 65535u) g_bench.w_blocks++;
    if (us > g_bench.w_render_max_us) g_bench.w_render_max_us = (uint16_t)(us > 65535u ? 65535u : us);
    if (fill < g_bench.w_min_fill) g_bench.w_min_fill = (uint16_t)fill;
    if (partials > g_bench.w_max_partials) g_bench.w_max_partials = (uint8_t)(partials > 255u ? 255u : partials);
    if (qx > g_bench.w_max_qx) g_bench.w_max_qx = (uint8_t)(qx > 255u ? 255u : qx);
    if (throttled) g_bench.w_throttled = 1;
}

static inline void fm1_bench_note_midi(uint32_t us)
{
    if (!g_bench.active) return;
    if (us > g_bench.w_midi_max_us) g_bench.w_midi_max_us = (uint16_t)(us > 65535u ? 65535u : us);
}

static inline void fm1_bench_note_ui(uint32_t us)
{
    if (!g_bench.active) return;
    if (us > g_bench.w_ui_max_us) g_bench.w_ui_max_us = (uint16_t)(us > 65535u ? 65535u : us);
}

static inline void fm1_bench_tick(uint32_t now_ms)
{
    if (!g_bench.active) return;
    if (now_ms - g_bench.win_start_ms >= (uint32_t)g_bench.period_ms)
        bench_flush_window(now_ms);
}

static __attribute__((noinline)) void fm1_bench_dump(uint32_t now_ms)
{
    fm1_bench_hdr_t hdr;
    fm1_bench_fill_hdr(&hdr, now_ms);
    uint32_t crc = ota_crc16((const uint8_t *)&hdr, sizeof hdr, 0u);
    bench_send_packed(0x42u, &hdr, sizeof hdr);
    fm1_delay_ms(6);

    uint32_t idx = 0;
    while (idx < g_bench.n_recs) {
        uint32_t cnt = g_bench.n_recs - idx;
        if (cnt > FM1_BENCH_CHUNK) cnt = FM1_BENCH_CHUNK;
        g_bench_raw[0] = (uint8_t)(idx & 0xFFu);
        g_bench_raw[1] = (uint8_t)((idx >> 8) & 0xFFu);
        uint32_t bytes = cnt * sizeof(fm1_bench_rec_t);
        memcpy(g_bench_raw + 2u, &g_bench.recs[idx], bytes);
        crc = ota_crc16(g_bench_raw + 2u, bytes, crc);
        bench_send_packed(0x43u, g_bench_raw, 2u + bytes);
        fm1_wdt_feed();
        fm1_delay_ms(6);
        idx += cnt;
    }

    uint8_t end_raw[4] = {
        (uint8_t)(g_bench.n_recs & 0xFFu),
        (uint8_t)((g_bench.n_recs >> 8) & 0xFFu),
        (uint8_t)(crc & 0xFFu),
        (uint8_t)((crc >> 8) & 0xFFu)
    };
    bench_send_packed(0x44u, end_raw, sizeof end_raw);
}

static __attribute__((noinline)) void fm1_bench_handle_sysex(const uint8_t *msg, uint32_t len, uint32_t now_ms)
{
    if (len < 6u || msg[0] != 0xF0u || msg[1] != 0x7Du || msg[2] != 0x45u || msg[3] != 0x32u)
        return;
    uint8_t cmd = msg[4];
    if (cmd == 0x01u) {
        /* START capture */
        uint32_t per = 200u;
        if (len >= 8u)
            per = (uint32_t)(msg[5] & 0x7Fu) | ((uint32_t)(msg[6] & 0x7Fu) << 7);
        if (per < 20u) per = 20u;
        if (per > 2000u) per = 2000u;
        g_bench.active      = 0;
        g_bench.overflow    = 0;
        g_bench.period_ms   = (uint16_t)per;
        g_bench.n_recs      = 0;
        g_bench.start_ms    = now_ms;
        {
            uint32_t f = irq_save();
            g_bench.isr_max_us = 0;
            irq_restore(f);
        }
        /* Capture session baseline via fill_hdr helper */
        fm1_bench_hdr_t snap;
        memset(&snap, 0, sizeof snap);
        g_bench.base_blocks = g_bench.base_halves = g_bench.base_underruns = 0;
        g_bench.base_late_halves = g_bench.base_src_short = 0;
        g_bench.base_usb_ev = g_bench.base_usb_sx = g_bench.base_sx_drops = g_bench.base_midi_ovf = 0;
        g_bench.base_cpu1_jobs = g_bench.base_cpu1_rej = 0;
        fm1_bench_fill_hdr(&snap, now_ms);
        g_bench.base_blocks      = snap.total_blocks;
        g_bench.base_halves      = snap.total_halves;
        g_bench.base_underruns   = snap.total_underruns;
        g_bench.base_late_halves = snap.late_halves;
        g_bench.base_src_short   = snap.src_short_outs;
        g_bench.base_usb_ev      = snap.usb_midi_ev;
        g_bench.base_usb_sx      = snap.usb_sysex_ev;
        g_bench.base_sx_drops    = snap.sx_drops;
        g_bench.base_midi_ovf    = snap.midi_ovfs;
        g_bench.base_cpu1_jobs   = snap.cpu1_jobs;
        g_bench.base_cpu1_rej    = snap.cpu1_rejected;
        bench_reset_window(now_ms);
        g_bench.active = 1;
        bench_send_ack(0x01u, g_bench.period_ms);
    } else if (cmd == 0x02u) {
        /* STOP & DUMP */
        if (g_bench.active) {
            if (g_bench.w_blocks > 0u)
                bench_flush_window(now_ms);
            g_bench.active = 0;
        }
        fm1_bench_dump(now_ms);
    } else if (cmd == 0x03u) {
        /* PING: live status header */
        fm1_bench_hdr_t hdr;
        fm1_bench_fill_hdr(&hdr, now_ms);
        bench_send_packed(0x42u, &hdr, sizeof hdr);
    } else if (cmd == 0x04u) {
        /* SET MODE / LATENCY */
        uint8_t ui_mode = (len >= 7u) ? (msg[5] & 0x7Fu) : 2u;
        uint8_t lat_opt = (len >= 8u) ? (msg[6] & 0x7Fu) : 0x7Fu;
        fm1_bench_apply_mode(ui_mode, lat_opt);
        bench_send_ack(0x04u, (uint16_t)ui_mode);
    }
}

#endif
