| Calls the generated timing code.
|
| void bt_call(struct bt_args *args)
|
| The generated code expects:
|   a0 = address accessed by the timed instruction
|   a1 = second address, accessed in turn with a0 by the pair targets
|   a2 = VIA1 T2 counter low, a3 = VIA1 T2 counter high
|   d1 = value written by the write instruction
|   d6 = loop count - 1, d7 = $FF (the value loaded into T2)
| and returns T2 high, low, high in d2, d3, d4.

	.text
	.globl	bt_call
bt_call:
	move.l	4(%sp),%a1
	movem.l	%d2-%d7/%a2-%a4,-(%sp)
	move.l	%a1,-(%sp)
	move.l	(%a1),%a4
	move.l	4(%a1),%a0
	move.l	8(%a1),%a2
	move.l	12(%a1),%a3
	moveq	#0,%d6
	move.w	16(%a1),%d6
	move.l	24(%a1),%d1
	moveq	#-1,%d7
	moveq	#0,%d2
	moveq	#0,%d3
	moveq	#0,%d4
	moveq	#0,%d5
	move.l	28(%a1),%a1
	jsr	(%a4)
	move.l	(%sp)+,%a1
	move.b	%d2,19(%a1)
	move.b	%d3,20(%a1)
	move.b	%d4,21(%a1)
	movem.l	(%sp)+,%d2-%d7/%a2-%a4
	rts

| int bt_guard(void (*fn)(void *), void *arg, volatile uint32_t *vector)
|
| Calls fn(arg) with the bus error vector taken over, and returns 1 if a bus
| error ended it, else 0. Supervisor mode, interrupts masked. The nop waits
| for the last writes of the 68020 and up, so that their bus errors come
| while the vector is ours.

	.globl	bt_guard
bt_guard:
	move.l	12(%sp),%a0
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	%a0,-(%sp)
	move.l	(%a0),-(%sp)
	lea	guard_sp(%pc),%a1
	move.l	%sp,(%a1)
	lea	guard_fault(%pc),%a1
	move.l	%a1,(%a0)
	move.l	60(%sp),-(%sp)
	move.l	60(%sp),%a0
	jsr	(%a0)
	addq.l	#4,%sp
	nop
	moveq	#0,%d0
	bra.s	guard_end
guard_fault:
	move.l	guard_sp(%pc),%sp
	moveq	#1,%d0
guard_end:
	move.l	(%sp)+,%d1
	move.l	(%sp)+,%a0
	move.l	%d1,(%a0)
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

	.align	2
guard_sp:
	.long	0
