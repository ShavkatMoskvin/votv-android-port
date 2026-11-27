// ue_wrap/core/game_thread.cpp -- observer/interceptor registries, Bloom probes, and game-thread task pump.

#include "game_thread_detail.h"

#include "CoreMinimal.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/engine/spawn_gate.h"

#include <chrono>
#include <deque>
#include <mutex>
#include <utility>

namespace ue_wrap::game_thread {
namespace {

namespace D = detail;

void BloomAdd(std::atomic<uint64_t>* bloom, void* fn) {
    const unsigned b = D::BloomBit(fn);
    bloom[b >> 6].fetch_or(1ull << (b & 63), std::memory_order_release);
}

void BloomClear(std::atomic<uint64_t>* bloom) {
    for (int i = 0; i < D::kBloomWords; ++i) {
        bloom[i].store(0, std::memory_order_relaxed);
    }
}

struct InterceptorSlot {
    std::atomic<void*> targetFn{nullptr};
    std::atomic<UFunctionInterceptor> cb{nullptr};
};

InterceptorSlot g_interceptors[kMaxInterceptors];

bool SetInterceptorSlot(void* targetFn, UFunctionInterceptor cb) {
    if (!targetFn || !cb) return false;
    for (int i = 0; i < kMaxInterceptors; ++i) {
        if (g_interceptors[i].targetFn.load(std::memory_order_relaxed) == targetFn &&
            g_interceptors[i].cb.load(std::memory_order_relaxed) == cb) {
            return true;
        }
    }
    for (int i = 0; i < kMaxInterceptors; ++i) {
        if (g_interceptors[i].targetFn.load(std::memory_order_relaxed) == nullptr) {
            g_interceptors[i].cb.store(cb, std::memory_order_relaxed);
            g_interceptors[i].targetFn.store(targetFn, std::memory_order_release);
            D::g_interceptorActive.fetch_add(1, std::memory_order_release);
            BloomAdd(D::g_intcBloom, targetFn);
            return true;
        }
    }
    return false;
}

void ClearInterceptorSlot(void* targetFn, UFunctionInterceptor cb) {
    for (int i = 0; i < kMaxInterceptors; ++i) {
        if (g_interceptors[i].targetFn.load(std::memory_order_relaxed) == targetFn &&
            g_interceptors[i].cb.load(std::memory_order_relaxed) == cb) {
            g_interceptors[i].targetFn.store(nullptr, std::memory_order_release);
            g_interceptors[i].cb.store(nullptr, std::memory_order_relaxed);
            D::g_interceptorActive.fetch_sub(1, std::memory_order_release);
        }
    }
}

struct ObserverSlot {
    std::atomic<void*> targetFn{nullptr};
    std::atomic<ProcessEventObserverFn> cb{nullptr};
};

ObserverSlot g_postObservers[kMaxObservers];
ObserverSlot g_preObservers[kMaxObservers];

bool SetObserverSlot(ObserverSlot table[], std::atomic<int>& activeCounter,
                     std::atomic<uint64_t>* bloom, void* targetFn, ProcessEventObserverFn cb) {
    if (!targetFn || !cb) return false;
    for (int i = 0; i < kMaxObservers; ++i) {
        if (table[i].targetFn.load(std::memory_order_relaxed) == targetFn &&
            table[i].cb.load(std::memory_order_relaxed) == cb) {
            return true;
        }
    }
    for (int i = 0; i < kMaxObservers; ++i) {
        if (table[i].targetFn.load(std::memory_order_relaxed) == nullptr) {
            table[i].cb.store(cb, std::memory_order_relaxed);
            table[i].targetFn.store(targetFn, std::memory_order_release);
            activeCounter.fetch_add(1, std::memory_order_release);
            BloomAdd(bloom, targetFn);
            return true;
        }
    }
    return false;
}

void ClearObserverSlot(ObserverSlot table[], std::atomic<int>& activeCounter,
                       void* targetFn, ProcessEventObserverFn cb) {
    for (int i = 0; i < kMaxObservers; ++i) {
        if (table[i].targetFn.load(std::memory_order_relaxed) == targetFn &&
            table[i].cb.load(std::memory_order_relaxed) == cb) {
            table[i].targetFn.store(nullptr, std::memory_order_release);
            table[i].cb.store(nullptr, std::memory_order_relaxed);
            activeCounter.fetch_sub(1, std::memory_order_release);
        }
    }
}

std::mutex g_queueMutex;
std::deque<Task> g_queue;
std::atomic<void (*)()> g_pumpPrologue{nullptr};

std::atomic<unsigned long long> g_tasksRun{0};
uint64_t g_drainSerial = 0;

int g_gateDeferrals = 0;
std::chrono::steady_clock::time_point g_gateEpisodeStart{};
std::chrono::steady_clock::time_point g_gateNextHoldWarn{};

void RunPumpPrologue() {
    void (*fn)() = g_pumpPrologue.load(std::memory_order_acquire);
    if (!fn) return;
    const auto t0 = std::chrono::steady_clock::now();
    D::RunTaskSafe(Task(fn));
    const long long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
    if (ms >= 10) {
        UE_LOGI("[HITCH-SRC] pump prologue = %lld ms", ms);
    }
}

void NoteGateDeferral() {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    if (g_gateDeferrals++ == 0) {
        g_gateEpisodeStart = now;
        g_gateNextHoldWarn = now + seconds(5);
        return;
    }
    if (now >= g_gateNextHoldWarn) {
        g_gateNextHoldWarn = now + seconds(5);
        UE_LOGW("game_thread: pump deferred for %lld ms and counting (%d dispatches) -- "
                "world refuses spawns",
                static_cast<long long>(duration_cast<milliseconds>(now - g_gateEpisodeStart).count()),
                g_gateDeferrals);
    }
}

void NoteGateEpisodeEnd() {
    using namespace std::chrono;
    if (g_gateDeferrals == 0) return;
    UE_LOGI("game_thread: pump drain resumed after %d deferrals (%lld ms)",
            g_gateDeferrals,
            static_cast<long long>(duration_cast<milliseconds>(
                steady_clock::now() - g_gateEpisodeStart).count()));
    g_gateDeferrals = 0;
}

void Pump() {
    for (;;) {
        Task task;
        {
            std::lock_guard<std::mutex> lk(g_queueMutex);
            if (g_queue.empty()) return;
            task = std::move(g_queue.front());
            g_queue.pop_front();
            D::g_queueDepth.store(static_cast<int>(g_queue.size()), std::memory_order_release);
        }
        D::RunTaskSafe(task);
        g_tasksRun.fetch_add(1, std::memory_order_relaxed);
    }
}

}  // namespace

namespace detail {

std::atomic<uint64_t> g_postBloom[kBloomWords]{};
std::atomic<uint64_t> g_preBloom[kBloomWords]{};
std::atomic<uint64_t> g_intcBloom[kBloomWords]{};
std::atomic<int> g_interceptorActive{0};
std::atomic<int> g_postObserverActive{0};
std::atomic<int> g_preObserverActive{0};
std::atomic<int> g_queueDepth{0};
std::atomic<unsigned long> g_gameThreadId{0};

bool FireInterceptorsMatched(void* self, void* function, void* params) {
    const int active = g_interceptorActive.load(std::memory_order_acquire);
    int seen = 0;
    for (int i = 0; i < kMaxInterceptors && seen < active; ++i) {
        void* fn = g_interceptors[i].targetFn.load(std::memory_order_acquire);
        if (!fn) continue;
        ++seen;
        if (fn != function) continue;
        UFunctionInterceptor cb = g_interceptors[i].cb.load(std::memory_order_relaxed);
        if (cb && SafeCallInterceptor(cb, self, params, function)) {
            return true;
        }
    }
    return false;
}

void FireObserversMatched(bool post, void* self, void* function, void* params) {
    ObserverSlot* table = post ? g_postObservers : g_preObservers;
    const int active = (post ? g_postObserverActive : g_preObserverActive).load(std::memory_order_acquire);
    const char* phase = post ? "POST" : "PRE";
    int seen = 0;
    for (int i = 0; i < kMaxObservers && seen < active; ++i) {
        void* fn = table[i].targetFn.load(std::memory_order_acquire);
        if (!fn) continue;
        ++seen;
        if (fn != function) continue;
        ProcessEventObserverFn cb = table[i].cb.load(std::memory_order_relaxed);
        if (cb) SafeCallObserver(cb, self, function, params, phase);
    }
}

bool DrainPostedTasksAtTopLevel() {
    RunPumpPrologue();
    if (ue_wrap::spawn_gate::WorldRefusesSpawns()) {
        NoteGateDeferral();
        return false;
    }
    NoteGateEpisodeEnd();
    const auto drainT0 = std::chrono::steady_clock::now();
    ++g_drainSerial;
    Pump();
    const long long drainMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - drainT0).count();
    if (drainMs >= 10) {
        UE_LOGI("[HITCH-SRC] posted-task drain = %lld ms", drainMs);
    }
    return true;
}

void ClearAllInterceptors() {
    for (int i = 0; i < kMaxInterceptors; ++i) {
        g_interceptors[i].targetFn.store(nullptr, std::memory_order_release);
        g_interceptors[i].cb.store(nullptr, std::memory_order_relaxed);
    }
    g_interceptorActive.store(0, std::memory_order_release);
    BloomClear(g_intcBloom);
}

}  // namespace detail

