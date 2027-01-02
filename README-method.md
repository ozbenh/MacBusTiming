# BusTiming: method and results

This is for us: how BusTiming measures, what each number means, why each
register was chosen, and how the program does on the emulators.

## Stopwatch

VIA1 timer 2 counts the VIA clock (783.36 kHz on all these Macs: C16M / 20,
or the 68000's 7.8336 MHz / 10). The Time Manager owns it and has its
interrupt enabled, so BusTiming only borrows it, in short **windows**:

1. Mask interrupts (SR = $2700).
2. BorrowTimer: disable the T2 interrupt in IER, save whether its flag is
   set, save the count.
3. Run the measurement: load T2 with $FFFF, run the code, read T2.
4. ReturnTimer: reload T2 with the saved count **less the ticks we used**
   (or 1 if the flag was set or the count has run out), so the Time
   Manager gets its interrupt about when it expected it; enable the T2
   interrupt again if it was enabled.
5. Unmask interrupts.

One window holds one timed run (plus a warm-up run on CPUs with caches),
1.5 to 3 ms with interrupts masked. Interrupts are served between windows,
so the mouse and the Time Manager keep going. ASCTester threw the Time
Manager's interrupt away and froze the mouse of a real IIci; this does not.

The timer is read high, low, high. If the two high bytes differ, the low
byte tells which one goes with it (below $80: the first, else the second).

### VBL sync on the 68000 compacts

On the Plus, SE and Classic (and the 512Ke) the video and sound take RAM
cycles from the CPU outside the blanking periods, so code running from RAM
is slowed down at random. There, and only there, a window starts at the
beginning of the vertical blanking, where the CPU has the RAM to itself
for 1.26 ms: wait for Ticks to change (the VBL interrupt was served), wait
about 12 ms with interrupts enabled (a busy loop calibrated against T2),
mask interrupts and poll the CA1 flag in IFR. CA1 is the VBL interrupt on
these machines (Guide to the Macintosh Family Hardware). The flag is left
set, so the VBL interrupt is served late, after the window. A run there is
kept under 600 VIA ticks (0.77 ms). The header says how many windows
missed the VBL ("misses"): they ran unsynchronised.

No other machine uses CA1: on later machines CA1 is a 60.15 Hz tick
generated from the system clock (Mac II, Quadra 700...) or something else,
and their RAM is not shared with the video.

### VIA clock check

The VIA clock is checked against the real time clock, which has its own
32.768 kHz crystal: over 5 seconds of the RTC (the Time global, $20C),
Microseconds() counts VIA ticks converted at the nominal 783.36 kHz, so
`783360 x microseconds / 5000000` is the real VIA clock. This needs the
extended Time Manager (System 7); otherwise the header says "not
measured". Ticks per second is only indicative (±1 tick in 5 s). The
emulators give 783.36 kHz within 15 ppm.

## Timed code

The code is generated at run time, then the instruction cache is flushed:

    move.b d7,(a2)          ; T2 low latch = $FF
    move.b d7,(a3)          ; T2 high = $FF: counts from $FFFF
    loop:
      N times:
        <access>            ; move.b (a0),d0 / move.b d1,(a0) / move.b d1,d0
        k times: move.l d1,d5   ; filler
      dbra d6,loop          ; L times
    move.b (a3),d2          ; T2 high
    move.b (a2),d3          ; T2 low
    move.b (a3),d4          ; T2 high
    rts

- **N** (accesses per block) is the largest that keeps the whole code in
  the instruction cache, at most 64: 240 bytes on the 68020 and 68030 (256
  byte I-cache; the code is aligned on 16 bytes), 2 KB on the 68040. On the
  68000 N is 64.
- **L** (loops) is chosen from a first run with L = 1 so that a run takes
  about 1200 VIA ticks (1.5 ms), 600 on the compacts.
- **k** (fillers per access) is swept: 0 1 2 3 4 5 6 7 8 10 12 ... 256, until
  the fillers take 4.5 us per access.
- The runs are repeated (7 times, 3 on the compacts) and the fastest is
  kept ("raw"); the median is printed too ("med"), and the spread of the
  runs in ticks ("spr").
- **t0**, the cost of the timer start and read with an empty block, is
  measured once and taken off every run.
- On the 68020 and later every window runs the code twice and times the
  second run, so it runs from a warm I-cache.
- On the 68030 and 68040 the **data cache is off** during a window (CACR
  ED, or DE after CPUSHA DC on the 68040), so RAM and ROM reads go to the
  bus and the device accesses reach it whatever the MMU says about their
  cacheability. The data cache is cleared (68030) when it is turned back
  on. The I-cache stays as the system set it (the header shows CACR).

The access instruction is the same size as the register-only one (2
bytes), so the loops differ only by the bus cycle.

### Long accesses and the caches

- **Long accesses** (`.l`: `move.l (a0),d0`, `move.l d1,(a0)`) to RAM, ROM
  and the screen show the width of their bus port: on a 16-bit port a long
  access takes two bus cycles, on a 32-bit port one. The screen long write
  writes back the long read from it.
- **Fetch, I-cache off** (68020 and up) is the register-only code run with
  the instruction cache off (CACR EI on the 68020/68030, IE on the 68040):
  its bus time is what fetching the instructions from RAM costs, prefetch
  included, per access and its k fillers.
- **D-cache hit** and **D-cache line fill** (68030 and 68040) run with the
  data cache on and emptied before each run, reading longs with
  `move.l d16(a0),d0`; after each block, `lea n x step(a0),a0` moves on.
  For the hit, every read is at the same address (step 0): all but the
  first hit the cache. For the line fill the step is 16 bytes, a cache
  line, in a 128 KB buffer: every read misses and fills a line, by a burst
  where the board supports one (on the 68030 with DBE set; without a
  burst the 68030 fills only the long read). The fill less the hit is the
  cost of the line fill. The longer instruction and the `lea` make these
  two a little slower than a plain RAM read even without a cache. The MMU
  table walks of new pages are in there too, once per page.
- **Line write** (68040, v7.8) is `move16 (a0),xxx.l` with the data cache on
  and the source line in it: a MOVE16 reads a cached line from the cache,
  allocates none, and always writes to memory (MC68040UM 4.3.3), so the only
  bus cycle is the write of a line, the same for every instruction. That is
  how copyback RAM is written. The instruction has clocks of its own, which
  may overlap the write, so the time is a ceiling for the bus cycle.
- **Screen line write** (68040, v7.9) is the same MOVE16 to the first whole
  line of the screen, which it writes back as it was. The screen takes another
  time than the RAM for the same instruction. With fillers, the two rows show
  which part of the time is the instruction's own, and which part is the CPU
  waiting for its line to go out on the bus.

### RAM rows and banks (v4)

- **RAM pair +d** reads the RAM buffer and a second address d bytes away
  in turn (`move.b (a0),d0` then `move.b (a1),d0`, N even), for d = 32 B,
  4 KB, 64 KB, 1 MB and 4 MB. Plain RAM read hits one address, so one
  DRAM row; the pairs go to another row (a few KB away and more) and then
  to another bank (MBs away, e.g. soldered RAM against a SIMM), so a cost
  of opening a row or switching banks shows against RAM read. The second
  address is above the buffer when that stays under the RAM top, below it
  otherwise; the table gives it ("in turn with"). The RAM top is the
  logical RAM size (Gestalt 'lram'), 8 MB in the 24-bit address map (but
  at least the buffer: the LC and LC II have 10 MB there). Both are logical
  addresses: with the MMU on, the banks behind them are the ROM's mapping.

### Refresh scan (v4)

The repeats of a run differ by a few ticks on RAM and the screen of real
machines, when ROM and I/O repeat exactly: something delays some DRAM
accesses (refresh, or a clock crossing between the CPU and the DRAM
controller). One access can't be timed (a VIA tick is 32 clocks at 25
MHz), so the scan looks at the runs instead:

