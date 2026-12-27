#include "openai_client.h"
#include "app_services.h"
#include "config.h"
#include "hh_log.h"
#include "home_state.h"
#include "intents.h"
#include "net_lock.h"

#ifndef HEY_HOME_NATIVE

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>
#include <WiFiClientSecure.h>
#include <ArduinoJson.h>
#include <string.h>

// Audio buffers are ~100 KB: keep them out of the internal heap TLS needs.
static void *big_alloc(size_t n) {
  void *p = ps_malloc(n);
  return p ? p : malloc(n);
}

static String s_api_key;
static volatile bool s_cancel = false;

bool openai_init(const char *api_key) {
  if (!api_key || !*api_key) return false;
  s_api_key = api_key;
  return true;
}

void openai_cancel(void) { s_cancel = true; }

// Body readers that SLEEP while waiting. HTTPClient::writeToStream() goes through
// Stream::timedRead(), which busy-waits; on a slow TTS stream that starves IDLE0
// and trips the 5 s task watchdog.
static constexpr uint32_t kStallMs = 15000;

// Wait for >= 1 byte. False on cancel, stall timeout, or closed connection.
static bool wait_data(NetworkClient *c, uint32_t &last_progress) {
  while (c->available() <= 0) {
    if (s_cancel) return false;
    if (!c->connected() && c->available() <= 0) return false;
    if (millis() - last_progress > kStallMs) return false;
    delay(2);
  }
  last_progress = millis();
  return true;
}

static int read_line(NetworkClient *c, char *buf, size_t n, uint32_t &lp) {
  size_t i = 0;
  for (;;) {
    if (!wait_data(c, lp)) return -1;
    int ch = c->read();
    if (ch < 0) continue;
    if (ch == '\n') {
      buf[i] = 0;
      return (int)i;
    }
    if (ch != '\r' && i + 1 < n) buf[i++] = (char)ch;
  }
}

// Byte-at-a-time view of a possibly chunked HTTP body: chunk-size lines are
// consumed here, so callers only ever see payload bytes. (Reading the raw stream
// line by line splits SSE "data:" lines at chunk boundaries and drops tokens.)
class ChunkedReader {
 public:
  ChunkedReader(NetworkClient *c, bool chunked) : c_(c), chunked_(chunked) {}
  int next() {  // payload byte, or -1 at end / error / cancel
    if (done_) return -1;
    if (chunked_ && remaining_ == 0) {
      char line[24];
      for (;;) {
        if (read_line(c_, line, sizeof(line), lp_) < 0) {
          done_ = true;
          return -1;
        }
        if (line[0]) break;  // skip the CRLF that follows each chunk
      }
      remaining_ = strtoul(line, nullptr, 16);
      if (remaining_ == 0) {
        done_ = true;
        return -1;
      }
    }
    if (!wait_data(c_, lp_)) {
      done_ = true;
      return -1;
    }
    int ch = c_->read();
    if (ch < 0) return next();
    if (chunked_) remaining_--;
    return ch;
  }

 private:
  NetworkClient *c_;
  bool chunked_;
  size_t remaining_ = 0;
  bool done_ = false;
  uint32_t lp_ = millis();
};

// Responses API (non-streaming). Hosted web_search runs server-side; our
// get_weather function still needs a second round with the tool result.
// Voice buffers the whole reply before TTS, so SSE buys nothing here.
static bool responses_post(JsonDocument &req, JsonDocument &resp, uint32_t t0) {
  String body;
  serializeJson(req, body);
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  String url = String("https://") + HEY_HOME_OPENAI_HOST + "/v1/responses";
  if (!http.begin(client, url)) return false;
  http.addHeader("Authorization", String("Bearer ") + s_api_key);
  http.addHeader("Content-Type", "application/json");
  http.setTimeout(90000);
  int code = http.POST(body);
  if (code != 200) {
    HH_LOG("openai", "chat HTTP %d (%s) after %lums", code,
           code < 0 ? HTTPClient::errorToString(code).c_str() : "server",
           (unsigned long)(millis() - t0));
    if (code > 0) Serial.println(http.getString().substring(0, 400));
    http.end();
    return false;
  }
  String raw = http.getString();
  http.end();
  if (deserializeJson(resp, raw)) {
    HH_LOG("openai", "chat: bad response json (%u B)", (unsigned)raw.length());
    return false;
  }
  HH_LOG("openai", "chat HTTP 200 in %lums, model=%s status=%s",
         (unsigned long)(millis() - t0), HEY_HOME_CHAT_MODEL,
         resp["status"] | "?");
  return true;
}

