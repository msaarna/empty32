/* FM-1 live MIDI input layer (M9 Step 2):
 *   1. USB-MIDI channel/realtime packets (from Felucca usb.c's midi_in_q[MQ])
 *   2. USB-MIDI SysEx burst ring (16 KiB lock-free SPSC ring populated in
 *      TIMER5 immediately after usb_poll() for non-OTA synth SysEx: Roland 0x41,
 *      GM Universal Non-Realtime 0x7E, Universal Realtime 0x7F)
 *   3. TRS UART1 MIDI IN (31,250 baud RX DMA ring via fm1_uart1_midi_init/rx_take)
 *
 * USB-MIDI frames go atomically via la_midi_event(); TRS UART bytes feed
 * la_midi_byte() (separate framing, so simultaneous USB + TRS traffic never
 * interleaves inside a SysEx or corrupts running status).
 */
#ifndef FM1_MIDI_IN_H
#define FM1_MIDI_IN_H

#include <stdint.h>
#include <string.h>
#include "fm1_uart.h"
#include "la.h"

/* 16 KiB lock-free SPSC SysEx frame ring: absorbs >60 back-to-back 266-byte
 * MT-32 timbre dumps over USB-MIDI without dropping a byte. */
#define FM1_SX_RING_N 16384u
#define FM1_SX_MASK   (FM1_SX_RING_N - 1u)
#define FM1_UART_N    256u
#define FM1_UART_MASK (FM1_UART_N - 1u)

static uint8_t           g_sx_ring[FM1_SX_RING_N];
static volatile uint32_t g_sx_w, g_sx_r;
static volatile uint32_t g_sx_drops;

static volatile uint8_t  g_uart_ring[FM1_UART_N] __attribute__((aligned(16)));
static uint32_t          g_uart_pos;

static uint32_t          g_midi_usb_ev, g_midi_usb_sx, g_midi_uart_bytes, g_midi_ovf_cnt;

/* Optional hook for EMPTY-32 SysEx telemetry (F0 7D 45 32 ... F7). */
static void fm1_bench_handle_sysex(const uint8_t *msg, uint32_t len, uint32_t now_ms);

static inline void fm1_midi_in_init(void)
{
    g_sx_w = g_sx_r = g_sx_drops = 0;
    g_uart_pos = 0;
    g_midi_usb_ev = g_midi_usb_sx = g_midi_uart_bytes = g_midi_ovf_cnt = 0;
    memset((void *)g_uart_ring, 0, sizeof g_uart_ring);
    fm1_uart1_midi_init(g_uart_ring, FM1_UART_N);
}

/* Called from TIMER5 ISR right after usb_poll() whenever usb.c sets sx_ready.
 * Synth SysEx (0x41 Roland, 0x7E GM/Universal Non-RT, 0x7F Universal RT) is
 * moved into g_sx_ring immediately so sx_ready clears before the next poll;
 * Felucca M-UPGRADE SysEx (0x00 / 0x22) is left intact for ota_service(). */
static inline void fm1_usb_sysex_harvest_isr(void)
{
    if (!sx_ready)
        return;
    uint32_t plen = sx_frame_len;
    if (plen == 0u) {
        sx_ready = 0;
        return;
    }
    uint8_t mfg = sx_frame[0];
    if (mfg != 0x41u && mfg != 0x7Eu && mfg != 0x7Fu && mfg != 0x7Du)
        return;                                         /* leave for Felucca ota_service() */

    uint32_t flen = plen + 2u;                          /* F0 + payload + F7 */
    if (flen <= LA_SYSEX_MAX) {
        uint32_t need = 2u + flen;
        uint32_t r = g_sx_r;
        __asm__ volatile("csync" ::: "memory");
        uint32_t w = g_sx_w;
        if (FM1_SX_RING_N - (w - r) >= need) {
            g_sx_ring[w & FM1_SX_MASK] = (uint8_t)(flen & 0xFFu);
            g_sx_ring[(w + 1u) & FM1_SX_MASK] = (uint8_t)((flen >> 8) & 0xFFu);
            g_sx_ring[(w + 2u) & FM1_SX_MASK] = 0xF0u;
            for (uint32_t i = 0; i < plen; i++)
                g_sx_ring[(w + 3u + i) & FM1_SX_MASK] = sx_frame[i];
            g_sx_ring[(w + 3u + plen) & FM1_SX_MASK] = 0xF7u;
            RING_PUBLISH();
            g_sx_w = w + need;
        } else {
            g_sx_drops++;
        }
    } else {
        g_sx_drops++;
    }
    RING_PUBLISH();
    sx_ready = 0;
}

/* Drain USB-MIDI EP1 OUT before usb_poll() (up to 8 bulk packets per poll =
 * ~768 KB/s burst rate), harvesting synth SysEx immediately after EVERY 4-byte
 * USB-MIDI event packet. Leaves Felucca OTA SysEx untouched. */
