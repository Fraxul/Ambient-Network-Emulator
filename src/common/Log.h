#pragma once

// Minimal logging shim so the portable code (FLEX encoding, Ambient records, scheduling) can be
// built both for the ESP32 and as a host-side test program.

#ifdef ESP_PLATFORM

#include "esp_log.h"

#define LOG_ERROR(tag, format, ...) ESP_LOGE(tag, format, ##__VA_ARGS__)
#define LOG_WARNING(tag, format, ...) ESP_LOGW(tag, format, ##__VA_ARGS__)
#define LOG_INFO(tag, format, ...) ESP_LOGI(tag, format, ##__VA_ARGS__)
#define LOG_DEBUG(tag, format, ...) ESP_LOGD(tag, format, ##__VA_ARGS__)

#else

#include <cstdio>

// Host build: log to stderr so that program output on stdout stays machine-readable.

#define LOG_ERROR(tag, format, ...) std::fprintf(stderr, "E (%s) " format "\n", tag, ##__VA_ARGS__)
#define LOG_WARNING(tag, format, ...) std::fprintf(stderr, "W (%s) " format "\n", tag, ##__VA_ARGS__)
#define LOG_INFO(tag, format, ...) std::fprintf(stderr, "I (%s) " format "\n", tag, ##__VA_ARGS__)
#define LOG_DEBUG(tag, format, ...) \
  do {                              \
  } while (false)

#endif
