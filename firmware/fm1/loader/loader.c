/* EMPTY-32 FM-1 RAM update loader (M-UPGRADE step 2).
 *
 * Runs entirely from SRAM (0x01C0A800) with interrupts off after the SPL
 * decompresses it from the staged OTA area. Presents USB-MIDI "ota-FM-1_320"
 * (1209:0002), verifies the package against this chip's key and CRCs, flashes
 * APP_SLOT [0x4000, 0x93000) plus EMPTY-32's DATA [0x97000, 0xE0000) and
 * XDATA1 [0xE7000, 0xFC000) pools, clears update records, and resets into
 * the newly installed EMPTY-32 firmware.
 */
#include <stdint.h>

#define FELUCCA_LOADER     1
#define FELUCCA_CDC        0
#define FELUCCA_OTA        1
#define FELUCCA_OTA_DRYRUN 0
#define FELUCCA_USB_PID    0x0002
#define FELUCCA_ID         "ota-FM-1_320"
#define RING_PUBLISH()     __asm__ volatile("" ::: "memory")

#include "fm1_time.h"
#include "fm1_sys.h"

/* Permitted flash write windows: APP_SLOT, DATA, OTA/AUTO/XDATA1.
 * Bootloader [0, 0x4000) and GLOB/key_mac [0xFC000, 0x100000) are blocked. */
#define FL_RANGE_OK(off, n) ( \
    FL_IN(off, n, 0x004000u, 0x093000u) || \
    FL_IN(off, n, 0x097000u, 0x0E0000u) || \
    FL_IN(off, n, 0x0E0000u, 0x0FC000u) )

#include "fm1_flash.h"
#include "libc.c"
#include "usb.c"

static uint32_t ldr_ms(void)
{
    static uint32_t last, acc, ms;
    uint32_t now = fm1_ticks();
    acc += now - last;
    last = now;
    ms += acc / (1000u * FM1_TICKS_PER_US);
    acc %= 1000u * FM1_TICKS_PER_US;
    return ms;
}

static void ldr_poll(void)
{
    static uint32_t last;
    uint32_t now = fm1_ticks();
    fm1_wdt_feed();
    if (now - last >= 500u * FM1_TICKS_PER_US) {
        last = now;
        usb_poll();
    }
}

/* ---- ota.c hooks ---- */
static uint32_t ota_now_ms(void) { return ldr_ms(); }
static void ota_idle(void) { ldr_poll(); }
static int ota_erase(uint32_t off) { (void)off; return -1; }
static int ota_prog(uint32_t off, const void *p, uint32_t n) { (void)off; (void)p; (void)n; return -1; }
static int ota_fread(uint32_t off, void *p, uint32_t n) { return fl_read_ram(off, p, n); }
static void ota_show(uint32_t step, int32_t code) { (void)step; (void)code; }
static void ota_commit(const uint8_t *parm) { (void)parm; }
#include "ota.c"

/* ---- ldr_core.h hooks (interrupts are off throughout) ---- */
static int ldr_fread(uint32_t off, void *p, uint32_t n) { return fl_read_ram(off, p, n); }
static int ldr_erase(uint32_t off) { uint32_t t; return fl_erase4k_ram(off, &t); }
static int ldr_prog(uint32_t off, const void *p, uint32_t n) { uint32_t t; return fl_prog_ram(off, p, n, &t); }
static void ldr_record_clear(void) { fm1_updata_parm_clear(); }
static void ldr_progress(uint32_t done, uint32_t total) { (void)done; (void)total; ldr_poll(); }
#include "ldr_core.h"

extern uint32_t _bss_start[], _bss_end[];

void ldr_main(void)
{
    fm1_wdt_arm(0x0D);
    fm1_time_init();
    usb_start();
    for (;;) {
        ldr_poll();
        usb_retry(ldr_ms());
        if (usb.uboot_req) {
            usb_detach();
            fm1_delay_ms(30);
            fm1_enter_uboot();
        }
        ota_service();
        if (usb.ota_req) {
            usb.ota_req = 0;
            if (ldr_session() == 0) {
                fm1_delay_ms(200);
                usb_detach();
                fm1_delay_ms(30);
                fm1_core_reset();
            }
        }
    }
}

void ldr_cstart(void)
{
    ldr_record_clear();
    for (uint32_t *p = _bss_start; p < _bss_end; p++)
        *p = 0;
    ldr_main();
}
