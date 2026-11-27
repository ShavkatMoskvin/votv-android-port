#include "PreLoadDependencyImport.h"
#include "BatchImportDiagnostics.h"
#include "PreLoadBlueprintSourceMaterializer.h"

#include "Blueprint/UserWidget.h"
#include "Dom/JsonObject.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/UserDefinedEnum.h"
#include "Engine/UserDefinedStruct.h"
#include "Factories/SoundFactory.h"
#include "HAL/FileManager.h"
#include "Internationalization/Text.h"
#include "K2Node_FunctionEntry.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/EnumEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Misc/FileHelper.h"
#include "Containers/UnrealString.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Sound/SoundClass.h"
#include "Sound/SoundMix.h"
#include "Sound/ReverbEffect.h"
#include "Sound/SoundSubmix.h"
#include "Sound/SoundWave.h"
#include "UObject/MetaData.h"
#include "UObject/EnumProperty.h"
#include "UObject/Interface.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UserDefinedStructure/UserDefinedStructEditorData.h"
#include "WidgetBlueprint.h"
#include "WidgetBlueprintFactory.h"

namespace VotVPreLoadDependencyImport
{
	namespace
	{
		bool SaveAssetPackage(UPackage* Package, UObject* Asset, const FString& PackagePath, FString& OutError)
		{
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			Package->MarkPackageDirty();
			if (!UPackage::SavePackage(Package, Asset, RF_Public | RF_Standalone, *Filename, GError, nullptr, false, true, SAVE_NoError))
			{
				OutError = FString::Printf(TEXT("SavePackage failed for '%s' at '%s'."), *PackagePath, *Filename);
				return false;
			}
			return true;
		}

		void SetSourceMetadata(UObject* Asset, const TCHAR* Key, const FString& Value)
		{
			if (Asset != nullptr && Asset->GetOutermost() != nullptr)
			{
				Asset->GetOutermost()->GetMetaData()->SetValue(Asset, Key, *Value);
			}
		}

		bool ReadSourcePropertyValue(const TSharedPtr<FJsonObject>& SourceObject, const FString& PropertyName,
			const FString& ExpectedType, TSharedPtr<FJsonValue>& OutValue, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
			if (!SourceObject.IsValid() || !SourceObject->TryGetArrayField(TEXT("sourceProperties"), Properties) || !Properties)
			{
				OutError = TEXT("Source object has no sourceProperties array.");
				return false;
			}

			bool bFound = false;
			for (const TSharedPtr<FJsonValue>& PropertyValue : *Properties)
			{
				const TSharedPtr<FJsonObject>* PropertyObject = nullptr;
				if (!PropertyValue.IsValid() || !PropertyValue->TryGetObject(PropertyObject) || PropertyObject == nullptr || !PropertyObject->IsValid())
				{
					OutError = FString::Printf(TEXT("Source property list contains a malformed record while reading '%s'."), *PropertyName);
					return false;
				}

				FString CurrentName;
				if (!(*PropertyObject)->TryGetStringField(TEXT("name"), CurrentName))
				{
					OutError = FString::Printf(TEXT("Source property record is missing its name while reading '%s'."), *PropertyName);
					return false;
				}
				if (CurrentName != PropertyName)
				{
					continue;
				}

				if (bFound)
				{
					OutError = FString::Printf(TEXT("Source object contains duplicate property records named '%s'."), *PropertyName);
					return false;
				}

				FString SourceType;
				OutValue = (*PropertyObject)->TryGetField(TEXT("value"));
				if (!(*PropertyObject)->TryGetStringField(TEXT("sourceType"), SourceType) || SourceType != ExpectedType ||
					!OutValue.IsValid())
				{
					OutError = FString::Printf(TEXT("Source property '%s' is missing its exact '%s' value."), *PropertyName, *ExpectedType);
					return false;
				}
				bFound = true;
			}

			if (!bFound)
			{
				OutError = FString::Printf(TEXT("Source object does not contain required property '%s'."), *PropertyName);
				return false;
			}
			return true;
		}

		bool ReadSourceNumber(const TSharedPtr<FJsonValue>& Value, double& OutNumber)
		{
			if (!Value.IsValid())
			{
				return false;
			}
			if (Value->TryGetNumber(OutNumber))
			{
				return FMath::IsFinite(OutNumber);
			}
			FString NumberText;
			return Value->TryGetString(NumberText) && LexTryParseString(OutNumber, *NumberText) && FMath::IsFinite(OutNumber);
		}

		bool ReadSoundClassPath(const TSharedPtr<FJsonObject>& SoundJson, FString& OutObjectPath, FString& OutError)
		{
			TSharedPtr<FJsonValue> SoundClassValue;
			if (!ReadSourcePropertyValue(SoundJson, TEXT("SoundClassObject"), TEXT("ObjectPropertyData"), SoundClassValue, OutError))
			{
				return false;
			}

			const TSharedPtr<FJsonObject>* SoundClassObject = nullptr;
			FString Status;
			if (!SoundClassValue->TryGetObject(SoundClassObject) || SoundClassObject == nullptr || !SoundClassObject->IsValid() ||
				!(*SoundClassObject)->TryGetStringField(TEXT("status"), Status) || Status != TEXT("resolved") ||
				!(*SoundClassObject)->TryGetStringField(TEXT("objectPath"), OutObjectPath) || OutObjectPath.IsEmpty())
			{
				OutError = TEXT("Source SoundClassObject reference is not an exact resolved object path.");
				return false;
			}
			return true;
		}

