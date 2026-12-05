#pragma once

#include <cstdint>

// A FLEX long address: two consecutive address words, given as 21-bit info values (before BCH).
struct FlexAddress {
  uint32_t word1;
  uint32_t word2;

  bool operator==(const FlexAddress& other) const { return word1 == other.word1 && word2 == other.word2; }
  bool operator!=(const FlexAddress& other) const { return !(*this == other); }
};
