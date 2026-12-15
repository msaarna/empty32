/* Portable M-UPGRADE step-2 update loader core for EMPTY-32 on FM-1.
 *
 * Extends the standard FM-1 app-area writer to also flash EMPTY-32's plain
 * XIP soundbank pools (DATA [0x097000, 0x0E0000) and XDATA1 [0x0E7000, 0x0FC000))
 * from UFW entries type 200 and 201 in the same single .fwsc package.
 *
 * Safety invariants (enforced before erasing any flash sector):
 *   1. Bootloader / SPL / isd_config [0, 0x4000) and GLOB / key_mac [0xFC000, 0x100000)
 *      are NEVER erased or written.
 *   2. flash.bin must be exactly 0x93000 bytes and its [0x4000, 0x4020) header must
 *      SFC-decrypt cleanly with THIS device's own chip key (from flash isd_config.ini).
 *   3. Every payload (flash.bin, la32_data.bin, la32_xd1.bin) is streamed and
 *      CRC16-verified in full BEFORE the first sector erase, storing per-sector CRC16s.
 *   4. Every written 4 KiB sector is read back and byte-verified (skipping unchanged
 *      sectors), with automatic retry on transport or verify error.
 */
#ifndef LA32_LDR_CORE_H
#define LA32_LDR_CORE_H

#include <stdint.h>

#define LDR_APP_LO     0x004000u
#define LDR_APP_HI     0x093000u
#define LDR_DATA_LO    0x097000u
#define LDR_DATA_HI    0x0E0000u
#define LDR_XD1_LO     0x0E7000u
#define LDR_XD1_HI     0x0FC000u
#define LDR_REC_LO     0x093000u
#define LDR_REC_HI     0x0FC000u

#define LDR_UFW_DATA   200u     /* UFW entry type: plain DATA pool   [0x097000, 0x0E0000) */
#define LDR_UFW_XD1    201u     /* UFW entry type: plain XDATA1 pool [0x0E7000, 0x0FC000) */

#define LDR_APP_NSEC   ((LDR_APP_HI  - LDR_APP_LO)  >> 12)   /* 143 sectors */
#define LDR_DATA_NSEC  ((LDR_DATA_HI - LDR_DATA_LO) >> 12)   /*  73 sectors */
#define LDR_XD1_NSEC   ((LDR_XD1_HI  - LDR_XD1_LO)  >> 12)   /*  21 sectors */

static int  ldr_fread(uint32_t off, void *p, uint32_t n);
static int  ldr_erase(uint32_t off);
static int  ldr_prog(uint32_t off, const void *p, uint32_t n);
static void ldr_record_clear(void);
static void ldr_progress(uint32_t done, uint32_t total);

/* SFC block cipher: ENC per 32-byte block, key mixed with (offset >> 2) */
static void ldr_sfc(uint8_t *p, uint32_t n, uint32_t base_off, uint32_t key)
{
    for (uint32_t i = 0; i < n; i += 32u) {
        uint32_t k = key ^ ((base_off + i) >> 2);
        for (uint32_t j = 0; j < 32u && i + j < n; j++) {
            p[i + j] ^= (uint8_t)k;
            k = ((k << 1) ^ ((k & 0x8000u) ? 0x1021u : 0u)) & 0xFFFFu;
        }
    }
}

