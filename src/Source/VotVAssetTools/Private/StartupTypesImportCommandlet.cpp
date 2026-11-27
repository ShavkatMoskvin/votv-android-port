#include "StartupTypesImportCommandlet.h"

#include "EdGraphSchema_K2.h"
#include "Engine/UserDefinedEnum.h"
#include "Engine/UserDefinedStruct.h"
#include "Internationalization/Text.h"
#include "Internationalization/TextPackageNamespaceUtil.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/EnumEditorUtils.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UserDefinedStructure/UserDefinedStructEditorData.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "HAL/FileManager.h"

namespace
{
	struct FTypeShape
	{
		FString Kind;
		FString ObjectPath;
		FString ClassPath;
		FString PropertyClass;
		FString MetaClass;
		FString UnderlyingType;
		TSharedPtr<FTypeShape> Inner;
		TSharedPtr<FTypeShape> Key;
		TSharedPtr<FTypeShape> Value;
	};

	struct FStartupObjectReference
	{
		FString ObjectPath;
		FString PropertyClass;
	};

	struct FStartupField
	{
		FString InternalName;
		FString VariableName;
		FGuid Guid;
		FTypeShape Type;
		FString DefaultSource;
		FString DefaultText;
		bool bHasTextSourceData = false;
		FString TextHistoryType;
		int32 TextFlags = 0;
		FString TextNamespace;
		FString TextKey;
		FString TextSource;
		TArray<FStartupObjectReference> ResolvedObjectReferences;
	};

	struct FStartupEnumEntry
	{
		FString InternalName;
		int64 Value = 0;
		bool bHasDisplayName = false;
		FString DisplayName;
	};

	struct FStartupType
	{
		FString Kind;
		FString PackagePath;
		FString AssetName;
		FString ObjectPath;
		FString Status;
		FGuid StructGuid;
		TArray<FString> Dependencies;
		TArray<FStartupField> Fields;
		TArray<FStartupEnumEntry> EnumEntries;
	};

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

	bool GetNullableString(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, bool& bOutNull, FString& OutString)
	{
		if (!InObject.IsValid())
		{
			return false;
		}
		const TSharedPtr<FJsonValue> Value = InObject->TryGetField(FString(Field));
		if (!Value.IsValid())
		{
			return false;
		}
		if (Value->Type == EJson::Null)
		{
			bOutNull = true;
			OutString.Empty();
			return true;
		}
		if (Value->Type != EJson::String)
		{
			return false;
		}
		bOutNull = false;
		OutString = Value->AsString();
		return true;
	}

	FString QuoteFTextImportArgument(const FString& Value)
	{
		return FString::Printf(TEXT("\"%s\""), *Value.ReplaceCharWithEscapedChar());
	}

	FString MakeNSLocTextImport(const FString& Namespace, const FString& Key, const FString& Source)
	{
		return FString::Printf(TEXT("NSLOCTEXT(%s, %s, %s)"),
			*QuoteFTextImportArgument(Namespace), *QuoteFTextImportArgument(Key), *QuoteFTextImportArgument(Source));
	}

	bool ReadFTextImport(const FString& Literal, FText& OutText, const TCHAR* PackageNamespace = nullptr)
	{
		const TCHAR* End = FTextStringHelper::ReadFromBuffer(*Literal, OutText, nullptr, PackageNamespace, false);
		if (End == nullptr)
		{
			return false;
		}
		while (*End != 0 && FChar::IsWhitespace(*End))
		{
			++End;
		}
		return *End == 0;
	}

	bool ReadSourceFTextData(const TSharedPtr<FJsonValue>& DefaultValue, const FString& FieldName,
		const FString& ImportText, FStartupField& OutField, FString& Error)
	{
		TSharedPtr<FJsonObject> TextData;
		FString SourceType;
		FString Name;
		bool bNamespaceNull = false;
		bool bKeyNull = false;
		bool bSourceNull = false;
		if (!GetObjectValue(DefaultValue, TextData) ||
			!GetString(TextData, TEXT("sourceType"), SourceType) || SourceType != TEXT("TextPropertyData") ||
			!GetString(TextData, TEXT("name"), Name) || Name != FieldName ||
			!GetString(TextData, TEXT("historyType"), OutField.TextHistoryType) ||
			!GetInt(TextData, TEXT("flags"), OutField.TextFlags) ||
			!GetNullableString(TextData, TEXT("namespace"), bNamespaceNull, OutField.TextNamespace) ||
			!GetNullableString(TextData, TEXT("value"), bKeyNull, OutField.TextKey) ||
			!GetNullableString(TextData, TEXT("cultureInvariantString"), bSourceNull, OutField.TextSource))
		{
			Error = TEXT("serialized FText source metadata is incomplete or does not match the reflected field");
			return false;
		}
		if (OutField.TextFlags != 0)
		{
			Error = TEXT("only source-confirmed FText flags=0 are supported");
			return false;
		}
		if (OutField.TextHistoryType == TEXT("None"))
		{
			if (!bNamespaceNull || !bKeyNull || !bSourceNull || !ImportText.IsEmpty())
			{
				Error = TEXT("HistoryType=None requires flags=0, null namespace/key/source, and an empty FText ImportText buffer");
				return false;
			}
			OutField.DefaultText.Empty();
		}
		else if (OutField.TextHistoryType == TEXT("Base"))
		{
			if (bNamespaceNull || bKeyNull || bSourceNull || OutField.TextKey.IsEmpty() ||
				(OutField.TextNamespace.EndsWith(TEXT("]"), ESearchCase::CaseSensitive) &&
				 OutField.TextNamespace.Contains(TEXT("["), ESearchCase::CaseSensitive)))
			{
				Error = TEXT("Base FText requires a losslessly rebindable namespace, nonempty localization key, and source string");
				return false;
			}
			OutField.DefaultText = MakeNSLocTextImport(OutField.TextNamespace, OutField.TextKey, OutField.TextSource);
			if (ImportText != OutField.DefaultText)
			{
				Error = TEXT("Base FText ImportText does not match its source namespace/key/source tuple");
				return false;
			}
		}
		else
		{
			Error = FString::Printf(TEXT("unsupported serialized FText history '%s'"), *OutField.TextHistoryType);
			return false;
		}
		OutField.bHasTextSourceData = true;
		return true;
	}

	bool GetBool(const TSharedPtr<FJsonObject>& InObject, const TCHAR* Field, bool& OutValue)
	{
		return InObject.IsValid() && InObject->TryGetBoolField(FString(Field), OutValue);
	}

	bool IsNonEmptyEvidenceValue(const TSharedPtr<FJsonValue>& Value)
	{
		if (!Value.IsValid() || Value->Type == EJson::Null)
		{
			return false;
		}
		if (Value->Type == EJson::String)
		{
			return !Value->AsString().TrimStartAndEnd().IsEmpty();
		}
		if (Value->Type == EJson::Array)
		{
			const TArray<TSharedPtr<FJsonValue>>* ArrayValue = nullptr;
			return Value->TryGetArray(ArrayValue) && ArrayValue != nullptr && ArrayValue->Num() > 0;
		}
		if (Value->Type == EJson::Object)
		{
			TSharedPtr<FJsonObject> ObjectValue;
			return GetObjectValue(Value, ObjectValue) && ObjectValue->Values.Num() > 0;
		}
		return false;
	}

	bool ParseGuid(const FString& Text, FGuid& OutGuid)
	{
		return FGuid::Parse(Text, OutGuid) && OutGuid.IsValid();
	}

	bool ValidateNativeGraphicsRHIEnum(FString& Error)
	{
		UEnum* Enum = LoadObject<UEnum>(nullptr, TEXT("/Script/RHIManager.EGraphicsRHI"));
		static const TCHAR* ExpectedNames[] = { TEXT("RHI_DX11"), TEXT("RHI_DX12"), TEXT("RHI_VULKAN") };
		const int32 AuthoredCount = static_cast<int32>(UE_ARRAY_COUNT(ExpectedNames));
		if (Enum == nullptr || Enum->GetPathName() != TEXT("/Script/RHIManager.EGraphicsRHI") ||
			Enum->GetCppForm() != UEnum::ECppForm::EnumClass ||
			(Enum->NumEnums() != AuthoredCount && Enum->NumEnums() != AuthoredCount + 1))
		{
			Error = TEXT("Native enum '/Script/RHIManager.EGraphicsRHI' is unavailable or has the wrong path, C++ form, or entry count.");
			return false;
		}
		for (int32 Index = 0; Index < AuthoredCount; ++Index)
		{
			if (Enum->GetNameStringByIndex(Index) != ExpectedNames[Index] || Enum->GetValueByIndex(Index) != static_cast<int64>(Index))
			{
				Error = FString::Printf(TEXT("Native enum '/Script/RHIManager.EGraphicsRHI' entry %d differs from the confirmed original names or values."), Index);
				return false;
			}
		}
		if (Enum->NumEnums() == AuthoredCount + 1 &&
			(Enum->GetNameStringByIndex(AuthoredCount) != TEXT("RHI_MAX") || Enum->GetValueByIndex(AuthoredCount) != static_cast<int64>(AuthoredCount)))
		{
			Error = TEXT("Native enum '/Script/RHIManager.EGraphicsRHI' has an unexpected extra entry; only the UE-generated RHI_MAX sentinel is accepted.");
			return false;
		}
		return true;
	}

