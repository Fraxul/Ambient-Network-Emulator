#include "weather/NWSResponseParsers.h"

#include "common/UTCDateTime.h"

#include <cmath>
#include <cstdlib>

namespace {

using ValueType = JSONStreamParser::ValueType;

bool isDigit(char c) { return c >= '0' && c <= '9'; }

// Reads exactly `digitCount` digits at `position`, advancing it.
bool readDigits(std::string_view text, size_t& position, size_t digitCount, int32_t& outValue) {
  if (position + digitCount > text.size())
    return false;
  int32_t value = 0;
  for (size_t i = 0; i < digitCount; ++i) {
    const char c = text[position + i];
    if (!isDigit(c))
      return false;
    value = value * 10 + (c - '0');
  }
  position += digitCount;
  outValue = value;
  return true;
}

bool expectCharacter(std::string_view text, size_t& position, char expected) {
  if (position >= text.size() || text[position] != expected)
    return false;
  ++position;
  return true;
}

std::optional<double> parseNumber(ValueType type, const std::string& text) {
  if (type != ValueType::kNumber)
    return std::nullopt;
  char* end = nullptr;
  const double value = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || !std::isfinite(value))
    return std::nullopt;
  return value;
}

std::optional<int16_t> roundedTemperature(double degreesF) {
  if (degreesF < -200 || degreesF > 200)
    return std::nullopt;
  return static_cast<int16_t>(std::lround(degreesF));
}

constexpr size_t kMaxShortForecastLength = 64;

} // namespace

namespace NWS {

bool parseTime(std::string_view text, int64_t& outUnixSeconds, int32_t& outUTCOffsetMinutes) {
  size_t position = 0;
  int32_t year = 0;
  int32_t month = 0;
  int32_t day = 0;
  int32_t hour = 0;
  int32_t minute = 0;
  int32_t second = 0;
  if (!readDigits(text, position, 4, year) || !expectCharacter(text, position, '-') || !readDigits(text, position, 2, month) || !expectCharacter(text, position, '-') || !readDigits(text, position, 2, day) || !expectCharacter(text, position, 'T') || !readDigits(text, position, 2, hour) || !expectCharacter(text, position, ':') || !readDigits(text, position, 2, minute) || !expectCharacter(text, position, ':') || !readDigits(text, position, 2, second))
    return false;
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60)
    return false;
  // Fractional seconds are dropped.
  if (position < text.size() && text[position] == '.') {
    ++position;
    while (position < text.size() && isDigit(text[position]))
      ++position;
  }

  int32_t offsetMinutes = 0;
  if (position < text.size() && text[position] == 'Z') {
    ++position;
  } else if (position < text.size() && (text[position] == '+' || text[position] == '-')) {
    const bool isNegative = text[position] == '-';
    ++position;
    int32_t offsetHours = 0;
    int32_t offsetMinutesPart = 0;
    if (!readDigits(text, position, 2, offsetHours) || !expectCharacter(text, position, ':') || !readDigits(text, position, 2, offsetMinutesPart))
      return false;
    offsetMinutes = (offsetHours * 60 + offsetMinutesPart) * (isNegative ? -1 : 1);
  } else {
    return false;
  }
  if (position != text.size())
    return false;

  const UTCDateTime localTime{year, static_cast<uint8_t>(month), static_cast<uint8_t>(day), static_cast<uint8_t>(hour), static_cast<uint8_t>(minute), static_cast<uint8_t>(second)};
  outUnixSeconds = localTime.toUnixSeconds() - int64_t{offsetMinutes} * 60;
  outUTCOffsetMinutes = offsetMinutes;
  return true;
}

uint16_t parseWindSpeedMPH(std::string_view text) {
  uint32_t largest = 0;
  uint32_t value = 0;
  bool isInNumber = false;
  for (const char c : text) {
    if (isDigit(c)) {
      value = isInNumber ? value * 10 + static_cast<uint32_t>(c - '0') : static_cast<uint32_t>(c - '0');
      isInNumber = true;
      if (value > 1000)
        value = 1000;
    } else {
      if (isInNumber && value > largest)
        largest = value;
      isInNumber = false;
    }
  }
  if (isInNumber && value > largest)
    largest = value;
  if (text.find("km/h") != std::string_view::npos)
    largest = (largest * 621 + 500) / 1000;
  return static_cast<uint16_t>(largest);
}

std::string iconPath(std::string_view iconURL) {
  constexpr std::string_view kLandPrefix = "/icons/land/";
  const size_t prefix = iconURL.find(kLandPrefix);
  if (prefix != std::string_view::npos)
    iconURL.remove_prefix(prefix + kLandPrefix.size());
  const size_t query = iconURL.find('?');
  if (query != std::string_view::npos)
    iconURL = iconURL.substr(0, query);
  return std::string(iconURL);
}

} // namespace NWS

