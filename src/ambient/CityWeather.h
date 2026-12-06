#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// Weather for one of the Flurry's 152 cities, holding what the clock can store, at the resolution
// it stores it. Encoded into Ambient records by AmbientRecords; field layouts are in
// docs/Broadcast_data_format.md, display behavior in docs/FLEX_generator_spec.md section 13.
//
// The display shows, for the selected city: the current temperature, today's and tomorrow's
// high/low and weather icons (forecast days 0 and 1), the high-pollen icon, and the name. Without
// a current temperature it shows "IN NETWORK-PLS WAIT 1 HR" in place of the name.

// ---- Conditions ----

// The sky/precipitation part of the weather icon. Rain and snow each come in a light and a plain
// variant on the display.
enum class WeatherIcon : uint8_t {
  kNone, // no sky icon (a wind icon may still show)
  kSunny,
  kPartlyCloudy,
  kCloudy,
  kPartlyCloudyLightRain,
  kPartlyCloudyRain,
  kCloudyLightRain,
  kCloudyRain,
  kCloudyLightSnow,
  kCloudySnow,
  kCloudyLightRainLightSnow,
  kCloudyRainSnow,
  kCloudyRainLightSnow,
  kCloudyLightRainSnow,
  kThunderstormLightRain, // cloudy, light rain, lightning
  kThunderstormRain, // cloudy, rain, lightning; shown with light rain in the morning/afternoon
};

// Limits the icon to part of the day: the display adds "am" or "pm". Not available with
// WeatherIcon::kNone or kSunny, which ignore it.
enum class DayPart : uint8_t {
  kAllDay,
  kMorning,
  kAfternoon,
};

enum class WindIcon : uint8_t {
  kNone,
  kLight,
  kHeavy,
};

// Everything one condition code can show (confirmed on hardware). Encoded by
// AmbientRecords::conditionCode().
struct WeatherCondition {
  WeatherIcon icon = WeatherIcon::kNone;
  DayPart dayPart = DayPart::kAllDay;
  WindIcon wind = WindIcon::kNone;
};

// Condition codes are what the PIC stores: 8-bit values, 0-143 meaningful (see
// AmbientRecords::conditionCode()). kNoConditionCode means no data and shows no icon.
constexpr uint8_t kNoConditionCode = 0xFF;

// ---- Wind ('G' record; not shown by the Flurry, whose wind icon is part of the condition) ----

// 16 compass points plus calm, in the order the 'G' record encodes them [I].
enum class WindDirection : uint8_t {
  kNorth,
  kNorthNortheast,
  kNortheast,
  kEastNortheast,
  kEast,
  kEastSoutheast,
  kSoutheast,
  kSouthSoutheast,
  kSouth,
  kSouthSouthwest,
  kSouthwest,
  kWestSouthwest,
  kWest,
  kWestNorthwest,
  kNorthwest,
  kNorthNorthwest,
  kCalm,
};

struct Wind {
  static constexpr uint8_t kMaxSpeed = 201;

  uint8_t speed = 0; // 0-201 [I: mph]
  WindDirection direction = WindDirection::kCalm;
};

// ---- City weather ----

struct PollenFlags {
  bool first = false;
  bool second = false;
};

struct DailyForecast {
  // Sent in 2.5 °F steps, -102 to +123 °F.
  std::optional<int16_t> highF;
  std::optional<int16_t> lowF;
  uint8_t conditionCode = kNoConditionCode; // AmbientRecords::conditionCode(WeatherCondition)
};

struct CityWeather {
  static constexpr size_t kForecastDayCount = 8;
  static constexpr size_t kMaxNameLength = 25;
  static constexpr uint8_t kMaxHRecordValue = 21;

  // The city's local calendar date of days[0], as days since 1970-01-01. The PIC accepts forecasts
  // starting on the UTC date of the frame or the day before, which covers every US time zone
  // (local evening = UTC's next day). When the start falls further behind, the encoder drops the
  // days that have passed.
  int64_t forecastStartUnixDay = 0;
  std::array<DailyForecast, kForecastDayCount> days;

  std::optional<int16_t> currentTemperatureF; // 1 °F steps, -101 to +126 °F

  // The 'I' record's two flags, which drive the high-pollen icon. How the display combines them
  // (possibly with other fields) is still being worked out (docs/FLEX_generator_spec.md section 13).
  // Missing: the PIC keeps its previous value.
  std::optional<PollenFlags> pollenFlags;

  // Up to 25 characters 0x20-0x7D, shown as text on the display (its city menu has its own list
  // of names). Empty: no 'J' record is sent.
  std::string name;

  // Fields the PIC stores and reports that the display doesn't show directly; K, G and H may
  // affect the pollen icon (under investigation). Missing values leave the PIC's copy unchanged,
  // except the second temperature (missing = no data).
  uint8_t currentConditionCode = kNoConditionCode;
  std::optional<int16_t> secondTemperatureF; // 'K' record, -101 to +126 °F [I]
  std::optional<Wind> wind; // 'G' record [I]
  std::optional<uint8_t> hRecordValue; // 'H' record, 0-21 [I]
};
