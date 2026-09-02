/* NC write-SBL — RAM exception stubs.
 *
 * The SH7058 hardware manual (§23.8.2) requires the vector table and every
 * handler to be in RAM while the on-chip erase/program routine runs: any fetch
 * from the bank being erased sets FLER and aborts the operation. With VBR = 0
 * (which the SCO download itself requires, so it is how we always ran) every
 * exception vectored through the boot ROM's table — in the flash we were
 * erasing. The captured Denso loader points VBR at a RAM table whose entries
 * all lead to one stub. This is our equivalent, with a record of what fired.
 *
 * 65 stubs, 8 bytes each, at _vec_stubs: one per CPU exception / TRAPA vector
 * (0..63) and one shared by every peripheral-interrupt vector (64..255), which
 * SR masks at level 15 anyway — the image has a 0x1540-byte budget, and 256
 * unique stubs would spend 2 KiB of it naming interrupts that cannot fire.
 * sbl.c builds the 256-entry table of stub addresses in .bss and loads it into
 * VBR (vectors_install). A stub saves the interrupted code's PR and calls
 * _vec_common; the return address bsr leaves in PR identifies the stub, hence
 * the vector number:
 *     vector = (PR - (_vec_stubs + 6)) / 8        (64 = "some interrupt")
 * _vec_common saves the caller-saved registers, calls
 * sbl_exception(vector, stacked PC), and — if that returns — restores and RTEs.
 * SH-2E, big-endian. Delay slots are marked.
 */
	.section .text.vectors, "ax"
	.global	_vec_stubs
	.global	_vec_common
	.align	2
_vec_stubs:
	.rept	65
	sts.l	pr, @-r15
	bsr	_vec_common
	nop				/* delay slot */
	.short	0			/* pad each stub to 8 bytes */
	.endr

	.align	2
_vec_common:
	/* Caller-saved state the C handler may clobber. r8-r14 are callee-saved. */
	mov.l	r0, @-r15
	mov.l	r1, @-r15
	mov.l	r2, @-r15
	mov.l	r3, @-r15
	mov.l	r4, @-r15
	mov.l	r5, @-r15
	mov.l	r6, @-r15
	mov.l	r7, @-r15
	sts.l	mach, @-r15
	sts.l	macl, @-r15

	/* r4 = vector number, from the bsr return address in PR. */
	sts	pr, r4
	mov.l	.Lstubs6, r0
	sub	r0, r4			/* r4 = PR - (_vec_stubs + 6) = 8 * vector */
	shlr2	r4
	shlr	r4

	/* r5 = the PC the CPU stacked at exception entry. Above us on the stack:
	 * 10 words we pushed, then the PR the stub pushed, then PC (then SR). */
	mov	r15, r5
	add	#44, r5
	mov.l	@r5, r5

	mov.l	.Lhandler, r0
	jsr	@r0			/* sbl_exception(vector, pc); no return if fatal */
	nop				/* delay slot */

	lds.l	@r15+, macl
	lds.l	@r15+, mach
	mov.l	@r15+, r7
	mov.l	@r15+, r6
	mov.l	@r15+, r5
	mov.l	@r15+, r4
	mov.l	@r15+, r3
	mov.l	@r15+, r2
	mov.l	@r15+, r1
	mov.l	@r15+, r0
	lds.l	@r15+, pr
	rte
	nop				/* delay slot */

	.align	2
.Lstubs6:	.long	_vec_stubs + 6
.Lhandler:	.long	_sbl_exception
	.size	_vec_common, .-_vec_common
