#include "MobileWorldBudget.h"
#include "CoreMinimal.h"

#if PLATFORM_ANDROID
#include "MobileRenderCandidates.h"
#include "MobileGraphicsBudget.h"

#include "Blueprint/UserWidget.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/BoxComponent.h"
#include "Components/LineBatchComponent.h"
#include "Components/LocalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "NavMesh/RecastNavMesh.h"
#include "NavModifierComponent.h"
#include "NavigationSystem.h"
#include "RenderCore.h"
#include "RHI.h"
#include "ShowFlags.h"
#include "UObject/UnrealType.h"
#include "Widgets/SWidget.h"
#include <android/log.h>

namespace
{
constexpr float CrowbarInteractionBuffer = 450.0f;
constexpr float WidgetInteractionBuffer = 450.0f;
constexpr float DistantWidgetRedrawSeconds = 0.15f;
constexpr EVisibilityBasedAnimTickOption IdlePose = EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;

TAutoConsoleVariable<int32> CrowbarBudget(TEXT("votv.MobileCrowbarBudget"), 1,
	TEXT("1 limits pose ticks for distant, idle crowbar meshes on Untitled_1. 0 restores the original pose setting."));
TAutoConsoleVariable<int32> WidgetBudget(TEXT("votv.MobileWidgetBudget"), 1,
	TEXT("1 disables offscreen drawing and throttles distant world widget redraws on Untitled_1. 0 restores original settings."));
TAutoConsoleVariable<int32> NavJobsBudget(TEXT("votv.MobileNavJobs"), 2,
	TEXT("Positive values override the Recast tile job limit on Untitled_1. 0 restores each NavMesh's limit."));

TAutoConsoleVariable<int32> StaticNavAndTurbineBudget(TEXT("votv.MobileStaticNavAndTurbineBudget"), 1,
	TEXT("Disable navigation on turbine ladders and the object renderer, and overlaps on distant turbine ladders. 0 restores the originals."));
constexpr float TurbineInteractionDistance = 2500.0f;
TAutoConsoleVariable<int32> AnimOverlapBudget(TEXT("votv.MobileAnimOverlapBudget"), 1,
	TEXT("1 disables bUpdateOverlapsOnAnimationFinalize on non-simulating player visual skeletal meshes and crowbars. 0 restores them."));
TAutoConsoleVariable<int32> SuppressDevDrawDebug(TEXT("votv.MobileSuppressDevDrawDebug"), 1,
	TEXT("1 suppresses Development-build ULineBatchComponent debug lines/points (compiled out in PC Shipping) to prevent FrameTemp OOM and FBatchedElements::Draw stalls. 0 restores them."));
TAutoConsoleVariable<int32> SceneCaptureBudget(TEXT("votv.MobileSceneCaptureBudget"), 1,
	TEXT("1 strips expensive SM5 ShowFlags and staggers bCaptureEveryFrame captures on Untitled_1 for presets <= 1. 0 restores originals."));
TAutoConsoleVariable<int32> LocalLightBudget(TEXT("votv.MobileLocalLightBudget"), 1,
	TEXT("1 sets distance culling on non-pawn local lights that have infinite MaxDrawDistance for presets <= 1. 0 restores originals."));
TAutoConsoleVariable<int32> SkeletalAnimBudget(TEXT("votv.MobileSkeletalAnimBudget"), 1,
	TEXT("1 sets OnlyTickPoseWhenRendered and URO on distant non-simulating skeletal meshes for presets <= 1 or Custom. 0 restores originals."));
TAutoConsoleVariable<int32> PassiveTickBudget(TEXT("votv.MobilePassiveTickBudget"), 1,
	TEXT("1 throttles ActorTickInterval for distant passive background actors on DetailLevel 0. 0 restores originals."));

struct FWidgetSettings
{
	TWeakObjectPtr<UUserWidget> Widget;
	bool bTickWhenOffscreen = true;
	bool bChangedTickMode = false;
	float OriginalRedrawTime = 0.0f;
};

struct FSceneCaptureOriginal
{
	bool bCaptureEveryFrame = false;
	bool bCaptureOnMovement = false;
	float LODDistanceFactor = 1.0f;
	FEngineShowFlags ShowFlags{ESFIM_Game};
	double NextCaptureTime = 0.0;
	int32 LastEffectsLevel = -1;
	int32 LastShadowLevel = -1;
	int32 LastDetailLevel = -1;
	bool bThrottled = false;
	bool bKerfurFace = false;
	bool bInitialCaptureDone = false;
};

struct FLocalLightOriginal
{
	float MaxDrawDistance = 0.0f;
	float MaxDistanceFadeRange = 0.0f;
	int32 LastPreset = -1;
};

struct FSkeletalAnimOriginal
{
	EVisibilityBasedAnimTickOption TickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	uint8 bEnableURO = 0;
};

struct FBudgetChanges
{
	int32 Applied = 0;
	int32 Restored = 0;
};

TWeakObjectPtr<UWorld> BudgetWorld;
TMap<TWeakObjectPtr<USkeletalMeshComponent>, EVisibilityBasedAnimTickOption> IdleCrowbars;
TMap<TWeakObjectPtr<USkeletalMeshComponent>, uint8> SuppressedAnimOverlaps;
TMap<TWeakObjectPtr<UWidgetComponent>, FWidgetSettings> ConfiguredWidgets;
TMap<TWeakObjectPtr<ARecastNavMesh>, int32> ConfiguredNavMeshes;
TMap<TWeakObjectPtr<USceneCaptureComponent2D>, FSceneCaptureOriginal> ConfiguredCaptures;
TMap<TWeakObjectPtr<ULocalLightComponent>, FLocalLightOriginal> ConfiguredLocalLights;
TMap<TWeakObjectPtr<USkeletalMeshComponent>, FSkeletalAnimOriginal> ConfiguredSkeletalMeshes;
TMap<TWeakObjectPtr<AActor>, float> ConfiguredPassiveTicks;
TArray<TWeakObjectPtr<AActor>> CachedPassiveActors;
TSet<TWeakObjectPtr<UActorComponent>> SuppressedNavComponents;
TSet<TWeakObjectPtr<UPrimitiveComponent>> SuppressedLadderOverlaps;
TSet<TWeakObjectPtr<ULineBatchComponent>> SuppressedLineBatchers;
int32 ActiveStaticNavAndTurbineBudget = 0;
int32 ActiveAnimOverlapBudget = 0;
int32 ActiveCrowbarBudget = 0;
int32 ActiveWidgetBudget = 0;
int32 ActiveNavJobs = 0;
int32 ActiveSuppressDevDrawDebug = 0;
int32 ActiveSceneCaptureBudget = 0;
int32 ActiveLocalLightBudget = 0;
int32 ActiveSkeletalAnimBudget = 0;
int32 ActivePassiveTickBudget = 0;
int64 SuppressedDebugLinesTotal = 0;
int64 SuppressedDebugPointsTotal = 0;
int64 SuppressedDebugMeshesTotal = 0;
double NextBudgetCheck = 0.0;
double NextDebugSuppressLog = 0.0;
double NextPassiveUpdate = 0.0;
double NextPassiveDiscovery = 0.0;
bool bPassiveDiscoveredOnce = false;
size_t CapturePumpCursor = 0;

uint64 PerfLastFrame = MAX_uint64;
double PerfWinStart = 0.0;
double PerfPrevFrameSec = 0.0;
int32 PerfFrames = 0;
double PerfSumFrameMs = 0.0;
double PerfMaxFrameMs = 0.0;
double PerfSumGtMs = 0.0;
double PerfSumRtMs = 0.0;
double PerfSumRhiMs = 0.0;
double PerfSumGpuMs = 0.0;
bool bPerfOneShotAuditDone = false;
bool bPerfFileResetDone = false;

bool IsMainWorld(const UWorld* World)
{
	static const FName MainMap(TEXT("Untitled_1"));
	return IsValid(World) && World->IsGameWorld() && World->GetFName() == MainMap;
}

void LogBudget(const TCHAR* Name, int32 Previous, int32 Value, FBudgetChanges Changes, int32 Active)
{
	if (Previous == Value && !Changes.Applied && !Changes.Restored) { return; }
	UE_LOG(LogTemp, Display, TEXT("MOBILE_WORLD_BUDGET: cvar=%s previous=%d value=%d applied=%d restored=%d active=%d"),
		Name, Previous, Value, Changes.Applied, Changes.Restored, Active);
}

template<typename T, typename Settings, typename Restore>
FBudgetChanges RestoreBudget(TMap<TWeakObjectPtr<T>, Settings>& Applied, Restore RestoreOne)
{
	FBudgetChanges Changes;
	for (const auto& Entry : Applied)
	{
		if (T* Object = Entry.Key.Get()) { Changes.Restored += RestoreOne(*Object, Entry.Value); }
	}
	Applied.Reset();
	return Changes;
}

bool RestoreCrowbar(USkeletalMeshComponent& Mesh, EVisibilityBasedAnimTickOption Original)
{
	if (Mesh.VisibilityBasedAnimTickOption != IdlePose) { return false; }
	Mesh.VisibilityBasedAnimTickOption = Original;
	return true;
}

bool IsIdleCrowbar(USkeletalMeshComponent& Mesh, const UWorld& World, const APawn* Pawn, const FVector& ViewLocation)
{
	AActor* Owner = Mesh.GetOwner();
	const float BufferSquared = FMath::Square(CrowbarInteractionBuffer);
	return Pawn && Owner && Mesh.IsRegistered() && Mesh.GetWorld() == &World &&
		!Owner->IsActorTickEnabled() &&
		FVector::DistSquared(ViewLocation, Mesh.GetComponentLocation()) > BufferSquared &&
		FVector::DistSquared(Pawn->GetActorLocation(), Mesh.GetComponentLocation()) > BufferSquared &&
		!Mesh.IsAnySimulatingPhysics();
}

FBudgetChanges UpdateCrowbarAnimation(UWorld& World, const FMobileRenderCandidates& Candidates)
{
	FBudgetChanges Changes;
	APlayerController* PC = World.GetFirstPlayerController();
	const APawn* Pawn = PC && PC->IsLocalPlayerController() ? PC->GetPawn() : nullptr;
	FVector ViewLocation = FVector::ZeroVector;
	FRotator ViewRotation = FRotator::ZeroRotator;
	if (Pawn) { PC->GetPlayerViewPoint(ViewLocation, ViewRotation); }

	for (const auto& Candidate : Candidates.CrowbarMeshes)
	{
		USkeletalMeshComponent* Mesh = Candidate.Get();
		if (!Mesh) { continue; }
		const EVisibilityBasedAnimTickOption* Original = IdleCrowbars.Find(Candidate);
		if (IsIdleCrowbar(*Mesh, World, Pawn, ViewLocation))
		{
			if (!Original && Mesh->VisibilityBasedAnimTickOption != IdlePose)
			{
				IdleCrowbars.Add(Candidate, Mesh->VisibilityBasedAnimTickOption);
				Mesh->VisibilityBasedAnimTickOption = IdlePose;
				++Changes.Applied;
			}
		}
		else if (Original)
		{
			Changes.Restored += RestoreCrowbar(*Mesh, *Original);
			IdleCrowbars.Remove(Candidate);
		}
	}
	for (auto It = IdleCrowbars.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}
	return Changes;
}

bool HasWidgetTickMode(const UWidgetComponent& Screen, ETickMode Mode)
{
	static const FEnumProperty* TickMode = FindFProperty<FEnumProperty>(UWidgetComponent::StaticClass(), TEXT("TickMode"));
	return TickMode && TickMode->GetUnderlyingProperty()->GetUnsignedIntPropertyValue(
		TickMode->ContainerPtrToValuePtr<void>(&Screen)) == static_cast<uint64>(Mode);
}

bool RestoreWidget(UWidgetComponent& Screen, const FWidgetSettings& Original)
{
	Screen.SetTickWhenOffscreen(Original.bTickWhenOffscreen);
	Screen.SetRedrawTime(Original.OriginalRedrawTime);
	UUserWidget* Widget = Screen.GetUserWidgetObject();
	UUserWidget* OriginalWidget = Original.Widget.Get();
	const bool bOriginalBound = OriginalWidget && OriginalWidget->OnNativeVisibilityChanged.IsBoundToObject(&Screen);
	const bool bCurrentBound = Widget && Widget->OnNativeVisibilityChanged.IsBoundToObject(&Screen);
	if (Original.bChangedTickMode && HasWidgetTickMode(Screen, ETickMode::Automatic))
	{
		// UE 4.27 SetTickMode does not unregister the Automatic visibility listener.
		// Let SetWindowVisibility clear both the listener and the native latch. Temporarily
		// expose the audited, unbound Slate root without changing UMG Visibility or firing its events.
		if ((bOriginalBound || bCurrentBound) && Widget && Screen.GetSlateWindow().IsValid())
		{
			const TSharedPtr<SWidget> Slate = Widget->GetCachedWidget();
			if (Slate.IsValid() && !Widget->VisibilityDelegate.IsBound())
			{
				const EVisibility Visibility = Slate->GetVisibility();
				if (!Visibility.IsVisible()) { Slate->SetVisibility(EVisibility::Visible); }
				Screen.SetWindowVisibility(Screen.GetWindowVisiblility());
				if (!Visibility.IsVisible()) { Slate->SetVisibility(Visibility); }
			}
		}
		Screen.SetTickMode(ETickMode::Enabled);
	}
	// A replacement widget can leave an old listener behind; never leave it
	// calling the native Automatic handler when the original tick mode is restored.
	if (bOriginalBound) { OriginalWidget->OnNativeVisibilityChanged.RemoveAll(&Screen); }
	if (bCurrentBound && Widget != OriginalWidget) { Widget->OnNativeVisibilityChanged.RemoveAll(&Screen); }
	return true;
}

FBudgetChanges UpdateWorldWidgets(UWorld& World, const FMobileRenderCandidates& Candidates)
{
	FBudgetChanges Changes;
	TArray<FVector, TInlineAllocator<4>> Players;
	for (FConstPlayerControllerIterator It = World.GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (PC && PC->GetPawn()) { Players.Add(PC->GetPawn()->GetActorLocation()); }
	}
	const float NearDistSq = FMath::Square(WidgetInteractionBuffer);

	for (const auto& Candidate : Candidates.WorldWidgets)
	{
		UWidgetComponent* Screen = Candidate.Get();
		if (!Screen || Screen->GetWorld() != &World || !Screen->IsRegistered() ||
			Screen->GetWidgetSpace() != EWidgetSpace::World || Screen->GetManuallyRedraw() ||
			!Screen->IsComponentTickEnabled() || ConfiguredWidgets.Contains(Candidate)) { continue; }

		const AActor* Owner = Screen->GetOwner();
		const AActor* AttachParent = Owner ? Owner->GetAttachParentActor() : nullptr;
		if (Owner && (Owner->IsA<APawn>() || (AttachParent && AttachParent->IsA<APawn>()))) { continue; }

		UUserWidget* Widget = Screen->GetUserWidgetObject();
		bool bChangedTickMode = false;
		if (Widget && Screen->IsWidgetVisible() && !Widget->VisibilityDelegate.IsBound() &&
			HasWidgetTickMode(*Screen, ETickMode::Enabled))
		{
			Screen->SetTickMode(ETickMode::Automatic);
			bChangedTickMode = true;
		}
		ConfiguredWidgets.Add(Candidate, {Widget, Screen->GetTickWhenOffscreen(), bChangedTickMode, Screen->GetRedrawTime()});
		Screen->SetTickWhenOffscreen(false);
		++Changes.Applied;
	}

	for (auto It = ConfiguredWidgets.CreateIterator(); It; ++It)
	{
		UWidgetComponent* Screen = It.Key().Get();
		if (!IsValid(Screen) || Screen->GetWorld() != &World || !Screen->IsRegistered())
		{
			It.RemoveCurrent();
			continue;
		}
		bool bNearPlayer = false;
		const FVector Loc = Screen->GetComponentLocation();
		for (const FVector& PlayerLoc : Players)
		{
			if (FVector::DistSquared(PlayerLoc, Loc) <= NearDistSq)
			{
				bNearPlayer = true;
				break;
			}
		}
		const float OriginalRedraw = It.Value().OriginalRedrawTime;
		const float DesiredRedraw = bNearPlayer ? OriginalRedraw : FMath::Max(OriginalRedraw, DistantWidgetRedrawSeconds);
		if (!FMath::IsNearlyEqual(Screen->GetRedrawTime(), DesiredRedraw, 0.001f))
		{
			Screen->SetRedrawTime(DesiredRedraw);
		}
	}
	return Changes;
}

bool RestoreNavJobs(ARecastNavMesh& NavMesh, int32 Original)
{
	if (NavMesh.GetMaxSimultaneousTileGenerationJobsCount() == Original) { return false; }
	NavMesh.SetMaxSimultaneousTileGenerationJobsCount(Original);
	return true;
}

FBudgetChanges UpdateNavJobs(UWorld& World, int32 Jobs)
{
	FBudgetChanges Changes;
	for (TActorIterator<ARecastNavMesh> It(&World); It; ++It)
	{
		ARecastNavMesh* NavMesh = *It;
		if (NavMesh->GetRuntimeGenerationMode() == ERuntimeGenerationType::Static) { continue; }
		const int32 Previous = NavMesh->GetMaxSimultaneousTileGenerationJobsCount();
		if (Previous != Jobs)
		{
			ConfiguredNavMeshes.FindOrAdd(NavMesh, Previous);
			NavMesh->SetMaxSimultaneousTileGenerationJobsCount(Jobs);
			++Changes.Applied;
		}
	}
	for (auto It = ConfiguredNavMeshes.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}
	return Changes;
}

bool RestoreAnimOverlap(USkeletalMeshComponent& Mesh, uint8 Original)
{
	if (Mesh.bUpdateOverlapsOnAnimationFinalize == Original) { return false; }
	Mesh.bUpdateOverlapsOnAnimationFinalize = Original;
	return true;
}

FBudgetChanges UpdateAnimOverlapBudget(UWorld& World, const FMobileRenderCandidates& Candidates)
{
	FBudgetChanges Changes;
	static const FName MeshPlayerVisible(TEXT("mesh_playerVisible"));
	static const FName CharacterMesh0(TEXT("CharacterMesh0"));
	auto Consider = [&](USkeletalMeshComponent* Mesh)
	{
		if (!IsValid(Mesh) || !Mesh->IsRegistered() || Mesh->GetWorld() != &World) { return; }
		const TWeakObjectPtr<USkeletalMeshComponent> Key(Mesh);
		if (Mesh->IsAnySimulatingPhysics())
		{
			if (const uint8* Original = SuppressedAnimOverlaps.Find(Key))
			{
				Changes.Restored += RestoreAnimOverlap(*Mesh, *Original);
				SuppressedAnimOverlaps.Remove(Key);
			}
			return;
		}
		if (!SuppressedAnimOverlaps.Contains(Key) && Mesh->bUpdateOverlapsOnAnimationFinalize)
		{
			SuppressedAnimOverlaps.Add(Key, uint8(Mesh->bUpdateOverlapsOnAnimationFinalize));
			Mesh->bUpdateOverlapsOnAnimationFinalize = false;
			++Changes.Applied;
		}
	};

	TInlineComponentArray<USkeletalMeshComponent*> PawnMeshes;
	for (FConstPlayerControllerIterator It = World.GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		APawn* Pawn = PC ? PC->GetPawn() : nullptr;
		if (!Pawn) { continue; }
		PawnMeshes.Reset();
		Pawn->GetComponents(PawnMeshes);
		for (USkeletalMeshComponent* Mesh : PawnMeshes)
		{
			if (Mesh && (Mesh->GetFName() == MeshPlayerVisible || Mesh->GetFName() == CharacterMesh0))
			{
				Consider(Mesh);
			}
		}
	}
	for (const auto& Candidate : Candidates.CrowbarMeshes)
	{
		Consider(Candidate.Get());
	}
	for (auto It = SuppressedAnimOverlaps.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}
	return Changes;
}

FBudgetChanges RestoreStaticNavAndTurbines()
{
	FBudgetChanges Changes;
	for (const auto& Candidate : SuppressedNavComponents)
	{
		if (UActorComponent* Component = Candidate.Get())
		{
			Component->SetCanEverAffectNavigation(true);
			++Changes.Restored;
		}
	}
	for (const auto& Candidate : SuppressedLadderOverlaps)
	{
		if (UPrimitiveComponent* Component = Candidate.Get())
		{
			Component->SetGenerateOverlapEvents(true);
			++Changes.Restored;
		}
	}
	SuppressedNavComponents.Reset();
	SuppressedLadderOverlaps.Reset();
	return Changes;
}

FBudgetChanges UpdateStaticNavAndTurbines(UWorld& World)
{
	FBudgetChanges Changes;
	static double NextStaticNavCheck = 0.0;
	const double Now = FPlatformTime::Seconds();
	if (Now < NextStaticNavCheck) { return Changes; }
	NextStaticNavCheck = Now + 1.0;
	const UClass* TurbineClass = FindObject<UClass>(nullptr, TEXT("/Game/objects/misc/windturbine.windturbine_C"));
	UClass* LadderClass = FindObject<UClass>(nullptr, TEXT("/Game/objects/ladder_old.ladder_old_C"));
	UClass* RendererClass = FindObject<UClass>(nullptr, TEXT("/Game/objects/objectRenderer.objectRenderer_C"));
	TInlineComponentArray<UActorComponent*> Components;
	TSet<TWeakObjectPtr<UActorComponent>> CurrentNav;
	TSet<TWeakObjectPtr<UPrimitiveComponent>> DistantOverlaps;
	TArray<FVector, TInlineAllocator<4>> Players;
	for (FConstPlayerControllerIterator It = World.GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (PC && PC->GetPawn()) { Players.Add(PC->GetPawn()->GetActorLocation()); }
	}
	auto ConsiderActor = [&](AActor& Actor, bool bDistantLadder)
	{
		Components.Reset();
		Actor.GetComponents(Components);
		for (UActorComponent* Component : Components)
		{
			if (!IsValid(Component) || !Component->IsRegistered()) { continue; }
			const bool bWasSuppressed = SuppressedNavComponents.Contains(Component);
			if (Component->CanEverAffectNavigation() || bWasSuppressed)
			{
				CurrentNav.Add(Component);
				if (Component->CanEverAffectNavigation())
				{
					Component->SetCanEverAffectNavigation(false);
					++Changes.Applied;
				}
			}
			if (!bDistantLadder || !IsValid(Component)) { continue; }
			UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
			static const FName LadderBase(TEXT("ladder_base"));
			if (!Primitive || (!Primitive->IsA<UInstancedStaticMeshComponent>() &&
				!Primitive->IsA<UBoxComponent>() && Primitive->GetFName() != LadderBase)) { continue; }
			if (Primitive->GetGenerateOverlapEvents() || SuppressedLadderOverlaps.Contains(Primitive))
			{
				DistantOverlaps.Add(Primitive);
				if (Primitive->GetGenerateOverlapEvents())
				{
					Primitive->SetGenerateOverlapEvents(false);
					++Changes.Applied;
				}
			}
		}
	};
	if (RendererClass)
	{
		for (TActorIterator<AActor> It(&World, RendererClass); It; ++It) { ConsiderActor(**It, false); }
	}
	if (LadderClass && TurbineClass)
	{
		for (TActorIterator<AActor> It(&World, LadderClass); It; ++It)
		{
			AActor* Ladder = *It;
			const AActor* Turbine = Ladder->GetParentActor();
			if (!Turbine) { Turbine = Ladder->GetAttachParentActor(); }
			if (!Turbine || Turbine->GetClass() != TurbineClass) { continue; }
			bool bDistant = Players.Num() != 0;
			for (const FVector& Player : Players)
			{
				const float DistanceSquared = FMath::Square(TurbineInteractionDistance);
				if (FVector::DistSquared(Player, Turbine->GetActorLocation()) <= DistanceSquared ||
					FVector::DistSquared(Player, Ladder->GetActorLocation()) <= DistanceSquared)
				{
					bDistant = false;
					break;
				}
			}
			ConsiderActor(*Ladder, bDistant);
		}
	}
	for (const auto& Candidate : SuppressedNavComponents)
	{
		if (UActorComponent* Component = Candidate.Get())
		{
			if (!CurrentNav.Contains(Candidate)) { Component->SetCanEverAffectNavigation(true); ++Changes.Restored; }
		}
	}
	for (const auto& Candidate : SuppressedLadderOverlaps)
	{
		if (UPrimitiveComponent* Component = Candidate.Get())
		{
			if (!DistantOverlaps.Contains(Candidate)) { Component->SetGenerateOverlapEvents(true); ++Changes.Restored; }
		}
	}
	SuppressedNavComponents = MoveTemp(CurrentNav);
	SuppressedLadderOverlaps = MoveTemp(DistantOverlaps);
	return Changes;
}

FBudgetChanges RestoreDevDrawDebugSuppression(bool bAllowReregister)
{
	FBudgetChanges Changes;
	for (const auto& Candidate : SuppressedLineBatchers)
	{
		ULineBatchComponent* Batcher = Candidate.Get();
		if (!IsValid(Batcher)) { continue; }
		Batcher->SetHiddenInGame(false);
		Batcher->SetVisibility(true);
		Batcher->SetComponentTickEnabled(true);
		UWorld* World = Batcher->GetWorld();
		if (bAllowReregister && !Batcher->IsRegistered() && IsValid(World) && !World->bIsTearingDown)
		{
			Batcher->RegisterComponentWithWorld(World);
		}
		++Changes.Restored;
	}
	SuppressedLineBatchers.Reset();
	return Changes;
}

FBudgetChanges UpdateDevDrawDebugSuppression(UWorld& World)
{
	FBudgetChanges Changes;
	int64 DrainedNow = 0;
	ULineBatchComponent* Batchers[3] = { World.LineBatcher, World.PersistentLineBatcher, World.ForegroundLineBatcher };
	for (ULineBatchComponent* Batcher : Batchers)
	{
		if (!IsValid(Batcher)) { continue; }
		const int32 Lines = Batcher->BatchedLines.Num();
		const int32 Points = Batcher->BatchedPoints.Num();
		const int32 Meshes = Batcher->BatchedMeshes.Num();
		if (Lines > 0 || Points > 0 || Meshes > 0)
		{
			SuppressedDebugLinesTotal += Lines;
			SuppressedDebugPointsTotal += Points;
			SuppressedDebugMeshesTotal += Meshes;
			DrainedNow += Lines + Points + Meshes;
			Batcher->BatchedLines.Reset();
			Batcher->BatchedPoints.Reset();
			Batcher->BatchedMeshes.Reset();
		}
		if (Batcher->BatchedLines.Max() > 1024) { Batcher->BatchedLines.Shrink(); }
		if (Batcher->BatchedPoints.Max() > 1024) { Batcher->BatchedPoints.Shrink(); }
		if (Batcher->BatchedMeshes.Max() > 256) { Batcher->BatchedMeshes.Shrink(); }

		const TWeakObjectPtr<ULineBatchComponent> WeakBatcher(Batcher);
		if (Batcher->IsRegistered())
		{
			Batcher->SetComponentTickEnabled(false);
			Batcher->SetVisibility(false);
			Batcher->SetHiddenInGame(true);
			Batcher->UnregisterComponent();
			SuppressedLineBatchers.Add(WeakBatcher);
			++Changes.Applied;
		}
		else if (!SuppressedLineBatchers.Contains(WeakBatcher))
		{
			Batcher->SetComponentTickEnabled(false);
			Batcher->SetVisibility(false);
			Batcher->SetHiddenInGame(true);
			SuppressedLineBatchers.Add(WeakBatcher);
		}
	}
	for (auto It = SuppressedLineBatchers.CreateIterator(); It; ++It)
	{
		if (!It->IsValid()) { It.RemoveCurrent(); }
	}
	const double Now = FPlatformTime::Seconds();
	static int64 LastLoggedDrainedTotal = -1;
	const int64 DrainedTotal = SuppressedDebugLinesTotal + SuppressedDebugPointsTotal + SuppressedDebugMeshesTotal;
	if (Changes.Applied > 0 || (DrainedNow > 0 && DrainedTotal != LastLoggedDrainedTotal && Now >= NextDebugSuppressLog))
	{
		LastLoggedDrainedTotal = DrainedTotal;
		NextDebugSuppressLog = Now + 30.0;
		UE_LOG(LogTemp, Display,
			TEXT("MOBILE_DRAW_DEBUG_SUPPRESSED: world=%s batchers=%d totalLines=%lld totalPoints=%lld totalMeshes=%lld"),
			*World.GetName(), SuppressedLineBatchers.Num(), SuppressedDebugLinesTotal, SuppressedDebugPointsTotal, SuppressedDebugMeshesTotal);
	}
	return Changes;
}

#if !UE_BUILD_SHIPPING
struct FMotionSample
{
	TWeakObjectPtr<USceneComponent> Component;
	FDelegateHandle Handle;
	int32 Updates = 0;
	bool bNavModifierRoot = false;
};

TWeakObjectPtr<UWorld> MotionWorld;
TArray<FMotionSample> MotionSamples;
double MotionEndTime = 0.0;
int32 MotionFrames = 0;
int32 PeakDirtyAreas = 0;
int32 PeakNavTasks = 0;
int32 PeakRunningNavTasks = 0;

void StopMotionSample(bool bReport)
{
	struct FGroup
	{
		FString Group;
		FString Example;
		int32 Movers = 0;
		int32 Updates = 0;
		int32 SimulatingUpdates = 0;
		int32 OverlapEnabledUpdates = 0;
		int32 NavRelevantUpdates = 0;
	};
	TMap<FString, FGroup> MovementByClass;
	for (const FMotionSample& Sample : MotionSamples)
	{
		USceneComponent* Component = Sample.Component.Get();
		if (!Component) { continue; }
		Component->TransformUpdated.Remove(Sample.Handle);
		if (!bReport || Sample.Updates == 0) { continue; }
		const AActor* Owner = Component->GetOwner();
		if (!Owner) { continue; }
		const FString GroupName = FString::Printf(TEXT("%s:%s"), *Owner->GetClass()->GetPathName(), *Component->GetClass()->GetName());
		FGroup& Group = MovementByClass.FindOrAdd(GroupName);
		if (Group.Movers == 0)
		{
			Group.Group = GroupName;
			Group.Example = Component->GetPathName();
		}
		++Group.Movers;
		Group.Updates += Sample.Updates;
		const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
		if (Primitive && Primitive->IsAnySimulatingPhysics()) { Group.SimulatingUpdates += Sample.Updates; }
		if (Primitive && Primitive->GetGenerateOverlapEvents()) { Group.OverlapEnabledUpdates += Sample.Updates; }
		if (Sample.bNavModifierRoot || (Component->CanEverAffectNavigation() && Component->IsNavigationRelevant()))
		{
			Group.NavRelevantUpdates += Sample.Updates;
		}
	}

	if (bReport)
	{
		TArray<FGroup> Groups;
		MovementByClass.GenerateValueArray(Groups);
		UE_LOG(LogTemp, Display, TEXT("MOBILE_WORLD_MOTION: frames=%d tracked=%d groups=%d idleCrowbars=%d peakQueuedDirtyAreas=%d peakNavTasks=%d peakRunningNavTasks=%d"),
			MotionFrames, MotionSamples.Num(), Groups.Num(), IdleCrowbars.Num(), PeakDirtyAreas, PeakNavTasks, PeakRunningNavTasks);
		Groups.Sort([](const FGroup& A, const FGroup& B) { return A.Updates > B.Updates; });
		for (int32 Index = 0; Index < FMath::Min(Groups.Num(), 12); ++Index)
		{
			const FGroup& Group = Groups[Index];
			UE_LOG(LogTemp, Display, TEXT("MOBILE_WORLD_MOTION_TRANSFORM: class=%s example=%s movers=%d transforms=%d simulating=%d overlapEnabled=%d navRelevant=%d"),
				*Group.Group, *Group.Example, Group.Movers, Group.Updates, Group.SimulatingUpdates, Group.OverlapEnabledUpdates, Group.NavRelevantUpdates);
		}
		Groups.Sort([](const FGroup& A, const FGroup& B) { return A.NavRelevantUpdates > B.NavRelevantUpdates; });
		for (int32 Index = 0; Index < FMath::Min(Groups.Num(), 12) && Groups[Index].NavRelevantUpdates > 0; ++Index)
		{
			const FGroup& Group = Groups[Index];
			UE_LOG(LogTemp, Display, TEXT("MOBILE_WORLD_MOTION_NAV: class=%s example=%s candidateTransforms=%d"),
				*Group.Group, *Group.Example, Group.NavRelevantUpdates);
		}
	}
	MotionSamples.Reset();
	MotionWorld.Reset();
}

void StartMotionSample(UWorld* World)
{
	if (!IsMainWorld(World)) { return; }
	StopMotionSample(false);
	MotionWorld = World;
	MotionFrames = PeakDirtyAreas = PeakNavTasks = PeakRunningNavTasks = 0;
	TInlineComponentArray<USceneComponent*> Components;
	int32 CrowbarTicks = 0;
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		Components.Reset();
		It->GetComponents(Components);
		const bool bHasNavModifier = It->FindComponentByClass<UNavModifierComponent>() != nullptr;
		for (USceneComponent* Component : Components)
		{
			const bool bNavModifierRoot = bHasNavModifier && Component == It->GetRootComponent();
			if (!Component->IsRegistered() || (!Component->IsA<UPrimitiveComponent>() && !bNavModifierRoot)) { continue; }
			if (const USkeletalMeshComponent* Mesh = Cast<USkeletalMeshComponent>(Component))
			{
				CrowbarTicks += Mesh->IsComponentTickEnabled() && IsMobileCrowbarMesh(*Mesh);
			}
			const int32 Index = MotionSamples.AddDefaulted();
			FMotionSample& Sample = MotionSamples[Index];
			Sample.Component = Component;
			Sample.bNavModifierRoot = bNavModifierRoot;
			Sample.Handle = Component->TransformUpdated.AddLambda([Index](USceneComponent*, EUpdateTransformFlags, ETeleportType)
			{
				if (IsInGameThread()) { ++MotionSamples[Index].Updates; }
			});
		}
	}
	MotionEndTime = FPlatformTime::Seconds() + 3.0;
	UE_LOG(LogTemp, Display, TEXT("MOBILE_WORLD_MOTION_BEGIN: duration=3s tracked=%d crowbarComponentTicksEnabled=%d"), MotionSamples.Num(), CrowbarTicks);
}