static void add_fn_tool(JsonArray tools, const char *name, const char *desc,
                        const char *arg_name, const char *arg_type, const char *arg_desc) {
  JsonObject t = tools.add<JsonObject>();
  t["type"] = "function";
  t["name"] = name;
  t["description"] = desc;
  JsonObject params = t["parameters"].to<JsonObject>();
  params["type"] = "object";
  JsonObject props = params["properties"].to<JsonObject>();
  JsonObject arg = props[arg_name].to<JsonObject>();
  arg["type"] = arg_type;
  arg["description"] = arg_desc;
  JsonArray req = params["required"].to<JsonArray>();
  req.add(arg_name);
}

const char *openai_api_key(void) { return s_api_key.c_str(); }

void openai_add_device_tools(JsonArray tools) {
  add_fn_tool(tools, "set_volume",
              "Set speaker volume 0-100. Use for quieter/louder or an exact level.", "percent",
              "integer", "Volume 0-100");
  add_fn_tool(tools, "set_home",
              "Change the device home location used for panel weather and voice context.",
              "place", "string", "City or place name");
  add_fn_tool(tools, "set_timezone",
              "Change the device clock timezone. Prefer US names "
              "(eastern/central/mountain/pacific/arizona/alaska/hawaii/utc) or a POSIX TZ string.",
              "timezone", "string", "Timezone name or POSIX TZ");
}

static void add_voice_tools(JsonDocument &doc) {
  // Hosted web_search + device settings. Panel weather stays on local Rainbow / Open-Meteo.
  JsonArray tools = doc["tools"].to<JsonArray>();
  JsonObject ws = tools.add<JsonObject>();
  ws["type"] = "web_search";
  ws["search_context_size"] = "medium";
  openai_add_device_tools(tools);
}

void openai_device_tool_exec(const char *tname, const char *args, char *tool_out,
                             size_t out_sz) {
  tool_out[0] = 0;
  home_state_t *st = home_state_get();
  JsonDocument adoc;
  deserializeJson(adoc, args ? args : "{}");

  if (strcmp(tname, "get_weather") == 0) {
    const char *place = adoc["location"] | "";
    if (!place[0] || !weather_lookup_place(place, tool_out, out_sz)) {
      if (!tool_out[0])
        snprintf(tool_out, out_sz, "Weather lookup failed for \"%s\".", place[0] ? place : "?");
    }
  } else if (strcmp(tname, "set_volume") == 0) {
    int pct = adoc["percent"] | -1;
    if (!st || pct < 0) {
      snprintf(tool_out, out_sz, "Need percent 0-100.");
    } else {
      intent_t intent = {};
      intent.kind = INTENT_VOLUME_SET;
      intent.value = pct;
      intent.handled = true;
      if (!intent_apply(st, &intent, tool_out, out_sz))
        snprintf(tool_out, out_sz, "Volume change failed.");
    }
  } else if (strcmp(tname, "set_home") == 0) {
    const char *place = adoc["place"] | "";
    if (!st || !place[0] || !weather_set_home(st, place, tool_out, out_sz)) {
      if (!tool_out[0])
        snprintf(tool_out, out_sz, "Could not set home to \"%s\".", place[0] ? place : "?");
    }
  } else if (strcmp(tname, "set_timezone") == 0) {
    const char *tz = adoc["timezone"] | "";
    if (!st || !tz[0] || !clock_apply_timezone(st, tz, tool_out, out_sz)) {
      if (!tool_out[0])
        snprintf(tool_out, out_sz, "Could not set timezone to \"%s\".", tz[0] ? tz : "?");
    }
  } else {
    snprintf(tool_out, out_sz, "Unknown tool \"%s\".", tname);
  }
}

static JsonObject find_output_item(JsonDocument &resp, const char *type) {
  JsonArray out = resp["output"].as<JsonArray>();
  if (out.isNull()) return JsonObject();
  for (JsonObject item : out) {
    if (strcmp(item["type"] | "", type) == 0) return item;
  }
  return JsonObject();
}

