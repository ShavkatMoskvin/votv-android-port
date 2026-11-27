// VotVCoopModule.cpp -- UE4 runtime module lifecycle, Phase 2C coop session driver & console commands.

#include "VotVCoopModule.h"

#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleManager.h"
#include "UObject/UObjectGlobals.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/build_trust/build_trust.h"
#include "coop/comms/chat_feed.h"
#include "coop/comms/chat_sync.h"
#include "coop/comms/peer_action_feed.h"
#include "coop/config/config.h"
#include "coop/element/death_seam.h"
#include "coop/element/element_deleter.h"
#include "coop/element/intent_authority.h"
#include "coop/element/portable_identity.h"
#include "coop/dispatch/event_feed.h"
#include "coop/items/player_inventory_sync.h"
#include "coop/moderation/ban_list.h"
#include "coop/moderation/moderation.h"
#include "coop/moderation/seen_players.h"
#include "coop/net/connect_history.h"
#include "coop/net/end_reason.h"
#include "coop/net/link_kind.h"
#include "coop/net/lobby_password.h"
#include "coop/net/peer_admission.h"
#include "coop/net/peer_identity.h"
#include "coop/net/session.h"
#include "coop/net/signaling_proof.h"
#include "coop/net/stream_slot.h"
#include "coop/net/upnp_mapper.h"
#include "coop/player/local_body.h"
#include "coop/player/local_streams.h"
#include "coop/player/movement_ledger.h"
#include "coop/player/nameplate.h"
#include "coop/player/nick_color.h"
#include "coop/player/nickname_arbiter.h"
#include "coop/player/players_registry.h"
#include "coop/player/roster.h"
#include "coop/player/shelter_spot.h"
#include "coop/props/prop_snapshot.h"
#include "coop/save/save_guard.h"
#include "coop/save/save_transfer.h"
#include "coop/server_profile/server_profile.h"
#include "coop/session/join_beacon.h"
#include "coop/session/join_progress.h"
#include "coop/session/net_pump.h"
#include "coop/session/player_handshake.h"
#include "coop/session/rig_ready.h"
#include "coop/session/server_settings_sync.h"
#include "coop/session/session_manager.h"
#include "coop/session/shutdown.h"
#include "coop/session/subsystems.h"
#include "coop/session/teleport_client.h"
#include "coop/session/world_load_episode.h"
#include "coop/text/case_fold.h"
#include "coop/text/novelty_ledger.h"
#include "coop/text/repertoire.h"
#include "coop/text/utf8_codec.h"
#include "coop/version.h"
#include "l10n/l10n.h"
#include "ui/coop_touch_ui.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/hook.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/core/uobject_listeners.h"
#include "ue_wrap/engine/actor_end_play.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/engine_save.h"
#include "ue_wrap/engine/save_to_slot_hook.h"
#include "ue_wrap/engine/world_identity.h"

#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

DEFINE_LOG_CATEGORY_STATIC(LogVotVCoop, Log, All);

