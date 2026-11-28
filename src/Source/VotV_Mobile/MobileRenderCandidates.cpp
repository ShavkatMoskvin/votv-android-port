#include "MobileRenderCandidates.h"
#include "MobilePerformanceProbe.h"
#include "Blueprint/UserWidget.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/LocalLightComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/RetainerBox.h"
#include "Components/WidgetComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "PhysicsEngine/BodySetup.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "LandscapeComponent.h"
#include "GameFramework/Actor.h"
#include "Containers/Queue.h"
#include "HAL/ThreadSafeCounter.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

namespace
{
class FRenderCandidateRegistry final : public FUObjectArray::FUObjectCreateListener
{
public:
	FMobileRenderCandidates Candidates;
	bool bRegistered = false;
	bool bSeeded = false;
#if PLATFORM_ANDROID
	bool bTrackCrowbars = false;
	bool bTrackWorldWidgets = false;
#endif
	TQueue<int32, EQueueMode::Mpsc> CreatedIndices;
	FThreadSafeCounter QueuedCount;
	TSet<int32> DeferredIndices;
	TSet<TWeakObjectPtr<UBodySetup>> PendingBodySetups;
	TSet<TWeakObjectPtr<UTexture2D>> PendingTextures2D;
	TSet<TWeakObjectPtr<UTextureRenderTarget2D>> PendingRenderTargets;
	bool bSeededBodySetups = false;
	bool bSeededTextures2D = false;
	bool bSeededRenderTargets = false;
	uint64 LastMaintenanceFrame = MAX_uint64;

	virtual void NotifyUObjectCreated(const UObjectBase*, int32 Index) override
	{
		// Creation can be on the async loading thread and precede construction.
		// Never inspect the UObject or allocate a weak serial in this callback.
		QueuedCount.Increment();
		CreatedIndices.Enqueue(Index);
	}
	virtual void OnUObjectArrayShutdown() override
	{
		GUObjectArray.RemoveUObjectCreateListener(this);
		bRegistered = false;
	}

