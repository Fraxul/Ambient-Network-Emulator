#include "net/WeatherClient.h"

#include "ambient/TimeSyncSource.h"
#include "ambient/WeatherTable.h"
#include "common/JSONStreamParser.h"
#include "common/USTimeZone.h"
#include "net/SettingsStore.h"
#include "weather/NWSConversion.h"

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <ctime>
#include <memory>
#include <type_traits>

namespace {

constexpr const char* kTag = "Weather";

constexpr uint32_t kTaskStackBytes = 8192; // TLS handshakes run on this task
constexpr UBaseType_t kTaskPriority = tskIDLE_PRIORITY + 1;

constexpr const char* kPointsURLFormat = "https://api.weather.gov/points/%.4f,%.4f"; // the API takes at most 4 decimals
constexpr const char* kProjectURL = "https://github.com/Fraxul/Ambient-Network-Emulator";
constexpr int32_t kRequestTimeoutMs = 15000;
constexpr int32_t kReceiveBufferBytes = 2048; // must hold the longest response header line
constexpr int32_t kTransmitBufferBytes = 1024;
constexpr size_t kReadChunkBytes = 1024;
constexpr uint32_t kMaxRedirects = 3;
constexpr int64_t kSecondsPerHour = 3600;

using HTTPClientPointer = std::unique_ptr<std::remove_pointer_t<esp_http_client_handle_t>, decltype(&esp_http_client_cleanup)>;

bool isRedirect(int32_t httpStatus) { return httpStatus == 301 || httpStatus == 302 || httpStatus == 303 || httpStatus == 307 || httpStatus == 308; }

// "HTTP 404: Unable to provide data for requested point 48.85,2.35"
std::string describeFailure(const std::string& error, const std::string& detail) { return detail.empty() ? error : error + ": " + detail; }

const NWSForecastPeriod* periodContaining(const std::vector<NWSForecastPeriod>& periods, int64_t unixSeconds) {
  for (const NWSForecastPeriod& period : periods) {
    if (unixSeconds >= period.startUnixSeconds && unixSeconds < period.endUnixSeconds)
      return &period;
  }
  return nullptr;
}

} // namespace

WeatherClient::WeatherClient(SettingsStore* settingsStore, WeatherTable* weatherTable, TimeSyncSource* timeSyncSource) :
  m_settingsStore(settingsStore),
  m_weatherTable(weatherTable),
  m_timeSyncSource(timeSyncSource) {}

esp_err_t WeatherClient::start() {
  ESP_RETURN_ON_FALSE(!m_task, ESP_ERR_INVALID_STATE, kTag, "already started");
  // The NWS asks clients to identify themselves and give a way to reach their authors.
  m_userAgent = std::string("AmbientNetworkEmulator/") + esp_app_get_description()->version + " (" + kProjectURL + ")";

  const std::string savedTimeZone = m_settingsStore->settings().timeZone;
  if (!savedTimeZone.empty())
    applyTimeZone(savedTimeZone);

  {
    std::lock_guard lock(m_statusMutex);
    m_status.isRunning = true;
  }
  ESP_RETURN_ON_FALSE(xTaskCreate(runTask, "Weather", kTaskStackBytes, this, kTaskPriority, &m_task) == pdPASS, ESP_ERR_NO_MEM, kTag, "task creation failed");
  return ESP_OK;
}

void WeatherClient::applySettings() {
  if (m_task)
    xTaskNotifyGive(m_task);
}

WeatherClient::Status WeatherClient::status() const {
  std::lock_guard lock(m_statusMutex);
  Status status = m_status;
  status.hasForecast = m_hasForecastPeriods && m_hasHourlyPeriods;
  if (status.hasForecast)
    status.secondsSinceForecast = static_cast<uint32_t>((esp_timer_get_time() - std::min(m_forecastTimerUs, m_hourlyTimerUs)) / 1000000);
  if (status.isTimeZoneKnown) {
    const std::optional<USTimeZone> zone = USTimeZone::fromIANAName(status.timeZone);
    status.isDaylightSavingTime = zone && zone->isDaylightSavingTime(std::time(nullptr));
  }
  return status;
}

void WeatherClient::runTask(void* self) { static_cast<WeatherClient*>(self)->run(); }

