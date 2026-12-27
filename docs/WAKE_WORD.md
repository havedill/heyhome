# Wake word: “hey jarvis”

## Current firmware
The default PlatformIO build sets `HEY_HOME_MWW=1` and runs the microWakeWord v2 **“hey jarvis”** model on TFLite Micro (`src/voice/wake_word_mww.cpp`, `src/voice/hey_jarvis_model.h`).

`src/voice/wake_word.cpp` is the energy detector used only when `HEY_HOME_MWW` is off. It is not the wake path in the default build.

## Model
The firmware ships the Apache-2.0 `hey_jarvis` model from [esphome/micro-wake-word-models](https://github.com/esphome/micro-wake-word-models). Training a different phrase means replacing that model and the detector’s expected input.

## Barge-in
While `VA_SPEAK`, mic stays open. Wake → cancel the Realtime session → listen. A transcript of `stop` / `nevermind` / `cancel` ends; else treat as a new question.
