#include "MobileTouchInput.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/LightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/MeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/Image.h"
#include "Components/Border.h"
#include "Blueprint/UserWidget.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshResources.h"
#include "Engine/Texture.h"
#include "Engine/TextureCube.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/Pawn.h"
#include "HAL/IConsoleManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace
{
FString EventFieldSummary(const FProperty* Property, const void* Address, int32 Depth = 0)
{
    if (const FBoolProperty* Bool = CastField<FBoolProperty>(Property)) { return Bool->GetPropertyValue(Address) ? TEXT("true") : TEXT("false"); }
    if (const FNumericProperty* Number = CastField<FNumericProperty>(Property))
    {
        return Number->IsFloatingPoint() ? FString::SanitizeFloat(Number->GetFloatingPointPropertyValue(Address))
            : FString::Printf(TEXT("%lld"), Number->GetSignedIntPropertyValue(Address));
    }
    if (const FNameProperty* Name = CastField<FNameProperty>(Property)) { return Name->GetPropertyValue(Address).ToString(); }
    if (const FStrProperty* String = CastField<FStrProperty>(Property)) { return String->GetPropertyValue(Address).Left(160); }
    if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Property)) { return GetPathNameSafe(Object->GetObjectPropertyValue(Address)); }
    if (const FArrayProperty* Array = CastField<FArrayProperty>(Property))
    {
        FScriptArrayHelper Values(Array, Address);
        FString Out = FString::Printf(TEXT("arrayCount:%d"), Values.Num());
        if (Depth == 0)
        {
            for (int32 Index = 0; Index < FMath::Min(Values.Num(), 12); ++Index)
            {
                Out += TEXT(" | ") + EventFieldSummary(Array->Inner, Values.GetRawPtr(Index), 1);
            }
        }
        return Out;
    }
    if (const FMapProperty* Map = CastField<FMapProperty>(Property)) { return FString::Printf(TEXT("mapCount:%d"), FScriptMapHelper(Map, Address).Num()); }
    if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
    {
        if (Struct->Struct == TBaseStructure<FDateTime>::Get()) { return static_cast<const FDateTime*>(Address)->ToIso8601(); }
        return Struct->Struct->GetPathName();
    }
    return Property->GetClass()->GetName();
}
}

