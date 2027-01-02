// MOOFWrite: writes the bitstream tracks of a 400K MOOF image (made for
// IWMCheck3.moof) onto a real floppy in the internal drive of a 68000 Mac
// (Plus, SE, SE FDHD, Classic), so that IWMCheck v3 can run with a Sony drive
// in place of a floppy emulator.
//
// It drives the IWM and the drive itself, from the published specifications:
// the IWM specification rev 19 (write state, handshake register), the Apple
// 800K drive ERS 699-0321 and 669-0452-A (control commands with CA0-CA2, SEL
// and LSTRB, the sense registers, the step and settle times) and Inside
// Macintosh III (the IWM and VIA addresses of the disk lines; SEL is VIA PA5).
// It doesn't use the Sony driver to read or write. The disk to write is the
// one put in an empty drive while MOOFWrite waits for it; it is never mounted,
// so it needn't be formatted, nor readable at all. The Sony driver only tells
// when it is in place, and ejects it at the end.
//
// For each track, with interrupts masked: it enables the drive, turns its
// motor on if needed and waits for /READY; recalibrates to track 0 (first
// time) and steps in to the track; reads an address field, if there is one,
// to check the track; times a turn of the disk with VIA timer 2, from /TACH
// and, if the track has address fields, from two passes of one; writes the
// MOOF track's bits in one go, through the IWM write state, starting in a
// sync gap; then reads the track back for a turn.
//
// The drive turns at its own speed, so a turn doesn't hold exactly the bits of
// the MOOF track. The sectors are written bit for bit; the sync gaps between
// them get 10-bit sync groups added or removed so that the whole track fills
// one turn of this drive. A track with no sync gap that is shorter than the
// turn gets single zeros between its nibbles instead, which the IWM skips: it
// keeps its nibbles, and their count in a turn. Where the write meets its
// start, it covers the first 48 bits it wrote with the same bits again.
//
// The tracks of a MOOF image all start at the same angle of the disk. Each
// track is written at its angle from the one written before it: an address
// field of that one is read before the step, and the write starts when the
// disk has turned as far from it as the image says.
//
// Bus errors are caught around all of it, and the drive is stopped, the VIA
// line and timer given back, before it returns.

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

#define kVersion "9"

enum
{
	kLMVIA = 0x1D4,
	kLMIWM = 0x1E0,
	kLMROMBase = 0x2AE,
	kLMDrvQHead = 0x30A,
	kLMSonyVars = 0x134,
	kLMVBLQueue = 0x160,
	kLMSFSaveDisk = 0x214,
	kLMCurDirStore = 0x398
};

// IWM state lines, from its base (Inside Macintosh III-34)
enum
{
	kPh0L = 0x0000,
	kPh0H = 0x0200,
	kPh1L = 0x0400,
	kPh1H = 0x0600,
	kPh2L = 0x0800,
	kPh2H = 0x0A00,
	kPh3L = 0x0C00,
	kPh3H = 0x0E00,
	kMotorOff = 0x1000,
	kMotorOn = 0x1200,
	kIntDrive = 0x1400,
	kExtDrive = 0x1600,
	kQ6L = 0x1800,
	kQ6H = 0x1A00,
	kQ7L = 0x1C00
};

enum
{
	kViaT2CL = 0x1000,
	kViaT2CH = 0x1200,
	kViaACR = 0x1600,
	kViaIFR = 0x1A00,
	kViaIER = 0x1C00,
	kViaBufA = 0x1E00,
	kViaT2Bit = 0x20,
	kViaDriveSel = 0x10,
	kViaHeadSel = 0x20
};

// Drive sense registers: SEL << 3 | CA2 << 2 | CA1 << 1 | CA0 (ERS 669-0452-A, table 1)
enum
{
	kRegStep = 0x1,
	kRegMotorOn = 0x2,
	kRegReadHead0 = 0x4,
	kRegReadHead1 = 0xC,
	kRegSingleSide = 0x6,
	kRegDriveIn = 0x7,
	kRegDiskIn = 0x8,
	kRegWriteProtect = 0x9,
	kRegTrack0 = 0xA,
	kRegTach = 0xB,
	kRegReady = 0xE
};

// Drive commands: CA1 << 1 | CA0, with SEL low; CA2 is the value
enum
{
	kCmdDirection = 0,
	kCmdStep = 1,
	kCmdMotorOn = 2
};

enum
{
	kSonyRefNum = -5,
	kDriveStatus = 8,
	kDriveInfo = 23,
	kTracks = 80,
	kMaxSectors = 12,
	kDataNibbles = 709,
	kAddressNibbles = 10,
	kWrapBits = 8192,
	kMaxTrackBits = 80000,
	kOverlapBits = 48,
	kNoEditBits = 16,
	kGroupBits = 10,
	kKeepBefore = 16,
	kKeepAfter = 24,
	kMaxAreas = 32,
	kMaxDrives = 8,
	kMinArea = 96,
	kAreaKeep = 160,
	kStartRoom = 160
};

// VIA timer 2 clocks (783360 Hz)
enum
{
	kViaMs = 783,
	kReadyWait = 2 * 783360L,
	kReadyValid = 50 * 783L,
	kSettleTurns = 25,
	kGapNibbles = 4,
	kStepWait = 600 * 783L
};

// What the work on a track came to
enum
{
	kTrackOk,
	kNoDrive,
	kNoDisk,
	kSingleSided,
	kLocked,
	kBadMode,
	kNotReady,
	kNoTrack0,
	kStepFailed,
	kWrongTrack,
	kNoTurn,
	kBadTurn,
	kTooBig,
	kWriteRefused,
	kUnderrun,
	kStuck,
	kFault
};

enum
{
	kScreenLines = 24,
	kLineChars = 80,
	kFontMonaco = 4,
	kTextSize = 65536L,
	kConfirmAlert = 128,
	kConfirmWrite = 2
};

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

// Where a track's bits are in the MOOF file
typedef struct TrackEntry
{
	long	offset;
	long	bits;
} TrackEntry;

// The sectors of a MOOF track that could be read, by bit: the address mark's
// D5, the data mark's D5, and the bit after the data field's DE AA (modulo the
// track's length); and its sync areas between sectors, by first bit and length
typedef struct TrackPlan
{
	long	bits;
	short	sectors;
	Boolean	standard;
	short	number[kMaxSectors];
	long	start[kMaxSectors];
	long	dataMark[kMaxSectors];
	long	end[kMaxSectors];
	short	areas;
	long	areaStart[kMaxAreas];
	long	areaLength[kMaxAreas];
} TrackPlan;

// What was done on a track
typedef struct TrackReport
{
	short	result;
	long	turnVia;
	long	timeCells;
	long	dataCells;
	long	cells;
	long	removed;
	long	start;
	long	startArea;
	short	edits;
	long	tail;
	long	spill;
	long	overrun;
	long	bytes;
	long	written;
	long	writeVia;
	short	verified;
	short	differ;
	short	spinUps;
	long	spinVia;
	long	readyVia;
	long	tachVia;
	long	pauseTicks;
	short	settleTurns;
	long	settleVia;
	long	unsteady;
	Boolean	retimed;
	Boolean	tachOnly;
	long	afterVia;
	Boolean	moved;
	short	gapDiffer;
	Boolean	erased;
	short	status;
	long	stretched;
	Boolean	aligned;
	short	refTrack;
	short	refSector;
	long	angleWait;
	long	imageNibbles;
	long	readNibbles;
} TrackReport;

// A VBL task (Inside Macintosh II-350)
typedef struct VBLElement
{
	struct VBLElement	*next;
	short				type;
	unsigned char		*code;
	short				count;
	short				phase;
} VBLElement;

typedef struct BitWriter
{
	unsigned char	*base;
	long			pos;
} BitWriter;

long			CallGuarded(long (*function)(void));
unsigned short	SetSR(unsigned short sr);
long			FindAddress(volatile unsigned char *q6l, unsigned char *fields, long budget);
long			FindDataMark(volatile unsigned char *q6l, long budget);
long			TimeDataField(volatile unsigned char *q6l, volatile unsigned char *via, unsigned char *buffer, long budget);
long			ReadNibbles(volatile unsigned char *q6l, unsigned char *buffer, long count);
long			WriteTrack(volatile unsigned char *iwm, unsigned char *data, long count, long *written);

static void		InitScreen(void);
static void		DrawScreen(void);
static void		ScreenText(const char *s);
static char		WaitForKey(void);
static void		AddChar(char c);
static void		AddText(const char *s);
static void		AddHex(unsigned char b);
static void		FormatDecimal(char *s, long n);
static void		AddDecimal(long n);
static void		AddSigned(long n);
static void		Say(const char *s);
static void		SayDecimal(long n);
static void		SayText(const unsigned char *p);
static void		WriteText(void);
static void		SaveText(void);
static Boolean	CreateResults(void);
static unsigned long	Now(void);
static void		MakeCrcTable(void);
static unsigned long	GetLE32(const unsigned char *p);
static unsigned short	GetLE16(const unsigned char *p);
static Boolean	ReadAt(long offset, long count, void *buffer);
static Boolean	OpenMoof(void);
static Boolean	CheckCrc(void);
static Boolean	ReadChunks(void);
static short	GetBit(const unsigned char *bits, long pos);
static unsigned char	Get8(const unsigned char *bits, long pos);
static long		NextNibble(const unsigned char *bits, long pos, long limit, unsigned char *nibble, long *at);
static void		FrameNibbles(const unsigned char *bits, long pos, short count, unsigned char *out);
static void		PutBit(BitWriter *w, short bit);
static void		PutBits(BitWriter *w, const unsigned char *src, long from, long count);
static Boolean	LoadTrack(short index);
static short	SectorsOnTrack(short track);
static short	SideValue(short index);
static Boolean	ParseSector(short index, long *pos, long limit, long mark, TrackPlan *plan);
static Boolean	IsDataMark(unsigned char nibble, long pos, long limit);
static void		AddArea(TrackPlan *plan, long from, long end);
static void		ParseTrack(short index, TrackPlan *plan);
static Boolean	IsGroupAt(long pos);
static short	CountGroups(long from, long length);
static void		CopyGap(BitWriter *w, long from, long length, short remove);
static void		CopyTrackBits(BitWriter *w, long from, long count);
static long		CountPlaces(void);
static void		StretchTrack(BitWriter *w, long zeros);
static Boolean	BuildStream(void);
static Boolean	FindDrive(void);
static short	DiskInPlace(short drive);
static Boolean	WaitForDisk(short disk);
static Boolean	IsMounted(short drive);
static void		EjectMounted(void);
static Boolean	Confirm(void);
static void		WriteDisk(void);
static void		EjectDisk(short drive);
static unsigned short	ReadTimer2(void);
static unsigned long	Elapse(unsigned long expected);
static void		BorrowTimer(void);
static void		ReturnTimer(void);
static void		WaitClocks(unsigned long clocks);
static void		SetSel(Boolean high);
static void		SelectRegister(short reg);
static unsigned char	ReadStatus(void);
static Boolean	Sense(short reg);
static void		SendCommand(short command, Boolean value);
static Boolean	WaitSense(short reg, Boolean value, unsigned long clocks);
static Boolean	StartDrive(void);
static Boolean	StartMotor(void);
static void		SettleSpeed(void);
static void		CheckSpeed(long before);
static long		EraseSide(void);
static Boolean	Step(void);
static Boolean	Recalibrate(void);
static Boolean	SeekTo(short track);
static short	CheckTrack(void);
static Boolean	MeasureTach(void);
static Boolean	MeasureTurn(void);
static Boolean	TurnFromTach(void);
static void		FindReference(void);
static unsigned long	ScaleToTurn(long pos, long bits, unsigned long turn);
static void		WaitForAngle(void);
static long		TrackWork(void);
static long		ParkHead(void);
static long		StopDrive(void);
static void		LeaveDrive(void);
static void		RestoreVia(void);
static void		VerifyTrack(void);
static void		CountTurnNibbles(void);
static void		AddDriveNotes(void);
static void		ReportTrack(void);
static Boolean	TestsBusy(const unsigned char *code);
static Boolean	FindSonyTask(void);
static void		HoldSonyTask(Boolean hold);
static short	WriteAll(void);

