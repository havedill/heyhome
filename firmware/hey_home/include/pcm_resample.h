#pragma once
// 16 kHz -> 24 kHz linear upsampler (3 out per 2 in) for the Realtime API,
// which only takes 24 kHz PCM. Runs one input sample behind so chunks join
// seamlessly. Host-testable.

#include <stddef.h>
#include <stdint.h>

struct up24_t {
  int16_t last;
  bool primed;
};

/** in_n must be even. out must hold in_n * 3 / 2 samples. Returns samples written. */
inline size_t up24_process(up24_t *st, const int16_t *in, size_t in_n, int16_t *out) {
  size_t o = 0;
  if (!st->primed && in_n) {
    st->last = in[0];
    st->primed = true;
  }
  for (size_t i = 0; i + 1 < in_n; i += 2) {
    int32_t p = st->last, a = in[i], b = in[i + 1];
    out[o++] = (int16_t)(p + (a - p) / 3);
    out[o++] = (int16_t)a;
    out[o++] = (int16_t)(a + (b - a) * 2 / 3);
    st->last = (int16_t)b;
  }
  return o;
}
