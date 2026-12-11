#!/usr/bin/env python3
"""Diagnostics: ring-log syTaskmanMalloc results, and make the DObj free list (gcGetDObjSetNextAlloc) self-healing:
a head/next link outside RDRAM is logged (with the node's words) and the list is cut there. Applied by postfix.sh."""
import glob, sys
d = sys.argv[1]
BAD = '((uint32_t)%s != 0 && ((uint32_t)%s < 0x80000000u || (uint32_t)%s >= 0x80800000u))'
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read(); o = s
    if 'remix_alloc_note' not in s and 'RECOMP_FUNC void syTaskmanMalloc(' in s:
        a = s.index('RECOMP_FUNC void syTaskmanMalloc(')
        b = s.index('RECOMP_FUNC', a + 10)
        fn = s[a:b]
        fn = fn.replace('int c1cs = 0;', 'int c1cs = 0; uint32_t note_ra = (uint32_t)ctx->r31, note_sz = (uint32_t)ctx->r4, note_al = (uint32_t)ctx->r5; extern void remix_alloc_note(unsigned,unsigned,unsigned,unsigned);', 1)
        i = fn.rindex('return;')
        fn = fn[:i] + 'remix_alloc_note(note_sz, note_al, (uint32_t)ctx->r2, note_ra);\n    ' + fn[i:]
        s = s[:a] + fn + s[b:]
    if 'GUARD: bad dobj' not in s and 'RECOMP_FUNC void gcGetDObjSetNextAlloc(' in s:
        a = s.index('RECOMP_FUNC void gcGetDObjSetNextAlloc(')
        b = s.index('RECOMP_FUNC', a + 10)
        fn = s[a:b]
        h = 'ctx->r3 = MEM_W(ctx->r6, 0X0);'
        i = fn.index(h) + len(h)
        fn = fn[:i] + '''
    if (%s) { extern void arm_log(const char*, ...); static int nl = 0; if (nl++ < 8) arm_log("GUARD: bad dobj free head %%08x ra %%08x cnt %%u\\n", (unsigned)ctx->r3, (unsigned)ctx->r31, (unsigned)MEM_W(0x80046A34 - 0x80046A30, ctx->r6)); MEM_W(0X0, ctx->r6) = 0; ctx->r3 = 0; }''' % (BAD % (('ctx->r3',)*3)) + fn[i:]
        h = 'ctx->r15 = MEM_W(ctx->r3, 0X0);'
        i = fn.index(h) + len(h)
        fn = fn[:i] + '''
    if (%s) { extern void arm_log(const char*, ...); static int nl2 = 0; if (nl2++ < 8) { arm_log("GUARD: bad dobj free next %%08x in node %%08x ra %%08x\\n", (unsigned)ctx->r15, (unsigned)ctx->r3, (unsigned)ctx->r31); for (int q = -4; q < 12; q += 4) arm_log("GUARD:   node+%%d: %%08x %%08x %%08x %%08x\\n", q*4, (unsigned)MEM_W(q*4, ctx->r3), (unsigned)MEM_W(q*4+4, ctx->r3), (unsigned)MEM_W(q*4+8, ctx->r3), (unsigned)MEM_W(q*4+12, ctx->r3)); } ctx->r15 = 0; }''' % (BAD % (('ctx->r15',)*3)) + fn[i:]
        s = s[:a] + fn + s[b:]
    if s != o:
        open(f, 'w').write(s); print('patched', f)
