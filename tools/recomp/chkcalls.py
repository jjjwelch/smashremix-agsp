#!/usr/bin/env python3
"""Debug build only (run on a COPY of RecompiledFuncs): check $sp and $s0-$s7/$fp after every jal/jalr and log callee + caller once per pair
("CHK: ..." in remix.log). Finds hooks whose frame or register restore is skipped, long before the garbage crashes something."""
import glob, os, re, sys
d = sys.argv[1]; n = 0
pat = re.compile(r'(?m)^([ \t]*)((\w+)(?:\((?:0x[0-9A-F]+|ctx->r\d+)\))?\(rdram, ctx\);|CALL_IND\((ctx->r\d+)\);)(?=(?:\n[ \t]*if \(!remix_hook_tail[^\n]*)?\n\s*goto after_\d+;)')
hdr = '''#ifndef CHK_H
#define CHK_H
typedef struct { unsigned r[10]; } chk_t;
extern __thread const char* chk_ring[64]; extern __thread unsigned chk_ri;
static inline void chk_in(chk_t* c, recomp_context* x) { c->r[0]=x->r16; c->r[1]=x->r17; c->r[2]=x->r18; c->r[3]=x->r19; c->r[4]=x->r20; c->r[5]=x->r21; c->r[6]=x->r22; c->r[7]=x->r23; c->r[8]=x->r30; c->r[9]=x->r29; }
void chk_bad(const chk_t* a, const chk_t* b, const char* callee, unsigned tgt, const char* caller);
static inline void chk_out(const chk_t* a, recomp_context* x, const char* callee, unsigned tgt, const char* caller) { chk_t b; chk_in(&b, x); if (__builtin_memcmp(a, &b, sizeof b)) chk_bad(a, &b, callee, tgt, caller); }
#endif
'''
open(os.path.join(d, 'chk.h'), 'w').write(hdr)
for f in glob.glob(os.path.join(d, 'funcs_*.c')):
    s = open(f).read()
    def rep(m):
        call = m.group(2); t = re.search(r'\((0x[0-9A-F]+|ctx->r\d+)\)', call); 
        return '%s{ chk_t c_; unsigned t_ = (unsigned)(%s); chk_in(&c_, ctx); %s chk_out(&c_, ctx, "%s", t_, __func__); }' % (m.group(1), t.group(1) if t else '0', call, m.group(3) or 'ind')
    s, k = pat.subn(rep, s); n += k
    s = re.sub(r'(?m)^(RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{\n)', r'\1    chk_ring[chk_ri++ & 63] = __func__;\n', s)
    open(f, 'w').write(s.replace('#include "recomp.h"', '#include "recomp.h"\n#include "chk.h"', 1))
open(os.path.join(d, 'funcs_9999.c'), 'w').write('''#include "recomp.h"
#include "chk.h"
#include <string.h>
#include <stdio.h>
void arm_log(const char*, ...);
__thread const char* chk_ring[64]; __thread unsigned chk_ri;
void chk_bad(const chk_t* a, const chk_t* b, const char* callee, unsigned tgt, const char* caller) {
    static struct { const char* c; const char* f; unsigned t; } seen[600]; static int n;
    for (int i = 0; i < n; i++) if (seen[i].c == callee && seen[i].f == caller && seen[i].t == tgt) return;
    if (n >= 600) return; seen[n].c = callee; seen[n].f = caller; seen[n].t = tgt; n++;
    char t[300]; int k = 0; static const char* nm[10] = {"s0","s1","s2","s3","s4","s5","s6","s7","fp","sp"};
    t[0] = 0; for (int i = 0; i < 10; i++) if (a->r[i] != b->r[i]) k += snprintf(t + k, sizeof t - k, " %s %08x->%08x", nm[i], a->r[i], b->r[i]);
    arm_log("CHK: %s %08x from %s:%s\\n", callee, tgt, caller, t);
    if (a->r[9] != b->r[9]) { arm_log("CHK path (last first), tail flag %d:", remix_hook_tail); for (int i = 1; i <= 24; i++) { const char* q = chk_ring[(chk_ri - i) & 63]; if (!q) break; unsigned l = __builtin_strlen(q); arm_log(" %s", l > 60 ? q + l - 60 : q); } arm_log("\\n"); }
}
''')
print('chkcalls: %d call sites' % n)