FAutoConsoleCommandWithWorld MotionCommand(TEXT("votv.MobileWorldMotion"),
	TEXT("Count transforms on registered world components for three seconds and show NavMesh queue peaks."),
	FConsoleCommandWithWorldDelegate::CreateStatic(&StartMotionSample));

void TickMotionSample(UWorld* World, double Now)
{
	if (MotionSamples.Num() == 0) { return; }
	if (MotionWorld.Get() != World) { StopMotionSample(false); return; }
	++MotionFrames;
	if (const auto* Nav = FNavigationSystem::GetCurrent<UNavigationSystemV1>(World))
	{
		PeakDirtyAreas = FMath::Max(PeakDirtyAreas, Nav->GetNumDirtyAreas());
		PeakNavTasks = FMath::Max(PeakNavTasks, Nav->GetNumRemainingBuildTasks());
		PeakRunningNavTasks = FMath::Max(PeakRunningNavTasks, Nav->GetNumRunningBuildTasks());
	}
	if (Now >= MotionEndTime) { StopMotionSample(true); }
}
#endif
}
#endif

void WritePerfLine(const FString& Line, bool bTruncate = false)
{
	FTCHARToUTF8 Utf8(*Line);
	__android_log_print(ANDROID_LOG_INFO, "VotVPerf", "%s", Utf8.Get());
	const FString Dir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("MultiVoid"));
	IFileManager::Get().MakeDirectory(*Dir, true);
	const FString Path = FPaths::Combine(Dir, TEXT("votv_perf.log"));
	const uint32 Flags = bTruncate ? FILEWRITE_None : FILEWRITE_Append;
	FFileHelper::SaveStringToFile(Line + TEXT("\n"), *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
		&IFileManager::Get(), Flags);
}

