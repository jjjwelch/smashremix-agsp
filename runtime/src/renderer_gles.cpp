// renderer_gles.cpp -- F3DEX2 display lists to OpenGL ES 2 (high-level emulation of the RSP microcode and the RDP).
// The game draws into one off-screen target at a multiple of 320x240; the VI step presents it letterboxed.
// Geometry is transformed on the CPU (like the microcode did), the RDP's combiner/blender become a generated fragment
// shader, textures are decoded from RDRAM when a tile is first used (keyed by their content).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include <GLES2/gl2.h>

#include "recomp.h"
#include "renderer.h"
#include "gfx_gbi.h"
extern "C" {
#include "arm_glue.h"
#include "arm_window.h"

std::atomic<int> g_dl_n{0}, g_pres_n{0};
static const bool g_dbg = getenv("GFX_DEBUG") != nullptr, g_dbg_cmds = getenv("GFX_CMDS") != nullptr, g_dbg_lights = getenv("GFX_LIGHTS") != nullptr, g_dbg_uv = getenv("GFX_UV") != nullptr, g_dbg_texdump = getenv("GFX_TEXDUMP") != nullptr;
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
    float x, y, z, w;       // clip space
    float r, g, b, a;       // shade (lit or vertex colour); a also carries fog
    float s, t;             // texels (scaled by the texture command), tile origin not yet subtracted
    float nx, ny, nz;       // unused after lighting
    bool lit_valid;
};

struct Tile {
    uint8_t fmt, siz, palette, cms, cmt, masks, maskt, shifts, shiftt;
    uint16_t line, tmem;
    int uls, ult, lrs, lrt;     // 10.2
    bool size_set;
};

struct Load { uint32_t src; uint32_t stride; bool valid; bool block; uint32_t dxt; };

struct Light { float r, g, b; float dx, dy, dz; };

struct GlVertex { float x, y, z, w, r, g, b, a, s, t; };

struct Prog { GLuint id; GLint loc[24]; };

enum { U_PRIM, U_ENV, U_FOG, U_BLEND, U_FILL, U_TEXA, U_TEXB, U_TEX0, U_TEX1, U_PRIMLOD, U_COUNT };

struct ShaderKey {
    uint32_t cw0, cw1;      // combiner words
    uint32_t mode;          // cycle type, flags
    uint32_t blend;         // blender bits
    bool operator==(const ShaderKey& o) const { return cw0 == o.cw0 && cw1 == o.cw1 && mode == o.mode && blend == o.blend; }
};
struct ShaderKeyHash { size_t operator()(const ShaderKey& k) const { return (size_t)(k.cw0 * 2654435761u ^ k.cw1 * 40503u ^ k.mode * 97u ^ k.blend * 31u); } };

struct TexEntry { GLuint id; int w, h; };

// ------------------------------------------------------------------------------------------------ renderer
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

    void send_dl(const OSTask* task) override {
        g_dl_n++;
        if (g_dl_n <= 6) arm_log("gfx: display list %d begins (data 0x%08x)\n", g_dl_n.load(), (unsigned)task->t.data_ptr);
        begin_frame_state();
        uint32_t dl = (uint32_t)task->t.data_ptr;
        run_dl(dl, 0);
        flush();
        drawn_any = true;
        if (g_dl_n <= 6) arm_log("gfx: display list %d done, glError 0x%x\n", g_dl_n.load(), (unsigned)glGetError());
    }

    void update_screen() override {
        auto* vi = get_vi_regs();
        bool blank = (vi->VI_ORIGIN_REG & 0xFFFFFF) == 0 && !drawn_any;
        g_pres_n++;
        if (g_pres_n <= 6) arm_log("gfx: present %d begins (blank %d)\n", g_pres_n.load(), (int)blank);
        present(blank);
        if (g_pres_n <= 6) arm_log("gfx: present %d done, glError 0x%x\n", g_pres_n.load(), (unsigned)glGetError());
        frames_presented++;
        arm_frame_presented();
    }

