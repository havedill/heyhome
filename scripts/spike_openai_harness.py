#!/usr/bin/env python3
"""Spike OpenAI single-key harness: chat TTFT (+ optional TTS round-trip).

  set -a && source config/secrets.env && set +a
  python3 scripts/spike_openai_harness.py --n 10
"""

from __future__ import annotations

import argparse
import json
import os
import statistics
import sys
import time
import urllib.error
import urllib.request

SYSTEM = (
    "You are Hey Home, a brief voice assistant. "
    "Answer in at most 2 short spoken sentences. No markdown, no lists, no URLs."
)
PROMPT = "What should I wear if it is raining lightly and about 50 degrees Fahrenheit?"


def chat_ttft_ms(api_key: str, model: str) -> tuple[float, str]:
    body = json.dumps(
        {
            "model": model,
            "stream": True,
            "max_tokens": 80,
            "temperature": 0.4,
            "messages": [
                {"role": "system", "content": SYSTEM},
                {"role": "user", "content": PROMPT},
            ],
        }
    ).encode()
    req = urllib.request.Request(
        "https://api.openai.com/v1/chat/completions",
        data=body,
        headers={
            "Authorization": f"Bearer {api_key}",
            "Content-Type": "application/json",
            "Accept": "text/event-stream",
        },
        method="POST",
    )
    t0 = time.perf_counter()
    first_ms = None
    chunks: list[str] = []
    with urllib.request.urlopen(req, timeout=45) as resp:
        while True:
            line = resp.readline()
            if not line:
                break
            line = line.decode("utf-8", errors="replace").strip()
            if not line.startswith("data:"):
                continue
            data = line[5:].strip()
            if data == "[DONE]":
                break
            try:
                obj = json.loads(data)
            except json.JSONDecodeError:
                continue
            delta = ""
            choices = obj.get("choices") or []
            if choices:
                delta = (choices[0].get("delta") or {}).get("content") or ""
            if delta:
                if first_ms is None:
                    first_ms = (time.perf_counter() - t0) * 1000.0
                chunks.append(delta)
    if first_ms is None:
        raise RuntimeError("no content tokens in stream")
    return first_ms, "".join(chunks).strip()


def tts_latency_ms(api_key: str, model: str, voice: str, text: str) -> tuple[float, int]:
    body = json.dumps(
        {
            "model": model,
            "voice": voice,
            "input": text,
            "response_format": "pcm",
        }
    ).encode()
    req = urllib.request.Request(
        "https://api.openai.com/v1/audio/speech",
        data=body,
        headers={
            "Authorization": f"Bearer {api_key}",
            "Content-Type": "application/json",
        },
        method="POST",
    )
    t0 = time.perf_counter()
    with urllib.request.urlopen(req, timeout=60) as resp:
        audio = resp.read()
    return (time.perf_counter() - t0) * 1000.0, len(audio)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=10)
    ap.add_argument("--model", default=os.environ.get("OPENAI_CHAT_MODEL", "gpt-4o-mini"))
    ap.add_argument("--tts-model", default=os.environ.get("OPENAI_TTS_MODEL", "gpt-4o-mini-tts"))
    ap.add_argument("--voice", default=os.environ.get("OPENAI_TTS_VOICE", "coral"))
    ap.add_argument("--tts", action="store_true", help="also time one TTS call")
    args = ap.parse_args()

    key = os.environ.get("OPENAI_API_KEY", "").strip()
    if not key:
        print("Missing OPENAI_API_KEY. Put it in config/secrets.env and source it.")
        return 2

    samples: list[float] = []
    last = ""
    print(f"=== OpenAI chat stream ({args.model}) ===")
    for i in range(args.n):
        try:
            ms, text = chat_ttft_ms(key, args.model)
            samples.append(ms)
            last = text
            print(f"  [{i+1}/{args.n}] TTFT={ms:.0f} ms  {text[:90]!r}")
        except Exception as e:
            print(f"  [{i+1}/{args.n}] ERROR: {e}")

    if not samples:
        print("GO/NO-GO: NO-GO — no successful chat samples")
        return 2

    med = statistics.median(samples)
    samples_sorted = sorted(samples)
    p95 = samples_sorted[max(0, int(0.95 * (len(samples_sorted) - 1)))]
    print("\n=== SUMMARY ===")
    print(
        json.dumps(
            {
                "provider": "openai",
                "model": args.model,
                "n": len(samples),
                "median_ms": med,
                "p95_ms": p95,
                "min_ms": min(samples),
                "max_ms": max(samples),
                "sample_reply": last,
                "pass_3s": med < 3000.0,
            },
            indent=2,
        )
    )

    if args.tts and last:
        try:
            tms, nbytes = tts_latency_ms(key, args.tts_model, args.voice, last)
            print(f"\nTTS ({args.tts_model}/{args.voice}): {tms:.0f} ms, {nbytes} bytes PCM")
        except Exception as e:
            print(f"\nTTS ERROR: {e}")

    if med < 3000.0:
        print(f"\nGO/NO-GO: GO — median chat TTFT {med:.0f} ms")
        return 0
    print(f"\nGO/NO-GO: MARGINAL — median {med:.0f} ms")
    return 1


if __name__ == "__main__":
    sys.exit(main())
