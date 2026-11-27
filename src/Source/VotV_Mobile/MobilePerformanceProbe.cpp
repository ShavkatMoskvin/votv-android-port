#include "MobilePerformanceProbe.h"
#include "ContentStreaming.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformProcess.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "RenderCore.h"
#include "RenderTargetPool.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/UObjectArray.h"
#if PLATFORM_ANDROID
#include <time.h>
#endif

namespace
{
TAutoConsoleVariable<int32> CVarEnabled(TEXT("votv.MobilePerf"), 0,
	TEXT("Opt-in bounded native/frame/streaming measurements. 1 starts a capture; 0 stops it."));
TAutoConsoleVariable<int32> CVarSeconds(TEXT("votv.MobilePerf.Seconds"), 180,
	TEXT("Maximum capture duration (15..600 seconds). Does not change game settings."));
constexpr int32 MaxSamples = 2048;
constexpr double WindowSeconds = 5.0;
const TCHAR* ScopeNames[] = { TEXT("worldAdapter"), TEXT("graphicsBudget"), TEXT("signalCache"), TEXT("candidateRegistry"),
	TEXT("assetCompatibility"), TEXT("physicsRepair"), TEXT("textureRepair"), TEXT("landscapeRepair"),
	TEXT("renderGuard"), TEXT("hoverPre"), TEXT("hoverPost"), TEXT("touchAdapter"),
	TEXT("telescopeDiscovery"), TEXT("pinpadDiscovery"), TEXT("hudRefresh") };
const TCHAR* CounterNames[] = { TEXT("queuedObjects"), TEXT("deferredObjects"), TEXT("cameras"), TEXT("postProcessComponents"),
	TEXT("postProcessVolumes"), TEXT("sceneCaptures"), TEXT("cameraManagers"), TEXT("retainers") };
static_assert(UE_ARRAY_COUNT(ScopeNames) == int32(EMobilePerfScope::Count), "Scope names must match enum");
static_assert(UE_ARRAY_COUNT(CounterNames) == int32(EMobilePerfCounter::Count), "Counter names must match enum");

struct FTiming
{
	uint32 Count = 0;
	double Total = 0, Maximum = 0;
	TArray<double> Samples;
	void Add(double Value)
	{
		++Count; Total += Value; Maximum = FMath::Max(Maximum, Value);
		if (Samples.Num() < MaxSamples) { Samples.Add(Value); }
	}
	TSharedRef<FJsonObject> Json() const
	{
		TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
		Result->SetNumberField(TEXT("samples"), Count);
		Result->SetNumberField(TEXT("meanMs"), Count ? Total / Count : 0);
		Result->SetNumberField(TEXT("maxMs"), Maximum);
		Result->SetNumberField(TEXT("percentileSamples"), Samples.Num());
		if (Samples.Num())
		{
			TArray<double> Sorted = Samples; Sorted.Sort();
			Result->SetNumberField(TEXT("p95Ms"), Sorted[FMath::Clamp(FMath::CeilToInt(Sorted.Num() * 0.95) - 1, 0, Sorted.Num() - 1)]);
		}
		return Result;
	}
};
struct FScopeTiming { uint32 Calls = 0; double TotalMs = 0, MaxCallMs = 0; };
struct FCounter { int32 Last = 0, Maximum = 0; bool bSeen = false; };
bool bActive = false, bFileErrorReported = false;
uint32 CaptureGeneration = 0, Window = 0;
uint64 LastFrame = MAX_uint64;
double StartedAt = 0, Deadline = 0, WindowAt = 0, PreviousFrameAt = 0;
double PreviousGameThreadCpuMs = -1.0;
FString FilePath, WorldLabel;
TWeakObjectPtr<UWorld> ObservedWorld;
FTiming FrameIntervals, Game, Render, RHIThread, GPU, Present;
FTiming GameThreadCpu, GameThreadOffCpu;
FScopeTiming Scopes[int32(EMobilePerfScope::Count)];
FCounter Counters[int32(EMobilePerfCounter::Count)];

bool IsActive() { return bActive && CVarEnabled.GetValueOnGameThread() != 0; }
double ReadCurrentThreadCpuMs()
{
#if PLATFORM_ANDROID
	timespec Sample = {};
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &Sample) == 0)
	{
		return double(Sample.tv_sec) * 1000.0 + double(Sample.tv_nsec) / 1.0e6;
	}