bool IsOwnedByPawn(const UActorComponent& Comp)
{
	const AActor* Owner = Comp.GetOwner();
	const AActor* Parent = Owner ? Owner->GetAttachParentActor() : nullptr;
	return Owner && (Owner->IsA<APawn>() || (Parent && Parent->IsA<APawn>()));
}

bool IsKerfurFaceActor(const AActor* Owner)
{
	return Owner && Owner->GetClass()->GetName().Contains(TEXT("kerfusFace"));
}

bool IsPropProcessorActor(const AActor* Owner)
{
	return Owner && Owner->GetClass()->GetName().Contains(TEXT("propProcessor"));
}

bool RestoreSceneCapture(USceneCaptureComponent2D& Capture, const FSceneCaptureOriginal& Original)
{
	Capture.bCaptureEveryFrame = Original.bCaptureEveryFrame;
	Capture.bCaptureOnMovement = Original.bCaptureOnMovement;
	Capture.LODDistanceFactor = Original.LODDistanceFactor;
	Capture.ShowFlags = Original.ShowFlags;
	return true;
}

void ApplyKerfurFaceCaptureFlags(USceneCaptureComponent2D& Capture, const FEngineShowFlags& OriginalFlags)
{
	// Start from the Blueprint's own ShowFlags (CaptureSource is SCS_BaseColor, PRM_UseShowOnlyList)
	// and strip only guaranteed-unneeded expensive SM5 passes while preserving SkeletalMeshes/Materials/Emissive.
	Capture.ShowFlags = OriginalFlags;
	Capture.ShowFlags.SetDynamicShadows(false);
	Capture.ShowFlags.SetFog(false);
	Capture.ShowFlags.SetVolumetricFog(false);
	Capture.ShowFlags.SetAtmosphere(false);
	Capture.ShowFlags.SetSkyLighting(false);
	Capture.ShowFlags.SetAmbientOcclusion(false);
	Capture.ShowFlags.SetScreenSpaceAO(false);
	Capture.ShowFlags.SetDistanceFieldAO(false);
	Capture.ShowFlags.SetContactShadows(false);
	Capture.ShowFlags.SetCapsuleShadows(false);
	Capture.ShowFlags.SetRayTracedDistanceFieldShadows(false);
	Capture.ShowFlags.SetScreenSpaceReflections(false);
	Capture.ShowFlags.SetMotionBlur(false);
	Capture.ShowFlags.SetDepthOfField(false);
	Capture.ShowFlags.SetBloom(false);
	Capture.ShowFlags.SetLensFlares(false);
	Capture.ShowFlags.SetDecals(false);
	Capture.ShowFlags.SetParticles(false);
	Capture.ShowFlags.SetTranslucency(false);
	Capture.ShowFlags.SetLandscape(false);
	Capture.ShowFlags.SetInstancedFoliage(false);
	Capture.ShowFlags.SetInstancedGrass(false);
	Capture.ShowFlags.SetEyeAdaptation(false);
	Capture.ShowFlags.SetAntiAliasing(false);
}