static const char *extract_output_text(JsonDocument &resp) {
  JsonObject msg = find_output_item(resp, "message");
  if (msg.isNull()) return nullptr;
  JsonArray content = msg["content"].as<JsonArray>();
  if (content.isNull()) return nullptr;
  for (JsonObject c : content) {
    const char *t = c["text"];
    if (t && *t) return t;
  }
  return nullptr;
}

// Drop markdown citations / bare URLs — TTS should not speak them.
static void strip_for_speech(String &s) {
  for (;;) {
    int a = s.indexOf('[');
    if (a < 0) break;
    int b = s.indexOf("](", a);
    if (b < 0) break;
    int c = s.indexOf(')', b + 2);
    if (c < 0) break;
    String label = s.substring(a + 1, b);
    // Prefer dropping " ([site](url))" citation wrappers entirely.
    int drop_from = a;
    if (drop_from > 0 && s.charAt(drop_from - 1) == ' ') drop_from--;
    if (drop_from > 0 && s.charAt(drop_from - 1) == '(') {
      int close = c + 1;
      if (close < (int)s.length() && s.charAt(close) == ')') close++;
      s.remove(drop_from - 1, close - (drop_from - 1));
      continue;
    }
    s = s.substring(0, a) + label + s.substring(c + 1);
  }
  for (;;) {
    int h = s.indexOf("http://");
    if (h < 0) h = s.indexOf("https://");
    if (h < 0) break;
    int e = h;
    while (e < (int)s.length()) {
      char ch = s.charAt(e);
      if (ch == ' ' || ch == ')' || ch == ']' || ch == '\n') break;
      ++e;
    }
    int from = h;
    if (from > 0 && s.charAt(from - 1) == '(') {
      from--;
      if (e < (int)s.length() && s.charAt(e) == ')') e++;
    }
    s.remove(from, e - from);
  }
  while (s.indexOf("  ") >= 0) s.replace("  ", " ");
  s.trim();
}

bool openai_chat_stream(const char *system_prompt, const char *user_text,
                        openai_token_cb cb, void *user) {
  if (s_api_key.isEmpty() || !user_text || !cb) return false;
  s_cancel = false;

  JsonDocument req;
  req["model"] = HEY_HOME_CHAT_MODEL;
  req["store"] = false;
  req["max_output_tokens"] = 200;
  req["reasoning"]["effort"] = "none";
  req["instructions"] = system_prompt ? system_prompt : HEY_HOME_SYSTEM_PROMPT;
  req["input"] = user_text;
  add_voice_tools(req);

  uint32_t t0 = millis();
  JsonDocument resp;
  {
    NetLock lock("chat");
    if (!responses_post(req, resp, t0)) return false;
  }
  if (s_cancel) return false;

  if (!find_output_item(resp, "web_search_call").isNull())
    HH_LOG("openai", "chat used web_search");

  JsonObject fc = find_output_item(resp, "function_call");
  if (!fc.isNull()) {
    // One client tool round. Weather HTTPS runs with chat TLS closed (NetLock).
    const char *tname = fc["name"] | "";
    const char *args = fc["arguments"] | "{}";
    const char *call_id = fc["call_id"] | "call_0";
    HH_LOG("openai", "chat tool: %s args=%s", tname, args);

    char tool_out[384];
    openai_device_tool_exec(tname, args, tool_out, sizeof(tool_out));
    if (s_cancel) return false;

    // store:false → no previous_response_id; replay user + call + output.
    req.remove("input");
    JsonArray input = req["input"].to<JsonArray>();
    JsonObject u = input.add<JsonObject>();
    u["role"] = "user";
    u["content"] = user_text;
    JsonObject fci = input.add<JsonObject>();
    fci["type"] = "function_call";
    fci["call_id"] = call_id;
    fci["name"] = tname;
    fci["arguments"] = args;
    JsonObject out = input.add<JsonObject>();
    out["type"] = "function_call_output";
    out["call_id"] = call_id;
    out["output"] = tool_out;

    resp.clear();
    {
      NetLock lock("chat2");
      if (!responses_post(req, resp, t0)) return false;
    }
  }

  const char *content = extract_output_text(resp);
  if (content && *content) {
    String spoken = content;
    strip_for_speech(spoken);
    HH_LOG("openai", "chat first token +%lums", (unsigned long)(millis() - t0));
    if (spoken.length()) cb(spoken.c_str(), user);
  } else {
    HH_LOG("openai", "chat: empty content after %lums", (unsigned long)(millis() - t0));
  }
  HH_LOG("openai", "chat done +%lums%s", (unsigned long)(millis() - t0),
         s_cancel ? " (CANCELLED)" : "");
  return !s_cancel;
}

