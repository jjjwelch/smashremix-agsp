#!/usr/bin/env python3
"""switch tables: a `jr $rN` that N64Recomp could not turn into a C switch (the function was split by a hook) becomes LOOKUP_FUNC(ctx->rN), so every
case label must be an entry. Reads the tables from the ROM. Run from RecompiledFuncs; writes "ADDR ovl" of missing labels to /tmp/jtmiss.txt."""
import glob, os, re, struct
R = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../..')
rom = open(R + '/ssb64asm.z64', 'rb').read(); inl = open('recomp_overlays.inl').read()
secs = [(int(m[4]), m[5], int(m[1], 16), int(m[2], 16), int(m[3], 16)) for m in re.finditer(r'\{ \.rom_addr = (0x[0-9A-F]+), \.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = section_(\d+)_(\w+)_funcs', inl)]
ents = {}; f2s = {}
for m in re.finditer(r'static FuncEntry section_(\d+)_\w+_funcs\[\] = \{(.*?)\n\};', inl, re.S):
    ents[int(m[1])] = {int(o, 16) for o in re.findall(r'\.offset = (0x[0-9A-F]+)', m[2])}
    for f in re.findall(r'\.func = (\w+),', m[2]): f2s[f] = int(m[1])
S = {s[0]: s for s in secs}
W = lambda o: struct.unpack_from('>I', rom, o)[0]
sites = {}
for f in glob.glob('funcs_*.c'):
    t = open(f).read()
    for m in re.finditer(r'^RECOMP_FUNC void (\w+)\(.*?^;\}', t, re.S | re.M):
        b = m[0]
        if 'LOOKUP_FUNC((int32_t)ctx->r' not in b and 'LOOKUP_FUNC(ctx->r' not in b: continue
        labels = {int(x, 16) for x in re.findall(r'^L_([0-9A-F]{8}):', b, re.M)}
        last = None
        for l in b.split('\n'):
            j = re.search(r'// 0x([0-9A-F]{8}): jr\s+\$(\w+)', l)
            if j: last = int(j[1], 16) if j[2] != 'ra' else None
            elif last and re.search(r'LOOKUP_FUNC\((?:\(int32_t\))?ctx->r\d+\)', l) and '0x' not in l:
                sites.setdefault((f2s.get(m[1], -1), last), set()).update(labels); last = None
out = set(); un = []
for si, p in sorted(sites):
    if si not in S: un.append((si, p)); continue
    _, n, ro, ra, sz = S[si]; o = ro + p - ra; rn = (W(o) >> 21) & 31; tab = None; cnt = None; reg = None
    for k in range(1, 20):
        w = W(o - 4 * k); op = w >> 26; rs, rt, im = (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if reg is None and op == 0x23 and rt == rn: reg = rs; lo = im - 0x10000 if im & 0x8000 else im
        elif reg is not None and tab is None and op == 15: tab = (im << 16) + lo
        elif reg is not None and tab is None and op in (9, 13) and rs == rt: lo += im - 0x10000 if op == 9 and im & 0x8000 else im
        if op in (10, 11) and cnt is None and reg is not None: cnt = im
    if tab is None: un.append((n, p)); continue
    h = S[si] if tab < 0x80400000 or ra >= 0x80400000 else next(s for s in secs if s[3] == 0x80400000)      # hooks bring their own tables
    to = h[2] + tab - h[3]
    c = cnt if cnt and cnt < 400 else 400
    for k in range(c):
        t = W(to + 4 * k) if 0 <= to + 4 * k < len(rom) - 4 else 0
        if not (ra <= t < ra + sz) or t & 3 or (cnt is None and abs(t - p) > 0x4000):
            if h[0] != si and k < 60: continue
            break
        if t - ra not in ents[si] and t not in sites[(si, p)]: out.add((t, n))
print(len(sites), 'table jumps,', len(out), 'labels missing; not understood:', ['%s:%08X' % x if isinstance(x[0], str) else x for x in un][:30])
open('/tmp/jtmiss.txt', 'w').write(''.join('%08X %s\n' % x for x in sorted(out)))
