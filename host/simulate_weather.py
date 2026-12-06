"""End-to-end check of the weather broadcast on the emulated Flurry PIC.

usage: python -I host/simulate_weather.py <path to HostTest.exe> [--frames=N] [--scenario=K]

For each scenario (a UTC start time), `HostTest dump-weather` produces the frames the firmware would
transmit (time sync + the synthetic weather test pattern, see src/ambient/SyntheticWeather.h).
They are streamed into the real PIC firmware running in docs/tools/pic18emu.py; afterwards the
PIC is queried like the display does (`~QW c`) and every field is checked against the pattern.

Also reports which forecast day the PIC hands out as the first displayed day and any `#ERR` traces.
"""

import datetime as dt
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "tools"))
import flex_gen as fg  # noqa: E402
import flurry_sim as sim  # noqa: E402

SCENARIOS = [
    # (UTC start, description)
    (dt.datetime(2026, 12, 5, 18, 0, 0), "device boot time: after 11:00 UTC, same date locally"),
    (dt.datetime(2026, 12, 6, 2, 0, 0), "before 11:00 UTC, local (UTC-5) date is a day behind"),
    (dt.datetime(2026, 12, 6, 10, 59, 0), "crossing the 11:00 UTC daily rollover"),
]
CITIES = [0, 1, 2, 16, 40, 43, 44, 45, 50, 87, 88, 93, 131, 132, 137, 151]
EASTERN_ZONE_INDEX = 1   # the user's clock
QW_PAYLOAD_LENGTH = 56


def condition_map(code: int) -> int:
    """CM(): how the PIC reports a condition code to the display."""
    if code == 0xFF:
        return 0
    if code <= 0x2F:
        return code + 1
    if code <= 0x5E:
        return code
    if code <= 0x8F:
        return code - 1
    return 1


