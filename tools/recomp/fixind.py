#!/usr/bin/env python3
"""jalr call sites (LOOKUP_FUNC(reg)(rdram, ctx); followed by goto after_N) become CALL_IND(reg): verifies/repairs $sp on return."""
import glob, os, re, sys
d = sys.argv[1]; n = 0
pat = re.compile(r'LOOKUP_FUNC\((ctx->r\d+)\)\(rdram, ctx\);(\n\s*goto after_\d+;)')
for f in glob.glob(os.path.join(d, 'funcs_*.c')):
    s = open(f).read()
    s2, k = pat.subn(lambda m: 'CALL_IND(%s);%s' % (m.group(1), m.group(2)), s)
    if k: open(f, 'w').write(s2); n += k
print('fixind: %d indirect calls wrapped' % n)
