#!/usr/bin/env python3
"""The game's audio thread paces itself on the audio interface's length register (how much of the last buffer is still to be played): it
makes a longer or a shorter buffer each retrace. postfix.sh points that hardware read at zeroed memory; read as 0 the game always made
the longer one, 3.5% more sound than is played, and the sound fell further and further behind the picture. Ask the sound output instead.
Safe to run twice."""
import glob, os, re, sys
n = 0
pat = re.compile(r"(ctx->r(\d+) = S32\(0X80F1 << 16\);\n(?:[^\n]*\n){0,6}?\s*ctx->r\d+ = )MEM_W\(ctx->r\2, 0X4\);")
for f in glob.glob(os.path.join(sys.argv[1], "funcs_*.c")):
    s = open(f).read()
    if "0X80F1 << 16" not in s: continue
    s2, k = pat.subn(r"\1({ extern unsigned remix_ai_len(void); remix_ai_len(); });", s)
    if k: open(f, "w").write(s2); n += k
    if re.search(r"MEM_W\(ctx->r\d+, 0X4\);", s2) and k == 0 and "remix_ai_len" not in s: print("fixai: %s has a read that was not recognised" % f)
print("fixai: %d reads" % n)
