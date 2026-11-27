#include "AssetDumpImportCommandlet.h"

#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Components/SceneComponent.h"
#include "Engine/SimpleConstructionScript.h"
#include "GameFramework/Actor.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"

namespace
{
	static const TCHAR* ExpectedPackagePath = TEXT("/Game/MyPlayerController");
	static const TCHAR* ExpectedParentPath = TEXT("/Script/Engine.PlayerController");
	static const TCHAR* ExpectedClassPath = TEXT("/Game/MyPlayerController.MyPlayerController_C");

	bool GetObject(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, TSharedPtr<FJsonObject>& OutObject)
	{
		const TSharedPtr<FJsonObject>* Value = nullptr;
		if (!InObject.IsValid() || !InObject->TryGetObjectField(FString(Field), Value) || Value == nullptr || !Value->IsValid())
		{
			return false;
		}
		OutObject = *Value;
		return true;
	}

	bool GetArray(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, const TArray<TSharedPtr<FJsonValue>>*& OutArray)
	{
		return InObject.IsValid() && InObject->TryGetArrayField(FString(Field), OutArray) && OutArray != nullptr;
	}

	bool GetObjectValue(const TSharedPtr<FJsonValue>& InValue, TSharedPtr<FJsonObject>& OutObject)
	{
		const TSharedPtr<FJsonObject>* Value = nullptr;
		if (!InValue.IsValid() || !InValue->TryGetObject(Value) || Value == nullptr || !Value->IsValid())
		{
			return false;
		}
		OutObject = *Value;
		return true;
	}

	bool GetString(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, FString& OutString)
	{
		return InObject.IsValid() && InObject->TryGetStringField(FString(Field), OutString);
	}

	bool GetInt(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, int32& OutValue)
	{
		return InObject.IsValid() && InObject->TryGetNumberField(FString(Field), OutValue);
	}

	bool GetBool(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, bool& OutValue)
	{
		return InObject.IsValid() && InObject->TryGetBoolField(FString(Field), OutValue);
	}

	bool RequireString(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, const TCHAR* Expected, FString& Error)
	{
		FString Value;
		if (!GetString(Object, Field, Value) || Value != Expected)
		{
			Error = FString::Printf(TEXT("Descriptor field '%s' must be '%s'."), Field, Expected);
			return false;
		}
		return true;
	}

	bool RequireInt(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, int32 Expected, FString& Error)
	{
		int32 Value = 0;
		if (!GetInt(Object, Field, Value) || Value != Expected)
		{
			Error = FString::Printf(TEXT("Descriptor field '%s' must be %d."), Field, Expected);
			return false;
		}
		return true;
	}

