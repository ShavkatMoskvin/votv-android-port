// ue_wrap/core/script_gate.cpp -- Blueprint script-body watch/cancel gate over ProcessLocalScriptFunction.

#include "ue_wrap/core/script_gate.h"

#include "CoreMinimal.h"
#include "UObject/Class.h"
#include "UObject/Stack.h"

#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/hook.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_loop.h"
#include "ue_wrap/core/ue_bridge.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

namespace ue_wrap::script_gate {
namespace {

namespace GT = ue_wrap::game_thread;
namespace R = ue_wrap::reflection;

using LoopFn = void (*)(void* ctx, void* stack, void* result);

LoopFn g_trampoline = nullptr;
void* g_target = nullptr;
std::atomic<bool> g_installed{false};
std::atomic<const ExecHandler*> g_execHandlers{nullptr};
std::atomic<int> g_acquireCount{0};
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_countOn{false};

constexpr int kSlotBits = 13;
constexpr int kSlots = 1 << kSlotBits;
constexpr int kMaxKeyed = kSlots * 3 / 8;
constexpr std::uint64_t kTombstone = 1ull;

struct Entry {
    std::atomic<std::uint64_t> key{0};
    std::atomic<bool> enabled{false};
    int tag = 0;
    PreFn pre = nullptr;
    PostFn post = nullptr;
    const wchar_t* name = nullptr;
    const wchar_t* className = nullptr;
    std::uint64_t classKey = 0;
    std::atomic<bool> resolved{true};
    std::atomic<bool> dead{false};
    std::atomic<bool> unjudged{false};
};

Entry g_fnTable[kSlots];
Entry g_nameTable[kSlots];
constexpr int kScriptBloomWords = 8;
std::atomic<std::uint64_t> g_fnBloom[kScriptBloomWords]{};
std::atomic<std::uint64_t> g_nameBloom[kScriptBloomWords]{};
std::atomic<int> g_fnWatches{0};
std::atomic<int> g_nameWatches{0};
std::atomic<int> g_namesPending{0};
std::atomic<int> g_unjudged{0};
std::uint64_t g_judgedAtClassSet = 0;
int g_fnKeyed = 0;
int g_nameKeyed = 0;
std::mutex g_regMutex;

inline std::uint64_t HashKey(std::uint64_t key) {
    return (key >> 4) * 0x9E3779B97F4A7C15ull;
}

inline unsigned ScriptBloomBit(std::uint64_t key) {
    return static_cast<unsigned>(HashKey(key) >> (64 - 9));
}

inline void ScriptBloomAdd(std::atomic<std::uint64_t>* bloom, std::uint64_t key) {
    const unsigned b = ScriptBloomBit(key);
    bloom[b >> 6].fetch_or(1ull << (b & 63), std::memory_order_release);
}

inline bool ScriptBloomMaybe(const std::atomic<std::uint64_t>* bloom, std::uint64_t key) {
    const unsigned b = ScriptBloomBit(key);
    return (bloom[b >> 6].load(std::memory_order_relaxed) & (1ull << (b & 63))) != 0;
}

inline int SlotOf(std::uint64_t key) {
    return static_cast<int>(HashKey(key) >> (64 - kSlotBits));
}

inline std::uint64_t NameKey(const R::FName& n) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(n.ComparisonIndex)) << 32) |
           static_cast<std::uint32_t>(n.Number);
}

inline std::uint64_t OwnerKey(void* fn) {
    void* owner = R::OuterOf(fn);
    return owner ? NameKey(R::NameOf(owner)) : 0;
}

inline bool OtherOwner(const Entry& e, void* fn, std::uint64_t& owner) {
    if (e.classKey == 0) return false;
    if (owner == 0) owner = OwnerKey(fn);
    return owner != e.classKey;
}

std::atomic<unsigned long long> g_calls{0};
std::atomic<unsigned long long> g_callsGT{0};
std::atomic<unsigned long long> g_matched{0};
std::atomic<unsigned long long> g_cancelled{0};
std::atomic<unsigned long long> g_offGT{0};
std::atomic<unsigned long long> g_faults{0};

thread_local int t_vmDepth = 0;
thread_local bool t_vmDepthWarned = false;

struct VmDepthGuard {
    int& depth;
    explicit VmDepthGuard(int& d) : depth(d) { ++depth; }
    ~VmDepthGuard() {
        --depth;
        if (depth < 96) t_vmDepthWarned = false;
    }
    VmDepthGuard(const VmDepthGuard&) = delete;
    VmDepthGuard& operator=(const VmDepthGuard&) = delete;
};

