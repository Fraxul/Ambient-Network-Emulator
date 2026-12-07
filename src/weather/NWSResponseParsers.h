#pragma once

#include "common/JSONStreamParser.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Readers for the National Weather Service API responses the weather client uses
// (https://www.weather.gov/documentation/services-web-api), requested as application/geo+json.
// Each is a JSONStreamParser::Handler that keeps only the fields it needs. Portable.

// What /points/{latitude},{longitude} says about a location.
struct NWSPoint {
  std::string forecastURL; // 12-hour periods
  std::string hourlyForecastURL;
  std::string gridID; // forecast office, e.g. "BGM"
  std::string timeZone; // IANA name, e.g. "America/New_York"
  std::string city; // nearest place, e.g. "Mountain Top"
  std::string state; // e.g. "PA"
};

// One period of a forecast: 12 hours (day or night) in /forecast, one hour in /forecast/hourly.
struct NWSForecastPeriod {
  int64_t startUnixSeconds = 0;
  int64_t endUnixSeconds = 0;
  int32_t utcOffsetMinutes = 0; // local offset at the start, as the API gives it
  bool isDaytime = false;
  std::optional<int16_t> temperatureF;
  std::optional<uint8_t> precipitationChance; // percent
  uint16_t windSpeedMPH = 0; // the top of the range ("14 to 17 mph" -> 17)
  std::string windDirection; // compass point, e.g. "SE"; empty when calm
  std::string icon; // the icon URL's path after "/icons/land/", e.g. "day/rain_showers,40/bkn"
  std::string shortForecast; // e.g. "Chance Rain Showers then Partly Sunny"
};

namespace NWS {

// "2026-12-06T20:00:00-05:00" (or "...Z") -> Unix time and the UTC offset in minutes.
bool parseTime(std::string_view, int64_t& outUnixSeconds, int32_t& outUTCOffsetMinutes);

// "14 to 17 mph", "5 mph", "20 km/h" -> the largest speed, in mph.
uint16_t parseWindSpeedMPH(std::string_view);

// "https://api.weather.gov/icons/land/day/rain_showers,40/bkn?size=medium" ->
// "day/rain_showers,40/bkn".
std::string iconPath(std::string_view iconURL);

} // namespace NWS

// Error responses (application/problem+json) have a "detail" message, which both readers keep.
class NWSPointParser final : public JSONStreamParser::Handler {
public:
  bool handleValue(const JSONStreamParser&, JSONStreamParser::ValueType, const std::string& text) override;

  const NWSPoint& point() const { return m_point; }
  // Whether the response had what the weather client needs: both forecast URLs.
  bool isComplete() const { return !m_point.forecastURL.empty() && !m_point.hourlyForecastURL.empty(); }
  const std::string& errorDetail() const { return m_errorDetail; }

private:
  NWSPoint m_point;
  std::string m_errorDetail;
};

class NWSForecastParser final : public JSONStreamParser::Handler {
public:
  // Stops the parser (JSONStreamParser::Status::kStopped) once `maxPeriodCount` periods are read.
  explicit NWSForecastParser(size_t maxPeriodCount);

  bool handleValue(const JSONStreamParser&, JSONStreamParser::ValueType, const std::string& text) override;
  bool handleContainerStart(const JSONStreamParser&, bool isArray) override;
  bool handleContainerEnd(const JSONStreamParser&, bool isArray) override;

  // Periods in the order received (chronological), skipping any without valid times.
  std::vector<NWSForecastPeriod>& periods() { return m_periods; }
  const std::string& errorDetail() const { return m_errorDetail; }

private:
  size_t m_maxPeriodCount;
  std::vector<NWSForecastPeriod> m_periods;
  NWSForecastPeriod m_period; // the period being read
  bool m_hasValidTimes = false;
  std::optional<double> m_temperature;
  bool m_isTemperatureCelsius = false;
  std::string m_errorDetail;
};
