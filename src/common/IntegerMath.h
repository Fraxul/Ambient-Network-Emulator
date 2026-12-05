#pragma once

#include <cstdint>

// Integer division rounding toward negative infinity (C++ '/' truncates toward zero).
inline int64_t floorDivide(int64_t numerator, int64_t denominator) {
  int64_t quotient = numerator / denominator;
  if ((numerator % denominator != 0) && ((numerator < 0) != (denominator < 0)))
    --quotient;
  return quotient;
}

// Number of set bits.
inline uint32_t populationCount(uint32_t value) {
  uint32_t count = 0;
  for (; value; value &= value - 1)
    ++count;
  return count;
}