FBudgetChanges UpdateSceneCaptureBudget(UWorld& World, const FMobileRenderCandidates& Candidates,
	const FMobileGraphicsSettings& Gfx, double Now)
{
	FBudgetChanges Changes;
	for (auto It = ConfiguredCaptures.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}

	const float DesiredLod = (Gfx.DetailLevel == 0) ? 2.5f : 1.8f;
	for (const auto& Candidate : Candidates.Captures)
	{
		USceneCaptureComponent2D* Capture = Candidate.Get();
		if (!IsValid(Capture) || !Capture->IsRegistered() || Capture->GetWorld() != &World) { continue; }
		if (IsPropProcessorActor(Capture->GetOwner())) { continue; }
		const bool bKerfurFace = IsKerfurFaceActor(Capture->GetOwner());
		FSceneCaptureOriginal* Entry = ConfiguredCaptures.Find(Candidate);
		if (!Entry)
		{
			FSceneCaptureOriginal Orig;
			Orig.bCaptureEveryFrame = (Capture->bCaptureEveryFrame != 0);
			Orig.bCaptureOnMovement = (Capture->bCaptureOnMovement != 0);
			Orig.LODDistanceFactor = Capture->LODDistanceFactor;
			Orig.ShowFlags = Capture->ShowFlags;
			Orig.NextCaptureTime = Now;
			Orig.bThrottled = Orig.bCaptureEveryFrame;
			Orig.bKerfurFace = bKerfurFace;
			Orig.bInitialCaptureDone = false;
			Entry = &ConfiguredCaptures.Add(Candidate, MoveTemp(Orig));
			if (Entry->bThrottled)
			{
				Capture->bCaptureEveryFrame = false;
				Capture->bCaptureOnMovement = false;
			}
			++Changes.Applied;
		}
		if (Entry->LastEffectsLevel != Gfx.EffectsLevel ||
			Entry->LastShadowLevel != Gfx.ShadowLevel ||
			Entry->LastDetailLevel != Gfx.DetailLevel)
		{
			if (Entry->bKerfurFace)
			{
				ApplyKerfurFaceCaptureFlags(*Capture, Entry->ShowFlags);
			}
			else
			{
				Capture->ShowFlags = Entry->ShowFlags;
				Capture->ShowFlags.SetAmbientOcclusion(false);
				Capture->ShowFlags.SetScreenSpaceReflections(false);
				Capture->ShowFlags.SetMotionBlur(false);
				Capture->ShowFlags.SetDepthOfField(false);
				Capture->ShowFlags.SetEyeAdaptation(false);
				Capture->ShowFlags.SetAntiAliasing(false);
				Capture->ShowFlags.SetVolumetricFog(false);
				if (Gfx.EffectsLevel < 2) { Capture->ShowFlags.SetBloom(false); }
				if (Gfx.ShadowLevel < 2) { Capture->ShowFlags.SetDynamicShadows(false); }
				if (Gfx.DetailLevel < 1) { Capture->ShowFlags.SetDecals(false); }
				Capture->LODDistanceFactor = FMath::Max(Entry->LODDistanceFactor, DesiredLod);
			}
			Entry->LastEffectsLevel = Gfx.EffectsLevel;
			Entry->LastShadowLevel = Gfx.ShadowLevel;
			Entry->LastDetailLevel = Gfx.DetailLevel;
		}
	}

	constexpr double KerfurFaceInterval = 0.083;
	constexpr float KerfurFaceMaxDistSq = 1800.0f * 1800.0f;
	FVector CameraLoc = FVector::ZeroVector;
	bool bHasCameraLoc = false;
	if (APlayerController* PC = World.GetFirstPlayerController())
	{
		FRotator CameraRot;
		PC->GetPlayerViewPoint(CameraLoc, CameraRot);
		bHasCameraLoc = true;
	}
	int32 KerfurFaceIdx = 0;
	for (const auto& Candidate : Candidates.Captures)
	{
		USceneCaptureComponent2D* Capture = Candidate.Get();
		if (!IsValid(Capture) || !Capture->IsRegistered() || Capture->GetWorld() != &World) { continue; }
		FSceneCaptureOriginal* Entry = ConfiguredCaptures.Find(Candidate);
		if (!Entry || !Entry->bKerfurFace || !Entry->bThrottled) { continue; }
		if (!Capture->IsActive() || !Capture->IsVisible() || Capture->TextureTarget == nullptr) { continue; }
		if (!Entry->bInitialCaptureDone)
		{
			Capture->CaptureSceneDeferred();
			Entry->bInitialCaptureDone = true;
			Entry->NextCaptureTime = Now + KerfurFaceInterval + 0.021 * static_cast<double>(KerfurFaceIdx % 4);
		}
		else if (Now >= Entry->NextCaptureTime)
		{
			const AActor* Owner = Capture->GetOwner();
			const AActor* Parent = Owner ? Owner->GetAttachParentActor() : nullptr;
			const FVector FaceLoc = Parent ? Parent->GetActorLocation()
				: (Owner ? Owner->GetActorLocation() : Capture->GetComponentLocation());
			if (!bHasCameraLoc || FVector::DistSquared(CameraLoc, FaceLoc) <= KerfurFaceMaxDistSq)
			{
				Capture->CaptureSceneDeferred();
				Entry->NextCaptureTime = Now + KerfurFaceInterval;
			}
		}
		++KerfurFaceIdx;
	}

	const double Interval = (Gfx.DetailLevel == 0) ? 0.125 : 0.083;
	const int32 Total = Candidates.Captures.Num();
	if (Total > 0)
	{
		USceneCaptureComponent2D* SelectedCapture = nullptr;
		FSceneCaptureOriginal* SelectedEntry = nullptr;
		for (int32 Step = 0; Step < Total; ++Step)
		{
			const int32 Idx = static_cast<int32>((CapturePumpCursor + static_cast<size_t>(Step)) % static_cast<size_t>(Total));
			const TWeakObjectPtr<USceneCaptureComponent2D>& Candidate = Candidates.Captures[Idx];
			USceneCaptureComponent2D* Capture = Candidate.Get();
			if (!IsValid(Capture) || !Capture->IsRegistered() || Capture->GetWorld() != &World) { continue; }
			FSceneCaptureOriginal* Entry = ConfiguredCaptures.Find(Candidate);
			if (!Entry || Entry->bKerfurFace || !Entry->bThrottled) { continue; }
			if (!Capture->IsActive() || !Capture->IsVisible() || Capture->TextureTarget == nullptr) { continue; }
			if (Now >= Entry->NextCaptureTime)
			{
				SelectedCapture = Capture;
				SelectedEntry = Entry;
				CapturePumpCursor = static_cast<size_t>((Idx + 1) % Total);
				break;
			}
		}
		if (SelectedCapture && SelectedEntry)
		{
			SelectedCapture->CaptureSceneDeferred();
			SelectedEntry->NextCaptureTime = Now + Interval;
		}
	}
	return Changes;
}