namespace {

bool g_substrateInstalled = false;
bool g_bootCleaned = false;
bool g_sessionBound = false;
bool g_bootSelftestsRan = false;
bool g_inBackground = false;
uint64_t g_backgroundAtMs = 0;
TUniquePtr<coop::net::Session> g_session;
std::vector<IConsoleObject*> g_consoleCmds;
FDelegateHandle g_tickerHandle;
FDelegateHandle g_willDeactivateHandle;
FDelegateHandle g_willEnterBackgroundHandle;
FDelegateHandle g_hasEnteredForegroundHandle;
FDelegateHandle g_preLoadMapHandle;
std::mutex g_lobbyEndMu;
std::thread g_lobbyEndThread;

enum class EClientBootPhase : uint8_t {
    Idle = 0,
    WaitingTransfer,
    WaitingProfile,
    LeavingOldWorld,
    LoadingWorld,
    Done,
};

struct ClientBootState {
    EClientBootPhase phase = EClientBootPhase::Idle;
    uint64_t waitStartMs = 0;
    bool useSave = false;
    bool mustLeaveGameplay = false;
    int gameMode = 0;
    std::wstring slotName;
    uint64_t lastLoadAttemptMs = 0;
    int loadAttempts = 0;
} g_clientBoot;

enum class EHostBootPhase : uint8_t {
    Idle = 0,
    LeavingOldWorld,
    DispatchingWorld,
    WaitingGameplay,
};

struct HostBootState {
    EHostBootPhase phase = EHostBootPhase::Idle;
    coop::session_manager::PendingHost pending{};
    uint64_t startMs = 0;
    uint64_t lastAttemptMs = 0;
} g_hostBoot;

std::string FStringToStdString(const FString& s) {
    if (s.IsEmpty()) return {};
    const std::wstring w = ue_wrap::bridge::UeCharsToWide(
        reinterpret_cast<const ue_wrap::reflection::UeChar*>(*s),
        static_cast<size_t>(s.Len()));
    return ue_wrap::bridge::WideToUtf8(w);
}

std::wstring FStringToStdWString(const FString& s) {
    if (s.IsEmpty()) return {};
    return ue_wrap::bridge::UeCharsToWide(
        reinterpret_cast<const ue_wrap::reflection::UeChar*>(*s),
        static_cast<size_t>(s.Len()));
}

void ResetClientBoot() {
    g_clientBoot = ClientBootState{};
    coop::net_pump::SetClientAwaitingWorldSwap(false);
}

void ResetHostBoot() {
    g_hostBoot = HostBootState{};
}

int QueryLivePlayerCount() {
    if (!g_session || !g_session->running()) return 1;
    return 1 + g_session->connectedPeerCount();
}

coop::net::lobby::LobbyLinks QueryLiveLinks() {
    coop::net::lobby::LobbyLinks links;
    if (!g_session || !g_session->running()) return links;
    for (int slot = 1; slot < coop::players::kMaxPeers; ++slot) {
        const auto kind = g_session->LinkKindForSlot(slot);
        if (kind == coop::net::LinkKind::Lan) ++links.lan;
        else if (kind == coop::net::LinkKind::Direct) ++links.direct;
        else if (kind == coop::net::LinkKind::Relayed) ++links.relayed;
    }
    return links;
}

void EnsureSessionObject() {
    if (!g_session) {
        g_session = MakeUnique<coop::net::Session>();
    }
    coop::shutdown::SetSession(g_session.Get());
    if (!g_sessionBound) {
        g_sessionBound = true;
        coop::server_settings_sync::BindSession(*g_session);
        coop::server_settings_sync::SubscribeRows();
        coop::session_manager::SetPlayerCountSource(&QueryLivePlayerCount);
        coop::session_manager::SetLinksSource(&QueryLiveLinks);
    }
}

bool HostBanCheck(const char* playerId, const char* address, char* whyOut, int whyLen) {
    return coop::ban_list::IsBanned(
        playerId ? playerId : "",
        address ? address : "",
        whyOut,
        whyLen);
}

void JoinLobbyEndThread() {
    std::lock_guard<std::mutex> lk(g_lobbyEndMu);
    if (g_lobbyEndThread.joinable()) {
        g_lobbyEndThread.join();
    }
}

void LaunchEndHostedLobbyAsync() {
    if (coop::shutdown::IsShuttingDown()) return;
    std::lock_guard<std::mutex> lk(g_lobbyEndMu);
    if (g_lobbyEndThread.joinable()) {
        g_lobbyEndThread.join();
    }
    g_lobbyEndThread = std::thread([] { coop::session_manager::EndHostedLobby(); });
}

void OnAppWillDeactivate() {
    UE_LOGI("VotV_Coop: application will deactivate (flushing logs)");
    ue_wrap::log::Flush();
}

void OnAppWillEnterBackground() {
    g_inBackground = true;
    g_backgroundAtMs = ue_wrap::bridge::MonotonicMs();
    UE_LOGI("VotV_Coop: application entered background (sessionRunning=%d)",
            (g_session && g_session->running()) ? 1 : 0);
    ue_wrap::log::Flush();
}

void OnAppHasEnteredForeground() {
    if (!g_inBackground) return;
    g_inBackground = false;
    const uint64_t nowMs = ue_wrap::bridge::MonotonicMs();
    const uint64_t bgDelta = (nowMs > g_backgroundAtMs) ? (nowMs - g_backgroundAtMs) : 0;
    if (g_clientBoot.phase != EClientBootPhase::Idle && g_clientBoot.waitStartMs != 0) {
        g_clientBoot.waitStartMs += bgDelta;
    }
    if (g_hostBoot.phase != EHostBootPhase::Idle && g_hostBoot.startMs != 0) {
        g_hostBoot.startMs += bgDelta;
    }
    UE_LOGI("VotV_Coop: application returned to foreground after %llu ms",
            static_cast<unsigned long long>(bgDelta));
}

void WireSessionModules(const coop::net::Config& cfg) {
    EnsureSessionObject();
    coop::net::Session& s = *g_session;

    const std::string mgrNick = coop::session_manager::Nickname();
    if (!mgrNick.empty()) {
        const std::wstring wnick = coop::text::FromUtf8Lossy(mgrNick.data(), mgrNick.size());
        coop::player_handshake::SetLocalNickname(wnick);
        coop::event_feed::SetLocalNickname(wnick);
    }

    coop::event_feed::OnSessionStart();
    coop::movement_ledger::OnSessionStart();
    coop::shelter_spot::OnSessionStart();
    coop::local_streams::OnSessionStart();
    coop::server_settings_sync::OnSessionStart(cfg.role == coop::net::Role::Host);
    coop::net_pump::OnSessionStart();
    coop::prop_snapshot::SetSession(&s);
    coop::join_beacon::SetSession(&s);
    coop::teleport_client::SetSession(&s);
    coop::roster::SetSession(&s);
    coop::moderation::SetSession(&s);
    coop::save_transfer::Install(&s);
    coop::player_inventory_sync::Install(&s);
    coop::element::death_seam::Install();

    if (cfg.role == coop::net::Role::Host) {
        const std::wstring serverDir =
            coop::server_profile::EnsureHosted(coop::session_manager::Nickname());
        coop::save_guard::BackupSaveOnSessionStart();
        coop::seen_players::Load();
        coop::ban_list::Load(serverDir);
        s.SetBanCheck(&HostBanCheck);
    }
}

void StopActiveSession(const char* why, bool resetJoinProgress = true) {
    coop::session_manager::InvalidatePendingJoins();
    ResetClientBoot();
    ResetHostBoot();
    const bool wasHost = g_session && g_session->running() &&
                         g_session->role() == coop::net::Role::Host;
    if (g_session && g_session->running()) {
        UE_LOGI("VotV_Coop: stopping session (%s)", why ? why : "requested");
        g_session->Stop();
        coop::net_pump::TearDownSession(*g_session, why ? why : "requested");
    } else if (g_session && coop::net_pump::EndOwed(*g_session)) {
        coop::net_pump::TearDownSession(*g_session, why ? why : "owed teardown");
    }
    coop::world_load_episode::Reset();
    coop::save_transfer::OnDisconnect();
    if (wasHost && !coop::shutdown::IsShuttingDown()) {
        coop::net::upnp_mapper::RequestUnmapAsync();
        LaunchEndHostedLobbyAsync();
    }
    if (resetJoinProgress) {
        coop::join_progress::Reset();
    }
    ue_wrap::log::Flush();
}

void StartClientBootFlow(const coop::net::Config& cfg) {
    // Preserve join_progress::BeginConnect raised just before QueueStart by ConnectDirect/JoinLobby.
    StopActiveSession("new client connect", false);
    if (!FVotVCoopModule::EnsureSubstrateInstalled()) {
        coop::join_progress::Fail(coop::net::EndReason::CouldNotStart,
                                  "substrate hook initialization failed");
        return;
    }
    WireSessionModules(cfg);
    coop::save_transfer::ClientArm();

    coop::net::Refusal why{};
    if (!g_session->Start(cfg, &why)) {
        UE_LOGW("VotV_Coop: client Start failed: %s", why.detail.c_str());
        coop::server_settings_sync::OnSessionEnd();
        coop::join_progress::Fail(why.code != coop::net::EndReason::None
                                      ? why.code : coop::net::EndReason::CouldNotStart,
                                  why.detail);
        coop::save_transfer::OnDisconnect();
        return;
    }

    g_clientBoot.phase = EClientBootPhase::WaitingTransfer;
    g_clientBoot.waitStartMs = ue_wrap::bridge::MonotonicMs();
    g_clientBoot.mustLeaveGameplay =
        (ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay);
    coop::net_pump::SetClientAwaitingWorldSwap(g_clientBoot.mustLeaveGameplay);
    UE_LOGI("VotV_Coop: client connected flow armed -> %s:%u (inGameplay=%d)",
            cfg.peerIp.c_str(), static_cast<unsigned>(cfg.port),
            g_clientBoot.mustLeaveGameplay ? 1 : 0);
}

bool StartHostSession(const coop::net::Config& cfg, const std::wstring& hostSlot) {
    StopActiveSession("new host start", true);
    if (!FVotVCoopModule::EnsureSubstrateInstalled()) return false;
    coop::save_transfer::SetHostSlot(hostSlot);
    WireSessionModules(cfg);

    coop::net::Refusal why{};
    const bool ok = g_session->Start(cfg, &why);
    UE_LOGI("VotV_Coop: ==== COOP HOST START port=%u %s ====",
            static_cast<unsigned>(cfg.port), ok ? "LISTENING" : "FAILED");
    if (ok) {
        if (cfg.topology == coop::net::Topology::LanDirect) {
            coop::net::upnp_mapper::RequestMapAsync(cfg.port);
        }
        coop::rig_ready::Say("hosting");
    } else {
        coop::server_settings_sync::OnSessionEnd();
        if (!coop::shutdown::IsShuttingDown()) {
            LaunchEndHostedLobbyAsync();
        }
        std::string status = "Host failed";
        if (!why.detail.empty()) status += ": " + why.detail;
        coop::session_manager::SetHostStatus(status);
    }
    return ok;
}

void TickClientBoot(float /*DeltaTime*/) {
    if (g_clientBoot.phase == EClientBootPhase::Idle ||
        g_clientBoot.phase == EClientBootPhase::Done) {
        return;
    }
    if (!g_session || !g_session->running()) {
        UE_LOGW("VotV_Coop: client session stopped during boot (phase=%u)",
                static_cast<unsigned>(g_clientBoot.phase));
        ResetClientBoot();
        return;
    }

    const uint64_t nowMs = ue_wrap::bridge::MonotonicMs();
    namespace ST = coop::save_transfer;
    namespace PIS = coop::player_inventory_sync;

    if (g_clientBoot.phase == EClientBootPhase::WaitingTransfer) {
        if (coop::join_progress::TakeAbortRequest()) {
            StopActiveSession("join aborted");
            return;
        }
        {
            uint32_t doneB = 0, totalB = 0;
            ST::GetProgress(doneB, totalB);
            coop::join_progress::NoteDownload(doneB, totalB);
        }
        const ST::ClientState st = ST::GetClientState();
        if (st == ST::ClientState::ReadySlotWritten || st == ST::ClientState::NoSaveAvailable) {
            g_clientBoot.useSave = (st == ST::ClientState::ReadySlotWritten);
            g_clientBoot.slotName = ST::CoopSlotName();
            g_clientBoot.gameMode = static_cast<int>(ST::ReceivedGameMode());
            g_clientBoot.phase = EClientBootPhase::WaitingProfile;
            g_clientBoot.waitStartMs = nowMs;
            coop::join_progress::BeginWorldLoad();
            UE_LOGI("VotV_Coop: save transfer finished (useSave=%d mode=%d) -- awaiting player inventory blob",
                    g_clientBoot.useSave ? 1 : 0, g_clientBoot.gameMode);
        } else if (st == ST::ClientState::Failed) {
            UE_LOGE("VotV_Coop: save transfer failed -- aborting join");
            coop::join_progress::Fail(coop::net::EndReason::WorldUnusable,
                                      "world transfer failed or CRC mismatch");
            StopActiveSession("save transfer failed");
            return;
        }
    }

    if (g_clientBoot.phase == EClientBootPhase::WaitingProfile) {
        if (!PIS::HasPendingApply()) {
            if (nowMs - g_clientBoot.waitStartMs > 20000ULL) {
                UE_LOGE("VotV_Coop: timed out waiting 20s for PlayerInventoryBlob");
                coop::join_progress::Fail(coop::net::EndReason::ProfileNotSent,
                                          "no player inventory arrived in 20s");
                StopActiveSession("profile timeout");
                return;
            }
            return;
        }
        ue_wrap::engine::ResetCachedSave();
        PIS::BeginJoinApply();
        coop::world_load_episode::Arm();
        g_clientBoot.waitStartMs = nowMs;
        g_clientBoot.lastLoadAttemptMs = 0;
        g_clientBoot.loadAttempts = 0;
        if (g_clientBoot.mustLeaveGameplay &&
            ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay) {
            g_clientBoot.phase = EClientBootPhase::LeavingOldWorld;
            UE_LOGI("VotV_Coop: leaving current gameplay world before loading host save");
        } else {
            g_clientBoot.phase = EClientBootPhase::LoadingWorld;
            UE_LOGI("VotV_Coop: inventory apply blob ready -- triggering UE world load");
        }
    }

    if (g_clientBoot.phase == EClientBootPhase::LeavingOldWorld) {
        if (ue_wrap::world_identity::CurrentWorldKind() != ue_wrap::world_identity::WorldKind::Gameplay) {
            g_clientBoot.mustLeaveGameplay = false;
            coop::net_pump::SetClientAwaitingWorldSwap(false);
            g_clientBoot.phase = EClientBootPhase::LoadingWorld;
            g_clientBoot.lastLoadAttemptMs = 0;
            g_clientBoot.waitStartMs = nowMs;
            UE_LOGI("VotV_Coop: exited previous gameplay world -- loading host save");
        } else {
            if (g_clientBoot.lastLoadAttemptMs == 0 || (nowMs - g_clientBoot.lastLoadAttemptMs) >= 500ULL) {
                g_clientBoot.lastLoadAttemptMs = nowMs;
                ue_wrap::engine::ReturnToMainMenu();
            }
            if (nowMs - g_clientBoot.waitStartMs > 20000ULL) {
                UE_LOGE("VotV_Coop: timed out exiting current world for client join");
                coop::join_progress::Fail(coop::net::EndReason::WorldNotLeft,
                                          "could not leave current world before join");
                StopActiveSession("leave world timeout");
                return;
            }
            return;
        }
    }

    if (g_clientBoot.phase == EClientBootPhase::LoadingWorld) {
        if (ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay &&
            coop::players::Registry::Get().Local() != nullptr) {
            g_clientBoot.phase = EClientBootPhase::Done;
            UE_LOGI("VotV_Coop: client reached gameplay world after save transfer");
            return;
        }
        if (g_clientBoot.lastLoadAttemptMs == 0 || (nowMs - g_clientBoot.lastLoadAttemptMs) >= 250ULL) {
            g_clientBoot.lastLoadAttemptMs = nowMs;
            ++g_clientBoot.loadAttempts;
            const bool dispatched = g_clientBoot.useSave
                ? ue_wrap::engine::LoadStorySave(g_clientBoot.slotName.c_str(), g_clientBoot.gameMode)
                : ue_wrap::engine::StartFreshGame(g_clientBoot.gameMode);
            if (dispatched) {
                g_clientBoot.phase = EClientBootPhase::Done;
                UE_LOGI("VotV_Coop: world load dispatched on attempt #%d (useSave=%d mode=%d)",
                        g_clientBoot.loadAttempts, g_clientBoot.useSave ? 1 : 0, g_clientBoot.gameMode);
                return;
            }
            if (nowMs - g_clientBoot.waitStartMs > 120000ULL) {
                UE_LOGE("VotV_Coop: timed out dispatching world load on client");
                coop::join_progress::Fail(coop::net::EndReason::WorldWouldNotLoad,
                                          "UE4 world load did not dispatch");
                StopActiveSession("world load dispatch timeout");
                return;
            }
        }
    }
}

void StartHostBootFlow(const coop::session_manager::PendingHost& ph) {
    StopActiveSession("new host-with-save start", false);
    const std::string label = ph.save.newGame
        ? (ph.save.newName.empty() ? std::string("New Game") : ph.save.newName)
        : (ph.save.slot == "__CURRENT__" ? std::string("Current World") : ph.save.slot);
    if (!ph.save.newGame && ph.save.slot == "__CURRENT__" &&
        ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay) {
        StartHostSession(ph.cfg, {});
        coop::join_progress::Reset();
        return;
    }
    coop::join_progress::BeginHostBoot(label);
    g_hostBoot.pending = ph;
    g_hostBoot.startMs = ue_wrap::bridge::MonotonicMs();
    g_hostBoot.lastAttemptMs = 0;
    const bool inGameplay =
        (ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay);
    g_hostBoot.phase = inGameplay ? EHostBootPhase::LeavingOldWorld : EHostBootPhase::DispatchingWorld;
    UE_LOGI("VotV_Coop: armed host world boot (newGame=%d slot='%s' mode=%u inGameplay=%d)",
            ph.save.newGame ? 1 : 0, ph.save.slot.c_str(), static_cast<unsigned>(ph.save.mode),
            inGameplay ? 1 : 0);
}

void TickHostBoot(float /*DeltaTime*/) {
    if (g_hostBoot.phase == EHostBootPhase::Idle) return;
    const uint64_t nowMs = ue_wrap::bridge::MonotonicMs();

    if (g_hostBoot.phase == EHostBootPhase::LeavingOldWorld) {
        if (ue_wrap::world_identity::CurrentWorldKind() != ue_wrap::world_identity::WorldKind::Gameplay) {
            g_hostBoot.phase = EHostBootPhase::DispatchingWorld;
            g_hostBoot.lastAttemptMs = 0;
            g_hostBoot.startMs = nowMs;
            UE_LOGI("VotV_Coop: host left previous gameplay world -- loading picked world");
        } else {
            if (g_hostBoot.lastAttemptMs == 0 || (nowMs - g_hostBoot.lastAttemptMs) >= 500ULL) {
                g_hostBoot.lastAttemptMs = nowMs;
                ue_wrap::engine::ReturnToMainMenu();
            }
            if (nowMs - g_hostBoot.startMs > 20000ULL) {
                UE_LOGW("VotV_Coop: host timed out exiting current gameplay world");
                ResetHostBoot();
                LaunchEndHostedLobbyAsync();
                coop::join_progress::Reset();
                coop::session_manager::SetHostStatus("Host failed: could not leave current world");
                return;
            }
            return;
        }
    }

    if (g_hostBoot.phase == EHostBootPhase::DispatchingWorld) {
        if (g_hostBoot.lastAttemptMs == 0 || (nowMs - g_hostBoot.lastAttemptMs) >= 250ULL) {
            g_hostBoot.lastAttemptMs = nowMs;
            bool dispatched = false;
            if (g_hostBoot.pending.save.newGame) {
                dispatched = ue_wrap::engine::StartFreshGame(
                    static_cast<int>(g_hostBoot.pending.save.mode));
            } else {
                const std::wstring wslot = ue_wrap::bridge::Utf8ToWideLossy(
                    g_hostBoot.pending.save.slot.data(), g_hostBoot.pending.save.slot.size());
                dispatched = ue_wrap::engine::LoadStorySave(wslot.c_str());
            }
            if (dispatched) {
                g_hostBoot.phase = EHostBootPhase::WaitingGameplay;
                UE_LOGI("VotV_Coop: host world load dispatched -- waiting gameplay");
            }
        }
    }

    if (g_hostBoot.phase == EHostBootPhase::WaitingGameplay) {
        if (ue_wrap::world_identity::CurrentWorldKind() == ue_wrap::world_identity::WorldKind::Gameplay &&
            coop::players::Registry::Get().Local() != nullptr) {
            std::wstring hostSlot;
            if (!g_hostBoot.pending.save.newGame && g_hostBoot.pending.save.slot != "__CURRENT__") {
                hostSlot = ue_wrap::bridge::Utf8ToWideLossy(
                    g_hostBoot.pending.save.slot.data(), g_hostBoot.pending.save.slot.size());
            }
            const auto cfgCopy = g_hostBoot.pending.cfg;
            ResetHostBoot();
            StartHostSession(cfgCopy, hostSlot);
            coop::join_progress::Reset();
            return;
        }
    }

    if (nowMs - g_hostBoot.startMs > 120000ULL) {
        UE_LOGW("VotV_Coop: host world load timed out after 120s");
        ResetHostBoot();
        LaunchEndHostedLobbyAsync();
        coop::join_progress::Reset();
        coop::session_manager::SetHostStatus("Host failed: world load timed out");
    }
}

bool HandleCoopTicker(float DeltaTime) {
    if (ue_wrap::game_thread::IsGameThread()) {
        ue_wrap::object_index::Drain();
    }
    // Always drain queued start actions (supports switching/rejoining from Pause UI as well).
    {
        coop::session_manager::PendingHost pendingHost;
        if (coop::session_manager::TakePendingHostWithSave(pendingHost)) {
            StartHostBootFlow(pendingHost);
        } else {
            coop::net::Config pendingCfg;
            if (coop::session_manager::TakePendingStart(pendingCfg)) {
                if (pendingCfg.role == coop::net::Role::Client) {
                    StartClientBootFlow(pendingCfg);
                } else {
                    StartHostSession(pendingCfg, {});
                }
            }
        }
    }

    if (coop::join_progress::TakeAbortRequest()) {
        StopActiveSession("join aborted", true);
    } else if (g_session && g_session->running() &&
               g_session->role() == coop::net::Role::Client &&
               g_session->state() == coop::net::ConnState::Disconnected &&
               !coop::join_progress::Active()) {
        StopActiveSession("client link closed", true);
    }

    TickHostBoot(DeltaTime);

    if (g_session && g_session->running()) {
        coop::net_pump::Tick(*g_session);
        coop::roster::Refresh();
        coop::join_progress::MaybeTimeout();
        TickClientBoot(DeltaTime);
    }
    coop::nameplate::Update();
    coop::chat_feed::Tick();

    ui::coop_touch_ui::Tick();
    return true;
}

void OnCoopPreLoadMap(const FString& MapName) {
    // Synchronously release world-scoped GcPins before LoadMap runs TrimMemory() GC when quitting to menu,
    // preventing Untitled_1 and menu UWorlds from remaining co-resident in RAM (~2.8 GB spike).
    if (!g_session || !g_session->running()) { return; }
    if (coop::net_pump::IsClientAwaitingWorldSwap() || coop::join_progress::Active()) { return; }
    if (g_clientBoot.phase != EClientBootPhase::Idle || g_hostBoot.phase != EHostBootPhase::Idle) { return; }
    const bool bToMenu = MapName.EndsWith(TEXT("/menu"), ESearchCase::IgnoreCase)
        || MapName.Equals(TEXT("menu"), ESearchCase::IgnoreCase)
        || MapName.EndsWith(TEXT("/preLoad"), ESearchCase::IgnoreCase);
    if (!bToMenu) { return; }
    UE_LOGI("VotV_Coop: PreLoadMap('%s') while session running -- synchronous teardown before LoadMap GC",
            FStringToStdString(MapName).c_str());
    StopActiveSession("PreLoadMap menu teardown");
}

void HandleCoopSelftest(const TArray<FString>& /*Args*/) {
    const bool ok = FVotVCoopModule::RunPhase2BSelftests();
    UE_LOG(LogVotVCoop, Display, TEXT("coop.selftest -> %s"), ok ? TEXT("PASS") : TEXT("FAIL"));
}

void HandleCoopBoot(const TArray<FString>& /*Args*/) {
    const bool ok = FVotVCoopModule::EnsureSubstrateInstalled();
    UE_LOG(LogVotVCoop, Display, TEXT("coop.boot -> %s"), ok ? TEXT("OK") : TEXT("FAILED"));
}

void HandleCoopHost(const TArray<FString>& Args) {
    uint16_t port = coop::net::kDefaultPort;
    if (Args.Num() > 0) {
        const int32 parsed = FCString::Atoi(*Args[0]);
        if (parsed > 0 && parsed <= 65535) port = static_cast<uint16_t>(parsed);
    }
    std::wstring slot;
    if (Args.Num() > 1) {
        slot = FStringToStdWString(Args[1]);
    }
    coop::net::Config cfg;
    cfg.role = coop::net::Role::Host;
    cfg.topology = coop::net::Topology::LanDirect;
    cfg.port = port;
    const bool ok = StartHostSession(cfg, slot);
    UE_LOG(LogVotVCoop, Display, TEXT("coop.host port=%u -> %s"),
           static_cast<unsigned>(port), ok ? TEXT("LISTENING") : TEXT("FAILED"));
}

void HandleCoopJoin(const TArray<FString>& Args) {
    if (Args.Num() < 1) {
        UE_LOG(LogVotVCoop, Warning, TEXT("Usage: coop.join <ip[:port]> [password]"));
        return;
    }
    if (!FVotVCoopModule::EnsureSubstrateInstalled()) return;
    if (Args.Num() > 1) {
        coop::session_manager::SetJoinPassword(FStringToStdString(Args[1]));
    }
    const std::string addr = FStringToStdString(Args[0]);
    const bool queued = coop::session_manager::ConnectDirect(addr);
    UE_LOG(LogVotVCoop, Display, TEXT("coop.join %s -> %s"),
           *Args[0], queued ? TEXT("QUEUED") : TEXT("INVALID_ADDRESS"));
}

void HandleCoopNick(const TArray<FString>& Args) {
    if (Args.Num() < 1) {
        UE_LOG(LogVotVCoop, Warning, TEXT("Usage: coop.nick <nickname>"));
        return;
    }
    const std::string utf8 = FStringToStdString(Args[0]);
    const std::wstring wide = FStringToStdWString(Args[0]);
    coop::session_manager::SetNickname(utf8);
    coop::event_feed::SetLocalNickname(wide);
    UE_LOG(LogVotVCoop, Display, TEXT("coop.nick -> %s"), *Args[0]);
}

void HandleCoopChat(const TArray<FString>& Args) {
    if (Args.Num() < 1) {
        UE_LOG(LogVotVCoop, Warning, TEXT("Usage: coop.chat <message...>"));
        return;
    }
    FString joined;
    for (int32 i = 0; i < Args.Num(); ++i) {
        if (i > 0) joined += TEXT(" ");
        joined += Args[i];
    }
    coop::chat_sync::QueueSend(FStringToStdString(joined));
}

void HandleCoopStatus(const TArray<FString>& /*Args*/) {
    if (!g_session || !g_session->running()) {
        UE_LOG(LogVotVCoop, Display, TEXT("coop.status: INACTIVE (substrate=%s)"),
               g_substrateInstalled ? TEXT("ARMED") : TEXT("IDLE"));
        return;
    }
    coop::roster::Refresh();
    coop::roster::Snapshot rs;
    coop::roster::GetSnapshot(rs);
    UE_LOG(LogVotVCoop, Display,
           TEXT("coop.status: role=%s connectedPeers=%d rosterCount=%d worldReady=%d"),
           g_session->role() == coop::net::Role::Host ? TEXT("HOST") : TEXT("CLIENT"),
           g_session->connectedPeerCount(), rs.count,
           coop::net_pump::HasAnnouncedWorldReady() ? 1 : 0);
}

void HandleCoopStop(const TArray<FString>& /*Args*/) {
    StopActiveSession("coop.stop console command");
    UE_LOG(LogVotVCoop, Display, TEXT("coop.stop -> stopped"));
}

void HandleCoopUi(const TArray<FString>& /*Args*/) {
    ui::coop_touch_ui::SetOpen(!ui::coop_touch_ui::IsOpen());
}

void OnPostEngineInit() {
    UE_LOGI("VotV_Coop PostEngineInit (%s proto=%d)",
            coop::version::kGameTarget, coop::net::kProtocolVersion);
    ue_wrap::reflection::RunHealthCheck();
    FVotVCoopModule::EnsureSubstrateInstalled();
    coop::config::EnsureIniSkeleton();
    coop::config::SetNotifier([](std::function<void()> task) {
        AsyncTask(ENamedThreads::GameThread, [t = std::move(task)]() mutable {
            if (t) t();
        });
    });
    coop::build_trust::ComputeSelf();
    ::l10n::Init("auto");
    coop::net::peer_identity::Load();

    // Seed persisted local player preferences before any session or UI opens.
    const std::wstring cfgNick = coop::config::ReadNickname();
    if (!cfgNick.empty()) {
        coop::player_handshake::SetLocalNickname(cfgNick);
        coop::event_feed::SetLocalNickname(cfgNick);
        coop::session_manager::SetNickname(ue_wrap::bridge::WideToUtf8(cfgNick));
    }
    coop::local_body::SetInitialSkin(coop::config::ReadPlayerSkin());
    coop::nameplate::SetInitialLocalVisible(
        coop::config::ResolveFlag(coop::config_registry::rows::nameplate));
    coop::nick_color::SetInitialLocalFromIniHex(
        coop::config::ResolveString(coop::config_registry::rows::nick_color));
    coop::nameplate::SubscribeRow();
    coop::nick_color::SubscribeRow();
    coop::peer_action_feed::SubscribeRow();
    coop::element::death_seam::Install();

    if (!g_bootSelftestsRan) {
        g_bootSelftestsRan = true;
        FVotVCoopModule::RunPhase2BSelftests();
        coop::server_profile::RunSelftest();
        coop::ban_list::RunSelftest();
        coop::movement_ledger::OnSessionStart();
    }

    EnsureSessionObject();
    ue_wrap::world_identity::LogResolutionStateOnce();
    if (!g_bootCleaned) {
        g_bootCleaned = true;
        coop::save_transfer::CleanupStaleSlotsAtBoot();
    }
    ui::coop_touch_ui::HostCallbacks cb;
    cb.IsSessionRunning = []() { return g_session && g_session->running(); };
    cb.IsHosting = []() { return g_session && g_session->role() == coop::net::Role::Host; };
    cb.ConnectedPeerCount = []() { return g_session ? g_session->connectedPeerCount() : 0; };
    cb.RequestStopSession = []() { StopActiveSession("UI stop button"); };
    ui::coop_touch_ui::Init(cb);
    coop::session_manager::Refresh();
    coop::session_manager::RefreshLatestVersion();
    if (!g_tickerHandle.IsValid()) {
        g_tickerHandle = FTicker::GetCoreTicker().AddTicker(
            TEXT("VotVCoopTicker"), 0.0f, &HandleCoopTicker);
    }
    if (!g_willDeactivateHandle.IsValid()) {
        g_willDeactivateHandle =
            FCoreDelegates::ApplicationWillDeactivateDelegate.AddStatic(&OnAppWillDeactivate);
    }
    if (!g_willEnterBackgroundHandle.IsValid()) {
        g_willEnterBackgroundHandle =
            FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddStatic(&OnAppWillEnterBackground);
    }
    if (!g_hasEnteredForegroundHandle.IsValid()) {
        g_hasEnteredForegroundHandle =
            FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddStatic(&OnAppHasEnteredForeground);
    }
    if (!g_preLoadMapHandle.IsValid()) {
        g_preLoadMapHandle =
            FCoreUObjectDelegates::PreLoadMap.AddStatic(&OnCoopPreLoadMap);
    }
}

}  // namespace

