/* ST7789 240x240 RGB565 TFT UI for EMPTY-32 on FM-1.
 *
 * Roland-inspired LCD aesthetic with 3 operating-mode themes:
 *   - EMPTY-32 MT    : emerald green backlight, solid olive unlit pads, yellow pixels
 *   - EMPTY-32 GM/GS : SC-55 orange backlight, solid amber unlit pads, black pixels
 *   - EMPTY-32 AUTO  : cobalt blue backlight, solid cerulean unlit pads, ice pixels
 *
 * Dual automatic view (zero framebuffer RAM, single 480-byte DMA row buffer):
 *   - IDLE view (no incoming MIDI for 3.5 s): large 14px / 21px status & patch cards
 *   - PLAYING view (active MIDI / voices): chunky 10-segment filled channel bar graph
 *     with floating peak hold (9 wide bars in MT-32, 16 bars in GM/GS) + 14px bottom row
 */
#ifndef FM1_UI_H
#define FM1_UI_H

#include <stdint.h>
#include <string.h>
#include "fm1_lcd_hw.h"
#include "fm1_time.h"
#include "fm1_irq.h"
#include "la.h"
#include "mt32_names.h"
#include "sc55_data.h"

#ifndef EMPTY32_VERSION_STR
#define EMPTY32_VERSION_STR "Version 1.0"
#endif

/* Operating mode selector (controlled by SELECT encoder / GLO button) */
enum {
    UI_MODE_MT   = 0,  /* locked MT-32 (green/yellow) */
    UI_MODE_GM   = 1,  /* locked GM/GS (orange/black) */
    UI_MODE_AUTO = 2   /* auto-switching MT-32 <-> GM/GS (blue/ice) */
};

/* RGB565 byte-swapped for big-endian ST7789 SPI stream */
#define UI_C(x) ((uint16_t)((((x) >> 8) | ((x) << 8)) & 0xFFFFu))

typedef struct {
    uint16_t bg;    /* LCD backlight fill */
    uint16_t pad;   /* solid unlit LCD cell / segment rectangle */
    uint16_t fg;    /* lit LCD pixel / primary text */
    uint16_t lbl;   /* silkscreen field label */
    uint16_t line;  /* etched divider / bezel hairline */
} ui_theme_t;

static const ui_theme_t ui_themes[3] = {
    /* UI_MODE_MT: emerald (#358D02) / olive-lime solid pad (#6BA806) / bright yellow (#EDFE0D) */
    { UI_C(0x3460), UI_C(0x6D40), UI_C(0xEFE1), UI_C(0xC741), UI_C(0x1AA0) },
    /* UI_MODE_GM: SC-55 orange (#FF6100, B=0 max saturation) / rich burnt-orange pad (#CE4900) / black */
    { UI_C(0xFB00), UI_C(0xCA40), UI_C(0x0000), UI_C(0x2040), UI_C(0x9180) },
    /* UI_MODE_AUTO: cobalt (#0E4FA8) / cerulean solid pad (#2979DE) / ice-white (#E6F9FF) */
    { UI_C(0x0A75), UI_C(0x2BDB), UI_C(0xEFDF), UI_C(0x9EDF), UI_C(0x018D) }
};

/* Compact 5x7 ASCII font (chars 0x20..0x7E = 95 glyphs x 5 bytes = 475 B .rodata).
 * Rendered proportionally by trimming leading/trailing empty columns. */