/* Read this FM-1's chip key from isd_config.ini in flash head [0, 0x4000). */
static int ldr_chip_key(uint32_t *key)
{
    uint8_t e[32], blob[34];
    for (uint32_t off = 32u; off < 0x400u; off += 32u) {
        if (ldr_fread(off, e, 32u))
            return -1;
        ota_jl_enc(e, 32u);
        if (ota_crc16(e + 2, 30u, 0u) != ota_rd16(e))
            return -2;
        if (!ota_memeq(e + 16, (const uint8_t *)"isd_config.ini", 15u)) {
            if (ota_rd16(e + 14))
                return -3;
            continue;
        }
        if (ldr_fread(ota_rd32(e + 4), blob, 34u) ||
            ota_crc16(blob, 32u, 0u) != ota_rd16(blob + 32))
            return -4;
        uint32_t sum = 0;
        for (uint32_t i = 0; i < 16u; i++) sum += blob[i];
        sum &= 0xFFu;
        sum = (sum >= 0xE0u) ? 0xAAu : (sum <= 0x10u) ? 0x55u : sum;
        uint32_t k = 0;
        for (uint32_t i = 0; i < 16u; i++)
            if ((uint32_t)(blob[16u + i] ^ blob[15u - i]) < sum)
                k |= 1u << i;
        *key = k;
        return 0;
    }
    return -3;
}

/* Stream one UFW entry from host, check whole-entry CRC16 == want, and fill per-4 KiB
 * sector CRCs for [skip_lo, skip_lo + nsec*4096). */
static int ldr_check_entry(uint32_t ufw_off, uint32_t total_len, uint32_t want_crc,
                           uint32_t skip_lo, uint16_t *sc, uint8_t *buf)
{
    uint32_t crc = 0;
    for (uint32_t i = 0; i < total_len; ) {
        uint32_t n = (total_len - i > 512u) ? 512u : (total_len - i);
        if (ota_read(ufw_off + i, buf, n))
            return -7;
        crc = ota_crc16(buf, n, crc);
        if (sc && i >= skip_lo) {
            uint32_t rel = i - skip_lo;
            uint32_t k = rel >> 12;
            sc[k] = (uint16_t)ota_crc16(buf, n, (rel & 0xFFFu) ? sc[k] : 0u);
        }
        i += n;
    }
    return (crc == want_crc) ? 0 : -12;
}

/* Program and read-back verify a 4 KiB-aligned region [fl_lo, fl_lo + len). */
static int ldr_write_region(uint32_t ufw_off, uint32_t fl_lo, uint32_t len,
                            const uint16_t *sc, uint8_t *sec, uint8_t *cur,
                            uint32_t *done, uint32_t grand_total)
{
    for (uint32_t off = 0; off < len; off += 0x1000u) {
        uint32_t idx = off >> 12;
        uint32_t again;
        for (again = 0; ; again++) {
            for (uint32_t k = 0; k < 0x1000u; k += 512u) {
                if (ota_read(ufw_off + off + k, sec + k, 512u))
                    return -7;
            }
            if (ota_crc16(sec, 0x1000u, 0u) == sc[idx])
                break;
            if (again == 2u)
                return -13;
        }
        if (ldr_fread(fl_lo + off, cur, 0x1000u))
            return -8;
        if (!ota_memeq(sec, cur, 0x1000u)) {
            uint32_t tries;
            for (tries = 0; tries < 2u; tries++) {
                if (ldr_erase(fl_lo + off))
                    return -9;
                for (uint32_t k = 0; k < 0x1000u; k += 256u) {
                    if (ldr_prog(fl_lo + off + k, sec + k, 256u))
                        return -10;
                }
                if (ldr_fread(fl_lo + off, cur, 0x1000u))
                    return -8;
                if (ota_memeq(sec, cur, 0x1000u))
                    break;
            }
            if (tries == 2u)
                return -11;
        }
        *done += 0x1000u;
        ldr_progress(*done, grand_total);
    }
    return 0;
}

