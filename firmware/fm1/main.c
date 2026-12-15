/* la32x FM-1 standalone firmware (M9, Felucca BSP).
 *
 * Features:
 *   - Core 0 + Core 1 dual-core voice splitting (fm1_cpu1 with FM1_CPU1_FALLBACK=1)
 *   - XIP flash asset loading (gm_hybrid + 532 KB fitted QOAX bank + compact loop snapshots)
 *   - Lock-free 64 ms SPSC stereo output ring (la_out) with UI Low (12 ms) / Playback (64 ms) toggle
 *   - Pipelined hardware JL_SRC (32,000 Hz -> 44,117.6 Hz, 272 -> 375) -> ALNK0 I2S DMA
 *   - Live USB-MIDI (channel + 16 KiB SysEx burst ring) + TRS UART1 MIDI IN (31,250 baud DMA)
 *   - ST7789 240x240 TFT UI (MT-32 20-char LCD, meters, controls, throttled by la_out_ui_throttle)
 *   - Panel keys, encoders, MASTER pot, LEDs, CRC-32 ping-pong settings persistence in GLOB flash
 *   - Felucca M-UPGRADE OTA & UBOOT rescue soft-key, hardware guards, WDT, .noinit diagnostics
 */
#include <stdint.h>
#include <string.h>

#define FM1_CPU1             1
#define FM1_CPU1_FALLBACK    1
#define FM1_CPU1_TIMEOUT_US  8000u              /* 8 ms (< 64 ms ring): avoids false timeouts on heavy QOAX bursts */
#define FELUCCA_OTA          1
#define FELUCCA_CDC          1
#define FELUCCA_UAC          1
#define FELUCCA_UAC_48K      0
#define FELUCCA_UAC_AS_FIRST 1
#define FELUCCA_ID           "FM-1_320"
#define EMPTY32_VERSION      "1.0"
#define EMPTY32_VERSION_STR  "Version " EMPTY32_VERSION
#define HALF_FRAMES          128u               /* 2.90 ms per half at 44,117.6 Hz (needed by usb.c UAC) */
#define HALF_WORDS           (HALF_FRAMES * 2u)
#define RING_PUBLISH()       __asm__ volatile("csync" ::: "memory")

#include "fm1_time.h"
#include "fm1_sys.h"
#include "fm1_irq.h"
#include "fm1_guard.h"
#include "fm1_cpu1.h"
#include "fm1_timer.h"
#include "fm1_input.h"
#include "fm1_adc.h"
#include "fm1_audio.h"
#include "fm1_xip.h"
#include "fm1_flash.h"
#include "fm1_clock.h"
#include "usb.c"
#include "ota.c"

#include "la.h"
#include "fm1_hwsrc.h"
#include "fm1_midi_in.h"
#include "fm1_ui.h"
#include "fm1_settings.h"
#include "fm1_bench.h"

/* ---- Flash asset directory written at 0x097000 (XIP 0x02093000) by pack_flash.py ---- */
#define LA32_FLASH_HDR_XIP  FM1_XIP(0x00097000u)
#define LA32_FLASH_MAGIC    0x4632334Cu  /* "L32F" */
#define LA32_FLASH_VER      1u

typedef struct {
    uint32_t magic, version;
    uint32_t hyb_n, hyb_t_xip, hyb_on_xip, hyb_att_xip;
    uint32_t n_waves, waves_xip, code_base_xip;
    uint32_t snap_xip, snap_idx_xip, n_snaps;
    uint32_t reserved[4];
} la32_flash_hdr_t;

/* ---- Diagnostics in .noinit (survive reset; inspectable in fm1-emu --dump) ---- */
#define LA32_DIAG_MAGIC 0x3332414Cu  /* "LA23" */
typedef struct {
    uint32_t magic, boots, halves, blocks;
    uint32_t underruns, min_fill_frames, late_halves, max_isr_us;
    uint32_t cpu1_on, cpu1_jobs, cpu1_gave_up, src_runs;
    uint32_t bank_ok, hyb_ok, healthy, fault_vec;
    uint32_t usb_midi_ev, usb_sysex_ev, uart_bytes, sx_drops;
    uint32_t usb_config, mode, active_partials, ms;
    uint32_t latency_mode, ui_frames, settings_loaded, settings_saved;
} la32_diag_t;

la32_diag_t la32_diag __attribute__((section(".noinit")));
/* Not static and volatile: .noinit holds random SRAM on cold boot, so the
 * compiler must never assume zero-initialization or fold the 32-bit magic! */
volatile struct { uint32_t magic, pending, failed; } boot_guard __attribute__((section(".noinit")));

/* ---- FM-1 Panel button & encoder indices (fm1_input.h / periph.rs) ---- */
enum {
    BTN_OCTDN = 0, BTN_OCTUP = 1, BTN_FX = 2, BTN_SCL = 3, BTN_ENV = 4, BTN_LFO = 5,
    BTN_EDIT = 6, BTN_GLO = 7, BTN_HOME = 8, BTN_SAVE = 9, BTN_ARP = 10, BTN_SEQ = 11,
    BTN_PLAY = 12, BTN_REC = 13
};
enum { ENC_SELECT = 0, ENC_ALGO = 1, ENC_K1 = 2, ENC_K2 = 3, ENC_K3 = 4, ENC_K4 = 5, ENC_PRESET = 6 };

/* ---- Audio DMA + pipelined JL_SRC state ---- */
#define SRC_IN_CAP  112u
#define SRC_IN_FEED 96u
#define OUT_GAIN_MT32 896                       /* 3.5x into 24-bit FS (+16.9 dB over old <<7) */
#define OUT_GAIN_GM   640                       /* 2.5x into 24-bit FS (+14.0 dB over old <<7) */

static int32_t          g_abuf[2u * HALF_WORDS] __attribute__((aligned(4)));
#if FELUCCA_UAC
static const int32_t    g_uac_zero[HALF_WORDS] __attribute__((aligned(4)));
#endif
static int16_t          g_src_in[2u * SRC_IN_CAP] __attribute__((aligned(4)));
static int16_t          g_src_out[2u * HALF_FRAMES] __attribute__((aligned(4)));
static uint32_t         g_src_in_have;
static volatile int32_t g_master_q10 = 1024;    /* hardware MASTER pot gain 0..1024 (Q10) */
static volatile int32_t g_gain24 = OUT_GAIN_MT32;
static volatile uint8_t g_audio_out = AUDIO_OUT_ALL;
#define VOL_MED_N    5u
#define VOL_DEADBAND 6                          /* ~0.6% hysteresis (1% = 10.24 ADC counts) */
static int32_t          g_vol_buf[VOL_MED_N];
static uint8_t          g_vol_idx;
static uint8_t          g_vol_inited;
static int32_t          g_vol_latched = 1024;
static fm1_hwsrc_t      g_hwsrc;
static la_bank_t        g_bank;
static uint8_t          g_flash_ok;

static fm1_settings_t   g_set;
static uint8_t          g_set_slot;
static uint8_t          g_chan_prog[16];
static uint32_t         g_prev_notes;
static uint8_t          g_note_pitch[27];       /* MIDI note sent when key k was pressed */
static fm1_ui_state_t   g_ui;

extern uint32_t _data_start[], _data_end[], _data_load[], _bss_start[], _bss_end[];
extern uint32_t _rt_start[], _rt_end[], _rt_load[];
extern void isr_alnk0(void);
extern void isr_timer5(void);

