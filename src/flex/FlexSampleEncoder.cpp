#include "flex/FlexSampleEncoder.h"

#include <algorithm>
#include <cstring>

namespace FlexSampleEncoder {

namespace {

  constexpr uint8_t kFSKOut1HighSample = 0b01;
  constexpr size_t kBufferSamples = kBufferBytes * kSamplesPerByte;

  // Appends 2-bit samples, first sample in the low bits of each byte; drops samples past the end.
  class SampleWriter {
  public:
    explicit SampleWriter(uint8_t* bytes) :
      m_bytes(bytes) {}

    void appendSamples(uint8_t sample, size_t count) {
      for (size_t i = 0; i < count && m_sampleCount < kBufferSamples; ++i, ++m_sampleCount)
        m_bytes[m_sampleCount / kSamplesPerByte] |= static_cast<uint8_t>(sample << (kDataWidth * (m_sampleCount % kSamplesPerByte)));
    }
    size_t sampleCount() const { return m_sampleCount; }

  private:
    uint8_t* m_bytes;
    size_t m_sampleCount = 0;
  };

} // namespace

void encodeFrame(const FlexFrameBuilder::FrameBits& bits, int32_t bitRateTrimPPM, bool shouldInvertFSKOut1, uint8_t* buffer) {
  const int32_t trimPPM = std::clamp(bitRateTrimPPM, -kMaxBitRateTrimPPM, kMaxBitRateTrimPPM);
  const uint32_t inversion = shouldInvertFSKOut1 ? 1 : 0;
  auto sampleForBit = [inversion](uint32_t dataBit) -> uint8_t { return (dataBit ^ inversion) ? kFSKOut1HighSample : 0; };

  std::memset(buffer, 0, kBufferBytes);
  SampleWriter writer(buffer);
  for (uint32_t i = 0; i < kExtensionBits; ++i)
    writer.appendSamples(sampleForBit(i % 2 == 0 ? 1 : 0), kSamplesPerBit);

  size_t frameSampleCount = 0;
  for (size_t n = 0; n < FlexFrameBuilder::kBitsPerFrame; ++n) {
    const uint32_t dataBit = (bits[n / 8] >> (7 - n % 8)) & 1;
    const size_t endSample = frameBitEndSample(n, trimPPM);
    writer.appendSamples(sampleForBit(dataBit), endSample - frameSampleCount);
    frameSampleCount = endSample;
  }
  writer.appendSamples(sampleForBit(1), kBufferSamples - writer.sampleCount()); // idle level, D = 1
}

} // namespace FlexSampleEncoder
