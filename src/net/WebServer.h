#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

class FirmwareUpdater;
class NTPClient;
class SettingsStore;
class WeatherClient;
class WiFiManager;

// The configuration web server, on port 80 of both the portal and the client network.
//
// - GET /api/status: device, portal, station, time-sync and weather state, plus the outcome of the
//   latest credentials submitted with POST /api/wifi.
// - GET /api/settings, POST /api/settings: NTP server and location (JSON). The saved Wi-Fi password
//   is never returned, only whether one is set. A new NTP server or location takes effect at once.
// - POST /api/wifi: {"ssid", "password"} tries a network (WiFiManager::requestConnect). Without
//   "password", the saved password is reused if the SSID is the saved one.
// - GET /api/scan: the latest scan results; POST /api/scan starts a new scan.
// - POST /api/firmware: a firmware image (the build's firmware.bin) as the raw request body. It is
//   checked, written to the inactive OTA slot, and verified (FirmwareUpdater); on success the
//   response is {"result": "restarting"} and the device restarts into it a second later. Errors: 400
//   (wrong or corrupt file), 409 (an update is already running), 500. The server handles one
//   request at a time, so other requests wait until the upload is done.
// - Anything else: the files packed from www/ ("/" is /index.html).
//
// Captive portal: a request that reaches the portal address but names another host (an operating
// system's connectivity probe, or any page the user tries to open) is redirected to the portal's
// own page, which makes phones and computers pop up their sign-in window.
class WebServer {
public:
  WebServer(SettingsStore*, WiFiManager*, NTPClient*, WeatherClient*, FirmwareUpdater*);

  esp_err_t start();

private:
  static esp_err_t handleGetStatus(httpd_req_t*);
  static esp_err_t handleGetSettings(httpd_req_t*);
  static esp_err_t handlePostSettings(httpd_req_t*);
  static esp_err_t handlePostWiFi(httpd_req_t*);
  static esp_err_t handleGetScan(httpd_req_t*);
  static esp_err_t handlePostScan(httpd_req_t*);
  static esp_err_t handlePostFirmware(httpd_req_t*);
  static esp_err_t handleGetFile(httpd_req_t*);

  // Whether the request arrived on the portal interface.
  bool isPortalRequest(httpd_req_t*) const;
  // Whether the request's Host header names this device (portal address or mDNS name).
  bool isRequestForThisHost(httpd_req_t*) const;
  esp_err_t sendSettings(httpd_req_t*) const;
  esp_err_t redirectToPortal(httpd_req_t*) const;

  SettingsStore* m_settingsStore;
  WiFiManager* m_wifiManager;
  NTPClient* m_ntpClient;
  WeatherClient* m_weatherClient;
  FirmwareUpdater* m_firmwareUpdater;
  httpd_handle_t m_server = nullptr;
};
