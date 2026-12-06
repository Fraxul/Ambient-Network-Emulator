#pragma once

#include "ambient/CityWeather.h"

#include <cstddef>
#include <cstdint>

class WeatherTable;

// A synthetic weather pattern for bring-up: scrolling through the cities on the clock surveys how
// the display uses each field. Display city number N shows city index c = N - 1 (confirmed on
// hardware with the first pattern, as was "today" = forecast day 0, icon included).
//
// For city index c (0-151):
//
// * current temperature = c °F (the encoder caps it at 126 °F);
// * forecast day d: high = 50 + 10·d °F, low = 20 + 10·d °F (today 50/20, tomorrow 60/30);
// * condition codes: today (day 0) = 2c, tomorrow and later days = 2c + 1, so cities 1-72 show
//   every raw code 0-143 once (codes past 143 are sent as "none");
// * one candidate field for the high-pollen icon is swept per block of cities while the others
//   hold values that did not show the icon in the first pattern:
//     c  0-21: 'H' value = c                       (others: H 1)
//     c 22-43: current condition code = c - 22     (others: 1)
//     c 44-65: second temperature ('K') = 144 - c  (others: 99 °F)
//     c 66-87: wind speed = c - 66, direction (c - 66) mod 17  (others: speed 1, NNE)
//     c 88-91: 'I' flags = bits 0 and 1 of c - 88  (others: first set, second clear)
// * name = city index, the two condition codes shown, and the swept field's value, e.g.
//   "017 ICON 034 035 H17", "070 ICON 140 141 W04", "100".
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
