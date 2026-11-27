// ue_wrap/engine/engine_hurt_flash.cpp -- Android port using reflected/cached component offsets.

#include "ue_wrap/engine/engine_hurt_flash.h"

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/ue_android_offsets.h"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace ue_wrap::engine {
namespace {

namespace P = profile;
namespace R = reflection;

ue_wrap::CachedObjRef g_hurtMat;
void* g_getNumMatFn = nullptr;
void* g_getMatFn = nullptr;
void* g_setMatFn = nullptr;
int32_t g_charMeshOff = -2;

void* ResolveHurtMat() {
    if (g_hurtMat.Alive()) return g_hurtMat.Raw();
    g_hurtMat.Set(ResolveMaterialByName(P::name::PlayerHurtFlashMaterialName));
    return g_hurtMat.Raw();
}

void ResolveMatFns() {
    if (g_getNumMatFn && g_getMatFn && g_setMatFn) return;
    void* c = R::FindClass(L"PrimitiveComponent");
    if (!c) return;
    if (!g_getNumMatFn) g_getNumMatFn = R::FindFunction(c, L"GetNumMaterials");
    if (!g_getMatFn)    g_getMatFn    = R::FindFunction(c, L"GetMaterial");
    if (!g_setMatFn)    g_setMatFn    = R::FindFunction(c, L"SetMaterial");
}

bool IsRuntimeMaterial(void* m) {
    static void* sMid = nullptr;
    if (!sMid) sMid = R::FindClass(L"MaterialInstanceDynamic");
    void* cls = m ? R::ClassOf(m) : nullptr;
    return sMid && cls && R::IsDescendantOfAny(cls, &sMid, 1);
}

void SwapComponentMaterials(void* comp, void* mat, std::vector<SavedMaterial>& saved) {
    if (!comp || !R::IsLive(comp) || !mat) return;
    ResolveMatFns();
    if (!g_getNumMatFn || !g_getMatFn || !g_setMatFn) return;
    int32_t num = 0;
    { ParamFrame f(g_getNumMatFn); if (Call(comp, f)) num = f.Get<int32_t>(L"ReturnValue"); }
    for (int32_t i = 0; i < num && i < 16; ++i) {
        void* orig = nullptr;
        { ParamFrame f(g_getMatFn); f.Set<int32_t>(L"ElementIndex", i); if (Call(comp, f)) orig = f.Get<void*>(L"ReturnValue"); }
        SavedMaterial sm;
        sm.component.Set(comp);
        sm.index = i;
        sm.original.Set(orig);
        if (IsRuntimeMaterial(orig) &&
            std::none_of(saved.begin(), saved.end(), [orig](const SavedMaterial& e) { return e.pin.Raw() == orig; }))
            sm.pin.Pin(orig);
        saved.push_back(std::move(sm));
        { ParamFrame f(g_setMatFn); f.Set<int32_t>(L"ElementIndex", i); f.Set<void*>(L"Material", mat); Call(comp, f); }
    }
}

void* PuppetVisibleMesh(void* puppet, int32_t off) {
    if (!puppet || off < 0 || !R::IsLive(puppet)) return nullptr;
    void* c = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(puppet) + off);
    return (c && R::IsLive(c)) ? c : nullptr;
}

int32_t CharacterMeshOff(void* puppet) {
    if (g_charMeshOff == -2) {
        void* cls = puppet ? R::ClassOf(puppet) : nullptr;
        if (cls) g_charMeshOff = R::FindPropertyOffset(cls, L"Mesh");
    }
    return g_charMeshOff;
}

}  // namespace

void* ResolveMaterialByName(const wchar_t* name) {
    if (!name) return nullptr;
    void* m = R::FindObject(name, P::name::MaterialInstanceConstantClassName);
    if (m && R::IsLive(m)) return m;
    m = R::FindObject(name, L"Material");
    if (m && R::IsLive(m)) return m;
    m = R::FindObject(name, nullptr);
    return (m && R::IsLive(m)) ? m : nullptr;
}

bool ApplyHurtFlashMaterial(void* puppet, std::vector<SavedMaterial>& saved) {
    if (!saved.empty()) return false;
    void* hurtMat = ResolveHurtMat();
    if (!hurtMat || !puppet || !R::IsLive(puppet)) return false;
    const int32_t charOff = CharacterMeshOff(puppet);
    const int32_t visOff = ue_wrap::android_off::Off_MainPlayer_mesh_playerVisible(R::ClassOf(puppet));
    SwapComponentMaterials(PuppetVisibleMesh(puppet, charOff), hurtMat, saved);
    SwapComponentMaterials(PuppetVisibleMesh(puppet, visOff), hurtMat, saved);
    return !saved.empty();
}

void* PuppetBodyMaterial(void* puppet, bool playerVisible, int32_t slot) {
    if (!puppet || !R::IsLive(puppet)) return nullptr;
    const int32_t off = playerVisible
                            ? ue_wrap::android_off::Off_MainPlayer_mesh_playerVisible(R::ClassOf(puppet))
                            : CharacterMeshOff(puppet);
    void* comp = PuppetVisibleMesh(puppet, off);
    ResolveMatFns();
    if (!comp || !g_getMatFn) return nullptr;
    ParamFrame f(g_getMatFn);
    f.Set<int32_t>(L"ElementIndex", slot);
    if (!Call(comp, f)) return nullptr;
    void* m = f.Get<void*>(L"ReturnValue");
    return (m && R::IsLive(m)) ? m : nullptr;
}

bool RestoreHurtFlashMaterial(void* /*puppet*/, std::vector<SavedMaterial>& saved) {
    ResolveMatFns();
    if (g_setMatFn) {
        for (const auto& s : saved) {
            void* comp = s.component.Get();
            if (!comp) continue;
            void* orig = s.original.Get();
            ParamFrame f(g_setMatFn);
            f.Set<int32_t>(L"ElementIndex", s.index);
            f.Set<void*>(L"Material", orig);
            Call(comp, f);
        }
    }
    saved.clear();
    return true;
}

void WarmupHurtFlashCache() {
    ResolveHurtMat();
    ResolveMatFns();
}

}  // namespace ue_wrap::engine
