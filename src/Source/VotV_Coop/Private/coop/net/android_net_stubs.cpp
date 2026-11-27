// coop/net/android_net_stubs.cpp -- minimal dev/shutdown stubs for Android builds.
//
// P2P/ICE/TURN/Signaling is enabled via libGameNetworkingSockets_s.a (ENABLE_ICE=ON +
// USE_STEAMWEBRTC=ON), signaling_client.cpp, signaling_proof.cpp, and ice_config.cpp.

#include "coop/dev/wire_census.h"
#include "coop/session/shutdown.h"
#include "ue_wrap/core/log.h"

#include <atomic>

namespace coop::dev::wire_census {

bool Enabled() { return false; }
void Tick() {}
void NoteStream(int /*routeSlot*/, unsigned /*msgType*/) {}
void NoteReliable(int /*routeSlot*/, unsigned /*kind*/) {}

}  // namespace coop::dev::wire_census

namespace coop::shutdown {
namespace {
std::atomic<bool> g_shuttingDown{false};
coop::net::Session* g_session = nullptr;
}  // namespace

bool IsShuttingDown() { return g_shuttingDown.load(std::memory_order_acquire); }

void SetSession(coop::net::Session* session) {
    if (!g_session && session) g_session = session;
}

void OnWindowMessage(void* /*hwnd*/, unsigned /*msg*/, uintptr_t /*wp*/) {}
void OnWindowMessageForwarded(unsigned /*msg*/, intptr_t /*result*/) {}
void UpdateWindowTitle() {}

void DoShutdown() {
    g_shuttingDown.store(true, std::memory_order_release);
}

void FlushLogAtProcessExit() {
    ue_wrap::log::Flush();
}

}  // namespace coop::shutdown
