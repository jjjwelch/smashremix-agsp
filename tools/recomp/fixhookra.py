#!/usr/bin/env python3
"""Hooks that load a code address into $ra (`lui $ra; ori $ra`) and then `jr $ra` / `jr $rN`: execution continues at that address, not at the call
site. Recompiled code just C-returns, skipping the rest of the vanilla function (Fireball: hit effect + frame pop; tag team, training, results...).
Remember the planted address in the C function and continue there when it returns with it still in $ra."""
import glob, os, re, sys
d = sys.argv[1]
plant = re.compile(r'(ctx->r31 = S32\(0[xX]([0-9A-F]+) << 16\);\n(?:\s*(?://[^\n]*)?\n)*[ \t]*ctx->r31 = ctx->r31 \| 0[xX]([0-9A-F]+);)')
SELF = {0x804EA5E0}      # `lui/ori $ra, next; jr $at`: a call written by hand. Other self addresses belong to jal's that return there anyway.
n = 0; log = []
for f in glob.glob(os.path.join(d, 'funcs_*.c')):
    s = open(f).read()
    if 'ctx->r31 | 0' not in s: continue
    def fn(m):
        global n
        name, b = m[1], m[0]
        if 'ra_pl' in b: return b
        def pl(p):
            a = int(p[2], 16) << 16 | int(p[3], 16)
            return p[1] + (' ra_pl = 0x%08Xu;' % a if a < 0x80400000 or a in SELF else '')
        nb = plant.sub(pl, b)
        if nb == b: return b
        k = [0]
        def ret(r):
            k[0] += 1
            ind, call = r[1], r[2]
            if call and '(' in call and 'remix_hook_tail' not in call:      # tail jump: the callee returns to the planted address
                return '%s{ int go_ = ra_pl && (uint32_t)ctx->r31 == ra_pl; %s if (go_) LOOKUP_FUNC((int32_t)ra_pl)(rdram, ctx); }\n%sreturn;' % (ind, call.strip(), ind)
            return '%sif (ra_pl && (uint32_t)ctx->r31 == ra_pl) { LOOKUP_FUNC((int32_t)ra_pl)(rdram, ctx); }\n%sreturn;' % (ind, ind)
        nb = re.sub(r'(?m)^([ \t]*)(LOOKUP_FUNC\(ctx->r\d+\)\(rdram, ctx\);)\s*\n\s*return;', ret, nb)
        nb = re.sub(r'(?m)(\w+(?:\([^()\n]*\))?\(rdram, ctx\);[^\n]*\n(?:\s*\n)*)?^([ \t]*)()return;', lambda r: r[0] if r[1] or 'go_' in nb[max(0, r.start() - 200):r.start()].split('\n')[-2:][0] else ret(re.match(r'([ \t]*)()', r[2])), nb)
        # a jump to another piece of the same hook, whose `jr $ra` then goes to the planted address
        nb = re.sub(r'(?m)^([ \t]*)([A-Za-z]\w*\(rdram, ctx\);)([^\n]*\n(?:\s*\n)*)([ \t]*)return;', lambda r: '%s%s%s%sif (ra_pl && (uint32_t)ctx->r31 == ra_pl) { LOOKUP_FUNC((int32_t)ra_pl)(rdram, ctx); }\n%sreturn;' % (r[1], r[2], r[3], r[4], r[4]), nb)
        nb = nb.replace('{\n', '{\n    uint32_t ra_pl = 0;\n', 1)
        tails = re.findall(r'(\w+)(?:\([^()\n]*\))?\(rdram, ctx\);\s*\n\s*return;', b)
        n += 1; log.append('%s: %s, %d returns, leaves through %s' % (name, sorted(set(re.findall(r'ra_pl = (0x\w+)u', nb))), k[0], sorted(set(tails)))); return nb
    s2 = re.sub(r'^RECOMP_FUNC void (\w+)\(.*?^;\}', fn, s, flags=re.S | re.M)
    if s2 != s: open(f, 'w').write(s2)
print('fixhookra: %d hooks with a planted return address' % n); print('\n'.join(log))