/* ---- Felucca M-UPGRADE OTA hooks (ota.c) ---- */
static uint32_t ota_now_ms(void) { return fm1_ms; }
static void ota_idle(void) { fm1_wdt_feed(); }
static int ota_in_area(uint32_t off, uint32_t n) { return FL_IN(off, n, OTA_AREA, OTA_AREA + OTA_AREA_LEN); }
static int ota_erase(uint32_t off)
{
    uint32_t took;
    if (!ota_in_area(off, 0x1000u) || (off & 0xFFFu)) return -8;
    return fl_erase4k(off, &took);
}
static int ota_prog(uint32_t off, const void *p, uint32_t n)
{
    if (!ota_in_area(off, n)) return -8;
    return fl_write(off, p, n);
}
static int ota_fread(uint32_t off, void *p, uint32_t n)
{
    uint8_t *d = (uint8_t *)p;
    while (n) {
        uint32_t k = n > 256u ? 256u : n, f = irq_save();
        int rc = FL_FAR(fl_read_ram)(off, d, k);
        irq_restore(f);
        if (rc) return rc;
        off += k; d += k; n -= k;
    }
    return 0;
}
static void cdc_puts(const char *s);
static void cdc_putu(uint32_t v);
static void ota_show(uint32_t step, int32_t code)
{
    cdc_puts("OTA step="); cdc_putu(step);
    if (code < 0) { cdc_puts(" err=-"); cdc_putu((uint32_t)(-code)); }
    cdc_puts("\r\n");
    fm1_ui_ota_progress(step, code);
}
static void ota_commit(const uint8_t *parm)
{
    boot_guard.pending = 0;
    boot_guard.failed  = 0;
    fm1_audio_stop();
    fm1_cpu1_stop();
    usb_detach();
    fm1_delay_ms(30);
    fm1_enter_update(parm);
}

static void fm1_fault(const fm1_crash_t *c)
{
    fm1_audio_stop();
    fm1_cpu1_stop();
    la32_diag.fault_vec = c ? c->vec : 0xFFFFFFFFu;
    fm1_ui_crash_screen(c);
    for (uint32_t i = 0; i < 120u; i++) {
        fm1_wdt_feed();
        fm1_delay_ms(50);
    }
    fm1_reboot();
    for (;;)
        ;
}