// Minimal WAV header writer for PCM16 mono
static void write_wav_header(uint8_t *hdr, size_t data_bytes, int rate) {
  auto w32 = [&](int off, uint32_t v) {
    hdr[off] = v & 0xff;
    hdr[off + 1] = (v >> 8) & 0xff;
    hdr[off + 2] = (v >> 16) & 0xff;
    hdr[off + 3] = (v >> 24) & 0xff;
  };
  auto w16 = [&](int off, uint16_t v) {
    hdr[off] = v & 0xff;
    hdr[off + 1] = (v >> 8) & 0xff;
  };
  memcpy(hdr, "RIFF", 4);
  w32(4, 36 + data_bytes);
  memcpy(hdr + 8, "WAVEfmt ", 8);
  w32(16, 16);
  w16(20, 1);
  w16(22, 1);
  w32(24, rate);
  w32(28, rate * 2);
  w16(32, 2);
  w16(34, 16);
  memcpy(hdr + 36, "data", 4);
  w32(40, data_bytes);
}

bool openai_transcribe_pcm16(const int16_t *pcm, size_t nsamples, int sample_rate,
                             char *out, size_t out_sz) {
  if (!pcm || !nsamples || !out || out_sz < 2 || s_api_key.isEmpty()) return false;
  out[0] = 0;
  NetLock lock("stt");
  size_t data_bytes = nsamples * sizeof(int16_t);
  size_t total = 44 + data_bytes;
  uint8_t *wav = (uint8_t *)big_alloc(total);
  if (!wav) return false;
  write_wav_header(wav, data_bytes, sample_rate);
  memcpy(wav + 44, pcm, data_bytes);

  String boundary = "----HeyHomeBoundary";
  String url = String("https://") + HEY_HOME_OPENAI_HOST + "/v1/audio/transcriptions";

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (!http.begin(client, url)) {
    free(wav);
    return false;
  }
  http.addHeader("Authorization", String("Bearer ") + s_api_key);
  String head = "--" + boundary + "\r\n"
                "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
                String(HEY_HOME_STT_MODEL) + "\r\n--" + boundary + "\r\n"
                "Content-Disposition: form-data; name=\"language\"\r\n\r\nen\r\n--" + boundary + "\r\n"
                "Content-Disposition: form-data; name=\"file\"; filename=\"a.wav\"\r\n"
                "Content-Type: audio/wav\r\n\r\n";
  String tail = "\r\n--" + boundary + "--\r\n";
  http.addHeader("Content-Type", "multipart/form-data; boundary=" + boundary);

  // Build body
  size_t body_len = head.length() + total + tail.length();
  uint8_t *body = (uint8_t *)big_alloc(body_len);
  if (!body) {
    free(wav);
    http.end();
    return false;
  }
  memcpy(body, head.c_str(), head.length());
  memcpy(body + head.length(), wav, total);
  memcpy(body + head.length() + total, tail.c_str(), tail.length());
  free(wav);

  uint32_t t0 = millis();
  int code = http.POST(body, body_len);
  free(body);
  if (code != 200) {
    HH_LOG("openai", "stt HTTP %d (%s) after %lums, body=%uB", code,
           code < 0 ? HTTPClient::errorToString(code).c_str() : "server", (unsigned long)(millis() - t0),
           (unsigned)body_len);
    if (code > 0) Serial.println(http.getString());
    http.end();
    return false;
  }
  HH_LOG("openai", "stt HTTP 200 in %lums (sent %uB)", (unsigned long)(millis() - t0),
         (unsigned)body_len);
  String resp = http.getString();
  http.end();

  JsonDocument doc;
  if (deserializeJson(doc, resp)) return false;
  const char *text = doc["text"];
  if (!text) return false;
  strncpy(out, text, out_sz - 1);
  out[out_sz - 1] = 0;
  return true;
}

