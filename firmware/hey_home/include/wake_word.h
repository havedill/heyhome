#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool wake_word_init(void);
/** Feed 16 kHz mono PCM (preferably AEC-cleaned). Returns true on "hey home". */
bool wake_word_process(const int16_t *pcm, size_t nsamples);
void wake_word_reset(void);
/** Live tuning of the energy placeholder; pass <= 0 to keep a value. Logs the result. */
void wake_word_tune(float abs_min, float mult, int hold_ms);

#ifdef __cplusplus
}
#endif
