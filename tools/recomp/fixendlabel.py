#!/usr/bin/env python3
"""A vanilla chunk whose last instruction is a branch target (`L_X:` then only a nop/comments before the closing brace) falls off the end of the C
function without continuing at X+4 (the next chunk). Continue there, if X+4 starts a chunk."""
import glob, os, re, sys
d = sys.argv[1]
inl = open(os.path.join(d, 'recomp_overlays.inl')).read()
pat = re.compile(r'\n(L_([0-9A-F]+)):[ \t]*\n((?:[ \t]*(?://[^\n]*)?\n)*);\}')
n = 0
for f in sorted(glob.glob(os.path.join(d, 'funcs_*.c'))):
    s = open(f).read()
    def rep(m):
        global n
        i = s.rfind('RECOMP_FUNC void ', 0, m.start()); name = s[i + 17:s.index('(', i)]
        if not name.startswith('func_'): return m.group(0)
        nxt = int(m.group(2), 16) + 4
        if not re.search(r'\.func = func_\w*_s%08X,' % nxt, inl) and not re.search(r'\.func = func_%08X,' % nxt, inl): return m.group(0)
        n += 1
        return '\n%s:\n%s    LOOKUP_FUNC(0x%08X)(rdram, ctx);\n    return;\n;}' % (m.group(1), m.group(3), nxt)
    s2 = pat.sub(rep, s)
    if s2 != s: open(f, 'w').write(s2)
print('fixendlabel: %d chunk ends continued' % n)
