// coop/save/save_transfer.cpp -- host world save capture & streaming to joining peers (Android bridge I/O).

#include "coop/save/save_transfer.h"

#include "coop/atomic_file/atomic_file.h"
#include "coop/session/host_world_settle.h"

#include "coop/comms/chat_feed.h"
#include "coop/config/config.h"
#include "coop/config/config_registry.h"
#include "coop/element/element.h"
#include "coop/element/registry.h"
#include "coop/interactables/download_arm_sync.h"
#include "coop/interactables/meadow_db_sync.h"
#include "coop/interactables/signal_sync.h"
#include "coop/net/session.h"
#include "coop/props/prop_element_tracker.h"
#include "coop/props/save_identity_bind.h"
#include "coop/props/save_identity_map.h"
#include "coop/save/join_window_baseline.h"
#include "coop/save/save_guard.h"
#include "coop/save/save_indicator_suppress.h"
#include "coop/save/slot_file_read.h"
#include "coop/session/join_beacon.h"
#include "coop/world/email_sync.h"
#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/engine/save_capture.h"
#include "ue_wrap/engine/world_identity.h"
#include "ue_wrap/world/game_mode.h"
#include "ue_wrap/world/world_singleton.h"

#if defined(_WIN32)
  #include <windows.h>
#else
  #include <unistd.h>
#endif

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>

