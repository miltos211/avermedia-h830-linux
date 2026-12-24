# SPDX-License-Identifier: GPL-2.0-or-later
"""Tuning and recording for the tests in this folder."""
import ctypes
import fcntl
import os
import re
import struct
import subprocess
import sys
import threading
import time

# From linux/dvb/frontend.h and linux/videodev2.h
FE_SET_PROPERTY = 0x40006f52 | struct.calcsize('@IP') << 16
FE_READ_STATUS, FE_HAS_LOCK = 0x80046f45, 0x10
DTV_TUNE, DTV_CLEAR, DTV_FREQUENCY, DTV_BANDWIDTH_HZ, DTV_DELIVERY_SYSTEM = 1, 2, 3, 5, 17
SYS_DVBT = 3
VIDIOC_S_FREQUENCY, VIDIOC_G_TUNER = 0x402c5639, 0xc054561d
V4L2_TUNER_RADIO, V4L2_TUNER_SUB_STEREO = 1, 2

RATE = 48000


def tune_tv(fe, mhz, bandwidth=8):
    wanted = [(DTV_CLEAR, 0), (DTV_DELIVERY_SYSTEM, SYS_DVBT), (DTV_FREQUENCY, round(mhz * 1e6)),
              (DTV_BANDWIDTH_HZ, bandwidth * 1000000), (DTV_TUNE, 0)]
    data = b''.join(struct.pack('=I12xI', *w).ljust(76, b'\0') for w in wanted)
    buf = ctypes.create_string_buffer(data, len(data))
    fcntl.ioctl(fe, FE_SET_PROPERTY, struct.pack('@IP', len(wanted), ctypes.addressof(buf)))


def locked(fe, seconds):
    end = time.monotonic() + seconds
    while True:
        if struct.unpack('=I', fcntl.ioctl(fe, FE_READ_STATUS, bytes(4)))[0] & FE_HAS_LOCK:
            return True
        if time.monotonic() > end:
            return False
        time.sleep(.05)


def tune_radio(fd, mhz):
    # in units of 62.5 Hz
    fcntl.ioctl(fd, VIDIOC_S_FREQUENCY,
                struct.pack('=11I', 0, V4L2_TUNER_RADIO, round(mhz * 16000), *[0] * 8))


def says_stereo(fd):
    tuner = bytearray(84)
    fcntl.ioctl(fd, VIDIOC_G_TUNER, tuner)
    return struct.unpack_from('=I', tuner, 52)[0] == V4L2_TUNER_SUB_STEREO


def sound_card():
    for line in open('/proc/asound/cards'):
        if m := re.match(r'\s*(\d+) \[Cx231xxAudio', line):
            return 'hw:' + m[1]
    sys.exit('The sound card of the stick is missing')


def record():
    return subprocess.Popen(['arecord', '-q', '-D', sound_card(), '-f', 'S16_LE', '-c', '2',
                             '-r', str(RATE), '-t', 'raw'], stdout=subprocess.PIPE)


class Recorder:
    """Records all the time, so that changing the station does not restart it."""

    def __init__(self):
        self.process, self.data = record(), bytearray()
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        while data := os.read(self.process.stdout.fileno(), 65536):
            self.data.extend(data)

    def next(self, seconds):
        """The bytes of the next seconds, not what was already waiting."""
        start = len(self.data) // 4 * 4
        end = start + int(seconds * RATE) * 4
        late = time.monotonic() + seconds + 3
        while len(self.data) < end:
            if self.process.poll() is not None or time.monotonic() > late:
                sys.exit('No sound arrives from the stick')
            time.sleep(.05)
        return bytes(self.data[start:end])

    def stop(self):
        self.process.terminate()
        self.process.wait()
