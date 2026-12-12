#!/usr/bin/env python3
"""Diagnostic: before ftManagerMakeFighter calls lbCommonSetupFighterPartsDObjs, check the root DObj (gobj->obj, a0).
If it is not an RDRAM pointer, log the gobj and fall back to the root DObj created just before (fp->0x8E8)."""
import glob, sys
d = sys.argv[1]
old = "    lbCommonSetupFighterPartsDObjs(rdram, ctx);"
new = """    if ((uint32_t)ctx->r4 < 0x80000000u || (uint32_t)ctx->r4 >= 0x80800000u) { extern void arm_log(const char*, ...); static int nlr = 0; if (nlr++ < 6) { arm_log("GUARD: fighter root dobj %08x gobj %08x fp %08x rootdobj(8E8) %08x\\n", (unsigned)ctx->r4, (unsigned)ctx->r14, (unsigned)ctx->r21, (unsigned)MEM_W(0x8E8, ctx->r21));
        for (int q = 0; q < 0x90; q += 16) arm_log("GUARD:   gobj+%02x: %08x %08x %08x %08x\\n", q, (unsigned)MEM_W(q, ctx->r14), (unsigned)MEM_W(q+4, ctx->r14), (unsigned)MEM_W(q+8, ctx->r14), (unsigned)MEM_W(q+12, ctx->r14)); }
        ctx->r4 = MEM_W(0x8E8, ctx->r21); }
    lbCommonSetupFighterPartsDObjs(rdram, ctx);"""
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read()
    if 'RECOMP_FUNC void ftManagerMakeFighter_s800D7FE4_s800D801C_s800D8048' in s and 'GUARD: fighter root' not in s:
        assert s.count(old) == 1
        open(f, 'w').write(s.replace(old, new, 1)); print('patched', f)
