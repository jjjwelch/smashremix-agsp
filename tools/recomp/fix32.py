#!/usr/bin/env python3
"""Last step of postfix.sh: make the generated code cheap on the 32-bit console (see gpr in recomp.h).
- hi/lo as 32-bit values, div/divu as 32-bit divisions instead of 64-bit library calls
- the register block is declared restrict, so the compiler can keep registers in registers between calls (the code writes game memory through
  another pointer, which would otherwise force a reload each time); not where odd float registers are reached through the f_odd pointer
- after a call look at the stack pointer first, the thread-local tail flag only when it differs
Safe to run twice."""
import glob, os, re, sys
hdr = re.compile(r"(?m)^(RECOMP_FUNC void \w+\(uint8_t\* rdram, recomp_context\*) (ctx\) \{)$")
n = 0
for f in glob.glob(os.path.join(sys.argv[1], "funcs_*.c")):
    s0 = s = open(f).read()
    s = s.replace("extern uint64_t g_hi, g_lo;", "extern uint32_t g_hi, g_lo;")
    s = s.replace("uint64_t hi = g_hi, lo = g_lo, result = 0;", "uint32_t hi = g_hi, lo = g_lo; uint64_t result = 0;")
    s = re.sub(r"lo = S32\(S64\(S32\((.*?)\)\) / S64\(S32\((.*?)\)\)\); hi = S32\(S64\(S32\(\1\)\) % S64\(S32\(\2\)\)\);", r"lo = DIVS_LO(\1, \2); hi = DIVS_HI(\1, \2);", s)
    s = re.sub(r"lo = S32\(U32\((.*?)\) / U32\((.*?)\)\); hi = S32\(U32\(\1\) % U32\(\2\)\);", r"lo = DIVU_LO(\1, \2); hi = DIVU_HI(\1, \2);", s)
    s = s.replace("if (!remix_hook_tail && (uint32_t)ctx->r29 != sp_)", "if ((uint32_t)ctx->r29 != sp_ && !remix_hook_tail)")
    s = s.replace("if (!remix_hook_tail && (uint32_t)ctx->r29 > spp_)", "if ((uint32_t)ctx->r29 > spp_ && !remix_hook_tail)")
    ms = list(hdr.finditer(s)); out = []; last = 0
    for i, m in enumerate(ms):
        end = ms[i + 1].start() if i + 1 < len(ms) else len(s)
        if "f_odd" in s[m.end():end]: continue
        out += [s[last:m.start()], m.group(1), " __restrict ", m.group(2)]; last = m.end()
    out.append(s[last:]); s = "".join(out)
    if s != s0: open(f, "w").write(s); n += 1
print("fix32: %d files" % n)
