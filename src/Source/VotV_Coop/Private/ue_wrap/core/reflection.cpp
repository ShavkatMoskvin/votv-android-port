// ue_wrap/core/reflection.cpp -- UE4.27 reflection substrate over GUObjectArray / FName / FMemory.

#include "ue_wrap/core/reflection.h"

#include "CoreMinimal.h"
#include "CoreUObject.h"
#include "GameFramework/Actor.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/types.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/core/ue_symbol_resolver.h"
#include "ue_wrap/core/uobject_listeners.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <string>
#include <vector>

namespace ue_wrap::reflection {
namespace {

constexpr uintptr_t kMinPlausiblePtr = 0x10000ull;

std::atomic<uintptr_t> g_processEventAddr{0};
std::atomic<bool> g_resolved{false};

inline const ::UObjectBase* AsBase(const void* p) {
    return reinterpret_cast<const ::UObjectBase*>(p);
}

inline ::UObjectBase* AsBaseMut(void* p) {
    return reinterpret_cast<::UObjectBase*>(p);
}

inline const FName& EmptyFName() {
    static const FName kEmpty{0, 0};
    return kEmpty;
}

inline ::FName ToUeFName(const FName& n) {
    ::FName out;
    static_assert(sizeof(::FName) == sizeof(FName), "UE4 FName size mismatch");
    std::memcpy(&out, &n, sizeof(out));
    return out;
}

// Render `name` into a caller stack buffer without heap allocation in the common case.
const ue_wrap::reflection::UeChar* RenderNameFast(
    const FName& name, TCHAR (&stackBuf)[256], ::FString& heapFallback, size_t& outLen) {
    const ::FName ueName = ToUeFName(name);
    const uint32 len = ueName.ToString(stackBuf, UE_ARRAY_COUNT(stackBuf));
    if (len < UE_ARRAY_COUNT(stackBuf) - 1) {
        outLen = static_cast<size_t>(len);
        return reinterpret_cast<const ue_wrap::reflection::UeChar*>(stackBuf);
    }
    heapFallback = ueName.ToString();
    outLen = static_cast<size_t>(heapFallback.Len());
    return reinterpret_cast<const ue_wrap::reflection::UeChar*>(*heapFallback);
}

bool ClassNameEquals(void* cls, const wchar_t* expected) {
    return cls && NameEquals(NameOf(cls), expected);
}

struct CachedClassEntry {
    const wchar_t* key = nullptr;  // string literal or copy via std::wstring
    std::wstring ownedKey;
    void* cls = nullptr;
    int32_t idx = -1;
    int32_t serial = 0;
};

std::vector<CachedClassEntry>& ClassCache() {
    static std::vector<CachedClassEntry> s_cache;
    return s_cache;
}

struct DispatchCacheKey {
    void* cls = nullptr;
    std::wstring funcName;
};

struct DispatchCacheEntry {
    void* cls = nullptr;
    int32_t clsIdx = -1;
    int32_t clsSerial = 0;
    std::wstring funcName;
    void* fn = nullptr;
    int32_t fnIdx = -1;
    int32_t fnSerial = 0;
    bool isMiss = false;
};

std::mutex g_classCacheMu;

std::vector<DispatchCacheEntry>& DispatchCache() {
    static std::vector<DispatchCacheEntry> s_cache;
    return s_cache;
}

}  // namespace

bool Resolve() {
    static_assert(sizeof(::FTransform) == sizeof(ue_wrap::FTransform),
                  "ue_wrap::FTransform size mismatch against UE4 ::FTransform");
    static_assert(alignof(::FTransform) == alignof(ue_wrap::FTransform),
                  "ue_wrap::FTransform align mismatch against UE4 ::FTransform");
#if defined(__ANDROID__)
    static_assert(!ENABLE_VECTORIZED_TRANSFORM,
                  "Android UE4 build unexpectedly enabled ENABLE_VECTORIZED_TRANSFORM");
#endif
    {
        const ::FTransform ueIdent = ::FTransform::Identity;
        const auto* rawScale = reinterpret_cast<const float*>(
            reinterpret_cast<const uint8_t*>(&ueIdent) + ue_wrap::kFTransformScaleOffset);
        if (rawScale[0] != 1.f || rawScale[1] != 1.f || rawScale[2] != 1.f) {
            UE_LOGE("reflection: FTransform Scale3D offset mismatch at +0x%zX (got %.3f, %.3f, %.3f)",
                    ue_wrap::kFTransformScaleOffset, rawScale[0], rawScale[1], rawScale[2]);
            return false;
        }
    }
    if (g_resolved.load(std::memory_order_acquire) && g_processEventAddr.load(std::memory_order_relaxed) != 0) {
        return true;
    }
    uintptr_t pe = g_processEventAddr.load(std::memory_order_relaxed);
    if (pe == 0) {
        pe = ue_wrap::bridge::ResolveEngineSymbol(
            "_ZN7UObject12ProcessEventEP9UFunctionPv",
            reinterpret_cast<void*>(&::UObject::StaticClass));
        if (pe != 0) {
            g_processEventAddr.store(pe, std::memory_order_release);
        }
    }
    const bool ok = (pe != 0);
    if (ok) {
        g_resolved.store(true, std::memory_order_release);
    } else {
        UE_LOGE("reflection: failed to resolve _ZN7UObject12ProcessEventEP9UFunctionPv via dlsym");
    }
    return ok;
}

bool IsResolved() {
    return g_resolved.load(std::memory_order_acquire);
}

uintptr_t ProcessEventAddr() {
    uintptr_t pe = g_processEventAddr.load(std::memory_order_acquire);
    if (pe == 0) {
        Resolve();
        pe = g_processEventAddr.load(std::memory_order_acquire);
    }
    return pe;
}

uintptr_t ObjectArrayAddress() {
    return reinterpret_cast<uintptr_t>(&::GUObjectArray);
}

int32_t NumObjects() {
    return ::GUObjectArray.GetObjectArrayNum();
}

void* ObjectAt(int32_t index) {
    if (index < 0 || index >= NumObjects()) return nullptr;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(index);
    return item ? static_cast<void*>(item->Object) : nullptr;
}

bool IsLive(void* obj) {
    if (reinterpret_cast<uintptr_t>(obj) < kMinPlausiblePtr) return false;
    const int32_t idx = AsBase(obj)->GetUniqueID();
    return IsLiveByIndex(obj, idx);
}

bool IsLiveByIndex(void* obj, int32_t internalIdx) {
    if (reinterpret_cast<uintptr_t>(obj) < kMinPlausiblePtr) return false;
    if (internalIdx < 0 || internalIdx >= NumObjects()) return false;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(internalIdx);
    if (!item || item->Object != obj) return false;
    return (static_cast<int32_t>(item->Flags) & slot_flags::Dying) == 0;
}

int32_t SlotSerial(int32_t internalIdx) {
    if (internalIdx < 0 || internalIdx >= NumObjects()) return 0;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(internalIdx);
    return item ? item->GetSerialNumber() : 0;
}

int32_t AllocateSlotSerial(int32_t internalIdx) {
    if (internalIdx < 0 || internalIdx >= NumObjects()) return 0;
    return ::GUObjectArray.AllocateSerialNumber(internalIdx);
}

int32_t SlotFlags(int32_t internalIdx) {
    if (internalIdx < 0 || internalIdx >= NumObjects()) return 0;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(internalIdx);
    return item ? static_cast<int32_t>(item->Flags) : 0;
}

int32_t InternalIndexOf(void* obj) {
    if (reinterpret_cast<uintptr_t>(obj) < kMinPlausiblePtr) return -1;
    return static_cast<int32_t>(AsBase(obj)->GetUniqueID());
}

void* ResolveWeakObject(int32_t internalIdx, int32_t serial) {
    if (internalIdx < 0 || serial == 0 || internalIdx >= NumObjects()) return nullptr;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(internalIdx);
    if (!item || !item->Object) return nullptr;
    if (item->GetSerialNumber() != serial) return nullptr;
    if ((static_cast<int32_t>(item->Flags) & slot_flags::Dying) != 0) return nullptr;
    return static_cast<void*>(item->Object);
}

int32_t InternalFlagsOf(void* obj) {
    if (reinterpret_cast<uintptr_t>(obj) < kMinPlausiblePtr) return 0;
    return SlotFlags(InternalIndexOf(obj));
}

bool AddToRoot(void* obj) {
    const int32_t idx = InternalIndexOf(obj);
    if (idx < 0 || idx >= NumObjects()) return false;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(idx);
    if (!item || item->Object != obj) return false;
    item->SetFlags(::EInternalObjectFlags::RootSet);
    return true;
}

bool RemoveFromRoot(void* obj) {
    const int32_t idx = InternalIndexOf(obj);
    if (idx < 0 || idx >= NumObjects()) return false;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(idx);
    if (!item || item->Object != obj) return false;
    item->ClearFlags(::EInternalObjectFlags::RootSet);
    return true;
}

bool MarkPendingKill(void* obj) {
    const int32_t idx = InternalIndexOf(obj);
    if (idx < 0 || idx >= NumObjects()) return false;
    ::FUObjectItem* item = ::GUObjectArray.IndexToObject(idx);
    if (!item || item->Object != obj) return false;
    if (item->IsRootSet()) return false;
    ::UObject* uobj = static_cast<::UObject*>(obj);
    if (uobj->IsA(::UClass::StaticClass())) return false;
    uobj->MarkPendingKill();
    return true;
}

const FName& NameOf(void* uobject) {
    if (reinterpret_cast<uintptr_t>(uobject) < kMinPlausiblePtr) return EmptyFName();
    // UObjectBase layout on 64-bit UE4.27 (non-case-preserving FName):
    //   +0x00 vptr (8), +0x08 ObjectFlags (4), +0x0C InternalIndex (4),
    //   +0x10 ClassPrivate (8), +0x18 NamePrivate (8), +0x20 OuterPrivate (8).
    // Validated in RunHealthCheck() against UObjectBase::GetFName().
    constexpr size_t kNamePrivateOffset = sizeof(void*) + 8 + sizeof(void*);
    return *reinterpret_cast<const FName*>(
        reinterpret_cast<const uint8_t*>(uobject) + kNamePrivateOffset);
}

void* ClassOf(void* uobject) {
    if (reinterpret_cast<uintptr_t>(uobject) < kMinPlausiblePtr) return nullptr;
    return static_cast<void*>(AsBase(uobject)->GetClass());
}

void* OuterOf(void* uobject) {
    if (reinterpret_cast<uintptr_t>(uobject) < kMinPlausiblePtr) return nullptr;
    return static_cast<void*>(AsBase(uobject)->GetOuter());
}

uint32_t ObjectFlagsOf(void* uobject) {
    if (reinterpret_cast<uintptr_t>(uobject) < kMinPlausiblePtr) return 0;
    return static_cast<uint32_t>(AsBase(uobject)->GetFlags());
}

bool IsClassObject(void* obj) {
    if (reinterpret_cast<uintptr_t>(obj) < kMinPlausiblePtr) return false;
    ::UClass* cls = AsBase(obj)->GetClass();
    return cls && cls->HasAnyCastFlag(::CASTCLASS_UClass);
}

void* FindObject(const wchar_t* name, const wchar_t* className) {
    if (!name) return nullptr;
    const int32_t n = NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = ObjectAt(i);
        if (!obj) continue;
        if (!NameEquals(NameOf(obj), name)) continue;
        if (className && !ClassNameEquals(ClassOf(obj), className)) continue;
        return obj;
    }
    return nullptr;
}

