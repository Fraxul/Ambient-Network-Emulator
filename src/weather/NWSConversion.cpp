#include "weather/NWSConversion.h"

#include "ambient/AmbientRecords.h"
#include "common/IntegerMath.h"

#include <algorithm>
#include <array>

namespace NWSConversion {

namespace {

  constexpr int64_t kSecondsPerDay = 86400;
  constexpr int64_t kSecondsPerHalfDay = kSecondsPerDay / 2;

  // Cloud cover, in increasing order.
  enum class Sky : uint8_t {
    kClear,
    kPartlyCloudy,
    kCloudy,
  };

  // The weather one part of an NWS icon describes.
  struct IconPart {
    Sky sky = Sky::kCloudy;
    bool hasRain = false;
    bool hasSnow = false;
    bool hasThunder = false;
    bool isRainHeavy = false; // plain rather than light rain
    bool isSnowHeavy = false;
    bool isWindy = false;
    bool isVeryWindy = false;

    bool hasPrecipitation() const { return hasRain || hasSnow || hasThunder; }
  };

  struct IconEntry {
    std::string_view name;
    Sky sky;
    bool hasRain;
    bool hasSnow;
    bool hasThunder;
    bool isWindy;
    bool isVeryWindy;
  };

  // The NWS icon set (https://api.weather.gov/icons). Sleet and freezing rain show as a rain/snow
  // mix; dust, haze, smoke and fog as cloudy.
  constexpr IconEntry kIcons[] = {
    {            "skc",        Sky::kClear, false, false, false, false, false},
    {            "few",        Sky::kClear, false, false, false, false, false},
    {            "sct", Sky::kPartlyCloudy, false, false, false, false, false},
    {            "bkn", Sky::kPartlyCloudy, false, false, false, false, false},
    {            "ovc",       Sky::kCloudy, false, false, false, false, false},
    {       "wind_skc",        Sky::kClear, false, false, false,  true, false},
    {       "wind_few",        Sky::kClear, false, false, false,  true, false},
    {       "wind_sct", Sky::kPartlyCloudy, false, false, false,  true, false},
    {       "wind_bkn", Sky::kPartlyCloudy, false, false, false,  true, false},
    {       "wind_ovc",       Sky::kCloudy, false, false, false,  true, false},
    {           "snow",       Sky::kCloudy, false,  true, false, false, false},
    {      "rain_snow",       Sky::kCloudy,  true,  true, false, false, false},
    {     "rain_sleet",       Sky::kCloudy,  true,  true, false, false, false},
    {     "snow_sleet",       Sky::kCloudy,  true,  true, false, false, false},
    {           "fzra",       Sky::kCloudy,  true, false, false, false, false},
    {      "rain_fzra",       Sky::kCloudy,  true, false, false, false, false},
    {      "snow_fzra",       Sky::kCloudy,  true,  true, false, false, false},
    {          "sleet",       Sky::kCloudy,  true,  true, false, false, false},
    {           "rain",       Sky::kCloudy,  true, false, false, false, false},
    {   "rain_showers",       Sky::kCloudy,  true, false, false, false, false},
    {"rain_showers_hi", Sky::kPartlyCloudy,  true, false, false, false, false},
    {           "tsra",       Sky::kCloudy,  true, false,  true, false, false},
    {       "tsra_sct",       Sky::kCloudy,  true, false,  true, false, false},
    {        "tsra_hi",       Sky::kCloudy,  true, false,  true, false, false},
    {        "tornado",       Sky::kCloudy,  true, false,  true,  true,  true},
    {      "hurricane",       Sky::kCloudy,  true, false,  true,  true,  true},
    { "tropical_storm",       Sky::kCloudy,  true, false,  true,  true,  true},
    {           "dust",       Sky::kCloudy, false, false, false, false, false},
    {          "smoke",       Sky::kCloudy, false, false, false, false, false},
    {           "haze",       Sky::kCloudy, false, false, false, false, false},
    {            "hot",        Sky::kClear, false, false, false, false, false},
    {           "cold",        Sky::kClear, false, false, false, false, false},
    {       "blizzard",       Sky::kCloudy, false,  true, false,  true,  true},
    {            "fog",       Sky::kCloudy, false, false, false, false, false},
  };

  // Abbreviations for the clock's 25-character text line, mostly the NWS's own, in the order they
  // are tried. kJoinWord joins its neighbors with a slash instead.
  struct Abbreviation {
    std::string_view word;
    std::string_view replacement;
  };

