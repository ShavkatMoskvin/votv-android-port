#include "StartupResourcesImportCommandlet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Engine/Font.h"
#include "Engine/FontFace.h"
#include "Engine/Texture2D.h"
#include "Factories/FontFileImportFactory.h"
#include "Factories/SoundFactory.h"
#include "Factories/TextureFactory.h"
#include "Fonts/CompositeFont.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/DateTime.h"
#include "Misc/Parse.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundCue.h"
#include "Sound/SoundWave.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UnrealType.h"

namespace
{
	struct FResourceExport
	{
		int32 Index = 0;
		int32 OuterIndex = 0;
		FString ObjectName;
		FString ObjectPath;
		FString ClassPath;
		TSharedPtr<FJsonObject> Record;
	};

	struct FResourceAsset
	{
		FString PackagePath;
		FString AssetName;
		FString ObjectPath;
		FString ClassPath;
		FString ImportMode;
		int32 RootExportIndex = 0;
		TSharedPtr<FJsonObject> Record;
		TArray<FResourceExport> Exports;
		TMap<int32, UObject*> ObjectsByExportIndex;
		TArray<FString> ImportIssues;
		UPackage* Package = nullptr;
		UObject* Root = nullptr;
		FString SourceCompleteness;
	};

	bool GetObjectField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, TSharedPtr<FJsonObject>& Out)
	{
		const TSharedPtr<FJsonObject>* Value = nullptr;
		if (!Object.IsValid() || !Object->TryGetObjectField(FString(Field), Value) || Value == nullptr || !Value->IsValid()) return false;
		Out = *Value;
		return true;
	}

	bool GetArrayField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, const TArray<TSharedPtr<FJsonValue>>*& Out)
	{
		return Object.IsValid() && Object->TryGetArrayField(FString(Field), Out) && Out != nullptr;
	}

	bool GetStringField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, FString& Out)
	{
		return Object.IsValid() && Object->TryGetStringField(FString(Field), Out);
	}

	bool GetIntField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, int32& Out)
	{
		return Object.IsValid() && Object->TryGetNumberField(FString(Field), Out);
	}

	bool GetStringValue(const TSharedPtr<FJsonValue>& Value, FString& Out)
	{
		return Value.IsValid() && Value->TryGetString(Out);
	}

	bool ReadNumber(const TSharedPtr<FJsonValue>& Value, double& Out)
	{
		return Value.IsValid() && Value->TryGetNumber(Out) && FMath::IsFinite(Out);
	}

	bool ReadResourceAsset(const TSharedPtr<FJsonObject>& Record, TSharedPtr<FResourceAsset>& OutAsset, FString& OutError)
	{
		TSharedPtr<FResourceAsset> Asset = MakeShared<FResourceAsset>();
		if (!GetStringField(Record, TEXT("packagePath"), Asset->PackagePath) ||
			!GetStringField(Record, TEXT("assetName"), Asset->AssetName) ||
			!GetStringField(Record, TEXT("objectPath"), Asset->ObjectPath) ||
			!GetStringField(Record, TEXT("classPath"), Asset->ClassPath) ||
			!GetStringField(Record, TEXT("assetImportMode"), Asset->ImportMode) ||
			!GetIntField(Record, TEXT("rootExportIndex"), Asset->RootExportIndex) ||
			Asset->PackagePath.IsEmpty() || !Asset->PackagePath.StartsWith(TEXT("/Game/")) ||
			Asset->ObjectPath != Asset->PackagePath + TEXT(".") + Asset->AssetName ||
			Asset->RootExportIndex < 1)
		{
			OutError = TEXT("Resource record lacks a valid exact /Game package, object, class, import mode, or root export identity.");
			return false;
		}
		Asset->Record = Record;
		TSharedPtr<FJsonObject> Completeness;
		if (GetObjectField(Record, TEXT("sourceDataCompleteness"), Completeness))
		{
			GetStringField(Completeness, TEXT("status"), Asset->SourceCompleteness);
		}
		const TArray<TSharedPtr<FJsonValue>>* ExportValues = nullptr;
		if (!GetArrayField(Record, TEXT("sourceExports"), ExportValues) || ExportValues->Num() == 0)
		{
			OutError = FString::Printf(TEXT("%s has no source export records."), *Asset->ObjectPath);
			return false;
		}
		TSet<int32> SeenIndices;
		for (const TSharedPtr<FJsonValue>& Value : *ExportValues)
		{
			const TSharedPtr<FJsonObject>* ExportRecord = nullptr;
			FResourceExport Export;
			if (!Value.IsValid() || !Value->TryGetObject(ExportRecord) || ExportRecord == nullptr || !ExportRecord->IsValid() ||
				!GetIntField(*ExportRecord, TEXT("exportIndex"), Export.Index) ||
				!GetIntField(*ExportRecord, TEXT("outerIndex"), Export.OuterIndex) ||
				!GetStringField(*ExportRecord, TEXT("objectName"), Export.ObjectName) ||
				!GetStringField(*ExportRecord, TEXT("objectPath"), Export.ObjectPath) ||
				!GetStringField(*ExportRecord, TEXT("classPath"), Export.ClassPath) ||
				Export.Index < 1 || Export.ObjectName.IsEmpty() || Export.ClassPath.IsEmpty() || SeenIndices.Contains(Export.Index))
			{
				OutError = FString::Printf(TEXT("%s has a malformed or duplicate exact source export record."), *Asset->ObjectPath);
				return false;
			}
			Export.Record = *ExportRecord;
			SeenIndices.Add(Export.Index);
			Asset->Exports.Add(MoveTemp(Export));
		}
		if (!SeenIndices.Contains(Asset->RootExportIndex))
		{
			OutError = FString::Printf(TEXT("%s root export index is absent from source exports."), *Asset->ObjectPath);
			return false;
		}
		OutAsset = MoveTemp(Asset);
		return true;
	}

	UClass* LoadExactClass(const FString& ClassPath)
	{
		UClass* Class = Cast<UClass>(StaticLoadObject(UClass::StaticClass(), nullptr, *ClassPath));
		return Class != nullptr && Class->GetPathName() == ClassPath ? Class : nullptr;
	}

	FString ResolveWorkspaceRoot(const FString& DescriptorPath)
	{
		return FPaths::GetPath(FPaths::GetPath(DescriptorPath));
	}

	bool ReadMediaBytes(const TSharedPtr<FResourceAsset>& Asset, const FString& WorkspaceRoot, TArray<uint8>& OutBytes, FString& OutExtension, FString& OutError)
	{
		TSharedPtr<FJsonObject> Media;
		FString RelativePath;
		if (!GetObjectField(Asset->Record, TEXT("mediaPayload"), Media) ||
			!GetStringField(Media, TEXT("path"), RelativePath) || RelativePath.IsEmpty())
		{
			OutError = FString::Printf(TEXT("%s import mode '%s' has no exact decoded media payload."), *Asset->ObjectPath, *Asset->ImportMode);
			return false;
		}
		const FString FullPath = FPaths::ConvertRelativePathToFull(WorkspaceRoot / RelativePath);
		if (!FFileHelper::LoadFileToArray(OutBytes, *FullPath) || OutBytes.Num() == 0)
		{
			OutError = FString::Printf(TEXT("%s exact decoded media payload is missing or empty: %s."), *Asset->ObjectPath, *FullPath);
			return false;
		}
		OutExtension = FPaths::GetExtension(FullPath, false);
		return true;
	}

	UObject* CreateRootWithFactory(const TSharedPtr<FResourceAsset>& Asset, const FString& WorkspaceRoot, FString& OutError)
	{
		if (Asset->ImportMode != TEXT("texture2d_png") && Asset->ImportMode != TEXT("soundwave_ogg") && Asset->ImportMode != TEXT("fontface_ttf"))
		{
			return nullptr;
		}
		TArray<uint8> Bytes;
		FString Extension;
		if (!ReadMediaBytes(Asset, WorkspaceRoot, Bytes, Extension, OutError)) return nullptr;
		const uint8* Buffer = Bytes.GetData();
		const uint8* BufferEnd = Buffer + Bytes.Num();
		const EObjectFlags Flags = RF_Public | RF_Standalone;
		if (Asset->ImportMode == TEXT("texture2d_png"))
		{
			if (Asset->ClassPath != TEXT("/Script/Engine.Texture2D") || Extension != TEXT("png"))
			{
				OutError = FString::Printf(TEXT("%s texture import identity/extension is inconsistent."), *Asset->ObjectPath);
				return nullptr;
			}
			UTextureFactory* Factory = NewObject<UTextureFactory>();
			Factory->bCreateMaterial = false;
			return Factory->FactoryCreateBinary(UTexture2D::StaticClass(), Asset->Package, FName(*Asset->AssetName),
				Flags, nullptr, TEXT("png"), Buffer, BufferEnd, GWarn);
		}
		if (Asset->ImportMode == TEXT("soundwave_ogg"))
		{
			if (Asset->ClassPath != TEXT("/Script/Engine.SoundWave") || Extension != TEXT("ogg"))
			{
				OutError = FString::Printf(TEXT("%s SoundWave import identity/extension is inconsistent."), *Asset->ObjectPath);
				return nullptr;
			}
			USoundFactory* Factory = NewObject<USoundFactory>();
			Factory->bAutoCreateCue = false;
			Factory->bIncludeAttenuationNode = false;
			Factory->bIncludeLoopingNode = false;
			Factory->bIncludeModulatorNode = false;
			Factory->SuppressImportDialogs();
			return Factory->FactoryCreateBinary(USoundWave::StaticClass(), Asset->Package, FName(*Asset->AssetName),
				Flags, nullptr, TEXT("ogg"), Buffer, BufferEnd, GWarn);
		}
		if (Asset->ImportMode == TEXT("fontface_ttf"))
		{
			if (Asset->ClassPath != TEXT("/Script/Engine.FontFace") || Extension != TEXT("ttf"))
			{
				OutError = FString::Printf(TEXT("%s FontFace import identity/extension is inconsistent."), *Asset->ObjectPath);
				return nullptr;
			}
			UFontFileImportFactory* Factory = NewObject<UFontFileImportFactory>();
			return Factory->FactoryCreateBinary(UFontFace::StaticClass(), Asset->Package, FName(*Asset->AssetName),
				Flags, nullptr, TEXT("ttf"), Buffer, BufferEnd, GWarn);
		}
		return nullptr;
	}

	FResourceExport* FindExport(const TSharedPtr<FResourceAsset>& Asset, int32 Index)
	{
		for (FResourceExport& Export : Asset->Exports)
		{
			if (Export.Index == Index) return &Export;
		}
		return nullptr;
	}

	UObject* CreateExportObject(const TSharedPtr<FResourceAsset>& Asset, int32 Index, TSet<int32>& Stack, FString& OutError)
	{
		if (UObject** Existing = Asset->ObjectsByExportIndex.Find(Index)) return *Existing;
		FResourceExport* Export = FindExport(Asset, Index);
		if (Export == nullptr || Stack.Contains(Index))
		{
			OutError = FString::Printf(TEXT("%s has a missing/cyclic outer chain at export index %d."), *Asset->ObjectPath, Index);
			return nullptr;
		}
		if (Index == Asset->RootExportIndex) return Asset->Root;
		Stack.Add(Index);
		UObject* Outer = Asset->Package;
		if (Export->OuterIndex > 0)
		{
			Outer = CreateExportObject(Asset, Export->OuterIndex, Stack, OutError);
		}
		Stack.Remove(Index);
		if (Outer == nullptr) return nullptr;
		UClass* Class = LoadExactClass(Export->ClassPath);
		if (Class == nullptr)
		{
			OutError = FString::Printf(TEXT("Source export class '%s' for '%s' cannot be loaded exactly."), *Export->ClassPath, *Export->ObjectPath);
			return nullptr;
		}
        UObject* Created = StaticFindObject(UObject::StaticClass(), Outer, *Export->ObjectName);
        if (Created && Created->GetClass() != Class)
        {
            OutError = FString::Printf(TEXT("Existing source subobject '%s' has a different class."), *Export->ObjectPath);
            return nullptr;
        }
        if (!Created) Created = NewObject<UObject>(Outer, Class, FName(*Export->ObjectName), RF_Public | RF_Transactional);
		if (Created == nullptr)
		{
			OutError = FString::Printf(TEXT("Failed to construct source-backed local export '%s' as '%s'."), *Export->ObjectPath, *Export->ClassPath);
			return nullptr;
		}
		Asset->ObjectsByExportIndex.Add(Index, Created);
		return Created;
	}

	bool IsReferenceKind(const TSharedPtr<FJsonValue>& Value, FString& OutKind)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		return Value.IsValid() && Value->TryGetObject(Object) && Object != nullptr && Object->IsValid() &&
			(*Object)->TryGetStringField(TEXT("kind"), OutKind);
	}

	bool ResolveReference(const TSharedPtr<FJsonValue>& Value, const TSharedPtr<FResourceAsset>& Asset,
		const TMap<FString, UObject*>& ObjectsByPath, UObject*& OutObject, FString& OutObjectPath, bool& bOutNull, FString& OutError)
	{
		OutObject = nullptr;
		OutObjectPath.Reset();
		bOutNull = false;
		FString Kind;
		if (!IsReferenceKind(Value, Kind))
		{
			OutError = TEXT("Source object property value is not a typed local/external/null reference.");
			return false;
		}
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Value->TryGetObject(Object) || Object == nullptr || !Object->IsValid()) return false;
		if (Kind == TEXT("null_reference"))
		{
			bOutNull = true;
			return true;
		}
		if (Kind == TEXT("local_export_ref"))
		{
			int32 ExportIndex = 0;
			if (!(*Object)->TryGetNumberField(TEXT("exportIndex"), ExportIndex) ||
				!Asset->ObjectsByExportIndex.Contains(ExportIndex))
			{
				OutError = FString::Printf(TEXT("%s references absent local source export %d."), *Asset->ObjectPath, ExportIndex);
				return false;
			}
			OutObject = Asset->ObjectsByExportIndex.FindRef(ExportIndex);
			OutObjectPath = OutObject->GetPathName();
			return true;
		}
		if (Kind == TEXT("external_object_ref") || Kind == TEXT("soft_object_ref"))
		{
			if (!(*Object)->TryGetStringField(TEXT("objectPath"), OutObjectPath) || OutObjectPath.IsEmpty())
			{
				OutError = TEXT("Exact external source reference has no objectPath.");
				return false;
			}
			if (UObject* const* BatchObject = ObjectsByPath.Find(OutObjectPath)) OutObject = *BatchObject;
			if (OutObject == nullptr) OutObject = StaticFindObject(UObject::StaticClass(), nullptr, *OutObjectPath);
			if (OutObject == nullptr) OutObject = LoadObject<UObject>(nullptr, *OutObjectPath);
			if (OutObject != nullptr && OutObject->GetPathName() != OutObjectPath)
			{
				OutError = FString::Printf(TEXT("Resolved source object path differs from exact identity '%s'."), *OutObjectPath);
				return false;
			}
			return true;
		}
		if (Kind == TEXT("unresolved_ref"))
		{
			OutError = FString::Printf(TEXT("%s contains an unresolved source object index."), *Asset->ObjectPath);
			return false;
		}
		OutError = FString::Printf(TEXT("%s uses an unsupported source reference kind '%s'."), *Asset->ObjectPath, *Kind);
		return false;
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
			OutError = FString::Printf(TEXT("Exact source enum '%s' does not target a reflected enum property '%s'."), *SerializedName, *Property->GetName());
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

	bool ApplyRecordValue(FProperty* Property, void* Address, const TSharedPtr<FJsonObject>& Record,
		const TSharedPtr<FResourceAsset>& Asset, const TMap<FString, UObject*>& ObjectsByPath, FString& OutError);

	bool ApplyStructFields(FStructProperty* StructProperty, void* Address, const TSharedPtr<FJsonValue>& Value,
		const TSharedPtr<FResourceAsset>& Asset, const TMap<FString, UObject*>& ObjectsByPath, FString& OutError)
	{
		const TArray<TSharedPtr<FJsonValue>>* Fields = nullptr;
		if (StructProperty == nullptr || !Value.IsValid() || !Value->TryGetArray(Fields) || Fields == nullptr)
		{
			OutError = TEXT("Exact source struct value has no typed field array.");
			return false;
		}
        if (Fields->Num() == 1)
        {
            const TSharedPtr<FJsonObject>* Leaf = nullptr;
            FString LeafType;
            if ((*Fields)[0]->TryGetObject(Leaf) && Leaf && (*Leaf)->TryGetStringField(TEXT("sourceType"), LeafType) &&
                (LeafType == TEXT("VectorPropertyData") || LeafType == TEXT("Vector2DPropertyData") ||
                 LeafType == TEXT("LinearColorPropertyData") || LeafType == TEXT("ColorPropertyData") ||
                 LeafType == TEXT("GuidPropertyData") || LeafType == TEXT("IntPointPropertyData") || LeafType == TEXT("FontDataPropertyData")))
                return ApplyRecordValue(StructProperty, Address, *Leaf, Asset, ObjectsByPath, OutError);
        }
		for (const TSharedPtr<FJsonValue>& FieldValue : *Fields)
		{
			const TSharedPtr<FJsonObject>* Field = nullptr;
			FString FieldName;
			if (!FieldValue.IsValid() || !FieldValue->TryGetObject(Field) || Field == nullptr || !Field->IsValid() ||
				!(*Field)->TryGetStringField(TEXT("name"), FieldName))
			{
				OutError = FString::Printf(TEXT("Exact source struct '%s' contains a malformed field."), *StructProperty->Struct->GetPathName());
				return false;
			}
			FProperty* FieldProperty = StructProperty->Struct->FindPropertyByName(FName(*FieldName));
			if (FieldProperty == nullptr)
			{
				OutError = FString::Printf(TEXT("Source struct field '%s.%s' is absent from the reflected struct."), *StructProperty->Struct->GetPathName(), *FieldName);
				return false;
			}
			if (!ApplyRecordValue(FieldProperty, FieldProperty->ContainerPtrToValuePtr<void>(Address), *Field, Asset, ObjectsByPath, OutError)) return false;
		}
		return true;
	}

	bool ApplyRecordValue(FProperty* Property, void* Address, const TSharedPtr<FJsonObject>& Record,
		const TSharedPtr<FResourceAsset>& Asset, const TMap<FString, UObject*>& ObjectsByPath, FString& OutError)
	{
		FString SourceType;
		if (Property == nullptr || Address == nullptr || !Record.IsValid() || !Record->TryGetStringField(TEXT("sourceType"), SourceType))
		{
			OutError = TEXT("Typed source property record cannot be applied to the reflected target.");
			return false;
		}
		TSharedPtr<FJsonValue> Value = Record->TryGetField(TEXT("value"));
		if (!Value.IsValid())
		{
			OutError = FString::Printf(TEXT("Source property '%s' has no normalized value."), *Property->GetName());
			return false;
		}
        if (SourceType == TEXT("FontDataPropertyData"))
        {
            FStructProperty* StructProperty = CastField<FStructProperty>(Property);
            const TSharedPtr<FJsonObject>* Font = nullptr;
            if (!StructProperty || StructProperty->Struct != FFontData::StaticStruct() || !Value->TryGetObject(Font) || !Font)
            { OutError = TEXT("FontData source wrapper has no exact font-data target/value."); return false; }
            UObject* FontFace = nullptr;
            FString FontFacePath, Hinting, LoadingPolicy;
            bool bNull = false;
            int32 SubFace = 0;
            if (!ResolveReference((*Font)->TryGetField(TEXT("fontFaceReference")), Asset, ObjectsByPath, FontFace, FontFacePath, bNull, OutError) ||
                !FontFace || !FontFace->IsA<UFontFace>() || !(*Font)->TryGetNumberField(TEXT("SubFaceIndex"), SubFace) || SubFace < 0 ||
                !(*Font)->TryGetStringField(TEXT("Hinting"), Hinting) || !(*Font)->TryGetStringField(TEXT("LoadingPolicy"), LoadingPolicy))
            { if (OutError.IsEmpty()) OutError = TEXT("FontData source asset/subface/hinting/loading policy is incomplete."); return false; }
            const FFontData Candidate(FontFace, SubFace);
            if (StaticEnum<EFontHinting>()->GetNameStringByValue(static_cast<int64>(Candidate.GetHinting())) != Hinting ||
                StaticEnum<EFontLoadingPolicy>()->GetNameStringByValue(static_cast<int64>(Candidate.GetLoadingPolicy())) != LoadingPolicy)
            { OutError = TEXT("Exact FontFace attributes differ from the serialized FontData; defaults were not substituted."); return false; }
            *reinterpret_cast<FFontData*>(Address) = Candidate;
            return true;
        }

		if (SourceType == TEXT("ObjectPropertyData") || SourceType == TEXT("ClassPropertyData") ||
			SourceType == TEXT("InterfacePropertyData") || SourceType == TEXT("WeakObjectPropertyData") ||
			SourceType == TEXT("LazyObjectPropertyData"))
		{
			FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
			UObject* ReferencedObject = nullptr;
			FString ObjectPath;
			bool bNull = false;
			if (ObjectProperty == nullptr || !ResolveReference(Value, Asset, ObjectsByPath, ReferencedObject, ObjectPath, bNull, OutError))
			{
				if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Source object property '%s' does not match the reflected target."), *Property->GetName());
				return false;
			}
			if (!bNull && ReferencedObject == nullptr)
			{
				OutError = FString::Printf(TEXT("Exact source object reference '%s' is unavailable."), *ObjectPath);
				return false;
			}
			if (FClassProperty* ClassProperty = CastField<FClassProperty>(Property))
			{
				UClass* ReferencedClass = Cast<UClass>(ReferencedObject);
				if (ReferencedObject != nullptr && (!ReferencedClass || (ClassProperty->MetaClass && !ReferencedClass->IsChildOf(ClassProperty->MetaClass))))
				{
					OutError = FString::Printf(TEXT("Exact source class reference '%s' fails target constraint '%s'."), *ObjectPath, *ClassProperty->MetaClass->GetPathName());
					return false;
				}
			}
			else if (ReferencedObject != nullptr && ObjectProperty->PropertyClass && !ReferencedObject->IsA(ObjectProperty->PropertyClass))
			{
				OutError = FString::Printf(TEXT("Exact source object '%s' fails target constraint '%s' for '%s'."),
					*ObjectPath, *ObjectProperty->PropertyClass->GetPathName(), *Property->GetName());
				return false;
			}
			ObjectProperty->SetObjectPropertyValue(Address, ReferencedObject);
			return true;
		}
		if (SourceType == TEXT("SoftObjectPropertyData"))
		{
			FSoftObjectProperty* SoftProperty = CastField<FSoftObjectProperty>(Property);
			FString ObjectPath;
			bool bNull = false;
			UObject* ReferencedObject = nullptr;
			if (SoftProperty == nullptr || !ResolveReference(Value, Asset, ObjectsByPath, ReferencedObject, ObjectPath, bNull, OutError))
			{
				if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Source soft object property '%s' does not match its reflected target."), *Property->GetName());
				return false;
			}
			SoftProperty->SetPropertyValue(Address, bNull ? FSoftObjectPtr() : FSoftObjectPtr(FSoftObjectPath(*ObjectPath)));
			return true;
		}
		if (SourceType == TEXT("BoolPropertyData"))
		{
			FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property);
			bool bValue = false;
			if (BoolProperty == nullptr || !Value->TryGetBool(bValue))
			{
				OutError = FString::Printf(TEXT("Source bool '%s' has malformed value or target type."), *Property->GetName());
				return false;
			}
			BoolProperty->SetPropertyValue(Address, bValue);
			return true;
		}
		if (SourceType == TEXT("IntPropertyData") || SourceType == TEXT("UInt32PropertyData") ||
			SourceType == TEXT("UInt64PropertyData") || SourceType == TEXT("FloatPropertyData"))
		{
			FNumericProperty* Numeric = CastField<FNumericProperty>(Property);
			double Number = 0.0;
			if (Numeric == nullptr || !ReadNumber(Value, Number) ||
				(SourceType != TEXT("FloatPropertyData") && Numeric->IsFloatingPoint()) ||
				(SourceType == TEXT("FloatPropertyData") && !Numeric->IsFloatingPoint()))
			{
				OutError = FString::Printf(TEXT("Source number '%s' has malformed value or incompatible reflected type."), *Property->GetName());
				return false;
			}
			if (Numeric->IsFloatingPoint()) Numeric->SetFloatingPointPropertyValue(Address, Number);
			else Numeric->SetIntPropertyValue(Address, static_cast<int64>(Number));
			return true;
		}
		if (SourceType == TEXT("BytePropertyData") && Value->Type == EJson::Number)
		{
			FByteProperty* ByteProperty = CastField<FByteProperty>(Property);
			double Number = 0.0;
			if (ByteProperty == nullptr || ByteProperty->Enum != nullptr || !ReadNumber(Value, Number) ||
				Number < 0.0 || Number > 255.0 || Number != FMath::FloorToDouble(Number))
			{
				OutError = FString::Printf(TEXT("Source byte '%s' has an invalid numeric value or incompatible target."), *Property->GetName());
				return false;
			}
			ByteProperty->SetPropertyValue(Address, static_cast<uint8>(Number));
			return true;
		}
		if (SourceType == TEXT("BytePropertyData") || SourceType == TEXT("EnumPropertyData"))
		{
			FString EnumName;
			if (!GetStringValue(Value, EnumName) || !SetEnumValue(Property, Address, EnumName, OutError)) return false;
			return true;
		}
		if (SourceType == TEXT("NamePropertyData"))
		{
			FString Name;
			FNameProperty* NameProperty = CastField<FNameProperty>(Property);
			if (NameProperty == nullptr || !GetStringValue(Value, Name))
			{
				OutError = FString::Printf(TEXT("Source FName '%s' has malformed value or incompatible target."), *Property->GetName());
				return false;
			}
			NameProperty->SetPropertyValue(Address, FName(*Name));
			return true;
		}
		if (SourceType == TEXT("StrPropertyData"))
		{
			FString String;
			FStrProperty* StringProperty = CastField<FStrProperty>(Property);
			if (StringProperty == nullptr || !GetStringValue(Value, String))
			{
				OutError = FString::Printf(TEXT("Source FString '%s' has malformed value or incompatible target."), *Property->GetName());
				return false;
			}
			StringProperty->SetPropertyValue(Address, String);
			return true;
		}
		if (SourceType == TEXT("StructPropertyData"))
		{
			return ApplyStructFields(CastField<FStructProperty>(Property), Address, Value, Asset, ObjectsByPath, OutError);
		}
		if (SourceType == TEXT("ArrayPropertyData"))
		{
			FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property);
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (ArrayProperty == nullptr || !Value->TryGetArray(Values) || Values == nullptr)
			{
				OutError = FString::Printf(TEXT("Source array '%s' has malformed value or incompatible target."), *Property->GetName());
				return false;
			}
			FScriptArrayHelper ArrayHelper(ArrayProperty, Address);
			ArrayHelper.EmptyValues();
			for (const TSharedPtr<FJsonValue>& ElementValue : *Values)
			{
				const TSharedPtr<FJsonObject>* Element = nullptr;
				if (!ElementValue.IsValid() || !ElementValue->TryGetObject(Element) || Element == nullptr || !Element->IsValid())
				{
					OutError = FString::Printf(TEXT("Source array '%s' contains an element without typed property data."), *Property->GetName());
					return false;
				}
				const int32 NewIndex = ArrayHelper.AddValue();
				if (!ApplyRecordValue(ArrayProperty->Inner, ArrayHelper.GetRawPtr(NewIndex), *Element, Asset, ObjectsByPath, OutError)) return false;
			}
			return true;
		}
		if (SourceType == TEXT("VectorPropertyData") || SourceType == TEXT("Vector2DPropertyData") ||
			SourceType == TEXT("LinearColorPropertyData") || SourceType == TEXT("ColorPropertyData") ||
			SourceType == TEXT("IntPointPropertyData"))
		{
			FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			const TSharedPtr<FJsonObject>* Components = nullptr;
			if (StructProperty == nullptr || !Value->TryGetObject(Components) || Components == nullptr || !Components->IsValid())
			{
				OutError = FString::Printf(TEXT("Exact vector/colour source '%s' has no typed component object."), *Property->GetName());
				return false;
			}
            auto ReadComponent = [&](const TCHAR* Field, double& Out) { return ReadNumber((*Components)->TryGetField(Field), Out) && FMath::IsFinite(Out); };
			if (StructProperty->Struct == TBaseStructure<FVector>::Get() && SourceType == TEXT("VectorPropertyData"))
			{
				double X=0.0,Y=0.0,Z=0.0;
				if (!ReadComponent(TEXT("X"),X) || !ReadComponent(TEXT("Y"),Y) || !ReadComponent(TEXT("Z"),Z)) return false;
				*reinterpret_cast<FVector*>(Address) = FVector(X,Y,Z);
				return true;
			}
			if (StructProperty->Struct == TBaseStructure<FVector2D>::Get() && SourceType == TEXT("Vector2DPropertyData"))
			{
				double X=0.0,Y=0.0;
				if (!ReadComponent(TEXT("X"),X) || !ReadComponent(TEXT("Y"),Y)) return false;
				*reinterpret_cast<FVector2D*>(Address) = FVector2D(X,Y);
				return true;
			}
			if (StructProperty->Struct == TBaseStructure<FLinearColor>::Get() && SourceType == TEXT("LinearColorPropertyData"))
			{
				double R=0.0,G=0.0,B=0.0,A=0.0;
				if (!ReadComponent(TEXT("R"),R) || !ReadComponent(TEXT("G"),G) || !ReadComponent(TEXT("B"),B) || !ReadComponent(TEXT("A"),A)) return false;
				*reinterpret_cast<FLinearColor*>(Address) = FLinearColor(R,G,B,A);
				return true;
			}
			if (StructProperty->Struct == TBaseStructure<FColor>::Get() && SourceType == TEXT("ColorPropertyData"))
			{
                double R=0.0,G=0.0,B=0.0,A=0.0;
				if (!ReadComponent(TEXT("R"),R) || !ReadComponent(TEXT("G"),G) || !ReadComponent(TEXT("B"),B) ||
                    !ReadComponent(TEXT("A"),A) ||
					R < 0.0 || R > 255.0 || G < 0.0 || G > 255.0 || B < 0.0 || B > 255.0 || A < 0.0 || A > 255.0)
				{
					OutError = TEXT("Exact source FColor contains invalid channel values.");
					return false;
				}
				*reinterpret_cast<FColor*>(Address) = FColor(static_cast<uint8>(R), static_cast<uint8>(G), static_cast<uint8>(B), static_cast<uint8>(A));
				return true;
			}
			if (StructProperty->Struct->GetName() == TEXT("IntPoint") && SourceType == TEXT("IntPointPropertyData"))
			{
				double X=0.0,Y=0.0;
				if (!ReadComponent(TEXT("X"),X) || !ReadComponent(TEXT("Y"),Y) ||
					X != FMath::FloorToDouble(X) || Y != FMath::FloorToDouble(Y)) return false;
				*reinterpret_cast<FIntPoint*>(Address) = FIntPoint(static_cast<int32>(X), static_cast<int32>(Y));
				return true;
			}
			OutError = FString::Printf(TEXT("Exact source vector/colour '%s' does not match reflected struct '%s'."), *SourceType, *StructProperty->Struct->GetPathName());
			return false;
		}
		if (SourceType == TEXT("GuidPropertyData"))
		{
			FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			FString GuidText;
			FGuid Guid;
			if (StructProperty == nullptr || StructProperty->Struct != TBaseStructure<FGuid>::Get() ||
				!GetStringValue(Value, GuidText) || !FGuid::Parse(GuidText, Guid))
			{
				OutError = FString::Printf(TEXT("Exact source FGuid '%s' is malformed or targets a non-Guid field."), *Property->GetName());
				return false;
			}
			*reinterpret_cast<FGuid*>(Address) = Guid;
			return true;
		}
		OutError = FString::Printf(TEXT("Unsupported source property data kind '%s' for exact target property '%s'."), *SourceType, *Property->GetName());
		return false;
	}

	void AddIssue(const TSharedPtr<FResourceAsset>& Asset, const FString& Issue)
	{
		Asset->ImportIssues.AddUnique(Issue);
	}

	void ApplySourceProperties(const TSharedPtr<FResourceAsset>& Asset, UObject* Target,
		const TArray<TSharedPtr<FJsonValue>>& Rows, const TMap<FString, UObject*>& ObjectsByPath)
	{
		for (const TSharedPtr<FJsonValue>& RowValue : Rows)
		{
			const TSharedPtr<FJsonObject>* Row = nullptr;
			FString Name;
			if (!RowValue.IsValid() || !RowValue->TryGetObject(Row) || Row == nullptr || !Row->IsValid() ||
				!(*Row)->TryGetStringField(TEXT("name"), Name))
			{
				AddIssue(Asset, TEXT("malformed_source_property_record"));
				continue;
			}
			if ((Asset->ClassPath == TEXT("/Script/Engine.Material") && Name == TEXT("CachedExpressionData")) ||
				(Asset->ClassPath == TEXT("/Script/Engine.MaterialInstanceConstant") && Name == TEXT("CachedReferencedTextures")))
			{
				AddIssue(Asset, FString::Printf(TEXT("source_property_not_reconstructed:%s"), *Name));
				continue;
			}
			FProperty* Property = Target->GetClass()->FindPropertyByName(FName(*Name));
			if (Property == nullptr)
			{
				AddIssue(Asset, FString::Printf(TEXT("target_property_missing:%s:%s"), *Target->GetClass()->GetPathName(), *Name));
				continue;
			}
			FString Error;
			if (!ApplyRecordValue(Property, Property->ContainerPtrToValuePtr<void>(Target), *Row, Asset, ObjectsByPath, Error))
			{
				AddIssue(Asset, FString::Printf(TEXT("source_property_partial:%s.%s:%s"), *Target->GetName(), *Name, *Error));
			}
		}
	}

	void SetSourceMetadata(UObject* Asset, const TCHAR* Key, const FString& Value)
	{
		if (Asset != nullptr && Asset->GetOutermost() != nullptr) Asset->GetOutermost()->GetMetaData()->SetValue(Asset, Key, *Value);
	}

	FString JsonArrayText(const TArray<FString>& Values)
	{
		TArray<TSharedPtr<FJsonValue>> JsonValues;
		for (const FString& Value : Values) JsonValues.Add(MakeShared<FJsonValueString>(Value));
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(JsonValues, Writer);
		return Out;
	}

	FString ReadMissingList(const TSharedPtr<FJsonObject>& Completeness, const TCHAR* Field)
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (!GetArrayField(Completeness, Field, Values)) return TEXT("[]");
		TArray<FString> Strings;
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			FString String;
			if (GetStringValue(Value, String)) Strings.Add(String);
		}
		return JsonArrayText(Strings);
	}

	void ApplyCompletenessMetadata(const TSharedPtr<FResourceAsset>& Asset)
	{
		TSharedPtr<FJsonObject> Completeness;
		GetObjectField(Asset->Record, TEXT("sourceDataCompleteness"), Completeness);
		FString Status = Asset->SourceCompleteness;
		if (Status.IsEmpty()) Status = TEXT("partial");
		if (Status != TEXT("source_properties_complete") || Asset->ImportIssues.Num() > 0) Status = TEXT("partial");
		SetSourceMetadata(Asset->Root, TEXT("VotV.SourcePackagePath"), Asset->PackagePath);
		SetSourceMetadata(Asset->Root, TEXT("VotV.SourceObjectPath"), Asset->ObjectPath);
		SetSourceMetadata(Asset->Root, TEXT("VotV.SourceClassPath"), Asset->ClassPath);
		SetSourceMetadata(Asset->Root, TEXT("VotV.SourceDataStatus"), Status);
		SetSourceMetadata(Asset->Root, TEXT("VotV.MissingPayload"), ReadMissingList(Completeness, TEXT("missingPayload")));
		SetSourceMetadata(Asset->Root, TEXT("VotV.MissingEditorGraph"), ReadMissingList(Completeness, TEXT("missingEditorGraph")));
		SetSourceMetadata(Asset->Root, TEXT("VotV.ImportIssues"), JsonArrayText(Asset->ImportIssues));
		TSharedPtr<FJsonObject> Identity;
		if (GetObjectField(Asset->Record, TEXT("sourceIdentity"), Identity))
		{
			FString PakMember;
			if (GetStringField(Identity, TEXT("pakMember"), PakMember)) SetSourceMetadata(Asset->Root, TEXT("VotV.SourcePakMember"), PakMember);
		}
	}

	bool SaveResourceAsset(const TSharedPtr<FResourceAsset>& Asset, FString& OutError)
	{
		if (Asset->Package == nullptr || Asset->Root == nullptr)
		{
			OutError = FString::Printf(TEXT("Cannot save incomplete resource package '%s'."), *Asset->PackagePath);
			return false;
		}
		const FString Filename = FPackageName::LongPackageNameToFilename(Asset->PackagePath, FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
		Asset->Package->MarkPackageDirty();
		if (!UPackage::SavePackage(Asset->Package, Asset->Root, RF_Public | RF_Standalone, *Filename, GError, nullptr, false, true, SAVE_NoError))
		{
			OutError = FString::Printf(TEXT("SavePackage failed for exact resource '%s' at '%s'."), *Asset->ObjectPath, *Filename);
			return false;
		}
		return true;
	}

    bool WriteImportReport(const FString& WorkspaceRoot, const FString& DescriptorPath, const TArray<TSharedPtr<FResourceAsset>>& Assets, FString& OutError)
	{
		TSharedPtr<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("format"), TEXT("VotV.RemainingTypeResourcesImportReport.v1"));
        Root->SetStringField(TEXT("sourceDescriptor"), DescriptorPath);
		TArray<TSharedPtr<FJsonValue>> Rows;
		int32 PartialCount = 0;
		for (const TSharedPtr<FResourceAsset>& Asset : Assets)
		{
			FString Status = Asset->SourceCompleteness;
			if (Status.IsEmpty()) Status = TEXT("partial");
			if (Status != TEXT("source_properties_complete") || Asset->ImportIssues.Num() > 0) { Status = TEXT("partial"); ++PartialCount; }
			TSharedPtr<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("objectPath"), Asset->ObjectPath);
			Row->SetStringField(TEXT("classPath"), Asset->ClassPath);
			Row->SetStringField(TEXT("status"), Status);
			Row->SetArrayField(TEXT("importIssues"), [&]() { TArray<TSharedPtr<FJsonValue>> Values; for (const FString& S : Asset->ImportIssues) Values.Add(MakeShared<FJsonValueString>(S)); return Values; }());
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Root->SetNumberField(TEXT("assetCount"), Assets.Num());
		Root->SetNumberField(TEXT("partialAssetCount"), PartialCount);
		Root->SetArrayField(TEXT("assets"), Rows);
		FString Json;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Json);
		if (!FJsonSerializer::Serialize(Root.ToSharedRef(), Writer))
		{
			OutError = TEXT("Could not serialize resource import report.");
			return false;
		}
		const FString OutputPath = WorkspaceRoot / TEXT("reports/remaining-type-resources-import-results.json");
		if (!FFileHelper::SaveStringToFile(Json, *OutputPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			OutError = FString::Printf(TEXT("Could not write resource import report '%s'."), *OutputPath);
			return false;
		}
		return true;
	}

	bool VerifyAssets(const TArray<TSharedPtr<FResourceAsset>>& Assets, TArray<FString>& OutErrors)
	{
		int32 Partial = 0;
		for (const TSharedPtr<FResourceAsset>& Asset : Assets)
		{
			UObject* Object = LoadObject<UObject>(nullptr, *Asset->ObjectPath);
			if (Object == nullptr || Object->GetPathName() != Asset->ObjectPath || Object->GetClass()->GetPathName() != Asset->ClassPath)
			{
				OutErrors.Add(FString::Printf(TEXT("Exact resource identity/class missing: %s (%s)."), *Asset->ObjectPath, *Asset->ClassPath));
				continue;
			}
			UMetaData* Metadata = Object->GetOutermost()->GetMetaData();
			const FString& SourcePackage = Metadata->GetValue(Object, TEXT("VotV.SourcePackagePath"));
			const FString& SourceObject = Metadata->GetValue(Object, TEXT("VotV.SourceObjectPath"));
			const FString& SourceClass = Metadata->GetValue(Object, TEXT("VotV.SourceClassPath"));
			if (SourcePackage != Asset->PackagePath || SourceObject != Asset->ObjectPath || SourceClass != Asset->ClassPath)
			{
				OutErrors.Add(FString::Printf(TEXT("Resource '%s' has mismatched source identity metadata."), *Asset->ObjectPath));
				continue;
			}
			TSharedPtr<FJsonObject> Identity;
			FString ExpectedPakMember;
			if (!GetObjectField(Asset->Record, TEXT("sourceIdentity"), Identity) ||
				!GetStringField(Identity, TEXT("pakMember"), ExpectedPakMember) ||
				Metadata->GetValue(Object, TEXT("VotV.SourcePakMember")) != ExpectedPakMember)
			{
				OutErrors.Add(FString::Printf(TEXT("Resource '%s' does not carry its exact indexed PAK member marker."), *Asset->ObjectPath));
				continue;
			}
			const FString& Status = Metadata->GetValue(Object, TEXT("VotV.SourceDataStatus"));
			if (Status.IsEmpty())
			{
				OutErrors.Add(FString::Printf(TEXT("Resource '%s' has no explicit source completeness marker."), *Asset->ObjectPath));
			}
			else if (Status == TEXT("partial"))
			{
				++Partial;
			}
		}
		UE_LOG(LogTemp, Display, TEXT("Resource VerifyOnly: exact=%d partial=%d errors=%d"), Assets.Num() - OutErrors.Num(), Partial, OutErrors.Num());
		return OutErrors.Num() == 0;
	}
}