void* FindClass(const wchar_t* className) {
    if (!className) return nullptr;
    {
        std::lock_guard<std::mutex> lk(g_classCacheMu);
        auto& cache = ClassCache();
        for (auto& e : cache) {
            if (ue_wrap::bridge::WideCaseCmp(e.ownedKey.c_str(), className) == 0) {
                if (IsLiveByIndex(e.cls, e.idx) && SlotSerial(e.idx) == e.serial &&
                    NameEquals(NameOf(e.cls), className)) {
                    return e.cls;
                }
                e.cls = nullptr;
                e.idx = -1;
                e.serial = 0;
                break;
            }
        }
    }

    if (ue_wrap::game_thread::IsGameThread() && ue_wrap::object_index::IsSeeded()) {
        if (void* oiCls = ue_wrap::object_index::ClassByName(className)) {
            const int32_t oiIdx = InternalIndexOf(oiCls);
            const int32_t oiSerial = AllocateSlotSerial(oiIdx);
            {
                std::lock_guard<std::mutex> lk(g_classCacheMu);
                auto& cache = ClassCache();
                bool updated = false;
                for (auto& e : cache) {
                    if (ue_wrap::bridge::WideCaseCmp(e.ownedKey.c_str(), className) == 0) {
                        e.cls = oiCls;
                        e.idx = oiIdx;
                        e.serial = oiSerial;
                        updated = true;
                        break;
                    }
                }
                if (!updated) {
                    CachedClassEntry ne;
                    ne.ownedKey = className;
                    ne.cls = oiCls;
                    ne.idx = oiIdx;
                    ne.serial = oiSerial;
                    cache.push_back(std::move(ne));
                }
            }
            return oiCls;
        }
        if (ue_wrap::object_index::Backlog() == 0 && !ue_wrap::uobject_listeners::HasPending()) {
            return nullptr;
        }
    }

    const int32_t n = NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = ObjectAt(i);
        if (!obj) continue;
        if (!NameEquals(NameOf(obj), className)) continue;
        const std::wstring metaName = ClassNameOf(obj);
        if (!ue_wrap::bridge::WideCaseEndsWith(metaName, L"Class")) {
            continue;
        }
        if (SlotFlags(i) & slot_flags::NotYetReadable) continue;
        const int32_t serial = AllocateSlotSerial(i);
        {
            std::lock_guard<std::mutex> lk(g_classCacheMu);
            auto& cache = ClassCache();
            bool updated = false;
            for (auto& e : cache) {
                if (ue_wrap::bridge::WideCaseCmp(e.ownedKey.c_str(), className) == 0) {
                    e.cls = obj;
                    e.idx = i;
                    e.serial = serial;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                CachedClassEntry ne;
                ne.ownedKey = className;
                ne.cls = obj;
                ne.idx = i;
                ne.serial = serial;
                cache.push_back(std::move(ne));
            }
        }
        return obj;
    }
    return nullptr;
}

