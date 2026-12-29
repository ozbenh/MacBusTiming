// IWMCheck v3: measures how the IWM reads the bits from the disk around
// accesses that raise L6 (Q6H), around a real status read, and what its
// status register's sense bit shows of the drive's read data (RD). It also
// times the disk's revolutions with VIA timer 2. 68000 Macs only (Plus, SE,
// SE FDHD, Classic), with the IWMCheck v3 test disk (IWMCheck3.moof) in the
// floppy drive.
//
// On tracks 32 to 46 of the test disk, each address field's DE AA is
// followed by a test pattern, then six sync bytes and the data field
// (iwmcheck3_disk.py). Tracks 40 to 45 are those of the v2 disk.
//
//   32-37 1x6 0^k 1x80, k = 2, 3, 4, 5, 6, 8
//   38    1x120
//   39    01 x48
//   40-45 as v2: 40 MacRacquetball, 41 MIDIMAC, 42 Illustrator, 43 24 ones
//         then bits that don't repeat, 44 0 then 001 x21, 45 short zero runs
//   46    1x8 00 1 0^k 1x16, k = 10 12 14 16 20 24 32 40 48 64 by sector
//
// The sampling code finds an address field, stores its track and sector,
// then waits for the AA after DE (the anchor): it reads Q6L with movep.l,
// four reads 4 clocks apart, until any of them has D7 set, and keeps the
// four bytes. After a delay it does the accesses under test and stores the
// next 8 bytes read. The delay is made of shifts, which take 8 + 2n clocks
// with a single RAM access, so the accesses move in 2-clock steps.
//
// Sections, in this order:
//
//   E  L6 pulses of 4 clocks (cmpm.b: Q6H, Q6L), 8 (cmpm.l: Q6H twice, Q6L
//      twice, word reads) and 16 (tst.b, addq, tst.b), delays 8 to 22, on
//      all ones: the time after L6 falls when a transition is missed
//   D  the same pulses moved across gaps of k zeros, to after the gap
//   C  a real status read (Q6H, Q7L, Q6L) and a plain pulse (Q6H, Q6H, Q6L)
//      with the same timing, taken in turn
//   F  Q6H, then 12 reads of Q7L (three movep.l), Q6L: the status sense
//      bit, which follows RD as the Sony driver leaves RDDATA selected
//   G  the time of 3 turns, between passes of one address field
//   H  zero runs of 10 to 64 cells, read with nothing else
//   v2 the anchor of v2's "movep as poll", and Q6H Q7L CA0H
//
// It only reads the IWM: the Sony driver positions the head and starts the
// motor for a read of a block on the test track, and calls this program
// instead of reading the data field (JRdData). The read then fails, and the
// driver retries, which gives more samples. It never touches Q7H or the
// mode register. Bus errors are caught around every hardware access.
//
// Interrupts are masked while it samples. It borrows VIA timer 2 from the
// Time Manager for that time, and gives it back with the count it had, less
// the time used. The real time of each section comes from the clock chip.

#include <Devices.h>
#include <Dialogs.h>
#include <Events.h>
#include <Files.h>
#include <Fonts.h>
#include <Gestalt.h>
#include <Memory.h>
#include <Menus.h>
#include <OSUtils.h>
#include <Quickdraw.h>
#include <TextEdit.h>
#include <TextUtils.h>
#include <Windows.h>

#define kVersion "3"

enum
{
	kLMVIA = 0x1D4,
	kLMIWM = 0x1E0,
	kLMJRdData = 0x22E,
	kLMROMBase = 0x2AE,
	kLMDrvQHead = 0x30A
};

enum
{
	kIWMQ6L = 0x1800,
	kIWMQ6H = 0x1A00
};

enum
{
	kViaT2CL = 0x1000,
	kViaT2CH = 0x1200,
	kViaACR = 0x1600,
	kViaIFR = 0x1A00,
	kViaIER = 0x1C00,
	kViaT2Bit = 0x20
};

enum
{
	kSonyRefNum = -5,
	kBadDataChecksum = -72
};

enum
{
	kNibbleBudget = 30000,
	kMaxConfigs = 300,
	kMaxSamples = 5000,
	kCodeWords = 200,
	kTextSize = 16384,
	kAnchorLoops = 1000,
	kRunLimit = 690,
	kRevs = 3,
	kRevHooks = 4,
	kRevNibbles = 40000,
	kMaxRevRecords = 32
};

// Samples per configuration
enum
{
	kESamples = 100,
	kDSamples = 14,
	kCSamples = 150,
	kFSamples = 30,
	kHSamples = 300,
	kV2Samples = 100,
	kControlSamples = 50
};

enum
{
	kOpNone,
	kOpPulse,
	kOpStatus,
	kOpPlain,
	kOpScope,
	kOpUndriven,
	kOpV2Poll
};

// Bytes of a sample
enum
{
	kTrackByte = 0,
	kSectorByte = 1,
	kAnchorByte = 2,
	kExtraByte = 6,
	kReadByte = 18,
	kSampleBytes = 26
};

enum
{
	kScreenLines = 24,
	kLineChars = 80,
	kFontMonaco = 4
};

typedef struct Config
{
	char			label[32];
	short			track;
	short			op;
	short			delay;
	short			width;
	short			want;
	short			got;
	unsigned short	code[kCodeWords];
} Config;

typedef struct Sample
{
	short			config;
	unsigned char	bytes[kSampleBytes];
} Sample;

typedef struct RevRecord
{
	short			track;
	short			sector;
	unsigned long	time[kRevs + 1];
	long			nibbles[kRevs + 1];
} RevRecord;

typedef struct RevTrack
{
	short	track;
	long	bits;
} RevTrack;

// A drive queue element, which Multiverse.h doesn't define
typedef struct DriveElement
{
	struct DriveElement	*next;
	short				type;
	short				number;
	short				refNum;
	short				fsid;
	unsigned short		blocks;
} DriveElement;

void			IwmHook(void);
short			IwmRun(Ptr code, volatile unsigned char *q6l, volatile unsigned char *q6h,
					unsigned char *out, short *budget);
long			CallGuarded(long (*function)(void));
unsigned short	SetSR(unsigned short sr);
short			HookBody(void);

