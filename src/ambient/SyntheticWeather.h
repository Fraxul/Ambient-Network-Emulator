#pragma once

#include "ambient/CityWeather.h"

#include <cstddef>
#include <cstdint>

class WeatherTable;

// A synthetic weather pattern for bring-up, designed so that scrolling through the cities on the
// clock reveals how the display uses each field. For city index c (0-151):
//
// * current temperature = c °F (capped at 149): identifies the slot behind each city on the
//   display (expected: display number = c + 1);
// * current condition code = c, day-0 condition = none, condition codes of days 1-7 = c: maps
//   condition codes to icons, and shows whether "today's" icon is the current or the day-0 code;
// * forecast day d: high = 50 + 10·d °F, low = 20 + 10·d °F: shows which forecast days the display
//   presents as today and tomorrow;
// * second temperature ('K') = 100 - c °F;
// * wind ('G'): speed c, direction c mod 17 (16 = calm);
// * 'H' value = c mod 22; 'I' flags = bit 0 and bit 1 of c: whichever drives the pollen icon
//   shows up as its own on/off pattern across the cities;
// * name = "TEST CITY INDEX nnn".
namespace SyntheticWeather {

// UTC offset used for the test pattern's local dates: US Eastern Standard Time.
constexpr int32_t kTestPatternUTCOffsetHours = -5;

// Local calendar day (days since 1970-01-01) at `unixSeconds` in a fixed UTC offset.
int64_t localUnixDay(int64_t unixSeconds, int32_t utcOffsetHours);

CityWeather testPatternCity(size_t cityIndex, int64_t forecastStartUnixDay);

// Fills every city of `weatherTable` with the test pattern, forecasts starting on the given local
// day.
void fillTestPattern(WeatherTable&, int64_t forecastStartUnixDay);

} // namespace SyntheticWeather