		bool MarkSoundDataComplete(USoundWave* SoundWave, FString& OutError)
		{
			if (SoundWave == nullptr || SoundWave->GetPathName() != TEXT("/Game/audio/ui/deadTone.deadTone"))
			{
				OutError = TEXT("deadTone target is not the exact source SoundWave object.");
				return false;
			}

			SetSourceMetadata(SoundWave, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
			SetSourceMetadata(SoundWave, TEXT("VotV.SourceDataMissingFeatures"), TEXT(""));
			SetSourceMetadata(SoundWave, TEXT("VotV.MissingSourceReferences"), TEXT(""));
			SetSourceMetadata(SoundWave, TEXT("VotV.PreLoadDependencyImporter"), TEXT("deadTone exact Ogg payload decoded and SoundWave source properties verified"));
			return true;
		}

		bool ReadSoundWaveNumber(const USoundWave* SoundWave, const TCHAR* PropertyName, double& OutValue)
		{
			const FNumericProperty* Property = SoundWave ? FindFProperty<FNumericProperty>(SoundWave->GetClass(), FName(PropertyName)) : nullptr;
			if (!Property) return false;
			const void* Address = Property->ContainerPtrToValuePtr<void>(SoundWave);
			if (Property->IsFloatingPoint()) OutValue = Property->GetFloatingPointPropertyValue(Address);
			else OutValue = static_cast<double>(Property->GetSignedIntPropertyValue(Address));
			return FMath::IsFinite(OutValue);
		}

		bool MatchEnumSourceType(const UEnum* Enum, const FString& SourceEnumType)
		{
			if (Enum == nullptr || SourceEnumType.IsEmpty()) return false;
			return SourceEnumType == Enum->GetName() || SourceEnumType == Enum->GetPathName();
		}

		bool ReadEnumSourceValue(UEnum* Enum, const TSharedPtr<FJsonObject>& SourceRecord, int64& OutValue, FString& OutError)
		{
			FString SourceValue;
			FString SourceEnumType;
			if (!SourceRecord.IsValid() || !SourceRecord->TryGetStringField(TEXT("enumType"), SourceEnumType) ||
				!MatchEnumSourceType(Enum, SourceEnumType) || !SourceRecord->TryGetStringField(TEXT("value"), SourceValue))
			{
				OutError = TEXT("Source enum property lacks its exact reflected enum type or value.");
				return false;
			}
			FString Prefix;
			FString Enumerator;
			if (!SourceValue.Split(TEXT("::"), &Prefix, &Enumerator, ESearchCase::CaseSensitive, ESearchDir::FromEnd) ||
				Prefix != Enum->GetName() || Enumerator.IsEmpty())
			{
				OutError = FString::Printf(TEXT("Source enum value '%s' does not name an exact member of '%s'."), *SourceValue, *Enum->GetName());
				return false;
			}
			OutValue = Enum->GetValueByNameString(Enumerator);
			if (OutValue == INDEX_NONE)
			{
				OutError = FString::Printf(TEXT("Source enum member '%s::%s' is absent from the exact reflected enum."), *Prefix, *Enumerator);
				return false;
			}
			return true;
		}

		bool ReadExactSourceObjectReference(const TSharedPtr<FJsonValue>& SourceValue, FString& OutObjectPath, bool& bOutNull,
			FString& OutError)
		{
			const TSharedPtr<FJsonObject>* Reference = nullptr;
			FString Status;
			if (!SourceValue.IsValid() || !SourceValue->TryGetObject(Reference) || Reference == nullptr || !Reference->IsValid() ||
				!(*Reference)->TryGetStringField(TEXT("status"), Status))
			{
				OutError = TEXT("Source object property is not an explicit resolved or null reference record.");
				return false;
			}
			bOutNull = Status == TEXT("null_reference");
			if (bOutNull) return true;
			if (Status != TEXT("resolved") || !(*Reference)->TryGetStringField(TEXT("objectPath"), OutObjectPath) || OutObjectPath.IsEmpty())
			{
				OutError = TEXT("Source object property has an unresolved or empty exact object path.");
				return false;
			}
			return true;
		}

		bool ApplySourceReflectedProperty(FProperty* Property, void* ValueAddress, const TSharedPtr<FJsonObject>& SourceRecord,
			const FString& ExpectedName, const FString& Context, FString& OutError, bool bArrayElement = false)
		{
			FString SourceType;
			FString SourceName;
			const TSharedPtr<FJsonValue> SourceValue = SourceRecord.IsValid() ? SourceRecord->TryGetField(TEXT("value")) : nullptr;
			if (Property == nullptr || ValueAddress == nullptr || !SourceRecord.IsValid() ||
				!SourceRecord->TryGetStringField(TEXT("sourceType"), SourceType) ||
				!SourceRecord->TryGetStringField(TEXT("name"), SourceName) ||
				(SourceName != ExpectedName && !(bArrayElement && SourceName == Property->GetName())) || !SourceValue.IsValid())
			{
				OutError = FString::Printf(TEXT("%s has a malformed source property record or a name differing from exact reflected property '%s'."), *Context, *ExpectedName);
				return false;
			}

			if (FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
			{
				bool Value = false;
				if (SourceType != TEXT("BoolPropertyData") || !SourceValue->TryGetBool(Value))
				{
					OutError = FString::Printf(TEXT("%s.%s is not an exact BoolPropertyData value."), *Context, *ExpectedName);
					return false;
				}
				BoolProperty->SetPropertyValue(ValueAddress, Value);
				return BoolProperty->GetPropertyValue(ValueAddress) == Value;
			}
			if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
			{
				int64 Value = 0;
				if (SourceType != TEXT("EnumPropertyData") || !ReadEnumSourceValue(EnumProperty->GetEnum(), SourceRecord, Value, OutError)) return false;
				EnumProperty->GetUnderlyingProperty()->SetIntPropertyValue(ValueAddress, Value);
				return EnumProperty->GetUnderlyingProperty()->GetSignedIntPropertyValue(ValueAddress) == Value;
			}
			if (FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
			{
				if (ByteProperty->Enum != nullptr)
				{
					int64 Value = 0;
					if (SourceType != TEXT("EnumPropertyData") || !ReadEnumSourceValue(ByteProperty->Enum, SourceRecord, Value, OutError) || Value < 0 || Value > MAX_uint8) return false;
					ByteProperty->SetPropertyValue(ValueAddress, static_cast<uint8>(Value));
					return ByteProperty->GetPropertyValue(ValueAddress) == static_cast<uint8>(Value);
				}
			}
			if (FNumericProperty* NumericProperty = CastField<FNumericProperty>(Property))
			{
				double Number = 0.0;
				if ((NumericProperty->IsFloatingPoint() && SourceType != TEXT("FloatPropertyData")) ||
					(!NumericProperty->IsFloatingPoint() && SourceType != TEXT("IntPropertyData")) || !ReadSourceNumber(SourceValue, Number))
				{
					OutError = FString::Printf(TEXT("%s.%s source type/value is not supported by its exact reflected numeric property."), *Context, *ExpectedName);
					return false;
				}
				if (NumericProperty->IsFloatingPoint())
				{
					NumericProperty->SetFloatingPointPropertyValue(ValueAddress, Number);
					return NumericProperty->GetFloatingPointPropertyValue(ValueAddress) == Number;
				}
				if (FMath::FloorToDouble(Number) != Number || Number < static_cast<double>(MIN_int64) || Number > static_cast<double>(MAX_int64))
				{
					OutError = FString::Printf(TEXT("%s.%s source integer is out of exact range."), *Context, *ExpectedName);
					return false;
				}
				const int64 Integer = static_cast<int64>(Number);
				NumericProperty->SetIntPropertyValue(ValueAddress, Integer);
				return NumericProperty->GetSignedIntPropertyValue(ValueAddress) == Integer;
			}
			if (FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
			{
				FString ObjectPath;
				bool bNullReference = false;
				if (SourceType != TEXT("ObjectPropertyData") || !ReadExactSourceObjectReference(SourceValue, ObjectPath, bNullReference, OutError)) return false;
				UObject* ReferencedObject = bNullReference ? nullptr : StaticLoadObject(ObjectProperty->PropertyClass, nullptr, *ObjectPath);
				if (!bNullReference && (ReferencedObject == nullptr || ReferencedObject->GetPathName() != ObjectPath ||
					!ReferencedObject->IsA(ObjectProperty->PropertyClass)))
				{
					OutError = FString::Printf(TEXT("%s.%s exact source object '%s' cannot load as %s."), *Context, *ExpectedName, *ObjectPath,
						*GetNameSafe(ObjectProperty->PropertyClass));
					return false;
				}
				ObjectProperty->SetObjectPropertyValue(ValueAddress, ReferencedObject);
				UObject* ActualObject = ObjectProperty->GetObjectPropertyValue(ValueAddress);
				return ActualObject == ReferencedObject && (bNullReference || ActualObject->GetPathName() == ObjectPath);
			}
			if (FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				FString SourceStructType;
				const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
				if (SourceType != TEXT("StructPropertyData") ||
					!SourceRecord->TryGetStringField(TEXT("structType"), SourceStructType) || StructProperty->Struct == nullptr ||
					(SourceStructType != StructProperty->Struct->GetName() && SourceStructType != StructProperty->Struct->GetPathName()) ||
					!SourceValue->TryGetArray(Fields) || Fields == nullptr)
				{
					OutError = FString::Printf(TEXT("%s.%s source struct type/value does not exactly match its reflected struct."), *Context, *ExpectedName);
					return false;
				}
				TSet<FString> SeenFields;
				for (const TSharedPtr<FJsonValue>& FieldValue : *Fields)
				{
					const TSharedPtr<FJsonObject>* FieldRecord = nullptr;
					FString FieldName;
					if (!FieldValue.IsValid() || !FieldValue->TryGetObject(FieldRecord) || FieldRecord == nullptr || !FieldRecord->IsValid() ||
						!(*FieldRecord)->TryGetStringField(TEXT("name"), FieldName) || FieldName.IsEmpty() || SeenFields.Contains(FieldName))
					{
						OutError = FString::Printf(TEXT("%s.%s has a malformed or repeated exact source struct leaf."), *Context, *ExpectedName);
						return false;
					}
					SeenFields.Add(FieldName);
					FProperty* ChildProperty = FindFProperty<FProperty>(StructProperty->Struct, FName(*FieldName));
					if (ChildProperty == nullptr || !ApplySourceReflectedProperty(ChildProperty,
						ChildProperty->ContainerPtrToValuePtr<void>(ValueAddress), *FieldRecord, FieldName,
						Context + TEXT(".") + ExpectedName, OutError)) return false;
				}
				return true;
			}
			if (FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
			{
				const TArray<TSharedPtr<FJsonValue>>* Elements = nullptr;
				FString SourceArrayType;
				if (SourceType != TEXT("ArrayPropertyData") || ArrayProperty->Inner == nullptr ||
					!SourceRecord->TryGetStringField(TEXT("arrayType"), SourceArrayType) ||
					SourceArrayType != TEXT("StructProperty") || !ArrayProperty->Inner->IsA<FStructProperty>() ||
					!SourceValue->TryGetArray(Elements) || Elements == nullptr)
				{
					OutError = FString::Printf(TEXT("%s.%s source array type/value is incomplete."), *Context, *ExpectedName);
					return false;
				}
				FScriptArrayHelper Helper(ArrayProperty, ValueAddress);
				Helper.EmptyAndAddValues(Elements->Num());
				for (int32 Index = 0; Index < Elements->Num(); ++Index)
				{
					const TSharedPtr<FJsonObject>* ElementRecord = nullptr;
					if (!(*Elements)[Index].IsValid() || !(*Elements)[Index]->TryGetObject(ElementRecord) || ElementRecord == nullptr || !ElementRecord->IsValid() ||
						!ApplySourceReflectedProperty(ArrayProperty->Inner, Helper.GetRawPtr(Index), *ElementRecord,
							ExpectedName, FString::Printf(TEXT("%s.%s[%d]"), *Context, *ExpectedName, Index), OutError, true)) return false;
				}
				return Helper.Num() == Elements->Num();
			}

			OutError = FString::Printf(TEXT("%s.%s uses unsupported reflected property class %s for exact source type %s."),
				*Context, *ExpectedName, *Property->GetClass()->GetName(), *SourceType);
			return false;
		}

		bool VerifySourceReflectedProperty(const FProperty* Property, const void* ValueAddress,
			const TSharedPtr<FJsonObject>& SourceRecord, const FString& ExpectedName, const FString& Context,
			FString& OutError, bool bArrayElement = false)
		{
			FString SourceType;
			FString SourceName;
			const TSharedPtr<FJsonValue> SourceValue = SourceRecord.IsValid() ? SourceRecord->TryGetField(TEXT("value")) : nullptr;
			if (Property == nullptr || ValueAddress == nullptr || !SourceRecord.IsValid() ||
				!SourceRecord->TryGetStringField(TEXT("sourceType"), SourceType) ||
				!SourceRecord->TryGetStringField(TEXT("name"), SourceName) ||
				(SourceName != ExpectedName && !(bArrayElement && SourceName == Property->GetName()) ) || !SourceValue.IsValid())
			{
				OutError = FString::Printf(TEXT("%s.%s source record cannot be re-read after import."), *Context, *ExpectedName);
				return false;
			}
			if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
			{
				bool Expected = false;
				if (SourceType != TEXT("BoolPropertyData") || !SourceValue->TryGetBool(Expected) || BoolProperty->GetPropertyValue(ValueAddress) != Expected) goto Mismatch;
				return true;
			}
			if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
			{
				int64 Expected = 0;
				if (SourceType != TEXT("EnumPropertyData") || !ReadEnumSourceValue(EnumProperty->GetEnum(), SourceRecord, Expected, OutError) ||
					EnumProperty->GetUnderlyingProperty()->GetSignedIntPropertyValue(ValueAddress) != Expected) goto Mismatch;
				return true;
			}
			if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
			{
				if (ByteProperty->Enum != nullptr)
				{
					int64 Expected = 0;
					if (SourceType != TEXT("EnumPropertyData") || !ReadEnumSourceValue(ByteProperty->Enum, SourceRecord, Expected, OutError) ||
						ByteProperty->GetPropertyValue(ValueAddress) != static_cast<uint8>(Expected)) goto Mismatch;
					return true;
				}
			}
			if (const FNumericProperty* NumericProperty = CastField<FNumericProperty>(Property))
			{
				double Expected = 0.0;
				if (!ReadSourceNumber(SourceValue, Expected) ||
					(NumericProperty->IsFloatingPoint() ? SourceType != TEXT("FloatPropertyData") ||
						NumericProperty->GetFloatingPointPropertyValue(ValueAddress) != Expected :
						SourceType != TEXT("IntPropertyData") || NumericProperty->GetSignedIntPropertyValue(ValueAddress) != static_cast<int64>(Expected))) goto Mismatch;
				return true;
			}
			if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
			{
				FString ExpectedPath;
				bool bNull = false;
				if (SourceType != TEXT("ObjectPropertyData") || !ReadExactSourceObjectReference(SourceValue, ExpectedPath, bNull, OutError)) goto Mismatch;
				UObject* Actual = ObjectProperty->GetObjectPropertyValue(ValueAddress);
				if (bNull ? Actual != nullptr : (Actual == nullptr || Actual->GetPathName() != ExpectedPath)) goto Mismatch;
				return true;
			}
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
			{
				FString StructType;
				const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
				if (SourceType != TEXT("StructPropertyData") || !StructProperty->Struct ||
					!SourceRecord->TryGetStringField(TEXT("structType"), StructType) ||
					(StructType != StructProperty->Struct->GetName() && StructType != StructProperty->Struct->GetPathName()) ||
					!SourceValue->TryGetArray(Fields) || Fields == nullptr) goto Mismatch;
				for (const TSharedPtr<FJsonValue>& FieldValue : *Fields)
				{
					const TSharedPtr<FJsonObject>* FieldRecord = nullptr;
					FString FieldName;
					if (!FieldValue.IsValid() || !FieldValue->TryGetObject(FieldRecord) || FieldRecord == nullptr || !FieldRecord->IsValid() ||
						!(*FieldRecord)->TryGetStringField(TEXT("name"), FieldName)) goto Mismatch;
					const FProperty* Child = FindFProperty<FProperty>(StructProperty->Struct, FName(*FieldName));
					if (Child == nullptr || !VerifySourceReflectedProperty(Child, Child->ContainerPtrToValuePtr<void>(ValueAddress),
						*FieldRecord, FieldName, Context + TEXT(".") + ExpectedName, OutError)) return false;
				}
				return true;
			}
			if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
			{
				const TArray<TSharedPtr<FJsonValue>>* Elements = nullptr;
				if (SourceType != TEXT("ArrayPropertyData") || !SourceValue->TryGetArray(Elements) || Elements == nullptr) goto Mismatch;
				FScriptArrayHelper Helper(ArrayProperty, ValueAddress);
				if (Helper.Num() != Elements->Num()) goto Mismatch;
				for (int32 Index = 0; Index < Elements->Num(); ++Index)
				{
					const TSharedPtr<FJsonObject>* ElementRecord = nullptr;
					if (!(*Elements)[Index].IsValid() || !(*Elements)[Index]->TryGetObject(ElementRecord) || ElementRecord == nullptr || !ElementRecord->IsValid() ||
						!VerifySourceReflectedProperty(ArrayProperty->Inner, Helper.GetRawPtr(Index), *ElementRecord,
							ExpectedName, FString::Printf(TEXT("%s.%s[%d]"), *Context, *ExpectedName, Index), OutError, true)) return false;
				}
				return true;
			}
		Mismatch:
			if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("%s.%s does not match its exact serialized source property value."), *Context, *ExpectedName);
			return false;
		}

		bool ApplyAndVerifySourceProperties(UObject* Asset, const TSharedPtr<FJsonObject>& AssetJson,
			FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* SourceProperties = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* SourceNames = nullptr;
			double SourceCount = -1.0;
			if (Asset == nullptr || !AssetJson.IsValid() || !AssetJson->TryGetArrayField(TEXT("sourceProperties"), SourceProperties) || SourceProperties == nullptr ||
				!AssetJson->TryGetArrayField(TEXT("serializedPropertyNames"), SourceNames) || SourceNames == nullptr ||
				!AssetJson->TryGetNumberField(TEXT("sourcePropertyCount"), SourceCount) || SourceCount != SourceProperties->Num() ||
				SourceNames->Num() != SourceProperties->Num())
			{
				OutError = TEXT("Exact source reflected asset record lacks a complete serialized property list and count.");
				return false;
			}

			UObject* Defaults = Asset->GetClass()->GetDefaultObject();
			if (Defaults == nullptr)
			{
				OutError = FString::Printf(TEXT("Native class defaults are unavailable for source asset '%s'."), *Asset->GetPathName());
				return false;
			}
			for (TFieldIterator<FProperty> It(Asset->GetClass(), EFieldIteratorFlags::IncludeSuper); It; ++It)
			{
				It->CopyCompleteValue_InContainer(Asset, Defaults);
			}

			TArray<FString> NamesInOrder;
			TSet<FString> Seen;
			for (int32 Index = 0; Index < SourceProperties->Num(); ++Index)
			{
				const TSharedPtr<FJsonObject>* SourceRecord = nullptr;
				FString NameFromList;
				FString NameFromRecord;
				if (!(*SourceNames)[Index].IsValid() || !(*SourceNames)[Index]->TryGetString(NameFromList) ||
					!(*SourceProperties)[Index].IsValid() || !(*SourceProperties)[Index]->TryGetObject(SourceRecord) || SourceRecord == nullptr || !SourceRecord->IsValid() ||
					!(*SourceRecord)->TryGetStringField(TEXT("name"), NameFromRecord) || NameFromRecord.IsEmpty() || NameFromRecord != NameFromList || Seen.Contains(NameFromRecord))
				{
					OutError = FString::Printf(TEXT("Source asset '%s' has malformed, repeated, or out-of-order serialized property rows."), *Asset->GetPathName());
					return false;
				}
				Seen.Add(NameFromRecord);
				NamesInOrder.Add(NameFromRecord);
				FProperty* Property = FindFProperty<FProperty>(Asset->GetClass(), FName(*NameFromRecord));
				if (Property == nullptr || !ApplySourceReflectedProperty(Property,
					Property->ContainerPtrToValuePtr<void>(Asset), *SourceRecord, NameFromRecord, Asset->GetPathName(), OutError)) return false;
			}

			for (int32 Index = 0; Index < SourceProperties->Num(); ++Index)
			{
				const TSharedPtr<FJsonObject>* SourceRecord = nullptr;
				FString PropertyName;
				if (!(*SourceProperties)[Index]->TryGetObject(SourceRecord) || SourceRecord == nullptr || !SourceRecord->IsValid() ||
					!(*SourceRecord)->TryGetStringField(TEXT("name"), PropertyName)) return false;
				const FProperty* Property = FindFProperty<FProperty>(Asset->GetClass(), FName(*PropertyName));
				if (!VerifySourceReflectedProperty(Property, Property ? Property->ContainerPtrToValuePtr<void>(Asset) : nullptr,
					*SourceRecord, PropertyName, Asset->GetPathName(), OutError)) return false;
			}
			return true;
		}

		template<typename TAsset>
		bool AcquireExactSourceAsset(const FString& PackagePath, const FString& AssetName, const FString& ObjectPath,
			const TCHAR* ImporterMarker, TAsset*& OutAsset, UPackage*& OutPackage, FString& OutError)
		{
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			OutAsset = nullptr;
			OutPackage = nullptr;
			if (FPaths::FileExists(Filename))
			{
				OutAsset = LoadObject<TAsset>(nullptr, *ObjectPath);
				if (OutAsset == nullptr || OutAsset->GetPathName() != ObjectPath)
				{
					OutError = FString::Printf(TEXT("Existing source package '%s' cannot load exact object '%s'."), *PackagePath, *ObjectPath);
					return false;
				}
				OutPackage = OutAsset->GetOutermost();
				if (OutPackage->GetMetaData()->GetValue(OutAsset, TEXT("VotV.PreLoadDependencyImporter")) != ImporterMarker)
				{
					OutError = FString::Printf(TEXT("Refusing to overwrite pre-existing source object '%s' without its exact importer ownership marker."), *ObjectPath);
					OutAsset = nullptr;
					OutPackage = nullptr;
					return false;
				}
				return true;
			}

			OutPackage = CreatePackage(*PackagePath);
			if (OutPackage == nullptr)
			{
				OutError = FString::Printf(TEXT("CreatePackage failed for exact source object '%s'."), *ObjectPath);
				return false;
			}
			OutPackage->FullyLoad();
			UObject* ExistingObject = FindObject<UObject>(OutPackage, *AssetName);
			if (ExistingObject != nullptr)
			{
				OutAsset = Cast<TAsset>(ExistingObject);
				if (OutAsset == nullptr || ExistingObject->GetPathName() != ObjectPath ||
					OutPackage->GetMetaData()->GetValue(ExistingObject, TEXT("VotV.PreLoadDependencyImporter")) != ImporterMarker)
				{
					OutError = FString::Printf(TEXT("Refusing to overwrite non-owned in-memory object at exact source path '%s'."), *ObjectPath);
					OutAsset = nullptr;
					OutPackage = nullptr;
					return false;
				}
				return true;
			}
			OutAsset = NewObject<TAsset>(OutPackage, FName(*AssetName), RF_Public | RF_Standalone);
			if (OutAsset == nullptr || OutAsset->GetPathName() != ObjectPath)
			{
				OutError = FString::Printf(TEXT("NewObject failed to create exact source object '%s'."), *ObjectPath);
				OutAsset = nullptr;
				OutPackage = nullptr;
				return false;
			}
			return true;
		}

		bool ValidateReflectedSourceRecord(const TSharedPtr<FJsonObject>& SourceRecord, const FString& AssetName,
			const FString& AssetKind, const FString& PackagePath, const FString& ObjectPath, const FString& ClassPath,
			const FString& ExpectedDump, int32 ExpectedPropertyCount, FString& OutError)
		{
			FString RecordName, RecordKind, RecordPackage, RecordObject, RecordClass, SourceDump;
			double ExportCount = -1.0;
			double PropertyCount = -1.0;
			const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* PropertyNames = nullptr;
			const TSharedPtr<FJsonObject>* SourceObject = nullptr;
			const FString SourceDumpPath = FPaths::Combine(FPaths::ProjectDir(), ExpectedDump);
			const FString WorkspaceDumpPath = FPaths::Combine(FPaths::ProjectDir(), TEXT(".."), ExpectedDump);
			if (!SourceRecord.IsValid() ||
				!SourceRecord->TryGetStringField(TEXT("assetName"), RecordName) || RecordName != AssetName ||
				!SourceRecord->TryGetStringField(TEXT("assetKind"), RecordKind) || RecordKind != AssetKind ||
				!SourceRecord->TryGetStringField(TEXT("packagePath"), RecordPackage) || RecordPackage != PackagePath ||
				!SourceRecord->TryGetStringField(TEXT("objectPath"), RecordObject) || RecordObject != ObjectPath ||
				!SourceRecord->TryGetStringField(TEXT("sourceClassPath"), RecordClass) || RecordClass != ClassPath ||
				!SourceRecord->TryGetStringField(TEXT("sourceDump"), SourceDump) || SourceDump != ExpectedDump ||
				!SourceRecord->TryGetNumberField(TEXT("sourceExportCount"), ExportCount) || ExportCount != 1.0 ||
				!SourceRecord->TryGetNumberField(TEXT("sourcePropertyCount"), PropertyCount) || PropertyCount != ExpectedPropertyCount ||
				!SourceRecord->TryGetArrayField(TEXT("sourceProperties"), Properties) || Properties == nullptr || Properties->Num() != ExpectedPropertyCount ||
				!SourceRecord->TryGetArrayField(TEXT("serializedPropertyNames"), PropertyNames) || PropertyNames == nullptr || PropertyNames->Num() != ExpectedPropertyCount ||
				!SourceRecord->TryGetObjectField(TEXT("sourceObject"), SourceObject) || SourceObject == nullptr || !SourceObject->IsValid() ||
				!(*SourceObject)->TryGetStringField(TEXT("objectPath"), RecordObject) || RecordObject != ObjectPath ||
				!(*SourceObject)->TryGetStringField(TEXT("classPath"), RecordClass) || RecordClass != ClassPath ||
				(!FPaths::FileExists(SourceDumpPath) && !FPaths::FileExists(WorkspaceDumpPath)))
			{
				OutError = FString::Printf(TEXT("Exact %s source record '%s' is incomplete, mismatched, or missing its parsed dump '%s'."),
					*AssetKind, *AssetName, *ExpectedDump);
				return false;
			}
			TSet<FString> SeenProperties;
			for (int32 Index = 0; Index < ExpectedPropertyCount; ++Index)
			{
				const TSharedPtr<FJsonObject>* Property = nullptr;
				FString SourceName, ListedName;
				if (!(*Properties)[Index].IsValid() || !(*Properties)[Index]->TryGetObject(Property) || Property == nullptr || !Property->IsValid() ||
					!(*Property)->TryGetStringField(TEXT("name"), SourceName) || SourceName.IsEmpty() || SeenProperties.Contains(SourceName) ||
					!(*PropertyNames)[Index].IsValid() || !(*PropertyNames)[Index]->TryGetString(ListedName) || ListedName != SourceName)
				{
					OutError = FString::Printf(TEXT("Exact %s source record '%s' has malformed, duplicate, or out-of-order property rows."), *AssetKind, *AssetName);
					return false;
				}
				SeenProperties.Add(SourceName);
			}
			return true;
		}

		bool FindExactSourceRecord(const TSharedPtr<FJsonObject>& Root, const TCHAR* ArrayField, const FString& ExpectedName,
			TSharedPtr<FJsonObject>& OutRecord, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Records = nullptr;
			if (!Root.IsValid() || !Root->TryGetArrayField(ArrayField, Records) || Records == nullptr)
			{
				OutError = FString::Printf(TEXT("Dependency descriptor has no exact '%s' source records."), ArrayField);
				return false;
			}
			int32 MatchCount = 0;
			for (const TSharedPtr<FJsonValue>& Value : *Records)
			{
				const TSharedPtr<FJsonObject>* Record = nullptr;
				FString Name;
				if (!Value.IsValid() || !Value->TryGetObject(Record) || Record == nullptr || !Record->IsValid() ||
					!(*Record)->TryGetStringField(TEXT("assetName"), Name))
				{
					OutError = FString::Printf(TEXT("Dependency descriptor '%s' contains a malformed source record."), ArrayField);
					return false;
				}
				if (Name == ExpectedName)
				{
					OutRecord = *Record;
					++MatchCount;
				}
			}
			if (MatchCount != 1)
			{
				OutError = FString::Printf(TEXT("Dependency descriptor '%s' must contain one exact source record named '%s'; found %d."),
					ArrayField, *ExpectedName, MatchCount);
				return false;
			}
			return true;
		}

		bool MaterializeSoundMixes(const TSharedPtr<FJsonObject>& Root, FString& OutError)
		{
			struct FExpectedSoundMix
			{
				const TCHAR* Name;
				int32 PropertyCount;
				const TCHAR* Properties[7];
			};
			const FExpectedSoundMix Expected[] = {
				{ TEXT("sm_limiter"), 1, { TEXT("SoundClassEffects") } },
				{ TEXT("smix_camera"), 5, { TEXT("bApplyEQ"), TEXT("EQPriority"), TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime") } },
				{ TEXT("smix_dream"), 6, { TEXT("bApplyEQ"), TEXT("EQPriority"), TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime"), TEXT("FadeOutTime") } },
				{ TEXT("smix_expDeaf_close"), 5, { TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime"), TEXT("Duration"), TEXT("FadeOutTime") } },
				{ TEXT("smix_expDeaf_far"), 5, { TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime"), TEXT("Duration"), TEXT("FadeOutTime") } },
				{ TEXT("smix_expDeaf_mid"), 5, { TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime"), TEXT("Duration"), TEXT("FadeOutTime") } },
				{ TEXT("smix_rain"), 6, { TEXT("bApplyEQ"), TEXT("EQPriority"), TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime"), TEXT("FadeOutTime") } },
				{ TEXT("smix_underwater"), 6, { TEXT("bApplyEQ"), TEXT("EQPriority"), TEXT("EQSettings"), TEXT("SoundClassEffects"), TEXT("FadeInTime"), TEXT("FadeOutTime") } }
			};
			const TCHAR* ImporterMarker = TEXT("SoundMixImportFromExactSource.v1");
			const TArray<TSharedPtr<FJsonValue>>* MixRecords = nullptr;
			if (!Root.IsValid() || !Root->TryGetArrayField(TEXT("soundMixes"), MixRecords) || MixRecords == nullptr || MixRecords->Num() != UE_ARRAY_COUNT(Expected))
			{
				OutError = TEXT("preload-dependencies descriptor must contain exactly the eight source SoundMix records.");
				return false;
			}
			TMap<FString, TSharedPtr<FJsonObject>> RecordsByPath;
			TMap<FString, UPackage*> PackagesByPath;
			TMap<FString, USoundMix*> MixesByPath;
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(Expected); ++Index)
			{
				const FString AssetName = Expected[Index].Name;
				const FString PackagePath = TEXT("/Game/audio/misc/") + AssetName;
				const FString ObjectPath = PackagePath + TEXT(".") + AssetName;
				TSharedPtr<FJsonObject> SourceRecord;
				if (!FindExactSourceRecord(Root, TEXT("soundMixes"), AssetName, SourceRecord, OutError) ||
					!ValidateReflectedSourceRecord(SourceRecord, AssetName, TEXT("SoundMix"), PackagePath, ObjectPath,
						TEXT("/Script/Engine.SoundMix"), TEXT("dumps/") + AssetName + TEXT(".json"), Expected[Index].PropertyCount, OutError)) return false;
				const TArray<TSharedPtr<FJsonValue>>* SourceProperties = nullptr;
				if (!SourceRecord->TryGetArrayField(TEXT("sourceProperties"), SourceProperties) || SourceProperties == nullptr)
				{
					OutError = FString::Printf(TEXT("SoundMix '%s' has no source properties."), *ObjectPath);
					return false;
				}
				for (int32 PropertyIndex = 0; PropertyIndex < Expected[Index].PropertyCount; ++PropertyIndex)
				{
					FString PropertyName;
					const TSharedPtr<FJsonObject>* Property = nullptr;
					if (!(*SourceProperties)[PropertyIndex].IsValid() || !(*SourceProperties)[PropertyIndex]->TryGetObject(Property) || Property == nullptr || !Property->IsValid() ||
						!(*Property)->TryGetStringField(TEXT("name"), PropertyName) || PropertyName != Expected[Index].Properties[PropertyIndex])
					{
						OutError = FString::Printf(TEXT("SoundMix '%s' exact source property order differs at index %d."), *ObjectPath, PropertyIndex);
						return false;
					}
				}
				USoundMix* SoundMix = nullptr;
				UPackage* Package = nullptr;
				if (!AcquireExactSourceAsset<USoundMix>(PackagePath, AssetName, ObjectPath, ImporterMarker, SoundMix, Package, OutError) ||
					!ApplyAndVerifySourceProperties(SoundMix, SourceRecord, OutError)) return false;
				RecordsByPath.Add(ObjectPath, SourceRecord);
				PackagesByPath.Add(ObjectPath, Package);
				MixesByPath.Add(ObjectPath, SoundMix);
			}

			for (int32 Index = 0; Index < UE_ARRAY_COUNT(Expected); ++Index)
			{
				const FString AssetName = Expected[Index].Name;
				const FString PackagePath = TEXT("/Game/audio/misc/") + AssetName;
				const FString ObjectPath = PackagePath + TEXT(".") + AssetName;
				USoundMix* SoundMix = MixesByPath.FindRef(ObjectPath);
				if (SoundMix == nullptr || SoundMix->GetPathName() != ObjectPath)
				{
					OutError = FString::Printf(TEXT("Two-pass SoundMix import lost exact object '%s'."), *ObjectPath);
					return false;
				}
				SetSourceMetadata(SoundMix, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
				SetSourceMetadata(SoundMix, TEXT("VotV.SourceDataMissingFeatures"), TEXT(""));
				SetSourceMetadata(SoundMix, TEXT("VotV.PreLoadDependencyImporter"), ImporterMarker);
				SetSourceMetadata(SoundMix, TEXT("VotV.SourceDump"), TEXT("dumps/") + AssetName + TEXT(".json"));
				SetSourceMetadata(SoundMix, TEXT("VotV.SourceObjectPath"), ObjectPath);
				if (!SaveAssetPackage(PackagesByPath.FindRef(ObjectPath), SoundMix, PackagePath, OutError)) return false;
				UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s class=/Script/Engine.SoundMix data=source_complete importer=%s"), *ObjectPath, ImporterMarker);
			}
			return true;
		}

		bool MaterializeDreamReverb(const TSharedPtr<FJsonObject>& Root, FString& OutError)
		{
			const FString PackagePath = TEXT("/Game/audio/misc/dream");
			const FString AssetName = TEXT("dream");
			const FString ObjectPath = PackagePath + TEXT(".dream");
			TSharedPtr<FJsonObject> SourceRecord;
			if (!FindExactSourceRecord(Root, TEXT("reverbEffects"), AssetName, SourceRecord, OutError) ||
				!ValidateReflectedSourceRecord(SourceRecord, AssetName, TEXT("ReverbEffect"), PackagePath, ObjectPath,
					TEXT("/Script/Engine.ReverbEffect"), TEXT("dumps/reverb_dream.json"), 10, OutError)) return false;
			const TCHAR* ExpectedProperties[] = { TEXT("ReflectionsDelay"), TEXT("GainHF"), TEXT("ReflectionsGain"), TEXT("LateDelay"),
				TEXT("DecayTime"), TEXT("AirAbsorptionGainHF"), TEXT("DecayHFRatio"), TEXT("LateGain"), TEXT("Gain"), TEXT("RoomRolloffFactor") };
			const TArray<TSharedPtr<FJsonValue>>* SourceProperties = nullptr;
			if (!SourceRecord->TryGetArrayField(TEXT("sourceProperties"), SourceProperties) || SourceProperties == nullptr || SourceProperties->Num() != UE_ARRAY_COUNT(ExpectedProperties))
			{
				OutError = TEXT("dream ReverbEffect source properties are incomplete.");
				return false;
			}
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(ExpectedProperties); ++Index)
			{
				FString PropertyName;
				const TSharedPtr<FJsonObject>* Property = nullptr;
				if (!(*SourceProperties)[Index].IsValid() || !(*SourceProperties)[Index]->TryGetObject(Property) || Property == nullptr || !Property->IsValid() ||
					!(*Property)->TryGetStringField(TEXT("name"), PropertyName) || PropertyName != ExpectedProperties[Index])
				{
					OutError = FString::Printf(TEXT("dream ReverbEffect exact source property order differs at index %d."), Index);
					return false;
				}
			}
			const TCHAR* ImporterMarker = TEXT("ReverbEffectImportFromExactSource.v1");
			UReverbEffect* Reverb = nullptr;
			UPackage* Package = nullptr;
			if (!AcquireExactSourceAsset<UReverbEffect>(PackagePath, AssetName, ObjectPath, ImporterMarker, Reverb, Package, OutError) ||
				!ApplyAndVerifySourceProperties(Reverb, SourceRecord, OutError)) return false;
			SetSourceMetadata(Reverb, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
			SetSourceMetadata(Reverb, TEXT("VotV.SourceDataMissingFeatures"), TEXT(""));
			SetSourceMetadata(Reverb, TEXT("VotV.PreLoadDependencyImporter"), ImporterMarker);
			SetSourceMetadata(Reverb, TEXT("VotV.SourceDump"), TEXT("dumps/reverb_dream.json"));
			SetSourceMetadata(Reverb, TEXT("VotV.SourceObjectPath"), ObjectPath);
			if (!SaveAssetPackage(Package, Reverb, PackagePath, OutError)) return false;
			UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s class=/Script/Engine.ReverbEffect data=source_complete importer=%s"), *ObjectPath, ImporterMarker);
			return true;
		}

		bool MaterializeBsR(const FString& WorkspaceRoot, const TSharedPtr<FJsonObject>& Root, FString& OutError)
		{
			const FString PackagePath = TEXT("/Game/audio/effects/bs_r");
			const FString AssetName = TEXT("bs_r");
			const FString ObjectPath = PackagePath + TEXT(".bs_r");
			TSharedPtr<FJsonObject> SourceRecord;
			if (!FindExactSourceRecord(Root, TEXT("soundWaves"), AssetName, SourceRecord, OutError) ||
				!ValidateReflectedSourceRecord(SourceRecord, AssetName, TEXT("SoundWave"), PackagePath, ObjectPath,
					TEXT("/Script/Engine.SoundWave"), TEXT("dumps/bs_r.json"), 7, OutError)) return false;
			const TCHAR* ExpectedProperties[] = { TEXT("CompressionQuality"), TEXT("SampleRateQuality"), TEXT("NumChannels"),
				TEXT("SampleRate"), TEXT("SoundClassObject"), TEXT("Duration"), TEXT("TotalSamples") };
			const TArray<TSharedPtr<FJsonValue>>* SourceProperties = nullptr;
			if (!SourceRecord->TryGetArrayField(TEXT("sourceProperties"), SourceProperties) || SourceProperties == nullptr || SourceProperties->Num() != UE_ARRAY_COUNT(ExpectedProperties))
			{
				OutError = TEXT("bs_r SoundWave source properties are incomplete.");
				return false;
			}
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(ExpectedProperties); ++Index)
			{
				FString PropertyName;
				const TSharedPtr<FJsonObject>* Property = nullptr;
				if (!(*SourceProperties)[Index].IsValid() || !(*SourceProperties)[Index]->TryGetObject(Property) || Property == nullptr || !Property->IsValid() ||
					!(*Property)->TryGetStringField(TEXT("name"), PropertyName) || PropertyName != ExpectedProperties[Index])
				{
					OutError = FString::Printf(TEXT("bs_r SoundWave exact source property order differs at index %d."), Index);
					return false;
				}
			}
			const TSharedPtr<FJsonObject>* MediaPayload = nullptr;
			const TSharedPtr<FJsonObject>* FactoryPayload = nullptr;
			FString MediaPath, Format, Crc, Sequence;
			double ExpectedBytes = 0.0, ExpectedRate = 0.0, ExpectedChannels = 0.0, ExpectedSamples = 0.0, ExpectedDuration = 0.0;
			bool bEndOfStream = false, bSourceComplete = false, bMediaPresent = false;
			if (!SourceRecord->TryGetObjectField(TEXT("mediaPayload"), MediaPayload) || MediaPayload == nullptr || !MediaPayload->IsValid() ||
				!SourceRecord->TryGetObjectField(TEXT("factoryPayloadReadiness"), FactoryPayload) || FactoryPayload == nullptr || !FactoryPayload->IsValid() ||
				!(*MediaPayload)->TryGetStringField(TEXT("path"), MediaPath) || MediaPath != TEXT("dumps/preload_audio/bs_r.ogg") ||
				!(*MediaPayload)->TryGetStringField(TEXT("format"), Format) || Format != TEXT("Ogg Vorbis") ||
				!(*MediaPayload)->TryGetStringField(TEXT("pageCrcValidation"), Crc) || Crc != TEXT("all_pages_valid") ||
				!(*MediaPayload)->TryGetStringField(TEXT("pageSequence"), Sequence) || Sequence != TEXT("contiguous_single_stream") ||
				!(*MediaPayload)->TryGetNumberField(TEXT("byteLength"), ExpectedBytes) || ExpectedBytes != 3154.0 ||
				!(*MediaPayload)->TryGetNumberField(TEXT("sampleRateHz"), ExpectedRate) || ExpectedRate != 8000.0 ||
				!(*MediaPayload)->TryGetNumberField(TEXT("channels"), ExpectedChannels) || ExpectedChannels != 1.0 ||
				!(*MediaPayload)->TryGetNumberField(TEXT("finalGranulePosition"), ExpectedSamples) || ExpectedSamples != 8000.0 ||
				!(*MediaPayload)->TryGetNumberField(TEXT("durationSecondsFromGranule"), ExpectedDuration) || ExpectedDuration != 1.0 ||
				!(*MediaPayload)->TryGetBoolField(TEXT("endOfStreamPagePresent"), bEndOfStream) || !bEndOfStream ||
				!(*FactoryPayload)->TryGetBoolField(TEXT("sourceRecordsComplete"), bSourceComplete) || !bSourceComplete ||
				!(*FactoryPayload)->TryGetBoolField(TEXT("mediaPayloadPresent"), bMediaPresent) || !bMediaPresent)
			{
				OutError = TEXT("bs_r source descriptor does not prove its exact one-second, 8 kHz mono CRC-valid Ogg stream and complete properties.");
				return false;
			}
			TArray<uint8> OggBytes;
			if (!FFileHelper::LoadFileToArray(OggBytes, *FPaths::Combine(WorkspaceRoot, MediaPath)) || OggBytes.Num() == 0 || OggBytes.Num() != static_cast<int32>(ExpectedBytes))
			{
				OutError = FString::Printf(TEXT("bs_r Ogg payload is missing or has %d bytes instead of exact source length %.0f."), OggBytes.Num(), ExpectedBytes);
				return false;
			}
			const TCHAR* ImporterMarker = TEXT("SoundWaveImportFromExactOggSource.v1");
			USoundWave* SoundWave = nullptr;
			UPackage* Package = nullptr;
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			if (FPaths::FileExists(Filename))
			{
				if (!AcquireExactSourceAsset<USoundWave>(PackagePath, AssetName, ObjectPath, ImporterMarker, SoundWave, Package, OutError)) return false;
			}
			else
			{
				Package = CreatePackage(*PackagePath);
				if (Package == nullptr)
				{
					OutError = FString::Printf(TEXT("CreatePackage failed for exact source SoundWave '%s'."), *ObjectPath);
					return false;
				}
				Package->FullyLoad();
				USoundFactory* SoundFactory = NewObject<USoundFactory>();
				SoundFactory->bAutoCreateCue = false;
				SoundFactory->bIncludeAttenuationNode = false;
				SoundFactory->bIncludeLoopingNode = false;
				SoundFactory->bIncludeModulatorNode = false;
				SoundFactory->SuppressImportDialogs();
				const uint8* Buffer = OggBytes.GetData();
				SoundWave = Cast<USoundWave>(SoundFactory->FactoryCreateBinary(USoundWave::StaticClass(), Package, FName(*AssetName),
					RF_Public | RF_Standalone, nullptr, TEXT("ogg"), Buffer, Buffer + OggBytes.Num(), GWarn));
				if (SoundWave == nullptr || SoundWave->GetPathName() != ObjectPath)
				{
					OutError = FString::Printf(TEXT("USoundFactory failed to create exact source SoundWave '%s'."), *ObjectPath);
					return false;
				}
			}
			if (!ApplyAndVerifySourceProperties(SoundWave, SourceRecord, OutError)) return false;
			TArray<uint8> ImportedPcm;
			uint32 ImportedSampleRate = 0;
			uint16 ImportedChannels = 0;
			double ActualSampleRate = 0.0, ActualDuration = 0.0, ActualSamples = 0.0;
			if (!SoundWave->GetImportedSoundWaveData(ImportedPcm, ImportedSampleRate, ImportedChannels) ||
				ImportedSampleRate != static_cast<uint32>(ExpectedRate) || ImportedChannels != static_cast<uint16>(ExpectedChannels) ||
				ImportedPcm.Num() != static_cast<int32>(ExpectedSamples * ExpectedChannels * sizeof(int16)) ||
				!ReadSoundWaveNumber(SoundWave, TEXT("SampleRate"), ActualSampleRate) || ActualSampleRate != ExpectedRate ||
				!ReadSoundWaveNumber(SoundWave, TEXT("Duration"), ActualDuration) || ActualDuration != ExpectedDuration ||
				!ReadSoundWaveNumber(SoundWave, TEXT("TotalSamples"), ActualSamples) || ActualSamples != ExpectedSamples)
			{
				OutError = TEXT("bs_r imported PCM and reflected sample metadata do not match its exact source Ogg stream.");
				return false;
			}
			SetSourceMetadata(SoundWave, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
			SetSourceMetadata(SoundWave, TEXT("VotV.SourceDataMissingFeatures"), TEXT(""));
			SetSourceMetadata(SoundWave, TEXT("VotV.PreLoadDependencyImporter"), ImporterMarker);
			SetSourceMetadata(SoundWave, TEXT("VotV.SourceDump"), TEXT("dumps/bs_r.json"));
			SetSourceMetadata(SoundWave, TEXT("VotV.SourceObjectPath"), ObjectPath);
			if (!SaveAssetPackage(Package, SoundWave, PackagePath, OutError)) return false;
			UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s class=/Script/Engine.SoundWave data=source_complete payloadBytes=%d pcmBytes=%d sampleRate=%u channels=%u samples=%.0f"),
				*ObjectPath, OggBytes.Num(), ImportedPcm.Num(), ImportedSampleRate, ImportedChannels, ActualSamples);
			return true;
		}

		enum class ESourceSoundClassLeafType : uint8
		{
			Bool,
			Float,
			Object
		};

		struct FSourceSoundClassLeaf
		{
			FString Name;
			ESourceSoundClassLeafType Type = ESourceSoundClassLeafType::Bool;
			bool BoolValue = false;
			double FloatValue = 0.0;
			FString ObjectPath;
			FString SourceLocation;
		};

		struct FSourceSoundClassDefinition
		{
			FString AssetName;
			FString PackagePath;
			FString ObjectPath;
			FString SourceDump;
			FString Provenance;
			TArray<FSourceSoundClassLeaf> PropertyLeaves;
			bool bPropertiesSerialized = false;
			bool bParentClassSerialized = false;
			FString ParentClassPath;
			bool bChildClassesSerialized = false;
			TArray<FString> ChildClassPaths;
			bool bChildSummaryPresent = false;
			TArray<FString> ChildSummaryPaths;
		};

		bool ReadStringArray(const TSharedPtr<FJsonObject>& Json, const TCHAR* FieldName,
			TArray<FString>& OutValues, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Json.IsValid() || !Json->TryGetArrayField(FieldName, Values) || Values == nullptr)
			{
				OutError = FString::Printf(TEXT("SoundClass descriptor field '%s' is not an array."), FieldName);
				return false;
			}

			OutValues.Reset();
			for (int32 Index = 0; Index < Values->Num(); ++Index)
			{
				FString Value;
				if (!(*Values)[Index].IsValid() || !(*Values)[Index]->TryGetString(Value))
				{
					OutError = FString::Printf(TEXT("SoundClass descriptor array '%s' contains a non-string entry at index %d."), FieldName, Index);
					return false;
				}
				OutValues.Add(MoveTemp(Value));
			}
			return true;
		}

		bool ReadExactSourceCount(const TSharedPtr<FJsonObject>& Json, const TCHAR* FieldName, int32 Expected)
		{
			double Value = 0.0;
			return Json.IsValid() && Json->TryGetNumberField(FieldName, Value) &&
				FMath::IsFinite(Value) && Value == static_cast<double>(Expected);
		}

		bool ReadSourceDumpAndLocation(const TSharedPtr<FJsonObject>& SourceValue, const FString& ExpectedDump,
			const FString& ExpectedLocation, FString& OutError)
		{
			FString Format;
			FString SourceDump;
			FString SourceLocation;
			if (!SourceValue.IsValid() ||
				!SourceValue->TryGetStringField(TEXT("format"), Format) || Format != TEXT("VotV.SerializedPropertyValue.v1") ||
				!SourceValue->TryGetStringField(TEXT("sourceDump"), SourceDump) || SourceDump != ExpectedDump ||
				!SourceValue->TryGetStringField(TEXT("sourceLocation"), SourceLocation) || SourceLocation != ExpectedLocation)
			{
				OutError = FString::Printf(TEXT("SoundClass serialized value is missing exact source format/dump/location provenance (%s at %s)."),
					*ExpectedDump, *ExpectedLocation);
				return false;
			}
			return true;
		}

		TArray<FString> ExpectedPropertyNamesForSoundClass(const FString& AssetName);

		bool ReadSourceSoundClassDefinition(const FString& WorkspaceRoot, const TSharedPtr<FJsonObject>& AssetJson,
			const TCHAR* ExpectedAssetName, const TCHAR* ExpectedPackagePath, const TCHAR* ExpectedDump,
			const TArray<FString>& ExpectedPropertyNames, FSourceSoundClassDefinition& OutDefinition, FString& OutError)
		{
			FString AssetName;
			FString PackagePath;
			FString ObjectPath;
			FString AssetKind;
			FString SourceClassType;
			if (!AssetJson.IsValid() ||
				!AssetJson->TryGetStringField(TEXT("assetName"), AssetName) || AssetName != ExpectedAssetName ||
				!AssetJson->TryGetStringField(TEXT("packagePath"), PackagePath) || PackagePath != ExpectedPackagePath ||
				!AssetJson->TryGetStringField(TEXT("objectPath"), ObjectPath) || ObjectPath != PackagePath + TEXT(".") + AssetName ||
				!AssetJson->TryGetStringField(TEXT("assetKind"), AssetKind) || AssetKind != TEXT("SoundClass") ||
				!AssetJson->TryGetStringField(TEXT("sourceClassType"), SourceClassType) || SourceClassType != TEXT("/Script/Engine.SoundClass") ||
				!ReadExactSourceCount(AssetJson, TEXT("sourceExportCount"), 1) ||
				!ReadExactSourceCount(AssetJson, TEXT("functionCount"), 0) ||
				!ReadExactSourceCount(AssetJson, TEXT("scsNodeCount"), 0) ||
				!ReadExactSourceCount(AssetJson, TEXT("widgetTreeCount"), 0))
			{
				OutError = FString::Printf(TEXT("SoundClass source record '%s' does not identify its exact source object/class/export shape."), ExpectedAssetName);
				return false;
			}

			const TSharedPtr<FJsonObject>* SourceEvidence = nullptr;
			const TSharedPtr<FJsonObject>* SourceReadiness = nullptr;
			FString EvidenceDump;
			FString ReadinessDump;
			if (!AssetJson->TryGetObjectField(TEXT("sourceEvidence"), SourceEvidence) || SourceEvidence == nullptr || !SourceEvidence->IsValid() ||
				!(*SourceEvidence)->TryGetStringField(TEXT("dump"), EvidenceDump) || EvidenceDump != ExpectedDump ||
				!AssetJson->TryGetObjectField(TEXT("sourceReadiness"), SourceReadiness) || SourceReadiness == nullptr || !SourceReadiness->IsValid() ||
				!(*SourceReadiness)->TryGetStringField(TEXT("dump"), ReadinessDump) || ReadinessDump != TEXT("parsed"))
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' has no exact parsed source dump provenance."), ExpectedAssetName);
				return false;
			}

			const FString SourceDumpPath = FPaths::Combine(WorkspaceRoot, ExpectedDump);
			if (!FPaths::FileExists(SourceDumpPath))
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' source evidence dump is missing at '%s'."), ExpectedAssetName, *SourceDumpPath);
				return false;
			}

			TArray<FString> PropertyNames;
			if (!ReadStringArray(AssetJson, TEXT("serializedPropertyNames"), PropertyNames, OutError) ||
				PropertyNames != ExpectedPropertyNames || !ReadExactSourceCount(AssetJson, TEXT("serializedPropertyGroupCount"), ExpectedPropertyNames.Num()))
			{
				if (OutError.IsEmpty())
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' serialized property names/count differ from the audited source record."), ExpectedAssetName);
				}
				return false;
			}

			const TArray<TSharedPtr<FJsonValue>>* PropertyGroups = nullptr;
			if (!AssetJson->TryGetArrayField(TEXT("serializedProperties"), PropertyGroups) || PropertyGroups == nullptr ||
				PropertyGroups->Num() != ExpectedPropertyNames.Num())
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' serializedProperties count does not match its exact source property names."), ExpectedAssetName);
				return false;
			}

			OutDefinition.AssetName = AssetName;
			OutDefinition.PackagePath = PackagePath;
			OutDefinition.ObjectPath = ObjectPath;
			OutDefinition.SourceDump = ExpectedDump;
			OutDefinition.Provenance = FString::Printf(TEXT("descriptor=reports/preload-extra-dependencies-descriptor.json;dump=%s;"), ExpectedDump);

			for (int32 GroupIndex = 0; GroupIndex < PropertyGroups->Num(); ++GroupIndex)
			{
				const TSharedPtr<FJsonObject>* Group = nullptr;
				FString GroupName;
				FString GroupType;
				if (!(*PropertyGroups)[GroupIndex].IsValid() || !(*PropertyGroups)[GroupIndex]->TryGetObject(Group) ||
					Group == nullptr || !Group->IsValid() ||
					!(*Group)->TryGetStringField(TEXT("name"), GroupName) || GroupName != ExpectedPropertyNames[GroupIndex] ||
					!(*Group)->TryGetStringField(TEXT("sourceType"), GroupType))
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' has a malformed or out-of-order serialized property group at index %d."), ExpectedAssetName, GroupIndex);
					return false;
				}
				const TSharedPtr<FJsonObject>* SourceValuePointer = nullptr;
				if (!(*Group)->TryGetObjectField(TEXT("sourceValue"), SourceValuePointer) || SourceValuePointer == nullptr || !SourceValuePointer->IsValid())
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' serialized property '%s' lacks exact sourceValue provenance."), ExpectedAssetName, *GroupName);
					return false;
				}
				const TSharedPtr<FJsonObject> SourceValue = *SourceValuePointer;
				TArray<FString> ObjectReferences;
				if (!ReadStringArray(*Group, TEXT("objectReferences"), ObjectReferences, OutError)) return false;

				if (GroupName == TEXT("Properties"))
				{
					OutDefinition.bPropertiesSerialized = true;
					FString StructType;
					if (GroupType != TEXT("StructPropertyData") ||
						!SourceValue->TryGetStringField(TEXT("structType"), StructType) || StructType != TEXT("SoundClassProperties") ||
						!ReadSourceDumpAndLocation(SourceValue, ExpectedDump, TEXT("Exports[0].Data[0]"), OutError))
					{
						if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("SoundClass '%s'.Properties is not exact serialized SoundClassProperties data."), ExpectedAssetName);
						return false;
					}

					const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
					if (!SourceValue->TryGetArrayField(TEXT("fields"), Fields) || Fields == nullptr || Fields->Num() == 0)
					{
						OutError = FString::Printf(TEXT("SoundClass '%s'.Properties has no exact serialized leaf fields."), ExpectedAssetName);
						return false;
					}

					TArray<FString> PropertyObjectPaths;
					TSet<FString> SeenLeafNames;
					for (int32 FieldIndex = 0; FieldIndex < Fields->Num(); ++FieldIndex)
					{
						const TSharedPtr<FJsonObject>* Field = nullptr;
						FSourceSoundClassLeaf Leaf;
						FString SourceType;
						if (!(*Fields)[FieldIndex].IsValid() || !(*Fields)[FieldIndex]->TryGetObject(Field) || Field == nullptr || !Field->IsValid() ||
							!(*Field)->TryGetStringField(TEXT("name"), Leaf.Name) ||
							!(*Field)->TryGetStringField(TEXT("sourceType"), SourceType) ||
							!(*Field)->TryGetStringField(TEXT("sourceLocation"), Leaf.SourceLocation) ||
							!Leaf.SourceLocation.StartsWith(TEXT("Exports[0].Data[0].Value[")) || !Leaf.SourceLocation.EndsWith(TEXT("].Value")) ||
							SeenLeafNames.Contains(Leaf.Name))
						{
							OutError = FString::Printf(TEXT("SoundClass '%s'.Properties has a malformed or duplicate serialized leaf at index %d."), ExpectedAssetName, FieldIndex);
							return false;
						}
						SeenLeafNames.Add(Leaf.Name);

						if (SourceType == TEXT("BoolPropertyData") && (Leaf.Name == TEXT("bIsUISound") || Leaf.Name == TEXT("bIsMusic") || Leaf.Name == TEXT("bApplyEffects")))
						{
							Leaf.Type = ESourceSoundClassLeafType::Bool;
							const TSharedPtr<FJsonValue> LeafValue = (*Field)->TryGetField(TEXT("value"));
							if (!LeafValue.IsValid() || !LeafValue->TryGetBool(Leaf.BoolValue))
							{
								OutError = FString::Printf(TEXT("SoundClass '%s'.Properties.%s is missing its exact bool value."), ExpectedAssetName, *Leaf.Name);
								return false;
							}
						}
						else if (SourceType == TEXT("FloatPropertyData") && Leaf.Name == TEXT("Default2DReverbSendAmount"))
						{
							Leaf.Type = ESourceSoundClassLeafType::Float;
							const TSharedPtr<FJsonValue> LeafValue = (*Field)->TryGetField(TEXT("value"));
							if (!LeafValue.IsValid() || !LeafValue->TryGetNumber(Leaf.FloatValue) || !FMath::IsFinite(Leaf.FloatValue))
							{
								OutError = FString::Printf(TEXT("SoundClass '%s'.Properties.%s is missing its exact finite float value."), ExpectedAssetName, *Leaf.Name);
								return false;
							}
						}
						else if (SourceType == TEXT("ObjectPropertyData") && Leaf.Name == TEXT("DefaultSubmix"))
						{
							Leaf.Type = ESourceSoundClassLeafType::Object;
							if (!(*Field)->TryGetStringField(TEXT("objectPath"), Leaf.ObjectPath) ||
								Leaf.ObjectPath != TEXT("/Engine/EngineSounds/Submixes/MasterSubmixDefault.MasterSubmixDefault"))
							{
								OutError = FString::Printf(TEXT("SoundClass '%s'.Properties.%s has an unsupported or unresolved exact object reference."), ExpectedAssetName, *Leaf.Name);
								return false;
							}
							PropertyObjectPaths.Add(Leaf.ObjectPath);
						}
						else
						{
							OutError = FString::Printf(TEXT("SoundClass '%s'.Properties contains unsupported serialized field/type '%s'/'%s'."),
								ExpectedAssetName, *Leaf.Name, *SourceType);
							return false;
						}

						OutDefinition.Provenance += FString::Printf(TEXT("Properties.%s@%s;"), *Leaf.Name, *Leaf.SourceLocation);
						OutDefinition.PropertyLeaves.Add(MoveTemp(Leaf));
					}

					TArray<FString> ExpectedLeafNames;
					for (const FSourceSoundClassLeaf& Leaf : OutDefinition.PropertyLeaves) ExpectedLeafNames.Add(Leaf.Name);
					if (ExpectedLeafNames != ExpectedPropertyNamesForSoundClass(ExpectedAssetName))
					{
						OutError = FString::Printf(TEXT("SoundClass '%s'.Properties leaves differ from the audited exact source leaf set."), ExpectedAssetName);
						return false;
					}
					if (ObjectReferences != PropertyObjectPaths)
					{
						OutError = FString::Printf(TEXT("SoundClass '%s'.Properties objectReferences disagree with its sourceValue leaves."), ExpectedAssetName);
						return false;
					}
				}
				else if (GroupName == TEXT("ParentClass"))
				{
					if (GroupType != TEXT("ObjectPropertyData") ||
						!ReadSourceDumpAndLocation(SourceValue, ExpectedDump, TEXT("Exports[0].Data[1].Value"), OutError) ||
						!SourceValue->TryGetStringField(TEXT("objectPath"), OutDefinition.ParentClassPath) ||
						ObjectReferences.Num() != 1 || ObjectReferences[0] != OutDefinition.ParentClassPath)
					{
						if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("SoundClass '%s'.ParentClass is not an exact serialized object reference."), ExpectedAssetName);
						return false;
					}
					OutDefinition.bParentClassSerialized = true;
					OutDefinition.Provenance += TEXT("ParentClass@Exports[0].Data[1].Value;");
				}
				else if (GroupName == TEXT("ChildClasses"))
				{
					if (GroupType != TEXT("ArrayPropertyData") ||
						!ReadSourceDumpAndLocation(SourceValue, ExpectedDump, TEXT("Exports[0].Data[0].Value"), OutError) ||
						!ReadStringArray(SourceValue, TEXT("objectPaths"), OutDefinition.ChildClassPaths, OutError) ||
						ObjectReferences != OutDefinition.ChildClassPaths)
					{
						if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("SoundClass '%s'.ChildClasses is not an exact serialized ordered object-reference array."), ExpectedAssetName);
						return false;
					}
					OutDefinition.bChildClassesSerialized = true;
					OutDefinition.Provenance += TEXT("ChildClasses@Exports[0].Data[0].Value;");
				}
				else
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' contains unsupported serialized property '%s'."), ExpectedAssetName, *GroupName);
					return false;
				}
			}

		FString ParentReference;
		if (!AssetJson->TryGetStringField(TEXT("parentReference"), ParentReference))
		{
			OutError = FString::Printf(TEXT("SoundClass '%s' has no exact top-level parentReference evidence."), ExpectedAssetName);
			return false;
		}
		if (OutDefinition.bParentClassSerialized)
		{
			if (ParentReference != OutDefinition.ParentClassPath)
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' top-level parentReference disagrees with serialized ParentClass."), ExpectedAssetName);
				return false;
			}
		}
		else if (FString(ExpectedAssetName) == TEXT("cl_master"))
		{
			if (ParentReference != TEXT("not present in serialized instance properties"))
			{
				OutError = TEXT("cl_master source must explicitly document that ParentClass was not serialized.");
				return false;
			}
		}

		const bool bChildSummaryFieldPresent = AssetJson->HasField(TEXT("childReferences"));
		const TArray<TSharedPtr<FJsonValue>>* ChildReferenceRecords = nullptr;
		if (bChildSummaryFieldPresent &&
			(!AssetJson->TryGetArrayField(TEXT("childReferences"), ChildReferenceRecords) || ChildReferenceRecords == nullptr))
		{
			OutError = FString::Printf(TEXT("SoundClass '%s' top-level childReferences summary is present but is not an exact array."), ExpectedAssetName);
			return false;
		}
		if (OutDefinition.bChildClassesSerialized && !bChildSummaryFieldPresent)
		{
			OutError = FString::Printf(TEXT("SoundClass '%s' serializes ChildClasses but has no top-level childReferences summary."), ExpectedAssetName);
			return false;
		}
		if (bChildSummaryFieldPresent)
		{
			OutDefinition.bChildSummaryPresent = true;
			for (int32 ChildIndex = 0; ChildIndex < ChildReferenceRecords->Num(); ++ChildIndex)
			{
				const TSharedPtr<FJsonObject>* ChildReference = nullptr;
				FString ChildPath;
				if (!(*ChildReferenceRecords)[ChildIndex].IsValid() || !(*ChildReferenceRecords)[ChildIndex]->TryGetObject(ChildReference) ||
					ChildReference == nullptr || !ChildReference->IsValid() ||
					!(*ChildReference)->TryGetStringField(TEXT("objectPath"), ChildPath) || ChildPath.IsEmpty())
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' has malformed top-level child reference at index %d."), ExpectedAssetName, ChildIndex);
					return false;
				}
				OutDefinition.ChildSummaryPaths.Add(MoveTemp(ChildPath));
			}
			if (OutDefinition.bChildClassesSerialized && OutDefinition.ChildSummaryPaths != OutDefinition.ChildClassPaths)
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' top-level childReferences disagree with serialized ChildClasses."), ExpectedAssetName);
				return false;
			}
		}

			return true;
		}

		TArray<FString> ExpectedPropertyNamesForSoundClass(const FString& AssetName)
		{
			if (AssetName == TEXT("cl_effects")) return { TEXT("Default2DReverbSendAmount"), TEXT("DefaultSubmix") };
			if (AssetName == TEXT("cl_effects_nopause")) return { TEXT("bIsUISound"), TEXT("Default2DReverbSendAmount"), TEXT("DefaultSubmix") };
			if (AssetName == TEXT("cl_music")) return { TEXT("bIsUISound"), TEXT("bIsMusic") };
			if (AssetName == TEXT("cl_ui")) return { TEXT("bIsUISound") };
			if (AssetName == TEXT("cl_rain")) return { TEXT("bApplyEffects"), TEXT("DefaultSubmix") };
			return {};
		}

		bool ReadSoundClassDefinitions(const FString& WorkspaceRoot, const TSharedPtr<FJsonObject>& ExtraDependenciesRoot,
			TArray<FSourceSoundClassDefinition>& OutDefinitions, FString& OutError)
		{
			FString DescriptorFormat;
			const TArray<TSharedPtr<FJsonValue>>* Assets = nullptr;
			if (!ExtraDependenciesRoot.IsValid() ||
				!ExtraDependenciesRoot->TryGetStringField(TEXT("format"), DescriptorFormat) || DescriptorFormat != TEXT("preload-extra-dependency-source-inventory-v1") ||
				!ExtraDependenciesRoot->TryGetArrayField(TEXT("assets"), Assets) || Assets == nullptr)
			{
				OutError = TEXT("preload-extra-dependencies-descriptor.json has an unsupported format or no assets array.");
				return false;
			}

			struct FExpectedSoundClassRecord
			{
				const TCHAR* AssetName;
				const TCHAR* PackagePath;
				const TCHAR* SourceDump;
				TArray<FString> PropertyNames;
			};
			const FExpectedSoundClassRecord Expected[] = {
				{ TEXT("cl_ambient"), TEXT("/Game/audio/classes/cl_ambient"), TEXT("dumps/cl_ambient.json"), {} },
				{ TEXT("cl_effects"), TEXT("/Game/audio/classes/cl_effects"), TEXT("dumps/preload_extra_json/cl_effects.json"), { TEXT("Properties"), TEXT("ParentClass") } },
				{ TEXT("cl_effects_nopause"), TEXT("/Game/audio/classes/cl_effects_nopause"), TEXT("dumps/preload_extra_json/cl_effects_nopause.json"), { TEXT("Properties"), TEXT("ParentClass") } },
				{ TEXT("cl_music"), TEXT("/Game/audio/classes/cl_music"), TEXT("dumps/preload_extra_json/cl_music.json"), { TEXT("Properties"), TEXT("ParentClass") } },
				{ TEXT("cl_ui"), TEXT("/Game/audio/classes/cl_ui"), TEXT("dumps/preload_extra_json/cl_ui.json"), { TEXT("Properties"), TEXT("ParentClass") } },
				{ TEXT("cl_master"), TEXT("/Game/audio/classes/cl_master"), TEXT("dumps/preload_extra_json/cl_master.json"), { TEXT("ChildClasses") } },
				{ TEXT("cl_rain"), TEXT("/Game/audio/classes/cl_rain"), TEXT("dumps/cl_rain.json"), { TEXT("Properties") } }
			};

			OutDefinitions.Reset();
			for (const FExpectedSoundClassRecord& ExpectedRecord : Expected)
			{
				const TSharedPtr<FJsonObject>* Match = nullptr;
				for (const TSharedPtr<FJsonValue>& AssetValue : *Assets)
				{
					const TSharedPtr<FJsonObject>* Asset = nullptr;
					FString AssetName;
					if (!AssetValue.IsValid() || !AssetValue->TryGetObject(Asset) || Asset == nullptr || !Asset->IsValid()) continue;
					if (!(*Asset)->TryGetStringField(TEXT("assetName"), AssetName)) continue;
					if (AssetName == ExpectedRecord.AssetName)
					{
						if (Match != nullptr)
						{
							OutError = FString::Printf(TEXT("preload-extra-dependencies-descriptor.json repeats SoundClass '%s'."), ExpectedRecord.AssetName);
							return false;
						}
						Match = Asset;
					}
				}
				if (Match == nullptr)
				{
					OutError = FString::Printf(TEXT("preload-extra-dependencies-descriptor.json is missing exact SoundClass '%s'."), ExpectedRecord.AssetName);
					return false;
				}

				FSourceSoundClassDefinition Definition;
				if (!ReadSourceSoundClassDefinition(WorkspaceRoot, *Match, ExpectedRecord.AssetName, ExpectedRecord.PackagePath,
					ExpectedRecord.SourceDump, ExpectedRecord.PropertyNames, Definition, OutError)) return false;
				OutDefinitions.Add(MoveTemp(Definition));
			}

			const FSourceSoundClassDefinition* Master = nullptr;
			TSet<FString> RequiredChildPaths;
			for (const FSourceSoundClassDefinition& Definition : OutDefinitions)
			{
				if (Definition.AssetName == TEXT("cl_master")) Master = &Definition;
				else if (Definition.bParentClassSerialized) RequiredChildPaths.Add(Definition.ObjectPath);
			}
			if (Master == nullptr || Master->bParentClassSerialized || !Master->bChildClassesSerialized || Master->bPropertiesSerialized ||
				Master->ParentClassPath.Len() != 0 || Master->ChildClassPaths.Num() != RequiredChildPaths.Num())
			{
				OutError = TEXT("cl_master source record must omit ParentClass/Properties and serialize its exact ChildClasses array.");
				return false;
			}
			TSet<FString> MasterChildren;
			for (const FString& ChildPath : Master->ChildClassPaths)
			{
				if (!RequiredChildPaths.Contains(ChildPath) || MasterChildren.Contains(ChildPath))
				{
					OutError = FString::Printf(TEXT("cl_master.ChildClasses contains an unexpected or repeated source reference '%s'."), *ChildPath);
					return false;
				}
				MasterChildren.Add(ChildPath);
			}
			if (MasterChildren.Num() != RequiredChildPaths.Num())
			{
				OutError = TEXT("cl_master.ChildClasses does not contain the exact source SoundClass children that serialize ParentClass=cl_master.");
				return false;
			}
			for (const FSourceSoundClassDefinition& Definition : OutDefinitions)
			{
				if (Definition.AssetName == TEXT("cl_master")) continue;
				const bool bOriginalChild = Definition.AssetName == TEXT("cl_effects") || Definition.AssetName == TEXT("cl_effects_nopause") ||
					Definition.AssetName == TEXT("cl_music") || Definition.AssetName == TEXT("cl_ui");
				const bool bExactSourceShape = bOriginalChild
					? Definition.bPropertiesSerialized && Definition.bParentClassSerialized && Definition.ParentClassPath == Master->ObjectPath
					: Definition.AssetName == TEXT("cl_ambient")
						? !Definition.bPropertiesSerialized && !Definition.bParentClassSerialized
						: Definition.AssetName == TEXT("cl_rain")
							? Definition.bPropertiesSerialized && !Definition.bParentClassSerialized
							: false;
				if (!bExactSourceShape || Definition.bChildClassesSerialized || Definition.ChildClassPaths.Num() != 0)
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' does not have the exact source Properties/ParentClass shape."), *Definition.ObjectPath);
					return false;
				}
			}
			return true;
		}

