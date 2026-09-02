/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

	.section .text.start, "ax"
	.global	_start
	.align	2
_start:
	mov.l	.Lstack, r15

	stc	sr, r0
	mov.l	.Limask, r1
	or	r1, r0
	ldc	r0, sr

	mov.l	.Lbss_start, r0
	mov.l	.Lbss_end,   r1
	mov	#0, r2
.Lclr:
	cmp/hs	r1, r0
	bt	.Ldone
	mov.l	r2, @r0
	bra	.Lclr
	add	#4, r0
.Ldone:
	mov.l	.Lmain, r0
	jsr	@r0
	nop
.Lhang:
	bra	.Lhang
	nop

	.align	2
.Lstack:	.long	__stack_top
.Limask:	.long	0x000000F0
.Lbss_start:	.long	__bss_start
.Lbss_end:	.long	__bss_end
.Lmain:		.long	_sbl_main
	.size	_start, .-_start
