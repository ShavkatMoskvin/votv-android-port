#include "VotV_Mobile.h"
#if PLATFORM_ANDROID
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <jni.h>
#include <android/log.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "MobileTouchInput.h"
#include "MobileDeviceDiagnostics.h"
#include "MobileMemoryDiagnostics.h"
#include "MobileSignalCache.h"
#include "MobileGraphicsBudget.h"
#include "MobileRenderCandidates.h"
#include "MobilePerformanceProbe.h"
#include "MobileSaveCommit.h"
#include "MobileSkyProbe.h"
#include "MobileWorldBudget.h"
#include "MobileHangWatchdog.h"
#include "MobileHoverFix.h"
#include "MobileVulkanPsoDiag.h"
#include "Modules/ModuleManager.h"

#include "Async/Async.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/Parse.h"
#include "Misc/CommandLine.h"
#include "Misc/PackageName.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/CoreDelegates.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/ObjectKey.h"
#include "Serialization/BulkData.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Engine/Engine.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/GameViewportClient.h"
#include "ContentStreaming.h"
#include "ShowFlags.h"
#include "GameFramework/InputSettings.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerInput.h"
#include "InputCoreTypes.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/PostProcessVolume.h"
#include "Engine/Scene.h"
#include "Engine/StaticMesh.h"
#include "PhysicsEngine/BodySetup.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/PrimitiveComponent.h"
#include "Components/ShapeComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/RetainerBox.h"
#include "Blueprint/UserWidget.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "LandscapeComponent.h"
#include "LandscapeProxy.h"
#include "MaterialShared.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/GameModeBase.h"
#include "Engine/GameInstance.h"
#include "Kismet/KismetSystemLibrary.h"
#include "GameFramework/Actor.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderTargetPool.h"
#include "RenderingThread.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/Event.h"
#include "HAL/PlatformProcess.h"
#include "HAL/ThreadSafeBool.h"
#include "Misc/ScopeLock.h"
#include "Audio.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioThread.h"
#include "ActiveSound.h"
#include "Components/AudioComponent.h"
#include "Sound/SoundWave.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "IPlatformFilePak.h"

DEFINE_LOG_CATEGORY_STATIC(LogVotVMobile, Log, All);

#if PLATFORM_ANDROID
extern FString GExternalFilePath;
#endif

namespace
{
#if PLATFORM_ANDROID
	struct FLandscapeWeightBinding
	{
		const TCHAR* Component;
		const TCHAR* DirtTexture; int32 DirtChannel;
		const TCHAR* GravelTexture; int32 GravelChannel;
		const TCHAR* SandTexture; int32 SandChannel;
		const TCHAR* VisibilityTexture; int32 VisibilityChannel;
	};
#include "GeneratedLandscapeWeights.inl"
#include "GeneratedPhysMaterials.inl"
#include "GeneratedSkyFixPak.inl"

	static bool InstallEmbeddedSkyFixPakAtBoot(const FString& ExternalRoot, FString* OutPakPath = nullptr)
	{
		if (ExternalRoot.IsEmpty())
		{
			return false;
		}
		const FString PaksDir = FPaths::Combine(ExternalRoot, TEXT("UE4Game/VotV/VotV/Content/Paks"));
		const FTCHARToUTF8 PaksDirUtf8(*PaksDir);
		struct stat DirSt{};
		if (stat(PaksDirUtf8.Get(), &DirSt) != 0 || !S_ISDIR(DirSt.st_mode))
		{
			return false;
		}
		const FString PakPath = FPaths::Combine(PaksDir, TEXT("VotV-Fix_13_P.pak"));
		if (OutPakPath)
		{
			*OutPakPath = PakPath;
		}
		const FTCHARToUTF8 PakPathUtf8(*PakPath);
		struct stat FileSt{};
		if (stat(PakPathUtf8.Get(), &FileSt) == 0 && static_cast<size_t>(FileSt.st_size) == sizeof(GVotVSkyFixPakBytes))
		{
			FILE* Existing = fopen(PakPathUtf8.Get(), "rb");
			if (Existing)
			{
				TArray<uint8> ExistingBytes;
				ExistingBytes.SetNumUninitialized(sizeof(GVotVSkyFixPakBytes));
				const size_t ReadCount = fread(ExistingBytes.GetData(), 1, sizeof(GVotVSkyFixPakBytes), Existing);
				fclose(Existing);
				if (ReadCount == sizeof(GVotVSkyFixPakBytes) &&
					FMemory::Memcmp(ExistingBytes.GetData(), GVotVSkyFixPakBytes, sizeof(GVotVSkyFixPakBytes)) == 0)
				{
					return true;
				}
			}
		}
		const FString TmpPath = PakPath + TEXT(".tmp");
		const FTCHARToUTF8 TmpPathUtf8(*TmpPath);
		FILE* Out = fopen(TmpPathUtf8.Get(), "wb");
		if (!Out)
		{
			__android_log_print(ANDROID_LOG_WARN, "VotVBoot", "Failed to open %s for writing (errno=%d)", TmpPathUtf8.Get(), errno);
			return false;
		}
		const size_t Written = fwrite(GVotVSkyFixPakBytes, 1, sizeof(GVotVSkyFixPakBytes), Out);
		const int CloseRc = fclose(Out);
		if (Written != sizeof(GVotVSkyFixPakBytes) || CloseRc != 0)
		{
			unlink(TmpPathUtf8.Get());
			__android_log_print(ANDROID_LOG_WARN, "VotVBoot", "Incomplete write for %s (%zu/%zu)", PakPathUtf8.Get(), Written, sizeof(GVotVSkyFixPakBytes));
			return false;
		}
		if (rename(TmpPathUtf8.Get(), PakPathUtf8.Get()) != 0)
		{
			unlink(TmpPathUtf8.Get());
			__android_log_print(ANDROID_LOG_WARN, "VotVBoot", "Failed to rename %s -> %s (errno=%d)", TmpPathUtf8.Get(), PakPathUtf8.Get(), errno);
			return false;
		}
		__android_log_print(ANDROID_LOG_INFO, "VotVBoot", "Installed embedded VotV-Fix_13_P.pak (%zu bytes) -> %s",
			sizeof(GVotVSkyFixPakBytes), PakPathUtf8.Get());
		return true;
	}

	static TMap<FName, UPhysicalMaterial*> GRestoredPhysMaterialByPackage;
	static TArray<UPhysicalMaterial*> GRootedOriginalPhysMaterials;
	static bool GOriginalPhysMaterialsInitialized = false;

	static void InitializeOriginalPhysMaterials()
	{
		if (GOriginalPhysMaterialsInitialized || GExitPurge || !UObjectInitialized())
		{
			return;
		}
		GOriginalPhysMaterialsInitialized = true;
		TMap<FName, UPhysicalMaterial*> LoadedPhysByPath;
		GRestoredPhysMaterialByPackage.Reserve(UE_ARRAY_COUNT(GVotVOriginalPhysMaterials));
		for (const FVotVPhysMaterialEntry& Entry : GVotVOriginalPhysMaterials)
		{
			const FName PhysPathName(Entry.PhysMaterialObjectPath);
			UPhysicalMaterial* PhysMat = nullptr;
			if (UPhysicalMaterial** Cached = LoadedPhysByPath.Find(PhysPathName))
			{
				PhysMat = *Cached;
			}
			else
			{
				PhysMat = LoadObject<UPhysicalMaterial>(nullptr, Entry.PhysMaterialObjectPath);
				LoadedPhysByPath.Add(PhysPathName, PhysMat);
				if (IsValid(PhysMat))
				{
					PhysMat->AddToRoot();
					GRootedOriginalPhysMaterials.Add(PhysMat);
				}
			}
			if (IsValid(PhysMat))
			{
				GRestoredPhysMaterialByPackage.Add(FName(Entry.MaterialPackage), PhysMat);
			}
		}
		UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_PHYSMAT_INIT: mapped=%d uniquePhys=%d"),
			GRestoredPhysMaterialByPackage.Num(), GRootedOriginalPhysMaterials.Num());
	}

	static void ShutdownOriginalPhysMaterials()
	{
		for (UPhysicalMaterial* PhysMat : GRootedOriginalPhysMaterials)
		{
			if (IsValid(PhysMat))
			{
				PhysMat->RemoveFromRoot();
			}
		}
		GRootedOriginalPhysMaterials.Empty();
		GRestoredPhysMaterialByPackage.Empty();
		GOriginalPhysMaterialsInitialized = false;
	}

	static bool RestoreSingleMaterialPhysMaterial(UObject* Asset)
	{
		if (!GOriginalPhysMaterialsInitialized || !IsValid(Asset))
		{
			return false;
		}
		UMaterial* Mat = Cast<UMaterial>(Asset);
		UMaterialInstance* MI = Mat ? nullptr : Cast<UMaterialInstance>(Asset);
		if (!Mat && !MI)
		{
			return false;
		}
		if ((Mat && Mat->PhysMaterial != nullptr) || (MI && MI->PhysMaterial != nullptr))
		{
			return false;
		}
		UPackage* Pkg = Asset->GetOutermost();
		if (!Pkg)
		{
			return false;
		}
		if (UPhysicalMaterial** Found = GRestoredPhysMaterialByPackage.Find(Pkg->GetFName()))
		{
			UPhysicalMaterial* PhysMat = *Found;
			if (IsValid(PhysMat))
			{
				if (Mat)
				{
					Mat->PhysMaterial = PhysMat;
				}
				else
				{
					MI->PhysMaterial = PhysMat;
				}
				return true;
			}
		}
		return false;
	}

	static void RestoreLoadedPhysMaterials(UWorld* World, const TCHAR* Reason)
	{
		if (GExitPurge || !UObjectInitialized())
		{
			return;
		}
		if (!GOriginalPhysMaterialsInitialized)
		{
			InitializeOriginalPhysMaterials();
		}
		int32 RestoredMats = 0;
		for (TObjectIterator<UMaterialInterface> It; It; ++It)
		{
			if (RestoreSingleMaterialPhysMaterial(*It))
			{
				++RestoredMats;
			}
		}
		int32 UpdatedBodies = 0;
		if (RestoredMats > 0)
		{
			for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
			{
				UPrimitiveComponent* Prim = *It;
				if (!IsValid(Prim) || !Prim->IsPhysicsStateCreated())
				{
					continue;
				}
				if (IsValid(World) && Prim->GetWorld() != World)
				{
					continue;
				}
				if (FBodyInstance* BI = Prim->GetBodyInstance())
				{
					if (BI->IsValidBodyInstance())
					{
						BI->UpdatePhysicalMaterials();
						++UpdatedBodies;
					}
				}
			}
		}
		if (RestoredMats > 0)
		{
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_PHYSMAT_RESTORE: reason=%s restoredMats=%d updatedBodies=%d"),
				Reason ? Reason : TEXT("unknown"), RestoredMats, UpdatedBodies);
		}
	}

	static int32 ApplyOriginalLandscapeWeights(ULandscapeComponent* Component, UMaterialInstanceDynamic* Material)
	{
		if (!Component->GetOutermost()->GetName().Equals(TEXT("/Game/maps/untitled_1"), ESearchCase::IgnoreCase)) { return 0; }
		const FLandscapeWeightBinding* Binding = nullptr;
		for (const FLandscapeWeightBinding& Entry : GLandscapeWeightBindings)
		{
			if (Component->GetName() == Entry.Component) { Binding = &Entry; break; }
		}
		if (!Binding) { return 0; }
		int32 Loaded = 0;
		auto BindLayer = [&](const TCHAR* Layer, const TCHAR* TextureName, int32 Channel)
		{
			if (Channel < 0 || Channel > 3 || !TextureName[0]) { return; }
			const FString Path = FString::Printf(TEXT("/Game/__AndroidPayloads/landscape/weights/%s.%s"), TextureName, TextureName);
			UTexture2D* Texture = LoadObject<UTexture2D>(nullptr, *Path);
			if (!Texture)
			{
				UE_LOG(LogVotVMobile, Warning, TEXT("MOBILE_LANDSCAPE_WEIGHT_MISSING: %s %s"), *Component->GetPathName(), *Path);
				return;
			}
			FLinearColor Mask(0, 0, 0, 0);
			switch (Channel) { case 0: Mask.R = 1; break; case 1: Mask.G = 1; break; case 2: Mask.B = 1; break; case 3: Mask.A = 1; break; }
			Material->SetTextureParameterValue(*FString::Printf(TEXT("AndroidWeight_%s"), Layer), Texture);
			Material->SetVectorParameterValue(*FString::Printf(TEXT("AndroidWeightMask_%s"), Layer), Mask);
			Material->SetScalarParameterValue(*FString::Printf(TEXT("AndroidWeightAlpha_%s"), Layer), Mask.A);
			++Loaded;
		};
		BindLayer(TEXT("dirt"), Binding->DirtTexture, Binding->DirtChannel);
		BindLayer(TEXT("gravel"), Binding->GravelTexture, Binding->GravelChannel);
		BindLayer(TEXT("sand"), Binding->SandTexture, Binding->SandChannel);
		if (Binding->VisibilityChannel >= 0 && Binding->VisibilityChannel <= 3 && Binding->VisibilityTexture[0])
		{
			BindLayer(TEXT("visibility"), Binding->VisibilityTexture, Binding->VisibilityChannel);
		}
		else
		{
			Material->SetVectorParameterValue(TEXT("AndroidWeightMask_visibility"), FLinearColor(0.0f, 0.0f, 0.0f, 0.0f));
			Material->SetScalarParameterValue(TEXT("AndroidWeightAlpha_visibility"), 0.0f);
		}
		return Loaded;
	}
#endif
	static const FName NAME_VotV_PhysXPC(TEXT("PhysXPC"));
	static const FName NAME_VotV_PhysXGeneric(TEXT("PhysXGeneric"));
	static FCriticalSection GBodySetupRemapLock;
	// Defer eager StaticMesh::PostLoad CreatePhysicsMeshes() on preLoad/menu so ~2,392 unplaced
	// catalog meshes never allocate ~550 MiB of PhysX data before entering a playable map.
	static volatile int32 GDeferCatalogPhysicsMeshes = 1;

#if PLATFORM_ANDROID
	namespace PhysicsDiskCache
	{
		struct FSpilledEntry
		{
			int64 Offset = 0;
			int32 RawSize = 0;
			uint32 Crc32 = 0;
		};

		int32 GFd = -1;
		int64 GWriteOffset = 0;
		bool GbDisabled = false;
		FString GCachePath;
		TMap<FObjectKey, FSpilledEntry> GEntries;
		uint64 GTotalSpilledBytes = 0;
		int32 GRestoreCount = 0;

		bool EnsureOpenLocked()
		{
			if (GbDisabled) { return false; }
			if (GFd >= 0) { return true; }
			IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
			FString SavedDir;
			if (!::GExternalFilePath.IsEmpty())
			{
				SavedDir = FPaths::Combine(::GExternalFilePath, TEXT("UE4Game/VotV/VotV/Saved"));
			}
			else
			{
				SavedDir = FPaths::ProjectSavedDir();
				if (!SavedDir.IsEmpty() && !SavedDir.StartsWith(TEXT("/")))
				{
					SavedDir = PlatformFile.ConvertToAbsolutePathForExternalAppForWrite(*SavedDir);
				}
			}
			if (SavedDir.IsEmpty() || !SavedDir.StartsWith(TEXT("/"))) { return false; }
			const FString CacheDir = FPaths::Combine(SavedDir, TEXT("PhysicsCache"));
			PlatformFile.CreateDirectoryTree(*CacheDir);
			GCachePath = FPaths::Combine(CacheDir, TEXT("PhysXCache_v1.bin"));
			PlatformFile.DeleteFile(*GCachePath);

			const FTCHARToUTF8 Utf8Path(*GCachePath);
			GFd = ::open(Utf8Path.Get(), O_CREAT | O_RDWR | O_TRUNC, 0600);
			if (GFd < 0)
			{
				GbDisabled = true;
				__android_log_print(ANDROID_LOG_WARN, "VotVMemory",
					"MOBILE_PHYSICS_CACHE_OPEN_FAILED: path=%s errno=%d", Utf8Path.Get(), errno);
				return false;
			}
			__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
				"MOBILE_PHYSICS_CACHE_OPENED: path=%s", Utf8Path.Get());
			GWriteOffset = 0;
			return true;
		}

		bool WriteAllAt(int32 Fd, const uint8* Data, int32 Size, int64 Offset)
		{
			int32 Written = 0;
			while (Written < Size)
			{
				const ssize_t Res = ::pwrite(Fd, Data + Written, static_cast<size_t>(Size - Written), static_cast<off_t>(Offset + Written));
				if (Res <= 0)
				{
					if (Res < 0 && errno == EINTR) { continue; }
					return false;
				}
				Written += static_cast<int32>(Res);
			}
			return true;
		}

		bool ReadAllAt(int32 Fd, uint8* Data, int32 Size, int64 Offset)
		{
			int32 ReadTotal = 0;
			while (ReadTotal < Size)
			{
				const ssize_t Res = ::pread(Fd, Data + ReadTotal, static_cast<size_t>(Size - ReadTotal), static_cast<off_t>(Offset + ReadTotal));
				if (Res <= 0)
				{
					if (Res < 0 && errno == EINTR) { continue; }
					return false;
				}
				ReadTotal += static_cast<int32>(Res);
			}
			return true;
		}

		bool HasEntryLocked(const UBodySetup* BS)
		{
			return BS != nullptr && GEntries.Contains(FObjectKey(BS));
		}

		bool SpillLocked(UBodySetup* BS, int64& OutSpilledBytes)
		{
			OutSpilledBytes = 0;
			if (!IsValid(BS) || BS->bCreatedPhysicsMeshes || BS->bNeverNeedsCookedCollisionData || !BS->bHasCookedCollisionData)
			{
				return false;
			}
			const FObjectKey Key(BS);
			if (GEntries.Contains(Key)) { return false; }

			FName SourceFormat = NAME_None;
			if (BS->CookedFormatData.Contains(NAME_VotV_PhysXGeneric))
			{
				SourceFormat = NAME_VotV_PhysXGeneric;
			}
			else if (BS->CookedFormatData.Contains(NAME_VotV_PhysXPC))
			{
				SourceFormat = NAME_VotV_PhysXPC;
			}
			if (SourceFormat == NAME_None) { return false; }

			FByteBulkData& Bulk = BS->CookedFormatData.GetFormat(SourceFormat);
			if (Bulk.IsLocked() || !Bulk.IsBulkDataLoaded()) { return false; }
			const int64 BulkSize = Bulk.GetBulkDataSize();
			if (BulkSize < 4 * 1024 || BulkSize > 64 * 1024 * 1024) { return false; }
			if (!EnsureOpenLocked()) { return false; }

			const void* SrcPtr = Bulk.LockReadOnly();
			if (!SrcPtr)
			{
				Bulk.Unlock();
				return false;
			}
			const uint32 Crc = FCrc::MemCrc32(SrcPtr, static_cast<int32>(BulkSize));
			const int64 Offset = GWriteOffset;
			const bool bWrote = WriteAllAt(GFd, static_cast<const uint8*>(SrcPtr), static_cast<int32>(BulkSize), Offset);
			Bulk.Unlock();
			if (!bWrote)
			{
				GbDisabled = true;
				__android_log_print(ANDROID_LOG_WARN, "VotVMemory",
					"MOBILE_PHYSICS_CACHE_WRITE_FAILED: bytes=%lld errno=%d", static_cast<long long>(BulkSize), errno);
				return false;
			}

			GWriteOffset += BulkSize;
			FSpilledEntry Entry;
			Entry.Offset = Offset;
			Entry.RawSize = static_cast<int32>(BulkSize);
			Entry.Crc32 = Crc;
			GEntries.Add(Key, Entry);
			GTotalSpilledBytes += static_cast<uint64>(BulkSize);

			BS->bSharedCookedData = false;
			BS->CookedFormatData.FlushData();
			OutSpilledBytes = BulkSize;
			return true;
		}

		bool RestoreLocked(UBodySetup* BS)
		{
			if (!IsValid(BS)) { return false; }
			const FObjectKey Key(BS);
			FSpilledEntry* Found = GEntries.Find(Key);
			if (!Found) { return false; }
			if (GFd < 0 || Found->RawSize <= 0)
			{
				GEntries.Remove(Key);
				return false;
			}

			FByteBulkData& GenBulk = BS->CookedFormatData.GetFormat(NAME_VotV_PhysXGeneric);
			if (GenBulk.IsLocked()) { return false; }
			GenBulk.Lock(LOCK_READ_WRITE);
			void* DstPtr = GenBulk.Realloc(Found->RawSize);
			const bool bReadOk = DstPtr && ReadAllAt(GFd, static_cast<uint8*>(DstPtr), Found->RawSize, Found->Offset);
			const uint32 ReadCrc = bReadOk ? FCrc::MemCrc32(DstPtr, Found->RawSize) : 0u;
			GenBulk.Unlock();

			if (!bReadOk || ReadCrc != Found->Crc32)
			{
				GenBulk.RemoveBulkData();
				__android_log_print(ANDROID_LOG_ERROR, "VotVMemory",
					"MOBILE_PHYSICS_CACHE_RESTORE_FAILED: obj=%s readOk=%d crc=%u!=%u",
					TCHAR_TO_UTF8(*BS->GetPathName()), bReadOk ? 1 : 0, ReadCrc, Found->Crc32);
				return false;
			}

			if (GTotalSpilledBytes >= static_cast<uint64>(Found->RawSize))
			{
				GTotalSpilledBytes -= static_cast<uint64>(Found->RawSize);
			}
			GEntries.Remove(Key);
			BS->bSharedCookedData = false;
			BS->bCreatedPhysicsMeshes = false;
			BS->bFailedToCreatePhysicsMeshes = false;
			++GRestoreCount;
			return true;
		}

		void PruneDeadEntriesLocked()
		{
			for (auto It = GEntries.CreateIterator(); It; ++It)
			{
				if (It.Key().ResolveObjectPtr() == nullptr)
				{
					if (GTotalSpilledBytes >= static_cast<uint64>(It.Value().RawSize))
					{
						GTotalSpilledBytes -= static_cast<uint64>(It.Value().RawSize);
					}
					It.RemoveCurrent();
				}
			}
		}

		void Shutdown()
		{
			FScopeLock Lock(&GBodySetupRemapLock);
			GEntries.Empty();
			GTotalSpilledBytes = 0;
			if (GFd >= 0)
			{
				::close(GFd);
				GFd = -1;
			}
			if (!GCachePath.IsEmpty())
			{
				FPlatformFileManager::Get().GetPlatformFile().DeleteFile(*GCachePath);
				GCachePath.Empty();
			}
			GWriteOffset = 0;
			GbDisabled = false;
		}
	}
