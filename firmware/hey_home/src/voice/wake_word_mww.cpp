#include "wake_word.h"

#if defined(HEY_HOME_MWW) && !defined(HEY_HOME_NATIVE)

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>

#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>

extern "C" {
#include "frontend.h"
#include "frontend_util.h"
}

#include "hey_jarvis_model.h"
#include "hh_log.h"

/*
 * On-device wake word: microWakeWord streaming model ("hey jarvis", v2) on
 * TFLite Micro. Audio -> TF micro frontend (30 ms window, 10 ms step, 40
 * features, settings fixed by how every microWakeWord model was trained) ->
 * int8 features -> streaming model (invoked every `stride` steps) -> uint8
 * probability -> mean over a sliding window vs. a cutoff.
 *
 * Feeding is cheap: ~1 invoke per 30 ms. Detection fires on the sliding mean,
 * not a single spike, so one noisy frame can't trigger it.
 */

namespace {

constexpr int kFeatures = 40;
constexpr int kStepMs = 10;
constexpr int kWindow = 5;                 // sliding_window_size (model manifest)
constexpr uint8_t kDefaultCutoff = 127;    // Same threshold as serial "m 0.50".
constexpr size_t kArenaBytes = 22860;      // tensor_arena_size (model manifest)
constexpr size_t kVarArenaBytes = 1024;    // resource-variable bookkeeping
constexpr int kWarmupSteps = 100;          // 1 s: ignore the frontend's noise-reduction settling

FrontendState s_fe;
bool s_ok = false;

tflite::MicroMutableOpResolver<20> s_ops;
tflite::MicroInterpreter *s_interp = nullptr;
uint8_t *s_arena = nullptr;
size_t s_arena_len = 0;
int s_stride = 1;
int s_stride_pos = 0;

uint8_t s_cutoff = kDefaultCutoff;
uint8_t s_probs[kWindow];
int s_probs_i = 0;
int s_ignore = -kWarmupSteps;

// DC blocker state (INMP441 has a large DC offset; the model never saw one).
float s_dc_x = 0, s_dc_y = 0;

// Diagnostics.
uint8_t s_win_max = 0;
uint8_t s_last_p = 0;
uint32_t s_last_log_ms = 0;
uint32_t s_invokes = 0;
uint32_t s_invoke_us = 0;

bool add_ops() {
  return s_ops.AddCallOnce() == kTfLiteOk && s_ops.AddVarHandle() == kTfLiteOk &&
         s_ops.AddReshape() == kTfLiteOk && s_ops.AddReadVariable() == kTfLiteOk &&
         s_ops.AddStridedSlice() == kTfLiteOk && s_ops.AddConcatenation() == kTfLiteOk &&
         s_ops.AddAssignVariable() == kTfLiteOk && s_ops.AddConv2D() == kTfLiteOk &&
         s_ops.AddMul() == kTfLiteOk && s_ops.AddAdd() == kTfLiteOk &&
         s_ops.AddMean() == kTfLiteOk && s_ops.AddFullyConnected() == kTfLiteOk &&
         s_ops.AddLogistic() == kTfLiteOk && s_ops.AddQuantize() == kTfLiteOk &&
         s_ops.AddDepthwiseConv2D() == kTfLiteOk && s_ops.AddAveragePool2D() == kTfLiteOk &&
         s_ops.AddMaxPool2D() == kTfLiteOk && s_ops.AddPad() == kTfLiteOk &&
         s_ops.AddPack() == kTfLiteOk && s_ops.AddSplitV() == kTfLiteOk;
}

void reset_probs() {
  memset(s_probs, 0, sizeof(s_probs));
  s_probs_i = 0;
  s_ignore = -kWarmupSteps;
  s_stride_pos = 0;
}

// Returns true on a detection.
bool feed_features(const int8_t *feat) {
  TfLiteTensor *in = s_interp->input(0);
  memcpy(tflite::GetTensorData<int8_t>(in) + kFeatures * s_stride_pos, feat, kFeatures);
  if (++s_stride_pos >= s_stride) {
    s_stride_pos = 0;
    uint32_t t0 = micros();
    if (s_interp->Invoke() != kTfLiteOk) {
      HH_LOG("wake", "invoke failed");
      return false;
    }
    s_invoke_us += micros() - t0;
    ++s_invokes;
    uint8_t p = s_interp->output(0)->data.uint8[0];
    s_probs_i = (s_probs_i + 1) % kWindow;
    s_probs[s_probs_i] = p;
    s_last_p = p;
    if (p > s_win_max) s_win_max = p;
  }
  // Cool-off: the model must fall below the cutoff before it can fire again.
  if (s_probs[s_probs_i] < s_cutoff && s_ignore < 0) ++s_ignore;
  if (s_ignore < 0) return false;

  uint32_t sum = 0;
  for (int i = 0; i < kWindow; ++i) sum += s_probs[i];
  return sum > (uint32_t)s_cutoff * kWindow;
}

}  // namespace

