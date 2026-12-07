#pragma once

#include "esp_err.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

// User settings, set through the web UI.
struct DeviceSettings {
  static constexpr const char* kDefaultNTPServer = "pool.ntp.org";
  static constexpr size_t kMaxSSIDLength = 32; // 802.11 limit
  static constexpr size_t kMaxWiFiPasswordLength = 64; // WPA2: 63-character passphrase or 64 hex digits
  static constexpr size_t kMaxNTPServerLength = 253; // longest DNS name
  static constexpr size_t kMaxTimeZoneLength = 64;

  std::string wifiSSID; // empty: no client network configured
  std::string wifiPassword;
  std::string ntpServer = kDefaultNTPServer;
  int32_t latitudeMicrodegrees = 0; // north positive
  int32_t longitudeMicrodegrees = 0; // east positive
  // Not set by the user: the IANA time zone the National Weather Service reports for the location
  // (e.g. "America/New_York"), remembered so the clock's daylight-saving flag is right from boot.
  // Empty until the first lookup.
  std::string timeZone;
};

// Keeps DeviceSettings in NVS (namespace "settings"). NVS is untouched by reflashing the app, so
// the settings survive firmware updates. Thread-safe.
class SettingsStore {
public:
  // Initializes NVS (erasing it only if it is unreadable: full or written by a newer layout) and
  // loads the settings. Keys that are missing keep their defaults.
  esp_err_t load();

  DeviceSettings settings() const;

  // Applies `change` to the settings and writes them to NVS, atomically with respect to other
  // updates. On a write error the in-memory settings are left unchanged.
  esp_err_t update(const std::function<void(DeviceSettings&)>& change);

private:
  mutable std::mutex m_mutex;
  DeviceSettings m_settings;
};