#endif

	static bool RemapSingleBodySetupPhysXPC(UBodySetup* BS, bool bCheckLoadFlags, bool* bOutNeedsRetry = nullptr, bool bPreserveCookedBulk = false)
	{
		if (bOutNeedsRetry) { *bOutNeedsRetry = false; }
		if (!IsValid(BS) || BS->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject | RF_BeginDestroyed | RF_FinishDestroyed) || BS->IsUnreachable())
		{
			return false;
		}
		if (bCheckLoadFlags && (BS->HasAnyFlags(RF_NeedInitialization | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects) ||
			BS->HasAnyInternalFlags(EInternalObjectFlags::AsyncLoading)))
		{
			if (bOutNeedsRetry) { *bOutNeedsRetry = true; }
			return false;
		}
		if (BS->bNeverNeedsCookedCollisionData || !BS->bHasCookedCollisionData)
		{
			return false;
		}

		FScopeLock Lock(&GBodySetupRemapLock);
		if (BS->CookedFormatData.Contains(NAME_VotV_PhysXGeneric) &&
			BS->CookedFormatData.GetFormat(NAME_VotV_PhysXGeneric).GetBulkDataSize() > 0)
		{
			BS->bSharedCookedData = bPreserveCookedBulk;
			return false;
		}
		if (!BS->CookedFormatData.Contains(NAME_VotV_PhysXPC))
		{
			return false;
		}

		FByteBulkData& PcBulk = BS->CookedFormatData.GetFormat(NAME_VotV_PhysXPC);
		const int64 BulkSize = PcBulk.GetBulkDataSize();
		if (PcBulk.IsLocked() || (BS->CookedFormatData.Contains(NAME_VotV_PhysXGeneric) &&
			BS->CookedFormatData.GetFormat(NAME_VotV_PhysXGeneric).IsLocked()))
		{
			if (bOutNeedsRetry) { *bOutNeedsRetry = true; }
			return false;
		}
		if (BulkSize <= 0)
		{
			return false;
		}

		const void* SrcBytes = PcBulk.LockReadOnly();
		if (!SrcBytes)
		{
			PcBulk.Unlock();
			return false;
		}

		FByteBulkData& GenBulk = BS->CookedFormatData.GetFormat(NAME_VotV_PhysXGeneric);
		GenBulk.Lock(LOCK_READ_WRITE);
		void* DstBytes = GenBulk.Realloc(BulkSize);
		FMemory::Memcpy(DstBytes, SrcBytes, BulkSize);
		GenBulk.Unlock();
		PcBulk.Unlock();
		if (GenBulk.GetBulkDataSize() == BulkSize)
		{
			PcBulk.RemoveBulkData();
		}

		// When bPreserveCookedBulk is false, FinishCreatingPhysicsMeshes_PhysX immediately frees
		// PhysXGeneric bulk bytes after building runtime PhysX geometry (eliminates double RAM).
		BS->bSharedCookedData = bPreserveCookedBulk;
		BS->bCreatedPhysicsMeshes = false;
		BS->bFailedToCreatePhysicsMeshes = false;
		return true;
	}

#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64
	namespace BodySetupHook
	{
		constexpr int32 kPatchBytes = 16;
		using CreatePhysicsMeshesFn = void (*)(UBodySetup*);
		void* GTargetAddr = nullptr;
		void* GTrampoline = nullptr;
		size_t GTrampPageSize = 0;
		uint8 GOrigBytes[kPatchBytes]{};
		bool GbInstalled = false;
		FThreadSafeCounter GSyncRemapCount;
		FThreadSafeCounter GDeferredMenuCount;

		bool IsInstalled() { return GbInstalled; }

		void BuildBranch16(uint8 Out[kPatchBytes], void* Dst)
		{
			const uint32 LdrX16 = 0x58000050u; // ldr x16, .+8
			const uint32 BrX16 = 0xD61F0200u;  // br x16
			const uint64 Addr = reinterpret_cast<uintptr_t>(Dst);
			FMemory::Memcpy(Out + 0, &LdrX16, 4);
			FMemory::Memcpy(Out + 4, &BrX16, 4);
			FMemory::Memcpy(Out + 8, &Addr, 8);
		}

		bool IsPositionIndependentInsn(uint32 Insn)
		{
			if ((Insn & 0x7C000000u) == 0x14000000u) return false; // B / BL
			if ((Insn & 0xFF000010u) == 0x54000000u) return false; // B.cond
			if ((Insn & 0x7E000000u) == 0x34000000u) return false; // CBZ / CBNZ
			if ((Insn & 0x7E000000u) == 0x36000000u) return false; // TBZ / TBNZ
			if ((Insn & 0x1F000000u) == 0x10000000u) return false; // ADR / ADRP
			if ((Insn & 0x3B000000u) == 0x18000000u) return false; // LDR / LDRSW literal
			if ((Insn & 0xFF000000u) == 0xD8000000u) return false; // PRFM literal
			return true;
		}

		bool WriteCodeBytes(void* Target, const uint8 Bytes[kPatchBytes])
		{
			const long SysPage = ::sysconf(_SC_PAGESIZE);
			const size_t PageSize = (SysPage > 0) ? static_cast<size_t>(SysPage) : 4096u;
			const uintptr_t Addr = reinterpret_cast<uintptr_t>(Target);
			const uintptr_t PageStart = Addr & ~(PageSize - 1);
			const uintptr_t PageEnd = (Addr + kPatchBytes + PageSize - 1) & ~(PageSize - 1);
			const size_t Span = static_cast<size_t>(PageEnd - PageStart);
			if (::mprotect(reinterpret_cast<void*>(PageStart), Span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
			{
				UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] BodySetup hook mprotect RWX failed errno=%d"), errno);
				return false;
			}
			FMemory::Memcpy(Target, Bytes, kPatchBytes);
			__builtin___clear_cache(static_cast<char*>(Target), static_cast<char*>(Target) + kPatchBytes);
			::mprotect(reinterpret_cast<void*>(PageStart), Span, PROT_READ | PROT_EXEC);
			return true;
		}

		void DetourCreatePhysicsMeshes(UBodySetup* This)
		{
			if (IsValid(This) && This->bHasCookedCollisionData && !This->bNeverNeedsCookedCollisionData)
			{
				FScopeLock Lock(&GBodySetupRemapLock);
				if (FPlatformAtomics::AtomicRead(&GDeferCatalogPhysicsMeshes) != 0)
				{
					if (This->CookedFormatData.Contains(NAME_VotV_PhysXPC) ||
						This->CookedFormatData.Contains(NAME_VotV_PhysXGeneric) ||
						PhysicsDiskCache::HasEntryLocked(This))
					{
						GDeferredMenuCount.Increment();
						return;
					}
				}
				else
				{
					PhysicsDiskCache::RestoreLocked(This);
				}
			}
			if (RemapSingleBodySetupPhysXPC(This, false, nullptr, false))
			{
				GSyncRemapCount.Increment();
			}
			CreatePhysicsMeshesFn Orig = reinterpret_cast<CreatePhysicsMeshesFn>(GTrampoline);
			if (Orig)
			{
				Orig(This);
			}
		}

		void Install()
		{
			if (GbInstalled) { return; }
			// Ensure FName statics are initialized before any hooked invocation.
			(void)NAME_VotV_PhysXPC;
			(void)NAME_VotV_PhysXGeneric;

			UBodySetup* CDO = UBodySetup::StaticClass() ? Cast<UBodySetup>(UBodySetup::StaticClass()->GetDefaultObject()) : nullptr;
			void (UBodySetup::*Mfp)() = &UBodySetup::CreatePhysicsMeshes;
			struct FMemberFuncPtrRepr { uintptr_t PtrOrOffset; ptrdiff_t ThisAdj; };
			FMemberFuncPtrRepr Repr{};
			static_assert(sizeof(Mfp) == sizeof(Repr), "Unexpected member function pointer size");
			FMemory::Memcpy(&Repr, &Mfp, sizeof(Repr));

			void* Target = nullptr;
			// ARM64 C++ ABI (AAPCS64): bit 0 of adj (second word) indicates virtual dispatch,
			// while ptr (first word) holds the even vtable byte offset (here 0x278 = 632).
			const bool bIsVirtual = (Repr.ThisAdj & 1) != 0;
			const ptrdiff_t ThisDelta = Repr.ThisAdj >> 1;
			if (bIsVirtual)
			{
				if (CDO && ThisDelta == 0 && (Repr.PtrOrOffset % sizeof(void*)) == 0)
				{
					void** VTable = *reinterpret_cast<void***>(CDO);
					Target = VTable[Repr.PtrOrOffset / sizeof(void*)];
				}
			}
			else if (Repr.PtrOrOffset >= 0x10000)
			{
				Target = reinterpret_cast<void*>(Repr.PtrOrOffset);
			}

			Dl_info SelfInfo{};
			Dl_info TargetInfo{};
			const bool bInSameModule = Target &&
				::dladdr(reinterpret_cast<void*>(&UBodySetup::StaticClass), &SelfInfo) != 0 &&
				::dladdr(Target, &TargetInfo) != 0 &&
				SelfInfo.dli_fbase && SelfInfo.dli_fbase == TargetInfo.dli_fbase;
			if (!bInSameModule)
			{
				UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] UBodySetup::CreatePhysicsMeshes address unresolved/invalid (ptr=0x%llx adj=0x%llx target=%p); using lazy repair only"),
					static_cast<unsigned long long>(Repr.PtrOrOffset),
					static_cast<unsigned long long>(Repr.ThisAdj),
					Target);
				return;
			}

			uint8 Orig[kPatchBytes]{};
			FMemory::Memcpy(Orig, Target, kPatchBytes);
			for (int32 i = 0; i < 4; ++i)
			{
				uint32 Insn = 0;
				FMemory::Memcpy(&Insn, Orig + i * 4, 4);
				if (!IsPositionIndependentInsn(Insn))
				{
					UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] UBodySetup::CreatePhysicsMeshes non-PIC prologue insn[%d]=0x%08x; skipping inline hook"), i, Insn);
					return;
				}
			}

			const long SysPage = ::sysconf(_SC_PAGESIZE);
			const size_t PageSize = (SysPage > 0) ? static_cast<size_t>(SysPage) : 4096u;
			void* TrampMem = ::mmap(nullptr, PageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (TrampMem == MAP_FAILED)
			{
				UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] UBodySetup hook mmap failed errno=%d"), errno);
				return;
			}
			uint8* Buf = static_cast<uint8*>(TrampMem);
			FMemory::Memcpy(Buf, Orig, kPatchBytes);
			BuildBranch16(Buf + kPatchBytes, static_cast<uint8*>(Target) + kPatchBytes);
			__builtin___clear_cache(reinterpret_cast<char*>(Buf), reinterpret_cast<char*>(Buf) + 32);
			if (::mprotect(TrampMem, PageSize, PROT_READ | PROT_EXEC) != 0)
			{
				::munmap(TrampMem, PageSize);
				UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] UBodySetup hook trampoline RX failed errno=%d"), errno);
				return;
			}

			GTargetAddr = Target;
			GTrampoline = TrampMem;
			GTrampPageSize = PageSize;
			FMemory::Memcpy(GOrigBytes, Orig, kPatchBytes);
			uint8 DetourBytes[kPatchBytes]{};
			BuildBranch16(DetourBytes, reinterpret_cast<void*>(&DetourCreatePhysicsMeshes));
			FPlatformMisc::MemoryBarrier();
			if (!WriteCodeBytes(Target, DetourBytes))
			{
				::munmap(TrampMem, PageSize);
				GTargetAddr = nullptr;
				GTrampoline = nullptr;
				GTrampPageSize = 0;
				return;
			}
			GbInstalled = true;
			UE_LOG(LogVotVMobile, Display, TEXT("[VotV_Mobile] Sync UBodySetup::CreatePhysicsMeshes hook installed target=%p tramp=%p"), Target, TrampMem);
		}

		void Uninstall()
		{
			if (!GbInstalled || !GTargetAddr) { return; }
			WriteCodeBytes(GTargetAddr, GOrigBytes);
			GbInstalled = false;
			UE_LOG(LogVotVMobile, Display, TEXT("[VotV_Mobile] Sync UBodySetup::CreatePhysicsMeshes hook removed (syncRemapped=%d)"), GSyncRemapCount.GetValue());
		}
	}
#endif

