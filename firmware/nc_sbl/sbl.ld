/* Linker script for the NC read-SBL.
 *
 * The loader is uploaded to on-chip RAM at 0xFFFF8000 and the PCM jumps to its
 * first byte, so:
 *   - everything is linked at 0xFFFF8000,
 *   - .text.start (the _start stub) is emitted FIRST so entry == offset 0,
 *   - the raw binary is the whole image (objcopy -O binary of the load region).
 *
 * SH7058 on-chip RAM is 0xFFFF0000-0xFFFFBFFF. We keep the SBL in
 * 0xFFFF8000-0xFFFF9FFF and leave 0xFFFFA000-0xFFFFBFFF for receive/work
 * buffers and the downcalled flash routines' area, matching the captured layout.
 */
OUTPUT_FORMAT("elf32-sh")	/* big-endian SH ELF (-mb) */
OUTPUT_ARCH(sh)
ENTRY(_start)

MEMORY
{
	sbl (rwx) : ORIGIN = 0xFFFF8000, LENGTH = 0x2000	/* 8 KiB */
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

__stack_top = 0xFFFFA000;	/* below the 0xFFFFA000-BFFF work buffers */