// One snapshot per loaded map in this Development probe. This observes live
// bindings and lighting without changing the scene or restarting for each asset.
void FMobileTouchInput::RefreshSceneAudit(float DeltaTime)
{
	static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics"));
	if (!bEnabled) { return; }
	APlayerController* PC = Controller.Get();
	UWorld* World = IsValid(PC) ? PC->GetWorld() : nullptr;
	if (World != LastAuditWorld.Get())
	{
		LastAuditWorld = World; SceneAuditDelay = 4.0f; bSceneAuditLogged = false;
	}
	// Observe large live UI brushes twice per map. Never replace an unidentified
	// brush merely because a screenshot resembles one of the source candidates.
	static TWeakObjectPtr<UWorld> LastUIWorld;
	static int32 UIAudits = 0;
	static float NextUIAudit = 15.0f;
	if (LastUIWorld.Get() != World)
	{
		LastUIWorld = World; UIAudits = 0; NextUIAudit = 15.0f;
	}
	// Watch only the actual HUD frame widgets as their geometry changes. Actor
	// screen widgets previously consumed the generic readback limit first.
	static double NextFrameProbe = 0;
	static TMap<TWeakObjectPtr<UImage>, FString> FrameSignatures;
	if (World && FPlatformTime::Seconds() >= NextFrameProbe)
	{
		NextFrameProbe = FPlatformTime::Seconds() + 2.0;
		for (auto It = FrameSignatures.CreateIterator(); It; ++It) { if (!It.Key().IsValid()) { It.RemoveCurrent(); } }
		for (const TWeakObjectPtr<UUserWidget>& WeakRoot : HudRoots)
		{
			UUserWidget* Root = WeakRoot.Get();
			if (!IsValid(Root) || !Root->IsInViewport()) { continue; }
			for (const FName Name : {FName(TEXT("img_hovertext")), FName(TEXT("Image_3")), FName(TEXT("Image_44"))})
			{
				UImage* Image = Cast<UImage>(Root->GetWidgetFromName(Name));
				if (!Image) { continue; }
				const FSlateBrush& Brush = Image->Brush;
				const FString Signature = FString::Printf(TEXT("size=%s position=%s resource=%s drawAs=%d imageSize=%s tint=%s opacity=%g visibility=%d"),
					*Image->GetCachedGeometry().GetLocalSize().ToString(), *Image->GetCachedGeometry().GetAbsolutePosition().ToString(),
					*GetPathNameSafe(Brush.GetResourceObject()), int32(Brush.DrawAs), *Brush.ImageSize.ToString(),
					*Brush.TintColor.GetSpecifiedColor().ToString(), Image->GetRenderOpacity(), int32(Image->GetVisibility()));
				FString& Previous = FrameSignatures.FindOrAdd(Image);
				if (Signature == Previous) { continue; }
				Previous = Signature;
				UE_LOG(LogTemp, Display, TEXT("SCENE_HUD_FRAME: widget=%s %s"), *Image->GetPathName(), *Signature);
				if (UMaterialInterface* Material = Cast<UMaterialInterface>(Brush.GetResourceObject()))
				{
					for (const FName Parameter : {FName(TEXT("width")), FName(TEXT("corners")), FName(TEXT("inner"))})
					{
						float Value = 0;
						if (Material->GetScalarParameterValue(FMaterialParameterInfo(Parameter), Value))
						{
							UE_LOG(LogTemp, Display, TEXT("SCENE_HUD_FRAME_PARAMETER: widget=%s parameter=%s value=%g"), *Image->GetName(), *Parameter.ToString(), Value);
						}
					}
				}
			}
		}
	}
	if (World && UIAudits < 2 && World->GetTimeSeconds() >= NextUIAudit)
	{
		++UIAudits; NextUIAudit += 60.0f;
		int32 Logged = 0;
		for (TObjectIterator<UWidget> It; It && Logged < 64; ++It)
		{
			UWidget* Widget = *It;
			if (!IsValid(Widget) || Widget->IsTemplate() || Widget->GetWorld() != World || !Widget->IsVisible()) { continue; }
			const UUserWidget* Owner = Widget->GetTypedOuter<UUserWidget>();
			if (!Owner || !Owner->IsInViewport()) { continue; }
			const FSlateBrush* Brush = nullptr;
			FLinearColor Tint = FLinearColor::White;
			if (UImage* Image = Cast<UImage>(Widget)) { Brush = &Image->Brush; Tint = Image->ColorAndOpacity; }
			else if (UBorder* Border = Cast<UBorder>(Widget)) { Brush = &Border->Background; Tint = Border->BrushColor; }
			if (!Brush) { continue; }
			const FVector2D Size = Widget->GetCachedGeometry().GetLocalSize();
			const FString Name = Widget->GetName();
			if ((Size.X < 100 || Size.Y < 100) && Name != TEXT("img_hovertext") && Name != TEXT("Image_3") && Name != TEXT("Image_44")) { continue; }
			++Logged;
			UE_LOG(LogTemp, Display, TEXT("SCENE_UI_BRUSH: widget=%s size=%s position=%s resource=%s drawAs=%d brushTint=%s widgetTint=%s opacity=%g margin=%g,%g,%g,%g"),
				*Widget->GetPathName(), *Size.ToString(), *Widget->GetCachedGeometry().GetAbsolutePosition().ToString(),
				*GetPathNameSafe(Brush->GetResourceObject()), int32(Brush->DrawAs), *Brush->TintColor.GetSpecifiedColor().ToString(),
				*Tint.ToString(), Widget->GetRenderOpacity(), Brush->Margin.Left, Brush->Margin.Top, Brush->Margin.Right, Brush->Margin.Bottom);
		}
	}
	if (!World || bSceneAuditLogged) { return; }
	SceneAuditDelay -= DeltaTime;
	if (SceneAuditDelay > 0) { return; }
	bSceneAuditLogged = true;
	UE_LOG(LogTemp, Display, TEXT("SCENE_AUDIT_BEGIN: world=%s"), *World->GetPathName());
	for (TObjectIterator<AActor> It; It; ++It)
	{
		AActor* Actor = *It;
		if (!IsValid(Actor) || Actor->IsTemplate() || Actor->GetWorld() != World) { continue; }
		const FString ClassPath = Actor->GetClass()->GetPathName();
		const bool bGamemode = ClassPath.StartsWith(TEXT("/Game/main/mainGamemode."));
		const bool bEventer = ClassPath.StartsWith(TEXT("/Game/objects/triggers/trigger_eventer."));
		if (!bGamemode && !bEventer) { continue; }
		for (TFieldIterator<FProperty> Field(Actor->GetClass(), EFieldIteratorFlags::ExcludeSuper); Field; ++Field)
		{
			FProperty* Property = *Field;
			const FString Name = Property->GetName();
			if (!Name.Contains(TEXT("event"), ESearchCase::IgnoreCase) && !Name.Contains(TEXT("day"), ESearchCase::IgnoreCase)
				&& Name != TEXT("time") && Name != TEXT("disableEventTrack")) { continue; }
			void* Address = Property->ContainerPtrToValuePtr<void>(Actor);
			FString Value;
			if (const FBoolProperty* Bool = CastField<FBoolProperty>(Property)) { Value = Bool->GetPropertyValue(Address) ? TEXT("true") : TEXT("false"); }
			else if (const FNumericProperty* Number = CastField<FNumericProperty>(Property))
			{
				Value = Number->IsFloatingPoint() ? FString::SanitizeFloat(Number->GetFloatingPointPropertyValue(Address))
					: FString::Printf(TEXT("%lld"), Number->GetSignedIntPropertyValue(Address));
			}
			else if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Property)) { Value = GetPathNameSafe(Object->GetObjectPropertyValue(Address)); }
			else if (CastField<FArrayProperty>(Property)) { Value = EventFieldSummary(Property, Address); }
			else if (const FMapProperty* Map = CastField<FMapProperty>(Property)) { Value = FString::Printf(TEXT("mapCount:%d"), FScriptMapHelper(Map, Address).Num()); }
			else if (const FStructProperty* Struct = CastField<FStructProperty>(Property))
			{
				if (Struct->Struct == TBaseStructure<FDateTime>::Get()) { Value = static_cast<FDateTime*>(Address)->ToIso8601(); }
				else { Value = Struct->Struct->GetPathName(); }
			}
			else { continue; }
			UE_LOG(LogTemp, Display, TEXT("SCENE_EVENT_STATE: actor=%s name=%s value=%s"), *Actor->GetPathName(), *Name, *Value);
		}
        if (bGamemode)
        {
            const FObjectPropertyBase* SaveField = FindFProperty<FObjectPropertyBase>(Actor->GetClass(), TEXT("saveSlot"));
            UObject* Save = SaveField ? SaveField->GetObjectPropertyValue_InContainer(Actor) : nullptr;
            if (!IsValid(Save)) { continue; }
            for (const FName Name : {FName(TEXT("day")), FName(TEXT("passEvents")), FName(TEXT("allEvents")),
                    FName(TEXT("savedtime")), FName(TEXT("lastDate"))})
            {
                const FProperty* Property = Save->GetClass()->FindPropertyByName(Name);
                if (!Property) { continue; }
                const FString Value = EventFieldSummary(Property, Property->ContainerPtrToValuePtr<void>(Save));
                UE_LOG(LogTemp, Display, TEXT("SCENE_EVENT_SAVE_STATE: save=%s name=%s value=%s"),
                    *Save->GetPathName(), *Name.ToString(), *Value);
            }
        }
	}
	for (TObjectIterator<AActor> It; It; ++It)
	{
		AActor* Actor = *It;
		if (!IsValid(Actor) || Actor->IsTemplate() || Actor->GetWorld() != World) { continue; }
		const FString ClassPath = Actor->GetClass()->GetPathName();
		if (!ClassPath.StartsWith(TEXT("/Game/objects/newsky."), ESearchCase::IgnoreCase) &&
			!ClassPath.StartsWith(TEXT("/Game/objects/misc/daynightCycle."), ESearchCase::IgnoreCase)) { continue; }
		for (const FName Name : {FName(TEXT("skyHidden")), FName(TEXT("sunHidden")), FName(TEXT("enableMoonlight")),
			FName(TEXT("enableSunlight")), FName(TEXT("phase_nsin")), FName(TEXT("phase_normsin")), FName(TEXT("timeZ")),
			FName(TEXT("daylightCycleObject"))})
		{
			FProperty* Property = Actor->GetClass()->FindPropertyByName(Name);
			if (const FBoolProperty* Bool = CastField<FBoolProperty>(Property))
			{
				UE_LOG(LogTemp, Display, TEXT("SCENE_ENV_FIELD: actor=%s name=%s bool=%d"),
					*Actor->GetPathName(), *Name.ToString(), Bool->GetPropertyValue_InContainer(Actor));
			}
			else if (const FFloatProperty* Float = CastField<FFloatProperty>(Property))
			{
				UE_LOG(LogTemp, Display, TEXT("SCENE_ENV_FIELD: actor=%s name=%s value=%g"),
					*Actor->GetPathName(), *Name.ToString(), Float->GetPropertyValue_InContainer(Actor));
			}
			else if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Property))
			{
				UE_LOG(LogTemp, Display, TEXT("SCENE_ENV_FIELD: actor=%s name=%s object=%s"),
					*Actor->GetPathName(), *Name.ToString(), *GetPathNameSafe(Object->GetObjectPropertyValue_InContainer(Actor)));
			}
		}
	}
	if (IsValid(PC->PlayerCameraManager))
	{
		APlayerCameraManager* Camera = PC->PlayerCameraManager;
		const FVector Location = Camera->GetCameraLocation();
		const FRotator Rotation = Camera->GetCameraRotation();
		IConsoleVariable* Percentage = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ScreenPercentage"));
		UE_LOG(LogTemp, Display, TEXT("SCENE_MAIN_VIEW: target=%s camera=%s rotation=%s fov=%g pawnLocation=%s scenePercent=%g"),
			*GetPathNameSafe(PC->GetViewTarget()), *Location.ToString(), *Rotation.ToString(), Camera->GetFOVAngle(),
			*(PC->GetPawn() ? PC->GetPawn()->GetActorLocation().ToString() : FString(TEXT("none"))), Percentage ? Percentage->GetFloat() : -1.0f);
		FCollisionQueryParams Query;
		Query.AddIgnoredActor(PC->GetPawn());
		FHitResult Hit;
		const bool Blocked = World->LineTraceSingleByChannel(Hit, Location, Location + Rotation.Vector() * 500, ECC_Visibility, Query);
		UE_LOG(LogTemp, Display, TEXT("SCENE_MAIN_VIEW_TRACE: blocked=%d penetrating=%d distance=%g actor=%s component=%s"),
			Blocked, Hit.bStartPenetrating, Hit.Distance, *GetPathNameSafe(Hit.GetActor()), *GetPathNameSafe(Hit.GetComponent()));
		for (const FWeightedBlendable& Blendable : Camera->GetCameraCachePOV().PostProcessSettings.WeightedBlendables.Array)
		{
			UE_LOG(LogTemp, Display, TEXT("SCENE_MAIN_VIEW_EFFECT: object=%s weight=%g"), *GetPathNameSafe(Blendable.Object), Blendable.Weight);
		}
	}
	for (TObjectIterator<ULightComponentBase> It; It; ++It)
	{
		ULightComponentBase* Light = *It;
		if (!IsValid(Light) || Light->GetWorld() != World || Light->IsTemplate()) { continue; }
		UE_LOG(LogTemp, Display, TEXT("SCENE_LIGHT: object=%s class=%s intensity=%g color=%s visible=%d affectsWorld=%d"),
			*Light->GetPathName(), *Light->GetClass()->GetName(), Light->Intensity, *Light->LightColor.ToString(), Light->IsVisible(), Light->bAffectsWorld);
		if (ULightComponent* Direct = Cast<ULightComponent>(Light))
		{
			UE_LOG(LogTemp, Display, TEXT("SCENE_LIGHT_FUNCTION: object=%s material=%s temperature=%g useTemperature=%d"),
				*Light->GetPathName(), *GetPathNameSafe(Direct->LightFunctionMaterial), Direct->Temperature, Direct->bUseTemperature);
		}
		if (USkyLightComponent* Sky = Cast<USkyLightComponent>(Light))
		{
			UE_LOG(LogTemp, Display, TEXT("SCENE_SKYLIGHT: object=%s sourceType=%d cubemap=%s"),
				*Sky->GetPathName(), int32(Sky->SourceType), *GetPathNameSafe(Sky->Cubemap));
		}
	}
	for (TObjectIterator<APostProcessVolume> It; It; ++It)
	{
		APostProcessVolume* Volume = *It;
		if (!IsValid(Volume) || Volume->GetWorld() != World || Volume->IsTemplate()) { continue; }
		UE_LOG(LogTemp, Display, TEXT("SCENE_POSTPROCESS: object=%s enabled=%d weight=%g tint=%s gain=%s gamma=%s"),
			*Volume->GetPathName(), Volume->bEnabled, Volume->BlendWeight,
			*Volume->Settings.SceneColorTint.ToString(), *Volume->Settings.ColorGain.ToString(), *Volume->Settings.ColorGamma.ToString());
	}
	TSet<FString> LoggedMeshSlots;
	TSet<UMaterialInterface*> Materials;
	for (TObjectIterator<UMeshComponent> It; It; ++It)
	{
		UMeshComponent* Mesh = *It;
		if (!IsValid(Mesh) || Mesh->GetWorld() != World || Mesh->IsTemplate()) { continue; }
		UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Mesh);
		const FString MeshPath = Static ? GetPathNameSafe(Static->GetStaticMesh()) : Mesh->GetClass()->GetPathName();
		if (Static && MeshPath.Equals(TEXT("/Game/meshes/misc/EditorSkySphere_2.EditorSkySphere_2"), ESearchCase::IgnoreCase))
		{
			const UStaticMesh* SkyMesh = Static->GetStaticMesh();
			const FStaticMeshRenderData* Data = SkyMesh ? SkyMesh->GetRenderData() : nullptr;
			const int32 UVChannels = Data && Data->LODResources.Num() > 0 ? Data->LODResources[0].GetNumTexCoords() : -1;
			UE_LOG(LogTemp, Display, TEXT("SCENE_SKY_MESH: component=%s lod0UVChannels=%d"), *Static->GetPathName(), UVChannels);
		}
		if (Static && MeshPath.Equals(TEXT("/Engine/BasicShapes/Sphere.Sphere"), ESearchCase::IgnoreCase))
		{
			UE_LOG(LogTemp, Display, TEXT("SCENE_SOURCE_SPHERE: owner=%s component=%s visible=%d hidden=%d actorHidden=%d material=%s location=%s"),
				*GetPathNameSafe(Static->GetOwner()), *Static->GetPathName(), Static->IsVisible(),
				Static->bHiddenInGame, Static->GetOwner() ? Static->GetOwner()->IsHidden() : false,
				*GetPathNameSafe(Static->GetMaterial(0)), *Static->GetComponentLocation().ToString());
		}
		for (int32 Index = 0; Index < Mesh->GetNumMaterials(); ++Index)
		{
			UMaterialInterface* Material = Mesh->GetMaterial(Index);
			if (!IsValid(Material)) { continue; }
			Materials.Add(Material);
			const FString Signature = MeshPath + TEXT("|") + FString::FromInt(Index) + TEXT("|") + Material->GetPathName();
			if (LoggedMeshSlots.Contains(Signature)) { continue; }
			LoggedMeshSlots.Add(Signature);
			UE_LOG(LogTemp, Display, TEXT("SCENE_MESH_SLOT: mesh=%s slot=%d material=%s owner=%s"),
				*MeshPath, Index, *Material->GetPathName(), *GetPathNameSafe(Mesh->GetOwner()));
		}
	}
	for (UMaterialInterface* Material : Materials)
	{
		UMaterialInstance* Instance = Cast<UMaterialInstance>(Material);
		UE_LOG(LogTemp, Display, TEXT("SCENE_MATERIAL: object=%s parent=%s"), *Material->GetPathName(), *GetPathNameSafe(Instance ? Instance->Parent : nullptr));
		const UMaterial* Base = Material->GetMaterial();
		if (IsValid(Base) && Base->GetPathName().Equals(TEXT("/Game/materials/basic/mat_newsky.mat_newsky"), ESearchCase::IgnoreCase))
		{
			for (const FName Name : {FName(TEXT("sun_phase")), FName(TEXT("rain"))})
			{
				float Value = 0.0f;
				const bool bFound = Material->GetScalarParameterValue(FMaterialParameterInfo(Name), Value);
				UE_LOG(LogTemp, Display, TEXT("SCENE_SKY_PARAMETER: world=%s material=%s name=%s found=%d value=%g"),
					*World->GetPathName(), *Material->GetPathName(), *Name.ToString(), bFound, Value);
			}
		}
		TArray<FMaterialParameterInfo> Infos; TArray<FGuid> Ids;
		Material->GetAllTextureParameterInfo(Infos, Ids);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			UTexture* Texture = nullptr;
			if (Material->GetTextureParameterValue(Info, Texture))
			{
				UE_LOG(LogTemp, Display, TEXT("SCENE_TEXTURE_PARAMETER: material=%s name=%s texture=%s resource=%d"),
					*Material->GetPathName(), *Info.Name.ToString(), *GetPathNameSafe(Texture), Texture && Texture->Resource != nullptr);
			}
		}
		Infos.Reset(); Ids.Reset(); Material->GetAllVectorParameterInfo(Infos, Ids);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			FLinearColor Color;
			if (Material->GetVectorParameterValue(Info, Color))
			{
				UE_LOG(LogTemp, Display, TEXT("SCENE_VECTOR_PARAMETER: material=%s name=%s value=%s"), *Material->GetPathName(), *Info.Name.ToString(), *Color.ToString());
			}
		}
		Infos.Reset(); Ids.Reset(); Material->GetAllScalarParameterInfo(Infos, Ids);
		for (const FMaterialParameterInfo& Info : Infos)
		{
			const FString Name = Info.Name.ToString();
			if (!Name.Contains(TEXT("emis"), ESearchCase::IgnoreCase) && !Name.Contains(TEXT("glow"), ESearchCase::IgnoreCase)) { continue; }
			float Value = 0;
			if (Material->GetScalarParameterValue(Info, Value))
			{
				UE_LOG(LogTemp, Display, TEXT("SCENE_EMISSIVE_PARAMETER: material=%s name=%s value=%g"), *Material->GetPathName(), *Name, Value);
			}
		}
	}
	UE_LOG(LogTemp, Display, TEXT("SCENE_AUDIT_END: world=%s uniqueMeshSlots=%d materials=%d"), *World->GetPathName(), LoggedMeshSlots.Num(), Materials.Num());
}
