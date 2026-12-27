// audio.cpp -- the game's audio buffers to the console's sound card (ALSA through dlopen, no link-time dependency).
// The game hands over 16-bit stereo at the rate it set; RDRAM keeps each 32-bit word host-endian, so the two samples of
// a frame arrive swapped. A thread resamples (linear) to the device rate and writes it.
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <dlfcn.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

extern "C" {
#include "arm_glue.h"
}
#include "audio.h"

namespace {
typedef struct snd_pcm snd_pcm_t;
int (*p_open)(snd_pcm_t**, const char*, int, int);
int (*p_set_params)(snd_pcm_t*, int, int, unsigned, unsigned, int, unsigned);
long (*p_writei)(snd_pcm_t*, const void*, unsigned long);
int (*p_recover)(snd_pcm_t*, int, int);
int (*p_close)(snd_pcm_t*);
int (*p_delay)(snd_pcm_t*, long*);
snd_pcm_t* pcm;
unsigned latency_ms = 60;           // what the sound card may hold: this much later than the picture a sound is heard
const unsigned kDevRate = 48000, kSpareMs = 15;

std::mutex mtx;
std::vector<int16_t> ring;          // interleaved stereo, unresampled, at the game's rate
size_t head = 0;                    // read position, in int16s
size_t count = 0;                   // int16s held
std::atomic<uint32_t> game_rate{32000};
std::atomic_bool running{false};
size_t dropped = 0;
std::thread worker;
size_t kRingSamples = 32000 * 2 * 2;    // two seconds

bool pcm_open() {
    static const char* const names[] = { "default", "plughw:0,0", "hw:0,0" };
    void* lib = dlopen("libasound.so.2", RTLD_NOW);
    if (!lib) lib = dlopen("libasound.so", RTLD_NOW);
    if (!lib) { arm_log("audio: libasound not found\n"); return false; }
    *(void**)&p_open = dlsym(lib, "snd_pcm_open");
    *(void**)&p_set_params = dlsym(lib, "snd_pcm_set_params");
    *(void**)&p_writei = dlsym(lib, "snd_pcm_writei");
    *(void**)&p_recover = dlsym(lib, "snd_pcm_recover");
    *(void**)&p_close = dlsym(lib, "snd_pcm_close");
    *(void**)&p_delay = dlsym(lib, "snd_pcm_delay");
    if (!p_open || !p_set_params || !p_writei || !p_recover) return false;
    int first = arm_cfg_int("audiodev", 0);
    for (int k = 0; k < 3; k++) {
        const char* n = names[(first + k) % 3];
        snd_pcm_t* h = nullptr;
        if (p_open(&h, n, 0, 0) < 0 || !h) { arm_log("audio: cannot open \"%s\"\n", n); continue; }
        if (p_set_params(h, 2 /*S16_LE*/, 3 /*RW_INTERLEAVED*/, 2, kDevRate, 1, latency_ms * 1000) < 0) {
            arm_log("audio: \"%s\" refused %u Hz stereo\n", n, kDevRate);
            if (p_close) p_close(h);
            continue;
        }
        pcm = h;
        arm_log("audio: opened \"%s\" at %u Hz, %u ms\n", n, kDevRate, latency_ms);
        return true;
    }
    return false;
}

void pull_frames(int16_t* out, size_t frames, double& phase, int16_t prev[2], int16_t next[2], bool& have_next) {
    const double step = (double)game_rate.load() / kDevRate;
    std::lock_guard<std::mutex> lock(mtx);
    for (size_t i = 0; i < frames; i++) {
        // `prev` and `next` bracket the source position; advance until phase < 1
        while (phase >= 1.0) {
            phase -= 1.0;
            prev[0] = next[0]; prev[1] = next[1];
            if (count >= 2) {
                next[0] = ring[head]; next[1] = ring[head + 1];       // head is always even
                if ((head += 2) >= ring.size()) head = 0;
                count -= 2;
                have_next = true;
            } else {
                have_next = false;
            }
        }
        float t = (float)phase;
        if (have_next) {
            out[i * 2] = (int16_t)(prev[0] + (next[0] - prev[0]) * t);
            out[i * 2 + 1] = (int16_t)(prev[1] + (next[1] - prev[1]) * t);
        } else {
            out[i * 2] = out[i * 2 + 1] = 0;
        }
        phase += step;
    }
}

// how far the sound is behind the game, every ten seconds
struct Stats { size_t lo = ~(size_t)0, hi = 0; double sum = 0; unsigned n = 0, gaps = 0, dev_sum = 0; uint64_t t = 0; } st;
void stats(size_t held) {
    st.lo = std::min(st.lo, held); st.hi = std::max(st.hi, held); st.sum += (double)held; st.n++;
    long d = 0; if (pcm && p_delay && p_delay(pcm, &d) == 0 && d > 0) st.dev_sum += (unsigned)d;
    const uint64_t now = arm_now_ms();
    if (!st.t) st.t = now;
    if (now - st.t < 10000) return;
    const double k = 1000.0 / 2 / game_rate.load();
    arm_log("audio: waiting %.0f ms (%.0f..%.0f), in the card %.0f ms, %u gaps, %zu samples dropped\n", st.sum / st.n * k, st.lo * k, st.hi * k, (double)st.dev_sum / st.n * 1000 / kDevRate, st.gaps, dropped);
    // the card ran dry again and again: give it more room
    if (pcm && st.gaps >= 5 && latency_ms < 120 && p_close) { p_close(pcm); pcm = nullptr; latency_ms += 30; pcm_open(); }
    st = Stats(); st.t = now; dropped = 0;
}

std::atomic<bool> stopped{false};
void thread_main() {
    arm_fpu_setup();
    latency_ms = (unsigned)arm_cfg_int("audiolat", 60);
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -10);      // it only copies a little sound every 10 ms, but that must be on time
    if (!pcm_open()) arm_log("audio: no sound device, running silent\n");
    int16_t buf[480 * 2];
    double phase = 1.0;
    int16_t prev[2] = {0, 0}, next[2] = {0, 0};
    bool have_next = false;
    unsigned silent_ticks = 0;
    int silent_tries = 0;
    while (running.load()) {
        if (pcm) {
            // nothing to play yet but the card still has some: wait for the game rather than put a hole in the sound
            for (int k = 0; k < 10; k++) {
                { std::lock_guard<std::mutex> lock(mtx); if (count / 2 >= (size_t)game_rate.load() / 100 + 2) break; }
                long d = 0; if (!p_delay || p_delay(pcm, &d) != 0 || d < (long)kDevRate / 80) break;
                usleep(2000);
            }
            pull_frames(buf, 480, phase, prev, next, have_next);
            long r = p_writei(pcm, buf, 480);
            if (r < 0) { st.gaps++; p_recover(pcm, (int)r, 1); }
            { size_t held; { std::lock_guard<std::mutex> lock(mtx); held = count; } stats(held); }
        } else {
            // no card: drain at the real rate so the game keeps its pace
            size_t held;
            {
                std::lock_guard<std::mutex> lock(mtx);
                static uint64_t last = arm_now_ms(); const uint64_t now = arm_now_ms();
                size_t take = (size_t)(game_rate.load() * std::min<uint64_t>(now - last, 200) / 1000) * 2;
                last = now;
                if (take > count) take = count;
                head = (head + take) % ring.size();
                count -= take; held = count;
            }
            stats(held);
            usleep(10000);
            // the sound card can be busy for a while after boot or a previous run; keep trying for a minute
            if (++silent_ticks % (silent_tries < 8 ? 50 : 200) == 0 && silent_tries < 36) {
                silent_tries++;
                if (pcm_open()) arm_log("audio: sound device came up after %d retries\n", silent_tries);
            }
        }
    }
    if (pcm && p_close) p_close(pcm);
    pcm = nullptr;
    stopped.store(true);
}
}

