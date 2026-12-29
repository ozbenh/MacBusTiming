/*
 * IWMCheck: finds when a read of the IWM status register re-frames the bits
 * coming from the disk, for the Snow emulator. 68000 Macs only (Plus, SE,
 * SE FDHD, Classic).
 *
 * Some copy protections read the status register (Q6 high) in the middle of
 * reading the disk, and expect the bytes that follow to be framed from a new
 * bit. This waits for the checksum byte of an address field, reads the status
 * register a set number of NOPs later, and records the first bytes read after
 * it. The first one tells after how many bits the framing restarted, as the
 * address field ends with DE AA:
 *
 *   DE: 0 (no change)   BD: 1   F5: 2 or 3   EA: 4   D5: 5   AA: 6 or 7
 *
 * DE also comes when the status read is 8 bits late or more, after the whole
 * DE: then it is still in the data register.
 *
 * It only reads: the Sony driver positions the head and starts the motor for
 * a read of the disk in the drive, and calls this program instead of reading
 * the data field (JRdData, as MacRacquetball does). The read then fails, and
 * the driver retries, which gives more samples.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <Devices.h>
#include <Files.h>
#include <Gestalt.h>
#include <Memory.h>
#include <OSUtils.h>

#define VERSION "1"

#define LM_IWM 0x1E0
#define LM_JRDDATA 0x22E
#define LM_ROMBASE 0x2AE
#define LM_TICKS 0x16A
#define LM_DRVQHEAD 0x30A

#define IWM_Q6L 0x1800
#define IWM_Q6H 0x1A00

#define SONY_REFNUM (-5)
#define BAD_DATA_CHECKSUM (-72)

/* Address fields in a sample run of the driver: about half a second */
#define NIBBLE_BUDGET 30000
#define SAMPLES_PER_CONFIG 150
#define MAX_READS 300
#define MAX_NOPS 12

uint16_t iwm_sr(unsigned long sr);
short iwm_run(const void *code, volatile uint8_t *q6l, volatile uint8_t *status, uint8_t *out,
	short *budget);
void iwm_hook(void);
short HookBody(void);

enum
{
	CLASSES = 7,
	OTHER = CLASSES - 1,
	MAX_OTHERS = 6,
	CODE_WORDS = 96
};

/* A drive queue element, which Multiverse.h doesn't define */
struct drive
{
	struct drive *next;
	short type;
	short number;
	short refNum;
	short fsid;
	unsigned short blocks;
};

static const uint8_t classByte[OTHER] = {0xDE, 0xBD, 0xF5, 0xEA, 0xD5, 0xAA};
static const char *const classLabel[CLASSES] = {"0/8+", "1", "2-3", "4", "5", "6-7", "other"};

struct config
{
	const char *label;
	bool control;
	int before;
	int after;
	uint16_t code[CODE_WORDS];
	int samples;
	int classes[CLASSES];
	uint8_t others[MAX_OTHERS][3];
	int otherCounts[MAX_OTHERS];
};

static struct config configs[2 + 2 * MAX_NOPS];
static int configCount;
static int nextConfig;

static volatile uint8_t *q6l;
static volatile uint8_t *q6h;
static volatile uint8_t ramByte;

static long hookCalls;
static long timeouts;
static long faults;
static bool finished;

/* Set when the user chose to run on a volume that can't be written */
static bool noSaving;

static char outText[16384];
static size_t outLength;

static void out(const char *format, ...)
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

static void SaveResults(void)
{
	static const unsigned char name[] = "\pIWMCheck Results";
	short refNum;

	if (noSaving)
	{
		return;
	}
	(void)FSDelete(name, 0);
	if (Create(name, 0, 'ttxt', 'TEXT') != noErr || FSOpen(name, 0, &refNum) != noErr)
	{
		printf("Could not create the results file\n");
		return;
	}
	long count = outLength;
	(void)FSWrite(refNum, &count, outText);
	(void)FSClose(refNum);
	(void)FlushVol(NULL, 0);
}

/* A locked volume can let a file open, and only fail the write */
static bool DiskWritable(void)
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

