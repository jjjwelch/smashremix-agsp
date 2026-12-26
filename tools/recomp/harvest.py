#!/usr/bin/env python3
"""Read N64Recomp's e.txt: jumps/calls into Remix-block addresses that no function covers become function starts (extra.txt)."""
import re, sys
work = sys.argv[1]
try: old = [x.strip() for x in open(f'{work}/extra.txt') if x.strip()]; extra = {int(x.split()[0], 16) for x in old if len(x.split()) == 1}; scoped = [x for x in old if len(x.split()) > 1]
except FileNotFoundError: extra = set(); scoped = []
txt = open(f'{work}/e.txt').read()
for m in re.finditer(r'Unhandled branch in \S+ at 0x[0-9A-F]+ to (0x[0-9A-F]+)', txt):
    t = int(m.group(1), 16)
    if 0x80400000 <= t < 0x805A0000: extra.add(t)
for m in re.finditer(r'branching outside of the function \(to (0x[0-9A-F]+)\)', txt):
    t = int(m.group(1), 16)
    if 0x80400000 <= t < 0x805A0000: extra.add(t)
for m in re.finditer(r'for jal target: (0x[0-9A-F]+)', txt):
    t = int(m.group(1), 16)
    if 0x80400000 <= t < 0x805A0000: extra.add(t)
open(f'{work}/extra.txt', 'w').write(''.join('%X\n' % x for x in sorted(extra)) + ''.join(x + '\n' for x in scoped))
print('extra', len(extra))

# --- Remix hooks that return into the middle of an overlay function.
# Remix patches `jal 0x804...` into overlay code and its code comes back with `j <address after the hook>`, which is inside
# a function of that overlay. Overlays share addresses, so the new function start is scoped to the overlays that carry hooks.
import glob, os
toml = open(f'{work}/symbols.toml').read()
secs = []      # (name, vram, size, [(fname, vram, size)])
for m in re.finditer(r'\[\[section\]\]\s*name = "([^"]+)"\s*rom = 0x[0-9A-Fa-f]+\s*vram = (0x[0-9A-Fa-f]+)\s*size = (0x[0-9A-Fa-f]+)\s*functions = \[(.*?)\n\]', toml, re.S):
    fs = [(f.group(1), int(f.group(2), 16), int(f.group(3), 16)) for f in re.finditer(r'\{ name = "([^"]+)", vram = (0x[0-9A-Fa-f]+), size = (0x[0-9A-Fa-f]+) \}', m.group(4))]
    secs.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), fs))