namespace coop::save_transfer {
namespace {

coop::net::Session* g_session = nullptr;

std::wstring g_hostSlot;
std::atomic<uint32_t> g_hostSlotSerial{0};

std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return {};
    const wchar_t sep = ue_wrap::bridge::PathSeparatorChar() == '/' ? L'/' : L'\\';
    return (dir.back() == L'/' || dir.back() == L'\\') ? (dir + leaf) : (dir + sep + leaf);
}

struct HostStream {
    bool     waitWorld = false;
    int      probeTicks = 0;
    bool     active = false;
    bool     blobReady = false;
    bool     beginSent = false;
    coop::net::SaveTransferBeginPayload beginPayload{};
    uint32_t nextChunk = 0;
    uint32_t chunkCount = 0;
    coop::slot_file_read::StableRead read;
    bool     stallSaid = false;
    std::vector<uint8_t> blob;
};
HostStream g_host[coop::net::kMaxPeers];
bool g_asked[coop::net::kMaxPeers] = {};
bool g_worldTaken[coop::net::kMaxPeers] = {};

constexpr int kChunksPerTick = 4;

uint8_t HostModeByte_(int slot) {
    const int mode = ue_wrap::game_mode::ReadLocal();
    if (!ue_wrap::game_mode::IsValid(mode)) {
        UE_LOGE("save_transfer: slot %d -- the host's own game mode did not read (%d); "
                "the joiner is told story", slot, mode);
        return static_cast<uint8_t>(ue_wrap::game_mode::kStory);
    }
    UE_LOGI("save_transfer: slot %d -- the joiner loads in the host's mode %d (%s)", slot, mode,
            ue_wrap::game_mode::NameOrOrdinal(mode).c_str());
    return static_cast<uint8_t>(mode);
}

void ArmBeginNoSave_(int slot) {
    HostStream& hs = g_host[slot];
    hs = HostStream{};
    hs.active = true;
    hs.blobReady = true;
    hs.beginSent = false;
    hs.beginPayload = coop::net::SaveTransferBeginPayload{};
    hs.beginPayload.totalBytes = 0;
    hs.beginPayload.gameMode = HostModeByte_(slot);
    hs.chunkCount = 0;
    UE_LOGW("save_transfer: no readable host save for slot %d -- client will fresh-boot", slot);
}

void BeginStreamFromBlob_(int slot, HostStream& hs, std::vector<uint8_t>&& bytes, uint32_t crc,
                          uint32_t sidecarBytes = 0) {
    hs.active = true;
    hs.blob = std::move(bytes);
    hs.blobReady = true;
    g_worldTaken[slot] = true;
    hs.nextChunk = 0;
    hs.chunkCount = static_cast<uint32_t>(
        (hs.blob.size() + coop::net::kSaveChunkBytes - 1) / coop::net::kSaveChunkBytes);

    hs.beginSent = false;
    hs.beginPayload = coop::net::SaveTransferBeginPayload{};
    hs.beginPayload.totalBytes = static_cast<uint32_t>(hs.blob.size());
    hs.beginPayload.chunkCount = hs.chunkCount;
    hs.beginPayload.crc32 = crc;
    hs.beginPayload.gameMode = HostModeByte_(slot);
    hs.beginPayload.sidecarBytes = sidecarBytes;
}

bool TryCaptureBlob_(int slot, HostStream& hs) {
    namespace SR = coop::slot_file_read;
    const std::wstring dir = coop::save_guard::SaveGamesDir();
    const std::wstring file = JoinPath(dir, g_hostSlot + L".sav");
    std::vector<uint8_t> bytes;
    uint32_t crc = 0;
    switch (SR::PollStable(hs.read, file, slot, bytes, crc)) {
    case SR::Poll::Waiting:
        return false;
    case SR::Poll::Unreadable:
        ArmBeginNoSave_(slot);
        return false;
    case SR::Poll::Ready:
        break;
    }
    BeginStreamFromBlob_(slot, hs, std::move(bytes), crc);
    UE_LOGI("save_transfer: slot %d streaming CANONICAL slot '%s' (%u bytes, %u chunks, crc=0x%08X)",
            slot, ue_wrap::bridge::WideToUtf8(g_hostSlot).c_str(),
            static_cast<uint32_t>(hs.blob.size()), hs.chunkCount, crc);
    return true;
}

std::mutex g_cliMu;
ClientState g_cliState = ClientState::Idle;
bool     g_cliArmed = false;
bool     g_cliRequested = false;
uint32_t g_cliTotal = 0;
uint32_t g_cliChunkCount = 0;
uint32_t g_cliCrc = 0;
uint8_t  g_cliGameMode = 0;
uint32_t g_cliSidecarBytes = 0;
bool     g_cliHaveBegin = false;
uint32_t g_cliChunksSeen = 0;
std::vector<uint8_t> g_cliBuf;

std::wstring CoopSlotFileNameNoExt_() {
    char buf[32] = {};
#if defined(_WIN32)
    const unsigned long pid = static_cast<unsigned long>(::GetCurrentProcessId());
#else
    const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
    std::snprintf(buf, sizeof(buf), "zcoop_%lu", pid);
    return ue_wrap::bridge::Utf8ToWideLossy(buf, std::strlen(buf));
}

void MaybeFinishLocked_() {
    if (!g_cliHaveBegin || g_cliState != ClientState::Receiving) return;
    if (g_cliBuf.size() < g_cliTotal) return;
    if (g_cliBuf.size() > g_cliTotal) {
        UE_LOGE("save_transfer: received %zu bytes > announced %u -- failing",
                g_cliBuf.size(), g_cliTotal);
        g_cliState = ClientState::Failed;
        return;
    }
    const uint32_t crc = coop::slot_file_read::Crc32(g_cliBuf.data(), g_cliBuf.size());
    if (crc != g_cliCrc) {
        UE_LOGE("save_transfer: blob CRC mismatch (got 0x%08X want 0x%08X) -- failing",
                crc, g_cliCrc);
        g_cliState = ClientState::Failed;
        return;
    }
    const uint8_t* blobStart = g_cliBuf.data();
    size_t blobLen = g_cliBuf.size();
    if (g_cliSidecarBytes > 0) {
        if (g_cliSidecarBytes > g_cliBuf.size()) {
            UE_LOGE("save_transfer: sidecarBytes=%u exceeds blob %zu -- failing",
                    g_cliSidecarBytes, g_cliBuf.size());
            g_cliState = ClientState::Failed;
            return;
        }
        coop::save_identity_map::IdMap rxMap;
        size_t consumed = 0;
        if (coop::save_identity_map::DeserializeSidecar(g_cliBuf.data(), g_cliSidecarBytes, rxMap, consumed) &&
            consumed == g_cliSidecarBytes) {
            coop::save_identity_map::LogReceivedMap(rxMap);
            coop::save_identity_bind::SetReceivedMap(rxMap);
        } else {
            UE_LOGE("save_transfer: identity sidecar parse failed (sidecarBytes=%u consumed=%zu) -- map ignored",
                    g_cliSidecarBytes, consumed);
        }
        blobStart = g_cliBuf.data() + g_cliSidecarBytes;
        blobLen = g_cliBuf.size() - g_cliSidecarBytes;
    }
    const std::wstring dir = coop::save_guard::SaveGamesDir();
    if (dir.empty()) {
        UE_LOGE("save_transfer: SaveGamesDir empty -- failing");
        g_cliState = ClientState::Failed;
        return;
    }
    ue_wrap::bridge::EnsureDirTreeWide(dir);
    const std::wstring slotBase = CoopSlotFileNameNoExt_();
    const std::wstring dst = JoinPath(dir, slotBase + L".sav");

    const coop::atomic_file::Result writeRes = coop::atomic_file::Write(
        dst,
        std::string_view(reinterpret_cast<const char*>(blobStart), blobLen),
        coop::atomic_file::Mode::Replace,
        coop::atomic_file::Sync::Cached);
    if (!writeRes.ok()) {
        UE_LOGE("save_transfer: atomic slot write failed ('%s': %s)",
                ue_wrap::bridge::WideToUtf8(dst).c_str(),
                coop::atomic_file::Describe(writeRes).c_str());
        g_cliState = ClientState::Failed;
        return;
    }
    g_cliBuf.clear();
    g_cliBuf.shrink_to_fit();
    g_cliState = ClientState::ReadySlotWritten;
    UE_LOGI("save_transfer: host save written as '%s' (%zu blob bytes [%u stream - %u sidecar], crc ok) "
            "-- ready to load", ue_wrap::bridge::WideToUtf8(dst).c_str(),
            blobLen, g_cliTotal, g_cliSidecarBytes);
}

void BulkSink_(const uint8_t* data, int len) {
    if (len < 4) return;
    if (len > static_cast<int>(4 + coop::net::kSaveChunkBytes)) return;
    uint32_t idx = 0;
    std::memcpy(&idx, data, 4);
    std::lock_guard<std::mutex> lk(g_cliMu);
    if (g_cliState != ClientState::WaitingBegin && g_cliState != ClientState::Receiving) return;
    if (!g_cliHaveBegin) {
        UE_LOGE("save_transfer: chunk with no Begin (idx=%u, %d B) -- refusing", idx, len);
        g_cliState = ClientState::Failed;
        return;
    }
    if (idx != g_cliChunksSeen) {
        UE_LOGE("save_transfer: chunk out of order (idx=%u expected=%u) -- failing",
                idx, g_cliChunksSeen);
        g_cliState = ClientState::Failed;
        return;
    }
    ++g_cliChunksSeen;
    g_cliBuf.insert(g_cliBuf.end(), data + 4, data + len);
    MaybeFinishLocked_();
}

void BeginSink_(const uint8_t* data, int len) {
    if (len < static_cast<int>(sizeof(coop::net::SaveTransferBeginPayload))) return;
    coop::net::SaveTransferBeginPayload p{};
    std::memcpy(&p, data, sizeof(p));
    OnBegin(p);
}

bool HostWorldComingIn_() {
    namespace WI = ue_wrap::world_identity;
    if (WI::Degraded()) return false;
    if (WI::CurrentWorldKind() == WI::WorldKind::Other) return false;
    return !ue_wrap::world_singleton::Gamemode() || !coop::host_world_settle::Settled();
}

void DeleteFileLogged_(const std::wstring& p) {
    if (!p.empty() && ue_wrap::bridge::RemoveWideFile(p)) {
        UE_LOGI("save_transfer: deleted '%s'", ue_wrap::bridge::WideToUtf8(p).c_str());
    }
}

constexpr const wchar_t* kHostXferSlot = L"zcoop_hostxfer";

void CaptureAndBegin_(int peerSlot, HostStream& hs) {
    coop::save_indicator_suppress::Begin();
    const bool captured = ue_wrap::save_capture::CaptureLiveWorldToScratchSlot(kHostXferSlot);
    coop::save_indicator_suppress::End();
    if (captured) {
        const std::wstring dir = coop::save_guard::SaveGamesDir();
        const std::wstring scratchFile = JoinPath(dir, std::wstring(kHostXferSlot) + L".sav");
        std::vector<uint8_t> bytes;
        bool got = coop::slot_file_read::ReadWholeFile(scratchFile, bytes) && !bytes.empty();
        if (got && !g_hostSlot.empty()) {
            bool isDir = false;
            uint64_t canonical = 0;
            int64_t ms = 0, mns = 0;
            if (ue_wrap::bridge::StatWidePath(JoinPath(dir, g_hostSlot + L".sav"), isDir, canonical, ms, mns) &&
                !isDir && canonical > 0 && bytes.size() * 8 < canonical) {
                UE_LOGW("save_transfer: slot %d -- live capture %zu B < 1/8 of canonical %llu B; falling back",
                        peerSlot, bytes.size(), static_cast<unsigned long long>(canonical));
                got = false;
            }
        }
        DeleteFileLogged_(scratchFile);
        if (got) {
            std::vector<uint8_t> sidecar;
            static const bool s_idMapLog =
                coop::config::ResolveFlag(::coop::config_registry::rows::save_identity_map_log);
            if (s_idMapLog) {
                coop::save_identity_map::IdMap idMap;
                coop::save_identity_map::BuildHostMap(idMap);
                coop::save_identity_map::SerializeSidecar(idMap, sidecar);
                UE_LOGI("save_transfer: slot %d -- identity sidecar %zu entries -> %zu bytes",
                        peerSlot, idMap.size(), sidecar.size());
            }
            const uint32_t sidecarBytes = static_cast<uint32_t>(sidecar.size());
            if (sidecarBytes) {
                std::vector<uint8_t> framed;
                framed.reserve(sidecar.size() + bytes.size());
                framed.insert(framed.end(), sidecar.begin(), sidecar.end());
                framed.insert(framed.end(), bytes.begin(), bytes.end());
                bytes.swap(framed);
            }
            const uint32_t crc = coop::slot_file_read::Crc32(bytes.data(), bytes.size());
            BeginStreamFromBlob_(peerSlot, hs, std::move(bytes), crc, sidecarBytes);
            UE_LOGI("save_transfer: slot %d streaming LIVE host world (%u bytes, %u chunks, crc=0x%08X, sidecar=%u B)",
                    peerSlot, static_cast<uint32_t>(hs.blob.size()), hs.chunkCount, crc, sidecarBytes);
            coop::join_window_baseline::CaptureForSlot(peerSlot);
            coop::meadow_db_sync::CaptureJoinSnapshot(peerSlot);
            coop::signal_sync::CaptureJoinSnapshot(peerSlot);
            coop::email_sync::CaptureJoinSnapshot(peerSlot);
            coop::download_arm_sync::CaptureJoinSnapshot(peerSlot);
            return;
        }
        if (bytes.empty()) {
            UE_LOGW("save_transfer: slot %d -- live scratch unreadable; falling back to canonical slot", peerSlot);
        }
    }

    if (g_hostSlot.empty()) { ArmBeginNoSave_(peerSlot); return; }
    hs.active = true;
    UE_LOGW("save_transfer: slot %d -- LIVE capture unavailable; falling back to canonical slot '%s'",
            peerSlot, ue_wrap::bridge::WideToUtf8(g_hostSlot).c_str());
}

}  // namespace

