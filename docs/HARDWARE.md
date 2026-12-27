# Hey Home — physical build

Bench build first. Enclosure last. Power the panel from the **5 V / 4 A rail**, never from the DevKit USB alone.

## Parts checklist

### Bought (confirm on bench)
- [ ] ESP32-S3-DevKit N16R8 (silkscreen / module: **N16R8**)
- [ ] HUB75 LED matrix (64×32 P2.5, or P2 64×64 if that is what you got)
- [ ] 1× INMP441 mic module (a second is optional)
- [ ] 1× MAX98357A amp
- [ ] Speaker 4 Ω, ~3–5 W
- [ ] 5 V / ≥4 A wall supply with **5.5×2.1 mm** tip, center positive
- [ ] 5.5×2.1 mm panel barrel jack (female)
- [ ] Indoor temp/humidity: SHT31 or AHT20 (or stock DHT for bench)

### From stock
- [ ] Momentary button ×1: **Action** — Stop while speaking/listening; Mute/unmute while idle
- [ ] Dupont wire / breadboard / screw terminal block
- [ ] SN74AHCT125N — only if HUB75 needs level shift (usually not on a short cable)
- [ ] Skip: WS2812 ring, mic privacy rocker

### Confirmed build
- Panel: **64×32** → 1/16 scan, **`E` unused** (`E = -1`)
- MCU: **N16R8**
- Sensor: **SHT31** (I2C on GPIO 47/48)
- Mics: **1× INMP441** (firmware reads the left channel)
- Supply note: ~5.5 V open-circuit is normal for many “5 V” bricks; re-check under load. Stay ≤5.5 V for the MAX98357A.

---

## Power (do this first)

```
Wall wart 5V/4A
    │
  Barrel jack
    │
    ├─► HUB75 VH4  5V + GND   (thick wire; panel alone can pull ~2.5 A)
    ├─► MAX98357A  Vin + GND
    └─► ESP32-S3   5V  + GND  (pin header — not USB for final power)
```

Rules:
- **One common GND** everywhere (panel, DevKit, amp, mics, sensor, buttons).
- DevKit USB-C is for **flashing/serial only** once the 5 V rail exists. Do not feed the matrix from USB.
- INMP441 and SHT31/AHT20 run from DevKit **3V3**, not 5 V.

Smoke check before any data wires: jack plugged in → meter reads ~5.0 V on the rail → panel power LEDs/idle current OK → then unplug before signal wiring.

---

Full wiring sheet: [WIRING.md](WIRING.md).

## Pin map (ESP32-S3 N16R8)

Avoid **GPIO 35–37** (octal PSRAM), **19/20** (USB), and treat **0** as Boot.

### HUB75 pin positions (Waveshare — nothing silkscreened on some batches)

Official pinout image (save locally): [docs/img/waveshare-hub75-pinout.jpg](img/waveshare-hub75-pinout.jpg)  
Wiki: https://www.waveshare.com/wiki/RGB-Matrix-P2.5-64x32

**Use the header marked INPUT** (arrow into the panel). Leave OUTPUT unconnected.

Looking at the **male INPUT** header on the back of the panel (2×8), pins are:

```
        COL1     COL2
       ------   ------
        R1       G1
        B1       GND
        R2       G2
        B2       E      ← leave E unconnected on 64×32
        A        B
        C        D
        CLK      LAT/STB
        OE       GND
```

Power is **not** from this header — use the separate VH4 `5V`/`GND` block (two 5V pins, two GND).

### HUB75 → ESP32-S3 N16R8

Physical panel pins. This ribbon is R/B/G, and firmware swaps G↔B (`pins.h`).

| HUB75 | GPIO | Notes |
|-------|------|-------|
| R1 | 4 | |
| G1 | 5 | phys G1 → GPIO 5 |
| B1 | 6 | phys B1 → GPIO 6 |
| R2 | 7 | |
| G2 | 15 | |
| B2 | 16 | |
| A | 18 | |
| B | 8 | |
| C | 3 | |
| D | 42 | |
| E | — | **NC** on 64×32 |
| LAT / STB | 40 | |
| OE | 2 | |
| CLK | 41 | |
| GND | GND | Connect **both** HUB75 GND pins to rail GND |

### Audio

**Bring-up: 1× INMP441** (add second mic later for AEC).