thread_local int t_depth = 0;
thread_local int t_tag = 0;
thread_local void* t_object = nullptr;
thread_local void* t_function = nullptr;
thread_local const wchar_t* t_name = nullptr;

struct ActiveScope;
thread_local ActiveScope* t_activeHead = nullptr;

struct ActiveScope {
    ActiveScope* prev;
    int prevTag;
    void* prevObject;
    void* prevFunction;
    const wchar_t* prevName;
    void* self;
    void* caller;

    ActiveScope(int tag, void* object, void* function, const wchar_t* name, void* callerFunction)
        : prev(t_activeHead),
          prevTag(t_tag),
          prevObject(t_object),
          prevFunction(t_function),
          prevName(t_name),
          self(function),
          caller(callerFunction) {
        ++t_depth;
        t_tag = tag;
        t_object = object;
        t_function = function;
        t_name = name;
        t_activeHead = this;
    }

    ~ActiveScope() {
        --t_depth;
        t_tag = prevTag;
        t_object = prevObject;
        t_function = prevFunction;
        t_name = prevName;
        t_activeHead = prev;
    }

    ActiveScope(const ActiveScope&) = delete;
    ActiveScope& operator=(const ActiveScope&) = delete;
};

struct ActiveScopeBits;
thread_local ActiveScopeBits* t_scopeBitsHead = nullptr;

struct ActiveScopeBits {
    ActiveScopeBits* prev;
    void* fn;
    uintptr_t bits;
    explicit ActiveScopeBits(void* f) : prev(t_scopeBitsHead), fn(f), bits(0) {
        t_scopeBitsHead = this;
    }
    ~ActiveScopeBits() {
        t_scopeBitsHead = prev;
    }
    ActiveScopeBits(const ActiveScopeBits&) = delete;
    ActiveScopeBits& operator=(const ActiveScopeBits&) = delete;
};

bool SameLiteral(const wchar_t* a, const wchar_t* b) {
    if (a == b) return true;
    if (!a || !b) return false;
    return std::wcscmp(a, b) == 0;
}

std::uint64_t PlaceholderKey(const wchar_t* name, const wchar_t* className) {
    std::uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&h](const wchar_t* s) {
        if (!s) return;
        for (; *s; ++s) {
            h ^= static_cast<std::uint64_t>(*s);
            h *= 0x100000001B3ull;
        }
    };
    mix(name);
    h ^= 0xFFu;
    h *= 0x100000001B3ull;
    mix(className);
    return (h <= kTombstone) ? 2ull : h;
}

bool TableHasEnabledMatch(Entry* table, std::uint64_t key, void* fn, std::uint64_t& owner,
                          int& firstTag, const wchar_t*& firstName) {
    if (key <= kTombstone) return false;
    for (int i = SlotOf(key), n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
        const std::uint64_t k = table[i].key.load(std::memory_order_relaxed);
        if (k == 0) return false;
        if (k != key) continue;
        const Entry& e = table[i];
        if (!e.enabled.load(std::memory_order_relaxed) || !e.resolved.load(std::memory_order_relaxed))
            continue;
        if (OtherOwner(e, fn, owner)) continue;
        if (firstTag == 0 && e.tag != 0) firstTag = e.tag;
        if (!firstName && e.name) firstName = e.name;
        return true;
    }
    return false;
}

bool FireTable(Entry* table, std::uint64_t key, const Call& base, bool post) {
    if (key <= kTombstone) return false;
    bool cancel = false;
    std::uint64_t owner = 0;
    for (int i = SlotOf(key), n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
        const std::uint64_t k = table[i].key.load(std::memory_order_acquire);
        if (k == 0) break;
        if (k != key) continue;
        Entry& e = table[i];
        if (!e.enabled.load(std::memory_order_acquire) || !e.resolved.load(std::memory_order_acquire))
            continue;
        if (OtherOwner(e, base.function, owner)) continue;
        Call call = base;
        call.tag = e.tag;
        if (post) {
            if (e.post) e.post(call);
        } else if (e.pre) {
            if (e.pre(call) == Verdict::Cancel) cancel = true;
        }
    }
    return cancel;
}