static bool AskToRunWithoutSaving(void)
{
	printf("!!! THIS DISK CAN'T BE WRITTEN TO !!!\n"
		"The results can't be saved, and if the Mac hangs they are lost.\n"
		"Better to quit now and copy this program to a disk that isn't\n"
		"locked.\n\n"
		"Run it anyway? Type Y and Return to run, or just Return\n"
		"to quit: ");
	fflush(stdout);
	int answer = getchar();
	/* The Return is still to be read, and would answer the last prompt */
	for (int c = answer; c != '\n' && c != '\r' && c != EOF; c = getchar())
	{
	}
	if (answer != 'y' && answer != 'Y')
	{
		return false;
	}
	noSaving = true;
	return true;
}

/*
 * Writes the sampling code of a configuration. With a4 = q6L, a0 = the
 * address of the status read and d6 = the nibble budget, it finds D5 AA 96,
 * skips the 4 bytes after it, and waits for the checksum byte with the same
 * loop and NOP as MacRacquetball. Then come `before` NOPs, the status read,
 * `after` NOPs (Q6 stays high), and three bytes are stored at a1.
 * It returns 0 in d0, or -1 when the budget runs out.
 */
static void WriteCode(struct config *c)
{
	uint16_t *p = c->code;
	uint16_t *top = p;
	uint16_t *calls[7];
	uint16_t *timeoutBranches[3];
	int callCount = 0;

	for (int i = 0; i < 7; i++)
	{
		*p++ = 0x6100; /* bsr.w get */
		calls[callCount++] = p++;
		if (i < 3)
		{
			static const uint8_t mark[3] = {0xD5, 0xAA, 0x96};
			*p++ = 0x0C01; /* cmp.b #mark,d1 */
			*p++ = mark[i];
			*p = 0x6600 | (uint8_t)((top - (p + 1)) * 2); /* bne.s top */
			p++;
		}
	}
	*p++ = 0x3A3C; /* move.w #2000,d5 */
	*p++ = 2000;
	*p++ = 0x1214; /* 1: move.b (a4),d1 */
	*p++ = 0x6AFC; /* bpl.s 1b */
	*p++ = 0x4E71; /* nop */
	for (int i = 0; i < c->before; i++)
	{
		*p++ = 0x4E71;
	}
	*p++ = 0x4A10; /* tst.b (a0) */
	for (int i = 0; i < c->after; i++)
	{
		*p++ = 0x4E71;
	}
	for (int i = 0; i < 3; i++)
	{
		if (i > 0)
		{
			*p++ = 0x3A3C; /* move.w #2000,d5 */
			*p++ = 2000;
		}
		uint16_t *loop = p;
		*p++ = 0x1214; /* 1: move.b (a4),d1 */
		*p++ = 0x5BCD; /* dbmi d5,1b */
		*p = (uint16_t)((loop - p) * 2);
		p++;
		*p++ = 0x4A01; /* tst.b d1 */
		*p++ = 0x6A00; /* bpl.w timeout */
		timeoutBranches[i] = p++;
		*p++ = 0x12C1; /* move.b d1,(a1)+ */
	}
	*p++ = 0x7000; /* moveq #0,d0 */
	*p++ = 0x4E75; /* rts */

	uint16_t *timeout = p;
	*p++ = 0x70FF; /* moveq #-1,d0 */
	*p++ = 0x4E75; /* rts */

	uint16_t *get = p;
	*p++ = 0x5346; /* get: subq.w #1,d6 */
	*p++ = 0x6B06; /* bmi.s 2f */
	*p++ = 0x1214; /* 1: move.b (a4),d1 */
	*p++ = 0x6AFC; /* bpl.s 1b */
	*p++ = 0x4E75; /* rts */
	*p++ = 0x588F; /* 2: addq.l #4,sp */
	*p++ = 0x70FF; /* moveq #-1,d0 */
	*p++ = 0x4E75; /* rts */

	for (int i = 0; i < callCount; i++)
	{
		*calls[i] = (uint16_t)((get - calls[i]) * 2);
	}
	for (int i = 0; i < 3; i++)
	{
		*timeoutBranches[i] = (uint16_t)((timeout - timeoutBranches[i]) * 2);
	}
}

