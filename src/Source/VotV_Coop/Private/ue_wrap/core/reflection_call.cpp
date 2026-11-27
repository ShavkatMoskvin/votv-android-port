// ue_wrap/core/reflection_call.cpp -- the one path our code calls a UFunction through:
// CallFunction and what it keeps per call, the coop-origin latch, the call census and the frame
// that says whether the dispatch it entered faulted.

#include "ue_wrap/core/reflection.h"

#include <atomic>

namespace ue_wrap::reflection {

namespace {
thread_local int t_coopDispatchDepth = 0;
struct CoopDispatchScope {
    CoopDispatchScope() { ++t_coopDispatchDepth; }
    ~CoopDispatchScope() { --t_coopDispatchDepth; }
};

constexpr int kCallSites = 128;
std::atomic<bool> g_callCensusOn{false};
std::atomic<unsigned long long> g_coopCalls{0};
struct CallSite {
    std::atomic<void*> fn{nullptr};
    std::atomic<unsigned long long> n{0};
};
CallSite g_callSites[kCallSites];

void NoteCoopCall(void* fn) {
    for (int i = 0; i < kCallSites; ++i) {
        void* cur = g_callSites[i].fn.load(std::memory_order_relaxed);
        if (cur == fn) { g_callSites[i].n.fetch_add(1, std::memory_order_relaxed); return; }
        if (!cur) {
            void* expected = nullptr;
            if (g_callSites[i].fn.compare_exchange_strong(expected, fn,
                    std::memory_order_relaxed, std::memory_order_relaxed)) {
                g_callSites[i].n.fetch_add(1, std::memory_order_relaxed);
            }
            --i;
        }
    }
}

struct CallFrame { void* object; void* function; bool faulted; };
thread_local CallFrame* t_call = nullptr;
struct CallFrameScope {
    CallFrame* hidden;
    explicit CallFrameScope(CallFrame* f) : hidden(t_call) { t_call = f; }
    ~CallFrameScope() { t_call = hidden; }
};
}  // namespace

bool InCoopDispatch() { return t_coopDispatchDepth > 0; }

void SetCoopCallCensus(bool on) { g_callCensusOn.store(on, std::memory_order_relaxed); }

unsigned long long CoopCallCountTotal() { return g_coopCalls.load(std::memory_order_relaxed); }

bool CoopCallSiteAt(int i, void** outFn, unsigned long long* outCount) {
    if (i < 0 || i >= kCallSites || !outFn || !outCount) return false;
    *outFn = g_callSites[i].fn.load(std::memory_order_relaxed);
    *outCount = g_callSites[i].n.load(std::memory_order_relaxed);
    return *outFn != nullptr;
}

void NoteDispatchFault(void* object, void* function) {
    if (t_call && t_call->object == object && t_call->function == function) t_call->faulted = true;
}

bool CallFunction(void* object, void* function, void* params) {
    using ProcessEventFn = void (*)(void* self, void* function, void* params);
    const auto processEvent = reinterpret_cast<ProcessEventFn>(ProcessEventAddr());
    if (!processEvent || !object || !function) return false;
    g_coopCalls.fetch_add(1, std::memory_order_relaxed);
    if (g_callCensusOn.load(std::memory_order_relaxed)) NoteCoopCall(function);
    CallFrame frame{object, function, false};
    const CallFrameScope frameScope(&frame);
    CoopDispatchScope scope;
    processEvent(object, function, params);
    return !frame.faulted;
}

}  // namespace ue_wrap::reflection
