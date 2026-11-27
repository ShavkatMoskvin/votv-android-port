// coop/session/phase3_b292_stubs.cpp -- non-gameplay stubs (dev drills, censuses, probes,
// kerfur diagnostic census, and PC ImGui overlay facade) so b292 gameplay modules link
// cleanly on Android without dev-lane or DX overlay bloat.

#include "ue_wrap/actors/prop.h"
#include "ue_wrap/core/types.h"

#include "coop/dev/announce_hold.h"
#include "coop/dev/container_parity.h"
#include "coop/dev/container_route_census.h"
#include "coop/dev/container_writer_probe.h"
#include "coop/dev/cord_pos_drill.h"
#include "coop/dev/dependency_dump.h"
#include "coop/dev/desk_diag.h"
#include "coop/dev/dronesack_drill.h"
#include "coop/dev/eid_lifetime_trace.h"
#include "coop/dev/food_clock_probe.h"
#include "coop/dev/force_overdestroy_test.h"
#include "coop/dev/join_minimized_drill.h"
#include "coop/dev/join_window_pos_trace.h"
#include "coop/dev/kerfur_census.h"
#include "coop/dev/pile_defer_drill.h"
#include "coop/dev/pile_defer_report.h"
#include "coop/dev/pile_late_load.h"
#include "coop/dev/prop_birth_key_probe.h"
#include "coop/dev/prop_syncer_drill.h"
#include "coop/dev/rig_verdict_selftest.h"
#include "coop/dev/rng_roll_census.h"
#include "coop/dev/spawn_match_probe.h"
#include "coop/dev/spawn_order_probe.h"
#include "coop/dev/swinger_drill.h"
#include "coop/dev/weather_probe.h"
#include "ui/imgui_overlay.h"

#include <atomic>
#include <cstdint>

namespace coop::kerfur_census {
void Tick() {}
void Reset() {}
}  // namespace coop::kerfur_census

namespace coop::dev::announce_hold {
namespace { std::atomic<bool> g_held{false}; }
void Set(bool on) { g_held.store(on, std::memory_order_release); }
bool Held() { return g_held.load(std::memory_order_acquire); }
}  // namespace coop::dev::announce_hold

namespace coop::dev::container_parity {
void Enable() {}
bool SendReport(coop::net::Session& /*session*/) { return false; }
void OnChunk(const coop::net::BlobChunkPayload& /*chunk*/, uint8_t /*senderSlot*/) {}
bool TakeReport(Report& /*out*/) { return false; }
bool JudgeReport(const Report& /*report*/, std::string& firstFail) { firstFail.clear(); return true; }
void Tick() {}
void OnDisconnect() {}
}  // namespace coop::dev::container_parity

namespace coop::dev::container_route_census {
uint64_t UnixMs() { return 0; }
bool IsEnabled() { return false; }
bool IsDrill() { return false; }
void Tick(coop::net::Session* /*session*/) {}
void OnDisconnect() {}
void OnVerb(const ue_wrap::script_gate::Call& /*call*/, bool /*take*/) {}
void NoteSliceSent(uint32_t /*eid*/) {}
void ReportNow(const char* /*why*/) {}
uint64_t RouteEntries(int /*route*/) { return 0; }
uint64_t R4Overlaps() { return 0; }
uint64_t R4ItemOverlaps() { return 0; }
uint64_t R4ItemOverlapsNoSim() { return 0; }
uint64_t FirstItemOverlapMs() { return 0; }
void MarkItemOverlaps() {}
R4Overlap LastR4Overlap() { return R4Overlap{}; }
uint64_t GenCalls() { return 0; }
uint64_t RouteVerbs(int /*route*/, bool /*take*/) { return 0; }
void MarkVerbs(int /*route*/, bool /*take*/) {}
uint64_t FirstVerbMs(int /*route*/, bool /*take*/) { return 0; }
Seams SeamsState(const char** dead) { if (dead) *dead = nullptr; return Seams::Pending; }
Quiet::Quiet() = default;
Quiet::~Quiet() = default;
}  // namespace coop::dev::container_route_census

namespace coop::dev::container_writer_probe {
void Tick(coop::net::Session* /*session*/) {}
void OnClientVerb(uint32_t /*eid*/, void* /*owner*/, const ue_wrap::script_gate::Call& /*c*/, bool /*take*/) {}
uint32_t ClientVerbsOf(uint32_t /*eid*/) { return 0; }
void OnDisconnect() {}
}  // namespace coop::dev::container_writer_probe