void audio_start() {
    ring.assign(kRingSamples, 0);
    running.store(true);
    worker = std::thread(thread_main);
}

extern "C" void arm_audio_quit() {
    if (!running.exchange(false)) return;
    for (int i = 0; i < 40 && !stopped.load(); i++) usleep(10000);
}

void audio_stop() {
    running.store(false);
    if (worker.joinable()) worker.join();
}

void audio_queue_samples(int16_t* samples, size_t n) {
    std::lock_guard<std::mutex> lock(mtx);
    for (size_t i = 0; i + 1 < n; i += 2) {
        if (count + 2 > ring.size()) { dropped += (n - i) / 2; break; }     // overrun: drop the rest, the game will catch up
        size_t w = head + count; if (w >= ring.size()) w -= ring.size();
        ring[w] = samples[i + 1];                // swap back to L, R
        ring[w + 1] = samples[i];
        count += 2;
    }
}

// what the game reads as the audio interface's length register, in bytes. The game aims at having next to nothing left at each retrace;
// keep a little more than that in hand (kSpareMs), since the sound card takes it in 10 ms pieces.
extern "C" unsigned remix_ai_len(void) {
    const size_t spare = game_rate.load() * kSpareMs / 1000;
    std::lock_guard<std::mutex> lock(mtx);
    const size_t f = count / 2;
    return f > spare ? (unsigned)(f - spare) * 4 : 0;
}

size_t audio_frames_remaining() {
    std::lock_guard<std::mutex> lock(mtx);
    return count / 2;
}

void audio_set_frequency(uint32_t hz) {
    if (hz < 8000 || hz > 96000) hz = 32000;
    game_rate.store(hz);
    arm_log("audio: game rate %u Hz\n", hz);
}