#if PLATFORM_ANDROID
	static bool IsBlockedAndroidDebugExecCommand(const FString& Command)
	{
		return Command.Contains(TEXT("viewmode"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("ToggleDebugCamera"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("EnableGDT"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("RECOMPILESHADERS"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("PROFILEGPU"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("FocusNextPIEWindow"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("FocusLastPIEWindow"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("ToggleImmersive"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("ToggleFullscreen"), ESearchCase::IgnoreCase)
			|| Command.Contains(TEXT("shot showui"), ESearchCase::IgnoreCase);
	}

	static bool IsBlockedAndroidDebugExecKey(const FKey& Key)
	{
		return Key == EKeys::F1
			|| Key == EKeys::F2
			|| Key == EKeys::F3
			|| Key == EKeys::F4
			|| Key == EKeys::F5
			|| Key == EKeys::F9
			|| Key == EKeys::F11
			|| Key == EKeys::Semicolon
			|| Key == EKeys::Apostrophe
			|| Key == EKeys::Quote;
	}

	static bool IsBlockedAndroidDebugExecBinding(const FKey& Key, const FString& Command)
	{
		return IsBlockedAndroidDebugExecKey(Key) || IsBlockedAndroidDebugExecCommand(Command);
	}

	static FString ExtractConfigKeyName(const FString& Entry)
	{
		const int32 KeyPos = Entry.Find(TEXT("Key="), ESearchCase::IgnoreCase);
		if (KeyPos == INDEX_NONE)
		{
			return FString();
		}
		int32 Cursor = KeyPos + 4;
		while (Cursor < Entry.Len() && (FChar::IsWhitespace(Entry[Cursor]) || Entry[Cursor] == TCHAR('"')))
		{
			++Cursor;
		}
		const int32 Start = Cursor;
		while (Cursor < Entry.Len())
		{
			const TCHAR Ch = Entry[Cursor];
			if (Ch == TCHAR(',') || Ch == TCHAR(')') || Ch == TCHAR('"') || FChar::IsWhitespace(Ch))
			{
				break;
			}
			++Cursor;
		}
		return Entry.Mid(Start, Cursor - Start);
	}
#endif

	static void SanitizeDebugExecConfig()
	{
#if PLATFORM_ANDROID
		if (!GConfig || GInputIni.IsEmpty())
		{
			return;
		}
		TArray<FString> Entries;
		GConfig->GetArray(TEXT("/Script/Engine.PlayerInput"), TEXT("DebugExecBindings"), Entries, GInputIni);
		if (Entries.Num() == 0)
		{
			return;
		}

		TArray<FString> Filtered;
		Filtered.Reserve(Entries.Num());
		int32 RemovedCount = 0;
		for (const FString& Entry : Entries)
		{
			const FString KeyName = ExtractConfigKeyName(Entry);
			const FKey ParsedKey = KeyName.IsEmpty() ? EKeys::Invalid : FKey(*KeyName);
			if (IsBlockedAndroidDebugExecBinding(ParsedKey, Entry))
			{
				++RemovedCount;
			}
			else
			{
				Filtered.Add(Entry);
			}
		}

		if (RemovedCount > 0)
		{
			GConfig->SetArray(TEXT("/Script/Engine.PlayerInput"), TEXT("DebugExecBindings"), Filtered, GInputIni);
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_DEBUG_EXEC_CONFIG_STRIPPED: removed=%d remaining=%d"),
				RemovedCount, Filtered.Num());
		}
#endif
	}

	static void SanitizePlayerInputObject(UPlayerInput* PlayerInput, const TCHAR* Reason)
	{
#if PLATFORM_ANDROID
		if (!IsValid(PlayerInput) || PlayerInput->DebugExecBindings.Num() == 0)
		{
			return;
		}

		bool bHasBlocked = false;
		for (const FKeyBind& Bind : PlayerInput->DebugExecBindings)
		{
			if (IsBlockedAndroidDebugExecBinding(Bind.Key, Bind.Command))
			{
				bHasBlocked = true;
				break;
			}
		}
		if (!bHasBlocked)
		{
			return;
		}

		const int32 RemovedCount = PlayerInput->DebugExecBindings.RemoveAll(
			[](const FKeyBind& Bind)
			{
				return IsBlockedAndroidDebugExecBinding(Bind.Key, Bind.Command);
			});
		if (RemovedCount > 0)
		{
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_DEBUG_EXEC_STRIPPED: reason=%s input=%s removed=%d remaining=%d"),
				Reason ? Reason : TEXT("unknown"), *GetPathNameSafe(PlayerInput), RemovedCount, PlayerInput->DebugExecBindings.Num());
		}
#endif
	}

	static void EnsureSaveDirectoriesAndRecoverUnnamedSaves()
	{
		IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
		const FString SaveGamesDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SaveGames"));
		const FString BinDir = FPaths::Combine(SaveGamesDir, TEXT("_bin"));
		PlatformFile.CreateDirectoryTree(*SaveGamesDir);
		PlatformFile.CreateDirectoryTree(*BinDir);

		// A VotV slot is a SET of files sharing one name (s_<n>, a_<n>, i_<n>, SPOOKY_<n>, plus *_f1 copies).
		// Copying only s_.sav produced incomplete slots, so no files are copied any more; we only report
		// unnamed slots (empty name usually means the mobile name-entry produced no text).
		const FString UnnamedSave = FPaths::Combine(SaveGamesDir, TEXT("s_.sav"));
		if (PlatformFile.FileExists(*UnnamedSave))
		{
			UE_LOG(LogVotVMobile, Warning, TEXT("MOBILE_SAVE_UNNAMED_SLOT: s_.sav exists (%lld bytes); slot name was empty when saved"),
				(long long)PlatformFile.FileSize(*UnnamedSave));
		}
	}

	static volatile int64 GLastMobileLowMemoryWarningSeconds = -1000;
	static volatile int32 GMobileAppInBackground = 0;

	static void MarkMobileLowMemoryPressure()
	{
		const int64 NowSeconds = FMath::Max<int64>(1, static_cast<int64>(FPlatformTime::Seconds()));
		FPlatformAtomics::AtomicStore(&GLastMobileLowMemoryWarningSeconds, NowSeconds);
	}

	static void ApplyMobileMemoryLimits(const TCHAR* Reason, int32 RenderTargetPoolMinLimit = 32, bool bDuringMapLoad = false)
	{
#if PLATFORM_ANDROID
		const bool bFollowGame = (GetMobileGraphicsSettings().QualityPreset == 3);
		const bool bIsWorldTick = Reason && FCString::Strcmp(Reason, TEXT("WorldTick")) == 0;
		static TMap<FString, int32> LastLoggedWorldTickLimits;
		auto ShouldLogClamp = [bIsWorldTick](const TCHAR* Name, int32 NewValue) -> bool
		{
			if (!bIsWorldTick)
			{
				return true;
			}
			const FString Key(Name);
			if (const int32* PrevLogged = LastLoggedWorldTickLimits.Find(Key))
			{
				if (*PrevLogged == NewValue)
				{
					return false;
				}
			}
			LastLoggedWorldTickLimits.Add(Key, NewValue);
			return true;
		};

		// The original desktop setSettings graph and Scalability.ini re-apply desktop
		// pools/effects after map loads. Clamp runtime memory and GPU overhead without
		// blocking sg.* scalability changes or altering read-only/shader-permutation CVars.
		auto ClampIntMax = [Reason, &ShouldLogClamp](const TCHAR* Name, int32 Limit, bool bTreatNonPositiveAsUnlimited, EConsoleVariableFlags SetBy)
		{
			if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
			{
				if (Variable->TestFlags(ECVF_ReadOnly) || (Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCommandline) { return; }
				const int32 Before = Variable->GetInt();
				const bool bExceeds = bTreatNonPositiveAsUnlimited ? (Before <= 0 || Before > Limit) : (Before > Limit);
				if (bExceeds)
				{
					Variable->ClearFlags(ECVF_SetByMask);
					Variable->Set(Limit, SetBy);
					if (ShouldLogClamp(Name, Limit))
					{
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_MEMORY_LIMIT: %s %d -> %d reason=%s"), Name, Before, Limit, Reason);
					}
				}
			}
		};
		auto EnsureIntMin = [Reason, &ShouldLogClamp](const TCHAR* Name, int32 MinValue, EConsoleVariableFlags SetBy)
		{
			if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
			{
				if (Variable->TestFlags(ECVF_ReadOnly) || (Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByCommandline) { return; }
				const int32 Before = Variable->GetInt();
				if (Before < MinValue)
				{
					Variable->ClearFlags(ECVF_SetByMask);
					Variable->Set(MinValue, SetBy);
					if (ShouldLogClamp(Name, MinValue))
					{
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_MEMORY_LIMIT: %s %d -> %d reason=%s"), Name, Before, MinValue, Reason);
					}
				}
			}
		};
		const bool bInBackground = (FPlatformAtomics::AtomicRead(&GMobileAppInBackground) != 0)
			|| (Reason && FCString::Strcmp(Reason, TEXT("EnterBackground")) == 0);
		const bool bLowRam = IsMobileLowRamModeActive();
		UpdateMobileStreamingBudget(bInBackground, bDuringMapLoad, FPlatformMemory::GetStats().AvailablePhysical, Reason);
		if (bLowRam)
		{
			EnsureIntMin(TEXT("r.Streaming.MipBias"), 1, ECVF_SetByConsole);
		}
		else
		{
			ClampIntMax(TEXT("r.Streaming.MipBias"), 0, false, ECVF_SetByConsole);
		}
		{
			const int32 EffectiveRtLimit = bLowRam ? FMath::Min(RenderTargetPoolMinLimit, 16) : RenderTargetPoolMinLimit;
			const int32 TargetRtPoolMin = bInBackground ? FMath::Min(EffectiveRtLimit, 16) : FMath::Min(96, EffectiveRtLimit);
			if (IConsoleVariable* RtVar = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RenderTargetPoolMin")))
			{
				if (!RtVar->TestFlags(ECVF_ReadOnly) && (RtVar->GetFlags() & ECVF_SetByMask) != ECVF_SetByCommandline)
				{
					const int32 Before = RtVar->GetInt();
					if (Before != TargetRtPoolMin)
					{
						RtVar->ClearFlags(ECVF_SetByMask);
						RtVar->Set(TargetRtPoolMin, ECVF_SetByConsole);
						if (ShouldLogClamp(TEXT("r.RenderTargetPoolMin"), TargetRtPoolMin))
						{
							UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_MEMORY_LIMIT: r.RenderTargetPoolMin %d -> %d reason=%s"), Before, TargetRtPoolMin, Reason);
						}
					}
				}
			}
		}
		EnsureIntMin(TEXT("r.Streaming.LimitPoolSizeToVRAM"), 1, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.Streaming.UseFixedPoolSize"), 0, false, ECVF_SetByConsole);
		EnsureIntMin(TEXT("r.Streaming.UsePerTextureBias"), 1, ECVF_SetByConsole);
		EnsureIntMin(TEXT("au.DisableAutomaticPrecache"), 1, ECVF_SetByConsole);
		// Enforce hard mobile GPU/memory safety ceilings even when QualityPreset == 3 (FollowGame),
		// because desktop setSettings / console graphs re-apply expensive overrides after map load.
		ClampIntMax(TEXT("r.SSR.Quality"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SSGI.Enable"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SSGI.Quality"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.MotionBlurQuality"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SceneColorFringeQuality"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.VolumetricFog"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SkyLight.RealTimeReflectionCapture"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SSS.Quality"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SSS.Scale"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.DistanceFieldShadowing"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.DistanceFieldAO"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.ParticleLightQuality"), 1, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.SeparateTranslucency"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.ContactShadows"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.HZBOcclusion"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.AllowPointLightCubemapShadows"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.TranslucencyVolumeBlur"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.Shadow.PerObject"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.AmbientOcclusionLevels"), 0, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.AmbientOcclusionStaticFraction"), 0, false, ECVF_SetByConsole);
		if (!bFollowGame && !GetMobileGraphicsSettings().bAutoExposure)
		{
			ClampIntMax(TEXT("r.EyeAdaptationQuality"), 0, false, ECVF_SetByScalability);
		}
		else
		{
			ClampIntMax(TEXT("r.EyeAdaptationQuality"), 2, false, ECVF_SetByScalability);
		}
		ClampIntMax(TEXT("r.BloomQuality"), 3, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.DepthOfFieldQuality"), 1, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.RefractionQuality"), 1, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.LensFlareQuality"), 1, false, ECVF_SetByConsole);
		EnsureIntMin(TEXT("r.Bloom.HalfResolutionFFT"), 1, ECVF_SetByConsole);
		ClampIntMax(TEXT("r.TranslucencyLightingVolumeDim"), 24, false, ECVF_SetByConsole);
		ClampIntMax(TEXT("FX.MaxCPUParticlesPerEmitter"), GetMobileCpuParticleCap(), true, ECVF_SetByConsole);
		ClampIntMax(TEXT("t.MaxFPS"), 120, true, ECVF_SetByConsole);
		// Material quality is owned by the graphics command bridge, not a timer.
		EnsureIntMin(TEXT("r.TonemapperFilm"), 1, ECVF_SetByConsole);
		if (GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5)
		{
			ClampIntMax(TEXT("r.SceneColorFormat"), 3, true, ECVF_SetByConsole);
		}
		if (bFollowGame)
		{
			// Cap maximum shadow/foliage/anisotropy cost in FollowGame mode with SetByScalability so sg.* stays switchable.
			ClampIntMax(TEXT("r.Shadow.MaxResolution"), bLowRam ? 512 : 1024, false, ECVF_SetByScalability);
			ClampIntMax(TEXT("r.Shadow.MaxCSMResolution"), bLowRam ? 512 : 1024, false, ECVF_SetByScalability);
			ClampIntMax(TEXT("r.Shadow.CSM.MaxCascades"), (!bLowRam && GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5) ? 2 : 1, false, ECVF_SetByScalability);
			ClampIntMax(TEXT("r.MaxAnisotropy"), bLowRam ? 2 : 4, false, ECVF_SetByScalability);
			auto ClampFloatMax = [](const TCHAR* Name, float Limit)
			{
				if (IConsoleVariable* Var = IConsoleManager::Get().FindConsoleVariable(Name))
				{
					if (!Var->TestFlags(ECVF_ReadOnly) && (Var->GetFlags() & ECVF_SetByMask) != ECVF_SetByCommandline && Var->GetFloat() > Limit)
					{
						Var->ClearFlags(ECVF_SetByMask);
						Var->Set(Limit, ECVF_SetByScalability);
					}
				}
			};
			ClampFloatMax(TEXT("r.Shadow.DistanceScale"), 1.00f);
			ClampFloatMax(TEXT("foliage.DensityScale"), 1.00f);
			ClampFloatMax(TEXT("grass.DensityScale"), 1.00f);
			ClampFloatMax(TEXT("r.ScreenPercentage"), 100.0f);
		}
		if (!bFollowGame && GMaxRHIFeatureLevel < ERHIFeatureLevel::SM5)
		{
			ClampIntMax(TEXT("r.MobileMSAA"), 4, false, ECVF_SetByScalability);
		}
#endif
	}

	static void CollectActiveWorldBodySetups(TSet<UBodySetup*>& OutActive)
	{
		if (IsGarbageCollecting())
		{
			return;
		}
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_BeginDestroyed | RF_FinishDestroyed;
		for (TObjectIterator<UPrimitiveComponent> CompIt; CompIt; ++CompIt)
		{
			UPrimitiveComponent* Comp = *CompIt;
			if (!IsValid(Comp) || Comp->HasAnyFlags(SkipFlags) || Comp->IsTemplate() || Comp->IsUnreachable())
			{
				continue;
			}
			UWorld* World = Comp->GetWorld();
			if (!Comp->IsRegistered() || !IsValid(World) || World->bIsTearingDown)
			{
				continue;
			}
			if (!Comp->IsA<UShapeComponent>())
			{
				if (UBodySetup* CompBS = Comp->GetBodySetup())
				{
					OutActive.Add(CompBS);
				}
			}
			if (const USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Comp))
			{
				if (UPhysicsAsset* PhysAsset = SkelComp->GetPhysicsAsset())
				{
					for (USkeletalBodySetup* SkelBS : PhysAsset->SkeletalBodySetups)
					{
						if (IsValid(SkelBS))
						{
							OutActive.Add(SkelBS);
						}
					}
				}
			}
		}
	}

	static void TrimInactivePhysicsMeshes(const TCHAR* Reason)
	{
		TSet<UBodySetup*> ActiveBodySetups;
		CollectActiveWorldBodySetups(ActiveBodySetups);

		int32 ClearedCount = 0;
		int32 FlushedCookedCount = 0;
		uint64 FlushedCookedBytes = 0;
#if PLATFORM_ANDROID
		int32 SpilledCount = 0;
		uint64 SpilledBytesThisPass = 0;
		uint64 SpilledSinceTrim = 0;
		uint64 ActiveLoadedCookedBytes = 0;
		uint64 InactiveLoadedCookedBytes = 0;
		{
			FScopeLock Lock(&GBodySetupRemapLock);
			PhysicsDiskCache::PruneDeadEntriesLocked();
		}
#endif
		constexpr EObjectFlags LoadBusyFlags = RF_NeedInitialization | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects;
		for (TObjectIterator<UBodySetup> It; It; ++It)
		{
			UBodySetup* BS = *It;
			if (!IsValid(BS) || BS->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject | RF_BeginDestroyed | RF_FinishDestroyed) || BS->IsUnreachable())
			{
				continue;
			}
			const bool bActive = ActiveBodySetups.Contains(BS);
#if PLATFORM_ANDROID
			// Spill raw cooked PhysX data of unplaced/inactive catalog meshes to flash (~230-250 MiB saved on preLoad/menu).
			// DetourCreatePhysicsMeshes restores any spilled mesh transparently on demand with CRC32 verification.
			if (!bActive && !BS->bCreatedPhysicsMeshes && !BS->HasAnyFlags(LoadBusyFlags) &&
				!BS->HasAnyInternalFlags(EInternalObjectFlags::AsyncLoading))
			{
				int64 OneSpillBytes = 0;
				bool bDidSpill = false;
				{
					FScopeLock Lock(&GBodySetupRemapLock);
					bDidSpill = PhysicsDiskCache::SpillLocked(BS, OneSpillBytes);
				}
				if (bDidSpill && OneSpillBytes > 0)
				{
					++SpilledCount;
					SpilledBytesThisPass += static_cast<uint64>(OneSpillBytes);
					SpilledSinceTrim += static_cast<uint64>(OneSpillBytes);
					if (SpilledSinceTrim >= 32ULL * 1024ULL * 1024ULL)
					{
						SpilledSinceTrim = 0;
						FMemory::Trim(false);
					}
					continue;
				}
			}
#endif
			const bool bHasCooked = BS->CookedFormatData.Contains(NAME_VotV_PhysXGeneric);
			if (!bHasCooked) { continue; }
			FByteBulkData& Cooked = BS->CookedFormatData.GetFormat(NAME_VotV_PhysXGeneric);
			const bool bCookedLoaded = !Cooked.IsLocked() && Cooked.IsBulkDataLoaded();
			const int64 CookedBytes = bCookedLoaded ? FMath::Max<int64>(0, Cooked.GetBulkDataSize()) : 0;

			// Once an active BodySetup has built its live PhysX TriMeshes/ConvexMeshes, flush the
			// duplicate raw PhysXGeneric bulk bytes to avoid paying double RAM (~130-200 MiB).
			// Flushed setups are skipped by ClearPhysicsMeshes below so runtime collision is never lost.
			if (BS->bCreatedPhysicsMeshes && bActive && bCookedLoaded && CookedBytes > 0)
			{
				BS->bSharedCookedData = false;
				BS->CookedFormatData.FlushData();
				FlushedCookedBytes += static_cast<uint64>(CookedBytes);
				++FlushedCookedCount;
				continue;
			}
#if PLATFORM_ANDROID
			if (CookedBytes > 0)
			{
				uint64& LoadedBytes = bActive ? ActiveLoadedCookedBytes : InactiveLoadedCookedBytes;
				LoadedBytes += static_cast<uint64>(CookedBytes);
			}
#endif
			if (BS->bCreatedPhysicsMeshes && !bActive && CookedBytes > 0)
			{
				BS->ClearPhysicsMeshes();
				BS->bCreatedPhysicsMeshes = false;
				++ClearedCount;
			}
		}
#if PLATFORM_ANDROID
		if (SpilledSinceTrim > 0)
		{
			FMemory::Trim(false);
		}
		__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
			"MOBILE_PHYSICS_MEMORY: stage=%s activeSetups=%d clearedInactiveMeshes=%d flushedCooked=%d flushedCookedKiB=%llu spilledNow=%d spilledNowKiB=%llu spilledTotalKiB=%llu restored=%d activeLoadedCookedKiB=%llu inactiveLoadedCookedKiB=%llu",
			TCHAR_TO_UTF8(Reason), ActiveBodySetups.Num(), ClearedCount, FlushedCookedCount,
			static_cast<unsigned long long>(FlushedCookedBytes / 1024),
			SpilledCount, static_cast<unsigned long long>(SpilledBytesThisPass / 1024),
			static_cast<unsigned long long>(PhysicsDiskCache::GTotalSpilledBytes / 1024),
			PhysicsDiskCache::GRestoreCount,
			static_cast<unsigned long long>(ActiveLoadedCookedBytes / 1024),
			static_cast<unsigned long long>(InactiveLoadedCookedBytes / 1024));
#endif
		if (ClearedCount > 0 || FlushedCookedCount > 0)
		{
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_PHYSICS_TRIM: cleared=%d flushedCooked=%d (%llu KiB) active=%d reason=%s"),
				ClearedCount, FlushedCookedCount, static_cast<unsigned long long>(FlushedCookedBytes / 1024),
				ActiveBodySetups.Num(), Reason ? Reason : TEXT("unknown"));
		}
	}

	static void TrimIdleAudioResources(const TCHAR* Reason, bool bWaitForAudio = true)
	{
		if (!GEngine || !FApp::CanEverRenderAudio() || GExitPurge)
		{
			return;
		}
		FAudioDeviceManager* ADM = GEngine->GetAudioDeviceManager();
		if (!ADM)
		{
			return;
		}

		struct FAudioTrimTaskState
		{
			FCriticalSection EventLock;
			TArray<TWeakObjectPtr<USoundWave>> Candidates;
			int32 FreedCount = 0;
			int64 FreedBytes = 0;
			FThreadSafeBool bCompleted = false;
			FThreadSafeBool bAborted = false;
			FEvent* DoneEvent = nullptr;
		};

		TSharedRef<FAudioTrimTaskState, ESPMode::ThreadSafe> State = MakeShared<FAudioTrimTaskState, ESPMode::ThreadSafe>();
		TSet<const USoundBase*> ActiveComponentSounds;
		for (TObjectIterator<UAudioComponent> CompIt; CompIt; ++CompIt)
		{
			const UAudioComponent* AudioComp = *CompIt;
			if (IsValid(AudioComp) && AudioComp->Sound && AudioComp->IsPlaying())
			{
				ActiveComponentSounds.Add(AudioComp->Sound);
			}
		}

		const int32 MinPcmBytes = 32 * 1024;
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_BeginDestroyed | RF_FinishDestroyed;
		for (TObjectIterator<USoundWave> It; It; ++It)
		{
			USoundWave* Wave = *It;
			if (!IsValid(Wave) || Wave->HasAnyFlags(SkipFlags) || Wave->IsUnreachable())
			{
				continue;
			}
			// Never strip looping, virtualized, or realtime-decoded compressed waves (e.g. pool/river/ambience loops):
			// FreeResources(true) calls StopSoundsUsingResource() which permanently kills virtualized ambient AudioComponents
			// and releases single-use inline compressed OGG payloads while saving negligible RAM.
			if (Wave->bProcedural || Wave->bIsSourceBus || Wave->bLooping ||
				Wave->VirtualizationMode != EVirtualizationMode::Disabled ||
				Wave->DecompressionType == DTYPE_Streaming || Wave->DecompressionType == DTYPE_RealTime ||
				Wave->IsStreaming(nullptr))
			{
				continue;
			}
			if (Wave->AudioDecompressor != nullptr || ActiveComponentSounds.Contains(Wave))
			{
				continue;
			}
			// Only trim uncompressed PCM buffers (>= 32 KiB in Low-RAM mode, >= 128 KiB normal), never tiny compressed ResourceData.
			if (Wave->RawPCMData != nullptr && Wave->RawPCMDataSize >= MinPcmBytes)
			{
				State->Candidates.Add(Wave);
			}
		}

		if (State->Candidates.Num() == 0)
		{
			return;
		}

		if (bWaitForAudio) { State->DoneEvent = FPlatformProcess::GetSynchEventFromPool(true); }
		const int32 MaxFreedWaves = 256;
		FAudioThread::RunCommandOnAudioThread([ADM, State, bWaitForAudio, MinPcmBytes, MaxFreedWaves]()
		{
			if (!State->bAborted)
			{
				TSet<const USoundWave*> PlayingWaves;
				ADM->IterateOverAllDevices([&PlayingWaves](Audio::FDeviceId /*DeviceId*/, FAudioDevice* Device)
				{
					if (!Device) { return; }
					for (const FActiveSound* ActiveSound : Device->GetActiveSounds())
					{
						if (!ActiveSound) { continue; }
						if (const USoundWave* DirectWave = Cast<USoundWave>(ActiveSound->GetSound()))
						{
							PlayingWaves.Add(DirectWave);
						}
						for (const TPair<UPTRINT, FWaveInstance*>& Pair : ActiveSound->GetWaveInstances())
						{
							if (Pair.Value && Pair.Value->WaveData)
							{
								PlayingWaves.Add(Pair.Value->WaveData);
							}
						}
					}
				});

				// Apply the cap after filtering live waves so they cannot crowd
				// idle buffers out of every trim pass.
				for (const TWeakObjectPtr<USoundWave>& Candidate : State->Candidates)
				{
					if (State->bAborted || State->FreedCount >= MaxFreedWaves)
					{
						break;
					}
					USoundWave* Wave = Candidate.Get();
					if (!Wave || PlayingWaves.Contains(Wave) || Wave->AudioDecompressor != nullptr ||
						Wave->bLooping || Wave->VirtualizationMode != EVirtualizationMode::Disabled ||
						Wave->DecompressionType == DTYPE_RealTime ||
						!Wave->RawPCMData || Wave->RawPCMDataSize < MinPcmBytes)
					{
						continue;
					}
					const int64 ApproxBytes = int64(Wave->RawPCMDataSize);
					ADM->FreeResource(Wave);
					FMemory::Free(Wave->RawPCMData);
					Wave->RawPCMData = nullptr;
					Wave->RawPCMDataSize = 0;
					State->FreedBytes += ApproxBytes;
					++State->FreedCount;
				}
#if PLATFORM_ANDROID
				if (State->FreedCount > 0)
				{
					__android_log_print(ANDROID_LOG_INFO, "VotVMemory",
						"MOBILE_AUDIO_MEMORY: mode=%s candidates=%d freed=%d estimatedFreedKiB=%lld",
						bWaitForAudio ? "sync" : "periodic", State->Candidates.Num(), State->FreedCount,
						static_cast<long long>(State->FreedBytes / 1024));
				}
#endif
			}

			if (!bWaitForAudio && State->FreedCount > 0)
			{
				UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_AUDIO_TRIM: freed=%d idle waves (~%lld KB) candidates=%d reason=Periodic"),
					State->FreedCount, State->FreedBytes / 1024, State->Candidates.Num());
			}
			FScopeLock Lock(&State->EventLock);
			State->bCompleted = true;
			if (State->DoneEvent)
			{
				State->DoneEvent->Trigger();
			}
		});

		if (!bWaitForAudio) { return; }
		if (State->DoneEvent)
		{
			State->DoneEvent->Wait(100);
			FEvent* EventToReturn = nullptr;
			{
				FScopeLock Lock(&State->EventLock);
				State->bAborted = !State->bCompleted;
				EventToReturn = State->DoneEvent;
				State->DoneEvent = nullptr;
			}
			if (EventToReturn)
			{
				FPlatformProcess::ReturnSynchEventToPool(EventToReturn);
			}
		}
		if (State->bCompleted && State->FreedCount > 0)
		{
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_AUDIO_TRIM: freed=%d idle waves (~%lld KB) candidates=%d reason=%s"),
				State->FreedCount, State->FreedBytes / 1024, State->Candidates.Num(), Reason ? Reason : TEXT("unknown"));
		}
	}

	static bool bInMobileMemoryTrim = false;
#if PLATFORM_ANDROID
	static TAutoConsoleVariable<int32> PeriodicMemoryTrim(TEXT("votv.MobilePeriodicMemoryTrim"), 1,
		TEXT("Periodically release idle audio, physics, render targets and allocator pages on Untitled_1."));
#endif

	static void TrimMobileMemory(const TCHAR* Reason, int32 RenderTargetPoolMinLimit = 32, bool bInvokeEngineTrim = true, bool bDuringMapLoad = false)
	{
#if PLATFORM_ANDROID
		if (!IsInGameThread() || bInMobileMemoryTrim || IsEngineExitRequested() || IsGarbageCollecting())
		{
			return;
		}
		FMobileHangStage HangStage("TrimMobileMemory");
		TGuardValue<bool> TrimGuard(bInMobileMemoryTrim, true);
		const FPlatformMemoryStats BeforeStats = FPlatformMemory::GetStats();
		ApplyMobileMemoryLimits(Reason, RenderTargetPoolMinLimit, bDuringMapLoad);
		TrimIdleAudioResources(Reason);
		TrimInactivePhysicsMeshes(Reason);
		if (GEngine && GEngine->DefaultBloomKernelTexture && GEngine->DefaultBloomKernelTexture->Resource != nullptr)
		{
			GEngine->DefaultBloomKernelTexture->ReleaseResource();
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_BLOOM_TRIM: released unused DefaultBloomKernelTexture GPU resource reason=%s"), Reason ? Reason : TEXT("unknown"));
		}
		if (GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
		{
			ENQUEUE_RENDER_COMMAND(VotVTrimRenderTargetPool)(
				[](FRHICommandListImmediate& /*RHICmdList*/)
				{
					GRenderTargetPool.FreeUnusedResources();
				});
		}
		if (bInvokeEngineTrim && GEngine)
		{
			// Runs GC, RHIFlushResources(), FlushRenderingCommands(), and GetMemoryTrimDelegate().
			GEngine->TrimMemory();
		}
		else if (bDuringMapLoad && GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
		{
			FlushRenderingCommands();
		}
		if (bInvokeEngineTrim)
		{
			FMemory::Trim(true);
		}
		const FPlatformMemoryStats AfterStats = FPlatformMemory::GetStats();
		UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_MEMORY_TRIM: reason=%s usedMB=%llu->%llu availableMB=%llu->%llu"),
			Reason ? Reason : TEXT("unknown"),
			BeforeStats.UsedPhysical / (1024 * 1024), AfterStats.UsedPhysical / (1024 * 1024),
			BeforeStats.AvailablePhysical / (1024 * 1024), AfterStats.AvailablePhysical / (1024 * 1024));
#endif
	}

	static void DispatchLowMemoryTrim(const FString& Reason, bool bInvokeEngineTrim)
	{
#if PLATFORM_ANDROID
		static double LastLowMemoryTrimSeconds = -10.0;
		const double Now = FPlatformTime::Seconds();
		if (bInMobileMemoryTrim || IsEngineExitRequested() || (Now - LastLowMemoryTrimSeconds) < 3.0)
		{
			return;
		}
		if (IsInGameThread() && !IsGarbageCollecting())
		{
			LastLowMemoryTrimSeconds = Now;
			TrimMobileMemory(*Reason, 16, bInvokeEngineTrim);
		}
		else if (FTaskGraphInterface::IsRunning())
		{
			AsyncTask(ENamedThreads::GameThread, [Reason, bInvokeEngineTrim]()
			{
				const double TaskNow = FPlatformTime::Seconds();
				if (!bInMobileMemoryTrim && !IsEngineExitRequested() && !IsGarbageCollecting() && (TaskNow - LastLowMemoryTrimSeconds) >= 3.0)
				{
					LastLowMemoryTrimSeconds = TaskNow;
					TrimMobileMemory(*Reason, 16, bInvokeEngineTrim);
				}
			});
		}
#endif
	}

	static void OnAndroidMemoryWarning(const FGenericMemoryWarningContext& /*Context*/)
	{
#if PLATFORM_ANDROID
		const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
		const uint64 AvailableMB = Stats.AvailablePhysical / (1024ULL * 1024ULL);
		FPlatformMisc::LowLevelOutputDebugStringf(TEXT("VotVMobileMemoryWarning: usedMB=%llu availableMB=%llu\n"),
			Stats.UsedPhysical / (1024ULL * 1024ULL), AvailableMB);
		// UpdateOSMemoryStatus also notifies when recovering from low memory; only run full trim under pressure.
		if (AvailableMB > 0 && AvailableMB < 780ULL)
		{
			MarkMobileLowMemoryPressure();
			RecordMobileDiagEvent(TEXT("OOM_WARNING"), FString::Printf(TEXT("avail=%lluM"), AvailableMB), true);
			DispatchLowMemoryTrim(TEXT("OSMemoryWarning"), true);
		}
#endif
	}

	struct FVotVRetainerBoxAccessor : public URetainerBox
	{
		using URetainerBox::EffectMaterial;
		using URetainerBox::bRetainRender;
	};

	struct FVotVCameraManagerAccessor : public APlayerCameraManager
	{
		using APlayerCameraManager::PostProcessBlendCache;
	};

	static int32 SanitizePostProcessSettings(FPostProcessSettings& Settings, const UObject* Context, TSet<FName>& LoggedMaterials)
	{
		static const bool bDetailedDiagnostics = FParse::Param(FCommandLine::Get(), TEXT("VotVMobileDiagnostics"));
		int32 StrippedCount = 0;
		if (Settings.BloomMethod == EBloomMethod::BM_FFT)
		{
			// Prevent 32 MB DefaultBloomKernel FFT float16 upload and GPU FFT pass on mobile.
			Settings.bOverride_BloomMethod = true;
			Settings.BloomMethod = EBloomMethod::BM_SOG;
		}
		if (Settings.bOverride_ScreenPercentage)
		{
			// Never lock ScreenPercentage inside camera/volume overrides so r.ScreenPercentage applies cleanly.
			Settings.bOverride_ScreenPercentage = false;
		}
		for (FWeightedBlendable& Blendable : Settings.WeightedBlendables.Array)
		{
			if (!Blendable.Object)
			{
				continue;
			}

			if (const UMaterialInterface* Mat = Cast<UMaterialInterface>(Blendable.Object))
			{
				const UMaterial* BaseMat = Mat->GetMaterial();
				static const FName MainPackage(TEXT("/Game/materials/basic/PP_main"));
				static const FName OtherPackage(TEXT("/Game/materials/basic/NewMaterial8"));
				static const FName MainName(TEXT("PP_main"));
				static const FName OtherName(TEXT("NewMaterial8"));
				const FName MatPackage = Mat->GetOutermost()->GetFName();
				const FName BasePackage = BaseMat ? BaseMat->GetOutermost()->GetFName() : NAME_None;
				const bool bBlockedDesktopPP = (GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5) &&
					(MatPackage == MainPackage || MatPackage == OtherPackage ||
					 (BaseMat && ((BasePackage == MainPackage && BaseMat->GetFName() == MainName) ||
					 (BasePackage == OtherPackage && BaseMat->GetFName() == OtherName))));
				if (bBlockedDesktopPP || !VotVMobileRenderGuard::HasValidMobileShaderMap(Mat))
				{
					const FString MatPathStr = Mat->GetPathName();
					const FName MatPath(*MatPathStr);
					if (!LoggedMaterials.Contains(MatPath))
					{
						LoggedMaterials.Add(MatPath);
						UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] Stripped %s PostProcess blendable '%s' (base='%s') on '%s'."),
							bBlockedDesktopPP ? TEXT("incompatible-desktop") : TEXT("uncompiled"), *MatPathStr, *GetPathNameSafe(BaseMat), *GetPathNameSafe(Context));
					}
					Blendable.Weight = 0.0f;
					Blendable.Object = nullptr;
					++StrippedCount;
				}
				else if (Blendable.Weight > 0.0f && bDetailedDiagnostics)
				{
					const FString MatPathStr = Mat->GetPathName();
					const FString BasePathStr = GetPathNameSafe(BaseMat);
					const FString ContextName = GetPathNameSafe(Context);
					const FName ActiveKey(*FString::Printf(TEXT("%s|%s"), *MatPathStr, *ContextName));
					static TSet<FName> LoggedActivePPBlendables;
					if (!LoggedActivePPBlendables.Contains(ActiveKey))
					{
						LoggedActivePPBlendables.Add(ActiveKey);
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_POSTPROCESS_ACTIVE: context=%s mat=%s base=%s weight=%.3f"),
							*ContextName, *MatPathStr, *BasePathStr, Blendable.Weight);
					}
				}
			}
		}
		return StrippedCount;
	}
}

namespace VotVMobileRenderGuard
{
	bool HasValidMobileShaderMap(const UMaterialInterface* Mat)
	{
		if (!IsValid(Mat))
		{
			return false;
		}
		const ERHIFeatureLevel::Type FeatureLevel = GMaxRHIFeatureLevel;
		const FMaterialResource* Resource = Mat->GetMaterialResource(FeatureLevel);
		if (!Resource)
		{
			const UMaterial* BaseMat = Mat->GetMaterial();
			if (!BaseMat)
			{
				return false;
			}
			if (BaseMat != Mat && BaseMat->IsDefaultMaterial())
			{
				return false;
			}
			Resource = BaseMat->GetMaterialResource(FeatureLevel);
		}
		return Resource != nullptr && Resource->GetGameThreadShaderMap() != nullptr;
	}
}

namespace VotVMobileInputGuard
{
	void SanitizeControllerInput(APlayerController* PC)
	{
#if PLATFORM_ANDROID
		if (IsValid(PC))
		{
			SanitizePlayerInputObject(PC->PlayerInput, TEXT("ControllerInput"));
		}
#endif
	}

	void SanitizeAllPlayerInputs(const TCHAR* Reason)
	{
#if PLATFORM_ANDROID
		SanitizeDebugExecConfig();
		if (!UObjectInitialized())
		{
			return;
		}
		if (UPlayerInput* DefaultInput = GetMutableDefault<UPlayerInput>())
		{
			SanitizePlayerInputObject(DefaultInput, Reason);
		}
		if (UClass* ConfiguredClass = UInputSettings::GetDefaultPlayerInputClass())
		{
			if (UPlayerInput* ConfiguredCDO = Cast<UPlayerInput>(ConfiguredClass->GetDefaultObject(false)))
			{
				SanitizePlayerInputObject(ConfiguredCDO, Reason);
			}
		}
		for (TObjectIterator<UPlayerInput> It; It; ++It)
		{
			SanitizePlayerInputObject(*It, Reason);
		}
#endif
	}

	void EnsureLitViewportViewMode(const TCHAR* Reason)
	{
#if PLATFORM_ANDROID
		UGameViewportClient* ViewportClient = GEngine ? GEngine->GameViewport : nullptr;
		if (!IsValid(ViewportClient) || ViewportClient->bIsPlayInEditorViewport)
		{
			return;
		}
		if (ViewportClient->ViewModeIndex != VMI_Lit || ViewportClient->EngineShowFlags.ShaderComplexity)
		{
			const int32 PreviousViewMode = ViewportClient->ViewModeIndex;
			ViewportClient->ViewModeIndex = VMI_Lit;
			ApplyViewMode(VMI_Lit, true, ViewportClient->EngineShowFlags);
			UE_LOG(LogVotVMobile, Warning, TEXT("MOBILE_VIEWMODE_RESTORED: reason=%s previous=%d -> Lit(%d)"),
				Reason ? Reason : TEXT("unknown"), PreviousViewMode, int32(VMI_Lit));
		}
#endif
	}
}

class FVotV_MobileModule : public FDefaultGameModuleImpl
{
public:
	virtual void StartupModule() override
	{
#if PLATFORM_ANDROID
		extern FString GExternalFilePath;
		{
			FString SkyFixPakPath;
			if (InstallEmbeddedSkyFixPakAtBoot(GExternalFilePath, &SkyFixPakPath) && !SkyFixPakPath.IsEmpty())
			{
				if (FPakPlatformFile* PakPlatform = static_cast<FPakPlatformFile*>(FPlatformFileManager::Get().FindPlatformFile(TEXT("PakFile"))))
				{
					TArray<FString> MountedPaks;
					PakPlatform->GetMountedPakFilenames(MountedPaks);
					bool bAlreadyMounted = false;
					for (const FString& Mounted : MountedPaks)
					{
						if (Mounted.EndsWith(TEXT("VotV-Fix_13_P.pak"), ESearchCase::IgnoreCase))
						{
							bAlreadyMounted = true;
							break;
						}
					}
					if (!bAlreadyMounted)
					{
						const bool bMounted = PakPlatform->Mount(*SkyFixPakPath, 500);
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_SKYFIX_PAK_MOUNT: path=%s mounted=%d"), *SkyFixPakPath, bMounted ? 1 : 0);
					}
				}
			}
		}
		// The reused Windows pak has no Engine/Config/Android/AndroidEngine.ini.
		// Restore UE 4.27's actual Android backend names before Engine initializes audio.
		if (GConfig)
		{
			FString PreviousDevice;
			FString PreviousMixer;
			GConfig->GetString(TEXT("Audio"), TEXT("AudioDeviceModuleName"), PreviousDevice, GEngineIni);
			GConfig->GetString(TEXT("Audio"), TEXT("AudioMixerModuleName"), PreviousMixer, GEngineIni);
			GConfig->SetString(TEXT("Audio"), TEXT("AudioDeviceModuleName"), TEXT("AndroidAudio"), GEngineIni);
			GConfig->SetString(TEXT("Audio"), TEXT("AudioMixerModuleName"), TEXT("AudioMixerAndroid"), GEngineIni);
			GConfig->SetBool(TEXT("Audio"), TEXT("UseAudioMixer"), true, GEngineIni);
			GConfig->SetBool(TEXT("Audio"), TEXT("DisableAutomaticPrecache"), true, GEngineIni);
			// Match Windows headroom (-3 dB instead of Android default -6 dB) and raise channel cap
			// so dense maps like tutorial3 (95 active audio components) do not starve water/impact audio.
			GConfig->SetFloat(TEXT("Audio"), TEXT("PlatformHeadroomDB"), -3.0f, GEngineIni);
			const int32 TargetAudioChannels = IsMobileLowRamDevice() ? 32 : 64;
			GConfig->SetInt(TEXT("/Script/AndroidRuntimeSettings.AndroidRuntimeSettings"), TEXT("AudioMaxChannels"), TargetAudioChannels, GEngineIni);
			if (IConsoleVariable* AudioChannelsVar = IConsoleManager::Get().FindConsoleVariable(TEXT("au.SetAudioChannelCount")))
			{
				AudioChannelsVar->Set(TargetAudioChannels, ECVF_SetByCode);
			}
			UE_LOG(LogVotVMobile, Display, TEXT("ANDROID_AUDIO_CONFIG: device='%s' mixer='%s' -> AndroidAudio/AudioMixerAndroid (DisableAutomaticPrecache=1, Headroom=-3dB, MaxChannels=%d)"),
				*PreviousDevice, *PreviousMixer, TargetAudioChannels);
		}
		InitializeMobileCookedMaterialQuality();
		ApplyMobileMemoryLimits(TEXT("StartupModule"), 16);
		InstallMobileVulkanPsoDiag();
		RecordMobileEarlyBootStage("STARTUP_MODULE");
#if PLATFORM_ANDROID_ARM64
		if (UObjectInitialized() && UBodySetup::StaticClass() && UBodySetup::StaticClass()->GetDefaultObject(false))
		{
			BodySetupHook::Install();
		}
#endif
#endif
		EnsureSaveDirectoriesAndRecoverUnnamedSaves();
		VotVMobileInputGuard::SanitizeAllPlayerInputs(TEXT("StartupModule"));
		PostEngineInitHandle = FCoreDelegates::OnPostEngineInit.AddRaw(this, &FVotV_MobileModule::OnPostEngineInit);
		PostWorldInitHandle = FWorldDelegates::OnPostWorldInitialization.AddRaw(this, &FVotV_MobileModule::OnPostWorldInitialization);
		WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddRaw(this, &FVotV_MobileModule::OnWorldCleanup);
		LevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddRaw(this, &FVotV_MobileModule::OnLevelAddedToWorld);
		PostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddRaw(this, &FVotV_MobileModule::OnPostLoadMapWithWorld);
		PreLoadMapHandle = FCoreUObjectDelegates::PreLoadMap.AddRaw(this, &FVotV_MobileModule::OnPreLoadMap);
		WorldTickStartHandle = FWorldDelegates::OnWorldTickStart.AddRaw(this, &FVotV_MobileModule::OnWorldTick);
		WorldPreEndOfFrameHandle = FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.AddRaw(this, &FVotV_MobileModule::OnWorldPreEndOfFrame);
		WillEnterBackgroundHandle = FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddRaw(this, &FVotV_MobileModule::OnApplicationWillEnterBackground);
		HasEnteredForegroundHandle = FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddRaw(this, &FVotV_MobileModule::OnApplicationHasEnteredForeground);
		WillDeactivateHandle = FCoreDelegates::ApplicationWillDeactivateDelegate.AddRaw(this, &FVotV_MobileModule::OnApplicationWillDeactivate);
		HasReactivatedHandle = FCoreDelegates::ApplicationHasReactivatedDelegate.AddRaw(this, &FVotV_MobileModule::OnApplicationHasReactivated);
		MemoryTrimHandle = FCoreDelegates::GetMemoryTrimDelegate().AddRaw(this, &FVotV_MobileModule::OnMemoryTrimRequested);
		UnloadResourcesHandle = FCoreDelegates::ApplicationShouldUnloadResourcesDelegate.AddRaw(this, &FVotV_MobileModule::OnApplicationShouldUnloadResources);
		OutOfMemoryHandle = FCoreDelegates::GetOutOfMemoryDelegate().AddRaw(this, &FVotV_MobileModule::OnOutOfMemoryRequested);
#if PLATFORM_ANDROID
		if (FModuleManager::Get().ModuleExists(TEXT("VotV_Coop")))
		{
			IModuleInterface* CoopMod = FModuleManager::Get().LoadModule(TEXT("VotV_Coop"));
			UE_LOG(LogVotVMobile, Display, TEXT("[VotV_Mobile] LoadModule(VotV_Coop) -> %s"),
				CoopMod ? TEXT("LOADED") : TEXT("FAILED"));
		}
		else
		{
			UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] VotV_Coop module not registered in ModuleExists()"));
		}
#endif
		UE_LOG(LogVotVMobile, Display, TEXT("[VotV_Mobile] StartupModule registered mobile runtime compatibility & PhysX collision guards."));
	}

	virtual void ShutdownModule() override
	{
#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64 && !UE_BUILD_SHIPPING
		FCoreDelegates::OnBeginFrame.Remove(HangFrameHandle);
		StopMobileHangWatchdog();
#endif
		StopMobilePerfProbe(TEXT("module_shutdown"));
		StopMobileSkyProbe();
		ShutdownMobileSaveCommit();
		ResetMobileWorldBudget();
		ShutdownMobileRenderCandidates();
		ShutdownMobileHoverFix();
		ShutdownMobileSignalCache();
		ShutdownMobileGraphicsBudget();
#if PLATFORM_ANDROID
		PhysicsDiskCache::Shutdown();
		RecordMobileEarlyBootStage("CLEAN_EXIT");
		MarkMobileDiagnosticsCleanExit();
		if (bInstalledMemoryWarningHandler)
		{
			FPlatformMisc::SetMemoryWarningHandler(nullptr);
			bInstalledMemoryWarningHandler = false;
		}
		ShutdownMobileVulkanPsoDiag();
#if PLATFORM_ANDROID_ARM64
		BodySetupHook::Uninstall();
#endif
#endif
		if (FSlateApplication::IsInitialized() && TouchInput.IsValid())
		{
			FSlateApplication::Get().UnregisterInputPreProcessor(TouchInput);
		}
		TouchInput.Reset();
		FCoreDelegates::OnPostEngineInit.Remove(PostEngineInitHandle);
		FWorldDelegates::OnPostWorldInitialization.Remove(PostWorldInitHandle);
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedHandle);
		FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapHandle);
		FCoreUObjectDelegates::PreLoadMap.Remove(PreLoadMapHandle);
#if PLATFORM_ANDROID
		ShutdownOriginalPhysMaterials();
#endif
		FWorldDelegates::OnWorldTickStart.Remove(WorldTickStartHandle);
		FWorldDelegates::OnWorldPreSendAllEndOfFrameUpdates.Remove(WorldPreEndOfFrameHandle);
		FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Remove(WillEnterBackgroundHandle);
		FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(HasEnteredForegroundHandle);
		FCoreDelegates::ApplicationWillDeactivateDelegate.Remove(WillDeactivateHandle);
		FCoreDelegates::ApplicationHasReactivatedDelegate.Remove(HasReactivatedHandle);
		FCoreDelegates::GetMemoryTrimDelegate().Remove(MemoryTrimHandle);
		FCoreDelegates::ApplicationShouldUnloadResourcesDelegate.Remove(UnloadResourcesHandle);
		FCoreDelegates::GetOutOfMemoryDelegate().Remove(OutOfMemoryHandle);

		if (FSlateApplication::IsInitialized() && SlatePreTickHandle.IsValid())
		{
			FSlateApplication::Get().OnPreTick().Remove(SlatePreTickHandle);
			SlatePreTickHandle.Reset();
		}
	}

