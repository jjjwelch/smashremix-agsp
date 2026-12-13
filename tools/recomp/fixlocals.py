#!/usr/bin/env python3
"""The recompiler keeps the FP condition flag (c1cs) and the multiply/divide results (hi, lo) in LOCAL variables of each generated function.
Where the code is cut into chunks (a function entry registered between a c.lt.s and its bc1t/bc1f, or between mult and mflo), the branch reads
a fresh 0 instead of the compare result. Carry the three through globals (the game threads run one at a time)."""
import glob, os, re, sys
d = sys.argv[1]; nf = 0
for f in sorted(glob.glob(os.path.join(d, 'funcs_*.c'))):
    s = open(f).read()
    if 'g_c1cs' in s: continue
    o = s
    s = s.replace('int c1cs = 0;', 'int c1cs = g_c1cs;')
    s = s.replace('uint64_t hi = 0, lo = 0, result = 0;', 'uint64_t hi = g_hi, lo = g_lo, result = 0;')
    s = re.sub(r'^(\s*)c1cs = ([^;\n]+);[ \t]*$', r'\1c1cs = g_c1cs = \2;', s, flags=re.M)
    s = re.sub(r'^(\s*)((?:result = [^;\n]+; )?(?:lo = [^;\n]+;)(?: hi = [^;\n]+;)?)[ \t]*$', r'\1\2 g_lo = lo; g_hi = hi;', s, flags=re.M)
    s = re.sub(r'^(\s*)(hi = [^;\n]+;)[ \t]*$', r'\1\2 g_lo = lo; g_hi = hi;', s, flags=re.M)
    s = s.replace('#include "funcs.h"', '#include "funcs.h"\nextern int g_c1cs; extern uint64_t g_hi, g_lo;', 1)
    if s != o: open(f, 'w').write(s); nf += 1
print('fixlocals: %d files' % nf)
