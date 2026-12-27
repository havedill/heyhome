#pragma once
// RFC 6455 frame headers. Pure functions (host-testable). Client frames are
// always masked; server frames never are.

#include <stddef.h>
#include <stdint.h>

enum : uint8_t {
  WS_OP_CONT = 0x0,
  WS_OP_TEXT = 0x1,
  WS_OP_BIN = 0x2,
  WS_OP_CLOSE = 0x8,
  WS_OP_PING = 0x9,
  WS_OP_PONG = 0xA,
};

struct ws_hdr_t {
  bool fin;
  uint8_t opcode;
  bool masked;
  uint64_t len;
  uint8_t mask[4];
  size_t hdr_len;
};

/** Masked FIN frame header into out (>= 14 bytes). Returns header length. */
inline size_t ws_encode_header(uint8_t *out, uint8_t opcode, uint64_t len, const uint8_t mask[4]) {
  size_t i = 0;
  out[i++] = (uint8_t)(0x80 | (opcode & 0x0F));
  if (len < 126) {
    out[i++] = (uint8_t)(0x80 | len);
  } else if (len < 65536) {
    out[i++] = 0x80 | 126;
    out[i++] = (uint8_t)(len >> 8);
    out[i++] = (uint8_t)len;
  } else {
    out[i++] = 0x80 | 127;
    for (int s = 56; s >= 0; s -= 8) out[i++] = (uint8_t)(len >> s);
  }
  for (int k = 0; k < 4; ++k) out[i++] = mask[k];
  return i;
}

/** Header from in[0..n). Returns header length, or 0 if more bytes are needed. */
inline size_t ws_parse_header(const uint8_t *in, size_t n, ws_hdr_t *h) {
  if (n < 2) return 0;
  h->fin = (in[0] & 0x80) != 0;
  h->opcode = in[0] & 0x0F;
  h->masked = (in[1] & 0x80) != 0;
  uint64_t len = in[1] & 0x7F;
  size_t i = 2;
  if (len == 126) {
    if (n < 4) return 0;
    len = ((uint64_t)in[2] << 8) | in[3];
    i = 4;
  } else if (len == 127) {
    if (n < 10) return 0;
    len = 0;
    for (int k = 0; k < 8; ++k) len = (len << 8) | in[2 + k];
    i = 10;
  }
  if (h->masked) {
    if (n < i + 4) return 0;
    for (int k = 0; k < 4; ++k) h->mask[k] = in[i + k];
    i += 4;
  }
  h->len = len;
  h->hdr_len = i;
  return i;
}

inline void ws_apply_mask(uint8_t *p, size_t n, const uint8_t mask[4]) {
  for (size_t i = 0; i < n; ++i) p[i] ^= mask[i & 3];
}
