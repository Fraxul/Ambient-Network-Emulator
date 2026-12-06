#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

// Weather for one of the Flurry's 152 cities, holding what the clock can store, at the resolution
// it stores it. Encoded into Ambient records by AmbientRecords; field layouts are in
// docs/Broadcast_data_format.md. Meanings marked [I] are inferred from the PIC firmware and not yet
// confirmed on the display.
//
// The display shows, for the selected city: the current temperature, today's and tomorrow's
// high/low and weather icons (forecast days 0 and 1), a "high pollen" icon, and the name. Without a
// current temperature it shows "IN NETWORK-PLS WAIT 1 HR" in place of the name. (Confirmed on
// hardware; the current condition code is not shown as an icon.)

// Condition codes are 8-bit values (0-143 are meaningful to the PIC); kNoConditionCode shows no
// icon. Their meaning is still being mapped out on the display; see SyntheticWeather.
constexpr uint8_t kNoConditionCode = 0xFF;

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

struct DailyForecast {
  // Sent in 2.5 °F steps, -102 to +123 °F.
  std::optional<int16_t> highF;
  std::optional<int16_t> lowF;
  uint8_t conditionCode = kNoConditionCode;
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
  uint8_t currentConditionCode = kNoConditionCode;

  // Fields the PIC stores whose meaning on the display is not known yet. Missing values leave the
  // PIC's copy unchanged, except the second temperature (missing = no data).
  std::optional<int16_t> secondTemperatureF; // 'K' record [I]
  std::optional<Wind> wind; // 'G' record [I]
  std::optional<uint8_t> hRecordValue; // 'H' record, 0-21 [I: perhaps the pollen level]
  std::optional<bool> iRecordFirstFlag; // 'I' record [I]
  std::optional<bool> iRecordSecondFlag;

  // Up to 25 characters 0x20-0x7D, shown as text on the display (its city menu has its own list
  // of names). Empty: no 'J' record is sent.
  std::string name;
};
