// ue_wrap/core/script_fingerprint.cpp -- UE4.27 Android/ARM64 port of the flow order,
// signature line, hashes, and script_calls over script_bytecode.h using UE4 RTTI/UStruct APIs.

#include "ue_wrap/core/script_fingerprint.h"

#include "CoreMinimal.h"
#include "UObject/Class.h"
#include "UObject/EnumProperty.h"
#include "UObject/UnrealType.h"

#include "script_bytecode.h"
#include "ue_wrap/core/hot_path_guard.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/script_calls.h"
#include "ue_wrap/core/sdk_profile.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ue_wrap::script_fingerprint {
namespace R = ue_wrap::reflection;
using namespace detail;

namespace {

struct Decoded {
    std::vector<Stmt>                 stmts;
    std::unordered_map<uint32_t, int> index;
};

bool Decode(Ctx& c, const uint8_t* s, size_t n, Decoded& out, bool wantCalls) {
    if (!Scan(c, s, n, out.stmts, wantCalls)) return false;
    out.index.reserve(out.stmts.size());
    for (size_t i = 0; i < out.stmts.size(); ++i) out.index[out.stmts[i].off] = static_cast<int>(i);
    return true;
}

struct Block {
    const Decoded* d = nullptr;
    uint32_t Resolve(uint32_t off) const {
        for (size_t guard = 0; guard <= d->stmts.size(); ++guard) {
            auto it = d->index.find(off);
            if (it == d->index.end() || d->stmts[it->second].op != EX_Jump) return off;
            off = d->stmts[it->second].targets.empty() ? off : d->stmts[it->second].targets[0];
        }
        return off;
    }
};

uint32_t ResolveThunk(const void* blk, uint32_t off) { return static_cast<const Block*>(blk)->Resolve(off); }

bool IsTerminator(uint8_t op) {
    return op == EX_Jump || op == EX_Return || op == EX_EndOfScript ||
           op == EX_PopExecutionFlow || op == EX_ComputedJump;
}

struct Flow {
    std::vector<uint32_t>                  order;
    std::unordered_map<uint32_t, int>      label;
    std::unordered_map<uint32_t, uint32_t> merges;
};

Flow FlowOrder(Ctx& c, const Decoded& d, uint32_t entry) {
    const std::vector<Stmt>& stmts = d.stmts;
    Block b;
    b.d = &d;
    Flow f;
    std::vector<uint32_t> pending{b.Resolve(entry)};
    while (!pending.empty()) {
        uint32_t off = pending.back();
        pending.pop_back();
        if (f.label.count(off)) continue;
        bool havePrev = false;
        uint32_t prev = 0;
        for (;;) {
            auto it = d.index.find(off);
            if (it == d.index.end()) {
                c.Fail("code offset is not a statement", off);
                break;
            }
            if (f.label.count(off)) {
                if (havePrev) f.merges[prev] = off;
                break;
            }
            f.label[off] = static_cast<int>(f.order.size());
            f.order.push_back(off);
            const Stmt& st = stmts[it->second];
            for (size_t k = st.targets.size(); k-- > 0;) pending.push_back(b.Resolve(st.targets[k]));
            if (IsTerminator(st.op)) break;
            const size_t i = static_cast<size_t>(it->second);
            if (i + 1 >= stmts.size()) break;
            havePrev = true;
            prev = off;
            off = b.Resolve(stmts[i + 1].off);
        }
    }
    return f;
}

void RenderFlow(Ctx& c, const uint8_t* s, size_t n, const Decoded& d, uint32_t entry, std::string& text) {
    const std::vector<Stmt>& stmts = d.stmts;
    Block b;
    b.d = &d;
    Flow flow = FlowOrder(c, d, entry);
    std::unordered_map<uint32_t, int>& label = flow.label;
    for (uint32_t off : flow.order) {
        const Stmt& st = stmts[d.index.at(off)];
        text += std::to_string(label[off]) + " ";
        const Labels labels{&label, &ResolveThunk, &b};
        if (st.uberEntry >= 0) {
            text += OpName(st.op);
            text += "(o:" + ObjPath(c, st.uberFn) + ",[IntConst(@U)";
            size_t pos = off + 1 + sizeof(void*) + 5;
            while (pos && pos < n && s[pos] != EX_EndFunctionParms) {
                text += ",";
                pos = RenderExpr(c, s, n, pos, labels, text);
            }
            text += "])";
        } else {
            RenderExpr(c, s, n, off, labels, text);
        }
        auto m = flow.merges.find(off);
        if (m != flow.merges.end()) text += " >@" + std::to_string(label[m->second]);
        text += "\n";
    }
}

std::string TypeText(Ctx& c, const ::FField* f, int depth) {
    if (!f) return {};
    const ::FFieldClass* fc = f->GetClass();
    std::string type;
    if (fc) {
        const ::FName n = fc->GetFName();
        R::FName rn{};
        std::memcpy(&rn, &n, sizeof(rn));
        type = c.names->Of(rn.ComparisonIndex, static_cast<uint32_t>(rn.Number));
    }
    if (depth > 4) return type;
    auto obj = [&](const ::UObject* o) {
        if (o) type += ":" + ObjPath(c, const_cast<::UObject*>(o));
    };
    auto inner = [&](const ::FField* p) {
        return p ? TypeText(c, p, depth + 1) : std::string("-");
    };
    if (const auto* op = ::CastField<const ::FObjectPropertyBase>(f)) {
        obj(op->PropertyClass);
    } else if (const auto* ip = ::CastField<const ::FInterfaceProperty>(f)) {
        obj(ip->InterfaceClass);
    } else if (const auto* sp = ::CastField<const ::FStructProperty>(f)) {
        obj(sp->Struct);
    } else if (const auto* bp = ::CastField<const ::FByteProperty>(f)) {
        obj(bp->Enum);
    } else if (const auto* ep = ::CastField<const ::FEnumProperty>(f)) {
        obj(ep->GetEnum());
    } else if (const auto* dp = ::CastField<const ::FDelegateProperty>(f)) {
        obj(dp->SignatureFunction);
    } else if (const auto* mp = ::CastField<const ::FMulticastDelegateProperty>(f)) {
        obj(mp->SignatureFunction);
    } else if (const auto* ap = ::CastField<const ::FArrayProperty>(f)) {
        type += "<" + inner(ap->Inner) + ">";
    } else if (const auto* setp = ::CastField<const ::FSetProperty>(f)) {
        type += "<" + inner(setp->ElementProp) + ">";
    } else if (const auto* mapp = ::CastField<const ::FMapProperty>(f)) {
        type += "<" + inner(mapp->KeyProp) + "," + inner(mapp->ValueProp) + ">";
    }
    return type;
}

std::string SigLine(Ctx& c, void* fn) {
    std::string out = "sig(";
    bool first = true;
    const auto* st = static_cast<const ::UStruct*>(fn);
    ::FField* f = st ? st->ChildProperties : nullptr;
    for (int guard = 0; f && guard < 512; ++guard, f = f->Next) {
        const auto* prop = ::CastField<const ::FProperty>(f);
        if (!prop) continue;
        const uint64_t flags = static_cast<uint64_t>(prop->PropertyFlags);
        if (!(flags & CPF_Parm)) continue;
        if (!first) out += ",";
        first = false;
        out += FieldName(c, f) + ":";
        if (flags & CPF_ConstParm) out += 'C';
        if (flags & CPF_Parm) out += 'P';
        if (flags & CPF_OutParm) out += 'O';
        if (flags & CPF_ReturnParm) out += 'R';
        if (flags & CPF_ReferenceParm) out += 'F';
        out += ":" + TypeText(c, f, 0);
    }
    return out + ")\n";
}

struct PassCache {
    std::unordered_map<const uint8_t*, std::pair<size_t, Decoded>> scans;
    NameCache                                                      names;
    std::unordered_map<void*, Result>                              results;
};
PassCache* g_pass = nullptr;

const Decoded* DecodeCached(Ctx& c, const uint8_t* s, size_t n, Decoded& local) {
    if (g_pass) {
        auto it = g_pass->scans.find(s);
        if (it != g_pass->scans.end() && it->second.first == n) return &it->second.second;
    }
    if (!Decode(c, s, n, local, /*wantCalls=*/false)) return nullptr;
    if (!g_pass) return &local;
    auto& e = g_pass->scans[s];
    e.first = n;
    e.second = std::move(local);
    return &e.second;
}

struct Entry {
    std::string stubName;
    uint32_t    entry;
};

bool UberEntries(Ctx& c, void* ubergraphFn, std::vector<Entry>& out) {
    out.clear();
    void* clsObj = R::OuterOf(ubergraphFn);
    if (!clsObj || !R::IsLive(clsObj)) return false;
    const auto* cls = static_cast<const ::UStruct*>(clsObj);
    ::UField* f = cls->Children;
    for (int guard = 0; f && guard < 4096; ++guard, f = f->Next) {
        if (f == ubergraphFn) continue;
        const auto* st = ::Cast<const ::UStruct>(f);
        if (!st) continue;
        const uint8_t* ss = st->Script.GetData();
        const int32_t sn = st->Script.Num();
        if (!ss || sn <= 0) continue;
        Ctx probe;
        probe.names = c.names;
        Decoded probeOwn;
        const Decoded* pd = DecodeCached(probe, ss, static_cast<size_t>(sn), probeOwn);
        if (!pd) {
            c.Fail("a function of the ubergraph's class does not decode", 0);
            return false;
        }
        for (const Stmt& x : pd->stmts) {
            if (x.uberFn == ubergraphFn) {
                const R::FName& nm = R::NameOf(f);
                out.push_back({c.names->Of(nm.ComparisonIndex, static_cast<uint32_t>(nm.Number)),
                               static_cast<uint32_t>(x.uberEntry)});
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const Entry& a, const Entry& b) {
        return a.stubName != b.stubName ? a.stubName < b.stubName : a.entry < b.entry;
    });
    return true;
}

bool Build(void* fn, Result& r, Ctx& c) {
    if (!fn || !R::IsLive(fn)) return false;
    const auto* ufn = ::Cast<const ::UFunction>(static_cast<const ::UObject*>(fn));
    if (!ufn) return false;
    r.text = SigLine(c, fn);
    if (ufn->HasAnyFunctionFlags(FUNC_Native)) {
        r.native = true;
        return true;
    }
    const uint8_t* s = ufn->Script.GetData();
    const int32_t n = ufn->Script.Num();
    if (!s || n <= 0) return true;
    Decoded own;
    const bool uber = IsUbergraph(c, fn);
    const Decoded* decoded = DecodeCached(c, s, static_cast<size_t>(n), own);
    if (!decoded) return true;
    const std::vector<Stmt>& stmts = decoded->stmts;
    if (uber) {
        std::vector<Entry> entries;
        if (!UberEntries(c, fn, entries)) return true;
        for (const Entry& e : entries) {
            r.text += "== entry " + e.stubName + " ==\n";
            c.locals.clear();
            RenderFlow(c, s, static_cast<size_t>(n), *decoded, e.entry, r.text);
        }
        return true;
    }
    RenderFlow(c, s, static_cast<size_t>(n), *decoded, 0, r.text);
    for (const Stmt& st : stmts) {
        if (st.uberEntry < 0 || !st.uberFn || !R::IsLive(st.uberFn)) continue;
        const auto* ustruct = ::Cast<const ::UStruct>(static_cast<const ::UObject*>(st.uberFn));
        const uint8_t* us = ustruct ? ustruct->Script.GetData() : nullptr;
        const int32_t un = ustruct ? ustruct->Script.Num() : 0;
        Decoded local;
        const Decoded* ust = us && un > 0 ? DecodeCached(c, us, static_cast<size_t>(un), local) : nullptr;
        if (!ust) {
            c.Fail("ubergraph does not decode", 0);
            return true;
        }
        r.text += "== " + ObjPath(c, st.uberFn) + " ==\n";
        RenderFlow(c, us, static_cast<size_t>(un), *ust, static_cast<uint32_t>(st.uberEntry), r.text);
    }
    return true;
}

bool ListCalls(void* fn, std::vector<script_calls::CallSite>& out, Ctx& c) {
    if (!fn || !R::IsLive(fn)) return false;
    const auto* ufn = ::Cast<const ::UFunction>(static_cast<const ::UObject*>(fn));
    if (!ufn) return false;
    if (ufn->HasAnyFunctionFlags(FUNC_Native)) return true;
    const uint8_t* s = ufn->Script.GetData();
    const int32_t n = ufn->Script.Num();
    if (!s || n <= 0) return true;
    Decoded d;
    if (!Decode(c, s, static_cast<size_t>(n), d, /*wantCalls=*/true)) return false;
    std::unordered_set<uint32_t> listed;
    const auto list = [&](uint32_t entry) {
        const Flow flow = FlowOrder(c, d, entry);
        for (uint32_t off : flow.order) {
            if (!listed.insert(off).second) continue;
            const std::vector<script_calls::CallSite>& calls = d.stmts[d.index.at(off)].calls;
            out.insert(out.end(), calls.begin(), calls.end());
        }
    };
    if (IsUbergraph(c, fn)) {
        std::vector<Entry> entries;
        if (!UberEntries(c, fn, entries)) return false;
        for (const Entry& e : entries) list(e.entry);
    } else {
        list(0);
    }
    return c.problem.empty();
}

}  // namespace

Result SignatureOf(void* ufunction) {
    UE_ASSERT_GAME_THREAD("script_fingerprint::SignatureOf");
    Result r;
    Ctx c;
    if (g_pass) c.names = &g_pass->names;
    if (!ufunction || !R::IsLive(ufunction)) {
        r.problem = ufunction ? "dead function" : "null function";
        return r;
    }
    r.text = SigLine(c, ufunction);
    r.ok = true;
    r.hash = r.sigHash = Fnv1a64(r.text);
    return r;
}

void BeginPass() {
    UE_ASSERT_GAME_THREAD("script_fingerprint::BeginPass");
    delete g_pass;
    g_pass = new PassCache;
}

void EndPass() {
    UE_ASSERT_GAME_THREAD("script_fingerprint::EndPass");
    delete g_pass;
    g_pass = nullptr;
}

std::string PathOf(void* uobject) {
    UE_ASSERT_GAME_THREAD("script_fingerprint::PathOf");
    Ctx c;
    if (g_pass) c.names = &g_pass->names;
    return (uobject && R::IsLive(uobject)) ? ObjPath(c, uobject) : std::string();
}

Result Of(void* ufunction) {
    UE_ASSERT_GAME_THREAD("script_fingerprint::Of");
    Result r;
    if (!ufunction || !R::IsLive(ufunction)) {
        r.problem = ufunction ? "dead function" : "null function";
        return r;
    }
    if (g_pass) {
        auto it = g_pass->results.find(ufunction);
        if (it != g_pass->results.end()) return it->second;
    }
    Ctx c;
    if (g_pass) c.names = &g_pass->names;
    if (!Build(ufunction, r, c)) {
        r.problem = "fault while reading the function";
        r.text.clear();
        return r;
    }
    r.problem = c.problem;
    r.ok = c.problem.empty();
    r.hash = Fnv1a64(r.text);
    const size_t sigEnd = r.text.find('\n');
    r.sigHash = Fnv1a64(r.text.substr(0, sigEnd == std::string::npos ? r.text.size() : sigEnd + 1));
    r.bodyHash = Fnv1a64(sigEnd == std::string::npos ? std::string() : r.text.substr(sigEnd + 1));
    if (g_pass) g_pass->results.emplace(ufunction, r);
    return r;
}

}  // namespace ue_wrap::script_fingerprint

