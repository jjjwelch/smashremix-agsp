// main.cpp -- Smash Remix on the console: SDL, pads, audio, then hand over to the recompiled game.
#include <array>
#include <vector>
#include <atomic>
#include <pthread.h>
#include <unistd.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <SDL.h>

extern "C" {
#include "arm_glue.h"
extern "C" {
#include "arm_window.h"
}
#include "pad.h"
extern uint8_t* remix_rdram;
}
#include "audio.h"
#include "renderer.h"
#include "start.h"
#include "librecomp/rsp.hpp"
#include "../rsp/audio_native.h"
#include "ultramodern/ultramodern.hpp"

extern RspExitReason aspMain(uint8_t* rdram, uint32_t ucode_addr);

// The sound mixer is native code (rsp/audio_native.cpp); the translated microcode only stands in if a command list holds something unknown.
static const OSTask* g_audio_task = nullptr;
static RspExitReason audio_task(uint8_t* rdram, uint32_t ucode) {
    static bool old = arm_cfg_int("oldaudio", 0) != 0;
    if (!old) {
        const OSTask* t = g_audio_task;
        int r = audio_native_run(rdram, t->t.ucode_data, t->t.data_ptr, t->t.data_size);
        if (r == 0) return RspExitReason::Broke;
        arm_log("audio: unknown command at offset %d, back to the translated microcode\n", r - 1); old = true;
        return RspExitReason::Broke;
    }
    dma_rdram_to_dmem(rdram, 0, g_audio_task->t.ucode_data, 0xF80 - 1);
    return aspMain(rdram, ucode);
}

// ---- callbacks
static uint8_t* g_rdram = nullptr;
static RspUcodeFunc* get_rsp_microcode(const OSTask* task) {
    g_audio_task = task;
    { static int n = 0; if (n++ < 40) arm_log("rsp task type %u\n", (unsigned)task->t.type); }
    // REMIX_ASPDUMP="first count step": write those audio tasks with RDRAM to asp_N.bin (input for tools/asptest)
    { static int f = -1, c = 0, st = 1, n = 0; if (f == -1) { f = 1 << 30; if (const char* e = getenv("REMIX_ASPDUMP")) sscanf(e, "%d %d %d", &f, &c, &st); }
      if (n >= f && (n - f) / st < c && (n - f) % st == 0) { char fn[64]; snprintf(fn, sizeof fn, "asp_%05d.bin", n); if (FILE* o = fopen(fn, "wb")) { fwrite(task, sizeof(OSTask), 1, o); fwrite(g_rdram, 1, 8 << 20, o); fclose(o); } }
      n++; }
    if (task->t.type == M_AUDTASK) return audio_task;
    return nullptr;     // display lists never come here: ultramodern gives them to the renderer
}

static std::unique_ptr<ultramodern::renderer::RendererContext> create_ctx(uint8_t* rdram, ultramodern::renderer::WindowHandle w, bool) {
    g_rdram = rdram; return make_renderer(rdram, w);
}

