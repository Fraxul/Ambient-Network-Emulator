#include "net/WebServer.h"

#include "net/FirmwareUpdater.h"
#include "net/NTPClient.h"
#include "net/SettingsStore.h"
#include "net/WeatherClient.h"
#include "net/WebAssets.h"
#include "net/WiFiManager.h"

#include "cJSON.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr const char* kTag = "WebServer";

constexpr size_t kTaskStackBytes = 6144;
constexpr uint16_t kMaxOpenSockets = 10; // captive-portal browsers open several at once
constexpr uint16_t kMaxURIHandlers = 12;
constexpr size_t kMaxRequestHeaderBytes = 2048; // phones' browsers send long headers
constexpr size_t kMaxRequestBodyBytes = 1024;
constexpr uint32_t kMaxBodyTimeouts = 2;
constexpr size_t kFirmwareChunkBytes = 4096;
constexpr uint32_t kMaxFirmwareTimeouts = 3; // consecutive receive timeouts before giving up
constexpr uint32_t kRestartDelayMs = 1000; // time for the response to reach the client

using JSONPointer = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

JSONPointer makeJSONObject() { return JSONPointer(cJSON_CreateObject(), cJSON_Delete); }

std::string formatAddress(uint32_t address) {
  char text[16];
  inet_ntoa_r(address, text, sizeof(text));
  return text;
}

esp_err_t sendJSON(httpd_req_t* request, const cJSON* json, const char* status = "200 OK") {
  char* text = cJSON_PrintUnformatted(json);
  if (!text)
    return httpd_resp_send_500(request);
  httpd_resp_set_status(request, status);
  httpd_resp_set_type(request, "application/json");
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  const esp_err_t result = httpd_resp_sendstr(request, text);
  cJSON_free(text);
  return result;
}

esp_err_t sendError(httpd_req_t* request, const char* status, const char* message) {
  JSONPointer json = makeJSONObject();
  cJSON_AddStringToObject(json.get(), "error", message);
  return sendJSON(request, json.get(), status);
}

// Reads and parses a JSON request body. On failure returns null and sets `outResult` for the
// handler to return: ESP_OK if an error response was sent, ESP_FAIL if the connection failed
// (which makes the server close it).
JSONPointer receiveJSON(httpd_req_t* request, esp_err_t& outResult) {
  JSONPointer json(nullptr, cJSON_Delete);
  if (request->content_len == 0 || request->content_len > kMaxRequestBodyBytes) {
    outResult = sendError(request, "400 Bad Request", "Missing or oversized request body.");
    return json;
  }
  std::vector<char> body(request->content_len);
  size_t received = 0;
  uint32_t timeoutCount = 0;
  while (received < body.size()) {
    const int32_t count = httpd_req_recv(request, body.data() + received, body.size() - received);
    // The server handles one request at a time, so a client that stalls mid-body must not be
    // waited on for long (each timeout is the server's recv_wait_timeout).
    if (count == HTTPD_SOCK_ERR_TIMEOUT && ++timeoutCount < kMaxBodyTimeouts)
      continue;
    if (count <= 0) {
      outResult = ESP_FAIL;
      return json;
    }
    received += static_cast<size_t>(count);
  }
  json.reset(cJSON_ParseWithLength(body.data(), body.size()));
  if (!json || !cJSON_IsObject(json.get())) {
    json.reset();
    outResult = sendError(request, "400 Bad Request", "The request body is not a JSON object.");
  }
  return json;
}

const char* stationStateName(WiFiManager::StationState state) {
  switch (state) {
    case WiFiManager::StationState::kUnconfigured: return "unconfigured";
    case WiFiManager::StationState::kConnecting: return "connecting";
    case WiFiManager::StationState::kConnected: return "connected";
    case WiFiManager::StationState::kWaitingToRetry: return "waitingToRetry";
  }
  return "unknown";
}

const char* attemptResultName(WiFiManager::AttemptResult result) {
  switch (result) {
    case WiFiManager::AttemptResult::kNone: return "none";
    case WiFiManager::AttemptResult::kPending: return "pending";
    case WiFiManager::AttemptResult::kSucceeded: return "succeeded";
    case WiFiManager::AttemptResult::kFailed: return "failed";
  }
  return "unknown";
}

