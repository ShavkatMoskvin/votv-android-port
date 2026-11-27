// ue_wrap/core/game_thread_detail.h -- private seam between game_thread.cpp and pe_detour.cpp.

#pragma once

#include "ue_wrap/core/game_thread.h"

#include <atomic>
#include <cstdint>

namespace ue_wrap::game_thread::detail {

constexpr int kBloomWords = 64;
constexpr unsigned kBloomBits = kBloomWords * 64u;
extern std::atomic<uint64_t> g_postBloom[kBloomWords];
extern std::atomic<uint64_t> g_preBloom[kBloomWords];
extern std::atomic<uint64_t> g_intcBloom[kBloomWords];
extern std::atomic<int> g_interceptorActive;
extern std::atomic<int> g_postObserverActive;
extern std::atomic<int> g_preObserverActive;

inline unsigned BloomBit(void* fn) {
    return static_cast<unsigned>((reinterpret_cast<uintptr_t>(fn) >> 4) & (kBloomBits - 1));
}

inline bool BloomMaybe(const std::atomic<uint64_t>* bloom, void* fn) {
    const unsigned b = BloomBit(fn);
    return (bloom[b >> 6].load(std::memory_order_relaxed) & (1ull << (b & 63))) != 0;
}

extern std::atomic<int> g_queueDepth;
extern std::atomic<unsigned long> g_gameThreadId;

bool FireInterceptorsMatched(void* self, void* function, void* params);
void FireObserversMatched(bool post, void* self, void* function, void* params);
bool DrainPostedTasksAtTopLevel();
void ClearAllInterceptors();

inline bool FireInterceptors(void* self, void* function, void* params) {
    const int active = g_interceptorActive.load(std::memory_order_relaxed);
    if (active <= 0) return false;
    if (!BloomMaybe(g_intcBloom, function)) return false;
    return FireInterceptorsMatched(self, function, params);
}

inline void FirePreObservers(void* self, void* function, void* params) {
    const int active = g_preObserverActive.load(std::memory_order_relaxed);
    if (active <= 0) return;
    if (!BloomMaybe(g_preBloom, function)) return;
    FireObserversMatched(false, self, function, params);
}

inline void FirePostObservers(void* self, void* function, void* params) {
    const int active = g_postObserverActive.load(std::memory_order_relaxed);
    if (active <= 0) return;
    if (!BloomMaybe(g_postBloom, function)) return;
    FireObserversMatched(true, self, function, params);
}

int RunTaskSafe(const Task& task);
bool SafeCallInterceptor(UFunctionInterceptor cb, void* self, void* params, void* function);
void SafeCallObserver(ProcessEventObserverFn cb, void* self, void* function, void* params,
                      const char* phase);

}  // namespace ue_wrap::game_thread::detail
