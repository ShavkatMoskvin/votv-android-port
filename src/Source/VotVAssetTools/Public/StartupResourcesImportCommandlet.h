#pragma once

#include "Commandlets/Commandlet.h"
#include "StartupResourcesImportCommandlet.generated.h"

UCLASS()
class VOTVASSETTOOLS_API UStartupResourcesImportCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UStartupResourcesImportCommandlet();
	virtual int32 Main(const FString& Params) override;
};
