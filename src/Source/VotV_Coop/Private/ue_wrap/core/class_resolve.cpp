// ue_wrap/core/class_resolve.cpp -- Android port of b292 class_resolve.cpp.

#include "ue_wrap/core/class_resolve.h"

#if defined(__ANDROID__)
#include "CoreMinimal.h"
#include "Modules/ModuleManager.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#endif

#include "ue_wrap/core/asset_load.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/core/fname_utils.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/engine/world_identity.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <deque>
#include <unordered_map>
#include <unordered_set>

namespace ue_wrap::class_resolve {
namespace {

namespace R  = ue_wrap::reflection;
namespace OI = ue_wrap::object_index;
namespace WI = ue_wrap::world_identity;
namespace P  = ue_wrap::profile;

constexpr const wchar_t* kScanRoot = L"/Game";
constexpr const wchar_t* kLoadRoot = L"/Game/objects/";
constexpr double kBudgetMs = 8.0;
constexpr size_t kNameCap = 256;
constexpr int kDrainRounds = 8;
constexpr int kAncestorHops = 16;

enum class MapState { NotBuilt, Built, Unavailable };

class NameSet {
public:
    bool Has(const std::wstring& k) const { return set_.count(k) != 0; }
    void Add(const std::wstring& k) {
        if (!set_.insert(k).second) return;
        order_.push_back(k);
        if (order_.size() > kNameCap) {
            set_.erase(order_.front());
            order_.pop_front();
        }
    }
    void Clear() { set_.clear(); order_.clear(); }

private:
    std::unordered_set<std::wstring> set_;
    std::deque<std::wstring> order_;
};

struct Asset {
    std::wstring path;
    std::wstring other;
    std::wstring parent;
    bool parentNative = false;
};

struct State {
    uint32_t worldGen = 0;
    bool registryStep = true;
    MapState map = MapState::NotBuilt;
    bool loaderSaid = false;
    double spentMs = 0;
    int loadsThisTick = 0;
    uint64_t loadsRun = 0;
    uint64_t loadsDuringReplay = 0;
    bool (*inReplay)() = nullptr;
    std::unordered_map<std::wstring, void*> found;
    NameSet absent;
    NameSet refused;
    NameSet declined;
    NameSet refusalSaid;
    std::unordered_map<std::wstring, Asset> assetOf;
};
State g_s;

double NowMs() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<double>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count()) / 1000.0;
}

std::wstring Lower(const std::wstring& s) {
    std::wstring o = s;
    for (wchar_t& c : o)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return o;
}

bool EndsWithC(const std::wstring& n) { return n.size() > 2 && n.compare(n.size() - 2, 2, L"_C") == 0; }

void SyncWorld() {
    (void)WI::CurrentWorld();
    const uint32_t gen = WI::Generation();
    if (gen == g_s.worldGen) return;
    g_s.worldGen = gen;
    g_s.found.clear();
    g_s.absent.Clear();
    g_s.refused.Clear();
    g_s.declined.Clear();
    g_s.refusalSaid.Clear();
    if (g_s.map == MapState::Unavailable) g_s.map = MapState::NotBuilt;
}

bool ParseParent(const std::wstring& text, std::wstring& name, bool& native) {
    if (text.empty()) return false;
    size_t from = text.find(L'\'');
    size_t to = text.rfind(L'\'');
    const std::wstring path = (from != std::wstring::npos && to != from) ? text.substr(from + 1, to - from - 1) : text;
    const size_t dot = path.rfind(L'.');
    if (dot == std::wstring::npos || dot + 1 >= path.size()) return false;
    name = Lower(path.substr(dot + 1));
    native = path.compare(0, 8, L"/Script/") == 0;
    return true;
}

