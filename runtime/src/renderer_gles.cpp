// renderer_gles.cpp -- F3DEX2 display lists to OpenGL ES 2 (high-level emulation of the RSP microcode and the RDP).
// The game draws into one off-screen target at a multiple of 320x240; the VI step presents it letterboxed.
// Geometry is transformed on the CPU (like the microcode did), the RDP's combiner/blender become a generated fragment
// shader, textures are decoded from RDRAM when a tile is first used (keyed by their content).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <ctime>
#include <string>
#include <unordered_map>
#include <vector>

#include <GLES2/gl2.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#include "recomp.h"
#include "renderer.h"
#include "gfx_gbi.h"
extern "C" {
#include "arm_glue.h"
#include "arm_window.h"

std::atomic<int> g_dl_n{0}, g_pres_n{0};
static const bool g_dbg = getenv("GFX_DEBUG") != nullptr, g_dbg_cmds = getenv("GFX_CMDS") != nullptr, g_dbg_lights = getenv("GFX_LIGHTS") != nullptr, g_dbg_targets = getenv("REMIX_TARGETS") != nullptr, g_dbg_uv = getenv("GFX_UV") != nullptr, g_dbg_texdump = getenv("GFX_TEXDUMP") != nullptr;
}

using namespace ultramodern::renderer;

namespace {

// ------------------------------------------------------------------------------------------------ small types
struct Mtx { float m[4][4]; };

Mtx mtx_mul(const Mtx& a, const Mtx& b) {     // row vectors: v * a * b
    Mtx r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j] + a.m[i][3] * b.m[3][j];
    return r;
}
Mtx mtx_identity() { Mtx r{}; for (int i = 0; i < 4; i++) r.m[i][i] = 1.0f; return r; }

struct Vtx {
    float x, y, z, w;       // clip space, y already flipped if the viewport is
    float s, t;             // texels (scaled by the texture command), tile origin not yet subtracted
    uint8_t c[4];           // shade (lit or vertex colour); alpha also carries fog
    uint8_t out;            // which clip planes it is outside of
    int32_t gi;             // index in this frame's vertex buffer, -1 if not copied there yet
};

struct Tile {
    uint8_t fmt, siz, palette, cms, cmt, masks, maskt, shifts, shiftt;
    uint16_t line, tmem;
    int uls, ult, lrs, lrt;     // 10.2
    bool size_set;
};

struct Load { uint32_t src; uint32_t stride; bool valid; bool block; uint32_t dxt; uint32_t word0; uint32_t line; };      // word0: first 64-bit word of the block this address is part of

struct Light { float r, g, b; float dx, dy, dz; };

struct GlVertex { float x, y, z, w, s, t; uint8_t c[4]; };

struct Prog { GLuint id; GLint loc[24]; float cur[8][4]; bool has[8]; };

enum { U_PRIM, U_ENV, U_FOG, U_BLEND, U_FILL, U_TEXA, U_TEXB, U_TEX0, U_TEX1, U_PRIMLOD, U_COUNT };

struct ShaderKey {
    uint32_t cw0, cw1;      // combiner words
    uint32_t mode;          // cycle type, flags
    uint32_t blend;         // blender bits
    bool operator==(const ShaderKey& o) const { return cw0 == o.cw0 && cw1 == o.cw1 && mode == o.mode && blend == o.blend; }
};
struct ShaderKeyHash { size_t operator()(const ShaderKey& k) const { return (size_t)(k.cw0 * 2654435761u ^ k.cw1 * 40503u ^ k.mode * 97u ^ k.blend * 31u); } };

struct TexEntry { GLuint id; int w, h; uint32_t used; };
inline uint8_t repeat_period(uint8_t cm, uint8_t mask) { return (cm & 2) || !mask ? 0 : (cm & 1) ? 2 : 1; }

// everything a draw needs besides its vertices; compared as a whole, so colours the shader does not read are left zero
struct DrawState {
    Prog* prog; GLuint t0, t1;
    float u[7][4];              // prim, env, fog, blend, texA, texB, primlod (x)
    int16_t sc[4], vp[4];
    uint8_t ztest, zwrite, decal, blend;
    uint8_t period[4];          // s/t of texture 0, s/t of texture 1: after how many texture widths the picture repeats (0: it does not)
};
struct Cmd { uint32_t state, first, count; uint8_t kind; uint8_t target; int16_t sc[4]; };      // kind: 0 draw, 1 clear depth

// ------------------------------------------------------------------------------------------------ renderer
uint32_t gfxtest_skipped_ = 0, gfxtest_target_ = 0;      // last frame buffer drawn to (for the off-line test)
class GlesRenderer : public RendererContext {
public:
    GlesRenderer(uint8_t* rdram_) : rdram(rdram_) {
        setup_result = SetupResult::Success;
        chosen_api = GraphicsApi::Auto;
        int w = 0, h = 0;
        if (arm_window_open(&w, &h) != 0) { ok = false; return; }
        winw = w; winh = h;
        init_gl();
        ok = true;
    }
    bool valid() override { return ok; }
    bool update_config(const GraphicsConfig&, const GraphicsConfig&) override { return true; }
    void enable_instant_present() override {}
    void send_dummy_workload(uint32_t) override {}
    void shutdown() override {}
    uint32_t get_display_framerate() const override { return 60; }
    float get_resolution_scale() const override { return 1.0f; }

    static uint64_t now_us() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000u + t.tv_nsec / 1000; }
    // where the time goes, every ten seconds (per display list)
    uint64_t us_list = 0, us_draw = 0, us_swap = 0, t_report = 0, n_lists = 0, n_draws = 0, n_verts = 0; uint32_t shows = 0;
    void report() {
        const uint64_t t = now_us();
        if (!t_report) t_report = t;
        if (t - t_report < 10000000u || !n_lists) return;
        const double n = (double)n_lists;
        arm_log("gfx: %.1f lists/s, each: read %.1f ms, draw %.1f ms, show %.1f ms; %.0f draws, %.0f vertices, %.2f new textures, %u kept; left out %.1f/s\n", n * 1e6 / (double)(t - t_report),
                us_list / n / 1000, us_draw / n / 1000, us_swap / n / 1000, n_draws / n, n_verts / n, tex_new / n, (unsigned)texcache.size(), n_skipped * 1e6 / (double)(t - t_report));
        n_skipped = 0;
        us_list = us_draw = us_swap = n_lists = n_draws = n_verts = 0; tex_new = 0; t_report = t;
    }

    // the RSP's half: walk the display list and collect vertices and draws. Everything the game may reuse afterwards has been read by then.
    void send_dl(const OSTask* task) override {
        g_dl_n++;
        if (g_dl_n <= 6) arm_log("gfx: display list %d begins (data 0x%08x)\n", g_dl_n.load(), (unsigned)task->t.data_ptr);
        const uint64_t t0 = now_us();
        begin_frame_state();
        run_dl((uint32_t)task->t.data_ptr, 0);
        us_list += now_us() - t0; n_lists++;
    }
    // the RDP's half: draw
    void finish_dl() override {
        const uint64_t t0 = now_us();
        n_draws += cmds.size(); n_verts += verts.size();
        submit();
        if (discard && depth_begun == frame_no) { const GLenum what = GL_DEPTH_ATTACHMENT; discard(GL_FRAMEBUFFER, 1, &what); }      // the depth stays in the chip: nobody reads it again
        drawn_any = true;
        us_draw += now_us() - t0;
        if (g_dl_n <= 6) arm_log("gfx: display list %d done, glError 0x%x\n", g_dl_n.load(), (unsigned)glGetError());
    }

    // a list that is left out: only note which frame buffer it would have filled, so that its old contents are not shown in its place
    void skip_dl(const OSTask* task) override {
        g_dl_n++; n_skipped++;
        uint32_t s[16] = { 0 }, z = zimg ? phys(zimg) : 0, c = 0; int left = 20000;
        find_target((uint32_t)task->t.data_ptr, s, z, c, left, 0);
        for (Target& t : targets) if (t.addr && t.addr == c) t.stale = true;
        skipped_addr = gfxtest_skipped_ = c;
    }

    void update_screen() override {
        g_pres_n++;
        auto* vi = get_vi_regs();
        const uint32_t origin = vi->VI_ORIGIN_REG & 0xFFFFFF;
        // the picture the video interface points at (its start address is a line or two inside the buffer)
        const Target* t = nullptr;
        for (const Target& q : targets) if (q.addr && origin >= q.addr && origin < q.addr + 320 * 4 * 2 && (!t || q.used > t->used)) t = &q;
        if (skipped_addr && ((t && t->stale) || (!t && origin >= skipped_addr && origin < skipped_addr + 2560))) return;      // that picture was left out
        const int state = !t ? (drawn_any ? 2 : 0) : vi->VI_H_START_REG == 0 ? 0 : 1;      // 0 black, 1 picture, 2 a buffer nothing was drawn to: keep what is there
        if (state == 2 && shown_state >= 0) return;
        if (state != 1 && shown_state < 0) return;       // the game is still starting: leave "LOADING" up
        if (shown_state < 0) arm_boot_mark("first picture");
        if (state == shown_state && (state != 1 || (t->addr == shown_addr && t->version == shown_version))) return;       // same picture as before: nothing to swap or wait for
        shown_state = state; if (t) { shown_addr = t->addr; shown_version = t->version; }
        shows++;
        if (shows <= 6) arm_log("gfx: present %u begins (state %d)\n", shows, state);
        const uint64_t t0 = now_us();
        present(state == 1 ? t : nullptr);
        us_swap += now_us() - t0;
        if (shows <= 6) arm_log("gfx: present %u done, glError 0x%x\n", shows, (unsigned)glGetError());
        report();
        arm_frame_presented();
    }