  constexpr std::string_view kJoinWord = "AND";

  constexpr Abbreviation kAbbreviations[] = {
    {      "SHOWERS", "SHWRS"},
    {       "CHANCE",   "CHC"},
    {       "SLIGHT",  "SLGT"},
    {      kJoinWord,      ""},
    {"THUNDERSTORMS", "TSTMS"},
    { "THUNDERSTORM",  "TSTM"},
    {       "PARTLY",  "PTLY"},
    {       "MOSTLY", "MSTLY"},
    {       "LIKELY",  "LKLY"},
    {     "FREEZING",  "FRZG"},
    {    "SCATTERED",   "SCT"},
    {     "ISOLATED", "ISOLD"},
    {      "DRIZZLE",  "DRZL"},
    {       "PATCHY", "PTCHY"},
    {      "BLOWING",  "BLWG"},
    {        "LIGHT",    "LT"},
    {        "HEAVY",   "HVY"},
  };

  // Upper case, without characters the clock can't show (bytes of UTF-8 sequences included).
  std::string clockText(std::string_view source) {
    std::string text;
    for (const char c : source) {
      if (c < AmbientRecords::kFirstRecordCharacter || c > AmbientRecords::kLastRecordCharacter)
        continue;
      text += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return text;
  }

  uint8_t parseChance(std::string_view text) {
    uint32_t value = 0;
    for (const char c : text) {
      if (c < '0' || c > '9')
        break;
      value = std::min<uint32_t>(value * 10 + static_cast<uint32_t>(c - '0'), 100);
    }
    return static_cast<uint8_t>(value);
  }

  // "rain_showers,40" -> its weather; nullopt for an unknown icon.
  std::optional<IconPart> parseIconPart(std::string_view text, std::optional<uint8_t> periodChance) {
    std::optional<uint8_t> chance = periodChance;
    const size_t comma = text.find(',');
    if (comma != std::string_view::npos) {
      chance = parseChance(text.substr(comma + 1));
      text = text.substr(0, comma);
    }
    for (const IconEntry& entry : kIcons) {
      if (entry.name != text)
        continue;
      IconPart part;
      part.sky = entry.sky;
      part.hasRain = entry.hasRain;
      part.hasSnow = entry.hasSnow;
      part.hasThunder = entry.hasThunder;
      part.isWindy = entry.isWindy;
      part.isVeryWindy = entry.isVeryWindy;
      const bool isHeavy = !chance || *chance >= kPlainPrecipitationChance;
      part.isRainHeavy = part.hasRain && isHeavy;
      part.isSnowHeavy = part.hasSnow && isHeavy;
      return part;
    }
    return std::nullopt;
  }

  // Both parts' weather at once: all the precipitation, the heavier intensity, the cloudier sky.
  IconPart combineParts(const IconPart& first, const IconPart& second) {
    IconPart combined;
    combined.sky = std::max(first.sky, second.sky);
    combined.hasRain = first.hasRain || second.hasRain;
    combined.hasSnow = first.hasSnow || second.hasSnow;
    combined.hasThunder = first.hasThunder || second.hasThunder;
    combined.isRainHeavy = first.isRainHeavy || second.isRainHeavy;
    combined.isSnowHeavy = first.isSnowHeavy || second.isSnowHeavy;
    combined.isWindy = first.isWindy || second.isWindy;
    combined.isVeryWindy = first.isVeryWindy || second.isVeryWindy;
    return combined;
  }

  WeatherIcon iconForPart(const IconPart& part) {
    if (part.hasThunder)
      return part.isRainHeavy ? WeatherIcon::kThunderstormRain : WeatherIcon::kThunderstormLightRain;
    if (part.hasRain && part.hasSnow) {
      if (part.isRainHeavy)
        return part.isSnowHeavy ? WeatherIcon::kCloudyRainSnow : WeatherIcon::kCloudyRainLightSnow;
      return part.isSnowHeavy ? WeatherIcon::kCloudyLightRainSnow : WeatherIcon::kCloudyLightRainLightSnow;
    }
    if (part.hasRain) {
      if (part.sky == Sky::kCloudy)
        return part.isRainHeavy ? WeatherIcon::kCloudyRain : WeatherIcon::kCloudyLightRain;
      return part.isRainHeavy ? WeatherIcon::kPartlyCloudyRain : WeatherIcon::kPartlyCloudyLightRain;
    }
    if (part.hasSnow)
      return part.isSnowHeavy ? WeatherIcon::kCloudySnow : WeatherIcon::kCloudyLightSnow;
    switch (part.sky) {
      case Sky::kClear: return WeatherIcon::kSunny;
      case Sky::kPartlyCloudy: return WeatherIcon::kPartlyCloudy;
      case Sky::kCloudy: return WeatherIcon::kCloudy;
    }
    return WeatherIcon::kNone;
  }

  uint8_t conditionCodeFor(const NWSForecastPeriod& period, bool shouldUseDayParts) {
    if (period.icon.empty())
      return kNoConditionCode;
    return AmbientRecords::conditionCode(conditionFromIcon(period.icon, period.precipitationChance, period.windSpeedMPH, shouldUseDayParts));
  }

} // namespace

WeatherCondition conditionFromIcon(std::string_view icon, std::optional<uint8_t> precipitationChance, uint16_t windSpeedMPH, bool shouldUseDayParts) {
  // "day/<part>[/<part>]"
  std::array<std::optional<IconPart>, 2> parts;
  size_t partCount = 0;
  bool isFirstSegment = true;
  while (!icon.empty()) {
    const size_t slash = icon.find('/');
    const std::string_view segment = icon.substr(0, slash);
    icon = slash == std::string_view::npos ? std::string_view() : icon.substr(slash + 1);
    if (isFirstSegment && (segment == "day" || segment == "night")) {
      isFirstSegment = false;
      continue;
    }
    isFirstSegment = false;
    if (partCount < parts.size())
      parts[partCount++] = parseIconPart(segment, precipitationChance);
  }
  if (!parts[0])
    std::swap(parts[0], parts[1]);

  WeatherCondition condition;
  IconPart weather;
  if (!parts[0]) {
    condition.icon = WeatherIcon::kNone;
  } else if (!parts[1]) {
    weather = *parts[0];
  } else {
    weather = combineParts(*parts[0], *parts[1]);
    const bool isFirstWet = parts[0]->hasPrecipitation();
    const bool isSecondWet = parts[1]->hasPrecipitation();
    if (isFirstWet != isSecondWet) {
      // Precipitation in only one part: show it, limited to that part of the day if possible.
      const IconPart& wetPart = isFirstWet ? *parts[0] : *parts[1];
      const bool isWindy = weather.isWindy;
      const bool isVeryWindy = weather.isVeryWindy;
      weather = wetPart;
      weather.isWindy = isWindy;
      weather.isVeryWindy = isVeryWindy;
      if (shouldUseDayParts)
        condition.dayPart = isFirstWet ? DayPart::kMorning : DayPart::kAfternoon;
    }
  }
  if (parts[0])
    condition.icon = iconForPart(weather);

  if (weather.isVeryWindy || windSpeedMPH >= kHeavyWindMPH)
    condition.wind = WindIcon::kHeavy;
  else if (weather.isWindy || windSpeedMPH >= kLightWindMPH)
    condition.wind = WindIcon::kLight;
  return condition;
}

WindDirection windDirectionFromCompass(std::string_view text) {
  constexpr std::string_view kPoints[] = {"N", "NNE", "NE", "ENE", "E", "ESE", "SE", "SSE", "S", "SSW", "SW", "WSW", "W", "WNW", "NW", "NNW"};
  for (size_t i = 0; i < std::size(kPoints); ++i) {
    if (kPoints[i] == text)
      return static_cast<WindDirection>(i);
  }
  return WindDirection::kCalm;
}

std::string displayName(const NWSPoint& point) {
  std::string source = point.city;
  if (!point.state.empty())
    source += (source.empty() ? "" : " ") + point.state;
  return clockText(source).substr(0, CityWeather::kMaxNameLength);
}

std::string displayText(std::string_view shortForecast) {
  constexpr size_t kMaxLength = CityWeather::kMaxNameLength;
  std::vector<std::string> words;
  const std::string text = clockText(shortForecast);
  for (size_t position = 0; position < text.size();) {
    const size_t end = std::min(text.find(' ', position), text.size());
    if (end > position)
      words.push_back(text.substr(position, end - position));
    position = end + 1;
  }
  const auto joinedLength = [&] {
    size_t length = words.empty() ? 0 : words.size() - 1;
    for (const std::string& word : words)
      length += word.size();
    return length;
  };

  for (const Abbreviation& abbreviation : kAbbreviations) {
    if (joinedLength() <= kMaxLength)
      break;
    for (size_t index = 0; index < words.size(); ++index) {
      if (words[index] != abbreviation.word)
        continue;
      if (abbreviation.word == kJoinWord) {
        // "RAIN AND SNOW" -> "RAIN/SNOW"
        if (index == 0 || index + 1 >= words.size())
          continue;
        words[index - 1] += "/" + words[index + 1];
        words.erase(words.begin() + static_cast<ptrdiff_t>(index), words.begin() + static_cast<ptrdiff_t>(index) + 2);
        --index;
      } else {
        words[index] = abbreviation.replacement;
      }
    }
  }

  std::string result;
  for (const std::string& word : words) {
    const size_t lengthWithWord = result.size() + (result.empty() ? 0 : 1) + word.size();
    if (lengthWithWord > kMaxLength) {
      if (result.empty())
        result = word.substr(0, kMaxLength); // one word longer than the line
      break;
    }
    result += (result.empty() ? "" : " ") + word;
  }
  return result;
}

CityWeather buildCityWeather(const std::string& fallbackName, const std::vector<NWSForecastPeriod>& forecastPeriods, const std::vector<NWSForecastPeriod>& hourlyPeriods, int64_t unixSeconds, int32_t utcOffsetMinutes, const CityWeather* previous) {
  CityWeather weather;
  weather.name = fallbackName;
  const int64_t today = floorDivide(unixSeconds + int64_t{utcOffsetMinutes} * 60, kSecondsPerDay);
  weather.forecastStartUnixDay = today;

  uint8_t tonightConditionCode = kNoConditionCode;
  for (const NWSForecastPeriod& period : forecastPeriods) {
    // A night belongs to the date of the evening it starts on (the "Overnight" period after
    // midnight is the end of the previous night).
    const int64_t localStart = period.startUnixSeconds + int64_t{period.utcOffsetMinutes} * 60;
    const int64_t date = floorDivide(period.isDaytime ? localStart : localStart - kSecondsPerHalfDay, kSecondsPerDay);
    const int64_t dayIndex = date - today;
    if (dayIndex < 0 || dayIndex >= static_cast<int64_t>(CityWeather::kForecastDayCount))
      continue;
    DailyForecast& day = weather.days[static_cast<size_t>(dayIndex)];
    if (period.isDaytime) {
      day.highF = period.temperatureF;
      day.conditionCode = conditionCodeFor(period, /*shouldUseDayParts=*/true);
    } else {
      day.lowF = period.temperatureF;
      if (dayIndex == 0)
        tonightConditionCode = conditionCodeFor(period, /*shouldUseDayParts=*/false);
    }
  }

  if (previous) {
    for (size_t dayIndex = 0; dayIndex < weather.days.size(); ++dayIndex) {
      const int64_t previousIndex = today + static_cast<int64_t>(dayIndex) - previous->forecastStartUnixDay;
      if (previousIndex < 0 || previousIndex >= static_cast<int64_t>(previous->days.size()))
        continue;
      DailyForecast& day = weather.days[dayIndex];
      const DailyForecast& previousDay = previous->days[static_cast<size_t>(previousIndex)];
      if (!day.highF)
        day.highF = previousDay.highF;
      if (!day.lowF)
        day.lowF = previousDay.lowF;
      if (day.conditionCode == kNoConditionCode)
        day.conditionCode = previousDay.conditionCode;
    }
  }
  if (weather.days[0].conditionCode == kNoConditionCode)
    weather.days[0].conditionCode = tonightConditionCode;

  for (const NWSForecastPeriod& period : hourlyPeriods) {
    if (unixSeconds < period.startUnixSeconds || unixSeconds >= period.endUnixSeconds)
      continue;
    weather.currentTemperatureF = period.temperatureF;
    if (!period.shortForecast.empty())
      weather.name = displayText(period.shortForecast);
    weather.currentConditionCode = conditionCodeFor(period, /*shouldUseDayParts=*/false);
    weather.wind = Wind{static_cast<uint8_t>(std::min<uint16_t>(period.windSpeedMPH, Wind::kMaxSpeed)), period.windSpeedMPH == 0 ? WindDirection::kCalm : windDirectionFromCompass(period.windDirection)};
    break;
  }
  weather.isPollenHigh = false;
  return weather;
}

} // namespace NWSConversion
