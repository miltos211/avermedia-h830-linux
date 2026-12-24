#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Is there a station, or only hiss? And is stereo right?

Give it the frequencies of stations you know, and one that is empty. For each
one it checks that Linux says stereo exactly when left and right differ.
Station or hiss is only a guess, and does not count as right or wrong.

With --after-tv it opens and closes the TV device before each station. The rest
of TV must not take the tuner away from the radio.
"""
import argparse
import os
import sys
import time

import numpy as np

import stick


def spectrum(x, n=4096):
    x = x - x.mean()
    power = sum(abs(np.fft.rfft(x[i:i + n] * np.hanning(n))) ** 2 for i in range(0, len(x) - n + 1, n))
    return np.fft.rfftfreq(n, 1 / stick.RATE), power + 1e-9


def kind(x):
    """Loudness does not help, hiss is loud too. But hiss is the same at every frequency."""
    if x.std() < 5:
        return 'silence'
    f, power = spectrum(x)
    middle = power[(f > 100) & (f < 14000)]
    flat = np.exp(np.log(middle).mean()) / middle.mean()
    high = power[f > 8000].sum() / power.sum()
    return 'station' if flat < .3 and high < .04 else 'probably hiss'


def listen(recorder):
    return np.frombuffer(recorder.next(1), '<i2').reshape(-1, 2).astype(float)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('mhz', type=float, nargs='+', help='like 96.1')
    p.add_argument('--after-tv', action='store_true', help='open and close TV before each station')
    args = p.parse_args()

    radio, recorder, wrong = None, None, 0
    for mhz in args.mhz:
        if args.after_tv and radio is not None:
            recorder.stop()
            os.close(radio)
            radio = recorder = None
        if args.after_tv:
            os.close(os.open('/dev/dvb/adapter0/frontend0', os.O_RDWR))
        if radio is None:
            radio = os.open('/dev/radio0', os.O_RDWR)
        stick.tune_radio(radio, mhz)
        recorder = recorder or stick.Recorder()
        # The driver needs up to a second to decide.
        time.sleep(1.5)
        data = listen(recorder)
        left, right = data[:, 0], data[:, 1]
        sound, linux = bool((left != right).any()), stick.says_stereo(radio)
        what = kind(left)
        # One sharp second of music or speech can look like hiss. Real hiss stays.
        for _ in range(3):
            if what != 'probably hiss':
                break
            what = kind(listen(recorder)[:, 0])
        ok = sound == linux
        wrong += not ok
        print('%6.1f MHz  %-13s sound %-6s  Linux says %-6s  %s' % (
            mhz, what, 'stereo' if sound else 'mono', 'stereo' if linux else 'mono',
            'OK' if ok else 'WRONG'), flush=True)
    recorder.stop()
    os.close(radio)
    sys.exit(wrong > 0)


if __name__ == '__main__':
    try:
        main()
    except OSError as e:
        sys.exit(str(e))
