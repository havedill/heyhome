#!/usr/bin/env python3
"""Emit -D flags from config/secrets.env for PlatformIO extra_scripts (no printing secrets)."""
from __future__ import annotations

import pathlib
import shlex
import sys


def main() -> int:
    root = pathlib.Path(__file__).resolve().parents[3]
    path = root / "config" / "secrets.env"
    if not path.exists():
        print(" fores: config/secrets.env missing", file=sys.stderr)
        return 1
    flags = []
    for line in path.read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        k = k.strip()
        v = v.strip().strip('"').strip("'")
        if not v:
            continue
        # Escape for C string macros
        esc = v.replace("\\", "\\\\").replace('"', '\\"')
        flags.append(f'-D{k}="{esc}"')
    # Also map OPENAI_* into HEY_HOME_* if present
    text = path.read_text()
    def get(name: str) -> str | None:
        for line in text.splitlines():
            if line.startswith(name + "="):
                return line.split("=", 1)[1].strip().strip('"').strip("'")
        return None

    chat = get("OPENAI_CHAT_MODEL")
    if chat:
        flags.append(f'-DHEY_HOME_CHAT_MODEL="{chat}"')
    stt = get("OPENAI_STT_MODEL")
    if stt:
        flags.append(f'-DHEY_HOME_STT_MODEL="{stt}"')
    tts = get("OPENAI_TTS_MODEL")
    if tts:
        flags.append(f'-DHEY_HOME_TTS_MODEL="{tts}"')
    voice = get("OPENAI_TTS_VOICE")
    if voice:
        flags.append(f'-DHEY_HOME_TTS_VOICE="{voice}"')

    print(" ".join(shlex.quote(f) if " " in f else f for f in flags))
    return 0


if __name__ == "__main__":
    sys.exit(main())
