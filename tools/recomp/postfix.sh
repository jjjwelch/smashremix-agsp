#!/bin/bash
HERE="$(cd "$(dirname "$0")" && pwd)"
# writes to $zero (data words decoded as code) are not valid C lvalues: evaluate and drop
cd "$1" && sed -i -E 's/^    0 = (.*);$/    (void)(\1);/' funcs_*.c
# direct reads of RSP memory (0xA4000000/0xA4001000) and AI_LEN (0xA4500004) can't be mapped in a 16 MB 32-bit address space;
# point them at zeroed scratch RAM inside RDRAM instead (the game only tests for magic values / reads a length).
sed -i -E 's/S32\(0XA400 << 16\)/S32(0X80F0 << 16)/; s/S32\(0XA450 << 16\)/S32(0X80F1 << 16)/' funcs_*.c
# the game busy-waits for the (higher priority) audio thread to change a flag; ultramodern only switches threads when one
# blocks, so give the scheduler a turn in the flags' getters (idempotent).
python3 - "$1" <<'PY'
import re, sys, glob, os
names = ("syAudioGetSettingsUpdated", "syAudioGetRestarting", "syAudioGetStatus")
for f in glob.glob(os.path.join(sys.argv[1], "funcs_*.c")):
    s = open(f).read()
    if not any(n in s for n in names): continue
    for n in names:
        m = re.search(r"RECOMP_FUNC void %s\(uint8_t\* rdram, recomp_context\* ctx\) \{\n.*?int c1cs = 0;\n" % n, s, re.S)
        if m and "yield_self_1ms" not in s[m.end():m.end() + 60]:
            s = s[:m.end()] + "    yield_self_1ms(rdram);\n" + s[m.end():]
    open(f, "w").write(s)
PY
# Remix's own code (vram 0x80400000 and up) jumps and calls into overlay code that shares its addresses with other overlays:
# which function that is depends on what is loaded, so those transfers go through the run-time lookup.
python3 - "$1" <<'PY'
import re, sys, glob, os
files = sorted(glob.glob(os.path.join(sys.argv[1], "funcs_*.c")))
blk = re.compile(r"^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\* ctx\) \{\n", re.M)
addr_of = {}
texts = {}
for f in files:
    s = open(f).read(); texts[f] = s
    ms = list(blk.finditer(s))
    for i, m in enumerate(ms):
        a = re.search(r"// 0x([0-9A-F]{8}):", s[m.end():m.end() + 4000])
        if a: addr_of[m.group(1)] = int(a.group(1), 16)
ovl = {n for n, a in addr_of.items() if 0x80131B00 <= a < 0x80400000}
pairs = set(); hookfuncs = set()
try:
    for l in open(os.path.join(sys.argv[1], "..", "hooktail.txt")):
        n, t = l.split(); pairs.add((n, int(t, 16))); hookfuncs.add(n)
