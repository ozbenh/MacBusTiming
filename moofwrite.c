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
// It doesn't use the Sony driver. The File Manager is only used to check
// that the floppy is the volume "Scratch", to unmount it before, and to
// eject it after.
//
// For each track, with interrupts masked: it enables the internal drive,
// turns its motor on if needed and waits for /READY; recalibrates to track 0
// (first time) and steps in to the track; reads an address field to check the
// track; times a turn of the disk with VIA timer 2 (two passes of an address
// field); writes the MOOF track's bits in one go, through the IWM write state,
// starting in a sync gap; then reads the track back for a turn.
//
// The drive turns at its own speed, so a turn doesn't hold exactly the bits of
// the MOOF track. The sectors are written bit for bit; the sync gaps between
// them get 10-bit sync groups added or removed so that the whole track fills
// one turn of this drive. Where the write meets its start, it covers the first
// 48 bits it wrote with the same bits again.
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

#define kVersion "1"

enum
{
	kLMVIA = 0x1D4,
	kLMIWM = 0x1E0,
	kLMROMBase = 0x2AE,
	kLMDrvQHead = 0x30A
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
	kRegSingleSide = 0x6,
	kRegDriveIn = 0x7,
	kRegDiskIn = 0x8,
	kRegWriteProtect = 0x9,
	kRegTrack0 = 0xA,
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
	kInternalDrive = 1,
	kTracks = 80,
	kMaxSectors = 12,
	kDataNibbles = 709,
	kAddressNibbles = 10,
	kWrapBits = 8192,
	kMaxTrackBits = 80000,
	kOverlapBits = 48,
	kExactWindow = 40,
	kGroupBits = 10,
	kKeepBefore = 16,
	kKeepAfter = 24,
	kResyncBits = 64,
	kSpliceGapMin = 200
};

