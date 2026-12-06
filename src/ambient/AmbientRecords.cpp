#include "ambient/AmbientRecords.h"

#include "common/IntegerMath.h"
#include "common/UTCDateTime.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>

namespace AmbientRecords {

namespace {

  // Weather bodies are 30 characters; their bitstreams use the low 6 bits of each character.
  constexpr size_t kBodyLength = 30;
  constexpr uint32_t kBitsPerBodyCharacter = 6;

  // Values the PIC treats as "leave the stored value unchanged".
  constexpr uint32_t kUnchangedWindSpeed = 202;
  constexpr uint32_t kUnchangedWindDirection = 17;
  constexpr uint32_t kUnchangedHRecordValue = 31;
  constexpr uint32_t kUnchangedIRecordFlag = 3;

  // Current-temperature bytes (°F + 105). The PIC accepts 4-254, but hands °F to the display as a
  // signed byte: 127 °F and up show as "no data" or as negative temperatures (seen on hardware).
  constexpr int32_t kCurrentTemperatureOffset = 105;
  constexpr int32_t kMinCurrentTemperatureByte = 4;
  constexpr int32_t kMaxCurrentTemperatureByte = 126 + kCurrentTemperatureOffset;

  constexpr std::array<PackedRecordLayout, 6> kPackedRecordLayouts = {
    {
     {'B', 8, 22},
     {'C', 8, 22},
     {'K', 8, 22},
     {'G', 12, 15},
     {'H', 5, 36},
     {'I', 4, 45},
     }
  };

  // Bit writer for record bodies: values are appended MSB first and read out 6 bits per
  // character.
  class BodyBitWriter {
  public:
    void append(uint32_t value, uint32_t bitCount) {
      for (uint32_t bit = bitCount; bit-- > 0;)
        m_bits.push_back(static_cast<uint8_t>((value >> bit) & 1));
    }

    // The bits as `characterCount` characters, padded with zero bits.
    std::string characters(size_t characterCount) const {
      assert(m_bits.size() <= characterCount * kBitsPerBodyCharacter);
      std::string result;
      result.reserve(characterCount);
      for (size_t character = 0; character < characterCount; ++character) {
        uint32_t value = 0;
        for (size_t bit = 0; bit < kBitsPerBodyCharacter; ++bit) {
          const size_t bitIndex = character * kBitsPerBodyCharacter + bit;
          value = (value << 1) | (bitIndex < m_bits.size() ? m_bits[bitIndex] : 0);
        }
        result += base94Digit(value);
      }
      return result;
    }

  private:
    std::vector<uint8_t> m_bits;
  };

  std::string recordHeader(char typeCharacter, uint32_t city, uint32_t weekday) {
    assert(city < kCityCount && weekday < 7);
    const uint32_t value = city * 8 + weekday;
    std::string header = "~";
    header += typeCharacter;
    header += base94Digit(value / 94);
    header += base94Digit(value % 94);
    return header;
  }

  char bodyChecksum(const std::string& body) {
    uint32_t sum = 0;
    for (char character : body)
      sum += static_cast<uint8_t>(character);
    return base94Digit((sum & 0xFF) % 94);
  }