static void AddConfig(const char *label, bool control, int before, int after)
{
	struct config *c = &configs[configCount++];

	c->label = label;
	c->control = control;
	c->before = before;
	c->after = after;
	WriteCode(c);
}

static void Record(struct config *c, const uint8_t *bytes)
{
	int k = 0;

	while (k < OTHER && classByte[k] != bytes[0])
	{
		k++;
	}
	c->samples++;
	c->classes[k]++;
	if (k != OTHER)
	{
		return;
	}
	for (int i = 0; i < MAX_OTHERS; i++)
	{
		if (c->otherCounts[i] == 0)
		{
			memcpy(c->others[i], bytes, 3);
		}
		if (memcmp(c->others[i], bytes, 3) == 0)
		{
			c->otherCounts[i]++;
			return;
		}
	}
}

/* The next configuration that needs samples, in turn, or NULL */
static struct config *NextConfig(void)
{
	for (int i = 0; i < configCount; i++)
	{
		struct config *c = &configs[nextConfig];

		nextConfig = (nextConfig + 1) % configCount;
		if (c->samples < SAMPLES_PER_CONFIG)
		{
			return c;
		}
	}
	return NULL;
}

/* Called by the Sony driver in place of reading a data field */
short HookBody(void)
{
	short budget = NIBBLE_BUDGET;
	uint16_t sr;

	hookCalls++;
	if (finished)
	{
		return BAD_DATA_CHECKSUM;
	}
	sr = iwm_sr(0x2700);
	for (;;)
	{
		struct config *c = NextConfig();
		uint8_t bytes[3];

		if (c == NULL)
		{
			finished = true;
			break;
		}
		short result = iwm_run(c->code, q6l, c->control ? &ramByte : q6h, bytes, &budget);
		if (result == -2)
		{
			faults++;
			finished = true;
			break;
		}
		if (result != 0)
		{
			timeouts++;
			break;
		}
		Record(c, bytes);
	}
	(void)iwm_sr(sr);
	return BAD_DATA_CHECKSUM;
}

/* The drive of the program's volume if it is a floppy drive with a disk in it, else the first such */
static short FindDrive(void)
{
	HParamBlockRec pb;
	short appDrive = 0;
	short found = 0;

	memset(&pb, 0, sizeof(pb));
	if (PBHGetVInfoSync(&pb) == noErr)
	{
		appDrive = pb.volumeParam.ioVDrvInfo;
	}
	for (struct drive *q = *(struct drive **)LM_DRVQHEAD; q; q = q->next)
	{
		/* Flags before the element: byte 1 is "disk in place", 8 for a hard disk */
		int8_t inPlace = ((int8_t *)q)[-3];
		const uint8_t *flags = (const uint8_t *)q - 4;

		out("Drive %d: driver %d, flags %02X %02X %02X %02X\n", q->number, q->refNum, flags[0], flags[1],
			flags[2], flags[3]);

		if (q->refNum != SONY_REFNUM || inPlace <= 0 || inPlace >= 8)
		{
			continue;
		}
		if (q->number == appDrive)
		{
			return appDrive;
		}
		if (!found)
		{
			found = q->number;
		}
	}
	return found;
}

static void PrintResults(void)
{
	out("\nFraming restarts after (bits): first byte read after the status read\n");
	out("%-22s %4s", "status read", "n");
	for (int k = 0; k < CLASSES; k++)
	{
		out(" %5s", classLabel[k]);
	}
	out("\n");
	for (int i = 0; i < configCount; i++)
	{
		struct config *c = &configs[i];

		out("%-22s %4d", c->label, c->samples);
		for (int k = 0; k < CLASSES; k++)
		{
			out(" %5d", c->classes[k]);
		}
		out("\n");
	}
	for (int i = 0; i < configCount; i++)
	{
		struct config *c = &configs[i];

		if (c->classes[OTHER] == 0)
		{
			continue;
		}
		out("Other bytes, %s:", c->label);
		for (int j = 0; j < MAX_OTHERS && c->otherCounts[j]; j++)
		{
			out(" %02X %02X %02X x%d", c->others[j][0], c->others[j][1], c->others[j][2],
				c->otherCounts[j]);
		}
		out("\n");
	}
}