// A host name or IP address literal: letters, digits, '.', '-', and ':' (IPv6).
bool isValidServerName(const std::string& name) {
  if (name.empty() || name.size() > DeviceSettings::kMaxNTPServerLength)
    return false;
  for (const char c : name) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != ':')
      return false;
  }
  return true;
}

// Empty (open network), an 8-63 character passphrase, or a 64-digit hex key.
bool isValidWiFiPassword(const std::string& password) {
  if (password.empty())
    return true;
  if (password.size() >= 8 && password.size() <= 63)
    return true;
  if (password.size() != DeviceSettings::kMaxWiFiPasswordLength)
    return false;
  for (const char c : password) {
    if (!std::isxdigit(static_cast<unsigned char>(c)))
      return false;
  }
  return true;
}

// Reads an optional number in [minimum, maximum] as microdegrees. Returns false if present but
// invalid.
bool readCoordinate(const cJSON* json, const char* key, double minimum, double maximum, bool& outIsPresent, int32_t& outMicrodegrees) {
  const cJSON* item = cJSON_GetObjectItemCaseSensitive(json, key);
  outIsPresent = item != nullptr;
  if (!item)
    return true;
  if (!cJSON_IsNumber(item) || !std::isfinite(item->valuedouble) || item->valuedouble < minimum || item->valuedouble > maximum)
    return false;
  outMicrodegrees = static_cast<int32_t>(std::lround(item->valuedouble * 1e6));
  return true;
}

std::string trimmed(const char* text) {
  std::string_view view(text);
  while (!view.empty() && std::isspace(static_cast<unsigned char>(view.front())))
    view.remove_prefix(1);
  while (!view.empty() && std::isspace(static_cast<unsigned char>(view.back())))
    view.remove_suffix(1);
  return std::string(view);
}

esp_err_t sendFirmwareError(httpd_req_t* request, FirmwareUpdater::Outcome outcome, const std::string& message) {
  const char* status = "500 Internal Server Error";
  if (outcome == FirmwareUpdater::Outcome::kInvalidImage)
    status = "400 Bad Request";
  else if (outcome == FirmwareUpdater::Outcome::kBusy)
    status = "409 Conflict";
  return sendError(request, status, message.c_str());
}

const WebAsset* findWebAsset(std::string_view path) {
  for (size_t i = 0; i < kWebAssetCount; ++i) {
    if (path == kWebAssets[i].path)
      return &kWebAssets[i];
  }
  return nullptr;
}

WebServer* serverFor(httpd_req_t* request) { return static_cast<WebServer*>(request->user_ctx); }

} // namespace

WebServer::WebServer(SettingsStore* settingsStore, WiFiManager* wifiManager, NTPClient* ntpClient, WeatherClient* weatherClient, FirmwareUpdater* firmwareUpdater) :
  m_settingsStore(settingsStore),
  m_wifiManager(wifiManager),
  m_ntpClient(ntpClient),
  m_weatherClient(weatherClient),
  m_firmwareUpdater(firmwareUpdater) {}

esp_err_t WebServer::start() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.stack_size = kTaskStackBytes;
  config.max_open_sockets = kMaxOpenSockets;
  config.max_uri_handlers = kMaxURIHandlers;
  config.max_req_hdr_len = kMaxRequestHeaderBytes;
  config.lru_purge_enable = true;
  config.uri_match_fn = httpd_uri_match_wildcard;
  ESP_RETURN_ON_ERROR(httpd_start(&m_server, &config), kTag, "httpd_start failed");

  // Handlers are matched in registration order, so the catch-all file handler goes last.
  const httpd_uri_t handlers[] = {
    {  .uri = "/api/status",  .method = HTTP_GET,    .handler = handleGetStatus, .user_ctx = this},
    {.uri = "/api/settings",  .method = HTTP_GET,  .handler = handleGetSettings, .user_ctx = this},
    {.uri = "/api/settings", .method = HTTP_POST, .handler = handlePostSettings, .user_ctx = this},
    {    .uri = "/api/wifi", .method = HTTP_POST,     .handler = handlePostWiFi, .user_ctx = this},
    {    .uri = "/api/scan",  .method = HTTP_GET,      .handler = handleGetScan, .user_ctx = this},
    {    .uri = "/api/scan", .method = HTTP_POST,     .handler = handlePostScan, .user_ctx = this},
    {.uri = "/api/firmware", .method = HTTP_POST, .handler = handlePostFirmware, .user_ctx = this},
    {           .uri = "/*",  .method = HTTP_GET,      .handler = handleGetFile, .user_ctx = this},
  };
  for (const auto& handler : handlers)
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(m_server, &handler), kTag, "registering %s failed", handler.uri);

  // Probes from portal clients produce a stream of harmless warnings (unsupported methods,
  // dropped connections).
  esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
  esp_log_level_set("httpd_txrx", ESP_LOG_ERROR);
  esp_log_level_set("httpd_parse", ESP_LOG_ERROR);

  ESP_LOGI(kTag, "serving %u files", static_cast<unsigned>(kWebAssetCount));
  return ESP_OK;
}

