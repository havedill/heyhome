# Enclosure & soak

Do this after display + audio smoke tests ([HARDWARE.md](HARDWARE.md) stages).

## Speaker
- Small sealed or ported box for the 3″ 4 Ω driver.
- Isolate mic pods from the speaker baffle (front mics / rear or side speaker) — that is most of your AEC budget.
- Soft gasket around the barrel jack and HUB75 cable strain relief.

## Matrix
- Optional thin diffuser (PET/acrylic) a few mm in front of the P2.5 panel.
- Keep the SHT31/AHT20 **away from panel heat**, vented; add a calibration offset in software if needed.

## Controls
- One Action button accessible: idle = mute; active = stop.
- No mic kill rocker in v1.

## Soak test
- 24 h powered with Wi-Fi: log free heap / PSRAM hourly on serial.
- Confirm clock, weather poll, news badge, no reboot loop, no flicker with Wi-Fi active.
