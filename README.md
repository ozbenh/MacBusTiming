# BusTiming

BusTiming measures how long the processor of a classic 68k Macintosh
takes to read and write the registers of the chips on the logic board:
the VIAs, the SCC (serial), the IWM or SWIM (floppy), the SCSI chip and
the Apple Sound Chip. It compares them with reads and writes of RAM, ROM
and the screen (video RAM), in bytes and in longs, and also measures
instruction fetches with the instruction cache off, data cache line
fills (68030 and 68040), writes of whole lines to the RAM and to
the screen (68040), reads that alternate between two places in the RAM or in
the screen, and how much the RAM refresh slows reads.

On the Macintosh Plus, SE and Classic it then runs the sections of
SETiming v2 (v7 here), which it replaces: 68000 instructions with the video taking
its share of the RAM, accesses with fillers, common system calls, each
phase of a SCSI command, and the File Manager. They write a scratch file,
"SETiming Scratch", next to the application and delete it at the end.
The last sections check the VIA timers: the time lost when a timer is
restarted as the copy protection of The Surgeon does it, how a timer runs
out cycle by cycle, and the rules of their interrupt flags. A line sweep
then finds where in a screen line two VIA accesses lose a VIA cycle,
with timer 1 counting frames as a reference. The last one runs the timer
restart loop over a frame or more and keeps each loop's reading, to show
where in the frame the loop time changes. The raw data of these two goes
at the end of the results file.
`se_compare.py` puts these sections of two results files side by side.

The results help the [Snow](https://github.com/twvd/snow) emulator get the
speed of these accesses right. The program changes nothing on your Mac:
it only reads registers, and only writes back values that a register (or
the screen) already holds.

## Running it

1. Restart the Mac, and don't start any other application.
2. Turn **virtual memory off** (Memory control panel), then restart. With
   virtual memory on, BusTiming stops with a message.
3. Turn **32-bit addressing on** if the Memory control panel has it, then
   restart. With 24-bit addressing, a few Macs (the Quadra 700 is one) have
   no way to reach the screen's memory, and BusTiming skips it.
4. Leave the floppy drive empty.
5. Run BusTiming, from one of:
   - `BusTiming.dsk`: 800K disk image;
   - `BusTiming-1.4MB.img`: 1.44 MB (MFM, HFS) disk image, for Macs with a
     SuperDrive whose drive no longer reads 800K disks;
   - `BusTiming.bin`: MacBinary file.

   Copy the application to the hard disk first if you like: it writes its
   results next to itself, so a write-protected floppy won't do.
6. **Don't touch the mouse or the keyboard** until it says it is done. It
   takes under a minute, and about two and a half minutes on a Plus, SE
   or Classic. It first waits 5 seconds to measure the VIA
   clock against the clock of the Mac.
7. When it says "Saved", press Return to quit.

The mouse pointer may stutter while it runs: the program masks interrupts
for a few milliseconds at a time.

If a register doesn't answer (a bus error), BusTiming notes it in the
results, stops measuring that one and goes on with the others. Even so,
run it from a disk you have a copy of.

It needs Gestalt (System 6.0.4 or later) and is meant for any 68000 to
68040 Mac; so far it has only run on emulators, under System 7.1 and
7.5.5. Under System 6 it can't check the VIA clock (that needs the System
7 Time Manager). It skips what it doesn't know how to measure safely on a
given model.

## What to send back

- The file **"BusTiming Results N"**, which the program writes next to
  itself: a text file, numbered from 1, a new one at each run.
- The model of the Mac, and anything that changes its speed or its bus:
  accelerator card, cache card (IIci, IIsi, SE/30 PDS), CPU or clock
  upgrades, the amount and kind of RAM.
- The settings of the Cache Switch or Memory control panels (68030/68040
  caches).
- The monitor. On the IIci and IIsi the built-in video slows the RAM, more
  so with more colours: runs in black and white, 16 and 256 colours are
  useful there.

## Building

