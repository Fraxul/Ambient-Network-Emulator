#pragma once

#include "ambient/CityWeather.h"

#include <cstddef>
#include <cstdint>
#include <string>

class WeatherTable;

// Synthetic weather patterns for bring-up: scrolling through the cities on the clock checks how
// the display uses each field (docs/FLEX_generator_spec.md section 13). In all of them, city index
// c is display number c + 1 and forecast day d has high = 50 + 10·d °F, low = 20 + 10·d °F (today
// 50/20, tomorrow 60/30).
namespace SyntheticWeather {

enum class TestPattern : uint8_t {
  // Every condition, checked on hardware:
  // * today's condition = surveyCondition(c): cities 1-132 step through every distinct
  //   WeatherCondition, without wind, then with light wind, then with heavy wind; tomorrow's =
  //   surveyCondition(c + 44), the same icon with the next wind level (heavy wraps to none).
  //   Cities past 132 have no conditions;
  // * the name describes today's condition, e.g. "017 CLDY R", "070 CLDY LR LS LW":
  //   SUN / PC (partly cloudy) / CLDY / TSTM (thunderstorm), LR / R (light rain / rain), LS / S
  //   (light snow / snow), AM / PM, LW / HW (light / heavy wind), NONE = no sky icon;
  // * current temperature = c °F (the encoder caps it at 126 °F);
  // * other fields: current condition = today's, second temperature 0 °F, calm wind, 'H' 0,
  //   pollen flags (0, 1) on every fourth city starting with city 2, otherwise (0, 0).
  kConditionSurvey,

  // Which fields drive the high-pollen icon. Cities 1-48 form 12 rows of 4; within a row the
  // pollen flags (first, second) are 00, 01, 10, 11, and each row changes one or more of the other
  // fields from a base (H 0, second temperature 0 °F, wind 0 calm, current condition 1):
  //   row  1 "BASE"         row  5 "K099"          row  9 "OLD NEUTRAL" (H 1, K 99, wind 1 NNE)
  //   row  2 "H01"          row  6 "W01 NNE"       row 10 "LIKE CITY 3"  (H 2, K 98, wind 2 NE, cond 2)
  //   row  3 "H10"          row  7 "W00 N"         row 11 "LIKE CITY 11" (H 10, K 90, wind 10 SW, cond 10)
  //   row  4 "H21"          row  8 "W10 CALM"      row 12 "LIKE CITY 1"  (H 0, K 100, wind 0 N, cond 0)
  // Names read "<index> F<first><second> <row label>", e.g. "009 F01 H10". Cities 49-152 use the
  // "OLD NEUTRAL" fields with flags 10, which showed no icon before. Every city: today sunny,
  // tomorrow cloudy, current temperature 50 °F.
  kPollenExperiment,
};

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

CityWeather testPatternCity(TestPattern, size_t cityIndex, int64_t forecastStartUnixDay);

// Fills every city of `weatherTable` with a test pattern, forecasts starting on the given local
// day.
void fillTestPattern(WeatherTable&, TestPattern, int64_t forecastStartUnixDay);

} // namespace SyntheticWeather
