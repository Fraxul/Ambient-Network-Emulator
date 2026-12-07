// Host-side test program for the portable FLEX/Ambient code (built by host/build_and_test.cmd).
//
//   HostTest                                          run the self-test
//   HostTest dump <unixSeconds> <frameCount>          print the frames the broadcast scheduler
//                                                     produces with the time source alone,
//                                                     starting with the first frame at or after the
//                                                     given time: "<frameIndex> <hex D-space bits>
//                                                     <message>"
//   HostTest dump-weather <unixSeconds> <frameCount>  same, with the weather source broadcasting
//                                                     the synthetic test pattern (forecasts
//                                                     starting on the US Eastern date of the start
//                                                     time)
//   HostTest dump-samples <unixSeconds> <frameCount> <trimPPM>
//                                                     same frames as dump-weather, as the
//                                                     transmitter's sample buffers with the given
//                                                     bit-rate trim and FSK Out 1 inverted (as on
//                                                     the hardware), without the leading extension:
//                                                     "<frameIndex> <hex samples>"
//   HostTest records                                  encode records described on stdin, one per
//                                                     line, printing one record per line ('-' =
//                                                     missing value):
//       W <unixDay>                                   PIC weekday
//       A <city> <weekday> <current> <currentCode> (<high> <low> <code>) x 8
//       J <city> <weekday> <name>                     (name = rest of the line)
//       B|K <city> <weekday> <temperature>...
//       C <city> <weekday> <code>...
//       G <city> <weekday> <speed:direction>...
//       H <city> <weekday> <value>...
//       I <city> <weekday> <first:second>...
//       V <expiryHour> <typeMask> <weekday>
//   HostTest nws <directory>                          check the NWS response parsers and the
//                                                     conversion to CityWeather against the saved
//                                                     responses in <directory> (points.json,
//                                                     forecast.json, hourly.json; see
//                                                     host/fixtures/nws/README.md)

#include "SelfTest.h"
#include "ambient/AmbientRecords.h"
#include "ambient/BroadcastScheduler.h"
#include "ambient/SyntheticWeather.h"
#include "ambient/TimeSyncSource.h"
#include "ambient/WeatherBroadcastSource.h"
#include "ambient/WeatherTable.h"
#include "flex/FlexSampleEncoder.h"
#include "weather/NWSConversion.h"
#include "weather/NWSResponseParsers.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

enum class DumpContent {
  kTimeOnly,
  kTimeAndWeather,
};

// With `sampleTrimPPM`, prints the sample buffers instead of the frame bits and messages.
int32_t dumpFrames(int64_t unixSeconds, int64_t frameCount, DumpContent content, std::optional<int32_t> sampleTrimPPM = std::nullopt) {
  const FlexFrameTime firstFrame = FlexFrameTime::firstStartingAtOrAfter(unixSeconds * 1000);

  TimeSyncSource timeSyncSource;
  WeatherTable weatherTable;
  WeatherBroadcastSource weatherSource(&weatherTable);
  BroadcastScheduler scheduler;
  scheduler.addRecordSource(&timeSyncSource);
  if (content == DumpContent::kTimeAndWeather) {
    SyntheticWeather::fillTestPattern(weatherTable, SyntheticWeather::localUnixDay(firstFrame.startUnixMs() / 1000, SyntheticWeather::kTestPatternUTCOffsetHours));
    scheduler.addRecordSource(&weatherSource);
  }

  FlexFrameTime frameTime = firstFrame;
  for (int64_t i = 0; i < frameCount; ++i, frameTime = frameTime.next()) {
    FlexFrameBuilder::FrameBits bits;
    scheduler.getFrameBits(frameTime, bits);
    std::printf("%lld ", static_cast<long long>(frameTime.frameIndex()));
    if (sampleTrimPPM) {
      std::vector<uint8_t> samples(FlexSampleEncoder::kBufferBytes);
      FlexSampleEncoder::encodeFrame(bits, *sampleTrimPPM, /*shouldInvertFSKOut1=*/true, samples.data());
      for (size_t byteIndex = FlexSampleEncoder::kExtensionBytes; byteIndex < samples.size(); ++byteIndex)
        std::printf("%02x", samples[byteIndex]);
      std::printf("\n");
      continue;
    }
    for (uint8_t byte : bits)
      std::printf("%02x", byte);
    std::printf(" %s\n", scheduler.lastDataMessage().c_str());
  }
  return 0;
}

std::optional<int16_t> parseOptionalTemperature(const std::string& token) {
  if (token == "-")
    return std::nullopt;
  return static_cast<int16_t>(std::strtol(token.c_str(), nullptr, 10));
}