BusTiming is built with [Retro68](https://github.com/autc04/Retro68):

    export RETRO68=/path/to/Retro68-build/toolchain
    make

The 1.44 MB image needs hfsutils (hformat, hcopy).

It uses the RetroConsole library. With the Retro68 of April 2025 and
later, a console application is bigger than the 1 MB of the default SIZE
resource and crashes under System 7, unless RetroConsole is built without
`std::istringstream` (Retro68 Console.cc, parseArguments).

How the measurements are made and what the numbers mean is in
[README-method.md](README-method.md).

## LC475Check

A second, small program on the same disk, only for the LC 475, LC 575 and Quadra 605. It takes
a second. Turn on 32-bit addressing and turn off virtual memory in the Memory control panel first, and
restart. It looks at addresses and registers nothing documents, and at how two interrupt flags behave. To
do that it makes the idle SCSI chip raise an interrupt for a moment, with interrupts masked. Please
restart the Mac when it's done, and send the file "LC475Check Results" it writes next to itself. Run
it from a disk that isn't locked.

## IWMCheck

A third program, on its own disk (`IWMCheck.dsk`, or `IWMCheck.bin`), for the Plus, SE, SE FDHD and
Classic. It finds out when reading the status register of the IWM (or of the SWIM in its IWM mode) makes
it frame the bits from the disk anew, which some copy protections rely on. It only reads the disk, and
takes under a minute.

1. Start the Mac from its hard disk, with no floppy in the drives (a floppy without a System on it is
   ejected at startup).
2. Then insert any 400K or 800K floppy, or `IWMCheck.dsk` written to a floppy or put in a floppy
   emulator. It reads the disk that holds the program, or else the first floppy it finds.
3. Run IWMCheck from a disk that isn't locked, and don't touch the mouse or the keyboard until it says
   it is done. Send the file "IWMCheck Results" it writes next to itself.

The Sony driver moves the head and starts the motor for a read, and calls IWMCheck in place of reading
the data field (the JRdData vector, as MacRacquetball does). IWMCheck then waits for the checksum byte of
an address field, reads the status register a set number of NOPs later, and records the byte read after
it. As an address field ends with DE AA, that byte gives the number of bits after the checksum byte at
which the framing started anew: DE 0 (or 8 and more: the whole DE came before the status read), BD 1,
F5 2 or 3, EA 4, D5 5, AA 6 or 7. A second series keeps the status read where MacRacquetball has it and
leaves Q6 high for longer, which shows whether the new framing starts when Q6 goes high or when it goes
low again. Each read IWMCheck makes fails on purpose, and the driver tries it again.

## IWMCheck v2

`IWMCheck2.bin`, for the Plus, SE, SE FDHD and Classic, run from the hard disk with a floppy emulator
playing `IWMCheck2.moof` (made by `iwmcheck2_disk.py` from a blank 400K HFS volume "IWM Test" that Snow
wrote as a MOOF). On tracks 40 to 45 of that disk each address field's DE AA is followed by a test
pattern, then six sync bytes and the data field: MacRacquetball's two trailers (40), MIDIMAC's (41),
Illustrator's E7 9F F9 F9 95 A5 (42), 24 ones then bits that don't repeat (43), 0 then 001 repeated (44),
and runs of 3, 4, 5, 6 or 8 zeros (45).

As v1, it runs in the Sony driver's JRdData. It waits for the AA after an address field's checksum,
does the accesses under test, and records the next 8 bytes and what the accesses read:

1. Pulse start: Q6H then Q6L 8 clocks later, 0 to 48 clocks after the poll that saw AA, in 2-clock
   steps, and no access at all, on tracks 40 to 44; and v1's MacRacquetball timing.
2. L6 high time: Q6H then Q6L 4, 8, then 10 to 64 clocks later.
3. Status read: Q6H, Q7L 8 clocks later (the status), Q6L 8 clocks after that, 0 to 16 clocks after
   the poll.
4. Data register: `movep.l` reads Q6L 4 times 4 clocks apart, right after the poll and as the poll
   itself; two reads 8 to 20 clocks apart; reads of Q6H, Q7L (with L6 high) and CA0H.
5. Zero runs, read with no access, 500 times.

The 2-clock steps come from `tst.b -(an)`, whose access is 2 clocks later than that of `tst.b (an)`.
It writes "IWMCheck v2 Results": one line per sample, the configuration, the track and sector nibbles,
4 bytes read by the accesses and the 8 bytes read after, each section as soon as it ends.

## IWMCheck v3

`IWMCheck3.bin`, for the Plus, SE, SE FDHD and Classic, run from a hard disk with a floppy emulator
playing `IWMCheck3.moof` (made by `iwmcheck3_disk.py` from the same blank volume). Tracks 40 to 45 are
those of the v2 disk. The new ones have, after each address field's DE AA: 1x6 0^k 1x80 with
k = 2, 3, 4, 5, 6, 8 (tracks 32 to 37), 120 ones (38), 01 repeated (39), and 1x8 00 1 0^k 1x16 with
k = 10 to 64 by sector (46). It is a Toolbox application with its own window (no console library).

As v2, it runs in the Sony driver's JRdData. The anchor is now a `movep.l` poll of Q6L (4 reads 4 clocks
apart) that stops when any of the 4 reads has D7 set; the 4 bytes are kept. The accesses under test come
after a delay of shifts (`lsr.l`, 8 + 2n clocks with a single RAM access), so they move in 2-clock steps:

