| IWMCheck v3 helpers. 68000 only, in supervisor mode.
|
| IwmHook is put in JRdData ($22E), the vector the Sony driver calls to read
| the data field of a sector. It runs HookBody instead, and returns its error
| in d0 with the condition codes set from it, as the driver expects.

	.text
	.globl	IwmHook
IwmHook:
	movem.l	%d1-%d7/%a0-%a6,-(%sp)
	jsr	HookBody
	ext.l	%d0
	movem.l	(%sp)+,%d1-%d7/%a0-%a6
	tst.w	%d0
	rts

| short IwmRun(Ptr code, Ptr q6l, Ptr q6h, Ptr out, short *budget)
|
| Runs generated sampling code with a4 = Q6L, a0 = Q6H, a1 = out, d6 = the
| nibble budget, which is written back. Returns what the code returns
| (0 or -1), or -2 if a bus error ended it.

	.globl	IwmRun
IwmRun:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	48(%sp),%a2
	move.l	52(%sp),%a4
	move.l	56(%sp),%a0
	move.l	60(%sp),%a1
	move.l	64(%sp),%a3
	move.w	(%a3),%d6
	move.l	%a3,-(%sp)
	move.l	8.w,-(%sp)
	lea	savedSP(%pc),%a3
	move.l	%sp,(%a3)
	lea	runFault(%pc),%a3
	move.l	%a3,8.w
	jsr	(%a2)
	move.l	(%sp)+,8.w
	move.l	(%sp)+,%a3
	move.w	%d6,(%a3)
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts
runFault:
	move.l	savedSP(%pc),%sp
	move.l	(%sp)+,8.w
	move.l	(%sp)+,%a3
	move.w	%d6,(%a3)
	moveq	#-2,%d0
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

| long CallGuarded(long (*function)(void))
|
| Calls a C function, and returns what it returns, or -2 if a bus error
| ended it. The function may call IwmRun, which keeps its own stack pointer.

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
savedSP:
	.long	0
guardSP:
	.long	0

| unsigned short SetSR(unsigned short sr): sets the status register, returns
| the old one. Retro68 passes a short in 2 bytes of the stack.

	.globl	SetSR
SetSR:
	move.w	%sr,%d0
	move.w	4(%sp),%sr
	rts
