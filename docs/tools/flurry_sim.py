"""
flurry_sim.py - run the real Flurry PIC firmware in pic18emu and feed it FLEX frames built by
flex_gen.  Used to validate the generator end-to-end.

usage:  python flurry_sim.py [--quick]
"""

from __future__ import annotations

import datetime as dt
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import flex_gen as fg                     # noqa: E402
from pic18emu import PIC18, FCY, EEPROM24AA128   # noqa: E402

ROOT = os.path.dirname(os.path.abspath(__file__))   # flurry_full.bin and the EEPROM dump live here
CYC_PER_BIT = FCY // fg.BIT_RATE          # 1536
CYC_PER_FRAME = CYC_PER_BIT * fg.BITS_PER_FRAME


def load_int_eeprom(path: str) -> bytes:
    """Internal data EEPROM bytes from the user's Intel HEX dump (segment 0xF00000)."""
    ee = bytearray(b"\xff" * 256)
    base = 0
    for line in open(path):
        line = line.strip()
        if not line.startswith(":"):
            continue
        n = int(line[1:3], 16)
        addr = int(line[3:7], 16)
        typ = int(line[7:9], 16)
        data = bytes.fromhex(line[9:9 + 2 * n])
        if typ == 4:
            base = int.from_bytes(data, "big") << 16
        elif typ == 0:
            a = base + addr
            if 0xF00000 <= a < 0xF00100:
                ee[a - 0xF00000:a - 0xF00000 + n] = data
    return bytes(ee)


class UartLog:
    def __init__(self):
        self.buf = bytearray()
        self.mark = 0

    def __call__(self, cyc, b):
        self.buf.append(b)

    def take(self):
        out = bytes(self.buf[self.mark:])
        self.mark = len(self.buf)
        return out


def make_edges(frames_levels, start_cycle, ppm=0.0, invert=False):
    """[(cycle, level)] for consecutive frames of RB0 levels (optional clock error / inversion)."""
    edges = []
    last = None
    bit = CYC_PER_BIT * (1 + ppm * 1e-6)
    n = 0
    for levels in frames_levels:
        for lv in levels:
            if invert:
                lv ^= 1
            if lv != last:
                edges.append((start_cycle + int(round(n * bit)), lv))
                last = lv
            n += 1
    return edges


def _argval(name, default):
    for a in sys.argv:
        if a.startswith(name + "="):
            return type(default)(a.split("=", 1)[1])
    return default


def new_pic():
    flash = open(os.path.join(ROOT, "flurry_full.bin"), "rb").read()
    ee = load_int_eeprom(os.path.join(ROOT, "flurry_eeprom_and_config_bits.hex"))
    pic = PIC18(flash, ee, EEPROM24AA128())
    log = UartLog()
    pic.on_tx = log
    return pic, log


def run(pic, seconds, label=""):
    t0 = time.time()
    pic.run_until(pic.cyc + int(seconds * FCY))
    return time.time() - t0


def q_cmd(pic, log, cmd: bytes, wait=0.3):
    """Send a host command, return everything the PIC answered."""
    log.take()
    pic.uart_send(cmd)
    run(pic, wait)
    return log.take()


def check_q_checksum(resp: bytes) -> bool:
    body, lo, hi = resp[:-2], resp[-2], resp[-1]
    return ((sum(body) + len(body)) & 0xFFFF) == (lo | (hi << 8))