esp_err_t WebServer::handleGetStatus(httpd_req_t* request) {
  const WebServer* server = serverFor(request);
  const WiFiManager* wifiManager = server->m_wifiManager;
  const WiFiManager::Status status = wifiManager->status();

  JSONPointer json = makeJSONObject();
  cJSON_AddStringToObject(json.get(), "deviceName", wifiManager->portalSSID().c_str());
  cJSON_AddStringToObject(json.get(), "hostname", wifiManager->hostname().c_str());
  cJSON_AddNumberToObject(json.get(), "uptimeSeconds", static_cast<double>(esp_timer_get_time() / 1000000));
  cJSON_AddBoolToObject(json.get(), "isPortalRequest", server->isPortalRequest(request));

  const FirmwareUpdater::Status firmwareStatus = server->m_firmwareUpdater->status();
  cJSON* firmware = cJSON_AddObjectToObject(json.get(), "firmware");
  cJSON_AddStringToObject(firmware, "projectName", firmwareStatus.projectName.c_str());
  cJSON_AddStringToObject(firmware, "version", firmwareStatus.version.c_str());
  cJSON_AddStringToObject(firmware, "buildTime", firmwareStatus.buildTime.c_str());
  cJSON_AddStringToObject(firmware, "partition", firmwareStatus.partition.c_str());
  cJSON_AddBoolToObject(firmware, "isPendingVerify", firmwareStatus.isPendingVerify);
  cJSON_AddBoolToObject(firmware, "isUpdating", firmwareStatus.isUpdating);
  cJSON_AddNumberToObject(firmware, "maxImageBytes", static_cast<double>(firmwareStatus.maxImageBytes));

  cJSON* portal = cJSON_AddObjectToObject(json.get(), "portal");
  cJSON_AddBoolToObject(portal, "isActive", status.isPortalActive);
  cJSON_AddStringToObject(portal, "ssid", wifiManager->portalSSID().c_str());
  cJSON_AddStringToObject(portal, "address", formatAddress(wifiManager->portalAddress()).c_str());
  cJSON_AddNumberToObject(portal, "clientCount", status.portalClientCount);

  cJSON* station = cJSON_AddObjectToObject(json.get(), "station");
  cJSON_AddStringToObject(station, "state", stationStateName(status.stationState));
  cJSON_AddStringToObject(station, "ssid", status.stationSSID.c_str());
  if (status.stationAddress != 0) {
    cJSON_AddStringToObject(station, "address", formatAddress(status.stationAddress).c_str());
    cJSON_AddNumberToObject(station, "rssi", status.stationRSSI);
  }

  cJSON* attempt = cJSON_AddObjectToObject(json.get(), "attempt");
  cJSON_AddStringToObject(attempt, "result", attemptResultName(status.attemptResult));
  cJSON_AddStringToObject(attempt, "ssid", status.attemptSSID.c_str());
  cJSON_AddStringToObject(attempt, "message", status.attemptMessage.c_str());

  const NTPClient::Status timeStatus = server->m_ntpClient->status();
  cJSON* time = cJSON_AddObjectToObject(json.get(), "time");
  cJSON_AddStringToObject(time, "server", timeStatus.server.c_str());
  cJSON_AddBoolToObject(time, "hasSynced", timeStatus.hasSynced);
  if (timeStatus.hasSynced)
    cJSON_AddNumberToObject(time, "secondsSinceSync", timeStatus.secondsSinceSync);

  const WeatherClient::Status weatherStatus = server->m_weatherClient->status();
  cJSON_AddStringToObject(time, "timeZone", weatherStatus.timeZone.c_str());
  cJSON_AddBoolToObject(time, "isTimeZoneKnown", weatherStatus.isTimeZoneKnown);
  cJSON_AddBoolToObject(time, "isDaylightSavingTime", weatherStatus.isDaylightSavingTime);

  cJSON* weather = cJSON_AddObjectToObject(json.get(), "weather");
  cJSON_AddBoolToObject(weather, "isRunning", weatherStatus.isRunning);
  cJSON_AddBoolToObject(weather, "hasLocation", weatherStatus.hasLocation);
  cJSON_AddStringToObject(weather, "placeName", weatherStatus.placeName.c_str());
  cJSON_AddStringToObject(weather, "forecastOffice", weatherStatus.forecastOffice.c_str());
  cJSON_AddBoolToObject(weather, "hasForecast", weatherStatus.hasForecast);
  if (weatherStatus.hasForecast)
    cJSON_AddNumberToObject(weather, "secondsSinceForecast", weatherStatus.secondsSinceForecast);
  if (weatherStatus.currentTemperatureF)
    cJSON_AddNumberToObject(weather, "currentTemperatureF", *weatherStatus.currentTemperatureF);
  cJSON_AddStringToObject(weather, "currentConditions", weatherStatus.currentConditions.c_str());
  if (weatherStatus.todayHighF)
    cJSON_AddNumberToObject(weather, "todayHighF", *weatherStatus.todayHighF);
  if (weatherStatus.todayLowF)
    cJSON_AddNumberToObject(weather, "todayLowF", *weatherStatus.todayLowF);
  cJSON_AddStringToObject(weather, "lastError", weatherStatus.lastError.c_str());
  return sendJSON(request, json.get());
}

