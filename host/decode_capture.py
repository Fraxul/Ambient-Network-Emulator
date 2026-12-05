"""Decode FLEX frames from a logic-analyzer capture of the FSK Out 1 line.

usage: python -I host/decode_capture.py capture.csv [--channel N] [--no-invert] [--bits]

The CSV needs a header row, the time in seconds in the first column and the FSKO1 logic level
(0/1) in column N (default 1). Both transition lists (Saleae Logic 2 / sigrok exports) and
periodically sampled data work.

For each frame found (by its A sync word) the tool prints the start time, the interval since the
previous frame (nominal 1.875 s), the cycle/frame from the FIW, the number of codewords with BCH
errors, and the decoded messages. The PIC reads D = NOT(FSKO1); use --no-invert if the capture is
already in D-space. If only inverted sync words are found, the polarity is reported.
"""

import argparse
import bisect
import csv
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "tools"))
import flex_gen  # noqa: E402

BIT_TIME = 1.0 / 1600
FRAME_BITS = 3000
SYNC_A = 0x78F35939
SYNC_INVERTED_A = 0x870CA6C6
ADDRESS_NAMES = {flex_gen.ADDR_DATA: "data", flex_gen.ADDR_PERSONAL: "personal"}


class Signal:
    def __init__(self, times, levels, end):
        self.times = times  # transition times
        self.levels = levels
        self.end = end  # time of the last row of the capture

    @classmethod
    def from_csv(cls, path, channel):
        times, levels = [], []
        end = 0.0
        with open(path, newline="") as f:
            reader = csv.reader(f)
            next(reader)  # header
            for row in reader:
                if len(row) <= channel:
                    continue
                level = int(float(row[channel]))
                end = float(row[0])
                if levels and levels[-1] == level:
                    continue
                times.append(float(row[0]))
                levels.append(level)
        if not times:
            raise SystemExit("no samples found")
        return cls(times, levels, end)

    def level_at(self, t):
        i = bisect.bisect_right(self.times, t) - 1
        return self.levels[max(i, 0)]

    def bits(self, start, count, invert):
        return [self.level_at(start + (k + 0.5) * BIT_TIME) ^ invert for k in range(count)]


def to_int_msb(bits):
    value = 0
    for b in bits:
        value = (value << 1) | b
    return value


def to_int_lsb(bits):
    return sum(b << i for i, b in enumerate(bits))


def find_sync_words(signal, invert):
    """Times of A sync words (D-space) and of inverted ones.

    A word need not start with a transition (the bit before it may have the same level), so bit
    boundaries up to 3 bits before each transition are tried as well.
    """
    found, inverted = [], []
    end = signal.end
    last = -1.0
    for transition in signal.times:
        for t in (transition - k * BIT_TIME for k in (3, 2, 1, 0)):
            if t < 0 or t + 32 * BIT_TIME > end or t < last + 16 * BIT_TIME:
                continue
            word = to_int_msb(signal.bits(t, 32, invert))
            if word not in (SYNC_A, SYNC_INVERTED_A) or t + 80 * BIT_TIME > end:
                continue
            # The frame has A, 16 bits of B, then ~A. With reversed polarity the same pair reads
            # ~A ... A, so the second word tells the two cases apart.
            second = to_int_msb(signal.bits(t + 48 * BIT_TIME, 32, invert))
            if word == SYNC_A and second == SYNC_INVERTED_A:
                found.append(t)
                last = t
            elif word == SYNC_INVERTED_A and second == SYNC_A:
                inverted.append(t)
                last = t
    return found, inverted


def deinterleave(bits):
    words = []
    for block in range(11):
        block_bits = bits[block * 256:(block + 1) * 256]
        for j in range(8):
            words.append(sum(block_bits[k * 8 + j] << k for k in range(32)))
    return words


def decode_alphanumeric(body_infos):
    slots = []
    for w in body_infos:
        slots += [w & 0x7F, (w >> 7) & 0x7F, (w >> 14) & 0x7F]
    signature, chars = slots[0], slots[1:]
    while chars and chars[-1] == 0x03:
        chars.pop()
    signature_ok = (~sum(chars)) & 0x7F == signature
    return "".join(chr(c) for c in chars), signature_ok


def decode_messages(words):
    info = [w & 0x1FFFFF for w in words]
    biw = info[0]
    address_start = ((biw >> 8) & 3) + 1
    vector_start = (biw >> 10) & 0x3F
    messages = []
    j = address_start
    while j + 1 < vector_start:
        address = (info[j], info[j + 1])
        vector = info[vector_start + (j - address_start)]
        header = info[vector_start + (j - address_start) + 1]
        vector_type, start, count = (vector >> 4) & 7, (vector >> 7) & 0x7F, (vector >> 14) & 0x7F
        if vector_type != 5:
            messages.append(f"{ADDRESS_NAMES.get(address, address)}: vector type {vector_type} (not alphanumeric)")
        else:
            text, signature_ok = decode_alphanumeric(info[start:start + count - 1])
            flags = "" if signature_ok else " [BAD SIGNATURE]"
            if (header >> 10) & 1:
                flags += " [FRAGMENTED]"
            messages.append(f"{ADDRESS_NAMES.get(address, address)}: {text!r}{flags}")
        j += 2
    return messages


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("csv")
    parser.add_argument("--channel", type=int, default=1, help="CSV column holding FSKO1 (default 1)")
    parser.add_argument("--no-invert", action="store_true", help="capture is already in D-space")
    parser.add_argument("--bits", action="store_true", help="print each frame's first 184 bits")
    args = parser.parse_args()

    signal = Signal.from_csv(args.csv, args.channel)
    invert = 0 if args.no_invert else 1
    sync_times, inverted_times = find_sync_words(signal, invert)
    if not sync_times:
        if inverted_times:
            print(f"no frames found, but {len(inverted_times)} INVERTED sync patterns: try --no-invert")
        else:
            print("no FLEX frames found")
        return 1

    previous_start = None
    bad_frames = 0
    for sync_time in sync_times:
        start = sync_time - 32 * BIT_TIME
        if start + FRAME_BITS * BIT_TIME > signal.end:
            print(f"{start:12.6f} s  (frame incomplete at end of capture)")
            continue
        bits = signal.bits(start, FRAME_BITS, invert)
        problems = []
        if to_int_msb(bits[80:112]) != SYNC_INVERTED_A:
            problems.append("~A sync word wrong")
        fiw = to_int_lsb(bits[112:144])
        if flex_gen.bch_syndromes(fiw) != (0, 0):
            problems.append("FIW has BCH errors")
        cycle, frame = (fiw >> 4) & 0xF, (fiw >> 8) & 0x7F
        words = deinterleave(bits[184:])
        bad_words = [i for i, w in enumerate(words) if flex_gen.bch_syndromes(w) != (0, 0)]
        if bad_words:
            problems.append(f"{len(bad_words)} codewords with BCH errors (first: word {bad_words[0]})")

        interval = "" if previous_start is None else f"  +{start - previous_start:.6f} s ({(start - previous_start - 1.875) * 1e6:+.0f} us)"
        print(f"{start:12.6f} s  cycle {cycle:2d} frame {frame:3d}{interval}")
        if args.bits:
            print("    " + "".join(str(b) for b in bits[:184]))
        for problem in problems:
            print(f"    PROBLEM: {problem}")
        if not bad_words:
            for message in decode_messages(words):
                print(f"    {message}")
        bad_frames += bool(problems)
        previous_start = start

    print(f"{len(sync_times)} frames, {bad_frames} with problems")
    return 1 if bad_frames else 0


if __name__ == "__main__":
    sys.exit(main())
