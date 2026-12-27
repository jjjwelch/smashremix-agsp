#include <sys/stat.h>
#include <unistd.h>
#include <fcntl.h>
// start.cpp -- boots the recompiled game on the console: ROM from a file, no mod loader, a 32-bit address space.
// Adapted from librecomp's recomp.cpp (N64ModernRuntime, MIT): the game-list, mod and launcher parts are gone.
#include <atomic>
#include <cassert>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>
#include <sys/mman.h>

#include "recomp.h"
#include "librecomp/overlays.hpp"
#include "librecomp/game.hpp"
#include "librecomp/addresses.hpp"
#include "librecomp/rsp.hpp"
#include "start.h"
#include "ultramodern/ultramodern.hpp"
#include "ultramodern/error_handling.hpp"

gpr get_entrypoint_address();
extern "C" void recomp_entrypoint(uint8_t* rdram, recomp_context* ctx);

extern "C" {
#include "arm_glue.h"
}

std::filesystem::path config_path = ".";
std::atomic_bool exited{false};
moodycamel::LightweightSemaphore graphics_shutdown_ready;

namespace {
recomp::SaveType sSaveType = recomp::SaveType::Sram;
std::atomic<int> sStatus{0};      // 0 none, 1 running, 2 quit
recomp::Version sProjectVersion;
}

// ---------------------------------------------------------------- the pieces librecomp's other files link against

void recomp::register_config_path(std::filesystem::path path) { config_path = path; }
std::filesystem::path recomp::get_config_path() { return config_path; }
const recomp::Version& recomp::get_project_version() { return sProjectVersion; }
recomp::SaveType recomp::get_save_type() { return sSaveType; }
bool recomp::eeprom_allowed() { return sSaveType == SaveType::Eep4k || sSaveType == SaveType::Eep16k || sSaveType == SaveType::AllowAll; }
bool recomp::sram_allowed() { return sSaveType == SaveType::Sram || sSaveType == SaveType::AllowAll; }
bool recomp::flashram_allowed() { return sSaveType == SaveType::Flashram || sSaveType == SaveType::AllowAll; }
std::u8string recomp::current_game_id() { return u8"smashremix"; }

bool ultramodern::is_game_started() { return sStatus.load() != 0; }

void ultramodern::quit() {
    exited.store(true);
    int none = 0;
    sStatus.compare_exchange_strong(none, 2);
}

extern "C" void osGetMemSize_recomp(uint8_t* rdram, recomp_context* ctx) {
    ctx->r2 = 8 * 1024 * 1024;
}

enum class StatusReg { FR = 0x04000000 };

extern "C" void cop0_status_write(recomp_context* ctx, gpr value) {
    uint32_t old_sr = ctx->status_reg;
    uint32_t new_sr = (uint32_t)value;
    uint32_t changed = old_sr ^ new_sr;
    if (changed & (uint32_t)StatusReg::FR) {
        if (new_sr & (uint32_t)StatusReg::FR) {
            ctx->f_odd = &ctx->f1.u32l;
            ctx->mips3_float_mode = true;
        } else {
            ctx->f_odd = &ctx->f0.u32h;
            ctx->mips3_float_mode = false;
        }
        changed &= ~(uint32_t)StatusReg::FR;
    }
    if (changed) {
        // interrupt masks and the like: nothing to do on the host
    }
    ctx->status_reg = new_sr;
}

extern "C" gpr cop0_status_read(recomp_context* ctx) { return (gpr)(int32_t)ctx->status_reg; }

// the generated code keeps frame pointers: walk them (addresses resolve with addr2line on remix.arm.unstripped)
extern "C" void remix_log_backtrace() {
    void** fp = (void**)__builtin_frame_address(0);
    char line[400]; int n = snprintf(line, sizeof line, "backtrace:");
    for (int i = 0; i < 24 && fp && n < 360; i++) {
        void** next = (void**)fp[0];
        n += snprintf(line + n, sizeof line - n, " %08lx", (unsigned long)fp[1]);
        if (next <= fp || (unsigned long)next - (unsigned long)fp > 0x100000) break;
        fp = next;
    }
    arm_log("%s\n", line);
}

extern "C" void switch_error(const char* func, uint32_t vram, uint32_t jtbl) {
    arm_log("switch-case out of bounds in %s at 0x%08X for jump table at 0x%08X\n", func, vram, jtbl);
    remix_log_backtrace();
    arm_exit_now();
}

extern "C" void do_break(uint32_t vram) {
    arm_log("break at original vram 0x%08X\n", vram);
    arm_exit_now();
}

// data words that the recompiler met inside code
extern "C" void recomp_unhandled_instruction(uint32_t vram) {
    arm_log("executed a word that is not code at 0x%08X\n", vram);
    arm_exit_now();
}

// ---------------------------------------------------------------- the ROM

