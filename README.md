# Hey Home

ESP32-S3 voice + weather LED matrix. Wake phrase **“Hey Home”**. One **OpenAI** API key for Realtime voice.

## Hardware
See [docs/WIRING.md](docs/WIRING.md), [docs/HARDWARE.md](docs/HARDWARE.md), and [docs/SHOPPING.md](docs/SHOPPING.md).

## Secrets
```bash
cp config/secrets.env.example config/secrets.env
# edit: WIFI_*, OPENAI_API_KEY, HOME_*, NEWS_FEED_*, models/voice
```

## Latency spike (laptop)
```bash
set -a && source config/secrets.env && set +a
python3 scripts/spike_openai_harness.py --n 10 --tts
```

## Firmware (PlatformIO)
```bash
cd firmware/hey_home
~/.platformio/penv/bin/pio run -e esp32-s3-n16r8
~/.platformio/penv/bin/pio run -e esp32-s3-n16r8 -t upload
~/.platformio/penv/bin/pio device monitor
```

### WiFi OTA
First flash is still USB. Set `OTA_PASSWORD` in `config/secrets.env`, rebuild/upload once over USB, then:

```bash
set -a && source config/secrets.env && set +a
cd firmware/hey_home
PLATFORMIO_UPLOAD_FLAGS="--auth=$OTA_PASSWORD" \
  ~/.platformio/penv/bin/pio run -e esp32-s3-n16r8-ota -t upload \
  --upload-port <ip-or-hey-home.local>
```

`pio run` has no `--upload-flags` option; the auth flag must go through `PLATFORMIO_UPLOAD_FLAGS`. An OTA upload takes under a minute on a good link, up to ~15 minutes on a lossy one; let it run (the OTA env waits 60 s per chunk, see `scripts/patient_espota.py`). mDNS (`hey-home.local`) can be flaky — use the IP from the serial boot log if needed. Empty `OTA_PASSWORD` disables the OTA listener.

Intent unit tests (host):
```bash
cd firmware/hey_home
g++ -std=c++17 -DHEY_HOME_NATIVE=1 -I include \
  src/intents/intent_parse.cpp src/native_tests.cpp -o /tmp/hey_intents \
  && /tmp/hey_intents
```

## Cloud stack
One Realtime WebSocket per wake (`OPENAI_REALTIME_MODEL`, default `gpt-realtime-mini`).
Input transcription is `OPENAI_REALTIME_TRANSCRIBE_MODEL` (default `gpt-4o-mini-transcribe`).
Server VAD ends the turn, reply audio plays as it streams, and the mic stays open
`HEY_HOME_FOLLOWUP_MS` (8 s) after each reply for a follow-up without the wake word.
Web search runs server-side via Parallel's keyless MCP (`https://mcp.parallel.ai/mcp`).
Local intents still run first: a reply is requested on turn end but only played once
the transcript is known not to be a local command.

```bash
python3 scripts/spike_realtime.py --n 5 --spec   # laptop: Realtime latency
```

Laptop numbers, end of speech to first reply audio (Dec 2026): realtime 1.1 s plain / 2.4 s web search.

Local intents (no LLM): volume, timers/alarms, DND/night, news brief trigger, time/weather/indoor queries, stop/nevermind.

LLM device tools: `set_volume`, `set_home` (geocode + panel weather), `set_timezone` (US names or POSIX TZ). Home place/lat/lon/tz persist in NVS.

## Wake word
Energy placeholder for bench; train microWakeWord per [docs/WAKE_WORD.md](docs/WAKE_WORD.md).
