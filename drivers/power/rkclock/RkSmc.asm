// rkclock: one SMC to TF-A.
//
//   VOID RkSmc (ULONG64 Args[4])
//
// x0..x3 go in from Args and come back into it (SMCCC); TF-A keeps x18 and up.
//
// Copyright (c) 2026, Notime2d8
//
// SPDX-License-Identifier: BSD-2-Clause-Patent

	AREA	|.text|, CODE, READONLY, ALIGN=2
	EXPORT	RkSmc

RkSmc
	str	x0, [sp, #-16]!
	ldp	x2, x3, [x0, #16]
	ldp	x0, x1, [x0]
	smc	#0
	ldr	x9, [sp], #16
	stp	x0, x1, [x9]
	stp	x2, x3, [x9, #16]
	ret

	END