/* ---- Minimal USB CDC-ACM diagnostic console (115200 8N1; p/c/u/r) ---- */
static void cdc_put(char ch)
{
    if (!cdc.dtr || co_w - co_r >= CO_N) return;
    cdc_out[co_w % CO_N] = (uint8_t)ch;
    RING_PUBLISH();
    co_w++;
}
static void cdc_puts(const char *s) { while (*s) cdc_put(*s++); }
static void cdc_putu(uint32_t v)
{
    char b[12]; uint32_t n = 0;
    do { b[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v);
    while (n) cdc_put(b[--n]);
}
static void cdc_putx(uint32_t v)
{
    char b[9]; ui_hex32(b, v); cdc_puts(b);
}
static void cdc_print_status(uint32_t now)
{
    cdc_puts("EMPTY-32 ms="); cdc_putu(now);
    cdc_puts(" rst="); cdc_putu(fm1_boot.p3_rst);
    cdc_puts(" clk="); cdc_putu(fm1_clock_is_stock());
    cdc_puts(" fl="); cdc_putu(g_flash_ok);
    cdc_puts(" bnk="); cdc_putu(la32_diag.bank_ok);
    cdc_puts(" c1="); cdc_putu(fm1_cpu1_on);
    cdc_puts(" src="); cdc_puts(g_hwsrc.sw_fallback ? "SW" : "HW");
    cdc_puts(" ur="); cdc_putu(la32_diag.underruns);
    cdc_puts(" isr="); cdc_putu(la32_diag.max_isr_us);
#if FELUCCA_UAC
    cdc_puts("us uac="); cdc_putu(uac.alt);
    cdc_put('/'); cdc_putu(uac.underruns);
    cdc_puts("\r\n");
#else
    cdc_puts("us\r\n");
#endif
}
static void cdc_poll(uint32_t now)
{
    static uint32_t last_ms;
    while (ci_r != ci_w) {
        char ch = (char)cdc_in[ci_r % CI_N];
        ci_r++;
        if (ch == 'p') {
            cdc_print_status(now);
        } else if (ch == 'c') {
            cdc_puts("CRASH cnt="); cdc_putu(fm1_crash.magic == FM1_CRASH_MAGIC ? fm1_crash.count : 0u);
            cdc_puts(" vec="); cdc_putx(fm1_crash.vec);
            cdc_puts(" pc="); cdc_putx(fm1_crash.pc);
            cdc_puts(" emu="); cdc_putx(fm1_crash.emu);
            cdc_puts(" dbg="); cdc_putx(fm1_crash.dbg);
            cdc_puts("\r\n");
        } else if (ch == 'u') {
            boot_guard.pending = 0; boot_guard.failed = 0;
            fm1_audio_stop(); fm1_cpu1_stop(); usb_detach(); fm1_delay_ms(30);
            fm1_enter_uboot();
        } else if (ch == 'r') {
            boot_guard.pending = 0; boot_guard.failed = 0;
            fm1_audio_stop(); fm1_cpu1_stop(); fm1_reboot();
        }
    }
    if (cdc.dtr && now - last_ms >= 1000u) {
        last_ms = now;
        cdc_print_status(now);
    }
}

/* ---- TIMER5 10 kHz ISR: panel scan + ms clock + 2 kHz USB-MIDI poll + SysEx harvest ---- */
void fm1_timer5_irq(void)
{
    static uint32_t sub, last, acc;
    static uint8_t  br_div, br_dith;
    uint32_t t = fm1_ticks();
    fm1_timer5_ack();
    fm1_input_tick();
    /* Slow Felucca's LED breath period 3x (~1.13 s -> ~3.38 s) without
     * modifying third_party/felucca-bsp: hold fm1__br_ph on 2 of every 3 frames
     * while keeping the 8-frame sub-pulse dither advancing every frame. */
    if (fm1__tick_col == 1u) {
        if (fm1__br_on) {
            if (++br_div < 3u)
                fm1__br_ph = (uint16_t)((fm1__br_ph - 1u) & (FM1_LED_BREATH_FRAMES - 1u));
            else
                br_div = 0u;
            br_dith = (uint8_t)((br_dith + 1u) & 7u);
            fm1__br_d = (uint8_t)(((br_dith & 1u) << 7) | ((br_dith & 2u) << 5) | ((br_dith & 4u) << 3));
        } else {
            br_div = 0u;
        }
    }
    acc += t - last;
    last = t;
    while (acc >= 1000u * FM1_TICKS_PER_US) {
        acc -= 1000u * FM1_TICKS_PER_US;
        fm1_ms++;
    }
    if (++sub == 5u) {
        sub = 0;
        fm1_usb_ep1_rx_fast();
        usb_poll();
        fm1_usb_sysex_harvest_isr();
    }
}

/* ---- ALNK0 I2S DMA ISR: pipelined hardware JL_SRC (32 kHz -> 44.1 kHz) ---- */
static void src_kick_next(uint32_t ileft)
{
    if (ileft && ileft <= g_src_in_have) {
        uint32_t consumed = g_src_in_have - ileft;
        if (consumed)
            memmove(g_src_in, g_src_in + 2u * consumed, (size_t)ileft * 2u * sizeof(int16_t));
        g_src_in_have = ileft;
    } else {
        g_src_in_have = 0;
    }
    if (g_src_in_have < SRC_IN_FEED) {
        uint32_t need = SRC_IN_FEED - g_src_in_have;
        la_out_read(g_src_in + 2u * g_src_in_have, need);
        g_src_in_have += need;
    }
    fm1_hwsrc_start(&g_hwsrc, g_src_in, g_src_in_have, g_src_out, HALF_FRAMES);
}

/* Scale int16 to 24-bit signed with smooth hyperbolic soft-knee limiting above -2.5 dBFS.
 * Also tracks pre-limiter peak and limiter hit ratio for telemetry when active. */
static inline int32_t out_scale_24(int16_t s, int32_t g24, uint32_t *pk_io, uint32_t *lh_io)
{
    const int32_t T = 6291456;   /* 0.75 * 2^23 (-2.5 dBFS knee) */
    int32_t x = (int32_t)s * g24;
    int32_t ax = x < 0 ? -x : x;
    if ((uint32_t)ax > *pk_io) *pk_io = (uint32_t)ax;
    if (ax > T) {
        (*lh_io)++;
        uint32_t d = (uint32_t)(ax - T) >> 8;
        uint32_t w = 8191u;
        ax = T + (int32_t)(((w * d) / (w + d)) << 8);
        if (ax > 8388607) ax = 8388607;
    }
    return x < 0 ? -ax : ax;
}

void fm1_alnk0_irq(void)
{
    uint8_t p = fm1_audio_pending();
    uint32_t t0 = fm1_ticks();
    fm1_audio_ack_aux(p);
    if (p & FM1_AUDIO_HALF) {
        uint32_t half = fm1_audio_free_half();
        int32_t *dst = &g_abuf[half * HALF_WORDS];
        uint32_t ileft = 0, oleft = 0;
        int32_t g24 = g_gain24;
        uint32_t pk = g_bench.isr_peak_pre;
        uint32_t lh = 0;

#if FELUCCA_UAC
        uac_render_start();
#endif
        fm1_hwsrc_finish(&g_hwsrc, &ileft, &oleft);
        if (oleft) g_hwsrc.short_outs++;
        uint32_t produced = HALF_FRAMES - oleft;
        for (uint32_t i = 0; i < produced; i++) {
            dst[2u * i]      = out_scale_24(g_src_out[2u * i], g24, &pk, &lh);
            dst[2u * i + 1u] = out_scale_24(g_src_out[2u * i + 1u], g24, &pk, &lh);
        }
        for (uint32_t i = produced; i < HALF_FRAMES; i++) {
            dst[2u * i] = 0;
            dst[2u * i + 1u] = 0;
        }
        uint8_t aout = g_audio_out;
#if FELUCCA_UAC
        if (uac.feed)
            uac_tap(aout == AUDIO_OUT_DIRECT ? g_uac_zero : dst, HALF_FRAMES);
#endif
        if (aout == AUDIO_OUT_USB) {
            for (uint32_t i = 0; i < HALF_WORDS; i++)
                dst[i] = 0;
        }
        g_bench.isr_peak_pre = pk;
        g_bench.isr_lim_hits += lh;
        g_bench.isr_lim_tot  += produced * 2u;

        src_kick_next(ileft);

        fm1_audio_ack_half();
        la32_diag.halves++;
        la32_diag.src_runs = g_hwsrc.runs;
        if (fm1_audio_free_half() != half)
            la32_diag.late_halves++;
        uint32_t us = (fm1_ticks() - t0) / FM1_TICKS_PER_US;
        if (us > la32_diag.max_isr_us)
            la32_diag.max_isr_us = us;
        if (us > g_bench.isr_max_us)
            g_bench.isr_max_us = us;
    }
}

/* ---- Engine dual-core worker hooks & 2C/1C budget handover ---- */
#define LA_GM_CPU_BUDGET_2C  20000u
#define LA_GM_CPU_BUDGET_1C  7000u              /* 1-core real-time ceiling on 360 MHz FM-1 (<95% CPU) */

static uint8_t g_worker_attached;

static int cpu1_dispatch(la_worker_fn fn, uint32_t arg, void *ctx);
static int cpu1_wait(void *ctx);

static void sync_cpu1_state(void)
{
    if (fm1_cpu1_on) {
        if (!g_worker_attached) {
            la_set_worker(cpu1_dispatch, cpu1_wait, NULL);
            la_set_fx_pipeline(1);
            la_set_gm_cpu_budget(LA_GM_CPU_BUDGET_2C);
            g_worker_attached = 1u;
        }
    } else {
        if (g_worker_attached) {
            la_set_fx_pipeline(0);
            la_set_worker(NULL, NULL, NULL);
            g_worker_attached = 0u;
        }
        if (la_get_gm_cpu_budget() != LA_GM_CPU_BUDGET_1C) {
            la_set_gm_cpu_budget(LA_GM_CPU_BUDGET_1C);
        }
    }
}

static int cpu1_dispatch(la_worker_fn fn, uint32_t arg, void *ctx)
{
    (void)ctx;
    int ok = fm1_cpu1_run(fn, arg);
    if (!ok && !fm1_cpu1_on)
        sync_cpu1_state();
    return ok;
}

static int cpu1_wait(void *ctx)
{
    (void)ctx;
    int rc = fm1_cpu1_wait();
    if (rc != 0 && !fm1_cpu1_on)
        sync_cpu1_state();
    return rc;
}

static void load_flash_assets(void)
{
    const la32_flash_hdr_t *h = (const la32_flash_hdr_t *)LA32_FLASH_HDR_XIP;
    if (h->magic != LA32_FLASH_MAGIC || h->version != LA32_FLASH_VER)
        return;
    if (h->n_waves && h->waves_xip && h->code_base_xip) {
        memset(&g_bank, 0, sizeof g_bank);
        g_bank.n_waves     = h->n_waves;
        g_bank.waves       = (const la_wave_t *)(uintptr_t)h->waves_xip;
        g_bank.code        = (const uint8_t *)(uintptr_t)h->code_base_xip;
        g_bank.qx_loop     = h->snap_xip ? (const la_qx_state_t *)(uintptr_t)h->snap_xip : NULL;
        g_bank.qx_loop_idx = h->snap_idx_xip ? (const uint16_t *)(uintptr_t)h->snap_idx_xip : NULL;
        la_set_bank(&g_bank);
        la32_diag.bank_ok = 1;
    }
    if (h->hyb_n && h->hyb_t_xip && h->hyb_on_xip && h->hyb_att_xip) {
        la_set_gm_hybrid_n((const uint8_t *)(uintptr_t)h->hyb_t_xip,
                           (const uint8_t *)(uintptr_t)h->hyb_on_xip,
                           (const int16_t *)(uintptr_t)h->hyb_att_xip,
                           (int)h->hyb_n);
        la32_diag.hyb_ok = 1;
    }
}

static void apply_reverb_settings(void)
{
    uint8_t *sys = la_mem_system();
    sys[LA_SYS_REVERB_MODE]  = g_set.rev_mode & 3u;
    sys[LA_SYS_REVERB_TIME]  = g_set.rev_time & 7u;
    sys[LA_SYS_REVERB_LEVEL] = g_set.rev_level & 7u;
    la_system_changed();
}

static uint32_t         g_last_note_ms;
static uint8_t          g_note_seen;

static void update_out_gain(void)
{
    int32_t makeup = (la_get_mode() == LA_MODE_GM) ? OUT_GAIN_GM : OUT_GAIN_MT32;
    g_gain24 = (g_master_q10 * makeup) >> 10;
}

static int32_t vol_median5(const int32_t src[VOL_MED_N])
{
    int32_t a[VOL_MED_N];
    for (uint32_t i = 0; i < VOL_MED_N; i++) a[i] = src[i];
    for (uint32_t i = 1; i < VOL_MED_N; i++) {
        int32_t v = a[i];
        uint32_t j = i;
        while (j > 0u && a[j - 1u] > v) {
            a[j] = a[j - 1u];
            j--;
        }
        a[j] = v;
    }
    return a[VOL_MED_N / 2u];
}

static void vol_apply_sample(int32_t raw, int publish)
{
    if (raw < 0) return;
    if (raw > 1023) raw = 1023;
    if (!g_vol_inited) {
        for (uint32_t i = 0; i < VOL_MED_N; i++) g_vol_buf[i] = raw;
        g_vol_idx = 0;
        g_vol_inited = 1;
        g_vol_latched = (raw <= VOL_DEADBAND) ? 0 : (raw >= 1016) ? 1024 : raw;
        g_master_q10 = g_vol_latched;
        g_ui.vol_pct = (uint8_t)(((uint32_t)g_master_q10 * 100u + 512u) / 1024u);
        return;
    }
    g_vol_buf[g_vol_idx] = raw;
    g_vol_idx = (uint8_t)((g_vol_idx + 1u) % VOL_MED_N);
    if (!publish) return;

    int32_t med = vol_median5(g_vol_buf);
    int32_t next = g_vol_latched;
    if (med <= VOL_DEADBAND) {
        next = 0;
    } else if (med >= 1016) {
        next = 1024;
    } else {
        int32_t diff = med - g_vol_latched;
        if (diff >= VOL_DEADBAND || diff <= -VOL_DEADBAND)
            next = med;
    }
    g_vol_latched = next;
    g_master_q10  = next;
    g_ui.vol_pct  = (uint8_t)(((uint32_t)g_master_q10 * 100u + 512u) / 1024u);
}

static void apply_ui_mode(uint8_t ui_mode)
{
    uint8_t prev_mode = la_get_mode();
    if (ui_mode > UI_MODE_AUTO) ui_mode = UI_MODE_AUTO;
    g_set.ui_mode = ui_mode;
    if (ui_mode == UI_MODE_MT) {
        la_set_mode_lock(0);
        la_set_mode(LA_MODE_MT32);
        la_set_mode_lock(1);
        if (g_set.kb_chan == 0u) g_set.kb_chan = 1u;
    } else if (ui_mode == UI_MODE_GM) {
        la_set_mode_lock(0);
        la_set_mode(LA_MODE_GM);
        la_set_mode_lock(1);
    } else {
        la_set_mode_lock(0);
        la_set_mode(LA_MODE_GM);
    }
    if (la_get_mode() != prev_mode)
        memset(g_chan_prog, 0, sizeof g_chan_prog);
    g_note_seen = 0;
    update_out_gain();
}

static void apply_all_settings(void)
{
    apply_ui_mode(g_set.ui_mode);
    la_set_analog_output(g_set.analog ? 1 : 0);
    la_out_set_latency(g_set.latency ? LA_LATENCY_PLAYBACK : LA_LATENCY_LOW);
    g_audio_out = (g_set.audio_out <= AUDIO_OUT_USB) ? g_set.audio_out : AUDIO_OUT_ALL;
    apply_reverb_settings();
}

static void fm1_bench_apply_mode(uint8_t ui_mode, uint8_t latency_opt)
{
    if (ui_mode <= UI_MODE_AUTO)
        apply_ui_mode(ui_mode);
    if (latency_opt <= 1u) {
        g_set.latency = latency_opt;
        la_out_set_latency(latency_opt ? LA_LATENCY_PLAYBACK : LA_LATENCY_LOW);
    }
}

static void fm1_bench_read_live(uint32_t *underruns, uint32_t *fill, uint32_t *late,
                                uint32_t *sx_drops, uint32_t *src_short, uint32_t *midi_ovf,
                                uint8_t *flags_out)
{
    la_out_stats_t st;
    la_out_stats(&st);
    *underruns = st.underruns;
    *fill      = st.fill_frames;
    *late      = la32_diag.late_halves;
    *sx_drops  = g_sx_drops;
    *src_short = g_hwsrc.short_outs;
    *midi_ovf  = g_midi_ovf_cnt;
    uint8_t fl = 0;
    if (fm1_cpu1_on)               fl |= BENCH_RF_CPU1_ON;
    if (g_hwsrc.sw_fallback)       fl |= BENCH_RF_SW_SRC;
    if (la_get_mode() == LA_MODE_GM) fl |= BENCH_RF_MODE_GM;
    *flags_out = fl;
}

static __attribute__((noinline)) void fm1_bench_fill_hdr(fm1_bench_hdr_t *h, uint32_t now_ms)
{
    la_out_stats_t st;
    la_out_stats(&st);
    uint32_t clk[6];
    fm1_clock_read(clk);
    uint16_t fl = 0;
    if (g_bench.overflow)          fl |= BENCH_HF_OVERFLOW;
    if (fm1_clock_is_stock())      fl |= BENCH_HF_CLK_STK;
    if (fm1_cpu1_on)               fl |= BENCH_HF_CPU1_ON;
    if (g_hwsrc.sw_fallback)       fl |= BENCH_HF_SW_SRC;
    if (la_out_get_latency() == LA_LATENCY_PLAYBACK) fl |= BENCH_HF_LAT_PLAY;
    if (la_get_mode() == LA_MODE_GM) fl |= BENCH_HF_MODE_GM;
    if (la32_diag.bank_ok)         fl |= BENCH_HF_BANK_OK;
    if (g_flash_ok)                fl |= BENCH_HF_FLASH_OK;

    h->ver            = FM1_BENCH_VER;
    h->period_ms      = g_bench.period_ms ? g_bench.period_ms : 200u;
    h->n_records      = g_bench.n_recs;
    h->flags          = fl;
    h->duration_ms    = g_bench.start_ms ? (now_ms - g_bench.start_ms) : now_ms;
    h->clk_sys        = clk[0];
    h->clk_pll1_0     = clk[2];
    h->cpu1_jobs      = fm1_cpu1_mb.jobs - g_bench.base_cpu1_jobs;
    h->cpu1_gave_up   = fm1_cpu1_gave_up;
    h->cpu1_rejected  = (uint16_t)((fm1_cpu1_mb.rejected - g_bench.base_cpu1_rej) & 0xFFFFu);
    h->total_blocks   = st.blocks_rendered - g_bench.base_blocks;
    h->total_halves   = la32_diag.halves - g_bench.base_halves;
    h->total_underruns= st.underruns - g_bench.base_underruns;
    h->late_halves    = la32_diag.late_halves - g_bench.base_late_halves;
    h->src_short_outs = g_hwsrc.short_outs - g_bench.base_src_short;
    h->max_isr_us     = g_bench.isr_max_us ? g_bench.isr_max_us : la32_diag.max_isr_us;
    h->usb_midi_ev    = g_midi_usb_ev - g_bench.base_usb_ev;
    h->usb_sysex_ev   = g_midi_usb_sx - g_bench.base_usb_sx;
    h->sx_drops       = (uint16_t)((g_sx_drops - g_bench.base_sx_drops) & 0xFFFFu);
    h->midi_ovfs      = (uint16_t)((g_midi_ovf_cnt - g_bench.base_midi_ovf) & 0xFFFFu);
    h->out_gain_mt    = OUT_GAIN_MT32;
    h->out_gain_gm    = OUT_GAIN_GM;
}

static void adapt_guard_reset(void);

static void midi_panic(void)
{
    /* 1. Flush queued USB-MIDI, USB SysEx, and TRS UART1 MIDI rings + clear wedged SysEx parser */
    uint32_t f = irq_save();
    mi_r = mi_w;
    midi_in_overflow = 0;
    g_sx_r = g_sx_w;
    usb.sx_on = 0;
    usb.sx_len = 0;
#if FELUCCA_OTA
    sx_collect = 0;
    sx_ready = 0;
#endif
    uint32_t un = fm1_uart1_rx_take();
    if (un > FM1_UART_N) un = FM1_UART_N;
    g_uart_pos += un;
    RING_PUBLISH();
    irq_restore(f);

    /* 2. Reset TRS byte-stream MIDI parser (0xF6 clears in_sysex, running status, and partial msg) */
    la_midi_byte(0xF6u);

    /* 3. Full engine reset (kills all voices/partials/sustain/FX tails, resets all 16 ch controllers
     *    & custom timbres/drum edits/LCD message while preserving current mode and CPU budget) */
    la_reset_all();
    la_set_analog_output(g_set.analog ? 1 : 0);
    apply_reverb_settings();
    adapt_guard_reset();
    memset(g_chan_prog, 0, sizeof g_chan_prog);
    g_prev_notes = 0;
    g_note_seen = 0;
}

static void ui_toast(const char *msg, uint32_t now_ms)
{
    strncpy(g_ui.toast, msg, sizeof(g_ui.toast) - 1u);
    g_ui.toast[sizeof(g_ui.toast) - 1u] = '\0';
    g_ui.toast_until_ms = now_ms + 1200u;
}

static __attribute__((noinline)) void audio_prime_and_start(void)
{
    memset(g_abuf, 0, sizeof g_abuf);
    g_src_in_have = 0;
    fm1_hwsrc_init(&g_hwsrc);
    src_kick_next(0);
    {
        uint32_t ileft = 0, oleft = 0;
        uint32_t pk = 0, lh = 0;
        fm1_hwsrc_finish(&g_hwsrc, &ileft, &oleft);
        uint32_t produced = HALF_FRAMES - oleft;
        if (g_audio_out != AUDIO_OUT_USB) {
            for (uint32_t i = 0; i < produced; i++) {
                g_abuf[2u * i]      = out_scale_24(g_src_out[2u * i], g_gain24, &pk, &lh);
                g_abuf[2u * i + 1u] = out_scale_24(g_src_out[2u * i + 1u], g_gain24, &pk, &lh);
            }
        }
        src_kick_next(ileft);
    }
#if FELUCCA_UAC
    uac.go = 0;
    RING_PUBLISH();
#endif
    fm1_guard_unlock_top();
    fm1_audio_init(g_abuf, HALF_WORDS, isr_alnk0, 2);
    fm1_guard_lock_top();
}

static void led_set_id(uint8_t arr[FM1_NCOL], uint32_t id)
{
    for (uint32_t p = 0; p < FM1_NCOL; p++) {
        for (uint32_t r = 1; r < 5u; r++) {
            if (FM1_KEYMAP[r][p] == (int8_t)id) {
                arr[p] |= (uint8_t)(1u << r);
                return;
            }
        }
    }
}

/* Update panel LEDs atomically per column:
 *   - Active toggles and held note keys are solid full-bright (fm1_led).
 *   - PLAY LED indicates audio routing: idle glow = ALL, solid white = DIRECT,
 *     solid green (col 8 bit 1) = USB only.
 *   - Unselected usable buttons follow g_set.led_mode: DIM (steady mid level:
 *     1/8 lit frames + 910 Hz dim floor, ~15% duty), BREATHE (~1.1 s smooth fade),
 *     or OFF.
 *   - Unmapped buttons stay dark in all modes. */
static void update_panel_leds(uint32_t notes)
{
    static const uint8_t usable_btns[9] = {
        BTN_OCTDN, BTN_OCTUP, BTN_FX, BTN_LFO, BTN_EDIT, BTN_GLO, BTN_HOME, BTN_SAVE, BTN_PLAY
    };
    uint8_t nl[FM1_NCOL] = { 0 };
    uint8_t nd[FM1_NCOL] = { 0 };
    uint8_t nm[FM1_NCOL] = { 0 };
    uint8_t nb[FM1_NCOL] = { 0 };
    uint8_t usable[FM1_NCOL] = { 0 };

    if (la_get_mode() == LA_MODE_GM)            led_set_id(nl, BTN_GLO);
    if (la_out_get_latency() == LA_LATENCY_LOW) led_set_id(nl, BTN_FX);
    if (g_set.analog != 0u)                     led_set_id(nl, BTN_EDIT);
    if (g_set.kb_oct < 0)                       led_set_id(nl, BTN_OCTDN);
    if (g_set.kb_oct > 0)                       led_set_id(nl, BTN_OCTUP);
    if (g_set.audio_out == AUDIO_OUT_DIRECT)    led_set_id(nl, BTN_PLAY);
    for (uint32_t k = 0; k < 27u; k++) {
        if ((notes >> k) & 1u)
            led_set_id(nl, 14u + k);
    }

    if (g_set.led_mode != LED_MODE_OFF) {
        for (uint32_t i = 0; i < 9u; i++) {
            if (usable_btns[i] == BTN_PLAY && g_set.audio_out == AUDIO_OUT_USB)
                continue;   /* USB-only: PLAY shines pure green (col 8 bit 1), regular LED dark */
            led_set_id(usable, usable_btns[i]);
        }
        for (uint32_t c = 0; c < FM1_NCOL; c++) {
            uint8_t idle = (uint8_t)(usable[c] & ~nl[c]);
            if (g_set.led_mode == LED_MODE_BREATHE) {
                nb[c] = idle;
            } else {
                nm[c] = idle;
                nd[c] = idle;
            }
        }
    }
    if (g_set.audio_out == AUDIO_OUT_USB)
        nl[8] |= (uint8_t)(1u << 1);   /* FM-1 PLAY button green LED */

    for (uint32_t c = 0; c < FM1_NCOL; c++) {
        fm1_led_dim[c]    = nd[c];
        fm1_led_mid[c]    = nm[c];
        fm1_led_breath[c] = nb[c];
        fm1_led[c]        = nl[c];
    }
}

static uint32_t g_save_hold_t0;
static uint8_t  g_save_holding;
static uint8_t  g_save_reset_done;
static uint8_t  g_save_cd_shown;

static int settings_commit_flash(void)
{
    if (!g_flash_ok) return -99;
    fm1_audio_stop();
    int rc = fm1_settings_save(&g_set, &g_set_slot);
    la_out_reset();
    la_out_prefill();
    audio_prime_and_start();
    if (rc == 0)
        la32_diag.settings_saved++;
    return rc;
}

static void handle_controls(uint32_t now_ms)
{
    uint32_t released = 0;
    uint32_t pressed = fm1_input_edges(&released);
    (void)released;

    /* 1. Front-panel buttons */
    int32_t mode_delta = fm1_enc_take(ENC_SELECT);
    if (pressed & (1u << BTN_GLO)) mode_delta += 1;
    if (mode_delta != 0) {
        int32_t m = ((int32_t)g_set.ui_mode + mode_delta) % 3;
        if (m < 0) m += 3;
        apply_ui_mode((uint8_t)m);
        ui_toast(m == UI_MODE_MT ? "MODE: EMPTY-32 MT"
               : m == UI_MODE_GM ? "MODE: EMPTY-32 GM/GS"
                                 : "MODE: EMPTY-32 AUTO", now_ms);
    }
    if (pressed & (1u << BTN_FX)) {
        g_set.latency = (uint8_t)(la_out_get_latency() == LA_LATENCY_LOW ? LA_LATENCY_PLAYBACK : LA_LATENCY_LOW);
        la_out_set_latency(g_set.latency);
        ui_toast(g_set.latency == LA_LATENCY_LOW ? "LATENCY: LOW 12ms" : "LATENCY: PLAY 64ms", now_ms);
    }
    if (pressed & (1u << BTN_EDIT)) {
        g_set.analog ^= 1u;
        la_set_analog_output(g_set.analog);
        ui_toast(g_set.analog ? "DAC FILTER: ON" : "DAC FILTER: OFF", now_ms);
    }
    if (pressed & (1u << BTN_LFO)) {
        g_set.led_mode = (uint8_t)((g_set.led_mode + 1u) % 3u);
        ui_toast(g_set.led_mode == LED_MODE_DIM     ? "LEDS: DIM"
               : g_set.led_mode == LED_MODE_BREATHE ? "LEDS: BREATHE"
                                                    : "LEDS: OFF", now_ms);
    }
    if (pressed & (1u << BTN_PLAY)) {
        g_set.audio_out = (uint8_t)((g_set.audio_out + 1u) % 3u);
        g_audio_out = g_set.audio_out;
        ui_toast(g_set.audio_out == AUDIO_OUT_ALL    ? "AUDIO: ALL"
               : g_set.audio_out == AUDIO_OUT_DIRECT ? "AUDIO: DIRECT"
                                                     : "AUDIO: USB", now_ms);
    }
    if (pressed & (1u << BTN_HOME)) {
        midi_panic();
        ui_toast("MIDI RESET!", now_ms);
    }
    if (pressed & (1u << BTN_OCTDN)) {
        if (g_set.kb_oct > -2) g_set.kb_oct--;
    }
    if (pressed & (1u << BTN_OCTUP)) {
        if (g_set.kb_oct < 2) g_set.kb_oct++;
    }
    if (pressed & (1u << BTN_SAVE)) {
        g_set.latency = la_out_get_latency();
        int rc = settings_commit_flash();
        uint32_t t_after = fm1_ms;
        if (rc == 0)       ui_toast("SAVED!", t_after);
        else if (rc == -99) ui_toast("NO FLASH!", t_after);
        else               ui_toast("SAVE ERR!", t_after);
        g_save_hold_t0    = t_after;
        g_save_holding    = 1u;
        g_save_reset_done = 0u;
        g_save_cd_shown   = 0u;
    } else if (g_save_holding) {
        if (!(fm1_in.buttons & (1u << BTN_SAVE))) {
            if (g_save_cd_shown && !g_save_reset_done) {
                g_ui.toast[0] = '\0';
                g_ui.toast_until_ms = 0u;
            }
            g_save_holding    = 0u;
            g_save_reset_done = 0u;
            g_save_cd_shown   = 0u;
        } else if (!g_save_reset_done) {
            uint32_t cur_ms = fm1_ms;
            int32_t held = (int32_t)(cur_ms - g_save_hold_t0);
            if (held >= 5000) {
                uint32_t prev_seq = g_set.seq;
                fm1_settings_defaults(&g_set);
                g_set.seq = prev_seq;   /* keep monotonic ping-pong seq so reset slot wins on next boot */
                apply_all_settings();
                midi_panic();
                int rc = settings_commit_flash();
                uint32_t t_after = fm1_ms;
                g_save_reset_done = 1u;
                g_save_cd_shown   = 0u;
                ui_toast((rc == 0 || rc == -99) ? "DEFAULTS RESET!" : "RESET ERR!", t_after);
                g_ui.toast_until_ms = t_after + 1800u;
            } else if (held >= 2000) {
                uint8_t rem = (uint8_t)((5999 - held) / 1000);
                if (rem != g_save_cd_shown) {
                    g_save_cd_shown = rem;
                    char msg[16] = "HOLD RESET: 0s";
                    msg[12] = (char)('0' + rem);
                    ui_toast(msg, cur_ms);
                }
            }
        }
    }

    /* 2. Front-panel encoders */
    int32_t step;
    if ((step = fm1_enc_take(ENC_PRESET)) != 0) {
        uint8_t ch = g_set.kb_chan & 15u;
        if (la_get_mode() == LA_MODE_GM) {
            int32_t cur = (g_chan_prog[ch] < UI_GM_TOTAL) ? (int32_t)g_chan_prog[ch] : 0;
            int32_t p = (cur + step) % (int32_t)UI_GM_TOTAL;
            if (p < 0) p += (int32_t)UI_GM_TOTAL;
            g_chan_prog[ch] = (uint8_t)p;
            uint8_t bank = 0u, pc_num = 0u;
            ui_gm_lookup((uint8_t)p, &bank, &pc_num, NULL);
            uint8_t b0[3]  = { (uint8_t)(0xB0u | ch), 0u, bank };
            uint8_t b32[3] = { (uint8_t)(0xB0u | ch), 32u, 0u };
            uint8_t pc[2]  = { (uint8_t)(0xC0u | ch), pc_num };
            la_midi_event(b0, 3u);
            la_midi_event(b32, 3u);
            la_midi_event(pc, 2u);
        } else {
            int32_t p = ((int32_t)(g_chan_prog[ch] & 127u) + step) & 127;
            g_chan_prog[ch] = (uint8_t)p;
            uint8_t pc[2] = { (uint8_t)(0xC0u | ch), (uint8_t)p };
            la_midi_event(pc, 2u);
        }
    }
    if ((step = fm1_enc_take(ENC_K1)) != 0) {
        int32_t v = (int32_t)g_set.rev_mode + step;
        g_set.rev_mode = (uint8_t)(v < 0 ? 0 : v > 3 ? 3 : v);
        apply_reverb_settings();
    }
    if ((step = fm1_enc_take(ENC_K2)) != 0) {
        int32_t v = (int32_t)g_set.rev_time + step;
        g_set.rev_time = (uint8_t)(v < 0 ? 0 : v > 7 ? 7 : v);
        apply_reverb_settings();
    }
    if ((step = fm1_enc_take(ENC_K3)) != 0) {
        int32_t v = (int32_t)g_set.rev_level + step;
        g_set.rev_level = (uint8_t)(v < 0 ? 0 : v > 7 ? 7 : v);
        apply_reverb_settings();
    }
    if ((step = fm1_enc_take(ENC_K4)) != 0) {
        int32_t c = ((int32_t)g_set.kb_chan + step) & 15;
        g_set.kb_chan = (uint8_t)c;
    }

    /* 3. Built-in 27-key keyboard (n0 = F3 = MIDI 53 .. n26 = G5 = MIDI 79) */
    uint32_t notes = fm1_in.notes;
    if (notes != g_prev_notes) {
        uint32_t diff = notes ^ g_prev_notes;
        uint8_t ch = g_set.kb_chan & 15u;
        for (uint32_t k = 0; k < 27u; k++) {
            if (!(diff & (1u << k))) continue;
            if (notes & (1u << k)) {
                int32_t midi = 53 + (int32_t)k + (int32_t)g_set.kb_oct * 12;
                if (midi < 0) midi = 0;
                if (midi > 127) midi = 127;
                g_note_pitch[k] = (uint8_t)midi;
                uint8_t ev[3] = { (uint8_t)(0x90u | ch), (uint8_t)midi, 100u };
                la_midi_event(ev, 3u);
            } else {
                uint8_t ev[3] = { (uint8_t)(0x80u | ch), g_note_pitch[k], 0u };
                la_midi_event(ev, 3u);
            }
        }
        g_prev_notes = notes;
    }

    /* 4. Status LEDs */
    update_panel_leds(notes);
}

static uint32_t g_ui_stretch_t0;

#define PUMP_MAX_BLOCKS 16u

/* ---- Closed-loop ring-fill adaptive GM voice guard ----
 * Playback (64 ms): up to 56 partials; Low Latency (12 ms): capped at 48 partials.
 * When sustained >100% CPU drains the output ring below 50% (32 ms in Playback,
 * 6 ms in Low Latency), smoothly step down the GM partial cap (down to 16) and
 * fast-ramp-abort the lowest-priority released/quietest voice via LA_GM_STEAL_SCORE.
 * Completely inactive (>= 50% fill) on all songs that stay under 100% CPU. */
#define ADAPT_CAP_PLAY 56u
#define ADAPT_CAP_LOW  48u
#define ADAPT_CAP_MIN  16u
static uint32_t g_adapt_cap = ADAPT_CAP_PLAY;
static uint32_t g_adapt_rus_ema;    /* 8x EMA of block render_us */
static uint32_t g_adapt_cool;       /* cooldown blocks before next cap step */

static uint32_t adapt_cap_max(void)
{
    return (la_out_get_latency() == LA_LATENCY_LOW) ? ADAPT_CAP_LOW : ADAPT_CAP_PLAY;
}

static void adapt_guard_reset(void)
{
    g_adapt_cap = adapt_cap_max();
    g_adapt_rus_ema = 0u;
    g_adapt_cool = 0u;
    la_set_gm_partial_limit((la_get_mode() == LA_MODE_GM && g_adapt_cap < ADAPT_CAP_PLAY)
                            ? g_adapt_cap : 0u);
}

static void adapt_guard_step(uint32_t rus, uint32_t fill, uint32_t target)
{
    uint32_t cap_max = adapt_cap_max();
    if (la_get_mode() != LA_MODE_GM) {
        if (g_adapt_cap != cap_max || la_get_gm_partial_limit() != 0u) {
            g_adapt_cap = cap_max;
            la_set_gm_partial_limit(0u);
        }
        g_adapt_rus_ema = 0u;
        g_adapt_cool = 0u;
        return;
    }
    if (g_adapt_cap > cap_max) {
        g_adapt_cap = cap_max;
        la_set_gm_partial_limit(cap_max < ADAPT_CAP_PLAY ? cap_max : 0u);
    } else if (cap_max < ADAPT_CAP_PLAY && la_get_gm_partial_limit() == 0u) {
        la_set_gm_partial_limit(cap_max);
    }
    uint32_t clamped = rus > 4000u ? 4000u : rus;
    g_adapt_rus_ema = g_adapt_rus_ema - (g_adapt_rus_ema >> 3) + clamped;
    uint32_t avg_us = g_adapt_rus_ema >> 3;
    if (g_adapt_cool) g_adapt_cool--;

    uint32_t half = target >> 1;                /* 50% fill (32 ms Playback / 6 ms Low) */
    uint32_t qtr  = target >> 2;                /* 25% fill (16 ms Playback / 3 ms Low) */
    uint32_t hi   = half + qtr;                 /* 75% fill (48 ms Playback / 9 ms Low) */

    if (fill < half) {
        /* Account for ~60-100 us of ISR/MIDI/UI overhead outside render_us:
         * trim when avg_us >= 900 us (<50% fill) or >= 820 us (<25% fill). */
        uint32_t thresh = (fill < qtr) ? 820u : 900u;
        if (avg_us >= thresh && g_adapt_cool == 0u) {
            uint32_t act = la_active_partials();
            uint32_t base = (act < g_adapt_cap) ? act : g_adapt_cap;
            uint32_t next = (base >= ADAPT_CAP_MIN + 2u) ? (base - 2u) : ADAPT_CAP_MIN;
            if (next < g_adapt_cap) {
                g_adapt_cap = next;
                la_set_gm_partial_limit(g_adapt_cap);
            }
            (void)la_gm_trim_voice();
            g_adapt_cool = (fill < qtr) ? 4u : 12u;
        }
    } else if (fill >= hi && g_adapt_cap < cap_max && g_adapt_cool == 0u) {
        if (avg_us < 860u) {
            g_adapt_cap = (g_adapt_cap + 2u <= cap_max) ? (g_adapt_cap + 2u) : cap_max;
            la_set_gm_partial_limit(g_adapt_cap >= ADAPT_CAP_PLAY ? 0u : g_adapt_cap);
            g_adapt_cool = 32u;
        }
    }
}

static void pump_midi_and_audio(void)
{
    uint32_t mt0 = fm1_ticks();
    fm1_midi_drain_all();
    fm1_bench_note_midi((fm1_ticks() - mt0) / FM1_TICKS_PER_US);
    uint32_t n = 0u;
    while (n < PUMP_MAX_BLOCKS && la_out_need_block()) {
        uint32_t mt1 = fm1_ticks();
        fm1_midi_drain_all();
        fm1_bench_note_midi((fm1_ticks() - mt1) / FM1_TICKS_PER_US);
        uint32_t rt0 = fm1_ticks();
        la_out_pump(1);
        uint32_t rus = (fm1_ticks() - rt0) / FM1_TICKS_PER_US;
        la_out_stats_t bst;
        la_out_stats(&bst);
        adapt_guard_step(rus, bst.fill_frames, bst.target_frames);
        if (g_bench.active) {
            fm1_bench_note_render(rus, bst.fill_frames, la_active_partials(),
                                  la_qx_readers_used(), la_out_ui_throttle());
        }
        n++;
    }
    if (n >= PUMP_MAX_BLOCKS)
        fm1_wdt_feed();
}

static void ui_audio_yield(void)
{
    uint32_t now_t = fm1_ticks();
    fm1_bench_note_ui((now_t - g_ui_stretch_t0) / FM1_TICKS_PER_US);
    pump_midi_and_audio();
    g_ui_stretch_t0 = fm1_ticks();
}

static void app_main(void)
{
    uint32_t last_ui_ms = 0, last_adc_ms = 0, boot_t0 = 0;
    uint8_t  adc_phase = 0, boot_scroll = 1u;

    /* 1. Raise core rails to stock V15 levels and restore 360 MHz / 60 MHz LSB clock
     *    (required when booted under m-bootloader and for dual-core/flash stability). */
    fm1_vdc14_raise(7u);
    fm1_sysvdd_raise(15u);
    fm1_clock_stock();

    /* 2. Init LCD FIRST so boot progress and any crash screen are immediately visible. */
    fm1_ui_init(UI_MODE_AUTO, LA_MODE_GM);
    fm1_ui_boot_stage("BOOT: FLASH...");

    /* 3. Flash JEDEC check, OTA staging cleanup, plain XIP window [0x093000, 0x100000),
     *    and persisted settings (keeping IRQs strictly off until step 7). */
    {
        uint32_t f = irq_save();
        uint32_t id = FL_FAR(fl_jedec_ram)();
        irq_restore(f);
        fm1_irq_off();
        g_flash_ok = (id == 0x856014u || id == 0xB36014u);
        if (g_flash_ok) {
            ota_boot_cleanup();
            fl_plain_window_init();
            fm1_irq_off();
        }
    }
    la32_diag.settings_loaded = (uint32_t)fm1_settings_load(&g_set, &g_set_slot);

    /* 4. Init panel input & ADC (before TIMER5!). */
    fm1_ui_boot_stage("BOOT: INPUT...");
    fm1_input_init();
    fm1_adc_init();
    (void)fm1_adc_read(FM1_ADC_MASTER);
    vol_apply_sample(fm1_adc_read(FM1_ADC_MASTER), 1);

    /* 5. Init engine, XIP soundbank, settings, and output ring. */
    fm1_ui_boot_stage("BOOT: ENGINE...");
    la_init();
    load_flash_assets();
    apply_all_settings();
    la_out_prefill();

    /* 6. Boot Core 1 with interrupts off (skip on recovery boot if previous boot failed). */
    fm1_ui_boot_stage("BOOT: CPU1...");
    fm1_cpu1_bar_build(0x33323037u);
    if (boot_guard.failed == 0u)
        (void)fm1_cpu1_start();
    sync_cpu1_state();

    /* 7. Init TRS UART1 MIDI (before TIMER5!), USB (MIDI + CDC), TIMER5, ALNK0 audio. */
    fm1_ui_boot_stage("BOOT: AUDIO...");
    update_panel_leds(0u);
    fm1_midi_in_init();
    usb_start();
    fm1_timer5_start(isr_timer5, 4);
    audio_prime_and_start();
    fm1_guard_lock_top();
    fm1_irq_enable_all();

    /* Initial screen paint immediately after boot. */
    fm1_ui_set_pump(ui_audio_yield);
    memset(&g_ui, 0, sizeof g_ui);
    g_ui.vol_pct = (uint8_t)(((uint32_t)g_master_q10 * 100u + 512u) / 1024u);

    for (;;) {
        uint32_t now = fm1_ms;
        fm1_wdt_feed();
        fm1_cpu1_check();
        sync_cpu1_state();
        usb_retry(now);

        if (usb.uboot_req) {
            boot_guard.pending = 0;
            boot_guard.failed  = 0;
            fm1_audio_stop();
            fm1_cpu1_stop();
            usb_detach();
            fm1_delay_ms(30);
            fm1_enter_uboot();
        }
        ota_service();
        cdc_poll(now);
        if (usb.ota_req) {
            usb.ota_req = 0;
            if (g_flash_ok) {
                fm1_audio_stop();
                mi_r = mi_w;
                RING_PUBLISH();
                sx_ready = 0;
                ota_session();
                /* Returned without committing: restore audio and UI cleanly */
                la_out_reset();
                la_out_prefill();
                audio_prime_and_start();
                fm1_ui_force_redraw();
            }
        }

        /* Priority 1: MIDI + real-time audio rendering into la_out ring. */
        {
            uint32_t mt0 = fm1_ticks();
            fm1_midi_drain_all();
            fm1_bench_note_midi((fm1_ticks() - mt0) / FM1_TICKS_PER_US);
        }
        handle_controls(now);
        pump_midi_and_audio();
        fm1_bench_tick(fm1_ms);

        /* Priority 2: MASTER volume pot — sample @ 20 Hz into 5-sample median, publish @ 10 Hz. */
        if (now - last_adc_ms >= 50u) {
            last_adc_ms = now;
            adc_phase ^= 1u;
            int32_t raw = fm1_an.con ? (int32_t)fm1_an.master : fm1_adc_read(FM1_ADC_MASTER);
            vol_apply_sample(raw, adc_phase == 0u);
            update_out_gain();
        }

        /* Priority 3: Update diagnostics & TFT UI (<= 25 Hz, deferred if audio buffer < 50%). */
        la_out_stats_t st;
        la_out_stats(&st);
        int throttle = la_out_ui_throttle();

        la32_diag.blocks          = st.blocks_rendered;
        la32_diag.underruns       = st.underruns;
        la32_diag.min_fill_frames = st.min_fill_frames;
        la32_diag.cpu1_on         = fm1_cpu1_on;
        la32_diag.cpu1_jobs       = fm1_cpu1_mb.jobs;
        la32_diag.cpu1_gave_up    = fm1_cpu1_gave_up;
        la32_diag.usb_midi_ev     = g_midi_usb_ev;
        la32_diag.usb_sysex_ev    = g_midi_usb_sx;
        la32_diag.uart_bytes      = g_midi_uart_bytes;
        la32_diag.sx_drops        = g_sx_drops;
        la32_diag.usb_config      = usb.config;
        la32_diag.mode            = la_get_mode();
        la32_diag.active_partials = la_active_partials();
        la32_diag.ms              = now;
        la32_diag.latency_mode    = la_out_get_latency();
        la32_diag.ui_frames       = g_ui_frames;

        /* Boot logo marquee across the empty 16-col channel level graph:
         * 200 ms empty lead-in, 68 shifts (50 ms/col = 3.4 s), 1200 ms empty tail -> idle. */
        uint32_t ui_period = boot_scroll ? 50u : 40u;
        if ((g_ui_frames == 1u || now - last_ui_ms >= ui_period) && !throttle) {
            last_ui_ms = now;
            if (g_ui_frames == 1u)
                boot_t0 = now;
            g_ui.ui_mode      = g_set.ui_mode;
            g_ui.mode         = la_get_mode();
            g_ui.latency      = la_out_get_latency();
            g_ui.analog       = g_set.analog;
            const uint8_t *sys = la_mem_system();
            g_ui.rev_mode     = sys[LA_SYS_REVERB_MODE] & 3u;
            g_ui.rev_time     = sys[LA_SYS_REVERB_TIME] & 7u;
            g_ui.rev_level    = sys[LA_SYS_REVERB_LEVEL] & 7u;
            g_ui.kb_chan      = g_set.kb_chan;
            g_ui.kb_oct       = g_set.kb_oct;
            g_ui.prog         = g_chan_prog[g_set.kb_chan & 15u];
            g_ui.usb_on       = (uint8_t)(usb.config && !usb.suspended);
            g_ui.cpu1_on      = fm1_cpu1_on;
            g_ui.throttle     = (uint8_t)throttle;
            g_ui.bank_ok      = (uint8_t)la32_diag.bank_ok;
            g_ui.partials     = (uint16_t)la_active_partials();
            g_ui.max_partials = (uint16_t)(g_ui.mode == LA_MODE_GM ? adapt_cap_max() : 32u);
            g_ui.buf_pct      = (uint16_t)(st.target_frames
                                ? ((st.fill_frames >= st.target_frames) ? 100u : (st.fill_frames * 100u / st.target_frames))
                                : 0u);
            g_ui.underruns    = st.underruns;
            la_part_levels(g_ui.part_lvl);
            uint8_t any_lvl = (g_ui.partials > 0u);
            for (uint32_t p = 0; p < LA_PARTS && !any_lvl; p++)
                if (g_ui.part_lvl[p] >= 8u) any_lvl = 1u;
            if (any_lvl) {
                g_note_seen = 1u;
                g_last_note_ms = now;
            }
            g_ui.playing = (g_note_seen && (now - g_last_note_ms < 3500u)) ? 1u : 0u;
            if (g_ui.playing)
                boot_scroll = 0u;
            if (boot_scroll) {
                const uint32_t lead = 4u, steps = UI_BOOT_LOGO_W + 15u, tail = 24u;
                uint32_t step = (now - boot_t0) / 50u;
                if (step >= lead + steps + tail) {
                    boot_scroll = 0u;
                } else if (step < lead) {
                    g_ui.boot_pos = -16;
                } else if (step < lead + steps) {
                    g_ui.boot_pos = (int16_t)(-15 + (int32_t)(step - lead));
                } else {
                    g_ui.boot_pos = (int16_t)UI_BOOT_LOGO_W;
                }
            }
            g_ui.boot_scroll = boot_scroll;
            const char *disp = la_display_text();
            strncpy(g_ui.lcd, disp, LA_DISPLAY_LEN);
            g_ui.lcd[LA_DISPLAY_LEN] = '\0';
            g_ui_stretch_t0 = fm1_ticks();
            fm1_ui_update(&g_ui, now);
            fm1_bench_note_ui((fm1_ticks() - g_ui_stretch_t0) / FM1_TICKS_PER_US);
            la32_diag.ui_frames = g_ui_frames;
        }

        if (!la32_diag.healthy && now > 2000u) {
            la32_diag.healthy  = 1;
            boot_guard.pending = 0;
            boot_guard.failed  = 0;
        }
    }
}

void fm1_cstart(void)
{
    uint32_t *s, *d, p3, src, wdt;
    fm1_cpu1_stop();
    fm1_time_init();
    fm1_reset_reason();
    p3 = fm1_boot.p3_rst;
    src = fm1_boot.rst_src;
    wdt = fm1_boot.wdt_con;
    fm1_wdt_arm(0x0D);
    if (boot_guard.magic != 0x4C413332u) {
        boot_guard.magic = 0x4C413332u;
        boot_guard.failed = 0;
        boot_guard.pending = 0;
    }
    if (boot_guard.pending)
        boot_guard.failed++;
    boot_guard.pending = 1;
    if (boot_guard.failed >= 2u) {
        boot_guard.failed = 0;
        boot_guard.pending = 0;
        fm1_enter_uboot();
    }
    fm1_irq_init();
    for (d = _bss_start; d < _bss_end; d++)
        *d = 0;
    for (s = _data_load, d = _data_start; d < _data_end; s++, d++)
        *d = *s;
    for (s = _rt_load, d = _rt_start; d < _rt_end; s++, d++)
        *d = *s;
    fm1_mailbox_clear();
    if (la32_diag.magic != LA32_DIAG_MAGIC) {
        memset(&la32_diag, 0, sizeof la32_diag);
        la32_diag.magic = LA32_DIAG_MAGIC;
    }
    la32_diag.boots++;
    la32_diag.halves = la32_diag.blocks = la32_diag.underruns = la32_diag.late_halves = 0;
    la32_diag.max_isr_us = la32_diag.bank_ok = la32_diag.hyb_ok = la32_diag.healthy = 0;
    la32_diag.fault_vec = la32_diag.usb_midi_ev = la32_diag.usb_sysex_ev = 0;
    la32_diag.uart_bytes = la32_diag.sx_drops = la32_diag.usb_config = 0;
    la32_diag.mode = la32_diag.active_partials = la32_diag.ms = 0;
    la32_diag.latency_mode = la32_diag.ui_frames = 0;
    la32_diag.settings_loaded = la32_diag.settings_saved = 0;
    fm1_guard_enable(FM1_GUARD_STACK | FM1_GUARD_WRITE | FM1_GUARD_BUS | FM1_GUARD_PC);
    fm1_boot.p3_rst = (uint8_t)p3;
    fm1_boot.rst_src = src;
    fm1_boot.wdt_con = (uint8_t)wdt;
    app_main();
    for (;;)
        ;
}
