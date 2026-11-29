#include "MobileGraphicsBudget.h"
#include "MobileRenderCandidates.h"
#include "MobilePerformanceProbe.h"
#include "VotV_Mobile.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/CanvasPanel.h"
#include "Components/PostProcessComponent.h"
#include "SceneViewExtension.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "UnrealClient.h"
#include "GameFramework/Actor.h"
#include "GameFramework/GameModeBase.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFramePacer.h"
#include "HAL/PlatformProcess.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameFramework/PlayerController.h"
#include "Misc/Parse.h"
#include "String/LexFromString.h"
#include "Misc/ConfigCacheIni.h"
#include "RHI.h"
#include "UObject/Class.h"
#include "UObject/ObjectKey.h"
#include "UObject/Stack.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

#if PLATFORM_ANDROID
#include "Android/AndroidJavaEnv.h"
#include "Android/AndroidWindow.h"
#include "Async/Async.h"
#include "Framework/Application/SlateApplication.h"
#include "Misc/CoreDelegates.h"
#include "Widgets/SViewport.h"
#include <jni.h>
#if UE_BUILD_SHIPPING
#include <android/log.h>
#endif
#endif

namespace
{
FMobileGraphicsSettings Settings;
struct FMobilePresetDefaults
{
	float RenderScale;
	int32 ShadowLevel;
	float ViewDistanceScale;
	int32 FoliageLevel;
	int32 EffectsLevel;
	int32 DetailLevel;
};
const FMobilePresetDefaults PresetDefaults[] = {
	// 0: Minimum (max FPS for weak/throttling Adreno GPUs)
	{0.55f, 0, 0.45f, 1, 0, 0},
	// 1: Balanced (default mobile readability + cooler thermals + stable FPS + authentic 3D grass)
	{0.62f, 1, 0.55f, 2, 1, 1},
	// 2: Original (restores PC-like visuals within mobile memory safety caps)
	{1.00f, 3, 1.00f, 3, 2, 2},
};
#if PLATFORM_ANDROID
const TCHAR* Section = TEXT("VotVMobile.Graphics");
const int32 CurrentBudgetVersion = 9;
UFunction* CreateFunction = nullptr;
FNativeFuncPtr OriginalCreate = nullptr;
UFunction* ConsoleCommandFunction = nullptr;
FNativeFuncPtr OriginalConsoleCommand = nullptr;
double NextPeriodicCheck = 0;
bool bAwaitingPostLoadSync = false;
double PostLoadSyncDeadline = 0;
bool bPendingGameApplySync = false;
double GameApplySyncDeadline = 0;
bool bPendingMobileReenforce = false;
double MobileReenforceDeadline = 0;
float LastSeenGameGamma = -1.0f;
bool bSettingsPanelOpen = false;
int32 AppliedFramePace = 0;
int32 RequestedFramePace = 0;
TAutoConsoleVariable<int32> CVarSustained30(TEXT("votv.MobileSustained30"), 0,
	TEXT("Session-only SM5 test: cap FPS at 30 and scene scale at 80%. 0 restores saved requests."));
bool bSustained30Active = false;
bool bMapLoadInProgress = false;
bool bMenuOrPauseCapActive = true;
TAutoConsoleVariable<int32> CVarMobileMemoryPressureBudget(TEXT("votv.MobileMemoryPressureBudget"), 1,
	TEXT("Lower the Android texture pool under low available system RAM. 0 disables the pressure adjustment."));
constexpr int32 NormalTexturePoolMB = 480;
constexpr int32 LowMemoryTexturePoolMB = 360;
constexpr int32 BackgroundTexturePoolMB = 180;
int32 TexturePoolLimitMB = NormalTexturePoolMB;
int32 TextureUploadLimitMB = 24;
bool bLowMemoryTexturePool = false;
double TexturePoolRecoverySince = -1.0;
struct FPortalTarget
{
	TWeakObjectPtr<UTextureRenderTarget2D> Target;
	FIntPoint OriginalSize;
};
TMap<FObjectKey, FPortalTarget> PortalTargets;
bool IsSM5OrHigher()
{
	return GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5;
}

int32 EffectiveTargetFPS()
{
	return bSustained30Active ? FMath::Min(Settings.TargetFPS, 30) : Settings.TargetFPS;
}

int32 EffectiveAppliedFPS()
{
	return bMenuOrPauseCapActive ? FMath::Min(EffectiveTargetFPS(), 30) : EffectiveTargetFPS();
}

bool IsMenuOrLoadingWorld(const UWorld* World)
{
	if (!IsValid(World) || !World->IsGameWorld()) { return true; }
	const FString WorldName = World->GetOutermost()->GetName();
	return WorldName.Equals(TEXT("/Game/menu"), ESearchCase::IgnoreCase)
		|| WorldName.Equals(TEXT("/Game/maps/preLoad"), ESearchCase::IgnoreCase)
		|| WorldName.EndsWith(TEXT("/menu"), ESearchCase::IgnoreCase)
		|| WorldName.EndsWith(TEXT("/preLoad"), ESearchCase::IgnoreCase);
}

bool ShouldCapMenuOrPauseFPS(UWorld* World)
{
	if (bMapLoadInProgress || IsMenuOrLoadingWorld(World)) { return true; }
	if (VotVMobileInputGuard::IsCoopPauseMenuOpen()) { return true; }
	APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
	if (IsValid(PC) && PC->IsPaused()) { return true; }
	return false;
}

float EffectiveScreenPercentage()
{
	const float Requested = Settings.RenderScale * 100.0f;
	return bSustained30Active ? FMath::Min(Requested, 80.0f) : Requested;
}

int32 AAModeToMobileMSAA(int32 AAMode)
{
	if (AAMode == 3) { return 4; }
	if (AAMode == 2) { return 2; }
	return 1;
}

int32 MobileMSAAToAAMode(int32 MobileMSAA)
{
	if (IsSM5OrHigher()) { return 0; }
	if (MobileMSAA >= 4) { return 3; }
	if (MobileMSAA >= 2) { return 2; }
	return 0;
}

int32 NormalizeAAModeForFeatureLevel(int32 RawMode)
{
	const int32 Clamped = FMath::Clamp(RawMode, 0, 4);
	if (IsSM5OrHigher())
	{
		return (Clamped == 2 || Clamped == 3) ? 0 : Clamped;
	}
	return (Clamped == 4) ? 1 : Clamped;
}

void RepairInvalidSavedFov(UWorld* World)
{
	AGameModeBase* GameMode = World ? World->GetAuthGameMode() : nullptr;
	if (!IsValid(GameMode) || GameMode->GetClass()->GetPathName() != TEXT("/Game/main/mainGamemode.mainGamemode_C")) { return; }
	FObjectPropertyBase* SaveProperty = FindFProperty<FObjectPropertyBase>(GameMode->GetClass(), TEXT("save_main"));
	UObject* Save = SaveProperty ? SaveProperty->GetObjectPropertyValue_InContainer(GameMode) : nullptr;
	if (!IsValid(Save)) { return; }
	FStructProperty* Values = FindFProperty<FStructProperty>(Save->GetClass(), TEXT("settings"));
	FStructProperty* Defaults = FindFProperty<FStructProperty>(Save->GetClass(), TEXT("settings_defaults"));
	if (!Values || !Defaults || Values->Struct != Defaults->Struct) { return; }
	void* Data = Values->ContainerPtrToValuePtr<void>(Save);
	const void* SourceDefaults = Defaults->ContainerPtrToValuePtr<void>(Save->GetClass()->GetDefaultObject());
	const FName Fields[] = {
		TEXT("M_defaultFOV_88_8E67129440609D8931D598808D2CF797"),
		TEXT("M_panelFOV_90_A0FAE7F14C4B865A663A028CBC975F06")};
	for (FName Name : Fields)
	{
		FFloatProperty* Field = FindFProperty<FFloatProperty>(Values->Struct, Name);
		if (!Field) { continue; }
		const float Before = Field->GetPropertyValue_InContainer(Data);
		const float OriginalDefault = Field->GetPropertyValue_InContainer(SourceDefaults);
		// Source sliders accept 30..160; restore only malformed saved preferences.
		// Do not clamp live camera FOV: original zoom/animation code stays intact.
		if ((!FMath::IsFinite(Before) || Before < 30 || Before > 160) &&
			FMath::IsFinite(OriginalDefault) && OriginalDefault >= 30 && OriginalDefault <= 160)
		{
			Field->SetPropertyValue_InContainer(Data, OriginalDefault);
			UE_LOG(LogTemp, Warning, TEXT("MOBILE_FOV_SETTING_REPAIRED: field=%s old=%g sourceDefault=%g save=%s"),
				*Name.ToString(), Before, OriginalDefault, *Save->GetPathName());
		}
	}
}

bool AccessGameSavedGamma(UWorld* World, bool bWrite, float& InOutGamma)
{
	AGameModeBase* GameMode = World ? World->GetAuthGameMode() : nullptr;
	if (!IsValid(GameMode) || GameMode->GetClass()->GetPathName() != TEXT("/Game/main/mainGamemode.mainGamemode_C")) { return false; }
	FObjectPropertyBase* SaveProperty = FindFProperty<FObjectPropertyBase>(GameMode->GetClass(), TEXT("save_main"));
	UObject* Save = SaveProperty ? SaveProperty->GetObjectPropertyValue_InContainer(GameMode) : nullptr;
	if (!IsValid(Save)) { return false; }
	FStructProperty* Values = FindFProperty<FStructProperty>(Save->GetClass(), TEXT("settings"));
	if (!Values || !Values->Struct) { return false; }
	FFloatProperty* GammaField = FindFProperty<FFloatProperty>(Values->Struct, TEXT("gamma_123_95ED7124485763463B00D7AB03D2D1A7"));
	if (!GammaField) { return false; }
	void* Data = Values->ContainerPtrToValuePtr<void>(Save);
	if (bWrite)
	{
		GammaField->SetPropertyValue_InContainer(Data, InOutGamma);
	}
	else
	{
		const float Raw = GammaField->GetPropertyValue_InContainer(Data);
		if (!FMath::IsFinite(Raw) || Raw < 0.10f || Raw > 5.00f) { return false; }
		InOutGamma = Raw;
	}
	return true;
}

void SyncBrightnessWithGameWorld(UWorld* WorldHint, bool bWriteToGame)
{
	auto HandleWorld = [&](UWorld* W) -> bool
	{
		if (!IsValid(W) || !W->IsGameWorld()) { return false; }
		float GameGamma = Settings.Brightness;
		if (bWriteToGame)
		{
			if (AccessGameSavedGamma(W, true, GameGamma))
			{
				LastSeenGameGamma = GameGamma;
				return true;
			}
			return false;
		}
		if (AccessGameSavedGamma(W, false, GameGamma))
		{
			if (LastSeenGameGamma < 0.0f)
			{
				LastSeenGameGamma = GameGamma;
			}
			else if (!FMath::IsNearlyEqual(GameGamma, LastSeenGameGamma, 0.005f))
			{
				LastSeenGameGamma = GameGamma;
				Settings.Brightness = FMath::Clamp(GameGamma, 0.50f, 2.00f);
			}
			return true;
		}
		return false;
	};
	if (WorldHint && HandleWorld(WorldHint)) { return; }
	if (GEngine)
	{
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if (HandleWorld(Ctx.World())) { return; }
		}
	}
}

void ApplyBrightnessSettings(UWorld* WorldHint = nullptr)
{
	const float Brightness = FMath::Clamp(Settings.Brightness, 0.50f, 2.00f);
	// Drive brightness strictly via DisplayGamma so PC PostProcess ColorGamma (gamma * 0.95)
	// contrast and deep darks are preserved instead of washed out by per-second volume overrides.
	if (GEngine)
	{
		const float DesiredGamma = FMath::Clamp(2.2f * Brightness, 0.8f, 4.4f);
		if (!FMath::IsNearlyEqual(GEngine->DisplayGamma, DesiredGamma)) { GEngine->DisplayGamma = DesiredGamma; }
	}
	(void)WorldHint;
}

