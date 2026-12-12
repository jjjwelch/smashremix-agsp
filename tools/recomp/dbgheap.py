#!/usr/bin/env python3
"""Diagnostic: Remix's CharacterSelect_use_custom_heap_structs_ redirects allocations to an alternate heap struct when the word at
0x805210D4 is non-zero (tag team). Log when that happens and ignore it (1v1 does not need it)."""
import glob, sys
d = sys.argv[1]
old = """    ctx->r8 = MEM_W(ctx->r8, 0X0);
    // 0x80521610: beql        $t0, $zero, L_8052161C"""
new = """    ctx->r8 = MEM_W(ctx->r8, 0X0);
    if (ctx->r8 != 0) { extern void arm_log(const char*, ...); static int nlh = 0; if (nlh++ < 10) arm_log("GUARD: alt heap struct %08x ra %08x (ignored)\\n", (unsigned)ctx->r8, (unsigned)ctx->r31); ctx->r8 = 0; }
    // 0x80521610: beql        $t0, $zero, L_8052161C"""
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read()
    if old in s and 'GUARD: alt heap' not in s:
        open(f, 'w').write(s.replace(old, new, 1)); print('patched', f)