bool RestoreLocalLight(ULocalLightComponent& Light, const FLocalLightOriginal& Original)
{
	Light.MaxDrawDistance = Original.MaxDrawDistance;
	Light.MaxDistanceFadeRange = Original.MaxDistanceFadeRange;
	if (Light.IsRegistered() && Light.GetWorld() && !Light.GetWorld()->bIsTearingDown)
	{
		Light.MarkRenderStateDirty();
	}
	return true;
}

FBudgetChanges UpdateLocalLightBudget(UWorld& World, const FMobileRenderCandidates& Candidates, const FMobileGraphicsSettings& Gfx)
{
	FBudgetChanges Changes;
	const int32 LightTier = (Gfx.DetailLevel == 0) ? 0 : 1;
	const float RadiusMult = (LightTier == 0) ? 2.5f : 3.5f;
	const float MinDist = (LightTier == 0) ? 2200.0f : 3200.0f;
	for (const auto& Candidate : Candidates.LocalLights)
	{
		ULocalLightComponent* Light = Candidate.Get();
		if (!IsValid(Light) || !Light->IsRegistered() || Light->GetWorld() != &World) { continue; }
		if (IsOwnedByPawn(*Light) || IsKerfurFaceActor(Light->GetOwner()) || IsPropProcessorActor(Light->GetOwner())) { continue; }
		FLocalLightOriginal* Orig = ConfiguredLocalLights.Find(Candidate);
		if (!Orig)
		{
			if (Light->MaxDrawDistance > 0.0f) { continue; }
			FLocalLightOriginal Entry{Light->MaxDrawDistance, Light->MaxDistanceFadeRange, -1};
			Orig = &ConfiguredLocalLights.Add(Candidate, Entry);
		}
		if (Orig->LastPreset != LightTier)
		{
			Light->MaxDrawDistance = FMath::Max(Light->AttenuationRadius * RadiusMult, MinDist);
			Light->MaxDistanceFadeRange = 600.0f;
			Light->MarkRenderStateDirty();
			Orig->LastPreset = LightTier;
			++Changes.Applied;
		}
	}
	for (auto It = ConfiguredLocalLights.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}
	return Changes;
}