void* FindFunction(void* owningClass, const wchar_t* funcName) {
    if (!owningClass || !funcName) return nullptr;
    auto* cls = static_cast<::UStruct*>(owningClass);
    for (::UField* f = cls->Children; f != nullptr; f = f->Next) {
        if (auto* fn = ::Cast<::UFunction>(f)) {
            if (NameEquals(NameOf(fn), funcName)) {
                return static_cast<void*>(fn);
            }
        }
    }
    return nullptr;
}

void* FindDispatchFunction(void* cls, const wchar_t* funcName, void** outDeclaringClass) {
    if (outDeclaringClass) *outDeclaringClass = nullptr;
    if (!cls || !funcName) return nullptr;
    void* cur = cls;
    for (int hop = 0; hop < 16 && cur; ++hop) {
        if (void* fn = FindFunction(cur, funcName)) {
            if (outDeclaringClass) *outDeclaringClass = cur;
            return fn;
        }
        cur = SuperStructOf(cur);
    }
    return nullptr;
}

void* FindDispatchFunctionCached(void* cls, const wchar_t* funcName) {
    if (!cls || !funcName) return nullptr;
    const int32_t clsIdx = InternalIndexOf(cls);
    const int32_t clsSer = AllocateSlotSerial(clsIdx);
    {
        std::lock_guard<std::mutex> lk(g_classCacheMu);
        auto& cache = DispatchCache();
        for (auto& e : cache) {
            if (e.cls == cls && e.clsIdx == clsIdx && e.clsSerial == clsSer &&
                ue_wrap::bridge::WideCaseCmp(e.funcName.c_str(), funcName) == 0) {
                if (e.isMiss) return nullptr;
                if (IsLiveByIndex(e.fn, e.fnIdx) && SlotSerial(e.fnIdx) == e.fnSerial) {
                    return e.fn;
                }
                break;
            }
        }
    }

    void* decl = nullptr;
    void* fn = FindDispatchFunction(cls, funcName, &decl);
    {
        std::lock_guard<std::mutex> lk(g_classCacheMu);
        auto& cache = DispatchCache();
        for (auto& e : cache) {
            if (e.cls == cls && e.clsIdx == clsIdx && e.clsSerial == clsSer &&
                ue_wrap::bridge::WideCaseCmp(e.funcName.c_str(), funcName) == 0) {
                if (fn) {
                    e.fn = fn;
                    e.fnIdx = InternalIndexOf(fn);
                    e.fnSerial = AllocateSlotSerial(e.fnIdx);
                    e.isMiss = false;
                } else {
                    e.fn = nullptr;
                    e.fnIdx = -1;
                    e.fnSerial = 0;
                    e.isMiss = true;
                }
                return fn;
            }
        }
        DispatchCacheEntry entry;
        entry.cls = cls;
        entry.clsIdx = clsIdx;
        entry.clsSerial = clsSer;
        entry.funcName = funcName;
        if (fn) {
            entry.fn = fn;
            entry.fnIdx = InternalIndexOf(fn);
            entry.fnSerial = AllocateSlotSerial(entry.fnIdx);
            entry.isMiss = false;
        } else {
            entry.isMiss = true;
        }
        cache.push_back(std::move(entry));
    }
    return fn;
}

