"""Minimal linear-sweep PIC18 disassembler with K20 SFR names.
usage: python pic18dis.py firmware.bin header.h out.lst
"""
import re, sys

binf, hdr, outf = sys.argv[1:4]
code = open(binf, 'rb').read()
sfr = {}
for line in open(hdr, encoding='latin-1'):
    m = re.search(r'extern volatile unsigned char\s+(\w+)\s+__at\(0x([0-9A-Fa-f]+)\)', line)
    if m:
        a = int(m.group(2), 16)
        sfr.setdefault(a, m.group(1))

def fname(f, a):
    if a == 0:
        if f >= 0x60:
            return sfr.get(0xF00 + f, 'SFR_%03X' % (0xF00 + f))
        return '0x%02X' % f
    return '0x%02X,B' % f

def fname12(f):
    if f >= 0xF60:
        return sfr.get(f, 'SFR_%03X' % f)
    return '0x%03X' % f

def w(i):
    return code[i] | (code[i + 1] << 8)

def sx(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v

BYTE_OPS = {0x01: 'DECF', 0x04: 'IORWF', 0x05: 'ANDWF', 0x06: 'XORWF', 0x07: 'COMF',
            0x08: 'ADDWFC', 0x09: 'ADDWF', 0x0A: 'INCF', 0x0B: 'DECFSZ', 0x0C: 'RRCF',
            0x0D: 'RLCF', 0x0E: 'SWAPF', 0x0F: 'INCFSZ', 0x10: 'RRNCF', 0x11: 'RLNCF',
            0x12: 'INFSNZ', 0x13: 'DCFSNZ', 0x14: 'MOVF', 0x15: 'SUBFWB', 0x16: 'SUBWFB',
            0x17: 'SUBWF'}
F_OPS = {0: 'CPFSLT', 1: 'CPFSEQ', 2: 'CPFSGT', 3: 'TSTFSZ', 4: 'SETF', 5: 'CLRF', 6: 'NEGF', 7: 'MOVWF'}
BIT_OPS = {7: 'BTG', 8: 'BSF', 9: 'BCF', 10: 'BTFSS', 11: 'BTFSC'}
LIT_OPS = {0x08: 'SUBLW', 0x09: 'IORLW', 0x0A: 'XORLW', 0x0B: 'ANDLW', 0x0C: 'RETLW',
           0x0D: 'MULLW', 0x0E: 'MOVLW', 0x0F: 'ADDLW'}
BR = {0: 'BZ', 1: 'BNZ', 2: 'BC', 3: 'BNC', 4: 'BOV', 5: 'BNOV', 6: 'BN', 7: 'BNN'}
SIMPLE = {0x0000: 'NOP', 0x0003: 'SLEEP', 0x0004: 'CLRWDT', 0x0005: 'PUSH', 0x0006: 'POP',
          0x0007: 'DAW', 0x0008: 'TBLRD*', 0x0009: 'TBLRD*+', 0x000A: 'TBLRD*-', 0x000B: 'TBLRD+*',
          0x000C: 'TBLWT*', 0x000D: 'TBLWT*+', 0x000E: 'TBLWT*-', 0x000F: 'TBLWT+*',
          0x0010: 'RETFIE', 0x0011: 'RETFIE FAST', 0x0012: 'RETURN', 0x0013: 'RETURN FAST', 0x00FF: 'RESET'}

def dis(pc):
    op = w(pc)
    hi = op >> 8
    if op in SIMPLE:
        return SIMPLE[op], 2, None
    if (op & 0xFFF0) == 0x0100:
        return 'MOVLB 0x%X' % (op & 0xF), 2, None
    if hi in LIT_OPS:
        return '%s 0x%02X' % (LIT_OPS[hi], op & 0xFF), 2, None
    if (op & 0xFE00) == 0x0200:
        return 'MULWF %s' % fname(op & 0xFF, (op >> 8) & 1), 2, None
    top6 = op >> 10
    if top6 in BYTE_OPS and top6 != 0:
        d = (op >> 9) & 1; a = (op >> 8) & 1
        return '%s %s,%s' % (BYTE_OPS[top6], fname(op & 0xFF, a), 'f' if d else 'w'), 2, None
    if (op >> 12) == 0x6:
        sub = (op >> 9) & 7; a = (op >> 8) & 1
        return '%s %s' % (F_OPS[sub], fname(op & 0xFF, a)), 2, None
    if (op >> 12) in BIT_OPS:
        b = (op >> 9) & 7; a = (op >> 8) & 1
        return '%s %s,%d' % (BIT_OPS[op >> 12], fname(op & 0xFF, a), b), 2, None
    if (op >> 12) == 0xC:
        op2 = w(pc + 2)
        return 'MOVFF %s,%s' % (fname12(op & 0xFFF), fname12(op2 & 0xFFF)), 4, None
    if (op >> 11) == 0x1A:
        t = pc + 2 + 2 * sx(op & 0x7FF, 11)
        return 'BRA 0x%04X' % t, 2, ('j', t)
    if (op >> 11) == 0x1B:
        t = pc + 2 + 2 * sx(op & 0x7FF, 11)
        return 'RCALL 0x%04X' % t, 2, ('c', t)
    if (op >> 11) == 0x1C:
        t = pc + 2 + 2 * sx(op & 0xFF, 8)
        return '%s 0x%04X' % (BR[(op >> 8) & 7], t), 2, ('b', t)
    if (op & 0xFE00) == 0xEC00:
        op2 = w(pc + 2)
        t = ((op & 0xFF) | ((op2 & 0xFFF) << 8)) * 2
        return 'CALL 0x%04X%s' % (t, ',FAST' if op & 0x100 else ''), 4, ('c', t)
    if (op & 0xFF00) == 0xEE00 and (op & 0xC0) == 0:
        op2 = w(pc + 2)
        return 'LFSR %d,0x%03X' % ((op >> 4) & 3, ((op & 0xF) << 8) | (op2 & 0xFF)), 4, None
    if (op & 0xFF00) == 0xEF00:
        op2 = w(pc + 2)
        t = ((op & 0xFF) | ((op2 & 0xFFF) << 8)) * 2
        return 'GOTO 0x%04X' % t, 4, ('j', t)
    if (op >> 12) == 0xF:
        return 'NOP2 (0x%04X)' % op, 2, None
    return 'DW 0x%04X' % op, 2, None

out = []
refs = {}
pc = 0
lines = []
while pc < len(code):
    txt, n, r = dis(pc)
    raw = ' '.join('%02x' % b for b in code[pc:pc + n])
    lines.append((pc, raw, txt))
    if r:
        refs.setdefault(r[1], []).append((pc, r[0]))
    pc += n
with open(outf, 'w') as f:
    for pc, raw, txt in lines:
        if pc in refs:
            kinds = ''.join(sorted(set(k for _, k in refs[pc])))
            f.write('\n; ---- L_%04X  refs(%s): %s\n' % (pc, kinds, ' '.join('%04X' % s for s, _ in refs[pc][:12])))
        f.write('%04X: %-12s %s\n' % (pc, raw, txt))
print('done', len(lines))