esp_err_t WebServer::handleGetSettings(httpd_req_t* request) { return serverFor(request)->sendSettings(request); }

esp_err_t WebServer::handlePostSettings(httpd_req_t* request) {
  WebServer* server = serverFor(request);
  esp_err_t receiveResult = ESP_OK;
  const JSONPointer json = receiveJSON(request, receiveResult);
  if (!json)
    return receiveResult;

  std::string ntpServer;
  const cJSON* ntpServerItem = cJSON_GetObjectItemCaseSensitive(json.get(), "ntpServer");
  if (ntpServerItem) {
    ntpServer = cJSON_IsString(ntpServerItem) ? trimmed(ntpServerItem->valuestring) : std::string();
    if (!isValidServerName(ntpServer))
      return sendError(request, "400 Bad Request", "The NTP server must be a host name or IP address.");
  }
  bool hasLatitude = false;
  bool hasLongitude = false;
  int32_t latitude = 0;
  int32_t longitude = 0;
  if (!readCoordinate(json.get(), "latitude", -90, 90, hasLatitude, latitude))
    return sendError(request, "400 Bad Request", "Latitude must be a number from -90 to 90.");
  if (!readCoordinate(json.get(), "longitude", -180, 180, hasLongitude, longitude))
    return sendError(request, "400 Bad Request", "Longitude must be a number from -180 to 180.");

  const esp_err_t result = server->m_settingsStore->update([&](DeviceSettings& settings) {
    if (ntpServerItem)
      settings.ntpServer = ntpServer;
    if (hasLatitude)
      settings.latitudeMicrodegrees = latitude;
    if (hasLongitude)
      settings.longitudeMicrodegrees = longitude;
  });
  if (result != ESP_OK)
    return sendError(request, "500 Internal Server Error", "Saving the settings failed.");
  ESP_LOGI(kTag, "settings updated");
  server->m_ntpClient->applySettings();
  server->m_weatherClient->applySettings();
  return server->sendSettings(request);
}

esp_err_t WebServer::handlePostWiFi(httpd_req_t* request) {
  WebServer* server = serverFor(request);
  esp_err_t receiveResult = ESP_OK;
  const JSONPointer json = receiveJSON(request, receiveResult);
  if (!json)
    return receiveResult;

  const cJSON* ssidItem = cJSON_GetObjectItemCaseSensitive(json.get(), "ssid");
  const std::string ssid = cJSON_IsString(ssidItem) ? ssidItem->valuestring : "";
  if (ssid.empty() || ssid.size() > DeviceSettings::kMaxSSIDLength)
    return sendError(request, "400 Bad Request", "The network name must be 1 to 32 bytes long.");

  std::string password;
  const cJSON* passwordItem = cJSON_GetObjectItemCaseSensitive(json.get(), "password");
  if (passwordItem) {
    if (!cJSON_IsString(passwordItem))
      return sendError(request, "400 Bad Request", "The password must be a string.");
    password = passwordItem->valuestring;
  } else {
    const DeviceSettings settings = server->m_settingsStore->settings();
    if (ssid == settings.wifiSSID)
      password = settings.wifiPassword;
  }
  if (!isValidWiFiPassword(password))
    return sendError(request, "400 Bad Request", "The password must be 8 to 63 characters (or 64 hex digits), or empty for an open network.");

  server->m_wifiManager->requestConnect(ssid, password);
  JSONPointer response = makeJSONObject();
  cJSON_AddStringToObject(response.get(), "result", "pending");
  return sendJSON(request, response.get(), "202 Accepted");
}

