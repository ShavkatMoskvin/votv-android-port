#pragma once

#include "CoreMinimal.h"
#include "SourceBlueprintGraphImport.h"

class UBlueprint;

class FJsonObject;

namespace VotVPreLoadDependencyImport
{
	/** Build and source-verify the five source-complete preLoad Blueprint assets as one batch. */
	bool MaterializeSourceBlueprintBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
		const FSourceBlueprintGraphBatchBoundary& BeforeBodyEmission, FString& OutError);
}