static void		InitScreen(void);
static void		DrawScreen(void);
static void		ScreenText(const char *s);
static void		PumpEvents(void);
static char		WaitForKey(void);
static void		AddChar(char c);
static void		AddText(const char *s);
static void		AddHex(unsigned char b);
static void		FormatDecimal(char *s, long n);
static void		AddDecimal(long n);
static void		AddFraction(unsigned long n, unsigned long d, short digits);
static void		Say(const char *s);
static void		SayDecimal(long n);
static void		WriteText(void);
static void		SaveText(void);
static Boolean	CreateResults(void);
static Boolean	DiskWritable(void);
static Boolean	AskToRunWithoutSaving(void);
static unsigned long	Now(void);
static void		Emit(unsigned short w);
static unsigned short	*EmitGet(void);
static void		EmitAddressField(short gets, unsigned short **calls);
static void		WriteCode(Config *c);
static void		WriteAddressCode(unsigned short *code);
static void		CopyText(char *to, const char *from, short size);
static void		AppendText(char *to, const char *from, short size);
static void		AppendNumber(char *to, long n, short size);
static void		AddConfig(short track, short op, short delay, short width, short want, const char *what);
static Config	*NextConfig(void);
static unsigned short	ReadTimer2(void);
static unsigned long	Elapse(long nibbles);
static long		BorrowTimer(void);
static long		ReturnTimer(void);
static long		SampleTrack(void);
static long		TimeRevolutions(void);
static long		FirstBlock(short track);
static short	FindDrive(void);
static void		RunTrack(short track);
static void		StartSection(void);
static void		LimitSection(unsigned long seconds);
static void		EndSection(const char *name, long samples, long timeouts, long wrong, long calls);
static void		RunSection(const char *name);
static void		RunRevolutions(void);
static void		ClearConfigs(void);
static Boolean	TimeLeft(const char *name);

// Address field track and sector nibbles, the 6-and-2 GCR code
static const unsigned char kGcr[64] =
{
	0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
	0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
	0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
	0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF
};

// Tracks timed in section G, with their bit counts on the test disk (printed by iwmcheck3_disk.py)
static const RevTrack kRevTracks[] =
{
	{8, 73440}, {24, 67320}, {47, 61200}, {56, 55080}, {72, 48960}
};

static const short kGapTracks[] = {32, 33, 34, 35, 36, 37};
static const short kGapZeros[] = {2, 3, 4, 5, 6, 8};
static const short kWidths[] = {4, 8, 16};

static Config			*gConfigs;
static short			gConfigCount;
static short			gConfigBase;
static short			gNextConfig;

static Sample			*gSamples;
static long				gSampleCount;

static unsigned short	*gEmit;

static volatile unsigned char	*gQ6L;
static volatile unsigned char	*gQ6H;
static volatile unsigned char	*gVia;

static short			gDrive;
static short			gTrack;
static Boolean			gTrackDone;
static Boolean			gAbort;
static Boolean			gCut;
static long				gHookCalls;
static long				gTimeouts;
static long				gFaults;
static long				gWrongTrack;

// VIA timer 2, while it is borrowed
static Boolean			gTimerUsable;
static Boolean			gTimerBorrowed;
static unsigned char	gViaIER;
static Boolean			gT2Pending;
static unsigned short	gT2Count;
static unsigned short	gTimerLast;
static unsigned long	gBorrowed;

// The current section
static unsigned long	gSectionStart;
static unsigned long	gSectionLimit;
static unsigned long	gSectionMasked;
static long				gSectionTimeouts;
static long				gSectionWrong;
static long				gSectionCalls;
static unsigned long	gRunStart;
static unsigned long	gRunMasked;

// Section G
static Boolean			gTimingRevs;
static unsigned short	gAddressCode[64];
static RevRecord		gRevs[kMaxRevRecords];
static short			gRevCount;
static short			gRevTrackCount;

// Set when the user chose to run on a volume that can't be written
static Boolean			gNoSaving;

static char				gText[kTextSize];
static long				gTextLength;
static Str255			gResultsName;
static short			gResultsRef;

static WindowPtr		gWindow;
static char				gLines[kScreenLines][kLineChars + 1];
static short			gLine;
static short			gColumn;

static void InitScreen(void)
{
	Rect	bounds;

	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(NULL);
	InitCursor();
	FlushEvents(everyEvent, 0);

	bounds = qd.screenBits.bounds;
	bounds.top += 40;
	bounds.left += 8;
	bounds.right -= 8;
	bounds.bottom -= 8;
	gWindow = NewWindow(NULL, &bounds, (ConstStringPtr)"\pIWMCheck v3", true, documentProc, (WindowPtr)-1, false, 0);
	SetPort(gWindow);
	TextFont(kFontMonaco);
	TextSize(9);
}

static void DrawScreen(void)
{
	short	i;

	SetPort(gWindow);
	EraseRect(&gWindow->portRect);
	for (i = 0; i <= gLine && i < kScreenLines; i++)
	{
		short	length = 0;

		while (gLines[i][length])
			length++;
		MoveTo(6, 13 + i * 11);
		DrawText(gLines[i], 0, length);
	}
}

// Shows text in the window, scrolling it up when it is full
static void ScreenText(const char *s)
{
	Boolean	newLine = false;

	for (; *s; s++)
	{
		if (*s == '\n')
		{
			newLine = true;
			gColumn = 0;
			if (gLine == kScreenLines - 1)
			{
				BlockMoveData(gLines[1], gLines[0], (kScreenLines - 1) * (kLineChars + 1));
				gLines[gLine][0] = 0;
			}
			else
			{
				gLine++;
			}
			continue;
		}
		if (gColumn < kLineChars)
		{
			gLines[gLine][gColumn++] = *s;
			gLines[gLine][gColumn] = 0;
		}
	}
	if (newLine)
	{
		DrawScreen();
	}
}

// Redraws the window when asked to, without waiting
static void PumpEvents(void)
{
	EventRecord	event;

	while (GetNextEvent(updateMask, &event))
	{
		if (event.what == updateEvt && (WindowPtr)event.message == gWindow)
		{
			BeginUpdate(gWindow);
			DrawScreen();
			EndUpdate(gWindow);
		}
	}
}

// Waits for a key, or a click (returned as a Return)
static char WaitForKey(void)
{
	EventRecord	event;

	DrawScreen();
	FlushEvents(keyDownMask | autoKeyMask | mDownMask, 0);
	for (;;)
	{
		SystemTask();
		if (!GetNextEvent(everyEvent, &event))
		{
			continue;
		}
		if (event.what == updateEvt && (WindowPtr)event.message == gWindow)
		{
			BeginUpdate(gWindow);
			DrawScreen();
			EndUpdate(gWindow);
		}
		else if (event.what == keyDown)
		{
			return event.message & charCodeMask;
		}
		else if (event.what == mouseDown)
		{
			return '\r';
		}
	}
}

