// ue_wrap/core/kismet_timer.cpp -- see ue_wrap/core/kismet_timer.h.

#include "ue_wrap/core/kismet_timer.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cstdint>

namespace ue_wrap::kismet_timer {
namespace {

namespace R = ue_wrap::reflection;

void* g_library = nullptr;
void* g_clear = nullptr;
uint64_t g_nextLogMs = 0;

bool Prepare(ParamFrame& f, void* object, const wchar_t* function) {
    if (!f.valid()) return false;
    f.Set<void*>(L"Object", object);
    ue_wrap::bridge::ScopedFString fnStr(function);
    R::FString fs = fnStr.View();
    return f.SetRaw(L"FunctionName", &fs, sizeof(fs));
}

}  // namespace

bool Resolved() {
    if (g_library && g_clear) return true;
    if (!g_library) g_library = R::FindClassDefaultObject(L"KismetSystemLibrary");
    void* cls = g_library ? R::FindClass(L"KismetSystemLibrary") : nullptr;
    if (cls && !g_clear) g_clear = R::FindFunction(cls, L"K2_ClearTimer");
    if (g_library && g_clear) return true;
    const uint64_t now = ue_wrap::bridge::MonotonicMs();
    if (now >= g_nextLogMs) {
        g_nextLogMs = now + 1000;
        UE_LOGW("kismet_timer: KismetSystemLibrary or K2_ClearTimer not found (library=%p, function=%p)", g_library, g_clear);
    }
    return false;
}

bool Clear(void* object, const wchar_t* function) {
    if (!object || !function || !Resolved()) return false;
    ParamFrame f(g_clear);
    return Prepare(f, object, function) && Call(g_library, f);
}

}  // namespace ue_wrap::kismet_timer