bool RegisterInTable(Entry* table, std::atomic<int>& activeCount, int& keyedCount,
                     std::uint64_t key, int tag, PreFn pre, PostFn post,
                     const wchar_t* name, const wchar_t* className, std::uint64_t classKey,
                     bool resolved, bool unjudged, bool startEnabled = true,
                     std::atomic<std::uint64_t>* bloom = nullptr) {
    if (key <= kTombstone) return false;
    auto writeAt = [&](Entry& t) {
        t.tag = tag;
        t.pre = pre;
        t.post = post;
        t.name = name;
        t.className = className;
        t.classKey = classKey;
        t.resolved.store(resolved, std::memory_order_relaxed);
        t.dead.store(false, std::memory_order_relaxed);
        t.unjudged.store(unjudged, std::memory_order_relaxed);
        t.enabled.store(startEnabled, std::memory_order_relaxed);
        t.key.store(key, std::memory_order_release);
        if (bloom && resolved) ScriptBloomAdd(bloom, key);
        ++keyedCount;
        if (startEnabled) activeCount.fetch_add(1, std::memory_order_release);
    };
    int firstTombstone = -1;
    for (int i = SlotOf(key), n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
        Entry& e = table[i];
        const std::uint64_t k = e.key.load(std::memory_order_relaxed);
        if (k == kTombstone) {
            if (firstTombstone < 0) firstTombstone = i;
            continue;
        }
        if (k == 0) {
            if (keyedCount >= kMaxKeyed) return false;
            writeAt(table[firstTombstone >= 0 ? firstTombstone : i]);
            return true;
        }
        if (k == key && e.tag == tag && e.pre == pre && e.post == post &&
            SameLiteral(e.name, name) && SameLiteral(e.className, className)) {
            if (e.dead.load(std::memory_order_relaxed)) return false;
            if (bloom && resolved) ScriptBloomAdd(bloom, key);
            if (startEnabled && !e.enabled.exchange(true, std::memory_order_release)) {
                activeCount.fetch_add(1, std::memory_order_release);
            }
            return true;
        }
    }
    if (firstTombstone >= 0 && keyedCount < kMaxKeyed) {
        writeAt(table[firstTombstone]);
        return true;
    }
    return false;
}

enum class ClassAnswer : uint8_t { NotLoaded, Declared, Undeclared, Native };

ClassAnswer AskClass(const wchar_t* className, const wchar_t* name) {
    void* cls = ue_wrap::object_index::ClassByName(className);
    if (!cls) return ClassAnswer::NotLoaded;
    void* fn = R::FindFunction(cls, name);
    if (!fn) return ClassAnswer::Undeclared;
    auto* ufn = static_cast<::UFunction*>(fn);
    return ufn->HasAnyFunctionFlags(FUNC_Native) ? ClassAnswer::Native : ClassAnswer::Declared;
}

void LogNeverFires(const wchar_t* className, const wchar_t* name, ClassAnswer a) {
    if (a == ClassAnswer::Native) {
        UE_LOGE("script_gate: class '%ls' declares '%ls' native -- watch can never fire",
                className, name);
    } else {
        UE_LOGE("script_gate: class '%ls' declares no function '%ls' -- watch can never fire",
                className, name);
    }
}

void JudgeWaitingClasses() {
    if (g_unjudged.load(std::memory_order_relaxed) == 0) return;
    const std::uint64_t set = ue_wrap::object_index::ClassSetVersion();
    if (set == g_judgedAtClassSet) return;
    g_judgedAtClassSet = set;
    int declared = 0;
    int dead = 0;
    std::lock_guard<std::mutex> lk(g_regMutex);
    for (Entry& e : g_nameTable) {
        if (e.key.load(std::memory_order_relaxed) <= kTombstone ||
            !e.unjudged.load(std::memory_order_relaxed)) {
            continue;
        }
        const ClassAnswer a = AskClass(e.className, e.name);
        if (a == ClassAnswer::NotLoaded) continue;
        e.unjudged.store(false, std::memory_order_relaxed);
        g_unjudged.fetch_sub(1, std::memory_order_relaxed);
        if (a == ClassAnswer::Declared) {
            ++declared;
            continue;
        }
        if (e.enabled.exchange(false, std::memory_order_release)) {
            g_nameWatches.fetch_sub(1, std::memory_order_release);
        }
        e.dead.store(true, std::memory_order_release);
        ++dead;
        LogNeverFires(e.className, e.name, a);
    }
    if (declared || dead) {
        UE_LOGI("script_gate: %d class-scoped watch(es) judged: %d declared, %d dead; %d wait",
                declared + dead, declared, dead, g_unjudged.load(std::memory_order_relaxed));
    }
}

