# What I don't know

If you can answer any of this, please open an issue.

## Never tested

- **A second H830.** Everything here comes from one stick.
- **A normal computer.** The stick was always passed through to a virtual
  machine, where TV has [short breaks](tested.md#the-short-breaks). I don't
  expect them on a real computer. `tests/with-stick/tv-errors.py` counts them.
- **Suspend and resume.** The driver does nothing for it. Expect to replug the
  stick after waking the computer up.
- **TV channels of 6 or 7 MHz.** The values are in the driver, but all channels
  here are 8 MHz.
- **A weak TV signal.** Mine is strong, so the error counters have hardly had
  anything to count.
- **Other sticks.** Ones that use `cx231xx` or `af9033` get my changes too.
- **Other kernels.** Only 6.12.
- **Secure Boot.** `install.sh` tells you what to do, but I never tried it.
- **Analog TV and the video input.** The devices are there, but there is no analog
  TV here any more, and I have no cable for the input.

## Seen, but not explained

- **Radio was once just hiss, right after TV.** I later fixed a bug that does
  this, but I can't tell if it was the same one. With the fix, `radio.py` once
  called a station "probably hiss". It didn't happen again in 37 tries, so it may
  have been a wrong guess. The script now listens longer before it says that.
- **C/N once showed 66.7 dB** right after a channel lock. About 33 dB is normal
  here.
- **The TV decoder once stopped answering** during a channel scan. I fixed what
  most likely caused it, and the driver can now restart the chip, but I never got
  it to happen again by itself.
- **Registers I copied from the Windows driver.** For some I know that TV or
  radio doesn't work without them, but not what they do. For others I don't even
  know that. The comments in the code say so where it matters.

## Known gaps

- **No remote control.** The driver doesn't support the infrared receiver. I have no
  remote, and don't know if the stick came with one.
- **Fixes in newer kernels don't arrive by themselves.** The driver is based on
  Linux 6.12.116. I compared it with 6.12.122, and nothing is missing. After that I
  have to add them by hand.
- **No station names (RDS).** I found nothing in the radio firmware from Linux that
  decodes them.
- **Radio sounds a bit too bright.** FM stations boost the high tones, and the
  receiver has to turn them back down (de-emphasis, 50 µs in Europe). The driver
  doesn't. The chip has registers for it (`DEEMPH_*` in `cx231xx-reg.h`), but I
  haven't tried them for radio.
- **Radio needs the TV firmware.** Its tuner settings come with the TV part of the
  driver, which gives up without it.
- **A very busy computer still loses TV packets.** The stream comes back by itself,
  but you will see it in the picture.
