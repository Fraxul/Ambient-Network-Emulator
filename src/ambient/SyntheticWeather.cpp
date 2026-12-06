#include "ambient/SyntheticWeather.h"

#include "ambient/AmbientRecords.h"
#include "ambient/WeatherTable.h"
#include "common/IntegerMath.h"

#include <cstdio>

namespace SyntheticWeather {

namespace {

  constexpr size_t kPollenCityPeriod = 4;
  constexpr size_t kFirstPollenCity = 1;

  // Icons that combine with a day part, in WeatherIcon order.
  constexpr WeatherIcon kFirstDayPartIcon = WeatherIcon::kPartlyCloudy;
  constexpr size_t kDayPartIconCount = static_cast<size_t>(WeatherIcon::kThunderstormRain) - static_cast<size_t>(kFirstDayPartIcon) + 1;
  constexpr size_t kDayPartCount = 3;
  static_assert(2 + kDayPartIconCount * kDayPartCount == kConditionsPerWindLevel);

  const char* describeIcon(WeatherIcon icon) {
    switch (icon) {
      case WeatherIcon::kNone: return "NONE";
      case WeatherIcon::kSunny: return "SUN";
      case WeatherIcon::kPartlyCloudy: return "PC";
      case WeatherIcon::kCloudy: return "CLDY";
      case WeatherIcon::kPartlyCloudyLightRain: return "PC LR";
      case WeatherIcon::kPartlyCloudyRain: return "PC R";
      case WeatherIcon::kCloudyLightRain: return "CLDY LR";
      case WeatherIcon::kCloudyRain: return "CLDY R";
      case WeatherIcon::kCloudyLightSnow: return "CLDY LS";
      case WeatherIcon::kCloudySnow: return "CLDY S";
      case WeatherIcon::kCloudyLightRainLightSnow: return "CLDY LR LS";
      case WeatherIcon::kCloudyRainSnow: return "CLDY R S";
      case WeatherIcon::kCloudyRainLightSnow: return "CLDY R LS";
      case WeatherIcon::kCloudyLightRainSnow: return "CLDY LR S";
      case WeatherIcon::kThunderstormLightRain: return "TSTM LR";
      case WeatherIcon::kThunderstormRain: return "TSTM R";
    }
    return "?";
  }

} // namespace

int64_t localUnixDay(int64_t unixSeconds, int32_t utcOffsetHours) {
  return floorDivide(unixSeconds + int64_t{utcOffsetHours} * 3600, 86400);
}

WeatherCondition surveyCondition(size_t index) {
  index %= kSurveyConditionCount;
  WeatherCondition condition;
  condition.wind = static_cast<WindIcon>(index / kConditionsPerWindLevel);
  const size_t withinLevel = index % kConditionsPerWindLevel;
  if (withinLevel < 2) {
    condition.icon = withinLevel == 0 ? WeatherIcon::kNone : WeatherIcon::kSunny;
    return condition;
  }
  const size_t combination = withinLevel - 2;
  condition.icon = static_cast<WeatherIcon>(static_cast<size_t>(kFirstDayPartIcon) + combination / kDayPartCount);
  condition.dayPart = static_cast<DayPart>(combination % kDayPartCount);
  return condition;
}

std::string describeCondition(const WeatherCondition& condition) {
  std::string text = describeIcon(condition.icon);
  if (condition.icon != WeatherIcon::kNone && condition.icon != WeatherIcon::kSunny) {
    if (condition.dayPart == DayPart::kMorning)
      text += " AM";
    else if (condition.dayPart == DayPart::kAfternoon)
      text += " PM";
  }
  if (condition.wind == WindIcon::kLight)
    text += " LW";
  else if (condition.wind == WindIcon::kHeavy)
    text += " HW";
  return text;
}

namespace {

  // Forecast temperatures shared by all patterns, with the given condition codes.
  CityWeather patternCity(int64_t forecastStartUnixDay, uint8_t todayCode, uint8_t laterCode) {
    CityWeather weather;
    weather.forecastStartUnixDay = forecastStartUnixDay;
    for (size_t day = 0; day < weather.days.size(); ++day) {
      DailyForecast& forecast = weather.days[day];
      forecast.highF = static_cast<int16_t>(50 + 10 * day);
      forecast.lowF = static_cast<int16_t>(20 + 10 * day);
      forecast.conditionCode = day == 0 ? todayCode : laterCode;
    }
    return weather;
  }

  std::string cityNumber(size_t cityIndex) {
    char number[8];
    std::snprintf(number, sizeof(number), "%03u", static_cast<unsigned>(cityIndex));
    return number;
  }

