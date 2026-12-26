#!/usr/bin/env python3
"""Add the Smash Remix code block (ROM 0x02C00000 -> vram 0x80400000) to an N64Recomp symbols.toml.

  remix_section.py --rom ssb64asm.z64 --sym remix.sym --toml symbols.toml

The block mixes code and data tables, so function starts come from recursive descent, not from labels:
seeds = jal/j targets found in the vanilla sections and the block itself, top-level function labels (`name_`) and
function-pointer words/lui+addiu pairs that name a label; each descent follows branches and jump tables to the end of
the function (`jr ra`, tail `j`, unconditional branch). Overlapping descents are merged. A seed whose code does not
decode is dropped (it was data).
"""
import argparse, re, struct, sys

RBASE, VBASE = 0x02C00000, 0x80400000
VALID_OPS = set(range(0, 4)) | set(range(4, 16)) | {16, 17} | {20, 21, 22, 23, 24, 25, 26, 27} | \
    {32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 46, 47, 49, 53, 55, 57, 61, 63}
SPECIAL_OK = {0, 2, 3, 4, 6, 7, 8, 9, 12, 13, 15, 16, 17, 18, 19, 20, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 52, 54, 56, 58, 59, 60, 62, 63}


def valid(w):
    op = w >> 26
    if op not in VALID_OPS:
        return False
    if op == 0:
        f = w & 63
        if f not in SPECIAL_OK:
            return False
        if f in (0, 2, 3) and (w >> 21) & 31:       # shifts: rs must be 0
            return False
    if 32 <= op <= 39 and ((w >> 16) & 31) == 0:      # a load into $zero: this is a pointer, not code
        return False
    if op == 16 and ((w >> 21) & 31) not in (0, 4, 16):      # COP0: mfc0 / mtc0 / tlb+eret
        return False
    if op == 17 and ((w >> 21) & 31) not in (0, 2, 4, 6, 8, 16, 17, 20, 21):
        return False
    if op == 1 and ((w >> 16) & 31) not in (0, 1, 2, 3, 8, 9, 10, 11, 12, 14, 16, 17, 18, 19):
        return False
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--rom', required=True)
    ap.add_argument('--sym', required=True)
    ap.add_argument('--toml', required=True)
    ap.add_argument('--extra', help='file of extra function starts (one hex address per line), found by iterating on N64Recomp errors')
    ap.add_argument('--nosplit', help='addresses that must stay inside their function (a branch crosses them)')
    ap.add_argument('--size', type=lambda s: int(s, 0), default=0x19A548)
    a = ap.parse_args()
    rom = open(a.rom, 'rb').read()
    size = a.size
    hi = VBASE + size
    ws = list(struct.unpack('>%dI' % (size // 4), rom[RBASE:RBASE + size]))

    def W(ad):
        return ws[(ad - VBASE) >> 2]

    def inblk(ad):
        return VBASE <= ad < hi and ad % 4 == 0

    labels = {}
    for line in open(a.sym):
        p = line.split()
        if len(p) == 2:
            labels.setdefault(int(p[0], 16), p[1])

    # --- seeds
    seeds = {}
    extra = []; scoped = []
    if a.extra:
        lines = [x.split() for x in open(a.extra) if x.strip() and not x.startswith('#')]
        extra = sorted({int(t[0], 16) for t in lines if len(t) == 1})
        # "ADDR SECTION": the address starts a function only in that overlay (they share addresses with others)
        scoped = [(int(t[0], 16), t[1]) for t in lines if len(t) > 1]
        _nl = [x.split() for x in open(a.nosplit) if x.strip()] if a.nosplit else []
        _ns = {int(t[0], 16) for t in _nl if len(t) == 1}
        _nss = {(int(t[0], 16), t[1]) for t in _nl if len(t) > 1}
        scoped = [x for x in scoped if x[0] not in _ns and x not in _nss]
    nosplit = {int(x.split()[0], 16) for x in open(a.nosplit) if x.strip() and len(x.split()) == 1} if a.nosplit else set()
    extra = [x for x in extra if x not in nosplit]

    def seed(ad, why):
        if inblk(ad):
            seeds.setdefault(ad, why)

    # jal/j from the vanilla code (everything below the block) and from the block
    toml_txt = open(a.toml).read()
    # the tail of ftDonkeyThrowFWaitProcInterrupt carries a libultra name in the vanilla list; the runtime would replace it and the frame never popped
    toml_txt = toml_txt.replace('{ name = "osVoiceControlGain", vram = 0x8014D46C,', '{ name = "func_8014D46C", vram = 0x8014D46C,')
    for m in re.finditer(r'\[\[section\]\]\s*name = "([^"]+)"\s*rom = (0x[0-9A-Fa-f]+)\s*vram = (0x[0-9A-Fa-f]+)\s*size = (0x[0-9A-Fa-f]+)', toml_txt):
        if m.group(1) == 'remix':
            continue
        r0, v0, sz = int(m.group(2), 16), int(m.group(3), 16), int(m.group(4), 16)
        for off in range(0, sz, 4):
            w = struct.unpack_from('>I', rom, r0 + off)[0]
            if (w >> 26) in (2, 3):
                seed(((v0 + off + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2), 'vanilla-call')
    for ad, nm in labels.items():
        if inblk(ad) and nm.endswith('_') and '._' not in nm and '.' in nm:
            seed(ad, 'label')
    # pointers: any word in the block that equals a function-style label
    fl = {ad for ad, nm in labels.items() if nm.endswith('_') and '._' not in nm}
    for i, w in enumerate(ws):
        if w in fl:
            seed(w, 'ptr')
    lui = {}
    for i, w in enumerate(ws):
        op = w >> 26
        if op == 15:
            lui[(w >> 16) & 31] = (w & 0xFFFF) << 16
        elif op in (9, 13) and ((w >> 21) & 31) in lui and ((w >> 21) & 31) == ((w >> 16) & 31):
            imm = w & 0xFFFF
            if op == 9 and imm >= 0x8000:
                imm -= 0x10000
            t = (lui[(w >> 21) & 31] + imm) & 0xFFFFFFFF
            if t in fl:
                seed(t, 'lui')

    for ad in extra:
        if inblk(ad):
            seeds[ad] = 'call'
    # --- descent
    done = {}      # start -> (end, ok)
    bad = []
    queue = sorted(seeds)
    while queue:
        st = queue.pop()
        if st in done:
            continue
        visited = set()
        work = [st]
        ok = W(st) != 0 or st in extra
        nops = 0
        calls = []
        while work and ok:
            pc = work.pop()
            while True:
                if pc in visited:
                    break
                if not inblk(pc):
                    ok = False
                    break
                w = W(pc)
                if not valid(w):
                    ok = False
                    break
                visited.add(pc)
                nops = nops + 1 if w == 0 else 0
                if nops >= 4:
                    ok = False
                    break
                op = w >> 26
                f = w & 63
                is_br = op in (4, 5, 6, 7, 20, 21, 22, 23) or (op == 1 and ((w >> 16) & 31) < 20) or (op == 17 and ((w >> 21) & 31) == 8)
                if is_br:
                    imm = w & 0xFFFF
                    if imm >= 0x8000:
                        imm -= 0x10000
                    tgt = pc + 4 + imm * 4
                    if tgt >= st:
                        work.append(tgt)           # code before the entry belongs to other functions (cross-function branch)
                    uncond = (op == 4 and ((w >> 21) & 31) == ((w >> 16) & 31)) or (op == 1 and ((w >> 16) & 31) == 1 and ((w >> 21) & 31) == 0)
                    if inblk(pc + 4):
                        visited.add(pc + 4)
                    if uncond:
                        break
                    pc += 8                              # past the delay slot
                    continue
                if op == 2:                              # j
                    tgt = ((pc + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                    visited.add(pc + 4)
                    if inblk(tgt) and st <= tgt <= pc:
                        work.append(tgt)                # loop back inside this function
                    elif inblk(tgt):
                        calls.append(tgt)               # tail call: its own function
                    break
                if op == 3:                              # jal
                    tgt = ((pc + 4) & 0xF0000000) | ((w & 0x3FFFFFF) << 2)
                    calls.append(tgt)
                    visited.add(pc + 4)
                    pc += 8
                    continue
                if op == 0 and f == 8:                   # jr
                    visited.add(pc + 4)
                    rs = (w >> 21) & 31
                    if rs != 31:
                        # jump table: find lui/lw before
                        base = None
                        k = (pc - VBASE) >> 2
                        for j in range(k - 1, max(k - 16, -1), -1):
                            v = ws[j]
                            if (v >> 26) == 15:
                                base = (v & 0xFFFF) << 16
                                lwoff = None
                                for j2 in range(j + 1, k):
                                    v2 = ws[j2]
                                    if (v2 >> 26) == 35:
                                        o = v2 & 0xFFFF
                                        lwoff = o - 0x10000 if o >= 0x8000 else o
                                    if (v2 >> 26) in (9, 13) and ((v2 >> 16) & 31) == ((v >> 16) & 31):
                                        o = v2 & 0xFFFF
                                        if (v2 >> 26) == 9 and o >= 0x8000:
                                            o -= 0x10000
                                        base = (base + o) & 0xFFFFFFFF
                                if lwoff is not None:
                                    base = (base + lwoff) & 0xFFFFFFFF
                                break
                        if base is not None and inblk(base):
                            t = base
                            n = 0
                            while inblk(t) and n < 512 and inblk(W(t)) and valid(W(W(t))) :
                                (work if W(t) >= st else calls).append(W(t))      # a table may name code before this function (AI.CUSTOM_COMMANDS)
                                t += 4
                                n += 1
                                if t in labels and n > 0 and not labels[t].startswith(labels.get(base, '\0')[:1]):
                                    pass
                    break
                if op == 0 and f == 9:                   # jalr
                    visited.add(pc + 4)
                    pc += 8
                    continue
                pc += 4
        if not ok or len(visited) < 2:
            bad.append(st)
            continue
        done[st] = (min(visited), max(visited) + 4, visited)
        for c in calls:
            if inblk(c) and c not in done:
                queue.append(c)
                seeds.setdefault(c, 'call')

    # --- overlapping descents: split at hard call targets (jal/j from elsewhere), merge the rest
    hard = {ad for ad, why in seeds.items() if why in ('vanilla-call', 'call') and ad in done and ad not in nosplit}
    items = sorted((v[0], v[1], k) for k, v in done.items())
    funcs = []
    for lo, e, k in items:
        if funcs and lo == funcs[-1][0]:
            funcs[-1][1] = max(funcs[-1][1], e)
        elif funcs and lo < funcs[-1][1] and not (k in hard or lo in hard):
            funcs[-1][1] = max(funcs[-1][1], e)
        else:
            funcs.append([lo, e, k])
    hs = sorted({lo for lo, e, k in funcs if k in hard})
    import bisect
    for f in funcs:
        i = bisect.bisect_right(hs, f[0])
        if i < len(hs) and hs[i] < f[1]:
            f[1] = hs[i]                         # a call target inside: the function stops there
    # a function runs through its trailing delay slot; keep nop padding out
    used = set()
    out = ['[[section]]', 'name = "remix"', 'rom = 0x%X' % RBASE, 'vram = 0x%X' % VBASE, 'size = 0x%X' % size, 'functions = [']
    for lo, e, k in funcs:
        nm = labels.get(lo) or 'func_%08X' % lo
        nm = re.sub(r'[^A-Za-z0-9_]', '_', nm)
        if nm in used:
            nm += '_%08X' % lo
        used.add(nm)
        out.append('  { name = "%s", vram = 0x%X, size = 0x%X },' % (nm, lo, e - lo))
    out.append(']\n')
    # extra starts in vanilla code split the function that contains them
    def split_vanilla(txt, ad):
        def rep(m):
            nm, v, sz = m.group(1), int(m.group(2), 16), int(m.group(3), 16)
            if v < ad < v + sz:
                return '{ name = "%s", vram = 0x%X, size = 0x%X },\n  { name = "%s_s%08X", vram = 0x%X, size = 0x%X },' % (nm, v, ad - v, nm, ad, ad, v + sz - ad)
            return m.group(0)
        return re.sub(r'\{ name = "([^"]+)", vram = (0x[0-9A-F]+), size = (0x[0-9A-F]+) \},', rep, txt)
    for ad in extra:
        if not inblk(ad):
            toml_txt = split_vanilla(toml_txt, ad)
    for ad, sec in scoped:
        m = re.search(r'\[\[section\]\]\s*name = "%s"\n.*?(?=\[\[section\]\]|\Z)' % re.escape(sec), toml_txt, re.S)
        if m:
            hm = re.search(r'rom = (0x[0-9A-Fa-f]+)\s*vram = (0x[0-9A-Fa-f]+)', m.group(0))
            ro = int(hm.group(1), 16) + ad - int(hm.group(2), 16) - 4
            pw = int.from_bytes(rom[ro:ro + 4], 'big') if 0 <= ro < len(rom) else 0
            op, fn, rs = pw >> 26, pw & 63, (pw >> 21) & 31
            # the instruction before a new start must not have a delay slot (the start would cut a branch from its slot)
            if op in (1, 2, 3, 4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17) or (op == 0 and fn in (8, 9)) or (op == 0x11 and rs == 8):
                continue
            toml_txt = toml_txt[:m.start()] + split_vanilla(m.group(0), ad) + toml_txt[m.end():]
    # replace an existing remix section
    toml_txt = re.sub(r'\[\[section\]\]\s*name = "remix".*?\]\n', '', toml_txt, flags=re.S)
    # Remix's boot hook (`j 0x80000438` from syMainThread5) enters the middle of the entry function: split it there
    toml_txt = toml_txt.replace('{ name = "entry", vram = 0x80000400, size = 0x60 },',
                                '{ name = "entry", vram = 0x80000400, size = 0x38 },\n  { name = "remix_boot_hook", vram = 0x80000438, size = 0x28 },')
    open(a.toml, 'w').write(toml_txt.rstrip('\n') + '\n\n' + '\n'.join(out))
    have = {lo for lo, _, _ in funcs}
    lost = ['%08X' % x for x in extra if inblk(x) and x not in have]
    if lost: print('WARNING: requested function starts missing:', ' '.join(lost), file=sys.stderr); open('/tmp/lost_starts.txt', 'w').write('\n'.join(lost))
    print('seeds', len(seeds), 'descents ok', len(done), 'rejected', len(bad), 'functions', len(funcs),
          'code bytes', sum(e - lo for lo, e, _ in funcs))


if __name__ == '__main__':
    main()
