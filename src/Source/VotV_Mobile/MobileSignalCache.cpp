#include "MobileSignalCache.h"
#include "MobilePerformanceProbe.h"
#include "AudioAnalyzerNRT.h"
#include "Async/Async.h"
#include "ConstantQNRT.h"
#include "ConstantQNRTFactory.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/CriticalSection.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFilemanager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/UnrealMemory.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Misc/Compression.h"
#include "Misc/Crc.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/ObjectKey.h"
#include "UObject/Stack.h"
#include "UObject/UObjectArray.h"

#if PLATFORM_ANDROID
namespace
{
TAutoConsoleVariable<int32> Enabled(TEXT("votv.SignalCache"), 1, TEXT("Lossless cache of original ConstantQNRT payloads."));
TAutoConsoleVariable<int32> Budget(TEXT("votv.SignalCacheResidentMB"), 8, TEXT("Target decoded ConstantQNRT payload budget; active requests are retained."));

struct FSignalEntry
{
	TWeakObjectPtr<UConstantQNRT> Object;
	FString DebugPath;
	// Fallback used only if opening/writing the backing file on flash fails.
	TArray<uint8> CompressedFallback;
	int64 DiskOffset = 0;
	int32 CompressedSize = 0;
	int32 RawSize = 0;
	uint32 PayloadCrc32 = 0;
	double LastUsed = 0;
	bool Resident = true;
	bool ByteDelta = false;
	bool StoredOnDisk = false;
};

struct FSignalScratch
{
	TArray<uint8> Raw;
	TArray<uint8> Compressed;
	TArray<uint8> Transformed;
	TArray<uint8> EmptyBytes;

	void Release()
	{
		Raw.Empty();
		Compressed.Empty();
		Transformed.Empty();
		EmptyBytes.Empty();
	}

