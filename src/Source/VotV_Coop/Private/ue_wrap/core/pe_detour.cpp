// ue_wrap/core/pe_detour.cpp -- UObject::ProcessEvent detour, bypass gate, and perf probes.

#include "CoreMinimal.h"
#include "HAL/ThreadHeartBeat.h"

#include "game_thread_detail.h"

#include "ue_wrap/core/hook.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <atomic>
#include <cstdint>

namespace ue_wrap::game_thread {
namespace {

namespace D = detail;

using ProcessEventFn = void (*)(void* self, void* function, void* params);

ProcessEventFn g_peTrampoline = nullptr;
void* g_peTarget = nullptr;
bool g_patched = false;
std::atomic<bool> g_installed{false};

std::atomic<long long> g_bypassUntilMs{0};
std::atomic<void*> g_bypassResumeFn{nullptr};

std::atomic<bool> g_peCountOn{false};
std::atomic<bool> g_peSelfOn{false};
std::atomic<unsigned long long> g_peDispatchCount{0};
std::atomic<unsigned long long> g_peDispatchCountGT{0};
std::atomic<unsigned long long> g_peDispatchCountCoop{0};
std::atomic<unsigned long long> g_peSelfNs{0};
std::atomic<unsigned long long> g_peSelfSamples{0};
std::atomic<unsigned long long> g_peWholeNs{0};
std::atomic<unsigned long long> g_peEngineNs{0};
std::atomic<unsigned long long> g_peWholeSamples{0};
std::atomic<unsigned long long> g_peTopLevelCount{0};
std::atomic<unsigned long long> g_peWholeOrd{0};
std::atomic<unsigned long long> g_observerBodyNs{0};
std::atomic<unsigned long long> g_observerWorstNs{0};
std::atomic<void*> g_observerWorstFn{nullptr};

constexpr unsigned long long kSelfSampleMask = 255ull;
constexpr int kPeDepthWarnStart = 128;

thread_local int t_peDepth = 0;
thread_local int t_peDepthNextWarn = kPeDepthWarnStart;
thread_local bool t_sampleWhole = false;
thread_local long long t_engineNs = 0;
thread_local uint32_t t_absorbedFaults = 0;

struct PeDepthScope {
    PeDepthScope() { ++t_peDepth; }
    ~PeDepthScope() {
        if (--t_peDepth == 0) t_peDepthNextWarn = kPeDepthWarnStart;
    }
};

void MaybeWarnPeDepth(void* self, void* function) {
    if (t_peDepth < t_peDepthNextWarn) return;
    t_peDepthNextWarn *= 2;
    const std::wstring fn = function ? reflection::ToString(reflection::NameOf(function)) : L"<null>";
    void* cls = self ? reflection::ClassOf(self) : nullptr;
    const std::wstring cn = cls ? reflection::ToString(reflection::NameOf(cls)) : L"<null>";
    UE_LOGW("game_thread: PE recursion depth=%d -- function='%ls' self=%p class='%ls'",
            t_peDepth, fn.c_str(), self, cn.c_str());
}

void RecordCbBodyNs(void* function, long long ns) {
    if (ns <= 0) return;
    g_observerBodyNs.fetch_add(static_cast<unsigned long long>(ns), std::memory_order_relaxed);
    unsigned long long prev = g_observerWorstNs.load(std::memory_order_relaxed);
    const unsigned long long uns = static_cast<unsigned long long>(ns);
    while (uns > prev) {
        if (g_observerWorstNs.compare_exchange_weak(
                prev, uns, std::memory_order_relaxed, std::memory_order_relaxed)) {
            g_observerWorstFn.store(function, std::memory_order_relaxed);
            break;
        }
    }
}

void ProcessEventDetourImpl(void* self, void* function, void* params) {
    const PeDepthScope depthScope;
    MaybeWarnPeDepth(self, function);

    if (D::g_gameThreadId.load(std::memory_order_relaxed) == 0 && ::IsInGameThread()) {
        unsigned long expected = 0;
        D::g_gameThreadId.compare_exchange_strong(
            expected, ue_wrap::bridge::CurrentThreadIdUL(),
            std::memory_order_relaxed, std::memory_order_relaxed);
    }

    const unsigned long tid = ue_wrap::bridge::CurrentThreadIdUL();
    const bool isGt = (tid == D::g_gameThreadId.load(std::memory_order_relaxed));

    const bool countOn = g_peCountOn.load(std::memory_order_relaxed);
    unsigned long long ord = 0;
    if (countOn) {
        ord = g_peDispatchCount.fetch_add(1, std::memory_order_relaxed) + 1;
        if (isGt) g_peDispatchCountGT.fetch_add(1, std::memory_order_relaxed);
        if (reflection::InCoopDispatch()) g_peDispatchCountCoop.fetch_add(1, std::memory_order_relaxed);
        if (t_peDepth == 1 && g_peSelfOn.load(std::memory_order_relaxed)) {
            g_peTopLevelCount.fetch_add(1, std::memory_order_relaxed);
        }
    }

    bool sampleSelf = countOn && g_peSelfOn.load(std::memory_order_relaxed) &&
                      ((ord & kSelfSampleMask) == 0);
    unsigned long long t0 = 0, t1 = 0, t2 = 0, t3 = 0;
    if (sampleSelf) t0 = ue_wrap::bridge::MonotonicNs();

    if (t_peDepth == 1 && D::g_queueDepth.load(std::memory_order_relaxed) != 0 && isGt) {
        if (D::DrainPostedTasksAtTopLevel()) {
            sampleSelf = false;
        }
    }

    if (D::FireInterceptors(self, function, params)) return;

    D::FirePreObservers(self, function, params);

    const bool timeEngine = sampleSelf || t_sampleWhole;
    if (timeEngine) t1 = ue_wrap::bridge::MonotonicNs();
    g_peTrampoline(self, function, params);
    if (timeEngine) t2 = ue_wrap::bridge::MonotonicNs();
    if (t_sampleWhole && t_peDepth == 1 && t2 > t1) {
        t_engineNs = static_cast<long long>(t2 - t1);
    }

    D::FirePostObservers(self, function, params);

    if (sampleSelf) {
        t3 = ue_wrap::bridge::MonotonicNs();
        const long long ours =
            static_cast<long long>((t1 > t0 ? t1 - t0 : 0) + (t3 > t2 ? t3 - t2 : 0));
        if (ours > 0) {
            g_peSelfNs.fetch_add(static_cast<unsigned long long>(ours), std::memory_order_relaxed);
            g_peSelfSamples.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

__attribute__((noinline)) void ProcessEventDetour(void* self, void* function, void* params) {
    const long long until = g_bypassUntilMs.load(std::memory_order_relaxed);
    if (until != 0) {
        void* resumeFn = g_bypassResumeFn.load(std::memory_order_relaxed);
        if (resumeFn != nullptr && function == resumeFn) {
            g_bypassUntilMs.store(0, std::memory_order_relaxed);
            g_bypassResumeFn.store(nullptr, std::memory_order_relaxed);
            UE_LOGW("game_thread: transparent bypass resumed on release function");
        } else if (static_cast<long long>(ue_wrap::bridge::MonotonicMs()) < until) {
            const PeDepthScope depthScope;
            if (g_peTrampoline) g_peTrampoline(self, function, params);
            return;
        } else {
            g_bypassUntilMs.store(0, std::memory_order_relaxed);
            g_bypassResumeFn.store(nullptr, std::memory_order_relaxed);
        }
    }

    if (D::g_queueDepth.load(std::memory_order_relaxed) == 0 &&
        D::g_interceptorActive.load(std::memory_order_relaxed) == 0 &&
        D::g_preObserverActive.load(std::memory_order_relaxed) == 0 &&
        D::g_postObserverActive.load(std::memory_order_relaxed) == 0 &&
        !g_peCountOn.load(std::memory_order_relaxed) &&
        !g_peSelfOn.load(std::memory_order_relaxed)) {
        const PeDepthScope depthScope;
        if (g_peTrampoline) g_peTrampoline(self, function, params);
        return;
    }

    const bool topLevel = (t_peDepth == 0);
    bool whole = false;
    if (topLevel && g_peSelfOn.load(std::memory_order_relaxed)) {
        whole = (g_peWholeOrd.fetch_add(1, std::memory_order_relaxed) & kSelfSampleMask) == 0;
        t_sampleWhole = whole;
        t_engineNs = 0;
    } else if (topLevel) {
        t_sampleWhole = false;
    }

    unsigned long long w0 = 0, w1 = 0;
    if (whole) w0 = ue_wrap::bridge::MonotonicNs();

    ProcessEventDetourImpl(self, function, params);

    if (whole) {
        w1 = ue_wrap::bridge::MonotonicNs();
        const long long span = (w1 > w0) ? static_cast<long long>(w1 - w0) : 0;
        if (span > 0 && t_engineNs > 0) {
            g_peWholeNs.fetch_add(static_cast<unsigned long long>(span), std::memory_order_relaxed);
            g_peEngineNs.fetch_add(static_cast<unsigned long long>(t_engineNs), std::memory_order_relaxed);
            g_peWholeSamples.fetch_add(1, std::memory_order_relaxed);
        }
        t_sampleWhole = false;
    }
}

void ProcessEventGuard(void* self, void* function, void* params) {
    if (g_installed.load(std::memory_order_acquire)) {
        ProcessEventDetour(self, function, params);
        return;
    }
    g_peTrampoline(self, function, params);
}

}  // namespace

namespace detail {

int RunTaskSafe(const Task& task) {
    if (task) task();
    return 0;
}

bool SafeCallInterceptor(UFunctionInterceptor cb, void* self, void* params, void* function) {
    const bool timed = g_peCountOn.load(std::memory_order_relaxed);
    const unsigned long long a = timed ? ue_wrap::bridge::MonotonicNs() : 0;
    const bool intercept = cb(self, params);
    if (timed) {
        const unsigned long long b = ue_wrap::bridge::MonotonicNs();
        if (b > a) RecordCbBodyNs(function, static_cast<long long>(b - a));
    }
    return intercept;
}

void SafeCallObserver(ProcessEventObserverFn cb, void* self, void* function, void* params,
                      const char* /*phase*/) {
    const bool timed = g_peCountOn.load(std::memory_order_relaxed);
    const unsigned long long a = timed ? ue_wrap::bridge::MonotonicNs() : 0;
    cb(self, function, params);
    if (timed) {
        const unsigned long long b = ue_wrap::bridge::MonotonicNs();
        if (b > a) RecordCbBodyNs(function, static_cast<long long>(b - a));
    }
}

}  // namespace detail

bool Patch() {
    if (g_patched) return true;
    if (!reflection::Resolve()) {
        UE_LOGE("game_thread::Patch: reflection unresolved");
        return false;
    }
    const uintptr_t addr = reflection::ProcessEventAddr();
    if (!addr) {
        UE_LOGE("game_thread::Patch: ProcessEventAddr is 0");
        return false;
    }
    if (!ue_wrap::hook::Install(reinterpret_cast<void*>(addr),
                                reinterpret_cast<void*>(&ProcessEventGuard),
                                reinterpret_cast<void**>(&g_peTrampoline),
                                /*followJmpImmune=*/true)) {
        UE_LOGE("game_thread::Patch: hook::Install failed");
        return false;
    }
    g_peTarget = reinterpret_cast<void*>(addr);
    g_patched = true;
    UE_LOGI("game_thread::Patch: hooked ProcessEvent @%p (tramp=%p)",
            g_peTarget, reinterpret_cast<void*>(g_peTrampoline));
    return true;
}

bool Install() {
    if (g_installed.load(std::memory_order_acquire)) return true;
    if (!g_patched && !Patch()) return false;
    g_installed.store(true, std::memory_order_release);
    UE_LOGI("game_thread::Install: armed ProcessEvent dispatcher");
    return true;
}

void Uninstall() {
    g_installed.store(false, std::memory_order_release);
    ClearAllObservers();
    D::ClearAllInterceptors();
    if (g_peTarget) {
        ue_wrap::hook::Disable(g_peTarget);
    }
    g_patched = false;
}

bool IsInstalled() {
    return g_installed.load(std::memory_order_acquire);
}

void SetTransparentBypass(int ms) {
    g_bypassResumeFn.store(nullptr, std::memory_order_relaxed);
    if (ms <= 0) {
        g_bypassUntilMs.store(0, std::memory_order_relaxed);
    } else {
        g_bypassUntilMs.store(
            static_cast<long long>(ue_wrap::bridge::MonotonicMs()) + ms,
            std::memory_order_relaxed);
    }
}

void SetTransparentBypassUntil(void* resumeOnFunction, int maxMs) {
    if (!resumeOnFunction) {
        SetTransparentBypass(maxMs);
        return;
    }
    g_bypassResumeFn.store(resumeOnFunction, std::memory_order_relaxed);
    const int capped = maxMs > 0 ? maxMs : 5000;
    g_bypassUntilMs.store(
        static_cast<long long>(ue_wrap::bridge::MonotonicMs()) + capped,
        std::memory_order_relaxed);
}

uint32_t AbsorbedFaultsOnThisThread() {
    return t_absorbedFaults;
}

void SetPerfCounting(bool countDispatches, bool sampleSelfTime) {
    g_peCountOn.store(countDispatches, std::memory_order_relaxed);
    g_peSelfOn.store(sampleSelfTime, std::memory_order_relaxed);
}

unsigned long long PeDispatchCountTotal()     { return g_peDispatchCount.load(std::memory_order_relaxed); }
unsigned long long PeDispatchCountGTTotal()   { return g_peDispatchCountGT.load(std::memory_order_relaxed); }
unsigned long long PeDispatchCountCoopTotal() { return g_peDispatchCountCoop.load(std::memory_order_relaxed); }
unsigned long long PeSelfNsTotal()            { return g_peSelfNs.load(std::memory_order_relaxed); }
unsigned long long PeWholeNsTotal()           { return g_peWholeNs.load(std::memory_order_relaxed); }
unsigned long long PeEngineNsTotal()          { return g_peEngineNs.load(std::memory_order_relaxed); }
unsigned long long PeWholeSampleTotal()       { return g_peWholeSamples.load(std::memory_order_relaxed); }
unsigned long long PeTopLevelCountTotal()     { return g_peTopLevelCount.load(std::memory_order_relaxed); }
unsigned long long PeSelfSampleTotal()        { return g_peSelfSamples.load(std::memory_order_relaxed); }
unsigned long long PeObserverBodyNsTotal()    { return g_observerBodyNs.load(std::memory_order_relaxed); }
unsigned long long PeObserverWorstNs()        { return g_observerWorstNs.load(std::memory_order_relaxed); }
void*              PeObserverWorstFn()        { return g_observerWorstFn.load(std::memory_order_relaxed); }

}  // namespace ue_wrap::game_thread
