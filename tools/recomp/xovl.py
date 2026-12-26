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
# sections whose address range overlaps another one's are overlays; code in a fixed section (the global Remix code, main code) that calls
# into one of them by name is bound to ONE overlay's function at generation time, whatever is loaded.
ovl_secs = set()
names = list(sec_range)
for a in names:
    for b in names:
        if a != b and sec_range[a][0] < sec_range[b][0] + sec_range[b][1] and sec_range[b][0] < sec_range[a][0] + sec_range[a][1] and 0x80131000 <= sec_range[a][0] < 0x80390000: ovl_secs.add(a)
sec_by_idx = {int(re.match(r'section_(\d+)_', n).group(1)): n for n in names}
blk = re.compile(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{\n', re.M)
files = sorted(glob.glob(os.path.join(d, 'funcs_*.c')))
texts = {f: open(f).read() for f in files}
addr_of = {}
for s in texts.values():
    ms = list(blk.finditer(s))
    for m in ms:
        a = re.search(r'// 0x([0-9A-F]{8}):', s[m.end():m.end() + 4000])
        if a: addr_of[m.group(1)] = int(a.group(1), 16)
def target_addr(t):
    m_ = re.search(r'__at_([0-9A-F]{8})$', t)
    return int(m_.group(1), 16) if m_ else addr_of.get(t)
total = 0
call = re.compile(r'^(\s*)(\w+)\(rdram, ctx\);$', re.M)
for f, s in texts.items():
    ms = list(blk.finditer(s)); out = []; last = 0; ch = False
    for i, m in enumerate(ms):
        end = ms[i + 1].start() if i + 1 < len(ms) else len(s)
        body = s[m.end():end]
        secs = sec_of.get(m.group(1))
        if not secs:
            ms_ = re.match(r'static_(\d+)_[0-9A-F]{8}$', m.group(1))
            if ms_ and int(ms_.group(1)) in sec_by_idx: secs = {sec_by_idx[int(ms_.group(1))]}
        if secs and len(secs) == 1:
            sec = next(iter(secs)); rng = sec_range.get(sec)
            def conv(c):
                global total
                t = c.group(2)
                if sec not in ovl_secs:
                    # fixed-section caller -> overlay function
                    ts = sec_of.get(t)
                    ms2 = re.match(r'static_(\d+)_([0-9A-F]{8})$', t)
                    if ms2 and not ts: ts = {sec_by_idx.get(int(ms2.group(1)))}; a2 = int(ms2.group(2), 16)
                    elif ts and target_addr(t) is not None: a2 = target_addr(t)
                    else: return c.group(0)
                    if ts and all(x in ovl_secs for x in ts):
                        total += 1
                        return '%sLOOKUP_FUNC(0x%08X)(rdram, ctx);' % (c.group(1), a2)
                    return c.group(0)
                ms_ = re.match(r'static_(\d+)_([0-9A-F]{8})$', t)
                if ms_ and t not in sec_of:
                    # file-local statics are not listed in the section tables; static_K belongs to section index K
                    if int(ms_.group(1)) == int(re.match(r'section_(\d+)_', sec).group(1)): return c.group(0)
                    a = int(ms_.group(2), 16)
                elif t not in sec_of or sec in sec_of[t] or t not in addr_of: return c.group(0)
                else: a = target_addr(t)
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
