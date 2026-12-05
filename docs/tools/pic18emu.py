"""
pic18emu.py - small PIC18F25K20 emulator, just complete enough to run the Ambient Flurry
radio-side firmware (flurry_full.bin) with an injected FSK bitstream on RB0.

Modelled: full PIC18 base instruction set (no extended set), access bank / BSR, FSR indirect
regs, table reads, PCL writes, 31-level stack + fast shadows, two-priority interrupts,
TMR0 (16/8-bit), TMR1 (32.768 kHz async crystal), TMR2 (prescaler/PR2), INT0/INT2 edges,
UART TX/RX (instant TX, timed RX), MSSP I2C master + 24AA128, internal data EEPROM, ports.
Clock: Fosc 9.8304 MHz -> 2.4576 M instruction cycles/s (75 cycles per 32 kHz tick,
768 per 3200 Hz TMR2 period, 1536 per 1600 bps bit).
"""

from __future__ import annotations

import heapq
from typing import Callable, List, Optional, Tuple

FCY = 2457600
CYC_PER_T1 = 75

# SFR addresses (from DFP/pic18f25k20.h)
PORTA, PORTB, PORTC = 0xF80, 0xF81, 0xF82
LATA, LATB, LATC = 0xF89, 0xF8A, 0xF8B
TRISA, TRISB, TRISC = 0xF92, 0xF93, 0xF94
PIE1, PIR1, IPR1, PIE2, PIR2, IPR2 = 0xF9D, 0xF9E, 0xF9F, 0xFA0, 0xFA1, 0xFA2
EECON1, EECON2, EEDATA, EEADR = 0xFA6, 0xFA7, 0xFA8, 0xFA9
RCSTA, TXSTA, TXREG, RCREG = 0xFAB, 0xFAC, 0xFAD, 0xFAE
SSPCON2, SSPCON1, SSPSTAT, SSPADD, SSPBUF = 0xFC5, 0xFC6, 0xFC7, 0xFC8, 0xFC9
T2CON, PR2, TMR2 = 0xFCA, 0xFCB, 0xFCC
T1CON, TMR1L, TMR1H = 0xFCD, 0xFCE, 0xFCF
RCON, T0CON, TMR0L, TMR0H = 0xFD0, 0xFD5, 0xFD6, 0xFD7
STATUS = 0xFD8
FSR2L, FSR2H, PLUSW2, PREINC2, POSTDEC2, POSTINC2, INDF2 = 0xFD9, 0xFDA, 0xFDB, 0xFDC, 0xFDD, 0xFDE, 0xFDF
BSR = 0xFE0
FSR1L, FSR1H, PLUSW1, PREINC1, POSTDEC1, POSTINC1, INDF1 = 0xFE1, 0xFE2, 0xFE3, 0xFE4, 0xFE5, 0xFE6, 0xFE7
WREG = 0xFE8
FSR0L, FSR0H, PLUSW0, PREINC0, POSTDEC0, POSTINC0, INDF0 = 0xFE9, 0xFEA, 0xFEB, 0xFEC, 0xFED, 0xFEE, 0xFEF
INTCON3, INTCON2, INTCON = 0xFF0, 0xFF1, 0xFF2
PRODL, PRODH, TABLAT, TBLPTRL, TBLPTRH, TBLPTRU = 0xFF3, 0xFF4, 0xFF5, 0xFF6, 0xFF7, 0xFF8
PCL, PCLATH, PCLATU, STKPTR, TOSL, TOSH, TOSU = 0xFF9, 0xFFA, 0xFFB, 0xFFC, 0xFFD, 0xFFE, 0xFFF

IRQ_REGS = {INTCON, INTCON2, INTCON3, PIE1, PIR1, IPR1, PIE2, PIR2, IPR2, RCON}


class EEPROM24AA128:
    def __init__(self, data: Optional[bytes] = None):
        self.mem = bytearray(data) if data else bytearray(b"\xff" * 16384)
        self.state = "idle"
        self.addr = 0
        self.page: dict = {}
        self.reading = False
        self.log_writes = False

    def start(self):
        self._commit()
        self.state = "ctrl"

    def stop(self):
        self._commit()
        self.state = "idle"

    def _commit(self):
        for a, v in self.page.items():
            self.mem[a] = v
        self.page = {}

    def write_byte(self, v: int) -> bool:
        if self.state == "ctrl":
            if (v & 0xF0) != 0xA0:
                self.state = "idle"
                return False
            self.reading = bool(v & 1)
            self.state = "read" if self.reading else "ahi"
            return True
        if self.state == "ahi":
            self.addr = (v & 0x3F) << 8
            self.state = "alo"
            return True
        if self.state == "alo":
            self.addr |= v
            self.state = "data"
            return True
        if self.state == "data":
            self.page[self.addr] = v
            self.addr = (self.addr & ~0x3F) | ((self.addr + 1) & 0x3F)
            return True
        return False

    def read_byte(self) -> int:
        v = self.mem[self.addr]
        self.addr = (self.addr + 1) & 0x3FFF
        return v