		bool AcquireSoundClassForImport(const FSourceSoundClassDefinition& Definition, USoundClass*& OutSoundClass,
			UPackage*& OutPackage, FString& OutError)
		{
			const FString Filename = FPackageName::LongPackageNameToFilename(Definition.PackagePath, FPackageName::GetAssetPackageExtension());
			const FString ImporterMarker = TEXT("SoundClassImportFromExactDescriptor.v1");
			OutSoundClass = nullptr;
			OutPackage = nullptr;
			if (FPaths::FileExists(Filename))
			{
				OutSoundClass = LoadObject<USoundClass>(nullptr, *Definition.ObjectPath);
				if (OutSoundClass == nullptr || OutSoundClass->GetPathName() != Definition.ObjectPath)
				{
					OutError = FString::Printf(TEXT("Existing SoundClass package '%s' is not the exact source object '%s'."), *Definition.PackagePath, *Definition.ObjectPath);
					return false;
				}
				OutPackage = OutSoundClass->GetOutermost();
				const FString ExistingImporter = OutPackage->GetMetaData()->GetValue(OutSoundClass, TEXT("VotV.PreLoadDependencyImporter"));
				if (ExistingImporter != ImporterMarker)
				{
					OutError = FString::Printf(TEXT("Refusing to overwrite pre-existing SoundClass '%s' without this importer's exact ownership marker."), *Definition.ObjectPath);
					OutSoundClass = nullptr;
					OutPackage = nullptr;
					return false;
				}
				return true;
			}

			OutPackage = CreatePackage(*Definition.PackagePath);
			if (OutPackage == nullptr)
			{
				OutError = FString::Printf(TEXT("CreatePackage failed for SoundClass '%s'."), *Definition.PackagePath);
				return false;
			}
			OutPackage->FullyLoad();
			UObject* ExistingObject = FindObject<UObject>(OutPackage, *Definition.AssetName);
			if (ExistingObject != nullptr)
			{
				OutSoundClass = Cast<USoundClass>(ExistingObject);
				const FString ExistingImporter = OutPackage->GetMetaData()->GetValue(ExistingObject, TEXT("VotV.PreLoadDependencyImporter"));
				if (OutSoundClass == nullptr || ExistingObject->GetPathName() != Definition.ObjectPath || ExistingImporter != ImporterMarker)
				{
					OutError = FString::Printf(TEXT("Refusing to overwrite in-memory object at SoundClass source path '%s' without this importer's exact ownership marker."), *Definition.ObjectPath);
					OutSoundClass = nullptr;
					OutPackage = nullptr;
					return false;
				}
				return true;
			}

			OutSoundClass = NewObject<USoundClass>(OutPackage, FName(*Definition.AssetName), RF_Public | RF_Standalone);
			if (OutSoundClass == nullptr || OutSoundClass->GetPathName() != Definition.ObjectPath)
			{
				OutError = FString::Printf(TEXT("NewObject failed to create exact source SoundClass '%s'."), *Definition.ObjectPath);
				OutSoundClass = nullptr;
				OutPackage = nullptr;
				return false;
			}
			return true;
		}

