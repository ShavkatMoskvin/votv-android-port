// ue_android_offsets.cpp -- UE4.27 Engine & UMG implementation of ue_android_offsets.

#include "ue_wrap/core/ue_android_offsets.h"
#include "ue_wrap/core/reflection.h"
#include "ue_wrap/core/ue_bridge.h"

#include "CoreMinimal.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/Character.h"
#include "GameFramework/Controller.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/MovementComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/LightComponentBase.h"
#include "Components/SpotLightComponent.h"
#include "PhysicsEngine/PhysicsHandleComponent.h"
#include "Animation/AnimInstance.h"
#include "Sound/SoundAttenuation.h"
#include "Engine/World.h"
#include "Engine/Font.h"
#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/TextBlock.h"
#include "Styling/SlateColor.h"
#include "Fonts/SlateFontInfo.h"

#include <atomic>
#include <cstring>

namespace ue_wrap::android_off {

namespace {
namespace R = ue_wrap::reflection;

inline int32_t CachedPropOff(std::atomic<int32_t>& cache, void* cls, const wchar_t* name) {
    int32_t v = cache.load(std::memory_order_acquire);
    if (v >= 0) return v;
    if (!cls) return -1;
    v = R::FindPropertyOffset(cls, name);
    if (v >= 0) cache.store(v, std::memory_order_release);
    return v;
}
}  // namespace

void ApplyInertPawnFlags(void* actor) {
    if (!actor || !R::IsLive(actor)) return;
    UObject* uobj = static_cast<UObject*>(actor);
    if (AActor* a = Cast<AActor>(uobj)) {
        a->AutoReceiveInput = EAutoReceiveInput::Disabled;
        a->bBlockInput = 1;
    }
    if (APawn* p = Cast<APawn>(uobj)) {
        p->AutoPossessPlayer = EAutoReceiveInput::Disabled;
        p->AutoPossessAI = EAutoPossessAI::Disabled;
        p->AIControllerClass = nullptr;
    }
}

bool ActorHasCDOFlag(void* obj) {
    if (!obj) return false;
    return static_cast<UObject*>(obj)->HasAnyFlags(RF_ClassDefaultObject);
}

bool ObjectWasLoadedFlag(void* obj) {
    if (!obj || !R::IsLive(obj)) return false;
    return static_cast<UObject*>(obj)->HasAnyFlags(RF_WasLoaded);
}

void* CharacterMesh(void* actor) {
    if (!actor || !R::IsLive(actor)) return nullptr;
    ACharacter* c = Cast<ACharacter>(static_cast<UObject*>(actor));
    return c ? c->GetMesh() : nullptr;
}

void* CharacterMovement(void* actor) {
    if (!actor || !R::IsLive(actor)) return nullptr;
    ACharacter* c = Cast<ACharacter>(static_cast<UObject*>(actor));
    return c ? c->GetCharacterMovement() : nullptr;
}

float CharacterCapsuleHalfHeight(void* actor) {
    if (!actor || !R::IsLive(actor)) return 0.f;
    ACharacter* c = Cast<ACharacter>(static_cast<UObject*>(actor));
    UCapsuleComponent* cap = c ? c->GetCapsuleComponent() : nullptr;
    return cap ? cap->GetUnscaledCapsuleHalfHeight() : 0.f;
}

void* PawnController(void* pawn) {
    if (!pawn || !R::IsLive(pawn)) return nullptr;
    APawn* p = Cast<APawn>(static_cast<UObject*>(pawn));
    return p ? p->GetController() : nullptr;
}

bool GetControlRotationRaw(void* controller, float& pitch, float& yaw, float& roll) {
    if (!controller || !R::IsLive(controller)) return false;
    AController* c = Cast<AController>(static_cast<UObject*>(controller));
    if (!c) return false;
    const FRotator r = c->GetControlRotation();
    pitch = r.Pitch;
    yaw = r.Yaw;
    roll = r.Roll;
    return true;
}

void SetControlRotationRaw(void* controller, float pitch, float yaw, float roll) {
    if (!controller || !R::IsLive(controller)) return;
    if (AController* c = Cast<AController>(static_cast<UObject*>(controller))) {
        c->SetControlRotation(FRotator(pitch, yaw, roll));
    }
}

uint8_t MovementModeOf(void* cmc) {
    if (!cmc || !R::IsLive(cmc)) return 0;
    UCharacterMovementComponent* m = Cast<UCharacterMovementComponent>(static_cast<UObject*>(cmc));
    return m ? static_cast<uint8_t>(m->MovementMode) : 0;
}

void SetMovementModeOf(void* cmc, uint8_t mode) {
    if (!cmc || !R::IsLive(cmc)) return;
    if (UCharacterMovementComponent* m = Cast<UCharacterMovementComponent>(static_cast<UObject*>(cmc))) {
        m->MovementMode = static_cast<EMovementMode>(mode);
    }
}

void* MovementUpdatedComponent(void* cmc) {
    if (!cmc || !R::IsLive(cmc)) return nullptr;
    UMovementComponent* m = Cast<UMovementComponent>(static_cast<UObject*>(cmc));
    return m ? m->UpdatedComponent : nullptr;
}

void DriveMovementVelocityAndModeRaw(void* cmc, float vx, float vy, float vz, bool inAir) {
    if (!cmc || !R::IsLive(cmc)) return;
    UCharacterMovementComponent* m = Cast<UCharacterMovementComponent>(static_cast<UObject*>(cmc));
    if (!m) return;
    m->Velocity = FVector(vx, vy, vz);
    m->MovementMode = inAir ? MOVE_Falling : MOVE_Walking;
}

void DriveMovementMaxWalkSpeedRaw(void* cmc, bool sprinting) {
    if (!cmc || !R::IsLive(cmc)) return;
    UCharacterMovementComponent* m = Cast<UCharacterMovementComponent>(static_cast<UObject*>(cmc));
    if (!m) return;
    static float s_defaultWalk = 0.f;
    if (s_defaultWalk <= 0.f) s_defaultWalk = m->MaxWalkSpeed;
    if (s_defaultWalk > 0.f) {
        m->MaxWalkSpeed = sprinting ? s_defaultWalk * 2.f : s_defaultWalk;
    }
}

bool IsMovementFallingRaw(void* cmc) {
    if (!cmc || !R::IsLive(cmc)) return false;
    UCharacterMovementComponent* m = Cast<UCharacterMovementComponent>(static_cast<UObject*>(cmc));
    return m ? (m->MovementMode == MOVE_Falling) : false;
}

void* SkeletalMeshAssetOf(void* skinnedComp) {
    if (!skinnedComp || !R::IsLive(skinnedComp)) return nullptr;
    USkinnedMeshComponent* s = Cast<USkinnedMeshComponent>(static_cast<UObject*>(skinnedComp));
    return s ? s->SkeletalMesh : nullptr;
}

void* SkeletalAnimClassOf(void* skelComp) {
    if (!skelComp || !R::IsLive(skelComp)) return nullptr;
    USkeletalMeshComponent* s = Cast<USkeletalMeshComponent>(static_cast<UObject*>(skelComp));
    return s ? *s->AnimClass : nullptr;
}

void* SkeletalAnimInstanceOf(void* skelComp) {
    if (!skelComp || !R::IsLive(skelComp)) return nullptr;
    USkeletalMeshComponent* s = Cast<USkeletalMeshComponent>(static_cast<UObject*>(skelComp));
    return s ? s->GetAnimInstance() : nullptr;
}

bool SetAnimTickAlwaysRaw(void* skinnedComp) {
    if (!skinnedComp || !R::IsLive(skinnedComp)) return false;
    USkinnedMeshComponent* s = Cast<USkinnedMeshComponent>(static_cast<UObject*>(skinnedComp));
    if (!s) return false;
    s->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
    return true;
}

void* SceneAttachParent(void* sceneComp) {
    if (!sceneComp || !R::IsLive(sceneComp)) return nullptr;
    USceneComponent* sc = Cast<USceneComponent>(static_cast<UObject*>(sceneComp));
    return sc ? sc->GetAttachParent() : nullptr;
}

bool SceneAttachChildren(void* sceneComp, void* const** outData, int32_t& outNum) {
    *outData = nullptr;
    outNum = 0;
    if (!sceneComp || !R::IsLive(sceneComp)) return false;
    USceneComponent* sc = Cast<USceneComponent>(static_cast<UObject*>(sceneComp));
    if (!sc) return false;
    const TArray<USceneComponent*>& ch = sc->GetAttachChildren();
    *outData = reinterpret_cast<void* const*>(ch.GetData());
    outNum = ch.Num();
    return true;
}

bool SceneRelativeLocation(void* sceneComp, float& x, float& y, float& z) {
    if (!sceneComp || !R::IsLive(sceneComp)) return false;
    USceneComponent* sc = Cast<USceneComponent>(static_cast<UObject*>(sceneComp));
    if (!sc) return false;
    const FVector v = sc->GetRelativeLocation();
    x = v.X;
    y = v.Y;
    z = v.Z;
    return true;
}

bool SetSceneRelativeRotationRaw(void* sceneComp, float pitch, float yaw, float roll) {
    if (!sceneComp || !R::IsLive(sceneComp)) return false;
    USceneComponent* sc = Cast<USceneComponent>(static_cast<UObject*>(sceneComp));
    if (!sc) return false;
    sc->SetRelativeRotation(FRotator(pitch, yaw, roll));
    return true;
}

bool SceneVisibleFlag(void* sceneComp) {
    if (!sceneComp || !R::IsLive(sceneComp)) return false;
    USceneComponent* sc = Cast<USceneComponent>(static_cast<UObject*>(sceneComp));
    return sc ? sc->GetVisibleFlag() : false;
}

bool SceneHiddenInGameFlag(void* sceneComp) {
    if (!sceneComp || !R::IsLive(sceneComp)) return false;
    USceneComponent* sc = Cast<USceneComponent>(static_cast<UObject*>(sceneComp));
    return sc ? (sc->bHiddenInGame != 0) : false;
}

void* PhysicsHandleGrabbedComp(void* phc) {
    if (!phc || !R::IsLive(phc)) return nullptr;
    UPhysicsHandleComponent* p = Cast<UPhysicsHandleComponent>(static_cast<UObject*>(phc));
    return p ? p->GetGrabbedComponent() : nullptr;
}

float LightIntensityOf(void* lightComp) {
    if (!lightComp || !R::IsLive(lightComp)) return 0.f;
    ULightComponentBase* l = Cast<ULightComponentBase>(static_cast<UObject*>(lightComp));
    return l ? l->Intensity : 0.f;
}

float SpotInnerConeAngleOf(void* spotComp) {
    if (!spotComp || !R::IsLive(spotComp)) return 0.f;
    USpotLightComponent* s = Cast<USpotLightComponent>(static_cast<UObject*>(spotComp));
    return s ? s->InnerConeAngle : 0.f;
}

float SpotOuterConeAngleOf(void* spotComp) {
    if (!spotComp || !R::IsLive(spotComp)) return 0.f;
    USpotLightComponent* s = Cast<USpotLightComponent>(static_cast<UObject*>(spotComp));
    return s ? s->OuterConeAngle : 0.f;
}

bool ConfigureSoundAttenuationRaw(void* attObj, uint8_t shape, uint8_t distAlg,
                                  uint8_t falloffMode, const float extents[3],
                                  float falloffDistance, float coneOffset,
                                  float dBAttenuationAtMax,
                                  bool attenuate, bool spatialize) {
    if (!attObj || !R::IsLive(attObj)) return false;
    USoundAttenuation* sa = Cast<USoundAttenuation>(static_cast<UObject*>(attObj));
    if (!sa) return false;
    sa->Attenuation.AttenuationShape = static_cast<EAttenuationShape::Type>(shape);
    sa->Attenuation.DistanceAlgorithm = static_cast<EAttenuationDistanceModel>(distAlg);
    sa->Attenuation.FalloffMode = static_cast<ENaturalSoundFalloffMode>(falloffMode);
    sa->Attenuation.AttenuationShapeExtents = FVector(extents[0], extents[1], extents[2]);
    sa->Attenuation.FalloffDistance = falloffDistance;
    sa->Attenuation.ConeOffset = coneOffset;
    sa->Attenuation.dBAttenuationAtMax = dBAttenuationAtMax;
    sa->Attenuation.bAttenuate = attenuate ? 1 : 0;
    sa->Attenuation.bSpatialize = spatialize ? 1 : 0;
    return true;
}

void ForceWorldSpawnFlagsSafe(void* world, bool* outPrevConstructing, bool* outPrevTearingDown) {
    (void)world;
    if (outPrevConstructing) *outPrevConstructing = false;
    if (outPrevTearingDown) *outPrevTearingDown = false;
}

#define VC_BP_OFF(fn, prop) \
    int32_t fn(void* cls) { \
        static std::atomic<int32_t> s_cache{-1}; \
        return CachedPropOff(s_cache, cls, prop); \
    }

VC_BP_OFF(Off_MainPlayer_mesh_playerVisible,            L"mesh_playerVisible")
VC_BP_OFF(Off_MainPlayer_GameMode,                      L"GameMode")
VC_BP_OFF(Off_MainPlayer_PostProcess_overlays_OBSOLETE, L"PostProcess_overlays_OBSOLETE")
VC_BP_OFF(Off_MainPlayer_mic,                           L"mic")
VC_BP_OFF(Off_MainPlayer_PostProcess_pl,                L"PostProcess_pl")
VC_BP_OFF(Off_MainPlayer_arms,                          L"arms")
VC_BP_OFF(Off_MainPlayer_playermodel,                   L"playermodel")
VC_BP_OFF(Off_MainPlayer_light_R,                       L"light_R")
VC_BP_OFF(Off_MainPlayer_lag_fl,                        L"lag_fl")
VC_BP_OFF(Off_MainPlayer_flashlight,                    L"flashlight")
VC_BP_OFF(Off_MainPlayer_flashlightMode,                L"flashlightMode")
VC_BP_OFF(Off_MainPlayer_hasFlashlight,                 L"hasFlashlight")
VC_BP_OFF(Off_MainPlayer_crankFlashlight,               L"crankFlashlight")

VC_BP_OFF(Off_MainGamemode_mainPlayer,                  L"mainPlayer")
VC_BP_OFF(Off_MainGamemode_saveSlot,                    L"saveSlot")

VC_BP_OFF(Off_SaveSlot_objectsData,                     L"objectsData")
VC_BP_OFF(Off_SaveSlot_equipment,                       L"equipment")
VC_BP_OFF(Off_SaveSlot_hold,                            L"hold")

VC_BP_OFF(Off_GameInstance_loadObjects,                 L"loadObjects")

#undef VC_BP_OFF

bool SetUserWidgetTreeRaw(void* userWidget, void* widgetTree) {
    if (!userWidget || !widgetTree) return false;
    UUserWidget* uw = Cast<UUserWidget>(static_cast<UObject*>(userWidget));
    UWidgetTree* wt = Cast<UWidgetTree>(static_cast<UObject*>(widgetTree));
    if (!uw || !wt) return false;
    uw->WidgetTree = wt;
    return true;
}

bool SetWidgetTreeRootRaw(void* widgetTree, void* rootWidget) {
    if (!widgetTree || !rootWidget) return false;
    UWidgetTree* wt = Cast<UWidgetTree>(static_cast<UObject*>(widgetTree));
    UWidget* rw = Cast<UWidget>(static_cast<UObject*>(rootWidget));
    if (!wt || !rw) return false;
    wt->RootWidget = rw;
    return true;
}

bool ConfigureTextBlockPropsRaw(void* textBlock, void* fontObj, const float rgba[4],
                                int32_t fontSize, uint8_t justify) {
    if (!textBlock) return false;
    UTextBlock* tb = Cast<UTextBlock>(static_cast<UObject*>(textBlock));
    if (!tb) return false;
    if (fontObj) tb->Font.FontObject = static_cast<UObject*>(fontObj);
    tb->Font.Size = fontSize;
    tb->Font.OutlineSettings.OutlineSize = 1;
    tb->Font.OutlineSettings.OutlineColor = FLinearColor(0.f, 0.f, 0.f, 1.f);
    tb->SetColorAndOpacity(FSlateColor(FLinearColor(rgba[0], rgba[1], rgba[2], rgba[3])));
    tb->SetJustification(static_cast<ETextJustify::Type>(justify));
    tb->SetShadowOffset(FVector2D(1.f, 1.f));
    tb->SetShadowColorAndOpacity(FLinearColor(0.f, 0.f, 0.f, 0.5f));
    return true;
}

bool SetTextBlockColorRaw(void* textBlock, const float rgba[4]) {
    if (!textBlock) return false;
    UTextBlock* tb = Cast<UTextBlock>(static_cast<UObject*>(textBlock));
    if (!tb) return false;
    tb->SetColorAndOpacity(FSlateColor(FLinearColor(rgba[0], rgba[1], rgba[2], rgba[3])));
    return true;
}

bool SetTextBlockTextRaw(void* textBlock, const wchar_t* text) {
    if (!textBlock || !text || !R::IsLive(textBlock)) return false;
    UTextBlock* tb = Cast<UTextBlock>(static_cast<UObject*>(textBlock));
    if (!tb) return false;
    const auto ueStr = ue_wrap::bridge::WideToUeString(text);
    tb->SetText(FText::FromString(FString(ueStr.c_str())));
    return true;
}

}  // namespace ue_wrap::android_off
