/*
 * IWMCheck v2: measures how the IWM reads bits around accesses that raise
 * L6 (Q6H), around a real status read (Q6H then Q7L), and how the data
 * register answers reads close together. 68000 Macs only (Plus, SE, SE FDHD,
 * Classic), run with the IWMCheck v2 test disk in the floppy drive.
 *
 * On tracks 40 to 45 of the test disk, each address field's DE AA is
 * followed by a test pattern, then six sync bytes and the data field:
 *
 *   40 P0: MacRacquetball's two trailers (even and odd sectors)
 *   41 P1: MIDIMAC's trailer, 0 1x16 00 1x8 00 1
 *   42 P2: Illustrator's E7 9F F9 F9 95 A5, 8 times
 *   43 P3: 24 ones, then bits that don't repeat
 *   44 P4: 0 then 001 21 times
 *   45 P6: 11111111 00 1 0^k 1111111, k = 3, 4, 5, 6, 8 by sector mod 5
 *
 * The sampling code finds an address field, waits for its AA, does the
 * access sequence under test and stores the next 8 bytes read. Each section
 * appends its raw samples to the results file as soon as it ends.
 *
 * It only reads the IWM: the Sony driver positions the head and starts the
 * motor for a read of a block on the test track, and calls this program
 * instead of reading the data field (JRdData). The read then fails, and the
 * driver retries, which gives more samples. It never touches Q7H or the
 * mode register.
 */
#include <stdarg.h>
#include <stdio.h>
#include <Devices.h>
#include <Files.h>
#include <Gestalt.h>
#include <Memory.h>
#include <OSUtils.h>

#define VERSION "2"

#define LM_IWM 0x1E0
#define LM_JRDDATA 0x22E
#define LM_ROMBASE 0x2AE
#define LM_TICKS 0x16A
#define LM_DRVQHEAD 0x30A

#define IWM_Q6L 0x1800
#define IWM_Q6H 0x1A00

#define SONY_REFNUM (-5)
#define BAD_DATA_CHECKSUM (-72)

enum
{
	kNibbleBudget = 30000,
	kMaxReads = 60,
	kMaxConfigs = 160,
	kCodeWords = 200,
	kSampleBytes = 14,
	kTextSize = 8192,
	kFirstTrack = 40,
	kPatternTracks = 5,
	kZeroRunTrack = 45,
	kSweepSamples = 60,
	kControlSamples = 100,
	kZeroRunSamples = 500
};

enum
{
	kOpNone,
	kOpRacquetball,
	kOpPulse,
	kOpHigh,
	kOpStatus,
	kOpMovepAfter,
	kOpMovepPoll,
	kOpPair,
	kOpUndriven
};

/* Bytes of a sample */
enum
{
	kTrackByte = 0,
	kSectorByte = 1,
	kExtraBytes = 2,
	kReadBytes = 6
};

typedef struct Config
{
	char label[28];
	short track;
	short op;
	short arg;
	short want;
	short got;
	unsigned short code[kCodeWords];
} Config;

typedef struct Sample
{
	short config;
	unsigned char bytes[kSampleBytes];
} Sample;

/* A drive queue element, which Multiverse.h doesn't define */
typedef struct DriveElement
{
	struct DriveElement *next;
	short type;
	short number;
	short refNum;
	short fsid;
	unsigned short blocks;
} DriveElement;

unsigned short iwm_sr(unsigned long sr);
short iwm_run(const void *code, volatile unsigned char *q6l, volatile unsigned char *q6h,
	unsigned char *out, short *budget);
void iwm_hook(void);
short HookBody(void);

static void Out(const char *format, ...);
static void AddText(const char *s);
static void AddHex(unsigned char b);
static void AddDecimal(long n);
static void SaveText(void);
static Boolean CreateResults(void);
static Boolean DiskWritable(void);
static Boolean AskToRunWithoutSaving(void);
static void Emit(unsigned short w);
static void EmitNops(short clocks);
static void WriteCode(Config *c);
static void AddConfig(short track, short op, short arg, short want, const char *label);
static Config *NextConfig(void);
static long FirstBlock(short track);
static short FindDrive(void);
static void RunTrack(short track);
static void RunSection(const char *name);
static void ClearConfigs(void);

