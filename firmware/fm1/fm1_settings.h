/* Torn-write-safe CRC-32 settings persistence in Felucca's GLOB flash sector
 * (0x0FC000..0x0FF000, outside OTA/DATA/APP_SLOT).
 *
 * Ping-pong across two 4 KiB slots: Slot A (0x0FC000) and Slot B (0x0FD000).
 * On save, only the OLDER slot is erased and programmed with seq + 1 and CRC-32;
 * if power fails mid-write, boot recovers the intact previous slot.
 */
#ifndef FM1_SETTINGS_H
#define FM1_SETTINGS_H

#include <stdint.h>
#include <string.h>
#include "fm1_flash.h"
#include "fm1_xip.h"
#include "la.h"

#define FM1_SET_MAGIC   0x5332334Cu  /* "L32S" */
#define FM1_SET_VER     2u
#define FM1_SET_SLOT_A  0x000FC000u  /* FL_GLOB_LO */
#define FM1_SET_SLOT_B  0x000FD000u

enum {
    LED_MODE_DIM     = 0,  /* unselected usable buttons glow mid-dim (1/8 lit + 910 Hz dim floor, ~15%) */
    LED_MODE_BREATHE = 1,  /* unselected usable buttons breathe smoothly (~1.1 s) */
    LED_MODE_OFF     = 2   /* unselected buttons dark; only active toggles lit */
};

enum {
    AUDIO_OUT_ALL    = 0,  /* both FM-1 speaker/line-out (I2S) and USB audio (UAC) */
    AUDIO_OUT_DIRECT = 1,  /* FM-1 speaker/line-out (I2S) only; USB audio muted */
    AUDIO_OUT_USB    = 2   /* USB audio (UAC) only; FM-1 speaker/line-out (I2S) muted */
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t seq;
    uint8_t  ui_mode;       /* UI_MODE_MT (0) / UI_MODE_GM (1) / UI_MODE_AUTO (2) */
    uint8_t  latency;       /* LA_LATENCY_LOW / LA_LATENCY_PLAYBACK */
    uint8_t  analog;        /* 0 / 1 */
    uint8_t  rev_mode;      /* 0..3 */
    uint8_t  rev_time;      /* 0..7 */
    uint8_t  rev_level;     /* 0..7 */
    uint8_t  kb_chan;       /* 0..15 */
    int8_t   kb_oct;        /* -2..+2 */
    uint8_t  led_mode;      /* LED_MODE_DIM (0) / LED_MODE_BREATHE (1) / LED_MODE_OFF (2) */
    uint8_t  audio_out;     /* AUDIO_OUT_ALL (0) / AUDIO_OUT_DIRECT (1) / AUDIO_OUT_USB (2) */
    uint8_t  pad[6];
    uint32_t crc32;
} fm1_settings_t;

static uint32_t fm1_crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (uint32_t b = 0; b < 8u; b++)
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
    }
    return ~c;
}

static int fm1_settings_valid(const fm1_settings_t *s)
{
    if (s->magic != FM1_SET_MAGIC || s->version != FM1_SET_VER) return 0;
    uint32_t want = fm1_crc32((const uint8_t *)s, (uint32_t)(sizeof(*s) - sizeof(uint32_t)));
    return s->crc32 == want;
}

static void fm1_settings_defaults(fm1_settings_t *s)
{
    memset(s, 0, sizeof *s);
    s->magic     = FM1_SET_MAGIC;
    s->version   = FM1_SET_VER;
    s->seq       = 0;
    s->ui_mode   = 2u;  /* UI_MODE_AUTO (defaults to GM/GS, auto-switches on MT-32 / GM / GS SysEx) */
    s->latency   = LA_LATENCY_PLAYBACK;
    s->analog    = 1;
    s->rev_mode  = 0;
    s->rev_time  = 5;
    s->rev_level = 3;
    s->kb_chan   = 0;   /* MIDI ch 1 (GM/GS default; bumped to ch 2 in locked MT-32 mode) */
    s->kb_oct    = 0;
    s->led_mode  = LED_MODE_DIM;
    s->audio_out = AUDIO_OUT_ALL;
}

static int fm1_settings_load(fm1_settings_t *out, uint8_t *active_slot)
{
    fm1_settings_t a, b;
    memcpy(&a, fm1_xip_ptr(FM1_SET_SLOT_A), sizeof a);
    memcpy(&b, fm1_xip_ptr(FM1_SET_SLOT_B), sizeof b);
    int va = fm1_settings_valid(&a);
    int vb = fm1_settings_valid(&b);
    if (va && (!vb || a.seq >= b.seq)) {
        *out = a;
        if (out->led_mode  > LED_MODE_OFF)  out->led_mode  = LED_MODE_DIM;
        if (out->audio_out > AUDIO_OUT_USB) out->audio_out = AUDIO_OUT_ALL;
        if (active_slot) *active_slot = 0;
        return 1;
    }
    if (vb) {
        *out = b;
        if (out->led_mode  > LED_MODE_OFF)  out->led_mode  = LED_MODE_DIM;
        if (out->audio_out > AUDIO_OUT_USB) out->audio_out = AUDIO_OUT_ALL;
        if (active_slot) *active_slot = 1;
        return 1;
    }
    fm1_settings_defaults(out);
    if (active_slot) *active_slot = 1;   /* first save writes Slot A */
    return 0;
}

static int fm1_settings_save(fm1_settings_t *s, uint8_t *active_slot)
{
    uint8_t next = (uint8_t)((*active_slot) ^ 1u);
    uint32_t off = next ? FM1_SET_SLOT_B : FM1_SET_SLOT_A;
    uint32_t took = 0;

    s->magic   = FM1_SET_MAGIC;
    s->version = FM1_SET_VER;
    s->seq++;
    s->crc32   = fm1_crc32((const uint8_t *)s, (uint32_t)(sizeof(*s) - sizeof(uint32_t)));

    if (fl_erase4k(off, &took) != 0) return -1;
    if (fl_write(off, (const uint8_t *)s, sizeof *s) != 0) return -2;

    fm1_settings_t check;
    uint32_t f = irq_save();
    int rc = FL_FAR(fl_read_ram)(off, (uint8_t *)&check, sizeof check);
    irq_restore(f);
    if (rc != 0 || memcmp(&check, s, sizeof check) != 0) return -3;

    *active_slot = next;
    return 0;
}

#endif
