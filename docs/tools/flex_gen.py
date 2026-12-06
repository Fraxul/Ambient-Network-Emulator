"""
flex_gen.py - reference FLEX 1600 bps / 2-level frame generator for the Ambient Flurry
radio-side PIC (PIC18F25K20, firmware flurry_full.bin).

Everything here follows what the PIC firmware actually checks (addresses in comments refer to
flurry_full.bin).  See FLEX_generator_spec.md for the prose version.

Conventions
-----------
* "D-space" = data bits as the PIC decodes them.  The PIC samples D = NOT(RB0), so the level
  to drive on RB0 (FSKO1) is  RB0 = 1 - D.  RB1 (FSKO2) is unused in 2-level mode (drive low).
* 1600 bit/s, 625 us per bit, 3000 bits per 1.875 s frame.
* Codeword bit 0 is transmitted first (LSB first).
"""

from __future__ import annotations

import datetime as _dt
from dataclasses import dataclass, field
from typing import Iterable, List, Optional, Sequence, Tuple

BIT_RATE = 1600
BITS_PER_FRAME = 3000
FRAME_SECONDS = 1.875

# ---------------------------------------------------------------------------------------------
# GF(32) / BCH(31,21)
# ---------------------------------------------------------------------------------------------
# The PIC's antilog table at 0x01F2 is 1,2,4,8,16,5,10,... -> primitive polynomial x^5+x^2+1.
_PRIM = 0b100101
_EXP = [0] * 62
_LOG = [0] * 32
_x = 1
for _i in range(31):
    _EXP[_i] = _x
    _LOG[_x] = _i
    _x <<= 1
    if _x & 0x20:
        _x ^= _PRIM
for _i in range(31, 62):
    _EXP[_i] = _EXP[_i - 31]


def _poly_mul(a: int, b: int) -> int:
    r = 0
    while b:
        if b & 1:
            r ^= a
        a <<= 1
        b >>= 1
    return r


def _poly_mod(a: int, m: int) -> int:
    dm = m.bit_length() - 1
    while a and a.bit_length() - 1 >= dm:
        a ^= m << (a.bit_length() - 1 - dm)
    return a


def _min_poly(power: int) -> int:
    """Minimal polynomial (over GF(2)) of alpha^power, as an int (bit k = coeff of x^k)."""
    conj = []
    e = power % 31
    while e not in conj:
        conj.append(e)
        e = (e * 2) % 31
    # product of (x + alpha^e) with GF(32) coefficients
    poly = [1]  # coefficients, index = degree
    for e in conj:
        root = _EXP[e]
        new = [0] * (len(poly) + 1)
        for d, c in enumerate(poly):
            new[d + 1] ^= c                      # c * x
            if c:
                new[d] ^= _EXP[(_LOG[c] + _LOG[root]) % 31]  # c * root
        poly = new
    out = 0
    for d, c in enumerate(poly):
        assert c in (0, 1)
        out |= c << d
    return out


BCH_GEN = _poly_mul(_min_poly(1), _min_poly(3))   # = x^10+x^9+x^8+x^6+x^5+x^3+1
assert BCH_GEN == 0b11101101001, bin(BCH_GEN)


def bch_encode(info21: int) -> int:
    """21 info bits -> 32-bit FLEX codeword.

    Polynomial mapping used by the PIC (syndrome loop 0x314C, bit-flip 0x310A):
    codeword bit i is the coefficient of x^(30-i).  Info bits 0..20 -> x^30..x^10,
    parity bits 21..30 -> x^9..x^0.  Bit 31 = even parity over bits 0..30 (ignored by the PIC).
    """
    info21 &= 0x1FFFFF
    m = 0
    for i in range(21):
        if (info21 >> i) & 1:
            m |= 1 << (30 - i)
    rem = _poly_mod(m, BCH_GEN)
    cw = info21
    for k in range(10):
        if (rem >> k) & 1:
            cw |= 1 << (30 - k)
    if bin(cw).count("1") & 1:
        cw |= 1 << 31
    return cw


