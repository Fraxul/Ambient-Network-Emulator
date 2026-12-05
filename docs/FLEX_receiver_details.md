# Flurry PIC — FLEX receiver internals (and what a signal generator must produce)

All addresses are program addresses in `flurry_full.bin`; RAM addresses are 12-bit data
addresses. **[C]** = confirmed in code, **[I]** = inference, **[?]** = open.

## 1. Bit acquisition

| Element | Detail |
|---|---|
| Sample clock | Timer2, 3200 Hz (`T2CON=0x06`, `PR2=0x2F`), high-priority ISR 0x0B20 → 0x0B2E [C] |
| Samples | `0x5F0 = !RB0` (FSKO1), `0x5F1 = !RB1` (FSKO2) [C] |
| Symbol divider | `0x2CE` = ticks per symbol: 2 (1600 sym/s) or 1 (3200 sym/s); counter `0x2CC` [C] |
| Clock recovery | INT0 on RB0 rising edge (ISR 0x0BF2): in search mode TMR2 := `0x2CE>>1` (resample mid-symbol); during sync-2 TMR2 phase is summed (0x2D0/0x2D1, count 0x2D2) and the mean (FUN_1E00 divide) trims TMR2 at tick 31 (0x1E46) [C] |
| FIL VAR (RC2) | 1 while searching/1600 sym/s; cleared to 0 when a 3200 sym/s mode is detected (0x08C2) [C] |
| RA2 | cleared when sync-1 is found, set again after the FIW [C]; purpose [I] radio QC |

Receiver state `0x2CD`: 0 = search (0x06AC), 1 = sync-1 tail + FIW (0x08C2), 2 = sync-2
(0x1E46), 3 = data (0x0ABE). Reset to search by 0x0656 (also prints `.` in debug).

## 2. Sync-1 detection (0x06AC) [C]

32-bit shift register `0x2C9:0x2C8:0x2C7:0x2C6` (MSB first, newest bit in bit 0 of 0x2C6), fed
with `D = !RB0`.