std::wstring CoopSlotName() { return CoopSlotFileNameNoExt_(); }
const std::wstring& HostSlot() { return g_hostSlot; }
uint32_t HostSlotSerial() { return g_hostSlotSerial.load(std::memory_order_acquire); }

void Install(coop::net::Session* session) {
    g_session = session;
    session->SetBulkSink(&BulkSink_);
    session->SetSaveBeginSink(&BeginSink_);
}

void SetHostSlot(const std::wstring& slot) {
    g_hostSlot = slot;
    g_hostSlotSerial.fetch_add(1, std::memory_order_release);
    UE_LOGI("save_transfer: host slot = '%s'", ue_wrap::bridge::WideToUtf8(slot).c_str());
}

void OnRequest(int peerSlot) {
    if (!g_session || peerSlot < 1 || peerSlot >= coop::net::kMaxPeers) return;
    if (g_asked[peerSlot]) {
        UE_LOGI("save_transfer: slot %d asked for the world save twice in one visit -- ending it (MV-H33)",
                peerSlot);
        g_session->Kick(peerSlot, coop::net::EndReason::RepeatedRequest,
                        "repeated world-save request");
        return;
    }
    g_asked[peerSlot] = true;
    HostStream& hs = g_host[peerSlot];
    hs = HostStream{};

    static const bool s_waitProbe =
        coop::config::ResolveFlag(::coop::config_registry::rows::save_wait_probe);
    if (HostWorldComingIn_() || s_waitProbe) {
        hs.waitWorld = true;
        hs.probeTicks = s_waitProbe ? 60 : 0;
        UE_LOGI("save_transfer: slot %d -- host world still coming in; transfer waits", peerSlot);
        return;
    }
    CaptureAndBegin_(peerSlot, hs);
}

