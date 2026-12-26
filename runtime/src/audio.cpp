// audio.cpp -- the game's audio buffers to the console's sound card (ALSA through dlopen, no link-time dependency).
// The game hands over 16-bit stereo at the rate it set; RDRAM keeps each 32-bit word host-endian, so the two samples of
// a frame arrive swapped. A thread resamples (linear) to the device rate and writes it.
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <dlfcn.h>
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
snd_pcm_t* pcm;
const unsigned kDevRate = 48000;

std::mutex mtx;
std::vector<int16_t> ring;          // interleaved stereo, unresampled, at the game's rate
size_t head = 0;                    // read position, in int16s
size_t count = 0;                   // int16s held
std::atomic<uint32_t> game_rate{32000};
std::atomic_bool running{false};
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
    if (!p_open || !p_set_params || !p_writei || !p_recover) return false;
    int first = arm_cfg_int("audiodev", 0);
    for (int k = 0; k < 3; k++) {
        const char* n = names[(first + k) % 3];
        snd_pcm_t* h = nullptr;
        if (p_open(&h, n, 0, 0) < 0 || !h) { arm_log("audio: cannot open \"%s\"\n", n); continue; }
        if (p_set_params(h, 2 /*S16_LE*/, 3 /*RW_INTERLEAVED*/, 2, kDevRate, 1, 120000) < 0) {
            arm_log("audio: \"%s\" refused %u Hz stereo\n", n, kDevRate);
            continue;
        }
        pcm = h;
        arm_log("audio: opened \"%s\" at %u Hz\n", n, kDevRate);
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

void thread_main() {
    arm_fpu_setup();
    if (!pcm_open()) arm_log("audio: no sound device, running silent\n");
    int16_t buf[480 * 2];
    double phase = 1.0;
    int16_t prev[2] = {0, 0}, next[2] = {0, 0};
    bool have_next = false;
    unsigned silent_ticks = 0;
    int silent_tries = 0;
    while (running.load()) {
        if (pcm) {
            pull_frames(buf, 480, phase, prev, next, have_next);
            long r = p_writei(pcm, buf, 480);
            if (r < 0) p_recover(pcm, (int)r, 1);
        } else {
            // no card: drain at the real rate so the game keeps its pace
            {
                std::lock_guard<std::mutex> lock(mtx);
                size_t take = (size_t)game_rate.load() / 100 * 2;
                if (take > count) take = count;
                head = (head + take) % ring.size();
                count -= take;
            }
            usleep(10000);
            // the sound card can be busy for a while after boot or a previous run; keep trying for a minute
            if (++silent_ticks % 200 == 0 && silent_tries < 30) {
                silent_tries++;
                if (pcm_open()) arm_log("audio: sound device came up after %d retries\n", silent_tries);
            }
        }
    }
}
}

void audio_start() {
    ring.assign(kRingSamples, 0);
    running.store(true);
    worker = std::thread(thread_main);
}

void audio_stop() {
    running.store(false);
    if (worker.joinable()) worker.join();
}

void audio_queue_samples(int16_t* samples, size_t n) {
    std::lock_guard<std::mutex> lock(mtx);
    for (size_t i = 0; i + 1 < n; i += 2) {
        if (count + 2 > ring.size()) break;     // overrun: drop the rest, the game will catch up
        size_t w = head + count; if (w >= ring.size()) w -= ring.size();
        ring[w] = samples[i + 1];                // swap back to L, R
        ring[w + 1] = samples[i];
        count += 2;
    }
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
