// ue_wrap/actors/sleep.cpp -- see ue_wrap/actors/sleep.h.

#include "ue_wrap/actors/sleep.h"

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/engine/engine.h"  // GetWorldContext
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/world/world_singleton.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/engine/world_identity.h"

#include <chrono>
#include <vector>

namespace ue_wrap::sleep {
namespace {

namespace R = ue_wrap::reflection;
namespace P = ue_wrap::profile;

ue_wrap::CachedObjRef g_gmCls;

int32_t g_offIsSleep = -1;
int32_t g_offDreamProb = -1;
int32_t g_offSaveSlot = -1;
int32_t g_offBed = -1;
int32_t g_offOrigPawn = -1;
int32_t g_offDreaming = -1;
int32_t g_offNightmaresOn = -1;
ue_wrap::CachedObjRef g_wakeupFn;
ue_wrap::CachedObjRef g_sleepFn;
ue_wrap::CachedObjRef g_createDreamFn;

ue_wrap::CachedObjRef g_saveSlotCls;
int32_t g_offSleepNeed = -1;

void* g_gsCdo = nullptr;
void* g_setDilationFn = nullptr;
void* g_getDilationFn = nullptr;

ue_wrap::CachedObjRef g_bedCls;

int32_t g_offSleepCam = -1;
int32_t g_offSleepingPawn = -1;

std::chrono::steady_clock::time_point g_nextResolve{};
bool g_coreResolved = false;

void ResolvePass() {
    if (g_coreResolved && g_gmCls.Alive() && g_saveSlotCls.Alive() && g_wakeupFn.Alive() &&
        g_createDreamFn.Alive()) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < g_nextResolve) return;
    g_nextResolve = now + std::chrono::seconds(2);

    if (!g_gmCls.Alive()) {
        g_gmCls.Set(R::FindClass(L"mainGamemode_C"));
        g_offIsSleep = g_offDreamProb = g_offSaveSlot = g_offBed = g_offOrigPawn =
            g_offDreaming = g_offNightmaresOn = g_offSleepCam = g_offSleepingPawn = -1;
        g_wakeupFn.Reset();
        g_sleepFn.Reset();
        g_createDreamFn.Reset();
    }
    void* gmCls = g_gmCls.Raw();
    if (!gmCls) { g_coreResolved = false; return; }
    if (g_offIsSleep < 0) g_offIsSleep = R::FindPropertyOffset(gmCls, L"isSleep");
    if (g_offDreamProb < 0) g_offDreamProb = R::FindPropertyOffset(gmCls, L"dreamProbability");
    if (g_offSaveSlot < 0) g_offSaveSlot = R::FindPropertyOffset(gmCls, L"saveSlot");
    if (g_offBed < 0) g_offBed = R::FindPropertyOffset(gmCls, L"bed");
    if (g_offOrigPawn < 0) g_offOrigPawn = R::FindPropertyOffset(gmCls, L"origPawn");
    if (g_offDreaming < 0) g_offDreaming = R::FindPropertyOffset(gmCls, L"dreaming");
    if (g_offNightmaresOn < 0) g_offNightmaresOn = R::FindPropertyOffset(gmCls, L"nightmaresEnabled");
    if (!g_wakeupFn.Alive()) g_wakeupFn.Set(R::FindFunction(gmCls, L"wakeup"));
    if (!g_sleepFn.Alive()) g_sleepFn.Set(R::FindFunction(gmCls, L"sleep"));
    if (!g_createDreamFn.Alive()) g_createDreamFn.Set(R::FindFunction(gmCls, L"createDream"));

    if (!g_saveSlotCls.Alive()) {
        g_saveSlotCls.Set(R::FindClass(L"saveSlot_C"));
        g_offSleepNeed = -1;
    }
    if (g_saveSlotCls.Alive() && g_offSleepNeed < 0)
        g_offSleepNeed = R::FindPropertyOffset(g_saveSlotCls.Raw(), L"sleep");

    if (!g_gsCdo) g_gsCdo = R::FindClassDefaultObject(P::name::GameplayStaticsClass);
    if (g_gsCdo) {
        void* gsCls = R::ClassOf(g_gsCdo);
        if (gsCls && !g_setDilationFn)
            g_setDilationFn = R::FindFunction(gsCls, L"SetGlobalTimeDilation");
        if (gsCls && !g_getDilationFn)
            g_getDilationFn = R::FindFunction(gsCls, L"GetGlobalTimeDilation");
    }
    if (!g_bedCls.Alive()) g_bedCls.Set(R::FindClass(L"bed_C"));
    if (g_offSleepCam < 0) g_offSleepCam = R::FindPropertyOffset(gmCls, L"sleepCam");
    if (g_offSleepingPawn < 0)
        g_offSleepingPawn = R::FindPropertyOffset(gmCls, L"sleepingPawn");