bool WatchNameScoped(const wchar_t* className, const wchar_t* name, int tag, PreFn pre, PostFn post) {
    if (!name || !*name) return false;
    if (className && !*className) return false;
    if (!g_installed.load(std::memory_order_acquire)) {
        UE_LOGW("script_gate: WatchName(%ls) before gate installed -- refusing", name);
        return false;
    }
    bool needResolve = false;
    {
        std::lock_guard<std::mutex> lk(g_regMutex);
        for (Entry& e : g_nameTable) {
            if (e.key.load(std::memory_order_relaxed) <= kTombstone) continue;
            if (e.tag == tag && e.pre == pre && e.post == post &&
                SameLiteral(e.name, name) && SameLiteral(e.className, className)) {
                if (e.dead.load(std::memory_order_relaxed)) return false;
                if (!e.enabled.exchange(true, std::memory_order_release)) {
                    g_nameWatches.fetch_add(1, std::memory_order_release);
                }
                return true;
            }
        }
        const std::uint64_t ph = PlaceholderKey(name, className);
        if (!RegisterInTable(g_nameTable, g_nameWatches, g_nameKeyed, ph, tag, pre, post,
                             name, className, 0, /*resolved=*/false, /*unjudged=*/false)) {
            UE_LOGE("script_gate: name table full adding '%ls'", name);
            return false;
        }
        g_namesPending.fetch_add(1, std::memory_order_release);
        needResolve = true;
    }
    if (needResolve) {
        if (GT::IsGameThread()) {
            ResolvePendingNames();
        } else {
            GT::Post([] { ResolvePendingNames(); });
        }
    }
    return true;
}

bool UnwatchNameScoped(const wchar_t* className, const wchar_t* name, int tag, PreFn pre, PostFn post) {
    if (!name || !*name) return false;
    std::lock_guard<std::mutex> lk(g_regMutex);
    bool found = false;
    for (Entry& e : g_nameTable) {
        if (e.key.load(std::memory_order_relaxed) <= kTombstone || !e.name || e.tag != tag ||
            e.pre != pre || e.post != post || std::wcscmp(e.name, name) != 0 ||
            !SameLiteral(e.className, className)) {
            continue;
        }
        if (e.enabled.exchange(false, std::memory_order_release)) {
            g_nameWatches.fetch_sub(1, std::memory_order_release);
        }
        if (e.resolved.load(std::memory_order_relaxed)) {
            e.key.store(kTombstone, std::memory_order_release);
            if (g_nameKeyed > 0) --g_nameKeyed;
        }
        found = true;
    }
    return found;
}

bool ScopedWatchLive(const wchar_t* className, const wchar_t* name, int tag) {
    if (!name || !*name) return false;
    std::lock_guard<std::mutex> lk(g_regMutex);
    for (const Entry& e : g_nameTable) {
        if (e.key.load(std::memory_order_relaxed) <= kTombstone || !e.name || e.tag != tag ||
            std::wcscmp(e.name, name) != 0 || !SameLiteral(e.className, className)) {
            continue;
        }
        if (e.resolved.load(std::memory_order_relaxed) &&
            e.enabled.load(std::memory_order_relaxed) &&
            !e.dead.load(std::memory_order_relaxed)) {
            return true;
        }
    }
    return false;
}

bool ScopedWatchSettled(const wchar_t* className, const wchar_t* name, int tag) {
    if (!name || !*name) return true;
    std::lock_guard<std::mutex> lk(g_regMutex);
    for (const Entry& e : g_nameTable) {
        if (e.key.load(std::memory_order_relaxed) <= kTombstone || !e.name || e.tag != tag ||
            std::wcscmp(e.name, name) != 0 || !SameLiteral(e.className, className)) {
            continue;
        }
        if (!e.resolved.load(std::memory_order_relaxed)) return false;
    }
    return true;
}