void* FindObjectByClass(const wchar_t* className) {
    if (!className) return nullptr;
    if (ue_wrap::game_thread::IsGameThread() && ue_wrap::object_index::IsSeeded() &&
        ue_wrap::object_index::Backlog() == 0 && !ue_wrap::uobject_listeners::HasPending()) {
        void* cls = ue_wrap::object_index::ClassByName(className);
        if (!cls) return nullptr;
        void* found = nullptr;
        ue_wrap::object_index::ForEachInstance(cls, [](void* ctx, void* obj, int32_t) {
            void** out = static_cast<void**>(ctx);
            if (*out) return;
            if (!NameStartsWith(NameOf(obj), L"Default__")) {
                *out = obj;
            }
        }, &found);
        return found;
    }

    const int32_t n = NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = ObjectAt(i);
        if (!obj) continue;
        if (!ClassNameEquals(ClassOf(obj), className)) continue;
        if (NameStartsWith(NameOf(obj), L"Default__")) continue;
        return obj;
    }
    return nullptr;
}

void* FindClassDefaultObject(const wchar_t* className) {
    void* cls = FindClass(className);
    if (!cls) return nullptr;
    return static_cast<void*>(static_cast<::UClass*>(cls)->GetDefaultObject(/*bCreateIfNeeded=*/false));
}

