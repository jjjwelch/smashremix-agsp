#!/usr/bin/env python3
"""Diagnostic guard: gcAddChildForDObj walks a sibling list; if a link is not a valid RDRAM pointer, log it and end the list
instead of faulting. Applied by postfix.sh to funcs_*.c."""
import glob, sys
d = sys.argv[1]
old = """L_80009430:
    // 0x80009430: lw          $v1, 0x8($v1)
    ctx->r3 = MEM_W(ctx->r3, 0X8);"""
new = """L_80009430:
    // 0x80009430: lw          $v1, 0x8($v1)
    if ((uint32_t)ctx->r3 < 0x80000000u || (uint32_t)ctx->r3 >= 0x80800000u) { extern void arm_log(const char*, ...); static int nlog = 0; if (nlog++ < 8) arm_log("GUARD: bad sibling link %08x parent %08x new %08x ra %08x\\n", (unsigned)ctx->r3, (unsigned)ctx->r7, (unsigned)ctx->r2, (unsigned)ctx->r31); ctx->r3 = 0; goto L_8000943C_g; }
    ctx->r3 = MEM_W(ctx->r3, 0X8);"""
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read()
    if old in s and 'GUARD: bad sibling' not in s:
        s = s.replace(old, new, 1)
        s = s.replace("""    skip_2:
    // 0x8000943C: sw          $v0, 0x8($a0)""", """    skip_2:
    L_8000943C_g:;
    // 0x8000943C: sw          $v0, 0x8($a0)""", 1)
        open(f, 'w').write(s)
        print('guarded', f)
