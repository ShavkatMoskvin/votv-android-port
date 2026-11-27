// ue_wrap/core/arm64_hook.cpp -- Android AArch64 inline detour backend implementing ue_wrap::hook.
//
// Uses a 16-byte absolute branch patch at function entry:
//   ldr x16, #8    (0x58000050)
//   br  x16        (0xD61F0200)
//   .quad target   (8 bytes)
// Each installed hook receives its own 4 KB W^X-compliant trampoline page (written RW, then
// locked RX, never modified or unmapped after creation) containing the 4 validated
// position-independent prologue instructions followed by a 16-byte jump back to target + 16.

#include "ue_wrap/core/hook.h"

#include "ue_wrap/core/log.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <mutex>

#if !defined(_WIN32)
  #include <sys/mman.h>
  #include <unistd.h>
#endif

namespace ue_wrap::hook {
namespace {

constexpr int kPatchBytes = 16;
constexpr int kMaxHooks = 32;

struct HookEntry {
    void* target = nullptr;
    void* detour = nullptr;
    void* trampoline = nullptr;
    size_t trampPageSize = 0;
    uint8_t origBytes[kPatchBytes]{};
    uint8_t detourBytes[kPatchBytes]{};
    bool followJmpImmune = false;
    bool enabled = false;
};

std::mutex g_hookMutex;
HookEntry g_hooks[kMaxHooks]{};
int g_hookCount = 0;
bool g_inited = false;
std::atomic<bool> g_shuttingDown{false};

void BuildBranch16(uint8_t out[kPatchBytes], void* dst) {
    const uint32_t ldrX16 = 0x58000050u;  // ldr x16, .+8
    const uint32_t brX16  = 0xD61F0200u;  // br x16
    const uint64_t addr   = reinterpret_cast<uintptr_t>(dst);
    std::memcpy(out + 0, &ldrX16, 4);
    std::memcpy(out + 4, &brX16, 4);
    std::memcpy(out + 8, &addr, 8);
}

bool IsPositionIndependentArm64Insn(uint32_t insn) {
    // Reject PC-relative branches and PC-relative literal/page loads when stealing prologues.
    if ((insn & 0x7C000000u) == 0x14000000u) return false;  // B / BL
    if ((insn & 0xFF000010u) == 0x54000000u) return false;  // B.cond
    if ((insn & 0x7E000000u) == 0x34000000u) return false;  // CBZ / CBNZ
    if ((insn & 0x7E000000u) == 0x36000000u) return false;  // TBZ / TBNZ
    if ((insn & 0x1F000000u) == 0x10000000u) return false;  // ADR / ADRP
    if ((insn & 0x3B000000u) == 0x18000000u) return false;  // LDR (literal) / LDRSW (literal)
    if ((insn & 0xFF000000u) == 0xD8000000u) return false;  // PRFM (literal)
    return true;
}

#if !defined(_WIN32)
size_t SystemPageSize() {
    static const size_t kPage = []() -> size_t {
        const long p = ::sysconf(_SC_PAGESIZE);
        return (p > 0) ? static_cast<size_t>(p) : 4096u;
    }();
    return kPage;
}

bool WriteCodeBytes(void* target, const uint8_t bytes[kPatchBytes]) {
    const size_t pageSize = SystemPageSize();
    const uintptr_t addr = reinterpret_cast<uintptr_t>(target);
    const uintptr_t pageStart = addr & ~(pageSize - 1);
    const uintptr_t pageEnd = (addr + kPatchBytes + pageSize - 1) & ~(pageSize - 1);
    const size_t span = static_cast<size_t>(pageEnd - pageStart);

    if (::mprotect(reinterpret_cast<void*>(pageStart), span,
                   PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        UE_LOGE("arm64_hook: mprotect(%p, %zu, RWX) failed errno=%d (%s) -- refusing non-executable .text fallback",
                reinterpret_cast<void*>(pageStart), span, errno, std::strerror(errno));
        return false;
    }

    std::memcpy(target, bytes, kPatchBytes);
    __builtin___clear_cache(static_cast<char*>(target),
                            static_cast<char*>(target) + kPatchBytes);

    if (::mprotect(reinterpret_cast<void*>(pageStart), span, PROT_READ | PROT_EXEC) != 0) {
        UE_LOGW("arm64_hook: mprotect(%p, %zu, RX) restore failed errno=%d (%s)",
                reinterpret_cast<void*>(pageStart), span, errno, std::strerror(errno));
    }
    return true;
}

void* AllocateTrampoline(const uint8_t orig[kPatchBytes], void* resumeAddr, size_t& outPageSize) {
    const size_t pageSize = SystemPageSize();
    void* mem = ::mmap(nullptr, pageSize, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        UE_LOGE("arm64_hook: mmap trampoline failed errno=%d (%s)", errno, std::strerror(errno));
        return nullptr;
    }
    auto* buf = static_cast<uint8_t*>(mem);
    std::memcpy(buf, orig, kPatchBytes);
    BuildBranch16(buf + kPatchBytes, resumeAddr);
    __builtin___clear_cache(reinterpret_cast<char*>(buf), reinterpret_cast<char*>(buf) + 32);
    if (::mprotect(mem, pageSize, PROT_READ | PROT_EXEC) != 0) {
        UE_LOGE("arm64_hook: mprotect trampoline RX failed errno=%d (%s)", errno, std::strerror(errno));
        ::munmap(mem, pageSize);
        return nullptr;
    }
    outPageSize = pageSize;
    return mem;
}
#endif

HookEntry* FindEntryLocked(void* target) {
    for (int i = 0; i < g_hookCount; ++i) {
        if (g_hooks[i].target == target) return &g_hooks[i];
    }
    return nullptr;
}

}  // namespace

bool Init() {
    std::lock_guard<std::mutex> lk(g_hookMutex);
    g_inited = true;
    return true;
}

bool Install(void* target, void* detour, void** trampoline, bool followJmpImmune) {
    if (!target || !detour || !trampoline) return false;
#if defined(_WIN32)
    (void)followJmpImmune;
    return false;
#else
    std::lock_guard<std::mutex> lk(g_hookMutex);
    if (!g_inited) g_inited = true;
    if (g_shuttingDown.load(std::memory_order_acquire)) return false;

    if (HookEntry* existing = FindEntryLocked(target)) {
        *trampoline = existing->trampoline;
        std::atomic_thread_fence(std::memory_order_release);
        if (!existing->enabled) {
            if (!WriteCodeBytes(existing->target, existing->detourBytes)) {
                return false;
            }
            existing->enabled = true;
        }
        return true;
    }
    if (g_hookCount >= kMaxHooks) {
        UE_LOGE("arm64_hook: hook table full (%d)", kMaxHooks);
        return false;
    }

    uint8_t orig[kPatchBytes]{};
    std::memcpy(orig, target, kPatchBytes);
    for (int i = 0; i < 4; ++i) {
        uint32_t insn = 0;
        std::memcpy(&insn, orig + i * 4, 4);
        if (!IsPositionIndependentArm64Insn(insn)) {
            UE_LOGE("arm64_hook: non-PIC prologue insn[%d]=0x%08x at %p -- refusing install",
                    i, insn, target);
            return false;
        }
    }

    size_t trampSize = 0;
    void* tramp = AllocateTrampoline(orig, static_cast<uint8_t*>(target) + kPatchBytes, trampSize);
    if (!tramp) return false;

    HookEntry& e = g_hooks[g_hookCount];
    e.target = target;
    e.detour = detour;
    e.trampoline = tramp;
    e.trampPageSize = trampSize;
    std::memcpy(e.origBytes, orig, kPatchBytes);
    BuildBranch16(e.detourBytes, detour);
    e.followJmpImmune = followJmpImmune;

    // Publish trampoline before patching target so concurrent first callers jump validly.
    *trampoline = tramp;
    std::atomic_thread_fence(std::memory_order_release);

    if (!WriteCodeBytes(target, e.detourBytes)) {
        *trampoline = nullptr;
        ::munmap(tramp, trampSize);
        return false;
    }
    e.enabled = true;
    ++g_hookCount;
    UE_LOGI("arm64_hook: installed target=%p detour=%p tramp=%p (followJmp=%d)",
            target, detour, tramp, followJmpImmune ? 1 : 0);
    return true;
#endif
}

bool VerifyEntries(const char* when) {
    std::lock_guard<std::mutex> lk(g_hookMutex);
    bool allOk = true;
    int checked = 0;
    int changed = 0;
    for (int i = 0; i < g_hookCount; ++i) {
        const HookEntry& e = g_hooks[i];
        if (!e.followJmpImmune || !e.enabled) continue;
        ++checked;
        if (std::memcmp(e.target, e.detourBytes, kPatchBytes) != 0) {
            ++changed;
            allOk = false;
            UE_LOGE("arm64_hook: entry at %p changed since install (%s)", e.target, when ? when : "");
        }
    }
    UE_LOGI("arm64_hook: VerifyEntries(%s) checked=%d changed=%d",
            when ? when : "", checked, changed);
    return allOk;
}

bool Disable(void* target) {
    if (!target) return false;
#if defined(_WIN32)
    return false;
#else
    std::lock_guard<std::mutex> lk(g_hookMutex);
    HookEntry* e = FindEntryLocked(target);
    if (!e) return false;
    if (!e->enabled) return true;
    if (!WriteCodeBytes(e->target, e->origBytes)) return false;
    e->enabled = false;
    return true;
#endif
}

bool Enable(void* target) {
    if (!target) return false;
#if defined(_WIN32)
    return false;
#else
    std::lock_guard<std::mutex> lk(g_hookMutex);
    HookEntry* e = FindEntryLocked(target);
    if (!e) return false;
    if (e->enabled) return true;
    if (!WriteCodeBytes(e->target, e->detourBytes)) return false;
    e->enabled = true;
    if (g_shuttingDown.load(std::memory_order_acquire)) {
        WriteCodeBytes(e->target, e->origBytes);
        e->enabled = false;
        return false;
    }
    return true;
#endif
}

void Shutdown() {
    std::lock_guard<std::mutex> lk(g_hookMutex);
    g_shuttingDown.store(true, std::memory_order_release);
#if !defined(_WIN32)
    for (int i = g_hookCount - 1; i >= 0; --i) {
        HookEntry& e = g_hooks[i];
        if (e.enabled && e.target) {
            WriteCodeBytes(e.target, e.origBytes);
            e.enabled = false;
        }
    }
#endif
}

}  // namespace ue_wrap::hook
