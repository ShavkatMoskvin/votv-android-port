#pragma once

#include "CoreMinimal.h"

class UObject;

using FMobileSaveGateFn = bool (*)(UObject* SaveObject, const TCHAR* SlotName);
using FMobileSaveWrittenFn = void (*)(UObject* SaveObject, const TCHAR* SlotName);

VOTV_MOBILE_API void InstallMobileSaveCommit();
VOTV_MOBILE_API void ShutdownMobileSaveCommit();
VOTV_MOBILE_API bool IsMobileSaveCommitInstalled();
VOTV_MOBILE_API void SetMobileSaveGate(FMobileSaveGateFn Gate);
VOTV_MOBILE_API void SetMobileSaveWritten(FMobileSaveWrittenFn Written);
