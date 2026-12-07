#!/usr/bin/env python3
"""Read N64Recomp's e.txt: jumps/calls into Remix-block addresses that no function covers become function starts (extra.txt)."""
import re, sys
work = sys.argv[1]
try: extra = {int(x.split()[0], 16) for x in open(f'{work}/extra.txt') if x.strip()}
except FileNotFoundError: extra = set()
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
open(f'{work}/extra.txt', 'w').write(''.join('%X\n' % x for x in sorted(extra)))
print('extra', len(extra))
