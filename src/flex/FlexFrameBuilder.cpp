#include "flex/FlexFrameBuilder.h"

#include "flex/FlexCodeword.h"

#include <cassert>

namespace {

// Sync patterns for 1600 bit/s, 2-level, in D-space, transmitted MSB first.
constexpr uint32_t kBitSync = 0xAAAAAAAA; // 1010...
constexpr uint32_t kSyncA = 0x78F35939;
constexpr uint32_t kSyncB = 0x5555; // 16 bits, 0101... (not checked by the PIC)
constexpr uint32_t kSyncInvertedA = 0x870CA6C6;
constexpr uint64_t kSync2 = 0xAAAAAAAAAAull; // 40 bits (25 ms); the PIC only uses its edges
constexpr uint32_t kSync2Bits = 40;

constexpr uint32_t kEndOfText = 0x03; // alphanumeric padding character

// Alphanumeric header word fields.
constexpr uint32_t kHeaderFragmentFlagShift = 10; // C = 0: single fragment (required by the PIC)
constexpr uint32_t kHeaderFragmentNumber = 3; // F = 3: no further fragments
constexpr uint32_t kHeaderFragmentNumberShift = 11;
constexpr uint32_t kHeaderMessageNumberShift = 13;

// Appends bits MSB-first into a byte array.
class BitWriter {
public:
  explicit BitWriter(uint8_t* bytes) :
    m_bytes(bytes) {}

  void appendMSBFirst(uint64_t value, uint32_t bitCount) {
    for (uint32_t i = 0; i < bitCount; ++i)
      appendBit((value >> (bitCount - 1 - i)) & 1);
  }
  void appendLSBFirst(uint64_t value, uint32_t bitCount) {
    for (uint32_t i = 0; i < bitCount; ++i)
      appendBit((value >> i) & 1);
  }
  void appendBit(uint32_t bit) {
    if (bit)
      m_bytes[m_bitCount / 8] |= static_cast<uint8_t>(0x80 >> (m_bitCount % 8));
    ++m_bitCount;
  }
  size_t bitCount() const { return m_bitCount; }

private:
  uint8_t* m_bytes;
  size_t m_bitCount = 0;
};

bool isValidCharacter(char character) {
  const uint8_t value = static_cast<uint8_t>(character);
  return value > 0x1F && value < 0x80;
}

} // namespace

FlexFrameBuilder::AddMessageResult FlexFrameBuilder::addMessage(const FlexAddress& address, const std::string& text) {
  for (const Message& message : m_messages) {
    if (message.address == address)
      return AddMessageResult::kDuplicateAddress;
  }
  for (char character : text) {
    if (!isValidCharacter(character))
      return AddMessageResult::kInvalidCharacter;
  }
  if (text.size() > maxTextLengthForNextMessage())
    return AddMessageResult::kDoesNotFit;
  m_messages.push_back({address, text});
  return AddMessageResult::kAdded;
}

size_t FlexFrameBuilder::usedCodewordCount() const {
  // BIW + per message: two address words, vector word, header word + body.
  size_t count = 1 + 4 * m_messages.size();
  for (const Message& message : m_messages)
    count += bodyWordCount(message.text.size());
  return count;
}

size_t FlexFrameBuilder::maxTextLengthForNextMessage() const {
  const size_t needed = usedCodewordCount() + 4; // the new message's address, vector and header words
  if (needed >= kCodewordsPerFrame)
    return 0;
  // Body word 1 carries the signature and two characters, then three characters per word.
  return (kCodewordsPerFrame - needed) * 3 - 1;
}