    const bool core = g_offIsSleep >= 0 && g_offDreamProb >= 0 && g_offBed >= 0 &&
                      g_setDilationFn;
    g_coreResolved = core;
    if (core) {
        UE_LOGI("sleep: resolved (isSleep=0x%X dreamProb=0x%X bed=0x%X origPawn=0x%X saveSlot=0x%X "
                "wakeup=%s dream=%s sleep=%s dilation set/get=%s/%s bedCls=%s)",
                g_offIsSleep, g_offDreamProb, g_offBed, g_offOrigPawn, g_offSaveSlot,
                g_wakeupFn.Alive() ? "yes" : "NO", g_createDreamFn.Alive() ? "yes" : "NO",
                g_sleepFn.Alive() ? "yes" : "NO",
                g_setDilationFn ? "yes" : "NO", g_getDilationFn ? "yes" : "NO",
                g_bedCls.Alive() ? "yes" : "NO");
    }
}

void* SaveSlot() {
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offSaveSlot < 0) return nullptr;
    void* ss = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(gm) + g_offSaveSlot);
    return (ss && R::IsLive(ss)) ? ss : nullptr;
}

}  // namespace

bool EnsureResolved() {
    ResolvePass();
    return g_coreResolved;
}

bool IsSleeping() {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offIsSleep < 0) return false;
    return *(reinterpret_cast<uint8_t*>(gm) + g_offIsSleep) != 0;
}

std::wstring BedClassName() {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offBed < 0) return std::wstring();
    void* bed = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(gm) + g_offBed);
    if (!bed || !R::IsLive(bed)) return std::wstring();
    return R::ClassNameOf(bed);
}

void* OrigPawn() {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offOrigPawn < 0) return nullptr;
    void* pawn = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(gm) + g_offOrigPawn);
    return (pawn && R::IsLive(pawn)) ? pawn : nullptr;
}

bool ReadNightmareChance(float& out) {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offNightmaresOn < 0 || g_offBed < 0) return false;
    if (*(reinterpret_cast<uint8_t*>(gm) + g_offNightmaresOn) == 0) { out = 0.f; return true; }
    out = 0.15f;
    void* bed = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(gm) + g_offBed);
    if (!bed || !R::IsLive(bed)) return true;
    static void* s_bedCls = nullptr;
    static uint32_t s_bedWorld = 0;
    static int32_t s_offBedProb = -1;
    void* cls = R::ClassOf(bed);
    const uint32_t world = world_identity::Generation();
    if (cls != s_bedCls || world != s_bedWorld) {
        s_bedCls = cls;
        s_bedWorld = world;
        s_offBedProb = R::FindPropertyOffset(cls, L"dreamProb");
    }
    if (s_offBedProb >= 0) out = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(bed) + s_offBedProb);
    return true;
}

bool IsDreaming() {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offDreaming < 0) return false;
    return *(reinterpret_cast<uint8_t*>(gm) + g_offDreaming) != 0;
}

bool BeginNightmare(void* customDream) {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    void* wakeFn = g_wakeupFn.Get();
    void* dreamFn = g_createDreamFn.Get();
    if (!gm || !wakeFn || !dreamFn) return false;
    ue_wrap::ParamFrame wake(wakeFn);
    if (!wake.valid() || !ue_wrap::Call(gm, wake)) return false;
    ue_wrap::ParamFrame dream(dreamFn);
    if (!dream.valid() || (customDream && !dream.Set<void*>(L"customDream", customDream)))
        return false;
    return ue_wrap::Call(gm, dream);
}

bool SetDreamProbability(float v) {
    void* gm = world_singleton::Gamemode();
    if (!gm || g_offDreamProb < 0) return false;
    *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(gm) + g_offDreamProb) = v;
    return true;
}

