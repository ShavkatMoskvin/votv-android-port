// ue_wrap/core/hot_path_guard.cpp -- portable caller-RVA + thread-id lookup for hot_path_guard.h.

#include "ue_wrap/core/hot_path_guard.h"

#include "ue_wrap/core/ue_bridge.h"

#if !defined(_WIN32)
  #include <dlfcn.h>
#endif

namespace ue_wrap::hot_path {

unsigned long long CallerRva(const void* returnAddress) {
    if (!returnAddress) return 0;
#if defined(_WIN32)
    HMODULE mod = nullptr;
    if (!::GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            static_cast<LPCWSTR>(returnAddress), &mod)) {
        return 0;
    }
    return reinterpret_cast<uintptr_t>(returnAddress) - reinterpret_cast<uintptr_t>(mod);
#else
    Dl_info info{};
    if (::dladdr(returnAddress, &info) != 0 && info.dli_fbase) {
        return static_cast<unsigned long long>(
            reinterpret_cast<uintptr_t>(returnAddress) -
            reinterpret_cast<uintptr_t>(info.dli_fbase));
    }
    return static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(returnAddress));
#endif
}

unsigned long CurrentThreadId() {
    return ue_wrap::bridge::CurrentThreadIdUL();
}

}  // namespace ue_wrap::hot_path
