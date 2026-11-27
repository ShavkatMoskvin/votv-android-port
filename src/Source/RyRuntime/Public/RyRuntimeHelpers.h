#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Engine/LatentActionManager.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "UObject/SoftObjectPtr.h"
#include "RyRuntimeHelpers.generated.h"

UENUM(BlueprintType)
enum class ERyTickUntilStopInExecs : uint8
{
    Start,
    Stop
};

UENUM(BlueprintType)
enum class ERyTickUntilStopOutExecs : uint8
{
    Tick,
    Stopped
};

UCLASS()
class RYRUNTIME_API URyRuntimeWorldHelpers : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category = "RyRuntime", meta = (WorldContext = "WorldContextObject", Latent, LatentInfo = "LatentInfo", ExpandEnumAsExecs = "InExecs,OutExecs"))
    static void TickUntilStop(const UObject* WorldContextObject, ERyTickUntilStopInExecs InExecs, ERyTickUntilStopOutExecs& OutExecs, FLatentActionInfo LatentInfo);
};

UCLASS()
class RYRUNTIME_API URyRuntimeObjectHelpers : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintPure, Category = "RyRuntime")
    static void GetClassHierarchy(UClass* Class, TArray<UClass*>& ClassHierarchy, const bool includeSelf = true);

    UFUNCTION(BlueprintPure, Category = "RyRuntime")
    static bool IsLiveSoftObjectReference(const TSoftObjectPtr<UObject>& SoftObjectReference);
};

UCLASS()
class RYRUNTIME_API URyRuntimeNavigationHelpers : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category = "RyRuntime")
    static void SetCanEverAffectNavigation(UActorComponent* actorComponent, const bool canEverAffectNavigation);
};

UCLASS()
class RYRUNTIME_API URyRuntimeProjectHelpers : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintPure, Category = "RyRuntime")
    static bool IsWithEditor();
};

UCLASS()
class RYRUNTIME_API URyRuntimeStringHelpers : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintPure, Category = "RyRuntime")
    static bool IsEmpty(FString InString);

    UFUNCTION(BlueprintPure, Category = "RyRuntime")
    static FString Conv_Int64ToString(int64 InInt64);
};