std::optional<bool> parseOptionalFlag(const std::string& token) {
  if (token == "-")
    return std::nullopt;
  return token == "1";
}

uint32_t parseNumber(const std::string& token) { return static_cast<uint32_t>(std::strtoul(token.c_str(), nullptr, 10)); }

// Splits "first:second".
void getPair(const std::string& token, std::string& outFirst, std::string& outSecond) {
  const size_t colon = token.find(':');
  outFirst = token.substr(0, colon);
  outSecond = colon == std::string::npos ? std::string() : token.substr(colon + 1);
}

std::string encodeRecordLine(const std::string& line) {
  using AmbientRecords::PackedRecordType;

  std::istringstream stream(line);
  std::vector<std::string> tokens;
  for (std::string token; stream >> token;)
    tokens.push_back(token);
  if (tokens.empty())
    return {};
  const std::string& kind = tokens[0];

  if (kind == "W")
    return std::to_string(AmbientRecords::picWeekday(std::strtoll(tokens.at(1).c_str(), nullptr, 10)));
  if (kind == "V")
    return AmbientRecords::manifestRecord(parseNumber(tokens.at(1)), parseNumber(tokens.at(2)), parseNumber(tokens.at(3)));

  const uint32_t city = parseNumber(tokens.at(1));
  const uint32_t weekday = parseNumber(tokens.at(2));

  if (kind == "A") {
    CityWeather weather;
    weather.currentTemperatureF = parseOptionalTemperature(tokens.at(3));
    weather.currentConditionCode = static_cast<uint8_t>(parseNumber(tokens.at(4)));
    for (size_t day = 0; day < CityWeather::kForecastDayCount; ++day) {
      weather.days[day].highF = parseOptionalTemperature(tokens.at(5 + 3 * day));
      weather.days[day].lowF = parseOptionalTemperature(tokens.at(6 + 3 * day));
      weather.days[day].conditionCode = static_cast<uint8_t>(parseNumber(tokens.at(7 + 3 * day)));
    }
    return AmbientRecords::forecastRecord(city, weekday, weather, 0);
  }
  if (kind == "J") {
    // The name is everything after the third space (it may contain spaces of its own).
    size_t position = 0;
    for (int32_t spaces = 0; spaces < 3; ++spaces)
      position = line.find(' ', position) + 1;
    return AmbientRecords::cityNameRecord(city, weekday, line.substr(position));
  }

  PackedRecordType type = PackedRecordType::kCurrentTemperature;
  std::vector<uint32_t> values;
  for (size_t i = 3; i < tokens.size(); ++i) {
    const std::string& token = tokens[i];
    std::string first;
    std::string second;
    if (kind == "B" || kind == "K") {
      values.push_back(AmbientRecords::currentTemperatureByte(parseOptionalTemperature(token)));
    } else if (kind == "C") {
      values.push_back(parseNumber(token));
    } else if (kind == "G") {
      std::optional<Wind> wind;
      if (token != "-") {
        getPair(token, first, second);
        wind = Wind{static_cast<uint8_t>(parseNumber(first)), static_cast<WindDirection>(parseNumber(second))};
      }
      values.push_back(AmbientRecords::windValue(wind));
    } else if (kind == "H") {
      values.push_back(AmbientRecords::hRecordValue(token == "-" ? std::nullopt : std::optional<uint8_t>(static_cast<uint8_t>(parseNumber(token)))));
    } else if (kind == "I") {
      getPair(token, first, second);
      values.push_back(AmbientRecords::iRecordValue(parseOptionalFlag(first), parseOptionalFlag(second)));
    }
  }
  if (kind == "B")
    type = PackedRecordType::kCurrentTemperature;
  else if (kind == "C")
    type = PackedRecordType::kCurrentCondition;
  else if (kind == "K")
    type = PackedRecordType::kSecondTemperature;
  else if (kind == "G")
    type = PackedRecordType::kWind;
  else if (kind == "H")
    type = PackedRecordType::kHRecord;
  else if (kind == "I")
    type = PackedRecordType::kPollen;
  else
    return "?unknown record kind " + kind;
  return AmbientRecords::packedRecord(type, city, weekday, values);
}

int32_t encodeRecords() {
  char buffer[4096];
  while (std::fgets(buffer, sizeof(buffer), stdin)) {
    std::string line = buffer;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
      line.pop_back();
    std::printf("%s\n", encodeRecordLine(line).c_str());
  }
  return 0;
}

// ---- NWS fixtures ----

