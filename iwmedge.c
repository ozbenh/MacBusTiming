// IWMEdge: how a 68000 Mac (Plus, SE, Classic) reads a flux interval that
// falls at the edge of one of the IWM's read windows. It writes test tracks
// on a scratch floppy in the internal drive, and reads them back.
//
// The IWM specification (rev 19, p. 3-4) says how a read works: the IWM
// synchronizes the falling edge of RDDATA with its clock (CLK), counts CLKs
// from the last edge, and puts the interval into bit cell windows. With the
// 8 MHz clock descriptor, 8-23 CLKs read as "1", 24-39 as "01", 40-55 as
// "001"; with the 7 MHz one, 7-20, 21-34 and 35-48. It writes cells of 16
// CLKs with the 8 MHz descriptor, 14 with the 7 MHz one (p. 2). CLK is FCLK in
// fast mode, FCLK / 2 in slow mode. The Plus clocks FCLK at 7.8336 MHz and
// runs the IWM in fast mode ($1F); the SE and the Classic clock it at
// 15.6672 MHz and run it in slow mode ($17): CLK is 7.8336 MHz on all of them.
// The program uses the speed bit of the Mac's mode, and only changes the clock
// descriptor.
//
// So a track written with one descriptor and read with the other has its
// intervals at known distances from the window edges:
//
//   C8: written and read at 8 MHz: 48 CLKs, the middle of "001" (control)
//   C7: written and read at 7 MHz: 42 CLKs, the middle of "001" (control)
//   P4: written at 7 MHz, read at 8 MHz: 28 CLKs, 4 above the first count
//       of "01"
//   P2: the same: 42 CLKs, 2 above the first count of "001"
//   E2: written at 8 MHz, read at 7 MHz: 32 CLKs, 2 below the last count of
//       "01"
//   E0: the same: 48 CLKs, the last count of "001"
//
// Every interval stays between 14 and 48 CLKs (1.8 to 6.1 us), about what
// the drive is made for (800K drive ERS 669-0452-A, 2.3.2: 1.89 to 6.36 us).
// The drive writes and reads with the Mac's clock, so an interval reads as
// long as it was written, but for the difference in the motor's speed between
// the write and the read, which /TACH gives, and the noise of the drive and
// the disk. The program counts, for each test, how it reads on each of
// several turns.
//
// A track is made of blocks: 5 sync groups, a mark (D5 AA B5 and the block
// number in 3 nibbles), then 16 tests. Each test is 4 sync groups, a D5, its
// index twice (the second one inverted), and the test nibble: a 1, the test
// interval, then 1s. After 4 sync groups the IWM is back in step whatever the
// test read as. The nibbles of the marks have no two zeros in a row, so none
// of their intervals is the one tested in P2 and E0.
//
// The mode register is written with the drive disabled (IWM spec p. 5: state
// L6 L7 with Motor-On off), and a disabled drive stops its motor (ERS
// 3.2.4.3): after each mode change the motor is started again, and its speed
// let settle.
//
// The drive is run as MOOFWrite runs it: the disk put in is never mounted,
// the Disk Driver's VBL task is held off, interrupts are masked, VIA timer 2
// is borrowed, and bus errors are caught. The IWM is put back in the mode it
// was found in after each track.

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
	kLMDrvQHead = 0x30A,
	kLMSonyVars = 0x134,
	kLMVBLQueue = 0x160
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
	kQ7L = 0x1C00,
	kQ7H = 0x1E00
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
	kMaxDrives = 8,
	kTestGroups = 4,
	kLeadGroups = 60,
	kBlockGroups = 5,
	kOverlapCells = 100,
	kTests = 16,
	kMaxBlocks = 128,
	kClasses = 6,
	kPasses = 12,
	kStreamSize = 16384,
	kNibbleSize = 160000L,
	kSavedTurns = 3
};

