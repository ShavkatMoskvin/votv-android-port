// ue_wrap/actors/begin_equipment.cpp -- starter-kit equip via getData -> AddEquipment.

#include "ue_wrap/actors/begin_equipment.h"

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/class_resolve.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/world/world_singleton.h"

#include <cstdint>
#include <cstring>

namespace ue_wrap::begin_equipment {

namespace R = ue_wrap::reflection;

namespace {

int GiveFromClassRaw(void* cls, void* gm, void* getDataFn, void* addFn, void* destroyFn) {
    void* prop = ue_wrap::engine::SpawnActor(cls, FVector{0.f, 0.f, 0.f});
    if (!prop) return 0;
    alignas(16) uint8_t data[0x100] = {};
    const bool got = R::CallFunction(prop, getDataFn, data);
    int added = 0;
    if (got) {
        alignas(16) uint8_t frame[0x108] = {};
        std::memcpy(frame, data, sizeof(data));
        if (R::CallFunction(gm, addFn, frame)) added = (frame[0x100] != 0) ? 1 : 0;
    }
    if (destroyFn) R::CallFunction(prop, destroyFn, nullptr);
    return got ? added : 0;
}

}  // namespace

bool GiveFromClass(const std::wstring& className) {
    void* cls = ue_wrap::class_resolve::ResolveClass(
                    className.c_str(), ue_wrap::prop::PropFamily(),
                    ue_wrap::class_resolve::Load::Immediate).cls;
    void* gm = world_singleton::Gamemode();
    void* gmCls = gm ? R::ClassOf(gm) : nullptr;
    void* addFn = gmCls ? R::FindFunction(gmCls, L"AddEquipment") : nullptr;
    void* getDataFn = cls ? R::FindDispatchFunctionCached(cls, L"getData") : nullptr;
    if (!cls || !gm || !addFn || !getDataFn) {
        UE_LOGW("begin_equipment: '%ls' -- cls=%p gm=%p AddEquipment=%p getData=%p (cannot equip)",
                className.c_str(), cls, gm, addFn, getDataFn);
        return false;
    }
    void* destroyFn = R::FindDispatchFunctionCached(cls, L"K2_DestroyActor");
    const int r = GiveFromClassRaw(cls, gm, getDataFn, addFn, destroyFn);
    UE_LOGI("begin_equipment: equip '%ls' via getData->AddEquipment -> %s",
            className.c_str(), r > 0 ? "true" : "false");
    return r > 0;
}

}  // namespace ue_wrap::begin_equipment
