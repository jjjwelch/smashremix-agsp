#!/usr/bin/env python3
"""Insert fall-through calls between split function chunks.
N64Recomp emits each split as a standalone function; a chunk that ends without an unconditional
jump/return (j, jr, b) falls into the next chunk on hardware, so the generated C must call it.
usage: fallthrough.py GENDIR"""
import re, sys, glob, os
DBG = bool(os.environ.get('FT_DEBUG'))
INS = re.compile(r'^\s*// 0x([0-9A-F]{8}):\s+(\S+)')
FN = re.compile(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{')
TERM = {'j', 'jr', 'b', 'break'}

def parse(lines):
    funcs = []  # (name, start_line, end_line)
    i = 0
    while i < len(lines):
        m = FN.match(lines[i])
        if m:
            j = i + 1
            while j < len(lines) and lines[j] != ';}':
                j += 1
            funcs.append((m.group(1), i, j))
            i = j
        i += 1
    return funcs

def seq(lines, a, b):
    out, seen = [], set()
    for k in range(a, b):
        m = INS.match(lines[k])
        if m and m.group(1) not in seen:
            seen.add(m.group(1)); out.append((int(m.group(1), 16), m.group(2), k))
    return out

def main(gen):
    files = sorted(glob.glob(gen + '/funcs_*.c'))
    data = {}
    first = {}
    for f in files:
        lines = open(f).read().split('\n')
        fs = parse(lines)
        data[f] = (lines, fs)
        for name, a, b in fs:
            if '__at_' in name: continue
            s = seq(lines, a, b)
            if s: first.setdefault(s[0][0], name)
    n = 0
    for f in files:
        lines, fs = data[f]
        ins = []
        for name, a, b in fs:
            s = seq(lines, a, b)
            if not s: continue
            end = s[-1][0]                                        # address of the true last instruction
            while len(s) > 1 and s[-1][1] == 'nop': s = s[:-1]   # padding after jr ra
            last = s[-1]
            term = last[1] in TERM or (len(s) > 1 and s[-2][1] in TERM and s[-2][0] + 4 == last[0])
            if term: continue
            nxt = first.get(end + 4)
            if nxt and nxt != name:
                ins.append((b, ('    remix_ft("%s>%s", (unsigned)ctx->r29);\n' % (name, nxt) if DBG else '') + '    %s(rdram, ctx);\n    return;' % nxt)); n += 1
        for b, txt in sorted(ins, reverse=True):
            lines[b:b] = [txt]
        if ins: open(f, 'w').write('\n'.join(lines))
    print('fallthrough calls inserted:', n)

main(sys.argv[1])
