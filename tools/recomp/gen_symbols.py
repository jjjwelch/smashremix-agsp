#!/usr/bin/env python3
"""Build N64Recomp inputs (symbols toml + config toml) for SSB64 from the decomp's splat yaml and symbol lists.

  gen_symbols.py --decomp DIR --rom ROM.z64 --out OUTDIR [--name us]

Sections: one per code segment (entry, main, every ovlN): the text part only (up to the first data-like subsegment).
Functions: symbol addresses that fall in the section, plus jal targets found in the ROM, plus the section start. A function's
size is the distance to the next function start. Names come from the decomp's symbols, else func_<vram>.
"""
import argparse, os, re, struct, sys, yaml

DATA_TYPES = {'textbin', '.data', '.rodata', '.rdata', '.bss', '.sdata', '.sbss', 'bin', 'databin', 'data', 'rodata', 'bss', 'gfx'}

def parse_num(v):
    return v if isinstance(v, int) else int(str(v), 0)

def load_segments(yml):
    segs = []
    for s in yml['segments']:
        if not isinstance(s, dict) or s.get('type') != 'code':
            continue
        if 'vram' not in s or 'start' not in s or s['start'] == 'auto':
            continue
        subs = []
        for ss in s.get('subsegments', []):
            if isinstance(ss, list):
                st, ty = ss[0], ss[1]
            else:
                st, ty = ss.get('start'), ss.get('type')
            if st == 'auto' or st is None:
                continue
            subs.append((parse_num(st), str(ty)))
        segs.append((s['name'], parse_num(s['start']), parse_num(s['vram']), subs))
    return segs

def text_size(start, subs):
    for st, ty in subs:
        if ty in DATA_TYPES or ty.startswith('.'):
            return st - start
    # no data subsegment listed: unknown, caller clamps by the next segment
    return None

SKIP_PREFIX = ('jtgt_', 'jtbl_', 'D_', 'jpt_', 'dat_')

