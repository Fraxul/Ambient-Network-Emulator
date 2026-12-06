#pragma once

#include <cstddef>
#include <cstdint>

// DNS answers for the captive portal: every A query is answered with the portal's own address, so
// any host name a client looks up (including the operating systems' connectivity-check hosts)
// leads to the configuration web server. Other query types get an empty answer, so clients don't
// wait for AAAA records. Portable (no ESP-IDF dependencies), so the self-test can check it.
namespace CaptiveDNSResponder {

constexpr size_t kMaxMessageBytes = 512; // classic DNS-over-UDP limit

// Builds the response to `query` (`queryLength` bytes) into `response`; returns its length, or 0
// to send nothing. `portalAddress` is an IPv4 address in network byte order.
size_t buildResponse(const uint8_t* query, size_t queryLength, uint32_t portalAddress, uint8_t* response, size_t responseCapacity);

} // namespace CaptiveDNSResponder
