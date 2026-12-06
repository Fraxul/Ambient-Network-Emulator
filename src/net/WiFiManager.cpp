#include "net/WiFiManager.h"

#include "net/SettingsStore.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "mdns.h"

#include <algorithm>
#include <cctype>
#include <cinttypes>
#include <cstdio>
#include <cstring>

namespace {

constexpr const char* kTag = "WiFi";

constexpr uint32_t kTaskStackBytes = 4096;
constexpr UBaseType_t kTaskPriority = tskIDLE_PRIORITY + 5;
constexpr UBaseType_t kQueueLength = 16;
constexpr uint32_t kTickMs = 1000;

constexpr uint8_t kPortalChannel = 1; // until the station connects; then the portal follows it
constexpr uint8_t kMaxPortalClients = 4;

// Station reconnection: exponential backoff between attempts, and a longer floor while a client
// is on the portal, because each attempt scans all channels and takes the portal off its channel.
constexpr uint32_t kInitialRetryDelayMs = 2000;
constexpr uint32_t kMaxRetryDelayMs = 60000;
constexpr uint32_t kRetryDelayWithPortalClientsMs = 20000;

// Trying newly submitted credentials: retry quickly, and give up after this many failures or
// this long.
constexpr uint32_t kAttemptRetryDelayMs = 1000;
constexpr uint32_t kMaxAttemptFailures = 3;
constexpr int64_t kAttemptTimeoutUs = 30 * 1000000ll;

// Switching networks: if the old link's disconnect event doesn't arrive, connect anyway.
constexpr int64_t kDisconnectTimeoutUs = 3 * 1000000ll;

// Watchdogs for Wi-Fi driver events that never arrive (or were dropped from a full queue).
constexpr int64_t kLinkTimeoutUs = 30 * 1000000ll; // connecting, or associated without an address
constexpr int64_t kScanTimeoutUs = 15 * 1000000ll;
constexpr uint32_t kRequestPostTimeoutMs = 1000;
constexpr uint32_t kEventPostTimeoutMs = 100; // don't hold up the system event loop

// The portal's address. Not ESP-IDF's default 192.168.4.1/24, which overlaps the default LAN of
// some mesh routers (eero uses 192.168.4.0/22); a station network on the same subnet would make the
// device unreachable from it.
constexpr uint8_t kPortalAddressBytes[4] = {192, 168, 71, 1};

constexpr uint16_t kMaxScanRecords = 32;
constexpr uint16_t kHTTPPort = 80;

constexpr int64_t secondsToUs(uint32_t seconds) { return static_cast<int64_t>(seconds) * 1000000; }

void copyString(char* destination, size_t capacity, const std::string& source) {
  const size_t length = std::min(source.size(), capacity - 1);
  std::memcpy(destination, source.data(), length);
  destination[length] = '\0';
}

const char* describeDisconnectReason(uint8_t reason) {
  switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
    case WIFI_REASON_802_1X_AUTH_FAILED:
      return "Authentication failed; check the password.";
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
      return "Network not found.";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
      return "The network's security mode isn't supported.";
    case WIFI_REASON_ASSOC_TOOMANY:
      return "The access point has too many clients.";
    case WIFI_REASON_BEACON_TIMEOUT:
      return "Lost the network's signal.";
    default:
      return "Connection failed.";
  }
}

} // namespace

WiFiManager::WiFiManager(SettingsStore* settingsStore) :
  m_settingsStore(settingsStore) {}

