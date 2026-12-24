#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Cut the AF9033 firmware for the H830 out of AVerMedia's AVerPola.sys.

Usage: extract.py AVerPola.sys OUTPUT

An image is a chain of blocks, each with a 7 byte big-endian header:
core (1 or 2), address, length, checksum. The driver holds several images.
Only the one tested on the H830 is written.
"""
import hashlib
import struct
import sys

SHA256 = 'c47dfc77fc93883a4fa7043315988b28240dfef4bfa879a7c0bed9f1b8f8ae50'
START = struct.pack('>BHH', 1, 0x4100, 3)       # header of the first block


def image_at(data, pos):
    """Follow the block chain from pos and return its bytes."""
    end = pos
    while end + 7 <= len(data):
        core, _, length, checksum = struct.unpack_from('>BHHH', data, end)
        h = data[end:end + 5]
        # Not a plain sum: odd bytes count as the low half of a word.
        if checksum != ~((h[0] + h[2] + h[4]) * 256 + h[1] + h[3]) & 0xffff:
            break
        if core not in (1, 2) or end + 7 + length > len(data):
            break
        end += 7 + length
    return data[pos:end]


def find(data):
    pos = data.find(START)
    while pos >= 0:
        image = image_at(data, pos)
        if hashlib.sha256(image).hexdigest() == SHA256:
            return image
        pos = data.find(START, pos + 1)
    return None


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__.strip())
    with open(sys.argv[1], 'rb') as f:
        image = find(f.read())
    if image is None:
        sys.exit('This driver does not contain the H830 firmware')
    with open(sys.argv[2], 'wb') as f:
        f.write(image)


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        sys.exit(str(e))
