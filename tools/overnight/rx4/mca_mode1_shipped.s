	pld	[r0, #0x80]
	ldm.w	r0!, {r3, r4, r5, r6, r7, r8, r9, r10}
	ldr	r2, [sp, #0xc]
	shsub16	r3, r3, r2
	shsub16	r5, r5, r2
	shsub16	r7, r7, r2
	shsub16	r9, r9, r2
	ldr.w	lr, [sp, #0x18]
	str.w	r9, [sp, #0x18]
	shadd16	r9, r9, r7
	shadd16	r7, r7, r5
	shadd16	r5, r5, r3
	shadd16	r3, r3, lr
	ldr	r2, [sp, #0x10]
	shsub16	r4, r4, r2
	shsub16	r6, r6, r2
	shsub16	r8, r8, r2
	shsub16	r10, r10, r2
	ldr.w	lr, [sp, #0x1c]
	str.w	r10, [sp, #0x1c]
	shadd16	r10, r10, r8
	shadd16	r8, r8, r6
	shadd16	r6, r6, r4
	shadd16	r4, r4, lr
	ldr.w	lr, [sp]
	smuad	r2, r3, lr
	smusdx	r12, lr, r3
	ldr.w	lr, [sp, #0x4]
	smlad	r2, r4, lr, r2
	smlsdx	r12, lr, r4, r12
	str	r3, [sp]
	eor.w	lr, r2, r2, asr #31
	eor.w	r3, r12, r12, asr #31
	orr.w	lr, lr, r3
	ldr	r3, [sp, #0x14]
	cmp	lr, r3
	orr	lr, lr, #0x10
	clz	lr, lr
	rsb.w	lr, lr, #0x1b
	asr.w	r2, r2, lr
	asr.w	r12, r12, lr
	and	r2, r2, #0x3f
	bfi	r2, r12, #6, #6
	ldrb.w	r2, [r11, r2]
	it	lo
	ldrlo	r2, [sp, #0x8]
	str	r2, [sp, #0x8]
	str	r2, [sp, #0x20]
	ldr	r3, [sp]
	smuad	r2, r5, r3
	smusdx	r12, r3, r5
	smlad	r2, r6, r4, r2
	smlsdx	r12, r4, r6, r12
	ldr	r4, [sp, #0x20]
	eor.w	lr, r2, r2, asr #31
	eor.w	r3, r12, r12, asr #31
	orr.w	lr, lr, r3
	ldr	r3, [sp, #0x14]
	cmp	lr, r3
	orr	lr, lr, #0x10
	clz	lr, lr
	rsb.w	lr, lr, #0x1b
	asr.w	r2, r2, lr
	asr.w	r12, r12, lr
	and	r2, r2, #0x3f
	bfi	r2, r12, #6, #6
	ldrb.w	r2, [r11, r2]
	it	lo
	ldrlo	r2, [sp, #0x8]
	str	r2, [sp, #0x8]
	orr.w	r4, r4, r2, lsl #8
	smuad	r2, r7, r5
	smusdx	r12, r5, r7
	smlad	r2, r8, r6, r2
	smlsdx	r12, r6, r8, r12
	eor.w	lr, r2, r2, asr #31
	eor.w	r3, r12, r12, asr #31
	orr.w	lr, lr, r3
	ldr	r3, [sp, #0x14]
	cmp	lr, r3
	orr	lr, lr, #0x10
	clz	lr, lr
	rsb.w	lr, lr, #0x1b
	asr.w	r2, r2, lr
	asr.w	r12, r12, lr
	and	r2, r2, #0x3f
	bfi	r2, r12, #6, #6
	ldrb.w	r2, [r11, r2]
	it	lo
	ldrlo	r2, [sp, #0x8]
	str	r2, [sp, #0x8]
	orr.w	r4, r4, r2, lsl #16
	smuad	r2, r9, r7
	smusdx	r12, r7, r9
	smlad	r2, r10, r8, r2
	smlsdx	r12, r8, r10, r12
	eor.w	lr, r2, r2, asr #31
	eor.w	r3, r12, r12, asr #31
	orr.w	lr, lr, r3
	ldr	r3, [sp, #0x14]
	cmp	lr, r3
	orr	lr, lr, #0x10
	clz	lr, lr
	rsb.w	lr, lr, #0x1b
	asr.w	r2, r2, lr
	asr.w	r12, r12, lr
	and	r2, r2, #0x3f
	bfi	r2, r12, #6, #6
	ldrb.w	r2, [r11, r2]
	it	lo
	ldrlo	r2, [sp, #0x8]
	str	r2, [sp, #0x8]
	orr.w	r4, r4, r2, lsl #24
	str.w	r9, [sp]
	str.w	r10, [sp, #0x4]
	str	r4, [r1], #4
	ldr	r2, [sp, #0x24]
	cmp	r1, r2
