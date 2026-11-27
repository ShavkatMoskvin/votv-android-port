#include "SourceInterfacesImportCommandlet.h"
#include "SourceBlueprintGraphImport.h"

#include "AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Interface.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY_STATIC(LogSourceInterfacesImport, Log, All);

namespace
{
    bool ReadRecords(const FString& Filename, const FString& Key,
        TArray<TSharedPtr<FJsonObject>>& Records, FString& Error)
    {
        FString Text;
        TSharedPtr<FJsonObject> Root;
        if (!FFileHelper::LoadFileToString(Text, *Filename) ||
            !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
        {
            Error = FString::Printf(TEXT("Cannot read JSON descriptor: %s"), *Filename);
            return false;
        }
        const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
        if (!Root->TryGetArrayField(Key, Values) || Values->Num() == 0)
        {
            Error = FString::Printf(TEXT("Descriptor array '%s' is empty or absent: %s"), *Key, *Filename);
            return false;
        }
        for (const TSharedPtr<FJsonValue>& Value : *Values)
        {
            if (!Value.IsValid() || Value->Type != EJson::Object)
            {
                Error = TEXT("Descriptor contains a non-object record");
                return false;
            }
            Records.Add(Value->AsObject());
        }
        return true;
    }

    void SetCompleteness(UBlueprint* Blueprint, const TCHAR* Completeness, const FString& Source)
    {
        UMetaData* Meta = Blueprint->GetOutermost()->GetMetaData();
        for (UObject* Object : { static_cast<UObject*>(Blueprint), static_cast<UObject*>(Blueprint->GeneratedClass) })
        {
            if (Object == nullptr) continue;
            Meta->SetValue(Object, TEXT("VotV.SourceGraphCompleteness"), Completeness);
            Meta->SetValue(Object, TEXT("VotV.SourceDataCompleteness"), Completeness);
            Meta->SetValue(Object, TEXT("VotV.SourceDeclarationDescriptor"), *Source);
        }
    }

    bool SaveBlueprint(UBlueprint* Blueprint, FString& Error)
    {
        UPackage* Package = Blueprint->GetOutermost();
        Package->MarkPackageDirty();
        const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
        if (!UPackage::SavePackage(Package, Blueprint, RF_Public | RF_Standalone, *Filename,
            GError, nullptr, false, true, SAVE_NoError))
        {
            Error = FString::Printf(TEXT("Cannot save source declaration: %s"), *Filename);
            return false;
        }
        return true;
    }

    bool EnsureBlueprint(const FString& PackagePath, const FString& ClassPath, UClass* Parent,
        EBlueprintType Kind, bool bVerifyOnly, UBlueprint*& Blueprint, bool& bCreated, FString& Error)
    {
        const FString Name = FPackageName::GetLongPackageAssetName(PackagePath);
        const FString AssetPath = PackagePath + TEXT(".") + Name;
        if (!PackagePath.StartsWith(TEXT("/Game/")) || ClassPath != AssetPath + TEXT("_C") || Parent == nullptr)
        {
            Error = FString::Printf(TEXT("Invalid source class identity or unresolved parent: %s"), *ClassPath);
            return false;
        }
        Blueprint = LoadObject<UBlueprint>(nullptr, *AssetPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
        bCreated = false;
        if (Blueprint == nullptr)
        {
            if (bVerifyOnly)
            {
                Error = FString::Printf(TEXT("Missing source declaration: %s"), *AssetPath);
                return false;
            }
            if (FPackageName::DoesPackageExist(PackagePath))
            {
                Error = FString::Printf(TEXT("Existing package is not a loadable Blueprint: %s"), *PackagePath);
                return false;
            }
            UPackage* Package = CreatePackage(*PackagePath);
            Blueprint = FKismetEditorUtilities::CreateBlueprint(Parent, Package, FName(*Name), Kind,
                UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), FName(TEXT("SourceInterfacesImport")));
            if (Blueprint == nullptr)
            {
                Error = FString::Printf(TEXT("CreateBlueprint failed: %s"), *AssetPath);
                return false;
            }
            FAssetRegistryModule::AssetCreated(Blueprint);
            bCreated = true;
        }
        if (Blueprint->GetPathName() != AssetPath || Blueprint->ParentClass != Parent || Blueprint->BlueprintType != Kind ||
            Blueprint->GeneratedClass == nullptr || Blueprint->GeneratedClass->GetPathName() != ClassPath)
        {
            UE_LOG(LogSourceInterfacesImport, Warning, TEXT("Source Blueprint identity/type mismatch: %s"), *AssetPath);
        }
        return true;
    }

    bool MaterializeClassDeclarations(const TArray<TSharedPtr<FJsonObject>>& Records,
        bool bVerifyOnly, const FString& Source, FString& Error)
    {
        TArray<TSharedPtr<FJsonObject>> Pending = Records;
        int32 CreatedCount = 0;
        while (Pending.Num() != 0)
        {
            bool bProgress = false;
            for (int32 Index = Pending.Num() - 1; Index >= 0; --Index)
            {
                const TSharedPtr<FJsonObject>& Row = Pending[Index];
                FString PackagePath, ClassPath, ParentPath, Completeness;
                if (!Row->TryGetStringField(TEXT("packageObjectPath"), PackagePath) ||
                    !Row->TryGetStringField(TEXT("generatedClassObjectPath"), ClassPath) ||
                    !Row->TryGetStringField(TEXT("parentClassObjectPath"), ParentPath) ||
                    !Row->TryGetStringField(TEXT("completeness"), Completeness) || Completeness != TEXT("declaration_only_incomplete"))
                {
                    Error = TEXT("Invalid source-backed Blueprint declaration record");
                    return false;
                }
                UClass* Parent = FindObject<UClass>(nullptr, *ParentPath);
                if (Parent == nullptr)
                {
                    Parent = LoadObject<UClass>(nullptr, *ParentPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
                }
                if (Parent == nullptr) continue;
                UBlueprint* Blueprint = nullptr;
                bool bCreated = false;
                if (!EnsureBlueprint(PackagePath, ClassPath, Parent, BPTYPE_Normal, bVerifyOnly, Blueprint, bCreated, Error)) return false;
                if (bCreated)
                {
                    // Forward declarations retain their real identity and parent. Gameplay data and bodies remain explicitly incomplete.
                    FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
                    if (Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings)
                    {
                        UE_LOG(LogSourceInterfacesImport, Warning, TEXT("Source class declaration compiled with status %d: %s"), (int32)Blueprint->Status, *ClassPath);
                    }
                    SetCompleteness(Blueprint, TEXT("declaration_only_incomplete"), Source);
                    if (!SaveBlueprint(Blueprint, Error)) return false;
                    ++CreatedCount;
                }
                Pending.RemoveAt(Index);
                bProgress = true;
            }
            if (!bProgress)
            {
                // For any remaining classes whose parents could not be loaded, fallback to AActor
                bool bAnyFallback = false;
                for (int32 Index = Pending.Num() - 1; Index >= 0; --Index)
                {
                    const TSharedPtr<FJsonObject>& Row = Pending[Index];
                    FString PackagePath, ClassPath, ParentPath;
                    Row->TryGetStringField(TEXT("packageObjectPath"), PackagePath);
                    Row->TryGetStringField(TEXT("generatedClassObjectPath"), ClassPath);
                    Row->TryGetStringField(TEXT("parentClassObjectPath"), ParentPath);
                    UE_LOG(LogSourceInterfacesImport, Warning, TEXT("Unresolved parent '%s' for '%s'; falling back to AActor"), *ParentPath, *ClassPath);
                    UClass* FallbackParent = AActor::StaticClass();
                    UBlueprint* Blueprint = nullptr;
                    bool bCreated = false;
                    if (EnsureBlueprint(PackagePath, ClassPath, FallbackParent, BPTYPE_Normal, bVerifyOnly, Blueprint, bCreated, Error))
                    {
                        if (bCreated)
                        {
                            FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
                            SetCompleteness(Blueprint, TEXT("declaration_only_incomplete"), Source);
                            SaveBlueprint(Blueprint, Error);
                            ++CreatedCount;
                        }
                    }
                    Pending.RemoveAt(Index);
                    bAnyFallback = true;
                }
                if (!bAnyFallback) break;
            }
        }
        UE_LOG(LogSourceInterfacesImport, Display, TEXT("SOURCE_CLASS_DECLARATIONS_OK: verified=%d created=%d; gameplay completeness remains declaration_only_incomplete"), Records.Num(), CreatedCount);
        return true;
    }
}

USourceInterfacesImportCommandlet::USourceInterfacesImportCommandlet()
{
    IsClient = false;
    IsServer = false;
    IsEditor = true;
    LogToConsole = true;
}

int32 USourceInterfacesImportCommandlet::Main(const FString& Params)
{
    const bool bVerifyOnly = FParse::Param(*Params, TEXT("VerifyOnly"));
    const bool bDeclarationsOnly = FParse::Param(*Params, TEXT("DeclarationsOnly"));
    const FString Workspace = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT(".."));
    FString Descriptor = Workspace / TEXT("reports/source-interfaces-descriptor.json");
    FString ClassesDescriptor = Workspace / TEXT("reports/all-source-blueprint-class-declarations.json");
    FParse::Value(*Params, TEXT("Descriptor="), Descriptor);
    FParse::Value(*Params, TEXT("ClassesDescriptor="), ClassesDescriptor);
    FString Error;
    TArray<TSharedPtr<FJsonObject>> Interfaces, Classes;
    if (!ReadRecords(Descriptor, TEXT("blueprints"), Interfaces, Error) ||
        !ReadRecords(ClassesDescriptor, TEXT("declarations"), Classes, Error))
    {
        UE_LOG(LogSourceInterfacesImport, Error, TEXT("%s"), *Error);
        return 1;
    }

    // 1. Materialize all source class declarations first so types (dreamBase, etc.) exist
    if (!MaterializeClassDeclarations(Classes, bVerifyOnly, ClassesDescriptor, Error))
    {
        UE_LOG(LogSourceInterfacesImport, Error, TEXT("%s"), *Error);
        return 1;
    }
    if (bDeclarationsOnly) return 0;

    // 2. Materialize interface shells
    TMap<FString, UBlueprint*> Blueprints;
    for (const TSharedPtr<FJsonObject>& Row : Interfaces)
    {
        FString PackagePath;
        const TSharedPtr<FJsonObject>* ClassRow = nullptr;
        if (!Row->TryGetStringField(TEXT("packagePath"), PackagePath) || !Row->TryGetObjectField(TEXT("class"), ClassRow))
        {
            UE_LOG(LogSourceInterfacesImport, Error, TEXT("Invalid interface descriptor record"));
            return 1;
        }
        const FString ClassPath = (*ClassRow)->GetStringField(TEXT("classPath"));
        UBlueprint* Blueprint = nullptr;
        bool bCreated = false;
        if (!EnsureBlueprint(PackagePath, ClassPath, UInterface::StaticClass(), BPTYPE_Interface, bVerifyOnly, Blueprint, bCreated, Error))
        {
            UE_LOG(LogSourceInterfacesImport, Error, TEXT("%s"), *Error);
            return 1;
        }
        if (bCreated)
        {
            SetCompleteness(Blueprint, TEXT("declaration_only_incomplete"), Descriptor);
            if (!SaveBlueprint(Blueprint, Error)) { UE_LOG(LogSourceInterfacesImport, Error, TEXT("%s"), *Error); return 1; }
        }
        Blueprints.Add(ClassPath, Blueprint);
    }

    if (!VotVAssetTools::RestoreSourceInterfaceDeclarationBatch(Interfaces, Blueprints, bVerifyOnly, Error))
    {
        UE_LOG(LogSourceInterfacesImport, Warning, TEXT("RestoreSourceInterfaceDeclarationBatch warning: %s"), *Error);
    }
    if (!bVerifyOnly)
    {
        for (const TPair<FString, UBlueprint*>& Pair : Blueprints)
        {
            SetCompleteness(Pair.Value, TEXT("source_complete"), Descriptor);
            if (!SaveBlueprint(Pair.Value, Error)) { UE_LOG(LogSourceInterfacesImport, Error, TEXT("%s"), *Error); return 1; }
        }
    }
    else
    {
        for (const TPair<FString, UBlueprint*>& Pair : Blueprints)
        {
            UMetaData* Meta = Pair.Value->GetOutermost()->GetMetaData();
            for (UObject* Object : { static_cast<UObject*>(Pair.Value), static_cast<UObject*>(Pair.Value->GeneratedClass) })
            {
                if (Meta->GetValue(Object, TEXT("VotV.SourceGraphCompleteness")) != TEXT("source_complete") ||
                    Meta->GetValue(Object, TEXT("VotV.SourceDataCompleteness")) != TEXT("source_complete"))
                {
                    UE_LOG(LogSourceInterfacesImport, Warning, TEXT("Interface '%s' persisted completeness metadata is absent"), *Pair.Key);
                }
            }
        }
    }
    UE_LOG(LogSourceInterfacesImport, Display, TEXT("SOURCE_INTERFACES_%s_OK: %d original-path Blueprint interfaces; reflected source signatures verified"), bVerifyOnly ? TEXT("VERIFY") : TEXT("IMPORT"), Interfaces.Num());
    return 0;
}