void FVotVCoopModule::StartupModule() {
    UE_LOGI("VotV_Coop StartupModule (%s)", coop::version::kDisplayLabel);

    FCoreDelegates::OnPostEngineInit.AddStatic(&OnPostEngineInit);

    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.selftest"),
        TEXT("Run VotV_Coop Phase 2B/2C crypto, UTF-8, element and reflection selftests"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopSelftest),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.boot"),
        TEXT("Install ARM64 inline hooks (remains inert until coop session active)"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopBoot),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.lan_host"),
        TEXT("Start LAN Direct host session on [port=47621] [slot]"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopHost),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.host"),
        TEXT("Start LAN Direct coop host on [port=47621] [slot]"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopHost),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.join"),
        TEXT("Join LAN Direct coop host: coop.join <ip[:port]> [password]"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopJoin),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.nick"),
        TEXT("Set local coop nickname: coop.nick <name>"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopNick),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.chat"),
        TEXT("Send a coop chat message: coop.chat <text>"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopChat),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.status"),
        TEXT("Show current coop session state and roster count"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopStatus),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.stop"),
        TEXT("Stop active coop session"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopStop),
        ECVF_Default));
    g_consoleCmds.push_back(IConsoleManager::Get().RegisterConsoleCommand(
        TEXT("coop.ui"),
        TEXT("Toggle native Android multiplayer Slate overlay"),
        FConsoleCommandWithArgsDelegate::CreateStatic(&HandleCoopUi),
        ECVF_Default));
}

