#!/bin/bash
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
