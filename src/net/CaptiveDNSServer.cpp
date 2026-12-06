#include "net/CaptiveDNSServer.h"

#include "net/CaptiveDNSResponder.h"

#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"


namespace {

constexpr const char* kTag = "CaptiveDNS";

constexpr uint16_t kDNSPort = 53;
constexpr uint32_t kTaskStackBytes = 3072;
constexpr UBaseType_t kTaskPriority = tskIDLE_PRIORITY + 5;

} // namespace

esp_err_t CaptiveDNSServer::start(uint32_t portalAddress) {
  m_portalAddress = portalAddress;
  m_socket = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  ESP_RETURN_ON_FALSE(m_socket >= 0, ESP_FAIL, kTag, "socket creation failed (errno %d)", errno);
  sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_port = htons(kDNSPort);
  address.sin_addr.s_addr = portalAddress;
  if (lwip_bind(m_socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
    ESP_LOGE(kTag, "bind failed (errno %d)", errno);
    lwip_close(m_socket);
    m_socket = -1;
    return ESP_FAIL;
  }
  ESP_RETURN_ON_FALSE(xTaskCreate(taskEntry, "CaptiveDNS", kTaskStackBytes, this, kTaskPriority, nullptr) == pdPASS, ESP_ERR_NO_MEM, kTag, "task creation failed");
  return ESP_OK;
}

void CaptiveDNSServer::taskEntry(void* self) { static_cast<CaptiveDNSServer*>(self)->run(); }

void CaptiveDNSServer::run() {
  uint8_t query[CaptiveDNSResponder::kMaxMessageBytes];
  uint8_t response[CaptiveDNSResponder::kMaxMessageBytes];
  while (true) {
    sockaddr_in client = {};
    socklen_t clientLength = sizeof(client);
    const ssize_t queryLength = lwip_recvfrom(m_socket, query, sizeof(query), 0, reinterpret_cast<sockaddr*>(&client), &clientLength);
    if (queryLength < 0) {
      ESP_LOGW(kTag, "recvfrom failed (errno %d)", errno);
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    const size_t responseLength = CaptiveDNSResponder::buildResponse(query, static_cast<size_t>(queryLength), m_portalAddress, response, sizeof(response));
    if (responseLength > 0)
      lwip_sendto(m_socket, response, responseLength, 0, reinterpret_cast<sockaddr*>(&client), clientLength);
  }
}
