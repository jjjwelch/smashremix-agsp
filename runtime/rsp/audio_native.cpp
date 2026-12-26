// audio_native.cpp -- the game's sound mixing, written as ordinary code instead of the translated RSP program (aspMain.cpp).
// The game builds a list of 8-byte commands per audio frame (load, ADPCM decode, resample, envelope mix, mix, interleave, save). Each works on
// 184-sample blocks in a 4 KB scratch memory laid out as the RSP's data memory was. Results are bit-identical to aspMain; tools/asptest checks that
// on recorded tasks. Scratch memory here holds host-order 16-bit samples, so sample n of a block is simply mem[n].
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include "audio_native.h"
#if defined(__ARM_NEON)
#include <arm_neon.h>
#define NEON 1
#endif

namespace {
alignas(16) int16_t mem[0x800 + 16];             // 0x000 constants (unused here), 0x3F0 ADPCM book, 0x4F0.. sample buffers, 0xFA0 state
enum { BOOK = 0x3F0, BUF = 0x4F0, BUF2 = 0x660, DRY_L = 0x9D0, DRY_R = 0xB40, WET_L = 0xCB0, WET_R = 0xE20, ST = 0xFA0, BLOCK = 184 };
int16_t k_ramp[8], k_lut[256 + 16];              // envelope start ramp (0xA0) and resampling filter (0xB0) out of the microcode's data
uint32_t consts_from = 0;
uint32_t loop_addr = 0;

inline int16_t* at(uint32_t a) { return mem + ((a & 0xFFF) >> 1); }
inline uint8_t& byte_at(uint32_t a) { return ((uint8_t*)mem)[(a & 0xFFF) ^ 1]; }
inline int16_t sat16(int64_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }
inline int16_t mulr(int16_t a, int16_t b) { return sat16(((int64_t)a * b * 2 + 0x8000) >> 16); }

// RDRAM keeps 32-bit words in host order: the two halfwords of a word are swapped compared with the scratch memory
void load(const uint8_t* rdram, uint32_t m, uint32_t a, uint32_t n) {
    a &= 0xFFFFF8; m &= 0xFFF; if (m + n > 0x1000) n = 0x1000 - m;
    uint32_t i = 0;
    if (!(m & 1)) {
        int16_t* d = mem + (m >> 1); const uint8_t* s = rdram + a;
#if NEON
        for (; i + 16 <= n; i += 16) vst1q_s16(d + i / 2, vrev32q_s16(vld1q_s16((const int16_t*)(s + i))));
#endif
        for (; i + 2 <= n; i += 2) d[i / 2] = *(const int16_t*)(s + (i ^ 2));
    }
    for (; i < n; i++) byte_at(m + i) = rdram[(a + i) ^ 3];
}
void save(uint8_t* rdram, uint32_t m, uint32_t a, uint32_t n) {
    a &= 0xFFFFF8; m &= 0xFFF; if (m + n > 0x1000) n = 0x1000 - m;
    uint32_t i = 0;
    if (!(m & 1)) {
        const int16_t* s = mem + (m >> 1); uint8_t* d = rdram + a;
#if NEON
        for (; i + 16 <= n; i += 16) vst1q_s16((int16_t*)(d + i), vrev32q_s16(vld1q_s16(s + i / 2)));
#endif
        for (; i + 2 <= n; i += 2) *(int16_t*)(d + (i ^ 2)) = s[i / 2];
    }
    for (; i < n; i++) rdram[(a + i) ^ 3] = byte_at(m + i);
}

// 4-bit ADPCM: 9 bytes in, 16 samples out, second-order predictor from the book
void adpcm(uint8_t* rdram, uint32_t w0, uint32_t w1) {
    uint32_t flags = w1 >> 28, in = ((w1 >> 12) & 15) + BUF, out = (w1 & 0xFFF) + BUF, state = w0 & 0xFFFFFF;
    int n = (w1 >> 16) & 0xFFF;
    if (flags & 1) memset(at(out), 0, 32); else load(rdram, out, (flags & 2) ? loop_addr : state, 32);
    int16_t* o = at(out);
    int32_t l1 = o[14], l2 = o[15]; o += 16;
    for (; n > 0; n -= 32, in += 9, o += 16) {
        uint8_t h = byte_at(in); int sh = 12 - (h >> 4); if (sh < 0) sh = 0;
        const int16_t *b0 = at(BOOK) + (h & 15) * 16, *b1 = b0 + 8;
        for (int half = 0; half < 2; half++) {
            int16_t e[8];
            for (int i = 0; i < 4; i++) { uint8_t b = byte_at(in + 1 + half * 4 + i); e[i * 2] = (int16_t)((int16_t)((b & 0xF0) << 8) >> sh); e[i * 2 + 1] = (int16_t)((int16_t)((b & 15) << 12) >> sh); }
            int16_t* d = o + half * 8;
#if NEON
            int16x8_t B0 = vld1q_s16(b0), B1 = vld1q_s16(b1), E = vld1q_s16(e), Z = vdupq_n_s16(0);
            int32x4_t lo = vshll_n_s16(vget_low_s16(E), 11), hi = vshll_n_s16(vget_high_s16(E), 11);
            lo = vmlal_n_s16(lo, vget_low_s16(B0), (int16_t)l1); hi = vmlal_n_s16(hi, vget_high_s16(B0), (int16_t)l1);
            lo = vmlal_n_s16(lo, vget_low_s16(B1), (int16_t)l2); hi = vmlal_n_s16(hi, vget_high_s16(B1), (int16_t)l2);
            // earlier samples of this half feed the later ones through the second book row, shifted along
#define TAP(k) { int16x8_t s = vextq_s16(Z, B1, 7 - (k)); if ((k) < 3) lo = vmlal_lane_s16(lo, vget_low_s16(s), (k) < 4 ? vget_low_s16(E) : vget_high_s16(E), (k) & 3); hi = vmlal_lane_s16(hi, vget_high_s16(s), (k) < 4 ? vget_low_s16(E) : vget_high_s16(E), (k) & 3); }
            TAP(0) TAP(1) TAP(2) TAP(3) TAP(4) TAP(5) TAP(6)
#undef TAP
            vst1q_s16(d, vcombine_s16(vqshrn_n_s32(lo, 11), vqshrn_n_s32(hi, 11)));
#else
            for (int i = 0; i < 8; i++) {
                int64_t a = (int64_t)b0[i] * l1 + (int64_t)b1[i] * l2 + (int64_t)e[i] * 2048;
                for (int j = 0; j < i; j++) a += (int64_t)b1[i - 1 - j] * e[j];
                d[i] = sat16((int32_t)a >> 11);
            }
#endif
            l1 = d[6]; l2 = d[7];
        }
    }
    save(rdram, (uint32_t)((uint8_t*)(o - 16) - (uint8_t*)mem), state, 32);
}

// 4-tap polyphase resampler, 64 phases
void resample(uint8_t* rdram, uint32_t w0, uint32_t w1) {
    uint32_t state = w0 & 0xFFFFFF, in = ((w1 >> 2) & 0xFFF) + BUF - 8, pitch = (w1 >> 14) & 0xFFFF;
    int16_t* st = at(ST); int16_t* src = at(in); int16_t* d = at((w1 & 3) ? BUF2 : BUF);
    uint32_t pos = 0;
    if (w1 >> 30) memset(src, 0, 8);
    else { load(rdram, ST, state, 16); memcpy(src, st, 8); pos = (uint16_t)st[4]; }
    const uint32_t step = pitch * 2;
    for (int n = BLOCK / 8; n > 0; n--, d += 8) {
        int16_t t[8];
        for (int i = 0; i < 8; i++, pos += step) {
            const int16_t* s = src + (int32_t)(pos >> 16); const int16_t* f = k_lut + ((pos & 0xFFFF) >> 10) * 4;
#if NEON
            int16x4_t m = vqrdmulh_s16(vld1_s16(s), vld1_s16(f)); m = vqadd_s16(m, vrev32_s16(m)); m = vqadd_s16(m, vrev64_s16(m)); t[i] = vget_lane_s16(m, 0);
#else
            t[i] = sat16(sat16((int)mulr(s[0], f[0]) + mulr(s[1], f[1])) + (int)sat16((int)mulr(s[2], f[2]) + mulr(s[3], f[3])));
#endif
        }
        memcpy(d, t, 16);
    }
    memcpy(st, src + (int32_t)(pos >> 16), 8); st[4] = (int16_t)(pos & 0xFFFF);
    save(rdram, ST, state, 16);
}

// one block of samples into dry and wet, left and right, with volumes that ramp to a target
void envmix(uint8_t* rdram, uint32_t w0, uint32_t w1) {
    uint32_t state = w1 & 0xFFFFFF; bool init = (w0 >> 16) & 1;
    int16_t* st = at(ST);
    if (!init) load(rdram, ST, state, 0x50);
    const int16_t* v = st + 32;       // 0x40: target L, rate L (hi, lo), target R, rate R (hi, lo), dry, wet
    const int16_t tgt[2] = { v[0], v[3] }, dry = v[6], wet = v[7];
    const int32_t rate[2] = { (int32_t)((uint32_t)(uint16_t)v[1] << 16 | (uint16_t)v[2]), (int32_t)((uint32_t)(uint16_t)v[4] << 16 | (uint16_t)v[5]) };
    const bool down[2] = { v[1] < 0, v[4] < 0 };
    alignas(16) int16_t vh[2][8]; alignas(16) uint16_t vl[2][8];
    if (init) {
        const int16_t vol[2] = { st[40], (int16_t)w0 };
        for (int c = 0; c < 2; c++) for (int i = 0; i < 8; i++) {
            const uint32_t r = (uint16_t)k_ramp[i];
            int64_t a = (int64_t)((r * (uint32_t)(uint16_t)rate[c]) >> 16) + (int64_t)r * (int16_t)(rate[c] >> 16) + ((int64_t)vol[c] << 16);
            int64_t h = a >> 16;
            vh[c][i] = sat16(h); vl[c][i] = h > 32767 ? 0xFFFF : h < -32768 ? 0 : (uint16_t)a;
            vh[c][i] = down[c] ? (vh[c][i] > tgt[c] ? vh[c][i] : tgt[c]) : (vh[c][i] < tgt[c] ? vh[c][i] : tgt[c]);
        }
    } else { memcpy(vh[0], st, 16); memcpy(vl[0], st + 8, 16); memcpy(vh[1], st + 16, 16); memcpy(vl[1], st + 24, 16); }
    const int16_t* in = at(BUF); int16_t* out[4] = { at(DRY_L), at(WET_L), at(DRY_R), at(WET_R) };
#if NEON
    const uint16x8_t rl[2] = { vdupq_n_u16((uint16_t)rate[0]), vdupq_n_u16((uint16_t)rate[1]) };
    const int16x8_t rh[2] = { vdupq_n_s16((int16_t)(rate[0] >> 16)), vdupq_n_s16((int16_t)(rate[1] >> 16)) }, T[2] = { vdupq_n_s16(tgt[0]), vdupq_n_s16(tgt[1]) };
    int16x8_t H[2] = { vld1q_s16(vh[0]), vld1q_s16(vh[1]) }; uint16x8_t L[2] = { vld1q_u16(vl[0]), vld1q_u16(vl[1]) };
    const int32x4_t half = vdupq_n_s32(0x8000);
    for (int n = 0; n < BLOCK / 8; n++) {
        if (n || !init) for (int c = 0; c < 2; c++) {
            uint16x8_t s = vaddq_u16(L[c], rl[c]); int16x8_t carry = vreinterpretq_s16_u16(vcltq_u16(s, rl[c])); L[c] = s;      // -1 where it wrapped
            // hi + rate + carry, saturated once: do it in 32 bits
            int32x4_t a = vsubw_s16(vaddl_s16(vget_low_s16(H[c]), vget_low_s16(rh[c])), vget_low_s16(carry)), b = vsubw_s16(vaddl_s16(vget_high_s16(H[c]), vget_high_s16(rh[c])), vget_high_s16(carry));
            H[c] = vcombine_s16(vqmovn_s32(a), vqmovn_s32(b));
            H[c] = down[c] ? vmaxq_s16(H[c], T[c]) : vminq_s16(H[c], T[c]);
        }
        const int16x8_t S = vld1q_s16(in + n * 8);
        for (int k = 0; k < 4; k++) {
            int16x8_t g = vqrdmulhq_n_s16(H[k >> 1], (k & 1) ? wet : dry); int16_t* p = out[k] + n * 8; int16x8_t d = vld1q_s16(p);
            int32x4_t a = vqdmlal_s16(vaddq_s32(vqdmull_n_s16(vget_low_s16(d), 0x7FFF), half), vget_low_s16(S), vget_low_s16(g));
            int32x4_t b = vqdmlal_s16(vaddq_s32(vqdmull_n_s16(vget_high_s16(d), 0x7FFF), half), vget_high_s16(S), vget_high_s16(g));
            vst1q_s16(p, vcombine_s16(vshrn_n_s32(a, 16), vshrn_n_s32(b, 16)));
        }
    }
    vst1q_s16(vh[0], H[0]); vst1q_s16(vh[1], H[1]); vst1q_u16(vl[0], L[0]); vst1q_u16(vl[1], L[1]);
#else
    for (int n = 0; n < BLOCK / 8; n++) {
        if (n || !init) for (int c = 0; c < 2; c++) for (int i = 0; i < 8; i++) {
            uint32_t s = (uint32_t)vl[c][i] + (uint16_t)rate[c]; vl[c][i] = (uint16_t)s;
            int16_t h = sat16((int64_t)vh[c][i] + (int16_t)(rate[c] >> 16) + (s >> 16));
            vh[c][i] = down[c] ? (h > tgt[c] ? h : tgt[c]) : (h < tgt[c] ? h : tgt[c]);
        }
        for (int k = 0; k < 4; k++) for (int i = 0; i < 8; i++) {
            int16_t g = mulr(vh[k >> 1][i], (k & 1) ? wet : dry); int16_t* p = out[k] + n * 8 + i;
            *p = sat16(((int64_t)*p * 0x7FFF * 2 + 0x8000 + (int64_t)in[n * 8 + i] * g * 2) >> 16);
        }
    }
#endif
    memcpy(st, vh[0], 16); memcpy(st + 8, vl[0], 16); memcpy(st + 16, vh[1], 16); memcpy(st + 24, vl[1], 16);
    save(rdram, ST, state, 0x50);
}

void mix(uint32_t w0, uint32_t w1) {
    const int16_t g = (int16_t)w0; const int16_t* s = at((w1 >> 16) + BUF); int16_t* d = at((w1 & 0xFFFF) + BUF);
#if NEON
    const int32x4_t half = vdupq_n_s32(0x8000);
    for (int n = 0; n < BLOCK; n += 8) {
        int16x8_t D = vld1q_s16(d + n), S = vld1q_s16(s + n);
        int32x4_t a = vqdmlal_n_s16(vaddq_s32(vqdmull_n_s16(vget_low_s16(D), 0x7FFF), half), vget_low_s16(S), g);
        int32x4_t b = vqdmlal_n_s16(vaddq_s32(vqdmull_n_s16(vget_high_s16(D), 0x7FFF), half), vget_high_s16(S), g);
        vst1q_s16(d + n, vcombine_s16(vshrn_n_s32(a, 16), vshrn_n_s32(b, 16)));
    }
#else
    for (int n = 0; n < BLOCK; n++) d[n] = sat16(((int64_t)d[n] * 0x7FFF * 2 + 0x8000 + (int64_t)s[n] * g * 2) >> 16);
#endif
}

void interleave() {
    const int16_t *l = at(DRY_L), *r = at(DRY_R); int16_t* d = at(BUF);
#if NEON
    for (int n = 0; n < BLOCK; n += 8) { int16x8x2_t v = { { vld1q_s16(l + n), vld1q_s16(r + n) } }; vst2q_s16(d + n * 2, v); }
#else
    for (int n = 0; n < BLOCK; n++) { d[n * 2] = l[n]; d[n * 2 + 1] = r[n]; }
#endif
}
}  // namespace

