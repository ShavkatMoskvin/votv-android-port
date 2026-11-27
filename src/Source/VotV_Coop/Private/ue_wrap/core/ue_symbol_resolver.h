// ue_wrap/core/ue_symbol_resolver.h -- shared dynamic symbol lookup inside libUE4.so.

#pragma once

#include <cstdint>

#if !defined(_WIN32)
  #include <dlfcn.h>
#endif

namespace ue_wrap::bridge {

inline uintptr_t ResolveEngineSymbol(const char* mangledName, void* anchorInSameModule) {
    if (!mangledName) return 0;
#if defined(_WIN32)
    (void)anchorInSameModule;
    return 0;
#else
    if (anchorInSameModule) {
        Dl_info info{};
        if (::dladdr(anchorInSameModule, &info) != 0 && info.dli_fname) {
            void* handle = ::dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_LAZY);
            if (!handle) handle = ::dlopen(info.dli_fname, RTLD_LAZY);
            if (handle) {
                void* sym = ::dlsym(handle, mangledName);
                ::dlclose(handle);
                if (sym) return reinterpret_cast<uintptr_t>(sym);
            }
        }
    }
    void* defSym = ::dlsym(RTLD_DEFAULT, mangledName);
    return reinterpret_cast<uintptr_t>(defSym);
#endif
}

}  // namespace ue_wrap::bridge