def bch_syndromes(cw: int) -> Tuple[int, int]:
    """S1, S3 computed exactly like the PIC (bit 30 -> x^0 ... bit 0 -> x^30). 0,0 = valid."""
    s1 = s3 = 0
    for k in range(31):
        if (cw >> (30 - k)) & 1:
            s1 ^= _EXP[k % 31]
            s3 ^= _EXP[(3 * k) % 31]
    return s1, s3


# ---------------------------------------------------------------------------------------------
# FLEX words
# ---------------------------------------------------------------------------------------------
def flex_cks4(info21: int) -> int:
    """Insert the FLEX 4-bit checksum into bits 0..3 (as checked by the PIC at 0x343C)."""
    info21 &= 0x1FFFF0
    s = ((info21 >> 4) & 0xF) + ((info21 >> 8) & 0xF) + ((info21 >> 12) & 0xF) \
        + ((info21 >> 16) & 0xF) + ((info21 >> 20) & 1)
    return info21 | ((~s) & 0xF)


def fiw_word(cycle: int, frame: int) -> int:
    """Frame Information Word: bits 4-7 cycle (0-14), 8-14 frame (0-127), rest 0."""
    assert 0 <= cycle <= 14 and 0 <= frame <= 127
    return bch_encode(flex_cks4((cycle << 4) | (frame << 8)))


def biw1_word(addr_start: int, vec_start: int, priority: int = 0, carry: int = 0) -> int:
    """BIW1: bits 4-7 priority addr, 8-9 E (= addr_start-1), 10-15 vector start, 16-20 carry-on."""
    e = addr_start - 1
    assert 0 <= e <= 3 and 0 <= vec_start <= 63
    return bch_encode(flex_cks4((priority << 4) | (e << 8) | (vec_start << 10) | (carry << 16)))


def vector_word(vtype: int, start: int, nwords: int) -> int:
    """Vector: bits 4-6 type (5 = alphanumeric), 7-13 start word, 14-20 word count."""
    assert 0 <= start <= 127 and 0 <= nwords <= 127
    return bch_encode(flex_cks4((vtype << 4) | (start << 7) | (nwords << 14)))


IDLE_WORD = bch_encode(0x1FFFFF)

# The two long addresses the Flurry PIC listens to (0x4714 / 0x4790).
ADDR_DATA = (0x00296E, 0x1FFFDA)       # weather + time records  (capcode 3291502)
ADDR_PERSONAL = (0x0012A1, 0x1FFFD9)   # personal messages        (capcode 3318433)


def long_capcode(aw1: int, aw2: int) -> int:
    return aw1 + ((aw2 ^ 0x1FFFFF) << 15) + 0x1F9000


# ---------------------------------------------------------------------------------------------
# Alphanumeric message packing
# ---------------------------------------------------------------------------------------------
def alpha_words(text: str, msg_no: int = 0) -> List[int]:
    """Return [header_word, msg_word1, ...] as 21-bit info values (before BCH).

    header: bits 0-9 K, bit 10 C(=0, single fragment), 11-12 F(=3), 13-18 message number,
            bit 19 R, bit 20 M.
    word 1: bits 0-6 signature S, then 2 chars; following words: 3 chars (7 bits each).
    S = ~(sum of chars > 0x1F) & 0x7F  (exactly what the PIC verifies in 0x2A36; control
    characters such as the ETX padding are not summed by the PIC).
    """
    chars = [ord(c) & 0x7F for c in text]
    for c in chars:
        if c <= 0x1F:
            raise ValueError("control characters would corrupt Ambient records")
    sig = (~sum(chars)) & 0x7F
    slots = [sig] + chars
    while len(slots) % 3:
        slots.append(0x03)                      # ETX padding
    words = []
    for i in range(0, len(slots), 3):
        words.append(slots[i] | (slots[i + 1] << 7) | (slots[i + 2] << 14))
    # K: 10-bit checksum.  The PIC accumulates it (0x2B1/0x2B2) but no check was found; this is
    # the usual FLEX definition (ones' complement of the sum of 8-bit chunks).  [unverified]
    hdr_wo_k = (0 << 10) | (3 << 11) | ((msg_no & 0x3F) << 13)
    s = ((hdr_wo_k >> 8) & 0xFF) + ((hdr_wo_k >> 16) & 0x1F)
    for w in words:
        s += (w & 0xFF) + ((w >> 8) & 0xFF) + ((w >> 16) & 0x1F)
    k = (~s) & 0x3FF
    return [hdr_wo_k | k] + words