bool CallWakeup() {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    void* fn = g_wakeupFn.Get();
    if (!gm || !fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    return ue_wrap::Call(gm, f);
}

bool SetGlobalTimeDilation(float v) {
    if (!g_gsCdo || !g_setDilationFn) return false;
    void* ctx = ue_wrap::engine::GetWorldContext();
    if (!ctx) return false;
    ue_wrap::ParamFrame f(g_setDilationFn);
    if (!f.valid()) return false;
    f.Set<void*>(L"WorldContextObject", ctx);
    f.Set<float>(L"TimeDilation", v);
    return ue_wrap::Call(g_gsCdo, f);
}

float GetGlobalTimeDilation() {
    if (!g_gsCdo || !g_getDilationFn) return -1.f;
    void* ctx = ue_wrap::engine::GetWorldContext();
    if (!ctx) return -1.f;
    ue_wrap::ParamFrame f(g_getDilationFn);
    if (!f.valid()) return -1.f;
    f.Set<void*>(L"WorldContextObject", ctx);
    if (!ue_wrap::Call(g_gsCdo, f)) return -1.f;
    return f.Get<float>(L"ReturnValue");
}

bool ReadSleepNeed(float& out) {
    void* ss = SaveSlot();
    if (!ss || g_offSleepNeed < 0) return false;
    out = *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(ss) + g_offSleepNeed);
    return true;
}

bool WriteSleepNeed(float v) {
    void* ss = SaveSlot();
    if (!ss || g_offSleepNeed < 0) return false;
    *reinterpret_cast<float*>(reinterpret_cast<uint8_t*>(ss) + g_offSleepNeed) = v;
    return true;
}

namespace {
void* GmActorField(int32_t off) {
    void* gm = world_singleton::Gamemode();
    if (!gm || off < 0) return nullptr;
    void* a = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(gm) + off);
    return (a && R::IsLive(a)) ? a : nullptr;
}
}  // namespace

void* SleepCam() { return GmActorField(g_offSleepCam); }
void* SleepingPawn() { return GmActorField(g_offSleepingPawn); }

bool SetSleepViewTarget(void* target) {
    if (!target) return false;
    void* pawn = SleepingPawn();
    if (!pawn) return false;
    void* pc = ue_wrap::engine::GetController(pawn);
    if (!pc) return false;
    return ue_wrap::engine::SetViewTargetWithBlend(pc, target, 0.25f);
}

namespace {

struct BedPick {
    void* base = nullptr;
    std::vector<void*> classes;
    FVector from{};
    void* best = nullptr;
    float bestD2 = 0.f;
};

void OnBedClass(void* ctx, void* cls, void*) {
    auto* p = static_cast<BedPick*>(ctx);
    if (cls && p->base && R::IsDescendantOfAny(cls, &p->base, 1)) {
        p->classes.push_back(cls);
    }
}

void OnBedInstance(void* ctx, void* obj, int32_t) {
    auto* p = static_cast<BedPick*>(ctx);
    if (!obj || !R::IsLive(obj) || R::NameStartsWith(R::NameOf(obj), L"Default__")) return;
    FVector at{};
    if (!engine::TryGetActorLocation(obj, at)) return;
    const float dx = at.X - p->from.X;
    const float dy = at.Y - p->from.Y;
    const float dz = at.Z - p->from.Z;
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (!p->best || d2 < p->bestD2) {
        p->best = obj;
        p->bestD2 = d2;
    }
}

}  // namespace

void* FindBed() {
    ResolvePass();
    void* bedCls = g_bedCls.Get();
    if (!bedCls) return nullptr;
    const int32_t n = R::NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = R::ObjectAt(i);
        if (!obj || !R::IsLive(obj)) continue;
        void* cls = R::ClassOf(obj);
        if (!cls || !R::IsDescendantOfAny(cls, &bedCls, 1)) continue;
        if (R::NameStartsWith(R::NameOf(obj), L"Default__")) continue;
        return obj;
    }
    return nullptr;
}

void* NearestBed(const FVector& from) {
    ResolvePass();
    BedPick pick;
    pick.base = object_index::ClassByName(L"bed_C");
    if (!pick.base) pick.base = g_bedCls.Get();
    pick.from = from;
    if (!pick.base) return nullptr;
    object_index::ForEachClass(&OnBedClass, &pick);
    for (void* cls : pick.classes) {
        object_index::ForEachInstance(cls, &OnBedInstance, &pick);
    }
    return pick.best;
}

bool CallSleep(void* bed) {
    ResolvePass();
    void* gm = world_singleton::Gamemode();
    void* fn = g_sleepFn.Get();
    if (!gm || !fn || !bed) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (!f.Set<void*>(L"bed", bed)) return false;
    f.Set<bool>(L"dropItem", false);
    f.Set<bool>(L"ignoreRagdoll", true);
    return ue_wrap::Call(gm, f);
}

}  // namespace ue_wrap::sleep
