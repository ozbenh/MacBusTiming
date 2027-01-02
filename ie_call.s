| IWMEdge helpers. 68000 only, in supervisor mode. CallGuarded, SetSR,
| FindAddress and WriteTrack are MOOFWrite's (mw_call.s).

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

| The nibble readers read the data register (Q6L, in the read state) until
| D7 is set. In the fast modes a nibble comes every 16 us (128 CPU clocks)
| and is lost if the next one comes before it is read, so the loops are
| short. The readers give up when no nibble comes in about 5 ms, or when the
| budget of nibbles (d3) runs out: they then return -1, from the stack
| pointer kept in a2. They save d2-d7 and a2-a4, so their arguments start
| at 40(sp).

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

| long ReadMany(volatile unsigned char *q6l, unsigned char *buffer, long count)
|
| Reads count nibbles (1 or more) into the buffer, back to back. Returns 0,
| or -1 if a nibble didn't come.

	.globl	ReadMany
ReadMany:
	ENTER
	move.l	40(%sp),%a0
	move.l	44(%sp),%a1
	move.l	48(%sp),%d5
3:	NIBBLE
	move.b	%d0,(%a1)+
	subq.l	#1,%d5
	bne.s	3b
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
