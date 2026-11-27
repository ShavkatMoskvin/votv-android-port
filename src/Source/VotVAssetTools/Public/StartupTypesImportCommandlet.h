#pragma once

#include "Commandlets/Commandlet.h"
#include "StartupTypesImportCommandlet.generated.h"

UCLASS()
class VOTVASSETTOOLS_API UStartupTypesImportCommandlet final : public UCommandlet
{
	GENERATED_BODY()

public:
	UStartupTypesImportCommandlet();
	virtual int32 Main(const FString& Params) override;
};
