#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""cx231xx: I2C reads over 4 bytes start at the wrong place.

The driver splits them into pieces of 4 and forgets to send the address, so the
chip goes on where the last read stopped. This only reads the EEPROM at 0x50.
"""
import argparse
import ctypes
import fcntl
import glob
import os
import struct
import sys

I2C_RDWR, I2C_M_RD = 0x0707, 1


def give_up(why):
    print(why)
    sys.exit(2)     # 1 means the bug is there


def read(fd, offset, length):
    a, b = ctypes.create_string_buffer(bytes([offset]), 1), ctypes.create_string_buffer(length)
    messages = ctypes.create_string_buffer(
        struct.pack('@HHHP', 0x50, 0, 1, ctypes.addressof(a)) +
        struct.pack('@HHHP', 0x50, I2C_M_RD, length, ctypes.addressof(b)))
    fcntl.ioctl(fd, I2C_RDWR, struct.pack('@PI', ctypes.addressof(messages), 2))
    return b.raw


def main():
    names = ''.join('\n  %s  %s' % (os.path.basename(d)[4:], open(d + '/name').read().strip())
                    for d in sorted(glob.glob('/sys/bus/i2c/devices/i2c-*')))
    p = argparse.ArgumentParser(description=__doc__, epilog='buses here:' + names,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('bus', type=int, help='N in /dev/i2c-N, the one with the EEPROM')
    args = p.parse_args()

    fd, wrong = os.open('/dev/i2c-%d' % args.bus, os.O_RDWR), 0
    # Reads of 4 bytes are not split, so they are right.
    good = b''.join(read(fd, i, 4) for i in range(0, 256, 4))
    if len(set(good)) < 8:
        give_up('The EEPROM is empty or not on this bus')
    for offset, before, length in (0, 0x10, 16), (0, 0x20, 16), (0x20, 0x40, 16), (0x20, 0x40, 5), (0x21, 0x40, 11):
        read(fd, before, 4)
        got = read(fd, offset, length)
        ok = got == good[offset:offset + length]
        wrong += not ok
        where = ', this is the data at 0x%02x' % (before + 4) if got == good[before + 4:before + 4 + length] else ''
        print('%-5s %2d bytes at 0x%02x%s' % ('OK' if ok else 'BUG', length, offset, '' if ok else where))
    sys.exit(wrong > 0)


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        give_up(e)