bool RestoreSkeletalAnim(USkeletalMeshComponent& Mesh, const FSkeletalAnimOriginal& Original)
{
	Mesh.VisibilityBasedAnimTickOption = Original.TickOption;
	Mesh.bEnableUpdateRateOptimizations = Original.bEnableURO;
	return true;
}

FBudgetChanges UpdateSkeletalAnimBudget(UWorld& World, const FMobileRenderCandidates& Candidates)
{
	FBudgetChanges Changes;
	APlayerController* PC = World.GetFirstPlayerController();
	const APawn* LocalPawn = (PC && PC->IsLocalPlayerController()) ? PC->GetPawn() : nullptr;
	const FVector PlayerLoc = LocalPawn ? LocalPawn->GetActorLocation() : FVector::ZeroVector;
	const float NearDistSq = FMath::Square(450.0f);

	for (const auto& Candidate : Candidates.SkeletalMeshes)
	{
		USkeletalMeshComponent* Mesh = Candidate.Get();
		if (!IsValid(Mesh) || !Mesh->IsRegistered() || Mesh->GetWorld() != &World) { continue; }
		if (IsOwnedByPawn(*Mesh) || IsKerfurFaceActor(Mesh->GetOwner())) { continue; }
		const bool bTooCloseOrSimulating = Mesh->IsAnySimulatingPhysics() ||
			(LocalPawn && FVector::DistSquared(PlayerLoc, Mesh->GetComponentLocation()) <= NearDistSq);
		if (bTooCloseOrSimulating)
		{
			if (const FSkeletalAnimOriginal* Orig = ConfiguredSkeletalMeshes.Find(Candidate))
			{
				Changes.Restored += RestoreSkeletalAnim(*Mesh, *Orig);
				ConfiguredSkeletalMeshes.Remove(Candidate);
			}
			continue;
		}
		if (!ConfiguredSkeletalMeshes.Contains(Candidate))
		{
			FSkeletalAnimOriginal Orig{Mesh->VisibilityBasedAnimTickOption, Mesh->bEnableUpdateRateOptimizations};
			ConfiguredSkeletalMeshes.Add(Candidate, Orig);
			Mesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::OnlyTickPoseWhenRendered;
			Mesh->bEnableUpdateRateOptimizations = true;
			++Changes.Applied;
		}
	}
	for (auto It = ConfiguredSkeletalMeshes.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}
	return Changes;
}

bool IsPassiveBackgroundClass(const UClass* Cls)
{
	if (!Cls) { return false; }
	static const FName DirtHoleName(TEXT("dirthole_item_C"));
	static const FName LampPostName(TEXT("lampPost_C"));
	static const FName LadderOldName(TEXT("ladder_old_C"));
	const FName Name = Cls->GetFName();
	return Name == DirtHoleName || Name == LampPostName || Name == LadderOldName;
}

bool RestorePassiveTick(AActor& Actor, float OriginalInterval)
{
	if (FMath::IsNearlyEqual(Actor.GetActorTickInterval(), OriginalInterval, 0.001f)) { return false; }
	Actor.SetActorTickInterval(OriginalInterval);
	return true;
}

FBudgetChanges UpdatePassiveTickBudget(UWorld& World, double Now)
{
	FBudgetChanges Changes;
	if (Now < NextPassiveUpdate) { return Changes; }
	NextPassiveUpdate = Now + 1.5;

	if (!bPassiveDiscoveredOnce || Now >= NextPassiveDiscovery)
	{
		CachedPassiveActors.Reset();
		for (TActorIterator<AActor> It(&World); It; ++It)
		{
			AActor* Actor = *It;
			if (!IsValid(Actor) || Actor->IsA<APawn>() || !IsPassiveBackgroundClass(Actor->GetClass())) { continue; }
			CachedPassiveActors.Add(Actor);
		}
		bPassiveDiscoveredOnce = true;
		NextPassiveDiscovery = Now + 10.0;
	}

	APlayerController* PC = World.GetFirstPlayerController();
	const APawn* LocalPawn = (PC && PC->IsLocalPlayerController()) ? PC->GetPawn() : nullptr;
	const FVector PlayerLoc = LocalPawn ? LocalPawn->GetActorLocation() : FVector::ZeroVector;
	const float NearDistSq = FMath::Square(1500.0f);

	for (const TWeakObjectPtr<AActor>& Candidate : CachedPassiveActors)
	{
		AActor* Actor = Candidate.Get();
		if (!IsValid(Actor) || Actor->GetWorld() != &World) { continue; }
		const UPrimitiveComponent* RootPrim = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
		const bool bNearOrPhys = (RootPrim && RootPrim->IsAnySimulatingPhysics()) ||
			(LocalPawn && FVector::DistSquared(PlayerLoc, Actor->GetActorLocation()) <= NearDistSq);
		if (bNearOrPhys || !Actor->IsActorTickEnabled())
		{
			if (const float* Orig = ConfiguredPassiveTicks.Find(Candidate))
			{
				Changes.Restored += RestorePassiveTick(*Actor, *Orig);
				ConfiguredPassiveTicks.Remove(Candidate);
			}
			continue;
		}
		if (!ConfiguredPassiveTicks.Contains(Candidate))
		{
			const float OrigInterval = Actor->GetActorTickInterval();
			if (OrigInterval < 0.25f)
			{
				ConfiguredPassiveTicks.Add(Candidate, OrigInterval);
				Actor->SetActorTickInterval(0.25f);
				++Changes.Applied;
			}
		}
	}
	for (auto It = ConfiguredPassiveTicks.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid()) { It.RemoveCurrent(); }
	}
	return Changes;
}