/* Address field track and sector nibbles, the 6-and-2 GCR code */
static const unsigned char kGcr[64] = {
	0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
	0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
	0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
	0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF};

static Config gConfigs[kMaxConfigs];
static short gConfigCount;
static short gConfigBase;
static short gNextConfig;

static Sample *gSamples;
static long gSampleCount;
static long gSampleMax;

static unsigned short *gEmit;

static volatile unsigned char *gQ6L;
static volatile unsigned char *gQ6H;

static short gDrive;
static short gTrack;
static Boolean gTrackDone;
static Boolean gAbort;
static long gHookCalls;
static long gTimeouts;
static long gFaults;
static long gWrongTrack;

/* Set when the user chose to run on a volume that can't be written */
static Boolean gNoSaving;

static char gText[kTextSize];
static long gTextLength;

static const unsigned char kResultsName[] = "\pIWMCheck v2 Results";

static void Out(const char *format, ...)
{
	char line[256];
	va_list args;

	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);

	fputs(line, stdout);
	AddText(line);
}

static void AddText(const char *s)
{
	for (; *s; s++)
	{
		if (gTextLength >= kTextSize)
		{
			SaveText();
		}
		gText[gTextLength++] = (*s == '\n') ? '\r' : *s;
	}
}

static void AddHex(unsigned char b)
{
	static const char kDigits[] = "0123456789ABCDEF";
	char s[3];

	s[0] = kDigits[b >> 4];
	s[1] = kDigits[b & 15];
	s[2] = 0;
	AddText(s);
}

static void AddDecimal(long n)
{
	Str255 s;

	NumToString(n, s);
	s[s[0] + 1] = 0;
	AddText((const char *)s + 1);
}

/* Appends the text so far to the results file, closing it each time */
static void SaveText(void)
{
	short refNum;
	long count = gTextLength;

	gTextLength = 0;
	if (gNoSaving || count == 0)
	{
		return;
	}
	if (FSOpen(kResultsName, 0, &refNum) != noErr)
	{
		return;
	}
	(void)SetFPos(refNum, fsFromLEOF, 0);
	(void)FSWrite(refNum, &count, gText);
	(void)FSClose(refNum);
	(void)FlushVol(NULL, 0);
}

static Boolean CreateResults(void)
{
	if (gNoSaving)
	{
		return true;
	}
	(void)FSDelete(kResultsName, 0);
	return Create(kResultsName, 0, 'ttxt', 'TEXT') == noErr;
}

/* A locked volume can let a file open, and only fail the write */
static Boolean DiskWritable(void)
{
	static const unsigned char name[] = "\pIWMCheck Test";
	short refNum;
	long count = 1;
	char byte = 0;
	OSErr err;

	(void)FSDelete(name, 0);
	if (Create(name, 0, 'ttxt', 'TEXT') != noErr || FSOpen(name, 0, &refNum) != noErr)
	{
		return false;
	}
	err = FSWrite(refNum, &count, &byte);
	(void)FSClose(refNum);
	(void)FSDelete(name, 0);
	(void)FlushVol(NULL, 0);
	return err == noErr;
}

static Boolean AskToRunWithoutSaving(void)
{
	int answer;
	int c;

	printf("!!! THIS DISK CAN'T BE WRITTEN TO !!!\n"
		"The results can't be saved, and if the Mac hangs they are lost.\n"
		"Better to quit now and copy this program to the hard disk.\n\n"
		"Run it anyway? Type Y and Return to run, or just Return\n"
		"to quit: ");
	fflush(stdout);
	answer = getchar();
	/* The Return is still to be read, and would answer the last prompt */
	for (c = answer; c != '\n' && c != '\r' && c != EOF; c = getchar())
	{
	}
	if (answer != 'y' && answer != 'Y')
	{
		return false;
	}
	gNoSaving = true;
	return true;
}

