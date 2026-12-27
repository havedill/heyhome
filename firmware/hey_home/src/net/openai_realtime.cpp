#include "openai_realtime.h"
#include "config.h"
#include "hh_log.h"
#include "openai_client.h"
#include "pcm_resample.h"
#include "ws_client.h"

#ifndef HEY_HOME_NATIVE
#include <Arduino.h>
#include <ArduinoJson.h>
#include <mbedtls/base64.h>
#include <string.h>

static constexpr size_t kRxCap = 256 * 1024;  // MCP items carry ~15 KB of search text
static constexpr size_t kTxCap = 32 * 1024;
static constexpr size_t kBatch = 1536;        // 64 ms @ 24 kHz per append event

// Internal RAM is what TLS lives on (weather/news need ~40 KB contiguous), so
// nothing here is static: buffers are PSRAM, the socket exists only per session.
static ws_t *s_ws = nullptr;
static char *s_tx = nullptr;
static up24_t s_up;
static int16_t *s_batch = nullptr;  // kBatch + 768
static size_t s_batch_n = 0;

static bool send_doc(JsonDocument &doc) {
  if (!s_ws) return false;
  size_t n = serializeJson(doc, s_tx, kTxCap);
  if (n == 0 || n >= kTxCap) {
    HH_LOG("rt", "event too large for tx buffer");
    return false;
  }
  return ws_send_text(s_ws, s_tx, n);
}

static bool send_type(const char *type) {
  JsonDocument doc;
  doc["type"] = type;
  return send_doc(doc);
}

bool rt_open(const char *instructions) {
  if (!s_tx) s_tx = (char *)ps_malloc(kTxCap);
  if (!s_batch) s_batch = (int16_t *)ps_malloc((kBatch + 768) * sizeof(int16_t));
  if (!s_tx || !s_batch) return false;
  rt_close();
  s_ws = new ws_t;
  s_up = up24_t{};
  s_batch_n = 0;
  char hdr[256];
  snprintf(hdr, sizeof(hdr), "Authorization: Bearer %s\r\n", openai_api_key());
  char path[96];
  snprintf(path, sizeof(path), "/v1/realtime?model=%s", HEY_HOME_REALTIME_MODEL);
  uint32_t t0 = millis();
  if (!ws_open(s_ws, HEY_HOME_OPENAI_HOST, path, hdr, kRxCap)) {
    rt_close();
    return false;
  }
  HH_LOG("rt", "socket open in %lums (%s)", (unsigned long)(millis() - t0),
         HEY_HOME_REALTIME_MODEL);

  JsonDocument doc;
  doc["type"] = "session.update";
  JsonObject s = doc["session"].to<JsonObject>();
  s["type"] = "realtime";
  s["model"] = HEY_HOME_REALTIME_MODEL;
  s["instructions"] = instructions;
  s["output_modalities"].add("audio");
  s["max_output_tokens"] = 300;
  JsonObject in = s["audio"]["input"].to<JsonObject>();
  in["format"]["type"] = "audio/pcm";
  in["format"]["rate"] = 24000;
  in["noise_reduction"]["type"] = "far_field";
  in["transcription"]["model"] = HEY_HOME_RT_TRANSCRIBE_MODEL;
  in["transcription"]["language"] = "en";
  JsonObject td = in["turn_detection"].to<JsonObject>();
  td["type"] = "server_vad";
  td["silence_duration_ms"] = HEY_HOME_RT_VAD_SILENCE_MS;
  td["create_response"] = false;  // we gate on the transcript (local intents)
  td["interrupt_response"] = false;
  JsonObject out = s["audio"]["output"].to<JsonObject>();
  out["format"]["type"] = "audio/pcm";
  out["format"]["rate"] = 24000;
  out["voice"] = HEY_HOME_TTS_VOICE;
  JsonArray tools = s["tools"].to<JsonArray>();
  JsonObject mcp = tools.add<JsonObject>();
  mcp["type"] = "mcp";
  mcp["server_label"] = "parallel";
  mcp["server_url"] = HEY_HOME_SEARCH_MCP_URL;
  mcp["require_approval"] = "never";
  mcp["allowed_tools"].add("web_search");
  openai_add_device_tools(tools);
  if (!send_doc(doc)) {
    rt_close();
    return false;
  }
  return true;
}

