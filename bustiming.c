/*
 * BusTiming: measures how long CPU accesses to the I/O devices of a
 * Macintosh take, against RAM, ROM, the screen and a register-only
 * instruction.
 *
 * VIA1 timer 2 is the stopwatch. It belongs to the Time Manager, so it is
 * only borrowed with interrupts masked, one short window at a time, and
 * given back with the time used taken off its count.
 *
 * The timed code is generated at run time: the timer start, a block of N
 * copies of the access each followed by k filler instructions, looped L
 * times, and the timer read. See README-method.md.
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
#include <Traps.h>
#include <Quickdraw.h>

/* se_sections.c */
void out(const char *format, ...);
void SETimingSections(void);

#define VERSION "7.9"

/* Low memory globals */
#define LM_MEMTOP		0x108
#define LM_TICKS		0x16A
#define LM_VIA			0x1D4
#define LM_SCCRD		0x1D8
#define LM_SCCWR		0x1DC
#define LM_IWM			0x1E0
#define LM_TIME			0x20C
#define LM_SCRNBASE		0x824
#define LM_ROMBASE		0x2AE
#define LM_SCSIBASE		0xC00
#define LM_ASCBASE		0xCC0
#define LM_VIA2			0xCEC
#define LM_ADDRMAPFLAGS	0xDD0

/* VIA registers, $200 apart */
#define VIA_DDRB	0x0400
#define VIA_T2CL	0x1000
#define VIA_T2CH	0x1200
#define VIA_IFR		0x1A00
#define VIA_IER		0x1C00
#define VIA_IRQ_T2	0x20
#define VIA_IRQ_CA1	0x02

/* VIA clock of all these Macs: C16M / 20, or the 68000's clock / 10 */
#define VIA_HZ		783360

/* Generated instructions */
#define OP_START_LO	0x1487	/* move.b d7,(a2) */
#define OP_START_HI	0x1687	/* move.b d7,(a3) */
#define OP_READ		0x1010	/* move.b (a0),d0 */
#define OP_READ_A1	0x1011	/* move.b (a1),d0 */
#define OP_WRITE	0x1081	/* move.b d1,(a0) */
#define OP_READ_L	0x2010	/* move.l (a0),d0 */
#define OP_WRITE_L	0x2081	/* move.l d1,(a0) */
#define OP_READ_DL	0x2028	/* move.l d16(a0),d0 */
#define OP_LEA_A0	0x41E8	/* lea d16(a0),a0 */
#define OP_MOVE16	0xF610	/* move16 (a0),xxx.l */
#define OP_REG		0x1001	/* move.b d1,d0 */
#define OP_FILL		0x2A01	/* move.l d1,d5 */
#define OP_DBRA_D6	0x51CE	/* dbra d6,<disp> */
#define OP_STOP_1	0x1413	/* move.b (a3),d2 */
#define OP_STOP_2	0x1612	/* move.b (a2),d3 */
#define OP_STOP_3	0x1813	/* move.b (a3),d4 */
#define OP_RTS		0x4E75
/* Bytes around the block: start, dbra, stop, rts */
#define WRAPPER_BYTES	16

/* Buffer read by the data cache line fill test */
#define DC_BYTES	(128 * 1024L)

/* Gestalt machine types used here */
enum
{
	MACH_512KE = 3, MACH_PLUS = 4, MACH_SE = 5, MACH_II = 6, MACH_IIX = 7,
	MACH_IICX = 8, MACH_SE30 = 9, MACH_PORTABLE = 10, MACH_IICI = 11,
	MACH_IIFX = 13, MACH_CLASSIC = 17, MACH_IISI = 18, MACH_LC = 19,
	MACH_Q900 = 20, MACH_PB170 = 21, MACH_Q700 = 22, MACH_CLASSICII = 23,
	MACH_PB100 = 24, MACH_PB140 = 25, MACH_Q950 = 26, MACH_LCIII = 27,
	MACH_DUO210 = 29, MACH_C650 = 30, MACH_DUO230 = 32, MACH_Q800 = 35, MACH_Q650 = 36,
	MACH_LCII = 37, MACH_DUO250 = 38, MACH_CC = 49, MACH_C610 = 52, MACH_Q610 = 53,
	MACH_Q660AV = 60, MACH_DUO270C = 77, MACH_Q840AV = 78, MACH_LC475 = 89, MACH_LC575 = 92,
	MACH_Q605 = 94, MACH_Q630 = 98, MACH_DUO280 = 102, MACH_DUO280C = 103, MACH_PB150 = 115,
};

static const struct { int16_t type; const char *name; uint32_t clock; } machines[] =
{
	{ MACH_512KE, "Macintosh 512Ke", 7833600 },
	{ MACH_PLUS, "Macintosh Plus", 7833600 },
	{ MACH_SE, "Macintosh SE", 7833600 },
	{ MACH_II, "Macintosh II", 15667200 },
	{ MACH_IIX, "Macintosh IIx", 15667200 },
	{ MACH_IICX, "Macintosh IIcx", 15667200 },
	{ MACH_SE30, "Macintosh SE/30", 15667200 },
	{ MACH_PORTABLE, "Macintosh Portable", 15667200 },
	{ MACH_IICI, "Macintosh IIci", 25000000 },
	{ MACH_IIFX, "Macintosh IIfx", 40000000 },
	{ MACH_CLASSIC, "Macintosh Classic", 7833600 },
	{ MACH_IISI, "Macintosh IIsi", 20000000 },
	{ MACH_LC, "Macintosh LC", 15667200 },
	{ MACH_Q900, "Quadra 900", 25000000 },
	{ MACH_PB170, "PowerBook 170", 25000000 },
	{ MACH_Q700, "Quadra 700", 25000000 },
	{ MACH_CLASSICII, "Classic II", 15667200 },
	{ MACH_PB100, "PowerBook 100", 15667200 },
	{ MACH_PB140, "PowerBook 140", 16000000 },
	{ MACH_Q950, "Quadra 950", 33000000 },
	{ MACH_LCIII, "Macintosh LC III", 25000000 },
	{ MACH_LCII, "Macintosh LC II", 15667200 },
	{ MACH_CC, "Color Classic", 15667200 },
	{ MACH_C650, "Centris 650", 25000000 },
	{ MACH_Q800, "Quadra 800", 33000000 },
	{ MACH_Q650, "Quadra 650", 33000000 },
	{ MACH_C610, "Centris 610", 20000000 },
	{ MACH_Q610, "Quadra 610", 25000000 },
	{ MACH_Q660AV, "Quadra 660AV", 25000000 },
	{ MACH_Q840AV, "Quadra 840AV", 40000000 },
	{ MACH_LC475, "LC 475", 25000000 },
	{ MACH_LC575, "LC 575", 33000000 },
	{ MACH_Q605, "Quadra 605", 25000000 },
	{ MACH_Q630, "Quadra 630", 33000000 },
};

static inline uint32_t lm32(uint32_t addr)
{
	return *(volatile uint32_t *)addr;
}

static inline uint32_t ticks(void)
{
	return *(volatile uint32_t *)LM_TICKS;
}

