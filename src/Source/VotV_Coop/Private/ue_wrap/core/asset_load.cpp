// ue_wrap/core/asset_load.cpp -- load cooked asset from mounted .pak (RyRuntime on Win64, StaticLoadObject on Android).

#include "ue_wrap/core/asset_load.h"

#if defined(__ANDROID__)
  #include "CoreMinimal.h"
  #include "UObject/Object.h"
  #include "UObject/UObjectGlobals.h"
#endif

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <string>
#include <type_traits>

namespace ue_wrap::asset_load {
namespace {
namespace R = ue_wrap::reflection;
}  // namespace

void* LoadObjectByPath(const wchar_t* fullObjectPath) {
    if (!fullObjectPath || !*fullObjectPath) return nullptr;

    void* cdo = R::FindClassDefaultObject(L"RyRuntimeObjectHelpers");
    void* fn = cdo ? R::FindFunction(R::ClassOf(cdo), L"LoadObject") : nullptr;

#if defined(__ANDROID__)
    if (!fn) {
        if (!IsInGameThread()) {
            UE_LOGW("asset_load: LoadObject('%ls') called off game thread on Android", fullObjectPath);
            return nullptr;
        }
        static_assert(sizeof(R::UeChar) == sizeof(TCHAR), "UeChar/TCHAR width mismatch");
        const auto uePath = ue_wrap::bridge::WideToUeString(fullObjectPath);
        const TCHAR* tpath = reinterpret_cast<const TCHAR*>(uePath.c_str());
        UObject* loaded = ::StaticFindObject(::UObject::StaticClass(), nullptr, tpath, false);
        const bool fromFind = (loaded != nullptr);
        if (!loaded) {
            UE_LOGI("asset_load: StaticLoadObject ENTER('%ls') async=%d",
                    fullObjectPath, ::IsAsyncLoading() ? 1 : 0);
            ue_wrap::log::Flush();
            loaded = ::StaticLoadObject(::UObject::StaticClass(), nullptr, tpath,
                                        nullptr, LOAD_Quiet | LOAD_NoWarn);
        }
        if (loaded) {
            void* obj = static_cast<void*>(loaded);
            void* outer  = R::OuterOf(obj);
            void* outer2 = outer ? R::OuterOf(outer) : nullptr;
            UE_LOGI("asset_load: %s('%ls') -> %p [obj='%ls' class='%ls' outer='%ls' pkg='%ls']",
                    fromFind ? "StaticFindObject" : "StaticLoadObject",
                    fullObjectPath, obj,
                    R::ToString(R::NameOf(obj)).c_str(),
                    R::ClassNameOf(obj).c_str(),
                    outer  ? R::ToString(R::NameOf(outer)).c_str()  : L"?",
                    outer2 ? R::ToString(R::NameOf(outer2)).c_str() : L"?");
            return obj;
        }
        UE_LOGI("asset_load: StaticLoadObject MISS('%ls')", fullObjectPath);
        return nullptr;
    }
#else
    if (!cdo) {
        UE_LOGW("asset_load: RyRuntimeObjectHelpers CDO not found -- RyRuntime plugin absent; "
                "cannot LoadObject('%ls')", fullObjectPath);
        return nullptr;
    }
    if (!fn) {
        UE_LOGW("asset_load: RyRuntimeObjectHelpers::LoadObject UFunction not found");
        return nullptr;
    }
#endif

    ue_wrap::bridge::ScopedFString pathBuf(fullObjectPath);
    R::FString fs = pathBuf.View();

    ParamFrame f(fn);
    if (!f.Set<R::FString>(L"fullObjectPath", fs)) return nullptr;
    if (!Call(cdo, f)) {
        UE_LOGW("asset_load: LoadObject('%ls') ProcessEvent dispatch failed", fullObjectPath);
        return nullptr;
    }

    void* obj = f.Get<void*>(L"ReturnValue");
    if (obj) {
        void* outer  = R::OuterOf(obj);
        void* outer2 = outer ? R::OuterOf(outer) : nullptr;
        UE_LOGI("asset_load: LoadObject('%ls') -> %p [obj='%ls' class='%ls' outer='%ls' pkg='%ls']",
                fullObjectPath, obj,
                R::ToString(R::NameOf(obj)).c_str(),
                R::ClassNameOf(obj).c_str(),
                outer  ? R::ToString(R::NameOf(outer)).c_str()  : L"?",
                outer2 ? R::ToString(R::NameOf(outer2)).c_str() : L"?");
    } else {
        UE_LOGW("asset_load: LoadObject('%ls') returned null -- pak not mounted or path wrong",
                fullObjectPath);
    }
    return obj;
}

bool Available() {
#if defined(__ANDROID__)
    return true;
#else
    void* cdo = R::FindClassDefaultObject(L"RyRuntimeObjectHelpers");
    return cdo && R::FindFunction(R::ClassOf(cdo), L"LoadObject") != nullptr;
#endif
}

}  // namespace ue_wrap::asset_load
