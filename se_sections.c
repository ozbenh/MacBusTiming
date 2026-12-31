/*
 * The sections of SETiming v2, which BusTiming runs after its own on the
 * Macintosh Plus, SE and Classic. The code is SETiming's, so that its
 * numbers stay comparable with SETiming v2 runs.
 *
 * SETiming: where the time goes on a Macintosh SE (or Plus, or Classic).
 *
 * Measures 68000 instructions, accesses to RAM, ROM, the screen and the chips
 * of the logic board, the cost of common system calls, each phase of a SCSI
 * command, and the File Manager. Runs the same fixed work everywhere, so that
 * a real machine and an emulator can be compared line by line.
 *
 * The VIA timers count at a tenth of the CPU clock.
 * - Short runs borrow timer 2 with interrupts masked and give it back.
 * - System calls and SCSI need the interrupts. Timer 2 belongs to the Time
 *   Manager, which loads it for each task, so they use timer 1 when nobody
 *   else does: loaded with $FFFF, it counts 65536 ticks around, and Ticks says
 *   how many times it went around. System 7 has the Microseconds call.
 *
 * The disk is only read by the raw SCSI part. Writes go through the File
 * Manager, to a scratch file that is deleted at the end.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <Gestalt.h>
#include <Files.h>
#include <Memory.h>
#include <OSUtils.h>
#include <Events.h>
#include <Traps.h>

#define VERSION "7"

/* Low memory globals */
#define LM_MEMTOP		0x108
#define LM_TICKS		0x16A
#define LM_VIA			0x1D4
#define LM_SCCRD		0x1D8
#define LM_SCCWR		0x1DC
#define LM_IWM			0x1E0
#define LM_PORTBUSE		0x291
#define LM_ROMBASE		0x2AE
#define LM_SCRNBASE		0x824

/* VIA registers, $200 apart */
#define VIA_DDRB	0x0400
#define VIA_T1CL	0x0800
#define VIA_T1CH	0x0A00
#define VIA_T1LL	0x0C00
#define VIA_T1LH	0x0E00
#define VIA_T2CL	0x1000
#define VIA_T2CH	0x1200
#define VIA_ACR		0x1600
#define VIA_IFR		0x1A00
#define VIA_IER		0x1C00
#define VIA_IRQ_T1	0x40
#define VIA_IRQ_T2	0x20
#define ACR_T1_PB7	0x80
#define VIA_IRQ_CA1	0x02

#define VIA_HZ			783360
/* A frame is 370 lines of 352 CPU clocks, and the VIA counts every 10 clocks */
#define VIA_PER_FRAME	13024

/* 5380 at its fixed address on the 68000 compacts: reads even, writes odd */
#define NCR_BASE		0x580000
#define NCR_MODE_RD		(NCR_BASE + 0x20)
#define NCR_MODE_WR		(NCR_BASE + 0x21)
#define NCR_CSR			(NCR_BASE + 0x40)
#define CSR_IO			0x04
#define CSR_CD			0x08
#define CSR_REQ			0x20
#define CSR_BSY			0x40

/* Around the timed block */
#define OP_START_LO	0x1487	/* move.b d7,(a2) */
#define OP_START_HI	0x1687	/* move.b d7,(a3) */
#define OP_FILL		0x2A01	/* move.l d1,d5 */
#define OP_DBRA_D6	0x51CE	/* dbra d6,<disp> */
#define OP_STOP_1	0x1413	/* move.b (a3),d2 */
#define OP_STOP_2	0x1612	/* move.b (a2),d3 */
#define OP_STOP_3	0x1813	/* move.b (a3),d4 */
#define OP_RTS		0x4E75