static void Emit(unsigned short w)
{
	*gEmit++ = w;
}

/* NOPs for a multiple of 4 clocks */
static void EmitNops(short clocks)
{
	for (; clocks >= 4; clocks -= 4)
	{
		Emit(0x4E71);
	}
}

/*
 * Writes the sampling code of a configuration. Entered with a4 = Q6L,
 * a0 = Q6H, a1 = the sample (kSampleBytes) and d6 = the nibble budget.
 * It finds D5 AA 96, stores the track and sector nibbles, waits for the AA
 * after the checksum (the checksum itself for kOpRacquetball), does the
 * access sequence, reads 8 bytes into the sample and stores what the
 * sequence read. It returns 0 in d0, or -1 on a timeout or when the budget
 * runs out. Clocks are CPU clocks; the access of `tst.b -(an)` comes 2
 * clocks later than that of `tst.b (an)`, which gives the 2-clock steps.
 */
static void WriteCode(Config *c)
{
	unsigned short *calls[9];
	unsigned short *timeoutBranches[8];
	unsigned short *top;
	unsigned short *timeout;
	unsigned short *get;
	unsigned short *loop;
	short callCount = 0;
	short gets;
	short i;

	gEmit = c->code;
	Emit(0x4DE9); /* lea 6(a1),a6: the bytes read */
	Emit(kReadBytes);
	Emit(0x45E8); /* lea 1(a0),a2: Q6H for -(a2) */
	Emit(0x0001);
	Emit(0x47EC); /* lea 1(a4),a3: Q6L for -(a3) */
	Emit(0x0001);
	Emit(0x4BEC); /* lea $400(a4),a5: Q7L */
	Emit(0x0400);
	if (c->op == kOpHigh && c->arg == 4)
	{
		Emit(0x2448); /* movea.l a0,a2 */
		Emit(0x264C); /* movea.l a4,a3 */
	}
	if (c->op == kOpUndriven)
	{
		Emit(0x45EC); /* lea -$1600(a4),a2: CA0H */
		Emit(0xEA00);
	}

	top = gEmit;
	gets = (c->op == kOpRacquetball) ? 7 : 9;
	for (i = 0; i < gets; i++)
	{
		Emit(0x6100); /* bsr.w get */
		calls[callCount++] = gEmit++;
		if (i < 3)
		{
			static const unsigned char kMark[3] = {0xD5, 0xAA, 0x96};

			Emit(0x0C01); /* cmp.b #mark,d1 */
			Emit(kMark[i]);
			*gEmit = 0x6600 | (unsigned char)((top - (gEmit + 1)) * 2); /* bne.s top */
			gEmit++;
		}
		if (i == 3)
		{
			Emit(0x1281); /* move.b d1,(a1) */
		}
		if (i == 4)
		{
			Emit(0x1341); /* move.b d1,1(a1) */
			Emit(kSectorByte);
		}
	}

	/* The anchor: the poll that sees the byte complete */
	if (c->op == kOpMovepPoll)
	{
		Emit(0x054C); /* 1: movep.l -6(a4),d2 */
		Emit(0xFFFA);
		Emit(0x4A82); /* tst.l d2 */
		Emit(0x6AF8); /* bpl.s 1b */
	}
	else
	{
		Emit(0x1214); /* 1: move.b (a4),d1 */
		Emit(0x6AFC); /* bpl.s 1b */
	}

	switch (c->op)
	{
		case kOpRacquetball:
			Emit(0x4E71); /* nop */
			Emit(0x4A10); /* tst.b (a0): Q6H */
			Emit(0x4A14); /* tst.b (a4): Q6L */
			break;
		case kOpPulse:
			EmitNops(c->arg);
			Emit((c->arg & 2) ? 0x4A22 : 0x4A10); /* tst.b -(a2) or (a0): Q6H */
			Emit(0x4A14); /* tst.b (a4): Q6L, 8 clocks later */
			break;
		case kOpHigh:
			if (c->arg == 4)
			{
				Emit(0xB70A); /* cmpm.b (a2)+,(a3)+: Q6H, Q6L 4 clocks later */
				break;
			}
			Emit(0x4A10); /* tst.b (a0): Q6H */
			EmitNops(c->arg - 8);
			Emit((c->arg & 2) ? 0x4A23 : 0x4A14); /* tst.b -(a3) or (a4): Q6L */
			break;
		case kOpStatus:
			EmitNops(c->arg);
			Emit((c->arg & 2) ? 0x4A22 : 0x4A10); /* tst.b -(a2) or (a0): Q6H */
			Emit(0x1415); /* move.b (a5),d2: Q7L, the status */
			Emit(0x4A14); /* tst.b (a4): Q6L */
			break;
		case kOpMovepAfter:
			Emit(0x054C); /* movep.l -6(a4),d2: Q6L 4 times, 4 clocks apart */
			Emit(0xFFFA);
			break;
		case kOpPair:
			Emit(0x1414); /* move.b (a4),d2 */
			EmitNops(c->arg - 8);
			Emit((c->arg & 2) ? 0x1623 : 0x1614); /* move.b -(a3) or (a4),d3 */
			break;
		case kOpUndriven:
			Emit(0x1410); /* move.b (a0),d2: Q6H */
			Emit(0x1615); /* move.b (a5),d3: Q7L, the status */
			Emit(0x1812); /* move.b (a2),d4: CA0H */
			Emit(0x4A2C); /* tst.b -$1800(a4): CA0L, back to the read register */
			Emit(0xE800);
			Emit(0x4A14); /* tst.b (a4): Q6L */
			break;
	}

	for (i = 0; i < 8; i++)
	{
		Emit(0x3A3C); /* move.w #2000,d5 */
		Emit(2000);
		loop = gEmit;
		Emit(0x1214); /* 1: move.b (a4),d1 */
		Emit(0x5BCD); /* dbmi d5,1b */
		*gEmit = (unsigned short)((loop - gEmit) * 2);
		gEmit++;
		Emit(0x4A01); /* tst.b d1 */
		Emit(0x6A00); /* bpl.w timeout */
		timeoutBranches[i] = gEmit++;
		Emit(0x1CC1); /* move.b d1,(a6)+ */
	}

	switch (c->op)
	{
		case kOpStatus:
			Emit(0x1342); /* move.b d2,2(a1) */
			Emit(kExtraBytes);
			break;
		case kOpMovepAfter:
		case kOpMovepPoll:
			Emit(0x2342); /* move.l d2,2(a1) */
			Emit(kExtraBytes);
			break;
		case kOpPair:
			Emit(0x1342); /* move.b d2,2(a1) */
			Emit(kExtraBytes);
			Emit(0x1343); /* move.b d3,3(a1) */
			Emit(kExtraBytes + 1);
			break;
		case kOpUndriven:
			Emit(0x1342); /* move.b d2,2(a1) */
			Emit(kExtraBytes);
			Emit(0x1343); /* move.b d3,3(a1) */
			Emit(kExtraBytes + 1);
			Emit(0x1344); /* move.b d4,4(a1) */
			Emit(kExtraBytes + 2);
			break;
	}
	Emit(0x7000); /* moveq #0,d0 */
	Emit(0x4E75); /* rts */

	timeout = gEmit;
	Emit(0x70FF); /* moveq #-1,d0 */
	Emit(0x4E75); /* rts */

	get = gEmit;
	Emit(0x5346); /* get: subq.w #1,d6 */
	Emit(0x6B06); /* bmi.s 2f */
	Emit(0x1214); /* 1: move.b (a4),d1 */
	Emit(0x6AFC); /* bpl.s 1b */
	Emit(0x4E75); /* rts */
	Emit(0x588F); /* 2: addq.l #4,sp */
	Emit(0x70FF); /* moveq #-1,d0 */
	Emit(0x4E75); /* rts */

	for (i = 0; i < callCount; i++)
	{
		*calls[i] = (unsigned short)((get - calls[i]) * 2);
	}
	for (i = 0; i < 8; i++)
	{
		*timeoutBranches[i] = (unsigned short)((timeout - timeoutBranches[i]) * 2);
	}
}