static void poll_input() { pad_poll(); arm_home_poll(); }
// REMIX_FAKEPAD=1: pretend a pad is connected; =2 also taps START every few seconds and A in between (headless testing)
#include "smash_pad.h"
extern std::atomic<int> g_pres_n;
static int fakepads() { static int v = getenv("REMIX_NPADS") ? atoi(getenv("REMIX_NPADS")) : 1; return v; }
static int fakepad() { static int v = getenv("REMIX_FAKEPAD") ? atoi(getenv("REMIX_FAKEPAD")) : 0; return v; }
// REMIX_SCRIPT=file: lines "frame buttons(hex) x y [pad]" (frame = presented frames, pad 0..3, default 0); per pad the last line whose frame has passed applies (headless menu driving)
static bool script_input(int n, uint16_t* b, float* x, float* y) {
    static std::vector<std::array<float,5>> sc; static bool loaded = false;
    if (!loaded) { loaded = true; const char* f = getenv("REMIX_SCRIPT"); if (f) { FILE* fp = fopen(f, "r"); if (fp) { char l[128]; while (fgets(l, sizeof l, fp)) { unsigned fr, bt, pd = 0; float fx = 0, fy = 0; if (sscanf(l, "%u %x %f %f %u", &fr, &bt, &fx, &fy, &pd) >= 2) sc.push_back({(float)fr, (float)bt, fx, fy, (float)pd}); } fclose(fp); } } }
    if (sc.empty()) return false;
    int cur = g_pres_n.load(); const std::array<float,5>* a = nullptr;
    for (auto& e : sc) if ((int)e[4] == n && e[0] <= cur) a = &e;
    *b = a ? (uint16_t)(*a)[1] : 0; *x = a ? (*a)[2] : 0; *y = a ? (*a)[3] : 0; return true;
}
// The game has a copy protection that looks for the traces of the N64's boot chip in the RSP's memory, which is not there on this console.
// It does not say anything, but after 22, 43, 69 and 93 starts it switches on one penalty each, for good, in the save file: random knockback, the
// stick at half its range (nobody can run or smash any more), 1P always as Mario, VS always on Peach's Castle. Tell it that all is well, and
// take back what it has already set. (gSYMainImemOK, gSYMainDmemOK; gSCManagerBackupData.error_flags, next saved with the rest.)
static void no_penalties(uint8_t* m) {
    m[0x44D40 ^ 3] = m[0x44D41 ^ 3] = 1;
    uint8_t& f = m[0xA4AC2 ^ 3];
    if (f) { arm_log("save: penalties of the copy protection taken back:%s%s%s%s (start number %d)\n", f & 1 ? " random knockback" : "", f & 2 ? " half stick" : "", f & 4 ? " always Mario" : "", f & 8 ? " always Peach's Castle" : "", m[0xA4AC3 ^ 3]); f = 0; }
}
static bool get_input(int n, uint16_t* b, float* x, float* y) {
    if (remix_rdram) no_penalties(remix_rdram);
    static SmashPad rules;
    PadState st;
    if (n < pad_count()) { if (!pad_state(n, &st)) return false; if (remix_rdram) rules.apply(remix_rdram, n, st, b, x, y); else { *b = st.buttons; *x = st.x; *y = st.y; } return true; }
    if (getenv("REMIX_SCRIPT") && n < fakepads() && script_input(n, b, x, y)) {
        // REMIX_PADRULES=1: the script is a modern pad (bit 0x40 = the smash button, 0x80 = x/y are the second stick), not an N64 one
        if (getenv("REMIX_PADRULES") && remix_rdram) { const bool r = *b & 0x80; st = PadState{ (uint16_t)(*b & ~0xC0), (*b & 0x40) != 0, r ? 0 : *x, r ? 0 : *y, r ? *x : 0, r ? *y : 0 }; rules.apply(remix_rdram, n, st, b, x, y); }
        return true;
    }
    if (n < fakepads() && fakepad()) {
        *x = getenv("REMIX_FAKEX") ? (float)atof(getenv("REMIX_FAKEX")) : 0; *y = getenv("REMIX_FAKEY") ? (float)atof(getenv("REMIX_FAKEY")) : 0; *b = getenv("REMIX_FAKEBTN") ? (uint16_t)strtol(getenv("REMIX_FAKEBTN"), nullptr, 16) : 0;
        if (fakepad() > 1) { uint64_t t = arm_now_ms() / 100; if (t % 40 == 0) *b = 0x1000; else if (t % 40 == 20) *b = 0x8000; }
        return true;
    }
    return false;
}
static void set_rumble(int, bool) {}
static ultramodern::input::connected_device_info_t device_info(int n) {
    using namespace ultramodern::input;
    if (n < pad_count() || (n < fakepads() && fakepad())) return { Device::Controller, Pak::None };
    return { Device::None, Pak::None };
}
static void message_box(const char* msg) { arm_log("error: %s\n", msg); }

static void* create_gfx() { return nullptr; }
static ultramodern::renderer::WindowHandle create_window(void*) { return nullptr; }
static void update_gfx(void*) {}
static void vi_callback() {}
static void gfx_init_callback() {}

