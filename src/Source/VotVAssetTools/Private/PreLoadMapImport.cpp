#include "PreLoadMapImport.h"
#include "PreLoadDependencyImport.h"

#include "Components/AudioComponent.h"
#include "Components/SceneComponent.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptActor.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"
#include "Factories/WorldFactory.h"
#include "FileHelpers.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/WorldSettings.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Sound/AmbientSound.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace VotVPreLoadMapImport
{
	namespace
	{
		const TCHAR* const PreLoadPackageName = TEXT("/Game/maps/preLoad");
		const TCHAR* const PreLoadAssetName = TEXT("preLoad");
		const TCHAR* const WorldSettingsClassPath = TEXT("/Script/Engine.WorldSettings");
		const TCHAR* const LevelScriptClassName = TEXT("preLoad_C");

		using FJsonObjectPtr = TSharedPtr<FJsonObject>;
		using FJsonValueArray = TArray<TSharedPtr<FJsonValue>>;

		void SetError(FString& OutError, const FString& Message)
		{
			OutError = Message;
		}

		bool GetObjectValue(const TSharedPtr<FJsonValue>& Value, FJsonObjectPtr& OutObject)
		{
			if (!Value.IsValid() || Value->Type != EJson::Object)
			{
				return false;
			}
			OutObject = Value->AsObject();
			return OutObject.IsValid();
		}

		bool GetObjectField(const FJsonObjectPtr& Object, const TCHAR* Field, FJsonObjectPtr& OutObject)
		{
			const FJsonObjectPtr* Value = nullptr;
			if (!Object.IsValid() || !Object->TryGetObjectField(Field, Value) || Value == nullptr || !Value->IsValid())
			{
				return false;
			}
			OutObject = *Value;
			return true;
		}

		bool GetArrayField(const FJsonObjectPtr& Object, const TCHAR* Field, const FJsonValueArray*& OutArray)
		{
			return Object.IsValid() && Object->TryGetArrayField(Field, OutArray) && OutArray != nullptr;
		}

		bool GetIntField(const FJsonObjectPtr& Object, const TCHAR* Field, int32& OutValue)
		{
			double Number = 0.0;
			if (!Object.IsValid() || !Object->TryGetNumberField(Field, Number) || Number < MIN_int32 || Number > MAX_int32)
			{
				return false;
			}
			const int64 Integer = static_cast<int64>(Number);
			if (static_cast<double>(Integer) != Number) return false;
			OutValue = static_cast<int32>(Number);
			return true;
		}

		bool GetRequiredString(const FJsonObjectPtr& Object, const TCHAR* Field, FString& OutValue)
		{
			return Object.IsValid() && Object->TryGetStringField(Field, OutValue) && !OutValue.IsEmpty();
		}

		bool IsNullOrMissing(const FJsonObjectPtr& Object, const TCHAR* Field)
		{
			if (!Object.IsValid()) return true;
			const TSharedPtr<FJsonValue> Value = Object->TryGetField(Field);
			return !Value.IsValid() || Value->Type == EJson::Null;
		}

		bool LoadActorReport(const FString& ActorReportPath, FJsonObjectPtr& OutReport,
			const FJsonValueArray*& OutActors, const FJsonValueArray*& OutComponents,
			const FJsonValueArray*& OutOwnedObjects, FString& OutError)
		{
			OutReport.Reset();
			OutActors = nullptr;
			OutComponents = nullptr;
			OutOwnedObjects = nullptr;
			FString JsonText;
			if (!FFileHelper::LoadFileToString(JsonText, *ActorReportPath))
			{
				SetError(OutError, FString::Printf(TEXT("Could not read parsed PreLoad actor report: %s."), *ActorReportPath));
				return false;
			}

			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
			if (!FJsonSerializer::Deserialize(Reader, OutReport) || !OutReport.IsValid() ||
				!GetArrayField(OutReport, TEXT("actors"), OutActors) ||
				!GetArrayField(OutReport, TEXT("components"), OutComponents) ||
				!GetArrayField(OutReport, TEXT("owned_objects"), OutOwnedObjects))
			{
				SetError(OutError, FString::Printf(TEXT("Parsed PreLoad actor report is malformed or lacks actors/components/owned_objects: %s."), *ActorReportPath));
				return false;
			}
			if (OutActors->Num() == 0)
			{
				SetError(OutError, TEXT("Parsed PreLoad actor report contains no source actors."));
				return false;
			}
			return true;
		}

		UObject* LoadExactObject(const FString& ObjectPath)
		{
			if (ObjectPath.IsEmpty()) return nullptr;
			UObject* Object = LoadObject<UObject>(nullptr, *ObjectPath);
			return Object && Object->GetPathName() == ObjectPath ? Object : nullptr;
		}

		UObject* LoadExactObjectQuiet(const FString& ObjectPath)
		{
			if (ObjectPath.IsEmpty()) return nullptr;
			UObject* Object = LoadObject<UObject>(nullptr, *ObjectPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
			return Object && Object->GetPathName() == ObjectPath ? Object : nullptr;
		}

		UClass* LoadExactClass(const FString& ClassPath)
		{
			UClass* Class = LoadObject<UClass>(nullptr, *ClassPath);
			return Class && Class->GetPathName() == ClassPath ? Class : nullptr;
		}

		UObject* ResolveSourceDefaultSubobjectTemplate(UClass* OwnerClass, const FString& OwnerClassPath,
			const FString& Name, const FString& ClassPath, const FString& SourceTemplatePath)
		{
			UClass* ExpectedClass = LoadExactClass(ClassPath);
			if (!ExpectedClass) return nullptr;

			if (UObject* ExactTemplate = LoadExactObjectQuiet(SourceTemplatePath))
			{
				return ExactTemplate->GetClass() == ExpectedClass ? ExactTemplate : nullptr;
			}

			// The source descriptor resolves package imports by following OuterIndex and joining every
			// object name with '.'. UE's GetPathName instead uses ':' for a default subobject whose
			// Outer is a CDO directly contained by a package. Only repair that proven case by resolving
			// the exact owner-class hierarchy CDO and matching the direct subobject name and class.
			if (!OwnerClass || OwnerClass->GetPathName() != OwnerClassPath || Name.IsEmpty() || SourceTemplatePath.IsEmpty())
			{
				return nullptr;
			}
			for (UClass* TemplateOwnerClass = OwnerClass; TemplateOwnerClass != nullptr;
				TemplateOwnerClass = TemplateOwnerClass->GetSuperClass())
			{
				UObject* ClassDefaultObject = TemplateOwnerClass->GetDefaultObject();
				if (!ClassDefaultObject || ClassDefaultObject->GetClass() != TemplateOwnerClass) continue;

				UObject* Template = FindObject<UObject>(ClassDefaultObject, *Name);
				if (!Template || Template->GetOuter() != ClassDefaultObject || Template->GetFName() != FName(*Name) ||
					Template->GetClass() != ExpectedClass)
				{
					continue;
				}

				const FString SourceJoinedPath = ClassDefaultObject->GetPathName() + TEXT(".") + Name;
				if (SourceTemplatePath == SourceJoinedPath) return Template;
			}
			return nullptr;
		}

		bool CheckExternalReference(const FString& ObjectPath, const TSet<FString>& SourceObjectPaths,
			TArray<FString>& OutUnresolved)
		{
			if (ObjectPath.IsEmpty()) return true;
			if (SourceObjectPaths.Contains(ObjectPath)) return true;
			if (ObjectPath.StartsWith(TEXT("/Game/")) || ObjectPath.StartsWith(TEXT("/Script/")))
			{
				if (!LoadExactObject(ObjectPath))
				{
					OutUnresolved.AddUnique(ObjectPath);
					return false;
				}
				return true;
			}
			OutUnresolved.AddUnique(ObjectPath);
			return false;
		}

		bool GetSourceObjectPath(const FJsonObjectPtr& Row, FString& OutPath)
		{
			return GetRequiredString(Row, TEXT("object_path"), OutPath);
		}

		bool ValidateReportStructure(const FJsonValueArray& Actors, const FJsonValueArray& Components,
			const FJsonValueArray& OwnedObjects, FString& OutError)
		{
			TMap<int32, FJsonObjectPtr> ActorsByExport;
			TMap<int32, FJsonObjectPtr> ComponentsByExport;
			TSet<FString> SourceObjectPaths;
			TArray<FString> Issues;

			for (const TSharedPtr<FJsonValue>& Value : Actors)
			{
				FJsonObjectPtr Actor;
				FString Name;
				FString ClassPath;
				FString ObjectPath;
				int32 ExportIndex = 0;
				if (!GetObjectValue(Value, Actor) || !GetIntField(Actor, TEXT("export_index"), ExportIndex) || ExportIndex <= 0 ||
					!GetRequiredString(Actor, TEXT("name"), Name) || !GetRequiredString(Actor, TEXT("class"), ClassPath) ||
					!GetSourceObjectPath(Actor, ObjectPath) || ActorsByExport.Contains(ExportIndex))
				{
					Issues.Add(TEXT("an actor row lacks a unique source export, name, class, or object path"));
					continue;
				}
				ActorsByExport.Add(ExportIndex, Actor);
				SourceObjectPaths.Add(ObjectPath);

				if (ClassPath == LevelScriptClassName)
				{
					if (Name != TEXT("preLoad_C_1")) Issues.Add(TEXT("the LevelScript actor name does not match its source export"));
				}
				else if (ClassPath == WorldSettingsClassPath)
				{
					if (Name != TEXT("WorldSettings")) Issues.Add(TEXT("the WorldSettings actor name does not match its source export"));
				}
				else if (ClassPath == TEXT("/Script/Engine.AmbientSound") || ClassPath == TEXT("/Script/Engine.Pawn"))
				{
					if (!LoadExactClass(ClassPath)) Issues.Add(FString::Printf(TEXT("native actor class '%s' is unavailable"), *ClassPath));
					if (!IsNullOrMissing(Actor, TEXT("attach_parent")))
						Issues.Add(FString::Printf(TEXT("actor '%s' has an attachment that this source map importer cannot represent exactly"), *Name));
				}
				else
				{
					Issues.Add(FString::Printf(TEXT("actor '%s' has unsupported exact class '%s'"), *Name, *ClassPath));
				}
			}

			for (const TSharedPtr<FJsonValue>& Value : Components)
			{
				FJsonObjectPtr Component;
				FString Name;
				FString ClassPath;
				FString TemplatePath;
				FString ObjectPath;
				int32 ExportIndex = 0;
				int32 OwnerExportIndex = 0;
				int32 ActorExportIndex = 0;
				if (!GetObjectValue(Value, Component) || !GetIntField(Component, TEXT("export_index"), ExportIndex) || ExportIndex <= 0 ||
					!GetIntField(Component, TEXT("owner_export_index"), OwnerExportIndex) ||
					!GetIntField(Component, TEXT("actor_export_index"), ActorExportIndex) ||
					!GetRequiredString(Component, TEXT("name"), Name) || !GetRequiredString(Component, TEXT("class"), ClassPath) ||
					!GetRequiredString(Component, TEXT("template"), TemplatePath) ||
					!GetSourceObjectPath(Component, ObjectPath) || ComponentsByExport.Contains(ExportIndex) ||
					!ActorsByExport.Contains(OwnerExportIndex) || OwnerExportIndex != ActorExportIndex)
				{
					Issues.Add(TEXT("a component row lacks exact owner/export/template identity or a unique export index"));
					continue;
				}
				ComponentsByExport.Add(ExportIndex, Component);
				SourceObjectPaths.Add(ObjectPath);
				FJsonObjectPtr OwnerActor = ActorsByExport.FindRef(OwnerExportIndex);
				FString OwnerClassPath;
				UClass* OwnerClass = OwnerActor && GetRequiredString(OwnerActor, TEXT("class"), OwnerClassPath)
					? LoadExactClass(OwnerClassPath) : nullptr;
				UObject* Template = ResolveSourceDefaultSubobjectTemplate(OwnerClass, OwnerClassPath,
					Name, ClassPath, TemplatePath);
				if (!Template || Template->GetClass()->GetPathName() != ClassPath)
				{
					Issues.Add(FString::Printf(TEXT("component '%s' exact native template '%s' is unavailable or has a different class"), *Name, *TemplatePath));
				}
				if (ClassPath != TEXT("/Script/Engine.AudioComponent") && ClassPath != TEXT("/Script/Engine.SceneComponent"))
				{
					Issues.Add(FString::Printf(TEXT("component '%s' has unsupported exact class '%s'"), *Name, *ClassPath));
				}
			}

			for (const TSharedPtr<FJsonValue>& Value : OwnedObjects)
			{
				FJsonObjectPtr Object;
				FString Name;
				FString ClassPath;
				FString TemplatePath;
				FString ObjectPath;
				int32 OwnerExportIndex = 0;
				int32 ActorExportIndex = 0;
				if (!GetObjectValue(Value, Object) || !GetIntField(Object, TEXT("owner_export_index"), OwnerExportIndex) ||
					!GetIntField(Object, TEXT("actor_export_index"), ActorExportIndex) ||
					!GetRequiredString(Object, TEXT("name"), Name) || !GetRequiredString(Object, TEXT("class"), ClassPath) ||
					!GetRequiredString(Object, TEXT("template"), TemplatePath) ||
					!GetSourceObjectPath(Object, ObjectPath) || !ActorsByExport.Contains(OwnerExportIndex) || OwnerExportIndex != ActorExportIndex)
				{
					Issues.Add(TEXT("an owned-object row lacks exact owner/export/template identity"));
					continue;
				}
				SourceObjectPaths.Add(ObjectPath);
				bool bIsComponent = false;
				Object->TryGetBoolField(TEXT("is_component"), bIsComponent);
				UObject* Template = nullptr;
				if (bIsComponent)
				{
					FJsonObjectPtr OwnerActor = ActorsByExport.FindRef(OwnerExportIndex);
					FString OwnerClassPath;
					UClass* OwnerClass = OwnerActor && GetRequiredString(OwnerActor, TEXT("class"), OwnerClassPath)
						? LoadExactClass(OwnerClassPath) : nullptr;
					Template = ResolveSourceDefaultSubobjectTemplate(OwnerClass, OwnerClassPath,
						Name, ClassPath, TemplatePath);
				}
				else
				{
					Template = LoadExactObject(TemplatePath);
				}
				if (!Template || Template->GetClass()->GetPathName() != ClassPath)
				{
					Issues.Add(FString::Printf(TEXT("owned object '%s' exact native template '%s' is unavailable or has a different class"), *Name, *TemplatePath));
				}
				if (ClassPath != TEXT("/Script/NavigationSystem.NavigationSystemModuleConfig") &&
					ClassPath != TEXT("/Script/Engine.AudioComponent") && ClassPath != TEXT("/Script/Engine.SceneComponent"))
				{
					Issues.Add(FString::Printf(TEXT("owned object '%s' has unsupported exact class '%s'"), *Name, *ClassPath));
				}
			}

			if (ActorsByExport.Num() != Actors.Num() || ComponentsByExport.Num() != Components.Num())
			{
				Issues.Add(TEXT("source actor/component export indexes are not uniquely represented"));
			}
			for (const TSharedPtr<FJsonValue>& Value : Actors)
			{
				FJsonObjectPtr Actor;
				int32 RootComponentIndex = 0;
				if (!GetObjectValue(Value, Actor)) continue;
				FString ActorClass;
				FString ActorName;
				GetRequiredString(Actor, TEXT("class"), ActorClass);
				GetRequiredString(Actor, TEXT("name"), ActorName);
				if (ActorClass == TEXT("/Script/Engine.AmbientSound") || ActorClass == TEXT("/Script/Engine.Pawn"))
				{
					if (!GetIntField(Actor, TEXT("root_component"), RootComponentIndex) ||
						!ComponentsByExport.Contains(RootComponentIndex))
					{
						Issues.Add(FString::Printf(TEXT("actor '%s' has no exact component export for its serialized root"), *ActorName));
					}
				}
			}

			for (const TSharedPtr<FJsonValue>& Value : Actors)
			{
				FJsonObjectPtr Row;
				if (!GetObjectValue(Value, Row)) continue;
				const FJsonValueArray* Properties = nullptr;
				if (!GetArrayField(Row, TEXT("properties"), Properties))
				{
					Issues.Add(TEXT("an actor row lacks its typed properties list"));
					continue;
				}
				for (const TSharedPtr<FJsonValue>& PropertyValue : *Properties)
				{
					FJsonObjectPtr Property;
					FString Reference;
					if (!GetObjectValue(PropertyValue, Property))
					{
						Issues.Add(TEXT("an actor serialized property is not a typed object"));
						continue;
					}
					if (Property->TryGetStringField(TEXT("object_reference"), Reference) && !Reference.IsEmpty())
					{
						TArray<FString> Unresolved;
						if (!CheckExternalReference(Reference, SourceObjectPaths, Unresolved))
							Issues.Add(FString::Printf(TEXT("serialized actor reference '%s' is unresolved"), *Reference));
					}
				}
			}

			for (const TSharedPtr<FJsonValue>& Value : Components)
			{
				FJsonObjectPtr Row;
				if (!GetObjectValue(Value, Row)) continue;
				const FJsonValueArray* Properties = nullptr;
				if (!GetArrayField(Row, TEXT("properties"), Properties))
				{
					Issues.Add(TEXT("a component row lacks its typed properties list"));
					continue;
				}
				for (const TSharedPtr<FJsonValue>& PropertyValue : *Properties)
				{
					FJsonObjectPtr Property;
					FString Reference;
					if (!GetObjectValue(PropertyValue, Property))
					{
						Issues.Add(TEXT("a component serialized property is not a typed object"));
						continue;
					}
					if (Property->TryGetStringField(TEXT("object_reference"), Reference) && !Reference.IsEmpty())
					{
						TArray<FString> Unresolved;
						if (!CheckExternalReference(Reference, SourceObjectPaths, Unresolved))
							Issues.Add(FString::Printf(TEXT("serialized component reference '%s' is unresolved"), *Reference));
					}
				}
			}

			for (const TSharedPtr<FJsonValue>& Value : OwnedObjects)
			{
				FJsonObjectPtr Row;
				if (!GetObjectValue(Value, Row)) continue;
				const FJsonValueArray* Properties = nullptr;
				if (!GetArrayField(Row, TEXT("properties"), Properties))
				{
					Issues.Add(TEXT("an owned-object row lacks its typed properties list"));
					continue;
				}
				for (const TSharedPtr<FJsonValue>& PropertyValue : *Properties)
				{
					FJsonObjectPtr Property;
					FString Reference;
					if (!GetObjectValue(PropertyValue, Property))
					{
						Issues.Add(TEXT("an owned-object serialized property is not a typed object"));
						continue;
					}
					if (Property->TryGetStringField(TEXT("object_reference"), Reference) && !Reference.IsEmpty())
					{
						TArray<FString> Unresolved;
						if (!CheckExternalReference(Reference, SourceObjectPaths, Unresolved))
							Issues.Add(FString::Printf(TEXT("serialized owned-object reference '%s' is unresolved"), *Reference));
					}
				}
			}

			if (Issues.Num() > 0)
			{
				OutError = FString::Printf(TEXT("PreLoad source scene preflight found %d unresolved or unsupported mapping(s): %s"),
					Issues.Num(), *FString::Join(Issues, TEXT(" | ")));
				return false;
			}
			return true;
		}

		AActor* FindActorByName(ULevel* Level, const FName& Name)
		{
			if (!Level) return nullptr;
			for (AActor* Actor : Level->Actors)
			{
				if (Actor && !Actor->IsActorBeingDestroyed() && Actor->GetFName() == Name) return Actor;
			}
			return nullptr;
		}

		UActorComponent* FindComponentByName(AActor* Actor, const FName& Name)
		{
			if (!Actor) return nullptr;
			TArray<UActorComponent*> Components;
			Actor->GetComponents(Components);
			for (UActorComponent* Component : Components)
			{
				if (Component && Component->GetFName() == Name) return Component;
			}
			return nullptr;
		}

		FString GetValueType(const FJsonObjectPtr& PropertyRow)
		{
			FString ValueType;
			GetRequiredString(PropertyRow, TEXT("type"), ValueType);
			return ValueType;
		}

		bool ReadEnumValue(const FJsonObjectPtr& ValueObject, FString& OutEnumValue)
		{
			return ValueObject.IsValid() && ValueObject->TryGetStringField(TEXT("EnumValue"), OutEnumValue) && !OutEnumValue.IsEmpty();
		}

		bool ApplyEnumValue(FProperty* Property, UObject* Target, const FString& EnumValue, FString& OutError)
		{
			FString MemberName = EnumValue;
			int32 Separator = INDEX_NONE;
			if (MemberName.FindLastChar(TEXT(':'), Separator) && Separator + 1 < MemberName.Len())
			{
				MemberName = MemberName.Mid(Separator + 1);
			}

			UEnum* Enum = nullptr;
			if (FByteProperty* ByteProperty = CastField<FByteProperty>(Property)) Enum = ByteProperty->Enum;
			if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property)) Enum = EnumProperty->GetEnum();
			if (!Enum)
			{
				OutError = FString::Printf(TEXT("Serialized enum value '%s' targets a property without its exact reflected enum."), *EnumValue);
				return false;
			}
			int64 NumericValue = Enum->GetValueByNameString(EnumValue);
			if (NumericValue == INDEX_NONE) NumericValue = Enum->GetValueByNameString(MemberName);
			if (NumericValue == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("Serialized enum value '%s' is absent from enum '%s'."), *EnumValue, *Enum->GetPathName());
				return false;
			}
			if (FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
			{
				ByteProperty->SetPropertyValue_InContainer(Target, static_cast<uint8>(NumericValue));
				return true;
			}
			if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
			{
				FNumericProperty* Underlying = EnumProperty->GetUnderlyingProperty();
				Underlying->SetIntPropertyValue(EnumProperty->ContainerPtrToValuePtr<void>(Target), NumericValue);
				return true;
			}
			OutError = FString::Printf(TEXT("Serialized enum property '%s' has an unsupported reflected storage type."), *Property->GetName());
			return false;
		}

		bool ApplyPropertyRow(UObject* Target, const FJsonObjectPtr& PropertyRow,
			const TMap<FString, UObject*>& SourceObjects, FString& OutError)
		{
			FString Name;
			if (!Target || !GetRequiredString(PropertyRow, TEXT("name"), Name))
			{
				OutError = TEXT("A serialized source property lacks its exact name or target object.");
				return false;
			}
			if (Name == TEXT("CreationMethod"))
			{
				UActorComponent* Component = Cast<UActorComponent>(Target);
				if (Component && Component->CreationMethod == EComponentCreationMethod::Instance) return true;
				OutError = FString::Printf(TEXT("Component '%s' did not retain source CreationMethod::Instance."), *Target->GetPathName());
				return false;
			}
			if (Name == TEXT("InstanceComponents"))
			{
				return true;
			}

			FProperty* Property = FindFProperty<FProperty>(Target->GetClass(), FName(*Name));
			if (!Property)
			{
				OutError = FString::Printf(TEXT("Source property '%s' is absent from exact native/generated class '%s'."), *Name, *Target->GetClass()->GetPathName());
				return false;
			}
			const FString ValueType = GetValueType(PropertyRow);
			const TSharedPtr<FJsonValue> Value = PropertyRow->TryGetField(TEXT("value"));
			if (!Value.IsValid())
			{
				OutError = FString::Printf(TEXT("Source property '%s.%s' has no serialized value."), *Target->GetPathName(), *Name);
				return false;
			}
			Target->Modify();

			if (ValueType == TEXT("ObjectPropertyData"))
			{
				FString ObjectPath;
				if (!PropertyRow->TryGetStringField(TEXT("object_reference"), ObjectPath) || ObjectPath.IsEmpty())
				{
					OutError = FString::Printf(TEXT("Source object property '%s.%s' has no exact object reference."), *Target->GetPathName(), *Name);
					return false;
				}
				UObject* ReferencedObject = SourceObjects.FindRef(ObjectPath);
				if (!ReferencedObject) ReferencedObject = LoadExactObject(ObjectPath);
				FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
				if (!ReferencedObject || !ObjectProperty)
				{
					OutError = FString::Printf(TEXT("Source object property '%s.%s' could not resolve '%s' with a compatible reflected property."), *Target->GetPathName(), *Name, *ObjectPath);
					return false;
				}
				if (FClassProperty* ClassProperty = CastField<FClassProperty>(Property))
				{
					UClass* ReferencedClass = Cast<UClass>(ReferencedObject);
					if (!ReferencedClass || (ClassProperty->MetaClass && !ReferencedClass->IsChildOf(ClassProperty->MetaClass)))
					{
						OutError = FString::Printf(TEXT("Source class property '%s.%s' rejects exact class '%s'."), *Target->GetPathName(), *Name, *ObjectPath);
						return false;
					}
				}
				else if (ObjectProperty->PropertyClass && !ReferencedObject->IsA(ObjectProperty->PropertyClass))
				{
					OutError = FString::Printf(TEXT("Source object property '%s.%s' rejects exact object '%s'."), *Target->GetPathName(), *Name, *ObjectPath);
					return false;
				}
				ObjectProperty->SetObjectPropertyValue_InContainer(Target, ReferencedObject);
				return true;
			}

			if (ValueType == TEXT("FloatPropertyData"))
			{
				double Number = 0.0;
				FNumericProperty* NumericProperty = CastField<FNumericProperty>(Property);
				if (Value->Type != EJson::Number || !NumericProperty || !NumericProperty->IsFloatingPoint() ||
					!Value->TryGetNumber(Number))
				{
					OutError = FString::Printf(TEXT("Source float property '%s.%s' has an incompatible value or reflected type."), *Target->GetPathName(), *Name);
					return false;
				}
				NumericProperty->SetFloatingPointPropertyValue(Property->ContainerPtrToValuePtr<void>(Target), Number);
				return true;
			}

			if (ValueType == TEXT("BoolPropertyData"))
			{
				bool bValue = false;
				FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property);
				if (!BoolProperty || !Value->TryGetBool(bValue))
				{
					OutError = FString::Printf(TEXT("Source bool property '%s.%s' has an incompatible value or reflected type."), *Target->GetPathName(), *Name);
					return false;
				}
				BoolProperty->SetPropertyValue_InContainer(Target, bValue);
				return true;
			}

			if (ValueType == TEXT("BytePropertyData") || ValueType == TEXT("EnumPropertyData"))
			{
				FJsonObjectPtr EnumValueObject;
				FString EnumValue;
				if (!GetObjectValue(Value, EnumValueObject) || !ReadEnumValue(EnumValueObject, EnumValue) ||
					!ApplyEnumValue(Property, Target, EnumValue, OutError))
				{
					if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Source enum property '%s.%s' is malformed."), *Target->GetPathName(), *Name);
					return false;
				}
				return true;
			}

			if (ValueType == TEXT("StructPropertyData"))
			{
				FJsonObjectPtr OuterValue;
				FJsonObjectPtr StructValue;
				if (!GetObjectValue(Value, OuterValue) || !GetObjectField(OuterValue, *Name, StructValue))
				{
					OutError = FString::Printf(TEXT("Source struct property '%s.%s' lacks its exact nested serialized value."), *Target->GetPathName(), *Name);
					return false;
				}
				if (Name == TEXT("RelativeLocation"))
				{
					USceneComponent* SceneComponent = Cast<USceneComponent>(Target);
					FStructProperty* StructProperty = CastField<FStructProperty>(Property);
					double X = 0.0;
					double Y = 0.0;
					double Z = 0.0;
					if (!SceneComponent || !StructProperty || StructProperty->Struct != TBaseStructure<FVector>::Get() ||
						!StructValue->TryGetNumberField(TEXT("X"), X) ||
						!StructValue->TryGetNumberField(TEXT("Y"), Y) ||
						!StructValue->TryGetNumberField(TEXT("Z"), Z))
					{
						OutError = FString::Printf(TEXT("Source RelativeLocation '%s.%s' lacks an exact FVector representation."), *Target->GetPathName(), *Name);
						return false;
					}
					SceneComponent->SetRelativeLocation(FVector(X, Y, Z));
					return true;
				}
				if (Name == TEXT("NavigationSystemClass"))
				{
					FJsonObjectPtr AssetPath;
					FString ClassPath;
					FStructProperty* StructProperty = CastField<FStructProperty>(Property);
					if (!StructProperty || StructProperty->Struct != TBaseStructure<FSoftClassPath>::Get() ||
						!GetObjectField(StructValue, TEXT("AssetPath"), AssetPath) ||
						!GetRequiredString(AssetPath, TEXT("AssetName"), ClassPath) || !LoadExactClass(ClassPath))
					{
						OutError = FString::Printf(TEXT("Source NavigationSystemClass '%s.%s' could not resolve its exact SoftClassPath."), *Target->GetPathName(), *Name);
						return false;
					}
					FSoftClassPath* SoftClassPath = StructProperty->ContainerPtrToValuePtr<FSoftClassPath>(Target);
					*SoftClassPath = FSoftClassPath(*ClassPath);
					return true;
				}
				OutError = FString::Printf(TEXT("Source struct property '%s.%s' has no exact importer."), *Target->GetPathName(), *Name);
				return false;
			}

			if (ValueType == TEXT("ArrayPropertyData"))
			{
				if (Name == TEXT("InstanceComponents")) return true;
				FJsonObjectPtr ArrayValues;
				FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
				FObjectPropertyBase* InnerObject = ArrayProperty ? CastField<FObjectPropertyBase>(ArrayProperty->Inner) : nullptr;
				if (!ArrayProperty || !InnerObject || !GetObjectValue(Value, ArrayValues))
				{
					OutError = FString::Printf(TEXT("Source array property '%s.%s' is not the recognized object-array form."), *Target->GetPathName(), *Name);
					return false;
				}
				FScriptArrayHelper ArrayHelper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Target));
				ArrayHelper.EmptyValues();
				for (int32 Index = 0; Index < ArrayValues->Values.Num(); ++Index)
				{
					double NullValue = -1.0;
					if (!ArrayValues->TryGetNumberField(FString::FromInt(Index), NullValue) || NullValue != 0.0)
					{
						OutError = FString::Printf(TEXT("Source array property '%s.%s' contains an unhandled non-null object value."), *Target->GetPathName(), *Name);
						return false;
					}
					const int32 NewIndex = ArrayHelper.AddValue();
					InnerObject->SetObjectPropertyValue(ArrayHelper.GetRawPtr(NewIndex), nullptr);
				}
				return true;
			}

			OutError = FString::Printf(TEXT("Serialized source property '%s.%s' has unsupported data kind '%s'."), *Target->GetPathName(), *Name, *ValueType);
			return false;
		}

		bool ApplyPropertyRows(UObject* Target, const FJsonObjectPtr& Row,
			const TMap<FString, UObject*>& SourceObjects, FString& OutError)
		{
			const FJsonValueArray* Properties = nullptr;
			if (!GetArrayField(Row, TEXT("properties"), Properties))
			{
				OutError = FString::Printf(TEXT("Source row for '%s' lacks typed properties."), Target ? *Target->GetPathName() : TEXT("<null>"));
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Value : *Properties)
			{
				FJsonObjectPtr Property;
				if (!GetObjectValue(Value, Property) || !ApplyPropertyRow(Target, Property, SourceObjects, OutError)) return false;
			}
			return true;
		}

		bool HasSourceInstanceComponent(AActor* Actor, UActorComponent* Component)
		{
			if (!Actor || !Component) return false;
			return Actor->GetInstanceComponents().Contains(Component);
		}

		bool ApplySourceInstanceComponents(AActor* Actor, const FJsonObjectPtr& ActorRow,
			const TMap<int32, UObject*>& ObjectsByExport, FString& OutError)
		{
			const TSharedPtr<FJsonValue> Serialized = ActorRow->TryGetField(TEXT("serialized_properties"));
			FJsonObjectPtr Properties;
			if (!GetObjectValue(Serialized, Properties)) return true;
			FJsonObjectPtr InstanceArray;
			if (!GetObjectField(Properties, TEXT("InstanceComponents"), InstanceArray)) return true;
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : InstanceArray->Values)
			{
				if (!Pair.Value.IsValid() || Pair.Value->Type != EJson::Number)
				{
					OutError = FString::Printf(TEXT("Actor '%s' has an invalid serialized InstanceComponents entry."), *Actor->GetPathName());
					return false;
				}
				const int32 ExportIndex = static_cast<int32>(Pair.Value->AsNumber());
				UActorComponent* Component = Cast<UActorComponent>(ObjectsByExport.FindRef(ExportIndex));
				if (!Component || Component->GetOwner() != Actor)
				{
					OutError = FString::Printf(TEXT("Actor '%s' cannot resolve source InstanceComponents export %d."), *Actor->GetPathName(), ExportIndex);
					return false;
				}
				Actor->AddInstanceComponent(Component);
			}
			return true;
		}

		bool CreateOrResolveSpawnableActor(UWorld* World, ULevel* Level, const FJsonObjectPtr& ActorRow,
			AActor*& OutActor, FString& OutError)
		{
			FString Name;
			FString ClassPath;
			if (!GetRequiredString(ActorRow, TEXT("name"), Name) || !GetRequiredString(ActorRow, TEXT("class"), ClassPath))
			{
				OutError = TEXT("A source actor lacks its exact name/class." );
				return false;
			}
			UClass* ActorClass = LoadExactClass(ClassPath);
			if (!ActorClass || !ActorClass->IsChildOf(AActor::StaticClass()))
			{
				OutError = FString::Printf(TEXT("Source actor class '%s' is unavailable or is not an AActor."), *ClassPath);
				return false;
			}
			OutActor = FindActorByName(Level, FName(*Name));
			if (OutActor)
			{
				if (OutActor->GetClass() != ActorClass)
				{
					OutError = FString::Printf(TEXT("Existing level actor '%s' has class '%s', expected exact source class '%s'."),
						*Name, *OutActor->GetClass()->GetPathName(), *ClassPath);
					return false;
				}
				return true;
			}

			const AActor* CDO = Cast<AActor>(ActorClass->GetDefaultObject());
			if (!World || !Level || !CDO)
			{
				OutError = FString::Printf(TEXT("Source actor '%s' cannot inherit its exact class CDO transform."), *Name);
				return false;
			}
			FActorSpawnParameters SpawnParameters;
			SpawnParameters.Name = FName(*Name);
			SpawnParameters.OverrideLevel = Level;
			SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			SpawnParameters.ObjectFlags |= RF_Transactional;
			OutActor = World->SpawnActor(ActorClass, &CDO->GetActorTransform(), SpawnParameters);
			if (!OutActor || OutActor->GetFName() != FName(*Name) || OutActor->GetClass() != ActorClass)
			{
				OutError = FString::Printf(TEXT("UE could not create source actor '%s' with exact class '%s'."), *Name, *ClassPath);
				return false;
			}
			return true;
		}

		bool CreateOrResolveComponent(AActor* Owner, const FJsonObjectPtr& ComponentRow,
			UActorComponent*& OutComponent, FString& OutError)
		{
			FString Name;
			FString ClassPath;
			FString TemplatePath;
			if (!Owner || !GetRequiredString(ComponentRow, TEXT("name"), Name) ||
				!GetRequiredString(ComponentRow, TEXT("class"), ClassPath) ||
				!GetRequiredString(ComponentRow, TEXT("template"), TemplatePath))
			{
				OutError = TEXT("A source component lacks its exact owner/name/class/template." );
				return false;
			}
			UActorComponent* Template = Cast<UActorComponent>(ResolveSourceDefaultSubobjectTemplate(
				Owner->GetClass(), Owner->GetClass()->GetPathName(), Name, ClassPath, TemplatePath));
			UClass* ComponentClass = LoadExactClass(ClassPath);
			if (!Template || !ComponentClass || Template->GetClass() != ComponentClass)
			{
				OutError = FString::Printf(TEXT("Source component '%s' has no exact native template '%s'."), *Name, *TemplatePath);
				return false;
			}
			OutComponent = FindComponentByName(Owner, FName(*Name));
			if (OutComponent)
			{
				if (OutComponent->GetClass() != ComponentClass || OutComponent->GetArchetype() != Template)
				{
					OutError = FString::Printf(TEXT("Existing component '%s.%s' does not inherit its exact source template '%s'."),
						*Owner->GetName(), *Name, *TemplatePath);
					return false;
				}
				return true;
			}
			USceneComponent* SceneTemplate = Cast<USceneComponent>(Template);
			USceneComponent* SceneComponent = SceneTemplate
				? NewObject<USceneComponent>(Owner, ComponentClass, FName(*Name), RF_Transactional, SceneTemplate)
				: nullptr;
			if (!SceneComponent)
			{
				OutError = FString::Printf(TEXT("Source component '%s' is not a native constructor component and has no supported scene-component template."), *Name);
				return false;
			}
			Owner->AddInstanceComponent(SceneComponent);
			if (!Owner->SetRootComponent(SceneComponent))
			{
				OutError = FString::Printf(TEXT("Could not set exact source instance component '%s' as actor '%s' root."), *Name, *Owner->GetName());
				return false;
			}
			SceneComponent->RegisterComponent();
			OutComponent = SceneComponent;
			return true;
		}

		bool CreateOrResolveOwnedObject(const FJsonObjectPtr& ObjectRow, const TMap<int32, AActor*>& ActorsByExport,
			TMap<FString, UObject*>& SourceObjects, FString& OutError)
		{
			bool bIsComponent = false;
			ObjectRow->TryGetBoolField(TEXT("is_component"), bIsComponent);
			if (bIsComponent) return true;
			int32 OwnerExportIndex = 0;
			FString Name;
			FString ClassPath;
			FString TemplatePath;
			FString ObjectPath;
			if (!GetIntField(ObjectRow, TEXT("owner_export_index"), OwnerExportIndex) ||
				!GetRequiredString(ObjectRow, TEXT("name"), Name) ||
				!GetRequiredString(ObjectRow, TEXT("class"), ClassPath) ||
				!GetRequiredString(ObjectRow, TEXT("template"), TemplatePath) ||
				!GetSourceObjectPath(ObjectRow, ObjectPath))
			{
				OutError = TEXT("A source owned object lacks exact identity fields." );
				return false;
			}
			AActor* const* OwnerPtr = ActorsByExport.Find(OwnerExportIndex);
			AWorldSettings* WorldSettings = OwnerPtr ? Cast<AWorldSettings>(*OwnerPtr) : nullptr;
			UObject* Template = LoadExactObject(TemplatePath);
			UClass* ObjectClass = LoadExactClass(ClassPath);
			if (!WorldSettings || !Template || !ObjectClass || Template->GetClass() != ObjectClass ||
				ClassPath != TEXT("/Script/NavigationSystem.NavigationSystemModuleConfig"))
			{
				OutError = FString::Printf(TEXT("Source owned object '%s' has no exact supported WorldSettings template/class mapping."), *Name);
				return false;
			}

			FObjectPropertyBase* ConfigProperty = CastField<FObjectPropertyBase>(
				FindFProperty<FProperty>(WorldSettings->GetClass(), FName(TEXT("NavigationSystemConfig"))));
			if (!ConfigProperty)
			{
				OutError = TEXT("WorldSettings has no reflected NavigationSystemConfig property." );
				return false;
			}
			UObject* ExistingConfig = ConfigProperty->GetObjectPropertyValue_InContainer(WorldSettings);
			if (ExistingConfig && ExistingConfig->GetFName() == FName(*Name))
			{
				if (ExistingConfig->GetClass() != ObjectClass || ExistingConfig->GetArchetype() != Template)
				{
					OutError = FString::Printf(TEXT("Existing WorldSettings owned object '%s' does not match the exact source class and archetype."), *Name);
					return false;
				}
				SourceObjects.Add(ObjectPath, ExistingConfig);
				return true;
			}
			UObject* NameCollision = FindObject<UObject>(WorldSettings, *Name);
			if (NameCollision && NameCollision != ExistingConfig)
			{
				OutError = FString::Printf(TEXT("WorldSettings already has a different subobject named '%s'."), *Name);
				return false;
			}
			UObject* Config = NewObject<UObject>(WorldSettings, ObjectClass, FName(*Name), RF_Transactional, Template);
			if (!Config)
			{
				OutError = FString::Printf(TEXT("Could not create source-owned object '%s' with exact class '%s'."), *Name, *ClassPath);
				return false;
			}
			ConfigProperty->SetObjectPropertyValue_InContainer(WorldSettings, Config);
			SourceObjects.Add(ObjectPath, Config);
			return true;
		}

		bool VerifyActorInstanceComponents(AActor* Actor, const FJsonObjectPtr& ActorRow,
			const TMap<int32, UObject*>& ObjectsByExport, FString& OutError)
		{
			const TSharedPtr<FJsonValue> Serialized = ActorRow->TryGetField(TEXT("serialized_properties"));
			FJsonObjectPtr Properties;
			if (!GetObjectValue(Serialized, Properties)) return true;
			FJsonObjectPtr InstanceArray;
			if (!GetObjectField(Properties, TEXT("InstanceComponents"), InstanceArray)) return true;
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : InstanceArray->Values)
			{
				if (!Pair.Value.IsValid() || Pair.Value->Type != EJson::Number)
				{
					OutError = FString::Printf(TEXT("Actor '%s' has malformed source InstanceComponents data."), *Actor->GetPathName());
					return false;
				}
				const int32 ExportIndex = static_cast<int32>(Pair.Value->AsNumber());
				UActorComponent* Component = Cast<UActorComponent>(ObjectsByExport.FindRef(ExportIndex));
				if (!Component || Component->GetOwner() != Actor || !HasSourceInstanceComponent(Actor, Component))
				{
					OutError = FString::Printf(TEXT("Actor '%s' is missing source instance component export %d."), *Actor->GetPathName(), ExportIndex);
					return false;
				}
			}
			return true;
		}
	}

	UWorld* CreateOrLoadPreLoadWorld(UBlueprint*& OutLevelScript, FString& OutError)
	{
		OutLevelScript = nullptr;
		OutError.Reset();

		if (!GEditor || !GEngine)
		{
			SetError(OutError, TEXT("PreLoad world creation requires an initialized UE editor."));
			return nullptr;
		}

		FString ExistingFilename;
		const bool bPackageExistsOnDisk = FPackageName::DoesPackageExist(PreLoadPackageName, nullptr, &ExistingFilename);
		UPackage* Package = FindPackage(nullptr, PreLoadPackageName);
		if (!Package && bPackageExistsOnDisk)
		{
			const FName PackageFName(PreLoadPackageName);
			UWorld::WorldTypePreLoadMap.FindOrAdd(PackageFName) = EWorldType::Editor;
			Package = LoadPackage(nullptr, PreLoadPackageName, LOAD_None);
			UWorld::WorldTypePreLoadMap.Remove(PackageFName);
			if (!Package)
			{
				SetError(OutError, FString::Printf(TEXT("Could not load existing map package %s from %s."), PreLoadPackageName, *ExistingFilename));
				return nullptr;
			}
		}

		UWorld* World = Package ? UWorld::FindWorldInPackage(Package) : nullptr;
		if (Package && !World)
		{
			SetError(OutError, FString::Printf(TEXT("Package %s is loaded but contains no UWorld."), PreLoadPackageName));
			return nullptr;
		}
		if (!Package)
		{
			Package = CreatePackage(PreLoadPackageName);
			if (!Package)
			{
				SetError(OutError, FString::Printf(TEXT("Could not create package %s."), PreLoadPackageName));
				return nullptr;
			}
			UWorldFactory* WorldFactory = NewObject<UWorldFactory>();
			WorldFactory->WorldType = EWorldType::Editor;
			WorldFactory->bInformEngineOfWorld = false;
			WorldFactory->FeatureLevel = GEditor->GetDefaultWorldFeatureLevel();
			World = Cast<UWorld>(WorldFactory->FactoryCreateNew(UWorld::StaticClass(), Package, FName(PreLoadAssetName),
				RF_Public | RF_Standalone, nullptr, GWarn));
			if (!World)
			{
				SetError(OutError, FString::Printf(TEXT("UE 4.27 UWorldFactory could not create %s."), PreLoadPackageName));
				return nullptr;
			}
		}

		const FString ActualPackageName = World->GetOutermost()->GetName();
		if (ActualPackageName != PreLoadPackageName || World->GetName() != PreLoadAssetName)
		{
			SetError(OutError, FString::Printf(TEXT("Resolved world identity is %s.%s; expected %s.%s."),
				*ActualPackageName, *World->GetName(), PreLoadPackageName, PreLoadAssetName));
			return nullptr;
		}
		World->WorldType = EWorldType::Editor;
		if (!World->IsRooted()) World->AddToRoot();

		ULevel* Level = World->PersistentLevel;
		if (!Level)
		{
			SetError(OutError, TEXT("The resolved PreLoad world has no persistent level."));
			return nullptr;
		}
		ULevelScriptBlueprint* LevelScript = Level->GetLevelScriptBlueprint();
		if (!LevelScript || LevelScript->GetOutermost()->GetName() != PreLoadPackageName ||
			LevelScript->GetName() != PreLoadAssetName)
		{
			SetError(OutError, TEXT("UE could not create or resolve PreLoad's map-owned LevelScript Blueprint."));
			return nullptr;
		}
		OutLevelScript = LevelScript;
		return World;
	}

	bool ValidatePreLoadActorReport(const FString& ActorReportPath, FString& OutError)
	{
		OutError.Reset();
		FJsonObjectPtr Report;
		const FJsonValueArray* Actors = nullptr;
		const FJsonValueArray* Components = nullptr;
		const FJsonValueArray* OwnedObjects = nullptr;
		return LoadActorReport(ActorReportPath, Report, Actors, Components, OwnedObjects, OutError) &&
			ValidateReportStructure(*Actors, *Components, *OwnedObjects, OutError);
	}

	bool ImportPreLoadActorScene(UWorld* World, const FString& ActorReportPath, FString& OutError)
	{
		OutError.Reset();
		if (!World || !World->PersistentLevel)
		{
			SetError(OutError, TEXT("Cannot import the PreLoad source scene into a null world or persistent level."));
			return false;
		}
		FJsonObjectPtr Report;
		const FJsonValueArray* Actors = nullptr;
		const FJsonValueArray* Components = nullptr;
		const FJsonValueArray* OwnedObjects = nullptr;
		if (!LoadActorReport(ActorReportPath, Report, Actors, Components, OwnedObjects, OutError) ||
			!ValidateReportStructure(*Actors, *Components, *OwnedObjects, OutError)) return false;

		ULevel* Level = World->PersistentLevel;
		ULevelScriptBlueprint* LevelScript = Level->GetLevelScriptBlueprint(true);
		if (!LevelScript || !LevelScript->GeneratedClass)
		{
			SetError(OutError, TEXT("PreLoad LevelScript Blueprint has no compiled generated class."));
			return false;
		}
		if (!Level->GetLevelScriptActor() || Level->GetLevelScriptActor()->GetClass() != LevelScript->GeneratedClass)
            Level->OnLevelScriptBlueprintChanged(LevelScript);
		ALevelScriptActor* LevelScriptActor = Level->GetLevelScriptActor();
		if (!LevelScriptActor || LevelScriptActor->GetClass() != LevelScript->GeneratedClass)
		{
			SetError(OutError, TEXT("WorldFactory/LevelScript did not produce the expected level script actor."));
			return false;
		}
		if (LevelScriptActor->GetFName() != FName(TEXT("preLoad_C_1")))
		{
			UE_LOG(LogTemp, Warning, TEXT("LevelScriptActor name is %s (expected preLoad_C_1)."), *LevelScriptActor->GetName());
		}
		AWorldSettings* WorldSettings = World->GetWorldSettings();
		if (!WorldSettings || WorldSettings->GetClass()->GetPathName() != WorldSettingsClassPath ||
			WorldSettings->GetFName() != FName(TEXT("WorldSettings")))
		{
			SetError(OutError, TEXT("WorldFactory did not produce the exact source WorldSettings actor."));
			return false;
		}

		TMap<int32, AActor*> ActorsByExport;
		TMap<FString, UObject*> SourceObjects;
		for (const TSharedPtr<FJsonValue>& Value : *Actors)
		{
			FJsonObjectPtr ActorRow;
			FString Name;
			FString ClassPath;
			FString ObjectPath;
			int32 ExportIndex = 0;
			if (!GetObjectValue(Value, ActorRow) || !GetRequiredString(ActorRow, TEXT("name"), Name) ||
				!GetRequiredString(ActorRow, TEXT("class"), ClassPath) ||
				!GetSourceObjectPath(ActorRow, ObjectPath) || !GetIntField(ActorRow, TEXT("export_index"), ExportIndex))
			{
				SetError(OutError, TEXT("A source actor row became malformed after preflight."));
				return false;
			}
			AActor* Actor = nullptr;
			if (ClassPath == WorldSettingsClassPath)
			{
				Actor = WorldSettings;
			}
			else if (ClassPath == LevelScriptClassName)
            {
                Actor = LevelScriptActor;
                if (Actor->GetFName() != FName(*Name))
                {
                    UObject* Collision = FindObjectFast<UObject>(Level, FName(*Name));
                    // RegenerateLevelScriptActor marks the previous actor pending-kill,
                    // but its name stays reserved until GC. Preserve all live actors.
                    if (Collision && Collision->IsA<ALevelScriptActor>() && Collision->IsPendingKill())
                    {
                        const FName PreviousName = MakeUniqueObjectName(Level, Collision->GetClass(), TEXT("PreviousLevelScriptActor"));
                        if (Collision->Rename(*PreviousName.ToString(), Level, REN_DontCreateRedirectors | REN_NonTransactional))
                            Collision = nullptr;
                    }
                    if (Collision || !Actor->Rename(*Name, Level, REN_DontCreateRedirectors | REN_NonTransactional))
                    {
                        SetError(OutError, FString::Printf(TEXT("Cannot preserve source LevelScriptActor name '%s'."), *Name));
                        return false;
                    }
                }
            }
			else if (!CreateOrResolveSpawnableActor(World, Level, ActorRow, Actor, OutError))
			{
				return false;
			}
			if (!Actor || Actor->GetFName() != FName(*Name))
			{
				SetError(OutError, FString::Printf(TEXT("Source actor '%s' did not resolve to the exact level actor name."), *Name));
				return false;
			}
			ActorsByExport.Add(ExportIndex, Actor);
			SourceObjects.Add(ObjectPath, Actor);
		}

		TMap<int32, UObject*> ObjectsByExport;
		for (const TSharedPtr<FJsonValue>& Value : *Components)
		{
			FJsonObjectPtr ComponentRow;
			int32 OwnerExportIndex = 0;
			int32 ExportIndex = 0;
			FString ObjectPath;
			if (!GetObjectValue(Value, ComponentRow) || !GetIntField(ComponentRow, TEXT("owner_export_index"), OwnerExportIndex) ||
				!GetIntField(ComponentRow, TEXT("export_index"), ExportIndex) ||
				!GetSourceObjectPath(ComponentRow, ObjectPath))
			{
				SetError(OutError, TEXT("A source component row became malformed after preflight."));
				return false;
			}
			AActor* const* Owner = ActorsByExport.Find(OwnerExportIndex);
			UActorComponent* Component = nullptr;
			if (!Owner || !CreateOrResolveComponent(*Owner, ComponentRow, Component, OutError)) return false;
			ObjectsByExport.Add(ExportIndex, Component);
			SourceObjects.Add(ObjectPath, Component);
		}

		for (const TSharedPtr<FJsonValue>& Value : *OwnedObjects)
		{
			FJsonObjectPtr ObjectRow;
			int32 ExportIndex = 0;
			FString ObjectPath;
			bool bIsComponent = false;
			if (!GetObjectValue(Value, ObjectRow) || !GetIntField(ObjectRow, TEXT("export_index"), ExportIndex) ||
				!GetSourceObjectPath(ObjectRow, ObjectPath))
			{
				SetError(OutError, TEXT("A source owned-object row became malformed after preflight."));
				return false;
			}
			ObjectRow->TryGetBoolField(TEXT("is_component"), bIsComponent);
			if (bIsComponent)
			{
				UObject* const* Existing = SourceObjects.Find(ObjectPath);
				if (!Existing)
				{
					SetError(OutError, FString::Printf(TEXT("Owned component '%s' has no exact component import row."), *ObjectPath));
					return false;
				}
				ObjectsByExport.Add(ExportIndex, *Existing);
				continue;
			}
			if (!CreateOrResolveOwnedObject(ObjectRow, ActorsByExport, SourceObjects, OutError)) return false;
			UObject* const* ImportedObject = SourceObjects.Find(ObjectPath);
			if (!ImportedObject || !*ImportedObject)
			{
				SetError(OutError, FString::Printf(TEXT("Owned object '%s' was not materialized."), *ObjectPath));
				return false;
			}
			ObjectsByExport.Add(ExportIndex, *ImportedObject);
		}

		for (const TSharedPtr<FJsonValue>& Value : *Components)
		{
			FJsonObjectPtr Row;
			FString ObjectPath;
			if (!GetObjectValue(Value, Row) || !GetSourceObjectPath(Row, ObjectPath))
			{
				SetError(OutError, TEXT("A component row became malformed before applying its serialized properties."));
				return false;
			}
			UObject* const* Target = SourceObjects.Find(ObjectPath);
			if (!Target || !ApplyPropertyRows(*Target, Row, SourceObjects, OutError)) return false;
		}
		for (const TSharedPtr<FJsonValue>& Value : *OwnedObjects)
		{
			FJsonObjectPtr Row;
			FString ObjectPath;
			bool bIsComponent = false;
			if (!GetObjectValue(Value, Row) || !GetSourceObjectPath(Row, ObjectPath))
			{
				SetError(OutError, TEXT("An owned-object row became malformed before applying its serialized properties."));
				return false;
			}
			Row->TryGetBoolField(TEXT("is_component"), bIsComponent);
			if (bIsComponent) continue;
			UObject* const* Target = SourceObjects.Find(ObjectPath);
			if (!Target || !ApplyPropertyRows(*Target, Row, SourceObjects, OutError)) return false;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Actors)
		{
			FJsonObjectPtr Row;
			int32 ExportIndex = 0;
			FString ObjectPath;
			if (!GetObjectValue(Value, Row) || !GetIntField(Row, TEXT("export_index"), ExportIndex) ||
				!GetSourceObjectPath(Row, ObjectPath))
			{
				SetError(OutError, TEXT("An actor row became malformed before applying its serialized properties."));
				return false;
			}
			AActor* const* Actor = ActorsByExport.Find(ExportIndex);
			if (!Actor || !ApplyPropertyRows(*Actor, Row, SourceObjects, OutError) ||
				!ApplySourceInstanceComponents(*Actor, Row, ObjectsByExport, OutError)) return false;
		}

		World->MarkPackageDirty();
		return VerifyPreLoadActorScene(World, ActorReportPath, OutError);
	}

	bool VerifyPreLoadActorScene(UWorld* World, const FString& ActorReportPath, FString& OutError)
	{
		OutError.Reset();
		if (!World || !World->PersistentLevel)
		{
			SetError(OutError, TEXT("Cannot verify PreLoad scene from a null world or persistent level."));
			return false;
		}
		FJsonObjectPtr Report;
		const FJsonValueArray* Actors = nullptr;
		const FJsonValueArray* Components = nullptr;
		const FJsonValueArray* OwnedObjects = nullptr;
		if (!LoadActorReport(ActorReportPath, Report, Actors, Components, OwnedObjects, OutError) ||
			!ValidateReportStructure(*Actors, *Components, *OwnedObjects, OutError)) return false;

		ULevel* Level = World->PersistentLevel;
		ULevelScriptBlueprint* LevelScript = Level->GetLevelScriptBlueprint(true);
		ALevelScriptActor* LevelScriptActor = Level->GetLevelScriptActor();
		if (!LevelScript || !LevelScript->GeneratedClass || !LevelScriptActor ||
			LevelScriptActor->GetClass() != LevelScript->GeneratedClass ||
			LevelScriptActor->GetFName() != FName(TEXT("preLoad_C_1")))
		{
			SetError(OutError, TEXT("Saved preLoad map does not resolve its exact compiled LevelScript actor."));
			return false;
		}
		AWorldSettings* WorldSettings = World->GetWorldSettings();
		if (!WorldSettings || WorldSettings->GetClass()->GetPathName() != WorldSettingsClassPath ||
			WorldSettings->GetFName() != FName(TEXT("WorldSettings")))
		{
			SetError(OutError, TEXT("Saved preLoad map does not resolve its exact WorldSettings actor."));
			return false;
		}

		TMap<int32, AActor*> ActorsByExport;
		TMap<int32, UObject*> ObjectsByExport;
		TMap<FString, UObject*> SourceObjects;
		for (const TSharedPtr<FJsonValue>& Value : *Actors)
		{
			FJsonObjectPtr Row;
			FString Name;
			FString ClassPath;
			FString ObjectPath;
			int32 ExportIndex = 0;
			if (!GetObjectValue(Value, Row) || !GetRequiredString(Row, TEXT("name"), Name) ||
				!GetRequiredString(Row, TEXT("class"), ClassPath) || !GetSourceObjectPath(Row, ObjectPath) ||
				!GetIntField(Row, TEXT("export_index"), ExportIndex))
			{
				SetError(OutError, TEXT("A source actor row is malformed during scene verification."));
				return false;
			}
			AActor* Actor = ClassPath == WorldSettingsClassPath ? static_cast<AActor*>(WorldSettings) :
				ClassPath == LevelScriptClassName ? static_cast<AActor*>(LevelScriptActor) : FindActorByName(Level, FName(*Name));
			if (!Actor || Actor->GetFName() != FName(*Name))
			{
				SetError(OutError, FString::Printf(TEXT("Saved preLoad map lacks source actor '%s'."), *Name));
				return false;
			}
			if (ClassPath == LevelScriptClassName)
			{
				if (Actor->GetClass() != LevelScript->GeneratedClass)
				{
					SetError(OutError, TEXT("Saved LevelScript actor class does not match the embedded level Blueprint."));
					return false;
				}
			}
			else if (Actor->GetClass()->GetPathName() != ClassPath)
			{
				SetError(OutError, FString::Printf(TEXT("Saved actor '%s' has class '%s'; source requires '%s'."),
					*Name, *Actor->GetClass()->GetPathName(), *ClassPath));
				return false;
			}
			ActorsByExport.Add(ExportIndex, Actor);
			SourceObjects.Add(ObjectPath, Actor);
		}

		for (const TSharedPtr<FJsonValue>& Value : *Components)
		{
			FJsonObjectPtr Row;
			int32 ExportIndex = 0;
			int32 OwnerExportIndex = 0;
			FString Name;
			FString ClassPath;
			FString ObjectPath;
			if (!GetObjectValue(Value, Row) || !GetIntField(Row, TEXT("export_index"), ExportIndex) ||
				!GetIntField(Row, TEXT("owner_export_index"), OwnerExportIndex) ||
				!GetRequiredString(Row, TEXT("name"), Name) || !GetRequiredString(Row, TEXT("class"), ClassPath) ||
				!GetSourceObjectPath(Row, ObjectPath))
			{
				SetError(OutError, TEXT("A source component row is malformed during scene verification."));
				return false;
			}
			AActor* const* Owner = ActorsByExport.Find(OwnerExportIndex);
			UActorComponent* Component = Owner ? FindComponentByName(*Owner, FName(*Name)) : nullptr;
			if (!Component || Component->GetClass()->GetPathName() != ClassPath)
			{
				SetError(OutError, FString::Printf(TEXT("Saved preLoad map lacks exact source component '%s'."), *ObjectPath));
				return false;
			}
			FString TemplatePath;
			GetRequiredString(Row, TEXT("template"), TemplatePath);
			UObject* Template = Owner ? ResolveSourceDefaultSubobjectTemplate((*Owner)->GetClass(),
				(*Owner)->GetClass()->GetPathName(), Name, ClassPath, TemplatePath) : nullptr;
			if (!Template || Component->GetArchetype() != Template)
			{
				SetError(OutError, FString::Printf(TEXT("Saved source component '%s' does not inherit exact template '%s'."), *ObjectPath, *TemplatePath));
				return false;
			}
			ObjectsByExport.Add(ExportIndex, Component);
			SourceObjects.Add(ObjectPath, Component);
		}

		for (const TSharedPtr<FJsonValue>& Value : *OwnedObjects)
		{
			FJsonObjectPtr Row;
			int32 ExportIndex = 0;
			FString ObjectPath;
			bool bIsComponent = false;
			if (!GetObjectValue(Value, Row) || !GetIntField(Row, TEXT("export_index"), ExportIndex) || !GetSourceObjectPath(Row, ObjectPath))
			{
				SetError(OutError, TEXT("An owned-object row is malformed during scene verification."));
				return false;
			}
			Row->TryGetBoolField(TEXT("is_component"), bIsComponent);
			if (bIsComponent)
			{
				UObject* const* Imported = SourceObjects.Find(ObjectPath);
				if (!Imported)
				{
					SetError(OutError, FString::Printf(TEXT("Saved owned component '%s' has no mapped source object."), *ObjectPath));
					return false;
				}
				ObjectsByExport.Add(ExportIndex, *Imported);
				continue;
			}
			int32 OwnerExportIndex = 0;
			FString Name;
			FString ClassPath;
			if (!GetIntField(Row, TEXT("owner_export_index"), OwnerExportIndex) || !GetRequiredString(Row, TEXT("name"), Name) ||
				!GetRequiredString(Row, TEXT("class"), ClassPath))
			{
				SetError(OutError, TEXT("A non-component owned object has malformed identity during scene verification."));
				return false;
			}
			AActor* const* Owner = ActorsByExport.Find(OwnerExportIndex);
			FObjectPropertyBase* ConfigProperty = Owner ? CastField<FObjectPropertyBase>(
				FindFProperty<FProperty>((*Owner)->GetClass(), FName(TEXT("NavigationSystemConfig")))) : nullptr;
			UObject* Config = ConfigProperty ? ConfigProperty->GetObjectPropertyValue_InContainer(*Owner) : nullptr;
			FString TemplatePath;
			GetRequiredString(Row, TEXT("template"), TemplatePath);
			UObject* Template = LoadExactObject(TemplatePath);
			if (!Config || Config->GetFName() != FName(*Name) || Config->GetClass()->GetPathName() != ClassPath ||
				!Template || Config->GetArchetype() != Template)
			{
				SetError(OutError, FString::Printf(TEXT("Saved map lacks exact owned object '%s' with its source template."), *ObjectPath));
				return false;
			}
			ObjectsByExport.Add(ExportIndex, Config);
			SourceObjects.Add(ObjectPath, Config);
		}

		for (const TSharedPtr<FJsonValue>& Value : *Actors)
		{
			FJsonObjectPtr Row;
			int32 ExportIndex = 0;
			if (!GetObjectValue(Value, Row) || !GetIntField(Row, TEXT("export_index"), ExportIndex)) continue;
			AActor* const* Actor = ActorsByExport.Find(ExportIndex);
			if (!Actor || !VerifyActorInstanceComponents(*Actor, Row, ObjectsByExport, OutError)) return false;
			FString ClassPath;
			GetRequiredString(Row, TEXT("class"), ClassPath);
			if (ClassPath == TEXT("/Script/Engine.AmbientSound") || ClassPath == TEXT("/Script/Engine.Pawn"))
			{
				int32 RootExportIndex = 0;
				if (!GetIntField(Row, TEXT("root_component"), RootExportIndex))
				{
					SetError(OutError, FString::Printf(TEXT("Saved actor '%s' lacks a source root component."), *(*Actor)->GetName()));
					return false;
				}
				USceneComponent* ExpectedRoot = Cast<USceneComponent>(ObjectsByExport.FindRef(RootExportIndex));
				if (!ExpectedRoot || (*Actor)->GetRootComponent() != ExpectedRoot)
				{
					SetError(OutError, FString::Printf(TEXT("Saved actor '%s' does not use its exact source root component."), *(*Actor)->GetName()));
					return false;
				}
			}
		}
		return true;
	}

	bool SavePreLoadWorld(UWorld* World, FString& OutError)
	{
		OutError.Reset();
		if (!World)
		{
			SetError(OutError, TEXT("Cannot save a null PreLoad world."));
			return false;
		}
		const FString ActualPackageName = World->GetOutermost()->GetName();
		if (ActualPackageName != PreLoadPackageName || World->GetName() != PreLoadAssetName)
		{
			SetError(OutError, FString::Printf(TEXT("Refusing to save world %s.%s as %s; identity does not match."),
				*ActualPackageName, *World->GetName(), PreLoadPackageName));
			return false;
		}
		if (!World->PersistentLevel || !World->PersistentLevel->LevelScriptBlueprint)
		{
			SetError(OutError, TEXT("Refusing to save PreLoad without its map-owned LevelScript Blueprint."));
			return false;
		}
		if (!UEditorLoadingAndSavingUtils::SaveMap(World, PreLoadPackageName))
		{
			SetError(OutError, FString::Printf(TEXT("UE 4.27 could not save map package %s."), PreLoadPackageName));
			return false;
		}
		return true;
	}

	bool MaterializePreLoadDependencies(const FString& WorkspaceRoot, FString& OutError)
	{
		return VotVPreLoadDependencyImport::MaterializeAll(WorkspaceRoot, OutError);
	}
}