@dataclass
class Message:
    addr: Tuple[int, int]
    text: str
    msg_no: int = 0


def build_frame_words(messages: Sequence[Message]) -> List[int]:
    """88 phase-A codewords (11 blocks x 8) carrying the given long-address alpha messages."""
    n = len(messages)
    if len({m.addr for m in messages}) != n:
        # The PIC's per-address state machine (0x4714) stops comparing after the first match,
        # so a second message to the same address in the same frame is silently ignored.
        raise ValueError("only one message per address per frame - concatenate the records")
    addr_start = 1
    vec_start = addr_start + 2 * n
    words: List[Optional[int]] = [None] * 88
    words[0] = biw1_word(addr_start, vec_start)
    next_msg = vec_start + 2 * n
    for i, m in enumerate(messages):
        aw = alpha_words(m.text, m.msg_no)
        hdr, body = aw[0], aw[1:]
        start = next_msg
        nwords = len(aw)                       # header (in vector field) + body words
        if start + len(body) > 88:
            raise ValueError("messages do not fit in one frame (max ~250 chars total)")
        words[addr_start + 2 * i] = bch_encode(m.addr[0])
        words[addr_start + 2 * i + 1] = bch_encode(m.addr[1])
        words[vec_start + 2 * i] = vector_word(5, start, nwords)
        words[vec_start + 2 * i + 1] = bch_encode(hdr)
        for j, w in enumerate(body):
            words[start + j] = bch_encode(w)
        next_msg = start + len(body)
    return [IDLE_WORD if w is None else w for w in words]


def frame_capacity_chars(n_messages: int) -> int:
    """Approximate number of characters that fit (all messages together)."""
    words = 88 - 1 - 4 * n_messages
    return words * 3 - n_messages


# ---------------------------------------------------------------------------------------------
# Bitstream
# ---------------------------------------------------------------------------------------------
SYNC_A_D = 0x78F35939     # 1600/2 A word as seen in D-space (0x06AC, branch '^')
SYNC_NA_D = 0x870CA6C6    # inverted A word


def _bits_msb(value: int, n: int) -> List[int]:
    return [(value >> (n - 1 - i)) & 1 for i in range(n)]


def _bits_lsb(value: int, n: int) -> List[int]:
    return [(value >> i) & 1 for i in range(n)]


def frame_bits_d(cycle: int, frame: int, words: Sequence[int]) -> List[int]:
    """3000 D-space bits for one 1.875 s frame (1600 bps, 2-level)."""
    assert len(words) == 88
    bits: List[int] = []
    bits += [1, 0] * 16                          # bit sync 1 (32 bits)
    bits += _bits_msb(SYNC_A_D, 32)              # A
    bits += [0, 1] * 8                           # B (16 bits, 0x5555 in D-space)
    bits += _bits_msb(SYNC_NA_D, 32)             # ~A
    bits += _bits_lsb(fiw_word(cycle, frame), 32)
    bits += [1, 0] * 20                          # sync 2: 40 bits (25 ms), content not checked
    for b in range(11):                          # 11 interleaved blocks
        blk = words[b * 8:(b + 1) * 8]
        for k in range(32):
            for cw in blk:
                bits.append((cw >> k) & 1)
    assert len(bits) == BITS_PER_FRAME
    return bits


def rb0_levels(bits_d: Iterable[int]) -> List[int]:
    """Logic levels to drive on RB0 (the PIC reads D = NOT RB0)."""
    return [1 - b for b in bits_d]


def pack_bits_msb_first(bits: Sequence[int]) -> bytes:
    out = bytearray()
    for i in range(0, len(bits), 8):
        v = 0
        for b in bits[i:i + 8]:
            v = (v << 1) | b
        v <<= 8 - len(bits[i:i + 8])
        out.append(v)
    return bytes(out)