static inline void fm1_usb_ep1_rx_fast(void)
{
    if (!usb.up || !usb.config)
        return;
    sie_wr(S_INDEX, 1);
    for (uint32_t burst = 0; burst < 8u; burst++) {
        uint32_t csr = sie_rd(S_RXCSR1) | (sie_rd(S_RXCSR2) << 8);
        if (!(csr & 1u))
            return;
        if (MQ - (mi_w - mi_r) < EP1_ROOM)
            return;
        if (FM1_SX_RING_N - (g_sx_w - g_sx_r) < 1024u)
            return;
        uint32_t n = sie_rd(S_RXCOUNT1) | (sie_rd(S_RXCOUNT2) << 8);
        if (n > 64u) n = 64u;
        fm1_usb_rx_sync();
        for (uint32_t i = 0; i + 3u < n; i += 4u) {
            uint32_t pkt = (uint32_t)ep1rx[i]
                         | ((uint32_t)ep1rx[i + 1u] << 8)
                         | ((uint32_t)ep1rx[i + 2u] << 16)
                         | ((uint32_t)ep1rx[i + 3u] << 24);
            midi_in_event(pkt);
            fm1_usb_sysex_harvest_isr();
        }
        usb.rx_pend = 0;
        usb.rx_pkts++;
        csr = (csr & ~0x164u) | 0x10u;
        sie_wr(S_RXCSR1, csr & 0xFFu);
        sie_wr(S_RXCSR2, csr >> 8);
    }
}

/* Main loop: drain all queued USB-MIDI channel events, USB-MIDI SysEx frames,
 * and TRS UART1 MIDI bytes into the engine before rendering the next 1 ms block. */
static void fm1_midi_drain_all(void)
{
    /* 1. USB-MIDI channel & realtime packets (from usb.c midi_in_q[]) */
    if (midi_in_overflow) {
        mi_r = mi_w;
        RING_PUBLISH();
        midi_in_overflow = 0;
        g_midi_ovf_cnt++;
        for (uint8_t ch = 0; ch < 16u; ch++) {
            uint8_t cc[3] = { (uint8_t)(0xB0u | ch), 123u, 0u };
            la_midi_event(cc, 3u);
        }
    }
    while (mi_r != mi_w) {
        uint32_t pkt = midi_in_q[mi_r & (MQ - 1u)];
        RING_PUBLISH();
        mi_r++;
        uint32_t cin = pkt & 0x0Fu;
        uint8_t msg[3] = {
            (uint8_t)((pkt >> 8) & 0xFFu),
            (uint8_t)((pkt >> 16) & 0xFFu),
            (uint8_t)((pkt >> 24) & 0xFFu)
        };
        uint32_t len = (cin == 0x0Fu) ? 1u : (cin == 0x0Cu || cin == 0x0Du) ? 2u : 3u;
        la_midi_event(msg, len);
        g_midi_usb_ev++;
    }

    /* 2. USB-MIDI SysEx frames (atomic F0..F7) */
    while (g_sx_r != g_sx_w) {
        static uint8_t sx_tmp[LA_SYSEX_MAX];
        uint32_t r = g_sx_r;
        uint32_t flen = (uint32_t)g_sx_ring[r & FM1_SX_MASK]
                      | ((uint32_t)g_sx_ring[(r + 1u) & FM1_SX_MASK] << 8);
        if (flen <= sizeof sx_tmp) {
            for (uint32_t i = 0; i < flen; i++)
                sx_tmp[i] = g_sx_ring[(r + 2u + i) & FM1_SX_MASK];
            RING_PUBLISH();
            g_sx_r = r + 2u + flen;
            if (flen >= 6u && sx_tmp[1] == 0x7Du && sx_tmp[2] == 0x45u && sx_tmp[3] == 0x32u) {
                fm1_bench_handle_sysex(sx_tmp, flen, fm1_ms);
            } else {
                la_midi_event(sx_tmp, flen);
                g_midi_usb_sx++;
            }
        } else {
            RING_PUBLISH();
            g_sx_r = g_sx_w;
            break;
        }
    }

    /* 3. TRS UART1 MIDI IN (DMA ring, 31,250 baud) */
    uint32_t n = fm1_uart1_rx_take();
    if (n > FM1_UART_N) n = FM1_UART_N;
    if (n) {
        __asm__ volatile("csync" ::: "memory");
        for (uint32_t i = 0; i < n; i++) {
            uint8_t b = g_uart_ring[g_uart_pos & FM1_UART_MASK];
            g_uart_pos++;
            la_midi_byte(b);
        }
        g_midi_uart_bytes += n;
    }
}

#endif
