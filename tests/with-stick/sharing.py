#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""TV and radio share one tuner. Does the second one get "busy"?"""
import argparse
import errno
import os
import sys

import stick

FRONTEND = '/dev/dvb/adapter0/frontend0'
failed = False


def check(name, ok):
    global failed
    failed |= not ok
    print('%-6s %s' % ('OK' if ok else 'WRONG', name), flush=True)


def busy(action):
    try:
        action()
    except OSError as e:
        if e.errno != errno.EBUSY:
            raise
        return True
    return False


def open_tv():
    os.close(os.open(FRONTEND, os.O_RDWR))


def tune_radio(mhz):
    fd = os.open('/dev/radio0', os.O_RDWR)
    try:
        stick.tune_radio(fd, mhz)
    finally:
        os.close(fd)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('tv', type=float, help='frequency of a TV channel, like 506')
    p.add_argument('radio', type=float, help='frequency of a station, like 96.1')
    args = p.parse_args()

    radio = os.open('/dev/radio0', os.O_RDWR)
    check('TV works while the radio device is only open', not busy(open_tv))
    stick.tune_radio(radio, args.radio)
    check('TV is busy while the radio plays', busy(open_tv))
    os.close(radio)
    check('TV works after the radio', not busy(open_tv))

    tv = os.open(FRONTEND, os.O_RDWR)
    stick.tune_tv(tv, args.tv)
    check('TV has a signal', stick.locked(tv, 5))
    check('radio is busy while TV runs', busy(lambda: tune_radio(args.radio)))
    check('TV still has its signal', stick.locked(tv, 0))
    os.close(tv)
    check('radio works after TV', not busy(lambda: tune_radio(args.radio)))
    sys.exit(failed)


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        sys.exit(str(e))
