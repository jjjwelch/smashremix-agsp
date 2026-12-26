#!/usr/bin/env python3
"""A `jal`led hook may leave by jumping into the caller's own tail (AI_recovery_fix___guard -> j 0x80135628): that chunk pops the CALLER's frame and
returns to the caller's caller. In C the call comes back to the call site, which then ran on and popped a second frame. After a call, a higher $sp can
only mean exactly that, so the call site returns too. tailchunks.py covers callees that never move $sp; this covers every callee that can
tail-jump into a function chunk or an overlay address. Runs last in postfix.sh; safe to run twice."""
import collections, glob, os, re, sys
d = sys.argv[1]
src = {f: open(f).read() for f in glob.glob(os.path.join(d, 'funcs_*.c'))}
body = {}
for s in src.values():
    for m in re.finditer(r'^RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{(.*?)^;\}', s, re.S | re.M): body[m[1]] = m[2]
addr = collections.defaultdict(set)      # address -> C functions that can be there
inl = open(os.path.join(d, 'recomp_overlays.inl')).read()
ram = {m[2]: int(m[1], 16) for m in re.finditer(r'\.ram_addr = (0x[0-9A-F]+), \.size = 0x[0-9A-F]+, \.funcs = (\w+)', inl)}
for m in re.finditer(r'static FuncEntry (\w+)\[\] = \{(.*?)\n\};', inl, re.S):
    for f, o in re.findall(r'\.func = (\w+), \.offset = (0x[0-9A-F]+)', m[2]): addr[ram.get(m[1], 0) + int(o, 16)].add(f)
tail = re.compile(r'(\w+)(?:\(0x([0-9A-F]{8})\))?\(rdram, ctx\);\s*\n(?:\s*\n)*\s*(?:if \(remix_hook_tail\)[^\n]*\n\s*)?return;')
chunk = lambda n: '__at_' in n or re.search(r'_s80[0-9A-F]{6}', n)
tails = {}; E = set()
for n, b in body.items():
    t = set()
    for c, a in tail.findall(b):
        if a: t |= addr.get(int(a, 16), set())
        else: t.add(c)
    for a in re.findall(r'ra_pl = 0x([0-9A-F]{8})u', b): t |= addr.get(int(a, 16), set())      # planted return address (fixhookra.py)
    tails[n] = t
    if 'ra_pl = 0x801' in b: E.add(n)
    if not chunk(n) and any(chunk(x) and x.split('_s80')[0].split('__at_')[0] != n for x in t): E.add(n)
while True:
    new = {n for n, t in tails.items() if n not in E and not chunk(n) and t & E and n not in E}
    if not new: break
    E |= new
E = {n for n in E if 'additional_characters___loop' not in n}
site = re.compile(r'(?m)^([ \t]*)(\w+)(?:\(0x([0-9A-F]{8})\))?\(rdram, ctx\);(?=\n\s*goto after_\d+;)')
n = 0
def rep(m):
    global n
    names = addr.get(int(m[3], 16), set()) if m[3] else {m[2]}
    if not names & E: return m[0]
    n += 1
    return '%s{ uint32_t spp_ = (uint32_t)ctx->r29; %s if (!remix_hook_tail && (uint32_t)ctx->r29 > spp_) return; }      /* callee left through our own tail */' % (m[1], m[0].strip())
for f, s in src.items():
    s2 = site.sub(rep, s)
    if s2 != s: open(f, 'w').write(s2)
print('fixpop: %d hooks can leave through a caller, %d call sites guarded' % (len(E), n)); 
if len(sys.argv) > 2: print('\n'.join(sorted(E)))