def forecast_temperature_reported(deg_f) -> int:
    """T2() of the code the encoder sends for deg_f, as an unsigned byte."""
    code = fg.temp_code_forecast(deg_f)
    if code < 3 or code > 93:
        return 0x80
    t = code - 3
    return (2 * t + t // 2 - 102) & 0xFF


# Condition codes as the display showed them (docs/FLEX_generator_spec.md section 13), keyed by the
# test pattern's description; the wind adds 48 (light, "LW") or 96 (heavy, "HW").
DAY_PART_ICONS = ["PC", "CLDY", "PC LR", "PC R", "CLDY LR", "CLDY R", "CLDY LS", "CLDY S", "CLDY LR LS",
                  "CLDY R S", "CLDY R LS", "CLDY LR S", "TSTM LR", "TSTM R"]
OBSERVED_CODES = {"NONE": 0, "SUN": 1}
for _slot, _icon in enumerate(DAY_PART_ICONS[:12]):
    for _part, _suffix in enumerate(["", " AM", " PM"]):
        OBSERVED_CODES[_icon + _suffix] = 2 + 13 * _part + _slot
for _part, _suffix in enumerate(["", " AM", " PM"]):
    OBSERVED_CODES["TSTM LR" + _suffix] = 41 + 2 * _part
    OBSERVED_CODES["TSTM R" + _suffix] = 42 + 2 * _part
WIND_SUFFIXES = ["", " LW", " HW"]


def survey_condition(index: int):
    """(description, raw code) of the test pattern's index-th condition."""
    index %= 132
    wind, within = divmod(index, 44)
    if within < 2:
        sky = ["NONE", "SUN"][within]
    else:
        slot, part = divmod(within - 2, 3)
        sky = DAY_PART_ICONS[slot] + ["", " AM", " PM"][part]
    return sky + WIND_SUFFIXES[wind], OBSERVED_CODES[sky] + 48 * wind


def expected_city(c: int):
    """Field values the PIC should report for city c under the synthetic test pattern."""
    if c < 132:
        description, today_code = survey_condition(c)
        later_code = survey_condition(c + 44)[1]
        name = f"{c:03d} {description}"
    else:
        today_code = later_code = 0xFF
        name = f"{c:03d}"
    pollen = c % 4 == 1
    if pollen:
        name += " POL"
    return {
        "current": min(c, 126),
        "second": 0,
        "current_code": condition_map(today_code),
        # forecast day k -> (high, low, condition) as reported
        "days": [(forecast_temperature_reported(50 + 10 * k), forecast_temperature_reported(20 + 10 * k),
                  condition_map(today_code if k == 0 else later_code)) for k in range(8)],
        "name": name.ljust(25).encode(),
        "wind_speed": 0,
        "wind_direction": 1,   # calm
        "h": 0,
        "i": (1 if pollen else 0) | 2,   # inverted flags: first = not pollen, second always 0
    }


def check_city(c: int, payload: bytes):
    """Returns (list of problems, first forecast day shown)."""
    want = expected_city(c)
    problems = []

    def expect(name, got, wanted):
        if got != wanted:
            problems.append(f"{name}: got {got!r}, expected {wanted!r}")

    expect("weekday", payload[0] != 0, True)
    expect("current temperature", payload[1], want["current"])
    if payload[2] not in (1, 2):   # 1 = no previous value, 2 = steady
        problems.append(f"trend: got {payload[2]}, expected 1 or 2")
    expect("second temperature", payload[3], want["second"])
    expect("current condition", payload[4], want["current_code"])
    codes, highs, lows = list(payload[5:12]), list(payload[12:19]), list(payload[19:26])
    expect("name", payload[26:51], want["name"])
    expect("zero byte", payload[51], 0)
    expect("wind speed", payload[52], want["wind_speed"])
    expect("wind direction", payload[53], want["wind_direction"])
    expect("H value", payload[54], want["h"])
    expect("I flags", payload[55], want["i"])

    # Which forecast day comes first: match the highs (missing days at the end read 0x80/0x81).
    first_day = None
    for k in range(3):
        days = want["days"][k:k + 7]
        if all(highs[i] == d[0] and lows[i] == d[1] and codes[i] == d[2]
               for i, d in enumerate(days) if i < len(days)) and \
                all(highs[i] in (0x80, 0x81) for i in range(len(days), 7)):
            first_day = k
            break
    if first_day is None:
        problems.append(f"forecast: highs {highs}, lows {lows}, codes {codes} match no day offset")
    return problems, first_day


def run_scenario(exe: str, start: dt.datetime, description: str, frame_count: int) -> int:
    unix_seconds = int(start.replace(tzinfo=dt.timezone.utc).timestamp())
    print(f"\n=== {start:%Y-%m-%d %H:%M:%S} UTC: {description} ===")
    output = subprocess.run([exe, "dump-weather", str(unix_seconds), str(frame_count)], check=True,
                            capture_output=True, text=True).stdout
    frames = []
    messages = []
    for line in output.splitlines():
        _, hex_bits, message = (line.split(" ", 2) + [""])[:3]
        messages.append(message)
        bits = []
        for byte in bytes.fromhex(hex_bits):
            bits += [(byte >> (7 - i)) & 1 for i in range(8)]
        frames.append(fg.rb0_levels(bits[:fg.BITS_PER_FRAME]))

    pic, log = sim.new_pic()
    sim.run(pic, 1.2)
    boot = log.take()
    if b"Releasing Host" not in boot:
        print("FAIL: PIC did not boot:", boot)
        return 1
    sim.q_cmd(pic, log, b"~QS\x1a\x01" + bytes([EASTERN_ZONE_INDEX]), 0.05)
    sim.q_cmd(pic, log, b"~C(", 0.05)   # debug traces on

    pic.set_rb0_stream(sim.make_edges(frames, pic.cyc + sim.FCY // 10))
    trace = bytearray()
    errors = []
    for k in range(len(frames)):
        sim.run(pic, fg.FRAME_SECONDS if k else fg.FRAME_SECONDS + 0.1)
        frame_trace = log.take()
        trace += frame_trace
        if b"#ERR" in frame_trace:
            errors.append(f"frame {k}: {frame_trace!r}; it carried {messages[k][:40]!r}")
    sim.q_cmd(pic, log, b"~C ", 0.05)   # debug traces off for the queries
    sim.run(pic, 0.2)
    log.take()

    print(f"streamed {len(frames)} frames; sync marks: {trace.count(b'^')}; frames with #ERR traces: {len(errors)}")
    for line in errors[:10]:
        print("   ", line)

    clock = sim.q_cmd(pic, log, b"~QG")
    local = sim.q_cmd(pic, log, b"~QT")
    if len(clock) >= 10 and len(local) >= 10:
        g, t = clock[3:10], local[3:10]
        print(f"~QG base clock 20{g[0]:02d}-{g[1]:02d}-{g[2]:02d} {g[3]:02d}:{g[4]:02d}:{g[5]:02d}; "
              f"~QT local 20{t[0]:02d}-{t[1]:02d}-{t[2]:02d} {t[3]:02d}:{t[4]:02d}:{t[5]:02d}")

    failures = 0
    first_days = set()
    for c in CITIES:
        query = b"~QW" + bytes([c])
        response = sim.q_cmd(pic, log, query)
        if len(response) != len(query) + QW_PAYLOAD_LENGTH + 2 or not sim.check_q_checksum(response):
            print(f"city {c}: bad response {response!r}")
            failures += 1
            continue
        payload = response[len(query):len(query) + QW_PAYLOAD_LENGTH]
        problems, first_day = check_city(c, payload)
        first_days.add(first_day)
        if problems:
            failures += 1
            print(f"city {c}: FAIL")
            for problem in problems:
                print("   ", problem)
    if not failures:
        print(f"all {len(CITIES)} cities report the test pattern; first displayed forecast day: "
              f"{sorted(d for d in first_days if d is not None)} (weekday byte {payload[0]})")
    return failures


def main() -> int:
    exe = sys.argv[1]
    frame_count = sim._argval("--frames", 56)
    only = sim._argval("--scenario", -1)
    failures = 0
    for index, (start, description) in enumerate(SCENARIOS):
        if only in (-1, index):
            failures += run_scenario(exe, start, description, frame_count)
    print("\nPASS" if not failures else f"\n{failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
