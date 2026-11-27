// ue_wrap/engine/save_to_slot_hook.cpp -- bridges VotV_Mobile MobileSaveCommit + UGameplayStatics::SaveGameToSlot.

#include "ue_wrap/engine/save_to_slot_hook.h"

#include "CoreMinimal.h"
#include "Kismet/GameplayStatics.h"
#include "GameFramework/SaveGame.h"

#include "MobileSaveCommit.h"

#include "ue_wrap/core/hook.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/core/ue_symbol_resolver.h"

#include <atomic>
#include <cstring>
#include <string>

namespace ue_wrap::save_to_slot_hook {
namespace {

namespace R = ue_wrap::reflection;

using SaveToSlotFn = bool (*)(void* saveObject, const void* slotFString, int32_t userIndex);

SaveToSlotFn g_trampoline = nullptr;
void* g_target = nullptr;
std::atomic<bool> g_installed{false};
std::atomic<Gate> g_gate{nullptr};
std::atomic<Written> g_written[kMaxWritten]{};
thread_local bool t_inHook = false;

bool IsWorldSaveObject(void* saveObject) {
    if (!saveObject) return false;
    void* saveSlotClass = R::FindClass(L"saveSlot_C");
    if (!saveSlotClass) return false;
    void* objClass = R::ClassOf(saveObject);
    return R::IsDescendantOfAny(objClass, &saveSlotClass, 1);
}

bool EvaluateGate(void* saveObject, const std::wstring& slotName) {
    if (!IsWorldSaveObject(saveObject)) return true;
    Gate g = g_gate.load(std::memory_order_acquire);
    if (!g) return true;
    return g(saveObject, slotName.c_str());
}

void NotifyWritten(void* saveObject, const std::wstring& slotName) {
    if (!IsWorldSaveObject(saveObject)) return;
    for (int i = 0; i < kMaxWritten; ++i) {
        Written w = g_written[i].load(std::memory_order_acquire);
        if (w) w(saveObject, slotName.c_str());
    }
}

std::wstring ConvertSlotName(const TCHAR* slotName) {
    if (!slotName) return {};
    const size_t len = static_cast<size_t>(::FCString::Strlen(slotName));
    return ue_wrap::bridge::UeCharsToWide(
        reinterpret_cast<const R::UeChar*>(slotName), len);
}

bool MobileGateAdapter(::UObject* SaveObject, const TCHAR* SlotName) {
    if (t_inHook) return true;
    t_inHook = true;
    const bool allow = EvaluateGate(static_cast<void*>(SaveObject), ConvertSlotName(SlotName));
    t_inHook = false;
    return allow;
}

void MobileWrittenAdapter(::UObject* SaveObject, const TCHAR* SlotName) {
    if (t_inHook) return;
    t_inHook = true;
    NotifyWritten(static_cast<void*>(SaveObject), ConvertSlotName(SlotName));
    t_inHook = false;
}

bool SaveGameToSlotDetour(void* saveObject, const void* slotFString, int32_t userIndex) {
    if (!g_installed.load(std::memory_order_acquire) || t_inHook) {
        return g_trampoline(saveObject, slotFString, userIndex);
    }
    t_inHook = true;
    std::wstring wslot;
    if (slotFString) {
        const auto* ueStr = static_cast<const ::FString*>(slotFString);
        if (!ueStr->IsEmpty()) {
            wslot = ue_wrap::bridge::UeCharsToWide(
                reinterpret_cast<const R::UeChar*>(**ueStr),
                static_cast<size_t>(ueStr->Len()));
        }
    }
    if (!EvaluateGate(saveObject, wslot)) {
        t_inHook = false;
        return false;
    }
    const bool ok = g_trampoline(saveObject, slotFString, userIndex);
    if (ok) {
        NotifyWritten(saveObject, wslot);
    }
    t_inHook = false;
    return ok;
}

}  // namespace

bool Install() {
    if (g_installed.load(std::memory_order_acquire)) return true;
    if (!R::FindClass(L"saveSlot_C")) {
        return false;
    }

    ::SetMobileSaveGate(&MobileGateAdapter);
    ::SetMobileSaveWritten(&MobileWrittenAdapter);

    const uintptr_t addr = ue_wrap::bridge::ResolveEngineSymbol(
        "_ZN16UGameplayStatics14SaveGameToSlotEP9USaveGameRK7FStringi",
        reinterpret_cast<void*>(&::UGameplayStatics::StaticClass));
    bool hookOk = false;
    if (addr) {
        if (ue_wrap::hook::Install(reinterpret_cast<void*>(addr),
                                   reinterpret_cast<void*>(&SaveGameToSlotDetour),
                                   reinterpret_cast<void**>(&g_trampoline),
                                   /*followJmpImmune=*/true)) {
            g_target = reinterpret_cast<void*>(addr);
            hookOk = true;
            UE_LOGI("save_to_slot_hook: armed (MobileSaveCommit + UGameplayStatics @%p)", g_target);
        } else {
            UE_LOGW("save_to_slot_hook: UGameplayStatics hook failed");
        }
    } else {
        UE_LOGW("save_to_slot_hook: UGameplayStatics::SaveGameToSlot unresolved");
    }

    const bool mobileOk = ::IsMobileSaveCommitInstalled();
    if (!hookOk && !mobileOk) {
        ::SetMobileSaveGate(nullptr);
        ::SetMobileSaveWritten(nullptr);
        UE_LOGE("save_to_slot_hook: neither native hook nor MobileSaveCommit installed -- refusing arm");
        return false;
    }

    g_installed.store(true, std::memory_order_release);
    return true;
}

void Uninstall() {
    g_installed.store(false, std::memory_order_release);
    g_gate.store(nullptr, std::memory_order_release);
    for (int i = 0; i < kMaxWritten; ++i) {
        g_written[i].store(nullptr, std::memory_order_release);
    }
    ::SetMobileSaveGate(nullptr);
    ::SetMobileSaveWritten(nullptr);
    if (g_target) {
        ue_wrap::hook::Disable(g_target);
    }
}

void SetGate(Gate gate) {
    g_gate.store(gate, std::memory_order_release);
}

bool AddWritten(Written written) {
    if (!written) return false;
    for (int i = 0; i < kMaxWritten; ++i) {
        if (g_written[i].load(std::memory_order_acquire) == written) return true;
    }
    for (int i = 0; i < kMaxWritten; ++i) {
        Written expected = nullptr;
        if (g_written[i].compare_exchange_strong(expected, written, std::memory_order_release)) {
            return true;
        }
        if (expected == written) return true;
    }
    return false;
}

}  // namespace ue_wrap::save_to_slot_hook