esp_err_t WiFiManager::start() {
  uint8_t mac[6] = {};
  ESP_RETURN_ON_ERROR(esp_read_mac(mac, ESP_MAC_WIFI_STA), kTag, "reading the MAC address failed");
  char suffix[5];
  std::snprintf(suffix, sizeof(suffix), "%02X%02X", mac[4], mac[5]);
  m_portalSSID = std::string("Flurry-") + suffix;
  m_hostname = m_portalSSID;
  std::transform(m_hostname.begin(), m_hostname.end(), m_hostname.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

  m_queue = xQueueCreate(kQueueLength, sizeof(Message));
  ESP_RETURN_ON_FALSE(m_queue, ESP_ERR_NO_MEM, kTag, "queue creation failed");

  ESP_RETURN_ON_ERROR(esp_netif_init(), kTag, "esp_netif_init failed");
  const esp_err_t loopResult = esp_event_loop_create_default();
  ESP_RETURN_ON_FALSE(loopResult == ESP_OK || loopResult == ESP_ERR_INVALID_STATE, loopResult, kTag, "event loop creation failed");
  m_stationNetif = esp_netif_create_default_wifi_sta();
  m_portalNetif = esp_netif_create_default_wifi_ap();
  ESP_RETURN_ON_FALSE(m_stationNetif && m_portalNetif, ESP_FAIL, kTag, "netif creation failed");
  ESP_RETURN_ON_ERROR(esp_netif_set_hostname(m_stationNetif, m_hostname.c_str()), kTag, "setting the host name failed");

  esp_netif_ip_info_t portalIPInfo = {};
  portalIPInfo.ip.addr = ESP_IP4TOADDR(kPortalAddressBytes[0], kPortalAddressBytes[1], kPortalAddressBytes[2], kPortalAddressBytes[3]);
  portalIPInfo.gw.addr = portalIPInfo.ip.addr;
  portalIPInfo.netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0);
  esp_netif_dhcps_stop(m_portalNetif); // the address can only change while the DHCP server is stopped
  ESP_RETURN_ON_ERROR(esp_netif_set_ip_info(m_portalNetif, &portalIPInfo), kTag, "setting the portal address failed");
  ESP_RETURN_ON_ERROR(esp_netif_dhcps_start(m_portalNetif), kTag, "starting the portal DHCP server failed");
  m_portalAddress = portalIPInfo.ip.addr;
  char addressText[16];
  inet_ntoa_r(m_portalAddress, addressText, sizeof(addressText));
  m_portalURI = std::string("http://") + addressText + "/";
  // No DHCP option 114 (RFC 8910): clients that read it expect an HTTPS captive-portal API there
  // (RFC 8908) and ignore plain-HTTP URIs, so portal clients find the portal through their
  // connectivity probes instead (see WebServer).

  const wifi_init_config_t initConfig = WIFI_INIT_CONFIG_DEFAULT();
  ESP_RETURN_ON_ERROR(esp_wifi_init(&initConfig), kTag, "esp_wifi_init failed");
  // The SettingsStore is the only copy of the credentials.
  ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), kTag, "esp_wifi_set_storage failed");
  ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, handleEvent, this, nullptr), kTag, "event registration failed");
  ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, handleEvent, this, nullptr), kTag, "event registration failed");
  ESP_RETURN_ON_ERROR(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_LOST_IP, handleEvent, this, nullptr), kTag, "event registration failed");

  wifi_config_t portalConfig = {};
  copyString(reinterpret_cast<char*>(portalConfig.ap.ssid), sizeof(portalConfig.ap.ssid), m_portalSSID);
  portalConfig.ap.ssid_len = static_cast<uint8_t>(m_portalSSID.size());
  portalConfig.ap.channel = kPortalChannel;
  portalConfig.ap.authmode = WIFI_AUTH_OPEN;
  portalConfig.ap.max_connection = kMaxPortalClients;
  ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), kTag, "esp_wifi_set_mode failed");
  ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &portalConfig), kTag, "configuring the portal failed");

  const DeviceSettings settings = m_settingsStore->settings();
  m_targetSSID = settings.wifiSSID;
  m_targetPassword = settings.wifiPassword;
  m_retryDelayMs = kInitialRetryDelayMs;
  const int64_t nowUs = esp_timer_get_time();
  m_isPortalActive = true;
  m_portalOpenedAtUs = nowUs;
  m_stationDownSinceUs = nowUs;
  m_isScanPending = true; // have a network list ready for the first visitor
  m_isScanReported = true;
  updateStatus([&](Status& status) {
    status.isPortalActive = true;
    status.stationSSID = m_targetSSID;
  });

  ESP_RETURN_ON_FALSE(xTaskCreate(taskEntry, "WiFiManager", kTaskStackBytes, this, kTaskPriority, nullptr) == pdPASS, ESP_ERR_NO_MEM, kTag, "task creation failed");
  ESP_RETURN_ON_ERROR(esp_wifi_start(), kTag, "esp_wifi_start failed");
  ESP_LOGI(kTag, "portal \"%s\" open at %s", m_portalSSID.c_str(), m_portalURI.c_str());

  if (mdns_init() == ESP_OK) {
    mdns_hostname_set(m_hostname.c_str());
    mdns_instance_name_set(m_portalSSID.c_str());
    mdns_service_add(nullptr, "_http", "_tcp", kHTTPPort, nullptr, 0);
    ESP_LOGI(kTag, "mDNS: http://%s.local/", m_hostname.c_str());
  } else {
    ESP_LOGW(kTag, "mDNS initialization failed");
  }
  return ESP_OK;
}