int32 NormalizeTargetFPS(int32 RawFps)
{
	if (RawFps <= 0) { return 60; }
	// A cap is an upper bound, including original-game/custom values such as 45/90.
	return FMath::Clamp(RawFps, 1, 120);
}

FIntPoint PortalDimensions(FIntPoint Original)
{
	FIntPoint Scaled(
		FMath::Max(1, FMath::RoundToInt(Original.X * Settings.PortalScale)),
		FMath::Max(1, FMath::RoundToInt(Original.Y * Settings.PortalScale)));
	constexpr int64 MaxPortalPixels = 512LL * 256LL;
	const int64 PixelCount = int64(Scaled.X) * int64(Scaled.Y);
	if (PixelCount > MaxPortalPixels && Scaled.X > 0 && Scaled.Y > 0)
	{
		const float CapScale = FMath::Sqrt(float(MaxPortalPixels) / float(PixelCount));
		Scaled.X = FMath::Max(1, FMath::RoundToInt(Scaled.X * CapScale));
		Scaled.Y = FMath::Max(1, FMath::RoundToInt(Scaled.Y * CapScale));
	}
	return Scaled;
}

bool IsPortalContext(UObject* Object)
{
	AActor* Actor = Cast<AActor>(Object);
	if (!Actor && Object) { Actor = Object->GetTypedOuter<AActor>(); }
	return IsValid(Actor) && Actor->GetClass()->GetPathName() == TEXT("/Game/objects/portal.portal_C");
}

void CreateTargetThunk(UObject* Context, FFrame& Stack, RESULT_DECL)
{
	P_GET_OBJECT(UObject, WorldContextObject);
	P_GET_PROPERTY(FIntProperty, Width);
	P_GET_PROPERTY(FIntProperty, Height);
	P_GET_PROPERTY(FByteProperty, Format);
	P_GET_STRUCT(FLinearColor, ClearColor);
	P_GET_UBOOL(bAutoGenerateMipMaps);
	P_FINISH;
	P_NATIVE_BEGIN;
	const FIntPoint OriginalSize(Width, Height);
	const bool Portal = Width > 0 && Height > 0 && IsPortalContext(WorldContextObject);
	FIntPoint Size = Portal ? PortalDimensions(OriginalSize) : OriginalSize;
	if (!Portal && Width > 0 && Height > 0)
	{
		constexpr int64 MaxNonPortalPixels = 1024LL * 512LL;
		const int64 PixelCount = int64(Width) * int64(Height);
		if (PixelCount > MaxNonPortalPixels)
		{
			const float BudgetScale = FMath::Sqrt(float(MaxNonPortalPixels) / float(PixelCount));
			Size.X = FMath::Max(1, FMath::RoundToInt(Width * BudgetScale));
			Size.Y = FMath::Max(1, FMath::RoundToInt(Height * BudgetScale));
			UE_LOG(LogTemp, Display, TEXT("MOBILE_RT_CREATE_BUDGETED: source=%dx%d actual=%dx%d format=%d"),
				Width, Height, Size.X, Size.Y, int32(Format));
		}
	}
	// Cap before allocation. Keep the original format, mip policy, clear colour,
	// ownership and native implementation; moderate UI targets pass unchanged.
	UTextureRenderTarget2D* Target = UKismetRenderingLibrary::CreateRenderTarget2D(WorldContextObject,
		Size.X, Size.Y, ETextureRenderTargetFormat(Format), ClearColor, bAutoGenerateMipMaps);
	*static_cast<UTextureRenderTarget2D**>(RESULT_PARAM) = Target;
	if (Portal && IsValid(Target))
	{
		FPortalTarget Entry;
		Entry.Target = Target;
		Entry.OriginalSize = OriginalSize;
		PortalTargets.Add(FObjectKey(Target), Entry);
		UE_LOG(LogTemp, Display, TEXT("MOBILE_PORTAL_TARGET: %s source=%dx%d actual=%dx%d format=%d scale=%.2f"),
			*Target->GetPathName(), Width, Height, Size.X, Size.Y, int32(Format), Settings.PortalScale);
	}
	P_NATIVE_END;
}

bool MatchesCreateContract(UFunction* Function)
{
	if (!Function || Function->NumParms != 7 || !Function->GetNativeFunc()) { return false; }
	const FObjectPropertyBase* World = FindFProperty<FObjectPropertyBase>(Function, TEXT("WorldContextObject"));
	const FStructProperty* Clear = FindFProperty<FStructProperty>(Function, TEXT("ClearColor"));
	const FObjectPropertyBase* Result = FindFProperty<FObjectPropertyBase>(Function, TEXT("ReturnValue"));
	return World && World->PropertyClass == UObject::StaticClass() &&
		FindFProperty<FIntProperty>(Function, TEXT("Width")) && FindFProperty<FIntProperty>(Function, TEXT("Height")) &&
		FindFProperty<FByteProperty>(Function, TEXT("Format")) && Clear && Clear->Struct == TBaseStructure<FLinearColor>::Get() &&
		FindFProperty<FBoolProperty>(Function, TEXT("bAutoGenerateMipMaps")) && Result && Result->PropertyClass == UTextureRenderTarget2D::StaticClass();
}

struct FMobileShadowProfile
{
	int32 ShadowQuality;
	int32 ShadowMaxResolution;
	float ShadowDistanceScale;
	int32 ShadowCascades;
	float ShadowRadiusThreshold;
};
struct FMobileFoliageProfile
{
	float FoliageDensityScale;
	float GrassDensityScale;
	float GrassCullDistanceScale;
	float FoliageLODDistanceScale;
};
struct FMobileEffectsProfile
{
	int32 DepthOfFieldQuality;
	int32 BloomQuality;
	int32 LightShaftQuality;
	int32 RefractionQuality;
	int32 TonemapperQuality;
	int32 AmbientOcclusionLevels;
	int32 ParticleLODBias;
	int32 ParticleLightQuality;
	float EmitterSpawnRateScale;
	int32 MaxCPUParticlesPerEmitter;
};
struct FMobileDetailProfile
{
	int32 DetailMode;
	float MipMapLODBias;
	float StaticMeshLODDistanceScale;
};

// Runtime-only ECVF_SetByScalability tables; zero shader-permutation edits and zero blocks against game sg.* commands.
static const FMobileShadowProfile ShadowProfiles[] = {
	// 0: Off
	{0,  256, 0.00f, 0, 0.08f},
	// 1: Low (Balanced: tight 2-cascade 1024px shadows around player/base for sharp contact at same GPU budget)
	{1, 1024, 0.45f, 2, 0.06f},
	// 2: Medium
	{2, 1024, 0.60f, 2, 0.055f},
	// 3: High (capped at 1024 and up to 2 cascades on SM5 for mobile thermal/LMK safety)
	{3, 1024, 0.75f, 2, 0.045f},
};
static const FMobileFoliageProfile FoliageProfiles[] = {
	// 0: Off
	{0.00f, 0.00f, 0.25f, 0.35f},
	// 1: Minimum
	{0.35f, 0.25f, 0.45f, 0.55f},
	// 2: Medium (Balanced)
	{0.75f, 0.70f, 0.75f, 0.80f},
	// 3: Full
	{1.00f, 1.00f, 1.00f, 1.00f},
};
static const FMobileEffectsProfile EffectsProfiles[] = {
	// 0: Minimum (keep cheap Bloom=1 + Tonemapper=3 for emissive glow without SSAO)
	{0, 1, 0, 0, 3,  0, 0, 0, 0.70f, 160},
	// 1: Balanced
	{0, 1, 0, 0, 3,  0, 0, 1, 0.85f, 250},
	// 2: Maximum (SSAO stays 0 on mobile SM5 to avoid severe Adreno bandwidth/ALU cost)
	{1, 2, 1, 1, 3,  0, 0, 1, 1.00f, 320},
};
constexpr int32 MobileCpuParticleCeiling = 320;
static const FMobileDetailProfile DetailProfiles[] = {
	// 0: Economy (reduced mesh/LOD distance; mip bias stays 0 so textures remain readable)
	{0, 0.0f, 2.20f},
	// 1: Medium (Balanced)
	{1, 0.0f, 1.40f},
	// 2: High
	{2, 0.0f, 1.00f},
};