- one read and k fillers per loop (N = 1), so the reads come at a fixed
  period; k = 0 to 63;
- RAM read, ROM read (no refresh: the control) and screen read;
- 15 repeats of a run of about 1200 ticks, keeping the fastest, the
  median and the slowest, per loop in clocks, and the spread in ticks.

When the refresh is clocked from the CPU clock, a refresh delays the read
it falls on by what is left of it, and where it falls depends on where
the run starts. When the refresh period T is a multiple of the loop
period (or close to it), every refresh of a run falls at the same place
in the loop, so runs differ by up to one refresh length R per refresh:
the spread peaks at those k, and the slowest run less the fastest, per
refresh, gives R. When they don't line up, the refreshes fall everywhere
and every run pays the same average, about R x R / (2T) per access (the
offset of RAM over ROM). The k of the peaks give T; T and the offset give
R as a check. A clock crossing gives an even spread at every k instead.
Not run on the compact Macs (one VBL wait per window makes it too long).

## The numbers

All times are per access, from the fastest run.

- **raw_ns**: time per access, in ns: `(ticks - t0) / (N x L) x 1276.55`.
- **gap_ns**: the time the k fillers take: register-only at k less
  register-only at k = 0. This is the CPU work between two accesses beyond
  the back to back case. It is measured, not computed from instruction
  timings.
- **over_ns**, **over_clk** (**bus_ns**, **bus_clk** before v5): raw less
  register-only at the same k: what the access adds to an instruction that
  doesn't use the bus. **This is not the bus cycle.** In CPU clocks with
  the clock from Gestalt ('pclk') or, when Gestalt doesn't have it, from a
  table (then marked "assumed"). From v5, an assumed clock more than 10% from
  what the fillers show is replaced by the measured one ("measured", and a
  warning): the LC 475 at 33 MHz. Older files: `bt_report.py` does the same.
- **ram_ns**: raw less RAM read at the same k.