esp_err_t WebServer::handleGetScan(httpd_req_t* request) {
  std::vector<WiFiManager::ScanResult> results;
  bool isScanning = false;
  serverFor(request)->m_wifiManager->getScanResults(results, isScanning);

  JSONPointer json = makeJSONObject();
  cJSON_AddBoolToObject(json.get(), "isScanning", isScanning);
  cJSON* networks = cJSON_AddArrayToObject(json.get(), "networks");
  for (const auto& result : results) {
    cJSON* network = cJSON_CreateObject();
    cJSON_AddStringToObject(network, "ssid", result.ssid.c_str());
    cJSON_AddNumberToObject(network, "rssi", result.rssi);
    cJSON_AddNumberToObject(network, "channel", result.channel);
    cJSON_AddBoolToObject(network, "isSecure", result.isSecure);
    cJSON_AddItemToArray(networks, network);
  }
  return sendJSON(request, json.get());
}

esp_err_t WebServer::handlePostScan(httpd_req_t* request) {
  serverFor(request)->m_wifiManager->requestScan();
  JSONPointer json = makeJSONObject();
  cJSON_AddBoolToObject(json.get(), "isScanning", true);
  return sendJSON(request, json.get(), "202 Accepted");
}

esp_err_t WebServer::handlePostFirmware(httpd_req_t* request) {
  FirmwareUpdater* updater = serverFor(request)->m_firmwareUpdater;
  std::string message;
  FirmwareUpdater::Outcome outcome = updater->begin(request->content_len, message);
  if (outcome != FirmwareUpdater::Outcome::kOK)
    return sendFirmwareError(request, outcome, message);

  std::unique_ptr<uint8_t[]> buffer(new (std::nothrow) uint8_t[kFirmwareChunkBytes]);
  if (!buffer) {
    updater->abort();
    return sendError(request, "500 Internal Server Error", "Out of memory.");
  }
  size_t received = 0;
  uint32_t timeoutCount = 0;
  while (received < request->content_len) {
    const size_t wanted = std::min(kFirmwareChunkBytes, request->content_len - received);
    const int32_t count = httpd_req_recv(request, reinterpret_cast<char*>(buffer.get()), wanted);
    if (count == HTTPD_SOCK_ERR_TIMEOUT && ++timeoutCount < kMaxFirmwareTimeouts)
      continue;
    if (count <= 0) {
      ESP_LOGW(kTag, "firmware upload interrupted");
      updater->abort();
      return ESP_FAIL; // closes the connection
    }
    timeoutCount = 0;
    received += static_cast<size_t>(count);
    // On failure the updater has already abandoned the update. The rest of the body is discarded
    // by the server after the response.
    outcome = updater->write(buffer.get(), static_cast<size_t>(count), message);
    if (outcome != FirmwareUpdater::Outcome::kOK)
      return sendFirmwareError(request, outcome, message);
  }

  outcome = updater->finish(message);
  if (outcome != FirmwareUpdater::Outcome::kOK)
    return sendFirmwareError(request, outcome, message);
  JSONPointer json = makeJSONObject();
  cJSON_AddStringToObject(json.get(), "result", "restarting");
  const esp_err_t result = sendJSON(request, json.get());
  updater->scheduleRestart(kRestartDelayMs);
  return result;
}

