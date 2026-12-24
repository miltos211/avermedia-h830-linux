#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Runs firmware/extract.py on a made-up driver file with a made-up firmware."""
import hashlib
import os
import struct
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../firmware'))
import extract


def block(core, address, data):
    head = struct.pack('>BHH', core, address, len(data))
    total = (head[0] + head[2] + head[4]) * 256 + head[1] + head[3]
    return head + struct.pack('>H', ~total & 0xffff) + data


def check(name, ok):
    if not ok:
        sys.exit(f'extractor: FAILED: {name}')


first = block(1, 0x4100, b'abc')
firmware = first + block(2, 0x5123, bytes(300)) + block(1, 0x6000, b'')
other = first + block(1, 0x7000, b'another chip')
junk = b'MZ' + bytes(range(256)) * 4

# Only the firmware with the right checksum counts, so give it a made-up one.
extract.SHA256 = hashlib.sha256(firmware).hexdigest()

check('firmware between other data', extract.find(junk + firmware + junk) == firmware)
check('firmware at the very end', extract.find(junk + firmware) == firmware)
check('second of two firmwares', extract.find(junk + other + junk + firmware + junk) == firmware)
check('a lone block header in front', extract.find(first[:5] + junk + firmware) == firmware)
check('followed by a block for core 3', extract.find(firmware + block(3, 0x4100, b'x')) == firmware)
check('followed by a cut off block', extract.find(firmware + block(1, 0x4100, junk)[:-1]) == firmware)
check('only another firmware', extract.find(junk + other + junk) is None)
check('empty file', extract.find(b'') is None)
check('cut off', all(extract.find(junk + firmware[:n]) is None for n in range(len(firmware))))
for i in range(len(firmware)):
    broken = bytearray(firmware)
    broken[i] ^= 0x10
    check(f'broken byte {i}', extract.find(junk + bytes(broken) + junk) is None)

print('extractor: OK')