What the numbers mean, per CPU (details in ../bustiming-calibration.md):

- 68030 read: **cycle = raw - 3** clocks: `move.b (a0),d0` is 5 clocks with a
  two-clock read in the manual's tables (11.6). A register-only loop is 2, so
  over_clk = cycle + 1.
- 68030 posted write: the period back to back is about the cycle. This one comes
  from Snow's model, not a known real machine.
- 68020, 68040, 68000: raw times only, not worked out.
- Comparing the same number between a real machine and an emulator says the
  totals agree. Only with right CPU instruction times does it say the bus
  cycles agree.
- A cache card (IIci, IIsi, SE/30) makes RAM and ROM reads loop at the speed of
  a two-clock read: the small loops aren't timing the memory. `bt_report.py`
  warns about it: RAM read raw at most 5.4, or an I-cache off fetch as fast as
  a cached one.

The **Summary** has, per target:

- **b2b_ns**, **b2b_via**: back to back (k = 0), in ns and in VIA clock
  cycles. b2b_via tells the synchronous devices apart: 1.00 on the Mac II,
  LC and IIci VIAs (a VIA access starts on a VIA clock edge and the CPU
  is released half way through the VIA cycle, so back to back accesses
  take one VIA cycle each), 2.00 on the compact Macs (a 68000 VPA cycle
  ends on the E clock edge, and the prefetch between two accesses makes
  the second one miss the next edge).
- **b2b_over**, **b2b_clk** (**b2b_bus** before v5): over_ns and over_clk back to back.
- **floor_ns**, **floor_clk**: the lowest over time along the sweep: the
  access itself once no recovery or synchronisation wait is left.
- **knee_gap_ns**: the filler time from which the bus time is within 1/4
  clock of the floor. For a device with a recovery time, the recovery
  (from the end of an access to the start of the next) is about
  `b2b_bus - floor` and shows as the knee. Example, Mac II SCC: b2b 37
  clocks, floor 3, knee 2.1 us: 34 clocks of recovery after a 3 clock
  access.

For a device synchronous to the VIA clock, the bus time is a saw tooth
over the sweep (it falls as the fillers eat into the wait for the next
edge, then jumps by a VIA cycle), so floor and knee only sample it; read
the table.

### Caveats

- The dbra adds a few clocks once per block. For a synchronous device
  this can push one access in N past a VIA edge: on the IIci the VIA raw
  time is 1 VIA cycle at k = 0 to 4, then rises in small steps (k = 5 to
  8: one access in 13 to 20 takes two cycles) before it is 2 cycles for
  all accesses. The smaller N at large k makes this worse.
- On the 68020/68030 the bus controller takes a write and lets the
  sequencer go on with the next instructions, so fillers overlap a write
  but not a read. A write and a read of the same device can differ in raw
  time for that reason only.
- Reading T2 is a VIA access itself: its synchronisation varies with what
  ran before it by up to one tick, which is at most 1/(N x L) tick per
  access (under 0.01 tick at k = 0).
- On real hardware the RAM refresh (see the refresh scan), the video (compacts outside the VBL,
  and the Plus's sound/disk-speed buffer reads one per line even in the
  VBL) and NuBus video cards on the bus can slow some runs: the fastest run
  is kept, the median shows how often it happens.

## Registers, and why they are safe

Interrupts are masked during every access, so no driver is half way
through a sequence of accesses (SCC pointer, IWM state).

| Device | Access | Why it is safe |
|---|---|---|
| VIA1 | DDRB ($0400) read, IER ($1C00) read, DDRB written back with the value read | No side effect. Not ORA/ORB (handshake), T1/T2 low (clear flags), SR (shift). |
| VIA2 / pseudo-VIA | IER at +$1C13 | A real VIA2 decodes A9-A12 ($1C00: IER), the RBV/V8/Sonora/IOSB pseudo-VIAs the low bits ($13: IER). ASCTester's VIA2 mirror test showed it works on both. |
| SCC | Channel A control (+2) read: RR0; write 0: WR0 null command | With the pointer at 0 (no driver half way) a control read is RR0 and leaves it at 0. On the compacts reads are at $9FFFFA (A21 = 0: /RD) and writes at $BFFFFB (odd: /LDS is /WR), byte accesses only (both strobes at once reset the SCC). |
| IWM / SWIM | See below | |
| 5380 | Register 4 (Current SCSI Bus Status, base+$40) read; register 2 (Mode) written back | Never register 7 (Reset Parity/Interrupt). The Mode register is plain read/write. The write test only runs where the chip is known to be a 5380 (68000 to 68030, not the PowerBook 150), since register 2 is the FIFO of a 53C96. |
| 53C96 | Register 4 (Status, base+$40) read | Never register 5 (Interrupt: reading it clears the interrupt and the status). Only at a known base: $50F0F000 on the Quadra 700, $50F10000 on the IOSB/PrimeTime machines (Centris/Quadra 610/650/800, LC 475/575, Quadra 605). The pseudo-DMA ports ($50F10000 on the Quadra 700, $50F10100 on the IOSB) are never touched. Other 68040 Macs: skipped. |
| ASC | Version ($800) read; $806 written back on the original ASC (version $00) only | $800 is read only. $806 (volume) reads back what was written on the original ASC. |
| RAM | A buffer of the program | |
| ROM | ROMBase + $100 | |
| Screen | First byte at ScrnBase ($824), read, and written back with the value read | Video RAM on most machines, the main RAM on the compacts and the IIci/IIsi, a NuBus card on the Mac II family. Nothing changes on the screen. Interrupts are masked, so the cursor is not drawn over it meanwhile. |

