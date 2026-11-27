#include "SourceBlueprintGraphImport.h"
#include "BatchImportDiagnostics.h"
#include "Blueprint/WidgetTree.h"
#include "Components/SceneComponent.h"
#include "Components/Widget.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "UObject/UnrealType.h"
#include "WidgetBlueprint.h"

namespace VotVAssetTools
{
    namespace
    {
        void RemoveSCSNodeReference(USimpleConstructionScript* SCS, const FName Name, USCS_Node* Node)
        {
            FArrayProperty* Property = FindFProperty<FArrayProperty>(SCS->GetClass(), Name);
            FObjectPropertyBase* Inner = Property ? CastField<FObjectPropertyBase>(Property->Inner) : nullptr;
            if (!Inner) return;
            FScriptArrayHelper Array(Property, Property->ContainerPtrToValuePtr<void>(SCS));
            for (int32 Index = Array.Num() - 1; Index >= 0; --Index)
                if (Inner->GetObjectPropertyValue(Array.GetRawPtr(Index)) == Node) Array.RemoveValues(Index);
        }

        void AddSCSRoot(USimpleConstructionScript* SCS, USCS_Node* Node)
        {
            // AddNode validates the entire tree immediately. Source import is
            // still assembling it, so update these two reflected arrays together.
            for (const FName Name : { FName(TEXT("RootNodes")), FName(TEXT("AllNodes")) })
            {
                FArrayProperty* Property = FindFProperty<FArrayProperty>(SCS->GetClass(), Name);
                FObjectPropertyBase* Inner = Property ? CastField<FObjectPropertyBase>(Property->Inner) : nullptr;
                if (!Inner) continue;
                FScriptArrayHelper Array(Property, Property->ContainerPtrToValuePtr<void>(SCS));
                bool bFound = false;
                for (int32 Index = 0; Index < Array.Num(); ++Index)
                    bFound |= Inner->GetObjectPropertyValue(Array.GetRawPtr(Index)) == Node;
                if (!bFound) Inner->SetObjectPropertyValue(Array.GetRawPtr(Array.AddValue()), Node);
            }
        }

        void SyncSCS(UBlueprint* Blueprint)
        {
            for (UClass* Class : { Blueprint->GeneratedClass, Blueprint->SkeletonGeneratedClass })
                if (UBlueprintGeneratedClass* Generated = Cast<UBlueprintGeneratedClass>(Class))
                    Generated->SimpleConstructionScript = Blueprint->SimpleConstructionScript;
        }
    }

    void PrepareBlueprintComponentsForCompile(UBlueprint* Blueprint)
    {
        if (!Blueprint) return;
        if (UWidgetBlueprint* WidgetBlueprint = Cast<UWidgetBlueprint>(Blueprint))
        {
            if (WidgetBlueprint->WidgetTree)
            {
                // These fields are emitted by the widget compiler itself.
                // Keeping a second FBPVariableDescription creates duplicates.
                Blueprint->NewVariables.RemoveAll([&](const FBPVariableDescription& Variable)
                {
                    UWidget* Widget = WidgetBlueprint->WidgetTree->FindWidget(Variable.VarName);
                    return Widget && Widget->bIsVariable;
                });
            }
        }

        USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
        if (!SCS) return;
        SyncSCS(Blueprint);
        USCS_Node* InheritedRoot = nullptr;
        UBlueprint* RootBlueprint = nullptr;
        for (UClass* Parent = Blueprint->ParentClass; Parent; Parent = Parent->GetSuperClass())
        {
            UBlueprint* ParentBlueprint = Cast<UBlueprint>(Parent->ClassGeneratedBy);
            if (!ParentBlueprint || !ParentBlueprint->SimpleConstructionScript) continue;
            SyncSCS(ParentBlueprint);
            for (USCS_Node* Candidate : ParentBlueprint->SimpleConstructionScript->GetRootNodes())
                if (Candidate && Candidate->GetVariableName() == USceneComponent::GetDefaultSceneRootVariableName() &&
                    Candidate->ComponentTemplate && Candidate->ComponentTemplate->IsA<USceneComponent>())
                {
                    InheritedRoot = Candidate;
                    RootBlueprint = ParentBlueprint;
                    break;
                }
            if (InheritedRoot) break;
        }

        TArray<USCS_Node*> Nodes = SCS->GetAllNodes();
        if (SCS->GetDefaultSceneRootNode()) Nodes.AddUnique(SCS->GetDefaultSceneRootNode());
        for (USCS_Node* Node : Nodes)
        {
            if (!Node)
            {
                RemoveSCSNodeReference(SCS, TEXT("RootNodes"), nullptr);
                RemoveSCSNodeReference(SCS, TEXT("AllNodes"), nullptr);
                continue;
            }
            const bool bDuplicateRoot = InheritedRoot &&
                Node->GetVariableName() == USceneComponent::GetDefaultSceneRootVariableName();
            const bool bInvalid = !Node->ComponentClass || !Node->ComponentTemplate;
            if (!bDuplicateRoot && !bInvalid) continue;

            USCS_Node* LocalParent = SCS->FindParentNode(Node);
            const TArray<USCS_Node*> Children = Node->GetChildNodes();
            for (USCS_Node* Child : Children)
            {
                if (!Child) continue;
                Node->RemoveChildNode(Child, false);
                if (LocalParent) LocalParent->AddChildNode(Child, false);
                else
                {
                    AddSCSRoot(SCS, Child);
                    if (InheritedRoot)
                    {
                        Child->SetParent(InheritedRoot);
                        Child->ParentComponentOwnerClassName = RootBlueprint->GeneratedClass->GetFName();
                    }
                }
                if (bDuplicateRoot)
                {
                    USceneComponent* ChildScene = Cast<USceneComponent>(Child->ComponentTemplate);
                    USceneComponent* OldRoot = Cast<USceneComponent>(Node->ComponentTemplate);
                    if (ChildScene && OldRoot)
                        ChildScene->SetRelativeTransform(ChildScene->GetRelativeTransform() * OldRoot->GetRelativeTransform());
                }
            }
            if (LocalParent) LocalParent->RemoveChildNode(Node, false);
            RemoveSCSNodeReference(SCS, TEXT("RootNodes"), Node);
            RemoveSCSNodeReference(SCS, TEXT("AllNodes"), Node);
            if (bInvalid && SCS->GetDefaultSceneRootNode() == Node)
                if (FObjectPropertyBase* DefaultRoot = FindFProperty<FObjectPropertyBase>(SCS->GetClass(), TEXT("DefaultSceneRootNode")))
                    DefaultRoot->SetObjectPropertyValue_InContainer(SCS, nullptr);

            const FString ClassPath = Blueprint->GeneratedClass ? Blueprint->GeneratedClass->GetPathName() : Blueprint->GetPathName();
            if (bInvalid)
                VotVImportDiagnostics::Add(ClassPath, TEXT("scs_node_skipped"),
                    FString::Printf(TEXT("Skipped SCS node '%s' without a usable component class/template; preserved %d children."), *Node->GetPathName(), Children.Num()));
            else
                UE_LOG(LogTemp, Display, TEXT("SOURCE_SCS_INHERITED_ROOT: class=%s node=%s parent=%s children=%d"),
                    *ClassPath, *Node->GetPathName(), *InheritedRoot->GetPathName(), Children.Num());
        }
    }
}