	bool ValidateDescriptor(const TSharedPtr<FJsonObject>& Root, FGuid& OutGuid, FString& Error)
	{
		int32 SchemaVersion = 0;
		if (!GetInt(Root, TEXT("schema_version"), SchemaVersion) || SchemaVersion != 1)
		{
			Error = TEXT("Only MyPlayerController descriptor schema_version 1 is supported.");
			return false;
		}

		TSharedPtr<FJsonObject> Package;
		TSharedPtr<FJsonObject> Blueprint;
		TSharedPtr<FJsonObject> CDO;
		TSharedPtr<FJsonObject> SCS;
		if (!GetObject(Root, TEXT("package"), Package) || !GetObject(Root, TEXT("blueprint"), Blueprint) ||
			!GetObject(Root, TEXT("cdo"), CDO) || !GetObject(Root, TEXT("simple_construction_script"), SCS))
		{
			Error = TEXT("Descriptor is missing a required object.");
			return false;
		}

		if (!RequireString(Package, TEXT("path"), ExpectedPackagePath, Error) ||
			!RequireString(Blueprint, TEXT("object_name"), TEXT("MyPlayerController_C"), Error) ||
			!RequireString(Blueprint, TEXT("object_class"), TEXT("/Script/Engine.BlueprintGeneratedClass"), Error) ||
			!RequireString(Blueprint, TEXT("original_parent"), ExpectedParentPath, Error) ||
			!RequireInt(Blueprint, TEXT("class_default_object_export"), 2, Error) ||
			!RequireInt(Blueprint, TEXT("simple_construction_script_export"), 6, Error) ||
			!RequireInt(CDO, TEXT("export_index"), 2, Error) ||
			!RequireInt(SCS, TEXT("export_index"), 6, Error) ||
			!RequireInt(SCS, TEXT("default_scene_root_node_export"), 5, Error))
		{
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* Exports = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
		if (!GetArray(Root, TEXT("exports"), Exports) || Exports->Num() != 6 ||
			!GetArray(Root, TEXT("function_exports"), Functions) || Functions->Num() != 0)
		{
			Error = TEXT("PoC accepts exactly six exports and zero function exports.");
			return false;
		}
		for (int32 Index = 0; Index < Exports->Num(); ++Index)
		{
			TSharedPtr<FJsonObject> Export;
			if (!GetObjectValue((*Exports)[Index], Export) ||
				!RequireInt(Export, TEXT("index"), Index + 1, Error))
			{
				if (Error.IsEmpty())
				{
					Error = TEXT("Descriptor exports are not the expected ordered six-export PoC.");
				}
				return false;
			}
		}

		const TArray<TSharedPtr<FJsonValue>>* CDOProperties = nullptr;
		if (!GetArray(CDO, TEXT("serialized_properties"), CDOProperties) || CDOProperties->Num() != 3)
		{
			Error = TEXT("PoC accepts only the three known CDO properties.");
			return false;
		}
		bool bSeenClickEvents = false;
		bool bSeenTransformComponent = false;
		bool bSeenRootComponent = false;
		for (const TSharedPtr<FJsonValue>& Value : *CDOProperties)
		{
			TSharedPtr<FJsonObject> Property;
			FString Name;
			FString Type;
			if (!GetObjectValue(Value, Property) ||
				!GetString(Property, TEXT("name"), Name) || !GetString(Property, TEXT("value_type"), Type))
			{
				Error = TEXT("Malformed CDO property in descriptor.");
				return false;
			}

			if (Name == TEXT("bEnableClickEvents") && Type == TEXT("bool"))
			{
				bool bValue = false;
				if (bSeenClickEvents || !GetBool(Property, TEXT("value"), bValue) || !bValue)
				{
					Error = TEXT("bEnableClickEvents must occur once and be true.");
					return false;
				}
				bSeenClickEvents = true;
			}
			else if ((Name == TEXT("TransformComponent") || Name == TEXT("RootComponent")) && Type == TEXT("object_reference"))
			{
				int32 TargetExport = 0;
				if (!GetInt(Property, TEXT("target_export"), TargetExport) || TargetExport != 3)
				{
					Error = FString::Printf(TEXT("CDO property '%s' must reference export 3."), *Name);
					return false;
				}
				bool& bSeen = Name == TEXT("TransformComponent") ? bSeenTransformComponent : bSeenRootComponent;
				if (bSeen)
				{
					Error = FString::Printf(TEXT("CDO property '%s' is duplicated."), *Name);
					return false;
				}
				bSeen = true;
			}
			else
			{
				Error = FString::Printf(TEXT("Unknown CDO property '%s' or unsupported value type '%s'."), *Name, *Type);
				return false;
			}
		}
		if (!bSeenClickEvents || !bSeenTransformComponent || !bSeenRootComponent)
		{
			Error = TEXT("Descriptor must contain bEnableClickEvents, TransformComponent and RootComponent.");
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* Templates = nullptr;
		if (!GetArray(Root, TEXT("component_templates"), Templates) || Templates->Num() != 2)
		{
			Error = TEXT("PoC accepts exactly the two described SceneComponent templates.");
			return false;
		}
		bool bSeenNativeTemplate = false;
		bool bSeenSCSTemplate = false;
		for (const TSharedPtr<FJsonValue>& Value : *Templates)
		{
			TSharedPtr<FJsonObject> Template;
			FString Name;
			FString ClassPath;
			int32 ExportIndex = 0;
			int32 OwnerExport = 0;
			const TArray<TSharedPtr<FJsonValue>>* SerializedProperties = nullptr;
			if (!GetObjectValue(Value, Template) ||
				!GetString(Template, TEXT("name"), Name) || !GetString(Template, TEXT("class"), ClassPath) ||
				!GetInt(Template, TEXT("export_index"), ExportIndex) || !GetInt(Template, TEXT("owner_export"), OwnerExport) ||
				!GetArray(Template, TEXT("serialized_properties"), SerializedProperties) || SerializedProperties->Num() != 0 ||
				ClassPath != TEXT("/Script/Engine.SceneComponent"))
			{
				Error = TEXT("Unsupported component template or serialized component properties.");
				return false;
			}
			if (Name == TEXT("TransformComponent0") && ExportIndex == 3 && OwnerExport == 2)
			{
				bSeenNativeTemplate = true;
			}
			else if (Name == TEXT("DefaultSceneRoot_GEN_VARIABLE") && ExportIndex == 4 && OwnerExport == 1)
			{
				bSeenSCSTemplate = true;
			}
			else
			{
				Error = FString::Printf(TEXT("Unexpected component template '%s'."), *Name);
				return false;
			}
		}
		if (!bSeenNativeTemplate || !bSeenSCSTemplate)
		{
			Error = TEXT("Descriptor is missing a known component template.");
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* Nodes = nullptr;
		TSharedPtr<FJsonObject> Membership;
		if (!GetObject(SCS, TEXT("node_membership_evidence"), Membership) ||
			!GetArray(SCS, TEXT("nodes"), Nodes) || Nodes->Num() != 1 ||
			!RequireInt(Membership, TEXT("node_outer_export"), 6, Error))
		{
			if (Error.IsEmpty())
			{
				Error = TEXT("PoC requires the one described SCS default-root node.");
			}
			return false;
		}
		bool bSerializedRootNodes = true;
		bool bSerializedAllNodes = true;
		if (!GetBool(Membership, TEXT("serialized_root_nodes_property"), bSerializedRootNodes) ||
			!GetBool(Membership, TEXT("serialized_all_nodes_property"), bSerializedAllNodes) ||
			bSerializedRootNodes || bSerializedAllNodes)
		{
			Error = TEXT("This PoC only handles the descriptor's unlisted SCS node-membership arrays.");
			return false;
		}

		TSharedPtr<FJsonObject> Node;
		FString GuidString;
		FString VariableName;
		FString ComponentClass;
		int32 NodeIndex = 0;
		int32 TemplateIndex = 0;
		bool bIsDefaultRoot = false;
		if (!GetObjectValue((*Nodes)[0], Node) ||
			!GetInt(Node, TEXT("export_index"), NodeIndex) || NodeIndex != 5 ||
			!GetInt(Node, TEXT("component_template_export"), TemplateIndex) || TemplateIndex != 4 ||
			!GetString(Node, TEXT("variable_guid"), GuidString) ||
			!GetString(Node, TEXT("internal_variable_name"), VariableName) || VariableName != TEXT("DefaultSceneRoot") ||
			!GetString(Node, TEXT("component_class"), ComponentClass) || ComponentClass != TEXT("/Script/Engine.SceneComponent") ||
			!GetBool(Node, TEXT("is_default_scene_root"), bIsDefaultRoot) || !bIsDefaultRoot)
		{
			Error = TEXT("Unsupported SCS node metadata.");
			return false;
		}

		GuidString.ReplaceInline(TEXT("{"), TEXT(""));
		GuidString.ReplaceInline(TEXT("}"), TEXT(""));
		if (!FGuid::Parse(GuidString, OutGuid))
		{
			Error = TEXT("SCS node VariableGuid is not a valid GUID.");
			return false;
		}
		return true;
	}

	USceneComponent* FindComponentSubobject(UObject* Outer, const FName Name)
	{
		TArray<UObject*> Subobjects;
		GetObjectsWithOuter(Outer, Subobjects, false);
		for (UObject* Object : Subobjects)
		{
			if (Object != nullptr && Object->GetFName() == Name)
			{
				return Cast<USceneComponent>(Object);
			}
		}
		return nullptr;
	}

	bool SetInheritedCDOValues(UBlueprintGeneratedClass* GeneratedClass, FString& Error)
	{
		UObject* CDO = GeneratedClass->GetDefaultObject();
		AActor* ActorCDO = Cast<AActor>(CDO);
		if (ActorCDO == nullptr)
		{
			Error = TEXT("Generated class CDO is not an Actor.");
			return false;
		}

		USceneComponent* TransformComponent = FindComponentSubobject(CDO, TEXT("TransformComponent0"));
		if (TransformComponent == nullptr || TransformComponent->GetClass() != USceneComponent::StaticClass())
		{
			Error = TEXT("PlayerController CDO lacks the described native TransformComponent0 subobject.");
			return false;
		}

		FBoolProperty* ClickEventsProperty = FindFProperty<FBoolProperty>(GeneratedClass, TEXT("bEnableClickEvents"));
		FObjectPropertyBase* RootProperty = FindFProperty<FObjectPropertyBase>(GeneratedClass, TEXT("RootComponent"));
		FObjectPropertyBase* TransformProperty = FindFProperty<FObjectPropertyBase>(GeneratedClass, TEXT("TransformComponent"));
		if (ClickEventsProperty == nullptr || RootProperty == nullptr || TransformProperty == nullptr)
		{
			Error = TEXT("Expected inherited PlayerController CDO properties are missing or have unsupported types.");
			return false;
		}

		CDO->Modify();
		ClickEventsProperty->SetPropertyValue_InContainer(CDO, true);
		RootProperty->SetObjectPropertyValue_InContainer(CDO, TransformComponent);
		TransformProperty->SetObjectPropertyValue_InContainer(CDO, TransformComponent);
		if (ActorCDO->GetRootComponent() != TransformComponent ||
			RootProperty->GetObjectPropertyValue_InContainer(CDO) != TransformComponent ||
			TransformProperty->GetObjectPropertyValue_InContainer(CDO) != TransformComponent)
		{
			Error = TEXT("Generated CDO root references did not resolve to TransformComponent0.");
			return false;
		}
		return true;
	}

	bool CreateSCSDefaultRoot(UBlueprint* Blueprint, const FGuid& Guid, FString& Error)
	{
		USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
		UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		if (SCS == nullptr || GeneratedClass == nullptr)
		{
			Error = TEXT("Created Blueprint has no SCS or generated class.");
			return false;
		}

		USCS_Node* Node = SCS->GetDefaultSceneRootNode();
		if (Node == nullptr || Node->GetName() != TEXT("SCS_Node_0") ||
			Node->ComponentClass != USceneComponent::StaticClass() || Node->ComponentTemplate == nullptr ||
			Node->ComponentTemplate->GetName() != TEXT("DefaultSceneRoot_GEN_VARIABLE") ||
			Node->ComponentTemplate->GetOuter() != GeneratedClass)
		{
			Error = TEXT("UE did not create the expected dormant DefaultSceneRoot node and template.");
			return false;
		}

		if (Node->ComponentTemplate->GetClass() != USceneComponent::StaticClass())
		{
			Error = TEXT("UE created an unexpected component class for DefaultSceneRoot.");
			return false;
		}

		Node->Modify();
		Node->VariableGuid = Guid;
		Node->SetVariableName(FName(TEXT("DefaultSceneRoot")), false);

		FObjectPropertyBase* DefaultRootProperty = FindFProperty<FObjectPropertyBase>(USimpleConstructionScript::StaticClass(), TEXT("DefaultSceneRootNode"));
		if (DefaultRootProperty == nullptr)
		{
			Error = TEXT("UE 4.27 SCS DefaultSceneRootNode reflection field is unavailable.");
			return false;
		}
		SCS->Modify();
		DefaultRootProperty->SetObjectPropertyValue_InContainer(SCS, Node);
		Blueprint->Modify();
		return true;
	}

	bool VerifyAsset(const FGuid& ExpectedGuid, FString& Error, FString& Summary)
	{
		UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, TEXT("/Game/MyPlayerController.MyPlayerController"));
		if (Blueprint == nullptr)
		{
			Error = TEXT("Could not load /Game/MyPlayerController.MyPlayerController from disk.");
			return false;
		}
		UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass);
		if (GeneratedClass == nullptr || GeneratedClass->GetPathName() != ExpectedClassPath ||
			GeneratedClass->GetSuperClass() == nullptr || GeneratedClass->GetSuperClass()->GetPathName() != ExpectedParentPath)
		{
			Error = TEXT("Reloaded generated class path or superclass does not match the descriptor.");
			return false;
		}
		if (Blueprint->NewVariables.Num() != 0)
		{
			Error = TEXT("Reloaded Blueprint unexpectedly contains user-defined fields.");
			return false;
		}

		UObject* CDO = GeneratedClass->GetDefaultObject();
		AActor* ActorCDO = Cast<AActor>(CDO);
		FBoolProperty* ClickEventsProperty = FindFProperty<FBoolProperty>(GeneratedClass, TEXT("bEnableClickEvents"));
		FObjectPropertyBase* RootProperty = FindFProperty<FObjectPropertyBase>(GeneratedClass, TEXT("RootComponent"));
		FObjectPropertyBase* TransformProperty = FindFProperty<FObjectPropertyBase>(GeneratedClass, TEXT("TransformComponent"));
		USceneComponent* TransformComponent = FindComponentSubobject(CDO, TEXT("TransformComponent0"));
		if (ActorCDO == nullptr || ClickEventsProperty == nullptr || !ClickEventsProperty->GetPropertyValue_InContainer(CDO) ||
			RootProperty == nullptr || TransformProperty == nullptr || TransformComponent == nullptr ||
			ActorCDO->GetRootComponent() != TransformComponent ||
			RootProperty->GetObjectPropertyValue_InContainer(CDO) != TransformComponent ||
			TransformProperty->GetObjectPropertyValue_InContainer(CDO) != TransformComponent ||
			TransformComponent->GetOuter() != CDO || TransformComponent->GetClass() != USceneComponent::StaticClass())
		{
			Error = TEXT("Reloaded CDO click-event, TransformComponent0, or root references do not match.");
			return false;
		}

		USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript;
		USCS_Node* Node = SCS != nullptr ? SCS->GetDefaultSceneRootNode() : nullptr;
		if (Node == nullptr || Node->GetName() != TEXT("SCS_Node_0") || Node->VariableGuid != ExpectedGuid ||
			Node->GetVariableName() != FName(TEXT("DefaultSceneRoot")) ||
			Node->ComponentClass != USceneComponent::StaticClass() || Node->ComponentTemplate == nullptr ||
			Node->ComponentTemplate->GetName() != TEXT("DefaultSceneRoot_GEN_VARIABLE") ||
			Node->ComponentTemplate->GetOuter() != GeneratedClass ||
			Node->ComponentTemplate->GetClass() != USceneComponent::StaticClass())
		{
			Error = TEXT("Reloaded SCS node, GUID, component class, or template does not match.");
			return false;
		}

		Summary = FString::Printf(TEXT("class=%s superclass=%s clickEvents=true TransformComponent0=%s root=%s scsNode=%s guid=%s template=%s"),
			*GeneratedClass->GetPathName(), *GeneratedClass->GetSuperClass()->GetPathName(),
			*TransformComponent->GetPathName(), *ActorCDO->GetRootComponent()->GetName(),
			*Node->GetName(), *Node->VariableGuid.ToString(EGuidFormats::DigitsWithHyphens),
			*Node->ComponentTemplate->GetPathName());
		return true;
	}
}

UAssetDumpImportCommandlet::UAssetDumpImportCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
}

