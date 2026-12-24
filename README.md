# AVerMedia H830 on Linux

![Linux](https://img.shields.io/badge/Linux_6.12-FCC624?style=for-the-badge&logo=linux&logoColor=black)
![C](https://img.shields.io/badge/C-00599C?style=for-the-badge&logo=c&logoColor=white)
![Debian](https://img.shields.io/badge/Debian_13-A81D33?style=for-the-badge&logo=debian&logoColor=white)
![DVB-T](https://img.shields.io/badge/TV-DVB--T-2E7D32?style=for-the-badge)
![FM radio](https://img.shields.io/badge/Radio-FM_stereo-F28834?style=for-the-badge)
[![License](https://img.shields.io/badge/License-GPL--2.0-242424?style=for-the-badge&logo=gnu&logoColor=white)](LICENSE)

A Linux driver for the AVerMedia AVerTV Hybrid Volar HD (H830), a USB stick for
TV (DVB-T, not DVB-T2) and FM radio. Its USB ID is `07ca:0830`. The normal kernel doesn't
support it.

| | |
|---|---|
| TV (DVB-T) | works |
| FM radio, mono and stereo | works |
| Station names (RDS) | no |
| Infrared remote | no |
| Analog TV, video input | not tested |

I tested it with one stick, in a virtual machine with Debian 13 and kernel 6.12.
If you have an H830, please tell me how it goes on a real computer.

I'd like to get this into the normal kernel one day.

## Before you install

- **Check what TV your country has.** The stick can't receive DVB-T2, and many
  countries have switched to it.
- **You need a 6.12 kernel**, like the one in Debian 13. To check, run `uname -r`.
  It has to start with `6.12.` and end with `amd64`, because I only tested it on
  a normal 64-bit PC.
- **Other TV sticks can be affected.** The driver replaces the kernel's `cx231xx`
  and `af9033` modules, and some other sticks use them too. To check, plug in your
  other TV sticks, but not the H830, and run:

  ```
  lsmod | grep -E '^(cx231xx|af9033) '
  ```

  If it prints nothing, they don't use them. If it prints something, they would
  get my version, which I never tested with them. For example, TV can then say
  "busy" while another part of the stick is in use. `install.sh` also looks for
  such sticks and asks first, and `uninstall.sh` brings the old modules back.
- **Secure Boot:** `mokutil --sb-state` tells you if it's on. If it is, the driver
  won't load until you add its key: `install.sh` prints the command, it asks you
  for a new password, and at the next start a blue screen asks for it again. I
  never tried this.
- **The TV firmware is not in this repository**, because it belongs to AVerMedia.
  `install.sh` offers to download their Windows driver from Microsoft and takes
  the firmware out of it.

## Install

Update first, and reboot. Otherwise you can get headers for a newer kernel than
the one that's running:

```
sudo apt update
sudo apt full-upgrade
```

If `apt` can't find `firmware-misc-nonfree` in the next step, add
`non-free-firmware` to your Debian sources. The radio needs it.

```
sudo apt install git dkms linux-headers-amd64 firmware-misc-nonfree curl python3 cabextract
git clone https://github.com/miltos211/avermedia-h830-linux.git
cd avermedia-h830-linux
./install.sh
```

Then do what it says at the end: plug the stick in again, or reboot.

### Check that it works

Wait about 12 seconds after plugging it in, then run:

```
sudo dmesg | grep cx231xx
```

Among other lines you should see these two:

```
Identified as AVerMedia AVerTV Hybrid Volar HD (H830) (card=28)
Successfully loaded cx231xx-dvb
```

You should also have `/dev/dvb/adapter0` for TV and `/dev/radio0` for radio. If
you have another TV device, the numbers can be different.

### Update

```
cd avermedia-h830-linux
git pull
./install.sh
```

### Remove

```
./uninstall.sh
```

## Watch TV

Programs that can use a DVB-T stick should find it by themselves. Or in the
terminal:

```
sudo apt install dvb-tools ffmpeg
```

Make a file `start.conf` with one TV frequency from your area, in Hz. 506000000 is
only an example. Look for a list of TV transmitters in your country, or try the
ones in Debian's `dtv-scan-tables` package:

```
[CHANNEL]
	DELIVERY_SYSTEM = DVBT
	FREQUENCY = 506000000
	BANDWIDTH_HZ = 8000000
```

Look for channels, then pick one from `channels.conf`:

```
dvbv5-scan start.conf -o channels.conf
dvbv5-zap -c channels.conf -p -r -o - "CHANNEL NAME" | ffplay -
```

## Listen to the radio

```
sudo apt install v4l-utils alsa-utils
```

Start the sound first. It will be hiss or silence:

```
arecord -D plughw:CARD=Cx231xxAudio -f dat | aplay
```

Then tune, in a second terminal:

```
v4l2-ctl -d /dev/radio0 --set-freq 96.1
```

The other way round you only get hiss, because the stick forgets the station when
nothing uses it. Ctrl+C in the first terminal stops the radio.

TV and radio share one tuner, so only one of them works at a time.

## If it doesn't work

- `sudo dmesg | grep -iE 'h830|cx231xx|af9033'` shows what the driver says.
- "Device or resource busy": the other half of the stick is in use.
- No TV device: the firmware is probably missing. Run `firmware/get-firmware.sh`
  and plug the stick in again.
- No channels found: check the frequency, the antenna, and that your country still
  uses DVB-T.
- In a virtual machine, a short break in the picture every minute or two is
  [expected](docs/tested.md#the-short-breaks).

If that doesn't help, open an issue with the output of `dmesg` and `uname -r`.

## More

- [What I tested](docs/tested.md)
- [What I don't know](docs/unknowns.md)
- [How it works](docs/how-it-works.md)
- [The hardware](docs/hardware.md)
- [`tests/`](tests) has scripts to check your stick (`radio.py` needs
  `python3-numpy`), and tests for bugs I found in the kernel. Some of those crash the kernel on purpose, and say so first.

## License

GPL-2.0, see [LICENSE](LICENSE). Most of the code comes from the Linux kernel. The
files I changed say so at the top. This project has nothing to do with AVerMedia.