	template<typename T> static void AddIf(UObject* Object, TArray<TWeakObjectPtr<T>>& List)
	{
		if (T* Typed = Cast<T>(Object)) { List.AddUnique(TWeakObjectPtr<T>(Typed)); }
	}
	void AddPinpadClass(UClass* Class)
	{
		if (IsValid(Class) && Class->IsChildOf(AActor::StaticClass()) && Class->GetName().StartsWith(TEXT("passwordLock")))
		{
			Candidates.PinpadActorClasses.AddUnique(Class);
		}
	}
	bool TryAdd(UObject* Object)
	{
		constexpr EObjectFlags Pending = RF_NeedInitialization | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects;
		if (Object->HasAnyFlags(Pending) || Object->HasAnyInternalFlags(EInternalObjectFlags::AsyncLoading))
		{
			return false;
		}
		if (!IsValid(Object) || Object->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject | RF_BeginDestroyed | RF_FinishDestroyed)) { return true; }
		if (UBodySetup* Body = Cast<UBodySetup>(Object))
		{
			PendingBodySetups.Add(Body);
			return true;
		}
		if (UTexture2D* Tex = Cast<UTexture2D>(Object))
		{
			if (Tex->GetResource() == nullptr) { PendingTextures2D.Add(Tex); }
			return true;
		}
		if (UTextureRenderTarget2D* RT = Cast<UTextureRenderTarget2D>(Object))
		{
			if (RT->GetResource() == nullptr) { PendingRenderTargets.Add(RT); }
			return true;
		}
		AddIf(Object, Candidates.LandscapeComponents);
		AddIf(Object, Candidates.Cameras);
		AddIf(Object, Candidates.Components);
		AddIf(Object, Candidates.Volumes);
		AddIf(Object, Candidates.Captures);
		AddIf(Object, Candidates.LocalLights);
		AddIf(Object, Candidates.Managers);
		AddIf(Object, Candidates.Retainers);
#if PLATFORM_ANDROID
		if (bTrackWorldWidgets) { AddIf(Object, Candidates.WorldWidgets); }
		if (USkeletalMeshComponent* Mesh = Cast<USkeletalMeshComponent>(Object))
		{
			Candidates.SkeletalMeshes.AddUnique(TWeakObjectPtr<USkeletalMeshComponent>(Mesh));
			if (bTrackCrowbars && IsMobileCrowbarMesh(*Mesh))
			{
				Candidates.CrowbarMeshes.AddUnique(Mesh);
			}
		}
#endif
		if (UClass* Class = Cast<UClass>(Object)) { AddPinpadClass(Class); }
		if (UUserWidget* Widget = Cast<UUserWidget>(Object))
		{
			// Match the original exact classes, once after construction, without
			// loading a class/package just to discover an unopened interface.
			const FString ClassPath = Widget->GetClass()->GetPathName();
			if (ClassPath == TEXT("/Game/umg/interfaces/ui_telescope.ui_telescope_C")) { Candidates.TelescopeWidgets.AddUnique(Widget); }
			else if (ClassPath == TEXT("/Game/umg/interfaces/ui_UI.ui_UI_C")) { Candidates.HudWidgets.AddUnique(Widget); }
			else if (ClassPath == TEXT("/Game/umg/interfaces/ui_settings.ui_settings_C")) { Candidates.SettingsWidgets.AddUnique(Widget); }
			else if (ClassPath == TEXT("/Game/umg/components/uicomp_settingsSlot.uicomp_settingsSlot_C")) { Candidates.SettingsRows.AddUnique(Widget); }
			else if (ClassPath == TEXT("/Game/umg/interfaces/ui_menu.ui_menu_C")) { Candidates.MenuWidgets.AddUnique(Widget); }
#if PLATFORM_ANDROID
			const FString ClassName = Widget->GetClass()->GetName();
			if (ClassName.StartsWith(TEXT("ui_UI"))) { Candidates.HoverRoots.AddUnique(Widget); }
			else if (ClassName.StartsWith(TEXT("ui_hovertext"))) { Candidates.HoverTextWidgets.AddUnique(Widget); }
#endif
		}
		return true;
	}
	void AddSeed(UObject* Object)
	{
		if (!TryAdd(Object)) { DeferredIndices.Add(Object->GetUniqueID()); }
	}
	template<typename T> static void Prune(TArray<TWeakObjectPtr<T>>& List)
	{
		List.RemoveAllSwap([](const TWeakObjectPtr<T>& Item) { return !Item.IsValid(); }, false);
	}
	bool TryIndex(int32 Index)
	{
		FUObjectItem* Item = GUObjectArray.IndexToObject(Index);
		if (!Item || !Item->Object || Item->IsUnreachable() || Item->IsPendingKill()) { return true; }
		return TryAdd(static_cast<UObject*>(Item->Object));
	}
	void Refresh()
	{
		if (!IsInGameThread() || IsGarbageCollecting() || !UObjectInitialized()) { return; }
		const bool bMaintenanceDue = !bSeeded || LastMaintenanceFrame != GFrameCounter;
		if (!bMaintenanceDue && DeferredIndices.Num() == 0 && QueuedCount.GetValue() == 0) { return; }
		FMobilePerfScope Perf(EMobilePerfScope::CandidateRegistry);
		if (!bSeeded)
		{
			// Existing objects predate listener registration. Exactly one seed,
			// not a scan on every frame/map. Later objects arrive by index.
			for (TObjectIterator<UCameraComponent> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<UPostProcessComponent> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<APostProcessVolume> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<USceneCaptureComponent2D> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<ULocalLightComponent> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<APlayerCameraManager> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<URetainerBox> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<UUserWidget> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<UClass> It; It; ++It) { AddSeed(*It); }
			for (TObjectIterator<ULandscapeComponent> It; It; ++It) { AddSeed(*It); }
#if PLATFORM_ANDROID
			for (TObjectIterator<USkeletalMeshComponent> It; It; ++It) { AddSeed(*It); }
#endif
			bSeeded = true;
		}
		for (auto It = DeferredIndices.CreateIterator(); It; ++It)
		{
			if (TryIndex(*It)) { It.RemoveCurrent(); }
		}
		int32 Index;
		// Finite snapshot: async loading must not keep this frame draining forever.
		const int32 Count = QueuedCount.GetValue();
		for (int32 N = 0; N < Count && CreatedIndices.Dequeue(Index); ++N)
		{
			QueuedCount.Decrement();
			if (!TryIndex(Index)) { DeferredIndices.Add(Index); }
		}
		if (bMaintenanceDue)
		{
			LastMaintenanceFrame = GFrameCounter;
			PruneWeakCandidates();
		}
		UpdateCounters();
	}
	void PruneWeakCandidates()
	{
		Prune(Candidates.Cameras); Prune(Candidates.Components); Prune(Candidates.Volumes);
		Prune(Candidates.Captures); Prune(Candidates.LocalLights); Prune(Candidates.Managers); Prune(Candidates.Retainers);
#if PLATFORM_ANDROID
		if (bTrackWorldWidgets) { Prune(Candidates.WorldWidgets); }
		if (bTrackCrowbars) { Prune(Candidates.CrowbarMeshes); }
		Prune(Candidates.SkeletalMeshes);
#endif
		Prune(Candidates.TelescopeWidgets); Prune(Candidates.HudWidgets);
		Prune(Candidates.SettingsWidgets); Prune(Candidates.SettingsRows); Prune(Candidates.MenuWidgets);
#if PLATFORM_ANDROID
		Prune(Candidates.HoverRoots); Prune(Candidates.HoverTextWidgets);
#endif
		Prune(Candidates.PinpadActorClasses);
		Prune(Candidates.LandscapeComponents);
	}
	void UpdateCounters()
	{
		SetMobilePerfCounter(EMobilePerfCounter::QueuedObjects, QueuedCount.GetValue());
		SetMobilePerfCounter(EMobilePerfCounter::DeferredObjects, DeferredIndices.Num());
		SetMobilePerfCounter(EMobilePerfCounter::Cameras, Candidates.Cameras.Num());
		SetMobilePerfCounter(EMobilePerfCounter::PostProcessComponents, Candidates.Components.Num());
		SetMobilePerfCounter(EMobilePerfCounter::PostProcessVolumes, Candidates.Volumes.Num());
		SetMobilePerfCounter(EMobilePerfCounter::SceneCaptures, Candidates.Captures.Num());
		SetMobilePerfCounter(EMobilePerfCounter::CameraManagers, Candidates.Managers.Num());
		SetMobilePerfCounter(EMobilePerfCounter::Retainers, Candidates.Retainers.Num());
	}
};
FRenderCandidateRegistry Registry;
}