void SetPumpPrologue(void (*fn)()) {
    g_pumpPrologue.store(fn, std::memory_order_release);
}

void Post(Task task) {
    if (!task) return;
    std::lock_guard<std::mutex> lk(g_queueMutex);
    g_queue.push_back(std::move(task));
    D::g_queueDepth.store(static_cast<int>(g_queue.size()), std::memory_order_release);
}

bool IsGameThread() {
    unsigned long gt = D::g_gameThreadId.load(std::memory_order_relaxed);
    if (gt == 0 && ::IsInGameThread()) {
        gt = ue_wrap::bridge::CurrentThreadIdUL();
        D::g_gameThreadId.store(gt, std::memory_order_relaxed);
    }
    return gt != 0 && gt == ue_wrap::bridge::CurrentThreadIdUL();
}

bool IsDefinitelyOffGameThread() {
    unsigned long gt = D::g_gameThreadId.load(std::memory_order_relaxed);
    if (gt == 0 && ::IsInGameThread()) {
        gt = ue_wrap::bridge::CurrentThreadIdUL();
        D::g_gameThreadId.store(gt, std::memory_order_relaxed);
    }
    return gt != 0 && gt != ue_wrap::bridge::CurrentThreadIdUL();
}

unsigned long long TasksRun() {
    return g_tasksRun.load(std::memory_order_relaxed);
}