static inline uint32_t rtcTime(void)
{
	return *(volatile uint32_t *)LM_TIME;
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

/* Privileged 68020+ instructions, as opcodes so the file builds for the 68000 */
static uint32_t cacrGet(void)
{
	uint32_t v;
	__asm__ volatile(".short 0x4e7a,0x0002\n\tmove.l %%d0,%0" : "=d"(v) : : "d0");
	return v;
}

static void cacrSet(uint32_t v)
{
	__asm__ volatile("move.l %0,%%d0\n\t.short 0x4e7b,0x0002" : : "d"(v) : "d0", "memory");
}

static uint32_t vbrGet(void)
{
	uint32_t v;
	__asm__ volatile(".short 0x4e7a,0x0801\n\tmove.l %%d0,%0" : "=d"(v) : : "d0");
	return v;
}

/* cpusha dc: pushes the dirty lines of the 68040 data cache and invalidates it */
static void cpushaDC(void)
{
	__asm__ volatile(".short 0xf478" : : : "memory");
}

/* cpusha bc: the same for both caches */
static void cpushaBC(void)
{
	__asm__ volatile(".short 0xf4f8" : : : "memory");
}

/* Microseconds trap: high long in a0, low long in d0 */
static uint32_t microseconds(void)
{
	uint32_t lo;
	__asm__ volatile(".short 0xa193\n\tmove.l %%d0,%0" : "=g"(lo) : : "d0", "d1", "a0", "a1", "memory");
	return lo;
}

struct bt_args
{
	void *code;					/* 0 */
	volatile uint8_t *target;	/* 4 */
	volatile uint8_t *t2l;		/* 8 */
	volatile uint8_t *t2h;		/* 12 */
	uint16_t loops;				/* 16: loop count - 1 */
	uint8_t pad1;
	uint8_t hi1, lo, hi2;		/* 19, 20, 21 */
	uint8_t pad2[2];
	uint32_t wval;				/* 24 */
	volatile uint8_t *target2;	/* 28 */
};
_Static_assert(offsetof(struct bt_args, loops) == 16, "bt_args layout");
_Static_assert(offsetof(struct bt_args, hi2) == 21, "bt_args layout");
_Static_assert(offsetof(struct bt_args, wval) == 24, "bt_args layout");
_Static_assert(offsetof(struct bt_args, target2) == 28, "bt_args layout");

extern void bt_call(struct bt_args *args);

/*
 * Calls fn(arg) with the bus error vector taken over, and returns whether a
 * bus error ended it. Interrupts must be masked.
 */
extern int bt_guard(void (*fn)(void *), void *arg, volatile uint32_t *vector);

/* Machine */
static long machType, cpuType, sysVersion, clockHz, tmgrVersion;
static const char *machName = "unknown";
static bool clockFromGestalt;
static long assumedClockHz;	/* Non zero: clockHz was measured instead */
static int32_t fillerDns;	/* 8 fillers, in tenths of ns */
static bool compact68k;		/* Plus, SE, Classic: video shares the RAM, VBL on CA1 */
static uint32_t addrMapFlags;
static bool addrMapFlagsValid;
static uint16_t romVersion;

static volatile uint8_t *via;

/* Device bases and what was found */
static volatile uint8_t *via2, *sccRd, *sccWr, *iwm, *scsi, *asc, *romAddr, *screen;
static uint32_t lmScsiBase;
static int scsiWriteOffset;
static const char *scsiNote = "";
static bool hasVia2, hasScc, hasIwm, hasScsi, hasAsc;
static bool scsiIsEsp;
static uint8_t ascVersion;
static bool ascWritable;
static const char *iwmMode = "absent";
static uint8_t iwmProbe[6];
static uint8_t viaIER;
static volatile uint32_t *busErrorVector;
static bool addr32;			/* 32-bit addressing */
static bool screenIsRam;	/* The address of the screen leads to the RAM */

/* Measurement settings */
static bool vblSync;
static uint32_t runBudget;		/* VIA ticks per timed run */
static int repeats;
static int codeBudget;			/* Bytes of the block of N accesses */
static uint32_t cacrSaved;
static uint32_t spinPerMs;
static uint32_t vblMisses;
static uint16_t t0;				/* Timer overhead: the code with an empty block */

static uint16_t *codeBuf;
static uint8_t *ramBuf;
static uint8_t *dcBuf;

/* Ticks at the start and the end */
static uint32_t startTicks, endTicks;

/* Measured VIA clock */
static long viaHzMeasured;
static long ticksPerS100;

/*
 * Output, kept to save it to a file at the end
 */
static char outText[131072];
static size_t outLength;

void out(const char *format, ...)
{
	char line[256];
	va_list args;

	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);

	fputs(line, stdout);
	for (const char *c = line; *c && outLength < sizeof(outText); c++)
	{
		outText[outLength++] = (*c == '\n') ? '\r' : *c;
	}
}

/* Into the results file only, not on the screen: for raw data */
void outFileOnly(const char *format, ...)
{
	char line[256];
	va_list args;

	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);

	for (const char *c = line; *c && outLength < sizeof(outText); c++)
	{
		outText[outLength++] = (*c == '\n') ? '\r' : *c;
	}
}

/* "BusTiming Results N", with the first N not used yet */
static unsigned char resultsName[64];

static bool NameResults(void)
{
	static const char base[] = "BusTiming Results ";
	FInfo info;

	for (int n = 1; n < 1000; n++)
	{
		int len = sprintf((char *)resultsName + 1, "%s%d", base, n);
		resultsName[0] = len;
		if (GetFInfo(resultsName, 0, &info) == fnfErr)
		{
			return true;
		}
	}
	return false;
}

static void SaveResults(void)
{
	short refNum;

	if (!resultsName[0] && !NameResults())
	{
		printf("Could not name the results file\n");
		return;
	}
	(void)FSDelete(resultsName, 0);
	if (Create(resultsName, 0, 'ttxt', 'TEXT') != noErr || FSOpen(resultsName, 0, &refNum) != noErr)
	{
		printf("Could not create the results file\n");
		return;
	}
	long count = outLength;
	(void)FSWrite(refNum, &count, outText);
	(void)FSClose(refNum);
	(void)FlushVol(NULL, 0);
}

/*
 * VIA1 timer 2
 */
static void timerLoad(uint16_t count)
{
	via[VIA_T2CL] = count & 0xFF;
	via[VIA_T2CH] = count >> 8;
}

/* Reads the counter. This clears its interrupt flag. */
static uint16_t timerCount(void)
{
	uint8_t hi, lo;

	do
	{
		hi = via[VIA_T2CH];
		lo = via[VIA_T2CL];
	} while (hi != via[VIA_T2CH]);
	return (hi << 8) | lo;
}

/* What the Time Manager had in the timer when we borrowed it */
static bool borrowedPending;
static uint16_t borrowedCount;

/* Masks the timer 2 interrupt and saves its state. Interrupts must be masked. */
static void BorrowTimer(void)
{
	via[VIA_IER] = VIA_IRQ_T2;
	borrowedPending = via[VIA_IFR] & VIA_IRQ_T2;
	borrowedCount = timerCount();
}

/*
 * Gives the timer back with the count it had, less the ticks we used, so
 * the Time Manager gets its interrupt about when it expects it, or now if
 * that has passed. Interrupts must be masked.
 */
static void ReturnTimer(uint32_t used)
{
	if (borrowedPending || borrowedCount <= used + 1)
	{
		timerLoad(1);
	}
	else
	{
		timerLoad(borrowedCount - used);
	}
	if (viaIER & VIA_IRQ_T2)
	{
		via[VIA_IER] = 0x80 | VIA_IRQ_T2;
	}
}

/* Elapsed ticks of a run started at $FFFF, from the high, low, high reads */
static uint16_t runTicks(const struct bt_args *a)
{
	uint16_t count;

	if (a->hi1 == a->hi2 || a->lo < 0x80)
	{
		count = (a->hi1 << 8) | a->lo;
	}
	else
	{
		count = (a->hi2 << 8) | a->lo;
	}
	return 0xFFFF - count;
}

/*
 * Busy loop, calibrated against the timer, to wait with interrupts enabled
 */
static void __attribute__((noinline)) spin(uint32_t n)
{
	while (n--)
	{
		__asm__ volatile("");
	}
}

/*
 * Windows with interrupts masked and the timer borrowed
 */
static uint16_t windowSR;
static uint32_t windowUsed;

/*
 * Waits for the start of the vertical blanking of a compact Mac: CA1 is its
 * VBL interrupt. We wait for a VBL interrupt to have been handled (Ticks
 * changes), then most of a frame with interrupts enabled, then poll CA1
 * with interrupts masked. The flag is left set: the VBL interrupt is only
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
		spin(spinPerMs * 12);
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

static void WindowBegin(void)
{
	windowSR = vblSync ? vblWindowBegin() : DisableIRQ();
	windowUsed = 0;
	BorrowTimer();
	/* With the data cache off, every access goes to the bus */
	if (cpuType >= 3)
	{
		cacrSaved = cacrGet();
	}
	if (cpuType == 4)
	{
		cacrSet(cacrSaved & ~0x0100UL);
	}
	else if (cpuType == 5)
	{
		cpushaDC();
		cacrSet(cacrSaved & ~0x80000000UL);
	}
}

