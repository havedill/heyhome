#!/usr/bin/env python3
"""Spike: end-of-speech -> first reply audio, legacy chain vs Realtime WebSocket.

Speaks a fixed question with TTS once (cached), then:
  legacy:   STT -> /v1/responses -> TTS (full download, like the firmware)
  realtime: stream the audio at 1x into a Realtime session (same session.update
            the firmware sends), time speech_stopped / transcript / first audio.

  set -a && source config/secrets.env && set +a
  python3 scripts/spike_realtime.py --n 5
  python3 scripts/spike_realtime.py --n 3 --mode realtime --model gpt-realtime-mini

Stdlib only (hand-rolled WebSocket, same framing as firmware ws_client.cpp).
"""

from __future__ import annotations

import argparse
import array
import base64
import json
import math
import os
import socket
import ssl
import statistics
import struct
import sys
import time
import urllib.request

HOST = "api.openai.com"
SYSTEM = (
    "You are Hey Home, a brief voice assistant on an LED display. "
    "Always reply in English. Answer in at most 2 short spoken sentences. "
    "No markdown, no lists, no URLs. Home is "
    + os.environ.get("HOME_PLACE", "the configured home")
    + ". For current events, forecasts beyond today, snow or precipitation amounts, "
    "use web search."
)
QUESTIONS = {
    "plain": "What should I wear if it is raining lightly and about fifty degrees?",
    "search": "How much snow is forecast for home this week?",
}
RATE = 24000


def api(path: str, key: str, body: dict | bytes, ctype="application/json") -> bytes:
    data = body if isinstance(body, bytes) else json.dumps(body).encode()
    req = urllib.request.Request(
        f"https://{HOST}{path}", data=data, method="POST",
        headers={"Authorization": f"Bearer {key}", "Content-Type": ctype})
    with urllib.request.urlopen(req, timeout=90) as r:
        return r.read()


def tts_pcm(key: str, text: str) -> bytes:
    return api("/v1/audio/speech", key, {
        "model": os.environ.get("OPENAI_TTS_MODEL", "gpt-4o-mini-tts"),
        "voice": "alloy", "input": text, "response_format": "pcm"})


def level(pcm: bytes) -> str:
    """Peak, RMS and 99.9th-percentile |sample| of PCM16 in dBFS."""
    s = sorted(abs(v) for v in array.array("h", pcm)) if pcm else [0]
    db = lambda x: round(20 * math.log10(max(x, 1) / 32768), 1)
    rms = math.sqrt(sum(v * v for v in s) / len(s))
    return f"peak {db(s[-1])} p99.9 {db(s[int(len(s) * 0.999)])} rms {db(rms)} dBFS"


def wav(pcm: bytes, rate: int) -> bytes:
    return (b"RIFF" + struct.pack("<I", 36 + len(pcm)) + b"WAVEfmt " +
            struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16) +
            b"data" + struct.pack("<I", len(pcm)) + pcm)


def legacy(key: str, pcm: bytes) -> dict:
    t0 = time.perf_counter()
    b = "----spike"
    body = (f"--{b}\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n"
            f"{os.environ.get('OPENAI_STT_MODEL', 'gpt-4o-transcribe')}\r\n"
            f"--{b}\r\nContent-Disposition: form-data; name=\"language\"\r\n\r\nen\r\n"
            f"--{b}\r\nContent-Disposition: form-data; name=\"file\"; filename=\"a.wav\"\r\n"
            "Content-Type: audio/wav\r\n\r\n").encode() + wav(pcm, RATE) + f"\r\n--{b}--\r\n".encode()
    text = json.loads(api("/v1/audio/transcriptions", key, body,
                          f"multipart/form-data; boundary={b}"))["text"]
    t_stt = time.perf_counter()
    resp = json.loads(api("/v1/responses", key, {
        "model": os.environ.get("OPENAI_CHAT_MODEL", "gpt-6-luna"), "store": False,
        "max_output_tokens": 200, "reasoning": {"effort": "none"},
        "instructions": SYSTEM, "input": text,
        "tools": [{"type": "web_search", "search_context_size": "medium"}]}))
    reply = ""
    for item in resp.get("output", []):
        if item.get("type") == "message":
            reply = item["content"][0]["text"]
    t_chat = time.perf_counter()
    audio = tts_pcm(key, reply)
    t_tts = time.perf_counter()
    ms = lambda a, b: round((b - a) * 1000)
    return {"first_audio_ms": ms(t0, t_tts), "stt_ms": ms(t0, t_stt),
            "chat_ms": ms(t_stt, t_chat), "tts_ms": ms(t_chat, t_tts),
            "heard": text, "reply": reply[:120], "audio_s": round(len(audio) / 2 / RATE, 1)}