static std::vector<uint8_t> read_file(const char* path) {
    std::vector<uint8_t> ret;
    std::ifstream f(path, std::ios::binary);
    if (f.good()) {
        f.seekg(0, std::ios::end);
        ret.resize((size_t)f.tellg());
        f.seekg(0, std::ios::beg);
        f.read(reinterpret_cast<char*>(ret.data()), ret.size());
    }
    return ret;
}

// z64 (big endian), v64 (16-bit swapped) or n64 (32-bit swapped)
static bool normalise_rom(std::vector<uint8_t>& r) {
    if (r.size() < 4) return false;
    r.resize((r.size() + 3) & ~3u);
    static const uint8_t magic[4] = { 0x80, 0x37, 0x12, 0x40 };
    auto match = [&](int a, int b, int c, int d) { return r[0] == magic[a] && r[1] == magic[b] && r[2] == magic[c] && r[3] == magic[d]; };
    size_t x;
    if (match(0, 1, 2, 3)) return true;
    else if (match(3, 2, 1, 0)) x = 3;
    else if (match(1, 0, 3, 2)) x = 1;
    else return false;
    for (size_t p = 0; p < r.size(); p += 4) {
        uint8_t t[4] = { r[p], r[p + 1], r[p + 2], r[p + 3] };
        for (int i = 0; i < 4; i++) r[p + (i ^ x)] = t[i];
    }
    return true;
}

bool recomp_load_rom(const char* path) {
    // the usual case, a big-endian file: it is read while the game already runs
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        uint8_t m[4]; struct stat st;
        if (read(fd, m, 4) == 4 && fstat(fd, &st) == 0 && st.st_size >= 0x101000 && (st.st_size & 3) == 0 && m[0] == 0x80 && m[1] == 0x37 && m[2] == 0x12 && m[3] == 0x40 &&
            recomp::set_rom_file(fd, (size_t)st.st_size)) {
            arm_log("rom: %s, %u bytes, read while the game starts\n", path, (unsigned)st.st_size);
            return true;
        }
        close(fd);
    }
    std::vector<uint8_t> rom = read_file(path);
    if (rom.empty()) { arm_log("rom: cannot read %s\n", path); return false; }
    if (!normalise_rom(rom)) { arm_log("rom: %s is not an N64 ROM\n", path); return false; }
    arm_log("rom: %s, %u bytes\n", path, (unsigned)rom.size());
    recomp::set_rom_contents(std::move(rom));
    return true;
}

// ---------------------------------------------------------------- boot

// what the boot ROM (IPL3) leaves behind
static void init_game(uint8_t* rdram, recomp_context* ctx, gpr entrypoint) {
    recomp::overlays::init_overlays();
    // IPL3 copies the first megabyte of the ROM from 0x1000 to the entrypoint; the game's own code there is entry + main
    load_overlays(0x1000, (int32_t)entrypoint, 0x39300);
    recomp::do_rom_read(rdram, entrypoint, 0x10001000, 0x100000);
    ctx->f_odd = &ctx->f0.u32h;
    ctx->mips3_float_mode = false;
    constexpr int32_t osTvType = 0x80000300;
    constexpr int32_t osRomBase = 0x80000308;
    constexpr int32_t osResetType = 0x8000030c;
    constexpr int32_t osMemSize = 0x80000318;
    MEM_W(osTvType, 0) = 1;                 // NTSC
    MEM_W(osRomBase, 0) = 0xB0000000u;
    MEM_W(osResetType, 0) = 0;
    MEM_W(osMemSize, 0) = 8 * 1024 * 1024;  // the expansion pak: Remix needs it
}

extern "C" { __thread int remix_hook_tail = 0; extern __thread uint32_t* remix_cur_regs; extern uint8_t* remix_rdram; }

extern "C" void arm_thread_altstack(void);
void run_thread_function(uint8_t* rdram, uint64_t addr, uint64_t sp, uint64_t arg) {
    arm_thread_altstack();
    recomp_context ctx{};
    ctx.r29 = sp;
    ctx.r4 = arg;
    remix_cur_regs = &ctx.r0; remix_rdram = rdram;
    ctx.mips3_float_mode = 0;
    ctx.f_odd = &ctx.f0.u32h;
    recomp_func_t* func = get_function((int32_t)addr);
    if (!func) {
        arm_log("thread started at 0x%08X, which is not a function\n", (unsigned)addr);
        arm_exit_now();
    }
    arm_log("thread start: entry 0x%08X sp 0x%08X arg 0x%08X  code %08X %08X %08X\n", (unsigned)addr, (unsigned)sp, (unsigned)arg,
            (unsigned)MEM_W(0, (gpr)(int32_t)addr), (unsigned)MEM_W(4, (gpr)(int32_t)addr), (unsigned)MEM_W(8, (gpr)(int32_t)addr));
    func(rdram, &ctx);
    arm_log("thread RETURNED: entry 0x%08X\n", (unsigned)addr);
}

struct StartArgs {
    uint8_t* rdram;
    ultramodern::renderer::WindowHandle window;
};

