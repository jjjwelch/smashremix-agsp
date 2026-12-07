#!/usr/bin/env python3
"""Debug aid: in a generated file, wrap every direct call inside functions matching a regex and
report calls that return with a different sp. usage: debug_sp.py FILE FUNC_REGEX"""
import re, sys
f, rx = sys.argv[1], re.compile(sys.argv[2])
L = open(f).read().split('\n'); out = []; cur = None
for l in L:
    m = re.match(r'RECOMP_FUNC void (\w+)\(', l)
    if m: cur = m.group(1) if rx.match(m.group(1)) else None
    c = re.match(r'^\s+([A-Za-z_0-9]+|LOOKUP_FUNC\([^)]*\))\(rdram, ctx\);$', l)
    if cur and c:
        out.append('    {unsigned sp0=(unsigned)ctx->r29, v0_=(unsigned)ctx->r2;')
        out.append(l)
        out.append('    if ((unsigned)ctx->r29!=sp0 && (unsigned)ctx->r29-sp0!=0x70) {static int q; if(q++<6) dprintf(2,"SPDELTA in %s call %s %%08x -> %%08x v0=%%08x\\n",sp0,(unsigned)ctx->r29,v0_);}}' % (cur, c.group(1).replace('"','')))
    else: out.append(l)
s = '\n'.join(out)
if '#define _GNU_SOURCE' not in s[:40]: s = '#define _GNU_SOURCE\n#include <stdio.h>\n' + s
open(f, 'w').write(s)
