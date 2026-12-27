#include "ws_client.h"
#include "hh_log.h"

#ifndef HEY_HOME_NATIVE
#include <Arduino.h>
#include <esp_random.h>
#include <string.h>

static bool ws_write_all(ws_t *ws, const uint8_t *p, size_t n) {
  uint32_t t0 = millis();
  while (n) {
    size_t w = ws->tls.write(p, n);
    if (w == 0) {
      if (!ws->tls.connected() || millis() - t0 > 5000) return false;
      delay(1);
      continue;
    }
    p += w;
    n -= w;
  }
  return true;
}

static bool ws_send_frame(ws_t *ws, uint8_t opcode, uint8_t *p, size_t n) {
  uint8_t mask[4];
  uint32_t r = esp_random();
  memcpy(mask, &r, 4);
  uint8_t hdr[14];
  size_t hl = ws_encode_header(hdr, opcode, n, mask);
  ws_apply_mask(p, n, mask);
  return ws_write_all(ws, hdr, hl) && ws_write_all(ws, p, n);
}

bool ws_open(ws_t *ws, const char *host, const char *path, const char *extra_headers,
             size_t rx_cap) {
  ws_close(ws);
  if (!ws->rx) {
    ws->rx = (uint8_t *)ps_malloc(rx_cap);
    ws->rx_cap = ws->rx ? rx_cap : 0;
  }
  if (!ws->rx) return false;
  ws->tls.setInsecure();
  ws->tls.setHandshakeTimeout(10);
  if (!ws->tls.connect(host, 443)) {
    HH_LOG("ws", "TLS connect to %s failed", host);
    return false;
  }
  ws->tls.setNoDelay(true);
  uint8_t key_raw[16];
  esp_fill_random(key_raw, sizeof(key_raw));
  static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char key[25];
  for (int i = 0, o = 0; i < 16; i += 3) {
    uint32_t v = key_raw[i] << 16 | (i + 1 < 16 ? key_raw[i + 1] << 8 : 0) |
                 (i + 2 < 16 ? key_raw[i + 2] : 0);
    key[o++] = b64[(v >> 18) & 63];
    key[o++] = b64[(v >> 12) & 63];
    key[o++] = i + 1 < 16 ? b64[(v >> 6) & 63] : '=';
    key[o++] = i + 2 < 16 ? b64[v & 63] : '=';
    key[o] = 0;
  }
  String req = String("GET ") + path + " HTTP/1.1\r\nHost: " + host +
               "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key +
               "\r\nSec-WebSocket-Version: 13\r\n" + (extra_headers ? extra_headers : "") + "\r\n";
  if (!ws_write_all(ws, (const uint8_t *)req.c_str(), req.length())) return false;

  // Status line + headers, byte at a time (small, once per session).
  char line[160];
  size_t ln = 0;
  int lines = 0;
  bool ok = false;
  uint32_t t0 = millis();
  for (;;) {
    if (millis() - t0 > 10000) {
      HH_LOG("ws", "upgrade timeout");
      ws->tls.stop();
      return false;
    }
    int c = ws->tls.available() > 0 ? ws->tls.read() : -1;
    if (c < 0) {
      if (!ws->tls.connected()) break;
      delay(2);
      continue;
    }
    if (c == '\r') continue;
    if (c != '\n') {
      if (ln + 1 < sizeof(line)) line[ln++] = (char)c;
      continue;
    }
    line[ln] = 0;
    if (lines++ == 0) {
      ok = strstr(line, " 101 ") != nullptr;
      if (!ok) HH_LOG("ws", "upgrade refused: %s", line);
    }
    if (ln == 0) break;  // end of headers
    ln = 0;
  }
  if (!ok) {
    ws->tls.stop();
    return false;
  }
  ws->open = true;
  ws->rx_n = ws->hdr_n = ws->ctl_n = 0;
  ws->in_payload = ws->skipping = false;
  return true;
}