static TAutoConsoleVariable<int32> PerfTelemetryCVar(
	TEXT("votv.MobilePerfTelemetry"),
#if UE_BUILD_SHIPPING
	0,
#else
	1,
#endif
	TEXT("Enable periodic VotVPerf file logging and 20s actor scan on Android."));

void UpdateVotVPerfTelemetry(UWorld& World, const FMobileRenderCandidates& Candidates,
	const FMobileGraphicsSettings& Gfx, double Now)
{
	if (PerfTelemetryCVar.GetValueOnGameThread() == 0) { return; }
	if (PerfLastFrame == GFrameCounter) { return; }
	PerfLastFrame = GFrameCounter;
	if (!bPerfFileResetDone)
	{
		bPerfFileResetDone = true;
		WritePerfLine(TEXT("==== VotVPerf (Android Shipping/Dev Runtime Telemetry) ===="), true);
	}
	if (PerfWinStart <= 0.0) { PerfWinStart = Now; }
	if (PerfPrevFrameSec > 0.0)
	{
		const double FrameMs = (Now - PerfPrevFrameSec) * 1000.0;
		++PerfFrames;
		PerfSumFrameMs += FrameMs;
		if (FrameMs > PerfMaxFrameMs) { PerfMaxFrameMs = FrameMs; }
		PerfSumGtMs += FPlatformTime::ToMilliseconds(GGameThreadTime);
		PerfSumRtMs += FPlatformTime::ToMilliseconds(GRenderThreadTime);
		PerfSumRhiMs += FPlatformTime::ToMilliseconds(GRHIThreadTime);
		PerfSumGpuMs += FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles(0));
	}
	PerfPrevFrameSec = Now;

	const double WinSec = Now - PerfWinStart;
	if (WinSec >= 10.0 && PerfFrames > 0)
	{
		const double Inv = 1.0 / static_cast<double>(PerfFrames);
		int32 ThrottledCaps = 0;
		for (const auto& KV : ConfiguredCaptures)
		{
			if (KV.Key.IsValid() && KV.Value.bThrottled) { ++ThrottledCaps; }
		}
		const FString Line = FString::Printf(
			TEXT("VotVPerf: fps=%.1f frame=%.1fms max=%.1fms gt=%.1fms rt=%.1fms rhi=%.1fms gpu=%.1fms scale=%.0f%% preset=%d capThrottled=%d lightsCulled=%d skelOpt=%d"),
			static_cast<double>(PerfFrames) / WinSec,
			PerfSumFrameMs * Inv,
			PerfMaxFrameMs,
			PerfSumGtMs * Inv,
			PerfSumRtMs * Inv,
			PerfSumRhiMs * Inv,
			PerfSumGpuMs * Inv,
			Gfx.RenderScale * 100.0f,
			Gfx.QualityPreset,
			ThrottledCaps,
			ConfiguredLocalLights.Num(),
			ConfiguredSkeletalMeshes.Num());
		WritePerfLine(Line);
		PerfWinStart = Now;
		PerfFrames = 0;
		PerfSumFrameMs = PerfMaxFrameMs = PerfSumGtMs = PerfSumRtMs = PerfSumRhiMs = PerfSumGpuMs = 0.0;
	}

	if (!bPerfOneShotAuditDone && World.GetTimeSeconds() >= 20.0f)
	{
		bPerfOneShotAuditDone = true;
		int32 TotalLights = 0;
		for (const auto& Candidate : Candidates.LocalLights)
		{
			if (const ULocalLightComponent* Light = Candidate.Get())
			{
				if (Light->IsRegistered() && Light->GetWorld() == &World) { ++TotalLights; }
			}
		}
		WritePerfLine(FString::Printf(TEXT("VotVPerf_Audit: captures=%d localLights=%d culled=%d skelMeshes=%d opt=%d"),
			Candidates.Captures.Num(), TotalLights, ConfiguredLocalLights.Num(),
			Candidates.SkeletalMeshes.Num(), ConfiguredSkeletalMeshes.Num()));

		for (const auto& Candidate : Candidates.Captures)
		{
			const USceneCaptureComponent2D* Cap = Candidate.Get();
			if (!IsValid(Cap) || Cap->GetWorld() != &World) { continue; }
			const FSceneCaptureOriginal* Orig = ConfiguredCaptures.Find(Candidate);
			const int32 W = Cap->TextureTarget ? Cap->TextureTarget->SizeX : 0;
			const int32 H = Cap->TextureTarget ? Cap->TextureTarget->SizeY : 0;
			const FString OwnerClass = Cap->GetOwner() ? Cap->GetOwner()->GetClass()->GetName() : TEXT("None");
			WritePerfLine(FString::Printf(TEXT("VotVPerf_Capture: owner=%s rt=%dx%d vis=%d active=%d origEveryFrame=%d throttled=%d"),
				*OwnerClass, W, H, Cap->IsVisible() ? 1 : 0, Cap->IsActive() ? 1 : 0,
				Orig ? int32(Orig->bCaptureEveryFrame) : int32(Cap->bCaptureEveryFrame),
				(Orig && Orig->bThrottled) ? 1 : 0));
		}

		TMap<FString, int32> TickingByClass;
		for (TActorIterator<AActor> It(&World); It; ++It)
		{
			const AActor* Actor = *It;
			if (IsValid(Actor) && Actor->IsActorTickEnabled())
			{
				++TickingByClass.FindOrAdd(Actor->GetClass()->GetName());
			}
		}
		TArray<TPair<FString, int32>> Sorted;
		for (const auto& Pair : TickingByClass) { Sorted.Add(Pair); }
		Sorted.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Value > B.Value; });
		FString TopTickers;
		for (int32 I = 0; I < FMath::Min(Sorted.Num(), 12); ++I)
		{
			if (I > 0) { TopTickers += TEXT(", "); }
			TopTickers += FString::Printf(TEXT("%s=%d"), *Sorted[I].Key, Sorted[I].Value);
		}
		WritePerfLine(FString::Printf(TEXT("VotVPerf_TickActors: uniqueClasses=%d top=[%s]"), Sorted.Num(), *TopTickers));
	}
}

void ResetMobileWorldBudget()
{
#if PLATFORM_ANDROID
#if !UE_BUILD_SHIPPING
	StopMotionSample(false);
#endif
	LogBudget(TEXT("votv.MobileCrowbarBudget"), ActiveCrowbarBudget, 0, RestoreBudget(IdleCrowbars, RestoreCrowbar), 0);
	LogBudget(TEXT("votv.MobileAnimOverlapBudget"), ActiveAnimOverlapBudget, 0, RestoreBudget(SuppressedAnimOverlaps, RestoreAnimOverlap), 0);
	LogBudget(TEXT("votv.MobileWidgetBudget"), ActiveWidgetBudget, 0, RestoreBudget(ConfiguredWidgets, RestoreWidget), 0);
	LogBudget(TEXT("votv.MobileNavJobs"), ActiveNavJobs, 0, RestoreBudget(ConfiguredNavMeshes, RestoreNavJobs), 0);
	LogBudget(TEXT("votv.MobileStaticNavAndTurbineBudget"), ActiveStaticNavAndTurbineBudget, 0, RestoreStaticNavAndTurbines(), 0);
	LogBudget(TEXT("votv.MobileSuppressDevDrawDebug"), ActiveSuppressDevDrawDebug, 0, RestoreDevDrawDebugSuppression(false), 0);
	LogBudget(TEXT("votv.MobileSceneCaptureBudget"), ActiveSceneCaptureBudget, 0, RestoreBudget(ConfiguredCaptures, RestoreSceneCapture), 0);
	LogBudget(TEXT("votv.MobileLocalLightBudget"), ActiveLocalLightBudget, 0, RestoreBudget(ConfiguredLocalLights, RestoreLocalLight), 0);
	LogBudget(TEXT("votv.MobileSkeletalAnimBudget"), ActiveSkeletalAnimBudget, 0, RestoreBudget(ConfiguredSkeletalMeshes, RestoreSkeletalAnim), 0);
	LogBudget(TEXT("votv.MobilePassiveTickBudget"), ActivePassiveTickBudget, 0, RestoreBudget(ConfiguredPassiveTicks, RestorePassiveTick), 0);
	SetMobileBudgetCandidateDiscovery(false, false);
	ActiveCrowbarBudget = ActiveAnimOverlapBudget = ActiveWidgetBudget = ActiveNavJobs = ActiveStaticNavAndTurbineBudget = ActiveSuppressDevDrawDebug = 0;
	ActiveSceneCaptureBudget = ActiveLocalLightBudget = ActiveSkeletalAnimBudget = ActivePassiveTickBudget = 0;
	BudgetWorld.Reset();
	CachedPassiveActors.Reset();
	NextBudgetCheck = 0.0;
	NextDebugSuppressLog = 0.0;
	NextPassiveUpdate = 0.0;
	NextPassiveDiscovery = 0.0;
	bPassiveDiscoveredOnce = false;
	CapturePumpCursor = 0;
	PerfLastFrame = MAX_uint64;
	PerfWinStart = PerfPrevFrameSec = 0.0;
	PerfFrames = 0;
	PerfSumFrameMs = PerfMaxFrameMs = PerfSumGtMs = PerfSumRtMs = PerfSumRhiMs = PerfSumGpuMs = 0.0;
	bPerfOneShotAuditDone = false;
	bPerfFileResetDone = false;
#endif
}