#endif
	return -1.0;
}
void ResetWindow(double Now)
{
	WindowAt = Now;
	FrameIntervals = FTiming(); Game = FTiming(); Render = FTiming();
	RHIThread = FTiming(); GPU = FTiming(); Present = FTiming();
	GameThreadCpu = FTiming(); GameThreadOffCpu = FTiming();
	for (FScopeTiming& Item : Scopes) { Item = FScopeTiming(); }
	for (FCounter& Item : Counters) { Item = FCounter(); }
}
double ReadCVar(const TCHAR* Name)
{
	IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name);
	return Var ? Var->GetFloat() : -1;
}
void Emit(const TCHAR* Reason)
{
	const double Now = FPlatformTime::Seconds();
	const uint32 WindowIndex = Window;
	TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
	Out->SetNumberField(TEXT("schemaVersion"), 1);
	Out->SetNumberField(TEXT("window"), Window++);
	Out->SetStringField(TEXT("utc"), FDateTime::UtcNow().ToIso8601());
	Out->SetStringField(TEXT("reason"), Reason);
	Out->SetStringField(TEXT("world"), WorldLabel);
	Out->SetNumberField(TEXT("captureSeconds"), Now - StartedAt);
	Out->SetNumberField(TEXT("windowSeconds"), Now - WindowAt);
	Out->SetBoolField(TEXT("inclusiveScopeTimesOverlap"), true);
	Out->SetStringField(TEXT("timingSource"), TEXT("engine cycle counters and game-frame wall intervals; asynchronous counters may refer to preceding frames; not SurfaceFlinger presented FPS"));
	Out->SetStringField(TEXT("percentileSampling"), TEXT("first at most 2048 samples per 5-second window"));
	Out->SetObjectField(TEXT("gameFrameInterval"), FrameIntervals.Json());
	Out->SetObjectField(TEXT("gameThread"), Game.Json());
	Out->SetObjectField(TEXT("gameThreadCpu"), GameThreadCpu.Json());
	Out->SetObjectField(TEXT("gameThreadOffCpu"), GameThreadOffCpu.Json());
	Out->SetStringField(TEXT("cpuTimingSource"), TEXT("Android CLOCK_THREAD_CPUTIME_ID between paired game-thread samples; off-CPU includes waits, sleep and scheduler delays"));
	Out->SetObjectField(TEXT("renderThread"), Render.Json());
	Out->SetObjectField(TEXT("rhiThread"), RHIThread.Json());
	Out->SetObjectField(TEXT("gpu"), GPU.Json());
	Out->SetBoolField(TEXT("gpuTimingAvailable"), GPU.Count > 0);
	Out->SetObjectField(TEXT("swapPresentCall"), Present.Json());
	Out->SetNumberField(TEXT("requestedFps"), ReadCVar(TEXT("t.MaxFPS")));
	Out->SetNumberField(TEXT("scenePercentage"), ReadCVar(TEXT("r.ScreenPercentage")));
	Out->SetNumberField(TEXT("syncInterval"), ReadCVar(TEXT("rhi.SyncInterval")));
	Out->SetNumberField(TEXT("materialQuality"), ReadCVar(TEXT("r.MaterialQualityLevel")));
	// Array slots are a high-water allocation measure, not live object count.
	Out->SetNumberField(TEXT("objectArraySlots"), GUObjectArray.GetObjectArrayNum());
	const FPlatformMemoryStats Memory = FPlatformMemory::GetStats();
	Out->SetNumberField(TEXT("processPhysicalMB"), double(Memory.UsedPhysical) / (1024 * 1024));
	Out->SetNumberField(TEXT("systemAvailablePhysicalMB"), double(Memory.AvailablePhysical) / (1024 * 1024));
	IStreamingManager& Manager = IStreamingManager::Get();
	Out->SetNumberField(TEXT("wantingResources"), Manager.GetNumWantingResources());
	if (IStreamingManager::Get().IsTextureStreamingEnabled())
	{
		const IRenderAssetStreamingManager& Assets = IStreamingManager::Get().GetRenderAssetStreamingManager();
		Out->SetNumberField(TEXT("streamingPoolMB"), double(Assets.GetPoolSize()) / (1024 * 1024));
		Out->SetNumberField(TEXT("streamingRequiredMB"), double(Assets.GetRequiredPoolSize()) / (1024 * 1024));
		Out->SetNumberField(TEXT("streamingOverBudgetMB"), double(Assets.GetMemoryOverBudget()) / (1024 * 1024));
	}
	TSharedRef<FJsonObject> ScopeData = MakeShared<FJsonObject>();
	for (int32 Index = 0; Index < int32(EMobilePerfScope::Count); ++Index)
	{
		const FScopeTiming& Value = Scopes[Index];
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetNumberField(TEXT("calls"), Value.Calls);
		Item->SetNumberField(TEXT("totalMs"), Value.TotalMs);
		Item->SetNumberField(TEXT("maxCallMs"), Value.MaxCallMs);
		ScopeData->SetObjectField(ScopeNames[Index], Item);
	}
	Out->SetObjectField(TEXT("nativeScopes"), ScopeData);
	TSharedRef<FJsonObject> CounterData = MakeShared<FJsonObject>();
	for (int32 Index = 0; Index < int32(EMobilePerfCounter::Count); ++Index)
	{
		if (!Counters[Index].bSeen) { continue; }
		TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
		Item->SetNumberField(TEXT("last"), Counters[Index].Last);
		Item->SetNumberField(TEXT("max"), Counters[Index].Maximum);
		CounterData->SetObjectField(CounterNames[Index], Item);
	}
	Out->SetObjectField(TEXT("registry"), CounterData);
	FString Line;
	FJsonSerializer::Serialize(Out, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Line));
	if (!FFileHelper::SaveStringToFile(Line + TEXT("\n"), *FilePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
		&IFileManager::Get(), FILEWRITE_Append) && !bFileErrorReported)
	{
		bFileErrorReported = true;
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_PERF_FILE_FAILED: %s; window records remain in engine log"), *FilePath);
	}
	UE_LOG(LogTemp, Display, TEXT("MOBILE_PERF_JSON: %s"), *Line);
	if (GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
	{
		// Sample on the render thread. No flush and no change to residency.
		const uint32 CaptureId = CaptureGeneration;
		ENQUEUE_RENDER_COMMAND(VotVMobilePerfRenderPool)(
			[CaptureId, WindowIndex](FRHICommandListImmediate&)
			{
				uint32 Count = 0, AllocatedKiB = 0, UsedKiB = 0;
				GRenderTargetPool.GetStats(Count, AllocatedKiB, UsedKiB);
				UE_LOG(LogTemp, Display, TEXT("MOBILE_RENDER_POOL: capture=%u window=%u targets=%u allocatedKiB=%u usedKiB=%u"),
					CaptureId, WindowIndex, Count, AllocatedKiB, UsedKiB);
			});
	}
	ResetWindow(Now);
}
}