bool ws_send_text(ws_t *ws, char *p, size_t n) {
  if (!ws->open) return false;
  if (!ws_send_frame(ws, WS_OP_TEXT, (uint8_t *)p, n)) {
    HH_LOG("ws", "send failed (%u B)", (unsigned)n);
    ws->open = false;
    return false;
  }
  return true;
}

int ws_poll(ws_t *ws, const char **msg, size_t *len) {
  if (!ws->open) return -1;
  // Bounded burst so the caller keeps feeding the amp between reads.
  size_t budget = 16384;
  while (budget) {
    int av = ws->tls.available();
    if (av <= 0) {
      if (!ws->tls.connected()) {
        HH_LOG("ws", "connection closed by peer");
        ws->open = false;
        return -1;
      }
      return 0;
    }
    if (!ws->in_payload) {
      int c = ws->tls.read();
      if (c < 0) return 0;
      budget--;
      ws->hdr[ws->hdr_n++] = (uint8_t)c;
      if (!ws_parse_header(ws->hdr, ws->hdr_n, &ws->h)) {
        if (ws->hdr_n >= sizeof(ws->hdr)) {
          ws->open = false;
          return -1;
        }
        continue;
      }
      ws->hdr_n = 0;
      ws->in_payload = true;
      ws->pay_left = ws->h.len;
      bool ctl = ws->h.opcode >= WS_OP_CLOSE;
      if (ctl) {
        ws->ctl_n = 0;
      } else if (ws->h.opcode != WS_OP_CONT) {
        ws->rx_n = 0;  // new data message
        ws->skipping = false;
      }
      if (!ctl && ws->rx_n + ws->h.len + 1 > ws->rx_cap) {
        if (!ws->skipping)
          HH_LOG("ws", "dropping %llu B message (> %u B buffer)",
                 (unsigned long long)(ws->rx_n + ws->h.len), (unsigned)ws->rx_cap);
        ws->skipping = true;
      }
    }
    if (ws->pay_left) {
      bool ctl = ws->h.opcode >= WS_OP_CLOSE;
      size_t want = ws->pay_left < budget ? (size_t)ws->pay_left : budget;
      if (want > (size_t)av) want = (size_t)av;
      int r;
      if (ctl) {
        r = ws->tls.read(ws->ctl + ws->ctl_n, want);
        if (r > 0) ws->ctl_n += (size_t)r;
      } else if (ws->skipping) {
        uint8_t sink[512];
        r = ws->tls.read(sink, want < sizeof(sink) ? want : sizeof(sink));
      } else {
        r = ws->tls.read(ws->rx + ws->rx_n, want);
        if (r > 0) ws->rx_n += (size_t)r;
      }
      if (r <= 0) return 0;
      ws->pay_left -= (uint64_t)r;
      budget -= (size_t)r;
      if (ws->pay_left) continue;
    }
    // Frame complete.
    ws->in_payload = false;
    switch (ws->h.opcode) {
      case WS_OP_PING:
        ws_send_frame(ws, WS_OP_PONG, ws->ctl, ws->ctl_n);
        continue;
      case WS_OP_CLOSE:
        HH_LOG("ws", "server close code=%u %.*s",
               ws->ctl_n >= 2 ? (unsigned)(ws->ctl[0] << 8 | ws->ctl[1]) : 0,
               ws->ctl_n > 2 ? (int)(ws->ctl_n - 2) : 0, (const char *)ws->ctl + 2);
        ws->open = false;
        return -1;
      case WS_OP_PONG:
        continue;
      default:
        break;
    }
    if (!ws->h.fin) continue;  // more fragments to come
    if (ws->skipping) {
      ws->skipping = false;
      ws->rx_n = 0;
      continue;
    }
    ws->rx[ws->rx_n] = 0;
    *msg = (const char *)ws->rx;
    *len = ws->rx_n;
    return 1;
  }
  return 0;
}

void ws_close(ws_t *ws) {
  if (ws->open) {
    uint8_t body[2] = {0x03, 0xE8};  // 1000 normal closure
    ws_send_frame(ws, WS_OP_CLOSE, body, sizeof(body));
  }
  ws->open = false;
  ws->tls.stop();
}
#endif
