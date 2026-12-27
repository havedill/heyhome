#pragma once
// Minimal WebSocket client over TLS: text frames, ping/pong, close.
// One connection at a time is all Hey Home needs (one TLS session ~40 KB).

#ifndef HEY_HOME_NATIVE
#include <WiFiClientSecure.h>
#include "ws_frame.h"

struct ws_t {
  WiFiClientSecure tls;
  uint8_t *rx = nullptr;  // PSRAM message buffer
  size_t rx_cap = 0;
  size_t rx_n = 0;        // bytes of the current (possibly fragmented) message
  uint8_t hdr[14];
  size_t hdr_n = 0;
  ws_hdr_t h{};
  bool in_payload = false;
  uint64_t pay_left = 0;
  bool skipping = false;  // message larger than rx_cap: drain and drop
  uint8_t ctl[125];       // control-frame payload (never fragmented)
  size_t ctl_n = 0;
  bool open = false;
};

/** Connects and upgrades. extra_headers: "Name: value\r\n" lines (may be empty). */
bool ws_open(ws_t *ws, const char *host, const char *path, const char *extra_headers,
             size_t rx_cap);
/** Sends one text frame. Masks p IN PLACE, so p is garbage afterwards. */
bool ws_send_text(ws_t *ws, char *p, size_t n);
/** 1 = complete text message in *msg/*len (valid until the next poll), 0 = none yet,
 *  -1 = closed or error. Never blocks. */
int ws_poll(ws_t *ws, const char **msg, size_t *len);
void ws_close(ws_t *ws);
#endif