// VIA timer 2 clocks (783360 Hz, FCLK / 10)
enum
{
	kViaMs = 783,
	kReadyWait = 2 * 783360L,
	kReadyValid = 50 * 783L,
	kSettleTurns = 25,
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
	kNoTurn,
	kTooBig,
	kWriteRefused,
	kUnderrun,
	kStuck,
	kModeRefused,
	kNoNibbles,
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

typedef struct VBLElement
{
	struct VBLElement	*next;
	short				type;
	unsigned char		*code;
	short				count;
	short				phase;
} VBLElement;

// A test track: whether it is written and read with the 8 MHz clock
// descriptor (else the 7 MHz one), the cell of the write in CLKs, and the
// cells of the test interval, which it reads as by the windows
typedef struct EdgeCase
{
	const char		*name;
	Boolean			write8;
	Boolean			read8;
	short			writeCell;
	short			testCells;
	const char		*what;
} EdgeCase;

typedef struct TrackReport
{
	short			result;
	unsigned char	status;
	short			spinUps;
	long			spinVia;
	long			tachVia;
	long			tachWrite;
	long			tachRead;
	long			tachAfter;
	short			settleTurns;
	long			cells;
	long			bytes;
	long			written;
	long			readBits;
	short			blocks;
	long			turnNibbles;
	long			nibbles;
} TrackReport;

typedef struct BitWriter
{
	unsigned char	*base;
	long			pos;
	long			limit;
} BitWriter;

long			CallGuarded(long (*function)(void));
unsigned short	SetSR(unsigned short sr);
long			ReadMany(volatile unsigned char *q6l, unsigned char *buffer, long count);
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
static void		MakeName(const char *prefix, short n, unsigned char *name);
static Boolean	CreateResults(void);
static unsigned long	Now(void);
static Boolean	FindDrive(void);
static short	DiskInPlace(short drive);
static Boolean	WaitForDisk(void);
static Boolean	IsMounted(short drive);
static void		EjectMounted(void);
static Boolean	Confirm(void);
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
static Boolean	Step(void);
static Boolean	Recalibrate(void);
static Boolean	SeekTo(short track);
static Boolean	MeasureTach(void);
static long		StopDrive(void);
static void		LeaveDrive(void);
static Boolean	FindSonyTask(void);
static Boolean	TestsBusy(const unsigned char *code);
static void		HoldSonyTask(Boolean hold);
static Boolean	SetMode(unsigned char mode);
static Boolean	SettleSpeed(void);
static void		PutBits(BitWriter *w, unsigned short bits, short count);
static void		PutGroups(BitWriter *w, short count);
static void		PutBlock(BitWriter *w, short block);
static Boolean	BuildTrack(long turnCells);
static short	ClassOf(unsigned char nibble);
static void		ParseNibbles(void);
static long		TrackWork(void);
static long		RestoreDrive(void);
static long		ParkHead(void);
static void		ReportTrack(void);
static void		SaveNibbles(void);
static void		CreateNibbles(void);
static void		SayMode(Boolean eight);
static unsigned char	ModeFor(Boolean eight);
static long		PartsPerMillion(long a, long b);
static void		PutNibble(BitWriter *w, unsigned char nibble);
static short	TestAll(void);

static const EdgeCase kCases[] =
{
	{"C8", true, true, 16, 3, "48 CLKs, the middle of 001 (40-55)"},
	{"C7", false, false, 14, 3, "42 CLKs, the middle of 001 (35-48)"},
	{"P4", false, true, 14, 2, "28 CLKs, 4 above the first count of 01 (24-39)"},
	{"P2", false, true, 14, 3, "42 CLKs, 2 above the first count of 001 (40-55)"},
	{"E2", true, false, 16, 2, "32 CLKs, 2 below the last count of 01 (21-34)"},
	{"E0", true, false, 16, 3, "48 CLKs, the last count of 001 (35-48)"}
};

enum
{
	kCaseCount = sizeof(kCases) / sizeof(kCases[0])
};

// The tracks tested, one case each: in speed zones 0 and 2
static const short kTracks[] = {2, 3, 4, 5, 6, 7, 40, 41, 42, 43, 44, 45};

enum
{
	kTrackCount = sizeof(kTracks) / sizeof(kTracks[0])
};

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
	"the turn couldn't be timed",
	"track too long",
	"IWM refused the write",
	"underrun",
	"handshake stuck",
	"the IWM didn't take the mode",
	"no nibbles read back",
	"bus error"
};

