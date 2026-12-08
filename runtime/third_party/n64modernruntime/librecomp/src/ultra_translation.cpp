#include <memory>
#include <ultramodern/ultra64.h>
#include <ultramodern/ultramodern.hpp>
#include "recomp.h"

extern "C" void osInitialize_recomp(uint8_t * rdram, recomp_context * ctx) {
    osInitialize();
}

extern "C" void __osInitialize_common_recomp(uint8_t * rdram, recomp_context * ctx) {
    osInitialize();
}

extern "C" void osCreateThread_recomp(uint8_t* rdram, recomp_context* ctx) {
    osCreateThread(rdram, (int32_t)ctx->r4, (OSId)ctx->r5, (int32_t)ctx->r6, (int32_t)ctx->r7,
        (int32_t)MEM_W(0x10, ctx->r29), (OSPri)MEM_W(0x14, ctx->r29));
}

extern "C" void osStartThread_recomp(uint8_t* rdram, recomp_context* ctx) {
    osStartThread(rdram, (int32_t)ctx->r4);
}

extern "C" void osStopThread_recomp(uint8_t * rdram, recomp_context * ctx) {
    osStopThread(rdram, (int32_t)ctx->r4);
}

extern "C" void osDestroyThread_recomp(uint8_t * rdram, recomp_context * ctx) {
    osDestroyThread(rdram, (int32_t)ctx->r4);
}

extern "C" void osYieldThread_recomp(uint8_t * rdram, recomp_context * ctx) {
    assert(false);
    // osYieldThread(rdram);
}

extern "C" void osSetThreadPri_recomp(uint8_t* rdram, recomp_context* ctx) {
    osSetThreadPri(rdram, (int32_t)ctx->r4, (OSPri)ctx->r5);
}

extern "C" void osGetThreadPri_recomp(uint8_t * rdram, recomp_context * ctx) {
    ctx->r2 = osGetThreadPri(rdram, (int32_t)ctx->r4);
}

extern "C" void osGetThreadId_recomp(uint8_t * rdram, recomp_context * ctx) {
    ctx->r2 = osGetThreadId(rdram, (int32_t)ctx->r4);
}

extern "C" void osCreateMesgQueue_recomp(uint8_t* rdram, recomp_context* ctx) {
    osCreateMesgQueue(rdram, (int32_t)ctx->r4, (int32_t)ctx->r5, (s32)ctx->r6);
}

// message-queue trace (remix.ini mqtrace=1): per queue, how many sends and receives completed and which threads are waiting
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
#include <sys/prctl.h>
extern "C" int arm_cfg_int(const char* key, int def);
extern "C" void arm_log(const char* fmt, ...);
namespace {
struct MqStat { unsigned sends = 0, recvs = 0, jams = 0; std::map<std::string, int> waiting; std::map<std::string, unsigned> senders; uint32_t send_ra = 0, recv_ra = 0; uint64_t t_first_send = 0, t_first_recv = 0, n_first_send = 0, n_first_recv = 0; };
std::atomic<uint64_t> mq_seq{0};
std::mutex mq_mu;
std::map<uint32_t, MqStat> mq_stats;
uint64_t now_ms() { return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count() % 1000000 + 1; }
bool mq_on() { static int v = arm_cfg_int("mqtrace", 0); return v != 0; }
std::string thr_name() { char nm[20] = "?"; prctl(PR_GET_NAME, (unsigned long)nm, 0, 0, 0); return nm; }
}
static uint8_t* g_rd = nullptr;
extern "C" void remix_mq_dump() {
    if (g_rd) {
        for (uint32_t a = 0x80044EC0u; a < 0x80045060u; a += 16) {
            uint32_t* w = (uint32_t*)(g_rd + (a - 0x80000000u));
            arm_log("MEM %08x: %08x %08x %08x %08x\n", a, w[0], w[1], w[2], w[3]);
        }
    }
    std::lock_guard<std::mutex> l(mq_mu);
    for (auto& kv : mq_stats) {
        std::string w;
        for (auto& t : kv.second.waiting) if (t.second > 0) w += " [" + t.first + " x" + std::to_string(t.second) + "]";
        std::string sn;
        for (auto& t : kv.second.senders) sn += " " + t.first + ":" + std::to_string(t.second);
        arm_log("MQ %08x sends %u jams %u recvs %u waiting:%s senders:%s first_send t=%llu #%llu first_recv t=%llu #%llu\n", kv.first, kv.second.sends, kv.second.jams, kv.second.recvs, w.c_str(), sn.c_str(), (unsigned long long)kv.second.t_first_send, (unsigned long long)kv.second.n_first_send, (unsigned long long)kv.second.t_first_recv, (unsigned long long)kv.second.n_first_recv);
    }
}

