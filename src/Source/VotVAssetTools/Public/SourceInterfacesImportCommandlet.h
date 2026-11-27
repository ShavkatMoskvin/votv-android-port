#pragma once

#include "Commandlets/Commandlet.h"
#include "SourceInterfacesImportCommandlet.generated.h"

UCLASS()
class VOTVASSETTOOLS_API USourceInterfacesImportCommandlet final : public UCommandlet
{
    GENERATED_BODY()
public:
    USourceInterfacesImportCommandlet();
    virtual int32 Main(const FString& Params) override;
};