void SetFloatScalability(const TCHAR* Name, float Value)
{
	if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
	{
		if (Variable->TestFlags(ECVF_ReadOnly) || (Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCommandline) { return; }
		const float Before = Variable->GetFloat();
		const bool bNeedsPriorityReset = (Variable->GetFlags() & ECVF_SetByMask) != ECVF_SetByConsole;
		if (!FMath::IsNearlyEqual(Before, Value, 0.001f) || bNeedsPriorityReset)
		{
			Variable->ClearFlags(ECVF_SetByMask);
			Variable->Set(Value, ECVF_SetByConsole);
			if (!FMath::IsNearlyEqual(Before, Value, 0.001f))
			{
				UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_CVAR: %s %.2f -> %.2f"), Name, Before, Value);
			}
		}
	}
}

void SetIntScalability(const TCHAR* Name, int32 Value)
{
	if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
	{
		if (Variable->TestFlags(ECVF_ReadOnly) || (Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCommandline) { return; }
		const int32 Before = Variable->GetInt();
		const bool bNeedsPriorityReset = (Variable->GetFlags() & ECVF_SetByMask) != ECVF_SetByConsole;
		if (Before != Value || bNeedsPriorityReset)
		{
			Variable->ClearFlags(ECVF_SetByMask);
			Variable->Set(Value, ECVF_SetByConsole);
			if (Before != Value)
			{
				UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_CVAR: %s %d -> %d"), Name, Before, Value);
			}
		}
	}
}

void ClampStreamingPoolNow()
{
	if (IConsoleVariable* PoolVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.PoolSize")))
	{
		if (!PoolVar->TestFlags(ECVF_ReadOnly) && (PoolVar->GetFlags() & ECVF_SetByMask) != ECVF_SetByCommandline)
		{
			const int32 CurPool = PoolVar->GetInt();
			if (CurPool <= 0 || CurPool > TexturePoolLimitMB)
			{
				SetIntScalability(TEXT("r.Streaming.PoolSize"), TexturePoolLimitMB);
			}
		}
	}
	if (IConsoleVariable* TempVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.MaxTempMemoryAllowed")))
	{
		const int32 CurUploadLimit = TempVar->GetInt();
		if (!TempVar->TestFlags(ECVF_ReadOnly) && (TempVar->GetFlags() & ECVF_SetByMask) != ECVF_SetByCommandline &&
			(CurUploadLimit <= 0 || CurUploadLimit > TextureUploadLimitMB))
		{
			SetIntScalability(TEXT("r.Streaming.MaxTempMemoryAllowed"), TextureUploadLimitMB);
		}
	}
}

void ReleaseScalabilityOverridesToScalability()
{
	static const TCHAR* Names[] = {
		TEXT("r.ScreenPercentage"), TEXT("t.MaxFPS"), TEXT("r.MobileMSAA"),
		TEXT("r.DefaultFeature.AntiAliasing"), TEXT("r.PostProcessAAQuality"),
		TEXT("sg.ShadowQuality"), TEXT("r.ShadowQuality"), TEXT("r.Shadow.MaxResolution"),
		TEXT("r.Shadow.MaxCSMResolution"), TEXT("r.Shadow.DistanceScale"), TEXT("r.Shadow.CSM.MaxCascades"),
		TEXT("r.Shadow.CSM.MaxMobileCascades"), TEXT("r.Shadow.RadiusThreshold"), TEXT("r.Shadow.CSM.TransitionScale"),
		TEXT("r.AllowLandscapeShadows"), TEXT("r.CapsuleShadows"),
		TEXT("r.ViewDistanceScale"), TEXT("r.SkeletalMeshLODBias"),
		TEXT("foliage.DensityScale"), TEXT("grass.DensityScale"), TEXT("grass.CullDistanceScale"), TEXT("foliage.LODDistanceScale"),
		TEXT("r.DepthOfFieldQuality"), TEXT("r.BloomQuality"), TEXT("r.LightShaftQuality"), TEXT("r.RefractionQuality"),
		TEXT("r.Tonemapper.Quality"), TEXT("r.Tonemapper.Sharpen"), TEXT("r.AmbientOcclusionLevels"), TEXT("r.Mobile.AmbientOcclusionTechnique"),
		TEXT("r.MotionBlurQuality"), TEXT("r.LensFlareQuality"), TEXT("r.SceneColorFringeQuality"),
		TEXT("r.TranslucentLightingVolume"), TEXT("r.LightFunctionQuality"),
		TEXT("r.LightMaxDrawDistanceScale"), TEXT("r.MinScreenRadiusForLights"), TEXT("r.Decal.FadeScreenSizeMult"),
		TEXT("r.SkyLight.RealTimeReflectionCapture"), TEXT("r.SSS.Quality"), TEXT("r.SSS.Scale"),
		TEXT("r.ParticleLODBias"), TEXT("r.ParticleLightQuality"), TEXT("r.EmitterSpawnRateScale"), TEXT("FX.MaxCPUParticlesPerEmitter"),
		TEXT("r.DetailMode"), TEXT("r.MipMapLODBias"), TEXT("r.StaticMeshLODDistanceScale"), TEXT("r.Streaming.MipBias"), TEXT("r.MaxAnisotropy"),
		TEXT("r.SSR.Quality"), TEXT("r.VolumetricFog"), TEXT("r.HZBOcclusion"), TEXT("r.SSGI.Enable")
	};
	for (const TCHAR* Name : Names)
	{
		if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			if (Variable->TestFlags(ECVF_ReadOnly) || (Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCommandline) { continue; }
			if ((Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByConsole)
			{
				const FString CurrentVal = Variable->GetString();
				Variable->ClearFlags(ECVF_SetByMask);
				Variable->Set(*CurrentVal, ECVF_SetByScalability);
			}
		}
	}
}

void ApplyRequestedFramePace()
{
	const int32 Target = EffectiveAppliedFPS();
	if (!GIsRHIInitialized || !FPlatformRHIFramePacer::IsEnabled() || RequestedFramePace == Target) { return; }
	RequestedFramePace = Target;
	const bool bSupported = FPlatformRHIFramePacer::SupportsFramePace(Target);
	int32 SelectedPace = bSupported ? Target : 0;
	if (!bSupported)
	{
		// Never leave a stale faster pacer or silently increase a requested cap.
		const int32 Fallbacks[] = {120, 90, 60, 45, 40, 30, 24, 20, 15, 10, 5, 1};
		for (int32 Pace : Fallbacks)
		{
			if (Pace <= Target && FPlatformRHIFramePacer::SupportsFramePace(Pace))
			{
				SelectedPace = Pace; break;
			}
		}
	}
	if (SelectedPace > 0) { FPlatformRHIFramePacer::SetFramePace(SelectedPace); }
	AppliedFramePace = FPlatformRHIFramePacer::GetFramePace();
	UE_LOG(LogTemp, Display, TEXT("MOBILE_FRAME_PACE: requested=%d supported=%d actual=%d (reported pacer, not measured FPS)"),
		Target, bSupported ? 1 : 0, AppliedFramePace);
}

void SaveMobileGraphicsSettingsToConfig()
{
	if (!GConfig || GGameUserSettingsIni.IsEmpty()) { return; }
	GConfig->SetInt(Section, TEXT("BudgetVersion"), CurrentBudgetVersion, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("RenderScale"), Settings.RenderScale, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("PortalScale"), Settings.PortalScale, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("TargetFPS"), Settings.TargetFPS, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("MobileMSAA"), Settings.MobileMSAA, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("AAMode"), Settings.AAMode, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("QualityPreset"), Settings.QualityPreset, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("ShadowLevel"), Settings.ShadowLevel, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("ViewDistanceScale"), Settings.ViewDistanceScale, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("FoliageLevel"), Settings.FoliageLevel, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("EffectsLevel"), Settings.EffectsLevel, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("DetailLevel"), Settings.DetailLevel, GGameUserSettingsIni);
	GConfig->SetFloat(Section, TEXT("Brightness"), Settings.Brightness, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("AutoExposure"), Settings.bAutoExposure, GGameUserSettingsIni);
	GConfig->SetInt(Section, TEXT("DisplayScaleMode"), Settings.DisplayScaleMode, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("ExpandCutout"), Settings.bExpandCutout, GGameUserSettingsIni);
	GConfig->SetBool(Section, TEXT("UnlockAspectRatio"), Settings.bUnlockAspectRatio, GGameUserSettingsIni);
	GConfig->Flush(false, GGameUserSettingsIni);
}

int32 AppliedCutoutState = -1;
TMap<FObjectKey, uint8> CameraOriginalConstrainAspect;
TMap<FObjectKey, uint8> ManagerOriginalConstrainAspect;
TSet<FObjectKey> InspectedMenuWidgets;
TArray<TWeakObjectPtr<UCanvasPanel>> CachedMenuBorderPanels;
TMap<FObjectKey, uint8> MenuBorderOriginalVisibility;
TSet<FObjectKey> LoggedViewExtTargets;

class FMobileAspectViewExtension final : public FSceneViewExtensionBase
{
public:
	explicit FMobileAspectViewExtension(const FAutoRegister& AutoReg)
		: FSceneViewExtensionBase(AutoReg)
	{
	}

	virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override {}
	virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override {}
	virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override {}
	virtual void PreRenderViewFamily_RenderThread(FRHICommandListImmediate& RHICmdList, FSceneViewFamily& InViewFamily) override {}
	virtual void PreRenderView_RenderThread(FRHICommandListImmediate& RHICmdList, FSceneView& InView) override {}
	virtual int32 GetPriority() const override { return -1000; }

	virtual bool IsActiveThisFrame_Internal(const FSceneViewExtensionContext& Context) const override
	{
		return Settings.bUnlockAspectRatio;
	}

	virtual void SetupViewPoint(APlayerController* Player, FMinimalViewInfo& InViewInfo) override
	{
		if (Settings.bUnlockAspectRatio && InViewInfo.bConstrainAspectRatio)
		{
			InViewInfo.bConstrainAspectRatio = false;
			if (const UObject* TargetObj = Player ? Cast<UObject>(Player->GetViewTarget()) : nullptr)
			{
				const FObjectKey TargetKey(TargetObj);
				if (!LoggedViewExtTargets.Contains(TargetKey))
				{
					LoggedViewExtTargets.Add(TargetKey);
				#if UE_BUILD_SHIPPING
					__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
						"MOBILE_VIEWEXT_ASPECT: target=%s constrain=0",
						TCHAR_TO_UTF8(*TargetObj->GetPathName()));
				#else
					UE_LOG(LogTemp, Display, TEXT("MOBILE_VIEWEXT_ASPECT: target=%s constrain=0"),
						*TargetObj->GetPathName());
				#endif
				}
			}
		}
	}
};

TSharedPtr<FMobileAspectViewExtension, ESPMode::ThreadSafe> AspectViewExtension;

void EnsureAspectViewExtensionRegistered()
{
	if (!AspectViewExtension.IsValid() && GEngine && GEngine->ViewExtensions.IsValid())
	{
		AspectViewExtension = FSceneViewExtensions::NewExtension<FMobileAspectViewExtension>();
	}
}

float DisplayScaleModeToCSF(int32 Mode)
{
	switch (FMath::Clamp(Mode, 0, 3))
	{
	case 1: return 1.5f;
	case 2: return 2.0f;
	case 3: return 0.0f;
	default: return 1.0f;
	}
}

void ApplyDisplayScaleFactor()
{
	IConsoleVariable* CVarCSF = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MobileContentScaleFactor"));
	if (!CVarCSF || CVarCSF->TestFlags(ECVF_ReadOnly) || (CVarCSF->GetFlags() & ECVF_SetByMask) == ECVF_SetByCommandline)
	{
		return;
	}
	const float TargetCSF = DisplayScaleModeToCSF(Settings.DisplayScaleMode);
	const float Before = CVarCSF->GetFloat();
	if (!FMath::IsNearlyEqual(Before, TargetCSF, 0.01f))
	{
		CVarCSF->ClearFlags(ECVF_SetByMask);
		CVarCSF->Set(TargetCSF, ECVF_SetByConsole);
	#if UE_BUILD_SHIPPING
		__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
			"MOBILE_DISPLAY_SCALE_FACTOR: mode=%d csf=%.2f -> %.2f",
			Settings.DisplayScaleMode, Before, TargetCSF);
	#else
		UE_LOG(LogTemp, Display, TEXT("MOBILE_DISPLAY_SCALE_FACTOR: mode=%d csf=%.2f -> %.2f"),
			Settings.DisplayScaleMode, Before, TargetCSF);
	#endif
	}
}

void ApplyCutoutSetting()
{
	const int32 DesiredState = Settings.bExpandCutout ? 1 : 0;
	if (AppliedCutoutState == DesiredState)
	{
		return;
	}
	JNIEnv* Env = AndroidJavaEnv::GetJavaEnv(true);
	jobject Activity = AndroidJavaEnv::GetGameActivityThis();
	if (!Env || !Activity)
	{
		return;
	}
	jclass ActivityClass = Env->GetObjectClass(Activity);
	if (!ActivityClass)
	{
		return;
	}
	jmethodID Method = Env->GetMethodID(ActivityClass, "votvSetCutoutMode", "(Z)V");
	Env->DeleteLocalRef(ActivityClass);
	if (Method)
	{
		Env->CallVoidMethod(Activity, Method, Settings.bExpandCutout ? JNI_TRUE : JNI_FALSE);
		if (Env->ExceptionCheck())
		{
			Env->ExceptionClear();
		}
		else
		{
			AppliedCutoutState = DesiredState;
		#if UE_BUILD_SHIPPING
			__android_log_print(ANDROID_LOG_INFO, "VotVDisplay", "MOBILE_DISPLAY_CUTOUT: expand=%d", DesiredState);
		#else
			UE_LOG(LogTemp, Display, TEXT("MOBILE_DISPLAY_CUTOUT: expand=%d"), DesiredState);
		#endif
		}
	}
}

void ApplyMenuBorderSettings(const FMobileRenderCandidates& Candidates)
{
	for (const TWeakObjectPtr<UUserWidget>& WeakMenu : Candidates.MenuWidgets)
	{
		UUserWidget* Menu = WeakMenu.Get();
		if (!IsValid(Menu) || Menu->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) || !Menu->WidgetTree)
		{
			continue;
		}
		const FObjectKey MenuKey(Menu);
		if (!InspectedMenuWidgets.Contains(MenuKey))
		{
			InspectedMenuWidgets.Add(MenuKey);
			Menu->WidgetTree->ForEachWidget([](UWidget* Widget)
			{
				UCanvasPanel* Panel = Cast<UCanvasPanel>(Widget);
				if (!IsValid(Panel))
				{
					return;
				}
				const FString PanelName = Panel->GetName();
				if (PanelName.Equals(TEXT("borders"), ESearchCase::IgnoreCase) ||
					PanelName.StartsWith(TEXT("borders_"), ESearchCase::IgnoreCase))
				{
					CachedMenuBorderPanels.AddUnique(TWeakObjectPtr<UCanvasPanel>(Panel));
				}
			});
		}
	}

	for (int32 Idx = CachedMenuBorderPanels.Num() - 1; Idx >= 0; --Idx)
	{
		UCanvasPanel* Panel = CachedMenuBorderPanels[Idx].Get();
		if (!IsValid(Panel))
		{
			CachedMenuBorderPanels.RemoveAtSwap(Idx, 1, false);
			continue;
		}
		const FObjectKey Key(Panel);
		uint8* OriginalVis = MenuBorderOriginalVisibility.Find(Key);
		if (!OriginalVis)
		{
			const uint8 CurVis = static_cast<uint8>(Panel->GetVisibility());
			MenuBorderOriginalVisibility.Add(Key, CurVis);
			OriginalVis = MenuBorderOriginalVisibility.Find(Key);
		}
		const ESlateVisibility DesiredVis = Settings.bUnlockAspectRatio
			? ESlateVisibility::Collapsed
			: static_cast<ESlateVisibility>(*OriginalVis);
		if (Panel->GetVisibility() != DesiredVis)
		{
			Panel->SetVisibility(DesiredVis);
		#if UE_BUILD_SHIPPING
			__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
				"MOBILE_MENU_BORDERS: panel=%s vis=%d (orig=%d unlock=%d)",
				TCHAR_TO_UTF8(*Panel->GetPathName()), static_cast<int32>(DesiredVis),
				int32(*OriginalVis), Settings.bUnlockAspectRatio ? 1 : 0);
		#else
			UE_LOG(LogTemp, Display, TEXT("MOBILE_MENU_BORDERS: panel=%s vis=%d (orig=%d unlock=%d)"),
				*Panel->GetPathName(), static_cast<int32>(DesiredVis),
				int32(*OriginalVis), Settings.bUnlockAspectRatio ? 1 : 0);
		#endif
		}
	}
}

void ApplyCameraAspectSettings()
{
	EnsureAspectViewExtensionRegistered();
	const FMobileRenderCandidates& Candidates = GetMobileRenderCandidates();
	ApplyMenuBorderSettings(Candidates);
	for (const TWeakObjectPtr<UCameraComponent>& WeakCam : Candidates.Cameras)
	{
		UCameraComponent* Cam = WeakCam.Get();
		if (!IsValid(Cam) || Cam->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			continue;
		}
		const FObjectKey Key(Cam);
		uint8* Original = CameraOriginalConstrainAspect.Find(Key);
		if (!Original)
		{
			const uint8 Cur = Cam->bConstrainAspectRatio ? 1 : 0;
			CameraOriginalConstrainAspect.Add(Key, Cur);
			Original = CameraOriginalConstrainAspect.Find(Key);
		}
		const bool bDesired = Settings.bUnlockAspectRatio ? false : (*Original != 0);
		if (bool(Cam->bConstrainAspectRatio) != bDesired)
		{
			Cam->bConstrainAspectRatio = bDesired;
		#if UE_BUILD_SHIPPING
			__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
				"MOBILE_CAMERA_ASPECT: cam=%s constrain=%d (orig=%d unlock=%d)",
				TCHAR_TO_UTF8(*Cam->GetPathName()), bDesired ? 1 : 0, int32(*Original), Settings.bUnlockAspectRatio ? 1 : 0);
		#else
			UE_LOG(LogTemp, Display, TEXT("MOBILE_CAMERA_ASPECT: cam=%s constrain=%d (orig=%d unlock=%d)"),
				*Cam->GetPathName(), bDesired ? 1 : 0, int32(*Original), Settings.bUnlockAspectRatio ? 1 : 0);
		#endif
		}
	}
	for (const TWeakObjectPtr<APlayerCameraManager>& WeakMgr : Candidates.Managers)
	{
		APlayerCameraManager* Mgr = WeakMgr.Get();
		if (!IsValid(Mgr) || Mgr->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			continue;
		}
		const FObjectKey Key(Mgr);
		uint8* Original = ManagerOriginalConstrainAspect.Find(Key);
		if (!Original)
		{
			const uint8 Cur = Mgr->bDefaultConstrainAspectRatio ? 1 : 0;
			ManagerOriginalConstrainAspect.Add(Key, Cur);
			Original = ManagerOriginalConstrainAspect.Find(Key);
		}
		const bool bDesired = Settings.bUnlockAspectRatio ? false : (*Original != 0);
		if (bool(Mgr->bDefaultConstrainAspectRatio) != bDesired)
		{
			Mgr->bDefaultConstrainAspectRatio = bDesired;
		}
		if (Settings.bUnlockAspectRatio)
		{
			Mgr->ViewTarget.POV.bConstrainAspectRatio = false;
			Mgr->PendingViewTarget.POV.bConstrainAspectRatio = false;
			FMinimalViewInfo CachedPOV = Mgr->GetCameraCachePOV();
			if (CachedPOV.bConstrainAspectRatio)
			{
				CachedPOV.bConstrainAspectRatio = false;
				Mgr->SetCameraCachePOV(CachedPOV);
			}
		}
	}
}

