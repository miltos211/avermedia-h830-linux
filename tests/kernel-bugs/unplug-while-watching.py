#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""dvb-core: unplugging hangs while a program waits for TV data.

The kernel waits until the program closes the device, but does not wake it up.
The program waits for data that never comes. Until it is killed, that USB hub
sees no new devices. It switches the stick off in software and on again, you
don't have to pull it. No crash.
"""
import argparse
import fcntl
import multiprocessing
import os
import struct
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../with-stick'))
import stick

DMX_SET_PES_FILTER = 0x40146f2c
WHOLE_STREAM = 0x2000


def give_up(why):
    print(why)
    sys.exit(2)     # 1 means the bug is there


def watch(mhz, ready):
    fe = os.open('/dev/dvb/adapter0/frontend0', os.O_RDWR)
    stick.tune_tv(fe, mhz)
    if not stick.locked(fe, 5):
        give_up('No TV signal on %g MHz' % mhz)
    demux = os.open('/dev/dvb/adapter0/demux0', os.O_RDWR)
    dvr = os.open('/dev/dvb/adapter0/dvr0', os.O_RDONLY)
    fcntl.ioctl(demux, DMX_SET_PES_FILTER, struct.pack('=HxxIIII', WHOLE_STREAM, 0, 2, 20, 4))
    try:
        while os.read(dvr, 188 * 64):
            ready.set()
    except OSError:
        pass


def switch(path, value):
    with open(path, 'w') as f:
        f.write(value)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('mhz', type=float, help='frequency of a TV channel, like 506')
    args = p.parse_args()
    if os.geteuid():
        give_up('Run it as root')

    if not os.path.exists('/sys/class/dvb/dvb0.frontend0'):
        give_up('No TV device')
    path = os.path.dirname(os.path.realpath('/sys/class/dvb/dvb0.frontend0/device')) + '/authorized'
    ready = multiprocessing.Event()
    viewer = multiprocessing.Process(target=watch, args=(args.mhz, ready))
    viewer.start()
    if not ready.wait(10):
        viewer.kill()
        give_up('No TV data')
    off = multiprocessing.Process(target=switch, args=(path, '0'))
    start = time.monotonic()
    off.start()
    off.join(10)
    hangs = off.is_alive()
    if hangs:
        print('BUG: still not unplugged after 10 s, it waits here:')
        print(open('/proc/%d/stack' % off.pid).read(), end='')
    else:
        print('OK: unplugged after %.1f s' % (time.monotonic() - start))
    viewer.kill()
    off.join()
    switch(path, '1')
    sys.exit(hangs)


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        give_up(e)
