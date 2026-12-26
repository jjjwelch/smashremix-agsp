import re,glob,collections
inl=open('recomp_overlays.inl').read()
sec={}
for m in re.finditer(r'static FuncEntry (section_(\d+)_(\w+?)_funcs)\[\] = \{(.*?)\n\};',inl,re.S):
    sec[m.group(1)]=(m.group(3),re.findall(r'\.func = (\w+), \.offset = (0x[0-9A-F]+)',m.group(4)))
info={}
for m in re.finditer(r'\{ \.rom_addr = (0x[0-9A-F]+), \.ram_addr = (0x[0-9A-F]+), \.size = (0x[0-9A-F]+), \.funcs = (\w+)',inl):
    info[m.group(4)]=(int(m.group(2),16),int(m.group(3),16))
fbody={}
for f in glob.glob('funcs_*.c'):
    s=open(f).read()
    for m in re.finditer(r'RECOMP_FUNC void (\w+)\(uint8_t\* rdram, recomp_context\*(?: __restrict)? ctx\) \{(.*?)\n;\}',s,re.S): fbody[m.group(1)]=m.group(2)
def consts(b):
    cs=set(int(c,16) for c in re.findall(r'LOOKUP_FUNC\(0x([0-9A-F]{8})\)',b))
    for m in re.finditer(r'ctx->r(\d+) = S32\(0X([0-9A-F]+) << 16\);(?:\n\s*//[^\n]*)*\n\s*ctx->r\1 = (?:ctx->r\1 \| 0X([0-9A-F]+)|ADD32\(ctx->r\1, (-?)0X([0-9A-F]+)\));',b):
        hi=int(m.group(2),16)<<16
        if m.group(3): v=hi|int(m.group(3),16)
        else: v=(hi+(-1 if m.group(4) else 1)*int(m.group(5),16))&0xFFFFFFFF
        cs.add(v)
    return {c for c in cs if 0x80131B00<=c<0x80400000}
glob_funcs={f for k,(n,fl) in sec.items() if info.get(k,(0,))[0]>=0x80400000 for f,o in fl}
# a hook often continues in local pieces (hook -> hook___label -> back into the overlay): follow tail calls between global functions
direct={n:consts(fbody[n]) for n in glob_funcs if n in fbody}
tails={n:{t for t in re.findall(r'(\w+)\(rdram, ctx\);\s*\n\s*return;',fbody[n]) if t in glob_funcs} for n in direct}
def closure(n):
    seen={n}; st=[n]; r=set()
    while st:
        x=st.pop(); r|=direct.get(x,set())
        for t in tails.get(x,()):
            if t not in seen: seen.add(t); st.append(t)
    return r
hooks={n:closure(n) for n in direct}
hooks={n:v for n,v in hooks.items() if v}
print(len(hooks),len(glob_funcs))
miss=collections.defaultdict(set)
for k,(n,fl) in sec.items():
    if k not in info or info[k][0]>=0x80400000: continue
    b,sz=info[k]; offs={b+int(o,16) for f,o in fl}
    called=set()
    for f,o in fl:
        for h in re.findall(r'(\w+)\(rdram, ctx\);',fbody.get(f,'')): called.add(h)
    for h in called:
        for C in hooks.get(h,()):
            if b<=C<b+sz and C not in offs: miss[k].add(C)
out=[];tot=0
for k,v in sorted(miss.items()):
    print(k,len(v)); tot+=len(v)
    out+=['%08X %s'%(c,sec[k][0]) for c in sorted(v)]
print(tot)
open('/tmp/hookmiss.txt','w').write('\n'.join(out)+'\n')
