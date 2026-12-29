@ -*- tab-width: 8 -*-
	.arch armv7-a
	.syntax unified
	.section .text.chain_exec, "ax", %progbits
	.p2align 2
	.code 32
	.type chain_exec, %function
	.global chain_exec
// r0 = entry point of an image already in RAM. Never returns.
// The stack moves to memory no cache line covers, the caches go off, then they are flushed.
chain_exec:
	mov	r10, r0
	msr	CPSR_c, #0xdf
	ldr	sp, =0x80010000
	mrc	p15, #0, r0, c1, c0, #0
	bic	r0, #5		// M, C
	mcr	p15, #0, r0, c1, c0, #0
	isb
	bl	clean_invalidate_dcache
	mov	r0, #0
	mcr	p15, #0, r0, c8, c7, #0	// TLBIALL
	mcr	p15, #0, r0, c7, c5, #0	// ICIALLU
	mcr	p15, #0, r0, c7, c5, #6	// BPIALL
	dsb	sy
	isb
	bx	r10
	.ltorg
