# What I tested

All of this is one H830 in one virtual machine with Debian 13. Most of it ran on
kernel 6.12.116, and a short check of TV and radio on 6.12.122. If there is a
script, you can check it yourself with TV and radio frequencies that work where
you live. I ran the scripts with driver 0.4, and the long TV runs with 0.3. "By
hand" means there is no script for it here, and some of that was with a slightly
older version. What I never tested is in [unknowns.md](unknowns.md).

## TV

| What | Result | Check it |
|---|---|---|
| Watching for a minute | Usually no errors | `tests/with-stick/tv-errors.py` |
| Watching for 84 minutes | 38 short breaks, see below | the same with `--minutes 84` |
| Scanning 28 channels | The TV decoder survives it | `tests/with-stick/tv-chip.py` |
| TV decoder stops answering | Restarted by itself, signal back after 7 s | `tv-chip.py` as root |
| Signal strength and C/N | About -25 dBm and 33 dB. I can't check if the strength is right | by hand |
| 100 times unload and load | Worked every time | by hand |

### The short breaks

The bridge can only hold about 1.5 ms of TV. If nobody reads for longer, it stops,
and the driver has to restart it. In the 84 minutes the longest wait for data was
half a second.

My virtual machine passes the read requests to the stick one at a time, so there
is always a pause between two of them. For 10 minutes I recorded the USB traffic
(`usbmon`) in the virtual machine and on the computer it runs on:

| Pause | |
|---|---|
| before 11,381 good transfers | 99.9 % were shorter than 1.03 ms, the longest was 1.68 ms |
| before the 12 stops | 1.22 to 3.21 ms |

So a pause of 1.2 ms can already be too long, but often it isn't.

In those 10 minutes there were 11 breaks, more often than in the long run. I don't
know why. On both sides and in what a TV program got, I counted the same 163 gaps,
so I found no extra loss in the driver.

### A busy computer

With 16 programs keeping all 4 processors busy, I counted 8 to 14 gaps a second.
One break makes gaps in several streams, so there are fewer breaks than that. With
the smaller USB transfers of the normal kernel driver it was 23 to 32. The stream
always came back, after 0.6 s at most.

## Radio

| What | Result | Check it |
|---|---|---|
| Stereo or mono | Linux says stereo exactly when left and right differ. I didn't check if a mono station should have been stereo | `tests/with-stick/radio.py` |
| Radio right after TV | Works. It used to give only hiss | `radio.py --after-tv` |
| 33 frequencies from a station list | 24 clean, 2 usable, 7 noisy. I didn't check if those 7 are on air | by hand |
| Is it the right station? | Yes for two stations, compared with their web streams | by hand |

## TV and radio together

| What | Result | Check it |
|---|---|---|
| Starting one while the other runs | "Device or resource busy", and TV keeps its signal | `tests/with-stick/sharing.py` |
| Looking at the radio and video devices during TV | TV goes on without errors | by hand |

## Pulling it out

| What | Result | Check it |
|---|---|---|
| Unplugging during TV | The program ends, TV works again after plugging it in | by hand. `tests/kernel-bugs/unplug-while-watching.py` checks only the unplugging, in software |
| Unplugging during radio | The recording ends, radio works again | by hand |
| Unplugging while a video device is open | Nothing left behind | `tests/kernel-bugs/unplug-while-open.sh` |

I also did most of this on a kernel with extra checks for memory and locking
mistakes (KASAN and lockdep). It found one locking mistake. I fixed that, and
after that it found nothing. With 0.4 I ran the TV and radio tests there again,
and the kernel bug tests except `failed-probe.sh`, `long-i2c-read.py` and
`card-option.sh`. It found nothing.

## Bugs in the kernel

I ran the tests with this driver, and with one that still has the bug. For
`failed-probe.sh` that was the kernel's own driver. For the others it was the
kernel's driver with only the H830 added, or mine with that one fix taken out.
`card-option.sh` I only ran with mine.

| Test in `tests/kernel-bugs/` | With the bug | With this driver |
|---|---|---|
| `radio-close.sh` | Crash. udev is faster than the script | OK |
| `unplug-while-open.sh` | Crash | OK |
| `failed-probe.sh` | Warning, once a crash | Can't be tested with an H830, because the driver knows it |
| `long-i2c-read.py` | 5 of 5 long reads wrong | OK |
| `tv-stall.py` | No more TV after the first stall | OK, 12 of 12 came back |
| `unplug-while-watching.py` | Hangs | OK. The bug is in `dvb-core`. This driver avoids it as well as it can, but only a fix there would be complete |
| `card-option.sh` | Option ignored | The same. It comes from the kernel's driver and the H830 doesn't need it, so I left it alone |

## Without a stick

`tests/offline/run.sh` checks the command frames for the TV decoder and the
firmware extraction with made-up data. For the frames that is only the replies.
To see if it notices mistakes, a script (not in this repository) broke the code in
177 ways. The tests missed 2, both harmless.

## Installing

| What | Result |
|---|---|
| `install.sh` on a fresh copy, then a reboot | The new driver loads, TV and radio work |
| Installing twice | Works |
| Kernel update from 6.12.116 to 6.12.122 | DKMS built the driver by itself. After the reboot TV and radio work |
| `uninstall.sh` | The kernel's own four modules are back, byte for byte |
| Wrong kernel, no headers, no DKMS, firmware declined | It says what's wrong |

I ran `uninstall.sh` and the error cases on a throwaway layer over my system, not
on the system itself.
