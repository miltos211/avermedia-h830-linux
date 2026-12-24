# How it works

What the driver does, in the order you would notice it. For the chips and how
they are connected, see [hardware.md](hardware.md).

## Plugging it in

It takes about 12 seconds until TV works. Most of that is loading firmware.

1. The bridge gets set up, and its sound part gets its firmware
   (`v4l-cx231xx-avcore-01.fw`).
2. The tuner is found and calibrates itself.
3. The radio, video and sound devices appear. The video one is there for analog
   TV, which I can't test.
4. The TV decoder is switched on, taken out of reset and asked for its clock
   setting. If that is not the 20.48 MHz of my stick, the TV part stops here.
5. It gets its own firmware (`dvb-demod-af9033-h830.fw`). This is the slowest
   step.
6. The TV device appears.

If the TV firmware is missing, it stops at step 5 and the kernel log says that
loading `dvb-demod-af9033-h830.fw` failed. Radio suffers too, although it never
uses that chip: the tuner settings for radio come with the TV part of the driver.

The TV decoder forgets its firmware when it loses power, so this happens on every
plug-in.

## Watching TV

```
antenna -> tuner -> TV decoder -> bridge -> USB -> /dev/dvb/adapter0
```

A program picks a frequency. The driver tunes, and the TV decoder locks onto the
signal and sends out the whole stream of that frequency, usually several channels
at once. The bridge passes it on over USB, and Linux hands the program the
channel it asked for.

The kernel's `af9033` driver runs the TV decoder, with small changes. It expects
a chip with normal registers, but this one wants ITE command frames. So
`h830-ite.c` sits in between and looks like an I2C bus: `af9033` reads and writes
registers, and `h830-ite.c` turns each of those into a command.

## Playing radio

```
antenna -> tuner -> radio decoder in the bridge -> USB -> ALSA sound card
```

Two devices work together: you tune on `/dev/radio0`, and the sound comes out of
the stick's own sound card. The station stays tuned as long as one of the two is
open.

### Mono or stereo

The firmware in the bridge should decide this, but it refuses some perfectly clean
stations. It then leaves stereo as it was for the previous station.

So after each tune the driver checks for itself:

- If the firmware accepts the station, the driver believes it.
- If not, the driver looks for the 19 kHz pilot tone that every stereo station
  sends, and compares it with the noise right next to it.
- Two looks in a row have to agree. Then stereo stays on until you tune again, so
  it doesn't flip back and forth.

It looks five times in the first second, then once a second until it finds stereo.

## Sharing the tuner

There is one tuner, so whoever starts first keeps it:

| Running | What you can't do | What you get |
|---|---|---|
| TV | tune the radio, or open the stick's sound card | "Device or resource busy" |
| Radio, or an open sound card | open the TV device | "Device or resource busy" |

Just opening `/dev/radio0` or `/dev/video0` changes nothing. In the normal kernel
driver it does, and then any program that looks at your devices could break a TV
recording.

## When something goes wrong

| What happens | What the driver does |
|---|---|
| The TV stream stops because the computer was too slow to fetch it | Restarts it. You lose a few packets, not the recording |
| The TV stream goes quiet without any error | Checks about three times a second and restarts it. After a few quick tries it slows down, because there may just be no signal |
| The TV decoder stops answering | Resets it and loads its firmware again, the next time a program opens the TV device or tunes |
| Sound stops arriving for 2 seconds | Tells the program, instead of letting it wait forever. After three times in a row it ends the recording |
| The stick stops the sound stream | Ends the recording, and you have to start it again |
| You pull the stick out | Programs get an error and the driver cleans up |

## The files

| File | What's in it |
|---|---|
| `h830-ite.c`, `h830-protocol.h` | command frames for the TV decoder, and its firmware download |
| `af9033.c` | TV decoder: tuning, signal strength, error counters |
| `cx231xx-dvb.c` | TV: starting the decoder, the stream, reviving it, debug files |
| `cx231xx-video.c` | radio and analog video: tuning, stereo |
| `cx231xx-audio.c` | the sound card |
| `cx231xx-avcore.c` | the bridge's radio and sound decoder |
| `cx231xx-core.c` | USB transfers, stream restart, sharing the tuner |
| `cx231xx-cards.c` | the list of supported sticks, plugging in and out |

`h830-ite.c`, `h830-ite.h`, `h830-protocol.h` and `cx231xx-dvb.h` are new files,
partly based on kernel code. The rest is from Linux, with my changes. `git log -p`
shows exactly which.
