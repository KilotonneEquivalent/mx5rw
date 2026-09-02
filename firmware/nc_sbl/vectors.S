/*
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Copyright (c) 2026 Pugnator <ookami@mail.ru>
 *
 * Free for any noncommercial purpose. Commercial use requires a separate
 * licence: contact ookami@mail.ru. See LICENSE.
 */

	.section .text.vectors, "ax"
	.global	_vec_stubs
	.global	_vec_common
	.align	2
_vec_stubs:
	.rept	65
	sts.l	pr, @-r15
	bsr	_vec_common
	nop
	.short	0
	.endr

	.align	2
_vec_common:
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

	sts	pr, r4
	mov.l	.Lstubs6, r0
	sub	r0, r4
	shlr2	r4
	shlr	r4

	mov	r15, r5
	add	#44, r5
	mov.l	@r5, r5

	mov.l	.Lhandler, r0
	jsr	@r0
	nop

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
	nop

	.align	2
.Lstubs6:	.long	_vec_stubs + 6
.Lhandler:	.long	_sbl_exception
	.size	_vec_common, .-_vec_common