**Compacts**: the low memory SCSIBase ($C00) is not the 5380 on the Plus
and SE (it reads $00049610 and $005FF000 in Snow), so the 5380 is taken at
its fixed address: reads at $580000 + reg x 16, writes at $580001 + reg x
16 (Guide to the Macintosh Family Hardware). The other compact addresses
come from low memory and are checked against the known ones.

**Other machines**: a device pointer from low memory is only used if it
points to I/O space ($F00000-$FFFFFF in 24-bit terms, which covers
$50F00000 and up). AddrMapFlags ($DD0) bits 11, 12 and 13 (VIA2, ASC,
RBV) say which devices exist, but the $0178 ROM (Mac II, IIx, IIcx, SE/30)
and the Portable ROM leave it at $FFFFFFFF: the Mac II family then gets a
VIA2 and an ASC, the Portable and the PowerBook 100 an ASC.

**IOP machines** (IIfx, Quadra 900/950): the SCC and the SWIM are behind
IOPs, and SCSI is not tried for now. The Duos have no internal floppy and
are not probed for one.

**Bus errors** (v7.8): every window, and the reads that look for the chips,
run with the bus error vector taken over (`bt_guard()`). A bus error ends
the window; the caches, the vector and the timer are put back, the results
say which access it was, and it isn't tried again.

**24-bit addressing** (v7.8): the high byte of an address is ignored there,
and the RAM is below $800000. The $F9001000 of the Quadra 700's screen is
then RAM ($1000, as PTEST shows in Snow), so the screen rows are skipped
when the screen's address comes out below $800000. Earlier versions measured
RAM under the screen's name.

### IWM and SWIM

In IWM mode every access sets or clears a state line chosen by the
address ($200 apart: phases, motor, drive select, Q6, Q7). In ISM mode
(SWIM, after the floppy driver switched it for a 1.4 MB disk, or for good
on some machines) the same addresses are registers, and some reads have
side effects (data and mark pop the FIFO, error clears, parameter
advances). BusTiming only uses accesses that are harmless in both modes:

    $1C00   IWM: Q7L          ISM: read mode register
    $1A00   IWM: Q6H          ISM: read setup register
    $1C00   IWM: Q7L (status) ISM: read mode register    <- timed access
    $1800   IWM: Q6L          ISM: read phases register  (after)

In IWM mode this reads the status register (Q6 high, Q7 low) and leaves
Q6 and Q7 low, the idle state. The probe at the start reads the same
sequence once, with $1C00 three times after $1A00: the ISM mode register
has bit 6 set and always reads the same; the IWM status register has bit 6
clear and its last two reads are the same. Anything else: not measured
("unknown"). Until v7.7 the reads at $1A00 and $1C00 had to match, as they
do on emulators. On every real chip in IWM mode measured, the read that
sets Q6 doesn't give the status yet (FF FF 97 on the IIci and the Quadra
700), so the IWM was never measured there. If the drive is
enabled (IWM status bit 5) or the ISM motor, action or write bits are set,
it waits up to 10 s for the floppy driver to turn the motor off, then
gives up ("busy"). The target is named "IWM status read" or "ISM mode
read" after the mode found.

## Results on the emulators

The full results files are in [results/](results/).

`bt_report.py <file>...` turns results files into raw clocks, 68030 cycles,
recovery times and VIA synchronisation in words; `bt_report.py -c
<file>...` puts several of them side by side in one table.

Built from Snow lc-family 5a5749d2 (origin/master + the LC series, VIA
cycles releasing the CPU half way through) and q700 c4202b61 for the
Quadra 700, System 7.1; MAME e9972422ce0 (a subset
build) with System 7.1 (Quadra 700, LC III) or 7.5.5 (Quadra 800,
Centris 650, LC 475). Bus time back to back and floor, in CPU clocks.