private:
	void OnApplicationWillEnterBackground()
	{
		StopMobilePerfProbe(TEXT("background"));
		StopMobileSkyProbe();
		bAppInBackground = true;
		FPlatformAtomics::AtomicStore(&GMobileAppInBackground, 1);
		TrimMobileMemory(TEXT("EnterBackground"), 16);
	}

	void OnApplicationHasEnteredForeground()
	{
		ResetMobileGraphicsFramePace();
		bAppInBackground = false;
		MarkMobileHangForeground();
		FPlatformAtomics::AtomicStore(&GMobileAppInBackground, 0);
		ApplyMobileMemoryLimits(TEXT("EnterForeground"), 32);
		UKismetSystemLibrary::ControlScreensaver(false);
	}

	void OnApplicationWillDeactivate()
	{
		if (!bDeactivatedPausedWatchdog)
		{
			bDeactivatedPausedWatchdog = true;
			SetMobileHangWatchdogPaused(true);
		}
	}

	void OnApplicationHasReactivated()
	{
		if (bDeactivatedPausedWatchdog)
		{
			bDeactivatedPausedWatchdog = false;
			SetMobileHangWatchdogPaused(false);
		}
	}

	void OnMemoryTrimRequested()
	{
		// Already inside UEngine::TrimMemory() (or our own TrimMobileMemory), so trim VotV subsystems without recursing into GEngine->TrimMemory().
		DispatchLowMemoryTrim(TEXT("MemoryTrimDelegate"), false);
	}

	void OnApplicationShouldUnloadResources()
	{
		DispatchLowMemoryTrim(TEXT("UnloadResourcesDelegate"), true);
	}

	void OnOutOfMemoryRequested()
	{
		MarkMobileLowMemoryPressure();
		RecordMobileDiagEvent(TEXT("OOM_DELEGATE"), TEXT("OutOfMemoryDelegate"), true);
		DispatchLowMemoryTrim(TEXT("OutOfMemoryDelegate"), false);
	}

	void OnPostEngineInit()
	{
#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64 && !UE_BUILD_SHIPPING
		StartMobileHangWatchdog(&GMobileAppInBackground);
		HangFrameHandle = FCoreDelegates::OnBeginFrame.AddStatic(&MarkMobileHangFrame);
#endif
		FMobileHangStage HangStage("PostEngineInit");
#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64
		BodySetupHook::Install();
#endif
		InstallMobileSaveCommit();
		InitializeMobileRenderCandidates();
		InitializeMobileDeviceDiagnosticsRuntime();
		RecordMobileEarlyBootStage("POST_ENGINE_INIT");
		InitializeMobileGraphicsBudget();
		InitializeMobileSignalCache();
		TickMobileSignalCache(true);
		VotVMobileInputGuard::SanitizeAllPlayerInputs(TEXT("PostEngineInit"));
		VotVMobileInputGuard::EnsureLitViewportViewMode(TEXT("PostEngineInit"));
		ApplyMobileMemoryLimits(TEXT("PostEngineInit"));
		if (GEngine && GEngine->DefaultBloomKernelTexture && GEngine->DefaultBloomKernelTexture->Resource != nullptr)
		{
			GEngine->DefaultBloomKernelTexture->ReleaseResource();
		}
		LogMobileMemorySnapshot(TEXT("PostEngineInit"));
#if PLATFORM_ANDROID
		InitializeOriginalPhysMaterials();
		RestoreLoadedPhysMaterials(nullptr, TEXT("PostEngineInit"));
		FPlatformMisc::SetMemoryWarningHandler(&OnAndroidMemoryWarning);
		bInstalledMemoryWarningHandler = true;
		if (FSlateApplication::IsInitialized() && !TouchInput.IsValid())
		{
			TouchInput = MakeShared<FMobileTouchInput>();
			FSlateApplication::Get().RegisterInputPreProcessor(TouchInput, 0);
		}
#endif
		if (FSlateApplication::IsInitialized() && !SlatePreTickHandle.IsValid())
		{
			SlatePreTickHandle = FSlateApplication::Get().OnPreTick().AddRaw(this, &FVotV_MobileModule::OnSlatePreTick);
		}
#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64
		BodySetupHook::Install();
#endif
		UKismetSystemLibrary::ControlScreensaver(false);
		RunCompatibilitySweep(TEXT("PostEngineInit"));
	}

	void OnPostWorldInitialization(UWorld* World, const UWorld::InitializationValues /*IVS*/)
	{
		EnsureSaveDirectoriesAndRecoverUnnamedSaves();
		VotVMobileInputGuard::SanitizeAllPlayerInputs(TEXT("PostWorldInit"));
		TickMobileSignalCache(true);
		LogMobileMemorySnapshot(World ? *FString::Printf(TEXT("WorldInitialized:%s"), *World->GetName()) : TEXT("WorldInitialized"));
		AttemptedTextures.Empty();
		bRescanLoadedBodySetups = true;
		bRescanLoadedTextures = true;
		RepairedRVTComponents.Empty();
		RunCompatibilitySweep(World ? *FString::Printf(TEXT("PostWorldInit:%s"), *World->GetName()) : TEXT("PostWorldInit"));
	}

	void OnWorldCleanup(UWorld* World, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
	{
#if PLATFORM_ANDROID
		if (World && World->IsGameWorld())
		{
			LogMobileMemoryCheckpoint("world_cleanup", *World->GetName(), MemoryTravelId);
		}
#endif
		AttemptedTextures.Empty();
		bRescanLoadedBodySetups = true;
		bRescanLoadedTextures = true;
		RepairedLandscapes.Empty();
		RepairedRVTComponents.Empty();
		if (World) { LateRVTScannedWorlds.Remove(FObjectKey(World)); }
	}

	void OnLevelAddedToWorld(ULevel* /*InLevel*/, UWorld* InWorld)
	{
		RunCompatibilitySweep(InWorld ? TEXT("LevelAddedToWorld") : TEXT("LevelAddedNull"));
		if (IsInGameThread() && GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
		{
			RepairSplineAndVirtualTexturePrimitives(InWorld);
		}
	}

	void OnPostLoadMapWithWorld(UWorld* LoadedWorld)
	{
		if (bLoadMapPausedWatchdog)
		{
			SetMobileHangWatchdogPaused(false);
			bLoadMapPausedWatchdog = false;
		}
		FMobileHangStage HangStage("PostLoadMap");
#if PLATFORM_ANDROID
		const FString LoadedShortName = LoadedWorld ? LoadedWorld->GetName() : FString();
		const bool bLoadedMenuOrPreLoad = LoadedShortName.Equals(TEXT("preLoad"), ESearchCase::IgnoreCase) ||
			LoadedShortName.Equals(TEXT("menu"), ESearchCase::IgnoreCase);
		const bool bLowRamPostLoad = IsMobileLowRamModeActive();
		FPlatformAtomics::AtomicStore(&GDeferCatalogPhysicsMeshes, bLoadedMenuOrPreLoad ? 1 : 0);
		if (LoadedWorld && LoadedWorld->IsGameWorld())
		{
			MemoryCheckpointWorld = LoadedWorld;
			MemoryCheckpointStartSeconds = FPlatformTime::Seconds();
			NextMemoryCheckpoint = 0;
			bPendingMenuPropCleanup = false;
			MenuCleanupStage = 0;
			LogMobileMemoryCheckpoint("map_loaded", *LoadedWorld->GetName(), MemoryTravelId, 0.0);
			RecordMobileDiagEvent(TEXT("MAP_LOAD"), LoadedWorld->GetName(), true);
			if (LoadedShortName.Equals(TEXT("preLoad"), ESearchCase::IgnoreCase))
			{
				RecordMobileEarlyBootStage("PRELOAD_LOADED");
			}
			else if (LoadedShortName.Equals(TEXT("menu"), ESearchCase::IgnoreCase))
			{
				RecordMobileEarlyBootStage("MENU_LOADED");
			}
			else
			{
				RecordMobileEarlyBootStage("GAME_LOADED");
			}
		}
#endif
		ApplyMobileMemoryLimits(TEXT("PostLoadMap"), bLoadedMenuOrPreLoad ? 16 : 32, true);
		NotifyMobileGraphicsPostLoad();
		LogMobileMemorySnapshot(LoadedWorld ? *FString::Printf(TEXT("MapLoaded:%s"), *LoadedWorld->GetName()) : TEXT("MapLoaded"));
		const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
		UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_MAP_MEMORY: loaded=%s usedMB=%llu availableMB=%llu"),
			*GetPathNameSafe(LoadedWorld), Stats.UsedPhysical / (1024 * 1024), Stats.AvailablePhysical / (1024 * 1024));
#if PLATFORM_ANDROID
		RestoreLoadedPhysMaterials(LoadedWorld, TEXT("PostLoadMap"));
		EnsureAndroidAssetFolder(LoadedWorld, true);
#endif
		bRescanLoadedTextures = true;
		RunCompatibilitySweep(LoadedWorld ? *LoadedWorld->GetPathName() : TEXT("PostLoadMap"));
		VotVMobileInputGuard::SanitizeAllPlayerInputs(TEXT("PostLoadMap"));
		VotVMobileInputGuard::EnsureLitViewportViewMode(TEXT("PostLoadMap"));
		if (IsInGameThread() && GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
		{
			RepairSplineAndVirtualTexturePrimitives(LoadedWorld);
			if (HasDetailedMobileDiagnostics())
			{
				LogMaterialsWithoutMobileShaderMap(LoadedWorld ? *LoadedWorld->GetName() : TEXT("PostLoadMap"));
			}
		}
#if PLATFORM_ANDROID
		// Evict ~480 MiB of ConstantQNRT signal blobs immediately after preLoad/menu (or Low-RAM / tight RAM map loads)
		// instead of letting them sit uncompressed in RAM until the user presses Play.
		const uint64 PostLoadAvailMB = FPlatformMemory::GetStats().AvailablePhysical / (1024ULL * 1024ULL);
		if (!bAppInBackground && (bLoadedMenuOrPreLoad || bLowRamPostLoad || (PostLoadAvailMB > 0 && PostLoadAvailMB < 1024ULL)))
		{
			FMobileHangStage PostLoadSignalFlush("PostLoadSignalCacheFlush");
			FlushMobileSignalCacheBeforeMapLoad(bLowRamPostLoad ? 14.0 : 10.0);
		}
		const bool bFullPostLoadTrim = bLoadedMenuOrPreLoad || bLowRamPostLoad;
		TrimMobileMemory(TEXT("PostLoadMapImmediate"), (bAppInBackground || bLoadedMenuOrPreLoad || bLowRamPostLoad) ? 16 : 32, bFullPostLoadTrim, true);
#else
		TrimMobileMemory(TEXT("PostLoadMapImmediate"), bAppInBackground ? 16 : 32, false, true);
#endif
		FMemory::Trim(true);
#if PLATFORM_ANDROID
		if (LoadedWorld && LoadedWorld->IsGameWorld())
		{
			LogMobileMemoryCheckpoint("post_load_trim", *LoadedWorld->GetName(), MemoryTravelId,
				FPlatformTime::Seconds() - MemoryCheckpointStartSeconds);
		}
#endif
		bPendingPostLoadMemoryTrim = true;
		PendingPostLoadMemoryTrimAtSeconds = FPlatformTime::Seconds() + 3.0;
	}

	void OnPreLoadMap(const FString& Map)
	{
#if PLATFORM_ANDROID
		++MemoryTravelId;
		MemoryCheckpointWorld.Reset();
		LogMobileMemoryCheckpoint("travel_begin", *Map, MemoryTravelId);
		RecordMobileDiagEvent(TEXT("TRAVEL_BEGIN"), FPackageName::GetShortName(Map), true);
#endif
		if (!bLoadMapPausedWatchdog)
		{
			SetMobileHangWatchdogPaused(true);
			bLoadMapPausedWatchdog = true;
		}
		FMobileHangStage HangStage("PreLoadMap");
		StopMobileSkyProbe();
		ResetMobileWorldBudget();
		NotifyMobileGraphicsPreLoad();
		MarkMobilePerfMapTransition(Map);
		bPendingPostLoadMemoryTrim = false;
		ApplyMobileMemoryLimits(TEXT("PreLoadMap"), bAppInBackground ? 16 : 32, true);
#if PLATFORM_ANDROID
		const FString ShortMap = FPackageName::GetShortName(Map);
		const bool bTargetIsMenuOrPreLoad = ShortMap.Equals(TEXT("preLoad"), ESearchCase::IgnoreCase) ||
			ShortMap.Equals(TEXT("menu"), ESearchCase::IgnoreCase);
		const bool bLowRamPreLoad = IsMobileLowRamModeActive();
		// Allow on-demand PhysX mesh builds for playable maps; defer catalog StaticMesh::PostLoad builds on preLoad/menu.
		FPlatformAtomics::AtomicStore(&GDeferCatalogPhysicsMeshes, bTargetIsMenuOrPreLoad ? 1 : 0);

		const FPlatformMemoryStats SignalCheckStats = FPlatformMemory::GetStats();
		if (!bAppInBackground)
		{
			FMobileHangStage SignalFlushStage("PreLoadSignalCacheFlush");
			FlushMobileSignalCacheBeforeMapLoad(bLowRamPreLoad ? 14.0 : 12.0);
		}
		if (!bAppInBackground &&
			!IStreamingManager::HasShutdown() && IStreamingManager::Get().IsStreamingEnabled() &&
			IStreamingManager::Get().IsTextureStreamingEnabled())
		{
			const IConsoleVariable* Pool = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Streaming.PoolSize"));
			const int32 TargetPoolMB = Pool ? Pool->GetInt() : 0;
			const FPlatformMemoryStats Before = FPlatformMemory::GetStats();
			const uint64 MipTrimThreshold = bLowRamPreLoad ? (1536ULL * 1024ULL * 1024ULL) : (900ULL * 1024ULL * 1024ULL);
			if (TargetPoolMB > 0 && (bLowRamPreLoad || (Before.AvailablePhysical > 0 && Before.AvailablePhysical <= MipTrimThreshold)))
			{
				constexpr int64 MiB = 1024 * 1024;
				const int64 DropBytes = FMath::Clamp<int64>(GTexturePoolSize - int64(TargetPoolMB) * MiB, 32 * MiB, 160 * MiB);
				if (DropBytes > 0)
				{
					FMobileHangStage MipTrimStage("PreLoadMapMipTrim");
					IRenderAssetStreamingManager& Streaming = IStreamingManager::Get().GetRenderAssetStreamingManager();
					Streaming.StreamOutTextureData(DropBytes);
					const int32 Pending = Streaming.BlockTillAllRequestsFinished(0.15f);
					const FPlatformMemoryStats After = FPlatformMemory::GetStats();
					UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_PRELOAD_MIP_TRIM: map=%s requestedMiB=%lld pending=%d availableMiB=%llu->%llu"),
						*Map, DropBytes / MiB, Pending, Before.AvailablePhysical / MiB, After.AvailablePhysical / MiB);
				}
			}
		}
#endif
		LogMobileMemorySnapshot(*FString::Printf(TEXT("BeforeMap:%s"), *Map));
		// Reclaim idle audio/physics/render-target/allocator memory before LoadMap peaks; force full GC on Low-RAM / menu / low avail.
#if PLATFORM_ANDROID
		const bool bCriticalPreLoadTrim = bLowRamPreLoad || bTargetIsMenuOrPreLoad ||
			(SignalCheckStats.AvailablePhysical > 0 && SignalCheckStats.AvailablePhysical <= 900ULL * 1024ULL * 1024ULL);
		TrimMobileMemory(TEXT("PreLoadMapTrim"), (bAppInBackground || bLowRamPreLoad) ? 16 : 32, bCriticalPreLoadTrim, true);
#else
		TrimMobileMemory(TEXT("PreLoadMapTrim"), bAppInBackground ? 16 : 32, false, true);
#endif
		FMemory::Trim(true);
#if PLATFORM_ANDROID
		LogMobileMemoryCheckpoint("travel_ready", *Map, MemoryTravelId);
#endif
		const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
		UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_MAP_MEMORY: loading=%s usedMB=%llu availableMB=%llu"),
			*Map, Stats.UsedPhysical / (1024 * 1024), Stats.AvailablePhysical / (1024 * 1024));
	}

