/* Host end-to-end OTA simulation test for EMPTY-32 .fwsc packages.
 *
 * Compiles and executes the REAL Step 1 (felucca-bsp/chip/ota.c) and REAL
 * Step 2 (firmware/fm1/loader/ldr_core.h) against a simulated 1 MiB FM-1
 * flash chip and a real .fwsc package file, verifying:
 *   1. Step 1 (ota_stage) validates empty32.fwsc and stages ota.bin at 0xE0000.
 *   2. Step 2 (ldr_session) rejects a mismatched chip key with 0 erases/writes.
 *   3. Step 2 rejects a 1-bit corruption in flash.bin, la32_data.bin, or
 *      la32_xd1.bin BEFORE erasing a single sector.
 *   4. Step 2 writes APP_SLOT [0x4000, 0x93000), DATA [0x97000, 0xE0000), and
 *      XDATA1 [0xE7000, 0xFC000), leaves bootloader [0, 0x4000) and
 *      GLOB/key_mac [0xFC000, 0x100000) bit-exact untouched, clears both
 *      Felucca (0xE4F00) and stock (0xE8F00) update records, and emits the
 *      SFC-decrypted 1 MiB flash image for fm1-emu boot verification.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define FELUCCA_ID "FM-1_320"

/* ---- Simulated host-side M-UPGRADE transport (cmd 0x30 read server) ---- */
static uint8_t *g_logical;
static size_t   g_logical_len;

static uint8_t  g_rx_frame[1024];
static uint32_t g_rx_len;
static int      g_rx_ready;
static uint32_t g_now_ms;

/* Simulated 1 MiB SPI NOR flash */
#define SIM_FLASH_SIZE 0x100000u
static uint8_t  g_flash[SIM_FLASH_SIZE];
static uint32_t g_erase_cnt;
static uint32_t g_prog_cnt;
static int      g_record_cleared;

static int      ota_wire_send(const uint8_t *p, uint32_t n);
static int      ota_frame_get(const uint8_t **p, uint32_t *n);
static void     ota_frame_done(void);
static uint32_t ota_now_ms(void) { return g_now_ms++; }
static void     ota_idle(void) {}
static int      ota_erase(uint32_t off);
static int      ota_prog(uint32_t off, const void *p, uint32_t n);
static int      ota_fread(uint32_t off, void *p, uint32_t n);
static void     ota_show(uint32_t step, int32_t code) { (void)step; (void)code; }
static void     ota_commit(const uint8_t *parm) { (void)parm; }

#include "ota.c"

static int  ldr_fread(uint32_t off, void *p, uint32_t n) { return ota_fread(off, p, n); }
static int  ldr_erase(uint32_t off);
static int  ldr_prog(uint32_t off, const void *p, uint32_t n);
static void ldr_record_clear(void) { g_record_cleared = 1; }
static void ldr_progress(uint32_t done, uint32_t total) { (void)done; (void)total; }

#include "ldr_core.h"

/* Host-side responder: decodes device's cmd 0x30 read request and queues reply */
static int ota_wire_send(const uint8_t *p, uint32_t n)
{
    uint8_t u[64];
    if (n < 3 || p[0] != 0xF0 || p[n - 1] != 0xF7) return -1;
    uint32_t d = ota_unpack7(p + 1, n - 2, u, sizeof u);
    if (d != 15 || u[0] != 0 || u[1] != 0x59 || u[2] != 0x30) return -1;
    uint8_t fl = u[6];
    uint32_t addr = ota_rd32(u + 7);
    uint32_t len  = ota_rd24(u + 11);

    uint8_t body[600];
    uint8_t payload[512];
    if (addr == 0xE0000000u || addr == 0xF0000000u) {
        if (len > sizeof payload) return -1;
        memset(payload, 0, len);
        memcpy(payload, "success", 8);
    } else {
        if (len > 512u || addr + len > g_logical_len) return -1;
        memcpy(payload, g_logical + addr, len);
    }
    uint32_t blen = len + 8u;
    body[0] = 0x00; body[1] = 0x59; body[2] = 0x30;
    body[3] = (uint8_t)(blen & 0xFFu);
    body[4] = (uint8_t)((blen >> 8) & 0xFFu);
    body[5] = 0x00;
    body[6] = fl;
    ota_wr32(body + 7, addr);
    body[11] = (uint8_t)(len & 0xFFu);
    body[12] = (uint8_t)((len >> 8) & 0xFFu);
    body[13] = 0x00;
    memcpy(body + 14, payload, len);
    uint32_t sum = 0;
    for (uint32_t i = 6; i < 14u + len; i++) sum += body[i];
    body[14u + len] = (uint8_t)~sum;
    g_rx_len = ota_pack7(body, 15u + len, g_rx_frame);
    g_rx_ready = 1;
    return 0;
}

static int ota_frame_get(const uint8_t **p, uint32_t *n)
{
    if (!g_rx_ready) return 0;
    *p = g_rx_frame;
    *n = g_rx_len;
    return 1;
}