private:
    uint8_t* rdram;
    bool ok = false;
    bool drawn_any = false;
    int winw = 640, winh = 480;
    int rw = 640, rh = 480;             // render target
    float sx = 2.0f, sy = 2.0f;         // its pixels per N64 pixel
    bool stretch = false, border = true, rgb565 = false;
    typedef void (*DiscardFn)(GLenum, GLsizei, const GLenum*); DiscardFn discard = nullptr;
    // one picture per N64 frame buffer, as the game double/triple-buffers them; all share the depth buffer like on the console
    struct Target { uint32_t addr = 0; GLuint fbo = 0, tex = 0; uint32_t used = 0, version = 0; bool stale = false; uint32_t begun = 0; int16_t box[4] = { 0, 0, 0, 0 }; };      // box: where anything was drawn, x0 y0 x1 y1
    uint32_t skipped_addr = 0, n_skipped = 0;
    Target targets[4]; int tgt = 0;             // tgt: the one being drawn to
    GLuint rb_depth = 0; float decal_units = -2.0f;
    uint32_t shown_addr = 0, shown_version = 0, version = 0; int shown_state = -1;
    GLuint present_prog = 0;
    GLint present_loc_tex = 0;

    // -- rdp / rsp state
    uint32_t seg[16];
    Mtx mv[32]; int mvtop = 0; Mtx proj;
    float lookat[2][3] = {{1, 0, 0}, {0, 1, 0}};
    Mtx mvp; bool mvp_dirty = true; int32_t mvp_fix[16]; bool mvp_fix_valid = false;
    uint32_t geom = 0;
    uint32_t omH = 0, omL = 0;
    uint32_t cw0 = 0, cw1 = 0;
    float prim[4] = {1, 1, 1, 1}, env[4] = {1, 1, 1, 1}, fogc[4] = {0, 0, 0, 1}, blendc[4] = {0, 0, 0, 1}, fillc[4] = {0, 0, 0, 1};
    float primlod = 0; int primz = 0;
    uint32_t fill_raw = 0;
    int fog_fm = 0, fog_fo = 0;
    int numlights = 0; Light lights[10]; bool lights_dirty = true; float ldir[8][3]; float lookm[2][3];
    float vp_x = 0, vp_y = 0, vp_w = 320, vp_h = 240, vp_flipy = 1;     // N64 pixels
    bool vp_set = false;
    int sc_ulx = 0, sc_uly = 0, sc_lrx = 320 * 4, sc_lry = 240 * 4;
    float tex_sc = 1.0f, tex_tc = 1.0f; int tex_tile = 0; bool tex_on = false;
    Tile tiles[8];
    struct { uint8_t fmt, siz; uint16_t width; uint32_t addr; } timg{};
    uint32_t zimg = 0, cimg = 0;
    Load loads[512];
    uint16_t owner[512]{};      // which load (by its first TMEM word) last wrote each TMEM word
    uint16_t tlut[256];
    Vtx vtx[64]{};

    // -- the frame being collected: vertices, indices and draws go to GL together at the end
    std::vector<GlVertex> verts;
    std::vector<uint16_t> idx;
    std::vector<DrawState> states;
    std::vector<Cmd> cmds;
    GLuint vbo = 0, ibo = 0;
    bool st_dirty = true, cur_rect = false, cur_skip = false;
    int cur_tile = -1;
    uint32_t frame_no = 0;
    std::unordered_map<ShaderKey, Prog, ShaderKeyHash> progs;
    std::unordered_map<uint64_t, TexEntry> texcache;                // raw_key -> texture
    struct Memo { uint64_t k0, k1; uint32_t frame; GLuint id; int w, h; } memo[512]{};      // tile set-up -> texture, within one frame
    uint32_t pal_hash[16]{};
    Prog flat_prog{};
    GLuint vsh = 0; bool vsh_plain = false;

    // ------------------------------------------------------------------ memory access (host-endian words, N64 byte order via xor)
    inline uint32_t phys(uint32_t a) const { return (seg[(a >> 24) & 0xF] + (a & 0xFFFFFF)) & 0xFFFFFF; }
    inline uint32_t rd32(uint32_t p) const { return *(const uint32_t*)(rdram + (p & ~3u)); }
    inline uint8_t rd8(uint32_t p) const { return rdram[(p ^ 3) & 0xFFFFFF]; }
    inline int16_t rd16s(uint32_t p) const { return *(const int16_t*)(rdram + ((p ^ 2) & 0xFFFFFF)); }
    inline uint16_t rd16(uint32_t p) const { return *(const uint16_t*)(rdram + ((p ^ 2) & 0xFFFFFF)); }

    // ------------------------------------------------------------------ GL setup
    static GLuint compile(GLenum type, const char* src) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[1024]; glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            arm_log("shader error: %s\n--\n%s\n", log, src);
        }
        return s;
    }
    static GLuint link(GLuint v, GLuint f) {
        GLuint p = glCreateProgram();
        glAttachShader(p, v); glAttachShader(p, f);
        glBindAttribLocation(p, 0, "aPos"); glBindAttribLocation(p, 1, "aColor"); glBindAttribLocation(p, 2, "aTex");
        glLinkProgram(p);
        GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { char log[1024]; glGetProgramInfoLog(p, sizeof(log), nullptr, log); arm_log("link error: %s\n", log); }
        return p;
    }

    // texture coordinates leave the vertex shader in full precision where the driver takes that (fragment shaders are 16-bit on the Mali-400)
    void make_vsh(const char* prec) {
        std::string v = "attribute vec4 aPos; attribute vec4 aColor; attribute vec2 aTex;\nuniform vec4 uTexA; uniform vec4 uTexB;\nvarying lowp vec4 vColor; varying ";
        v += prec; v += " vec2 vUV0; varying "; v += prec;
        v += " vec2 vUV1;\nvoid main() { gl_Position = aPos; vColor = aColor; vUV0 = (aTex - uTexA.xy) * uTexA.zw; vUV1 = (aTex - uTexB.xy) * uTexB.zw; }\n";
        vsh = compile(GL_VERTEX_SHADER, v.c_str());
    }

    void init_gl() {
        // remix.ini: renderheight lines, renderwidth across (0: as wide as the picture is shown); without them the older renderscale, 1 = 320x240
        stretch = arm_cfg_int("stretch", 0) != 0; border = arm_cfg_int("border", 1) != 0;
        const int old = std::max(1, arm_cfg_int("renderscale", 2));
        int h = arm_cfg_int("renderheight", 0), w = arm_cfg_int("renderwidth", h > 0 ? 0 : 320 * old), shown = winw;
        if (!stretch && winw * 3 > winh * 4) shown = winh * 4 / 3;
        if (h <= 0) h = 240 * old;
        h = std::min(std::max(h, 120), std::max(winh, 240));
        if (w <= 0) w = (int)((long)h * shown / winh);
        w = std::min(std::max(w, 160), std::max(winw, 320));
        rw = w & ~1; rh = h & ~1; sx = rw / 320.0f; sy = rh / 240.0f;
        rgb565 = arm_cfg_int("rgb565", rw * rh > 640 * 480) != 0;       // (the N64's own picture has 5 bits a colour)
        const char* ext = (const char*)glGetString(GL_EXTENSIONS); if (!ext) ext = "";
        bool d24 = strstr(ext, "GL_OES_depth24") != nullptr;
        decal_units = d24 ? -64.0f : -2.0f;
        glGenRenderbuffers(1, &rb_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, rb_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, d24 ? 0x81A6 /* GL_DEPTH_COMPONENT24_OES */ : GL_DEPTH_COMPONENT16, rw, rh);
        for (Target& t : targets) {
            glGenTextures(1, &t.tex);
            glBindTexture(GL_TEXTURE_2D, t.tex);
            if (rgb565) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, rw, rh, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, nullptr);
            else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rw, rh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glGenFramebuffers(1, &t.fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb_depth);
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE && d24) {       // not with this depth format after all
                d24 = false; decal_units = -2.0f;
                glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, rw, rh);
            }
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) arm_log("gfx: framebuffer incomplete\n");
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        }
        arm_log("gfx: %s, depth %d bits\n", (const char*)glGetString(GL_RENDERER), d24 ? 24 : 16);

        make_vsh("highp");

        static const char* fs_flat =
            "precision mediump float; uniform vec4 uFill; void main() { gl_FragColor = uFill; }\n";
        GLuint f = compile(GL_FRAGMENT_SHADER, fs_flat);
        flat_prog.id = link(vsh, f);
        for (GLint& l : flat_prog.loc) l = -1;
        flat_prog.loc[U_FILL] = glGetUniformLocation(flat_prog.id, "uFill");
        flat_prog.loc[U_TEXA] = glGetUniformLocation(flat_prog.id, "uTexA");
        flat_prog.loc[U_TEXB] = glGetUniformLocation(flat_prog.id, "uTexB");

        static const char* pvs =
            "attribute vec4 aPos; attribute vec4 aColor; attribute vec2 aTex; varying mediump vec2 vUV;\n"
            "void main() { gl_Position = aPos; vUV = aTex; }\n";
        static const char* pfs =
            "precision mediump float; uniform sampler2D uTex; varying mediump vec2 vUV; void main() { gl_FragColor = vec4(texture2D(uTex, vUV).rgb, 1.0); }\n";
        present_prog = link(compile(GL_VERTEX_SHADER, pvs), compile(GL_FRAGMENT_SHADER, pfs));
        present_loc_tex = glGetUniformLocation(present_prog, "uTex");
        for (auto& t : tiles) t = Tile{};
        if (strstr(ext, "GL_EXT_discard_framebuffer") && arm_cfg_int("discard", 1)) discard = (DiscardFn)arm_window_proc("glDiscardFramebufferEXT");
        arm_log("gfx: render target %dx%d, %d-bit colour, window %dx%d%s%s\n", rw, rh, rgb565 ? 16 : 32, winw, winh, stretch ? ", stretched over it" : "", discard ? "" : ", no discard");
    }

    // ------------------------------------------------------------------ combiner shader generation
    static std::string rgb_in(int sel, char slot, int cyc) {
        // cyc: 0 first cycle, 1 second cycle (texel and combined select differently)
        const char* t0 = cyc ? "t1.rgb" : "t0.rgb";
        const char* t1 = cyc ? "t0.rgb" : "t1.rgb";
        const char* t0a = cyc ? "t1.a" : "t0.a";
        const char* t1a = cyc ? "t0.a" : "t1.a";
        const char* comb = "cc.rgb";
        switch (slot) {
            case 'a':
                switch (sel) { case 0: return comb; case 1: return t0; case 2: return t1; case 3: return "uPrim.rgb"; case 4: return "vColor.rgb"; case 5: return "uEnv.rgb"; case 6: return "vec3(1.0)"; case 7: return "vec3(0.5)"; default: return "vec3(0.0)"; }
            case 'b':
                switch (sel) { case 0: return comb; case 1: return t0; case 2: return t1; case 3: return "uPrim.rgb"; case 4: return "vColor.rgb"; case 5: return "uEnv.rgb"; default: return "vec3(0.0)"; }
            case 'c':
                switch (sel) { case 0: return comb; case 1: return t0; case 2: return t1; case 3: return "uPrim.rgb"; case 4: return "vColor.rgb"; case 5: return "uEnv.rgb";
                    case 7: return "vec3(cc.a)"; case 8: return std::string("vec3(") + t0a + ")"; case 9: return std::string("vec3(") + t1a + ")";
                    case 10: return "vec3(uPrim.a)"; case 11: return "vec3(vColor.a)"; case 12: return "vec3(uEnv.a)"; case 14: return "vec3(uPrimLod)"; default: return "vec3(0.0)"; }
            default:
                switch (sel) { case 0: return comb; case 1: return t0; case 2: return t1; case 3: return "uPrim.rgb"; case 4: return "vColor.rgb"; case 5: return "uEnv.rgb"; case 6: return "vec3(1.0)"; default: return "vec3(0.0)"; }
        }
    }
    static std::string a_in(int sel, char slot, int cyc) {
        const char* t0a = cyc ? "t1.a" : "t0.a";
        const char* t1a = cyc ? "t0.a" : "t1.a";
        if (slot == 'c') {
            switch (sel) { case 1: return t0a; case 2: return t1a; case 3: return "uPrim.a"; case 4: return "vColor.a"; case 5: return "uEnv.a"; case 6: return "uPrimLod"; default: return "0.0"; }
        }
        switch (sel) { case 0: return "cc.a"; case 1: return t0a; case 2: return t1a; case 3: return "uPrim.a"; case 4: return "vColor.a"; case 5: return "uEnv.a"; case 6: return "1.0"; default: return "0.0"; }
    }

    struct Blend { int p, a, m, b; };
    static std::string blend_color(int sel) {
        switch (sel) { case 0: return "pix.rgb"; case 1: return "mem"; case 2: return "uBlend.rgb"; default: return "uFog.rgb"; }
    }
    static std::string blend_a(int sel) {
        switch (sel) { case 0: return "ca"; case 1: return "uFog.a"; case 2: return "vColor.a"; default: return "0.0"; }
    }

    Prog* get_prog(const ShaderKey& key) {
        auto it = progs.find(key);
        if (it != progs.end()) return &it->second;
        uint32_t w0 = key.cw0, w1 = key.cw1;
        int a0 = (w0 >> 20) & 0xF, c0 = (w0 >> 15) & 0x1F, Aa0 = (w0 >> 12) & 7, Ac0 = (w0 >> 9) & 7, a1 = (w0 >> 5) & 0xF, c1 = w0 & 0x1F;
        int b0 = (w1 >> 28) & 0xF, b1 = (w1 >> 24) & 0xF, Aa1 = (w1 >> 21) & 7, Ac1 = (w1 >> 18) & 7, d0 = (w1 >> 15) & 7, Ab0 = (w1 >> 12) & 7,
            Ad0 = (w1 >> 9) & 7, d1 = (w1 >> 6) & 7, Ab1 = (w1 >> 3) & 7, Ad1 = w1 & 7;
        int cyc = key.mode & 3;
        bool copy = cyc == CYC_COPY;
        bool two = cyc == CYC_2;
        int acmp = (key.mode >> 2) & 3;
        bool tex_enable = (key.mode >> 4) & 1;
        bool force_bl = (key.blend >> 14) & 1;
        bool cvg_x_alpha = (key.blend >> 12) & 1;
        uint32_t bl = key.blend;     // omL >> 16 pattern in the high half: use the raw omL here
        std::string s;
        s += "precision mediump float;\n";
        s += "uniform vec4 uPrim; uniform vec4 uEnv; uniform vec4 uFog; uniform vec4 uBlend; uniform float uPrimLod;\n";
        s += "uniform sampler2D uTex0; uniform sampler2D uTex1;\n";
        s += "varying lowp vec4 vColor; varying mediump vec2 vUV0; varying mediump vec2 vUV1;\n";
        s += "void main() {\n";
        s += tex_enable ? "  vec4 t0 = texture2D(uTex0, vUV0); vec4 t1 = texture2D(uTex1, vUV1);\n" : "  vec4 t0 = vec4(1.0); vec4 t1 = vec4(1.0);\n";
        s += "  vec4 cc = vec4(0.0);\n";
        if (copy) {
            s += "  vec4 pix = t0;\n  float ca = t0.a;\n";
        } else {
            auto cycle = [&](int a, int b, int c, int d, int Aa, int Ab, int Ac, int Ad, int cy) {
                s += "  cc = vec4((" + rgb_in(a, 'a', cy) + " - " + rgb_in(b, 'b', cy) + ") * " + rgb_in(c, 'c', cy) + " + " + rgb_in(d, 'd', cy) + ", ";
                s += "(" + a_in(Aa, 'a', cy) + " - " + a_in(Ab, 'a', cy) + ") * " + a_in(Ac, 'c', cy) + " + " + a_in(Ad, 'a', cy) + ");\n";
            };
            if (two) { cycle(a0, b0, c0, d0, Aa0, Ab0, Ac0, Ad0, 0); s += "  cc = clamp(cc, 0.0, 1.0);\n"; cycle(a1, b1, c1, d1, Aa1, Ab1, Ac1, Ad1, 1); }
            else cycle(a1, b1, c1, d1, Aa1, Ab1, Ac1, Ad1, 0);      // one cycle: the second set of fields, with TEXEL0 as is
            s += "  cc = clamp(cc, 0.0, 1.0);\n  vec4 pix = cc;\n  float ca = cc.a;\n";
        }
        // alpha test
        if (copy) s += "  if (ca < 0.5) discard;\n";
        else {
            if (acmp == 1) s += "  if (ca < uBlend.a) discard;\n";
            // coverage times alpha: works on its own as well as with a threshold (cut-out models set threshold 0 and rely on this).
            // Blended surfaces keep their soft edges, only pixels without any coverage go.
            if (cvg_x_alpha) s += force_bl ? "  if (ca < 0.06) discard;\n" : "  if (ca < 0.45) discard;\n";
        }
        // blender: cycle bits in omL high half (bits 16..31)
        int bsh = two ? 0 : 0;
        (void)bsh;
        auto bf = [&](int cycsel, int& p, int& a, int& m, int& b) {
            // cycle 1 fields: P 30-31, A 26-27, M 22-23, B 18-19; cycle 2: P 28-29, A 24-25, M 20-21, B 16-17
            if (cycsel == 0) { p = (bl >> 30) & 3; a = (bl >> 26) & 3; m = (bl >> 22) & 3; b = (bl >> 18) & 3; }
            else { p = (bl >> 28) & 3; a = (bl >> 24) & 3; m = (bl >> 20) & 3; b = (bl >> 16) & 3; }
        };
        s += "  vec3 mem = vec3(0.0);\n";
        s += "  gl_FragColor = vec4(pix.rgb, 1.0);\n";
        blend_mode = 0;
        if (!copy && force_bl) {
            int p, a, m, b;
            if (two) {
                bf(0, p, a, m, b);
                if (m != 1) {     // a stage that does not read the frame buffer (fog)
                    s += "  { vec3 P = " + blend_color(p) + "; vec3 M = " + blend_color(m) + "; float A = " + blend_a(a) + ";\n";
                    s += "    float B = " + std::string(b == 0 ? "(1.0 - A)" : b == 2 ? "1.0" : "0.0") + ";\n";
                    s += "    float d = A + B; pix.rgb = d > 0.0 ? (P * A + M * B) / d : P; }\n";
                }
                bf(1, p, a, m, b);
            } else bf(1, p, a, m, b);
            if (m == 1) {
                // final stage reads the frame buffer: GL blending does it
                s += "  gl_FragColor = vec4(" + blend_color(p) + ", " + blend_a(a) + ");\n";
                int src = (a == 3) ? 1 : 2;     // 1 = ZERO, 2 = SRC_ALPHA
                int dst = (b == 0) ? (a == 3 ? 3 : 4) : (b == 3 ? 5 : 3);   // 3 = ONE, 4 = ONE_MINUS_SRC_ALPHA, 5 = ZERO
                blend_mode = 1 | (src << 4) | (dst << 8);
            } else {
                s += "  { vec3 P = " + blend_color(p) + "; vec3 M = " + blend_color(m) + "; float A = " + blend_a(a) + ";\n";
                s += "    float B = " + std::string(b == 0 ? "(1.0 - A)" : b == 2 ? "1.0" : "0.0") + ";\n";
                s += "    float d = A + B; gl_FragColor = vec4(d > 0.0 ? (P * A + M * B) / d : P, 1.0); }\n";
            }
        }
        if (g_dbg_uv) s += "  gl_FragColor = vec4(vUV0, 0.0, 1.0);\n";
        s += "}\n";
        GLuint f = compile(GL_FRAGMENT_SHADER, s.c_str());
        Prog p{};
        p.id = link(vsh, f);
        GLint linked = 0; glGetProgramiv(p.id, GL_LINK_STATUS, &linked);
        if (!linked && !vsh_plain) { vsh_plain = true; make_vsh("mediump"); p.id = link(vsh, f); }
        static const char* names[U_COUNT] = { "uPrim", "uEnv", "uFog", "uBlend", "uFill", "uTexA", "uTexB", "uTex0", "uTex1", "uPrimLod" };
        for (int i = 0; i < U_COUNT; i++) p.loc[i] = glGetUniformLocation(p.id, names[i]);
        p.loc[20] = (GLint)blend_mode;      // remembered with the program
        auto ins = progs.emplace(key, p);
        return &ins.first->second;
    }
    int blend_mode = 0;

    // ------------------------------------------------------------------ textures
    // where the tile's texels are in RDRAM: the load that last filled that part of TMEM (a tile may start inside a larger load, e.g. a second image)
    bool tile_load(const Tile& t, Load& ld) const {
        uint32_t tm = t.tmem & 511, st = owner[tm], off = tm - st;
        ld = loads[st];
        if (!ld.valid) return false;
        if (off && off < 512) {
            if (ld.block) { ld.src += off * (t.siz == SIZ_32 ? 16 : 8); ld.word0 = off; }
            else if (ld.line) ld.src += (off / ld.line) * ld.stride + (off % ld.line) * 8;
        }
        return true;
    }

    void own(uint32_t tmem, uint32_t words) { tmem &= 511; if (!words) words = 1; for (uint32_t i = tmem; i < 512 && i < tmem + words; i++) owner[i] = (uint16_t)tmem; }

    static uint32_t expand5(uint32_t v) { return (v << 3) | (v >> 2); }

    // size of the texture for a tile. A repeating direction is exactly one mask period (the tile's own size only matters for clamping).
    bool tile_dims(const Tile& t, const Load& ld, int& w, int& h, uint32_t& stride) const {
        w = ((t.lrs - t.uls) >> 2) + 1; h = ((t.lrt - t.ult) >> 2) + 1;
        if (!t.size_set || w <= 0 || h <= 0 || w > 1024 || h > 1024) { w = (t.line * 8 * 2) >> t.siz; if (w <= 0) w = 1; if (w > 256) w = 256; h = 32; }      // never sized: derive from the row length
        if (!(t.cms & 2) && t.masks) w = 1 << std::min<int>(t.masks, 10);
        if (!(t.cmt & 2) && t.maskt) h = 1 << std::min<int>(t.maskt, 10);
        stride = ld.block ? (uint32_t)t.line * (t.siz == SIZ_32 ? 16 : 8) : ld.stride;      // RGBA32 keeps half of each texel in each half of TMEM
        if (!stride) stride = (uint32_t)((w * (4 << t.siz) + 7) / 8);
        int hmax = 4096 / (int)stride; if (hmax < 1) hmax = 1;
        if (h > hmax && ld.block) h = hmax;
        if (h > 512) h = 512;
        return true;
    }

    // decode the tile's texels from RDRAM into RGBA8; returns false if there is nothing to decode
    bool decode_tile(int ti, std::vector<uint32_t>& out, int& w, int& h) {
        const Tile& t = tiles[ti & 7];
        Load ld; if (!tile_load(t, ld)) return false;
        uint32_t stride; tile_dims(t, ld, w, h, stride);
        out.assign((size_t)w * h, 0);
        uint32_t tlut_type = (omH >> 14) & 3;
        // a tile larger than its mask wraps (or mirrors) inside the mask: only mask-sized texels exist in TMEM
        auto wrapc = [](int v, uint8_t mask, uint8_t cm, int n) -> int {
            if (!mask) return v;
            int m = 1 << mask; if (m >= n) return v;
            int r = v & (m - 1); return ((cm & 1) && ((v / m) & 1)) ? m - 1 - r : r;
        };
        for (int yo = 0; yo < h; yo++) {
            int y = wrapc(yo, t.maskt, t.cmt, h);
            uint32_t row = ld.src + (uint32_t)y * stride;
            // a block load leaves odd rows with their 32-bit halves swapped (the data is stored that way for it)
            for (int xo = 0; xo < w; xo++) {
                int x = wrapc(xo, t.masks, t.cms, w);
                // RDP: the fetch swaps odd tile rows; LoadBlock swaps the words of odd *load* lines, where the load line advances by dxt/2048 per word.
                // They cancel when dxt matches the tile line, so only data loaded with dxt 0 (pre-swapped in ROM) shows the swap.
                uint32_t odd = ld.block ? (y & 1) : 0;
                if (ld.block && ld.dxt && t.siz != SIZ_32) {
                    uint32_t xb = t.siz == SIZ_4 ? (uint32_t)(x >> 1) : t.siz == SIZ_8 ? (uint32_t)x : (uint32_t)(x * 2);
                    uint32_t wi = ld.word0 + (uint32_t)y * (uint32_t)t.line + (xb >> 3);
                    odd ^= ((wi * ld.dxt) >> 11) & 1;
                }
                uint32_t sw = odd ? (t.siz == SIZ_32 ? 8u : 4u) : 0u;      // RGBA32: two texels per half word
                uint32_t r = 0, g = 0, b = 0, a = 255;
                switch (t.siz) {
                case SIZ_4: {
                    uint8_t byte = rd8(row + ((x >> 1) ^ sw));
                    uint8_t n = (x & 1) ? (byte & 15) : (byte >> 4);
                    if (t.fmt == FMT_CI && !(tlut_type & 2)) { r = g = b = a = (uint32_t)(t.palette << 4 | n); }      // palettes off: the RDP uses the index itself
                    else if (t.fmt == FMT_CI) { uint16_t c = tlut[(t.palette * 16 + n) & 255]; tlut_color(c, tlut_type, r, g, b, a); }
                    else if (t.fmt == FMT_IA) { uint32_t i = ((n >> 1) << 5) | ((n >> 1) << 2) | ((n >> 1) >> 1); r = g = b = i; a = (n & 1) ? 255 : 0; }
                    else { r = g = b = a = n * 17; }
                    break; }
                case SIZ_8: {
                    uint8_t v = rd8(row + (x ^ sw));
                    if (t.fmt == FMT_CI && !(tlut_type & 2)) { r = g = b = a = v; }
                    else if (t.fmt == FMT_CI) { uint16_t c = tlut[v]; tlut_color(c, tlut_type, r, g, b, a); }
                    else if (t.fmt == FMT_IA) { r = g = b = (v >> 4) * 17; a = (v & 15) * 17; }
                    else { r = g = b = a = v; }
                    break; }
                case SIZ_16: {
                    uint16_t v = (uint16_t)((rd8(row + ((x * 2) ^ sw)) << 8) | rd8(row + ((x * 2) ^ sw) + 1));
                    if (t.fmt == FMT_IA) { r = g = b = v >> 8; a = v & 255; }
                    else if (t.fmt == FMT_YUV) { r = g = b = v >> 8; }
                    else { r = expand5((v >> 11) & 31); g = expand5((v >> 6) & 31); b = expand5((v >> 1) & 31); a = (v & 1) ? 255 : 0; }
                    break; }
                default: {
                    uint32_t o = row + ((x * 4) ^ sw); r = rd8(o); g = rd8(o + 1); b = rd8(o + 2); a = rd8(o + 3);
                    break; }
                }
                out[(size_t)yo * w + xo] = r | (g << 8) | (b << 16) | (a << 24);
            }
        }
        return true;
    }

    static void tlut_color(uint16_t c, uint32_t type, uint32_t& r, uint32_t& g, uint32_t& b, uint32_t& a) {
        if (type == 3) { r = g = b = c >> 8; a = c & 255; }
        else { r = expand5((c >> 11) & 31); g = expand5((c >> 6) & 31); b = expand5((c >> 1) & 31); a = (c & 1) ? 255 : 0; }
    }

    static int pot_ceil(int v) { int p = 1; while (p < v) p <<= 1; return p; }

    // everything decode_tile and get_texture depend on: tile set-up, filter, palette and the source bytes (word-wise, two 32-bit lanes)
    bool raw_key(int ti, uint64_t& key) const {
        const Tile& t = tiles[ti & 7];
        Load ld; if (!tile_load(t, ld)) return false;
        int w, h; uint32_t stride, rowbytes; tile_dims(t, ld, w, h, stride);
        uint32_t a = 0x9E3779B9u, b = 0x7F4A7C15u;
        auto mix = [&](uint32_t v) { a = (a ^ v) * 0x01000193u; a ^= a >> 15; b = (b + v) * 0x85EBCA6Bu; b = (b << 13) | (b >> 19); };
        mix((uint32_t)w | ((uint32_t)h << 16));
        mix(t.fmt | (t.siz << 3) | (t.cms << 5) | (t.cmt << 7) | (t.masks << 9) | (t.maskt << 13) | (t.palette << 17) | ((uint32_t)ld.block << 21) | ((((omH >> 12) & 3) != 0) << 22) | ((uint32_t)t.size_set << 23));
        mix(stride); mix(ld.block ? ld.dxt | ((uint32_t)t.line << 16) : 0); mix(ld.word0);
        if (t.fmt == FMT_CI) {
            mix((omH >> 14) & 3);
            if (t.siz == SIZ_4) mix(pal_hash[t.palette & 15]); else for (int i = 0; i < 16; i++) mix(pal_hash[i]);
        }
        int rows = h, cols = w;      // beyond the mask the same texels repeat
        if (t.maskt && (1 << t.maskt) < rows) rows = 1 << t.maskt;
        if (t.masks && (1 << t.masks) < cols) cols = 1 << t.masks;
        rowbytes = (uint32_t)((cols * (4 << t.siz) + 7) / 8);
        mix(ld.src & 7);
        for (int y = 0; y < rows; y++) {
            uint32_t p = ld.src + (uint32_t)y * stride, e = (p + rowbytes + 7) & ~7u;       // whole 8-byte words: rows may be stored swapped
            if (t.siz == SIZ_32) e = (p + rowbytes + 15) & ~15u;
            p &= ~7u;
            if (e > 0x1000000u) break;
            for (; p < e; p += 4) mix(*(const uint32_t*)(rdram + p));
        }
        key = ((uint64_t)a << 32) | b;
        return true;
    }

    GLuint get_texture(int ti, int& w, int& h) {
        // 1. this frame already used the same tile set-up: same texture, nothing to look at
        const Tile& T = tiles[ti & 7]; Load L; if (!tile_load(T, L)) return 0;
        uint64_t k0 = (uint64_t)L.src | (uint64_t)(L.block ? L.dxt : L.stride) << 24 | (uint64_t)L.block << 40 | (uint64_t)T.line << 41 | (uint64_t)L.word0 << 50 | (uint64_t)T.fmt << 59 | (uint64_t)T.siz << 62;
        uint64_t k1 = (uint64_t)((T.lrs - T.uls) & 0x1FFF) | (uint64_t)((T.lrt - T.ult) & 0x1FFF) << 13 | (uint64_t)T.cms << 26 | (uint64_t)T.cmt << 28 | (uint64_t)T.masks << 30 | (uint64_t)T.maskt << 34 |
                      (uint64_t)T.palette << 38 | (uint64_t)((omH >> 12) & 15) << 42 | (uint64_t)T.size_set << 46;
        if (T.fmt == FMT_CI) { uint32_t ph = 0; if (T.siz == SIZ_4) ph = pal_hash[T.palette & 15]; else for (int i = 0; i < 16; i++) ph = (ph ^ pal_hash[i]) * 0x85EBCA6Bu; k1 ^= (uint64_t)ph << 32; k0 ^= (uint64_t)ph * 0x9E3779B1u; }
        uint32_t slot = (uint32_t)((k0 ^ (k0 >> 29) ^ k1 ^ (k1 >> 31)) * 0x9E3779B1u) >> 23;
        Memo& m = memo[slot];
        if (m.frame == frame_no && m.k0 == k0 && m.k1 == k1) { w = m.w; h = m.h; return m.id; }
        // 2. an earlier frame uploaded these very bytes with this set-up
        uint64_t rk;
        if (!raw_key(ti, rk)) return 0;
        auto it = texcache.find(rk);
        if (it != texcache.end()) { it->second.used = frame_no; w = it->second.w; h = it->second.h; m = Memo{ k0, k1, frame_no, it->second.id, w, h }; return it->second.id; }
        // 3. new: decode and upload
        std::vector<uint32_t> px;
        if (!decode_tile(ti, px, w, h)) return 0;
        const Tile& t = tiles[ti & 7];
        bool bilerp = ((omH >> 12) & 3) != 0;
        bool rep_s = !(t.cms & 2) && t.masks != 0, rep_t = !(t.cmt & 2) && t.maskt != 0;
        const int tw = rep_s ? pot_ceil(w) : w, th = rep_t ? pot_ceil(h) : h;      // GL ES 2 repeats powers of two only
        std::vector<uint32_t> up;
        const uint32_t* data = px.data();
        if (tw != w || th != h) {
            up.assign((size_t)tw * th, 0);
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++) up[(size_t)y * tw + x] = px[(size_t)(y < h ? y : h - 1) * w + (x < w ? x : w - 1)];
            data = up.data();
        }
        if (g_dbg_texdump) {
            static int nd = 0; char fn[64]; snprintf(fn, sizeof fn, "tex_%03d_%dx%d_f%ds%d_L%d_d%u_s%X_m%d%d.ppm", nd++, tw, th, t.fmt, t.siz, (int)t.line, L.dxt, L.src, (int)t.masks, (int)t.maskt);
            if (FILE* f = fopen(fn, "wb")) { fprintf(f, "P6\n%d %d\n255\n", tw, th); for (int i = 0; i < tw * th; i++) { uint32_t c = data[i]; fputc(c & 255, f); fputc((c >> 8) & 255, f); fputc((c >> 16) & 255, f); } fclose(f); }
        }
        GLuint id; glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        GLint f = bilerp ? GL_LINEAR : GL_NEAREST;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, f);
        auto wrap = [&](bool rep, uint8_t cm) -> GLint { return rep ? ((cm & 1) ? GL_MIRRORED_REPEAT : GL_REPEAT) : GL_CLAMP_TO_EDGE; };
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(rep_s, t.cms));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(rep_t, t.cmt));
        w = tw; h = th;
        texcache[rk] = TexEntry{ id, w, h, frame_no };
        m = Memo{ k0, k1, frame_no, id, w, h };
        tex_new++;
        return id;
    }

    // ------------------------------------------------------------------ collecting and drawing
    uint32_t tex_new = 0;
    void begin_frame_state() {
        frame_no++;
        for (int i = 0; i < 16; i++) seg[i] = 0;
        mvtop = 0; mv[0] = mtx_identity(); proj = mtx_identity(); mvp_dirty = true;
        verts.clear(); idx.clear(); states.clear(); cmds.clear();
        for (auto& v : vtx) v.gi = -1;
        st_dirty = true; cur_tile = -1;
        // textures nobody used for ten seconds go, so the set never has to be thrown away as a whole
        if (texcache.size() > 1200 && frame_no % 64 == 0)
            for (auto it = texcache.begin(); it != texcache.end();) if (frame_no - it->second.used > 600) { glDeleteTextures(1, &it->second.id); it = texcache.erase(it); } else ++it;
    }

    // choose (or recycle) the picture for the current colour image
    void pick_target() {
        const uint32_t a = phys(cimg);
        if (targets[tgt].addr == a && targets[tgt].used == frame_no) return;
        int best = -1;
        for (int i = 0; i < 4; i++) if (targets[i].addr == a) best = i;
        if (best < 0) {
            for (int i = 0; i < 4; i++) if (!(targets[i].addr && targets[i].addr == shown_addr) && (best < 0 || targets[i].used < targets[best].used)) best = i;
            targets[best].addr = a; targets[best].stale = false;
            if (g_dbg_targets) arm_log("gfx: frame buffer %06X -> picture %d (frame %u)\n", a, best, frame_no);
        }
        tgt = best; gfxtest_target_ = a;
        if (targets[best].used != frame_no) { targets[best].used = frame_no; targets[best].version = ++version; targets[best].stale = false; }
    }

    // the colour image of the first thing a list draws (true: found)
    bool find_target(uint32_t addr, uint32_t* s, uint32_t& z, uint32_t& c, int& left, int depth) const {
        auto ph = [&](uint32_t a) { return (a >> 24) < 16 ? (s[(a >> 24) & 15] + (a & 0xFFFFFF)) & 0xFFFFFF : a & 0xFFFFFF; };
        if (depth > 12) return false;
        for (uint32_t p = ph(addr); left-- > 0; p += 8) {
            const uint32_t w0 = rd32(p), w1 = rd32(p + 4);
            switch (w0 >> 24) {
            case G_ENDDL: return false;
            case G_DL: if ((w0 >> 16) & 255) p = ph(w1) - 8; else if (find_target(w1, s, z, c, left, depth + 1)) return true; break;
            case G_MOVEWORD: if (((w0 >> 16) & 255) == 6) s[((w0 & 0xFFFF) >> 2) & 15] = w1 & 0xFFFFFF; break;
            case G_SETZIMG: z = ph(w1); break;
            case G_SETCIMG: c = ph(w1); break;
            case G_TRI1: case G_TRI2: case G_TEXRECT: case G_FILLRECT: if (c && c != z) return true; break;
            }
        }
        return false;
    }

    // a state command: the next triangle looks at the whole state again (and goes on with the current draw if nothing really changed)
    void touch() { st_dirty = true; }

    static void put(float* d, const float* v, int n) { for (int i = 0; i < n; i++) d[i] = v[i]; }
    static float tile_scale(int sh) { return sh == 0 ? 1.0f : sh <= 10 ? 1.0f / (float)(1 << sh) : (float)(1 << (16 - sh)); }
    void scissor_px(int16_t* o, int ulx, int uly, int lrx, int lry) const {
        int x0 = (int)(ulx * 0.25f * sx), x1 = (int)(lrx * 0.25f * sx), y0 = (int)((240 - lry * 0.25f) * sy), y1 = (int)((240 - uly * 0.25f) * sy);
        if (x1 < x0) x1 = x0; if (y1 < y0) y1 = y0;
        o[0] = (int16_t)x0; o[1] = (int16_t)y0; o[2] = (int16_t)(x1 - x0); o[3] = (int16_t)(y1 - y0);
    }

    // turn the RDP/RSP state into a GL state; starts a new draw if it differs from the current one
    void resolve(bool rect, int tile) {
        st_dirty = false; cur_rect = rect; cur_tile = tile;
        // drawing into the depth buffer's memory (particles first put an opaque mask there, then blend the same quad on screen): never visible
        cur_skip = zimg && phys(cimg) == phys(zimg);
        if (cur_skip) return;
        pick_target();
        DrawState d; memset(&d, 0, sizeof d);
        uint32_t cyc = (omH >> 20) & 3;
        // depth comes with the vertices, or (sprites, particles) from the primitive depth register
        const bool has_z = cyc < CYC_COPY && (rect ? (omL & 4) != 0 : (geom & GM_ZBUFFER) != 0), zcmp = has_z && (omL & 0x10), zupd = has_z && (omL & 0x20), zbuf_on = zcmp;
        if (cyc == CYC_FILL) {
            d.prog = &flat_prog; put(d.u[0], fillc, 3); d.u[0][3] = 1.0f; d.u[4][2] = d.u[4][3] = d.u[5][2] = d.u[5][3] = 1.0f;
        } else {
            ShaderKey key{ cw0, cw1, cyc | ((omL & 3) << 2) | (1u << 4), omL & 0xFFFF7000u };
            Prog* p = d.prog = get_prog(key);
            if (p->loc[U_PRIM] >= 0) put(d.u[0], prim, 4);
            if (p->loc[U_ENV] >= 0) put(d.u[1], env, 4);
            if (p->loc[U_FOG] >= 0) put(d.u[2], fogc, 4);
            if (p->loc[U_BLEND] >= 0) put(d.u[3], blendc, 4);
            if (p->loc[U_PRIMLOD] >= 0) d.u[6][0] = primlod;
            d.u[4][2] = d.u[4][3] = d.u[5][2] = d.u[5][3] = 1.0f;
            for (int k = 0; k < 2; k++) if (p->loc[k ? U_TEX1 : U_TEX0] >= 0) {       // samplers the shader never reads are optimised out
                int w = 1, h = 1; GLuint t = get_texture((tile + k) & 7, w, h); const Tile& T = tiles[(tile + k) & 7];
                if (!t) { t = white_tex(); w = h = 1; }
                (k ? d.t1 : d.t0) = t;
                float ks = tile_scale(T.shifts), kt = tile_scale(T.shiftt);
                float* u = d.u[4 + k]; u[0] = T.uls * 0.25f / ks; u[1] = T.ult * 0.25f / kt; u[2] = ks / (float)w; u[3] = kt / (float)h;
                d.period[k * 2] = repeat_period(T.cms, T.masks); d.period[k * 2 + 1] = repeat_period(T.cmt, T.maskt);
            }
            d.blend = (uint8_t)0;
            blend_pack(p->loc[20], d.blend);
        }
        if (rect) { d.vp[2] = (int16_t)rw; d.vp[3] = (int16_t)rh; }
        else { d.vp[0] = (int16_t)(vp_x * sx); d.vp[1] = (int16_t)((240.0f - (vp_y + vp_h)) * sy); d.vp[2] = (int16_t)(vp_w * sx); d.vp[3] = (int16_t)(vp_h * sy); }
        scissor_px(d.sc, sc_ulx, sc_uly, sc_lrx, sc_lry);
        d.ztest = zcmp ? 1 : zupd ? 2 : 0; d.zwrite = zupd; d.decal = zbuf_on && cyc != CYC_FILL && ((omL >> 10) & 3) == 2;
        if (!cmds.empty() && !cmds.back().kind && cmds.back().target == tgt && !memcmp(&states[cmds.back().state], &d, sizeof d)) return;
        if (g_dbg) {
            const Tile& q = tiles[tile & 7]; Load dl{}; tile_load(q, dl);
            arm_log("draw %zu rect=%d cyc=%u cw=%06X/%08X om=%08X/%08X tile%d fmt%d siz%d line%d tmem%d st=(%d,%d)-(%d,%d) sized%d cm%d/%d mask%d/%d shift%d/%d load src=%06X stride=%u block=%d valid=%d tex %d,%d prog %d\n",
                    cmds.size(), (int)rect, cyc, cw0, cw1, omH, omL, tile, q.fmt, q.siz, q.line, q.tmem, q.uls, q.ult, q.lrs, q.lrt, q.size_set, q.cms, q.cmt, q.masks, q.maskt, q.shifts, q.shiftt, dl.src, dl.stride, dl.block, dl.valid, d.t0, d.t1, d.prog->id);
        }
        states.push_back(d);
        cmds.push_back(Cmd{ (uint32_t)states.size() - 1, (uint32_t)idx.size(), 0, 0, (uint8_t)tgt, {} });
    }
    static void blend_pack(int bm, uint8_t& o) { o = (bm & 1) ? (uint8_t)(1 | ((bm >> 4) & 7) << 1 | ((bm >> 8) & 7) << 4) : 0; }

    inline bool begin_prim(bool rect, int tile) {
        if (st_dirty || rect != cur_rect || tile != cur_tile) resolve(rect, tile);
        if (cur_skip) return false;
        if (verts.size() > 65000) { submit(); resolve(rect, tile); }      // 16-bit indices
        return true;
    }

    void clear_depth(int x0, int y0, int x1, int y1) {       // 10.2 coordinates, already inside the scissor
        pick_target(); Cmd c{}; c.kind = 1; c.target = (uint8_t)tgt; scissor_px(c.sc, x0, y0, x1, y1);
        cmds.push_back(c); st_dirty = true;
    }

    // the first rectangle of this draw is a fill over the whole picture (all but the ten N64 pixels the game leaves black on each side)
    bool covers(const Cmd& c) const {
        const DrawState& d = states[c.state];
        if (d.prog != &flat_prog || d.blend || c.count < 6 || d.ztest == 1) return false;
        float x0 = 9, y0 = 9, x1 = -9, y1 = -9;
        for (int i = 0; i < 6; i++) { const GlVertex& v = verts[idx[c.first + i]]; x0 = std::min(x0, v.x); x1 = std::max(x1, v.x); y0 = std::min(y0, v.y); y1 = std::max(y1, v.y); }
        const float ex = 1.0f - 2 * 11 / 320.0f, ey = 1.0f - 2 * 11 / 240.0f;
        return x0 <= -ex && x1 >= ex && y0 <= -ey && y1 >= ey && d.sc[0] <= 11 * sx && d.sc[1] <= 11 * sy && d.sc[0] + d.sc[2] >= 309 * sx && d.sc[1] + d.sc[3] >= 229 * sy;
    }
    uint32_t depth_begun = 0; bool z_clean = false;

    // hand everything collected so far to GL
    void submit() {
        if (cmds.empty()) return;
        int bound = -1;
        if (!vbo) { glGenBuffers(1, &vbo); glGenBuffers(1, &ibo); }
        glBindBuffer(GL_ARRAY_BUFFER, vbo); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
        if (!idx.empty()) {
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(verts.size() * sizeof(GlVertex)), verts.data(), GL_STREAM_DRAW);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(idx.size() * 2), idx.data(), GL_STREAM_DRAW);
        }
        glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (const void*)offsetof(GlVertex, x));
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GlVertex), (const void*)offsetof(GlVertex, c));
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), (const void*)offsetof(GlVertex, s));
        glEnable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const DrawState* o = nullptr; const Cmd* black_fill = nullptr; Prog* prog = nullptr; GLuint tb[2] = { 0, 0 }; int active = -1;
        int zt = -1, zw = -1, dc = -1, bl = -1; int16_t sc[4] = { -1, -1, -1, -1 }, vp[4] = { -1, -1, -1, -1 };
        glDepthFunc(GL_LEQUAL); glPolygonOffset(-2.0f, decal_units);      // surfaces laid on others: the RDP tolerates about a pixel's depth slope
        static const int lim = getenv("GFX_STOP") ? atoi(getenv("GFX_STOP")) : 1 << 30;
        static const GLenum fac[] = { GL_ONE, GL_ZERO, GL_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO };
        static const int uloc[7] = { U_PRIM, U_ENV, U_FOG, U_BLEND, U_TEXA, U_TEXB, U_PRIMLOD };
        for (const Cmd& c : cmds) {
            uint32_t skip = 0;
            if (c.target != bound) {
                bound = c.target; glBindFramebuffer(GL_FRAMEBUFFER, targets[bound].fbo);
                if (targets[bound].begun != frame_no) {
                    // The picture starts: what the buffers held must not be read back in (the Mali works in tiles). Depth never carries over;
                    // the colour doesn't when the game begins with a fill over all it shows.
                    Target& T = targets[bound]; const Cmd* f = nullptr;
                    for (const Cmd* q = &c; q < cmds.data() + cmds.size() && !f; q++) if (q->target == c.target && !q->kind && q->count) f = q;
                    const bool whole = f && covers(*f);
                    skip = 0;
                    T.begun = frame_no; T.box[0] = T.box[1] = 32767; T.box[2] = T.box[3] = 0;
                    const bool z = depth_begun != frame_no; depth_begun = frame_no;
                    if (z || whole) {
                        glDisable(GL_SCISSOR_TEST); glDepthMask(GL_TRUE); zw = 1; glClearColor(0, 0, 0, 1); glClearDepthf(1.0f);
                        glClear((z ? GL_DEPTH_BUFFER_BIT : 0) | (whole ? GL_COLOR_BUFFER_BIT : 0)); glEnable(GL_SCISSOR_TEST);
                        if (z) z_clean = true;
                        if (whole) { const float* k = states[f->state].u[0]; if (k[0] == 0 && k[1] == 0 && k[2] == 0) black_fill = f; }
                    }
                }
            }
            if (&c == black_fill) { skip = 6; black_fill = nullptr; }
            if (c.kind == 1) {
                if (z_clean) continue;
                if (memcmp(sc, c.sc, sizeof sc)) { memcpy(sc, c.sc, sizeof sc); glScissor(sc[0], sc[1], sc[2], sc[3]); }
                if (zw != 1) { glDepthMask(GL_TRUE); zw = 1; }
                glClearDepthf(1.0f); glClear(GL_DEPTH_BUFFER_BIT);
                continue;
            }
            if (c.count <= skip) continue;
            if ((int)draws >= lim) break;
            const DrawState& d = states[c.state];
            if (d.zwrite) z_clean = false;
            { int16_t* b = targets[bound].box; b[0] = std::min(b[0], d.sc[0]); b[1] = std::min(b[1], d.sc[1]); b[2] = std::max<int16_t>(b[2], d.sc[0] + d.sc[2]); b[3] = std::max<int16_t>(b[3], d.sc[1] + d.sc[3]); }
            if (d.prog != prog) {
                prog = d.prog; glUseProgram(prog->id);
                if (!prog->has[7]) { prog->has[7] = true; if (prog->loc[U_TEX0] >= 0) glUniform1i(prog->loc[U_TEX0], 0); if (prog->loc[U_TEX1] >= 0) glUniform1i(prog->loc[U_TEX1], 1); }
            }
            if (prog == &flat_prog) setu(*prog, 0, U_FILL, d.u[0]);
            for (int k = prog == &flat_prog ? 4 : 0; k < 7; k++) {
                if ((k == 4 || k == 5) && prog->loc[uloc[k]] >= 0 && (d.period[(k - 4) * 2] | d.period[(k - 4) * 2 + 1])) { float u[4]; center_uv(c, d.u[k], &d.period[(k - 4) * 2], u); setu(*prog, k, uloc[k], u); }
                else setu(*prog, k, uloc[k], d.u[k]);
            }
            for (int k = 0; k < 2; k++) { GLuint t = k ? d.t1 : d.t0; if (t && tb[k] != t) { if (active != k) { glActiveTexture(GL_TEXTURE0 + k); active = k; } glBindTexture(GL_TEXTURE_2D, t); tb[k] = t; } }
            if (memcmp(sc, d.sc, sizeof sc)) { memcpy(sc, d.sc, sizeof sc); glScissor(sc[0], sc[1], sc[2], sc[3]); }
            if (memcmp(vp, d.vp, sizeof vp)) { memcpy(vp, d.vp, sizeof vp); glViewport(vp[0], vp[1], vp[2], vp[3]); }
            if (zt != d.ztest) { zt = d.ztest; if (zt) { glEnable(GL_DEPTH_TEST); glDepthFunc(zt == 2 ? GL_ALWAYS : GL_LEQUAL); } else glDisable(GL_DEPTH_TEST); }
            if (zw != d.zwrite) { zw = d.zwrite; glDepthMask(zw ? GL_TRUE : GL_FALSE); }
            if (dc != d.decal) { dc = d.decal; if (dc) glEnable(GL_POLYGON_OFFSET_FILL); else glDisable(GL_POLYGON_OFFSET_FILL); }
            if (bl != d.blend) { if (d.blend) { if (bl <= 0) glEnable(GL_BLEND); glBlendFunc(fac[(d.blend >> 1) & 7], fac[(d.blend >> 4) & 7]); } else glDisable(GL_BLEND); bl = d.blend; }
            glDrawElements(GL_TRIANGLES, (GLsizei)(c.count - skip), GL_UNSIGNED_SHORT, (const void*)(uintptr_t)((c.first + skip) * 2));
            draws++; o = &d;
        }
        (void)o;
        if (active > 0) glActiveTexture(GL_TEXTURE0);
        glBindBuffer(GL_ARRAY_BUFFER, 0); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        verts.clear(); idx.clear(); states.clear(); cmds.clear(); st_dirty = true;
        for (auto& v : vtx) v.gi = -1;
    }
    // Fragment shaders on the Mali-400 only have 16-bit floats: a floor texture that has repeated 30 times by the edge of the stage would be
    // sampled a whole texel or more off, differently in every frame. Move the texture origin by whole repeats so coordinates stay small.
    void center_uv(const Cmd& c, const float* u, const uint8_t* per, float* o) const {
        float lo[2] = { 1e9f, 1e9f }, hi[2] = { -1e9f, -1e9f };
        for (uint32_t i = c.first, e = c.first + c.count; i < e; i++) {
            const GlVertex& v = verts[idx[i]];
            if (v.s < lo[0]) lo[0] = v.s; if (v.s > hi[0]) hi[0] = v.s; if (v.t < lo[1]) lo[1] = v.t; if (v.t > hi[1]) hi[1] = v.t;
        }
        for (int k = 0; k < 2; k++) {
            o[k] = u[k]; o[k + 2] = u[k + 2];
            if (!per[k] || u[k + 2] == 0) continue;
            const float mid = ((lo[k] + hi[k]) * 0.5f - u[k]) * u[k + 2], n = floorf(mid / per[k] + 0.5f) * per[k];
            o[k] += n / u[k + 2];
            if (g_dbg) arm_log("uv range %d: %.1f..%.1f -> %.1f..%.1f\n", k, (lo[k] - u[k]) * u[k + 2], (hi[k] - u[k]) * u[k + 2], (lo[k] - o[k]) * u[k + 2], (hi[k] - o[k]) * u[k + 2]);
        }
    }
    static void setu(Prog& p, int k, int loc, const float* v) {
        GLint l = p.loc[loc]; if (l < 0) return;
        if (p.has[k] && !memcmp(p.cur[k], v, 16)) return;
        memcpy(p.cur[k], v, 16); p.has[k] = true;
        if (loc == U_PRIMLOD) glUniform1f(l, v[0]); else glUniform4fv(l, 1, v);
    }
    uint32_t draws = 0;
    GLuint white = 0;
    GLuint white_tex() {
        if (!white) {
            glGenTextures(1, &white); glBindTexture(GL_TEXTURE_2D, white);
            uint32_t px = 0xFFFFFFFFu;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &px);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        return white;
    }

    // ------------------------------------------------------------------ geometry
    void update_mvp() { if (mvp_dirty) { mvp = mtx_mul(mv[mvtop], proj); mvp_dirty = false; mvp_fix_valid = false; } }

    // directions are brought into model space once per matrix (as the microcode does) instead of turning every normal
    void model_dir(float x, float y, float z, float* o) const {
        const Mtx& M = mv[mvtop];
        float a = M.m[0][0] * x + M.m[0][1] * y + M.m[0][2] * z, b = M.m[1][0] * x + M.m[1][1] * y + M.m[1][2] * z, c = M.m[2][0] * x + M.m[2][1] * y + M.m[2][2] * z;
        float l = a * a + b * b + c * c; l = l > 0 ? 1.0f / sqrtf(l) : 0;
        o[0] = a * l; o[1] = b * l; o[2] = c * l;
    }

    void load_vertices(uint32_t addr, int n, int v0) {
        update_mvp();
        if ((geom & GM_LIGHTING) && lights_dirty) {
            for (int l = 0; l < numlights; l++) { model_dir(lights[l].dx, lights[l].dy, lights[l].dz, ldir[l]); for (float& f : ldir[l]) f *= 1.0f / 127.0f; }
            for (int l = 0; l < 2; l++) { model_dir(lookat[l][0], lookat[l][1], lookat[l][2], lookm[l]); for (float& f : lookm[l]) f *= 1.0f / 127.0f; }
            lights_dirty = false;
        }
        const float fy = vp_flipy, ks = tex_sc * (1.0f / 32.0f), kt = tex_tc * (1.0f / 32.0f);
        const uint32_t base = phys(addr);
#if defined(__ARM_NEON)
        const float flip[4] = { 1, fy, 1, 1 }; const float32x4_t F = vld1q_f32(flip);
        const float32x4_t R0 = vmulq_f32(vld1q_f32(mvp.m[0]), F), R1 = vmulq_f32(vld1q_f32(mvp.m[1]), F), R2 = vmulq_f32(vld1q_f32(mvp.m[2]), F), R3 = vmulq_f32(vld1q_f32(mvp.m[3]), F);
#endif
        for (int i = 0; i < n; i++) {
            const uint32_t p = base + i * 16;
            const uint32_t w0 = rd32(p), w1 = rd32(p + 4), w2 = rd32(p + 8), w3 = rd32(p + 12);
            Vtx& v = vtx[(v0 + i) & 63];
            v.gi = -1;
            const float x = (float)(int16_t)(w0 >> 16), y = (float)(int16_t)w0, z = (float)(int16_t)(w1 >> 16);
#if defined(__ARM_NEON)
            vst1q_f32(&v.x, vmlaq_n_f32(vmlaq_n_f32(vmlaq_n_f32(R3, R0, x), R1, y), R2, z));
#else
            v.x = x * mvp.m[0][0] + y * mvp.m[1][0] + z * mvp.m[2][0] + mvp.m[3][0];
            v.y = (x * mvp.m[0][1] + y * mvp.m[1][1] + z * mvp.m[2][1] + mvp.m[3][1]) * fy;
            v.z = x * mvp.m[0][2] + y * mvp.m[1][2] + z * mvp.m[2][2] + mvp.m[3][2];
            v.w = x * mvp.m[0][3] + y * mvp.m[1][3] + z * mvp.m[2][3] + mvp.m[3][3];
#endif
            v.out = (uint8_t)((v.x < -v.w) | (v.x > v.w) << 1 | (v.y < -v.w) << 2 | (v.y > v.w) << 3 | (v.z < -v.w) << 4 | (v.z > v.w) << 5 | (v.w <= 0) << 6);
            v.s = (float)(int16_t)(w2 >> 16) * ks;
            v.t = (float)(int16_t)w2 * kt;
            if (geom & GM_LIGHTING) {
                const float nx = (float)(int8_t)(w3 >> 24), ny = (float)(int8_t)(w3 >> 16), nz = (float)(int8_t)(w3 >> 8);
                float r = lights[numlights].r, g = lights[numlights].g, b = lights[numlights].b;
                for (int l = 0; l < numlights; l++) {
                    const float d = nx * ldir[l][0] + ny * ldir[l][1] + nz * ldir[l][2];
                    if (d > 0) { r += lights[l].r * d; g += lights[l].g * d; b += lights[l].b * d; }
                }
                v.c[0] = r >= 1 ? 255 : (uint8_t)(r * 255.0f + 0.5f); v.c[1] = g >= 1 ? 255 : (uint8_t)(g * 255.0f + 0.5f); v.c[2] = b >= 1 ? 255 : (uint8_t)(b * 255.0f + 0.5f);
                if (geom & GM_TEXTURE_GEN) {
                    // reflection: the normal against the camera's right/up vectors, 0..1 over 1024 texels before the texture scale
                    float ds = nx * lookm[0][0] + ny * lookm[0][1] + nz * lookm[0][2], dt = nx * lookm[1][0] + ny * lookm[1][1] + nz * lookm[1][2];
                    ds = ds < -1 ? -1 : ds > 1 ? 1 : ds; dt = dt < -1 ? -1 : dt > 1 ? 1 : dt;
                    if (geom & GM_TEXTURE_GEN_LINEAR) { ds = acosf(-ds) * 0.31830989f; dt = acosf(-dt) * 0.31830989f; }
                    else { ds = ds * 0.5f + 0.5f; dt = dt * 0.5f + 0.5f; }
                    v.s = ds * 1024.0f * tex_sc; v.t = dt * 1024.0f * tex_tc;
                }
            } else { v.c[0] = (uint8_t)(w3 >> 24); v.c[1] = (uint8_t)(w3 >> 16); v.c[2] = (uint8_t)(w3 >> 8); }
            v.c[3] = (uint8_t)w3;
            if (geom & GM_FOG) {
                float f = (v.w != 0 ? v.z / v.w : 0) * fog_fm + fog_fo;
                v.c[3] = f <= 0 ? 0 : f >= 255 ? 255 : (uint8_t)(f + 0.5f);
            }
        }
    }

    inline uint16_t put_vertex(Vtx& v) {
        if (v.gi < 0) { v.gi = (int32_t)verts.size(); verts.push_back(GlVertex{ v.x, v.y, v.z, v.w, v.s, v.t, { v.c[0], v.c[1], v.c[2], v.c[3] } }); }
        return (uint16_t)v.gi;
    }

    void tri(int i0, int i1, int i2) {
        Vtx &a = vtx[i0 & 63], &b = vtx[i1 & 63], &c = vtx[i2 & 63];
        if (a.out & b.out & c.out) return;                          // all three beyond the same edge of the view
        if ((geom & (GM_CULL_FRONT | GM_CULL_BACK))) {
            // twice the screen area times the three w; the sign also holds for triangles that reach behind the camera
            float area = a.x * (b.y * c.w - c.y * b.w) + b.x * (c.y * a.w - a.y * c.w) + c.x * (a.y * b.w - b.y * a.w);
            if (area == 0) return;
            if ((geom & GM_CULL_BACK) && area < 0) return;
            if ((geom & GM_CULL_FRONT) && area > 0) return;
        }
        if (!begin_prim(false, tex_tile)) return;
        uint16_t k[3];
        if ((geom & GM_SHADING_SMOOTH) || !(memcmp(a.c, b.c, 4) | memcmp(a.c, c.c, 4))) { k[0] = put_vertex(a); k[1] = put_vertex(b); k[2] = put_vertex(c); }
        else {      // flat: all three take the first one's colour, so they cannot share vertices with neighbours
            const Vtx* q[3] = { &a, &b, &c };
            for (int i = 0; i < 3; i++) { k[i] = (uint16_t)verts.size(); verts.push_back(GlVertex{ q[i]->x, q[i]->y, q[i]->z, q[i]->w, q[i]->s, q[i]->t, { a.c[0], a.c[1], a.c[2], a.c[3] } }); }
        }
        idx.insert(idx.end(), k, k + 3);
        cmds.back().count += 3;
    }

    void rect_verts(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1, int tile, bool flip) {
        if (!begin_prim(true, tile)) return;
        const float X0 = x0 / 160.0f - 1.0f, X1 = x1 / 160.0f - 1.0f, Y0 = 1.0f - y0 / 120.0f, Y1 = 1.0f - y1 / 120.0f;
        float Z = (omL & 4) ? (float)primz / 16352.0f - 1.0f : 0.0f; if (Z > 1) Z = 1;      // screen depth 0..0x7FE0
        const uint16_t k = (uint16_t)verts.size();
        verts.push_back(GlVertex{ X0, Y0, Z, 1, s0, t0, { 255, 255, 255, 255 } });
        verts.push_back(GlVertex{ X1, Y0, Z, 1, flip ? s0 : s1, flip ? t1 : t0, { 255, 255, 255, 255 } });      // flipped: s runs down the screen, t across
        verts.push_back(GlVertex{ X0, Y1, Z, 1, flip ? s1 : s0, flip ? t0 : t1, { 255, 255, 255, 255 } });
        verts.push_back(GlVertex{ X1, Y1, Z, 1, s1, t1, { 255, 255, 255, 255 } });
        const uint16_t q[6] = { k, (uint16_t)(k + 1), (uint16_t)(k + 2), (uint16_t)(k + 1), (uint16_t)(k + 3), (uint16_t)(k + 2) };
        idx.insert(idx.end(), q, q + 6);
        cmds.back().count += 6;
    }

    // ------------------------------------------------------------------ the command loop
    void run_dl(uint32_t addr, int depth) {
        if (depth > 12) return;
        uint32_t p = phys(addr);
        for (int guard = 0; guard < 400000; guard++, p += 8) {
            uint32_t w0 = rd32(p), w1 = rd32(p + 4);
            uint8_t op = w0 >> 24;
            if (g_dbg_cmds) arm_log("cmd %06X: %08X %08X\n", p, w0, w1);
            switch (op) {
            case G_NOOP: case G_SPNOOP: case G_CULLDL: case G_RDPLOADSYNC: case G_RDPPIPESYNC: case G_RDPTILESYNC:
            case G_RDPFULLSYNC: case G_LOAD_UCODE: case G_SETKEYGB: case G_SETKEYR: case G_SETCONVERT:
            case G_BRANCH_Z: case G_RDPHALF_1: case G_RDPHALF_2: case G_LINE3D:
                break;
            case G_ENDDL: return;
            case G_DL: {
                uint32_t target = w1;
                if ((w0 >> 16) & 0xFF) { p = phys(target) - 8; break; }       // branch: continue there, no return
                run_dl(target, depth + 1);
                break; }
            case G_VTX: {
                int n = (w0 >> 12) & 0xFF, v0 = ((w0 >> 1) & 0x7F) - n;
                if (v0 < 0) v0 = 0;
                load_vertices(w1, n, v0);
                break; }
            case G_MODIFYVTX: {
                int idx = ((w0 >> 1) & 0x7FFF); int where = (w0 >> 16) & 0xFF;
                if (where == 0x10) { Vtx& v = vtx[idx & 63]; v.gi = -1; v.c[0] = w1 >> 24; v.c[1] = w1 >> 16; v.c[2] = w1 >> 8; v.c[3] = w1; }
                else if (where == 0x14) { vtx[idx & 63].gi = -1; vtx[idx & 63].s = (int16_t)(w1 >> 16) / 32.0f * tex_sc; vtx[idx & 63].t = (int16_t)w1 / 32.0f * tex_tc; }
                break; }
            case G_TRI1:
                tri(((w0 >> 16) & 0xFF) >> 1, ((w0 >> 8) & 0xFF) >> 1, (w0 & 0xFF) >> 1);
                break;
            case G_TRI2: case G_QUAD:
                tri(((w0 >> 16) & 0xFF) >> 1, ((w0 >> 8) & 0xFF) >> 1, (w0 & 0xFF) >> 1);
                tri(((w1 >> 16) & 0xFF) >> 1, ((w1 >> 8) & 0xFF) >> 1, (w1 & 0xFF) >> 1);
                break;
            case G_MTX: {
                uint32_t prm = (w0 & 0xFF) ^ 1;      // F3DEX2 inverts the push bit
                Mtx m;
                uint32_t a = phys(w1);
                for (int i = 0; i < 16; i++) {
                    int32_t iv = rd16s(a + i * 2); uint16_t fv = rd16(a + 32 + i * 2);
                    m.m[i >> 2][i & 3] = (float)iv + fv / 65536.0f;
                }
                if (prm & 4) {
                    proj = (prm & 2) ? m : mtx_mul(m, proj);
                } else {
                    if ((prm & 1) && mvtop < 30) { mv[mvtop + 1] = mv[mvtop]; mvtop++; }
                    mv[mvtop] = (prm & 2) ? m : mtx_mul(m, mv[mvtop]);
                    lights_dirty = true;
                }
                mvp_dirty = true;
                break; }
            case G_POPMTX: {
                int n = (w1 >> 6); if (n < 1) n = 1;
                mvtop -= n; if (mvtop < 0) mvtop = 0;
                mvp_dirty = lights_dirty = true;
                break; }
            case G_GEOMETRYMODE: touch(); geom = (geom & w0) | w1; break;
            case G_MOVEWORD: {
                int idx = (w0 >> 16) & 0xFF; uint32_t off = w0 & 0xFFFF;
                if (idx == 0) {
                    // gSPInsertMatrix: overwrites two 16-bit halves of the combined matrix (0x00..0x1F integer parts, 0x20..0x3F fractions).
                    // Camera-facing objects (fireballs, effects, items) replace the rotation part this way after gSPMvpRecalc.
                    update_mvp();
                    if (!mvp_fix_valid) { for (int i = 0; i < 16; i++) mvp_fix[i] = (int32_t)(int64_t)(mvp.m[i >> 2][i & 3] * 65536.0f); mvp_fix_valid = true; }
                    int e = (off & 0x1F) >> 1;
                    for (int k = 0; k < 2; k++) {
                        uint32_t h = k ? (w1 & 0xFFFF) : (w1 >> 16); int i = (e + k) & 15; uint32_t c = (uint32_t)mvp_fix[i];
                        c = (off & 0x20) ? ((c & 0xFFFF0000u) | h) : ((c & 0xFFFFu) | (h << 16));
                        mvp_fix[i] = (int32_t)c; mvp.m[i >> 2][i & 3] = (float)(int32_t)c / 65536.0f;
                    }
                }
                else if (idx == 2) { numlights = (w1 & 0xFFFF) / 24; if (numlights > 7) numlights = 7; lights_dirty = true; }
                else if (idx == 10) {
                    /* G_MW_LIGHTCOL: new colour for light slot off/24 (offset 0 is the first light, offset 24*numlights the ambient) */
                    int slot = off / 24;
                    if (g_dbg_lights) arm_log("LIGHTCOL off=%u slot=%d rgb %u %u %u\n", off, slot, w1 >> 24, (w1 >> 16) & 255, (w1 >> 8) & 255);
                    if (off % 24 == 0 && slot < 9) { Light& L = lights[slot]; L.r = (w1 >> 24) / 255.f; L.g = ((w1 >> 16) & 255) / 255.f; L.b = ((w1 >> 8) & 255) / 255.f; }
                }
                else if (idx == 6) seg[(off >> 2) & 15] = w1 & 0xFFFFFF;
                else if (idx == 8) { fog_fm = (int16_t)(w1 >> 16); fog_fo = (int16_t)(w1 & 0xFFFF); }
                break; }
            case G_MOVEMEM: {
                int idx = w0 & 0xFF; uint32_t ofs = ((w0 >> 8) & 0xFF) * 8; uint32_t a = phys(w1);
                if (idx == 8) {
                    touch();
                    float sx = rd16s(a) * 0.25f, sy = rd16s(a + 2) * 0.25f, tx = rd16s(a + 8) * 0.25f, ty = rd16s(a + 10) * 0.25f;
                    vp_flipy = sy < 0 ? -1.0f : 1.0f;
                    float hw = fabsf(sx), hh = fabsf(sy);
                    vp_x = tx - hw; vp_y = ty - hh; vp_w = hw * 2; vp_h = hh * 2; vp_set = true;
                } else if (idx == 10) {
                    int slot = ofs / 24;
                    if (g_dbg_lights) { static int q; if (q++ < 30) arm_log("MOVEMEM light w0=%08x ofs=%u slot=%d rgb %d %d %d dir %d %d %d\n", w0, ofs, slot, rd8(a), rd8(a+1), rd8(a+2), (int8_t)rd8(a+8), (int8_t)rd8(a+9), (int8_t)rd8(a+10)); }
                    if (slot < 2) {      // gSPLookAt
                        float x = (int8_t)rd8(a + 8), y = (int8_t)rd8(a + 9), z = (int8_t)rd8(a + 10), l = sqrtf(x * x + y * y + z * z);
                        if (l > 0) { lookat[slot][0] = x / l; lookat[slot][1] = y / l; lookat[slot][2] = z / l; lights_dirty = true; }
                    }
                    if (slot >= 2 && slot - 2 < 9) {
                        Light& L = lights[slot - 2];
                        L.r = rd8(a) / 255.f; L.g = rd8(a + 1) / 255.f; L.b = rd8(a + 2) / 255.f;
                        float dx = (int8_t)rd8(a + 8), dy = (int8_t)rd8(a + 9), dz = (int8_t)rd8(a + 10);
                        float len = sqrtf(dx * dx + dy * dy + dz * dz); if (len > 0) { dx /= len; dy /= len; dz /= len; }
                        L.dx = dx; L.dy = dy; L.dz = dz; lights_dirty = true;
                    }
                }
                break; }
            case G_TEXTURE: {
                touch();
                tex_on = (w0 & 0xFE) != 0;
                tex_tile = (w0 >> 8) & 7;
                tex_sc = (w1 >> 16) / 65536.0f; tex_tc = (w1 & 0xFFFF) / 65536.0f;
                if ((w1 >> 16) == 0xFFFF) tex_sc = 1.0f; if ((w1 & 0xFFFF) == 0xFFFF) tex_tc = 1.0f;
                break; }
            case G_SETOTHERMODE_L: case G_SETOTHERMODE_H: {
                touch();
                int len = (w0 & 0xFF) + 1, sft = 32 - (int)((w0 >> 8) & 0xFF) - len;
                uint32_t mask = (len >= 32 ? 0xFFFFFFFFu : ((1u << len) - 1)) << sft;
                if (op == G_SETOTHERMODE_L) omL = (omL & ~mask) | (w1 & mask); else omH = (omH & ~mask) | (w1 & mask);
                break; }
            case G_RDPSETOTHERMODE: touch(); omH = (omH & 0xFF000000u) | (w0 & 0xFFFFFF); omL = w1; break;
            case G_SETCOMBINE: touch(); cw0 = w0 & 0xFFFFFF; cw1 = w1; break;
            case G_SETPRIMCOLOR: touch(); primlod = (w0 & 0xFF) / 255.0f; unpack(prim, w1); break;
            case G_SETENVCOLOR: touch(); unpack(env, w1); break;
            case G_SETFOGCOLOR: touch(); unpack(fogc, w1); break;
            case G_SETBLENDCOLOR: touch(); unpack(blendc, w1); break;
            case G_SETFILLCOLOR: {
                touch();
                fill_raw = w1;
                uint16_t c = w1 & 0xFFFF;
                fillc[0] = ((c >> 11) & 31) / 31.0f; fillc[1] = ((c >> 6) & 31) / 31.0f; fillc[2] = ((c >> 1) & 31) / 31.0f; fillc[3] = 1;
                break; }
            case G_SETSCISSOR: touch(); sc_ulx = (w0 >> 12) & 0xFFF; sc_uly = w0 & 0xFFF; sc_lrx = (w1 >> 12) & 0xFFF; sc_lry = w1 & 0xFFF; break;
            case G_SETPRIMDEPTH: primz = (int16_t)(w1 >> 16); break;
            case G_SETZIMG: touch(); zimg = w1; break;
            case G_SETTIMG: timg.fmt = (w0 >> 21) & 7; timg.siz = (w0 >> 19) & 3; timg.width = (w0 & 0xFFF) + 1; timg.addr = w1; break;
            case G_SETCIMG: touch(); cimg = w1; break;
            case G_SETTILE: {
                touch();
                Tile& t = tiles[(w1 >> 24) & 7];
                t.fmt = (w0 >> 21) & 7; t.siz = (w0 >> 19) & 3; t.line = (w0 >> 9) & 0x1FF; t.tmem = w0 & 0x1FF;
                t.palette = (w1 >> 20) & 15; t.cmt = (w1 >> 18) & 3; t.maskt = (w1 >> 14) & 15; t.shiftt = (w1 >> 10) & 15;
                t.cms = (w1 >> 8) & 3; t.masks = (w1 >> 4) & 15; t.shifts = w1 & 15;
                break; }
            case G_SETTILESIZE: {
                touch();
                Tile& t = tiles[(w1 >> 24) & 7];
                t.uls = (w0 >> 12) & 0xFFF; t.ult = w0 & 0xFFF; t.lrs = (w1 >> 12) & 0xFFF; t.lrt = w1 & 0xFFF; t.size_set = true;
                break; }
            case G_LOADBLOCK: {
                touch();
                const Tile& t = tiles[(w1 >> 24) & 7];
                int uls = (w0 >> 12) & 0xFFF, ult = w0 & 0xFFF;
                int bits = 4 << timg.siz;
                uint32_t texel0 = (uint32_t)ult * timg.width + uls;
                Load& l = loads[t.tmem & 511];
                l.src = phys(timg.addr) + (texel0 * bits) / 8; l.stride = 0; l.valid = true; l.block = true; l.dxt = w1 & 0xFFF; l.word0 = 0; l.line = 0;
                uint32_t texels = ((w1 >> 12) & 0xFFF) - uls + 1;
                own(t.tmem, timg.siz == SIZ_32 ? texels / 4 : (texels * bits + 63) / 64);
                break; }
            case G_LOADTILE: {
                touch();
                const Tile& t = tiles[(w1 >> 24) & 7];
                int uls = ((w0 >> 12) & 0xFFF) >> 2, ult = (w0 & 0xFFF) >> 2;
                int bits = 4 << timg.siz;
                Load& l = loads[t.tmem & 511];
                l.src = phys(timg.addr) + ((uint32_t)ult * timg.width + uls) * bits / 8;
                l.stride = (uint32_t)timg.width * bits / 8; l.valid = true; l.block = false; l.dxt = 0; l.word0 = 0; l.line = t.line;
                own(t.tmem, (uint32_t)t.line * ((((w1 & 0xFFF) >> 2) - ult + 1) & 1023));
                break; }
            case G_LOADTLUT: {
                touch();
                const Tile& t = tiles[(w1 >> 24) & 7];
                int count = ((w1 >> 14) & 0x3FF) + 1;
                int base = ((int)t.tmem - 256) & 255;
                uint32_t a = phys(timg.addr);
                for (int i = 0; i < count && base + i < 256; i++) tlut[base + i] = rd16(a + i * 2);
                for (int k = base >> 4; k < 16 && k <= (base + count - 1) >> 4; k++) {
                    const uint32_t* q = (const uint32_t*)&tlut[k * 16]; uint32_t h = 2166136261u;
                    for (int i = 0; i < 8; i++) { h = (h ^ q[i]) * 0x9E3779B1u; h ^= h >> 15; }
                    pal_hash[k] = h;
                }
                break; }
            case G_FILLRECT: {
                int x1 = (w0 >> 12) & 0xFFF, y1 = w0 & 0xFFF, x0 = (w1 >> 12) & 0xFFF, y0 = w1 & 0xFFF;
                uint32_t cyc = (omH >> 20) & 3;
if (zimg && phys(cimg) == phys(zimg)) { clear_depth(std::max(sc_ulx, x0), std::max(sc_uly, y0), std::min(sc_lrx, x1 + 4), std::min(sc_lry, y1 + 4)); break; }
                float fx1 = x1 * 0.25f, fy1 = y1 * 0.25f;
                if (cyc >= CYC_COPY) { fx1 += 1.0f; fy1 += 1.0f; }
                rect_verts(x0 * 0.25f, y0 * 0.25f, fx1, fy1, 0, 0, 0, 0, tex_tile, false);
                break; }
            case G_TEXRECT: case G_TEXRECTFLIP: {
                uint32_t h1w = rd32(p + 8 + 4), h2w = rd32(p + 16 + 4);
                p += 16;
                int tile = (w1 >> 24) & 7;
                float x1 = ((w0 >> 12) & 0xFFF) * 0.25f, y1 = (w0 & 0xFFF) * 0.25f, x0 = ((w1 >> 12) & 0xFFF) * 0.25f, y0 = (w1 & 0xFFF) * 0.25f;
                float s = (int16_t)(h1w >> 16) / 32.0f, t = (int16_t)(h1w & 0xFFFF) / 32.0f;
                float dsdx = (int16_t)(h2w >> 16) / 1024.0f, dtdy = (int16_t)(h2w & 0xFFFF) / 1024.0f;
                uint32_t cyc = (omH >> 20) & 3;
                if (cyc >= CYC_COPY) { x1 += 1.0f; y1 += 1.0f; dsdx *= 0.25f; }
                if (g_dbg) arm_log("texrect tile%d (%.2f,%.2f)-(%.2f,%.2f) st=(%.2f,%.2f) dsdx=%.4f dtdy=%.4f cyc=%u\n", tile, x0, y0, x1, y1, s, t, dsdx, dtdy, cyc);
                float w = x1 - x0, h = y1 - y0;
                if (op == G_TEXRECTFLIP) rect_verts(x0, y0, x1, y1, s, t, s + dsdx * h, t + dtdy * w, tile, true);
                else rect_verts(x0, y0, x1, y1, s, t, s + dsdx * w, t + dtdy * h, tile, false);
                break; }
            default:
                break;
            }
        }
    }

    static void unpack(float* d, uint32_t v) {
        d[0] = ((v >> 24) & 255) / 255.0f; d[1] = ((v >> 16) & 255) / 255.0f; d[2] = ((v >> 8) & 255) / 255.0f; d[3] = (v & 255) / 255.0f;
    }

    // ------------------------------------------------------------------ presentation
    void present(const Target* pic) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
        glViewport(0, 0, winw, winh);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (pic) {
            // 4:3 picture with bars beside it, or over the whole screen (remix.ini stretch=1)
            float aw = (float)winw, ah = (float)winh, w = aw, h = aw * 3.0f / 4.0f;
            if (stretch) h = ah; else if (h > ah) { h = ah; w = ah * 4.0f / 3.0f; }
            // border=0: the black edge the game leaves around its picture stays outside (half a pixel more, for the smoothing)
            float s0 = 0, s1 = 1, t0 = 0, t1 = 1;
            if (!border && pic->box[2] > pic->box[0] && pic->box[3] > pic->box[1]) {
                const float mx = 10.5f / 320, my = 10.5f / 240;
                s0 = std::min(mx, (pic->box[0] + 0.5f) / rw); s1 = std::max(1 - mx, (pic->box[2] - 0.5f) / rw);
                t0 = std::min(my, (pic->box[1] + 0.5f) / rh); t1 = std::max(1 - my, (pic->box[3] - 0.5f) / rh);
            }
            float x0 = (aw - w) * 0.5f, y0 = (ah - h) * 0.5f;
            float X0 = x0 / aw * 2 - 1, X1 = (x0 + w) / aw * 2 - 1, Y0 = y0 / ah * 2 - 1, Y1 = (y0 + h) / ah * 2 - 1;
            const uint8_t W = 255;
            GlVertex q[4] = { { X0, Y0, 0, 1, s0, t0, { W, W, W, W } }, { X1, Y0, 0, 1, s1, t0, { W, W, W, W } }, { X0, Y1, 0, 1, s0, t1, { W, W, W, W } }, { X1, Y1, 0, 1, s1, t1, { W, W, W, W } } };
            glUseProgram(present_prog);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, pic->tex); glUniform1i(present_loc_tex, 0);
            glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &q[0].x);
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(GlVertex), &q[0].c);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &q[0].s);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        arm_window_swap();
    }
};

}  // namespace

uint32_t gfxtest_skipped() { return gfxtest_skipped_; }
uint32_t gfxtest_last_target() { return gfxtest_target_; }
std::unique_ptr<RendererContext> make_gles_renderer(uint8_t* rdram, WindowHandle) {
    auto r = std::make_unique<GlesRenderer>(rdram);
    if (!r->valid()) return nullptr;
    return r;
}
