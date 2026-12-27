// Off-line renderer test: gfxtest dump_N.bin out.ppm  -- renders the display list from an RDRAM dump (REMIX_DUMP) with Mesa/EGL on the host.
#include <cstdio>
#include <unistd.h>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <vector>
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include "renderer.h"
using namespace ultramodern::renderer;
static int W = 640, H = 480; static const char* outfn;
static ViRegs vi;
namespace ultramodern { namespace renderer { ViRegs* get_vi_regs() { return &vi; } } }
extern "C" {
void arm_log(const char* f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); }
int arm_cfg_int(const char* k, int d) { char n[64]; snprintf(n, sizeof n, "GT_%s", k); const char* e = getenv(!strcmp(k, "renderscale") ? "GT_SCALE" : n); return e ? atoi(e) : d; }      // GT_SCALE=2, GT_renderheight=720, ...
void* arm_window_proc(const char* n) { return (void*)eglGetProcAddress(n); }
void arm_frame_presented(void) {}
void arm_boot_mark(const char*) {}
void arm_window_quit_check(void) {}
int arm_window_open(int* w, int* h) {
    if (getenv("GT_WIN")) sscanf(getenv("GT_WIN"), "%dx%d", &W, &H);
    EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY); eglInitialize(d, 0, 0); eglBindAPI(EGL_OPENGL_ES_API);
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 24, EGL_NONE };
    EGLConfig c; EGLint n; eglChooseConfig(d, ca, &c, 1, &n);
    EGLint pa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLSurface s = eglCreatePbufferSurface(d, c, pa);
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = eglCreateContext(d, c, EGL_NO_CONTEXT, xa);
    if (!eglMakeCurrent(d, s, s, x)) { fprintf(stderr, "egl fail\n"); return -1; }
    *w = W; *h = H; return 0;
}
void arm_window_swap(void) {
    if (getenv("GT_NOWRITE")) return;
    std::vector<uint8_t> px((size_t)W * H * 4); glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    FILE* f = fopen(outfn, "wb"); fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = H - 1; y >= 0; y--) for (int x = 0; x < W; x++) fwrite(&px[((size_t)y * W + x) * 4], 1, 3, f);
    fclose(f);
}
}
std::unique_ptr<RendererContext> make_gles_renderer(uint8_t*, WindowHandle);
uint32_t gfxtest_last_target(); uint32_t gfxtest_skipped();
// gfxtest dump.bin out.ppm, or gfxtest -seq OUTDIR dump.bin ... (one renderer for all of them, as in the game: out files are OUTDIR/<n>.ppm)
int main(int argc, char** argv) {
    uint8_t* rdram = (uint8_t*)malloc((16 << 20) + 64);
    setenv("GT_renderthread", "0", 0);
    std::unique_ptr<RendererContext> r;
    const bool seq = !strcmp(argv[1], "-seq"); char name[512];
    for (int i = seq ? 3 : 1; i < (seq ? argc : 2); i++) {
        FILE* f = fopen(argv[i], "rb"); if (!f) { perror(argv[i]); return 1; }
        uint32_t dl; fread(&dl, 4, 1, f); fread(rdram, 1, 16 << 20, f); fclose(f);
        if (seq) { const char* b = strrchr(argv[i], '/'); snprintf(name, sizeof name, "%s/%s.ppm", argv[2], b ? b + 1 : argv[i]); outfn = name; } else outfn = argv[2];
        if (!r) r = make_gles_renderer(rdram, {});
        if (!r) return 1;
        OSTask t; memset(&t, 0, sizeof t); t.t.data_ptr = dl;
        for (int n = getenv("GT_LOOP") ? atoi(getenv("GT_LOOP")) : 0; n > 0; n--) { r->send_dl(&t); r->finish_dl(); if (!getenv("GT_NODRAW")) { vi.VI_ORIGIN_REG = gfxtest_last_target(); vi.VI_H_START_REG = 0x6C02EC; r->update_screen(); } }      // timing: the renderer reports ms per list
        if (seq && getenv("GT_SKIP") && (i % atoi(getenv("GT_SKIP"))) == 0) {       // left out: its frame buffer goes on screen, the picture must stay
            r->skip_dl(&t); vi.VI_ORIGIN_REG = gfxtest_skipped() + 640; vi.VI_H_START_REG = 0x6C02EC; r->update_screen(); continue;
        }
        r->send_dl(&t); r->finish_dl();
        vi.VI_ORIGIN_REG = getenv("GT_ORIGIN") ? strtoul(getenv("GT_ORIGIN"), 0, 16) : gfxtest_last_target(); vi.VI_H_START_REG = 0x6C02EC;
        r->update_screen();
    }
    if (!strcmp(getenv("GT_renderthread"), "1")) sleep(1);
    fprintf(stderr, "done\n");
}
