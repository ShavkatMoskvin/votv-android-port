// coop/session/phase3_lane_stubs.cpp -- non-gameplay stubs (dev lanes/probes, disabled voice chat,
// desktop-ImGui UI hooks, and Android multiplayer_menu reflection bridge).

#include "coop/config/config_ini_read.h"
#include "coop/dev/dev_lanes.h"
#include "coop/dev/heap_probe.h"
#include "coop/dev/leak_probe.h"
#include "coop/dev/perf_probe.h"
#include "coop/dev/puppet_head_probe.h"
#include "coop/dev/restore_vitals.h"
#include "coop/voice/voice_chat.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/script_gate.h"
#include "ue_wrap/core/ue_bridge.h"
#include "ue_wrap/world/world_singleton.h"
#include "ui/chat_input.h"
#include "ui/coop_touch_ui.h"
#include "ui/join_curtain.h"
#include "ui/multiplayer_menu.h"
#include "ui/voice_panel.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace coop::dev::dev_lanes {
void Install(coop::net::Session&) {}
void EndSession() {}
void RearmSelftests() {}
void TickDrills(coop::net::Session&) {}
void TickLoadWindow(coop::net::Session&) {}
void TickInventory(coop::net::Session&) {}
void TickProbes(coop::net::Session&, bool, bool) {}
}  // namespace coop::dev::dev_lanes

namespace coop::dev::heap_probe { void Tick() {} }
namespace coop::dev::leak_probe { void Tick() {} }