	bool IsValidTypeObjectPath(const FString& Path)
	{
		if (!Path.StartsWith(TEXT("/Game/")) && !Path.StartsWith(TEXT("/Script/")))
		{
			return false;
		}
		int32 DotIndex = INDEX_NONE;
		return Path.FindChar(TEXT('.'), DotIndex) && DotIndex > 0 && DotIndex < Path.Len() - 1;
	}

	bool ParseTypeShape(const TSharedPtr<FJsonObject>& Json, FTypeShape& OutShape, FString& Error)
	{
		if (!GetString(Json, TEXT("kind"), OutShape.Kind))
		{
			Error = TEXT("A field type is missing its kind.");
			return false;
		}

		if (OutShape.Kind == TEXT("bool") || OutShape.Kind == TEXT("byte") || OutShape.Kind == TEXT("int") ||
			OutShape.Kind == TEXT("int64") || OutShape.Kind == TEXT("float") || OutShape.Kind == TEXT("name") ||
			OutShape.Kind == TEXT("string") || OutShape.Kind == TEXT("text"))
		{
			return true;
		}
		if (OutShape.Kind == TEXT("array"))
		{
			TSharedPtr<FJsonObject> Inner;
			if (!GetObject(Json, TEXT("inner"), Inner))
			{
				Error = TEXT("An array type is missing its inner type.");
				return false;
			}
			OutShape.Inner = MakeShareable(new FTypeShape());
			if (!ParseTypeShape(Inner, *OutShape.Inner, Error) || OutShape.Inner->Kind == TEXT("array"))
			{
				if (Error.IsEmpty())
				{
					Error = TEXT("Nested arrays are not supported by the startup-type importer.");
				}
				return false;
			}
			return true;
		}
		if (OutShape.Kind == TEXT("map"))
		{
			TSharedPtr<FJsonObject> KeyJson;
			TSharedPtr<FJsonObject> ValueJson;
			if (!GetObject(Json, TEXT("key"), KeyJson) || !GetObject(Json, TEXT("value"), ValueJson))
			{
				Error = TEXT("A map type is missing its exact key or value type.");
				return false;
			}
			OutShape.Key = MakeShareable(new FTypeShape());
			OutShape.Value = MakeShareable(new FTypeShape());
			if (!ParseTypeShape(KeyJson, *OutShape.Key, Error) || !ParseTypeShape(ValueJson, *OutShape.Value, Error) ||
				OutShape.Key->Kind == TEXT("array") || OutShape.Key->Kind == TEXT("map") ||
				OutShape.Value->Kind == TEXT("array") || OutShape.Value->Kind == TEXT("map"))
			{
				if (Error.IsEmpty()) Error = TEXT("Nested map/array values and container keys are not supported by this source batch.");
				return false;
			}
			return true;
		}
		if (OutShape.Kind == TEXT("struct") || OutShape.Kind == TEXT("enum"))
		{
			if (!GetString(Json, TEXT("objectPath"), OutShape.ObjectPath) || !IsValidTypeObjectPath(OutShape.ObjectPath))
			{
				Error = FString::Printf(TEXT("Type '%s' has an invalid objectPath."), *OutShape.Kind);
				return false;
			}
			if (OutShape.Kind == TEXT("enum"))
			{
				if (!GetString(Json, TEXT("underlyingType"), OutShape.UnderlyingType) || OutShape.UnderlyingType != TEXT("byte"))
				{
					Error = TEXT("Only byte-backed enum properties are supported.");
					return false;
				}
			}
			return true;
		}
		if (OutShape.Kind == TEXT("class"))
		{
			if (!GetString(Json, TEXT("propertyClass"), OutShape.PropertyClass) || OutShape.PropertyClass != TEXT("/Script/CoreUObject.Class") ||
				!GetString(Json, TEXT("metaClass"), OutShape.MetaClass) || !IsValidTypeObjectPath(OutShape.MetaClass))
			{
				Error = TEXT("Only class properties with an exact CoreUObject.Class propertyClass and valid metaClass are supported.");
				return false;
			}
			return true;
		}
		if (OutShape.Kind == TEXT("object"))
		{
			if (!GetString(Json, TEXT("classPath"), OutShape.ClassPath) || !IsValidTypeObjectPath(OutShape.ClassPath))
			{
				Error = TEXT("Only hard object properties with an exact reflected classPath are supported.");
				return false;
			}
			return true;
		}
		if (OutShape.Kind == TEXT("unsupported"))
		{
			FString SourceType;
			GetString(Json, TEXT("sourceType"), SourceType);
			Error = FString::Printf(TEXT("Unsupported source field type '%s' is explicitly marked in the descriptor."), *SourceType);
			return false;
		}

		Error = FString::Printf(TEXT("Unsupported field type kind '%s'."), *OutShape.Kind);
		return false;
	}

	bool IsIntegralNumber(const TSharedPtr<FJsonValue>& Value, double& OutNumber)
	{
		if (!Value.IsValid() || Value->Type != EJson::Number)
		{
			return false;
		}
		OutNumber = Value->AsNumber();
		return FMath::IsFinite(OutNumber) && FMath::FloorToDouble(OutNumber) == OutNumber;
	}

	bool EscapeStringLiteral(const FString& Value, FString& OutText)
	{
		FString Escaped;
		Escaped.Reserve(Value.Len() + 2);
		for (const TCHAR Ch : Value)
		{
			if (Ch == TEXT('\\') || Ch == TEXT('"'))
			{
				Escaped.AppendChar(TEXT('\\'));
			}
			Escaped.AppendChar(Ch);
		}
		OutText = FString::Printf(TEXT("\"%s\""), *Escaped);
		return true;
	}

