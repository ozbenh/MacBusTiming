| Calls generated timing code and reads device registers, surviving a bus
| error. 68000 only: the vectors are at 0, and the machine must be in
| supervisor mode with interrupts masked.
|
| void st_call(struct st_args *args)
|
| The generated code expects:
|   a0 = address accessed, a1 = second address (the target of jsr)
|   a2 = VIA1 T2 counter low, a3 = VIA1 T2 counter high
|   d1 = value written, d6 = loop count - 1, d7 = $FF (loaded into T2)
| and returns T2 high, low, high in d2, d3, d4.
| args->fault is set if a bus error ended it.

	.text
	.globl	st_call
st_call:
	move.l	4(%sp),%a1
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	%a1,-(%sp)
	move.l	8.w,-(%sp)
	lea	saved_sp(%pc),%a4
	move.l	%sp,(%a4)
	lea	call_fault(%pc),%a4
	move.l	%a4,8.w
	move.l	(%a1),%a4
	move.l	4(%a1),%a0
	move.l	8(%a1),%a2
	move.l	12(%a1),%a3
	moveq	#0,%d6
	move.w	16(%a1),%d6
	move.l	24(%a1),%d1
	moveq	#-1,%d7
	moveq	#0,%d0
	moveq	#0,%d2
	moveq	#0,%d3
	moveq	#0,%d4
	moveq	#0,%d5
	move.l	28(%a1),%a1
	jsr	(%a4)
	move.l	(%sp)+,8.w
	move.l	(%sp)+,%a1
	move.b	%d2,19(%a1)
	move.b	%d3,20(%a1)
	move.b	%d4,21(%a1)
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts
call_fault:
	move.l	saved_sp(%pc),%sp
	move.l	(%sp)+,8.w
	move.l	(%sp)+,%a1
	move.b	#1,22(%a1)
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

| int st_peek(volatile uint8_t *addr)
| The byte at addr, or -1 on a bus error

	.globl	st_peek
st_peek:
	move.l	4(%sp),%a0
	move.l	8.w,-(%sp)
	lea	saved_sp(%pc),%a1
	move.l	%sp,(%a1)
	lea	peek_fault(%pc),%a1
	move.l	%a1,8.w
	moveq	#0,%d0
	move.b	(%a0),%d0
	move.l	(%sp)+,8.w
	rts
peek_fault:
	move.l	saved_sp(%pc),%sp
	move.l	(%sp)+,8.w
	moveq	#-1,%d0
	rts

	.align	2
saved_sp:
	.long	0

| void st_spin(uint32_t loops): a fixed register-only loop of 10 x loops
| clocks at full speed, fetched from RAM

	.globl	st_spin
st_spin:
	move.l	4(%sp),%d0
	subq.l	#1,%d0
1:	subq.l	#1,%d0
	bne.s	1b
	rts

| uint32_t st_fnv(const uint8_t *p, uint32_t n): 32-bit FNV-1a, with the
| multiplication by $01000193 done as x * $193 + (x << 24)

	.globl	st_fnv
st_fnv:
	move.l	4(%sp),%a0
	move.l	8(%sp),%d1
	movem.l	%d2-%d4,-(%sp)
	move.l	#0x811C9DC5,%d0
	move.w	#0x193,%d4
2:	move.b	(%a0)+,%d2
	eor.b	%d2,%d0
	move.l	%d0,%d2
	move.l	%d0,%d3
	swap	%d2
	mulu	%d4,%d2
	swap	%d2
	clr.w	%d2
	mulu	%d4,%d0
	add.l	%d2,%d0
	lsl.w	#8,%d3
	swap	%d3
	clr.w	%d3
	add.l	%d3,%d0
	subq.l	#1,%d1
	bne.s	2b
	movem.l	(%sp)+,%d2-%d4
	rts

| void st_restart(struct restart_args *args)
|
| The restart of a VIA timer as The Surgeon's check does it, with the other
| timer as the reference: the reference started at $FFFF, then n x (restart
| the timer, spin, read it high then low into the buffer), then the
| reference read high, low, high. a1 and a2 are placed so that $800 and $A00
| from them are the low and high counter of the timer and of the reference.
| Interrupts masked. Both latches low are set to $FF first.

	.globl	st_restart
st_restart:
	move.l	4(%sp),%a0
	movem.l	%d2-%d6/%a2-%a3,-(%sp)
	move.l	(%a0),%a1
	move.l	4(%a0),%a3
	move.w	8(%a0),%d4
	move.w	10(%a0),%d5
	move.l	16(%a0),%a2
	move.b	#-1,0x0800(%a1)
	move.b	#-1,0x0800(%a2)
	move.b	#-1,0x0A00(%a2)
1:	move.b	#-1,0x0A00(%a1)
	move.w	%d5,%d0
2:	dbf	%d0,2b
	move.b	0x0A00(%a1),(%a3)+
	move.b	0x0800(%a1),(%a3)+
	dbf	%d4,1b
	move.b	0x0A00(%a2),%d2
	move.b	0x0800(%a2),%d3
	move.b	0x0A00(%a2),%d6
	move.b	%d2,12(%a0)
	move.b	%d3,13(%a0)
	move.b	%d6,14(%a0)
	movem.l	(%sp)+,%d2-%d6/%a2-%a3
	rts

