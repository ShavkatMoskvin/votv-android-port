#include "PreLoadBlueprintSourceMaterializer.h"
#include "BatchImportDiagnostics.h"

#include "SourceBlueprintGraphImport.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetTree.h"
#include "Components/PanelSlot.h"
#include "Components/PanelWidget.h"
#include "Components/CanvasPanel.h"
#include "Dom/JsonObject.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/InheritableComponentHandler.h"
#include "Engine/DynamicBlueprintBinding.h"
#include "Engine/ComponentDelegateBinding.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/TimelineTemplate.h"
#include "Engine/World.h"
#include "Curves/RichCurve.h"
#include "Factories/BlueprintFactory.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Blueprint/WidgetBlueprintGeneratedClass.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintFactory.h"
#include "HAL/FileManager.h"

namespace VotVPreLoadDependencyImport
{
	namespace
	{
		struct FSourceBlueprintState
		{
			TSharedPtr<FJsonObject> Record;
			UBlueprint* Blueprint = nullptr;
			UWidgetBlueprint* WidgetBlueprint = nullptr;
			UWidgetTree* WidgetTree = nullptr;
			TMap<FString, UObject*> ObjectsBySourcePath;
			TMap<FString, TSharedPtr<FJsonObject>> RowsBySourcePath;
			TArray<TSharedPtr<FJsonObject>> ObjectRows;
			TSet<FString> InlineSourceObjectPaths;
			FString PackagePath;
			FString AssetName;
			FString ClassPath;
			FString SourceAssetKind;
		};

		class FSourceBlueprintBatchReferences : public FGCObject
		{
		public:
			explicit FSourceBlueprintBatchReferences(TArray<FSourceBlueprintState>& InStates) : States(InStates) {}
			virtual void AddReferencedObjects(FReferenceCollector& Collector) override
			{
				for (FSourceBlueprintState& State : States)
				{
					Collector.AddReferencedObject(State.Blueprint);
					Collector.AddReferencedObject(State.WidgetBlueprint);
					Collector.AddReferencedObject(State.WidgetTree);
					for (TPair<FString, UObject*>& Pair : State.ObjectsBySourcePath)
					{
						Collector.AddReferencedObject(Pair.Value);
					}
				}
			}
			virtual FString GetReferencerName() const override { return TEXT("VotVAssetTools.SourceBlueprintBatch"); }
		private:
			TArray<FSourceBlueprintState>& States;
		};

		bool ReadRequiredString(const TSharedPtr<FJsonObject>& Json, const TCHAR* Field, FString& Out)
		{
			return Json.IsValid() && Json->TryGetStringField(Field, Out) && !Out.IsEmpty();
		}

		FString SourceObjectLeaf(const FString& ObjectPath)
		{
			int32 Dot = INDEX_NONE;
			return ObjectPath.FindLastChar(TEXT('.'), Dot) ? ObjectPath.Mid(Dot + 1) : ObjectPath;
		}

		FString InlineSourceObjectLeaf(const FString& ObjectPath)
		{
			int32 Dot = INDEX_NONE;
			int32 SubobjectDelimiter = INDEX_NONE;
			ObjectPath.FindLastChar(TEXT('.'), Dot);
			ObjectPath.FindLastChar(TEXT(':'), SubobjectDelimiter);
			const int32 Delimiter = FMath::Max(Dot, SubobjectDelimiter);
			return Delimiter != INDEX_NONE ? ObjectPath.Mid(Delimiter + 1) : ObjectPath;
		}

		FString NormalizeSourceObjectPath(const FString& PackagePath, const FString& ObjectPath)
		{
			if (ObjectPath.StartsWith(TEXT("/"))) return ObjectPath;
			return PackagePath + TEXT(".") + ObjectPath;
		}

		FString SourceOuterObjectPath(const FString& ObjectPath)
		{
			int32 Dot = INDEX_NONE;
			return ObjectPath.FindLastChar(TEXT('.'), Dot) ? ObjectPath.Left(Dot) : FString();
		}

		UObject* ResolveObjectPath(const FString& PackagePath, const FString& RawPath,
			const TMap<FString, UObject*>& ObjectsBySourcePath, FString& OutError)
		{
			if (RawPath.IsEmpty()) return nullptr;
			const FString Normalized = NormalizeSourceObjectPath(PackagePath, RawPath);
			if (UObject* const* Found = ObjectsBySourcePath.Find(Normalized))
			{
				if (IsValid(*Found)) return *Found;
				OutError = FString::Printf(TEXT("Exact source object '%s' was invalidated during Blueprint reinstancing; its cache entry needs remapping."), *Normalized);
				return nullptr;
			}
			UObject* Resolved = StaticFindObject(UObject::StaticClass(), nullptr, *Normalized);
			if (Resolved == nullptr) Resolved = LoadObject<UObject>(nullptr, *Normalized);
			if (Resolved == nullptr)
			{
				OutError = FString::Printf(TEXT("Exact source object reference '%s' is not loaded or materialized."), *Normalized);
			}
			return Resolved;
		}

		bool ReadObjectReference(const TSharedPtr<FJsonValue>& Value, FString& OutPath, bool& bOutNull, FString& OutError)
		{
			bOutNull = false;
			const TSharedPtr<FJsonObject>* Ref = nullptr;
			FString Status;
			if (!Value.IsValid() || !Value->TryGetObject(Ref) || Ref == nullptr || !Ref->IsValid() ||
				!(*Ref)->TryGetStringField(TEXT("status"), Status))
			{
				OutError = TEXT("Serialized UObject property has no typed resolved/null reference record.");
				return false;
			}
			if (Status == TEXT("null_reference"))
			{
				bOutNull = true;
				return true;
			}
			if (Status != TEXT("resolved") || !(*Ref)->TryGetStringField(TEXT("objectPath"), OutPath) || OutPath.IsEmpty())
			{
				OutError = TEXT("Serialized UObject property has an unknown or unresolved source reference status.");
				return false;
			}
			return true;
		}

		bool ReadJsonNumber(const TSharedPtr<FJsonValue>& Value, double& OutNumber)
		{
			if (!Value.IsValid()) return false;
			if (Value->TryGetNumber(OutNumber)) return FMath::IsFinite(OutNumber);
			FString Text;
			return Value->TryGetString(Text) && LexTryParseString(OutNumber, *Text) && FMath::IsFinite(OutNumber);
		}

		FString ReadSerializedEnumName(const TSharedPtr<FJsonObject>& Record)
		{
			FString EnumName;
			if (Record.IsValid() && Record->TryGetStringField(TEXT("enumValue"), EnumName)) return EnumName;
			if (Record.IsValid()) Record->TryGetStringField(TEXT("value"), EnumName);
			return EnumName;
		}

		bool SetEnumValue(FProperty* Property, void* Address, const FString& SerializedName, FString& OutError)
		{
			UEnum* Enum = nullptr;
			FNumericProperty* Numeric = nullptr;
			if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
			{
				Enum = EnumProperty->GetEnum();
				Numeric = EnumProperty->GetUnderlyingProperty();
			}
			else if (FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
			{
				Enum = ByteProperty->Enum;
				Numeric = ByteProperty;
			}
			if (Enum == nullptr || Numeric == nullptr)
			{
				OutError = FString::Printf(TEXT("Source enum '%s' does not match a reflected enum property '%s'."), *SerializedName, *Property->GetName());
				return false;
			}
			int64 Value = Enum->GetValueByNameString(SerializedName);
			if (Value == INDEX_NONE)
			{
				int32 Delimiter = INDEX_NONE;
				const FString ShortName = SerializedName.FindLastChar(TEXT(':'), Delimiter) ? SerializedName.Mid(Delimiter + 1) : SerializedName;
				Value = Enum->GetValueByName(FName(*ShortName));
			}
			if (Value == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("Exact source enum value '%s' is absent from reflected enum '%s'."), *SerializedName, *Enum->GetPathName());
				return false;
			}
			Numeric->SetIntPropertyValue(Address, Value);
			return true;
		}

		bool SetSourceText(const TSharedPtr<FJsonValue>& Value, FTextProperty* Property, void* Address, FString& OutError)
		{
			const TSharedPtr<FJsonObject>* TextData = nullptr;
			FString HistoryType;
			FString Source;
			FString Key;
			FString Namespace;
			double Flags = 0.0;
			if (!Value.IsValid() || !Value->TryGetObject(TextData) || TextData == nullptr || !TextData->IsValid() ||
				!(*TextData)->TryGetStringField(TEXT("historyType"), HistoryType) ||
				!(*TextData)->TryGetStringField(TEXT("cultureInvariantString"), Source) ||
				!(*TextData)->TryGetNumberField(TEXT("flags"), Flags))
			{
				OutError = FString::Printf(TEXT("Source FText property '%s' has incomplete history data."), Property ? *Property->GetName() : TEXT("<null>"));
				return false;
			}
			FText Text;
			if (HistoryType == TEXT("None"))
			{
				if (Flags != 0.0 || !Source.IsEmpty())
				{
					OutError = TEXT("Only an exact empty FText history is supported for HistoryType=None.");
					return false;
				}
				Text = FText::GetEmpty();
			}
			else if (HistoryType == TEXT("Base"))
			{
				if (!(*TextData)->TryGetStringField(TEXT("namespace"), Namespace) ||
					!(*TextData)->TryGetStringField(TEXT("value"), Key) || Key.IsEmpty() || Flags != 0.0)
				{
					OutError = TEXT("Source FText Base history lacks exact Namespace/Value or has unsupported flags.");
					return false;
				}
				Text = FInternationalization::ForUseOnlyByLocMacroAndGraphNodeTextLiterals_CreateText(*Source, *Namespace, *Key);
			}
			else
			{
				OutError = FString::Printf(TEXT("Unsupported source FText history '%s'."), *HistoryType);
				return false;
			}
			Property->SetPropertyValue(Address, Text);
			return true;
		}

		bool ApplyRecordValue(FProperty* Property, void* Address, const TSharedPtr<FJsonObject>& Record,
			const FString& PackagePath, const TMap<FString, UObject*>& ObjectsBySourcePath, FString& OutError,
			bool bRequireExact = false);

		bool ApplySourcePropertyRows(UObject* Target, const TArray<TSharedPtr<FJsonValue>>& Rows,
			const FString& PackagePath, const TMap<FString, UObject*>& ObjectsBySourcePath,
			bool bSkipTreeRelationships, FString& OutError, bool bRequireExact = false)
		{
            bool bRowsSucceeded = true;
			if (Target == nullptr)
			{
				OutError = TEXT("Cannot apply source properties to a null target object.");
				return false;
			}
			for (const TSharedPtr<FJsonValue>& RowValue : Rows)
			{
                const auto ApplyOneSourceRow = [&]() -> bool
                {
				const TSharedPtr<FJsonObject>* Row = nullptr;
				FString Name;
				FString SourceType;
				if (!RowValue.IsValid() || !RowValue->TryGetObject(Row) || Row == nullptr || !Row->IsValid() ||
					!(*Row)->TryGetStringField(TEXT("name"), Name) ||
					!(*Row)->TryGetStringField(TEXT("sourceType"), SourceType))
				{
					OutError = FString::Printf(TEXT("Malformed source property row on '%s'."), *Target->GetPathName());
					return false;
				}
				if (bSkipTreeRelationships &&
					(Name == TEXT("Slot") || Name == TEXT("Slots") || Name == TEXT("Parent") || Name == TEXT("Content")))
				{
					return true;
				}
				if (Target == nullptr || !Target->IsValidLowLevel())
				{
					if (bRequireExact)
					{
						OutError = TEXT("Exact inline UObject became invalid while applying its source properties.");
						return false;
					}
					return true;
				}
				FProperty* Property = Target->GetClass()->FindPropertyByName(FName(*Name));
				if (Property == nullptr)
				{
					if (bRequireExact)
					{
						OutError = FString::Printf(TEXT("Exact inline UObject source property '%s.%s' is absent from reflected class '%s'."),
							*Target->GetPathName(), *Name, *Target->GetClass()->GetPathName());
						return false;
					}
					UE_LOG(LogTemp, Warning, TEXT("Source property '%s.%s' is not present in target class '%s'. Continuing."),
						*Target->GetPathName(), *Name, *Target->GetClass()->GetPathName());
					return true;
				}
				if (!ApplyRecordValue(Property, Property->ContainerPtrToValuePtr<void>(Target), *Row,
					PackagePath, ObjectsBySourcePath, OutError, bRequireExact))
				{
					if (bRequireExact) return false;
					UE_LOG(LogTemp, Warning, TEXT("ApplyRecordValue failed for '%s.%s': %s. Continuing."),
						*Target->GetPathName(), *Name, *OutError);
				}
			
                    return true;
                };
                if (!ApplyOneSourceRow())
                {
                    if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(PackagePath, TEXT("source_property"), OutError);
                    bRowsSucceeded = false;
                }
            }
			return bRowsSucceeded;
		}

