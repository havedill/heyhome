# Hey Home — prototype interconnect board

Goal: one small proto / perf board that holds power distribution, the DevKit, amp,
sensor, button, and **connectors** — so the LED panel, mic, and speaker are
cabled, not soldered into a rat’s nest.

Pin numbers match `firmware/hey_home/include/pins.h` (working build). HUB75
G/B are **swapped** in software for this panel’s wire order.

**Your boards**
| Board | Grid | Role |
|-------|------|------|
| Large | **A–R × 1–24** (18×24) | Main carrier |
| Small | **A–J × 1–24** (10×24) | Mic faceplate (INMP441 + JST) |

Hole pitch 0.1". ESP32-S3-DevKitC pin rows are **1.0" apart** → left header on
**col C**, right on **col M** (10 steps).

---

## Large board A–R × 1–24 (carrier)

Orientation: **row 1 = USB end of DevKit** (Type-C hangs off the board slightly).

```
   A  B  C  D  E  F  G  H  I  J  K  L  M  N  O  P  Q  R
1  g  5  ▓                 ▓  5V term / barrel +
2  g  5  ▓  DEVKIT          ▓  speaker +/− screws
3  g  5  ▓  left hdr        ▓  ┌ MAX98357A ┐
4  g  5  ▓  = col C         ▓  │           │
…          ▓  right=col M   ▓  └───────────┘
15 g  5  ▓                 ▓  mic JST-PH 6P ──► small board
16 g  5  ▓                 ▓
17 g  5  ▓                 ▓  SHT31 pads (3V3 GND SDA SCL)
18 g  5  ▓                 ▓
19 g  5  ▓                 ▓  HUB75 Dupont row (or IDC)
20 g  5  ▓                 ▓
21 g  5  ▓                 ▓
22 g  5  ▓                 ▓  button leads (39 / GND)
23 g  5  ─ ─ panel 5V screw terminal ─ ─ ─ ─ ─ ─ ─ ─ ─
24 g  5  ─ ─ panel GND + common GND bus stitch ─ ─ ─ ─
```

| Zone | Holes | What |
|------|-------|------|
| GND rail | **A1–A24** | Bus wire / solder bridges along A; star to jack sleeve |
| 5V rail | **B1–B24** | Bus along B; star to jack center |
| DevKit left | **C1–C22** | Female header |
| DevKit right | **M1–M22** | Female header |
| Under DevKit | D–L, 1–22 | Keep clear (or thin jumpers only) |
| Amp | **N3–R10** | MAX98357A breakout |
| Speaker | **N1–P2** | 2P screw terminal |
| Mic jack | **N14–R16** | JST-PH 6P, facing board edge |
| SHT31 | **N17–R18** | 4 pads or 4P header |
| HUB75 | **N19–R22** | 2×8 Dupont / IDC takeoff |
| Panel power | **C23–F24** | 2P screw → VH4 (thick wire) |
| Button | **P22–R22** | 2P header → enclosure switch |

### DevKit pin → hole (USB at row 1)

Left header **col C** (Espressif J1, top→bottom):

| Hole | Net | Used for |
|------|-----|----------|
| C1, C2 | 3V3 | → mic JST, SHT31 VIN |
| C4 | GPIO4 | HUB75 R1 |
| C5 | GPIO5 | HUB75 physical G1 |
| C6 | GPIO6 | HUB75 physical B1 |
| C7 | GPIO7 | HUB75 R2 |
| C8 | GPIO15 | HUB75 physical G2 |
| C9 | GPIO16 | HUB75 physical B2 |
| C11 | GPIO18 | HUB75 A |
| C12 | GPIO8 | HUB75 B |
| C13 | GPIO3 | HUB75 C |
| C15 | GPIO9 | Mic BCLK |
| C16 | GPIO10 | Mic WS |
| C17 | GPIO11 | Mic SD |
| C19 | GPIO13 | Amp BCLK |
| C20 | GPIO14 | Amp LRC |
| C21 | GPIO21 | Amp DIN |
| C22 | GND | → rail A |

Right header **col M** (Espressif J3, top→bottom):

| Hole | Net | Used for |
|------|-----|----------|
| M1 | 5V | → rail B (and amp Vin) |
| M2 | GND | → rail A |
| M6 | GPIO2 | HUB75 OE |
| M7 | GPIO42 | HUB75 D |
| M8 | GPIO41 | HUB75 CLK |
| M9 | GPIO40 | HUB75 LAT |
| M10 | GPIO39 | Action button |
| M11 | GPIO38 | Amp SD (+ **10k to GND**) |
| M17 | GPIO48 | SHT31 SCL |
| M18 | GPIO47 | SHT31 SDA |

Leave M3/M4 (TX/RX) alone for USB-UART.

### Amp wiring (from nearby holes)

| Amp pad | Jump to |
|---------|---------|
| Vin | B rail (5V) |
| GND | A rail |
| BCLK | C19 |
| LRC | C20 |
| DIN | C21 |
| SD | M11, and **10kΩ M11→A** (GND) |
| GAIN | GND (12 dB) |
| + / − | speaker terminal N1/N2 |

### Mic JST on carrier (N14–R15)