bool rt_flush_audio(void) {
  if (!s_batch_n) return true;
  if (!s_ws) return false;
  static const char kPre[] = "{\"type\":\"input_audio_buffer.append\",\"audio\":\"";
  size_t pre = sizeof(kPre) - 1;
  memcpy(s_tx, kPre, pre);
  size_t olen = 0;
  if (mbedtls_base64_encode((unsigned char *)s_tx + pre, kTxCap - pre - 3, &olen,
                            (const unsigned char *)s_batch, s_batch_n * 2) != 0)
    return false;
  memcpy(s_tx + pre + olen, "\"}", 2);
  s_batch_n = 0;
  return ws_send_text(s_ws, s_tx, pre + olen + 2);
}

bool rt_append_pcm16_16k(const int16_t *pcm, size_t n) {
  while (n >= 2) {
    size_t take = n & ~(size_t)1;
    if (take > 512) take = 512;
    s_batch_n += up24_process(&s_up, pcm, take, s_batch + s_batch_n);
    pcm += take;
    n -= take;
    if (s_batch_n >= kBatch && !rt_flush_audio()) return false;
  }
  return true;
}

bool rt_response_create(const char *instructions) {
  JsonDocument doc;
  doc["type"] = "response.create";
  if (instructions) doc["response"]["instructions"] = instructions;
  return send_doc(doc);
}

bool rt_response_cancel(void) { return send_type("response.cancel"); }
bool rt_input_clear(void) {
  s_batch_n = 0;
  return send_type("input_audio_buffer.clear");
}
bool rt_input_commit(void) { return rt_flush_audio() && send_type("input_audio_buffer.commit"); }

bool rt_tool_output(const char *call_id, const char *output) {
  JsonDocument doc;
  doc["type"] = "conversation.item.create";
  JsonObject item = doc["item"].to<JsonObject>();
  item["type"] = "function_call_output";
  item["call_id"] = call_id;
  item["output"] = output;
  return send_doc(doc);
}

// Copies the JSON string value after `key` (e.g. "\"response_id\":\"") into out.
static const char *str_after(const char *msg, const char *key, char *out, size_t out_sz) {
  const char *p = strstr(msg, key);
  out[0] = 0;
  if (!p) return nullptr;
  p += strlen(key);
  const char *e = strchr(p, '"');
  if (!e) return nullptr;
  size_t n = (size_t)(e - p);
  if (n >= out_sz) n = out_sz - 1;
  memcpy(out, p, n);
  out[n] = 0;
  return e;
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
  strncpy(dst, src ? src : "", dst_sz - 1);
  dst[dst_sz - 1] = 0;
}

