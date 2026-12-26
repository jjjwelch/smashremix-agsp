#!/usr/bin/env python3
"""Functions reached only through pointers (GObj callbacks...): addresses built with lui/addiu or stored as data words that point at a function
start (the instruction after `jr $ra` + delay slot, nops skipped) inside an overlay but have no entry in recomp_overlays.inl.
Run from RecompiledFuncs; writes "ADDR ovl" lines (midforce format) to /tmp/ptrmiss.txt."""
import re, struct, os
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')
rom = open(R + '/ssb64asm.z64', 'rb').read(); inl = open('recomp_overlays.inl').read()
secs = []; ents = {}
for m in re.finditer(r'\{ \.rom_addr = (0x[0-9A-F]+), \.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = section_(\d+)_(\w+)_funcs', inl):
    secs.append((int(m[4]), m[5], int(m[1], 16), int(m[2], 16), int(m[3], 16)))
for m in re.finditer(r'static FuncEntry section_(\d+)_\w+_funcs\[\] = \{(.*?)\n\};', inl, re.S):
    ents[int(m[1])] = {int(o, 16) for o in re.findall(r'\.offset = (0x[0-9A-F]+)', m[2])}
def words(ro, sz): return struct.unpack('>%dI' % (sz // 4), rom[ro:ro + sz // 4 * 4])
def refs(ws):
    r = set(); hi = {}
    for i, w in enumerate(ws):
        op = w >> 26; rs = (w >> 21) & 31; rt = (w >> 16) & 31; im = w & 0xFFFF
        if op == 15: hi[rt] = (im << 16, i)
        elif op in (9, 13) and rs in hi and i - hi[rs][1] < 24:
            r.add((hi[rs][0] + (im - 0x10000 if op == 9 and im & 0x8000 else im)) & 0xFFFFFFFF)
        elif op == 3: r.add(0x80000000 | (w & 0x3FFFFFF) << 2)      # jal
        if 0x80131B00 <= w < 0x80400000 and not w & 3: r.add(w)
    return r
glob = set()
for i, n, ro, ra, sz in secs:
    if ra >= 0x80400000: glob |= refs(words(ro, sz))
nxt = sorted({s[2] for s in secs}) + [len(rom)]
out = []
for i, n, ro, ra, sz in secs:
    if ra >= 0x80400000 or n in ('main', 'entry'): continue      # main: libultra, replaced by the runtime
    ws = words(ro, sz); st = set()
    for k, w in enumerate(ws):
        if w == 0x03E00008 or (w >> 26 == 2 and (w & 0x3FFFFFF) >= 0x100000):      # `jr $ra`, or a hook jump put in its place
            j = k + 2; st.add(j)
            while j < len(ws) and ws[j] == 0: j += 1
            st.add(j)
    end = min(x for x in nxt if x > ro) if ra < 0x80400000 and ro + sz + 0x40000 > min(x for x in nxt if x > ro) else ro + sz + 0x8000      # code plus the data that follows it
    local = refs(words(ro, end - ro))
    for j in sorted(st):
        a = ra + j * 4
        if j < len(ws) and ws[j] and j * 4 not in ents.get(i, ()) and (a in local or a in glob): out.append('%08X %s' % (a, n)); print(out[-1], 'own overlay' if a in local else 'only named by global code')
open('/tmp/ptrmiss.txt', 'w').write('\n'.join(out) + '\n'); print(len(out))
