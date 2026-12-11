#!/usr/bin/env python3
"""Diagnostic: lbCommonSetupFighterPartsDObjs indexes a 18-entry stack array with (flags & 0xFFF). Log + treat as root if out of range."""
import glob, sys
d = sys.argv[1]
old = """L_800C8E9C:
    // 0x800C8E9C: beq         $a2, $zero, L_800C8ED4
    if (ctx->r6 == 0) {"""
new = """L_800C8E9C:
    if ((uint32_t)ctx->r6 > 0x12u) { extern void arm_log(const char*, ...); static int nlp = 0; if (nlp++ < 6) { arm_log("GUARD: parts parent index %u (joint %d) joint %08x table %08x flags %08x ra %08x\\n", (unsigned)ctx->r6, (int)ctx->r19, (unsigned)ctx->r20, (unsigned)ctx->r30, (unsigned)MEM_W(0, ctx->r20), (unsigned)MEM_W(0xCC, ctx->r29));
        for (int q = 0; q < 12; q += 4) arm_log("GUARD:   joint+%d: %08x %08x %08x %08x\\n", q*4, (unsigned)MEM_W(q*4, ctx->r20), (unsigned)MEM_W(q*4+4, ctx->r20), (unsigned)MEM_W(q*4+8, ctx->r20), (unsigned)MEM_W(q*4+12, ctx->r20));
        for (int q = 0; q < 8; q += 4) arm_log("GUARD:   table+%d: %08x %08x %08x %08x\\n", q*4, (unsigned)MEM_W(q*4, ctx->r30), (unsigned)MEM_W(q*4+4, ctx->r30), (unsigned)MEM_W(q*4+8, ctx->r30), (unsigned)MEM_W(q*4+12, ctx->r30)); }
        ctx->r6 = 0; }
    // 0x800C8E9C: beq         $a2, $zero, L_800C8ED4
    if (ctx->r6 == 0) {"""
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read()
    if old in s and 'GUARD: parts parent' not in s:
        open(f, 'w').write(s.replace(old, new, 1)); print('patched', f)
