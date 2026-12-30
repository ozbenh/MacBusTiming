| MOOFWrite helpers. 68000 only, in supervisor mode.

	.text

| long CallGuarded(long (*function)(void))
|
| Calls a C function, and returns what it returns, or -2 if a bus error
| ended it.

	.globl	CallGuarded
CallGuarded:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	48(%sp),%a2
	move.l	8.w,-(%sp)
	lea	guardSP(%pc),%a3
	move.l	%sp,(%a3)
	lea	guardFault(%pc),%a3
	move.l	%a3,8.w
	jsr	(%a2)
	move.l	(%sp)+,8.w
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts
guardFault:
	move.l	guardSP(%pc),%sp
	move.l	(%sp)+,8.w
	moveq	#-2,%d0
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

	.align	2
guardSP:
	.long	0

| unsigned short SetSR(unsigned short sr): sets the status register, returns
| the old one. Retro68 passes a short in 2 bytes of the stack.

	.globl	SetSR
SetSR:
	move.w	%sr,%d0
	move.w	4(%sp),%sr
	rts

| The nibble readers below read the data register (Q6L, in the read state)
| until D7 is set. A nibble comes every 16 us (128 CPU clocks) and is lost if
| the next one comes before it is read, so the loops are short: the macro
| reads one into d0 in about 50 clocks. The readers give up when the budget
| of nibbles (d3) runs out, or when no nibble comes in about 5 ms: they then
| return -1, from the stack pointer kept in a2. They all save d2-d7 and a2-a4,
| so their arguments start at 40(sp).

	.macro	NIBBLE
	move.w	#2000,%d2
1:	move.b	(%a0),%d0
	dbmi	%d2,1b
	bpl	nibbleFail
	.endm

	.macro	ENTER
	movem.l	%d2-%d7/%a2-%a4,-(%sp)
	move.l	%sp,%a2
	.endm

	.macro	LEAVE
	movem.l	(%sp)+,%d2-%d7/%a2-%a4
	rts
	.endm

nibbleFail:
	move.l	%a2,%sp
	moveq	#-1,%d0
	LEAVE

| Reads nibbles until D5 AA and the nibble in d4, with the budget in d3
findMark:
	subq.l	#1,%d3
	bmi	nibbleFail
	NIBBLE
2:	cmp.b	#0xD5,%d0
	bne.s	findMark
	NIBBLE
	cmp.b	#0xAA,%d0
	bne.s	2b
	NIBBLE
	cmp.b	%d4,%d0
	bne.s	2b
	rts

| long FindAddress(volatile unsigned char *q6l, unsigned char *fields, long budget)
|
| Reads nibbles until an address mark (D5 AA 96), then the 5 nibbles of the
| address field into fields: track, sector, side, format, checksum. Returns 0,
| or -1.

	.globl	FindAddress
FindAddress:
	ENTER
	move.l	40(%sp),%a0
	move.l	44(%sp),%a1
	move.l	48(%sp),%d3
	move.b	#0x96,%d4
	bsr	findMark
	moveq	#4,%d5
3:	NIBBLE
	move.b	%d0,(%a1)+
	dbra	%d5,3b
	moveq	#0,%d0
	LEAVE

| long TimeDataField(volatile unsigned char *q6l, volatile unsigned char *via, unsigned char *buffer, long budget)
|
| Reads nibbles until a data mark (D5 AA AD), then the 706 nibbles after it
| into the buffer: the sector, 699 of data, 4 of checksum and DE AA if it is
| a data field. Returns the VIA timer 2 clocks from just after the mark to
| just after the last nibble (less than 65536), or -1.
|
| The next nibble comes 128 CPU clocks after the mark, and a VIA access can
| take 20: there is only time to read the timer low, then high. If the low
| byte was below 8, the high byte may have changed in between, and the
| reader returns -1 too. At the end it reads high, low, high, as ReadTimer2
| does in C.

	.globl	TimeDataField
TimeDataField:
	ENTER
	move.l	40(%sp),%a0
	move.l	44(%sp),%a3
	lea	0x1200(%a3),%a4		| T2CH
	lea	0x1000(%a3),%a3		| T2CL
	move.l	48(%sp),%a1
	move.l	52(%sp),%d3
	move.b	#0xAD,%d4
	bsr	findMark
	move.b	(%a3),%d6		| T2CL
	move.b	(%a4),%d7		| T2CH
	move.w	#705,%d5