namespace coop::dev::cord_pos_drill {
void Install(coop::net::Session* /*s*/) {}
void Tick() {}
void OnDisconnect() {}
void OnMirrorBound(uint32_t /*eid*/, void* /*actor*/) {}
void OnMirrorHidden(uint32_t /*eid*/, void* /*actor*/) {}
}  // namespace coop::dev::cord_pos_drill

namespace coop::dev::dependency_dump {
void OnMilestone(const char* /*milestone*/) {}
}  // namespace coop::dev::dependency_dump

namespace coop::dev::desk_diag {
bool IsEnabled() { return false; }
void Install(coop::net::Session* /*session*/) {}
void Tick() {}
void NoteJoinAdopt() {}
}  // namespace coop::dev::desk_diag

namespace coop::dev::dronesack_drill {
bool IsEnabled() { return false; }
void Tick(coop::net::Session* /*s*/) {}
void OnDisconnect() {}
void NoteDestroy(void* /*actor*/, void* /*caller*/) {}
void NoteBroadcast(void* /*actor*/) {}
void NoteWirePropDestroy(uint32_t /*eid*/, const char* /*key*/, uint8_t /*keyLen*/, int /*slot*/) {}
}  // namespace coop::dev::dronesack_drill

namespace coop::dev::eid_lifetime_trace {
bool IsEnabled() { return false; }
void RecordCaptureEid(void* /*actor*/, uint32_t /*eid*/) {}
void CheckWireEid(void* /*actor*/, uint32_t /*wireEid*/) {}
void EmitVerdict() {}
}  // namespace coop::dev::eid_lifetime_trace

namespace coop::dev::food_clock_probe {
bool IsEnabled() { return false; }
void NotePublish(void* /*actor*/, const std::wstring& /*key*/, const ue_wrap::save_record::SaveRecord& /*rec*/) {}
void NoteApply(void* /*actor*/, const std::wstring& /*key*/, const ue_wrap::save_record::SaveRecord& /*sent*/) {}
void NoteRefused(void* /*actor*/) {}
void Tick() {}
void OnDisconnect() {}
}  // namespace coop::dev::food_clock_probe

namespace coop::dev::force_overdestroy_test {
bool HostSkipChipPileExpression() { return false; }
bool FloorDisabledForTest() { return false; }
}  // namespace coop::dev::force_overdestroy_test

namespace coop::dev::join_minimized_drill {
void OnFrameTail() {}
void OnMilestone(const char* /*milestone*/) {}
}  // namespace coop::dev::join_minimized_drill

namespace coop::dev::join_window_pos_trace {
bool IsEnabled() { return false; }
void ArmForJoin() {}
void NoteSnapshotExpression(const std::wstring& /*key*/, uint32_t /*eid*/, void* /*actor*/,
                            const ue_wrap::FVector& /*hostPos*/, bool /*hostHeld*/) {}
void NoteRecreateRebind(const std::wstring& /*key*/, uint32_t /*eid*/, void* /*actor*/) {}
void EmitVerdictAtQuiescence() {}
}  // namespace coop::dev::join_window_pos_trace

namespace coop::dev::pile_defer_drill {
void Tick(coop::net::Session* /*session*/) {}
void OnDisconnect() {}
void NoteDeferred(uint32_t /*eid*/) {}
void NoteBound(uint32_t /*eid*/) {}
void NoteGivenUp(uint32_t /*eid*/) {}
void NoteMaterialised(uint32_t /*eid*/) {}
void NoteConvertAtDeferred(bool /*held*/) {}
}  // namespace coop::dev::pile_defer_drill

namespace coop::dev::pile_defer_report {
Arm ArmOf() { return Arm::Off; }
bool Send(coop::net::Session& /*session*/, const std::vector<coop::net::DevParityEntry>& /*rows*/) { return false; }
void OnChunk(const coop::net::BlobChunkPayload& /*chunk*/, uint8_t /*senderSlot*/) {}
bool TakeReport(Report& /*out*/) { return false; }
void Tick() {}
void OnDisconnect() {}
}  // namespace coop::dev::pile_defer_report