#if PLATFORM_ANDROID
	void EnsureAndroidAssetFolder(UWorld* World, bool bLogAlways)
	{
		const FString TargetDir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Assets"));
		static bool bAssetDirsCreated = false;
		if (!bAssetDirsCreated)
		{
			bAssetDirsCreated = true;
			IFileManager::Get().MakeDirectory(*TargetDir, true);
			IFileManager::Get().MakeDirectory(*FPaths::Combine(TargetDir, TEXT("icons")), true);
			IFileManager::Get().MakeDirectory(*FPaths::Combine(TargetDir, TEXT("icons/items")), true);
			IFileManager::Get().MakeDirectory(*FPaths::Combine(TargetDir, TEXT("icons/signals")), true);
		}
		if (!IsValid(World)) { return; }
		AGameModeBase* GM = World->GetAuthGameMode();
		if (!IsValid(GM)) { return; }
		FProperty* Prop = GM->GetClass()->FindPropertyByName(TEXT("assetFolder"));
		if (!Prop) { Prop = GM->GetClass()->FindPropertyByName(TEXT("AssetFolder")); }
		if (FStrProperty* StrProp = CastField<FStrProperty>(Prop))
		{
			const FString CurrentVal = StrProp->GetPropertyValue_InContainer(GM);
			if (CurrentVal.IsEmpty() ||
				CurrentVal.StartsWith(TEXT("C:"), ESearchCase::IgnoreCase) ||
				CurrentVal.StartsWith(TEXT("D:"), ESearchCase::IgnoreCase) ||
				CurrentVal.Contains(TEXT(":")) ||
				CurrentVal.Contains(TEXT("\\")) ||
				CurrentVal.Contains(TEXT("AppData"), ESearchCase::IgnoreCase))
			{
				StrProp->SetPropertyValue_InContainer(GM, TargetDir);
				if (bLogAlways || CurrentVal != TargetDir)
				{
					UE_LOG(LogVotVMobile, Display, TEXT("[VotV_Mobile] Initialized GameMode assetFolder to %s (was '%s')"), *TargetDir, *CurrentVal);
				}
			}
		}
	}

	void TickMobileIconSync(UWorld* World, double Now)
	{
		if (!IsValid(World) || !World->IsGameWorld() || World->bIsTearingDown || IsGarbageCollecting() || IsEngineExitRequested())
		{
			return;
		}
		if (IconSyncWorld.Get() != World)
		{
			IconSyncWorld = World;
			LastSyncedIconNames = 0;
			LastSyncedIconTexs = 0;
			NextIconSyncCheck = 0.0;
		}
		if (Now < NextIconSyncCheck) { return; }
		NextIconSyncCheck = Now + 0.5;

		EnsureAndroidAssetFolder(World, false);

		AGameModeBase* GM = World->GetAuthGameMode();
		UGameInstance* GI = World->GetGameInstance();
		if (!IsValid(GM) || !IsValid(GI)) { return; }

		auto ReadObjProp = [](UObject* Obj, const TCHAR* PropName) -> UObject*
		{
			if (!IsValid(Obj)) { return nullptr; }
			if (FObjectPropertyBase* P = CastField<FObjectPropertyBase>(Obj->GetClass()->FindPropertyByName(PropName)))
			{
				return P->GetObjectPropertyValue_InContainer(Obj);
			}
			return nullptr;
		};

		UObject* PropRenderer = ReadObjProp(GM, TEXT("propRenderer"));
		if (!IsValid(PropRenderer)) { return; }

		int32 NamesCount = 0;
		if (FArrayProperty* NamesProp = CastField<FArrayProperty>(PropRenderer->GetClass()->FindPropertyByName(TEXT("names"))))
		{
			FScriptArrayHelper Helper(NamesProp, NamesProp->ContainerPtrToValuePtr<void>(PropRenderer));
			NamesCount = Helper.Num();
		}

		int32 TexCount = 0;
		int32 NonNullTexs = 0;
		if (FArrayProperty* TexProp = CastField<FArrayProperty>(GI->GetClass()->FindPropertyByName(TEXT("texs_GAMEINST"))))
		{
			FScriptArrayHelper Helper(TexProp, TexProp->ContainerPtrToValuePtr<void>(GI));
			TexCount = Helper.Num();
			if (TexCount > 0 && (TexCount != LastSyncedIconTexs || NamesCount != LastSyncedIconNames))
			{
				if (FObjectPropertyBase* InnerObj = CastField<FObjectPropertyBase>(TexProp->Inner))
				{
					for (int32 i = 0; i < TexCount; ++i)
					{
						if (IsValid(InnerObj->GetObjectPropertyValue(Helper.GetRawPtr(i))))
						{
							++NonNullTexs;
						}
					}
				}
			}
		}

		if (NamesCount <= 0 || TexCount <= 0) { return; }
		if (NamesCount == LastSyncedIconNames && TexCount == LastSyncedIconTexs) { return; }

		int32 Fins = -1;
		if (FIntProperty* FinsProp = CastField<FIntProperty>(PropRenderer->GetClass()->FindPropertyByName(TEXT("fins"))))
		{
			Fins = FinsProp->GetPropertyValue_InContainer(PropRenderer);
		}

		int32 HotbarRebuilt = 0;
		if (UObject* UI = ReadObjProp(GM, TEXT("playerInterface")))
		{
			if (UFunction* Fn = UI->FindFunction(TEXT("updateSlotInv")))
			{
				if (Fn->NumParms == 0)
				{
					UI->ProcessEvent(Fn, nullptr);
					HotbarRebuilt = 1;
				}
			}
		}

		int32 EquipRebuilt = 0;
		if (UObject* PropInv = ReadObjProp(GM, TEXT("propInventory")))
		{
			if (UFunction* Fn = PropInv->FindFunction(TEXT("upd_equipment")))
			{
				if (Fn->NumParms == 0)
				{
					PropInv->ProcessEvent(Fn, nullptr);
					EquipRebuilt = 1;
				}
			}
		}

		int32 InvRefreshed = 0;
		static const FName InvWidgetClassName(TEXT("ui_playerInventory_C"));
		for (TObjectIterator<UUserWidget> It; It; ++It)
		{
			UUserWidget* Widget = *It;
			if (!IsValid(Widget) || Widget->GetWorld() != World || !Widget->IsInViewport()) { continue; }
			if (Widget->GetClass()->GetFName() == InvWidgetClassName && Widget->IsVisible())
			{
				if (UFunction* Fn = Widget->FindFunction(TEXT("gen_player")))
				{
					if (Fn->NumParms == 0)
					{
						Widget->ProcessEvent(Fn, nullptr);
						++InvRefreshed;
					}
				}
			}
		}

		LastSyncedIconNames = NamesCount;
		LastSyncedIconTexs = TexCount;
		if (World->GetName().Equals(TEXT("menu"), ESearchCase::IgnoreCase))
		{
			bPendingMenuPropCleanup = true;
			MenuPropCleanupAtSeconds = Now + 1.5;
		}
		UE_LOG(LogVotVMobile, Display,
			TEXT("MOBILE_ICON_SYNC: world=%s names=%d texs=%d nonNullTexs=%d fins=%d hotbarRebuilt=%d equipRebuilt=%d invRefreshed=%d"),
			*World->GetName(), NamesCount, TexCount, NonNullTexs, Fins, HotbarRebuilt, EquipRebuilt, InvRefreshed);
	}
