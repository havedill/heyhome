# Cloud harness — OpenAI (single API key)

## Decision
One `OPENAI_API_KEY` for STT + LLM + TTS (see README). Cursor/Groq/Deepgram not required.

## Spike
```bash
set -a && source config/secrets.env && set +a
python3 scripts/spike_openai_harness.py --n 10 --tts
```

Target: median chat TTFT **&lt; 3 s**.

### Note (2026-03-15 agent run)
Key was present and accepted by the API; a burst of requests returned **HTTP 429** (rate limit / tier). Re-run locally after a short wait. Auth path is validated; treat architecture as **GO** once a clean median is logged here.