static void AddConfig(short track, short op, short arg, short want, const char *label)
{
	Config *c = &gConfigs[gConfigCount++];
	short i;

	for (i = 0; label[i] && i < (short)sizeof(c->label) - 1; i++)
	{
		c->label[i] = label[i];
	}
	c->label[i] = 0;
	c->track = track;
	c->op = op;
	c->arg = arg;
	c->want = want;
	c->got = 0;
	WriteCode(c);
}

static void ClearConfigs(void)
{
	gConfigBase += gConfigCount;
	gConfigCount = 0;
	gNextConfig = 0;
	gSampleCount = 0;
}

/* The next configuration on this track that needs samples, in turn, or NULL */
static Config *NextConfig(void)
{
	short i;

	for (i = 0; i < gConfigCount; i++)
	{
		Config *c = &gConfigs[gNextConfig];

		gNextConfig = (gNextConfig + 1) % gConfigCount;
		if (c->track == gTrack && c->got < c->want)
		{
			return c;
		}
	}
	return NULL;
}

/* Called by the Sony driver in place of reading a data field */
short HookBody(void)
{
	short budget = kNibbleBudget;
	unsigned short sr;

	gHookCalls++;
	if (gTrackDone || gAbort)
	{
		return BAD_DATA_CHECKSUM;
	}
	sr = iwm_sr(0x2700);
	for (;;)
	{
		Config *c = NextConfig();
		Sample *s;
		short result;
		short i;

		if (c == NULL || gSampleCount >= gSampleMax)
		{
			gTrackDone = true;
			break;
		}
		s = &gSamples[gSampleCount];
		for (i = 0; i < kSampleBytes; i++)
		{
			s->bytes[i] = 0;
		}
		result = iwm_run(c->code, gQ6L, gQ6H, s->bytes, &budget);
		if (result == -2)
		{
			gFaults++;
			gAbort = true;
			break;
		}
		if (result != 0)
		{
			gTimeouts++;
			break;
		}
		if (s->bytes[kTrackByte] != kGcr[gTrack & 63])
		{
			gWrongTrack++;
			break;
		}
		s->config = c - gConfigs;
		c->got++;
		gSampleCount++;
	}
	(void)iwm_sr(sr);
	return BAD_DATA_CHECKSUM;
}