static void WindowEnd(void)
{
	if (cpuType == 4)
	{
		/* Also clears the data cache, which writes did not update while it was off */
		cacrSet(cacrSaved | 0x0800);
	}
	else if (cpuType == 5)
	{
		cacrSet(cacrSaved);
	}
	ReturnTimer(windowUsed + 4);
	RestoreIRQ(windowSR);
}

/* Runs the code once in a window */
static uint16_t Run(struct bt_args *a)
{
	bt_call(a);
	uint16_t t = runTicks(a);
	windowUsed += t;
	return t;
}

/*
 * Code generation
 */
static void FlushCode(void)
{
	uint16_t sr = DisableIRQ();
	if (cpuType == 3 || cpuType == 4)
	{
		cacrSet(cacrGet() | 0x08);
	}
	else if (cpuType == 5)
	{
		cpushaBC();
	}
	RestoreIRQ(sr);
}

/*
 * Generates: start the timer; loop: n x (op, k x filler); dbra; read the
 * timer. With a step (MODE_DCACHE), op is move.l d16(a0),d0 with d16 = i x
 * step, and lea n x step(a0),a0 comes before the dbra. With pair, every
 * other op reads (a1) instead of (a0). move16 (a0),xxx.l writes to dest.
 */
static void Generate(uint16_t op, int16_t step, int n, int k, bool pair, volatile uint8_t *dest)
{
	uint16_t *p = codeBuf;

	*p++ = OP_START_LO;
	*p++ = OP_START_HI;
	uint16_t *loop = p;
	for (int i = 0; i < n; i++)
	{
		*p++ = pair && (i & 1) ? OP_READ_A1 : op;
		if (op == OP_READ_DL)
		{
			*p++ = (uint16_t)(i * step);
		}
		else if (op == OP_MOVE16)
		{
			*p++ = (uint32_t)dest >> 16;
			*p++ = (uint16_t)(uint32_t)dest;
		}
		for (int j = 0; j < k; j++)
		{
			*p++ = OP_FILL;
		}
	}
	if (op == OP_READ_DL)
	{
		*p++ = OP_LEA_A0;
		*p++ = (uint16_t)(n * step);
	}
	*p++ = OP_DBRA_D6;
	*p = (uint16_t)((loop - p) * 2);
	p++;
	*p++ = OP_STOP_1;
	*p++ = OP_STOP_2;
	*p++ = OP_STOP_3;
	*p++ = OP_RTS;
	FlushCode();
}

/*
 * Targets
 */
enum { KIND_REG, KIND_READ, KIND_WRITE };
enum { PRE_NONE, PRE_IWM, PRE_WSRC, PRE_LINE };
/*
 * MODE_ICACHE_OFF: the instruction cache is off during the run.
 * MODE_DCACHE: the data cache is on and empty at the start of the run; the
 * accesses are long reads at a0 + i x step in the block, and a0 moves on by
 * n x step after each block.
 * MODE_LINE_WRITE: move16 from a0, whose line is in the data cache, so that
 * only its write goes to the bus (MC68040UM 4.3).
 */
enum { MODE_PLAIN, MODE_ICACHE_OFF, MODE_DCACHE, MODE_LINE_WRITE };

#define MAX_TARGETS		44
#define MAX_K			40

static const int16_t kList[MAX_K] =
{
	0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 24, 28, 32, 36, 40,
	48, 56, 64, 72, 80, 96, 112, 128, 144, 160, 192, 224, 256,
};
#define GAP_LIMIT_DNS	45000	/* Stop the sweep at 4.5 us of filler */

struct result
{
	bool ok;
	uint16_t n, loops;
	int32_t minDns, medDns;		/* Per access, in tenths of ns */
	uint16_t spread;			/* Max - min ticks over the repeats */
};

struct target
{
	char name[28];
	volatile uint8_t *addr;
	uint8_t kind, pre;
	volatile uint8_t *wsrc;		/* PRE_WSRC: register read for the value to write */
	uint8_t wval;
	uint8_t size;				/* Bytes accessed: 1 or 4 */
	uint8_t mode;
	int16_t step;				/* MODE_DCACHE */
	volatile uint8_t *addr2;	/* Pair: read in turn with addr */
	volatile uint8_t *dest;		/* MODE_LINE_WRITE: line written */
	bool faulted;				/* A bus error ended a run: no longer measured */
	struct result r[MAX_K];
};

static struct target targets[MAX_TARGETS];
static int nTargets;
static int nK;
static struct target *regTarget, *ramTarget, *romTarget, *screenTarget;

static struct target *AddTarget(const char *name, volatile uint8_t *addr, uint8_t kind, uint8_t pre,
		volatile uint8_t *wsrc, uint8_t wval)
{
	struct target *t = &targets[nTargets++];
	snprintf(t->name, sizeof(t->name), "%s", name);
	t->addr = addr;
	t->kind = kind;
	t->pre = pre;
	t->wsrc = wsrc;
	t->wval = wval;
	t->size = 1;
	t->mode = MODE_PLAIN;
	t->step = 0;
	t->addr2 = NULL;
	t->dest = NULL;
	t->faulted = false;
	return t;
}

/* Bytes of the access instruction */
static int OpBytes(const struct target *t)
{
	switch (t->mode)
	{
	case MODE_DCACHE: return 4;
	case MODE_LINE_WRITE: return 6;
	default: return 2;
	}
}

/* Accesses per block for k fillers, so the code stays in the I-cache */
static int BlockSize(const struct target *t, int k)
{
	int budget = codeBudget - (t->mode == MODE_DCACHE ? 4 : 0);
	int n = budget / (OpBytes(t) + 2 * k);
	if (n > 64)
	{
		n = 64;
	}
	/* A pair reads both addresses as often */
	return t->addr2 ? n & ~1 : n;
}

static void TargetPre(struct target *t, struct bt_args *a)
{
	switch (t->pre)
	{
	case PRE_IWM:
		/* IWM: Q7L then Q6H selects the status register. ISM: reads the mode and setup registers. */
		(void)iwm[0x1C00];
		(void)iwm[0x1A00];
		break;
	case PRE_LINE:
		/* The line to write, with the data cache still off: writes back what is there */
		for (int i = 0; i < 16; i += 4)
		{
			*(volatile uint32_t *)(t->addr + i) = *(volatile uint32_t *)(t->dest + i);
		}
		break;
	case PRE_WSRC:
		a->wval = t->size == 4 ? *(volatile uint32_t *)t->wsrc : *t->wsrc;
		break;
	}
}

static void TargetPost(struct target *t)
{
	if (t->pre == PRE_IWM)
	{
		/* IWM: Q6L, back to Q6 and Q7 low. ISM: reads the phases. */
		(void)iwm[0x1800];
	}
}

static uint16_t OpFor(const struct target *t)
{
	if (t->mode == MODE_DCACHE)
	{
		return OP_READ_DL;
	}
	if (t->mode == MODE_LINE_WRITE)
	{
		return OP_MOVE16;
	}
	switch (t->kind)
	{
	case KIND_READ: return t->size == 4 ? OP_READ_L : OP_READ;
	case KIND_WRITE: return t->size == 4 ? OP_WRITE_L : OP_WRITE;
	default: return OP_REG;
	}
}

/* Instruction cache enable bit of the CACR: 68020/68030 EI, 68040 IE */
static uint32_t IcacheBit(void)
{
	return cpuType == 5 ? 0x8000UL : 0x0001UL;
}

/* Empties the data cache, which must be on */
static void DcacheInvalidate(void)
{
	if (cpuType == 4)
	{
		cacrSet(cacrGet() | 0x0800);
	}
	else
	{
		cpushaDC();
	}
}

static bool UsesDcache(const struct target *t)
{
	return t->mode == MODE_DCACHE || t->mode == MODE_LINE_WRITE;
}

/* Sets up the caches for the target's mode, after WindowBegin */
static void CacheModeBegin(const struct target *t)
{
	if (t->mode == MODE_ICACHE_OFF)
	{
		cacrSet(cacrGet() & ~IcacheBit());
	}
	else if (UsesDcache(t))
	{
		cacrSet(cacrGet() | (cpuType == 4 ? 0x0100UL : 0x80000000UL));
	}
}