- E: L6 pulses of exactly 4 clocks (`cmpm.b`: Q6H, Q6L), exactly 8 (`cmpm.l`: two word reads of Q6H,
  then two of Q6L) and 16 (Q6H, `addq`, Q6L), at delays 8 to 22, on all ones, 100 samples each.
- D: the same pulses moved over a gap of k zeros and past it, k = 2 to 8, 14 samples each.
- C: a real status read (Q6H, Q7L, Q6L) and a plain pulse (Q6H, Q6H, Q6L) with the same bus timing,
  taken in turn, on tracks 40 and 41, 300 samples each per track.
- F: Q6H, then 12 reads of Q7L (three `movep.l`), then Q6L: the status sense bit, which follows the
  drive's RD, as the driver leaves RDDATA selected, over all ones, 01, 001 and a gap of 8 zeros.
- G: the time of 3 turns between passes of one address field, with VIA timer 2, on a track of each
  speed zone; the results give the track's bit count, so the cell length.
- H: zero runs of 10 to 64 cells, read with no access.
- v2: v2's `movep` as poll, and Q6H Q7L CA0H.

It borrows VIA timer 2 from the Time Manager while interrupts are masked and gives it back as BusTiming
does, and takes each section's real time from the clock chip (Ticks stop while interrupts are masked).
Each run writes a new file, "IWMCheck v3 Results N", one line per sample: the configuration, the track
and sector nibbles, the index (0 to 3) of the first anchor read with D7 set, the 4 anchor bytes, what the
accesses read (`-` if nothing) and the 8 bytes read after. A run takes about 9 minutes on an SE.

## MOOFWrite

`MOOFWrite.bin`, for the Plus, SE, SE FDHD and Classic: writes the tracks of a MOOF image bit for bit
onto a real floppy, so that IWMCheck v3, or a copy-protected title, runs from a Sony drive instead of
a floppy emulator. It writes bitstream images of 400K (one side) and 800K (two sides) GCR disks with 2
us cells (for a 400K image, side 1 of the disk is erased, as on an unformatted side); it refuses MFM
images, flux tracks and missing tracks. The image is picked in the standard file dialog (all file
types are shown), which opens in the program's folder, where `IWMCheck3.moof` usually is. The image is
checked first: header, CRC (if not 0), INFO, TMAP and TRKS, and each track's sectors. A track that
isn't standard (not the zone's sector count, a sector that doesn't decode, or a sector twice) is
listed, and written as it is.

The disk to write is one that isn't mounted, in any floppy disk drive: MOOFWrite waits for it after
checking the image, so it is put in while MOOFWrite runs (a key or a click quits instead). A floppy
that is mounted when the wait starts is flushed, unmounted and ejected, to be put back in; one that
can't be unmounted (files open, such as the startup disk or the one holding the image) stays, and is
never written. Such a disk isn't mounted, because the system mounts a disk only when an application's
GetNextEvent returns its disk-inserted event (Inside Macintosh II-86), and neither MOOFWrite nor its
alert asks for one. So the disk needn't be formatted, nor readable at all: a blank disk, a disk
formatted for a PC, or a disk left half written works. The drive is internal, external, or on an SE
the upper internal drive. The Disk Driver's drive information (Control csCode 23, Inside Macintosh
V-470) says whether a drive is external or a second internal one; the Plus's driver has no csCode 23,
and there drive 1 is the internal drive and drive 2 the external one. The external drive is IWM drive
2. The internal drives are IWM drive 1; on an SE, VIA PA4 chooses between them: high for the lower
drive, low for the upper one (Guide to the Macintosh Family Hardware, 2nd ed., table 4-3 and the SE
floppy interface). A second internal drive on another model, or a SCSI drive, is refused. Side 1 is
the head chosen with VIA PA5 (SEL) high. The drive must be an 800K drive or a SuperDrive, which keep
their own speed in each zone; a 400K drive, whose speed the Mac sets, is refused (its /SINGLE SIDE
sense register, SEL=0 CA2=1 CA1=1 CA0=0, reads 0).