sec_of = {f[0]: s for s in secs for f in s[3]}
blk = re.compile(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{\n', re.M)
hook_funcs = {}
hook_sections = {}      # Remix function start -> overlay sections whose code calls/jumps to it
remix_j = {}            # Remix function name -> `j` targets into overlay addresses
addr_name = {}
for fn in glob.glob(f'{work}/RecompiledFuncs/funcs_*.c'):
    s = open(fn).read(); ms = list(blk.finditer(s))
    for i, m in enumerate(ms):
        body = s[m.end():ms[i + 1].start() if i + 1 < len(ms) else len(s)]
        fa = re.search(r'// 0x([0-9A-F]{8}):', body)
        if fa: addr_name[int(fa.group(1), 16)] = m.group(1)
        for c in re.finditer(r'// 0x([0-9A-F]{8}): (j|jal) +(?:0x|L_)([0-9A-F]{8})', body):
            a, t = int(c.group(1), 16), int(c.group(3), 16)
            if 0x80000400 <= a < 0x80400000 and t >= 0x80400000 and m.group(1) in sec_of:
                hook_sections.setdefault(t, set()).add(sec_of[m.group(1)][0]); hook_funcs.setdefault(t, set()).add((sec_of[m.group(1)][0], m.group(1)))
            if a >= 0x80400000 and 0x80000400 <= t < 0x80400000:
                remix_j.setdefault(m.group(1), set()).add(t)
new_extra = []
by_name = {s[0]: s for s in secs}
for faddr, snames in hook_sections.items():
    fname = addr_name.get(faddr)
    for t in sorted(remix_j.get(fname, ())):
        if t < 0x80000400: continue
        for sn in snames:
            sec = by_name[sn]
            if sec[1] <= t < sec[1] + sec[2] and t not in {f[1] for f in sec[3]}: new_extra.append('%X %s' % (t, sn))
hooked = {x for v in hook_sections.values() for x in v}
new = new_extra
cur = set(open(f'{work}/extra.txt').read().split('\n'))
add = [x for x in new if x not in cur]
if add:
    open(f'{work}/extra.txt', 'a').write(''.join(x + '\n' for x in add))
print('hooked overlays', len(hooked), 'scoped splits added', len(add))

# --- functions N64Recomp could not analyze: undo the splits in and around them (a split can cut a branch from its target)
errs = re.findall(r'Error recompiling (\S+)', open(f'{work}/e.txt').read())
ns = set(l.strip() for l in open(f'{work}/nosplit.txt') if l.strip()) if os.path.exists(f'{work}/nosplit.txt') else set()   # 'ADDR' (everywhere) or 'ADDR SECTION'
n0 = len(ns)
fv = {f[0]: (f[1], f[2]) for s in secs for f in s[3]}
scoped_addrs = [(int(l.split()[0], 16), l.split()[1]) for l in open(f'{work}/extra.txt') if len(l.split()) > 1]
for e in errs:
    for m in re.finditer(r'_s([0-9A-F]{8})', e): ns.add(m.group(1))
    base = re.sub(r'(_s[0-9A-F]{8})+$|__at_[0-9A-F]{8}$', '', e)
    for nm in (e, base):
        if nm in fv:
            a, z = fv[nm]
            for t, tsec in scoped_addrs:
                if a - 0x200 <= t < a + z + 0x200 and sec_of.get(nm, (None,))[0] == tsec: ns.add('%X %s' % (t, tsec))
if len(ns) != n0: open(f'{work}/nosplit.txt', 'w').write(''.join(x + '\n' for x in sorted(ns)))
print('nosplit', len(ns))

# --- hook returns: a Remix function that jumps back into the function holding its hook site ends that function for it.
# The recompiled call returns to the hook site, which must then return too: record (Remix function, target) pairs.
def base(n): return re.sub(r'(_s[0-9A-F]{8})+|__at_[0-9A-F]{8}', '', n)
pairs = set()
for faddr, hf in hook_funcs.items():
    fname = addr_name.get(faddr)
    for t in remix_j.get(fname, ()):
        for sn, gname in hf:
            sec = by_name[sn]
            for f in sec[3]:
                if f[1] <= t < f[1] + f[2] and base(f[0]) == base(gname): pairs.add((fname, t))
open(f'{work}/hooktail.txt', 'w').write(''.join('%s %X\n' % p for p in sorted(pairs)))
print('hook tails', len(pairs))

# --- jump tables with entries in Remix code (see postfix.sh): those entries must be function starts
rompath = re.search(r'rom_file_path = "([^"]+)"', open(f'{work}/us.toml').read()).group(1)
rom = open(rompath, 'rb').read()
jt = set()
for fn in glob.glob(f'{work}/RecompiledFuncs/funcs_*.c'):
    for m in re.finditer(r'switch_error\(__func__, 0x[0-9A-F]+, 0x([0-9A-F]+)\)', open(fn).read()): jt.add(int(m.group(1), 16))
extra_now = {int(x.split()[0], 16) for x in open(f'{work}/extra.txt') if x.strip() and len(x.split()) == 1}
added = []
for j in sorted(jt):
    if not (0x80000400 <= j < 0x800D6490): continue
    o = 0x1000 + j - 0x80000400
    k = 0
    while o + 4 * k + 4 <= len(rom):
        v = int.from_bytes(rom[o + 4 * k:o + 4 * k + 4], 'big')
        if not (0x80000400 <= v < 0x80600000): break
        if v >= 0x80400000 and v not in extra_now: added.append(v); extra_now.add(v)
        k += 1
        if k > 64: break
if added: open(f'{work}/extra.txt', 'a').write(''.join('%X\n' % x for x in added))
print('jump-table targets in Remix code added', len(added))
