// ue_wrap/actors/puppet_spawn.cpp -- the puppet spawn path: the inert mainPlayer_C spawn, its
// neutering and rig, the public SpawnPuppet wrapper, and the head-look state-gate hook whose only
// install site is this path. The shared privates (the raw read and write templates, the
// mesh-component cache, LiveAnimInstance) come from puppet_internal.h. Game thread only.

#include "ue_wrap/actors/puppet.h"
#include "puppet_internal.h"  // ReadPtr/ReadAt/WriteAt + g_meshComp + LiveAnimInstance

#include "ue_wrap/core/cached_obj_ref.h"
#include "ue_wrap/core/call.h"
#include "ue_wrap/engine/engine.h"
#include "ue_wrap/core/log.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/world/world_singleton.h"
#include "ue_wrap/core/reflected_offset.h"
#include "ue_wrap/core/sdk_profile.h"
#include "ue_wrap/core/ue_android_offsets.h"
#include "ue_wrap/core/ufunction_hook.h"
#include "ue_wrap/facts/function_row.h"

#include <cstdint>
#include <string>

namespace ue_wrap::puppet {

namespace P = profile;
namespace R = reflection;
namespace E = engine;

UE_FACT_FN(kRowBlueprintUpdateAnimation, "puppet_spawn", nullptr, L"BlueprintUpdateAnimation", RuntimeClass);
namespace E = engine;

namespace {

// The head-look state gate, puppets only. The two LookAt nodes are the whole sub-graph of state
// lookAtPlayer in the AnimBP's trunk state machine, and lookingAtPlayer (recomputed every anim
// update from the angle to the observer's camera, not the look target) is the transition rule:
// a puppet turned away from the observing player exits the state, the LookAt contribution
// crossfades to zero and the head snaps to neutral. A tick write cannot hold it, since the BP
// recomputes it after any write and before the state machine reads it; the seam is a Func hook
// on the AnimBP's own BlueprintUpdateAnimation, re-asserting the flag after the recompute. The
// hook fires for every instance of the shared AnimBP and writes only when the instance's outer
// chain is a mainPlayer_C with a null Controller, the puppet discriminator; kerfur NPCs and the
// local player are untouched.
void HeadGateBUAPost(void* /*context*/, void* animInstance, void* /*result*/) {
    if (!animInstance) return;
    void* comp = R::OuterOf(animInstance);   // UAnimInstance's outer = its USkeletalMeshComponent
    if (!comp) return;
    void* actor = R::OuterOf(comp);          // component's outer = the owning actor
    if (!actor) return;
    static ue_wrap::CachedObjRef sMainPlayerClass;
    if (!sMainPlayerClass.Alive()) sMainPlayerClass.Set(R::FindClass(P::name::MainPlayerClass));
    if (!sMainPlayerClass.Alive() || R::ClassOf(actor) != sMainPlayerClass.Raw()) return;
    if (ue_wrap::android_off::PawnController(actor)) return;
    const int32_t off = ue_wrap::reflected_offset::AnimBP_kerfur_lookingAtPlayer();
    if (off < 0) return;
    WriteAt<bool>(animInstance, off, true);
}

void InstallHeadGateHook(void* animClass) {
    static ue_wrap::CachedObjRef s_hookedAnimClass;
    if (!animClass || (s_hookedAnimClass.Alive() && s_hookedAnimClass.Raw() == animClass)) return;
    s_hookedAnimClass.Set(animClass);
    const facts::Resolved resolved = facts::ResolveOn(kRowBlueprintUpdateAnimation, animClass);
    void* fn = resolved.Fn();
    if (!fn) {
        UE_LOGW("puppet: BlueprintUpdateAnimation not found on the AnimBP class -- head-look "
                "state gate stays native (head will freeze when back-turned)");
        return;
    }
    // The BP's own override, not the native UAnimInstance declaration: patching a super's Func
    // would hook every AnimInstance in the game.
    if (R::OuterOf(fn) != animClass) {
        UE_LOGW("puppet: BlueprintUpdateAnimation resolved on a SUPER class (fn=%p) -- refusing "
                "the head-gate hook (would fire for every AnimInstance)", fn);
        return;
    }
    const bool ok = ue_wrap::ufunction_hook::InstallPostHook(resolved, &HeadGateBUAPost);
    if (ok) {
        UE_LOGI("puppet: head-look state-gate hook installed -- post-BUA lookingAtPlayer=true on "
                "PUPPET instances only (the LookAt nodes live INSIDE state 'lookAtPlayer'; without "
                "this the AnimBP exits that state when the puppet faces away from the observer)");
    } else {
        // An ERROR line: a hook-table-full miss inside an INFO line once shipped a fix that worked
        // on one peer only.
        UE_LOGE("puppet: head-look state-gate hook FAILED to install -- puppet heads will snap "
                "to neutral when back-turned on THIS peer (see ufunction_hook error above)");
    }
}

}  // namespace

// The mainPlayer_C orphan spawn: the class's mesh_playerVisible carries the body, the IK bones
// and the AnimBP by class default; the per-screen systems are neutered and a few AnimBP flags
// flipped. The class default may carry no SkeletalMesh (the skin is applied at runtime by
// save-load and equipment graphs, which are suppressed here), so the caller passes the local
// player's current mesh asset and AnimClass.
static void* SpawnPuppetMainPlayer(const FVector& loc,
                                   void* skeletalMeshAsset,
                                   void* animClass,
                                   E::BeforeFinishFn beforeFinish,
                                   void* ctx) {
    void* cls = R::FindClass(P::name::MainPlayerClass);
    if (!cls) {
        UE_LOGE("puppet[MainPlayer]: mainPlayer_C class not found");
        return nullptr;
    }
    // The gamemode's mainPlayer reference is captured before the spawn: the orphan's BeginPlay
    // writes gamemode.mainPlayer = self, and the captured pointer is restored after, so the
    // gamemode's save, sleep and damage paths keep operating on the real local player.
    void* gamemode = world_singleton::Gamemode();
    void* gmMainPlayerBefore = nullptr;
    int32_t gmMainPlayerOff = -1;
    if (gamemode) {
        gmMainPlayerOff = ue_wrap::android_off::Off_MainGamemode_mainPlayer(R::ClassOf(gamemode));
        gmMainPlayerBefore = ReadPtr(gamemode, gmMainPlayerOff);
    } else {
        UE_LOGW("puppet[MainPlayer]: no live gamemode -- cannot capture mainPlayer pointer for restore");
    }
    void* actor = E::SpawnActor(cls, loc, /*inertPawn=*/true, beforeFinish, ctx);
    if (!actor) {
        UE_LOGE("puppet[MainPlayer]: SpawnActor(mainPlayer_C) failed");
        return nullptr;
    }
    if (gamemode && gmMainPlayerOff >= 0) {
        void* gmMainPlayerAfter = ReadPtr(gamemode, gmMainPlayerOff);
        if (gmMainPlayerAfter != gmMainPlayerBefore) {
            E::WriteObjectField(gamemode, static_cast<size_t>(gmMainPlayerOff), gmMainPlayerBefore);
            UE_LOGI("puppet[MainPlayer]: gamemode.mainPlayer was overwritten by orphan (%p -> %p); restored to %p",
                    gmMainPlayerBefore, gmMainPlayerAfter, gmMainPlayerBefore);
        }
    }
    void* mpCls = R::ClassOf(actor);
    const int32_t gmPtrOff = ue_wrap::android_off::Off_MainPlayer_GameMode(mpCls);
    if (gmPtrOff >= 0) {
        E::WriteObjectField(actor, static_cast<size_t>(gmPtrOff), nullptr);
        UE_LOGI("puppet[MainPlayer]: nulled orphan.GameMode @0x%X (disconnected from gamemode)", gmPtrOff);
    }

    const int32_t meshVisOff = ue_wrap::android_off::Off_MainPlayer_mesh_playerVisible(mpCls);
    void* meshComp = ReadPtr(actor, meshVisOff);
    if (!meshComp) {
        UE_LOGE("puppet[MainPlayer]: actor %p has no mesh_playerVisible (off=%d)", actor, meshVisOff);
        return actor;
    }
    g_meshComp[actor].Set(meshComp);

    if (void* cmc = ue_wrap::android_off::CharacterMovement(actor)) {
        E::SetComponentTickEnabled(cmc, false);
        UE_LOGI("puppet[MainPlayer]: disabled orphan CMC tick @ %p", cmc);
    }
    E::SetActorTickEnabled(actor, false);
    UE_LOGI("puppet[MainPlayer]: disabled orphan actor tick");

    if (void* pp1 = ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_PostProcess_overlays_OBSOLETE(mpCls))) {
        E::DestroyComponent(pp1, actor);
    }
    if (void* pp2 = ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_PostProcess_pl(mpCls))) {
        E::DestroyComponent(pp2, actor);
    }
    if (void* mic = ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_mic(mpCls))) {
        E::DestroyComponent(mic, actor);
    }
    if (void* arms = ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_arms(mpCls))) {
        E::SetComponentVisible(arms, /*visible=*/false, /*propagate=*/false);
    }
    if (void* playermodel = ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_playermodel(mpCls))) {
        E::SetComponentVisible(playermodel, /*visible=*/false, /*propagate=*/false);
    }

    void* nativeSlot = ue_wrap::android_off::CharacterMesh(actor);
    if (skeletalMeshAsset) {
        const bool setOk = E::SetSkeletalMesh(meshComp, skeletalMeshAsset);
        void* after = ue_wrap::android_off::SkeletalMeshAssetOf(meshComp);
        UE_LOGI("puppet[MainPlayer]: copied skin asset %p onto mesh_playerVisible "
                "(SetSkeletalMesh ret=%d, field-after=%p, matches=%d)",
                skeletalMeshAsset, setOk ? 1 : 0, after, (after == skeletalMeshAsset) ? 1 : 0);
        if (nativeSlot && R::IsLive(nativeSlot)) {
            E::SetSkeletalMesh(nativeSlot, skeletalMeshAsset);
        }
    } else {
        UE_LOGW("puppet[MainPlayer]: no skin asset provided -- puppet will render class default");
    }
    if (animClass) {
        E::SetAnimClass(meshComp, animClass);
        UE_LOGI("puppet[MainPlayer]: applied local AnimClass %p onto mesh_playerVisible", animClass);
    } else {
        UE_LOGW("puppet[MainPlayer]: no AnimClass provided -- mesh may render in reference pose");
    }

    E::SetAnimTickAlways(meshComp);
    E::SetComponentVisible(meshComp, true);

    void* meshSlotComp = nativeSlot;
    if (animClass && meshSlotComp && R::IsLive(meshSlotComp)) {
        E::SetAnimClass(meshSlotComp, animClass);
    }
    if (meshSlotComp && R::IsLive(meshSlotComp)) {
        FVector relLoc{};
        ue_wrap::android_off::SceneRelativeLocation(meshSlotComp, relLoc.X, relLoc.Y, relLoc.Z);
        static void* sSetRelLocFn = nullptr;
        if (!sSetRelLocFn) {
            if (void* sc = R::FindClass(P::name::SceneComponentClass)) {
                sSetRelLocFn = R::FindFunction(sc, L"K2_SetRelativeLocation");
            }
        }
        if (sSetRelLocFn) {
            ue_wrap::ParamFrame f(sSetRelLocFn);
            f.Set<FVector>(L"NewLocation", FVector{relLoc.X, relLoc.Y, 0.f});
            f.Set<bool>(L"bSweep", false);
            f.Set<bool>(L"bTeleport", true);
            ue_wrap::Call(meshSlotComp, f);
            UE_LOGI("puppet[MainPlayer]: settled Mesh.RelLoc.Z %.1f -> 0", relLoc.Z);
        }
    }
    for (void* seedComp : {meshComp, meshSlotComp}) {
        if (!seedComp || !R::IsLive(seedComp)) continue;
        void* anim = LiveAnimInstance(seedComp);
        if (!anim || !R::IsLive(anim) || !animClass || R::ClassOf(anim) != animClass) continue;
        WriteAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_removeArms(),
                      seedComp == meshComp);
        WriteAt<bool>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_lookingAtPlayer(), true);
        WriteAt<float>(anim, ue_wrap::reflected_offset::AnimBP_kerfur_walkSpeedMultiplier(), 1.f);
    }
    InstallHeadGateHook(animClass);
    UE_LOGI("puppet[MainPlayer]: spawned actor=%p mesh_playerVisible=%p at (%.0f,%.0f,%.0f)",
            actor, meshComp, loc.X, loc.Y, loc.Z);
    DumpAnimState(L"puppet", meshComp);
    if (meshSlotComp && R::IsLive(meshSlotComp)) DumpAnimState(L"puppet-MeshSlot", meshSlotComp);

    auto dumpMeshComp = [](const wchar_t* label, void* comp) {
        if (!comp) {
            UE_LOGI("puppet-state[%ls]: <null>", label);
            return;
        }
        void* attachParent = ue_wrap::android_off::SceneAttachParent(comp);
        const bool bVisible = ue_wrap::android_off::SceneVisibleFlag(comp);
        const bool bHiddenInGame = ue_wrap::android_off::SceneHiddenInGameFlag(comp);
        void* skinAsset = ue_wrap::android_off::SkeletalMeshAssetOf(comp);
        std::wstring parentClass = attachParent ? R::ClassNameOf(attachParent) : L"<null>";
        UE_LOGI("puppet-state[%ls]: comp=%p AttachParent=%p(%ls) bVisible=%d bHiddenInGame=%d SkelMesh=%p",
                label, comp, attachParent, parentClass.c_str(),
                (int)bVisible, (int)bHiddenInGame, skinAsset);
    };
    dumpMeshComp(L"mesh_playerVisible", meshComp);
    dumpMeshComp(L"arms",               ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_arms(mpCls)));
    dumpMeshComp(L"playermodel",        ReadPtr(actor, ue_wrap::android_off::Off_MainPlayer_playermodel(mpCls)));
    dumpMeshComp(L"ACharacter::Mesh",   meshSlotComp);

    return actor;
}

void* SpawnPuppet(const FVector& loc, void* skeletalMeshAsset, void* animClass,
                  E::BeforeFinishFn beforeFinish, void* ctx) {
    // mainPlayer_C is the only puppet kind.
    return SpawnPuppetMainPlayer(loc, skeletalMeshAsset, animClass, beforeFinish, ctx);
}

}  // namespace ue_wrap::puppet