	void ReleaseIfLarge()
	{
		constexpr SIZE_T MaxRetainedBytes = 4 * 1024 * 1024;
		if (Raw.GetAllocatedSize() + Compressed.GetAllocatedSize() + Transformed.GetAllocatedSize() > MaxRetainedBytes)
		{
			Release();
		}
	}
};

FCriticalSection SignalCacheMutex;
TMap<FObjectKey, FSignalEntry> Entries;
TSet<FObjectKey> Skipped;
FSignalScratch Scratch;
TUniquePtr<IFileHandle> DiskHandle;
FString CacheFilePath;
int32 DiskWriteErrors = 0;
bool bDiskWriteDisabled = false;
FNativeFuncPtr OriginalRaw = nullptr, OriginalNormalized = nullptr, OriginalLoad = nullptr;
UFunction* RawFunction = nullptr;
UFunction* NormalizedFunction = nullptr;
UFunction* LoadFunction = nullptr;
double NextScan = 0;
int32 Restores = 0;
int32 SmallResults = 0, PoorRatios = 0, CodecFailures = 0;

using FSignalResultPtr = TSharedPtr<Audio::FConstantQNRTResult, ESPMode::ThreadSafe>;
enum class EPreparedStatus { Ready, TooSmall, PoorRatio, CodecFailure };
struct FPreparedSignal
{
	FSignalEntry Entry;
	FSignalResultPtr Result;
	EPreparedStatus Status = EPreparedStatus::CodecFailure;
	bool bDiskWriteFailed = false;
};

using FPreparedSignalPtr = TSharedPtr<FPreparedSignal, ESPMode::ThreadSafe>;
constexpr int32 MaxConcurrentSignalJobs = 3;
struct FPendingSignalJob
{
	TWeakObjectPtr<UConstantQNRT> Object;
	FObjectKey Key;
	TFuture<FPreparedSignalPtr> Future;
};
TArray<FPendingSignalJob> PendingJobs;
FCriticalSection SignalDiskWriteMutex;
TArray<FObjectKey> CompressionQueue;
TSet<FObjectKey> QueuedSignals;
int32 SignalDiscoveryIndex = 0;
int32 SignalDiscoveryEnd = 0;
double NextDiscoveryPass = 0.0;

// Reversible byte-plane delta: exploit adjacent float bytes without quantizing
// the original analysis. The serialized result is restored byte for byte.
void TransformBytes(const TArray<uint8>& Input, TArray<uint8>& Output, bool Decode)
{
	Output.SetNumUninitialized(Input.Num(), false);
	const int32 Words = Input.Num() / 4;
	for (int32 Lane = 0; Lane < 4; ++Lane)
	{
		uint8 Previous = 0;
		for (int32 Index = 0; Index < Words; ++Index)
		{
			if (Decode)
			{
				Previous ^= Input[Lane * Words + Index];
				Output[Index * 4 + Lane] = Previous;
			}
			else
			{
				const uint8 Current = Input[Index * 4 + Lane];
				Output[Lane * Words + Index] = Current ^ Previous;
				Previous = Current;
			}
		}
	}
	for (int32 Index = Words * 4; Index < Input.Num(); ++Index) { Output[Index] = Input[Index]; }
}

bool CompressBytes(const TArray<uint8>& Raw, TArray<uint8>& Compressed)
{
	int32 Size = FCompression::CompressMemoryBound(NAME_Zlib, Raw.Num(), COMPRESS_BiasSpeed);
	Compressed.SetNumUninitialized(Size, false);
	if (!FCompression::CompressMemory(NAME_Zlib, Compressed.GetData(), Size, Raw.GetData(), Raw.Num(), COMPRESS_BiasSpeed)) { return false; }
	Compressed.SetNum(Size, false);
	return true;
}

bool DecodeCompressed(const uint8* CompressedPtr, int32 CompressedLen, int32 ExpectedRawSize, bool bByteDelta, TArray<uint8>& OutRaw, TArray<uint8>& WorkBuffer)
{
	if (!CompressedPtr || CompressedLen <= 0 || ExpectedRawSize <= 0) { return false; }
	if (bByteDelta)
	{
		WorkBuffer.SetNumUninitialized(ExpectedRawSize, false);
		if (!FCompression::UncompressMemory(NAME_Zlib, WorkBuffer.GetData(), ExpectedRawSize, CompressedPtr, CompressedLen)) { return false; }
		TransformBytes(WorkBuffer, OutRaw, true);
	}
	else
	{
		OutRaw.SetNumUninitialized(ExpectedRawSize, false);
		if (!FCompression::UncompressMemory(NAME_Zlib, OutRaw.GetData(), ExpectedRawSize, CompressedPtr, CompressedLen)) { return false; }
	}
	return true;
}

bool ReadResult(Audio::FConstantQNRTResult& Result, const TArray<uint8>& Bytes)
{
	FMemoryReader Reader(Bytes, true);
	Result.Serialize(Reader);
	return !Reader.IsError() && Reader.Tell() == Bytes.Num();
}

void OpenDiskCacheLocked()
{
	DiskHandle.Reset();
	DiskWriteErrors = 0;
	bDiskWriteDisabled = false;
	CacheFilePath.Empty();

	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	const FString CacheDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SignalCache"));
	PlatformFile.CreateDirectoryTree(*CacheDir);

	// Purge stale cache files so each run/mounted pak verifies and writes fresh payloads.
	TArray<FString> StaleFiles;
	PlatformFile.IterateDirectory(*CacheDir, [&StaleFiles](const TCHAR* FilenameOrDirectory, bool bIsDirectory) -> bool
	{
		if (!bIsDirectory)
		{
			const FString Candidate(FilenameOrDirectory);
			if (Candidate.EndsWith(TEXT(".bin")))
			{
				StaleFiles.Add(Candidate);
			}
		}
		return true;
	});
	for (const FString& StaleFile : StaleFiles)
	{
		PlatformFile.DeleteFile(*StaleFile);
	}

	CacheFilePath = FPaths::Combine(CacheDir, TEXT("SignalCache_v1.bin"));
	DiskHandle.Reset(PlatformFile.OpenWrite(*CacheFilePath, /*bAppend=*/false, /*bAllowRead=*/true));
	if (!DiskHandle.IsValid())
	{
		bDiskWriteDisabled = true;
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_SIGNAL_CACHE_DISK_UNAVAILABLE: path=%s (falling back to RAM compressed store)"), *CacheFilePath);
	}
}

bool EnsureDiskBackingReadyLocked()
{
	return DiskHandle.IsValid() && !bDiskWriteDisabled;
}

bool RestoreLocked(FSignalEntry& Entry)
{
	UConstantQNRT* Object = Entry.Object.Get();
	if (!Object) { return false; }
	Entry.LastUsed = FPlatformTime::Seconds();
	if (Entry.Resident) { return true; }

	const uint8* CompressedPtr = nullptr;
	int32 CompressedLen = 0;
	if (Entry.StoredOnDisk)
	{
		if (!DiskHandle.IsValid() || Entry.CompressedSize <= 0)
		{
			UE_LOG(LogTemp, Fatal, TEXT("MOBILE_SIGNAL_CACHE_RESTORE_FAILED: missing disk handle for %s"), *Entry.DebugPath);
			return false;
		}
		Scratch.Compressed.SetNumUninitialized(Entry.CompressedSize, false);
		if (!DiskHandle->Seek(Entry.DiskOffset) || !DiskHandle->Read(Scratch.Compressed.GetData(), Entry.CompressedSize))
		{
			UE_LOG(LogTemp, Fatal, TEXT("MOBILE_SIGNAL_CACHE_RESTORE_FAILED: disk read error object=%s offset=%lld size=%d"),
				*Entry.DebugPath, (long long)Entry.DiskOffset, Entry.CompressedSize);
			return false;
		}
		CompressedPtr = Scratch.Compressed.GetData();
		CompressedLen = Entry.CompressedSize;
	}
	else
	{
		CompressedPtr = Entry.CompressedFallback.GetData();
		CompressedLen = Entry.CompressedFallback.Num();
	}

	const bool Decoded = DecodeCompressed(CompressedPtr, CompressedLen, Entry.RawSize, Entry.ByteDelta, Scratch.Raw, Scratch.Transformed);
	const bool CrcValid = Decoded && Scratch.Raw.Num() == Entry.RawSize &&
		FCrc::MemCrc32(Scratch.Raw.GetData(), Scratch.Raw.Num()) == Entry.PayloadCrc32;
	auto Result = Object->GetResult<Audio::FConstantQNRTResult>();
	if (!CrcValid || !Result.IsValid() || !ReadResult(*Result, Scratch.Raw))
	{
		// Do not execute the original getter against an empty analysis after a
		// cache failure: that would silently change the signal's gameplay data.
		UE_LOG(LogTemp, Fatal, TEXT("MOBILE_SIGNAL_CACHE_RESTORE_FAILED: %s decoded=%d crc=%d"), *Entry.DebugPath, Decoded ? 1 : 0, CrcValid ? 1 : 0);
		return false;
	}
	Scratch.ReleaseIfLarge();
	Entry.Resident = true;
	if (++Restores <= 8)
	{
		UE_LOG(LogTemp, Display, TEXT("MOBILE_SIGNAL_CACHE_RESTORE: object=%s bytes=%d disk=%d"),
			*Entry.DebugPath, Entry.RawSize, Entry.StoredOnDisk ? 1 : 0);
	}
	return true;
}

bool EvictLocked(FSignalEntry& Entry)
{
	UConstantQNRT* Object = Entry.Object.Get();
	if (!Object || !Entry.Resident) { return false; }
	auto Result = Object->GetResult<Audio::FConstantQNRTResult>();
	// The UObject owns one reference, this local variable the second. Never
	// mutate a result retained by another native consumer or worker.
	if (!Result.IsValid() || Result.GetSharedReferenceCount() != 2) { return false; }
	Audio::FConstantQNRTResult Empty;
	Empty.SetDurationInSeconds(Object->DurationInSeconds);
	Empty.SortChronologically();
	Scratch.EmptyBytes.Reset();
	FMemoryWriter Writer(Scratch.EmptyBytes, true);
	Empty.Serialize(Writer);
	if (!ReadResult(*Result, Scratch.EmptyBytes)) { return false; }
	Entry.Resident = false;
	return true;
}

void QueueSignal(UConstantQNRT* Object)
{
	if (!IsInGameThread() || !Enabled.GetValueOnGameThread() || !IsValid(Object) || Object->IsTemplate() ||
		Object->HasAnyFlags(RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_BeginDestroyed | RF_FinishDestroyed) ||
		!Object->GetPathName().StartsWith(TEXT("/Game/audio/effects/signals/"))) { return; }
	const FObjectKey Key(Object);
	if (Entries.Contains(Key) || Skipped.Contains(Key) || QueuedSignals.Contains(Key)) { return; }
	QueuedSignals.Add(Key);
	CompressionQueue.Add(Key);
}

void DiscoverSignals(double Now, double Deadline, int32 BatchSize = 2048)
{
	if (SignalDiscoveryIndex >= SignalDiscoveryEnd)
	{
		if (Now < NextDiscoveryPass) { return; }
		SignalDiscoveryIndex = 0;
		SignalDiscoveryEnd = GUObjectArray.GetObjectArrayNum();
		NextDiscoveryPass = Now + 1.0;
	}
	const int32 Stop = FMath::Min(SignalDiscoveryIndex + BatchSize, SignalDiscoveryEnd);
	while (SignalDiscoveryIndex < Stop && FPlatformTime::Seconds() < Deadline)
	{
		const FUObjectItem* Item = GUObjectArray.IndexToObject(SignalDiscoveryIndex++);
		if (!Item || !Item->Object || Item->IsUnreachable() || Item->IsPendingKill()) { continue; }
		UObject* Object = static_cast<UObject*>(Item->Object);
		if (!Object->HasAnyFlags(RF_NeedInitialization) && !Object->HasAnyInternalFlags(EInternalObjectFlags::AsyncLoading))
		{
			QueueSignal(Cast<UConstantQNRT>(Object));
		}
	}
}

FPreparedSignal PrepareSignal(FSignalResultPtr Result, const FString& DiskPath)
{
	// The worker pins only the engine's shared result, not the UObject. Saving
	// serializes immutable analysis data; the pin also excludes cache eviction.
	FPreparedSignal Work;
	Work.Result = MoveTemp(Result);
	TArray<uint8> Raw, Transformed, Verified;
	FMemoryWriter Writer(Raw, true);
	Work.Result->Serialize(Writer);
	if (Writer.IsError()) { return Work; }
	if (Raw.Num() < 64 * 1024) { Work.Status = EPreparedStatus::TooSmall; return Work; }

	FSignalEntry& Entry = Work.Entry;
	Entry.RawSize = Raw.Num();
	Entry.PayloadCrc32 = FCrc::MemCrc32(Raw.GetData(), Raw.Num());
	Entry.ByteDelta = true;
	TransformBytes(Raw, Transformed, false);
	TArray<uint8> Compressed;
	if (!CompressBytes(Transformed, Compressed)) { return Work; }
	if (int64(Compressed.Num()) * 100 >= int64(Entry.RawSize) * 95)
	{
		Work.Status = EPreparedStatus::PoorRatio;
		return Work;
	}

	Entry.CompressedSize = Compressed.Num();
	if (!DiskPath.IsEmpty())
	{
		TArray<uint8> Readback;
		Readback.SetNumUninitialized(Compressed.Num());
		int64 Offset = -1;
		bool bIoOk = false;
		{
			// Serialize flash append + readback across workers while keeping zlib compression parallel.
			FScopeLock DiskLock(&SignalDiskWriteMutex);
			IPlatformFile& Files = FPlatformFileManager::Get().GetPlatformFile();
			TUniquePtr<IFileHandle> WriterHandle(Files.OpenWrite(*DiskPath, true, true));
			Offset = WriterHandle ? WriterHandle->Tell() : -1;
			bIoOk = Offset >= 0 && WriterHandle->Write(Compressed.GetData(), Compressed.Num()) &&
				WriterHandle->Seek(Offset) && WriterHandle->Read(Readback.GetData(), Readback.Num());
		}
		if (bIoOk &&
			DecodeCompressed(Readback.GetData(), Readback.Num(), Entry.RawSize, true, Verified, Transformed) &&
			FMemory::Memcmp(Raw.GetData(), Verified.GetData(), Raw.Num()) == 0)
		{
			Entry.StoredOnDisk = true;
			Entry.DiskOffset = Offset;
		}
		else { Work.bDiskWriteFailed = true; }
	}
	if (!Entry.StoredOnDisk)
	{
		if (!DecodeCompressed(Compressed.GetData(), Compressed.Num(), Entry.RawSize, true, Verified, Transformed) ||
			FMemory::Memcmp(Raw.GetData(), Verified.GetData(), Raw.Num()) != 0) { return Work; }
		Entry.CompressedFallback = MoveTemp(Compressed);
		Entry.CompressedFallback.Shrink();
	}
	Work.Status = EPreparedStatus::Ready;
	return Work;
}

int32 CommitPreparedSignals()
{
	int32 Committed = 0;
	for (int32 Index = PendingJobs.Num() - 1; Index >= 0; --Index)
	{
		if (!PendingJobs[Index].Future.IsReady()) { continue; }
		FPendingSignalJob Job = MoveTemp(PendingJobs[Index]);
		PendingJobs.RemoveAtSwap(Index, 1, false);
		FPreparedSignal Prepared = MoveTemp(*Job.Future.Get());
		QueuedSignals.Remove(Job.Key);
		UConstantQNRT* Object = Job.Object.Get();
		if (Prepared.bDiskWriteFailed)
		{
			++DiskWriteErrors;
			bDiskWriteDisabled = true;
			UE_LOG(LogTemp, Warning, TEXT("MOBILE_SIGNAL_CACHE_DISK_WRITE_FAILED: new writes disabled; existing offsets retained"));
		}
		if (!Object || Object->GetResult<Audio::FConstantQNRTResult>() != Prepared.Result) { continue; }
		if (Prepared.Status != EPreparedStatus::Ready)
		{
			if (Prepared.Status == EPreparedStatus::TooSmall) { ++SmallResults; }
			else if (Prepared.Status == EPreparedStatus::PoorRatio) { ++PoorRatios; }
			else { ++CodecFailures; }
			Skipped.Add(Job.Key);
			continue;
		}
		if (!Enabled.GetValueOnGameThread()) { continue; }
		Prepared.Result.Reset();
		Prepared.Entry.Object = Object;
		Prepared.Entry.DebugPath = Object->GetPathName();
		Prepared.Entry.LastUsed = FPlatformTime::Seconds();
		{
			FScopeLock Lock(&SignalCacheMutex);
			Entries.Add(Job.Key, MoveTemp(Prepared.Entry));
		}
		++Committed;
	}
	return Committed;
}

void ScheduleCompressions(double Deadline, int32 MaxSlots)
{
	while (PendingJobs.Num() < MaxSlots && CompressionQueue.Num() != 0 && FPlatformTime::Seconds() < Deadline)
	{
		const FObjectKey Key = CompressionQueue.Pop(false);
		UConstantQNRT* Object = Cast<UConstantQNRT>(Key.ResolveObjectPtr());
		FSignalResultPtr Result = Object ? Object->GetResult<Audio::FConstantQNRTResult>() : FSignalResultPtr();
		if (!Result.IsValid() || Result.GetSharedReferenceCount() != 2)
		{
			QueuedSignals.Remove(Key);
			continue;
		}
		const FString Path = EnsureDiskBackingReadyLocked() ? CacheFilePath : FString();
		FPendingSignalJob& Job = PendingJobs.AddDefaulted_GetRef();
		Job.Object = Object;
		Job.Key = Key;
		Job.Future = Async(EAsyncExecution::ThreadPool, [Result = MoveTemp(Result), Path]() mutable
		{
			return FPreparedSignalPtr(MakeShared<FPreparedSignal, ESPMode::ThreadSafe>(PrepareSignal(MoveTemp(Result), Path)));
		});
	}
}

void Touch(UObject* Context)
{
	if (!Context) { return; }
	FScopeLock Lock(&SignalCacheMutex);
	if (FSignalEntry* Entry = Entries.Find(FObjectKey(Context))) { RestoreLocked(*Entry); }
}

void RawThunk(UObject* Context, FFrame& Stack, RESULT_DECL)
{
	Touch(Context);
	OriginalRaw(Context, Stack, RESULT_PARAM);
}
void NormalizedThunk(UObject* Context, FFrame& Stack, RESULT_DECL)
{
	Touch(Context);
	OriginalNormalized(Context, Stack, RESULT_PARAM);
}
void LoadThunk(UObject* Context, FFrame& Stack, RESULT_DECL)
{
	OriginalLoad(Context, Stack, RESULT_PARAM);
	if (RESULT_PARAM) { QueueSignal(Cast<UConstantQNRT>(*static_cast<UObject**>(RESULT_PARAM))); }
}
}
#endif

