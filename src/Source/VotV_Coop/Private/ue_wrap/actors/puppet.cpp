#include "ue_wrap/actors/puppet.h"
#include "puppet_internal.h"  // offset templates, g_meshComp, LiveAnimInstance

#include "ue_wrap/core/component_calls.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/core/game_thread.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/reflected_offset.h"
#include "ue_wrap/core/ue_android_offsets.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>

namespace ue_wrap::puppet {

namespace P = profile;
namespace R = reflection;
namespace E = engine;
namespace GT = game_thread;

// Puppet actor -> its cached SkeletalMeshComponent, so Drive() does not walk GUObjectArray
// every frame.
std::unordered_map<void*, ue_wrap::CachedObjRef> g_meshComp;

// The live AnimInstance running on a SkeletalMeshComponent.
void* LiveAnimInstance(void* skeletalMeshComponent) {
    return ue_wrap::android_off::SkeletalAnimInstanceOf(skeletalMeshComponent);
}

namespace {

// The puppet's animation is driven by writing Velocity + MovementMode on its OWN
// CharacterMovement each tick; the CMC tick is parked, so those fields are ours to own. The
// AnimBP's BlueprintUpdateAnimation reads them through Pawn -> Pawn.CMC on its own, exactly as
// it does for the possessed local player, so speed and the IK gate behave the same with no
// AnimInstance pointer plumbing.

// ---- kerfur head-look --------------------------------------------------------
// Guard for every lookAt / customLookAt access: is this AnimInstance a kerfur-family AnimBP?
// A different AnimBP holds unrelated fields at those offsets, so an unguarded write would
// corrupt foreign state. The class pointer resolves once and caches; it re-resolves while
// still null, because the BP class loads with the level and may arrive after the first NPC
// streams in.
bool IsKerfurAnimBP(void* anim) {
    if (!anim || !R::IsLive(anim)) return false;
    static ue_wrap::CachedObjRef s_kerfurAnimClass;
    if (!s_kerfurAnimClass.Alive()) s_kerfurAnimClass.Set(R::FindClass(P::name::AnimBPKerfurRegularClass));
    void* kerfurAnimClass = s_kerfurAnimClass.Raw();
    if (!kerfurAnimClass) return false;
    void* cls = R::ClassOf(anim);
    if (!cls) return false;
    if (cls == kerfurAnimClass) return true;
    void* kerfurBases[1] = { kerfurAnimClass };
    return R::IsDescendantOfAny(cls, kerfurBases, 1);
}

// An NPC's body skeletal-mesh component, the native ACharacter::Mesh slot. Real kerfur NPCs
// run the AnimBP on that slot and show their visible body there -- their own component list
// holds only particles, static meshes and outfits -- unlike mainPlayer_C, which uses
// mesh_playerVisible. Null if not resolvable.
void* NpcBodyMesh(void* actor) {
    return ue_wrap::android_off::CharacterMesh(actor);
}

// That mesh's live AnimInstance. Null if not resolvable.
void* NpcBodyAnimInstance(void* actor) {
    void* mesh = NpcBodyMesh(actor);
    return mesh ? LiveAnimInstance(mesh) : nullptr;
}

// Read and write the kerfur head-look on an already-resolved AnimInstance. Class-gated, and
// the offsets are reflection-resolved so a recook cannot silently move them. The write also
// sets customLookAt, which stops the AnimInstance's own BlueprintUpdateAnimation from
// overwriting lookAt with the local player's camera.
bool ReadLookAtOnAnim(void* anim, FVector& out) {
    if (!IsKerfurAnimBP(anim)) return false;
    const int32_t off = ue_wrap::reflected_offset::AnimBP_kerfur_lookAt();
    if (off < 0) return false;
    out = ReadAt<FVector>(anim, off);
    return true;
}
void WriteLookAtOnAnim(void* anim, const FVector& target) {
    if (!IsKerfurAnimBP(anim)) return;
    const int32_t lookOff   = ue_wrap::reflected_offset::AnimBP_kerfur_lookAt();
    const int32_t customOff = ue_wrap::reflected_offset::AnimBP_kerfur_customLookAt();
    if (lookOff < 0 || customOff < 0) return;
    WriteAt<FVector>(anim, lookOff, target);
    WriteAt<bool>(anim, customOff, true);
    static bool s_loggedDrive = false;
    if (!s_loggedDrive) { s_loggedDrive = true;
        UE_LOGI("puppet: kerfur head-look drive active -- wrote lookAt=(%.0f,%.0f,%.0f) + customLookAt=true (first; class-gate passed)",
                target.X, target.Y, target.Z); }
}

// The head-look state-gate defeat hook lives in puppet_spawn.cpp, beside its only install
// site on the spawn path.
}  // namespace

void* GetMeshPlayerVisibleAsset(void* mainPlayerPawn) {
    void* comp = GetMeshPlayerVisibleComponent(mainPlayerPawn);
    if (!comp) {
        UE_LOGW("puppet: local mesh_playerVisible component null");
        return nullptr;
    }
    void* meshAsset = ue_wrap::android_off::SkeletalMeshAssetOf(comp);
    UE_LOGI("puppet: local skin = %ls (comp=%p asset=%p)",
            R::ClassNameOf(meshAsset).c_str(), comp, meshAsset);
    DumpAnimState(L"local", comp);
    return meshAsset;
}

void* GetMeshPlayerVisibleComponent(void* mainPlayerPawn) {
    if (!mainPlayerPawn || !R::IsLive(mainPlayerPawn)) return nullptr;
    const int32_t off = ue_wrap::android_off::Off_MainPlayer_mesh_playerVisible(R::ClassOf(mainPlayerPawn));
    return ReadPtr(mainPlayerPawn, off);
}

void* GetMeshPlayerVisibleAnimClass(void* mainPlayerPawn) {
    void* comp = GetMeshPlayerVisibleComponent(mainPlayerPawn);
    if (!comp) return nullptr;
    void* animClass = ue_wrap::android_off::SkeletalAnimClassOf(comp);
    UE_LOGI("puppet: local AnimClass = %ls (%p)", R::ClassNameOf(animClass).c_str(), animClass);
    return animClass;
}

void* GetNativeBodyMeshComponent(void* mainPlayerActor) {
    return ue_wrap::android_off::CharacterMesh(mainPlayerActor);
}

void* GetComponentSkeletalMeshAsset(void* skinnedComponent) {
    return ue_wrap::android_off::SkeletalMeshAssetOf(skinnedComponent);
}

void* GetSkeletalMeshComponent(void* puppetActor) {
    if (!puppetActor) return nullptr;
    if (!R::IsLive(puppetActor)) { g_meshComp.erase(puppetActor); return nullptr; }
    auto it = g_meshComp.find(puppetActor);
    if (it != g_meshComp.end()) {
        if (void* liveComp = it->second.Get()) return liveComp;
        g_meshComp.erase(it);
    }
    void* comp = GetMeshPlayerVisibleComponent(puppetActor);
    if (comp && !R::IsLive(comp)) comp = nullptr;
    if (comp) g_meshComp[puppetActor].Set(comp);
    return comp;
}

void DumpKerfurHeadGraph(void* /*skeletalMeshComponent*/) {
}

void DumpAnimState(const wchar_t* label, void* skeletalMeshComponent) {
    void* anim = LiveAnimInstance(skeletalMeshComponent);
    if (!anim) {
        UE_LOGW("puppet: [%ls] AnimInstance NULL (comp=%p) -> mesh has no live AnimBP "
                "(would render as a static/reference-pose stick)", label, skeletalMeshComponent);
        return;
    }
    const float spd = ReadAt<float>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_spd());
    const float walkSpeed = ReadAt<float>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_walkSpeed());
    // animWalkAlpha and animWalkRate are dumped as observable AnimBP state only. They do not gate
    // idle-versus-walk: the local body walks with animWalkAlpha at 0. spd is the locomotion
    // driver, the BlendSpace X input.
    const float animWalkAlpha = ReadAt<float>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_animWalkAlpha());
    const float animWalkRate = ReadAt<float>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_animWalkRate());
    void* pawn = ReadPtr(anim, ue_wrap::reflected_offset::AnimBP_kerfur_Pawn());
    void* ctrl = ReadPtr(anim, ue_wrap::reflected_offset::AnimBP_kerfur_Controller());
    void* movement = ReadPtr(anim, ue_wrap::reflected_offset::AnimBP_kerfur_Movement());
    void* kerfur = ReadPtr(anim, ue_wrap::reflected_offset::AnimBP_kerfur_kerfur());
    const bool useLegIK = ReadAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_useLegIK());
    const bool isFace = ReadAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_isFace());
    const bool lookingAtPlayer = ReadAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_lookingAtPlayer());
    UE_LOGI("puppet: [%ls] AnimInstance=%ls(%p) spd=%.1f walkSpeed=%.1f "
            "animWalkAlpha=%.2f animWalkRate=%.2f "
            "Pawn=%p Controller=%p Movement=%p kerfur=%p "
            "useLegIK=%d isFace=%d lookingAtPlayer=%d",
            label, R::ClassNameOf(anim).c_str(), anim, spd, walkSpeed,
            animWalkAlpha, animWalkRate,
            pawn, ctrl, movement, kerfur, useLegIK, isFace, lookingAtPlayer);
}