bool BuildMap() {
    const double t0 = NowMs();
    UE_LOGI("class_resolve: BuildMap ENTER");
    ue_wrap::log::Flush();
#if defined(__ANDROID__)
    auto& ar = ::FModuleManager::LoadModuleChecked<::FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
    ::TArray<::FAssetData> assets;
    ar.GetAssetsByPath(::FName(TEXT("/Game")), assets, true, true);
    if (assets.Num() <= 0) {
        UE_LOGW("class_resolve: GetAssetsByPath('%ls') returned no assets", kScanRoot);
        return false;
    }

    const ::FName kBpClass(TEXT("Blueprint"));
    const ::FName kParentTag(TEXT("ParentClass"));
    const size_t rootLen = std::wcslen(kLoadRoot);
    size_t kept = 0, ambiguous = 0, tagged = 0;

    auto ToWide = [](const ::FString& fs) -> std::wstring {
        if (fs.IsEmpty()) return {};
        return ue_wrap::bridge::UeCharsToWide(
            reinterpret_cast<const R::UeChar*>(*fs), static_cast<size_t>(fs.Len()));
    };

    for (const ::FAssetData& a : assets) {
        if (a.AssetClass != kBpClass) continue;
        const std::wstring pkgText = ToWide(a.PackageName.ToString());
        if (pkgText.size() < rootLen ||
            ue_wrap::bridge::WideNCaseCmp(pkgText.c_str(), kLoadRoot, rootLen) != 0) {
            continue;
        }
        const std::wstring name = ToWide(a.AssetName.ToString());
        const std::wstring path = pkgText + L"." + name;
        auto [pos, added] = g_s.assetOf.emplace(Lower(name), Asset{path, {}, {}, false});
        if (!added) {
            if (pos->second.other.empty()) {
                pos->second.other = path;
                ++ambiguous;
            }
            continue;
        }
        ++kept;
        ::FString parentStr;
        if (a.GetTagValue(kParentTag, parentStr) && !parentStr.IsEmpty()) {
            std::wstring parent;
            bool native = false;
            if (ParseParent(ToWide(parentStr), parent, native)) {
                pos->second.parent = parent;
                pos->second.parentNative = native;
                ++tagged;
            }
        }
    }
    UE_LOGI("class_resolve: asset registry scan of %ls: %d assets, %zu Blueprints under %ls (%zu ambiguous names, %zu "
            "with a readable ParentClass tag), %.3f ms in all", kScanRoot, assets.Num(), kept, kLoadRoot, ambiguous,
            tagged, NowMs() - t0);
    return true;
#else
    void* helpers = R::FindClassDefaultObject(L"AssetRegistryHelpers");
    void* getRegistry = helpers ? R::FindFunction(R::ClassOf(helpers), L"GetAssetRegistry") : nullptr;
    void* getTag = helpers ? R::FindFunction(R::ClassOf(helpers), L"GetTagValue") : nullptr;
    void* iface = R::FindClass(L"AssetRegistry");
    void* query = iface ? R::FindFunction(iface, L"GetAssetsByPath") : nullptr;
    void* assetData = R::FindObject(L"AssetData", L"ScriptStruct");
    if (!getRegistry || !query || !assetData) {
        UE_LOGW("class_resolve: the asset registry is not reachable (helpers=%p GetAssetRegistry=%p "
                "GetAssetsByPath=%p AssetData=%p) -- no class is loaded on demand",
                helpers, getRegistry, query, assetData);
        return false;
    }
    void* registry = nullptr;
    {
        ParamFrame f(getRegistry);
        struct ScriptInterface { void* obj; void* iface; };
        if (f.valid() && Call(helpers, f)) registry = f.Get<ScriptInterface>(L"ReturnValue").obj;
    }
    if (!registry || !R::IsLive(registry)) {
        UE_LOGW("class_resolve: GetAssetRegistry returned no live object -- no class is loaded on demand");
        return false;
    }
    int32_t offPkg = -1, offAsset = -1, offClass = -1;
    for (const auto& fld : R::EnumerateStructFields(assetData)) {
        if (fld.name == L"PackageName") offPkg = fld.offset;
        else if (fld.name == L"AssetName") offAsset = fld.offset;
        else if (fld.name == L"AssetClass") offClass = fld.offset;
    }
    const int32_t stride = R::StructSize(assetData);
    if (stride <= 0 || offPkg < 0 || offAsset < 0 || offClass < 0) {
        UE_LOGW("class_resolve: the AssetData layout is not readable (size=%d package@%d name@%d class@%d)", stride,
                offPkg, offAsset, offClass);
        return false;
    }

    ParamFrame f(query);
    if (!f.valid()) return false;
    f.Set<R::FName>(L"PackagePath", fname_utils::StringToFName(kScanRoot));
    f.Set<uint8_t>(L"bRecursive", 1);
    f.Set<uint8_t>(L"bIncludeOnlyOnDiskAssets", 1);
    if (!Call(registry, f)) {
        UE_LOGW("class_resolve: GetAssetsByPath dispatch failed");
        return false;
    }
    struct RawArray { uint8_t* data; int32_t num; int32_t max; };
    const RawArray arr = f.Get<RawArray>(L"OutAssetData");
    if (!arr.data || arr.num <= 0) {
        UE_LOGW("class_resolve: GetAssetsByPath('%ls') returned no assets", kScanRoot);
        return false;
    }

    std::wstring pAsset, pTag, pOut;
    if (getTag) {
        for (const auto& p : R::FunctionParams(getTag)) {
            if (p.flags & P::cpf::ReturnParm) continue;
            if (p.size == stride && pAsset.empty()) pAsset = p.name;
            else if ((p.flags & P::cpf::OutParm) && p.size == 16 && pOut.empty()) pOut = p.name;
            else if (p.size == 8 && pTag.empty()) pTag = p.name;
        }
    }
    ParamFrame tagFrame(getTag ? getTag : query);
    const bool canTag = getTag && tagFrame.valid() && !pAsset.empty() && !pTag.empty() && !pOut.empty();
    if (canTag) tagFrame.Set<R::FName>(pTag.c_str(), fname_utils::StringToFName(L"ParentClass"));
    const int32_t outOff = canTag ? tagFrame.ParamOffset(pOut.c_str()) : -1;

    std::unordered_map<int32_t, bool> isBlueprint;
    const size_t rootLen = std::wcslen(kLoadRoot);
    size_t kept = 0, ambiguous = 0, tagged = 0;
    for (int32_t i = 0; i < arr.num; ++i) {
        const uint8_t* row = arr.data + static_cast<size_t>(i) * static_cast<size_t>(stride);
        R::FName cls{};
        std::memcpy(&cls, row + offClass, sizeof(cls));
        auto it = isBlueprint.find(cls.ComparisonIndex);
        if (it == isBlueprint.end()) it = isBlueprint.emplace(cls.ComparisonIndex, R::NameEquals(cls, L"Blueprint")).first;
        if (!it->second) continue;
        R::FName pkg{}, asset{};
        std::memcpy(&pkg, row + offPkg, sizeof(pkg));
        std::memcpy(&asset, row + offAsset, sizeof(asset));
        const std::wstring pkgText = R::ToString(pkg);
        if (pkgText.size() < rootLen ||
            ue_wrap::bridge::WideNCaseCmp(pkgText.c_str(), kLoadRoot, rootLen) != 0) {
            continue;
        }
        const std::wstring name = R::ToString(asset);
        const std::wstring path = pkgText + L"." + name;
        auto [pos, added] = g_s.assetOf.emplace(Lower(name), Asset{path, {}, {}, false});
        if (!added) {
            if (pos->second.other.empty()) {
                pos->second.other = path;
                ++ambiguous;
            }
            continue;
        }
        ++kept;
        if (!canTag) continue;
        tagFrame.SetRaw(pAsset.c_str(), row, stride);
        std::memset(static_cast<uint8_t*>(tagFrame.data()) + outOff, 0, 16);
        if (!Call(helpers, tagFrame)) continue;
        R::FString out{};
        std::memcpy(&out, static_cast<uint8_t*>(tagFrame.data()) + outOff, sizeof(out));
        if (out.Data && out.Num > 1) {
            std::wstring parent;
            bool native = false;
            if (ParseParent(ue_wrap::bridge::FromEngineFString(out), parent, native)) {
                pos->second.parent = parent;
                pos->second.parentNative = native;
                ++tagged;
            }
        }
        if (out.Data) R::EngineFree(out.Data);
    }
    R::DestroyStructArray(assetData, arr.data, arr.num);
    R::EngineFree(arr.data);
    UE_LOGI("class_resolve: asset registry scan of %ls: %d assets, %zu Blueprints under %ls (%zu ambiguous names, %zu "
            "with a readable ParentClass tag%s), %.3f ms in all", kScanRoot, arr.num, kept, kLoadRoot, ambiguous, tagged,
            canTag ? "" : "; GetTagValue is not usable: the family is judged after the load only", NowMs() - t0);
    return true;
#endif
}