void WeatherClient::run() {
  int64_t nextFetchUnixSeconds = 0;
  uint32_t retryDelaySeconds = kFirstRetrySeconds;
  int64_t lastRebuildHour = -1;

  while (true) {
    const DeviceSettings settings = m_settingsStore->settings();
    const Location location{settings.latitudeMicrodegrees, settings.longitudeMicrodegrees};
    const bool hasLocation = location != Location{};
    if (!m_location || *m_location != location) {
      if (m_location)
        ESP_LOGI(kTag, "location changed; dropping the old weather");
      forgetLocation();
      m_location = location;
      nextFetchUnixSeconds = 0;
      retryDelaySeconds = kFirstRetrySeconds;
      std::lock_guard lock(m_statusMutex);
      m_status.hasLocation = hasLocation;
    }
    if (!hasLocation) {
      ESP_LOGW(kTag, "no location set; no weather until one is saved");
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }

    int64_t now = std::time(nullptr);
    if (now >= nextFetchUnixSeconds) {
      if (fetchAll(location, now)) {
        nextFetchUnixSeconds = now + kFetchIntervalSeconds;
        retryDelaySeconds = kFirstRetrySeconds;
      } else {
        ESP_LOGW(kTag, "retrying in %" PRIu32 " s", retryDelaySeconds);
        nextFetchUnixSeconds = now + retryDelaySeconds;
        retryDelaySeconds = std::min(retryDelaySeconds * 2, kMaxRetrySeconds);
      }
      now = std::time(nullptr);
      rebuildTable(now);
      lastRebuildHour = now / kSecondsPerHour;
    } else if (now / kSecondsPerHour != lastRebuildHour) {
      rebuildTable(now);
      lastRebuildHour = now / kSecondsPerHour;
    }

    // Sleep until the next fetch or the next hour, or until the settings change.
    const int64_t nextHour = (now / kSecondsPerHour + 1) * kSecondsPerHour;
    const int64_t sleepSeconds = std::clamp<int64_t>(std::min(nextFetchUnixSeconds, nextHour) - now, 1, kSecondsPerHour);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(static_cast<uint32_t>(sleepSeconds) * 1000));
  }
}

bool WeatherClient::fetchAll(const Location& location, int64_t unixSeconds) {
  if (!m_point || unixSeconds - m_pointUnixSeconds >= kPointRefreshSeconds) {
    if (!fetchPoint(location, unixSeconds) && !m_point)
      return false;
  }
  if (!fetchForecasts())
    return false;
  setError("");
  ESP_LOGI(kTag, "forecast updated (%u + %u periods); free heap %u bytes, lowest %u", static_cast<unsigned>(m_forecastPeriods.size()), static_cast<unsigned>(m_hourlyPeriods.size()), static_cast<unsigned>(esp_get_free_heap_size()), static_cast<unsigned>(esp_get_minimum_free_heap_size()));
  return true;
}

bool WeatherClient::fetchPoint(const Location& location, int64_t unixSeconds) {
  char url[96];
  std::snprintf(url, sizeof(url), kPointsURLFormat, location.latitudeMicrodegrees / 1e6, location.longitudeMicrodegrees / 1e6);
  NWSPointParser parser;
  int32_t httpStatus = 0;
  std::string error;
  if (fetchJSON(url, &parser, httpStatus, error) != ESP_OK || !parser.isComplete()) {
    if (httpStatus == 404)
      error = "the National Weather Service has no forecast for this location (it covers the US only).";
    else
      error = describeFailure(error.empty() ? "no forecast links in the response" : error, parser.errorDetail());
    setError("Location lookup failed: " + error);
    return false;
  }

  NWSPoint point = parser.point();
  ESP_LOGI(kTag, "location: %s, %s; office %s; time zone %s", point.city.c_str(), point.state.c_str(), point.gridID.c_str(), point.timeZone.c_str());
  m_displayName = NWSConversion::displayName(point);
  {
    std::lock_guard lock(m_statusMutex);
    m_status.placeName = point.city + (point.state.empty() ? "" : ", " + point.state);
    m_status.forecastOffice = point.gridID;
  }
  if (!point.timeZone.empty())
    applyTimeZone(point.timeZone);
  m_point = std::move(point);
  m_pointUnixSeconds = unixSeconds;
  return true;
}

