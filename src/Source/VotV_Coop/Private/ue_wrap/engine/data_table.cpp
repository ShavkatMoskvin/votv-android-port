// ue_wrap/engine/data_table.cpp -- see ue_wrap/engine/data_table.h.

#include "ue_wrap/engine/data_table.h"

#include "CoreMinimal.h"
#include "Engine/DataTable.h"

#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_bridge.h"

#include <cstring>

namespace ue_wrap::data_table {
namespace {

namespace R = ue_wrap::reflection;

// UE4 TArray head -- also the head of TSparseArray::Data, which is what RowMap's element storage is.
struct TArrayRaw {
    void*   Data;
    int32_t Num;
    int32_t Max;
};

// UE4 FString == TArray<TCHAR>.
struct FStringRaw {
    R::UeChar* Data;
    int32_t    Num;
    int32_t    Max;
};

// TSetElement<TTuple<FName, uint8*>> = {FName key; uint8* row; int32 HashNextId; int32 HashIndex}.
// MEASURED correct on this build by store_table_probe (all four digests matched). The walk reads every
// element up to Num, so it holds for a table no row was removed from, which a cooked table the game
// only reads is; a removed row leaves a free slot the walk would read as a row.
constexpr int32_t kElemStride = 24;
constexpr int32_t kElemRowPtr = 8;

// A row count outside this is not a table the game ships; refuse rather than walk it.
constexpr int32_t kSaneRowCap = 100000;

int32_t RowStructOffset(void* table) {
    void* cls = table ? R::ClassOf(table) : nullptr;
    return cls ? R::FindPropertyOffset(cls, L"RowStruct") : -1;
}

}  // namespace

void* RowStruct(void* table) {
    const int32_t off = RowStructOffset(table);
    if (off < 0) return nullptr;
    return *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(table) + off);
}

bool Rows(void* table, std::vector<RowRef>& out, const char* who) {
    out.clear();
    if (!table || !R::IsLive(table)) {
        UE_LOGE("%s: UDataTable pointer is null or dead", who);
        return false;
    }
    const auto* dt = ::Cast<::UDataTable>(static_cast<::UObject*>(table));
    if (!dt) {
        UE_LOGE("%s: object %p is not a UDataTable", who, table);
        return false;
    }
    const TMap<::FName, uint8*>& rowMap = dt->GetRowMap();
    const int32 num = rowMap.Num();
    if (num <= 0 || num > kSaneRowCap) {
        UE_LOGE("%s: RowMap count %d is out of range", who, num);
        return false;
    }
    out.reserve(static_cast<size_t>(num));
    for (const auto& pair : rowMap) {
        if (!pair.Value) {
            UE_LOGE("%s: RowMap entry has a null row", who);
            out.clear();
            return false;
        }
        R::FName rfn{};
        std::memcpy(&rfn, &pair.Key, sizeof(rfn));
        out.push_back({rfn, pair.Value});
    }
    return true;
}

bool ColumnAsStrings(void* table, const std::wstring& member, std::vector<std::wstring>& out) {
    out.clear();
    void* cdo = R::FindClassDefaultObject(L"DataTableFunctionLibrary");
    void* fn  = cdo ? R::FindFunction(R::ClassOf(cdo), L"GetDataTableColumnAsString") : nullptr;
    if (!cdo || !fn) return false;
    ue_wrap::ParamFrame f(fn);
    if (!f.valid()) return false;
    if (!f.Set<void*>(L"DataTable", table)) return false;
    if (!f.Set<R::FName>(L"PropertyName", ue_wrap::fname_utils::StringToFName(member))) return false;
    if (!ue_wrap::Call(cdo, f)) return false;
    TArrayRaw arr{nullptr, 0, 0};
    if (!f.GetRaw(L"ReturnValue", &arr, sizeof(arr))) return false;
    if (!arr.Data || arr.Num <= 0 || arr.Num > kSaneRowCap) {
        if (arr.Data) R::EngineFree(arr.Data);
        return false;
    }
    out.reserve(static_cast<size_t>(arr.Num));
    for (int32_t i = 0; i < arr.Num; ++i) {
        auto* s = reinterpret_cast<FStringRaw*>(reinterpret_cast<uint8_t*>(arr.Data) +
                                                static_cast<size_t>(i) * sizeof(FStringRaw));
        out.emplace_back((s->Data && s->Num > 1)
                             ? ue_wrap::bridge::UeCharsToWide(s->Data, static_cast<size_t>(s->Num - 1))
                             : std::wstring());
        if (s->Data) R::EngineFree(s->Data);
    }
    R::EngineFree(arr.Data);
    return true;
}

std::wstring MemberName(void* rowStruct, const wchar_t* prefix) {
    if (!rowStruct || !prefix) return {};
    const std::wstring p(prefix);
    for (const auto& fld : R::EnumerateStructFields(rowStruct))
        if (fld.name.rfind(p, 0) == 0) return fld.name;
    return {};
}

}  // namespace ue_wrap::data_table
