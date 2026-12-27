#include "audio_path.h"
#include "hh_log.h"
#include "pins.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <driver/i2s.h>
#include <math.h>
#include <string.h>

static uint8_t s_vol = 50;
static bool s_muted = false;
static bool s_playing = false;
static volatile uint8_t s_play_level = 0;
static bool s_mic_on = false;

static constexpr int kRate = 16000;
static constexpr int kMicShift = 13;  // 16 would be unity for a 24-bit mic in 32-bit slots
static constexpr size_t kRefSamples = 4096;
static int16_t s_ref[kRefSamples];
static size_t s_ref_w = 0;

static void apply_gain(int16_t *samples, size_t n) {
  if (s_muted) {
    memset(samples, 0, n * sizeof(int16_t));
    return;
  }
  int g = s_vol;
  for (size_t i = 0; i < n; ++i) {
    int32_t v = ((int32_t)samples[i] * g) / 100;
    if (v > 32767) v = 32767;
    if (v < -32768) v = -32768;
    samples[i] = (int16_t)v;
  }
}

static void push_ref(const int16_t *samples, size_t n) {
  for (size_t i = 0; i < n; ++i) {
    s_ref[s_ref_w % kRefSamples] = samples[i];
    s_ref_w++;
  }
}

static void amp_hw_enable(bool on) {
  static int last = -1;
  digitalWrite(pins::AMP_SD, on ? HIGH : LOW);
  if (last != (int)on) HH_LOG("amp", "SD(GPIO%d)=%s", pins::AMP_SD, on ? "HIGH(on)" : "LOW(mute)");
  last = on;
}

bool audio_init(void) {
  // Mute before any I2S clocks — floating SD + DMA garbage = startup scream
  pinMode(pins::AMP_SD, OUTPUT);
  digitalWrite(pins::AMP_SD, LOW);

  // Mic I2S0 RX
  i2s_config_t mic_cfg = {
      .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
      .sample_rate = kRate,
      .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,
      .channel_format = I2S_CHANNEL_FMT_ONLY_LEFT,
      .communication_format = I2S_COMM_FORMAT_STAND_I2S,
      .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
      .dma_buf_count = 8,
      .dma_buf_len = 512,  // 256 ms of slack so a slow display frame can't drop mic samples
      .use_apll = false,
      .tx_desc_auto_clear = false,
      .fixed_mclk = 0};
  i2s_pin_config_t mic_pins = {
      .bck_io_num = pins::MIC_BCLK,
      .ws_io_num = pins::MIC_WS,
      .data_out_num = I2S_PIN_NO_CHANGE,
      .data_in_num = pins::MIC_SD};
  esp_err_t e = i2s_driver_install(I2S_NUM_0, &mic_cfg, 0, nullptr);
  if (e != ESP_OK) {
    HH_LOG("audio", "mic i2s_driver_install failed: %s", esp_err_to_name(e));
    return false;
  }
  e = i2s_set_pin(I2S_NUM_0, &mic_pins);
  if (e != ESP_OK) {
    HH_LOG("audio", "mic i2s_set_pin failed: %s", esp_err_to_name(e));
    return false;
  }
  HH_LOG("audio", "mic I2S0 ok bclk=%d ws=%d sd=%d rate=%d", pins::MIC_BCLK, pins::MIC_WS,
         pins::MIC_SD, kRate);

  // Amp I2S1 TX — stereo slots (MAX98357A); mute stays LOW until play
  i2s_config_t amp_cfg = {
      .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
      .sample_rate = kRate,
      .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
      .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
      .communication_format = I2S_COMM_FORMAT_STAND_I2S,
      .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
      .dma_buf_count = 8,
      .dma_buf_len = 512,  // ~170 ms @24k: Wi-Fi bursts must not underrun into zeros (= crackle)
      .use_apll = false,
      .tx_desc_auto_clear = true,
      .fixed_mclk = 0};
  i2s_pin_config_t amp_pins = {
      .bck_io_num = pins::AMP_BCLK,
      .ws_io_num = pins::AMP_LRC,
      .data_out_num = pins::AMP_DIN,
      .data_in_num = I2S_PIN_NO_CHANGE};
  e = i2s_driver_install(I2S_NUM_1, &amp_cfg, 0, nullptr);
  if (e != ESP_OK) {
    HH_LOG("audio", "amp i2s_driver_install failed: %s", esp_err_to_name(e));
    return false;
  }
  e = i2s_set_pin(I2S_NUM_1, &amp_pins);
  if (e != ESP_OK) {
    HH_LOG("audio", "amp i2s_set_pin failed: %s", esp_err_to_name(e));
    return false;
  }
  HH_LOG("audio", "amp I2S1 ok bclk=%d lrc=%d din=%d sd=%d (muted)", pins::AMP_BCLK, pins::AMP_LRC,
         pins::AMP_DIN, pins::AMP_SD);

  // Prime TX with silence while muted so first unmute isn't DMA junk
  int16_t z[128] = {0};
  size_t written = 0;
  i2s_write(I2S_NUM_1, z, sizeof(z), &written, 50 / portTICK_PERIOD_MS);
  amp_hw_enable(false);
  return true;
}

