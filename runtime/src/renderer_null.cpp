#include <atomic>
// renderer_null.cpp -- takes the display lists and draws nothing; for bring-up and headless runs.
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <unistd.h>
#include "renderer.h"
extern "C" {
#include "arm_glue.h"
}
extern std::atomic<int> g_pres_n;
using namespace ultramodern::renderer;
namespace {
class NullRenderer : public RendererContext {
public:
    NullRenderer(uint8_t* r) : rdram(r) { setup_result = SetupResult::Success; chosen_api = GraphicsApi::Auto; }
    bool valid() override { return true; }
    bool update_config(const GraphicsConfig&, const GraphicsConfig&) override { return true; }
    void enable_instant_present() override {}
    void send_dl(const OSTask* t) override {
        dls++;
        slow(0); slow_new = true;
        // REMIX_VILOG=1: what is drawn to and what the video interface shows, as the real renderer's present logic sees it
        if (getenv("REMIX_VILOG")) {
            uint32_t seg[16] = {0}, ti = 0, tw = 0; std::vector<Ref> R; walk((uint32_t)t->t.data_ptr, seg, R, 0, ti, tw);
            int k = -1; for (int i = 0; i < 4; i++) if (fb[i] == seg[15]) k = i;
            if (k < 0) { k = nfb++ & 3; fb[k] = seg[15]; arm_log("VI: list %u draws to a new frame buffer %06x\n", dls, seg[15]); }
            drawn[k] = dls;
        }
        static int rms = getenv("REMIX_RACE") ? atoi(getenv("REMIX_RACE")) : 0; if (rms) race(t, rms);
        // REMIX_DUMP=n[,n..]: write RDRAM and the display list address at those display lists (for the off-line renderer test)
        const char* d = getenv("REMIX_DUMP");
        if (d) for (const char* q = d; *q; ) { char* e; long n = strtol(q, &e, 10), n2 = n, st = 1; if (e == q) break; if (*e == '-') n2 = strtol(e + 1, &e, 10); if (*e == '/') st = strtol(e + 1, &e, 10);      // n, n-m or n-m/step
            if ((long)dls >= n && (long)dls <= n2 && ((long)dls - n) % st == 0) { n = dls;
            char fn[64]; snprintf(fn, sizeof fn, "dump_%ld.bin", n); FILE* f = fopen(fn, "wb");
            if (f) { uint32_t a = (uint32_t)t->t.data_ptr; fwrite(&a, 4, 1, f); fwrite(rdram, 1, 16 << 20, f); fclose(f); arm_log("dumped %s dl=%08x\n", fn, a); } }
            q = *e ? e + 1 : e; }
    }
    // REMIX_RACE=ms: hash everything the display list refers to, wait that long (as a slow GPU would take), hash again and log what the game
    // overwrote before it was told the list is finished.
    struct Ref { uint32_t a, n; int kind; uint32_t h; uint32_t v[4]; };
    uint32_t hsh(uint32_t a, uint32_t n) const { uint32_t h = 1; a &= 0xFFFFFC; for (uint32_t i = 0; i < n && a + i < 0xFFFFFC; i += 4) h = (h ^ *(const uint32_t*)(rdram + a + i)) * 16777619u; return h; }
    void walk(uint32_t a, uint32_t* seg, std::vector<Ref>& R, int depth, uint32_t& timg, uint32_t& tw) {
        auto ph = [&](uint32_t x) { return (seg[(x >> 24) & 15] + (x & 0xFFFFFF)) & 0xFFFFFF; };
        uint32_t p = ph(a), st = p;
        for (int g = 0; g < 60000; g++, p += 8) {
            uint32_t w0 = *(uint32_t*)(rdram + (p & 0xFFFFFC)), w1 = *(uint32_t*)(rdram + ((p + 4) & 0xFFFFFC));
            switch (w0 >> 24) {
            case 0xDF: R.push_back({st, p + 8 - st, 0, 0}); return;
            case 0xDE: if ((w0 >> 16) & 255) { R.push_back({st, p + 8 - st, 0, 0}); p = ph(w1) - 8; st = p + 8; } else if (depth < 12) walk(w1, seg, R, depth + 1, timg, tw); break;
            case 0x01: R.push_back({ph(w1), ((w0 >> 12) & 255) * 16, 1, 0}); break;
            case 0xDA: R.push_back({ph(w1), 64, 2, 0}); break;
            case 0xDC: R.push_back({ph(w1), 16, 3, 0}); break;
            case 0xDB: if (((w0 >> 16) & 255) == 6) seg[((w0 & 0xFFFF) >> 2) & 15] = w1 & 0xFFFFFF; break;
            case 0xFD: timg = ph(w1); tw = (((w0 & 0xFFF) + 1) * (4 << ((w0 >> 19) & 3))) / 8; break;
            case 0xF3: R.push_back({timg, (((w1 >> 12) & 0xFFF) + 1) * 2, 4, 0}); break;
            case 0xF4: R.push_back({timg + (((w0 & 0xFFF) >> 2) * tw), ((((w1 & 0xFFF) - (w0 & 0xFFF)) >> 2) + 1) * tw, 4, 0}); break;
            case 0xF0: R.push_back({timg, (((w1 >> 14) & 0x3FF) + 1) * 2, 5, 0}); break;
            case 0xE4: case 0xE5: p += 16; break;
            }
        }
    }
    void race(const OSTask* t, int ms) {
        static const char* nm[] = {"commands", "vertices", "matrix", "light/view", "texture", "palette"};
        uint32_t seg[16] = {0}, ti = 0, tw = 0; std::vector<Ref> R; walk((uint32_t)t->t.data_ptr, seg, R, 0, ti, tw);
        for (auto& r : R) { r.h = hsh(r.a, r.n); if (r.kind == 3) for (int i = 0; i < 4; i++) r.v[i] = *(const uint32_t*)(rdram + (r.a & 0xFFFFFC) + i * 4); }
        usleep(ms * 1000);
        int bad[6] = {0}; uint32_t first[6] = {0};
        for (auto& r : R) if (hsh(r.a, r.n) != r.h) { if (!bad[r.kind]++) first[r.kind] = r.a; if (r.kind == 3 && race_bad < 60) { const uint32_t* q = (const uint32_t*)(rdram + (r.a & 0xFFFFFC)); arm_log("RACE light/view %06x: %08x %08x %08x %08x -> %08x %08x %08x %08x\n", r.a, r.v[0], r.v[1], r.v[2], r.v[3], q[0], q[1], q[2], q[3]); } }
        int tot = 0; for (int k = 0; k < 6; k++) tot += bad[k];
        race_frames++; if (tot) { race_bad++; if (race_bad < 60) { arm_log("RACE dl %u:", dls); for (int k = 0; k < 6; k++) if (bad[k]) arm_log(" %d %s (first %06x)", bad[k], nm[k], first[k]); arm_log("\n"); } }
        if (race_frames % 500 == 0) arm_log("RACE summary: %d of %d display lists overwritten while in use\n", race_bad, race_frames);
    }
    // REMIX_SLOW=a,b: take a ms for every display list and b ms to show every new picture, like the console does
    uint32_t slow_o = 0; bool slow_new = false;
    void slow(int k) {
        static int ms[2] = { -1, -1 };
        if (ms[0] < 0) { ms[0] = ms[1] = 0; if (const char* e = getenv("REMIX_SLOW")) sscanf(e, "%d,%d", &ms[0], &ms[1]); }
        if (ms[k]) usleep(ms[k] * 1000);
    }
    uint32_t fb[4] = {0}, drawn[4] = {0}, last_v = 0, lat = 0, last_dls = 0; int nfb = 0, last_st = -1, newpics = 0;
    int race_frames = 0, race_bad = 0;
    uint32_t skips = 0;
    void skip_dl(const OSTask*) override { skips++; }
    void send_dummy_workload(uint32_t) override {}
    void update_screen() override {
        g_pres_n++;
        { const uint32_t o = get_vi_regs()->VI_ORIGIN_REG; if (o != slow_o) { slow_o = o; if (slow_new) { slow_new = false; slow(1); } } }
        if (getenv("REMIX_VILOG")) {
            auto* vi = get_vi_regs(); uint32_t o = vi->VI_ORIGIN_REG & 0xFFFFFF; int k = -1;
            for (int i = 0; i < 4; i++) if (fb[i] && o >= fb[i] && o < fb[i] + 2560) k = i;
            const int st = k < 0 ? 2 : vi->VI_H_START_REG == 0 ? 0 : 1; const uint32_t v = k < 0 ? 0 : drawn[k];
            if (st != last_st) { arm_log("VI: present %d state %d origin %06x hstart %08x list %u\n", g_pres_n.load(), st, o, vi->VI_H_START_REG, v); last_st = st; }
            if (st == 1 && v != last_v) { newpics++; lat += dls - v; last_v = v; }
            if (g_pres_n % 600 == 0) { arm_log("VI: %d new pictures in 600 presents, %u lists drawn, shown picture is %.2f lists behind\n", newpics, dls - last_dls, newpics ? (double)lat / newpics : 0.0); newpics = 0; lat = 0; last_dls = dls; }
        }
        // REMIX_POKE="addr(hex) byte from to": write one RDRAM byte at every present in that range (e.g. 800A4AE7 = the 1P stage, to test later stages)
        { static unsigned a = 0, v = 0; static int f0 = 0, f1 = 0; static bool ok = [] { const char* e = getenv("REMIX_POKE"); return e && sscanf(e, "%x %x %d %d", &a, &v, &f0, &f1) == 4; }();
          if (ok && g_pres_n >= f0 && g_pres_n <= f1) rdram[(a & 0xFFFFFF) ^ 3] = (uint8_t)v; }
        if (++frames % 600 == 0) arm_log("null renderer: %u frames, %u display lists, %u left out\n", frames, dls, skips);
        arm_frame_presented();
    }
    void shutdown() override {}
    uint32_t get_display_framerate() const override { return 60; }
    float get_resolution_scale() const override { return 1.0f; }
private:
    uint32_t frames = 0, dls = 0; uint8_t* rdram;
};
}
std::unique_ptr<RendererContext> make_gles_renderer(uint8_t* rdram, WindowHandle);
// the real renderer unless REMIX_NULLGFX is set; with no display (headless, qemu) the null one stands in
std::unique_ptr<RendererContext> make_renderer(uint8_t* rdram, WindowHandle w) {
    if (!getenv("REMIX_NULLGFX")) { auto r = make_gles_renderer(rdram, w); if (r) return r; arm_log("gfx: no GL window, using the null renderer\n"); }
    return std::make_unique<NullRenderer>(rdram);
}
