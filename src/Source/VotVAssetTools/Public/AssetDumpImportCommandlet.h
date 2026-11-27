#pragma once

#include "Commandlets/Commandlet.h"
#include "AssetDumpImportCommandlet.generated.h"

UCLASS()
class VOTVASSETTOOLS_API UAssetDumpImportCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UAssetDumpImportCommandlet();
	virtual int32 Main(const FString& Params) override;
};
