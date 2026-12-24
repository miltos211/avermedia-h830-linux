#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Watch one TV frequency and count what goes wrong. Saves nothing.

broken   the TV decoder could not repair the packet: antenna or signal
gaps     a stream skipped ahead, so packets were lost on the way to the
         program: driver, USB or a busy computer. It does not say how many
breaks   how often that happened. One break usually hits many streams, so
         there are more gaps than breaks
"""
import argparse
import errno
import fcntl
import os
import select
import struct
import sys
import time

import stick

# From linux/dvb/dmx.h
DMX_SET_PES_FILTER, DMX_SET_BUFFER_SIZE = 0x40146f2c, 0x6f2d
WHOLE_STREAM, EMPTY = 0x2000, 0x1fff

last, pids = {}, set()
total = {'packets': 0, 'broken': 0, 'gaps': 0, 'breaks': 0, 'too slow': 0}
longest = 0


def count(data):
    for i in range(0, len(data) - 187, 188):
        flags = data[i + 3]
        pid = (data[i + 1] & 0x1f) << 8 | data[i + 2]
        if data[i] != 0x47 or data[i + 1] & 0x80:
            total['broken'] += 1
            last.pop(pid, None)
            continue
        # The counter only moves with data. A repeated packet is allowed.
        if pid == EMPTY or not flags & 0x10:
            continue
        pids.add(pid)
        number = flags & 15
        announced = flags & 0x20 and data[i + 4] and data[i + 5] & 0x80
        if pid in last and not announced and number not in (last[pid], (last[pid] + 1) & 15):
            total['gaps'] += 1
        last[pid] = number
    total['packets'] += len(data) // 188


def watch(dvr, seconds):
    global longest
    # The first few packets are old ones, still in the stick from last time.
    end = time.monotonic() + 1
    while time.monotonic() < end:
        if select.select([dvr], [], [], .1)[0]:
            os.read(dvr, 188 * 4096)
    start = before = time.monotonic()
    shown, minute, last_break = dict(total), 1, 0
    while True:
        now = time.monotonic()
        longest = max(longest, now - before)
        if now - start >= minute * 60:
            new = {k: total[k] - shown[k] for k in total}
            print('%s  minute %-4d %6.1f MB  broken %-5d gaps %-5d breaks %d' % (
                time.strftime('%H:%M:%S'), minute, new['packets'] * 188 / 1e6,
                new['broken'], new['gaps'], new['breaks']), flush=True)
            shown, minute = dict(total), minute + 1
        if now - start >= seconds:
            return
        if not select.select([dvr], [], [], .25)[0]:
            continue
        try:
            data = os.read(dvr, 188 * 4096)
        except OSError as e:
            if e.errno != errno.EOVERFLOW:
                raise
            total['too slow'] += 1
            last.clear()
            continue
        longest = max(longest, time.monotonic() - before)
        before = time.monotonic()
        gaps = total['gaps']
        count(data)
        # Slow streams notice a break later than fast ones.
        if total['gaps'] > gaps:
            total['breaks'] += before - last_break > 1
            last_break = before


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('mhz', type=float, help='frequency of a TV channel, like 506')
    p.add_argument('--minutes', type=float, default=1)
    p.add_argument('--bandwidth', type=int, choices=(6, 7, 8), default=8, help='in MHz, default 8')
    p.add_argument('--adapter', type=int, default=0, help='N in /dev/dvb/adapterN, default 0')
    args = p.parse_args()

    path = '/dev/dvb/adapter%d/' % args.adapter
    fe = os.open(path + 'frontend0', os.O_RDWR)
    stick.tune_tv(fe, args.mhz, args.bandwidth)
    if not stick.locked(fe, 5):
        sys.exit('No TV signal on %g MHz' % args.mhz)

    demux = os.open(path + 'demux0', os.O_RDWR)
    dvr = os.open(path + 'dvr0', os.O_RDONLY | os.O_NONBLOCK)
    fcntl.ioctl(dvr, DMX_SET_BUFFER_SIZE, 188 * 65536)
    # input: frontend, output: dvr0, type: other, start right away
    fcntl.ioctl(demux, DMX_SET_PES_FILTER, struct.pack('=HxxIIII', WHOLE_STREAM, 0, 2, 20, 4))

    start = time.monotonic() + 1
    try:
        watch(dvr, args.minutes * 60)
    except KeyboardInterrupt:
        print()
    seconds = time.monotonic() - start
    print('%.1f minutes, %.2f MB/s, %d streams' % (
        seconds / 60, total['packets'] * 188 / 1e6 / seconds, len(pids)))
    print('broken %d, gaps %d in %d breaks, longest wait %.2f s' % (
        total['broken'], total['gaps'], total['breaks'], longest))
    if total['too slow']:
        print('This program was too slow %d times, so the count is not reliable' % total['too slow'])
    sys.exit(not total['packets'] or any(total[k] for k in ('broken', 'gaps', 'too slow')))


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        sys.exit(str(e))
