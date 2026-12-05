#pragma once

#include <cstdint>

// FLEX 32-bit codewords, encoded exactly as the Flurry's PIC18 firmware checks them
// (docs/FLEX_generator_spec.md section 5).
//
// Bits 0-20 hold the 21 information bits, bits 21-30 the BCH(31,21) parity, bit 31 even parity
// over bits 0-30. Codeword bit 0 is transmitted first. For the BCH code, codeword bit i is the
// coefficient of x^(30-i); generator g(x) = x^10+x^9+x^8+x^6+x^5+x^3+1 over GF(32) with x^5+x^2+1.
namespace FlexCodeword {

constexpr uint32_t kInfoMask = 0x1FFFFF;
constexpr uint32_t kIdleInfo = 0x1FFFFF;
constexpr uint32_t kIdleCodeword = 0xFFFFFFFF; // encode(kIdleInfo)

// Vector types (bits 4-6 of a vector word).
constexpr uint32_t kVectorTypeAlphanumeric = 5;

// 21 information bits -> 32-bit codeword.
uint32_t encode(uint32_t info);

// BCH syndromes computed the way the PIC computes them; both are zero for a valid codeword.
void getSyndromes(uint32_t codeword, uint8_t& outS1, uint8_t& outS3);
bool isValid(uint32_t codeword);

// Fills bits 0-3 of a 21-bit info value with the FLEX 4-bit checksum used by the FIW, BIW and
// vector words: ~(nibble(4..7) + nibble(8..11) + nibble(12..15) + nibble(16..19) + bit20) & 0xF.
uint32_t withChecksum(uint32_t info);

// Frame Information Word: cycle 0-14, frame 0-127.
uint32_t frameInfoWord(uint32_t cycle, uint32_t frame);

// Block Information Word 1. `addressStart` is the word index where the address field begins
// (1-4), `vectorStart` the word index where the vector field begins (0-63).
uint32_t blockInfoWord1(uint32_t addressStart, uint32_t vectorStart, uint32_t priorityAddressCount = 0, uint32_t carryOn = 0);

// Vector word: `startWord` is the index of the first message word (0-127), `wordCount` the
// number of message words including the header word carried in the vector field (0-127).
uint32_t vectorWord(uint32_t vectorType, uint32_t startWord, uint32_t wordCount);

} // namespace FlexCodeword
