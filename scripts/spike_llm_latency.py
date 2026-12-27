#!/usr/bin/env python3
"""Measure TTFT for Hey Home LLM backends (OpenAI-compatible streaming).

Default target: Groq openai/gpt-oss-20b (fast + cheap for short spoken answers).
Optional: Cerebras as speed comparison if CEREBRAS_API_KEY is set.

Usage:
  export GROQ_API_KEY=gsk_...
  python3 scripts/spike_llm_latency.py
  python3 scripts/spike_llm_latency.py --n 20 --model openai/gpt-oss-20b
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
PROMPT = "What time is sunset roughly in winter at mid latitudes? One short answer."

PROVIDERS = {
    "groq": {
        "url": "https://api.groq.com/openai/v1/chat/completions",
        "env": "GROQ_API_KEY",
        "default_model": "openai/gpt-oss-20b",
    },
    "cerebras": {
        "url": "https://api.cerebras.ai/v1/chat/completions",
        "env": "CEREBRAS_API_KEY",
        "default_model": "llama3.1-8b",
    },
    "openai": {
        "url": "https://api.openai.com/v1/chat/completions",
        "env": "OPENAI_API_KEY",
        "default_model": "gpt-4o-mini",
    },
}


def stream_ttft_ms(url: str, api_key: str, model: str, timeout: float = 30.0) -> tuple[float, str]:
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
        url,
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
    with urllib.request.urlopen(req, timeout=timeout) as resp:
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
        raise RuntimeError("stream finished with no content tokens")
    return first_ms, "".join(chunks).strip()


def run_provider(name: str, n: int, model: str | None) -> dict:
    cfg = PROVIDERS[name]
    key = os.environ.get(cfg["env"], "").strip()
    if not key:
        return {"provider": name, "ok": False, "error": f"missing env {cfg['env']}"}
    model = model or cfg["default_model"]
    samples: list[float] = []
    last_text = ""
    errors: list[str] = []
    for i in range(n):
        try:
            ms, text = stream_ttft_ms(cfg["url"], key, model)
            samples.append(ms)
            last_text = text
            print(f"  [{name} {i+1}/{n}] TTFT={ms:.0f} ms  reply={text[:80]!r}")
        except Exception as e:
            errors.append(str(e))
            print(f"  [{name} {i+1}/{n}] ERROR: {e}")
    if not samples:
        return {"provider": name, "ok": False, "model": model, "error": "; ".join(errors)}
    samples_sorted = sorted(samples)
    p95 = samples_sorted[max(0, int(0.95 * (len(samples_sorted) - 1)))]
    return {
        "provider": name,
        "ok": True,
        "model": model,
        "n": len(samples),
        "median_ms": statistics.median(samples),
        "mean_ms": statistics.mean(samples),
        "p95_ms": p95,
        "min_ms": min(samples),
        "max_ms": max(samples),
        "sample_reply": last_text,
        "pass_3s": statistics.median(samples) < 3000.0,
    }


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--n", type=int, default=10)
    ap.add_argument("--provider", default="groq", choices=sorted(PROVIDERS))
    ap.add_argument("--model", default=None)
    ap.add_argument("--also", action="append", default=[], help="extra providers to compare")
    args = ap.parse_args()

    names = [args.provider] + [p for p in args.also if p != args.provider]
    results = []
    for name in names:
        print(f"\n=== {name} ===")
        results.append(run_provider(name, args.n, args.model if name == args.provider else None))

    print("\n=== SUMMARY ===")
    print(json.dumps(results, indent=2))
    primary = results[0]
    if not primary.get("ok"):
        print("\nGO/NO-GO: NO-GO (primary provider failed). Set GROQ_API_KEY and retry.")
        return 2
    if primary["pass_3s"]:
        print(
            f"\nGO/NO-GO: GO — {primary['provider']} {primary['model']} "
            f"median TTFT {primary['median_ms']:.0f} ms (target <3000 ms)."
        )
        print("Hey Home default LLM: Groq OpenAI-compatible chat. Cursor Agents API not used.")
        return 0
    print(
        f"\nGO/NO-GO: MARGINAL — median TTFT {primary['median_ms']:.0f} ms. "
        "Try openai/gpt-oss-20b on Groq or Cerebras llama3.1-8b."
    )
    return 1


if __name__ == "__main__":
    sys.exit(main())