void LoopDetour(void* ctx, void* stack, void* result) {
    if (!g_installed.load(std::memory_order_relaxed)) {
        g_trampoline(ctx, stack, result);
        return;
    }

    const VmDepthGuard vmDepthGuard(t_vmDepth);
    if (t_vmDepth >= 112 && stack) {
        if (!t_vmDepthWarned) {
            t_vmDepthWarned = true;
            static std::atomic<uint64_t> s_warnCount{0};
            const uint64_t hit = s_warnCount.fetch_add(1, std::memory_order_relaxed);
            if (hit < 8) {
                auto* curF = static_cast<::FFrame*>(stack);
                std::wstring chain;
                for (int i = 0; i < 12 && curF; ++i, curF = curF->PreviousFrame) {
                    if (i > 0) chain += L" <- ";
                    void* f = static_cast<void*>(curF->Node);
                    void* ow = f ? R::OuterOf(f) : nullptr;
                    if (ow) {
                        chain += R::ToString(R::NameOf(ow));
                        chain += L"::";
                    }
                    chain += f ? R::ToString(R::NameOf(f)) : L"?";
                }
                UE_LOGW("script_gate: deep BP recursion depth=%d (%ls)", t_vmDepth, chain.c_str());
            }
        }
        if (t_vmDepth >= 144) {
            static std::atomic<uint64_t> s_abortCount{0};
            const uint64_t aborts = s_abortCount.fetch_add(1, std::memory_order_relaxed);
            if (aborts < 16 || (aborts & (aborts - 1)) == 0) {
                auto* curF = static_cast<::FFrame*>(stack);
                void* f = curF ? static_cast<void*>(curF->Node) : nullptr;
                void* ow = f ? R::OuterOf(f) : nullptr;
                UE_LOGE("script_gate: RECURSION_GUARD aborted runaway BP call #%llu depth=%d fn=%ls::%ls",
                        static_cast<unsigned long long>(aborts + 1), t_vmDepth,
                        ow ? R::ToString(R::NameOf(ow)).c_str() : L"?",
                        f ? R::ToString(R::NameOf(f)).c_str() : L"?");
            }
            g_cancelled.fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }

    const bool countOn = g_countOn.load(std::memory_order_relaxed);
    if (countOn) {
        g_calls.fetch_add(1, std::memory_order_relaxed);
        if (GT::IsGameThread()) g_callsGT.fetch_add(1, std::memory_order_relaxed);
    }

    if (!g_enabled.load(std::memory_order_relaxed) || !stack) {
        g_trampoline(ctx, stack, result);
        return;
    }

    const bool haveFn = g_fnWatches.load(std::memory_order_relaxed) > 0;
    const bool haveName = g_nameWatches.load(std::memory_order_relaxed) > 0;
    if (!haveFn && !haveName) {
        g_trampoline(ctx, stack, result);
        return;
    }

    auto* frame = static_cast<::FFrame*>(stack);
    void* fn = static_cast<void*>(frame->Node);
    void* obj = static_cast<void*>(frame->Object);
    if (!fn) {
        g_trampoline(ctx, stack, result);
        return;
    }

    const std::uint64_t fnKey = reinterpret_cast<uintptr_t>(fn);
    std::uint64_t nameKey = 0;
    std::uint64_t owner = 0;
    int firstTag = 0;
    const wchar_t* firstName = nullptr;

    bool hitFn = false;
    bool hitName = false;
    if (haveFn && ScriptBloomMaybe(g_fnBloom, fnKey)) {
        hitFn = TableHasEnabledMatch(g_fnTable, fnKey, fn, owner, firstTag, firstName);
    }
    if (haveName) {
        nameKey = NameKey(R::NameOf(fn));
        if (nameKey != 0 && ScriptBloomMaybe(g_nameBloom, nameKey)) {
            hitName = TableHasEnabledMatch(g_nameTable, nameKey, fn, owner, firstTag, firstName);
        }
    }

    if (!hitFn && !hitName) {
        g_trampoline(ctx, stack, result);
        return;
    }

    if (!GT::IsGameThread()) {
        g_offGT.fetch_add(1, std::memory_order_relaxed);
        g_trampoline(ctx, stack, result);
        return;
    }

    g_matched.fetch_add(1, std::memory_order_relaxed);

    ::FFrame* prev = frame->PreviousFrame;
    void* callerObj = prev ? static_cast<void*>(prev->Object) : nullptr;
    void* callerFn = prev ? static_cast<void*>(prev->Node) : nullptr;
    uint8_t* callerLocals = prev ? static_cast<uint8_t*>(prev->Locals) : nullptr;

    Call call{};
    call.object = obj;
    call.function = fn;
    call.locals = static_cast<uint8_t*>(frame->Locals);
    call.result = result;
    call.callerObject = callerObj;
    call.callerFunction = callerFn;
    call.callerLocals = callerLocals;
    call.stack = stack;
    call.tag = firstTag;
    call.depth = t_depth + 1;
    call.fromOurCode = R::InCoopDispatch();

    uintptr_t callScopeBits = 0;
    call.scopeMark = &callScopeBits;

    bool cancel = false;
    if (hitFn && FireTable(g_fnTable, fnKey, call, /*post=*/false)) cancel = true;
    if (hitName && FireTable(g_nameTable, nameKey, call, /*post=*/false)) cancel = true;

    if (cancel) {
        g_cancelled.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    {
        const ActiveScope activeScope(firstTag, obj, fn, firstName, callerFn);
        ActiveScopeBits activeBits(fn);
        activeBits.bits = callScopeBits;
        g_trampoline(ctx, stack, result);
    }
    call.scopeMark = nullptr;

    if (hitFn) FireTable(g_fnTable, fnKey, call, /*post=*/true);
    if (nameKey && hitName) FireTable(g_nameTable, nameKey, call, /*post=*/true);
}

}  // namespace

bool Patch() {
    if (g_target) return true;
    int cands = 0;
    const uintptr_t loop = script_loop::ByCode(0, cands);
    if (!loop) {
        UE_LOGE("script_gate::Patch: ProcessLocalScriptFunction unresolved");
        return false;
    }
    if (!ue_wrap::hook::Install(reinterpret_cast<void*>(loop),
                                reinterpret_cast<void*>(&LoopDetour),
                                reinterpret_cast<void**>(&g_trampoline),
                                /*followJmpImmune=*/true)) {
        UE_LOGE("script_gate::Patch: hook::Install failed");
        return false;
    }
    g_target = reinterpret_cast<void*>(loop);
    UE_LOGI("script_gate::Patch: hooked script loop @%p (tramp=%p)",
            g_target, reinterpret_cast<void*>(g_trampoline));
    return true;
}

bool Install() {
    if (g_installed.load(std::memory_order_acquire)) return true;
    if (!g_target && !Patch()) return false;

    const std::uintptr_t* gn = script_loop::ResolveGNatives();
    if (!gn || !script_loop::TableFilled(gn)) {
        UE_LOGE("script_gate::Install: GNatives unavailable or unfilled");
        return false;
    }
    g_execHandlers.store(reinterpret_cast<const ExecHandler*>(gn), std::memory_order_release);

    uintptr_t virt = 0, fin = 0;
    const uintptr_t byHandlers = script_loop::ByHandlers(gn, virt, fin);
    if (byHandlers != reinterpret_cast<uintptr_t>(g_target)) {
        UE_LOGE("script_gate::Install: script loop mismatch");
        return false;
    }

    g_installed.store(true, std::memory_order_release);
    UE_LOGI("script_gate::Install: armed (GNatives=%p)", static_cast<const void*>(gn));
    return true;
}

bool IsInstalled() {
    return g_installed.load(std::memory_order_acquire);
}

const ExecHandler* ExecHandlers() {
    return g_execHandlers.load(std::memory_order_acquire);
}

bool Watch(const facts::Resolved& fn, int tag, PreFn pre, PostFn post) {
    void* ufunction = fn.Fn();
    if (!ufunction) return false;
    bool ok = false;
    if (!g_installed.load(std::memory_order_acquire)) {
        UE_LOGW("script_gate: Watch called before Install");
    } else if (static_cast<::UFunction*>(ufunction)->HasAnyFunctionFlags(FUNC_Native)) {
        UE_LOGE("script_gate: Watch refused native UFunction %p (%ls)",
                ufunction, R::ToString(R::NameOf(ufunction)).c_str());
    } else {
        std::lock_guard<std::mutex> lk(g_regMutex);
        ok = RegisterInTable(g_fnTable, g_fnWatches, g_fnKeyed,
                             reinterpret_cast<uintptr_t>(ufunction),
                             tag, pre, post, nullptr, nullptr, 0,
                             /*resolved=*/true, /*unjudged=*/false,
                             /*startEnabled=*/true, g_fnBloom);
    }
    if (fn.Row()) fn.Row()->NoteUse(facts::kUseScriptGate, ok);
    return ok;
}

bool Unwatch(const facts::Resolved& fn, int tag, PreFn pre, PostFn post) {
    void* ufunction = fn.Fn();
    if (!ufunction) return false;
    const std::uint64_t key = reinterpret_cast<uintptr_t>(ufunction);
    std::lock_guard<std::mutex> lk(g_regMutex);
    bool found = false;
    for (int i = SlotOf(key), n = 0; n < kSlots; ++n, i = (i + 1) & (kSlots - 1)) {
        Entry& e = g_fnTable[i];
        const std::uint64_t k = e.key.load(std::memory_order_relaxed);
        if (k == 0) break;
        if (k == key && e.tag == tag && e.pre == pre && e.post == post) {
            if (e.enabled.exchange(false, std::memory_order_release)) {
                g_fnWatches.fetch_sub(1, std::memory_order_release);
            }
            found = true;
        }
    }
    return found;
}

bool WatchName(const facts::Function& row, int tag, PreFn pre, PostFn post) {
    bool ok = false;
    switch (row.GetMode()) {
    case facts::Mode::AnyClass:
        ok = WatchNameScoped(nullptr, row.Name(), tag, pre, post);
        break;
    case facts::Mode::Declared:
        ok = (row.Class() && *row.Class())
                 ? WatchNameScoped(row.Class(), row.Name(), tag, pre, post)
                 : false;
        break;
    default:
        if (row.FirstMisuse()) {
            UE_LOGE("script_gate: WatchName refused row %s (mode must be AnyClass or Declared)",
                    row.Ident());
        }
        return false;
    }
    row.NoteUse(facts::kUseScriptGate, ok);
    return ok;
}

bool UnwatchName(const facts::Function& row, int tag, PreFn pre, PostFn post) {
    if (row.GetMode() == facts::Mode::AnyClass) {
        return UnwatchNameScoped(nullptr, row.Name(), tag, pre, post);
    }
    if (row.GetMode() == facts::Mode::Declared) {
        return row.Class() && UnwatchNameScoped(row.Class(), row.Name(), tag, pre, post);
    }
    return false;
}

bool NameWatchLive(const facts::Function& row, int tag) {
    if (row.GetMode() == facts::Mode::AnyClass) {
        return ScopedWatchLive(nullptr, row.Name(), tag);
    }
    if (row.GetMode() == facts::Mode::Declared) {
        return row.Class() && ScopedWatchLive(row.Class(), row.Name(), tag);
    }
    return false;
}

bool NameWatchSettled(const facts::Function& row, int tag) {
    if (row.GetMode() == facts::Mode::AnyClass) {
        return ScopedWatchSettled(nullptr, row.Name(), tag);
    }
    if (row.GetMode() == facts::Mode::Declared) {
        return !row.Class() || ScopedWatchSettled(row.Class(), row.Name(), tag);
    }
    return true;
}

void DebugForEachWatch(WatchVisitor visit, void* ctx) {
    if (!visit) return;
    std::lock_guard<std::mutex> lk(g_regMutex);
    for (const Entry& e : g_fnTable) {
        const std::uint64_t k = e.key.load(std::memory_order_relaxed);
        if (k > kTombstone && e.enabled.load(std::memory_order_relaxed)) {
            visit(ctx, reinterpret_cast<void*>(static_cast<uintptr_t>(k)), nullptr, nullptr, e.tag);
        }
    }
    for (const Entry& e : g_nameTable) {
        const std::uint64_t k = e.key.load(std::memory_order_relaxed);
        if (k > kTombstone && e.enabled.load(std::memory_order_relaxed) &&
            !e.dead.load(std::memory_order_relaxed)) {
            visit(ctx, nullptr, e.className, e.name, e.tag);
        }
    }
}

int PendingNameCount() {
    return g_namesPending.load(std::memory_order_acquire);
}

void ResolvePendingNames() {
    if (!GT::IsGameThread()) return;
    JudgeWaitingClasses();
    if (g_namesPending.load(std::memory_order_acquire) == 0) return;

    struct Pending { const wchar_t* name; const wchar_t* className; };
    Pending pending[kMaxKeyed];
    int n = 0;
    {
        std::lock_guard<std::mutex> lk(g_regMutex);
        for (int i = 0; i < kSlots && n < kMaxKeyed; ++i) {
            const Entry& e = g_nameTable[i];
            if (e.key.load(std::memory_order_relaxed) > kTombstone &&
                !e.resolved.load(std::memory_order_relaxed) && e.name) {
                pending[n++] = {e.name, e.className};
            }
        }
    }

    for (int j = 0; j < n; ++j) {
        const Pending& p = pending[j];
        const R::FName f = ue_wrap::fname_utils::StringToFName(p.name);
        if (f.ComparisonIndex == 0) continue;
        R::FName c{};
        if (p.className) {
            c = ue_wrap::fname_utils::StringToFName(p.className);
            if (c.ComparisonIndex == 0) continue;
        }
        const ClassAnswer answer =
            p.className ? AskClass(p.className, p.name) : ClassAnswer::Declared;
        const bool neverFires = answer == ClassAnswer::Undeclared || answer == ClassAnswer::Native;
        const bool unjudged = p.className && answer == ClassAnswer::NotLoaded;

        std::lock_guard<std::mutex> lk(g_regMutex);
        for (int i = 0; i < kSlots; ++i) {
            Entry& e = g_nameTable[i];
            if (e.key.load(std::memory_order_relaxed) <= kTombstone ||
                e.resolved.load(std::memory_order_relaxed) ||
                e.name != p.name || e.className != p.className) {
                continue;
            }
            const bool wasEnabled = e.enabled.exchange(false, std::memory_order_release);
            e.name = nullptr;
            e.className = nullptr;
            e.resolved.store(true, std::memory_order_release);
            g_namesPending.fetch_sub(1, std::memory_order_release);
            if (wasEnabled) g_nameWatches.fetch_sub(1, std::memory_order_release);

            if (neverFires) {
                LogNeverFires(p.className ? p.className : L"", p.name, answer);
                e.name = p.name;
                e.className = p.className;
                e.dead.store(true, std::memory_order_release);
                continue;
            }

            const int savedTag = e.tag;
            const PreFn savedPre = e.pre;
            const PostFn savedPost = e.post;
            e.tag = 0;
            e.pre = nullptr;
            e.post = nullptr;
            e.resolved.store(false, std::memory_order_relaxed);
            e.unjudged.store(false, std::memory_order_relaxed);
            e.key.store(kTombstone, std::memory_order_release);
            --g_nameKeyed;

            if (RegisterInTable(g_nameTable, g_nameWatches, g_nameKeyed, NameKey(f), savedTag,
                                savedPre, savedPost, p.name, p.className,
                                p.className ? NameKey(c) : 0,
                                /*resolved=*/true, unjudged, /*startEnabled=*/wasEnabled, g_nameBloom)) {
                if (unjudged) g_unjudged.fetch_add(1, std::memory_order_relaxed);
            } else {
                UE_LOGE("script_gate: name table full resolving '%ls'", p.name);
            }
        }
    }
}

static std::mutex g_holdMutex;

void Acquire(const char* who) {
    std::lock_guard<std::mutex> lk(g_holdMutex);
    if (g_acquireCount.fetch_add(1, std::memory_order_acq_rel) == 0) {
        g_enabled.store(true, std::memory_order_release);
        UE_LOGI("script_gate: ENABLED (first holder=%s)", who ? who : "unknown");
    }
}

void Release(const char* who) {
    std::lock_guard<std::mutex> lk(g_holdMutex);
    const int prev = g_acquireCount.fetch_sub(1, std::memory_order_acq_rel);
    if (prev <= 1) {
        if (prev < 1) g_acquireCount.store(0, std::memory_order_release);
        g_enabled.store(false, std::memory_order_release);
        UE_LOGI("script_gate: DISABLED (last holder=%s)", who ? who : "unknown");
    }
}

bool IsEnabled() {
    return g_enabled.load(std::memory_order_acquire);
}

Active CurrentThreadCall() {
    return Active{t_depth > 0, t_tag, t_depth, t_object, t_function, t_name};
}

bool IsBodyActive(void* function, void* callerFunction) {
    if (!function) return false;
    for (ActiveScope* s = t_activeHead; s != nullptr; s = s->prev) {
        if (s->self != function) continue;
        if (!callerFunction || s->caller == callerFunction) return true;
    }
    return false;
}

uint8_t* OutParamPtr(const Call& call, int32_t paramOffset) {
    const auto* frame = static_cast<const ::FFrame*>(call.stack);
    if (!frame || paramOffset < 0) return nullptr;
    for (const ::FOutParmRec* p = frame->OutParms; p != nullptr; p = p->NextOutParm) {
        if (p->Property && p->Property->GetOffset_ForInternal() == paramOffset) {
            return p->PropAddr;
        }
    }
    return nullptr;
}

void MarkScope(const Call& call, uintptr_t bits) {
    if (call.scopeMark) *call.scopeMark |= bits;
}

uintptr_t ScopeBits(void* function) {
    if (!function) return 0;
    for (const ActiveScopeBits* s = t_scopeBitsHead; s != nullptr; s = s->prev) {
        if (s->fn == function) return s->bits;
    }
    return 0;
}

uintptr_t ScopeBitFor(const void* owner) {
    constexpr int kBits = 64;
    static const void* s_owners[kBits] = {};
    static int s_count = 0;
    if (!owner) return 0;
    for (int i = 0; i < s_count; ++i) {
        if (s_owners[i] == owner) return static_cast<uintptr_t>(1) << i;
    }
    if (s_count >= kBits) return 0;
    s_owners[s_count] = owner;
    return static_cast<uintptr_t>(1) << s_count++;
}

void* OutermostFunction(const Call& call) {
    constexpr int kMaxFrames = 64;
    const auto* frame = static_cast<const ::FFrame*>(call.stack);
    void* outer = frame ? static_cast<void*>(frame->Node) : nullptr;
    for (int i = 0; frame && i < kMaxFrames; ++i) {
        const auto* prev = frame->PreviousFrame;
        if (!prev) break;
        outer = static_cast<void*>(prev->Node);
        frame = prev;
    }
    return outer;
}

Stats GetStats() {
    return Stats{
        g_calls.load(std::memory_order_relaxed),
        g_callsGT.load(std::memory_order_relaxed),
        g_matched.load(std::memory_order_relaxed),
        g_cancelled.load(std::memory_order_relaxed),
        g_offGT.load(std::memory_order_relaxed),
        g_faults.load(std::memory_order_relaxed),
        g_fnWatches.load(std::memory_order_relaxed),
        g_nameWatches.load(std::memory_order_relaxed),
        g_enabled.load(std::memory_order_relaxed),
        g_installed.load(std::memory_order_relaxed),
    };
}

void SetPerfCounting(bool on) {
    g_countOn.store(on, std::memory_order_relaxed);
}

}  // namespace ue_wrap::script_gate