int audio_native_run(uint8_t* rdram, uint32_t data, uint32_t list, uint32_t bytes) {
    data &= 0xFFFFF8; list &= 0xFFFFF8;
    auto rd16 = [&](uint32_t a) { return *(const int16_t*)(rdram + (a ^ 2)); };
    static uint8_t op_of[64];
    if (consts_from != data) {
        // the microcode's jump table tells which command number does what; its data holds the ramp and the filter
        static const uint16_t where[] = { 0x10EC, 0x119C, 0x11C8, 0x1208, 0x1248, 0x127C, 0x12D4, 0x1348, 0x1384, 0x139C, 0x17EC, 0x1A64, 0x1C84, 0x12B0 };
        for (int i = 0; i < 16; i++) { op_of[i] = 255; for (int k = 0; k < 14; k++) if (((uint16_t)rd16(data + i * 2) | 0x1000) == where[k]) op_of[i] = (uint8_t)k; }
        for (int i = 0; i < 8; i++) k_ramp[i] = rd16(data + 0xA0 + i * 2);
        for (int i = 0; i < 256; i++) k_lut[i] = rd16(data + 0xB0 + i * 2);
        consts_from = data;
    }
    for (uint32_t p = list, e = list + bytes; p < e; p += 8) {
        const uint32_t w0 = *(const uint32_t*)(rdram + p), w1 = *(const uint32_t*)(rdram + p + 4), op = w0 >> 24;
        if (op > 15 || op_of[op] == 255) return (int)(p - list) + 1;
        switch (op_of[op]) {
        case 0: break;
        case 1: { uint32_t a = (w0 & 0xFFFF) + BUF; int n = (int)(w1 & 0xFFFF); n = n <= 16 ? 16 : (n + 15) & ~15; if (a + n > 0x1000) n = 0x1000 - a; for (int i = 0; i < n; i++) byte_at(a + i) = 0; break; }
        case 2: if (uint32_t n = (w0 >> 12) & 0xFFF) load(rdram, (w0 & 0xFFF) + BUF, w1 & 0xFFFFFF, n); break;
        case 3: if (uint32_t n = (w0 >> 12) & 0xFFF) save(rdram, (w0 & 0xFFF) + BUF, w1 & 0xFFFFFF, n); break;
        case 4: load(rdram, BOOK, w1 & 0xFFFFFF, w0 & 0xFFFF); break;
        case 5: {
            int16_t* s = at(ST); uint32_t f = w0 >> 16;
            if (!(f & 4)) { s[32] = (int16_t)w0; s[33] = (int16_t)(w1 >> 16); s[34] = (int16_t)w1; }
            else if (!(f & 2)) { s[35] = (int16_t)w0; s[36] = (int16_t)(w1 >> 16); s[37] = (int16_t)w1; }
            else { s[40] = (int16_t)w0; s[38] = (int16_t)(w1 >> 16); s[39] = (int16_t)w1; }
            break; }
        case 6: interleave(); break;
        case 7: {
            uint32_t s = (w0 & 0xFFFF) + BUF, d = (w1 >> 16) + BUF; int n = (int)(w1 & 0xFFFF);
            do { uint8_t t[16]; for (int i = 0; i < 16; i++) t[i] = byte_at(s + i); for (int i = 0; i < 16; i++) byte_at(d + i) = t[i]; s += 16; d += 16; n -= 16; } while (n > 0);
            break; }
        case 8: loop_addr = w1 & 0xFFFFFF; break;
        case 9: adpcm(rdram, w0, w1); break;
        case 10: resample(rdram, w0, w1); break;
        case 11: envmix(rdram, w0, w1); break;
        case 12: mix(w0, w1); break;
        case 13: at(ST)[37] = (int16_t)w1; break;      // command 14's table entry lands in the middle of the volume command: one store
        }
    }
    return 0;
}

void audio_native_reset() { memset(mem, 0, sizeof mem); loop_addr = 0; consts_from = 0; }
