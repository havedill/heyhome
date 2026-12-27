// Dual INMP441 on one I2S bus: BCLK=9 WS=10 SD=11
// Mic A L/R=GND (left), Mic B L/R=3V3 (right)
#include <Arduino.h>
#include "driver/i2s_std.h"

static constexpr int PIN_BCLK = 9;
static constexpr int PIN_WS = 10;
static constexpr int PIN_SD = 11;
static constexpr int SAMPLE_RATE = 16000;
static constexpr int SAMPLES = 256;

static i2s_chan_handle_t rx_handle = nullptr;

static bool i2s_init() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  if (i2s_new_channel(&chan_cfg, nullptr, &rx_handle) != ESP_OK) {
    return false;
  }

  i2s_std_config_t std_cfg = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg =
          {
              .mclk = I2S_GPIO_UNUSED,
              .bclk = (gpio_num_t)PIN_BCLK,
              .ws = (gpio_num_t)PIN_WS,
              .dout = I2S_GPIO_UNUSED,
              .din = (gpio_num_t)PIN_SD,
              .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
          },
  };
  // INMP441 is 24-bit left-justified in 32-bit slots
  std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;

  if (i2s_channel_init_std_mode(rx_handle, &std_cfg) != ESP_OK) {
    return false;
  }
  return i2s_channel_enable(rx_handle) == ESP_OK;
}

static int16_t sample32_to_16(int32_t s) {
  return (int16_t)(s >> 14); // drop unused LSBs; tune if levels look tiny/huge
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("mic_test: boot");
  if (!i2s_init()) {
    Serial.println("mic_test: I2S init FAILED");
    return;
  }
  Serial.println("mic_test: talk at each mic — L and R bars should move");
}

void loop() {
  if (!rx_handle) {
    delay(1000);
    return;
  }

  int32_t raw[SAMPLES * 2];
  size_t bytes_read = 0;
  esp_err_t err = i2s_channel_read(rx_handle, raw, sizeof(raw), &bytes_read, pdMS_TO_TICKS(500));
  if (err != ESP_OK || bytes_read == 0) {
    Serial.println("mic_test: read fail");
    delay(200);
    return;
  }

  const int frames = (int)(bytes_read / sizeof(int32_t) / 2);
  int64_t sumL = 0, sumR = 0;
  int32_t peakL = 0, peakR = 0;
  for (int i = 0; i < frames; i++) {
    int16_t l = sample32_to_16(raw[i * 2]);
    int16_t r = sample32_to_16(raw[i * 2 + 1]);
    int32_t al = abs(l);
    int32_t ar = abs(r);
    sumL += al;
    sumR += ar;
    if (al > peakL) peakL = al;
    if (ar > peakR) peakR = ar;
  }

  int avgL = (int)(sumL / max(frames, 1));
  int avgR = (int)(sumR / max(frames, 1));

  auto bar = [](int v) {
    int n = v / 200;
    if (n > 40) n = 40;
    for (int i = 0; i < n; i++) Serial.print('#');
    for (int i = n; i < 40; i++) Serial.print('.');
  };

  Serial.printf("L %5d ", avgL);
  bar(avgL);
  Serial.printf("  R %5d ", avgR);
  bar(avgR);
  Serial.printf("  pL=%d pR=%d\n", peakL, peakR);
  delay(80);
}