void FVotVCoopModule::ShutdownModule() {
    ui::coop_touch_ui::Shutdown();
    if (g_willDeactivateHandle.IsValid()) {
        FCoreDelegates::ApplicationWillDeactivateDelegate.Remove(g_willDeactivateHandle);
        g_willDeactivateHandle.Reset();
    }
    if (g_willEnterBackgroundHandle.IsValid()) {
        FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Remove(g_willEnterBackgroundHandle);
        g_willEnterBackgroundHandle.Reset();
    }
    if (g_hasEnteredForegroundHandle.IsValid()) {
        FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(g_hasEnteredForegroundHandle);
        g_hasEnteredForegroundHandle.Reset();
    }
    if (g_preLoadMapHandle.IsValid()) {
        FCoreUObjectDelegates::PreLoadMap.Remove(g_preLoadMapHandle);
        g_preLoadMapHandle.Reset();
    }
    if (g_tickerHandle.IsValid()) {
        FTicker::GetCoreTicker().RemoveTicker(g_tickerHandle);
        g_tickerHandle.Reset();
    }
    StopActiveSession("module shutdown");
    JoinLobbyEndThread();
    coop::save_guard::Shutdown();
    coop::shutdown::DoShutdown();
    g_session.Reset();

    for (IConsoleObject* cmd : g_consoleCmds) {
        IConsoleManager::Get().UnregisterConsoleObject(cmd);
    }
    g_consoleCmds.clear();

    if (g_substrateInstalled) {
        ue_wrap::save_to_slot_hook::Uninstall();
        ue_wrap::actor_end_play::Uninstall();
        ue_wrap::game_thread::Uninstall();
        ue_wrap::uobject_listeners::Uninstall();
        ue_wrap::hook::Shutdown();
        g_substrateInstalled = false;
    }
    ue_wrap::log::Flush();
}