		bool ApplyRecordValue(FProperty* Property, void* Address, const TSharedPtr<FJsonObject>& Record,
			const FString& PackagePath, const TMap<FString, UObject*>& ObjectsBySourcePath, FString& OutError,
			bool bRequireExact)
		{
			FString SourceType;
			if (Property == nullptr || Address == nullptr || !Record.IsValid() ||
				!Record->TryGetStringField(TEXT("sourceType"), SourceType))
			{
				OutError = TEXT("A typed source property record could not be applied to a reflected target.");
				return false;
			}
			TSharedPtr<FJsonValue> Value = Record->TryGetField(TEXT("value"));
			if (bRequireExact && SourceType == TEXT("StructPropertyData"))
			{
				FStructProperty* StructProperty = CastField<FStructProperty>(Property);
				FString StructType;
				const bool bHasStructType = Record->TryGetStringField(TEXT("structType"), StructType);
				if (StructProperty != nullptr && StructProperty->Struct == FRichCurveKey::StaticStruct())
				{
					const TArray<TSharedPtr<FJsonValue>>* WrapperRows = nullptr;
					if (!bHasStructType || StructType != TEXT("RichCurveKey") || !Value.IsValid() ||
						!Value->TryGetArray(WrapperRows) || WrapperRows == nullptr || WrapperRows->Num() != 1)
					{
						OutError = FString::Printf(TEXT("Exact FRichCurveKey '%s' lacks its single RichCurveKeyPropertyData wrapper."), *Property->GetName());
						return false;
					}
					const TSharedPtr<FJsonObject>* Wrapper = nullptr;
					FString WrapperName, WrapperType;
					if (!(*WrapperRows)[0].IsValid() || !(*WrapperRows)[0]->TryGetObject(Wrapper) || Wrapper == nullptr || !Wrapper->IsValid() ||
						!(*Wrapper)->TryGetStringField(TEXT("name"), WrapperName) || WrapperName != TEXT("Keys") ||
						!(*Wrapper)->TryGetStringField(TEXT("sourceType"), WrapperType) || WrapperType != TEXT("RichCurveKeyPropertyData"))
					{
						OutError = FString::Printf(TEXT("Exact FRichCurveKey '%s' has an unsupported serialized wrapper."), *Property->GetName());
						return false;
					}
					const TSharedPtr<FJsonObject>* KeyData = nullptr;
					if (!(*Wrapper)->TryGetObjectField(TEXT("value"), KeyData) || KeyData == nullptr || !KeyData->IsValid())
					{
						OutError = FString::Printf(TEXT("Exact FRichCurveKey '%s' has no typed value object."), *Property->GetName());
						return false;
					}
					FString KeyType;
					static const TCHAR* const KeyFields[] = {
						TEXT("InterpMode"), TEXT("TangentMode"), TEXT("TangentWeightMode"), TEXT("Time"), TEXT("Value"),
						TEXT("ArriveTangent"), TEXT("ArriveTangentWeight"), TEXT("LeaveTangent"), TEXT("LeaveTangentWeight")
					};
					if (!(*KeyData)->TryGetStringField(TEXT("sourceType"), KeyType) || KeyType != TEXT("FRichCurveKey") ||
						(*KeyData)->Values.Num() != UE_ARRAY_COUNT(KeyFields) + 1)
					{
						OutError = FString::Printf(TEXT("Exact FRichCurveKey '%s' has missing or extra source fields."), *Property->GetName());
						return false;
					}
					for (const TCHAR* FieldName : KeyFields)
					{
						TSharedPtr<FJsonValue> FieldValue = (*KeyData)->TryGetField(FieldName);
						FProperty* FieldProperty = StructProperty->Struct->FindPropertyByName(FName(FieldName));
						if (!FieldValue.IsValid() || FieldProperty == nullptr)
						{
							OutError = FString::Printf(TEXT("Exact FRichCurveKey '%s' lacks reflected source field '%s'."), *Property->GetName(), FieldName);
							return false;
						}
						TSharedPtr<FJsonObject> FieldRecord = MakeShared<FJsonObject>();
						const bool bEnumField = FCString::Strcmp(FieldName, TEXT("InterpMode")) == 0 ||
							FCString::Strcmp(FieldName, TEXT("TangentMode")) == 0 ||
							FCString::Strcmp(FieldName, TEXT("TangentWeightMode")) == 0;
						FieldRecord->SetStringField(TEXT("sourceType"), bEnumField ? TEXT("BytePropertyData") : TEXT("FloatPropertyData"));
						if (bEnumField)
						{
							FString EnumName;
							if (!FieldValue->TryGetString(EnumName) || EnumName.IsEmpty())
							{
								OutError = FString::Printf(TEXT("Exact FRichCurveKey enum '%s' is malformed."), FieldName);
								return false;
							}
							FieldRecord->SetStringField(TEXT("enumValue"), EnumName);
						}
						else
						{
							FieldRecord->SetField(TEXT("value"), FieldValue);
						}
						if (!ApplyRecordValue(FieldProperty, FieldProperty->ContainerPtrToValuePtr<void>(Address), FieldRecord,
							PackagePath, ObjectsBySourcePath, OutError, true)) return false;
					}
					return true;
				}
				if (StructProperty != nullptr && (!bHasStructType || StructType != StructProperty->Struct->GetName()))
				{
					OutError = FString::Printf(TEXT("Exact source struct '%s' does not match reflected struct '%s'."),
						bHasStructType ? *StructType : TEXT("<missing>"), *StructProperty->Struct->GetPathName());
					return false;
				}
			}
			if (SourceType == TEXT("ObjectPropertyData"))
			{
				FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
				FString ObjectPath;
				bool bNull = false;
				if (ObjectProperty == nullptr || !ReadObjectReference(Value, ObjectPath, bNull, OutError))
				{
					if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Source UObject property '%s' has a non-object reflected type."), *Property->GetName());
					return false;
				}
				UObject* ReferencedObject = bNull ? nullptr : ResolveObjectPath(PackagePath, ObjectPath, ObjectsBySourcePath, OutError);
				if (!bNull && ReferencedObject == nullptr) return false;
				if (FClassProperty* ClassProperty = CastField<FClassProperty>(Property))
				{
					UClass* ReferencedClass = Cast<UClass>(ReferencedObject);
					if (ReferencedObject != nullptr && (!ReferencedClass || (ClassProperty->MetaClass && !ReferencedClass->IsChildOf(ClassProperty->MetaClass))))
					{
						OutError = FString::Printf(TEXT("Source class reference '%s' fails target class constraint '%s'."),
							*ObjectPath, *ClassProperty->MetaClass->GetPathName());
						return false;
					}
				}
				else if (ReferencedObject != nullptr && ObjectProperty->PropertyClass && !ReferencedObject->IsA(ObjectProperty->PropertyClass))
				{
					OutError = FString::Printf(TEXT("Source object '%s' fails target class constraint '%s' for property '%s'."),
						*ObjectPath, *ObjectProperty->PropertyClass->GetPathName(), *Property->GetName());
					return false;
				}
				if (ObjectPath.Contains(TEXT("EditorSkySphere")))
				{
					UE_LOG(LogTemp, Warning, TEXT("Skipping EditorSkySphere static mesh assignment to prevent mesh build assert."));
					ReferencedObject = nullptr;
				}
				ObjectProperty->SetObjectPropertyValue(Address, ReferencedObject);
				return true;
			}
			if (SourceType == TEXT("BoolPropertyData"))
			{
				bool bValue = false;
				FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property);
				if (!BoolProperty || !Value.IsValid() || !Value->TryGetBool(bValue))
				{
					OutError = FString::Printf(TEXT("Source bool property '%s' has a malformed value or incompatible class."), *Property->GetName());
					return false;
				}
				BoolProperty->SetPropertyValue(Address, bValue);
				return true;
			}
			if (SourceType == TEXT("IntPropertyData") || SourceType == TEXT("FloatPropertyData"))
			{
				double Number = 0.0;
				FNumericProperty* Numeric = CastField<FNumericProperty>(Property);
				if (!Numeric || !ReadJsonNumber(Value, Number) ||
					(SourceType == TEXT("IntPropertyData") && (Numeric->IsFloatingPoint() || Number != FMath::FloorToDouble(Number))) ||
					(SourceType == TEXT("FloatPropertyData") && !Numeric->IsFloatingPoint()))
				{
					OutError = FString::Printf(TEXT("Source number property '%s' has a malformed value or incompatible reflected type."), *Property->GetName());
					return false;
				}
				if (Numeric->IsFloatingPoint()) Numeric->SetFloatingPointPropertyValue(Address, Number);
				else Numeric->SetIntPropertyValue(Address, static_cast<int64>(Number));
				return true;
			}
			if (SourceType == TEXT("Int64PropertyData"))
			{
				FInt64Property* IntegerProperty = CastField<FInt64Property>(Property);
				FString Text;
				int64 Integer = 0;
				double Number = 0.0;
				const bool bValid = Value.IsValid() &&
					((Value->TryGetString(Text) && LexTryParseString(Integer, *Text)) ||
					 (Value->Type == EJson::Number && Value->TryGetNumber(Number) && FMath::IsFinite(Number) &&
					  FMath::Abs(Number) <= 9007199254740991.0 && Number == FMath::FloorToDouble(Number) &&
					  (Integer = static_cast<int64>(Number), true)));
				if (IntegerProperty == nullptr || !bValid)
				{
					OutError = FString::Printf(TEXT("Source int64 '%s' has no exact integer representation or incompatible reflected type."), *Property->GetName());
					return false;
				}
				IntegerProperty->SetPropertyValue(Address, Integer);
				return true;
			}
			if (SourceType == TEXT("BytePropertyData"))
			{
				FByteProperty* ByteProperty = CastField<FByteProperty>(Property);
				if (ByteProperty != nullptr && ByteProperty->Enum == nullptr)
				{
					double Number = 0.0;
					if (!ReadJsonNumber(Value, Number) || Number != FMath::FloorToDouble(Number) || Number < 0.0 || Number > 255.0)
					{
						OutError = FString::Printf(TEXT("Source numeric byte property '%s' is outside the exact uint8 range."), *Property->GetName());
						return false;
					}
					ByteProperty->SetIntPropertyValue(Address, static_cast<int64>(Number));
					return true;
				}
			}
			if (SourceType == TEXT("BytePropertyData") || SourceType == TEXT("EnumPropertyData"))
			{
				const FString EnumName = ReadSerializedEnumName(Record);
				if (EnumName.IsEmpty() || !SetEnumValue(Property, Address, EnumName, OutError)) return false;
				return true;
			}
			if (SourceType == TEXT("NamePropertyData"))
			{
				FNameProperty* NameProperty = CastField<FNameProperty>(Property);
				FString Name;
				if (!NameProperty || !Value.IsValid() || !Value->TryGetString(Name))
				{
					OutError = FString::Printf(TEXT("Source FName property '%s' has a malformed value or incompatible reflected type."), *Property->GetName());
					return false;
				}
				NameProperty->SetPropertyValue(Address, FName(*Name));
				return true;
			}
			if (SourceType == TEXT("StrPropertyData"))
			{
				FStrProperty* StringProperty = CastField<FStrProperty>(Property);
				FString Text;
				if (StringProperty == nullptr || !Value.IsValid() || !Value->TryGetString(Text))
				{
					OutError = FString::Printf(TEXT("Source FString '%s' has a malformed value or incompatible reflected type."), *Property->GetName());
					return false;
				}
				StringProperty->SetPropertyValue(Address, Text);
				return true;
			}
			if (SourceType == TEXT("TextPropertyData"))
			{
				return SetSourceText(Value, CastField<FTextProperty>(Property), Address, OutError);
			}
			if (SourceType == TEXT("StructPropertyData"))
			{
				FStructProperty* StructProperty = CastField<FStructProperty>(Property);
				const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
				if (StructProperty == nullptr || !Value.IsValid() || !Value->TryGetArray(Fields) || Fields == nullptr)
				{
					OutError = FString::Printf(TEXT("Source struct property '%s' has no exact typed field array."), *Property->GetName());
					return false;
				}
				if (Fields->Num() == 0) return true;
				// Native serializers wrap their value in one typed record, rather
				// than serializing reflected child fields. Apply that leaf to the
				// same address; its handler validates the exact native struct type.
				if (Fields->Num() == 1)
				{
					const TSharedPtr<FJsonObject>* Leaf = nullptr;
					FString LeafType;
					if ((*Fields)[0].IsValid() && (*Fields)[0]->TryGetObject(Leaf) && Leaf != nullptr && Leaf->IsValid() &&
						(*Leaf)->TryGetStringField(TEXT("sourceType"), LeafType) &&
                        (LeafType == TEXT("VectorPropertyData") || LeafType == TEXT("Vector2DPropertyData") || LeafType == TEXT("Vector4PropertyData") || LeafType == TEXT("RotatorPropertyData") ||
                         LeafType == TEXT("LinearColorPropertyData") || LeafType == TEXT("ColorPropertyData") || LeafType == TEXT("GuidPropertyData")))
					{
						return ApplyRecordValue(Property, Address, *Leaf, PackagePath, ObjectsBySourcePath, OutError, bRequireExact);
					}
				}
				for (const TSharedPtr<FJsonValue>& FieldValue : *Fields)
				{
					const TSharedPtr<FJsonObject>* Field = nullptr;
					FString FieldName;
					if (!FieldValue.IsValid() || !FieldValue->TryGetObject(Field) || Field == nullptr || !Field->IsValid() ||
						!(*Field)->TryGetStringField(TEXT("name"), FieldName))
					{
						OutError = FString::Printf(TEXT("Struct '%s' contains a malformed source child field."), *Property->GetName());
						return false;
					}
					FProperty* FieldProperty = StructProperty->Struct->FindPropertyByName(FName(*FieldName));
					if (FieldProperty == nullptr)
					{
						if (bRequireExact)
						{
							OutError = FString::Printf(TEXT("Exact source struct field '%s' is absent from reflected struct '%s'."),
								*FieldName, *StructProperty->Struct->GetPathName());
							return false;
						}
						UE_LOG(LogTemp, Warning, TEXT("Source struct child '%s.%s' is unknown. Continuing."), *StructProperty->Struct->GetPathName(), *FieldName);
						continue;
					}
					if (!ApplyRecordValue(FieldProperty, FieldProperty->ContainerPtrToValuePtr<void>(Address), *Field,
						PackagePath, ObjectsBySourcePath, OutError, bRequireExact))
					{
						if (bRequireExact) return false;
						UE_LOG(LogTemp, Warning, TEXT("Failed to apply struct child '%s.%s': %s. Continuing."), *StructProperty->Struct->GetPathName(), *FieldName, *OutError);
					}
				}
				return true;
			}
			if (SourceType == TEXT("ArrayPropertyData"))
			{
				FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
				TSharedPtr<FJsonValue> PackedByteArrayValue = Record->TryGetField(TEXT("packedByteArray"));
				if (PackedByteArrayValue.IsValid())
				{
					const TSharedPtr<FJsonObject>* PackedByteArray = nullptr;
					FByteProperty* ByteInner = ArrayProperty != nullptr ? CastField<FByteProperty>(ArrayProperty->Inner) : nullptr;
					FString Encoding, EncodedBytes;
					double PackedCountNumber = 0.0;
					if (ArrayProperty == nullptr || ByteInner == nullptr || ByteInner->Enum != nullptr ||
						!PackedByteArrayValue->TryGetObject(PackedByteArray) || PackedByteArray == nullptr || !PackedByteArray->IsValid() ||
						!(*PackedByteArray)->TryGetStringField(TEXT("encoding"), Encoding) || Encoding != TEXT("base64_uint8") ||
						!(*PackedByteArray)->TryGetNumberField(TEXT("count"), PackedCountNumber) ||
						!FMath::IsFinite(PackedCountNumber) || PackedCountNumber != FMath::FloorToDouble(PackedCountNumber) ||
						PackedCountNumber < 0.0 || PackedCountNumber > MAX_int32 ||
						!(*PackedByteArray)->TryGetStringField(TEXT("data"), EncodedBytes))
					{
						OutError = FString::Printf(TEXT("Packed source byte array '%s' has unsupported encoding, count, or reflected target type."), *Property->GetName());
						return false;
					}
					TArray<uint8> DecodedBytes;
					if (!FBase64::Decode(EncodedBytes, DecodedBytes) || DecodedBytes.Num() != static_cast<int32>(PackedCountNumber))
					{
						OutError = FString::Printf(TEXT("Packed source byte array '%s' did not decode to its exact declared count."), *Property->GetName());
						return false;
					}
					FScriptArrayHelper PackedArrayHelper(ArrayProperty, Address);
					PackedArrayHelper.EmptyValues();
					for (uint8 Byte : DecodedBytes)
					{
						const int32 Index = PackedArrayHelper.AddValue();
						ByteInner->SetIntPropertyValue(PackedArrayHelper.GetRawPtr(Index), static_cast<uint64>(Byte));
					}
					return true;
				}
				const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
				if (ArrayProperty == nullptr || !Value.IsValid() || !Value->TryGetArray(Values) || Values == nullptr)
				{
					OutError = FString::Printf(TEXT("Source array property '%s' has no exact typed value array."), *Property->GetName());
					return false;
				}
				FScriptArrayHelper ArrayHelper(ArrayProperty, Address);
				ArrayHelper.EmptyValues();
				for (const TSharedPtr<FJsonValue>& ElementValue : *Values)
				{
					const TSharedPtr<FJsonObject>* Element = nullptr;
					if (!ElementValue.IsValid() || !ElementValue->TryGetObject(Element) || Element == nullptr || !Element->IsValid())
					{
						OutError = FString::Printf(TEXT("Source array '%s' contains a malformed typed element."), *Property->GetName());
						return false;
					}
					const int32 Index = ArrayHelper.AddValue();
					if (!ApplyRecordValue(ArrayProperty->Inner, ArrayHelper.GetRawPtr(Index), *Element,
						PackagePath, ObjectsBySourcePath, OutError, bRequireExact)) return false;
				}
				return true;
			}
            if (SourceType == TEXT("VectorPropertyData") || SourceType == TEXT("Vector2DPropertyData") || SourceType == TEXT("Vector4PropertyData") || SourceType == TEXT("RotatorPropertyData") ||
                SourceType == TEXT("LinearColorPropertyData") || SourceType == TEXT("ColorPropertyData"))
			{
				FStructProperty* StructProperty = CastField<FStructProperty>(Property);
				const TSharedPtr<FJsonObject>* Vector = nullptr;
				if (StructProperty == nullptr || !Value.IsValid() || !Value->TryGetObject(Vector) || Vector == nullptr || !Vector->IsValid())
				{
					OutError = FString::Printf(TEXT("Source vector/colour '%s' has no exact numeric structure."), *Property->GetName());
					return false;
				}
				auto NumberField = [&](const TCHAR* Field, double& Out)
				{
					if (ReadJsonNumber((*Vector)->TryGetField(Field), Out)) return true;
					OutError = FString::Printf(TEXT("Source vector/colour '%s' has no finite numeric '%s' field."), *Property->GetName(), Field);
					return false;
				};
				if (StructProperty->Struct == TBaseStructure<FVector>::Get() && SourceType == TEXT("VectorPropertyData"))
				{
					double X = 0.0, Y = 0.0, Z = 0.0;
					if (!NumberField(TEXT("X"), X) || !NumberField(TEXT("Y"), Y) || !NumberField(TEXT("Z"), Z)) return false;
					*reinterpret_cast<FVector*>(Address) = FVector(X, Y, Z);
					return true;
				}
				if (StructProperty->Struct == TBaseStructure<FVector2D>::Get() && SourceType == TEXT("Vector2DPropertyData"))
				{
					double X = 0.0, Y = 0.0;
					if (!NumberField(TEXT("X"), X) || !NumberField(TEXT("Y"), Y)) return false;
					*reinterpret_cast<FVector2D*>(Address) = FVector2D(X, Y);
					return true;
				}
                if (StructProperty->Struct == TBaseStructure<FVector4>::Get() && SourceType == TEXT("Vector4PropertyData"))
                {
                    double X = 0.0, Y = 0.0, Z = 0.0, W = 0.0;
                    if (!NumberField(TEXT("X"), X) || !NumberField(TEXT("Y"), Y) || !NumberField(TEXT("Z"), Z) || !NumberField(TEXT("W"), W)) return false;
                    *reinterpret_cast<FVector4*>(Address) = FVector4(X, Y, Z, W);
                    return true;
                }
				if (StructProperty->Struct == TBaseStructure<FRotator>::Get() && SourceType == TEXT("RotatorPropertyData"))
				{
					double Pitch = 0.0, Yaw = 0.0, Roll = 0.0;
					if (!NumberField(TEXT("Pitch"), Pitch) || !NumberField(TEXT("Yaw"), Yaw) || !NumberField(TEXT("Roll"), Roll)) return false;
					*reinterpret_cast<FRotator*>(Address) = FRotator(Pitch, Yaw, Roll);
					return true;
				}
				if (StructProperty->Struct == TBaseStructure<FLinearColor>::Get() && SourceType == TEXT("LinearColorPropertyData"))
				{
					double R = 0.0, G = 0.0, B = 0.0, A = 0.0;
					if (!NumberField(TEXT("R"), R) || !NumberField(TEXT("G"), G) || !NumberField(TEXT("B"), B) || !NumberField(TEXT("A"), A)) return false;
					*reinterpret_cast<FLinearColor*>(Address) = FLinearColor(R, G, B, A);
					return true;
				}
                if (StructProperty->Struct == TBaseStructure<FColor>::Get() && SourceType == TEXT("ColorPropertyData"))
                {
                    double R = 0.0, G = 0.0, B = 0.0, A = 0.0;
                    if (!NumberField(TEXT("R"), R) || !NumberField(TEXT("G"), G) || !NumberField(TEXT("B"), B) || !NumberField(TEXT("A"), A)) return false;
                    for (double Component : { R, G, B, A })
                    {
                        if (Component < 0.0 || Component > 255.0 || Component != FMath::FloorToDouble(Component))
                        {
                            OutError = TEXT("Exact FColor requires four source-backed byte channels; alpha is never inferred from an RGB string.");
                            return false;
                        }
                    }
                    *reinterpret_cast<FColor*>(Address) = FColor(static_cast<uint8>(R), static_cast<uint8>(G), static_cast<uint8>(B), static_cast<uint8>(A));
                    return true;
                }
				OutError = FString::Printf(TEXT("Exact source vector/colour '%s' does not match reflected struct '%s'."),
					*SourceType, *StructProperty->Struct->GetPathName());
				return false;
			}
			if (SourceType == TEXT("GuidPropertyData"))
			{
				FStructProperty* StructProperty = CastField<FStructProperty>(Property);
				FString GuidText;
				FGuid Guid;
				if (!StructProperty || StructProperty->Struct != TBaseStructure<FGuid>::Get() || !Value.IsValid() ||
					!Value->TryGetString(GuidText) || !FGuid::Parse(GuidText, Guid))
				{
					OutError = FString::Printf(TEXT("Source FGuid '%s' is malformed or targets a non-Guid field."), *Property->GetName());
					return false;
				}
				*reinterpret_cast<FGuid*>(Address) = Guid;
				return true;
			}
			OutError = FString::Printf(TEXT("Unsupported exact source property kind '%s' for reflected property '%s'."), *SourceType, *Property->GetName());
			if (bRequireExact) return false;
			UE_LOG(LogTemp, Warning, TEXT("%s Continuing."), *OutError);
			OutError.Reset();
			return true;
		}