int32 UAssetDumpImportCommandlet::Main(const FString& Params)
{
	FString DescriptorPath;
	if (!FParse::Value(*Params, TEXT("Descriptor="), DescriptorPath))
	{
		DescriptorPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("../reports/MyPlayerController-asset-descriptor.json"));
	}
	DescriptorPath = FPaths::ConvertRelativePathToFull(DescriptorPath);

	FString JsonText;
	if (!FFileHelper::LoadFileToString(JsonText, *DescriptorPath))
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: cannot read descriptor %s"), *DescriptorPath);
		return 1;
	}
	TSharedPtr<FJsonObject> Descriptor;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
	if (!FJsonSerializer::Deserialize(Reader, Descriptor) || !Descriptor.IsValid())
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: descriptor JSON is invalid."));
		return 1;
	}

	FGuid NodeGuid;
	FString Error;
	if (!ValidateDescriptor(Descriptor, NodeGuid, Error))
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: %s"), *Error);
		return 1;
	}

	if (FParse::Param(*Params, TEXT("VerifyOnly")))
	{
		FString Summary;
		if (!VerifyAsset(NodeGuid, Error, Summary))
		{
			UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_VERIFY_FAIL: %s"), *Error);
			return 1;
		}
		UE_LOG(LogTemp, Display, TEXT("ASSET_IMPORT_VERIFY_OK: %s"), *Summary);
		return 0;
	}

	const FString PackagePath(ExpectedPackagePath);
	const FString PackageFilename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
	if (FPaths::FileExists(PackageFilename) || FindPackage(nullptr, *PackagePath) != nullptr)
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: target already exists; refusing to overwrite %s"), *PackageFilename);
		return 1;
	}

	UClass* ParentClass = StaticLoadClass(UObject::StaticClass(), nullptr, ExpectedParentPath);
	if (ParentClass == nullptr || ParentClass->GetPathName() != ExpectedParentPath)
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: could not load the exact parent class %s"), ExpectedParentPath);
		return 1;
	}

	UPackage* Package = CreatePackage(nullptr, *PackagePath);
	if (Package == nullptr)
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: could not create package %s"), *PackagePath);
		return 1;
	}

	UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(ParentClass, Package, TEXT("MyPlayerController"),
		BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), TEXT("VotVAssetTools"));
	if (Blueprint == nullptr || Blueprint->GeneratedClass == nullptr || Blueprint->NewVariables.Num() != 0)
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: Blueprint creation failed or added user variables."));
		return 1;
	}

	if (!SetInheritedCDOValues(Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass), Error) ||
		!CreateSCSDefaultRoot(Blueprint, NodeGuid, Error))
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: %s"), *Error);
		return 1;
	}

	Blueprint->MarkPackageDirty();
	Package->MarkPackageDirty();
	if (!UPackage::SavePackage(Package, Blueprint, RF_Public | RF_Standalone, *PackageFilename, GError,
		nullptr, false, true, SAVE_NoError))
	{
		UE_LOG(LogTemp, Error, TEXT("ASSET_IMPORT_FAIL: SavePackage failed for %s"), *PackageFilename);
		return 1;
	}

	UE_LOG(LogTemp, Display, TEXT("ASSET_IMPORT_SAVED: %s class=%s cdoClickEvents=true TransformComponent0=root SCSDefaultSceneRootGuid=%s"),
		*PackageFilename, *Blueprint->GeneratedClass->GetPathName(), *NodeGuid.ToString(EGuidFormats::DigitsWithHyphens));
	return 0;
}