void ConsoleCommandThunk(UObject* Context, FFrame& Stack, RESULT_DECL)
{
	P_GET_OBJECT(UObject, WorldContextObject);
	P_GET_PROPERTY(FStrProperty, Command);
	P_GET_OBJECT(APlayerController, SpecificPlayer);
	P_FINISH;
	P_NATIVE_BEGIN;
	FString EffectiveCommand = Command;
	bool bBlocked = false;
	TArray<FString> Tokens;
	Command.ParseIntoArrayWS(Tokens);
	if (Tokens.Num() >= 1)
	{
		const FString& CmdName = Tokens[0];
		// Translate desktop r.setRes WxH into safe Android r.ScreenPercentage instead of silently ignoring it.
		if (CmdName.Equals(TEXT("r.setRes"), ESearchCase::IgnoreCase))
		{
			bBlocked = true;
			if (Tokens.Num() >= 2)
			{
				FString ResToken = Tokens[1];
				int32 XIdx = INDEX_NONE;
				if (ResToken.FindChar(TEXT('x'), XIdx) || ResToken.FindChar(TEXT('X'), XIdx))
				{
					const FString WStr = ResToken.Left(XIdx);
					FString HStr = ResToken.Mid(XIdx + 1);
					int32 HDigits = 0;
					while (HDigits < HStr.Len() && FChar::IsDigit(HStr[HDigits])) { ++HDigits; }
					HStr = HStr.Left(HDigits);
					const int32 ReqW = FCString::Atoi(*WStr);
					const int32 ReqH = FCString::Atoi(*HStr);
					if (ReqW >= 320 && ReqH >= 240)
					{
						const FIntPoint Native = GetMobileNativeViewportSize();
						const int32 NativeShort = FMath::Max(240, FMath::Min(Native.X, Native.Y));
						const int32 ReqShort = FMath::Min(ReqW, ReqH);
						const float NewScale = FMath::Clamp(float(ReqShort) / float(NativeShort), 0.45f, 1.00f);
						Settings.RenderScale = NewScale;
						SaveMobileGraphicsSettingsToConfig();
						SetFloatScalability(TEXT("r.ScreenPercentage"), EffectiveScreenPercentage());
						UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_SETRES_MAPPED: requested=%dx%d native=%dx%d -> r.ScreenPercentage=%.0f%%"),
							ReqW, ReqH, Native.X, Native.Y, EffectiveScreenPercentage());
					}
				}
			}
		}
		// Block desktop display/RHI/HDR commands that can blackscreen or crash Android Vulkan Surface.
		else if (CmdName.Equals(TEXT("SetGraphicsRHI"), ESearchCase::IgnoreCase) ||
			CmdName.Equals(TEXT("EnableHDRDisplayOutput"), ESearchCase::IgnoreCase) ||
			CmdName.Equals(TEXT("HighResShot"), ESearchCase::IgnoreCase) ||
			CmdName.StartsWith(TEXT("r.HDR."), ESearchCase::IgnoreCase))
		{
			UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_COMMAND_BLOCKED: %s"), *Command);
			bBlocked = true;
		}
	}
	int32 RequestedValue = 0;
	float RequestedFloat = 0.0f;
	if (!bBlocked && Tokens.Num() == 2 && LexTryParseString(RequestedValue, *Tokens[1]))
	{
		const FString& Name = Tokens[0];
		int32 EffectiveValue = RequestedValue;
		if (Name.Equals(TEXT("r.Streaming.PoolSize"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = RequestedValue <= 0 ? TexturePoolLimitMB : FMath::Min(RequestedValue, TexturePoolLimitMB);
		}
		else if (Name.Equals(TEXT("r.Streaming.MaxTempMemoryAllowed"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = RequestedValue <= 0 ? TextureUploadLimitMB : FMath::Min(RequestedValue, TextureUploadLimitMB);
		}
		else if (Name.Equals(TEXT("r.SSR.Quality"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.VolumetricFog"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.HZBOcclusion"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.SSGI.Enable"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.SSGI.Quality"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.AmbientOcclusionLevels"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.MotionBlurQuality"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = FMath::Min(RequestedValue, 0);
		}
		else if (Name.Equals(TEXT("r.EyeAdaptationQuality"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = FMath::Clamp(RequestedValue, 0, 2);
		}
		else if (Name.Equals(TEXT("r.ScreenPercentage"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = FMath::Clamp(RequestedValue, 45, 100);
		}
		else if (Name.Equals(TEXT("r.BloomQuality"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = FMath::Clamp(RequestedValue, 0, 3);
		}
		else if (Name.Equals(TEXT("r.DepthOfFieldQuality"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.RefractionQuality"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.LensFlareQuality"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = FMath::Clamp(RequestedValue, 0, 1);
		}
		else if (Name.Equals(TEXT("r.MaxAnisotropy"), ESearchCase::IgnoreCase))
		{
			EffectiveValue = FMath::Clamp(RequestedValue, 1, 4);
		}
		else if (Name.Equals(TEXT("r.MaterialQualityLevel"), ESearchCase::IgnoreCase) &&
			RequestedValue >= 0 && RequestedValue <= 3)
		{
			// This cook exposes quality 1. Keep the saved preference independent of the shader tier.
			EffectiveValue = 1;
			static uint32 ReportedRequests = 0;
			const uint32 Bit = 1u << RequestedValue;
			if (RequestedValue != 1 && !(ReportedRequests & Bit))
			{
				ReportedRequests |= Bit;
				UE_LOG(LogTemp, Display, TEXT("MOBILE_MATERIAL_QUALITY_RESOLVED: requested=%d cooked=1 savedPreferenceUnchanged=1"), RequestedValue);
			}
		}
		if (EffectiveValue != RequestedValue)
		{
			EffectiveCommand = FString::Printf(TEXT("%s %d"), *Name, EffectiveValue);
			if (!Name.Equals(TEXT("r.MaterialQualityLevel"), ESearchCase::IgnoreCase))
			{
				UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_COMMAND_LIMIT: %s requested=%d applied=%d"), *Name, RequestedValue, EffectiveValue);
			}
		}
	}
	else if (!bBlocked && Tokens.Num() == 2 && LexTryParseString(RequestedFloat, *Tokens[1]))
	{
		const FString& Name = Tokens[0];
		float EffectiveFloat = RequestedFloat;
		if (Name.Equals(TEXT("r.ScreenPercentage"), ESearchCase::IgnoreCase))
		{
			EffectiveFloat = FMath::Clamp(RequestedFloat, 45.0f, 100.0f);
		}
		else if (Name.Equals(TEXT("r.Shadow.DistanceScale"), ESearchCase::IgnoreCase))
		{
			EffectiveFloat = FMath::Clamp(RequestedFloat, 0.0f, 1.00f);
		}
		else if (Name.Equals(TEXT("foliage.DensityScale"), ESearchCase::IgnoreCase))
		{
			EffectiveFloat = FMath::Clamp(RequestedFloat, 0.0f, 1.00f);
		}
		else if (Name.Equals(TEXT("grass.DensityScale"), ESearchCase::IgnoreCase))
		{
			EffectiveFloat = FMath::Clamp(RequestedFloat, 0.0f, 1.00f);
		}
		else if (Name.Equals(TEXT("r.SSR.Quality"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.VolumetricFog"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.SSGI.Enable"), ESearchCase::IgnoreCase) ||
			Name.Equals(TEXT("r.AmbientOcclusionLevels"), ESearchCase::IgnoreCase))
		{
			EffectiveFloat = 0.0f;
		}
		else if (Name.Equals(TEXT("r.EyeAdaptationQuality"), ESearchCase::IgnoreCase))
		{
			EffectiveFloat = FMath::Clamp(RequestedFloat, 0.0f, 2.0f);
		}
		if (!FMath::IsNearlyEqual(EffectiveFloat, RequestedFloat, 0.001f))
		{
			EffectiveCommand = FString::Printf(TEXT("%s %.3f"), *Name, EffectiveFloat);
			UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_COMMAND_LIMIT: %s requested=%.3f applied=%.3f"), *Name, RequestedFloat, EffectiveFloat);
		}
	}
	if (!bBlocked)
	{
		UKismetSystemLibrary::ExecuteConsoleCommand(WorldContextObject, EffectiveCommand, SpecificPlayer);
	}
	P_NATIVE_END;
}

void ClearPostProcessScreenPercentageOverrides()
{
	const FMobileRenderCandidates& Candidates = GetMobileRenderCandidates();
	for (const TWeakObjectPtr<APostProcessVolume>& WeakVol : Candidates.Volumes)
	{
		if (APostProcessVolume* Vol = WeakVol.Get())
		{
			if (Vol->Settings.bOverride_ScreenPercentage)
			{
				Vol->Settings.bOverride_ScreenPercentage = false;
			}
		}
	}
	for (const TWeakObjectPtr<UPostProcessComponent>& WeakComp : Candidates.Components)
	{
		if (UPostProcessComponent* Comp = WeakComp.Get())
		{
			if (Comp->Settings.bOverride_ScreenPercentage)
			{
				Comp->Settings.bOverride_ScreenPercentage = false;
			}
		}
	}
	for (const TWeakObjectPtr<UCameraComponent>& WeakCam : Candidates.Cameras)
	{
		if (UCameraComponent* Cam = WeakCam.Get())
		{
			if (Cam->PostProcessSettings.bOverride_ScreenPercentage)
			{
				Cam->PostProcessSettings.bOverride_ScreenPercentage = false;
			}
		}
	}
}

void ApplyDisplayAndAA(bool bApplyRenderScale, bool bApplyFPS, bool bApplyAA, bool bApplyFeatureAA)
{
	if (bApplyRenderScale)
	{
		ClearPostProcessScreenPercentageOverrides();
		SetFloatScalability(TEXT("r.ScreenPercentage"), EffectiveScreenPercentage());
	}
	if (bApplyFPS)
	{
		SetFloatScalability(TEXT("t.MaxFPS"), float(EffectiveAppliedFPS()));
		ApplyRequestedFramePace();
	}
	if (bApplyAA)
	{
		const bool bSM5 = IsSM5OrHigher();
		if (!bSM5)
		{
			SetIntScalability(TEXT("r.MobileMSAA"), Settings.MobileMSAA);
		}
		if (bApplyFeatureAA)
		{
			if (bSM5 && Settings.AAMode == 4)
			{
				// SceneView::SetupAntiAliasingMethod() downgrades AAM_TemporalAA to FXAA if Quality < 3.
				SetIntScalability(TEXT("r.DefaultFeature.AntiAliasing"), 2);
				SetIntScalability(TEXT("r.PostProcessAAQuality"), 3);
			}
			else if (Settings.AAMode == 1)
			{
				// Enable FXAA path in SceneView::SetupAntiAliasingMethod().
				SetIntScalability(TEXT("r.DefaultFeature.AntiAliasing"), 1);
				SetIntScalability(TEXT("r.PostProcessAAQuality"), 2);
			}
			else
			{
				// Avoid falling back to DefaultEngine r.DefaultFeature.AntiAliasing=2 when Off/MSAA is chosen.
				SetIntScalability(TEXT("r.DefaultFeature.AntiAliasing"), 0);
				SetIntScalability(TEXT("r.PostProcessAAQuality"), 0);
			}
		}
	}
	// Cooked material tier is resolved at the command bridge, independently of presets.
}

void UpdateSustained30()
{
	const bool bEnable = CVarSustained30.GetValueOnGameThread() == 1 && IsSM5OrHigher() && Settings.QualityPreset != 3;
	if (bEnable == bSustained30Active) { return; }
	bSustained30Active = bEnable;
	ApplyDisplayAndAA(true, true, false, false);
	UE_LOG(LogTemp, Display, TEXT("MOBILE_SUSTAINED_30: active=%d effectiveFPS=%d screenPct=%.1f savedFPS=%d savedScreenPct=%.1f"),
		int32(bEnable), EffectiveTargetFPS(), EffectiveScreenPercentage(), Settings.TargetFPS, Settings.RenderScale * 100.0f);
}

void ApplyGranularScalabilitySettings()
{
	if (Settings.QualityPreset == 3) { return; }

	const bool bSM5 = IsSM5OrHigher();
	const int32 ShadowIdx = FMath::Clamp(Settings.ShadowLevel, 0, int32(UE_ARRAY_COUNT(ShadowProfiles)) - 1);
	const FMobileShadowProfile& Shadow = ShadowProfiles[ShadowIdx];
	const int32 TargetCascades = bSM5 ? Shadow.ShadowCascades : FMath::Min(Shadow.ShadowCascades, 1);
	SetIntScalability(TEXT("sg.ShadowQuality"), ShadowIdx);
	SetIntScalability(TEXT("r.ShadowQuality"), Shadow.ShadowQuality);
	SetIntScalability(TEXT("r.Shadow.MaxResolution"), Shadow.ShadowMaxResolution);
	SetIntScalability(TEXT("r.Shadow.MaxCSMResolution"), Shadow.ShadowMaxResolution);
	SetFloatScalability(TEXT("r.Shadow.DistanceScale"), Shadow.ShadowDistanceScale);
	SetIntScalability(TEXT("r.Shadow.CSM.MaxCascades"), TargetCascades);
	if (!bSM5)
	{
		SetIntScalability(TEXT("r.Shadow.CSM.MaxMobileCascades"), TargetCascades);
	}
	SetFloatScalability(TEXT("r.Shadow.RadiusThreshold"), Shadow.ShadowRadiusThreshold);
	SetFloatScalability(TEXT("r.Shadow.CSM.TransitionScale"), Settings.ShadowLevel <= 1 ? 0.25f : 0.5f);
	SetIntScalability(TEXT("r.AllowLandscapeShadows"), Settings.ShadowLevel <= 1 ? 0 : 1);
	SetIntScalability(TEXT("r.CapsuleShadows"), ShadowIdx >= 2 ? 1 : 0);
	SetIntScalability(TEXT("r.DistanceFieldShadowing"), 0);
	SetIntScalability(TEXT("r.DistanceFieldAO"), 0);

	const float ViewDistance = FMath::Clamp(Settings.ViewDistanceScale, 0.35f, 1.00f);
	const int32 SkeletalLODBias = ViewDistance < 0.55f ? 2 : (ViewDistance < 0.80f ? 1 : 0);
	SetFloatScalability(TEXT("r.ViewDistanceScale"), ViewDistance);
	SetIntScalability(TEXT("r.SkeletalMeshLODBias"), SkeletalLODBias);

	const FMobileFoliageProfile Foliage = FoliageProfiles[FMath::Clamp(Settings.FoliageLevel, 0, int32(UE_ARRAY_COUNT(FoliageProfiles)) - 1)];
	SetIntScalability(TEXT("grass.Enable"), Settings.FoliageLevel > 0 ? 1 : 0);
	SetFloatScalability(TEXT("foliage.DensityScale"), Foliage.FoliageDensityScale);
	SetFloatScalability(TEXT("grass.DensityScale"), Foliage.GrassDensityScale);
	SetFloatScalability(TEXT("grass.CullDistanceScale"), Foliage.GrassCullDistanceScale);
	SetFloatScalability(TEXT("foliage.LODDistanceScale"), Foliage.FoliageLODDistanceScale);

	const FMobileEffectsProfile& Effects = EffectsProfiles[FMath::Clamp(Settings.EffectsLevel, 0, int32(UE_ARRAY_COUNT(EffectsProfiles)) - 1)];
	SetIntScalability(TEXT("r.DepthOfFieldQuality"), Effects.DepthOfFieldQuality);
	SetIntScalability(TEXT("r.BloomQuality"), Effects.BloomQuality);
	SetIntScalability(TEXT("r.LightShaftQuality"), Effects.LightShaftQuality);
	SetIntScalability(TEXT("r.RefractionQuality"), Effects.RefractionQuality);
	SetIntScalability(TEXT("r.Tonemapper.Quality"), Effects.TonemapperQuality);
	SetFloatScalability(TEXT("r.Tonemapper.Sharpen"), 0.25f);
	SetIntScalability(TEXT("r.AmbientOcclusionLevels"), 0);
	SetIntScalability(TEXT("r.EyeAdaptationQuality"), Settings.bAutoExposure ? 2 : 0);
	SetIntScalability(TEXT("r.TranslucentLightingVolume"), Settings.EffectsLevel == 0 ? 0 : 1);
	SetIntScalability(TEXT("r.LightFunctionQuality"), 1);
	if (!bSM5)
	{
		SetIntScalability(TEXT("r.Mobile.AmbientOcclusionTechnique"), 0);
	}
	SetIntScalability(TEXT("r.MotionBlurQuality"), 0);
	SetIntScalability(TEXT("r.LensFlareQuality"), Settings.EffectsLevel >= 2 ? 1 : 0);
	SetIntScalability(TEXT("r.SceneColorFringeQuality"), 0);
	SetIntScalability(TEXT("r.SkyLight.RealTimeReflectionCapture"), 0);
	SetIntScalability(TEXT("r.SSS.Quality"), 0);
	SetIntScalability(TEXT("r.SSS.Scale"), 0);
	SetIntScalability(TEXT("r.SSR.Quality"), 0);
	SetIntScalability(TEXT("r.VolumetricFog"), 0);
	SetIntScalability(TEXT("r.HZBOcclusion"), 0);
	SetIntScalability(TEXT("r.SSGI.Enable"), 0);
	SetIntScalability(TEXT("r.ParticleLODBias"), Effects.ParticleLODBias);
	SetIntScalability(TEXT("r.ParticleLightQuality"), FMath::Min(Effects.ParticleLightQuality, 1));
	SetFloatScalability(TEXT("r.EmitterSpawnRateScale"), Effects.EmitterSpawnRateScale);
	SetIntScalability(TEXT("FX.MaxCPUParticlesPerEmitter"), GetMobileCpuParticleCap());

	const FMobileDetailProfile& Detail = DetailProfiles[FMath::Clamp(Settings.DetailLevel, 0, int32(UE_ARRAY_COUNT(DetailProfiles)) - 1)];
	SetIntScalability(TEXT("r.DetailMode"), Detail.DetailMode);
	SetFloatScalability(TEXT("r.MipMapLODBias"), Detail.MipMapLODBias);
	SetFloatScalability(TEXT("r.StaticMeshLODDistanceScale"), Detail.StaticMeshLODDistanceScale);
	SetFloatScalability(TEXT("r.LightMaxDrawDistanceScale"), Settings.DetailLevel == 0 ? 0.55f : (Settings.DetailLevel == 1 ? 0.70f : 0.85f));
	SetFloatScalability(TEXT("r.MinScreenRadiusForLights"), Settings.DetailLevel == 0 ? 0.09f : (Settings.DetailLevel == 1 ? 0.07f : 0.05f));
	SetFloatScalability(TEXT("r.Decal.FadeScreenSizeMult"), Settings.DetailLevel == 0 ? 1.5f : (Settings.DetailLevel == 1 ? 1.2f : 1.0f));
	SetIntScalability(TEXT("r.Streaming.MipBias"), 0);
	SetIntScalability(TEXT("r.MaxAnisotropy"), Settings.DetailLevel == 0 ? 2 : 4);
}

void EnforceSettings()
{
	if (Settings.QualityPreset != 3)
	{
		ApplyGranularScalabilitySettings();
		ApplyDisplayAndAA(true, true, true, true);
	}
	else
	{
		// When user applied in-game settings (button_apply), preserve game's scalability/FPS/resolution/PPAA
		// and only enforce the hardware MSAA count + portal render target budget.
		ApplyDisplayAndAA(false, false, true, false);
	}
	ApplyDisplayScaleFactor();
	ApplyCutoutSetting();
	ApplyCameraAspectSettings();
}
#endif
}

void ApplyQualityPresetToSettings(int32 PresetIndex, FMobileGraphicsSettings& InOutSettings)
{
	if (PresetIndex < 0 || PresetIndex >= int32(UE_ARRAY_COUNT(PresetDefaults))) { return; }
	const FMobilePresetDefaults& Preset = PresetDefaults[PresetIndex];
	InOutSettings.QualityPreset = PresetIndex;
	InOutSettings.RenderScale = Preset.RenderScale;
	InOutSettings.ShadowLevel = Preset.ShadowLevel;
	InOutSettings.ViewDistanceScale = Preset.ViewDistanceScale;
	InOutSettings.FoliageLevel = Preset.FoliageLevel;
	InOutSettings.EffectsLevel = Preset.EffectsLevel;
	InOutSettings.DetailLevel = Preset.DetailLevel;
}

FIntPoint GetMobileNativeViewportSize()
{
	if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
	{
		const FIntPoint Size = GEngine->GameViewport->Viewport->GetSizeXY();
		if (Size.X >= 320 && Size.Y >= 240)
		{
			return Size;
		}
	}
	return FIntPoint(1920, 1080);
}

#if PLATFORM_ANDROID
void SyncSettingsFromLiveCVars()
{
	IConsoleManager& ConsoleMgr = IConsoleManager::Get();
	if (IConsoleVariable* AeVar = ConsoleMgr.FindConsoleVariable(TEXT("r.EyeAdaptationQuality")))
	{
		Settings.bAutoExposure = (AeVar->GetInt() > 0);
	}
	if (IConsoleVariable* PctVar = ConsoleMgr.FindConsoleVariable(TEXT("r.ScreenPercentage")))
	{
		Settings.RenderScale = FMath::Clamp(PctVar->GetFloat() / 100.0f, 0.45f, 1.00f);
	}
	if (IConsoleVariable* FpsVar = ConsoleMgr.FindConsoleVariable(TEXT("t.MaxFPS")))
	{
		const int32 LiveFps = FMath::RoundToInt(FpsVar->GetFloat());
		if (!bMenuOrPauseCapActive || LiveFps != FMath::Min(EffectiveTargetFPS(), 30))
		{
			Settings.TargetFPS = NormalizeTargetFPS(LiveFps);
		}
	}
	if (IConsoleVariable* ShadowVar = ConsoleMgr.FindConsoleVariable(TEXT("r.ShadowQuality")))
	{
		const int32 LiveShadow = ShadowVar->GetInt();
		if (LiveShadow <= 0)
		{
			Settings.ShadowLevel = 0;
		}
		else if (IConsoleVariable* SgShadow = ConsoleMgr.FindConsoleVariable(TEXT("sg.ShadowQuality")))
		{
			Settings.ShadowLevel = FMath::Clamp(SgShadow->GetInt(), 1, 3);
		}
		else
		{
			Settings.ShadowLevel = (LiveShadow <= 2) ? 1 : ((LiveShadow == 3) ? 2 : 3);
		}
	}
	if (IConsoleVariable* ViewVar = ConsoleMgr.FindConsoleVariable(TEXT("r.ViewDistanceScale")))
	{
		Settings.ViewDistanceScale = FMath::Clamp(ViewVar->GetFloat(), 0.35f, 1.00f);
	}
	if (IConsoleVariable* SgFoliage = ConsoleMgr.FindConsoleVariable(TEXT("sg.FoliageQuality")))
	{
		Settings.FoliageLevel = FMath::Clamp(SgFoliage->GetInt(), 0, 3);
	}
	else if (IConsoleVariable* GrassVar = ConsoleMgr.FindConsoleVariable(TEXT("grass.DensityScale")))
	{
		const float Grass = GrassVar->GetFloat();
		Settings.FoliageLevel = Grass <= 0.05f ? 0 : (Grass <= 0.35f ? 1 : (Grass <= 0.70f ? 2 : 3));
	}
	if (IConsoleVariable* SgEffects = ConsoleMgr.FindConsoleVariable(TEXT("sg.EffectsQuality")))
	{
		Settings.EffectsLevel = FMath::Clamp(SgEffects->GetInt(), 0, 2);
	}
	if (IConsoleVariable* DetailVar = ConsoleMgr.FindConsoleVariable(TEXT("r.DetailMode")))
	{
		Settings.DetailLevel = FMath::Clamp(DetailVar->GetInt(), 0, 2);
	}
}
#endif

FMobileGraphicsSettings GetMobileGraphicsSettings() { return Settings; }

int32 GetMobileCpuParticleCap()
{
	if (Settings.QualityPreset == 3) { return MobileCpuParticleCeiling; }
	const int32 Level = FMath::Clamp(Settings.EffectsLevel, 0, int32(UE_ARRAY_COUNT(EffectsProfiles)) - 1);
	return FMath::Min(EffectsProfiles[Level].MaxCPUParticlesPerEmitter, MobileCpuParticleCeiling);
}

void ApplyMobileGraphicsSettings(const FMobileGraphicsSettings& Requested)
{
	bAwaitingPostLoadSync = false;
#if PLATFORM_ANDROID
	bPendingGameApplySync = false;
	bPendingMobileReenforce = false;
#endif
	const FMobileGraphicsSettings Previous = Settings;
	Settings.RenderScale = FMath::Clamp(Requested.RenderScale, 0.45f, 1.00f);
	Settings.PortalScale = FMath::Clamp(Requested.PortalScale, 0.25f, 0.75f);
	Settings.TargetFPS = NormalizeTargetFPS(Requested.TargetFPS);
	int32 NormalizedAA = NormalizeAAModeForFeatureLevel(Requested.AAMode);
	if (Requested.AAMode == Previous.AAMode && Requested.MobileMSAA != Previous.MobileMSAA)
	{
		NormalizedAA = NormalizeAAModeForFeatureLevel(MobileMSAAToAAMode(Requested.MobileMSAA));
	}
	Settings.AAMode = NormalizedAA;
	Settings.MobileMSAA = AAModeToMobileMSAA(Settings.AAMode);
	Settings.QualityPreset = FMath::Clamp(Requested.QualityPreset, 0, 4);
	Settings.ShadowLevel = FMath::Clamp(Requested.ShadowLevel, 0, 3);
	Settings.ViewDistanceScale = FMath::Clamp(Requested.ViewDistanceScale, 0.35f, 1.00f);
	Settings.FoliageLevel = FMath::Clamp(Requested.FoliageLevel, 0, 3);
	Settings.EffectsLevel = FMath::Clamp(Requested.EffectsLevel, 0, 2);
	Settings.DetailLevel = FMath::Clamp(Requested.DetailLevel, 0, 2);
	Settings.Brightness = FMath::Clamp(Requested.Brightness, 0.50f, 2.00f);
	Settings.bAutoExposure = Requested.bAutoExposure;
	Settings.DisplayScaleMode = FMath::Clamp(Requested.DisplayScaleMode, 0, 3);
	Settings.bExpandCutout = Requested.bExpandCutout;
	Settings.bUnlockAspectRatio = Requested.bUnlockAspectRatio;
#if PLATFORM_ANDROID
	check(IsInGameThread());
	UpdateSustained30();
	SaveMobileGraphicsSettingsToConfig();
	for (auto It = PortalTargets.CreateIterator(); It; ++It)
	{
		UTextureRenderTarget2D* Target = It.Value().Target.Get();
		if (!IsValid(Target)) { It.RemoveCurrent(); continue; }
		const FIntPoint Size = PortalDimensions(It.Value().OriginalSize);
		if (Target->SizeX != Size.X || Target->SizeY != Size.Y) { Target->ResizeTarget(Size.X, Size.Y); }
	}
	if (Settings.QualityPreset != 3)
	{
		EnforceSettings();
	}
	else
	{
		if (Previous.QualityPreset != 3)
		{
			ReleaseScalabilityOverridesToScalability();
		}
		const bool bChangedScale = !FMath::IsNearlyEqual(Previous.RenderScale, Settings.RenderScale, 0.001f);
		const bool bChangedFPS = Previous.TargetFPS != Settings.TargetFPS;
		const bool bChangedAA = Previous.AAMode != Settings.AAMode || Previous.MobileMSAA != Settings.MobileMSAA;
		const bool bChangedAE = Previous.bAutoExposure != Settings.bAutoExposure;
		ApplyDisplayAndAA(bChangedScale, bChangedFPS, true, bChangedAA);
		if (bChangedAE)
		{
			SetIntScalability(TEXT("r.EyeAdaptationQuality"), Settings.bAutoExposure ? 2 : 0);
		}
		ApplyDisplayScaleFactor();
		ApplyCutoutSetting();
		ApplyCameraAspectSettings();
	}
	SyncBrightnessWithGameWorld(nullptr, true);
	ApplyBrightnessSettings();
#if UE_BUILD_SHIPPING
	__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
		"MOBILE_GRAPHICS_APPLIED: preset=%d dispMode=%d cutout=%d unlockAspect=%d scene=%d%% fps=%d",
		Settings.QualityPreset, Settings.DisplayScaleMode, Settings.bExpandCutout ? 1 : 0,
		Settings.bUnlockAspectRatio ? 1 : 0, FMath::RoundToInt(Settings.RenderScale * 100), Settings.TargetFPS);
#endif
	UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_APPLIED: preset=%d dispMode=%d cutout=%d unlockAspect=%d scene=%d%% portal=%d%% fps=%d aaMode=%d msaa=%dx shadow=%d viewDist=%d%% foliage=%d effects=%d detail=%d brightness=%.2f trackedPortalTargets=%d"),
		Settings.QualityPreset, Settings.DisplayScaleMode, Settings.bExpandCutout ? 1 : 0, Settings.bUnlockAspectRatio ? 1 : 0,
		FMath::RoundToInt(Settings.RenderScale * 100), FMath::RoundToInt(Settings.PortalScale * 100),
		Settings.TargetFPS, Settings.AAMode, Settings.MobileMSAA,
		Settings.ShadowLevel, FMath::RoundToInt(Settings.ViewDistanceScale * 100),
		Settings.FoliageLevel, Settings.EffectsLevel, Settings.DetailLevel, Settings.Brightness, PortalTargets.Num());
#endif
}

void InitializeMobileGraphicsBudget()
{
#if PLATFORM_ANDROID
	InitializeMobileCookedMaterialQuality();
	ConsoleCommandFunction = UKismetSystemLibrary::StaticClass()->FindFunctionByName(TEXT("ExecuteConsoleCommand"));
	if (ConsoleCommandFunction && ConsoleCommandFunction->HasAnyFunctionFlags(FUNC_Native) &&
		ConsoleCommandFunction->GetNativeFunc() && ConsoleCommandFunction->NumParms == 3 &&
		FindFProperty<FObjectPropertyBase>(ConsoleCommandFunction, TEXT("WorldContextObject")) &&
		FindFProperty<FStrProperty>(ConsoleCommandFunction, TEXT("Command")) &&
		FindFProperty<FObjectPropertyBase>(ConsoleCommandFunction, TEXT("SpecificPlayer")))
	{
		OriginalConsoleCommand = ConsoleCommandFunction->GetNativeFunc();
		ConsoleCommandFunction->SetNativeFunc(&ConsoleCommandThunk);
	}
	else
	{
		UE_LOG(LogTemp, Error, TEXT("MOBILE_MATERIAL_QUALITY_BRIDGE_UNAVAILABLE: original console contract retained"));
	}
	int32 LoadedVersion = 0;
	if (GConfig && !GGameUserSettingsIni.IsEmpty())
	{
		GConfig->GetInt(Section, TEXT("BudgetVersion"), LoadedVersion, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("RenderScale"), Settings.RenderScale, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("PortalScale"), Settings.PortalScale, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("TargetFPS"), Settings.TargetFPS, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("MobileMSAA"), Settings.MobileMSAA, GGameUserSettingsIni);
		if (!GConfig->GetInt(Section, TEXT("AAMode"), Settings.AAMode, GGameUserSettingsIni))
		{
			Settings.AAMode = MobileMSAAToAAMode(Settings.MobileMSAA);
		}
		GConfig->GetInt(Section, TEXT("QualityPreset"), Settings.QualityPreset, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("ShadowLevel"), Settings.ShadowLevel, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("ViewDistanceScale"), Settings.ViewDistanceScale, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("FoliageLevel"), Settings.FoliageLevel, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("EffectsLevel"), Settings.EffectsLevel, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("DetailLevel"), Settings.DetailLevel, GGameUserSettingsIni);
		GConfig->GetFloat(Section, TEXT("Brightness"), Settings.Brightness, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("AutoExposure"), Settings.bAutoExposure, GGameUserSettingsIni);
		GConfig->GetInt(Section, TEXT("DisplayScaleMode"), Settings.DisplayScaleMode, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("ExpandCutout"), Settings.bExpandCutout, GGameUserSettingsIni);
		GConfig->GetBool(Section, TEXT("UnlockAspectRatio"), Settings.bUnlockAspectRatio, GGameUserSettingsIni);
	}
	Settings.QualityPreset = FMath::Clamp(Settings.QualityPreset, 0, 4);
	if (LoadedVersion < CurrentBudgetVersion)
	{
		// Pre-v6 builds forced QualityPreset=3 on every Apply, leaving devices at 100% render scale.
		if (LoadedVersion < 6 && Settings.QualityPreset == 3)
		{
			Settings.QualityPreset = 1;
		}
		if (LoadedVersion < 7 && Settings.TargetFPS > 30)
		{
			Settings.TargetFPS = 30;
		}
		if (LoadedVersion < 8 && Settings.QualityPreset == 1)
		{
			ApplyQualityPresetToSettings(1, Settings);
		}
		else if (Settings.QualityPreset <= 2)
		{
			ApplyQualityPresetToSettings(Settings.QualityPreset, Settings);
		}
	}
	ApplyMobileGraphicsSettings(Settings);
	CreateFunction = UKismetRenderingLibrary::StaticClass()->FindFunctionByName(TEXT("CreateRenderTarget2D"));
	if (!MatchesCreateContract(CreateFunction))
	{
		UE_LOG(LogTemp, Error, TEXT("MOBILE_PORTAL_BUDGET_UNAVAILABLE: native CreateRenderTarget2D contract mismatch; original entry point unchanged"));
		return;
	}
	OriginalCreate = CreateFunction->GetNativeFunc();
	CreateFunction->SetNativeFunc(&CreateTargetThunk);
	UE_LOG(LogTemp, Display, TEXT("MOBILE_PORTAL_BUDGET_READY: exact portal_C only; terminal/UI targets unchanged"));
#if UE_BUILD_SHIPPING
	__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
		"MOBILE_DISPLAY_INIT: loadedVer=%d preset=%d dispMode=%d cutout=%d unlockAspect=%d",
		LoadedVersion, Settings.QualityPreset, Settings.DisplayScaleMode,
		Settings.bExpandCutout ? 1 : 0, Settings.bUnlockAspectRatio ? 1 : 0);
#endif
#endif
}

void EnforceMobileCameraAspect()
{
#if PLATFORM_ANDROID
	if (Settings.bUnlockAspectRatio)
	{
		ApplyCameraAspectSettings();
	}
#endif
}

void UpdateMobileStreamingBudget(bool bInBackground, bool bDuringMapLoad, uint64 AvailablePhysical, const TCHAR* Reason)
{
#if PLATFORM_ANDROID
	const uint64 AvailableMB = AvailablePhysical / (1024ULL * 1024ULL);
	const uint64 LowMemoryThresholdMB = bDuringMapLoad ? 650 : 560;
	const double Now = FPlatformTime::Seconds();
	const bool bPressureWasActive = bLowMemoryTexturePool;
	if (!CVarMobileMemoryPressureBudget.GetValueOnGameThread())
	{
		bLowMemoryTexturePool = false;
		TexturePoolRecoverySince = -1.0;
	}
	else if (AvailableMB > 0 && AvailableMB <= LowMemoryThresholdMB)
	{
		bLowMemoryTexturePool = true;
		TexturePoolRecoverySince = -1.0;
	}
	else if (bLowMemoryTexturePool && !bInBackground && !bDuringMapLoad && AvailableMB >= 760)
	{
		if (TexturePoolRecoverySince < 0.0) { TexturePoolRecoverySince = Now; }
		if (Now - TexturePoolRecoverySince >= 10.0) { bLowMemoryTexturePool = false; }
	}
	else
	{
		TexturePoolRecoverySince = -1.0;
	}

	TexturePoolLimitMB = bInBackground ? BackgroundTexturePoolMB :
		(bLowMemoryTexturePool ? LowMemoryTexturePoolMB : NormalTexturePoolMB);
	TextureUploadLimitMB = bInBackground ? 16 : 24;
	if (!bInBackground)
	{
		SetIntScalability(TEXT("r.Streaming.PoolSize"), TexturePoolLimitMB);
	}
	ClampStreamingPoolNow();
	if (bPressureWasActive != bLowMemoryTexturePool)
	{
	#if UE_BUILD_SHIPPING
		__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
			"MOBILE_TEXTURE_MEMORY_PRESSURE: active=%d availableMiB=%llu poolMiB=%d reason=%s",
			int32(bLowMemoryTexturePool), static_cast<unsigned long long>(AvailableMB), TexturePoolLimitMB, TCHAR_TO_UTF8(Reason));
	#else
		UE_LOG(LogTemp, Display, TEXT("MOBILE_TEXTURE_MEMORY_PRESSURE: active=%d availableMiB=%llu poolMiB=%d reason=%s"),
			int32(bLowMemoryTexturePool), AvailableMB, TexturePoolLimitMB, Reason);
	#endif
	}
#endif
}

void NotifyMobileGraphicsPreLoad()
{
#if PLATFORM_ANDROID
	bMapLoadInProgress = true;
	if (!bMenuOrPauseCapActive)
	{
		bMenuOrPauseCapActive = true;
		ApplyDisplayAndAA(false, true, false, false);
		UE_LOG(LogTemp, Display, TEXT("MOBILE_MENU_PAUSE_FPS_CAP: active=1 appliedFPS=%d savedFPS=%d reason=PreLoadMap"),
			EffectiveAppliedFPS(), Settings.TargetFPS);
	}
#endif
}

void NotifyMobileGraphicsPostLoad()
{
#if PLATFORM_ANDROID
	bMapLoadInProgress = false;
	bAwaitingPostLoadSync = true;
	PostLoadSyncDeadline = FPlatformTime::Seconds() + 25.0;
	LastSeenGameGamma = -1.0f;
#endif
}

void NotifyGameGraphicsApplied()
{
#if PLATFORM_ANDROID
	bAwaitingPostLoadSync = false;
	SyncBrightnessWithGameWorld(nullptr, false);
	// Respect the player's Apply click in VotV's built-in settings menu instead of reverting their changes
	// 0.35s later! Release ECVF_SetByConsole overrides so the game's Blueprint Apply commands take effect,
	// then adopt the resulting live CVars into Settings (QualityPreset=3: FollowGame).
	if (Settings.QualityPreset != 3)
	{
		ReleaseScalabilityOverridesToScalability();
		Settings.QualityPreset = 3;
	}
	ClearPostProcessScreenPercentageOverrides();
	SyncSettingsFromLiveCVars();
	ClampStreamingPoolNow();
	SaveMobileGraphicsSettingsToConfig();
	ApplyBrightnessSettings();
	bPendingGameApplySync = true;
	bPendingMobileReenforce = false;
	GameApplySyncDeadline = FPlatformTime::Seconds() + 0.35;
	if (bMenuOrPauseCapActive)
	{
		ApplyDisplayAndAA(false, true, false, false);
	}
	else
	{
		ApplyRequestedFramePace();
	}
	UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_GAME_APPLY: adopted preset=3 (FollowGame) scene=%d%% fps=%d shadow=%d viewDist=%d%% foliage=%d effects=%d detail=%d brightness=%.2f"),
		FMath::RoundToInt(Settings.RenderScale * 100), Settings.TargetFPS,
		Settings.ShadowLevel, FMath::RoundToInt(Settings.ViewDistanceScale * 100),
		Settings.FoliageLevel, Settings.EffectsLevel, Settings.DetailLevel, Settings.Brightness);
#endif
}

void SetMobileSettingsPanelVisible(bool bVisible)
{
#if PLATFORM_ANDROID
	const bool bWasOpen = bSettingsPanelOpen;
	bSettingsPanelOpen = bVisible;
	if (bVisible)
	{
		bAwaitingPostLoadSync = false;
		if (!bWasOpen && Settings.QualityPreset == 3)
		{
			SyncSettingsFromLiveCVars();
		}
	}
#endif
}

void TickMobileGraphicsBudget(UWorld* World)
{
	FMobilePerfScope Perf(EMobilePerfScope::GraphicsBudget);
#if PLATFORM_ANDROID
	UpdateSustained30();
	const bool bShouldCap30 = ShouldCapMenuOrPauseFPS(World);
	if (bShouldCap30 != bMenuOrPauseCapActive)
	{
		bMenuOrPauseCapActive = bShouldCap30;
		ApplyDisplayAndAA(false, true, false, false);
		UE_LOG(LogTemp, Display, TEXT("MOBILE_MENU_PAUSE_FPS_CAP: active=%d appliedFPS=%d savedFPS=%d world=%s"),
			int32(bMenuOrPauseCapActive), EffectiveAppliedFPS(), Settings.TargetFPS, *GetPathNameSafe(World));
	}
	const double Now = FPlatformTime::Seconds();
	static double NextDriftCheck = 0.0;
	if (bAwaitingPostLoadSync && Now > PostLoadSyncDeadline)
	{
		bAwaitingPostLoadSync = false;
	}
	if (bPendingGameApplySync && Settings.QualityPreset == 3 && Now >= GameApplySyncDeadline)
	{
		bPendingGameApplySync = false;
		SyncBrightnessWithGameWorld(World, false);
		SyncSettingsFromLiveCVars();
		ClampStreamingPoolNow();
		ApplyBrightnessSettings(World);
		SaveMobileGraphicsSettingsToConfig();
		if (bMenuOrPauseCapActive)
		{
			ApplyDisplayAndAA(false, true, false, false);
		}
		else
		{
			ApplyRequestedFramePace();
		}
		UE_LOG(LogTemp, Display, TEXT("MOBILE_GRAPHICS_GAME_APPLY_SYNCED: preset=3 scene=%d%% fps=%d shadow=%d viewDist=%d%% foliage=%d effects=%d detail=%d brightness=%.2f"),
			FMath::RoundToInt(Settings.RenderScale * 100), Settings.TargetFPS,
			Settings.ShadowLevel, FMath::RoundToInt(Settings.ViewDistanceScale * 100),
			Settings.FoliageLevel, Settings.EffectsLevel, Settings.DetailLevel, Settings.Brightness);
	}
	if (bPendingMobileReenforce && Settings.QualityPreset != 3 && Now >= MobileReenforceDeadline)
	{
		bPendingMobileReenforce = false;
		SyncBrightnessWithGameWorld(World, false);
		EnforceSettings();
		ClampStreamingPoolNow();
		ApplyBrightnessSettings(World);
		SaveMobileGraphicsSettingsToConfig();
	}
	if (Settings.QualityPreset != 3 && !bSettingsPanelOpen && (Now >= NextDriftCheck))
	{
		NextDriftCheck = Now + 0.5;
		{
			bool bDrifted = false;
			if (IConsoleVariable* Pct = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage")))
			{
				bDrifted |= !FMath::IsNearlyEqual(Pct->GetFloat(), EffectiveScreenPercentage(), 0.5f);
			}
			if (IConsoleVariable* MaxFps = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
			{
				bDrifted |= !FMath::IsNearlyEqual(MaxFps->GetFloat(), float(EffectiveAppliedFPS()), 0.5f);
			}
			if (IConsoleVariable* Shadows = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ShadowQuality")))
			{
				const FMobileShadowProfile& Shadow = ShadowProfiles[FMath::Clamp(Settings.ShadowLevel, 0, int32(UE_ARRAY_COUNT(ShadowProfiles)) - 1)];
				bDrifted |= (Shadows->GetInt() != Shadow.ShadowQuality);
				if (IConsoleVariable* Cascades = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Shadow.CSM.MaxCascades")))
				{
					const int32 TargetCascades = IsSM5OrHigher() ? Shadow.ShadowCascades : FMath::Min(Shadow.ShadowCascades, 1);
					bDrifted |= (Cascades->GetInt() != TargetCascades);
				}
			}
			if (IConsoleVariable* ViewDist = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ViewDistanceScale")))
			{
				bDrifted |= !FMath::IsNearlyEqual(ViewDist->GetFloat(), Settings.ViewDistanceScale, 0.01f);
			}
			if (IConsoleVariable* Grass = IConsoleManager::Get().FindConsoleVariable(TEXT("grass.DensityScale")))
			{
				const FMobileFoliageProfile& Foliage = FoliageProfiles[FMath::Clamp(Settings.FoliageLevel, 0, int32(UE_ARRAY_COUNT(FoliageProfiles)) - 1)];
				bDrifted |= !FMath::IsNearlyEqual(Grass->GetFloat(), Foliage.GrassDensityScale, 0.01f);
			}
			if (IConsoleVariable* DetailMode = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DetailMode")))
			{
				const FMobileDetailProfile& Detail = DetailProfiles[FMath::Clamp(Settings.DetailLevel, 0, int32(UE_ARRAY_COUNT(DetailProfiles)) - 1)];
				bDrifted |= (DetailMode->GetInt() != Detail.DetailMode);
			}
			if (IConsoleVariable* TLV = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TranslucentLightingVolume")))
			{
				bDrifted |= (TLV->GetInt() != (Settings.EffectsLevel == 0 ? 0 : 1));
			}
			static const TCHAR* ZeroEnforcedCVars[] = {
				TEXT("r.SSR.Quality"), TEXT("r.VolumetricFog"), TEXT("r.HZBOcclusion"), TEXT("r.SSGI.Enable")
			};
			for (const TCHAR* Name : ZeroEnforcedCVars)
			{
				if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
				{
					bDrifted |= (Var->GetInt() > 0);
				}
			}
			if (bDrifted)
			{
				EnforceSettings();
			}
		}
	}
	if (Now < NextPeriodicCheck) { return; }
	NextPeriodicCheck = Now + 1.0;
	ApplyRequestedFramePace();
	if (LastSeenGameGamma < 0.0f)
	{
		SyncBrightnessWithGameWorld(World, false);
	}
	ApplyBrightnessSettings(World);
	ClampStreamingPoolNow();
	RepairInvalidSavedFov(World);
	ApplyCameraAspectSettings();
	for (auto It = CameraOriginalConstrainAspect.CreateIterator(); It; ++It)
	{
		if (It.Key().ResolveObjectPtr() == nullptr) { It.RemoveCurrent(); }
	}
	for (auto It = ManagerOriginalConstrainAspect.CreateIterator(); It; ++It)
	{
		if (It.Key().ResolveObjectPtr() == nullptr) { It.RemoveCurrent(); }
	}
	for (auto It = InspectedMenuWidgets.CreateIterator(); It; ++It)
	{
		if (It->ResolveObjectPtr() == nullptr) { It.RemoveCurrent(); }
	}
	for (auto It = MenuBorderOriginalVisibility.CreateIterator(); It; ++It)
	{
		if (It.Key().ResolveObjectPtr() == nullptr) { It.RemoveCurrent(); }
	}
	for (auto It = LoggedViewExtTargets.CreateIterator(); It; ++It)
	{
		if (It->ResolveObjectPtr() == nullptr) { It.RemoveCurrent(); }
	}
	for (auto It = PortalTargets.CreateIterator(); It; ++It)
	{
		UTextureRenderTarget2D* Target = It.Value().Target.Get();
		if (!IsValid(Target))
		{
			It.RemoveCurrent();
			continue;
		}
		const AActor* OwnerActor = Target->GetTypedOuter<AActor>();
		if ((OwnerActor && (!IsValid(OwnerActor) || OwnerActor->IsActorBeingDestroyed())) ||
			Target->GetPathName().Contains(TEXT("DESTROYED_")))
		{
			It.RemoveCurrent();
		}
	}
#endif
}

void ShutdownMobileGraphicsBudget()
{
#if PLATFORM_ANDROID
	if (CreateFunction && OriginalCreate) { CreateFunction->SetNativeFunc(OriginalCreate); }
	if (ConsoleCommandFunction && OriginalConsoleCommand && ConsoleCommandFunction->GetNativeFunc() == &ConsoleCommandThunk)
	{
		ConsoleCommandFunction->SetNativeFunc(OriginalConsoleCommand);
	}
	ConsoleCommandFunction = nullptr;
	OriginalConsoleCommand = nullptr;
	PortalTargets.Empty();
	CameraOriginalConstrainAspect.Empty();
	ManagerOriginalConstrainAspect.Empty();
	InspectedMenuWidgets.Empty();
	CachedMenuBorderPanels.Empty();
	MenuBorderOriginalVisibility.Empty();
	LoggedViewExtTargets.Empty();
	AspectViewExtension.Reset();
	AppliedCutoutState = -1;
#endif
}

#if PLATFORM_ANDROID
extern "C" __attribute__((used, visibility("default"))) JNIEXPORT void JNICALL
Java_com_epicgames_ue4_GameActivity_nativeVotvOnCutoutLayoutChanged(JNIEnv*, jobject, jint Width, jint Height)
{
	AsyncTask(ENamedThreads::GameThread, [W = int32(Width), H = int32(Height)]()
	{
		if (W < 320 || H < 240 || !GEngine || !GEngine->GameViewport || !FSlateApplication::IsInitialized())
		{
			return;
		}
		FAndroidWindow::EventManagerUpdateWindowDimensions(W, H);
		const FPlatformRect Rect = FAndroidWindow::GetScreenRect();
		const int32 ScreenW = FMath::Max(8, Rect.Right - Rect.Left);
		const int32 ScreenH = FMath::Max(8, Rect.Bottom - Rect.Top);
		TSharedPtr<SViewport> ViewportWidget = GEngine->GameViewport->GetGameViewportWidget();
		TSharedPtr<SWindow> Window = ViewportWidget.IsValid()
			? FSlateApplication::Get().FindWidgetWindow(ViewportWidget.ToSharedRef())
			: nullptr;
		TSharedPtr<FGenericWindow> NativeWindow = Window.IsValid() ? Window->GetNativeWindow() : nullptr;
		if (NativeWindow.IsValid())
		{
			FSlateApplication::Get().OnSizeChanged(NativeWindow.ToSharedRef(), ScreenW, ScreenH, false);
			FSlateApplication::Get().OnResizingWindow(NativeWindow.ToSharedRef());
			FCoreDelegates::OnSafeFrameChangedEvent.Broadcast();
		#if UE_BUILD_SHIPPING
			__android_log_print(ANDROID_LOG_INFO, "VotVDisplay",
				"MOBILE_DISPLAY_CUTOUT_RESIZE: decor=%dx%d viewport=%dx%d", W, H, ScreenW, ScreenH);
		#else
			UE_LOG(LogTemp, Display, TEXT("MOBILE_DISPLAY_CUTOUT_RESIZE: decor=%dx%d viewport=%dx%d"), W, H, ScreenW, ScreenH);
		#endif
		}
	});
}
#endif

void InitializeMobileCookedMaterialQuality()
{
#if PLATFORM_ANDROID
	SetIntScalability(TEXT("r.MaterialQualityLevel"), 1);
#endif
}

int32 GetMobileGraphicsFramePace()
{
#if PLATFORM_ANDROID
	// Do not report the temporary 30 FPS menu/pause cap as the hardware frame pace in Settings UI.
	if (bMenuOrPauseCapActive)
	{
		const int32 Target = EffectiveTargetFPS();
		if (GIsRHIInitialized && FPlatformRHIFramePacer::IsEnabled())
		{
			if (FPlatformRHIFramePacer::SupportsFramePace(Target)) { return Target; }
			const int32 Fallbacks[] = {120, 90, 60, 45, 40, 30, 24, 20, 15, 10, 5, 1};
			for (int32 Pace : Fallbacks)
			{
				if (Pace <= Target && FPlatformRHIFramePacer::SupportsFramePace(Pace)) { return Pace; }
			}
		}
		return Target;
	}
	return AppliedFramePace;
#else
	return 0;
#endif
}

void ResetMobileGraphicsFramePace()
{
#if PLATFORM_ANDROID
	RequestedFramePace = 0;
#endif
}

bool IsMobileSettingsPanelVisible()
{
#if PLATFORM_ANDROID
	return bSettingsPanelOpen;
#else
	return false;
#endif
}

namespace VotVMobileLinks
{
void OpenExternalUrl(const TCHAR* Url)
{
	if (!Url || !*Url)
	{
		return;
	}
#if PLATFORM_ANDROID
	bool bLaunched = false;
	JNIEnv* Env = AndroidJavaEnv::GetJavaEnv(true);
	jobject Activity = AndroidJavaEnv::GetGameActivityThis();
	if (Env && Activity)
	{
		jclass ActivityClass = Env->GetObjectClass(Activity);
		if (ActivityClass)
		{
			jmethodID Method = Env->GetMethodID(ActivityClass, "votvOpenExternalUrl", "(Ljava/lang/String;)V");
			Env->DeleteLocalRef(ActivityClass);
			if (Method)
			{
				FTCHARToUTF8 Utf8Url(Url);
				jstring JUrl = Env->NewStringUTF(Utf8Url.Get());
				if (JUrl)
				{
					Env->CallVoidMethod(Activity, Method, JUrl);
					Env->DeleteLocalRef(JUrl);
					if (Env->ExceptionCheck())
					{
						Env->ExceptionClear();
					}
					else
					{
						bLaunched = true;
					}
				}
			}
		}
	}
	if (!bLaunched)
	{
		FPlatformProcess::LaunchURL(Url, nullptr, nullptr);
	}
#else
	FPlatformProcess::LaunchURL(Url, nullptr, nullptr);
#endif
}
}