static void AddChar(char c)
{
	if (gTextLength >= kTextSize)
	{
		WriteText();
	}
	gText[gTextLength++] = c;
}

static void AddText(const char *s)
{
	for (; *s; s++)
	{
		AddChar((*s == '\n') ? '\r' : *s);
	}
}

static void AddHex(unsigned char b)
{
	static const char	kDigits[] = "0123456789ABCDEF";

	AddChar(kDigits[b >> 4]);
	AddChar(kDigits[b & 15]);
}

// Writes n in decimal, ending with a 0. Small numbers by subtraction, which
// is much faster than NumToString and 32-bit divisions on the 68000.
static void FormatDecimal(char *s, long n)
{
	static const long	kPowers[] = {10000, 1000, 100, 10, 1};
	Str255				p;
	short				length = 0;
	short				i;

	if (n < 0 || n >= 100000)
	{
		NumToString(n, p);
		BlockMoveData(p + 1, s, p[0]);
		s[p[0]] = 0;
		return;
	}
	for (i = 0; i < 5; i++)
	{
		char	digit = '0';

		while (n >= kPowers[i])
		{
			n -= kPowers[i];
			digit++;
		}
		if (digit != '0' || length > 0 || i == 4)
		{
			s[length++] = digit;
		}
	}
	s[length] = 0;
}

static void AddDecimal(long n)
{
	char	s[16];

	FormatDecimal(s, n);
	AddText(s);
}

// n / d with this many decimals, n * 10 not above 2^32
static void AddFraction(unsigned long n, unsigned long d, short digits)
{
	char	s[2];

	AddDecimal(n / d);
	if (digits > 0)
	{
		AddText(".");
	}
	s[1] = 0;
	for (n %= d; digits > 0; digits--)
	{
		n *= 10;
		s[0] = '0' + n / d;
		n %= d;
		AddText(s);
	}
}

// To the window and the results
static void Say(const char *s)
{
	ScreenText(s);
	AddText(s);
}

static void SayDecimal(long n)
{
	char	s[16];

	FormatDecimal(s, n);
	Say(s);
}

// Appends the text so far to the results file, opening it if needed
static void WriteText(void)
{
	long	count = gTextLength;

	gTextLength = 0;
	if (gNoSaving || count == 0)
	{
		return;
	}
	if (gResultsRef == 0)
	{
		if (FSOpen(gResultsName, 0, &gResultsRef) != noErr)
		{
			gResultsRef = 0;
			return;
		}
		(void)SetFPos(gResultsRef, fsFromLEOF, 0);
	}
	(void)FSWrite(gResultsRef, &count, gText);
}

// Writes the text so far and closes the file, so that it is kept if the Mac hangs later
static void SaveText(void)
{
	WriteText();
	if (gResultsRef != 0)
	{
		(void)FSClose(gResultsRef);
		gResultsRef = 0;
		(void)FlushVol(NULL, 0);
	}
}

// "IWMCheck v3 Results N", with the first N not used yet
static Boolean CreateResults(void)
{
	static const char	kName[] = "IWMCheck v3 Results ";
	FInfo				info;
	short				n;

	if (gNoSaving)
	{
		return true;
	}
	for (n = 1; n < 1000; n++)
	{
		Str255	number;
		short	i;

		for (i = 0; kName[i]; i++)
		{
			gResultsName[i + 1] = kName[i];
		}
		NumToString(n, number);
		BlockMoveData(number + 1, gResultsName + i + 1, number[0]);
		gResultsName[0] = i + number[0];
		if (GetFInfo(gResultsName, 0, &info) == fnfErr)
		{
			return Create(gResultsName, 0, 'ttxt', 'TEXT') == noErr;
		}
	}
	return false;
}

// A locked volume can let a file open, and only fail the write
static Boolean DiskWritable(void)
{
	static const unsigned char	kName[] = "\pIWMCheck Test";
	short						refNum;
	long						count = 1;
	char						byte = 0;
	OSErr						err;

	(void)FSDelete(kName, 0);
	if (Create(kName, 0, 'ttxt', 'TEXT') != noErr || FSOpen(kName, 0, &refNum) != noErr)
	{
		return false;
	}
	err = FSWrite(refNum, &count, &byte);
	(void)FSClose(refNum);
	(void)FSDelete(kName, 0);
	(void)FlushVol(NULL, 0);
	return err == noErr;
}

static Boolean AskToRunWithoutSaving(void)
{
	char	answer;

	ScreenText("!!! THIS DISK CAN'T BE WRITTEN TO !!!\n"
		"The results can't be saved, and if the Mac hangs they are lost.\n"
		"Better to quit now and copy this program to the hard disk.\n\n"
		"Run it anyway? Press Y to run, any other key to quit.\n");
	answer = WaitForKey();
	if (answer != 'y' && answer != 'Y')
	{
		return false;
	}
	gNoSaving = true;
	return true;
}

// Seconds from the clock chip, which runs with interrupts masked too
static unsigned long Now(void)
{
	unsigned long	seconds = 0;

	(void)ReadDateTime(&seconds);
	return seconds;
}

static void Emit(unsigned short w)
{
	*gEmit++ = w;
}

// The next byte in d1, or -1 from the code that called it, when the budget
// runs out or no byte comes. Returns its address.
static unsigned short *EmitGet(void)
{
	unsigned short	*get = gEmit;

	Emit(0x5346);	// get: subq.w #1,d6
	Emit(0x6B0E);	// bmi.s 2f
	Emit(0x303C);	// move.w #2000,d0
	Emit(2000);
	Emit(0x1214);	// 1: move.b (a4),d1
	Emit(0x5BC8);	// dbmi d0,1b
	Emit(0xFFFC);
	Emit(0x6A02);	// bpl.s 2f
	Emit(0x4E75);	// rts
	Emit(0x588F);	// 2: addq.l #4,sp
	Emit(0x70FF);	// moveq #-1,d0
	Emit(0x4E75);	// rts
	return get;
}

// Finds D5 AA 96, stores the track and sector nibbles, and reads up to this
// many bytes of the address field. The calls to get are left to fill in.
static void EmitAddressField(short gets, unsigned short **calls)
{
	static const unsigned char	kMark[3] = {0xD5, 0xAA, 0x96};
	unsigned short				*top = gEmit;
	short						i;

	for (i = 0; i < gets; i++)
	{
		Emit(0x6100);	// bsr.w get
		calls[i] = gEmit++;
		if (i < 3)
		{
			Emit(0x0C01);	// cmp.b #mark,d1
			Emit(kMark[i]);
			*gEmit = 0x6600 | (unsigned char)((top - (gEmit + 1)) * 2);	// bne.s top
			gEmit++;
		}
		if (i == 3)
		{
			Emit(0x1281);	// move.b d1,(a1)
		}
		if (i == 4)
		{
			Emit(0x1341);	// move.b d1,kSectorByte(a1)
			Emit(kSectorByte);
		}
	}
}

