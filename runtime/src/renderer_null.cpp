#include <atomic>
// renderer_null.cpp -- takes the display lists and draws nothing; for bring-up and headless runs.
#include <cstdio>
#include <cstdlib>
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
        // REMIX_DUMP=n[,n..]: write RDRAM and the display list address at those display lists (for the off-line renderer test)
        const char* d = getenv("REMIX_DUMP");
        if (d) for (const char* q = d; *q; ) { char* e; long n = strtol(q, &e, 10); if (e == q) break; if ((uint32_t)n == dls) {
            char fn[64]; snprintf(fn, sizeof fn, "dump_%ld.bin", n); FILE* f = fopen(fn, "wb");
            if (f) { uint32_t a = (uint32_t)t->t.data_ptr; fwrite(&a, 4, 1, f); fwrite(rdram, 1, 16 << 20, f); fclose(f); arm_log("dumped %s dl=%08x\n", fn, a); } }
            q = *e ? e + 1 : e; }
    }
    void send_dummy_workload(uint32_t) override {}
    void update_screen() override {
        g_pres_n++;
        // REMIX_POKE="addr(hex) byte from to": write one RDRAM byte at every present in that range (e.g. 800A4AE7 = the 1P stage, to test later stages)
        { static unsigned a = 0, v = 0; static int f0 = 0, f1 = 0; static bool ok = [] { const char* e = getenv("REMIX_POKE"); return e && sscanf(e, "%x %x %d %d", &a, &v, &f0, &f1) == 4; }();
          if (ok && g_pres_n >= f0 && g_pres_n <= f1) rdram[(a & 0xFFFFFF) ^ 3] = (uint8_t)v; }
        if (++frames % 600 == 0) arm_log("null renderer: %u frames, %u display lists\n", frames, dls);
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
