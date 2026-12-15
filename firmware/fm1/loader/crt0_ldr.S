/* EMPTY-32 FM-1 RAM update loader entry (loaded by AC791N SPL at 0x01C0A800).
 * Keeps the 16-byte FELUCCA-LOADER-1 marker right after the initial branch so
 * Felucca / fm1_install.py recognize this as a head-preserving update loader.
 */
	.section .text.crt0,"ax",@progbits
	.globl _start
_start:
	goto 1f
	.ascii "FELUCCA-LOADER-1"
	.balign 2
1:	cli
	sp = _stack_top
	ssp = _sstack_top
	call ldr_cstart
	goto .