| void st_readback(struct restart_args *args)
|
| n x (restart the timer, read its low byte; restart, nop, read; restart,
| 2 nops, read), the three low bytes into the buffer; the latch low is set
| to $FF first

	.globl	st_readback
st_readback:
	move.l	4(%sp),%a0
	movem.l	%d4/%a3,-(%sp)
	move.l	(%a0),%a1
	move.l	4(%a0),%a3
	move.w	8(%a0),%d4
	move.b	#-1,0x0800(%a1)
1:	move.b	#-1,0x0A00(%a1)
	move.b	0x0800(%a1),(%a3)+
	move.b	#-1,0x0A00(%a1)
	nop
	move.b	0x0800(%a1),(%a3)+
	move.b	#-1,0x0A00(%a1)
	nop
	nop
	move.b	0x0800(%a1),(%a3)+
	dbf	%d4,1b
	movem.l	(%sp)+,%d4/%a3
	rts

| void st_runout(struct restart_args *args)
|
| n x (latch low = N, load the timer by writing 0 to its high counter, read
| the first register, read the counter low), the two bytes into the buffer.
| a1 as for st_restart; the first register is the counter low, or with
| args->hi1 set, the IFR (a2 = the VIA). Interrupts masked.

	.globl	st_runout
st_runout:
	move.l	4(%sp),%a0
	movem.l	%d4-%d5/%a2-%a3,-(%sp)
	move.l	(%a0),%a1
	move.l	4(%a0),%a3
	move.w	8(%a0),%d4
	move.w	10(%a0),%d5
	move.l	16(%a0),%a2
	tst.b	12(%a0)
	bne.s	2f
1:	move.b	%d5,0x0800(%a1)
	move.b	#0,0x0A00(%a1)
	move.b	0x0800(%a1),(%a3)+
	move.b	0x0800(%a1),(%a3)+
	dbf	%d4,1b
	bra.s	3f
2:	move.b	%d5,0x0800(%a1)
	move.b	#0,0x0A00(%a1)
	move.b	0x1A00(%a2),(%a3)+
	move.b	0x0800(%a1),(%a3)+
	dbf	%d4,2b
3:	movem.l	(%sp)+,%d4-%d5/%a2-%a3
	rts

| void st_sweep_pair(struct restart_args *args)
|
| Starts timer 1 with the latch at $32DE: run free (ACR set by the caller),
| it counts one frame, 13024 VIA cycles, per period. Then n x (its counter
| low twice and its counter high, into the buffer; a delay of 0 to 15 dbf
| turns of 10 clocks and 0 to 3 nop and dbf turns of 14 clocks, from a
| 16-bit LFSR, $B400, seeded $ACE1). a1 = the VIA.

	.globl	st_sweep_pair
st_sweep_pair:
	move.l	4(%sp),%a0
	movem.l	%d4-%d5/%a3,-(%sp)
	move.l	(%a0),%a1
	move.l	4(%a0),%a3
	move.w	8(%a0),%d4
	move.w	#0xACE1,%d5
	move.b	#0xDE,0x0800(%a1)
	move.b	#0x32,0x0A00(%a1)
1:	move.b	0x0800(%a1),(%a3)+
	move.b	0x0800(%a1),(%a3)+
	move.b	0x0A00(%a1),(%a3)+
	lsr.w	#1,%d5
	bcc.s	3f
	eor.w	#0xB400,%d5
3:	move.w	%d5,%d0
	and.w	#15,%d0
2:	dbf	%d0,2b
	move.w	%d5,%d0
	lsr.w	#4,%d0
	and.w	#3,%d0
	bra.s	5f
4:	nop
5:	dbf	%d0,4b
	dbf	%d4,1b
	movem.l	(%sp)+,%d4-%d5/%a3
	rts

| void st_sweep_restart(struct restart_args *args)
|
| Timer 1 as in st_sweep_pair. n x (timer 1 low; restart timer 2 by writing
| $FF to its counter high, its latch low at $FF; a delay of 0 to 15 dbf
| turns, as in st_sweep_pair; timer 2 high, then low, as The Surgeon reads them; timer 1 low,
| then high), the five bytes into the buffer. a1 = the VIA.

	.globl	st_sweep_restart
st_sweep_restart:
	move.l	4(%sp),%a0
	movem.l	%d4-%d5/%a3,-(%sp)
	move.l	(%a0),%a1
	move.l	4(%a0),%a3
	move.w	8(%a0),%d4
	move.w	#0xACE1,%d5
	move.b	#-1,0x1000(%a1)
	move.b	#0xDE,0x0800(%a1)
	move.b	#0x32,0x0A00(%a1)
1:	move.b	0x0800(%a1),(%a3)+
	move.b	#-1,0x1200(%a1)
	lsr.w	#1,%d5
	bcc.s	3f
	eor.w	#0xB400,%d5
3:	move.w	%d5,%d0
	and.w	#15,%d0
2:	dbf	%d0,2b
	move.b	0x1200(%a1),(%a3)+
	move.b	0x1000(%a1),(%a3)+
	move.b	0x0800(%a1),(%a3)+
	move.b	0x0A00(%a1),(%a3)+
	dbf	%d4,1b
	movem.l	(%sp)+,%d4-%d5/%a3
	rts