  // Forecast temperature in °F for a code (the PIC's decoding).
  int32_t forecastTemperatureForCode(uint32_t code) {
    const int32_t t = static_cast<int32_t>(code) - 3;
    return 2 * t + t / 2 - 102;
  }

} // namespace

char base94Digit(uint32_t value) {
  assert(value <= 93);
  return static_cast<char>(kFirstRecordCharacter + value);
}

std::string timeRecord(const FlexFrameTime& frameTime, uint32_t maxAgeMinutes, bool isDaylightSavingTime) {
  const UTCDateTime utc = UTCDateTime::fromUnixSeconds(frameTime.startUnixMs() / 1000);

  // Field layout decoded from the PIC firmware (0x3B38).
  std::array<uint32_t, 12> fields{};
  fields[0] = frameTime.minuteOfHour(); // minute the record was composed
  fields[1] = maxAgeMinutes; // reject if older than this
  fields[2] = isDaylightSavingTime ? 0 : 0x08; // bit 3 set: standard time
  fields[3] = 0; // unused
  fields[4] = 0; // extra 1/64-minute correction
  fields[5] = 0; // extra minute correction
  fields[6] = static_cast<uint32_t>(utc.year - 2005);
  fields[7] = utc.day;
  fields[8] = utc.month;
  fields[9] = utc.hour;
  uint32_t sum = 0;
  for (size_t i = 0; i < 10; ++i)
    sum += fields[i];
  sum %= 4096;
  fields[10] = sum >> 6;
  fields[11] = sum & 0x3F;

  std::string record = "!T";
  record.reserve(kTimeRecordLength);
  for (uint32_t field : fields)
    record += base94Digit(field);
  return record;
}

uint32_t picWeekday(int64_t unixDay) {
  // 1970-01-01 was a Thursday (3 when Monday = 0).
  return static_cast<uint32_t>(unixDay + 3 - floorDivide(unixDay + 3, 7) * 7);
}

uint32_t forecastTemperatureCode(std::optional<int16_t> degreesF) {
  if (!degreesF)
    return 0;
  // Nearest representable temperature; ties go to the lower code.
  uint32_t bestCode = 3;
  int32_t bestError = std::abs(forecastTemperatureForCode(bestCode) - *degreesF);
  for (uint32_t code = 4; code <= 93; ++code) {
    const int32_t error = std::abs(forecastTemperatureForCode(code) - *degreesF);
    if (error < bestError) {
      bestCode = code;
      bestError = error;
    }
  }
  return bestCode;
}

uint32_t currentTemperatureByte(std::optional<int16_t> degreesF) {
  if (!degreesF)
    return 0xFF;
  return static_cast<uint32_t>(std::clamp<int32_t>(*degreesF + kCurrentTemperatureOffset, kMinCurrentTemperatureByte, kMaxCurrentTemperatureByte));
}

uint32_t windValue(const std::optional<Wind>& wind) {
  if (!wind)
    return kUnchangedWindSpeed * 18 + kUnchangedWindDirection;
  const uint32_t speed = std::min<uint32_t>(wind->speed, Wind::kMaxSpeed);
  return speed * 18 + static_cast<uint32_t>(wind->direction);
}

uint32_t hRecordValue(std::optional<uint8_t> value) {
  if (!value)
    return kUnchangedHRecordValue;
  return std::min<uint32_t>(*value, CityWeather::kMaxHRecordValue);
}

uint32_t iRecordValue(std::optional<bool> firstFlag, std::optional<bool> secondFlag) {
  const uint32_t first = firstFlag ? (*firstFlag ? 1 : 0) : kUnchangedIRecordFlag;
  const uint32_t second = secondFlag ? (*secondFlag ? 1 : 0) : kUnchangedIRecordFlag;
  return (first << 2) | second;
}

uint32_t pollenValue(std::optional<bool> isPollenHigh) {
  // The display shows the icon exactly when the first flag is clear (the PIC hands it the
  // inverted flag); the second flag, H, K and wind make no difference (seen on hardware).
  if (!isPollenHigh)
    return iRecordValue(std::nullopt, std::nullopt);
  return iRecordValue(!*isPollenHigh, false);
}

uint8_t conditionCode(const WeatherCondition& condition) {
  constexpr uint32_t kSunnyCode = 1;
  constexpr uint32_t kSeriesFirstCode = 2;
  constexpr uint32_t kSeriesLength = 13;
  constexpr uint32_t kThunderstormFirstCode = 41;
  constexpr uint32_t kThunderstormVariantCount = 2;
  constexpr uint32_t kWindBlockLength = 48;

  const uint32_t dayPart = static_cast<uint32_t>(condition.dayPart);
  uint32_t code = 0;
  switch (condition.icon) {
    case WeatherIcon::kNone: code = 0; break;
    case WeatherIcon::kSunny: code = kSunnyCode; break;
    case WeatherIcon::kThunderstormLightRain:
    case WeatherIcon::kThunderstormRain:
      code = kThunderstormFirstCode + kThunderstormVariantCount * dayPart + (condition.icon == WeatherIcon::kThunderstormRain ? 1 : 0);
      break;
    default:
      code = kSeriesFirstCode + kSeriesLength * dayPart + (static_cast<uint32_t>(condition.icon) - static_cast<uint32_t>(WeatherIcon::kPartlyCloudy));
      break;
  }
  return static_cast<uint8_t>(code + kWindBlockLength * static_cast<uint32_t>(condition.wind));
}

std::string forecastRecord(uint32_t city, uint32_t weekday, const CityWeather& weather, size_t firstDay) {
  const DailyForecast noData;
  auto forecastDay = [&](size_t day) -> const DailyForecast& {
    const size_t index = firstDay + day;
    return index < weather.days.size() ? weather.days[index] : noData;
  };

  // Handler 0x37F6: 8 (low, high) temperature code pairs, then a bitstream with the current
  // temperature, the current condition code and the 8 daily condition codes.
  std::string body;
  body.reserve(kBodyLength);
  for (size_t day = 0; day < CityWeather::kForecastDayCount; ++day) {
    body += base94Digit(forecastTemperatureCode(forecastDay(day).lowF));
    body += base94Digit(forecastTemperatureCode(forecastDay(day).highF));
  }
  BodyBitWriter bits;
  bits.append(currentTemperatureByte(weather.currentTemperatureF), 8);
  bits.append(weather.currentConditionCode, 8);
  for (size_t day = 0; day < CityWeather::kForecastDayCount; ++day)
    bits.append(forecastDay(day).conditionCode, 8);
  body += bits.characters(kBodyLength - body.size());

  std::string record = recordHeader('A', city, weekday);
  record += body;
  record += bodyChecksum(body);
  assert(record.size() == kForecastRecordLength);
  return record;
}

std::string cityNameRecord(uint32_t city, uint32_t weekday, const std::string& name) {
  std::string body = name.substr(0, CityWeather::kMaxNameLength);
  for (char& character : body) {
    if (character < kFirstRecordCharacter || character > kLastRecordCharacter)
      character = ' ';
  }
  body.resize(CityWeather::kMaxNameLength, ' ');

  std::string record = recordHeader('J', city, weekday);
  record += body;
  record += bodyChecksum(body);
  return record;
}

const PackedRecordLayout& packedRecordLayout(PackedRecordType type) {
  return kPackedRecordLayouts[static_cast<size_t>(type)];
}

std::string packedRecord(PackedRecordType type, uint32_t firstCity, uint32_t weekday, const std::vector<uint32_t>& values) {
  const PackedRecordLayout& layout = packedRecordLayout(type);
  std::string record = recordHeader(layout.typeCharacter, firstCity, weekday);
  for (size_t first = 0; first < values.size(); first += layout.citiesPerBody) {
    const size_t end = std::min<size_t>(first + layout.citiesPerBody, values.size());
    BodyBitWriter bits;
    for (size_t i = first; i < end; ++i)
      bits.append(values[i], layout.bitsPerValue);
    const std::string body = bits.characters(kBodyLength);
    record += body;
    record += bodyChecksum(body);
  }
  return record;
}

std::string manifestRecord(uint32_t expiryHourUTC, uint32_t typeMask, uint32_t weekday) {
  // Handler 0x3EB6: 5 bits version (must be 1), 5 bits expiry hour, 24-bit type mask.
  constexpr size_t kManifestBodyLength = 6;
  BodyBitWriter bits;
  bits.append(1, 5);
  bits.append(expiryHourUTC % 24, 5);
  bits.append(typeMask & 0xFFFFFF, 24);
  const std::string body = bits.characters(kManifestBodyLength);

  std::string record = recordHeader('V', 0, weekday);
  record += body;
  record += bodyChecksum(body);
  return record;
}

} // namespace AmbientRecords
