// helpers.cpp -- libc/libgultra routines the recompiler replaces with host code (the `_recomp` names).
// RDRAM keeps 32-bit words host-endian, so a byte at address a lives at a ^ 3: copies go word-wise when they can.
#include <cmath>
#include <cstdint>
#include <cstring>
#include "recomp.h"

#define BYTE_AT(addr) MEM_BU(0, (gpr)(int32_t)(addr))
#define SET_BYTE(addr, v) (MEM_B(0, (gpr)(int32_t)(addr)) = (int8_t)(v))
#define WORD_AT(addr) (*(uint32_t*)&MEM_W(0, (gpr)(int32_t)(addr)))

static void copy_bytes(uint8_t* rdram, uint32_t dst, uint32_t src, uint32_t n) {
    if (n == 0 || dst == src) return;
    if (((dst | src | n) & 3) == 0) {
        if (dst < src || dst >= src + n) { for (uint32_t i = 0; i < n; i += 4) WORD_AT(dst + i) = WORD_AT(src + i); }
        else { for (uint32_t i = n; i; i -= 4) WORD_AT(dst + i - 4) = WORD_AT(src + i - 4); }
        return;
    }
    if (dst < src || dst >= src + n) { for (uint32_t i = 0; i < n; i++) SET_BYTE(dst + i, BYTE_AT(src + i)); }
    else { for (uint32_t i = n; i; i--) SET_BYTE(dst + i - 1, BYTE_AT(src + i - 1)); }
}

extern "C" {

void memcpy_recomp(uint8_t* rdram, recomp_context* ctx) {
    copy_bytes(rdram, (uint32_t)ctx->r4, (uint32_t)ctx->r5, (uint32_t)ctx->r6);
    ctx->r2 = ctx->r4;
}
void bcopy_recomp(uint8_t* rdram, recomp_context* ctx) {   // bcopy(src, dst, n)
    copy_bytes(rdram, (uint32_t)ctx->r5, (uint32_t)ctx->r4, (uint32_t)ctx->r6);
}
void bzero_recomp(uint8_t* rdram, recomp_context* ctx) {
    uint32_t p = (uint32_t)ctx->r4, n = (uint32_t)ctx->r5;
    if (((p | n) & 3) == 0) { for (uint32_t i = 0; i < n; i += 4) WORD_AT(p + i) = 0; }
    else { for (uint32_t i = 0; i < n; i++) SET_BYTE(p + i, 0); }
}
void strlen_recomp(uint8_t* rdram, recomp_context* ctx) {
    uint32_t p = (uint32_t)ctx->r4, n = 0;
    while (BYTE_AT(p + n)) n++;
    ctx->r2 = n;
}
void strchr_recomp(uint8_t* rdram, recomp_context* ctx) {
    uint32_t p = (uint32_t)ctx->r4;
    uint8_t c = (uint8_t)ctx->r5;
    for (;; p++) {
        uint8_t b = BYTE_AT(p);
        if (b == c) { ctx->r2 = (int32_t)p; return; }
        if (b == 0) { ctx->r2 = 0; return; }
    }
}
void sinf_recomp(uint8_t*, recomp_context* ctx) { ctx->f0.fl = sinf(ctx->f12.fl); }
void sqrtf_recomp(uint8_t*, recomp_context* ctx) { ctx->f0.fl = sqrtf(ctx->f12.fl); }

// ldiv(numer, denom) -> {quot, rem}, returned through the pointer in $a0
void ldiv_recomp(uint8_t* rdram, recomp_context* ctx) {
    uint32_t out = (uint32_t)ctx->r4;
    int32_t n = (int32_t)ctx->r5, d = (int32_t)ctx->r6;
    int32_t q = d ? (d == -1 ? (int32_t)(0u - (uint32_t)n) : n / d) : 0;
    int32_t r = d ? (d == -1 ? 0 : n % d) : 0;
    WORD_AT(out) = (uint32_t)q;
    WORD_AT(out + 4) = (uint32_t)r;
    ctx->r2 = ctx->r4;
}
// lldiv(numer, denom): out pointer in $a0, numer in $a2:$a3, denom on the stack (16($sp) hi, 20($sp) lo)
void lldiv_recomp(uint8_t* rdram, recomp_context* ctx) {
    uint32_t out = (uint32_t)ctx->r4;
    int64_t n = ((int64_t)(int32_t)ctx->r6 << 32) | (uint32_t)ctx->r7;
    uint32_t sp = (uint32_t)ctx->r29;
    int64_t d = ((int64_t)(int32_t)WORD_AT(sp + 16) << 32) | WORD_AT(sp + 20);
    int64_t q = 0, r = 0;
    if (d && !(n == INT64_MIN && d == -1)) { q = n / d; r = n % d; }
    WORD_AT(out) = (uint32_t)((uint64_t)q >> 32); WORD_AT(out + 4) = (uint32_t)q;
    WORD_AT(out + 8) = (uint32_t)((uint64_t)r >> 32); WORD_AT(out + 12) = (uint32_t)r;
    ctx->r2 = ctx->r4;
}
// signed 64-bit remainder: ($a0:$a1) % ($a2:$a3) -> $v0:$v1
void __ll_rem_recomp(uint8_t*, recomp_context* ctx) {
    int64_t a = ((int64_t)(int32_t)ctx->r4 << 32) | (uint32_t)ctx->r5;
    int64_t b = ((int64_t)(int32_t)ctx->r6 << 32) | (uint32_t)ctx->r7;
    int64_t r = (b && !(a == INT64_MIN && b == -1)) ? a % b : 0;
    ctx->r2 = (int32_t)((uint64_t)r >> 32);
    ctx->r3 = (int32_t)r;
}
// the controller pak address CRC: 5 bits over the 11-bit address
void __osContAddressCrc_recomp(uint8_t*, recomp_context* ctx) {
    uint32_t addr = (uint32_t)ctx->r4, crc = 0;
    for (int i = 10; i >= 0; i--) {
        uint32_t x = ((addr >> i) & 1) ^ ((crc >> 4) & 1);
        crc = (crc << 1) & 0x1F;
        if (x) crc ^= 0x15;
    }
    for (int i = 0; i < 5; i++) {
        uint32_t x = (crc >> 4) & 1;
        crc = (crc << 1) & 0x1F;
        if (x) crc ^= 0x15;
    }
    ctx->r2 = crc;
}
void __osSetWatchLo_recomp(uint8_t*, recomp_context*) {}

}