UStartupResourcesImportCommandlet::UStartupResourcesImportCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

int32 UStartupResourcesImportCommandlet::Main(const FString& Params)
{
	FString DescriptorPath;
	if (!FParse::Value(*Params, TEXT("Descriptor="), DescriptorPath) || DescriptorPath.IsEmpty())
	{
		UE_LOG(LogTemp, Error, TEXT("StartupResourcesImport requires -Descriptor=<exact resource descriptor path>."));
		return 2;
	}
	DescriptorPath = FPaths::ConvertRelativePathToFull(DescriptorPath);
	FString DescriptorText;
	if (!FFileHelper::LoadFileToString(DescriptorText, *DescriptorPath))
	{
		UE_LOG(LogTemp, Error, TEXT("Could not read resource descriptor '%s'."), *DescriptorPath);
		return 2;
	}
	TSharedPtr<FJsonObject> Descriptor;
	TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(DescriptorText);
	if (!FJsonSerializer::Deserialize(Reader, Descriptor) || !Descriptor.IsValid())
	{
		UE_LOG(LogTemp, Error, TEXT("Resource descriptor is not valid JSON: %s"), *DescriptorPath);
		return 2;
	}
	FString Format;
	const TArray<TSharedPtr<FJsonValue>>* AssetValues = nullptr;
	if (!GetStringField(Descriptor, TEXT("format"), Format) || Format != TEXT("VotV.RemainingTypeResourcesDescriptor.v1") ||
		!GetArrayField(Descriptor, TEXT("assets"), AssetValues) || AssetValues->Num() == 0)
	{
		UE_LOG(LogTemp, Error, TEXT("Resource descriptor identity or asset array is invalid."));
		return 2;
	}
	TArray<TSharedPtr<FResourceAsset>> Assets;
    int32 BatchFailures = 0;
	TSet<FString> SeenPaths;
	for (const TSharedPtr<FJsonValue>& Value : *AssetValues)
	{
		const TSharedPtr<FJsonObject>* Record = nullptr;
		TSharedPtr<FResourceAsset> Asset;
		FString Error;
		if (!Value.IsValid() || !Value->TryGetObject(Record) || Record == nullptr || !Record->IsValid() ||
			!ReadResourceAsset(*Record, Asset, Error))
		{
			UE_LOG(LogTemp, Error, TEXT("Invalid resource descriptor row: %s"), *Error);
            ++BatchFailures;
            continue;
		}
		if (SeenPaths.Contains(Asset->ObjectPath))
		{
			UE_LOG(LogTemp, Error, TEXT("Duplicate exact resource path '%s'."), *Asset->ObjectPath);
            ++BatchFailures;
            continue;
		}
		SeenPaths.Add(Asset->ObjectPath);
		Assets.Add(Asset);
	}
    const FString WorkspaceRoot = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("..")));
	if (FParse::Param(*Params, TEXT("VerifyOnly")))
	{
		TArray<FString> Errors;
		return VerifyAssets(Assets, Errors) ? 0 : 1;
	}

    const bool bUpdateExisting = FParse::Param(*Params, TEXT("UpdateExisting"));
    const FString BackupRoot = FPaths::ProjectSavedDir() / TEXT("AssetImportBackups/Resources") / FDateTime::UtcNow().ToString(TEXT("%Y%m%d-%H%M%S"));
    TMap<FString, UObject*> ObjectsByPath;
	for (const TSharedPtr<FResourceAsset>& Asset : Assets)
	{
		if (!FPackageName::IsValidLongPackageName(Asset->PackagePath))
		{
			UE_LOG(LogTemp, Error, TEXT("Invalid exact package path '%s'."), *Asset->PackagePath);
            AddIssue(Asset, TEXT("invalid_package_path")); ++BatchFailures; continue;
		}
		const FString TargetFilename = FPackageName::LongPackageNameToFilename(Asset->PackagePath, FPackageName::GetAssetPackageExtension());
		if (FPaths::FileExists(TargetFilename))
		{
            if (bUpdateExisting)
            {
                UObject* Existing = LoadObject<UObject>(nullptr, *Asset->ObjectPath);
                if (!Existing || Existing->GetClass()->GetPathName() != Asset->ClassPath ||
                    Existing->GetOutermost()->GetMetaData()->GetValue(Existing, TEXT("VotV.SourceObjectPath")) != Asset->ObjectPath)
                { AddIssue(Asset, TEXT("existing_resource_source_identity_mismatch")); ++BatchFailures; continue; }
                const FString BackupFile = BackupRoot / (Asset->PackagePath.Mid(6) + TEXT(".uasset"));
                IFileManager::Get().MakeDirectory(*FPaths::GetPath(BackupFile), true);
                if (IFileManager::Get().Copy(*BackupFile, *TargetFilename, false) != COPY_OK)
                { AddIssue(Asset, TEXT("existing_resource_backup_failed")); ++BatchFailures; continue; }
                Asset->Root = Existing;
                Asset->Package = Existing->GetOutermost();
                Asset->ObjectsByExportIndex.Add(Asset->RootExportIndex, Existing);
                ObjectsByPath.Add(Asset->ObjectPath, Existing);
                continue;
            }
			UE_LOG(LogTemp, Error, TEXT("Target package already exists on disk; refusing to overwrite '%s'."), *TargetFilename);
            AddIssue(Asset, TEXT("target_already_exists_not_overwritten")); ++BatchFailures; continue;
		}
		if (UObject* Existing = StaticFindObject(UObject::StaticClass(), nullptr, *Asset->ObjectPath))
		{
			UE_LOG(LogTemp, Error, TEXT("Target path already exists; refusing to overwrite '%s' (class %s)."),
				*Asset->ObjectPath, *Existing->GetClass()->GetPathName());
            AddIssue(Asset, TEXT("target_object_already_exists_not_overwritten")); ++BatchFailures; continue;
		}
		Asset->Package = CreatePackage(*Asset->PackagePath);
		if (Asset->Package == nullptr)
		{
			UE_LOG(LogTemp, Error, TEXT("Could not create exact target package '%s'."), *Asset->PackagePath);
            AddIssue(Asset, TEXT("package_creation_failed")); ++BatchFailures; continue;
		}
		Asset->Package->FullyLoad();
		UClass* RootClass = LoadExactClass(Asset->ClassPath);
		if (RootClass == nullptr)
		{
			UE_LOG(LogTemp, Error, TEXT("Could not load exact source root class '%s'."), *Asset->ClassPath);
            AddIssue(Asset, TEXT("source_class_unavailable")); ++BatchFailures; continue;
		}
		FString Error;
		const bool bUsesBinaryFactory = Asset->ImportMode == TEXT("texture2d_png") ||
			Asset->ImportMode == TEXT("soundwave_ogg") || Asset->ImportMode == TEXT("fontface_ttf");
		Asset->Root = CreateRootWithFactory(Asset, WorkspaceRoot, Error);
		if (Asset->Root == nullptr && !bUsesBinaryFactory && Error.IsEmpty())
		{
			Asset->Root = NewObject<UObject>(Asset->Package, RootClass, FName(*Asset->AssetName), RF_Public | RF_Standalone);
		}
		if (Asset->Root == nullptr || Asset->Root->GetPathName() != Asset->ObjectPath || Asset->Root->GetClass() != RootClass)
		{
			UE_LOG(LogTemp, Error, TEXT("Could not create exact root UObject '%s' as '%s': %s"), *Asset->ObjectPath, *Asset->ClassPath, *Error);
            AddIssue(Asset, TEXT("source_root_creation_failed:") + Error); ++BatchFailures; continue;
		}
		Asset->ObjectsByExportIndex.Add(Asset->RootExportIndex, Asset->Root);
		ObjectsByPath.Add(Asset->ObjectPath, Asset->Root);
	}

	for (const TSharedPtr<FResourceAsset>& Asset : Assets)
	{
        if (!Asset->Root) continue;
		for (const FResourceExport& Export : Asset->Exports)
		{
			if (Export.Index == Asset->RootExportIndex) continue;
			TSet<int32> Stack;
			FString Error;
			UObject* Object = CreateExportObject(Asset, Export.Index, Stack, Error);
			if (Object == nullptr)
			{
				UE_LOG(LogTemp, Error, TEXT("Could not create exact source subobject '%s': %s"), *Export.ObjectPath, *Error);
                AddIssue(Asset, TEXT("source_subobject_creation_failed:") + Export.ObjectPath + TEXT(":") + Error);
                ++BatchFailures;
                continue;
			}
		}
		for (const TPair<int32, UObject*>& Pair : Asset->ObjectsByExportIndex)
		{
			if (FResourceExport* Export = FindExport(Asset, Pair.Key))
			{
				ObjectsByPath.Add(Export->ObjectPath, Pair.Value);
			}
		}
	}

	for (const TSharedPtr<FResourceAsset>& Asset : Assets)
	{
        if (!Asset->Root) continue;
		for (const FResourceExport& Export : Asset->Exports)
		{
			UObject* Target = Asset->ObjectsByExportIndex.FindRef(Export.Index);
			const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
			if (Target == nullptr || !GetArrayField(Export.Record, TEXT("sourceProperties"), Properties) || Properties == nullptr)
			{
				AddIssue(Asset, FString::Printf(TEXT("source_export_data_missing:%d"), Export.Index));
				continue;
			}
			ApplySourceProperties(Asset, Target, *Properties, ObjectsByPath);
		}
		ApplyCompletenessMetadata(Asset);
		FAssetRegistryModule::AssetCreated(Asset->Root);
	}

	for (const TSharedPtr<FResourceAsset>& Asset : Assets)
	{
        if (!Asset->Root) continue;
		FString Error;
		if (!SaveResourceAsset(Asset, Error))
		{
			UE_LOG(LogTemp, Error, TEXT("%s"), *Error);
            AddIssue(Asset, TEXT("save_failed:") + Error); ++BatchFailures;
		}
	}
	FString ReportError;
    if (!WriteImportReport(WorkspaceRoot, DescriptorPath, Assets, ReportError))
	{
		UE_LOG(LogTemp, Error, TEXT("%s"), *ReportError);
		return 4;
	}
	TArray<FString> VerifyErrors;
	if (!VerifyAssets(Assets, VerifyErrors))
	{
		for (const FString& Error : VerifyErrors) UE_LOG(LogTemp, Error, TEXT("%s"), *Error);
        BatchFailures += VerifyErrors.Num();
	}
    for (const TSharedPtr<FResourceAsset>& Asset : Assets) if (Asset->ImportIssues.Num()) ++BatchFailures;
    if (BatchFailures > 0)
    {
        UE_LOG(LogTemp, Warning, TEXT("STARTUP_RESOURCES_COLLECTED_ERRORS assets=%d failures=%d; partial assets retain their source-data status."), Assets.Num(), BatchFailures);
        return 1;
    }
	UE_LOG(LogTemp, Display, TEXT("STARTUP_RESOURCES_IMPORT_OK assets=%d partial=%d"), Assets.Num(), [&]() { int32 Count=0; for (const TSharedPtr<FResourceAsset>& Asset:Assets) if (Asset->SourceCompleteness != TEXT("source_properties_complete") || Asset->ImportIssues.Num()>0) ++Count; return Count; }());
	return 0;
}