bool wake_word_init(void) {
  if (s_ok) return true;
  const uint32_t heap0 = ESP.getFreeHeap();
  // Everything the detector mallocs (frontend tables, interpreter) goes to PSRAM:
  // internal heap is reserved for TLS (~40 KB contiguous per session).
  heap_caps_malloc_extmem_enable(64);

  FrontendConfig c;
  c.window.size_ms = 30;
  c.window.step_size_ms = kStepMs;
  c.filterbank.num_channels = kFeatures;
  c.filterbank.lower_band_limit = 125.0f;
  c.filterbank.upper_band_limit = 7500.0f;
  c.noise_reduction.smoothing_bits = 10;
  c.noise_reduction.even_smoothing = 0.025f;
  c.noise_reduction.odd_smoothing = 0.06f;
  c.noise_reduction.min_signal_remaining = 0.05f;
  c.pcan_gain_control.enable_pcan = 1;
  c.pcan_gain_control.strength = 0.95f;
  c.pcan_gain_control.offset = 80.0f;
  c.pcan_gain_control.gain_bits = 21;
  c.log_scale.enable_log = 1;
  c.log_scale.scale_shift = 6;
  if (!FrontendPopulateState(&c, &s_fe, 16000)) {
    HH_LOG("wake", "frontend init FAILED");
    return false;
  }

  if (!add_ops()) {
    HH_LOG("wake", "op resolver FAILED");
    return false;
  }
  const tflite::Model *model = tflite::GetModel(kHeyJarvisModel);
  if (model->version() != TFLITE_SCHEMA_VERSION) {
    HH_LOG("wake", "model schema %u != %d", (unsigned)model->version(), TFLITE_SCHEMA_VERSION);
    return false;
  }

  // Arenas live in PSRAM: internal heap is reserved for TLS (needs ~40 KB contiguous).
  uint8_t *var_arena = (uint8_t *)heap_caps_malloc(kVarArenaBytes, MALLOC_CAP_8BIT);
  tflite::MicroAllocator *ma = var_arena ? tflite::MicroAllocator::Create(var_arena, kVarArenaBytes) : nullptr;
  tflite::MicroResourceVariables *mrv = ma ? tflite::MicroResourceVariables::Create(ma, 20) : nullptr;
  if (!mrv) {
    HH_LOG("wake", "var arena FAILED");
    return false;
  }

  // The manifest size is for another build of esp-nn; retry a bit larger if needed.
  for (size_t len : {kArenaBytes, kArenaBytes * 3 / 2, kArenaBytes * 2}) {
    len = (len + 15) & ~(size_t)15;
    s_arena = (uint8_t *)heap_caps_aligned_alloc(16, len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_arena) continue;
    s_interp = new tflite::MicroInterpreter(model, s_ops, s_arena, len, mrv);
    if (s_interp->AllocateTensors() == kTfLiteOk) {
      s_arena_len = len;
      break;
    }
    delete s_interp;
    s_interp = nullptr;
    heap_caps_free(s_arena);
    s_arena = nullptr;
    ma = tflite::MicroAllocator::Create(var_arena, kVarArenaBytes);
    mrv = tflite::MicroResourceVariables::Create(ma, 20);
  }
  if (!s_interp) {
    HH_LOG("wake", "AllocateTensors FAILED");
    return false;
  }

  TfLiteTensor *in = s_interp->input(0);
  TfLiteTensor *out = s_interp->output(0);
  if (in->dims->size != 3 || in->dims->data[2] != kFeatures || in->type != kTfLiteInt8 ||
      out->type != kTfLiteUInt8) {
    HH_LOG("wake", "unexpected model I/O (in dims=%d type=%d, out type=%d)", in->dims->size,
           (int)in->type, (int)out->type);
    return false;
  }
  s_stride = in->dims->data[1];
  reset_probs();
  s_ok = true;
  heap_caps_malloc_extmem_enable(16384);  // back to the SDK default
  HH_LOG("wake", "internal heap used by detector: %u B", (unsigned)(heap0 - ESP.getFreeHeap()));
  HH_LOG("wake", "microWakeWord 'hey jarvis' ready: arena=%uB used=%uB stride=%d cutoff=%.2f window=%d",
         (unsigned)s_arena_len, (unsigned)s_interp->arena_used_bytes(), s_stride, s_cutoff / 255.0f,
         kWindow);
  return true;
}

