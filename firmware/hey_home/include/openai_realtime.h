#pragma once
// OpenAI Realtime over one WebSocket: mic PCM up, events + reply PCM down.
// Protocol notes (measured, scripts/spike_realtime.py):
//  - After an MCP search the server does NOT answer on its own; send
//    response.create once RT_EV_MCP_DONE arrives.
//  - response.done for the MCP turn arrives before the MCP call finishes.

#ifndef HEY_HOME_NATIVE
#include <stddef.h>
#include <stdint.h>

enum rt_ev_kind {
  RT_EV_NONE = 0,
  RT_EV_READY,            // session.updated
  RT_EV_SPEECH_STARTED,
  RT_EV_SPEECH_STOPPED,
  RT_EV_COMMITTED,        // server VAD closed the user turn
  RT_EV_TRANSCRIPT,       // text = what the user said
  RT_EV_RESPONSE_CREATED, // resp_id
  RT_EV_AUDIO,            // resp_id, audio_n samples written to the caller's buffer
  RT_EV_RESPONSE_DONE,    // resp_id, status, has_mcp, calls[]
  RT_EV_MCP_DONE,
  RT_EV_ERROR,            // text = server message
  RT_EV_OTHER,
};

struct rt_call_t {
  char call_id[48];
  char name[32];
  char args[256];
};

struct rt_event_t {
  rt_ev_kind kind;
  char resp_id[48];
  char status[16];
  char text[512];
  size_t audio_n;
  bool has_mcp;
  int n_calls;
  rt_call_t calls[2];
};

/** Connect and send session.update. Blocking (TLS handshake, ~0.4-1.5 s). */
bool rt_open(const char *instructions);
/** Queue 16 kHz mic PCM (even count); sent in ~64 ms 24 kHz batches. */
bool rt_append_pcm16_16k(const int16_t *pcm, size_t n);
/** Send whatever mic audio is still batched. */
bool rt_flush_audio(void);
/** instructions == nullptr: normal reply from the conversation. */
bool rt_response_create(const char *instructions);
bool rt_response_cancel(void);
bool rt_tool_output(const char *call_id, const char *output);
bool rt_input_clear(void);
bool rt_input_commit(void);
/** 1 = event in *ev, 0 = nothing pending, -1 = connection gone. Never blocks.
 *  RT_EV_AUDIO decodes up to audio_cap samples (24 kHz) into audio_dst. */
int rt_poll(rt_event_t *ev, int16_t *audio_dst, size_t audio_cap);
void rt_close(void);
#endif