namespace coop::dev::perf_probe {
namespace {

namespace GT = ue_wrap::game_thread;
namespace R = ue_wrap::reflection;

std::atomic<bool> g_armed{false};
bool g_initDone = false;
std::array<std::atomic<unsigned long long>, static_cast<size_t>(Bucket::Count)> g_buckets{};
unsigned long long g_lastSampleNs = 0;
unsigned long long g_framesInWindow = 0;
unsigned long long g_lastPE = 0;
unsigned long long g_lastPEGT = 0;
unsigned long long g_lastPECoop = 0;
unsigned long long g_lastSelfNs = 0;
unsigned long long g_lastSelfSamp = 0;
unsigned long long g_lastObsNs = 0;
std::array<unsigned long long, static_cast<size_t>(Bucket::Count)> g_lastBuckets{};

const char* kBucketNames[static_cast<size_t>(Bucket::Count)] = {
    "netPumpTick", "reaper", "localSend", "installObs", "interactable", "weatherConn",
    "itemConn", "trashWatch", "balance", "snapshotDrain", "remoteProp", "puppets",
    "eventFeed", "inputOwner", "nameplate", "roster", "overlayPresent",
};

}  // namespace

bool Enabled() {
    static const bool s_enabled =
        coop::config::internal::ReadIniValue("perf_probe", "0", nullptr, nullptr) == "1";
    return s_enabled;
}
bool Armed() { return g_armed.load(std::memory_order_relaxed); }
unsigned long long NowTicks() { return ue_wrap::bridge::MonotonicNs(); }
double TicksToMs(unsigned long long ticks) { return static_cast<double>(ticks) * 1e-6; }
void AddTicks(Bucket b, unsigned long long ticks) {
    if (!Armed()) return;
    const size_t idx = static_cast<size_t>(b);
    if (idx < g_buckets.size()) {
        g_buckets[idx].fetch_add(ticks, std::memory_order_relaxed);
    }
}
Scope::Scope(Bucket b)
    : b_(b), on_(Armed()), t0_(on_ ? NowTicks() : 0) {}
Scope::~Scope() {
    if (on_) AddTicks(b_, NowTicks() - t0_);
}
void Init() {
    if (g_initDone) return;
    g_initDone = true;
    if (!Enabled()) return;
    const bool selfTime =
        coop::config::internal::ReadIniValue("perf_probe_selftime", "0", nullptr, nullptr) == "1";
    GT::SetPerfCounting(/*countDispatches=*/true, selfTime);
    g_armed.store(true, std::memory_order_release);
    g_lastSampleNs = NowTicks();
    UE_LOGW("[perf] perf_probe armed on Android (selfTime=%d)", selfTime ? 1 : 0);
}
void NoteFrame() {
    if (Armed()) ++g_framesInWindow;
}
void Sample() {
    if (!Armed()) return;
    ++g_framesInWindow;
    const unsigned long long nowNs = NowTicks();
    const unsigned long long dtNs = nowNs - g_lastSampleNs;
    if (dtNs < 1000000000ull) return;
    g_lastSampleNs = nowNs;

    const double elapsed = static_cast<double>(dtNs) * 1e-9;
    const double frames = static_cast<double>(g_framesInWindow > 0 ? g_framesInWindow : 1);
    const double fps = static_cast<double>(g_framesInWindow) / elapsed;
    g_framesInWindow = 0;

    const unsigned long long pe = GT::PeDispatchCountTotal();
    const unsigned long long pegt = GT::PeDispatchCountGTTotal();
    const unsigned long long pecoop = GT::PeDispatchCountCoopTotal();
    const unsigned long long selfNs = GT::PeSelfNsTotal();
    const unsigned long long selfSamp = GT::PeSelfSampleTotal();
    const unsigned long long obsNs = GT::PeObserverBodyNsTotal();

    const unsigned long long dPE = pe - g_lastPE;
    const unsigned long long dPEGT = pegt - g_lastPEGT;
    const unsigned long long dCoop = pecoop - g_lastPECoop;
    const unsigned long long dSelf = selfNs - g_lastSelfNs;
    const unsigned long long dSamp = selfSamp - g_lastSelfSamp;
    const unsigned long long dObs = obsNs - g_lastObsNs;
    g_lastPE = pe; g_lastPEGT = pegt; g_lastPECoop = pecoop;
    g_lastSelfNs = selfNs; g_lastSelfSamp = selfSamp; g_lastObsNs = obsNs;

    std::wstring worstName = L"-";
    if (void* wf = GT::PeObserverWorstFn()) worstName = R::ToString(R::NameOf(wf));
    const double avgSelfNs = dSamp ? static_cast<double>(dSelf) / dSamp : 0.0;
    const double obsMsFr = (static_cast<double>(dObs) / frames) * 1e-6;

    std::string bucketsOut;
    for (size_t i = 0; i < g_buckets.size(); ++i) {
        const unsigned long long cur = g_buckets[i].load(std::memory_order_relaxed);
        const unsigned long long d = cur - g_lastBuckets[i];
        g_lastBuckets[i] = cur;
        const double msFr = (static_cast<double>(d) / frames) * 1e-6;
        if (i == 0 || msFr >= 0.05) {
            char cell[48];
            std::snprintf(cell, sizeof(cell), "%s%s=%.2f", bucketsOut.empty() ? "" : " ",
                          kBucketNames[i], msFr);
            bucketsOut += cell;
        }
    }

    const auto gs = ue_wrap::script_gate::GetStats();
    UE_LOGW("[perf] fps=%.1f | PE=%.0f/s (GT=%.0f OURS=%.0f) self=%.0fns/d | obs=%.2f ms/fr worst='%ls' %.2f ms | post=%d pre=%d intc=%d watches=%d+%d",
            fps, dPE / elapsed, dPEGT / elapsed, dCoop / elapsed, avgSelfNs,
            obsMsFr, worstName.c_str(), GT::PeObserverWorstNs() * 1e-6,
            GT::PostObserverCount(), GT::PreObserverCount(), GT::InterceptorCount(),
            gs.watches, gs.nameWatches);
    UE_LOGW("[perf] buckets ms/fr: %s", bucketsOut.c_str());
#if defined(__ANDROID__)
    const std::string worstUtf8 = ue_wrap::bridge::WideToUtf8(worstName);
    __android_log_print(
        ANDROID_LOG_INFO, "VotVPerf",
        "[perf] fps=%.1f | PE=%.0f/s (GT=%.0f OURS=%.0f) self=%.0fns/d | obs=%.2f ms/fr worst='%s' %.2f ms | post=%d pre=%d intc=%d watches=%d+%d",
        fps, dPE / elapsed, dPEGT / elapsed, dCoop / elapsed, avgSelfNs,
        obsMsFr, worstUtf8.c_str(), GT::PeObserverWorstNs() * 1e-6,
        GT::PostObserverCount(), GT::PreObserverCount(), GT::InterceptorCount(),
        gs.watches, gs.nameWatches);
    __android_log_print(ANDROID_LOG_INFO, "VotVPerf", "[perf] buckets ms/fr: %s", bucketsOut.c_str());
#endif
}
}  // namespace coop::dev::perf_probe

namespace coop::puppet_head_probe {
void Tick(void*, float, float, float) {}
}  // namespace coop::puppet_head_probe

namespace coop::dev::restore_vitals {
void SetSession(coop::net::Session*) {}
void Restore() {}
void SetStaminaLow() {}
void ApplyLocally() {}
}  // namespace coop::dev::restore_vitals

