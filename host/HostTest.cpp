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

#include "SelfTest.h"
#include "ambient/AmbientRecords.h"
#include "ambient/BroadcastScheduler.h"
#include "ambient/SyntheticWeather.h"
#include "ambient/TimeSyncSource.h"
#include "ambient/WeatherBroadcastSource.h"
#include "ambient/WeatherTable.h"
#include "flex/FlexSampleEncoder.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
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
  if (argc != 1) {
    std::fprintf(stderr, "usage: HostTest [dump|dump-weather <unixSeconds> <frameCount> | dump-samples <unixSeconds> <frameCount> <trimPPM> | records]\n");
    return 2;
  }
  return runSelfTest() ? 0 : 1;
}