int main(void)
{
	static char labels[2 * MAX_NOPS + 2][24];
	static uint8_t buffer[512];
	long machine = 0;
	long cpu = 0;
	const uint8_t *rom = *(const uint8_t **)LM_ROMBASE;

	if (!DiskWritable() && !AskToRunWithoutSaving())
	{
		return 0;
	}

	(void)Gestalt('mach', &machine);
	(void)Gestalt('proc', &cpu);
	out("IWMCheck v%s\nGestalt machine %ld, processor %ld\n", VERSION, machine, cpu);
	out("ROM checksum %08lX, version %04X\n", *(const uint32_t *)rom, *(const uint16_t *)(rom + 8));

	/* 512Ke, Plus, SE (and SE FDHD), Classic */
	if (cpu != 1 || (machine != 3 && machine != 4 && machine != 5 && machine != 17))
	{
		out("Not a Plus, SE or Classic: nothing was tried.\n");
		goto done;
	}

	short drive = FindDrive();
	if (drive == 0)
	{
		out("No floppy disk found. Put any 400K or 800K disk in a floppy drive and run\n"
			"this again.\n");
		goto done;
	}
	out("Reading the disk in drive %d\n", drive);

	volatile uint8_t *iwm = *(volatile uint8_t **)LM_IWM;
	q6l = iwm + IWM_Q6L;
	q6h = iwm + IWM_Q6H;

	AddConfig("none (RAM read)", true, 0, 0);
	for (int n = 0; n <= MAX_NOPS; n++)
	{
		snprintf(labels[n], sizeof(labels[n]), n ? "%d NOPs later" : "MacRacquetball", n);
		AddConfig(labels[n], false, n, 0);
	}
	for (int n = 1; n <= MAX_NOPS; n++)
	{
		snprintf(labels[MAX_NOPS + n], sizeof(labels[n]), "Q6 high %d NOPs longer", n);
		AddConfig(labels[MAX_NOPS + n], false, 0, n);
	}

	out("Running: under a minute. Don't touch the mouse or keyboard.\n");
	fflush(stdout);

	long reads = 0;
	long missed = 0;
	long start = *(volatile long *)LM_TICKS;
	void *saved = *(void **)LM_JRDDATA;

	while (!finished && reads < MAX_READS && missed < 5)
	{
		ParamBlockRec pb;
		long calls = hookCalls;

		memset(&pb, 0, sizeof(pb));
		pb.ioParam.ioRefNum = SONY_REFNUM;
		pb.ioParam.ioVRefNum = drive;
		pb.ioParam.ioBuffer = (Ptr)buffer;
		pb.ioParam.ioReqCount = sizeof(buffer);
		pb.ioParam.ioPosMode = fsFromStart;
		/* A different track each time, so the driver can't have it cached */
		pb.ioParam.ioPosOffset = (reads * 331 % 800) * 512L;

		*(void **)LM_JRDDATA = (void *)iwm_hook;
		(void)PBReadSync(&pb);
		*(void **)LM_JRDDATA = saved;

		reads++;
		missed = (hookCalls == calls) ? missed + 1 : 0;
	}

	out("%ld reads, %ld driver calls, %ld timeouts, %ld bus errors, %ld s\n", reads, hookCalls,
		timeouts, faults, (*(volatile long *)LM_TICKS - start) / 60);
	if (hookCalls == 0)
	{
		out("The driver never called JRdData: is it a 400K or 800K disk?\n");
	}
	PrintResults();

done:
	SaveResults();
	printf(noSaving ? "\nNot saved. Copy this down, then press Return to quit.\n"
			: "\nSaved to \"IWMCheck Results\". Press Return to quit.\n");
	getchar();
	return 0;
}
