#!/usr/bin/env python3
"""A `jal` into a code chunk that only *pops* the stack (and returns) is a jump in disguise: the chunk
restores $ra from the caller's frame, so `jr ra` returns from the CALLER's caller. In the generated C
the call would return and the caller would run its epilogue a second time. Make the call site return.
usage: tailchunks.py GENDIR"""
import re, sys, glob
FN = re.compile(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{')
ADJ = re.compile(r'ctx->r29 = ADD32\(ctx->r29, (-?)0X([0-9A-F]+)\)')
CALL = re.compile(r'^(\s+)(\w+)\(rdram, ctx\);$')

def funcs(lines):
    out = []; i = 0
    while i < len(lines):
        m = FN.match(lines[i])
        if m:
            j = i + 1
            while j < len(lines) and lines[j] != ';}': j += 1
            out.append((m.group(1), i, j)); i = j
        i += 1
    return out

def main(gen):
    files = sorted(glob.glob(gen + '/funcs_*.c'))
    data = {}; info = {}
    for f in files:
        lines = open(f).read().split('\n'); fs = funcs(lines); data[f] = (lines, fs)
        for name, a, b in fs:
            body = lines[a:b]
            neg = pos = 0; tails = []
            for k, l in enumerate(body):
                m = ADJ.search(l)
                if m:
                    if m.group(1): neg += 1
                    else: pos += 1
                c = CALL.match(l)
                if c and k + 1 < len(body) and body[k + 1].strip() == 'return;': tails.append(c.group(2))
            info[name] = (neg, pos, tails)
    # candidates: callees that never allocate a frame (leaf functions and code chunks)
    T = {n for n, (neg, pos, t) in info.items() if not neg}
    n = 0
    for f in files:
        lines, fs = data[f]; dirty = False
        for name, a, b in fs:
            for k in range(a, b - 2):
                c = CALL.match(lines[k])
                # `jal`-style call: followed by `goto after_N;`
                if c and c.group(2) in T and 'additional_characters___loop' not in c.group(2) and lines[k + 1].strip().startswith('goto after_'):
                    ind = c.group(1)
                    lines[k] = '%s{ uint32_t sp_ = (uint32_t)ctx->r29;' % ind + '\n' + lines[k]
                    lines[k + 1] = '%s  if (!remix_hook_tail && (uint32_t)ctx->r29 != sp_) return; /* callee popped our frame: jal used as a jump */ }\n' % ind + lines[k + 1]
                    n += 1; dirty = True
        if dirty: open(f, 'w').write('\n'.join(lines))
    print('tail-chunk calls rewritten:', n, '(candidates:', len(T), ')')

main(sys.argv[1])
