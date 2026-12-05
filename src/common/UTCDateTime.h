#pragma once

#include <cstdint>

// Broken-down UTC calendar time (proleptic Gregorian calendar). Independent of the C library's
// time-zone handling so it behaves identically on the ESP32 and on the host.
struct UTCDateTime {
  int32_t year;
  uint8_t month; // 1-12
  uint8_t day; // 1-31
  uint8_t hour; // 0-23
  uint8_t minute; // 0-59
  uint8_t second; // 0-59

  static UTCDateTime fromUnixSeconds(int64_t unixSeconds);
  int64_t toUnixSeconds() const;
};