bool WeatherClient::fetchForecasts() {
  std::string firstError;
  bool isGridGone = false;

  NWSForecastParser forecastParser(kMaxForecastPeriodCount);
  int32_t httpStatus = 0;
  std::string error;
  if (fetchJSON(m_point->forecastURL, &forecastParser, httpStatus, error) != ESP_OK || forecastParser.periods().empty()) {
    firstError = "Forecast: " + describeFailure(error.empty() ? "no periods in the response" : error, forecastParser.errorDetail());
    isGridGone = httpStatus == 404;
  } else {
    m_forecastPeriods = std::move(forecastParser.periods());
    std::lock_guard lock(m_statusMutex);
    m_forecastTimerUs = esp_timer_get_time();
    m_hasForecastPeriods = true;
  }

  NWSForecastParser hourlyParser(kHourlyPeriodCount);
  error.clear();
  if (fetchJSON(m_point->hourlyForecastURL, &hourlyParser, httpStatus, error) != ESP_OK || hourlyParser.periods().empty()) {
    if (firstError.empty())
      firstError = "Hourly forecast: " + describeFailure(error.empty() ? "no periods in the response" : error, hourlyParser.errorDetail());
    isGridGone = isGridGone || httpStatus == 404;
  } else {
    m_hourlyPeriods = std::move(hourlyParser.periods());
    std::lock_guard lock(m_statusMutex);
    m_hourlyTimerUs = esp_timer_get_time();
    m_hasHourlyPeriods = true;
  }

  if (isGridGone) {
    // The forecast grid was redrawn: look the location up again next round.
    m_pointUnixSeconds = 0;
  }
  if (!firstError.empty()) {
    setError(firstError);
    return false;
  }
  return true;
}

void WeatherClient::applyTimeZone(const std::string& timeZone) {
  const std::optional<USTimeZone> zone = USTimeZone::fromIANAName(timeZone);
  if (!zone)
    ESP_LOGW(kTag, "no daylight-saving rules for time zone %s; the clock's DST flag stays off", timeZone.c_str());
  m_timeSyncSource->setTimeZone(zone);
  {
    std::lock_guard lock(m_statusMutex);
    m_status.timeZone = timeZone;
    m_status.isTimeZoneKnown = zone.has_value();
  }
  if (m_settingsStore->settings().timeZone != timeZone) {
    if (m_settingsStore->update([&](DeviceSettings& settings) { settings.timeZone = timeZone; }) == ESP_OK)
      ESP_LOGI(kTag, "time zone set to %s", timeZone.c_str());
  }
}

void WeatherClient::forgetLocation() {
  m_point.reset();
  m_pointUnixSeconds = 0;
  m_forecastPeriods.clear();
  m_hourlyPeriods.clear();
  m_lastWeather.reset();
  m_displayName.clear();
  for (size_t city = 0; city < WeatherTable::kCityCount; ++city)
    m_weatherTable->clearCity(city);

  std::lock_guard lock(m_statusMutex);
  const Status previous = m_status;
  m_status = Status();
  m_status.isRunning = previous.isRunning;
  m_status.timeZone = previous.timeZone; // still in use until the new location's lookup
  m_status.isTimeZoneKnown = previous.isTimeZoneKnown;
  m_hasForecastPeriods = false;
  m_hasHourlyPeriods = false;
}

void WeatherClient::rebuildTable(int64_t unixSeconds) {
  if (m_forecastPeriods.empty() && m_hourlyPeriods.empty())
    return;
  CityWeather weather = NWSConversion::buildCityWeather(m_displayName, m_forecastPeriods, m_hourlyPeriods, unixSeconds, utcOffsetMinutes(unixSeconds), m_lastWeather ? &*m_lastWeather : nullptr);
  for (size_t city = 0; city < WeatherTable::kCityCount; ++city)
    m_weatherTable->setCity(city, weather);

  const NWSForecastPeriod* currentPeriod = periodContaining(m_hourlyPeriods, unixSeconds);
  if (weather.currentTemperatureF)
    ESP_LOGI(kTag, "now %d F, \"%s\"; today %s/%s F", *weather.currentTemperatureF, weather.name.c_str(), weather.days[0].highF ? std::to_string(*weather.days[0].highF).c_str() : "-", weather.days[0].lowF ? std::to_string(*weather.days[0].lowF).c_str() : "-");
  else
    ESP_LOGW(kTag, "no current temperature: the hourly forecast doesn't cover the present");
  {
    std::lock_guard lock(m_statusMutex);
    m_status.currentTemperatureF = weather.currentTemperatureF;
    m_status.currentConditions = currentPeriod ? currentPeriod->shortForecast : std::string();
    m_status.todayHighF = weather.days[0].highF;
    m_status.todayLowF = weather.days[0].lowF;
  }
  m_lastWeather = std::move(weather);
}