WiFiManager::Status WiFiManager::status() const {
  std::lock_guard lock(m_statusMutex);
  return m_status;
}

void WiFiManager::getScanResults(std::vector<ScanResult>& outResults, bool& outIsScanning) const {
  std::lock_guard lock(m_statusMutex);
  outResults = m_scanResults;
  outIsScanning = m_isScanReported;
}

void WiFiManager::requestScan() {
  {
    std::lock_guard lock(m_statusMutex);
    m_isScanReported = true;
  }
  Message message = {};
  message.type = MessageType::kScanRequest;
  if (!post(message, kRequestPostTimeoutMs)) {
    std::lock_guard lock(m_statusMutex);
    m_isScanReported = false;
  }
}

void WiFiManager::requestConnect(const std::string& ssid, const std::string& password) {
  updateStatus([&](Status& status) {
    status.attemptResult = AttemptResult::kPending;
    status.attemptSSID = ssid;
    status.attemptMessage = "Connecting\xE2\x80\xA6"; // ellipsis
  });
  Message message = {};
  message.type = MessageType::kConnectRequest;
  copyString(message.ssid, sizeof(message.ssid), ssid);
  copyString(message.password, sizeof(message.password), password);
  if (!post(message, kRequestPostTimeoutMs)) {
    updateStatus([](Status& status) {
      status.attemptResult = AttemptResult::kFailed;
      status.attemptMessage = "The device is busy; try again.";
    });
  }
}

bool WiFiManager::post(const Message& message, uint32_t timeoutMs) {
  if (xQueueSend(m_queue, &message, pdMS_TO_TICKS(timeoutMs)) == pdTRUE)
    return true;
  ESP_LOGW(kTag, "message queue full; dropped message %u", static_cast<unsigned>(message.type));
  return false;
}

void WiFiManager::handleEvent(void* self, esp_event_base_t base, int32_t eventID, void* eventData) {
  WiFiManager* manager = static_cast<WiFiManager*>(self);
  Message message = {};
  if (base == WIFI_EVENT) {
    switch (eventID) {
      case WIFI_EVENT_STA_START:
        message.type = MessageType::kStationStarted;
        break;
      case WIFI_EVENT_STA_CONNECTED:
        message.type = MessageType::kStationAssociated;
        break;
      case WIFI_EVENT_STA_DISCONNECTED: {
        const auto* event = static_cast<const wifi_event_sta_disconnected_t*>(eventData);
        message.type = MessageType::kStationDisconnected;
        message.reason = event->reason;
        const size_t ssidLength = std::min<size_t>(event->ssid_len, sizeof(event->ssid));
        std::memcpy(message.ssid, event->ssid, ssidLength);
        message.ssid[ssidLength] = '\0';
        break;
      }
      case WIFI_EVENT_SCAN_DONE:
        message.type = MessageType::kScanDone;
        break;
      case WIFI_EVENT_AP_STACONNECTED: {
        const auto* event = static_cast<const wifi_event_ap_staconnected_t*>(eventData);
        ESP_LOGI(kTag, "portal client " MACSTR " joined", MAC2STR(event->mac));
        return;
      }
      case WIFI_EVENT_AP_STADISCONNECTED: {
        const auto* event = static_cast<const wifi_event_ap_stadisconnected_t*>(eventData);
        ESP_LOGI(kTag, "portal client " MACSTR " left", MAC2STR(event->mac));
        return;
      }
      default:
        return;
    }
  } else if (eventID == IP_EVENT_STA_GOT_IP) {
    message.type = MessageType::kStationGotIP;
    message.address = static_cast<const ip_event_got_ip_t*>(eventData)->ip_info.ip.addr;
  } else if (eventID == IP_EVENT_STA_LOST_IP) {
    message.type = MessageType::kStationLostIP;
  } else {
    return;
  }
  manager->post(message, kEventPostTimeoutMs);
}

