#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*openai_token_cb)(const char *token, void *user);
typedef void (*openai_pcm_cb)(const int16_t *samples, size_t count, void *user);

bool openai_init(const char *api_key);

/**
 * Voice chat via Responses API (web_search + set_volume/set_home/set_timezone).
 * Invokes cb once with the full spoken reply. Returns false on error.
 */
bool openai_chat_stream(const char *system_prompt, const char *user_text,
                        openai_token_cb cb, void *user);

/**
 * Transcribe PCM16 mono 16 kHz. Writes NUL-terminated text into out (out_sz).
 * Speaks clearly → gpt-4o-transcribe.
 */
bool openai_transcribe_pcm16(const int16_t *pcm, size_t nsamples, int sample_rate,
                             char *out, size_t out_sz);

/** TTS → PCM16 mono (24 kHz from API; we may resample later). */
bool openai_tts_pcm16(const char *text, openai_pcm_cb cb, void *user);

void openai_cancel(void);

#ifdef __cplusplus
}
#endif

#if defined(__cplusplus) && !defined(HEY_HOME_NATIVE)
#include <ArduinoJson.h>
const char *openai_api_key(void);
/** set_volume / set_home / set_timezone schemas (same shape for Responses and Realtime). */
void openai_add_device_tools(JsonArray tools);
/** Run one device tool call; writes a short result for the model into out. */
void openai_device_tool_exec(const char *name, const char *args_json, char *out, size_t out_sz);
#endif
