"""Bit-rate trim check on the emulated Flurry PIC: reception quality (the display's signal meter).

usage: python -I host/simulate_trim.py <path to HostTest.exe> [--ppm=P] [--trim=T] [--frames=N]

`HostTest dump-samples` produces the transmitter's sample buffers (time sync + synthetic weather,
whose long frames reach the last blocks) with bit-rate trim T ppm. They are streamed into the real
PIC firmware (docs/tools/pic18emu.py) with the samples P ppm longer than nominal as the PIC sees
them, i.e. P models the crystal mismatch (P < 0: transmitter fast). Frames start on a grid that is
also P ppm long, as FlexTransmitter keeps them on its own UTC grid.

At every 1.875 s frame tick the PIC turns its per-frame BCH counters (RAM 0x3E-0x41: clean,
1 bit corrected, 2 bits corrected, uncorrectable) into the reception quality 0-3 (RAM 0x18B, reg
0x1F bits 0-1); see docs/Host_UART_protocol.md. The script prints each tick and a summary; a trim
of T = P cancels the mismatch.
"""

import collections
import datetime as dt
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "docs", "tools"))
import flex_gen as fg  # noqa: E402
import flurry_sim as sim  # noqa: E402

START = dt.datetime(2026, 12, 5, 18, 0, 0, tzinfo=dt.timezone.utc)
CYC_PER_SAMPLE = sim.CYC_PER_BIT // 8   # 192 instruction cycles per 12.8 kHz sample
TICK_STEP_SECONDS = 0.025


def frame_levels(hex_samples: str) -> list:
    """FSK Out 1 level of every sample (= RB0, the PIC reads D = NOT RB0)."""
    levels = []
    for byte in bytes.fromhex(hex_samples):
        levels += [(byte >> (2 * i)) & 1 for i in range(4)]
    return levels


def make_edges(frames: list, start_cycle: int, ppm: float) -> list:
    scale = 1 + ppm * 1e-6
    edges = []
    last = None
    for k, levels in enumerate(frames):
        frame_start = start_cycle + k * sim.CYC_PER_FRAME * scale
        for i, level in enumerate(levels):
            if level != last:
                edges.append((int(round(frame_start + i * CYC_PER_SAMPLE * scale)), level))
                last = level
    return edges


def main() -> int:
    exe = sys.argv[1]
    ppm = sim._argval("--ppm", 0.0)
    trim = sim._argval("--trim", 0)
    frame_count = sim._argval("--frames", 12)
    output = subprocess.run([exe, "dump-samples", str(int(START.timestamp())), str(frame_count), str(trim)],
                            check=True, capture_output=True, text=True).stdout
    frames = [frame_levels(line.split()[1]) for line in output.splitlines()]

    pic, log = sim.new_pic()
    sim.run(pic, 1.2)
    log.take()
    pic.set_rb0_stream(make_edges(frames, pic.cyc + sim.FCY // 10, ppm))

    ram = pic.ram
    readings = collections.Counter()
    peak = [0, 0, 0, 0]
    t = 0.0
    print(f"PIC sees samples {ppm:+g} ppm long; transmitter trim {trim:+d} ppm")
    while t < frame_count * fg.FRAME_SECONDS + 0.5:
        sim.run(pic, TICK_STEP_SECONDS)
        t += TICK_STEP_SECONDS
        counters = list(ram[0x3E:0x42])
        if any(counters):
            peak = [max(a, b) for a, b in zip(peak, counters)]
        elif any(peak):
            state = ram[0x18B]
            readings[state] += 1
            print(f"  t={t:6.2f}s  codewords clean/1-bit/2-bit/bad = {peak}  -> quality {state}")
            peak = [0, 0, 0, 0]
    summary = ", ".join(f"{readings[q]} x {q}" for q in sorted(readings, reverse=True))
    print(f"quality readings: {summary}")
    return 0 if set(readings) == {3} else 1


if __name__ == "__main__":
    sys.exit(main())