// ---- NWSPointParser ----

bool NWSPointParser::handleValue(const JSONStreamParser& parser, ValueType type, const std::string& text) {
  if (parser.matchesPath({"detail"}) && type == ValueType::kString) {
    m_errorDetail = text;
    return true;
  }
  if (type != ValueType::kString)
    return true;
  if (parser.matchesPath({"properties", "forecast"}))
    m_point.forecastURL = text;
  else if (parser.matchesPath({"properties", "forecastHourly"}))
    m_point.hourlyForecastURL = text;
  else if (parser.matchesPath({"properties", "gridId"}))
    m_point.gridID = text;
  else if (parser.matchesPath({"properties", "timeZone"}))
    m_point.timeZone = text;
  else if (parser.matchesPath({"properties", "relativeLocation", "properties", "city"}))
    m_point.city = text;
  else if (parser.matchesPath({"properties", "relativeLocation", "properties", "state"}))
    m_point.state = text;
  return true;
}

// ---- NWSForecastParser ----

NWSForecastParser::NWSForecastParser(size_t maxPeriodCount) :
  m_maxPeriodCount(maxPeriodCount) {}

bool NWSForecastParser::handleContainerStart(const JSONStreamParser& parser, bool isArray) {
  if (!isArray && parser.matchesPath({"properties", "periods", JSONStreamParser::kAnyElement})) {
    m_period = NWSForecastPeriod();
    m_hasValidTimes = true;
    m_temperature.reset();
    m_isTemperatureCelsius = false;
  }
  return true;
}

bool NWSForecastParser::handleContainerEnd(const JSONStreamParser& parser, bool isArray) {
  if (isArray || !parser.matchesPath({"properties", "periods", JSONStreamParser::kAnyElement}))
    return true;
  if (m_temperature)
    m_period.temperatureF = roundedTemperature(m_isTemperatureCelsius ? *m_temperature * 9 / 5 + 32 : *m_temperature);
  if (m_hasValidTimes && m_period.endUnixSeconds > m_period.startUnixSeconds)
    m_periods.push_back(std::move(m_period));
  return m_periods.size() < m_maxPeriodCount;
}

bool NWSForecastParser::handleValue(const JSONStreamParser& parser, ValueType type, const std::string& text) {
  if (parser.matchesPath({"detail"}) && type == ValueType::kString) {
    m_errorDetail = text;
    return true;
  }
  // Fields of a period: properties.periods[i].<field>, and the value of
  // properties.periods[i].probabilityOfPrecipitation.
  const size_t depth = parser.depth();
  if (depth < 4 || parser.pathElement(0) != "properties" || parser.pathElement(1) != "periods")
    return true;
  const std::string& field = parser.pathElement(3);

  if (depth == 5) {
    if (field == "probabilityOfPrecipitation" && parser.pathElement(4) == "value") {
      const std::optional<double> chance = parseNumber(type, text);
      if (chance && *chance >= 0 && *chance <= 100)
        m_period.precipitationChance = static_cast<uint8_t>(std::lround(*chance));
    }
    return true;
  }
  if (depth != 4)
    return true;

  if (field == "startTime" || field == "endTime") {
    int64_t unixSeconds = 0;
    int32_t offsetMinutes = 0;
    if (type != ValueType::kString || !NWS::parseTime(text, unixSeconds, offsetMinutes)) {
      m_hasValidTimes = false;
      return true;
    }
    if (field == "startTime") {
      m_period.startUnixSeconds = unixSeconds;
      m_period.utcOffsetMinutes = offsetMinutes;
    } else {
      m_period.endUnixSeconds = unixSeconds;
    }
  } else if (field == "isDaytime") {
    m_period.isDaytime = type == ValueType::kBoolean && text == "true";
  } else if (field == "temperature") {
    m_temperature = parseNumber(type, text);
  } else if (field == "temperatureUnit") {
    m_isTemperatureCelsius = type == ValueType::kString && text == "C";
  } else if (type != ValueType::kString) {
    return true;
  } else if (field == "windSpeed") {
    m_period.windSpeedMPH = NWS::parseWindSpeedMPH(text);
  } else if (field == "windDirection") {
    m_period.windDirection = text;
  } else if (field == "icon") {
    m_period.icon = NWS::iconPath(text);
  } else if (field == "shortForecast") {
    m_period.shortForecast = text.substr(0, kMaxShortForecastLength);
  }
  return true;
}