class WS:
    def __init__(self, host: str, path: str, headers: dict):
        raw = socket.create_connection((host, 443), timeout=30)
        self.s = ssl.create_default_context().wrap_socket(raw, server_hostname=host)
        key = base64.b64encode(os.urandom(16)).decode()
        hdr = "".join(f"{k}: {v}\r\n" for k, v in headers.items())
        self.s.sendall((f"GET {path} HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\n"
                        f"Connection: Upgrade\r\nSec-WebSocket-Key: {key}\r\n"
                        f"Sec-WebSocket-Version: 13\r\n{hdr}\r\n").encode())
        resp = b""
        while b"\r\n\r\n" not in resp:
            resp += self.s.recv(1)
        if b" 101 " not in resp.split(b"\r\n")[0]:
            raise RuntimeError(resp.decode(errors="replace") + self.s.recv(2000).decode(errors="replace"))
        self.s.settimeout(0.01)
        self.buf = b""

    def send(self, obj: dict) -> None:
        p = json.dumps(obj).encode()
        n = len(p)
        h = bytes([0x81]) + (bytes([0x80 | n]) if n < 126 else
                             bytes([0x80 | 126]) + struct.pack(">H", n) if n < 65536 else
                             bytes([0x80 | 127]) + struct.pack(">Q", n))
        mask = os.urandom(4)
        self.s.setblocking(True)
        self.s.sendall(h + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(p)))
        self.s.settimeout(0.01)

    def poll(self) -> list[dict]:
        try:
            while True:
                d = self.s.recv(65536)
                if not d:
                    break
                self.buf += d
        except (socket.timeout, ssl.SSLWantReadError, BlockingIOError):
            pass
        out = []
        while len(self.buf) >= 2:
            op, ln, i = self.buf[0] & 0x0F, self.buf[1] & 0x7F, 2
            if ln == 126:
                if len(self.buf) < 4: break
                ln, i = struct.unpack(">H", self.buf[2:4])[0], 4
            elif ln == 127:
                if len(self.buf) < 10: break
                ln, i = struct.unpack(">Q", self.buf[2:10])[0], 10
            if len(self.buf) < i + ln:
                break
            payload, self.buf = self.buf[i:i + ln], self.buf[i + ln:]
            if op == 1:
                out.append(json.loads(payload))
            elif op == 8:
                raise RuntimeError(f"server close {payload[:2].hex()} {payload[2:]!r}")
        return out

    def close(self) -> None:
        self.s.close()


def session_update(model: str) -> dict:
    return {"type": "session.update", "session": {
        "type": "realtime", "model": model, "instructions": SYSTEM,
        "output_modalities": ["audio"],
        "max_output_tokens": 300,
        "audio": {
            "input": {
                "format": {"type": "audio/pcm", "rate": RATE},
                "noise_reduction": {"type": "far_field"},
                "transcription": {"model": os.environ.get("OPENAI_REALTIME_TRANSCRIBE_MODEL", "gpt-4o-mini-transcribe"), "language": "en"},
                "turn_detection": {"type": "server_vad", "silence_duration_ms": 500,
                                   "create_response": False, "interrupt_response": False},
            },
            "output": {"format": {"type": "audio/pcm", "rate": RATE}, "voice": "coral"},
        },
        "tools": [
            {"type": "mcp", "server_label": "parallel", "server_url": "https://mcp.parallel.ai/mcp",
             "require_approval": "never", "allowed_tools": ["web_search"]},
            {"type": "function", "name": "set_volume",
             "description": "Set speaker volume 0-100.",
             "parameters": {"type": "object", "properties": {"percent": {"type": "integer"}},
                            "required": ["percent"]}},
        ],
    }}