| Machine | RAM rd | ROM rd | VIA b2b | SCC b2b / floor | IWM/SWIM | SCSI | ASC rd / wr |
|---|---|---|---|---|---|---|---|
| Snow Plus, SE (7.8336 MHz) | 4 | 4 | 2.00 VIA cycles | 4 / 4 | 4 | 4 | - |
| Snow Portable (15.67 MHz) | 5 | 6 | 1.01 VIA cycles | 26.8 (32 clk period) / 4 | 4 | 4 | 4 / 4 |
| Snow Mac II (15.67 MHz) | 5 | 5 | 1.00 VIA cycle | 34.9 (37 clk period) / 3 | 4 | 4 | 5 / 4 |
| Snow IIx | 4 | 4 | 1.00 VIA cycle | 34.9 / 3 | 4 | 4 | 5 / 4 |
| Snow LC (15.67 MHz) | 4 | 5 | 1.00 VIA cycle | 4 / 4 | 4 | 4 | 4 |
| Snow Quadra 700 (25 MHz) | 2 | 2 | 2 clk | 2 | 13 | 2 | 2 |
| MAME Quadra 700 | 4 (wr 2) | 4 | 1.00 VIA cycle | 1.00 VIA cycle | 9 | 7 | 4 |
| MAME Centris 650, LC 475 | 4 (wr 2) | 4 | 1.00 VIA cycle | 1.00 VIA cycle | 9 (ISM) | 7 | 4 |
| MAME Quadra 800 (33 MHz) | 4 (wr 2) | 4 | 1.00 VIA cycle | 1.00 VIA cycle | 9 (ISM) | 7 | 4 |
| MAME LC III (25 MHz) | 3 (wr 2) | 3 | 1.00 VIA cycle | 3 (wr 2) | 8 (ISM) | 3 (wr 2) | 3 |

Snow, what its bus code models, and what the program found:

- Mac II (macii/bus.rs): RAM and ROM 2 wait states on the 68020 (5 clocks),
  1 on the 68030 (4); IWM and SCSI +1 (4); ASC read +2 (5), write +1 (4);
  VIA cycles start on a VIA clock edge and last a VIA cycle, the CPU
  being released half way through it (1 VIA cycle back to back, floor
  half a VIA cycle); the SCC is held off for 2.2 us (34 clocks) after a 3
  clock access (37 clock period). All recovered.
- Plus/SE (compact/bus.rs): E clock synchronous VIA (VPA cycle from the E
  edge, 10 clocks, as in the MC68000 User's Manual, Appendix B: VPA
  recognised up to 3 clocks after E falls ends with the next fall of E,
  later than that it waits one more E cycle), no wait states elsewhere. Recovered: VIA floor 10.0
  clocks, 2 E cycles back to back; everything else 4 clocks.
- LC (maclc/bus.rs): I/O 1 wait state (4 clocks), RAM 1 (4), ROM 2 (5); a
  VIA cycle as on the Mac II (1 VIA cycle back to back). Recovered.
- Portable (portable/bus.rs): RAM 1 and ROM 2 wait states, SCC recovery
  1.8 us after a 4 clock access (32 clock period); VIA cycle as on the
  Mac II (the GLU makes the VIA clock and chip select, not the 68000's E
  clock). Recovered.
- Quadra 700 (q700 branch): only the SWIM has wait states (2 + 11 = 13
  clocks); the VIA, SCC, SCSI and ASC accesses are plain 2 clock cycles.
  Recovered. MAME has VIA and SCC accesses synchronous to the VIA clock
  (1 VIA cycle back to back), 7 clocks for the 53C96, 9 for the SWIM, 4
  for RAM reads: real hardware will tell.

## Results on real hardware

The full results files are in [results/](results/), named `hw-*.txt`.
over_clk back to back and floor, in CPU clocks (bt_report gives cycles).

| Machine | RAM rd / wr | ROM rd | VIA1 b2b / floor | VIA2 | SCC rd b2b / floor | SCSI rd / wr | ASC rd / wr |
|---|---|---|---|---|---|---|---|
| Macintosh IIci (25 MHz 68030, System 7.1) | 3 / 3 | 3 | 1.00 VIA cycle / 15.9 (half a VIA cycle) | 6 (RBV) | 11 / 8 | 6 / 4 | 9 / 7 |
| Macintosh LC II (15.6672 MHz 68030, System 6.0.7) | 6 / 6 (4-clock grid) | 5 | 1.05 VIA cycle / 18.9 | 6 (V8, 4-clock grid) | 40.8 / 13.2 | 5 / 3 | 6 / - |
| Macintosh LC III (25 MHz 68030, System 7.1) | 6 / 5 (posted) | 6 | 1.00 VIA cycle / 23.6 (0.74 VIA cycle) | 5 (Sonora) | 10 / 9 | 6 / 6 | 5 / - |
| Macintosh LC (15.6672 MHz 68020, System 7.1, v3) | 6 / 6 (4-clock grid) | 5 | 2.00 VIA cycles / 23.5 | 6 (V8, 4-clock grid) | 40.9 / 13.2 | 5 / 3 | 6 / - |
| Quadra 610 (25 MHz 68040, System 7.5.5, v1) | 5.1 / 4.1 (posted) | 5 | 1.00 VIA cycle / 24.4 | 11.3 (IOSB) | 17.3 / 16.3 | 11.3 / - | 12.2 / - |
| LC 475 (**modified, not stock speed:** about 33 MHz 68040, see the warning below; System 7.5.5, v1) | 6.1 / 5.1 (posted) | 7 | 1.00 VIA cycle / 29.6 | 11.3 (PrimeTime) | 20 / 16.3 | 12.3 / - | 12.5 to 13 / - |