  CityWeather conditionSurveyCity(size_t cityIndex, int64_t forecastStartUnixDay) {
    const bool hasConditions = cityIndex < kSurveyConditionCount;
    const WeatherCondition today = surveyCondition(cityIndex);
    const uint8_t todayCode = hasConditions ? AmbientRecords::conditionCode(today) : kNoConditionCode;
    const uint8_t laterCode = hasConditions ? AmbientRecords::conditionCode(surveyCondition(cityIndex + kConditionsPerWindLevel)) : kNoConditionCode;

    CityWeather weather = patternCity(forecastStartUnixDay, todayCode, laterCode);
    weather.currentTemperatureF = static_cast<int16_t>(cityIndex);
    weather.pollenFlags = PollenFlags{false, cityIndex % kPollenCityPeriod == kFirstPollenCity};
    weather.name = cityNumber(cityIndex);
    if (hasConditions)
      weather.name += " " + describeCondition(today);

    weather.currentConditionCode = todayCode;
    weather.secondTemperatureF = static_cast<int16_t>(0);
    weather.wind = Wind{0, WindDirection::kCalm};
    weather.hRecordValue = uint8_t{0};
    return weather;
  }

  struct PollenExperimentRow {
    const char* label;
    uint8_t hRecordValue;
    int16_t secondTemperatureF;
    Wind wind;
    uint8_t currentConditionCode;
  };

  // See TestPattern::kPollenExperiment.
  // clang-format off
  constexpr PollenExperimentRow kPollenExperimentRows[] = {
    {"BASE",          0,   0, { 0, WindDirection::kCalm},           1},
    {"H01",           1,   0, { 0, WindDirection::kCalm},           1},
    {"H10",          10,   0, { 0, WindDirection::kCalm},           1},
    {"H21",          21,   0, { 0, WindDirection::kCalm},           1},
    {"K099",          0,  99, { 0, WindDirection::kCalm},           1},
    {"W01 NNE",       0,   0, { 1, WindDirection::kNorthNortheast}, 1},
    {"W00 N",         0,   0, { 0, WindDirection::kNorth},          1},
    {"W10 CALM",      0,   0, {10, WindDirection::kCalm},           1},
    {"OLD NEUTRAL",   1,  99, { 1, WindDirection::kNorthNortheast}, 1},
    {"LIKE CITY 3",   2,  98, { 2, WindDirection::kNortheast},      2},
    {"LIKE CITY 11", 10,  90, {10, WindDirection::kSouthwest},     10},
    {"LIKE CITY 1",   0, 100, { 0, WindDirection::kNorth},          0},
  };
  // clang-format on
  constexpr size_t kPollenFlagCombinationCount = 4;
  constexpr size_t kOldNeutralRow = 8;

  CityWeather pollenExperimentCity(size_t cityIndex, int64_t forecastStartUnixDay) {
    constexpr size_t kRowCount = sizeof(kPollenExperimentRows) / sizeof(kPollenExperimentRows[0]);
    const size_t rowIndex = cityIndex / kPollenFlagCombinationCount;
    const bool isInExperiment = rowIndex < kRowCount;
    const PollenExperimentRow& row = kPollenExperimentRows[isInExperiment ? rowIndex : kOldNeutralRow];
    const size_t combination = isInExperiment ? cityIndex % kPollenFlagCombinationCount : 2;
    const PollenFlags flags{(combination & 2) != 0, (combination & 1) != 0};

    const uint8_t sunny = AmbientRecords::conditionCode({WeatherIcon::kSunny, DayPart::kAllDay, WindIcon::kNone});
    const uint8_t cloudy = AmbientRecords::conditionCode({WeatherIcon::kCloudy, DayPart::kAllDay, WindIcon::kNone});
    CityWeather weather = patternCity(forecastStartUnixDay, sunny, cloudy);
    weather.currentTemperatureF = static_cast<int16_t>(50);
    weather.pollenFlags = flags;
    weather.currentConditionCode = row.currentConditionCode;
    weather.secondTemperatureF = row.secondTemperatureF;
    weather.wind = row.wind;
    weather.hRecordValue = row.hRecordValue;

    weather.name = cityNumber(cityIndex);
    if (isInExperiment) {
      weather.name += flags.first ? " F1" : " F0";
      weather.name += flags.second ? "1 " : "0 ";
      weather.name += row.label;
    }
    return weather;
  }

} // namespace

CityWeather testPatternCity(TestPattern testPattern, size_t cityIndex, int64_t forecastStartUnixDay) {
  switch (testPattern) {
    case TestPattern::kConditionSurvey: return conditionSurveyCity(cityIndex, forecastStartUnixDay);
    case TestPattern::kPollenExperiment: return pollenExperimentCity(cityIndex, forecastStartUnixDay);
  }
  return {};
}

void fillTestPattern(WeatherTable& weatherTable, TestPattern testPattern, int64_t forecastStartUnixDay) {
  for (size_t city = 0; city < WeatherTable::kCityCount; ++city)
    weatherTable.setCity(city, testPatternCity(testPattern, city, forecastStartUnixDay));
}

} // namespace SyntheticWeather