void TickHost() {
    if (!g_session) return;
    bool captured = false;
    for (int slot = 1; slot < coop::net::kMaxPeers; ++slot) {
        HostStream& hs = g_host[slot];
        if (hs.waitWorld) {
            if (ue_wrap::world_singleton::Gamemode()) {
                const uint32_t ms = coop::host_world_settle::MsSinceWorldBegan();
                coop::join_beacon::NotePhase(slot, coop::net::HostJoinPhase::CapturingWorld, ms,
                                             coop::host_world_settle::kCeilingMs);
            } else {
                coop::join_beacon::NotePhase(slot, coop::net::HostJoinPhase::CapturingWorld, 0, 0);
            }
            if (captured || hs.probeTicks-- > 0 || HostWorldComingIn_()) continue;
            captured = true;
            hs.waitWorld = false;
            UE_LOGI("save_transfer: slot %d -- host world in; capturing", slot);
            CaptureAndBegin_(slot, hs);
            continue;
        }
        if (!hs.active) continue;
        if (!hs.blobReady) {
            TryCaptureBlob_(slot, hs);
            coop::join_beacon::NotePhase(slot, coop::net::HostJoinPhase::CapturingWorld, 0, 0);
            continue;
        }
        if (!hs.beginSent) {
            if (!g_session->TrySendReliableToSlot(
                    slot, coop::net::ReliableKind::SaveTransferBegin,
                    &hs.beginPayload, sizeof(hs.beginPayload))) {
                coop::join_beacon::NotePhase(slot, coop::net::HostJoinPhase::StreamingWorld, 0,
                                             static_cast<uint32_t>(hs.blob.size()));
                continue;
            }
            hs.beginSent = true;
        }
        static const long sStallPct =
            coop::config::ResolveInt(::coop::config_registry::rows::stall_world_stream_at_pct);
        const uint32_t stallAfter =
            sStallPct > 0 ? static_cast<uint32_t>(
                                (static_cast<uint64_t>(hs.chunkCount) * sStallPct) / 100)
                          : 0;
        if (stallAfter > 0 && hs.nextChunk >= stallAfter) {
            if (!hs.stallSaid) {
                hs.stallSaid = true;
                UE_LOGW("save_transfer: stall_world_stream_at_pct=%ld holding slot %d at %u/%u",
                        sStallPct, slot, hs.nextChunk, hs.chunkCount);
            }
            continue;
        }
        for (int n = 0; n < kChunksPerTick && hs.nextChunk < hs.chunkCount; ++n) {
            const size_t off = static_cast<size_t>(hs.nextChunk) * coop::net::kSaveChunkBytes;
            const size_t dataLen =
                (hs.blob.size() - off < coop::net::kSaveChunkBytes)
                    ? hs.blob.size() - off
                    : coop::net::kSaveChunkBytes;
            static uint8_t msg[4 + coop::net::kSaveChunkBytes];
            std::memcpy(msg, &hs.nextChunk, 4);
            std::memcpy(msg + 4, hs.blob.data() + off, dataLen);
            if (!g_session->TrySendReliableToSlot(
                    slot, coop::net::ReliableKind::SaveTransferChunk, msg,
                    static_cast<int>(4 + dataLen))) {
                break;
            }
            ++hs.nextChunk;
        }
        {
            const uint64_t handed =
                static_cast<uint64_t>(hs.nextChunk) * coop::net::kSaveChunkBytes;
            const uint64_t size = hs.blob.size();
            coop::join_beacon::NotePhase(slot, coop::net::HostJoinPhase::StreamingWorld,
                                         static_cast<uint32_t>(handed < size ? handed : size),
                                         static_cast<uint32_t>(size));
        }
        if (hs.nextChunk >= hs.chunkCount) {
            UE_LOGI("save_transfer: slot %d stream complete (%u chunks)", slot, hs.chunkCount);
            std::vector<uint8_t>().swap(hs.blob);
            hs = HostStream{};
        }
    }
    coop::join_window_baseline::TickLateArm();
}