FMobilePerfScope::FMobilePerfScope(EMobilePerfScope InScope) : Scope(InScope)
{
	if (IsInGameThread() && IsActive()) { Generation = CaptureGeneration; Started = FPlatformTime::Seconds(); }
}
FMobilePerfScope::~FMobilePerfScope()
{
	if (Started && bActive && Generation == CaptureGeneration)
	{
		FScopeTiming& Value = Scopes[int32(Scope)];
		const double Ms = (FPlatformTime::Seconds() - Started) * 1000;
		++Value.Calls; Value.TotalMs += Ms; Value.MaxCallMs = FMath::Max(Value.MaxCallMs, Ms);
	}
}
void SetMobilePerfCounter(EMobilePerfCounter Counter, int32 Value)
{
	if (!IsInGameThread() || !IsActive()) { return; }
	FCounter& Item = Counters[int32(Counter)];
	Item.bSeen = true; Item.Last = Value; Item.Maximum = FMath::Max(Item.Maximum, Value);
}
void TickMobilePerfProbe(UWorld* World)
{
	if (!IsInGameThread()) { return; }
	if (!CVarEnabled.GetValueOnGameThread())
	{
		if (bActive) { StopMobilePerfProbe(TEXT("disabled")); }
		return;
	}
	if (LastFrame == GFrameCounter) { return; }
	LastFrame = GFrameCounter;
	const double Now = FPlatformTime::Seconds();
	if (!bActive)
	{
		bActive = true; bFileErrorReported = false; ++CaptureGeneration; Window = 0;
		StartedAt = Now; Deadline = Now + FMath::Clamp(CVarSeconds.GetValueOnGameThread(), 15, 600);
		PreviousFrameAt = 0; PreviousGameThreadCpuMs = -1.0; ObservedWorld = World;
		WorldLabel = IsValid(World) ? World->GetPathName() : TEXT("none"); ResetWindow(Now);
		const FString Directory = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Diagnostics"));
		IFileManager::Get().MakeDirectory(*Directory, true);
		FilePath = FPaths::Combine(Directory, FString::Printf(TEXT("mobile-perf-%s-%u.jsonl"),
			*FDateTime::UtcNow().ToString(TEXT("%Y%m%d-%H%M%S")), FPlatformProcess::GetCurrentProcessId()));
		UE_LOG(LogTemp, Display, TEXT("MOBILE_PERF_START: seconds=%.0f file=%s settingsUnchanged=1"), Deadline - Now, *FilePath);
	}
	if (World != ObservedWorld.Get())
	{
		Emit(TEXT("world_changed")); ObservedWorld = World;
		WorldLabel = IsValid(World) ? World->GetPathName() : TEXT("none"); PreviousFrameAt = 0; PreviousGameThreadCpuMs = -1.0;
	}
	// The thread counter excludes time blocked on render work and time descheduled.
	const double SampleAt = FPlatformTime::Seconds();
	const double CpuMs = ReadCurrentThreadCpuMs();
	if (PreviousFrameAt > 0)
	{
		const double ElapsedMs = (SampleAt - PreviousFrameAt) * 1000.0;
		FrameIntervals.Add(ElapsedMs);
		if (PreviousGameThreadCpuMs >= 0.0 && CpuMs >= PreviousGameThreadCpuMs)
		{
			const double ActiveMs = CpuMs - PreviousGameThreadCpuMs;
			GameThreadCpu.Add(ActiveMs);
			GameThreadOffCpu.Add(FMath::Max(0.0, ElapsedMs - ActiveMs));
		}
	}
	PreviousFrameAt = SampleAt;
	PreviousGameThreadCpuMs = CpuMs;
	Game.Add(FPlatformTime::ToMilliseconds(GGameThreadTime));
	Render.Add(FPlatformTime::ToMilliseconds(GRenderThreadTime));
	RHIThread.Add(FPlatformTime::ToMilliseconds(GRHIThreadTime));
	Present.Add(FPlatformTime::ToMilliseconds(GSwapBufferTime));
	const uint32 GPUCycles = RHIGetGPUFrameCycles(0);
	if (GPUCycles) { GPU.Add(FPlatformTime::ToMilliseconds(GPUCycles)); }
	if (Now >= Deadline) { StopMobilePerfProbe(TEXT("duration_reached")); }
	else if (Now - WindowAt >= WindowSeconds) { Emit(TEXT("window")); }
}
void MarkMobilePerfMapTransition(const FString& Map)
{
	if (IsInGameThread() && bActive)
	{
		Emit(TEXT("map_transition")); WorldLabel = Map; ObservedWorld.Reset(); PreviousFrameAt = 0; PreviousGameThreadCpuMs = -1.0;
	}
}
void StopMobilePerfProbe(const TCHAR* Reason)
{
	if (!IsInGameThread()) { return; }
	if (bActive) { Emit(Reason); UE_LOG(LogTemp, Display, TEXT("MOBILE_PERF_STOP: reason=%s file=%s"), Reason, *FilePath); }
	bActive = false; PreviousFrameAt = 0; PreviousGameThreadCpuMs = -1.0; LastFrame = MAX_uint64;
	CVarEnabled.AsVariable()->Set(0, ECVF_SetByConsole);
}