int32_t CountObjectsByClass(const wchar_t* className) {
    if (!className) return 0;
    if (ue_wrap::game_thread::IsGameThread() && ue_wrap::object_index::IsSeeded() &&
        ue_wrap::object_index::Backlog() == 0 && !ue_wrap::uobject_listeners::HasPending()) {
        void* cls = ue_wrap::object_index::ClassByName(className);
        if (!cls) return 0;
        int32_t count = 0;
        ue_wrap::object_index::ForEachInstance(cls, [](void* ctx, void* obj, int32_t idx) {
            if (!IsLiveByIndex(obj, idx)) return;
            if (NameStartsWith(NameOf(obj), L"Default__")) return;
            ++(*static_cast<int32_t*>(ctx));
        }, &count);
        return count;
    }

    int32_t count = 0;
    const int32_t n = NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = ObjectAt(i);
        if (!obj) continue;
        if (!IsLiveByIndex(obj, i)) continue;
        if (!ClassNameEquals(ClassOf(obj), className)) continue;
        if (NameStartsWith(NameOf(obj), L"Default__")) continue;
        ++count;
    }
    return count;
}

std::vector<void*> FindObjectsByClass(const wchar_t* className) {
    std::vector<void*> out;
    if (!className) return out;
    if (ue_wrap::game_thread::IsGameThread() && ue_wrap::object_index::IsSeeded() &&
        ue_wrap::object_index::Backlog() == 0 && !ue_wrap::uobject_listeners::HasPending()) {
        void* cls = ue_wrap::object_index::ClassByName(className);
        if (!cls) return out;
        ue_wrap::object_index::ForEachInstance(cls, [](void* ctx, void* obj, int32_t idx) {
            if (!IsLiveByIndex(obj, idx)) return;
            if (NameStartsWith(NameOf(obj), L"Default__")) return;
            static_cast<std::vector<void*>*>(ctx)->push_back(obj);
        }, &out);
        return out;
    }

    const int32_t n = NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = ObjectAt(i);
        if (!obj) continue;
        if (!IsLiveByIndex(obj, i)) continue;
        if (!ClassNameEquals(ClassOf(obj), className)) continue;
        if (NameStartsWith(NameOf(obj), L"Default__")) continue;
        out.push_back(obj);
    }
    return out;
}