| JST pin | Hole | Jump to |
|---------|------|---------|
| 1 3V3 | N14 | C1 |
| 2 GND | O14 | A |
| 3 BCLK | P14 | C15 |
| 4 WS | Q14 | C16 |
| 5 SD | R14 | C17 |
| 6 L/R | N15 | A (GND) |

---

## Small board A–J × 1–24 (mic faceplate)

Mount this behind the grille / outside the main box. Only the capsule needs
air; the JST faces inward to the carrier pigtail.

```
   A B C D E F G H I J
1  ┌─ INMP441 module ─┐
2  │  VDD GND SCK WS  │
3  │  SD  L/R         │
8  └──────────────────┘
…
20 [ JST-PH 6P ]  ← same pin order as carrier
24
```

| Mic pad | Faceplate hole | JST pin |
|---------|----------------|---------|
| VDD | A2 | 1 |
| GND | B2 | 2 |
| SCK | C2 | 3 |
| WS | D2 | 4 |
| SD | E2 | 5 |
| L/R | F2 | 6 → tie to GND on this board |

Pigtail: 6-conductor, ~10–20 cm, JST male↔female. No other parts on this
board unless you want a tiny foam windscreen mount.

---

## Power (one rail, one ground)

```
Wall 5V ≥4A ──► barrel jack (center +)
                    │
                    ├──── thick AWG18–22 ──── HUB75 VH4  5V + GND
                    ├──── AWG22–24 ────────── MAX98357A Vin + GND
                    └──── AWG24 ───────────── DevKit 5V pin + GND

DevKit 3V3 ──► INMP441 VDD, SHT31 VIN   (never 5V)
```

- USB-C = flash/serial only once the barrel rail is live.
- Star or bus the **GND** so panel return and amp return meet at the jack,
  not through thin signal wires.
- Optional on the 5V rail at the amp: **470–1000 µF** electrolytic + **0.1 µF**
  ceramic across Vin/GND (kills boot thumps).

---

## Mic pigtail (recommended)

Use a **6-pin JST-PH** (or similar latching) on the board. Cable to a small
breakout that holds the INMP441 at the case front/grille.

| Pigtail pin | Wire | Mic module |
|-------------|------|------------|
| 1 | red | VDD → **3V3** |
| 2 | black | GND |
| 3 | yellow | SCK (BCLK) → GPIO **9** |
| 4 | white | WS (LRCL) → GPIO **10** |
| 5 | green | SD (DOUT) → GPIO **11** |
| 6 | blue | L/R → **GND** (left channel; one mic) |

Shield: if using shielded cable, ground the shield at the **board end only**.

Second mic later: same BCLK/WS/SD, second L/R → 3V3; share the pigtail’s
power/clock and add a second SD wire only if you go dual-DOUT (current
firmware is single mic).

---

## Signal map (by connector)

### A — HUB75 ribbon / Dupont → panel INPUT

Wire by the physical pin names on the panel INPUT header. Firmware swaps G and B because this ribbon order is R, B, G. Full sheet: [WIRING.md](WIRING.md).

| Panel INPUT | GPIO |
|-------------|------|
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
| E | not connected (64×32) |
| LAT | 40 |
| OE | 2 |
| CLK | 41 |
| GND | GND, both panel GND pins |

Keep this cable **short** and together as a bundle. Power is **not** in this
header — use VH4.

### B — Amp (on board)

| Amp | Goes to |
|-----|---------|
| Vin | 5V rail |
| GND | GND rail |
| BCLK | GPIO **13** |
| LRC | GPIO **14** |
| DIN | GPIO **21** |
| SD (shutdown) | GPIO **38** + **10 kΩ to GND** (mute at boot) |
| GAIN | GND (12 dB) |
| Speaker +/− | screw terminal, short leads into the box |

### C — Sensor

| SHT31 | Goes to |
|-------|---------|
| VIN | 3V3 |
| GND | GND |
| SDA | GPIO **47** |
| SCL | GPIO **48** |

Mount away from panel heat (side vent or short pigtail to a cool spot).

### D — Action button (enclosure)

| Button | Goes to |
|--------|---------|
| one side | GPIO **39** |
| other | GND |

Firmware uses `INPUT_PULLUP` — no external resistor required.

---

## Parts for the carrier

| Qty | Part | Why |
|-----|------|-----|
| 1 | perfboard or proto PCB ~80×60 mm | carrier |
| 1 | female header pairs for DevKit | removable MCU |
| 1 | 5.5×2.1 barrel jack | power in |
| 2 | screw terminal 2P | 5V/GND out to panel; speaker |
| 1 | JST-PH 6P male | mic pigtail |
| 1 | IDC 16P or Dupont row | HUB75 |
| 1 | MAX98357A breakout | amp |
| 1 | 10 kΩ | AMP_SD pulldown |
| 1 | 470–1000 µF / 10 V + 0.1 µF | amp rail soft |
| — | AWG18 for panel 5V; AWG24–28 for signals | |

---

## Build order

1. Power rails + barrel + meter check (~5 V).
2. DevKit headers + 5V/GND to DevKit.
3. Amp + SD pulldown + speaker terminals; mute test.
4. HUB75 signal bundle; panel power on VH4.
5. Mic JST + pigtail; confirm STT.
6. SHT31; confirm indoor page.
7. Action button; confirm mute/cancel.
8. Stuff into enclosure: mic outside, sensor vented, speaker boxed.
