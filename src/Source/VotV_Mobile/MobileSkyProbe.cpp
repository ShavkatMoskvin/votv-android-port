#include "MobileSkyProbe.h"

#if PLATFORM_ANDROID && !UE_BUILD_SHIPPING
#include "Camera/PlayerCameraManager.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "StaticMeshResources.h"
#include "UObject/StrongObjectPtr.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

namespace
{
IConsoleVariable* Override = nullptr;
int32 PreviousValue = 0;
EConsoleVariableFlags PreviousPriority = ECVF_SetByConstructor;
double RestoreAt = 0.0;
TWeakObjectPtr<UWorld> ProbeWorld;
TWeakObjectPtr<UStaticMeshComponent> ClearNightMesh;
TWeakObjectPtr<UMaterialInstanceDynamic> ClearNightOverride;
TStrongObjectPtr<UMaterialInterface> ClearNightOriginal;
TWeakObjectPtr<UExponentialHeightFogComponent> ClearNightFog;
float OriginalFogMaxOpacity = 0.0f;
constexpr float ClearNightMaxOpacity = 0.02f;

bool IsSkyMaterial(const UMaterialInterface* Material)
{
	const UMaterial* Base = Material ? Material->GetMaterial() : nullptr;
	return Base && Base->GetPathName().Equals(TEXT("/Game/materials/basic/mat_newsky.mat_newsky"), ESearchCase::IgnoreCase);
}

void LogMaterialParameters(const UMaterialInterface& Material)
{
	const auto* MID = Cast<UMaterialInstanceDynamic>(&Material);
	if (!MID) { return; }
	UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_MID: material=%s parent=%s scalars=%d vectors=%d textures=%d"),
		*MID->GetPathName(), *GetPathNameSafe(MID->Parent), MID->ScalarParameterValues.Num(), MID->VectorParameterValues.Num(), MID->TextureParameterValues.Num());
	for (const FScalarParameterValue& P : MID->ScalarParameterValues)
	{
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_SCALAR: name=%s association=%d index=%d value=%.9g"),
			*P.ParameterInfo.Name.ToString(), int32(P.ParameterInfo.Association), P.ParameterInfo.Index, P.ParameterValue);
	}
	for (const FVectorParameterValue& P : MID->VectorParameterValues)
	{
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_VECTOR: name=%s association=%d index=%d value=%s"),
			*P.ParameterInfo.Name.ToString(), int32(P.ParameterInfo.Association), P.ParameterInfo.Index, *P.ParameterValue.ToString());
	}
	for (const FTextureParameterValue& P : MID->TextureParameterValues)
	{
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_TEXTURE: name=%s association=%d index=%d value=%s"),
			*P.ParameterInfo.Name.ToString(), int32(P.ParameterInfo.Association), P.ParameterInfo.Index, *GetPathNameSafe(P.ParameterValue));
	}
}

bool BeginClearNight(UWorld& World)
{
	static const FName MainMap(TEXT("Untitled_1"));
	static const FName SkyActor(TEXT("newwsky_2"));
	static const FName DayNightActor(TEXT("daynightCycle_2"));
	if (World.GetFName() != MainMap) { return false; }
	for (TActorIterator<AActor> It(&World); It; ++It)
	{
		if (It->GetFName() == DayNightActor)
		{
			ClearNightFog = It->FindComponentByClass<UExponentialHeightFogComponent>();
		}
		if (It->GetFName() != SkyActor) { continue; }
		TInlineComponentArray<UStaticMeshComponent*> Meshes(*It);
		for (UStaticMeshComponent* Mesh : Meshes)
		{
			if (!IsValid(Mesh) || !Mesh->IsRegistered()) { continue; }
			UMaterialInstanceDynamic* Original = Cast<UMaterialInstanceDynamic>(Mesh->GetMaterial(0));
			if (!IsSkyMaterial(Original) || !Original->Parent) { continue; }
			UMaterialInstanceDynamic* Diagnostic = UMaterialInstanceDynamic::Create(Original->Parent, Mesh);
			if (!Diagnostic) { continue; }
			Diagnostic->CopyParameterOverrides(Original);
			Diagnostic->SetScalarParameterValue(TEXT("sun_phase"), 0.98f);
			Diagnostic->SetScalarParameterValue(TEXT("rain"), 0.0f);
			Diagnostic->SetScalarParameterValue(TEXT("clouds_opac_offset"), -10.0f);
			ClearNightOriginal.Reset(Original);
			ClearNightOverride = Diagnostic;
			ClearNightMesh = Mesh;
			Mesh->SetMaterial(0, Diagnostic);
			break;
		}
	}
	if (!ClearNightOverride.IsValid()) { ClearNightFog.Reset(); return false; }
	if (UExponentialHeightFogComponent* Fog = ClearNightFog.Get())
	{
		OriginalFogMaxOpacity = Fog->FogMaxOpacity;
		Fog->SetFogMaxOpacity(FMath::Min(OriginalFogMaxOpacity, ClearNightMaxOpacity));
	}
	return true;
}


