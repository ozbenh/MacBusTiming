"""iwmcheck3_disk.py IN.moof OUT.moof: makes the IWMCheck v3 test disk.

IN is a 400K GCR MOOF with bitstream tracks: a blank HFS volume "IWM Test",
written as a MOOF by Snow. On tracks 32-46 this replaces the bits between
each address field's DE AA and its data mark D5 AA AD with a test pattern
followed by six 10-bit FFs. The data fields are kept. The disk is marked
write-protected and side 1 is dropped.

Tracks 40-45 are those of the IWMCheck v2 disk. The others:

  32-37 1x6 0^k 1x80, k = 2, 3, 4, 5, 6, 8 (gap sweep)
  38    1x120 (all ones)
  39    01 x48
  46    1x8 00 1 0^k 1x16, k by sector: 10 12 14 16 20 24 32 40 48 64

It prints the bit count of each track that IWMCheck v3 times (section G):
they are in its table kRevTracks.
"""
import struct
import sys
import zlib

GCR = [0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
       0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
       0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
       0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF]
DEC = {v: i for i, v in enumerate(GCR)}

SYNC6 = '1111111100' * 6

# The IWMCheck v2 patterns, tracks 40-45
RACQ_A = '0111111110111111111111111100111111110011111111001111111111111001'
RACQ_B = '1111111100111111111111111100111111110011111111001111111111111001'
MIDI = '0' + '1' * 16 + '00' + '1' * 8 + '00' + '1'
ILLUS = '1111111100' * 2 + ''.join(f'{b:08b}' for b in [0xE7, 0x9F, 0xF9, 0xF9, 0x95, 0xA5]) * 8
P3 = '1' * 24 + '1011001110110100111010110010111001101101'
P4 = '0' + '001' * 21
ZERO_RUNS = [3, 4, 5, 6, 8]

# New in v3
GAPS = {32: 2, 33: 3, 34: 4, 35: 5, 36: 6, 37: 8}
LONG_ZEROS = [10, 12, 14, 16, 20, 24, 32, 40, 48, 64]
REV_TRACKS = [8, 24, 47, 56, 72]


def pattern(track, sector):
    if track in GAPS:
        return '1' * 6 + '0' * GAPS[track] + '1' * 80
    if track == 38:
        return '1' * 120
    if track == 39:
        return '01' * 48
    if track == 40:
        return RACQ_A if sector % 2 == 0 else RACQ_B
    if track == 41:
        return MIDI
    if track == 42:
        return ILLUS
    if track == 43:
        return P3
    if track == 44:
        return P4
    if track == 45:
        k = ZERO_RUNS[sector % 5]
        return '11111111' + '00' + '1' + '0' * k + '1111111'
    if track == 46:
        return '1' * 8 + '00' + '1' + '0' * LONG_ZEROS[sector] + '1' * 16
    return None


def nibbles(bits):
    """The IWM's framing over two turns: (value, first bit, bit after)."""
    s = bits + bits
    out, pos = [], 0
    while True:
        p = s.find('1', pos)
        if p < 0 or p + 8 > len(s):
            break
        out.append((int(s[p:p + 8], 2), p, p + 8))
        pos = p + 8
    return out


def load_tracks(d, chunks):
    tmap = chunks[b'TMAP']
    trks = chunks[b'TRKS']
    tracks = {}
    for t in range(80):
        i = tmap[t * 2]
        start, count, nbits = struct.unpack('<HHI', trks[i * 8:i * 8 + 8])
        raw = d[start * 512:(start + count) * 512]
        tracks[t] = ''.join(f'{b:08b}' for b in raw)[:nbits]
    return tracks


def patch(track, bits):
    nib = nibbles(bits)
    n = len(bits)
    cuts = []
    for i in range(len(nib) - 12):
        if nib[i][1] >= n:
            break
        if [x[0] for x in nib[i:i + 3]] != [0xD5, 0xAA, 0x96]:
            continue
        sector = DEC[nib[i + 4][0]]
        assert [x[0] for x in nib[i + 8:i + 10]] == [0xDE, 0xAA]
        start = nib[i + 9][2]
        for j in range(i + 10, i + 40):
            if [x[0] for x in nib[j:j + 3]] == [0xD5, 0xAA, 0xAD]:
                end = nib[j][1]
                break
        else:
            raise SystemExit(f'track {track} sector {sector}: no data mark')
        assert end <= n
        cuts.append((start, end, pattern(track, sector) + SYNC6))
    out, pos = [], 0
    for start, end, new in cuts:
        out.append(bits[pos:start])
        out.append(new)
        pos = end
    out.append(bits[pos:])
    return ''.join(out), len(cuts)


def check(track, bits):
    """Every address field is still followed by its data mark, as the IWM frames it."""
    nib = nibbles(bits)
    n = len(bits)
    found = 0
    for i in range(len(nib) - 3):
        if nib[i][1] >= n:
            break
        if [x[0] for x in nib[i:i + 3]] != [0xD5, 0xAA, 0x96]:
            continue
        assert nib[i + 3][0] == GCR[track & 63], f'track {track}: bad track nibble'
        for j in range(i + 10, i + 120):
            if [x[0] for x in nib[j:j + 3]] == [0xD5, 0xAA, 0xAD]:
                break
        else:
            raise SystemExit(f'track {track}: an address field lost its data mark')
        found += 1
    return found


def main():
    d = open(sys.argv[1], 'rb').read()
    p, chunks = 12, []
    while p + 8 <= len(d):
        cid = d[p:p + 4]
        ln = struct.unpack('<I', d[p + 4:p + 8])[0]
        chunks.append((cid, d[p + 8:p + 8 + ln]))
        p += 8 + ln
    ch = dict(chunks)
    assert b'FLUX' not in ch
    tracks = load_tracks(d, ch)
    info = bytearray(ch[b'INFO'])
    assert info[1] == 1, 'not a 400K GCR MOOF'
    info[2] = 1
    tmap = bytearray(ch[b'TMAP'])
    for t in range(80):
        tmap[t * 2 + 1] = 0xFF
    trks_entries = bytearray(160 * 8)
    data = bytearray()
    block = 3
    largest = 0
    for t in range(80):
        bits = tracks[t]
        if 32 <= t <= 46:
            bits, count = patch(t, bits)
            sectors = check(t, bits)
            assert sectors == count == 10, f'track {t}: {count} patched, {sectors} found'
            print(f'track {t}: {count} sectors patched, {len(bits)} bits')
        if t in REV_TRACKS:
            print(f'track {t}: {len(bits)} bits (timed)')
        raw = int(bits + '0' * (-len(bits) % 8), 2).to_bytes((len(bits) + 7) // 8, 'big')
        raw += b'\0' * (-len(raw) % 512)
        idx = tmap[t * 2]
        struct.pack_into('<HHI', trks_entries, idx * 8, block, len(raw) // 512, len(bits))
        data += raw
        block += len(raw) // 512
        largest = max(largest, len(raw) // 512)
    struct.pack_into('<H', info, 38, largest)
    body = bytearray()
    body += b'INFO' + struct.pack('<I', len(info)) + info
    body += b'TMAP' + struct.pack('<I', len(tmap)) + tmap
    trks = trks_entries + data
    body += b'TRKS' + struct.pack('<I', len(trks)) + trks
    for cid, cd in chunks:
        if cid not in (b'INFO', b'TMAP', b'TRKS'):
            body += cid + struct.pack('<I', len(cd)) + cd
    out = b'MOOF\xff\n\r\n' + struct.pack('<I', zlib.crc32(body)) + body
    open(sys.argv[2], 'wb').write(out)


main()