What the IIci shows (corrected 2026-10-31: this IIci most likely has a cache card, see
"The numbers"; its RAM, ROM and screen figures aren't memory timing, and the clocks
below are over_clk, not cycles):

- VIA1 is synchronous with the VIA clock: one access per VIA cycle back to
  back, reads and writes, and an isolated read takes half a VIA cycle
  (636.8 ns, the period being 1276.4 ns). The access starts on a VIA clock
  edge and the CPU is released half way through the VIA cycle, once the
  data from the VIA is latched; held to the end of the cycle, it would miss
  the next edge and take two VIA cycles per access. The sweep is the saw
  tooth of a half cycle: one VIA cycle up to about 650 ns of fillers, two
  from 820 ns. Snow's Mac II, LC and Portable model this.
- VIA2 is the RBV, a flat 6 clocks with no VIA clock synchronisation.
- The other devices have flat bus times over the sweep (within 4 ns), so
  they are timed in CPU clocks with nothing slower behind them: RAM and ROM
  3 clocks (1 wait state), 5380 6, ASC 9; the SCC 8 with a recovery of
  about 160 ns between two accesses.
- Writes overlap the fillers (the 68030 takes the write and goes on), so
  their floor is about 0: with enough fillers a write to the VIA, SCC,
  5380 or ASC costs nothing more than an instruction without one.
- The IWM/SWIM probe read FF FF 97 FF, which it didn't recognise: the
  floppy controller was not measured.

What the LC II shows:

- System 6.0.7: Gestalt says LC (the LC II has the same ROM) and the VIA
  clock is not measured (no extended Time Manager), so the nominal
  783.36 kHz is assumed. The SWIM was in ISM mode, so the ISM was measured.
- VIA1 is synchronous with the VIA clock like on the IIci, but the CPU is
  released near the end of the VIA cycle, not half way: one VIA cycle per
  access back to back only with no filler (1344 ns, about 1.05 cycles); a
  single filler (2 clocks) makes it two cycles (2551 ns), and three cycles
  start between k = 10 and 12. An isolated read costs at least 18.9
  clocks. So the release is about 1 to 2 clocks before the next VIA edge
  (or the V8 still takes a request that late after the edge: the numbers
  can't tell these apart). Writes are one cycle back to back too, their
  cost otherwise hidden by the fillers.
- RAM, VIA2 and the ASC (all inside the V8) are on a 4-clock grid: 6 clocks
  when the access comes in phase, 8 when it doesn't, alternating with the
  parity of k (a filler is 2 clocks). RAM writes back to back come every 8
  clocks; with fillers they cost nothing.
- ROM 5 clocks flat, 5380 read 5 flat, 5380 writes back to back every 5.
- SCC: an isolated read is 13.2 clocks; reads and writes back to back come
  every 2742 ns (43 clocks), flat up to about 1.9 us of fillers: a
  recovery enforced by the hardware.
- ISM mode register read: 7 clocks isolated, back to back one every 13.
- A filler (`move.l d1,d5`, from the cache) takes 2.14 clocks, against
  2.005 on the IIci: something stalls cached execution about 7% of the
  time (the bus times are differences at the same k, so they still come
  out close to whole clocks). Not explained.

Snow's LC II (lc-family 963b273c, System 7.1; results/snow-lcii.txt) at
the time: RAM, VIA2, SCC, IWM, 5380 and ASC all 4 clocks flat, ROM 5, VIA1
floor 10.8 with one cycle back to back up to k = 4; its SWIM was in IWM
mode. To be compared again once Snow's 68030 model has changed (caches,
instruction timings, long word prefetch), before changing the LC bus.

What the LC III shows (25 MHz, a clock is 40 ns, a VIA cycle 31.9 clocks):

- VIA1 is synchronous with the VIA clock, released at about 0.7 of the
  VIA cycle: one cycle per access back to back up to 4 fillers (327 ns),
  two from 5 (409 ns); an isolated read costs at least 23.6 clocks.
  Between the IIci (half) and the LC II (near the end). Writes: one cycle
  back to back, otherwise hidden by the fillers.
- RAM read 6 clocks, ROM 6, 5380 read 6, all flat (no grid as on the V8).
  RAM writes are posted; back to back they come every 5.3 clocks, 5380
  writes every 6.
- VIA2 (Sonora) and the ASC 5 clocks flat.
- SCC: read 9 clocks isolated; reads and writes back to back every 12
  clocks (482 ns), a short recovery.