static const char *const kBits[] = {"?", "1", "01", "001", "0001", "00001"};


static volatile unsigned char	*gIwm;
static volatile unsigned char	*gQ6L;
static volatile unsigned char	*gVia;
static Boolean			gIsSE;

// The IWM's mode on this Mac: $1F on the Plus, $17 on the SE and Classic
static unsigned char	gMacMode;

// Drive
static short			gDrive;
static short			gSelect;
static short			gDriveSel;
static const unsigned char	*gDriveName;
static short			gHead;
static Boolean			gCalibrated;
static unsigned char	gSavedBufA;

// The track in work
static short			gTrack;
static const EdgeCase	*gCase;
static TrackReport		gReport;
static unsigned char	*gStream;
static unsigned char	*gNibbles;
static long				gTurnCells;

// The 16 nibbles of the block numbers and test indexes: no two zeros in a
// row, and none of D5, AA, B5, FF
static unsigned char	gIndex[16];
static signed char		gIndexOf[256];

// For each test of each block, its reads by class: "1" to "00001", and 0 for
// a nibble that is none of them; the blocks seen, the tests found
static unsigned char	(*gCounts)[kTests][kClasses];
static short			gSeen[kMaxBlocks];
static long				gFound;
static long				gMarks;

// VIA timer 2, borrowed
static Boolean			gTimerBorrowed;
static unsigned char	gViaIER;
static Boolean			gT2Pending;
static unsigned short	gT2Count;
static unsigned short	gTimerLast;
static unsigned long	gBorrowed;

static unsigned char	*gSonyBusy;

// The log, the raw nibbles
static char				*gText;
static long				gTextLength;
static Str255			gResultsName;
static short			gResultsRef;
static Boolean			gNoSaving;
static short			gNibblesRef;
static short			gRun;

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
	gWindow = NewWindow(NULL, &bounds, (ConstStringPtr)"\pIWMEdge", true, documentProc, (WindowPtr)-1, false, 0);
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

// prefix and n, as a Pascal string
static void MakeName(const char *prefix, short n, unsigned char *name)
{
	Str255	number;
	short	i;

	for (i = 0; prefix[i]; i++)
	{
		name[i + 1] = prefix[i];
	}
	NumToString(n, number);
	BlockMoveData(number + 1, name + i + 1, number[0]);
	name[0] = i + number[0];
}

