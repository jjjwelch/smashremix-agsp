/* remix_decls.h -- prototypes for the host routines the generated code calls (force-included when building it) */
#ifndef REMIX_DECLS_H
#define REMIX_DECLS_H
#include <stdint.h>
#include "recomp.h"
#ifdef __cplusplus
extern "C" {
#endif
void recomp_unhandled_instruction(uint32_t vram);
void yield_self_1ms(uint8_t* rdram);
/* set by Remix code that ends a hooked function by jumping back into it: the hook site then returns too */
extern __thread int remix_hook_tail;
void __f_to_ll_recomp(uint8_t* rdram, recomp_context* ctx);
void __ll_div_recomp(uint8_t* rdram, recomp_context* ctx);
void __ll_lshift_recomp(uint8_t* rdram, recomp_context* ctx);
void __ll_mul_recomp(uint8_t* rdram, recomp_context* ctx);
void __ll_rem_recomp(uint8_t* rdram, recomp_context* ctx);
void __ll_to_f_recomp(uint8_t* rdram, recomp_context* ctx);
void __osContAddressCrc_recomp(uint8_t* rdram, recomp_context* ctx);
void __osDisableInt_recomp(uint8_t* rdram, recomp_context* ctx);
void __osMotorAccess_recomp(uint8_t* rdram, recomp_context* ctx);
void __osRestoreInt_recomp(uint8_t* rdram, recomp_context* ctx);
void __osSetWatchLo_recomp(uint8_t* rdram, recomp_context* ctx);
void __osSpSetPc_recomp(uint8_t* rdram, recomp_context* ctx);
void __ull_div_recomp(uint8_t* rdram, recomp_context* ctx);
void __ull_rem_recomp(uint8_t* rdram, recomp_context* ctx);
void __ull_rshift_recomp(uint8_t* rdram, recomp_context* ctx);
void __ull_to_f_recomp(uint8_t* rdram, recomp_context* ctx);
void bcopy_recomp(uint8_t* rdram, recomp_context* ctx);
void bzero_recomp(uint8_t* rdram, recomp_context* ctx);
void ldiv_recomp(uint8_t* rdram, recomp_context* ctx);
void lldiv_recomp(uint8_t* rdram, recomp_context* ctx);
void memcpy_recomp(uint8_t* rdram, recomp_context* ctx);
void osAiSetFrequency_recomp(uint8_t* rdram, recomp_context* ctx);
void osAiSetNextBuffer_recomp(uint8_t* rdram, recomp_context* ctx);
void osCartRomInit_recomp(uint8_t* rdram, recomp_context* ctx);
void osContGetQuery_recomp(uint8_t* rdram, recomp_context* ctx);
void osContGetReadData_recomp(uint8_t* rdram, recomp_context* ctx);
void osContInit_recomp(uint8_t* rdram, recomp_context* ctx);
void osContStartQuery_recomp(uint8_t* rdram, recomp_context* ctx);
void osContStartReadData_recomp(uint8_t* rdram, recomp_context* ctx);
void osCreateMesgQueue_recomp(uint8_t* rdram, recomp_context* ctx);
void osCreatePiManager_recomp(uint8_t* rdram, recomp_context* ctx);
void osCreateThread_recomp(uint8_t* rdram, recomp_context* ctx);
void osCreateViManager_recomp(uint8_t* rdram, recomp_context* ctx);
void osDestroyThread_recomp(uint8_t* rdram, recomp_context* ctx);
void osDpSetNextBuffer_recomp(uint8_t* rdram, recomp_context* ctx);
void osEPiStartDma_recomp(uint8_t* rdram, recomp_context* ctx);
void osGetCount_recomp(uint8_t* rdram, recomp_context* ctx);
void osGetThreadPri_recomp(uint8_t* rdram, recomp_context* ctx);
void osGetTime_recomp(uint8_t* rdram, recomp_context* ctx);
void osInitialize_recomp(uint8_t* rdram, recomp_context* ctx);
void osInvalDCache_recomp(uint8_t* rdram, recomp_context* ctx);
void osInvalICache_recomp(uint8_t* rdram, recomp_context* ctx);
void osMotorInit_recomp(uint8_t* rdram, recomp_context* ctx);
void osRecvMesg_recomp(uint8_t* rdram, recomp_context* ctx);
void osSendMesg_recomp(uint8_t* rdram, recomp_context* ctx);
void osSetEventMesg_recomp(uint8_t* rdram, recomp_context* ctx);
void osSetIntMask_recomp(uint8_t* rdram, recomp_context* ctx);
void osSetThreadPri_recomp(uint8_t* rdram, recomp_context* ctx);
void osSetTime_recomp(uint8_t* rdram, recomp_context* ctx);
void osSpTaskLoad_recomp(uint8_t* rdram, recomp_context* ctx);
void osSpTaskStartGo_recomp(uint8_t* rdram, recomp_context* ctx);
void osSpTaskYield_recomp(uint8_t* rdram, recomp_context* ctx);
void osSpTaskYielded_recomp(uint8_t* rdram, recomp_context* ctx);
void osStartThread_recomp(uint8_t* rdram, recomp_context* ctx);
void osStopThread_recomp(uint8_t* rdram, recomp_context* ctx);
void osViBlack_recomp(uint8_t* rdram, recomp_context* ctx);
void osViGetCurrentFramebuffer_recomp(uint8_t* rdram, recomp_context* ctx);
void osViGetNextFramebuffer_recomp(uint8_t* rdram, recomp_context* ctx);
void osViSetEvent_recomp(uint8_t* rdram, recomp_context* ctx);
void osViSetMode_recomp(uint8_t* rdram, recomp_context* ctx);
void osViSetYScale_recomp(uint8_t* rdram, recomp_context* ctx);
void osViSwapBuffer_recomp(uint8_t* rdram, recomp_context* ctx);
void osVirtualToPhysical_recomp(uint8_t* rdram, recomp_context* ctx);
void osWritebackDCacheAll_recomp(uint8_t* rdram, recomp_context* ctx);
void osWritebackDCache_recomp(uint8_t* rdram, recomp_context* ctx);
void sinf_recomp(uint8_t* rdram, recomp_context* ctx);
void sqrtf_recomp(uint8_t* rdram, recomp_context* ctx);
void strchr_recomp(uint8_t* rdram, recomp_context* ctx);
void strlen_recomp(uint8_t* rdram, recomp_context* ctx);
#ifdef __cplusplus
}
#endif
#endif
#ifdef __cplusplus
extern "C"
#endif
void remix_ft(const char* n, unsigned sp);
