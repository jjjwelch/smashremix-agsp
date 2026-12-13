#!/usr/bin/env python3
"""The game waits for BGM to stop with `while (syAudioCheckBGMPlaying(0));` -- a pure busy loop. N64 threads are scheduled cooperatively here
(a thread only gives up the CPU inside OS calls), so the audio thread that would finish stopping the music never runs. Yield while playing."""
import glob, os, re, sys
d = sys.argv[1]; n = 0
pat = re.compile(r'(syAudioCheckBGMPlaying\(rdram, ctx\);\n(?:[^\n]*\n){0,8}?    after_\d+:\n)')
for f in glob.glob(os.path.join(d, 'funcs_*.c')):
    s = open(f).read()
    if 'syAudioCheckBGMPlaying(rdram, ctx);' not in s: continue
    s2, k = pat.subn(lambda m: m.group(1) + '    if (ctx->r2 != 0) yield_self_1ms(rdram);\n', s)
    if k: open(f, 'w').write(s2); n += k
print('fixspin: %d BGM wait loops yield' % n)
