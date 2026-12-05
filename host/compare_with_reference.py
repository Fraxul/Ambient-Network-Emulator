"""Differential test: compare the C++ broadcast scheduler's frames with docs/tools/flex_gen.py.

usage: python -I host/compare_with_reference.py <path to HostTest.exe>

For several start times (hour, day, month, year and leap-day boundaries) the C++ program dumps a
run of consecutive frames; each must match, bit for bit, the frame flex_gen.py builds with the
same schedule: a time record in the first frame and in the first frame of every minute, no
message otherwise.
"""

import datetime as dt
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "tools"))
import flex_gen  # noqa: E402

FRAMES_PER_RUN = 160  # 5 minutes

START_TIMES = [
    dt.datetime(2026, 12, 5, 18, 0, 0),       # boot time used on the device
    dt.datetime(2026, 12, 5, 18, 57, 33),     # hour boundary, start not on a frame boundary
    dt.datetime(2026, 12, 31, 23, 57, 0),     # year boundary
    dt.datetime(2028, 2, 28, 23, 58, 0),      # leap day
    dt.datetime(2026, 3, 31, 23, 59, 0),      # month boundary
    dt.datetime(2093, 6, 15, 12, 30, 0),      # late years (year field 88)
]


def expected_frame(frame_index: int, is_first: bool):
    start_ms = frame_index * 1875
    utc = dt.datetime.fromtimestamp(start_ms / 1000, dt.timezone.utc)
    cycle, frame, offset = flex_gen.flex_position(utc)
    assert offset == 0
    messages = []
    if is_first or frame % 32 == 0:
        messages.append(flex_gen.Message(flex_gen.ADDR_DATA, flex_gen.time_record(utc, cycle, frame)))
    bits = flex_gen.frame_bits_d(cycle, frame, flex_gen.build_frame_words(messages))
    text = messages[0].text if messages else ""
    return flex_gen.pack_bits_msb_first(bits).hex(), text


def main() -> int:
    exe = sys.argv[1]
    failures = 0
    frames = 0
    for start in START_TIMES:
        unix_seconds = int(start.replace(tzinfo=dt.timezone.utc).timestamp())
        output = subprocess.run([exe, "dump", str(unix_seconds), str(FRAMES_PER_RUN)], check=True,
                                capture_output=True, text=True).stdout
        lines = output.splitlines()
        if len(lines) != FRAMES_PER_RUN:
            print(f"FAIL {start}: expected {FRAMES_PER_RUN} frames, got {len(lines)}")
            failures += 1
            continue
        for i, line in enumerate(lines):
            index_text, hex_bits, message = (line.split(" ", 2) + [""])[:3]
            frame_index = int(index_text)
            if i == 0 and frame_index * 1875 < unix_seconds * 1000:
                print(f"FAIL {start}: first frame starts before the requested time")
                failures += 1
            want_hex, want_message = expected_frame(frame_index, i == 0)
            frames += 1
            if hex_bits != want_hex or message != want_message:
                print(f"FAIL {start}: frame {frame_index}: message {message!r}, expected {want_message!r}"
                      f"{'' if hex_bits == want_hex else ' (bits differ)'}")
                failures += 1
    if failures:
        print(f"{failures} mismatches in {frames} frames")
        return 1
    print(f"all {frames} frames match flex_gen.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
