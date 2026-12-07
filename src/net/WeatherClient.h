#pragma once

#include "ambient/CityWeather.h"
#include "weather/NWSResponseParsers.h"

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

class JSONStreamParser;
class SettingsStore;
class TimeSyncSource;
class WeatherTable;

// Fetches the weather for the location in the settings from the National Weather Service API
// (api.weather.gov, HTTPS) and puts it in every city slot of a WeatherTable: the Flurry's data
// model has 152 cities, but there is only one location of interest. Runs its own task.
//
// - Grid point lookup (/points/{latitude},{longitude}): at start, when the location changes, and
//   once a day. The time zone it reports goes to the TimeSyncSource (daylight-saving flag) and is
//   saved in the settings for the next boot.
// - Forecasts: the 12-hour periods and the first kHourlyPeriodCount hourly periods, every
//   kFetchIntervalSeconds.
// - The table is rebuilt from the latest forecasts after every fetch and at the start of every
//   hour, which moves the current temperature to the new hour and rolls the date over at local
//   midnight. NWSConversion::buildCityWeather() describes the result. With the hourly forecast in
//   hand, the current temperature keeps updating through a two-day outage.
// - A failed round is retried after kFirstRetrySeconds, doubling up to kMaxRetrySeconds.
// - With no location set (0, 0), or after the location changes, the table is emptied: the clock
//   shows "IN NETWORK-PLS WAIT 1 HR" until weather arrives.
//
// HTTPS needs the clock set (certificate validity), so start it after the first NTP sync.
// Thread-safe.
class WeatherClient {
public:
  static constexpr size_t kHourlyPeriodCount = 48;
  static constexpr size_t kMaxForecastPeriodCount = 16; // the 12-hour forecast has 14
  static constexpr uint32_t kFetchIntervalSeconds = 60 * 60;
  static constexpr uint32_t kPointRefreshSeconds = 24 * 60 * 60;
  static constexpr uint32_t kFirstRetrySeconds = 60;
  static constexpr uint32_t kMaxRetrySeconds = 30 * 60;

  struct Status {
    bool hasLocation = false;
    bool isRunning = false;
    std::string placeName; // "Mountain Top, PA", once looked up
    std::string forecastOffice; // "BGM"
    std::string timeZone; // IANA name; empty if not known yet
    bool isTimeZoneKnown = false; // a US zone this firmware has rules for
    bool isDaylightSavingTime = false; // in that zone, now
    bool hasForecast = false; // both forecasts fetched at least once
    uint32_t secondsSinceForecast = 0; // since the older of the two was fetched, if hasForecast
    std::optional<int16_t> currentTemperatureF;
    std::string currentConditions; // "Rain Showers"
    std::optional<int16_t> todayHighF;
    std::optional<int16_t> todayLowF;
    std::string lastError; // the latest failed round's problem; empty after a successful round
  };

  WeatherClient(SettingsStore*, WeatherTable*, TimeSyncSource*);
  WeatherClient(const WeatherClient&) = delete;
  WeatherClient& operator=(const WeatherClient&) = delete;

  // Gives the TimeSyncSource the saved time zone at once, then starts the task.
  esp_err_t start();

  // The location in the settings may have changed: look again now.
  void applySettings();

  Status status() const;

private:
  struct Location {
    int32_t latitudeMicrodegrees = 0;
    int32_t longitudeMicrodegrees = 0;

    bool operator==(const Location& other) const { return latitudeMicrodegrees == other.latitudeMicrodegrees && longitudeMicrodegrees == other.longitudeMicrodegrees; }
    bool operator!=(const Location& other) const { return !(*this == other); }
  };

  static void runTask(void* self);
  void run();
  // One round: the grid point if due, then both forecasts. Returns whether everything succeeded.
  bool fetchAll(const Location&, int64_t unixSeconds);
  bool fetchPoint(const Location&, int64_t unixSeconds);
  bool fetchForecasts();
  void applyTimeZone(const std::string& timeZone);
  void forgetLocation();
  void rebuildTable(int64_t unixSeconds);
  int32_t utcOffsetMinutes(int64_t unixSeconds) const;
  // GETs `url` (following redirects) and parses the body with `handler`, whatever the status (error
  // responses carry a message). Returns ESP_OK for a 200 response the parser read completely or
  // stopped early; otherwise sets `outError`. `outHTTPStatus` is 0 if no response arrived.
  esp_err_t fetchJSON(const std::string& url, JSONStreamParser::Handler*, int32_t& outHTTPStatus, std::string& outError);
  void setError(const std::string&);

  SettingsStore* m_settingsStore;
  WeatherTable* m_weatherTable;
  TimeSyncSource* m_timeSyncSource;
  TaskHandle_t m_task = nullptr;
  std::string m_userAgent;

  // Task state.
  std::optional<Location> m_location; // the location the data below is for
  std::optional<NWSPoint> m_point;
  int64_t m_pointUnixSeconds = 0; // when it was looked up
  std::vector<NWSForecastPeriod> m_forecastPeriods;
  std::vector<NWSForecastPeriod> m_hourlyPeriods;
  std::optional<CityWeather> m_lastWeather;
  std::string m_displayName; // the place, for the clock's text line when there's no hourly forecast
  std::vector<char> m_readBuffer;

  mutable std::mutex m_statusMutex; // guards the members below
  Status m_status;
  int64_t m_forecastTimerUs = 0; // esp_timer_get_time() when the 12-hour forecast was fetched
  int64_t m_hourlyTimerUs = 0; // and the hourly one
  bool m_hasForecastPeriods = false;
  bool m_hasHourlyPeriods = false;
};