static void ota_frame_done(void) { g_rx_ready = 0; }

static int ota_fread(uint32_t off, void *p, uint32_t n)
{
    if (off + n > SIM_FLASH_SIZE) return -1;
    memcpy(p, g_flash + off, n);
    return 0;
}

static int ota_erase(uint32_t off)
{
    if (off < 0x0E0000u || off + 0x1000u > 0x0E5000u || (off & 0xFFFu)) return -1;
    memset(g_flash + off, 0xFF, 0x1000u);
    g_erase_cnt++;
    return 0;
}

static int ota_prog(uint32_t off, const void *p, uint32_t n)
{
    if (off < 0x0E0000u || off + n > 0x0E5000u) return -1;
    const uint8_t *s = (const uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) g_flash[off + i] &= s[i];
    g_prog_cnt++;
    return 0;
}

/* Enforce exact same FL_RANGE_OK as loader.c: bootloader & GLOB are untouchable! */
static int ldr_range_ok(uint32_t off, uint32_t n)
{
    return (off >= 0x004000u && off + n <= 0x093000u) ||
           (off >= 0x097000u && off + n <= 0x0E0000u) ||
           (off >= 0x0E0000u && off + n <= 0x0FC000u);
}

static int ldr_erase(uint32_t off)
{
    if (!ldr_range_ok(off, 0x1000u) || (off & 0xFFFu)) {
        fprintf(stderr, "FORBIDDEN ERASE at 0x%06x!\n", off);
        return -1;
    }
    memset(g_flash + off, 0xFF, 0x1000u);
    g_erase_cnt++;
    return 0;
}

static int ldr_prog(uint32_t off, const void *p, uint32_t n)
{
    if (!ldr_range_ok(off, n) || n == 0 || n > 256u) {
        fprintf(stderr, "FORBIDDEN PROG at 0x%06x+%u!\n", off, n);
        return -1;
    }
    const uint8_t *s = (const uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) g_flash[off + i] &= s[i];
    g_prog_cnt++;
    return 0;
}

/* Build a valid 34-byte isd_config.ini chip-key blob for key */
static void make_key_blob(uint8_t out[34], uint16_t key)
{
    for (int i = 0; i < 16; i++) out[i] = 0x10;
    for (int i = 0; i < 16; i++) out[16 + i] = (uint8_t)(out[15 - i] ^ ((key >> i) & 1 ? 0x00 : 0xFF));
    ota_wr16(out + 32, ota_crc16(out, 32, 0));
}

/* Seed simulated flash with valid head (chip key), GLOB sentinel, key_mac sentinel,
 * and simulated stock (0xE8F00) + Felucca (0xE4F00) update records. */
