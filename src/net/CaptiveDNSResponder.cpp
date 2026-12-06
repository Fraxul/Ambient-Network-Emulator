#include "net/CaptiveDNSResponder.h"

#include <cstring>

namespace {

// RFC 1035 message layout.
constexpr size_t kHeaderBytes = 12;
constexpr size_t kMaxLabelLength = 63;
constexpr size_t kMaxNameLength = 255;
constexpr uint8_t kFlagQR = 0x80; // flags byte 0: response
constexpr uint8_t kFlagAA = 0x04; // flags byte 0: authoritative answer
constexpr uint8_t kFlagRD = 0x01; // flags byte 0: recursion desired
constexpr uint8_t kFlagRA = 0x80; // flags byte 1: recursion available
constexpr uint8_t kRCodeFormatError = 1;
constexpr uint8_t kRCodeNotImplemented = 4;
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kClassIN = 1;
// Short, so clients don't keep the portal address for real names once they leave the portal.
constexpr uint32_t kAnswerTTLSeconds = 10;

uint16_t readUInt16(const uint8_t* bytes) { return static_cast<uint16_t>((bytes[0] << 8) | bytes[1]); }

void writeUInt16(uint8_t* bytes, uint16_t value) {
  bytes[0] = static_cast<uint8_t>(value >> 8);
  bytes[1] = static_cast<uint8_t>(value);
}

// A header-only response carrying `rcode`.
size_t buildErrorResponse(const uint8_t* query, uint8_t rcode, uint8_t* response) {
  std::memcpy(response, query, 2); // ID
  response[2] = kFlagQR | (query[2] & (0x78 | kFlagRD)); // keep opcode and RD
  response[3] = kFlagRA | rcode;
  std::memset(response + 4, 0, kHeaderBytes - 4); // no records
  return kHeaderBytes;
}

} // namespace

namespace CaptiveDNSResponder {

size_t buildResponse(const uint8_t* query, size_t queryLength, uint32_t portalAddress, uint8_t* response, size_t responseCapacity) {
  if (queryLength < kHeaderBytes || responseCapacity < kHeaderBytes)
    return 0;
  if (query[2] & kFlagQR)
    return 0; // a response, not a query: never answer those
  const uint8_t opcode = (query[2] >> 3) & 0x0f;
  if (opcode != 0)
    return buildErrorResponse(query, kRCodeNotImplemented, response);
  if (readUInt16(query + 4) != 1)
    return buildErrorResponse(query, kRCodeFormatError, response); // exactly one question

  // Walk the question's name (a sequence of length-prefixed labels; queries don't use compression).
  size_t offset = kHeaderBytes;
  size_t nameLength = 0;
  while (true) {
    if (offset >= queryLength)
      return buildErrorResponse(query, kRCodeFormatError, response);
    const uint8_t labelLength = query[offset];
    if (labelLength == 0)
      break;
    nameLength += labelLength + 1;
    if (labelLength > kMaxLabelLength || nameLength > kMaxNameLength)
      return buildErrorResponse(query, kRCodeFormatError, response);
    offset += labelLength + 1;
  }
  offset += 1; // the terminating zero length
  if (offset + 4 > queryLength)
    return buildErrorResponse(query, kRCodeFormatError, response);
  const uint16_t questionType = readUInt16(query + offset);
  const uint16_t questionClass = readUInt16(query + offset + 2) & 0x7fff; // top bit: mDNS unicast-response
  const size_t questionEnd = offset + 4;

  const bool shouldAnswer = questionType == kTypeA && questionClass == kClassIN;
  constexpr size_t kAnswerBytes = 16;
  const size_t responseLength = questionEnd + (shouldAnswer ? kAnswerBytes : 0);
  if (responseLength > responseCapacity)
    return 0;

  // Header and question, copied; any additional records (EDNS) in the query are dropped.
  std::memcpy(response, query, questionEnd);
  response[2] = kFlagQR | kFlagAA | (query[2] & kFlagRD);
  response[3] = kFlagRA;
  writeUInt16(response + 6, shouldAnswer ? 1 : 0); // answers
  writeUInt16(response + 8, 0); // authority records
  writeUInt16(response + 10, 0); // additional records
  if (shouldAnswer) {
    uint8_t* answer = response + questionEnd;
    writeUInt16(answer, 0xc000 | kHeaderBytes); // name: pointer to the question's name
    writeUInt16(answer + 2, kTypeA);
    writeUInt16(answer + 4, kClassIN);
    writeUInt16(answer + 6, static_cast<uint16_t>(kAnswerTTLSeconds >> 16));
    writeUInt16(answer + 8, static_cast<uint16_t>(kAnswerTTLSeconds));
    writeUInt16(answer + 10, 4); // address length
    std::memcpy(answer + 12, &portalAddress, 4); // already in network byte order
  }
  return responseLength;
}

} // namespace CaptiveDNSResponder