/* 400K disk: 12, 11, 10, 9 and 8 sectors per track, 16 tracks each */
static long FirstBlock(short track)
{
	long block = 0;
	short t;

	for (t = 0; t < track; t++)
	{
		block += 12 - t / 16;
	}
	return block;
}

/* The first floppy drive with a disk in it */
static short FindDrive(void)
{
	DriveElement *q;

	for (q = *(DriveElement **)LM_DRVQHEAD; q; q = q->next)
	{
		/* Flags before the element: byte 1 is "disk in place", 8 for a hard disk */
		signed char inPlace = ((signed char *)q)[-3];

		if (q->refNum == SONY_REFNUM && inPlace > 0 && inPlace < 8)
		{
			return q->number;
		}
	}
	return 0;
}

static void RunTrack(short track)
{
	static unsigned char buffer[512];
	void *saved = *(void **)LM_JRDDATA;
	long reads = 0;
	short missed = 0;

	gTrack = track;
	gTrackDone = false;
	while (!gTrackDone && !gAbort && reads < kMaxReads && missed < 5)
	{
		ParamBlockRec pb;
		long calls = gHookCalls;
		char *p = (char *)&pb;
		short i;

		for (i = 0; i < (short)sizeof(pb); i++)
		{
			p[i] = 0;
		}
		pb.ioParam.ioRefNum = SONY_REFNUM;
		pb.ioParam.ioVRefNum = gDrive;
		pb.ioParam.ioBuffer = (Ptr)buffer;
		pb.ioParam.ioReqCount = sizeof(buffer);
		pb.ioParam.ioPosMode = fsFromStart;
		pb.ioParam.ioPosOffset = (FirstBlock(track) + (reads & 3)) * 512L;

		*(void **)LM_JRDDATA = (void *)iwm_hook;
		(void)PBReadSync(&pb);
		*(void **)LM_JRDDATA = saved;

		reads++;
		missed = (gHookCalls == calls) ? missed + 1 : 0;
	}
}