int32_t WeatherClient::utcOffsetMinutes(int64_t unixSeconds) const {
  if (const std::optional<USTimeZone> zone = m_timeSyncSource->timeZone())
    return zone->utcOffsetMinutes(unixSeconds);
  // Unknown zone: the offset the forecast itself gives.
  if (const NWSForecastPeriod* period = periodContaining(m_hourlyPeriods, unixSeconds))
    return period->utcOffsetMinutes;
  if (!m_forecastPeriods.empty())
    return m_forecastPeriods.front().utcOffsetMinutes;
  return 0;
}

esp_err_t WeatherClient::fetchJSON(const std::string& url, JSONStreamParser::Handler* handler, int32_t& outHTTPStatus, std::string& outError) {
  outHTTPStatus = 0;
  esp_http_client_config_t config = {};
  config.url = url.c_str();
  config.user_agent = m_userAgent.c_str();
  config.timeout_ms = kRequestTimeoutMs;
  config.buffer_size = kReceiveBufferBytes;
  config.buffer_size_tx = kTransmitBufferBytes;
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.keep_alive_enable = false;
  HTTPClientPointer client(esp_http_client_init(&config), esp_http_client_cleanup);
  if (!client) {
    outError = "out of memory";
    return ESP_ERR_NO_MEM;
  }
  esp_http_client_set_header(client.get(), "Accept", "application/geo+json");

  for (uint32_t redirectCount = 0;; ++redirectCount) {
    esp_err_t result = esp_http_client_open(client.get(), 0);
    if (result != ESP_OK) {
      outError = std::string("can't connect to api.weather.gov (") + esp_err_to_name(result) + ")";
      return result;
    }
    if (esp_http_client_fetch_headers(client.get()) < 0) {
      esp_http_client_close(client.get());
      outError = "no response from api.weather.gov";
      return ESP_FAIL;
    }
    outHTTPStatus = esp_http_client_get_status_code(client.get());
    if (!isRedirect(outHTTPStatus) || redirectCount >= kMaxRedirects)
      break;
    esp_http_client_flush_response(client.get(), nullptr);
    result = esp_http_client_set_redirection(client.get());
    esp_http_client_close(client.get());
    if (result != ESP_OK) {
      outError = "bad redirect";
      return result;
    }
  }

  ESP_LOGD(kTag, "GET %s: HTTP %" PRId32, url.c_str(), outHTTPStatus);
  JSONStreamParser parser(handler);
  m_readBuffer.resize(kReadChunkBytes);
  bool isConnectionLost = false;
  while (parser.status() == JSONStreamParser::Status::kNeedsMoreInput) {
    const int32_t count = esp_http_client_read(client.get(), m_readBuffer.data(), static_cast<int32_t>(m_readBuffer.size()));
    if (count < 0) {
      isConnectionLost = true;
      break;
    }
    if (count == 0) {
      parser.finish();
      break;
    }
    parser.parse(std::string_view(m_readBuffer.data(), static_cast<size_t>(count)));
  }
  // Closing early (the parser stopped) just drops the rest of the response.
  esp_http_client_close(client.get());

  if (outHTTPStatus != 200) {
    outError = "HTTP " + std::to_string(outHTTPStatus);
    return ESP_FAIL;
  }
  if (isConnectionLost) {
    outError = "connection lost while reading the response";
    return ESP_FAIL;
  }
  if (parser.status() == JSONStreamParser::Status::kError) {
    outError = "unreadable response";
    return ESP_FAIL;
  }
  return ESP_OK;
}

void WeatherClient::setError(const std::string& error) {
  if (!error.empty())
    ESP_LOGE(kTag, "%s", error.c_str());
  std::lock_guard lock(m_statusMutex);
  m_status.lastError = error;
}
