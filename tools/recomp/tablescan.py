#!/usr/bin/env python3
"""Remix code reached only through pointer tables or lui/addiu pairs: any address in the global Remix section that is stored as a data word (or
built in code), decodes as code up to a `jr $ra`/`j`, and has no entry. Run from RecompiledFuncs; writes "ADDR remix" to /tmp/tablemiss.txt.
Needs: pip install rabbitizer"""
import re, struct, os, sys
from rabbitizer import Instruction as I
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')
rom = open(R + '/ssb64asm.z64', 'rb').read(); inl = open('recomp_overlays.inl').read()
secs = [(int(m[4]), m[5], int(m[1], 16), int(m[2], 16), int(m[3], 16)) for m in re.finditer(r'\{ \.rom_addr = (0x[0-9A-F]+), \.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = section_(\d+)_(\w+)_funcs', inl)]
ents = {int(m[1]): {int(o, 16) for o in re.findall(r'\.offset = (0x[0-9A-F]+)', m[2])} for m in re.finditer(r'static FuncEntry section_(\d+)_\w+_funcs\[\] = \{(.*?)\n\};', inl, re.S)}
W = lambda ro, sz: struct.unpack('>%dI' % (sz // 4), rom[ro:ro + sz // 4 * 4])
idx, name, ro, ra, sz = [s for s in secs if s[3] == 0x80400000][0]
ws = W(ro, sz); E = ents[idx]; hi_ = ra + sz
cand = {}
def add(a, why):
    if ra <= a < hi_ and not a & 3 and (a - ra) not in E: cand.setdefault(a, set()).add(why)
def pairs(ws, tag):
    hi = {}
    for i, w in enumerate(ws):
        op = w >> 26; rs = (w >> 21) & 31; rt = (w >> 16) & 31; im = w & 0xFFFF
        if op == 15: hi[rt] = (im << 16, i)
        elif op in (9, 13) and rs in hi and i - hi[rs][1] < 24: add((hi[rs][0] + (im - 0x10000 if op == 9 and im & 0x8000 else im)) & 0xFFFFFFFF, tag)
for i, n, r, a, s in secs: pairs(W(r, s), 'pair')
for w in ws: add(w, 'word')
for i, n, r, a, s in secs:
    if a != ra:
        e = min([x[2] for x in secs if x[2] > r] or [r + s + 0x4000])      # code and all the data behind it, up to the next overlay
        for w in W(r, e - r): add(w, 'word')
OKFP = 0
def iscode(a):
    k = (a - ra) // 4; far = k; n = 0
    if ws[k] == 0:      # a few hooks start with nops: accept them when a frame set-up follows
        while k < len(ws) and ws[k] == 0 and k - far < 4: k += 1
        if k >= len(ws) or ws[k] >> 16 != 0x27BD or not ws[k] & 0x8000: return False
        far = k
    while n < 1500 and k < len(ws):
        w = ws[k]; ins = I(w); n += 1; op = w >> 26; m = ins.uniqueId.name
        if not ins.isValid() or 'INVALID' in m: return False
        if w and ins.isImplemented() is False: return False
        if op in (0x1A, 0x1B, 0x2C, 0x2D, 0x30, 0x34, 0x38, 0x3C, 0x2F, 0x10, 0x12, 0x13, 0x18, 0x19, 0x32, 0x36, 0x3A, 0x3E, 0x27, 0x16+0x100): return False      # never used by game code
        if op == 0x3F or op == 0x37:      # ld/sd are rare: only off $sp
            if (w >> 21) & 31 != 29: return False
        if op in (0x20, 0x21, 0x23, 0x24, 0x25, 0x28, 0x29, 0x2B, 0x31, 0x35, 0x39, 0x3D) and (w >> 21) & 31 == 0: return False   # access off $zero
        if op in (2, 3):
            t = 0x80000000 | (w & 0x3FFFFFF) << 2
            if not 0x80000400 <= t < hi_: return False
        if op in (1, 4, 5, 6, 7, 20, 21, 22, 23) or op == 17 and (w >> 21) & 31 == 8:
            o = w & 0xFFFF; t = k + 1 + (o - 0x10000 if o & 0x8000 else o)
            if t < 0 or t >= len(ws): return False
            far = max(far, t)
        if (w == 0x03E00008 or op == 2 or (w & 0xFC1FFFFF) == 8) and k >= far: return n >= 2
        k += 1
    return False
out = [a for a in sorted(cand) if iscode(a)]
open('/tmp/tablemiss.txt', 'w').write(''.join('%08X %s\n' % (a, name) for a in out))
print(len(cand), 'candidates,', len(out), 'decode as code')
