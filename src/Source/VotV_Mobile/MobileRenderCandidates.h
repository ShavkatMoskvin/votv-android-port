#pragma once
#include "CoreMinimal.h"

class UCameraComponent;
class UBodySetup;
class ULocalLightComponent;
class UPostProcessComponent;
class APostProcessVolume;
class USceneCaptureComponent2D;
class APlayerCameraManager;
class URetainerBox;
class UUserWidget;
class UWidgetComponent;
class USkeletalMeshComponent;
class UTexture2D;
class UTextureRenderTarget2D;
class ULandscapeComponent;

// Weak discovery cache only. Callers must still validate and sanitize changing
// camera/retainer state at its original pre-render point.
struct FMobileRenderCandidates
{
	TArray<TWeakObjectPtr<UCameraComponent>> Cameras;
	TArray<TWeakObjectPtr<UPostProcessComponent>> Components;
	TArray<TWeakObjectPtr<APostProcessVolume>> Volumes;
	TArray<TWeakObjectPtr<USceneCaptureComponent2D>> Captures;
	TArray<TWeakObjectPtr<ULocalLightComponent>> LocalLights;
	TArray<TWeakObjectPtr<APlayerCameraManager>> Managers;
	TArray<TWeakObjectPtr<URetainerBox>> Retainers;
	TArray<TWeakObjectPtr<UWidgetComponent>> WorldWidgets;
	TArray<TWeakObjectPtr<USkeletalMeshComponent>> CrowbarMeshes;
	TArray<TWeakObjectPtr<USkeletalMeshComponent>> SkeletalMeshes;
	// Class membership is stable; world/visibility/attachment are checked by users.
	TArray<TWeakObjectPtr<UUserWidget>> TelescopeWidgets;
	TArray<TWeakObjectPtr<UUserWidget>> HudWidgets;
	TArray<TWeakObjectPtr<UUserWidget>> SettingsWidgets;
	TArray<TWeakObjectPtr<UUserWidget>> SettingsRows;
	TArray<TWeakObjectPtr<UUserWidget>> MenuWidgets;
	TArray<TWeakObjectPtr<UUserWidget>> HoverRoots;
	TArray<TWeakObjectPtr<UUserWidget>> HoverTextWidgets;
	TArray<TWeakObjectPtr<UClass>> PinpadActorClasses;
	TArray<TWeakObjectPtr<ULandscapeComponent>> LandscapeComponents;
};

void InitializeMobileRenderCandidates();
void ShutdownMobileRenderCandidates();
const FMobileRenderCandidates& GetMobileRenderCandidates();

#if PLATFORM_ANDROID
bool IsMobileCrowbarMesh(const USkeletalMeshComponent& Mesh);
void SetMobileBudgetCandidateDiscovery(bool bCrowbars, bool bWidgets);
#endif

// Game-thread work queue. Entries do not retain unloaded physics assets.
TSet<TWeakObjectPtr<UBodySetup>> TakeMobileBodySetupsForRepair(bool bRescanLoaded);
void RetryMobileBodySetupRepair(UBodySetup* Body);
TSet<TWeakObjectPtr<UTexture2D>> TakeMobileTextures2DForRepair(bool bRescanLoaded);
TSet<TWeakObjectPtr<UTextureRenderTarget2D>> TakeMobileRenderTargetsForRepair(bool bRescanLoaded);