/* Undoes CacheModeBegin, before WindowEnd */
static void CacheModeEnd(const struct target *t)
{
	if (t->mode == MODE_ICACHE_OFF)
	{
		cacrSet(cacrGet() | (cacrSaved & IcacheBit()));
	}
	else if (UsesDcache(t))
	{
		DcacheInvalidate();
		cacrSet(cacrGet() & ~(cpuType == 4 ? 0x0100UL : 0x80000000UL));
	}
}

static uint16_t RunTarget(const struct target *t, struct bt_args *a)
{
	if (UsesDcache(t))
	{
		DcacheInvalidate();
	}
	if (t->mode == MODE_LINE_WRITE)
	{
		/*
		 * The write leaves no table search for the move16, which could corrupt
		 * the line it writes (MC68040UM 3.2.1). The read caches the source. The
		 * value is the one the move16 writes: on the screen, what it shows.
		 */
		*(volatile uint32_t *)t->dest = *(volatile uint32_t *)t->addr;
	}
	return Run(a);
}

/* What a window runs, under bt_guard() */
struct window_runs
{
	struct target *t;
	struct bt_args *a;
	uint16_t ticks;
};

static void WindowRuns(void *arg)
{
	struct window_runs *w = arg;

	TargetPre(w->t, w->a);
	CacheModeBegin(w->t);
	if (cpuType != 1)
	{
		(void)RunTarget(w->t, w->a);
	}
	w->ticks = RunTarget(w->t, w->a);
	CacheModeEnd(w->t);
	TargetPost(w->t);
}

/*
 * One window: optional warm-up run, then the timed run. After a bus error,
 * marks the target as faulted and returns 0.
 */
static uint16_t TimedWindow(struct target *t, struct bt_args *a)
{
	struct window_runs w = {t, a, 0};

	WindowBegin();
	if (bt_guard(WindowRuns, &w, busErrorVector))
	{
		t->faulted = true;
		w.ticks = 0;
		CacheModeEnd(t);
		/* How long the run took isn't known: the Time Manager gets its interrupt now */
		borrowedPending = true;
	}
	WindowEnd();
	return w.ticks;
}

static void SortU16(uint16_t *v, int n)
{
	for (int i = 1; i < n; i++)
	{
		uint16_t x = v[i];
		int j = i - 1;
		while (j >= 0 && v[j] > x)
		{
			v[j + 1] = v[j];
			j--;
		}
		v[j + 1] = x;
	}
}

static int32_t PerAccessDns(int32_t ticks, uint32_t accesses)
{
	return (int32_t)((long long)ticks * 10000000000LL / ((long long)VIA_HZ * accesses));
}

static void Measure(struct target *t, int ki)
{
	const int k = kList[ki];
	struct result *r = &t->r[ki];
	const int n = BlockSize(t, k);
	struct bt_args a = {0};

	r->ok = false;
	if (n < 1 || t->faulted)
	{
		return;
	}
	Generate(OpFor(t), t->step, n, k, t->addr2 != NULL, t->dest);
	a.code = codeBuf;
	a.target = t->addr;
	a.target2 = t->addr2;
	a.t2l = &via[VIA_T2CL];
	a.t2h = &via[VIA_T2CH];
	a.wval = t->wval;

	/* Trial with one loop to choose the loop count */
	a.loops = 0;
	int32_t one = (int32_t)TimedWindow(t, &a) - t0;
	if (t->faulted)
	{
		return;
	}
	if (one < 1)
	{
		one = 1;
	}
	uint32_t loops = runBudget / one;
	if (loops < 1)
	{
		loops = 1;
	}
	if (loops > 16384)
	{
		loops = 16384;
	}
	/* A run must stay in the buffer */
	if (t->step && loops > DC_BYTES / (t->step * n))
	{
		loops = DC_BYTES / (t->step * n);
	}
	a.loops = loops - 1;

	uint16_t v[16];
	for (int i = 0; i < repeats; i++)
	{
		v[i] = TimedWindow(t, &a);
		if (t->faulted)
		{
			return;
		}
	}
	SortU16(v, repeats);
	r->n = n;
	r->loops = loops;
	r->minDns = PerAccessDns((int32_t)v[0] - t0, n * loops);
	r->medDns = PerAccessDns((int32_t)v[repeats / 2] - t0, n * loops);
	r->spread = v[repeats - 1] - v[0];
	r->ok = true;
}

/* Timer overhead, with an empty block and one loop */
static void MeasureT0(void)
{
	struct bt_args a = {0};
	uint16_t v[16];

	Generate(OP_REG, 0, 0, 0, false, NULL);
	a.code = codeBuf;
	a.target = ramBuf;
	a.t2l = &via[VIA_T2CL];
	a.t2h = &via[VIA_T2CH];
	for (int i = 0; i < repeats; i++)
	{
		WindowBegin();
		if (cpuType != 1)
		{
			(void)Run(&a);
		}
		v[i] = Run(&a);
		WindowEnd();
	}
	SortU16(v, repeats);
	t0 = v[0];
}

/*
 * Refresh scan: one read and k fillers per loop, so the reads come at a
 * fixed period, with more repeats, keeping the slowest one too. A DRAM
 * refresh delays the read it falls on; when the refresh period is a
 * multiple of the loop period, every run falls on the same reads, which
 * depend on where the run starts, so the repeats spread out.
 */
#define SCAN_K			64
#define SCAN_REPEATS	15

struct scan
{
	struct target *t;
	uint16_t loops[SCAN_K];
	uint16_t min[SCAN_K], med[SCAN_K], max[SCAN_K];	/* Ticks, less t0 */
};

static struct scan scans[3];
static int nScans;

static void AddScan(struct target *t)
{
	if (t && !t->faulted)
	{
		scans[nScans++].t = t;
	}
}

static uint16_t LessT0(uint16_t ticks)
{
	return ticks > t0 ? ticks - t0 : 0;
}

static void MeasureScan(struct scan *sc, int k)
{
	struct target *t = sc->t;
	struct bt_args a = {0};
	uint16_t v[SCAN_REPEATS];

	Generate(OpFor(t), 0, 1, k, false, NULL);
	a.code = codeBuf;
	a.target = t->addr;
	a.t2l = &via[VIA_T2CL];
	a.t2h = &via[VIA_T2CH];

	/* Trial with 256 loops to choose the loop count */
	a.loops = 255;
	uint32_t trial = LessT0(TimedWindow(t, &a));
	if (trial < 1)
	{
		trial = 1;
	}
	uint32_t loops = runBudget * 256 / trial;
	if (loops < 1)
	{
		loops = 1;
	}
	if (loops > 65536)
	{
		loops = 65536;
	}
	a.loops = loops - 1;

	for (int i = 0; i < SCAN_REPEATS; i++)
	{
		v[i] = TimedWindow(t, &a);
	}
	SortU16(v, SCAN_REPEATS);
	sc->loops[k] = loops - 1;
	sc->min[k] = LessT0(v[0]);
	sc->med[k] = LessT0(v[SCAN_REPEATS / 2]);
	sc->max[k] = LessT0(v[SCAN_REPEATS - 1]);
}

/*
 * Setup
 */
static long GestaltOr(OSType selector, long otherwise)
{
	long v;
	return Gestalt(selector, &v) == noErr ? v : otherwise;
}

static void DetectMachine(void)
{
	machType = GestaltOr('mach', 0);
	cpuType = GestaltOr('proc', 1);
	sysVersion = GestaltOr('sysv', 0);
	tmgrVersion = GestaltOr('tmgr', 0);
	clockHz = GestaltOr('pclk', 0);
	clockFromGestalt = clockHz != 0;
	for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); i++)
	{
		if (machines[i].type == machType)
		{
			machName = machines[i].name;
			if (!clockHz)
			{
				clockHz = machines[i].clock;
			}
		}
	}
	busErrorVector = (volatile uint32_t *)((cpuType >= 2 ? vbrGet() : 0) + 8);
	addr32 = GestaltOr('addr', 0) & 1;
	compact68k = cpuType == 1 && (machType == MACH_512KE || machType == MACH_PLUS ||
			machType == MACH_SE || machType == MACH_CLASSIC);
	/* Not set by the ROMs of the compacts and of the Mac II, which leave $FFFFFFFF */
	addrMapFlags = compact68k ? 0 : lm32(LM_ADDRMAPFLAGS);
	addrMapFlagsValid = addrMapFlags != 0 && addrMapFlags != 0xFFFFFFFFUL;
	romAddr = (volatile uint8_t *)lm32(LM_ROMBASE);
	romVersion = *(volatile uint16_t *)(romAddr + 8);
	via = (volatile uint8_t *)lm32(LM_VIA);
	viaIER = via[VIA_IER];
	screen = (volatile uint8_t *)lm32(LM_SCRNBASE);
	/*
	 * 24-bit addressing ignores the high byte, and the RAM is below $800000:
	 * the $F9001000 of a Quadra 700 is its RAM at $1000
	 */
	screenIsRam = cpuType >= 3 && !addr32 && ((uint32_t)screen & 0x00FFFFFFUL) < 0x00800000UL;
}

