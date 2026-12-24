#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""cx231xx: TV never comes back after a USB stall.

If nobody reads for a moment, the stick stops with a stall. The driver has to
clear it, but the one in the kernel just gives up: there is still a signal, but
no data. This watches TV and waits for a stall. In a virtual machine that can
take a few minutes. On a real computer it may never happen.
"""
import argparse
import fcntl
import os
import re
import select
import struct
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../with-stick'))
import stick

DMX_SET_PES_FILTER = 0x40146f2c
WHOLE_STREAM = 0x2000


def give_up(why):
    print(why)
    sys.exit(2)     # 1 means the bug is there


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('mhz', type=float, help='frequency of a TV channel, like 506')
    p.add_argument('--minutes', type=float, default=5, help='how long to wait for a stall, default 5')
    args = p.parse_args()
    if os.geteuid():
        give_up('Run it as root, it watches the USB traffic')

    if not os.path.exists('/sys/class/dvb/dvb0.frontend0'):
        give_up('No TV device')
    usb = os.path.dirname(os.path.realpath('/sys/class/dvb/dvb0.frontend0/device'))
    bus, dev = (int(open('%s/%s' % (usb, n)).read()) for n in ('busnum', 'devnum'))
    subprocess.run(['modprobe', 'usbmon'], check=True)
    monitor = os.open('/sys/kernel/debug/usb/usbmon/%du' % bus, os.O_RDONLY | os.O_NONBLOCK)
    stall = re.compile(rb' C Bi:%d:%03d:\d+ -32 ' % (bus, dev))

    fe = os.open('/dev/dvb/adapter0/frontend0', os.O_RDWR)
    stick.tune_tv(fe, args.mhz)
    if not stick.locked(fe, 5):
        give_up('No TV signal on %g MHz' % args.mhz)
    demux = os.open('/dev/dvb/adapter0/demux0', os.O_RDWR)
    dvr = os.open('/dev/dvb/adapter0/dvr0', os.O_RDONLY | os.O_NONBLOCK)
    fcntl.ioctl(demux, DMX_SET_PES_FILTER, struct.pack('=HxxIIII', WHOLE_STREAM, 0, 2, 20, 4))

    end, data, stalls, text = time.monotonic() + args.minutes * 60, time.monotonic(), [], b''
    while time.monotonic() < end or stalls and time.monotonic() - stalls[-1] < 3:
        ready = select.select([monitor, dvr], [], [], .5)[0]
        now = time.monotonic()
        if dvr in ready:
            try:
                data = now if os.read(dvr, 188 * 4096) else data
            except OSError:         # we were too slow, but there was data
                data = now
        if monitor in ready:
            try:
                text += os.read(monitor, 65536)
            except BlockingIOError:
                pass
            *lines, text = text.split(b'\n')
            # One stall fails all waiting transfers.
            if any(stall.search(line) for line in lines) and (not stalls or now - stalls[-1] > .5):
                stalls.append(now)
                print('%s  stall' % time.strftime('%H:%M:%S'), flush=True)
        if now - data > 3:
            if not stick.locked(fe, 0):
                give_up('The signal is gone, so this says nothing')
            if not stalls:
                give_up('No data for 3 s, but without a stall. That is something else')
            print('BUG: no data for 3 s after a stall, but the signal is there')
            sys.exit(1)
    if not stalls:
        print('No stall in %g minutes, so this says nothing' % args.minutes)
        sys.exit(2)
    print('OK: %d stalls, and TV came back each time' % len(stalls))


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        give_up(e)