void DriveHeadLookAtWorld(void* puppetActor, const FVector& worldTarget) {
    void* comp = GetSkeletalMeshComponent(puppetActor);
    // The actor slot can still pass IsLive for a tick while its child component is being torn
    // down, so re-check the component before reading its AnimScriptInstance.
    if (!comp || !R::IsLive(comp)) return;
    void* anim = LiveAnimInstance(comp);
    if (!anim) return;

    // Drive the head through the kerfur native lookAt pipeline. The visible head and neck twist
    // comes from two FAnimNode_LookAt nodes -- head at alpha 1.0, neck at 0.5, 45 degrees of clamp
    // each -- aiming at the AnimBP's lookAt vector, which a native PropertyAccess fast-path copies
    // into LookAtLocation every tick. Writing lookAt with customLookAt set therefore makes our
    // world target the nodes' input, and stops BlueprintUpdateAnimation from re-aiming lookAt at
    // the local PlayerCameraManager, which would make every puppet head track the observer.
    // This is the same write DriveKerfurLookAt uses for an NPC mirror, applied to the puppet's own
    // instances, so NPC head-follow is untouched.
    WriteLookAtOnAnim(anim, worldTarget);

    // The puppet renders two overlapped bodies: mesh_playerVisible is attached to the native
    // ACharacter::Mesh slot with the same skin asset, and each ticks its own kerfur AnimInstance.
    // In single-player the two stay identical because both auto-aim lookAt at the same local
    // camera; driving only one breaks that, and the un-driven head keeps following the observer.
    // Drive both with the same target. Each write is class-gated, and the dedupe guard covers a
    // future single-mesh refactor.
    void* meshSlot = ue_wrap::android_off::CharacterMesh(puppetActor);
    if (meshSlot && meshSlot != comp && R::IsLive(meshSlot)) {
        if (void* slotAnim = LiveAnimInstance(meshSlot)) {
            if (slotAnim != anim) WriteLookAtOnAnim(slotAnim, worldTarget);
        }
    }
}

