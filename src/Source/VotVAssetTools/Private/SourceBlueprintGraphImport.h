#pragma once

#include "CoreMinimal.h"

class UBlueprint;
class FJsonObject;

using FSourceBlueprintGraphBatchBoundary = TFunction<bool(TMap<FString, UBlueprint*>&, FString&)>;

namespace VotVAssetTools
{
    // Repair editor bookkeeping without dropping unrelated source components.
    void PrepareBlueprintComponentsForCompile(UBlueprint* Blueprint);
    // The caller owns factories, source objects, CDO values, persistence and completeness metadata.
    bool RestoreSourceBlueprintGraphBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
        const TMap<FString, UBlueprint*>& BlueprintsByClassPath,
        const FSourceBlueprintGraphBatchBoundary& BeforeBodyEmission, FString& Error);

    bool RestoreSourceInterfaceDeclarationBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
        const TMap<FString, UBlueprint*>& BlueprintsByClassPath, bool bVerifyOnly, FString& Error);
}