void audio_set_volume_pct(uint8_t pct) {
  if (pct > 100) pct = 100;
  if (pct != s_vol) HH_LOG("audio", "volume %u -> %u", s_vol, pct);
  s_vol = pct;
}
void audio_set_muted(bool muted) {
  if (muted != s_muted) HH_LOG("audio", "muted=%d", (int)muted);
  s_muted = muted;
  if (muted) amp_hw_enable(false);
}

bool audio_mic_start(void) {
  s_mic_on = true;
  return true;
}
void audio_mic_stop(void) { s_mic_on = false; }

static void amp_finish_if_due(bool force);

// Half-second serial meter. Exclude the INMP441 DC offset from speech power.
static int64_t s_sum, s_squares;
static unsigned s_samples, s_clipped;

size_t audio_mic_read(int16_t *dst, size_t max_samples) {
  amp_finish_if_due(false);
  if (!s_mic_on || !dst || !max_samples) return 0;
  // INMP441 often framed as 32-bit; take high 16.
  size_t want = max_samples;
  int32_t tmp[256];
  size_t got = 0;
  while (got < want) {
    size_t chunk = want - got;
    if (chunk > 256) chunk = 256;
    size_t bytes = 0;
    if (i2s_read(I2S_NUM_0, tmp, chunk * sizeof(int32_t), &bytes, 20 / portTICK_PERIOD_MS) !=
        ESP_OK)
      break;
    size_t n = bytes / sizeof(int32_t);
    for (size_t i = 0; i < n; ++i) {
      // INMP441 is quiet: +18 dB digital gain (>>13 instead of >>16), saturating.
      int32_t v = tmp[i] >> kMicShift;
      if (v > 32767 || v < -32768) ++s_clipped;
      if (v > 32767) v = 32767;
      if (v < -32768) v = -32768;
      s_sum += v;
      s_squares += v * v;
      dst[got + i] = (int16_t)v;
    }
    s_samples += n;
    if (s_samples >= kRate / 2) {
      double dc = (double)s_sum / s_samples;
      double power = (double)s_squares / s_samples - dc * dc;
      HH_LOG("mic", "rms=%.1f dBFS dc=%.0f clipped=%u/%u",
             10 * log10(fmax(power, 1.0) / (32768.0 * 32768.0)), dc, s_clipped, s_samples);
      s_sum = s_squares = 0;
      s_samples = s_clipped = 0;
    }
    got += n;
    if (n == 0) break;
  }
  return got;
}

// Streaming playback. The amp, I2S rate and silence drain are handled once per
// stream, NOT per chunk: toggling SD / sample rate between 512-sample TTS chunks
// is what produced static and breakup.
static bool s_stream_open = false;
static bool s_stream_unmuted = false;
static int s_stream_rate = kRate;
static uint32_t s_stream_t0 = 0;
static size_t s_stream_samples = 0;
static size_t s_stream_dropped = 0;

// Deferred amp mute + rate restore after a stream (see audio_play_stream_end).
static bool s_amp_off_pending = false;
static uint32_t s_amp_off_at = 0;

static void amp_finish_if_due(bool force) {
  if (!s_amp_off_pending) return;
  if (!force && (int32_t)(millis() - s_amp_off_at) < 0) return;
  while ((int32_t)(millis() - s_amp_off_at) < 0) delay(2);
  if (s_stream_rate != kRate) i2s_set_sample_rates(I2S_NUM_1, kRate);
  amp_hw_enable(false);
  s_amp_off_pending = false;
}

