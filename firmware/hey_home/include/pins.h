#pragma once
// ESP32-S3 N16R8 pin map — see docs/HARDWARE.md
// Avoid GPIO 35–37 (octal PSRAM), 19/20 (USB).

namespace pins {

// HUB75 (64x32 → E unused)
// FireMatrix (Pi rgbmatrix) needed G↔B swap for this panel's wire order R,B,G
constexpr int HUB_R1 = 4;
constexpr int HUB_G1 = 6;  // phys B1 → lib G (swap)
constexpr int HUB_B1 = 5;  // phys G1 → lib B (swap)
constexpr int HUB_R2 = 7;
constexpr int HUB_G2 = 16; // phys B2 → lib G
constexpr int HUB_B2 = 15; // phys G2 → lib B
constexpr int HUB_A = 18;
constexpr int HUB_B = 8;
constexpr int HUB_C = 3;
constexpr int HUB_D = 42;
constexpr int HUB_E = -1;
constexpr int HUB_LAT = 40;
constexpr int HUB_OE = 2;
constexpr int HUB_CLK = 41;

// I2S mics (INMP441 dual)
constexpr int MIC_BCLK = 9;
constexpr int MIC_WS = 10;
constexpr int MIC_SD = 11;

// I2S amp (MAX98357A)
constexpr int AMP_BCLK = 13;
constexpr int AMP_LRC = 14;
constexpr int AMP_DIN = 21;
constexpr int AMP_SD = 38; // shutdown: LOW=mute, HIGH=on (do not tie to 3V3 idle)

// I2C sensor
constexpr int I2C_SDA = 47;
constexpr int I2C_SCL = 48;

// Bench DHT (optional)
constexpr int DHT_DATA = 17;

// Action button → GND, INPUT_PULLUP
constexpr int ACTION_BTN = 39;

}  // namespace pins
