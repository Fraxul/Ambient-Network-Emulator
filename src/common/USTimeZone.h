#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

// A US time zone's UTC offset and daylight-saving rule, looked up by the IANA name the National
// Weather Service reports for a location (e.g. "America/New_York"). Daylight saving time follows
// the US rule in force since 2007: from 2:00 local standard time on the second Sunday of March to
// 2:00 local daylight time on the first Sunday of November. Portable.
struct USTimeZone {
  int32_t standardUTCOffsetMinutes = 0; // east positive
  bool observesDaylightSavingTime = false;

  // The zones of the 50 states and the inhabited territories; nullopt for any other name.
  static std::optional<USTimeZone> fromIANAName(std::string_view);

  bool isDaylightSavingTime(int64_t unixSeconds) const;
  int32_t utcOffsetMinutes(int64_t unixSeconds) const;
};