void InitializeMobileSignalCache()
{
#if PLATFORM_ANDROID
	RawFunction = UConstantQNRT::StaticClass()->FindFunctionByName(TEXT("GetChannelConstantQAtTime"));
	NormalizedFunction = UConstantQNRT::StaticClass()->FindFunctionByName(TEXT("GetNormalizedChannelConstantQAtTime"));
	LoadFunction = UKismetSystemLibrary::StaticClass()->FindFunctionByName(TEXT("LoadAsset_Blocking"));
	if (!RawFunction || !NormalizedFunction || !LoadFunction || !RawFunction->GetNativeFunc() || !NormalizedFunction->GetNativeFunc() || !LoadFunction->GetNativeFunc())
	{
		UE_LOG(LogTemp, Error, TEXT("MOBILE_SIGNAL_CACHE_UNAVAILABLE: original native entry points missing"));
		Enabled.AsVariable()->Set(0, ECVF_SetByCode);
		return;
	}
	{
		FScopeLock Lock(&SignalCacheMutex);
		OpenDiskCacheLocked();
	}
	OriginalRaw = RawFunction->GetNativeFunc();
	OriginalNormalized = NormalizedFunction->GetNativeFunc();
	OriginalLoad = LoadFunction->GetNativeFunc();
	RawFunction->SetNativeFunc(&RawThunk);
	NormalizedFunction->SetNativeFunc(&NormalizedThunk);
	LoadFunction->SetNativeFunc(&LoadThunk);
	UE_LOG(LogTemp, Display, TEXT("MOBILE_SIGNAL_CACHE_READY: original getters preserved; decoded budget=%dMB backing=%s"),
		Budget.GetValueOnGameThread(), EnsureDiskBackingReadyLocked() ? TEXT("disk") : TEXT("ram_fallback"));
#endif
}