extern "C" void osRecvMesg_recomp(uint8_t* rdram, recomp_context* ctx) {
    if (mq_on()) {
        g_rd = rdram;
        uint32_t q = (uint32_t)ctx->r4; std::string n = thr_name();
        { std::lock_guard<std::mutex> l(mq_mu); { auto& st0 = mq_stats[q]; if (!st0.t_first_recv) { st0.t_first_recv = now_ms(); st0.n_first_recv = ++mq_seq; } } if (ctx->r6) mq_stats[q].waiting[n]++; }
        ctx->r2 = osRecvMesg(rdram, (int32_t)ctx->r4, (int32_t)ctx->r5, (s32)ctx->r6);
        if (q == 0x80044FF8u && ctx->r5) {
            static int logged = 0;
            uint32_t mv = *(uint32_t*)(rdram + ((uint32_t)ctx->r5 - 0x80000000u));
            if (mv > 0x100 && mv != 0x63 && logged < 80 && *(uint32_t*)(rdram + (mv - 0x80000000u)) > 3) {
                logged++;
                uint32_t* w = (uint32_t*)(rdram + (mv - 0x80000000u));
                arm_log("SCHED recv by %s: msg %08x words %08x %08x %08x %08x %08x %08x %08x %08x\n", n.c_str(), mv, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            }
        }
        { std::lock_guard<std::mutex> l(mq_mu); auto& st = mq_stats[q]; if (ctx->r6) st.waiting[n]--; st.recvs++; }
        return;
    }
    ctx->r2 = osRecvMesg(rdram, (int32_t)ctx->r4, (int32_t)ctx->r5, (s32)ctx->r6);
}

extern "C" void osSendMesg_recomp(uint8_t* rdram, recomp_context* ctx) {
    if (mq_on()) {
        uint32_t q = (uint32_t)ctx->r4; std::string n = thr_name();
        if (q == 0x80044FF8u && (uint32_t)ctx->r5 > 0x100 && (uint32_t)ctx->r5 != 0x63) {
            static int slogged = 0;
            if (slogged < 80 && *(uint32_t*)(rdram + ((uint32_t)ctx->r5 - 0x80000000u)) > 3) { slogged++; uint32_t* w = (uint32_t*)(rdram + ((uint32_t)ctx->r5 - 0x80000000u)); arm_log("SCHED send by %s: msg %08x words %08x %08x %08x %08x %08x %08x %08x %08x\n", n.c_str(), (uint32_t)ctx->r5, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]); }
        }
        { std::lock_guard<std::mutex> l(mq_mu); { auto& st0 = mq_stats[q]; if (!st0.t_first_send) { st0.t_first_send = now_ms(); st0.n_first_send = ++mq_seq; } } mq_stats[q].waiting["send:" + n]++; }
        ctx->r2 = osSendMesg(rdram, (int32_t)ctx->r4, (OSMesg)ctx->r5, (s32)ctx->r6);
        { std::lock_guard<std::mutex> l(mq_mu); auto& st = mq_stats[q]; st.waiting["send:" + n]--; st.sends++; st.senders[n]++; }
        return;
    }
    ctx->r2 = osSendMesg(rdram, (int32_t)ctx->r4, (OSMesg)ctx->r5, (s32)ctx->r6);
}

extern "C" void osJamMesg_recomp(uint8_t* rdram, recomp_context* ctx) {
    ctx->r2 = osJamMesg(rdram, (int32_t)ctx->r4, (OSMesg)ctx->r5, (s32)ctx->r6);
}