esp_err_t WebServer::handleGetFile(httpd_req_t* request) {
  const WebServer* server = serverFor(request);
  if (server->isPortalRequest(request) && !server->isRequestForThisHost(request))
    return server->redirectToPortal(request);

  std::string_view path(request->uri);
  path = path.substr(0, path.find('?'));
  if (path == "/")
    path = "/index.html";
  const WebAsset* asset = findWebAsset(path);
  if (!asset)
    return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, "Not found");

  httpd_resp_set_hdr(request, "ETag", asset->etag);
  // Revalidate every time: the ETag makes that cheap, and a firmware update shows up at once.
  httpd_resp_set_hdr(request, "Cache-Control", "no-cache");
  char ifNoneMatch[48] = {};
  if (httpd_req_get_hdr_value_str(request, "If-None-Match", ifNoneMatch, sizeof(ifNoneMatch)) == ESP_OK && std::strcmp(ifNoneMatch, asset->etag) == 0) {
    httpd_resp_set_status(request, "304 Not Modified");
    return httpd_resp_send(request, nullptr, 0);
  }
  httpd_resp_set_type(request, asset->contentType);
  if (asset->isGzipped)
    httpd_resp_set_hdr(request, "Content-Encoding", "gzip");
  return httpd_resp_send(request, reinterpret_cast<const char*>(asset->data), static_cast<ssize_t>(asset->size));
}

bool WebServer::isPortalRequest(httpd_req_t* request) const {
  sockaddr_storage local = {};
  socklen_t localLength = sizeof(local);
  if (lwip_getsockname(httpd_req_to_sockfd(request), reinterpret_cast<sockaddr*>(&local), &localLength) != 0)
    return false;
  uint32_t address = 0;
  if (local.ss_family == AF_INET) {
    address = reinterpret_cast<const sockaddr_in*>(&local)->sin_addr.s_addr;
  } else if (local.ss_family == AF_INET6) {
    // The server listens on an IPv6 socket; IPv4 clients appear as IPv4-mapped addresses.
    const auto* address6 = reinterpret_cast<const sockaddr_in6*>(&local);
    if (!IN6_IS_ADDR_V4MAPPED(&address6->sin6_addr))
      return false;
    std::memcpy(&address, &address6->sin6_addr.s6_addr[12], 4);
  } else {
    return false;
  }
  return address == m_wifiManager->portalAddress();
}

bool WebServer::isRequestForThisHost(httpd_req_t* request) const {
  char host[128] = {};
  const esp_err_t result = httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host));
  if (result == ESP_ERR_NOT_FOUND)
    return true; // HTTP/1.0 without Host: nothing to redirect away from
  if (result != ESP_OK)
    return false; // too long to be either of this device's names
  std::string_view name(host);
  name = name.substr(0, name.find(':')); // drop the port
  const std::string portalAddress = formatAddress(m_wifiManager->portalAddress());
  const std::string mdnsName = m_wifiManager->hostname() + ".local";
  const bool isMDNSName = name.size() == mdnsName.size() && std::equal(name.begin(), name.end(), mdnsName.begin(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; });
  return name == portalAddress || isMDNSName;
}

esp_err_t WebServer::sendSettings(httpd_req_t* request) const {
  const DeviceSettings settings = m_settingsStore->settings();
  JSONPointer json = makeJSONObject();
  cJSON_AddStringToObject(json.get(), "wifiSSID", settings.wifiSSID.c_str());
  cJSON_AddBoolToObject(json.get(), "hasWiFiPassword", !settings.wifiPassword.empty());
  cJSON_AddStringToObject(json.get(), "ntpServer", settings.ntpServer.c_str());
  cJSON_AddNumberToObject(json.get(), "latitude", settings.latitudeMicrodegrees / 1e6);
  cJSON_AddNumberToObject(json.get(), "longitude", settings.longitudeMicrodegrees / 1e6);
  return sendJSON(request, json.get());
}

esp_err_t WebServer::redirectToPortal(httpd_req_t* request) const {
  // A redirect with a body: some clients (iOS) only treat the network as captive when the probe
  // gets content back.
  httpd_resp_set_status(request, "302 Found");
  httpd_resp_set_hdr(request, "Location", m_wifiManager->portalURI().c_str());
  httpd_resp_set_hdr(request, "Cache-Control", "no-store");
  httpd_resp_set_type(request, "text/html");
  const std::string body = "<!DOCTYPE html><html><head><title>Flurry setup</title></head><body><a href=\"" + m_wifiManager->portalURI() + "\">Flurry setup</a></body></html>";
  return httpd_resp_send(request, body.c_str(), static_cast<ssize_t>(body.size()));
}