// Writes the sampling code of a configuration. Entered with a4 = Q6L,
// a0 = Q6H, a1 = the sample and d6 = the nibble budget. It finds D5 AA 96,
// stores the track and sector nibbles, waits for the AA after DE (the
// anchor), waits for the delay, does the accesses under test, reads 8 bytes
// into the sample and stores what the accesses read. It returns 0 in d0, or
// -1 on a timeout or when the budget runs out.
//
// Registers: d0 delay and scratch, d1 the byte read, d2 the anchor reads,
// d3 and d4 what the accesses read, d4 the delay count before that, d5 the
// timeouts, d6 the budget, d7 $80808080, a2 and a3 the addresses of cmpm,
// a5 Q7L, a6 the bytes read.
static void WriteCode(Config *c)
{
	unsigned short				*calls[9];
	unsigned short				*timeoutBranches[9];
	unsigned short				*loop;
	unsigned short				*timeout;
	unsigned short				*get;
	short						delay = c->delay;
	short						shifts = 0;
	short						count = 0;
	short						i;

	// The delay: lsr.l #8 for 24 clocks each, then lsr.l d4 for 8 + 2 * d4
	if (delay > 0)
	{
		while (delay > 134)
		{
			delay -= 24;
			shifts++;
		}
		count = (delay - 8) / 2;
	}

	gEmit = c->code;
	Emit(0x4DE9);	// lea kReadByte(a1),a6
	Emit(kReadByte);
	if (c->op == kOpPulse && c->width == 8)
	{
		// Word reads at even addresses, both in the same register's space
		Emit(0x45E8);	// lea -3(a0),a2: Q6H
		Emit(0xFFFD);
		Emit(0x47EC);	// lea -3(a4),a3: Q6L
		Emit(0xFFFD);
	}
	else if (c->op == kOpUndriven)
	{
		Emit(0x45EC);	// lea -$1600(a4),a2: CA0H
		Emit(0xEA00);
	}
	else
	{
		Emit(0x2448);	// movea.l a0,a2: Q6H
		Emit(0x264C);	// movea.l a4,a3: Q6L
	}
	Emit(0x4BEC);	// lea $400(a4),a5: Q7L
	Emit(0x0400);
	Emit(0x2E3C);	// move.l #$80808080,d7
	Emit(0x8080);
	Emit(0x8080);
	Emit(0x7800 | count);	// moveq #count,d4

	// D5 AA 96, track, sector, side, format, checksum, DE
	EmitAddressField(9, calls);

	// The anchor
	Emit(0x3A3C);	// move.w #kAnchorLoops,d5
	Emit(kAnchorLoops);
	loop = gEmit;
	Emit(0x054C);	// 1: movep.l -6(a4),d2: Q6L 4 times, 4 clocks apart
	Emit(0xFFFA);
	if (c->op == kOpV2Poll)
	{
		Emit(0x4A82);	// tst.l d2: as v2, only the first read counts
		Emit(0x5BCD);	// dbmi d5,1b
	}
	else
	{
		Emit(0x2602);	// move.l d2,d3
		Emit(0xC687);	// and.l d7,d3: any of the four
		Emit(0x56CD);	// dbne d5,1b
	}
	*gEmit = (unsigned short)((loop - gEmit) * 2);
	gEmit++;

	for (i = 0; i < shifts; i++)
	{
		Emit(0xE088);	// lsr.l #8,d0
	}
	if (c->delay > 0)
	{
		Emit(0xE8A8);	// lsr.l d4,d0
	}

	switch (c->op)
	{
		case kOpPulse:
			if (c->width == 4)
			{
				Emit(0xB70A);	// cmpm.b (a2)+,(a3)+: Q6H, Q6L 4 clocks later
			}
			else if (c->width == 8)
			{
				Emit(0xB78A);	// cmpm.l (a2)+,(a3)+: Q6H twice, then Q6L twice
			}
			else
			{
				Emit(0x4A10);	// tst.b (a0): Q6H
				Emit(0x5280);	// addq.l #1,d0
				Emit(0x4A14);	// tst.b (a4): Q6L, 16 clocks later
			}
			break;
		case kOpStatus:
			Emit(0x4A10);	// tst.b (a0): Q6H
			Emit(0x1615);	// move.b (a5),d3: Q7L, the status
			Emit(0x4A14);	// tst.b (a4): Q6L
			break;
		case kOpPlain:
			Emit(0x4A10);	// tst.b (a0): Q6H
			Emit(0x1610);	// move.b (a0),d3: Q6H again, in place of the status
			Emit(0x4A14);	// tst.b (a4): Q6L
			break;
		case kOpScope:
			Emit(0x4A10);	// tst.b (a0): Q6H
			Emit(0x074D);	// movep.l -6(a5),d3: Q7L 4 times, 4 clocks apart
			Emit(0xFFFA);
			Emit(0x094D);	// movep.l -6(a5),d4
			Emit(0xFFFA);
			Emit(0x014D);	// movep.l -6(a5),d0
			Emit(0xFFFA);
			Emit(0x4A14);	// tst.b (a4): Q6L
			break;
		case kOpUndriven:
			Emit(0x1610);	// move.b (a0),d3: Q6H
			Emit(0x1815);	// move.b (a5),d4: Q7L, the status
			Emit(0x1012);	// move.b (a2),d0: CA0H
			Emit(0x4A2C);	// tst.b -$1800(a4): CA0L, back to the read register
			Emit(0xE800);
			Emit(0x4A14);	// tst.b (a4): Q6L
			break;
	}

	// The anchor loop ran out
	Emit(0x4A45);	// tst.w d5
	Emit(0x6B00);	// bmi.w timeout
	timeoutBranches[0] = gEmit++;

	for (i = 1; i <= 8; i++)
	{
		Emit(0x3A3C);	// move.w #2000,d5
		Emit(2000);
		loop = gEmit;
		Emit(0x1214);	// 1: move.b (a4),d1
		Emit(0x5BCD);	// dbmi d5,1b
		*gEmit = (unsigned short)((loop - gEmit) * 2);
		gEmit++;
		Emit(0x4A01);	// tst.b d1
		Emit(0x6A00);	// bpl.w timeout
		timeoutBranches[i] = gEmit++;
		Emit(0x1CC1);	// move.b d1,(a6)+
	}

	switch (c->op)
	{
		case kOpStatus:
		case kOpPlain:
			Emit(0x1343);	// move.b d3,kExtraByte(a1)
			Emit(kExtraByte);
			break;
		case kOpScope:
			Emit(0x2343);	// move.l d3,kExtraByte(a1)
			Emit(kExtraByte);
			Emit(0x2344);	// move.l d4,kExtraByte+4(a1)
			Emit(kExtraByte + 4);
			Emit(0x2340);	// move.l d0,kExtraByte+8(a1)
			Emit(kExtraByte + 8);
			break;
		case kOpUndriven:
			Emit(0x1343);	// move.b d3,kExtraByte(a1)
			Emit(kExtraByte);
			Emit(0x1344);	// move.b d4,kExtraByte+1(a1)
			Emit(kExtraByte + 1);
			Emit(0x1340);	// move.b d0,kExtraByte+2(a1)
			Emit(kExtraByte + 2);
			break;
	}
	Emit(0x2342);	// move.l d2,kAnchorByte(a1)
	Emit(kAnchorByte);
	Emit(0x7000);	// moveq #0,d0
	Emit(0x4E75);	// rts

	timeout = gEmit;
	Emit(0x70FF);	// moveq #-1,d0
	Emit(0x4E75);	// rts

	get = EmitGet();
	for (i = 0; i < 9; i++)
	{
		*calls[i] = (unsigned short)((get - calls[i]) * 2);
		*timeoutBranches[i] = (unsigned short)((timeout - timeoutBranches[i]) * 2);
	}
}