void TickMobileSignalCache(bool ForceScan)
{
	FMobilePerfScope Perf(EMobilePerfScope::SignalCache);
#if PLATFORM_ANDROID
	if (!IsInGameThread() || !OriginalRaw) { return; }
	const double Now = FPlatformTime::Seconds();
	const bool bHasBacklog = (CompressionQueue.Num() > 0 || PendingJobs.Num() > 0);
	const double Deadline = Now + (bHasBacklog ? 0.008 : 0.003);
	if (IsGarbageCollecting()) { return; }
	const int32 CommittedCount = PendingJobs.Num() > 0 ? CommitPreparedSignals() : 0;
	if (!Enabled.GetValueOnGameThread())
	{
		if (Now < NextScan) { return; }
		NextScan = Now + 1.0;
		FScopeLock Lock(&SignalCacheMutex);
		for (auto& Pair : Entries) { if (Pair.Value.Object.IsValid()) { RestoreLocked(Pair.Value); } }
		return;
	}
	const bool bMaintenance = ForceScan || Now >= NextScan || CommittedCount > 0;
	if (bMaintenance)
	{
		int64 Resident = 0, TotalRaw = 0, TotalCompressedRam = 0, TotalCompressedDisk = 0;
		int32 TotalEntries = 0, SnapshotRestores = 0, SnapshotSmall = 0, SnapshotRatio = 0, SnapshotCodecFail = 0, SnapshotDiskErrors = 0;
		const int64 Limit = int64(FMath::Max(1, Budget.GetValueOnGameThread())) * 1024 * 1024;
		{
			FScopeLock Lock(&SignalCacheMutex);
			TArray<FSignalEntry*> Candidates;
			for (auto It = Entries.CreateIterator(); It; ++It)
			{
				if (!It.Value().Object.IsValid()) { It.RemoveCurrent(); continue; }
				TotalRaw += It.Value().RawSize;
				if (It.Value().StoredOnDisk)
				{
					TotalCompressedDisk += It.Value().CompressedSize;
				}
				else
				{
					TotalCompressedRam += It.Value().CompressedFallback.Num();
				}
				if (It.Value().Resident) { Resident += It.Value().RawSize; Candidates.Add(&It.Value()); }
			}
			Candidates.Sort([](const FSignalEntry& A, const FSignalEntry& B) { return A.LastUsed < B.LastUsed; });
			for (FSignalEntry* Entry : Candidates)
			{
				// Do not evict a result used in this frame or the preceding second.
				if (FPlatformTime::Seconds() >= Deadline) { break; }
				if (Now - Entry->LastUsed < 1.0) { continue; }
				if ((Resident > Limit || Now - Entry->LastUsed > 30.0) && EvictLocked(*Entry)) { Resident -= Entry->RawSize; }
			}
			TotalEntries = Entries.Num();
			SnapshotRestores = Restores;
			SnapshotSmall = SmallResults;
			SnapshotRatio = PoorRatios;
			SnapshotCodecFail = CodecFailures;
			SnapshotDiskErrors = DiskWriteErrors;
		}
		// Give evictions a slice before discovery and revisit the backlog sooner.
		NextScan = Now + (Resident > Limit ? 0.1 : 1.0);
		static int32 LastLoggedEntries = 0;
		static int64 LastLoggedResident = 0;
		static double NextLog = 0.0;
		if (ForceScan || (Now >= NextLog && (TotalEntries != LastLoggedEntries ||
			FMath::Abs(Resident - LastLoggedResident) >= 4 * 1024 * 1024)))
		{
			LastLoggedEntries = TotalEntries;
			LastLoggedResident = Resident;
			NextLog = Now + 1.0;
			UE_LOG(LogTemp, Display, TEXT("MOBILE_SIGNAL_CACHE: entries=%d sourceMB=%.1f compressedMB=%.1f compressedDiskMB=%.1f residentMB=%.1f restores=%d skippedSmall=%d skippedRatio=%d codecFailures=%d diskErrors=%d"),
				TotalEntries, TotalRaw / 1048576.0, TotalCompressedRam / 1048576.0, TotalCompressedDisk / 1048576.0,
				Resident / 1048576.0, SnapshotRestores, SnapshotSmall, SnapshotRatio, SnapshotCodecFail, SnapshotDiskErrors);
		}
	}
	if (CompressionQueue.Num() < MaxConcurrentSignalJobs * 4) { DiscoverSignals(Now, Deadline, 2048); }
	ScheduleCompressions(Deadline, MaxConcurrentSignalJobs);
#endif
}