bool EnsureMap() {
    if (g_s.map == MapState::NotBuilt) g_s.map = BuildMap() ? MapState::Built : MapState::Unavailable;
    return g_s.map == MapState::Built;
}

bool EqualsNoCase(const std::wstring& lowerA, const wchar_t* b) {
    size_t i = 0;
    for (; i < lowerA.size() && b[i]; ++i) {
        wchar_t c = b[i];
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (lowerA[i] != c) return false;
    }
    return i == lowerA.size() && b[i] == L'\0';
}

int AdmitsAsset(const Family& family, const std::wstring& lowerAsset) {
    if (!family.bases || family.nBases == 0) return 1;
    std::wstring cur = lowerAsset + L"_c";
    for (int hop = 0; hop < kAncestorHops; ++hop) {
        for (size_t i = 0; i < family.nBases; ++i)
            if (EqualsNoCase(cur, family.bases[i])) return 1;
        const auto it = g_s.assetOf.find(cur.substr(0, cur.size() - 2));
        if (it == g_s.assetOf.end() || it->second.parent.empty()) return -1;
        if (it->second.parentNative) return 0;
        cur = it->second.parent;
        if (cur.size() < 2) return -1;
    }
    return -1;
}

void* LoadClass(const std::wstring& className, const std::wstring& assetPath) {
    UE_LOGI("class_resolve: LoadClass ENTER");
    ue_wrap::log::Flush();
    const double t0 = NowMs();
    void* obj = asset_load::LoadObjectByPath((assetPath + L"_C").c_str());
    const double ms = NowMs() - t0;
    g_s.spentMs += ms;
    ++g_s.loadsThisTick;
    ++g_s.loadsRun;
    const bool replay = g_s.inReplay && g_s.inReplay();
    if (replay) ++g_s.loadsDuringReplay;
    if (!obj || !R::IsLive(obj)) {
        UE_LOGW("class_resolve: loading '%ls' (%ls) returned nothing", className.c_str(), assetPath.c_str());
        return nullptr;
    }
    const std::wstring metaClass = R::ClassNameOf(obj);
    if (metaClass.size() < 5 || metaClass.compare(metaClass.size() - 5, 5, L"Class") != 0) {
        UE_LOGW("class_resolve: '%ls' loaded as a '%ls', not a class", className.c_str(), metaClass.c_str());
        return nullptr;
    }
    OI::Drain();
    for (int i = 0; i < kDrainRounds && OI::Backlog() > 0; ++i) OI::Drain();
    UE_LOGI("class_resolve: loaded %ls in %.3f ms%s", className.c_str(), ms, replay ? " (during the save replay)" : "");
    return obj;
}