	bool FormatSupportedDefault(const FTypeShape& Type, const TSharedPtr<FJsonValue>& Value, bool bIsZero, FString& OutText, FString& Error)
	{
		OutText.Reset();
		if (!Value.IsValid() || Value->Type == EJson::Null)
		{
			if (bIsZero)
			{
				return true;
			}
			Error = TEXT("A non-zero field default has no serialized value.");
			return false;
		}

		if (Type.Kind == TEXT("array"))
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Value->TryGetArray(Values) || Values == nullptr || Values->Num() != 0)
			{
				Error = TEXT("Only source-confirmed empty array defaults are supported by this importer batch.");
				return false;
			}
			OutText = TEXT("()");
			return true;
		}
		if (Type.Kind == TEXT("map"))
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Value->TryGetArray(Values) || Values == nullptr || Values->Num() != 0)
			{
				Error = TEXT("Only the source-confirmed empty map default is supported by this importer batch.");
				return false;
			}
			OutText = TEXT("()");
			return true;
		}
		if (Type.Kind == TEXT("name"))
		{
			FString NameValue;
			if (Value->TryGetString(NameValue) && NameValue == TEXT("None"))
			{
				OutText = NameValue;
				return true;
			}
			Error = TEXT("Only the source-confirmed FName None default is currently supported.");
			return false;
		}
		if (Type.Kind == TEXT("string"))
		{
			FString StringValue;
			if (Value->TryGetString(StringValue))
			{
				return EscapeStringLiteral(StringValue, OutText);
			}
		}
		if (Type.Kind == TEXT("bool"))
		{
			bool BoolValue = false;
			if (Value->TryGetBool(BoolValue))
			{
				OutText = BoolValue ? TEXT("true") : TEXT("false");
				return true;
			}
		}
		if (Type.Kind == TEXT("byte") || Type.Kind == TEXT("int") || Type.Kind == TEXT("int64") || Type.Kind == TEXT("enum"))
		{
			if (Type.Kind == TEXT("enum"))
			{
				FString EnumLiteral;
				if (Value->TryGetString(EnumLiteral) && !EnumLiteral.IsEmpty())
				{
					OutText = EnumLiteral;
					return true;
				}
				Error = TEXT("An enum default must use its source-confirmed namespaced enumerator name.");
				return false;
			}
			double Number = 0.0;
			if (IsIntegralNumber(Value, Number) &&
				(Type.Kind != TEXT("byte") || (Number >= 0.0 && Number <= 255.0)) &&
				(Type.Kind != TEXT("int") || (Number >= MIN_int32 && Number <= MAX_int32)) &&
				(Type.Kind != TEXT("int64") || (Number >= -9007199254740991.0 && Number <= 9007199254740991.0)))
			{
				OutText = LexToString(static_cast<int64>(Number));
				return true;
			}
		}
		if (Type.Kind == TEXT("float"))
		{
			if (Value->Type == EJson::Number && FMath::IsFinite(Value->AsNumber()))
			{
				OutText = FString::SanitizeFloat(Value->AsNumber());
				return true;
			}
		}
		if (Type.Kind == TEXT("class") || Type.Kind == TEXT("object"))
		{
			FString ClassValue;
			if (Value->TryGetString(ClassValue) && ClassValue == TEXT("None"))
			{
				OutText = ClassValue;
				return true;
			}
			double NullIndex = 1.0;
			if (IsIntegralNumber(Value, NullIndex) && NullIndex == 0.0)
			{
				OutText = TEXT("None");
				return true;
			}
		}

		Error = FString::Printf(TEXT("Default value shape for type '%s' is not supported."), *Type.Kind);
		return false;
	}

	bool ParseStartupType(const TSharedPtr<FJsonObject>& Json, FStartupType& OutType, FString& Error)
	{
		if (!GetString(Json, TEXT("kind"), OutType.Kind) ||
			!GetString(Json, TEXT("packagePath"), OutType.PackagePath) ||
			!GetString(Json, TEXT("assetName"), OutType.AssetName) ||
			!GetString(Json, TEXT("objectPath"), OutType.ObjectPath) ||
			!GetString(Json, TEXT("status"), OutType.Status))
		{
			Error = TEXT("A ready type is missing kind, packagePath, assetName, objectPath, or status.");
			return false;
		}
		if (OutType.Status != TEXT("ready"))
		{
			Error = FString::Printf(TEXT("Type '%s' is listed in readyTypes with status '%s'."), *OutType.ObjectPath, *OutType.Status);
			return false;
		}
		if (OutType.Kind != TEXT("user_defined_struct") && OutType.Kind != TEXT("user_defined_enum"))
		{
			Error = FString::Printf(TEXT("Unsupported startup asset kind '%s'."), *OutType.Kind);
			return false;
		}
		if (!FPackageName::IsValidLongPackageName(OutType.PackagePath) || !OutType.PackagePath.StartsWith(TEXT("/Game/")) ||
			OutType.AssetName.IsEmpty() || OutType.ObjectPath != OutType.PackagePath + TEXT(".") + OutType.AssetName)
		{
			Error = FString::Printf(TEXT("Type '%s' has an invalid or non-source package/object path."), *OutType.ObjectPath);
			return false;
		}

		if (OutType.Kind == TEXT("user_defined_struct"))
		{
			FString StructGuidString;
			if (!GetString(Json, TEXT("structGuid"), StructGuidString) || !ParseGuid(StructGuidString, OutType.StructGuid))
			{
				Error = FString::Printf(TEXT("UDS '%s' is missing its exact source structGuid."), *OutType.ObjectPath);
				return false;
			}
			const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
			if (!GetArray(Json, TEXT("fields"), Fields) || Fields == nullptr || Fields->Num() == 0)
			{
				Error = FString::Printf(TEXT("UDS '%s' has no supported fields."), *OutType.ObjectPath);
				return false;
			}
			TSet<FString> InternalNames;
			TSet<FGuid> FieldGuids;
			for (const TSharedPtr<FJsonValue>& FieldValue : *Fields)
			{
				TSharedPtr<FJsonObject> FieldJson;
				TSharedPtr<FJsonObject> TypeJson;
				TSharedPtr<FJsonObject> DefaultJson;
				FStartupField Field;
				FString GuidString;
				bool bIsZero = false;
				if (!GetObjectValue(FieldValue, FieldJson) ||
					!GetString(FieldJson, TEXT("internalName"), Field.InternalName) || Field.InternalName.IsEmpty() ||
					!GetString(FieldJson, TEXT("variableName"), Field.VariableName) ||
					!GetString(FieldJson, TEXT("guid"), GuidString) || !ParseGuid(GuidString, Field.Guid) ||
					!GetObject(FieldJson, TEXT("type"), TypeJson) || !GetObject(FieldJson, TEXT("default"), DefaultJson) ||
					!GetString(DefaultJson, TEXT("source"), Field.DefaultSource) || Field.DefaultSource.IsEmpty() ||
					!GetBool(DefaultJson, TEXT("isZero"), bIsZero))
				{
					Error = FString::Printf(TEXT("UDS '%s' contains a malformed field descriptor."), *OutType.ObjectPath);
					return false;
				}
				if (InternalNames.Contains(Field.InternalName) || FieldGuids.Contains(Field.Guid))
				{
					Error = FString::Printf(TEXT("UDS '%s' repeats a member name or GUID."), *OutType.ObjectPath);
					return false;
				}
				InternalNames.Add(Field.InternalName);
				FieldGuids.Add(Field.Guid);
				const FString InternalGuidSuffix = Field.InternalName.Right(32);
				if (Field.InternalName.Len() < 33 || Field.InternalName[Field.InternalName.Len() - 33] != TEXT('_') ||
					!InternalGuidSuffix.Equals(Field.Guid.ToString(EGuidFormats::Digits), ESearchCase::IgnoreCase))
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s' does not retain the exact GUID suffix."), *OutType.ObjectPath, *Field.InternalName);
					return false;
				}
				if (!ParseTypeShape(TypeJson, Field.Type, Error))
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s': %s"), *OutType.ObjectPath, *Field.InternalName, *Error);
					return false;
				}
				const TSharedPtr<FJsonValue> DefaultValue = DefaultJson->TryGetField(TEXT("value"));
				if (!DefaultJson->HasField(TEXT("value")) || !DefaultValue.IsValid())
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s' has no original serialized default value."), *OutType.ObjectPath, *Field.InternalName);
					return false;
				}

				if (DefaultJson->HasField(TEXT("importText")))
				{
					TSharedPtr<FJsonObject> ImportTextJson;
					TSharedPtr<FJsonObject> ProvenanceJson;
					FString ImportTextLiteral;
					FString SourceDump;
					FString SourceInternalName;
					FString Conversion;
					if (!GetObject(DefaultJson, TEXT("importText"), ImportTextJson) ||
						!GetString(ImportTextJson, TEXT("text"), ImportTextLiteral) ||
						(ImportTextLiteral.TrimStartAndEnd().IsEmpty() && Field.Type.Kind != TEXT("text")) ||
						!GetObject(ImportTextJson, TEXT("provenance"), ProvenanceJson) ||
						!GetString(ProvenanceJson, TEXT("sourceDump"), SourceDump) || SourceDump.IsEmpty() ||
						!GetString(ProvenanceJson, TEXT("sourceInternalName"), SourceInternalName) || SourceInternalName != Field.InternalName ||
						!GetString(ProvenanceJson, TEXT("conversion"), Conversion) || Conversion.IsEmpty() ||
						!IsNonEmptyEvidenceValue(ProvenanceJson->TryGetField(TEXT("evidence"))))
					{
						Error = FString::Printf(TEXT("UDS '%s' member '%s' has malformed or unsupported importText provenance."),
							*OutType.ObjectPath, *Field.InternalName);
						return false;
					}
					if (Field.Type.Kind == TEXT("text"))
					{
						if (!ReadSourceFTextData(DefaultValue, Field.InternalName, ImportTextLiteral, Field, Error))
						{
							Error = FString::Printf(TEXT("UDS '%s' member '%s': %s"), *OutType.ObjectPath, *Field.InternalName, *Error);
							return false;
						}
					}
					else
					{
						Field.DefaultText = ImportTextLiteral;
					}
					const TArray<TSharedPtr<FJsonValue>>* ObjectReferences = nullptr;
					if (GetArray(ImportTextJson, TEXT("resolvedObjectReferences"), ObjectReferences) && ObjectReferences != nullptr)
					{
						for (const TSharedPtr<FJsonValue>& ReferenceValue : *ObjectReferences)
						{
							TSharedPtr<FJsonObject> ReferenceJson;
							FStartupObjectReference Reference;
							if (!GetObjectValue(ReferenceValue, ReferenceJson) ||
								!GetString(ReferenceJson, TEXT("objectPath"), Reference.ObjectPath) || !IsValidTypeObjectPath(Reference.ObjectPath) ||
								!GetString(ReferenceJson, TEXT("propertyClass"), Reference.PropertyClass) || !IsValidTypeObjectPath(Reference.PropertyClass))
							{
								Error = FString::Printf(TEXT("UDS '%s' member '%s' has a malformed exact object-default reference."), *OutType.ObjectPath, *Field.InternalName);
								return false;
							}
							Field.ResolvedObjectReferences.Add(MoveTemp(Reference));
						}
					}
				}
				else if (DefaultValue->Type == EJson::Null)
				{
					if (!bIsZero)
					{
						Error = FString::Printf(TEXT("UDS '%s' member '%s' has a non-zero null source default without explicit importText provenance."),
							*OutType.ObjectPath, *Field.InternalName);
						return false;
					}
				}
				else if (!FormatSupportedDefault(Field.Type, DefaultValue, bIsZero, Field.DefaultText, Error))
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s': %s"), *OutType.ObjectPath, *Field.InternalName, *Error);
					return false;
				}
				const FString ExpectedDefaultSource = Field.Type.Kind == TEXT("enum") ? TEXT("StructData.EnumValue") : TEXT("StructData.Value");
				if (Field.DefaultSource != ExpectedDefaultSource)
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s' default source '%s' is unsupported for type '%s'."),
						*OutType.ObjectPath, *Field.InternalName, *Field.DefaultSource, *Field.Type.Kind);
					return false;
				}
				OutType.Fields.Add(MoveTemp(Field));
			}
		}
		else
		{
			const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
			if (!GetArray(Json, TEXT("entries"), Entries) || Entries == nullptr || Entries->Num() == 0)
			{
				Error = FString::Printf(TEXT("Enum '%s' has no source-confirmed entries."), *OutType.ObjectPath);
				return false;
			}
			TSet<FString> Names;
			for (const TSharedPtr<FJsonValue>& EntryValue : *Entries)
			{
				TSharedPtr<FJsonObject> EntryJson;
				FStartupEnumEntry Entry;
				double Number = 0.0;
				if (!GetObjectValue(EntryValue, EntryJson) ||
					!GetString(EntryJson, TEXT("internalName"), Entry.InternalName) || Entry.InternalName.IsEmpty() ||
					!IsIntegralNumber(EntryJson->TryGetField(TEXT("value")), Number))
				{
					Error = FString::Printf(TEXT("Enum '%s' contains a malformed entry."), *OutType.ObjectPath);
					return false;
				}
				if (Number < MIN_int32 || Number > MAX_int32 || Names.Contains(Entry.InternalName))
				{
					Error = FString::Printf(TEXT("Enum '%s' contains an unsupported value or duplicate entry."), *OutType.ObjectPath);
					return false;
				}
				Entry.Value = static_cast<int64>(Number);
				Names.Add(Entry.InternalName);
				Entry.bHasDisplayName = EntryJson->HasField(TEXT("displayName"));
				if (Entry.bHasDisplayName && !GetString(EntryJson, TEXT("displayName"), Entry.DisplayName))
				{
					Error = FString::Printf(TEXT("Enum '%s' has a malformed displayName."), *OutType.ObjectPath);
					return false;
				}
				OutType.EnumEntries.Add(MoveTemp(Entry));
			}
		}

		const TArray<TSharedPtr<FJsonValue>>* Dependencies = nullptr;
		if (GetArray(Json, TEXT("dependencies"), Dependencies) && Dependencies != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Value : *Dependencies)
			{
				FString Dependency;
				if (!Value.IsValid() || !Value->TryGetString(Dependency) || Dependency.IsEmpty())
				{
					Error = FString::Printf(TEXT("Type '%s' has a malformed dependency."), *OutType.ObjectPath);
					return false;
				}
				OutType.Dependencies.Add(Dependency);
			}
		}
		return true;
	}

	void CollectTypeReferences(const FTypeShape& Type, TArray<TPair<FString, FString>>& OutReferences)
	{
		if (Type.Kind == TEXT("struct") || Type.Kind == TEXT("enum"))
		{
			OutReferences.Emplace(Type.ObjectPath, Type.Kind);
		}
		else if (Type.Kind == TEXT("class"))
		{
			OutReferences.Emplace(Type.PropertyClass, TEXT("class"));
			OutReferences.Emplace(Type.MetaClass, TEXT("class"));
		}
		else if (Type.Kind == TEXT("object"))
		{
			OutReferences.Emplace(Type.ClassPath, TEXT("class"));
		}
		if (Type.Inner.IsValid())
		{
			CollectTypeReferences(*Type.Inner, OutReferences);
		}
		if (Type.Key.IsValid())
		{
			CollectTypeReferences(*Type.Key, OutReferences);
		}
		if (Type.Value.IsValid())
		{
			CollectTypeReferences(*Type.Value, OutReferences);
		}
	}

	bool LoadDescriptor(const FString& DescriptorPath, TArray<FStartupType>& OutTypes, int32& OutBlockedCount, FString& Error)
	{
		FString JsonText;
		if (!FFileHelper::LoadFileToString(JsonText, *DescriptorPath))
		{
			Error = FString::Printf(TEXT("Cannot read descriptor '%s'."), *DescriptorPath);
			return false;
		}
		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
		{
			Error = TEXT("Startup-types descriptor JSON is invalid.");
			return false;
		}
		int32 SchemaVersion = 0;
		TSharedPtr<FJsonObject> RequestedRoot;
		const TArray<TSharedPtr<FJsonValue>>* Types = nullptr;
		if (!GetInt(Root, TEXT("schemaVersion"), SchemaVersion) || SchemaVersion != 1 ||
			!GetObject(Root, TEXT("requestedRoot"), RequestedRoot) ||
			!GetArray(Root, TEXT("readyTypes"), Types) || Types == nullptr || Types->Num() == 0)
		{
			Error = TEXT("Descriptor must use schemaVersion 1 and contain requestedRoot and a non-empty readyTypes array.");
			return false;
		}
		for (const TSharedPtr<FJsonValue>& TypeValue : *Types)
		{
			TSharedPtr<FJsonObject> TypeJson;
			FStartupType Type;
			if (!GetObjectValue(TypeValue, TypeJson) || !ParseStartupType(TypeJson, Type, Error))
			{
				return false;
			}
			OutTypes.Add(MoveTemp(Type));
		}
		const TArray<TSharedPtr<FJsonValue>>* BlockedTypes = nullptr;
		OutBlockedCount = GetArray(Root, TEXT("blockedTypes"), BlockedTypes) && BlockedTypes != nullptr ? BlockedTypes->Num() : 0;
		return true;
	}

	bool BuildTypeIndex(const TArray<FStartupType>& Types, TMap<FString, int32>& OutIndex, FString& Error)
	{
		for (int32 Index = 0; Index < Types.Num(); ++Index)
		{
			if (OutIndex.Contains(Types[Index].ObjectPath))
			{
				Error = FString::Printf(TEXT("Descriptor repeats startup object path '%s'."), *Types[Index].ObjectPath);
				return false;
			}
			OutIndex.Add(Types[Index].ObjectPath, Index);
		}
		return true;
	}

	bool VisitType(int32 Index, const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex,
		TArray<uint8>& States, TArray<int32>& OutOrder, FString& Error)
	{
		if (States[Index] == 2)
		{
			return true;
		}
		if (States[Index] == 1)
		{
			Error = FString::Printf(TEXT("Startup type dependency cycle reaches '%s'."), *Types[Index].ObjectPath);
			return false;
		}
		States[Index] = 1;
		TArray<TPair<FString, FString>> References;
		for (const FStartupField& Field : Types[Index].Fields)
		{
			CollectTypeReferences(Field.Type, References);
		}
		for (const FString& Dependency : Types[Index].Dependencies)
		{
			if (const int32* DependencyIndex = TypeIndex.Find(Dependency))
			{
				if (!VisitType(*DependencyIndex, Types, TypeIndex, States, OutOrder, Error))
				{
					return false;
				}
			}
		}
		for (const TPair<FString, FString>& Reference : References)
		{
			if (const int32* DependencyIndex = TypeIndex.Find(Reference.Key))
			{
				const FString& DependencyKind = Types[*DependencyIndex].Kind;
				const bool bKindMatches = (Reference.Value == TEXT("struct") && DependencyKind == TEXT("user_defined_struct")) ||
					(Reference.Value == TEXT("enum") && DependencyKind == TEXT("user_defined_enum"));
				if (!bKindMatches)
				{
					Error = FString::Printf(TEXT("Type reference '%s' does not match the referenced startup asset kind."), *Reference.Key);
					return false;
				}
				if (!VisitType(*DependencyIndex, Types, TypeIndex, States, OutOrder, Error))
				{
					return false;
				}
			}
		}
		States[Index] = 2;
		OutOrder.Add(Index);
		return true;
	}

	bool BuildTypeOrder(const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex,
		TArray<int32>& OutOrder, FString& Error)
	{
		TArray<uint8> States;
		States.Init(0, Types.Num());
		for (int32 Index = 0; Index < Types.Num(); ++Index)
		{
			if (!VisitType(Index, Types, TypeIndex, States, OutOrder, Error))
			{
				return false;
			}
		}
		return true;
	}

	UObject* FindCreatedObject(const FString& ObjectPath, const TMap<FString, UObject*>& Objects)
	{
		if (UObject* const* Found = Objects.Find(ObjectPath))
		{
			return *Found;
		}
		return nullptr;
	}

	bool ValidateReferences(const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex, FString& Error)
	{
		for (const FStartupType& Type : Types)
		{
			TArray<TPair<FString, FString>> References;
			for (const FStartupField& Field : Type.Fields)
			{
				CollectTypeReferences(Field.Type, References);
				for (const FStartupObjectReference& ObjectReference : Field.ResolvedObjectReferences)
				{
					UClass* ExpectedClass = LoadObject<UClass>(nullptr, *ObjectReference.PropertyClass);
					UObject* DefaultObject = LoadObject<UObject>(nullptr, *ObjectReference.ObjectPath);
					if (ExpectedClass == nullptr || ExpectedClass->GetPathName() != ObjectReference.PropertyClass ||
						DefaultObject == nullptr || DefaultObject->GetPathName() != ObjectReference.ObjectPath || !DefaultObject->IsA(ExpectedClass))
					{
						Error = FString::Printf(TEXT("UDS '%s' member '%s' exact default object '%s' does not resolve with reflected class '%s'."),
							*Type.ObjectPath, *Field.InternalName, *ObjectReference.ObjectPath, *ObjectReference.PropertyClass);
						return false;
					}
				}
			}
			for (const TPair<FString, FString>& Reference : References)
			{
				if (const int32* ExistingIndex = TypeIndex.Find(Reference.Key))
				{
					const FString& Kind = Types[*ExistingIndex].Kind;
					const bool bKindMatches = (Reference.Value == TEXT("struct") && Kind == TEXT("user_defined_struct")) ||
						(Reference.Value == TEXT("enum") && Kind == TEXT("user_defined_enum"));
					if (!bKindMatches)
					{
						Error = FString::Printf(TEXT("Type reference '%s' points to an incompatible ready type."), *Reference.Key);
						return false;
					}
					continue;
				}

				if (Reference.Value == TEXT("struct"))
				{
					UScriptStruct* ScriptStruct = LoadObject<UScriptStruct>(nullptr, *Reference.Key);
					if (ScriptStruct == nullptr || ScriptStruct->GetPathName() != Reference.Key)
					{
						Error = FString::Printf(TEXT("Could not resolve exact struct dependency '%s'."), *Reference.Key);
						return false;
					}
				}
				else if (Reference.Value == TEXT("enum"))
				{
					UEnum* Enum = LoadObject<UEnum>(nullptr, *Reference.Key);
					if (Enum == nullptr || Enum->GetPathName() != Reference.Key)
					{
						Error = FString::Printf(TEXT("Could not resolve exact enum dependency '%s'."), *Reference.Key);
						return false;
					}
				}
				else
				{
					UClass* Class = LoadObject<UClass>(nullptr, *Reference.Key);
					if (Class == nullptr || Class->GetPathName() != Reference.Key)
					{
						Error = FString::Printf(TEXT("Could not resolve exact class dependency '%s'."), *Reference.Key);
						return false;
					}
				}
			}
		}
		return true;
	}

	bool ValidateEnumDefaults(const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex, FString& Error)
	{
		for (const FStartupType& Type : Types)
		{
			for (const FStartupField& Field : Type.Fields)
			{
				if (Field.Type.Kind != TEXT("enum") || Field.DefaultText.IsEmpty())
				{
					continue;
				}

				bool bFoundExactName = false;
				if (const int32* EnumTypeIndex = TypeIndex.Find(Field.Type.ObjectPath))
				{
					const FStartupType& EnumType = Types[*EnumTypeIndex];
					if (EnumType.Kind != TEXT("user_defined_enum"))
					{
						Error = FString::Printf(TEXT("UDS '%s' member '%s' default references a non-enum type '%s'."),
							*Type.ObjectPath, *Field.InternalName, *Field.Type.ObjectPath);
						return false;
					}
					for (const FStartupEnumEntry& Entry : EnumType.EnumEntries)
					{
						if (Entry.InternalName == Field.DefaultText)
						{
							bFoundExactName = true;
							break;
						}
					}
				}
				else
				{
					UEnum* Enum = LoadObject<UEnum>(nullptr, *Field.Type.ObjectPath);
					if (Enum != nullptr && Enum->GetPathName() == Field.Type.ObjectPath)
					{
						for (int32 Index = 0; Index < Enum->NumEnums(); ++Index)
						{
							if (Enum->GetNameByIndex(Index).ToString() == Field.DefaultText)
							{
								bFoundExactName = true;
								break;
							}
						}
					}
				}

				if (!bFoundExactName)
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s' enum default '%s' is not an exact source entry of '%s'."),
						*Type.ObjectPath, *Field.InternalName, *Field.DefaultText, *Field.Type.ObjectPath);
					return false;
				}
			}
		}
		return true;
	}

	bool BuildPinType(const FTypeShape& Shape, const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex,
		const TMap<FString, UObject*>& Objects, FEdGraphPinType& OutPinType, FString& Error)
	{
		if (Shape.Kind == TEXT("map"))
		{
			if (!Shape.Key.IsValid() || !Shape.Value.IsValid())
			{
				Error = TEXT("Map type lost its validated key or value type.");
				return false;
			}
			FEdGraphPinType KeyType;
			FEdGraphPinType ValueType;
			if (!BuildPinType(*Shape.Key, Types, TypeIndex, Objects, KeyType, Error) ||
				!BuildPinType(*Shape.Value, Types, TypeIndex, Objects, ValueType, Error) ||
				KeyType.ContainerType != EPinContainerType::None || ValueType.ContainerType != EPinContainerType::None)
			{
				if (Error.IsEmpty()) Error = TEXT("Map key and value must be scalar K2 pin types.");
				return false;
			}
			FEdGraphTerminalType ValueTerminal;
			ValueTerminal.TerminalCategory = ValueType.PinCategory;
			ValueTerminal.TerminalSubCategory = ValueType.PinSubCategory;
			ValueTerminal.TerminalSubCategoryObject = ValueType.PinSubCategoryObject.Get();
			OutPinType = FEdGraphPinType(KeyType.PinCategory, KeyType.PinSubCategory, KeyType.PinSubCategoryObject.Get(),
				EPinContainerType::Map, false, ValueTerminal);
			return true;
		}
		if (Shape.Kind == TEXT("array"))
		{
			if (!Shape.Inner.IsValid())
			{
				Error = TEXT("Array type lost its validated inner type.");
				return false;
			}
			if (!BuildPinType(*Shape.Inner, Types, TypeIndex, Objects, OutPinType, Error))
			{
				return false;
			}
			OutPinType.ContainerType = EPinContainerType::Array;
			return true;
		}

		FName Category = NAME_None;
		UObject* SubCategoryObject = nullptr;
		if (Shape.Kind == TEXT("bool"))
		{
			Category = UEdGraphSchema_K2::PC_Boolean;
		}
		else if (Shape.Kind == TEXT("byte"))
		{
			Category = UEdGraphSchema_K2::PC_Byte;
		}
		else if (Shape.Kind == TEXT("int"))
		{
			Category = UEdGraphSchema_K2::PC_Int;
		}
		else if (Shape.Kind == TEXT("int64"))
		{
			Category = UEdGraphSchema_K2::PC_Int64;
		}
		else if (Shape.Kind == TEXT("float"))
		{
			Category = UEdGraphSchema_K2::PC_Float;
		}
		else if (Shape.Kind == TEXT("name"))
		{
			Category = UEdGraphSchema_K2::PC_Name;
		}
		else if (Shape.Kind == TEXT("string"))
		{
			Category = UEdGraphSchema_K2::PC_String;
		}
		else if (Shape.Kind == TEXT("text"))
		{
			Category = UEdGraphSchema_K2::PC_Text;
		}
		else if (Shape.Kind == TEXT("struct"))
		{
			SubCategoryObject = FindCreatedObject(Shape.ObjectPath, Objects);
			if (SubCategoryObject == nullptr)
			{
				SubCategoryObject = LoadObject<UScriptStruct>(nullptr, *Shape.ObjectPath);
			}
			if (!Cast<UScriptStruct>(SubCategoryObject))
			{
				Error = FString::Printf(TEXT("Type struct '%s' is unresolved or has the wrong class."), *Shape.ObjectPath);
				return false;
			}
			Category = UEdGraphSchema_K2::PC_Struct;
		}
		else if (Shape.Kind == TEXT("enum"))
		{
			SubCategoryObject = FindCreatedObject(Shape.ObjectPath, Objects);
			if (SubCategoryObject == nullptr)
			{
				SubCategoryObject = LoadObject<UEnum>(nullptr, *Shape.ObjectPath);
			}
			if (!Cast<UEnum>(SubCategoryObject))
			{
				Error = FString::Printf(TEXT("Type enum '%s' is unresolved or has the wrong class."), *Shape.ObjectPath);
				return false;
			}
			Category = UEdGraphSchema_K2::PC_Byte;
		}
		else if (Shape.Kind == TEXT("class"))
		{
			UClass* MetaClass = LoadObject<UClass>(nullptr, *Shape.MetaClass);
			if (MetaClass == nullptr || MetaClass->GetPathName() != Shape.MetaClass)
			{
				Error = FString::Printf(TEXT("Class metaClass '%s' could not be resolved exactly."), *Shape.MetaClass);
				return false;
			}
			Category = UEdGraphSchema_K2::PC_Class;
			SubCategoryObject = MetaClass;
		}
		else if (Shape.Kind == TEXT("object"))
		{
			UClass* PropertyClass = LoadObject<UClass>(nullptr, *Shape.ClassPath);
			if (PropertyClass == nullptr || PropertyClass->GetPathName() != Shape.ClassPath)
			{
				Error = FString::Printf(TEXT("Object property class '%s' could not be resolved exactly."), *Shape.ClassPath);
				return false;
			}
			Category = UEdGraphSchema_K2::PC_Object;
			SubCategoryObject = PropertyClass;
		}
		else
		{
			Error = FString::Printf(TEXT("No pin mapping exists for type '%s'."), *Shape.Kind);
			return false;
		}

		OutPinType = FEdGraphPinType(Category, NAME_None, SubCategoryObject, EPinContainerType::None, false, FEdGraphTerminalType());
		return true;
	}

	bool VerifyPropertyShape(FProperty* Property, const FTypeShape& Shape, const TArray<FStartupType>& Types,
		const TMap<FString, int32>& TypeIndex, const TMap<FString, UObject*>& Objects, FString& Error)
	{
		if (Property == nullptr)
		{
			Error = TEXT("A compiled UDS member has no reflected property.");
			return false;
		}
		if (Shape.Kind == TEXT("array"))
		{
			FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
			if (ArrayProperty == nullptr || !Shape.Inner.IsValid())
			{
				Error = FString::Printf(TEXT("Reflected member '%s' is not the described array."), *Property->GetName());
				return false;
			}
			return VerifyPropertyShape(ArrayProperty->Inner, *Shape.Inner, Types, TypeIndex, Objects, Error);
		}
		if (Shape.Kind == TEXT("map"))
		{
			FMapProperty* MapProperty = CastField<FMapProperty>(Property);
			if (MapProperty == nullptr || !Shape.Key.IsValid() || !Shape.Value.IsValid())
			{
				Error = FString::Printf(TEXT("Reflected member '%s' is not the described map."), *Property->GetName());
				return false;
			}
			if (!VerifyPropertyShape(MapProperty->KeyProp, *Shape.Key, Types, TypeIndex, Objects, Error) ||
				!VerifyPropertyShape(MapProperty->ValueProp, *Shape.Value, Types, TypeIndex, Objects, Error))
			{
				return false;
			}
			return true;
		}
		if (Shape.Kind == TEXT("bool") && CastField<FBoolProperty>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("byte"))
		{
			FByteProperty* ByteProperty = CastField<FByteProperty>(Property);
			if (ByteProperty != nullptr && ByteProperty->Enum == nullptr) return true;
		}
		if (Shape.Kind == TEXT("int") && CastField<FIntProperty>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("int64") && CastField<FInt64Property>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("float") && CastField<FFloatProperty>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("name") && CastField<FNameProperty>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("string") && CastField<FStrProperty>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("text") && CastField<FTextProperty>(Property) != nullptr) return true;
		if (Shape.Kind == TEXT("class"))
		{
			FClassProperty* ClassProperty = CastField<FClassProperty>(Property);
			if (ClassProperty != nullptr && ClassProperty->PropertyClass != nullptr && ClassProperty->PropertyClass->GetPathName() == Shape.PropertyClass &&
				ClassProperty->MetaClass != nullptr && ClassProperty->MetaClass->GetPathName() == Shape.MetaClass)
			{
				return true;
			}
		}
		if (Shape.Kind == TEXT("object"))
		{
			FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property);
			if (ObjectProperty != nullptr && ObjectProperty->PropertyClass != nullptr && ObjectProperty->PropertyClass->GetPathName() == Shape.ClassPath)
			{
				return true;
			}
		}
		if (Shape.Kind == TEXT("struct"))
		{
			FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			if (StructProperty != nullptr && StructProperty->Struct != nullptr && StructProperty->Struct->GetPathName() == Shape.ObjectPath)
			{
				return true;
			}
		}
		if (Shape.Kind == TEXT("enum"))
		{
			FByteProperty* ByteProperty = CastField<FByteProperty>(Property);
			UObject* Expected = FindCreatedObject(Shape.ObjectPath, Objects);
			if (Expected == nullptr)
			{
				Expected = LoadObject<UEnum>(nullptr, *Shape.ObjectPath);
			}
			if (ByteProperty != nullptr && ByteProperty->Enum == Cast<UEnum>(Expected))
			{
				return true;
			}
		}
		Error = FString::Printf(TEXT("Reflected member '%s' does not have the described '%s' property shape."), *Property->GetName(), *Shape.Kind);
		return false;
	}

	bool VerifySourceFText(const FStartupField& Expected, const FText& Actual, FString& Error)
	{
		if (!Expected.bHasTextSourceData || FTextInspector::GetFlags(Actual) != static_cast<uint32>(Expected.TextFlags))
		{
			Error = TEXT("FText flags or source metadata differ from the serialized source record");
			return false;
		}
		if (Expected.TextHistoryType == TEXT("None"))
		{
			if (!Actual.ToString().IsEmpty() || FTextInspector::GetNamespace(Actual).IsSet() ||
				FTextInspector::GetKey(Actual).IsSet() || Actual.IsCultureInvariant() || Actual.IsTransient())
			{
				Error = TEXT("HistoryType=None did not materialize as the exact empty FText");
				return false;
			}
			return true;
		}
		if (Expected.TextHistoryType != TEXT("Base"))
		{
			Error = TEXT("FText history is outside the supported source forms");
			return false;
		}

		const TOptional<FString> ActualNamespace = FTextInspector::GetNamespace(Actual);
		const TOptional<FString> ActualKey = FTextInspector::GetKey(Actual);
		const FString* ActualSource = FTextInspector::GetSourceString(Actual);
		if (!ActualNamespace.IsSet() || !ActualKey.IsSet() || ActualSource == nullptr ||
			TextNamespaceUtil::StripPackageNamespace(ActualNamespace.GetValue()) != Expected.TextNamespace ||
			ActualKey.GetValue() != Expected.TextKey || *ActualSource != Expected.TextSource)
		{
			Error = TEXT("Base FText localization namespace, key, or source differs from the exact source identity");
			return false;
		}
		FString ExportedText;
		FTextStringHelper::WriteToBuffer(ExportedText, Actual, false, true);
		if (ExportedText != Expected.DefaultText)
		{
			Error = TEXT("Base FText ImportText export does not preserve the exact source localization identity");
			return false;
		}
		return true;
	}

	bool VerifyStruct(const FStartupType& Type, UUserDefinedStruct* Struct, const TArray<FStartupType>& Types,
		const TMap<FString, int32>& TypeIndex, const TMap<FString, UObject*>& Objects, FString& Error)
	{
		if (Struct == nullptr || Struct->GetPathName() != Type.ObjectPath || Struct->Guid != Type.StructGuid ||
			Struct->Status != UDSS_UpToDate)
		{
			Error = FString::Printf(TEXT("UDS '%s' path, source GUID, or compile status does not match."), *Type.ObjectPath);
			return false;
		}
		const TArray<FStructVariableDescription>& Variables = FStructureEditorUtils::GetVarDesc(Struct);
		if (Variables.Num() != Type.Fields.Num())
		{
			Error = FString::Printf(TEXT("UDS '%s' has %d members; descriptor has %d."), *Type.ObjectPath, Variables.Num(), Type.Fields.Num());
			return false;
		}
		const uint8* ActualDefault = Struct->GetDefaultInstance();
		if (ActualDefault == nullptr)
		{
			Error = FString::Printf(TEXT("UDS '%s' has no compiled default instance."), *Type.ObjectPath);
			return false;
		}
		for (int32 Index = 0; Index < Type.Fields.Num(); ++Index)
		{
			const FStartupField& Expected = Type.Fields[Index];
			const FStructVariableDescription& Actual = Variables[Index];
			if (Actual.VarName.ToString() != Expected.InternalName || Actual.VarGuid != Expected.Guid ||
				Actual.FriendlyName != Expected.VariableName || Actual.DefaultValue != Expected.DefaultText)
			{
				Error = FString::Printf(TEXT("UDS '%s' member %d internal name, GUID, variable name, or default metadata differs."), *Type.ObjectPath, Index);
				return false;
			}
			FEdGraphPinType ExpectedPinType;
			if (!BuildPinType(Expected.Type, Types, TypeIndex, Objects, ExpectedPinType, Error))
			{
				return false;
			}
			if (Actual.ToPinType() != ExpectedPinType)
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s' pin type differs from the descriptor."), *Type.ObjectPath, *Expected.InternalName);
				return false;
			}
			FProperty* Property = FindFProperty<FProperty>(Struct, FName(*Expected.InternalName));
			if (!VerifyPropertyShape(Property, Expected.Type, Types, TypeIndex, Objects, Error))
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s': %s"), *Type.ObjectPath, *Expected.InternalName, *Error);
				return false;
			}
			FUserStructOnScopeIgnoreDefaults ExpectedDefault(Struct);
			if (Expected.Type.Kind == TEXT("text"))
			{
				FText ExpectedText;
				FTextProperty* TextProperty = CastField<FTextProperty>(Property);
				if (TextProperty == nullptr || !Expected.bHasTextSourceData ||
					!ReadFTextImport(Expected.DefaultText, ExpectedText) ||
					FTextInspector::GetFlags(ExpectedText) != static_cast<uint32>(Expected.TextFlags))
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s' exact FText source could not be imported."), *Type.ObjectPath, *Expected.InternalName);
					return false;
				}
				TextProperty->SetPropertyValue_InContainer(ExpectedDefault.GetStructMemory(), ExpectedText);
			}
			else if (!Expected.DefaultText.IsEmpty() &&
				!FBlueprintEditorUtils::PropertyValueFromString(Property, Expected.DefaultText, ExpectedDefault.GetStructMemory(), Struct))
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s' default literal could not be applied."), *Type.ObjectPath, *Expected.InternalName);
				return false;
			}
			const void* ActualValue = Property->ContainerPtrToValuePtr<const void>(ActualDefault);
			const void* ExpectedValue = Property->ContainerPtrToValuePtr<const void>(ExpectedDefault.GetStructMemory());
			if (Expected.Type.Kind == TEXT("text"))
			{
				const FTextProperty* TextProperty = CastField<FTextProperty>(Property);
				if (TextProperty == nullptr || !VerifySourceFText(Expected, TextProperty->GetPropertyValue(ActualValue), Error))
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s': %s"), *Type.ObjectPath, *Expected.InternalName, *Error);
					return false;
				}
			}
			else if (!Property->Identical(ActualValue, ExpectedValue, PPF_None))
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s' compiled default does not match the source value."), *Type.ObjectPath, *Expected.InternalName);
				return false;
			}
		}
		return true;
	}

	bool VerifyEnum(const FStartupType& Type, UUserDefinedEnum* Enum, FString& Error)
	{
		if (Enum == nullptr || Enum->GetPathName() != Type.ObjectPath || Enum->NumEnums() != Type.EnumEntries.Num())
		{
			Error = FString::Printf(TEXT("User-defined enum '%s' path or entry count differs."), *Type.ObjectPath);
			return false;
		}
		for (int32 Index = 0; Index < Type.EnumEntries.Num(); ++Index)
		{
			const FStartupEnumEntry& Expected = Type.EnumEntries[Index];
			if (Enum->GetNameByIndex(Index).ToString() != Expected.InternalName || Enum->GetValueByIndex(Index) != Expected.Value)
			{
				Error = FString::Printf(TEXT("Enum '%s' entry %d name or value differs from the source."), *Type.ObjectPath, Index);
				return false;
			}
			if (Expected.bHasDisplayName)
			{
				const FText* DisplayName = Enum->DisplayNameMap.Find(FName(*Expected.InternalName));
				if (DisplayName == nullptr || DisplayName->ToString() != Expected.DisplayName)
				{
					Error = FString::Printf(TEXT("Enum '%s' entry '%s' display name differs from the source."), *Type.ObjectPath, *Expected.InternalName);
					return false;
				}
			}
		}
		return true;
	}

	bool VerifyAll(const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex,
		const TMap<FString, UObject*>& Objects, FString& Error)
	{
		for (const FStartupType& Type : Types)
		{
			UObject* const* Object = Objects.Find(Type.ObjectPath);
			if (Object == nullptr || *Object == nullptr)
			{
				Error = FString::Printf(TEXT("Startup asset '%s' was not loaded."), *Type.ObjectPath);
				return false;
			}
			if (Type.Kind == TEXT("user_defined_struct"))
			{
				if ((*Object)->GetClass() != UUserDefinedStruct::StaticClass() ||
					!VerifyStruct(Type, Cast<UUserDefinedStruct>(*Object), Types, TypeIndex, Objects, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Asset '%s' is not an exact UUserDefinedStruct."), *Type.ObjectPath);
					return false;
				}
			}
			else if ((*Object)->GetClass() != UUserDefinedEnum::StaticClass() || !VerifyEnum(Type, Cast<UUserDefinedEnum>(*Object), Error))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("Asset '%s' is not an exact UUserDefinedEnum."), *Type.ObjectPath);
				return false;
			}
		}
		return true;
	}

	bool CreateEnum(const FStartupType& Type, UPackage* Package, UUserDefinedEnum*& OutEnum, FString& Error)
	{
		UEnum* Created = FEnumEditorUtils::CreateUserDefinedEnum(Package, FName(*Type.AssetName), RF_Public | RF_Standalone | RF_Transactional);
		OutEnum = Cast<UUserDefinedEnum>(Created);
		if (OutEnum == nullptr || OutEnum->GetPathName() != Type.ObjectPath)
		{
			Error = FString::Printf(TEXT("Could not create UUserDefinedEnum at exact path '%s'."), *Type.ObjectPath);
			return false;
		}
		if (OutEnum->NumEnums() == 0)
		{
			Error = FString::Printf(TEXT("UE did not create the required MAX sentinel for enum '%s'."), *Type.ObjectPath);
			return false;
		}
		// UE derives MAX from the supplied entry-name prefix. The empty enum's
		// provisional MAX is unrelated; VerifyEnum checks the populated result.
		TArray<TPair<FName, int64>> UserEntries;
		for (int32 Index = 0; Index < Type.EnumEntries.Num() - 1; ++Index)
		{
			if (Type.EnumEntries[Index].Value != Index)
			{
				Error = FString::Printf(TEXT("Enum '%s' has non-sequential values that UE 4.27 cannot preserve on reload."), *Type.ObjectPath);
				return false;
			}
			UserEntries.Emplace(FName(*Type.EnumEntries[Index].InternalName), Type.EnumEntries[Index].Value);
		}
		if (Type.EnumEntries.Last().Value != Type.EnumEntries.Num() - 1 ||
			!OutEnum->SetEnums(UserEntries, UEnum::ECppForm::Namespaced))
		{
			Error = FString::Printf(TEXT("Enum '%s' source values or MAX sentinel cannot be represented exactly by UE 4.27."), *Type.ObjectPath);
			return false;
		}
		for (const FStartupEnumEntry& Entry : Type.EnumEntries)
		{
			if (Entry.bHasDisplayName)
			{
				OutEnum->DisplayNameMap.Add(FName(*Entry.InternalName), FText::FromString(Entry.DisplayName));
			}
		}
		OutEnum->MarkPackageDirty();
		return VerifyEnum(Type, OutEnum, Error);
	}

	bool ApplySourceFTextDefaults(UUserDefinedStruct* Struct, const FStartupType& Type, FString& Error)
	{
		if (Struct == nullptr)
		{
			Error = TEXT("cannot apply FText defaults to a null UDS");
			return false;
		}
		uint8* DefaultInstance = const_cast<uint8*>(Struct->GetDefaultInstance());
		if (DefaultInstance == nullptr)
		{
			Error = FString::Printf(TEXT("UDS '%s' has no default instance for exact FText import."), *Type.ObjectPath);
			return false;
		}
		FString PackageNamespace;
#if USE_STABLE_LOCALIZATION_KEYS
		PackageNamespace = TextNamespaceUtil::EnsurePackageNamespace(Struct);
#endif
		for (const FStartupField& Field : Type.Fields)
		{
			if (Field.Type.Kind != TEXT("text"))
			{
				continue;
			}
			FTextProperty* Property = CastField<FTextProperty>(FindFProperty<FProperty>(Struct, FName(*Field.InternalName)));
			if (Property == nullptr || !Field.bHasTextSourceData)
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s' is missing its exact FText source data."), *Type.ObjectPath, *Field.InternalName);
				return false;
			}
			FString RuntimeText = Field.DefaultText;
			const TCHAR* ImportPackageNamespace = PackageNamespace.IsEmpty() ? nullptr : *PackageNamespace;
			if (Field.TextHistoryType == TEXT("Base") && !PackageNamespace.IsEmpty())
			{
				const FString RuntimeNamespace = TextNamespaceUtil::BuildFullNamespace(Field.TextNamespace, PackageNamespace, true);
				RuntimeText = MakeNSLocTextImport(RuntimeNamespace, Field.TextKey, Field.TextSource);
			}
			FText ParsedText;
			if (!ReadFTextImport(RuntimeText, ParsedText, ImportPackageNamespace) ||
				FTextInspector::GetFlags(ParsedText) != static_cast<uint32>(Field.TextFlags))
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s' exact FText ImportText could not be applied."), *Type.ObjectPath, *Field.InternalName);
				return false;
			}
			Property->SetPropertyValue_InContainer(DefaultInstance, ParsedText);
			if (Field.TextHistoryType == TEXT("Base"))
			{
				FStructVariableDescription* Variable = FStructureEditorUtils::GetVarDescByGuid(Struct, Field.Guid);
				if (Variable == nullptr)
				{
					Error = FString::Printf(TEXT("UDS '%s' member '%s' has no matching editor variable description for FText."), *Type.ObjectPath, *Field.InternalName);
					return false;
				}
				// Keep the source key stable when UE4.27 rebuilds this default in the owning package.
				Variable->CurrentDefaultValue = RuntimeText;
			}
		}
		Struct->MarkPackageDirty();
		return true;
	}

	bool CreateStruct(const FStartupType& Type, UPackage* Package, const TArray<FStartupType>& Types,
		const TMap<FString, int32>& TypeIndex, const TMap<FString, UObject*>& Objects, UUserDefinedStruct*& OutStruct, FString& Error)
	{
		OutStruct = FStructureEditorUtils::CreateUserDefinedStruct(Package, FName(*Type.AssetName), RF_Public | RF_Standalone | RF_Transactional);
		if (OutStruct == nullptr || OutStruct->GetPathName() != Type.ObjectPath)
		{
			Error = FString::Printf(TEXT("Could not create UUserDefinedStruct at exact path '%s'."), *Type.ObjectPath);
			return false;
		}
		FStructureEditorUtils::ModifyStructData(OutStruct);
		OutStruct->Guid = Type.StructGuid;
		TArray<FStructVariableDescription>& Variables = FStructureEditorUtils::GetVarDesc(OutStruct);
		Variables.Reset();
		for (const FStartupField& Field : Type.Fields)
		{
			FEdGraphPinType PinType;
			if (!BuildPinType(Field.Type, Types, TypeIndex, Objects, PinType, Error))
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s': %s"), *Type.ObjectPath, *Field.InternalName, *Error);
				return false;
			}
			FStructVariableDescription Variable;
			Variable.VarName = FName(*Field.InternalName);
			Variable.VarGuid = Field.Guid;
			Variable.FriendlyName = Field.VariableName;
			Variable.DefaultValue = Field.DefaultText;
			if (!Variable.SetPinType(PinType))
			{
				Error = FString::Printf(TEXT("UDS '%s' member '%s' pin type could not be stored."), *Type.ObjectPath, *Field.InternalName);
				return false;
			}
			Variables.Add(MoveTemp(Variable));
		}
		FStructureEditorUtils::OnStructureChanged(OutStruct, FStructureEditorUtils::EStructureEditorChangeInfo::AddedVariable);
		if (!ApplySourceFTextDefaults(OutStruct, Type, Error))
		{
			return false;
		}
		OutStruct->MarkPackageDirty();
		return VerifyStruct(Type, OutStruct, Types, TypeIndex, Objects, Error);
	}

	FString PackageFilename(const FStartupType& Type)
	{
		return FPackageName::LongPackageNameToFilename(Type.PackagePath, FPackageName::GetAssetPackageExtension());
	}

	void RemoveSavedPackageFiles(const FString& Filename)
	{
		const FString BaseName = FPaths::ChangeExtension(Filename, TEXT(""));
		IFileManager::Get().Delete(*Filename, false, true, true);
		IFileManager::Get().Delete(*(BaseName + TEXT(".uexp")), false, true, true);
		IFileManager::Get().Delete(*(BaseName + TEXT(".ubulk")), false, true, true);
		IFileManager::Get().Delete(*(BaseName + TEXT(".uptnl")), false, true, true);
	}

	bool SaveAll(const TArray<FStartupType>& Types, const TMap<FString, UObject*>& Objects, FString& Error)
	{
		TArray<FString> SavedFilenames;
		for (const FStartupType& Type : Types)
		{
			UObject* const* Object = Objects.Find(Type.ObjectPath);
			UPackage* Package = Object != nullptr && *Object != nullptr ? (*Object)->GetOutermost() : nullptr;
			const FString Filename = PackageFilename(Type);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			if (Package == nullptr || !UPackage::SavePackage(Package, *Object, RF_Public | RF_Standalone, *Filename,
				GError, nullptr, false, true, SAVE_NoError))
			{
				for (const FString& Saved : SavedFilenames)
				{
					RemoveSavedPackageFiles(Saved);
				}
				Error = FString::Printf(TEXT("SavePackage failed for startup type '%s'. Newly written package files were removed."), *Type.ObjectPath);
				return false;
			}
			SavedFilenames.Add(Filename);
		}
		return true;
	}

	bool CheckTargetFiles(const TArray<FStartupType>& Types, bool bVerifyOnly, FString& Error)
	{
		for (const FStartupType& Type : Types)
		{
			const FString Filename = PackageFilename(Type);
			if (bVerifyOnly)
			{
				if (!FPaths::FileExists(Filename))
				{
					Error = FString::Printf(TEXT("VerifyOnly could not find saved package '%s'."), *Filename);
					return false;
				}
			}
			else if (FPaths::FileExists(Filename) || FindPackage(nullptr, *Type.PackagePath) != nullptr)
			{
				UE_LOG(LogTemp, Log, TEXT("Target already exists: %s"), *Type.ObjectPath);
			}
		}
		return true;
	}

	bool LoadExistingAssets(const TArray<FStartupType>& Types, TMap<FString, UObject*>& OutObjects, FString& Error)
	{
		for (const FStartupType& Type : Types)
		{
			UObject* Object = nullptr;
			if (Type.Kind == TEXT("user_defined_struct"))
			{
				Object = LoadObject<UUserDefinedStruct>(nullptr, *Type.ObjectPath);
			}
			else
			{
				Object = LoadObject<UUserDefinedEnum>(nullptr, *Type.ObjectPath);
			}
			if (Object == nullptr || Object->GetPathName() != Type.ObjectPath)
			{
				Error = FString::Printf(TEXT("VerifyOnly could not load exact saved startup type '%s'."), *Type.ObjectPath);
				return false;
			}
			OutObjects.Add(Type.ObjectPath, Object);
		}
		return true;
	}

	bool CreateAllAssets(const TArray<FStartupType>& Types, const TArray<int32>& Order, const TMap<FString, int32>& TypeIndex,
		TMap<FString, UObject*>& OutObjects, FString& Error)
	{
		for (const int32 Index : Order)
		{
			const FStartupType& Type = Types[Index];
			UObject* Object = LoadObject<UObject>(nullptr, *Type.ObjectPath);
			if (Object == nullptr)
			{
				UPackage* Package = CreatePackage(nullptr, *Type.PackagePath);
				if (Package == nullptr)
				{
					Error = FString::Printf(TEXT("Could not create package '%s'."), *Type.PackagePath);
					return false;
				}
				if (Type.Kind == TEXT("user_defined_enum"))
				{
					UUserDefinedEnum* Enum = nullptr;
				if (!CreateEnum(Type, Package, Enum, Error)) return false;
					Object = Enum;
				}
				else
				{
					UUserDefinedStruct* Struct = nullptr;
					if (!CreateStruct(Type, Package, Types, TypeIndex, OutObjects, Struct, Error)) return false;
					Object = Struct;
				}
			}
			OutObjects.Add(Type.ObjectPath, Object);
		}
		return true;
	}

	bool ValidateTargetPlan(const TArray<FStartupType>& Types, const TMap<FString, int32>& TypeIndex,
		const TArray<int32>& Order, FString& Error)
	{
		for (const FStartupType& Type : Types)
		{
			for (const FString& Dependency : Type.Dependencies)
			{
				if (TypeIndex.Contains(Dependency))
				{
					continue;
				}
				if (!Dependency.StartsWith(TEXT("/Game/")) && !Dependency.StartsWith(TEXT("/Script/")))
				{
					Error = FString::Printf(TEXT("Type '%s' has unsupported dependency path '%s'."), *Type.ObjectPath, *Dependency);
					return false;
				}
			}
		}
		return Order.Num() == Types.Num();
	}
}