/* A byte read under bt_guard() */
struct guarded_read
{
	volatile uint8_t *addr;
	uint8_t value;
};

static void GuardedReadBody(void *arg)
{
	struct guarded_read *r = arg;
	r->value = *r->addr;
}

/* Reads a byte into value. False after a bus error. */
static bool GuardedRead(volatile uint8_t *addr, uint8_t *value)
{
	struct guarded_read r = {addr, 0};
	uint16_t sr = DisableIRQ();
	bool fault = bt_guard(GuardedReadBody, &r, busErrorVector);
	RestoreIRQ(sr);
	*value = r.value;
	return !fault;
}

/* The IIfx and the Quadra 900/950: SCC and SWIM behind IOPs, SCSI not tried for now */
static bool IsIopMachine(void)
{
	return machType == MACH_IIFX || machType == MACH_Q900 || machType == MACH_Q950;
}

static bool IsDuo(void)
{
	return machType == MACH_DUO210 || machType == MACH_DUO230 || machType == MACH_DUO250 ||
			machType == MACH_DUO270C || machType == MACH_DUO280 || machType == MACH_DUO280C;
}

/*
 * IWM or SWIM: the accesses below are harmless in both modes. In IWM mode
 * every access sets or clears a state line: $1C00 is Q7L, $1A00 Q6H and
 * $1800 Q6L, so this reads the status register four times and leaves Q6 and
 * Q7 low. In ISM mode they read the mode, setup, mode and phases registers.
 * The ISM mode register has bit 6 set, the IWM status register has it clear.
 * The read that sets Q6 doesn't give the status yet on real machines, and the
 * one after it only once: the last two reads of the status are compared.
 */
static void IwmProbeReads(void *arg)
{
	(void)arg;
	iwmProbe[0] = iwm[0x1C00];
	iwmProbe[1] = iwm[0x1A00];
	iwmProbe[2] = iwm[0x1C00];
	iwmProbe[3] = iwm[0x1C00];
	iwmProbe[4] = iwm[0x1C00];
	iwmProbe[5] = iwm[0x1800];
}

static bool ProbeIwm(bool *busy)
{
	uint16_t sr = DisableIRQ();
	bool fault = bt_guard(IwmProbeReads, NULL, busErrorVector);
	RestoreIRQ(sr);
	if (fault)
	{
		iwmMode = "bus error";
		return false;
	}

	if ((iwmProbe[4] & 0x40) && iwmProbe[0] == iwmProbe[4] && iwmProbe[2] == iwmProbe[4])
	{
		iwmMode = "ISM";
		/* Motor on, action or write */
		*busy = iwmProbe[4] & 0x98;
		return true;
	}
	if (!(iwmProbe[4] & 0x40) && (iwmProbe[3] & 0x7F) == (iwmProbe[4] & 0x7F))
	{
		iwmMode = "IWM";
		/* Drive enabled */
		*busy = iwmProbe[4] & 0x20;
		return true;
	}
	iwmMode = "unknown";
	return false;
}

/*
 * A device pointer from low memory, if it points to I/O space: $F00000 to
 * $FFFFFF in 24-bit terms ($50F00000 and up in 32-bit mode) on all the
 * Macs since the Mac II and the Portable.
 */
static volatile uint8_t *IoPointer(uint32_t lm)
{
	uint32_t p = lm32(lm);
	return (p & 0x00F00000UL) == 0x00F00000UL ? (volatile uint8_t *)p : NULL;
}

static bool IsMacIIFamily(void)
{
	return machType == MACH_II || machType == MACH_IIX || machType == MACH_IICX || machType == MACH_SE30;
}

/*
 * Where the 53C96 is, in the low 28 bits: next to DAFB on the Quadra
 * 700, in the IOSB or PrimeTime on the Centris/Quadra 610/650/800
 * and the LC 475/575/Quadra 605 (MAME macquadra700.cpp, iosb.cpp)
 */
static uint32_t EspBase(void)
{
	switch (machType)
	{
	case MACH_Q700:
		return 0x00F0F000UL;
	case MACH_C610: case MACH_C650: case MACH_Q610: case MACH_Q650: case MACH_Q800:
	case MACH_LC475: case MACH_LC575: case MACH_Q605:
		return 0x00F10000UL;
	default:
		return 0xFFFFFFFFUL;
	}
}

static void DetectDevices(void)
{
	lmScsiBase = lm32(LM_SCSIBASE);
	if (compact68k)
	{
		/* Fixed addresses (Guide to the Macintosh Family Hardware). SCSIBase is not the 5380 here. */
		sccRd = (volatile uint8_t *)lm32(LM_SCCRD);
		sccWr = (volatile uint8_t *)lm32(LM_SCCWR);
		hasScc = sccRd == (volatile uint8_t *)0x9FFFF8 && sccWr == (volatile uint8_t *)0xBFFFF9;
		scsi = (volatile uint8_t *)0x580000;
		scsiWriteOffset = 1;
		hasScsi = machType != MACH_512KE;
	}
	else
	{
		sccRd = IoPointer(LM_SCCRD);
		sccWr = IoPointer(LM_SCCWR);
		hasScc = sccRd && sccWr && !IsIopMachine();
		scsi = IoPointer(LM_SCSIBASE);
		/* Not on the IOP machines for now */
		hasScsi = scsi != NULL && !IsIopMachine();
	}

	/* The 68040 Macs have a 53C96, except the Duo 280s */
	scsiIsEsp = cpuType == 5 && machType != MACH_DUO280 && machType != MACH_DUO280C;
	if (scsiIsEsp && hasScsi && ((uint32_t)scsi & 0x0FFFFFFFUL) != EspBase())
	{
		/* Next to the 53C96 is its pseudo-DMA port, where a read takes a byte: only known bases */
		hasScsi = false;
		scsiNote = ", base not verified for this machine, skipped";
	}

	if (addrMapFlagsValid)
	{
		via2 = IoPointer(LM_VIA2);
		hasVia2 = via2 && (addrMapFlags & ((1UL << 11) | (1UL << 13)));
		asc = IoPointer(LM_ASCBASE);
		hasAsc = asc && (addrMapFlags & (1UL << 12));
	}
	else if (IsMacIIFamily())
	{
		/* Their ROM does not set AddrMapFlags. They all have a VIA2 and an ASC. */
		via2 = IoPointer(LM_VIA2);
		hasVia2 = via2 != NULL;
		asc = IoPointer(LM_ASCBASE);
		hasAsc = asc != NULL;
	}
	else if (machType == MACH_PORTABLE || machType == MACH_PB100)
	{
		/* Same for the Portable ROM. They have an ASC, no VIA2. */
		asc = IoPointer(LM_ASCBASE);
		hasAsc = asc != NULL;
	}
	if (hasAsc && !GuardedRead(asc + 0x800, &ascVersion))
	{
		hasAsc = false;
	}
	if (hasAsc)
	{
		/* Only the original ASC: $806 (volume) reads back what was written */
		ascWritable = ascVersion == 0x00;
	}

	if (compact68k)
	{
		iwm = (volatile uint8_t *)lm32(LM_IWM);
		if (iwm != (volatile uint8_t *)0xDFE1FF)
		{
			iwm = NULL;
		}
	}
	else
	{
		iwm = IoPointer(LM_IWM);
	}
	if (iwm && !IsIopMachine() && !IsDuo())
	{
		bool busy = true;
		for (int i = 0; i < 20; i++)
		{
			if (!ProbeIwm(&busy))
			{
				break;
			}
			if (!busy)
			{
				hasIwm = true;
				break;
			}
			/* Wait for the floppy driver to turn the motor off */
			uint32_t t = ticks();
			while (ticks() - t < 30)
			{
			}
		}
		if (busy && strcmp(iwmMode, "unknown") && strcmp(iwmMode, "bus error"))
		{
			iwmMode = "busy";
		}
	}
}

