#!/usr/bin/env python3
"""Give every call the return address the N64 would have in $ra. Recompiled calls do not need one, but about a dozen Remix hooks that are
shared by several screens look at $ra to see where they were called from (costume and shade buttons, menu music, D-pad control, stock mode);
they always took the 'other' branch, and on the VS character select that called a routine of the training screen (crash).
Also: Piano's absorb hook returns 0x14 further on than it was called from. Safe to run twice."""
import glob, os, re, sys
n = 0
pat = re.compile(r"^([ \t]*)// 0x([0-9A-F]{8}): jalr?[ \t][^\n]*\n(?![ \t]*ctx->r31 = 0x)", re.M)
piano = "    PianoDSP_absorb_behaviour_(rdram, ctx);\n"
for f in glob.glob(os.path.join(sys.argv[1], "funcs_*.c")):
    s = open(f).read()
    s2, k = pat.subn(lambda m: "%s%sctx->r31 = 0x%08Xu;\n" % (m.group(0), m.group(1), (int(m.group(2), 16) + 8) & 0xFFFFFFFF), s); n += k
    if piano in s2 and "Piano: healed" not in s2:
        s2 = s2.replace(piano, piano + "      if ((uint32_t)ctx->r31 == 0x800E33C8u) { ctx->f10.fl = (float)(int32_t)ctx->r9; ftMainUpdateAbsorbStatWeapon_s800E33BC(rdram, ctx); return; } /* Piano: healed by $t1, go on behind the usual sum */\n", 1)
    if s2 != s: open(f, "w").write(s2)
print("setra: %d calls" % n)
