#pragma once

#include "ambient/CityWeather.h"
#include "weather/NWSResponseParsers.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Turns National Weather Service forecasts into what the Flurry can show. Portable.
namespace NWSConversion {

// Wind icon thresholds, against the top of a period's sustained wind range. They match the NWS's
// "breezy" and "windy".
constexpr uint16_t kLightWindMPH = 15;
constexpr uint16_t kHeavyWindMPH = 25;

// Rain and snow get the "light" icon when the chance of precipitation is below this (the forecast
// doesn't give intensity).
constexpr uint8_t kPlainPrecipitationChance = 50;

// Display condition for an NWS icon path ("day/rain_showers,40/bkn"; see NWS::iconPath()). The
// icon names the weather in the first and, after a '/', the second part of the period; with
// `shouldUseDayParts`, precipitation in only one part shows with "am" or "pm".
// `precipitationChance` is the period's, used for parts that don't give their own.
WeatherCondition conditionFromIcon(std::string_view icon, std::optional<uint8_t> precipitationChance, uint16_t windSpeedMPH, bool shouldUseDayParts);

// "SE" -> WindDirection::kSoutheast; empty or unknown -> kCalm.
WindDirection windDirectionFromCompass(std::string_view);

// The place as text for the clock: "MOUNTAIN TOP PA" (upper case, characters 0x20-0x7D, at most
// CityWeather::kMaxNameLength).
std::string displayName(const NWSPoint&);

// A forecast's short text for the clock's text line, in the same form. Texts that don't fit are
// shortened with NWS-style abbreviations, one kind at a time until they do ("Slight Chance Rain And
// Snow Showers" -> "SLGT CHC RAIN/SNOW SHWRS"), then cut after the last whole word that fits.
std::string displayText(std::string_view shortForecast);

// The weather as of `unixSeconds` at a location whose local time is UTC + `utcOffsetMinutes`.
//
// * Forecast day 0 is the local date at `unixSeconds`. A day's high and icon come from its daytime
//   12-hour period, its low from the night period that follows ("Monday" and "Monday Night").
// * In the evening the forecast no longer has today's daytime period, and right after midnight it
//   still has last night's: values missing for a date are taken from `previous` (the weather
//   built earlier, if any) when it has that date. Failing that, today's icon comes from tonight's
//   period.
// * Current temperature, condition and wind come from the hourly period containing `unixSeconds`,
//   and so does the text line (the 'J' "city name"): displayText() of its short forecast. Without
//   such a period the current temperature is missing (the clock then shows "PLS WAIT" in place of
//   the text) and the text is `fallbackName`.
// * Pollen is reported as not high: the NWS doesn't forecast it.
CityWeather buildCityWeather(const std::string& fallbackName, const std::vector<NWSForecastPeriod>& forecastPeriods, const std::vector<NWSForecastPeriod>& hourlyPeriods, int64_t unixSeconds, int32_t utcOffsetMinutes, const CityWeather* previous);

} // namespace NWSConversion