static const uint8_t ui_font5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00},
    {0x14,0x7F,0x14,0x7F,0x14}, {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62},
    {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00}, {0x00,0x1C,0x22,0x41,0x00},
    {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00},
    {0x20,0x10,0x08,0x04,0x02}, {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
    {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31}, {0x18,0x14,0x12,0x7F,0x10},
    {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00},
    {0x00,0x56,0x36,0x00,0x00}, {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14},
    {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06}, {0x32,0x49,0x79,0x41,0x3E},
    {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
    {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00},
    {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
    {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F},
    {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04},
    {0x40,0x40,0x40,0x40,0x40}, {0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78},
    {0x7F,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20}, {0x38,0x44,0x44,0x48,0x7F},
    {0x38,0x54,0x54,0x54,0x18}, {0x08,0x7E,0x09,0x01,0x02}, {0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7D,0x40,0x00}, {0x20,0x40,0x44,0x3D,0x00},
    {0x7F,0x10,0x28,0x44,0x00}, {0x00,0x41,0x7F,0x40,0x00}, {0x7C,0x04,0x18,0x04,0x78},
    {0x7C,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38}, {0x7C,0x14,0x14,0x14,0x08},
    {0x08,0x14,0x14,0x18,0x7C}, {0x7C,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20}, {0x3C,0x40,0x40,0x20,0x7C}, {0x1C,0x20,0x40,0x20,0x1C},
    {0x3C,0x40,0x30,0x40,0x3C}, {0x44,0x28,0x10,0x28,0x44}, {0x0C,0x50,0x50,0x50,0x3C},
    {0x44,0x64,0x54,0x4C,0x44}, {0x00,0x08,0x36,0x41,0x00}, {0x00,0x00,0x7F,0x00,0x00},
    {0x00,0x41,0x36,0x08,0x00}, {0x10,0x08,0x08,0x10,0x08}
};

/* Classic 12-char SC-55 / GM instrument names for GM/GS mode readout */
static const char *const ui_gm_names[128] = {
    "Piano 1",     "Piano 2",     "Piano 3",     "Honky-tonk",  "E.Piano 1",   "E.Piano 2",   "Harpsichord", "Clav.",
    "Celesta",     "Glockenspiel","Music Box",   "Vibraphone",  "Marimba",     "Xylophone",   "Tubular-bell","Santur",
    "Organ 1",     "Organ 2",     "Organ 3",     "Church Org.", "Reed Organ",  "Accordion",   "Harmonica",   "Bandoneon",
    "Nylon-str.G", "Steel-str.G", "Jazz Gt.",    "Clean Gt.",   "Muted Gt.",   "Overdrive G", "DistortionG", "Gt.Harmonic",
    "Acoustic Bs", "Fingered Bs", "Picked Bs.",  "Fretless Bs", "Slap Bass 1", "Slap Bass 2", "Synth Bass1", "Synth Bass2",
    "Violin",      "Viola",       "Cello",       "Contrabass",  "Tremolo Str", "Pizzicato",   "Harp",        "Timpani",
    "Strings",     "Slow String", "Syn.Strings1","Syn.Strings2","Choir Aahs",  "Voice Oohs",  "SynVox",      "OrchestraHt",
    "Trumpet",     "Trombone",    "Tuba",        "MutedTrumpet","French Horn", "Brass 1",     "Synth Brass1","Synth Brass2",
    "Soprano Sax", "Alto Sax",    "Tenor Sax",   "Baritone Sax","Oboe",        "EnglishHorn", "Bassoon",     "Clarinet",
    "Piccolo",     "Flute",       "Recorder",    "Pan Flute",   "Bottle Blow", "Shakuhachi",  "Whistle",     "Ocarina",
    "Square Wave", "Saw Wave",    "Syn.Calliope","Chiffer Lead","Charang",     "Solo Vox",    "5th SawWave", "Bass & Lead",
    "Fantasia",    "Warm Pad",    "Polysynth",   "Space Voice", "Bowed Glass", "Metal Pad",   "Halo Pad",    "Sweep Pad",
    "Ice Rain",    "Soundtrack",  "Crystal",     "Atmosphere",  "Brightness",  "Goblin",      "Echo Drops",  "Star Theme",
    "Sitar",       "Banjo",       "Shamisen",    "Koto",        "Kalimba",     "Bagpipe",     "Fiddle",      "Shanai",
    "Tinkle Bell", "Agogo",       "Steel Drums", "Woodblock",   "Taiko",       "Melo. Tom 1", "Synth Drum",  "Reverse Cym",
    "Gt.FretNois", "Breath Noise","Seashore",    "Bird",        "Telephone 1", "Helicopter",  "Applause",    "Gun Shot"
};

/* All 61 SC-55 GS Capital Variation tones (banks 1..16, sorted by GM program then bank).
 * Appended right after the 128 GM instruments (indices 128..188) in GM/GS browse mode.
 * Names come straight from sc_tones[tone].name (already in flash .rodata). */
#define UI_GS_VAR_COUNT 61u
#define UI_GM_TOTAL     (128u + UI_GS_VAR_COUNT)
typedef struct { uint8_t bank, prog; uint16_t tone; } ui_gs_entry_t;
static const ui_gs_entry_t ui_gs_vars[UI_GS_VAR_COUNT] = {
    {  8,   4,   5 }, {  8,   5,   7 }, {  8,   6,   9 }, {  8,  14,  18 },
    {  8,  16,  21 }, {  8,  17,  23 }, {  8,  19,  26 }, {  8,  21,  29 },
    {  8,  24,  33 }, {  8,  25,  35 }, { 16,  25,  36 }, {  8,  26,  38 },
    {  8,  27,  40 }, {  8,  28,  42 }, {  8,  30,  45 }, {  8,  31,  47 },
    {  8,  38,  55 }, {  8,  39,  57 }, {  8,  48,  67 }, {  8,  50,  70 },
    {  8,  61,  82 }, {  8,  62,  84 }, {  8,  63,  86 }, {  8,  80, 104 },
    {  8, 107, 132 }, {  8, 115, 141 }, {  8, 116, 143 }, {  8, 117, 145 },
    {  8, 118, 147 }, {  1, 120, 150 }, {  2, 120, 151 }, {  1, 121, 153 },
    {  1, 122, 155 }, {  2, 122, 156 }, {  3, 122, 157 }, {  4, 122, 158 },
    {  5, 122, 159 }, {  1, 123, 161 }, {  2, 123, 162 }, {  1, 124, 164 },
    {  2, 124, 165 }, {  3, 124, 166 }, {  4, 124, 167 }, {  5, 124, 168 },
    {  1, 125, 170 }, {  2, 125, 171 }, {  3, 125, 172 }, {  4, 125, 173 },
    {  5, 125, 174 }, {  6, 125, 175 }, {  7, 125, 176 }, {  8, 125, 177 },
    {  9, 125, 178 }, {  1, 126, 180 }, {  2, 126, 181 }, {  3, 126, 182 },
    {  4, 126, 183 }, {  5, 126, 184 }, {  1, 127, 186 }, {  2, 127, 187 },
    {  3, 127, 188 }
};

static void ui_gm_lookup(uint8_t idx, uint8_t *bank_out, uint8_t *prog_out, const char **name_out)
{
    if (idx < 128u) {
        if (bank_out) *bank_out = 0u;
        if (prog_out) *prog_out = idx;
        if (name_out) *name_out = ui_gm_names[idx];
    } else {
        uint32_t gi = (uint32_t)idx - 128u;
        if (gi >= UI_GS_VAR_COUNT) gi = 0u;
        const ui_gs_entry_t *e = &ui_gs_vars[gi];
        if (bank_out) *bank_out = e->bank;
        if (prog_out) *prog_out = e->prog;
        if (name_out) *name_out = sc_tones[e->tone].name;
    }
}

static uint16_t ui_row[240] __attribute__((aligned(4)));
static uint8_t  ui_cmd_buf[4] __attribute__((aligned(4)));
static void   (*g_ui_pump_fn)(void);
static uint8_t  g_ui_allow_pump;

static void fm1_ui_set_pump(void (*fn)(void)) { g_ui_pump_fn = fn; }

static void ui_cmd(uint8_t c, const uint8_t *d, uint32_t n)
{
    fm1_lcd_send_cmd(c);
    fm1_lcd_wait();
    fm1_lcd_deselect();
    if (!n) return;
    for (uint32_t i = 0; i < n; i++) ui_cmd_buf[i] = d[i];
    fm1_lcd_send_data(ui_cmd_buf, n);
    fm1_lcd_wait();
    fm1_lcd_deselect();
}

static void ui_window(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t x1 = x + w - 1u, y1 = y + h - 1u;
    uint8_t ca[4] = { (uint8_t)(x >> 8), (uint8_t)x, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    uint8_t ra[4] = { (uint8_t)(y >> 8), (uint8_t)y, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    ui_cmd(0x2Au, ca, 4u);
    ui_cmd(0x2Bu, ra, 4u);
    ui_cmd(0x2Cu, NULL, 0u);
}

static void ui_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint16_t col)
{
    if (!w || !h || x >= 240u || y >= 240u) return;
    if (x + w > 240u) w = 240u - x;
    if (y + h > 240u) h = 240u - y;
    for (uint32_t i = 0; i < w; i++) ui_row[i] = col;
    ui_window(x, y, w, h);
    for (uint32_t i = 0; i < h; i++) {
        fm1_lcd_send_data(ui_row, w * 2u);
        fm1_lcd_wait();
        fm1_lcd_deselect();
        if (g_ui_allow_pump && g_ui_pump_fn && ((i & 3u) == 3u))
            g_ui_pump_fn();
    }
}

static void ui_bar(uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t fill, uint16_t fg, uint16_t bg)
{
    if (fill > w) fill = w;
    if (fill) ui_rect(x, y, fill, h, fg);
    if (fill < w) ui_rect(x + fill, y, w - fill, h, bg);
}

/* Return trimmed column range [lo..hi] for proportional kerning (space returns 0). */
static uint32_t ui_glyph_span(uint8_t ch, uint32_t *lo, uint32_t *hi)
{
    if (ch <= 0x20u || ch > 0x7Eu) { *lo = 0; *hi = 0; return 0; }
    const uint8_t *g = ui_font5x7[ch - 0x20u];
    uint32_t a = 0, b = 4;
    while (a < 5u && g[a] == 0) a++;
    if (a == 5u) { *lo = 0; *hi = 0; return 0; }
    while (b > a && g[b] == 0) b--;
    *lo = a; *hi = b;
    return (b - a) + 1u;
}

static uint32_t ui_measure_text(const char *s, uint32_t sx)
{
    uint32_t w = 0;
    for (uint32_t i = 0; s[i]; i++) {
        uint32_t lo, hi;
        uint32_t cw = ui_glyph_span((uint8_t)s[i], &lo, &hi);
        if (i) w += sx;
        w += (cw ? cw : 3u) * sx;
    }
    return w;
}

/* Render proportionally kerned text inside a filled rectangle pad (x, y, w, h).
 * align: 0 = left (4px inset), 1 = centered, 2 = right (4px inset),
 *        3 = right (1px inset), 4 = left (1px inset).
 * Flicker-free: streams the entire pad in a single ST7789 window transfer. */
static void ui_pad_text(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        const char *s, uint32_t sx, uint32_t sy, uint32_t align,
                        uint16_t fg, uint16_t bg)
{
    if (!w || !h || x >= 240u || y >= 240u) return;
    if (x + w > 240u) w = 240u - x;
    if (y + h > 240u) h = 240u - y;
    uint32_t tw = ui_measure_text(s, sx);
    uint32_t th = 7u * sy;
    uint32_t ox = 4u;
    if (align == 1u) ox = (w > tw) ? ((w - tw) / 2u) : 0u;
    else if (align == 2u) ox = (w > tw + 4u) ? (w - tw - 4u) : 0u;
    else if (align == 3u) ox = (w > tw + 1u) ? (w - tw - 1u) : 0u;
    else if (align == 4u) ox = 1u;
    uint32_t oy = (h > th) ? ((h - th) / 2u) : 0u;

    ui_window(x, y, w, h);
    for (uint32_t py = 0; py < h; py++) {
        for (uint32_t i = 0; i < w; i++) ui_row[i] = bg;
        if (py >= oy && py < oy + th) {
            uint32_t gr = (py - oy) / sy;
            uint32_t cx = ox;
            for (uint32_t i = 0; s[i] && cx < w; i++) {
                uint8_t ch = (uint8_t)s[i];
                uint32_t lo, hi;
                uint32_t cw = ui_glyph_span(ch, &lo, &hi);
                if (!cw) {
                    cx += 3u * sx;
                } else {
                    const uint8_t *g = ui_font5x7[ch - 0x20u];
                    for (uint32_t c = lo; c <= hi && cx < w; c++) {
                        uint16_t col = ((g[c] >> gr) & 1u) ? fg : bg;
                        for (uint32_t k = 0; k < sx && cx < w; k++) ui_row[cx++] = col;
                    }
                }
                cx += sx;
            }
        }
        fm1_lcd_send_data(ui_row, w * 2u);
        fm1_lcd_wait();
        fm1_lcd_deselect();
        if (g_ui_allow_pump && g_ui_pump_fn && ((py & 3u) == 3u))
            g_ui_pump_fn();
    }
}

static void ui_u32_str(char *dst, uint32_t v, uint32_t width)
{
    for (uint32_t i = width; i > 0; i--) {
        dst[i - 1u] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    dst[width] = '\0';
}

/* ---- UI state & dirty tracking ---- */
#define UI_BAR_SEGS    10u /* 10 chunky solid segments (6px block + 1px gap = 69px) */
#define UI_BOOT_LOGO_W 53u /* "EMPTY 32" 53x6 bitmap from empty32.png (bit 5 = top, bit 0 = bottom) */

static const uint8_t ui_boot_logo[UI_BOOT_LOGO_W] = {
    0x3Fu, 0x3Fu, 0x29u, 0x29u, 0x29u, 0x21u, 0x00u, 0x3Fu, 0x3Fu, 0x18u, 0x0Cu, 0x18u,
    0x3Fu, 0x3Fu, 0x00u, 0x3Fu, 0x3Fu, 0x24u, 0x24u, 0x3Cu, 0x18u, 0x00u, 0x20u, 0x20u,
    0x3Fu, 0x3Fu, 0x20u, 0x20u, 0x00u, 0x30u, 0x38u, 0x0Fu, 0x0Fu, 0x38u, 0x30u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x22u, 0x23u, 0x29u, 0x3Du, 0x37u, 0x22u, 0x00u, 0x11u,
    0x33u, 0x27u, 0x2Du, 0x39u, 0x11u
};

typedef struct {
    uint8_t  ui_mode;          /* UI_MODE_MT / UI_MODE_GM / UI_MODE_AUTO */
    uint8_t  mode;             /* active engine: LA_MODE_MT32 / LA_MODE_GM */
    uint8_t  playing;          /* 1 = live MIDI bar graph view, 0 = big-font idle view */
    uint8_t  boot_scroll;      /* 1 = boot logo scrolling across 16-col level graph */
    int16_t  boot_pos;         /* logo column index shown at bar col 0 (-16..53) */
    uint8_t  latency;          /* LA_LATENCY_LOW / LA_LATENCY_PLAYBACK */
    uint8_t  analog;           /* 0 / 1 */
    uint8_t  rev_mode, rev_time, rev_level;
    uint8_t  kb_chan;          /* 0..15 */
    int8_t   kb_oct;           /* -2..+2 */
    uint8_t  prog;             /* 0..127 */
    uint8_t  vol_pct;          /* 0..100 */
    uint8_t  usb_on, cpu1_on, throttle, bank_ok;
    uint16_t partials, max_partials;
    uint16_t buf_pct;          /* 0..100 */
    uint32_t underruns;
    uint8_t  part_lvl[LA_PARTS];
    char     lcd[LA_DISPLAY_LEN + 1];
    char     toast[24];
    uint32_t toast_until_ms;
} fm1_ui_state_t;

static fm1_ui_state_t g_ui_prev;
static uint8_t        g_ui_inited;
static uint32_t       g_ui_frames;
static uint16_t       g_bar_mask[LA_PARTS];
static uint8_t        g_bar_peak[LA_PARTS];
static uint32_t       g_bar_hold_ms[LA_PARTS];
static uint8_t        g_prev_show_bars;
static uint8_t        g_prev_bar_mode;
static uint8_t        g_cur_theme;

static const ui_theme_t *ui_theme_active(void)
{
    return &ui_themes[g_cur_theme < 3u ? g_cur_theme : 0u];
}

/* Draw one chunky solid segmented vertical meter column from a 10-bit segment mask
 * (bit 9 = top segment .. bit 0 = bottom segment; 6px block + 1px gap = 69px). */
static void ui_draw_bar_mask(uint32_t col_idx, uint32_t n_cols, uint16_t mask,
                             const ui_theme_t *th)
{
    uint32_t col_w = (n_cols <= 9u) ? 22u : 12u;
    uint32_t pitch = (n_cols <= 9u) ? 25u : 14u;
    uint32_t x0 = 9u + col_idx * pitch;
    uint32_t y_top = 77u;
    uint32_t total_h = UI_BAR_SEGS * 7u - 1u;   /* 69 px: y = 77..145 */

    ui_window(x0, y_top, col_w, total_h);
    for (uint32_t s = 0; s < UI_BAR_SEGS; s++) {
        uint32_t seg = (UI_BAR_SEGS - 1u) - s;  /* 9 at top .. 0 at bottom */
        uint16_t c = ((mask >> seg) & 1u) ? th->fg : th->pad;
        for (uint32_t i = 0; i < col_w; i++) ui_row[i] = c;
        for (uint32_t r = 0; r < 6u; r++) {
            fm1_lcd_send_data(ui_row, col_w * 2u);
            fm1_lcd_wait();
            fm1_lcd_deselect();
        }
        if (s + 1u < UI_BAR_SEGS) {
            for (uint32_t i = 0; i < col_w; i++) ui_row[i] = th->bg;
            fm1_lcd_send_data(ui_row, col_w * 2u);
            fm1_lcd_wait();
            fm1_lcd_deselect();
        }
        if (g_ui_allow_pump && g_ui_pump_fn && ((s & 1u) == 1u))
            g_ui_pump_fn();
    }
}

/* Redraw the active playing view middle chrome (bar graph frame, ghost blocks, labels). */
static void ui_paint_playing_zone(uint8_t engine_mode, const ui_theme_t *th)
{
    uint32_t n_cols = (engine_mode == LA_MODE_GM) ? 16u : 9u;
    ui_rect(0, 65, 240, 155, th->bg);
    ui_pad_text(6, 65, 92, 9, "LEVEL", 1, 1, 0, th->lbl, th->bg);
    ui_pad_text(114, 65, 120, 9, (n_cols == 16u) ? "CH 1-16" : "PART 1-8 + R",
                1, 1, 2, th->lbl, th->bg);
    for (uint32_t i = 0; i < n_cols; i++)
        ui_draw_bar_mask(i, n_cols, 0u, th);
    ui_rect(6, 148, 228, 1, th->line);

    uint32_t col_w = (n_cols <= 9u) ? 22u : 12u;
    uint32_t pitch = (n_cols <= 9u) ? 25u : 14u;
    for (uint32_t i = 0; i < n_cols; i++) {
        char lb[4];
        if (n_cols == 9u && i == 8u) {
            lb[0] = 'R'; lb[1] = '\0';
        } else if (i + 1u < 10u) {
            lb[0] = (char)('1' + i); lb[1] = '\0';
        } else {
            lb[0] = '1'; lb[1] = (char)('0' + (i + 1u - 10u)); lb[2] = '\0';
        }
        ui_pad_text(9u + i * pitch, 151u, col_w, 9u, lb, 1, 1, 1, th->lbl, th->bg);
    }
    ui_rect(6, 163, 228, 1, th->line);
    memset(g_bar_mask, 0, sizeof g_bar_mask);
    memset(g_bar_peak, 0, sizeof g_bar_peak);
    memset(g_bar_hold_ms, 0, sizeof g_bar_hold_ms);
}

/* Redraw the idle view middle chrome (clean canvas for big 14px/21px cards). */
static void ui_paint_idle_zone(const ui_theme_t *th)
{
    ui_rect(0, 65, 240, 155, th->bg);
    /* Hero patch card bezel (y = 67..127) */
    ui_rect(6, 67, 228, 60, th->line);
    ui_rect(7, 68, 226, 58, th->pad);
}

/* Paint full static chrome for a theme (backlight, header rule, LCD bezel, footer rule). */
static void ui_paint_chrome(uint8_t ui_mode, uint8_t engine_mode, uint8_t playing)
{
    g_cur_theme = ui_mode < 3u ? ui_mode : 0u;
    const ui_theme_t *th = ui_theme_active();

    ui_rect(0, 0, 240, 240, th->bg);
    ui_rect(6, 28, 228, 1, th->line);

    /* SysEx LCD window bezel (y = 31..63) */
    ui_rect(6, 31, 228, 32, th->line);
    ui_rect(7, 32, 226, 30, th->pad);

    if (playing)
        ui_paint_playing_zone(engine_mode, th);
    else
        ui_paint_idle_zone(th);

    /* Footer divider & large 14px legend */
    ui_rect(6, 220, 228, 1, th->line);
    ui_pad_text(6, 222, 228, 16, "SEL:MODE  FX:LAT  HOM:PNC  SAV", 1, 2, 1, th->lbl, th->bg);
}

static void fm1_ui_init(uint8_t init_ui_mode, uint8_t init_engine_mode)
{
    static const uint8_t colmod = 0x55u, madctl = 0x00u;
    fm1_lcd_hw_init();
    fm1_delay_ms(50);
    ui_cmd(0x01u, NULL, 0u);   /* SWRESET */
    fm1_delay_ms(150);         /* ST7789V requires >= 120 ms after SWRESET */
    ui_cmd(0x11u, NULL, 0u);   /* SLPOUT */
    fm1_delay_ms(120);         /* ST7789V requires >= 120 ms after SLPOUT */
    ui_cmd(0x3Au, &colmod, 1u);
    ui_cmd(0x36u, &madctl, 1u);
    ui_cmd(0x21u, NULL, 0u);   /* INVON (IPS panel) */
    ui_cmd(0x13u, NULL, 0u);   /* NORON */
    fm1_lcd_baud(4u);

    ui_paint_chrome(init_ui_mode, LA_MODE_GM, 1u);
    ui_cmd(0x29u, NULL, 0u);   /* DISPON after GRAM is painted */
    memset(&g_ui_prev, 0xFF, sizeof g_ui_prev);
    g_ui_prev.ui_mode  = init_ui_mode;
    g_ui_prev.mode     = init_engine_mode;
    g_ui_prev.playing  = 0u;
    g_prev_show_bars   = 1u;
    g_prev_bar_mode    = LA_MODE_GM;
    g_ui_prev.lcd[0]   = 1;    /* sentinel: forces initial LCD draw */
    g_ui_prev.toast[0] = '\0';
    g_ui_inited = 1;
    g_ui_frames = 1;
    fm1_lcd_backlight(1);
}

static void fm1_ui_boot_stage(const char *msg)
{
    if (!g_ui_inited) return;
    const ui_theme_t *th = ui_theme_active();
    ui_pad_text(7, 32, 226, 30, msg, 1u, 2u, 1u, th->fg, th->pad);
}

static void ui_hex32(char *dst, uint32_t v)
{
    static const char hx[16] = "0123456789ABCDEF";
    for (uint32_t i = 0; i < 8u; i++)
        dst[i] = hx[(v >> (28u - 4u * i)) & 15u];
    dst[8] = '\0';
}

static void fm1_ui_crash_screen(const fm1_crash_t *c)
{
    const uint16_t bg = UI_C(0xB000);   /* deep red */
    const uint16_t fg = UI_C(0xFFFF);   /* white */
    const uint16_t pd = UI_C(0x7800);   /* darker red pad */
    if (!g_ui_inited) {
        static const uint8_t colmod = 0x55u, madctl = 0x00u;
        fm1_lcd_hw_init();
        fm1_delay_ms(50);
        ui_cmd(0x01u, NULL, 0u);
        fm1_delay_ms(150);
        ui_cmd(0x11u, NULL, 0u);
        fm1_delay_ms(120);
        ui_cmd(0x3Au, &colmod, 1u);
        ui_cmd(0x36u, &madctl, 1u);
        ui_cmd(0x21u, NULL, 0u);
        ui_cmd(0x13u, NULL, 0u);
        fm1_lcd_baud(4u);
        ui_cmd(0x29u, NULL, 0u);
        fm1_lcd_backlight(1);
    }
    ui_rect(0, 0, 240, 240, bg);
    ui_pad_text(8, 8, 224, 24, "EMPTY-32 CRASH", 2, 2, 1, fg, pd);
    if (!c) return;
    const char *labels[7] = { "VEC ", "PC  ", "RET ", "EMU ", "DBG ", "SP  ", "PSR " };
    uint32_t vals[7] = { c->vec, c->pc, c->rets, c->emu, c->dbg, c->sp, c->psr };
    for (uint32_t i = 0; i < 7u; i++) {
        char line[16];
        memcpy(line, labels[i], 4u);
        ui_hex32(line + 4, vals[i]);
        ui_pad_text(8, 40u + i * 26u, 224, 22, line, 2, 2, 0, fg, pd);
    }
}

static void fm1_ui_force_redraw(void)
{
    memset(&g_ui_prev, 0xFF, sizeof g_ui_prev);
    g_ui_prev.lcd[0]   = 1;
    g_ui_prev.toast[0] = '\0';
}

/* Full-screen OTA progress & error status (called from main.c ota_show). */
static void fm1_ui_ota_progress(uint32_t step, int32_t code)
{
    static const char *const sname[6] = {
        "WAIT...", "1: PACKAGE", "2: CHECK", "3: LOADER", "4: CONFIRM", "5: RESTART"
    };
    const ui_theme_t *th = ui_theme_active();
    if (step <= 1u || step == 9u) {
        ui_rect(0, 0, 240, 240, th->bg);
        ui_pad_text(10, 24, 220, 34, "OTA UPDATE", 2, 3, 1, th->fg, th->pad);
    }
    if (step < 9u) {
        const char *lbl = (step < 6u) ? sname[step] : "WORKING...";
        ui_pad_text(10, 96, 220, 34, lbl, 2, 2, 1, th->fg, th->pad);
        uint32_t fill = (step * 42u);
        if (fill > 212u) fill = 212u;
        ui_bar(14, 152, 212, 18, fill, th->fg, th->pad);
    } else {
        char eb[20] = "OTA ERR -00";
        int32_t v = code < 0 ? -code : code;
        if (code >= 0) {
            memcpy(eb, "OTA DONE", 9u);
        } else {
            eb[9]  = (char)('0' + ((v / 10) % 10));
            eb[10] = (char)('0' + (v % 10));
            eb[11] = '\0';
        }
        ui_pad_text(10, 96, 220, 34, eb, 2, 2, 1, th->fg, th->pad);
        ui_bar(14, 152, 212, 18, 212u, th->fg, th->pad);
        fm1_delay_ms(1500);
    }
}

/* Copy src into dst, truncating cleanly on character boundaries (with "..")
 * so proportional text at scale sx fits within max_px. */
static void ui_truncate_text(char *dst, const char *src, uint32_t cap, uint32_t sx, uint32_t max_px)
{
    uint32_t n = 0;
    while (src && src[n] && n + 1u < cap) {
        dst[n] = src[n];
        n++;
    }
    dst[n] = '\0';
    if (ui_measure_text(dst, sx) <= max_px) return;
    while (n > 0u) {
        n--;
        dst[n] = '\0';
        if (n + 3u <= cap) {
            dst[n]     = '.';
            dst[n + 1] = '.';
            dst[n + 2] = '\0';
            if (ui_measure_text(dst, sx) <= max_px) return;
            dst[n] = '\0';
        }
    }
}

static void ui_trim_lcd(char *dst, const char *src, uint32_t max_len)
{
    uint32_t len = 0;
    while (len < max_len && src[len]) len++;
    uint32_t a = 0;
    while (a < len && src[a] == ' ') a++;
    uint32_t b = len;
    while (b > a && src[b - 1u] == ' ') b--;
    uint32_t n = b - a;
    for (uint32_t i = 0; i < n; i++) dst[i] = src[a + i];
    dst[n] = '\0';
}

static void ui_fmt_reverb(char *dst, uint8_t mode, uint8_t tim, uint8_t lvl)
{
    static const char *const rnames[4] = { "ROOM", "HALL", "PLAT", "DLY" };
    const char *rn = rnames[mode & 3u];
    uint32_t k = 0;
    while (rn[k]) { dst[k] = rn[k]; k++; }
    dst[k++] = ' ';
    dst[k++] = 'T'; dst[k++] = (char)('0' + (tim & 7u));
    dst[k++] = 'L'; dst[k++] = (char)('0' + (lvl & 7u));
    dst[k] = '\0';
}

static void fm1_ui_update(const fm1_ui_state_t *cur, uint32_t now_ms)
{
    if (!g_ui_inited) return;
    g_ui_allow_pump = 1;
    int drew = 0;
    uint8_t show_bars = (uint8_t)(cur->playing || cur->boot_scroll);
    uint8_t bar_mode  = cur->boot_scroll ? LA_MODE_GM : cur->mode;
    int theme_changed    = (cur->ui_mode != g_ui_prev.ui_mode);
    int engine_changed   = (cur->mode != g_ui_prev.mode);
    int view_changed     = (show_bars != g_prev_show_bars);
    int bar_mode_changed = (bar_mode != g_prev_bar_mode);

    if (theme_changed) {
        ui_paint_chrome(cur->ui_mode, bar_mode, show_bars);
        memset(&g_ui_prev, 0xFF, sizeof g_ui_prev);
        g_ui_prev.lcd[0]   = 1;
        g_ui_prev.toast[0] = '\0';
        g_prev_show_bars   = show_bars;
        g_prev_bar_mode    = bar_mode;
        drew = 1;
    } else if (view_changed) {
        const ui_theme_t *th = ui_theme_active();
        if (show_bars)
            ui_paint_playing_zone(bar_mode, th);
        else
            ui_paint_idle_zone(th);
        g_prev_show_bars = show_bars;
        g_prev_bar_mode  = bar_mode;
        drew = 1;
    } else if (bar_mode_changed && show_bars) {
        ui_paint_playing_zone(bar_mode, ui_theme_active());
        g_prev_bar_mode = bar_mode;
        drew = 1;
    }

    const ui_theme_t *th = ui_theme_active();
    int zone_dirty = theme_changed || view_changed || (bar_mode_changed && show_bars);

    /* 1. Header: EMPTY-32 title pad + bold 2x2 right badge (MT/GM in AUTO, 2C/1C locked) */
    if (theme_changed || engine_changed ||
        cur->usb_on != g_ui_prev.usb_on || cur->cpu1_on != g_ui_prev.cpu1_on) {
        const char *title = (cur->ui_mode == UI_MODE_GM)   ? "EMPTY-32 GM/GS"
                          : (cur->ui_mode == UI_MODE_AUTO) ? "EMPTY-32 AUTO"
                                                           : "EMPTY-32 MT";
        ui_pad_text(6, 3, 172, 22, title, 2, 2, 0, th->fg, th->pad);

        const char *badge;
        if (cur->ui_mode == UI_MODE_AUTO)
            badge = (cur->mode == LA_MODE_GM) ? "GM" : "MT";
        else
            badge = cur->cpu1_on ? "2C" : "1C";
        ui_pad_text(182, 3, 52, 22, badge, 2, 2, 1, th->fg, th->pad);

        g_ui_prev.ui_mode = cur->ui_mode;
        g_ui_prev.mode    = cur->mode;
        g_ui_prev.usb_on  = cur->usb_on;
        g_ui_prev.cpu1_on = cur->cpu1_on;
        drew = 1;
    }

    /* 2. SysEx Display Window (MT-32 20-char or SC-55 32-char; Version string during boot) */
    if (theme_changed || engine_changed || cur->boot_scroll != g_ui_prev.boot_scroll ||
        cur->bank_ok != g_ui_prev.bank_ok ||
        strncmp(cur->lcd, g_ui_prev.lcd, LA_DISPLAY_LEN) != 0) {
        char trimmed[LA_DISPLAY_LEN + 1];
        ui_trim_lcd(trimmed, cur->lcd, LA_DISPLAY_LEN);
        const char *shown = trimmed[0] ? trimmed
                          : (!cur->bank_ok ? "NO BANK - RUN OTA"
                          : (cur->boot_scroll ? EMPTY32_VERSION_STR
                          : (cur->mode == LA_MODE_GM ? "* GM/GS READY *" : "*  MT READY  *")));
        uint32_t sx = (ui_measure_text(shown, 2u) <= 218u) ? 2u : 1u;
        ui_pad_text(7, 32, 226, 30, shown, sx, 2u, 1u, th->fg, th->pad);
        memcpy(g_ui_prev.lcd, cur->lcd, LA_DISPLAY_LEN + 1u);
        g_ui_prev.bank_ok     = cur->bank_ok;
        g_ui_prev.boot_scroll = cur->boot_scroll;
        drew = 1;
    }

    uint8_t gs_bank = 0u;
    uint32_t disp_prog = (cur->prog & 127u) + 1u;
    const char *patch_name;
    if (cur->mode == LA_MODE_GM) {
        uint8_t idx = (cur->prog < UI_GM_TOTAL) ? cur->prog : 0u;
        ui_gm_lookup(idx, &gs_bank, NULL, &patch_name);
        disp_prog = (uint32_t)idx + 1u;
    } else {
        patch_name = mt32_preset_names[cur->prog & 127u];
    }

    if (show_bars) {
        /* ---- ACTIVE PLAYING / BOOT LOGO VIEW: 10-seg bar graph + 14px bottom status ---- */
        if (cur->boot_scroll) {
            for (uint32_t c = 0; c < 16u; c++) {
                int32_t lx = (int32_t)cur->boot_pos + (int32_t)c;
                uint16_t mask = (lx >= 0 && lx < (int32_t)UI_BOOT_LOGO_W)
                                ? (uint16_t)((uint16_t)ui_boot_logo[lx] << 2)
                                : 0u;
                if (mask != g_bar_mask[c]) {
                    ui_draw_bar_mask(c, 16u, mask, th);
                    g_bar_mask[c] = mask;
                    drew = 1;
                }
            }
        } else {
            uint32_t n_cols = (cur->mode == LA_MODE_GM) ? 16u : 9u;
            for (uint32_t c = 0; c < n_cols; c++) {
                uint8_t lv = cur->part_lvl[c];
                uint8_t lit = (lv >= 8u) ? (uint8_t)(((uint32_t)lv * UI_BAR_SEGS + 240u) / 255u) : 0u;
                if (lit > UI_BAR_SEGS) lit = UI_BAR_SEGS;

                uint8_t pk = g_bar_peak[c];
                if (lit >= pk) {
                    pk = lit;
                    g_bar_hold_ms[c] = now_ms + 360u;
                } else if (pk > 0u && now_ms >= g_bar_hold_ms[c]) {
                    pk--;
                    g_bar_hold_ms[c] = now_ms + 70u;
                }
                g_bar_peak[c] = pk;

                uint16_t mask = (lit >= UI_BAR_SEGS) ? 0x3FFu : (uint16_t)((1u << lit) - 1u);
                if (pk > 0u && pk <= UI_BAR_SEGS)
                    mask |= (uint16_t)(1u << (pk - 1u));
                if (mask != g_bar_mask[c]) {
                    ui_draw_bar_mask(c, n_cols, mask, th);
                    g_bar_mask[c] = mask;
                    drew = 1;
                }
            }
        }

        /* Bottom Row 1 (y=167..190): Patch (bold 2x2 truncated) + CH (2x2 bold) */
        if (zone_dirty || engine_changed ||
            cur->kb_chan != g_ui_prev.kb_chan || cur->prog != g_ui_prev.prog) {
            char raw[24], pline[24];
            ui_u32_str(raw, disp_prog, 3u);
            raw[3] = ' ';
            uint32_t k = 4u;
            for (uint32_t i = 0; i < 16u && patch_name && patch_name[i]; i++)
                raw[k++] = patch_name[i];
            raw[k] = '\0';
            ui_truncate_text(pline, raw, sizeof pline, 2u, 148u);
            ui_pad_text(6, 167, 156, 23, pline, 2, 2, 0, th->fg, th->pad);

            char chs[8] = "CH00";
            ui_u32_str(chs + 2, cur->kb_chan + 1u, 2u);
            ui_pad_text(166, 167, 68, 23, chs, 2, 2, 1, th->fg, th->pad);
            g_ui_prev.kb_chan = cur->kb_chan;
            g_ui_prev.prog    = cur->prog;
            drew = 1;
        }

        /* Bottom Row 2 (y=194..217): Latency (2x2) + Voices (2x2) + Vol (2x2) */
        if (zone_dirty || cur->latency != g_ui_prev.latency) {
            ui_pad_text(6, 194, 82, 23,
                        (cur->latency == LA_LATENCY_LOW) ? "12ms" : "64ms",
                        2, 2, 1, th->fg, th->pad);
            g_ui_prev.latency = cur->latency;
            drew = 1;
        }
        if (zone_dirty || cur->partials != g_ui_prev.partials) {
            char vb[4];
            ui_u32_str(vb, cur->partials, cur->partials >= 10u ? 2u : 1u);
            ui_pad_text(92, 194, 30, 23, vb, 2, 2, 3, th->fg, th->pad);
            g_ui_prev.partials = cur->partials;
            drew = 1;
        }
        if (zone_dirty || cur->max_partials != g_ui_prev.max_partials) {
            uint32_t mp = cur->max_partials ? cur->max_partials : 32u;
            char mb[5];
            mb[0] = '/';
            ui_u32_str(mb + 1, mp, 2u);
            ui_pad_text(122, 194, 40, 23, mb, 2, 2, 4, th->fg, th->pad);
            g_ui_prev.max_partials = cur->max_partials;
            drew = 1;
        }
        if (zone_dirty || cur->vol_pct != g_ui_prev.vol_pct) {
            char vl[8];
            if (cur->vol_pct >= 100u) {
                memcpy(vl, "100%", 5u);
            } else {
                ui_u32_str(vl, cur->vol_pct, 2u);
                vl[2] = '%'; vl[3] = '\0';
            }
            ui_pad_text(166, 194, 68, 23, vl, 2, 2, 1, th->fg, th->pad);
            g_ui_prev.vol_pct = cur->vol_pct;
            drew = 1;
        }
    } else {
        /* ---- IDLE / BROWSE VIEW: giant 14px & 21px cards for effortless legibility ---- */
        if (zone_dirty || engine_changed ||
            cur->kb_chan != g_ui_prev.kb_chan || cur->prog != g_ui_prev.prog) {
            char hdr[24];
            if (gs_bank > 0u) {
                memcpy(hdr, "CH 00  GS 000 B00", 18u);
                ui_u32_str(hdr + 3, cur->kb_chan + 1u, 2u);
                hdr[5] = ' ';
                ui_u32_str(hdr + 10, disp_prog, 3u);
                hdr[13] = ' ';
                ui_u32_str(hdr + 15, gs_bank, 2u);
            } else {
                memcpy(hdr, "CH 00   PATCH 000", 18u);
                ui_u32_str(hdr + 3, cur->kb_chan + 1u, 2u);
                hdr[5] = ' ';
                ui_u32_str(hdr + 14, disp_prog, 3u);
            }
            ui_pad_text(7, 68, 226, 22, hdr, 2, 2, 1, th->fg, th->pad);

            const char *pn = patch_name ? patch_name : "---";
            uint32_t sx = (ui_measure_text(pn, 2u) <= 218u) ? 2u : 1u;
            ui_pad_text(7, 90, 226, 36, pn, sx, 3u, 1u, th->fg, th->pad);
            g_ui_prev.kb_chan = cur->kb_chan;
            g_ui_prev.prog    = cur->prog;
            drew = 1;
        }

        /* Row 2 Left (y=133..172): LATENCY at bold 2x2 */
        if (zone_dirty || cur->latency != g_ui_prev.latency) {
            ui_pad_text(6, 133, 112, 39,
                        (cur->latency == LA_LATENCY_LOW) ? "LOW 12ms" : "PLAY 64ms",
                        2, 2, 1, th->fg, th->pad);
            g_ui_prev.latency = cur->latency;
            drew = 1;
        }

        /* Row 2 Right (y=133..172): REVERB at bold 2x2 */
        if (zone_dirty || cur->rev_mode != g_ui_prev.rev_mode ||
            cur->rev_time != g_ui_prev.rev_time || cur->rev_level != g_ui_prev.rev_level) {
            char rl[16];
            ui_fmt_reverb(rl, cur->rev_mode, cur->rev_time, cur->rev_level);
            uint32_t sx = (ui_measure_text(rl, 2u) <= 106u) ? 2u : 1u;
            ui_pad_text(122, 133, 112, 39, rl, sx, 2, 1, th->fg, th->pad);
            g_ui_prev.rev_mode  = cur->rev_mode;
            g_ui_prev.rev_time  = cur->rev_time;
            g_ui_prev.rev_level = cur->rev_level;
            drew = 1;
        }

        /* Row 3 Left (y=178..216): VOLUME at bold 2x2 */
        if (zone_dirty || cur->vol_pct != g_ui_prev.vol_pct) {
            char vl[12] = "VOL 100%";
            if (cur->vol_pct < 100u) {
                vl[4] = ' ';
                ui_u32_str(vl + 5, cur->vol_pct, 2u);
                vl[7] = '%'; vl[8] = '\0';
            }
            ui_pad_text(6, 178, 112, 38, vl, 2, 2, 1, th->fg, th->pad);
            g_ui_prev.vol_pct = cur->vol_pct;
            drew = 1;
        }

        /* Row 3 Right (y=178..216): DAC FIR / OCT at bold 2x2 */
        if (zone_dirty || cur->analog != g_ui_prev.analog || cur->kb_oct != g_ui_prev.kb_oct) {
            char dl[12];
            if (cur->kb_oct != 0) {
                memcpy(dl, "OCT ", 4u);
                dl[4] = (cur->kb_oct > 0) ? '+' : '-';
                dl[5] = (char)('0' + (cur->kb_oct > 0 ? cur->kb_oct : -cur->kb_oct));
                dl[6] = '\0';
            } else {
                memcpy(dl, cur->analog ? "DAC:ON" : "DAC:OFF", cur->analog ? 7u : 8u);
            }
            ui_pad_text(122, 178, 112, 38, dl, 2, 2, 1, th->fg, th->pad);
            g_ui_prev.analog = cur->analog;
            g_ui_prev.kb_oct = cur->kb_oct;
            drew = 1;
        }
    }

    g_ui_prev.playing = cur->playing;

    /* Footer / Toast notification (14px tall!) */
    const char *toast = (now_ms < cur->toast_until_ms && cur->toast[0]) ? cur->toast : "";
    if (theme_changed || strncmp(toast, g_ui_prev.toast, 23u) != 0) {
        if (toast[0]) {
            uint32_t sx = (ui_measure_text(toast, 2u) <= 220u) ? 2u : 1u;
            ui_pad_text(6, 222, 228, 16, toast, sx, 2, 1, th->fg, th->pad);
        } else {
            ui_pad_text(6, 222, 228, 16, "SEL:MODE  FX:LAT  HOM:PNC  SAV",
                        1, 2, 1, th->lbl, th->bg);
        }
        strncpy(g_ui_prev.toast, toast, 23u);
        g_ui_prev.toast[23] = '\0';
        drew = 1;
    }

    g_ui_allow_pump = 0;
    if (drew) g_ui_frames++;
}

#endif
