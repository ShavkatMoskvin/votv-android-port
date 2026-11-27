// ue_wrap/world/directionalwind.cpp -- see ue_wrap/world/directionalwind.h.

#include "ue_wrap/world/directionalwind.h"

#include "ue_wrap/core/reflection.h"
#include "ue_wrap/world/world_singleton.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/ue_android_offsets.h"

#include <cstdint>

namespace ue_wrap::directionalwind {
namespace {

namespace P = ue_wrap::profile;
namespace R = ue_wrap::reflection;

void* Resolve() { return world_singleton::Find(P::name::DirectionalWindClass); }

struct WindOffsets {
    void*   cls = nullptr;
    int32_t speedBg = -1;
    int32_t strengthBg = -1;
    int32_t speedRain = -1;
    int32_t strengthRain = -1;
    int32_t target = -1;
    bool    ok = false;
};
WindOffsets g_off;

bool EnsureOffsets(void* w) {
    void* cls = w ? R::ClassOf(w) : nullptr;
    if (!cls) return false;
    if (g_off.cls == cls) return g_off.ok;
    g_off = WindOffsets{};
    g_off.cls          = cls;
    g_off.speedBg      = R::FindPropertyOffset(cls, L"windSpeed_background");
    g_off.strengthBg   = R::FindPropertyOffset(cls, L"windStrength_background");
    g_off.speedRain    = R::FindPropertyOffset(cls, L"windSpeed_rain");
    g_off.strengthRain = R::FindPropertyOffset(cls, L"windStrength_rain");
    g_off.target       = R::FindPropertyOffset(cls, L"windTarget");
    g_off.ok = g_off.speedBg >= 0 && g_off.strengthBg >= 0 && g_off.speedRain >= 0 && g_off.strengthRain >= 0;
    return g_off.ok;
}

uint8_t* WindTargetComp(void* wind) {
    if (g_off.target < 0) return nullptr;
    void* tgt = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(wind) + g_off.target);
    return (tgt && R::IsLive(tgt)) ? static_cast<uint8_t*>(tgt) : nullptr;
}

}  // namespace

bool Read(WindState& out) {
    void* w = Resolve();
    if (!w || !R::IsLive(w) || !EnsureOffsets(w)) return false;
    const uint8_t* b = reinterpret_cast<const uint8_t*>(w);
    out.speedBg      = *reinterpret_cast<const float*>(b + g_off.speedBg);
    out.strengthBg   = *reinterpret_cast<const float*>(b + g_off.strengthBg);
    out.speedRain    = *reinterpret_cast<const float*>(b + g_off.speedRain);
    out.strengthRain = *reinterpret_cast<const float*>(b + g_off.strengthRain);
    return true;
}

bool Write(const WindState& in) {
    void* w = Resolve();
    if (!w || !R::IsLive(w) || !EnsureOffsets(w)) return false;
    uint8_t* b = reinterpret_cast<uint8_t*>(w);
    *reinterpret_cast<float*>(b + g_off.speedBg)      = in.speedBg;
    *reinterpret_cast<float*>(b + g_off.strengthBg)   = in.strengthBg;
    *reinterpret_cast<float*>(b + g_off.speedRain)    = in.speedRain;
    *reinterpret_cast<float*>(b + g_off.strengthRain) = in.strengthRain;
    return true;
}

bool ReadTarget(FVector& out) {
    void* w = Resolve();
    if (!w || !R::IsLive(w)) return false;
    EnsureOffsets(w);
    void* tgt = WindTargetComp(w);
    if (!tgt) return false;
    return ue_wrap::android_off::SceneRelativeLocation(tgt, out.X, out.Y, out.Z);
}

bool WriteTarget(const FVector& in) {
    void* w = Resolve();
    if (!w || !R::IsLive(w)) return false;
    EnsureOffsets(w);
    void* tgt = WindTargetComp(w);
    if (!tgt) return false;
    static int32_t s_relLocOff = -2;
    if (s_relLocOff == -2) {
        void* sc = R::FindClass(P::name::SceneComponentClass);
        s_relLocOff = sc ? R::FindPropertyOffset(sc, L"RelativeLocation") : -1;
    }
    if (s_relLocOff < 0) return false;
    *reinterpret_cast<FVector*>(static_cast<uint8_t*>(tgt) + s_relLocOff) = in;
    return true;
}

}  // namespace ue_wrap::directionalwind