def realtime(key: str, pcm: bytes, model: str, verbose: bool, spec: bool, vad_ms: int) -> dict:
    t_conn = time.perf_counter()
    ws = WS(HOST, f"/v1/realtime?model={model}", {"Authorization": f"Bearer {key}"})
    t_open = time.perf_counter()
    su = session_update(model)
    su["session"]["audio"]["input"]["turn_detection"]["silence_duration_ms"] = vad_ms
    ws.send(su)
    auto_wait = os.environ.get("SPIKE_MCP_AUTO") == "1"
    marks: dict[str, float] = {}
    events: list[str] = []
    reply = []
    out_pcm = bytearray()
    heard = ""
    chunk = RATE // 10 * 2  # 100 ms
    audio = pcm + bytes(RATE * 2 * 2)  # + 2 s of silence, like a quiet room
    t_speech_end = None
    sent = 0
    t_start = time.perf_counter()
    done = False
    deadline = t_start + 40
    while not done and time.perf_counter() < deadline:
        # Pace audio at 1x real time, like the mic.
        due = int((time.perf_counter() - t_start) * RATE * 2)
        while sent < len(audio) and sent <= due:
            ws.send({"type": "input_audio_buffer.append",
                     "audio": base64.b64encode(audio[sent:sent + chunk]).decode()})
            sent += chunk
            if t_speech_end is None and sent >= len(pcm):
                t_speech_end = time.perf_counter()
        for ev in ws.poll():
            ty = ev["type"]
            now = time.perf_counter()
            if ty not in events:
                events.append(ty)
            if verbose and "delta" not in ty:
                print("   ", round((now - t_start) * 1000), ty, json.dumps(ev)[:200])
            if ty == "error":
                raise RuntimeError(json.dumps(ev))
            marks.setdefault(ty, now)
            if ty == "input_audio_buffer.committed" and spec:
                ws.send({"type": "response.create"})
            elif ty == "conversation.item.input_audio_transcription.completed":
                heard = ev.get("transcript", "")
                if not spec:
                    ws.send({"type": "response.create"})
            elif ty == "response.output_audio_transcript.delta":
                reply.append(ev.get("delta", ""))
            elif ty == "response.output_audio.delta":
                out_pcm.extend(base64.b64decode(ev["delta"]))
            elif ty == "response.done":
                calls = [o for o in ev["response"].get("output", []) if o.get("type") == "function_call"]
                for c in calls:
                    ws.send({"type": "conversation.item.create", "item": {
                        "type": "function_call_output", "call_id": c["call_id"], "output": "ok"}})
                mcp = any(o.get("type") == "mcp_call" for o in ev["response"].get("output", []))
                if calls:
                    ws.send({"type": "response.create"})
                elif not mcp:
                    done = True
            elif ty == "response.mcp_call.completed" and auto_wait:
                pass  # observe whether the server answers on its own
            elif ty == "response.mcp_call.completed":
                ws.send({"type": "response.create"})
        time.sleep(0.005)
    ws.close()
    end = t_speech_end or t_start
    rel = lambda k: round((marks[k] - end) * 1000) if k in marks else None
    fa, tr = rel("response.output_audio.delta"), rel("conversation.item.input_audio_transcription.completed")
    # Playback is held until the transcript clears the local-intent gate.
    return {"first_audio_ms": max(fa, tr) if fa is not None and tr is not None else fa,
            "first_delta_ms": fa,
            "speech_stopped_ms": rel("input_audio_buffer.speech_stopped"),
            "transcript_ms": rel("conversation.item.input_audio_transcription.completed"),
            "mcp_ms": rel("response.mcp_call.completed"),
            "connect_ms": round((t_open - t_conn) * 1000),
            "heard": heard, "reply": "".join(reply)[:120], "events": events if verbose else None,
            "out_level": level(bytes(out_pcm))}


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=5)
    ap.add_argument("--mode", choices=["both", "legacy", "realtime"], default="both")
    ap.add_argument("--model", default="gpt-realtime-mini")
    ap.add_argument("--q", choices=list(QUESTIONS), default="plain")
    ap.add_argument("--spec", action="store_true",
                    help="response.create on commit, not after the transcript")
    ap.add_argument("--vad-ms", type=int, default=500)
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    key = os.environ.get("OPENAI_API_KEY", "").strip()
    if not key:
        print("Missing OPENAI_API_KEY")
        return 2
    cache = f"/tmp/spike_rt_{a.q}.pcm"
    if not os.path.exists(cache):
        open(cache, "wb").write(tts_pcm(key, QUESTIONS[a.q]))
    pcm = open(cache, "rb").read()
    modes = ["legacy", "realtime"] if a.mode == "both" else [a.mode]
    for m in modes:
        res = []
        print(f"=== {m} ({a.model if m == 'realtime' else 'stt+responses+tts'}) q={a.q}")
        for i in range(a.n):
            try:
                r = legacy(key, pcm) if m == "legacy" else realtime(key, pcm, a.model, a.v, a.spec, a.vad_ms)
                res.append(r["first_audio_ms"])
                print(f"  [{i + 1}] {json.dumps({k: v for k, v in r.items() if v is not None})}")
            except Exception as e:
                print(f"  [{i + 1}] ERROR {e}")
        ok = [x for x in res if x is not None]
        if ok:
            print(f"  median end-of-speech -> first audio: {statistics.median(ok):.0f} ms (n={len(ok)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
