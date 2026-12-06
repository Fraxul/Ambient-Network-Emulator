#pragma once

#include "esp_err.h"

#include <cstdint>

// The captive portal's DNS server (answers from CaptiveDNSResponder).
//
// Its socket is bound to the portal address, so it only ever sees queries from portal clients; it
// runs for the life of the program and is simply idle while the portal is closed.
class CaptiveDNSServer {
public:
  // `portalAddress` is the portal's IPv4 address in network byte order.
  esp_err_t start(uint32_t portalAddress);

private:
  static void taskEntry(void* self);
  void run();

  uint32_t m_portalAddress = 0;
  int32_t m_socket = -1;
};