bool ReadPuppetHeadLookProbe(void* puppetActor, PuppetHeadLookProbe& out) {
    out = {};
    void* comp = GetSkeletalMeshComponent(puppetActor);
    if (!comp || !R::IsLive(comp)) return false;
    void* anim = LiveAnimInstance(comp);
    if (anim && IsKerfurAnimBP(anim)) {
        out.lookingAtPlayer = ReadAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_lookingAtPlayer());
        out.customLookAt    = ReadAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_customLookAt());
        out.haveGates = true;
    }
    ue_wrap::FRotator hr{}, nr{};
    if (E::GetBoneWorldRotationByName(comp, L"head", hr)) {
        out.headWorldYaw = hr.Yaw; out.headWorldPitch = hr.Pitch; out.haveHead = true;
    }
    if (E::GetBoneWorldRotationByName(comp, L"neck", nr)) {
        out.neckWorldYaw = nr.Yaw; out.haveNeck = true;
    }
    return out.haveGates || out.haveHead;
}

bool ReadKerfurLookAt(void* npcActor, FVector& outWorldTarget) {
    return ReadLookAtOnAnim(NpcBodyAnimInstance(npcActor), outWorldTarget);
}

void DriveKerfurLookAt(void* npcActor, const FVector& worldTarget) {
    WriteLookAtOnAnim(NpcBodyAnimInstance(npcActor), worldTarget);
}

