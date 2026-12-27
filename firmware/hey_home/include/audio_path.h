#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool audio_init(void);
void audio_set_volume_pct(uint8_t pct);
void audio_set_muted(bool muted);

/** Start continuous mic capture into an internal ring (16 kHz mono int16). */
bool audio_mic_start(void);
void audio_mic_stop(void);
size_t audio_mic_read(int16_t *dst, size_t max_samples);

/** Play PCM16 mono at sample_rate_hz through MAX98357A with soft gain. */
bool audio_play_pcm16(const int16_t *samples, size_t count, int sample_rate_hz);
/** Streaming playback: call stream() per chunk (amp opens on first call), then stream_end(). */
bool audio_play_stream(const int16_t *samples, size_t count, int sample_rate_hz);
void audio_play_stream_end(void);
/** Debug: pure sine through the whole output path (amp, wiring, power). */
void audio_test_tone(int freq_hz, int ms, int rate_hz);
void audio_play_stop(void);
bool audio_is_playing(void);
/** Soft envelope of PCM currently leaving the amp (0–255). 0 when idle. */
uint8_t audio_play_level(void);

/** Short UI earcons (listen / think / speak / stop). */
void audio_earcon_listen(void);
void audio_earcon_think(void);
void audio_earcon_speak(void);
void audio_earcon_stop(void);
void audio_earcon_chime(void);

/** Copy of last TX block for AEC reference (software loopback). */
size_t audio_aec_ref_copy(int16_t *dst, size_t max_samples);

/** White-noise delay calibration helper (fills measured_delay_ms). */
bool audio_aec_calibrate(int *measured_delay_ms);

#ifdef __cplusplus
}
#endif
