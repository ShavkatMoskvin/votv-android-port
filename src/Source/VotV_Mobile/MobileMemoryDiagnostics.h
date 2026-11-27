#pragma once

#include "HAL/PlatformMemory.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Engine/Texture.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Serialization/ArchiveCountMem.h"
#include "UObject/UObjectIterator.h"

#if PLATFORM_ANDROID
#include <android/log.h>
#endif

// Small, logcat-visible checkpoints for Shipping. The samples are process
// memory and the configured streaming budget, without an object or RHI dump.
inline void LogMobileMemoryCheckpoint(const char* Stage, const TCHAR* Map, uint32 TravelId, double MapAgeSeconds = -1.0)
{
#if PLATFORM_ANDROID
	if (!IsInGameThread()) { return; }
	const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
	const IConsoleVariable* Pool = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.PoolSize"));
	constexpr uint64 MiB = 1024 * 1024;
	__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
		"MOBILE_MEMORY_CHECKPOINT: travel=%u stage=%s map=%s clockSec=%.3f mapAgeSec=%.3f rssMiB=%llu peakRssMiB=%llu availableMiB=%llu poolCVarMiB=%d",
		TravelId, Stage, TCHAR_TO_UTF8(Map), FPlatformTime::Seconds(), MapAgeSeconds,
		static_cast<unsigned long long>(Stats.UsedPhysical / MiB),
		static_cast<unsigned long long>(Stats.PeakUsedPhysical / MiB),
		static_cast<unsigned long long>(Stats.AvailablePhysical / MiB), Pool ? Pool->GetInt() : -1);
#endif
}

inline bool HasDetailedMobileDiagnostics()
{
#if PLATFORM_ANDROID && !UE_BUILD_SHIPPING
	static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics"));
	return bEnabled;
#else
	return false;
#endif
}

// Development-only snapshots of already loaded objects. No asset is loaded,
// collected or released here. Heap and resource estimates stay separate because
// resource estimates can include GPU memory and need not equal process RSS.
inline void LogMobileMemorySnapshot(const TCHAR* Stage)
{
#if PLATFORM_ANDROID && !UE_BUILD_SHIPPING
	if (!IsInGameThread()) { return; }
	const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
	constexpr double MB = 1024.0 * 1024.0;
	if (!HasDetailedMobileDiagnostics())
	{
		UE_LOG(LogTemp, Display, TEXT("MOBILE_MEMORY_SNAPSHOT: stage=%s processMB=%.1f availableMB=%.1f"),
			Stage, Stats.UsedPhysical / MB, Stats.AvailablePhysical / MB);
		return;
	}
	struct FEntry
	{
		UObject* Object = nullptr;
		uint64 Heap = 0;
		uint64 Resource = 0;
		int32 Count = 0;
	};
	TMap<UClass*, FEntry> Classes;
	TArray<FEntry> Largest;
	uint64 Heap = 0, Resource = 0;
	int32 Count = 0;
	const EObjectFlags Skip = RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_BeginDestroyed | RF_FinishDestroyed;
	for (TObjectIterator<UObject> It; It; ++It)
	{
		UObject* Object = *It;
		if (!IsValid(Object) || Object->IsUnreachable() || Object->HasAnyFlags(Skip)) { continue; }
		FArchiveCountMem Counter(Object);
		const uint64 ObjectHeap = Counter.GetMax();
		// Unpatched cooked Windows textures may have zero mobile mips and no
		// resource. Do not ask the RHI to size an invalid pixel format.
		const UTexture* Texture = Cast<UTexture>(Object);
		const uint64 ObjectResource = Texture && !Texture->Resource ? 0 : Object->GetResourceSizeBytes(EResourceSizeMode::Exclusive);
		FEntry& Class = Classes.FindOrAdd(Object->GetClass());
		Class.Object = Object->GetClass();
		Class.Heap += ObjectHeap;
		Class.Resource += ObjectResource;
		++Class.Count;
		Heap += ObjectHeap; Resource += ObjectResource; ++Count;
		if (ObjectHeap + ObjectResource >= 1024 * 1024)
		{
			Largest.Add({Object, ObjectHeap, ObjectResource, 1});
		}
	}
	TArray<FEntry> SortedClasses;
	Classes.GenerateValueArray(SortedClasses);
	auto BySize = [](const FEntry& A, const FEntry& B) { return A.Heap + A.Resource > B.Heap + B.Resource; };
	SortedClasses.Sort(BySize);
	Largest.Sort(BySize);
	UE_LOG(LogTemp, Display, TEXT("MOBILE_MEMORY_SNAPSHOT: stage=%s processMB=%.1f availableMB=%.1f objects=%d objectHeapMB=%.1f resourceEstimateMB=%.1f"),
		Stage, Stats.UsedPhysical / MB, Stats.AvailablePhysical / MB, Count, Heap / MB, Resource / MB);
	for (int32 Index = 0; Index < FMath::Min(12, SortedClasses.Num()); ++Index)
	{
		const FEntry& Entry = SortedClasses[Index];
		UE_LOG(LogTemp, Display, TEXT("MOBILE_MEMORY_CLASS: stage=%s class=%s count=%d heapMB=%.1f resourceEstimateMB=%.1f"),
			Stage, *Entry.Object->GetPathName(), Entry.Count, Entry.Heap / MB, Entry.Resource / MB);
	}
	for (int32 Index = 0; Index < FMath::Min(16, Largest.Num()); ++Index)
	{
		const FEntry& Entry = Largest[Index];
		UE_LOG(LogTemp, Display, TEXT("MOBILE_MEMORY_OBJECT: stage=%s object=%s heapMB=%.1f resourceEstimateMB=%.1f"),
			Stage, *Entry.Object->GetPathName(), Entry.Heap / MB, Entry.Resource / MB);
	}
#endif
}
