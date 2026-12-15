/* Simulator linker script — the -DSBL_SIM build.
 *
 * The real loader lives at 0xFFFF8000 (SH7058 on-chip P4 region), which the
 * generic GNU SH sim cannot serve as RAM. For headless validation we link the
 * SAME code low, where the sim maps normal RAM, and io.h's IO() macro redirects
 * the 0xFFFF_xxxx MMIO to a low scratch area. This validates control flow only.
 *
 * The GNU sim honours the ELF entry point (verified), so no reset vector is
 * needed. Code at 0x1000, stack at 0x8000, MMIO scratch at 0x30000 (see io.h).
 */
OUTPUT_FORMAT("elf32-sh")
OUTPUT_ARCH(sh)
ENTRY(_start)

MEMORY
{
	ram (rwx) : ORIGIN = 0x00001000, LENGTH = 0x7000	/* 0x1000-0x7FFF */
}

SECTIONS
{
	. = 0x00001000;

	.text : ALIGN(2)
	{
		KEEP(*(.text.start))
		*(.text .text.*)
		*(.rodata .rodata.*)
	} > ram

	.data : ALIGN(4)
	{
		*(.data .data.*)
	} > ram

	.bss (NOLOAD) : ALIGN(4)
	{
		__bss_start = .;
		*(.bss .bss.*)
		*(COMMON)
		. = ALIGN(4);
		__bss_end = .;
	} > ram

	/DISCARD/ :
	{
		*(.comment)
		*(.note .note.*)
		*(.eh_frame .eh_frame.*)
	}
}

__stack_top = 0x00008000;	/* top of the sim RAM window */