- ISM mode register read: 6 clocks isolated, back to back every 10 (403 ns).
- A filler takes 2.01 clocks, as on the IIci: the LC II's 2.14 is the V8's.
- CACR reads $3111. Snow and MAME read $3911: they return the
  write-only CD bit (bit 11), which reads as 0 on a 68030.
- The SWIM probe reads 40 28 40 F6 (Snow and MAME: 60 44 60 F0).

Snow's LC III (lc-family 963b273c, results/snow-lciii.txt) at the time:
RAM read 5, write 4 (not posted), ROM 5, VIA2/SCC/5380/ASC 4 flat with no
SCC recovery, ISM 4 isolated and every 11 clocks back to back; VIA1 one
cycle back to back up to 7 fillers (574 ns), floor 19.3 (released half
way). To be compared again once Snow's 68030 model has changed.

What the LC 475 shows (results/hw-lc475.txt, v1, System 7.5.5, compared with
the Quadra 610, results/hw-quadra610.txt, same ROM and the same family of
chips):

**Warning: not a stock machine.** A stock LC 475 runs at 25 MHz and this one
measures about 33 MHz. The owner confirms it has been modified, apparently a
CPU replacement, though that is hard to tell (only the 33 MHz is measured).
It is still useful as a reference point for the timings of this family of
chips, but do not use these numbers as those of a stock LC 475. The RAM,
ROM, 53C96, ASC and SCC recovery figures may differ at 25 MHz.

- This LC 475 does not run at 25 MHz. Gestalt has no 'pclk', so the file
  assumes 25 MHz, but a filler takes 30.4 ns against 39.9 ns on the Quadra
  610: about 32.9 MHz. Its bus_clk column and floor_clk are therefore
  wrong by that factor (bt_report.py corrects for it): all the clocks here are
  from bus_ns at 30.43 ns per clock. A clock of 33 MHz is the reading that
  fits: VIA2 and the ISM then come out equal to the Quadra 610's clock for
  clock, over the whole sweep (11.3 11.5 11.3 11.0, repeating every 4
  fillers).
- Same number of clocks as the Quadra 610: VIA2 11.3, ISM mode read 11.3
  (one every 16 back to back), SCC read 16.3. These cycles are counted in
  bus clocks, and go faster with the clock.
- More clocks at the higher clock, as if timed to keep a minimum in ns (or
  set up for the speed): RAM read 6.1 against 5.1 (186 ns, 206 ns), RAM
  writes posted, back to back every 6.1 against 5.1; ROM 7 against 5 (213
  ns, 200 ns); 53C96 status 12.3 against 11.3; ASC 12.5 to 13 against 11.8
  to 12.8 (both uneven over the sweep, not a plain saw tooth).
- SCC reads and writes back to back come every 21 clocks (639 ns). On the
  Quadra 610 writes come every 14 (560 ns), and its reads, at 17.3, are too
  long to show a recovery. The recovery does not follow the clock or stay
  constant in ns. Not explained.
- VIA1 is synchronous with the VIA clock, one access per VIA cycle back to
  back. The floor is 900 ns (0.71 VIA cycle; the Quadra 610 975 ns, 0.76).
  The one cycle per access holds up to 12 fillers (365 ns; the Quadra 610 7,
  279 ns); it reaches two cycles between 425 and 486 ns of fillers and three
  between 1706 and 1949 ns. Writes one cycle back to back, hidden from about
  1276 ns of fillers.
- The probe reads 60 4C 60 F0 (the Quadra 610 40 28 40 F6), the two values
  also seen on the LC III.
- MAME's LC 475 (results/mame-lc475.txt: RAM 4, ROM 4, SWIM 9, 53C96 7, ASC
  4, SCC synchronous with the VIA clock) is well under the real machine, and
  the real SCC is not synchronous with the VIA clock. Snow has no LC 475.

The same machine then ran v4 (results/hw-lc475-v4.txt, same warning). The v1
numbers come back the same. In clocks of 30.43 ns, which again is not what the
file's clk columns use:

- RAM and ROM longs cost the same as bytes (32-bit): RAM 6.1, ROM 7.
- RAM pairs at +32 B to +4 MB cost the same as RAM read, 6.1: no cost for
  changing row or bank that shows here, and so no gain from staying in a row.
- The screen ($51901000) is faster than the RAM: read 4.1 for bytes and longs,
  writes posted, back to back every 4.1. The repeats spread by up to 25 ticks,
  against 0 to 2 for the RAM: something else uses the video RAM, most likely
  the video itself.
- I-cache off fetch: each filler adds 108 ns, 3.6 clocks, which is 7.1 clocks
  per long, so one 6.1 clock RAM read (and its 1 clock of execution) per two
  2-byte fillers.
- D-cache hit costs nothing over a filler. A line fill comes every 16 clocks
  back to back (491 ns), flat up to 8 fillers, with a floor of 6.1 (the RAM
  read): the CPU goes on once it has the long it wants, while the rest of the
  line arrives.