#endif

	void TickPeriodicMemoryTrim(UWorld* World, double Now)
	{
#if PLATFORM_ANDROID
		static const FName MainMap(TEXT("Untitled_1"));
		static const FName MenuMap(TEXT("menu"));
		if (!IsValid(World) || !World->IsGameWorld() || World->bIsTearingDown ||
			bAppInBackground || PeriodicMemoryTrim.GetValueOnGameThread() == 0 || IsGarbageCollecting() || IsEngineExitRequested()) { return; }
		const bool bIsMain = (World->GetFName() == MainMap);
		const bool bIsMenu = (World->GetFName() == MenuMap);
		if (!bIsMain && !bIsMenu) { return; }
		if (PeriodicTrimWorld.Get() != World)
		{
			PeriodicTrimWorld = World;
			LastPeriodicTrimSeconds = Now;
			NextPeriodicTrimCheck = Now + (bIsMenu ? 2.5 : 5.0);
		}
		if (Now < NextPeriodicTrimCheck || bInMobileMemoryTrim) { return; }
		NextPeriodicTrimCheck = Now + 5.0;
		const bool bLowRamTrim = IsMobileLowRamModeActive();
		const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
		const uint64 HighRssLimitMB = bLowRamTrim ? (bIsMenu ? 1200ULL : 1450ULL) : (bIsMenu ? 1650ULL : 1950ULL);
		const bool bHighRss = Stats.UsedPhysical > HighRssLimitMB * 1024 * 1024;
		const bool bLowAvailable = Stats.AvailablePhysical > 0 && Stats.AvailablePhysical <= (bLowRamTrim ? 650ULL : 768ULL) * 1024 * 1024;
		if (bIsMenu && !bHighRss && !bLowAvailable) { return; }
		if (!bHighRss && !bLowAvailable && Now - LastPeriodicTrimSeconds < 50.0) { return; }
		LastPeriodicTrimSeconds = Now;
		NextPeriodicTrimCheck = Now + (bIsMenu ? 15.0 : 25.0);
		if (bIsMenu && (bHighRss || bLowAvailable) && (Now - LastFullMenuGcSeconds) >= 20.0)
		{
			LastFullMenuGcSeconds = Now;
			FlushMobileSignalCacheBeforeMapLoad(6.0);
			TrimMobileMemory(TEXT("PeriodicMenuFullTrim"), 16, true, false);
			return;
		}
		FMobileHangStage HangStage("PeriodicMobileMemoryTrim");
		TGuardValue<bool> Guard(bInMobileMemoryTrim, true);
		TrimIdleAudioResources(TEXT("Periodic"), false);
		if (bHighRss || bLowAvailable)
		{
			TrimInactivePhysicsMeshes(TEXT("Periodic"));
		}
		if (GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
		{
			ENQUEUE_RENDER_COMMAND(VotVPeriodicTrimRenderTargets)([](FRHICommandListImmediate&)
			{
				uint32 Count = 0, Before = 0, After = 0, Used = 0;
				GRenderTargetPool.GetStats(Count, Before, Used);
				GRenderTargetPool.FreeUnusedResources();
				GRenderTargetPool.GetStats(Count, After, Used);
				UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_PERIODIC_RENDER_TRIM: rtPoolKiB=%u->%u"),
					Before, After);
			});
		}
		FMemory::Trim(false);
		UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_PERIODIC_MEMORY_TRIM: rssMiB=%llu->%llu availableMiB=%llu highRss=%d"),
			Stats.UsedPhysical / (1024 * 1024), FPlatformMemory::GetStats().UsedPhysical / (1024 * 1024),
			Stats.AvailablePhysical / (1024 * 1024), int32(bHighRss));
#endif
	}

	void OnWorldTick(UWorld* World, ELevelTick /*TickType*/, float /*DeltaSeconds*/)
	{
		FMobileHangStage HangStage("OnWorldTick");
		FMobilePerfScope Perf(EMobilePerfScope::WorldAdapter);
		TickMobileSkyProbe(World);
		{
			FMobileHangStage WorldBudgetStage("TickMobileWorldBudget");
			TickMobileWorldBudget(World);
		}
		TickMobileGraphicsBudget(World);
		TickMobileSignalCache();

		const double Now = FPlatformTime::Seconds();
#if PLATFORM_ANDROID
		static constexpr double CheckpointSeconds[] = {20.0, 120.0};
		static constexpr const char* CheckpointStages[] = {"map_t20", "map_t120"};
		if (!bAppInBackground && World && MemoryCheckpointWorld.Get() == World &&
			NextMemoryCheckpoint < UE_ARRAY_COUNT(CheckpointSeconds))
		{
			const double MapAge = Now - MemoryCheckpointStartSeconds;
			if (MapAge >= CheckpointSeconds[NextMemoryCheckpoint])
			{
				LogMobileMemoryCheckpoint(CheckpointStages[NextMemoryCheckpoint++], *World->GetName(), MemoryTravelId, MapAge);
			}
		}
#endif
		if (bPendingPostLoadMemoryTrim && !bAppInBackground && Now >= PendingPostLoadMemoryTrimAtSeconds)
		{
			bPendingPostLoadMemoryTrim = false;
			TrimMobileMemory(TEXT("PostLoadMapSettled"), 32);
		}
#if PLATFORM_ANDROID
		// Reclaim the +600 MiB propRenderer / signal-preview burst on menu right after it completes.
		if (!bAppInBackground && IsValid(World) && World->GetName().Equals(TEXT("menu"), ESearchCase::IgnoreCase) &&
			MemoryCheckpointWorld.Get() == World)
		{
			const double MenuAge = Now - MemoryCheckpointStartSeconds;
			const bool bTriggeredByPropSync = bPendingMenuPropCleanup && Now >= MenuPropCleanupAtSeconds;
			const bool bFallbackStage0 = (MenuCleanupStage == 0 && MenuAge >= 12.0);
			const bool bFallbackStage1 = (MenuCleanupStage == 1 && MenuAge >= 22.0);
			if (bTriggeredByPropSync || bFallbackStage0 || bFallbackStage1)
			{
				bPendingMenuPropCleanup = false;
				if (bFallbackStage0) { MenuCleanupStage = 1; }
				else if (bFallbackStage1) { MenuCleanupStage = 2; }
				else if (MenuCleanupStage < 2) { ++MenuCleanupStage; }
				FlushMobileSignalCacheBeforeMapLoad(8.0);
				TrimMobileMemory(TEXT("MenuPropRenderTrim"), 16, true, false);
				RecordMobileDiagEvent(TEXT("MENU_TRIM"), FString::Printf(TEXT("age=%.1fs stage=%d"), MenuAge, MenuCleanupStage));
			}
		}
		TickMobileDeviceDiagnostics(IsValid(World) ? World->GetName() : FString(), Now);
#endif
		TickPeriodicMemoryTrim(World, Now);
#if PLATFORM_ANDROID
		TickMobileIconSync(World, Now);
#endif
		if ((Now - LastMemoryLimitSeconds) >= 1.0)
		{
			ApplyMobileMemoryLimits(TEXT("WorldTick"), bAppInBackground ? 16 : 32);
			LastMemoryLimitSeconds = Now;
		}
		const double SweepInterval = (World && World->IsGameWorld() && World->GetTimeSeconds() >= 15.0f) ? 0.5 : 0.25;
		if ((Now - LastAssetSweepSeconds) >= SweepInterval)
		{
			static double LastPeriodicPhysicsSweepSeconds = 0.0;
			const int32 CurrentObjectNum = GUObjectArray.GetObjectArrayNum();
			const bool bSteadyGameplay = (World && World->IsGameWorld() && World->GetTimeSeconds() >= 25.0f);
			const double PhysicsInterval = (World && World->IsGameWorld() && World->GetTimeSeconds() < 15.0f) ? 0.5 : 2.0;
			const bool bDuePeriodicPhysics = (World && World->IsGameWorld() && (Now - LastPeriodicPhysicsSweepSeconds) >= PhysicsInterval);
			if (CurrentObjectNum != LastAssetSweepObjectCount)
			{
				RunAssetCompatibilitySweep(World ? TEXT("WorldTick") : TEXT("WorldTickNull"), !bSteadyGameplay);
				LastAssetSweepObjectCount = CurrentObjectNum;
				LastPeriodicPhysicsSweepSeconds = Now;
			}
			else
			{
				if (bDuePeriodicPhysics)
				{
					RepairPhysicsBodySetups(TEXT("WorldTickPhysics"));
					LastPeriodicPhysicsSweepSeconds = Now;
				}
				if (World && World->IsGameWorld() && World->GetTimeSeconds() < 25.0f &&
					!IsGarbageCollecting() && GIsRHIInitialized && !GUsingNullRHI && FApp::CanEverRender())
				{
					RepairLandscapeShaders();
				}
			}
			LastAssetSweepSeconds = Now;
		}
#if PLATFORM_ANDROID
		// Construction scripts and streaming can register components after the
		// initial map callback. Revisit once, without a per-frame world scan.
		if (IsValid(World) && World->IsGameWorld() && World->GetTimeSeconds() >= 5.0f &&
			!LateRVTScannedWorlds.Contains(FObjectKey(World)) && IsInGameThread() && GIsRHIInitialized && !GUsingNullRHI)
		{
			FMobileHangStage LateRVTStage("LateRVTScannedWorlds");
			LateRVTScannedWorlds.Add(FObjectKey(World));
			RepairSplineAndVirtualTexturePrimitives(World);
			if (!IsGarbageCollecting() && FApp::CanEverRender())
			{
				RepairLandscapeShaders();
			}
		}
#endif
	}

	void OnWorldPreEndOfFrame(UWorld* World)
	{
		FMobileHangStage HangStage("OnWorldPreEndOfFrame");
		if (!IsInGameThread() || !GIsRHIInitialized || GUsingNullRHI || !FApp::CanEverRender())
		{
			return;
		}
		const uint64 CurrentFrame = GFrameCounter;
		if (LastPostProcessSweepFrame != CurrentFrame)
		{
			LastPostProcessSweepFrame = CurrentFrame;
			RunPostProcessAndRetainerSweep(World);
			EnforceMobileCameraAspect();
#if PLATFORM_ANDROID
			TickMobileHoverPostTick();
#endif
			LastPostProcessSweepSeconds = FPlatformTime::Seconds();
			TickMobilePerfProbe(World);
		}
	}

	void OnSlatePreTick(float /*DeltaTime*/)
	{
		if (!IsInGameThread() || !GIsRHIInitialized || GUsingNullRHI || !FApp::CanEverRender())
		{
			return;
		}
#if PLATFORM_ANDROID
		TickMobileHoverPreTick();
#endif
		// Active world frames sanitize post-process & retainer state once in OnWorldPreEndOfFrame.
		// Keep a 0.25s fallback only for Slate-only frames when no world EndOfFrame ran.
		const double Now = FPlatformTime::Seconds();
		if ((Now - LastPostProcessSweepSeconds) >= 0.25)
		{
			LastPostProcessSweepFrame = GFrameCounter;
			RunPostProcessAndRetainerSweep(nullptr);
			LastPostProcessSweepSeconds = Now;
		}
	}

	void RunAssetCompatibilitySweep(const TCHAR* Reason, bool bAllowLandscape = true)
	{
		FMobilePerfScope Perf(EMobilePerfScope::AssetCompatibility);
		if (!IsInGameThread() || IsGarbageCollecting())
		{
			return;
		}

		RepairPhysicsBodySetups(Reason);

		if (!GIsRHIInitialized || GUsingNullRHI || !FApp::CanEverRender())
		{
			return;
		}

		RepairNullTextures(Reason);
		if (bAllowLandscape)
		{
			RepairLandscapeShaders();
		}
	}

	void RunCompatibilitySweep(const TCHAR* Reason)
	{
		if (!IsInGameThread() || IsGarbageCollecting())
		{
			return;
		}

		RunAssetCompatibilitySweep(Reason);
#if PLATFORM_ANDROID
		RestoreLoadedPhysMaterials(nullptr, Reason);
#endif
		LastAssetSweepObjectCount = GUObjectArray.GetObjectArrayNum();
		LastAssetSweepSeconds = FPlatformTime::Seconds();

		if (!GIsRHIInitialized || GUsingNullRHI || !FApp::CanEverRender())
		{
			return;
		}

		// RepairSplineAndVirtualTexturePrimitives() is intentionally NOT called here:
		// it runs only on PostLoadMap / LevelAddedToWorld and once after 5s in-world.
		LastPostProcessSweepFrame = GFrameCounter;
		RunPostProcessAndRetainerSweep();
		LastPostProcessSweepSeconds = FPlatformTime::Seconds();
	}

	void RepairLandscapeShaders()
	{
		FMobileHangStage HangStage("RepairLandscapeShaders");
		FMobilePerfScope Perf(EMobilePerfScope::LandscapeRepair);
#if PLATFORM_ANDROID
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_BeginDestroyed | RF_FinishDestroyed;
		auto HasValidLandscapeShader = [](const UMaterialInterface* Mat) -> bool
		{
			if (!VotVMobileRenderGuard::HasValidMobileShaderMap(Mat))
			{
				return false;
			}
			const UMaterial* BaseMat = Mat->GetMaterial();
			if (!BaseMat || BaseMat->IsDefaultMaterial())
			{
				return false;
			}
			const FMaterialResource* Resource = Mat->GetMaterialResource(GMaxRHIFeatureLevel);
			if (!Resource)
			{
				Resource = BaseMat->GetMaterialResource(GMaxRHIFeatureLevel);
			}
			return Resource && Resource->IsUsedWithLandscape() && Resource->GetGameThreadShaderMap() != nullptr;
		};
		auto AcquireLandscapeTemplate = [this]() -> UMaterialInstanceConstant*
		{
			UMaterialInstanceConstant* Template = MobileLandscapeTemplate.Get();
			if (Template) { return Template; }
			if (bLandscapeTemplateUnavailable) { return nullptr; }
			Template = LoadObject<UMaterialInstanceConstant>(nullptr, TEXT("/Game/__AndroidPayloads/landscape/MobileLandscape.MobileLandscape"));
			const FMaterialResource* Resource = Template ? Template->GetMaterialResource(GMaxRHIFeatureLevel) : nullptr;
			if (!Resource || !Resource->IsUsedWithLandscape() || !Resource->GetGameThreadShaderMap())
			{
				bLandscapeTemplateUnavailable = true;
				UE_LOG(LogVotVMobile, Error, TEXT("MOBILE_LANDSCAPE_SHADER_UNAVAILABLE: native landscape permutation missing; original component retained"));
				return nullptr;
			}
			MobileLandscapeTemplate = Template;
			return Template;
		};
		auto CreateRepairedLandscapeMID = [](ULandscapeComponent* Component, UMaterialInstanceConstant* Template, UMaterialInterface* OriginalSource) -> UMaterialInstanceDynamic*
		{
			UMaterialInstanceDynamic* Mobile = UMaterialInstanceDynamic::Create(Template, Component);
			if (!Mobile) { return nullptr; }
			if (IsValid(OriginalSource)) { Mobile->CopyMaterialUniformParameters(OriginalSource); }
			const int32 SourceLayers = ApplyOriginalLandscapeWeights(Component, Mobile);
			if (SourceLayers > 0)
			{
				UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_LANDSCAPE_SOURCE_WEIGHTS: component=%s layers=%d"), *Component->GetPathName(), SourceLayers);
			}
			return Mobile;
		};

		const FMobileRenderCandidates& LandscapeCandidates = GetMobileRenderCandidates();
		if (GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5)
		{
			// Do not permanently cache components in RepairedLandscapes on SM5: map scripts and
			// delayed initialization can recreate MaterialInstancesDynamic after PostWorldInit.
			TSet<ALandscapeProxy*> BrokenProxies;
			for (const TWeakObjectPtr<ULandscapeComponent>& WeakComp : LandscapeCandidates.LandscapeComponents)
			{
				ULandscapeComponent* Component = WeakComp.Get();
				if (!IsValid(Component) || Component->HasAnyFlags(SkipFlags) || Component->IsUnreachable()) { continue; }
				if (IsValid(Component->OverrideMaterial) && !HasValidLandscapeShader(Component->OverrideMaterial))
				{
					UMaterialInstanceConstant* Template = AcquireLandscapeTemplate();
					if (!Template) { return; }
					if (UMaterialInstanceDynamic* OverrideMID = CreateRepairedLandscapeMID(Component, Template, Component->OverrideMaterial))
					{
						Component->OverrideMaterial = OverrideMID;
						Component->MarkRenderStateDirty();
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_LANDSCAPE_SHADER_REBOUND: component=%s featureLevel=SM5 overrideSlot=1"),
							*Component->GetPathName());
					}
				}
				ALandscapeProxy* Proxy = Component->GetLandscapeProxy();
				auto IsUnusedSecondarySlot = [](int32 Idx, const UMaterialInterface* Mat) -> bool
				{
					if (Idx <= 0) { return false; }
					if (!IsValid(Mat)) { return true; }
					const UMaterial* BaseMat = Mat->GetMaterial();
					return !BaseMat || BaseMat->IsDefaultMaterial();
				};
				if (Proxy && Proxy->bUseDynamicMaterialInstance)
				{
					const int32 TargetCount = FMath::Max(Component->MaterialInstances.Num(), Component->MaterialInstancesDynamic.Num());
					if (TargetCount == 0) { continue; }
					bool bNeedsRepair = false;
					for (int32 Idx = 0; !bNeedsRepair && Idx < TargetCount; ++Idx)
					{
						UMaterialInstanceConstant* StaticSource = Component->MaterialInstances.IsValidIndex(Idx) ? Component->MaterialInstances[Idx] : nullptr;
						UMaterialInstanceDynamic* DynMat = Component->MaterialInstancesDynamic.IsValidIndex(Idx) ? Component->MaterialInstancesDynamic[Idx] : nullptr;
						if (IsUnusedSecondarySlot(Idx, StaticSource) && IsUnusedSecondarySlot(Idx, DynMat)) { continue; }
						bNeedsRepair |= !HasValidLandscapeShader(DynMat);
					}
					if (!bNeedsRepair) { continue; }

					UMaterialInstanceConstant* Template = AcquireLandscapeTemplate();
					if (!Template) { return; }
					if (Component->MaterialInstancesDynamic.Num() < TargetCount)
					{
						Component->MaterialInstancesDynamic.SetNumZeroed(TargetCount);
					}
					int32 Changed = 0;
					for (int32 Idx = 0; Idx < TargetCount; ++Idx)
					{
						UMaterialInstanceConstant* StaticSource = Component->MaterialInstances.IsValidIndex(Idx) ? Component->MaterialInstances[Idx] : nullptr;
						UMaterialInstanceDynamic* DynMat = Component->MaterialInstancesDynamic[Idx];
						if (IsUnusedSecondarySlot(Idx, StaticSource) && IsUnusedSecondarySlot(Idx, DynMat)) { continue; }
						if (HasValidLandscapeShader(DynMat)) { continue; }
						UMaterialInstanceDynamic* ReplacementMID = nullptr;
						if (HasValidLandscapeShader(StaticSource))
						{
							ReplacementMID = UMaterialInstanceDynamic::Create(StaticSource, Component);
						}
						else
						{
							UMaterialInterface* UniformSource = IsValid(StaticSource) ? static_cast<UMaterialInterface*>(StaticSource) : static_cast<UMaterialInterface*>(DynMat);
							ReplacementMID = CreateRepairedLandscapeMID(Component, Template, UniformSource);
						}
						if (ReplacementMID)
						{
							Component->MaterialInstancesDynamic[Idx] = ReplacementMID;
							++Changed;
						}
					}
					if (Changed > 0)
					{
						Component->MarkRenderStateDirty();
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_LANDSCAPE_SHADER_REBOUND: component=%s featureLevel=SM5 dynamicSlots=%d geometryWeightmapsCollisionUnchanged=1 sourceUniformsCopied=1"),
							*Component->GetPathName(), Changed);
					}
				}
				else
				{
					if (Component->MaterialInstances.Num() == 0) { continue; }
					bool bNeedsRepair = false;
					for (int32 Idx = 0; Idx < Component->MaterialInstances.Num(); ++Idx)
					{
						UMaterialInstanceConstant* Source = Component->MaterialInstances[Idx];
						if (IsUnusedSecondarySlot(Idx, Source)) { continue; }
						bNeedsRepair |= !HasValidLandscapeShader(Source);
					}
					if (!bNeedsRepair) { continue; }
					if (Proxy)
					{
						BrokenProxies.Add(Proxy);
					}
					else
					{
						UMaterialInstanceConstant* Template = AcquireLandscapeTemplate();
						if (!Template) { return; }
						int32 Changed = 0;
						for (int32 Idx = 0; Idx < Component->MaterialInstances.Num(); ++Idx)
						{
							UMaterialInstanceConstant*& Source = Component->MaterialInstances[Idx];
							if (IsUnusedSecondarySlot(Idx, Source)) { continue; }
							if (!HasValidLandscapeShader(Source))
							{
								Source = Template;
								++Changed;
							}
						}
						if (Changed > 0)
						{
							Component->MarkRenderStateDirty();
							UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_LANDSCAPE_SHADER_REBOUND: component=%s featureLevel=SM5 orphanSlots=%d"),
								*Component->GetPathName(), Changed);
						}
					}
				}
			}

			if (BrokenProxies.Num() > 0)
			{
				UMaterialInstanceConstant* Template = AcquireLandscapeTemplate();
				if (!Template) { return; }
				for (ALandscapeProxy* Proxy : BrokenProxies)
				{
					Proxy->bUseDynamicMaterialInstance = true;
				}
				for (const TWeakObjectPtr<ULandscapeComponent>& WeakComp : LandscapeCandidates.LandscapeComponents)
				{
					ULandscapeComponent* Component = WeakComp.Get();
					if (!IsValid(Component) || Component->HasAnyFlags(SkipFlags) || Component->IsUnreachable()) { continue; }
					if (!BrokenProxies.Contains(Component->GetLandscapeProxy())) { continue; }
					const int32 TargetCount = Component->MaterialInstances.Num();
					if (TargetCount == 0) { continue; }
					if (Component->MaterialInstancesDynamic.Num() < TargetCount)
					{
						Component->MaterialInstancesDynamic.SetNumZeroed(TargetCount);
					}
					int32 ReboundToTemplate = 0;
					int32 PromotedValid = 0;
					for (int32 Idx = 0; Idx < TargetCount; ++Idx)
					{
						UMaterialInstanceConstant* StaticSource = Component->MaterialInstances[Idx];
						if (Idx > 0 && (!IsValid(StaticSource) || !StaticSource->GetMaterial() || StaticSource->GetMaterial()->IsDefaultMaterial())) { continue; }
						if (HasValidLandscapeShader(Component->MaterialInstancesDynamic[Idx])) { continue; }
						if (HasValidLandscapeShader(StaticSource))
						{
							if (UMaterialInstanceDynamic* PreservedMID = UMaterialInstanceDynamic::Create(StaticSource, Component))
							{
								Component->MaterialInstancesDynamic[Idx] = PreservedMID;
								++PromotedValid;
							}
						}
						else if (UMaterialInstanceDynamic* Mobile = CreateRepairedLandscapeMID(Component, Template, StaticSource))
						{
							Component->MaterialInstancesDynamic[Idx] = Mobile;
							++ReboundToTemplate;
						}
					}
					if (ReboundToTemplate > 0 || PromotedValid > 0)
					{
						Component->MarkRenderStateDirty();
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_LANDSCAPE_SHADER_REBOUND: component=%s featureLevel=SM5 reboundSlots=%d preservedValidSlots=%d geometryWeightmapsCollisionUnchanged=1 sourceUniformsCopied=1"),
							*Component->GetPathName(), ReboundToTemplate, PromotedValid);
					}
				}
			}
			return;
		}

		for (const TWeakObjectPtr<ULandscapeComponent>& WeakComp : LandscapeCandidates.LandscapeComponents)
		{
			ULandscapeComponent* Component = WeakComp.Get();
			if (!IsValid(Component) || Component->HasAnyFlags(SkipFlags) || Component->IsUnreachable()
				|| Component->MobileMaterialInterfaces.Num() == 0 || RepairedLandscapes.Contains(FObjectKey(Component))) { continue; }
			bool NeedsRepair = false;
			for (UMaterialInterface* Source : Component->MobileMaterialInterfaces)
			{
				NeedsRepair |= !HasValidLandscapeShader(Source);
			}
			if (!NeedsRepair) { RepairedLandscapes.Add(FObjectKey(Component)); continue; }
			UMaterialInstanceConstant* Template = AcquireLandscapeTemplate();
			if (!Template) { return; }
			int32 Changed = 0;
			for (UMaterialInterface*& Source : Component->MobileMaterialInterfaces)
			{
				if (HasValidLandscapeShader(Source)) { continue; }
				UMaterialInstanceDynamic* Mobile = CreateRepairedLandscapeMID(Component, Template, Source);
				if (!Mobile) { continue; }
				Source = Mobile;
				++Changed;
			}
			if (Changed > 0)
			{
				Component->MarkRenderStateDirty();
				UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_LANDSCAPE_SHADER_REBOUND: component=%s slots=%d geometryWeightmapsCollisionUnchanged=1 sourceUniformsCopied=1 layerGraphPartial=1"),
					*Component->GetPathName(), Changed);
			}
			RepairedLandscapes.Add(FObjectKey(Component));
		}
