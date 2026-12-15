/* Linker script for the NC read-SBL.
 *
 * The loader is uploaded to on-chip RAM at 0xFFFF8000 and the PCM jumps to its
 * first byte, so:
 *   - everything is linked at 0xFFFF8000,
 *   - .text.start (the _start stub) is emitted FIRST so entry == offset 0,
 *   - the raw binary is the whole image (objcopy -O binary of the load region).
 *
 * SH7058 on-chip RAM is 0xFFFF0000-0xFFFFBFFF. The uploaded image (<= 0x1540
 * bytes, then the marker and padding to 0x1800) lands at 0xFFFF8000; .bss —
 * the 1 KiB RAM vector table, the receive buffer — follows it, and the stack
 * grows down from 0xFFFFBF00. Below 0xFFFF8000 lie the F-ZTAT download slots
 * (0xFFFF0000..0xFFFF0FFF) and the black-box copies (blackbox.c); above
 * 0xFFFFBFA0 the boot ROM keeps its own download state (spec 018) — both left
 * alone.
 */
OUTPUT_FORMAT("elf32-sh")	/* big-endian SH ELF (-mb) */
OUTPUT_ARCH(sh)
ENTRY(_start)

MEMORY
{
	sbl (rwx) : ORIGIN = 0xFFFF8000, LENGTH = 0x3000	/* 12 KiB: image + .bss */
}

SECTIONS
{
	. = 0xFFFF8000;

	.text : ALIGN(2)
	{
		KEEP(*(.text.start))		/* _start MUST be first (entry@0) */
		*(.text .text.*)
		*(.rodata .rodata.*)
	} > sbl

	.data : ALIGN(4)
	{
		*(.data .data.*)
	} > sbl

	.bss (NOLOAD) : ALIGN(4)
	{
		__bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > sbl

	/DISCARD/ :
	{
		*(.comment)
		*(.note .note.*)
		*(.eh_frame .eh_frame.*)
	}
}

__stack_top = 0xFFFFBF00;	/* ~4 KiB above .bss; below the boot ROM's 0xFFFFBFA0+ state */