/*
 * Pairs: reads of the RAM buffer in turn with reads at a distance from it,
 * in another row of the DRAM, then in another bank
 */
static const struct
{
	uint32_t distance;
	const char *name;
} pairs[] =
{
	{32, "32 B"},
	{4096, "4 KB"},
	{65536, "64 KB"},
	{1UL << 20, "1 MB"},
	{4UL << 20, "4 MB"},
};

/*
 * Screen pairs: reads of the first byte of the screen in turn with reads at
 * a distance from it. Where the two are in different rows of the VRAM and
 * the VRAM keeps one row open, every read opens a row.
 */
static const struct
{
	uint32_t distance;
	const char *name;
} screenPairs[] =
{
	{4, "4 B"},
	{256, "256 B"},
	{512, "512 B"},
	{1024, "1 KB"},
	{2048, "2 KB"},
	{4096, "4 KB"},
	{65536, "64 KB"},
};

/* Bytes of the main screen's frame buffer, 0 without Color QuickDraw */
static uint32_t ScreenBytes(void)
{
	if (GestaltOr('qd  ', 0) < 0x100)
	{
		return 0;
	}
	GDHandle gd = GetMainDevice();
	PixMapHandle pm = (**gd).gdPMap;
	Rect r = (**pm).bounds;
	return (uint32_t)((**pm).rowBytes & 0x3FFF) * (uint32_t)(r.bottom - r.top);
}

/*
 * Top of the RAM: its logical size, or MemTop without Gestalt 'lram'. In
 * the 24-bit address map the RAM ends at 8 MB, or at the RAM buffer on the
 * LC and LC II, whose 24-bit map has 10 MB of RAM.
 */
static uint32_t RamTop(void)
{
	uint32_t top = (uint32_t)GestaltOr('lram', lm32(LM_MEMTOP));
	uint32_t top24 = (uint32_t)ramBuf + 64;
	if (top24 < 0x800000)
	{
		top24 = 0x800000;
	}
	if (!addr32 && top > top24)
	{
		top = top24;
	}
	return top;
}

/* The address distance bytes above the RAM buffer, or below it, in the RAM */
static volatile uint8_t *RamAt(uint32_t distance)
{
	uint32_t a = (uint32_t)ramBuf;
	if (a + distance < RamTop())
	{
		return (volatile uint8_t *)(a + distance);
	}
	if (a >= distance)
	{
		return (volatile uint8_t *)(a - distance);
	}
	return NULL;
}

static void BuildTargets(void)
{
	char name[28];

	regTarget = AddTarget("register only", ramBuf, KIND_REG, PRE_NONE, NULL, 0);
	ramTarget = AddTarget("RAM read", ramBuf, KIND_READ, PRE_NONE, NULL, 0);
	AddTarget("RAM write", ramBuf + 2, KIND_WRITE, PRE_NONE, NULL, 0x5A);
	AddTarget("RAM read.l", ramBuf, KIND_READ, PRE_NONE, NULL, 0)->size = 4;
	AddTarget("RAM write.l", ramBuf + 8, KIND_WRITE, PRE_NONE, NULL, 0x5A)->size = 4;
	for (int i = 0; i < (int)(sizeof(pairs) / sizeof(pairs[0])); i++)
	{
		volatile uint8_t *other = RamAt(pairs[i].distance);
		if (other)
		{
			snprintf(name, sizeof(name), "RAM pair +%s", pairs[i].name);
			AddTarget(name, ramBuf, KIND_READ, PRE_NONE, NULL, 0)->addr2 = other;
		}
	}
	romTarget = AddTarget("ROM read", romAddr + 0x100, KIND_READ, PRE_NONE, NULL, 0);
	AddTarget("ROM read.l", romAddr + 0x100, KIND_READ, PRE_NONE, NULL, 0)->size = 4;
	if (screen && !screenIsRam)
	{
		/* First bytes of the screen, written back with the value read */
		screenTarget = AddTarget("Screen read", screen, KIND_READ, PRE_NONE, NULL, 0);
		AddTarget("Screen write", screen, KIND_WRITE, PRE_WSRC, screen, 0);
		AddTarget("Screen read.l", screen, KIND_READ, PRE_NONE, NULL, 0)->size = 4;
		AddTarget("Screen write.l", screen, KIND_WRITE, PRE_WSRC, screen, 0)->size = 4;
		uint32_t bytes = ScreenBytes();
		for (int i = 0; i < (int)(sizeof(screenPairs) / sizeof(screenPairs[0])); i++)
		{
			if (screenPairs[i].distance < bytes)
			{
				snprintf(name, sizeof(name), "Screen pair +%s", screenPairs[i].name);
				AddTarget(name, screen, KIND_READ, PRE_NONE, NULL, 0)->addr2 = screen + screenPairs[i].distance;
			}
		}
	}
	if (cpuType >= 3)
	{
		AddTarget("Fetch, I-cache off", ramBuf, KIND_REG, PRE_NONE, NULL, 0)->mode = MODE_ICACHE_OFF;
	}
	if (cpuType >= 4 && dcBuf)
	{
		struct target *t = AddTarget("D-cache hit", dcBuf, KIND_READ, PRE_NONE, NULL, 0);
		t->size = 4;
		t->mode = MODE_DCACHE;
		t = AddTarget("D-cache line fill", dcBuf, KIND_READ, PRE_NONE, NULL, 0);
		t->size = 4;
		t->mode = MODE_DCACHE;
		t->step = 16;
	}
	if (cpuType == 5 && dcBuf)
	{
		struct target *t = AddTarget("Line write", dcBuf, KIND_WRITE, PRE_NONE, NULL, 0);
		t->size = 16;
		t->mode = MODE_LINE_WRITE;
		t->dest = dcBuf + 256;
		if (screen && !screenIsRam)
		{
			/* The first whole line of the screen */
			t = AddTarget("Screen line write", dcBuf + 512, KIND_WRITE, PRE_LINE, NULL, 0);
			t->size = 16;
			t->mode = MODE_LINE_WRITE;
			t->dest = (volatile uint8_t *)(((uint32_t)screen + 15) & ~15UL);
		}
	}
	AddTarget("VIA1 DDRB read", via + VIA_DDRB, KIND_READ, PRE_NONE, NULL, 0);
	AddTarget("VIA1 IER read", via + VIA_IER, KIND_READ, PRE_NONE, NULL, 0);
	AddTarget("VIA1 DDRB write", via + VIA_DDRB, KIND_WRITE, PRE_WSRC, via + VIA_DDRB, 0);
	if (hasVia2)
	{
		/* IER on a VIA (A9-A12) and on a pseudo-VIA (low address bits) */
		AddTarget("VIA2 IER read", via2 + 0x1C13, KIND_READ, PRE_NONE, NULL, 0);
	}
	if (hasScc)
	{
		/* Channel A control: RR0 with the pointer at 0, WR0 with 0 is a null command */
		AddTarget("SCC A ctl read", sccRd + 2, KIND_READ, PRE_NONE, NULL, 0);
		AddTarget("SCC A ctl write 0", sccWr + 2, KIND_WRITE, PRE_NONE, NULL, 0);
	}
	if (hasIwm)
	{
		snprintf(name, sizeof(name), "%s %s read", iwmMode, iwmMode[1] == 'W' ? "status" : "mode");
		AddTarget(name, iwm + 0x1C00, KIND_READ, PRE_IWM, NULL, 0);
	}
	if (hasScsi)
	{
		/* 5380 Current SCSI Bus Status, or 53C96 Status: no side effects */
		AddTarget(scsiIsEsp ? "53C96 status read" : "5380 bus status rd", scsi + 0x40, KIND_READ,
				PRE_NONE, NULL, 0);
		/* Register 2 is the FIFO of a 53C96: only where the chip is known to be a 5380 */
		if (!scsiIsEsp && cpuType <= 4 && machType != MACH_PB150)
		{
			/* 5380 Mode register, written back. Writes are at odd addresses on the 68000 compacts. */
			AddTarget("5380 mode write", scsi + 0x20 + scsiWriteOffset, KIND_WRITE, PRE_WSRC,
					scsi + 0x20, 0);
		}
	}
	if (hasAsc)
	{
		AddTarget("ASC version read", asc + 0x800, KIND_READ, PRE_NONE, NULL, 0);
		if (ascWritable)
		{
			AddTarget("ASC $806 write", asc + 0x806, KIND_WRITE, PRE_WSRC, asc + 0x806, 0);
		}
	}
}