/* Runs the configurations added, track by track, and saves their samples */
static void RunSection(const char *name)
{
	long start = *(volatile long *)LM_TICKS;
	long timeouts = gTimeouts;
	long wrong = gWrongTrack;
	long i;
	short t;

	printf("%s: ", name);
	fflush(stdout);
	for (t = kFirstTrack; t <= kZeroRunTrack && !gAbort; t++)
	{
		for (i = 0; i < gConfigCount; i++)
		{
			if (gConfigs[i].track == t)
			{
				RunTrack(t);
				break;
			}
		}
	}
	Out("%ld samples, %ld timeouts, %ld wrong track, %ld s\n", gSampleCount, gTimeouts - timeouts,
		gWrongTrack - wrong, (*(volatile long *)LM_TICKS - start) / 60);

	AddText("# section ");
	AddText(name);
	AddText("\n");
	for (i = 0; i < gConfigCount; i++)
	{
		Config *c = &gConfigs[i];

		AddText("# c");
		AddDecimal(gConfigBase + i);
		AddText(" t");
		AddDecimal(c->track);
		AddText(" op");
		AddDecimal(c->op);
		AddText(" arg");
		AddDecimal(c->arg);
		AddText(" n");
		AddDecimal(c->got);
		AddText(" ");
		AddText(c->label);
		AddText("\n");
	}
	for (i = 0; i < gSampleCount; i++)
	{
		Sample *s = &gSamples[i];
		short k;

		AddDecimal(gConfigBase + s->config);
		for (k = 0; k < kSampleBytes; k++)
		{
			if (k == kTrackByte || k == kSectorByte || k == kExtraBytes || k == kReadBytes)
			{
				AddText(" ");
			}
			AddHex(s->bytes[k]);
		}
		AddText("\n");
	}
	SaveText();
	ClearConfigs();
}