namespace {
void RenderNameWide(const FName& name, wchar_t (&stackBuf)[256], std::wstring& heap,
                    const wchar_t*& outPtr, size_t& outLen) {
    TCHAR ueStack[256];
    ::FString ueHeap;
    size_t ueLen = 0;
    const UeChar* raw = RenderNameFast(name, ueStack, ueHeap, ueLen);
    if (!raw || ueLen == 0) {
        outPtr = L"";
        outLen = 0;
        return;
    }
    if (ueLen < 256) {
        size_t j = 0;
        bool bmpOnly = true;
        for (size_t i = 0; i < ueLen; ++i) {
            const uint16_t u0 = static_cast<uint16_t>(raw[i]);
            if (u0 >= 0xD800u && u0 <= 0xDBFFu) {
                bmpOnly = false;
                break;
            }
            stackBuf[j++] = static_cast<wchar_t>(u0);
        }
        if (bmpOnly) {
            stackBuf[j] = L'\0';
            outPtr = stackBuf;
            outLen = j;
            return;
        }
    }
    heap = ue_wrap::bridge::UeCharsToWide(raw, ueLen);
    outPtr = heap.c_str();
    outLen = heap.size();
}
}  // namespace

bool NameEquals(const FName& name, const wchar_t* expected) {
    if (!expected) return false;
    wchar_t stack[256];
    std::wstring heap;
    const wchar_t* s = nullptr;
    size_t len = 0;
    RenderNameWide(name, stack, heap, s, len);
    const size_t elen = std::wcslen(expected);
    return len == elen && ue_wrap::bridge::WideNCaseCmp(s, expected, elen) == 0;
}

bool NameStartsWith(const FName& name, const wchar_t* prefix) {
    if (!prefix) return false;
    wchar_t stack[256];
    std::wstring heap;
    const wchar_t* s = nullptr;
    size_t len = 0;
    RenderNameWide(name, stack, heap, s, len);
    const size_t plen = std::wcslen(prefix);
    return len >= plen && ue_wrap::bridge::WideNCaseCmp(s, prefix, plen) == 0;
}

bool NameContains(const FName& name, const wchar_t* needle) {
    if (!needle) return false;
    if (!*needle) return true;
    wchar_t stack[256];
    std::wstring heap;
    const wchar_t* s = nullptr;
    size_t len = 0;
    RenderNameWide(name, stack, heap, s, len);
    return ue_wrap::bridge::WideCaseContains(s, needle);
}