/*
 * The VIA clock against the real time clock: Microseconds counts VIA ticks
 * (at the nominal 783.36 kHz) and Time counts the seconds of the RTC.
 */
static bool HasMicroseconds(void)
{
	return tmgrVersion >= 3 &&
			NGetTrapAddress(0xA193, kOSTrapType) != NGetTrapAddress(_Unimplemented, kToolboxTrapType);
}

static bool WaitSecond(void)
{
	uint32_t s = rtcTime();
	uint32_t t = ticks();
	while (rtcTime() == s)
	{
		if (ticks() - t > 150)
		{
			return false;
		}
	}
	return true;
}

static void MeasureViaClock(void)
{
	const int seconds = 5;

	if (!HasMicroseconds() || !WaitSecond())
	{
		return;
	}
	uint32_t us1 = microseconds();
	uint32_t t1 = ticks();
	for (int i = 0; i < seconds; i++)
	{
		if (!WaitSecond())
		{
			return;
		}
	}
	uint32_t us2 = microseconds();
	uint32_t t2 = ticks();
	viaHzMeasured = (long)((long long)(us2 - us1) * VIA_HZ / (seconds * 1000000LL));
	ticksPerS100 = (long)(t2 - t1) * 100 / seconds;
}

/* Iterations of spin() per millisecond, with the video stealing RAM cycles */
static void CalibrateSpin(void)
{
	struct bt_args dummy;
	uint16_t sr = DisableIRQ();
	BorrowTimer();
	timerLoad(0xFFFF);
	spin(2000);
	dummy.hi1 = via[VIA_T2CH];
	dummy.lo = via[VIA_T2CL];
	dummy.hi2 = via[VIA_T2CH];
	uint16_t t = runTicks(&dummy);
	ReturnTimer(t);
	RestoreIRQ(sr);
	spinPerMs = t ? 2000UL * 783 / t : 1000;
}

/*
 * Printing
 */
static void FmtNs(char *buf, int32_t dns)
{
	const char *sign = "";
	if (dns < 0)
	{
		sign = "-";
		dns = -dns;
	}
	sprintf(buf, "%s%ld.%ld", sign, (long)(dns / 10), (long)(dns % 10));
}

static void FmtClk(char *buf, int32_t dns)
{
	if (!clockHz)
	{
		strcpy(buf, "?");
		return;
	}
	long c100 = (long)((long long)dns * clockHz / 100000000LL);
	const char *sign = "";
	if (c100 < 0)
	{
		sign = "-";
		c100 = -c100;
	}
	sprintf(buf, "%s%ld.%02ld", sign, c100 / 100, c100 % 100);
}

static int32_t GapDns(int ki)
{
	return regTarget->r[ki].minDns - regTarget->r[0].minDns;
}

/*
 * Clocks of a filler: move.l d1,d5 from the cache, or fetched on the 68000.
 * The Portable's RAM adds 1 wait state to the fetch.
 */
static int FillerClocks(void)
{
	if (cpuType <= 2)
	{
		return machType == MACH_PORTABLE ? 5 : 4;
	}
	return cpuType >= 5 ? 1 : 2;
}

/*
 * Takes the clock from the fillers when it was only assumed and is more than
 * 10% off: a clock chipped machine. Machines differ by a few percent (the V8
 * stretches them by 7%), so a small difference says nothing.
 */
static void CheckClock(void)
{
	int ki = 0;
	while (ki < nK && kList[ki] != 8)
	{
		ki++;
	}
	if (ki == nK || !regTarget->r[ki].ok || !regTarget->r[0].ok || GapDns(ki) <= 0)
	{
		return;
	}
	fillerDns = GapDns(ki);
	long measured = (long)(8LL * FillerClocks() * 10000000000LL / fillerDns);
	long diff = measured > clockHz ? measured - clockHz : clockHz - measured;
	if (!clockFromGestalt && clockHz && diff > clockHz / 10)
	{
		assumedClockHz = clockHz;
		clockHz = measured;
	}
}

static void PrintHeader(void)
{
	out("BusTiming v%s\n", VERSION);
	if (clockHz)
	{
		out("Machine: %s (gestalt %ld), CPU 680%ld0, clock %ld Hz%s\n", machName, machType,
				cpuType - 1, clockHz, assumedClockHz ? " (measured)" : clockFromGestalt ? "" : " (assumed)");
		if (assumedClockHz)
		{
			out("WARNING: this model runs at %ld Hz: clock chipped, or an emulator with other instruction times\n",
					assumedClockHz);
		}
	}
	else
	{
		out("Machine: %s (gestalt %ld), CPU 680%ld0, clock unknown\n", machName, machType, cpuType - 1);
	}
	out("System %lx.%lx.%lx, ROM version $%04X, Time Manager %ld\n", (sysVersion >> 8) & 0xFF,
			(sysVersion >> 4) & 0xF, sysVersion & 0xF, romVersion, tmgrVersion);
	if (!compact68k)
	{
		out("AddrMapFlags $%08lX%s\n", addrMapFlags, addrMapFlagsValid ? "" : " (not valid)");
	}
	if (viaHzMeasured)
	{
		out("VIA clock: %ld Hz (Microseconds over 5 RTC seconds), nominal %ld; Ticks about %ld.%02ld/s\n",
				viaHzMeasured, (long)VIA_HZ, ticksPerS100 / 100, ticksPerS100 % 100);
	}
	else
	{
		out("VIA clock: not measured (no Microseconds or no RTC seconds), nominal %ld\n", (long)VIA_HZ);
	}
	if (cpuType >= 3)
	{
		out("Addressing: %s\n", addr32 ? "32-bit" : "24-bit");
	}
	out("Screen $%08lX, RAM buffer $%08lX, RAM top $%08lX\n", (unsigned long)screen,
			(unsigned long)ramBuf, (unsigned long)RamTop());
	if (ScreenBytes())
	{
		PixMapHandle pm = (**GetMainDevice()).gdPMap;
		out("Screen %d bits per pixel, row $%X bytes, $%lX bytes\n", (**pm).pixelSize,
				(**pm).rowBytes & 0x3FFF, (unsigned long)ScreenBytes());
	}
	if (screenIsRam)
	{
		out("Screen rows skipped: with 24-bit addressing, the screen's address is in the RAM\n");
	}
	out("VIA1 $%08lX IER $%02X\n", (unsigned long)via, viaIER);
	out("VIA2 %s $%08lX\n", hasVia2 ? "yes" : "no", (unsigned long)via2);
	out("SCC %s rd $%08lX wr $%08lX\n", hasScc ? "yes" : "no", (unsigned long)sccRd, (unsigned long)sccWr);
	out("IWM/SWIM $%08lX %s (probe %02X %02X %02X %02X %02X %02X)\n", (unsigned long)iwm, iwmMode,
			iwmProbe[0], iwmProbe[1], iwmProbe[2], iwmProbe[3], iwmProbe[4], iwmProbe[5]);
	out("SCSI %s $%08lX (%s%s), SCSIBase $%08lX\n", hasScsi ? "yes" : "no", (unsigned long)scsi,
			scsiIsEsp ? "53C96 assumed" : "5380 assumed", scsiNote, (unsigned long)lmScsiBase);
	out("ASC %s $%08lX version $%02X\n", hasAsc ? "yes" : "no", (unsigned long)asc, ascVersion);
	if (cpuType >= 3)
	{
		out("CACR $%08lX (data cache off during the runs)\n", cacrSaved);
	}
	out("VBL sync %s (misses %lu), repeats %d, run budget %lu ticks, block budget %d bytes\n",
			vblSync ? "yes" : "no", vblMisses, repeats, runBudget, codeBudget);
	for (int ti = 0; ti < nTargets; ti++)
	{
		if (targets[ti].faulted)
		{
			out("BUS ERROR: %s at $%08lX, no longer measured\n", targets[ti].name,
					(unsigned long)targets[ti].addr);
		}
	}
	out("Timer overhead t0 = %u ticks, run time %lu s\n", t0, (endTicks - startTicks) / 60);
}

