#!/usr/bin/env python3
"""Every constant LOOKUP_FUNC(0x...) target must be an entry of a section that holds the address. Lists the ones that are an entry nowhere
("MISS": certain crash) and, for overlay addresses, writes candidates for every overlay whose own code (or the hooks it calls, followed through
tail calls and calls between global functions) names the address. Run from RecompiledFuncs; writes "ADDR ovl" to /tmp/lookupmiss.txt."""
import collections, glob, re
inl = open('recomp_overlays.inl').read()
secs = {}
for m in re.finditer(r'\{ \.rom_addr = (0x[0-9A-F]+), \.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = section_(\d+)_(\w+)_funcs', inl):
    secs[int(m[4])] = dict(name=m[5], ram=int(m[2], 16), size=int(m[3], 16), ents=set(), fn=[])
for m in re.finditer(r'static FuncEntry section_(\d+)_\w+_funcs\[\] = \{(.*?)\n\};', inl, re.S):
    s = secs.get(int(m[1]))
    if s:
        for f, o in re.findall(r'\.func = (\w+), \.offset = (0x[0-9A-F]+)', m[2]): s['ents'].add(s['ram'] + int(o, 16)); s['fn'].append(f)
body = {}
for f in glob.glob('funcs_*.c'):
    for m in re.finditer(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{(.*?)^;\}', open(f).read(), re.S | re.M): body[m[1]] = m[2]
con = {n: {int(a, 16) for a in re.findall(r'LOOKUP_FUNC\(0x([0-9A-F]{8})\)', b)} for n, b in body.items()}
G = set(secs[max(secs, key=lambda k: secs[k]['ram'] if secs[k]['name'] == 'remix' else 0)]['fn'])
calls = {n: {c for c in re.findall(r'(\w+)\(rdram, ctx\);', body[n]) if c in G} for n in body}
out = set()
allc = collections.defaultdict(set)
for n, cs in con.items():
    for c in cs: allc[c].add(n)
for c, ns in sorted(allc.items()):
    hold = [s for s in secs.values() if s['ram'] <= c < s['ram'] + s['size']]
    if hold and not any(c in s['ents'] for s in hold):
        print('MISS %08X' % c, [s['name'] for s in hold][:6], sorted(ns)[:3])
        if len(hold) == 1: out.add((c, hold[0]['name']))
# direct: a non-global section's own functions
for s in secs.values():
    if s['name'] == 'remix': continue
    reach = set(); st = [f for f in s['fn'] if f in body]
    own = set(st); direct = set()
    for f in own: direct |= con[f]
    first = set()
    for f in own: first |= calls[f]
    seen = set(first); st = list(first)
    while st:
        x = st.pop()
        for y in calls.get(x, ()):
            if y not in seen: seen.add(y); st.append(y)
    named = direct | {c for x in seen for c in con.get(x, ())}
    for c in sorted(named):
        if s['ram'] <= c < s['ram'] + s['size'] and c not in s['ents']:
            out.add((c, s['name']))
open('/tmp/lookupmiss.txt', 'w').write(''.join('%08X %s\n' % x for x in sorted(out)))
print(len(out), 'candidates')
