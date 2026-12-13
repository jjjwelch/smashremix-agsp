#!/usr/bin/env python3
"""SSB64 runs a small code blob (file 0xC8, an anti-piracy check) that it DMAs to the heap and calls with jalr; it cannot be recompiled
(its load address is a heap address). Make the call report 'check passed' (v0 = 1) so the game takes its normal path."""
import glob, os, re, sys
d = sys.argv[1]; n = 0
pat = re.compile(r'(// 0x[0-9A-F]{8}:\s+jalr\s+\$s0\n(?:[^\n]*\n)*?\s*)LOOKUP_FUNC\(ctx->r16\)\(rdram, ctx\);')
for f in glob.glob(os.path.join(d, 'funcs_*.c')):
    s = open(f).read()
    if 'osInvalICache_recomp' not in s: continue
    out = []; last = 0
    for m in re.finditer(r'osInvalICache_recomp\(rdram, ctx\);\n\s*goto after_\d+;\n(?:[^\n]*\n){0,3}?\s*after_\d+:\n\s*// 0x[0-9A-F]{8}: jalr\s+\$s0\n(?:[^\n]*\n){0,2}?\s*ctx->r4 = [^\n]*\n\s*LOOKUP_FUNC\(ctx->r16\)\(rdram, ctx\);', s):
        seg = m.group(0)
        seg2 = seg.replace('LOOKUP_FUNC(ctx->r16)(rdram, ctx);', 'ctx->r2 = 1; /* anti-piracy blob skipped */')
        out.append(s[last:m.start()]); out.append(seg2); last = m.end(); n += 1
    if out:
        out.append(s[last:]); open(f, 'w').write(''.join(out))
print('patchanti: %d blob calls skipped' % n)
