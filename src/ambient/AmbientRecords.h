#pragma once

#include "ambient/CityWeather.h"
#include "flex/FlexAddress.h"
#include "flex/FlexFrameTime.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Encoders for the Ambient Information Network payload records understood by the Flurry's PIC
// (docs/FLEX_generator_spec.md section 8, docs/Broadcast_data_format.md; reference:
// docs/tools/flex_gen.py).
namespace AmbientRecords {

// The two FLEX long addresses the Flurry listens to.
constexpr FlexAddress kDataAddress{0x00296E, 0x1FFFDA}; // weather + time records (capcode 3291502)
constexpr FlexAddress kPersonalAddress{0x0012A1, 0x1FFFD9}; // personal messages (capcode 3318433)

// Ambient records only use characters 0x20-0x7D.
constexpr char kFirstRecordCharacter = 0x20;
constexpr char kLastRecordCharacter = 0x7D;

// City slots in the PIC; the display numbers them 1-152 (alphabetical by state and city).
constexpr uint32_t kCityCount = 152;

// Base-94 digit: 0-93 -> 0x20-0x7D.
char base94Digit(uint32_t value);

// ---- Time ----

// Length of a time record, in characters.
constexpr size_t kTimeRecordLength = 14;

// '!T' time record for the frame that carries it. The PIC takes the UTC date and hour from the
// record and the minute/second from the frame's cycle/frame numbers. The record is rejected if
// it is older than `maxAgeMinutes`. With `isDaylightSavingTime` set, the PIC adds an hour in
// DST-capable time zones.
// Must be the first record of its message.
std::string timeRecord(const FlexFrameTime&, uint32_t maxAgeMinutes, bool isDaylightSavingTime);

// ---- Weather records ----
//
// Every '~' record header carries a city index (0-151) and a weekday tag; the PIC rejects the
// record unless the weekday is today's or yesterday's (UTC). For forecast records the tag also
// names the day the first forecast day applies to.

// Weekday as the PIC numbers it (Monday = 0 ... Sunday = 6) for a UTC date in days since
// 1970-01-01.
uint32_t picWeekday(int64_t unixDay);

// Value encodings.
uint32_t forecastTemperatureCode(std::optional<int16_t> degreesF); // 3-93 in 2.5 °F steps, 0 = no data
uint32_t currentTemperatureByte(std::optional<int16_t> degreesF); // °F + 105 for -101 to +126 °F, 0xFF = no data
uint32_t windValue(const std::optional<Wind>&); // 12 bits: speed * 18 + direction; missing = unchanged
uint32_t hRecordValue(std::optional<uint8_t>); // 5 bits; missing = unchanged
uint32_t iRecordValue(std::optional<bool> firstFlag, std::optional<bool> secondFlag); // 2 + 2 bits; missing = unchanged
uint32_t pollenValue(std::optional<bool> isPollenHigh); // 'I' value: icon shows for flags (0, 1) only

// Condition code for what the display should show (mapped on hardware, docs/FLEX_generator_spec.md
// section 13): code = 48 * wind + k, where k is 0 for no icon, 1 for sunny, 2-14 / 15-27 / 28-40
// for a 13-entry sky/precipitation series all day / "am" / "pm", and 41-46 for thunderstorms
// (light rain, rain) all day / am / pm. The PIC folds k = 47 into the next wind block, and the
// 13th series entry (14, 27, 40) shows the same as partly cloudy, so neither is used.
uint8_t conditionCode(const WeatherCondition&);

// Length of a forecast ('A') record, in characters: header, 30-char body, checksum.
constexpr size_t kForecastRecordLength = 4 + 30 + 1;

// 'A' record: the full forecast for one city. weather.days[firstDay + d] becomes forecast day d
// (d = 0-7; days past the end are sent as "no data"), and `weekday` must be the weekday of
// weather.days[firstDay]. Also carries the current temperature and condition code.
std::string forecastRecord(uint32_t city, uint32_t weekday, const CityWeather&, size_t firstDay);

// 'J' record: city name (up to 25 characters 0x20-0x7D; padded with spaces).
std::string cityNameRecord(uint32_t city, uint32_t weekday, const std::string& name);

// Records carrying one packed value per city for a run of consecutive cities.
enum class PackedRecordType {
  kCurrentTemperature, // 'B': currentTemperatureByte(), 8 bits
  kCurrentCondition, // 'C': condition code, 8 bits
  kSecondTemperature, // 'K': currentTemperatureByte(), 8 bits
  kWind, // 'G': windValue(), 12 bits
  kHRecord, // 'H': hRecordValue(), 5 bits
  kPollen, // 'I': pollenValue() (iRecordValue()), 4 bits
};

struct PackedRecordLayout {
  char typeCharacter;
  uint32_t bitsPerValue;
  uint32_t citiesPerBody;
};

const PackedRecordLayout& packedRecordLayout(PackedRecordType);

// Header for `firstCity`, then one 30-character body (plus checksum) per `citiesPerBody`
// values. A short last body is padded with zero bits, which the PIC stores for the following
// cities: send whole bodies.
std::string packedRecord(PackedRecordType, uint32_t firstCity, uint32_t weekday, const std::vector<uint32_t>& values);

// Manifest bits: record types the 'V' record announces as part of the broadcast. When every
// announced type has arrived for all 152 cities, the PIC flags the data set as complete. D, E and
// F have no counters and must not be announced.
enum ManifestType : uint32_t {
  kManifestForecast = 1u << 3, // 'A'
  kManifestCurrentTemperature = 1u << 4, // 'B'
  kManifestCurrentCondition = 1u << 5, // 'C'
  kManifestWind = 1u << 9, // 'G'
  kManifestHRecord = 1u << 10, // 'H'
  kManifestPollen = 1u << 11, // 'I'
  kManifestCityName = 1u << 12, // 'J'
  kManifestSecondTemperature = 1u << 13, // 'K'
};

// 'V' record: manifest of the broadcast's record types (a mask of ManifestType bits). The PIC
// drops it when its UTC hour reaches `expiryHourUTC` (0-23).
std::string manifestRecord(uint32_t expiryHourUTC, uint32_t typeMask, uint32_t weekday);

} // namespace AmbientRecords