- Refresh scan: no peaks. RAM spreads by at most 2 ticks at any k and ROM by
  at most 1, so this method sees no refresh here. T and R are not known.

No Quadra 610 v4 run exists to compare these with.

The same machine then ran v5 under System 7.1.1 in 32-bit mode
(results/hw-lc475-v5.txt), with the RAM buffer at $02272510 instead of
$00545670 and 36 MB of RAM top. Every access comes back the same up to 12 fillers: within 7 ns (the screen)
and 5 ns (the others) of v4. v5 measured the clock itself (32.92 MHz) and warned. So neither
the system, the address mode nor the place in RAM changes the timing.

ASCTester points to the first LC 475 data being from a different, likely stock
machine: asctester/v5draft5-real-lc475.txt has BoxFlag 83 and System 7.5.3 and
takes 1159 VIA ticks to fill FIFO A (the Quadra 610 1130), against BoxFlag 84
and 931 ticks here, on the same machine as this BusTiming run. BusTiming was
not run on that other machine. The schematics explain the BoxFlag: the low
bits of the CPU ID at $5FFFFFFC are the system clock straps (sheet 7, R21/R22
and R24/R25), and the ROM's product tables give $2221 BoxFlag 83 and $2222 BoxFlag
84. So BoxFlag 84 means a board strapped for 33 MHz, as measured here. See
../lc475-notes/00-model-data.md.

### BusTiming v3 runs (2026-10-26)

The IIci, LC, LC II and LC III ran v3 under System 7.1:
results/hw-maciici-v3.txt, hw-maclc-v3.txt (the first LC run),
hw-maclcii-v3.txt and hw-maclciii-v3.txt. The v1 numbers come back the
same on every machine, to a few hundredths of a clock. The VIA clock is
now measured on all four (783.33 to 783.45 kHz). Under 7.1 the LC and
LC II SWIM is in IWM mode and the probe (FF E7 97 FF, FF DF 97 FF) is not
recognised, so the floppy controller is not measured there; the LC III
probe reads 60 4C 60 F0 this time (40 28 40 F6 in v1).

New in v3:

- IIci: RAM, ROM and screen 3 clocks for bytes and longs (the screen is
  in RAM bank A); I-cache off fetch fully hidden; D-cache hit 3.1, line
  fill 14 back to back with a floor of 4.4.
- LC and LC II (V8): a long read or write of the RAM or the screen takes
  10.2 to 10.3 clocks, a byte or word 6: the second 16-bit half ends 4
  clocks (one slot) after the first, not on a new 6-clock cycle. The
  screen behaves exactly as the RAM, its writes posted too. ROM longs 5
  (32-bit). I-cache off fetch about 4.3 clocks per 2-byte filler. LC II
  D-cache hit 3.1, line fill 10.5 (a long read, no burst).
- LC III (Sonora): RAM and ROM longs as bytes (32-bit). The screen is
  16-bit and slower than the 1 wait state Snow assumed: byte read 6.1,
  write 3.2 posted (both as the RAM), long read 11.2, long write 7.4
  back to back. I-cache off fetch 1.7 clocks per filler. D-cache hit 3.1,
  line fill 11.5 back to back with a floor of 7.4.

The LC (68020) and the LC II (68030), both on the V8, differ only on
VIA1: the LC takes 2 VIA cycles back to back even with no filler (LC II:
1), and its sweep reaches each next VIA cycle one step of k earlier. Same
release point, but the 68020 starts its next access a little later than
the 68030 and misses the edge. Not worth fitting before Snow's 68020 and
68030 instruction timings are right.

Snow after these runs (lc-family 3d8357ae "LC: overlap the halves of
long V8 RAM accesses"; results/snow-maclc-v3.txt, snow-lcii-v3.txt,
snow-lciii-v3.txt): V8 RAM and screen longs 10.0 to 10.1 clocks, screen
writes posted; everything else on the V8 as before. Left for the CPU
side: posted writes to devices (VIA, SCC, 5380), I-cache off fetch
(Snow fetches a word per bus cycle: 6.1 clocks per filler on the LC II,
4.1 on the LC III), the D-cache, and the LC's VIA1 2 cycles. A Sonora
video RAM of 3 wait states for reads and 0 for writes
(results/snow-lciii-v3-sonora-vram.txt) gives byte read 6.0 and write
2.9 as on the real LC III, long read 11.9 (real 11.2) and long write 6.0
(real 7.4): the long accesses need more than wait states.

This says nothing about the GLUE of the Mac II, IIx and IIcx: that needs
its own run.

## LC475Check and the first LC 475 fit (2026-10-31)

`lc475check.c` is a second program on the image, for the LC 475 family: old DAFB addresses, MEMCjr and PrimeTime registers, RAM banks, and VIA 2 flags (makes the idle 53C96 raise an illegal command interrupt). Needs 32-bit addressing, VM off. Run on Snow only so far. `results/snow-lc475-fit1.txt` is Snow's LC 475 after the first fit to `hw-quadra610.txt`.
