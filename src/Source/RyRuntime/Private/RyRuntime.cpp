#include "RyRuntimeHelpers.h"
#include "LatentActions.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_MODULE(FDefaultModuleImpl, RyRuntime);

namespace
{
    class FRyTickUntilStopAction : public FPendingLatentAction
    {
    public:
        ERyTickUntilStopOutExecs& OutExecs;
        FName ExecutionFunction;
        int32 OutputLink;
        FWeakObjectPtr CallbackTarget;
        bool bStopping = false;

        FRyTickUntilStopAction(ERyTickUntilStopOutExecs& InOutExecs, const FLatentActionInfo& LatentInfo)
            : OutExecs(InOutExecs)
            , ExecutionFunction(LatentInfo.ExecutionFunction)
            , OutputLink(LatentInfo.Linkage)
            , CallbackTarget(LatentInfo.CallbackTarget)
        {
        }

        virtual void UpdateOperation(FLatentResponse& Response) override
        {
            if (bStopping)
            {
                OutExecs = ERyTickUntilStopOutExecs::Stopped;
                Response.FinishAndTriggerIf(true, ExecutionFunction, OutputLink, CallbackTarget);
            }
            else
            {
                OutExecs = ERyTickUntilStopOutExecs::Tick;
                Response.TriggerLink(ExecutionFunction, OutputLink, CallbackTarget);
            }
        }
    };
}

void URyRuntimeWorldHelpers::TickUntilStop(const UObject* WorldContextObject, ERyTickUntilStopInExecs InExecs, ERyTickUntilStopOutExecs& OutExecs, FLatentActionInfo LatentInfo)
{
    UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull) : nullptr;
    if (!World)
    {
        return;
    }

    FLatentActionManager& LatentActionManager = World->GetLatentActionManager();
    FRyTickUntilStopAction* Action = LatentActionManager.FindExistingAction<FRyTickUntilStopAction>(LatentInfo.CallbackTarget, LatentInfo.UUID);

    if (InExecs == ERyTickUntilStopInExecs::Start)
    {
        if (!Action)
        {
            LatentActionManager.AddNewAction(LatentInfo.CallbackTarget, LatentInfo.UUID, new FRyTickUntilStopAction(OutExecs, LatentInfo));
        }
    }
    else if (InExecs == ERyTickUntilStopInExecs::Stop)
    {
        if (Action)
        {
            Action->bStopping = true;
        }
    }
}

void URyRuntimeObjectHelpers::GetClassHierarchy(UClass* Class, TArray<UClass*>& ClassHierarchy, const bool includeSelf)
{
    ClassHierarchy.Reset();
    if (!Class)
    {
        return;
    }
    UClass* Current = includeSelf ? Class : Class->GetSuperClass();
    while (Current)
    {
        ClassHierarchy.Add(Current);
        Current = Current->GetSuperClass();
    }
}

bool URyRuntimeObjectHelpers::IsLiveSoftObjectReference(const TSoftObjectPtr<UObject>& SoftObjectReference)
{
    return SoftObjectReference.Get() != nullptr;
}

void URyRuntimeNavigationHelpers::SetCanEverAffectNavigation(UActorComponent* actorComponent, const bool canEverAffectNavigation)
{
    if (actorComponent)
    {
        actorComponent->SetCanEverAffectNavigation(canEverAffectNavigation);
    }
}

bool URyRuntimeProjectHelpers::IsWithEditor()
{
    return false;
}

bool URyRuntimeStringHelpers::IsEmpty(FString InString)
{
    return InString.IsEmpty();
}

FString URyRuntimeStringHelpers::Conv_Int64ToString(int64 InInt64)
{
    return LexToString(InInt64);
}