static int ldr_session(void)
{
    static uint8_t  hdr[0x400], sec[0x1000], cur[0x1000];
    static uint16_t sc_app[LDR_APP_NSEC], sc_data[LDR_DATA_NSEC], sc_xd1[LDR_XD1_NSEC];
    uint32_t fl_off = 0, fl_size = 0, ota_off = 0, ota_len = 0;
    uint32_t fl_crc = ~0u;
    uint32_t d_off = 0, d_len = 0, d_crc = 0;
    uint32_t x_off = 0, x_len = 0, x_crc = 0;
    uint32_t key = 0, done = 0;
    int rc;

    /* 1. Read & verify UFW header and entry table (ota_ufw leaves decoded entries in hdr). */
    if ((rc = ota_ufw(hdr, &fl_off, &fl_size, &ota_off, &ota_len)) != 0)
        return rc;
    if (!fl_off)
        return -3;
    if (fl_size != LDR_APP_HI)
        return -14;

    uint32_t nent = ota_rd16(hdr + 8);
    for (uint32_t i = 0; i < nent; i++) {
        const uint8_t *e = hdr + 0x40u + i * 0x50u;
        uint16_t typ = (uint16_t)ota_rd16(e);
        if (typ == 0u) {
            fl_crc = ota_rd16(e + 4);
        } else if (typ == LDR_UFW_DATA) {
            d_crc = ota_rd16(e + 4);
            d_off = ota_rd32(e + 8);
            d_len = ota_rd32(e + 12);
        } else if (typ == LDR_UFW_XD1) {
            x_crc = ota_rd16(e + 4);
            x_off = ota_rd32(e + 8);
            x_len = ota_rd32(e + 12);
        }
    }
    if (d_len && ((d_len & 0xFFFu) != 0u || d_len > LDR_DATA_HI - LDR_DATA_LO))
        return -15;
    if (x_len && ((x_len & 0xFFFu) != 0u || x_len > LDR_XD1_HI - LDR_XD1_LO))
        return -16;

    /* 2. Verify flash.bin decrypts with THIS FM-1's chip key before erasing anything. */
    if ((rc = ldr_chip_key(&key)) != 0)
        return -40 + rc;
    if (ota_read(fl_off + LDR_APP_LO, sec, 32u))
        return -5;
    ldr_sfc(sec, 32u, 0u, key);
    if (ota_crc16(sec + 2, 30u, 0u) != ota_rd16(sec))
        return -6;

    /* 3. Pre-check ALL payloads in full before touching flash. */
    if ((rc = ldr_check_entry(fl_off, fl_size, fl_crc, LDR_APP_LO, sc_app, sec)) != 0)
        return rc;
    if (d_len && (rc = ldr_check_entry(d_off, d_len, d_crc, 0u, sc_data, sec)) != 0)
        return rc;
    if (x_len && (rc = ldr_check_entry(x_off, x_len, x_crc, 0u, sc_xd1, sec)) != 0)
        return rc;

    /* 4. Program & verify APP_SLOT, then DATA, then XDATA1. */
    uint32_t grand_total = (LDR_APP_HI - LDR_APP_LO) + d_len + x_len;
    if ((rc = ldr_write_region(fl_off + LDR_APP_LO, LDR_APP_LO, LDR_APP_HI - LDR_APP_LO,
                               sc_app, sec, cur, &done, grand_total)) != 0)
        return rc;
    if (d_len && (rc = ldr_write_region(d_off, LDR_DATA_LO, d_len,
                                        sc_data, sec, cur, &done, grand_total)) != 0)
        return rc;
    if (x_len && (rc = ldr_write_region(x_off, LDR_XD1_LO, x_len,
                                        sc_xd1, sec, cur, &done, grand_total)) != 0)
        return rc;

    /* 5. Notify host of success, clear RAM + flash update records so SPL boots new app. */
    for (uint32_t i = 0; i < 4u; i++) {
        if (!ota_read(0xF0000000u, sec, 8u))
            break;
    }
    ldr_record_clear();
    for (uint32_t s = LDR_REC_HI; s > LDR_REC_LO; s -= 0x1000u) {
        uint8_t r[80];
        uint32_t base = s - 0x1000u;
        if (base >= LDR_DATA_LO && base < LDR_DATA_HI)
            continue;
        if (ldr_fread(s - 0x100u, r, 80u))
            break;
        if (ota_rd16(r + 6) == 0x5441u && ota_rd16(r) && ota_rd16(r) == ota_crc16(r + 2, 78u, 0u))
            ldr_erase(base);
    }
    return 0;
}

#endif