static void PrintTables(void)
{
	char a[16], b[16], c[16], d[16], e[16], f[16];

	out("\nPer access, from the fastest of the repeats. gap: filler time (register only\n"
		"at k less register only at k=0). bus: less register only at the same k.\n"
		"ram: less RAM read at the same k. med: median of the repeats.\n");
	for (int ti = 0; ti < nTargets; ti++)
	{
		struct target *t = &targets[ti];
		out("\n%s @ $%08lX\n", t->name, (unsigned long)t->addr);
		if (t->addr2)
		{
			out("  in turn with $%08lX\n", (unsigned long)t->addr2);
		}
		if (t->dest)
		{
			out("  written to $%08lX\n", (unsigned long)t->dest);
		}
		out("   k   gap_ns   raw_ns   med_ns  over_ns over_clk   ram_ns     NxL spr\n");
		for (int ki = 0; ki < nK; ki++)
		{
			const struct result *r = &t->r[ki];
			if (!r->ok || !regTarget->r[ki].ok)
			{
				continue;
			}
			int32_t bus = r->minDns - regTarget->r[ki].minDns;
			FmtNs(a, GapDns(ki));
			FmtNs(b, r->minDns);
			FmtNs(c, r->medDns);
			FmtNs(d, bus);
			FmtClk(e, bus);
			if (ramTarget->r[ki].ok)
			{
				FmtNs(f, r->minDns - ramTarget->r[ki].minDns);
			}
			else
			{
				strcpy(f, "-");
			}
			out("%4d %8s %8s %8s %8s %8s %8s %4ux%-4u %u\n", kList[ki], a, b, c, d, e, f, r->n, r->loops,
					r->spread);
		}
	}
}

static void PrintScans(void)
{
	char a[16], b[16], c[16];

	if (!nScans)
	{
		out("\nRefresh scan: not run on this machine\n");
		return;
	}
	out("\nRefresh scan: one read and k fillers per loop, %d repeats of L loops.\n"
		"Per loop in clocks: fastest, median and slowest repeat. spr: slowest less\n"
		"fastest, in VIA ticks.\n", SCAN_REPEATS);
	for (int si = 0; si < nScans; si++)
	{
		struct scan *sc = &scans[si];
		out("\nRefresh scan: %s at $%08lX\n", sc->t->name, (unsigned long)sc->t->addr);
		out("   k      L  min_clk  med_clk  max_clk  spr\n");
		for (int k = 0; k < SCAN_K; k++)
		{
			uint32_t loops = sc->loops[k] + 1UL;
			FmtClk(a, PerAccessDns(sc->min[k], loops));
			FmtClk(b, PerAccessDns(sc->med[k], loops));
			FmtClk(c, PerAccessDns(sc->max[k], loops));
			out("%4d %6lu %8s %8s %8s %4u\n", k, loops, a, b, c, sc->max[k] - sc->min[k]);
		}
	}
}

/*
 * Summary: back to back cost, the floor of the time over the register-only
 * loop along the sweep, and
 * the filler time from which it stays within 1/4 clock (or 10 ns) of the floor.
 */
static void PrintSummary(void)
{
	char a[16], b[16], c[16], d[16], e[16];
	const int32_t tol = clockHz ? (int32_t)(2500000000LL / clockHz) : 100;

	out("\nSummary            b2b_ns b2b_via b2b_over  b2b_clk floor_ns floor_clk knee_gap_ns\n");
	for (int ti = 0; ti < nTargets; ti++)
	{
		struct target *t = &targets[ti];
		if (t == regTarget || !t->r[0].ok)
		{
			continue;
		}
		int32_t b2b = t->r[0].minDns;
		int32_t b2bBus = b2b - regTarget->r[0].minDns;
		int32_t floor = b2bBus;
		for (int ki = 0; ki < nK; ki++)
		{
			if (t->r[ki].ok)
			{
				int32_t bus = t->r[ki].minDns - regTarget->r[ki].minDns;
				if (bus < floor)
				{
					floor = bus;
				}
			}
		}
		int knee = 0;
		for (int ki = 0; ki < nK; ki++)
		{
			if (t->r[ki].ok && t->r[ki].minDns - regTarget->r[ki].minDns <= floor + tol)
			{
				knee = ki;
				break;
			}
		}
		FmtNs(a, b2b);
		/* In VIA clock cycles, hundredths */
		long via100 = (long)((long long)b2b * VIA_HZ / 100000000LL);
		char v[16];
		sprintf(v, "%ld.%02ld", via100 / 100, via100 % 100);
		FmtNs(b, b2bBus);
		FmtClk(c, b2bBus);
		FmtNs(d, floor);
		FmtClk(e, floor);
		char g[16];
		FmtNs(g, GapDns(knee));
		out("%-18.18s %7s %7s %8s %8s %8s %9s %11s\n", t->name, a, v, b, c, d, e, g);
	}
}

int main(void)
{
	printf("BusTiming v%s: measuring, don't touch the mouse or the keyboard.\n", VERSION);
	printf("This takes a minute or two.\n\n");

	startTicks = ticks();
	DetectMachine();
	if (GestaltOr('vm  ', 0) & 1)
	{
		out("BusTiming v%s\nVirtual memory is on. Turn it off in the Memory control panel, restart and run again.\n",
				VERSION);
		SaveResults();
		getchar();
		return 0;
	}
	if (cpuType >= 3)
	{
		uint16_t sr = DisableIRQ();
		cacrSaved = cacrGet();
		RestoreIRQ(sr);
	}

	codeBuf = (uint16_t *)(((uintptr_t)NewPtr(65536 + 16) + 15) & ~15UL);
	ramBuf = (uint8_t *)(((uintptr_t)NewPtrClear(64 + 16) + 15) & ~15UL);
	if (cpuType >= 4)
	{
		dcBuf = (uint8_t *)NewPtrClear(DC_BYTES + 16);
		if (dcBuf)
		{
			dcBuf = (uint8_t *)(((uintptr_t)dcBuf + 15) & ~15UL);
		}
	}
	if (!codeBuf || !ramBuf)
	{
		printf("Out of memory\n");
		getchar();
		return 0;
	}

	switch (cpuType)
	{
	case 1:
	case 2:
		codeBudget = 64 * 64;
		break;
	case 5:
		codeBudget = 2048;
		break;
	default:
		/* 256 byte I-cache: the whole code must fit */
		codeBudget = 256 - WRAPPER_BYTES;
		break;
	}
	vblSync = compact68k;
	runBudget = vblSync ? 600 : 1200;
	repeats = vblSync ? 3 : 7;

	printf("Measuring the VIA clock (5 s)...\n");
	MeasureViaClock();
	DetectDevices();
	BuildTargets();
	if (vblSync)
	{
		CalibrateSpin();
	}
	MeasureT0();

	for (int ki = 0; ki < MAX_K && kList[ki] >= 0 && (ki == 0 || kList[ki]); ki++)
	{
		if (BlockSize(regTarget, kList[ki]) < 1)
		{
			break;
		}
		for (int ti = 0; ti < nTargets; ti++)
		{
			Measure(&targets[ti], ki);
		}
		nK = ki + 1;
		int32_t gap = GapDns(ki);
		printf("k=%d gap %ld ns\n", kList[ki], (long)(gap / 10));
		if (gap >= GAP_LIMIT_DNS)
		{
			break;
		}
	}

	/* Too long with a VBL wait per window */
	if (!vblSync)
	{
		AddScan(ramTarget);
		AddScan(romTarget);
		AddScan(screenTarget);
		printf("Refresh scan...\n");
		for (int k = 0; k < SCAN_K; k++)
		{
			for (int si = 0; si < nScans; si++)
			{
				MeasureScan(&scans[si], k);
			}
		}
	}

	endTicks = ticks();
	printf("\n");
	CheckClock();
	PrintHeader();
	PrintSummary();
	PrintTables();
	PrintScans();
	if (compact68k)
	{
		SETimingSections();
	}
	SaveResults();
	printf("\nSaved to \"%.*s\". Press Return to quit.\n", resultsName[0], resultsName + 1);
	getchar();
	return 0;
}
