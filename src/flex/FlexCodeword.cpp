#include "flex/FlexCodeword.h"

#include "common/IntegerMath.h"

#include <array>
#include <cassert>

namespace {

constexpr uint32_t kGeneratorPolynomial = 0b11101101001; // x^10+x^9+x^8+x^6+x^5+x^3+1
constexpr uint32_t kGeneratorDegree = 10;
constexpr uint32_t kFieldPolynomial = 0b100101; // x^5+x^2+1
constexpr uint32_t kFieldOrder = 31; // multiplicative order of GF(32)

// Powers of the primitive element alpha in GF(32): kAlphaPowers[k] = alpha^k.
constexpr std::array<uint8_t, kFieldOrder> computeAlphaPowers() {
  std::array<uint8_t, kFieldOrder> powers{};
  uint32_t value = 1;
  for (uint32_t exponent = 0; exponent < kFieldOrder; ++exponent) {
    powers[exponent] = static_cast<uint8_t>(value);
    value <<= 1;
    if (value & 0x20)
      value ^= kFieldPolynomial;
  }
  return powers;
}

constexpr std::array<uint8_t, kFieldOrder> kAlphaPowers = computeAlphaPowers();

} // namespace

namespace FlexCodeword {

uint32_t encode(uint32_t info) {
  info &= kInfoMask;

  // m(x) = sum of info_i * x^(30-i)
  uint32_t remainder = 0;
  for (uint32_t i = 0; i < 21; ++i) {
    if ((info >> i) & 1)
      remainder |= 1u << (30 - i);
  }
  // p(x) = m(x) mod g(x)
  for (uint32_t degree = 30; degree >= kGeneratorDegree; --degree) {
    if (remainder & (1u << degree))
      remainder ^= kGeneratorPolynomial << (degree - kGeneratorDegree);
  }

  // Coefficient of x^k in p(x) -> codeword bit 30-k.
  uint32_t codeword = info;
  for (uint32_t k = 0; k < kGeneratorDegree; ++k) {
    if ((remainder >> k) & 1)
      codeword |= 1u << (30 - k);
  }
  if (populationCount(codeword) & 1)
    codeword |= 1u << 31;
  return codeword;
}

void getSyndromes(uint32_t codeword, uint8_t& outS1, uint8_t& outS3) {
  uint8_t s1 = 0;
  uint8_t s3 = 0;
  for (uint32_t k = 0; k < kFieldOrder; ++k) {
    if ((codeword >> (30 - k)) & 1) {
      s1 ^= kAlphaPowers[k];
      s3 ^= kAlphaPowers[(3 * k) % kFieldOrder];
    }
  }
  outS1 = s1;
  outS3 = s3;
}

bool isValid(uint32_t codeword) {
  uint8_t s1 = 0;
  uint8_t s3 = 0;
  getSyndromes(codeword, s1, s3);
  return s1 == 0 && s3 == 0;
}

uint32_t withChecksum(uint32_t info) {
  info &= 0x1FFFF0;
  const uint32_t sum = ((info >> 4) & 0xF) + ((info >> 8) & 0xF) + ((info >> 12) & 0xF) + ((info >> 16) & 0xF) + ((info >> 20) & 1);
  return info | (~sum & 0xF);
}

uint32_t frameInfoWord(uint32_t cycle, uint32_t frame) {
  assert(cycle <= 14 && frame <= 127);
  return encode(withChecksum((cycle << 4) | (frame << 8)));
}

uint32_t blockInfoWord1(uint32_t addressStart, uint32_t vectorStart, uint32_t priorityAddressCount, uint32_t carryOn) {
  assert(addressStart >= 1 && addressStart <= 4 && vectorStart <= 63);
  const uint32_t endOfBlockInfo = addressStart - 1;
  return encode(withChecksum((priorityAddressCount << 4) | (endOfBlockInfo << 8) | (vectorStart << 10) | (carryOn << 16)));
}

uint32_t vectorWord(uint32_t vectorType, uint32_t startWord, uint32_t wordCount) {
  assert(startWord <= 127 && wordCount <= 127);
  return encode(withChecksum((vectorType << 4) | (startWord << 7) | (wordCount << 14)));
}

} // namespace FlexCodeword