bool audio_play_stream(const int16_t *samples, size_t count, int sample_rate_hz) {
  if (!samples || !count) return false;
  if (!s_stream_open) {
    amp_finish_if_due(true);  // previous stream's tail must finish before a new rate/unmute
    s_stream_open = true;
    s_stream_unmuted = false;
    s_stream_rate = sample_rate_hz;
    s_stream_t0 = millis();
    s_stream_samples = 0;
    s_stream_dropped = 0;
    s_playing = true;
    if (sample_rate_hz != kRate) i2s_set_sample_rates(I2S_NUM_1, sample_rate_hz);
  }
  if (!s_playing) {  // audio_play_stop() mid-stream: drop the rest
    s_stream_dropped += count;
    return false;
  }
  int16_t buf[256 * 2];  // stereo frame: L/R same sample (MAX98357A)
  int16_t mono[256];
  size_t off = 0;
  while (off < count && s_playing) {
    size_t n = count - off;
    if (n > 256) n = 256;
    memcpy(mono, samples + off, n * sizeof(int16_t));
    apply_gain(mono, n);
    push_ref(mono, n);
    // Envelope for the face — peak of this DMA chunk, lightly smoothed.
    {
      int peak = 0;
      for (size_t i = 0; i < n; ++i) {
        int a = mono[i] < 0 ? -mono[i] : mono[i];
        if (a > peak) peak = a;
      }
      uint8_t lvl = (uint8_t)(peak >> 7);  // 0..255-ish from int16
      uint8_t prev = s_play_level;
      s_play_level = (uint8_t)((prev * 3 + lvl) / 4);
    }
    for (size_t i = 0; i < n; ++i) {
      buf[i * 2] = mono[i];
      buf[i * 2 + 1] = mono[i];
    }
    if (!s_stream_unmuted && !s_muted) {
      amp_hw_enable(true);
      delay(3);
      s_stream_unmuted = true;
    }
    size_t written = 0;
    i2s_write(I2S_NUM_1, buf, n * 2 * sizeof(int16_t), &written, portMAX_DELAY);
    off += n;
    s_stream_samples += n;
  }
  return true;
}

void audio_play_stream_end(void) {
  if (!s_stream_open) return;
  int16_t z[256 * 2] = {0};
  size_t written = 0;
  i2s_write(I2S_NUM_1, z, sizeof(z), &written, 50 / portTICK_PERIOD_MS);
  s_playing = false;
  s_play_level = 0;
  s_stream_open = false;
  // i2s_write only queues into the 8x512-frame DMA ring, so muting here cut off
  // everything still in flight (all of a short earcon, the tail of every reply).
  // Mute and restore the rate once the ring has drained instead; the mic read
  // path polls amp_finish_if_due(), so nothing blocks.
  s_amp_off_at = millis() + (uint32_t)(8 * 512 * 1000 / s_stream_rate) + 30;
  s_amp_off_pending = true;
  HH_LOG("audio", "play %u samples @%dHz vol=%u muted=%d took=%lums%s", (unsigned)s_stream_samples,
         s_stream_rate, s_vol, (int)s_muted, (unsigned long)(millis() - s_stream_t0),
         s_stream_dropped ? " (INTERRUPTED)" : "");
}

void audio_test_tone(int freq_hz, int ms, int rate_hz) {
  HH_LOG("audio", "test tone %dHz %dms @%dHz", freq_hz, ms, rate_hz);
  int16_t chunk[256];
  size_t total = (size_t)rate_hz * ms / 1000, done = 0;
  while (done < total) {
    size_t n = total - done < 256 ? total - done : 256;
    for (size_t i = 0; i < n; ++i)
      chunk[i] = (int16_t)(sinf(2.0f * 3.1415926f * freq_hz * (float)(done + i) / rate_hz) * 20000.0f);
    if (!audio_play_stream(chunk, n, rate_hz)) break;
    done += n;
  }
  audio_play_stream_end();
}

bool audio_play_pcm16(const int16_t *samples, size_t count, int sample_rate_hz) {
  bool ok = audio_play_stream(samples, count, sample_rate_hz);
  audio_play_stream_end();
  return ok;
}

void audio_play_stop(void) {
  s_playing = false;
  s_play_level = 0;
}
bool audio_is_playing(void) { return s_playing; }
uint8_t audio_play_level(void) { return s_playing ? s_play_level : 0; }

static void tone_beep(float freq, int ms, float amp) {
  const int n = (kRate * ms) / 1000;
  int16_t *buf = (int16_t *)malloc((size_t)n * sizeof(int16_t));
  if (!buf) return;
  for (int i = 0; i < n; ++i) {
    float t = (float)i / (float)kRate;
    buf[i] = (int16_t)(sinf(2.0f * 3.1415926f * freq * t) * amp * 32767.0f);
  }
  audio_play_pcm16(buf, (size_t)n, kRate);
  free(buf);
}

