#pragma once
// One HTTPS session chain at a time. Each TLS session needs ~40 KB of internal
// heap; weather/news (net task) and STT/chat/TTS (voice task) used to overlap
// and fail with "SSL - Memory allocation failed". Recursive: chat streaming
// calls TTS from inside its token callback on the same task.
#ifndef HEY_HOME_NATIVE
#include <Arduino.h>
#include <HTTPClient.h>
#include "hh_log.h"

inline SemaphoreHandle_t hh_net_mutex() {
  static SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutex();
  return m;
}

struct NetLock {
  explicit NetLock(const char *who) {
    uint32_t t0 = millis();
    xSemaphoreTakeRecursive(hh_net_mutex(), portMAX_DELAY);
    uint32_t waited = millis() - t0;
    if (waited > 100)
      HH_LOG("net", "%s waited %lums for the TLS lock", who, (unsigned long)waited);
    HH_LOG("net", "%s: heap=%u maxblk=%u", who, (unsigned)ESP.getFreeHeap(),
           (unsigned)ESP.getMaxAllocHeap());
  }
  ~NetLock() { xSemaphoreGiveRecursive(hh_net_mutex()); }
};

// HTTPClient::getString() uses Stream::timedRead(), which busy-waits. A multi-
// second RSS/TLS download on core 0 starves IDLE0 and trips the 5 s task WDT.
// Same pattern as openai_client's wait_data(): sleep while waiting for bytes.
inline bool http_read_body_yielding(HTTPClient &http, String &out, uint32_t stall_ms = 20000,
                                    size_t max_bytes = 192 * 1024,
                                    bool (*cancel)() = nullptr) {
  NetworkClient *c = http.getStreamPtr();
  if (!c) return false;
  out = "";
  const int content_len = http.getSize();  // -1 if chunked / unknown
  if (content_len > 0) out.reserve((unsigned)content_len);
  uint8_t buf[512];
  uint32_t last = millis();
  int idle_passes = 0;
  for (;;) {
    if (cancel && cancel()) return false;
    int avail = c->available();
    if (avail <= 0) {
      // TLS often flaps connected()/available(); settle before giving up.
      if (content_len > 0 && (int)out.length() >= content_len) break;
      if (!http.connected() && !c->connected()) {
        delay(5);
        if (c->available() <= 0) {
          if (++idle_passes >= 3) break;
          continue;
        }
      }
      idle_passes = 0;
      if (millis() - last > stall_ms) break;
      delay(2);
      continue;
    }
    idle_passes = 0;
    size_t want = (size_t)avail;
    if (want > sizeof(buf)) want = sizeof(buf);
    if (out.length() + want > max_bytes) want = max_bytes - out.length();
    if (want == 0) break;
    int n = c->readBytes(buf, want);
    if (n <= 0) {
      delay(2);
      continue;
    }
    out.concat((const char *)buf, (unsigned)n);
    last = millis();
    if (content_len > 0 && (int)out.length() >= content_len) break;
  }
  return out.length() > 0;
}
#endif