| Window seen in D-space | Interpreted as | Debug char | Bytes still to read before data |
|---|---|---|---|
| `code' : 0x5939` with code' ∈ {0x78F3, 0x4F97, 0x84E7, 0x215F} | A word (correct polarity) | `^` | 10 (B + ~A + FIW) |
| `code : 0xA6C6` with code ∈ {0x870C, 0xB068, 0x7B18, 0xDEA0} | ~A word (arrived late / inverted stream) | `` ` `` | 4 (FIW) |
| `0xCB20:5939` / `0x34DF:A6C6` | sets 0x11F.2 only, not decoded | — | — |

Mode bits written to `0x192` and later moved to bit 2 (4-level) / bit 3 (3200 sym/s):

| D-space A word | multimon-ng style A word | FLEX mode | 4-level | 3200 sym/s |
|---|---|---|---|---|
| 0x78F3_5939 | 0x870C_A6C6 | 1600 bps / 2-level | 0 | 0 |
| 0x4F97_5939 | 0xB068_A6C6 | 3200 bps / 4-level | 1 | 0 |
| 0x84E7_5939 | 0x7B18_A6C6 | 3200 bps / 2-level | 0 | 1 |
| 0x215F_5939 | 0xDEA0_A6C6 | 6400 bps / 4-level | 1 | 1 |

So, relative to the firmware: **data bit D = NOT(RB0 level)**, and a correctly-polarised frame
shows `0x78F35939…` (1600/2) in D-space at the A position. (multimon-ng lists the same codes
in the opposite polarity; it auto-detects polarity, the PIC does not for data.)

## 3. Sync-1 tail and Frame Information Word (0x08C2) [C]

Bits are shifted LSB-first into `0x18E..0x191` (byte counter 0x2CA, bit counter 0x2CB). The last
32 bits before byte-count 0x12 are the FIW. Side effects at byte counts:
* 0x0F → FUN_0864: initialise block buffers (ping-pong 0x193 / 0x213), per-phase state.
* 0x10 → latch TMR0/TMR1 into 0x148–0x14B, count syncs in 0x14C.
* 0x11 → **`TMR1 := 0x1D71`**: re-phases the 1.875 s frame timer so the next TMR1 interrupt comes
  ≈20 ms before the next frame starts (radio warm-up). Clears the miss counter 0x2CF.
* 0x12 → choose symbol rate / FIL VAR from mode bits, go to state 2.

FIW decode (0x34AC, on the first block): BCH (≤1 corrected bit accepted) + FLEX 4-bit checksum
(0x343C), then **cycle = bits 4–7 → 0x18C**, **frame = bits 8–14 → 0x18D**. Bad FIW → 0xFF.
Between FIWs, 0x4BAC increments frame (0–127) and cycle (0–15) itself each TMR1 tick.

FLEX 4-bit checksum as implemented (0x343C, also used for BIW): with the 21 info bits b0…b20,
`cks = ~(nib(4..7)+nib(8..11)+nib(12..15)+nib(16..19)+b20) & 0xF`, stored in bits 0–3.

## 4. Sync-2 (0x1E46) [C]

Not decoded; the PIC just waits 80 ticks of 3200 Hz (= 25 ms) while averaging INT0 edge phase.
The generator should put plenty of transitions here (e.g. alternating bits).

## 5. Block de-interleaver (0x0ABE → 0x099C) [C]

Per symbol the bits are pushed as pairs:

| Mode | pushes per symbol |
|---|---|
| 1600/2 | (A, 0), (0, 0) |
| 3200/4 (1600 sym/s) | (A, B), (0, 0) |
| 3200/2 (3200 sym/s) | (A, 0) — consecutive symbols alternate between the A/B and C/D slots |
| 6400/4 | (A, B) — consecutive symbols alternate between the A/B and C/D slots |

Words are laid out `word[cw*4 + phase]` (phase 0..3 = A..D), each push shifts a 32-bit word
right and inserts at bit 31, so the **first transmitted bit of a codeword ends in bit 0**. After
32 pushes (8 codewords × 4 phase slots) the next bit column starts → standard FLEX interleave:
`bit0(cw0) bit0(cw1) … bit0(cw7) bit1(cw0) …` per phase. 32 columns = one block (8 codewords
per phase); blocks alternate between 0x193 and 0x213; after 11 blocks the frame is done and the
receiver resets to search (0x0994 → 0x192.6 → 0x0656).

## 6. Codeword checking [C]

* FUN_314C: BCH(31,21) syndrome decoder over GF(2⁵) (antilog table at 0x01F2: 1,2,4,8,16,5,10…
  → primitive polynomial x⁵+x²+1; generator polynomial therefore
  x¹⁰+x⁹+x⁸+x⁶+x⁵+x³+1). Returns 0 = clean, 1/2 = corrected bits, 3 = uncorrectable. Result
  kept in 0x293. The 32nd (even-parity) bit is not used.
* Characters from an uncorrectable word are replaced by 0 (and poison the record, see below).

## 7. Per-phase frame parsing (0x4516 / 0x4B28 / jump table 0x4B72) [C]

Word index 0x5B5 runs 0…87 (11 blocks × 8) per phase. Two "receivers" (0x5B4 = 0/1), each with a
9-byte state block at 0x29A / 0x2A3 copied to 0x2AC… (`0x2AC` = state, `0x2AD` = phase locked
to, `0x2AE` = vector/message start, `0x2AF` = length, `0x2B0` = C/F flags, `0x2B1/2` = K sum
[?], `0x2B3` = signature sum, `0x2B4` = signature).

* Word 0 = BIW1: after BCH+checksum, `addr_start[phase] (0x2BA+) = bits 8–9 + 1`,
  `vec_start[phase] (0x2BE+) = bits 10–15`. Bad BIW → phase ignored for this frame.
* If after the address field of all phases nothing matched, reception for the frame stops
  (0x4C80, trace `)`).

Receiver state machine (`0x2AC`):

| State | At word | Action |
|---|---|---|
| 1 | address field | compare 21-bit word with **aw1**: rx0 `0x00296E`, rx1 `0x0012A1` → state 3 |
| 3 | next word | compare with **aw2**: rx0 `0x1FFFDA`, rx1 `0x1FFFD9` → state 5, vector index = `vec_start + (idx − addr_start) − 1` (else back to 1) |
| 5 | vector word 1 | `start = bits 7–13`, `N = bits 14–20`; state 6, `N := N−1` if N>1; reject if `start+N > 88` (err 0x1B). Vector type (bits 4–6) is **not** checked |
| 6 | vector word 2 (long address) | FLEX alpha header: `C = bit 10`, `F = bits 11–12`, K-sum start → state 9 |
| 8 | message start (short-vector path) | same header handling as 6 |
| 9 | first message word | if F == 3: bits 0–6 = **signature S**, then 2 chars; else 3 chars → state 10 |
| 10 | following message words | 3 chars per word (bits 0–6, 7–13, 14–20) |
| end | word `start+N−1` | FUN_2A36: message complete (signature check `S == ~Σchars & 0x7F`), state 0 |

Characters > 0x1F are summed into the signature and passed on; control characters (e.g. ETX
padding) and characters from bad words are passed as 0 and not summed. Messages with C = 1
(more fragments) are not completed (FUN_2A36 returns early) → **send single-fragment messages
(C = 0, F = 3)**. I did not find the 10-bit K checksum being verified [?]; generate it correctly
anyway.

Char routing (0x447C → 0x445C): receiver 0 → broadcast parser 0x3F94; receiver 1 → personal
message parser 0x4298.

## 8. Recipe for a compatible 1600 bps / 2-level frame (for an RB0 generator)

Bit times are 625 µs. Durations: sync-1 + FIW 90 ms (144 bits), sync-2 25 ms (40 bits), data
11 × 256 bits = 1760 ms → 1875 ms total.

1. 32 bits alternating (bit sync).
2. A word: 32 bits, MSB first: D-space `0x78F35939` (RB0 = NOT D).
3. B word: 16 bits alternating (`0x5555` D-space).
4. ~A: `0x870CA6C6` D-space, MSB first.
5. FIW: 32-bit codeword, LSB first; info bits: 0–3 checksum, 4–7 cycle (0–14), 8–14 frame
   (0–127), 15–20 zero; bits 21–30 BCH parity, bit 31 even parity.
6. Sync-2: 40 bits with transitions (e.g. alternating).
7. 11 blocks, each 8 codewords interleaved bit-by-bit (bit k of cw0..cw7, then bit k+1…).
   Codeword stream for one long-address alphanumeric message (word indices within the frame):

| Word | Content |
|---|---|
| 0 | BIW1: E=0 (address field starts at word 1), V = 3 (vector field start), P=0, carry-on 0 |
| 1 | aw1 (`0x00296E` data / `0x0012A1` personal) |
| 2 | aw2 (`0x1FFFDA` / `0x1FFFD9`) |
| 3 | vector word 1: type 5 (alpha), start = 5, N = message words + 1 |
| 4 | vector word 2 = alpha header: K, C=0, F=3, message number, R=0, M=0 |
| 5 | S + char1 + char2 |
| 6… | 3 chars per word, pad with ETX (0x03) |
| rest | idle codewords |

   `start + N − 1 ≤ 88`, so one frame carries at most ~250 characters per message; use several
   messages (or frames) for more records.
8. Send real cycle/frame numbers: cycle = ⌊minute/4⌋, frame = ⌊(seconds since start of the
   4-minute cycle)/1.875⌋, with frame 0 of cycle 0 starting exactly at hh:00:00 UTC. The time
   record's minute check and the clock's minutes/seconds depend on this.

> This recipe is now implemented and validated against the real firmware (running in an
> emulator): see `FLEX_generator_spec.md`, `tools/flex_gen.py`, `tools/flurry_sim.py`.

The exact BCH bit ordering and the long-address/alpha conventions should be validated by
round-tripping the generated bitstream through a decoder before connecting to the clock.
Caveat: current **multimon-ng** (`demod_flex.c`) does *not* handle long addresses — it computes
`capcode = aw1 − 0x8000` from the first word only and logs "Found 'Long Address' bit,
ignoring"; its two-word formula `aw1 + ((aw2 ^ 0x1FFFFF) << 15) + 0x1F9000` is commented out.
It is still useful for checking sync/FIW/BCH/BIW and for a short-address test message; PDW
handles long addresses. Existing open-source FLEX encoders (e.g. *tinyflex*) are a useful
reference [I: check their long-address support].

Cross-check against multimon-ng source (verified): its mode table is `{0x870C,1600,2}`,
`{0xB068,1600,4}`, `{0x7B18,3200,2}`, `{0xDEA0,3200,4}`, `{0x4C7C,3200,4}` (symbol rate,
levels) — identical to the PIC's decoding; its sync check is `AAAA : A6C6AAAA : ~AAAA`; it
assembles codewords LSB-first; for the alpha header it uses `frag = (w>>11)&3`,
`cont = (w>>10)&1` and drops the first 7-bit slot when `frag == 3`, and skips ETX (0x03).

## 9. Power management [C/I]

* After a successful sync the PIC "tracks" (0x11F.3): Timer1 wakes it ≈20 ms before each frame;
  the search window is limited (0x068C compares TMR1H with 0x1C); 64 consecutive misses
  (0x2CF) drop back to continuous search.
* Before `SLEEP` (main loop 0x770A) it clears RA1, RA2, RC2 and disables INT0/TMR2; it only
  sleeps while RB2 is high.