static void game_thread_func(StartArgs a) {
    ultramodern::set_native_thread_name("Game Start Thread");
    ultramodern::preinit(a.rdram, a.window);
    recomp_context ctx{};
    while (sStatus.load() == 0) { ultramodern::sleep_milliseconds(1); }
    if (sStatus.load() != 1) return;
    gpr entry = get_entrypoint_address();
    init_game(a.rdram, &ctx, entry);
    ultramodern::init_saving(a.rdram);
    try {
        recomp_entrypoint(a.rdram, &ctx);
    } catch (ultramodern::thread_terminated&) {
    }
}

void recomp_run(const recomp::Configuration& cfg, void (*pump)(void*), void* pump_data) {
    recomp::rsp::set_callbacks(cfg.rsp_callbacks);
    static const ultramodern::rsp::callbacks_t um_rsp{ .init = recomp::rsp::constants_init, .run_task = recomp::rsp::run_task };
    ultramodern::set_callbacks(um_rsp, cfg.renderer_callbacks, cfg.audio_callbacks, cfg.input_callbacks, cfg.gfx_callbacks,
                               cfg.events_callbacks, cfg.error_handling_callbacks, cfg.threads_callbacks);
    ultramodern::set_message_queue_control(cfg.message_queue_control);

    // RDRAM: 8 MB plus a page for the PI handles librecomp keeps just above it (0x80800000). The rest of the N64's direct-mapped address space
    // (0x80000000-0xBFFFFFFF: RAM that is not fitted, hardware registers) can be read there without a fault, and a few places in the game and in
    // Remix do so when they look at an item that is not there (instrument overrides with no track playing: 0xA444D3xx). Here it reads as zeros.
    uint8_t* rdram = (uint8_t*)MAP_FAILED;
    for (size_t mb : { 1024, 768, 656, 0 }) {
        const size_t size = mb ? mb << 20 : (size_t)recomp::allocation_size;
        rdram = (uint8_t*)mmap(nullptr, size, PROT_READ, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
        if (rdram == (uint8_t*)MAP_FAILED) continue;
        if (mprotect(rdram, recomp::allocation_size, PROT_READ | PROT_WRITE) == 0) { arm_log("memory: N64 address space at %p, %zu MB\n", (void*)rdram, size >> 20); break; }
        munmap(rdram, size); rdram = (uint8_t*)MAP_FAILED;
    }
    if (rdram == (uint8_t*)MAP_FAILED) {
        arm_log("cannot allocate RDRAM\n");
        return;
    }

    std::thread game_thread{ game_thread_func, StartArgs{ rdram, cfg.window_handle } };
    sStatus.store(1);

    while (!exited.load()) {
        ultramodern::sleep_milliseconds(4);
        if (pump) pump(pump_data);
    }
    graphics_shutdown_ready.signal();
    game_thread.join();
}

#if defined(REMIX_TRACE_MQ) || defined(REMIX_TRACE_SCHED)
#include <cstdarg>
void remix_trace(const char* fmt, ...) {
    char b[300];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof(b), fmt, ap); va_end(ap);
    arm_log("TRACE %llu %s\n", (unsigned long long)arm_now_ms(), b);
}
#endif

// debug aid: fall-through trace (generated with FT_DEBUG=1)
extern "C" void remix_ft(const char* n, unsigned sp) {
    static int c;
    if (c++ < 4000) fprintf(stderr, "FT %s sp=%08x\n", n, sp);
}


extern "C" void arm_log(const char*, ...);
// ---- debug: ring of the last functions entered by each game thread (build with REMIX_INSTR=1), dumped by remix_r17_dump()
#include <cstdint>
extern "C" {
static __thread uint32_t sRing[256];
static __thread unsigned sRingN;
__attribute__((no_instrument_function)) void __cyg_profile_func_enter(void* fn, void*) { sRing[sRingN++ & 255] = (uint32_t)(uintptr_t)fn; }
__attribute__((no_instrument_function)) void __cyg_profile_func_exit(void*, void*) { }
__attribute__((no_instrument_function)) void remix_ring_dump(const char* name) {
    char line[1500]; int len = snprintf(line, sizeof(line), "RING %s:", name);
    for (unsigned i = 0; i < 100 && len < (int)sizeof(line) - 12; i++) len += snprintf(line + len, sizeof(line) - len, " %x", sRing[(sRingN - 1 - i) & 255]);
    arm_log("%s\n", line);
}
__attribute__((no_instrument_function)) void remix_r17_dump(uint32_t r17, uint32_t r16, uint32_t r18) {
    static int once = 0; if (once++) return;
    char line[2048]; int len = snprintf(line, sizeof(line), "R17 CLOBBER r17=%08x r16=%08x r18=%08x ring(newest first):", r17, r16, r18);
    for (unsigned i = 0; i < 120 && len < (int)sizeof(line) - 12; i++) len += snprintf(line + len, sizeof(line) - len, " %x", sRing[(sRingN - 1 - i) & 255]);
    arm_log("%s\n", line);
}
}
