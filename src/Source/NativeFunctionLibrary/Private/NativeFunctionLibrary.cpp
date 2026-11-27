#include "NativeFunctionLibraryBPLibrary.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, NativeFunctionLibrary);

void UNativeFunctionLibraryBPLibrary::SortActorsByDistance(AActor* RelativeTo, TArray<AActor*> Array, TArray<AActor*>& ReturnValue)
{
    ReturnValue = MoveTemp(Array);
    if (!RelativeTo)
    {
        return;
    }
    const FVector Origin = RelativeTo->GetActorLocation();
    ReturnValue.Sort([&Origin](const AActor& A, const AActor& B)
    {
        return FVector::DistSquared(A.GetActorLocation(), Origin) < FVector::DistSquared(B.GetActorLocation(), Origin);
    });
}

void UNativeFunctionLibraryBPLibrary::SortActorsByLocation(FVector RelativeTo, TArray<AActor*> Array, TArray<AActor*>& ReturnValue)
{
    ReturnValue = MoveTemp(Array);
    ReturnValue.Sort([&RelativeTo](const AActor& A, const AActor& B)
    {
        return FVector::DistSquared(A.GetActorLocation(), RelativeTo) < FVector::DistSquared(B.GetActorLocation(), RelativeTo);
    });
}

bool UNativeFunctionLibraryBPLibrary::StringArrayToFile(const TArray<FString>& Strings, const FString& Filename)
{
    return FFileHelper::SaveStringArrayToFile(Strings, *Filename);
}