| Mic pin | Goes to |
|---------|---------|
| VDD | ESP32 **3V3** (not 5V) |
| GND | ESP32 **GND** |
| SCK (BCLK) | GPIO **9** |
| WS (LRCL) | GPIO **10** |
| SD (DOUT) | GPIO **11** |
| L/R | **GND** (either is fine with one mic) |

**Later: 2× INMP441** — share SCK/WS/SD; Mic A L/R→GND, Mic B L/R→3V3.

| Function | GPIO | Notes |
|----------|------|-------|
| Mic BCLK | 9 | |
| Mic WS (LRCL) | 10 | |
| Mic SD (DOUT) | 11 | |
| Amp BCLK | 13 | Separate I2S bus from mics |
| Amp LRC | 14 | |
| Amp DIN | 21 | |
| Amp GAIN | GND | 12 dB (float = 9 dB, 100 kΩ to GND = 15 dB, VDD = 6 dB); software volume owns fine control |
| Amp SD (shutdown) | **GPIO 38** | Active low: LOW=muted, HIGH=playing. Do **not** tie to 3V3 (causes idle noise/beeps) |
| Speaker | amp + / − | Keep leads short; no shared thin ground with mic return if you can help it |

### Sensors / UI

| Function | GPIO | Notes |
|----------|------|-------|
| I2C SDA | 47 | SHT31 / AHT20 |
| I2C SCL | 48 | |
| DHT data (bench only) | 17 | Single-wire; pull-up usually on module |
| Action button | 39 | To GND, INPUT_PULLUP. Idle → mute/unmute. LISTEN/SPEAK/THINK → stop/cancel |
| GPIO 1 | free | spare |
| GPIO 38 | AMP_SD | not spare — amp shutdown |

Debug UART0 (USB-UART bridge) stays on the DevKit; do not steal TX/RX for peripherals.

**VA state feedback:** listening / thinking / speaking = matrix overlays + short speaker earcons.

If the matrix looks noisy/flickery with direct 3.3 V HUB75 drive, level-shift **CLK** and **LAT** with the AHCT125 (rare on a short cable).

---

## Build stages (physical)

### Stage 0 — inventory
Lay out every part. Confirm DevKit is **N16R8**. Note panel size (64×32 vs 64×64).

### Stage 1 — power rail
1. Mount barrel jack on a terminal block / proto board.
2. Wire jack center → 5 V rail, sleeve → GND.
3. Plug in supply; measure 5 V; unplug.

### Stage 2 — panel power only
1. Connect VH4 5V/GND with decent gauge wire.
2. Power on briefly. Panel may glow faintly or look blank — fine.
3. Power off.

### Stage 3 — HUB75 data + MCU power
1. Wire the 13 (or 14) HUB75 signal pins per table.
2. Tie DevKit **5V** + **GND** to the same rail.
3. Keep USB connected to the **UART** Type-C for serial later.
4. Stop here until a matrix test sketch exists (software phase). Do not leave a random GPIO pattern driving the panel unattended.

### Stage 4 — audio
1. Wire the INMP441 (3V3, GND, BCLK, WS, SD, L/R to GND).
2. Wire MAX98357A to 5 V + I2S pins; connect speaker.
3. Physically separate mics from the speaker (front vs back) as much as the bench allows — this is your AEC budget.

### Stage 5 — sensor + button
1. I2C temp/humidity away from the panel (panel runs hot).
2. One Action button to GND (GPIO 39).

### Stage 6 — enclosure (after software smoke tests)
Speaker box, diffuser, sensor vent, cable strain relief.

---

## Bring-up order (after wiring each stage)

| Step | Expect |
|------|--------|
| Rail at 5.0 V ±0.2 | Meter |
| Panel + MCU powered | DevKit LED on |
| Flash matrix test | Solid color / text, no flicker with Wi-Fi later |
| Mic loopback / serial RMS | Levels move when you talk |
| Amp tone | Clean tone, no USB-bus brownout |
| Sensor read | Plausible temp/humidity |
| Buttons | Serial edge prints |
| VA earcon + matrix overlay | Later, with software |

---

## Quick fault list

| Symptom | Likely cause |
|---------|----------------|
| Panel garbage / flicker | Missing GND to panel; OE/CLK swapped; weak 5 V |
| DevKit browns out | Matrix on USB power — move to barrel rail |
| No PSRAM / boot loop | Board is not N16R8, or wiring on 35–37 |
| Mic silent | L/R both same; SD not common; missing 3V3/GND |
| Amp hiss / nothing | Gain/SD pin; speaker wiring; shared bad ground |
