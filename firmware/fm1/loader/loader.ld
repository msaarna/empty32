/* EMPTY-32 RAM update loader linker script.
 * Everything executes from SRAM (0x01C0A800): nothing may live in XIP while
 * SPI NOR flash is being erased and programmed. Stacks sit clear of the
 * update record (0x01C7FD88) and .noinit crash record (0x01C7C000).
 */
MEMORY
{
    LDR (rwx) : ORIGIN = 0x01C0A800, LENGTH = 0x14000
}
SECTIONS
{
    .text : {
        KEEP(*(.text.crt0)) *(.text*) *(.ram_text*) *(.rodata*) *(.data*) *(.sdata*)
        . = ALIGN(4); _image_end = .;
    } > LDR
    .bss (NOLOAD) : {
        _bss_start = .; *(.bss*) *(.sbss*) *(COMMON) . = ALIGN(4); _bss_end = .;
    } > LDR
    _stack_top  = 0x01C70000;
    _sstack_top = 0x01C72000;
    /DISCARD/ : { *(.comment) *(.note*) *(.noinit*) }
}
