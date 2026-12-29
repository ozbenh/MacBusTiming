# BusTiming

BusTiming measures how long the processor of a classic 68k Macintosh
takes to read and write the registers of the chips on the logic board:
the VIAs, the SCC (serial), the IWM or SWIM (floppy), the SCSI chip and
the Apple Sound Chip. It compares them with reads and writes of RAM, ROM
and the screen (video RAM), in bytes and in longs, and also measures
instruction fetches with the instruction cache off, data cache line
fills (68030 and 68040), reads that alternate between two places in the
RAM or in the screen, and how much the RAM refresh slows reads.

On the Macintosh Plus, SE and Classic it then runs the sections of
SETiming v2, which it replaces: 68000 instructions with the video taking
its share of the RAM, accesses with fillers, common system calls, each
phase of a SCSI command, and the File Manager. They write a scratch file,
"SETiming Scratch", next to the application and delete it at the end.
`se_compare.py` puts these sections of two results files side by side.

The results help the [Snow](https://github.com/twvd/snow) emulator get the
speed of these accesses right. The program changes nothing on your Mac:
it only reads registers, and only writes back values that a register (or
the screen) already holds.

## Running it

1. Restart the Mac, and don't start any other application.
2. Turn **virtual memory off** (Memory control panel), then restart. With
   virtual memory on, BusTiming stops with a message.
3. Leave the floppy drive empty.
4. Run BusTiming, from one of:
   - `BusTiming.dsk`: 800K disk image;
   - `BusTiming-1.4MB.img`: 1.44 MB (MFM, HFS) disk image, for Macs with a
     SuperDrive whose drive no longer reads 800K disks;
   - `BusTiming.bin`: MacBinary file.

   Copy the application to the hard disk first if you like: it writes its
   results next to itself, so a write-protected floppy won't do.
5. **Don't touch the mouse or the keyboard** until it says it is done. It
   takes under a minute, and about two and a half minutes on a Plus, SE
   or Classic. It first waits 5 seconds to measure the VIA
   clock against the clock of the Mac.
6. When it says "Saved", press Return to quit.

The mouse pointer may stutter while it runs: the program masks interrupts
for a few milliseconds at a time.

It needs Gestalt (System 6.0.4 or later) and is meant for any 68000 to
68040 Mac; so far it has only run on emulators, under System 7.1 and
7.5.5. Under System 6 it can't check the VIA clock (that needs the System
7 Time Manager). It skips what it doesn't know how to measure safely on a
given model.

## What to send back

- The file **"BusTiming Results"**, which the program writes next to
  itself. It is a text file.
- The model of the Mac, and anything that changes its speed or its bus:
  accelerator card, cache card (IIci, IIsi, SE/30 PDS), CPU or clock
  upgrades, the amount and kind of RAM.
- The settings of the Cache Switch or Memory control panels (68030/68040
  caches, 24/32-bit addressing).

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