namespace ue_wrap::script_calls {

bool EnumerateCalls(void* ufunction, std::vector<CallSite>& out) {
    UE_ASSERT_GAME_THREAD("script_calls::EnumerateCalls");
    namespace F = ue_wrap::script_fingerprint;
    out.clear();
    if (!ufunction || !ue_wrap::reflection::IsLive(ufunction)) return false;
    F::detail::Ctx c;
    if (F::g_pass) c.names = &F::g_pass->names;
    if (!F::ListCalls(ufunction, out, c)) {
        out.clear();
        return false;
    }
    return true;
}

bool SameCallee(const CallSite& site, void* ufunction) {
    if (!ufunction) return false;
    if (script_fingerprint::detail::IsNameCallOp(site.op)) {
        const ue_wrap::reflection::FName& n = ue_wrap::reflection::NameOf(ufunction);
        return static_cast<uint32_t>(n.ComparisonIndex) == site.nameComparisonIndex &&
               static_cast<uint32_t>(n.Number) == site.nameNumber;
    }
    return site.callee == ufunction;
}

namespace {

namespace F = ue_wrap::script_fingerprint;

bool HasLocalRead(const CallSite& site, const wchar_t* localName) {
    F::detail::Ctx c;
    if (F::g_pass) c.names = &F::g_pass->names;
    const size_t want = std::wcslen(localName);
    for (uint8_t i = 0; i < site.localCount && i < std::size(site.locals); ++i) {
        if (!site.locals[i]) continue;
        const std::string have = F::detail::FieldName(c, site.locals[i]);
        if (have.size() != want) continue;
        bool same = true;
        for (size_t k = 0; same && k < want; ++k) {
            wchar_t ch = localName[k];
            if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
            same = static_cast<wchar_t>(static_cast<unsigned char>(have[k])) == ch;
        }
        if (same) return true;
    }
    return false;
}

}  // namespace

bool CallHasLocal(const CallSite& site, const wchar_t* localName) {
    UE_ASSERT_GAME_THREAD("script_calls::CallHasLocal");
    if (!localName) return false;
    const bool found = HasLocalRead(site, localName);
    if (!found && site.localsTruncated) {
        static std::atomic<bool> said{false};
        if (!said.exchange(true, std::memory_order_relaxed)) {
            UE_LOGI("script_calls: CallHasLocal asked of a call with more locals than it stores; false is not known");
        }
    }
    return found;
}

}  // namespace ue_wrap::script_calls