// Wake chime: bright two-note rise (Google Home–ish), soft attack/decay so a
// small speaker doesn't click. Short enough that listen starts right after.
void audio_earcon_listen(void) {
  static const float kNotes[] = {880.0f, 1318.5f};  // A5 → E6
  static const int kNoteMs = 110;
  static const int kGapMs = 20;
  const int n0 = kRate * kNoteMs / 1000;
  const int gap = kRate * kGapMs / 1000;
  const int n = n0 * 2 + gap;
  int16_t *buf = (int16_t *)malloc((size_t)n * sizeof(int16_t));
  if (!buf) return;
  memset(buf, 0, (size_t)n * sizeof(int16_t));
  const float atk = 0.008f, rel = 0.045f, amp = 0.22f;
  for (int note = 0; note < 2; ++note) {
    const int off = note * (n0 + gap);
    const float freq = kNotes[note];
    for (int i = 0; i < n0; ++i) {
      float t = (float)i / (float)kRate;
      float env = 1.0f;
      if (t < atk) env = t / atk;
      float t_end = (float)(n0 - 1 - i) / (float)kRate;
      if (t_end < rel) env *= t_end / rel;
      float s = env * (sinf(2.0f * 3.1415926f * freq * t) + 0.25f * sinf(4.0f * 3.1415926f * freq * t));
      buf[off + i] = (int16_t)(s * amp * 32767.0f);
    }
  }
  audio_play_pcm16(buf, (size_t)n, kRate);
  free(buf);
}
void audio_earcon_think(void) { tone_beep(660.0f, 55, 0.035f); }
void audio_earcon_speak(void) { tone_beep(523.0f, 45, 0.035f); }
void audio_earcon_stop(void) { tone_beep(220.0f, 80, 0.04f); }
void audio_earcon_chime(void) {
  tone_beep(784.0f, 90, 0.05f);
  tone_beep(1046.0f, 120, 0.05f);
}

size_t audio_aec_ref_copy(int16_t *dst, size_t max_samples) {
  if (!dst || !max_samples) return 0;
  size_t n = max_samples;
  if (n > kRefSamples) n = kRefSamples;
  for (size_t i = 0; i < n; ++i) {
    size_t idx = (s_ref_w + i) % kRefSamples;
    dst[i] = s_ref[idx];
  }
  return n;
}

bool audio_aec_calibrate(int *measured_delay_ms) {
  // Play short noise burst; caller can correlate mic vs ref offline.
  // Default delay from nova-v2-class builds (~82 ms) until measured.
  const int n = kRate / 5;
  int16_t *noise = (int16_t *)malloc((size_t)n * sizeof(int16_t));
  if (!noise) return false;
  uint32_t rng = 0xA5A5u;
  for (int i = 0; i < n; ++i) {
    rng = rng * 1664525u + 1013904223u;
    noise[i] = (int16_t)((rng >> 16) & 0xFFFF) - 32768;
    noise[i] = (int16_t)(noise[i] / 8);
  }
  audio_play_pcm16(noise, (size_t)n, kRate);
  free(noise);
  if (measured_delay_ms) *measured_delay_ms = 82;
  return true;
}

#else
bool audio_init(void) { return true; }
void audio_set_volume_pct(uint8_t) {}
void audio_set_muted(bool) {}
bool audio_mic_start(void) { return true; }
void audio_mic_stop(void) {}
size_t audio_mic_read(int16_t *, size_t) { return 0; }
bool audio_play_pcm16(const int16_t *, size_t, int) { return true; }
bool audio_play_stream(const int16_t *, size_t, int) { return true; }
void audio_test_tone(int, int, int) {}
void audio_play_stream_end(void) {}
void audio_play_stop(void) {}
bool audio_is_playing(void) { return false; }
uint8_t audio_play_level(void) { return 0; }
void audio_earcon_listen(void) {}
void audio_earcon_think(void) {}
void audio_earcon_speak(void) {}
void audio_earcon_stop(void) {}
void audio_earcon_chime(void) {}
size_t audio_aec_ref_copy(int16_t *, size_t) { return 0; }
bool audio_aec_calibrate(int *ms) {
  if (ms) *ms = 82;
  return true;
}
#endif
