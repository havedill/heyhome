// Solid fill after FireMatrix pin lessons (G↔B swap).
#include <Arduino.h>
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>

#define PANEL_RES_X 64
#define PANEL_RES_Y 32
#define PANEL_CHAIN 1

// FireMatrix: this panel wire order is R,B,G → swap G/B vs library labels
static HUB75_I2S_CFG::i2s_pins pins = {
    .r1 = 4,
    .g1 = 6,   // phys B1
    .b1 = 5,   // phys G1
    .r2 = 7,
    .g2 = 16,  // phys B2
    .b2 = 15,  // phys G2
    .a = 18,
    .b = 8,
    .c = 3,
    .d = 42,
    .e = -1,
    .lat = 40,
    .oe = 2,
    .clk = 41,
};

MatrixPanel_I2S_DMA *display = nullptr;

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("panel_test: FireMatrix G/B swap + solid");

  HUB75_I2S_CFG cfg(PANEL_RES_X, PANEL_RES_Y, PANEL_CHAIN, pins);
  cfg.clkphase = false;
  // Match FireMatrix: slower edge timing tends to help flaky breadboards
  cfg.i2sspeed = HUB75_I2S_CFG::HZ_8M;

  display = new MatrixPanel_I2S_DMA(cfg);
  if (!display->begin()) {
    Serial.println("begin FAILED");
    return;
  }
  display->setBrightness8(120);
  display->fillScreenRGB888(255, 255, 255);
  Serial.println("solid white — if still striped, check HUB75 A → GPIO 18");
}

void loop() { delay(1000); }
