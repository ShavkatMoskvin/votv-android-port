// ue_wrap/core/script_loop.cpp -- locates GNatives and ProcessLocalScriptFunction on Android ARM64.

#include "ue_wrap/core/script_loop.h"

#include "CoreMinimal.h"
#include "UObject/Script.h"
#include "UObject/UObjectGlobals.h"

#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_symbol_resolver.h"

#if !defined(_WIN32)
  #include <dlfcn.h>
#endif

namespace ue_wrap::script_loop {
namespace {

bool AddrInEngineModule(uintptr_t addr) {
    if (addr == 0) return false;
#if defined(_WIN32)
    return true;
#else
    Dl_info engineInfo{};
    if (::dladdr(reinterpret_cast<const void*>(&::StaticFindObjectFast), &engineInfo) == 0 ||
        !engineInfo.dli_fbase) {
        return true;
    }
    Dl_info symInfo{};
    if (::dladdr(reinterpret_cast<const void*>(addr), &symInfo) == 0) {
        return false;
    }
    return symInfo.dli_fbase == engineInfo.dli_fbase;
#endif
}

uintptr_t ResolveProcessLocalScriptFunction() {
    static const uintptr_t s_addr = ue_wrap::bridge::ResolveEngineSymbol(
        "_Z26ProcessLocalScriptFunctionP7UObjectR6FFramePv",
        reinterpret_cast<void*>(&::StaticFindObjectFast));
    return s_addr;
}

}  // namespace

std::uintptr_t* ResolveGNatives() {
    static std::uintptr_t* const s_gnatives = reinterpret_cast<std::uintptr_t*>(
        ue_wrap::bridge::ResolveEngineSymbol(
            "GNatives",
            reinterpret_cast<void*>(&::StaticFindObjectFast)));
    return s_gnatives;
}

bool TableFilled(const std::uintptr_t* gnatives) {
    if (!gnatives) return false;
    int valid = 0;
    for (int i = 0; i < 256; ++i) {
        if (gnatives[i] != 0 && AddrInEngineModule(gnatives[i])) {
            ++valid;
        }
    }
    return valid >= 200;
}

std::uintptr_t ByCode(std::uintptr_t /*gnatives*/, int& candidates) {
    const std::uintptr_t addr = ResolveProcessLocalScriptFunction();
    candidates = addr ? 1 : 0;
    return addr;
}

std::uintptr_t ByHandlers(const std::uintptr_t* gnatives, std::uintptr_t& virt, std::uintptr_t& fin) {
    virt = 0;
    fin = 0;
    if (!TableFilled(gnatives)) return 0;
    const std::uintptr_t addr = ResolveProcessLocalScriptFunction();
    if (!addr) return 0;
    virt = addr;
    fin = addr;
    return addr;
}

}  // namespace ue_wrap::script_loop
