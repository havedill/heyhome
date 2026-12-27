#include "wake_word.h"

#ifndef HEY_HOME_MWW  // on-device detector lives in wake_word_mww.cpp

#include <Arduino.h>
#include <math.h>
#include <string.h>

/*
 * Placeholder wake detector until a trained microWakeWord "hey home" model
 * is flashed (see docs/WAKE_WORD.md). Not phrase-specific: it fires on speech
 * energy that is clearly above the room's noise floor.
 *
 *  - DC removed per frame (INMP441 offset), smoothed RMS "env".
 *  - Noise floor follows the room: down fast, up with a ~8 s time constant, so
 *    a TV or distant conversation is absorbed into the floor within seconds
 *    instead of re-triggering forever.
 *  - Trigger needs env > max(abs_min, mult * floor) for hold_ms. Short dips
 *    between words only drain the counter (leaky), they do not reset it.
 *  - Tunable live over serial ("m <abs> <mult> <hold>").
 */

static float s_env = 0.0f;
static int s_loud_ms = 0;
static uint32_t s_ready_ms = 0;
static float s_floor = 0.005f;

static float s_abs_min = 0.04f;   // never trigger below this env
static float s_mult = 3.0f;       // speech must be this many x the noise floor
static int s_hold_ms = 300;       // ...for this long (leaky)
static constexpr uint32_t kBootGraceMs = 6000;

// Diagnostics: peak env per second and near-miss reporting.
static float s_win_peak = 0.0f;
static uint32_t s_last_log_ms = 0;
static int s_run_peak_ms = 0;
static float s_run_peak = 0.0f;

bool wake_word_init(void) {
  s_env = 0;
  s_loud_ms = 0;
  s_ready_ms = millis() + kBootGraceMs;
  return true;
}

void wake_word_reset(void) {
  s_env = 0;
  s_loud_ms = 0;
}

void wake_word_tune(float abs_min, float mult, int hold_ms) {
  if (abs_min > 0) s_abs_min = abs_min;
  if (mult > 0) s_mult = mult;
  if (hold_ms > 0) s_hold_ms = hold_ms;
  Serial.printf("[%7lu] wake: tune abs_min=%.3f mult=%.2f hold=%dms\n", (unsigned long)millis(),
                s_abs_min, s_mult, s_hold_ms);
}

bool wake_word_process(const int16_t *pcm, size_t nsamples) {
  if (!pcm || !nsamples) return false;
  if ((int32_t)(millis() - s_ready_ms) < 0) return false;

  double sum = 0;
  for (size_t i = 0; i < nsamples; ++i) sum += pcm[i];
  float mean = (float)(sum / (double)nsamples);
  double acc = 0;
  for (size_t i = 0; i < nsamples; ++i) {
    float v = ((float)pcm[i] - mean) / 32768.0f;
    acc += (double)(v * v);
  }
  float rms = (float)sqrt(acc / (double)nsamples);
  s_env = s_env * 0.7f + rms * 0.3f;

  if (s_env < s_floor) s_floor = s_floor * 0.9f + s_env * 0.1f;
  else s_floor += (s_env - s_floor) * 0.004f;  // ~8 s: absorbs TV/background
  float thresh = s_floor * s_mult;
  if (thresh < s_abs_min) thresh = s_abs_min;

  uint32_t now = millis();
  if (s_env > s_win_peak) s_win_peak = s_env;
  if (now - s_last_log_ms > 1000) {
    s_last_log_ms = now;
    Serial.printf("mic peak=%.4f env=%.4f floor=%.4f thr=%.4f\n", s_win_peak, s_env, s_floor,
                  thresh);
    s_win_peak = 0;
  }

  int frame_ms = (int)(nsamples / 16);
  if (frame_ms < 1) frame_ms = 1;
  if (s_env > thresh) {
    s_loud_ms += frame_ms;
    s_run_peak_ms += frame_ms;
    if (s_env > s_run_peak) s_run_peak = s_env;
  } else {
    // Leaky: a gap between words costs 2x its length, it doesn't wipe progress.
    s_loud_ms -= 2 * frame_ms;
    if (s_loud_ms < 0) s_loud_ms = 0;
    if (s_loud_ms == 0 && s_run_peak_ms >= 80) {
      Serial.printf("[%7lu] wake: near-miss, loud %dms peak=%.4f thr=%.4f (need %dms)\n",
                    (unsigned long)now, s_run_peak_ms, s_run_peak, thresh, s_hold_ms);
    }
    if (s_loud_ms == 0) {
      s_run_peak_ms = 0;
      s_run_peak = 0;
    }
  }
  if (s_loud_ms >= s_hold_ms) {
    Serial.printf("[%7lu] wake: TRIGGER env=%.4f floor=%.4f thr=%.4f held=%dms\n",
                  (unsigned long)now, s_env, s_floor, thresh, s_loud_ms);
    s_loud_ms = 0;
    s_run_peak_ms = 0;
    s_run_peak = 0;
    s_env = 0;
    return true;
  }
  return false;
}

#endif  // !HEY_HOME_MWW
