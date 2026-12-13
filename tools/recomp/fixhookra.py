#!/usr/bin/env python3
"""Hooks that end with `jr $ra` after pointing $ra into the vanilla function they replaced (so the vanilla tail runs next): recompiled code
just C-returns and skips that tail (hit effect, frame pop). Continue at $ra when it holds one of the planted return points."""
import glob, os, re, sys
d = sys.argv[1]
HOOKS = {'Fireball': [0x801686D4, 0x801686E4]}
n = 0
for f in glob.glob(os.path.join(d, 'funcs_*.c')):
    s = open(f).read(); changed = False
    for name, addrs in HOOKS.items():
        k = s.find('RECOMP_FUNC void %s(' % name)
        if k < 0: continue
        e = s.index('\n;}', k)
        body = s[k:e]
        cond = ' || '.join('(uint32_t)ctx->r31 == 0x%08Xu' % a for a in addrs)
        nb = re.sub(r'\n(\s*)return;', lambda m: '\n%sif (%s) { LOOKUP_FUNC((int32_t)ctx->r31)(rdram, ctx); }\n%sreturn;' % (m.group(1), cond, m.group(1)), body)
        n += nb.count('LOOKUP_FUNC((int32_t)ctx->r31)') - body.count('LOOKUP_FUNC((int32_t)ctx->r31)')
        s = s[:k] + nb + s[e:]; changed = True
    if changed: open(f, 'w').write(s)
print('fixhookra: %d returns patched' % n)