void WiFiManager::taskEntry(void* self) { static_cast<WiFiManager*>(self)->run(); }

void WiFiManager::run() {
  while (true) {
    Message message;
    if (xQueueReceive(m_queue, &message, pdMS_TO_TICKS(kTickMs)) == pdTRUE)
      handleMessage(message);
    runPeriodicChecks();
  }
}

void WiFiManager::handleMessage(const Message& message) {
  switch (message.type) {
    case MessageType::kStationStarted:
      if (!m_isStationAssociated && !m_isStationBusy)
        connectStation();
      break;
    case MessageType::kStationAssociated:
      m_isStationBusy = false;
      m_isStationAssociated = true;
      m_linkStateSinceUs = esp_timer_get_time();
      break;
    case MessageType::kStationDisconnected:
      handleDisconnect(message.reason, message.ssid);
      break;
    case MessageType::kStationGotIP:
      if (m_isAwaitingDisconnect || !m_isStationAssociated) {
        // From a link that is being dropped: not the network now being joined.
        ESP_LOGI(kTag, "ignoring an address from a dropped link");
        break;
      }
      handleGotIP(message.address);
      break;
    case MessageType::kStationLostIP:
      if (m_hasStationIP) {
        // Still associated, but DHCP failed to renew: reconnect from scratch (via the disconnect
        // event).
        ESP_LOGW(kTag, "station lost its IP address; reconnecting");
        m_hasStationIP = false;
        m_stationDownSinceUs = esp_timer_get_time();
        updateStatus([](Status& status) {
          status.stationState = StationState::kConnecting;
          status.stationAddress = 0;
        });
        esp_wifi_disconnect();
      }
      break;
    case MessageType::kScanDone:
      handleScanDone();
      break;
    case MessageType::kScanRequest:
      m_isScanPending = true;
      break;
    case MessageType::kConnectRequest:
      beginAttempt(message.ssid, message.password);
      break;
  }
}

void WiFiManager::handleDisconnect(uint8_t reason, const char* ssid) {
  // Events carry no connection identity: drop ones that can't belong to the current link, such as
  // a second event for a link already counted as down, or one from the network just left.
  if (!m_isAwaitingDisconnect) {
    if (!m_isStationBusy && !m_isStationAssociated) {
      ESP_LOGD(kTag, "ignoring a disconnect event with no link up (reason %u)", reason);
      return;
    }
    if (ssid[0] != '\0' && m_targetSSID != ssid) {
      ESP_LOGI(kTag, "ignoring a disconnect event from \"%s\"", ssid);
      return;
    }
  }
  const bool wasUp = m_hasStationIP;
  m_isStationBusy = false;
  m_isStationAssociated = false;
  m_hasStationIP = false;
  if (wasUp)
    m_stationDownSinceUs = esp_timer_get_time();
  ESP_LOGW(kTag, "station disconnected from \"%s\" (reason %u)", m_targetSSID.c_str(), reason);

  if (m_isAwaitingDisconnect) {
    // The old link is down; join the new network.
    m_isAwaitingDisconnect = false;
    connectStation();
    return;
  }
  if (m_targetSSID.empty())
    return; // disconnected on purpose: no network configured
  handleStationFailure(reason);
}

void WiFiManager::handleStationFailure(uint8_t reason) {
  if (m_isAttemptActive) {
    m_attemptFailureCount += 1;
    if (m_attemptFailureCount >= kMaxAttemptFailures) {
      failAttempt(describeDisconnectReason(reason));
      return;
    }
    m_nextConnectAtUs = esp_timer_get_time() + kAttemptRetryDelayMs * 1000ll;
    updateStatus([](Status& status) {
      status.stationState = StationState::kWaitingToRetry;
      status.stationAddress = 0;
    });
    return;
  }
  scheduleRetry();
}