def load_symbols(paths):
    """address -> [(name, size or None, segment or None)]; jump-target labels and data names are dropped"""
    syms = {}
    pat = re.compile(r'^\s*([A-Za-z_][\w$.]*)\s*=\s*(0x[0-9a-fA-F]+)\s*;\s*(?://(.*))?')
    for p in paths:
        if not os.path.exists(p):
            continue
        for line in open(p, errors='replace'):
            m = pat.match(line)
            if not m:
                continue
            name, ad, cm = m.group(1), int(m.group(2), 16), m.group(3) or ''
            if name.startswith(SKIP_PREFIX):
                continue
            if re.match(r'^[dgs][A-Z]', name):          # decomp naming: data, global and static variables
                continue
            sz = re.search(r'size:\s*(0x[0-9a-fA-F]+)', cm)
            size = int(sz.group(1), 16) if sz else None
            sg = re.search(r'segment:\s*(\w+)', cm)
            seg = sg.group(1) if sg else None
            syms.setdefault(ad, []).append((name, size, seg))
    return syms

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--decomp', required=True)
    ap.add_argument('--rom', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--name', default='us')
    a = ap.parse_args()
    yml = yaml.safe_load(open(os.path.join(a.decomp, f'smashbrothers.{a.name}.yaml')))
    rom = open(a.rom, 'rb').read()
    segs = load_segments(yml)
    symfiles = [os.path.join(a.decomp, 'symbols', f) for f in os.listdir(os.path.join(a.decomp, 'symbols')) if f.endswith('.txt')]
    syms = load_symbols([os.path.join(a.decomp, 'symbols', f'symbols_{a.name}.txt')] +
                        [f for f in symfiles if 'symbols_' not in os.path.basename(f) and 'jp' not in os.path.basename(f)])
    # sections
    secs = []
    for i, (name, start, vram, subs) in enumerate(segs):
        sz = text_size(start, subs)
        if sz is None:
            nxt = [s[1] for s in segs if s[1] > start]
            sz = (min(nxt) - start) if nxt else 0
        if name == 'entry':
            sz = 0x60
        sz &= ~3
        if sz <= 0:
            continue
        nxt = [x[1] for x in segs if x[1] > start]
        secs.append(dict(name=name, rom=start, vram=vram, size=sz, seg_end=(min(nxt) if nxt else len(rom))))
    # jal targets
    def words(sec):
        for off in range(0, sec['size'], 4):
            yield sec['vram'] + off, struct.unpack_from('>I', rom, sec['rom'] + off)[0]
    jal = {}
    for sec in secs:
        for pc, w in words(sec):
            if (w >> 26) == 3:
                tgt = ((pc + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                jal.setdefault(tgt, set()).add(sec['name'])
    used = {}
    out = []
    tot = 0
    for sec in secs:
        lo, hi = sec['vram'], sec['vram'] + sec['size']
        starts = {lo}
        def shared_at(ad):
            return any(o is not sec and o['vram'] <= ad < o['vram'] + o['size'] for o in secs)
        def cands(ad):
            """symbols at ad that belong to this section"""
            out = []
            for nm, sz, seg in syms.get(ad, []):
                if seg == sec['name'] or (seg is None and not shared_at(ad)):
                    out.append((nm, sz))
            return out
        sized = []
        for ad in syms:
            if lo <= ad < hi:
                for nm, sz in cands(ad):
                    if sz:
                        sized.append((ad, sz))
        def inside_sized(ad):
            for a0, sz in sized:
                if a0 < ad < a0 + sz:
                    return True
            return False
        for ad in syms:
            if lo <= ad < hi and ad % 4 == 0 and cands(ad) and not inside_sized(ad):
                starts.add(ad)
        def word_at(ad):
            return struct.unpack_from('>I', rom, sec['rom'] + (ad - lo))[0]
        def ends_function_before(ad):
            """the code just before ad ends a function: `jr ra` + delay slot, optionally followed by nop padding"""
            k = ad
            while k - 8 >= lo:
                if word_at(k - 8) == 0x03E00008:
                    return True
                if word_at(k - 4) != 0:     # not padding: no more candidates
                    return False
                k -= 4
            return False
        def maybe(ad):
            if lo <= ad < hi and ad % 4 == 0 and ad not in starts and not inside_sized(ad) and ends_function_before(ad):
                starts.add(ad)
        for tgt, owners in jal.items():
            if lo <= tgt < hi and tgt % 4 == 0 and tgt not in starts and not inside_sized(tgt):
                if ends_function_before(tgt) or sec['name'] in owners or not shared_at(tgt):
                    starts.add(tgt)         # a call target is an entry point
        # function pointers: words in the segment's data, and lui/addiu pairs in its code
        dend = sec.get('seg_end', sec['rom'] + sec['size'])
        for off in range(sec['rom'] + sec['size'], dend - 3, 4):
            maybe(struct.unpack_from('>I', rom, off)[0])
        lui = {}
        for pc, w in words(sec):
            op = w >> 26
            if op == 0x0F:
                lui[(w >> 16) & 31] = (w & 0xFFFF) << 16
            elif op in (0x09, 0x0D) and ((w >> 21) & 31) in lui and ((w >> 21) & 31) == ((w >> 16) & 31):
                imm = w & 0xFFFF
                if op == 0x09 and imm >= 0x8000:
                    imm -= 0x10000
                maybe((lui[(w >> 21) & 31] + imm) & 0xFFFFFFFF)
        confirmed = {ad for ad in starts if ad == lo or cands(ad)}
        # jump tables: a function must cover every case label of the tables its `jr` uses; drop guessed starts inside them
        def find_tables():
            tabs = []
            n = sec['size'] // 4
            ws = [struct.unpack_from('>I', rom, sec['rom'] + 4 * i)[0] for i in range(n)]
            for i, w in enumerate(ws):
                if (w >> 26) == 0 and (w & 0x3F) == 8 and ((w >> 21) & 31) != 31:     # jr rs (not ra)
                    rz = (w >> 21) & 31
                    lw_i = None
                    for j in range(i - 1, max(i - 14, -1), -1):
                        v = ws[j]
                        if (v >> 26) == 0x23 and ((v >> 16) & 31) == rz:                # lw rz, off(rx)
                            lw_i = j
                            break
                    if lw_i is None:
                        continue
                    rx, off = (ws[lw_i] >> 21) & 31, ws[lw_i] & 0xFFFF
                    if off >= 0x8000:
                        off -= 0x10000
                    hi_v = None
                    for j in range(lw_i - 1, max(lw_i - 14, -1), -1):
                        v = ws[j]
                        if (v >> 26) == 0x0F and ((v >> 16) & 31) in (rx, ((ws[lw_i] >> 21) & 31)):
                            hi_v = (v & 0xFFFF) << 16
                            break
                        if (v >> 26) == 0x0F:
                            hi_v = (v & 0xFFFF) << 16        # lui into the address temp
                            break
                    if hi_v is None:
                        continue
                    tab = (hi_v + off) & 0xFFFFFFFF
                    roff = sec['rom'] + (tab - lo)
                    if not (tab % 4 == 0 and sec['rom'] + sec['size'] <= roff < sec['seg_end']):
                        continue
                    tgts = []
                    k = roff
                    while k + 4 <= sec['seg_end'] and len(tgts) < 1024:
                        t = struct.unpack_from('>I', rom, k)[0]
                        if not (lo <= t < hi and t % 4 == 0):
                            break
                        tgts.append(t)
                        k += 4
                    if tgts:
                        tabs.append((lo + 4 * i, tgts))
            return tabs
        tabs = find_tables()
        # branches may not leave their function: a guessed start between a branch and its target is not a start
        n_w = sec['size'] // 4
        ws_all = [struct.unpack_from('>I', rom, sec['rom'] + 4 * i)[0] for i in range(n_w)]
        spans = []
        for i, w in enumerate(ws_all):
            op = w >> 26
            if op in (0x04, 0x05, 0x06, 0x07, 0x14, 0x15, 0x16, 0x17, 0x01) or (op == 0x11 and ((w >> 21) & 31) == 8):
                imm = w & 0xFFFF
                if imm >= 0x8000:
                    imm -= 0x10000
                spans.append((lo + 4 * i, lo + 4 * i + 4 + imm * 4))
        spans = [(a0, b0) for a0, b0 in spans if lo <= b0 < hi]
        for _ in range(6):
            ss = sorted(starts)
            changed = False
            for jr_pc, tgts in tabs:
                import bisect
                fstart = ss[bisect.bisect_right(ss, jr_pc) - 1]
                top = max(tgts)
                for ad in [x for x in starts if fstart < x <= top and x not in confirmed]:
                    starts.discard(ad)
                    changed = True
            for a0, b0 in spans:
                top, bot = max(a0, b0), min(a0, b0)
                for ad in [x for x in starts if bot < x <= top and x not in confirmed]:
                    starts.discard(ad)
                    changed = True
            if not changed:
                break
        starts = sorted(starts)
        funcs = []
        for k, ad in enumerate(starts):
            end = starts[k + 1] if k + 1 < len(starts) else hi
            c = cands(ad) if ad in syms else []
            nm = c[0][0] if c else f'func_{ad:08X}'
            if nm in used:
                nm = f'{nm}_{sec["name"]}_{ad:08X}'
            used[nm] = 1
            funcs.append((nm, ad, end - ad))
        sec['funcs'] = funcs
        tot += len(funcs)
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, 'symbols.toml'), 'w') as f:
        for sec in secs:
            f.write('[[section]]\nname = "%s"\nrom = 0x%X\nvram = 0x%X\nsize = 0x%X\nfunctions = [\n' % (sec['name'], sec['rom'], sec['vram'], sec['size']))
            for nm, ad, sz in sec['funcs']:
                f.write('  { name = "%s", vram = 0x%X, size = 0x%X },\n' % (nm, ad, sz))
            f.write(']\n\n')
    print('sections', len(secs), 'functions', tot)

if __name__ == '__main__':
    main()