int rt_poll(rt_event_t *ev, int16_t *audio_dst, size_t audio_cap) {
  const char *msg;
  size_t len;
  if (!s_ws) return -1;
  int r = ws_poll(s_ws, &msg, &len);
  if (r <= 0) return r;
  memset(ev, 0, sizeof(*ev));
  char type[64];
  str_after(msg, "\"type\":\"", type, sizeof(type));

  if (strcmp(type, "response.output_audio.delta") == 0) {
    // Hot path: no JSON parse, base64 straight into the caller's buffer.
    ev->kind = RT_EV_AUDIO;
    str_after(msg, "\"response_id\":\"", ev->resp_id, sizeof(ev->resp_id));
    const char *d = strstr(msg, "\"delta\":\"");
    if (!d) return 1;
    d += 9;
    const char *e = strchr(d, '"');
    size_t olen = 0;
    if (!e || mbedtls_base64_decode((unsigned char *)audio_dst, audio_cap * 2, &olen,
                                    (const unsigned char *)d, (size_t)(e - d)) != 0) {
      HH_LOG("rt", "audio delta dropped (%u b64 chars, room %u samples)",
             e ? (unsigned)(e - d) : 0, (unsigned)audio_cap);
      return 1;
    }
    ev->audio_n = olen / 2;
    return 1;
  }

  static const struct {
    const char *type;
    rt_ev_kind kind;
  } kMap[] = {
      {"session.updated", RT_EV_READY},
      {"input_audio_buffer.speech_started", RT_EV_SPEECH_STARTED},
      {"input_audio_buffer.speech_stopped", RT_EV_SPEECH_STOPPED},
      {"input_audio_buffer.committed", RT_EV_COMMITTED},
      {"conversation.item.input_audio_transcription.completed", RT_EV_TRANSCRIPT},
      {"response.created", RT_EV_RESPONSE_CREATED},
      {"response.done", RT_EV_RESPONSE_DONE},
      {"response.mcp_call.completed", RT_EV_MCP_DONE},
      {"response.mcp_call.failed", RT_EV_MCP_DONE},
      {"error", RT_EV_ERROR},
  };
  ev->kind = RT_EV_OTHER;
  for (const auto &m : kMap)
    if (strcmp(type, m.type) == 0) ev->kind = m.kind;
  if (ev->kind != RT_EV_TRANSCRIPT && ev->kind != RT_EV_ERROR &&
      ev->kind != RT_EV_RESPONSE_CREATED && ev->kind != RT_EV_RESPONSE_DONE) {
    copy_str(ev->text, sizeof(ev->text), type);
    return 1;
  }

  JsonDocument filter;
  filter["transcript"] = true;
  filter["error"]["message"] = true;
  filter["error"]["code"] = true;
  filter["response"]["id"] = true;
  filter["response"]["status"] = true;
  JsonObject fo = filter["response"]["output"][0].to<JsonObject>();
  fo["type"] = true;
  fo["call_id"] = true;
  fo["name"] = true;
  fo["arguments"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, msg, len, DeserializationOption::Filter(filter))) {
    HH_LOG("rt", "bad event json (%s, %u B)", type, (unsigned)len);
    ev->kind = RT_EV_OTHER;
    return 1;
  }
  switch (ev->kind) {
    case RT_EV_TRANSCRIPT:
      copy_str(ev->text, sizeof(ev->text), doc["transcript"] | "");
      break;
    case RT_EV_ERROR:
      copy_str(ev->text, sizeof(ev->text), doc["error"]["message"] | "?");
      copy_str(ev->status, sizeof(ev->status), doc["error"]["code"] | "");
      break;
    case RT_EV_RESPONSE_CREATED:
    case RT_EV_RESPONSE_DONE:
      copy_str(ev->resp_id, sizeof(ev->resp_id), doc["response"]["id"] | "");
      copy_str(ev->status, sizeof(ev->status), doc["response"]["status"] | "");
      for (JsonObject o : doc["response"]["output"].as<JsonArray>()) {
        const char *ot = o["type"] | "";
        if (strcmp(ot, "mcp_call") == 0) ev->has_mcp = true;
        if (strcmp(ot, "function_call") == 0 && ev->n_calls < 2) {
          rt_call_t &c = ev->calls[ev->n_calls++];
          copy_str(c.call_id, sizeof(c.call_id), o["call_id"] | "");
          copy_str(c.name, sizeof(c.name), o["name"] | "");
          copy_str(c.args, sizeof(c.args), o["arguments"] | "{}");
        }
      }
      break;
    default:
      break;
  }
  return 1;
}

void rt_close(void) {
  if (s_ws) {
    ws_close(s_ws);
    free(s_ws->rx);
    delete s_ws;
    s_ws = nullptr;
  }
  s_batch_n = 0;
}
#endif
