#!/usr/bin/env python3
"""Diagnostic: log every syMallocSet result (heap struct, size, result, host caller) into the alloc ring, and report an allocation
that overlaps the previous one from the same heap."""
import glob, sys
d = sys.argv[1]
old = """L_80006D48:
    // 0x80006D48: or          $v0, $v1, $zero
    ctx->r2 = ctx->r3 | 0;"""
new = """L_80006D48:
    { extern void remix_alloc_note(unsigned,unsigned,unsigned,unsigned); extern void arm_log(const char*, ...);
      static uint32_t last_end[4], last_heap[4]; static int nov = 0; int hi_ = -1;
      for (int q = 0; q < 4; q++) if (last_heap[q] == (uint32_t)ctx->r7 || last_heap[q] == 0) { hi_ = q; last_heap[q] = (uint32_t)ctx->r7; break; }
      remix_alloc_note((unsigned)ctx->r5, (unsigned)ctx->r7, (unsigned)ctx->r3, (unsigned)(uintptr_t)__builtin_return_address(0));
      if (hi_ >= 0) {
        if ((uint32_t)ctx->r3 < last_end[hi_] && nov++ < 8) arm_log("GUARD: overlapping alloc heap %08x ptr %08x size %x prev end %08x heap ptr now %08x end %08x host ra %p\\n", (unsigned)ctx->r7, (unsigned)ctx->r3, (unsigned)ctx->r5, last_end[hi_], (unsigned)MEM_W(0xC, ctx->r7), (unsigned)MEM_W(0x8, ctx->r7), __builtin_return_address(0));
        last_end[hi_] = (uint32_t)ctx->r3 + (uint32_t)ctx->r5; } }
    // 0x80006D48: or          $v0, $v1, $zero
    ctx->r2 = ctx->r3 | 0;"""
for f in glob.glob(d + '/funcs_*.c'):
    s = open(f).read()
    if old in s and 'GUARD: overlapping alloc' not in s:
        open(f, 'w').write(s.replace(old, new, 1)); print('patched', f)