// The code of section G: finds D5 AA 96 and stores the track and sector nibbles
static void WriteAddressCode(unsigned short *code)
{
	unsigned short	*calls[5];
	unsigned short	*get;
	short			i;

	gEmit = code;
	EmitAddressField(5, calls);
	Emit(0x7000);	// moveq #0,d0
	Emit(0x4E75);	// rts
	get = EmitGet();
	for (i = 0; i < 5; i++)
	{
		*calls[i] = (unsigned short)((get - calls[i]) * 2);
	}
}

static void CopyText(char *to, const char *from, short size)
{
	short	i;

	for (i = 0; from[i] && i < size - 1; i++)
	{
		to[i] = from[i];
	}
	to[i] = 0;
}

static void AppendText(char *to, const char *from, short size)
{
	short	i = 0;

	while (to[i])
	{
		i++;
	}
	CopyText(to + i, from, size - i);
}

static void AppendNumber(char *to, long n, short size)
{
	char	s[16];

	FormatDecimal(s, n);
	AppendText(to, s, size);
}

// Adds a configuration, labelled "what", or "what W at D" for a pulse, "what at D" when delayed
static void AddConfig(short track, short op, short delay, short width, short want, const char *what)
{
	Config	*c = &gConfigs[gConfigCount++];

	CopyText(c->label, what, sizeof(c->label));
	if (op == kOpPulse)
	{
		AppendText(c->label, " ", sizeof(c->label));
		AppendNumber(c->label, width, sizeof(c->label));
	}
	if (delay > 0)
	{
		AppendText(c->label, " at ", sizeof(c->label));
		AppendNumber(c->label, delay, sizeof(c->label));
	}
	c->track = track;
	c->op = op;
	c->delay = delay;
	c->width = width;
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

// The next configuration on this track that needs samples, in turn, or NULL
static Config *NextConfig(void)
{
	short	i;

	for (i = 0; i < gConfigCount; i++)
	{
		Config	*c = &gConfigs[gNextConfig];

		gNextConfig = (gNextConfig + 1) % gConfigCount;
		if (c->track == gTrack && c->got < c->want)
		{
			return c;
		}
	}
	return NULL;
}

// The timer's count, read high, low, high: if the high bytes differ, the low
// byte tells which one goes with it
static unsigned short ReadTimer2(void)
{
	unsigned char	high = gVia[kViaT2CH];
	unsigned char	low = gVia[kViaT2CL];
	unsigned char	again = gVia[kViaT2CH];

	if (high != again && low >= 0x80)
	{
		high = again;
	}
	return (high << 8) | low;
}

// Adds the VIA clocks since the last call to gBorrowed. The timer wraps every
// 65536 clocks (84 ms): the nibbles read since then tell how many times
// (12.5 VIA clocks each).
static unsigned long Elapse(long nibbles)
{
	unsigned short	now;
	unsigned long	low;
	unsigned long	estimate = nibbles * 25 / 2;

	if (!gTimerBorrowed)
	{
		return 0;
	}
	now = ReadTimer2();
	low = (unsigned short)(gTimerLast - now);
	gTimerLast = now;
	if (estimate > low + 32768)
	{
		low += (estimate - low + 32768) & 0xFFFF0000;
	}
	gBorrowed += low;
	return gBorrowed;
}

// Takes timer 2 from the Time Manager, interrupts masked: its interrupt off,
// whether its flag was set, its count. It then counts from $FFFF.
static long BorrowTimer(void)
{
	gViaIER = gVia[kViaIER];
	gVia[kViaIER] = kViaT2Bit;
	gT2Pending = (gVia[kViaIFR] & kViaT2Bit) != 0;
	gT2Count = ReadTimer2();
	gVia[kViaT2CL] = 0xFF;
	gVia[kViaT2CH] = 0xFF;
	gTimerLast = 0xFFFF;
	gBorrowed = 0;
	gTimerBorrowed = true;
	return 0;
}

// Gives it back with the count it had less the time used, or 1 if its
// interrupt was due, so the Time Manager gets it about when it expected
static long ReturnTimer(void)
{
	unsigned long	used = Elapse(0) + 4;
	unsigned short	load;

	if (gT2Pending || gT2Count <= used + 1)
	{
		load = 1;
	}
	else
	{
		load = gT2Count - used;
	}
	gVia[kViaT2CL] = load & 0xFF;
	gVia[kViaT2CH] = load >> 8;
	if (gViaIER & kViaT2Bit)
	{
		gVia[kViaIER] = 0x80 | kViaT2Bit;
	}
	gTimerBorrowed = false;
	gSectionMasked += used;
	return 0;
}

// Takes samples until the budget runs out, one per address field
static long SampleTrack(void)
{
	short	budget = kNibbleBudget;

	if (gTimerUsable)
	{
		BorrowTimer();
	}
	for (;;)
	{
		Config	*c = NextConfig();
		Sample	*s;
		short	before = budget;
		short	result;
		short	i;

		if (c == NULL || gSampleCount >= kMaxSamples)
		{
			gTrackDone = true;
			break;
		}
		s = &gSamples[gSampleCount];
		for (i = 0; i < kSampleBytes; i++)
		{
			s->bytes[i] = 0;
		}
		result = IwmRun((Ptr)c->code, gQ6L, gQ6H, s->bytes, &budget);
		(void)Elapse(before - budget);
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
	if (gTimerBorrowed)
	{
		ReturnTimer();
	}
	return 0;
}

// Section G: finds address fields and times kRevs turns between two passes
// of the first sector seen, reading the timer at each address field
static long TimeRevolutions(void)
{
	RevRecord		*r = &gRevs[gRevCount];
	unsigned char	bytes[kSampleBytes];
	short			passes = -1;
	long			nibbles = 0;

	BorrowTimer();
	r->track = gTrack;
	r->sector = -1;
	while (nibbles < kRevNibbles)
	{
		short	budget = 3000;
		short	result;

		result = IwmRun((Ptr)gAddressCode, gQ6L, gQ6H, bytes, &budget);
		nibbles += 3000 - budget;
		(void)Elapse(3000 - budget);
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
		if (bytes[kTrackByte] != kGcr[gTrack & 63])
		{
			gWrongTrack++;
			break;
		}
		if (passes < 0)
		{
			r->sector = bytes[kSectorByte];
			passes = 0;
		}
		else if (bytes[kSectorByte] != r->sector)
		{
			continue;
		}
		r->time[passes] = gBorrowed;
		r->nibbles[passes] = nibbles;
		if (++passes > kRevs)
		{
			gRevCount++;
			if (++gRevTrackCount >= kRevHooks || gRevCount >= kMaxRevRecords)
			{
				gTrackDone = true;
			}
			break;
		}
	}
	ReturnTimer();
	return 0;
}

// Called by the Sony driver in place of reading a data field
short HookBody(void)
{
	unsigned short	sr;

	gHookCalls++;
	if (gTrackDone || gAbort)
	{
		return kBadDataChecksum;
	}
	sr = SetSR(0x2700);
	if (CallGuarded(gTimingRevs ? TimeRevolutions : SampleTrack) == -2)
	{
		gFaults++;
		gAbort = true;
	}
	if (gTimerBorrowed && CallGuarded(ReturnTimer) == -2)
	{
		gFaults++;
		gAbort = true;
	}
	(void)SetSR(sr);
	return kBadDataChecksum;
}

// 400K disk: 12, 11, 10, 9 and 8 sectors per track, 16 tracks each
static long FirstBlock(short track)
{
	long	block = 0;
	short	t;

	for (t = 0; t < track; t++)
	{
		block += 12 - t / 16;
	}
	return block;
}

// The first floppy drive with a disk in it
static short FindDrive(void)
{
	DriveElement	*q;

	for (q = *(DriveElement **)kLMDrvQHead; q; q = q->next)
	{
		// Flags before the element: byte 1 is "disk in place", 8 for a hard disk
		signed char	inPlace = ((signed char *)q)[-3];

		if (q->refNum == kSonyRefNum && inPlace > 0 && inPlace < 8)
		{
			return q->number;
		}
	}
	return 0;
}

// Reads blocks of the track until the hook has what it needs, the reads stop
// calling it, or the section runs out of time
static void RunTrack(short track)
{
	static unsigned char	buffer[512];
	void					*saved = *(void **)kLMJRdData;
	long					reads = 0;
	short					missed = 0;
	short					stalled = 0;

	gTrack = track;
	gTrackDone = false;
	while (!gTrackDone && !gAbort && missed < 5 && stalled < 20)
	{
		ParamBlockRec	pb;
		long			calls = gHookCalls;
		long			samples = gSampleCount + gRevCount;
		char			*p = (char *)&pb;
		short			i;

		if (Now() - gSectionStart > gSectionLimit)
		{
			gCut = true;
			break;
		}
		for (i = 0; i < (short)sizeof(pb); i++)
		{
			p[i] = 0;
		}
		pb.ioParam.ioRefNum = kSonyRefNum;
		pb.ioParam.ioVRefNum = gDrive;
		pb.ioParam.ioBuffer = (Ptr)buffer;
		pb.ioParam.ioReqCount = sizeof(buffer);
		pb.ioParam.ioPosMode = fsFromStart;
		pb.ioParam.ioPosOffset = (FirstBlock(track) + (reads & 3)) * 512L;

		*(void **)kLMJRdData = (void *)IwmHook;
		(void)PBReadSync(&pb);
		*(void **)kLMJRdData = saved;

		reads++;
		missed = (gHookCalls == calls) ? missed + 1 : 0;
		stalled = (gSampleCount + gRevCount == samples) ? stalled + 1 : 0;
	}
}

static void StartSection(void)
{
	gSectionStart = Now();
	gSectionMasked = 0;
	gSectionTimeouts = gTimeouts;
	gSectionWrong = gWrongTrack;
	gSectionCalls = gHookCalls;
	gCut = false;
}

// A section stops after this many seconds, or when the run reaches its limit
static void LimitSection(unsigned long seconds)
{
	unsigned long	elapsed = gSectionStart - gRunStart;

	gSectionLimit = seconds;
	if (elapsed + seconds > kRunLimit + 30)
	{
		gSectionLimit = (elapsed < kRunLimit + 30) ? kRunLimit + 30 - elapsed : 0;
	}
}

// The section's line: on the screen, and in the results before its samples
static void EndSection(const char *name, long samples, long timeouts, long wrong, long calls)
{
	char	seconds[16];
	char	count[16];

	FormatDecimal(seconds, Now() - gSectionStart);
	FormatDecimal(count, samples);
	ScreenText(name);
	ScreenText(": ");
	ScreenText(count);
	ScreenText(" samples, ");
	ScreenText(seconds);
	ScreenText(gCut ? " s, cut short\n" : " s\n");

	AddText(name);
	AddText(": ");
	AddText(count);
	AddText(" samples, ");
	AddDecimal(timeouts);
	AddText(" timeouts, ");
	AddDecimal(wrong);
	AddText(" wrong track, ");
	AddDecimal(calls);
	AddText(" driver calls, ");
	AddText(seconds);
	AddText(" s, ");
	AddFraction(gSectionMasked, 783360, 3);
	AddText(" s masked");
	AddText(gCut ? ", cut short: out of time\n" : "\n");
	gRunMasked += gSectionMasked;
}

// Runs the configurations added, track by track, and saves their samples
static void RunSection(const char *name)
{
	long	want = 0;
	long	i;
	short	t;

	for (i = 0; i < gConfigCount; i++)
	{
		want += gConfigs[i].want;
	}
	// About 50 samples a second: allow for 30
	StartSection();
	LimitSection(want / 30 + 30);
	for (t = 0; t < 80 && !gAbort && !gCut; t++)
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
	EndSection(name, gSampleCount, gTimeouts - gSectionTimeouts, gWrongTrack - gSectionWrong,
		gHookCalls - gSectionCalls);

	AddText("# section ");
	AddText(name);
	AddText("\n");
	for (i = 0; i < gConfigCount; i++)
	{
		Config	*c = &gConfigs[i];

		AddText("# c");
		AddDecimal(gConfigBase + i);
		AddText(" t");
		AddDecimal(c->track);
		AddText(" op");
		AddDecimal(c->op);
		AddText(" d");
		AddDecimal(c->delay);
		AddText(" w");
		AddDecimal(c->width);
		AddText(" n");
		AddDecimal(c->got);
		AddText(" ");
		AddText(c->label);
		AddText("\n");
	}
	for (i = 0; i < gSampleCount; i++)
	{
		Sample	*s = &gSamples[i];
		short	op = gConfigs[s->config].op;
		short	extra = 0;
		short	k;
		char	index[3];

		AddDecimal(gConfigBase + s->config);
		AddText(" ");
		AddHex(s->bytes[kTrackByte]);
		AddHex(s->bytes[kSectorByte]);
		index[0] = ' ';
		index[1] = '-';
		index[2] = 0;
		for (k = 3; k >= 0; k--)
		{
			if (s->bytes[kAnchorByte + k] & 0x80)
			{
				index[1] = '0' + k;
			}
		}
		AddText(index);
		AddText(" ");
		for (k = 0; k < 4; k++)
		{
			AddHex(s->bytes[kAnchorByte + k]);
		}
		if (op == kOpStatus || op == kOpPlain)
		{
			extra = 1;
		}
		else if (op == kOpUndriven)
		{
			extra = 3;
		}
		else if (op == kOpScope)
		{
			extra = 12;
		}
		AddText(" ");
		if (extra == 0)
		{
			AddText("-");
		}
		for (k = 0; k < extra; k++)
		{
			AddHex(s->bytes[kExtraByte + k]);
		}
		AddText(" ");
		for (k = 0; k < 8; k++)
		{
			AddHex(s->bytes[kReadByte + k]);
		}
		AddText("\n");
	}
	SaveText();
	ClearConfigs();
	PumpEvents();
}

// Section G: a few hooks on each track, each timing kRevs turns
static void RunRevolutions(void)
{
	static const char	kName[] = "G revolutions";
	short				i;
	short				k;

	gTimingRevs = true;
	gRevCount = 0;
	StartSection();
	LimitSection(90);
	for (i = 0; i < (short)(sizeof(kRevTracks) / sizeof(kRevTracks[0])) && !gAbort && !gCut; i++)
	{
		gRevTrackCount = 0;
		RunTrack(kRevTracks[i].track);
	}
	gTimingRevs = false;
	EndSection(kName, gRevCount, gTimeouts - gSectionTimeouts, gWrongTrack - gSectionWrong,
		gHookCalls - gSectionCalls);

	AddText("# section ");
	AddText(kName);
	AddText("\n# R track sector, VIA clocks of each turn, nibbles of each turn\n");
	for (i = 0; i < gRevCount; i++)
	{
		RevRecord	*r = &gRevs[i];

		AddText("R ");
		AddDecimal(r->track);
		AddText(" ");
		AddHex(r->sector);
		for (k = 0; k < kRevs; k++)
		{
			AddText(" ");
			AddDecimal(r->time[k + 1] - r->time[k]);
		}
		for (k = 0; k < kRevs; k++)
		{
			AddText(" ");
			AddDecimal(r->nibbles[k + 1] - r->nibbles[k]);
		}
		AddText("\n");
	}
	for (i = 0; i < (short)(sizeof(kRevTracks) / sizeof(kRevTracks[0])); i++)
	{
		unsigned long	sum = 0;
		long			turns = 0;
		unsigned long	mean;

		for (k = 0; k < gRevCount; k++)
		{
			if (gRevs[k].track == kRevTracks[i].track)
			{
				sum += gRevs[k].time[kRevs] - gRevs[k].time[0];
				turns += kRevs;
			}
		}
		if (turns == 0)
		{
			continue;
		}
		mean = sum / turns;
		AddText("# t");
		AddDecimal(kRevTracks[i].track);
		AddText(": ");
		AddDecimal(turns);
		AddText(" turns, ");
		AddDecimal(sum);
		AddText(" VIA clocks, ");
		AddFraction(mean * 1000, 783360, 3);
		AddText(" ms a turn, ");
		AddDecimal(kRevTracks[i].bits);
		AddText(" bits, cell ");
		AddFraction(mean * 10000 / kRevTracks[i].bits, 1000, 3);
		AddText(" CPU clocks (VIA clock = CPU clock / 10)\n");
	}
	SaveText();
	PumpEvents();
}

// Whether there is time left for a section, else says it is skipped
static Boolean TimeLeft(const char *name)
{
	if (gAbort)
	{
		return false;
	}
	if (Now() - gRunStart <= kRunLimit)
	{
		return true;
	}
	Say(name);
	Say(": skipped, out of time\n");
	ClearConfigs();
	return false;
}

int main(void)
{
	static const char	kE[] = "E dead time, all ones (t38)";
	static const char	kC[] = "C status read vs plain L6 (t40 t41)";
	static const char	kF[] = "F RD scope (t37 t38 t39 t44)";
	static const char	kH[] = "H long zero runs (t46)";
	static const char	kV2[] = "v2 subset";
	long				machine = 0;
	long				cpu = 0;
	const unsigned char	*rom = *(const unsigned char **)kLMROMBase;
	unsigned long		iwm = *(unsigned long *)kLMIWM;
	short				t;
	short				w;
	short				n;
	short				i;

	InitScreen();
	ScreenText("IWMCheck v" kVersion "\n");
	if (!DiskWritable() && !AskToRunWithoutSaving())
	{
		return 0;
	}
	if (!CreateResults())
	{
		ScreenText("Could not create the results file\n");
		gNoSaving = true;
	}

	(void)Gestalt('mach', &machine);
	(void)Gestalt('proc', &cpu);
	AddText("IWMCheck v" kVersion "\n");
	Say("Gestalt machine ");
	SayDecimal(machine);
	Say(", processor ");
	SayDecimal(cpu);
	AddText("\nROM checksum ");
	AddHex(rom[0]);
	AddHex(rom[1]);
	AddHex(rom[2]);
	AddHex(rom[3]);
	AddText(", version ");
	AddHex(rom[8]);
	AddHex(rom[9]);
	AddText("\n");
	ScreenText("\n");
	AddText("Sample: config track+sector anchor-index anchor[4] extra bytes[8]\n");
	AddText("Times: real from the clock chip, masked from VIA timer 2 (783360 Hz)\n");

	// 512Ke, Plus, SE (and SE FDHD), Classic
	if (cpu != 1 || (machine != 3 && machine != 4 && machine != 5 && machine != 17))
	{
		Say("Not a Plus, SE or Classic: nothing was tried.\n");
		goto done;
	}
	if ((iwm & 0x1FF) != 0x1FF)
	{
		Say("The IWM is at an unexpected address: nothing was tried.\n");
		goto done;
	}

	gDrive = FindDrive();
	if (gDrive == 0)
	{
		Say("No floppy disk found. Put the IWMCheck v3 test disk in the floppy drive\n"
			"and run this again.\n");
		goto done;
	}
	Say("Reading the disk in drive ");
	SayDecimal(gDrive);
	Say("\n");

	gQ6L = (volatile unsigned char *)iwm + kIWMQ6L;
	gQ6H = (volatile unsigned char *)iwm + kIWMQ6H;
	gVia = *(volatile unsigned char **)kLMVIA;
	gTimerUsable = !(gVia[kViaACR] & kViaT2Bit);
	if (!gTimerUsable)
	{
		Say("VIA timer 2 counts pulses: no masked times, no section G.\n");
	}

	gConfigs = (Config *)NewPtr((long)kMaxConfigs * sizeof(Config));
	gSamples = (Sample *)NewPtr((long)kMaxSamples * sizeof(Sample));
	if (gConfigs == NULL || gSamples == NULL)
	{
		Say("Not enough memory\n");
		goto done;
	}
	WriteAddressCode(gAddressCode);
	SaveText();

	ScreenText("Running: about 9 minutes. Don't touch the mouse or keyboard.\n");
	gRunStart = Now();

	// E: exact L6 pulses of 4 and 8 clocks (and 16) across a cell of all ones
	AddConfig(38, kOpNone, 0, 0, kESamples, "none");
	for (w = 0; w < 3; w++)
	{
		for (n = 0; n < 8; n++)
		{
			AddConfig(38, kOpPulse, 8 + 2 * n, kWidths[w], kESamples, "pulse");
		}
	}
	RunSection(kE);

	// D: pulses moved across a gap of k zeros, a track for each k
	for (i = 0; i < 6; i++)
	{
		char	name[40];
		short	k = kGapZeros[i];

		if (!TimeLeft("D"))
		{
			break;
		}
		t = kGapTracks[i];
		AddConfig(t, kOpNone, 0, 0, kControlSamples, "none");
		for (w = 0; w < 3; w++)
		{
			for (n = 0; n <= 32 + 8 * k; n++)
			{
				AddConfig(t, kOpPulse, 8 + 2 * n, kWidths[w], kDSamples, "pulse");
			}
		}
		CopyText(name, "D gap of ", sizeof(name));
		AppendNumber(name, k, sizeof(name));
		AppendText(name, " zeros (t", sizeof(name));
		AppendNumber(name, t, sizeof(name));
		AppendText(name, ")", sizeof(name));
		RunSection(name);
	}

	// C: a real status read and a plain L6 pulse with the same timing, in turn
	if (TimeLeft(kC))
	{
		for (t = 40; t <= 41; t++)
		{
			AddConfig(t, kOpNone, 0, 0, kControlSamples, "none");
			for (n = 8; n <= 16; n += 8)
			{
				AddConfig(t, kOpStatus, n, 0, kCSamples, "status");
				AddConfig(t, kOpPlain, n, 0, kCSamples, "plain");
			}
		}
		RunSection(kC);
	}

	// F: the sense bit, 12 status reads while L6 is high
	if (TimeLeft(kF))
	{
		static const short	kScopeTracks[] = {37, 38, 39, 44};

		for (i = 0; i < 4; i++)
		{
			for (n = 0; n < 8; n++)
			{
				AddConfig(kScopeTracks[i], kOpScope, 8 + 2 * n, 0, kFSamples, "scope");
			}
		}
		RunSection(kF);
	}

	// G: the time of a turn
	if (gTimerUsable && TimeLeft("G"))
	{
		RunRevolutions();
	}

	// H: zero runs of 10 to 64, read with nothing else
	if (TimeLeft(kH))
	{
		AddConfig(46, kOpNone, 0, 0, kHSamples, "long zeros");
		RunSection(kH);
	}

	// From v2: the data register polled with movep, and reads where the IWM doesn't drive the bus
	if (TimeLeft(kV2))
	{
		AddConfig(40, kOpV2Poll, 0, 0, kV2Samples, "movep as poll (v2)");
		AddConfig(40, kOpUndriven, 0, 0, kV2Samples, "Q6H Q7L CA0H (v2)");
		for (t = 42; t <= 45; t++)
		{
			AddConfig(t, kOpNone, 0, 0, kControlSamples, "none");
		}
		RunSection(kV2);
	}

	SayDecimal(gHookCalls);
	Say(" driver calls, ");
	SayDecimal(gTimeouts);
	Say(" timeouts, ");
	SayDecimal(gWrongTrack);
	Say(" wrong track, ");
	SayDecimal(gFaults);
	Say(" bus errors, ");
	SayDecimal(Now() - gRunStart);
	Say(" s");
	ScreenText("\n");
	AddText(", ");
	AddFraction(gRunMasked, 783360, 3);
	AddText(" s masked\n");
	if (gHookCalls == 0)
	{
		Say("The driver never called JRdData: is it the IWMCheck v3 test disk?\n");
	}

done:
	SaveText();
	if (gNoSaving)
	{
		ScreenText("\nNot saved. Click or press a key to quit.\n");
	}
	else
	{
		char	name[64];

		CopyText(name, "\nSaved to \"", sizeof(name));
		BlockMoveData(gResultsName + 1, name + 11, gResultsName[0]);
		name[11 + gResultsName[0]] = 0;
		AppendText(name, "\". Click or press a key.\n", sizeof(name));
		ScreenText(name);
	}
	(void)WaitForKey();
	return 0;
}
