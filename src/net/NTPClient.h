#pragma once

#include "esp_err.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#include <array>
#include <cstdint>
#include <mutex>
#include <string>

class SettingsStore;
struct timeval;

// Sets the system clock from the NTP server in the settings, using ESP-IDF's SNTP client (lwIP).
//
// - The first request goes out at start(). Until a sync succeeds, lwIP retries on its own (after
//   15 s, doubling up to 150 s), and the request is sent again at once whenever the station gets
//   an IP address.
// - After a sync, the next one is due kSyncIntervalSeconds later.
// - Each sync steps the clock (settimeofday). FlexTransmitter notices the step and realigns its
//   stream.
//
// Thread-safe.
class NTPClient {
public:
  static constexpr uint32_t kSyncIntervalSeconds = 12 * 60 * 60;

  struct Status {
    std::string server; // the server in use
    bool hasSynced = false;
    uint32_t secondsSinceSync = 0; // if hasSynced
  };

  explicit NTPClient(SettingsStore*);
  NTPClient(const NTPClient&) = delete;
  NTPClient& operator=(const NTPClient&) = delete;

  // Starts SNTP with the server from the settings. Needs the TCP/IP stack and the default event
  // loop, so call it after WiFiManager::start(). Only one NTPClient can be started.
  esp_err_t start();

  // Switches to the settings' NTP server, if it changed, and sends a request to it at once.
  void applySettings();

  // Waits until the clock has been set at least once. Returns false on timeout.
  bool waitForFirstSync(TickType_t timeout) const;

  Status status() const;

private:
  static void handleTimeSync(timeval*);
  static void handleGotIP(void* self, esp_event_base_t, int32_t eventID, void* eventData);
  void recordSync();

  static NTPClient* s_instance; // for lwIP's sync callback, which takes no context

  SettingsStore* m_settingsStore;
  EventGroupHandle_t m_events = nullptr;

  // lwIP keeps a pointer to the server name rather than a copy. A new name goes into the slot
  // lwIP isn't using, and the old one stays intact until the next change.
  std::mutex m_serverMutex; // serializes server changes
  std::array<std::string, 2> m_serverNames;
  size_t m_activeServerIndex = 0;

  mutable std::mutex m_statusMutex; // guards the members below
  std::string m_server;
  bool m_hasSynced = false;
  int64_t m_lastSyncTimerUs = 0; // esp_timer_get_time() at the last sync
  int64_t m_lastSyncUnixUs = 0; // system time at the last sync
};