// Receives de-chunked PCM16 bytes from HTTPClient::writeToStream(). Keeps
// sample alignment (a write can end on an odd byte) and forwards whole samples.
class PcmSink : public Stream {
 public:
  PcmSink(openai_pcm_cb cb, void *user) : cb_(cb), user_(user) {}
  size_t bytes = 0;
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t *p, size_t n) override {
    if (s_cancel) return 0;  // aborts writeToStream
    size_t i = 0;
    while (i < n) {
      while (i < n && fill_ < sizeof(raw_)) raw_[fill_++] = p[i++];
      size_t whole = fill_ & ~(size_t)1;
      if (whole) cb_((const int16_t *)raw_, whole / 2, user_);
      if (fill_ & 1) raw_[0] = raw_[fill_ - 1];  // carry odd byte
      fill_ &= 1;
    }
    bytes += n;
    return n;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

 private:
  openai_pcm_cb cb_;
  void *user_;
  alignas(4) uint8_t raw_[1024];
  size_t fill_ = 0;
};

bool openai_tts_pcm16(const char *text, openai_pcm_cb cb, void *user) {
  if (!text || !cb || s_api_key.isEmpty()) return false;
  s_cancel = false;
  NetLock lock("tts");
  JsonDocument doc;
  doc["model"] = HEY_HOME_TTS_MODEL;
  doc["voice"] = HEY_HOME_TTS_VOICE;
  doc["input"] = text;
  doc["response_format"] = "pcm";
  String body;
  serializeJson(doc, body);

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  String url = String("https://") + HEY_HOME_OPENAI_HOST + "/v1/audio/speech";
  if (!http.begin(client, url)) return false;
  http.addHeader("Authorization", String("Bearer ") + s_api_key);
  http.addHeader("Content-Type", "application/json");
  uint32_t t0 = millis();
  http.setTimeout(20000);
  const char *want_hdrs[] = {"Transfer-Encoding"};
  http.collectHeaders(want_hdrs, 1);
  int code = http.POST(body);
  if (code != 200) {
    HH_LOG("openai", "tts HTTP %d (%s) after %lums", code,
           code < 0 ? HTTPClient::errorToString(code).c_str() : "server", (unsigned long)(millis() - t0));
    if (code > 0) Serial.println(http.getString());
    http.end();
    return false;
  }
  HH_LOG("openai", "tts HTTP 200 in %lums for %u chars", (unsigned long)(millis() - t0),
         (unsigned)strlen(text));
  PcmSink sink(cb, user);
  NetworkClient *c = http.getStreamPtr();
  bool chunked = http.header("Transfer-Encoding").indexOf("chunked") >= 0;
  uint32_t lp = millis();
  uint8_t buf[1024];
  bool ok = true;
  if (chunked) {
    char line[24];
    for (;;) {
      if (read_line(c, line, sizeof(line), lp) < 0) {
        ok = false;
        break;
      }
      if (!line[0]) continue;  // CRLF after the previous chunk
      size_t remaining = strtoul(line, nullptr, 16);
      if (remaining == 0) break;  // last chunk
      while (remaining) {
        if (!wait_data(c, lp)) {
          ok = false;
          break;
        }
        size_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
        int r = c->read(buf, want);
        if (r <= 0) continue;
        if (sink.write(buf, (size_t)r) != (size_t)r) {
          ok = false;
          break;
        }
        remaining -= (size_t)r;
      }
      if (!ok) break;
    }
  } else {
    while (wait_data(c, lp)) {  // closed connection = end of body
      int r = c->read(buf, sizeof(buf));
      if (r <= 0) continue;
      if (sink.write(buf, (size_t)r) != (size_t)r) {
        ok = false;
        break;
      }
    }
  }
  http.end();
  HH_LOG("openai", "tts done: %s ok=%d, %uB pcm (%ums of audio) in %lums%s",
         chunked ? "chunked" : "plain", (int)ok, (unsigned)sink.bytes,
         (unsigned)(sink.bytes / 2 / 24), (unsigned long)(millis() - t0),
         s_cancel ? " (CANCELLED)" : "");
  return !s_cancel && sink.bytes > 0;
}

#else
bool openai_init(const char *) { return false; }
bool openai_chat_stream(const char *, const char *, openai_token_cb, void *) { return false; }
bool openai_transcribe_pcm16(const int16_t *, size_t, int, char *, size_t) { return false; }
bool openai_tts_pcm16(const char *, openai_pcm_cb, void *) { return false; }
void openai_cancel(void) {}
#endif