std::vector<uint32_t> FlexFrameBuilder::alphanumericWords(const std::string& text, uint32_t messageNumber) {
  // Body: 7-bit slots, three per word (bits 0-6, 7-13, 14-20). Slot 0 is the signature
  // S = ~(sum of characters) & 0x7F, which the PIC verifies; padding ETX is not summed.
  std::vector<uint32_t> slots;
  slots.reserve(text.size() + 3);
  uint32_t characterSum = 0;
  for (char character : text)
    characterSum += static_cast<uint8_t>(character) & 0x7F;
  slots.push_back(~characterSum & 0x7F);
  for (char character : text)
    slots.push_back(static_cast<uint8_t>(character) & 0x7F);
  while (slots.size() % 3)
    slots.push_back(kEndOfText);

  std::vector<uint32_t> words;
  words.reserve(1 + slots.size() / 3);
  uint32_t header = (0u << kHeaderFragmentFlagShift) | (kHeaderFragmentNumber << kHeaderFragmentNumberShift) | ((messageNumber & 0x3F) << kHeaderMessageNumberShift);
  words.push_back(header);
  for (size_t i = 0; i < slots.size(); i += 3)
    words.push_back(slots[i] | (slots[i + 1] << 7) | (slots[i + 2] << 14));

  // K: 10-bit checksum, the usual FLEX definition (ones' complement of the sum of 8-bit chunks).
  // The PIC accumulates it but does not check it.
  uint32_t sum = ((header >> 8) & 0xFF) + ((header >> 16) & 0x1F);
  for (size_t i = 1; i < words.size(); ++i)
    sum += (words[i] & 0xFF) + ((words[i] >> 8) & 0xFF) + ((words[i] >> 16) & 0x1F);
  words[0] = header | (~sum & 0x3FF);
  return words;
}

void FlexFrameBuilder::getCodewords(Codewords& outCodewords) const {
  outCodewords.fill(FlexCodeword::kIdleCodeword);

  // Word 0: BIW1. Address field starts at word 1 (2 words per long address), followed by the
  // vector field (vector word + alphanumeric header word per message), then the message bodies.
  const uint32_t messageCount = static_cast<uint32_t>(m_messages.size());
  constexpr uint32_t kAddressStart = 1;
  const uint32_t vectorStart = kAddressStart + 2 * messageCount;
  outCodewords[0] = FlexCodeword::blockInfoWord1(kAddressStart, vectorStart);

  uint32_t nextBodyWord = vectorStart + 2 * messageCount;
  for (uint32_t i = 0; i < messageCount; ++i) {
    const Message& message = m_messages[i];
    const std::vector<uint32_t> words = alphanumericWords(message.text);
    const uint32_t bodyCount = static_cast<uint32_t>(words.size() - 1);
    assert(nextBodyWord + bodyCount <= kCodewordsPerFrame);

    outCodewords[kAddressStart + 2 * i] = FlexCodeword::encode(message.address.word1);
    outCodewords[kAddressStart + 2 * i + 1] = FlexCodeword::encode(message.address.word2);
    outCodewords[vectorStart + 2 * i] = FlexCodeword::vectorWord(FlexCodeword::kVectorTypeAlphanumeric, nextBodyWord, static_cast<uint32_t>(words.size()));
    outCodewords[vectorStart + 2 * i + 1] = FlexCodeword::encode(words[0]);
    for (uint32_t j = 0; j < bodyCount; ++j)
      outCodewords[nextBodyWord + j] = FlexCodeword::encode(words[1 + j]);
    nextBodyWord += bodyCount;
  }
}

void FlexFrameBuilder::getFrameBits(const FlexFrameTime& frameTime, FrameBits& outBits) const {
  Codewords codewords;
  getCodewords(codewords);

  outBits.fill(0);
  BitWriter writer(outBits.data());
  writer.appendMSBFirst(kBitSync, 32);
  writer.appendMSBFirst(kSyncA, 32);
  writer.appendMSBFirst(kSyncB, 16);
  writer.appendMSBFirst(kSyncInvertedA, 32);
  writer.appendLSBFirst(FlexCodeword::frameInfoWord(frameTime.cycle(), frameTime.frame()), 32);
  writer.appendMSBFirst(kSync2, kSync2Bits);

  // Interleaving: within each block of 8 codewords, send bit k of every codeword before bit k+1.
  for (size_t block = 0; block < kBlocksPerFrame; ++block) {
    const uint32_t* blockWords = &codewords[block * kCodewordsPerBlock];
    for (uint32_t bit = 0; bit < 32; ++bit) {
      for (size_t word = 0; word < kCodewordsPerBlock; ++word)
        writer.appendBit((blockWords[word] >> bit) & 1);
    }
  }
  assert(writer.bitCount() == kBitsPerFrame);
}
