# Hey Home — wiring

This is the working pin map in [`firmware/hey_home/include/pins.h`](../firmware/hey_home/include/pins.h).
Wire the panel by the **physical HUB75 pin names**, not by Waveshare’s ESP32 demo GPIOs. Those demo pins collide with octal PSRAM on an N16R8.

Panel pinout: [img/waveshare-hub75-pinout.jpg](img/waveshare-hub75-pinout.jpg)  
Ribbon colors: [img/16pin-cable-definition.jpg](img/16pin-cable-definition.jpg)  
Perfboard layout: [PROTOTYPE_BOARD.md](PROTOTYPE_BOARD.md)

[img/waveshare-esp32-wiring.jpg](img/waveshare-esp32-wiring.jpg) is Waveshare’s demo pinout for a different ESP32. Do not copy those GPIO numbers. Use the table below.

Use the panel header marked **INPUT**. Leave **OUTPUT** unconnected. Leave **E** unconnected on a 64×32 panel.

This panel’s ribbon order is R, B, G. Firmware swaps G and B, so the GPIO numbers below are the ones to solder.

## Power

```
5 V / ≥4 A supply, 5.5×2.1 mm, center +
        │
   barrel jack
        │
        ├─ thick wire ─► panel VH4  5V and GND   (panel can pull ~2.5 A)
        ├──────────────► MAX98357A Vin and GND
        └──────────────► ESP32-S3 5V pin and GND
```

- One common GND for panel, ESP32, amp, mic, sensor, and button.
- Do **not** power the matrix from USB. USB is for flashing and serial only.
- INMP441 and SHT31 run from ESP32 **3V3**, never 5 V.
- Avoid GPIO **35–37** (PSRAM) and **19/20** (USB). GPIO **0** is Boot.

## HUB75 → ESP32-S3

| Panel INPUT | ESP32 GPIO |
|-------------|------------|
| R1 | 4 |
| G1 | 5 |
| B1 | 6 |
| R2 | 7 |
| G2 | 15 |
| B2 | 16 |
| A | 18 |
| B | 8 |
| C | 3 |
| D | 42 |
| E | not connected |
| CLK | 41 |
| LAT / STB | 40 |
| OE | 2 |
| GND | GND (both header GND pins) |

Panel power is the separate VH4 block: two 5 V pins and two GND pins. It is not on the 16-pin data header.

## INMP441 microphone

Current firmware uses one mic, left channel.

| Mic | ESP32 |
|-----|-------|
| VDD | 3V3 |
| GND | GND |
| SCK / BCLK | GPIO 9 |
| WS / LRCL | GPIO 10 |
| SD / DOUT | GPIO 11 |
| L/R | GND |

## MAX98357A amplifier

| Amp | Connection |
|-----|------------|
| Vin | 5 V rail |
| GND | GND rail |
| BCLK | GPIO 13 |
| LRC | GPIO 14 |
| DIN | GPIO 21 |
| SD | GPIO 38, with **10 kΩ from SD to GND** |
| GAIN | GND (12 dB). Leave floating for 9 dB. Software volume does the fine control. |
| Speaker + / − | 4 Ω speaker |

SD is active-low shutdown: firmware drives it LOW to mute and HIGH to play. Do not tie SD to 3V3. The 10 kΩ pulldown keeps the amp muted during boot, before GPIO 38 is driven.

Mic I2S and amp I2S are separate buses.

## SHT31

| SHT31 | ESP32 |
|-------|-------|
| VIN | 3V3 |
| GND | GND |
| SDA | GPIO 47 |
| SCL | GPIO 48 |

Mount the sensor away from panel heat, with a vent.

## Action button

| Button | ESP32 |
|--------|-------|
| one side | GPIO 39 |
| other side | GND |

Firmware uses the internal pull-up. Idle press mutes or unmutes. Press while listening, thinking, or speaking stops the session.

## Bring-up order

1. Power rail only. Meter about 5.0 V. Unplug.
2. Panel VH4 power. Brief power-on, then unplug.
3. HUB75 signals, ESP32 5 V and GND on the same rail.
4. Mic, amp, speaker.
5. SHT31 and button.