void FlushMobileSignalCacheBeforeMapLoad(double MaxWaitSeconds)
{
#if PLATFORM_ANDROID
	if (!IsInGameThread() || !OriginalRaw || !Enabled.GetValueOnGameThread() || IsGarbageCollecting()) { return; }
	const double Start = FPlatformTime::Seconds();
	const double HardDeadline = Start + FMath::Max(0.25, MaxWaitSeconds);

	// Full GUObjectArray sweep to enqueue every already-loaded signal before draining workers.
	const int32 TotalObjects = GUObjectArray.GetObjectArrayNum();
	for (int32 Index = 0; Index < TotalObjects; ++Index)
	{
		const FUObjectItem* Item = GUObjectArray.IndexToObject(Index);
		if (!Item || !Item->Object || Item->IsUnreachable() || Item->IsPendingKill()) { continue; }
		UObject* Object = static_cast<UObject*>(Item->Object);
		if (!Object->HasAnyFlags(RF_NeedInitialization) && !Object->HasAnyInternalFlags(EInternalObjectFlags::AsyncLoading))
		{
			QueueSignal(Cast<UConstantQNRT>(Object));
		}
	}
	SignalDiscoveryIndex = TotalObjects;
	SignalDiscoveryEnd = TotalObjects;
	NextDiscoveryPass = HardDeadline + 1.0;

	while ((PendingJobs.Num() > 0 || CompressionQueue.Num() > 0) && FPlatformTime::Seconds() < HardDeadline)
	{
		ScheduleCompressions(HardDeadline, MaxConcurrentSignalJobs);
		const int32 Committed = CommitPreparedSignals();
		if (Committed == 0 && PendingJobs.Num() > 0)
		{
			FPlatformProcess::Sleep(0.002f);
		}
	}
	CommitPreparedSignals();

	int32 EvictedCount = 0;
	int64 EvictedBytes = 0;
	int32 TotalEntries = 0;
	{
		FScopeLock Lock(&SignalCacheMutex);
		for (auto It = Entries.CreateIterator(); It; ++It)
		{
			if (!It.Value().Object.IsValid()) { It.RemoveCurrent(); continue; }
			if (It.Value().Resident && EvictLocked(It.Value()))
			{
				++EvictedCount;
				EvictedBytes += It.Value().RawSize;
			}
		}
		TotalEntries = Entries.Num();
	}
	Scratch.Release();

	UE_LOG(LogTemp, Display,
		TEXT("MOBILE_SIGNAL_CACHE_PRELOAD_FLUSH: elapsedMs=%.1f entries=%d evicted=%d evictedMB=%.1f remainingQueue=%d inFlight=%d"),
		(FPlatformTime::Seconds() - Start) * 1000.0, TotalEntries, EvictedCount,
		EvictedBytes / 1048576.0, CompressionQueue.Num(), PendingJobs.Num());
#endif
}