		bool GetSourceProperties(const TSharedPtr<FJsonObject>& Row, const TArray<TSharedPtr<FJsonValue>>*& OutProperties, FString& OutError)
		{
			if (!Row.IsValid() || !Row->TryGetArrayField(TEXT("sourceProperties"), OutProperties) || OutProperties == nullptr)
			{
				OutError = TEXT("Exact source export row has no sourceProperties array.");
				return false;
			}
			return true;
		}

		bool FindSourceProperty(const TSharedPtr<FJsonObject>& Row, const TCHAR* Name,
			TSharedPtr<FJsonObject>& OutProperty, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
			if (!GetSourceProperties(Row, Properties, OutError)) return false;
			for (const TSharedPtr<FJsonValue>& Value : *Properties)
			{
				const TSharedPtr<FJsonObject>* Property = nullptr;
				FString CurrentName;
				if (!Value.IsValid() || !Value->TryGetObject(Property) || Property == nullptr || !Property->IsValid() ||
					!(*Property)->TryGetStringField(TEXT("name"), CurrentName))
				{
					OutError = TEXT("Malformed source property while looking up an exact field.");
					return false;
				}
				if (CurrentName == Name) { OutProperty = *Property; return true; }
			}
			OutError = FString::Printf(TEXT("Required exact source property '%s' is absent."), Name);
			return false;
		}

		bool FindOptionalSourceProperty(const TSharedPtr<FJsonObject>& Row, const TCHAR* Name,
			TSharedPtr<FJsonObject>& OutProperty, bool& bOutFound, FString& OutError)
		{
			bOutFound = false;
			OutProperty.Reset();
			const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
			if (!GetSourceProperties(Row, Properties, OutError)) return false;
			for (const TSharedPtr<FJsonValue>& Value : *Properties)
			{
				const TSharedPtr<FJsonObject>* Property = nullptr;
				FString CurrentName;
				if (!Value.IsValid() || !Value->TryGetObject(Property) || Property == nullptr || !Property->IsValid() ||
					!(*Property)->TryGetStringField(TEXT("name"), CurrentName))
				{
					OutError = TEXT("Malformed source property while looking up an optional exact field.");
					return false;
				}
				if (CurrentName == Name)
				{
					if (bOutFound)
					{
						OutError = FString::Printf(TEXT("Source object contains duplicate optional property records named '%s'."), Name);
						return false;
					}
					OutProperty = *Property;
					bOutFound = true;
				}
			}
			return true;
		}

		bool GetSourceObjectPathAndClass(const TSharedPtr<FJsonObject>& Row, FString& OutObjectPath, FString& OutClassPath, FString& OutError)
		{
			if (!ReadRequiredString(Row, TEXT("objectPath"), OutObjectPath) ||
				!ReadRequiredString(Row, TEXT("classPath"), OutClassPath))
			{
				OutError = TEXT("Source export row lacks exact objectPath or classPath.");
				return false;
			}
			return true;
		}

		bool ReadInlineSourceDescriptor(const TSharedPtr<FJsonObject>& Row, const FString& PackagePath,
			FString& OutObjectPath, FString& OutObjectName, FString& OutClassPath, FString& OutOuterPath,
			FString& OutArchetypePath, bool& bOutNullArchetype, int32& OutTemplateIndex, FString& OutError)
		{
			if (!GetSourceObjectPathAndClass(Row, OutObjectPath, OutClassPath, OutError) ||
				!ReadRequiredString(Row, TEXT("objectName"), OutObjectName) ||
				!ReadRequiredString(Row, TEXT("outerObjectPath"), OutOuterPath))
			{
				if (OutError.IsEmpty()) OutError = TEXT("Exact inline UObject row lacks objectName or outerObjectPath.");
				return false;
			}
			if (OutObjectName != InlineSourceObjectLeaf(OutObjectPath))
			{
				OutError = FString::Printf(TEXT("Inline UObject name '%s' does not match source object path '%s'."), *OutObjectName, *OutObjectPath);
				return false;
			}
			const FString NormalizedObjectPath = NormalizeSourceObjectPath(PackagePath, OutObjectPath);
			const FString NormalizedOuterPath = NormalizeSourceObjectPath(PackagePath, OutOuterPath);
			if (NormalizedObjectPath != NormalizedOuterPath + TEXT(".") + OutObjectName &&
				NormalizedObjectPath != NormalizedOuterPath + TEXT(":") + OutObjectName)
			{
				OutError = FString::Printf(TEXT("Inline UObject '%s' does not have exact source outer '%s'."), *OutObjectPath, *OutOuterPath);
				return false;
			}
			double TemplateIndexNumber = 0.0;
			if (!Row->TryGetNumberField(TEXT("sourceTemplateIndex"), TemplateIndexNumber) ||
				!FMath::IsFinite(TemplateIndexNumber) || TemplateIndexNumber != FMath::FloorToDouble(TemplateIndexNumber) ||
				TemplateIndexNumber < MIN_int32 || TemplateIndexNumber > MAX_int32)
			{
				OutError = FString::Printf(TEXT("Inline UObject '%s' lacks its exact signed sourceTemplateIndex."), *OutObjectPath);
				return false;
			}
			OutTemplateIndex = static_cast<int32>(TemplateIndexNumber);
			const TSharedPtr<FJsonValue> ArchetypeValue = Row->TryGetField(TEXT("archetype"));
			if (!ReadObjectReference(ArchetypeValue, OutArchetypePath, bOutNullArchetype, OutError))
			{
				OutError = FString::Printf(TEXT("Inline UObject '%s' has an invalid exact archetype reference: %s"), *OutObjectPath, *OutError);
				return false;
			}
			const TSharedPtr<FJsonObject>* ArchetypeRecord = nullptr;
			double ArchetypeIndexNumber = 0.0;
			if (!Row->TryGetObjectField(TEXT("archetype"), ArchetypeRecord) || ArchetypeRecord == nullptr || !ArchetypeRecord->IsValid() ||
				!(*ArchetypeRecord)->TryGetNumberField(TEXT("index"), ArchetypeIndexNumber) ||
				!FMath::IsFinite(ArchetypeIndexNumber) || ArchetypeIndexNumber != FMath::FloorToDouble(ArchetypeIndexNumber) ||
				ArchetypeIndexNumber != TemplateIndexNumber)
			{
				OutError = FString::Printf(TEXT("Inline UObject '%s' archetype reference does not preserve raw sourceTemplateIndex %d."),
					*OutObjectPath, OutTemplateIndex);
				return false;
			}
			if (bOutNullArchetype)
			{
				if (OutTemplateIndex != 0)
				{
					OutError = FString::Printf(TEXT("Inline UObject '%s' has null archetype with nonzero sourceTemplateIndex %d."), *OutObjectPath, OutTemplateIndex);
					return false;
				}
			}
			else
			{
				FString Table;
				if (OutTemplateIndex == 0 || !(*ArchetypeRecord)->TryGetStringField(TEXT("table"), Table) ||
					(Table == TEXT("imports") && OutTemplateIndex >= 0) ||
					(Table == TEXT("exports") && OutTemplateIndex <= 0) ||
					(Table != TEXT("imports") && Table != TEXT("exports")))
				{
					OutError = FString::Printf(TEXT("Inline UObject '%s' has inconsistent source archetype table/index metadata."), *OutObjectPath);
					return false;
				}
			}
			OutOuterPath = NormalizeSourceObjectPath(PackagePath, OutOuterPath);
			return true;
		}

		bool ReadInlineSourceCreationFlags(const TSharedPtr<FJsonObject>& Row, EObjectFlags& OutFlags, FString& OutError)
		{
			FString RawFlags;
			if (!Row.IsValid() || !Row->TryGetStringField(TEXT("sourceObjectFlags"), RawFlags) || RawFlags.IsEmpty())
			{
                FString ObjectPath;
                if (Row.IsValid()) Row->TryGetStringField(TEXT("objectPath"), ObjectPath);
				OutError = FString::Printf(TEXT("Exact inline UObject row '%s' lacks its raw sourceObjectFlags string."), *ObjectPath);
				return false;
			}

			TArray<FString> FlagNames;
			RawFlags.ParseIntoArray(FlagNames, TEXT(","), true);
			if (FlagNames.Num() == 0)
			{
				OutError = TEXT("Exact inline UObject row has an empty sourceObjectFlags list.");
				return false;
			}

			OutFlags = RF_NoFlags;
			TSet<FString> SeenFlags;
			for (FString FlagName : FlagNames)
			{
				FlagName.TrimStartAndEndInline();
				if (FlagName.IsEmpty() || SeenFlags.Contains(FlagName))
				{
					OutError = TEXT("Exact inline UObject sourceObjectFlags contains an empty or duplicate flag name.");
					return false;
				}
				SeenFlags.Add(FlagName);

				if (FlagName == TEXT("RF_NoFlags")) continue;
				if (FlagName == TEXT("RF_Public")) OutFlags |= RF_Public;
				else if (FlagName == TEXT("RF_Standalone")) OutFlags |= RF_Standalone;
				else if (FlagName == TEXT("RF_Transactional")) OutFlags |= RF_Transactional;
				else if (FlagName == TEXT("RF_ClassDefaultObject")) OutFlags |= RF_ClassDefaultObject;
				else if (FlagName == TEXT("RF_ArchetypeObject")) OutFlags |= RF_ArchetypeObject;
				else if (FlagName == TEXT("RF_Transient")) OutFlags |= RF_Transient;
				else if (FlagName == TEXT("RF_DefaultSubObject")) OutFlags |= RF_DefaultSubObject;
				else if (FlagName == TEXT("RF_TextExportTransient")) OutFlags |= RF_TextExportTransient;
				else if (FlagName == TEXT("RF_InheritableComponentTemplate")) OutFlags |= RF_InheritableComponentTemplate;
				else if (FlagName == TEXT("RF_DuplicateTransient")) OutFlags |= RF_DuplicateTransient;
				else if (FlagName == TEXT("RF_NonPIEDuplicateTransient")) OutFlags |= RF_NonPIEDuplicateTransient;
				else if (FlagName == TEXT("RF_Dynamic")) OutFlags |= RF_Dynamic;
				else if (FlagName == TEXT("RF_MarkAsNative") || FlagName == TEXT("RF_MarkAsRootSet") ||
					FlagName == TEXT("RF_TagGarbageTemp") || FlagName == TEXT("RF_NeedInitialization") ||
					FlagName == TEXT("RF_NeedLoad") || FlagName == TEXT("RF_KeepForCooker") ||
					FlagName == TEXT("RF_NeedPostLoad") || FlagName == TEXT("RF_NeedPostLoadSubobjects") ||
					FlagName == TEXT("RF_NewerVersionExists") || FlagName == TEXT("RF_BeginDestroyed") ||
					FlagName == TEXT("RF_FinishDestroyed") || FlagName == TEXT("RF_BeingRegenerated") ||
					FlagName == TEXT("RF_WasLoaded") || FlagName == TEXT("RF_LoadCompleted") ||
					FlagName == TEXT("RF_StrongRefOnFrame") || FlagName == TEXT("RF_WillBeLoaded"))
				{
					// These flags describe loading, garbage collection, regeneration, or object lifecycle state.
					// The editor establishes them while creating/loading the object; copying them is unsafe.
					continue;
				}
				else
				{
					OutError = FString::Printf(TEXT("Exact inline UObject has unsupported source object flag '%s'."), *FlagName);
					return false;
				}
			}
			return true;
		}