bool ReadKerfurBodyYaw(void* npcActor, float& outYaw) {
    // The kerfur actor BP aims the visible body by rotating the mesh's world rotation, decoupled
    // from the actor root, per peer toward the local player. Read the resolved mesh world yaw on
    // the host so the mirror can reproduce it. Kerfur-family only.
    void* mesh = NpcBodyMesh(npcActor);
    if (!mesh || !IsKerfurAnimBP(LiveAnimInstance(mesh))) return false;
    outYaw = ue_wrap::engine::GetComponentWorldRotation(mesh).Yaw;
    return true;
}

void DriveKerfurBodyYaw(void* npcActor, float yaw) {
    // Drive a mirror kerfur's body facing by setting the mesh's world rotation to the streamed
    // yaw. The mirror's actor tick is off, so the BP's per-tick mesh rotation never runs there and
    // cannot clobber this. Must be called AFTER SetActorRotation: moving the actor root re-bases
    // this child mesh's world transform.
    void* mesh = NpcBodyMesh(npcActor);
    if (!mesh || !IsKerfurAnimBP(LiveAnimInstance(mesh))) return;
    ue_wrap::engine::SetComponentWorldRotation(mesh, ue_wrap::FRotator{0.f, yaw, 0.f});
}

void DriveCharacterMovement(void* puppetActor,
                            const FVector& worldVelocity,
                            bool inAir) {
    void* cmc = ue_wrap::android_off::CharacterMovement(puppetActor);
    if (cmc) ue_wrap::android_off::DriveMovementVelocityAndModeRaw(
        cmc, worldVelocity.X, worldVelocity.Y, worldVelocity.Z, inAir);
}

void DriveSprintWalkSpeed(void* puppetActor, bool sprinting) {
    void* cmc = ue_wrap::android_off::CharacterMovement(puppetActor);
    if (cmc) ue_wrap::android_off::DriveMovementMaxWalkSpeedRaw(cmc, sprinting);
}

bool ReadCharacterIsFalling(void* actor) {
    void* cmc = ue_wrap::android_off::CharacterMovement(actor);
    return cmc ? ue_wrap::android_off::IsMovementFallingRaw(cmc) : false;
}

bool ReadCharacterIsWalking(void* actor, bool& walking) {
    void* cmc = ue_wrap::android_off::CharacterMovement(actor);
    if (!cmc) return false;
    walking = ue_wrap::android_off::MovementModeOf(cmc) == 1;  // MOVE_Walking
    return true;
}

bool SetBurningFlame(void* mainPlayerActor, bool on) {
    if (!mainPlayerActor || !R::IsLive(mainPlayerActor)) return false;
    static void* sCls = nullptr;
    static int32_t sOffEffect = -1;
    void* const cls = R::ClassOf(mainPlayerActor);
    if (cls != sCls) { sCls = cls; sOffEffect = R::FindPropertyOffset(cls, L"burningEffect"); }
    if (sOffEffect < 0) return false;
    void* const effect = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(mainPlayerActor) + sOffEffect);
    if (!effect || !R::IsLive(effect)) return false;
    return ue_wrap::component_calls::SetActive(effect, on, /*reset=*/false);
}

void DisableCharacterTicks(void* actor) {
    if (!actor || !R::IsLive(actor)) return;
    DisableMovementTick(actor);
    E::SetActorTickEnabled(actor, false);
}

void DisableMovementTick(void* actor) {
    if (void* cmc = ue_wrap::android_off::CharacterMovement(actor)) {
        E::SetComponentTickEnabled(cmc, false);
    }
}

}  // namespace ue_wrap::puppet
