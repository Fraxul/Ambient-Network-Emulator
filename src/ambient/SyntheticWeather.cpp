#include "ambient/SyntheticWeather.h"

#include "ambient/WeatherTable.h"
#include "common/IntegerMath.h"

#include <algorithm>
#include <cstdio>

namespace SyntheticWeather {

int64_t localUnixDay(int64_t unixSeconds, int32_t utcOffsetHours) {
  return floorDivide(unixSeconds + int64_t{utcOffsetHours} * 3600, 86400);
}

CityWeather testPatternCity(size_t cityIndex, int64_t forecastStartUnixDay) {
  const int16_t index = static_cast<int16_t>(cityIndex);
  const uint8_t code = static_cast<uint8_t>(cityIndex);

  CityWeather weather;
  weather.forecastStartUnixDay = forecastStartUnixDay;
  for (size_t day = 0; day < weather.days.size(); ++day) {
    DailyForecast& forecast = weather.days[day];
    forecast.highF = static_cast<int16_t>(50 + 10 * day);
    forecast.lowF = static_cast<int16_t>(20 + 10 * day);
    forecast.conditionCode = day == 0 ? kNoConditionCode : code;
  }
  weather.currentTemperatureF = std::min<int16_t>(index, 149);
  weather.currentConditionCode = code;
  weather.secondTemperatureF = static_cast<int16_t>(100 - index);
  weather.wind = Wind{static_cast<uint8_t>(cityIndex), static_cast<WindDirection>(cityIndex % 17)};
  weather.hRecordValue = static_cast<uint8_t>(cityIndex % 22);
  weather.iRecordFirstFlag = (cityIndex & 1) != 0;
  weather.iRecordSecondFlag = (cityIndex & 2) != 0;

  char name[CityWeather::kMaxNameLength + 1];
  std::snprintf(name, sizeof(name), "TEST CITY INDEX %03u", static_cast<unsigned>(cityIndex));
  weather.name = name;
  return weather;
}

void fillTestPattern(WeatherTable& weatherTable, int64_t forecastStartUnixDay) {
  for (size_t city = 0; city < WeatherTable::kCityCount; ++city)
    weatherTable.setCity(city, testPatternCity(city, forecastStartUnixDay));
}

} // namespace SyntheticWeather