#endif
	}

	void RepairSplineAndVirtualTexturePrimitives(UWorld* TargetWorld)
	{
		FMobileHangStage HangStage("RepairSplineAndVirtualTexturePrimitives");
		if (!IsValid(TargetWorld)) { return; }
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_BeginDestroyed | RF_FinishDestroyed;
		int32 EnabledCount = 0;
		int32 RoadMatches = 0;
		for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
		{
			UPrimitiveComponent* Comp = *It;
			if (!IsValid(Comp) || Comp->GetWorld() != TargetWorld || !Comp->IsRegistered() ||
				Comp->HasAnyFlags(SkipFlags) || Comp->IsUnreachable())
			{
				continue;
			}
			const FObjectKey Key(Comp);
			if (RepairedRVTComponents.Contains(Key))
			{
				continue;
			}
			bool bUsesRVT = Comp->RuntimeVirtualTextures.Num() > 0;
			const AActor* Owner = Comp->GetOwner();
			bool bUsesDecalSpline = Comp->IsA<USplineMeshComponent>() && IsValid(Owner) && Owner->GetClass()->GetPathName().StartsWith(
				TEXT("/Game/objects/misc/decalspline."), ESearchCase::IgnoreCase);
			const int32 NumMats = Comp->GetNumMaterials();
			for (int32 Idx = 0; Idx < NumMats; ++Idx)
			{
				if (UMaterialInterface* Mat = Comp->GetMaterial(Idx))
				{
					const FString MatPath = Mat->GetPathName();
					const UMaterial* BaseMaterial = Mat->GetMaterial();
					const FString BasePath = IsValid(BaseMaterial) ? BaseMaterial->GetPathName() : FString();
					// The original road is inst_decalSpline, an MIC of mat_decalSpline.
					// A dynamic instance's own path does not contain its parent name.
					if (MatPath.Contains(TEXT("mat_decalSpline")) || MatPath.Contains(TEXT("roadPath")) ||
						BasePath.Equals(TEXT("/Game/materials/test/mat_decalSpline.mat_decalSpline"), ESearchCase::IgnoreCase))
					{
						bUsesDecalSpline = true;
						break;
					}
				}
			}
			if (bUsesRVT || bUsesDecalSpline)
			{
				if (bUsesDecalSpline) { ++RoadMatches; }
				RepairedRVTComponents.Add(Key);
				bool bChanged = false;
				if (!Comp->bRenderInMainPass)
				{
					Comp->SetRenderInMainPass(true);
					bChanged = true;
				}
				if (Comp->VirtualTextureRenderPassType == ERuntimeVirtualTextureMainPassType::Never)
				{
					Comp->VirtualTextureRenderPassType = ERuntimeVirtualTextureMainPassType::Always;
					bChanged = true;
				}
				// Visibility belongs to the original actor/Blueprint. RVT rendering
				// compatibility must not reveal deliberately hidden objects.
				if (bUsesDecalSpline)
				{
					// Sorting does not move geometry; terrain intersection remains unverified.
					if (Comp->TranslucencySortPriority < 1)
					{
						Comp->SetTranslucentSortPriority(1);
						bChanged = true;
					}
					if (const USplineMeshComponent* Spline = Cast<USplineMeshComponent>(Comp))
					{
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_ROAD_COMPONENT: world=%s component=%s mesh=%s material=%s visible=%d hidden=%d registered=%d location=%s start=%s end=%s"),
							*GetPathNameSafe(TargetWorld), *Comp->GetPathName(), *GetPathNameSafe(Spline->GetStaticMesh()),
							*GetPathNameSafe(Comp->GetMaterial(0)), Comp->IsVisible(), Comp->bHiddenInGame,
							Comp->IsRegistered(), *Comp->GetComponentLocation().ToString(),
							*Spline->GetStartPosition().ToString(), *Spline->GetEndPosition().ToString());
					}
				}
				if (bChanged)
				{
					Comp->MarkRenderStateDirty();
					++EnabledCount;
				}
			}
		}
		if (EnabledCount > 0 || RoadMatches > 0)
		{
			UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_RVT_SPLINES_REPAIRED: count=%d roadMatches=%d visibilityPreserved=1"), EnabledCount, RoadMatches);
		}
	}

	// Device-side ground truth: every loaded material/instance that has no usable
	// mobile shader map renders as the engine default material. Logged once per path.
	void LogMaterialsWithoutMobileShaderMap(const TCHAR* Context)
	{
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_BeginDestroyed | RF_FinishDestroyed;
		int32 Checked = 0;
		int32 Missing = 0;
		int32 NewlyLogged = 0;
		for (TObjectIterator<UMaterialInterface> It; It; ++It)
		{
			UMaterialInterface* Mat = *It;
			if (!IsValid(Mat) || Mat->HasAnyFlags(SkipFlags) || Mat->IsUnreachable())
			{
				continue;
			}
			++Checked;
			if (VotVMobileRenderGuard::HasValidMobileShaderMap(Mat))
			{
				continue;
			}
			++Missing;
			const FName Path(*Mat->GetPathName());
			if (!LoggedMissingShaderMaps.Contains(Path))
			{
				LoggedMissingShaderMaps.Add(Path);
				++NewlyLogged;
				const UMaterial* Base = Mat->GetMaterial();
				UE_LOG(LogVotVMobile, Warning, TEXT("MOBILE_MISSING_SHADERMAP: %s class=%s base=%s"),
					*Mat->GetPathName(), *Mat->GetClass()->GetName(), Base ? *Base->GetPathName() : TEXT("None"));
			}
		}
		UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_SHADERMAP_SUMMARY: context=%s checked=%d missing=%d newlyLogged=%d"),
			Context, Checked, Missing, NewlyLogged);
	}

	void RepairPhysicsBodySetups(const TCHAR* Reason)
	{
		FMobilePerfScope Perf(EMobilePerfScope::PhysicsRepair);
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_BeginDestroyed | RF_FinishDestroyed;

#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64
		if (BodySetupHook::IsInstalled())
		{
			// Drain queued BodySetups without eagerly remapping ~2,300 unplaced catalog meshes.
			// DetourCreatePhysicsMeshes remaps lazily on demand; here we only verify currently
			// registered world components (e.g. 42 meshes on menu or 1,377 on Untitled_1).
			(void)TakeMobileBodySetupsForRepair(false);
			bRescanLoadedBodySetups = false;

			TSet<UBodySetup*> ActiveBodySetups;
			CollectActiveWorldBodySetups(ActiveBodySetups);

			TSet<UBodySetup*> NewlyRepairedBodySetups;
			bool bRepairedAnySkeletalBodySetup = false;
			int32 BuiltMeshCount = 0;

			const int32 PrevDefer = FPlatformAtomics::AtomicRead(&GDeferCatalogPhysicsMeshes);
			for (UBodySetup* BS : ActiveBodySetups)
			{
				if (!IsValid(BS) || BS->HasAnyFlags(SkipFlags) || BS->IsUnreachable()) { continue; }
				bool bHasPcBulk = false;
				bool bIsSpilled = false;
				{
					FScopeLock Lock(&GBodySetupRemapLock);
					bHasPcBulk = BS->CookedFormatData.Contains(NAME_VotV_PhysXPC);
					bIsSpilled = PhysicsDiskCache::HasEntryLocked(BS);
				}
				const bool bNeedsBuild = !BS->bCreatedPhysicsMeshes;
				if (!bHasPcBulk && !bIsSpilled && !bNeedsBuild) { continue; }

				FPlatformAtomics::AtomicStore(&GDeferCatalogPhysicsMeshes, 0);
				if (bIsSpilled)
				{
					FScopeLock Lock(&GBodySetupRemapLock);
					PhysicsDiskCache::RestoreLocked(BS);
				}
				else if (bHasPcBulk)
				{
					RemapSingleBodySetupPhysXPC(BS, true, nullptr, false);
				}
				if (!BS->bCreatedPhysicsMeshes)
				{
					BS->CreatePhysicsMeshes();
					++BuiltMeshCount;
				}
				NewlyRepairedBodySetups.Add(BS);
				if (UObject* Outer = BS->GetOuter())
				{
					if (Outer->GetClass()->GetFName() == TEXT("PhysicsAsset"))
					{
						bRepairedAnySkeletalBodySetup = true;
					}
				}
			}
			FPlatformAtomics::AtomicStore(&GDeferCatalogPhysicsMeshes, PrevDefer);

			if (NewlyRepairedBodySetups.Num() > 0)
			{
				int32 RecreatedCompCount = 0;
				const int32 PrevDeferRecreate = FPlatformAtomics::AtomicRead(&GDeferCatalogPhysicsMeshes);
				FPlatformAtomics::AtomicStore(&GDeferCatalogPhysicsMeshes, 0);
				for (TObjectIterator<UPrimitiveComponent> CompIt; CompIt; ++CompIt)
				{
					UPrimitiveComponent* Comp = *CompIt;
					if (!IsValid(Comp) || Comp->HasAnyFlags(SkipFlags) || Comp->IsUnreachable() ||
						!Comp->IsRegistered() || !Comp->IsPhysicsStateCreated() || Comp->IsTemplate())
					{
						continue;
					}
					UBodySetup* CompBS = Comp->IsA<UShapeComponent>() ? nullptr : Comp->GetBodySetup();
					bool bNeedsRecreate = (CompBS && NewlyRepairedBodySetups.Contains(CompBS));
					if (!bNeedsRecreate && bRepairedAnySkeletalBodySetup)
					{
						if (const USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Comp))
						{
							if (UPhysicsAsset* PhysAsset = SkelComp->GetPhysicsAsset())
							{
								for (USkeletalBodySetup* SkelBS : PhysAsset->SkeletalBodySetups)
								{
									if (IsValid(SkelBS) && NewlyRepairedBodySetups.Contains(SkelBS))
									{
										bNeedsRecreate = true;
										break;
									}
								}
							}
						}
					}
					if (bNeedsRecreate)
					{
						Comp->RecreatePhysicsState();
						++RecreatedCompCount;
					}
				}
				FPlatformAtomics::AtomicStore(&GDeferCatalogPhysicsMeshes, PrevDeferRecreate);
				UE_LOG(LogVotVMobile, Display, TEXT("[VotV_Mobile] (%s) Active-only physics repair: active=%d repaired=%d built=%d recreated=%d deferredMenu=%d"),
					Reason, ActiveBodySetups.Num(), NewlyRepairedBodySetups.Num(), BuiltMeshCount, RecreatedCompCount,
					BodySetupHook::GDeferredMenuCount.GetValue());
			}
			return;
		}
#endif

		TSet<UBodySetup*> NewlyRepairedBodySetups;
		bool bRepairedAnySkeletalBodySetup = false;

		const auto Pending = TakeMobileBodySetupsForRepair(bRescanLoadedBodySetups);
		bRescanLoadedBodySetups = false;
		for (const TWeakObjectPtr<UBodySetup>& Entry : Pending)
		{
			UBodySetup* BS = Entry.Get();
			bool bNeedsRetry = false;
			if (!RemapSingleBodySetupPhysXPC(BS, true, &bNeedsRetry, true))
			{
				if (bNeedsRetry && IsValid(BS))
				{
					RetryMobileBodySetupRepair(BS);
				}
				continue;
			}

			NewlyRepairedBodySetups.Add(BS);

			if (UObject* Outer = BS->GetOuter())
			{
				if (Outer->GetClass()->GetFName() == TEXT("PhysicsAsset"))
				{
					bRepairedAnySkeletalBodySetup = true;
				}
			}
		}

		if (NewlyRepairedBodySetups.Num() > 0)
		{
			int32 RecreatedCompCount = 0;
			int32 BuiltMeshCount = 0;
			for (TObjectIterator<UPrimitiveComponent> CompIt; CompIt; ++CompIt)
			{
				UPrimitiveComponent* Comp = *CompIt;
				if (!IsValid(Comp) || Comp->HasAnyFlags(SkipFlags) || Comp->IsUnreachable())
				{
					continue;
				}

				if (!Comp->IsRegistered() || !Comp->IsPhysicsStateCreated() || Comp->IsTemplate())
				{
					continue;
				}

				UBodySetup* CompBS = Comp->IsA<UShapeComponent>() ? nullptr : Comp->GetBodySetup();
				bool bNeedsRecreate = false;
				if (CompBS && NewlyRepairedBodySetups.Contains(CompBS))
				{
					if (!CompBS->bCreatedPhysicsMeshes)
					{
						CompBS->CreatePhysicsMeshes();
						++BuiltMeshCount;
					}
					bNeedsRecreate = true;
				}
				else if (bRepairedAnySkeletalBodySetup)
				{
					if (const USkeletalMeshComponent* SkelComp = Cast<USkeletalMeshComponent>(Comp))
					{
						if (UPhysicsAsset* PhysAsset = SkelComp->GetPhysicsAsset())
						{
							for (USkeletalBodySetup* SkelBS : PhysAsset->SkeletalBodySetups)
							{
								if (IsValid(SkelBS) && NewlyRepairedBodySetups.Contains(SkelBS))
								{
									if (!SkelBS->bCreatedPhysicsMeshes)
									{
										SkelBS->CreatePhysicsMeshes();
										++BuiltMeshCount;
									}
									bNeedsRecreate = true;
								}
							}
						}
					}
				}

				if (bNeedsRecreate)
				{
					Comp->RecreatePhysicsState();
					++RecreatedCompCount;
				}
			}

			UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] (%s) Remapped PhysXPC -> PhysXGeneric on %d UBodySetups lazily (built %d active meshes, recreated %d live component physics states)."),
				Reason, NewlyRepairedBodySetups.Num(), BuiltMeshCount, RecreatedCompCount);
		}
	}

	bool RestoreEmbeddedTexturePayload(UTexture2D* Target)
	{
#if PLATFORM_ANDROID
		if (!bEmbeddedTextureMapLoaded)
		{
			bEmbeddedTextureMapLoaded = true;
			FString Manifest;
			TSharedPtr<FJsonObject> Root;
			const FString Path = FPaths::ProjectContentDir() / TEXT("__AndroidPayloads/embedded-textures.json");
			if (FFileHelper::LoadFileToString(Manifest, *Path)
				&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Manifest), Root) && Root.IsValid())
			{
				const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
				if (Root->TryGetArrayField(TEXT("textures"), Entries))
				{
					for (const TSharedPtr<FJsonValue>& Entry : *Entries)
					{
						const TSharedPtr<FJsonObject> Object = Entry->AsObject();
						FString Original;
						FString MobileAsset;
						if (Object.IsValid() && Object->TryGetStringField(TEXT("objectPath"), Original)
							&& Object->TryGetStringField(TEXT("mobileAsset"), MobileAsset))
						{
							EmbeddedTextureAssets.Add(Original, MobileAsset);
						}
					}
				}
				UE_LOG(LogVotVMobile, Display, TEXT("EMBEDDED_TEXTURE_MANIFEST: %d exact source objects"), EmbeddedTextureAssets.Num());
			}
		}
		const FString* MobilePath = EmbeddedTextureAssets.Find(Target->GetPathName());
		if (!MobilePath)
		{
			return false;
		}
		UTexture2D* Source = LoadObject<UTexture2D>(nullptr, **MobilePath);
		FTexturePlatformData* SourceData = Source ? Source->PlatformData : nullptr;
		if (!SourceData || SourceData->SizeX <= 0 || SourceData->SizeY <= 0 || SourceData->Mips.Num() == 0
			|| SourceData->PixelFormat <= PF_Unknown || SourceData->PixelFormat >= PF_MAX
			|| !GPixelFormats[SourceData->PixelFormat].Supported)
		{
			UE_LOG(LogVotVMobile, Error, TEXT("EMBEDDED_TEXTURE_PAYLOAD_FAILED: %s source=%s"), *Target->GetPathName(), **MobilePath);
			return false;
		}
		TUniquePtr<FTexturePlatformData> Copy = MakeUnique<FTexturePlatformData>();
		Copy->SizeX = SourceData->SizeX;
		Copy->SizeY = SourceData->SizeY;
		Copy->SetNumSlices(1);
		Copy->PixelFormat = SourceData->PixelFormat;
		for (FTexture2DMipMap& SourceMip : SourceData->Mips)
		{
			const int64 Size = SourceMip.BulkData.GetBulkDataSize();
			if (Size <= 0 || SourceMip.BulkData.IsLocked())
			{
				UE_LOG(LogVotVMobile, Error, TEXT("EMBEDDED_TEXTURE_PAYLOAD_FAILED: %s source=%s mip=%dx%d bytes=%lld locked=%d"),
					*Target->GetPathName(), **MobilePath, SourceMip.SizeX, SourceMip.SizeY, Size, SourceMip.BulkData.IsLocked() ? 1 : 0);
				return false;
			}
			// BulkData2::LockReadOnly only returns already resident memory. Source's
			// PostLoad/texture resource may have consumed it via GetCopy(..., true).
			// Lock(LOCK_READ_ONLY) calls ForceBulkDataResident and reloads these mips.
			const void* Bytes = SourceMip.BulkData.Lock(LOCK_READ_ONLY);
			if (!Bytes)
			{
				SourceMip.BulkData.Unlock();
				UE_LOG(LogVotVMobile, Error, TEXT("EMBEDDED_TEXTURE_PAYLOAD_FAILED: %s source=%s mip=%dx%d bytes=%lld reason=bulk_reload_returned_null"),
					*Target->GetPathName(), **MobilePath, SourceMip.SizeX, SourceMip.SizeY, Size);
				return false;
			}
			FTexture2DMipMap* Mip = new FTexture2DMipMap();
			Copy->Mips.Add(Mip);
			Mip->SizeX = SourceMip.SizeX;
			Mip->SizeY = SourceMip.SizeY;
			Mip->SizeZ = SourceMip.SizeZ;
			Mip->BulkData.Lock(LOCK_READ_WRITE);
			FMemory::Memcpy(Mip->BulkData.Realloc(Size), Bytes, Size);
			Mip->BulkData.Unlock();
			SourceMip.BulkData.Unlock();
		}
		// Target is an original UObject with no live resource. Keep its exact path,
		// lightmap subclass and coefficients; replace only the unsupported mip data.
		delete Target->PlatformData;
		Target->PlatformData = Copy.Release();
		Target->VirtualTextureStreaming = false;
		// Allow mip bias / pool management on large mip-mapped restored textures; pin only small or single-mip textures.
		Target->NeverStream = (Target->PlatformData->Mips.Num() <= 1) || (Target->PlatformData->SizeX <= 256 && Target->PlatformData->SizeY <= 256);
		Target->UpdateCachedLODBias();
		Target->UpdateResource();
		UE_LOG(LogVotVMobile, Display, TEXT("EMBEDDED_TEXTURE_PAYLOAD_RESTORED: %s source=%s size=%dx%d format=%d neverStream=%d"),
			*Target->GetPathName(), **MobilePath, Target->PlatformData->SizeX, Target->PlatformData->SizeY, int32(Target->PlatformData->PixelFormat), Target->NeverStream ? 1 : 0);
		return true;