void InitializeMobileRenderCandidates()
{
	if (!Registry.bRegistered && UObjectInitialized())
	{
		GUObjectArray.AddUObjectCreateListener(&Registry);
		Registry.bRegistered = true;
	}
}

void ShutdownMobileRenderCandidates()
{
	if (Registry.bRegistered)
	{
		GUObjectArray.RemoveUObjectCreateListener(&Registry);
		Registry.bRegistered = false;
	}
	Registry.Candidates = FMobileRenderCandidates();
	Registry.DeferredIndices.Empty();
	Registry.PendingBodySetups.Empty();
	Registry.PendingTextures2D.Empty();
	Registry.PendingRenderTargets.Empty();
	Registry.bSeededBodySetups = false;
	Registry.bSeededTextures2D = false;
	Registry.bSeededRenderTargets = false;
	int32 Index;
	while (Registry.CreatedIndices.Dequeue(Index)) {}
	Registry.QueuedCount.Reset();
	Registry.bSeeded = false;
#if PLATFORM_ANDROID
	Registry.bTrackCrowbars = false;
	Registry.bTrackWorldWidgets = false;
#endif
}

const FMobileRenderCandidates& GetMobileRenderCandidates()
{
	Registry.Refresh();
	return Registry.Candidates;
}

#if PLATFORM_ANDROID
bool IsMobileCrowbarMesh(const USkeletalMeshComponent& Mesh)
{
	static const FName CrowbarMeshName(TEXT("sk_crowbar"));
	const AActor* Owner = Mesh.GetOwner();
	return Mesh.GetFName() == CrowbarMeshName && Owner &&
		Owner->GetClass()->GetPathName() == TEXT("/Game/objects/misc/pryingCrowbar.pryingCrowbar_C");
}

void SetMobileBudgetCandidateDiscovery(bool bCrowbars, bool bWidgets)
{
	if (Registry.bTrackCrowbars != bCrowbars)
	{
		Registry.bTrackCrowbars = bCrowbars;
		Registry.Candidates.CrowbarMeshes.Reset();
		if (bCrowbars)
		{
			for (TObjectIterator<USkeletalMeshComponent> It; It; ++It) { Registry.AddSeed(*It); }
		}
	}
	if (Registry.bTrackWorldWidgets != bWidgets)
	{
		Registry.bTrackWorldWidgets = bWidgets;
		Registry.Candidates.WorldWidgets.Reset();
		if (bWidgets)
		{
			for (TObjectIterator<UWidgetComponent> It; It; ++It) { Registry.AddSeed(*It); }
		}
	}
}
#endif

TSet<TWeakObjectPtr<UBodySetup>> TakeMobileBodySetupsForRepair(bool bRescanLoaded)
{
	// World delegates can run before OnPostEngineInit registers the listener.
	InitializeMobileRenderCandidates();
	Registry.Refresh();
	if (!Registry.bSeededBodySetups || bRescanLoaded)
	{
		for (TObjectIterator<UBodySetup> It; It; ++It) { Registry.AddSeed(*It); }
		Registry.bSeededBodySetups = true;
	}
	return MoveTemp(Registry.PendingBodySetups);
}

void RetryMobileBodySetupRepair(UBodySetup* Body)
{
	Registry.PendingBodySetups.Add(Body);
}

TSet<TWeakObjectPtr<UTexture2D>> TakeMobileTextures2DForRepair(bool bRescanLoaded)
{
	InitializeMobileRenderCandidates();
	Registry.Refresh();
	if (!Registry.bSeededTextures2D || bRescanLoaded)
	{
		for (TObjectIterator<UTexture2D> It; It; ++It)
		{
			UTexture2D* Tex = *It;
			if (IsValid(Tex) && Tex->GetResource() == nullptr) { Registry.AddSeed(Tex); }
		}
		Registry.bSeededTextures2D = true;
	}
	return MoveTemp(Registry.PendingTextures2D);
}

TSet<TWeakObjectPtr<UTextureRenderTarget2D>> TakeMobileRenderTargetsForRepair(bool bRescanLoaded)
{
	InitializeMobileRenderCandidates();
	Registry.Refresh();
	if (!Registry.bSeededRenderTargets || bRescanLoaded)
	{
		for (TObjectIterator<UTextureRenderTarget2D> It; It; ++It)
		{
			UTextureRenderTarget2D* RT = *It;
			if (IsValid(RT) && RT->GetResource() == nullptr) { Registry.AddSeed(RT); }
		}
		Registry.bSeededRenderTargets = true;
	}
	return MoveTemp(Registry.PendingRenderTargets);
}
