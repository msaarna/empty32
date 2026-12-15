/* la32x FM-1 firmware linker script (Felucca BSP memory map).
 *
 * Code and constants execute in place from XIP (app.bin offset 0 = 0x02000120).
 * Hot engine .text and lookup .rodata tables (~28 KiB total) are grouped
 * contiguously at the front of .text so both cores share the 32 KiB 4-way XIP
 * flash cache without self-aliasing.
 *
 * RAMTEXT (0x01C00000, 24 KiB): flash driver (.ram_text) + Core 1 idle loop (.c1_text).
 * RAM     (0x01C08000, 432 KiB): .data + .bss + .pool (Felucca RAM + POOL contiguous).
 * STACKS  (0x01C74000..0x01C7C000): Core 0 user/sup stacks with 256-byte guard bands.
 * NOINIT  (0x01C7C000..0x01C7FD50): crash records, CPU1 bar, boot guard, diagnostics.
 */
MEMORY
{
    XIP     (rx)  : ORIGIN = 0x02000120, LENGTH = 0x8DFBC
    RAMTEXT (rwx) : ORIGIN = 0x01C00000, LENGTH = 0x6000
    RAM     (rwx) : ORIGIN = 0x01C08000, LENGTH = 432K
    NOINIT  (rw)  : ORIGIN = 0x01C7C000, LENGTH = 0x3D50
}
SECTIONS
{
    .text : {
        KEEP(*(.text.crt0))
        *(.text.hot*)
        *(.text.la_render)
        *(.text.la_worker_entry)
        *(.text.voice_render_block)
        *(.text.la_sc_render)
        *(.text.la_partial_render)
        *(.text.la_qx_run)
        *(.text.string_render_exc)
        *(.text.la_partial_dc_block)
        *(.rodata.sc_interp_w)
        *(.rodata.la_sine_q15)
        *(.rodata.la32_logsin)
        *(.rodata.la_exp2_q30)
        *(.text*)
        *(.rodata*)
        . = ALIGN(4);
        _etext = .;
    } > XIP

    .ram_text : {
        _rt_start = .;
        KEEP(*(.ram_text*))
        . = ALIGN(4);
        _c1_start = .;
        KEEP(*(.c1_text*))
        . = ALIGN(4);
        _c1_end = .;
        _rt_end = .;
    } > RAMTEXT AT > XIP
    _rt_load = LOADADDR(.ram_text);

    .data : {
        . = ALIGN(4);
        _data_start = .;
        *(.data*)
        *(.sdata*)
        . = ALIGN(4);
        _data_end = .;
    } > RAM AT > XIP
    _data_load = LOADADDR(.data);

    .bss (NOLOAD) : {
        _bss_start = .;
        *(.bss*)
        *(.sbss*)
        *(.pool*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > RAM

    .noinit (NOLOAD) : {
        *(.noinit*)
    } > NOINIT

    _guard0 = 0x01C74000; _ustack_lo = 0x01C74100; _ustack_top = 0x01C7A000;
    _guard1 = 0x01C7A000; _sstack_lo = 0x01C7A100; _sstack_top = 0x01C7C000;
    /DISCARD/ : { *(.comment) *(.note*) }
}