void CancelForSlot(int peerSlot) {
    if (peerSlot < 1 || peerSlot >= coop::net::kMaxPeers) return;
    if (g_host[peerSlot].active) {
        UE_LOGI("save_transfer: slot %d left mid-stream -- cancelled", peerSlot);
    } else if (g_host[peerSlot].waitWorld) {
        UE_LOGI("save_transfer: slot %d left while waiting for host world", peerSlot);
    }
    std::vector<uint8_t>().swap(g_host[peerSlot].blob);
    g_host[peerSlot] = HostStream{};
    g_asked[peerSlot] = false;
    g_worldTaken[peerSlot] = false;
    coop::meadow_db_sync::CancelJoinSnapshot(peerSlot);
    coop::signal_sync::CancelJoinSnapshot(peerSlot);
    coop::email_sync::CancelJoinSnapshot(peerSlot);
    coop::download_arm_sync::CancelJoinSnapshot(peerSlot);
    coop::join_window_baseline::ClearForSlot(peerSlot);
}

void ClientArm() {
    std::lock_guard<std::mutex> lk(g_cliMu);
    g_cliState = ClientState::WaitingBegin;
    g_cliArmed = true;
    g_cliRequested = false;
    g_cliHaveBegin = false;
    g_cliChunksSeen = 0;
    g_cliTotal = g_cliChunkCount = g_cliCrc = 0;
    g_cliGameMode = 0;
    g_cliSidecarBytes = 0;
    g_cliBuf.clear();
    UE_LOGI("save_transfer: client ARMED (will request host save)");
}