extern std::atomic<int> g_dl_n, g_pres_n;
extern std::atomic<uint32_t> g_vi_ticks;
size_t ultramodern_gfx_queue();
extern "C" void remix_mq_dump();
extern "C" void arm_sample_now(void);
extern "C" volatile int g_trace_late;
extern "C" volatile int g_trace_late = 0;
static void* heartbeat(void*) {
    int beat = 0, last_dl = -1, last_pres = -1, stall = 0, samples = 0;
    // every 2 s: whether display lists and presents are still arriving (a stall shows up as the numbers standing still)
    for (;;) { usleep(2000000); arm_log("alive: %d display lists, %d presented, %u vi, gfx queue %u\n", g_dl_n.load(), g_pres_n.load(), g_vi_ticks.load(), (unsigned)ultramodern_gfx_queue()); ++beat; if (beat % 5 == 0 && pad_reach > 4000) { arm_log("pad: stick pushed up to %d%%, runs helped along %u\n", pad_reach * 100 / 32767, SmashPad::runs); pad_reach = 0; SmashPad::runs = 0; } { int dl = g_dl_n.load(), pr = g_pres_n.load(); if (dl > 0 && dl == last_dl && pr != last_pres) stall++; else stall = 0; last_dl = dl; last_pres = pr; if (stall >= 3 && samples < 4) { samples++; arm_log("STALL: no display lists for %d s\n", stall * 2); arm_sample_now(); } } if (beat == 3 && arm_cfg_int("mqtrace", 0)) remix_mq_dump(); if ((beat == 10 || beat == 16) && arm_cfg_int("mqtrace", 0)) remix_mq_dump(); if (getenv("REMIX_MQ_BEAT") && (beat == atoi(getenv("REMIX_MQ_BEAT")) || beat == atoi(getenv("REMIX_MQ_BEAT")) + 5)) remix_mq_dump(); }
    return nullptr;
}
static void pump(void*) {
    pad_poll(); arm_home_poll(); arm_perf_tick();
    static const int quit_ms = getenv("REMIX_QUITMS") ? atoi(getenv("REMIX_QUITMS")) : 0;      // for tests: as if Home had been held
    static const uint64_t t0 = arm_now_ms();
    if (quit_ms && arm_now_ms() - t0 > (uint64_t)quit_ms) arm_exit_now();
}

extern "C" int remix_main(int argc, char** argv) {
    std::string rom = argc > 1 ? argv[1] : "remix.z64";
    arm_log("Smash Remix, rom \"%s\"\n", rom.c_str());
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) < 0) {
        arm_log("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    // the screen first: reading the ROM takes seconds, and a television that gets no picture that long gives up
    { int w, h; if (arm_window_open(&w, &h) == 0) { arm_window_loading(); arm_boot_mark("screen on"); } }
    if (!recomp_load_rom(rom.c_str())) return 1;
    register_game_overlays();

    recomp::Configuration cfg{};
    cfg.rsp_callbacks = { get_rsp_microcode };
    cfg.renderer_callbacks = { create_ctx, nullptr };
    cfg.audio_callbacks = { audio_queue_samples, audio_frames_remaining, audio_set_frequency };
    cfg.input_callbacks = { poll_input, get_input, set_rumble, device_info };
    cfg.gfx_callbacks = { create_gfx, create_window, update_gfx };
    cfg.events_callbacks = { vi_callback, gfx_init_callback };
    cfg.error_handling_callbacks = { message_box };
    cfg.threads_callbacks = { nullptr };

    { pthread_t t; pthread_create(&t, nullptr, heartbeat, nullptr); pthread_detach(t); }
    { extern int ultramodern_frameskip; ultramodern_frameskip = getenv("REMIX_FRAMESKIP") ? atoi(getenv("REMIX_FRAMESKIP")) : arm_cfg_int("frameskip", 2); }
    audio_start();
    recomp_run(cfg, pump, nullptr);
    audio_stop();
    arm_perf_restore();
    arm_log_flush();
    return 0;
}