class FixtureChecker {
public:
  void check(bool condition, const char* description) {
    if (!condition) {
      std::fprintf(stderr, "FAILED: %s\n", description);
      ++m_failureCount;
    }
    ++m_checkCount;
  }
  int32_t finish() const {
    std::fprintf(stderr, "NWS fixtures: %u of %u checks passed\n", static_cast<unsigned>(m_checkCount - m_failureCount), static_cast<unsigned>(m_checkCount));
    return m_failureCount == 0 ? 0 : 1;
  }

private:
  uint32_t m_checkCount = 0;
  uint32_t m_failureCount = 0;
};

// Feeds a file to a handler in pieces, as the HTTP client does.
JSONStreamParser::Status parseFile(const std::string& path, JSONStreamParser::Handler* handler) {
  constexpr size_t kPieceLength = 1000;
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    std::fprintf(stderr, "can't open %s\n", path.c_str());
    return JSONStreamParser::Status::kError;
  }
  const std::string document((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  JSONStreamParser parser(handler);
  for (size_t position = 0; position < document.size() && parser.status() == JSONStreamParser::Status::kNeedsMoreInput; position += kPieceLength)
    parser.parse(std::string_view(document).substr(position, kPieceLength));
  return parser.status() == JSONStreamParser::Status::kStopped ? parser.status() : parser.finish();
}

std::string formatTemperature(const std::optional<int16_t>& temperature) { return temperature ? std::to_string(*temperature) : std::string("-"); }

void printCityWeather(const char* label, const CityWeather& weather) {
  std::printf("%s: \"%s\", current %s F, condition %u, start day %lld\n", label, weather.name.c_str(), formatTemperature(weather.currentTemperatureF).c_str(), static_cast<unsigned>(weather.currentConditionCode), static_cast<long long>(weather.forecastStartUnixDay));
  for (size_t day = 0; day < weather.days.size(); ++day)
    std::printf("  day %u: high %s, low %s, condition %u\n", static_cast<unsigned>(day), formatTemperature(weather.days[day].highF).c_str(), formatTemperature(weather.days[day].lowF).c_str(), static_cast<unsigned>(weather.days[day].conditionCode));
}

int32_t checkNWSFixtures(const std::string& directory) {
  using NWSConversion::buildCityWeather;
  FixtureChecker checker;

  NWSPointParser pointParser;
  checker.check(parseFile(directory + "/points.json", &pointParser) == JSONStreamParser::Status::kComplete && pointParser.isComplete(), "points: parsed");
  const NWSPoint& point = pointParser.point();
  checker.check(point.forecastURL == "https://api.weather.gov/gridpoints/BGM/73,13/forecast", "points: forecast URL");
  checker.check(point.hourlyForecastURL == "https://api.weather.gov/gridpoints/BGM/73,13/forecast/hourly", "points: hourly forecast URL");
  checker.check(point.gridID == "BGM" && point.timeZone == "America/New_York", "points: office and time zone");
  checker.check(point.city == "Mountain Top" && point.state == "PA", "points: place");
  const std::string name = NWSConversion::displayName(point);
  checker.check(name == "MOUNTAIN TOP PA", "points: display name");

  NWSForecastParser forecastParser(20);
  checker.check(parseFile(directory + "/forecast.json", &forecastParser) == JSONStreamParser::Status::kComplete, "forecast: parsed");
  const std::vector<NWSForecastPeriod>& forecast = forecastParser.periods();
  checker.check(forecast.size() == 14, "forecast: 14 periods");
  if (forecast.size() != 14)
    return checker.finish();
  const NWSForecastPeriod& tonight = forecast[0];
  checker.check(tonight.startUnixSeconds == 1796605200 && tonight.endUnixSeconds == 1796641200 && tonight.utcOffsetMinutes == -300 && !tonight.isDaytime, "forecast: first period times");
  checker.check(tonight.temperatureF == int16_t{43} && tonight.precipitationChance == uint8_t{100} && tonight.windSpeedMPH == 17 && tonight.windDirection == "SE", "forecast: first period values");
  checker.check(tonight.icon == "night/rain_showers,100" && tonight.shortForecast == "Rain Showers", "forecast: first period icon");
  checker.check(forecast[1].isDaytime && forecast[1].temperatureF == int16_t{60}, "forecast: second period");

  NWSForecastParser hourlyParser(48);
  checker.check(parseFile(directory + "/hourly.json", &hourlyParser) == JSONStreamParser::Status::kStopped, "hourly: stops after 48 periods");
  const std::vector<NWSForecastPeriod>& hourly = hourlyParser.periods();
  checker.check(hourly.size() == 48 && hourly[0].temperatureF == int16_t{47} && hourly[1].temperatureF == int16_t{49}, "hourly: periods");
  NWSForecastParser fullHourlyParser(1000);
  checker.check(parseFile(directory + "/hourly.json", &fullHourlyParser) == JSONStreamParser::Status::kComplete && fullHourlyParser.periods().size() == 156, "hourly: whole response parses");

  const uint8_t rainLightWind = AmbientRecords::conditionCode({WeatherIcon::kCloudyRain, DayPart::kAllDay, WindIcon::kLight});
  const uint8_t lightRainMorningLightWind = AmbientRecords::conditionCode({WeatherIcon::kCloudyLightRain, DayPart::kMorning, WindIcon::kLight});
  constexpr int64_t kDecember6 = 20793;
  constexpr int32_t kEasternStandardTime = -300;

  // Sunday 2026-12-06 23:30 EST: the forecast starts with tonight.
  constexpr int64_t kEvening = 1796617800;
  const CityWeather evening = buildCityWeather(name, forecast, hourly, kEvening, kEasternStandardTime, nullptr);
  printCityWeather("evening", evening);
  checker.check(evening.forecastStartUnixDay == kDecember6 && evening.name == "RAIN SHOWERS", "evening: starts today, text from the current hour");
  checker.check(!evening.days[0].highF && evening.days[0].lowF == int16_t{43} && evening.days[0].conditionCode == rainLightWind, "evening: today has tonight's low and icon");
  checker.check(evening.days[1].highF == int16_t{60} && evening.days[1].lowF == int16_t{29} && evening.days[1].conditionCode == lightRainMorningLightWind, "evening: tomorrow");
  checker.check(evening.days[7].highF == int16_t{50} && !evening.days[7].lowF, "evening: last day");
  checker.check(evening.currentTemperatureF == int16_t{47} && evening.currentConditionCode == rainLightWind && evening.wind && evening.wind->speed == 17 && evening.wind->direction == WindDirection::kSoutheast, "evening: current conditions");
  checker.check(evening.isPollenHigh == false, "evening: pollen");

  // The same, built after an earlier fetch that still had today's daytime period.
  CityWeather afternoon = evening;
  afternoon.days[0].highF = int16_t{55};
  afternoon.days[0].conditionCode = AmbientRecords::conditionCode({WeatherIcon::kPartlyCloudy});
  const CityWeather carried = buildCityWeather(name, forecast, hourly, kEvening, kEasternStandardTime, &afternoon);
  checker.check(carried.days[0].highF == int16_t{55} && carried.days[0].lowF == int16_t{43} && carried.days[0].conditionCode == afternoon.days[0].conditionCode, "evening: today's high and icon kept from the earlier forecast");

  // Monday 00:30 EST, before the next fetch: the day rolls over.
  constexpr int64_t kAfterMidnight = kEvening + 3600;
  const CityWeather monday = buildCityWeather(name, forecast, hourly, kAfterMidnight, kEasternStandardTime, &carried);
  printCityWeather("after midnight", monday);
  checker.check(monday.forecastStartUnixDay == kDecember6 + 1 && monday.days[0].highF == int16_t{60} && monday.days[0].lowF == int16_t{29}, "after midnight: today is Monday");
  checker.check(monday.currentTemperatureF == int16_t{49}, "after midnight: current temperature from the next hour");

  // Long after the hourly forecast runs out.
  const CityWeather stale = buildCityWeather(name, forecast, hourly, kEvening + 3 * 86400, kEasternStandardTime, nullptr);
  checker.check(!stale.currentTemperatureF && stale.name == name, "stale: no current temperature, place name as the text");
  return checker.finish();
}

} // namespace