Resolved Refuse(const std::wstring& fkey) {
    g_s.refused.Add(fkey);
    return {ClassState::Refused, nullptr};
}

Resolved Missing(const std::wstring& key, const wchar_t* name, const char* why) {
    g_s.absent.Add(key);
    UE_LOGW("class_resolve: class '%ls' is absent for this world: %s", name, why);
    return {ClassState::Absent, nullptr};
}

}  // namespace

const Family& AnyFamily() {
    static const Family any{L"any", nullptr, 0, nullptr};
    return any;
}

static Resolved ResolveCore(const wchar_t* className, const Family& family, Load load) {
    if (!className || !*className) return {};
    if (game_thread::IsDefinitelyOffGameThread()) {
        UE_ASSERT_GAME_THREAD("class_resolve::ResolveClass");
        void* c = OI::ClassByName(className);
        return {c ? ClassState::Found : ClassState::Absent, c};
    }
    SyncWorld();
    const std::wstring name(className);
    const std::wstring key = Lower(name);
    const std::wstring fkey = key + L"|" + family.label;

    if (g_s.refused.Has(fkey)) return {ClassState::Refused, nullptr};

    void* indexed = OI::ClassByName(className);
    if (auto it = g_s.found.find(fkey); it != g_s.found.end()) {
        if (indexed == it->second) return {ClassState::Found, indexed};
        g_s.found.erase(it);
    }
    if (indexed) {
        if (family.acceptsClass && !family.acceptsClass(indexed)) {
            if (!g_s.refusalSaid.Has(fkey)) {
                g_s.refusalSaid.Add(fkey);
                UE_LOGW("class_resolve: class '%ls' is listed here but is not a %ls class -- refused", className,
                        family.label);
            }
            return {ClassState::Refused, nullptr};
        }
        g_s.found[fkey] = indexed;
        return {ClassState::Found, indexed};
    }
    if (load == Load::LookupOnly) return {ClassState::Absent, nullptr};
    if (!g_s.registryStep) {
        void* c = R::FindClass(className);
        if (c) g_s.found[fkey] = c;
        return {c ? ClassState::Found : ClassState::Absent, c};
    }
    if (g_s.absent.Has(key)) return {ClassState::Absent, nullptr};

    const bool blueprint = EndsWithC(name) && EnsureMap();
    const std::wstring assetKey = blueprint ? key.substr(0, key.size() - 2) : std::wstring();
    const auto asset = blueprint ? g_s.assetOf.find(assetKey) : g_s.assetOf.end();
    if (asset == g_s.assetOf.end()) {
        if (void* c = R::FindClass(className)) {
            if (family.acceptsClass && !family.acceptsClass(c)) return {ClassState::Refused, nullptr};
            g_s.found[fkey] = c;
            return {ClassState::Found, c};
        }
        return Missing(key, className, blueprint ? "it is not a Blueprint under /Game/objects/" :
                       g_s.map == MapState::Unavailable ? "the asset registry is unreachable" : "it is a native class that is not loaded");
    }

    if (!asset->second.other.empty()) {
        UE_LOGW("class_resolve: class '%ls' names two Blueprints (%ls and %ls) -- refused", className,
                asset->second.path.c_str(), asset->second.other.c_str());
        return Refuse(fkey);
    }
    if (AdmitsAsset(family, assetKey) == 0) {
        UE_LOGW("class_resolve: class '%ls' descends from no %ls base by the registry's tags -- refused, not loaded",
                className, family.label);
        return Refuse(fkey);
    }
    if (!asset_load::Available()) {
        if (!g_s.loaderSaid) {
            g_s.loaderSaid = true;
            UE_LOGE("class_resolve: the loader is unavailable (the game's RyRuntime plugin is absent): no class is "
                    "loaded on demand");
        }
        return {ClassState::Absent, nullptr};
    }
    if (load == Load::Budgeted && g_s.loadsThisTick > 0 && g_s.spentMs >= kBudgetMs) return {ClassState::Pending, nullptr};

    void* cls = LoadClass(name, asset->second.path);
    if (!cls) return Missing(key, className, "its asset did not load");
    if (family.acceptsClass && !family.acceptsClass(cls)) {
        UE_LOGW("class_resolve: loaded class '%ls' is not a %ls class -- refused", className, family.label);
        return Refuse(fkey);
    }
    g_s.found[fkey] = cls;
    return {ClassState::Found, cls};
}