It drives the IWM and the drive itself, from the IWM specification rev 19, the 800K drive ERS
(699-0321, 669-0452-A) and Inside Macintosh III; it doesn't call the Sony driver. For each track, with
interrupts masked: it enables the drive, turns the motor on if it is off and waits for /READY,
recalibrates to track 0 the first time (step out until /TK0) and steps in one track at a time, reads
an address field, if the track has one, to check the track, and times a turn with VIA timer 2: from
/TACH, 60 pulses a turn (ERS 669-0452-A, 3.2.4.11), and, on a track with address fields, from two
passes of one, which is then the turn used (side 1 uses side 0's turn, unless the motor started again
in between). When the address fields don't read twice in a turn, as on a worn disk or a 1.4 MB one,
which an 800K drive writes too weakly, the /TACH turn is used and the log says so. After turning the motor on, it waits 50 ms before it looks at /READY, which may still be
low that long after the motor last went off, then up to 2 s for /READY (600 ms at most, ERS 3.4.4),
and tries twice; it waits for /READY again just before the write. After a motor start, and on the
first track of each zone, where the drive changes its speed, it also times turns by /TACH until three
in a row are within 0.05 % of each other (25 turns at most): on a real SE, /READY came before the
speed was steady, and a turn timed then was up to 1.1 % long; the first track of a zone was timed 0.15
to 0.28 % short. It then writes the track in one go through the IWM write state (Q7H with the first
byte, then each byte when the handshake register says the buffer is empty; an underrun stops it), and
reads the track back for a turn to compare each sector's address and data field nibbles with the
image's. A track with a sector that doesn't read back the same, or whose /TACH turn just after the
write is more than 0.1 % off the one timed before it, is written once more, its turn timed again. The
read back also compares the 4 nibbles after each data field, where protections often are; a difference
there is only logged, as weak bits read differently each time. Side 1 of a 400K image's disk gets a
turn of zero bytes, no flux transitions.

While it writes, the Disk Driver's VBL task is held off. Every half second, that task turns the motor
off once the driver's timeout is over, or else looks at each drive for a disk put in, and then
disables the drives, which stops the motor (ERS 3.2.4.3): on a real SE, it stopped the motor before
every track. The task does nothing while the driver is busy with a call, so MOOFWrite sets the
driver's busy byte before each track and clears it at the end; the driver's next call clears it too.
In the Plus, SE, SE FDHD and Classic ROMs, the task's queue element is 4 bytes into the driver's
variables (SonyVars, low memory $134), and its code first tests the busy byte at SonyVars + $19.
MOOFWrite holds the task only when it finds that (through the JMP that System 7 puts in front of it on
the Plus), and else says so in the log.

