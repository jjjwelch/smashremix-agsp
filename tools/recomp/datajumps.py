#!/usr/bin/env python3
"""Remix routines that are only reached through data tables (nobody calls them by name) and then jump into overlay code: lookupaudit cannot
tell which overlay they belong to. Lists their targets that are not an entry of every overlay holding the address. Run from RecompiledFuncs."""
import collections, glob, re
inl = open('recomp_overlays.inl').read(); secs = {}
for m in re.finditer(r'\{ \.rom_addr = (0x[0-9A-F]+), \.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = section_(\d+)_(\w+)_funcs', inl):
    secs[int(m[4])] = dict(name=m[5], ram=int(m[2], 16), size=int(m[3], 16), ents=set())
for m in re.finditer(r'static FuncEntry section_(\d+)_\w+_funcs\[\] = \{(.*?)\n\};', inl, re.S):
    if int(m[1]) in secs:
        s = secs[int(m[1])]
        for o in re.findall(r'\.offset = (0x[0-9A-F]+)', m[2]): s['ents'].add(s['ram'] + int(o, 16))
body = {}; called = set()
for f in glob.glob('funcs_*.c'):
    for m in re.finditer(r'^RECOMP_FUNC void (\w+)\([^)]*\) \{(.*?)^;\}', open(f).read(), re.S | re.M):
        body[m[1]] = m[2]; called |= {c for c in re.findall(r'(\w+)\(rdram, ctx\);', m[2]) if c != m[1]}
t = collections.defaultdict(list)
for n, b in body.items():
    a = re.search(r'// 0x([0-9A-F]{8}):', b)
    if n in called or not a or int(a[1], 16) < 0x80400000: continue
    for c in set(re.findall(r'LOOKUP_FUNC\(0x([0-9A-F]{8})\)', b)): t[int(c, 16)].append(n)
for c, ns in sorted(t.items()):
    hold = [s for s in secs.values() if s['ram'] <= c < s['ram'] + s['size']]
    miss = [s['name'] for s in hold if c not in s['ents']]
    if hold and miss: print('%08X entry in %s, not in %d others; %d users: %s' % (c, [s['name'] for s in hold if c in s['ents']], len(miss), len(ns), sorted(ns)[:4]))
