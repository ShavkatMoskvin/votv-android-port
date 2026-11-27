#pragma once

#include "Commandlets/Commandlet.h"
#include "StartupBlueprintsImportCommandlet.generated.h"

UCLASS()
class VOTVASSETTOOLS_API UStartupBlueprintsImportCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UStartupBlueprintsImportCommandlet();
	virtual int32 Main(const FString& Params) override;
};
