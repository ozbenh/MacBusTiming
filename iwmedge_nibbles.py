#!/usr/bin/env python3
"""iwmedge_nibbles.py <IWMEdge Nibbles N> [track]: the tests of each block of
each track, turn by turn, from the nibbles IWMEdge saved (its first 3 turns).
'.' a test read as written, '-' one cell shorter, '+' one cell longer, '?'
anything else, ' ' not found."""
import struct
import sys

CASES = ["C8", "C7", "P4", "P2", "E2", "E0"]
TEST_CELLS = [3, 3, 2, 3, 2, 3]
CLASS = {0xFF: 1, 0xBF: 2, 0x9F: 3, 0x8F: 4, 0x87: 5}
INDEX = [n for n in range(0x80, 0x100)
         if "00" not in format(n, "08b") and n not in (0xD5, 0xAA, 0xB5, 0xFF)][:16]


def records(data):
    p = 0
    while p + 24 <= len(data):
        magic, where, tach_write, tach_read, turn, count = struct.unpack(">4sIIIII", data[p:p + 24])
        if magic != b"IWME":
            raise SystemExit("bad record at %d" % p)
        yield where >> 16, where & 0xFFFF, tach_write, tach_read, turn, data[p + 24:p + 24 + count]
        p += 24 + count


def parse(nib):
    """[(block, {test: class})] in the order read"""
    out = []
    block = None
    last = -1
    p = 0
    while p + 6 <= len(nib):
        if nib[p:p + 3] == b"\xD5\xAA\xB5":
            hi, lo, check = (INDEX.index(x) if x in INDEX else -1 for x in nib[p + 3:p + 6])
            block = None
            if min(hi, lo, check) >= 0 and check == hi ^ lo:
                block = (hi << 4 | lo, {})
                out.append(block)
            last = -1
            p += 6
            continue
        if nib[p] == 0xD5 and nib[p + 1] in INDEX and nib[p + 2] in INDEX \
                and INDEX.index(nib[p + 1]) == INDEX.index(nib[p + 2]) ^ 15:
            t = INDEX.index(nib[p + 1])
            if t <= last:
                block = None
            last = t
            if block is not None:
                block[1][t] = CLASS.get(nib[p + 3], 0)
            p += 4
            continue
        p += 1
    return out


def main():
    data = open(sys.argv[1], "rb").read()
    only = int(sys.argv[2]) if len(sys.argv) > 2 else None
    for track, case, tach_write, tach_read, turn, nib in records(data):
        if only is not None and track != only:
            continue
        n = TEST_CELLS[case]
        print("track %d, %s: turn %d VIA clocks at the write, %d at the read; %d nibbles a turn, %d saved"
              % (track, CASES[case], tach_write, tach_read, turn, len(nib)))
        for block, tests in parse(nib):
            row = ""
            for t in range(16):
                c = tests.get(t)
                row += " " if c is None else "." if c == n else "-" if c == n - 1 else "+" if c == n + 1 else "?"
            print("  %3d %s" % (block, row))


main()