void WiFiManager::handleGotIP(uint32_t address) {
  char addressText[16];
  inet_ntoa_r(address, addressText, sizeof(addressText));
  ESP_LOGI(kTag, "station connected to \"%s\" as %s", m_targetSSID.c_str(), addressText);
  m_hasStationIP = true;
  m_isStationBusy = false;
  m_retryDelayMs = kInitialRetryDelayMs;

  std::string attemptMessage;
  if (m_isAttemptActive) {
    m_isAttemptActive = false;
    const std::string ssid = m_targetSSID;
    const std::string password = m_targetPassword;
    const esp_err_t result = m_settingsStore->update([&](DeviceSettings& settings) {
      settings.wifiSSID = ssid;
      settings.wifiPassword = password;
    });
    attemptMessage = std::string("Connected as ") + addressText + ".";
    attemptMessage += result == ESP_OK ? " Settings saved." : " Saving the settings failed, so they will be lost at the next restart.";
  }
  updateStatus([&](Status& status) {
    status.stationState = StationState::kConnected;
    status.stationSSID = m_targetSSID;
    status.stationAddress = address;
    if (!attemptMessage.empty()) {
      status.attemptResult = AttemptResult::kSucceeded;
      status.attemptMessage = attemptMessage;
    }
  });
}

void WiFiManager::handleScanDone() {
  if (!m_isScanning) {
    esp_wifi_clear_ap_list(); // a scan the watchdog already gave up on
    return;
  }
  m_isScanning = false;
  uint16_t recordCount = kMaxScanRecords;
  std::vector<wifi_ap_record_t> records(recordCount);
  if (esp_wifi_scan_get_ap_records(&recordCount, records.data()) != ESP_OK)
    recordCount = 0;
  records.resize(recordCount);

  std::vector<ScanResult> results;
  for (const auto& record : records) {
    const char* ssid = reinterpret_cast<const char*>(record.ssid);
    if (ssid[0] == '\0')
      continue; // hidden network
    auto existing = std::find_if(results.begin(), results.end(), [&](const ScanResult& result) { return result.ssid == ssid; });
    if (existing != results.end()) {
      // Several access points of one network: keep the strongest.
      existing->rssi = std::max(existing->rssi, record.rssi);
      continue;
    }
    ScanResult result;
    result.ssid = ssid;
    result.rssi = record.rssi;
    result.channel = record.primary;
    result.isSecure = record.authmode != WIFI_AUTH_OPEN && record.authmode != WIFI_AUTH_OWE;
    results.push_back(std::move(result));
  }
  std::sort(results.begin(), results.end(), [](const ScanResult& a, const ScanResult& b) { return a.rssi > b.rssi; });
  ESP_LOGI(kTag, "scan found %u networks", static_cast<unsigned>(results.size()));

  std::lock_guard lock(m_statusMutex);
  m_scanResults = std::move(results);
  m_isScanReported = m_isScanPending;
}