3:	NIBBLE
	move.b	%d0,(%a1)+
	dbra	%d5,3b
	move.b	(%a4),%d2		| T2CH
	move.b	(%a3),%d0		| T2CL
	move.b	(%a4),%d1		| T2CH again
	cmp.b	%d2,%d1
	beq.s	4f
	tst.b	%d0
	bpl.s	4f
	move.b	%d1,%d2
4:	lsl.w	#8,%d2
	and.w	#0xFF,%d0
	or.w	%d2,%d0
	cmp.b	#8,%d6
	bcs.s	5f
	lsl.w	#8,%d7
	and.w	#0xFF,%d6
	or.w	%d7,%d6
	sub.w	%d0,%d6
	moveq	#0,%d0
	move.w	%d6,%d0
	LEAVE
5:	moveq	#-1,%d0
	LEAVE

| long ReadNibbles(volatile unsigned char *q6l, unsigned char *buffer, long count)
|
| Reads count nibbles (1 to 32767) into the buffer. Returns 0, or -1.

	.globl	ReadNibbles
ReadNibbles:
	ENTER
	move.l	40(%sp),%a0
	move.l	44(%sp),%a1
	move.l	48(%sp),%d5
	subq.w	#1,%d5
3:	NIBBLE
	move.b	%d0,(%a1)+
	dbra	%d5,3b
	moveq	#0,%d0
	LEAVE

| long WriteTrack(volatile unsigned char *iwm, unsigned char *data, long count, long *written)
|
| Writes count bytes (1 or more) through the IWM, back to back, as the IWM
| specification (rev 19) describes for its asynchronous mode. It first reads
| the status register (Q6H, then Q7L): unless a drive is enabled and the IWM
| is in its asynchronous mode it writes nothing, as with no drive enabled Q7H
| would write the mode register. Q7H with the first byte goes from the
| write-protect sense state to the write state. Then, for each byte, it reads
| the handshake register (Q6L) until bit 7 says the buffer is empty, and
| writes the byte to the data register (Q6H). After the last byte it waits
| for bit 6 to drop, when the IWM has no more bits, then leaves the write
| state (Q7L) and goes back to the read state (Q6L).
|
| Returns 0, 1 if the IWM ran out of bits before the end (an underrun), 2 if
| it wrote nothing (no drive enabled, or not asynchronous), 3 if the
| handshake register stopped changing. The bytes written go to *written.

	.globl	WriteTrack
WriteTrack:
	movem.l	%d2-%d3/%a2-%a4,-(%sp)
	move.l	24(%sp),%a0
	move.l	28(%sp),%a1
	move.l	32(%sp),%d3
	lea	0x1A00(%a0),%a2		| Q6H
	lea	0x1800(%a0),%a3		| Q6L
	lea	0x1E00(%a0),%a4		| Q7H
	moveq	#0,%d1
	tst.b	(%a2)			| Q6H: the status register
	move.b	0x1C00(%a0),%d0		| Q7L: read it
	btst	#5,%d0			| a drive is enabled
	beq.s	wtRefused
	btst	#1,%d0			| asynchronous mode
	beq.s	wtRefused
	move.b	(%a1)+,(%a4)		| Q7H: the write state, with the first byte
	addq.l	#1,%d1
	subq.l	#1,%d3
	beq.s	wtDrain
wtNext:
	move.w	#1000,%d2
1:	move.b	(%a3),%d0		| Q6L: the handshake register
	dbmi	%d2,1b
	bpl.s	wtStuck
	btst	#6,%d0			| 0: underrun
	beq.s	wtUnderrun
	move.b	(%a1)+,(%a2)		| Q6H: the next byte
	addq.l	#1,%d1
	subq.l	#1,%d3
	bne.s	wtNext
wtDrain:
	move.w	#2000,%d2
1:	move.b	(%a3),%d0
	btst	#6,%d0
	dbeq	%d2,1b
	bne.s	wtStuck
	moveq	#0,%d0
	bra.s	wtLeave
wtUnderrun:
	moveq	#1,%d0
	bra.s	wtLeave
wtRefused:
	moveq	#2,%d0
	bra.s	wtLeave
wtStuck:
	moveq	#3,%d0
wtLeave:
	tst.b	0x1C00(%a0)		| Q7L: leaves the write state
	tst.b	(%a3)			| Q6L: the read state
	move.l	36(%sp),%a1
	move.l	%d1,(%a1)
	movem.l	(%sp)+,%d2-%d3/%a2-%a4
	rts
