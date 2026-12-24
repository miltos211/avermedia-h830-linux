# The hardware

The H830 is a USB stick with three main chips. One tuner feeds two different
decoders: one for TV, one for radio.

```
             antenna socket
                   |
                   | 1
         +---------v---------+    2: TV, 4 MHz    +-------------------+
         |    TDA18271HDC2   +-------------------->      AF9033       |
         |       tuner       |                    |    TV decoder     |
         +----+---------^----+                    +----+---------^----+
              |         |                              |         |
     3: radio |         | 4: I2C             5: TV     |         | 6: I2C
      6.6 MHz |         |                    stream    |         |
         +----v---------+------------------------------v---------+----+
         |                         CX23102                            |
         |          radio and sound decoder, USB bridge               |
         +----^-------------------------+------------------------^----+
              |                         |                        |
              | 7: I2C                  | 8                      | 9
           EEPROM                      USB                 IR receiver
```

## The chips

| Chip | What it does | Linux driver | How I know |
|---|---|---|---|
| NXP TDA18271HDC2 | Picks one frequency from the antenna and moves it down to a low one the decoders can handle | `tda18271` | measured: chip ID `0x84` |
| ITE AF9033 | Turns the TV signal into a DVB-T stream. Needs firmware, which gets loaded every time the stick is plugged in | `af9033` + `h830-ite` | measured: it runs AF9033 firmware and gives a stream |
| Conexant CX23102 | Decodes radio, handles sound, and connects everything to USB. The sound part needs firmware too | `cx231xx`, `cx25840` | measured: it reports its own name |

I never opened the stick. All of this was found over USB.

## The connections

I measured all of these, except two. Number 5 is how the driver sets it up, and it
works. Number 9 is a guess, because the Windows driver has a receiver there.

| # | What |
|---|---|
| 1 | One antenna socket, on the tuner's TV input. The tuner has a separate FM input, but on that one only strong stations leak through |
| 2 | Tuner to TV decoder, at 4 MHz. The Windows driver uses the same value |
| 3 | Tuner to radio decoder, at 6.6 MHz. With Linux's default of 1.25 MHz every station was 5.35 MHz off |
| 4 | Tuner control, I2C bus 2, address `0x60` |
| 5 | TV stream into the bridge, over one serial line |
| 6 | TV decoder control, I2C bus 1, address `0x1c` |
| 7 | EEPROM, 256 bytes, also on I2C bus 1, address `0x50` |
| 8 | USB 2.0, high speed |
| 9 | Infrared receiver for a remote control, USB interface 0 |

The TV decoder and the EEPROM share I2C bus 1. A switch in the bridge picks
which one is connected.

2 and 3 may be the same wire on the board. I can't tell from the outside.

## One tuner

There is only one tuner, so TV and radio can't run at the same time.

It is not an SDR either. The raw signal never reaches USB, only what the two
decoders make of it.

## Talking to the TV decoder

This is the odd part of the stick. The AF9033 usually sits behind an AF9035 USB
chip from the same maker. Here it hangs directly on the I2C bus of another
company's chip, but still wants the AF9035's command frames.

Two things hide it from a normal I2C scan:

- Its address is often given as `0x38`. That is the 8-bit form, Linux needs
  `0x1c`.
- It doesn't answer a plain read, only a read after a command. `i2cdetect` with
  reads never finds it.

## Pins

The names come from AVerMedia's Windows driver, `AVerPola_H830.inf`. `N_` means
active low.

| GPIO | Name |
|---|---|
| 20 | `N_Enable_Analog_AGC` |
| 28 | `N_Enable_Digital_AGC` |
| 29 | `N_Enable_Demod_3_3` |
| 30 | `Enable_Demod_1_2` |
| 31 | `Enable_Tuner` |

The driver switches 20 on for radio and 28 for TV, and always sets 31. I didn't
measure what they do. The TV decoder answers without 29 and 30.

What the TV decoder does need is two bits in the bridge's `PWR_CTL_EN` register:
`I2C_DEMOD_EN` (the switch on bus 1) and `PWR_RESETOUT_EN` (its reset). With only
one of them it stays silent.

## USB

| Interface | Endpoint | What |
|---|---|---|
| 0 | `0x8e`, `0x0e` | infrared receiver |
| 1 | `0x8f` | control, the one the driver binds to |
| 2 | `0x81` | TV stream |
| 3 | `0x83` | sound |
| 4 | `0x84` | analog video |
| 5 | `0x85`, `0x05` | VBI |
| 6 | `0x86` | closed captions |

Interfaces 4 to 6 belong to analog TV. The driver creates the devices, but I
have no analog signal to test them with.
