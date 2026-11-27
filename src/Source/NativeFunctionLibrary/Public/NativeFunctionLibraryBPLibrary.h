#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "NativeFunctionLibraryBPLibrary.generated.h"

UCLASS()
class NATIVEFUNCTIONLIBRARY_API UNativeFunctionLibraryBPLibrary : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()

public:
    UFUNCTION(BlueprintCallable, Category = "NativeFunctionLibrary")
    static void SortActorsByDistance(AActor* RelativeTo, TArray<AActor*> Array, TArray<AActor*>& ReturnValue);

    UFUNCTION(BlueprintCallable, Category = "NativeFunctionLibrary")
    static void SortActorsByLocation(FVector RelativeTo, TArray<AActor*> Array, TArray<AActor*>& ReturnValue);

    UFUNCTION(BlueprintCallable, Category = "NativeFunctionLibrary")
    static bool StringArrayToFile(const TArray<FString>& Strings, const FString& Filename);
};
