// ue_wrap/actors/prop_keys.cpp -- the keys of the keyed interactables: a prop's is a direct field, a trash
// pile's is the actor_save key field, and a chip pile's or clump's comes from the GetKey blueprint function
// through ProcessEvent, cached per class. See ue_wrap/actors/prop.h.

#include "ue_wrap/actors/prop.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/object_index.h"  // ClassByName, the trash base in one lookup
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace ue_wrap::prop {
namespace {

namespace P = profile;
namespace R = reflection;

template <typename T>
inline T ReadField(void* base, size_t off) {
    T out{};
    std::memcpy(&out, reinterpret_cast<const uint8_t*>(base) + off, sizeof(T));
    return out;
}

std::atomic<void*> g_actorSaveCls{nullptr};
std::atomic<int32_t> g_actorSaveKeyOff{-2};
std::atomic<void*> g_propKeyCls{nullptr};
std::atomic<int32_t> g_propKeyOff{-1};

inline void* ActorSaveCls() {
    void* c = g_actorSaveCls.load(std::memory_order_acquire);
    if (!c) {
        c = R::FindClass(L"actor_save_C");
        if (c) g_actorSaveCls.store(c, std::memory_order_release);
    }
    return c;
}

inline int32_t ActorSaveKeyOff() {
    int32_t off = g_actorSaveKeyOff.load(std::memory_order_acquire);
    if (off >= 0) return off;
    void* c = ActorSaveCls();
    if (!c) return -1;
    off = R::FindPropertyOffset(c, L"key");
    if (off >= 0) g_actorSaveKeyOff.store(off, std::memory_order_release);
    return off;
}

inline int32_t PropKeyOff() {
    void* c = object_index::ClassByName(P::name::PropClass);
    if (!c) c = R::FindClass(P::name::PropClass);
    if (!c) return -1;
    if (g_propKeyCls.load(std::memory_order_acquire) != c) {
        const int32_t off = R::FindPropertyOffset(c, L"Key");
        g_propKeyOff.store(off, std::memory_order_release);
        g_propKeyCls.store(c, std::memory_order_release);
        return off;
    }
    return g_propKeyOff.load(std::memory_order_acquire);
}

// The per-class GetKey cache, under a mutex: observers on a parallel-anim worker would race the
// game thread, and lookups are per spawn or destroy.
std::mutex g_getKeyFnMutex;
std::unordered_map<void*, void*> g_getKeyFnByClass;  // UClass* -> UFunction*

void* ResolveGetKeyFn(void* cls) {
    if (!cls) return nullptr;
    std::lock_guard<std::mutex> lk(g_getKeyFnMutex);
    auto it = g_getKeyFnByClass.find(cls);
    if (it != g_getKeyFnByClass.end()) return it->second;
    void* fn = R::FindFunction(cls, L"GetKey");
    g_getKeyFnByClass[cls] = fn;  // cache even null so we don't re-walk
    return fn;
}

R::FName CallGetKeyUFunction(void* obj) {
    void* cls = R::ClassOf(obj);
    void* fn = ResolveGetKeyFn(cls);
    if (!fn) return R::FName{0, 0};
    ue_wrap::ParamFrame f(fn);
    if (!ue_wrap::Call(obj, f)) return R::FName{0, 0};
    return f.Get<R::FName>(L"Key");
}
}  // namespace

R::FName GetInteractableKey(void* obj) {
    if (!obj || !R::IsLive(obj)) return R::FName{0, 0};
    if (IsDescendantOfProp(obj)) {
        const int32_t off = PropKeyOff();
        return off >= 0 ? ReadField<R::FName>(obj, static_cast<size_t>(off)) : R::FName{0, 0};
    }
    // The trash pile: a direct field.
    void* cls = R::ClassOf(obj);
    if (WalksToBase(cls, TrashBitsPileClass())) {
        const int32_t off = ActorSaveKeyOff();
        return off >= 0 ? ReadField<R::FName>(obj, static_cast<size_t>(off)) : R::FName{0, 0};
    }
    // The chip pile and the clump: the blueprint function.
    if (WalksToBase(cls, GarbageClumpClass()) || WalksToBase(cls, ChipPileClass())) {
        return CallGetKeyUFunction(obj);
    }
    return R::FName{0, 0};
}

std::wstring GetActorSaveKeyString(void* obj) {
    if (!obj || !R::IsLive(obj)) return {};
    void* base = ActorSaveCls();
    const int32_t off = ActorSaveKeyOff();
    if (!base || off < 0) return {};
    if (!WalksToBase(R::ClassOf(obj), base)) return {};
    return R::ToString(ReadField<R::FName>(obj, static_cast<size_t>(off)));
}

std::wstring GetInteractableKeyString(void* obj) {
    if (!obj) return {};
    const R::FName key = GetInteractableKey(obj);
    return R::ToString(key);
}

KeyField KeyFieldOf(void* cls) {
    if (!cls) return KeyField::None;
    void* prop = object_index::ClassByName(P::name::PropClass);
    if (prop && WalksToBase(cls, prop)) return KeyField::Prop;
    void* bits = object_index::ClassByName(L"trashBitsPile_C");
    return (bits && WalksToBase(cls, bits)) ? KeyField::ActorSave : KeyField::None;
}

R::FName ReadKeyField(void* obj, KeyField where) {
    if (!obj) return R::FName{0, 0};
    switch (where) {
        case KeyField::Prop: {
            const int32_t off = PropKeyOff();
            return off >= 0 ? ReadField<R::FName>(obj, static_cast<size_t>(off)) : R::FName{0, 0};
        }
        case KeyField::ActorSave: {
            const int32_t off = ActorSaveKeyOff();
            return off >= 0 ? ReadField<R::FName>(obj, static_cast<size_t>(off)) : R::FName{0, 0};
        }
        default: return R::FName{0, 0};
    }
}

R::FName GetKey(void* prop) {
    if (!prop || !R::IsLive(prop)) return R::FName{0, 0};
    const int32_t off = PropKeyOff();
    return off >= 0 ? ReadField<R::FName>(prop, static_cast<size_t>(off)) : R::FName{0, 0};
}

std::wstring GetKeyString(void* prop) {
    if (!prop) return {};
    const R::FName key = GetKey(prop);
    return R::ToString(key);
}

}  // namespace ue_wrap::prop