bool FVotVCoopModule::EnsureSubstrateInstalled() {
    if (g_substrateInstalled) return true;
    if (ue_wrap::reflection::RunHealthCheck() != 0) {
        UE_LOGE("VotV_Coop: reflection health check failed -- refusing hook install");
        return false;
    }
    if (!ue_wrap::hook::Init()) return false;
    if (!ue_wrap::game_thread::Patch() || !ue_wrap::game_thread::Install()) return false;
    if (!ue_wrap::script_gate::Patch() || !ue_wrap::script_gate::Install()) return false;
    if (!ue_wrap::actor_end_play::Patch() || !ue_wrap::actor_end_play::Install()) return false;
    ue_wrap::uobject_listeners::Install();
    ue_wrap::object_index::Install();
    ue_wrap::save_to_slot_hook::Install();
    ue_wrap::hook::VerifyEntries("VotV_Coop::EnsureSubstrateInstalled");
    g_substrateInstalled = true;
    UE_LOGI("VotV_Coop: ARM64 native substrate armed (script_gate idle until session starts)");
    return true;
}

bool FVotVCoopModule::RunPhase2BSelftests() {
    bool ok = true;
    ok = (ue_wrap::reflection::RunHealthCheck() == 0) && ok;
    ok = coop::text::RunUtf8CodecSelftest() && ok;
    ok = coop::text::RunCaseFoldSelftest() && ok;
    ok = coop::text::RunRepertoireSelftest() && ok;
    ok = coop::text::RunNoveltyLedgerSelftest() && ok;
    ok = coop::net::peer_identity::Load() && ok;
    ok = coop::net::peer_identity::RunSelftest() && ok;
    {
        const std::string selfId = coop::net::peer_identity::LocalIdentityString();
        const std::string nonce(64, 'a');
        std::string proof, badProof;
        const bool okValid = coop::net::signaling_proof::AnswerChallenge(
            ("nonce " + nonce).c_str(), 6 + 64, selfId, proof);
        const bool okHexLen = okValid && proof.size() == 5 + 128 + 1 &&
                              proof.rfind("auth ", 0) == 0 && proof.back() == '\n';
        const bool rejectBad = !coop::net::signaling_proof::AnswerChallenge(
            "bad challenge", 13, selfId, badProof, /*quiet=*/true);
        const bool sigProofOk = okHexLen && rejectBad;
        if (!sigProofOk) {
            UE_LOGE("signaling_proof selftest FAIL (valid=%d len=%zu rejectBad=%d)",
                    okValid ? 1 : 0, proof.size(), rejectBad ? 1 : 0);
        }
        ok = sigProofOk && ok;
    }
    ok = coop::net::lobby_password::RunSelftest() && ok;
    ok = coop::net::peer_admission::RunSelftest() && ok;
    ok = coop::net::stream_slot::RunSelftest() && ok;
    ok = coop::net::end_reason::RunSelftest() && ok;
    ok = coop::net::connect_history::RunSelftest() && ok;
    coop::element::RunSelftest();  // intent_authority void selftest
    ok = coop::element::RunSelfTest() && ok;  // portable_identity selftest
    ok = coop::nickname_arbiter::RunNicknameArbiterSelftest() && ok;
    ok = coop::atomic_file::RunSelftest() && ok;
    ok = coop::build_trust::RunSelftest() && ok;
    UE_LOGI("VotV_Coop Phase 2B+2C selftests: %s", ok ? "ALL PASS" : "FAIL");
    return ok;
}

IMPLEMENT_MODULE(FVotVCoopModule, VotV_Coop);