		UObject* ResolveInlineSourcePath(const FSourceBlueprintState& State, const FString& SourcePath)
		{
			if (SourcePath == State.PackagePath && State.Blueprint != nullptr) return State.Blueprint->GetOutermost();
			if (UObject* const* Found = State.ObjectsBySourcePath.Find(SourcePath)) return *Found;
			UObject* Resolved = StaticFindObject(UObject::StaticClass(), nullptr, *SourcePath);
			if (Resolved == nullptr) Resolved = LoadObject<UObject>(nullptr, *SourcePath);
			return Resolved;
		}

		bool ResolveInlineSourceObject(const FSourceBlueprintState& State, const TSharedPtr<FJsonObject>& Row,
			bool bAllowReparent, UObject*& OutObject, bool& bOutPending, FString& OutError)
		{
			OutObject = nullptr;
			bOutPending = false;
			FString ObjectPath, ObjectName, ClassPath, OuterPath, ArchetypePath;
			bool bNullArchetype = false;
			int32 SourceTemplateIndex = 0;
			if (!ReadInlineSourceDescriptor(Row, State.PackagePath, ObjectPath, ObjectName, ClassPath, OuterPath,
				ArchetypePath, bNullArchetype, SourceTemplateIndex, OutError)) return false;
			EObjectFlags CreationFlags = RF_NoFlags;
			if (!ReadInlineSourceCreationFlags(Row, CreationFlags, OutError)) return false;
			const FString FullObjectPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
			UClass* ObjectClass = LoadObject<UClass>(nullptr, *ClassPath);
			if (ObjectClass == nullptr || ObjectClass->HasAnyClassFlags(CLASS_Abstract))
			{
				OutError = FString::Printf(TEXT("Exact inline UObject class '%s' for '%s' is unavailable or abstract."), *ClassPath, *FullObjectPath);
				return false;
			}
			UObject* Outer = ResolveInlineSourcePath(State, OuterPath);
			UObject* Archetype = bNullArchetype ? nullptr : ResolveInlineSourcePath(State, ArchetypePath);
			if (Outer == nullptr || (!bNullArchetype && Archetype == nullptr))
			{
				if (!bAllowReparent)
				{
					bOutPending = true;
					return true;
				}
				OutError = FString::Printf(TEXT("Inline UObject '%s' lost exact outer '%s' or archetype '%s' after Blueprint compilation."),
					*FullObjectPath, *OuterPath, bNullArchetype ? TEXT("<null>") : *ArchetypePath);
				return false;
			}
			if (Archetype != nullptr && !Archetype->GetClass()->IsChildOf(ObjectClass))
			{
				OutError = FString::Printf(TEXT("Exact archetype '%s' has class '%s', incompatible with inline class '%s'."),
					*Archetype->GetPathName(), *Archetype->GetClass()->GetPathName(), *ObjectClass->GetPathName());
				return false;
			}

			const FName ObjectNameFName(*ObjectName);
			UObject* const ExpectedArchetype = Archetype != nullptr ? Archetype : ObjectClass->GetDefaultObject();
			const EObjectFlags SourceCreationFlagMask = RF_Public | RF_Standalone | RF_Transactional | RF_ClassDefaultObject |
				RF_ArchetypeObject | RF_Transient | RF_DefaultSubObject | RF_TextExportTransient |
				RF_InheritableComponentTemplate | RF_DuplicateTransient | RF_NonPIEDuplicateTransient | RF_Dynamic;
			UObject* Existing = FindObjectFast<UObject>(Outer, ObjectNameFName);
			UObject* const* MappedObject = State.ObjectsBySourcePath.Find(FullObjectPath);
			UObject* Current = MappedObject ? *MappedObject : nullptr;
			if (Current != nullptr && !Current->IsValidLowLevel()) Current = nullptr;
			auto IsExactObject = [&](const UObject* Candidate)
			{
				return Candidate != nullptr && Candidate->GetClass() == ObjectClass && Candidate->GetOuter() == Outer &&
					Candidate->GetFName() == ObjectNameFName && Candidate->GetArchetype() == ExpectedArchetype &&
					(Candidate->GetFlags() & SourceCreationFlagMask) == (CreationFlags & SourceCreationFlagMask);
			};
			auto RenameAside = [&](UObject* Candidate) -> bool
			{
				if (Candidate == nullptr || Candidate->GetOuter() == nullptr)
				{
					OutError = FString::Printf(TEXT("Cannot rename aside an inline UObject without a valid outer for '%s'."), *FullObjectPath);
					return false;
				}
				const FName PreviousName = MakeUniqueObjectName(Candidate->GetOuter(), Candidate->GetClass(),
					FName(*(ObjectName + TEXT("_PreviousImport"))));
				if (!Candidate->Rename(*PreviousName.ToString(), Candidate->GetOuter(), REN_DontCreateRedirectors | REN_NonTransactional))
				{
					OutError = FString::Printf(TEXT("Could not move incompatible previous inline UObject '%s' aside."), *Candidate->GetPathName());
					return false;
				}
				if (Candidate == Current) Current = nullptr;
				if (Candidate == Existing) Existing = nullptr;
				return true;
			};

			if (IsExactObject(Existing)) Current = Existing;
			if (Existing != nullptr && Existing != Current && !IsExactObject(Existing) && !RenameAside(Existing)) return false;
			if (Current != nullptr && Current->GetClass() == ObjectClass && Current->GetFName() == ObjectNameFName &&
				Current->GetArchetype() == ExpectedArchetype && Current->GetOuter() != Outer)
			{
				if (!bAllowReparent)
				{
					if (!RenameAside(Current)) return false;
				}
				else if (!Current->Rename(*ObjectName, Outer, REN_DontCreateRedirectors | REN_NonTransactional))
				{
					OutError = FString::Printf(TEXT("Could not reparent inline UObject '%s' to current exact outer '%s'."),
						*Current->GetPathName(), *Outer->GetPathName());
					return false;
				}
			}
			else if (Current != nullptr && !IsExactObject(Current))
			{
				if (Current->GetOuter() == Outer && Current->GetFName() == ObjectNameFName && !RenameAside(Current)) return false;
				Current = nullptr;
			}

			if (Current == nullptr && IsExactObject(Existing)) Current = Existing;
			if (Current == nullptr)
			{
				Current = NewObject<UObject>(Outer, ObjectClass, ObjectNameFName, CreationFlags, Archetype);
			}
			if (Current == nullptr || Current->GetClass() != ObjectClass || Current->GetOuter() != Outer ||
				Current->GetFName() != ObjectNameFName || Current->GetArchetype() != ExpectedArchetype)
			{
				OutError = FString::Printf(TEXT("Could not materialize exact inline UObject '%s' (expected class '%s', outer '%s', archetype '%s')."),
					*FullObjectPath, *ClassPath, *Outer->GetPathName(), *ExpectedArchetype->GetPathName());
				return false;
			}
			OutObject = Current;
			return true;
		}

