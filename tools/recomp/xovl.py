#!/usr/bin/env python3
"""Overlays share RAM. The recompiler resolves a direct call (jal) inside an overlay by vram to ONE function name; when another
overlay owns a function at that vram (and this one only has a chunk there), the call goes to the wrong overlay's code.
Turn such cross-overlay direct calls into LOOKUP_FUNC(vram) so they go to whatever overlay's function is loaded."""
import glob, os, re, sys
d = sys.argv[1]
inl = open(os.path.join(d, 'recomp_overlays.inl')).read()
sec_of = {}      # function name -> set of section ids
sec_range = {}   # section id -> (ram, size)
cur = None
for l in inl.split('\n'):
    m = re.match(r'static FuncEntry (section_\d+_\w+)_funcs\[\]', l)
    if m: cur = m.group(1); continue
    if cur:
        m = re.search(r'\.func = (\w+),', l)
        if m: sec_of.setdefault(m.group(1), set()).add(cur); continue
        if l.startswith('};'): cur = None
for m in re.finditer(r'\.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = (section_\d+_\w+)_funcs', inl):
    sec_range[m.group(3)] = (int(m.group(1), 16), int(m.group(2), 16))
blk = re.compile(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\* ctx\) \{\n', re.M)
files = sorted(glob.glob(os.path.join(d, 'funcs_*.c')))
texts = {f: open(f).read() for f in files}
addr_of = {}
for s in texts.values():
    ms = list(blk.finditer(s))
    for m in ms:
        a = re.search(r'// 0x([0-9A-F]{8}):', s[m.end():m.end() + 4000])
        if a: addr_of[m.group(1)] = int(a.group(1), 16)
total = 0
call = re.compile(r'^(\s*)(\w+)\(rdram, ctx\);$', re.M)
for f, s in texts.items():
    ms = list(blk.finditer(s)); out = []; last = 0; ch = False
    for i, m in enumerate(ms):
        end = ms[i + 1].start() if i + 1 < len(ms) else len(s)
        body = s[m.end():end]
        secs = sec_of.get(m.group(1))
        if secs and len(secs) == 1:
            sec = next(iter(secs)); rng = sec_range.get(sec)
            def conv(c):
                global total
                t = c.group(2)
                if t not in sec_of or sec in sec_of[t] or t not in addr_of: return c.group(0)
                a = addr_of[t]
                if rng and rng[0] <= a < rng[0] + rng[1]:
                    total += 1
                    return '%sLOOKUP_FUNC(0x%08X)(rdram, ctx);' % (c.group(1), a)
                return c.group(0)
            nb = call.sub(conv, body)
            if nb != body: ch = True; body = nb
        out.append(s[last:m.end()]); out.append(body); last = end
    if ch:
        out.append(s[last:]); open(f, 'w').write(''.join(out))
print('cross-overlay direct calls converted:', total)
