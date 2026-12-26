#!/usr/bin/env python3
"""A chunk of a split function whose last instructions are a branch target (`L_X:` ... then the closing brace, no return) falls off the end of the C
function instead of running on into the next chunk (address of the last instruction + 4). Continue there."""
import collections, glob, os, re, sys
d = sys.argv[1]
inl = open(os.path.join(d, 'recomp_overlays.inl')).read()
ram = {m[2]: int(m[1], 16) for m in re.finditer(r'\.ram_addr = (0x[0-9A-F]+), \.size = 0x[0-9A-F]+, \.funcs = (\w+)', inl)}
where = collections.defaultdict(set); sec = {}
for m in re.finditer(r'static FuncEntry (\w+)\[\] = \{(.*?)\n\};', inl, re.S):
    for f, o in re.findall(r'\.func = (\w+), \.offset = (0x[0-9A-F]+)', m[2]): sec[f] = m[1]; where[ram.get(m[1], 0) + int(o, 16)].add(m[1])
n = 0; un = []
def fix(m):
    global n
    name, b = m[1], m[0]
    body = b[:-2].rstrip()
    ends = [e.end() for e in re.finditer(r'^\s*(?:return;|goto \w+;)', body, re.M)]
    # the piece after the last unconditional exit (a `goto after_N;`/`return;` inside an if is followed by a closing brace: not an exit)
    cut = 0
    for e in ends:
        if not re.match(r'(?:\s|//[^\n]*)*\}', body[e:]): cut = e
    tail = body[cut:]
    if not re.search(r'^(?:L_[0-9A-F]{8}|after_\d+|skip_\d+):', tail, re.M): return b
    a = re.findall(r'// 0x([0-9A-F]{8}):', tail)
    if not a: return b
    nxt = int(a[-1], 16) + 4
    if sec.get(name) not in where.get(nxt, ()): un.append('%s -> %08X' % (name[-60:], nxt)); return b
    n += 1
    return body + '\n    LOOKUP_FUNC(0x%08X)(rdram, ctx);\n    return;\n;}' % nxt
for f in sorted(glob.glob(os.path.join(d, 'funcs_*.c'))):
    s = open(f).read(); s2 = re.sub(r'^RECOMP_FUNC void (\w+)\(.*?^;\}', fix, s, flags=re.S | re.M)
    if s2 != s: open(f, 'w').write(s2)
print('fixendlabel: %d chunk ends continued, %d without an entry after them' % (n, len(un))); print('\n'.join(un[:60]))