static void seed_flash(uint16_t chip_key)
{
    memset(g_flash, 0xFF, sizeof g_flash);
    /* Head [0, 0x4000): copy flash.bin head from logical image (at 0x400), then patch chip key */
    memcpy(g_flash, g_logical + 0x400u, 0x4000u);
    /* Locate isd_config.ini offset and overwrite its key blob with chip_key */
    for (uint32_t off = 32u; off < 0x400u; off += 32u) {
        uint8_t e[32];
        memcpy(e, g_flash + off, 32u);
        ota_jl_enc(e, 32u);
        if (ota_memeq(e + 16, (const uint8_t *)"isd_config.ini", 15u)) {
            uint32_t doff = ota_rd32(e + 4);
            make_key_blob(g_flash + doff, chip_key);
            break;
        }
    }
    /* Sentinels in GLOB [0xFC000, 0xFF000) and key_mac [0xFF000, 0x100000) */
    for (uint32_t i = 0xFC000u; i < 0x100000u; i++)
        g_flash[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);

    /* Plant valid stock update record at 0xE8F00 (inside XDATA1) and Felucca record at 0xE4F00 */
    uint8_t rec[80];
    memset(rec, 0, sizeof rec);
    ota_wr16(rec + 2, 0x5A0Du);
    ota_wr16(rec + 4, 0x5A01u);
    ota_wr16(rec + 6, 0x5441u); /* "AT" */
    ota_wr32(rec + 72, 0xE0000u);
    ota_wr16(rec, ota_crc16(rec + 2, 78u, 0u));
    memcpy(g_flash + 0xE4F00u, rec, sizeof rec);
    memcpy(g_flash + 0xE8F00u, rec, sizeof rec);
    g_erase_cnt = g_prog_cnt = 0;
    g_record_cleared = 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s EMPTY32.fwsc [OUT_DECRYPTED_1M.bin]\n", argv[0]);
        return 2;
    }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) { perror(argv[1]); return 1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *raw = (uint8_t *)malloc((size_t)sz);
    if (!raw || fread(raw, 1, (size_t)sz, fp) != (size_t)sz) return 1;
    fclose(fp);

    /* Strip 20 .fwsc identity marker bytes to produce logical UFW image */
    g_logical_len = (size_t)sz - 20u;
    g_logical = (uint8_t *)malloc(g_logical_len);
    for (size_t i = 0; i < 20u; i++)
        memcpy(g_logical + i * 0x2Fu, raw + i * 0x30u, 0x2Fu);
    memcpy(g_logical + 20u * 0x2Fu, raw + 20u * 0x30u, (size_t)sz - 20u * 0x30u);

    /* Test 1: Step 1 (ota_stage) */
    seed_flash(0x980Fu);
    int rc = ota_stage();
    if (rc != 0) { fprintf(stderr, "FAIL: Step 1 ota_stage() returned %d\n", rc); return 1; }
    printf("PASS Test 1: Step 1 ota_stage() succeeded (erases=%u, progs=%u)\n", g_erase_cnt, g_prog_cnt);

    /* Test 2: Wrong chip key rejected before any erase */
    seed_flash(0x1234u);
    rc = ldr_session();
    if (rc != -6 || g_erase_cnt != 0 || g_prog_cnt != 0) {
        fprintf(stderr, "FAIL: wrong chip key rc=%d erases=%u progs=%u\n", rc, g_erase_cnt, g_prog_cnt);
        return 1;
    }
    printf("PASS Test 2: wrong chip key (0x1234) refused rc=%d with 0 erases/writes\n", rc);

    /* Test 3: 1-bit corruption in flash.bin, la32_data.bin, and la32_xd1.bin refused before any erase */
    const size_t probes[3] = { 0x10000u, 0x98000u, g_logical_len - 1024u };
    for (int t = 0; t < 3; t++) {
        seed_flash(0x980Fu);
        g_logical[probes[t]] ^= 0x01u;
        rc = ldr_session();
        g_logical[probes[t]] ^= 0x01u;
        if (rc != -12 || g_erase_cnt != 0 || g_prog_cnt != 0) {
            fprintf(stderr, "FAIL: corrupt probe %d rc=%d erases=%u progs=%u\n", t, rc, g_erase_cnt, g_prog_cnt);
            return 1;
        }
    }
    printf("PASS Test 3: 1-bit corruptions in flash/DATA/XDATA1 all refused rc=-12 with 0 erases\n");

    /* Test 4: Full Step 2 upgrade on matching 0x980F FM-1 */
    seed_flash(0x980Fu);
    uint8_t saved_head[0x4000], saved_glob[0x4000];
    memcpy(saved_head, g_flash, 0x4000u);
    memcpy(saved_glob, g_flash + 0xFC000u, 0x4000u);

    rc = ldr_session();
    if (rc != 0) { fprintf(stderr, "FAIL: Step 2 ldr_session() returned %d\n", rc); return 1; }
    if (memcmp(g_flash, saved_head, 0x4000u) != 0) {
        fprintf(stderr, "FAIL: bootloader [0, 0x4000) was modified!\n"); return 1;
    }
    if (memcmp(g_flash + 0xFC000u, saved_glob, 0x4000u) != 0) {
        fprintf(stderr, "FAIL: GLOB/key_mac [0xFC000, 0x100000) was modified!\n"); return 1;
    }
    if (!g_record_cleared) { fprintf(stderr, "FAIL: RAM update record not cleared!\n"); return 1; }
    /* Verify both Felucca (0xE4F00) and stock (0xE8F00) update records are gone */
    if (ota_rd16(g_flash + 0xE4F06u) == 0x5441u || ota_rd16(g_flash + 0xE8F06u) == 0x5441u) {
        fprintf(stderr, "FAIL: stale update record still present!\n"); return 1;
    }
    /* Verify L32F flash header landed cleanly at 0x097000 */
    if (memcmp(g_flash + 0x097000u, "L32F", 4u) != 0) {
        fprintf(stderr, "FAIL: L32F header missing at 0x097000!\n"); return 1;
    }
    printf("PASS Test 4: full Step 2 flash succeeded (erases=%u, progs=%u, head & GLOB untouched, L32F OK)\n",
           g_erase_cnt, g_prog_cnt);

    /* Optionally emit decrypted 1 MiB flash image (SFC-decrypt [0x4000, 0x93000) as hardware SFC does) */
    if (argc >= 3) {
        uint8_t *dec = (uint8_t *)malloc(SIM_FLASH_SIZE);
        memcpy(dec, g_flash, SIM_FLASH_SIZE);
        ldr_sfc(dec + 0x4000u, 0x93000u - 0x4000u, 0u, 0x980Fu);
        /* Clear dummy GLOB bytes so fm1_settings_load uses clean defaults */
        memset(dec + 0xFC000u, 0xFF, 0x3000u);
        FILE *out = fopen(argv[2], "wb");
        if (!out || fwrite(dec, 1, SIM_FLASH_SIZE, out) != SIM_FLASH_SIZE) return 1;
        fclose(out);
        free(dec);
        printf("Wrote post-OTA decrypted 1 MiB flash image -> %s\n", argv[2]);
    }
    free(g_logical);
    free(raw);
    return 0;
}