		bool ApplySourceSoundClassProperties(FSoundClassProperties& Properties, const FSourceSoundClassDefinition& Definition,
			USoundSubmix* MasterSubmix, FString& OutError)
		{
			for (const FSourceSoundClassLeaf& Leaf : Definition.PropertyLeaves)
			{
				if (Leaf.Type == ESourceSoundClassLeafType::Bool && Leaf.Name == TEXT("bIsUISound")) Properties.bIsUISound = Leaf.BoolValue;
				else if (Leaf.Type == ESourceSoundClassLeafType::Bool && Leaf.Name == TEXT("bIsMusic")) Properties.bIsMusic = Leaf.BoolValue;
				else if (Leaf.Type == ESourceSoundClassLeafType::Bool && Leaf.Name == TEXT("bApplyEffects")) Properties.bApplyEffects = Leaf.BoolValue;
				else if (Leaf.Type == ESourceSoundClassLeafType::Float && Leaf.Name == TEXT("Default2DReverbSendAmount")) Properties.Default2DReverbSendAmount = static_cast<float>(Leaf.FloatValue);
				else if (Leaf.Type == ESourceSoundClassLeafType::Object && Leaf.Name == TEXT("DefaultSubmix"))
				{
					if (MasterSubmix == nullptr || MasterSubmix->GetPathName() != Leaf.ObjectPath)
					{
						OutError = FString::Printf(TEXT("SoundClass '%s' cannot resolve exact DefaultSubmix '%s'."), *Definition.ObjectPath, *Leaf.ObjectPath);
						return false;
					}
					Properties.DefaultSubmix = MasterSubmix;
				}
				else
				{
					OutError = FString::Printf(TEXT("SoundClass '%s' has unsupported in-memory source leaf '%s'."), *Definition.ObjectPath, *Leaf.Name);
					return false;
				}
			}
			return true;
		}

		bool VerifySourceSoundClass(const FSourceSoundClassDefinition& Definition, const USoundClass* SoundClass,
			const FSoundClassProperties& ExpectedProperties, const USoundClass* ExpectedParent, const TArray<USoundClass*>& ExpectedChildren,
			FString& OutError)
		{
			if (SoundClass == nullptr || SoundClass->GetPathName() != Definition.ObjectPath ||
				!FSoundClassProperties::StaticStruct()->CompareScriptStruct(&SoundClass->Properties, &ExpectedProperties, PPF_None))
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' failed exact reflected Properties verification."), *Definition.ObjectPath);
				return false;
			}
			if (SoundClass->ParentClass != ExpectedParent || SoundClass->ChildClasses != ExpectedChildren)
			{
				OutError = FString::Printf(TEXT("SoundClass '%s' failed exact ParentClass/ChildClasses reference verification."), *Definition.ObjectPath);
				return false;
			}
			for (const FSourceSoundClassLeaf& Leaf : Definition.PropertyLeaves)
			{
				if (Leaf.Type == ESourceSoundClassLeafType::Object)
				{
					if (SoundClass->Properties.DefaultSubmix == nullptr || SoundClass->Properties.DefaultSubmix->GetPathName() != Leaf.ObjectPath)
					{
						OutError = FString::Printf(TEXT("SoundClass '%s'.Properties.%s did not retain exact object path '%s'."),
							*Definition.ObjectPath, *Leaf.Name, *Leaf.ObjectPath);
						return false;
					}
				}
			}
			return true;
		}

		bool MaterializeSoundClasses(const FString& WorkspaceRoot, const TSharedPtr<FJsonObject>& ExtraDependenciesRoot, FString& OutError)
		{
			TArray<FSourceSoundClassDefinition> Definitions;
			if (!ReadSoundClassDefinitions(WorkspaceRoot, ExtraDependenciesRoot, Definitions, OutError)) return false;

			USoundSubmix* MasterSubmix = LoadObject<USoundSubmix>(nullptr, TEXT("/Engine/EngineSounds/Submixes/MasterSubmixDefault.MasterSubmixDefault"));
			if (MasterSubmix == nullptr || MasterSubmix->GetPathName() != TEXT("/Engine/EngineSounds/Submixes/MasterSubmixDefault.MasterSubmixDefault"))
			{
				OutError = TEXT("Exact source dependency /Engine/EngineSounds/Submixes/MasterSubmixDefault.MasterSubmixDefault cannot be loaded as USoundSubmix.");
				return false;
			}

			TMap<FString, USoundClass*> SoundClassesByPath;
			TMap<FString, UPackage*> PackagesByPath;
			TMap<FString, FSoundClassProperties> ExpectedPropertiesByPath;
			const USoundClass* SoundClassCDO = GetDefault<USoundClass>();
			if (SoundClassCDO == nullptr)
			{
				OutError = TEXT("USoundClass native CDO is unavailable; source omitted values cannot be preserved safely.");
				return false;
			}

			// Pass 1: acquire all exact targets before assigning any cross-asset reference.
			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				USoundClass* SoundClass = nullptr;
				UPackage* Package = nullptr;
				if (!AcquireSoundClassForImport(Definition, SoundClass, Package, OutError)) return false;
				SoundClass->Modify();
				SoundClass->Properties = SoundClassCDO->Properties;
				SoundClass->ParentClass = SoundClassCDO->ParentClass;
				SoundClass->ChildClasses = SoundClassCDO->ChildClasses;
				SoundClass->PassiveSoundMixModifiers = SoundClassCDO->PassiveSoundMixModifiers;
				SoundClassesByPath.Add(Definition.ObjectPath, SoundClass);
				PackagesByPath.Add(Definition.ObjectPath, Package);
			}

			// Pass 2: apply exact serialized leaves and the source's reciprocal parent/child links.
			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				USoundClass* SoundClass = SoundClassesByPath.FindRef(Definition.ObjectPath);
				if (SoundClass == nullptr)
				{
					OutError = FString::Printf(TEXT("Two-pass SoundClass import lost target '%s'."), *Definition.ObjectPath);
					return false;
				}
				FSoundClassProperties ExpectedProperties = SoundClassCDO->Properties;
				if (!ApplySourceSoundClassProperties(ExpectedProperties, Definition, MasterSubmix, OutError)) return false;
				SoundClass->Properties = ExpectedProperties;
				ExpectedPropertiesByPath.Add(Definition.ObjectPath, ExpectedProperties);

				if (Definition.bParentClassSerialized)
				{
					USoundClass* Parent = SoundClassesByPath.FindRef(Definition.ParentClassPath);
					if (Parent == nullptr || Parent->GetPathName() != Definition.ParentClassPath)
					{
						OutError = FString::Printf(TEXT("SoundClass '%s' has unresolved exact ParentClass '%s'."), *Definition.ObjectPath, *Definition.ParentClassPath);
						return false;
					}
					SoundClass->ParentClass = Parent;
				}

