#pragma once

#include "flex/FlexAddress.h"
#include "flex/FlexFrameTime.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Builds one FLEX frame (1600 bit/s, 2-level, phase A) carrying alphanumeric messages to long
// addresses, as described in docs/FLEX_generator_spec.md sections 4-7.
//
// Usage: clear(), addMessage() for each message, then getFrameBits(). Frames without messages
// still carry sync, FIW, BIW and idle codewords.
class FlexFrameBuilder {
public:
  static constexpr size_t kCodewordsPerBlock = 8;
  static constexpr size_t kBlocksPerFrame = 11;
  static constexpr size_t kCodewordsPerFrame = kCodewordsPerBlock * kBlocksPerFrame;
  static constexpr size_t kBitsPerFrame = 3000;
  static constexpr size_t kBytesPerFrame = kBitsPerFrame / 8;

  using Codewords = std::array<uint32_t, kCodewordsPerFrame>;
  // Frame bits in "D-space" (the data bits as the PIC decodes them, before any line inversion),
  // packed MSB-first: bit n of the frame is (bits[n / 8] >> (7 - n % 8)) & 1.
  using FrameBits = std::array<uint8_t, kBytesPerFrame>;

  enum class AddMessageResult {
    kAdded,
    kDuplicateAddress, // the PIC ignores a second message to the same address in one frame
    kInvalidCharacter, // control characters (<= 0x1F) or non-ASCII
    kDoesNotFit,
  };

  void clear() { m_messages.clear(); }
  AddMessageResult addMessage(const FlexAddress&, const std::string& text);
  size_t messageCount() const { return m_messages.size(); }

  // Longest text a further message could carry, given the messages already added.
  size_t maxTextLengthForNextMessage() const;

  void getCodewords(Codewords& outCodewords) const;
  void getFrameBits(const FlexFrameTime&, FrameBits& outBits) const;

  // 21-bit info values of an alphanumeric message: [header word, body word 1, ...].
  static std::vector<uint32_t> alphanumericWords(const std::string& text, uint32_t messageNumber = 0);
  // Number of body words (excluding the header word) needed for a text of `textLength` characters.
  static size_t bodyWordCount(size_t textLength) { return (textLength + 1 + 2) / 3; }

private:
  struct Message {
    FlexAddress address;
    std::string text;
  };

  size_t usedCodewordCount() const;

  std::vector<Message> m_messages;
};
