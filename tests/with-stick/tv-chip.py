#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Does the TV chip survive a channel scan, and come back when it hangs?

As root it also looks in the kernel log if the chip was restarted during the
scan. Then it holds the chip in reset through debugfs, and the driver has to
notice and load the firmware again.
"""
import argparse
import glob
import os
import subprocess
import sys
import time

import stick


def restarts():
    log = subprocess.run(['dmesg'], capture_output=True, text=True).stdout
    return log.count('TV chip stopped answering')


def scan(fe, good):
    errors, before = 0, restarts()
    for channel in range(21, 49):
        try:
            stick.tune_tv(fe, 306 + 8 * channel)
            stick.locked(fe, 1)
        except OSError as e:
            errors += 1
            print('  channel %d: %s' % (channel, e.strerror))
    stick.tune_tv(fe, good)
    again = restarts() - before
    ok = stick.locked(fe, 5) and not errors and not again
    print('%-6s scan of 28 channels, %d errors, %s' % (
        'OK' if ok else 'WRONG', errors,
        'restarts not checked, that needs root' if os.geteuid() else '%d restarts' % again), flush=True)
    return ok


def restart(fe, good):
    with open(glob.glob('/sys/kernel/debug/h830/*/reg')[0], 'w') as reg:
        reg.write('dead')
    start, ok = time.monotonic(), False
    # The first tune can still get the error that made the driver look.
    while not ok and time.monotonic() - start < 40:
        try:
            stick.tune_tv(fe, good)
            ok = stick.locked(fe, 5)
        except OSError:
            time.sleep(1)
    print('%-6s chip was stopped, signal back after %.1f s' % (
        'OK' if ok else 'WRONG', time.monotonic() - start))
    return ok


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('mhz', type=float, help='frequency of a TV channel, like 506')
    args = p.parse_args()

    fe = os.open('/dev/dvb/adapter0/frontend0', os.O_RDWR)
    ok = scan(fe, args.mhz)
    if os.geteuid():
        print('       restart not tested, that needs root')
    else:
        ok &= restart(fe, args.mhz)
    os.close(fe)
    sys.exit(not ok)


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        sys.exit(str(e))
