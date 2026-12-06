#pragma once

#include "flex/FlexFrameBuilder.h"

#include <cstddef>
#include <cstdint>

// Expands a frame's D-space bits into the sample buffer FlexTransmitter sends with the PARLIO TX
// unit: two data lines (sample bit 0 = FSK Out 1, the bitstream; sample bit 1 = FSK Out 2, held
// low), four 2-bit samples per byte with the first sample in the low bits
// (PARLIO_BIT_PACK_ORDER_LSB), nominally 8 samples per 625 us FLEX bit.
//
// Buffer layout: [kExtensionBits of bit sync][3000-bit frame], kBufferBytes in all. The extension
// continues the frame's 1010 bit sync backwards. FlexTransmitter sends it to lengthen a frame, and
// skips it plus the frame's first kExtensionBits to shorten one.
//
// Bit-rate trim: the PIC samples a frame's data blocks open-loop after sync-2, so a long frame only
// decodes if the bit rate matches the PIC's crystal closely enough (docs/FLEX_generator_spec.md,
// bit-clock accuracy). The sample clock divider is integer-only, so the trim works by dithering
// instead. With a trim of T ppm, the bits run T ppm faster (T > 0) or slower (T < 0): each bit
// ends at the sample nearest its ideal trimmed end time. Bits are then 7, 8 or 9 samples long, and
// no bit edge is more than half a sample (1/16 bit) from its ideal time.
//
// The frame's length in samples does not change, so frame timing (and FlexTransmitter's drift
// correction) is unaffected. A faster frame ends with a few samples of idle level (D = 1); a
// slower one loses the tail of its last bits. The last 8 bits on air are bit 31 (the even-parity
// bit) of block 10's codewords, which the PIC never uses, and at most 1.5 of them are cut.
namespace FlexSampleEncoder {

constexpr uint32_t kBitRateHz = 1600;
constexpr uint32_t kSamplesPerBit = 8;
constexpr uint32_t kSampleRateHz = kBitRateHz * kSamplesPerBit; // 40 MHz XTAL / 3125
constexpr uint32_t kDataWidth = 2;
constexpr uint32_t kSamplesPerByte = 8 / kDataWidth;
constexpr size_t kBytesPerBit = kSamplesPerBit / kSamplesPerByte;

constexpr uint32_t kExtensionBits = 2;
constexpr size_t kExtensionBytes = kExtensionBits * kBytesPerBit;
constexpr size_t kFrameSamples = FlexFrameBuilder::kBitsPerFrame * kSamplesPerBit;
constexpr size_t kBufferBytes = (kExtensionBits + FlexFrameBuilder::kBitsPerFrame) * kBytesPerBit;

constexpr int32_t kMaxBitRateTrimPPM = 500;

static_assert(kSamplesPerBit % kSamplesPerByte == 0, "a nominal FLEX bit must fill whole bytes");
static_assert(kExtensionBits % 2 == 0, "the extension must keep the bit-sync pattern in phase");
static_assert((kExtensionBytes * 8) % 32 == 0, "the extension must keep the payload a multiple of 32 bits");
static_assert((kBufferBytes * 8) % 32 == 0, "the frame payload must be a multiple of 32 bits");

// The sample, counted from the start of the frame (after the extension), at which frame bit
// `bitIndex` ends with the given trim (already clamped):
// round((bitIndex + 1) * kSamplesPerBit / (1 + bitRateTrimPPM * 1e-6)).
constexpr size_t frameBitEndSample(size_t bitIndex, int32_t bitRateTrimPPM) {
  const uint64_t denominator = static_cast<uint64_t>(int64_t{1000000} + bitRateTrimPPM);
  const uint64_t numerator = uint64_t{bitIndex + 1} * kSamplesPerBit * 1000000;
  return static_cast<size_t>((2 * numerator + denominator) / (2 * denominator));
}

// Shortening a frame skips its first kExtensionBits as whole bytes, so they must keep their
// nominal length over the whole trim range.
static_assert(frameBitEndSample(kExtensionBits - 1, kMaxBitRateTrimPPM) == kExtensionBits * kSamplesPerBit, "trimmed frame start");
static_assert(frameBitEndSample(kExtensionBits - 1, -kMaxBitRateTrimPPM) == kExtensionBits * kSamplesPerBit, "trimmed frame start");
// At the slowest trim, only the last 8 bits (bit 31 of block 10's codewords) may be cut.
static_assert(frameBitEndSample(FlexFrameBuilder::kBitsPerFrame - 9, -kMaxBitRateTrimPPM) <= kFrameSamples, "slowest trim cuts only parity bits");

// Writes the kBufferBytes buffer for `bits`. `bitRateTrimPPM` is clamped to
// +-kMaxBitRateTrimPPM. With `shouldInvertFSKOut1`, FSK Out 1 is high for D = 0 (the PIC decodes
// D = NOT(FSKO1)).
void encodeFrame(const FlexFrameBuilder::FrameBits& bits, int32_t bitRateTrimPPM, bool shouldInvertFSKOut1, uint8_t* buffer);

} // namespace FlexSampleEncoder
