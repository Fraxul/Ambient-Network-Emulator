#include "net/SettingsStore.h"

#include "esp_check.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <vector>

namespace {

constexpr const char* kTag = "Settings";
constexpr const char* kNamespace = "settings";

// NVS keys (at most 15 characters).
constexpr const char* kWiFiSSIDKey = "wifi_ssid";
constexpr const char* kWiFiPasswordKey = "wifi_password";
constexpr const char* kNTPServerKey = "ntp_server";
constexpr const char* kLatitudeKey = "latitude_udeg";
constexpr const char* kLongitudeKey = "longitude_udeg";
constexpr const char* kTimeZoneKey = "time_zone";

// Reads a string key into `value`; leaves it unchanged if the key is missing.
esp_err_t readString(nvs_handle_t handle, const char* key, std::string& value) {
  size_t length = 0;
  esp_err_t result = nvs_get_str(handle, key, nullptr, &length);
  if (result == ESP_ERR_NVS_NOT_FOUND)
    return ESP_OK;
  ESP_RETURN_ON_ERROR(result, kTag, "reading %s failed", key);
  std::vector<char> buffer(length);
  ESP_RETURN_ON_ERROR(nvs_get_str(handle, key, buffer.data(), &length), kTag, "reading %s failed", key);
  value.assign(buffer.data());
  return ESP_OK;
}

esp_err_t readInt32(nvs_handle_t handle, const char* key, int32_t& value) {
  const esp_err_t result = nvs_get_i32(handle, key, &value);
  if (result == ESP_ERR_NVS_NOT_FOUND)
    return ESP_OK;
  ESP_RETURN_ON_ERROR(result, kTag, "reading %s failed", key);
  return ESP_OK;
}

esp_err_t writeSettings(const DeviceSettings& settings) {
  nvs_handle_t handle = 0;
  ESP_RETURN_ON_ERROR(nvs_open(kNamespace, NVS_READWRITE, &handle), kTag, "nvs_open failed");
  esp_err_t result = nvs_set_str(handle, kWiFiSSIDKey, settings.wifiSSID.c_str());
  if (result == ESP_OK)
    result = nvs_set_str(handle, kWiFiPasswordKey, settings.wifiPassword.c_str());
  if (result == ESP_OK)
    result = nvs_set_str(handle, kNTPServerKey, settings.ntpServer.c_str());
  if (result == ESP_OK)
    result = nvs_set_i32(handle, kLatitudeKey, settings.latitudeMicrodegrees);
  if (result == ESP_OK)
    result = nvs_set_i32(handle, kLongitudeKey, settings.longitudeMicrodegrees);
  if (result == ESP_OK)
    result = nvs_set_str(handle, kTimeZoneKey, settings.timeZone.c_str());
  if (result == ESP_OK)
    result = nvs_commit(handle);
  nvs_close(handle);
  ESP_RETURN_ON_ERROR(result, kTag, "writing settings failed");
  return ESP_OK;
}

} // namespace

esp_err_t SettingsStore::load() {
  esp_err_t result = nvs_flash_init();
  if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_LOGW(kTag, "NVS unreadable (%s); erasing it", esp_err_to_name(result));
    ESP_RETURN_ON_ERROR(nvs_flash_erase(), kTag, "nvs_flash_erase failed");
    result = nvs_flash_init();
  }
  ESP_RETURN_ON_ERROR(result, kTag, "nvs_flash_init failed");

  DeviceSettings settings;
  nvs_handle_t handle = 0;
  result = nvs_open(kNamespace, NVS_READONLY, &handle);
  if (result == ESP_ERR_NVS_NOT_FOUND) {
    ESP_LOGI(kTag, "no saved settings; using defaults");
  } else {
    ESP_RETURN_ON_ERROR(result, kTag, "nvs_open failed");
    result = readString(handle, kWiFiSSIDKey, settings.wifiSSID);
    if (result == ESP_OK)
      result = readString(handle, kWiFiPasswordKey, settings.wifiPassword);
    if (result == ESP_OK)
      result = readString(handle, kNTPServerKey, settings.ntpServer);
    if (result == ESP_OK)
      result = readInt32(handle, kLatitudeKey, settings.latitudeMicrodegrees);
    if (result == ESP_OK)
      result = readInt32(handle, kLongitudeKey, settings.longitudeMicrodegrees);
    if (result == ESP_OK)
      result = readString(handle, kTimeZoneKey, settings.timeZone);
    nvs_close(handle);
    ESP_RETURN_ON_ERROR(result, kTag, "loading settings failed");
  }
  if (settings.ntpServer.empty())
    settings.ntpServer = DeviceSettings::kDefaultNTPServer;

  ESP_LOGI(kTag, "Wi-Fi network \"%s\", NTP server %s, location %.6f, %.6f, time zone \"%s\"", settings.wifiSSID.c_str(), settings.ntpServer.c_str(), settings.latitudeMicrodegrees / 1e6, settings.longitudeMicrodegrees / 1e6, settings.timeZone.c_str());
  std::lock_guard lock(m_mutex);
  m_settings = std::move(settings);
  return ESP_OK;
}

DeviceSettings SettingsStore::settings() const {
  std::lock_guard lock(m_mutex);
  return m_settings;
}

esp_err_t SettingsStore::update(const std::function<void(DeviceSettings&)>& change) {
  std::lock_guard lock(m_mutex);
  DeviceSettings settings = m_settings;
  change(settings);
  ESP_RETURN_ON_ERROR(writeSettings(settings), kTag, "settings not saved");
  m_settings = std::move(settings);
  return ESP_OK;
}
