#include "net/NTPClient.h"

#include "common/UTCDateTime.h"
#include "net/SettingsStore.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_sntp.h"
#include "esp_timer.h"

#include <cinttypes>
#include <sys/time.h>

namespace {

constexpr const char* kTag = "NTP";

constexpr EventBits_t kSyncedBit = BIT0;

int64_t currentUnixMicroseconds() {
  timeval now;
  gettimeofday(&now, nullptr);
  return int64_t{now.tv_sec} * 1000000 + now.tv_usec;
}

} // namespace

NTPClient* NTPClient::s_instance = nullptr;

NTPClient::NTPClient(SettingsStore* settingsStore) :
  m_settingsStore(settingsStore) {}

esp_err_t NTPClient::start() {
  ESP_RETURN_ON_FALSE(!s_instance, ESP_ERR_INVALID_STATE, kTag, "an NTP client is already running");
  m_events = xEventGroupCreate();
  ESP_RETURN_ON_FALSE(m_events, ESP_ERR_NO_MEM, kTag, "event group creation failed");

  const std::string server = m_settingsStore->settings().ntpServer;
  std::lock_guard serverLock(m_serverMutex);
  m_activeServerIndex = 0;
  m_serverNames[m_activeServerIndex] = server;
  {
    std::lock_guard statusLock(m_statusMutex);
    m_server = server;
  }
  s_instance = this;

  esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
  esp_sntp_set_sync_mode(SNTP_SYNC_MODE_IMMED);
  esp_sntp_set_sync_interval(kSyncIntervalSeconds * 1000u);
  esp_sntp_set_time_sync_notification_cb(handleTimeSync);
  esp_sntp_setservername(0, m_serverNames[m_activeServerIndex].c_str());
  esp_sntp_init();
  ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, handleGotIP, this, nullptr), kTag, "event registration failed");

  ESP_LOGI(kTag, "syncing with %s (then every %" PRIu32 " h)", server.c_str(), kSyncIntervalSeconds / 3600);
  return ESP_OK;
}

void NTPClient::applySettings() {
  const std::string server = m_settingsStore->settings().ntpServer;
  std::lock_guard serverLock(m_serverMutex);
  if (s_instance != this || server == m_serverNames[m_activeServerIndex])
    return;

  const size_t newIndex = 1 - m_activeServerIndex;
  m_serverNames[newIndex] = server;
  // Synchronous: when it returns, lwIP has switched to the new slot.
  esp_sntp_setservername(0, m_serverNames[newIndex].c_str());
  m_activeServerIndex = newIndex;
  {
    std::lock_guard statusLock(m_statusMutex);
    m_server = server;
  }
  esp_sntp_restart();
  ESP_LOGI(kTag, "NTP server changed to %s", server.c_str());
}

bool NTPClient::waitForFirstSync(TickType_t timeout) const {
  if (!m_events)
    return false;
  return (xEventGroupWaitBits(m_events, kSyncedBit, pdFALSE, pdTRUE, timeout) & kSyncedBit) != 0;
}

NTPClient::Status NTPClient::status() const {
  std::lock_guard lock(m_statusMutex);
  Status status;
  status.server = m_server;
  status.hasSynced = m_hasSynced;
  if (m_hasSynced)
    status.secondsSinceSync = static_cast<uint32_t>((esp_timer_get_time() - m_lastSyncTimerUs) / 1000000);
  return status;
}

void NTPClient::handleTimeSync(timeval*) {
  // Runs on the TCP/IP task, just after lwIP has set the clock.
  if (s_instance)
    s_instance->recordSync();
}

void NTPClient::handleGotIP(void* self, esp_event_base_t, int32_t, void*) {
  // A new connection: don't wait for lwIP's retry timer (or the next scheduled sync).
  if (static_cast<NTPClient*>(self) == s_instance)
    esp_sntp_restart();
}

void NTPClient::recordSync() {
  // Read together, so the pair is consistent however late this callback runs.
  const int64_t timerUs = esp_timer_get_time();
  const int64_t unixUs = currentUnixMicroseconds();

  bool isFirstSync = false;
  int64_t elapsedUs = 0;
  int64_t errorUs = 0; // how far the clock was ahead of the server's time (negative: behind)
  {
    std::lock_guard lock(m_statusMutex);
    isFirstSync = !m_hasSynced;
    if (!isFirstSync) {
      // Had the clock not been stepped, it would read the last sync's time plus the time elapsed
      // since (the clock runs from the same crystal as esp_timer).
      elapsedUs = timerUs - m_lastSyncTimerUs;
      errorUs = m_lastSyncUnixUs + elapsedUs - unixUs;
    }
    m_hasSynced = true;
    m_lastSyncTimerUs = timerUs;
    m_lastSyncUnixUs = unixUs;
  }

  if (isFirstSync) {
    const UTCDateTime dateTime = UTCDateTime::fromUnixSeconds(unixUs / 1000000);
    ESP_LOGI(kTag, "clock set to %04" PRId32 "-%02u-%02u %02u:%02u:%02u UTC", dateTime.year, dateTime.month, dateTime.day, dateTime.hour, dateTime.minute, dateTime.second);
    xEventGroupSetBits(m_events, kSyncedBit);
    return;
  }
  const int64_t errorPPM = elapsedUs > 0 ? errorUs * 1000000 / elapsedUs : 0;
  ESP_LOGI(kTag, "clock was off by %+" PRId64 " ms after %" PRId64 " min (%+" PRId64 " ppm); corrected", errorUs / 1000, elapsedUs / 60000000, errorPPM);
}
