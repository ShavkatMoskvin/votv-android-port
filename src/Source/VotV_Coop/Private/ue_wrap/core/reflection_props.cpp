// ue_wrap/core/reflection_props.cpp -- UE4.27 FProperty / FField introspection.

#include "ue_wrap/core/reflection_props.h"

#include "CoreMinimal.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/UnrealType.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cstring>
#include <string>
#include <vector>

namespace ue_wrap::reflection {
namespace {

FProperty* FindPropertyField(void* owningStruct, const wchar_t* propName) {
    if (!owningStruct || !propName) return nullptr;
    ::UStruct* cur = static_cast<::UStruct*>(owningStruct);
    for (int hops = 0; hops < 32 && cur; ++hops) {
        for (::FField* field = cur->ChildProperties; field != nullptr; field = field->Next) {
            if (auto* prop = ::CastField<::FProperty>(field)) {
                const ::FName fn = prop->GetFName();
                FName rfn{};
                std::memcpy(&rfn, &fn, sizeof(rfn));
                if (ue_wrap::bridge::WideCaseCmp(ToString(rfn).c_str(), propName) == 0) {
                    return prop;
                }
            }
        }
        cur = cur->GetSuperStruct();
    }
    return nullptr;
}

}  // namespace

std::vector<ParamInfo> FunctionParams(void* function) {
    std::vector<ParamInfo> params;
    if (!function) return params;
    auto* fn = static_cast<::UStruct*>(function);
    for (::FField* field = fn->ChildProperties; field != nullptr; field = field->Next) {
        auto* prop = ::CastField<::FProperty>(field);
        if (!prop) continue;
        const uint64_t flags = static_cast<uint64_t>(prop->GetPropertyFlags());
        if ((flags & CPF_Parm) == 0) continue;
        ParamInfo p;
        const ::FName n = prop->GetFName();
        FName rn{};
        std::memcpy(&rn, &n, sizeof(rn));
        p.name = ToString(rn);
        p.offset = prop->GetOffset_ForInternal();
        p.size = prop->GetSize();
        p.flags = flags;
        params.push_back(std::move(p));
    }
    return params;
}

int32_t FunctionFrameSize(void* function) {
    if (!function) return 0;
    return static_cast<::UStruct*>(function)->PropertiesSize;
}

int32_t StructSize(void* structOrClass) {
    if (!structOrClass) return 0;
    return static_cast<::UStruct*>(structOrClass)->PropertiesSize;
}

std::vector<StructFieldInfo> EnumerateStructFields(void* structOrClass) {
    std::vector<StructFieldInfo> fields;
    if (!structOrClass) return fields;
    auto* st = static_cast<::UStruct*>(structOrClass);
    for (::FField* field = st->ChildProperties; field != nullptr; field = field->Next) {
        auto* prop = ::CastField<::FProperty>(field);
        if (!prop) continue;
        StructFieldInfo f;
        const ::FName n = prop->GetFName();
        FName rn{};
        std::memcpy(&rn, &n, sizeof(rn));
        f.name = ToString(rn);
        f.offset = prop->GetOffset_ForInternal();
        f.size = prop->GetSize();
        f.flags = static_cast<uint64_t>(prop->GetPropertyFlags());
        fields.push_back(std::move(f));
    }
    return fields;
}

int32_t FindPropertyOffset(void* owningClass, const wchar_t* propName) {
    ::FProperty* prop = FindPropertyField(owningClass, propName);
    return prop ? prop->GetOffset_ForInternal() : -1;
}

int32_t InstanceOffset::Of(void* obj) {
    void* const cls = obj ? ClassOf(obj) : nullptr;
    if (!cls) return -1;
    if (cls != cls_ || !IsLiveByIndex(cls_, clsIdx_) || SlotSerial(clsIdx_) != clsSerial_) {
        cls_ = cls;
        clsIdx_ = InternalIndexOf(cls);
        clsSerial_ = AllocateSlotSerial(clsIdx_);
        off_ = FindPropertyOffset(cls, prop_);
        if (off_ < 0)
            UE_LOGW("reflection: the loaded %ls declares no '%ls'", ClassNameOf(obj).c_str(), prop_);
        else
            UE_LOGI("reflection: %ls.%ls @0x%04X", ClassNameOf(obj).c_str(), prop_, off_);
    }
    return off_;
}

int32_t ParamOffset::Of(void* function) {
    if (!function) return -1;
    if (function != fn_ || !IsLiveByIndex(fn_, fnIdx_) || SlotSerial(fnIdx_) != fnSerial_) {
        fn_ = function;
        fnIdx_ = InternalIndexOf(function);
        fnSerial_ = AllocateSlotSerial(fnIdx_);
        off_ = FindParamOffset(function, param_);
    }
    return off_;
}

int32_t FindParamOffset(void* function, const wchar_t* paramName) {
    if (!function || !paramName) return -1;
    for (const ParamInfo& p : FunctionParams(function)) {
        if (ue_wrap::bridge::WideCaseCmp(p.name.c_str(), paramName) == 0) return p.offset;
    }
    return -1;
}

int32_t FindParamSize(void* function, const wchar_t* paramName) {
    if (!function || !paramName) return -1;
    for (const ParamInfo& p : FunctionParams(function)) {
        if (ue_wrap::bridge::WideCaseCmp(p.name.c_str(), paramName) == 0) return p.size;
    }
    return -1;
}

void* PropertyInnerStruct(void* owningClass, const wchar_t* propName) {
    ::FProperty* prop = FindPropertyField(owningClass, propName);
    if (!prop) return nullptr;
    if (auto* sp = ::CastField<::FStructProperty>(prop)) {
        return static_cast<void*>(sp->Struct);
    }
    return nullptr;
}

void* PropertyEnum(void* owningStruct, const wchar_t* propName) {
    ::FProperty* prop = FindPropertyField(owningStruct, propName);
    if (!prop) return nullptr;
    if (auto* bp = ::CastField<::FByteProperty>(prop)) {
        return static_cast<void*>(bp->Enum);
    }
    if (auto* ep = ::CastField<::FEnumProperty>(prop)) {
        return static_cast<void*>(ep->GetEnum());
    }
    return nullptr;
}

bool PropertyOffsetAndClass(void* owningStruct, const wchar_t* propName, int32_t& outOffset,
                            std::wstring& outClassName) {
    outOffset = -1;
    outClassName.clear();
    ::FProperty* prop = FindPropertyField(owningStruct, propName);
    if (!prop) return false;
    outOffset = prop->GetOffset_ForInternal();
    if (::FFieldClass* fc = prop->GetClass()) {
        const ::FName fn = fc->GetFName();
        FName rfn{};
        std::memcpy(&rfn, &fn, sizeof(rfn));
        outClassName = ToString(rfn);
    }
    return true;
}

bool FindBoolProperty(void* owningStruct, const wchar_t* propName,
                      int32_t& outByteOffset, uint8_t& outMask) {
    ::FProperty* prop = FindPropertyField(owningStruct, propName);
    auto* bp = ::CastField<::FBoolProperty>(prop);
    if (!bp) return false;

    alignas(8) uint8_t scratch[256] = {};
    bp->SetPropertyValue(scratch, true);
    for (int b = 0; b < static_cast<int>(sizeof(scratch)); ++b) {
        if (scratch[b] != 0) {
            outByteOffset = bp->GetOffset_ForInternal() + b;
            outMask = scratch[b];
            return true;
        }
    }
    return false;
}

bool DestroyStructArray(void* structOrClass, void* data, int32_t count) {
    if (!structOrClass || !data || count <= 0) return false;
    static_cast<::UStruct*>(structOrClass)->DestroyStruct(data, count);
    return true;
}

int32_t FindPropertyOffsetByPrefix(void* owningStruct, const wchar_t* prefix) {
    if (!owningStruct || !prefix) return -1;
    ::UStruct* cur = static_cast<::UStruct*>(owningStruct);
    for (int hops = 0; hops < 32 && cur; ++hops) {
        for (::FField* field = cur->ChildProperties; field != nullptr; field = field->Next) {
            auto* prop = ::CastField<::FProperty>(field);
            if (!prop) continue;
            const ::FName fn = prop->GetFName();
            FName rfn{};
            std::memcpy(&rfn, &fn, sizeof(rfn));
            if (NameStartsWith(rfn, prefix)) {
                return prop->GetOffset_ForInternal();
            }
        }
        cur = cur->GetSuperStruct();
    }
    return -1;
}

}  // namespace ue_wrap::reflection
