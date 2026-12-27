// Mic + speaker test. Amp muted via GPIO38 → MAX98357A SD (active low)
// unless actively playing. Send 'p' to earcon + record + playback.
#include <Arduino.h>
#include <math.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "esp_system.h"

static constexpr int MIC_BCLK = 9;
static constexpr int MIC_WS = 10;
static constexpr int MIC_SD = 11;
static constexpr int SPK_BCLK = 13;
static constexpr int SPK_WS = 14;
static constexpr int SPK_DIN = 21;
static constexpr int AMP_SD_PIN = 38; // MAX98357A shutdown: LOW=mute, HIGH=on

static constexpr int SAMPLE_RATE = 16000;
static constexpr int FRAME = 256;
static constexpr int RECORD_SAMPLES = SAMPLE_RATE;

static i2s_chan_handle_t rx = nullptr;
static i2s_chan_handle_t tx = nullptr;
static int16_t record_buf[RECORD_SAMPLES];
static bool i2s_ok = false;

static int16_t s32_to_s16(int32_t s) { return (int16_t)(s >> 14); }

static void amp_mute() { digitalWrite(AMP_SD_PIN, LOW); }
static void amp_unmute() { digitalWrite(AMP_SD_PIN, HIGH); }

static bool i2s_init() {
  i2s_chan_config_t rx_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  i2s_chan_config_t tx_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  if (i2s_new_channel(&rx_cfg, nullptr, &rx) != ESP_OK) return false;
  if (i2s_new_channel(&tx_cfg, &tx, nullptr) != ESP_OK) return false;

  i2s_std_config_t rx_std = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg =
          {
              .mclk = I2S_GPIO_UNUSED,
              .bclk = (gpio_num_t)MIC_BCLK,
              .ws = (gpio_num_t)MIC_WS,
              .dout = I2S_GPIO_UNUSED,
              .din = (gpio_num_t)MIC_SD,
              .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
          },
  };
  rx_std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;

  i2s_std_config_t tx_std = {
      .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
      .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
      .gpio_cfg =
          {
              .mclk = I2S_GPIO_UNUSED,
              .bclk = (gpio_num_t)SPK_BCLK,
              .ws = (gpio_num_t)SPK_WS,
              .dout = (gpio_num_t)SPK_DIN,
              .din = I2S_GPIO_UNUSED,
              .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
          },
  };

  if (i2s_channel_init_std_mode(rx, &rx_std) != ESP_OK) return false;
  if (i2s_channel_init_std_mode(tx, &tx_std) != ESP_OK) return false;
  if (i2s_channel_enable(rx) != ESP_OK) return false;
  return true;
}

static void tx_enable() {
  if (tx) i2s_channel_enable(tx);
}
static void tx_disable() {
  if (tx) i2s_channel_disable(tx);
}

static void play_mono(const int16_t *samples, int n, float gain) {
  amp_unmute();
  delay(5);
  tx_enable();
  static int16_t stereo[FRAME * 2];
  int off = 0;
  while (off < n) {
    int chunk = min(FRAME, n - off);
    for (int i = 0; i < chunk; i++) {
      int32_t v = (int32_t)(samples[off + i] * gain);
      if (v > 32767) v = 32767;
      if (v < -32768) v = -32768;
      stereo[i * 2] = (int16_t)v;
      stereo[i * 2 + 1] = (int16_t)v;
    }
    size_t written = 0;
    i2s_channel_write(tx, stereo, chunk * 2 * sizeof(int16_t), &written, pdMS_TO_TICKS(500));
    off += chunk;
  }
  memset(stereo, 0, sizeof(stereo));
  size_t written = 0;
  i2s_channel_write(tx, stereo, sizeof(stereo), &written, pdMS_TO_TICKS(100));
  tx_disable();
  amp_mute();
}

static void tone_ms(float freq, int ms, float gain) {
  const int n = SAMPLE_RATE * ms / 1000;
  static int16_t buf[8000];
  int use = min(n, (int)(sizeof(buf) / sizeof(buf[0])));
  for (int i = 0; i < use; i++) {
    float t = (float)i / SAMPLE_RATE;
    float env = 1.0f;
    int edge = min(100, use / 4);
    if (i < edge) env = i / (float)edge;
    if (i > use - edge) env = (use - i) / (float)edge;
    buf[i] = (int16_t)(sinf(2.0f * PI * freq * t) * 28000.0f * gain * env);
  }
  play_mono(buf, use, 1.0f);
}

static void mic_read_into(int16_t *dst, int cap, int *out_n) {
  int32_t raw[FRAME * 2];
  size_t bytes = 0;
  *out_n = 0;
  if (!rx) return;
  if (i2s_channel_read(rx, raw, sizeof(raw), &bytes, pdMS_TO_TICKS(200)) != ESP_OK || bytes == 0) return;
  int frames = (int)(bytes / sizeof(int32_t) / 2);
  int n = 0;
  for (int i = 0; i < frames && n < cap; i++) dst[n++] = s32_to_s16(raw[i * 2]);
  *out_n = n;
}

static void do_capture_playback() {
  Serial.println("audio_test: earcon");
  tone_ms(880.0f, 50, 0.015f);
  delay(30);
  tone_ms(1175.0f, 60, 0.015f);
  delay(150);

  Serial.println("audio_test: record 1s — speak");
  int filled = 0;
  while (filled < RECORD_SAMPLES) {
    int n = 0;
    mic_read_into(record_buf + filled, RECORD_SAMPLES - filled, &n);
    filled += n;
  }
  Serial.println("audio_test: playback");
  play_mono(record_buf, RECORD_SAMPLES, 0.06f);
  Serial.println("audio_test: muted again");
}

void setup() {
  pinMode(AMP_SD_PIN, OUTPUT);
  amp_mute(); // quiet before anything else

  Serial.begin(115200);
  delay(400);
  Serial.println("audio_test: boot (amp muted on GPIO38)");
  Serial.println("audio_test: wire MAX98357A SD → GPIO38");

  i2s_ok = i2s_init();
  Serial.printf("audio_test: i2s=%s\n", i2s_ok ? "ok" : "FAIL");
  Serial.println("audio_test: send p for one quiet capture/playback");
}

void loop() {
  static uint32_t last = 0;
  if (millis() - last > 3000) {
    last = millis();
    Serial.println("audio_test: idle (silent)");
  }

  if (i2s_ok) {
    int n = 0;
    static int16_t discard[FRAME];
    mic_read_into(discard, FRAME, &n);
  }

  while (Serial.available()) {
    char c = (char)Serial.read();
    if ((c == 'p' || c == 'P') && i2s_ok) {
      do_capture_playback();
      while (Serial.available()) Serial.read();
    }
  }
}