// The 6-and-2 GCR code of the address field's values
static const unsigned char kGcr[64] =
{
	0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
	0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
	0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
	0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF
};

// A sync group: 8 ones and 2 zeros
static const unsigned char kSyncGroup[2] = {0xFF, 0x00};

static const char *const kResultText[] =
{
	"ok",
	"no drive",
	"no disk in the drive",
	"single-sided (400K) drive, not supported: the Mac sets its speed",
	"disk locked",
	"IWM not in its asynchronous mode",
	"drive never ready",
	"track 0 not found",
	"a step didn't complete",
	"address fields of another track: head on the wrong track",
	"the turn couldn't be timed (emulator mode: from the data fields of a formatted disk only)",
	"turn out of range",
	"track too long",
	"IWM refused the write",
	"underrun",
	"handshake stuck",
	"bus error"
};

static volatile unsigned char	*gIwm;
static volatile unsigned char	*gQ6L;
static volatile unsigned char	*gVia;
static Boolean			gIsSE;
static Boolean			gCellsFromData;

static unsigned char	gDecode[256];
static unsigned long	gCrcTable[256];

// The MOOF file
static short			gMoofRef;
static Str255			gMoofName;
static short			gMoofVRef;
static long				gMoofSize;
static unsigned long	gMoofCrc;
static TrackEntry		gEntries[kTracks * 2];
static short			gSides;
static TrackPlan		*gPlans;
static long				gLargestBits;

// The target
static short			gDrive;
static short			gSelect;
static short			gDriveSel;
static const unsigned char	*gDriveName;

// Buffers
static unsigned char	*gTrackBits;
static unsigned char	*gStream;
static long				gStreamSize;
static unsigned char	*gNibbles;
static long				gNibbleCount;

// The track at work
static short			gTrack;
static short			gSide;
static long				gTurnVia;
static long				gTimeCells;
static long				gDataCells;
static long				gCells;
static long				gEditAt[kMaxAreas];
static short			gEditGroups[kMaxAreas];
static TrackPlan		*gPlan;
static TrackReport		gReport;
static short			gHead;
static Boolean			gCalibrated;
static Boolean			gAgain;
static Boolean			gErase;
static long				gTachVia;
static unsigned char	gSavedBufA;
static long				gDataVia;
static short			gDataFields;

// The address field the track's angle is taken from: when it was read, and
// where it is in the image's track
static unsigned long	gRefTime;
static long				gRefBit;
static long				gRefBits;

// VIA timer 2, while it is borrowed
static Boolean			gTimerUsable;
static Boolean			gTimerBorrowed;
static unsigned char	gViaIER;
static Boolean			gT2Pending;
static unsigned short	gT2Count;
static unsigned short	gTimerLast;
static unsigned long	gBorrowed;

static unsigned char	*gSonyBusy;

// The results
static char				*gText;
static long				gTextLength;
static Str255			gResultsName;
static short			gResultsRef;
static Boolean			gNoSaving;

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
	gWindow = NewWindow(NULL, &bounds, (ConstStringPtr)"\pMOOFWrite", true, documentProc, (WindowPtr)-1, false, 0);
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