// VIA timer 2 clocks (783360 Hz)
enum
{
	kViaMs = 783,
	kReadyWait = 2 * 783360L,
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
	kTextSize = 4096,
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

// The sectors of a MOOF track, by bit: the address mark's D5, the data mark's
// D5, and the bit after the data field's DE AA (modulo the track's length)
typedef struct TrackPlan
{
	long	bits;
	short	sectors;
	short	number[kMaxSectors];
	long	start[kMaxSectors];
	long	dataMark[kMaxSectors];
	long	end[kMaxSectors];
} TrackPlan;

// What was done on a track
typedef struct TrackReport
{
	short	result;
	long	turnVia;
	long	timeCells;
	long	dataCells;
	long	cells;
	long	added;
	long	tail;
	long	spill;
	short	lostSector;
	long	bytes;
	long	written;
	long	writeVia;
	short	verified;
	short	differ;
	short	spinUps;
	short	status;
} TrackReport;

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
static Boolean	LoadTrack(short track);
static short	SectorsOnTrack(short track);
static Boolean	ParseSector(short track, long *pos, long limit, long mark, TrackPlan *plan);
static Boolean	ParseTrack(short track, TrackPlan *plan);
static Boolean	IsGroupAt(long pos);
static short	CountGroups(long from, long length);
static void		CopyGap(BitWriter *w, long from, long length, short insert, short remove);
static Boolean	BuildStream(void);
static Boolean	FindTarget(void);
static Boolean	Confirm(void);
static Boolean	Unmount(void);
static void		EjectDisk(void);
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
static Boolean	Step(void);
static Boolean	Recalibrate(void);
static Boolean	SeekTo(short track);
static Boolean	CheckTrack(void);
static Boolean	MeasureTurn(void);
static long		TrackWork(void);
static long		ParkHead(void);
static long		StopDrive(void);
static void		LeaveDrive(void);
static void		VerifyTrack(void);
static void		ReportTrack(void);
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
	"no address field of this track: head on the wrong track, or a blank disk",
	"no address field to time a turn",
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
static TrackEntry		gEntries[kTracks];
static TrackPlan		*gPlans;
static long				gLargestBits;

// The target
static short			gScratchVRef;
static Boolean			gTwoSided;

// Buffers
static unsigned char	*gTrackBits;
static unsigned char	*gStream;
static long				gStreamSize;
static unsigned char	*gNibbles;
static long				gNibbleCount;

// The track at work
static short			gTrack;
static TrackPlan		*gPlan;
static TrackReport		gReport;
static short			gHead;
static Boolean			gCalibrated;
static unsigned char	gSavedBufA;
static long				gDataVia;
static short			gDataFields;

// VIA timer 2, while it is borrowed
static Boolean			gTimerUsable;
static Boolean			gTimerBorrowed;
static unsigned char	gViaIER;
static Boolean			gT2Pending;
static unsigned short	gT2Count;
static unsigned short	gTimerLast;
static unsigned long	gBorrowed;

// The results
static char				gText[kTextSize];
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

// "IWMCheck3.moof" next to the program, or one the user picks
static Boolean OpenMoof(void)
{
	static const unsigned char	kDefault[] = "\pIWMCheck3.moof";
	SFReply						reply;
	Point						where;

	BlockMoveData(kDefault, gMoofName, kDefault[0] + 1);
	gMoofVRef = 0;
	if (FSOpen(gMoofName, 0, &gMoofRef) == noErr)
	{
		return true;
	}
	where.h = 80;
	where.v = 80;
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
	if ((crc ^ 0xFFFFFFFFUL) != gMoofCrc)
	{
		Say("The MOOF file's checksum is wrong: a bad copy?\n");
		return false;
	}
	return true;
}

// INFO, TMAP, TRKS and FLUX: a 400K disk of bitstream tracks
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
	if (info[1] != 1)
	{
		Say("Not a 400K GCR disk image (MOOF disk type 1).\n");
		return false;
	}
	if (info[4] != 16)
	{
		Say("The image's bit cell isn't 2 microseconds.\n");
		return false;
	}
	gLargestBits = 0;
	for (t = 0; t < kTracks; t++)
	{
		const unsigned char	*e;
		short				index = map[t * 2];

		if (haveFlux && flux[t * 2] != 0xFF)
		{
			Say("The image has flux tracks: only bitstream tracks can be written.\n");
			return false;
		}
		if (index == 0xFF || index >= 160)
		{
			Say("A track of side 0 is missing from the image.\n");
			return false;
		}
		e = trks + index * 8;
		gEntries[t].offset = GetLE16(e) * 512L;
		gEntries[t].bits = GetLE32(e + 4);
		if (gEntries[t].bits < 40000 || gEntries[t].bits > kMaxTrackBits
			|| (gEntries[t].bits + 7) / 8 > GetLE16(e + 2) * 512L
			|| gEntries[t].offset + (gEntries[t].bits + 7) / 8 > gMoofSize)
		{
			Say("A track's entry in TRKS is out of range.\n");
			return false;
		}
		if (gEntries[t].bits > gLargestBits)
		{
			gLargestBits = gEntries[t].bits;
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

// The track's bits in gTrackBits, followed by its first kWrapBits bits again,
// so that what crosses the end of the track can be read straight
static Boolean LoadTrack(short track)
{
	BitWriter	w;
	long		bits = gEntries[track].bits;

	if (!ReadAt(gEntries[track].offset, (bits + 7) / 8, gTrackBits))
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

// After an address mark at mark: the address field, then the data field. A
// data field is D5 AA AD, the sector, 699 nibbles of data, 4 of checksum, DE AA.
static Boolean ParseSector(short track, long *pos, long limit, long mark, TrackPlan *plan)
{
	unsigned char	n[5];
	unsigned char	last[3];
	long			at = 0;
	short			i;
	short			s = plan->sectors;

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
	if (gDecode[n[0]] != (track & 63) || gDecode[n[2]] != (track >> 6) || gDecode[n[1]] >= kMaxSectors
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

// Finds the sectors of the track in gTrackBits, in the order they pass
static Boolean ParseTrack(short track, TrackPlan *plan)
{
	unsigned char	last[3];
	long			starts[3];
	long			limit;
	long			pos = 0;
	short			i;
	short			k;

	last[1] = 0;
	last[2] = 0;
	starts[1] = 0;
	starts[2] = 0;

	plan->bits = gEntries[track].bits;
	plan->sectors = 0;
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
		if (last[0] == 0xD5 && last[1] == 0xAA && last[2] == 0x96)
		{
			if (starts[0] >= plan->bits)
			{
				break;
			}
			if (!ParseSector(track, &pos, limit, starts[0], plan))
			{
				return false;
			}
		}
	}
	if (plan->sectors != SectorsOnTrack(track))
	{
		return false;
	}
	for (i = 0; i < plan->sectors; i++)
	{
		for (k = i + 1; k < plan->sectors; k++)
		{
			if (plan->number[i] == plan->number[k])
			{
				return false;
			}
		}
	}
	return true;
}

// A sync group at pos: 1111111100, after two zeros
static Boolean IsGroupAt(long pos)
{
	return !GetBit(gTrackBits, pos - 2) && !GetBit(gTrackBits, pos - 1) && Get8(gTrackBits, pos) == 0xFF
		&& !GetBit(gTrackBits, pos + 8) && !GetBit(gTrackBits, pos + 9);
}

// The sync groups of a gap that can be removed, or before which more can go:
// not in its first 16 bits nor in its last 24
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

// Appends a gap, with insert sync groups put before its first group, or its
// first remove groups taken out
static void CopyGap(BitWriter *w, long from, long length, short insert, short remove)
{
	long	p = from + kKeepBefore;
	long	last = from + length - kKeepAfter - kGroupBits;
	long	copied = from;

	while ((insert > 0 || remove > 0) && p <= last)
	{
		if (!IsGroupAt(p))
		{
			p++;
			continue;
		}
		PutBits(w, gTrackBits, copied, p - copied);
		copied = p;
		if (insert > 0)
		{
			for (; insert > 0; insert--)
			{
				PutBits(w, kSyncGroup, 0, kGroupBits);
			}
		}
		else
		{
			copied += kGroupBits;
			remove--;
		}
		p += kGroupBits;
	}
	PutBits(w, gTrackBits, copied, from + length - copied);
}

// Makes the bits to write for a turn of gReport.cells cells, in gStream: from
// the largest gap on, each sector as it is, and the gaps with sync groups
// added or removed to fill the turn; then the first bits again, to cover the
// start of the write. Returns false if the turn is out of range.
static Boolean BuildStream(void)
{
	TrackPlan	*p = gPlan;
	long		n = p->bits;
	short		k = p->sectors;
	long		gapFrom[kMaxSectors];
	long		gapLength[kMaxSectors];
	short		groups[kMaxSectors];
	short		insert[kMaxSectors];
	short		remove[kMaxSectors];
	long		d = gReport.cells - n;
	long		added = 0;
	long		total;
	BitWriter	w;
	short		z = 0;
	short		i;
	short		j;

	if (d > n / 12 || d < -n / 12)
	{
		gReport.result = kBadTurn;
		return false;
	}
	for (i = 0; i < k; i++)
	{
		gapFrom[i] = p->end[(i + k - 1) % k];
		gapLength[i] = p->start[i] - gapFrom[i];
		if (gapLength[i] < 0)
		{
			gapLength[i] += n;
		}
		groups[i] = CountGroups(gapFrom[i], gapLength[i]);
		insert[i] = 0;
		remove[i] = 0;
		if (gapLength[i] > gapLength[z])
		{
			z = i;
		}
	}

	if (d > kExactWindow)
	{
		// Add d / 10 groups, in turn to each gap that has a group
		long	left = d / kGroupBits;
		Boolean	any = true;

		while (left > 0 && any)
		{
			any = false;
			for (j = 0; j < k && left > 0; j++)
			{
				i = (z + j) % k;
				if (groups[i] > 0)
				{
					insert[i]++;
					left--;
					any = true;
				}
			}
		}
	}
	else if (d < -kExactWindow)
	{
		// Take out (-d + 9) / 10 groups, in turn from each gap but the first,
		// and from the first if that isn't enough, keeping it long enough
		long	left = (-d + kGroupBits - 1) / kGroupBits;
		Boolean	any = true;
		short	pass;

		for (pass = 0; pass < 2; pass++)
		{
			if (pass == 1)
			{
				short	spare = (short)((gapLength[z] - kSpliceGapMin) / kGroupBits);

				groups[z] = (spare < groups[z]) ? spare : groups[z];
			}
			any = true;
			while (left > 0 && any)
			{
				any = false;
				for (j = 0; j < k && left > 0; j++)
				{
					i = (z + j) % k;
					if ((i != z || pass == 1) && remove[i] < groups[i])
					{
						remove[i]++;
						left--;
						any = true;
					}
				}
			}
		}
	}
	for (i = 0; i < k; i++)
	{
		added += (insert[i] - remove[i]) * (long)kGroupBits;
	}

	// tail: the bits written again over the start, so that the write ends
	// kOverlapBits after where it started, in whole bytes
	gReport.added = added;
	gReport.tail = kOverlapBits + d - added;
	if (gReport.tail < 16)
	{
		gReport.tail = 16;
	}
	total = n + added + gReport.tail;
	gReport.tail += (8 - (total & 7)) & 7;
	total = n + added + gReport.tail;
	if (total / 8 + 2 > gStreamSize)
	{
		gReport.result = kTooBig;
		return false;
	}
	gReport.spill = n + added - gReport.cells;
	gReport.lostSector = -1;
	if (gReport.spill > 0 && gReport.spill + gReport.tail + kResyncBits
		> gapLength[z] + (insert[z] - remove[z]) * (long)kGroupBits)
	{
		gReport.lostSector = p->number[z];
	}

	w.base = gStream;
	w.pos = 0;
	for (j = 0; j < k; j++)
	{
		long	length;

		i = (z + j) % k;
		CopyGap(&w, gapFrom[i], gapLength[i], insert[i], remove[i]);
		length = p->end[i] - p->start[i];
		if (length < 0)
		{
			length += n;
		}
		PutBits(&w, gTrackBits, p->start[i], length);
	}
	PutBits(&w, gStream, 0, gReport.tail);
	gReport.bytes = w.pos / 8;
	return true;
}

// The volume "Scratch" in the internal drive, and no other floppy disk in
// place. Returns false, having said why, if not.
static Boolean FindTarget(void)
{
	static const unsigned char	kScratch[] = "\pScratch";
	HParamBlockRec				pb;
	Str255						name;
	DriveElement				*q;
	short						index;
	ParamBlockRec				control;
	DrvSts						status;
	short						disks = 0;
	Boolean						internal = false;
	Boolean						found = false;

	for (q = *(DriveElement **)kLMDrvQHead; q; q = q->next)
	{
		// Flags before the element: byte 1 is "disk in place", 8 for a hard disk
		signed char	inPlace = ((signed char *)q)[-3];

		if (q->refNum == kSonyRefNum && inPlace > 0 && inPlace < 8)
		{
			disks++;
			if (q->number == kInternalDrive)
			{
				internal = true;
			}
		}
	}
	if (!internal)
	{
		Say("No disk in the internal floppy drive.\n");
		return false;
	}
	if (disks != 1)
	{
		Say("Eject the floppy disks other than \"Scratch\" first.\n");
		return false;
	}
	for (index = 0; index < (short)sizeof(status); index++)
	{
		((char *)&status)[index] = 0;
	}
	for (index = 0; index < (short)sizeof(control); index++)
	{
		((char *)&control)[index] = 0;
	}
	control.cntrlParam.ioCRefNum = kSonyRefNum;
	control.cntrlParam.ioVRefNum = kInternalDrive;
	control.cntrlParam.csCode = kDriveStatus;
	if (PBStatusSync(&control) != noErr)
	{
		Say("The Sony driver gives no status for the internal drive.\n");
		return false;
	}
	BlockMoveData(control.cntrlParam.csParam, &status, sizeof(status));
	gTwoSided = status.twoSideFmt != 0;

	for (index = 1; index < 100 && !found; index++)
	{
		char	*p = (char *)&pb;
		short	i;

		for (i = 0; i < (short)sizeof(pb); i++)
		{
			p[i] = 0;
		}
		pb.volumeParam.ioNamePtr = name;
		pb.volumeParam.ioVolIndex = index;
		if (PBHGetVInfoSync(&pb) != noErr)
		{
			break;
		}
		if (pb.volumeParam.ioVDrvInfo == kInternalDrive && pb.volumeParam.ioVDRefNum == kSonyRefNum)
		{
			found = true;
		}
	}
	if (!found)
	{
		Say("The disk in the internal drive isn't mounted.\n");
		return false;
	}
	if (name[0] != kScratch[0])
	{
		found = false;
	}
	for (index = 1; found && index <= name[0]; index++)
	{
		if (name[index] != kScratch[index])
		{
			found = false;
		}
	}
	if (!found)
	{
		Say("The disk in the internal drive is \"");
		SayText(name);
		Say("\", not \"Scratch\". Nothing was written.\n");
		return false;
	}
	if (pb.volumeParam.ioVAtrb & 0x0080)
	{
		Say("The disk \"Scratch\" is locked. Nothing was written.\n");
		return false;
	}
	gScratchVRef = pb.volumeParam.ioVRefNum;
	return true;
}

// The alert: Cancel is item 1, the default
static Boolean Confirm(void)
{
	static const unsigned char	kScratch[] = "\pScratch";
	short						item;

	ParamText(kScratch, gMoofName, NULL, NULL);
	InitCursor();
	// No click or key from before the alert counts as an answer
	FlushEvents(mDownMask | mUpMask | keyDownMask | autoKeyMask, 0);
	item = CautionAlert(kConfirmAlert, NULL);
	DrawScreen();
	return item == kConfirmWrite;
}

// Takes "Scratch" out of the File Manager's hands, the disk staying in the drive
static Boolean Unmount(void)
{
	ParamBlockRec	pb;
	char			*p = (char *)&pb;
	short			i;
	OSErr			err;

	(void)FlushVol(NULL, gScratchVRef);
	for (i = 0; i < (short)sizeof(pb); i++)
	{
		p[i] = 0;
	}
	pb.volumeParam.ioVRefNum = gScratchVRef;
	err = PBUnmountVol(&pb);
	if (err != noErr)
	{
		Say("Can't unmount \"Scratch\" (error ");
		SayDecimal(err);
		Say("): is a file open on it? Nothing was written.\n");
		return false;
	}
	return true;
}

// Ejects the disk of the internal drive, given by its drive number
static void EjectDisk(void)
{
	ParamBlockRec	pb;
	char			*p = (char *)&pb;
	short			i;

	for (i = 0; i < (short)sizeof(pb); i++)
	{
		p[i] = 0;
	}
	pb.volumeParam.ioVRefNum = kInternalDrive;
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

// Enables the internal drive and checks it: there, with a disk, double-sided
// (an 800K drive or a SuperDrive, which keep their own speed), not locked;
// then turns its motor on if it is off, and waits for /READY.
static Boolean StartDrive(void)
{
	unsigned char	status;

	gSavedBufA = gVia[kViaBufA];
	(void)gIwm[kQ7L];
	(void)gIwm[kQ6L];
	(void)gIwm[kPh3L];
	(void)gIwm[kIntDrive];
	if (gIsSE)
	{
		// The lower internal drive (Guide to the Macintosh Family Hardware, table 4-3)
		gVia[kViaBufA] |= kViaDriveSel;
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
		SendCommand(kCmdMotorOn, false);
		gReport.spinUps++;
	}
	if (!WaitSense(kRegReady, false, kReadyWait))
	{
		gReport.result = kNotReady;
		return false;
	}
	return true;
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

// Reads an address field: is it this track, on side 0?
static Boolean CheckTrack(void)
{
	unsigned char	fields[5];

	if (FindAddress(gQ6L, fields, 2000) != 0)
	{
		return false;
	}
	return gDecode[fields[0]] == (gTrack & 63) && gDecode[fields[2]] == (gTrack >> 6);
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

// The work on a track, interrupts masked, timer 2 borrowed
static long TrackWork(void)
{
	unsigned long	before;
	long			nibbles;

	gReport.result = kTrackOk;
	if (!StartDrive())
	{
		return 0;
	}
	if (!SeekTo(gTrack))
	{
		return 0;
	}
	SelectRegister(kRegReadHead0);
	WaitClocks(kViaMs);
	if (!CheckTrack())
	{
		gCalibrated = false;
		if (!SeekTo(gTrack))
		{
			return 0;
		}
		SelectRegister(kRegReadHead0);
		WaitClocks(kViaMs);
		if (!CheckTrack())
		{
			gReport.result = kWrongTrack;
			return 0;
		}
	}
	if (!MeasureTurn())
	{
		gReport.result = kNoTurn;
		return 0;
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
	if (Sense(kRegReady))
	{
		gReport.result = kNotReady;
		return 0;
	}
	// Head 0, which takes 100 us at most to settle after SEL changes
	SelectRegister(kRegReadHead0);
	WaitClocks(kViaMs / 4);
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

// The IWM back in the read state, VIA PA4 and PA5 as they were
static void LeaveDrive(void)
{
	(void)gIwm[kQ7L];
	(void)gIwm[kQ6L];
	(void)gIwm[kPh3L];
	gVia[kViaBufA] = (gVia[kViaBufA] & ~(kViaHeadSel | kViaDriveSel))
		| (gSavedBufA & (kViaHeadSel | kViaDriveSel));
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
		}
	}
	gReport.differ = gPlan->sectors - gReport.verified;
}

// One line in the results, a shorter one on the screen
static void ReportTrack(void)
{
	TrackReport	*r = &gReport;
	char		s[16];

	AddText("T ");
	AddDecimal(gTrack);
	AddText(" ");
	AddText(kResultText[r->result]);
	if (r->bytes == 0 && r->turnVia == 0)
	{
		AddText("; status ");
		AddHex((unsigned char)r->status);
		AddText("\n");
		ScreenText("t");
		FormatDecimal(s, gTrack);
		ScreenText(s);
		ScreenText(" ");
		ScreenText(kResultText[r->result]);
		ScreenText("\n");
		return;
	}
	AddText(": ");
	AddDecimal(gPlan->sectors);
	AddText(" sectors, ");
	AddDecimal(gPlan->bits);
	AddText(" bits; turn ");
	AddDecimal(r->turnVia);
	AddText(" VIA clocks = ");
	AddDecimal(r->timeCells);
	AddText(" cells (");
	AddDecimal(r->dataCells);
	AddText(" by the data fields); gaps ");
	AddSigned(r->added);
	AddText(", tail ");
	AddDecimal(r->tail);
	if (r->spill > 0)
	{
		AddText(", ");
		AddDecimal(r->spill);
		AddText(" bits over a turn");
	}
	if (r->lostSector >= 0)
	{
		AddText(", sector ");
		AddDecimal(r->lostSector);
		AddText(" overwritten");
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
	if (r->spinUps > 0)
	{
		AddText("; motor started");
	}
	AddText("; status ");
	AddHex((unsigned char)r->status);
	AddText("\n");

	FormatDecimal(s, gTrack);
	ScreenText("t");
	ScreenText(s);
	ScreenText(" ");
	ScreenText(kResultText[r->result]);
	if (r->result == kTrackOk)
	{
		ScreenText(", gaps ");
		if (r->added >= 0)
		{
			ScreenText("+");
		}
		FormatDecimal(s, r->added);
		ScreenText(s);
		ScreenText(", ");
		FormatDecimal(s, r->verified);
		ScreenText(s);
		ScreenText("/");
		FormatDecimal(s, gPlan->sectors);
		ScreenText(s);
		ScreenText(" sectors read back");
		if (r->lostSector >= 0)
		{
			ScreenText(", sector lost");
		}
	}
	ScreenText("\n");
}

// Writes the tracks, 0 to 79, until one fails. Returns the tracks written.
static short WriteAll(void)
{
	unsigned short	sr;
	short			sectors = 0;
	short			same = 0;
	short			written = 0;
	short			t;
	Boolean			ok = true;

	gCalibrated = false;
	for (t = 0; t < kTracks && ok; t++)
	{
		long	result;
		short	i;
		char	*p = (char *)&gReport;

		for (i = 0; i < (short)sizeof(gReport); i++)
		{
			p[i] = 0;
		}
		gTrack = t;
		gPlan = &gPlans[t];
		gNibbleCount = 0;
		if (!LoadTrack(t))
		{
			Say("Can't read the MOOF file.\n");
			ok = false;
			break;
		}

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

		if (gNibbleCount > 0)
		{
			VerifyTrack();
		}
		ReportTrack();
		if (gReport.written > 0)
		{
			written++;
			sectors += gPlan->sectors;
			same += gReport.verified;
		}
		if (gReport.result != kTrackOk)
		{
			ok = false;
		}
		WriteText();
	}

	sr = SetSR(0x2700);
	BorrowTimer();
	(void)CallGuarded(ParkHead);
	(void)CallGuarded(StopDrive);
	LeaveDrive();
	ReturnTimer();
	(void)SetSR(sr);

	if (written > 0)
	{
		SayDecimal(same);
		Say(" of ");
		SayDecimal(sectors);
		Say(" sectors written read back the same.\n");
	}
	return written;
}

int main(void)
{
	long				machine = 0;
	long				cpu = 0;
	const unsigned char	*rom = *(const unsigned char **)kLMROMBase;
	unsigned long		iwm = *(unsigned long *)kLMIWM;
	unsigned long		start;
	FInfo				info;
	short				written;
	short				t;
	short				i;

	InitScreen();
	ScreenText("MOOFWrite v" kVersion "\n");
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
	gPlans = (TrackPlan *)NewPtrClear((long)kTracks * sizeof(TrackPlan));
	if (gTrackBits == NULL || gStream == NULL || gNibbles == NULL || gPlans == NULL)
	{
		Say("Not enough memory.\n");
		goto done;
	}

	if (!OpenMoof())
	{
		Say("No MOOF file: put IWMCheck3.moof next to MOOFWrite. Nothing was written.\n");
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
	for (t = 0; t < kTracks; t++)
	{
		if (!LoadTrack(t) || !ParseTrack(t, &gPlans[t]))
		{
			Say("Track ");
			SayDecimal(t);
			Say(" of the image doesn't have the sectors of a 400K disk. Nothing was written.\n");
			goto done;
		}
	}
	Say("80 tracks of 8 to 12 sectors, ");
	SayDecimal(gLargestBits);
	Say(" bits at most\n");
	SaveText();

	if (!FindTarget())
	{
		goto done;
	}
	Say(gTwoSided ? "\"Scratch\" is a two-sided disk: only side 0 is written\n"
		: "\"Scratch\" is a single-sided disk\n");
	if (!Confirm())
	{
		Say("Cancelled: nothing was written.\n");
		goto done;
	}
	if (!Unmount())
	{
		goto done;
	}
	Say("Writing: about 2 minutes. Don't touch the mouse or keyboard.\n");
	SaveText();

	start = Now();
	written = WriteAll();
	if (written == kTracks)
	{
		Say("All 80 tracks written");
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
	EjectDisk();
	if (written == kTracks)
	{
		Say("Lock the disk before you insert it again: it mounts as the image's volume.\n");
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
