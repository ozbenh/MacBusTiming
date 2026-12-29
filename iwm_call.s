| IWMCheck helpers. 68000 only, in supervisor mode.
|
| iwm_hook is put in JRdData ($22E), the vector the Sony driver calls to read
| the data field of a sector. It runs HookBody instead, and returns its error
| in d0 with the condition codes set from it, as the driver expects.

	.text
	.globl	iwm_hook
iwm_hook:
	movem.l	%d1-%d7/%a0-%a6,-(%sp)
	jsr	HookBody
	ext.l	%d0
	movem.l	(%sp)+,%d1-%d7/%a0-%a6
	tst.w	%d0
	rts

| short iwm_run(const void *code, volatile uint8_t *q6l,
|               volatile uint8_t *status, uint8_t *out, short *budget)
|
| Runs generated sampling code with a4 = q6L, a0 = the address of the status
| read, a1 = out (3 bytes), d6 = the nibble budget, which is written back.
| Returns what the code returns (0 or -1), or -2 if a bus error ended it.

	.globl	iwm_run
iwm_run:
	movem.l	%d2-%d7/%a2-%a6,-(%sp)
	move.l	48(%sp),%a2
	move.l	52(%sp),%a4
	move.l	56(%sp),%a0
	move.l	60(%sp),%a1
	move.l	64(%sp),%a3
	move.w	(%a3),%d6
	move.l	%a3,-(%sp)
	move.l	8.w,-(%sp)
	lea	saved_sp(%pc),%a3
	move.l	%sp,(%a3)
	lea	run_fault(%pc),%a3
	move.l	%a3,8.w
	jsr	(%a2)
	move.l	(%sp)+,8.w
	move.l	(%sp)+,%a3
	move.w	%d6,(%a3)
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts
run_fault:
	move.l	saved_sp(%pc),%sp
	move.l	(%sp)+,8.w
	move.l	(%sp)+,%a3
	move.w	%d6,(%a3)
	moveq	#-2,%d0
	movem.l	(%sp)+,%d2-%d7/%a2-%a6
	rts

	.align	2
saved_sp:
	.long	0

| uint16_t iwm_sr(uint16_t sr): sets the status register, returns the old one

	.globl	iwm_sr
iwm_sr:
	move.w	%sr,%d0
	move.w	6(%sp),%sr
	rts
