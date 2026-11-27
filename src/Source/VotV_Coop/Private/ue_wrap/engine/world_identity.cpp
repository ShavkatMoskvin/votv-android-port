// ue_wrap/engine/world_identity.cpp -- current UWorld identity, classification, and Outer->World walk.

#include "ue_wrap/engine/world_identity.h"

#include "CoreMinimal.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Level.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"

#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include <atomic>
#include <cstring>

namespace ue_wrap::world_identity {
namespace {

namespace GT = ue_wrap::game_thread;
namespace R = ue_wrap::reflection;

std::atomic<void*> g_currentWorld{nullptr};
std::atomic<uint8_t> g_currentKind{static_cast<uint8_t>(WorldKind::Unknown)};
std::atomic<uint32_t> g_generation{1};
unsigned long long g_lastRefreshMs = 0;
unsigned long long g_nextProbeMs = 0;

WorldKind ClassifyWorld(::UWorld* world) {
    if (!world || world->IsPendingKill() || world->bIsTearingDown) {
        return WorldKind::Unknown;
    }
    const ::FName fn = world->GetFName();
    R::FName rfn{};
    std::memcpy(&rfn, &fn, sizeof(rfn));
    if (R::NameContains(rfn, L"ntitled")) {
        return WorldKind::Gameplay;
    }
    return WorldKind::Other;
}

void* ResolveCurrentWorldOnGameThread() {
    if (!::GEngine || !::GEngine->GameViewport) return nullptr;
    ::UGameInstance* gi = ::GEngine->GameViewport->GetGameInstance();
    if (!gi) return nullptr;

    ::UWorld* resolved = nullptr;
    const TArray<::ULocalPlayer*>& players = gi->GetLocalPlayers();
    if (players.Num() > 0 && players[0]) {
        if (::APlayerController* pc = players[0]->PlayerController) {
            resolved = static_cast<::UWorld*>(WorldOf(pc));
        }
    }
    if (!resolved) {
        resolved = ::GEngine->GameViewport->GetWorld();
    }
    if (!resolved || resolved->IsPendingKill() || resolved->bIsTearingDown) {
        return nullptr;
    }
    return static_cast<void*>(resolved);
}

void RefreshIfNeeded(bool force) {
    if (!GT::IsGameThread()) return;
    const unsigned long long now = ue_wrap::bridge::MonotonicMs();
    if (!force && now - g_lastRefreshMs < 50ull) return;
    g_lastRefreshMs = now;

    void* const prev = g_currentWorld.load(std::memory_order_relaxed);
    void* const w = ResolveCurrentWorldOnGameThread();
    const WorldKind kind = ClassifyWorld(static_cast<::UWorld*>(w));
    void* const token = (kind == WorldKind::Unknown) ? nullptr : w;

    if (token != prev) {
        g_currentWorld.store(token, std::memory_order_release);
        g_currentKind.store(static_cast<uint8_t>(kind), std::memory_order_release);
        g_generation.fetch_add(1, std::memory_order_release);
    } else {
        g_currentKind.store(static_cast<uint8_t>(kind), std::memory_order_release);
    }
}

}  // namespace

void* CurrentWorld() {
    if (GT::IsGameThread()) {
        RefreshIfNeeded(/*force=*/false);
    }
    return g_currentWorld.load(std::memory_order_acquire);
}

void* WorldOf(void* obj) {
    if (!obj || !R::IsLive(obj)) return nullptr;
    ::UObject* cur = static_cast<::UObject*>(obj);
    for (int hop = 0; hop < 16 && cur; ++hop) {
        if (!R::IsLive(cur)) return nullptr;
        if (auto* w = ::Cast<::UWorld>(cur)) {
            return static_cast<void*>(w);
        }
        if (auto* lvl = ::Cast<::ULevel>(cur)) {
            return static_cast<void*>(lvl->OwningWorld);
        }
        cur = cur->GetOuter();
    }
    return nullptr;
}

WorldKind CurrentWorldKind() {
    if (GT::IsGameThread()) {
        RefreshIfNeeded(/*force=*/false);
    }
    return static_cast<WorldKind>(g_currentKind.load(std::memory_order_acquire));
}

uint32_t Generation() {
    return g_generation.load(std::memory_order_acquire);
}

bool Degraded() {
    return false;
}

void LogResolutionStateOnce() {
    static bool s_logged = false;
    if (s_logged) return;
    s_logged = true;
    UE_LOGI("world_identity: resolved natively via UEngine/UGameViewportClient/ULocalPlayer");
}

void TickProbe(void* localPawnForCompare) {
    if (!GT::IsGameThread()) return;
    const unsigned long long now = ue_wrap::bridge::MonotonicMs();
    if (now < g_nextProbeMs) return;
    g_nextProbeMs = now + 1000ull;

    RefreshIfNeeded(/*force=*/true);
    void* w = g_currentWorld.load(std::memory_order_relaxed);
    void* pw = localPawnForCompare ? WorldOf(localPawnForCompare) : nullptr;
    UE_LOGI("world_identity probe: world=%p kind=%u pawnWorld=%p",
            w, static_cast<unsigned>(CurrentWorldKind()), pw);
}

}  // namespace ue_wrap::world_identity