void ClientNoteConnected() {
    std::lock_guard<std::mutex> lk(g_cliMu);
    if (!g_cliArmed || g_cliRequested || !g_session) return;
    g_cliRequested = true;
    g_session->SendReliableToSlot(0, coop::net::ReliableKind::SaveTransferRequest, nullptr, 0);
    UE_LOGI("save_transfer: SaveTransferRequest sent to host");
}

void OnBegin(const coop::net::SaveTransferBeginPayload& p) {
    std::lock_guard<std::mutex> lk(g_cliMu);
    if (!g_cliArmed) return;
    if (!ue_wrap::game_mode::IsValid(p.gameMode)) {
        UE_LOGE("save_transfer: Begin carries invalid mode %u -- failing",
                static_cast<unsigned>(p.gameMode));
        g_cliState = ClientState::Failed;
        return;
    }
    g_cliGameMode = p.gameMode;
    if (p.totalBytes == 0) {
        g_cliState = ClientState::NoSaveAvailable;
        UE_LOGW("save_transfer: host reports no save available -- fresh world in mode %u",
                static_cast<unsigned>(p.gameMode));
        return;
    }
    if (g_cliHaveBegin) {
        UE_LOGE("save_transfer: second Begin during active transfer -- failing");
        g_cliState = ClientState::Failed;
        return;
    }
    g_cliHaveBegin = true;
    g_cliTotal = p.totalBytes;
    g_cliChunkCount = p.chunkCount;
    g_cliCrc = p.crc32;
    g_cliSidecarBytes = p.sidecarBytes;
    if (p.totalBytes <= 64u * 1024u * 1024u) {
        g_cliBuf.reserve(p.totalBytes);
    }
    if (g_cliState == ClientState::WaitingBegin) g_cliState = ClientState::Receiving;
    UE_LOGI("save_transfer: Begin -- %u bytes in %u chunks (crc=0x%08X mode=%u sidecar=%u B)",
            p.totalBytes, p.chunkCount, p.crc32, p.gameMode, p.sidecarBytes);
    MaybeFinishLocked_();
}