// "IWMEdge Log N", with the first N not used yet, next to the program
static Boolean CreateResults(void)
{
	FInfo	info;

	for (gRun = 1; gRun < 1000; gRun++)
	{
		MakeName("IWMEdge Log ", gRun, gResultsName);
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
// drive. A disk put in while IWMEdge runs isn't mounted: the system mounts a
// disk when GetNextEvent returns its disk-inserted event (Inside Macintosh
// II-86), and neither IWMEdge nor ModalDialog (I-416) asks for one; its
// event is thrown away. A key or a click gives up.
static Boolean WaitForDisk(void)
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
	ScreenText("Put a scratch disk in a drive: it won't be mounted, and needn't be\n");
	ScreenText("formatted. A key or a click quits.\n");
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
				Say("Quit: nothing was written.\n");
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

// Ejects the floppy disks that are mounted, which IWMEdge can't write, so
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

	ParamText(gDriveName, NULL, NULL, NULL);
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

// The Disk Driver's mode with the 8 MHz or the 7 MHz clock descriptor
static unsigned char ModeFor(Boolean eight)
{
	return (gMacMode & ~0x10) | (eight ? 0x10 : 0);
}

// Writes the mode register: the drive disabled (Motor-On off, and the timer
// is disabled in every mode used here, so at once), then Q6H, and the mode
// written to Q7H (IWM spec rev 19, p. 5). The status register gives the mode
// back in its low 5 bits.
static Boolean SetMode(unsigned char mode)
{
	short	tries;

	(void)gIwm[kQ7L];
	(void)gIwm[kQ6L];
	(void)gIwm[kMotorOff];
	for (tries = 0; tries < 4; tries++)
	{
		(void)gIwm[kQ6H];
		gIwm[kQ7H] = mode;
		(void)gIwm[kQ7L];
		if ((ReadStatus() & 0x1F) == mode)
		{
			return true;
		}
	}
	return false;
}

// Times turns by /TACH until three in a row are within 0.05 % of each
// other, kSettleTurns at most (as MOOFWrite does: /READY comes before the
// speed is steady). The last turn is in gReport.tachVia.
static Boolean SettleSpeed(void)
{
	long	last = 0;
	short	steady = 0;
	short	turns;

	for (turns = 1; turns <= kSettleTurns; turns++)
	{
		long	diff;

		if (!MeasureTach())
		{
			return false;
		}
		diff = gReport.tachVia - last;
		if (diff < 0)
		{
			diff = -diff;
		}
		last = gReport.tachVia;
		steady = (turns > 1 && diff <= last / 2000) ? steady + 1 : 0;
		if (steady == 2)
		{
			break;
		}
	}
	gReport.settleTurns += turns;
	return true;
}

// The count bits, from the highest, to the cells to write: a 1 is a flux
// transition
static void PutBits(BitWriter *w, unsigned short bits, short count)
{
	while (count-- > 0)
	{
		if (w->pos < w->limit)
		{
			unsigned char	*p = w->base + (w->pos >> 3);
			unsigned char	mask = 0x80 >> (w->pos & 7);

			if ((bits >> count) & 1)
			{
				*p |= mask;
			}
			else
			{
				*p &= ~mask;
			}
		}
		w->pos++;
	}
}

// Sync groups, 8 ones and 2 zeros: each reads as an FF, and puts the IWM
// back in step
static void PutGroups(BitWriter *w, short count)
{
	while (count-- > 0)
	{
		if (w->pos < gTurnCells)
		{
			gReport.turnNibbles++;
		}
		PutBits(w, 0x3FC, 10);
	}
}

static void PutNibble(BitWriter *w, unsigned char nibble)
{
	if (w->pos < gTurnCells)
	{
		gReport.turnNibbles++;
	}
	PutBits(w, nibble, 8);
}

// The block's mark, then its tests. The test nibble is 1, the test interval
// (one or two zeros and a 1), then 1s: BF or 9F.
static void PutBlock(BitWriter *w, short block)
{
	short	t;

	PutGroups(w, kBlockGroups);
	PutNibble(w, 0xD5);
	PutNibble(w, 0xAA);
	PutNibble(w, 0xB5);
	PutNibble(w, gIndex[block >> 4]);
	PutNibble(w, gIndex[block & 15]);
	PutNibble(w, gIndex[(block >> 4) ^ (block & 15)]);
	for (t = 0; t < kTests; t++)
	{
		PutGroups(w, kTestGroups);
		PutNibble(w, 0xD5);
		PutNibble(w, gIndex[t]);
		PutNibble(w, gIndex[t ^ 15]);
		PutNibble(w, gCase->testCells == 2 ? 0xBF : 0x9F);
	}
}

// A turn of the disk, and kOverlapCells more: sync groups, blocks, sync
// groups up to the end. The end of the write covers the start of the sync
// groups it began with.
static Boolean BuildTrack(long turnCells)
{
	BitWriter	w;
	long		blockCells = kBlockGroups * 10 + 6 * 8 + kTests * (kTestGroups * 10 + 4 * 8);
	long		end = turnCells + kOverlapCells;

	gTurnCells = turnCells;
	gReport.turnNibbles = 0;
	gReport.blocks = 0;
	if (end / 8 + 2 > kStreamSize)
	{
		return false;
	}
	w.base = gStream;
	w.pos = 0;
	w.limit = (long)kStreamSize * 8;
	PutGroups(&w, kLeadGroups);
	while (gReport.blocks < kMaxBlocks && w.pos + blockCells + kLeadGroups * 10 <= turnCells)
	{
		PutBlock(&w, gReport.blocks);
		gReport.blocks++;
	}
	while (w.pos < end)
	{
		PutGroups(&w, 1);
	}
	PutBits(&w, 0, (short)(-w.pos & 7));
	gReport.cells = w.pos;
	gReport.bytes = w.pos / 8;
	return true;
}

// The first nibble of a test, as the cells of its test interval: FF is 1,
// BF 2, 9F 3, 8F 4, 87 5; 0 for any other
static short ClassOf(unsigned char nibble)
{
	switch (nibble)
	{
		case 0xFF:
			return 1;
		case 0xBF:
			return 2;
		case 0x9F:
			return 3;
		case 0x8F:
			return 4;
		case 0x87:
			return 5;
	}
	return 0;
}

// Finds the block marks and the tests in what was read. A test is counted
// only in a block whose mark was read, with its index read twice the same;
// the indexes of a block go up, so a lower one means that the mark of the
// next block was missed.
static void ParseNibbles(void)
{
	const unsigned char	*b = gNibbles;
	long				n = gReport.nibbles;
	long				p = 0;
	short				block = -1;
	short				last = -1;
	short				i;

	for (i = 0; i < kMaxBlocks; i++)
	{
		short	t;
		short	c;

		gSeen[i] = 0;
		for (t = 0; t < kTests; t++)
		{
			for (c = 0; c < kClasses; c++)
			{
				gCounts[i][t][c] = 0;
			}
		}
	}
	gFound = 0;
	gMarks = 0;
	while (p + 6 <= n)
	{
		short	t;

		if (b[p] == 0xD5 && b[p + 1] == 0xAA && b[p + 2] == 0xB5)
		{
			short	hi = gIndexOf[b[p + 3]];
			short	lo = gIndexOf[b[p + 4]];
			short	check = gIndexOf[b[p + 5]];

			block = -1;
			if (hi >= 0 && lo >= 0 && check == (hi ^ lo) && (hi << 4 | lo) < gReport.blocks)
			{
				block = hi << 4 | lo;
				gSeen[block]++;
				gMarks++;
			}
			last = -1;
			p += 6;
			continue;
		}
		t = gIndexOf[b[p + 1]];
		if (b[p] == 0xD5 && t >= 0 && gIndexOf[b[p + 2]] == (t ^ 15))
		{
			if (t <= last)
			{
				block = -1;
			}
			last = t;
			if (block >= 0)
			{
				gCounts[block][t][ClassOf(b[p + 3])]++;
				gFound++;
			}
			p += 4;
			continue;
		}
		p++;
	}
}

// Writes the track in the case's write mode, then reads it kPasses turns and
// a little more in its read mode. Interrupts masked, the timer borrowed.
static long TrackWork(void)
{
	long	count;

	gReport.result = kTrackOk;
	if (!SetMode(ModeFor(gCase->write8)))
	{
		gReport.result = kModeRefused;
		return 0;
	}
	if (!StartDrive() || !SeekTo(gTrack))
	{
		return 0;
	}
	if (!SettleSpeed())
	{
		gReport.result = kNoTurn;
		return 0;
	}
	gReport.tachWrite = gReport.tachVia;
	// VIA clocks are CLKs / 10
	if (!BuildTrack(gReport.tachWrite * 10 / gCase->writeCell))
	{
		gReport.result = kTooBig;
		return 0;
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
	// The head, which takes 100 us at most to settle after SEL changes
	SelectRegister(kRegReadHead0);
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
	(void)Elapse(gReport.written * 8 * gCase->writeCell / 10);
	if (gReport.result != kTrackOk)
	{
		return 0;
	}
	WaitClocks(kViaMs);

	// The mode change stops the motor
	if (!SetMode(ModeFor(gCase->read8)))
	{
		gReport.result = kModeRefused;
		return 0;
	}
	if (!StartDrive())
	{
		return 0;
	}
	if (!SettleSpeed())
	{
		gReport.result = kNoTurn;
		return 0;
	}
	gReport.tachRead = gReport.tachVia;
	SelectRegister(kRegReadHead0);
	WaitClocks(kViaMs / 4);
	count = kPasses * gReport.turnNibbles + gReport.turnNibbles / 8;
	if (count > kNibbleSize)
	{
		count = kNibbleSize;
	}
	gReport.nibbles = (ReadMany(gQ6L, gNibbles, count) == 0) ? count : 0;
	(void)Elapse(count / gReport.turnNibbles * gReport.tachRead);
	if (gReport.nibbles == 0)
	{
		gReport.result = kNoNibbles;
		return 0;
	}
	if (MeasureTach())
	{
		gReport.tachAfter = gReport.tachVia;
	}
	return 0;
}

// The drive stopped and the IWM back in the Mac's mode
static long RestoreDrive(void)
{
	(void)StopDrive();
	(void)SetMode(gMacMode);
	return 0;
}

// The head back to track 0, at the end
static long ParkHead(void)
{
	if (gCalibrated && SetMode(gMacMode) && StartDrive())
	{
		(void)Recalibrate();
	}
	return 0;
}

// Parts per million of the first, clamped to 2000 of difference
static long PartsPerMillion(long a, long b)
{
	long	diff = b - a;

	if (a <= 0)
	{
		return 0;
	}
	if (diff > 2000)
	{
		diff = 2000;
	}
	if (diff < -2000)
	{
		diff = -2000;
	}
	return diff * 1000000L / a;
}

static void SayMode(Boolean eight)
{
	unsigned char	mode = ModeFor(eight);

	Say(eight ? "8 MHz ($" : "7 MHz ($");
	ScreenText(mode == 0x1F ? "1F" : mode == 0x0F ? "0F" : mode == 0x17 ? "17" : "07");
	AddHex(mode);
	Say(")");
}

static void ReportTrack(void)
{
	short	n = gCase->testCells;
	long	reads[kClasses];
	long	always = 0;
	long	never = 0;
	long	mixed = 0;
	long	spread[5];
	short	seen = 0;
	short	i;

	Say("Track ");
	SayDecimal(gTrack);
	Say(", ");
	Say(gCase->name);
	Say(": written ");
	SayMode(gCase->write8);
	Say(", read ");
	SayMode(gCase->read8);
	Say("\n  test ");
	Say(gCase->what);
	Say("\n");
	if (gReport.result != kTrackOk)
	{
		Say("  stopped: ");
		Say(kResultText[gReport.result]);
		Say("\n");
		if (gReport.result == kBadMode)
		{
			AddText("  IWM status ");
			AddHex(gReport.status);
			AddText("\n");
		}
	}
	AddText("  turn: ");
	AddDecimal(gReport.tachWrite);
	AddText(" VIA clocks at the write, ");
	AddDecimal(gReport.tachRead);
	AddText(" at the read (");
	AddSigned(PartsPerMillion(gReport.tachWrite, gReport.tachRead));
	AddText(" ppm), ");
	AddDecimal(gReport.tachAfter);
	AddText(" after it; ");
	AddDecimal(gReport.settleTurns);
	AddText(" turns timed to settle, ");
	AddDecimal(gReport.spinUps);
	AddText(" motor starts\n  written: ");
	AddDecimal(gReport.cells);
	AddText(" cells (");
	AddDecimal(gReport.written);
	AddText(" of ");
	AddDecimal(gReport.bytes);
	AddText(" bytes), ");
	AddDecimal(gReport.blocks);
	AddText(" blocks of 16 tests, ");
	AddDecimal(gReport.turnNibbles);
	AddText(" nibbles a turn; read: ");
	AddDecimal(gReport.nibbles);
	AddText(" nibbles\n");
	if (gReport.nibbles == 0)
	{
		return;
	}

	ParseNibbles();
	for (i = 0; i < kClasses; i++)
	{
		reads[i] = 0;
	}
	for (i = 0; i < 5; i++)
	{
		spread[i] = 0;
	}
	for (i = 0; i < gReport.blocks; i++)
	{
		short	t;

		for (t = 0; t < kTests; t++)
		{
			const unsigned char	*c = gCounts[i][t];
			long				total = 0;
			short				k;

			for (k = 0; k < kClasses; k++)
			{
				reads[k] += c[k];
				total += c[k];
			}
			if (total == 0)
			{
				continue;
			}
			if (c[n] == total)
			{
				always++;
				spread[4]++;
			}
			else if (c[n] == 0)
			{
				never++;
				spread[0]++;
			}
			else
			{
				mixed++;
				spread[c[n] * 4 < total ? 1 : c[n] * 4 < total * 3 ? 2 : 3]++;
			}
		}
	}
	for (i = 0; i < gReport.blocks; i++)
	{
		seen += gSeen[i] > 0;
	}
	AddText("  found: ");
	AddDecimal(gMarks);
	AddText(" block marks, ");
	AddDecimal(seen);
	AddText(" of the ");
	AddDecimal(gReport.blocks);
	AddText(" blocks, ");
	AddDecimal(gFound);
	AddText(" tests\n");
	Say("  reads: ");
	for (i = 1; i < kClasses; i++)
	{
		Say(kBits[i]);
		Say(" ");
		SayDecimal(reads[i]);
		Say(i == n ? " (as written), " : ", ");
	}
	Say("other ");
	SayDecimal(reads[0]);
	Say("\n  tests read as written: always ");
	SayDecimal(always);
	Say(", never ");
	SayDecimal(never);
	Say(", both ways ");
	SayDecimal(mixed);
	Say("\n");
	AddText("  tests by the share of reads as written: 0: ");
	AddDecimal(spread[0]);
	AddText(", under 1/4: ");
	AddDecimal(spread[1]);
	AddText(", 1/4 to 3/4: ");
	AddDecimal(spread[2]);
	AddText(", over 3/4: ");
	AddDecimal(spread[3]);
	AddText(", all: ");
	AddDecimal(spread[4]);
	AddText("\n");
}

// Appends the first kSavedTurns turns of nibbles read to "IWMEdge Nibbles N":
// "IWME", the track, the case, the tachs at the write and at the read, the
// nibbles of a turn, the count, all big-endian, then the nibbles
static void SaveNibbles(void)
{
	long	header[6];
	long	count = gReport.nibbles;
	long	size;

	if (gNibblesRef == 0 || count == 0)
	{
		return;
	}
	if (count > kSavedTurns * gReport.turnNibbles)
	{
		count = kSavedTurns * gReport.turnNibbles;
	}
	header[0] = 'IWME';
	header[1] = ((long)gTrack << 16) | (gCase - kCases);
	header[2] = gReport.tachWrite;
	header[3] = gReport.tachRead;
	header[4] = gReport.turnNibbles;
	header[5] = count;
	size = sizeof(header);
	if (FSWrite(gNibblesRef, &size, header) != noErr || FSWrite(gNibblesRef, &count, gNibbles) != noErr)
	{
		(void)FSClose(gNibblesRef);
		gNibblesRef = 0;
	}
}

// Each track with its case, until one fails. Returns the tracks tested.
static short TestAll(void)
{
	unsigned short	sr;
	short			done = 0;
	short			k;

	gCalibrated = false;
	for (k = 0; k < kTrackCount; k++)
	{
		char	*p = (char *)&gReport;
		long	result;
		short	i;

		for (i = 0; i < (short)sizeof(gReport); i++)
		{
			p[i] = 0;
		}
		gTrack = kTracks[k];
		gCase = &kCases[k % kCaseCount];
		HoldSonyTask(true);
		sr = SetSR(0x2700);
		BorrowTimer();
		gSavedBufA = gVia[kViaBufA];
		result = CallGuarded(TrackWork);
		if (result == -2)
		{
			gReport.result = kFault;
			gCalibrated = false;
		}
		(void)CallGuarded(RestoreDrive);
		LeaveDrive();
		ReturnTimer();
		(void)SetSR(sr);

		ReportTrack();
		SaveNibbles();
		SaveText();
		if (gReport.result != kTrackOk)
		{
			break;
		}
		done++;
	}

	sr = SetSR(0x2700);
	BorrowTimer();
	gSavedBufA = gVia[kViaBufA];
	(void)CallGuarded(ParkHead);
	(void)CallGuarded(RestoreDrive);
	LeaveDrive();
	ReturnTimer();
	(void)SetSR(sr);
	HoldSonyTask(false);
	return done;
}

// "IWMEdge Nibbles N", with the N of the log
static void CreateNibbles(void)
{
	Str255	name;

	MakeName("IWMEdge Nibbles ", gRun, name);
	if (Create(name, 0, '????', 'BINA') != noErr || FSOpen(name, 0, &gNibblesRef) != noErr)
	{
		gNibblesRef = 0;
	}
}

int main(void)
{
	long				machine = 0;
	long				cpu = 0;
	const unsigned char	*rom = *(const unsigned char **)kLMROMBase;
	unsigned long		iwm = *(unsigned long *)kLMIWM;
	unsigned long		start;
	unsigned short		sr;
	unsigned char		found;
	short				done;
	short				n;
	short				i;

	InitScreen();
	ScreenText("IWMEdge v" kVersion "\n");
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
	AddText("IWMEdge v" kVersion "\n");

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
	// The Plus runs the IWM in fast mode with a 7.8 MHz FCLK, the SE and
	// Classic in slow mode with a 15.7 MHz FCLK
	gMacMode = (machine == 4) ? 0x1F : 0x17;
	sr = SetSR(0x2700);
	found = ReadStatus() & 0x1F;
	(void)SetSR(sr);
	AddText("IWM mode found $");
	AddHex(found);
	AddText(", used $");
	AddHex(gMacMode);
	AddText("\n");
	if (found != gMacMode)
	{
		Say("The IWM wasn't in this Mac's mode: it is put back in it at the end.\n");
	}
	if (gVia[kViaACR] & kViaT2Bit)
	{
		Say("VIA timer 2 counts pulses: the turns can't be timed. Nothing was written.\n");
		goto done;
	}

	for (i = 0; i < 256; i++)
	{
		gIndexOf[i] = -1;
	}
	n = 0;
	for (i = 0x80; i < 0x100 && n < 16; i++)
	{
		// No two zeros in a row
		if ((~i & (~i << 1) & 0xFE) == 0 && i != 0xD5 && i != 0xAA && i != 0xB5 && i != 0xFF)
		{
			gIndex[n] = i;
			gIndexOf[i] = n;
			n++;
		}
	}

	gStream = (unsigned char *)NewPtrClear(kStreamSize);
	gNibbles = (unsigned char *)NewPtrClear(kNibbleSize);
	gCounts = (unsigned char (*)[kTests][kClasses])NewPtrClear((long)kMaxBlocks * kTests * kClasses);
	if (gStream == NULL || gNibbles == NULL || gCounts == NULL)
	{
		Say("Not enough memory.\n");
		goto done;
	}

	if (!WaitForDisk() || !FindDrive())
	{
		goto done;
	}
	Say("A disk is in ");
	SayText(gDriveName);
	Say("\n");
	if (!Confirm())
	{
		Say("Cancelled: nothing was written. Ejecting the disk.\n");
		EjectDisk(gDrive);
		goto done;
	}
	if (!gNoSaving)
	{
		CreateNibbles();
	}
	Say(FindSonyTask() ? "The Disk Driver's VBL task is held off while testing.\n"
		: "The Disk Driver's VBL task wasn't found: it may stop the motor between tracks.\n");
	Say("Testing: about 2 minutes. Don't touch the mouse or keyboard.\n\n");
	SaveText();

	start = Now();
	done = TestAll();
	Say(done == kTrackCount ? "All tracks tested" : "Stopped");
	Say(", in ");
	SayDecimal(Now() - start);
	Say(" s. Ejecting the disk: erase it before using it again.\n");
	EjectDisk(gDrive);

done:
	if (gNibblesRef != 0)
	{
		(void)FSClose(gNibblesRef);
		gNibblesRef = 0;
	}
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
