// ue_android_offsets.h -- compiler-verified Engine & reflection-cached Blueprint accessors for Android ARM64.
// Replaces hardcoded Win64 byte offsets from multivoid_src's sdk_profile.h.

#pragma once

#include <cstddef>
#include <cstdint>

namespace ue_wrap::android_off {

// --- Native Actor / Pawn / Character / Controller / Component accessors ---
void ApplyInertPawnFlags(void* actor);
bool ActorHasCDOFlag(void* obj);
bool ObjectWasLoadedFlag(void* obj);

void* CharacterMesh(void* actor);
void* CharacterMovement(void* actor);
float CharacterCapsuleHalfHeight(void* actor);

void* PawnController(void* pawn);
bool GetControlRotationRaw(void* controller, float& pitch, float& yaw, float& roll);
void SetControlRotationRaw(void* controller, float pitch, float yaw, float roll);

uint8_t MovementModeOf(void* cmc);
void SetMovementModeOf(void* cmc, uint8_t mode);
void* MovementUpdatedComponent(void* cmc);
void DriveMovementVelocityAndModeRaw(void* cmc, float vx, float vy, float vz, bool inAir);
void DriveMovementMaxWalkSpeedRaw(void* cmc, bool sprinting);
bool IsMovementFallingRaw(void* cmc);

void* SkeletalMeshAssetOf(void* skinnedComp);
void* SkeletalAnimClassOf(void* skelComp);
void* SkeletalAnimInstanceOf(void* skelComp);
bool SetAnimTickAlwaysRaw(void* skinnedComp);

void* SceneAttachParent(void* sceneComp);
bool SceneAttachChildren(void* sceneComp, void* const** outData, int32_t& outNum);
bool SceneRelativeLocation(void* sceneComp, float& x, float& y, float& z);
bool SetSceneRelativeRotationRaw(void* sceneComp, float pitch, float yaw, float roll);
bool SceneVisibleFlag(void* sceneComp);
bool SceneHiddenInGameFlag(void* sceneComp);

void* PhysicsHandleGrabbedComp(void* phc);

float LightIntensityOf(void* lightComp);
float SpotInnerConeAngleOf(void* spotComp);
float SpotOuterConeAngleOf(void* spotComp);

bool ConfigureSoundAttenuationRaw(void* attObj, uint8_t shape, uint8_t distAlg,
                                  uint8_t falloffMode, const float extents[3],
                                  float falloffDistance, float coneOffset,
                                  float dBAttenuationAtMax,
                                  bool attenuate, bool spatialize);

// --- World construction / teardown flags (off-UE-API spawn_gate compatibility) ---
void ForceWorldSpawnFlagsSafe(void* world, bool* outPrevConstructing, bool* outPrevTearingDown);

// --- Runtime-resolved UPROPERTY byte offsets (cached once; -1 if unresolved) ---
int32_t Off_MainPlayer_mesh_playerVisible(void* cls);
int32_t Off_MainPlayer_GameMode(void* cls);
int32_t Off_MainPlayer_PostProcess_overlays_OBSOLETE(void* cls);
int32_t Off_MainPlayer_mic(void* cls);
int32_t Off_MainPlayer_PostProcess_pl(void* cls);
int32_t Off_MainPlayer_arms(void* cls);
int32_t Off_MainPlayer_playermodel(void* cls);
int32_t Off_MainPlayer_light_R(void* cls);
int32_t Off_MainPlayer_lag_fl(void* cls);
int32_t Off_MainPlayer_flashlight(void* cls);
int32_t Off_MainPlayer_flashlightMode(void* cls);
int32_t Off_MainPlayer_hasFlashlight(void* cls);
int32_t Off_MainPlayer_crankFlashlight(void* cls);

int32_t Off_MainGamemode_mainPlayer(void* cls);
int32_t Off_MainGamemode_saveSlot(void* cls);

int32_t Off_SaveSlot_objectsData(void* cls);
int32_t Off_SaveSlot_equipment(void* cls);
int32_t Off_SaveSlot_hold(void* cls);

int32_t Off_GameInstance_loadObjects(void* cls);

// --- UMG widget property offsets / setters (reflection / UE API) ---
bool SetUserWidgetTreeRaw(void* userWidget, void* widgetTree);
bool SetWidgetTreeRootRaw(void* widgetTree, void* rootWidget);
bool ConfigureTextBlockPropsRaw(void* textBlock, void* fontObj, const float rgba[4],
                                int32_t fontSize, uint8_t justify);
bool SetTextBlockColorRaw(void* textBlock, const float rgba[4]);
bool SetTextBlockTextRaw(void* textBlock, const wchar_t* text);

}  // namespace ue_wrap::android_off