void TickMobileWorldBudget(UWorld* World)
{
#if PLATFORM_ANDROID
	if (!IsValid(World) || !World->IsGameWorld() || World->bIsTearingDown) { return; }
	if (BudgetWorld.Get() != World)
	{
		ResetMobileWorldBudget();
		BudgetWorld = World;
	}
	const int32 SuppressDebug = SuppressDevDrawDebug.GetValueOnGameThread() != 0 ? 1 : 0;
	const bool bDebugSwitch = SuppressDebug != ActiveSuppressDevDrawDebug;
	if (bDebugSwitch || SuppressDebug)
	{
		const FBudgetChanges DebugChanges = SuppressDebug ? UpdateDevDrawDebugSuppression(*World) : RestoreDevDrawDebugSuppression(true);
		LogBudget(TEXT("votv.MobileSuppressDevDrawDebug"), ActiveSuppressDevDrawDebug, SuppressDebug, DebugChanges, SuppressedLineBatchers.Num());
		ActiveSuppressDevDrawDebug = SuppressDebug;
	}
	if (!IsMainWorld(World)) { return; }
#if !UE_BUILD_SHIPPING
	if (MotionSamples.Num() != 0) { TickMotionSample(World, FPlatformTime::Seconds()); }
#endif
	const double Now = FPlatformTime::Seconds();
	const FMobileGraphicsSettings Gfx = GetMobileGraphicsSettings();
	const int32 CapturesOn = (SceneCaptureBudget.GetValueOnGameThread() != 0) ? 1 : 0;
	const int32 LightsOn = (LocalLightBudget.GetValueOnGameThread() != 0) ? 1 : 0;
	const int32 SkelAnimOn = (SkeletalAnimBudget.GetValueOnGameThread() != 0) ? 1 : 0;
	const int32 PassiveTicksOn = (Gfx.DetailLevel <= 1 && PassiveTickBudget.GetValueOnGameThread() != 0) ? 1 : 0;
	const int32 Crowbars = CrowbarBudget.GetValueOnGameThread() == 1 ? 1 : 0;
	const int32 AnimOverlaps = AnimOverlapBudget.GetValueOnGameThread() != 0 ? 1 : 0;
	const int32 Widgets = WidgetBudget.GetValueOnGameThread() == 1 ? 1 : 0;
	const int32 Jobs = FMath::Max(0, NavJobsBudget.GetValueOnGameThread());
	const int32 StaticNav = StaticNavAndTurbineBudget.GetValueOnGameThread() != 0 ? 1 : 0;

	SetMobileBudgetCandidateDiscovery((Crowbars || AnimOverlaps) != 0, Widgets != 0);
	const FMobileRenderCandidates& Candidates = GetMobileRenderCandidates();

	if (CapturesOn)
	{
		const FBudgetChanges CapChanges = UpdateSceneCaptureBudget(*World, Candidates, Gfx, Now);
		LogBudget(TEXT("votv.MobileSceneCaptureBudget"), ActiveSceneCaptureBudget, 1, CapChanges, ConfiguredCaptures.Num());
	}
	else if (ActiveSceneCaptureBudget != 0 || ConfiguredCaptures.Num() > 0)
	{
		LogBudget(TEXT("votv.MobileSceneCaptureBudget"), ActiveSceneCaptureBudget, 0, RestoreBudget(ConfiguredCaptures, RestoreSceneCapture), 0);
	}
	ActiveSceneCaptureBudget = CapturesOn;

	UpdateVotVPerfTelemetry(*World, Candidates, Gfx, Now);

	const bool bSwitch = Crowbars != ActiveCrowbarBudget || AnimOverlaps != ActiveAnimOverlapBudget ||
		Widgets != ActiveWidgetBudget || Jobs != ActiveNavJobs || StaticNav != ActiveStaticNavAndTurbineBudget ||
		LightsOn != ActiveLocalLightBudget || SkelAnimOn != ActiveSkeletalAnimBudget || PassiveTicksOn != ActivePassiveTickBudget;
	if (!bSwitch && !Crowbars && !AnimOverlaps && !Widgets && !Jobs && !StaticNav && !LightsOn && !SkelAnimOn && !PassiveTicksOn) { return; }
	if (!bSwitch && Now < NextBudgetCheck) { return; }
	NextBudgetCheck = Now + 0.25;

	const FBudgetChanges CrowbarChanges = Crowbars ? UpdateCrowbarAnimation(*World, Candidates) : RestoreBudget(IdleCrowbars, RestoreCrowbar);
	const FBudgetChanges AnimOverlapChanges = AnimOverlaps ? UpdateAnimOverlapBudget(*World, Candidates) : RestoreBudget(SuppressedAnimOverlaps, RestoreAnimOverlap);
	const FBudgetChanges WidgetChanges = Widgets ? UpdateWorldWidgets(*World, Candidates) : RestoreBudget(ConfiguredWidgets, RestoreWidget);
	const FBudgetChanges NavChanges = Jobs ? UpdateNavJobs(*World, Jobs) : RestoreBudget(ConfiguredNavMeshes, RestoreNavJobs);
	LogBudget(TEXT("votv.MobileCrowbarBudget"), ActiveCrowbarBudget, Crowbars, CrowbarChanges, IdleCrowbars.Num());
	LogBudget(TEXT("votv.MobileAnimOverlapBudget"), ActiveAnimOverlapBudget, AnimOverlaps, AnimOverlapChanges, SuppressedAnimOverlaps.Num());
	LogBudget(TEXT("votv.MobileWidgetBudget"), ActiveWidgetBudget, Widgets, WidgetChanges, ConfiguredWidgets.Num());
	LogBudget(TEXT("votv.MobileNavJobs"), ActiveNavJobs, Jobs, NavChanges, ConfiguredNavMeshes.Num());
	const FBudgetChanges StaticNavChanges = StaticNav ? UpdateStaticNavAndTurbines(*World) : RestoreStaticNavAndTurbines();
	LogBudget(TEXT("votv.MobileStaticNavAndTurbineBudget"), ActiveStaticNavAndTurbineBudget, StaticNav, StaticNavChanges,
		SuppressedNavComponents.Num() + SuppressedLadderOverlaps.Num());
	const FBudgetChanges LightChanges = LightsOn ? UpdateLocalLightBudget(*World, Candidates, Gfx) : RestoreBudget(ConfiguredLocalLights, RestoreLocalLight);
	LogBudget(TEXT("votv.MobileLocalLightBudget"), ActiveLocalLightBudget, LightsOn, LightChanges, ConfiguredLocalLights.Num());
	const FBudgetChanges SkelChanges = SkelAnimOn ? UpdateSkeletalAnimBudget(*World, Candidates) : RestoreBudget(ConfiguredSkeletalMeshes, RestoreSkeletalAnim);
	LogBudget(TEXT("votv.MobileSkeletalAnimBudget"), ActiveSkeletalAnimBudget, SkelAnimOn, SkelChanges, ConfiguredSkeletalMeshes.Num());
	const FBudgetChanges PassiveChanges = PassiveTicksOn ? UpdatePassiveTickBudget(*World, Now) : RestoreBudget(ConfiguredPassiveTicks, RestorePassiveTick);
	LogBudget(TEXT("votv.MobilePassiveTickBudget"), ActivePassiveTickBudget, PassiveTicksOn, PassiveChanges, ConfiguredPassiveTicks.Num());
	ActiveStaticNavAndTurbineBudget = StaticNav;
	ActiveCrowbarBudget = Crowbars;
	ActiveAnimOverlapBudget = AnimOverlaps;
	ActiveWidgetBudget = Widgets;
	ActiveNavJobs = Jobs;
	ActiveLocalLightBudget = LightsOn;
	ActiveSkeletalAnimBudget = SkelAnimOn;
	ActivePassiveTickBudget = PassiveTicksOn;
#endif
}