def scenario(debug=True, start_utc=dt.datetime(2026, 12, 1, 18, 7, 30, tzinfo=dt.timezone.utc)):
    pic, log = new_pic()
    run(pic, 1.2)
    print("[boot]", log.take().decode(errors="replace").replace("\n", " | "))
    if debug:
        print("[~C debug on]", q_cmd(pic, log, b"~C(", 0.05))

    if "--sleep" in sys.argv:
        # allow the PIC to sleep between frames: reg 0x1D bit0 = 1 and host line RB2 high
        print("[~QS 1D=01]", q_cmd(pic, log, b"~QS\x1d\x01\x01", 0.05))
        pic.ext[0xF81] |= 0x04
    cyc0, frm0, _ = fg.flex_position(start_utc)
    t_first = fg.frame_start(start_utc, cyc0, frm0)
    city = 5
    plan = {}
    # frame index -> list of messages
    c, f = cyc0, frm0
    frames = []
    for k in range(9):
        utc = fg.frame_start(start_utc, c, f) if k == 0 else frames[-1][2] + dt.timedelta(seconds=1.875)
        frames.append((c, f, utc))
        c, f = fg.next_frame(c, f)
    wd = fg.pic_weekday(frames[0][2].year, frames[0][2].month, frames[0][2].day)
    highs = [60, 62, 64, 66, 68, 70, 72, 74]
    lows = [40, 41, 42, 43, 44, 45, 46, 47]
    codes = [10, 20, 30, 40, 50, 60, 70, 80]
    plan[2] = [fg.Message(fg.ADDR_DATA, fg.time_record(frames[2][2], frames[2][0], frames[2][1]))]
    plan[3] = [fg.Message(fg.ADDR_DATA,
                          fg.a_record(city, wd, highs, lows, 55, 33, codes) +
                          fg.j_record(city, wd, "TEST CITY 5"))]
    plan[4] = [fg.Message(fg.ADDR_DATA, fg.b_records(0, wd, [30 + i for i in range(22)]))]
    plan[5] = [fg.Message(fg.ADDR_PERSONAL, fg.personal_message("191000496471", "Hello from the FLEX generator"))]
    if "--combo" in sys.argv:    # time record + weather records in ONE message
        plan[4] = [fg.Message(fg.ADDR_DATA,
                              fg.time_record(frames[4][2], frames[4][0], frames[4][1]) +
                              fg.a_record(9, wd, highs, lows, 65, 12, codes) +
                              fg.j_record(9, wd, "COMBO CITY"))]
    if "--twomsg" in sys.argv:   # two messages to the data address in one frame
        plan[4] = [fg.Message(fg.ADDR_DATA, fg.j_record(7, wd, "FIRST MSG")),
                   fg.Message(fg.ADDR_DATA, fg.j_record(8, wd, "SECOND MSG"), msg_no=1)]
    if "--fullframe" in sys.argv:
        plan[3] = [fg.Message(fg.ADDR_DATA, fg.b_records(0, wd, [20 + (i % 60) for i in range(152)]))]
    if "--all" in sys.argv:
        # cities 30..37: exercise C, K, G, H, I and D/E/F records
        frames_extra = 6
        for k in range(frames_extra):
            c, f = fg.next_frame(*frames[-1][:2])
            frames.append((c, f, frames[-1][2] + dt.timedelta(seconds=1.875)))
        plan[6] = [fg.Message(fg.ADDR_DATA, fg.c_records(30, wd, list(range(40, 62))))]
        plan[7] = [fg.Message(fg.ADDR_DATA, fg.k_records(30, wd, [70 + i for i in range(22)]))]
        plan[8] = [fg.Message(fg.ADDR_DATA, fg.g_records(30, wd, [(5 * i, i) for i in range(15)]))]
        plan[9] = [fg.Message(fg.ADDR_DATA, fg.h_records(30, wd, [i % 22 for i in range(36)]))]
        plan[10] = [fg.Message(fg.ADDR_DATA, fg.i_records(30, wd, [(i & 1, (i >> 1) & 1) for i in range(45)]))]
        plan[11] = [fg.Message(fg.ADDR_DATA, fg.def_records(
            30, wd, 4, [([80, 81, 82, 83], [50, 51, 52, 53], [1, 2, 3, 4]),
                        ([90, 91, 92, 93], [60, 61, 62, 63], [5, 6, 7, 8])]))]
    levels = []
    for k, (c, f, utc) in enumerate(frames):
        words = fg.build_frame_words(plan.get(k, []))
        levels.append(fg.rb0_levels(fg.frame_bits_d(c, f, words)))
    nfr = _argval("--frames", len(frames))
    frames = frames[:nfr]
    levels = levels[:nfr]
    start = pic.cyc + FCY // 10 + _argval("--offset", 0)
    pic.set_rb0_stream(make_edges(levels, start, ppm=_argval("--ppm", 0.0), invert="--invert" in sys.argv))
    print(f"[stream] {len(frames)} frames from cycle {frames[0][0]} frame {frames[0][1]} "
          f"({frames[0][2]:%Y-%m-%d %H:%M:%S.%f} UTC), weekday {wd}")
    for k in range(len(frames)):
        wall = run(pic, fg.FRAME_SECONDS if k else fg.FRAME_SECONDS + 0.1)
        out = log.take()
        print(f"[frame {k} c{frames[k][0]} f{frames[k][1]}] {wall:.1f}s wall  uart: {out!r}")

    if "--sleep" in sys.argv:
        print(f"[sleep] PIC slept {pic.sleep_count} times; host now pulls RB2 low")
        pic.ext[0xF81] &= ~0x04
        run(pic, 2.0)
        log.take()
    r = pic.ram
    print("clock RAM: time16=%04X pm=%d day=%d month=%d year=%d dow=%d cyc/frm=%d/%d" % (
        r[0x2E] | (r[0x2F] << 8), r[0x30] & 1, r[0x31], r[0x32], r[0x33], r[0x3FA], r[0x18C], r[0x18D]))
    print("current temp RAM 0x3FB[0..6]:", list(r[0x3FB:0x3FB + 7]))
    cmds = [b"~QG", b"~QT", b"~QW" + bytes([city]), b"~QW" + bytes([3]), b"~QM\x00\x00\x00"]
    if "--fullframe" in sys.argv:
        cmds = [b"~QW" + bytes([151])]
    if "--combo" in sys.argv:
        cmds = [b"~QG", b"~QW" + bytes([9])]
    if "--twomsg" in sys.argv:
        cmds = [b"~QW" + bytes([7]), b"~QW" + bytes([8])]
    if "--all" in sys.argv:
        cmds += [b"~QW" + bytes([30]), b"~QW" + bytes([31]), b"~QW" + bytes([33])]
    for cmd in cmds:
        resp = q_cmd(pic, log, cmd)
        ok = check_q_checksum(resp) if len(resp) > 4 else None
        print(f"[{cmd!r}] checksum_ok={ok} -> {resp!r}")
    return pic, log


if __name__ == "__main__":
    if "--boot" in sys.argv:
        pic, log = new_pic()
        wall = run(pic, 1.2)
        print(f"[boot] {wall:.1f}s wall, cyc={pic.cyc}")
        print(log.take())
    else:
        scenario(debug="--nodebug" not in sys.argv)
