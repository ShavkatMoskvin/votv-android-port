// ue_wrap/core/ufunction_hook.cpp -- UFunction::SetNativeFunc post/pre hooking using UE4.27 FFrame.

#include "ue_wrap/core/ufunction_hook.h"

#include "CoreMinimal.h"
#include "UObject/Class.h"
#include "UObject/Script.h"
#include "UObject/Stack.h"

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/reflection_props.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/facts/function_row.h"

#include <atomic>
#include <cstdint>
#include <cstring>

namespace ue_wrap::ufunction_hook {
namespace {

namespace R = ue_wrap::reflection;

constexpr int kMaxSlots = 128;
constexpr int kMaxPreParams = 16;
constexpr int kPreFrameBytes = 256;
constexpr uint8_t kExEndFunctionParms = 0x16;

using NativeFn = ::FNativeFuncPtr;

struct Slot {
    void* ufunction = nullptr;
    bool isPre = false;
    NativeFn original = nullptr;
    PostNativeCallback postCb = nullptr;
    PreNativeCallback preCb = nullptr;
    std::atomic<bool> armed{false};
    int paramCount = 0;
    int32_t paramOffsets[kMaxPreParams]{};
    bool streamMismatchLogged = false;
    int32_t resultSize = 0;
    NativeFn thunk = nullptr;
};

Slot g_slots[kMaxSlots];
int g_slotCount = 0;

thread_local bool t_inCb = false;
thread_local CallerFrame t_frame{nullptr, nullptr};
thread_local void* t_result = nullptr;

int32_t CodeOffsetOf(const ::FFrame& Stack) {
    if (!Stack.Code || !Stack.Node) return -1;
    const uint8_t* script = Stack.Node->Script.GetData();
    const int32_t num = Stack.Node->Script.Num();
    if (!script || Stack.Code < script || Stack.Code > script + num) return -1;
    return static_cast<int32_t>(Stack.Code - script);
}

template <int N>
void NativeThunk(::UObject* Context, ::FFrame& Stack, RESULT_DECL) {
    Slot& s = g_slots[N];
    s.original(Context, Stack, Z_Param__Result);
    if (!s.armed.load(std::memory_order_relaxed) || !s.postCb || t_inCb) return;

    void* srcObj = static_cast<void*>(Stack.Object);
    const CallerFrame frame{
        static_cast<void*>(Stack.Node),
        static_cast<uint8_t*>(Stack.Locals),
        CodeOffsetOf(Stack)};
    void* spawned = nullptr;
    if (Z_Param__Result && s.resultSize > 0) {
        const size_t n = static_cast<size_t>(s.resultSize) < sizeof(void*)
                             ? static_cast<size_t>(s.resultSize)
                             : sizeof(void*);
        std::memcpy(&spawned, Z_Param__Result, n);
    }

    t_inCb = true;
    t_frame = frame;
    t_result = Z_Param__Result;
    s.postCb(static_cast<void*>(Context), srcObj, spawned);
    t_result = nullptr;
    t_frame = CallerFrame{nullptr, nullptr};
    t_inCb = false;
}

template <int N>
void PreThunk(::UObject* Context, ::FFrame& Stack, RESULT_DECL) {
    Slot& s = g_slots[N];
    if (!s.armed.load(std::memory_order_relaxed) || t_inCb ||
        !ue_wrap::game_thread::IsGameThread()) {
        s.original(Context, Stack, Z_Param__Result);
        return;
    }

    const auto* exec = ue_wrap::script_gate::ExecHandlers();
    if (!exec) {
        s.original(Context, Stack, Z_Param__Result);
        return;
    }

    uint8_t* const entry = Stack.Code;
    alignas(16) uint8_t frame[kPreFrameBytes];
    const uint8_t* parms = nullptr;

    if (entry) {
        std::memset(frame, 0, sizeof(frame));
        ::UObject* const frameObj = Stack.Object;
        for (int i = 0; i < s.paramCount; ++i) {
            const uint8_t op = *Stack.Code++;
            reinterpret_cast<::FNativeFuncPtr>(exec[op])(frameObj, Stack, frame + s.paramOffsets[i]);
        }
        if (*Stack.Code != kExEndFunctionParms) {
            const unsigned found = *Stack.Code;
            Stack.Code = entry;
            if (!s.streamMismatchLogged) {
                s.streamMismatchLogged = true;
                UE_LOGE("ufunction_hook: pre slot %d (%p) stepped %d params, saw opcode 0x%02X",
                        N, s.ufunction, s.paramCount, found);
            }
            s.original(Context, Stack, Z_Param__Result);
            return;
        }
        parms = frame;
    } else {
        parms = Stack.Locals;
    }

    const CallerFrame caller{
        static_cast<void*>(Stack.Node),
        static_cast<uint8_t*>(Stack.Locals)};
    t_inCb = true;
    t_frame = caller;
    const script_gate::Verdict v =
        s.preCb(static_cast<void*>(Context), static_cast<void*>(Stack.Object), parms);
    t_frame = CallerFrame{nullptr, nullptr};
    t_inCb = false;

    if (v == script_gate::Verdict::Cancel) {
        if (entry) {
            ++Stack.Code;  // consume EX_EndFunctionParms
        }
        return;
    }

    if (entry) {
        Stack.Code = entry;
    }
    s.original(Context, Stack, Z_Param__Result);
}

template <int... Is>
constexpr NativeFn PostThunkTable(int idx, std::integer_sequence<int, Is...>) {
    constexpr NativeFn table[] = { &NativeThunk<Is>... };
    return table[idx];
}

template <int... Is>
constexpr NativeFn PreThunkTable(int idx, std::integer_sequence<int, Is...>) {
    constexpr NativeFn table[] = { &PreThunk<Is>... };
    return table[idx];
}

NativeFn GetPostThunk(int idx) {
    return PostThunkTable(idx, std::make_integer_sequence<int, kMaxSlots>{});
}

NativeFn GetPreThunk(int idx) {
    return PreThunkTable(idx, std::make_integer_sequence<int, kMaxSlots>{});
}

Slot* FindPreSlotLocked(void* ufunction) {
    for (int i = 0; i < g_slotCount; ++i) {
        if (g_slots[i].ufunction == ufunction && g_slots[i].isPre) return &g_slots[i];
    }
    return nullptr;
}

}  // namespace

CallerFrame CurrentCallerFrame() {
    return t_frame;
}

void* CurrentResult() {
    return t_result;
}

static bool InstallPostHookImpl(void* ufunction, PostNativeCallback cb, bool armed) {
    if (!ufunction || !cb) return false;
    for (int i = 0; i < g_slotCount; ++i) {
        if (g_slots[i].ufunction == ufunction && !g_slots[i].isPre && g_slots[i].postCb == cb) {
            g_slots[i].armed.store(armed, std::memory_order_release);
            return true;
        }
    }
    if (g_slotCount >= kMaxSlots) {
        UE_LOGE("ufunction_hook: slot table full (%d)", kMaxSlots);
        return false;
    }
    auto* ufn = static_cast<::UFunction*>(ufunction);
    const NativeFn curFunc = ufn->GetNativeFunc();
    if (!curFunc) {
        UE_LOGE("ufunction_hook: UFunction %p has null Func", ufunction);
        return false;
    }

    const int idx = g_slotCount++;
    Slot& s = g_slots[idx];
    s.ufunction = ufunction;
    s.isPre = false;
    s.postCb = cb;
    const ::FProperty* retProp = ufn->GetReturnProperty();
    s.resultSize = retProp ? retProp->GetSize() : 0;
    s.armed.store(armed, std::memory_order_release);
    s.thunk = GetPostThunk(idx);

    if (Slot* preSlot = FindPreSlotLocked(ufunction)) {
        // Keep the pre-hooks outermost so refused calls never invoke post callbacks.
        s.original = preSlot->original;
        preSlot->original = s.thunk;
        UE_LOGI("ufunction_hook: installed post slot %d under pre hook on '%ls' (armed=%d)",
                idx, R::ToString(R::NameOf(ufunction)).c_str(), armed ? 1 : 0);
        return true;
    }

    s.original = curFunc;
    ufn->SetNativeFunc(s.thunk);
    UE_LOGI("ufunction_hook: installed post slot %d on '%ls' (%p armed=%d)",
            idx, R::ToString(R::NameOf(ufunction)).c_str(), ufunction, armed ? 1 : 0);
    return true;
}

bool SetArmed(void* ufunction, PostNativeCallback cb, bool armed) {
    if (!ufunction || !cb) return false;
    for (int i = 0; i < g_slotCount; ++i) {
        if (g_slots[i].ufunction == ufunction && !g_slots[i].isPre && g_slots[i].postCb == cb) {
            g_slots[i].armed.store(armed, std::memory_order_release);
            return true;
        }
    }
    return false;
}

static bool InstallPreHookImpl(void* ufunction, PreNativeCallback cb, bool armed) {
    if (!ufunction || !cb) return false;
    for (int i = 0; i < g_slotCount; ++i) {
        if (g_slots[i].ufunction == ufunction && g_slots[i].isPre && g_slots[i].preCb == cb) {
            g_slots[i].armed.store(armed, std::memory_order_release);
            return true;
        }
    }
    if (!ue_wrap::script_gate::ExecHandlers()) {
        UE_LOGE("ufunction_hook: InstallPreHook before script_gate::Install");
        return false;
    }
    auto* ufn = static_cast<::UFunction*>(ufunction);
    if (!ufn->HasAnyFunctionFlags(FUNC_Native)) {
        UE_LOGE("ufunction_hook: PreHook refused non-native UFunction '%ls'",
                R::ToString(R::NameOf(ufunction)).c_str());
        return false;
    }
    const auto params = R::FunctionParams(ufunction);
    if (static_cast<int>(params.size()) > kMaxPreParams) {
        UE_LOGE("ufunction_hook: PreHook '%ls' has %zu > %d params",
                R::ToString(R::NameOf(ufunction)).c_str(), params.size(), kMaxPreParams);
        return false;
    }
    constexpr uint64_t kConstRef =
        static_cast<uint64_t>(::CPF_OutParm | ::CPF_ConstParm | ::CPF_ReferenceParm);
    constexpr int32_t kPreFrameSlack = 8;
    for (const auto& p : params) {
        const int32_t written = p.size > 4 ? p.size : 4;
        if (p.flags & ue_wrap::profile::cpf::ReturnParm) {
            UE_LOGE("ufunction_hook: PreHook '%ls' param '%ls' is ReturnParm",
                    R::ToString(R::NameOf(ufunction)).c_str(), p.name.c_str());
            return false;
        }
        if ((p.flags & ue_wrap::profile::cpf::OutParm) && (p.flags & kConstRef) != kConstRef) {
            UE_LOGE("ufunction_hook: PreHook '%ls' param '%ls' is non-const OutParm (flags=0x%llX)",
                    R::ToString(R::NameOf(ufunction)).c_str(), p.name.c_str(),
                    static_cast<unsigned long long>(p.flags));
            return false;
        }
        if (!(p.flags & ue_wrap::profile::cpf::NoDestructor)) {
            UE_LOGE("ufunction_hook: PreHook '%ls' param '%ls' needs destruction",
                    R::ToString(R::NameOf(ufunction)).c_str(), p.name.c_str());
            return false;
        }
        if (p.offset < 0 || p.offset + written + kPreFrameSlack > kPreFrameBytes) {
            UE_LOGE("ufunction_hook: PreHook '%ls' param '%ls' exceeds %d-byte frame",
                    R::ToString(R::NameOf(ufunction)).c_str(), p.name.c_str(), kPreFrameBytes);
            return false;
        }
    }
    const NativeFn curFunc = ufn->GetNativeFunc();
    if (!curFunc) return false;
    if (g_slotCount >= kMaxSlots) {
        UE_LOGE("ufunction_hook: slot table full (%d)", kMaxSlots);
        return false;
    }

    const int idx = g_slotCount++;
    Slot& s = g_slots[idx];
    s.ufunction = ufunction;
    s.isPre = true;
    s.original = curFunc;
    s.preCb = cb;
    s.armed.store(armed, std::memory_order_release);
    s.paramCount = static_cast<int>(params.size());
    for (int i = 0; i < s.paramCount; ++i) {
        s.paramOffsets[i] = params[i].offset;
    }
    s.thunk = GetPreThunk(idx);
    ufn->SetNativeFunc(s.thunk);

    UE_LOGI("ufunction_hook: installed pre slot %d on '%ls' (%p params=%d armed=%d)",
            idx, R::ToString(R::NameOf(ufunction)).c_str(), ufunction, s.paramCount, armed ? 1 : 0);
    return true;
}

bool SetArmed(void* ufunction, PreNativeCallback cb, bool armed) {
    if (!ufunction || !cb) return false;
    for (int i = 0; i < g_slotCount; ++i) {
        if (g_slots[i].ufunction == ufunction && g_slots[i].isPre && g_slots[i].preCb == cb) {
            g_slots[i].armed.store(armed, std::memory_order_release);
            return true;
        }
    }
    return false;
}

bool InstallPostHook(const facts::Resolved& fn, PostNativeCallback cb, bool armed) {
    if (!fn.Fn()) return false;
    const bool ok = InstallPostHookImpl(fn.Fn(), cb, armed);
    if (fn.Row()) fn.Row()->NoteUse(facts::kUseNativeHook, ok);
    return ok;
}

bool InstallPreHook(const facts::Resolved& fn, PreNativeCallback cb, bool armed) {
    if (!fn.Fn()) return false;
    const bool ok = InstallPreHookImpl(fn.Fn(), cb, armed);
    if (fn.Row()) fn.Row()->NoteUse(facts::kUseNativeHook, ok);
    return ok;
}

void DebugForEachHook(HookVisitor visit, void* ctx) {
    if (!visit) return;
    for (int i = 0; i < g_slotCount; ++i) {
        if (g_slots[i].ufunction) visit(ctx, g_slots[i].ufunction, g_slots[i].isPre);
    }
}

}  // namespace ue_wrap::ufunction_hook