int32 ReadCVar(const TCHAR* Name)
{
	const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
	return Variable ? Variable->GetInt() : -1;
}

void LogSkyState(UWorld* World, const TCHAR* Mode)
{
	const APlayerController* PC = World->GetFirstPlayerController();
	const APlayerCameraManager* Camera = PC ? PC->PlayerCameraManager : nullptr;
	if (Camera)
	{
		const FMinimalViewInfo View = Camera->GetCameraCachePOV();
		const FPostProcessSettings& PP = View.PostProcessSettings;
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_VIEW: mode=%s location=%s rotation=%s fov=%g viewPPWeight=%g exposureBias=%g exposureMin=%g exposureMax=%g gamma=%s gain=%s"),
			Mode, *View.Location.ToString(), *View.Rotation.ToString(), View.FOV, View.PostProcessBlendWeight,
			PP.AutoExposureBias, PP.AutoExposureMinBrightness, PP.AutoExposureMaxBrightness,
			*PP.ColorGamma.ToString(), *PP.ColorGain.ToString());
		for (const FWeightedBlendable& Blendable : PP.WeightedBlendables.Array)
		{
			if (!IsValid(Blendable.Object) || Blendable.Weight <= 0.0f) { continue; }
			UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_CAMERA_BLENDABLE: material=%s weight=%g"),
				*Blendable.Object->GetPathName(), Blendable.Weight);
		}
	}
	for (TActorIterator<APostProcessVolume> It(World); It; ++It)
	{
		if (!It->bEnabled || It->BlendWeight <= 0.0f) { continue; }
		const FPostProcessSettings& PP = It->Settings;
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_PP: actor=%s unbound=%d priority=%g blend=%g exposureBias=%g exposureMin=%g exposureMax=%g"),
			*It->GetName(), int32(It->bUnbound), It->Priority, It->BlendWeight,
			PP.AutoExposureBias, PP.AutoExposureMinBrightness, PP.AutoExposureMaxBrightness);
	}
	int32 FogCount = 0;
	// daynightCycle owns a fog component without being an AExponentialHeightFog.
	for (TObjectIterator<UExponentialHeightFogComponent> It; It; ++It)
	{
		const UExponentialHeightFogComponent* Fog = *It;
		if (!IsValid(Fog) || !Fog->IsRegistered() || Fog->GetWorld() != World) { continue; }
		++FogCount;
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_FOG: component=%s visible=%d density=%g maxOpacity=%g volumetric=%d"),
			*Fog->GetPathName(), int32(Fog->IsVisible()), Fog->FogDensity, Fog->FogMaxOpacity, int32(Fog->bEnableVolumetricFog));
	}
	int32 SkyCount = 0;
	for (TObjectIterator<UStaticMeshComponent> It; It; ++It)
	{
		const UStaticMeshComponent* Mesh = *It;
		if (!IsValid(Mesh) || Mesh->GetWorld() != World || !Mesh->IsRegistered()) { continue; }
		const UMaterialInterface* Material = Mesh->GetMaterial(0);
		if (!IsSkyMaterial(Material)) { continue; }
		++SkyCount;
		float Phase = -1.0f, Rain = -1.0f, CloudOpacityOffset = 0.0f;
		const bool bPhase = Material->GetScalarParameterValue(FMaterialParameterInfo(FName(TEXT("sun_phase"))), Phase);
		const bool bRain = Material->GetScalarParameterValue(FMaterialParameterInfo(FName(TEXT("rain"))), Rain);
		const bool bCloudOffset = Material->GetScalarParameterValue(FMaterialParameterInfo(FName(TEXT("clouds_opac_offset"))), CloudOpacityOffset);
		const UStaticMesh* Asset = Mesh->GetStaticMesh();
		const FStaticMeshRenderData* RenderData = Asset ? Asset->GetRenderData() : nullptr;
		const uint32 UVCount = RenderData && RenderData->LODResources.Num() > 0
			? RenderData->LODResources[0].VertexBuffers.StaticMeshVertexBuffer.GetNumTexCoords() : 0;
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_BINDING: material=%s mesh=%s lod0UVs=%u boundsOrigin=%s boundsExtent=%s boundsRadius=%g visible=%d registered=1 phaseFound=%d phase=%g rainFound=%d rain=%g cloudOffsetFound=%d cloudOffset=%g"),
			*Material->GetPathName(), *GetPathNameSafe(Asset), UVCount, *Mesh->Bounds.Origin.ToString(), *Mesh->Bounds.BoxExtent.ToString(),
			Mesh->Bounds.SphereRadius, int32(Mesh->IsVisible() && !Mesh->bHiddenInGame && (!Mesh->GetOwner() || !Mesh->GetOwner()->IsHidden())),
			int32(bPhase), Phase, int32(bRain), Rain, int32(bCloudOffset), CloudOpacityOffset);
		if (FCString::Strcmp(Mode, TEXT("sample")) == 0 || FCString::Strcmp(Mode, TEXT("clearnight")) == 0) { LogMaterialParameters(*Material); }
	}

	const UTexture2D* Stars = FindObject<UTexture2D>(nullptr, TEXT("/Game/textures/ui/space2.space2"));
	UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_PROBE: mode=%s world=%s skyComponents=%d fogComponents=%d fog=%d exposure=%d starsTextureGPUReady=%d"),
		Mode, *World->GetPathName(), SkyCount, FogCount, ReadCVar(TEXT("r.Fog")),
		ReadCVar(TEXT("r.EyeAdaptationQuality")), int32(Stars && Stars->Resource));
}

