// ue_wrap/world/skysphere.cpp -- see ue_wrap/world/skysphere.h. Engine access for the night-sky
// actor (Anewsky_C). The two actor offsets are resolved from the live class via reflection,
// with the Alpha 0.9.0-n values as logged fallbacks; saveSlot.moonPhase is resolved lazily, by
// name only, and stays inert if it cannot be found. Mirrors ue_wrap/world/daynightcycle.cpp's cache
// + resolve shape.

#include "ue_wrap/world/skysphere.h"

#include "ue_wrap/actors/inventory.h"  // ResolveSaveSlot: moonPhase lives on the save, not the actor
#include "ue_wrap/core/call.h"         // ParamFrame + Call, to clear the BP's own moon-phase timer
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwchar>

namespace ue_wrap::skysphere {
namespace {

namespace R = reflection;
namespace E = engine;

std::atomic<bool> g_resolved{false};
ue_wrap::CachedObjRef g_skyCls;
int32_t g_skyCompOff     = -1;
int32_t g_moonPhaseOff   = -1;
int32_t g_saveMoonOff    = -2;
ue_wrap::CachedObjRef g_timerClearedFor;

ue_wrap::CachedObjRef g_skyCache;

void* SkyComponent(void* newsky) {
    if (!newsky || g_skyCompOff < 0) return nullptr;
    return *reinterpret_cast<void* const*>(
        reinterpret_cast<const char*>(newsky) + g_skyCompOff);
}

void ClearMoonPhaseTimer(void* sky) {
    if (!sky || (g_timerClearedFor.Alive() && g_timerClearedFor.Raw() == sky)) return;
    static void* sKslCdo  = nullptr;
    static void* sClearFn = nullptr;
    if (!sKslCdo) sKslCdo = R::FindClassDefaultObject(L"KismetSystemLibrary");
    if (sKslCdo && !sClearFn) {
        if (void* kc = R::FindClass(L"KismetSystemLibrary"))
            sClearFn = R::FindFunction(kc, L"K2_ClearTimer");
    }
    if (!sKslCdo || !sClearFn) {
        static bool sWarned = false;
        if (!sWarned) { sWarned = true;
            UE_LOGW("skysphere: K2_ClearTimer unresolved -- the BP's 10 s setMoonPhase timer still "
                    "runs, so this peer re-derives the moon phase from its own clock between "
                    "applies"); }
        return;
    }
    ue_wrap::ParamFrame f(sClearFn);
    if (!f.valid()) return;
    f.Set<void*>(L"Object", sky);
    ue_wrap::bridge::ScopedFString fnStr(L"setMoonPhase");
    R::FString fs = fnStr.View();
    if (!f.SetRaw(L"FunctionName", &fs, sizeof(fs))) return;
    if (ue_wrap::Call(sKslCdo, f)) {
        g_timerClearedFor.Set(sky);
        UE_LOGI("skysphere: cleared newsky.setMoonPhase's 10 s timer on %p -- the host owns the "
                "moon phase on this peer", sky);
    }
}

}  // namespace

bool EnsureResolved() {
    if (g_resolved.load(std::memory_order_acquire) && g_skyCls.Alive()) return true;
    void* cls = R::FindClass(L"newsky_C");
    if (!cls) {
        g_resolved.store(false, std::memory_order_release);
        return false;
    }

    const int32_t skyOff = R::FindPropertyOffset(cls, L"sky");
    const int32_t moonOff = R::FindPropertyOffset(cls, L"moonPhase_mirror");
    if (skyOff < 0 || moonOff < 0) {
        UE_LOGE("skysphere: newsky_C missing sky/moonPhase_mirror (%d/%d)", skyOff, moonOff);
        g_resolved.store(false, std::memory_order_release);
        return false;
    }

    g_skyCls.Set(cls);
    g_skyCompOff = skyOff;
    g_moonPhaseOff   = moonOff;
    g_resolved.store(true, std::memory_order_release);
    UE_LOGI("skysphere: resolved newsky_C=%p sky@0x%04X moonPhase_mirror@0x%04X",
            cls, skyOff, moonOff);
    return true;
}

void* Sky() {
    if (g_skyCache.Alive()) return g_skyCache.Raw();  // steady-state: array-slot reads only
    // The sky actor is a singleton that, once found, stays live. THROTTLE the GUObjectArray
    // scan to once/sec so a transient miss can never become a per-call walk (the standing
    // per-frame-FindObjectByClass ban). Game-thread-only -> the static is unguarded.
    static std::chrono::steady_clock::time_point s_lastScan{};
    const auto now = std::chrono::steady_clock::now();
    if (now - s_lastScan < std::chrono::seconds(1)) return nullptr;
    s_lastScan = now;
    if (!EnsureResolved()) return nullptr;
    g_skyCache.Set(R::FindObjectByClass(L"newsky_C"));
    return g_skyCache.Raw();  // fresh from the walk (null on miss)
}

bool ReadSky(FRotator& skyWorldRot, float& moonPhase) {
    void* sky = Sky();
    if (!sky || g_moonPhaseOff < 0) return false;
    void* comp = SkyComponent(sky);
    if (!comp) return false;
    skyWorldRot = E::GetComponentWorldRotation(comp);
    moonPhase = *reinterpret_cast<const float*>(
        reinterpret_cast<const char*>(sky) + g_moonPhaseOff);
    return true;
}

void ApplySky(const FRotator& skyWorldRot, float moonPhase) {
    void* sky = Sky();
    if (!sky || g_moonPhaseOff < 0) return;
    if (void* comp = SkyComponent(sky)) E::SetComponentWorldRotation(comp, skyWorldRot);
    // The phase goes to saveSlot.moonPhase and nowhere else. moonPhase_mirror is not a second
    // home for it: newsky's Tick re-assigns the mirror FROM saveSlot.moonPhase and then paints
    // the moon material from it, all in one straight-line block, so a write to the mirror has no
    // reader left.
    ClearMoonPhaseTimer(sky);
    if (void* save = ue_wrap::inventory::ResolveSaveSlot()) {
        if (g_saveMoonOff == -2) {
            void* saveCls = R::ClassOf(save);
            g_saveMoonOff = saveCls ? R::FindPropertyOffset(saveCls, L"moonPhase") : -1;
            if (g_saveMoonOff < 0)
                UE_LOGW("skysphere: saveSlot.moonPhase offset unresolved -- the moon phase is "
                        "local-only on this peer");
            else
                UE_LOGI("skysphere: saveSlot.moonPhase@0x%04X", g_saveMoonOff);
        }
        if (g_saveMoonOff >= 0)
            *reinterpret_cast<float*>(reinterpret_cast<char*>(save) + g_saveMoonOff) = moonPhase;
    }
}

bool ReadEye(bool& eye) {
    void* sky = Sky();
    if (!sky) return false;
    // The bool's place is the class's layout, the same in every world, so it is found once.
    static int32_t sOff = -2;
    static uint8_t sMask = 0;
    if (sOff == -2) {
        int32_t off = -1;
        sOff = R::FindBoolProperty(R::ClassOf(sky), L"eye", off, sMask) ? off : -1;
        if (sOff < 0) UE_LOGW("skysphere: newsky_C.eye did not resolve by name -- the eye cannot be read");
    }
    if (sOff < 0) return false;
    eye = (*(reinterpret_cast<const uint8_t*>(sky) + sOff) & sMask) != 0;
    return true;
}

bool CallSetEye(bool eye) {
    void* sky = Sky();
    void* fn = sky ? R::FindDispatchFunctionCached(R::ClassOf(sky), L"setEye") : nullptr;
    if (!fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid() || !f.Set<bool>(L"eye", eye)) return false;
    return ue_wrap::Call(sky, f);
}

}  // namespace ue_wrap::skysphere
