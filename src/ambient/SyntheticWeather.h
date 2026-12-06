#pragma once

#include "ambient/CityWeather.h"

#include <cstddef>
#include <cstdint>
#include <string>

class WeatherTable;

// A synthetic weather pattern for bring-up, confirmed on hardware (docs/FLEX_generator_spec.md
// section 13): scrolling through the cities on the clock shows every condition and the pollen icon.
//
// For city index c (display number c + 1):
//
// * today's condition = surveyCondition(c): cities 1-132 step through every distinct
//   WeatherCondition, without wind, then with light wind, then with heavy wind; tomorrow's =
//   surveyCondition(c + 44), the same icon with the next wind level (heavy wraps to none).
//   Cities past 132 have no conditions;
// * high pollen on every fourth city, starting with city 2;
// * the name describes today's condition, then "POL" where the pollen icon should show, e.g.
//   "017 CLDY R POL", "070 CLDY LR LS LW": SUN / PC (partly cloudy) / CLDY / TSTM
//   (thunderstorm), LR / R (light rain / rain), LS / S (light snow / snow), AM / PM, LW / HW
//   (light / heavy wind), NONE = no sky icon;
// * current temperature = c °F (the encoder caps it at 126 °F);
// * forecast day d: high = 50 + 10·d °F, low = 20 + 10·d °F (today 50/20, tomorrow 60/30);
// * the fields the display doesn't use get fixed values: current condition = today's, second
//   temperature = 0 °F, calm wind, 'H' value 0.
namespace SyntheticWeather {

// Number of distinct conditions per wind level, and in all.
constexpr size_t kConditionsPerWindLevel = 44;
constexpr size_t kSurveyConditionCount = 3 * kConditionsPerWindLevel;

// UTC offset used for the test pattern's local dates: US Eastern Standard Time.
constexpr int32_t kTestPatternUTCOffsetHours = -5;

// Local calendar day (days since 1970-01-01) at `unixSeconds` in a fixed UTC offset.
int64_t localUnixDay(int64_t unixSeconds, int32_t utcOffsetHours);

// The index-th distinct condition (wrapping after kSurveyConditionCount).
WeatherCondition surveyCondition(size_t index);

// Short description of a condition, as used in the test pattern's names.
std::string describeCondition(const WeatherCondition&);

CityWeather testPatternCity(size_t cityIndex, int64_t forecastStartUnixDay);

// Fills every city of `weatherTable` with the test pattern, forecasts starting on the given local
// day.
void fillTestPattern(WeatherTable&, int64_t forecastStartUnixDay);

} // namespace SyntheticWeather