except FileNotFoundError: pass
call = re.compile(r"^(\s*)(\w+)\(rdram, ctx\);$", re.M)
for f, s in texts.items():
    ms = list(blk.finditer(s)); out = []; last = 0; changed = False
    for i, m in enumerate(ms):
        end = ms[i + 1].start() if i + 1 < len(ms) else len(s)
        a = addr_of.get(m.group(1), 0)
        body = s[m.end():end]
        if a >= 0x80400000 or a < 0x80131B00:
            def conv(c, fname=m.group(1)):
                if c.group(2) not in ovl: return c.group(0)
                t = addr_of[c.group(2)]
                return "%sLOOKUP_FUNC(0x%08X)(rdram, ctx);%s" % (c.group(1), t, ("\n%sremix_hook_tail = 1;" % c.group(1)) if (fname, t) in pairs else "")
            nb = call.sub(conv, body)
            # (the recompiler itself emits a lookup for some of them)
            nb = re.sub(r"^(\s*)LOOKUP_FUNC\(0x([0-9A-F]{8})\)\(rdram, ctx\);\n(?!\s*remix_hook_tail)", lambda c, fname=m.group(1): c.group(0) + (("%sremix_hook_tail = 1;\n" % c.group(1)) if (fname, int(c.group(2), 16)) in pairs else ""), nb, flags=re.M)
            # tail transfers to vanilla code that are not overlay lookups (direct names, or mid-function variants)
            def tailflag(c, fname=m.group(1)):
                nm = c.group(2)
                mm = re.search(r"__at_([0-9A-F]{8})$", nm)
                t = int(mm.group(1), 16) if mm else addr_of.get(nm)
                return c.group(0) + ("%sremix_hook_tail = 1;\n" % c.group(1) if (t is not None and (fname, t) in pairs) else "")
            nb = re.sub(r"^(\s*)(\w+)\(rdram, ctx\);\n(?=\s*return;)", tailflag, nb, flags=re.M)
            if nb != body: changed = True
            body = nb
        out.append(s[last:m.end()]); out.append(body); last = end
    if changed:
        out.append(s[last:]); s = "".join(out); open(f, "w").write(s)
    if hookfuncs and "remix_hook_tail = 0" not in s or hookfuncs:
        s2 = re.sub(r"^(\s*)(\w+)\(rdram, ctx\);$(?!\n\s*if \(remix_hook_tail\))", lambda c: c.group(0) + ("\n%sif (remix_hook_tail) { remix_hook_tail = 0; return; }" % c.group(1) if c.group(2) in hookfuncs else ""), s, flags=re.M)
        if s2 != s: open(f, "w").write(s2)
PY
# Jump tables whose later entries point at Remix code: the recompiler only built cases for the entries inside the function. For the
# rest, read the entry from RAM (the table is data the game has loaded) and jump through the function lookup.
python3 - "$1" <<'PY'
import re, sys, glob, os
pat = re.compile(r"default: switch_error\(__func__, 0x([0-9A-F]+), 0x([0-9A-F]+)\);")
for f in sorted(glob.glob(os.path.join(sys.argv[1], "funcs_*.c"))):
    s = open(f).read()
    if "switch_error(" not in s: continue
    out = []; last = 0; changed = False
    for m in pat.finditer(s):
        head = s[:m.start()]
        j = head.rfind("// 0x%s: jr" % m.group(1))
        rs = list(re.finditer(r"ctx->r(\d+) = ADD32\(", head[:j])) if j > 0 else []
        if not rs: continue
        r = rs[-1]
        n = r.group(1)
        out.append(s[last:m.start()])
        out.append("default: { ctx->r%s = MEM_W(0, ctx->r%s); LOOKUP_FUNC((int32_t)ctx->r%s)(rdram, ctx); return; }" % (n, n, n))
        last = m.end(); changed = True
    if changed:
        out.append(s[last:]); open(f, "w").write("".join(out))
PY

# fall-through between split chunks
python3 "$HERE/fallthrough.py" "$PWD"
python3 "$HERE/tailchunks.py" "$PWD"
python3 "$HERE/dbgguard.py" "$PWD"
python3 "$HERE/dbgalloc.py" "$PWD"
python3 "$HERE/dbgparts.py" "$PWD"
python3 "$HERE/dbgroot.py" "$PWD"
python3 "$HERE/dbgmalloc.py" "$PWD"
python3 "$HERE/clearflag.py" "$PWD"
python3 "$HERE/xovl.py" "$PWD"
python3 "$HERE/fixjtarget.py" "$PWD"
python3 "$HERE/patchanti.py" "$PWD"
python3 "$HERE/fixlocals.py" "$PWD"
python3 "$HERE/fixind.py" "$PWD"
python3 "$HERE/fixspin.py" "$PWD"
python3 "$HERE/fixhookra.py" "$PWD"
python3 "$HERE/fixendlabel.py" "$PWD"
python3 "$HERE/fixpop.py" "$PWD"
python3 "$HERE/setra.py" "$PWD"
python3 "$HERE/fixai.py" "$PWD"
python3 "$HERE/fix32.py" "$PWD"
