#include "MobileSaveCommit.h"

#include <atomic>

#if PLATFORM_ANDROID
#include "GameFramework/SaveGame.h"
#include "HAL/PlatformFileManager.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "UObject/ScriptMacros.h"
#include "UObject/Stack.h"
#include "UObject/UnrealType.h"

namespace
{
TWeakObjectPtr<UFunction> SaveFunction;
FNativeFuncPtr OriginalSave = nullptr;
std::atomic<FMobileSaveGateFn> CoopSaveGate{nullptr};
std::atomic<FMobileSaveWrittenFn> CoopSaveWritten{nullptr};

bool CommitSave(USaveGame* Save, const FString& SlotName, int32 UserIndex)
{
	if (!IsInGameThread() || SlotName.IsEmpty() || !IsValid(Save))
	{
		return false;
	}
	if (const FMobileSaveGateFn Gate = CoopSaveGate.load(std::memory_order_acquire))
	{
		if (!Gate(Save, *SlotName))
		{
			UE_LOG(LogTemp, Display, TEXT("MOBILE_SAVE_COMMIT: cancelled by coop gate slot=%s"), *SlotName);
			return false;
		}
	}

	// Match the stock Android generic SaveGameSystem path and serialization.
	// Reject parent traversal before passing the path to AndroidPlatformFile.
	FString RelativeSlot = SlotName;
	FPaths::NormalizeFilename(RelativeSlot);
	TArray<FString> Segments;
	RelativeSlot.ParseIntoArray(Segments, TEXT("/"), false);
	if (!FPaths::IsRelative(RelativeSlot) || Segments.Contains(TEXT("..")) || Segments.Contains(TEXT(".")))
	{
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_SAVE_COMMIT: result=invalid_slot_path user=%d"), UserIndex);
		return false;
	}
	const FString Path = FString::Printf(TEXT("%sSaveGames/%s.sav"), *FPaths::ProjectSavedDir(), *SlotName);
	const FString Pending = Path + TEXT(".pending-") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TArray<uint8> Bytes;
	if (!UGameplayStatics::SaveGameToMemory(Save, Bytes) || Bytes.Num() == 0)
	{
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_SAVE_COMMIT: result=serialize_failed user=%d"), UserIndex);
		return false;
	}

	// The Android physical MoveFile maps to POSIX rename(). Both paths are in
	// the same directory. IFileManager::Move can delete/replace the old file
	// before moving, so use the physical API directly for the commit.
	IPlatformFile& Files = IPlatformFile::GetPlatformPhysical();
	const double Started = FPlatformTime::Seconds();
	const bool bDirectory = Files.CreateDirectoryTree(*FPaths::GetPath(Path));
	TUniquePtr<IFileHandle> File(bDirectory ? Files.OpenWrite(*Pending) : nullptr);
	const bool bWritten = File && File->Write(Bytes.GetData(), Bytes.Num()) && File->Flush(true);
	File.Reset();
	const bool bCommitted = bWritten && Files.MoveFile(*Path, *Pending);
	if (!bCommitted)
	{
		Files.DeleteFile(*Pending);
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_SAVE_COMMIT: result=%s bytes=%d user=%d"),
			bWritten ? TEXT("rename_failed") : TEXT("write_or_flush_failed"), Bytes.Num(), UserIndex);
		return false;
	}
	UE_LOG(LogTemp, Display, TEXT("MOBILE_SAVE_COMMIT: result=ok bytes=%d user=%d writeMs=%.1f"),
		Bytes.Num(), UserIndex, 1000.0 * (FPlatformTime::Seconds() - Started));
	if (const FMobileSaveWrittenFn Written = CoopSaveWritten.load(std::memory_order_acquire))
	{
		Written(Save, *SlotName);
	}
	return true;
}

void SaveGameToSlotThunk(UObject* Context, FFrame& Stack, RESULT_DECL)
{
	P_GET_OBJECT(USaveGame, SaveGameObject);
	P_GET_PROPERTY(FStrProperty, SlotName);
	P_GET_PROPERTY(FIntProperty, UserIndex);
	P_FINISH;
	P_NATIVE_BEGIN;
	*static_cast<bool*>(RESULT_PARAM) = CommitSave(SaveGameObject, SlotName, UserIndex);
	P_NATIVE_END;
}
}
#endif

void InstallMobileSaveCommit()
{
#if PLATFORM_ANDROID
	if (OriginalSave) { return; }
	UFunction* Function = UGameplayStatics::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UGameplayStatics, SaveGameToSlot));
	const FObjectPropertyBase* Save = Function ? FindFProperty<FObjectPropertyBase>(Function, TEXT("SaveGameObject")) : nullptr;
	if (!Function || !Function->GetNativeFunc() || Function->NumParms != 4 ||
		!Save || Save->PropertyClass != USaveGame::StaticClass() ||
		!FindFProperty<FStrProperty>(Function, TEXT("SlotName")) ||
		!FindFProperty<FIntProperty>(Function, TEXT("UserIndex")) ||
		!FindFProperty<FBoolProperty>(Function, TEXT("ReturnValue")))
	{
		UE_LOG(LogTemp, Warning, TEXT("MOBILE_SAVE_COMMIT_HOOK: incompatible signature; stock route retained"));
		return;
	}
	OriginalSave = Function->GetNativeFunc();
	SaveFunction = Function;
	Function->SetNativeFunc(&SaveGameToSlotThunk);
	UE_LOG(LogTemp, Display, TEXT("MOBILE_SAVE_COMMIT_HOOK: sync blueprint route installed"));
#endif
}

void ShutdownMobileSaveCommit()
{
#if PLATFORM_ANDROID
	if (UFunction* Function = SaveFunction.Get())
	{
		if (OriginalSave && Function->GetNativeFunc() == &SaveGameToSlotThunk)
		{
			Function->SetNativeFunc(OriginalSave);
		}
	}
	SaveFunction.Reset();
	OriginalSave = nullptr;
	CoopSaveGate.store(nullptr, std::memory_order_release);
	CoopSaveWritten.store(nullptr, std::memory_order_release);
#endif
}

bool IsMobileSaveCommitInstalled()
{
#if PLATFORM_ANDROID
	return OriginalSave != nullptr;
#else
	return false;
#endif
}

void SetMobileSaveGate(FMobileSaveGateFn Gate)
{
#if PLATFORM_ANDROID
	CoopSaveGate.store(Gate, std::memory_order_release);
#else
	(void)Gate;
#endif
}

void SetMobileSaveWritten(FMobileSaveWrittenFn Written)
{
#if PLATFORM_ANDROID
	CoopSaveWritten.store(Written, std::memory_order_release);
#else
	(void)Written;
#endif
}