int main(void)
{
	static const short kPairs[] = {8, 10, 12, 14, 16, 18, 20};
	char label[28];
	long machine = 0;
	long cpu = 0;
	const unsigned char *rom = *(const unsigned char **)LM_ROMBASE;
	long start;
	short t;
	short n;

	if (!DiskWritable() && !AskToRunWithoutSaving())
	{
		return 0;
	}
	if (!CreateResults())
	{
		printf("Could not create the results file\n");
		gNoSaving = true;
	}

	(void)Gestalt('mach', &machine);
	(void)Gestalt('proc', &cpu);
	Out("IWMCheck v%s\nGestalt machine %ld, processor %ld\n", VERSION, machine, cpu);
	Out("ROM checksum %08lX, version %04X\n", *(const unsigned long *)rom,
		*(const unsigned short *)(rom + 8));
	Out("Sample: config track sector extra[4] bytes[8]\n");

	/* 512Ke, Plus, SE (and SE FDHD), Classic */
	if (cpu != 1 || (machine != 3 && machine != 4 && machine != 5 && machine != 17))
	{
		Out("Not a Plus, SE or Classic: nothing was tried.\n");
		goto done;
	}

	gDrive = FindDrive();
	if (gDrive == 0)
	{
		Out("No floppy disk found. Put the IWMCheck v2 test disk in the floppy drive\n"
			"and run this again.\n");
		goto done;
	}
	Out("Reading the disk in drive %d\n", gDrive);

	gQ6L = *(volatile unsigned char **)LM_IWM + IWM_Q6L;
	gQ6H = *(volatile unsigned char **)LM_IWM + IWM_Q6H;

	gSampleMax = (long)kMaxConfigs * kSweepSamples;
	gSamples = (Sample *)NewPtr(gSampleMax * sizeof(Sample));
	if (gSamples == NULL)
	{
		Out("Not enough memory\n");
		goto done;
	}
	SaveText();

	printf("Running: a few minutes. Don't touch the mouse or keyboard.\n");
	start = *(volatile long *)LM_TICKS;

	/* 1. When L6 rises: an 8-clock Q6H pulse 0 to 48 clocks after the poll that saw AA */
	for (t = kFirstTrack; t < kFirstTrack + kPatternTracks; t++)
	{
		AddConfig(t, kOpNone, 0, kControlSamples, "none");
		for (n = 0; n <= 48; n += 2)
		{
			snprintf(label, sizeof(label), "pulse at %d", n);
			AddConfig(t, kOpPulse, n, kSweepSamples, label);
		}
	}
	AddConfig(kFirstTrack, kOpRacquetball, 0, kControlSamples, "MacRacquetball (v1)");
	RunSection("pulse start");

	/* 2. How long L6 stays high: 4, 8, then 10 to 64 clocks */
	for (t = kFirstTrack; t < kFirstTrack + kPatternTracks && !gAbort; t++)
	{
		AddConfig(t, kOpHigh, 4, kSweepSamples, "high 4");
		for (n = 8; n <= 64; n += 2)
		{
			snprintf(label, sizeof(label), "high %d", n);
			AddConfig(t, kOpHigh, n, kSweepSamples, label);
		}
	}
	if (!gAbort)
	{
		RunSection("L6 high time");
	}

	/* 3. A real status read: Q6H, Q7L 8 clocks later, Q6L 8 clocks after that */
	for (t = kFirstTrack; t < kFirstTrack + kPatternTracks && !gAbort; t++)
	{
		for (n = 0; n <= 16; n += 4)
		{
			snprintf(label, sizeof(label), "status at %d", n);
			AddConfig(t, kOpStatus, n, kSweepSamples, label);
		}
	}
	if (!gAbort)
	{
		RunSection("status read");
	}

	/* 4. Data register reads close together, and reads where the IWM doesn't drive the bus */
	if (!gAbort)
	{
		AddConfig(kFirstTrack, kOpMovepAfter, 0, kControlSamples, "movep after poll");
		AddConfig(kFirstTrack, kOpMovepPoll, 0, kControlSamples, "movep as poll");
		for (n = 0; n < (short)(sizeof(kPairs) / sizeof(kPairs[0])); n++)
		{
			snprintf(label, sizeof(label), "pair %d apart", kPairs[n]);
			AddConfig(kFirstTrack, kOpPair, kPairs[n], kControlSamples, label);
		}
		AddConfig(kFirstTrack, kOpUndriven, 0, kControlSamples, "Q6H Q7L CA0H");
		RunSection("data register");
	}

	/* 5. Zero runs, read with nothing else */
	if (!gAbort)
	{
		AddConfig(kZeroRunTrack, kOpNone, 0, kZeroRunSamples, "zero runs");
		RunSection("zero runs");
	}

	Out("%ld driver calls, %ld timeouts, %ld wrong track, %ld bus errors, %ld s\n", gHookCalls,
		gTimeouts, gWrongTrack, gFaults, (*(volatile long *)LM_TICKS - start) / 60);
	if (gHookCalls == 0)
	{
		Out("The driver never called JRdData: is it the IWMCheck v2 test disk?\n");
	}

done:
	SaveText();
	printf(gNoSaving ? "\nNot saved. Press Return to quit.\n"
			: "\nSaved to \"IWMCheck v2 Results\". Press Return to quit.\n");
	getchar();
	return 0;
}