Resolved ResolveClass(const wchar_t* className, const Family& family, Load load) {
    const Resolved r = ResolveCore(className, family, load);
    if ((r.state == ClassState::Refused || r.state == ClassState::Absent) && load != Load::LookupOnly && className)
        g_s.declined.Add(Lower(className));
    return r;
}

bool WasDeclined(const wchar_t* className) {
    return className && g_s.declined.Has(Lower(className));
}

void Tick() {
    g_s.spentMs = 0;
    g_s.loadsThisTick = 0;
}

bool LoadBudgetSpent() { return g_s.loadsThisTick > 0 && g_s.spentMs >= kBudgetMs; }

uint64_t LoadsRun() { return g_s.loadsRun; }
uint64_t LoadsDuringReplay() { return g_s.loadsDuringReplay; }
void SetReplayProbe(bool (*inReplay)()) { g_s.inReplay = inReplay; }

std::vector<std::wstring> RegistryClassNames(const wchar_t* prefix) {
    std::vector<std::wstring> out;
    if (!prefix || game_thread::IsDefinitelyOffGameThread() || !EnsureMap()) return out;
    const std::wstring want = Lower(prefix);
    for (const auto& kv : g_s.assetOf) {
        if (kv.first.compare(0, want.size(), want) != 0 || !kv.second.other.empty()) continue;
        const size_t dot = kv.second.path.rfind(L'.');
        out.push_back(kv.second.path.substr(dot + 1) + L"_C");
    }
    std::sort(out.begin(), out.end());
    return out;
}

void SetRegistryStep(bool on) { g_s.registryStep = on; }

}  // namespace ue_wrap::class_resolve