namespace coop::dev::pile_late_load {
bool On() { return false; }
void NoteLoadCaught(void* /*clump*/) {}
void NoteDeferred(uint32_t /*eid*/, const ue_wrap::FVector& /*key*/, bool /*wantClump*/) {}
uint32_t ChosenEid() { return 0; }
bool ChoseThisSession() { return false; }
void Tick() {}
void OnDisconnect() {}
}  // namespace coop::dev::pile_late_load

namespace coop::dev::prop_birth_key_probe {
bool IsEnabled() { return false; }
void NoteEnqueue(void* /*actor*/, const std::wstring& /*cls*/, const std::wstring& /*seamKey*/,
                 bool /*containerExtract*/) {}
void NoteBirth(void* /*actor*/) {}
void NoteDestroy(void* /*actor*/, void* /*caller*/, const coop::net::Session* /*s*/) {}
void NotePendingCapHit(void* /*actor*/) {}
void NoteParkEvict(const std::wstring& /*key*/) {}
void NoteKeyReadable(void* /*actor*/, int /*tries*/) {}
void NoteDrainExit(void* /*actor*/, const char* /*verdict*/, int /*tries*/, const std::wstring& /*key*/) {}
void EmitVerdict() {}
void Tick() {}
}  // namespace coop::dev::prop_birth_key_probe

namespace coop::dev::prop_syncer_drill {
bool IsEnabled() { return false; }
void Tick(coop::net::Session* /*s*/) {}
void OnFiller(uint32_t /*seq*/, uint32_t /*total*/) {}
void BeforeGrant(coop::net::Session& /*s*/, uint8_t /*slot*/) {}
void OnDisconnect() {}
}  // namespace coop::dev::prop_syncer_drill

namespace coop::dev::rig_verdict_selftest {
void OnMilestone(const char* /*milestone*/) {}
}  // namespace coop::dev::rig_verdict_selftest

namespace coop::dev::rng_roll_census {
bool IsEnabled() { return false; }
void Install(coop::net::Session* /*session*/) {}
void NotePassThrough(void* /*actorClass*/, bool /*isHostRole*/) {}
void Tick() {}
}  // namespace coop::dev::rng_roll_census

namespace coop::dev::spawn_match_probe {
bool IsEnabled() { return false; }
void NoteFuzzyScan(uint32_t /*wireEid*/, const std::wstring& /*wireKey*/, const std::wstring& /*cls*/,
                   const std::wstring& /*propName*/, const ue_wrap::FVector& /*anchor*/,
                   const ue_wrap::prop::NearbyTrace& /*trace*/) {}
void NoteFuzzyBound(void* /*actor*/, uint32_t /*wireEid*/, const std::wstring& /*wireKey*/, float /*takenDistCm*/) {}
void NoteDestroy(void* /*actor*/, uint32_t /*destroyEid*/) {}
void EmitVerdict() {}
void Tick() {}
}  // namespace coop::dev::spawn_match_probe

namespace coop::dev::spawn_order_probe {
bool IsEnabled() { return false; }
void ArmForJoin() {}
void NoteKeylessSpawn(void* /*newActor*/, Family /*family*/) {}
void EmitVerdictAtQuiescence() {}
}  // namespace coop::dev::spawn_order_probe

namespace coop::dev::swinger_drill {
bool IsEnabled() { return false; }
void Tick(coop::net::Session* /*session*/) {}
void OnDisconnect() {}
void NoteReleased(void* /*heldActor*/) {}
void NotePropPose(int /*slot*/, const coop::net::PropPoseSnapshot& /*pose*/, void* /*actor*/, void* /*mesh*/) {}
void NotePropUnresolved(int /*slot*/, const coop::net::PropPoseSnapshot& /*pose*/) {}
}  // namespace coop::dev::swinger_drill

namespace coop::dev::weather_probe {
void Tick(coop::net::Session* /*session*/) {}
}  // namespace coop::dev::weather_probe

namespace ui::imgui_overlay {
bool Init() { return true; }
bool HandleWindowMessage(void* /*hwnd*/, unsigned /*msg*/, uintptr_t /*wParam*/, intptr_t /*lParam*/,
                         intptr_t& /*result*/) { return false; }
void OnMilestone(const char* /*milestone*/) {}
bool ImguiReady() { return true; }
void SetVisible(bool /*visible*/) {}
}  // namespace ui::imgui_overlay