void BeginSkyProbe(const TArray<FString>& Args, UWorld* World)
{
	if (!IsInGameThread() || !IsValid(World) || !World->IsGameWorld() || Args.Num() != 1) { return; }
	StopMobileSkyProbe();
	const FString& Mode = Args[0];
	if (Mode == TEXT("sample"))
	{
		LogSkyState(World, *Mode);
		return;
	}
	if (Mode == TEXT("clearnight"))
	{
		LogSkyState(World, TEXT("baseline"));
		if (BeginClearNight(*World))
		{
			ProbeWorld = World;
			RestoreAt = FPlatformTime::Seconds() + 10.0;
			LogSkyState(World, *Mode);
		}
		else { UE_LOG(LogTemp, Warning, TEXT("MOBILE_SKY_CLEARNIGHT_UNAVAILABLE: expected sky MID on Untitled_1")); }
		return;
	}
	const TCHAR* Name = Mode == TEXT("fog") ? TEXT("r.Fog") :
		Mode == TEXT("exposure") ? TEXT("r.EyeAdaptationQuality") :
		Mode == TEXT("postprocess") ? TEXT("ShowFlag.PostProcessing") : nullptr;
	if (!Name) { return; }
	IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
	if (!Variable || (Variable->GetFlags() & ECVF_ReadOnly)) { return; }
	LogSkyState(World, TEXT("baseline"));
	PreviousValue = Variable->GetInt();
	PreviousPriority = EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask);
	Override = Variable;
	ProbeWorld = World;
	RestoreAt = FPlatformTime::Seconds() + 10.0;
	Variable->Set(0, ECVF_SetByConsole);
	LogSkyState(World, *Mode);
}

FAutoConsoleCommandWithWorldAndArgs SkyProbeCommand(
	TEXT("votv.MobileSkyProbe"),
	TEXT("sample: log meshes and MID parameters. fog/exposure/postprocess/clearnight: temporary 10-second probes."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateStatic(&BeginSkyProbe));
}
#endif

void StopMobileSkyProbe()
{
#if PLATFORM_ANDROID && !UE_BUILD_SHIPPING
	if (ClearNightOriginal.IsValid())
	{
		if (UStaticMeshComponent* Mesh = ClearNightMesh.Get())
		{
			if (ClearNightOverride.IsValid() && Mesh->GetMaterial(0) == ClearNightOverride.Get())
			{
				Mesh->SetMaterial(0, ClearNightOriginal.Get());
			}
		}
		if (UExponentialHeightFogComponent* Fog = ClearNightFog.Get())
		{
			if (FMath::IsNearlyEqual(Fog->FogMaxOpacity, FMath::Min(OriginalFogMaxOpacity, ClearNightMaxOpacity)))
			{
				Fog->SetFogMaxOpacity(OriginalFogMaxOpacity);
			}
		}
		ClearNightMesh.Reset();
		ClearNightOverride.Reset();
		ClearNightOriginal.Reset();
		ClearNightFog.Reset();
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_CLEARNIGHT_END"));
	}
	if (Override)
	{
		if (Override->GetInt() == 0 && (Override->GetFlags() & ECVF_SetByMask) == ECVF_SetByConsole)
		{
			Override->ClearFlags(ECVF_SetByMask);
			Override->Set(PreviousValue, PreviousPriority);
		}
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SKY_PROBE_END: previousValue=%d currentValue=%d"), PreviousValue, Override->GetInt());
		Override = nullptr;
	}

	ProbeWorld.Reset();
#endif
}

void TickMobileSkyProbe(UWorld* World)
{
#if PLATFORM_ANDROID && !UE_BUILD_SHIPPING
	if ((Override || ClearNightOriginal.IsValid()) && (!ProbeWorld.IsValid() || ProbeWorld.Get() != World || FPlatformTime::Seconds() >= RestoreAt))
	{
		StopMobileSkyProbe();
	}
#endif
}
