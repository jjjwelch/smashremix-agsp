#!/usr/bin/env python3
"""The recompiler lowers `j L_<mid-function label>` out of a function to LOOKUP_FUNC(<start of the function that
contains the label>), which re-runs that function from its first instruction. Remix hooks return into vanilla
code this way. Use the label address from the preceding disassembly comment instead (the chunk for that
address is registered via extra.txt). usage: fixjtarget.py GENDIR"""
import re, sys, glob
J = re.compile(r'// 0x[0-9A-F]{8}:\s+j\s+L_([0-9A-F]{8})\n(?:\s*//[^\n]*\n)*\s*\n?(\s*)LOOKUP_FUNC\(0x([0-9A-F]{8})\)')
# only retarget labels verified in use; retargeting all 31 sites made the title never advance under qemu (not yet understood)
ALLOW = {'8013DC58'}
n = 0
for f in sorted(glob.glob(sys.argv[1] + '/funcs_*.c')):
    s = open(f).read()
    def sub(m):
        global n
        if m.group(1) == m.group(3) or m.group(1) not in ALLOW: return m.group(0)
        n += 1
        print('fixj %s %s -> %s' % (f.split('/')[-1], m.group(3), m.group(1)))
        return m.group(0)[:m.start(3) - m.start(0)] + m.group(1) + ')' + m.group(0)[m.end(3) - m.start(0) + 1:]
    t = J.sub(sub, s)
    if t != s: open(f, 'w').write(t)
print("fixjtarget: %d lookups retargeted" % n)
