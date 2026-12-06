#pragma once

#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

class SettingsStore;

// Runs the Wi-Fi radio as a client of the user's network (the station) and, when needed, as the
// open setup network "Flurry-XXXX" (the captive portal), both at once.
//
// Portal lifecycle:
// - It opens at boot and stays open for at least kMinPortalOpenSeconds.
// - After that it closes once the station has an IP address, no credentials are being tried, and
//   no client has been connected to the portal for kPortalIdleBeforeCloseSeconds.
// - It reopens if the station has been without an IP address for kStationDownBeforeReopenSeconds.
//
// Credentials submitted through the web UI are tried before they are saved: they are written to
// the SettingsStore only once the station gets an IP address with them. If the attempt fails, the
// station goes back to the saved network.
//
// All Wi-Fi state changes happen on one task, fed by Wi-Fi/IP events and web UI requests; the
// public methods are thread-safe.
class WiFiManager {
public:
  static constexpr uint32_t kMinPortalOpenSeconds = 5 * 60;
  static constexpr uint32_t kPortalIdleBeforeCloseSeconds = 30;
  static constexpr uint32_t kStationDownBeforeReopenSeconds = 5 * 60;

  enum class StationState : uint8_t {
    kUnconfigured, // no network saved
    kConnecting, // associating or waiting for DHCP
    kConnected, // has an IP address
    kWaitingToRetry, // the last attempt failed; another is scheduled
  };

  // Outcome of the credentials most recently submitted with requestConnect().
  enum class AttemptResult : uint8_t {
    kNone,
    kPending,
    kSucceeded,
    kFailed,
  };

  struct Status {
    bool isPortalActive = false;
    uint32_t portalClientCount = 0;
    StationState stationState = StationState::kUnconfigured;
    std::string stationSSID; // network the station is using or trying
    uint32_t stationAddress = 0; // IPv4, network byte order; 0 if none
    int8_t stationRSSI = 0; // dBm, while connected
    AttemptResult attemptResult = AttemptResult::kNone;
    std::string attemptSSID;
    std::string attemptMessage; // human-readable outcome
  };

  struct ScanResult {
    std::string ssid;
    int8_t rssi = 0; // dBm
    uint8_t channel = 0;
    bool isSecure = false;
  };

  explicit WiFiManager(SettingsStore*);

  // Brings up Wi-Fi (station plus portal), mDNS, and the manager task.
  esp_err_t start();

  // "Flurry-XXXX", from the last two bytes of the station MAC address.
  const std::string& portalSSID() const { return m_portalSSID; }
  // "flurry-xxxx": DHCP and mDNS host name.
  const std::string& hostname() const { return m_hostname; }
  // The portal's IPv4 address (network byte order).
  uint32_t portalAddress() const { return m_portalAddress; }
  // "http://<portal address>/"
  const std::string& portalURI() const { return m_portalURI; }

  Status status() const;

  // Networks found by the latest scan, strongest first, one entry per SSID.
  void getScanResults(std::vector<ScanResult>& outResults, bool& outIsScanning) const;

  // Starts a new scan (as soon as the station isn't busy connecting).
  void requestScan();

  // Tries `ssid`/`password` on the station; see the class comment.
  void requestConnect(const std::string& ssid, const std::string& password);

private:
  enum class MessageType : uint8_t {
    kStationStarted,
    kStationAssociated,
    kStationDisconnected,
    kStationGotIP,
    kStationLostIP,
    kScanDone,
    kScanRequest,
    kConnectRequest,
  };

  struct Message {
    MessageType type;
    uint8_t reason; // kStationDisconnected: wifi_err_reason_t
    uint32_t address; // kStationGotIP: network byte order
    char ssid[33]; // kConnectRequest, kStationDisconnected
    char password[65]; // kConnectRequest
  };

  static void handleEvent(void* self, esp_event_base_t, int32_t eventID, void* eventData);
  static void taskEntry(void* self);
  void run();
  bool post(const Message&, uint32_t timeoutMs);

  void handleMessage(const Message&);
  void handleDisconnect(uint8_t reason, const char* ssid);
  void handleStationFailure(uint8_t reason);
  void handleGotIP(uint32_t address);
  void handleScanDone();
  void runPeriodicChecks();

  void beginAttempt(const std::string& ssid, const std::string& password);
  void failAttempt(const std::string& message);
  void switchStationTo(const std::string& ssid, const std::string& password);
  void connectStation();
  void scheduleRetry();
  void startScanIfPossible();
  void openPortal();
  void closePortal();
  void updateStatus(const std::function<void(Status&)>& change);

  SettingsStore* m_settingsStore;
  std::string m_portalSSID;
  std::string m_hostname;
  std::string m_portalURI;
  uint32_t m_portalAddress = 0;
  esp_netif_t* m_stationNetif = nullptr;
  esp_netif_t* m_portalNetif = nullptr;
  QueueHandle_t m_queue = nullptr;

  // Manager-task state.
  std::string m_targetSSID; // credentials the station is (to be) configured with
  std::string m_targetPassword;
  bool m_isStationBusy = false; // esp_wifi_connect() issued, not yet associated or failed
  bool m_isStationAssociated = false; // associated (possibly still waiting for DHCP)
  int64_t m_linkStateSinceUs = 0; // when the station became busy or associated
  bool m_hasStationIP = false;
  bool m_isAwaitingDisconnect = false; // switching networks: connect once the old link is down
  int64_t m_disconnectRequestedAtUs = 0;
  int64_t m_nextConnectAtUs = 0; // kWaitingToRetry
  uint32_t m_retryDelayMs = 0;
  int64_t m_stationDownSinceUs = 0;
  bool m_isAttemptActive = false;
  int64_t m_attemptStartedAtUs = 0;
  uint32_t m_attemptFailureCount = 0;
  bool m_isScanning = false;
  int64_t m_scanStartedAtUs = 0;
  bool m_isScanPending = false;
  bool m_isPortalActive = false;
  int64_t m_portalOpenedAtUs = 0;
  int64_t m_lastPortalClientAtUs = 0;

  mutable std::mutex m_statusMutex; // guards the members below
  Status m_status;
  std::vector<ScanResult> m_scanResults;
  bool m_isScanReported = false; // scan running or pending, as reported to the web UI
};