ClientState GetClientState() {
    std::lock_guard<std::mutex> lk(g_cliMu);
    return g_cliState;
}

void GetProgress(uint32_t& doneBytes, uint32_t& totalBytes) {
    std::lock_guard<std::mutex> lk(g_cliMu);
    totalBytes = g_cliTotal;
    doneBytes = (g_cliState == ClientState::ReadySlotWritten)
                    ? g_cliTotal
                    : static_cast<uint32_t>(g_cliBuf.size());
}

uint8_t ReceivedGameMode() {
    std::lock_guard<std::mutex> lk(g_cliMu);
    return g_cliGameMode;
}

void CleanupStaleSlotsAtBoot() {
    const std::wstring dir = coop::save_guard::SaveGamesDir();
    if (dir.empty()) return;
    std::vector<ue_wrap::bridge::DirEntryInfo> entries;
    if (!ue_wrap::bridge::ListDirWide(dir, entries)) return;
    const int64_t nowSec = static_cast<int64_t>(std::time(nullptr));
    for (const auto& e : entries) {
        if (e.name.rfind(L"zcoop_", 0) != 0) continue;
        if (e.mtimeSec > 0 && (nowSec - e.mtimeSec) > 3600) {
            DeleteFileLogged_(JoinPath(dir, e.name));
        }
    }
}

void OnDisconnect() {
    {
        std::lock_guard<std::mutex> lk(g_cliMu);
        g_cliState = ClientState::Idle;
        g_cliArmed = false;
        g_cliRequested = false;
        g_cliHaveBegin = false;
        g_cliChunksSeen = 0;
        g_cliSidecarBytes = 0;
        g_cliTotal = 0;
        g_cliChunkCount = 0;
        g_cliCrc = 0;
        g_cliGameMode = 0;
        g_cliBuf.clear();
        g_cliBuf.shrink_to_fit();
    }
    coop::save_identity_bind::OnDisconnect();
    const std::wstring dir = coop::save_guard::SaveGamesDir();
    if (!dir.empty()) {
        const std::wstring base = CoopSlotFileNameNoExt_();
        DeleteFileLogged_(JoinPath(dir, base + L".sav"));
        DeleteFileLogged_(JoinPath(dir, base + L".sav.part"));
    }
    for (int slot = 0; slot < coop::net::kMaxPeers; ++slot) {
        std::vector<uint8_t>().swap(g_host[slot].blob);
        g_host[slot] = HostStream{};
        g_asked[slot] = false;
        g_worldTaken[slot] = false;
        coop::join_window_baseline::ClearForSlot(slot);
    }
}

bool WorldTakenFor(int peerSlot) {
    return peerSlot >= 1 && peerSlot < coop::net::kMaxPeers && g_worldTaken[peerSlot];
}

}  // namespace coop::save_transfer