class PIC18:
    def __init__(self, flash: bytes, int_eeprom: bytes = b"", ext_eeprom: Optional[EEPROM24AA128] = None):
        self.flash = bytearray(flash) + bytearray(b"\xff" * (0x8000 - len(flash)))
        self.ram = bytearray(4096)
        self.ee = bytearray(int_eeprom) + bytearray(b"\xff" * (256 - len(int_eeprom)))
        self.i2c = ext_eeprom or EEPROM24AA128()
        self.ops: List[Optional[Callable]] = [None] * (len(self.flash) // 2)
        self.reset()

    # ------------------------------------------------------------------ reset / state
    def reset(self):
        r = self.ram
        self.W = 0
        self.status = 0
        self.bsr = 0
        self.pc = 0
        self.cyc = 0
        self.stack: List[int] = []
        self.shadow = (0, 0, 0)
        self.sleeping = False
        self.sleep_count = 0
        r[TRISA] = r[TRISB] = r[TRISC] = 0xFF
        r[INTCON] = 0
        r[INTCON2] = 0xF5
        r[INTCON3] = 0xC0
        r[IPR1] = 0xFF
        r[IPR2] = 0xFF
        r[RCON] = 0x1C
        r[PR2] = 0xFF
        r[T0CON] = 0xFF
        r[TXSTA] = 0x02
        # timers
        self.t0_val = 0; self.t0_ref = 0; self.t0_hbuf = 0; self.t0_hwr = 0
        self.t1_val = 0; self.t1_ref = 0
        self.t2_val = 0; self.t2_ref = 0; self.t2_post = 0
        # uart
        self.tx: List[Tuple[int, int]] = []
        self.rxq: List[Tuple[int, int]] = []
        self.on_tx: Optional[Callable[[int, int], None]] = None
        # ports / external levels
        self.ext = {PORTA: 0x00, PORTB: 0x09, PORTC: 0x80}   # RB0 idle high, RB3 high (no WP), RX idle high
        self.edges: List[Tuple[int, int]] = []    # (cycle, rb0 level)
        self.edge_i = 0
        # callbacks at cycles
        self.timers: List[Tuple[int, int, Callable]] = []
        self._seq = 0
        self.irq_dirty = True
        self.evt_dirty = True
        self.irq = 0
        self.next_evt = 0
        self.isr_hook: Optional[Callable] = None
        self.pc_hooks: dict = {}

    # ------------------------------------------------------------------ external API
    def set_rb0_stream(self, edges: List[Tuple[int, int]]):
        """edges: sorted list of (cycle, level) for RB0 (FSKO1)."""
        self.edges = edges
        self.edge_i = 0
        self.evt_dirty = True

    def uart_send(self, data: bytes, at: Optional[int] = None, spacing: int = 240):
        t = self.cyc if at is None else at
        for b in data:
            self.rxq.append((t, b))
            t += spacing
        self.rxq.sort()

    def call_at(self, cycle: int, fn: Callable):
        self._seq += 1
        heapq.heappush(self.timers, (cycle, self._seq, fn))
        self.evt_dirty = True

    # ------------------------------------------------------------------ timers (lazy)
    def _t0_now(self):
        c = self.ram[T0CON]
        if not (c & 0x80) or (c & 0x20):
            return self.t0_val
        pre = 1 if (c & 0x08) else (2 << (c & 7))
        n = (self.cyc - self.t0_ref) // pre
        mask = 0xFF if (c & 0x40) else 0xFFFF
        return (self.t0_val + n) & mask

    def _t0_rebase(self, val):
        c = self.ram[T0CON]
        self.t0_val = val
        self.t0_ref = self.cyc

    def _t1_now(self):
        if not (self.ram[T1CON] & 1):
            return self.t1_val
        return (self.t1_val + self.cyc // CYC_PER_T1 - self.t1_ref) & 0xFFFF

    def _t1_set(self, v):
        self.t1_val = v & 0xFFFF
        self.t1_ref = self.cyc // CYC_PER_T1
        self.evt_dirty = True

    def _t2_pre(self):
        p = self.ram[T2CON] & 3
        return 1 if p == 0 else (4 if p == 1 else 16)

    def _t2_now(self):
        if not (self.ram[T2CON] & 4):
            return self.t2_val
        n = (self.cyc - self.t2_ref) // self._t2_pre()
        pr = self.ram[PR2]
        v = self.t2_val
        to_match = (pr - v + 1) if v <= pr else (256 - v + pr + 1)
        if n < to_match:
            return (v + n) & 0xFF
        return (n - to_match) % (pr + 1)

    def _t2_next_match(self):
        if not (self.ram[T2CON] & 4):
            return None
        pr = self.ram[PR2]
        v = self.t2_val
        to_match = (pr - v + 1) if v <= pr else (256 - v + pr + 1)
        return self.t2_ref + to_match * self._t2_pre()

    def _t2_rebase(self, newval=None, keep_phase=True):
        cur = self._t2_now()
        pre = self._t2_pre()
        if newval is None:
            self.t2_val = cur
            if keep_phase:
                self.t2_ref = self.cyc - ((self.cyc - self.t2_ref) % pre)
            else:
                self.t2_ref = self.cyc
        else:
            self.t2_val = newval
            self.t2_ref = self.cyc
        self.evt_dirty = True

    def _t1_next_ovf(self):
        if not (self.ram[T1CON] & 1):
            return None
        tick = self.t1_ref + (0x10000 - self.t1_val)
        return tick * CYC_PER_T1

    # ------------------------------------------------------------------ events
    def _compute_next_evt(self):
        cands = []
        t2 = self._t2_next_match()
        if t2 is not None:
            cands.append(t2)
        t1 = self._t1_next_ovf()
        if t1 is not None:
            cands.append(t1)
        if self.edge_i < len(self.edges):
            cands.append(self.edges[self.edge_i][0])
        if self.timers:
            cands.append(self.timers[0][0])
        self.next_evt = min(cands) if cands else 1 << 62
        self.evt_dirty = False

    def _process_events(self):
        r = self.ram
        changed = True
        while changed:
            changed = False
            t2 = self._t2_next_match()
            if t2 is not None and t2 <= self.cyc:
                self.t2_val = 0
                self.t2_ref = t2
                post = ((r[T2CON] >> 3) & 0xF) + 1
                self.t2_post += 1
                if self.t2_post >= post:
                    self.t2_post = 0
                    r[PIR1] |= 0x02
                    self.irq_dirty = True
                changed = True
            t1 = self._t1_next_ovf()
            if t1 is not None and t1 <= self.cyc:
                self.t1_val = 0
                self.t1_ref = t1 // CYC_PER_T1
                r[PIR1] |= 0x01
                self.irq_dirty = True
                changed = True
            while self.edge_i < len(self.edges) and self.edges[self.edge_i][0] <= self.cyc:
                _, lvl = self.edges[self.edge_i]
                old = self.ext[PORTB] & 1
                self.ext[PORTB] = (self.ext[PORTB] & 0xFE) | lvl
                if lvl != old:
                    edg = r[INTCON2] & 0x40
                    if (lvl and edg) or (not lvl and not edg):
                        r[INTCON] |= 0x02
                        self.irq_dirty = True
                self.edge_i += 1
            while self.timers and self.timers[0][0] <= self.cyc:
                _, _, fn = heapq.heappop(self.timers)
                fn(self)
                changed = True
        self._compute_next_evt()

    def _compute_irq(self):
        r = self.ram
        ic = r[INTCON]
        ic2 = r[INTCON2]
        ic3 = r[INTCON3]
        pir1 = self._pir1()
        hi = lo = False
        if ic & 0x10 and ic & 0x02:
            hi = True
        if ic & 0x20 and ic & 0x04:
            if ic2 & 0x04: hi = True
            else: lo = True
        if ic & 0x08 and ic & 0x01:
            if ic2 & 0x01: hi = True
            else: lo = True
        if ic3 & 0x10 and ic3 & 0x02:
            if ic3 & 0x80: hi = True
            else: lo = True
        if ic3 & 0x08 and ic3 & 0x01:
            if ic3 & 0x40: hi = True
            else: lo = True
        p = r[PIE1] & pir1
        if p & r[IPR1]: hi = True
        if p & ~r[IPR1] & 0xFF: lo = True
        p = r[PIE2] & r[PIR2]
        if p & r[IPR2]: hi = True
        if p & ~r[IPR2] & 0xFF: lo = True
        self.wake = hi or lo
        ipen = r[RCON] & 0x80
        if not ipen:
            self.irq = 0x08 if ((ic & 0x80) and (hi or lo)) else 0
        elif (ic & 0x80) and hi:
            self.irq = 0x08
        elif (ic & 0x80) and (ic & 0x40) and lo:
            self.irq = 0x18
        else:
            self.irq = 0
        self.irq_dirty = False

    def _pir1(self):
        v = self.ram[PIR1] | 0x10      # TXIF always ready
        if self.rxq and self.rxq[0][0] <= self.cyc:
            v |= 0x20
        else:
            v &= ~0x20
        return v

    # ------------------------------------------------------------------ register file
    def rd(self, a: int) -> int:
        if a < 0xF60:
            return self.ram[a]
        return self._sfr_rd(a)

    def wr(self, a: int, v: int):
        if a < 0xF60:
            self.ram[a] = v
        else:
            self._sfr_wr(a, v & 0xFF)

    def _fsr(self, n):
        lo = (FSR0L, FSR1L, FSR2L)[n]
        r = self.ram
        return ((r[lo + 1] & 0x0F) << 8) | r[lo]

    def _set_fsr(self, n, v):
        lo = (FSR0L, FSR1L, FSR2L)[n]
        self.ram[lo] = v & 0xFF
        self.ram[lo + 1] = (v >> 8) & 0x0F

    _INDIRECT = {}
    for _n, (_ind, _pinc, _pdec, _prei, _plw) in enumerate(
            [(INDF0, POSTINC0, POSTDEC0, PREINC0, PLUSW0),
             (INDF1, POSTINC1, POSTDEC1, PREINC1, PLUSW1),
             (INDF2, POSTINC2, POSTDEC2, PREINC2, PLUSW2)]):
        _INDIRECT[_ind] = (_n, "ind")
        _INDIRECT[_pinc] = (_n, "pinc")
        _INDIRECT[_pdec] = (_n, "pdec")
        _INDIRECT[_prei] = (_n, "prei")
        _INDIRECT[_plw] = (_n, "plw")

    def _ind_addr(self, a):
        n, kind = self._INDIRECT[a]
        f = self._fsr(n)
        if kind == "ind":
            return f
        if kind == "pinc":
            self._set_fsr(n, f + 1); return f
        if kind == "pdec":
            self._set_fsr(n, f - 1); return f
        if kind == "prei":
            self._set_fsr(n, f + 1); return (f + 1) & 0xFFF
        w = self.W if self.W < 128 else self.W - 256
        return (f + w) & 0xFFF

    def _sfr_rd(self, a):
        r = self.ram
        if a in self._INDIRECT:
            t = self._ind_addr(a)
            if t in self._INDIRECT:
                return 0
            return self.rd(t)
        if a == WREG: return self.W
        if a == STATUS: return self.status
        if a == BSR: return self.bsr
        if a == PCL:
            r[PCLATH] = (self.pc >> 8) & 0xFF
            r[PCLATU] = (self.pc >> 16) & 0x1F
            return self.pc & 0xFF
        if a == TOSL: return (self.stack[-1] & 0xFF) if self.stack else 0
        if a == TOSH: return ((self.stack[-1] >> 8) & 0xFF) if self.stack else 0
        if a == TOSU: return ((self.stack[-1] >> 16) & 0x1F) if self.stack else 0
        if a == STKPTR: return len(self.stack)
        if a == PIR1: return self._pir1()
        if a == TMR0L:
            v = self._t0_now()
            self.t0_hbuf = (v >> 8) & 0xFF
            return v & 0xFF
        if a == TMR0H: return self.t0_hbuf
        if a == TMR1L: return self._t1_now() & 0xFF
        if a == TMR1H: return (self._t1_now() >> 8) & 0xFF
        if a == TMR2: return self._t2_now()
        if a in (PORTA, PORTB, PORTC):
            tris = r[a + 0x12]
            lat = r[a + 9]
            return (lat & ~tris & 0xFF) | (self.ext[a] & tris)
        if a == RCREG:
            if self.rxq and self.rxq[0][0] <= self.cyc:
                self.irq_dirty = True
                return self.rxq.pop(0)[1]
            return 0
        if a == TXSTA: return r[TXSTA] | 0x02
        if a == SSPCON2: return r[SSPCON2] & 0xE0
        return r[a]

    def _sfr_wr(self, a, v):
        r = self.ram
        if a in self._INDIRECT:
            t = self._ind_addr(a)
            if t not in self._INDIRECT:
                self.wr(t, v)
            return
        if a == WREG: self.W = v; return
        if a == STATUS: self.status = (self.status & 0xE0) | (v & 0x1F); return
        if a == BSR: self.bsr = v & 0x0F; return
        if a == PCL:
            self.pc = (r[PCLATU] << 16) | (r[PCLATH] << 8) | (v & 0xFE)
            self.cyc += 1
            return
        if a == STKPTR: return
        if a in (PORTA, PORTB, PORTC):
            r[a + 9] = v; return
        if a == TMR0L:
            self._t0_rebase((self.t0_hwr << 8) | v); return
        if a == TMR0H:
            self.t0_hwr = v; return
        if a == T0CON:
            cur = self._t0_now(); r[a] = v; self._t0_rebase(cur); return
        if a == TMR1L:
            self._t1_set((self._t1_now() & 0xFF00) | v); return
        if a == TMR1H:
            self._t1_set((self._t1_now() & 0x00FF) | (v << 8)); return
        if a == T1CON:
            cur = self._t1_now(); r[a] = v; self._t1_set(cur); return
        if a == TMR2:
            self._t2_rebase(newval=v); return
        if a in (T2CON, PR2):
            cur = self._t2_now()
            r[a] = v
            self.t2_val = cur
            self.t2_ref = self.cyc
            self.evt_dirty = True
            return
        if a == TXREG:
            self.tx.append((self.cyc, v))
            if self.on_tx:
                self.on_tx(self.cyc, v)
            return
        if a == SSPBUF:
            ack = self.i2c.write_byte(v)
            r[SSPCON2] = (r[SSPCON2] & ~0x40) | (0 if ack else 0x40)
            r[PIR1] |= 0x08
            self.irq_dirty = True
            return
        if a == SSPCON2:
            new = v & 0x1F                      # SEN/RSEN/PEN/RCEN/ACKEN complete instantly
            r[SSPCON2] = (v & 0xA0) | (r[SSPCON2] & 0x40)
            if new & 0x01: self.i2c.start()
            if new & 0x02: self.i2c.start()
            if new & 0x04: self.i2c.stop()
            if new & 0x08: r[SSPBUF] = self.i2c.read_byte()
            if new & 0x1F:
                r[PIR1] |= 0x08
                self.irq_dirty = True
            return
        if a == EECON1:
            r[a] = v & 0xFC | (r[a] & 0)
            if v & 0x01 and not (v & 0xC0):
                r[EEDATA] = self.ee[r[EEADR]]
            if v & 0x02 and v & 0x04 and not (v & 0xC0):
                self.ee[r[EEADR]] = r[EEDATA]
                r[PIR2] |= 0x10
                self.irq_dirty = True
            r[a] = v & 0xFC
            return
        r[a] = v
        if a in IRQ_REGS:
            self.irq_dirty = True

    # ------------------------------------------------------------------ flags helpers
    def _add(self, a, b, cin):
        s = a + b + cin
        res = s & 0xFF
        st = 0
        if s > 0xFF: st |= 1
        if (a & 0xF) + (b & 0xF) + cin > 0xF: st |= 2
        if res == 0: st |= 4
        if (~(a ^ b) & (a ^ res)) & 0x80: st |= 8
        if res & 0x80: st |= 16
        self.status = (self.status & 0xE0) | st
        return res

    def _zn(self, res):
        st = self.status & ~0x14
        if res == 0: st |= 4
        if res & 0x80: st |= 16
        self.status = st
        return res

    # ------------------------------------------------------------------ decoder
    def _isize(self, pc):
        op = self.flash[pc] | (self.flash[pc + 1] << 8)
        hi = op >> 8
        if (op >> 12) == 0xC or (op & 0xFE00) == 0xEC00 or hi == 0xEE or hi == 0xEF:
            return 4
        return 2

    def _compile(self, idx):
        pc0 = idx * 2
        fl = self.flash
        op = fl[pc0] | (fl[pc0 + 1] << 8)
        op2 = fl[pc0 + 2] | (fl[pc0 + 3] << 8) if pc0 + 3 < len(fl) else 0
        cpu = self
        nxt = pc0 + 2

        def addr_of(f, a):
            if a:
                return None
            return f if f < 0x60 else 0xF00 | f

        def make_ea(f, a):
            # Indirect registers are resolved exactly once per instruction (so that e.g.
            # "MOVF POSTDEC0,f" decrements FSR0 once, as on silicon).
            fixed = addr_of(f, a)
            if fixed is not None:
                if fixed in cpu._INDIRECT:
                    return lambda: cpu._ind_addr(fixed)
                return lambda: fixed

            def banked():
                x = (cpu.bsr << 8) | f
                return cpu._ind_addr(x) if x in cpu._INDIRECT else x
            return banked

        def skip_from(pc_after):
            return pc_after + self._isize(pc_after)

        # simple ops
        if op == 0x0000 or (op >> 12) == 0xF:
            def f_():
                cpu.pc = nxt; cpu.cyc += 1
            return f_
        if op == 0x0003:
            def f_():
                cpu.pc = nxt; cpu.cyc += 1; cpu.sleeping = True; cpu.sleep_count += 1
            return f_
        if op in (0x0004, 0x00FF, 0x0005, 0x0006, 0x0007):
            if op == 0x00FF:
                def f_():
                    cpu.reset()
                return f_
            if op == 0x0006:
                def f_():
                    cpu.stack.pop(); cpu.pc = nxt; cpu.cyc += 1
                return f_
            if op == 0x0005:
                def f_():
                    cpu.stack.append(nxt); cpu.pc = nxt; cpu.cyc += 1
                return f_
            def f_():
                cpu.pc = nxt; cpu.cyc += 1
            return f_
        if 0x0008 <= op <= 0x000B:
            mode = op & 3

            def f_():
                r = cpu.ram
                p = r[TBLPTRL] | (r[TBLPTRH] << 8) | ((r[TBLPTRU] & 0x3F) << 16)
                if mode == 3:
                    p = (p + 1) & 0x3FFFFF
                r[TABLAT] = cpu.flash[p] if p < len(cpu.flash) else 0xFF
                if mode == 1:
                    p = (p + 1) & 0x3FFFFF
                elif mode == 2:
                    p = (p - 1) & 0x3FFFFF
                r[TBLPTRL] = p & 0xFF; r[TBLPTRH] = (p >> 8) & 0xFF; r[TBLPTRU] = p >> 16
                cpu.pc = nxt; cpu.cyc += 2
            return f_
        if 0x000C <= op <= 0x000F:
            def f_():
                cpu.pc = nxt; cpu.cyc += 2
            return f_
        if op in (0x0010, 0x0011):
            fast = op & 1

            def f_():
                cpu.pc = cpu.stack.pop()
                if fast:
                    cpu.W, cpu.status, cpu.bsr = cpu.shadow
                ic = cpu.ram[INTCON]
                if not (ic & 0x80) or not (cpu.ram[RCON] & 0x80):
                    cpu.ram[INTCON] = ic | 0x80
                else:
                    cpu.ram[INTCON] = ic | 0x40
                cpu.irq_dirty = True
                cpu.cyc += 2
            return f_
        if op in (0x0012, 0x0013):
            fast = op & 1

            def f_():
                cpu.pc = cpu.stack.pop()
                if fast:
                    cpu.W, cpu.status, cpu.bsr = cpu.shadow
                cpu.cyc += 2
            return f_
        hi = op >> 8
        if (op & 0xFFF0) == 0x0100:
            k = op & 0xF

            def f_():
                cpu.bsr = k; cpu.pc = nxt; cpu.cyc += 1
            return f_
        if 0x08 <= hi <= 0x0F:
            k = op & 0xFF
            if hi == 0x0E:
                def f_():
                    cpu.W = k; cpu.pc = nxt; cpu.cyc += 1
            elif hi == 0x0F:
                def f_():
                    cpu.W = cpu._add(cpu.W, k, 0); cpu.pc = nxt; cpu.cyc += 1
            elif hi == 0x08:
                def f_():
                    cpu.W = cpu._add(k, (~cpu.W) & 0xFF, 1); cpu.pc = nxt; cpu.cyc += 1
            elif hi == 0x09:
                def f_():
                    cpu.W = cpu._zn(cpu.W | k); cpu.pc = nxt; cpu.cyc += 1
            elif hi == 0x0A:
                def f_():
                    cpu.W = cpu._zn(cpu.W ^ k); cpu.pc = nxt; cpu.cyc += 1
            elif hi == 0x0B:
                def f_():
                    cpu.W = cpu._zn(cpu.W & k); cpu.pc = nxt; cpu.cyc += 1
            elif hi == 0x0C:
                def f_():
                    cpu.W = k; cpu.pc = cpu.stack.pop(); cpu.cyc += 2
            else:  # MULLW
                def f_():
                    p = cpu.W * k
                    cpu.ram[PRODL] = p & 0xFF; cpu.ram[PRODH] = p >> 8
                    cpu.pc = nxt; cpu.cyc += 1
            return f_
        if (op & 0xFE00) == 0x0200:   # MULWF
            ea = make_ea(op & 0xFF, (op >> 8) & 1)

            def f_():
                p = cpu.W * cpu.rd(ea())
                cpu.ram[PRODL] = p & 0xFF; cpu.ram[PRODH] = p >> 8
                cpu.pc = nxt; cpu.cyc += 1
            return f_
        top6 = op >> 10
        if 1 <= top6 <= 0x17 and top6 not in (2, 3):
            d = (op >> 9) & 1
            ea = make_ea(op & 0xFF, (op >> 8) & 1)
            kind = top6

            def store(res, a):
                if d:
                    cpu.wr(a, res)
                else:
                    cpu.W = res

            if kind in (0x0B, 0x0F, 0x12, 0x13):      # DECFSZ INCFSZ INFSNZ DCFSNZ
                def f_():
                    a = ea(); v = cpu.rd(a)
                    res = (v - 1) & 0xFF if kind in (0x0B, 0x13) else (v + 1) & 0xFF
                    cpu.pc = nxt; cpu.cyc += 1
                    store(res, a)
                    sk = (res == 0) if kind in (0x0B, 0x0F) else (res != 0)
                    if sk:
                        n = cpu._isize(nxt); cpu.pc = nxt + n; cpu.cyc += n // 2
                return f_

            def f_():
                a = ea(); v = cpu.rd(a)
                cpu.pc = nxt; cpu.cyc += 1
                if kind == 0x01: res = cpu._add(v, 0xFF, 0)
                elif kind == 0x04: res = cpu._zn(v | cpu.W)
                elif kind == 0x05: res = cpu._zn(v & cpu.W)
                elif kind == 0x06: res = cpu._zn(v ^ cpu.W)
                elif kind == 0x07: res = cpu._zn((~v) & 0xFF)
                elif kind == 0x08: res = cpu._add(v, cpu.W, cpu.status & 1)
                elif kind == 0x09: res = cpu._add(v, cpu.W, 0)
                elif kind == 0x0A: res = cpu._add(v, 1, 0)
                elif kind == 0x0C:
                    c = cpu.status & 1
                    res = (v >> 1) | (c << 7)
                    cpu.status = (cpu.status & ~1) | (v & 1)
                    res = cpu._zn(res)
                elif kind == 0x0D:
                    c = cpu.status & 1
                    res = ((v << 1) | c) & 0xFF
                    cpu.status = (cpu.status & ~1) | (v >> 7)
                    res = cpu._zn(res)
                elif kind == 0x0E: res = ((v << 4) | (v >> 4)) & 0xFF
                elif kind == 0x10: res = cpu._zn(((v >> 1) | (v << 7)) & 0xFF)
                elif kind == 0x11: res = cpu._zn(((v << 1) | (v >> 7)) & 0xFF)
                elif kind == 0x14: res = cpu._zn(v)
                elif kind == 0x15: res = cpu._add(cpu.W, (~v) & 0xFF, cpu.status & 1)   # SUBFWB
                elif kind == 0x16: res = cpu._add(v, (~cpu.W) & 0xFF, cpu.status & 1)   # SUBWFB
                elif kind == 0x17: res = cpu._add(v, (~cpu.W) & 0xFF, 1)                # SUBWF
                else: raise RuntimeError(hex(op))
                store(res, a)
            return f_
        if (op >> 12) == 0x6:
            sub = (op >> 9) & 7
            ea = make_ea(op & 0xFF, (op >> 8) & 1)
            if sub <= 3:
                def f_():
                    v = cpu.rd(ea())
                    w = cpu.W
                    sk = (v < w, v == w, v > w, v == 0)[sub]
                    cpu.pc = nxt; cpu.cyc += 1
                    if sk:
                        n = cpu._isize(nxt); cpu.pc = nxt + n; cpu.cyc += n // 2
                return f_
            if sub == 4:
                def f_():
                    cpu.pc = nxt; cpu.cyc += 1; cpu.wr(ea(), 0xFF)
            elif sub == 5:
                def f_():
                    cpu.pc = nxt; cpu.cyc += 1; cpu.wr(ea(), 0); cpu.status |= 4
            elif sub == 6:
                def f_():
                    a = ea(); cpu.pc = nxt; cpu.cyc += 1
                    cpu.wr(a, cpu._add(0, (~cpu.rd(a)) & 0xFF, 1))
            else:
                def f_():
                    cpu.pc = nxt; cpu.cyc += 1; cpu.wr(ea(), cpu.W)
            return f_
        if 7 <= (op >> 12) <= 0xB:
            kind = op >> 12
            b = (op >> 9) & 7
            m = 1 << b
            ea = make_ea(op & 0xFF, (op >> 8) & 1)
            if kind == 0xA or kind == 0xB:
                want = 0 if kind == 0xB else m

                def f_():
                    v = cpu.rd(ea())
                    cpu.pc = nxt; cpu.cyc += 1
                    if (v & m) == want:
                        n = cpu._isize(nxt); cpu.pc = nxt + n; cpu.cyc += n // 2
                return f_
            if kind == 7:
                def f_():
                    a = ea(); cpu.pc = nxt; cpu.cyc += 1; cpu.wr(a, cpu.rd(a) ^ m)
            elif kind == 8:
                def f_():
                    a = ea(); cpu.pc = nxt; cpu.cyc += 1; cpu.wr(a, cpu.rd(a) | m)
            else:
                nm = (~m) & 0xFF

                def f_():
                    a = ea(); cpu.pc = nxt; cpu.cyc += 1; cpu.wr(a, cpu.rd(a) & nm)
            return f_
        if (op >> 12) == 0xC:
            src = op & 0xFFF
            dst = op2 & 0xFFF
            n4 = pc0 + 4

            def f_():
                v = cpu.rd(src)
                cpu.pc = n4; cpu.cyc += 2
                cpu.wr(dst, v)
            return f_
        if (op >> 11) in (0x1A, 0x1B):
            n = op & 0x7FF
            if n & 0x400:
                n -= 0x800
            tgt = nxt + 2 * n
            if (op >> 11) == 0x1A:
                def f_():
                    cpu.pc = tgt; cpu.cyc += 2
            else:
                def f_():
                    cpu.stack.append(nxt); cpu.pc = tgt; cpu.cyc += 2
            return f_
        if (op >> 11) == 0x1C:
            cond = (op >> 8) & 7
            n = op & 0xFF
            if n & 0x80:
                n -= 0x100
            tgt = nxt + 2 * n
            bit, val = [(4, 4), (4, 0), (1, 1), (1, 0), (8, 8), (8, 0), (16, 16), (16, 0)][cond]

            def f_():
                if (cpu.status & bit) == val:
                    cpu.pc = tgt; cpu.cyc += 2
                else:
                    cpu.pc = nxt; cpu.cyc += 1
            return f_
        if (op & 0xFE00) == 0xEC00:
            tgt = ((op & 0xFF) | ((op2 & 0xFFF) << 8)) * 2
            fast = op & 0x100
            n4 = pc0 + 4

            def f_():
                cpu.stack.append(n4)
                if fast:
                    cpu.shadow = (cpu.W, cpu.status, cpu.bsr)
                cpu.pc = tgt; cpu.cyc += 2
            return f_
        if hi == 0xEF:
            tgt = ((op & 0xFF) | ((op2 & 0xFFF) << 8)) * 2

            def f_():
                cpu.pc = tgt; cpu.cyc += 2
            return f_
        if hi == 0xEE:
            fn = (op >> 4) & 3
            k = ((op & 0xF) << 8) | (op2 & 0xFF)
            n4 = pc0 + 4

            def f_():
                cpu._set_fsr(fn, k); cpu.pc = n4; cpu.cyc += 2
            return f_
        raise RuntimeError("unimplemented opcode %04X at %04X" % (op, pc0))

    # ------------------------------------------------------------------ main loop
    def run_until(self, cycle_end: int):
        ops = self.ops
        while self.cyc < cycle_end:
            if self.evt_dirty:
                self._compute_next_evt()
            if self.cyc >= self.next_evt:
                self._process_events()
            if self.irq_dirty:
                self._compute_irq()
            if self.sleeping:
                if self.wake:
                    self.sleeping = False
                else:
                    self.cyc = max(self.cyc, min(self.next_evt, cycle_end))
                    continue
            if self.irq:
                vec = self.irq
                self.stack.append(self.pc)
                self.shadow = (self.W, self.status, self.bsr)
                if vec == 0x08:
                    self.ram[INTCON] &= ~0x80
                else:
                    self.ram[INTCON] &= ~0x40
                self.pc = vec
                self.cyc += 2
                self.irq_dirty = True
                self.irq = 0
                if self.isr_hook:
                    self.isr_hook(self, vec)
                continue
            i = self.pc >> 1
            op = ops[i]
            if op is None:
                op = ops[i] = self._compile(i)
            if self.pc_hooks and self.pc in self.pc_hooks:
                self.pc_hooks[self.pc](self)
            op()
