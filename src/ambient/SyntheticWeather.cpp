#include "ambient/SyntheticWeather.h"

#include "ambient/WeatherTable.h"
#include "common/IntegerMath.h"

#include <cstdio>
#include <string>

namespace SyntheticWeather {

namespace {

  // Highest condition code the PIC passes to the display as a distinct value.
  constexpr uint32_t kHighestConditionCode = 143;

  // City blocks sweeping one candidate field each; see SyntheticWeather.h.
  constexpr size_t kHRecordSweepFirstCity = 0;
  constexpr size_t kConditionSweepFirstCity = 22;
  constexpr size_t kSecondTemperatureSweepFirstCity = 44;
  constexpr size_t kWindSweepFirstCity = 66;
  constexpr size_t kIRecordSweepFirstCity = 88;
  constexpr size_t kSweepLength = 22;
  constexpr size_t kIRecordSweepLength = 4;

  constexpr int16_t kSecondTemperatureSweepTop = 100;

  // Values that did not show the high-pollen icon in the first test pattern (city index 1).
  constexpr uint8_t kNeutralHRecordValue = 1;
  constexpr uint8_t kNeutralConditionCode = 1;
  constexpr int16_t kNeutralSecondTemperatureF = 99;
  constexpr Wind kNeutralWind{1, WindDirection::kNorthNortheast};
  constexpr bool kNeutralIRecordFirstFlag = true;
  constexpr bool kNeutralIRecordSecondFlag = false;

  bool isInSweep(size_t cityIndex, size_t firstCity, size_t length) {
    return cityIndex >= firstCity && cityIndex < firstCity + length;
  }

  uint8_t surveyConditionCode(size_t surveyIndex) {
    return surveyIndex <= kHighestConditionCode ? static_cast<uint8_t>(surveyIndex) : kNoConditionCode;
  }

} // namespace

int64_t localUnixDay(int64_t unixSeconds, int32_t utcOffsetHours) {
  return floorDivide(unixSeconds + int64_t{utcOffsetHours} * 3600, 86400);
}

CityWeather testPatternCity(size_t cityIndex, int64_t forecastStartUnixDay) {
  CityWeather weather;
  weather.forecastStartUnixDay = forecastStartUnixDay;
  const uint8_t todayCode = surveyConditionCode(2 * cityIndex);
  const uint8_t laterCode = surveyConditionCode(2 * cityIndex + 1);
  for (size_t day = 0; day < weather.days.size(); ++day) {
    DailyForecast& forecast = weather.days[day];
    forecast.highF = static_cast<int16_t>(50 + 10 * day);
    forecast.lowF = static_cast<int16_t>(20 + 10 * day);
    forecast.conditionCode = day == 0 ? todayCode : laterCode;
  }
  weather.currentTemperatureF = static_cast<int16_t>(cityIndex);

  weather.hRecordValue = kNeutralHRecordValue;
  weather.currentConditionCode = kNeutralConditionCode;
  weather.secondTemperatureF = kNeutralSecondTemperatureF;
  weather.wind = kNeutralWind;
  weather.iRecordFirstFlag = kNeutralIRecordFirstFlag;
  weather.iRecordSecondFlag = kNeutralIRecordSecondFlag;

  char text[CityWeather::kMaxNameLength + 1];
  std::snprintf(text, sizeof(text), "%03u", static_cast<unsigned>(cityIndex));
  std::string name = text;
  if (todayCode != kNoConditionCode) {
    std::snprintf(text, sizeof(text), " ICON %03u %03u", static_cast<unsigned>(todayCode), static_cast<unsigned>(laterCode));
    name += text;
  }

  text[0] = '\0';
  if (isInSweep(cityIndex, kHRecordSweepFirstCity, kSweepLength)) {
    const size_t value = cityIndex - kHRecordSweepFirstCity;
    weather.hRecordValue = static_cast<uint8_t>(value);
    std::snprintf(text, sizeof(text), " H%02u", static_cast<unsigned>(value));
  } else if (isInSweep(cityIndex, kConditionSweepFirstCity, kSweepLength)) {
    const size_t value = cityIndex - kConditionSweepFirstCity;
    weather.currentConditionCode = static_cast<uint8_t>(value);
    std::snprintf(text, sizeof(text), " C%02u", static_cast<unsigned>(value));
  } else if (isInSweep(cityIndex, kSecondTemperatureSweepFirstCity, kSweepLength)) {
    const int16_t value = static_cast<int16_t>(kSecondTemperatureSweepTop - static_cast<int16_t>(cityIndex - kSecondTemperatureSweepFirstCity));
    weather.secondTemperatureF = value;
    std::snprintf(text, sizeof(text), " K%03d", value);
  } else if (isInSweep(cityIndex, kWindSweepFirstCity, kSweepLength)) {
    const size_t value = cityIndex - kWindSweepFirstCity;
    weather.wind = Wind{static_cast<uint8_t>(value), static_cast<WindDirection>(value % 17)};
    std::snprintf(text, sizeof(text), " W%02u", static_cast<unsigned>(value));
  } else if (isInSweep(cityIndex, kIRecordSweepFirstCity, kIRecordSweepLength)) {
    const size_t value = cityIndex - kIRecordSweepFirstCity;
    weather.iRecordFirstFlag = (value & 1) != 0;
    weather.iRecordSecondFlag = (value & 2) != 0;
    std::snprintf(text, sizeof(text), " I%u%u", static_cast<unsigned>(value & 1), static_cast<unsigned>((value >> 1) & 1));
  }
  name += text;
  weather.name = name;
  return weather;
}

void fillTestPattern(WeatherTable& weatherTable, int64_t forecastStartUnixDay) {
  for (size_t city = 0; city < WeatherTable::kCityCount; ++city)
    weatherTable.setCity(city, testPatternCity(city, forecastStartUnixDay));
}

} // namespace SyntheticWeather
