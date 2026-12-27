#pragma once
// Timestamped serial log: [  12345] tag: message
#ifndef HEY_HOME_NATIVE
#include <Arduino.h>
#define HH_LOG(tag, fmt, ...) Serial.printf("[%7lu] " tag ": " fmt "\n", (unsigned long)millis(), ##__VA_ARGS__)
#else
#define HH_LOG(tag, fmt, ...) ((void)0)
#endif