void WiFiManager::runPeriodicChecks() {
  const int64_t nowUs = esp_timer_get_time();

  if (m_isAwaitingDisconnect && nowUs - m_disconnectRequestedAtUs >= kDisconnectTimeoutUs) {
    m_isAwaitingDisconnect = false;
    connectStation();
  }
  if (m_isAttemptActive && nowUs - m_attemptStartedAtUs >= kAttemptTimeoutUs)
    failAttempt("Timed out.");
  if (m_isStationBusy && nowUs - m_linkStateSinceUs >= kLinkTimeoutUs) {
    ESP_LOGW(kTag, "connecting to \"%s\" timed out", m_targetSSID.c_str());
    m_isStationBusy = false; // its disconnect event, if one still comes, is then ignored
    esp_wifi_disconnect();
    handleStationFailure(WIFI_REASON_TIMEOUT);
  } else if (m_isStationAssociated && !m_hasStationIP && !m_isAwaitingDisconnect && nowUs - m_linkStateSinceUs >= kLinkTimeoutUs) {
    ESP_LOGW(kTag, "no address from \"%s\"; reconnecting", m_targetSSID.c_str());
    m_linkStateSinceUs = nowUs;
    esp_wifi_disconnect(); // continues in handleDisconnect()
  }
  if (m_isScanning && nowUs - m_scanStartedAtUs >= kScanTimeoutUs) {
    ESP_LOGW(kTag, "scan timed out");
    m_isScanning = false;
    esp_wifi_scan_stop();
    std::lock_guard lock(m_statusMutex);
    m_isScanReported = m_isScanPending;
  }
  if (!m_targetSSID.empty() && !m_hasStationIP && !m_isStationBusy && !m_isAwaitingDisconnect && m_nextConnectAtUs != 0 && nowUs >= m_nextConnectAtUs)
    connectStation();

  startScanIfPossible();

  wifi_sta_list_t clients = {};
  uint32_t clientCount = 0;
  if (m_isPortalActive && esp_wifi_ap_get_sta_list(&clients) == ESP_OK)
    clientCount = static_cast<uint32_t>(clients.num);
  if (clientCount > 0)
    m_lastPortalClientAtUs = nowUs;
  if (m_isPortalActive) {
    const bool hasBeenOpenLongEnough = nowUs - m_portalOpenedAtUs >= secondsToUs(kMinPortalOpenSeconds);
    const bool hasBeenIdleLongEnough = nowUs - m_lastPortalClientAtUs >= secondsToUs(kPortalIdleBeforeCloseSeconds);
    if (hasBeenOpenLongEnough && hasBeenIdleLongEnough && m_hasStationIP && !m_isAttemptActive && !m_isScanning)
      closePortal();
  } else if (!m_hasStationIP && nowUs - m_stationDownSinceUs >= secondsToUs(kStationDownBeforeReopenSeconds) && !m_isScanning) {
    openPortal();
  }

  int8_t rssi = 0;
  wifi_ap_record_t accessPoint = {};
  if (m_hasStationIP && esp_wifi_sta_get_ap_info(&accessPoint) == ESP_OK)
    rssi = accessPoint.rssi;
  updateStatus([&](Status& status) {
    status.isPortalActive = m_isPortalActive;
    status.portalClientCount = m_isPortalActive ? clientCount : 0;
    status.stationRSSI = rssi;
  });
}

void WiFiManager::beginAttempt(const std::string& ssid, const std::string& password) {
  ESP_LOGI(kTag, "trying network \"%s\"", ssid.c_str());
  m_isAttemptActive = true;
  m_attemptStartedAtUs = esp_timer_get_time();
  m_attemptFailureCount = 0;
  switchStationTo(ssid, password);
}

void WiFiManager::failAttempt(const std::string& message) {
  ESP_LOGW(kTag, "network \"%s\" failed: %s", m_targetSSID.c_str(), message.c_str());
  m_isAttemptActive = false;
  updateStatus([&](Status& status) {
    status.attemptResult = AttemptResult::kFailed;
    status.attemptMessage = message;
  });
  // Back to the saved network, if any.
  const DeviceSettings settings = m_settingsStore->settings();
  m_retryDelayMs = kInitialRetryDelayMs;
  switchStationTo(settings.wifiSSID, settings.wifiPassword);
}

void WiFiManager::switchStationTo(const std::string& ssid, const std::string& password) {
  m_targetSSID = ssid;
  m_targetPassword = password;
  m_nextConnectAtUs = 0;
  updateStatus([&](Status& status) {
    status.stationState = ssid.empty() ? StationState::kUnconfigured : StationState::kConnecting;
    status.stationSSID = ssid;
    status.stationAddress = 0;
  });
  if (m_isStationAssociated || m_isStationBusy) {
    // Drop the current link first; connectStation() runs on its disconnect event.
    m_hasStationIP = false;
    m_stationDownSinceUs = esp_timer_get_time();
    m_isAwaitingDisconnect = true;
    m_disconnectRequestedAtUs = esp_timer_get_time();
    esp_wifi_disconnect();
    return;
  }
  connectStation();
}