extern "C" void osSetEventMesg_recomp(uint8_t* rdram, recomp_context* ctx) {
    osSetEventMesg(rdram, (OSEvent)ctx->r4, (int32_t)ctx->r5, (OSMesg)ctx->r6);
}

extern "C" void osViSetEvent_recomp(uint8_t * rdram, recomp_context * ctx) {
    osViSetEvent(rdram, (int32_t)ctx->r4, (OSMesg)ctx->r5, (u32)ctx->r6);
}

extern "C" void osGetCount_recomp(uint8_t * rdram, recomp_context * ctx) {
    ctx->r2 = osGetCount();
}

extern "C" void osSetCount_recomp(uint8_t * rdram, recomp_context * ctx) {
    osSetCount(ctx->r4);
}

extern "C" void osGetTime_recomp(uint8_t * rdram, recomp_context * ctx) {
    uint64_t total_count = osGetTime();
    ctx->r2 = (int32_t)(total_count >> 32);
    ctx->r3 = (int32_t)(total_count >> 0);
}

extern "C" void osSetTime_recomp(uint8_t * rdram, recomp_context * ctx) {
    uint64_t t = ((uint64_t)(ctx->r4) << 32) | ((ctx->r5) & 0xFFFFFFFFu);
    osSetTime(t);
}

extern "C" void osSetTimer_recomp(uint8_t * rdram, recomp_context * ctx) {
    uint64_t countdown = ((uint64_t)(ctx->r6) << 32) | ((ctx->r7) & 0xFFFFFFFFu);
    uint64_t interval = load_doubleword(rdram, ctx->r29, 0x10);
    ctx->r2 = osSetTimer(rdram, (int32_t)ctx->r4, countdown, interval, (int32_t)MEM_W(0x18, ctx->r29), (OSMesg)MEM_W(0x1C, ctx->r29));
}

extern "C" void osStopTimer_recomp(uint8_t * rdram, recomp_context * ctx) {
    ctx->r2 = osStopTimer(rdram, (int32_t)ctx->r4);
}

extern "C" void osVirtualToPhysical_recomp(uint8_t * rdram, recomp_context * ctx) {
    ctx->r2 = osVirtualToPhysical((int32_t)ctx->r4);
}

extern "C" void osInvalDCache_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void osInvalICache_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void osWritebackDCache_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void osWritebackDCacheAll_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void osSetIntMask_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void __osDisableInt_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void __osRestoreInt_recomp(uint8_t * rdram, recomp_context * ctx) {
    ;
}

extern "C" void __osSetFpcCsr_recomp(uint8_t * rdram, recomp_context * ctx) {
    ctx->r2 = 0;
}

// For the Mario Party games (not working)
//extern "C" void longjmp_recomp(uint8_t * rdram, recomp_context * ctx) {
//    RecompJmpBuf* buf = TO_PTR(RecompJmpBuf, ctx->r4);
//
//    // Check if this is a buffer that was set up with setjmp
//    if (buf->magic == SETJMP_MAGIC) {
//        // If so, longjmp to it
//        // Setjmp/longjmp does not work across threads, so verify that this buffer was made by this thread
//        assert(buf->owner == ultramodern::this_thread());
//        longjmp(buf->storage->buffer, ctx->r5);
//    } else {
//        // Otherwise, check if it was one built manually by the game with $ra pointing to a function
//        gpr sp = MEM_W(0, ctx->r4);
//        gpr ra = MEM_W(4, ctx->r4);
//        ctx->r29 = sp;
//        recomp_func_t* target = LOOKUP_FUNC(ra);
//        if (target == nullptr) {
//            fprintf(stderr, "Failed to find function for manual longjmp\n");
//            std::quick_exit(EXIT_FAILURE);
//        }
//        target(rdram, ctx);
//
//        // TODO kill this thread if the target function returns
//        assert(false);
//    }
//}
//
//#undef setjmp_recomp
//extern "C" void setjmp_recomp(uint8_t * rdram, recomp_context * ctx) {
//    fprintf(stderr, "Program called setjmp_recomp\n");
//    std::quick_exit(EXIT_FAILURE);
//}
//
//extern "C" int32_t osGetThreadEx(void) {
//    return ultramodern::this_thread();
//}