int main(int argc, char** argv) {
  if (argc == 4 && std::strcmp(argv[1], "dump") == 0)
    return dumpFrames(std::strtoll(argv[2], nullptr, 10), std::strtoll(argv[3], nullptr, 10), DumpContent::kTimeOnly);
  if (argc == 4 && std::strcmp(argv[1], "dump-weather") == 0)
    return dumpFrames(std::strtoll(argv[2], nullptr, 10), std::strtoll(argv[3], nullptr, 10), DumpContent::kTimeAndWeather);
  if (argc == 5 && std::strcmp(argv[1], "dump-samples") == 0)
    return dumpFrames(std::strtoll(argv[2], nullptr, 10), std::strtoll(argv[3], nullptr, 10), DumpContent::kTimeAndWeather, static_cast<int32_t>(std::strtol(argv[4], nullptr, 10)));
  if (argc == 2 && std::strcmp(argv[1], "records") == 0)
    return encodeRecords();
  if (argc == 3 && std::strcmp(argv[1], "nws") == 0)
    return checkNWSFixtures(argv[2]);
  if (argc != 1) {
    std::fprintf(stderr, "usage: HostTest [dump|dump-weather <unixSeconds> <frameCount> | dump-samples <unixSeconds> <frameCount> <trimPPM> | records | nws <directory>]\n");
    return 2;
  }
  return runSelfTest() ? 0 : 1;
}