private:
    uint8_t* rdram;
    bool ok = false;
    bool drawn_any = false;
    uint32_t frames_presented = 0;
    int winw = 640, winh = 480;
    int rw = 640, rh = 480;             // render target
    float scale = 2.0f;
    GLuint fbo = 0, fbo_tex = 0, fbo_depth = 0;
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
    float primlod = 0;
    uint32_t fill_raw = 0;
    int fog_fm = 0, fog_fo = 0;
    int numlights = 0; Light lights[10]; bool lights_dirty = true;
    float vp_x = 0, vp_y = 0, vp_w = 320, vp_h = 240, vp_flipy = 1;     // N64 pixels
    bool vp_set = false;
    int sc_ulx = 0, sc_uly = 0, sc_lrx = 320 * 4, sc_lry = 240 * 4;
    float tex_sc = 1.0f, tex_tc = 1.0f; int tex_tile = 0; bool tex_on = false;
    Tile tiles[8];
    struct { uint8_t fmt, siz; uint16_t width; uint32_t addr; } timg{};
    uint32_t zimg = 0, cimg = 0;
    Load loads[512];
    uint16_t tlut[256];
    Vtx vtx[64];

    // -- batching
    std::vector<GlVertex> batch;
    bool batch_rect = false;
    bool state_dirty = true;
    std::unordered_map<ShaderKey, Prog, ShaderKeyHash> progs;
    std::unordered_map<uint64_t, TexEntry> texcache;
    std::unordered_map<uint64_t, TexEntry> rawcache;     // raw_key -> texture; w and h are the tile's own size here
    Prog flat_prog{};
    GLuint vsh = 0;
    uint64_t tex_hash[2] = {0, 0};
    GLuint cur_tex[2] = {0, 0};
    bool tex_dirty[2] = {true, true};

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

    void init_gl() {
        scale = (float)arm_cfg_int("renderscale", 2);
        if (scale < 1) scale = 1;
        rw = (int)(320 * scale); rh = (int)(240 * scale);
        glGenTextures(1, &fbo_tex);
        glBindTexture(GL_TEXTURE_2D, fbo_tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rw, rh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenRenderbuffers(1, &fbo_depth);
        glBindRenderbuffer(GL_RENDERBUFFER, fbo_depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, rw, rh);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fbo_tex, 0);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, fbo_depth);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) arm_log("gfx: framebuffer incomplete\n");
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        static const char* vs =
            "attribute vec4 aPos; attribute vec4 aColor; attribute vec2 aTex;\n"
            "uniform vec4 uTexA; uniform vec4 uTexB;\n"
            "varying lowp vec4 vColor; varying mediump vec2 vUV0; varying mediump vec2 vUV1;\n"
            "void main() { gl_Position = aPos; vColor = aColor; vUV0 = (aTex - uTexA.xy) * uTexA.zw; vUV1 = (aTex - uTexB.xy) * uTexB.zw; }\n";
        vsh = compile(GL_VERTEX_SHADER, vs);

        static const char* fs_flat =
            "precision mediump float; uniform vec4 uFill; void main() { gl_FragColor = uFill; }\n";
        GLuint f = compile(GL_FRAGMENT_SHADER, fs_flat);
        flat_prog.id = link(vsh, f);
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
        arm_log("gfx: render target %dx%d, window %dx%d\n", rw, rh, winw, winh);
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
        static const char* names[U_COUNT] = { "uPrim", "uEnv", "uFog", "uBlend", "uFill", "uTexA", "uTexB", "uTex0", "uTex1", "uPrimLod" };
        for (int i = 0; i < U_COUNT; i++) p.loc[i] = glGetUniformLocation(p.id, names[i]);
        p.loc[20] = (GLint)blend_mode;      // remembered with the program
        auto ins = progs.emplace(key, p);
        return &ins.first->second;
    }
    int blend_mode = 0;

    // ------------------------------------------------------------------ textures
    static uint64_t fnv(uint64_t h, uint8_t b) { return (h ^ b) * 1099511628211ull; }

    static uint32_t expand5(uint32_t v) { return (v << 3) | (v >> 2); }

    // decode the tile's texels from RDRAM into RGBA8; returns false if there is nothing to decode
    bool decode_tile(int ti, std::vector<uint32_t>& out, int& w, int& h, uint64_t& key) {
        const Tile& t = tiles[ti & 7];
        w = ((t.lrs - t.uls) >> 2) + 1;
        h = ((t.lrt - t.ult) >> 2) + 1;
        if (!t.size_set || w <= 0 || h <= 0 || w > 1024 || h > 1024) {
            // never sized: derive from the row length of what was loaded
            w = (t.line * 8 * 2) >> t.siz; if (w <= 0) w = 1; if (w > 256) w = 256;
            h = 1; (void)h;
            h = 32;
        }
        int bpp_bits = 4 << t.siz;
        const Load& ld = loads[t.tmem & 511];
        if (!ld.valid) { return false; }
        uint32_t stride = ld.block ? (uint32_t)t.line * (t.siz == SIZ_32 ? 16 : 8) : ld.stride;      // RGBA32 keeps half of each texel in each half of TMEM
        if (stride == 0) stride = (uint32_t)((w * bpp_bits + 7) / 8);
        int hmax = 4096 / (int)(stride ? stride : 1); if (hmax < 1) hmax = 1;
        if (h > hmax && ld.block) h = hmax;
        if (h > 512) h = 512;
        out.assign((size_t)w * h, 0);
        uint64_t hash = 14695981039346656037ull;
        hash = fnv(hash, t.fmt); hash = fnv(hash, t.siz); hash = fnv(hash, (uint8_t)w); hash = fnv(hash, (uint8_t)(w >> 8)); hash = fnv(hash, (uint8_t)h);
        uint32_t tlut_type = (omH >> 14) & 3;
        if (t.fmt == FMT_CI) {
            hash = fnv(hash, (uint8_t)tlut_type);
            int base = t.siz == SIZ_4 ? t.palette * 16 : 0, n = t.siz == SIZ_4 ? 16 : 256;
            for (int i = 0; i < n; i++) { hash = fnv(hash, (uint8_t)tlut[base + i]); hash = fnv(hash, (uint8_t)(tlut[base + i] >> 8)); }
        }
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
            // a block load leaves odd rows with their 32-bit halves swapped (the data is stored that way for it)
            for (int xo = 0; xo < w; xo++) {
                int x = wrapc(xo, t.masks, t.cms, w);
                // RDP: the fetch swaps odd tile rows; LoadBlock swaps the words of odd *load* lines, where the load line advances by dxt/2048 per word.
                // They cancel when dxt matches the tile line, so only data loaded with dxt 0 (pre-swapped in ROM) shows the swap.
                uint32_t odd = ld.block ? (y & 1) : 0;
                if (ld.block && ld.dxt && t.siz != SIZ_32) {
                    uint32_t xb = t.siz == SIZ_4 ? (uint32_t)(x >> 1) : t.siz == SIZ_8 ? (uint32_t)x : (uint32_t)(x * 2);
                    uint32_t wi = (uint32_t)y * (uint32_t)t.line + (xb >> 3);
                    odd ^= ((wi * ld.dxt) >> 11) & 1;
                }
                uint32_t sw = odd ? (t.siz == SIZ_32 ? 8u : 4u) : 0u;      // RGBA32: two texels per half word
                uint32_t r = 0, g = 0, b = 0, a = 255;
                switch (t.siz) {
                case SIZ_4: {
                    uint8_t byte = rd8(row + ((x >> 1) ^ sw));
                    uint8_t n = (x & 1) ? (byte & 15) : (byte >> 4);
                    hash = fnv(hash, n);
                    if (t.fmt == FMT_CI && !(tlut_type & 2)) { r = g = b = a = (uint32_t)(t.palette << 4 | n); }      // palettes off: the RDP uses the index itself
                    else if (t.fmt == FMT_CI) { uint16_t c = tlut[(t.palette * 16 + n) & 255]; tlut_color(c, tlut_type, r, g, b, a); }
                    else if (t.fmt == FMT_IA) { uint32_t i = ((n >> 1) << 5) | ((n >> 1) << 2) | ((n >> 1) >> 1); r = g = b = i; a = (n & 1) ? 255 : 0; }
                    else { r = g = b = a = n * 17; }
                    break; }
                case SIZ_8: {
                    uint8_t v = rd8(row + (x ^ sw));
                    hash = fnv(hash, v);
                    if (t.fmt == FMT_CI && !(tlut_type & 2)) { r = g = b = a = v; }
                    else if (t.fmt == FMT_CI) { uint16_t c = tlut[v]; tlut_color(c, tlut_type, r, g, b, a); }
                    else if (t.fmt == FMT_IA) { r = g = b = (v >> 4) * 17; a = (v & 15) * 17; }
                    else { r = g = b = a = v; }
                    break; }
                case SIZ_16: {
                    uint16_t v = (uint16_t)((rd8(row + ((x * 2) ^ sw)) << 8) | rd8(row + ((x * 2) ^ sw) + 1));
                    hash = fnv(hash, (uint8_t)v); hash = fnv(hash, (uint8_t)(v >> 8));
                    if (t.fmt == FMT_IA) { r = g = b = v >> 8; a = v & 255; }
                    else if (t.fmt == FMT_YUV) { r = g = b = v >> 8; }
                    else { r = expand5((v >> 11) & 31); g = expand5((v >> 6) & 31); b = expand5((v >> 1) & 31); a = (v & 1) ? 255 : 0; }
                    break; }
                default: {
                    uint32_t o = row + ((x * 4) ^ sw); r = rd8(o); g = rd8(o + 1); b = rd8(o + 2); a = rd8(o + 3);
                    hash = fnv(hash, (uint8_t)(r ^ g)); hash = fnv(hash, (uint8_t)(b ^ a));
                    break; }
                }
                out[(size_t)yo * w + xo] = r | (g << 8) | (b << 16) | (a << 24);
            }
        }
        key = hash;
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
        const Load& ld = loads[t.tmem & 511];
        if (!ld.valid) return false;
        int w = ((t.lrs - t.uls) >> 2) + 1, h = ((t.lrt - t.ult) >> 2) + 1;
        if (!t.size_set || w <= 0 || h <= 0 || w > 1024 || h > 1024) { w = (t.line * 8 * 2) >> t.siz; if (w <= 0) w = 1; if (w > 256) w = 256; h = 32; }
        uint32_t rowbytes = (uint32_t)((w * (4 << t.siz) + 7) / 8);
        uint32_t stride = ld.block ? (uint32_t)t.line * (t.siz == SIZ_32 ? 16 : 8) : ld.stride;
        if (!stride) stride = rowbytes;
        int hmax = 4096 / (int)stride; if (hmax < 1) hmax = 1;
        if (h > hmax && ld.block) h = hmax;
        if (h > 512) h = 512;
        uint32_t a = 0x9E3779B9u, b = 0x7F4A7C15u;
        auto mix = [&](uint32_t v) { a = (a ^ v) * 0x01000193u; a ^= a >> 15; b = (b + v) * 0x85EBCA6Bu; b = (b << 13) | (b >> 19); };
        mix((uint32_t)w | ((uint32_t)h << 16));
        mix(t.fmt | (t.siz << 3) | (t.cms << 5) | (t.cmt << 7) | (t.masks << 9) | (t.maskt << 13) | (t.palette << 17) | ((uint32_t)ld.block << 21) | ((((omH >> 12) & 3) != 0) << 22) | ((uint32_t)t.size_set << 23));
        mix(stride); mix(ld.block ? ld.dxt | ((uint32_t)t.line << 16) : 0);
        if (t.fmt == FMT_CI) {
            mix((omH >> 14) & 3);
            int base = t.siz == SIZ_4 ? t.palette * 16 : 0, n = t.siz == SIZ_4 ? 16 : 256;
            for (int i = 0; i < n; i += 2) mix(tlut[base + i] | ((uint32_t)tlut[base + i + 1] << 16));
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
        // most draws reuse a texture that is already uploaded: find it by the raw bytes and the tile set-up, without decoding
        uint64_t rk;
        if (!raw_key(ti, rk)) return 0;
        { auto r = rawcache.find(rk); if (r != rawcache.end()) { w = r->second.w; h = r->second.h; return r->second.id; } }
        std::vector<uint32_t> px;
        uint64_t key;
        if (!decode_tile(ti, px, w, h, key)) return 0;
        const Tile& t = tiles[ti & 7];
        bool bilerp = ((omH >> 12) & 3) != 0;
        bool rep_s = !(t.cms & 2) && t.masks != 0, rep_t = !(t.cmt & 2) && t.maskt != 0;
        int tw = w, th = h;
        if (rep_s) tw = pot_ceil(t.masks ? (1 << t.masks) : w);
        if (rep_t) th = pot_ceil(t.maskt ? (1 << t.maskt) : h);
        if (tw < w) tw = pot_ceil(w);
        if (th < h) th = pot_ceil(h);
        uint64_t k = key ^ ((uint64_t)tw * 0x9E3779B1ull) ^ ((uint64_t)th << 20) ^ ((uint64_t)(t.cms & 3) << 40) ^ ((uint64_t)(t.cmt & 3) << 42) ^
                     ((uint64_t)bilerp << 44) ^ ((uint64_t)rep_s << 45) ^ ((uint64_t)rep_t << 46);
        auto it = texcache.find(k);
        if (it != texcache.end()) { if (rawcache.size() > 6000) rawcache.clear(); rawcache[rk] = TexEntry{ it->second.id, w, h }; return it->second.id; }
        if (texcache.size() > 1500) { rawcache.clear(); for (auto& e : texcache) glDeleteTextures(1, &e.second.id); texcache.clear(); cur_tex[0] = cur_tex[1] = 0; }
        std::vector<uint32_t> up;
        const uint32_t* data = px.data();
        if (tw != w || th != h) {
            up.assign((size_t)tw * th, 0);
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++) up[(size_t)y * tw + x] = px[(size_t)(y < h ? y : h - 1) * w + (x < w ? x : w - 1)];
            data = up.data();
        }
        if (g_dbg_texdump) {
            static int nd = 0; char fn[64]; snprintf(fn, sizeof fn, "tex_%03d_%dx%d_f%ds%d_L%d_d%u_s%X_m%d%d.ppm", nd++, tw, th, t.fmt, t.siz, (int)t.line, loads[t.tmem & 511].dxt, loads[t.tmem & 511].src, (int)t.masks, (int)t.maskt);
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
        texcache[k] = TexEntry{ id, tw, th };
        rawcache[rk] = TexEntry{ id, w, h };
        return id;
    }

    // ------------------------------------------------------------------ batching and drawing
    void begin_frame_state() {
        for (int i = 0; i < 16; i++) seg[i] = 0;
        mvtop = 0; mv[0] = mtx_identity(); proj = mtx_identity(); mvp_dirty = true;
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        batch.clear();
        state_dirty = true;
        tex_dirty[0] = tex_dirty[1] = true;
    }

    void flush() {
        if (batch.empty()) return;
        // drawing into the depth buffer's memory (particles first put an opaque mask there, then blend the same quad on screen): never visible
        if (!(zimg && phys(cimg) == phys(zimg))) draw_batch();
        batch.clear();
    }

    void draw_batch() {
        { static int lim = getenv("GFX_STOP") ? atoi(getenv("GFX_STOP")) : 1 << 30; if ((int)draws >= lim) return; }
        uint32_t cyc = (omH >> 20) & 3;
        bool fillmode = cyc == CYC_FILL;
        Prog* p;
        ShaderKey key{};
        bool zbuf_on = (geom & GM_ZBUFFER) && (omL & 0x10) && !batch_rect;
        bool tex_on_now = false;
        int w0 = 1, h0 = 1, w1 = 1, h1 = 1;
        GLuint t0 = 0, t1 = 0;
        if (fillmode) {
            p = &flat_prog;
        } else {
            key.cw0 = cw0; key.cw1 = cw1;
            tex_on_now = true;
            key.mode = cyc | ((omL & 3) << 2) | (1u << 4);
            key.blend = omL;
            p = get_prog(key);
            if (p->loc[U_TEX0] >= 0) t0 = get_texture(tex_tile_cur, w0, h0);          // samplers the shader never reads are optimised out
            if (p->loc[U_TEX1] >= 0) t1 = get_texture((tex_tile_cur + 1) & 7, w1, h1);
            if (!t0) { t0 = white_tex(); w0 = h0 = 1; }
            if (!t1) { t1 = white_tex(); w1 = h1 = 1; }
        }
        if (g_dbg && !fillmode) {
            const Tile& d = tiles[tex_tile_cur & 7]; const Load& dl = loads[d.tmem & 511];
            arm_log("draw n=%zu rect=%d cyc=%u cw=%06X/%08X om=%08X/%08X tile%d fmt%d siz%d line%d tmem%d st=(%d,%d)-(%d,%d) sized%d cm%d/%d mask%d/%d  load src=%06X stride=%u block=%d valid=%d tex %dx%d\n",
                    batch.size() / 3, (int)batch_rect, cyc, cw0, cw1, omH, omL, tex_tile_cur, d.fmt, d.siz, d.line, d.tmem, d.uls, d.ult, d.lrs, d.lrt, d.size_set, d.cms, d.cmt, d.masks, d.maskt, dl.src, dl.stride, dl.block, dl.valid, w0, h0);
        }
        if (g_dbg && !fillmode) for (size_t k = 0; k < batch.size() && k < 6; k++)
            arm_log("   v%zu pos %.3f %.3f %.3f %.3f  col %.2f %.2f %.2f %.2f  st %.3f %.3f\n", k, batch[k].x, batch[k].y, batch[k].z, batch[k].w, batch[k].r, batch[k].g, batch[k].b, batch[k].a, batch[k].s, batch[k].t);
        glUseProgram(p->id);
        // viewport / scissor
        if (batch_rect) glViewport(0, 0, rw, rh);
        else glViewport((GLint)(vp_x * scale), (GLint)((240.0f - (vp_y + vp_h)) * scale), (GLsizei)(vp_w * scale), (GLsizei)(vp_h * scale));
        glEnable(GL_SCISSOR_TEST);
        {
            int x0 = (int)(sc_ulx * 0.25f * scale), x1 = (int)(sc_lrx * 0.25f * scale);
            int y0 = (int)((240 - sc_lry * 0.25f) * scale), y1 = (int)((240 - sc_uly * 0.25f) * scale);
            if (x1 < x0) x1 = x0; if (y1 < y0) y1 = y0;
            glScissor(x0, y0, x1 - x0, y1 - y0);
        }
        // depth
        if (zbuf_on) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(GL_LEQUAL);
            glDepthMask((omL & 0x20) ? GL_TRUE : GL_FALSE);
        } else {
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
        }
        if (!fillmode && ((omL >> 10) & 3) == 2 && zbuf_on) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(-1.0f, -1.0f); } else glDisable(GL_POLYGON_OFFSET_FILL);
        // blend
        int bm = fillmode ? 0 : p->loc[20];
        if (bm & 1) {
            static const GLenum fac[] = { GL_ONE, GL_ZERO, GL_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO };
            glEnable(GL_BLEND);
            glBlendFunc(fac[(bm >> 4) & 15], fac[(bm >> 8) & 15]);
        } else glDisable(GL_BLEND);
        glDisable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

        const Tile& tl0 = tiles[tex_tile_cur & 7];
        const Tile& tl1 = tiles[(tex_tile_cur + 1) & 7];
        if (fillmode) {
            glUniform4f(p->loc[U_FILL], fillc[0], fillc[1], fillc[2], 1.0f);
            glUniform4f(p->loc[U_TEXA], 0, 0, 1, 1);
            glUniform4f(p->loc[U_TEXB], 0, 0, 1, 1);
        } else {
            glUniform4fv(p->loc[U_PRIM], 1, prim);
            glUniform4fv(p->loc[U_ENV], 1, env);
            glUniform4fv(p->loc[U_FOG], 1, fogc);
            glUniform4fv(p->loc[U_BLEND], 1, blendc);
            if (p->loc[U_PRIMLOD] >= 0) glUniform1f(p->loc[U_PRIMLOD], primlod);
            glUniform4f(p->loc[U_TEXA], tl0.uls * 0.25f, tl0.ult * 0.25f, 1.0f / (float)w0, 1.0f / (float)h0);
            glUniform4f(p->loc[U_TEXB], tl1.uls * 0.25f, tl1.ult * 0.25f, 1.0f / (float)w1, 1.0f / (float)h1);
            // the texture may be padded to a power of two: the shader divides by the real size, GL wraps at the padded one
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, t0); glUniform1i(p->loc[U_TEX0], 0);
            glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, t1); glUniform1i(p->loc[U_TEX1], 1);
            glActiveTexture(GL_TEXTURE0);
            // padded size correction
            for (int k = 0; k < 2; k++) {
                int ti = (tex_tile_cur + k) & 7;
                (void)ti;
            }
        }
        (void)tex_on_now;
        glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
        const GlVertex* v = batch.data();
        glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &v->x);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &v->r);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &v->s);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)batch.size());
        draws++;
    }
    int tex_tile_cur = 0;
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

    // a state change that affects drawing flushes what was collected under the old state
    void touch() { if (!batch.empty()) flush(); }

    void emit(const GlVertex& a, const GlVertex& b, const GlVertex& c, bool rect) {
        if (rect != batch_rect && !batch.empty()) flush();
        batch_rect = rect;
        tex_tile_cur = tex_tile;
        batch.push_back(a); batch.push_back(b); batch.push_back(c);
        if (batch.size() > 3000) flush();
    }

    // ------------------------------------------------------------------ geometry
    void update_mvp() { if (mvp_dirty) { mvp = mtx_mul(mv[mvtop], proj); mvp_dirty = false; mvp_fix_valid = false; } }

    void load_vertices(uint32_t addr, int n, int v0) {
        update_mvp();
        const Mtx& M = mv[mvtop];
        for (int i = 0; i < n; i++) {
            uint32_t p = phys(addr) + i * 16;
            Vtx& v = vtx[(v0 + i) & 63];
            float x = rd16s(p), y = rd16s(p + 2), z = rd16s(p + 4);
            v.x = x * mvp.m[0][0] + y * mvp.m[1][0] + z * mvp.m[2][0] + mvp.m[3][0];
            v.y = x * mvp.m[0][1] + y * mvp.m[1][1] + z * mvp.m[2][1] + mvp.m[3][1];
            v.z = x * mvp.m[0][2] + y * mvp.m[1][2] + z * mvp.m[2][2] + mvp.m[3][2];
            v.w = x * mvp.m[0][3] + y * mvp.m[1][3] + z * mvp.m[2][3] + mvp.m[3][3];
            v.s = rd16s(p + 8) * (1.0f / 32.0f) * tex_sc;
            v.t = rd16s(p + 10) * (1.0f / 32.0f) * tex_tc;
            uint8_t c0 = rd8(p + 12), c1 = rd8(p + 13), c2 = rd8(p + 14), c3 = rd8(p + 15);
            if (geom & GM_LIGHTING) {
                if (i == 0 && g_dbg_lights) { static int q; if (q++ < 24) { arm_log("LIGHTS n=%d amb %.2f %.2f %.2f", numlights, lights[numlights].r, lights[numlights].g, lights[numlights].b); for (int l = 0; l < numlights; l++) arm_log(" | c %.2f %.2f %.2f d %.2f %.2f %.2f", lights[l].r, lights[l].g, lights[l].b, lights[l].dx, lights[l].dy, lights[l].dz); arm_log("  n0=%d,%d,%d\n", (int8_t)c0, (int8_t)c1, (int8_t)c2); } }
                float nx = (int8_t)c0, ny = (int8_t)c1, nz = (int8_t)c2;
                float tx = nx * M.m[0][0] + ny * M.m[1][0] + nz * M.m[2][0];
                float ty = nx * M.m[0][1] + ny * M.m[1][1] + nz * M.m[2][1];
                float tz = nx * M.m[0][2] + ny * M.m[1][2] + nz * M.m[2][2];
                float len = sqrtf(tx * tx + ty * ty + tz * tz);
                if (len > 0) { tx /= len; ty /= len; tz /= len; }
                float r = lights[numlights].r, g = lights[numlights].g, b = lights[numlights].b;
                for (int l = 0; l < numlights; l++) {
                    float d = tx * lights[l].dx + ty * lights[l].dy + tz * lights[l].dz;
                    if (d > 0) { r += lights[l].r * d; g += lights[l].g * d; b += lights[l].b * d; }
                }
                v.r = r > 1 ? 1 : r; v.g = g > 1 ? 1 : g; v.b = b > 1 ? 1 : b; v.a = c3 / 255.0f;
                if (geom & GM_TEXTURE_GEN) {
                    // reflection: the normal against the camera's right/up vectors, 0..1 over 1024 texels before the texture scale
                    float ds = tx * lookat[0][0] + ty * lookat[0][1] + tz * lookat[0][2], dt = tx * lookat[1][0] + ty * lookat[1][1] + tz * lookat[1][2];
                    ds = ds < -1 ? -1 : ds > 1 ? 1 : ds; dt = dt < -1 ? -1 : dt > 1 ? 1 : dt;
                    if (geom & GM_TEXTURE_GEN_LINEAR) { ds = acosf(-ds) * 0.31830989f; dt = acosf(-dt) * 0.31830989f; }
                    else { ds = ds * 0.5f + 0.5f; dt = dt * 0.5f + 0.5f; }
                    v.s = ds * 1024.0f * tex_sc; v.t = dt * 1024.0f * tex_tc;
                }
            } else {
                v.r = c0 / 255.0f; v.g = c1 / 255.0f; v.b = c2 / 255.0f; v.a = c3 / 255.0f;
            }
            if (geom & GM_FOG) {
                float zn = v.w != 0 ? v.z / v.w : 0;
                float f = zn * fog_fm + fog_fo;
                v.a = f < 0 ? 0 : (f > 255 ? 1.0f : f / 255.0f);
            }
        }
    }

    void tri(int i0, int i1, int i2) {
        Vtx* a = &vtx[i0 & 63]; Vtx* b = &vtx[i1 & 63]; Vtx* c = &vtx[i2 & 63];
        if (a->w > 0 && b->w > 0 && c->w > 0 && (geom & (GM_CULL_FRONT | GM_CULL_BACK))) {
            float ax = a->x / a->w, ay = a->y / a->w, bx = b->x / b->w, by = b->y / b->w, cx = c->x / c->w, cy = c->y / c->w;
            float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
            if (vp_flipy < 0) area = -area;
            if (area == 0) return;
            if ((geom & GM_CULL_BACK) && area < 0) return;
            if ((geom & GM_CULL_FRONT) && area > 0) return;
        }
        bool smooth = (geom & GM_SHADING_SMOOTH) != 0;
        auto mk = [&](const Vtx* v, const Vtx* flat) {
            GlVertex g;
            g.x = v->x; g.y = v->y * vp_flipy; g.z = v->z; g.w = v->w;
            const Vtx* cv = smooth ? v : flat;
            g.r = cv->r; g.g = cv->g; g.b = cv->b; g.a = cv->a;
            g.s = v->s; g.t = v->t;
            return g;
        };
        emit(mk(a, a), mk(b, a), mk(c, a), false);
    }

    void rect_verts(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1) {
        // pixels (N64, 320x240) to clip space
        auto nx = [](float x) { return x / 160.0f - 1.0f; };
        auto ny = [](float y) { return 1.0f - y / 120.0f; };
        GlVertex v[4];
        float X0 = nx(x0), X1 = nx(x1), Y0 = ny(y0), Y1 = ny(y1);
        v[0] = { X0, Y0, 0, 1, 1, 1, 1, 1, s0, t0 };
        v[1] = { X1, Y0, 0, 1, 1, 1, 1, 1, s1, t0 };
        v[2] = { X0, Y1, 0, 1, 1, 1, 1, 1, s0, t1 };
        v[3] = { X1, Y1, 0, 1, 1, 1, 1, 1, s1, t1 };
        emit(v[0], v[1], v[2], true);
        emit(v[1], v[3], v[2], true);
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
            case G_RDPFULLSYNC: case G_LOAD_UCODE: case G_SETKEYGB: case G_SETKEYR: case G_SETCONVERT: case G_SETPRIMDEPTH:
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
                if (where == 0x10) { vtx[idx & 63].r = ((w1 >> 24) & 255) / 255.f; vtx[idx & 63].g = ((w1 >> 16) & 255) / 255.f; vtx[idx & 63].b = ((w1 >> 8) & 255) / 255.f; vtx[idx & 63].a = (w1 & 255) / 255.f; }
                else if (where == 0x14) { vtx[idx & 63].s = (int16_t)(w1 >> 16) / 32.0f * tex_sc; vtx[idx & 63].t = (int16_t)w1 / 32.0f * tex_tc; }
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
                touch();
                if (prm & 4) {
                    proj = (prm & 2) ? m : mtx_mul(m, proj);
                } else {
                    if ((prm & 1) && mvtop < 30) { mv[mvtop + 1] = mv[mvtop]; mvtop++; }
                    mv[mvtop] = (prm & 2) ? m : mtx_mul(m, mv[mvtop]);
                }
                mvp_dirty = true;
                break; }
            case G_POPMTX: {
                int n = (w1 >> 6); if (n < 1) n = 1;
                mvtop -= n; if (mvtop < 0) mvtop = 0;
                mvp_dirty = true;
                break; }
            case G_GEOMETRYMODE: touch(); geom = (geom & w0) | w1; break;
            case G_MOVEWORD: {
                int idx = (w0 >> 16) & 0xFF; uint32_t off = w0 & 0xFFFF;
                if (idx == 0) {
                    // gSPInsertMatrix: overwrites two 16-bit halves of the combined matrix (0x00..0x1F integer parts, 0x20..0x3F fractions).
                    // Camera-facing objects (fireballs, effects, items) replace the rotation part this way after gSPMvpRecalc.
                    touch();
                    update_mvp();
                    if (!mvp_fix_valid) { for (int i = 0; i < 16; i++) mvp_fix[i] = (int32_t)(int64_t)(mvp.m[i >> 2][i & 3] * 65536.0f); mvp_fix_valid = true; }
                    int e = (off & 0x1F) >> 1;
                    for (int k = 0; k < 2; k++) {
                        uint32_t h = k ? (w1 & 0xFFFF) : (w1 >> 16); int i = (e + k) & 15; uint32_t c = (uint32_t)mvp_fix[i];
                        c = (off & 0x20) ? ((c & 0xFFFF0000u) | h) : ((c & 0xFFFFu) | (h << 16));
                        mvp_fix[i] = (int32_t)c; mvp.m[i >> 2][i & 3] = (float)(int32_t)c / 65536.0f;
                    }
                }
                else if (idx == 2) { numlights = (w1 & 0xFFFF) / 24; if (numlights > 7) numlights = 7; }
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
                        if (l > 0) { lookat[slot][0] = x / l; lookat[slot][1] = y / l; lookat[slot][2] = z / l; }
                    }
                    if (slot >= 2 && slot - 2 < 9) {
                        Light& L = lights[slot - 2];
                        L.r = rd8(a) / 255.f; L.g = rd8(a + 1) / 255.f; L.b = rd8(a + 2) / 255.f;
                        float dx = (int8_t)rd8(a + 8), dy = (int8_t)rd8(a + 9), dz = (int8_t)rd8(a + 10);
                        float len = sqrtf(dx * dx + dy * dy + dz * dz); if (len > 0) { dx /= len; dy /= len; dz /= len; }
                        L.dx = dx; L.dy = dy; L.dz = dz;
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
            case G_SETTIMG: timg.fmt = (w0 >> 21) & 7; timg.siz = (w0 >> 19) & 3; timg.width = (w0 & 0xFFF) + 1; timg.addr = w1; break;
            case G_SETZIMG: zimg = w1; break;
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
                l.src = phys(timg.addr) + (texel0 * bits) / 8; l.stride = 0; l.valid = true; l.block = true; l.dxt = w1 & 0xFFF;
                break; }
            case G_LOADTILE: {
                touch();
                const Tile& t = tiles[(w1 >> 24) & 7];
                int uls = ((w0 >> 12) & 0xFFF) >> 2, ult = (w0 & 0xFFF) >> 2;
                int bits = 4 << timg.siz;
                Load& l = loads[t.tmem & 511];
                l.src = phys(timg.addr) + ((uint32_t)ult * timg.width + uls) * bits / 8;
                l.stride = (uint32_t)timg.width * bits / 8; l.valid = true; l.block = false;
                break; }
            case G_LOADTLUT: {
                touch();
                const Tile& t = tiles[(w1 >> 24) & 7];
                int count = ((w1 >> 14) & 0x3FF) + 1;
                int base = ((int)t.tmem - 256) & 255;
                uint32_t a = phys(timg.addr);
                for (int i = 0; i < count && base + i < 256; i++) tlut[base + i] = rd16(a + i * 2);
                break; }
            case G_FILLRECT: {
                int x1 = (w0 >> 12) & 0xFFF, y1 = w0 & 0xFFF, x0 = (w1 >> 12) & 0xFFF, y0 = w1 & 0xFFF;
                uint32_t cyc = (omH >> 20) & 3;
                if (phys(cimg) == phys(zimg) && zimg) { touch(); glEnable(GL_SCISSOR_TEST); glDepthMask(GL_TRUE); glClearDepthf(1.0f); glClear(GL_DEPTH_BUFFER_BIT); break; }
                float fx1 = x1 * 0.25f, fy1 = y1 * 0.25f;
                if (cyc >= CYC_COPY) { fx1 += 1.0f; fy1 += 1.0f; }
                rect_verts(x0 * 0.25f, y0 * 0.25f, fx1, fy1, 0, 0, 0, 0);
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
                int save = tex_tile; tex_tile = tile;
                float w = x1 - x0, h = y1 - y0;
                float s1 = s + dsdx * w, t1 = t + dtdy * h;
                if (op == G_TEXRECTFLIP) { float a = dsdx; (void)a; rect_verts(x0, y0, x1, y1, s, t, s + dtdy * h, t + dsdx * w); }
                else rect_verts(x0, y0, x1, y1, s, t, s1, t1);
                // the texture is chosen at flush: keep the tile of this rect
                flush();
                tex_tile = save;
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
    void present(bool blank) {
        flush();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); glDisable(GL_CULL_FACE);
        glViewport(0, 0, winw, winh);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (!blank) {
            // 4:3 picture, letterboxed
            float aw = (float)winw, ah = (float)winh, w = aw, h = aw * 3.0f / 4.0f;
            if (h > ah) { h = ah; w = ah * 4.0f / 3.0f; }
            float x0 = (aw - w) * 0.5f, y0 = (ah - h) * 0.5f;
            float X0 = x0 / aw * 2 - 1, X1 = (x0 + w) / aw * 2 - 1, Y0 = y0 / ah * 2 - 1, Y1 = (y0 + h) / ah * 2 - 1;
            GlVertex v[4] = { { X0, Y0, 0, 1, 1, 1, 1, 1, 0, 0 }, { X1, Y0, 0, 1, 1, 1, 1, 1, 1, 0 }, { X0, Y1, 0, 1, 1, 1, 1, 1, 0, 1 }, { X1, Y1, 0, 1, 1, 1, 1, 1, 1, 1 } };
            GlVertex q[6] = { v[0], v[1], v[2], v[1], v[3], v[2] };
            glUseProgram(present_prog);
            glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, fbo_tex); glUniform1i(present_loc_tex, 0);
            glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glEnableVertexAttribArray(2);
            glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &q[0].x);
            glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &q[0].r);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(GlVertex), &q[0].s);
            glDrawArrays(GL_TRIANGLES, 0, 6);
        }
        arm_window_swap();
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    }
};

}  // namespace

std::unique_ptr<RendererContext> make_gles_renderer(uint8_t* rdram, WindowHandle) {
    auto r = std::make_unique<GlesRenderer>(rdram);
    if (!r->valid()) return nullptr;
    return r;
}
