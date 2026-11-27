// ue_wrap/engine/actor_end_play.cpp -- detour on AActor::EndPlay via Android ARM64 inline hook.

#include "ue_wrap/engine/actor_end_play.h"

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/hook.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/ue_symbol_resolver.h"

#include <atomic>
#include <cstdint>
#include <mutex>

namespace ue_wrap::actor_end_play {
namespace {

using EndPlayFn = void (*)(void* actor, uint8_t reason);

EndPlayFn g_trampoline = nullptr;
void* g_target = nullptr;
std::atomic<bool> g_installed{false};

std::mutex g_sinkMutex;
Sink g_sinks[kMaxSinks]{};
std::atomic<int> g_sinkCount{0};

std::atomic<unsigned long long> g_seen{0};
std::atomic<unsigned long long> g_offGT{0};

void EndPlayDetour(void* actor, uint8_t reason) {
    if (!g_installed.load(std::memory_order_acquire) || !actor) {
        g_trampoline(actor, reason);
        return;
    }
    if (!HasBegunPlay(actor)) {
        g_trampoline(actor, reason);
        return;
    }
    if (!ue_wrap::game_thread::IsGameThread()) {
        g_offGT.fetch_add(1, std::memory_order_relaxed);
        g_trampoline(actor, reason);
        return;
    }

    g_seen.fetch_add(1, std::memory_order_relaxed);
    const int n = g_sinkCount.load(std::memory_order_acquire);
    const Reason r = static_cast<Reason>(reason);
    for (int i = 0; i < n; ++i) {
        if (Sink cb = g_sinks[i]) {
            cb(actor, r);
        }
    }
    g_trampoline(actor, reason);
}

}  // namespace

bool HasBegunPlay(const void* actor) {
    if (!actor) return false;
    return static_cast<const ::AActor*>(actor)->HasActorBegunPlay();
}

bool Patch() {
    if (g_target) return true;
    const uintptr_t addr = ue_wrap::bridge::ResolveEngineSymbol(
        "_ZN6AActor7EndPlayEN14EEndPlayReason4TypeE",
        reinterpret_cast<void*>(&::AActor::StaticClass));
    if (!addr) {
        UE_LOGE("actor_end_play::Patch: AActor::EndPlay symbol unresolved");
        return false;
    }
    if (!ue_wrap::hook::Install(reinterpret_cast<void*>(addr),
                                reinterpret_cast<void*>(&EndPlayDetour),
                                reinterpret_cast<void**>(&g_trampoline),
                                /*followJmpImmune=*/true)) {
        UE_LOGE("actor_end_play::Patch: hook::Install failed");
        return false;
    }
    g_target = reinterpret_cast<void*>(addr);
    UE_LOGI("actor_end_play::Patch: hooked AActor::EndPlay @%p (tramp=%p)",
            g_target, reinterpret_cast<void*>(g_trampoline));
    return true;
}

bool Install() {
    if (g_installed.load(std::memory_order_acquire)) return true;
    if (!g_target && !Patch()) return false;
    if (!ue_wrap::hook::Enable(g_target)) return false;
    g_installed.store(true, std::memory_order_release);
    UE_LOGI("actor_end_play::Install: armed");
    return true;
}

void Uninstall() {
    g_installed.store(false, std::memory_order_release);
    if (g_target) {
        ue_wrap::hook::Disable(g_target);
    }
}

bool IsInstalled() {
    return g_installed.load(std::memory_order_acquire);
}

bool AddSink(Sink sink) {
    if (!sink) return false;
    std::lock_guard<std::mutex> lk(g_sinkMutex);
    const int n = g_sinkCount.load(std::memory_order_relaxed);
    for (int i = 0; i < n; ++i) {
        if (g_sinks[i] == sink) return true;
    }
    if (n >= kMaxSinks) return false;
    g_sinks[n] = sink;
    g_sinkCount.store(n + 1, std::memory_order_release);
    return true;
}

Stats GetStats() {
    return Stats{
        g_seen.load(std::memory_order_relaxed),
        g_offGT.load(std::memory_order_relaxed),
    };
}

}  // namespace ue_wrap::actor_end_play