void ShutdownMobileSignalCache()
{
#if PLATFORM_ANDROID
	if (RawFunction && OriginalRaw) { RawFunction->SetNativeFunc(OriginalRaw); }
	if (NormalizedFunction && OriginalNormalized) { NormalizedFunction->SetNativeFunc(OriginalNormalized); }
	if (LoadFunction && OriginalLoad) { LoadFunction->SetNativeFunc(OriginalLoad); }

	for (FPendingSignalJob& Job : PendingJobs)
	{
		if (Job.Future.IsValid())
		{
			Job.Future.Wait();
		}
	}
	PendingJobs.Reset();
	CompressionQueue.Reset();
	QueuedSignals.Reset();
	SignalDiscoveryIndex = SignalDiscoveryEnd = 0;
	NextDiscoveryPass = 0.0;
	FScopeLock Lock(&SignalCacheMutex);
	// At process exit no getter can run again; decoding the whole library here
	// would needlessly recreate the exact peak this cache is avoiding.
	if (!IsEngineExitRequested())
	{
		for (auto& Pair : Entries) { if (Pair.Value.Object.IsValid()) { RestoreLocked(Pair.Value); } }
	}
	Entries.Empty();
	Skipped.Empty();
	Scratch.Release();
	DiskHandle.Reset();
	bDiskWriteDisabled = false;
	if (!CacheFilePath.IsEmpty())
	{
		FPlatformFileManager::Get().GetPlatformFile().DeleteFile(*CacheFilePath);
		CacheFilePath.Empty();
	}
#endif
}