A turn of a real drive holds turn time / 2 us cells, not the MOOF track's bit count. Copy protections
live in the bits around and between sectors (unusual nibbles, long zero runs, odd sync), so only
standard sync is changed: sync areas are runs of FF nibbles each followed by 0 or 2 zero bits (on a
disk written by a Mac, 10-bit groups 1111111100, 4 at a time, and 8-bit FFs), at least 96 bits long.
The write starts at a 10-bit group of the longest area, 160 bits before its end, so that the splice,
where the end of the write meets its start, falls in sync. When the turn is shorter than the track by
more than 16 bits, whole 10-bit groups are taken out of the areas, one at a time from the area that is
longest then, none of which gets shorter than 160 bits; nothing else is changed. When the turn is
longer, the end of the write carries sync groups past the start. The write aims to end 48 bits past
its start, less 0.1 % of the turn, so that if the disk turns a little faster than when it was timed, a
few old bits stay in the start's sync area instead of the write running over the next sector. A track
without enough sync to take out is written whole, and its end runs over the bits after the start's
sync; the log says how many. A track with no sync area at all that is shorter than the turn gets zeros
spread in front of its nibbles instead, one or two in front of a nibble that follows a one: the IWM
skips zeros before a nibble, so the track keeps its nibbles, in the same order, and their count in a
turn, which a protection may check (The Ancient Art of War counts the nibbles of a turn of its track
79: 5805, from a track mastered with longer cells than the IWM writes). For a track that isn't
standard, the log gives the nibbles of a turn in the image and in what was read back (the splice may
add or lose one). The sync between an address field and its data mark is never taken, even in a sector
that doesn't decode. Every other bit, zero runs and odd patterns included, is written as in the image.
Track 42 of `IWMCheck3.moof` (the v2 Illusions pattern) is 65200 bits, about 1650 more than a turn of
zone 2 at nominal speed: 131 groups come out and the end runs about 230 bits over the next sector,
whose address field is lost (so it is written twice). The other tracks fit with a drive within about 2
% of nominal speed.

The tracks of a MOOF image all start at the same angle of the disk, and a protection may check where
one track is against another (The Ancient Art of War times from an address field of track 78 to a mark
on track 79). So each track is written at its angle from the track written before it: side 0 of the
track before for side 0, side 0 of the same track for side 1. Before the step, with the head still on
that track, it reads an address field, and notes when; the write then starts when the disk has turned
as far past it as the image has the write's first bit past that address field, from the turn timed on
the new track. Not on the first track of a zone, where the speed changes, nor after a motor start, nor
when the track before has no address field of its own; the log says which track and sector each track
was placed from, or that it wasn't. This waits up to a turn before each write.

Safety: it never writes a mounted disk; it asks first, naming the drive and the image, with Cancel as
the default button (Cancel ejects the disk). Before each track it checks the drive's sense registers:
drive connected, disk in, double-sided drive, not write-protected. It never writes the IWM mode
register: it reads the mode in the status register and stops unless it is asynchronous with a drive
enabled. Bus errors are caught; after each track it puts back the IWM's read state and VIA timer 2.
It keeps the drive selected between tracks: on an SE with both internal drives, VIA PA4 put back to
the drive the Disk Driver last polled would disable the one being written, with the IWM still
enabled, which stops its motor (ERS 669-0452-A, 3.2.4.3). At the end it steps the head back to track
0, turns the motor off, disables the drive, puts back PA4 (SE drive select) and PA5 (SEL), and ejects
the disk. Then it waits for another disk, to write the same image again without checking it again,
until a key or a click; the log goes on with "Disk 2:" and so on.

Each run writes "MOOFWrite Log N" next to it, one line per track: the bits in the image, the turn in
VIA clocks and cells (and by /TACH), where the write starts and the length of that sync area, the sync
groups taken out and where (bit positions in the image), the bits the end runs over, bytes written and
their time, the sectors read back the same, whether the motor had to be started, how long /READY and a
steady speed took, the /TACH turn after the write, whether the image's track is more than 0.5 % off
the drive's turn (an 800K drive at its own speed can't give such a track its length), and the time
since the track before. The log is kept in memory while writing and saved at the end, so that the
pause between tracks stays short and the motor keeps turning. Checking the image takes about 45 s;
writing takes about 2.5 minutes for a 400K image on an SE and 4 minutes for two sides (a little more
on a Plus).

In Snow, a track keeps its length in bits and a bit takes 16 or 16.5 (17 on the Plus) CPU clocks by
zone, while the IWM writes 16-clock cells: a file named "MOOFWrite Snow" next to the program makes it
take the cells of a turn from the timing of the data fields instead (so there the disk must be
formatted). Snow's /TACH doesn't match its turn: about 1.5 % slow in zone 0 and fast in zone 2, and
disabling a drive doesn't stop its motor there. With a Snow changed so that it does, the motor started
before every track without the hold, and once with it. Tested in Snow with IWMCheck3.moof in each
drive of the SE and SE FDHD and the external drive of the Plus and Classic, and with MacRacquetball
(800K) and The Surgeon (400K) on Scratch disks 2 % shorter and longer than the images: every sector
reads back bit for bit, and outside sync every track has the image's bits. MacRacquetball, The Surgeon
and The Ancient Art of War written there boot from the SE's internal drive and pass their checks. A
one-sided Scratch image doesn't do in Snow: writing side 1 lands on its only side.