static inline uint32_t lm32(uint32_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline uint32_t ticks(void)
{
	return *(volatile uint32_t *)LM_TICKS;
}

static inline uint16_t DisableIRQ(void)
{
	uint16_t sr;
	__asm__ volatile("move.w %%sr,%0\n\tori.w #0x0700,%%sr" : "=d"(sr) : : "cc", "memory");
	return sr;
}

static inline void RestoreIRQ(uint16_t sr)
{
	__asm__ volatile("move.w %0,%%sr" : : "d"(sr) : "cc", "memory");
}

struct st_args
{
	void *code;					/* 0 */
	volatile uint8_t *target;	/* 4 */
	volatile uint8_t *t2l;		/* 8 */
	volatile uint8_t *t2h;		/* 12 */
	uint16_t loops;				/* 16: loop count - 1 */
	uint8_t pad1;
	uint8_t hi1, lo, hi2;		/* 19, 20, 21 */
	uint8_t fault;				/* 22 */
	uint8_t pad2;
	uint32_t wval;				/* 24 */
	void *target2;				/* 28 */
};
_Static_assert(offsetof(struct st_args, loops) == 16, "st_args layout");
_Static_assert(offsetof(struct st_args, fault) == 22, "st_args layout");
_Static_assert(offsetof(struct st_args, wval) == 24, "st_args layout");
_Static_assert(offsetof(struct st_args, target2) == 28, "st_args layout");

extern void st_call(struct st_args *args);
extern int st_peek(volatile uint8_t *addr);
extern void st_spin(uint32_t loops);
extern uint32_t st_fnv(const uint8_t *p, uint32_t n);

struct restart_args
{
	volatile uint8_t *timer;	/* 0: the timer's counter low, less $800 */
	uint8_t *buf;				/* 4 */
	uint16_t loops;				/* 8: loop count - 1 */
	uint16_t spin;				/* 10 */
	uint8_t hi1, lo, hi2;		/* 12, 13, 14: the reference at the end */
	uint8_t pad;
	volatile uint8_t *ref;		/* 16: the reference's counter low, less $800 */
};
_Static_assert(offsetof(struct restart_args, spin) == 10, "restart_args layout");
_Static_assert(offsetof(struct restart_args, hi1) == 12, "restart_args layout");
_Static_assert(offsetof(struct restart_args, ref) == 16, "restart_args layout");

extern void st_restart(struct restart_args *args);
extern void st_readback(struct restart_args *args);
extern void st_runout(struct restart_args *args);
extern void st_sweep_pair(struct restart_args *args);
extern void st_sweep_restart(struct restart_args *args);

static volatile uint8_t *via;
static uint8_t viaIER;
static uint32_t spinPerMs;
static uint32_t vblMisses, faults, disturbed;
static uint16_t t0;

static uint16_t *codeBuf;
static uint8_t *ramBuf;
static uint8_t *ioBuf;
#define IO_BYTES	32768L

/* BusTiming's output, saved with its results */
void out(const char *format, ...);
void outFileOnly(const char *format, ...);

/* VIA ticks to tenths of microseconds */
static uint32_t Us10(uint32_t t)
{
	return (uint32_t)((unsigned long long)t * 10000000ULL / VIA_HZ);
}

static const char *Fmt10(uint32_t v)
{
	static char bufs[8][16];
	static int next;
	char *b = bufs[next++ & 7];
	sprintf(b, "%lu.%lu", (unsigned long)(v / 10), (unsigned long)(v % 10));
	return b;
}

static void Sort32(uint32_t *v, int n)
{
	for (int i = 1; i < n; i++)
	{
		uint32_t x = v[i];
		int j = i - 1;
		while (j >= 0 && v[j] > x)
		{
			v[j + 1] = v[j];
			j--;
		}
		v[j + 1] = x;
	}
}

/*
 * Short runs: interrupts masked, timer 2 borrowed
 */
static void timerLoad(uint16_t count)
{
	via[VIA_T2CL] = count & 0xFF;
	via[VIA_T2CH] = count >> 8;
}

/* A count from its high, low, high bytes */
static uint16_t Count(uint8_t hi1, uint8_t lo, uint8_t hi2)
{
	return ((uint16_t)((hi1 == hi2 || lo < 0x80) ? hi1 : hi2) << 8) | lo;
}

static uint16_t windowSR;
static uint32_t windowUsed;
static bool borrowedPending;
static uint16_t borrowedCount;

/*
 * Waits for the start of the vertical blanking, CA1, with interrupts masked:
 * a VBL interrupt handled (Ticks changes), most of a frame with interrupts
 * enabled, then CA1 polled. The flag is left set, so the VBL interrupt is
 * served late, after the window.
 */
static uint16_t vblWindowBegin(void)
{
	for (int tries = 0; tries < 8; tries++)
	{
		uint32_t t = ticks();
		while (ticks() == t)
		{
		}
		t = ticks();
		st_spin(spinPerMs * 12);
		uint16_t sr = DisableIRQ();
		if (ticks() == t && !(via[VIA_IFR] & VIA_IRQ_CA1))
		{
			uint32_t guard = 20000;
			while (!(via[VIA_IFR] & VIA_IRQ_CA1) && --guard)
			{
			}
			if (guard)
			{
				return sr;
			}
		}
		RestoreIRQ(sr);
	}
	vblMisses++;
	return DisableIRQ();
}

static void BorrowTimer(void)
{
	via[VIA_IER] = VIA_IRQ_T2;
	borrowedPending = via[VIA_IFR] & VIA_IRQ_T2;
	uint8_t hi1 = via[VIA_T2CH], lo = via[VIA_T2CL];
	borrowedCount = Count(hi1, lo, via[VIA_T2CH]);
	windowUsed = 0;
}

/* Gives the timer back with the count it had, less the ticks we used */
static void ReturnTimer(void)
{
	uint32_t used = windowUsed + 4;
	timerLoad(borrowedPending || borrowedCount <= used + 1 ? 1 : borrowedCount - used);
	if (viaIER & VIA_IRQ_T2)
	{
		via[VIA_IER] = 0x80 | VIA_IRQ_T2;
	}
}

static void WindowBegin(void)
{
	windowSR = vblWindowBegin();
	BorrowTimer();
}

static void WindowEnd(void)
{
	ReturnTimer();
	RestoreIRQ(windowSR);
}

static uint16_t Run(struct st_args *a)
{
	a->fault = 0;
	st_call(a);
	if (a->fault)
	{
		faults++;
		windowUsed += 1000;
		return 0;
	}
	uint16_t t = 0xFFFF - Count(a->hi1, a->lo, a->hi2);
	windowUsed += t;
	return t;
}

/* Iterations of st_spin per millisecond */
static void CalibrateSpin(void)
{
	uint16_t sr = DisableIRQ();
	BorrowTimer();
	timerLoad(0xFFFF);
	st_spin(1000);
	uint8_t hi1 = via[VIA_T2CH], lo = via[VIA_T2CL];
	uint16_t t = 0xFFFF - Count(hi1, lo, via[VIA_T2CH]);
	windowUsed = t;
	ReturnTimer();
	RestoreIRQ(sr);
	spinPerMs = t ? 1000UL * 783 / t : 700;
}

/* Start the timer; loop: n x (op, k x filler); dbra; read the timer */
static void Generate(const uint16_t *op, int words, int n, int k)
{
	uint16_t *p = codeBuf;

	*p++ = OP_START_LO;
	*p++ = OP_START_HI;
	uint16_t *loop = p;
	for (int i = 0; i < n; i++)
	{
		for (int w = 0; w < words; w++)
		{
			*p++ = op[w];
		}
		for (int j = 0; j < k; j++)
		{
			*p++ = OP_FILL;
		}
	}
	*p++ = OP_DBRA_D6;
	*p = (uint16_t)((loop - p) * 2);
	p++;
	*p++ = OP_STOP_1;
	*p++ = OP_STOP_2;
	*p++ = OP_STOP_3;
	*p++ = OP_RTS;
}

#define REPEATS 5

/* The ticks of n x loops instructions: the fastest of the repeats, or 0 on a bus error */
static uint32_t Timed(struct st_args *a, const uint16_t *op, int words, int n, int k, uint32_t loops,
		void (*pre)(struct st_args *), void (*post)(void))
{
	uint32_t best = 0xFFFFFFFF;

	Generate(op, words, n, k);
	a->code = codeBuf;
	a->t2l = &via[VIA_T2CL];
	a->t2h = &via[VIA_T2CH];
	a->loops = loops - 1;
	for (int i = 0; i < REPEATS; i++)
	{
		WindowBegin();
		if (pre)
		{
			pre(a);
		}
		uint32_t t = Run(a);
		if (post)
		{
			post();
		}
		WindowEnd();
		if (a->fault)
		{
			return 0;
		}
		if (t < best)
		{
			best = t;
		}
	}
	return best > t0 ? best - t0 : 1;
}

/* CPU clocks per instruction, in hundredths */
static uint32_t Clk100(uint32_t t, uint32_t count)
{
	return t * 1000 / count;
}

static const char *Fmt100(uint32_t v)
{
	static char bufs[8][16];
	static int next;
	char *b = bufs[next++ & 7];
	sprintf(b, "%lu.%02lu", (unsigned long)(v / 100), (unsigned long)(v % 100));
	return b;
}

/*
 * 1. Instructions, fetched from RAM
 */
enum { AT_RAM, AT_ROM, AT_SCREEN };

static const struct
{
	const char *name;
	uint16_t op[3];
	uint8_t words;
	uint8_t clocks;		/* MC68000 User's Manual, section 8: sets the amount of work */
	uint8_t at;
} instructions[] =
{
	{ "nop", { 0x4E71 }, 1, 4, AT_RAM },
	{ "move.l d1,d5", { 0x2A01 }, 1, 4, AT_RAM },
	{ "addq.l #1,d5", { 0x5285 }, 1, 8, AT_RAM },
	{ "add.l d1,d5", { 0xDA81 }, 1, 8, AT_RAM },
	{ "lsl.l #8,d5", { 0xE18D }, 1, 24, AT_RAM },
	{ "mulu d1,d5", { 0xCAC1 }, 1, 54, AT_RAM },
	{ "moveq;divu d1,d5", { 0x7A7F, 0x8AC1 }, 2, 144, AT_RAM },
	{ "bra.s", { 0x6002, 0x4E71 }, 2, 10, AT_RAM },
	{ "jsr (a1);rts", { 0x4E91 }, 1, 32, AT_RAM },
	{ "move.b (a0),d0", { 0x1010 }, 1, 8, AT_RAM },
	{ "move.w (a0),d0", { 0x3010 }, 1, 8, AT_RAM },
	{ "move.l (a0),d0", { 0x2010 }, 1, 12, AT_RAM },
	{ "move.l 8(a0),d0", { 0x2028, 0x0008 }, 2, 16, AT_RAM },
	{ "move.b d1,(a0)", { 0x1081 }, 1, 8, AT_RAM },
	{ "move.w d1,(a0)", { 0x3081 }, 1, 8, AT_RAM },
	{ "move.l d1,(a0)", { 0x2081 }, 1, 12, AT_RAM },
	{ "movem.l 15r,(a0)", { 0x48D0, 0x7FFF }, 2, 128, AT_RAM },
	{ "ROM move.w (a0),d0", { 0x3010 }, 1, 8, AT_ROM },
	{ "ROM move.l (a0),d0", { 0x2010 }, 1, 12, AT_ROM },
	{ "scr move.w (a0),d0", { 0x3010 }, 1, 8, AT_SCREEN },
};
#define N_INSTRUCTIONS (sizeof(instructions) / sizeof(instructions[0]))

static void MeasureInstructions(void)
{
	static uint16_t rtsStub = OP_RTS;

	out("\n1. Instructions (code in RAM), CPU clocks each, loop included\n"
		"blank: in the vertical blanking. frame: over about two whole frames, with the\n"
		"video taking its share of the RAM. man: MC68000 manual.\n");
	out("%-20s %5s %8s %8s\n", "", "man", "blank", "frame");
	for (size_t i = 0; i < N_INSTRUCTIONS; i++)
	{
		struct st_args a = {0};
		const int clocks = instructions[i].clocks;
		int n = 1500 / clocks;

		if (n > 64)
		{
			n = 64;
		}
		a.target = instructions[i].at == AT_ROM ? (volatile uint8_t *)lm32(LM_ROMBASE) + 0x100 :
				instructions[i].at == AT_SCREEN ? (volatile uint8_t *)lm32(LM_SCRNBASE) : ramBuf;
		a.target2 = &rtsStub;
		a.wval = 0x5A5A5A5A;

		/* The same work on every machine */
		const uint32_t block = (uint32_t)n * clocks + 10;
		uint32_t loops = 5000 / block;
		if (loops < 1)
		{
			loops = 1;
		}
		uint32_t blank = Timed(&a, instructions[i].op, instructions[i].words, n, 0, loops, NULL, NULL);
		uint32_t longLoops = 2UL * VIA_PER_FRAME * 10 * 85 / 100 / block;
		uint32_t frame = Timed(&a, instructions[i].op, instructions[i].words, n, 0, longLoops, NULL, NULL);
		out("%-20s %5d %8s %8s\n", instructions[i].name, clocks, Fmt100(Clk100(blank, n * loops)),
				Fmt100(Clk100(frame, n * longLoops)));
	}
}

/*
 * 2. Accesses to the chips, in the vertical blanking
 */
static const int8_t fillers[] = { 0, 1, 2, 3, 4, 6, 8, 12 };
#define N_FILLERS sizeof(fillers)

static volatile uint8_t *iwm, *writeSource;

static void PreWriteBack(struct st_args *a)
{
	a->wval = *writeSource;
}

/*
 * IWM: Q7L then Q6H selects the status register, and Q6L puts the state lines
 * back. A SWIM in its ISM mode reads its mode, setup and phases registers.
 */
static void PreIwm(struct st_args *a)
{
	(void)a;
	(void)iwm[0x1C00];
	(void)iwm[0x1A00];
}

static void PostIwm(void)
{
	(void)iwm[0x1800];
}

/* Whether the floppy drive is off: with no disk in, it is */
static bool IwmIdle(void)
{
	for (int i = 0; i < 20; i++)
	{
		uint16_t sr = DisableIRQ();
		uint8_t first = iwm[0x1C00];
		(void)iwm[0x1A00];
		uint8_t status = iwm[0x1C00];
		(void)iwm[0x1800];
		RestoreIRQ(sr);

		bool ism = (status & 0x40) && first == status;
		if (!(status & (ism ? 0x98 : 0x20)))
		{
			return true;
		}
		uint32_t t = ticks();
		while (ticks() - t < 30)
		{
		}
	}
	return false;
}

static void MeasureAccess(const char *name, volatile uint8_t *addr, bool write, volatile uint8_t *source,
		void (*pre)(struct st_args *), void (*post)(void))
{
	static const uint16_t rd = 0x1010, wr = 0x1081;
	char line[128];
	int len = sprintf(line, "%-18s", name);
	struct st_args a = {0};

	a.target = addr;
	a.target2 = ramBuf;
	writeSource = source;
	for (size_t f = 0; f < N_FILLERS; f++)
	{
		const int k = fillers[f];
		const int n = 16;
		/* Less work than for instructions: the slowest device accesses still fit the blanking */
		uint32_t loops = 3000 / (n * (12 + 4 * k) + 10);
		if (loops < 1)
		{
			loops = 1;
		}
		uint32_t t = Timed(&a, write ? &wr : &rd, 1, n, k, loops, source ? PreWriteBack : pre, post);
		if (a.fault)
		{
			len += sprintf(line + len, " bus error");
			break;
		}
		len += sprintf(line + len, " %7s", Fmt100(Clk100(t, n * loops)));
	}
	out("%s\n", line);
}

static void MeasureDevices(void)
{
	char line[128];
	int len = sprintf(line, "%-18s", "fillers");
	volatile uint8_t *sccRd = (volatile uint8_t *)lm32(LM_SCCRD);
	volatile uint8_t *sccWr = (volatile uint8_t *)lm32(LM_SCCWR);
	volatile uint8_t *screen = (volatile uint8_t *)lm32(LM_SCRNBASE);

	out("\n2. Byte accesses, in the vertical blanking: CPU clocks from one to the next,\n"
		"with 0 to 12 register moves (4 clocks each) in between\n");
	for (size_t f = 0; f < N_FILLERS; f++)
	{
		len += sprintf(line + len, " %7d", fillers[f]);
	}
	out("%s\n", line);

	MeasureAccess("RAM read", ramBuf, false, NULL, NULL, NULL);
	MeasureAccess("RAM write", ramBuf, true, ramBuf, NULL, NULL);
	MeasureAccess("ROM read", (volatile uint8_t *)lm32(LM_ROMBASE) + 0x100, false, NULL, NULL, NULL);
	MeasureAccess("Screen read", screen, false, NULL, NULL, NULL);
	MeasureAccess("Screen write", screen, true, screen, NULL, NULL);
	MeasureAccess("VIA DDRB read", via + VIA_DDRB, false, NULL, NULL, NULL);
	MeasureAccess("VIA IER read", via + VIA_IER, false, NULL, NULL, NULL);
	MeasureAccess("VIA DDRB write", via + VIA_DDRB, true, via + VIA_DDRB, NULL, NULL);
	if (sccRd == (volatile uint8_t *)0x9FFFF8 && sccWr == (volatile uint8_t *)0xBFFFF9)
	{
		/* Channel A control: RR0, and a null command in WR0 */
		MeasureAccess("SCC RR0 read", sccRd + 2, false, NULL, NULL, NULL);
		static uint8_t zero;
		MeasureAccess("SCC WR0 write 0", sccWr + 2, true, &zero, NULL, NULL);
	}
	iwm = (volatile uint8_t *)lm32(LM_IWM);
	if (iwm == (volatile uint8_t *)0xDFE1FF && IwmIdle())
	{
		MeasureAccess("IWM/SWIM read", iwm + 0x1C00, false, NULL, PreIwm, PostIwm);
	}
	else
	{
		out("IWM/SWIM           skipped (drive on?)\n");
	}
	MeasureAccess("5380 status read", (volatile uint8_t *)NCR_CSR, false, NULL, NULL, NULL);
	MeasureAccess("5380 mode write", (volatile uint8_t *)NCR_MODE_WR, true,
			(volatile uint8_t *)NCR_MODE_RD, NULL, NULL);
}

/*
 * Long measurements, interrupts enabled: a timer only read, with Ticks
 */
struct stamp
{
	uint32_t ticks;		/* Or microseconds */
	uint16_t count;
};

enum { SW_MICROSECONDS, SW_TIMER1, SW_TIMER2 };
static int stopwatch;
static bool timer1Started;
static uint8_t t1LatchLo, t1LatchHi;

/* Timer 1 is free if its interrupt and its output on PB7 are off */
static bool Timer1Free(void)
{
	return !(viaIER & VIA_IRQ_T1) && !(via[VIA_ACR] & ACR_T1_PB7);
}

/* Counts 65536 ticks around, with or without reloads from the latch */
static void Timer1Start(void)
{
	uint16_t sr = DisableIRQ();
	t1LatchLo = via[VIA_T1LL];
	t1LatchHi = via[VIA_T1LH];
	via[VIA_T1LL] = 0xFF;
	via[VIA_T1CH] = 0xFF;
	RestoreIRQ(sr);
}

/* Puts the latch back; the count goes on */
static void Timer1Stop(void)
{
	via[VIA_T1LL] = t1LatchLo;
	via[VIA_T1LH] = t1LatchHi;
}

static uint16_t Timer1(void)
{
	uint8_t hi1 = via[VIA_T1CH], lo = via[VIA_T1CL];
	return Count(hi1, lo, via[VIA_T1CH]);
}

/*
 * Reads timer 2, interrupts masked, unless that would take its interrupt
 * from the Time Manager: reading the low byte clears the flag. Not if the
 * timer may be about to fire, or has.
 */
static bool Timer2(uint16_t *count)
{
	uint8_t hi1 = via[VIA_T2CH];
	if ((via[VIA_IER] & VIA_IRQ_T2) && (hi1 == 0 || (via[VIA_IFR] & VIA_IRQ_T2)))
	{
		return false;
	}
	uint8_t lo = via[VIA_T2CL];
	*count = Count(hi1, lo, via[VIA_T2CH]);
	return true;
}

/* Microseconds trap: high long in a0, low long in d0 */
static uint32_t microseconds(void)
{
	uint32_t lo;
	__asm__ volatile(".short 0xa193\n\tmove.l %%d0,%0" : "=g"(lo) : : "d0", "d1", "a0", "a1", "memory");
	return lo;
}

static struct stamp Now(void)
{
	struct stamp s;

	if (stopwatch == SW_MICROSECONDS)
	{
		s.ticks = microseconds();
		s.count = 0;
		return s;
	}
	for (;;)
	{
		uint16_t sr = DisableIRQ();
		if (stopwatch == SW_TIMER1)
		{
			s.count = Timer1();
		}
		else if (!Timer2(&s.count))
		{
			/* Until the Time Manager has served it */
			RestoreIRQ(sr);
			continue;
		}
		s.ticks = ticks();
		RestoreIRQ(sr);
		return s;
	}
}

static uint32_t stampCost;

/* VIA ticks between two stamps, less the cost of a stamp */
static uint32_t Elapsed(const struct stamp *a, const struct stamp *b)
{
	uint32_t low = (uint16_t)(a->count - b->count);

	if (stopwatch == SW_MICROSECONDS)
	{
		low = (uint32_t)((unsigned long long)(b->ticks - a->ticks) * VIA_HZ / 1000000);
		return low > stampCost ? low - stampCost : 0;
	}
	uint32_t estimate = (b->ticks - a->ticks) * VIA_PER_FRAME;

	if (estimate > low)
	{
		low += (estimate - low + 32768) & 0xFFFF0000UL;
	}
	return low > stampCost ? low - stampCost : 0;
}

/*
 * The count at a tick, plus the ticks so far in timer counts: it stays the
 * same for as long as nobody loads the timer and no tick is lost, since a
 * frame is exactly VIA_PER_FRAME counts.
 */
static uint16_t Phase(void)
{
	uint32_t t = ticks();
	struct stamp s;

	if (stopwatch == SW_MICROSECONDS)
	{
		return 0;
	}
	do
	{
		while (ticks() == t)
		{
		}
		t = ticks();
		s = Now();
	} while (s.ticks != t);
	return (uint16_t)(s.count + t * VIA_PER_FRAME);
}

static bool SamePhase(uint16_t a, uint16_t b)
{
	int16_t d = (int16_t)(a - b);
	return d > -1500 && d < 1500;
}

static void CalibrateStamp(void)
{
	uint32_t v[15];

	stampCost = 0;
	for (int i = 0; i < 15; i++)
	{
		struct stamp a = Now(), b = Now();
		v[i] = Elapsed(&a, &b);
	}
	Sort32(v, 15);
	stampCost = v[7];
}

/*
 * How often the Time Manager loads timer 2, for about a second: a load shows
 * as timer 2 no longer counting in step with timer 1. Big: by over 2 ms.
 */
static void MeasureTimer2Loads(void)
{
	enum { MAX_LOADS = 64 };
	uint32_t at[MAX_LOADS], to[MAX_LOADS];
	int loads = 0, big = 0;
	uint32_t now = 0;
	uint16_t last1 = 0, last2 = 0;
	bool started = false;
	const uint32_t t = ticks();

	while (ticks() - t < 60)
	{
		uint16_t sr = DisableIRQ();
		uint16_t c1 = Timer1(), c2;
		bool read = Timer2(&c2);
		RestoreIRQ(sr);
		if (!read)
		{
			continue;
		}
		if (started)
		{
			uint16_t d1 = last1 - c1;
			int16_t off = (int16_t)((uint16_t)(last2 - c2) - d1);
			now += d1;
			if (off > 3 || off < -3)
			{
				if (loads < MAX_LOADS)
				{
					at[loads] = now;
					to[loads] = c2;
				}
				loads++;
				big += off > VIA_HZ / 500 || off < -VIA_HZ / 500;
			}
		}
		last1 = c1;
		last2 = c2;
		started = true;
	}

	if (loads == 0)
	{
		out("Timer 2, over 1 s: not loaded\n");
		return;
	}
	int kept = loads < MAX_LOADS ? loads : MAX_LOADS;
	for (int i = 0; i < kept - 1; i++)
	{
		at[i] = at[i + 1] - at[i];
	}
	Sort32(at, kept - 1);
	Sort32(to, kept);
	out("Timer 2, over 1 s: loaded %d times (%d big), every %s us, to about %s us (medians)\n", loads, big,
			kept > 1 ? Fmt10(Us10(at[(kept - 1) / 2])) : "-", Fmt10(Us10(to[kept / 2])));
}

#define MAX_SAMPLES 64

/* A line of microseconds: fastest, median, slowest */
static void PrintSamples(const char *name, uint32_t *v, int n, uint32_t perSample, bool bad)
{
	Sort32(v, n);
	out("%-26s %9s %9s %9s  x%d%s\n", name, Fmt10(Us10(v[0]) / perSample), Fmt10(Us10(v[n / 2]) / perSample),
			Fmt10(Us10(v[n - 1]) / perSample), n, bad ? " (timer disturbed)" : "");
}

/* Times calls of f in groups of count */
static void MeasureCall(const char *name, void (*f)(void), int count, int samples)
{
	uint32_t v[MAX_SAMPLES];
	bool bad = false;

	for (int tries = 0; tries < 3; tries++)
	{
		uint16_t phase = Phase();
		for (int i = 0; i < samples; i++)
		{
			struct stamp a = Now();
			for (int j = 0; j < count; j++)
			{
				f();
			}
			struct stamp b = Now();
			v[i] = Elapsed(&a, &b);
		}
		bad = !SamePhase(phase, Phase());
		if (!bad)
		{
			break;
		}
		disturbed++;
	}
	PrintSamples(name, v, samples, count, bad);
}

/*
 * 3. The system, interrupts enabled
 */
static void callSpin(void) { st_spin(20000); }
static void callFnv(void) { (void)st_fnv(ioBuf, 4096); }
static void callMove32K(void) { BlockMove(ioBuf, ioBuf + IO_BYTES, IO_BYTES); }
static void callMove64(void) { BlockMove(ioBuf, ioBuf + IO_BYTES, 64); }
static void callTickCount(void) { (void)TickCount(); }
static void callButton(void) { (void)Button(); }
static void callSystemTask(void) { SystemTask(); }
static void callNewPtr(void) { DisposePtr(NewPtr(1024)); }

static EventRecord event;
/* No event is taken: the mask is empty, so this is a null event each time */
static void callEventAvail(void) { (void)EventAvail(0, &event); }
static void callGetNextEvent(void) { (void)GetNextEvent(0, &event); }
static void callWaitNextEvent(void) { (void)WaitNextEvent(0, &event, 0, NULL); }

static bool HasTrap(uint16_t trap, uint8_t type)
{
	return NGetTrapAddress(trap, type) != NGetTrapAddress(_Unimplemented, kToolboxTrapType);
}

static HParamBlockRec hpb;
static CInfoPBRec cpb;

static void callGetVInfo(void)
{
	memset(&hpb, 0, sizeof(hpb));
	(void)PBHGetVInfoSync(&hpb);
}

static void callGetCatInfo(void)
{
	static unsigned char name[] = "\pSETiming";
	memset(&cpb, 0, sizeof(cpb));
	cpb.hFileInfo.ioNamePtr = name;
	(void)PBGetCatInfoSync(&cpb);
}

static void MeasureSystem(void)
{
	/* The loop alone, with interrupts masked, for the cost of the interrupts */
	uint32_t masked = 0xFFFFFFFF;

	for (int i = 0; i < 3; i++)
	{
		WindowBegin();
		timerLoad(0xFFFF);
		st_spin(20000);
		uint8_t hi1 = via[VIA_T2CH], lo = via[VIA_T2CL];
		uint32_t t = 0xFFFF - Count(hi1, lo, via[VIA_T2CH]);
		windowUsed = t;
		WindowEnd();
		if (t < masked)
		{
			masked = t;
		}
	}

	out("\n3. System, interrupts enabled: microseconds per call, fastest, median, slowest\n");
	out("%-26s %9s\n", "loop, interrupts masked", Fmt10(Us10(masked)));
	CalibrateStamp();
	MeasureCall("loop, interrupts enabled", callSpin, 1, 31);
	static const uint8_t check[] = { 'f', 'o', 'o', 'b', 'a', 'r' };
	if (st_fnv(check, 6) != 0xBF9CF968UL)
	{
		out("FNV is wrong: $%08lX\n", (unsigned long)st_fnv(check, 6));
	}
	MeasureCall("FNV-1a of 4 KB", callFnv, 1, 15);
	MeasureCall("BlockMove 32 KB", callMove32K, 1, 15);
	MeasureCall("BlockMove 64 bytes", callMove64, 50, 15);
	MeasureCall("TickCount", callTickCount, 100, 15);
	MeasureCall("Button", callButton, 100, 15);
	MeasureCall("NewPtr+DisposePtr 1 KB", callNewPtr, 20, 15);
	MeasureCall("SystemTask", callSystemTask, 10, 31);
	MeasureCall("EventAvail", callEventAvail, 10, 31);
	MeasureCall("GetNextEvent", callGetNextEvent, 10, 31);
	if (HasTrap(_WaitNextEvent, kToolboxTrapType))
	{
		MeasureCall("WaitNextEvent sleep 0", callWaitNextEvent, 1, 63);
	}
	MeasureCall("PBHGetVInfo", callGetVInfo, 5, 15);
	MeasureCall("PBGetCatInfo", callGetCatInfo, 5, 15);
}

/*
 * 4. SCSI, through the SCSI Manager (Inside Macintosh IV-285)
 */
pascal int16_t SGet(void) M68K_INLINE(0x3F3C, 1, 0xA815);
pascal int16_t SSelect(int16_t id) M68K_INLINE(0x3F3C, 2, 0xA815);
pascal int16_t SCmd(void *cdb, int16_t n) M68K_INLINE(0x3F3C, 3, 0xA815);
pascal int16_t SComplete(int16_t *st, int16_t *msg, int32_t wait) M68K_INLINE(0x3F3C, 4, 0xA815);
pascal int16_t SRead(void *tib) M68K_INLINE(0x3F3C, 5, 0xA815);
pascal int16_t SRBlind(void *tib) M68K_INLINE(0x3F3C, 8, 0xA815);

enum { scInc = 1, scNoInc = 2, scLoop = 5, scStop = 7 };
typedef struct __attribute__((packed)) { int16_t op; int32_t p1, p2; } TIB;

enum { PH_GET, PH_SELECT, PH_CMD, PH_WAIT, PH_DATA, PH_END, PH_TOTAL, PHASES };

struct command
{
	int id;
	uint8_t cdb[10];
	int cdbLen;
	long bytes;		/* Data in */
	long chunk;		/* Moved by each step of the TIB */
	bool blind;
};

/*
 * Runs a command and times each phase:
 *   get    SCSIGet, arbitration for the bus
 *   select SCSISelect, until the disk answers
 *   cmd    SCSICmd, sending the command
 *   wait   until the disk asks for the next phase: its own thinking time
 *   data   the transfer
 *   end    SCSIComplete, status and message
 * Returns 0, an error of the SCSI Manager, or the SCSI status.
 */
static int RunCommand(const struct command *c, uint32_t *phases)
{
	struct stamp s[7];
	int16_t status = -1, message = -1;
	TIB tib[3] = {
		{ scInc, (int32_t)ioBuf, c->chunk },
		{ scLoop, -10, c->chunk ? c->bytes / c->chunk : 0 },
		{ scStop, 0, 0 },
	};
	uint32_t t = ticks();
	int16_t err;

	s[0] = Now();
	/* Something else may be using the bus, such as a network adapter */
	while ((err = SGet()) != 0)
	{
		if (ticks() - t > 60)
		{
			return err;
		}
		s[0] = Now();
	}
	s[1] = Now();
	if ((err = SSelect(c->id)) != 0)
	{
		return err;
	}
	s[2] = Now();
	err = SCmd((void *)c->cdb, c->cdbLen);
	s[3] = Now();
	if (err == 0)
	{
		/* Reading the status register of the 5380 has no side effect */
		volatile uint8_t *csr = (volatile uint8_t *)NCR_CSR;
		t = ticks();
		for (;;)
		{
			uint8_t v = *csr;
			/* Any phase but Command, which is C/D alone */
			if ((v & CSR_REQ) && (v & (CSR_CD | CSR_IO)) != CSR_CD)
			{
				break;
			}
			if (!(v & CSR_BSY) || ticks() - t > 300)
			{
				break;
			}
		}
	}
	s[4] = Now();
	if (err == 0 && c->bytes)
	{
		err = c->blind ? SRBlind(tib) : SRead(tib);
	}
	s[5] = Now();
	int16_t err2 = SComplete(&status, &message, 300);
	s[6] = Now();
	if (phases)
	{
		for (int i = 0; i < 6; i++)
		{
			phases[i] = Elapsed(&s[i], &s[i + 1]);
		}
		phases[PH_TOTAL] = Elapsed(&s[0], &s[6]);
	}
	return err ? err : err2 ? err2 : status;
}

static void PrintCommandHeader(void)
{
	out("%-18s %5s %6s %5s %7s %8s %5s %8s %8s %8s  KB/s\n", "", "get", "select", "cmd", "wait", "data",
			"end", "total", "fastest", "slowest");
}

/* How the block number moves from one command to the next */
enum { LBA_NONE, LBA_SAME, LBA_NEXT, LBA_RANDOM };

static void MeasureCommand(const char *name, struct command *c, int samples, int move, uint32_t lba,
		uint32_t range)
{
	static uint32_t v[PHASES][MAX_SAMPLES];
	uint32_t seed = 12345;
	bool bad = false;
	const uint32_t first = lba;

	for (int tries = 0; tries < 3; tries++)
	{
		uint16_t phase = Phase();
		lba = first;
		for (int i = 0; i < samples; i++)
		{
			uint32_t p[PHASES];
			if (move != LBA_NONE)
			{
				if (move == LBA_RANDOM)
				{
					seed = seed * 1103515245UL + 12345;
					lba = (seed >> 8) % range;
				}
				/* READ(10) */
				memset(c->cdb, 0, sizeof(c->cdb));
				c->cdb[0] = 0x28;
				c->cdb[2] = lba >> 24;
				c->cdb[3] = lba >> 16;
				c->cdb[4] = lba >> 8;
				c->cdb[5] = lba;
				c->cdb[8] = c->bytes / 512;
				c->cdbLen = 10;
				if (move == LBA_NEXT)
				{
					lba += c->bytes / 512;
				}
			}
			int err = RunCommand(c, p);
			if (err)
			{
				out("%-18s error %d on sample %d\n", name, err, i);
				return;
			}
			for (int j = 0; j < PHASES; j++)
			{
				v[j][i] = p[j];
			}
		}
		bad = !SamePhase(phase, Phase());
		if (!bad)
		{
			break;
		}
		disturbed++;
	}

	uint32_t med[PHASES];
	for (int j = 0; j < PHASES; j++)
	{
		Sort32(v[j], samples);
		med[j] = Us10(v[j][samples / 2]) / 10;
	}
	char rate[16] = "-";
	if (c->bytes && med[PH_DATA])
	{
		sprintf(rate, "%lu", (unsigned long)((unsigned long long)c->bytes * 1000000ULL / 1024 / med[PH_DATA]));
	}
	out("%-18s %5lu %6lu %5lu %7lu %8lu %5lu %8lu %8lu %8lu %5s%s\n", name, med[PH_GET], med[PH_SELECT],
			med[PH_CMD], med[PH_WAIT], med[PH_DATA], med[PH_END], med[PH_TOTAL],
			Us10(v[PH_TOTAL][0]) / 10, Us10(v[PH_TOTAL][samples - 1]) / 10, rate, bad ? " (timer disturbed)" : "");
}

/* The SCSI ID of the disk with the default volume, or -1 */
static int VolumeScsiId(void)
{
	callGetVInfo();
	int ref = hpb.volumeParam.ioVDRefNum;
	/* The drivers of SCSI IDs 0 to 6 have reference numbers -33 to -39 */
	return ref <= -33 && ref >= -39 ? -33 - ref : -1;
}

static void MeasureScsi(void)
{
	struct command c = {0};
	int volume = VolumeScsiId();

	out("\n4. SCSI. This application's volume: driver %d, SCSI ID %d\n", hpb.volumeParam.ioVDRefNum, volume);
	if (st_peek((volatile uint8_t *)NCR_CSR) < 0)
	{
		out("No 5380 at $580000\n");
		return;
	}
	if (!HasTrap(0xA815, kToolboxTrapType))
	{
		out("No SCSI Manager\n");
		return;
	}

	for (c.id = 0; c.id < 7; c.id++)
	{
		/* INQUIRY */
		memset(ioBuf, 0, 64);
		memset(c.cdb, 0, sizeof(c.cdb));
		c.cdb[0] = 0x12;
		c.cdb[4] = 36;
		c.cdbLen = 6;
		c.bytes = 36;
		c.chunk = 36;
		c.blind = false;
		struct stamp a = Now();
		int err = RunCommand(&c, NULL);
		struct stamp b = Now();
		if (err)
		{
			out("ID %d: no answer (%d) after %lu us\n", c.id, err, (unsigned long)(Us10(Elapsed(&a, &b)) / 10));
			continue;
		}
		char text[29];
		for (int i = 0; i < 28; i++)
		{
			uint8_t ch = ioBuf[8 + i];
			text[i] = ch >= 32 && ch < 127 ? ch : '.';
		}
		text[28] = 0;
		out("ID %d: type $%02X, \"%s\"\n", c.id, ioBuf[0], text);
	}

	if (volume < 0)
	{
		out("Not started from a SCSI disk: no disk tests\n");
		return;
	}
	c.id = volume;

	/* READ CAPACITY */
	memset(c.cdb, 0, sizeof(c.cdb));
	c.cdb[0] = 0x25;
	c.cdbLen = 10;
	c.bytes = c.chunk = 8;
	int err = RunCommand(&c, NULL);
	uint32_t blocks = ((uint32_t)ioBuf[0] << 24 | (uint32_t)ioBuf[1] << 16 | (uint32_t)ioBuf[2] << 8 | ioBuf[3]) + 1;
	uint32_t blockSize = (uint32_t)ioBuf[4] << 24 | (uint32_t)ioBuf[5] << 16 | (uint32_t)ioBuf[6] << 8 | ioBuf[7];
	if (err || blockSize != 512 || blocks < 8192)
	{
		out("READ CAPACITY: error %d, %lu blocks of %lu bytes: no disk tests\n", err, (unsigned long)blocks,
				(unsigned long)blockSize);
		return;
	}
	out("Disk of %lu blocks\n\n", (unsigned long)blocks);

	out("Raw commands to ID %d, reads only: median microseconds of each phase. KB/s: in the\n"
		"data phase. blind: hardware handshake. polled: the 68000 checks each byte.\n", c.id);
	PrintCommandHeader();

	memset(c.cdb, 0, sizeof(c.cdb));
	c.cdbLen = 6;
	c.bytes = 0;
	MeasureCommand("TEST UNIT READY", &c, 31, LBA_NONE, 0, 0);
	c.cdb[0] = 0x12;
	c.cdb[4] = 36;
	c.bytes = c.chunk = 36;
	MeasureCommand("INQUIRY 36 polled", &c, 31, LBA_NONE, 0, 0);

	const uint32_t middle = (blocks / 2) & ~63UL;
	c.chunk = 512;
	c.bytes = 512;
	c.blind = true;
	MeasureCommand("512 blind same", &c, 31, LBA_SAME, middle, 0);
	MeasureCommand("512 blind next", &c, 31, LBA_NEXT, middle + 64, 0);
	MeasureCommand("512 blind random", &c, 31, LBA_RANDOM, 0, blocks - 64);
	c.blind = false;
	MeasureCommand("512 polled next", &c, 31, LBA_NEXT, middle + 128, 0);
	c.blind = true;
	c.bytes = 4096;
	MeasureCommand("4K blind next", &c, 15, LBA_NEXT, middle + 192, 0);
	MeasureCommand("4K blind random", &c, 31, LBA_RANDOM, 0, blocks - 64);
	c.bytes = 32768;
	MeasureCommand("32K blind next", &c, 15, LBA_NEXT, middle + 512, 0);
	MeasureCommand("32K blind random", &c, 15, LBA_RANDOM, 0, blocks - 64);
	c.blind = false;
	MeasureCommand("32K polled next", &c, 9, LBA_NEXT, middle + 2048, 0);
}

/*
 * 5. The File Manager
 */
static const unsigned char scratch[] = "\pSETiming Scratch";
#define FILE_BYTES	(256 * 1024L)
#define NO_CACHE	0x20	/* Bit of ioPosMode: don't keep it in the cache */

static short fileRef;
static OSErr fileErr;

static OSErr FileIO(bool write, long pos, long bytes, int mode)
{
	ParamBlockRec pb;

	memset(&pb, 0, sizeof(pb));
	pb.ioParam.ioRefNum = fileRef;
	pb.ioParam.ioBuffer = (Ptr)ioBuf;
	pb.ioParam.ioReqCount = bytes;
	pb.ioParam.ioPosMode = fsFromStart | mode;
	pb.ioParam.ioPosOffset = pos;
	return write ? PBWriteSync(&pb) : PBReadSync(&pb);
}

static void MeasureFileIO(const char *name, bool write, long bytes, int samples, int mode, bool flush)
{
	uint32_t v[MAX_SAMPLES];
	uint32_t total = 0;
	uint16_t phase = Phase();

	for (int i = 0; i < samples; i++)
	{
		struct stamp a = Now();
		OSErr err = FileIO(write, (i * bytes) % FILE_BYTES, bytes, mode);
		if (flush && err == noErr)
		{
			err = FlushVol(NULL, 0);
		}
		struct stamp b = Now();
		if (err != noErr)
		{
			fileErr = err;
			out("%-26s error %d\n", name, err);
			return;
		}
		v[i] = Elapsed(&a, &b);
		total += v[i];
	}
	bool bad = !SamePhase(phase, Phase());
	disturbed += bad;
	Sort32(v, samples);
	out("%-26s %9s %9s %9s  x%-3d %5lu%s\n", name, Fmt10(Us10(v[0])), Fmt10(Us10(v[samples / 2])),
			Fmt10(Us10(v[samples - 1])), samples,
			(unsigned long)((unsigned long long)bytes * samples * VIA_HZ / 1024 / (total ? total : 1)),
			bad ? " (timer disturbed)" : "");
}

static void MeasureFiles(void)
{
	out("\n5. File Manager, on this application's volume, in the file \"SETiming Scratch\":\n"
		"microseconds per call, fastest, median, slowest, and KB/s over all of them\n");
	callGetVInfo();
	uint32_t freeBytes = (uint32_t)hpb.volumeParam.ioVFrBlk * hpb.volumeParam.ioVAlBlkSiz;
	out("Volume: %u blocks of %ld bytes, %u free\n", hpb.volumeParam.ioVNmAlBlks, hpb.volumeParam.ioVAlBlkSiz,
			hpb.volumeParam.ioVFrBlk);
	if (freeBytes < 4 * FILE_BYTES)
	{
		out("Less than 1 MB free: skipped\n");
		return;
	}

	(void)FSDelete(scratch, 0);
	fileErr = Create(scratch, 0, '????', 'TEST');
	if (fileErr == noErr)
	{
		fileErr = FSOpen(scratch, 0, &fileRef);
	}
	if (fileErr != noErr)
	{
		out("Can't create the file: error %d\n", fileErr);
		return;
	}
	for (long i = 0; i < IO_BYTES; i++)
	{
		ioBuf[i] = i * 7 + (i >> 8);
	}
	/* The first pass extends the file, the second writes over it */
	MeasureFileIO("write 32K, new", true, 32768, FILE_BYTES / 32768, 0, false);
	MeasureFileIO("write 32K, over", true, 32768, FILE_BYTES / 32768, 0, false);
	MeasureFileIO("write 512, over", true, 512, 64, 0, false);
	MeasureFileIO("write 512 + FlushVol", true, 512, 31, 0, true);
	MeasureFileIO("read 32K", false, 32768, FILE_BYTES / 32768, 0, false);
	MeasureFileIO("read 4K", false, 4096, 64, NO_CACHE, false);
	MeasureFileIO("read 512", false, 512, 64, NO_CACHE, false);
	MeasureFileIO("read 512 again", false, 512, 64, 0, false);
	(void)FSClose(fileRef);
	(void)FSDelete(scratch, 0);
	(void)FlushVol(NULL, 0);

	/* What an installer does for each small file */
	static const char *const steps[] = { "Create", "FSOpen", "FSWrite 2K", "FSClose", "FlushVol", "FSDelete" };
	enum { STEPS = 6, FILES = 15 };
	uint32_t v[STEPS][FILES], sum[FILES];
	uint16_t phase = Phase();
	for (int i = 0; i < FILES; i++)
	{
		struct stamp s[STEPS + 1];
		long count = 2048;
		OSErr err;

		s[0] = Now();
		err = Create(scratch, 0, '????', 'TEST');
		s[1] = Now();
		err = err ? err : FSOpen(scratch, 0, &fileRef);
		s[2] = Now();
		if (err)
		{
			(void)FSDelete(scratch, 0);
			out("Small file: error %d\n", err);
			return;
		}
		err = FSWrite(fileRef, &count, ioBuf);
		s[3] = Now();
		(void)FSClose(fileRef);
		s[4] = Now();
		(void)FlushVol(NULL, 0);
		s[5] = Now();
		(void)FSDelete(scratch, 0);
		s[6] = Now();
		if (err)
		{
			out("Small file: write error %d\n", err);
			return;
		}
		for (int j = 0; j < STEPS; j++)
		{
			v[j][i] = Elapsed(&s[j], &s[j + 1]);
		}
		sum[i] = Elapsed(&s[0], &s[STEPS]);
	}
	bool bad = !SamePhase(phase, Phase());
	disturbed += bad;
	(void)FlushVol(NULL, 0);
	out("A new 2 KB file, step by step:\n");
	for (int j = 0; j < STEPS; j++)
	{
		PrintSamples(steps[j], v[j], FILES, 1, bad);
	}
	PrintSamples("all of it", sum, FILES, 1, bad);
}

/*
 * Setup
 */
static long GestaltOr(OSType selector, long otherwise)
{
	long v;
	return HasTrap(0xA1AD, kOSTrapType) && Gestalt(selector, &v) == noErr ? v : otherwise;
}

static bool SupervisorMode(void)
{
	/* move sr,d0 is allowed in user mode on a 68000 */
	uint16_t sr;
	__asm__ volatile("move.w %%sr,%0" : "=d"(sr));
	return sr & 0x2000;
}

/*
 * The Surgeon's check times the intervals between disk marks with VIA timer
 * 1: at each mark it reads the high byte, then the low byte, and restarts the
 * timer by writing the high byte. The time from the read to the restart is
 * not counted. This measures it, for timer 1 and for timer 2, with the other
 * timer as the reference: a loop of that same code, run for a short and a
 * long count. The loop time, by the reference, less the time the timer reads
 * in a loop, is the time lost at a restart. It includes the CPU's time and
 * how the VIA counts around a restart. Both are differences of the two runs,
 * which start at the same point of the frame: the loops the long run adds
 * come later, where the video takes more of the RAM.
 */
enum { RS_SHORT = 8, RS_LONG = 40, RS_REPEATS = 7, RS_READS = 16 };

struct restart_run
{
	uint32_t ref;		/* ticks of the whole run */
	uint32_t timer;		/* the sum of the timer's readings */
	int wraps;			/* readings off by 256: the low byte wrapped between the two reads */
};

/* Where $800 is the counter low of timer 1 or 2 */
static volatile uint8_t *TimerBase(int timer)
{
	return timer == 1 ? via : via + (VIA_T2CL - VIA_T1CL);
}

static struct restart_run RestartRun(int timer, int loops, uint16_t spin)
{
	uint16_t v[RS_LONG];
	struct restart_args a = {TimerBase(timer), ioBuf, loops - 1, spin, 0, 0, 0, 0, TimerBase(3 - timer)};
	struct restart_run r = {0, 0, 0};

	WindowBegin();
	st_restart(&a);
	r.ref = 0xFFFF - Count(a.hi1, a.lo, a.hi2);
	windowUsed += r.ref;
	WindowEnd();

	uint32_t sorted[RS_LONG];
	for (int i = 0; i < loops; i++)
	{
		v[i] = 0xFFFF - (((uint16_t)ioBuf[2 * i] << 8) | ioBuf[2 * i + 1]);
		sorted[i] = v[i];
	}
	Sort32(sorted, loops);
	uint32_t median = sorted[loops / 2];
	for (int i = 0; i < loops; i++)
	{
		uint32_t x = v[i];
		if (x + 128 < median)
		{
			x += 256;
			r.wraps++;
		}
		else if (x > median + 128)
		{
			x -= 256;
			r.wraps++;
		}
		r.timer += x;
	}
	return r;
}

/* Hundredths, signed */
static const char *Fmt100s(int32_t v)
{
	static char bufs[8][16];
	static int next;
	char *b = bufs[next++ & 7];
	const char *sign = v < 0 ? "-" : "";
	uint32_t u = v < 0 ? -v : v;
	sprintf(b, "%s%lu.%02lu", sign, (unsigned long)(u / 100), (unsigned long)(u % 100));
	return b;
}

static void MeasureRestartLoss(int timer)
{
	static const uint16_t spins[] = {20, 80, 200};

	for (unsigned si = 0; si < sizeof(spins) / sizeof(spins[0]); si++)
	{
		uint32_t loop[RS_REPEATS], read[RS_REPEATS], lost[RS_REPEATS];
		int wraps = 0;
		for (int r = 0; r < RS_REPEATS; r++)
		{
			struct restart_run s = RestartRun(timer, RS_SHORT, spins[si]);
			struct restart_run l = RestartRun(timer, RS_LONG, spins[si]);
			loop[r] = (l.ref - s.ref) * 100 / (RS_LONG - RS_SHORT);
			read[r] = (l.timer - s.timer) * 100 / (RS_LONG - RS_SHORT);
			/* Offset, to sort signed values */
			lost[r] = 1000000 + loop[r] - read[r];
			wraps += s.wraps + l.wraps;
		}
		Sort32(loop, RS_REPEATS);
		Sort32(read, RS_REPEATS);
		Sort32(lost, RS_REPEATS);
		int32_t lost100 = (int32_t)lost[RS_REPEATS / 2] - 1000000;
		char name[24];
		sprintf(name, "T%d spin %u", timer, spins[si]);
		out("%-20s%8s %8s %8s %8s %6d\n", name, Fmt100s(loop[RS_REPEATS / 2]), Fmt100s(read[RS_REPEATS / 2]),
				Fmt100s(lost100), Fmt100s(lost100 * 10), wraps);
	}
}

/* The low byte right after a restart */
static void MeasureReadback(int timer)
{
	static const char *const after[] = {"no nop", "1 nop", "2 nops"};
	struct restart_args a = {TimerBase(timer), ioBuf, RS_READS - 1, 0};

	uint16_t sr = DisableIRQ();
	st_readback(&a);
	RestoreIRQ(sr);
	for (int n = 0; n < 3; n++)
	{
		int count[256] = {0};
		for (int i = 0; i < RS_READS; i++)
		{
			count[ioBuf[3 * i + n]]++;
		}
		char name[24];
		sprintf(name, "T%d %s", timer, after[n]);
		out("%-20s", name);
		for (int x = 255; x >= 0; x--)
		{
			if (count[x])
			{
				out(" $%02X x%d", x, count[x]);
			}
		}
		out("\n");
	}
}

static void MeasureTimerRestarts(void)
{
	out("\n6. VIA timers restarted as The Surgeon's check does it, latch $FFFF:\n"
		"VIA ticks per loop by the other timer, read by the timer, and lost at each\n"
		"restart (also in CPU clocks); medians of %d, wraps over all\n", RS_REPEATS);
	if (!Timer1Free())
	{
		out("Timer 1 in use: skipped\n");
		return;
	}
	uint8_t latchLo = via[VIA_T1LL], latchHi = via[VIA_T1LH];

	out("                      loop    timer     lost lost clk  wraps\n");
	MeasureRestartLoss(1);
	MeasureRestartLoss(2);

	out("Low byte read right after a restart, x%d each\n", RS_READS);
	MeasureReadback(1);
	uint16_t sr = DisableIRQ();
	BorrowTimer();
	MeasureReadback(2);
	windowUsed = RS_READS * 16;
	ReturnTimer();
	RestoreIRQ(sr);

	via[VIA_T1LL] = latchLo;
	via[VIA_T1LH] = latchHi;
}

/*
 * How a timer runs out, cycle by cycle: loaded with a small count N, then
 * two reads back to back. The reads fall on the same VIA cycles after the
 * load each time, so each N moves the run-out by one cycle against them.
 * First both reads are the counter low, then the first is the IFR, with
 * the timer's interrupt enabled (the CPU's masked): bit 7 is the IRQ output.
 */
enum { RO_MAX_N = 6, RO_READS = 16 };

static void PrintPairs(const char *name, const uint8_t *buf, int n)
{
	uint16_t pairs[RO_READS];
	int counts[RO_READS], kinds = 0;

	for (int i = 0; i < n; i++)
	{
		uint16_t p = ((uint16_t)buf[2 * i] << 8) | buf[2 * i + 1];
		int k = 0;
		while (k < kinds && pairs[k] != p)
		{
			k++;
		}
		if (k == kinds)
		{
			pairs[kinds] = p;
			counts[kinds++] = 0;
		}
		counts[k]++;
	}
	out("%-20s", name);
	for (int k = 0; k < kinds; k++)
	{
		out(" $%02X $%02X x%d", pairs[k] >> 8, pairs[k] & 0xFF, counts[k]);
	}
	out("\n");
}

static void MeasureRunOut(int timer)
{
	const uint8_t irq = timer == 1 ? VIA_IRQ_T1 : VIA_IRQ_T2;
	struct restart_args a = {TimerBase(timer), ioBuf, RO_READS - 1, 0, 0, 0, 0, 0, via};

	for (int n = 0; n <= RO_MAX_N; n++)
	{
		for (int ifr = 0; ifr < 2; ifr++)
		{
			a.spin = n;
			a.hi1 = ifr;
			uint16_t sr = DisableIRQ();
			if (timer == 2)
			{
				BorrowTimer();
			}
			via[VIA_IER] = 0x80 | irq;
			st_runout(&a);
			via[VIA_IER] = irq;
			via[VIA_IFR] = irq;
			if (timer == 2)
			{
				windowUsed = RO_READS * 8;
				ReturnTimer();
			}
			RestoreIRQ(sr);

			char name[24];
			sprintf(name, "T%d N=%d %s", timer, n, ifr ? "IFR, low" : "low, low");
			PrintPairs(name, ioBuf, RO_READS);
		}
	}
}

static void MeasureRunOuts(void)
{
	out("\n7. VIA timers loaded with a small count N, then two reads back to back:\n"
		"the counter low twice, or the IFR then the counter low; the timer's\n"
		"interrupt enabled, so IFR bit 7 is the IRQ output. Pairs read, x times\n");
	if (!Timer1Free())
	{
		out("Timer 1 in use: skipped\n");
		return;
	}
	uint8_t acr = via[VIA_ACR], latchLo = via[VIA_T1LL], latchHi = via[VIA_T1LH];
	via[VIA_ACR] = acr & ~0xE0;
	MeasureRunOut(1);
	MeasureRunOut(2);
	via[VIA_ACR] = acr;
	via[VIA_T1LL] = latchLo;
	via[VIA_T1LH] = latchHi;
}

/*
 * The rules of the interrupt flags, each against the data sheet (R6522,
 * timers and IFR): interrupts masked, the timers' interrupts enabled so
 * that IFR bit 7 shows the IRQ output, timer 1 in one-shot mode unless said.
 */
/* sheet: the data sheet's value, or -1 where it says nothing */
static void FlagRow(const char *name, uint8_t got, int sheet)
{
	if (sheet < 0)
	{
		out("%-44s $%02X    -\n", name, got);
		return;
	}
	out("%-44s $%02X  $%02X%s\n", name, got, sheet, got == sheet ? "" : "  <--");
}

static uint8_t Ifr(void)
{
	return via[VIA_IFR] & (0x80 | VIA_IRQ_T1 | VIA_IRQ_T2);
}

static void MeasureFlags(void)
{
	out("\n8. VIA timer flags, IFR read (timer bits and bit 7), against the data sheet\n"
		"                                             read  sheet\n");
	if (!Timer1Free())
	{
		out("Timer 1 in use: skipped\n");
		return;
	}
	uint8_t acr = via[VIA_ACR], latchLo = via[VIA_T1LL], latchHi = via[VIA_T1LH];
	uint16_t sr = DisableIRQ();
	BorrowTimer();
	via[VIA_IFR] = VIA_IRQ_T1 | VIA_IRQ_T2;
	via[VIA_IER] = 0x80 | VIA_IRQ_T1;
	via[VIA_ACR] = acr & ~0xE0;

	/* Timer 1, one-shot */
	via[VIA_T1CL] = 8;
	via[VIA_T1CH] = 0;
	uint8_t r1 = Ifr();
	st_spin(50);
	uint8_t r2 = Ifr();
	(void)via[VIA_T1CH];
	uint8_t r3 = Ifr();
	(void)via[VIA_T1CL];
	uint8_t r4 = Ifr();
	st_spin(100);
	uint8_t r5 = Ifr();
	via[VIA_T1CH] = 0;
	st_spin(50);
	via[VIA_T1LH] = 0;
	uint8_t r6 = Ifr();
	via[VIA_T1CH] = 0;
	st_spin(50);
	via[VIA_IFR] = VIA_IRQ_T1;
	uint8_t r7 = Ifr();
	via[VIA_IER] = VIA_IRQ_T1;
	via[VIA_T1CH] = 0;
	st_spin(50);
	uint8_t r8 = Ifr();
	via[VIA_IER] = 0x80 | VIA_IRQ_T1;
	uint8_t r9 = Ifr();
	via[VIA_IFR] = VIA_IRQ_T1;

	/* Timer 1, free-running */
	via[VIA_ACR] = (acr & ~0xE0) | 0x40;
	via[VIA_T1CH] = 0;
	st_spin(50);
	(void)via[VIA_T1CL];
	uint8_t f1 = Ifr();
	st_spin(50);
	uint8_t f2 = Ifr();
	via[VIA_ACR] = acr & ~0xE0;
	via[VIA_IFR] = VIA_IRQ_T1;

	/* A write to T1C-L sets the latch only */
	via[VIA_T1CL] = 0xFF;
	via[VIA_T1CH] = 0xFF;
	via[VIA_T1CL] = 0x00;
	uint8_t c1 = via[VIA_T1CH];
	via[VIA_IER] = VIA_IRQ_T1;

	/* Timer 2 */
	via[VIA_IER] = 0x80 | VIA_IRQ_T2;
	via[VIA_T2CL] = 8;
	via[VIA_T2CH] = 0;
	uint8_t t1 = Ifr();
	st_spin(50);
	uint8_t t2 = Ifr();
	(void)via[VIA_T2CH];
	uint8_t t3 = Ifr();
	(void)via[VIA_T2CL];
	uint8_t t4 = Ifr();
	st_spin(100);
	uint8_t t5 = Ifr();
	via[VIA_T2CH] = 0;
	st_spin(50);
	via[VIA_T2CH] = 0;
	uint8_t t6 = Ifr();
	via[VIA_IER] = VIA_IRQ_T2;
	via[VIA_IFR] = VIA_IRQ_T2;

	windowUsed = 1000;
	via[VIA_ACR] = acr;
	via[VIA_T1LL] = latchLo;
	via[VIA_T1LH] = latchHi;
	ReturnTimer();
	RestoreIRQ(sr);

	FlagRow("T1 loaded with 8, at once", r1, 0x00);
	FlagRow("T1 run out", r2, 0xC0);
	FlagRow("T1 then T1C-H read", r3, 0xC0);
	FlagRow("T1 then T1C-L read", r4, 0x00);
	FlagRow("T1 one-shot, 100 cycles later", r5, 0x00);
	FlagRow("T1 run out, then T1L-H written", r6, -1);
	FlagRow("T1 run out, then IFR written", r7, 0x00);
	FlagRow("T1 run out, its interrupt disabled", r8, 0x40);
	FlagRow("T1 then its interrupt enabled", r9, 0xC0);
	FlagRow("T1 free-running, run out, T1C-L read", f1, 0x00);
	FlagRow("T1 free-running, 50 cycles later", f2, 0xC0);
	FlagRow("T1C-H after $FFFF loaded, then T1C-L written", c1, 0xFF);
	FlagRow("T2 loaded with 8, at once", t1, 0x00);
	FlagRow("T2 run out", t2, 0xA0);
	FlagRow("T2 then T2C-H read", t3, 0xA0);
	FlagRow("T2 then T2C-L read", t4, 0x00);
	FlagRow("T2 100 cycles later", t5, 0x00);
	FlagRow("T2 run out, then T2C-H written", t6, 0x00);
}

/*
 * 9. Where in the line VIA accesses lose an E cycle. Timer 1 runs free with
 * a period of exactly one frame, started at the start of the vertical
 * blanking, so its count gives the VIA cycle of each read in the frame, and
 * from that its line and CPU clock in the line (from the timer's start).
 * Pairs: section 7's two reads of the counter low, with a pseudo-random
 * delay between passes. Restarts: timer 2 restarted, a varied delay, read high
 * then low, between two reads of timer 1. The raw bytes go to the end of
 * the results file.
 */
enum { SW_PAIRS = 3000, SW_RESTARTS = 2000, SW_LATCH = 13022, SW_SPINS = 16 };

/* VIA cycles since timer 1's start, from a count read, or -1 */
static int32_t SweepCycle(uint16_t v)
{
	return v > SW_LATCH ? -1 : SW_LATCH - v;
}

/* 0: vertical blanking, 1: visible line, -1: next to their edges */
static int SweepRegion(int32_t cycle)
{
	int32_t line = cycle * 10 / 352;
	return line >= 1 && line <= 26 ? 0 : line >= 29 && line <= 368 ? 1 : -1;
}

/* The delays of the passes, as st_sweep_pair and st_sweep_restart make them */
static uint16_t lfsr;

static int NextSpin(void)
{
	lfsr = (lfsr >> 1) ^ (lfsr & 1 ? 0xB400 : 0);
	return lfsr & (SW_SPINS - 1);
}

static uint8_t *sweepData;

/* The raw bytes of the sweeps, at the end of the results file only */
static void AppendSweep(void)
{
	if (!sweepData)
	{
		return;
	}
	const uint8_t *pairs = sweepData, *restarts = sweepData + SW_PAIRS * 3L;
	outFileOnly("\nRaw data of section 9, latch %d: %d pairs (low, low, high of timer 1), then\n"
			"%d restarts (timer 1 low, timer 2 high, timer 2 low, timer 1 low, timer 1 high)\n",
			SW_LATCH, SW_PAIRS, SW_RESTARTS);
	for (int i = 0; i < SW_PAIRS; i++)
	{
		const uint8_t *b = pairs + 3 * i;
		outFileOnly("%02X%02X%02X\n", b[0], b[1], b[2]);
	}
	for (int i = 0; i < SW_RESTARTS; i++)
	{
		const uint8_t *b = restarts + 5 * i;
		outFileOnly("%02X%02X%02X%02X%02X\n", b[0], b[1], b[2], b[3], b[4]);
	}
	DisposePtr((Ptr)sweepData);
	sweepData = NULL;
}

static void SummarisePairs(const uint8_t *buf)
{
	static uint16_t fours[176], all[176];
	long spacing[3] = {0}, regionFours[2] = {0}, regionAll[2] = {0};

	memset(fours, 0, sizeof(fours));
	memset(all, 0, sizeof(all));
	for (int i = 0; i < SW_PAIRS; i++)
	{
		const uint8_t lo1 = buf[3 * i], lo2 = buf[3 * i + 1], hi = buf[3 * i + 2];
		int32_t cycle = SweepCycle((uint16_t)hi << 8 | lo1);
		if (lo1 < 16 || cycle < 0)
		{
			continue;
		}
		const uint8_t s = (uint8_t)(lo1 - lo2);
		spacing[s == 3 ? 0 : s == 4 ? 1 : 2]++;
		int region = SweepRegion(cycle);
		if (region < 0)
		{
			continue;
		}
		regionAll[region]++;
		regionFours[region] += s == 4;
		if (region == 1)
		{
			int x = (int)(cycle * 10 % 352) / 2;
			all[x]++;
			fours[x] += s == 4;
		}
	}
	out("Pairs: VIA cycles from the first read to the second: 3 x%ld, 4 x%ld, other x%ld\n", spacing[0],
			spacing[1], spacing[2]);
	out("4 in the vertical blanking %ld of %ld, in visible lines %ld of %ld\n", regionFours[0], regionAll[0],
			regionFours[1], regionAll[1]);
	int covered = 0;
	for (int x = 0; x < 176; x++)
	{
		covered += all[x] != 0;
	}
	out("Clocks into the line (from timer 1's start) covered: %d of 176; with 4:", covered);
	for (int x = 0; x < 176; x++)
	{
		if (fours[x])
		{
			out(" %d (%u/%u)", 2 * x, fours[x], all[x]);
		}
	}
	out("\n");
}

static void SummariseRestarts(const uint8_t *buf)
{
	long n[2][SW_SPINS] = {{0}}, counted[2][SW_SPINS] = {{0}}, lost[2] = {0}, total[2] = {0};

	lfsr = 0xACE1;
	for (int i = 0; i < SW_RESTARTS; i++)
	{
		const uint8_t *b = buf + 5 * i;
		const int spin = NextSpin();
		int32_t cycle = SweepCycle((uint16_t)b[4] << 8 | b[3]);
		if (b[3] < 16 || cycle < 64 || b[1] != 0xFF)
		{
			continue;
		}
		int region = SweepRegion(cycle);
		if (region < 0)
		{
			continue;
		}
		const long timer = 0xFF - b[2];
		const long elapsed = (uint8_t)(b[0] - b[3]);
		n[region][spin]++;
		counted[region][spin] += timer;
		lost[region] += elapsed - timer;
		total[region]++;
	}
	out("Restarts: VIA cycles between the two timer 1 reads less timer 2's count, mean: blanking %s, visible %s\n",
			Fmt100s(total[0] ? lost[0] * 100 / total[0] : 0), Fmt100s(total[1] ? lost[1] * 100 / total[1] : 0));
	for (int r = 0; r < 2; r++)
	{
		out("Timer 2's count by delay 0-15, %s:", r ? "visible " : "blanking");
		for (int spin = 0; spin < SW_SPINS; spin++)
		{
			out(" %s", n[r][spin] ? Fmt100s(counted[r][spin] * 100 / n[r][spin]) : "-");
		}
		out("\n");
	}
}

static void MeasureSweeps(void)
{
	out("\n9. Line sweep: VIA accesses by their place in the frame, timer 1 counting\n"
		"frames from the start of the vertical blanking; raw data at the end of this file\n");
	if (!Timer1Free())
	{
		out("Timer 1 in use: skipped\n");
		return;
	}
	uint8_t *pairs = (uint8_t *)NewPtr(SW_PAIRS * 3L + SW_RESTARTS * 5L);
	if (!pairs)
	{
		out("Out of memory: skipped\n");
		return;
	}
	uint8_t *restarts = pairs + SW_PAIRS * 3L;
	uint8_t acr = via[VIA_ACR], latchLo = via[VIA_T1LL], latchHi = via[VIA_T1LH];
	struct restart_args a = {via, pairs, SW_PAIRS - 1, 0, 0, 0, 0, 0, via};

	uint16_t sr = vblWindowBegin();
	via[VIA_ACR] = (acr & ~0xE0) | 0x40;
	st_sweep_pair(&a);
	via[VIA_ACR] = acr;
	RestoreIRQ(sr);

	a.buf = restarts;
	a.loops = SW_RESTARTS - 1;
	sr = vblWindowBegin();
	BorrowTimer();
	via[VIA_ACR] = (acr & ~0xE0) | 0x40;
	st_sweep_restart(&a);
	via[VIA_ACR] = acr;
	windowUsed = 65000;
	ReturnTimer();
	RestoreIRQ(sr);

	via[VIA_T1LL] = latchLo;
	via[VIA_T1LH] = latchHi;

	SummarisePairs(pairs);
	SummariseRestarts(restarts);
	sweepData = pairs;
}

/*
 * Section 6's loop over a frame or more, from the start of the vertical
 * blanking: each loop's own timer 1 reading, to find where in the frame a
 * difference in the loop time comes from.
 */
enum { TR_RUNS = 3, TR_MAX_LOOPS = 340, TR_PER_LINE = 16 };
static const uint16_t traceSpins[TR_RUNS] = {20, 80, 200};
static const uint16_t traceLoops[TR_RUNS] = {TR_MAX_LOOPS, 300, 120};
static uint8_t *traceData;

/* A loop's reading, in ticks from the restart */
static uint16_t TraceReading(const uint8_t *b)
{
	return 0xFFFF - (((uint16_t)b[0] << 8) | b[1]);
}

static void MeasureRestartTrace(void)
{
	out("\n10. Section 6's loop traced, timer 1 restarted, timer 2 the reference: run time,\n"
		"and timer 1's mean reading by eighth of the run; raw data at the end of this file\n");
	if (!Timer1Free())
	{
		out("Timer 1 in use: skipped\n");
		return;
	}
	long bytes = 0;
	for (int i = 0; i < TR_RUNS; i++)
	{
		bytes += traceLoops[i] * 2L;
	}
	traceData = (uint8_t *)NewPtr(bytes);
	if (!traceData)
	{
		out("Out of memory: skipped\n");
		return;
	}
	uint8_t latchLo = via[VIA_T1LL], latchHi = via[VIA_T1LH];
	uint8_t *p = traceData;
	for (int i = 0; i < TR_RUNS; i++)
	{
		uint16_t loops = traceLoops[i];
		struct restart_args a = {TimerBase(1), p, loops - 1, traceSpins[i], 0, 0, 0, 0, TimerBase(2)};
		WindowBegin();
		st_restart(&a);
		uint16_t ref = 0xFFFF - Count(a.hi1, a.lo, a.hi2);
		windowUsed += ref;
		WindowEnd();

		/* Readings off by 256 when the low byte wrapped between the two reads, as in section 6 */
		static uint32_t sorted[TR_MAX_LOOPS];
		for (int l = 0; l < loops; l++)
		{
			sorted[l] = TraceReading(p + 2 * l);
		}
		Sort32(sorted, loops);
		uint32_t median = sorted[loops / 2];
		char eighths[8][12];
		for (int e = 0; e < 8; e++)
		{
			uint32_t sum = 0;
			int n = 0;
			for (int l = e * loops / 8; l < (e + 1) * loops / 8; l++, n++)
			{
				uint32_t x = TraceReading(p + 2 * l);
				sum += x + 128 < median ? x + 256 : x > median + 128 ? x - 256 : x;
			}
			strcpy(eighths[e], Fmt100s(n ? (int32_t)(sum * 100 / n) : 0));
		}
		out("spin %3u x%3u: %5u ticks, %s per loop; %s %s %s %s %s %s %s %s\n", traceSpins[i], loops, ref,
				Fmt100s((int32_t)((uint32_t)ref * 100 / loops)), eighths[0], eighths[1], eighths[2], eighths[3],
				eighths[4], eighths[5], eighths[6], eighths[7]);
		p += loops * 2L;
	}
	via[VIA_T1LL] = latchLo;
	via[VIA_T1LH] = latchHi;
}

/* The raw readings of section 10, at the end of the results file only */
static void AppendTrace(void)
{
	if (!traceData)
	{
		return;
	}
	outFileOnly("\nRaw data of section 10: timer 1 high and low read in each loop, %d loops a line\n", TR_PER_LINE);
	const uint8_t *p = traceData;
	for (int i = 0; i < TR_RUNS; i++)
	{
		outFileOnly("spin %u x%u\n", traceSpins[i], traceLoops[i]);
		for (int l = 0; l < traceLoops[i]; l++, p += 2)
		{
			outFileOnly("%02X%02X%s", p[0], p[1], (l + 1) % TR_PER_LINE == 0 || l + 1 == traceLoops[i] ? "\n" : " ");
		}
	}
	DisposePtr((Ptr)traceData);
	traceData = NULL;
}

void SETimingSections(void)
{
	printf("\nSETiming v%s sections, about a minute more.\n\n", VERSION);

	const uint32_t start = ticks();
	const long machine = GestaltOr('mach', 0);
	const long cpu = GestaltOr('proc', 1);
	const uint32_t rom = lm32(LM_ROMBASE);
	const uint16_t romVersion = *(volatile uint16_t *)(rom + 8);
	const long system = GestaltOr('sysv', 0);

	/* Plus, SE or SE FDHD, Classic: their hardware is at fixed addresses */
	if (cpu != 1 || !(romVersion == 0x0075 || romVersion == 0x0276 || romVersion == 0x0376) || !SupervisorMode())
	{
		out("\nSETiming v%s sections: skipped, only for the Macintosh Plus, SE and Classic\n", VERSION);
		return;
	}

	via = (volatile uint8_t *)lm32(LM_VIA);
	viaIER = via[VIA_IER];
	codeBuf = (uint16_t *)NewPtr(8192);
	ramBuf = (uint8_t *)NewPtrClear(128);
	ioBuf = (uint8_t *)NewPtrClear(2 * IO_BYTES);
	if (!codeBuf || !ramBuf || !ioBuf)
	{
		out("\nSETiming v%s sections: skipped, out of memory\n", VERSION);
		return;
	}

	out("\nSETiming v%s\n", VERSION);
	out("Machine %ld (4 Plus, 5 SE, 17 Classic), ROM $%04X, System %lx.%lx.%lx\n", machine, romVersion,
			(system >> 8) & 0xFF, (system >> 4) & 0xF, system & 0xF);
	out("MemTop $%08lX, screen $%08lX, buffers $%08lX\n", (unsigned long)lm32(LM_MEMTOP),
			(unsigned long)lm32(LM_SCRNBASE), (unsigned long)ioBuf);
	out("VIA IER $%02X, ACR $%02X, PortBUse $%02X, MultiFinder %s\n", viaIER, via[VIA_ACR],
			*(volatile uint8_t *)LM_PORTBUSE, HasTrap(0xA88F, kToolboxTrapType) ? "yes" : "no");

	if (Timer1Free())
	{
		Timer1Start();
		timer1Started = true;
	}
	if (HasTrap(0xA193, kOSTrapType))
	{
		stopwatch = SW_MICROSECONDS;
		out("Stopwatch for sections 3 to 5: Microseconds\n");
	}
	else if (timer1Started)
	{
		stopwatch = SW_TIMER1;
		out("Stopwatch for sections 3 to 5: VIA timer 1 and Ticks\n");
	}
	else
	{
		stopwatch = SW_TIMER2;
		out("Stopwatch for sections 3 to 5: VIA timer 2 and Ticks (timer 1 in use)\n");
	}

	CalibrateSpin();

	/* Let the system finish launching us */
	uint32_t t = ticks();
	while (ticks() - t < 120)
	{
		callGetNextEvent();
	}
	if (timer1Started)
	{
		MeasureTimer2Loads();
	}

	/* The timer overhead: one loop of an empty block */
	{
		static const uint16_t nop = 0x4E71;
		struct st_args a = {0};
		a.target = ramBuf;
		a.target2 = ramBuf;
		t0 = 0;
		t0 = Timed(&a, &nop, 1, 0, 0, 1, NULL, NULL);
	}

	MeasureInstructions();
	MeasureDevices();
	MeasureSystem();
	MeasureScsi();
	MeasureFiles();
	if (timer1Started)
	{
		Timer1Stop();
		timer1Started = false;
	}
	MeasureTimerRestarts();
	MeasureRunOuts();
	MeasureFlags();
	MeasureSweeps();
	MeasureRestartTrace();

	out("\nTimer overhead %u, stamp %lu ticks, missed VBLs %lu, bus errors %lu, disturbed %lu, %lu s\n", t0,
			(unsigned long)stampCost, (unsigned long)vblMisses, (unsigned long)faults,
			(unsigned long)disturbed, (unsigned long)((ticks() - start) / 60));
	AppendSweep();
	AppendTrace();
	if (timer1Started)
	{
		Timer1Stop();
	}
}