uint64_t DrainSerial() {
    return g_drainSerial;
}

bool RegisterInterceptor(const facts::Resolved& target, UFunctionInterceptor cb) {
    if (!target.Fn()) return false;
    const bool ok = SetInterceptorSlot(target.Fn(), cb);
    if (target.Row()) target.Row()->NoteUse(facts::kUseInterceptor, ok);
    return ok;
}

void UnregisterInterceptor(void* targetUFunction, UFunctionInterceptor cb) {
    ClearInterceptorSlot(targetUFunction, cb);
}

bool RegisterPostObserver(const facts::Resolved& target, ProcessEventObserverFn cb) {
    if (!target.Fn()) return false;
    const bool ok = SetObserverSlot(g_postObservers, D::g_postObserverActive, D::g_postBloom, target.Fn(), cb);
    if (target.Row()) target.Row()->NoteUse(facts::kUseObserver, ok);
    return ok;
}

bool RegisterPreObserver(const facts::Resolved& target, ProcessEventObserverFn cb) {
    if (!target.Fn()) return false;
    const bool ok = SetObserverSlot(g_preObservers, D::g_preObserverActive, D::g_preBloom, target.Fn(), cb);
    if (target.Row()) target.Row()->NoteUse(facts::kUseObserver, ok);
    return ok;
}

void UnregisterObservers(void* targetUFunction, ProcessEventObserverFn cb) {
    if (!targetUFunction || !cb) return;
    ClearObserverSlot(g_postObservers, D::g_postObserverActive, targetUFunction, cb);
    ClearObserverSlot(g_preObservers, D::g_preObserverActive, targetUFunction, cb);
}

void ClearAllObservers() {
    for (int i = 0; i < kMaxObservers; ++i) {
        g_postObservers[i].targetFn.store(nullptr, std::memory_order_release);
        g_postObservers[i].cb.store(nullptr, std::memory_order_relaxed);
        g_preObservers[i].targetFn.store(nullptr, std::memory_order_release);
        g_preObservers[i].cb.store(nullptr, std::memory_order_relaxed);
    }
    D::g_postObserverActive.store(0, std::memory_order_release);
    D::g_preObserverActive.store(0, std::memory_order_release);
    BloomClear(D::g_postBloom);
    BloomClear(D::g_preBloom);
}

void DebugForEachRegistration(RegistrationVisitor visit, void* ctx) {
    if (!visit) return;
    for (int i = 0; i < kMaxInterceptors; ++i) {
        void* fn = g_interceptors[i].targetFn.load(std::memory_order_acquire);
        if (fn) visit(ctx, fn, 0);
    }
    for (int i = 0; i < kMaxObservers; ++i) {
        void* fn = g_postObservers[i].targetFn.load(std::memory_order_acquire);
        if (fn) visit(ctx, fn, 1);
    }
    for (int i = 0; i < kMaxObservers; ++i) {
        void* fn = g_preObservers[i].targetFn.load(std::memory_order_acquire);
        if (fn) visit(ctx, fn, 2);
    }
}

int PostObserverCount() { return D::g_postObserverActive.load(std::memory_order_relaxed); }
int PreObserverCount()  { return D::g_preObserverActive.load(std::memory_order_relaxed); }
int InterceptorCount()  { return D::g_interceptorActive.load(std::memory_order_relaxed); }

}  // namespace ue_wrap::game_thread