void wake_word_reset(void) {
  if (!s_ok) return;
  FrontendReset(&s_fe);
  reset_probs();
  s_dc_x = s_dc_y = 0;
}

/** First arg = probability cutoff 0..1 (default 0.50). Others unused here. */
void wake_word_tune(float cutoff, float, int) {
  if (cutoff > 0.0f && cutoff <= 1.0f) s_cutoff = (uint8_t)(cutoff * 255.0f);
  HH_LOG("wake", "tune: cutoff=%.2f (%u/255) window=%d", s_cutoff / 255.0f, s_cutoff, kWindow);
}

bool wake_word_process(const int16_t *pcm, size_t nsamples) {
  if (!s_ok || !pcm || !nsamples) return false;

  int16_t buf[512];
  bool hit = false;
  while (nsamples) {
    size_t n = nsamples > 512 ? 512 : nsamples;
    // DC blocker, y[n] = x[n] - x[n-1] + 0.995 y[n-1] (~13 Hz corner).
    for (size_t i = 0; i < n; ++i) {
      float x = pcm[i];
      s_dc_y = x - s_dc_x + 0.995f * s_dc_y;
      s_dc_x = x;
      float y = s_dc_y;
      buf[i] = (int16_t)(y > 32767.f ? 32767 : (y < -32768.f ? -32768 : y));
    }
    pcm += n;
    nsamples -= n;

    const int16_t *p = buf;
    size_t left = n;
    while (left) {
      size_t read = 0;
      FrontendOutput fo = FrontendProcessSamples(&s_fe, p, left, &read);
      if (!read) break;
      p += read;
      left -= read;
      if (!fo.size) continue;

      int8_t feat[kFeatures];
      for (int i = 0; i < kFeatures; ++i) {
        // microWakeWord's feature scaling (see ESPHome micro_wake_word.cpp).
        int32_t v = ((int32_t)fo.values[i] * 256 + 333) / 666 - 128;
        feat[i] = (int8_t)(v < -128 ? -128 : (v > 127 ? 127 : v));
      }
      if (feed_features(feat)) hit = true;
    }
  }

  uint32_t now = millis();
  if (now - s_last_log_ms > 2000) {
    s_last_log_ms = now;
    HH_LOG("wake", "maxp=%.2f last=%.2f cutoff=%.2f invoke=%luus avg", s_win_max / 255.0f,
           s_last_p / 255.0f, s_cutoff / 255.0f,
           (unsigned long)(s_invokes ? s_invoke_us / s_invokes : 0));
    s_win_max = 0;
    s_invokes = s_invoke_us = 0;
  }

  if (hit) {
    HH_LOG("wake", "TRIGGER 'hey jarvis' probs=%u,%u,%u,%u,%u", s_probs[0], s_probs[1], s_probs[2],
           s_probs[3], s_probs[4]);
    reset_probs();
  }
  return hit;
}

#endif
