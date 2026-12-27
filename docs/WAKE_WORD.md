# Wake word: “Hey Home”

## Current firmware
`wake_word_process()` is an **energy placeholder** so audio/VA bring-up works before a real model exists. It is not production-accurate.

## Target
[microWakeWord](https://github.com/kahrendt/microWakeWord) (TFLite Micro), trained on synthetic TTS for **“hey home”**.

## Training outline
1. Generate positive clips with Piper/Coqui/OpenAI TTS saying “hey home” (varied speakers/speeds/noise).
2. Collect negatives: room noise, TV, other phrases.
3. Train with microWakeWord’s published pipeline; export `.tflite`.
4. Replace `src/voice/wake_word.cpp` invoke path with the model; keep AEC-cleaned 16 kHz mono input.
5. Measure false accepts/hour (quiet, TV on, while speaking) and detection distance.

## Barge-in
While `VA_SPEAK`, mic stays open. Wake → cancel the Realtime session → listen. A transcript of `stop` / `nevermind` / `cancel` ends; else treat as a new question.