## IWMEdge

`IWMEdge.bin`, for the Plus, SE and Classic: measures how the IWM and the drive read a flux interval
that falls at the edge of one of the IWM's read windows. **It damages the disk**: it writes test
tracks over tracks 2 to 7 and 40 to 45 of side 0 of a scratch floppy, which must then be erased before
it can be used again. It asks before writing.

The IWM specification (rev 19, p. 2-4) gives the read windows: with the 8 MHz clock descriptor, an
interval of 8-23 clocks (CLK) reads as "1", 24-39 as "01", 40-55 as "001"; with the 7 MHz descriptor
7-20, 21-34 and 35-48. It writes cells of 16 clocks with the 8 MHz descriptor and 14 with the 7 MHz
one. CLK is FCLK in fast mode and FCLK / 2 in slow mode: the Plus clocks FCLK at 7.8336 MHz and runs
the IWM in fast mode ($1F), the SE and Classic clock it at 15.6672 MHz and run it in slow mode ($17),
so CLK is 7.8336 MHz on all of them. IWMEdge uses the speed bit of the Mac's mode and only
changes the descriptor: $1F and $0F on the Plus, $17 and $07 on the SE. So a track written with one
descriptor and read with the other has its intervals at known distances from the window edges.
IWMEdge writes a track with one, then reads it back over 12 turns with the other:

| Case | Written | Read | Test interval | Where it falls |
|---|---|---|---|---|
| C8 | 8 MHz | 8 MHz | 48 clocks | the middle of "001" (control) |
| C7 | 7 MHz | 7 MHz | 42 clocks | the middle of "001" (control) |
| P4 | 7 MHz | 8 MHz | 28 clocks | 4 above the first count of "01" |
| P2 | 7 MHz | 8 MHz | 42 clocks | 2 above the first count of "001" |
| E2 | 8 MHz | 7 MHz | 32 clocks | 2 below the last count of "01" |
| E0 | 8 MHz | 7 MHz | 48 clocks | the last count of "001" |

Each case runs on one track of zone 0 (2 to 7) and one of zone 2 (40 to 45). Every interval on the
disk stays between 14 and 48 clocks (1.8 to 6.1 us), about what the 800K drive is made for (ERS
669-0452-A, 2.3.2: 1.89 to 6.36 us), so the other speed mode, which would halve or double them, isn't
used.

A track holds blocks of 16 tests. A block starts with sync groups and a mark (D5 AA B5 and the block
number); each test is 4 sync groups, a D5, the test's index twice, then the test nibble: a 1, the test
interval, then 1s (BF or 9F). The first 8 bits of the test nibble tell what the test interval read as
(FF: one cell shorter, 8F: one longer). The sync groups after it put the IWM back in step whatever it
read. The nibbles of the marks have no two zeros in a row, so none of their intervals is the one P2
and E0 test.

The IWM's mode register can only be written with the drive disabled (IWM spec p. 5), and a disabled
drive stops its motor (ERS 3.2.4.3), so the motor starts again after each mode change, and the turn is
timed by /TACH until it is steady, before the write and before the read. The drive is run as MOOFWrite
runs it: the disk put in is never mounted, the Disk Driver's VBL task is held off, interrupts are
masked, VIA timer 2 is borrowed and bus errors are caught. The IWM goes back to the mode it was found
in after each track.

Each run writes "IWMEdge Log N" next to it. For each track: the turn at the write and at the read
(the difference in parts per million: an interval reads that much longer or shorter), the cells and
blocks written, the block marks and tests found, how many reads of the tests came as each number of
cells, and how many tests read as written every time, never, or both ways, with the share. It also
writes "IWMEdge Nibbles N", the first 3 turns of nibbles read on each track, which
`iwmedge_nibbles.py` shows block by block and turn by turn. It takes about 2 minutes.

In Snow, a track keeps its length in bits whatever the write mode's cell, so a 7 MHz write, with 14 %
more cells in a turn, runs over the first blocks (9 of 67 in zone 0), and Snow's /TACH, 1.5 % off its
turn in zone 0, makes an 8 MHz write lose one. Snow reads a written track bit for bit, in any mode,
so every test reads as written there.