// Waits for a key, or a click (returned as a Return). A disk put in now is
// left to the Finder.
static char WaitForKey(void)
{
	EventRecord	event;

	DrawScreen();
	FlushEvents(keyDownMask | autoKeyMask | mDownMask, 0);
	for (;;)
	{
		SystemTask();
		if (!GetNextEvent(everyEvent & ~diskMask, &event))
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

// With its sign, + or -
static void AddSigned(long n)
{
	if (n >= 0)
	{
		AddText("+");
	}
	AddDecimal(n);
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

// A Pascal string
static void SayText(const unsigned char *p)
{
	char	s[256];

	BlockMoveData(p + 1, s, p[0]);
	s[p[0]] = 0;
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

// "MOOFWrite Log N", with the first N not used yet, next to the program
static Boolean CreateResults(void)
{
	static const char	kName[] = "MOOFWrite Log ";
	FInfo				info;
	short				n;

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

// Seconds from the clock chip, which runs with interrupts masked too
static unsigned long Now(void)
{
	unsigned long	seconds = 0;

	(void)ReadDateTime(&seconds);
	return seconds;
}

// The CRC-32 of the MOOF format (the one of zip and PNG)
static void MakeCrcTable(void)
{
	short	i;
	short	k;

	for (i = 0; i < 256; i++)
	{
		unsigned long	c = i;

		for (k = 0; k < 8; k++)
		{
			c = (c & 1) ? 0xEDB88320UL ^ (c >> 1) : c >> 1;
		}
		gCrcTable[i] = c;
	}
}

static unsigned long GetLE32(const unsigned char *p)
{
	return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16)
		| ((unsigned long)p[3] << 24);
}

static unsigned short GetLE16(const unsigned char *p)
{
	return p[0] | (p[1] << 8);
}

static Boolean ReadAt(long offset, long count, void *buffer)
{
	long	got = count;

	if (SetFPos(gMoofRef, fsFromStart, offset) != noErr)
	{
		return false;
	}
	return FSRead(gMoofRef, &got, buffer) == noErr && got == count;
}

// The MOOF file the user picks
static Boolean OpenMoof(void)
{
	WDPBRec		wd;
	SFReply		reply;
	Point		where;
	short		vRef;
	char		*p = (char *)&wd;
	short		i;

	// The dialog opens in the program's folder, the default one at launch
	// (SFSaveDisk and CurDirStore, Inside Macintosh IV-72)
	for (i = 0; i < (short)sizeof(wd); i++)
	{
		p[i] = 0;
	}
	if (GetVol(NULL, &vRef) == noErr)
	{
		wd.ioVRefNum = vRef;
		if (PBGetWDInfoSync(&wd) == noErr)
		{
			*(short *)kLMSFSaveDisk = -wd.ioWDVRefNum;
			*(long *)kLMCurDirStore = wd.ioWDDirID;
		}
	}
	where.h = 80;
	where.v = 80;
	InitCursor();
	SFGetFile(where, (ConstStringPtr)"\pThe MOOF to write", NULL, -1, NULL, NULL, &reply);
	DrawScreen();
	if (!reply.good)
	{
		return false;
	}
	BlockMoveData(reply.fName, gMoofName, reply.fName[0] + 1);
	gMoofVRef = reply.vRefNum;
	return FSOpen(gMoofName, gMoofVRef, &gMoofRef) == noErr;
}

// Checks the CRC-32 of the file after its 12-byte header
static Boolean CheckCrc(void)
{
	unsigned char	header[12];
	unsigned long	crc = 0xFFFFFFFFUL;
	long			offset = 12;

	if (GetEOF(gMoofRef, &gMoofSize) != noErr || gMoofSize < 12 || !ReadAt(0, 12, header))
	{
		return false;
	}
	if (header[0] != 'M' || header[1] != 'O' || header[2] != 'O' || header[3] != 'F' || header[4] != 0xFF
		|| header[5] != 0x0A || header[6] != 0x0D || header[7] != 0x0A)
	{
		Say("Not a MOOF file.\n");
		return false;
	}
	gMoofCrc = GetLE32(header + 8);
	while (offset < gMoofSize)
	{
		long	count = gMoofSize - offset;
		const unsigned char	*p = gStream;
		const unsigned char	*end;

		if (count > 8192)
		{
			count = 8192;
		}
		if (!ReadAt(offset, count, gStream))
		{
			return false;
		}
		for (end = p + count; p < end; p++)
		{
			crc = gCrcTable[(unsigned char)crc ^ *p] ^ (crc >> 8);
		}
		offset += count;
	}
	// A CRC of 0 means that the file has none
	if (gMoofCrc != 0 && (crc ^ 0xFFFFFFFFUL) != gMoofCrc)
	{
		Say("The MOOF file's checksum is wrong: a bad copy?\n");
		return false;
	}
	return true;
}

// INFO, TMAP, TRKS and FLUX: a 400K or 800K GCR disk of bitstream tracks.
// Track t of side s is entry t * 2 + s, as in TMAP.
static Boolean ReadChunks(void)
{
	unsigned char	info[60];
	unsigned char	map[160];
	unsigned char	flux[160];
	unsigned char	trks[160 * 8];
	Boolean			haveInfo = false;
	Boolean			haveMap = false;
	Boolean			haveTrks = false;
	Boolean			haveFlux = false;
	long			offset = 12;
	short			t;
	short			s;

	while (offset + 8 <= gMoofSize)
	{
		unsigned char	head[8];
		long			size;

		if (!ReadAt(offset, 8, head))
		{
			return false;
		}
		size = GetLE32(head + 4);
		offset += 8;
		if (head[0] == 'I' && head[1] == 'N' && head[2] == 'F' && head[3] == 'O' && size >= 60)
		{
			haveInfo = ReadAt(offset, 60, info);
		}
		else if (head[0] == 'T' && head[1] == 'M' && head[2] == 'A' && head[3] == 'P' && size >= 160)
		{
			haveMap = ReadAt(offset, 160, map);
		}
		else if (head[0] == 'T' && head[1] == 'R' && head[2] == 'K' && head[3] == 'S' && size >= 160 * 8)
		{
			haveTrks = ReadAt(offset, 160 * 8, trks);
		}
		else if (head[0] == 'F' && head[1] == 'L' && head[2] == 'U' && head[3] == 'X' && size >= 160)
		{
			haveFlux = ReadAt(offset, 160, flux);
		}
		offset += size;
	}
	if (!haveInfo || !haveMap || !haveTrks)
	{
		Say("The MOOF has no INFO, TMAP or TRKS.\n");
		return false;
	}
	// Disk type 1: 400K, single-sided; 2: 800K, double-sided; 3: 1.44 MB, MFM
	if (info[1] != 1 && info[1] != 2)
	{
		Say("Not a 400K or 800K GCR disk image (MOOF disk type 1 or 2): it can't be written.\n");
		return false;
	}
	if (info[4] != 16)
	{
		Say("The image's bit cell isn't 2 microseconds: it can't be written.\n");
		return false;
	}
	gSides = info[1];
	gLargestBits = 0;
	for (t = 0; t < kTracks; t++)
	{
		for (s = 0; s < gSides; s++)
		{
			const unsigned char	*e;
			short				i = t * 2 + s;
			short				index = map[i];

			if (haveFlux && flux[i] != 0xFF)
			{
				Say("The image has flux tracks: only bitstream tracks can be written.\n");
				return false;
			}
			if (index == 0xFF || index >= 160)
			{
				Say("A track is missing from the image.\n");
				return false;
			}
			e = trks + index * 8;
			gEntries[i].offset = GetLE16(e) * 512L;
			gEntries[i].bits = GetLE32(e + 4);
			if (gEntries[i].bits < 40000 || gEntries[i].bits > kMaxTrackBits
				|| (gEntries[i].bits + 7) / 8 > GetLE16(e + 2) * 512L
				|| gEntries[i].offset + (gEntries[i].bits + 7) / 8 > gMoofSize)
			{
				Say("A track's entry in TRKS is out of range.\n");
				return false;
			}
			if (gEntries[i].bits > gLargestBits)
			{
				gLargestBits = gEntries[i].bits;
			}
		}
	}
	return true;
}

static short GetBit(const unsigned char *bits, long pos)
{
	return (bits[pos >> 3] >> (7 - (pos & 7))) & 1;
}

// The 8 bits from pos
static unsigned char Get8(const unsigned char *bits, long pos)
{
	const unsigned char	*p = bits + (pos >> 3);

	return (unsigned char)((((unsigned short)p[0] << 8) | p[1]) >> (8 - (pos & 7)));
}

// The next nibble, as the IWM frames the bits: zeros are skipped, a nibble is
// the 8 bits from a one. Returns the position after it, or -1 at the limit.
static long NextNibble(const unsigned char *bits, long pos, long limit, unsigned char *nibble, long *at)
{
	const unsigned char	*p = bits + (pos >> 3);

	// The zeros are skipped 8 bits at a time, looking at the 16 bits from pos
	for (;;)
	{
		unsigned short	window;

		if (pos + 8 > limit)
		{
			return -1;
		}
		window = (unsigned short)((((unsigned short)p[0] << 8) | p[1]) << (pos & 7));
		if (window & 0xFF00)
		{
			while (!(window & 0x8000))
			{
				window <<= 1;
				pos++;
			}
			break;
		}
		pos += 8;
		p++;
	}
	if (pos + 8 > limit)
	{
		return -1;
	}
	*at = pos;
	*nibble = Get8(bits, pos);
	return pos + 8;
}

// count nibbles from pos, which is at a one. Where they follow each other
// with no zeros between them, as in an address or data field, they are
// whole bytes from pos: that way first, as it is much faster.
static void FrameNibbles(const unsigned char *bits, long pos, short count, unsigned char *out)
{
	const unsigned char	*p = bits + (pos >> 3);
	short				shift = pos & 7;
	short				i;
	long				at;

	for (i = 0; i < count; i++)
	{
		out[i] = (unsigned char)((p[i] << shift) | (p[i + 1] >> (8 - shift)));
		if (!(out[i] & 0x80))
		{
			break;
		}
	}
	if (i == count)
	{
		return;
	}
	for (i = 0; i < count; i++)
	{
		pos = NextNibble(bits, pos, kMaxTrackBits + kWrapBits, &out[i], &at);
	}
}

static void PutBit(BitWriter *w, short bit)
{
	unsigned char	mask = 0x80 >> (w->pos & 7);

	if (bit)
	{
		w->base[w->pos >> 3] |= mask;
	}
	else
	{
		w->base[w->pos >> 3] &= ~mask;
	}
	w->pos++;
}

// Appends count bits of src from bit from, whole bytes at a time where it can
static void PutBits(BitWriter *w, const unsigned char *src, long from, long count)
{
	long	bytes;

	while (count > 0 && (w->pos & 7) != 0)
	{
		PutBit(w, GetBit(src, from));
		from++;
		count--;
	}
	bytes = count >> 3;
	if (bytes > 0)
	{
		const unsigned char	*s = src + (from >> 3);
		unsigned char		*d = w->base + (w->pos >> 3);
		short				shift = from & 7;
		long				i;

		if (shift == 0)
		{
			BlockMoveData(s, d, bytes);
		}
		else
		{
			for (i = 0; i < bytes; i++)
			{
				d[i] = (unsigned char)((s[i] << shift) | (s[i + 1] >> (8 - shift)));
			}
		}
		w->pos += bytes * 8;
		from += bytes * 8;
		count -= bytes * 8;
	}
	while (count > 0)
	{
		PutBit(w, GetBit(src, from));
		from++;
		count--;
	}
}

// The bits of entry index (track * 2 + side) in gTrackBits, followed by its
// first kWrapBits bits again, so that what crosses the end can be read straight
static Boolean LoadTrack(short index)
{
	BitWriter	w;
	long		bits = gEntries[index].bits;

	if (!ReadAt(gEntries[index].offset, (bits + 7) / 8, gTrackBits))
	{
		return false;
	}
	w.base = gTrackBits;
	w.pos = bits;
	PutBits(&w, gTrackBits, 0, kWrapBits);
	return true;
}

// 400K disk: 12, 11, 10, 9 and 8 sectors per track, 16 tracks each
static short SectorsOnTrack(short track)
{
	return 12 - track / 16;
}

// The third value of an address field: the side in bit 5, the track's bit 6
// in bit 0 (800K drive ERS 669-0452-A, the header field)
static short SideValue(short index)
{
	return ((index & 1) << 5) | (index >> 7);
}

// After an address mark at mark: the address field, then the data field. A
// data field is D5 AA AD, the sector, 699 nibbles of data, 4 of checksum, DE AA.
static Boolean ParseSector(short index, long *pos, long limit, long mark, TrackPlan *plan)
{
	unsigned char	n[5];
	unsigned char	last[3];
	long			at = 0;
	short			i;
	short			s = plan->sectors;
	short			track = index >> 1;

	last[1] = 0;
	last[2] = 0;

	for (i = 0; i < 5; i++)
	{
		*pos = NextNibble(gTrackBits, *pos, limit, &n[i], &at);
		if (*pos < 0)
		{
			return false;
		}
	}
	if (gDecode[n[0]] != (track & 63) || gDecode[n[2]] != SideValue(index) || gDecode[n[1]] >= kMaxSectors
		|| ((gDecode[n[0]] ^ gDecode[n[1]] ^ gDecode[n[2]] ^ gDecode[n[3]]) & 63) != gDecode[n[4]]
		|| s >= kMaxSectors)
	{
		return false;
	}
	plan->number[s] = gDecode[n[1]];
	plan->start[s] = mark;
	for (i = 0; i < 300; i++)
	{
		last[0] = last[1];
		last[1] = last[2];
		*pos = NextNibble(gTrackBits, *pos, limit, &last[2], &at);
		if (*pos < 0)
		{
			return false;
		}
		if (last[0] == 0xD5 && last[1] == 0xAA && last[2] == 0xAD)
		{
			break;
		}
	}
	if (i == 300)
	{
		return false;
	}
	plan->dataMark[s] = at - 16;
	for (i = 0; i < 1 + 699 + 4 + 2; i++)
	{
		last[0] = last[1];
		last[1] = last[2];
		// Nibbles that follow each other with no zeros between, as in a
		// data field, are read straight
		last[2] = Get8(gTrackBits, *pos);
		if ((last[2] & 0x80) && *pos + 8 <= limit)
		{
			*pos += 8;
			continue;
		}
		*pos = NextNibble(gTrackBits, *pos, limit, &last[2], &at);
		if (*pos < 0)
		{
			return false;
		}
	}
	if (last[1] != 0xDE || last[2] != 0xAA)
	{
		return false;
	}
	plan->end[s] = (*pos >= plan->bits) ? *pos - plan->bits : *pos;
	plan->sectors++;
	return true;
}

// Whether nibble, then the two nibbles from pos on, are D5 AA AD
static Boolean IsDataMark(unsigned char nibble, long pos, long limit)
{
	unsigned char	n[2];
	long			at;
	short			i;

	if (nibble != 0xD5)
	{
		return false;
	}
	for (i = 0; i < 2; i++)
	{
		pos = NextNibble(gTrackBits, pos, limit, &n[i], &at);
		if (pos < 0)
		{
			return false;
		}
	}
	return n[0] == 0xAA && n[1] == 0xAD;
}

// Keeps a sync area between sectors if it is long enough to work with
static void AddArea(TrackPlan *plan, long from, long end)
{
	if (end - from >= kMinArea && plan->areas < kMaxAreas)
	{
		plan->areaStart[plan->areas] = from;
		plan->areaLength[plan->areas] = end - from;
		plan->areas++;
	}
}

// Finds what can be read of track index in gTrackBits, in the order it
// passes: the sectors, and the sync areas between them. A track is standard
// if all its sectors are there, once each, and nothing else was found.
static void ParseTrack(short index, TrackPlan *plan)
{
	unsigned char	last[3];
	long			starts[3];
	long			limit;
	long			pos = 0;
	long			areaFrom = -1;
	long			areaEnd = 0;
	short			i;
	short			k;

	last[1] = 0;
	last[2] = 0;
	starts[1] = 0;
	starts[2] = 0;

	plan->bits = gEntries[index].bits;
	plan->sectors = 0;
	plan->areas = 0;
	plan->standard = true;
	limit = plan->bits + kWrapBits - 16;
	while (pos >= 0)
	{
		long	at;

		last[0] = last[1];
		last[1] = last[2];
		starts[0] = starts[1];
		starts[1] = starts[2];
		pos = NextNibble(gTrackBits, pos, limit, &last[2], &at);
		starts[2] = at;
		if (pos < 0)
		{
			break;
		}
		// A sync area: FF after FF, with two zeros between them or none
		if (last[2] == 0xFF && areaFrom >= 0 && (at == areaEnd || at == areaEnd + 2))
		{
			areaEnd = at + 8;
			continue;
		}
		// Not the sync between an address field and its data mark, which a
		// sector that doesn't parse may leave to this loop
		if (areaFrom >= 0 && !IsDataMark(last[2], pos, limit))
		{
			AddArea(plan, areaFrom, (at >= areaEnd + 2) ? areaEnd + 2 : areaEnd);
		}
		areaFrom = -1;
		if (last[2] == 0xFF && at < plan->bits)
		{
			areaFrom = at;
			areaEnd = at + 8;
			continue;
		}
		if (last[0] == 0xD5 && last[1] == 0xAA && last[2] == 0x96)
		{
			if (starts[0] >= plan->bits)
			{
				break;
			}
			if (!ParseSector(index, &pos, limit, starts[0], plan))
			{
				plan->standard = false;
			}
		}
	}
	// What the first area holds is part of the last one if it goes over the end
	if (plan->areas > 1)
	{
		long	over = plan->areaStart[plan->areas - 1] + plan->areaLength[plan->areas - 1] - plan->bits;

		while (plan->areas > 1 && plan->areaStart[0] < over)
		{
			for (i = 1; i < plan->areas; i++)
			{
				plan->areaStart[i - 1] = plan->areaStart[i];
				plan->areaLength[i - 1] = plan->areaLength[i];
			}
			plan->areas--;
		}
	}
	if (plan->sectors != SectorsOnTrack(index >> 1))
	{
		plan->standard = false;
	}
	for (i = 0; i < plan->sectors; i++)
	{
		for (k = i + 1; k < plan->sectors; k++)
		{
			if (plan->number[i] == plan->number[k])
			{
				plan->standard = false;
			}
		}
	}
}

// A sync group at pos: 1111111100, after two zeros
static Boolean IsGroupAt(long pos)
{
	return !GetBit(gTrackBits, pos - 2) && !GetBit(gTrackBits, pos - 1) && Get8(gTrackBits, pos) == 0xFF
		&& !GetBit(gTrackBits, pos + 8) && !GetBit(gTrackBits, pos + 9);
}

// The sync groups of an area that can be taken out: not in its first 16 bits
// nor in its last 24
static short CountGroups(long from, long length)
{
	long	p = from + kKeepBefore;
	long	last = from + length - kKeepAfter - kGroupBits;
	short	count = 0;

	while (p <= last)
	{
		if (IsGroupAt(p))
		{
			count++;
			p += kGroupBits;
		}
		else
		{
			p++;
		}
	}
	return count;
}

// Appends a sync area with its first remove groups taken out
static void CopyGap(BitWriter *w, long from, long length, short remove)
{
	long	p = from + kKeepBefore;
	long	last = from + length - kKeepAfter - kGroupBits;
	long	copied = from;

	while (remove > 0 && p <= last)
	{
		if (!IsGroupAt(p))
		{
			p++;
			continue;
		}
		PutBits(w, gTrackBits, copied, p - copied);
		copied = p + kGroupBits;
		remove--;
		p += kGroupBits;
	}
	PutBits(w, gTrackBits, copied, from + length - copied);
}

// Appends count bits of the track from bit from on, going round its end
static void CopyTrackBits(BitWriter *w, long from, long count)
{
	long	n = gPlan->bits;

	while (from >= n)
	{
		from -= n;
	}
	while (count > 0)
	{
		long	part = n - from;

		if (part > count)
		{
			part = count;
		}
		PutBits(w, gTrackBits, from, part);
		count -= part;
		from = 0;
	}
}

// The nibbles of the track that follow a one, where zeros can go in front of
// them. Elapse is called as it goes: this takes more than a timer 2 wrap.
static long CountPlaces(void)
{
	long			n = gPlan->bits;
	long			pos = 0;
	long			places = 0;
	long			at;
	unsigned char	nibble;

	while ((pos = NextNibble(gTrackBits, pos, n, &nibble, &at)) >= 0)
	{
		if (at > 0 && GetBit(gTrackBits, at - 1))
		{
			places++;
			if ((places & 63) == 0)
			{
				(void)Elapse(0);
			}
		}
	}
	return places;
}

// Appends the track with zeros spread in front of the nibbles that follow a
// one, at most two in a row: the IWM skips zeros before a nibble (IWM
// specification rev 19), so it reads the same nibbles
static void StretchTrack(BitWriter *w, long zeros)
{
	long			n = gPlan->bits;
	long			places = CountPlaces();
	long			pos = 0;
	long			copied = 0;
	long			added = 0;
	long			k = 0;
	long			at;
	unsigned char	nibble;

	while ((pos = NextNibble(gTrackBits, pos, n, &nibble, &at)) >= 0)
	{
		long	more;

		if (at == 0 || !GetBit(gTrackBits, at - 1))
		{
			continue;
		}
		k++;
		if ((k & 63) == 0)
		{
			(void)Elapse(0);
		}
		more = k * zeros / places - added;
		if (more > 0)
		{
			PutBits(w, gTrackBits, copied, at - copied);
			copied = at;
			added += more;
			while (more-- > 0)
			{
				PutBit(w, 0);
			}
		}
	}
	PutBits(w, gTrackBits, copied, n - copied);
}

// Makes the bits to write for a turn of gReport.cells cells, in gStream. Only
// standard sync groups (1111111100) in sync areas between sectors are taken
// out, when the turn is shorter than the track; all the other bits are
// written as they are. The write starts in the longest sync area, and ends
// with more sync groups over its start: a longer turn only makes that area
// longer. Returns false if the turn is out of range.
static Boolean BuildStream(void)
{
	TrackPlan	*p = gPlan;
	long		n = p->bits;
	long		d = gReport.cells - n;
	// Static: on the stack, GCC 16.1 (m68k, -O2) stored length[] 728 bytes too low
	static long		at[kMaxAreas];
	static long		from[kMaxAreas];
	static long		length[kMaxAreas];
	static long		size[kMaxAreas];
	static short	most[kMaxAreas];
	static short	remove[kMaxAreas];
	short		count = 0;
	long		start = 0;
	long		room = 0;
	long		left = 0;
	long		pos;
	long		total;
	BitWriter	w;
	short		z = -1;
	short		i;
	short		j;

	if (d > n / 12 || d < -n / 12)
	{
		gReport.result = kBadTurn;
		return false;
	}

	// The write starts at a sync group of the longest area, kStartRoom bits
	// before its end if it is long enough: what the end of the write covers
	// again falls on those
	for (i = 0; i < p->areas; i++)
	{
		if (z < 0 || p->areaLength[i] > p->areaLength[z])
		{
			z = i;
		}
	}
	if (z >= 0)
	{
		long	zFrom = p->areaStart[z];
		long	zEnd = zFrom + p->areaLength[z];

		start = zEnd - kStartRoom;
		if (start < zFrom + kKeepBefore)
		{
			start = zFrom + kKeepBefore;
		}
		while (start + kGroupBits <= zEnd && !IsGroupAt(start))
		{
			start++;
		}
		if (start + kGroupBits > zEnd)
		{
			start = zFrom;
		}
		room = zEnd - start;
	}

	// The areas in the order the write meets them, from start on (positions
	// past the track's end stand for the next turn); the longest one's part
	// before start comes last
	for (i = 0; i < p->areas; i++)
	{
		long	u = p->areaStart[i];
		long	len = p->areaLength[i];

		if (i == z)
		{
			u += n;
			len = start - p->areaStart[i];
		}
		else if (u < start)
		{
			u += n;
		}
		for (j = count; j > 0 && at[j - 1] > u; j--)
		{
			at[j] = at[j - 1];
			from[j] = from[j - 1];
			length[j] = length[j - 1];
			size[j] = size[j - 1];
		}
		at[j] = u;
		from[j] = (u >= n) ? u - n : u;
		length[j] = len;
		size[j] = p->areaLength[i];
		count++;
	}

	// The turn is shorter than the track: sync groups come out, one at a
	// time from the longest area, none of which gets shorter than kAreaKeep
	if (d < -kNoEditBits)
	{
		left = (-d - kNoEditBits + kGroupBits - 1) / kGroupBits;
	}
	for (i = 0; i < count; i++)
	{
		long	spare = (size[i] - kAreaKeep) / kGroupBits;

		remove[i] = 0;
		most[i] = (spare > 0 && left > 0) ? CountGroups(from[i], length[i]) : 0;
		if (most[i] > spare)
		{
			most[i] = (short)spare;
		}
	}
	gReport.removed = 0;
	while (left > 0)
	{
		short	k = -1;

		for (i = 0; i < count; i++)
		{
			if (remove[i] < most[i] && (k < 0 || size[i] - remove[i] * (long)kGroupBits
				> size[k] - remove[k] * (long)kGroupBits))
			{
				k = i;
			}
		}
		if (k < 0)
		{
			break;
		}
		remove[k]++;
		gReport.removed++;
		left--;
	}

	// No sync area, and the turn is longer: zeros between the nibbles
	gReport.stretched = 0;
	if (z < 0 && d > 0)
	{
		long	places = CountPlaces();

		gReport.stretched = (d < 2 * places) ? d : 2 * places;
	}

	// tail: bits written after the track, over the start, so that the write
	// ends kOverlapBits after where it started, in whole bytes; less 0.1 % of
	// the turn, should the disk turn a little faster than when it was timed
	gReport.tail = kOverlapBits + d - gReport.stretched + gReport.removed * kGroupBits - gReport.cells / 1000;
	if (gReport.tail < 16)
	{
		gReport.tail = 16;
	}
	total = n + gReport.stretched - gReport.removed * kGroupBits + gReport.tail;
	gReport.tail += (8 - (total & 7)) & 7;
	total = n + gReport.stretched - gReport.removed * kGroupBits + gReport.tail;
	if (total / 8 + 2 > gStreamSize)
	{
		gReport.result = kTooBig;
		return false;
	}
	gReport.spill = n + gReport.stretched - gReport.removed * kGroupBits - gReport.cells;
	gReport.overrun = gReport.spill + gReport.tail - room;
	gReport.start = (start >= n) ? start - n : start;
	gReport.startArea = (z >= 0) ? p->areaLength[z] : 0;

	w.base = gStream;
	w.pos = 0;
	pos = start;
	gReport.edits = 0;
	if (gReport.stretched > 0)
	{
		StretchTrack(&w, gReport.stretched);
	}
	else
	{
		for (i = 0; i < count; i++)
		{
			CopyTrackBits(&w, pos, at[i] - pos);
			CopyGap(&w, from[i], length[i], remove[i]);
			pos = at[i] + length[i];
			if (remove[i] > 0)
			{
				gEditAt[gReport.edits] = from[i];
				gEditGroups[gReport.edits] = remove[i];
				gReport.edits++;
			}
		}
		CopyTrackBits(&w, pos, start + n - pos);
	}
	if (z >= 0)
	{
		// More sync groups, as the area before start ends with one
		for (pos = 0; pos + kGroupBits <= gReport.tail; pos += kGroupBits)
		{
			PutBits(&w, kSyncGroup, 0, kGroupBits);
		}
		PutBits(&w, kSyncGroup, 0, gReport.tail - pos);
	}
	else
	{
		// No sync area: the track's first bits again
		PutBits(&w, gStream, 0, gReport.tail);
	}
	gReport.bytes = w.pos / 8;
	return true;
}

// Which drive gDrive is, and so the IWM's drive select (/ENBL1 internal,
// /ENBL2 external) and, on the SE, VIA PA4. The Disk Driver's control call 23
// tells where a drive is (Inside Macintosh V-470); the Plus's driver doesn't
// have it, and numbers its internal drive 1 and its external drive 2 (V-469).
// The SE's PA4 enables the lower internal drive when high, the optional upper
// one when low (Guide to the Macintosh Family Hardware, 2nd edition, table 4-3).
static Boolean FindDrive(void)
{
	static const unsigned char	kInternal[] = "\pthe internal drive";
	static const unsigned char	kLower[] = "\pthe lower internal drive";
	static const unsigned char	kUpper[] = "\pthe upper internal drive";
	static const unsigned char	kExternal[] = "\pthe external drive";
	ParamBlockRec				control;
	char						*p = (char *)&control;
	long						info = 0;
	Boolean						external;
	Boolean						secondary;
	short						i;

	for (i = 0; i < (short)sizeof(control); i++)
	{
		p[i] = 0;
	}
	control.cntrlParam.ioCRefNum = kSonyRefNum;
	control.cntrlParam.ioVRefNum = gDrive;
	control.cntrlParam.csCode = kDriveInfo;
	AddText("Drive ");
	AddDecimal(gDrive);
	if (PBControlSync(&control) == noErr)
	{
		BlockMoveData(control.cntrlParam.csParam, &info, sizeof(info));
		AddText(", the Disk Driver's drive information ");
		AddHex((unsigned char)(info >> 8));
		AddHex((unsigned char)info);
		AddText("\n");
		// Bit 8: external; bit 9: SCSI; bit 11: secondary
		if (info & 0x0200)
		{
			Say("The disk is on a SCSI drive, not on a floppy disk drive. Nothing was written.\n");
			return false;
		}
		external = (info & 0x0100) != 0;
		secondary = (info & 0x0800) != 0;
	}
	else if (gDrive == 1 || gDrive == 2)
	{
		AddText(", no drive information from the Disk Driver\n");
		external = gDrive == 2;
		secondary = false;
	}
	else
	{
		Say("The disk is in drive ");
		SayDecimal(gDrive);
		Say(", which this program doesn't know. Nothing was written.\n");
		return false;
	}
	gDriveSel = -1;
	if (external)
	{
		gSelect = kExtDrive;
		gDriveName = kExternal;
	}
	else if (!secondary)
	{
		gSelect = kIntDrive;
		gDriveName = kInternal;
		if (gIsSE)
		{
			gDriveSel = 1;
			gDriveName = kLower;
		}
	}
	else if (gIsSE)
	{
		gSelect = kIntDrive;
		gDriveSel = 0;
		gDriveName = kUpper;
	}
	else
	{
		Say("The disk is in a second internal drive, which only the SE can have. Nothing was written.\n");
		return false;
	}
	return true;
}

// The Disk Driver's drive status of drive number drive: diskInPlace, 0 if no
// disk, 1 or 2 with a disk, -4 to -1 just after an eject (Inside Macintosh
// II-215)
static short DiskInPlace(short drive)
{
	ParamBlockRec	control;
	DrvSts			status;
	char			*p = (char *)&control;
	short			i;

	for (i = 0; i < (short)sizeof(control); i++)
	{
		p[i] = 0;
	}
	control.cntrlParam.ioCRefNum = kSonyRefNum;
	control.cntrlParam.ioVRefNum = drive;
	control.cntrlParam.csCode = kDriveStatus;
	if (PBStatusSync(&control) != noErr)
	{
		return 0;
	}
	BlockMoveData(control.cntrlParam.csParam, &status, sizeof(status));
	return status.diskInPlace;
}

// Waits for a disk that isn't mounted in a floppy disk drive, and takes that
// drive. A disk put in while MOOFWrite runs isn't mounted: the system mounts a
// disk when GetNextEvent returns its disk-inserted event (Inside Macintosh
// II-86), and neither MOOFWrite nor ModalDialog (I-416) asks for one; its
// event is thrown away. A key or a click gives up. disk counts the disks
// written from 1, as the same image can be written to one after the other.
static Boolean WaitForDisk(short disk)
{
	short			drives[kMaxDrives];
	short			count = 0;
	DriveElement	*q;
	EventRecord		event;
	short			i;

	for (q = *(DriveElement **)kLMDrvQHead; q && count < kMaxDrives; q = q->next)
	{
		if (q->refNum == kSonyRefNum)
		{
			drives[count] = q->number;
			count++;
		}
	}
	if (count == 0)
	{
		Say("No floppy disk drive. Nothing was written.\n");
		return false;
	}
	EjectMounted();
	if (disk > 1)
	{
		ScreenText("\nPut another disk in a drive to write the same image again. A key or a\n");
		ScreenText("click quits.\n");
	}
	else
	{
		ScreenText("Put the disk to write in a drive: it won't be mounted, and needn't be\n");
		ScreenText("formatted. A key or a click quits.\n");
	}
	FlushEvents(keyDownMask | autoKeyMask | mDownMask, 0);
	for (;;)
	{
		SystemTask();
		if (GetNextEvent(everyEvent & ~diskMask, &event))
		{
			if (event.what == updateEvt && (WindowPtr)event.message == gWindow)
			{
				BeginUpdate(gWindow);
				DrawScreen();
				EndUpdate(gWindow);
			}
			else if (event.what == keyDown || event.what == mouseDown)
			{
				Say(disk > 1 ? "Quit.\n" : "Quit: nothing was written.\n");
				return false;
			}
		}
		for (i = 0; i < count; i++)
		{
			short	inPlace = DiskInPlace(drives[i]);

			if (inPlace > 0 && inPlace < 8 && !IsMounted(drives[i]))
			{
				gDrive = drives[i];
				FlushEvents(diskMask, 0);
				return true;
			}
		}
	}
}

// Whether a volume of drive number drive is mounted
static Boolean IsMounted(short drive)
{
	HParamBlockRec	pb;
	short			index;

	for (index = 1; index < 100; index++)
	{
		char	*p = (char *)&pb;
		short	i;

		for (i = 0; i < (short)sizeof(pb); i++)
		{
			p[i] = 0;
		}
		pb.volumeParam.ioVolIndex = index;
		if (PBHGetVInfoSync(&pb) != noErr)
		{
			return false;
		}
		if (pb.volumeParam.ioVDrvInfo == drive && pb.volumeParam.ioVDRefNum == kSonyRefNum)
		{
			return true;
		}
	}
	return false;
}

// Ejects the floppy disks that are mounted, which MOOFWrite can't write, so
// that the disk to write can be put back in: each volume is flushed and
// unmounted first. A volume with open files, such as the startup disk or the
// one holding the image, can't be unmounted (fBsyErr) and stays.
static void EjectMounted(void)
{
	HParamBlockRec	pb;
	short			drives[kMaxDrives];
	Str32			names[kMaxDrives];
	short			count = 0;
	short			index;
	short			k;

	for (index = 1; index < 100 && count < kMaxDrives; index++)
	{
		char	*p = (char *)&pb;
		short	i;

		for (i = 0; i < (short)sizeof(pb); i++)
		{
			p[i] = 0;
		}
		pb.volumeParam.ioNamePtr = names[count];
		pb.volumeParam.ioVolIndex = index;
		if (PBHGetVInfoSync(&pb) != noErr)
		{
			break;
		}
		if (pb.volumeParam.ioVDRefNum == kSonyRefNum && pb.volumeParam.ioVDrvInfo != 0)
		{
			drives[count] = pb.volumeParam.ioVDrvInfo;
			count++;
		}
	}
	// By drive number, which the File Manager takes for the volume on it
	// (Inside Macintosh II-89)
	for (k = 0; k < count; k++)
	{
		ParamBlockRec	v;
		char			*p = (char *)&v;
		short			i;

		for (i = 0; i < (short)sizeof(v); i++)
		{
			p[i] = 0;
		}
		v.volumeParam.ioVRefNum = drives[k];
		(void)PBFlushVolSync(&v);
		v.volumeParam.ioVRefNum = drives[k];
		Say("\"");
		SayText(names[k]);
		if (PBUnmountVol(&v) != noErr)
		{
			Say("\" is in use: it can't be written.\n");
			continue;
		}
		EjectDisk(drives[k]);
		Say("\" was mounted: ejected. Put it back in to write it.\n");
	}
}

// The alert: Cancel is item 1, the default
static Boolean Confirm(void)
{
	short	item;

	ParamText((ConstStringPtr)"\p", gMoofName, gDriveName, NULL);
	InitCursor();
	// No click or key from before the alert counts as an answer
	FlushEvents(mDownMask | mUpMask | keyDownMask | autoKeyMask, 0);
	item = CautionAlert(kConfirmAlert, NULL);
	DrawScreen();
	return item == kConfirmWrite;
}

// Ejects the disk of the drive, given by its drive number
static void EjectDisk(short drive)
{
	ParamBlockRec	pb;
	char			*p = (char *)&pb;
	short			i;

	for (i = 0; i < (short)sizeof(pb); i++)
	{
		p[i] = 0;
	}
	pb.volumeParam.ioVRefNum = drive;
	(void)PBEject(&pb);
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

// Adds the VIA clocks since the last call to gBorrowed, and returns it. The
// timer wraps every 65536 clocks (84 ms): when more time may have gone by,
// expected (in VIA clocks) tells how many times.
static unsigned long Elapse(unsigned long expected)
{
	unsigned short	now;
	unsigned long	low;

	now = ReadTimer2();
	low = (unsigned short)(gTimerLast - now);
	gTimerLast = now;
	if (expected > low + 32768)
	{
		low += (expected - low + 32768) & 0xFFFF0000UL;
	}
	gBorrowed += low;
	return gBorrowed;
}

// Takes timer 2 from the Time Manager, interrupts masked: its interrupt off,
// whether its flag was set, its count. It then counts from $FFFF.
static void BorrowTimer(void)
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
}

// Gives it back with the count it had less the time used, or 1 if its
// interrupt was due, so the Time Manager gets it about when it expected
static void ReturnTimer(void)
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
}

// Waits this many VIA clocks
static void WaitClocks(unsigned long clocks)
{
	unsigned long	start = Elapse(0);

	while (Elapse(0) - start < clocks)
	{
	}
}

// SEL, VIA PA5
static void SetSel(Boolean high)
{
	if (high)
	{
		gVia[kViaBufA] |= kViaHeadSel;
	}
	else
	{
		gVia[kViaBufA] &= ~kViaHeadSel;
	}
}

// Puts SEL, CA2, CA1, CA0 to a sense register; CA0 and CA1 go high before SEL
// changes, and LSTRB stays low (Inside Macintosh III-35)
static void SelectRegister(short reg)
{
	(void)gIwm[kPh3L];
	(void)gIwm[kPh0H];
	(void)gIwm[kPh1H];
	SetSel((reg & 8) != 0);
	(void)gIwm[(reg & 1) ? kPh0H : kPh0L];
	(void)gIwm[(reg & 2) ? kPh1H : kPh1L];
	(void)gIwm[(reg & 4) ? kPh2H : kPh2L];
}

// The IWM status register: Q7L, Q6H, read Q7L, then Q6L back to reading
static unsigned char ReadStatus(void)
{
	unsigned char	status;

	(void)gIwm[kQ7L];
	(void)gIwm[kQ6H];
	status = gIwm[kQ7L];
	(void)gIwm[kQ6L];
	return status;
}

// A sense register: bit 7 of the status register
static Boolean Sense(short reg)
{
	SelectRegister(reg);
	return (ReadStatus() & 0x80) != 0;
}

// Sets a command latch of the drive to value: CA0 CA1 high, SEL low, the
// latch's CA0 CA1, CA2 = the value, then LSTRB high for a few microseconds
// (at least 1, at most 1000) and low again
static void SendCommand(short command, Boolean value)
{
	(void)gIwm[kPh3L];
	(void)gIwm[kPh0H];
	(void)gIwm[kPh1H];
	SetSel(false);
	(void)gIwm[(command & 1) ? kPh0H : kPh0L];
	(void)gIwm[(command & 2) ? kPh1H : kPh1L];
	(void)gIwm[value ? kPh2H : kPh2L];
	(void)gIwm[kPh3H];
	(void)gIwm[kPh3H];
	(void)gIwm[kPh3H];
	(void)gIwm[kPh3H];
	(void)gIwm[kPh3L];
}

// Waits until a sense register reads value, or this many VIA clocks
static Boolean WaitSense(short reg, Boolean value, unsigned long clocks)
{
	unsigned long	start = Elapse(0);

	while (Sense(reg) != value)
	{
		if (Elapse(0) - start > clocks)
		{
			return false;
		}
	}
	return true;
}

// Enables the drive and checks it: there, with a disk, double-sided (an 800K
// drive or a SuperDrive, which keep their own speed), not locked; then turns
// its motor on if it is off, and waits for /READY.
static Boolean StartDrive(void)
{
	unsigned char	status;

	(void)gIwm[kQ7L];
	(void)gIwm[kQ6L];
	(void)gIwm[kPh3L];
	(void)gIwm[gSelect];
	if (gDriveSel >= 0)
	{
		gVia[kViaBufA] = gDriveSel ? (gVia[kViaBufA] | kViaDriveSel) : (gVia[kViaBufA] & ~kViaDriveSel);
	}
	(void)gIwm[kMotorOn];
	status = ReadStatus();
	gReport.status = status;
	if (!(status & 0x20) || (status & 0x03) != 0x03)
	{
		gReport.result = kBadMode;
		return false;
	}
	if (Sense(kRegDriveIn))
	{
		gReport.result = kNoDrive;
		return false;
	}
	if (Sense(kRegDiskIn))
	{
		gReport.result = kNoDisk;
		return false;
	}
	if (!Sense(kRegSingleSide))
	{
		gReport.result = kSingleSided;
		return false;
	}
	if (!Sense(kRegWriteProtect))
	{
		gReport.result = kLocked;
		return false;
	}
	if (Sense(kRegMotorOn))
	{
		return StartMotor();
	}
	if (!WaitSense(kRegReady, false, kReadyWait))
	{
		gReport.result = kNotReady;
		return false;
	}
	return true;
}

// Turns the motor on and waits for /READY: low within 600 ms, with the motor
// at speed; it may still be low up to 50 ms after the motor last went off
// (ERS 669-0452-A, 3.4.4, T1 and T4). Twice if need be.
static Boolean StartMotor(void)
{
	unsigned long	start = Elapse(0);
	short			tries;

	for (tries = 0; tries < 2; tries++)
	{
		SendCommand(kCmdMotorOn, false);
		gReport.spinUps++;
		WaitClocks(kReadyValid);
		if (WaitSense(kRegReady, false, kReadyWait))
		{
			gReport.spinVia = Elapse(0) - start;
			return true;
		}
	}
	gReport.result = kNotReady;
	return false;
}

// Times turns by /TACH until three in a row are within 0.05 % of each
// other, kSettleTurns at most. /READY comes before the speed is steady: on a
// real SE, a turn timed right after a motor start came out up to 1.1 % long,
// and the first track of a zone 0.15 to 0.28 % short.
static void SettleSpeed(void)
{
	unsigned long	start = Elapse(0);
	long			last = 0;
	short			steady = 0;
	short			turns;

	for (turns = 1; turns <= kSettleTurns; turns++)
	{
		long	diff;

		if (!MeasureTach())
		{
			break;
		}
		diff = gReport.tachVia - last;
		if (diff < 0)
		{
			diff = -diff;
		}
		last = gReport.tachVia;
		gReport.unsteady = diff;
		steady = (turns > 1 && diff <= last / 2000) ? steady + 1 : 0;
		if (steady == 2)
		{
			gReport.unsteady = 0;
			break;
		}
	}
	gReport.settleTurns = turns;
	gReport.settleVia = Elapse(0) - start;
}

// One track in the direction set: /STEP low, the drive sets it high again
// when it has counted it, then /READY low when the head has settled
static Boolean Step(void)
{
	SendCommand(kCmdStep, false);
	if (!WaitSense(kRegStep, true, 50 * kViaMs))
	{
		return false;
	}
	WaitClocks(kViaMs);
	return WaitSense(kRegReady, false, kStepWait);
}

// Steps out until /TK0, then sets the direction inward. /DIRTN only changes
// with the head settled.
static Boolean Recalibrate(void)
{
	short	i;

	SendCommand(kCmdDirection, true);
	for (i = 0; i < 90 && Sense(kRegTrack0); i++)
	{
		if (!Step())
		{
			gReport.result = kStepFailed;
			return false;
		}
	}
	if (Sense(kRegTrack0))
	{
		gReport.result = kNoTrack0;
		return false;
	}
	SendCommand(kCmdDirection, false);
	gHead = 0;
	gCalibrated = true;
	return true;
}

// Steps in to the track, from track 0 if it is behind
static Boolean SeekTo(short track)
{
	if (!gCalibrated || track < gHead)
	{
		if (!Recalibrate())
		{
			return false;
		}
	}
	SendCommand(kCmdDirection, false);
	while (gHead < track)
	{
		if (!Step())
		{
			gReport.result = kStepFailed;
			return false;
		}
		gHead++;
	}
	return true;
}

// Reads an address field: 1 if it is of this track on side 0, -1 if not, 0
// if there is none (a blank disk, or one formatted for another drive)
static short CheckTrack(void)
{
	unsigned char	fields[5];

	if (FindAddress(gQ6L, fields, 2000) != 0)
	{
		return 0;
	}
	if (gDecode[fields[0]] == (gTrack & 63) && gDecode[fields[2]] == (gTrack >> 6))
	{
		return 1;
	}
	return -1;
}

// The time of a turn from /TACH, 60 pulses a turn (ERS 669-0452-A,
// 3.2.4.11): from an edge to the 120th edge after it. A half pulse is 1.3 ms
// at most (394 rpm).
static Boolean MeasureTach(void)
{
	unsigned long	start = 0;
	unsigned long	last;
	Boolean			level;
	short			edges;

	gReport.tachVia = 0;
	SelectRegister(kRegTach);
	level = (ReadStatus() & 0x80) != 0;
	for (edges = -1; edges < 120; edges++)
	{
		last = Elapse(0);
		while (((ReadStatus() & 0x80) != 0) == level)
		{
			if (Elapse(0) - last > 20 * kViaMs)
			{
				return false;
			}
		}
		level = !level;
		if (edges < 0)
		{
			start = Elapse(0);
		}
	}
	gReport.tachVia = Elapse(0) - start;
	return true;
}

// The time of a turn, between two passes of an address field, and the time
// of the data fields that pass in between: each is 706 nibbles of 8 cells
// from its AD to its last AA. The first gives the cells of the turn at the
// IWM's clock, the second as the disk holds them.
static Boolean MeasureTurn(void)
{
	unsigned char	fields[5];
	unsigned long	start;
	short			first;
	short			i;

	gReport.turnVia = 0;
	gDataVia = 0;
	gDataFields = 0;
	if (FindAddress(gQ6L, fields, 2000) != 0)
	{
		return false;
	}
	start = Elapse(0);
	first = fields[1];
	for (i = 0; i < 2 * kMaxSectors + 2; i++)
	{
		unsigned long	now;
		long			clocks;

		clocks = TimeDataField(gQ6L, gVia, gNibbles, 400);
		if (clocks > 0 && gNibbles[704] == 0xDE && gNibbles[705] == 0xAA)
		{
			gDataVia += clocks;
			gDataFields++;
		}
		if (FindAddress(gQ6L, fields, 2000) != 0)
		{
			return false;
		}
		now = Elapse(0);
		if (gDecode[fields[0]] != (gTrack & 63))
		{
			return false;
		}
		if (fields[1] == first)
		{
			gReport.turnVia = now - start;
			break;
		}
	}
	if (gReport.turnVia == 0)
	{
		return false;
	}
	// A cell is 16 clocks of the 7.8336 MHz clock (IWM: 2 us cells), 1.6 VIA clocks
	gReport.timeCells = gReport.turnVia * 5 / 8;
	gReport.dataCells = 0;
	if (gDataFields > 0)
	{
		unsigned long	cell = gDataVia * 10000UL / (5648UL * gDataFields);

		gReport.dataCells = gReport.turnVia * 10000UL / cell;
	}
	gReport.cells = gCellsFromData ? gReport.dataCells : gReport.timeCells;
	return gReport.cells > 0;
}

// The turn from /TACH alone, on a track without address fields. Not in the
// emulator mode, which needs data fields.
static Boolean TurnFromTach(void)
{
	gReport.turnVia = gReport.tachVia;
	gReport.timeCells = gReport.turnVia * 5 / 8;
	gReport.dataCells = 0;
	gReport.cells = gCellsFromData ? 0 : gReport.timeCells;
	return gReport.cells > 0;
}

// Reads an address field on the track written before this one, with the head
// still on it: side 0 of the cylinder before for side 0, side 0 of this one
// for side 1. Not on the first track of a speed zone, nor after a motor
// start: the time from it to the write must be at this track's speed.
static void FindReference(void)
{
	short			track = gSide ? gTrack : gTrack - 1;
	TrackPlan		*ref;
	unsigned char	fields[5];
	short			i;

	gReport.refTrack = track;
	if (track < 0 || !gCalibrated || gHead != track || gReport.spinUps > 0
		|| (gSide == 0 && gTrack % 16 == 0))
	{
		return;
	}
	ref = &gPlans[track * 2];
	if (ref->sectors == 0)
	{
		return;
	}
	SelectRegister(kRegReadHead0);
	WaitClocks(kViaMs);
	if (FindAddress(gQ6L, fields, 2000) != 0)
	{
		return;
	}
	gRefTime = Elapse(0);
	if (gDecode[fields[0]] != (track & 63))
	{
		return;
	}
	for (i = 0; i < ref->sectors && ref->number[i] != gDecode[fields[1]]; i++)
	{
	}
	if (i == ref->sectors)
	{
		return;
	}
	// FindAddress returns after the mark and 5 nibbles: 64 bits from its D5
	gRefBit = ref->start[i] + 64;
	gRefBits = ref->bits;
	if (gRefBit >= gRefBits)
	{
		gRefBit -= gRefBits;
	}
	gReport.refSector = gDecode[fields[1]];
	gReport.aligned = true;
}

// pos of bits as VIA clocks of a turn, in 32 bits: pos / 8 * turn is below
// 2^32 for 80000 bits and 160000 clocks (394 rpm)
static unsigned long ScaleToTurn(long pos, long bits, unsigned long turn)
{
	return (unsigned long)(pos >> 3) * turn / (unsigned long)(bits >> 3);
}

// Waits until the stream's first bit, gReport.start of the image's track, is
// at its angle from the reference, as the image has them
static void WaitForAngle(void)
{
	unsigned long	turn = gReport.turnVia;
	unsigned long	ref;
	unsigned long	target;
	unsigned long	now;

	if (turn == 0)
	{
		gReport.aligned = false;
		return;
	}
	ref = ScaleToTurn(gRefBit, gRefBits, turn);
	target = ScaleToTurn(gReport.start, gPlan->bits, turn);
	now = (ref + (Elapse(0) - gRefTime) % turn) % turn;
	gReport.angleWait = (target + turn - now) % turn;
	WaitClocks(gReport.angleWait);
}

// The work on a track, interrupts masked, timer 2 borrowed
static long TrackWork(void)
{
	unsigned long	before;
	long			nibbles;

	gReport.result = kTrackOk;
	gReport.refSector = -1;
	if (!StartDrive())
	{
		return 0;
	}
	// A second try: back to the track before, for its reference
	if (gAgain && gSide == 0 && gTrack > 0 && gHead == gTrack && !SeekTo(gTrack - 1))
	{
		return 0;
	}
	if (!gErase)
	{
		FindReference();
	}
	if (!SeekTo(gTrack))
	{
		return 0;
	}
	// The drive changes its speed on the first track of a zone
	if (gReport.spinUps > 0 || (gSide == 0 && gTrack % 16 == 0 && gTrack > 0))
	{
		SettleSpeed();
	}
	if (gErase)
	{
		return EraseSide();
	}
	if (gSide == 0)
	{
		short	check;

		SelectRegister(kRegReadHead0);
		WaitClocks(kViaMs);
		check = CheckTrack();
		if (check < 0)
		{
			gCalibrated = false;
			if (!SeekTo(gTrack))
			{
				return 0;
			}
			SelectRegister(kRegReadHead0);
			WaitClocks(kViaMs);
			check = CheckTrack();
			if (check < 0)
			{
				gReport.result = kWrongTrack;
				return 0;
			}
		}
		if (!MeasureTach())
		{
			gReport.result = kNoTurn;
			return 0;
		}
		SelectRegister(kRegReadHead0);
		WaitClocks(kViaMs);
		// Address fields that don't read twice in a turn, as on a worn disk,
		// or one whose media the drive doesn't write well: /TACH alone
		if (!(check > 0 && MeasureTurn()))
		{
			gReport.tachOnly = check > 0;
			if (!TurnFromTach())
			{
				gReport.result = kNoTurn;
				return 0;
			}
		}
		gTurnVia = gReport.turnVia;
		gTachVia = gReport.tachVia;
		gTimeCells = gReport.timeCells;
		gDataCells = gReport.dataCells;
		gCells = gReport.cells;
	}
	else if (gReport.spinUps > 0 || gAgain)
	{
		// The motor started again since side 0 was timed, or this is a second
		// try: this side's turn, from its address fields if it has any
		if (!MeasureTach())
		{
			gReport.result = kNoTurn;
			return 0;
		}
		SelectRegister(kRegReadHead1);
		WaitClocks(kViaMs);
		if (!MeasureTurn() && !TurnFromTach())
		{
			gReport.result = kNoTurn;
			return 0;
		}
		gReport.retimed = true;
	}
	else
	{
		// Side 1 turns with side 0, which was timed before it was written
		gReport.turnVia = gTurnVia;
		gReport.timeCells = gTimeCells;
		gReport.dataCells = gDataCells;
		gReport.cells = gCells;
	}
	if (!BuildStream())
	{
		return 0;
	}
	if (!Sense(kRegWriteProtect))
	{
		gReport.result = kLocked;
		return 0;
	}
	before = Elapse(0);
	if (!WaitSense(kRegReady, false, kReadyWait))
	{
		gReport.result = kNotReady;
		return 0;
	}
	gReport.readyVia = Elapse(0) - before;
	// The head, which takes 100 us at most to settle after SEL changes
	SelectRegister(gSide ? kRegReadHead1 : kRegReadHead0);
	WaitClocks(kViaMs / 4);
	if (gReport.aligned)
	{
		WaitForAngle();
	}
	before = Elapse(0);
	switch (WriteTrack(gIwm, gStream, gReport.bytes, &gReport.written))
	{
		case 1:
			gReport.result = kUnderrun;
			break;
		case 2:
			gReport.result = kWriteRefused;
			break;
		case 3:
			gReport.result = kStuck;
			break;
	}
	// 8 cells of 1.6 VIA clocks a byte
	gReport.writeVia = Elapse(gReport.written * 64 / 5) - before;
	if (gReport.result != kTrackOk)
	{
		return 0;
	}
	// The write gate goes off 620 us at least before a step; and a turn and a
	// sector more of what was written
	WaitClocks(kViaMs);
	nibbles = gPlan->bits / 8 + 900;
	gNibbleCount = (ReadNibbles(gQ6L, gNibbles, nibbles) == 0) ? nibbles : 0;
	(void)Elapse(nibbles * 13);
	CheckSpeed(gReport.tachVia > 0 ? gReport.tachVia : gTachVia);
	return 0;
}

// A turn by /TACH after the write: if it is more than 0.1 % off the one
// timed before, the disk turned at another speed while it was written
static void CheckSpeed(long before)
{
	long	timed = gReport.tachVia;
	long	diff;

	if (before <= 0 || !MeasureTach())
	{
		gReport.tachVia = timed;
		return;
	}
	gReport.afterVia = gReport.tachVia;
	gReport.tachVia = timed;
	diff = gReport.afterVia - before;
	if (diff < 0)
	{
		diff = -diff;
	}
	gReport.moved = diff > before / 1000;
}

// Side 1 of a one-sided image: a turn and a byte of zeros, no flux
// transitions, as on an unformatted side
static long EraseSide(void)
{
	long	i;

	gReport.erased = true;
	gReport.bytes = (gCells + 8) / 8 + 1;
	if (gCells <= 0 || gReport.bytes > gStreamSize)
	{
		gReport.result = kNoTurn;
		return 0;
	}
	for (i = 0; i < gReport.bytes; i++)
	{
		gStream[i] = 0;
	}
	if (!Sense(kRegWriteProtect))
	{
		gReport.result = kLocked;
		return 0;
	}
	if (!WaitSense(kRegReady, false, kReadyWait))
	{
		gReport.result = kNotReady;
		return 0;
	}
	SelectRegister(kRegReadHead1);
	WaitClocks(kViaMs / 4);
	switch (WriteTrack(gIwm, gStream, gReport.bytes, &gReport.written))
	{
		case 1:
			gReport.result = kUnderrun;
			break;
		case 2:
			gReport.result = kWriteRefused;
			break;
		case 3:
			gReport.result = kStuck;
			break;
	}
	WaitClocks(kViaMs);
	return 0;
}

// The head back to track 0 at the end: the Sony driver doesn't know where
// it is, and may step further in from there
static long ParkHead(void)
{
	if (gCalibrated && StartDrive())
	{
		(void)Recalibrate();
	}
	return 0;
}

// Motor off and the drive disabled, at the end
static long StopDrive(void)
{
	(void)gIwm[kQ7L];
	(void)gIwm[kQ6L];
	SendCommand(kCmdMotorOn, true);
	(void)gIwm[kMotorOff];
	(void)gIwm[kPh0L];
	(void)gIwm[kPh1L];
	(void)gIwm[kPh2L];
	(void)gIwm[kPh3L];
	return 0;
}

// The IWM back in the read state, between tracks. The drive stays selected:
// on the SE, PA4 back to the other drive with the IWM still enabled would
// disable this one, which stops its motor (ERS 669-0452-A, 3.2.4.3).
static void LeaveDrive(void)
{
	(void)gIwm[kQ7L];
	(void)gIwm[kQ6L];
	(void)gIwm[kPh3L];
}

// VIA PA4 and PA5 as they were before the first track, with the motor off
static void RestoreVia(void)
{
	gVia[kViaBufA] = (gVia[kViaBufA] & ~(kViaHeadSel | kViaDriveSel))
		| (gSavedBufA & (kViaHeadSel | kViaDriveSel));
}

// The nibbles in a turn, which a copy protection may count: of the image's
// track, as the IWM frames it going round from its 64th nibble on; and of
// what was read back, as the distance between two passes of 32 nibbles
static void CountTurnNibbles(void)
{
	long			n = gPlan->bits;
	long			pos = 0;
	long			first = -1;
	long			count = 0;
	long			at;
	unsigned char	nibble;
	short			k;

	while ((pos = NextNibble(gTrackBits, pos, n + kWrapBits - 16, &nibble, &at)) >= 0)
	{
		count++;
		if (first < 0 && count == 64)
		{
			first = at;
			count = 0;
		}
		if (first >= 0 && at >= first + n)
		{
			gReport.imageNibbles = count;
			break;
		}
	}
	for (k = 0; k < 4 && gReport.imageNibbles > 0 && gReport.readNibbles == 0; k++)
	{
		long	base = k * 64L;
		long	d;

		for (d = gReport.imageNibbles - 300; d <= gReport.imageNibbles + 300; d++)
		{
			short	i;

			if (base + d + 32 > gNibbleCount)
			{
				break;
			}
			for (i = 0; i < 32 && gNibbles[base + i] == gNibbles[base + d + i]; i++)
			{
			}
			if (i == 32)
			{
				gReport.readNibbles = d;
				break;
			}
		}
	}
}

// Finds the sectors of the plan in what was read back: at each address
// mark, the sector's address field (10 nibbles), then its data field (709),
// compared with the nibbles that the MOOF's bits give
static void VerifyTrack(void)
{
	static unsigned char	expected[kDataNibbles];
	unsigned char			address[kAddressNibbles];
	Boolean					same[kMaxSectors];
	long					p;
	short					i;

	for (i = 0; i < gPlan->sectors; i++)
	{
		same[i] = false;
	}
	gReport.verified = 0;
	for (p = 0; p + kAddressNibbles + kDataNibbles < gNibbleCount; p++)
	{
		long	q;
		short	k;

		if (gNibbles[p] != 0xD5 || gNibbles[p + 1] != 0xAA || gNibbles[p + 2] != 0x96)
		{
			continue;
		}
		for (i = 0; i < gPlan->sectors && gPlan->number[i] != gDecode[gNibbles[p + 4]]; i++)
		{
		}
		if (i == gPlan->sectors || same[i])
		{
			continue;
		}
		FrameNibbles(gTrackBits, gPlan->start[i], kAddressNibbles, address);
		for (k = 0; k < kAddressNibbles && gNibbles[p + k] == address[k]; k++)
		{
		}
		if (k < kAddressNibbles)
		{
			continue;
		}
		for (q = p + kAddressNibbles; q < p + 300 && q + kDataNibbles <= gNibbleCount; q++)
		{
			if (gNibbles[q] == 0xD5 && gNibbles[q + 1] == 0xAA && gNibbles[q + 2] == 0xAD)
			{
				break;
			}
		}
		if (q >= p + 300 || q + kDataNibbles > gNibbleCount)
		{
			continue;
		}
		FrameNibbles(gTrackBits, gPlan->dataMark[i], kDataNibbles, expected);
		for (k = 0; k < kDataNibbles && gNibbles[q + k] == expected[k]; k++)
		{
		}
		if (k == kDataNibbles)
		{
			same[i] = true;
			gReport.verified++;
			p = q + kDataNibbles - 1;
			// What follows the data field, where protections often are
			if (q + kDataNibbles + kGapNibbles <= gNibbleCount)
			{
				FrameNibbles(gTrackBits, gPlan->end[i], kGapNibbles, expected);
				for (k = 0; k < kGapNibbles && gNibbles[q + kDataNibbles + k] == expected[k]; k++)
				{
				}
				if (k < kGapNibbles)
				{
					gReport.gapDiffer++;
				}
			}
		}
	}
	gReport.differ = gPlan->sectors - gReport.verified;
}

// The end of a track's line: motor start, /READY before the write, the time
// since the work on the track before, and the IWM status
static void AddDriveNotes(void)
{
	TrackReport	*r = &gReport;

	if (r->spinUps > 0)
	{
		AddText(r->spinUps > 1 ? "; motor started twice, ready after " : "; motor started, ready after ");
		AddDecimal(r->spinVia / kViaMs);
		AddText(" ms");
	}
	if (r->settleTurns > 0)
	{
		AddText(r->unsteady ? "; speed not steady after " : "; speed steady after ");
		AddDecimal(r->settleTurns);
		AddText(" turns, ");
		AddDecimal(r->settleVia / kViaMs);
		AddText(" ms");
		if (r->unsteady)
		{
			AddText(", the last two ");
			AddDecimal(r->unsteady);
			AddText(" VIA clocks apart");
		}
	}
	if (r->retimed)
	{
		AddText("; side 1 timed again");
	}
	if (r->tachOnly)
	{
		AddText("; the track's address fields didn't time the turn: by /TACH");
	}
	if (r->readyVia > 2 * kViaMs)
	{
		AddText("; /READY low only after ");
		AddDecimal(r->readyVia / kViaMs);
		AddText(" ms before the write");
	}
	if (r->pauseTicks > 0)
	{
		AddText("; ");
		AddDecimal(r->pauseTicks);
		AddText(" ticks since the last track");
	}
	AddText("; status ");
	AddHex((unsigned char)r->status);
	AddText("\n");
}

// One line in the results, a shorter one on the screen
static void ReportTrack(void)
{
	TrackReport	*r = &gReport;
	char		s[16];
	short		i;

	AddText("T ");
	AddDecimal(gTrack);
	if (gSides == 2 || gErase)
	{
		AddText(" side ");
		AddDecimal(gSide);
	}
	AddText(gAgain ? " again " : " ");
	AddText(kResultText[r->result]);
	FormatDecimal(s, gTrack);
	ScreenText("t");
	ScreenText(s);
	if (gSides == 2 || gErase)
	{
		ScreenText(gSide ? "/1 " : "/0 ");
	}
	else
	{
		ScreenText(" ");
	}
	ScreenText(kResultText[r->result]);
	if (r->erased)
	{
		AddText(": erased, ");
		AddDecimal(r->written);
		AddText(" of ");
		AddDecimal(r->bytes);
		AddText(" bytes of zeros written");
		AddDriveNotes();
		ScreenText(r->result == kTrackOk ? ", erased\n" : "\n");
		return;
	}
	if (r->bytes == 0 && r->turnVia == 0)
	{
		AddDriveNotes();
		ScreenText("\n");
		return;
	}
	AddText(": ");
	AddDecimal(gPlan->sectors);
	AddText(gPlan->standard ? " sectors, " : " sectors, not a standard track, ");
	AddDecimal(gPlan->bits);
	AddText(" bits; turn ");
	AddDecimal(r->turnVia);
	AddText(" VIA clocks = ");
	AddDecimal(r->timeCells);
	AddText(" cells (");
	AddDecimal(r->dataCells);
	AddText(" by the data fields");
	if (r->tachVia > 0)
	{
		AddText("; ");
		AddDecimal(r->tachVia);
		AddText(" VIA clocks by /TACH");
	}
	AddText("), ");
	AddSigned(r->cells - gPlan->bits);
	AddText("; start at bit ");
	AddDecimal(r->start);
	if (r->startArea > 0)
	{
		AddText(" in a sync area of ");
		AddDecimal(r->startArea);
		AddText(" bits");
	}
	else
	{
		AddText(", no sync area");
	}
	AddText("; ");
	AddDecimal(r->removed);
	AddText(" sync groups out");
	for (i = 0; i < r->edits; i++)
	{
		AddText(i ? ", " : " (");
		AddDecimal(gEditGroups[i]);
		AddText(" at ");
		AddDecimal(gEditAt[i]);
	}
	if (r->stretched > 0)
	{
		AddText("; ");
		AddDecimal(r->stretched);
		AddText(" zeros between nibbles");
	}
	AddText(r->edits ? "); tail " : "; tail ");
	AddDecimal(r->tail);
	if (r->overrun > 0)
	{
		AddText(", ");
		AddDecimal(r->overrun);
		AddText(" bits after the start's sync written over");
	}
	if (r->aligned)
	{
		AddText("; at its angle from sector ");
		AddDecimal(r->refSector);
		AddText(" of track ");
		AddDecimal(r->refTrack);
		AddText(", ");
		AddDecimal(r->angleWait);
		AddText(" VIA clocks waited");
	}
	else if (r->refTrack >= 0)
	{
		AddText("; not at its angle from track ");
		AddDecimal(r->refTrack);
	}
	AddText("; wrote ");
	AddDecimal(r->written);
	AddText(" of ");
	AddDecimal(r->bytes);
	AddText(" bytes in ");
	AddDecimal(r->writeVia);
	AddText(" VIA clocks (");
	AddDecimal(r->written * 64 / 5);
	AddText(" for 2 us cells); read back ");
	AddDecimal(r->verified);
	AddText(" sectors same");
	if (r->differ > 0)
	{
		AddText(", ");
		AddDecimal(r->differ);
		AddText(" different or not found");
	}
	if (r->gapDiffer > 0)
	{
		AddText(", ");
		AddDecimal(r->gapDiffer);
		AddText(" with other nibbles in the 4 after the data field");
	}
	if (r->imageNibbles > 0)
	{
		AddText("; ");
		AddDecimal(r->readNibbles);
		AddText(" nibbles a turn read back (0: not found), ");
		AddDecimal(r->imageNibbles);
		AddText(" in the image");
	}
	if (r->cells - gPlan->bits > gPlan->bits / 200 || gPlan->bits - r->cells > gPlan->bits / 200)
	{
		AddText("; the image's track is more than 0.5 % off this drive's turn");
	}
	if (r->afterVia > 0)
	{
		AddText("; ");
		AddDecimal(r->afterVia);
		AddText(r->moved ? " VIA clocks by /TACH after the write, more than 0.1 % off" : " VIA clocks by /TACH after the write");
	}
	AddDriveNotes();

	if (r->result == kTrackOk)
	{
		ScreenText(", ");
		FormatDecimal(s, -r->removed);
		ScreenText(s);
		ScreenText(" groups, ");
		FormatDecimal(s, r->verified);
		ScreenText(s);
		ScreenText("/");
		FormatDecimal(s, gPlan->sectors);
		ScreenText(s);
		ScreenText(" sectors read back");
		if (r->overrun > 0)
		{
			ScreenText(", start written over");
		}
	}
	ScreenText("\n");
}

// The Disk Driver's VBL task runs every half second. It turns the motor off
// once the driver's timeout is over, or else looks at each drive for a disk
// put in, and then disables the drives, which stops the motor (800K drive ERS
// 669-0452-A, 3.2.4.3). It does nothing while the driver is busy with a call.
// In the Plus, SE, SE FDHD and Classic ROMs, its queue element is in the
// driver's variables (SonyVars), 4 bytes in, and its code tests a busy byte
// at SonyVars + $19 first: found only if so.
static Boolean FindSonyTask(void)
{
	unsigned char	*vars = *(unsigned char **)kLMSonyVars;
	VBLElement		*q;

	gSonyBusy = NULL;
	if (vars == NULL)
	{
		return false;
	}
	for (q = *(VBLElement **)(kLMVBLQueue + 2); q != NULL; q = q->next)
	{
		if ((unsigned char *)q == vars + 4 && TestsBusy(q->code))
		{
			gSonyBusy = vars + 0x19;
			return true;
		}
	}
	return false;
}

// Whether the code starts with TST.B $19(A1) and a BNE, within its first 12
// instructions words; through one JMP, as System 7 on the Plus puts its own
// start in front of the ROM's task
static Boolean TestsBusy(const unsigned char *code)
{
	const unsigned char	*c = code;
	short				i;

	for (i = 0; i < 24; i += 2)
	{
		if (c[i] == 0x4A && c[i + 1] == 0x29 && c[i + 2] == 0x00 && c[i + 3] == 0x19 && c[i + 4] == 0x66)
		{
			return true;
		}
		if (c[i] == 0x4E && c[i + 1] == 0xF9 && c == code)
		{
			c = *(const unsigned char **)(c + i + 2);
			i = -2;
		}
	}
	return false;
}

// The driver marked busy, so that its VBL task leaves the drive alone; the
// driver's next call clears it anyway
static void HoldSonyTask(Boolean hold)
{
	if (gSonyBusy != NULL)
	{
		*gSonyBusy = hold ? 0xFF : 0;
	}
}

// Writes the tracks, 0 to 79, side 0 then side 1 of each, until one fails.
// Returns the tracks written.
static short WriteAll(void)
{
	unsigned short	sr;
	short			sectors = 0;
	short			same = 0;
	short			written = 0;
	short			t;
	Boolean			ok = true;
	unsigned long	done = 0;
	short			erased = 0;

	gCalibrated = false;
	gSavedBufA = gVia[kViaBufA];
	for (t = 0; t < kTracks * 2 && ok; t++)
	{
		short	tries;

		// One-sided image: side 1 erased
		gErase = (t & 1) && gSides == 1;
		gTrack = t >> 1;
		gSide = t & 1;
		gPlan = &gPlans[gErase ? t - 1 : t];
		if (!gErase && !LoadTrack(t))
		{
			Say("Can't read the MOOF file.\n");
			ok = false;
			break;
		}

		// A second try if a sector doesn't read back
		for (tries = 0; tries < 2; tries++)
		{
			long	result;
			short	i;
			char	*p = (char *)&gReport;

			for (i = 0; i < (short)sizeof(gReport); i++)
			{
				p[i] = 0;
			}
			gNibbleCount = 0;
			gAgain = tries > 0;
			if (done != 0)
			{
				gReport.pauseTicks = TickCount() - done;
			}
			HoldSonyTask(true);
			sr = SetSR(0x2700);
			BorrowTimer();
			result = CallGuarded(TrackWork);
			if (result == -2)
			{
				gReport.result = kFault;
				gCalibrated = false;
				(void)CallGuarded(StopDrive);
			}
			LeaveDrive();
			ReturnTimer();
			(void)SetSR(sr);
			done = TickCount();

			if (gNibbleCount > 0)
			{
				VerifyTrack();
				if (!gPlan->standard)
				{
					CountTurnNibbles();
				}
			}
			ReportTrack();
			if (gReport.result != kTrackOk || (gReport.differ == 0 && !gReport.moved))
			{
				break;
			}
		}
		gAgain = false;
		if (gErase)
		{
			erased += gReport.result == kTrackOk;
		}
		else if (gReport.written > 0)
		{
			written++;
			sectors += gPlan->sectors;
			same += gReport.verified;
		}
		if (gReport.result != kTrackOk)
		{
			ok = false;
		}
	}

	sr = SetSR(0x2700);
	BorrowTimer();
	(void)CallGuarded(ParkHead);
	(void)CallGuarded(StopDrive);
	LeaveDrive();
	RestoreVia();
	ReturnTimer();
	(void)SetSR(sr);
	HoldSonyTask(false);

	if (written > 0)
	{
		SayDecimal(same);
		Say(" of ");
		SayDecimal(sectors);
		Say(" sectors written read back the same.\n");
	}
	if (erased > 0)
	{
		Say("Side 1 erased on ");
		SayDecimal(erased);
		Say(" tracks.\n");
	}
	gErase = false;
	return written;
}

// Writes the image to the disk in gDrive, once the user agrees, and ejects it
static void WriteDisk(void)
{
	unsigned long	start;
	short			written;

	Say("A disk is in ");
	SayText(gDriveName);
	Say(gSides == 2 ? ": both sides are written\n" : ": side 0 is written, side 1 is erased\n");
	if (!Confirm())
	{
		Say("Cancelled: nothing was written. Ejecting the disk.\n");
		EjectDisk(gDrive);
		return;
	}
	Say(FindSonyTask() ? "The Disk Driver's VBL task is held off while writing.\n"
		: "The Disk Driver's VBL task wasn't found: it may stop the motor between tracks.\n");
	Say(gSides == 2 ? "Writing: about 4 minutes. Don't touch the mouse or keyboard.\n"
		: "Writing: about 3 minutes. Don't touch the mouse or keyboard.\n");
	SaveText();

	start = Now();
	written = WriteAll();
	if (written == kTracks * gSides)
	{
		Say("All ");
		SayDecimal(written);
		Say(" tracks written");
	}
	else if (written == 0)
	{
		Say("Nothing was written");
	}
	else
	{
		Say("Stopped after ");
		SayDecimal(written);
		Say(" tracks: the disk is only partly written");
	}
	Say(", in ");
	SayDecimal(Now() - start);
	Say(" s. Ejecting the disk.\n");
	EjectDisk(gDrive);
	if (written == kTracks * gSides)
	{
		Say("Lock the disk before you insert it again: it mounts as the image's volume.\n");
	}
}

int main(void)
{
	long				machine = 0;
	long				cpu = 0;
	const unsigned char	*rom = *(const unsigned char **)kLMROMBase;
	unsigned long		iwm = *(unsigned long *)kLMIWM;
	FInfo				info;
	short				disk;
	short				odd;
	short				t;
	short				i;

	InitScreen();
	ScreenText("MOOFWrite v" kVersion "\n");
	gText = (char *)NewPtr(kTextSize);
	if (gText == NULL)
	{
		ScreenText("Not enough memory. Click or press a key to quit.\n");
		(void)WaitForKey();
		return 0;
	}
	gNoSaving = !CreateResults();
	if (gNoSaving)
	{
		ScreenText("The log can't be saved next to the program: it is only shown here.\n");
	}
	AddText("MOOFWrite v" kVersion "\n");

	(void)Gestalt('mach', &machine);
	(void)Gestalt('proc', &cpu);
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

	// Plus, SE (and SE FDHD), Classic
	if (cpu != 1 || (machine != 4 && machine != 5 && machine != 17))
	{
		Say("Not a Plus, SE or Classic: nothing was written.\n");
		goto done;
	}
	if ((iwm & 0x1FF) != 0x1FF)
	{
		Say("The IWM is at an unexpected address: nothing was written.\n");
		goto done;
	}
	gIwm = (volatile unsigned char *)iwm;
	gQ6L = gIwm + kQ6L;
	gVia = *(volatile unsigned char **)kLMVIA;
	gIsSE = machine == 5;
	gTimerUsable = !(gVia[kViaACR] & kViaT2Bit);
	if (!gTimerUsable)
	{
		Say("VIA timer 2 counts pulses: the turns can't be timed. Nothing was written.\n");
		goto done;
	}
	// Only for the Snow emulator, whose cells differ from the IWM's by speed zone
	gCellsFromData = GetFInfo((ConstStringPtr)"\pMOOFWrite Snow", 0, &info) == noErr;
	if (gCellsFromData)
	{
		Say("Emulator mode: the cells of a turn come from the data fields.\n");
	}

	for (i = 0; i < 256; i++)
	{
		gDecode[i] = 0xFF;
	}
	for (i = 0; i < 64; i++)
	{
		gDecode[kGcr[i]] = i;
	}
	MakeCrcTable();

	gStreamSize = (kMaxTrackBits + kMaxTrackBits / 11) / 8 + 64;
	gTrackBits = (unsigned char *)NewPtrClear((kMaxTrackBits + kWrapBits) / 8 + 16);
	gStream = (unsigned char *)NewPtrClear(gStreamSize);
	gNibbles = (unsigned char *)NewPtrClear(kMaxTrackBits / 8 + 1000);
	gPlans = (TrackPlan *)NewPtrClear((long)kTracks * 2 * sizeof(TrackPlan));
	if (gTrackBits == NULL || gStream == NULL || gNibbles == NULL || gPlans == NULL)
	{
		Say("Not enough memory.\n");
		goto done;
	}

	if (!OpenMoof())
	{
		Say("No MOOF file chosen. Nothing was written.\n");
		goto done;
	}
	Say("Image \"");
	SayText(gMoofName);
	Say("\": checking it\n");
	if (!CheckCrc() || !ReadChunks())
	{
		Say("Nothing was written.\n");
		goto done;
	}
	odd = 0;
	for (t = 0; t < kTracks * 2; t++)
	{
		if ((t & 1) >= gSides)
		{
			continue;
		}
		if (!LoadTrack(t))
		{
			Say("Can't read the MOOF file. Nothing was written.\n");
			goto done;
		}
		ParseTrack(t, &gPlans[t]);
		if (!gPlans[t].standard)
		{
			odd++;
			Say("Track ");
			SayDecimal(t >> 1);
			if (gSides == 2)
			{
				Say(t & 1 ? " side 1" : " side 0");
			}
			Say(" isn't standard (");
			SayDecimal(gPlans[t].sectors);
			Say(" sectors found): it is written as it is\n");
		}
	}
	SayDecimal(gSides == 2 ? 160 : 80);
	Say(gSides == 2 ? " tracks (800K, two sides), " : " tracks (400K, one side), ");
	SayDecimal(odd);
	Say(" not standard; ");
	SayDecimal(gLargestBits);
	Say(" bits at most\n");
	SaveText();

	for (disk = 1; WaitForDisk(disk); disk++)
	{
		if (disk > 1)
		{
			Say("\nDisk ");
			SayDecimal(disk);
			Say(":\n");
		}
		if (!FindDrive())
		{
			break;
		}
		WriteDisk();
		SaveText();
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

		ScreenText("\nSaved to \"");
		BlockMoveData(gResultsName + 1, name, gResultsName[0]);
		name[gResultsName[0]] = 0;
		ScreenText(name);
		ScreenText("\". Click or press a key.\n");
	}
	(void)WaitForKey();
	return 0;
}
