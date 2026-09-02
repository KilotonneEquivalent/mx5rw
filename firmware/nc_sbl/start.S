/* NC read-SBL — entry stub.
 *
 * The PCM transfers control to the first byte of the uploaded loader, so _start
 * MUST be at offset 0 of the raw binary (linker script puts .text.start first).
 * SH-2E, big-endian. Delayed-branch slots are intentional (see comments).
 */
	.section .text.start, "ax"
	.global	_start
	.align	2
_start:
	/* Stack pointer — top of our reserved RAM window (grows down). The captured
	 * loader inherits the boot-ROM SP; we set our own for determinism. */
	mov.l	.Lstack, r15

	/* Mask all interrupts (SR.I3-0 = 1111). We run fully polled; sbl_main then
	 * points VBR at a RAM table (vectors.S) so nothing vectors through flash. */
	stc	sr, r0
	mov.l	.Limask, r1
	or	r1, r0
	ldc	r0, sr

	/* Zero .bss so C statics start defined. */
	mov.l	.Lbss_start, r0
	mov.l	.Lbss_end,   r1
	mov	#0, r2
.Lclr:
	cmp/hs	r1, r0			/* r0 >= bss_end ? */
	bt	.Ldone
	mov.l	r2, @r0
	bra	.Lclr
	add	#4, r0			/* delay slot: advance after the store */
.Ldone:
	/* Enter C. It should never return; spin defensively if it does. */
	mov.l	.Lmain, r0
	jsr	@r0
	nop				/* delay slot */
.Lhang:
	bra	.Lhang
	nop				/* delay slot */

	.align	2
.Lstack:	.long	__stack_top	/* set by the linker script (0xFFFFA000 real, low in SIM) */
.Limask:	.long	0x000000F0	/* SR interrupt-mask bits I3-0 */
.Lbss_start:	.long	__bss_start
.Lbss_end:	.long	__bss_end
.Lmain:		.long	_sbl_main
	.size	_start, .-_start