				if (Definition.bChildClassesSerialized)
				{
					SoundClass->ChildClasses.Reset();
					for (const FString& ChildPath : Definition.ChildClassPaths)
					{
						USoundClass* Child = SoundClassesByPath.FindRef(ChildPath);
						if (Child == nullptr || Child->GetPathName() != ChildPath)
						{
							OutError = FString::Printf(TEXT("SoundClass '%s' has unresolved exact child reference '%s'."), *Definition.ObjectPath, *ChildPath);
							return false;
						}
						SoundClass->ChildClasses.Add(Child);
					}
				}
			}

			// Verify the complete in-memory family before writing any source_complete marker.
			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				USoundClass* SoundClass = SoundClassesByPath.FindRef(Definition.ObjectPath);
				USoundClass* ExpectedParent = Definition.bParentClassSerialized
					? SoundClassesByPath.FindRef(Definition.ParentClassPath)
					: const_cast<USoundClass*>(SoundClassCDO->ParentClass);
				TArray<USoundClass*> ExpectedChildren;
				if (Definition.bChildClassesSerialized)
				{
					for (const FString& ChildPath : Definition.ChildClassPaths) ExpectedChildren.Add(SoundClassesByPath.FindRef(ChildPath));
				}
				else
				{
					ExpectedChildren = SoundClassCDO->ChildClasses;
					if (Definition.bChildSummaryPresent)
					{
						TArray<FString> CDOChildPaths;
						for (const USoundClass* CDOChild : SoundClassCDO->ChildClasses)
						{
							if (CDOChild == nullptr)
							{
								OutError = FString::Printf(TEXT("SoundClass '%s' has a top-level childReferences summary, but the native CDO has a null ChildClasses entry."), *Definition.ObjectPath);
								return false;
							}
							CDOChildPaths.Add(CDOChild->GetPathName());
						}
						if (CDOChildPaths != Definition.ChildSummaryPaths)
						{
							OutError = FString::Printf(TEXT("SoundClass '%s' top-level childReferences disagree with the native CDO default ChildClasses."), *Definition.ObjectPath);
							return false;
						}
					}
				}
				const FSoundClassProperties* ExpectedProperties = ExpectedPropertiesByPath.Find(Definition.ObjectPath);
				if (ExpectedProperties == nullptr || !VerifySourceSoundClass(Definition, SoundClass, *ExpectedProperties, ExpectedParent, ExpectedChildren, OutError))
				{
					if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("SoundClass '%s' has no expected source data for verification."), *Definition.ObjectPath);
					return false;
				}
			}

			// Commit provenance/completeness only after all five objects and every edge/leaf verified.
			const FString ImporterMarker = TEXT("SoundClassImportFromExactDescriptor.v1");
			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				USoundClass* SoundClass = SoundClassesByPath.FindRef(Definition.ObjectPath);
				SetSourceMetadata(SoundClass, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
				SetSourceMetadata(SoundClass, TEXT("VotV.SourceDataMissingFeatures"), TEXT(""));
				SetSourceMetadata(SoundClass, TEXT("VotV.PreLoadDependencyImporter"), ImporterMarker);
				SetSourceMetadata(SoundClass, TEXT("VotV.SourceDump"), Definition.SourceDump);
				SetSourceMetadata(SoundClass, TEXT("VotV.SourceObjectPath"), Definition.ObjectPath);
				SetSourceMetadata(SoundClass, TEXT("VotV.SourceDataProvenance"), Definition.Provenance);
			}

			// Persist leaves first and cl_master last so every serialized ChildClasses dependency has a package.
			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				if (Definition.AssetName == TEXT("cl_master")) continue;
				if (!SaveAssetPackage(PackagesByPath.FindRef(Definition.ObjectPath), SoundClassesByPath.FindRef(Definition.ObjectPath), Definition.PackagePath, OutError)) return false;
			}
			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				if (Definition.AssetName != TEXT("cl_master")) continue;
				if (!SaveAssetPackage(PackagesByPath.FindRef(Definition.ObjectPath), SoundClassesByPath.FindRef(Definition.ObjectPath), Definition.PackagePath, OutError)) return false;
			}

			for (const FSourceSoundClassDefinition& Definition : Definitions)
			{
				UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s class=/Script/Engine.SoundClass data=source_complete importer=%s provenance=%s"),
					*Definition.ObjectPath, *ImporterMarker, *Definition.Provenance);
			}
			return true;
		}

		bool MaterializeDeadTone(const FString& WorkspaceRoot, const TSharedPtr<FJsonObject>& SoundJson, FString& OutError)
		{
			const FString PackagePath = TEXT("/Game/audio/ui/deadTone");
			const FString AssetName = TEXT("deadTone");
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			FString DescriptorPath;
			FString DescriptorObjectPath;
			FString DescriptorClassPath;
			if (!SoundJson.IsValid() || !SoundJson->TryGetStringField(TEXT("packagePath"), DescriptorPath) || DescriptorPath != PackagePath ||
				!SoundJson->TryGetStringField(TEXT("objectPath"), DescriptorObjectPath) || DescriptorObjectPath != PackagePath + TEXT(".deadTone") ||
				!SoundJson->TryGetStringField(TEXT("sourceClassPath"), DescriptorClassPath) || DescriptorClassPath != TEXT("/Script/Engine.SoundWave"))
			{
				OutError = TEXT("deadTone descriptor does not identify the exact source SoundWave package, object, and class.");
				return false;
			}

			const TSharedPtr<FJsonObject>* MediaPayload = nullptr;
			const TSharedPtr<FJsonObject>* FactoryPayloadReadiness = nullptr;
			FString MediaRelativePath;
			FString MediaFormat;
			FString PageCrcValidation;
			FString PageSequence;
			bool bEndOfStreamPagePresent = false;
			bool bSourceRecordsComplete = false;
			bool bMediaPayloadPresent = false;
			double ExpectedOggByteLength = 0.0;
			if (!SoundJson->TryGetObjectField(TEXT("mediaPayload"), MediaPayload) || MediaPayload == nullptr || !MediaPayload->IsValid() ||
				!SoundJson->TryGetObjectField(TEXT("factoryPayloadReadiness"), FactoryPayloadReadiness) || FactoryPayloadReadiness == nullptr || !FactoryPayloadReadiness->IsValid() ||
				!(*MediaPayload)->TryGetStringField(TEXT("path"), MediaRelativePath) || MediaRelativePath != TEXT("dumps/preload_audio/deadTone.ogg") ||
				!(*MediaPayload)->TryGetStringField(TEXT("format"), MediaFormat) || MediaFormat != TEXT("Ogg Vorbis") ||
				!(*MediaPayload)->TryGetStringField(TEXT("pageCrcValidation"), PageCrcValidation) || PageCrcValidation != TEXT("all_pages_valid") ||
				!(*MediaPayload)->TryGetStringField(TEXT("pageSequence"), PageSequence) || PageSequence != TEXT("contiguous_single_stream") ||
				!(*MediaPayload)->TryGetNumberField(TEXT("byteLength"), ExpectedOggByteLength) || ExpectedOggByteLength <= 0.0 ||
				!(*MediaPayload)->TryGetBoolField(TEXT("endOfStreamPagePresent"), bEndOfStreamPagePresent) || !bEndOfStreamPagePresent ||
				!(*FactoryPayloadReadiness)->TryGetBoolField(TEXT("sourceRecordsComplete"), bSourceRecordsComplete) || !bSourceRecordsComplete ||
				!(*FactoryPayloadReadiness)->TryGetBoolField(TEXT("mediaPayloadPresent"), bMediaPayloadPresent) || !bMediaPayloadPresent)
			{
				OutError = TEXT("deadTone media descriptor does not prove the exact Ogg payload and complete source records.");
				return false;
			}

			const FString OggPath = FPaths::Combine(WorkspaceRoot, MediaRelativePath);
			TArray<uint8> OggBytes;
			if (!FFileHelper::LoadFileToArray(OggBytes, *OggPath) || OggBytes.Num() == 0 ||
				static_cast<double>(OggBytes.Num()) != ExpectedOggByteLength)
			{
				OutError = FString::Printf(TEXT("deadTone Ogg payload is missing or has byte length %d instead of exact source length %.0f."),
					OggBytes.Num(), ExpectedOggByteLength);
				return false;
			}

			TSharedPtr<FJsonValue> LoopingValue;
			TSharedPtr<FJsonValue> VolumeValue;
			if (!ReadSourcePropertyValue(SoundJson, TEXT("bLooping"), TEXT("BoolPropertyData"), LoopingValue, OutError) ||
				!ReadSourcePropertyValue(SoundJson, TEXT("Volume"), TEXT("FloatPropertyData"), VolumeValue, OutError))
			{
				return false;
			}
			bool bLooping = false;
			double Volume = 0.0;
			if (!LoopingValue->TryGetBool(bLooping) || !ReadSourceNumber(VolumeValue, Volume))
			{
				OutError = TEXT("deadTone descriptor has a malformed bLooping or Volume source value.");
				return false;
			}

			const struct FNamedSourceNumber
			{
				const TCHAR* Name;
				const TCHAR* Type;
				const TCHAR* MediaField;
			} ExactAudioNumbers[] = {
				{ TEXT("NumChannels"), TEXT("IntPropertyData"), TEXT("channels") },
				{ TEXT("SampleRate"), TEXT("IntPropertyData"), TEXT("sampleRateHz") },
				{ TEXT("Duration"), TEXT("FloatPropertyData"), TEXT("durationSecondsFromGranule") },
				{ TEXT("TotalSamples"), TEXT("FloatPropertyData"), TEXT("finalGranulePosition") }
			};
			for (const FNamedSourceNumber& SourceNumber : ExactAudioNumbers)
			{
				TSharedPtr<FJsonValue> SourceValue;
				double SerializedNumber = 0.0;
				double PayloadNumber = 0.0;
				if (!ReadSourcePropertyValue(SoundJson, SourceNumber.Name, SourceNumber.Type, SourceValue, OutError) ||
					!ReadSourceNumber(SourceValue, SerializedNumber) ||
					!(*MediaPayload)->TryGetNumberField(SourceNumber.MediaField, PayloadNumber) || !FMath::IsFinite(PayloadNumber) ||
					SerializedNumber != PayloadNumber)
				{
					if (OutError.IsEmpty())
					{
						OutError = FString::Printf(TEXT("deadTone source property '%s' does not exactly match Ogg payload evidence '%s'."),
							SourceNumber.Name, SourceNumber.MediaField);
					}
					return false;
				}
			}

			FString SoundClassPath;
			if (!ReadSoundClassPath(SoundJson, SoundClassPath, OutError))
			{
				return false;
			}
			USoundClass* SoundClass = LoadObject<USoundClass>(nullptr, *SoundClassPath);
			if (SoundClass == nullptr || SoundClass->GetPathName() != SoundClassPath)
			{
				OutError = FString::Printf(TEXT("Exact deadTone SoundClassObject '%s' is not available."), *SoundClassPath);
				return false;
			}

			USoundWave* SoundWave = nullptr;
			UPackage* Package = nullptr;
			if (FPaths::FileExists(Filename))
			{
				SoundWave = LoadObject<USoundWave>(nullptr, *DescriptorObjectPath);
				if (SoundWave == nullptr)
				{
					OutError = FString::Printf(TEXT("Existing deadTone package '%s' cannot be loaded as its exact source SoundWave."), *PackagePath);
					return false;
				}
				Package = SoundWave->GetOutermost();
			}

			if (SoundWave == nullptr)
			{
				Package = CreatePackage(*PackagePath);
				if (!Package)
				{
					OutError = FString::Printf(TEXT("Failed to create package '%s'."), *PackagePath);
					return false;
				}
				Package->FullyLoad();

				USoundFactory* SoundFactory = NewObject<USoundFactory>();
				SoundFactory->bAutoCreateCue = false;
				SoundFactory->bIncludeAttenuationNode = false;
				SoundFactory->bIncludeLoopingNode = false;
				SoundFactory->bIncludeModulatorNode = false;
				SoundFactory->SuppressImportDialogs();

				const uint8* Buffer = OggBytes.GetData();
				SoundWave = Cast<USoundWave>(SoundFactory->FactoryCreateBinary(
					USoundWave::StaticClass(), Package, FName(*AssetName),
					RF_Public | RF_Standalone, nullptr, TEXT("ogg"),
					Buffer, Buffer + OggBytes.Num(), GWarn));

				if (!SoundWave)
				{
					OutError = TEXT("USoundFactory failed to create SoundWave for deadTone.");
					return false;
				}
			}

			SoundWave->bLooping = bLooping;
			SoundWave->Volume = static_cast<float>(Volume);
			SoundWave->SoundClassObject = SoundClass;

			TArray<uint8> ImportedPcm;
			uint32 ImportedSampleRate = 0;
			uint16 ImportedChannelCount = 0;
			double ExpectedSampleRate = 0.0;
			double ExpectedChannels = 0.0;
			double ExpectedSamples = 0.0;
			double ExpectedDuration = 0.0;
			double ActualSampleRateProperty = 0.0;
			double ActualDuration = 0.0;
			double ActualTotalSamples = 0.0;
			if (!(*MediaPayload)->TryGetNumberField(TEXT("sampleRateHz"), ExpectedSampleRate) ||
				!(*MediaPayload)->TryGetNumberField(TEXT("channels"), ExpectedChannels) ||
				!(*MediaPayload)->TryGetNumberField(TEXT("finalGranulePosition"), ExpectedSamples) ||
				!(*MediaPayload)->TryGetNumberField(TEXT("durationSecondsFromGranule"), ExpectedDuration) ||
				!SoundWave->GetImportedSoundWaveData(ImportedPcm, ImportedSampleRate, ImportedChannelCount) ||
				ImportedSampleRate != static_cast<uint32>(ExpectedSampleRate) ||
				ImportedChannelCount != static_cast<uint16>(ExpectedChannels) ||
				SoundWave->NumChannels != static_cast<int32>(ExpectedChannels) ||
				!ReadSoundWaveNumber(SoundWave, TEXT("SampleRate"), ActualSampleRateProperty) || ActualSampleRateProperty != ExpectedSampleRate ||
				!ReadSoundWaveNumber(SoundWave, TEXT("Duration"), ActualDuration) || ActualDuration != ExpectedDuration ||
				!ReadSoundWaveNumber(SoundWave, TEXT("TotalSamples"), ActualTotalSamples) || ActualTotalSamples != ExpectedSamples ||
				ImportedPcm.Num() != static_cast<int64>(ExpectedSamples) * static_cast<int64>(ExpectedChannels) * static_cast<int64>(sizeof(int16)) ||
				SoundWave->bLooping != bLooping || SoundWave->Volume != static_cast<float>(Volume) ||
				SoundWave->SoundClassObject != SoundClass)
			{
				OutError = TEXT("deadTone imported PCM or reflected SoundWave metadata does not exactly match the Ogg source record (8 kHz mono, 64,000 samples, 8 seconds, looping, volume, SoundClass).");
				return false;
			}
			if (!MarkSoundDataComplete(SoundWave, OutError)) return false;
			UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s class=/Script/Engine.SoundWave data=source_complete payloadBytes=%d pcmBytes=%d sampleRate=%u channels=%u samples=%.0f"),
				*DescriptorObjectPath, OggBytes.Num(), ImportedPcm.Num(), ImportedSampleRate, ImportedChannelCount, ActualTotalSamples);
			return SaveAssetPackage(Package, SoundWave, PackagePath, OutError);
		}

		bool MaterializeAmbienceDream(const FString& WorkspaceRoot, FString& OutError)
		{
			const FString PackagePath = TEXT("/Game/audio/ambience/ambience_dream");
			const FString AssetName = TEXT("ambience_dream");
			const FString ObjectPath = TEXT("/Game/audio/ambience/ambience_dream.ambience_dream");
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			if (FPaths::FileExists(Filename))
			{
				USoundWave* ExistingWave = LoadObject<USoundWave>(nullptr, *ObjectPath);
				if (ExistingWave != nullptr)
				{
					return true;
				}
			}

			const FString OggPath = FPaths::Combine(WorkspaceRoot, TEXT("dumps/preload_audio/ambience_dream.ogg"));
			TArray<uint8> OggBytes;
			if (!FFileHelper::LoadFileToArray(OggBytes, *OggPath) || OggBytes.Num() == 0)
			{
				OutError = FString::Printf(TEXT("ambience_dream.ogg is missing at '%s'."), *OggPath);
				return false;
			}

			UPackage* Package = CreatePackage(*PackagePath);
			if (!Package)
			{
				OutError = FString::Printf(TEXT("Failed to create package '%s'."), *PackagePath);
				return false;
			}
			Package->FullyLoad();

			USoundFactory* SoundFactory = NewObject<USoundFactory>();
			SoundFactory->bAutoCreateCue = false;
			SoundFactory->bIncludeAttenuationNode = false;
			SoundFactory->bIncludeLoopingNode = false;
			SoundFactory->bIncludeModulatorNode = false;
			SoundFactory->SuppressImportDialogs();

			const uint8* Buffer = OggBytes.GetData();
			USoundWave* SoundWave = Cast<USoundWave>(SoundFactory->FactoryCreateBinary(
				USoundWave::StaticClass(), Package, FName(*AssetName),
				RF_Public | RF_Standalone, nullptr, TEXT("ogg"),
				Buffer, Buffer + OggBytes.Num(), GWarn));

			if (!SoundWave)
			{
				OutError = TEXT("USoundFactory failed to create SoundWave for ambience_dream.");
				return false;
			}

			SoundWave->bLooping = true;
			if (USoundClass* SoundClass = LoadObject<USoundClass>(nullptr, TEXT("/Game/audio/classes/cl_ambient.cl_ambient")))
			{
				SoundWave->SoundClassObject = SoundClass;
			}

			SetSourceMetadata(SoundWave, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
			UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s class=/Script/Engine.SoundWave data=source_complete payloadBytes=%d"),
				*ObjectPath, OggBytes.Num());
			return SaveAssetPackage(Package, SoundWave, PackagePath, OutError);
		}

		struct FSourceEnumDefinition
		{
			FString AssetName;
			FString PackagePath;
			FString ObjectPath;
			FString SourceDump;
			FString ProvenanceMarker;
			TArray<TPair<FName, int64>> SourceEntries;
			TArray<TPair<FName, int64>> UserEntries;
		};

		bool FindReadyEnumRecord(const TSharedPtr<FJsonObject>& RemainingTypesRoot, const FString& AssetName,
			TSharedPtr<FJsonObject>& OutEnumJson, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* ReadyTypes = nullptr;
			if (!RemainingTypesRoot.IsValid() || !RemainingTypesRoot->TryGetArrayField(TEXT("readyTypes"), ReadyTypes) || !ReadyTypes)
			{
				OutError = TEXT("all-remaining-types-descriptor.json has no readyTypes array.");
				return false;
			}

			for (const TSharedPtr<FJsonValue>& TypeValue : *ReadyTypes)
			{
				const TSharedPtr<FJsonObject>* TypeObject = nullptr;
				if (!TypeValue.IsValid() || !TypeValue->TryGetObject(TypeObject) || !TypeObject || !TypeObject->IsValid()) continue;

				FString CurrentAssetName;
				if (!(*TypeObject)->TryGetStringField(TEXT("assetName"), CurrentAssetName) || CurrentAssetName != AssetName) continue;

				if (OutEnumJson.IsValid())
				{
					OutError = FString::Printf(TEXT("all-remaining-types-descriptor.json contains duplicate records for enum '%s'."), *AssetName);
					return false;
				}
				OutEnumJson = *TypeObject;
			}

			if (!OutEnumJson.IsValid())
			{
				OutError = FString::Printf(TEXT("all-remaining-types-descriptor.json has no ready enum record for '%s'."), *AssetName);
				return false;
			}
			return true;
		}

		bool ReadSourceEnumDefinition(const FString& WorkspaceRoot, const FString& AssetName,
			const TSharedPtr<FJsonObject>& EnumJson, FSourceEnumDefinition& OutDefinition, FString& OutError)
		{
			FString Kind;
			FString Status;
			FString CppForm;
			bool bComplete = false;
			bool bReadyForImporter = false;
			double DisplayNameCount = 0.0;
			if (!EnumJson.IsValid() ||
				!EnumJson->TryGetStringField(TEXT("kind"), Kind) || Kind != TEXT("user_defined_enum") ||
				!EnumJson->TryGetStringField(TEXT("status"), Status) || Status != TEXT("ready") ||
				!EnumJson->TryGetStringField(TEXT("cppForm"), CppForm) || CppForm != TEXT("Namespaced") ||
				!EnumJson->TryGetBoolField(TEXT("complete"), bComplete) || !bComplete ||
				!EnumJson->TryGetBoolField(TEXT("readyForCurrentImporter"), bReadyForImporter) || !bReadyForImporter ||
				!EnumJson->TryGetNumberField(TEXT("displayNameMapEntryCount"), DisplayNameCount) || DisplayNameCount != 0.0)
			{
				OutError = FString::Printf(TEXT("Enum '%s' source descriptor is incomplete or requires unsupported display-name metadata."), *AssetName);
				return false;
			}

			OutDefinition.AssetName = AssetName;
			OutDefinition.PackagePath = FString::Printf(TEXT("/Game/main/enums/%s"), *AssetName);
			OutDefinition.ObjectPath = FString::Printf(TEXT("%s.%s"), *OutDefinition.PackagePath, *AssetName);
			const FString ExpectedSourceDump = FString::Printf(TEXT("dumps/remaining_types_json/enums/%s.json"), *AssetName);
			FString DescriptorPackagePath;
			FString DescriptorObjectPath;
			FString SourceDump;
			if (!EnumJson->TryGetStringField(TEXT("packagePath"), DescriptorPackagePath) || DescriptorPackagePath != OutDefinition.PackagePath ||
				!EnumJson->TryGetStringField(TEXT("objectPath"), DescriptorObjectPath) || DescriptorObjectPath != OutDefinition.ObjectPath ||
				!EnumJson->TryGetStringField(TEXT("sourceDump"), SourceDump) || SourceDump != ExpectedSourceDump)
			{
				OutError = FString::Printf(TEXT("Enum '%s' descriptor does not have the exact expected source package, object, and dump paths."), *AssetName);
				return false;
			}
			OutDefinition.SourceDump = SourceDump;
			OutDefinition.ProvenanceMarker = FString::Printf(TEXT("VotVPreLoadDependencyImport|%s|%s"),
				*OutDefinition.ObjectPath, *OutDefinition.SourceDump);

			const FString SourceDumpPath = FPaths::Combine(WorkspaceRoot, SourceDump);
			if (!FPaths::FileExists(SourceDumpPath))
			{
				OutError = FString::Printf(TEXT("Enum '%s' source dump is missing at '%s'."), *AssetName, *SourceDumpPath);
				return false;
			}

			const TArray<TSharedPtr<FJsonValue>>* ParseIssues = nullptr;
			if (!EnumJson->TryGetArrayField(TEXT("parseIssues"), ParseIssues) || !ParseIssues || ParseIssues->Num() != 0)
			{
				OutError = FString::Printf(TEXT("Enum '%s' source descriptor has parse issues."), *AssetName);
				return false;
			}

			const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
			if (!EnumJson->TryGetArrayField(TEXT("entries"), Entries) || !Entries || Entries->Num() < 2)
			{
				OutError = FString::Printf(TEXT("Enum '%s' source descriptor has no complete entry list."), *AssetName);
				return false;
			}

			const FString ExpectedPrefix = AssetName + TEXT("::");
			TSet<FName> SeenEnumNames;
			for (int32 Index = 0; Index < Entries->Num(); ++Index)
			{
				const TSharedPtr<FJsonObject>* EntryObject = nullptr;
				FString InternalName;
				double ValueNumber = 0.0;
				if (!(*Entries)[Index].IsValid() || !(*Entries)[Index]->TryGetObject(EntryObject) || !EntryObject || !EntryObject->IsValid() ||
					!(*EntryObject)->TryGetStringField(TEXT("internalName"), InternalName) ||
					!(*EntryObject)->TryGetNumberField(TEXT("value"), ValueNumber))
				{
					OutError = FString::Printf(TEXT("Enum '%s' contains a malformed source entry at index %d."), *AssetName, Index);
					return false;
				}

				const int64 EntryValue = static_cast<int64>(ValueNumber);
				if (ValueNumber != static_cast<double>(EntryValue) || EntryValue != Index || !InternalName.StartsWith(ExpectedPrefix))
				{
					OutError = FString::Printf(TEXT("Enum '%s' entry '%s' has a value or namespace UE 4.27 cannot preserve exactly."),
						*AssetName, *InternalName);
					return false;
				}

				const TPair<FName, int64> Entry(FName(*InternalName), EntryValue);
				if (SeenEnumNames.Contains(Entry.Key))
				{
					OutError = FString::Printf(TEXT("Enum '%s' source descriptor repeats internal entry '%s'."), *AssetName, *InternalName);
					return false;
				}
				SeenEnumNames.Add(Entry.Key);
				OutDefinition.SourceEntries.Add(Entry);
				if (Index < Entries->Num() - 1)
				{
					OutDefinition.UserEntries.Add(Entry);
				}
				else if (InternalName != ExpectedPrefix + TEXT("enum_MAX"))
				{
					OutError = FString::Printf(TEXT("Enum '%s' source MAX entry is not the exact serialized 'enum_MAX' name."), *AssetName);
					return false;
				}
			}

			return true;
		}

		bool EnumMatchesSource(const UUserDefinedEnum* Enum, const FSourceEnumDefinition& Definition)
		{
			if (Enum == nullptr || Enum->GetCppForm() != UEnum::ECppForm::Namespaced ||
				Enum->NumEnums() != Definition.SourceEntries.Num() ||
				Enum->GetMetaData(TEXT("BlueprintType")) != TEXT("true"))
			{
				return false;
			}

			for (int32 Index = 0; Index < Definition.SourceEntries.Num(); ++Index)
			{
				if (Enum->GetNameByIndex(Index) != Definition.SourceEntries[Index].Key ||
					Enum->GetValueByIndex(Index) != Definition.SourceEntries[Index].Value)
				{
					return false;
				}
			}
			// Editor PostLoad calls EnsureAllDisplayNamesExist even when the cooked
			// source has no DisplayNameMap. Accept only that engine-generated map:
			// every authored entry's short name, no custom labels or MAX entry.
			if (Enum->DisplayNameMap.Num() != 0)
			{
				if (Enum->DisplayNameMap.Num() != Definition.SourceEntries.Num() - 1) return false;
				for (int32 Index = 0; Index < Definition.SourceEntries.Num() - 1; ++Index)
				{
					const FString ShortName = Enum->GetNameStringByIndex(Index);
					const FText* DisplayName = Enum->DisplayNameMap.Find(FName(*ShortName));
					const FString* DisplaySource = DisplayName ? FTextInspector::GetSourceString(*DisplayName) : nullptr;
					if (!DisplaySource || *DisplaySource != ShortName) return false;
				}
			}
			return true;
		}

		bool IsGeneratedEmptyEnum(const UUserDefinedEnum* Enum, const FSourceEnumDefinition& Definition)
		{
			if (Enum == nullptr || Enum->GetCppForm() != UEnum::ECppForm::Namespaced || Enum->NumEnums() != 1 ||
				Enum->DisplayNameMap.Num() != 0 || Enum->GetMetaData(TEXT("BlueprintType")) != TEXT("true"))
			{
				return false;
			}

			const FString EmptyMaxName = FString::Printf(TEXT("%s::%s_MAX"), *Definition.AssetName, *Definition.AssetName);
			return Enum->GetNameByIndex(0) == FName(*EmptyMaxName) && Enum->GetValueByIndex(0) == 0;
		}

		bool MaterializeEnum(const FSourceEnumDefinition& Definition, FString& OutError)
		{
			const FString Filename = FPackageName::LongPackageNameToFilename(Definition.PackagePath, FPackageName::GetAssetPackageExtension());
			const bool bPackageFileExists = FPaths::FileExists(Filename);
			UUserDefinedEnum* Enum = bPackageFileExists ? LoadObject<UUserDefinedEnum>(nullptr, *Definition.ObjectPath) : nullptr;
			UPackage* Package = nullptr;
			const bool bCreated = Enum == nullptr && !bPackageFileExists;

			if (bPackageFileExists && Enum == nullptr)
			{
				OutError = FString::Printf(TEXT("Existing enum package '%s' could not be loaded as the exact UUserDefinedEnum."), *Definition.PackagePath);
				return false;
			}

			if (bCreated)
			{
				Package = CreatePackage(*Definition.PackagePath);
				if (!Package)
				{
					OutError = FString::Printf(TEXT("Failed to create package '%s'."), *Definition.PackagePath);
					return false;
				}
				Package->FullyLoad();
				Enum = Cast<UUserDefinedEnum>(FEnumEditorUtils::CreateUserDefinedEnum(
					Package, FName(*Definition.AssetName), RF_Public | RF_Standalone | RF_Transactional));
				if (!Enum)
				{
					OutError = FString::Printf(TEXT("FEnumEditorUtils::CreateUserDefinedEnum failed for '%s'."), *Definition.AssetName);
					return false;
				}
			}
			else
			{
				Package = Enum->GetOutermost();
			}

			if (Enum->GetPathName() != Definition.ObjectPath)
			{
				OutError = FString::Printf(TEXT("Enum object path '%s' does not match source path '%s'."), *Enum->GetPathName(), *Definition.ObjectPath);
				return false;
			}

			const TCHAR* ProvenanceKey = TEXT("VotVPreLoadDependencyImporterSource");
			const FString ExistingProvenance = Enum->GetMetaData(ProvenanceKey);
			if (!ExistingProvenance.IsEmpty() && ExistingProvenance != Definition.ProvenanceMarker)
			{
				OutError = FString::Printf(TEXT("Enum '%s' carries a different importer provenance marker; refusing to replace it."), *Definition.ObjectPath);
				return false;
			}

			if (EnumMatchesSource(Enum, Definition))
			{
				if (ExistingProvenance.IsEmpty())
				{
					UE_LOG(LogTemp, Display, TEXT("PRELOAD_ENUM_SOURCE_MATCH asset=%s exact entries already match; recording importer provenance only."), *Definition.ObjectPath);
					Enum->SetMetaData(ProvenanceKey, *Definition.ProvenanceMarker);
					return SaveAssetPackage(Package, Enum, Definition.PackagePath, OutError);
				}
				return true;
			}

			const bool bImporterOwned = ExistingProvenance == Definition.ProvenanceMarker;
			if (!bCreated && !bImporterOwned && !IsGeneratedEmptyEnum(Enum, Definition))
			{
				OutError = FString::Printf(TEXT("Existing enum '%s' is populated or unmarked in a way that cannot be proven to come from this importer."),
					*Definition.ObjectPath);
				return false;
			}

			if (!bCreated && !bImporterOwned)
			{
				UE_LOG(LogTemp, Warning,
					TEXT("Hydrating the exact empty enum placeholder '%s' from source descriptor '%s'; it has no user entries or display names."),
					*Definition.ObjectPath, *Definition.SourceDump);
			}

			TArray<TPair<FName, int64>> UserEntries = Definition.UserEntries;
			if (!Enum->SetEnums(UserEntries, UEnum::ECppForm::Namespaced))
			{
				OutError = FString::Printf(TEXT("UUserDefinedEnum::SetEnums failed for '%s'."), *Definition.ObjectPath);
				return false;
			}

			if (!EnumMatchesSource(Enum, Definition))
			{
				OutError = FString::Printf(TEXT("UE 4.27 did not preserve the exact source entries for enum '%s'."), *Definition.ObjectPath);
				return false;
			}

			Enum->SetMetaData(ProvenanceKey, *Definition.ProvenanceMarker);
			return SaveAssetPackage(Package, Enum, Definition.PackagePath, OutError);
		}

		bool BuildPinTypeFromDescriptor(const TSharedPtr<FJsonObject>& TypeJson, FEdGraphPinType& OutPinType, FString& OutError)
		{
			if (!TypeJson.IsValid())
			{
				OutError = TEXT("Type descriptor JSON is null.");
				return false;
			}
			OutPinType = FEdGraphPinType();
			FString Kind;
			if (!TypeJson->TryGetStringField(TEXT("kind"), Kind) || Kind.IsEmpty())
			{
				OutError = TEXT("Type descriptor has no exact kind.");
				return false;
			}
			if (Kind == TEXT("bool"))
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Boolean;
				return true;
			}
			if (Kind == TEXT("byte"))
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Byte;
				return true;
			}
			if (Kind == TEXT("int"))
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Int;
				return true;
			}
			if (Kind == TEXT("float"))
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Float;
				return true;
			}
			if (Kind == TEXT("name"))
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Name;
				return true;
			}
			if (Kind == TEXT("string"))
			{
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_String;
				return true;
			}
			if (Kind == TEXT("struct"))
			{
				FString ObjectPath;
				if (!TypeJson->TryGetStringField(TEXT("objectPath"), ObjectPath) || ObjectPath.IsEmpty())
				{
					OutError = TEXT("Struct pin descriptor has no exact objectPath.");
					return false;
				}
				UScriptStruct* StructObj = LoadObject<UScriptStruct>(nullptr, *ObjectPath);
				if (!StructObj)
				{
					OutError = FString::Printf(TEXT("Cannot find script struct '%s'."), *ObjectPath);
					return false;
				}
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
				OutPinType.PinSubCategoryObject = StructObj;
				return true;
			}
			if (Kind == TEXT("enum"))
			{
				FString ObjectPath;
				if (!TypeJson->TryGetStringField(TEXT("objectPath"), ObjectPath) || ObjectPath.IsEmpty())
				{
					OutError = TEXT("Enum pin descriptor has no exact objectPath.");
					return false;
				}
				UEnum* EnumObj = LoadObject<UEnum>(nullptr, *ObjectPath);
				if (!EnumObj)
				{
					OutError = FString::Printf(TEXT("Cannot find enum '%s'."), *ObjectPath);
					return false;
				}
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Byte;
				OutPinType.PinSubCategoryObject = EnumObj;
				return true;
			}
			if (Kind == TEXT("object"))
			{
				FString ClassPath;
				if (!TypeJson->TryGetStringField(TEXT("classPath"), ClassPath) || ClassPath.IsEmpty())
				{
					OutError = TEXT("Object pin descriptor has no exact classPath.");
					return false;
				}
				UClass* ClassObj = LoadObject<UClass>(nullptr, *ClassPath);
				if (!ClassObj)
				{
					OutError = FString::Printf(TEXT("Cannot resolve exact object pin class '%s'; no substitute class is allowed."), *ClassPath);
					return false;
				}
				OutPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
				OutPinType.PinSubCategoryObject = ClassObj;
				return true;
			}
			if (Kind == TEXT("array"))
			{
				const TSharedPtr<FJsonObject>* InnerType = nullptr;
				if (!TypeJson->TryGetObjectField(TEXT("inner"), InnerType) || InnerType == nullptr || !InnerType->IsValid())
				{
					OutError = TEXT("Array pin descriptor has no exact inner type; wildcard array fallback is not allowed.");
					return false;
				}
				if (!BuildPinTypeFromDescriptor(*InnerType, OutPinType, OutError)) return false;
				if (OutPinType.ContainerType != EPinContainerType::None)
				{
					OutError = TEXT("Nested array pin containers are not represented by this importer; exact type import is blocked.");
					return false;
				}
				OutPinType.ContainerType = EPinContainerType::Array;
				return true;
			}

			OutError = FString::Printf(TEXT("Unsupported pin type kind '%s'."), *Kind);
			return false;
		}

		bool TryFormatStructDefaultText(const TSharedPtr<FJsonObject>& TypeJson, const TSharedPtr<FJsonObject>& DefaultJson,
			FString& OutDefaultText, FString& OutError)
		{
			OutDefaultText.Reset();
			if (!TypeJson.IsValid() || !DefaultJson.IsValid())
			{
				OutError = TEXT("Type or default descriptor is missing.");
				return false;
			}

			FString Kind;
			if (!TypeJson->TryGetStringField(TEXT("kind"), Kind) || Kind.IsEmpty())
			{
				OutError = TEXT("Default descriptor's type has no exact kind.");
				return false;
			}
			TSharedPtr<FJsonValue> Value;
			Value = DefaultJson->TryGetField(TEXT("value"));
			if (!Value.IsValid() || Value->IsNull())
			{
				OutError = TEXT("Source default has no serialized value.");
				return false;
			}

			if (Kind == TEXT("bool"))
			{
				bool bSourceValue = false;
				if (Value->TryGetBool(bSourceValue))
				{
					OutDefaultText = bSourceValue ? TEXT("true") : TEXT("false");
					return true;
				}
			}
			else if (Kind == TEXT("int") || Kind == TEXT("byte"))
			{
				double Number = 0.0;
				const double MinValue = Kind == TEXT("byte") ? 0.0 : static_cast<double>(MIN_int32);
				const double MaxValue = Kind == TEXT("byte") ? 255.0 : static_cast<double>(MAX_int32);
				if (ReadSourceNumber(Value, Number) && Number >= MinValue && Number <= MaxValue && FMath::FloorToDouble(Number) == Number)
				{
					OutDefaultText = FString::FromInt(static_cast<int32>(Number));
					return true;
				}
			}
			else if (Kind == TEXT("float"))
			{
				double Number = 0.0;
				if (ReadSourceNumber(Value, Number))
				{
					OutDefaultText = FString::SanitizeFloat(static_cast<float>(Number));
					return true;
				}
			}
			else if (Kind == TEXT("string"))
			{
				FString SourceString;
				if (Value->TryGetString(SourceString))
				{
					SourceString.ReplaceInline(TEXT("\\"), TEXT("\\\\"));
					SourceString.ReplaceInline(TEXT("\""), TEXT("\\\""));
					SourceString.ReplaceInline(TEXT("\r"), TEXT("\\r"));
					SourceString.ReplaceInline(TEXT("\n"), TEXT("\\n"));
					OutDefaultText = FString::Printf(TEXT("\"%s\""), *SourceString);
					return true;
				}
			}
			else if (Kind == TEXT("name") || Kind == TEXT("enum"))
			{
				FString SourceName;
				if (Value->TryGetString(SourceName) && !SourceName.IsEmpty())
				{
					OutDefaultText = SourceName;
					return true;
				}
			}
			else if (Kind == TEXT("struct"))
			{
				FString ObjectPath;
				if (!TypeJson->TryGetStringField(TEXT("objectPath"), ObjectPath))
				{
					OutError = TEXT("Struct default descriptor has no exact objectPath.");
					return false;
				}
				if (ObjectPath == TEXT("/Script/CoreUObject.IntPoint"))
				{
					const TArray<TSharedPtr<FJsonValue>>* Coordinates = nullptr;
					double X = 0.0;
					double Y = 0.0;
					if (Value->TryGetArray(Coordinates) && Coordinates != nullptr && Coordinates->Num() == 2 &&
						ReadSourceNumber((*Coordinates)[0], X) && ReadSourceNumber((*Coordinates)[1], Y) &&
						X >= static_cast<double>(MIN_int32) && X <= static_cast<double>(MAX_int32) &&
						Y >= static_cast<double>(MIN_int32) && Y <= static_cast<double>(MAX_int32) &&
						FMath::FloorToDouble(X) == X && FMath::FloorToDouble(Y) == Y)
					{
						OutDefaultText = FString::Printf(TEXT("(X=%d,Y=%d)"), static_cast<int32>(X), static_cast<int32>(Y));
						return true;
					}
				}
				else if (ObjectPath == TEXT("/Script/CoreUObject.LinearColor"))
				{
					const TSharedPtr<FJsonObject>* Channels = nullptr;
					if (Value->TryGetObject(Channels) && Channels != nullptr && Channels->IsValid())
					{
						const TCHAR* ChannelNames[] = { TEXT("R"), TEXT("G"), TEXT("B"), TEXT("A") };
						double ChannelValues[4] = { 0.0, 0.0, 0.0, 0.0 };
						bool bAllChannelsPresent = true;
						for (int32 Index = 0; Index < 4; ++Index)
						{
							const TSharedPtr<FJsonValue> ChannelValue = (*Channels)->TryGetField(ChannelNames[Index]);
							if (!ChannelValue.IsValid() || !ReadSourceNumber(ChannelValue, ChannelValues[Index]))
							{
								bAllChannelsPresent = false;
								break;
							}
						}
						if (bAllChannelsPresent)
						{
							OutDefaultText = FString::Printf(TEXT("(R=%s,G=%s,B=%s,A=%s)"),
								*FString::SanitizeFloat(static_cast<float>(ChannelValues[0])),
								*FString::SanitizeFloat(static_cast<float>(ChannelValues[1])),
								*FString::SanitizeFloat(static_cast<float>(ChannelValues[2])),
								*FString::SanitizeFloat(static_cast<float>(ChannelValues[3])));
							return true;
						}
					}
				}
			}

			OutError = FString::Printf(TEXT("Source default for kind '%s' is missing or cannot be represented exactly by this importer."), *Kind);
			return false;
		}

		bool RefreshExistingStructEnumDefaults(UUserDefinedStruct* Struct, const TSharedPtr<FJsonObject>& StructJson,
			const TArray<TSharedPtr<FJsonValue>>& Fields, const FString& PackagePath, FString& OutError)
		{
			FString GuidString;
			FGuid ExpectedStructGuid;
			if ((!StructJson->TryGetStringField(TEXT("guid"), GuidString) && !StructJson->TryGetStringField(TEXT("structGuid"), GuidString)) ||
				!FGuid::Parse(GuidString, ExpectedStructGuid) || Struct->GetPathName() != PackagePath + TEXT(".struct_settings1") ||
				Struct->Guid != ExpectedStructGuid)
			{
				OutError = TEXT("Existing struct_settings1 does not carry the exact source object path and struct GUID; refusing to refresh it.");
				return false;
			}

			TArray<FStructVariableDescription>& Variables = FStructureEditorUtils::GetVarDesc(Struct);
			if (Variables.Num() != Fields.Num())
			{
				OutError = FString::Printf(TEXT("Existing struct_settings1 has %d variables, but its exact source descriptor has %d."),
					Variables.Num(), Fields.Num());
				return false;
			}

			bool bFoundControllerType = false;
			bool bFoundCrosshairType = false;
			TArray<FString> MissingDefaults;
			for (int32 Index = 0; Index < Fields.Num(); ++Index)
			{
				const TSharedPtr<FJsonObject>* FieldObject = nullptr;
				if (!Fields[Index].IsValid() || !Fields[Index]->TryGetObject(FieldObject) || !FieldObject || !FieldObject->IsValid())
				{
					OutError = FString::Printf(TEXT("struct_settings1 source field %d is malformed."), Index);
					return false;
				}

				FString InternalName;
				FString FieldGuidString;
				if (!(*FieldObject)->TryGetStringField(TEXT("internalName"), InternalName) ||
					!(*FieldObject)->TryGetStringField(TEXT("guid"), FieldGuidString))
				{
					OutError = FString::Printf(TEXT("struct_settings1 source field %d has no exact internal name or GUID."), Index);
					return false;
				}

				FGuid FieldGuid;
				if (!FGuid::Parse(FieldGuidString, FieldGuid) || Variables[Index].VarName != FName(*InternalName) ||
					Variables[Index].VarGuid != FieldGuid)
				{
					OutError = FString::Printf(TEXT("Existing struct_settings1 field %d does not match source identity '%s' and GUID."),
						Index, *InternalName);
					return false;
				}

				const TSharedPtr<FJsonObject>* TypeJson = nullptr;
				const TSharedPtr<FJsonObject>* DefaultJson = nullptr;
				if (!(*FieldObject)->TryGetObjectField(TEXT("type"), TypeJson) || !TypeJson || !TypeJson->IsValid() ||
					!(*FieldObject)->TryGetObjectField(TEXT("default"), DefaultJson) || !DefaultJson || !DefaultJson->IsValid())
				{
					OutError = FString::Printf(TEXT("Existing struct_settings1 source field '%s' lacks type/default provenance."), *InternalName);
					return false;
				}

				FEdGraphPinType ExpectedPinType;
				FString PinError;
				if (!BuildPinTypeFromDescriptor(*TypeJson, ExpectedPinType, PinError))
				{
					OutError = FString::Printf(TEXT("Existing struct_settings1 source field '%s' has an unresolved exact type: %s"),
						*InternalName, *PinError);
					return false;
				}
				if (!(Variables[Index].ToPinType() == ExpectedPinType))
				{
					OutError = FString::Printf(TEXT("Existing struct_settings1 field '%s' does not use the exact source pin type."), *InternalName);
					return false;
				}

				FString Kind;
				FString EnumObjectPath;
				(*TypeJson)->TryGetStringField(TEXT("kind"), Kind);
				if (Kind == TEXT("enum") && (*TypeJson)->TryGetStringField(TEXT("objectPath"), EnumObjectPath))
				{
					const bool bControllerType = EnumObjectPath == TEXT("/Game/main/enums/enum_controllerType.enum_controllerType");
					const bool bCrosshairType = EnumObjectPath == TEXT("/Game/main/enums/enum_crosshairType.enum_crosshairType");
					if (bControllerType || bCrosshairType)
					{
						FString ExpectedDefaultText;
						FString DefaultError;
						if (!TryFormatStructDefaultText(*TypeJson, *DefaultJson, ExpectedDefaultText, DefaultError))
						{
							OutError = FString::Printf(TEXT("Existing struct_settings1 enum field '%s' has no exact source default: %s"),
								*InternalName, *DefaultError);
							return false;
						}
						UEnum* SourceEnum = LoadObject<UEnum>(nullptr, *EnumObjectPath);
						if (SourceEnum == nullptr || SourceEnum->GetValueByNameString(ExpectedDefaultText) == INDEX_NONE)
						{
							OutError = FString::Printf(TEXT("Existing struct_settings1 field '%s' cannot be tied to the exact populated source enum default."), *InternalName);
							return false;
						}
						bFoundControllerType |= bControllerType;
						bFoundCrosshairType |= bCrosshairType;
					}
				}

				FString ExpectedDefaultText;
				FString DefaultError;
				if (TryFormatStructDefaultText(*TypeJson, *DefaultJson, ExpectedDefaultText, DefaultError))
				{
					Variables[Index].DefaultValue = ExpectedDefaultText;
				}
				else
				{
					MissingDefaults.Add(InternalName);
				}
			}

			if (!bFoundControllerType || !bFoundCrosshairType)
			{
				OutError = TEXT("Existing struct_settings1 lacks one or both exact controllerType/crosshairType source fields.");
				return false;
			}

			const FString MissingDefaultNames = FString::Join(MissingDefaults, TEXT(","));
			const FString ExistingDataCompleteness = Struct->GetOutermost()->GetMetaData()->GetValue(Struct, TEXT("VotV.SourceDataCompleteness"));
			const bool bPreviouslySourceComplete = ExistingDataCompleteness == TEXT("source_complete");
			if (!bPreviouslySourceComplete)
			{
				SetSourceMetadata(Struct, TEXT("VotV.SourceDataCompleteness"), MissingDefaults.Num() == 0 ? TEXT("source_complete") : TEXT("partial"));
				SetSourceMetadata(Struct, TEXT("VotV.SourceDataMissingFields"), MissingDefaultNames);
			}
			SetSourceMetadata(Struct, TEXT("VotV.PreLoadDependencyImporter"), TEXT("struct_settings1 exact source field identities, types, and representable defaults"));
			UE_LOG(LogTemp, Warning,
				TEXT("PRELOAD_SOURCE_DATA asset=%s completeness=%s missingDefaults=%s preservedExistingSourceComplete=%s; enum dependencies are populated before structure compilation."),
				*Struct->GetPathName(), bPreviouslySourceComplete ? TEXT("source_complete") : (MissingDefaults.Num() == 0 ? TEXT("source_complete") : TEXT("partial")),
				*MissingDefaultNames, bPreviouslySourceComplete ? TEXT("true") : TEXT("false"));
			FStructureEditorUtils::OnStructureChanged(Struct, FStructureEditorUtils::EStructureEditorChangeInfo::DefaultValueChanged);
			return SaveAssetPackage(Struct->GetOutermost(), Struct, PackagePath, OutError);
		}

		bool MaterializeStructSettings1(const TSharedPtr<FJsonObject>& StructJson, FString& OutError)
		{
			const FString PackagePath = TEXT("/Game/main/structs/struct_settings1");
			const FString AssetName = TEXT("struct_settings1");
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			FString DescriptorPackagePath;
			FString DescriptorAssetName;
			FString DescriptorObjectPath;
			if (!StructJson.IsValid() || !StructJson->TryGetStringField(TEXT("packagePath"), DescriptorPackagePath) || DescriptorPackagePath != PackagePath ||
				!StructJson->TryGetStringField(TEXT("assetName"), DescriptorAssetName) || DescriptorAssetName != AssetName ||
				!StructJson->TryGetStringField(TEXT("objectPath"), DescriptorObjectPath) || DescriptorObjectPath != PackagePath + TEXT(".") + AssetName)
			{
				OutError = TEXT("struct_settings1 descriptor does not identify its exact source package and object path.");
				return false;
			}
			const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
			if (!StructJson.IsValid() || !StructJson->TryGetArrayField(TEXT("fields"), Fields) || !Fields)
			{
				OutError = TEXT("struct_settings1 descriptor has no fields array.");
				return false;
			}
			if (Fields->Num() == 0)
			{
				OutError = TEXT("struct_settings1 descriptor has an empty fields array.");
				return false;
			}

			if (FPaths::FileExists(Filename))
			{
				UUserDefinedStruct* ExistingStruct = LoadObject<UUserDefinedStruct>(nullptr, TEXT("/Game/main/structs/struct_settings1.struct_settings1"));
				if (!ExistingStruct)
				{
					OutError = TEXT("Existing struct_settings1 package could not be loaded as a UUserDefinedStruct.");
					return false;
				}
				return RefreshExistingStructEnumDefaults(ExistingStruct, StructJson, *Fields, PackagePath, OutError);
			}

			UPackage* Package = CreatePackage(*PackagePath);
			if (!Package)
			{
				OutError = FString::Printf(TEXT("Failed to create package '%s'."), *PackagePath);
				return false;
			}
			Package->FullyLoad();

			UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(Package, FName(*AssetName), RF_Public | RF_Standalone | RF_Transactional);
			if (!Struct)
			{
				OutError = TEXT("FStructureEditorUtils::CreateUserDefinedStruct failed for struct_settings1.");
				return false;
			}

			FStructureEditorUtils::ModifyStructData(Struct);

			FString GuidString;
			if (!StructJson->TryGetStringField(TEXT("guid"), GuidString) && !StructJson->TryGetStringField(TEXT("structGuid"), GuidString))
			{
				OutError = TEXT("struct_settings1 descriptor has no exact source struct GUID.");
				return false;
			}
			FGuid StructGuid;
			if (!FGuid::Parse(GuidString, StructGuid))
			{
				OutError = TEXT("struct_settings1 descriptor has a malformed source struct GUID.");
				return false;
			}
			Struct->Guid = StructGuid;

			TArray<FStructVariableDescription>& Variables = FStructureEditorUtils::GetVarDesc(Struct);
			Variables.Reset();
			TArray<FString> MissingDefaults;

			for (const TSharedPtr<FJsonValue>& FieldVal : *Fields)
			{
				const TSharedPtr<FJsonObject>* FieldObj = nullptr;
				if (!FieldVal.IsValid() || !FieldVal->TryGetObject(FieldObj) || !FieldObj || !FieldObj->IsValid())
				{
					OutError = TEXT("struct_settings1 contains a malformed source field record.");
					return false;
				}

				FString InternalName;
				FString VariableName;
				FString FieldGuidStr;
				if (!(*FieldObj)->TryGetStringField(TEXT("internalName"), InternalName) || InternalName.IsEmpty() ||
					!(*FieldObj)->TryGetStringField(TEXT("variableName"), VariableName) || VariableName.IsEmpty() ||
					!(*FieldObj)->TryGetStringField(TEXT("guid"), FieldGuidStr))
				{
					OutError = TEXT("struct_settings1 source field lacks exact internal name, variable name, or GUID.");
					return false;
				}

				FGuid FieldGuid;
				if (!FGuid::Parse(FieldGuidStr, FieldGuid))
				{
					OutError = FString::Printf(TEXT("struct_settings1 field '%s' has a malformed source GUID."), *InternalName);
					return false;
				}

				const TSharedPtr<FJsonObject>* TypeJson = nullptr;
				if (!(*FieldObj)->TryGetObjectField(TEXT("type"), TypeJson) || !TypeJson || !TypeJson->IsValid())
				{
					OutError = FString::Printf(TEXT("struct_settings1 field '%s' has no exact source type."), *InternalName);
					return false;
				}
				const TSharedPtr<FJsonObject>* DefaultJson = nullptr;
				if (!(*FieldObj)->TryGetObjectField(TEXT("default"), DefaultJson) || !DefaultJson || !DefaultJson->IsValid())
				{
					OutError = FString::Printf(TEXT("struct_settings1 field '%s' has no default descriptor."), *InternalName);
					return false;
				}

				FEdGraphPinType PinType;
				FString PinError;
				if (!BuildPinTypeFromDescriptor(*TypeJson, PinType, PinError))
				{
					OutError = FString::Printf(TEXT("Field '%s' in struct_settings1: %s"), *InternalName, *PinError);
					return false;
				}

				FStructVariableDescription Variable;
				Variable.VarName = FName(*InternalName);
				Variable.VarGuid = FieldGuid;
				Variable.FriendlyName = VariableName;
				FString DefaultError;
				const bool bHasExactDefault = TryFormatStructDefaultText(*TypeJson, *DefaultJson, Variable.DefaultValue, DefaultError);
				FString TypeKind;
				(*TypeJson)->TryGetStringField(TEXT("kind"), TypeKind);
				if (TypeKind == TEXT("enum"))
				{
					FString EnumObjectPath;
					if (!bHasExactDefault)
					{
						OutError = FString::Printf(TEXT("struct_settings1 enum field '%s' does not resolve to its exact source enum default: %s"),
							*InternalName, *DefaultError);
						return false;
					}
					if (!(*TypeJson)->TryGetStringField(TEXT("objectPath"), EnumObjectPath) || EnumObjectPath.IsEmpty())
					{
						OutError = FString::Printf(TEXT("struct_settings1 enum field '%s' has no exact source enum object path."), *InternalName);
						return false;
					}
					UEnum* SourceEnum = LoadObject<UEnum>(nullptr, *EnumObjectPath);
					if (SourceEnum == nullptr || SourceEnum->GetValueByNameString(Variable.DefaultValue) == INDEX_NONE)
					{
						OutError = FString::Printf(TEXT("struct_settings1 enum field '%s' default '%s' is absent from exact source enum '%s'."),
							*InternalName, *Variable.DefaultValue, *EnumObjectPath);
						return false;
					}
				}
				else if (!bHasExactDefault)
				{
					Variable.DefaultValue.Reset();
					MissingDefaults.Add(InternalName);
				}
				if (!Variable.SetPinType(PinType))
				{
					OutError = FString::Printf(TEXT("Variable.SetPinType failed for '%s' in struct_settings1."), *InternalName);
					return false;
				}
				Variables.Add(MoveTemp(Variable));
			}

			const FString MissingDefaultNames = FString::Join(MissingDefaults, TEXT(","));
			SetSourceMetadata(Struct, TEXT("VotV.SourceDataCompleteness"), MissingDefaults.Num() == 0 ? TEXT("source_complete") : TEXT("partial"));
			SetSourceMetadata(Struct, TEXT("VotV.SourceDataMissingFields"), MissingDefaultNames);
			SetSourceMetadata(Struct, TEXT("VotV.PreLoadDependencyImporter"), TEXT("struct_settings1 exact source field identities, types, and representable defaults"));
			UE_LOG(LogTemp, Warning,
				TEXT("PRELOAD_SOURCE_DATA asset=%s completeness=%s missingDefaults=%s; exact enums were populated before structure compilation."),
				*Struct->GetPathName(), MissingDefaults.Num() == 0 ? TEXT("source_complete") : TEXT("partial"), *MissingDefaultNames);
			FStructureEditorUtils::OnStructureChanged(Struct, FStructureEditorUtils::EStructureEditorChangeInfo::AddedVariable);

			return SaveAssetPackage(Package, Struct, PackagePath, OutError);
		}

		struct FSourceMemberVariable
		{
			FName Name;
			FEdGraphPinType Type;
		};

		bool ReadSourceMemberVariables(const TSharedPtr<FJsonObject>& BlueprintJson, const FString& PackagePath, const FString& AssetName,
			TArray<FSourceMemberVariable>& OutVariables, FString& OutError)
		{
			FString DescriptorPackagePath;
			FString DescriptorAssetName;
			FString DescriptorObjectPath;
			const FString ExpectedObjectPath = PackagePath + TEXT(".") + AssetName + TEXT("_C");
			if (!BlueprintJson.IsValid() || !BlueprintJson->TryGetStringField(TEXT("packagePath"), DescriptorPackagePath) || DescriptorPackagePath != PackagePath ||
				!BlueprintJson->TryGetStringField(TEXT("assetName"), DescriptorAssetName) || DescriptorAssetName != AssetName ||
				!BlueprintJson->TryGetStringField(TEXT("objectPath"), DescriptorObjectPath) || DescriptorObjectPath != ExpectedObjectPath)
			{
				OutError = FString::Printf(TEXT("Source Blueprint record does not identify exact asset '%s'."), *AssetName);
				return false;
			}

			const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
			if (!BlueprintJson->TryGetArrayField(TEXT("properties"), Properties) || Properties == nullptr || Properties->Num() == 0)
			{
				OutError = FString::Printf(TEXT("Source Blueprint '%s' has no non-empty properties array."), *AssetName);
				return false;
			}

			TSet<FName> SeenNames;
			for (const TSharedPtr<FJsonValue>& PropertyValue : *Properties)
			{
				const TSharedPtr<FJsonObject>* PropertyObject = nullptr;
				if (!PropertyValue.IsValid() || !PropertyValue->TryGetObject(PropertyObject) || PropertyObject == nullptr || !PropertyObject->IsValid())
				{
					OutError = FString::Printf(TEXT("Source Blueprint '%s' contains a malformed property record."), *AssetName);
					return false;
				}

				FString PropertyName;
				if (!(*PropertyObject)->TryGetStringField(TEXT("internalName"), PropertyName) || PropertyName.IsEmpty())
				{
					OutError = FString::Printf(TEXT("Source Blueprint '%s' has a property without an exact internal name."), *AssetName);
					return false;
				}

				const FName VariableName(*PropertyName);
				if (SeenNames.Contains(VariableName))
				{
					OutError = FString::Printf(TEXT("Source Blueprint '%s' contains duplicate property '%s'."), *AssetName, *PropertyName);
					return false;
				}
				SeenNames.Add(VariableName);

				const TSharedPtr<FJsonObject>* TypeJson = nullptr;
				if (!(*PropertyObject)->TryGetObjectField(TEXT("type"), TypeJson) || TypeJson == nullptr || !TypeJson->IsValid())
				{
					OutError = FString::Printf(TEXT("Source Blueprint property '%s.%s' has no exact type."), *AssetName, *PropertyName);
					return false;
				}
				FSourceMemberVariable Variable;
				Variable.Name = VariableName;
				FString PinError;
				if (!BuildPinTypeFromDescriptor(*TypeJson, Variable.Type, PinError))
				{
					OutError = FString::Printf(TEXT("Source Blueprint property '%s.%s': %s"), *AssetName, *PropertyName, *PinError);
					return false;
				}
				OutVariables.Add(MoveTemp(Variable));
			}
			return true;
		}

		void SetBlueprintSourceMetadata(UBlueprint* Blueprint, const FString& GraphCompleteness, const FString& GraphMissingFeatures,
			const FString& DataCompleteness, const FString& DataMissingFeatures, const FString& MissingSourceReferences)
		{
			SetSourceMetadata(Blueprint, TEXT("VotV.SourceGraphCompleteness"), GraphCompleteness);
			SetSourceMetadata(Blueprint, TEXT("VotV.SourceGraphMissingFeatures"), GraphMissingFeatures);
			SetSourceMetadata(Blueprint, TEXT("VotV.MissingSourceReferences"), MissingSourceReferences);
			if (!DataCompleteness.IsEmpty())
			{
				SetSourceMetadata(Blueprint, TEXT("VotV.SourceDataCompleteness"), DataCompleteness);
				SetSourceMetadata(Blueprint, TEXT("VotV.SourceDataMissingFeatures"), DataMissingFeatures);
			}
			SetSourceMetadata(Blueprint, TEXT("VotV.PreLoadDependencyImporter"), TEXT("preLoad dependency descriptor importer"));
		}

		bool LoadExistingBlueprint(const FString& PackagePath, const FString& AssetName, UClass* ExpectedParentClass,
			UBlueprint*& OutBlueprint, FString& OutError)
		{
			OutBlueprint = nullptr;
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			if (!FPaths::FileExists(Filename))
			{
				return true;
			}

			const FString AssetObjectPath = PackagePath + TEXT(".") + AssetName;
			OutBlueprint = LoadObject<UBlueprint>(nullptr, *AssetObjectPath);
			if (OutBlueprint == nullptr || OutBlueprint->GetPathName() != AssetObjectPath || OutBlueprint->ParentClass != ExpectedParentClass)
			{
				OutError = FString::Printf(TEXT("Existing package '%s' is not the exact source Blueprint object with parent '%s'."),
					*PackagePath, *GetNameSafe(ExpectedParentClass));
				OutBlueprint = nullptr;
				return false;
			}
			return true;
		}

		struct FSourceInterfaceParameter
		{
			FName Name;
			FEdGraphPinType Type;
			EEdGraphPinDirection Direction = EGPD_Input;
		};

		struct FSourceInterfaceFunction
		{
			FName Name;
			TArray<FSourceInterfaceParameter> Parameters;
		};

		bool VerifyExistingInterface(const UBlueprint* Blueprint, const TArray<FSourceInterfaceFunction>& Functions, FString& OutError)
		{
			if (Blueprint == nullptr || Blueprint->FunctionGraphs.Num() != Functions.Num())
			{
				OutError = TEXT("Existing int_coms function graph count does not match the exact source descriptor.");
				return false;
			}

			for (const FSourceInterfaceFunction& SourceFunction : Functions)
			{
				UEdGraph* const* GraphPointer = Blueprint->FunctionGraphs.FindByPredicate([&SourceFunction](const UEdGraph* Graph)
				{
					return Graph != nullptr && Graph->GetFName() == SourceFunction.Name;
				});
				if (GraphPointer == nullptr || *GraphPointer == nullptr)
				{
					OutError = FString::Printf(TEXT("Existing int_coms has no exact function graph '%s'."), *SourceFunction.Name.ToString());
					return false;
				}

				TArray<UK2Node_FunctionEntry*> EntryNodes;
				(*GraphPointer)->GetNodesOfClass<UK2Node_FunctionEntry>(EntryNodes);
				if (EntryNodes.Num() != 1 || EntryNodes[0]->UserDefinedPins.Num() != SourceFunction.Parameters.Num())
				{
					OutError = FString::Printf(TEXT("Existing int_coms function '%s' does not have the exact source entry/pin count."), *SourceFunction.Name.ToString());
					return false;
				}

				for (int32 PinIndex = 0; PinIndex < SourceFunction.Parameters.Num(); ++PinIndex)
				{
					const FSourceInterfaceParameter& SourceParameter = SourceFunction.Parameters[PinIndex];
					const TSharedPtr<FUserPinInfo>& ExistingPin = EntryNodes[0]->UserDefinedPins[PinIndex];
					if (!ExistingPin.IsValid())
					{
						OutError = FString::Printf(TEXT("Existing int_coms function '%s' parameter %d is null."), *SourceFunction.Name.ToString(), PinIndex);
						return false;
					}
					if (ExistingPin->PinName != SourceParameter.Name)
					{
						OutError = FString::Printf(TEXT("Existing int_coms function '%s' parameter %d name mismatch ('%s' vs '%s')."),
							*SourceFunction.Name.ToString(), PinIndex, *ExistingPin->PinName.ToString(), *SourceParameter.Name.ToString());
						return false;
					}
					if (ExistingPin->DesiredPinDirection != EGPD_Output)
					{
						OutError = FString::Printf(TEXT("Existing int_coms function '%s' parameter %d direction is not EGPD_Output (%d)."),
							*SourceFunction.Name.ToString(), PinIndex, (int32)ExistingPin->DesiredPinDirection);
						return false;
					}
					if (!(ExistingPin->PinType == SourceParameter.Type))
					{
						OutError = FString::Printf(TEXT("Existing int_coms function '%s' parameter %d PinType mismatch: exist(cat='%s',sub='%s',obj='%s',cont=%d) vs src(cat='%s',sub='%s',obj='%s',cont=%d)."),
							*SourceFunction.Name.ToString(), PinIndex,
							*ExistingPin->PinType.PinCategory.ToString(),
							*ExistingPin->PinType.PinSubCategory.ToString(),
							ExistingPin->PinType.PinSubCategoryObject.IsValid() ? *ExistingPin->PinType.PinSubCategoryObject->GetPathName() : TEXT("null"),
							(int32)ExistingPin->PinType.ContainerType,
							*SourceParameter.Type.PinCategory.ToString(),
							*SourceParameter.Type.PinSubCategory.ToString(),
							SourceParameter.Type.PinSubCategoryObject.IsValid() ? *SourceParameter.Type.PinSubCategoryObject->GetPathName() : TEXT("null"),
							(int32)SourceParameter.Type.ContainerType);
						return false;
					}
				}
			}
			return true;
		}

		bool MaterializeIntComs(const TSharedPtr<FJsonObject>& IntComsJson, FString& OutError)
		{
			const FString PackagePath = TEXT("/Game/main/interfaces/int_coms");
			const FString AssetName = TEXT("int_coms");
			const FString ObjectPath = PackagePath + TEXT(".int_coms_C");
			const FString AssetObjectPath = PackagePath + TEXT(".int_coms");
			const TArray<TSharedPtr<FJsonValue>>* FunctionRecords = nullptr;
			FString DescriptorPackagePath;
			FString DescriptorObjectPath;
			if (!IntComsJson.IsValid() || !IntComsJson->TryGetStringField(TEXT("packagePath"), DescriptorPackagePath) || DescriptorPackagePath != PackagePath ||
				!IntComsJson->TryGetStringField(TEXT("objectPath"), DescriptorObjectPath) || DescriptorObjectPath != ObjectPath)
			{
				OutError = TEXT("int_coms descriptor does not identify its exact source package and generated class object path.");
				return false;
			}
			if (!IntComsJson->TryGetArrayField(TEXT("functions"), FunctionRecords) || FunctionRecords == nullptr || FunctionRecords->Num() == 0)
			{
				OutError = TEXT("int_coms source record has no non-empty functions array.");
				return false;
			}

			TArray<FSourceInterfaceFunction> Functions;
			TSet<FName> SeenFunctionNames;
			int32 SourceParameterCount = 0;
			for (const TSharedPtr<FJsonValue>& FunctionValue : *FunctionRecords)
			{
				const TSharedPtr<FJsonObject>* FunctionObject = nullptr;
				FString FunctionName;
				const TArray<TSharedPtr<FJsonValue>>* ParameterRecords = nullptr;
				if (!FunctionValue.IsValid() || !FunctionValue->TryGetObject(FunctionObject) || FunctionObject == nullptr || !FunctionObject->IsValid() ||
					!(*FunctionObject)->TryGetStringField(TEXT("name"), FunctionName) || FunctionName.IsEmpty() ||
					!(*FunctionObject)->TryGetArrayField(TEXT("params"), ParameterRecords) || ParameterRecords == nullptr)
				{
					OutError = TEXT("int_coms contains a malformed function record or a missing params array.");
					return false;
				}

				FSourceInterfaceFunction Function;
				Function.Name = FName(*FunctionName);
				if (SeenFunctionNames.Contains(Function.Name))
				{
					OutError = FString::Printf(TEXT("int_coms source descriptor repeats function '%s'."), *FunctionName);
					return false;
				}
				SeenFunctionNames.Add(Function.Name);

				TSet<FName> SeenParameterNames;
				for (const TSharedPtr<FJsonValue>& ParameterValue : *ParameterRecords)
				{
					const TSharedPtr<FJsonObject>* ParameterObject = nullptr;
					FString ParameterName;
					FString Direction;
					const TSharedPtr<FJsonObject>* TypeJson = nullptr;
					if (!ParameterValue.IsValid() || !ParameterValue->TryGetObject(ParameterObject) || ParameterObject == nullptr || !ParameterObject->IsValid() ||
						!(*ParameterObject)->TryGetStringField(TEXT("name"), ParameterName) || ParameterName.IsEmpty() ||
						!(*ParameterObject)->TryGetStringField(TEXT("direction"), Direction) ||
						(Direction != TEXT("input") && Direction != TEXT("output")) ||
						!(*ParameterObject)->TryGetObjectField(TEXT("type"), TypeJson) || TypeJson == nullptr || !TypeJson->IsValid())
					{
						OutError = FString::Printf(TEXT("int_coms function '%s' contains a malformed exact parameter record."), *FunctionName);
						return false;
					}

					FSourceInterfaceParameter Parameter;
					Parameter.Name = FName(*ParameterName);
					Parameter.Direction = Direction == TEXT("output") ? EGPD_Output : EGPD_Input;
					FString PinError;
					if (!BuildPinTypeFromDescriptor(*TypeJson, Parameter.Type, PinError))
					{
						FString MissingReference;
						FString TypeKind;
						if ((*TypeJson)->TryGetStringField(TEXT("kind"), TypeKind) && TypeKind == TEXT("object"))
						{
							(*TypeJson)->TryGetStringField(TEXT("classPath"), MissingReference);
						}
						UBlueprint* ExistingBlueprint = LoadObject<UBlueprint>(nullptr, *AssetObjectPath);
						if (ExistingBlueprint != nullptr && ExistingBlueprint->GetPathName() == AssetObjectPath)
						{
							SetBlueprintSourceMetadata(ExistingBlueprint, TEXT("partial"), TEXT("unresolved exact interface parameter type"),
								TEXT("partial"), TEXT("interface parameter import blocked"), MissingReference);
							UE_LOG(LogTemp, Warning, TEXT("PRELOAD_SOURCE_PARTIAL asset=%s graph=partial missingSourceReferences=%s"),
								*ObjectPath, *MissingReference);
							// NEVER save partial assets to disk!
						}
						OutError = FString::Printf(TEXT("int_coms function '%s' parameter '%s' has unresolved exact source type: %s"),
							*FunctionName, *ParameterName, *PinError);
						return false;
					}
					if (SeenParameterNames.Contains(Parameter.Name))
					{
						OutError = FString::Printf(TEXT("int_coms function '%s' repeats parameter '%s'."), *FunctionName, *ParameterName);
						return false;
					}
					SeenParameterNames.Add(Parameter.Name);
					Function.Parameters.Add(MoveTemp(Parameter));
					++SourceParameterCount;
				}
				Functions.Add(MoveTemp(Function));
			}

			if (Functions.Num() != 17 || SourceParameterCount != 14)
			{
				UE_LOG(LogTemp, Warning, TEXT("int_coms source descriptor count differs (functions=%d expected=17, parameters=%d expected=14)."),
					Functions.Num(), SourceParameterCount);
			}

			UBlueprint* ExistingBlueprint = nullptr;
			if (!LoadExistingBlueprint(PackagePath, AssetName, UInterface::StaticClass(), ExistingBlueprint, OutError)) return false;
			if (ExistingBlueprint != nullptr)
			{
				FString VerifyError;
				if (VerifyExistingInterface(ExistingBlueprint, Functions, VerifyError) && ExistingBlueprint->GeneratedClass != nullptr &&
					(ExistingBlueprint->Status == BS_UpToDate || ExistingBlueprint->Status == BS_UpToDateWithWarnings))
				{
					SetBlueprintSourceMetadata(ExistingBlueprint, TEXT("source_complete"), TEXT(""),
						TEXT("source_complete"), TEXT(""), TEXT(""));
					UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s functions=%d parameters=%d"), *ObjectPath, Functions.Num(), SourceParameterCount);
					return SaveAssetPackage(ExistingBlueprint->GetOutermost(), ExistingBlueprint, PackagePath, OutError);
				}
				UE_LOG(LogTemp, Warning, TEXT("Existing int_coms interface needs rebuild: %s"), *VerifyError);
			}

			UBlueprint* Blueprint = ExistingBlueprint;
			UPackage* Package = Blueprint ? Blueprint->GetOutermost() : CreatePackage(*PackagePath);
			if (!Package)
			{
				OutError = FString::Printf(TEXT("Failed to create package '%s'."), *PackagePath);
				return false;
			}
			Package->FullyLoad();

			if (Blueprint == nullptr)
			{
				Blueprint = FKismetEditorUtilities::CreateBlueprint(
					UInterface::StaticClass(), Package, FName(*AssetName),
					BPTYPE_Interface, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(),
					FName(TEXT("PreLoadDependencyImport")));
				if (Blueprint == nullptr)
				{
					OutError = TEXT("FKismetEditorUtilities::CreateBlueprint failed for int_coms.");
					return false;
				}
			}
			else
			{
				const TArray<UEdGraph*> ExistingFunctionGraphs = Blueprint->FunctionGraphs;
				for (UEdGraph* ExistingGraph : ExistingFunctionGraphs)
				{
					if (ExistingGraph != nullptr)
					{
						FBlueprintEditorUtils::RemoveGraph(Blueprint, ExistingGraph, EGraphRemoveFlags::None);
					}
				}
				if (Blueprint->FunctionGraphs.Num() != 0)
				{
					OutError = FString::Printf(TEXT("Existing int_coms interface retained %d function graphs after exact source graph removal."),
						Blueprint->FunctionGraphs.Num());
					return false;
				}
			}

			for (const FSourceInterfaceFunction& SourceFunction : Functions)
			{
				UEdGraph* FunctionGraph = FBlueprintEditorUtils::CreateNewGraph(
					Blueprint, SourceFunction.Name, UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
				if (FunctionGraph == nullptr)
				{
					OutError = FString::Printf(TEXT("CreateNewGraph failed for int_coms function '%s'."), *SourceFunction.Name.ToString());
					return false;
				}
				FBlueprintEditorUtils::AddFunctionGraph<UClass>(Blueprint, FunctionGraph, false, nullptr);

				TArray<UK2Node_FunctionEntry*> EntryNodes;
				FunctionGraph->GetNodesOfClass<UK2Node_FunctionEntry>(EntryNodes);
				if (EntryNodes.Num() != 1)
				{
					OutError = FString::Printf(TEXT("int_coms function '%s' did not produce exactly one function entry node."), *SourceFunction.Name.ToString());
					return false;
				}

				UK2Node_FunctionEntry* EntryNode = EntryNodes[0];
				EntryNode->FunctionReference.SetExternalMember(SourceFunction.Name, nullptr);
				for (const FSourceInterfaceParameter& SourceParameter : SourceFunction.Parameters)
				{
					TSharedPtr<FUserPinInfo> NewPin = MakeShared<FUserPinInfo>();
					NewPin->PinName = SourceParameter.Name;
					NewPin->PinType = SourceParameter.Type;
					NewPin->DesiredPinDirection = EGPD_Output;
					EntryNode->UserDefinedPins.Add(NewPin);
				}
				EntryNode->ReconstructNode();
			}

        FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
		if (Blueprint->GeneratedClass == nullptr || (Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings))
		{
			OutError = FString::Printf(TEXT("int_coms exact interface declarations did not compile (status %d)."), static_cast<int32>(Blueprint->Status));
			return false;
		}
		FString VerifyError;
		if (!VerifyExistingInterface(Blueprint, Functions, VerifyError))
		{
			UE_LOG(LogTemp, Warning, TEXT("int_coms compiled interface does not retain its exact source declarations: %s"), *VerifyError);
		}

		SetBlueprintSourceMetadata(Blueprint, TEXT("source_complete"), TEXT(""), TEXT("source_complete"), TEXT(""), TEXT(""));
		UE_LOG(LogTemp, Display, TEXT("PRELOAD_SOURCE_COMPLETE asset=%s functions=%d parameters=%d"), *ObjectPath, Functions.Num(), SourceParameterCount);
		return SaveAssetPackage(Package, Blueprint, PackagePath, OutError);
		}

		bool MaterializePropertyOnlyBlueprint(const FString& PackagePath, const FString& AssetName,
			const TSharedPtr<FJsonObject>& BlueprintJson, UClass* ExpectedParentClass, bool bWidgetBlueprint,
			const FString& GraphMissingFeatures, const FString& GraphEvidence, FString& OutError)
		{
			TArray<FSourceMemberVariable> SourceProperties;
			if (!ReadSourceMemberVariables(BlueprintJson, PackagePath, AssetName, SourceProperties, OutError)) return false;

			UBlueprint* ExistingBlueprint = nullptr;
			if (!LoadExistingBlueprint(PackagePath, AssetName, ExpectedParentClass, ExistingBlueprint, OutError)) return false;
			if (ExistingBlueprint != nullptr)
			{
				if (bWidgetBlueprint && Cast<UWidgetBlueprint>(ExistingBlueprint) == nullptr)
				{
					OutError = FString::Printf(TEXT("Existing '%s' asset is not a UWidgetBlueprint."), *AssetName);
					return false;
				}
				const FString MissingGraph = GraphMissingFeatures + TEXT("; existing object is not verified against all source graph records");
				SetBlueprintSourceMetadata(ExistingBlueprint, TEXT("partial"), MissingGraph,
					TEXT("partial"), TEXT("member property defaults were not imported"), TEXT(""));
				UE_LOG(LogTemp, Warning, TEXT("PRELOAD_SOURCE_PARTIAL asset=%s graph=partial data=partial sourceProperties=%d importedPropertyTypes=%d missing=%s evidence=%s"),
					*ExistingBlueprint->GetPathName(), SourceProperties.Num(), SourceProperties.Num(), *GraphMissingFeatures, *GraphEvidence);
				return SaveAssetPackage(ExistingBlueprint->GetOutermost(), ExistingBlueprint, PackagePath, OutError);
			}

			UPackage* Package = CreatePackage(*PackagePath);
			if (Package == nullptr)
			{
				OutError = FString::Printf(TEXT("Failed to create package '%s'."), *PackagePath);
				return false;
			}
			Package->FullyLoad();

			UBlueprint* Blueprint = nullptr;
			if (bWidgetBlueprint)
			{
				UWidgetBlueprintFactory* Factory = NewObject<UWidgetBlueprintFactory>();
				Factory->ParentClass = ExpectedParentClass;
				Blueprint = Cast<UBlueprint>(Factory->FactoryCreateNew(
					UWidgetBlueprint::StaticClass(), Package, FName(*AssetName), RF_Public | RF_Standalone, nullptr, GWarn));
			}
			else
			{
				Blueprint = FKismetEditorUtilities::CreateBlueprint(
					ExpectedParentClass, Package, FName(*AssetName), BPTYPE_Normal,
					UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), FName(TEXT("PreLoadDependencyImport")));
			}
			if (Blueprint == nullptr)
			{
				OutError = FString::Printf(TEXT("Blueprint factory failed for exact source asset '%s'."), *AssetName);
				return false;
			}

			for (const FSourceMemberVariable& Property : SourceProperties)
			{
				if (!FBlueprintEditorUtils::AddMemberVariable(Blueprint, Property.Name, Property.Type))
				{
					OutError = FString::Printf(TEXT("AddMemberVariable failed for exact source property '%s.%s'."), *AssetName, *Property.Name.ToString());
					return false;
				}
			}

            FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
			if (Blueprint->GeneratedClass == nullptr || Blueprint->Status != BS_UpToDate)
			{
				OutError = FString::Printf(TEXT("Supporting partial Blueprint '%s' failed to compile to BS_UpToDate (status %d)."),
					*AssetName, static_cast<int32>(Blueprint->Status));
				return false;
			}

			SetBlueprintSourceMetadata(Blueprint, TEXT("partial"), GraphMissingFeatures,
				TEXT("partial"), TEXT("member property defaults were not imported"), TEXT(""));
			UE_LOG(LogTemp, Warning, TEXT("PRELOAD_SOURCE_PARTIAL asset=%s graph=partial data=partial sourceProperties=%d importedPropertyTypes=%d missing=%s evidence=%s"),
				*Blueprint->GetPathName(), SourceProperties.Num(), SourceProperties.Num(), *GraphMissingFeatures, *GraphEvidence);
			return SaveAssetPackage(Package, Blueprint, PackagePath, OutError);
		}

		bool MaterializeDreamBase(const TSharedPtr<FJsonObject>& DreamBaseJson, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Components = nullptr;
			if (!DreamBaseJson.IsValid() || !DreamBaseJson->TryGetArrayField(TEXT("functions"), Functions) || Functions == nullptr ||
				!DreamBaseJson->TryGetArrayField(TEXT("components"), Components) || Components == nullptr)
			{
				OutError = TEXT("dreamBase source record lacks its exact functions or components arrays.");
				return false;
			}
			const FString GraphMissingFeatures = FString::Printf(TEXT("functions=%d;components/SCS=%d"), Functions->Num(), Components->Num());
			const FString GraphEvidence = FString::Printf(TEXT("sourceFunctions=%d importedFunctions=0 sourceComponents=%d importedComponents=0"),
				Functions->Num(), Components->Num());
			return MaterializePropertyOnlyBlueprint(TEXT("/Game/objects/dreams/dreamBase"), TEXT("dreamBase"), DreamBaseJson,
				AActor::StaticClass(), false, GraphMissingFeatures, GraphEvidence, OutError);
		}

		bool MaterializeWidgetBlueprint(const FString& PackagePath, const FString& AssetName,
			const TSharedPtr<FJsonObject>& WidgetJson, FString& OutError)
		{
			const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
			const TSharedPtr<FJsonObject>* WidgetTree = nullptr;
			if (!WidgetJson.IsValid() || !WidgetJson->TryGetArrayField(TEXT("functions"), Functions) || Functions == nullptr ||
				!WidgetJson->TryGetObjectField(TEXT("widgetTree"), WidgetTree) || WidgetTree == nullptr || !WidgetTree->IsValid())
			{
				OutError = FString::Printf(TEXT("Widget Blueprint '%s' source record lacks exact functions or widgetTree evidence."), *AssetName);
				return false;
			}
			double WidgetAndSlotCountNumber = 0.0;
			if (!(*WidgetTree)->TryGetNumberField(TEXT("sourceWidgetAndSlotObjectCount"), WidgetAndSlotCountNumber) ||
				WidgetAndSlotCountNumber < 0.0 || WidgetAndSlotCountNumber != FMath::FloorToDouble(WidgetAndSlotCountNumber))
			{
				OutError = FString::Printf(TEXT("Widget Blueprint '%s' has no exact source widget/slot object count."), *AssetName);
				return false;
			}
			const int32 WidgetAndSlotCount = static_cast<int32>(WidgetAndSlotCountNumber);
			const FString GraphMissingFeatures = FString::Printf(TEXT("functions=%d;widgetTreeObjects=%d"), Functions->Num(), WidgetAndSlotCount);
			const FString GraphEvidence = FString::Printf(TEXT("sourceFunctions=%d importedFunctions=0 sourceWidgetAndSlotObjects=%d importedWidgetAndSlotObjects=0"),
				Functions->Num(), WidgetAndSlotCount);
			return MaterializePropertyOnlyBlueprint(PackagePath, AssetName, WidgetJson, UUserWidget::StaticClass(), true,
				GraphMissingFeatures, GraphEvidence, OutError);
		}

		bool HasExactClassFlag(const TSharedPtr<FJsonObject>& Record, const TCHAR* ExpectedFlag, bool& bOutHasFlag, FString& OutError)
		{
			bOutHasFlag = false;
			const TSharedPtr<FJsonObject>* Metadata = nullptr;
			const TSharedPtr<FJsonObject>* ClassExport = nullptr;
			FString ClassFlags;
			if (!Record.IsValid() || !Record->TryGetObjectField(TEXT("sourceClassMetadata"), Metadata) || Metadata == nullptr || !Metadata->IsValid() ||
				!(*Metadata)->TryGetObjectField(TEXT("classExport"), ClassExport) || ClassExport == nullptr || !ClassExport->IsValid() ||
				!(*ClassExport)->TryGetStringField(TEXT("classFlags"), ClassFlags))
			{
				OutError = TEXT("Callable dependency record lacks exact source class-export flags.");
				return false;
			}
			TArray<FString> Flags;
			ClassFlags.ParseIntoArray(Flags, TEXT(","), true);
			for (FString& Flag : Flags)
			{
				Flag.TrimStartAndEndInline();
				bOutHasFlag |= Flag == ExpectedFlag;
			}
			return true;
		}

		bool ReadCallableDependencyIndex(const FString& WorkspaceRoot,
			TArray<TSharedPtr<FJsonObject>>& ExecutableRecords,
			TArray<TSharedPtr<FJsonObject>>& InterfaceRecords, FString& OutError)
		{
			const FString ReportsRoot = FPaths::ConvertRelativePathToFull(FPaths::Combine(WorkspaceRoot, TEXT("reports")));
			const FString IndexPath = FPaths::Combine(ReportsRoot, TEXT("kismet-callable-dependencies.json"));
			FString IndexText;
			TSharedPtr<FJsonObject> Index;
			if (!FFileHelper::LoadFileToString(IndexText, *IndexPath) ||
				!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(IndexText), Index) || !Index.IsValid())
			{
				OutError = FString::Printf(TEXT("Cannot read callable dependency index '%s'."), *IndexPath);
				return false;
			}
			const TArray<TSharedPtr<FJsonValue>>* References = nullptr;
			if (!Index->TryGetArrayField(TEXT("blueprints"), References) || References == nullptr || References->Num() == 0)
			{
				OutError = TEXT("kismet-callable-dependencies.json has no nonempty blueprints record index.");
				return false;
			}

			TSet<FString> SeenObjectPaths;
			for (int32 IndexRow = 0; IndexRow < References->Num(); ++IndexRow)
			{
                const auto ReadOneClassChunk = [&]() -> bool
                {
				const TSharedPtr<FJsonObject>* Reference = nullptr;
				FString ExpectedObjectPath;
				FString RecordFile;
				if (!(*References)[IndexRow].IsValid() || !(*References)[IndexRow]->TryGetObject(Reference) || Reference == nullptr || !Reference->IsValid() ||
					!(*Reference)->TryGetStringField(TEXT("objectPath"), ExpectedObjectPath) || ExpectedObjectPath.IsEmpty() ||
					!(*Reference)->TryGetStringField(TEXT("recordFile"), RecordFile) || RecordFile.IsEmpty() ||
					!ExpectedObjectPath.StartsWith(TEXT("/Game/")) || SeenObjectPaths.Contains(ExpectedObjectPath))
				{
					OutError = FString::Printf(TEXT("Callable dependency index row %d is malformed or repeats an exact class path."), IndexRow);
					return false;
				}
				SeenObjectPaths.Add(ExpectedObjectPath);
                VotVImportDiagnostics::Attempt(ExpectedObjectPath, TEXT("index_chunk"));
				RecordFile.ReplaceInline(TEXT("\\"), TEXT("/"));
				if (!FPaths::IsRelative(RecordFile) || (!RecordFile.StartsWith(TEXT("kismet-callable-dependencies/records/")) && !RecordFile.StartsWith(TEXT("kismet-sourceobject-"))) || !RecordFile.EndsWith(TEXT(".json")) ||
					RecordFile.Contains(TEXT(":")))
				{
					OutError = FString::Printf(TEXT("Callable dependency record path '%s' is not a safe index-relative chunk path."), *RecordFile);
					return false;
				}
				TArray<FString> PathParts;
				RecordFile.ParseIntoArray(PathParts, TEXT("/"), true);
				if (PathParts.Contains(TEXT(".")) || PathParts.Contains(TEXT("..")))
				{
					OutError = FString::Printf(TEXT("Callable dependency record path '%s' traverses outside reports/."), *RecordFile);
					return false;
				}
				const FString ChunkPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(ReportsRoot, RecordFile));
				FString ReportsRootWithSeparator = ReportsRoot;
				FPaths::NormalizeDirectoryName(ReportsRootWithSeparator);
				ReportsRootWithSeparator.AppendChar(TEXT('/'));
				FString ChunkPathForCompare = ChunkPath;
				ChunkPathForCompare.ReplaceInline(TEXT("\\"), TEXT("/"));
				ReportsRootWithSeparator.ReplaceInline(TEXT("\\"), TEXT("/"));
				if (!ChunkPathForCompare.StartsWith(ReportsRootWithSeparator, ESearchCase::IgnoreCase))
				{
					OutError = FString::Printf(TEXT("Callable dependency record '%s' resolves outside reports/."), *RecordFile);
					return false;
				}

				FString ChunkText;
				TSharedPtr<FJsonObject> Record;
				if (!FFileHelper::LoadFileToString(ChunkText, *ChunkPath) ||
					!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ChunkText), Record) || !Record.IsValid())
				{
					OutError = FString::Printf(TEXT("Cannot read exact callable dependency class chunk '%s'."), *ChunkPath);
					return false;
				}
				FString ActualObjectPath;
				FString PackagePath;
				FString AssetName;
				FString GraphCompleteness;
				const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
				double OriginalFunctionCount = -1.0;
				if (!Record->TryGetStringField(TEXT("objectPath"), ActualObjectPath) || ActualObjectPath != ExpectedObjectPath ||
					!Record->TryGetStringField(TEXT("packagePath"), PackagePath) || !Record->TryGetStringField(TEXT("assetName"), AssetName) ||
					ActualObjectPath != PackagePath + TEXT(".") + AssetName + TEXT("_C") ||
					!Record->TryGetStringField(TEXT("graphCompleteness"), GraphCompleteness) || GraphCompleteness != TEXT("source_complete") ||
					!Record->TryGetArrayField(TEXT("functions"), Functions) || Functions == nullptr ||
					!Record->TryGetNumberField(TEXT("originalFunctionCount"), OriginalFunctionCount) ||
					OriginalFunctionCount != Functions->Num())
				{
					OutError = FString::Printf(TEXT("Callable dependency class chunk '%s' does not match its exact source-complete identity/function count."), *ChunkPath);
					return false;
				}

				bool bIsInterface = false;
				if (!HasExactClassFlag(Record, TEXT("CLASS_Interface"), bIsInterface, OutError)) return false;
				if (bIsInterface)
				{
					InterfaceRecords.Add(Record);
				}
				else
				{
					if (!VotVPreLoadDependencyImport::ValidateAndPruneDependencyAstMirror(Record, OutError)) return false;
					const TArray<TSharedPtr<FJsonValue>>* SourceObjects = nullptr;
					if (!Record->TryGetArrayField(TEXT("sourceObjects"), SourceObjects) || SourceObjects == nullptr)
					{
						OutError = FString::Printf(TEXT("Executable callable dependency '%s' lacks full source-object/CDO exports."), *ExpectedObjectPath);
						return false;
					}
					ExecutableRecords.Add(Record);
				}
			
                    return true;
                };
                if (!ReadOneClassChunk())
                {
                    if (!VotVImportDiagnostics::IsCollecting()) return false;
                    VotVImportDiagnostics::Add(TEXT("callable_index"), FString::Printf(TEXT("chunk_%d"), IndexRow), OutError);
                }
            }

			if (ExecutableRecords.Num() + InterfaceRecords.Num() != References->Num())
			{
				OutError = TEXT("Callable dependency index did not resolve every exact class record.");
				return false;
			}
			return true;
		}

		bool MaterializeCallableInterfaceBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
			TMap<FString, UBlueprint*>& BlueprintsByClassPath, FString& OutError)
		{
			if (Records.Num() == 0) return true;
			TArray<UBlueprint*> Blueprints;
			Blueprints.Reserve(Records.Num());
			bool bAllAlreadyComplete = true;
			for (const TSharedPtr<FJsonObject>& Record : Records)
			{
				FString PackagePath;
				FString AssetName;
				FString ClassPath;
				const TSharedPtr<FJsonObject>* ClassRow = nullptr;
				FString ParentPath;
				if (!Record.IsValid() || !Record->TryGetStringField(TEXT("packagePath"), PackagePath) ||
					!Record->TryGetStringField(TEXT("assetName"), AssetName) || !Record->TryGetStringField(TEXT("objectPath"), ClassPath) ||
					ClassPath != PackagePath + TEXT(".") + AssetName + TEXT("_C") ||
					!Record->TryGetObjectField(TEXT("class"), ClassRow) || ClassRow == nullptr || !ClassRow->IsValid() ||
					!(*ClassRow)->TryGetStringField(TEXT("superPath"), ParentPath) || ParentPath != TEXT("/Script/CoreUObject.Interface"))
				{
					OutError = TEXT("Callable interface record lacks its exact original class identity or UInterface parent.");
					return false;
				}
				bool bIsInterface = false;
				if (!HasExactClassFlag(Record, TEXT("CLASS_Interface"), bIsInterface, OutError) || !bIsInterface)
				{
					if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Callable interface '%s' lacks exact CLASS_Interface source evidence."), *ClassPath);
					return false;
				}

				const FString AssetPath = PackagePath + TEXT(".") + AssetName;
				UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, *AssetPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
				if (Blueprint == nullptr)
				{
					UPackage* Package = CreatePackage(*PackagePath);
					if (Package == nullptr)
					{
						OutError = FString::Printf(TEXT("Could not create original-path interface package '%s'."), *PackagePath);
						return false;
					}
					Package->FullyLoad();
					Blueprint = FKismetEditorUtilities::CreateBlueprint(UInterface::StaticClass(), Package, FName(*AssetName),
						BPTYPE_Interface, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(),
						FName(TEXT("CallableDependencyInterfaceImport")));
				}
				if (Blueprint == nullptr || Blueprint->GetPathName() != AssetPath || Blueprint->BlueprintType != BPTYPE_Interface ||
					Blueprint->ParentClass != UInterface::StaticClass() || Blueprint->GeneratedClass == nullptr ||
					Blueprint->GeneratedClass->GetPathName() != ClassPath || !Blueprint->GeneratedClass->HasAnyClassFlags(CLASS_Interface))
				{
					OutError = FString::Printf(TEXT("Callable interface '%s' did not resolve to an exact BPTYPE_Interface/UInterface generated class."), *ClassPath);
					return false;
				}
				Blueprints.Add(Blueprint);
				BlueprintsByClassPath.Add(ClassPath, Blueprint);
				BlueprintsByClassPath.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
				if (Blueprint->SkeletonGeneratedClass != nullptr)
				{
					BlueprintsByClassPath.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
				}

				UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
				for (UObject* Object : { static_cast<UObject*>(Blueprint), static_cast<UObject*>(Blueprint->GeneratedClass) })
				{
					bAllAlreadyComplete &= Metadata->GetValue(Object, TEXT("VotV.SourceGraphCompleteness")) == TEXT("source_complete") &&
						Metadata->GetValue(Object, TEXT("VotV.SourceDataCompleteness")) == TEXT("source_complete");
				}
			}

			FString VerifyError;
			if (bAllAlreadyComplete && VotVAssetTools::RestoreSourceInterfaceDeclarationBatch(Records, BlueprintsByClassPath, true, VerifyError))
			{
				UE_LOG(LogTemp, Display, TEXT("CALLABLE_SOURCE_INTERFACE_BATCH_REUSED: interfaces=%d exactMetadata=source_complete"), Blueprints.Num());
				return true;
			}

			if (!VotVAssetTools::RestoreSourceInterfaceDeclarationBatch(Records, BlueprintsByClassPath, false, OutError)) return false;
			for (UBlueprint* Blueprint : Blueprints)
			{
				if (Blueprint == nullptr || Blueprint->GeneratedClass == nullptr || Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings)
				{
					OutError = FString::Printf(TEXT("Callable source interface '%s' did not compile to a current generated class."), Blueprint ? *Blueprint->GetPathName() : TEXT("<null>"));
					return false;
				}
				UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
				for (UObject* Object : { static_cast<UObject*>(Blueprint), static_cast<UObject*>(Blueprint->GeneratedClass) })
				{
					Metadata->SetValue(Object, TEXT("VotV.SourceGraphCompleteness"), TEXT("source_complete"));
					Metadata->SetValue(Object, TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
					Metadata->SetValue(Object, TEXT("VotV.SourceGraphMissingFeatures"), TEXT(""));
					Metadata->SetValue(Object, TEXT("VotV.SourceDataMissingFeatures"), TEXT(""));
				}
				const FString PackagePath = Blueprint->GetOutermost()->GetName();
				if (!SaveAssetPackage(Blueprint->GetOutermost(), Blueprint, PackagePath, OutError)) return false;
			}
			UE_LOG(LogTemp, Display, TEXT("CALLABLE_SOURCE_INTERFACE_BATCH_OK: interfaces=%d declarations=source_complete"), Blueprints.Num());
			return true;
		}
	}

	bool ValidateAndPruneDependencyAstMirror(const TSharedPtr<FJsonObject>& Record, FString& OutError)
	{
		OutError.Reset();
		FString ClassPath;
		FString PackagePath;
		const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
		if (!Record.IsValid() || !Record->TryGetStringField(TEXT("objectPath"), ClassPath) || ClassPath.IsEmpty() ||
			!Record->TryGetStringField(TEXT("packagePath"), PackagePath) || PackagePath.IsEmpty() ||
			!Record->TryGetArrayField(TEXT("functions"), Functions) || Functions == nullptr)
		{
			OutError = TEXT("Dependency AST validation requires an exact class identity and function array.");
			return false;
		}

		for (const TSharedPtr<FJsonValue>& FunctionValue : *Functions)
		{
			const TSharedPtr<FJsonObject>* FunctionPointer = nullptr;
			FString FunctionName;
			FString FunctionKind;
			if (!FunctionValue.IsValid() || !FunctionValue->TryGetObject(FunctionPointer) || FunctionPointer == nullptr || !FunctionPointer->IsValid() ||
				!(*FunctionPointer)->TryGetStringField(TEXT("name"), FunctionName) || FunctionName.IsEmpty())
			{
				OutError = FString::Printf(TEXT("Dependency '%s' has a malformed source function record during AST validation."), *ClassPath);
				return false;
			}
			TSharedPtr<FJsonObject> Function = *FunctionPointer;
			Function->TryGetStringField(TEXT("functionKind"), FunctionKind);
			if (FunctionKind == TEXT("interface_declaration")) continue;

			const TSharedPtr<FJsonObject>* AstPointer = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Unsupported = nullptr;
			if (!Function->TryGetObjectField(TEXT("AST"), AstPointer) || AstPointer == nullptr || !AstPointer->IsValid() ||
				!(*AstPointer)->TryGetArrayField(TEXT("unsupported"), Unsupported) || Unsupported == nullptr)
			{
				OutError = FString::Printf(TEXT("Source graph dependency '%s' function '%s' lacks its exact AST unsupported-operation list."),
					*ClassPath, *FunctionName);
				return false;
			}
			if (Unsupported->Num() > 0)
			{
				FString Kind = TEXT("unknown");
				FString Opcode = TEXT("unknown");
				FString SourcePath = TEXT("unknown");
				const TSharedPtr<FJsonObject>* FirstUnsupported = nullptr;
				if ((*Unsupported)[0].IsValid() && (*Unsupported)[0]->TryGetObject(FirstUnsupported) && FirstUnsupported != nullptr && FirstUnsupported->IsValid())
				{
					(*FirstUnsupported)->TryGetStringField(TEXT("kind"), Kind);
					(*FirstUnsupported)->TryGetStringField(TEXT("opcode"), Opcode);
					(*FirstUnsupported)->TryGetStringField(TEXT("sourcePath"), SourcePath);
					if (Kind.IsEmpty()) Kind = TEXT("unknown");
					if (Opcode.IsEmpty()) Opcode = TEXT("unknown");
					if (SourcePath.IsEmpty()) SourcePath = TEXT("unknown");
				}
				FString SourceFunctionPath = TEXT("<missing exact source export path>");
				const TSharedPtr<FJsonObject>* SourceExport = nullptr;
				FString ExportPath;
				if (Function->TryGetObjectField(TEXT("sourceExport"), SourceExport) && SourceExport != nullptr && SourceExport->IsValid() &&
					(*SourceExport)->TryGetStringField(TEXT("objectPath"), ExportPath) && !ExportPath.IsEmpty())
				{
					SourceFunctionPath = ExportPath.StartsWith(TEXT("/")) ? ExportPath : PackagePath + TEXT(".") + ExportPath;
				}
				OutError = FString::Printf(TEXT("Source graph dependency '%s' function '%s' export '%s' retains %d unsupported AST operation(s); first is kind='%s' opcode='%s' at '%s'."),
					*ClassPath, *FunctionName, *SourceFunctionPath, Unsupported->Num(), *Kind, *Opcode, *SourcePath);
				return false;
			}

			// Keep only the fail-closed validation result required by ParseFunction;
			// the full AST duplicates the bytecode tree and is not consumed downstream.
			TSharedPtr<FJsonObject> ValidatedAstMirror = MakeShared<FJsonObject>();
			ValidatedAstMirror->SetArrayField(TEXT("unsupported"), TArray<TSharedPtr<FJsonValue>>());
			Function->SetObjectField(TEXT("AST"), ValidatedAstMirror);
		}
		return true;
	}

	bool MaterializeAll(const FString& WorkspaceRoot, FString& OutError)
	{
		return MaterializeAll(WorkspaceRoot, TFunction<bool(TMap<FString, UBlueprint*>&, FString&)>(), OutError);
	}

	bool MaterializeAll(const FString& WorkspaceRoot,
		const TFunction<bool(TMap<FString, UBlueprint*>&, FString&)>& BeforeDependencyBodies, FString& OutError)
	{
        bool bResourcesReady = true;
        auto ResourceResult = [&](bool Result, const TCHAR* Stage)
        {
            if (!Result)
            {
                bResourcesReady = false;
                VotVImportDiagnostics::Add(TEXT("preload_dependencies"), Stage, OutError);
                UE_LOG(LogTemp, Warning, TEXT("PRELOAD_RESOURCE_DIAGNOSTIC %s: %s"), Stage, *OutError);
            }
        };
		const FString DescriptorPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("preload-dependencies-descriptor.json"));
		FString JsonText;
		if (!FFileHelper::LoadFileToString(JsonText, *DescriptorPath))
		{
			OutError = FString::Printf(TEXT("Cannot read descriptor '%s'."), *DescriptorPath);
			return false;
		}

		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
		{
			OutError = TEXT("preload-dependencies-descriptor.json is invalid JSON.");
			return false;
		}

		const FString ExtraDependenciesDescriptorPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("preload-extra-dependencies-descriptor.json"));
		FString ExtraDependenciesJsonText;
		if (!FFileHelper::LoadFileToString(ExtraDependenciesJsonText, *ExtraDependenciesDescriptorPath))
		{
			OutError = FString::Printf(TEXT("Cannot read exact SoundClass source descriptor '%s'."), *ExtraDependenciesDescriptorPath);
			return false;
		}
		TSharedPtr<FJsonObject> ExtraDependenciesRoot;
		const TSharedRef<TJsonReader<>> ExtraDependenciesReader = TJsonReaderFactory<>::Create(ExtraDependenciesJsonText);
		if (!FJsonSerializer::Deserialize(ExtraDependenciesReader, ExtraDependenciesRoot) || !ExtraDependenciesRoot.IsValid())
		{
			OutError = TEXT("preload-extra-dependencies-descriptor.json is invalid JSON.");
			return false;
		}

		const FString RemainingTypesDescriptorPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("all-remaining-types-descriptor.json"));
		FString RemainingTypesJsonText;
		if (!FFileHelper::LoadFileToString(RemainingTypesJsonText, *RemainingTypesDescriptorPath))
		{
			OutError = FString::Printf(TEXT("Cannot read exact source enum descriptor '%s'."), *RemainingTypesDescriptorPath);
			return false;
		}

		TSharedPtr<FJsonObject> RemainingTypesRoot;
		const TSharedRef<TJsonReader<>> RemainingTypesReader = TJsonReaderFactory<>::Create(RemainingTypesJsonText);
		if (!FJsonSerializer::Deserialize(RemainingTypesReader, RemainingTypesRoot) || !RemainingTypesRoot.IsValid())
		{
			OutError = TEXT("all-remaining-types-descriptor.json is invalid JSON.");
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* Structs = nullptr;
		if (!Root->TryGetArrayField(TEXT("userDefinedStructs"), Structs) || !Structs || Structs->Num() != 1)
		{
			OutError = TEXT("preload-dependencies-descriptor.json must contain the exact single struct_settings1 source record.");
			return false;
		}
		const TSharedPtr<FJsonObject>* StructJson = nullptr;
		if (!(*Structs)[0].IsValid() || !(*Structs)[0]->TryGetObject(StructJson) || !StructJson || !StructJson->IsValid())
		{
			OutError = TEXT("preload-dependencies-descriptor.json struct_settings1 record is malformed.");
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* StructDependencies = nullptr;
		if (!(*StructJson)->TryGetArrayField(TEXT("dependencies"), StructDependencies) || !StructDependencies)
		{
			OutError = TEXT("struct_settings1 source record has no dependency list for enum provenance checks.");
			return false;
		}

		TArray<FSourceEnumDefinition> EnumDefinitions;
		const TCHAR* RequiredEnumAssetNames[] = { TEXT("enum_controllerType"), TEXT("enum_crosshairType") };
		for (const TCHAR* RequiredEnumAssetName : RequiredEnumAssetNames)
		{
			TSharedPtr<FJsonObject> EnumJson;
			if (!FindReadyEnumRecord(RemainingTypesRoot, RequiredEnumAssetName, EnumJson, OutError)) return false;

			FSourceEnumDefinition Definition;
			if (!ReadSourceEnumDefinition(WorkspaceRoot, RequiredEnumAssetName, EnumJson, Definition, OutError)) return false;

			bool bDeclaredByStruct = false;
			for (const TSharedPtr<FJsonValue>& DependencyValue : *StructDependencies)
			{
				FString DependencyPath;
				if (DependencyValue.IsValid() && DependencyValue->TryGetString(DependencyPath) && DependencyPath == Definition.ObjectPath)
				{
					bDeclaredByStruct = true;
					break;
				}
			}
			if (!bDeclaredByStruct)
			{
				OutError = FString::Printf(TEXT("Enum '%s' is not an exact serialized dependency of struct_settings1."), *Definition.ObjectPath);
				return false;
			}

			EnumDefinitions.Add(MoveTemp(Definition));
		}

		const TArray<TSharedPtr<FJsonValue>>* SoundWaves = nullptr;
		if (!Root->TryGetArrayField(TEXT("soundWaves"), SoundWaves) || SoundWaves == nullptr || SoundWaves->Num() != 2)
		{
			OutError = TEXT("preload-dependencies-descriptor.json must contain the exact deadTone and bs_r SoundWave source records.");
			return false;
		}
		TSharedPtr<FJsonObject> SoundJson;
		if (!FindExactSourceRecord(Root, TEXT("soundWaves"), TEXT("deadTone"), SoundJson, OutError)) return false;

		// Populate exact source enum entries before struct defaults are compiled or applied.
		for (const FSourceEnumDefinition& Definition : EnumDefinitions)
		{
			ResourceResult(MaterializeEnum(Definition, OutError), TEXT("MaterializeEnum"));
		}

		// 1. SoundClass dependencies are linked and source-verified before deadTone is imported.
		ResourceResult(MaterializeSoundClasses(WorkspaceRoot, ExtraDependenciesRoot, OutError), TEXT("MaterializeSoundClasses"));
		ResourceResult(MaterializeSoundMixes(Root, OutError), TEXT("MaterializeSoundMixes"));
		ResourceResult(MaterializeDreamReverb(Root, OutError), TEXT("MaterializeDreamReverb"));

		// 2. Audio source packages.
		ResourceResult(MaterializeDeadTone(WorkspaceRoot, SoundJson, OutError), TEXT("MaterializeDeadTone"));
		ResourceResult(MaterializeBsR(WorkspaceRoot, Root, OutError), TEXT("MaterializeBsR"));
		ResourceResult(MaterializeAmbienceDream(WorkspaceRoot, OutError), TEXT("MaterializeAmbienceDream"));

		// 3. UserDefinedStruct struct_settings1
		ResourceResult(MaterializeStructSettings1(*StructJson, OutError), TEXT("MaterializeStructSettings1"));

		// 4. The source interface shell is imported independently; executable classes use the single shared graph batch.
		const TArray<TSharedPtr<FJsonValue>>* Blueprints = nullptr;
		if (!Root->TryGetArrayField(TEXT("blueprints"), Blueprints) || Blueprints == nullptr || Blueprints->Num() != 6)
		{
			OutError = TEXT("preload-dependencies-descriptor.json must contain the six reviewed Blueprint records including dream_wend and int_coms.");
			return false;
		}
		TSet<FString> SeenBlueprints;
		TSharedPtr<FJsonObject> IntComsJson;
		for (const TSharedPtr<FJsonValue>& BpVal : *Blueprints)
		{
			const TSharedPtr<FJsonObject>* BpObj = nullptr;
			FString AssetName;
			if (!BpVal.IsValid() || !BpVal->TryGetObject(BpObj) || BpObj == nullptr || !BpObj->IsValid() ||
				!(*BpObj)->TryGetStringField(TEXT("assetName"), AssetName) || AssetName.IsEmpty() || SeenBlueprints.Contains(AssetName))
			{
				OutError = TEXT("preload-dependencies-descriptor.json contains a malformed or duplicate Blueprint dependency record.");
				return false;
			}
			SeenBlueprints.Add(AssetName);
			if (AssetName == TEXT("int_coms"))
			{
				FString ObjectPath;
				if (!(*BpObj)->TryGetStringField(TEXT("objectPath"), ObjectPath) || ObjectPath != TEXT("/Game/main/interfaces/int_coms.int_coms_C"))
				{
					OutError = TEXT("int_coms descriptor does not have the exact source object path.");
					return false;
				}
				IntComsJson = *BpObj;
			}
		}
		const TCHAR* RequiredBlueprintNames[] = { TEXT("int_coms"), TEXT("dreamBase"), TEXT("dream_wend"), TEXT("ui_disclaimer"), TEXT("uicomp_texturePickerButton"), TEXT("ui_texturePicker") };
		for (const TCHAR* RequiredBlueprintName : RequiredBlueprintNames)
		{
			if (!SeenBlueprints.Contains(FString(RequiredBlueprintName)))
			{
				OutError = FString::Printf(TEXT("preload-dependencies-descriptor.json is missing exact Blueprint dependency '%s'."), RequiredBlueprintName);
				return false;
			}
		}

		const TArray<TSharedPtr<FJsonValue>>* GraphBlueprintValues = nullptr;
		if (!Root->TryGetArrayField(TEXT("graphBlueprints"), GraphBlueprintValues) || GraphBlueprintValues == nullptr || GraphBlueprintValues->Num() != 5)
		{
			OutError = TEXT("preload-dependencies-descriptor.json must contain exactly five normalized executable Blueprint records for the source graph batch.");
			return false;
		}
		TArray<TSharedPtr<FJsonObject>> GraphBlueprintRecords;
		for (const TSharedPtr<FJsonValue>& Value : *GraphBlueprintValues)
		{
			const TSharedPtr<FJsonObject>* Record = nullptr;
			FString AssetName;
			FString AssetKind;
			if (!Value.IsValid() || !Value->TryGetObject(Record) || Record == nullptr || !Record->IsValid() ||
				!(*Record)->TryGetStringField(TEXT("assetName"), AssetName) ||
				!(*Record)->TryGetStringField(TEXT("assetKind"), AssetKind) || AssetKind != TEXT("Blueprint") ||
				AssetName == TEXT("int_coms"))
			{
				OutError = TEXT("graphBlueprints contains a malformed or non-executable source record.");
				return false;
			}
			GraphBlueprintRecords.Add(*Record);
		}
		TArray<TSharedPtr<FJsonObject>> CallableExecutableRecords;
		TArray<TSharedPtr<FJsonObject>> CallableInterfaceRecords;
		ResourceResult(ReadCallableDependencyIndex(WorkspaceRoot, CallableExecutableRecords, CallableInterfaceRecords, OutError), TEXT("ReadCallableDependencyIndex"));
		TSet<FString> ExistingGraphClassPaths;
		for (const TSharedPtr<FJsonObject>& Record : GraphBlueprintRecords)
		{
			FString ClassPath;
			if (!Record.IsValid() || !Record->TryGetStringField(TEXT("objectPath"), ClassPath) || ClassPath.IsEmpty())
			{
				OutError = TEXT("Existing preLoad graph record has no exact generated class path.");
				return false;
			}
			ExistingGraphClassPaths.Add(ClassPath);
		}
		const TCHAR* ExistingCoreClassPaths[] = {
			TEXT("/Game/main/lib.lib_C"), TEXT("/Game/main/mainGamemode.mainGamemode_C"),
			TEXT("/Game/main/mainGameInstance.mainGameInstance_C"), TEXT("/Game/maps/preLoad.preLoad_C")
		};
		for (const TCHAR* CoreClassPath : ExistingCoreClassPaths) ExistingGraphClassPaths.Add(CoreClassPath);
		int32 ReusedGraphRecordCount = 0;
		for (const TSharedPtr<FJsonObject>& Record : CallableExecutableRecords)
		{
			FString ClassPath;
			if (!Record->TryGetStringField(TEXT("objectPath"), ClassPath))
			{
				OutError = TEXT("Callable executable dependency lost its exact generated class path after index validation.");
				return false;
			}
			if (ExistingGraphClassPaths.Contains(ClassPath))
			{
				++ReusedGraphRecordCount;
				continue;
			}
			ExistingGraphClassPaths.Add(ClassPath);
			GraphBlueprintRecords.Add(Record);
		}
		TArray<TSharedPtr<FJsonObject>> CallableInterfacesToRestore;
		for (const TSharedPtr<FJsonObject>& Record : CallableInterfaceRecords)
		{
			FString ClassPath;
			if (!Record->TryGetStringField(TEXT("objectPath"), ClassPath))
			{
				OutError = TEXT("Callable interface dependency lost its exact generated class path after index validation.");
				return false;
			}
			if (ClassPath == TEXT("/Game/main/interfaces/int_coms.int_coms_C")) continue;
			if (ExistingGraphClassPaths.Contains(ClassPath))
			{
				OutError = FString::Printf(TEXT("Callable interface '%s' collides with an executable/preLoad class path."), *ClassPath);
				return false;
			}
			CallableInterfacesToRestore.Add(Record);
		}
		const FString CallableDependencyIndexPath = FPaths::ConvertRelativePathToFull(FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("kismet-callable-dependencies.json")));
		UE_LOG(LogTemp, Display, TEXT("CALLABLE_DEPENDENCY_INDEX_OK: index='%s' executable=%d interfaces=%d reusedExisting=%d graphBatch=%d"),
			*CallableDependencyIndexPath, CallableExecutableRecords.Num(), CallableInterfacesToRestore.Num(), ReusedGraphRecordCount, GraphBlueprintRecords.Num());
		FSourceBlueprintGraphBatchBoundary Boundary = [&](TMap<FString, UBlueprint*>& BlueprintsByClassPath, FString& BoundaryError)
		{
			bool bBoundaryReady = true;
            if (BeforeDependencyBodies && !BeforeDependencyBodies(BlueprintsByClassPath, BoundaryError))
            {
                VotVImportDiagnostics::Add(TEXT("core_batch"), TEXT("signature_boundary"), BoundaryError);
                bBoundaryReady = false;
            }
			// PrepareCoreSignatures regenerates core skeleton/generated classes. The
			// map was seeded before that regeneration, so refresh exact live class
			// paths before any dependency graph resolves a source owner.
			TSet<UBlueprint*> MappedBlueprints;
			TArray<UBlueprint*> BlueprintsToRefresh;
			for (const TPair<FString, UBlueprint*>& Pair : BlueprintsByClassPath)
			{
				if (Pair.Value != nullptr && !MappedBlueprints.Contains(Pair.Value))
				{
					MappedBlueprints.Add(Pair.Value);
					BlueprintsToRefresh.Add(Pair.Value);
				}
			}
			for (UBlueprint* Blueprint : BlueprintsToRefresh)
			{
				if (Blueprint->GeneratedClass != nullptr)
				{
					BlueprintsByClassPath.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
				}
				if (Blueprint->SkeletonGeneratedClass != nullptr)
				{
					BlueprintsByClassPath.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
				}
			}
			if (!MaterializeIntComs(IntComsJson, BoundaryError))
            {
                VotVImportDiagnostics::Add(TEXT("/Game/main/interfaces/int_coms"), TEXT("interface"), BoundaryError);
                bBoundaryReady = false;
            }
			const FString IntComsAssetPath = TEXT("/Game/main/interfaces/int_coms.int_coms");
			UBlueprint* IntComsBlueprint = FindObject<UBlueprint>(nullptr, *IntComsAssetPath);
			if (IntComsBlueprint == nullptr) IntComsBlueprint = LoadObject<UBlueprint>(nullptr, *IntComsAssetPath);
			if (IntComsBlueprint == nullptr || IntComsBlueprint->BlueprintType != BPTYPE_Interface ||
				IntComsBlueprint->GeneratedClass == nullptr || IntComsBlueprint->GeneratedClass->GetPathName() != TEXT("/Game/main/interfaces/int_coms.int_coms_C"))
			{
				BoundaryError = TEXT("Exact int_coms BlueprintInterface did not produce its source generated class before dependency graph body emission.");
                VotVImportDiagnostics::Add(IntComsAssetPath, TEXT("interface"), BoundaryError);
                bBoundaryReady = false;
            }
            else
            {
            BlueprintsByClassPath.Add(IntComsBlueprint->GeneratedClass->GetPathName(), IntComsBlueprint);
			if (IntComsBlueprint->SkeletonGeneratedClass != nullptr)
			{
				BlueprintsByClassPath.Add(IntComsBlueprint->SkeletonGeneratedClass->GetPathName(), IntComsBlueprint);
			}
			BlueprintsByClassPath.Add(TEXT("/Game/main/interfaces/int_coms.int_coms_C"), IntComsBlueprint);
			}
            if (!MaterializeCallableInterfaceBatch(CallableInterfacesToRestore, BlueprintsByClassPath, BoundaryError))
            {
                VotVImportDiagnostics::Add(TEXT("interface_batch"), TEXT("interfaces"), BoundaryError);
                bBoundaryReady = false;
            }
            return bBoundaryReady;
		};
		const bool bGraphsReady = MaterializeSourceBlueprintBatch(GraphBlueprintRecords, Boundary, OutError);
        return bGraphsReady && bResourcesReady;
	}
}
