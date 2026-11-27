// ue_wrap/actors/prop_flags.cpp -- see ue_wrap/actors/prop_flags.h.

#include "ue_wrap/actors/prop_flags.h"

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/reflection.h"

#include <cstddef>
#include <cstdint>

namespace ue_wrap::prop {
namespace {

namespace R = reflection;

struct FlagLayout {
    ue_wrap::CachedObjRef cls;
    bool    resolved = false;
    int32_t staticOff = -1; uint8_t staticMask = 0;
    int32_t frozenOff = -1; uint8_t frozenMask = 0;
    int32_t sleepOff  = -1; uint8_t sleepMask  = 0;
    int32_t rmWOOOff  = -1; uint8_t rmWOMask   = 0;
    int32_t propDataOff = -1;
    int32_t heavyInDataOff = -1;
    uint8_t heavyInDataMask = 0;
};
FlagLayout g_fl;

void EnsureFlagLayout() {
    if (g_fl.resolved && g_fl.cls.Alive()) return;
    void* c = R::FindClass(L"prop_C");
    if (!c) return;
    g_fl = FlagLayout{};
    g_fl.cls.Set(c);
    g_fl.resolved = true;
    R::FindBoolProperty(c, L"Static", g_fl.staticOff, g_fl.staticMask);
    R::FindBoolProperty(c, L"frozen", g_fl.frozenOff, g_fl.frozenMask);
    R::FindBoolProperty(c, L"sleep", g_fl.sleepOff, g_fl.sleepMask);
    R::FindBoolProperty(c, L"removeWOrespawn", g_fl.rmWOOOff, g_fl.rmWOMask);
    g_fl.propDataOff = R::FindPropertyOffset(c, L"propData");
    if (void* st = R::PropertyInnerStruct(c, L"propData")) {
        const int32_t p = R::FindPropertyOffsetByPrefix(st, L"heavy_");
        if (p >= 0) {
            g_fl.heavyInDataOff = p;
            g_fl.heavyInDataMask = 1;
        }
    }
}

bool ReadBit(void* prop, int32_t off, uint8_t mask) {
    if (!prop || off < 0 || mask == 0) return false;
    return (*(reinterpret_cast<const uint8_t*>(prop) + off) & mask) != 0;
}

void WriteBit(void* prop, int32_t off, uint8_t mask, bool on) {
    if (!prop || off < 0 || mask == 0) return;
    uint8_t* p = reinterpret_cast<uint8_t*>(prop) + off;
    if (on) *p |= mask; else *p &= static_cast<uint8_t>(~mask);
}

}  // namespace

bool IsHeavy(void* prop) {
    if (!prop || !R::IsLive(prop)) return false;
    EnsureFlagLayout();
    if (g_fl.propDataOff < 0 || g_fl.heavyInDataOff < 0) return false;
    return *(reinterpret_cast<const uint8_t*>(prop) + g_fl.propDataOff + g_fl.heavyInDataOff) != 0;
}

bool IsStatic(void* prop) {
    if (!prop || !R::IsLive(prop)) return false;
    EnsureFlagLayout();
    return ReadBit(prop, g_fl.staticOff, g_fl.staticMask);
}

bool IsFrozen(void* prop) {
    if (!prop || !R::IsLive(prop)) return false;
    EnsureFlagLayout();
    return ReadBit(prop, g_fl.frozenOff, g_fl.frozenMask);
}

void WriteStatic(void* prop, bool on) {
    if (!prop || !R::IsLive(prop)) return;
    EnsureFlagLayout();
    WriteBit(prop, g_fl.staticOff, g_fl.staticMask, on);
}

void WriteFrozen(void* prop, bool on) {
    if (!prop || !R::IsLive(prop)) return;
    EnsureFlagLayout();
    WriteBit(prop, g_fl.frozenOff, g_fl.frozenMask, on);
}

bool CallAwakeUnfreeze(void* prop) {
    if (!prop || !R::IsLive(prop)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(prop), L"awakeUnfreeze");
    if (!fn) return false;
    ParamFrame f(fn);
    return f.valid() && Call(prop, f);
}

bool IsSleeping(void* prop) {
    if (!prop || !R::IsLive(prop)) return false;
    EnsureFlagLayout();
    return ReadBit(prop, g_fl.sleepOff, g_fl.sleepMask);
}

bool ReadRemoveWOrespawn(void* prop) {
    if (!prop || !R::IsLive(prop)) return false;
    EnsureFlagLayout();
    return ReadBit(prop, g_fl.rmWOOOff, g_fl.rmWOMask);
}

bool CallSetPropProps(void* prop, bool isStatic, bool frozen, bool active, bool sleeping) {
    if (!prop || !R::IsLive(prop)) return false;
    void* fn = R::FindDispatchFunctionCached(R::ClassOf(prop), L"setPropProps");
    if (!fn) return false;
    ParamFrame f(fn);
    return f.valid() && f.Set<bool>(L"static", isStatic) && f.Set<bool>(L"frozen", frozen) &&
           f.Set<bool>(L"active", active) && f.Set<bool>(L"sleeping", sleeping) && Call(prop, f);
}

}  // namespace ue_wrap::prop
