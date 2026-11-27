#pragma once
#include "CoreMinimal.h"

class UWorld;

enum class EMobilePerfScope : uint8
{
	WorldAdapter, GraphicsBudget, SignalCache, CandidateRegistry,
	AssetCompatibility, PhysicsRepair, TextureRepair, LandscapeRepair,
	RenderGuard, HoverPre, HoverPost, TouchAdapter,
	TelescopeDiscovery, PinpadDiscovery, HudRefresh, Count
};

enum class EMobilePerfCounter : uint8
{
	QueuedObjects, DeferredObjects, Cameras, PostProcessComponents,
	PostProcessVolumes, SceneCaptures, CameraManagers, Retainers, Count
};

// Opt-in measurement only. Times are inclusive and nested scopes overlap.
// No UObject ownership, render settings changes or per-frame file writes.
class FMobilePerfScope
{
public:
	explicit FMobilePerfScope(EMobilePerfScope InScope);
	~FMobilePerfScope();
	FMobilePerfScope(const FMobilePerfScope&) = delete;
	FMobilePerfScope& operator=(const FMobilePerfScope&) = delete;
private:
	EMobilePerfScope Scope;
	double Started = 0;
	uint32 Generation = 0;
};

void SetMobilePerfCounter(EMobilePerfCounter Counter, int32 Value);
void TickMobilePerfProbe(UWorld* World);
void MarkMobilePerfMapTransition(const FString& Map);
void StopMobilePerfProbe(const TCHAR* Reason);