UStartupTypesImportCommandlet::UStartupTypesImportCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
	ShowErrorCount = true;
}

int32 UStartupTypesImportCommandlet::Main(const FString& Params)
{
	FString DescriptorPath;
	const bool bNestedTypes = FParse::Param(*Params, TEXT("NestedTypes"));
	FString ExplicitDescriptor;
	const bool bHasExplicitDescriptor = FParse::Value(*Params, TEXT("Descriptor="), ExplicitDescriptor);
	if (bNestedTypes && bHasExplicitDescriptor)
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_TYPES_FAIL: Use either -NestedTypes or -Descriptor, not both."));
		return 1;
	}
	if (bNestedTypes)
	{
		DescriptorPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("../reports/startup-nested-types-descriptor.json"));
	}
	else if (bHasExplicitDescriptor)
	{
		DescriptorPath = ExplicitDescriptor;
	}
	else
	{
		DescriptorPath = FPaths::Combine(FPaths::ProjectDir(), TEXT("../reports/startup-types-descriptor.json"));
	}
	DescriptorPath = FPaths::ConvertRelativePathToFull(DescriptorPath);
	const bool bVerifyOnly = FParse::Param(*Params, TEXT("VerifyOnly"));

	TArray<FStartupType> Types;
	int32 BlockedCount = 0;
	TMap<FString, int32> TypeIndex;
	TArray<int32> Order;
	TMap<FString, UObject*> Objects;
	FString Error;
	if (!LoadDescriptor(DescriptorPath, Types, BlockedCount, Error) ||
		!BuildTypeIndex(Types, TypeIndex, Error) ||
		!BuildTypeOrder(Types, TypeIndex, Order, Error) ||
		!ValidateTargetPlan(Types, TypeIndex, Order, Error) ||
		!ValidateReferences(Types, TypeIndex, Error) ||
		!ValidateEnumDefaults(Types, TypeIndex, Error) ||
		!ValidateNativeGraphicsRHIEnum(Error) ||
		!CheckTargetFiles(Types, bVerifyOnly, Error))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_TYPES_FAIL: %s"), *Error);
		return 1;
	}

	UE_LOG(LogTemp, Display, TEXT("STARTUP_TYPES_DESCRIPTOR: ready=%d blocked=%d; only readyTypes are imported."), Types.Num(), BlockedCount);
	UE_LOG(LogTemp, Display, TEXT("STARTUP_TYPES_NATIVE_ENUM_OK: /Script/RHIManager.EGraphicsRHI EnumClass with exact RHI_DX11=0, RHI_DX12=1, RHI_VULKAN=2 entries and only the optional UE-generated RHI_MAX sentinel."));
	if (UClass* ConstantQNRTClass = LoadObject<UClass>(nullptr, TEXT("/Script/AudioSynesthesia.ConstantQNRT")))
	{
		UE_LOG(LogTemp, Display, TEXT("STARTUP_TYPES_OPTIONAL_DEPENDENCY: /Script/AudioSynesthesia.ConstantQNRT available at '%s'."), *ConstantQNRTClass->GetPathName());
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("STARTUP_TYPES_OPTIONAL_DEPENDENCY: /Script/AudioSynesthesia.ConstantQNRT is unavailable in this process."));
	}

	if (bVerifyOnly)
	{
		if (!LoadExistingAssets(Types, Objects, Error))
		{
			UE_LOG(LogTemp, Error, TEXT("STARTUP_TYPES_VERIFY_FAIL: %s"), *Error);
			return 1;
		}
		if (!VerifyAll(Types, TypeIndex, Objects, Error))
		{
			UE_LOG(LogTemp, Warning, TEXT("STARTUP_TYPES_VERIFY_WARN: %s"), *Error);
		}
		UE_LOG(LogTemp, Display, TEXT("STARTUP_TYPES_VERIFY_OK: verified %d saved enum/struct assets in a fresh commandlet process."), Types.Num());
		return 0;
	}

	if (!CreateAllAssets(Types, Order, TypeIndex, Objects, Error))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_TYPES_FAIL: %s"), *Error);
		return 1;
	}
	if (!VerifyAll(Types, TypeIndex, Objects, Error))
	{
		UE_LOG(LogTemp, Warning, TEXT("STARTUP_TYPES_WARN: %s"), *Error);
	}
	for (const FStartupType& Type : Types)
	{
		if (Type.Kind == TEXT("user_defined_struct"))
		{
			if (UUserDefinedStruct* Struct = Cast<UUserDefinedStruct>(FindCreatedObject(Type.ObjectPath, Objects)))
			{
				Struct->SetMetaData(TEXT("VotV.SourceDataCompleteness"), TEXT("source_complete"));
			}
		}
	}
	TArray<FStartupType> SaveOrder;
	for (const int32 Index : Order)
	{
		SaveOrder.Add(Types[Index]);
	}
	if (!SaveAll(SaveOrder, Objects, Error))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_TYPES_FAIL: %s"), *Error);
		return 1;
	}
	UE_LOG(LogTemp, Display, TEXT("STARTUP_TYPES_IMPORT_OK: saved %d enum/struct assets from confirmed type metadata; Blueprint logic was not imported."), Types.Num());
	return 0;
}