# ---------------------------------------------------------------------------------------------
# FLEX time
# ---------------------------------------------------------------------------------------------
def flex_position(t: _dt.datetime) -> Tuple[int, int, float]:
    """(cycle, frame, seconds into frame) for a UTC datetime. Frame 0 of cycle 0 = hh:00:00."""
    s = t.minute * 60 + t.second + t.microsecond / 1e6
    cycle = int(s // 240)
    within = s - cycle * 240
    frame = int(within // FRAME_SECONDS)
    return cycle, frame, within - frame * FRAME_SECONDS


def frame_start(t: _dt.datetime, cycle: int, frame: int) -> _dt.datetime:
    base = t.replace(minute=0, second=0, microsecond=0)
    return base + _dt.timedelta(seconds=cycle * 240 + frame * FRAME_SECONDS)


def next_frame(cycle: int, frame: int) -> Tuple[int, int]:
    frame += 1
    if frame == 128:
        frame, cycle = 0, cycle + 1
        if cycle == 15:
            cycle = 0
    return cycle, frame


# ---------------------------------------------------------------------------------------------
# Ambient payload ("~" records, "!T" time record, personal messages)
# ---------------------------------------------------------------------------------------------
def b94(v: int) -> str:
    assert 0 <= v <= 93, v
    return chr(0x20 + v)


def pic_weekday(year: int, month: int, day: int) -> int:
    """Weekday exactly as FUN_2CFA computes it: Monday = 0 ... Sunday = 6."""
    y = year
    q = (23 * month) // 9
    s = q + day + 4 + y
    if month < 3:
        y -= 1
    s += y // 4 - y // 100 + y // 400
    if month >= 3:
        s -= 2
    r = s % 7                                  # Keith: 0 = Sunday
    return 6 if r == 0 else r - 1


def time_record(utc: _dt.datetime, cycle: int, frame: int, max_age_min: int = 5,
                dst: bool = False) -> str:
    """'!T' + 12 chars (decoded at 0x3B38).

    The hour/date come from here; minutes/seconds are taken from the FLEX cycle/frame of the
    frame that carries it, so `utc` should be the UTC time of that frame.
    """
    minute_now = cycle * 4 + (frame >> 5)
    v = [0] * 12
    v[0] = minute_now                         # minute the record was composed
    v[1] = max_age_min                        # reject if older than this (minutes)
    v[2] = 0 if dst else 0x08                 # bit3 = 1 -> standard time (no DST)
    v[3] = 0                                  # unused
    v[4] = 0                                  # extra 1/64-minute correction -> 0x3B
    v[5] = 0                                  # extra minute correction -> 0x3C
    v[6] = utc.year - 2005
    v[7] = utc.day
    v[8] = utc.month
    v[9] = utc.hour
    s = sum(v[:10]) % 4096
    v[10] = s >> 6
    v[11] = s & 0x3F
    return "!T" + "".join(b94(x) for x in v)


def record_header(rtype: str, city: int, weekday: int) -> str:
    n = city * 8 + weekday
    return "~" + rtype + b94(n // 94) + b94(n % 94)


def _cks(body: str) -> str:
    return b94((sum(ord(c) for c in body) & 0xFF) % 94)


class _BitWriter:
    def __init__(self):
        self.bits: List[int] = []

    def put(self, value: int, n: int):
        self.bits += _bits_msb(value, n)

    def chars(self, nchars: int) -> str:
        bits = self.bits + [0] * (6 * nchars - len(self.bits))
        assert len(bits) == 6 * nchars, "bitstream too long"
        out = ""
        for i in range(nchars):
            v = 0
            for b in bits[6 * i:6 * i + 6]:
                v = (v << 1) | b
            out += b94(v)
        return out


def temp_code_forecast(deg_f: Optional[float]) -> int:
    """City-record temperature code (rec[1..16]): degF = 2t + t//2 - 102 with t = v - 3."""
    if deg_f is None:
        return 0                               # <3 -> 'no data'
    best = min(range(3, 94), key=lambda v: abs((2 * (v - 3) + (v - 3) // 2 - 102) - deg_f))
    return best


def temp_byte_current(deg_f: Optional[float]) -> int:
    """Current-temperature byte (RAM 0x3FB[]): degF + 105, 0xFF = no data.

    The PIC accepts bytes 4..254 but reports degF to the display as a signed byte, so values are
    capped at 126 degF (byte 231): 127 degF and up show as no data or negative on the clock."""
    if deg_f is None:
        return 0xFF
    return max(4, min(231, int(round(deg_f)) + 105))


def a_record(city: int, weekday: int, highs_f: Sequence[Optional[float]],
             lows_f: Sequence[Optional[float]], current_f: Optional[float],
             current_code: int, day_codes: Sequence[int]) -> str:
    """'A' record (0x37F6): full 8-day forecast for one city.  Day 0 = the day `weekday` names.

    char pairs d=0..7: (low, high) temperature codes, raw base-94 values
    then bitstream: 8b current temp, 8b current condition code, 8 x 8b day condition codes.
    """
    assert len(highs_f) == 8 and len(lows_f) == 8 and len(day_codes) == 8
    body = ""
    for d in range(8):
        body += b94(temp_code_forecast(lows_f[d])) + b94(temp_code_forecast(highs_f[d]))
    bw = _BitWriter()
    bw.put(temp_byte_current(current_f), 8)
    bw.put(current_code & 0xFF, 8)
    for c in day_codes:
        bw.put(c & 0xFF, 8)
    body += bw.chars(14)
    assert len(body) == 30
    return record_header("A", city, weekday) + body + _cks(body)


def b_records(first_city: int, weekday: int, temps_f: Sequence[Optional[float]]) -> str:
    """'B' records (FUN_19F4): current temperatures, 22 cities per 30-char body."""
    out = record_header("B", first_city, weekday)
    for i in range(0, len(temps_f), 22):
        chunk = list(temps_f[i:i + 22]) + [None] * (22 - len(temps_f[i:i + 22]))
        bw = _BitWriter()
        for t in chunk:
            bw.put(temp_byte_current(t), 8)
        body = bw.chars(30)
        out += body + _cks(body)
    return out


def _multi(rtype: str, first_city: int, weekday: int, per_body: int, nbits: int,
           values: Sequence[int], body_chars: int = 30) -> str:
    """Generic packed record: `per_body` values of `nbits` each per 30-char body."""
    out = record_header(rtype, first_city, weekday)
    for i in range(0, len(values), per_body):
        bw = _BitWriter()
        for v in values[i:i + per_body]:
            bw.put(v, nbits)
        body = bw.chars(body_chars)
        out += body + _cks(body)
    return out


def c_records(first_city: int, weekday: int, codes: Sequence[int]) -> str:
    """'C' (0x39C2): current condition code (8 bits) -> rec[0], 22 cities per body.
    Unused slots in the last body overwrite the following cities - pad with real data."""
    return _multi("C", first_city, weekday, 22, 8, [c & 0xFF for c in codes])


def k_records(first_city: int, weekday: int, temps_f: Sequence[Optional[float]]) -> str:
    """'K' (FUN_1A9A): second temperature per city (RAM 0x493[]), 22 per body, no trend."""
    return _multi("K", first_city, weekday, 22, 8, [temp_byte_current(t) for t in temps_f])


def g_records(first_city: int, weekday: int, pairs: Sequence[Tuple[Optional[int], Optional[int]]]) -> str:
    """'G' (FUN_2000): 12-bit v = q*18 + r per city, 15 per body.  q 0..201 (None = keep,
    sent as 202), r 0..16 (None = keep, sent as 17).  [I] q = wind speed, r = direction (16 pts,
    16 = calm/variable)."""
    vals = []
    for q, r in pairs:
        q = 202 if q is None else q
        r = 17 if r is None else r
        assert 0 <= q <= 202 and 0 <= r <= 17
        vals.append(q * 18 + r)
    return _multi("G", first_city, weekday, 15, 12, vals)


def h_records(first_city: int, weekday: int, values: Sequence[Optional[int]]) -> str:
    """'H' (FUN_213E): 5-bit value 0..21 per city (None = keep), 36 per body."""
    return _multi("H", first_city, weekday, 36, 5, [31 if v is None else v for v in values])


def i_records(first_city: int, weekday: int, flags: Sequence[Tuple[Optional[int], Optional[int]]]) -> str:
    """'I' (FUN_2236): two 1-bit flags per city (None = keep), 45 per body."""
    vals = []
    for a, b in flags:
        vals.append(((3 if a is None else a) << 2) | (3 if b is None else b))
    return _multi("I", first_city, weekday, 45, 4, vals)


def def_records(first_city: int, weekday: int, days: int,
                cities: Sequence[Tuple[Sequence[Optional[float]], Sequence[Optional[float]], Sequence[int]]]) -> str:
    """'D' (2 cities x 4 days), 'E' (4 x 2) or 'F' (8 x 1) partial forecasts (FUN_1C08).

    cities: list of (highs, lows, codes) per city, each of length `days`.  One body per group.
    """
    rtype, ncity = {4: ("D", 2), 2: ("E", 4), 1: ("F", 8)}[days]
    out = record_header(rtype, first_city, weekday)
    for i in range(0, len(cities), ncity):
        grp = list(cities[i:i + ncity])
        body = ""
        for hi_, lo_, _ in grp:
            for d in range(days):
                body += b94(temp_code_forecast(lo_[d])) + b94(temp_code_forecast(hi_[d]))
        bw = _BitWriter()
        for _, _, codes in grp:
            for d in range(days):
                bw.put(codes[d] & 0xFF, 8)
        body += bw.chars(27 - len(body))
        out += body + _cks(body)
    return out


def v_record(expire_hour_utc: int, type_mask: int, weekday: int = 0) -> str:
    """'V' manifest (0x3EB6): 5 bits = 1, 5 bits expiry hour, 24-bit mask (bit n = record state n:
    3=A 4=B 5=C 9=G 10=H 11=I 12=J 13=K).  Do not set D/E/F bits (6-8): they have no counters."""
    bw = _BitWriter()
    bw.put(1, 5)
    bw.put(expire_hour_utc, 5)
    bw.put(type_mask & 0xFFFFFF, 24)
    body = bw.chars(6)
    return record_header("V", 0, weekday) + body + _cks(body)


def j_record(city: int, weekday: int, name: str) -> str:
    """'J' record (0x3A60): 25-char city name stored in rec[25..49]."""
    name = (name + " " * 25)[:25]
    for c in name:
        assert 0x20 <= ord(c) <= 0x7D
    return record_header("J", city, weekday) + name + _cks(name)


def personal_message(device_id: str, text: str) -> str:
    """Text for ADDR_PERSONAL (parser 0x4298): '~A' + 12-digit id + checksum + text (<=134)."""
    assert len(device_id) == 12 and device_id.isdigit()
    head = "~A" + device_id
    ck = b94((sum(ord(c) for c in head) & 0xFF) % 94)
    return head + ck + text[:134]


# ---------------------------------------------------------------------------------------------
if __name__ == "__main__":
    import sys
    # Self-checks
    for info in (0, 0x1FFFFF, 0x12345, 0x0F0F0F, ADDR_DATA[0], ADDR_DATA[1]):
        assert bch_syndromes(bch_encode(info)) == (0, 0)
    assert long_capcode(*ADDR_DATA) == 3291502 and long_capcode(*ADDR_PERSONAL) == 3318433
    now = _dt.datetime(2026, 12, 1, 18, 7, 30, tzinfo=_dt.timezone.utc)
    cyc, frm, off = flex_position(now)
    msgs = [Message(ADDR_DATA, time_record(now, cyc, frm))]
    words = build_frame_words(msgs)
    bits = frame_bits_d(cyc, frm, words)
    print(f"cycle {cyc} frame {frm} (+{off:.3f}s), {len(bits)} bits")
    print("weekday", pic_weekday(2026, 12, 1), "(Mon=0)")
    print(pack_bits_msb_first(rb0_levels(bits)).hex())
    sys.exit(0)
