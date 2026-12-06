"""Differential tests: compare the C++ code with docs/tools/flex_gen.py.

usage: python -I host/compare_with_reference.py <path to HostTest.exe>

1. Frames: for several start times (hour, day, month, year and leap-day boundaries) the C++
   program dumps a run of consecutive frames; each must match, bit for bit, the frame flex_gen.py
   builds with the same schedule: a time record in the first frame and in the first frame of every
   minute, no message otherwise.
2. Records: random inputs for every weather-record encoder (and the PIC weekday) are fed to
   `HostTest records`; each output must equal what flex_gen.py's encoder produces.
"""

import datetime as dt
import os
import random
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "tools"))
import flex_gen  # noqa: E402

FRAMES_PER_RUN = 160  # 5 minutes
RECORD_CASES_PER_KIND = 300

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


def compare_frames(exe: str) -> int:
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
    print(f"frames: {frames - failures} of {frames} match flex_gen.py")
    return failures


# ---- record encoders ----

def _text(value) -> str:
    return "-" if value is None else str(value)


def _maybe(rng: random.Random, value, none_chance=0.1):
    return None if rng.random() < none_chance else value


def _temperature(rng: random.Random, low=-130, high=170):
    return _maybe(rng, rng.randint(low, high))


def record_cases(rng: random.Random):
    """Yields (input line for HostTest, expected output from flex_gen)."""
    for _ in range(RECORD_CASES_PER_KIND):
        day = rng.randint(-1000, 60000)
        date = dt.date(1970, 1, 1) + dt.timedelta(days=day)
        yield f"W {day}", str(flex_gen.pic_weekday(date.year, date.month, date.day))

    def header(rng):
        return rng.randint(0, 151), rng.randint(0, 6)

    for _ in range(RECORD_CASES_PER_KIND):
        city, weekday = header(rng)
        current = _temperature(rng)
        current_code = rng.randint(0, 255)
        highs = [_temperature(rng) for _ in range(8)]
        lows = [_temperature(rng) for _ in range(8)]
        codes = [rng.randint(0, 255) for _ in range(8)]
        days = " ".join(f"{_text(h)} {_text(lo)} {c}" for h, lo, c in zip(highs, lows, codes))
        yield (f"A {city} {weekday} {_text(current)} {current_code} {days}",
               flex_gen.a_record(city, weekday, highs, lows, current, current_code, codes))

    for _ in range(RECORD_CASES_PER_KIND):
        city, weekday = header(rng)
        name = "".join(chr(rng.randint(0x20, 0x7D)) for _ in range(rng.randint(0, 30)))
        yield f"J {city} {weekday} {name}", flex_gen.j_record(city, weekday, name)

    for _ in range(RECORD_CASES_PER_KIND):
        city, weekday = header(rng)
        kind = rng.choice("BCKGHI")
        per_body = {"B": 22, "C": 22, "K": 22, "G": 15, "H": 36, "I": 45}[kind]
        count = rng.choice([per_body, 2 * per_body, rng.randint(1, 3 * per_body)])
        if kind == "B":   # flex_gen pads a short 'B' body with "no data" instead of zero bits
            count = per_body * rng.randint(1, 3)
        if kind in "BK":
            temps = [_temperature(rng) for _ in range(count)]
            line_values = [_text(t) for t in temps]
            want = (flex_gen.b_records if kind == "B" else flex_gen.k_records)(city, weekday, temps)
        elif kind == "C":
            codes = [rng.randint(0, 255) for _ in range(count)]
            line_values = [str(c) for c in codes]
            want = flex_gen.c_records(city, weekday, codes)
        elif kind == "G":
            pairs = [_maybe(rng, (rng.randint(0, 201), rng.randint(0, 16))) for _ in range(count)]
            line_values = ["-" if p is None else f"{p[0]}:{p[1]}" for p in pairs]
            want = flex_gen.g_records(city, weekday, [(None, None) if p is None else p for p in pairs])
        elif kind == "H":
            values = [_maybe(rng, rng.randint(0, 21)) for _ in range(count)]
            line_values = [_text(v) for v in values]
            want = flex_gen.h_records(city, weekday, values)
        else:
            flags = [(_maybe(rng, rng.randint(0, 1)), _maybe(rng, rng.randint(0, 1))) for _ in range(count)]
            line_values = [f"{_text(a)}:{_text(b)}" for a, b in flags]
            want = flex_gen.i_records(city, weekday, flags)
        yield f"{kind} {city} {weekday} {' '.join(line_values)}", want

    for _ in range(RECORD_CASES_PER_KIND):
        hour = rng.randint(0, 23)
        mask = rng.randint(0, 0xFFFFFF)
        weekday = rng.randint(0, 6)
        yield f"V {hour} {mask} {weekday}", flex_gen.v_record(hour, mask, weekday)


def compare_records(exe: str) -> int:
    cases = list(record_cases(random.Random(20261205)))
    output = subprocess.run([exe, "records"], input="".join(line + "\n" for line, _ in cases), check=True,
                            capture_output=True, text=True).stdout
    results = output.split("\n")
    failures = 0
    for i, (line, want) in enumerate(cases):
        got = results[i] if i < len(results) else "<missing>"
        if got != want:
            failures += 1
            if failures <= 10:
                print(f"FAIL record {line!r}:\n  got      {got!r}\n  expected {want!r}")
    print(f"records: {len(cases) - failures} of {len(cases)} match flex_gen.py")
    return failures


def main() -> int:
    exe = sys.argv[1]
    failures = compare_frames(exe) + compare_records(exe)
    if failures:
        print(f"{failures} mismatches")
        return 1
    print("all outputs match flex_gen.py")
    return 0


if __name__ == "__main__":
    sys.exit(main())