std::vector<ObjectRef> ChildObjectsOf(void* outer) {
    std::vector<ObjectRef> out;
    if (!outer) return out;
    const int32_t n = NumObjects();
    for (int32_t i = 0; i < n; ++i) {
        void* obj = ObjectAt(i);
        if (!obj || OuterOf(obj) != outer) continue;
        ObjectRef ref;
        ref.name = ToString(NameOf(obj));
        ref.className = ClassNameOf(obj);
        ref.object = obj;
        out.push_back(std::move(ref));
    }
    return out;
}

void DebugProbeSuperStructOffset() {
    void* actorCls = FindClass(L"Actor");
    void* objCls = FindClass(L"Object");
    UE_LOGI("reflection: SuperStructOf(Actor)=%p Object=%p",
            actorCls ? SuperStructOf(actorCls) : nullptr, objCls);
}

void* SuperStructOf(void* cls) {
    if (!cls) return nullptr;
    return static_cast<void*>(static_cast<::UStruct*>(cls)->GetSuperStruct());
}

bool IsDescendantOfAny(void* cls, void* const* bases, size_t nBases, int maxHops) {
    if (!cls || !bases || nBases == 0) return false;
    void* cur = cls;
    for (int hop = 0; hop < maxHops && cur; ++hop) {
        for (size_t i = 0; i < nBases; ++i) {
            if (cur == bases[i]) return true;
        }
        cur = SuperStructOf(cur);
    }
    return false;
}

std::wstring ClassNameOf(void* uobject) {
    void* cls = ClassOf(uobject);
    return cls ? ToString(NameOf(cls)) : std::wstring();
}

std::wstring ToString(const FName& name) {
    TCHAR buf[256];
    ::FString heap;
    size_t len = 0;
    const UeChar* s = RenderNameFast(name, buf, heap, len);
    return ue_wrap::bridge::UeCharsToWide(s, len);
}

void EngineFree(void* enginePtr) {
    if (enginePtr) {
        ::FMemory::Free(enginePtr);
    }
}

void* EngineAlloc(size_t size, uint32_t align) {
    if (size == 0) return nullptr;
    return ::FMemory::Malloc(size, align);
}

int RunHealthCheck() {
    int fails = 0;
    UE_LOGI("reflection: health check -- TargetGame=%s TargetEngine=%s",
            profile::kTargetGameVersion, profile::kTargetEngineVersion);
    if (!Resolve()) {
        UE_LOGE("reflection health FAIL: ProcessEventAddr unresolved");
        return 1;
    }

    ::UClass* actorClass = ::AActor::StaticClass();
    ::FName directName = actorClass->GetFName();
    const FName& rawName = NameOf(actorClass);
    if (std::memcmp(&directName, &rawName, sizeof(FName)) != 0) {
        UE_LOGE("reflection health FAIL: UObjectBase::NamePrivate offset mismatch");
        ++fails;
    }
    if (ToString(rawName) != L"Actor") {
        UE_LOGE("reflection health FAIL: Actor ToString() mismatch ('%ls')",
                ToString(rawName).c_str());
        ++fails;
    }
    if (FindClass(L"Actor") != actorClass) {
        UE_LOGE("reflection health FAIL: FindClass(L\"Actor\") mismatch");
        ++fails;
    }
    if (!FindClass(L"SceneComponent")) {
        UE_LOGE("reflection health FAIL: SceneComponent not found");
        ++fails;
    }
    if (!FindFunction(actorClass, L"K2_DestroyActor")) {
        UE_LOGE("reflection health FAIL: Actor::K2_DestroyActor not found");
        ++fails;
    }
    UE_LOGI("reflection: health check done -- %d failure(s), GUObjectArray=%p (%d objects), PE=%p",
            fails, &::GUObjectArray, NumObjects(), reinterpret_cast<void*>(ProcessEventAddr()));
    return fails;
}

}  // namespace ue_wrap::reflection
