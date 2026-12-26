// asptest FILE...: run recorded audio tasks (REMIX_ASPDUMP) through the translated microcode and through rsp/audio_native.cpp, compare RDRAM, time both
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "librecomp/rsp.hpp"
#include "../../runtime/rsp/audio_native.h"
uint8_t dmem[0x1000]; uint16_t rspReciprocals[512], rspInverseSquareRoots[512];
RspExitReason aspMain(uint8_t* rdram, uint32_t ucode_addr);
int main(int c, char** v) {
    const size_t N = 8 << 20; std::vector<uint8_t> a(N + 4096), b(N + 4096); int bad = 0; double ta = 0, tb = 0; long cnt[16] = {0};
    using clk = std::chrono::steady_clock;
    for (int k = 1; k < c; k++) {
        FILE* f = fopen(v[k], "rb"); if (!f) continue; OSTask t; if (fread(&t, sizeof t, 1, f) != 1 || fread(a.data(), 1, N, f) != N) { fclose(f); continue; } fclose(f);
        b = a; memset(dmem, 0, sizeof dmem); audio_native_reset();
        for (uint32_t p = 0; p < t.t.data_size; p += 8) cnt[(*(uint32_t*)(a.data() + (t.t.data_ptr & 0xFFFFF8) + p) >> 24) & 15]++;
        std::vector<uint8_t> save = a; const int R = 5; int rc = 0;
        for (int r = 0; r < R; r++) {
            a = save; b = save; memset(dmem, 0, sizeof dmem); audio_native_reset();
            auto t0 = clk::now(); memcpy(&dmem[0xFC0], &t, sizeof t); dma_rdram_to_dmem(a.data(), 0, t.t.ucode_data, 0xF80 - 1); aspMain(a.data(), t.t.ucode);
            auto t1 = clk::now(); rc = audio_native_run(b.data(), t.t.ucode_data, t.t.data_ptr, t.t.data_size); auto t2 = clk::now();
            ta += std::chrono::duration<double>(t1 - t0).count() / R; tb += std::chrono::duration<double>(t2 - t1).count() / R;
        }
        size_t d = 0, first = 0; int mx = 0; for (size_t i = 0; i < N; i += 2) { int x = *(int16_t*)&a[i], y = *(int16_t*)&b[i]; if (x != y) { if (!d++) first = i; if (abs(x - y) > mx) mx = abs(x - y); } }
        if (d || rc) { bad++; if (bad < 12) printf("%s: rc %d, %zu samples differ, first at %06zx, largest difference %d\n", v[k], rc, d, first, mx); }
    }
    printf("%d of %d tasks differ; translated %.3f ms, native %.3f ms per task; commands:", bad, c - 1, ta * 1e3 / (c - 1), tb * 1e3 / (c - 1));
    for (int i = 0; i < 16; i++) printf(" %ld", cnt[i]); printf("\n"); return bad != 0;
}