void WiFiManager::connectStation() {
  m_nextConnectAtUs = 0;
  if (m_targetSSID.empty()) {
    esp_wifi_disconnect();
    updateStatus([](Status& status) {
      status.stationState = StationState::kUnconfigured;
      status.stationAddress = 0;
    });
    return;
  }
  if (m_isScanning) {
    // A scan can't run alongside a connection attempt; connect right after it.
    m_nextConnectAtUs = esp_timer_get_time();
    return;
  }

  wifi_config_t config = {};
  // Not copyString(): a 32-byte SSID or 64-digit hex key fills its field with no terminator.
  std::memcpy(config.sta.ssid, m_targetSSID.data(), std::min(m_targetSSID.size(), sizeof(config.sta.ssid)));
  std::memcpy(config.sta.password, m_targetPassword.data(), std::min(m_targetPassword.size(), sizeof(config.sta.password)));
  // Scan every channel and join the strongest access point of the network.
  config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
  config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
  config.sta.threshold.authmode = WIFI_AUTH_OPEN;
  config.sta.pmf_cfg.capable = true;
  esp_err_t result = esp_wifi_set_config(WIFI_IF_STA, &config);
  if (result == ESP_OK)
    result = esp_wifi_connect();
  if (result != ESP_OK) {
    ESP_LOGW(kTag, "connecting to \"%s\" failed to start: %s", m_targetSSID.c_str(), esp_err_to_name(result));
    scheduleRetry();
    return;
  }
  ESP_LOGI(kTag, "station connecting to \"%s\"", m_targetSSID.c_str());
  m_isStationBusy = true;
  m_linkStateSinceUs = esp_timer_get_time();
  updateStatus([](Status& status) { status.stationState = StationState::kConnecting; });
}

void WiFiManager::scheduleRetry() {
  uint32_t delayMs = m_retryDelayMs;
  if (m_isPortalActive && m_lastPortalClientAtUs != 0 && esp_timer_get_time() - m_lastPortalClientAtUs < secondsToUs(kPortalIdleBeforeCloseSeconds))
    delayMs = std::max(delayMs, kRetryDelayWithPortalClientsMs);
  m_retryDelayMs = std::min(m_retryDelayMs * 2, kMaxRetryDelayMs);
  m_nextConnectAtUs = esp_timer_get_time() + delayMs * 1000ll;
  ESP_LOGI(kTag, "station retrying in %" PRIu32 " s", delayMs / 1000);
  updateStatus([](Status& status) {
    status.stationState = StationState::kWaitingToRetry;
    status.stationAddress = 0;
  });
}

void WiFiManager::startScanIfPossible() {
  // Not while connecting or waiting for DHCP: scanning takes the radio off the network's channel.
  if (!m_isScanPending || m_isScanning || m_isStationBusy || m_isAwaitingDisconnect || (m_isStationAssociated && !m_hasStationIP))
    return;
  const esp_err_t result = esp_wifi_scan_start(nullptr, /*block=*/false);
  if (result != ESP_OK) {
    ESP_LOGW(kTag, "scan failed to start: %s", esp_err_to_name(result));
    return; // retried on the next tick
  }
  m_isScanPending = false;
  m_isScanning = true;
  m_scanStartedAtUs = esp_timer_get_time();
}

void WiFiManager::openPortal() {
  if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) {
    ESP_LOGW(kTag, "opening the portal failed");
    return;
  }
  ESP_LOGI(kTag, "station down for %" PRIu32 " s; portal \"%s\" reopened", kStationDownBeforeReopenSeconds, m_portalSSID.c_str());
  m_isPortalActive = true;
  m_portalOpenedAtUs = esp_timer_get_time();
  m_lastPortalClientAtUs = 0;
}

void WiFiManager::closePortal() {
  if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) {
    ESP_LOGW(kTag, "closing the portal failed");
    return;
  }
  ESP_LOGI(kTag, "portal closed");
  m_isPortalActive = false;
}

void WiFiManager::updateStatus(const std::function<void(Status&)>& change) {
  std::lock_guard lock(m_statusMutex);
  change(m_status);
}