namespace coop::voice_chat {
void Install(coop::net::Session*) {}
void Tick() {}
void SubscribeRows() {}
void OnVoiceState(const coop::net::VoiceStatePayload&, uint8_t) {}
void ReplayPeerStatesToSlot(int) {}
void OnDisconnectSlot(int) {}
void OnDisconnect() {}
PeerVoiceState PeerVoiceStateFor(int) { return PeerVoiceState{}; }
VoiceIcon IconForSlot(int) { return VoiceIcon::None; }
VoiceIcon LocalHudIcon() { return VoiceIcon::None; }
bool Enabled() { return false; }
bool Muted() { return true; }
void SetMuted(bool) {}
float MicLevelDb() { return -127.0f; }
float MasterVolume() { return 1.0f; }
uint32_t Reopens() { return 0; }
void SetMasterVolume(float) {}
void GetUiSnapshot(UiSnapshot& out) { out = UiSnapshot{}; }
void SetSlotVolume(int, float) {}
float SlotVolume(int) { return 1.0f; }
void SetThresholdDb(float) {}
void SetGainDb(float) {}
void RequestDevicesRestart() {}
}  // namespace coop::voice_chat

namespace ui::chat_input {
bool IsOpen() { return false; }
void Open() {}
void Close() {}
void Render() {}
}  // namespace ui::chat_input

namespace coop::join_curtain {
void Show() {}
void BeginDismiss() {}
void Reset() {}
bool IsActive() { return false; }
bool AwaitingFade() { return false; }
uint64_t RenderPasses() { return 0; }
void Render() {}
}  // namespace coop::join_curtain

namespace coop::multiplayer_menu {
void Init() {}
void ForceInjectNow() {}
bool IsInjectedInto(void* /*menu*/) { return false; }
bool IsPauseMenuOpen() { return ui::coop_touch_ui::IsPauseMenuOpen(); }

void* GamemodeMenu() {
    namespace R = ue_wrap::reflection;
    void* gm = ue_wrap::world_singleton::Gamemode();
    if (!gm) return nullptr;
    static R::InstanceOffset sPauseMainMenuOff(L"pause_mainMenu");
    const int32_t off = sPauseMainMenuOff.Of(gm);
    if (off < 0) return nullptr;
    void* menu = *reinterpret_cast<void* const*>(reinterpret_cast<const uint8_t*>(gm) + off);
    return (menu && R::IsLive(menu)) ? menu : nullptr;
}

bool IsPauseInstance(void* menu) {
    namespace R = ue_wrap::reflection;
    if (!menu || !R::IsLive(menu)) return false;
    void* cls = R::ClassOf(menu);
    if (!cls) return false;
    static void* sMenuCls = nullptr;
    static int32_t sMenuClsIdx = -1;
    static int32_t sMenuClsSerial = 0;
    static int32_t sIsPauseOff = -1;
    static uint8_t sIsPauseMask = 0;
    if (cls != sMenuCls || !R::IsLiveByIndex(cls, sMenuClsIdx) ||
        R::SlotSerial(sMenuClsIdx) != sMenuClsSerial) {
        sMenuCls = cls;
        sMenuClsIdx = R::InternalIndexOf(cls);
        sMenuClsSerial = R::AllocateSlotSerial(sMenuClsIdx);
        sIsPauseOff = -1;
        sIsPauseMask = 0;
        R::FindBoolProperty(cls, L"isPause", sIsPauseOff, sIsPauseMask);
    }
    if (sIsPauseOff < 0 || sIsPauseMask == 0) return false;
    return (*(reinterpret_cast<const uint8_t*>(menu) + sIsPauseOff) & sIsPauseMask) != 0;
}

void* PauseMenu() {
    void* menu = GamemodeMenu();
    return IsPauseInstance(menu) ? menu : nullptr;
}

void* MenuTickFn() {
    static ue_wrap::CachedObjRef sMenuCls;
    static ue_wrap::CachedObjRef sMenuTickFn;
    if (sMenuTickFn.Alive()) return sMenuTickFn.Raw();
    if (!sMenuCls.Alive()) {
        sMenuCls.Set(ue_wrap::reflection::FindClass(L"ui_menu_C"));
    }
    if (sMenuCls.Raw()) {
        sMenuTickFn.Set(ue_wrap::reflection::FindFunction(sMenuCls.Raw(), L"Tick"));
    }
    return sMenuTickFn.Raw();
}
}  // namespace coop::multiplayer_menu

namespace ui::voice_panel {
void Toggle() {}
void Close() {}
bool IsOpen() { return false; }
void Render() {}
void CommitAbandonedDrag() {}
}  // namespace ui::voice_panel