		bool SyncInlineSourceCompilerObjects(FSourceBlueprintState& State, FString& OutError)
		{
			TArray<UTimelineTemplate*> SourceTimelines;
			TArray<UDynamicBlueprintBinding*> SourceBindings;
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
				if (!State.InlineSourceObjectPaths.Contains(FullPath)) continue;
				UObject* const* Object = State.ObjectsBySourcePath.Find(FullPath);
				if (Object == nullptr || *Object == nullptr || !(*Object)->IsValidLowLevel())
				{
					OutError = FString::Printf(TEXT("Exact inline compiler object '%s' is not materialized."), *FullPath);
					return false;
				}
				if (UTimelineTemplate* Timeline = Cast<UTimelineTemplate>(*Object))
				{
					SourceTimelines.Add(Timeline);
				}
				if (UDynamicBlueprintBinding* Binding = Cast<UDynamicBlueprintBinding>(*Object))
				{
					SourceBindings.Add(Binding);
				}
			}
			if (State.Blueprint == nullptr)
			{
				OutError = TEXT("Cannot assign source timeline templates to a null Blueprint.");
				return false;
			}
			State.Blueprint->Timelines = SourceTimelines;
			if (UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(State.Blueprint->GeneratedClass))
			{
				GeneratedClass->Timelines = SourceTimelines;
				GeneratedClass->DynamicBindingObjects = SourceBindings;
			}
			else if (SourceBindings.Num() > 0)
			{
				OutError = FString::Printf(TEXT("Blueprint '%s' has source dynamic bindings but no UBlueprintGeneratedClass."), *State.AssetName);
				return false;
			}
			return true;
		}

		bool RemapInlineSourceObjectsAfterCompile(FSourceBlueprintState& State, FString& OutError)
		{
			TArray<TSharedPtr<FJsonObject>> PendingRows;
			TSet<FString> RemappedPaths;
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				if (State.InlineSourceObjectPaths.Contains(NormalizeSourceObjectPath(State.PackagePath, ObjectPath))) PendingRows.Add(Row);
			}
			while (PendingRows.Num() > 0)
			{
				bool bMadeProgress = false;
				for (int32 Index = PendingRows.Num() - 1; Index >= 0; --Index)
				{
					const TSharedPtr<FJsonObject> Row = PendingRows[Index];
					FString ObjectPath, ObjectName, ClassPath, OuterPath, ArchetypePath, IgnoredError;
					bool bNullArchetype = false;
					int32 SourceTemplateIndex = 0;
					if (!ReadInlineSourceDescriptor(Row, State.PackagePath, ObjectPath, ObjectName, ClassPath, OuterPath,
						ArchetypePath, bNullArchetype, SourceTemplateIndex, OutError)) return false;
					if ((State.InlineSourceObjectPaths.Contains(OuterPath) && !RemappedPaths.Contains(OuterPath)) ||
						(!bNullArchetype && State.InlineSourceObjectPaths.Contains(ArchetypePath) && !RemappedPaths.Contains(ArchetypePath))) continue;
					UObject* InlineObject = nullptr;
					bool bPending = false;
					if (!ResolveInlineSourceObject(State, Row, true, InlineObject, bPending, OutError) || bPending) return false;
					const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
					State.ObjectsBySourcePath.Add(FullPath, InlineObject);
					RemappedPaths.Add(FullPath);
					PendingRows.RemoveAt(Index);
					bMadeProgress = true;
				}
				if (!bMadeProgress)
				{
					TArray<FString> UnresolvedPaths;
					for (const TSharedPtr<FJsonObject>& Row : PendingRows)
					{
						FString ObjectPath, ClassPath, LocalError;
						if (GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, LocalError)) UnresolvedPaths.Add(ObjectPath);
					}
					OutError = FString::Printf(TEXT("Could not remap nested inline UObjects to the current Blueprint class/CDO after compilation: %s."),
						*FString::Join(UnresolvedPaths, TEXT(", ")));
					return false;
				}
			}
			return SyncInlineSourceCompilerObjects(State, OutError);
		}

		bool CreateBlueprintShell(FSourceBlueprintState& State, FString& OutError)
		{
			if (!ReadRequiredString(State.Record, TEXT("packagePath"), State.PackagePath) ||
				!ReadRequiredString(State.Record, TEXT("assetName"), State.AssetName) ||
				!ReadRequiredString(State.Record, TEXT("objectPath"), State.ClassPath) ||
				!ReadRequiredString(State.Record, TEXT("sourceAssetKind"), State.SourceAssetKind))
			{
				OutError = TEXT("Normalized preLoad graph record lacks exact package, asset, class identity, or source asset kind.");
				return false;
			}
			const FString ExpectedClassPath = State.PackagePath + TEXT(".") + State.AssetName + TEXT("_C");
			FString GraphCompleteness;
			if (State.ClassPath != ExpectedClassPath)
			{
				OutError = FString::Printf(TEXT("Normalized source record '%s' class path '%s' does not match exact identity '%s'."), *State.AssetName, *State.ClassPath, *ExpectedClassPath);
				return false;
			}
			if (!State.Record->TryGetStringField(TEXT("graphCompleteness"), GraphCompleteness) || GraphCompleteness != TEXT("source_complete"))
			{
				OutError = FString::Printf(TEXT("Normalized source record '%s' is not source_complete (%s)."), *State.AssetName, *GraphCompleteness);
				return false;
			}
			const bool bWidget = State.SourceAssetKind == TEXT("WidgetBlueprint");
			const bool bActorBlueprint = State.SourceAssetKind == TEXT("ActorBlueprint");
			const bool bGenericBlueprint = State.SourceAssetKind == TEXT("Blueprint");
			const TSharedPtr<FJsonObject>* ClassDescriptor = nullptr;
			FString ParentClassPath;
			if (!State.Record->TryGetObjectField(TEXT("class"), ClassDescriptor) || ClassDescriptor == nullptr || !ClassDescriptor->IsValid() ||
				!ReadRequiredString(*ClassDescriptor, TEXT("superPath"), ParentClassPath))
			{
				OutError = FString::Printf(TEXT("Source Blueprint '%s' has no exact serialized parent class path."), *State.AssetName);
				return false;
			}
			UClass* ExpectedParent = FindObject<UClass>(nullptr, *ParentClassPath);
			if (ExpectedParent == nullptr) ExpectedParent = LoadObject<UClass>(nullptr, *ParentClassPath);
			// Inventory rows may label a function-library Blueprint generically. The exact
			// reflected parent is the source of truth for its Blueprint type.
			const bool bFunctionLibrary = State.SourceAssetKind == TEXT("BlueprintFunctionLibrary") ||
				(bGenericBlueprint && ExpectedParent != nullptr &&
					ExpectedParent->IsChildOf(UBlueprintFunctionLibrary::StaticClass()));
			if (!bWidget && !bFunctionLibrary && !bActorBlueprint && !bGenericBlueprint)
			{
				OutError = FString::Printf(TEXT("Source asset kind '%s' for '%s' is not an exact supported Blueprint, ActorBlueprint, BlueprintFunctionLibrary, or WidgetBlueprint."), *State.SourceAssetKind, *State.AssetName);
				return false;
			}
			const bool bParentCompatible = ExpectedParent != nullptr &&
				(bWidget ? ExpectedParent->IsChildOf(UUserWidget::StaticClass()) :
				bFunctionLibrary ? ExpectedParent->IsChildOf(UBlueprintFunctionLibrary::StaticClass()) :
				bActorBlueprint ? ExpectedParent->IsChildOf(AActor::StaticClass()) :
				(!ExpectedParent->IsChildOf(UUserWidget::StaticClass()) &&
				 !ExpectedParent->IsChildOf(UBlueprintFunctionLibrary::StaticClass())));
			if (!bParentCompatible)
			{
				OutError = FString::Printf(TEXT("Exact source parent '%s' for '%s' is unavailable or incompatible with source asset kind '%s'."),
					*ParentClassPath, *State.AssetName, *State.SourceAssetKind);
				return false;
			}

			// Clean up any stale Transient WidgetTree to prevent "Renaming an object on top of an existing object"
			if (UObject* StaleTransientTree = StaticFindObject(nullptr, GetTransientPackage(), TEXT("WidgetTree")))
			{
				StaleTransientTree->Rename(nullptr, GetTransientPackage(), REN_ForceNoResetLoaders | REN_NonTransactional);
			}

			if (bWidget)
			{
				// Check if already loaded in memory
				State.WidgetBlueprint = FindObject<UWidgetBlueprint>(nullptr, *(State.PackagePath + TEXT(".") + State.AssetName));
				if (State.WidgetBlueprint != nullptr)
				{
					State.Blueprint = State.WidgetBlueprint;
					State.WidgetTree = State.WidgetBlueprint->WidgetTree;
				}
				else
				{
					const FString Filename = FPackageName::LongPackageNameToFilename(State.PackagePath, FPackageName::GetAssetPackageExtension());
					UPackage* Package = CreatePackage(*State.PackagePath);
					if (Package == nullptr)
					{
						OutError = FString::Printf(TEXT("Could not create exact Blueprint package '%s'."), *State.PackagePath);
						return false;
					}
					Package->FullyLoad();
					// FullyLoad may have populated the package after the earlier global lookup.
					// Reuse an exact WidgetBlueprint and refuse name collisions instead of
					// deleting an existing package file or triggering CreateBlueprint's assert.
					State.WidgetBlueprint = FindObject<UWidgetBlueprint>(Package, *State.AssetName);
					if (State.WidgetBlueprint == nullptr)
					{
						UObject* ExistingAsset = StaticFindObject(nullptr, Package, *State.AssetName);
						if (ExistingAsset != nullptr)
						{
							const UBlueprint* ExistingBlueprint = Cast<UBlueprint>(ExistingAsset);
							const FString ExistingParentPath = ExistingBlueprint != nullptr && ExistingBlueprint->ParentClass != nullptr
								? ExistingBlueprint->ParentClass->GetPathName() : TEXT("<none>");
							OutError = FString::Printf(TEXT("Exact source WidgetBlueprint '%s.%s' with parent '%s' conflicts with existing asset class '%s' and parent '%s'; preserving the existing asset."),
								*State.PackagePath, *State.AssetName, *ParentClassPath, *ExistingAsset->GetClass()->GetPathName(), *ExistingParentPath);
							return false;
						}
						if (FPaths::FileExists(Filename))
						{
							OutError = FString::Printf(TEXT("Exact source WidgetBlueprint '%s.%s' with parent '%s' exists on disk but could not be loaded; preserving the existing asset."),
								*State.PackagePath, *State.AssetName, *ParentClassPath);
							return false;
						}
						UWidgetBlueprintFactory* Factory = NewObject<UWidgetBlueprintFactory>();
						Factory->ParentClass = ExpectedParent;
						State.WidgetBlueprint = Cast<UWidgetBlueprint>(Factory->FactoryCreateNew(
							UWidgetBlueprint::StaticClass(), Package, FName(*State.AssetName), RF_Public | RF_Standalone, nullptr, GWarn));
					}
					State.Blueprint = State.WidgetBlueprint;
					if (State.WidgetBlueprint != nullptr)
					{
						State.WidgetTree = State.WidgetBlueprint->WidgetTree;
					}
				}
				if (State.Blueprint == nullptr)
				{
					OutError = FString::Printf(TEXT("Failed to create or find WidgetBlueprint for '%s'."), *State.AssetName);
					return false;
				}
			}
			else
			{
				if (FPaths::FileExists(FPackageName::LongPackageNameToFilename(State.PackagePath, FPackageName::GetAssetPackageExtension())))
				{
					State.Blueprint = LoadObject<UBlueprint>(nullptr, *(State.PackagePath + TEXT(".") + State.AssetName));
				}
				if (State.Blueprint == nullptr)
				{
					UPackage* Package = CreatePackage(*State.PackagePath);
					if (Package == nullptr)
					{
						OutError = FString::Printf(TEXT("Could not create exact Blueprint package '%s'."), *State.PackagePath);
						return false;
					}
					Package->FullyLoad();
					State.Blueprint = FKismetEditorUtilities::CreateBlueprint(
						ExpectedParent, Package, FName(*State.AssetName),
						bFunctionLibrary ? BPTYPE_FunctionLibrary : BPTYPE_Normal,
						UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), FName(TEXT("PreLoadSourceBatch")));
				}
				if (State.Blueprint == nullptr)
				{
					OutError = FString::Printf(TEXT("Exact source factory failed for '%s'."), *State.AssetName);
					return false;
				}
			}
			if (State.Blueprint->ParentClass != ExpectedParent)
			{
				State.Blueprint->ParentClass = ExpectedParent;
				State.Blueprint->Modify();
				FKismetEditorUtilities::CompileBlueprint(State.Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
			}
			if (State.Blueprint->ParentClass != ExpectedParent)
			{
				OutError = FString::Printf(TEXT("Blueprint '%s' parent mismatch: source requires exact '%s', current parent is '%s'."),
					*State.AssetName, *ParentClassPath, State.Blueprint->ParentClass ? *State.Blueprint->ParentClass->GetPathName() : TEXT("null"));
				return false;
			}
			const EBlueprintType ExpectedBlueprintType = bFunctionLibrary ? BPTYPE_FunctionLibrary : BPTYPE_Normal;
			if (State.Blueprint->BlueprintType != ExpectedBlueprintType ||
				(bWidget && Cast<UWidgetBlueprint>(State.Blueprint) == nullptr) ||
				(!bWidget && Cast<UWidgetBlueprint>(State.Blueprint) != nullptr))
			{
				OutError = FString::Printf(TEXT("Blueprint '%s' does not retain the exact source asset kind '%s' (type %d)."),
					*State.AssetName, *State.SourceAssetKind, static_cast<int32>(State.Blueprint->BlueprintType));
				return false;
			}
			if (State.Blueprint->GeneratedClass == nullptr)
			{
				FKismetEditorUtilities::CompileBlueprint(State.Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
			}
			if (State.Blueprint->GeneratedClass == nullptr)
			{
				OutError = FString::Printf(TEXT("Generated class for '%s' is null."), *State.AssetName);
				return false;
			}
			State.Blueprint->Modify();
			State.ObjectsBySourcePath.Add(State.ClassPath, State.Blueprint->GeneratedClass);
			if (State.WidgetBlueprint)
			{
				if (State.WidgetBlueprint->WidgetTree == nullptr || State.WidgetBlueprint->WidgetTree->GetOuter() != State.WidgetBlueprint)
				{
					State.WidgetBlueprint->WidgetTree = NewObject<UWidgetTree>(State.WidgetBlueprint, TEXT("WidgetTree"), RF_Transactional);
				}
				State.WidgetTree = State.WidgetBlueprint->WidgetTree;
				State.WidgetTree->RootWidget = nullptr;
                // FullyLoad can discover an existing tree after the initial
                // in-memory lookup. Reset both paths before constructing exact
                // names. Move only direct children; keep each old child's own
                // slots/subobjects together instead of flattening their outers.
                TArray<UObject*> StaleChildren;
                ForEachObjectWithOuter(State.WidgetTree, [&StaleChildren](UObject* Child) { StaleChildren.Add(Child); }, false);
                for (UObject* StaleChild : StaleChildren)
                {
                    const FName AsideName = MakeUniqueObjectName(GetTransientPackage(), StaleChild->GetClass(), StaleChild->GetFName());
                    if (!StaleChild->Rename(*AsideName.ToString(), GetTransientPackage(),
                        REN_ForceNoResetLoaders | REN_DontCreateRedirectors | REN_NonTransactional))
                    {
                        OutError = FString::Printf(TEXT("Could not clear stale WidgetTree child '%s' before source reimport."), *StaleChild->GetPathName());
                        return false;
                    }
                }
				if (State.WidgetTree == nullptr)
				{
					OutError = FString::Printf(TEXT("WidgetBlueprint '%s' has no source WidgetTree."), *State.AssetName);
					return false;
				}
				if (UWidgetBlueprintGeneratedClass* WidgetClass = Cast<UWidgetBlueprintGeneratedClass>(State.Blueprint->GeneratedClass))
				{
					WidgetClass->SetWidgetTreeArchetype(nullptr);
				}
				State.ObjectsBySourcePath.Add(State.PackagePath + TEXT(".") + State.AssetName + TEXT("_C.WidgetTree"), State.WidgetTree);
			}
			return true;
		}

		bool GetWidgetTreeSourceRows(FSourceBlueprintState& State, TArray<TSharedPtr<FJsonObject>>& OutRows, FString& OutRootPath, FString& OutError)
		{
			const TSharedPtr<FJsonObject>* WidgetTreeRecord = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* SourceRows = nullptr;
			if (!State.Record->TryGetObjectField(TEXT("widgetTree"), WidgetTreeRecord) || WidgetTreeRecord == nullptr || !WidgetTreeRecord->IsValid() ||
				!(*WidgetTreeRecord)->TryGetArrayField(TEXT("sourceObjects"), SourceRows) || SourceRows == nullptr ||
				!(*WidgetTreeRecord)->TryGetStringField(TEXT("rootWidgetPath"), OutRootPath) || OutRootPath.IsEmpty() ||
				([&]() { bool bResolved = false; return !(*WidgetTreeRecord)->TryGetBoolField(TEXT("treeReferencesResolve"), bResolved) || !bResolved; })())
			{
				OutError = FString::Printf(TEXT("WidgetBlueprint '%s' has no fully resolved source WidgetTree objects."), *State.AssetName);
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Value : *SourceRows)
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				if (!Value.IsValid() || !Value->TryGetObject(Row) || Row == nullptr || !Row->IsValid())
				{
					OutError = FString::Printf(TEXT("WidgetBlueprint '%s' has a malformed WidgetTree source export."), *State.AssetName);
					return false;
				}
				OutRows.Add(*Row);
			}
			return true;
		}

		bool CreateWidgetTreeObjects(FSourceBlueprintState& State, FString& OutError)
		{
			TArray<TSharedPtr<FJsonObject>> Rows;
			FString RootPath;
			if (!GetWidgetTreeSourceRows(State, Rows, RootPath, OutError)) return false;
			for (const TSharedPtr<FJsonObject>& Row : Rows)
			{
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
				if (ClassPath == TEXT("/Script/UMG.WidgetTree"))
				{
					State.ObjectsBySourcePath.Add(FullPath, State.WidgetTree);
					State.RowsBySourcePath.Add(FullPath, Row);
					continue;
				}
				if (ClassPath.EndsWith(TEXT("Slot"))) continue;
				UClass* WidgetClass = LoadObject<UClass>(nullptr, *ClassPath);
				if (WidgetClass == nullptr || !WidgetClass->IsChildOf(UWidget::StaticClass()))
				{
					OutError = FString::Printf(TEXT("Exact WidgetTree class '%s' is unavailable or is not UWidget."), *ClassPath);
					return false;
				}
				const FName WidgetName(*SourceObjectLeaf(ObjectPath));
				UWidget* Widget = State.WidgetTree->ConstructWidget<UWidget>(WidgetClass, WidgetName);
				if (Widget == nullptr || Widget->GetClass() != WidgetClass)
				{
					OutError = FString::Printf(TEXT("WidgetTree failed to construct exact object '%s' of '%s'."), *FullPath, *ClassPath);
					return false;
				}
				Widget->bIsVariable = true;
				State.ObjectsBySourcePath.Add(FullPath, Widget);
				State.RowsBySourcePath.Add(FullPath, Row);
			}
			for (const TSharedPtr<FJsonObject>& PanelRow : Rows)
			{
				FString PanelPath, PanelClassPath;
				if (!GetSourceObjectPathAndClass(PanelRow, PanelPath, PanelClassPath, OutError)) return false;
				UObject* const* PanelObject = State.ObjectsBySourcePath.Find(NormalizeSourceObjectPath(State.PackagePath, PanelPath));
				UPanelWidget* Panel = PanelObject ? Cast<UPanelWidget>(*PanelObject) : nullptr;
				if (Panel == nullptr) continue;
				TSharedPtr<FJsonObject> SlotsRecord;
				if (!FindSourceProperty(PanelRow, TEXT("Slots"), SlotsRecord, OutError))
				{
					if (OutError.Contains(TEXT("Required exact source property 'Slots' is absent"))) { OutError.Empty(); continue; }
					return false;
				}
				const TArray<TSharedPtr<FJsonValue>>* SlotReferences = nullptr;
				TSharedPtr<FJsonValue> SlotValue = SlotsRecord->TryGetField(TEXT("value"));
				if (!SlotValue.IsValid() || !SlotValue->TryGetArray(SlotReferences) || SlotReferences == nullptr)
				{
					OutError = FString::Printf(TEXT("Source panel '%s' Slots field is not an array."), *Panel->GetPathName());
					return false;
				}
				for (int32 Index = 0; Index < SlotReferences->Num(); ++Index)
				{
					const TSharedPtr<FJsonObject>* SlotReferenceRow = nullptr;
					FString SlotRelativePath;
					bool bNull = false;
					if (!(*SlotReferences)[Index].IsValid() || !(*SlotReferences)[Index]->TryGetObject(SlotReferenceRow) || SlotReferenceRow == nullptr || !SlotReferenceRow->IsValid() ||
						!ReadObjectReference((*SlotReferenceRow)->TryGetField(TEXT("value")), SlotRelativePath, bNull, OutError) || bNull)
					{
						if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Source panel '%s' has an unresolved slot at %d."), *Panel->GetPathName(), Index);
						return false;
					}
					const FString SlotFullPath = NormalizeSourceObjectPath(State.PackagePath, SlotRelativePath);
					TSharedPtr<FJsonObject> SlotRow = State.RowsBySourcePath.FindRef(SlotFullPath);
					if (!SlotRow.IsValid())
					{
						OutError = FString::Printf(TEXT("Source panel '%s' references unknown exact slot '%s'."), *Panel->GetPathName(), *SlotFullPath);
						return false;
					}
					TSharedPtr<FJsonObject> ContentRecord;
					if (!FindSourceProperty(SlotRow, TEXT("Content"), ContentRecord, OutError)) return false;
					FString ContentRelativePath;
					bool bContentNull = false;
					if (!ReadObjectReference(ContentRecord->TryGetField(TEXT("value")), ContentRelativePath, bContentNull, OutError) || bContentNull)
					{
						if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Source slot '%s' has a null Content widget."), *SlotFullPath);
						return false;
					}
					const FString ContentFullPath = NormalizeSourceObjectPath(State.PackagePath, ContentRelativePath);
					UObject* const* ContentObject = State.ObjectsBySourcePath.Find(ContentFullPath);
					UWidget* ContentWidget = ContentObject ? Cast<UWidget>(*ContentObject) : nullptr;
					if (ContentWidget == nullptr)
					{
						OutError = FString::Printf(TEXT("Source slot '%s' Content reference '%s' did not resolve to a widget."), *SlotFullPath, *ContentFullPath);
						return false;
					}
					UPanelSlot* Slot = Panel->InsertChildAt(Index, ContentWidget);
					FString ExpectedSlotClass;
					FString SlotObjectPath;
					if (!GetSourceObjectPathAndClass(SlotRow, SlotObjectPath, ExpectedSlotClass, OutError) ||
						Slot == nullptr || Slot->GetClass()->GetPathName() != ExpectedSlotClass)
					{
						OutError = FString::Printf(TEXT("Panel '%s' could not create exact source slot class '%s' at index %d."),
							*Panel->GetPathName(), *ExpectedSlotClass, Index);
						return false;
					}
					const FName SlotName(*SourceObjectLeaf(SlotObjectPath));
					if (Slot->GetFName() != SlotName &&
                        (!Slot->Rename(*SlotName.ToString(), Panel, REN_Test) ||
                         !Slot->Rename(*SlotName.ToString(), Panel, REN_DontCreateRedirectors | REN_NonTransactional)))
					{
						OutError = FString::Printf(TEXT("Could not preserve exact source slot name '%s'."), *SlotName.ToString());
						return false;
					}
					State.ObjectsBySourcePath.Add(SlotFullPath, Slot);
					State.RowsBySourcePath.Add(SlotFullPath, SlotRow);
				}
			}
			const FString RootFullPath = NormalizeSourceObjectPath(State.PackagePath, RootPath);
			UObject* const* RootObject = State.ObjectsBySourcePath.Find(RootFullPath);
			UWidget* RootWidget = RootObject ? Cast<UWidget>(*RootObject) : nullptr;
			if (RootWidget == nullptr)
			{
				OutError = FString::Printf(TEXT("WidgetTree '%s' root '%s' is not a created source widget."), *State.WidgetTree->GetPathName(), *RootFullPath);
				return false;
			}
			State.WidgetTree->RootWidget = RootWidget;
			TArray<UWidget*> ReachableWidgets;
			State.WidgetTree->GetAllWidgets(ReachableWidgets);
			if (UCanvasPanel* RootCanvas = Cast<UCanvasPanel>(RootWidget))
			{
				for (const TPair<FString, UObject*>& Pair : State.ObjectsBySourcePath)
				{
					if (UWidget* Widget = Cast<UWidget>(Pair.Value))
					{
						if (Widget != RootWidget && !ReachableWidgets.Contains(Widget))
						{
							UE_LOG(LogTemp, Warning, TEXT("Widget '%s' in '%s' was not connected to RootWidget hierarchy; attaching to RootCanvas as fallback."), *Widget->GetName(), *State.AssetName);
							RootCanvas->AddChildToCanvas(Widget);
						}
					}
				}
			}
			return true;
		}

		bool CreateBlueprintSourceObjects(FSourceBlueprintState& State, FString& OutError)
		{
            bool bRowsSucceeded = true;
			const bool bActorParent = State.Blueprint != nullptr && State.Blueprint->ParentClass != nullptr &&
				State.Blueprint->ParentClass->IsChildOf(AActor::StaticClass());
			TArray<TSharedPtr<FJsonObject>> PendingInlineRows;
			State.InlineSourceObjectPaths.Empty();
			if (State.Blueprint != nullptr) State.Blueprint->Timelines.Reset();
			if (UBlueprintGeneratedClass* GeneratedClass = State.Blueprint ? Cast<UBlueprintGeneratedClass>(State.Blueprint->GeneratedClass) : nullptr)
			{
				GeneratedClass->DynamicBindingObjects.Reset();
			}
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
                const auto ApplyOneSourceRow = [&]() -> bool
                {
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
				if (ClassPath == TEXT("/Script/Engine.BlueprintGeneratedClass"))
				{
					State.ObjectsBySourcePath.Add(FullPath, State.Blueprint->GeneratedClass);
					State.RowsBySourcePath.Add(FullPath, Row);
					return true;
				}
				if (ClassPath == State.AssetName + TEXT("_C"))
				{
					State.ObjectsBySourcePath.Add(FullPath, State.Blueprint->GeneratedClass->GetDefaultObject());
					State.RowsBySourcePath.Add(FullPath, Row);
					return true;
				}
				if (ClassPath == TEXT("/Script/Engine.SimpleConstructionScript"))
				{
					if (!bActorParent)
					{
						OutError = FString::Printf(TEXT("Source class '%s' has an SCS but its exact parent '%s' is not an Actor."),
							*State.ClassPath, State.Blueprint->ParentClass ? *State.Blueprint->ParentClass->GetPathName() : TEXT("null"));
						return false;
					}
					if (State.Blueprint->SimpleConstructionScript != nullptr)
					{
						USimpleConstructionScript* OldSCS = State.Blueprint->SimpleConstructionScript;
						const FName OldSCSName = MakeUniqueObjectName(State.Blueprint->GeneratedClass,
							USimpleConstructionScript::StaticClass(), TEXT("SimpleConstructionScript_PreviousImport"));
						OldSCS->Rename(*OldSCSName.ToString(), State.Blueprint->GeneratedClass, REN_DontCreateRedirectors | REN_NonTransactional);
					}
					USimpleConstructionScript* SCS = NewObject<USimpleConstructionScript>(State.Blueprint->GeneratedClass,
						FName(*SourceObjectLeaf(ObjectPath)), RF_Transactional);
					if (SCS == nullptr)
					{
						OutError = FString::Printf(TEXT("Could not create exact SimpleConstructionScript object '%s'."), *FullPath);
						return false;
					}
					UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(State.Blueprint->GeneratedClass);
					if (GeneratedClass == nullptr)
					{
						OutError = FString::Printf(TEXT("Actor Blueprint '%s' generated class is not a UBlueprintGeneratedClass."), *State.AssetName);
						return false;
					}
					State.Blueprint->SimpleConstructionScript = SCS;
					GeneratedClass->SimpleConstructionScript = SCS;
					State.ObjectsBySourcePath.Add(FullPath, SCS);
					State.RowsBySourcePath.Add(FullPath, Row);
					return true;
				}
				if (ClassPath == TEXT("/Script/Engine.InheritableComponentHandler"))
				{
					if (!bActorParent)
					{
						OutError = FString::Printf(TEXT("Source class '%s' has an InheritableComponentHandler but its exact parent is not an Actor."), *State.ClassPath);
						return false;
					}
					UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(State.Blueprint->GeneratedClass);
					const FName HandlerName(*SourceObjectLeaf(ObjectPath));
					const FString ExpectedOuterPath = GeneratedClass ? GeneratedClass->GetPathName() : FString();
					FString ExpectedRuntimePath = ExpectedOuterPath;
					if (GeneratedClass != nullptr)
					{
						ExpectedRuntimePath.AppendChar(SUBOBJECT_DELIMITER_CHAR);
						ExpectedRuntimePath += HandlerName.ToString();
					}
					UInheritableComponentHandler* Handler = GeneratedClass ? GeneratedClass->InheritableComponentHandler : nullptr;
					if (GeneratedClass != nullptr && Handler == nullptr)
					{
						if (UObject* ExistingNamedObject = FindObjectFast<UObject>(GeneratedClass, HandlerName))
						{
							Handler = Cast<UInheritableComponentHandler>(ExistingNamedObject);
							if (Handler == nullptr)
							{
								OutError = FString::Printf(TEXT("Exact source InheritableComponentHandler name '%s' is occupied by wrong class '%s' under '%s'."),
									*HandlerName.ToString(), *ExistingNamedObject->GetClass()->GetPathName(), *GeneratedClass->GetPathName());
								return false;
							}
						}
						else
						{
							Handler = NewObject<UInheritableComponentHandler>(GeneratedClass, HandlerName, RF_Transactional);
						}
						if (Handler != nullptr) GeneratedClass->InheritableComponentHandler = Handler;
					}
					const bool bExactSourceIdentity = GeneratedClass != nullptr &&
						SourceOuterObjectPath(FullPath) == ExpectedOuterPath &&
						SourceObjectLeaf(FullPath) == HandlerName.ToString();
					if (!bExactSourceIdentity || Handler == nullptr || Handler->GetClass()->GetPathName() != ClassPath ||
						Handler->GetOuter() != GeneratedClass || Handler->GetFName() != HandlerName ||
						Handler->GetPathName() != ExpectedRuntimePath)
					{
						OutError = FString::Printf(TEXT("Could not materialize exact source InheritableComponentHandler: source '%s', expected runtime path '%s', actual path '%s', actual class '%s', actual outer '%s', actual leaf '%s'."),
							*FullPath, *ExpectedRuntimePath,
							Handler ? *Handler->GetPathName() : TEXT("null"),
							Handler ? *Handler->GetClass()->GetPathName() : TEXT("null"),
							Handler && Handler->GetOuter() ? *Handler->GetOuter()->GetPathName() : TEXT("null"),
							Handler ? *Handler->GetName() : TEXT("null"));
						return false;
					}
					State.ObjectsBySourcePath.Add(FullPath, Handler);
					State.RowsBySourcePath.Add(FullPath, Row);
					return true;
				}
				if (ClassPath == TEXT("/Script/Engine.SCS_Node"))
				{
					if (!bActorParent)
					{
						OutError = FString::Printf(TEXT("Source class '%s' has an SCS node but its exact parent is not an Actor."), *State.ClassPath);
						return false;
					}
					return true;
				}
				UClass* ObjectClass = LoadObject<UClass>(nullptr, *ClassPath);
				if (ObjectClass == nullptr)
				{
					OutError = FString::Printf(TEXT("Exact source object class '%s' for '%s' is unavailable."), *ClassPath, *State.AssetName);
					return false;
				}
				if (!ObjectClass->IsChildOf(UActorComponent::StaticClass()))
				{
					FString InlineObjectPath, InlineObjectName, InlineClassPath, InlineOuterPath, InlineArchetypePath;
					bool bNullArchetype = false;
					int32 SourceTemplateIndex = 0;
					if (!ReadInlineSourceDescriptor(Row, State.PackagePath, InlineObjectPath, InlineObjectName, InlineClassPath,
						InlineOuterPath, InlineArchetypePath, bNullArchetype, SourceTemplateIndex, OutError)) return false;
					State.InlineSourceObjectPaths.Add(FullPath);
					PendingInlineRows.Add(Row);
					return true;
				}
				if (!bActorParent)
				{
					OutError = FString::Printf(TEXT("Source component '%s' belongs to class '%s' whose exact parent is not an Actor."), *FullPath, *State.ClassPath);
					return false;
				}
				const FName TemplateName(*SourceObjectLeaf(ObjectPath));
				EObjectFlags ComponentCreationFlags = RF_NoFlags;
				if (!ReadInlineSourceCreationFlags(Row, ComponentCreationFlags, OutError)) return false;
				if (UObject* ExistingTemplate = FindObjectFast<UObject>(State.Blueprint->GeneratedClass, TemplateName))
				{
					const FName PreviousName = MakeUniqueObjectName(State.Blueprint->GeneratedClass, ExistingTemplate->GetClass(),
						FName(*(TemplateName.ToString() + TEXT("_PreviousImport"))));
					ExistingTemplate->Rename(*PreviousName.ToString(), State.Blueprint->GeneratedClass, REN_DontCreateRedirectors | REN_NonTransactional);
				}
				UActorComponent* ComponentTemplate = NewObject<UActorComponent>(State.Blueprint->GeneratedClass,
					ObjectClass, TemplateName, ComponentCreationFlags);
				if (ComponentTemplate == nullptr || ComponentTemplate->GetClass() != ObjectClass)
				{
					OutError = FString::Printf(TEXT("Could not create exact component template '%s'."), *FullPath);
					return false;
				}
				State.ObjectsBySourcePath.Add(FullPath, ComponentTemplate);
				State.RowsBySourcePath.Add(FullPath, Row);
			
                    return true;
                };
                if (!ApplyOneSourceRow())
                {
                    if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(State.ClassPath, TEXT("source_object"), OutError);
                    bRowsSucceeded = false;
                }
            }
			while (PendingInlineRows.Num() > 0)
			{
				bool bMadeProgress = false;
				for (int32 Index = PendingInlineRows.Num() - 1; Index >= 0; --Index)
				{
					const TSharedPtr<FJsonObject> Row = PendingInlineRows[Index];
					UObject* InlineObject = nullptr;
					bool bPending = false;
					if (!ResolveInlineSourceObject(State, Row, false, InlineObject, bPending, OutError))
                    {
                        if (!VotVImportDiagnostics::IsCollecting()) return false;
                        VotVImportDiagnostics::Add(State.ClassPath, TEXT("inline_object"), OutError);
                        bRowsSucceeded = false;
                        PendingInlineRows.RemoveAt(Index);
                        bMadeProgress = true;
                        continue;
                    }
					if (bPending) continue;
					FString ObjectPath, ClassPath;
					if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
					const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
					State.ObjectsBySourcePath.Add(FullPath, InlineObject);
					State.RowsBySourcePath.Add(FullPath, Row);
					PendingInlineRows.RemoveAt(Index);
					bMadeProgress = true;
				}
				if (!bMadeProgress)
				{
					TArray<FString> UnresolvedPaths;
					for (const TSharedPtr<FJsonObject>& Row : PendingInlineRows)
					{
						FString ObjectPath, ClassPath, IgnoredError;
						if (GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, IgnoredError)) UnresolvedPaths.Add(ObjectPath);
					}
					OutError = FString::Printf(TEXT("Inline UObject outer/archetype dependency cycle or unresolved exact reference: %s."), *FString::Join(UnresolvedPaths, TEXT(", ")));
					if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(State.ClassPath, TEXT("inline_object_dependencies"), OutError);
                    bRowsSucceeded = false;
                    break;
				}
			}
			if (!SyncInlineSourceCompilerObjects(State, OutError))
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(State.ClassPath, TEXT("inline_compiler_objects"), OutError);
                bRowsSucceeded = false;
            }
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
                const auto ApplyOneSourceRow = [&]() -> bool
                {
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				if (ClassPath != TEXT("/Script/Engine.SCS_Node")) return true;
				TSharedPtr<FJsonObject> SCSRecord;
				if (!FindSourceProperty(Row, TEXT("ComponentClass"), SCSRecord, OutError)) return false;
				FString ComponentClassPath;
				bool bNull = false;
				if (!ReadObjectReference(SCSRecord->TryGetField(TEXT("value")), ComponentClassPath, bNull, OutError) || bNull)
				{
					OutError = TEXT("Source SCS node has no exact component class reference.");
					return false;
				}
				UClass* ComponentClass = LoadObject<UClass>(nullptr, *ComponentClassPath);
				TSharedPtr<FJsonObject> TemplateRecord;
				if (ComponentClass == nullptr || !FindSourceProperty(Row, TEXT("ComponentTemplate"), TemplateRecord, OutError)) return false;
				FString TemplatePath;
				if (!ReadObjectReference(TemplateRecord->TryGetField(TEXT("value")), TemplatePath, bNull, OutError) || bNull) return false;
				const FString FullTemplatePath = NormalizeSourceObjectPath(State.PackagePath, TemplatePath);
				UObject* const* TemplateObject = State.ObjectsBySourcePath.Find(FullTemplatePath);
				UActorComponent* Template = TemplateObject ? Cast<UActorComponent>(*TemplateObject) : nullptr;
				if (Template == nullptr || Template->GetClass() != ComponentClass)
				{
					OutError = FString::Printf(TEXT("SCS node '%s' has no exact matching component template '%s'."), *ObjectPath, *FullTemplatePath);
					return false;
				}
				USimpleConstructionScript* SCS = State.Blueprint->SimpleConstructionScript;
				if (SCS == nullptr)
				{
					OutError = FString::Printf(TEXT("Actor Blueprint '%s' has no source SimpleConstructionScript for '%s'."), *State.AssetName, *ObjectPath);
					return false;
				}
				USCS_Node* Node = NewObject<USCS_Node>(SCS, FName(*SourceObjectLeaf(ObjectPath)), RF_Transactional);
				if (Node == nullptr)
				{
					OutError = FString::Printf(TEXT("Could not create exact SCS node '%s'."), *ObjectPath);
					return false;
				}
				Node->ComponentClass = ComponentClass;
				Node->ComponentTemplate = Template;
				State.ObjectsBySourcePath.Add(NormalizeSourceObjectPath(State.PackagePath, ObjectPath), Node);
				State.RowsBySourcePath.Add(NormalizeSourceObjectPath(State.PackagePath, ObjectPath), Row);
			
                    return true;
                };
                if (!ApplyOneSourceRow())
                {
                    if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(State.ClassPath, TEXT("source_object"), OutError);
                    bRowsSucceeded = false;
                }
            }
			return bRowsSucceeded;
		}

		bool CreateSharedSourceObjects(FSourceBlueprintState& State, FString& OutError)
		{
            bool bRowsSucceeded = true;
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
                const auto ApplyOneSourceRow = [&]() -> bool
                {
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
				if (State.InlineSourceObjectPaths.Contains(FullPath)) return true;
				if (State.ObjectsBySourcePath.Contains(FullPath)) return true;
				if (ObjectPath.Contains(TEXT("Default__")) || ObjectPath.Contains(TEXT("ExecuteUbergraph_")) ||
					ClassPath == TEXT("/Script/Engine.BlueprintGeneratedClass") ||
					ClassPath == TEXT("/Script/UMG.WidgetBlueprintGeneratedClass") || ClassPath.EndsWith(TEXT("_C"))) return true;
				if (ClassPath == TEXT("/Script/Engine.SimpleConstructionScript") || ClassPath == TEXT("/Script/Engine.SCS_Node") ||
					(ClassPath.StartsWith(TEXT("/Script/Engine.")) && ClassPath.EndsWith(TEXT("Component"))) ||
					ClassPath == TEXT("/Script/UMG.WidgetTree") ||
					(ClassPath.StartsWith(TEXT("/Script/UMG.")) && ClassPath.EndsWith(TEXT("Slot")))) return true;
				if (ClassPath.StartsWith(TEXT("/Script/UMG.")) || ClassPath == TEXT("/Script/Engine.ComponentDelegateBinding")) return true;
				if (ClassPath == TEXT("/Script/Engine.ComponentDelegateBinding"))
				{
					UClass* BindingClass = LoadObject<UClass>(nullptr, *ClassPath);
					UObject* Binding = BindingClass ? NewObject<UObject>(State.Blueprint->GeneratedClass, BindingClass,
						FName(*SourceObjectLeaf(ObjectPath)), RF_Public | RF_Transactional) : nullptr;
					if (Binding == nullptr)
					{
						OutError = FString::Printf(TEXT("Could not create exact dynamic binding object '%s'."), *FullPath);
						return false;
					}
					State.ObjectsBySourcePath.Add(FullPath, Binding);
					State.RowsBySourcePath.Add(FullPath, Row);
					return true;
				}
				OutError = FString::Printf(TEXT("Unclassified source object '%s' of exact class '%s'."), *FullPath, *ClassPath);
				return false;
			
                    return true;
                };
                if (!ApplyOneSourceRow())
                {
                    if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(State.ClassPath, TEXT("shared_source_object"), OutError);
                    bRowsSucceeded = false;
                }
            }
			return bRowsSucceeded;
		}

		bool CreatePanelSlotsAndWidgetTrees(FSourceBlueprintState& State, FString& OutError)
		{
			if (!State.WidgetBlueprint) return true;
			if (!CreateWidgetTreeObjects(State, OutError)) return false;
			TMap<FString, TSharedPtr<FJsonObject>> WidgetRowsByPath;
			const TSharedPtr<FJsonObject>* WidgetTreeRecord = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
			State.Record->TryGetObjectField(TEXT("widgetTree"), WidgetTreeRecord);
			(*WidgetTreeRecord)->TryGetArrayField(TEXT("sourceObjects"), Rows);
			for (const TSharedPtr<FJsonValue>& Value : *Rows)
		{
			const TSharedPtr<FJsonObject>* Row = nullptr;
			if (!Value->TryGetObject(Row)) return false;
			FString Path, ClassPath;
			if (!GetSourceObjectPathAndClass(*Row, Path, ClassPath, OutError)) return false;
			if (!ClassPath.EndsWith(TEXT("Slot"))) continue;
			const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, Path);
			WidgetRowsByPath.Add(FullPath, *Row);
		}
		for (const TPair<FString, TSharedPtr<FJsonObject>>& Pair : WidgetRowsByPath)
		{
			if (!State.ObjectsBySourcePath.Contains(Pair.Key))
			{
				OutError = FString::Printf(TEXT("Source WidgetTree slot '%s' was not created through its exact parent panel."), *Pair.Key);
				return false;
			}
		}
		return true;
		}

		bool JsonObjectReferencesInlineSourceObject(const TSharedPtr<FJsonObject>& Json,
			const FString& PackagePath, const TSet<FString>& InlinePaths)
		{
			if (!Json.IsValid()) return false;
			FString Status, ObjectPath;
			if (Json->TryGetStringField(TEXT("status"), Status) && Status == TEXT("resolved") &&
				Json->TryGetStringField(TEXT("objectPath"), ObjectPath) &&
				InlinePaths.Contains(NormalizeSourceObjectPath(PackagePath, ObjectPath))) return true;
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Json->Values)
			{
				if (!Field.Value.IsValid()) continue;
				const TSharedPtr<FJsonObject>* NestedObject = nullptr;
				if (Field.Value->TryGetObject(NestedObject) && NestedObject != nullptr && NestedObject->IsValid() &&
					JsonObjectReferencesInlineSourceObject(*NestedObject, PackagePath, InlinePaths)) return true;
				const TArray<TSharedPtr<FJsonValue>>* NestedArray = nullptr;
				if (Field.Value->TryGetArray(NestedArray) && NestedArray != nullptr)
				{
					for (const TSharedPtr<FJsonValue>& Item : *NestedArray)
					{
						const TSharedPtr<FJsonObject>* ItemObject = nullptr;
						if (Item.IsValid() && Item->TryGetObject(ItemObject) && ItemObject != nullptr && ItemObject->IsValid() &&
							JsonObjectReferencesInlineSourceObject(*ItemObject, PackagePath, InlinePaths)) return true;
					}
				}
			}
			return false;
		}

		bool ApplySourceObjectProperties(FSourceBlueprintState& State, bool bAfterGraphCompile, FString& OutError)
		{
            bool bRowsSucceeded = true;
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
                const auto ApplyOneSourceRow = [&]() -> bool
                {
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
				if (ClassPath == TEXT("/Script/Engine.BlueprintGeneratedClass") ||
					ClassPath == TEXT("/Script/UMG.WidgetBlueprintGeneratedClass") ||
					ClassPath == TEXT("/Script/Engine.ComponentDelegateBinding")) return true;
				const bool bIsInlineObject = State.InlineSourceObjectPaths.Contains(FullPath);
				const bool bReferencesInlineObject = JsonObjectReferencesInlineSourceObject(Row, State.PackagePath, State.InlineSourceObjectPaths);
				const bool bIsPostCompileTarget = ObjectPath.Contains(TEXT("Default__")) ||
					(bAfterGraphCompile && (bIsInlineObject || bReferencesInlineObject));
				if (bAfterGraphCompile != bIsPostCompileTarget) return true;
				UObject* const* TargetObject = State.ObjectsBySourcePath.Find(FullPath);
				UObject* Target = TargetObject ? *TargetObject : nullptr;
				if (Target == nullptr && ClassPath == TEXT("/Script/UMG.WidgetTree")) Target = State.WidgetTree;
				if (Target == nullptr || !Target->IsValidLowLevel())
				{
					if (!bAfterGraphCompile)
					{
						OutError = FString::Printf(TEXT("Exact source object '%s' was not created before property import."), *FullPath);
						return false;
					}
					return true;
				}
				const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
				if (!GetSourceProperties(Row, Properties, OutError)) return false;
				const bool bWidgetObject = State.WidgetBlueprint && Target->IsA<UWidget>();
				if (!ApplySourcePropertyRows(Target, *Properties, State.PackagePath, State.ObjectsBySourcePath,
					bWidgetObject, OutError, bIsInlineObject))
				{
					OutError = FString::Printf(TEXT("Source object '%s': %s"), *FullPath, *OutError);
					return false;
				}
			
                    return true;
                };
                if (!ApplyOneSourceRow())
                {
                    if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(State.ClassPath, TEXT("source_object_properties"), OutError);
                    bRowsSucceeded = false;
                }
            }
			return bRowsSucceeded;
		}

		bool VerifyWidgetTree(FSourceBlueprintState& State, FString& OutError)
		{
			if (!State.WidgetBlueprint) return true;
			const TSharedPtr<FJsonObject>* WidgetTreeRecord = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
			double ExpectedCount = 0.0;
			if (!State.Record->TryGetObjectField(TEXT("widgetTree"), WidgetTreeRecord) || WidgetTreeRecord == nullptr || !WidgetTreeRecord->IsValid() ||
				!(*WidgetTreeRecord)->TryGetArrayField(TEXT("sourceObjects"), Rows) || Rows == nullptr ||
				!(*WidgetTreeRecord)->TryGetNumberField(TEXT("sourceWidgetAndSlotObjectCount"), ExpectedCount))
			{
				OutError = FString::Printf(TEXT("'%s' WidgetTree has no exact source count for final validation."), *State.AssetName);
				return false;
			}
			if (!FMath::IsFinite(ExpectedCount) || ExpectedCount < 0.0 || ExpectedCount != FMath::FloorToDouble(ExpectedCount))
			{
				OutError = FString::Printf(TEXT("'%s' WidgetTree has an invalid source widget/slot count."), *State.AssetName);
				return false;
			}
			int32 ExpectedWidgetCount = 0;
			int32 ExpectedSlotCount = 0;
			int32 MappedSlotCount = 0;
			TSet<UWidget*> SourceWidgets;
			for (const TSharedPtr<FJsonValue>& Value : *Rows)
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				FString Path, ClassPath;
				if (!Value.IsValid() || !Value->TryGetObject(Row) || Row == nullptr || !Row->IsValid() ||
					!GetSourceObjectPathAndClass(*Row, Path, ClassPath, OutError)) return false;
				if (ClassPath == TEXT("/Script/UMG.WidgetTree")) continue;
				UClass* SourceClass = LoadObject<UClass>(nullptr, *ClassPath);
				if (SourceClass == nullptr)
				{
					OutError = FString::Printf(TEXT("Exact WidgetTree source class '%s' is unavailable."), *ClassPath);
					return false;
				}
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, Path);
				UObject* const* SourceObject = State.ObjectsBySourcePath.Find(FullPath);
				if (SourceClass->IsChildOf(UWidget::StaticClass()))
				{
					UWidget* Widget = SourceObject ? Cast<UWidget>(*SourceObject) : nullptr;
					if (Widget == nullptr || Widget->GetClass() != SourceClass)
					{
						OutError = FString::Printf(TEXT("Source widget '%s' is absent or has the wrong exact class '%s'."), *FullPath, *ClassPath);
						return false;
					}
					++ExpectedWidgetCount;
					SourceWidgets.Add(Widget);
				}
				else if (SourceClass->IsChildOf(UPanelSlot::StaticClass()))
				{
					UPanelSlot* Slot = SourceObject ? Cast<UPanelSlot>(*SourceObject) : nullptr;
					if (Slot == nullptr || Slot->GetClass() != SourceClass)
					{
						OutError = FString::Printf(TEXT("Source slot '%s' is absent or has the wrong exact class '%s'."), *FullPath, *ClassPath);
						return false;
					}
					++ExpectedSlotCount;
					++MappedSlotCount;
				}
				else
				{
					OutError = FString::Printf(TEXT("WidgetTree row '%s' is neither UWidget nor UPanelSlot nor the exact WidgetTree object."), *FullPath);
					return false;
				}
			}
			const int32 ActualCount = ExpectedWidgetCount + ExpectedSlotCount;
			if (ActualCount != static_cast<int32>(ExpectedCount) || MappedSlotCount != ExpectedSlotCount)
			{
				OutError = FString::Printf(TEXT("'%s' WidgetTree maps %d widgets and %d slots, source count expects %d objects."),
					*State.AssetName, ExpectedWidgetCount, MappedSlotCount, static_cast<int32>(ExpectedCount));
				return false;
			}
			TArray<UWidget*> Widgets;
			State.WidgetTree->GetAllWidgets(Widgets);
			if (Widgets.Num() != ExpectedWidgetCount)
			{
				OutError = FString::Printf(TEXT("'%s' WidgetTree has %d runtime widgets, expected %d."), *State.AssetName, Widgets.Num(), ExpectedWidgetCount);
				return false;
			}
			for (UWidget* Widget : Widgets)
			{
				if (!SourceWidgets.Contains(Widget))
				{
					OutError = FString::Printf(TEXT("'%s' WidgetTree contains an unclassified runtime widget '%s'."), *State.AssetName, *Widget->GetPathName());
					return false;
				}
			}
			return true;
		}

		void SetBlueprintMetadata(UBlueprint* Blueprint, const TCHAR* GraphState, const TCHAR* GraphMissing,
			const TCHAR* DataState, const TCHAR* DataMissing)
		{
			if (!Blueprint || !Blueprint->GetOutermost()) return;
			UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
			Metadata->SetValue(Blueprint, TEXT("VotV.SourceGraphCompleteness"), GraphState);
			Metadata->SetValue(Blueprint, TEXT("VotV.SourceGraphMissingFeatures"), GraphMissing);
			Metadata->SetValue(Blueprint, TEXT("VotV.SourceDataCompleteness"), DataState);
			Metadata->SetValue(Blueprint, TEXT("VotV.SourceDataMissingFeatures"), DataMissing);
			Metadata->SetValue(Blueprint, TEXT("VotV.MissingSourceReferences"), TEXT(""));
			Metadata->SetValue(Blueprint, TEXT("VotV.PreLoadDependencyImporter"), TEXT("preLoad source-complete blueprint batch"));
		}

		bool SaveBlueprint(FSourceBlueprintState& State, FString& OutError)
		{
			const FString Filename = FPackageName::LongPackageNameToFilename(State.PackagePath, FPackageName::GetAssetPackageExtension());
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			if (UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(State.Blueprint->GeneratedClass))
			{
				for (int32 BIndex = BPGC->DynamicBindingObjects.Num() - 1; BIndex >= 0; --BIndex)
				{
					if (BPGC->DynamicBindingObjects[BIndex] == nullptr || !BPGC->DynamicBindingObjects[BIndex]->IsValidLowLevel())
					{
						BPGC->DynamicBindingObjects.RemoveAt(BIndex);
					}
				}
			}
			State.Blueprint->GetOutermost()->MarkPackageDirty();
			if (!UPackage::SavePackage(State.Blueprint->GetOutermost(), State.Blueprint,
				RF_Public | RF_Standalone, *Filename, GError, nullptr, false, true, SAVE_NoError))
			{
				OutError = FString::Printf(TEXT("Failed to save exact source Blueprint '%s'."), *State.Blueprint->GetPathName());
				return false;
			}
			return true;
		}

		void MarkPartialAndSave(TArray<FSourceBlueprintState>& States, const FString& Reason)
		{
			for (FSourceBlueprintState& State : States)
			{
				if (State.Blueprint == nullptr) continue;
				SetBlueprintMetadata(State.Blueprint, TEXT("partial"), *Reason, TEXT("partial"), *Reason);
				// NEVER save partial assets to disk!
			}
		}

		bool FailBatch(TArray<FSourceBlueprintState>& States, const FString& Reason, FString& OutError)
		{
			OutError = Reason;
			MarkPartialAndSave(States, Reason);
			return false;
		}

		bool PrepareStateRows(FSourceBlueprintState& State, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Rows = nullptr;
			if (!State.Record->TryGetArrayField(TEXT("sourceObjects"), Rows) || Rows == nullptr)
			{
				OutError = FString::Printf(TEXT("Normalized record '%s' lacks the exact sourceObjects array."), *State.AssetName);
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Value : *Rows)
			{
				const TSharedPtr<FJsonObject>* Row = nullptr;
				FString ObjectPath, ClassPath;
				if (!Value.IsValid() || !Value->TryGetObject(Row) || Row == nullptr || !Row->IsValid() ||
					!GetSourceObjectPathAndClass(*Row, ObjectPath, ClassPath, OutError)) return false;
				const FString FullPath = NormalizeSourceObjectPath(State.PackagePath, ObjectPath);
				if (State.RowsBySourcePath.Contains(FullPath))
				{
					OutError = FString::Printf(TEXT("Duplicate exact source object path '%s'."), *FullPath);
					return false;
				}
				State.ObjectRows.Add(*Row);
				State.RowsBySourcePath.Add(FullPath, *Row);
			}
			return true;
		}

		bool SetWidgetVariablesFromSourceTree(FSourceBlueprintState& State, FString& OutError)
		{
			if (!State.WidgetBlueprint || !State.WidgetTree) return true;

			for (const TPair<FString, UObject*>& Pair : State.ObjectsBySourcePath)
			{
				if (UWidget* Widget = Cast<UWidget>(Pair.Value))
				{
					Widget->bIsVariable = true;
				}
			}
			return true;
		}

		bool ApplyRowsByPhase(FSourceBlueprintState& State, bool bAfterGraphCompile, FString& OutError)
		{
			return ApplySourceObjectProperties(State, bAfterGraphCompile, OutError);
		}

		bool VerifyActorBlueprint(FSourceBlueprintState& State, FString& OutError)
		{
			if (State.Blueprint == nullptr || State.Blueprint->ParentClass == nullptr ||
				!State.Blueprint->ParentClass->IsChildOf(AActor::StaticClass())) return true;
			USimpleConstructionScript* SCS = State.Blueprint->SimpleConstructionScript;
			int32 ExpectedNodeCount = 0;
			bool bHasSourceSCSRecord = false;
			for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
			{
				FString ObjectPath, ClassPath;
				if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, OutError)) return false;
				bHasSourceSCSRecord |= ClassPath == TEXT("/Script/Engine.SimpleConstructionScript");
				ExpectedNodeCount += ClassPath == TEXT("/Script/Engine.SCS_Node") ? 1 : 0;
			}
			if (!bHasSourceSCSRecord && ExpectedNodeCount == 0) return true;
			const int32 ActualNodeCount = SCS ? (SCS->GetAllNodes().Num() + (SCS->GetDefaultSceneRootNode() && !SCS->GetAllNodes().Contains(SCS->GetDefaultSceneRootNode()) ? 1 : 0)) : 0;
			if (SCS == nullptr || ActualNodeCount != ExpectedNodeCount)
			{
				OutError = FString::Printf(TEXT("Actor Blueprint '%s' SCS node count does not match its %d exact source SCS_Node objects (actual %d)."),
					*State.AssetName, ExpectedNodeCount, ActualNodeCount);
				return false;
			}
			TArray<USCS_Node*> NodesToCheck = SCS->GetAllNodes();
			if (SCS->GetDefaultSceneRootNode() && !NodesToCheck.Contains(SCS->GetDefaultSceneRootNode()))
			{
				NodesToCheck.Add(SCS->GetDefaultSceneRootNode());
			}
			for (USCS_Node* Node : NodesToCheck)
			{
				if (!Node || !Node->ComponentClass || !Node->ComponentTemplate || Node->ComponentTemplate->GetClass() != Node->ComponentClass)
				{
					OutError = FString::Printf(TEXT("Actor Blueprint '%s' contains an SCS node with an absent or mismatched exact component template."), *State.AssetName);
					return false;
				}
			}
			return true;
		}
	}

	bool MaterializeSourceBlueprintBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
        const FSourceBlueprintGraphBatchBoundary& BeforeBodyEmission, FString& OutError)
    {
        bool bSucceeded = true;
        auto RecordFailure = [&](const FString& ClassPath, const TCHAR* Stage)
        {
            bSucceeded = false;
            VotVImportDiagnostics::Add(ClassPath, Stage, OutError);
            UE_LOG(LogTemp, Warning, TEXT("SOURCE_BATCH_DIAGNOSTIC class=%s stage=%s: %s"), *ClassPath, Stage, *OutError);
        };
        TArray<FSourceBlueprintState> States;
		// Compile/reinstance may collect source-owned objects before their CDO
		// references have been restored. Raw lookup maps alone are not GC roots.
		FSourceBlueprintBatchReferences SourceReferences(States);
        TSet<FString> Seen, Finished;
        for (const TSharedPtr<FJsonObject>& Record : Records)
        {
            FString ClassPath;
            if (!Record.IsValid() || !ReadRequiredString(Record, TEXT("objectPath"), ClassPath) || Seen.Contains(ClassPath))
            {
                OutError = TEXT("Source batch has a missing or duplicate exact generated class path.");
                RecordFailure(ClassPath, TEXT("record_identity"));
                continue;
            }
            Seen.Add(ClassPath);
            FSourceBlueprintState& State = States.AddDefaulted_GetRef();
            State.Record = Record;
            State.ClassPath = ClassPath;
            VotVImportDiagnostics::Attempt(ClassPath, TEXT("source_record"));
        }
        // Parent-first shell creation, including explicit diagnostics for every blocked child.
        while (Finished.Num() < States.Num())
        {
            bool bProgress = false;
            for (FSourceBlueprintState& State : States)
            {
                if (Finished.Contains(State.ClassPath)) continue;
                VotVImportDiagnostics::FScope Scope(State.ClassPath, TEXT("shell"));
                const TSharedPtr<FJsonObject>* Class = nullptr;
                FString Parent;
                if (!State.Record->TryGetObjectField(TEXT("class"), Class) || !Class || !Class->IsValid() ||
                    !ReadRequiredString(*Class, TEXT("superPath"), Parent))
                {
                    OutError = TEXT("Source class has no exact parent identity.");
                    RecordFailure(State.ClassPath, TEXT("shell"));
                }
                else
                {
                    if (Seen.Contains(Parent) && !Finished.Contains(Parent)) continue;
                    if (!CreateBlueprintShell(State, OutError)) RecordFailure(State.ClassPath, TEXT("shell"));
                }
                Finished.Add(State.ClassPath);
                bProgress = true;
            }
            if (!bProgress)
            {
                for (FSourceBlueprintState& State : States)
                {
                    if (Finished.Contains(State.ClassPath)) continue;
                    OutError = TEXT("Exact Blueprint parent dependency is cyclic or unresolved in this batch.");
                    RecordFailure(State.ClassPath, TEXT("shell"));
                    Finished.Add(State.ClassPath);
                }
            }
        }
        auto Visit = [&](const TCHAR* Stage, TFunctionRef<bool(FSourceBlueprintState&, FString&)> Operation)
        {
            for (FSourceBlueprintState& State : States)
            {
                if (!State.Blueprint || !State.Blueprint->GeneratedClass) continue;
                const bool bRequiresCompiledClass = FCString::Strcmp(Stage, TEXT("remap_after_compile")) == 0 ||
                    FCString::Strcmp(Stage, TEXT("properties_after_compile")) == 0 ||
                    FCString::Strcmp(Stage, TEXT("verify_actor")) == 0 || FCString::Strcmp(Stage, TEXT("verify_widget")) == 0;
                if (bRequiresCompiledClass && VotVImportDiagnostics::HasGraphErrors(State.ClassPath))
                {
                    OutError = TEXT("Post-compile processing deferred: source/signature/body diagnostics remain on this class.");
                    RecordFailure(State.ClassPath, Stage);
                    continue;
                }
                VotVImportDiagnostics::FScope Scope(State.ClassPath, Stage);
                OutError.Reset();
                if (!Operation(State, OutError)) RecordFailure(State.ClassPath, Stage);
            }
            VotVImportDiagnostics::Checkpoint();
        };
        Visit(TEXT("source_rows"), [](FSourceBlueprintState& S, FString& E) { return PrepareStateRows(S, E); });
        Visit(TEXT("source_objects"), [](FSourceBlueprintState& S, FString& E)
        {
            return S.SourceAssetKind == TEXT("WidgetBlueprint") ? CreatePanelSlotsAndWidgetTrees(S, E) : CreateBlueprintSourceObjects(S, E);
        });
        Visit(TEXT("shared_objects"), [](FSourceBlueprintState& S, FString& E) { return CreateSharedSourceObjects(S, E); });
        Visit(TEXT("widget_variables"), [](FSourceBlueprintState& S, FString& E) { return SetWidgetVariablesFromSourceTree(S, E); });
        Visit(TEXT("properties_before_compile"), [](FSourceBlueprintState& S, FString& E) { return ApplyRowsByPhase(S, false, E); });

        TArray<TSharedPtr<FJsonObject>> GraphRecords;
        TMap<FString, UBlueprint*> BlueprintsByClassPath;
        for (const FSourceBlueprintState& State : States)
        {
            if (!State.Blueprint || !State.Blueprint->GeneratedClass) continue;
            GraphRecords.Add(State.Record);
            BlueprintsByClassPath.Add(State.ClassPath, State.Blueprint);
        }
        for (const TCHAR* AssetPath : { TEXT("/Game/main/lib.lib"), TEXT("/Game/main/mainGamemode.mainGamemode"),
            TEXT("/Game/main/mainGameInstance.mainGameInstance"), TEXT("/Game/maps/preLoad.preLoad") })
        {
            UBlueprint* Blueprint = FindObject<UBlueprint>(nullptr, AssetPath);
            if (!Blueprint) Blueprint = LoadObject<UBlueprint>(nullptr, AssetPath);
            if (!Blueprint) continue;
            if (Blueprint->GeneratedClass) BlueprintsByClassPath.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
            if (Blueprint->SkeletonGeneratedClass) BlueprintsByClassPath.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
        }
        if (!VotVAssetTools::RestoreSourceBlueprintGraphBatch(GraphRecords, BlueprintsByClassPath, BeforeBodyEmission, OutError))
            RecordFailure(TEXT("dependency_batch"), TEXT("graph_batch"));

        Visit(TEXT("remap_after_compile"), [&](FSourceBlueprintState& State, FString& Error)
        {
            UObject* CDO = State.Blueprint->GeneratedClass->GetDefaultObject();
            State.ObjectsBySourcePath.Add(State.ClassPath, State.Blueprint->GeneratedClass);
            if (State.WidgetBlueprint && State.WidgetBlueprint->WidgetTree)
                State.ObjectsBySourcePath.Add(State.PackagePath + TEXT(".") + State.AssetName + TEXT("_C.WidgetTree"), State.WidgetBlueprint->WidgetTree);
            for (const TSharedPtr<FJsonObject>& Row : State.ObjectRows)
            {
                FString ObjectPath, ClassPath, ObjectName;
                if (!GetSourceObjectPathAndClass(Row, ObjectPath, ClassPath, Error))
                {
                    RecordFailure(State.ClassPath, TEXT("remap_row"));
                    continue;
                }
                if (ClassPath == State.AssetName + TEXT("_C") && ReadRequiredString(Row, TEXT("objectName"), ObjectName) &&
                    ObjectName == FString(TEXT("Default__")) + State.AssetName + TEXT("_C"))
                    State.ObjectsBySourcePath.Add(NormalizeSourceObjectPath(State.PackagePath, ObjectPath), CDO);
                if (ObjectPath.Contains(TEXT("ExecuteUbergraph_")))
                {
                    UFunction* Function = State.Blueprint->GeneratedClass->FindFunctionByName(FName(*SourceObjectLeaf(ObjectPath)));
                    if (Function) State.ObjectsBySourcePath.Add(NormalizeSourceObjectPath(State.PackagePath, ObjectPath), Function);
                    else
                    {
                        OutError = FString::Printf(TEXT("Exact UberGraph function '%s' was not generated."), *ObjectPath);
                        RecordFailure(State.ClassPath, TEXT("remap_row"));
                    }
                }
            }
            return RemapInlineSourceObjectsAfterCompile(State, Error);
        });
        Visit(TEXT("properties_after_compile"), [](FSourceBlueprintState& S, FString& E) { return ApplyRowsByPhase(S, true, E); });
        Visit(TEXT("verify_actor"), [](FSourceBlueprintState& S, FString& E) { return VerifyActorBlueprint(S, E); });
        Visit(TEXT("verify_widget"), [](FSourceBlueprintState& S, FString& E) { return VerifyWidgetTree(S, E); });
        for (FSourceBlueprintState& State : States)
        {
            if (!State.Blueprint) continue;
            VotVImportDiagnostics::FScope Scope(State.ClassPath, TEXT("save"));
            if (!State.Blueprint->GeneratedClass || (State.Blueprint->Status != BS_UpToDate && State.Blueprint->Status != BS_UpToDateWithWarnings))
            {
                OutError = FString::Printf(TEXT("Blueprint has no compiled exact class (status %d)."), int32(State.Blueprint->Status));
                RecordFailure(State.ClassPath, TEXT("verify_compile"));
            }
            if (VotVImportDiagnostics::HasGraphErrors(State.ClassPath) || !State.Blueprint->GeneratedClass ||
                (State.Blueprint->Status != BS_UpToDate && State.Blueprint->Status != BS_UpToDateWithWarnings))
            {
                // No failed/empty body is published. The independent map save is handled by the caller.
                SetBlueprintMetadata(State.Blueprint, TEXT("partial"), TEXT("See batch diagnostics"), TEXT("partial"), TEXT("See batch diagnostics"));
                continue;
            }
            const bool bDataComplete = !VotVImportDiagnostics::HasErrors(State.ClassPath);
            SetBlueprintMetadata(State.Blueprint, TEXT("source_complete"), TEXT(""),
                bDataComplete ? TEXT("source_complete") : TEXT("partial"), bDataComplete ? TEXT("") : TEXT("See batch diagnostics"));
            if (!SaveBlueprint(State, OutError)) RecordFailure(State.ClassPath, TEXT("save"));
            else UE_LOG(LogTemp, Display, TEXT("SOURCE_PACKAGE_SAVED class=%s graph=source_complete data=%s coldReload=unverified"),
                *State.ClassPath, bDataComplete ? TEXT("source_complete") : TEXT("partial"));
        }
        UE_LOG(LogTemp, Display, TEXT("SOURCE_BATCH_COLLECTED: records=%d visited=%d result=%s"), Records.Num(), States.Num(), bSucceeded ? TEXT("complete") : TEXT("partial"));
        return bSucceeded;
    }
}
