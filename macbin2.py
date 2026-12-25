#!/usr/bin/env python3
"""macbin2.py <file.bin>: marks a MacBinary file as MacBinary II (version
bytes 122 and 123 = 129) and updates its header CRC. Rez leaves them at 0."""
import binascii
import sys

path = sys.argv[1]
data = bytearray(open(path, "rb").read())
data[122] = data[123] = 129
data[124:126] = binascii.crc_hqx(bytes(data[:124]), 0).to_bytes(2, "big")
open(path, "wb").write(data)