#else
		return false;
#endif
	}

	void RepairNullTextures(const TCHAR* Reason)
	{
		FMobilePerfScope Perf(EMobilePerfScope::TextureRepair);
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_NeedPostLoadSubobjects | RF_BeginDestroyed | RF_FinishDestroyed;

		bool bRepairedAnyLightmap = false;
		int32 RepairedCount = 0;

		const bool bRescanTextures = bRescanLoadedTextures;
		bRescanLoadedTextures = false;
		const auto PendingTextures = TakeMobileTextures2DForRepair(bRescanTextures);
		for (const TWeakObjectPtr<UTexture2D>& WeakTex : PendingTextures)
		{
			UTexture2D* Tex = WeakTex.Get();
			if (!IsValid(Tex) || Tex->GetResource() != nullptr || Tex->HasAnyFlags(SkipFlags) || Tex->IsUnreachable())
			{
				continue;
			}

			const FObjectKey Key(Tex);
			if (GEngine && Tex == GEngine->DefaultBloomKernelTexture)
			{
				AttemptedTextures.Add(Key);
				continue;
			}
			if (AttemptedTextures.Contains(Key))
			{
				continue;
			}

			// A missing GPU resource does not imply missing cooked mip data.
			// In particular, never overwrite a freshly loaded ASTC patch with a placeholder.
			if (Tex->PlatformData && Tex->PlatformData->SizeX > 0 && Tex->PlatformData->SizeY > 0
				&& Tex->PlatformData->Mips.Num() > 0)
			{
				const EPixelFormat Format = Tex->PlatformData->PixelFormat;
				bool bHasPayload = false;
				for (const FTexture2DMipMap& ExistingMip : Tex->PlatformData->Mips)
				{
					bHasPayload |= ExistingMip.SizeX > 0 && ExistingMip.SizeY > 0 && ExistingMip.BulkData.GetBulkDataSize() > 0;
				}
				if (Format > PF_Unknown && Format < PF_MAX && GPixelFormats[Format].Supported && bHasPayload)
				{
					UE_LOG(LogVotVMobile, Display, TEXT("TEXTURE_PAYLOAD_PRESERVED: %s format=%d size=%dx%d mips=%d"),
						*Tex->GetPathName(), int32(Format), Tex->PlatformData->SizeX, Tex->PlatformData->SizeY, Tex->PlatformData->Mips.Num());
					Tex->UpdateResource();
					AttemptedTextures.Add(Key);
					continue;
				}
			}
			if (RestoreEmbeddedTexturePayload(Tex))
			{
				AttemptedTextures.Add(Key);
				++RepairedCount;
				bRepairedAnyLightmap |= Tex->GetClass()->GetFName() == TEXT("LightMapTexture2D")
					|| Tex->GetPathName().Contains(TEXT("Lightmap"));
				continue;
			}
			UE_LOG(LogVotVMobile, Warning, TEXT("TEXTURE_PLACEHOLDER_REQUIRED: %s originalFormat=%d originalMips=%d"),
				*Tex->GetPathName(), Tex->PlatformData ? int32(Tex->PlatformData->PixelFormat) : 0,
				Tex->PlatformData ? Tex->PlatformData->Mips.Num() : 0);

			if (!Tex->PlatformData)
			{
				Tex->PlatformData = new FTexturePlatformData();
			}

			Tex->VirtualTextureStreaming = false;
			Tex->NeverStream = true;
			Tex->PlatformData->Mips.Empty();
			Tex->PlatformData->SizeX = 4;
			Tex->PlatformData->SizeY = 4;
			Tex->PlatformData->SetNumSlices(1);
			Tex->PlatformData->PixelFormat = PF_B8G8R8A8;

			FTexture2DMipMap* Mip = new FTexture2DMipMap();
			Tex->PlatformData->Mips.Add(Mip);
			Mip->SizeX = 4;
			Mip->SizeY = 4;
			Mip->SizeZ = 1;

			Mip->BulkData.Lock(LOCK_READ_WRITE);
			FColor* Pixels = reinterpret_cast<FColor*>(Mip->BulkData.Realloc(4 * 4 * sizeof(FColor)));

			const FName ClassName = Tex->GetClass()->GetFName();
			const FString PathLower = Tex->GetPathName().ToLower();
			const bool bIsLightmap = (ClassName == TEXT("LightMapTexture2D")) || PathLower.Contains(TEXT("lightmap"));
			const bool bIsNormalMap = (Tex->CompressionSettings == TC_Normalmap);
			const bool bIsUiOrCrosshair = (Tex->LODGroup == TEXTUREGROUP_UI) || PathLower.Contains(TEXT("crosshair")) || PathLower.Contains(TEXT("/ui/"));

			for (int32 Y = 0; Y < 4; ++Y)
			{
				for (int32 X = 0; X < 4; ++X)
				{
					const int32 Idx = Y * 4 + X;
					if (bIsLightmap)
					{
						// Top half = Lightmap0 (LogRGB), bottom half = Lightmap1 (neutral SH directionality = 128)
						Pixels[Idx] = (Y < 2) ? FColor(215, 215, 215, 255) : FColor(128, 128, 128, 255);
					}
					else if (bIsNormalMap)
					{
						Pixels[Idx] = FColor(128, 128, 255, 255);
					}
					else if (bIsUiOrCrosshair)
					{
						const bool bCenterDot = (X >= 1 && X <= 2 && Y >= 1 && Y <= 2);
						Pixels[Idx] = bCenterDot ? FColor(255, 255, 255, 200) : FColor(255, 255, 255, 0);
					}
					else
					{
						Pixels[Idx] = FColor(160, 160, 160, 255);
					}
				}
			}
			Mip->BulkData.Unlock();

			Tex->UpdateResource();
			AttemptedTextures.Add(Key);
			++RepairedCount;
			if (bIsLightmap)
			{
				bRepairedAnyLightmap = true;
			}
		}

		if (RepairedCount > 0)
		{
			UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] (%s) Repaired %d null-resource UTexture2D assets (Lightmaps=%d)."), Reason, RepairedCount, bRepairedAnyLightmap ? 1 : 0);
		}

		if (bRepairedAnyLightmap)
		{
			for (TObjectIterator<UPrimitiveComponent> CompIt; CompIt; ++CompIt)
			{
				UPrimitiveComponent* Comp = *CompIt;
				if (IsValid(Comp) && !Comp->HasAnyFlags(SkipFlags) && Comp->IsRenderStateCreated())
				{
					Comp->MarkRenderStateDirty();
				}
			}
		}

		const auto PendingRTs = TakeMobileRenderTargetsForRepair(bRescanTextures);
		for (const TWeakObjectPtr<UTextureRenderTarget2D>& WeakRT : PendingRTs)
		{
			UTextureRenderTarget2D* RT = WeakRT.Get();
			if (!IsValid(RT) || RT->HasAnyFlags(SkipFlags) || RT->IsUnreachable() ||
				RT->GetResource() != nullptr || RT->SizeX <= 0 || RT->SizeY <= 0)
			{
				continue;
			}
#if PLATFORM_ANDROID
			const AActor* OwnerActor = RT->GetTypedOuter<AActor>();
			const FString RTPath = RT->GetPathName();
			// Skip templates and destroyed objects (do not match _GEN_VARIABLE because
			// live ChildActorComponent actors embed _GEN_VARIABLE_<Class>_CAT_<Id> in paths,
			// and never ReleaseResource synchronously from GameThread while RenderThread draws).
			const bool bSkipInitRT = RT->IsTemplate() ||
				RTPath.Contains(TEXT("DESTROYED_")) ||
				RTPath.Contains(TEXT("TRASH_")) ||
				(OwnerActor && (!IsValid(OwnerActor) || OwnerActor->IsActorBeingDestroyed() || OwnerActor->HasAnyFlags(SkipFlags)));
			if (bSkipInitRT)
			{
				continue;
			}
#endif
			const FObjectKey Key(RT);
			if (AttemptedTextures.Contains(Key))
			{
				continue;
			}

#if PLATFORM_ANDROID
			const bool bIsPortalRT = IsValid(OwnerActor) && OwnerActor->GetClass()->GetPathName() == TEXT("/Game/objects/portal.portal_C");
			const int64 MaxNonPortalRTPixels = IsMobileLowRamModeActive() ? (512LL * 256LL) : (1024LL * 512LL);
			const int64 PixelCount = int64(RT->SizeX) * int64(RT->SizeY);
			if (!bIsPortalRT && PixelCount > MaxNonPortalRTPixels)
			{
				const float Scale = FMath::Sqrt(float(MaxNonPortalRTPixels) / float(PixelCount));
				const int32 OrigX = RT->SizeX;
				const int32 OrigY = RT->SizeY;
				RT->SizeX = FMath::Max(1, FMath::RoundToInt(OrigX * Scale));
				RT->SizeY = FMath::Max(1, FMath::RoundToInt(OrigY * Scale));
				UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_RT_BUDGETED: %s %dx%d -> %dx%d"),
					*RT->GetPathName(), OrigX, OrigY, RT->SizeX, RT->SizeY);
			}
#endif

			RT->UpdateResource();
			AttemptedTextures.Add(Key);
			UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] (%s) Initialized null-resource UTextureRenderTarget2D '%s' (%dx%d) -> Resource=%p"), Reason, *RT->GetPathName(), RT->SizeX, RT->SizeY, static_cast<const void*>(RT->GetResource()));
		}
	}

	void RunPostProcessAndRetainerSweep(UWorld* World = nullptr)
	{
		FMobilePerfScope Perf(EMobilePerfScope::RenderGuard);
		VotVMobileInputGuard::EnsureLitViewportViewMode(TEXT("FrameSweep"));
		const FMobileRenderCandidates& Candidates = GetMobileRenderCandidates();
		constexpr EObjectFlags SkipFlags = RF_ClassDefaultObject | RF_ArchetypeObject | RF_NeedLoad | RF_NeedPostLoad | RF_BeginDestroyed | RF_FinishDestroyed;
		const bool bSteady = World && World->IsGameWorld() && World->GetTimeSeconds() >= 10.0f;
		const bool bFullSweep = !bSteady || ((GFrameCounter & 3) == 0);

		if (bFullSweep)
		{
			for (const auto& Candidate : Candidates.Cameras)
			{
				UCameraComponent* Comp = Candidate.Get();
				if (IsValid(Comp) && !Comp->HasAnyFlags(SkipFlags))
				{
					SanitizePostProcessSettings(Comp->PostProcessSettings, Comp, LoggedStrippedMaterials);
				}
			}

			for (const auto& Candidate : Candidates.Components)
			{
				UPostProcessComponent* Comp = Candidate.Get();
				if (IsValid(Comp) && !Comp->HasAnyFlags(SkipFlags))
				{
					SanitizePostProcessSettings(Comp->Settings, Comp, LoggedStrippedMaterials);
				}
			}

			for (const auto& Candidate : Candidates.Volumes)
			{
				APostProcessVolume* Vol = Candidate.Get();
				if (IsValid(Vol) && !Vol->HasAnyFlags(SkipFlags))
				{
					SanitizePostProcessSettings(Vol->Settings, Vol, LoggedStrippedMaterials);
				}
			}

			for (const auto& Candidate : Candidates.Captures)
			{
				USceneCaptureComponent2D* Comp = Candidate.Get();
				if (IsValid(Comp) && !Comp->HasAnyFlags(SkipFlags))
				{
					SanitizePostProcessSettings(Comp->PostProcessSettings, Comp, LoggedStrippedMaterials);
				}
			}
		}

		for (const auto& Candidate : Candidates.Managers)
		{
			APlayerCameraManager* CamMgr = Candidate.Get();
			if (!IsValid(CamMgr) || CamMgr->HasAnyFlags(SkipFlags))
			{
				continue;
			}

			SanitizePostProcessSettings(CamMgr->ViewTarget.POV.PostProcessSettings, CamMgr, LoggedStrippedMaterials);
			SanitizePostProcessSettings(CamMgr->PendingViewTarget.POV.PostProcessSettings, CamMgr, LoggedStrippedMaterials);

			FMinimalViewInfo CachedPOV = CamMgr->GetCameraCachePOV();
			if (SanitizePostProcessSettings(CachedPOV.PostProcessSettings, CamMgr, LoggedStrippedMaterials) > 0)
			{
				CamMgr->SetCameraCachePOV(CachedPOV);
			}

			FVotVCameraManagerAccessor* Accessor = static_cast<FVotVCameraManagerAccessor*>(CamMgr);
			for (FPostProcessSettings& CachedPP : Accessor->PostProcessBlendCache)
			{
				SanitizePostProcessSettings(CachedPP, CamMgr, LoggedStrippedMaterials);
			}
		}

		if (bFullSweep)
		{
			for (const auto& Candidate : Candidates.Retainers)
			{
				URetainerBox* Retainer = Candidate.Get();
				if (!IsValid(Retainer) || Retainer->HasAnyFlags(SkipFlags))
				{
					continue;
				}

				FVotVRetainerBoxAccessor* Accessor = static_cast<FVotVRetainerBoxAccessor*>(Retainer);
				if (!Accessor->bRetainRender)
				{
					continue;
				}

#if PLATFORM_ANDROID
				// The source warning and its buttons load and accept input, but the
				// reconstructed desktop CRT effect can conceal their render target.
				// Present the original widget tree directly until that effect is recovered.
				const UUserWidget* OwnerWidget = Retainer->GetTypedOuter<UUserWidget>();
				static const FName DisclaimerClassName(TEXT("ui_disclaimer_C"));
				if (OwnerWidget && OwnerWidget->GetClass()->GetFName() == DisclaimerClassName)
				{
					Retainer->SetRetainRendering(false);
					const FName RetPath(*Retainer->GetPathName());
					if (!LoggedRetainerBoxes.Contains(RetPath))
					{
						LoggedRetainerBoxes.Add(RetPath);
						UE_LOG(LogVotVMobile, Display, TEXT("MOBILE_STARTUP_WARNING_DIRECT_UI: retainer=%s sourceWidgetTreeUnchanged=1 desktopEffectBypassed=1"), *Retainer->GetPathName());
					}
					continue;
				}
#endif

				const UMaterialInterface* EffMat = Accessor->EffectMaterial;
				if (!EffMat)
				{
					EffMat = Retainer->GetEffectMaterial();
				}

				if (EffMat && !VotVMobileRenderGuard::HasValidMobileShaderMap(EffMat))
				{
					const FName RetPath(*Retainer->GetPathName());
					if (!LoggedRetainerBoxes.Contains(RetPath))
					{
						LoggedRetainerBoxes.Add(RetPath);
						UE_LOG(LogVotVMobile, Warning, TEXT("[VotV_Mobile] Set URetainerBox '%s' (EffectMaterial='%s') to pass-through mode."), *Retainer->GetPathName(), *EffMat->GetPathName());
					}
					Retainer->SetRetainRendering(false);
				}
			}
		}
	}

private:
#if PLATFORM_ANDROID && PLATFORM_ANDROID_ARM64 && !UE_BUILD_SHIPPING
	FDelegateHandle HangFrameHandle;
#endif
	FDelegateHandle PostEngineInitHandle;
	FDelegateHandle PostWorldInitHandle;
	FDelegateHandle WorldCleanupHandle;
	FDelegateHandle LevelAddedHandle;
	FDelegateHandle PostLoadMapHandle;
	FDelegateHandle PreLoadMapHandle;
	FDelegateHandle WorldTickStartHandle;
	FDelegateHandle WorldPreEndOfFrameHandle;
	FDelegateHandle SlatePreTickHandle;
	FDelegateHandle WillEnterBackgroundHandle;
	FDelegateHandle HasEnteredForegroundHandle;
	FDelegateHandle WillDeactivateHandle;
	FDelegateHandle HasReactivatedHandle;
	FDelegateHandle MemoryTrimHandle;
	bool bDeactivatedPausedWatchdog = false;
	bool bLoadMapPausedWatchdog = false;
	FDelegateHandle UnloadResourcesHandle;
	FDelegateHandle OutOfMemoryHandle;
	TSharedPtr<FMobileTouchInput> TouchInput;
	bool bInstalledMemoryWarningHandler = false;

	TSet<FObjectKey> AttemptedTextures;
	bool bRescanLoadedBodySetups = true;
	bool bRescanLoadedTextures = true;
	TSet<FName> LoggedStrippedMaterials;
	TMap<FString, FString> EmbeddedTextureAssets;
	bool bEmbeddedTextureMapLoaded = false;
	TSet<FName> LoggedRetainerBoxes;
    TSet<FObjectKey> RepairedLandscapes;
    TSet<FObjectKey> RepairedRVTComponents;
    TSet<FObjectKey> LateRVTScannedWorlds;
    TSet<FName> LoggedMissingShaderMaps;
    TWeakObjectPtr<UMaterialInstanceConstant> MobileLandscapeTemplate;
    bool bLandscapeTemplateUnavailable = false;
#if PLATFORM_ANDROID
	uint32 MemoryTravelId = 0;
	TWeakObjectPtr<UWorld> MemoryCheckpointWorld;
	double MemoryCheckpointStartSeconds = 0.0;
	uint32 NextMemoryCheckpoint = 0;
	TWeakObjectPtr<UWorld> PeriodicTrimWorld;
	double LastPeriodicTrimSeconds = 0.0;
	double NextPeriodicTrimCheck = 0.0;
	TWeakObjectPtr<UWorld> IconSyncWorld;
	int32 LastSyncedIconNames = 0;
	int32 LastSyncedIconTexs = 0;
	double NextIconSyncCheck = 0.0;
	bool bPendingMenuPropCleanup = false;
	double MenuPropCleanupAtSeconds = 0.0;
	int32 MenuCleanupStage = 0;
	double LastFullMenuGcSeconds = -100.0;
#endif
	bool bAppInBackground = false;
	bool bPendingPostLoadMemoryTrim = false;
	double PendingPostLoadMemoryTrimAtSeconds = 0.0;
	double LastMemoryLimitSeconds = -10.0;
	double LastAssetSweepSeconds = -10.0;
	double LastPostProcessSweepSeconds = -10.0;
	uint64 LastPostProcessSweepFrame = MAX_uint64;
	int32 LastAssetSweepObjectCount = -1;
};

IMPLEMENT_PRIMARY_GAME_MODULE(FVotV_MobileModule, VotV_Mobile, "VotV_Mobile");

#if PLATFORM_ANDROID
extern FString GFilePathBase;
extern FString GExternalFilePath;

extern "C" __attribute__((used, visibility("default"))) JNIEXPORT void JNICALL
Java_com_epicgames_ue4_GameActivity_nativeVotvForceExternalFilePathBase(JNIEnv*, jobject)
{
	if (!GExternalFilePath.IsEmpty())
	{
		GFilePathBase = GExternalFilePath;
		InstallEmbeddedSkyFixPakAtBoot(GExternalFilePath);
		__android_log_print(
			ANDROID_LOG_INFO,
			"VotVBoot",
			"GFilePathBase forced to GExternalFilePath: %s",
			TCHAR_TO_UTF8(*GFilePathBase));
	}
}
#endif
