#include "StartupBlueprintsImportCommandlet.h"
#include "BatchImportDiagnostics.h"
#include "BlueprintCompilationManager.h"
#include "Kismet2/CompilerResultsLog.h"
#include "HAL/PlatformMemory.h"
#include "ScopedKismetBytecode.h"
#include "WidgetBlueprint.h"
#include "Blueprint/WidgetTree.h"
#include "Components/Widget.h"
#include "SourceBlueprintGraphImport.h"


#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/DynamicBlueprintBinding.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Engine/UserDefinedEnum.h"
#include "Engine/UserDefinedStruct.h"
#include "GameFramework/Actor.h"
#include "Components/ActorComponent.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/OutputDeviceRedirector.h"
#include <cstdio>
#include "K2Node_BreakStruct.h"
#include "K2Node_CallFunction.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_GetArrayItem.h"
#include "K2Node_Self.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "KismetBatchGraphEmitter.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "WidgetBlueprintFactory.h"
#include "PreLoadMapImport.h"
#include "PreLoadDependencyImport.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Misc/FileHelper.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/MetaData.h"
#include "UObject/StrongObjectPtr.h"
#include "Engine/MemberReference.h"
#include "UObject/Package.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "Engine/Level.h"
#include "Engine/LevelScriptBlueprint.h"
#include "Engine/World.h"

namespace
{
	// One commandlet session restores core and dependency graphs in separate
	// groups; exact source call signatures must remain visible across groups.
	TMap<FString, TSharedPtr<FJsonObject>> SessionSourceFunctionDescriptors;
    // The dedicated commandlet restores core/dependency signatures together.
    // Emit core bodies before large optional graphs consume the commit reserve.
    FSourceBlueprintGraphBatchBoundary SessionBeforeDependencyBodies;

    bool HasSourceSkeletonPrerequisiteErrors(const FString& ClassPath)
    {
        // Missing source objects can leave SCS nodes without templates, which
        // the skeleton compiler cannot safely traverse. Data/resource/body
        // errors, in contrast, must not hide valid reflected declarations.
        // Invalid declaration graphs are removed before this phase; final
        // compile/save gates still retain every collected failure.
        return VotVImportDiagnostics::HasErrorsAtStage(ClassPath, TEXT("skeleton"));
    }

	struct FTypeShape
	{
		FString Kind;
		FString ObjectPath;
		FString PropertyClass;
		FString MetaClass;
		FString SourceType;
		FString SignatureFunction;
		TSharedPtr<FTypeShape> Inner;
		TSharedPtr<FTypeShape> Key;
		TSharedPtr<FTypeShape> Value;
	};

	struct FStartupProperty
	{
		FString Name;
		FTypeShape Type;
		FString SourceType;
		FString FlagsText;
		EPropertyFlags Flags = CPF_None;
		bool bHasDefault = false;
		FString DefaultText;
		TSharedPtr<FJsonObject> Json;
	};

	struct FStartupFunction
	{
		FString Name;
		FString FunctionKind;
		FString FlagsText;
		EFunctionFlags Flags = FUNC_None;
		FString ObjectPath;
		TArray<TSharedPtr<FJsonObject>> Params;
		TArray<TSharedPtr<FJsonObject>> Locals;
		TSharedPtr<FJsonObject> Json;
		TSharedPtr<FJsonObject> Ast;
		TArray<TSharedPtr<FJsonValue>> Statements;
	};

	struct FStartupBlueprint
	{
		FString AssetName;
		FString AssetKind = TEXT("Blueprint");
		FString PackagePath;
		FString BlueprintAssetPath;
		FString ObjectPath;
		FString ClassPath;
		FString SuperPath;
		FString ClassFlagsText;
		FString GraphCompleteness;
		int32 OriginalPropertyCount = 0;
		int32 CompilerGeneratedPropertyCount = 0;
		int32 EditablePropertyCount = 0;
		int32 SourceIncludedPropertyCount = 0;
		int32 OriginalFunctionCount = 0;
		TArray<FStartupProperty> Properties;
		TArray<FString> CompilerGeneratedPropertyNames;
		TArray<FStartupFunction> Functions;
		TSharedPtr<FJsonObject> Json;
		TSharedPtr<FJsonObject> CdoDefaults;
		TSharedPtr<FJsonObject> EventGraph;
		TSharedPtr<FJsonObject> References;
	};

	struct FGraphContext
	{
		UBlueprint* Blueprint = nullptr;
		UEdGraph* Graph = nullptr;
		UK2Node_FunctionEntry* Entry = nullptr;
		UK2Node_FunctionResult* Result = nullptr;
		TMap<FString, UEdGraphPin*> Parameters;
		TMap<FString, UEdGraphPin*> Aliases;
		TMap<FString, UK2Node_DynamicCast*> CastNodes;
		UEdGraphPin* LastExec = nullptr;
		int32 NodeIndex = 0;
	};

	bool GetString(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, FString& Out)
	{
		return Object.IsValid() && Object->TryGetStringField(FString(Key), Out);
	}

	bool GetObject(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, TSharedPtr<FJsonObject>& Out)
	{
		const TSharedPtr<FJsonObject>* Value = nullptr;
		if (!Object.IsValid() || !Object->TryGetObjectField(FString(Key), Value) || Value == nullptr || !Value->IsValid())
		{
			return false;
		}
		Out = *Value;
		return true;
	}

	bool GetObjectValue(const TSharedPtr<FJsonValue>& Value, TSharedPtr<FJsonObject>& Out)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Value.IsValid() || !Value->TryGetObject(Object) || Object == nullptr || !Object->IsValid())
		{
			return false;
		}
		Out = *Object;
		return true;
	}

	bool GetArray(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, const TArray<TSharedPtr<FJsonValue>>*& Out)
	{
		return Object.IsValid() && Object->TryGetArrayField(FString(Key), Out) && Out != nullptr;
	}

	bool GetInt(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, int32& Out)
	{
		return Object.IsValid() && Object->TryGetNumberField(FString(Key), Out);
	}

	bool GetBool(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, bool& Out)
	{
		return Object.IsValid() && Object->TryGetBoolField(FString(Key), Out);
	}

	bool ParseShape(const TSharedPtr<FJsonObject>& Json, FTypeShape& Out, FString& Error)
	{
		if (!GetString(Json, TEXT("kind"), Out.Kind))
		{
			Error = TEXT("A property type is missing its kind.");
			return false;
		}
		// Source support descriptors preserve the reflected property class at every
		// nested array/map node. Keep it so soft object pins and exact validation do
		// not silently collapse to ordinary UObject pins.
		Json->TryGetStringField(TEXT("sourceType"), Out.SourceType);
		if (Out.Kind == TEXT("bool") || Out.Kind == TEXT("byte") || Out.Kind == TEXT("int") || Out.Kind == TEXT("int64") ||
			Out.Kind == TEXT("float") || Out.Kind == TEXT("name") || Out.Kind == TEXT("string") || Out.Kind == TEXT("text"))
		{
			return true;
		}
		if (Out.Kind == TEXT("object") || Out.Kind == TEXT("struct") || Out.Kind == TEXT("enum") || Out.Kind == TEXT("interface"))
		{
			const TCHAR* PathKey = Out.Kind == TEXT("object") ? TEXT("classPath") :
				Out.Kind == TEXT("interface") ? TEXT("interfacePath") : TEXT("objectPath");
			if (!GetString(Json, PathKey, Out.ObjectPath) || Out.ObjectPath.IsEmpty())
			{
				Error = FString::Printf(TEXT("Type '%s' is missing its exact object path."), *Out.Kind);
				return false;
			}
			if (Out.Kind == TEXT("enum"))
			{
				FString UnderlyingType;
				if (!GetString(Json, TEXT("underlyingType"), UnderlyingType) || UnderlyingType != TEXT("byte"))
				{
					Error = TEXT("Only the explicitly described byte-backed enum property type is supported.");
					return false;
				}
			}
			return true;
		}
		if (Out.Kind == TEXT("delegate"))
		{
			if (!GetString(Json, TEXT("signatureFunction"), Out.SignatureFunction) || Out.SignatureFunction.IsEmpty())
			{
				Error = TEXT("A delegate type is missing its exact signature function path.");
				return false;
			}
			return true;
		}
		if (Out.Kind == TEXT("class"))
		{
			if (!GetString(Json, TEXT("propertyClass"), Out.PropertyClass) ||
				!GetString(Json, TEXT("metaClass"), Out.MetaClass))
			{
				Error = TEXT("A class property is missing its propertyClass or metaClass.");
				return false;
			}
			if (Out.PropertyClass != TEXT("/Script/CoreUObject.Class"))
			{
				Error = FString::Printf(TEXT("Unsupported class property type '%s'."), *Out.PropertyClass);
				return false;
			}
			return true;
		}
		if (Out.Kind == TEXT("array"))
		{
			TSharedPtr<FJsonObject> Inner;
			Out.Inner = MakeShared<FTypeShape>();
			if (!GetObject(Json, TEXT("inner"), Inner) || !ParseShape(Inner, *Out.Inner, Error) ||
				Out.Inner->Kind == TEXT("array") || Out.Inner->Kind == TEXT("map"))
			{
				if (Error.IsEmpty()) Error = TEXT("Only single-level arrays are supported.");
				return false;
			}
			return true;
		}
		if (Out.Kind == TEXT("map"))
		{
			TSharedPtr<FJsonObject> Key;
			TSharedPtr<FJsonObject> Value;
			Out.Key = MakeShared<FTypeShape>();
			Out.Value = MakeShared<FTypeShape>();
			if (!GetObject(Json, TEXT("key"), Key) || !GetObject(Json, TEXT("value"), Value) ||
				!ParseShape(Key, *Out.Key, Error) || !ParseShape(Value, *Out.Value, Error) ||
				Out.Key->Kind == TEXT("array") || Out.Key->Kind == TEXT("map") ||
				Out.Value->Kind == TEXT("array") || Out.Value->Kind == TEXT("map"))
			{
				if (Error.IsEmpty()) Error = TEXT("Only maps with scalar key and value types are supported.");
				return false;
			}
			return true;
		}
		Error = FString::Printf(TEXT("Unsupported or unconfirmed property type kind '%s'."), *Out.Kind);
		return false;
	}

	bool ParseTypedRowShape(const TSharedPtr<FJsonObject>& Row, FTypeShape& Out, FString& Error)
	{
		TSharedPtr<FJsonObject> TypeJson;
		if (!GetObject(Row, TEXT("type"), TypeJson) || !ParseShape(TypeJson, Out, Error))
		{
			if (Error.IsEmpty()) Error = TEXT("A typed declaration row is missing its exact type object.");
			return false;
		}
		GetString(Row, TEXT("sourceType"), Out.SourceType);
		if (Out.Kind == TEXT("delegate") && Out.SourceType.IsEmpty())
		{
			Error = TEXT("A delegate declaration is missing its exact source property kind.");
			return false;
		}
		return true;
	}

	bool IsMulticastDelegateSourceType(const FString& SourceType)
	{
		return SourceType == TEXT("MulticastDelegateProperty") ||
			SourceType == TEXT("MulticastInlineDelegateProperty") ||
			SourceType == TEXT("MulticastSparseDelegateProperty");
	}

	bool IsSupportedDelegateSourceType(const FString& SourceType)
	{
		return SourceType == TEXT("DelegateProperty") || IsMulticastDelegateSourceType(SourceType);
	}

	bool ParsePropertyFlags(const FString& Text, EPropertyFlags& Out, FString& Error)
	{
		Out = CPF_None;
		TArray<FString> Tokens;
		Text.ParseIntoArray(Tokens, TEXT(","), true);
		for (FString Token : Tokens)
		{
			Token.TrimStartAndEndInline();
			if (Token == TEXT("CPF_None")) continue;
			if (Token == TEXT("CPF_Edit")) Out |= CPF_Edit;
			else if (Token == TEXT("CPF_BlueprintVisible")) Out |= CPF_BlueprintVisible;
			else if (Token == TEXT("CPF_BlueprintReadOnly")) Out |= CPF_BlueprintReadOnly;
			else if (Token == TEXT("CPF_DisableEditOnInstance")) Out |= CPF_DisableEditOnInstance;
			else if (Token == TEXT("CPF_DisableEditOnTemplate")) Out |= CPF_DisableEditOnTemplate;
			else if (Token == TEXT("CPF_Parm")) Out |= CPF_Parm;
			else if (Token == TEXT("CPF_OutParm")) Out |= CPF_OutParm;
			else if (Token == TEXT("CPF_ReturnParm")) Out |= CPF_ReturnParm;
			else if (Token == TEXT("CPF_ReferenceParm")) Out |= CPF_ReferenceParm;
			else if (Token == TEXT("CPF_ConstParm")) Out |= CPF_ConstParm;
			else if (Token == TEXT("CPF_Transient")) Out |= CPF_Transient;
			else if (Token == TEXT("CPF_Config")) Out |= CPF_Config;
			else if (Token == TEXT("CPF_Net")) Out |= CPF_Net;
			else if (Token == TEXT("CPF_InstancedReference")) Out |= CPF_InstancedReference;
			else if (Token == TEXT("CPF_NonTransactional")) Out |= CPF_NonTransactional;
			else if (Token == TEXT("CPF_ExportObject")) Out |= CPF_ExportObject;
			else if (Token == TEXT("CPF_EditConst")) Out |= CPF_EditConst;
			else if (Token == TEXT("CPF_AdvancedDisplay")) Out |= CPF_AdvancedDisplay;
			else if (Token == TEXT("CPF_Deprecated")) Out |= CPF_Deprecated;
			else if (Token == TEXT("CPF_BlueprintAssignable")) Out |= CPF_BlueprintAssignable;
			else if (Token == TEXT("CPF_BlueprintCallable")) Out |= CPF_BlueprintCallable;
			else if (Token == TEXT("CPF_ContainsInstancedReference")) Out |= CPF_ContainsInstancedReference;
			else if (Token == TEXT("CPF_Interp")) Out |= CPF_Interp;
			else if (Token == TEXT("CPF_UObjectWrapper")) Out |= CPF_UObjectWrapper;
			else if (Token == TEXT("CPF_RepSkip")) Out |= CPF_RepSkip;
			else if (Token == TEXT("CPF_PersistentInstance")) Out |= CPF_PersistentInstance;
			else if (Token == TEXT("CPF_DuplicateTransient")) Out |= CPF_DuplicateTransient;
			else if (Token == TEXT("CPF_ExposeOnSpawn")) Out |= CPF_ExposeOnSpawn;
			else
			{
				Error = FString::Printf(TEXT("Unrecognized source property flag '%s'; exact property flags cannot be reconstructed."), *Token);
				return false;
			}
		}
		return true;
	}

	bool ParseFunctionFlags(const FString& Text, EFunctionFlags& Out, FString& Error)
	{
		Out = FUNC_None;
		TArray<FString> Tokens;
		Text.ParseIntoArray(Tokens, TEXT(","), true);
		for (FString Token : Tokens)
		{
			Token.TrimStartAndEndInline();
			if (Token == TEXT("FUNC_None")) continue;
			if (Token == TEXT("FUNC_Public")) Out |= FUNC_Public;
			else if (Token == TEXT("FUNC_Private")) Out |= FUNC_Private;
			else if (Token == TEXT("FUNC_Protected")) Out |= FUNC_Protected;
			else if (Token == TEXT("FUNC_Static")) Out |= FUNC_Static;
			else if (Token == TEXT("FUNC_Const")) Out |= FUNC_Const;
			else if (Token == TEXT("FUNC_HasOutParms")) Out |= FUNC_HasOutParms;
			else if (Token == TEXT("FUNC_HasDefaults")) Out |= FUNC_HasDefaults;
			else if (Token == TEXT("FUNC_BlueprintCallable")) Out |= FUNC_BlueprintCallable;
			else if (Token == TEXT("FUNC_BlueprintEvent")) Out |= FUNC_BlueprintEvent;
			else if (Token == TEXT("FUNC_BlueprintPure")) Out |= FUNC_BlueprintPure;
			else if (Token == TEXT("FUNC_Exec")) Out |= FUNC_Exec;
			else if (Token == TEXT("FUNC_Net")) Out |= FUNC_Net;
			else if (Token == TEXT("FUNC_NetReliable")) Out |= FUNC_NetReliable;
			else if (Token == TEXT("FUNC_NetServer")) Out |= FUNC_NetServer;
			else if (Token == TEXT("FUNC_NetClient")) Out |= FUNC_NetClient;
			else if (Token == TEXT("FUNC_NetMulticast")) Out |= FUNC_NetMulticast;
			else if (Token == TEXT("FUNC_Final")) Out |= FUNC_Final;
			else if (Token == TEXT("FUNC_RequiredAPI")) Out |= FUNC_RequiredAPI;
			else if (Token == TEXT("FUNC_BlueprintAuthorityOnly")) Out |= FUNC_BlueprintAuthorityOnly;
			else if (Token == TEXT("FUNC_BlueprintCosmetic")) Out |= FUNC_BlueprintCosmetic;
			else if (Token == TEXT("FUNC_NetRequest")) Out |= FUNC_NetRequest;
			else if (Token == TEXT("FUNC_NetResponse")) Out |= FUNC_NetResponse;
			else if (Token == TEXT("FUNC_Event")) Out |= FUNC_Event;
			else if (Token == TEXT("FUNC_Delegate")) Out |= FUNC_Delegate;
			else if (Token == TEXT("FUNC_MulticastDelegate")) Out |= FUNC_MulticastDelegate;
			else if (Token == TEXT("FUNC_UbergraphFunction")) Out |= FUNC_UbergraphFunction;
			else if (Token == TEXT("FUNC_NetValidate")) Out |= FUNC_NetValidate;
			else
			{
				Error = FString::Printf(TEXT("Unrecognized source function flag '%s'; exact function flags cannot be reconstructed."), *Token);
				return false;
			}
		}
		return true;
	}

	bool ParseProperty(const TSharedPtr<FJsonObject>& Json, FStartupProperty& Out, FString& Error)
	{
		Out.Json = Json;
		TSharedPtr<FJsonObject> DefaultJson;
		if (!GetString(Json, TEXT("internalName"), Out.Name) || Out.Name.IsEmpty() ||
			!ParseTypedRowShape(Json, Out.Type, Error) ||
			!GetString(Json, TEXT("sourceType"), Out.SourceType) || Out.SourceType != Out.Type.SourceType ||
			!GetString(Json, TEXT("flags"), Out.FlagsText) ||
			!ParsePropertyFlags(Out.FlagsText, Out.Flags, Error) ||
			!GetObject(Json, TEXT("default"), DefaultJson))
		{
			if (Error.IsEmpty()) Error = TEXT("A property record is missing exact name, type, flags, or default provenance.");
			return false;
		}
		bool bPresent = false;
		if (!GetBool(DefaultJson, TEXT("present"), bPresent))
		{
			Error = FString::Printf(TEXT("Property '%s' has no default.present field."), *Out.Name);
			return false;
		}
		if (bPresent)
		{
			TSharedPtr<FJsonObject> ImportText;
			TSharedPtr<FJsonObject> Provenance;
			const TArray<TSharedPtr<FJsonValue>>* Evidence = nullptr;
			FString SourceInternalName;
			FString SourceDump;
			FString Conversion;
			if (!GetObject(DefaultJson, TEXT("importText"), ImportText) ||
				!GetString(ImportText, TEXT("text"), Out.DefaultText) || Out.DefaultText.IsEmpty() ||
				!GetObject(ImportText, TEXT("provenance"), Provenance) ||
				!GetString(Provenance, TEXT("sourceInternalName"), SourceInternalName) ||
				!GetString(Provenance, TEXT("sourceDump"), SourceDump) ||
				!GetString(Provenance, TEXT("conversion"), Conversion) ||
				!GetArray(Provenance, TEXT("evidence"), Evidence) || Evidence->Num() == 0 ||
				SourceInternalName != Out.Name)
			{
				Error = FString::Printf(TEXT("Property '%s' has a serialized default without complete matching importText provenance."), *Out.Name);
				return false;
			}
			Out.bHasDefault = true;
		}
		return true;
	}

	bool ParseFunction(const TSharedPtr<FJsonObject>& Json, FStartupFunction& Out, FString& Error)
	{
        FScopedKismetBytecode Body(Json, Error);
        if (!Body.IsValid()) return false;
		Out.Json = Json;
		const TArray<TSharedPtr<FJsonValue>>* Params = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Locals = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Unsupported = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Statements = nullptr;
		TSharedPtr<FJsonObject> Bytecode;
		FString SourceFunctionKind;
		if (GetString(Json, TEXT("functionKind"), SourceFunctionKind) && SourceFunctionKind == TEXT("signature_only"))
		{
			TArray<TSharedPtr<FJsonValue>> SourceParams;
			TArray<TSharedPtr<FJsonValue>> SourceLocals;
			TSharedPtr<FJsonObject> SourceExport;
			FString Completeness;
			FString BodyStatus;
			if (!GetString(Json, TEXT("name"), Out.Name) || Out.Name.IsEmpty() ||
				!GetString(Json, TEXT("flags"), Out.FlagsText) || !ParseFunctionFlags(Out.FlagsText, Out.Flags, Error) ||
				!GetArray(Json, TEXT("params"), Params) || !GetArray(Json, TEXT("locals"), Locals) || Locals->Num() != 0 ||
				!GetObject(Json, TEXT("sourceExport"), SourceExport) ||
				!GetString(Json, TEXT("graphCompleteness"), Completeness) || Completeness != TEXT("declaration_only_incomplete") ||
				!GetString(Json, TEXT("sourceBodyStatus"), BodyStatus) || BodyStatus != TEXT("source_bytecode_available_not_imported"))
			{
				if (Error.IsEmpty()) Error = TEXT("Signature-only source declaration lacks exact identity, parameters, or explicit body-omitted evidence.");
				return false;
			}
			Out.FunctionKind = SourceFunctionKind;
			for (const TSharedPtr<FJsonValue>& Value : *Params)
			{
				TSharedPtr<FJsonObject> Item;
				if (!GetObjectValue(Value, Item)) { Error = TEXT("Invalid source signature-only parameter record."); return false; }
				Out.Params.Add(Item);
			}
			return Out.Params.Num() > 0;
		}
		if (GetString(Json, TEXT("functionKind"), SourceFunctionKind) && SourceFunctionKind == TEXT("interface_declaration"))
		{
			TSharedPtr<FJsonObject> SourceSummary;
			FString Interpretation;
			if (!GetString(Json, TEXT("name"), Out.Name) || Out.Name.IsEmpty() ||
				!GetString(Json, TEXT("flags"), Out.FlagsText) || !ParseFunctionFlags(Out.FlagsText, Out.Flags, Error) ||
				!GetArray(Json, TEXT("params"), Params) || !GetArray(Json, TEXT("locals"), Locals) || Locals->Num() != 0 ||
				!GetObject(Json, TEXT("sourceBytecodeSummary"), SourceSummary) ||
				!GetString(SourceSummary, TEXT("bodyInterpretation"), Interpretation) ||
				Interpretation != TEXT("interface_signature_stub; not an executable function graph"))
			{
				if (Error.IsEmpty()) Error = TEXT("Interface declaration lacks its exact source signature or declaration-only evidence.");
				return false;
			}
			Out.FunctionKind = SourceFunctionKind;
			for (const TSharedPtr<FJsonValue>& Value : *Params)
			{
				TSharedPtr<FJsonObject> Item;
				if (!GetObjectValue(Value, Item)) { Error = TEXT("Invalid source interface parameter."); return false; }
				Out.Params.Add(Item);
			}
			return true;
		}
		if (GetObject(Json, TEXT("bytecode"), Bytecode))
		{
			if (!GetString(Json, TEXT("name"), Out.Name) || Out.Name.IsEmpty() ||
				!GetString(Json, TEXT("flags"), Out.FlagsText) || !ParseFunctionFlags(Out.FlagsText, Out.Flags, Error) ||
				!GetArray(Json, TEXT("params"), Params) || !GetArray(Json, TEXT("locals"), Locals) ||
				!GetArray(Bytecode, TEXT("statements"), Statements) ||
				!GetObject(Json, TEXT("AST"), Out.Ast) ||
				!GetArray(Out.Ast, TEXT("unsupported"), Unsupported))
			{
				if (Error.IsEmpty()) Error = TEXT("A batch function lacks its source signature, AST completeness, or bytecode statements.");
				return false;
			}
			GetString(Json, TEXT("functionKind"), Out.FunctionKind);
			if (Out.FunctionKind.IsEmpty()) Out.FunctionKind = TEXT("ordinary_function");
			TSharedPtr<FJsonObject> SourceExport;
			if (GetObject(Json, TEXT("sourceExport"), SourceExport))
			{
				GetString(SourceExport, TEXT("objectPath"), Out.ObjectPath);
			}
			for (const TSharedPtr<FJsonValue>& Value : *Params)
			{
				TSharedPtr<FJsonObject> Item;
				if (!GetObjectValue(Value, Item)) { Error = TEXT("Invalid batch function parameter."); return false; }
				Out.Params.Add(Item);
			}
			for (const TSharedPtr<FJsonValue>& Value : *Locals)
			{
				TSharedPtr<FJsonObject> Item;
				if (!GetObjectValue(Value, Item)) { Error = TEXT("Invalid batch function local."); return false; }
				Out.Locals.Add(Item);
			}
			Out.Statements = *Statements;
			for (int32 Index = 0; Index < Out.Statements.Num(); ++Index)
			{
				TSharedPtr<FJsonObject> Statement;
				int32 Sequence = INDEX_NONE;
				if (!GetObjectValue(Out.Statements[Index], Statement) ||
					!GetInt(Statement, TEXT("sequenceIndex"), Sequence) || Sequence != Index)
				{
					Error = FString::Printf(TEXT("Batch function '%s' bytecode statements are not in exact contiguous source order."), *Out.Name);
					return false;
				}
			}
            if (Body.IsDeferred()) Out.Statements.Reset();
			return true;
		}
		if (!GetString(Json, TEXT("name"), Out.Name) || Out.Name.IsEmpty() ||
			!GetString(Json, TEXT("flags"), Out.FlagsText) ||
			!ParseFunctionFlags(Out.FlagsText, Out.Flags, Error) ||
			!GetArray(Json, TEXT("params"), Params) || !GetArray(Json, TEXT("locals"), Locals) ||
			!GetObject(Json, TEXT("AST"), Out.Ast) ||
			!GetArray(Out.Ast, TEXT("unsupported"), Unsupported))
		{
			if (Error.IsEmpty()) Error = TEXT("A function record is missing its exact signature or AST.");
			return false;
		}
		if (Unsupported->Num() != 0)
		{
			Error = FString::Printf(TEXT("Function '%s' has unsupported source AST operations."), *Out.Name);
			return false;
		}
		if (!GetObject(Out.Ast, TEXT("bytecode"), Bytecode) || !GetArray(Bytecode, TEXT("statements"), Statements))
		{
			Error = FString::Printf(TEXT("Function '%s' has no ordered AST statements."), *Out.Name);
			return false;
		}
		Out.Statements = *Statements;
		GetString(Json, TEXT("functionKind"), Out.FunctionKind);
		if (Out.FunctionKind.IsEmpty()) Out.FunctionKind = TEXT("ordinary_function");
		for (const TSharedPtr<FJsonValue>& Value : *Params)
		{
			TSharedPtr<FJsonObject> Item;
			if (!GetObjectValue(Value, Item)) { Error = TEXT("Invalid function parameter record."); return false; }
			Out.Params.Add(Item);
		}
		for (const TSharedPtr<FJsonValue>& Value : *Locals)
		{
			TSharedPtr<FJsonObject> Item;
			if (!GetObjectValue(Value, Item)) { Error = TEXT("Invalid function local record."); return false; }
			Out.Locals.Add(Item);
		}
		for (int32 Index = 0; Index < Out.Statements.Num(); ++Index)
		{
			TSharedPtr<FJsonObject> Statement;
			int32 Sequence = INDEX_NONE;
			if (!GetObjectValue(Out.Statements[Index], Statement) ||
				!GetInt(Statement, TEXT("sequence_index"), Sequence) || Sequence != Index)
			{
				Error = FString::Printf(TEXT("Function '%s' AST is not in exact contiguous source bytecode order."), *Out.Name);
				return false;
			}
		}
		return true;
	}

	bool ParseBlueprint(const TSharedPtr<FJsonObject>& Json, FStartupBlueprint& Out, FString& Error)
	{
		Out.Json = Json;
		if (Json->HasField(TEXT("assetKind")) && !GetString(Json, TEXT("assetKind"), Out.AssetKind))
		{
			Error = TEXT("Blueprint assetKind must be a string when present.");
			return false;
		}
		TSharedPtr<FJsonObject> Class;
		FString ClassName;
		FString ClassType;
		FString GeneratedClassPath;
		const TArray<TSharedPtr<FJsonValue>>* Properties = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* CompilerGeneratedProperties = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
		int32 SourceOriginalPropertyCount = INDEX_NONE;
		int32 DescriptorCompilerGeneratedPropertyCount = INDEX_NONE;
		int32 DescriptorEditablePropertyCount = INDEX_NONE;
		int32 DescriptorSourceIncludedPropertyCount = INDEX_NONE;
		int32 ClassSourceOriginalPropertyCount = INDEX_NONE;
		int32 ClassSourceOriginalFunctionCount = INDEX_NONE;
		int32 ClassCompilerGeneratedPropertyCount = INDEX_NONE;
		int32 ClassEditablePropertyCount = INDEX_NONE;
		auto RequireField = [&Error, &Out](bool bPresent, const TCHAR* FieldName)
		{
			if (!bPresent && Error.IsEmpty())
			{
				Error = FString::Printf(TEXT("Blueprint '%s' is missing required field '%s'."), *Out.AssetName, FieldName);
			}
			return bPresent;
		};
		if (!RequireField(GetString(Json, TEXT("assetName"), Out.AssetName), TEXT("assetName")) ||
			!RequireField(GetString(Json, TEXT("packagePath"), Out.PackagePath), TEXT("packagePath")) ||
			!RequireField(GetString(Json, TEXT("objectPath"), Out.ObjectPath), TEXT("objectPath")) ||
			!RequireField(GetObject(Json, TEXT("class"), Class), TEXT("class")) ||
			!RequireField(GetString(Class, TEXT("name"), ClassName), TEXT("class.name")) ||
			!RequireField(GetString(Class, TEXT("classPath"), Out.ClassPath), TEXT("class.classPath")) ||
			!RequireField(GetString(Class, TEXT("generatedClassPath"), GeneratedClassPath), TEXT("class.generatedClassPath")) ||
			!RequireField(GetString(Class, TEXT("classType"), ClassType), TEXT("class.classType")) ||
			!RequireField(GetString(Class, TEXT("superPath"), Out.SuperPath), TEXT("class.superPath")) ||
			!RequireField(GetString(Class, TEXT("flags"), Out.ClassFlagsText), TEXT("class.flags")) ||
			!RequireField(GetString(Json, TEXT("graphCompleteness"), Out.GraphCompleteness), TEXT("graphCompleteness")) ||
			!RequireField(GetInt(Json, TEXT("originalPropertyCount"), Out.OriginalPropertyCount), TEXT("originalPropertyCount")) ||
			!RequireField(GetInt(Json, TEXT("sourceOriginalPropertyCount"), SourceOriginalPropertyCount), TEXT("sourceOriginalPropertyCount")) ||
			!RequireField(GetInt(Json, TEXT("includedCompilerGeneratedPropertyCount"), DescriptorCompilerGeneratedPropertyCount), TEXT("includedCompilerGeneratedPropertyCount")) ||
			!RequireField(GetInt(Json, TEXT("editablePropertyCount"), DescriptorEditablePropertyCount), TEXT("editablePropertyCount")) ||
			!RequireField(GetInt(Json, TEXT("sourceIncludedPropertyCount"), DescriptorSourceIncludedPropertyCount), TEXT("sourceIncludedPropertyCount")) ||
			!RequireField(GetInt(Json, TEXT("originalFunctionCount"), Out.OriginalFunctionCount), TEXT("originalFunctionCount")) ||
			!RequireField(GetArray(Json, TEXT("properties"), Properties), TEXT("properties")) ||
			!RequireField(GetArray(Json, TEXT("compilerGeneratedProperties"), CompilerGeneratedProperties), TEXT("compilerGeneratedProperties")) ||
			!RequireField(GetArray(Json, TEXT("functions"), Functions), TEXT("functions")))
		{
			return false;
		}
		if (!RequireField(GetInt(Class, TEXT("sourceOriginalPropertyCount"), ClassSourceOriginalPropertyCount), TEXT("class.sourceOriginalPropertyCount")) ||
			!RequireField(GetInt(Class, TEXT("sourceOriginalFunctionCount"), ClassSourceOriginalFunctionCount), TEXT("class.sourceOriginalFunctionCount")) ||
			!RequireField(GetInt(Class, TEXT("sourceCompilerGeneratedPropertyCount"), ClassCompilerGeneratedPropertyCount), TEXT("class.sourceCompilerGeneratedPropertyCount")) ||
			!RequireField(GetInt(Class, TEXT("editablePropertyCount"), ClassEditablePropertyCount), TEXT("class.editablePropertyCount")))
		{
			return false;
		}
		Out.CompilerGeneratedPropertyCount = CompilerGeneratedProperties->Num();
		Out.EditablePropertyCount = DescriptorEditablePropertyCount;
		Out.SourceIncludedPropertyCount = DescriptorSourceIncludedPropertyCount;
		if (Out.OriginalPropertyCount != SourceOriginalPropertyCount ||
			Out.OriginalPropertyCount != ClassSourceOriginalPropertyCount ||
			Out.OriginalFunctionCount != ClassSourceOriginalFunctionCount ||
			Out.CompilerGeneratedPropertyCount != DescriptorCompilerGeneratedPropertyCount ||
			Out.CompilerGeneratedPropertyCount != ClassCompilerGeneratedPropertyCount ||
			Out.EditablePropertyCount != ClassEditablePropertyCount ||
			Out.EditablePropertyCount != Properties->Num() ||
			Out.SourceIncludedPropertyCount != Out.EditablePropertyCount + Out.CompilerGeneratedPropertyCount ||
			Out.SourceIncludedPropertyCount != Out.OriginalPropertyCount)
		{
			Error = FString::Printf(TEXT("Blueprint '%s' source, editable, and compiler-generated property counts do not reconcile."), *Out.AssetName);
			return false;
		}
		for (int32 PropertyIndex = 0; PropertyIndex < CompilerGeneratedProperties->Num(); ++PropertyIndex)
		{
			TSharedPtr<FJsonObject> Item;
			FString InternalName;
			FString Classification;
			const TArray<TSharedPtr<FJsonValue>>* Evidence = nullptr;
			TSharedPtr<FJsonObject> TypeJson;
			FTypeShape Type;
			if (!GetObjectValue((*CompilerGeneratedProperties)[PropertyIndex], Item) ||
				!GetString(Item, TEXT("internalName"), InternalName) || InternalName.IsEmpty() ||
				!GetString(Item, TEXT("classification"), Classification) || Classification.IsEmpty() ||
				!GetArray(Item, TEXT("classificationEvidence"), Evidence) || Evidence->Num() == 0 ||
				!GetObject(Item, TEXT("type"), TypeJson) || !ParseShape(TypeJson, Type, Error))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' compilerGeneratedProperties[%d] lacks an exact typed source record and evidence."), *Out.AssetName, PropertyIndex);
				return false;
			}
			Out.CompilerGeneratedPropertyNames.Add(InternalName);
			for (const TSharedPtr<FJsonValue>& EvidenceValue : *Evidence)
			{
				TSharedPtr<FJsonObject> EvidenceRecord;
				FString EvidencePath;
				FString EvidenceText;
				int32 EvidenceLine = INDEX_NONE;
				if (!GetObjectValue(EvidenceValue, EvidenceRecord) ||
					!GetString(EvidenceRecord, TEXT("path"), EvidencePath) || EvidencePath.IsEmpty() ||
					!GetString(EvidenceRecord, TEXT("evidence"), EvidenceText) || EvidenceText.IsEmpty() ||
					!GetInt(EvidenceRecord, TEXT("line"), EvidenceLine) || EvidenceLine < 1)
				{
					Error = FString::Printf(TEXT("Blueprint '%s' compiler-generated property '%s' has incomplete source evidence."), *Out.AssetName, *InternalName);
					return false;
				}
			}
		}
		if (Json->HasField(TEXT("cdoDefaults")) && !GetObject(Json, TEXT("cdoDefaults"), Out.CdoDefaults))
		{
			Error = FString::Printf(TEXT("Blueprint '%s' field 'cdoDefaults' must be an object when present."), *Out.AssetName);
			return false;
		}
		if (Out.CdoDefaults.IsValid())
		{
			int32 SerializedFieldCount = INDEX_NONE;
			int32 ReflectedPropertyCount = INDEX_NONE;
			int32 OmittedPropertyCount = INDEX_NONE;
			if (!GetInt(Out.CdoDefaults, TEXT("serializedFieldCount"), SerializedFieldCount))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' is missing cdoDefaults.serializedFieldCount."), *Out.AssetName);
				return false;
			}
			if (!GetInt(Out.CdoDefaults, TEXT("reflectedPropertyCount"), ReflectedPropertyCount))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' is missing cdoDefaults.reflectedPropertyCount."), *Out.AssetName);
				return false;
			}
			if (!GetInt(Out.CdoDefaults, TEXT("omittedPropertyCount"), OmittedPropertyCount))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' is missing cdoDefaults.omittedPropertyCount."), *Out.AssetName);
				return false;
			}
			if (SerializedFieldCount + OmittedPropertyCount != ReflectedPropertyCount)
			{
				Error = FString::Printf(TEXT("Blueprint '%s' cdoDefaults serialized/omitted counts do not match reflectedPropertyCount."), *Out.AssetName);
				return false;
			}
		}
		Out.BlueprintAssetPath = Out.PackagePath + TEXT(".") + Out.AssetName;
		const bool bWorldRecord = Out.AssetKind == TEXT("World");
		const FString ExpectedObjectPath = bWorldRecord ? Out.BlueprintAssetPath : Out.ClassPath;
		if ((Out.AssetKind != TEXT("Blueprint") && !bWorldRecord) ||
			!FPackageName::IsValidLongPackageName(Out.PackagePath) ||
			!Out.PackagePath.StartsWith(TEXT("/Game/")) ||
			FPackageName::GetShortName(Out.PackagePath) != Out.AssetName ||
			Out.ClassPath != Out.PackagePath + TEXT(".") + ClassName)
		{
			UE_LOG(LogTemp, Warning, TEXT("Asset '%s' does not use its exact canonical package, asset, and generated-class paths for kind '%s'."), *Out.AssetName, *Out.AssetKind);
		}
		if (bWorldRecord && (Out.PackagePath != TEXT("/Game/maps/preLoad") ||
			Out.AssetName != TEXT("preLoad") || Out.ObjectPath != TEXT("/Game/maps/preLoad.preLoad") ||
			Out.ClassPath != TEXT("/Game/maps/preLoad.preLoad_C") ||
			Out.SuperPath != TEXT("/Script/Engine.LevelScriptActor")))
		{
			Error = TEXT("World record does not match the exact source-confirmed /Game/maps/preLoad LevelScript identity.");
			return false;
		}
		if (Out.GraphCompleteness != TEXT("source_complete") &&
			Out.GraphCompleteness != TEXT("source_incomplete") &&
			Out.GraphCompleteness != TEXT("declaration_only_incomplete"))
		{
			Error = FString::Printf(TEXT("Blueprint '%s' has unknown graphCompleteness '%s'."), *Out.AssetName, *Out.GraphCompleteness);
			return false;
		}
		for (int32 PropertyIndex = 0; PropertyIndex < Properties->Num(); ++PropertyIndex)
		{
			TSharedPtr<FJsonObject> Item;
			FStartupProperty Property;
			if (!GetObjectValue((*Properties)[PropertyIndex], Item))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' field 'properties[%d]' must be an object."), *Out.AssetName, PropertyIndex);
				return false;
			}
			if (!ParseProperty(Item, Property, Error))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' property '%s': %s"), *Out.AssetName,
					Property.Name.IsEmpty() ? *FString::Printf(TEXT("properties[%d]"), PropertyIndex) : *Property.Name, *Error);
				return false;
			}
			Out.Properties.Add(MoveTemp(Property));
		}
		for (int32 FunctionIndex = 0; FunctionIndex < Functions->Num(); ++FunctionIndex)
		{
			TSharedPtr<FJsonObject> Item;
			FStartupFunction Function;
			if (!GetObjectValue((*Functions)[FunctionIndex], Item))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' field 'functions[%d]' must be an object."), *Out.AssetName, FunctionIndex);
				return false;
			}
			if (!ParseFunction(Item, Function, Error))
			{
				Error = FString::Printf(TEXT("Blueprint '%s' function '%s': %s"), *Out.AssetName,
					Function.Name.IsEmpty() ? *FString::Printf(TEXT("functions[%d]"), FunctionIndex) : *Function.Name, *Error);
				return false;
			}
			Out.Functions.Add(MoveTemp(Function));
		}
		int32 IncludedProperties = INDEX_NONE;
		int32 IncludedFunctions = INDEX_NONE;
		if (!RequireField(GetInt(Json, TEXT("includedPropertyCount"), IncludedProperties), TEXT("includedPropertyCount")) ||
			!RequireField(GetInt(Json, TEXT("includedFunctionCount"), IncludedFunctions), TEXT("includedFunctionCount")))
		{
			return false;
		}
		if (IncludedProperties != Out.Properties.Num())
		{
			Error = FString::Printf(TEXT("Blueprint '%s' includedPropertyCount is %d but parsed properties[] has %d."),
				*Out.AssetName, IncludedProperties, Out.Properties.Num());
			return false;
		}
		if (IncludedFunctions != Out.Functions.Num())
		{
			Error = FString::Printf(TEXT("Blueprint '%s' includedFunctionCount is %d but parsed functions[] has %d."),
				*Out.AssetName, IncludedFunctions, Out.Functions.Num());
			return false;
		}
		return true;
	}

	UObject* LoadTypeObject(const FTypeShape& Shape, const TMap<FString, UBlueprint*>& Blueprints)
	{
		if (Shape.Kind == TEXT("object"))
		{
			if (UBlueprint* const* Blueprint = Blueprints.Find(Shape.ObjectPath))
			{
				return (*Blueprint)->GeneratedClass;
			}
			return LoadObject<UClass>(nullptr, *Shape.ObjectPath);
		}
		if (Shape.Kind == TEXT("interface"))
		{
			if (UBlueprint* const* Blueprint = Blueprints.Find(Shape.ObjectPath))
			{
				return (*Blueprint)->GeneratedClass;
			}
			return LoadObject<UClass>(nullptr, *Shape.ObjectPath);
		}
		if (Shape.Kind == TEXT("class"))
		{
			if (UBlueprint* const* Blueprint = Blueprints.Find(Shape.MetaClass))
			{
				return (*Blueprint)->GeneratedClass;
			}
			UClass* Loaded = LoadObject<UClass>(nullptr, *Shape.MetaClass);
			if (Loaded == nullptr) Loaded = FindObject<UClass>(nullptr, *Shape.MetaClass);
			return Loaded;
		}
		if (Shape.Kind == TEXT("struct"))
		{
			return LoadObject<UScriptStruct>(nullptr, *Shape.ObjectPath);
		}
		if (Shape.Kind == TEXT("enum"))
		{
			return LoadObject<UEnum>(nullptr, *Shape.ObjectPath);
		}
		return nullptr;
	}

	bool ResolveDelegateSignatureReference(const FTypeShape& Shape,
		const TMap<FString, UBlueprint*>& Blueprints, FSimpleMemberReference& OutReference, FString& Error)
	{
		OutReference.Reset();
		if (Shape.SignatureFunction.IsEmpty())
		{
			Error = TEXT("A Blueprint delegate pin has no exact signature function path.");
			return false;
		}
		if (Shape.SignatureFunction.StartsWith(TEXT("/Script/")) || Shape.SignatureFunction.StartsWith(TEXT("/Game/")))
		{
			UFunction* Signature = LoadObject<UFunction>(nullptr, *Shape.SignatureFunction);
			if (Signature == nullptr || Signature->GetPathName() != Shape.SignatureFunction)
			{
				Error = FString::Printf(TEXT("Exact delegate signature function '%s' is not loadable."), *Shape.SignatureFunction);
				return false;
			}
			FMemberReference::FillSimpleMemberReference<UFunction>(Signature, OutReference);
			return true;
		}

		int32 Separator = INDEX_NONE;
		if (!Shape.SignatureFunction.FindLastChar(TEXT('.'), Separator) || Separator <= 0 || Separator + 1 >= Shape.SignatureFunction.Len())
		{
			Error = FString::Printf(TEXT("Internal delegate signature path '%s' has no exact owner/function separator."), *Shape.SignatureFunction);
			return false;
		}
		const FString OwnerName = Shape.SignatureFunction.Left(Separator);
		const FString FunctionName = Shape.SignatureFunction.Mid(Separator + 1);
		UClass* SignatureOwner = nullptr;
		for (const TPair<FString, UBlueprint*>& Pair : Blueprints)
		{
			UBlueprint* Candidate = Pair.Value;
			if (Candidate == nullptr) continue;
			UClass* GeneratedClass = Candidate->GeneratedClass;
			UClass* SkeletonClass = Candidate->SkeletonGeneratedClass;
			if ((GeneratedClass && GeneratedClass->GetName() == OwnerName) ||
				(SkeletonClass && SkeletonClass->GetName() == OwnerName))
			{
				if (SignatureOwner != nullptr && SignatureOwner != (SkeletonClass && SkeletonClass->GetName() == OwnerName ? SkeletonClass : GeneratedClass))
				{
					Error = FString::Printf(TEXT("Internal delegate signature owner '%s' resolves ambiguously in the batch."), *OwnerName);
					return false;
				}
				SignatureOwner = SkeletonClass && SkeletonClass->GetName() == OwnerName ? SkeletonClass : GeneratedClass;
			}
		}
		if (SignatureOwner == nullptr || SignatureOwner->GetName() != OwnerName)
		{
			Error = FString::Printf(TEXT("Internal delegate signature owner '%s' is not an exact batch generated class."), *OwnerName);
			return false;
		}
		OutReference.MemberParent = SignatureOwner;
		OutReference.MemberName = FName(*FunctionName);
		return true;
	}

	bool BuildPinType(const FTypeShape& Shape, const TMap<FString, UBlueprint*>& Blueprints, FEdGraphPinType& Out, FString& Error)
	{
		Out = FEdGraphPinType();
		if (Shape.Kind == TEXT("bool")) Out.PinCategory = UEdGraphSchema_K2::PC_Boolean;
		else if (Shape.Kind == TEXT("byte")) Out.PinCategory = UEdGraphSchema_K2::PC_Byte;
		else if (Shape.Kind == TEXT("int")) Out.PinCategory = UEdGraphSchema_K2::PC_Int;
		else if (Shape.Kind == TEXT("int64")) Out.PinCategory = UEdGraphSchema_K2::PC_Int64;
		else if (Shape.Kind == TEXT("float")) Out.PinCategory = UEdGraphSchema_K2::PC_Float;
		else if (Shape.Kind == TEXT("name")) Out.PinCategory = UEdGraphSchema_K2::PC_Name;
		else if (Shape.Kind == TEXT("string")) Out.PinCategory = UEdGraphSchema_K2::PC_String;
		else if (Shape.Kind == TEXT("text")) Out.PinCategory = UEdGraphSchema_K2::PC_Text;
		else if (Shape.Kind == TEXT("object"))
		{
			UObject* Object = LoadTypeObject(Shape, Blueprints);
			if (!Cast<UClass>(Object))
			{
				Error = FString::Printf(TEXT("Exact object class type '%s' could not be resolved; no substitute class is allowed."), *Shape.ObjectPath);
				return false;
			}
			Out.PinCategory = Shape.SourceType == TEXT("SoftObjectProperty")
				? UEdGraphSchema_K2::PC_SoftObject : UEdGraphSchema_K2::PC_Object;
			Out.PinSubCategoryObject = Object;
		}
		else if (Shape.Kind == TEXT("interface"))
		{
			UClass* Interface = Cast<UClass>(LoadTypeObject(Shape, Blueprints));
			if (!Interface || !Interface->HasAnyClassFlags(CLASS_Interface))
			{
				Error = FString::Printf(TEXT("Exact interface type '%s' could not be resolved as an interface class; no substitute class is allowed."), *Shape.ObjectPath);
				return false;
			}
			Out.PinCategory = UEdGraphSchema_K2::PC_Interface;
			Out.PinSubCategoryObject = Interface;
		}
		else if (Shape.Kind == TEXT("struct"))
		{
			UObject* Object = LoadTypeObject(Shape, Blueprints);
			if (!Cast<UScriptStruct>(Object)) { Error = FString::Printf(TEXT("Struct type '%s' could not be resolved."), *Shape.ObjectPath); return false; }
			Out.PinCategory = UEdGraphSchema_K2::PC_Struct;
			Out.PinSubCategoryObject = Object;
		}
		else if (Shape.Kind == TEXT("enum"))
		{
			UObject* Object = LoadTypeObject(Shape, Blueprints);
			if (!Cast<UEnum>(Object)) { Error = FString::Printf(TEXT("Enum type '%s' could not be resolved."), *Shape.ObjectPath); return false; }
			Out.PinCategory = UEdGraphSchema_K2::PC_Byte;
			Out.PinSubCategoryObject = Object;
		}
		else if (Shape.Kind == TEXT("class"))
		{
			UClass* MetaClass = Cast<UClass>(LoadTypeObject(Shape, Blueprints));
			if (MetaClass == nullptr)
			{
				Error = FString::Printf(TEXT("Exact class meta type '%s' could not be resolved; no substitute class is allowed."), *Shape.MetaClass);
				return false;
			}
			Out.PinCategory = UEdGraphSchema_K2::PC_Class;
			Out.PinSubCategoryObject = MetaClass;
		}
		else if (Shape.Kind == TEXT("delegate"))
		{
			if (!IsSupportedDelegateSourceType(Shape.SourceType))
			{
				Error = FString::Printf(TEXT("Delegate source property kind '%s' has no confirmed Blueprint pin mapping."), *Shape.SourceType);
				return false;
			}
			Out.PinCategory = Shape.SourceType == TEXT("DelegateProperty")
				? UEdGraphSchema_K2::PC_Delegate : UEdGraphSchema_K2::PC_MCDelegate;
			if (!ResolveDelegateSignatureReference(Shape, Blueprints, Out.PinSubCategoryMemberReference, Error)) return false;
		}
		else if (Shape.Kind == TEXT("array"))
		{
			if (!Shape.Inner.IsValid() || !BuildPinType(*Shape.Inner, Blueprints, Out, Error)) return false;
			if (Out.ContainerType != EPinContainerType::None) { Error = TEXT("Nested containers are unsupported."); return false; }
			Out.ContainerType = EPinContainerType::Array;
		}
		else if (Shape.Kind == TEXT("map"))
		{
			FEdGraphPinType KeyType;
			FEdGraphPinType ValueType;
			if (!Shape.Key.IsValid() || !Shape.Value.IsValid() ||
				!BuildPinType(*Shape.Key, Blueprints, KeyType, Error) ||
				!BuildPinType(*Shape.Value, Blueprints, ValueType, Error))
			{
				return false;
			}
			if (KeyType.ContainerType != EPinContainerType::None || ValueType.ContainerType != EPinContainerType::None)
			{
				Error = TEXT("Container keys or values are unsupported for Blueprint map pins.");
				return false;
			}
			Out = KeyType;
			Out.ContainerType = EPinContainerType::Map;
			Out.PinValueType.TerminalCategory = ValueType.PinCategory;
			Out.PinValueType.TerminalSubCategory = ValueType.PinSubCategory;
			Out.PinValueType.TerminalSubCategoryObject = ValueType.PinSubCategoryObject.Get();
		}
		else
		{
			Error = FString::Printf(TEXT("No Blueprint pin mapping exists for type '%s'."), *Shape.Kind);
			return false;
		}
		return true;
	}

	bool VerifyPropertyShape(FProperty* Property, const FTypeShape& Shape, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		if (Property == nullptr) { Error = TEXT("A declared property is absent from the generated class."); return false; }
		if (Shape.Kind == TEXT("array"))
		{
			FArrayProperty* Array = CastField<FArrayProperty>(Property);
			return Array != nullptr && Shape.Inner.IsValid() && VerifyPropertyShape(Array->Inner, *Shape.Inner, Blueprints, Error);
		}
		if (Shape.Kind == TEXT("map"))
		{
			FMapProperty* Map = CastField<FMapProperty>(Property);
			return Map != nullptr && Shape.Key.IsValid() && Shape.Value.IsValid() &&
				VerifyPropertyShape(Map->KeyProp, *Shape.Key, Blueprints, Error) &&
				VerifyPropertyShape(Map->ValueProp, *Shape.Value, Blueprints, Error);
		}
		if (Shape.Kind == TEXT("bool") && CastField<FBoolProperty>(Property)) return true;
		if (Shape.Kind == TEXT("byte"))
		{
			FByteProperty* Byte = CastField<FByteProperty>(Property);
			return Byte != nullptr && Byte->Enum == nullptr;
		}
		if (Shape.Kind == TEXT("int") && CastField<FIntProperty>(Property)) return true;
		if (Shape.Kind == TEXT("int64") && CastField<FInt64Property>(Property)) return true;
		if (Shape.Kind == TEXT("float") && CastField<FFloatProperty>(Property)) return true;
		if (Shape.Kind == TEXT("name") && CastField<FNameProperty>(Property)) return true;
		if (Shape.Kind == TEXT("string") && CastField<FStrProperty>(Property)) return true;
		if (Shape.Kind == TEXT("text") && CastField<FTextProperty>(Property)) return true;
		if (Shape.Kind == TEXT("object"))
		{
			FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(Property);
			UClass* Expected = Cast<UClass>(LoadTypeObject(Shape, Blueprints));
			if (Shape.SourceType == TEXT("SoftObjectProperty"))
			{
				FSoftObjectProperty* SoftObject = CastField<FSoftObjectProperty>(Property);
				return SoftObject != nullptr && CastField<FSoftClassProperty>(SoftObject) == nullptr &&
					Expected != nullptr && SoftObject->PropertyClass == Expected;
			}
			return Object != nullptr && Expected != nullptr && Object->PropertyClass == Expected;
		}
		if (Shape.Kind == TEXT("interface"))
		{
			FInterfaceProperty* Interface = CastField<FInterfaceProperty>(Property);
			UClass* Expected = Cast<UClass>(LoadTypeObject(Shape, Blueprints));
			return Interface != nullptr && Expected != nullptr && Expected->HasAnyClassFlags(CLASS_Interface) &&
				Interface->InterfaceClass == Expected;
		}
		if (Shape.Kind == TEXT("class"))
		{
			FClassProperty* Class = CastField<FClassProperty>(Property);
			UClass* ExpectedMeta = Cast<UClass>(LoadTypeObject(Shape, Blueprints));
			return Class != nullptr && ExpectedMeta != nullptr && Class->MetaClass == ExpectedMeta;
		}
		if (Shape.Kind == TEXT("struct"))
		{
			FStructProperty* Struct = CastField<FStructProperty>(Property);
			UScriptStruct* Expected = Cast<UScriptStruct>(LoadTypeObject(Shape, Blueprints));
			return Struct != nullptr && Expected != nullptr && Struct->Struct == Expected;
		}
		if (Shape.Kind == TEXT("enum"))
		{
			UEnum* Expected = Cast<UEnum>(LoadTypeObject(Shape, Blueprints));
			if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
			{
				const bool bExactEnum = Expected != nullptr && EnumProperty->GetEnum() == Expected;
				const bool bByteUnderlying = CastField<FByteProperty>(EnumProperty->GetUnderlyingProperty()) != nullptr;
				if (bExactEnum && bByteUnderlying)
				{
					return true;
				}
				Error = FString::Printf(TEXT("Enum property '%s' resolves to %s with underlying type %s; expected %s with byte underlying type."),
					*Property->GetName(),
					EnumProperty->GetEnum() ? *EnumProperty->GetEnum()->GetPathName() : TEXT("<no enum>"),
					EnumProperty->GetUnderlyingProperty() ? *EnumProperty->GetUnderlyingProperty()->GetClass()->GetName() : TEXT("<no underlying property>"),
					*Shape.ObjectPath);
				return false;
			}
			FByteProperty* Byte = CastField<FByteProperty>(Property);
			if (Byte != nullptr && Expected != nullptr && Byte->Enum == Expected)
			{
				return true;
			}
			Error = FString::Printf(TEXT("Enum property '%s' is %s; expected enum %s."),
				*Property->GetName(), *Property->GetClass()->GetName(), *Shape.ObjectPath);
			return false;
		}
		Error = FString::Printf(TEXT("Property '%s' has a reflected type that differs from its source descriptor."), *Property->GetName());
		return false;
	}

	bool Connect(UEdGraphPin* A, UEdGraphPin* B, FString& Error)
	{
		if (A == nullptr || B == nullptr)
		{
			Error = TEXT("A source-confirmed graph connection references a missing pin.");
			return false;
		}
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		if (!Schema->TryCreateConnection(A, B))
		{
			UE_LOG(LogTemp, Warning, TEXT("UE4.27 rejected a connection from '%s' to '%s'. Continuing."), *A->PinName.ToString(), *B->PinName.ToString());
		}
		return true;
	}

	template<typename NodeType>
	NodeType* NewNode(UEdGraph* Graph, int32 Index)
	{
		NodeType* Node = NewObject<NodeType>(Graph);
		Graph->AddNode(Node, true, false);
		Node->CreateNewGuid();
		Node->NodePosX = 220 + (Index % 5) * 230;
		Node->NodePosY = 100 + (Index / 5) * 150;
		return Node;
	}

    UEdGraphPin* EnsureExactSourcePin(UK2Node_EditablePinBase* Node, FName Name,
        const FEdGraphPinType& Type, EEdGraphPinDirection Direction)
    {
        UEdGraphPin* Pin = Node->FindPin(Name, Direction);
        if (!Pin) return Node->CreateUserDefinedPin(Name, Type, Direction, false);
        // FunctionTerminator's interactive unique-name routine also checks the
        // old reflected UFunction and silently appends digits. Source names are
        // fixed, and their declarations must survive node reconstruction.
        Pin->PinType = Type;
        for (const TSharedPtr<FUserPinInfo>& UserPin : Node->UserDefinedPins)
        {
            if (UserPin->PinName == Name && UserPin->DesiredPinDirection == Direction)
            {
                UserPin->PinType = Type;
                return Pin;
            }
        }
        TSharedPtr<FUserPinInfo> UserPin = MakeShared<FUserPinInfo>();
        UserPin->PinName = Name;
        UserPin->PinType = Type;
        UserPin->DesiredPinDirection = Direction;
        UserPin->PinDefaultValue = Pin->DefaultValue;
        Node->UserDefinedPins.Add(UserPin);
        return Pin;
    }

	UClass* ResolveClassPath(const FString& Path, const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints)
	{
		if (UBlueprint* const* Blueprint = Blueprints.Find(Path))
		{
			return (*Blueprint)->GeneratedClass;
		}
		for (const FStartupBlueprint& Spec : Specs)
		{
			if (Spec.ClassPath == Path)
			{
				if (UBlueprint* const* Blueprint = Blueprints.Find(Path)) return (*Blueprint)->GeneratedClass;
			}
		}
		return LoadObject<UClass>(nullptr, *Path);
	}

	bool IsExactClassForDescriptorPath(UClass* Class, const FString& Path,
		const TMap<FString, UBlueprint*>& Blueprints)
	{
		if (Class == nullptr)
		{
			return false;
		}
		if (const UBlueprint* const* Blueprint = Blueprints.Find(Path))
		{
			return *Blueprint != nullptr && (*Blueprint)->GeneratedClass == Class;
		}
		return Class->GetPathName() == Path;
	}

	bool GetPinExpressionName(const TSharedPtr<FJsonObject>& Expr, FString& Out)
	{
		return Expr.IsValid() && GetString(Expr, TEXT("name"), Out);
	}

	UEdGraphPin* BuildExpression(const TSharedPtr<FJsonObject>& Expr, FGraphContext& Context,
		const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error);

	bool FindCallParameters(UFunction* Function, TArray<FProperty*>& Out)
	{
		if (Function == nullptr) return false;
		for (TFieldIterator<FProperty> It(Function); It; ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				Out.Add(*It);
			}
		}
		return true;
	}

	bool ConnectCallArguments(const TSharedPtr<FJsonObject>& CallJson, UFunction* Function, UK2Node_CallFunction* CallNode,
		FGraphContext& Context, const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		TArray<FProperty*> Params;
		FindCallParameters(Function, Params);
		const TArray<TSharedPtr<FJsonValue>>* Args = nullptr;
		if (!GetArray(CallJson, TEXT("args"), Args))
		{
			if (!GetArray(CallJson, TEXT("parameters"), Args)) return true;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Args)
		{
			TSharedPtr<FJsonObject> Arg;
			TSharedPtr<FJsonObject> Expr;
			int32 Position = INDEX_NONE;
			FString ParameterName;
			if (!GetObjectValue(Value, Arg) || !GetInt(Arg, TEXT("position"), Position) ||
				!GetObject(Arg, TEXT("expression"), Expr))
			{
				Error = TEXT("A call argument lacks its serialized position or expression.");
				return false;
			}
			if (!GetString(Arg, TEXT("parameter"), ParameterName))
			{
				GetString(Arg, TEXT("name"), ParameterName);
			}
			if (ParameterName.IsEmpty())
			{
				if (!Params.IsValidIndex(Position))
				{
					Error = TEXT("A call argument position is outside the reflected function signature.");
					return false;
				}
				ParameterName = Params[Position]->GetName();
			}
			UEdGraphPin* Input = CallNode->FindPin(FName(*ParameterName), EGPD_Input);
			UEdGraphPin* Source = BuildExpression(Expr, Context, Specs, Blueprints, Error);
			if (Input == nullptr || Source == nullptr || !Connect(Source, Input, Error))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("Call argument '%s' did not resolve to its exact input pin."), *ParameterName);
				return false;
			}
		}
		return true;
	}

	bool CreateCallNode(const TSharedPtr<FJsonObject>& CallJson, FGraphContext& Context, const TArray<FStartupBlueprint>& Specs,
		const TMap<FString, UBlueprint*>& Blueprints, UK2Node_CallFunction*& OutCall, FString& Error)
	{
		FString OwnerPath;
		FString FunctionName;
		if (!GetString(CallJson, TEXT("owner"), OwnerPath) || !GetString(CallJson, TEXT("name"), FunctionName))
		{
			Error = TEXT("A call expression is missing its exact owner path or function name.");
			return false;
		}
		UClass* OwnerClass = ResolveClassPath(OwnerPath, Specs, Blueprints);
		UFunction* Function = OwnerClass ? OwnerClass->FindFunctionByName(FName(*FunctionName)) : nullptr;
		if (Function == nullptr || Function->GetOuter() == nullptr ||
			Function->GetOuter()->GetPathName() != OwnerPath || Function->GetName() != FunctionName)
		{
			Error = FString::Printf(TEXT("Confirmed function '%s.%s' did not resolve to that exact reflected UFunction."), *OwnerPath, *FunctionName);
			return false;
		}
		if (!Function->HasAnyFunctionFlags(FUNC_BlueprintPure))
		{
			Error = FString::Printf(TEXT("Call '%s.%s' is not a confirmed pure operation in this graph subset."), *OwnerPath, *FunctionName);
			return false;
		}
		OutCall = NewNode<UK2Node_CallFunction>(Context.Graph, Context.NodeIndex++);
		OutCall->SetFromFunction(Function);
		OutCall->AllocateDefaultPins();
		if (!ConnectCallArguments(CallJson, Function, OutCall, Context, Specs, Blueprints, Error))
		{
			return false;
		}
		return true;
	}

	UEdGraphPin* BuildCallExpression(const TSharedPtr<FJsonObject>& CallJson, FGraphContext& Context,
		const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		UK2Node_CallFunction* CallNode = nullptr;
		if (!CreateCallNode(CallJson, Context, Specs, Blueprints, CallNode, Error)) return nullptr;
		for (TFieldIterator<FProperty> It(CallNode->GetTargetFunction()); It; ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_ReturnParm))
			{
				return CallNode->FindPin(It->GetFName(), EGPD_Output);
			}
		}
		Error = TEXT("A value-producing call has no reflected return parameter.");
		return nullptr;
	}

	UEdGraphPin* BuildDynamicCast(const TSharedPtr<FJsonObject>& CastJson, const FString& AliasName,
		FGraphContext& Context, const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		FString ClassPath;
		TSharedPtr<FJsonObject> TargetJson;
		if (!GetString(CastJson, TEXT("classPath"), ClassPath) || !GetObject(CastJson, TEXT("target"), TargetJson))
		{
			Error = TEXT("A dynamic cast is missing its exact target class or source expression.");
			return nullptr;
		}
		UClass* TargetClass = ResolveClassPath(ClassPath, Specs, Blueprints);
		if (!IsExactClassForDescriptorPath(TargetClass, ClassPath, Blueprints))
		{
			Error = FString::Printf(TEXT("Dynamic cast class '%s' did not resolve exactly."), *ClassPath);
			return nullptr;
		}
		UEdGraphPin* Source = BuildExpression(TargetJson, Context, Specs, Blueprints, Error);
		if (Source == nullptr) return nullptr;
		UK2Node_DynamicCast* CastNode = NewNode<UK2Node_DynamicCast>(Context.Graph, Context.NodeIndex++);
		CastNode->TargetType = TargetClass;
		CastNode->AllocateDefaultPins();
		CastNode->SetPurity(true);
		if (!Connect(Source, CastNode->GetCastSourcePin(), Error)) return nullptr;
		Context.CastNodes.Add(AliasName, CastNode);
		return CastNode->GetCastResultPin();
	}

	UEdGraphPin* BuildExpression(const TSharedPtr<FJsonObject>& Expr, FGraphContext& Context,
		const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		FString Op;
		if (!GetString(Expr, TEXT("op"), Op))
		{
			Error = TEXT("An expression has no operation tag.");
			return nullptr;
		}
		if (Op == TEXT("none")) return nullptr;
		if (Op == TEXT("self"))
		{
			UK2Node_Self* Self = NewNode<UK2Node_Self>(Context.Graph, Context.NodeIndex++);
			Self->AllocateDefaultPins();
			return Self->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Output);
		}
		if (Op == TEXT("local"))
		{
			FString Name;
			if (!GetPinExpressionName(Expr, Name)) { Error = TEXT("A local expression has no exact name."); return nullptr; }
			if (UEdGraphPin** Alias = Context.Aliases.Find(Name)) return *Alias;
			if (UEdGraphPin** Parameter = Context.Parameters.Find(Name)) return *Parameter;
			Error = FString::Printf(TEXT("Local or parameter '%s' has no source-backed value in the current graph."), *Name);
			return nullptr;
		}
		if (Op == TEXT("member"))
		{
			TSharedPtr<FJsonObject> BaseJson;
			FString Name;
			if (!GetObject(Expr, TEXT("base"), BaseJson) || !GetString(Expr, TEXT("name"), Name))
			{
				Error = TEXT("A member expression is missing its exact base or field name.");
				return nullptr;
			}
			UEdGraphPin* Base = BuildExpression(BaseJson, Context, Specs, Blueprints, Error);
			if (Base == nullptr) return nullptr;
			UClass* BaseClass = Cast<UClass>(Base->PinType.PinSubCategoryObject.Get());
			FProperty* Property = BaseClass ? FindFProperty<FProperty>(BaseClass, FName(*Name)) : nullptr;
			if (Property == nullptr)
			{
				Error = FString::Printf(TEXT("Object member '%s' was not found on the exact reflected base class."), *Name);
				return nullptr;
			}
			UK2Node_VariableGet* GetNode = NewNode<UK2Node_VariableGet>(Context.Graph, Context.NodeIndex++);
			GetNode->SetFromProperty(Property, false, Property->GetOwnerClass());
			GetNode->AllocateDefaultPins();
			if (!Connect(Base, GetNode->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input), Error)) return nullptr;
			UEdGraphPin* Output = GetNode->FindPin(FName(*Name), EGPD_Output);
			if (Output == nullptr) Error = FString::Printf(TEXT("Member getter '%s' did not expose its source-named output pin."), *Name);
			return Output;
		}
		if (Op == TEXT("struct_member"))
		{
			TSharedPtr<FJsonObject> BaseJson;
			FString Name;
			if (!GetObject(Expr, TEXT("base"), BaseJson) || !GetString(Expr, TEXT("name"), Name))
			{
				Error = TEXT("A struct member expression is missing its exact base or field name.");
				return nullptr;
			}
			UEdGraphPin* Base = BuildExpression(BaseJson, Context, Specs, Blueprints, Error);
			UScriptStruct* StructType = Base ? Cast<UScriptStruct>(Base->PinType.PinSubCategoryObject.Get()) : nullptr;
			if (StructType == nullptr)
			{
				Error = TEXT("A struct-member break expression has no exact reflected UScriptStruct base.");
				return nullptr;
			}
			UK2Node_BreakStruct* Break = NewNode<UK2Node_BreakStruct>(Context.Graph, Context.NodeIndex++);
			Break->StructType = StructType;
			Break->AllocateDefaultPins();
			UEdGraphPin* Input = Break->FindPin(StructType->GetFName(), EGPD_Input);
			if (!Connect(Base, Input, Error)) return nullptr;
			UEdGraphPin* Output = Break->FindPin(FName(*Name), EGPD_Output);
			if (Output == nullptr) Error = FString::Printf(TEXT("Struct field '%s' did not resolve to an exact break pin."), *Name);
			return Output;
		}
		if (Op == TEXT("call")) return BuildCallExpression(Expr, Context, Specs, Blueprints, Error);
		if (Op == TEXT("dynamic_cast"))
		{
			FString Alias;
			GetString(Expr, TEXT("resultName"), Alias);
			if (Alias.IsEmpty()) { Error = TEXT("A nested dynamic cast has no explicit result alias."); return nullptr; }
			return BuildDynamicCast(Expr, Alias, Context, Specs, Blueprints, Error);
		}
		if (Op == TEXT("primitive_cast"))
		{
			FString Conversion;
			TSharedPtr<FJsonObject> Target;
			FString TargetName;
			if (!GetString(Expr, TEXT("conversionType"), Conversion) || Conversion != TEXT("ObjectToBool") ||
				!GetObject(Expr, TEXT("target"), Target) || !GetString(Target, TEXT("name"), TargetName))
			{
				Error = TEXT("Only the evidence-confirmed ObjectToBool result of a pure dynamic cast is supported.");
				return nullptr;
			}
			UK2Node_DynamicCast* const* Cast = Context.CastNodes.Find(TargetName);
			if (Cast == nullptr || *Cast == nullptr)
			{
				Error = FString::Printf(TEXT("ObjectToBool source '%s' is not backed by a preceding exact dynamic-cast node."), *TargetName);
				return nullptr;
			}
			return (*Cast)->GetBoolSuccessPin();
		}
		Error = FString::Printf(TEXT("Unsupported expression operation '%s'."), *Op);
		return nullptr;
	}

	bool BuildCallStatement(const TSharedPtr<FJsonObject>& Statement, FGraphContext& Context,
		const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		FString OwnerPath;
		FString Name;
		if (!GetString(Statement, TEXT("owner"), OwnerPath) || !GetString(Statement, TEXT("name"), Name))
		{
			Error = TEXT("A call statement lacks exact owner and function names.");
			return false;
		}
		if (OwnerPath == TEXT("/Script/Engine.KismetArrayLibrary") && Name == TEXT("Array_Get"))
		{
			UK2Node_GetArrayItem* ArrayGet = NewNode<UK2Node_GetArrayItem>(Context.Graph, Context.NodeIndex++);
			ArrayGet->AllocateDefaultPins();
			const TArray<TSharedPtr<FJsonValue>>* Arguments = nullptr;
			if (!GetArray(Statement, TEXT("args"), Arguments) && !GetArray(Statement, TEXT("parameters"), Arguments))
			{
				Error = TEXT("Array_Get is missing its serialized input parameter list.");
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Value : *Arguments)
			{
				TSharedPtr<FJsonObject> Arg;
				TSharedPtr<FJsonObject> Expr;
				int32 Position = INDEX_NONE;
				if (!GetObjectValue(Value, Arg) || !GetInt(Arg, TEXT("position"), Position) ||
					!GetObject(Arg, TEXT("expression"), Expr))
				{
					Error = TEXT("Array_Get has a malformed serialized input.");
					return false;
				}
				UEdGraphPin* Source = BuildExpression(Expr, Context, Specs, Blueprints, Error);
				UEdGraphPin* Target = Position == 0 ? ArrayGet->GetTargetArrayPin() :
					Position == 1 ? ArrayGet->GetIndexPin() : nullptr;
				if (Position > 1 || !Connect(Source, Target, Error)) return false;
			}
			const TArray<TSharedPtr<FJsonValue>>* OutBindings = nullptr;
			if (!GetArray(Statement, TEXT("out_bindings"), OutBindings))
			{
				Error = TEXT("Array_Get is missing its serialized output binding.");
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Value : *OutBindings)
			{
				TSharedPtr<FJsonObject> Binding;
				TSharedPtr<FJsonObject> Expr;
				FString LocalName;
				if (!GetObjectValue(Value, Binding) || !GetObject(Binding, TEXT("expression"), Expr) ||
					!GetPinExpressionName(Expr, LocalName) || !Expr->TryGetStringField(TEXT("op"), Name) || Name != TEXT("local"))
				{
					Error = TEXT("Array_Get result is not bound to an exact source local.");
					return false;
				}
				Context.Aliases.Add(LocalName, ArrayGet->GetResultPin());
			}
			return true;
		}

		UK2Node_CallFunction* Call = nullptr;
		if (!CreateCallNode(Statement, Context, Specs, Blueprints, Call, Error)) return false;
		const TArray<TSharedPtr<FJsonValue>>* OutBindings = nullptr;
		if (GetArray(Statement, TEXT("out_bindings"), OutBindings))
		{
			for (const TSharedPtr<FJsonValue>& Value : *OutBindings)
			{
				TSharedPtr<FJsonObject> Binding;
				TSharedPtr<FJsonObject> Expr;
				FString LocalName;
				FString ParameterName;
				if (!GetObjectValue(Value, Binding) || !GetObject(Binding, TEXT("expression"), Expr) ||
					!GetPinExpressionName(Expr, LocalName) || !GetString(Binding, TEXT("parameter"), ParameterName) ||
					!Expr->TryGetStringField(TEXT("op"), Name) || Name != TEXT("local"))
				{
					Error = TEXT("A call output is not bound to an exact source local.");
					return false;
				}
				UEdGraphPin* Output = Call->FindPin(FName(*ParameterName), EGPD_Output);
				if (Output == nullptr)
				{
					Error = FString::Printf(TEXT("Call '%s' has no reflected output pin named '%s'."), *Call->GetTargetFunction()->GetName(), *ParameterName);
					return false;
				}
				Context.Aliases.Add(LocalName, Output);
			}
		}
		return true;
	}

	FProperty* FindBlueprintPropertyForGraph(UBlueprint* Blueprint, FName PropertyName)
	{
		if (Blueprint == nullptr) return nullptr;
		if (Blueprint->GeneratedClass != nullptr)
		{
			if (FProperty* Property = FindFProperty<FProperty>(Blueprint->GeneratedClass, PropertyName)) return Property;
		}
		return Blueprint->SkeletonGeneratedClass
			? FindFProperty<FProperty>(Blueprint->SkeletonGeneratedClass, PropertyName)
			: nullptr;
	}

	bool BuildAssignment(const TSharedPtr<FJsonObject>& Statement, FGraphContext& Context,
		const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		TSharedPtr<FJsonObject> Target;
		TSharedPtr<FJsonObject> Value;
		FString Op;
		FString TargetOp;
		FString TargetName;
		if (!GetString(Statement, TEXT("op"), Op) || !GetObject(Statement, TEXT("target"), Target) ||
			!GetObject(Statement, TEXT("value"), Value) || !GetString(Target, TEXT("op"), TargetOp))
		{
			Error = TEXT("An assignment is missing its exact target or value expression.");
			return false;
		}
		if (TargetOp == TEXT("local"))
		{
			if (!GetString(Target, TEXT("name"), TargetName))
			{
				Error = TEXT("A local assignment target has no exact name.");
				return false;
			}
			FString Direction;
			GetString(Target, TEXT("direction"), Direction);
			if (Direction == TEXT("out"))
			{
				if (Context.Result == nullptr)
				{
					Error = FString::Printf(TEXT("Out parameter '%s' has no function-result node."), *TargetName);
					return false;
				}
				UEdGraphPin* Output = Context.Result->FindPin(FName(*TargetName), EGPD_Input);
				UEdGraphPin* Source = BuildExpression(Value, Context, Specs, Blueprints, Error);
				return Output != nullptr && Source != nullptr && Connect(Source, Output, Error);
			}
			FString ValueOp;
			if (!GetString(Value, TEXT("op"), ValueOp))
			{
				Error = TEXT("A local assignment value has no operation tag.");
				return false;
			}
			if (ValueOp == TEXT("dynamic_cast"))
			{
				UEdGraphPin* Result = BuildDynamicCast(Value, TargetName, Context, Specs, Blueprints, Error);
				if (Result == nullptr) return false;
				Context.Aliases.Add(TargetName, Result);
				return true;
			}
			if (ValueOp == TEXT("primitive_cast"))
			{
				UEdGraphPin* Result = BuildExpression(Value, Context, Specs, Blueprints, Error);
				if (Result == nullptr) return false;
				Context.Aliases.Add(TargetName, Result);
				return true;
			}
			UEdGraphPin* Result = BuildExpression(Value, Context, Specs, Blueprints, Error);
			if (Result == nullptr) return false;
			Context.Aliases.Add(TargetName, Result);
			return true;
		}
		if (TargetOp != TEXT("member"))
		{
			Error = FString::Printf(TEXT("Assignment target operation '%s' is unsupported."), *TargetOp);
			return false;
		}
		TSharedPtr<FJsonObject> Base;
		FString FieldName;
		FString BaseOp;
		if (!GetObject(Target, TEXT("base"), Base) || !GetString(Target, TEXT("name"), FieldName) ||
			!GetString(Base, TEXT("op"), BaseOp) || BaseOp != TEXT("self"))
		{
			Error = TEXT("Only source-confirmed assignment to a direct self member is supported.");
			return false;
		}
		FProperty* Property = FindBlueprintPropertyForGraph(Context.Blueprint, FName(*FieldName));
		if (Property == nullptr)
		{
			Error = FString::Printf(TEXT("Self assignment property '%s' is missing from the generated class."), *FieldName);
			return false;
		}
		UK2Node_VariableSet* SetNode = NewNode<UK2Node_VariableSet>(Context.Graph, Context.NodeIndex++);
		SetNode->SetFromProperty(Property, true, Context.Blueprint->GeneratedClass);
		SetNode->AllocateDefaultPins();
		UEdGraphPin* ExecIn = SetNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
		UEdGraphPin* ExecOut = SetNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
		UEdGraphPin* ValueInput = SetNode->FindPin(FName(*FieldName), EGPD_Input);
		UEdGraphPin* ValueOutput = BuildExpression(Value, Context, Specs, Blueprints, Error);
		if (!Connect(Context.LastExec, ExecIn, Error) || !Connect(ValueOutput, ValueInput, Error)) return false;
		Context.LastExec = ExecOut;
		return true;
	}

	bool BuildFunctionBody(const FStartupBlueprint& Spec, const FStartupFunction& Function, UBlueprint* Blueprint,
		const TArray<FStartupBlueprint>& Specs, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		UEdGraph* Graph = nullptr;
		for (UEdGraph* Candidate : Blueprint->FunctionGraphs)
		{
			if (Candidate && Candidate->GetName() == Function.Name) { Graph = Candidate; break; }
		}
		if (Graph == nullptr)
		{
			Error = FString::Printf(TEXT("Function graph '%s.%s' was not created from the source signature."), *Spec.AssetName, *Function.Name);
			return false;
		}
		FGraphContext Context;
		Context.Blueprint = Blueprint;
		Context.Graph = Graph;
		TArray<UK2Node_FunctionEntry*> Entries;
		Graph->GetNodesOfClass(Entries);
		if (Entries.Num() != 1)
		{
			Error = FString::Printf(TEXT("Function graph '%s' has %d entry nodes; exactly one is required."), *Function.Name, Entries.Num());
			return false;
		}
		Context.Entry = Entries[0];
		Context.LastExec = Context.Entry->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
		TArray<UK2Node_FunctionResult*> Results;
		Graph->GetNodesOfClass(Results);
		if (Results.Num() > 1)
		{
			Error = FString::Printf(TEXT("Function graph '%s' has multiple result nodes."), *Function.Name);
			return false;
		}
		if (Results.Num() == 1) Context.Result = Results[0];

		for (const TSharedPtr<FJsonObject>& Param : Function.Params)
		{
			FString Name;
			FString Direction;
			TSharedPtr<FJsonObject> TypeJson;
			FTypeShape Shape;
			FEdGraphPinType PinType;
			if (!GetString(Param, TEXT("name"), Name) || !GetString(Param, TEXT("direction"), Direction) ||
				!ParseTypedRowShape(Param, Shape, Error) ||
				!BuildPinType(Shape, Blueprints, PinType, Error))
			{
				return false;
			}
			if (Direction == TEXT("output"))
			{
				if (Context.Result == nullptr || Context.Result->FindPin(FName(*Name), EGPD_Input) == nullptr)
				{
					Error = FString::Printf(TEXT("Source out parameter '%s' has no matching function-result input pin."), *Name);
					return false;
				}
			}
			else
			{
				UEdGraphPin* Pin = Context.Entry->FindPin(FName(*Name), EGPD_Output);
				if (Pin == nullptr)
				{
					Error = FString::Printf(TEXT("Source input parameter '%s' has no matching function-entry output pin."), *Name);
					return false;
				}
				Context.Parameters.Add(Name, Pin);
			}
		}

		for (const TSharedPtr<FJsonValue>& Value : Function.Statements)
		{
			TSharedPtr<FJsonObject> Statement;
			FString Op;
			if (!GetObjectValue(Value, Statement) || !GetString(Statement, TEXT("op"), Op))
			{
				Error = TEXT("A source statement is malformed.");
				return false;
			}
			if (Op == TEXT("call"))
			{
				if (!BuildCallStatement(Statement, Context, Specs, Blueprints, Error)) return false;
			}
			else if (Op == TEXT("assign") || Op == TEXT("assign_object"))
			{
				if (!BuildAssignment(Statement, Context, Specs, Blueprints, Error)) return false;
			}
			else if (Op == TEXT("return"))
			{
				// The serialized source has a value-less return; graph completion is implicit.
				TSharedPtr<FJsonObject> ReturnValue;
				if (!GetObject(Statement, TEXT("value"), ReturnValue) ||
					!GetString(ReturnValue, TEXT("op"), Op) || Op != TEXT("none"))
				{
					Error = FString::Printf(TEXT("Function '%s' has a non-empty return expression outside this batch's confirmed graph subset."), *Function.Name);
					return false;
				}
			}
			else
			{
				Error = FString::Printf(TEXT("Unsupported source statement '%s' in '%s.%s'."), *Op, *Spec.AssetName, *Function.Name);
				return false;
			}
		}
		if (Context.Result != nullptr)
		{
			for (const TSharedPtr<FJsonObject>& Param : Function.Params)
			{
				FString Direction;
				FString Name;
				GetString(Param, TEXT("direction"), Direction);
				GetString(Param, TEXT("name"), Name);
				if (Direction == TEXT("output"))
				{
					UEdGraphPin* Output = Context.Result->FindPin(FName(*Name), EGPD_Input);
					if (Output == nullptr || Output->LinkedTo.Num() == 0)
					{
						Error = FString::Printf(TEXT("Source out parameter '%s' has no connected value in the restored graph."), *Name);
						return false;
					}
				}
			}
		}
		UMetaData* Metadata = Graph->GetOutermost()->GetMetaData();
		Metadata->SetValue(Graph, TEXT("VotV.ExecutionTopology"), TEXT("bytecode_order_only"));
		Metadata->SetValue(Graph, TEXT("VotV.SourceGraphCompleteness"), TEXT("source_complete"));
		Metadata->SetValue(Graph, TEXT("VotV.EditorNodeLinksAndLayout"), TEXT("not present in cooked source evidence"));
		return true;
	}

	void SetBlueprintMetadata(const FStartupBlueprint& Spec, UBlueprint* Blueprint)
	{
		UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
		const TCHAR* RestoreStatus = Spec.GraphCompleteness == TEXT("declaration_only_incomplete")
			? TEXT("declaration_only_incomplete") : TEXT("partial_source_reconstruction");
		Metadata->SetValue(Blueprint, TEXT("VotV.RestoreStatus"), RestoreStatus);
		Metadata->SetValue(Blueprint, TEXT("VotV.AssetKind"), *Spec.AssetKind);
		Metadata->SetValue(Blueprint, TEXT("VotV.ImportPipeline"), TEXT("VotV.KismetBatchDescriptor.v1"));
		Metadata->SetValue(Blueprint, TEXT("VotV.SourceGraphCompleteness"), *Spec.GraphCompleteness);
		Metadata->SetValue(Blueprint, TEXT("VotV.OriginalClassFlags"), *Spec.ClassFlagsText);
		Metadata->SetValue(Blueprint, TEXT("VotV.OriginalPropertyCount"), *FString::FromInt(Spec.OriginalPropertyCount));
		Metadata->SetValue(Blueprint, TEXT("VotV.IncludedPropertyCount"), *FString::FromInt(Spec.Properties.Num()));
		Metadata->SetValue(Blueprint, TEXT("VotV.IncludedCompilerGeneratedPropertyCount"), *FString::FromInt(Spec.CompilerGeneratedPropertyCount));
		Metadata->SetValue(Blueprint, TEXT("VotV.SourceIncludedPropertyCount"), *FString::FromInt(Spec.SourceIncludedPropertyCount));
		Metadata->SetValue(Blueprint, TEXT("VotV.CompilerGeneratedPropertyNames"), *FString::Join(Spec.CompilerGeneratedPropertyNames, TEXT(",")));
		Metadata->SetValue(Blueprint, TEXT("VotV.OriginalFunctionCount"), *FString::FromInt(Spec.OriginalFunctionCount));
		Metadata->SetValue(Blueprint, TEXT("VotV.IncludedFunctionCount"), *FString::FromInt(Spec.Functions.Num()));
		FString IncludedFunctions;
		for (const FStartupFunction& Function : Spec.Functions)
		{
			if (!IncludedFunctions.IsEmpty()) IncludedFunctions += TEXT(",");
			IncludedFunctions += Function.Name;
		}
		Metadata->SetValue(Blueprint, TEXT("VotV.IncludedFunctionNames"), *IncludedFunctions);
		Metadata->SetValue(Blueprint, TEXT("VotV.SourcePropertyGuidState"), TEXT("serialized field ObjectGuid unavailable; generated editor variable GUIDs are not asserted as original"));
		Metadata->SetValue(Blueprint, TEXT("VotV.SourceFunctionGuidState"), TEXT("serialized function ObjectGuid unavailable; generated editor graph GUIDs are not asserted as original"));
		Metadata->SetValue(Blueprint, TEXT("VotV.SourceClassFlagsRestored"), TEXT("source flags retained as metadata; editor-generated class flags are not claimed identical"));
		if (Spec.CdoDefaults.IsValid())
		{
			int32 Serialized = 0;
			int32 Reflected = 0;
			int32 Omitted = 0;
			GetInt(Spec.CdoDefaults, TEXT("serializedFieldCount"), Serialized);
			GetInt(Spec.CdoDefaults, TEXT("reflectedPropertyCount"), Reflected);
			GetInt(Spec.CdoDefaults, TEXT("omittedPropertyCount"), Omitted);
			Metadata->SetValue(Blueprint, TEXT("VotV.CDOSerializedFieldCount"), *FString::FromInt(Serialized));
			Metadata->SetValue(Blueprint, TEXT("VotV.CDOReflectedPropertyCount"), *FString::FromInt(Reflected));
			Metadata->SetValue(Blueprint, TEXT("VotV.CDOUnknownOmittedPropertyCount"), *FString::FromInt(Omitted));
		}
		if (Blueprint->ParentClass && (Blueprint->ParentClass->IsChildOf(AActor::StaticClass()) ||
			Blueprint->ParentClass->IsChildOf(UActorComponent::StaticClass())))
		{
			Metadata->SetValue(Blueprint, TEXT("VotV.ActorComponentsAndSCS"), TEXT("unknown; no original component graph reconstructed"));
		}
	}

	bool ParseDescriptor(const FString& Filename, TArray<FStartupBlueprint>& OutSpecs, FString& Error)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *Filename))
		{
			Error = FString::Printf(TEXT("Could not read descriptor '%s'."), *Filename);
			return false;
		}
		TSharedPtr<FJsonObject> Root;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		int32 SchemaVersion = 0;
		FString Format;
		const TArray<TSharedPtr<FJsonValue>>* Blueprints = nullptr;
		if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid() ||
			!GetInt(Root, TEXT("schemaVersion"), SchemaVersion) || SchemaVersion != 1 ||
			!GetString(Root, TEXT("format"), Format) || Format != TEXT("VotV.StartupBlueprintsDescriptor.v1") ||
			!GetArray(Root, TEXT("blueprints"), Blueprints) || Blueprints->Num() == 0)
		{
			Error = TEXT("Descriptor format/schemaVersion is not VotV.StartupBlueprintsDescriptor.v1.");
			return false;
		}
		TSet<FString> ClassPaths;
		for (const TSharedPtr<FJsonValue>& Value : *Blueprints)
		{
			TSharedPtr<FJsonObject> Json;
			FStartupBlueprint Spec;
			if (!GetObjectValue(Value, Json) || !ParseBlueprint(Json, Spec, Error)) return false;
			if (ClassPaths.Contains(Spec.ClassPath))
			{
				Error = FString::Printf(TEXT("Duplicate Blueprint generated-class path '%s'."), *Spec.ClassPath);
				return false;
			}
			ClassPaths.Add(Spec.ClassPath);
			OutSpecs.Add(MoveTemp(Spec));
		}
		return true;
	}

	bool ParseBatchDescriptor(const FString& Filename, TArray<FStartupBlueprint>& OutSpecs,
		TSharedPtr<FJsonObject>& OutRoot, FString& Error)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *Filename))
		{
			Error = FString::Printf(TEXT("Could not read Kismet batch descriptor '%s'."), *Filename);
			return false;
		}
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		int32 SchemaVersion = 0;
		FString Format;
		const TArray<TSharedPtr<FJsonValue>>* Blueprints = nullptr;
		if (!FJsonSerializer::Deserialize(Reader, OutRoot) || !OutRoot.IsValid() ||
			!GetInt(OutRoot, TEXT("schemaVersion"), SchemaVersion) || SchemaVersion != 1 ||
			!GetString(OutRoot, TEXT("format"), Format) || Format != TEXT("VotV.KismetBatchDescriptor.v1") ||
			!GetArray(OutRoot, TEXT("blueprints"), Blueprints) || Blueprints->Num() == 0)
		{
			Error = TEXT("Descriptor format/schemaVersion is not VotV.KismetBatchDescriptor.v1.");
			return false;
		}

		TSet<FString> ClassPaths;
		TSet<FString> PackagePaths;
		int32 WorldCount = 0;
		for (int32 Index = 0; Index < Blueprints->Num(); ++Index)
		{
			TSharedPtr<FJsonObject> Json;
			FStartupBlueprint Spec;
			if (!GetObjectValue((*Blueprints)[Index], Json) || !Json.IsValid() ||
				!GetString(Json, TEXT("assetKind"), Spec.AssetKind) ||
				!ParseBlueprint(Json, Spec, Error))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("Batch blueprint record %d is malformed or lacks assetKind."), Index);
				return false;
			}
			Spec.EventGraph.Reset();
			Spec.References.Reset();
			if (!GetObject(Json, TEXT("references"), Spec.References))
			{
				Error = FString::Printf(TEXT("Batch asset '%s' lacks its dependency references object."), *Spec.AssetName);
				return false;
			}
			if (Json->HasField(TEXT("eventGraph")) && !GetObject(Json, TEXT("eventGraph"), Spec.EventGraph))
			{
				Error = FString::Printf(TEXT("Batch asset '%s' eventGraph must be an object."), *Spec.AssetName);
				return false;
			}
			if (Json->HasField(TEXT("references")) && !GetObject(Json, TEXT("references"), Spec.References))
			{
				Error = FString::Printf(TEXT("Batch asset '%s' references must be an object."), *Spec.AssetName);
				return false;
			}
			if (Spec.AssetKind == TEXT("World"))
			{
				++WorldCount;
				TSharedPtr<FJsonObject> RootObject;
				TSharedPtr<FJsonObject> LevelScript;
				FString RootName;
				FString RootObjectPath;
				FString RootSourceClassPath;
				FString RootExportClassPath;
				FString LevelScriptClassPath;
				FString LevelScriptGeneratedClassPath;
				int32 ExportIndex = 0;
				if (!GetObject(Json, TEXT("sourceRootObject"), RootObject) ||
					!GetInt(RootObject, TEXT("exportIndex"), ExportIndex) || ExportIndex <= 0 ||
					!GetString(RootObject, TEXT("objectName"), RootName) || RootName != TEXT("preLoad") ||
					!GetString(RootObject, TEXT("objectPath"), RootObjectPath) || RootObjectPath != Spec.ObjectPath ||
					!GetString(RootObject, TEXT("sourceClassPath"), RootSourceClassPath) || RootSourceClassPath != TEXT("/Script/Engine.World") ||
					!GetString(RootObject, TEXT("exportClassPath"), RootExportClassPath) || RootExportClassPath != TEXT("/Script/Engine.World") ||
					!GetObject(Json, TEXT("levelScriptBlueprint"), LevelScript) ||
					!GetString(LevelScript, TEXT("classPath"), LevelScriptClassPath) || LevelScriptClassPath != Spec.ClassPath ||
					!GetString(LevelScript, TEXT("generatedClassPath"), LevelScriptGeneratedClassPath) || LevelScriptGeneratedClassPath != Spec.ClassPath ||
					!Spec.EventGraph.IsValid())
				{
					Error = TEXT("preLoad World record lacks its exact source-root export or LevelScript Blueprint identity.");
					return false;
				}
			}
			else if (Spec.AssetKind != TEXT("Blueprint"))
			{
				Error = FString::Printf(TEXT("Unsupported batch assetKind '%s' for '%s'."), *Spec.AssetKind, *Spec.AssetName);
				return false;
			}
			if (ClassPaths.Contains(Spec.ClassPath) || PackagePaths.Contains(Spec.PackagePath))
			{
				Error = FString::Printf(TEXT("Batch descriptor repeats class or package path for '%s'."), *Spec.AssetName);
				return false;
			}
			ClassPaths.Add(Spec.ClassPath);
			PackagePaths.Add(Spec.PackagePath);
			OutSpecs.Add(MoveTemp(Spec));
		}
		if (WorldCount != 1)
		{
			Error = FString::Printf(TEXT("Kismet batch must contain exactly one source-confirmed World record; found %d."), WorldCount);
			return false;
		}
		return true;
	}

	bool BuildTopologicalOrder(const TArray<FStartupBlueprint>& Specs, TArray<int32>& OutOrder, FString& Error)
	{
		TSet<int32> Added;
		while (OutOrder.Num() < Specs.Num())
		{
			bool bProgress = false;
			for (int32 Index = 0; Index < Specs.Num(); ++Index)
			{
				if (Added.Contains(Index)) continue;
				const FStartupBlueprint& Spec = Specs[Index];
				int32 ParentIndex = INDEX_NONE;
				for (int32 Other = 0; Other < Specs.Num(); ++Other)
				{
					if (Specs[Other].ClassPath == Spec.SuperPath) { ParentIndex = Other; break; }
				}
				if (ParentIndex != INDEX_NONE && !Added.Contains(ParentIndex)) continue;
				if (ParentIndex == INDEX_NONE && LoadObject<UClass>(nullptr, *Spec.SuperPath) == nullptr)
				{
					Error = FString::Printf(TEXT("Blueprint parent class '%s' is not in the descriptor and cannot be loaded."), *Spec.SuperPath);
					return false;
				}
				OutOrder.Add(Index);
				Added.Add(Index);
				bProgress = true;
			}
			if (!bProgress)
			{
				Error = TEXT("Blueprint superclass dependencies contain a cycle.");
				return false;
			}
		}
		return true;
	}

	FString PackageFilename(const FStartupBlueprint& Spec)
	{
		const FString& Extension = Spec.AssetKind == TEXT("World")
			? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();
		return FPackageName::LongPackageNameToFilename(Spec.PackagePath, Extension);
	}

	bool HasExactGeneratedClassIdentity(const UBlueprint* Blueprint, const FStartupBlueprint& Spec)
	{
		if (Blueprint == nullptr || Blueprint->GeneratedClass == nullptr)
		{
			return false;
		}

		UClass* GeneratedClass = Blueprint->GeneratedClass;
		if (Spec.AssetKind != TEXT("World"))
		{
			return GeneratedClass->GetPathName() == Spec.ClassPath;
		}

		return GeneratedClass->GetOutermost() != nullptr &&
			GeneratedClass->GetOutermost()->GetName() == Spec.PackagePath &&
			GeneratedClass->GetName() == FPackageName::ObjectPathToObjectName(Spec.ClassPath) &&
			GeneratedClass->ClassGeneratedBy == Blueprint;
	}

	bool HasExactBlueprintIdentity(const UBlueprint* Blueprint, const FStartupBlueprint& Spec)
	{
		if (Blueprint == nullptr || Blueprint->GetOutermost() == nullptr ||
			Blueprint->GetOutermost()->GetName() != Spec.PackagePath ||
			Blueprint->GetName() != Spec.AssetName || !HasExactGeneratedClassIdentity(Blueprint, Spec))
		{
			return false;
		}

		if (Spec.AssetKind != TEXT("World"))
		{
			return Blueprint->GetPathName() == Spec.BlueprintAssetPath;
		}

		const ULevelScriptBlueprint* LevelScript = Cast<ULevelScriptBlueprint>(Blueprint);
		const ULevel* Level = LevelScript ? Cast<ULevel>(LevelScript->GetOuter()) : nullptr;
		const UWorld* World = Level ? Cast<UWorld>(Level->GetOuter()) : nullptr;
		return LevelScript != nullptr && Level != nullptr && World != nullptr &&
			World->GetPathName() == Spec.ObjectPath && World->GetOutermost()->GetName() == Spec.PackagePath &&
			World->GetName() == Spec.AssetName && World->PersistentLevel == Level &&
			Level->LevelScriptBlueprint == LevelScript;
	}

	bool CheckAssetPaths(const TArray<FStartupBlueprint>& Specs, bool bVerifyOnly, FString& Error)
	{
		for (const FStartupBlueprint& Spec : Specs)
		{
			const FString Filename = PackageFilename(Spec);
			if (bVerifyOnly)
			{
				if (!FPaths::FileExists(Filename))
				{
					Error = FString::Printf(TEXT("VerifyOnly could not find saved Blueprint package '%s'."), *Filename);
					return false;
				}
			}
			else if (FPaths::FileExists(Filename) || FindPackage(nullptr, *Spec.PackagePath) != nullptr)
			{
				Error = FString::Printf(TEXT("Target package '%s' already exists; importer refuses to overwrite it."), *Spec.PackagePath);
				return false;
			}
		}
		return true;
	}

	bool IsGeneratedByThisImporter(const UBlueprint* Blueprint, const FStartupBlueprint& Spec)
	{
		if (Blueprint == nullptr || Blueprint->GetOutermost() == nullptr)
		{
			return false;
		}
		UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
		const FString& RestoreStatus = Metadata->GetValue(Blueprint, TEXT("VotV.RestoreStatus"));
		const FString& ImportPipeline = Metadata->GetValue(Blueprint, TEXT("VotV.ImportPipeline"));
		const FString& AssetKind = Metadata->GetValue(Blueprint, TEXT("VotV.AssetKind"));
		const FString& SourceCompleteness = Metadata->GetValue(Blueprint, TEXT("VotV.SourceGraphCompleteness"));
		const FString& OriginalFunctionCount = Metadata->GetValue(Blueprint, TEXT("VotV.OriginalFunctionCount"));
		const FString& OriginalPropertyCount = Metadata->GetValue(Blueprint, TEXT("VotV.OriginalPropertyCount"));
		const FString& IncludedFunctionCount = Metadata->GetValue(Blueprint, TEXT("VotV.IncludedFunctionCount"));
		const FString& IncludedPropertyCount = Metadata->GetValue(Blueprint, TEXT("VotV.IncludedPropertyCount"));
		const FString& IncludedCompilerGeneratedPropertyCount = Metadata->GetValue(Blueprint, TEXT("VotV.IncludedCompilerGeneratedPropertyCount"));
		const FString& SourceIncludedPropertyCount = Metadata->GetValue(Blueprint, TEXT("VotV.SourceIncludedPropertyCount"));
		const FString& CompilerGeneratedPropertyNames = Metadata->GetValue(Blueprint, TEXT("VotV.CompilerGeneratedPropertyNames"));
		const FString ExpectedCompilerGeneratedPropertyNames = FString::Join(Spec.CompilerGeneratedPropertyNames, TEXT(","));
		FString IncludedFunctionNames;
		for (const FStartupFunction& Function : Spec.Functions)
		{
			if (!IncludedFunctionNames.IsEmpty()) IncludedFunctionNames += TEXT(",");
			IncludedFunctionNames += Function.Name;
		}
		const FString& SavedFunctionNames = Metadata->GetValue(Blueprint, TEXT("VotV.IncludedFunctionNames"));
		return HasExactBlueprintIdentity(Blueprint, Spec) &&
			ImportPipeline == TEXT("VotV.KismetBatchDescriptor.v1") && AssetKind == Spec.AssetKind &&
			(RestoreStatus == TEXT("partial_source_reconstruction") ||
			RestoreStatus == TEXT("declaration_only_incomplete")) &&
			SourceCompleteness == Spec.GraphCompleteness &&
			OriginalFunctionCount == FString::FromInt(Spec.OriginalFunctionCount) &&
			OriginalPropertyCount == FString::FromInt(Spec.OriginalPropertyCount) &&
			IncludedFunctionCount == FString::FromInt(Spec.Functions.Num()) &&
			IncludedPropertyCount == FString::FromInt(Spec.Properties.Num()) &&
			IncludedCompilerGeneratedPropertyCount == FString::FromInt(Spec.CompilerGeneratedPropertyCount) &&
			SourceIncludedPropertyCount == FString::FromInt(Spec.SourceIncludedPropertyCount) &&
			CompilerGeneratedPropertyNames == ExpectedCompilerGeneratedPropertyNames &&
			SavedFunctionNames == IncludedFunctionNames;
	}

	bool LoadExistingPreLoadWorld(UWorld*& OutWorld, UBlueprint*& OutLevelScript, FString& Error)
	{
		OutWorld = nullptr;
		OutLevelScript = nullptr;
		const FString PackagePath = TEXT("/Game/maps/preLoad");
		if (!FPackageName::DoesPackageExist(PackagePath))
		{
			Error = FString::Printf(TEXT("Map package '%s' does not exist."), *PackagePath);
			return false;
		}
		const FName PackageName(*PackagePath);
		UWorld::WorldTypePreLoadMap.FindOrAdd(PackageName) = EWorldType::Editor;
		UPackage* Package = LoadPackage(nullptr, *PackagePath, LOAD_None);
		UWorld::WorldTypePreLoadMap.Remove(PackageName);
		OutWorld = Package ? UWorld::FindWorldInPackage(Package) : nullptr;
		if (OutWorld == nullptr || OutWorld->GetName() != TEXT("preLoad") ||
			OutWorld->GetOutermost()->GetName() != PackagePath || OutWorld->PersistentLevel == nullptr)
		{
			Error = FString::Printf(TEXT("Could not resolve the exact existing map %s.preLoad."), *PackagePath);
			return false;
		}
		OutLevelScript = OutWorld->PersistentLevel->LevelScriptBlueprint;
		if (OutLevelScript == nullptr || OutLevelScript->GetOutermost()->GetName() != PackagePath ||
			OutLevelScript->GetName() != TEXT("preLoad") || Cast<ULevelScriptBlueprint>(OutLevelScript) == nullptr ||
			OutWorld->PersistentLevel->GetLevelScriptBlueprint(true) != OutLevelScript)
		{
			Error = TEXT("Existing preLoad map has no already-serialized LevelScript Blueprint embedded in its persistent level.");
			return false;
		}
		return true;
	}

	bool CheckBatchAssetPaths(const TArray<FStartupBlueprint>& Specs, bool bVerifyOnly,
		bool bUpdateExisting, TArray<FString>& OutIssues)
	{
		for (const FStartupBlueprint& Spec : Specs)
		{
			const FString Filename = PackageFilename(Spec);
			const bool bExists = FPaths::FileExists(Filename) || FPackageName::DoesPackageExist(Spec.PackagePath) ||
				FindPackage(nullptr, *Spec.PackagePath) != nullptr;
			if (bVerifyOnly)
			{
				if (!FPaths::FileExists(Filename))
				{
					OutIssues.Add(FString::Printf(TEXT("VerifyOnly requires the saved package file '%s' on disk."), *Filename));
				}
				continue;
			}
			if (!bExists)
			{
				continue;
			}
			if (!bUpdateExisting)
			{
				UE_LOG(LogTemp, Warning, TEXT("Package '%s' already exists; updating."), *Spec.PackagePath);
			}
			if (Spec.AssetKind == TEXT("World"))
			{
				UWorld* World = nullptr;
				UBlueprint* LevelScript = nullptr;
				FString LoadError;
				if (!LoadExistingPreLoadWorld(World, LevelScript, LoadError))
				{
					UE_LOG(LogTemp, Warning, TEXT("Existing World package '%s' load warning: %s"), *Spec.PackagePath, *LoadError);
				}
			}
			else
			{
				UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, *Spec.BlueprintAssetPath);
				if (Blueprint == nullptr || Blueprint->GetPathName() != Spec.BlueprintAssetPath)
				{
					UE_LOG(LogTemp, Warning, TEXT("Existing package '%s' will be recreated."), *Spec.PackagePath);
				}
			}
		}
		return OutIssues.Num() == 0;
	}

	bool CanResolveBatchShape(const FTypeShape& Shape, const TSet<FString>& BatchClassPaths,
		const TSet<FString>& BatchDelegateSignaturePaths, FString& Error)
	{
		if (Shape.Kind == TEXT("array"))
		{
			return Shape.Inner.IsValid() && CanResolveBatchShape(*Shape.Inner, BatchClassPaths, BatchDelegateSignaturePaths, Error);
		}
		if (Shape.Kind == TEXT("map"))
		{
			return Shape.Key.IsValid() && Shape.Value.IsValid() &&
				CanResolveBatchShape(*Shape.Key, BatchClassPaths, BatchDelegateSignaturePaths, Error) &&
				CanResolveBatchShape(*Shape.Value, BatchClassPaths, BatchDelegateSignaturePaths, Error);
		}
		if (Shape.Kind == TEXT("object"))
		{
			if (BatchClassPaths.Contains(Shape.ObjectPath)) return true;
			UClass* Class = LoadObject<UClass>(nullptr, *Shape.ObjectPath);
			if (Class && Class->GetPathName() == Shape.ObjectPath) return true;
			Error = FString::Printf(TEXT("Object/class type '%s' is not in the batch or loadable from Content/native classes."), *Shape.ObjectPath);
			return false;
		}
		if (Shape.Kind == TEXT("interface"))
		{
			UClass* Interface = LoadObject<UClass>(nullptr, *Shape.ObjectPath);
			if (Interface && Interface->GetPathName() == Shape.ObjectPath && Interface->HasAnyClassFlags(CLASS_Interface)) return true;
			Error = FString::Printf(TEXT("Interface type '%s' is not loadable as an exact reflected interface class."), *Shape.ObjectPath);
			return false;
		}
		if (Shape.Kind == TEXT("struct"))
		{
			UScriptStruct* Struct = LoadObject<UScriptStruct>(nullptr, *Shape.ObjectPath);
			if (Struct && Struct->GetPathName() == Shape.ObjectPath) return true;
			Error = FString::Printf(TEXT("Struct type '%s' is not loadable from Content/native classes."), *Shape.ObjectPath);
			return false;
		}
		if (Shape.Kind == TEXT("enum"))
		{
			UEnum* Enum = LoadObject<UEnum>(nullptr, *Shape.ObjectPath);
			if (Enum && Enum->GetPathName() == Shape.ObjectPath) return true;
			Error = FString::Printf(TEXT("Enum type '%s' is not loadable from Content/native classes."), *Shape.ObjectPath);
			return false;
		}
		if (Shape.Kind == TEXT("class"))
		{
			UClass* MetaClass = LoadObject<UClass>(nullptr, *Shape.MetaClass);
			if (MetaClass && MetaClass->GetPathName() == Shape.MetaClass) return true;
			Error = FString::Printf(TEXT("Class meta type '%s' is not loadable from native classes."), *Shape.MetaClass);
			return false;
		}
		if (Shape.Kind == TEXT("delegate"))
		{
			if (!IsSupportedDelegateSourceType(Shape.SourceType))
			{
				Error = FString::Printf(TEXT("Delegate source property kind '%s' has no confirmed Blueprint pin declaration API."), *Shape.SourceType);
				return false;
			}
			if (Shape.SignatureFunction.StartsWith(TEXT("/Script/")) || Shape.SignatureFunction.StartsWith(TEXT("/Game/")))
			{
				UFunction* Signature = LoadObject<UFunction>(nullptr, *Shape.SignatureFunction);
				if (Signature && Signature->GetPathName() == Shape.SignatureFunction) return true;
			}
			else if (BatchDelegateSignaturePaths.Contains(Shape.SignatureFunction))
			{
				return true;
			}
			Error = FString::Printf(TEXT("Exact delegate signature function '%s' is neither loadable nor represented by a batch delegate-signature declaration."),
				*Shape.SignatureFunction);
			return false;
		}
		return true;
	}

	void AddBatchIssue(TArray<FString>& Issues, const FString& Context, const FString& Detail)
	{
		const FString Issue = Context.IsEmpty() ? Detail : FString::Printf(TEXT("%s: %s"), *Context, *Detail);
		Issues.AddUnique(Issue);
	}

	struct FObjectConstantBlocker
	{
		FString PackagePath;
		FString ClassName;
		FString ClassPath;
		FString Reason;
		int32 Occurrences = 0;
		TSet<FString> ObjectPaths;
	};

	struct FObjectConstantScan
	{
		int32 ObjectConstantOccurrences = 0;
		int32 UnresolvedReferenceOccurrences = 0;
		int32 TypedNullFallbackOccurrences = 0;
		TMap<FString, FObjectConstantBlocker> Blockers;
		TMap<FString, FObjectConstantBlocker> TypedNullFallbacks;
	};

	bool AddDescriptorPackageRecords(const TSharedPtr<FJsonObject>& Descriptor, const TCHAR* ArrayField,
		TSet<FString>& OutPackagePaths, TArray<FString>& OutIssues, const FString& Context)
	{
		const TArray<TSharedPtr<FJsonValue>>* Records = nullptr;
		if (!GetArray(Descriptor, ArrayField, Records))
		{
			AddBatchIssue(OutIssues, Context, FString::Printf(TEXT("exact source descriptor is missing its '%s' array."), ArrayField));
			return false;
		}
		for (int32 Index = 0; Index < Records->Num(); ++Index)
		{
			TSharedPtr<FJsonObject> Record;
			FString PackagePath;
			if (!GetObjectValue((*Records)[Index], Record) || !GetString(Record, TEXT("packagePath"), PackagePath) ||
				!PackagePath.StartsWith(TEXT("/Game/")))
			{
				AddBatchIssue(OutIssues, Context, FString::Printf(TEXT("source package record %d in '%s' has no exact /Game packagePath."), Index, ArrayField));
				return false;
			}
			OutPackagePaths.Add(PackagePath);
		}
		return true;
	}

	bool LoadPreflightJson(const FString& Filename, TSharedPtr<FJsonObject>& OutRoot)
	{
		FString JsonText;
		if (!FFileHelper::LoadFileToString(JsonText, *Filename)) return false;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
		return FJsonSerializer::Deserialize(Reader, OutRoot) && OutRoot.IsValid();
	}

	void BuildPreflightDependencyPackageSet(const FString& WorkspaceRoot, TSet<FString>& OutPackagePaths,
		TArray<FString>& OutIssues, TSharedPtr<FJsonObject>& OutGraphDescriptor)
	{
		const FString DependencyPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("preload-dependencies-descriptor.json"));
		TSharedPtr<FJsonObject> DependencyRoot;
		if (!LoadPreflightJson(DependencyPath, DependencyRoot))
		{
			AddBatchIssue(OutIssues, TEXT("object-constant preflight"), FString::Printf(TEXT("cannot read exact dependency descriptor '%s'."), *DependencyPath));
			return;
		}
		OutGraphDescriptor = DependencyRoot;
		for (const TCHAR* Field : { TEXT("blueprints"), TEXT("graphBlueprints"), TEXT("soundWaves"), TEXT("soundMixes"), TEXT("reverbEffects"), TEXT("userDefinedStructs") })
		{
			AddDescriptorPackageRecords(DependencyRoot, Field, OutPackagePaths, OutIssues, TEXT("object-constant preflight dependency descriptor"));
		}

		const FString ExtraPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("preload-extra-dependencies-descriptor.json"));
		TSharedPtr<FJsonObject> ExtraRoot;
		if (!LoadPreflightJson(ExtraPath, ExtraRoot))
		{
			AddBatchIssue(OutIssues, TEXT("object-constant preflight"), FString::Printf(TEXT("cannot read exact dependency descriptor '%s'."), *ExtraPath));
			return;
		}
		AddDescriptorPackageRecords(ExtraRoot, TEXT("assets"), OutPackagePaths, OutIssues, TEXT("object-constant preflight extra dependency descriptor"));

		const FString TypesPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("all-remaining-types-descriptor.json"));
		TSharedPtr<FJsonObject> TypesRoot;
		if (!LoadPreflightJson(TypesPath, TypesRoot))
		{
			AddBatchIssue(OutIssues, TEXT("object-constant preflight"), FString::Printf(TEXT("cannot read exact source type descriptor '%s'."), *TypesPath));
			return;
		}
		const TArray<TSharedPtr<FJsonValue>>* ReadyTypes = nullptr;
		if (!GetArray(TypesRoot, TEXT("readyTypes"), ReadyTypes))
		{
			AddBatchIssue(OutIssues, TEXT("object-constant preflight"), TEXT("all-remaining-types-descriptor.json has no readyTypes array."));
			return;
		}
		for (const TSharedPtr<FJsonValue>& Value : *ReadyTypes)
		{
			TSharedPtr<FJsonObject> TypeRecord;
			FString AssetName;
			FString PackagePath;
			if (GetObjectValue(Value, TypeRecord) && GetString(TypeRecord, TEXT("assetName"), AssetName) &&
				(AssetName == TEXT("enum_controllerType") || AssetName == TEXT("enum_crosshairType")) &&
				GetString(TypeRecord, TEXT("packagePath"), PackagePath) && PackagePath.StartsWith(TEXT("/Game/")))
			{
				OutPackagePaths.Add(PackagePath);
			}
		}
	}

	FString ExactObjectReferencePath(const TSharedPtr<FJsonObject>& Node, FString& OutStatus, FString& OutClassName,
		FString& OutClassPath)
	{
		OutStatus.Reset();
		OutClassName.Reset();
		OutClassPath.Reset();
		TSharedPtr<FJsonObject> References;
		GetObject(Node, TEXT("references"), References);
		for (const TCHAR* Slot : { TEXT("Value"), TEXT("ClassPtr"), TEXT("StackNode") })
		{
			TSharedPtr<FJsonObject> Reference;
			if (!GetObject(References, Slot, Reference)) continue;
			FString Path;
			if (!GetString(Reference, TEXT("object_path"), Path) && !GetString(Reference, TEXT("path"), Path)) continue;
			GetString(Reference, TEXT("status"), OutStatus);
			GetString(Reference, TEXT("class_name"), OutClassName);
			if (!GetString(Reference, TEXT("class_path"), OutClassPath) && !GetString(Reference, TEXT("classPath"), OutClassPath))
			{
				FString ClassPackage;
				if (!GetString(Reference, TEXT("class_package"), ClassPackage)) GetString(Reference, TEXT("classPackage"), ClassPackage);
				if (OutClassName.IsEmpty()) GetString(Reference, TEXT("className"), OutClassName);
				if ((ClassPackage.StartsWith(TEXT("/Script/")) || ClassPackage.StartsWith(TEXT("/Game/"))) &&
					!OutClassName.IsEmpty() && !OutClassName.Contains(TEXT(".")))
				{
					OutClassPath = ClassPackage + TEXT(".") + OutClassName;
				}
			}
			return Path;
		}
		return FString();
	}

	void RecordObjectConstant(const TSharedPtr<FJsonObject>& Node, const FString& Context,
		const TSet<FString>& BatchPackagePaths, const TSet<FString>& PlannedDependencyPackagePaths,
		FObjectConstantScan& OutScan)
	{
		FString SourceOpcode;
		if (!GetString(Node, TEXT("source_opcode"), SourceOpcode) || SourceOpcode != TEXT("EX_ObjectConst")) return;
		++OutScan.ObjectConstantOccurrences;

		FString ReferenceStatus;
		FString ClassName;
		FString ClassPath;
		const FString ObjectPath = ExactObjectReferencePath(Node, ReferenceStatus, ClassName, ClassPath);
		FString PackagePath;
		FString Reason;
		if (ObjectPath.IsEmpty() || ReferenceStatus != TEXT("resolved"))
		{
			Reason = ObjectPath.IsEmpty() ? TEXT("missing_exact_object_path") : FString::Printf(TEXT("source_reference_status_%s"), *ReferenceStatus);
			++OutScan.UnresolvedReferenceOccurrences;
		}
		else if (ObjectPath.StartsWith(TEXT("/Script/")))
		{
			return;
		}
		else if (!ObjectPath.StartsWith(TEXT("/Game/")))
		{
			Reason = TEXT("non_game_reference_namespace");
		}
		else
		{
			int32 DotIndex = INDEX_NONE;
			if (!ObjectPath.FindChar(TEXT('.'), DotIndex))
			{
				Reason = TEXT("object_path_has_no_package_object_separator");
			}
			else
			{
				PackagePath = ObjectPath.Left(DotIndex);
				if (BatchPackagePaths.Contains(PackagePath) || PlannedDependencyPackagePaths.Contains(PackagePath)) return;
				if (!FPackageName::DoesPackageExist(PackagePath))
				{
					Reason = TEXT("missing_source_package");
				}
				else
				{
					UObject* ExactObject = LoadObject<UObject>(nullptr, *ObjectPath);
					if (ExactObject == nullptr || ExactObject->GetPathName() != ObjectPath)
					{
						Reason = TEXT("exact_source_object_not_loadable");
					}
				}
			}
		}

		if (Reason.IsEmpty()) return;
		if (PackagePath.IsEmpty()) PackagePath = ObjectPath;
		if (ClassName.IsEmpty()) ClassName = TEXT("unknown_source_class");
		UClass* SourceClass = nullptr;
		if (!ClassPath.IsEmpty())
		{
			SourceClass = LoadObject<UClass>(nullptr, *ClassPath);
			if (SourceClass != nullptr && SourceClass->GetPathName() != ClassPath) SourceClass = nullptr;
		}
		const bool bCanEmitTypedNull = !ObjectPath.IsEmpty() && SourceClass != nullptr;
		const FString Key = PackagePath + TEXT("|") + ClassName + TEXT("|") + ClassPath + TEXT("|") + Reason;
		TMap<FString, FObjectConstantBlocker>& TargetRecords = bCanEmitTypedNull ? OutScan.TypedNullFallbacks : OutScan.Blockers;
		FObjectConstantBlocker* Blocker = TargetRecords.Find(Key);
		if (Blocker == nullptr)
		{
			FObjectConstantBlocker NewBlocker;
			NewBlocker.PackagePath = PackagePath;
			NewBlocker.ClassName = ClassName;
			NewBlocker.ClassPath = ClassPath;
			NewBlocker.Reason = Reason;
			Blocker = &TargetRecords.Add(Key, MoveTemp(NewBlocker));
		}
		++Blocker->Occurrences;
		if (bCanEmitTypedNull) ++OutScan.TypedNullFallbackOccurrences;
		if (!ObjectPath.IsEmpty()) Blocker->ObjectPaths.Add(ObjectPath);
		UE_LOG(LogTemp, VeryVerbose, TEXT("Object constant preflight unresolved context=%s path=%s class=%s classPath=%s typedNull=%s reason=%s"),
			*Context, *ObjectPath, *ClassName, *ClassPath, bCanEmitTypedNull ? TEXT("yes") : TEXT("no"), *Reason);
	}

	void ScanJsonValueForObjectConstants(const TSharedPtr<FJsonValue>& Value, const FString& Context,
		const TSet<FString>& BatchPackagePaths, const TSet<FString>& PlannedDependencyPackagePaths,
		FObjectConstantScan& OutScan)
	{
		if (!Value.IsValid()) return;
		TSharedPtr<FJsonObject> Object;
		if (GetObjectValue(Value, Object))
		{
			RecordObjectConstant(Object, Context, BatchPackagePaths, PlannedDependencyPackagePaths, OutScan);
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Object->Values)
			{
				ScanJsonValueForObjectConstants(Pair.Value, Context, BatchPackagePaths, PlannedDependencyPackagePaths, OutScan);
			}
			return;
		}
		const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
		if (Value->TryGetArray(Array) && Array != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& Child : *Array)
			{
				ScanJsonValueForObjectConstants(Child, Context, BatchPackagePaths, PlannedDependencyPackagePaths, OutScan);
			}
		}
	}

	void ScanBlueprintFunctionsForObjectConstants(const TSharedPtr<FJsonObject>& BlueprintRecord, const FString& AssetName,
		const TSet<FString>& BatchPackagePaths, const TSet<FString>& PlannedDependencyPackagePaths,
		FObjectConstantScan& OutScan)
	{
		const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
		if (!GetArray(BlueprintRecord, TEXT("functions"), Functions)) return;
		for (const TSharedPtr<FJsonValue>& FunctionValue : *Functions)
		{
			TSharedPtr<FJsonObject> Function;
			if (!GetObjectValue(FunctionValue, Function)) continue;
			FString FunctionName = TEXT("unknown_function");
			GetString(Function, TEXT("name"), FunctionName);
			TSharedPtr<FJsonObject> Ast;
			if (GetObject(Function, TEXT("AST"), Ast))
			{
				ScanJsonValueForObjectConstants(MakeShared<FJsonValueObject>(Ast), AssetName + TEXT(".") + FunctionName,
					BatchPackagePaths, PlannedDependencyPackagePaths, OutScan);
			}
		}
	}

	FString FormatObjectConstantBlockerSummary(const FObjectConstantScan& Scan, const FString& Context,
		TArray<TSharedPtr<FJsonValue>>* OutEvidence = nullptr, bool bTypedNullFallbacks = false)
	{
		TMap<FString, int32> ClassCounts;
		TSet<FString> UniquePackages;
		int32 Occurrences = 0;
		const TMap<FString, FObjectConstantBlocker>& Entries = bTypedNullFallbacks ? Scan.TypedNullFallbacks : Scan.Blockers;
		TArray<FString> Keys;
		Entries.GetKeys(Keys);
		Keys.Sort();
		for (const FString& Key : Keys)
		{
			const FObjectConstantBlocker& Blocker = Entries.FindChecked(Key);
			UniquePackages.Add(Blocker.PackagePath);
			ClassCounts.FindOrAdd(Blocker.ClassName)++;
			Occurrences += Blocker.Occurrences;
			if (OutEvidence != nullptr)
			{
				TSharedRef<FJsonObject> Record = MakeShared<FJsonObject>();
				Record->SetStringField(TEXT("packagePath"), Blocker.PackagePath);
				Record->SetStringField(TEXT("sourceClass"), Blocker.ClassName);
				if (!Blocker.ClassPath.IsEmpty()) Record->SetStringField(TEXT("sourceClassPath"), Blocker.ClassPath);
				Record->SetStringField(TEXT("reason"), Blocker.Reason);
				Record->SetNumberField(TEXT("referenceOccurrences"), Blocker.Occurrences);
				TArray<FString> ObjectPaths = Blocker.ObjectPaths.Array();
				ObjectPaths.Sort();
				TArray<TSharedPtr<FJsonValue>> Paths;
				for (const FString& ObjectPath : ObjectPaths) Paths.Add(MakeShared<FJsonValueString>(ObjectPath));
				Record->SetArrayField(TEXT("objectPaths"), Paths);
				OutEvidence->Add(MakeShared<FJsonValueObject>(Record));
			}
		}
		TArray<FString> Classes;
		ClassCounts.GetKeys(Classes);
		Classes.Sort();
		TArray<FString> ClassSummary;
		for (const FString& ClassName : Classes)
		{
			ClassSummary.Add(FString::Printf(TEXT("%s=%d"), *ClassName, ClassCounts.FindRef(ClassName)));
		}
		return FString::Printf(TEXT("%s unresolvedGroups=%d referenceOccurrences=%d sourceClasses={%s}"),
			*Context, UniquePackages.Num(), Occurrences, *FString::Join(ClassSummary, TEXT(",")));
	}

	int32 CountUniqueObjectConstantBlockerPackages(const FObjectConstantScan& Scan, bool bTypedNullFallbacks = false)
	{
		TSet<FString> Packages;
		const TMap<FString, FObjectConstantBlocker>& Entries = bTypedNullFallbacks ? Scan.TypedNullFallbacks : Scan.Blockers;
		for (const TPair<FString, FObjectConstantBlocker>& Pair : Entries) Packages.Add(Pair.Value.PackagePath);
		return Packages.Num();
	}

	bool CheckRequiredGamePackages(const FStartupBlueprint& Spec, const TSet<FString>& BatchPackagePaths,
		const TSet<FString>& PlannedDependencyPackagePaths,
		TArray<FString>& OutIssues)
	{
		const int32 InitialIssueCount = OutIssues.Num();
		if (!Spec.References.IsValid()) return true;
		const TArray<TSharedPtr<FJsonValue>>* RequiredPackages = nullptr;
		if (!GetArray(Spec.References, TEXT("requiredGamePackagesFromDependencyReport"), RequiredPackages))
		{
			AddBatchIssue(OutIssues, Spec.AssetName, TEXT("references.requiredGamePackagesFromDependencyReport is absent."));
			return false;
		}
		TArray<FString> MissingGamePackages;
		for (const TSharedPtr<FJsonValue>& Value : *RequiredPackages)
		{
			if (!Value.IsValid() || Value->Type != EJson::String)
			{
				AddBatchIssue(OutIssues, Spec.AssetName, TEXT("a required game package entry is not a string."));
				continue;
			}
			const FString PackagePath = Value->AsString();
			if (!PackagePath.StartsWith(TEXT("/Game/")) || BatchPackagePaths.Contains(PackagePath) ||
				PlannedDependencyPackagePaths.Contains(PackagePath))
			{
				continue;
			}
			if (!FPackageName::DoesPackageExist(PackagePath))
			{
				MissingGamePackages.AddUnique(PackagePath);
				continue;
			}
			UPackage* RequiredPackage = LoadPackage(nullptr, *PackagePath, LOAD_NoWarn);
			UObject* RequiredAsset = RequiredPackage
				? FindObject<UObject>(RequiredPackage, *FPackageName::GetShortName(PackagePath)) : nullptr;
			if (RequiredAsset == nullptr)
			{
				AddBatchIssue(OutIssues, Spec.AssetName,
					FString::Printf(TEXT("required package '%s' exists but its source-named asset could not be loaded."), *PackagePath));
				continue;
			}
			UMetaData* RequiredMetadata = RequiredPackage->GetMetaData();
			for (const TCHAR* Key : { TEXT("VotV.SourceGraphCompleteness"), TEXT("VotV.SourceDataCompleteness") })
			{
				const FString Completeness = RequiredMetadata->GetValue(RequiredAsset, Key);
				if (!Completeness.IsEmpty() && Completeness != TEXT("source_complete"))
				{
					UE_LOG(LogTemp, Warning, TEXT("required dependency '%s' is incomplete (%s=%s)."), *PackagePath, Key, *Completeness);
				}
			}
		}
		if (MissingGamePackages.Num() > 0)
		{
			MissingGamePackages.Sort();
			TArray<FString> ShownMissingPackages;
			const int32 MaxShownMissingPackages = 8;
			for (int32 Index = 0; Index < FMath::Min(MissingGamePackages.Num(), MaxShownMissingPackages); ++Index)
			{
				ShownMissingPackages.Add(MissingGamePackages[Index]);
			}
			UE_LOG(LogTemp, Warning, TEXT("required direct /Game packages missing from Content or batch: count=%d firstPaths=%s%s."),
				MissingGamePackages.Num(), *FString::Join(ShownMissingPackages, TEXT(", ")),
				MissingGamePackages.Num() > MaxShownMissingPackages ? TEXT(", additional paths in aggregate preflight evidence") : TEXT(""));
		}
		const TArray<TSharedPtr<FJsonValue>>* RequiredScriptPackages = nullptr;
		if (!GetArray(Spec.References, TEXT("requiredScriptPackagesFromDependencyReport"), RequiredScriptPackages))
		{
			UE_LOG(LogTemp, Warning, TEXT("references.requiredScriptPackagesFromDependencyReport is absent for %s."), *Spec.AssetName);
		}
		else
		{
			TArray<FString> MissingScriptPackages;
			for (const TSharedPtr<FJsonValue>& Value : *RequiredScriptPackages)
			{
				if (!Value.IsValid() || Value->Type != EJson::String || !Value->AsString().StartsWith(TEXT("/Script/")))
				{
					UE_LOG(LogTemp, Warning, TEXT("a required script package entry is malformed for %s."), *Spec.AssetName);
					continue;
				}
				const FString ScriptPackagePath = Value->AsString();
				UPackage* ScriptPackage = FindPackage(nullptr, *ScriptPackagePath);
				if (ScriptPackage == nullptr) ScriptPackage = LoadPackage(nullptr, *ScriptPackagePath, LOAD_NoWarn);
				if (ScriptPackage == nullptr || ScriptPackage->GetPathName() != ScriptPackagePath)
				{
					MissingScriptPackages.AddUnique(ScriptPackagePath);
				}
			}
			if (MissingScriptPackages.Num() > 0)
			{
				MissingScriptPackages.Sort();
				UE_LOG(LogTemp, Warning, TEXT("required native script packages are unavailable in this editor process: %s."),
					*FString::Join(MissingScriptPackages, TEXT(", ")));
			}
		}
		return true;
	}

	bool PreflightBatch(const TSharedPtr<FJsonObject>& Root, const TArray<FStartupBlueprint>& Specs,
		const FString& WorkspaceRoot, VotVAssetTools::FGraphEmissionReport& OutReport, FString& OutError,
		bool& OutOnlyCoreObjectResourceBlockers)
	{
		OutOnlyCoreObjectResourceBlockers = false;
		TArray<FString> Issues;
		TSet<FString> BatchClassPaths;
		TSet<FString> BatchPackagePaths;
		TSet<FString> BatchDelegateSignaturePaths;
		for (const FStartupBlueprint& Spec : Specs)
		{
			BatchClassPaths.Add(Spec.ClassPath);
			BatchPackagePaths.Add(Spec.PackagePath);
			for (const FStartupFunction& Function : Spec.Functions)
			{
				if (Function.FunctionKind == TEXT("delegate_signature") && !Function.ObjectPath.IsEmpty())
				{
					BatchDelegateSignaturePaths.Add(Function.ObjectPath);
				}
			}
		}
		TSet<FString> PlannedDependencyPackagePaths;
		TSharedPtr<FJsonObject> DependencyGraphDescriptor;
		BuildPreflightDependencyPackageSet(WorkspaceRoot, PlannedDependencyPackagePaths, Issues, DependencyGraphDescriptor);

		FString DescriptorCompleteness;
		if (!GetString(Root, TEXT("descriptorCompleteness"), DescriptorCompleteness) ||
			(DescriptorCompleteness != TEXT("source_complete_generic_ast") &&
			DescriptorCompleteness != TEXT("source_incomplete_with_explicit_unsupported_records")))
		{
			AddBatchIssue(Issues, TEXT("descriptor"), FString::Printf(TEXT("completeness value '%s' is unknown; a recognized source batch descriptor is required."), *DescriptorCompleteness));
		}
		else if (DescriptorCompleteness != TEXT("source_complete_generic_ast"))
		{
			AddBatchIssue(Issues, TEXT("descriptor"), FString::Printf(TEXT("completeness is '%s'; explicit source gaps block batch emission."), *DescriptorCompleteness));
		}
		int32 ExpectedFunctionCount = 0;
		for (const FStartupBlueprint& Spec : Specs) ExpectedFunctionCount += Spec.OriginalFunctionCount;
		TSharedPtr<FJsonObject> BytecodeReconciliation;
		int32 ReconciledFunctionCount = INDEX_NONE;
		int32 ReconciliationMismatchCount = INDEX_NONE;
		int32 ReconciliationSchemaCount = INDEX_NONE;
		bool bAllFunctionRangesReconciled = false;
		if (!GetObject(Root, TEXT("bytecodeSizeReconciliation"), BytecodeReconciliation) ||
			!GetInt(BytecodeReconciliation, TEXT("schemaFunctionExportCount"), ReconciliationSchemaCount) ||
			!GetInt(BytecodeReconciliation, TEXT("schemaFunctionExportsVmSizeReconciled"), ReconciledFunctionCount) ||
			!GetInt(BytecodeReconciliation, TEXT("schemaFunctionExportsVmSizeMismatchOrUnavailable"), ReconciliationMismatchCount) ||
			!GetBool(BytecodeReconciliation, TEXT("allSchemaFunctionExportsReconciled"), bAllFunctionRangesReconciled) ||
			!bAllFunctionRangesReconciled || ReconciliationSchemaCount != ExpectedFunctionCount ||
			ReconciledFunctionCount != ExpectedFunctionCount || ReconciliationMismatchCount != 0)
		{
			AddBatchIssue(Issues, TEXT("bytecode reconciliation"), TEXT("every schema function must have an exact VM bytecode size and source-offset reconciliation before import."));
		}
		TSharedPtr<FJsonObject> OpcodeCoverage;
		TSharedPtr<FJsonObject> UnknownOpcodes;
		int32 UnresolvedControlFlowTargets = INDEX_NONE;
		if (!GetObject(Root, TEXT("opcodeCoverage"), OpcodeCoverage) ||
			!GetObject(OpcodeCoverage, TEXT("unknownObservedOpcodes"), UnknownOpcodes) ||
			!GetInt(OpcodeCoverage, TEXT("unresolvedControlFlowTargetCount"), UnresolvedControlFlowTargets) ||
			UnknownOpcodes->Values.Num() != 0 || UnresolvedControlFlowTargets != 0)
		{
			AddBatchIssue(Issues, TEXT("opcode/control-flow coverage"), TEXT("unknown serialized opcodes or unresolved VM control-flow targets remain."));
		}

		for (const FStartupBlueprint& Spec : Specs)
		{
			TSharedPtr<FJsonObject> Coverage;
			int32 SchemaCount = INDEX_NONE;
			int32 RawCount = INDEX_NONE;
			int32 IncludedCount = INDEX_NONE;
			int32 DescriptorIncludedFunctionCount = INDEX_NONE;
			int32 DescriptorIncludedPropertyCount = INDEX_NONE;
			int32 DescriptorCompilerGeneratedPropertyCount = INDEX_NONE;
			int32 DescriptorEditablePropertyCount = INDEX_NONE;
			int32 DescriptorSourceIncludedPropertyCount = INDEX_NONE;
			const TArray<TSharedPtr<FJsonValue>>* MissingExports = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* OrphanExports = nullptr;
			if (!GetObject(Spec.Json, TEXT("coverage"), Coverage) ||
				!GetInt(Coverage, TEXT("schemaFunctionCount"), SchemaCount) ||
				!GetInt(Coverage, TEXT("rawFunctionExportCount"), RawCount) ||
				!GetInt(Coverage, TEXT("includedFunctionCount"), IncludedCount) ||
				!GetInt(Spec.Json, TEXT("includedFunctionCount"), DescriptorIncludedFunctionCount) ||
				!GetInt(Spec.Json, TEXT("includedPropertyCount"), DescriptorIncludedPropertyCount) ||
				!GetInt(Spec.Json, TEXT("includedCompilerGeneratedPropertyCount"), DescriptorCompilerGeneratedPropertyCount) ||
				!GetInt(Spec.Json, TEXT("editablePropertyCount"), DescriptorEditablePropertyCount) ||
				!GetInt(Spec.Json, TEXT("sourceIncludedPropertyCount"), DescriptorSourceIncludedPropertyCount) ||
				!GetArray(Coverage, TEXT("missingFunctionExports"), MissingExports) ||
				!GetArray(Coverage, TEXT("orphanFunctionExports"), OrphanExports) ||
				SchemaCount != Spec.OriginalFunctionCount || RawCount != Spec.Functions.Num() ||
				IncludedCount != Spec.Functions.Num() || DescriptorIncludedFunctionCount != Spec.Functions.Num() ||
				DescriptorIncludedPropertyCount != Spec.Properties.Num() ||
				DescriptorEditablePropertyCount != Spec.Properties.Num() || Spec.EditablePropertyCount != Spec.Properties.Num() ||
				DescriptorCompilerGeneratedPropertyCount != Spec.CompilerGeneratedPropertyCount ||
				DescriptorSourceIncludedPropertyCount != Spec.SourceIncludedPropertyCount ||
				Spec.OriginalPropertyCount != Spec.Properties.Num() + Spec.CompilerGeneratedPropertyCount ||
				Spec.SourceIncludedPropertyCount != Spec.OriginalPropertyCount ||
				MissingExports->Num() != 0 || OrphanExports->Num() != 0)
			{
				AddBatchIssue(Issues, Spec.AssetName, TEXT("property/function coverage is incomplete or does not reconcile schema, exports, and included source declarations."));
			}
			if (Spec.GraphCompleteness != TEXT("source_complete"))
			{
				AddBatchIssue(Issues, Spec.AssetName, FString::Printf(TEXT("graph completeness is '%s'."), *Spec.GraphCompleteness));
			}

			for (const FStartupProperty& Property : Spec.Properties)
			{
				FString TypeError;
				if (!CanResolveBatchShape(Property.Type, BatchClassPaths, BatchDelegateSignaturePaths, TypeError))
				{
					AddBatchIssue(Issues, FString::Printf(TEXT("%s.%s"), *Spec.AssetName, *Property.Name), TypeError);
				}
				if (Property.Type.Kind == TEXT("delegate"))
				{
					if (Property.SourceType == TEXT("MulticastInlineDelegateProperty"))
					{
						int32 MatchingSignatures = 0;
					for (const FStartupFunction& Function : Spec.Functions)
						MatchingSignatures += Function.FunctionKind == TEXT("delegate_signature") &&
							Function.ObjectPath == Property.Type.SignatureFunction ? 1 : 0;
						if (MatchingSignatures != 1)
						{
							AddBatchIssue(Issues, FString::Printf(TEXT("%s.%s"), *Spec.AssetName, *Property.Name),
								TEXT("multicast inline delegate property has no unique exact source delegate-signature graph."));
						}
					}
					else if (Property.SourceType != TEXT("DelegateProperty"))
					{
						AddBatchIssue(Issues, FString::Printf(TEXT("%s.%s"), *Spec.AssetName, *Property.Name),
							FString::Printf(TEXT("delegate property source type '%s' has no confirmed member-variable declaration API."), *Property.SourceType));
					}
				}
			}

			TArray<TSharedPtr<FJsonObject>> FunctionDescriptors;
			TArray<FString> IncompleteFunctions;
			bool bHasEventFunctions = false;
			for (const FStartupFunction& Function : Spec.Functions)
			{
				const FString Context = FString::Printf(TEXT("%s.%s"), *Spec.AssetName, *Function.Name);
				FunctionDescriptors.Add(Function.Json);
				FString FunctionGraphCompleteness;
				if (!GetString(Function.Json, TEXT("graphCompleteness"), FunctionGraphCompleteness) ||
					FunctionGraphCompleteness != TEXT("source_complete"))
				{
					IncompleteFunctions.Add(FString::Printf(TEXT("%s (%s)"), *Function.Name, *FunctionGraphCompleteness));
				}
				for (const TSharedPtr<FJsonObject>& PropertyJson : Function.Params)
				{
					TSharedPtr<FJsonObject> TypeJson;
					FTypeShape Shape;
					FString TypeError;
					if (!ParseTypedRowShape(PropertyJson, Shape, TypeError) ||
						!CanResolveBatchShape(Shape, BatchClassPaths, BatchDelegateSignaturePaths, TypeError))
					{
						AddBatchIssue(Issues, Context, TypeError.IsEmpty() ? TEXT("parameter type could not be resolved.") : TypeError);
					}
				}
				for (const TSharedPtr<FJsonObject>& LocalJson : Function.Locals)
				{
					TSharedPtr<FJsonObject> TypeJson;
					FTypeShape Shape;
					FString TypeError;
					if (!ParseTypedRowShape(LocalJson, Shape, TypeError) ||
						!CanResolveBatchShape(Shape, BatchClassPaths, BatchDelegateSignaturePaths, TypeError))
					{
						AddBatchIssue(Issues, Context, TypeError.IsEmpty() ? TEXT("local variable type could not be resolved.") : TypeError);
					}
				}

				const TArray<TSharedPtr<FJsonValue>>* SourceUnsupported = nullptr;
				if (Function.Json->TryGetArrayField(TEXT("unsupported"), SourceUnsupported) && SourceUnsupported)
				{
					for (const TSharedPtr<FJsonValue>& UnsupportedValue : *SourceUnsupported)
					{
						TSharedPtr<FJsonObject> UnsupportedObject;
						FString Family = TEXT("source_unsupported");
						FString SourcePath;
						FString SourceOpcode;
						if (GetObjectValue(UnsupportedValue, UnsupportedObject))
						{
							GetString(UnsupportedObject, TEXT("kind"), Family);
						GetString(UnsupportedObject, TEXT("opcode"), SourceOpcode);
						GetString(UnsupportedObject, TEXT("sourcePath"), SourcePath);
						if (Family.IsEmpty()) Family = SourceOpcode.IsEmpty() ? TEXT("source_unsupported") : SourceOpcode;
						}
						const FString SourceDetail = SourcePath.IsEmpty()
							? FString::Printf(TEXT("%s has a source parser unsupported record (%s)."), *Context, *SourceOpcode)
							: FString::Printf(TEXT("%s has a source parser unsupported record (%s) at %s."), *Context, *SourceOpcode, *SourcePath);
						OutReport.RecordUnsupported(Family, SourceDetail);
					}
				}

				if (Function.FunctionKind == TEXT("ordinary_function"))
				{
					FString FunctionError;
					if (!VotVAssetTools::FKismetBatchGraphEmitter::PreflightFunction(Function.Json, OutReport, FunctionError))
					{
						AddBatchIssue(Issues, Context, FunctionError);
					}
				}
				else if (Function.FunctionKind == TEXT("ubergraph") ||
					Function.FunctionKind == TEXT("ubergraph_entry_wrapper"))
				{
					bHasEventFunctions = true;
				}
				else if (Function.FunctionKind == TEXT("delegate_signature"))
				{
					int32 MatchingProperties = 0;
					for (const FStartupProperty& Property : Spec.Properties)
					{
						if (Property.Type.Kind == TEXT("delegate") && Property.Type.SignatureFunction == Function.ObjectPath &&
							IsMulticastDelegateSourceType(Property.SourceType))
						{
							++MatchingProperties;
						}
					}
					const TArray<TSharedPtr<FJsonValue>>* ReturnFields = nullptr;
					if ((Function.Flags & FUNC_Delegate) == 0 || Function.ObjectPath.IsEmpty() ||
						Function.ObjectPath != Spec.AssetName + TEXT("_C.") + Function.Name ||
						MatchingProperties != 1 || !GetArray(Function.Json, TEXT("returnFields"), ReturnFields) || ReturnFields->Num() != 0)
					{
						AddBatchIssue(Issues, Context, TEXT("delegate_signature declaration does not have one exact multicast property link, delegate function identity, or void signature."));
					}
					for (const TSharedPtr<FJsonObject>& Param : Function.Params)
					{
						FString Direction;
						if (!GetString(Param, TEXT("direction"), Direction) || Direction != TEXT("input"))
						{
							AddBatchIssue(Issues, Context, TEXT("this multicast delegate-signature route supports only source-reflected input parameters."));
						break;
						}
					}
				}
				else
				{
					OutReport.RecordUnsupported(TEXT("function_kind"), FString::Printf(TEXT("%s has unsupported functionKind '%s'."), *Context, *Function.FunctionKind));
					AddBatchIssue(Issues, Context, FString::Printf(TEXT("functionKind '%s' has no source-backed graph import route."), *Function.FunctionKind));
				}
			}
			if (IncompleteFunctions.Num() > 0)
			{
				UE_LOG(LogTemp, Warning, TEXT("source function graphs are incomplete in %s: %s."),
					*Spec.AssetName, *FString::Join(IncompleteFunctions, TEXT(", ")));
			}

			if (bHasEventFunctions)
			{
				FString EventGraphError;
				if (!VotVAssetTools::FKismetBatchGraphEmitter::PreflightUbergraphEventGraph(
					Spec.Json, FunctionDescriptors, OutReport, EventGraphError))
				{
					UE_LOG(LogTemp, Warning, TEXT("PreflightUbergraphEventGraph issue for %s eventGraph: %s"), *Spec.AssetName, *EventGraphError);
				}
			}
			CheckRequiredGamePackages(Spec, BatchPackagePaths, PlannedDependencyPackagePaths, Issues);
		}

		const FString ActorReport = FPaths::ConvertRelativePathToFull(
			FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("preLoad-actors.json")));

		for (const FStartupBlueprint& Spec : Specs)
		{
			if (Spec.AssetKind != TEXT("World")) continue;
			FString ActorError;
			if (!VotVPreLoadMapImport::ValidatePreLoadActorReport(ActorReport, ActorError))
			{
				AddBatchIssue(Issues, TEXT("preLoad actor scene"), ActorError);
			}
		}

		FObjectConstantScan CoreObjectConstantScan;
		for (const FStartupBlueprint& Spec : Specs)
		{
			for (const FStartupFunction& Function : Spec.Functions)
			{
				if (Function.Ast.IsValid())
				{
					ScanJsonValueForObjectConstants(MakeShared<FJsonValueObject>(Function.Ast),
						Spec.AssetName + TEXT(".") + Function.Name, BatchPackagePaths, PlannedDependencyPackagePaths, CoreObjectConstantScan);
				}
			}
		}
		FObjectConstantScan DependencyObjectConstantScan;
		const TArray<TSharedPtr<FJsonValue>>* DependencyGraphBlueprints = nullptr;
		if (!GetArray(DependencyGraphDescriptor, TEXT("graphBlueprints"), DependencyGraphBlueprints))
		{
			AddBatchIssue(Issues, TEXT("object-constant preflight"), TEXT("preload-dependencies-descriptor.json has no graphBlueprints array."));
		}
		else
		{
			for (const TSharedPtr<FJsonValue>& GraphValue : *DependencyGraphBlueprints)
			{
				TSharedPtr<FJsonObject> GraphBlueprint;
				FString AssetName = TEXT("unknown_dependency_blueprint");
				if (!GetObjectValue(GraphValue, GraphBlueprint)) continue;
				GetString(GraphBlueprint, TEXT("assetName"), AssetName);
				ScanBlueprintFunctionsForObjectConstants(GraphBlueprint, AssetName,
					BatchPackagePaths, PlannedDependencyPackagePaths, DependencyObjectConstantScan);
			}
		}
		const int32 NonObjectResourceIssueCount = Issues.Num();
		TArray<TSharedPtr<FJsonValue>> CoreObjectBlockerEvidence;
		TArray<TSharedPtr<FJsonValue>> DependencyObjectBlockerEvidence;
		TArray<TSharedPtr<FJsonValue>> CoreTypedNullFallbackEvidence;
		TArray<TSharedPtr<FJsonValue>> DependencyTypedNullFallbackEvidence;
		const bool bHasCoreObjectBlockers = CoreObjectConstantScan.Blockers.Num() > 0;
		const bool bHasDependencyObjectBlockers = DependencyObjectConstantScan.Blockers.Num() > 0;
		const bool bHasCoreTypedNullFallbacks = CoreObjectConstantScan.TypedNullFallbacks.Num() > 0;
		const bool bHasDependencyTypedNullFallbacks = DependencyObjectConstantScan.TypedNullFallbacks.Num() > 0;
		const FString CoreObjectBlockerSummary = FormatObjectConstantBlockerSummary(CoreObjectConstantScan,
			TEXT("core exact EX_ObjectConst preflight"), &CoreObjectBlockerEvidence);
		const FString DependencyObjectBlockerSummary = FormatObjectConstantBlockerSummary(DependencyObjectConstantScan,
			TEXT("dependency exact EX_ObjectConst preflight"), &DependencyObjectBlockerEvidence);
		const FString CoreTypedNullFallbackSummary = FormatObjectConstantBlockerSummary(CoreObjectConstantScan,
			TEXT("core exact EX_ObjectConst typed-null warnings"), &CoreTypedNullFallbackEvidence, true);
		const FString DependencyTypedNullFallbackSummary = FormatObjectConstantBlockerSummary(DependencyObjectConstantScan,
			TEXT("dependency exact EX_ObjectConst typed-null warnings"), &DependencyTypedNullFallbackEvidence, true);
		if (bHasCoreObjectBlockers)
		{
			AddBatchIssue(Issues, TEXT("object constants"), CoreObjectBlockerSummary);
		}
		if (bHasDependencyObjectBlockers)
		{
			AddBatchIssue(Issues, TEXT("dependency object constants"), DependencyObjectBlockerSummary);
		}
		if (bHasCoreTypedNullFallbacks)
		{
			UE_LOG(LogTemp, Warning, TEXT("%s; exact source references remain unresolved and require review."), *CoreTypedNullFallbackSummary);
		}
		if (bHasDependencyTypedNullFallbacks)
		{
			UE_LOG(LogTemp, Warning, TEXT("%s; exact source references remain unresolved and require review."), *DependencyTypedNullFallbackSummary);
		}

		if (OutReport.HasUnsupported())
		{
			TArray<FString> Families;
			OutReport.UnsupportedOpcodeFamilies.GetKeys(Families);
			Families.Sort();
			FString Summary;
			for (const FString& Family : Families)
			{
				if (!Summary.IsEmpty()) Summary += TEXT(", ");
				Summary += FString::Printf(TEXT("%s=%d"), *Family, OutReport.UnsupportedOpcodeFamilies.FindRef(Family));
			}
			TArray<FString> UniqueDetails;
			for (const FString& Detail : OutReport.UnsupportedOperations) UniqueDetails.AddUnique(Detail);
			const int32 MaxDetailsInMessage = 20;
			TArray<FString> ShownDetails;
			for (int32 Index = 0; Index < FMath::Min(UniqueDetails.Num(), MaxDetailsInMessage); ++Index)
			{
				ShownDetails.Add(UniqueDetails[Index]);
			}
			// Keep opcode diagnostics visible even when dependency issues exceed
			// the bounded console summary.
			Issues.Insert(
				FString::Printf(TEXT("all-functions preflight: unsupported opcode/function families: %s (%d operation records, %d unique details). Details: %s%s"),
					*Summary, OutReport.UnsupportedOperations.Num(), UniqueDetails.Num(),
					*FString::Join(ShownDetails, TEXT(" | ")),
					UniqueDetails.Num() > MaxDetailsInMessage ? TEXT(" | additional details omitted") : TEXT("")), 0);
		}

		// Persist the complete aggregate once; bounded console output must not
		// discard dependency evidence needed by the next import pass.
		TSharedRef<FJsonObject> PreflightEvidence = MakeShared<FJsonObject>();
		PreflightEvidence->SetStringField(TEXT("format"), TEXT("VotV.KismetBatchPreflight.v1"));
		PreflightEvidence->SetBoolField(TEXT("ready"), Issues.Num() == 0);
		PreflightEvidence->SetStringField(TEXT("objectConstantFallbackPolicy"),
			TEXT("Only EX_ObjectConst with an exact loadable source class may emit a typed null; unresolved source object paths remain explicit warnings."));
		PreflightEvidence->SetNumberField(TEXT("assets"), Specs.Num());
		PreflightEvidence->SetNumberField(TEXT("functions"), ExpectedFunctionCount);
		PreflightEvidence->SetNumberField(TEXT("unsupportedOperations"), OutReport.GetUnsupportedCount());
		PreflightEvidence->SetNumberField(TEXT("coreObjectConstantOccurrences"), CoreObjectConstantScan.ObjectConstantOccurrences);
		PreflightEvidence->SetNumberField(TEXT("coreObjectConstantBlockerPackages"), CountUniqueObjectConstantBlockerPackages(CoreObjectConstantScan));
		int32 CoreObjectBlockerOccurrences = 0;
		for (const TPair<FString, FObjectConstantBlocker>& Pair : CoreObjectConstantScan.Blockers) CoreObjectBlockerOccurrences += Pair.Value.Occurrences;
		PreflightEvidence->SetNumberField(TEXT("coreObjectConstantBlockerOccurrences"), CoreObjectBlockerOccurrences);
		PreflightEvidence->SetNumberField(TEXT("coreObjectConstantUnresolvedReferenceOccurrences"), CoreObjectConstantScan.UnresolvedReferenceOccurrences);
		PreflightEvidence->SetArrayField(TEXT("coreObjectConstantBlockers"), CoreObjectBlockerEvidence);
		PreflightEvidence->SetNumberField(TEXT("coreObjectConstantTypedNullFallbackPackages"),
			CountUniqueObjectConstantBlockerPackages(CoreObjectConstantScan, true));
		PreflightEvidence->SetNumberField(TEXT("coreObjectConstantTypedNullFallbackOccurrences"), CoreObjectConstantScan.TypedNullFallbackOccurrences);
		PreflightEvidence->SetArrayField(TEXT("coreObjectConstantTypedNullFallbackWarnings"), CoreTypedNullFallbackEvidence);
		PreflightEvidence->SetNumberField(TEXT("dependencyObjectConstantOccurrences"), DependencyObjectConstantScan.ObjectConstantOccurrences);
		PreflightEvidence->SetNumberField(TEXT("dependencyObjectConstantBlockerPackages"), CountUniqueObjectConstantBlockerPackages(DependencyObjectConstantScan));
		int32 DependencyObjectBlockerOccurrences = 0;
		for (const TPair<FString, FObjectConstantBlocker>& Pair : DependencyObjectConstantScan.Blockers) DependencyObjectBlockerOccurrences += Pair.Value.Occurrences;
		PreflightEvidence->SetNumberField(TEXT("dependencyObjectConstantBlockerOccurrences"), DependencyObjectBlockerOccurrences);
		PreflightEvidence->SetNumberField(TEXT("dependencyObjectConstantUnresolvedReferenceOccurrences"), DependencyObjectConstantScan.UnresolvedReferenceOccurrences);
		PreflightEvidence->SetArrayField(TEXT("dependencyObjectConstantBlockers"), DependencyObjectBlockerEvidence);
		PreflightEvidence->SetNumberField(TEXT("dependencyObjectConstantTypedNullFallbackPackages"),
			CountUniqueObjectConstantBlockerPackages(DependencyObjectConstantScan, true));
		PreflightEvidence->SetNumberField(TEXT("dependencyObjectConstantTypedNullFallbackOccurrences"), DependencyObjectConstantScan.TypedNullFallbackOccurrences);
		PreflightEvidence->SetArrayField(TEXT("dependencyObjectConstantTypedNullFallbackWarnings"), DependencyTypedNullFallbackEvidence);
		PreflightEvidence->SetBoolField(TEXT("primaryPackageMutationAttempted"), false);
		TSharedRef<FJsonObject> FamilyEvidence = MakeShared<FJsonObject>();
		for (const TPair<FString, int32>& Pair : OutReport.UnsupportedOpcodeFamilies)
		{
			FamilyEvidence->SetNumberField(Pair.Key, Pair.Value);
		}
		PreflightEvidence->SetObjectField(TEXT("unsupportedFamilies"), FamilyEvidence);
		TArray<TSharedPtr<FJsonValue>> UnsupportedEvidence;
		for (const FString& Detail : OutReport.UnsupportedOperations)
			UnsupportedEvidence.Add(MakeShared<FJsonValueString>(Detail));
		PreflightEvidence->SetArrayField(TEXT("unsupportedDetails"), UnsupportedEvidence);
		TArray<TSharedPtr<FJsonValue>> IssueEvidence;
		for (const FString& Issue : Issues) IssueEvidence.Add(MakeShared<FJsonValueString>(Issue));
		PreflightEvidence->SetArrayField(TEXT("issues"), IssueEvidence);
		FString EvidenceJson;
		const FString EvidencePath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("kismet-batch-preflight.json"));
		if (!FJsonSerializer::Serialize(PreflightEvidence, TJsonWriterFactory<>::Create(&EvidenceJson)) ||
			!FFileHelper::SaveStringToFile(EvidenceJson, *EvidencePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			UE_LOG(LogTemp, Warning, TEXT("Could not save aggregate preflight evidence: %s"), *EvidencePath);
		}

		if (Issues.Num() > 0)
		{
			OutOnlyCoreObjectResourceBlockers = bHasCoreObjectBlockers && !bHasDependencyObjectBlockers &&
				NonObjectResourceIssueCount == 0 && !OutReport.HasUnsupported();
			const int32 MaxIssuesInMessage = 20;
			TArray<FString> ShownIssues;
			for (int32 Index = 0; Index < FMath::Min(Issues.Num(), MaxIssuesInMessage); ++Index)
			{
				ShownIssues.Add(Issues[Index]);
			}
			UE_LOG(LogTemp, Warning, TEXT("Batch preflight has %d blocking issue(s): %s%s"),
				Issues.Num(), *FString::Join(ShownIssues, TEXT(" | ")),
				Issues.Num() > MaxIssuesInMessage ? TEXT(" | additional issues omitted") : TEXT(""));
			OutError = FString::Printf(TEXT("Batch preflight has %d blocking issue(s): %s%s"),
				Issues.Num(), *FString::Join(ShownIssues, TEXT(" | ")),
				Issues.Num() > MaxIssuesInMessage ? TEXT(" | additional issues omitted") : TEXT(""));
			return false;
		}
		return true;
	}

	bool CreateBlueprints(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		TMap<FString, UBlueprint*>& OutBlueprints, FString& Error)
	{
		for (int32 Index : Order)
		{
			const FStartupBlueprint& Spec = Specs[Index];
			UClass* ParentClass = nullptr;
			if (UBlueprint* const* ParentBlueprint = OutBlueprints.Find(Spec.SuperPath))
			{
				ParentClass = (*ParentBlueprint)->GeneratedClass;
			}
			else
			{
				ParentClass = LoadObject<UClass>(nullptr, *Spec.SuperPath);
			}
			if (ParentClass == nullptr || ParentClass->GetPathName() != Spec.SuperPath)
			{
				Error = FString::Printf(TEXT("Exact parent class '%s' is unavailable for '%s'."), *Spec.SuperPath, *Spec.AssetName);
				return false;
			}
			UPackage* Package = CreatePackage(*Spec.PackagePath);
			if (Package == nullptr)
			{
				Error = FString::Printf(TEXT("Could not create package '%s'."), *Spec.PackagePath);
				return false;
			}
			const EBlueprintType BlueprintType = ParentClass->IsChildOf(UBlueprintFunctionLibrary::StaticClass())
				? BPTYPE_FunctionLibrary : BPTYPE_Normal;
			UBlueprint* Blueprint = FKismetEditorUtilities::CreateBlueprint(ParentClass, Package, FName(*Spec.AssetName),
				BlueprintType, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(), FName(TEXT("StartupBlueprintsImport")));
			if (Blueprint == nullptr || Blueprint->GetPathName() != Spec.BlueprintAssetPath)
			{
				Error = FString::Printf(TEXT("Could not create original Blueprint asset '%s' with generated class '%s'."), *Spec.BlueprintAssetPath, *Spec.ClassPath);
				return false;
			}
			OutBlueprints.Add(Spec.ClassPath, Blueprint);
		}
		return true;
	}

	void RemoveDefaultGraphs(UBlueprint* Blueprint)
	{
		TArray<UEdGraph*> GraphsToRemove = Blueprint->UbergraphPages;
		GraphsToRemove.Append(Blueprint->FunctionGraphs);
		for (UEdGraph* Graph : GraphsToRemove)
		{
			if (Graph != nullptr)
			{
				FBlueprintEditorUtils::RemoveGraph(Blueprint, Graph, EGraphRemoveFlags::None);
			}
		}
	}

	void RemoveFunctionGraphs(UBlueprint* Blueprint)
	{
		if (Blueprint == nullptr) return;
		const TArray<UEdGraph*> GraphsToRemove = Blueprint->FunctionGraphs;
		for (UEdGraph* Graph : GraphsToRemove)
		{
			if (Graph != nullptr)
			{
				FBlueprintEditorUtils::RemoveGraph(Blueprint, Graph, EGraphRemoveFlags::None);
			}
		}
	}

	bool AddProperties(const TArray<FStartupBlueprint>& Specs, TMap<FString, UBlueprint*>& Blueprints,
		FString& Error, bool bBatchMode = false)
	{
        bool bBatchSucceeded = true;
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("properties"));
            const auto RunBatchItem = [&]() -> bool
            {
			UBlueprint* const* BlueprintValue = Blueprints.Find(Spec.ClassPath);
			UBlueprint* Blueprint = BlueprintValue ? *BlueprintValue : nullptr;
			if (Blueprint == nullptr) { Error = FString::Printf(TEXT("Created Blueprint '%s' is unavailable."), *Spec.ClassPath); return false; }
			if (!bBatchMode && Spec.AssetKind != TEXT("World"))
			{
				RemoveDefaultGraphs(Blueprint);
			}
			for (const FStartupProperty& Property : Spec.Properties)
			{
                if (UWidgetBlueprint* WidgetBlueprint = Cast<UWidgetBlueprint>(Blueprint))
                    if (UWidget* Widget = WidgetBlueprint->WidgetTree ? WidgetBlueprint->WidgetTree->FindWidget(FName(*Property.Name)) : nullptr)
                        if (Widget->bIsVariable) continue;
				FEdGraphPinType PinType;
				if (Property.SourceType == TEXT("MulticastInlineDelegateProperty"))
				{
					// This is the exact editor construction used by UE4.27's
					// New Event Dispatcher action; the signature graph links by name.
					PinType.PinCategory = UEdGraphSchema_K2::PC_MCDelegate;
				}
				else if (!BuildPinType(Property.Type, Blueprints, PinType, Error))
				{
					UE_LOG(LogTemp, Warning, TEXT("BuildPinType failed for '%s.%s': %s. Continuing."), *Spec.AssetName, *Property.Name, *Error);
					continue;
				}
				if (!FBlueprintEditorUtils::AddMemberVariable(Blueprint, FName(*Property.Name), PinType))
				{
					UE_LOG(LogTemp, Warning, TEXT("Could not add source property '%s.%s' (may already exist as component/inherited)."), *Spec.AssetName, *Property.Name);
				}
				for (FBPVariableDescription& Variable : Blueprint->NewVariables)
				{
					if (Variable.VarName.ToString() == Property.Name)
					{
						Variable.PropertyFlags = Property.Flags;
						break;
					}
				}
			}
			SetBlueprintMetadata(Spec, Blueprint);
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("properties"), Error);
                bBatchSucceeded = false;
            }
        }
		return bBatchSucceeded;
	}

	class FScopedBlueprintStructuralEditBatch
	{
	public:
		explicit FScopedBlueprintStructuralEditBatch(const TArray<FStartupBlueprint>& Specs,
			const TMap<FString, UBlueprint*>& Blueprints)
		{
			for (const FStartupBlueprint& Spec : Specs)
			{
				UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
				if (Blueprint == nullptr || PreviousStatuses.Contains(Blueprint)) continue;
				PreviousStatuses.Add(Blueprint, Blueprint->Status);
				Blueprint->Status = BS_BeingCreated;
			}
		}

		~FScopedBlueprintStructuralEditBatch()
		{
			Restore();
		}

		void Restore()
		{
			if (bRestored) return;
			for (const TPair<UBlueprint*, EBlueprintStatus>& Pair : PreviousStatuses)
			{
				if (Pair.Key != nullptr) Pair.Key->Status = Pair.Value;
			}
			bRestored = true;
		}

	private:
		TMap<UBlueprint*, EBlueprintStatus> PreviousStatuses;
		bool bRestored = false;
	};

	bool CreateFunctionGraphs(const TArray<FStartupBlueprint>& Specs, TMap<FString, UBlueprint*>& Blueprints,
		FString& Error, bool bBatchMode);
	bool GenerateBatchSkeletons(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error);

	bool ValidateExactSourceDeclarationType(const FTypeShape& Shape,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		if (Shape.Kind == TEXT("array"))
		{
			if (!Shape.Inner.IsValid()) { Error = TEXT("Exact source array declaration has no element type."); return false; }
			return ValidateExactSourceDeclarationType(*Shape.Inner, Blueprints, Error);
		}
		if (Shape.Kind == TEXT("map"))
		{
			if (!Shape.Key.IsValid() || !Shape.Value.IsValid()) { Error = TEXT("Exact source map declaration has no key or value type."); return false; }
			return ValidateExactSourceDeclarationType(*Shape.Key, Blueprints, Error) &&
				ValidateExactSourceDeclarationType(*Shape.Value, Blueprints, Error);
		}
		FString ExpectedPath;
		if (Shape.Kind == TEXT("object") || Shape.Kind == TEXT("interface") ||
			Shape.Kind == TEXT("struct") || Shape.Kind == TEXT("enum")) ExpectedPath = Shape.ObjectPath;
		else if (Shape.Kind == TEXT("class")) ExpectedPath = Shape.MetaClass;
		else if (Shape.Kind == TEXT("delegate"))
		{
			FSimpleMemberReference Reference;
			return ResolveDelegateSignatureReference(Shape, Blueprints, Reference, Error);
		}
		else if (Shape.Kind == TEXT("bool") || Shape.Kind == TEXT("byte") || Shape.Kind == TEXT("int") || Shape.Kind == TEXT("int64") ||
			Shape.Kind == TEXT("float") || Shape.Kind == TEXT("name") || Shape.Kind == TEXT("string") ||
			Shape.Kind == TEXT("text")) return true;
		else
		{
			Error = FString::Printf(TEXT("Exact source declaration type '%s' has no confirmed UE4.27 pin mapping."), *Shape.Kind);
			return false;
		}
		UObject* TypeObject = LoadTypeObject(Shape, Blueprints);
		if (ExpectedPath.IsEmpty() || TypeObject == nullptr || TypeObject->GetPathName() != ExpectedPath)
		{
			Error = FString::Printf(TEXT("Exact source declaration type '%s' did not resolve to its serialized object path '%s'."),
				*Shape.Kind, *ExpectedPath);
			return false;
		}
		if ((Shape.Kind == TEXT("object") || Shape.Kind == TEXT("interface") || Shape.Kind == TEXT("class")) && !Cast<UClass>(TypeObject))
		{
			Error = FString::Printf(TEXT("Exact source declaration type '%s' is not a reflected UClass at '%s'."), *Shape.Kind, *ExpectedPath);
			return false;
		}
		if (Shape.Kind == TEXT("interface") && !Cast<UClass>(TypeObject)->HasAnyClassFlags(CLASS_Interface))
		{
			Error = FString::Printf(TEXT("Exact source declaration interface '%s' is not an interface class."), *ExpectedPath);
			return false;
		}
		if (Shape.Kind == TEXT("struct") && !Cast<UScriptStruct>(TypeObject))
		{
			Error = FString::Printf(TEXT("Exact source struct declaration '%s' is not a UScriptStruct."), *ExpectedPath);
			return false;
		}
		if (Shape.Kind == TEXT("enum") && !Cast<UEnum>(TypeObject))
		{
			Error = FString::Printf(TEXT("Exact source enum declaration '%s' is not a UEnum."), *ExpectedPath);
			return false;
		}
		return true;
	}

	bool BackupSourceDeclarationPackage(const FString& WorkspaceRoot, const FString& PackagePath,
		const FString& AssetName, const FString& BackupName, FString& Error)
	{
		const FString SourceFilename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
		if (!PackagePath.StartsWith(TEXT("/Game/")))
		{
			Error = FString::Printf(TEXT("Refusing to back up non-Game source declaration package '%s'."), *PackagePath);
			return false;
		}
		const FString RelativePackagePath = PackagePath.Mid(6);
		const FString RelativeDirectory = FPaths::GetPath(RelativePackagePath);
		const FString BackupRoot = FPaths::Combine(WorkspaceRoot, TEXT("archive"), BackupName,
			TEXT("VotV_Mobile"), TEXT("Content"), *RelativeDirectory);
		if (!FPaths::FileExists(SourceFilename)) return true;
		IFileManager::Get().MakeDirectory(*BackupRoot, true);
		for (const TCHAR* Extension : { TEXT(".uasset"), TEXT(".uexp"), TEXT(".ubulk"), TEXT(".uptnl") })
		{
			const FString SourceFile = FPaths::ChangeExtension(SourceFilename, Extension);
			if (!FPaths::FileExists(SourceFile)) continue;
			const FString BackupFile = FPaths::Combine(BackupRoot, AssetName + Extension);
			if (!FPaths::FileExists(BackupFile) && IFileManager::Get().Copy(*BackupFile, *SourceFile, true, true) != COPY_OK)
			{
				Error = FString::Printf(TEXT("Could not back up source declaration package file '%s'."), *SourceFile);
				return false;
			}
		}
		return true;
	}

	struct FSourceSupportField
	{
		FStartupProperty Property;
		FString OriginKind;
		FString SourceEvidence;
	};

	struct FSourceSupportClass
	{
		FStartupBlueprint Spec;
		FString AssetKind;
		FString SourceStatus;
		FString SourceExport;
		bool bIsTypedDependencyOnly = false;
		bool bWasCreated = false;
		bool bParentRepaired = false;
		bool bKindRecreated = false;
		TArray<FSourceSupportField> Fields;
		TArray<FStartupFunction> Functions;
	};

	bool VerifySourceDeclarationFunction(UClass* OwnerClass, const FString& OwnerPath,
		const FStartupFunction& SourceFunction, const TMap<FString, UBlueprint*>& Blueprints, FString& Error);

	bool AreExactSourceTypeShapesEqual(const FTypeShape& A, const FTypeShape& B)
	{
		if (A.Kind != B.Kind || A.SourceType != B.SourceType || A.ObjectPath != B.ObjectPath ||
			A.PropertyClass != B.PropertyClass || A.MetaClass != B.MetaClass || A.SignatureFunction != B.SignatureFunction ||
			A.Inner.IsValid() != B.Inner.IsValid() || A.Key.IsValid() != B.Key.IsValid() || A.Value.IsValid() != B.Value.IsValid())
		{
			return false;
		}
		return (!A.Inner.IsValid() || AreExactSourceTypeShapesEqual(*A.Inner, *B.Inner)) &&
			(!A.Key.IsValid() || AreExactSourceTypeShapesEqual(*A.Key, *B.Key)) &&
			(!A.Value.IsValid() || AreExactSourceTypeShapesEqual(*A.Value, *B.Value));
	}

	bool ParseSourceSupportField(const TSharedPtr<FJsonObject>& ClassRecord,
		const TSharedPtr<FJsonObject>& Reference, FSourceSupportField& Out, FString& Error)
	{
		FString FieldName;
		FString ExpectedSourceType;
		FString SourceFieldStatus;
		TSharedPtr<FJsonObject> FieldTypeJson;
		const TSharedPtr<FJsonObject>* ExpectedTypeJson = nullptr;
		TSharedPtr<FJsonObject> Importability;
		const TArray<TSharedPtr<FJsonValue>>* SourceFields = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* Evidence = nullptr;
		TSharedPtr<FJsonObject> SourceField;
		FString SourceType;
		if (!GetString(Reference, TEXT("field"), FieldName) || FieldName.IsEmpty() ||
			!GetString(Reference, TEXT("expected_source_type"), ExpectedSourceType) ||
			!GetString(Reference, TEXT("source_field_status"), SourceFieldStatus) || SourceFieldStatus != TEXT("matched_source_field") ||
			!ClassRecord->TryGetArrayField(TEXT("source_fields"), SourceFields) || SourceFields == nullptr ||
			!Reference->TryGetObjectField(TEXT("expected_type"), ExpectedTypeJson) || ExpectedTypeJson == nullptr || !(*ExpectedTypeJson).IsValid())
		{
			Error = TEXT("A required property reference lacks exact owner, type, or matched-source-field evidence.");
			return false;
		}

		for (const TSharedPtr<FJsonValue>& Value : *SourceFields)
		{
			const TSharedPtr<FJsonObject>* Candidate = nullptr;
			FString CandidateName;
			if (Value.IsValid() && Value->TryGetObject(Candidate) && Candidate != nullptr && Candidate->IsValid() &&
				(*Candidate)->TryGetStringField(TEXT("name"), CandidateName) && CandidateName == FieldName)
			{
				if (SourceField.IsValid())
				{
					Error = FString::Printf(TEXT("Source support class repeats field '%s'."), *FieldName);
					return false;
				}
				SourceField = *Candidate;
			}
		}
		const TSharedPtr<FJsonObject>* FieldType = nullptr;
		const TSharedPtr<FJsonObject>* ImportabilityObject = nullptr;
		if (!SourceField.IsValid() || !SourceField->TryGetStringField(TEXT("source_type"), SourceType) || SourceType != ExpectedSourceType ||
			!SourceField->TryGetObjectField(TEXT("type"), FieldType) || FieldType == nullptr || !(*FieldType).IsValid() ||
			!SourceField->TryGetObjectField(TEXT("importable"), ImportabilityObject) || ImportabilityObject == nullptr || !(*ImportabilityObject).IsValid() ||
			!(*ImportabilityObject)->TryGetStringField(TEXT("status"), SourceFieldStatus) || SourceFieldStatus != TEXT("supported") ||
			!SourceField->TryGetArrayField(TEXT("kind_evidence"), Evidence) || Evidence == nullptr || Evidence->Num() == 0)
		{
			Error = FString::Printf(TEXT("Required source property '%s' has no exact, supported type or origin evidence."), *FieldName);
			return false;
		}
		FieldTypeJson = *FieldType;
		Out.Property.Name = FieldName;
		Out.Property.SourceType = SourceType;
		Out.Property.Json = SourceField;
		FTypeShape ExpectedType;
		if (!ParseShape(FieldTypeJson, Out.Property.Type, Error) ||
			!ParseShape(*ExpectedTypeJson, ExpectedType, Error) ||
			!AreExactSourceTypeShapesEqual(Out.Property.Type, ExpectedType) ||
			!GetString(SourceField, TEXT("flags"), Out.Property.FlagsText) ||
			!ParsePropertyFlags(Out.Property.FlagsText, Out.Property.Flags, Error))
		{
			if (Error.IsEmpty()) Error = FString::Printf(TEXT("Required source property '%s' differs from the AST-required recursive type or has incomplete flags."), *FieldName);
			return false;
		}
		GetString(SourceField, TEXT("kind"), Out.OriginKind);
		if (Out.OriginKind.IsEmpty())
		{
			Error = FString::Printf(TEXT("Required source property '%s' has no source-origin classification."), *FieldName);
			return false;
		}
		TSharedPtr<FJsonObject> EvidenceObject;
		if (!GetObjectValue((*Evidence)[0], EvidenceObject))
		{
			Error = FString::Printf(TEXT("Required source property '%s' has malformed source-origin evidence."), *FieldName);
			return false;
		}
		GetString(EvidenceObject, TEXT("evidence"), Out.SourceEvidence);
		if (Out.SourceEvidence.IsEmpty()) Out.SourceEvidence = Out.OriginKind;
		return true;
	}

	bool SaveSourceSupportBlueprint(UBlueprint* Blueprint, const FString& PackagePath, FString& Error)
	{
		if (Blueprint == nullptr || Blueprint->GetOutermost() == nullptr)
		{
			Error = FString::Printf(TEXT("Cannot save source support Blueprint '%s'."), *PackagePath);
			return false;
		}
		UPackage* Package = Blueprint->GetOutermost();
		const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
		Package->MarkPackageDirty();
		if (!UPackage::SavePackage(Package, Blueprint, RF_Public | RF_Standalone, *Filename,
			GError, nullptr, false, true, SAVE_NoError))
		{
			Error = FString::Printf(TEXT("Could not save source support Blueprint '%s'."), *Filename);
			return false;
		}
		return true;
	}

	bool IsSourceSupportAssetKindCompatible(const UBlueprint* Blueprint, const FString& AssetKind)
	{
		if (Blueprint == nullptr) return false;
		const bool bIsWidgetBlueprint = Cast<UWidgetBlueprint>(Blueprint) != nullptr;
		if (AssetKind == TEXT("WidgetBlueprint")) return bIsWidgetBlueprint;
		if (bIsWidgetBlueprint) return false;
		if (AssetKind == TEXT("BlueprintFunctionLibrary")) return Blueprint->BlueprintType == BPTYPE_FunctionLibrary;
		if (AssetKind == TEXT("Blueprint") || AssetKind == TEXT("ActorBlueprint"))
		{
			return Blueprint->BlueprintType == BPTYPE_Normal;
		}
		return false;
	}

	FString GetObservedSourceSupportAssetKind(const UBlueprint* Blueprint)
	{
		if (Blueprint == nullptr) return TEXT("<missing>");
		if (Cast<UWidgetBlueprint>(Blueprint) != nullptr) return TEXT("WidgetBlueprint");
		if (Blueprint->BlueprintType == BPTYPE_FunctionLibrary) return TEXT("BlueprintFunctionLibrary");
		return TEXT("Blueprint");
	}

	bool IsSourceSupportParentCompatible(const FString& AssetKind, const UClass* ParentClass)
	{
		if (ParentClass == nullptr) return false;
		// A UserWidget parent is source-level evidence that the package must be a
		// UWidgetBlueprint. Never let a generic Blueprint declaration factory
		// materialize a UserWidget descendant with UBlueprint classes.
		const bool bParentIsUserWidget = ParentClass->IsChildOf(UUserWidget::StaticClass());
		if (bParentIsUserWidget != (AssetKind == TEXT("WidgetBlueprint"))) return false;
		return
			(AssetKind != TEXT("WidgetBlueprint") || ParentClass->IsChildOf(UUserWidget::StaticClass())) &&
			(AssetKind != TEXT("BlueprintFunctionLibrary") || ParentClass->IsChildOf(UBlueprintFunctionLibrary::StaticClass())) &&
			(AssetKind != TEXT("ActorBlueprint") || ParentClass->IsChildOf(AActor::StaticClass()));
	}

	UBlueprint* CreateSourceSupportBlueprint(UClass* ParentClass, const FString& AssetKind,
		UObject* Outer, const FName AssetName, const FName CallingContext)
	{
		if (ParentClass == nullptr || !IsSourceSupportParentCompatible(AssetKind, ParentClass)) return nullptr;
		const bool bWidgetBlueprint = ParentClass->IsChildOf(UUserWidget::StaticClass());
		const bool bFunctionLibrary = AssetKind == TEXT("BlueprintFunctionLibrary");
		if (!bWidgetBlueprint && !bFunctionLibrary && AssetKind != TEXT("Blueprint") && AssetKind != TEXT("ActorBlueprint")) return nullptr;
		const EBlueprintType BlueprintType = bFunctionLibrary ? BPTYPE_FunctionLibrary : BPTYPE_Normal;
		TSubclassOf<UBlueprint> BlueprintClass = bWidgetBlueprint ? UWidgetBlueprint::StaticClass() : UBlueprint::StaticClass();
		TSubclassOf<UBlueprintGeneratedClass> GeneratedClass = bWidgetBlueprint
			? UWidgetBlueprintGeneratedClass::StaticClass() : UBlueprintGeneratedClass::StaticClass();
		return FKismetEditorUtilities::CreateBlueprint(ParentClass, Outer, AssetName, BlueprintType,
			BlueprintClass, GeneratedClass, CallingContext);
	}

	// FKismetEditorUtilities::ReplaceBlueprint is not commandlet-safe in this UE 4.27 build:
	// it unconditionally dereferences UAssetEditorSubsystem to close editors. Keep the same
	// source-backed unload/replace/reference-repair lifecycle without the editor-UI step.
	UBlueprint* RecreateSourceSupportBlueprintCommandletSafe(UBlueprint* Target, UBlueprint* ReplacementArchetype,
		TMap<UObject*, UObject*>& BatchRedirects, TArray<TStrongObjectPtr<UObject>>& OldObjectKeepAlive,
		TArray<UBlueprint*>& OldBlueprintsToRetire)
	{
		if (Target == nullptr || ReplacementArchetype == nullptr || Target == ReplacementArchetype ||
			Target->GeneratedClass == nullptr || ReplacementArchetype->GeneratedClass == nullptr ||
			(Target->SkeletonGeneratedClass != nullptr && ReplacementArchetype->SkeletonGeneratedClass == nullptr))
		{
			return nullptr;
		}

		const FName DesiredName = Target->GetFName();
		UPackage* const TargetPackage = Target->GetOutermost();
		if (TargetPackage == nullptr || TargetPackage == GetTransientPackage()) return nullptr;

		UClass* const OldGeneratedClass = Target->GeneratedClass;
		UObject* const OldCDO = OldGeneratedClass->GetDefaultObject(/*bCreateIfNeeded=*/false);
		UClass* const OldSkeletonClass = Target->SkeletonGeneratedClass;
		UObject* const OldSkeletonCDO = OldSkeletonClass != nullptr
			? OldSkeletonClass->GetDefaultObject(/*bCreateIfNeeded=*/false) : nullptr;
		OldObjectKeepAlive.Emplace(Target);
		OldObjectKeepAlive.Emplace(OldGeneratedClass);
		if (OldCDO != nullptr) OldObjectKeepAlive.Emplace(OldCDO);
		if (OldSkeletonClass != nullptr) OldObjectKeepAlive.Emplace(OldSkeletonClass);
		if (OldSkeletonCDO != nullptr) OldObjectKeepAlive.Emplace(OldSkeletonCDO);
		OldBlueprintsToRetire.Add(Target);

		const bool bWasDirty = TargetPackage->IsDirty();
		const FName UnloadedName = MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), DesiredName);
		if (!Target->Rename(*UnloadedName.ToString(), GetTransientPackage(), REN_DontCreateRedirectors | REN_DoNotDirty))
		{
			return nullptr;
		}
		TargetPackage->SetDirtyFlag(bWasDirty);
		Target->SetFlags(RF_Transient);
		Target->ClearFlags(RF_Standalone | RF_Transactional);
		Target->RemoveFromRoot();

		UBlueprint* Replacement = Cast<UBlueprint>(StaticDuplicateObject(ReplacementArchetype, TargetPackage, DesiredName));
		if (Replacement == nullptr || Replacement->GeneratedClass == nullptr ||
			(OldSkeletonClass != nullptr && Replacement->SkeletonGeneratedClass == nullptr))
		{
			return nullptr;
		}

		if (OldGeneratedClass != nullptr) BatchRedirects.Add(OldGeneratedClass, Replacement->GeneratedClass);
		if (OldCDO != nullptr) BatchRedirects.Add(OldCDO, Replacement->GeneratedClass->GetDefaultObject());
		if (OldSkeletonClass != nullptr) BatchRedirects.Add(OldSkeletonClass, Replacement->SkeletonGeneratedClass);
		if (OldSkeletonCDO != nullptr) BatchRedirects.Add(OldSkeletonCDO, Replacement->SkeletonGeneratedClass->GetDefaultObject());
		BatchRedirects.Add(Target, Replacement);
		TargetPackage->SetDirtyFlag(true);
		return Replacement;
	}

	bool MaterializeSourceSupportDeclarationBatch(const FString& WorkspaceRoot, bool bUpdateExisting,
		const TArray<FStartupBlueprint>& CoreSpecs, TMap<FString, UBlueprint*>& CoreBlueprints,
		TMap<FString, UBlueprint*>& RuntimeBlueprints, FString& Error)
	{
		const FString DescriptorPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("startup-support-fields-descriptor.json"));
		FString DescriptorText;
		TSharedPtr<FJsonObject> Root;
		if (!FFileHelper::LoadFileToString(DescriptorText, *DescriptorPath) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(DescriptorText), Root) || !Root.IsValid())
		{
			Error = FString::Printf(TEXT("Cannot read exact source support declaration descriptor '%s'."), *DescriptorPath);
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* ClassRecords = nullptr;
		const TArray<TSharedPtr<FJsonValue>>* TypedDependencies = nullptr;
		TSharedPtr<FJsonObject> Summary;
		int32 RequiredReferenceCount = 0;
		int32 MissingRequiredFields = INDEX_NONE;
		if (!Root->TryGetArrayField(TEXT("classes"), ClassRecords) || ClassRecords == nullptr ||
			!Root->TryGetArrayField(TEXT("typedClassDependencies"), TypedDependencies) || TypedDependencies == nullptr ||
			!GetObject(Root, TEXT("summary"), Summary) ||
			!GetInt(Summary, TEXT("uniqueOwnerFieldReferences"), RequiredReferenceCount) || RequiredReferenceCount <= 0 ||
			!GetInt(Summary, TEXT("classesWithMissingRequiredFieldDeclarations"), MissingRequiredFields) || MissingRequiredFields != 0)
		{
			Error = TEXT("Source support descriptor is incomplete or reports missing required field declarations.");
			return false;
		}

		TMap<FString, UBlueprint*> AllBlueprints = RuntimeBlueprints;
		for (const TPair<FString, UBlueprint*>& Pair : CoreBlueprints) AllBlueprints.Add(Pair.Key, Pair.Value);
		TSet<FString> FullSourceClassPaths;
		for (const FStartupBlueprint& Spec : CoreSpecs) FullSourceClassPaths.Add(Spec.ClassPath);
		// saveSlot has its own complete 104-property source declaration pass below;
		// do not partially enrich it here before that atomic family is applied.
		FullSourceClassPaths.Add(TEXT("/Game/main/saveSlot.saveSlot_C"));
		for (const TPair<FString, UBlueprint*>& Pair : RuntimeBlueprints)
		{
			if (Pair.Value != nullptr && Pair.Value->GeneratedClass != nullptr)
			{
				FullSourceClassPaths.Add(Pair.Value->GeneratedClass->GetPathName());
			}
		}
		TMap<FString, FSourceSupportClass> ClassByPath;
		TSet<FString> SeenClassPaths;
		int32 SeenRequiredReferences = 0;
		for (const TSharedPtr<FJsonValue>& Value : *ClassRecords)
		{
			TSharedPtr<FJsonObject> Record;
			FString ClassPath, PackagePath, ParentPath, AssetKind, SourceStatus;
			bool bFieldsComplete = false;
			if (!GetObjectValue(Value, Record) ||
				!GetString(Record, TEXT("declaration_path"), ClassPath) || ClassPath.IsEmpty() ||
				!GetString(Record, TEXT("package_path"), PackagePath) || !PackagePath.StartsWith(TEXT("/Game/")) ||
				!GetString(Record, TEXT("parent_class"), ParentPath) || ParentPath.IsEmpty() ||
				!GetString(Record, TEXT("class_asset_kind"), AssetKind) ||
				!GetString(Record, TEXT("source_status"), SourceStatus) || SourceStatus != TEXT("complete_ClassExport_LoadedProperties") ||
				!GetBool(Record, TEXT("source_fields_complete"), bFieldsComplete) || !bFieldsComplete || SeenClassPaths.Contains(ClassPath))
			{
				Error = TEXT("Source support descriptor contains an incomplete or duplicate owner class schema.");
				return false;
			}
			SeenClassPaths.Add(ClassPath);
			FSourceSupportClass Work;
			Work.Spec.AssetName = FPackageName::GetShortName(PackagePath);
			Work.Spec.PackagePath = PackagePath;
			Work.Spec.ObjectPath = PackagePath + TEXT(".") + Work.Spec.AssetName;
			Work.Spec.BlueprintAssetPath = Work.Spec.ObjectPath;
			Work.Spec.ClassPath = ClassPath;
			Work.Spec.SuperPath = ParentPath;
			Work.Spec.GraphCompleteness = TEXT("declaration_only_incomplete");
			Work.AssetKind = AssetKind;
			Work.SourceStatus = SourceStatus;
			GetString(Record, TEXT("source_class_export_file"), Work.SourceExport);
			const TArray<TSharedPtr<FJsonValue>>* RequiredRefs = nullptr;
			if (!Record->TryGetArrayField(TEXT("required_property_refs"), RequiredRefs) || RequiredRefs == nullptr)
			{
				Error = FString::Printf(TEXT("Source support class '%s' omits required_property_refs."), *ClassPath);
				return false;
			}
			TSet<FString> FieldNames;
			for (const TSharedPtr<FJsonValue>& RefValue : *RequiredRefs)
			{
				TSharedPtr<FJsonObject> Ref;
				FString RefOwner, FieldName;
				FSourceSupportField Field;
				if (!GetObjectValue(RefValue, Ref) || !GetString(Ref, TEXT("owner_class"), RefOwner) || RefOwner != ClassPath ||
					!GetString(Ref, TEXT("field"), FieldName) || FieldNames.Contains(FieldName) ||
					!ParseSourceSupportField(Record, Ref, Field, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Source support references for '%s' are malformed or duplicated."), *ClassPath);
					return false;
				}
				FieldNames.Add(FieldName);
				++SeenRequiredReferences;
				if (!FullSourceClassPaths.Contains(ClassPath)) Work.Fields.Add(MoveTemp(Field));
			}
			ClassByPath.Add(ClassPath, MoveTemp(Work));
		}
		if (SeenRequiredReferences != RequiredReferenceCount)
		{
			Error = FString::Printf(TEXT("Source support descriptor required-reference count mismatch: saw %d exact refs, summary requires %d."),
				SeenRequiredReferences, RequiredReferenceCount);
			return false;
		}

		for (const TSharedPtr<FJsonValue>& Value : *TypedDependencies)
		{
			TSharedPtr<FJsonObject> Record;
			bool bRequiredByAst = false;
			FString ClassPath, PackagePath, ParentPath, AssetKind, SourceStatus;
			if (!GetObjectValue(Value, Record) || !GetBool(Record, TEXT("required_by_ast"), bRequiredByAst))
			{
				Error = TEXT("Source typed dependency record is malformed.");
				return false;
			}
			if (!bRequiredByAst) continue;
			if (!GetString(Record, TEXT("declaration_path"), ClassPath) || !ClassPath.StartsWith(TEXT("/Game/")) ||
				!GetString(Record, TEXT("package_path"), PackagePath) || !PackagePath.StartsWith(TEXT("/Game/")))
			{
				Error = TEXT("An AST-required Game class type has no exact package/class identity.");
				return false;
			}
			if (ClassByPath.Contains(ClassPath)) continue;
			if (!GetString(Record, TEXT("source_status"), SourceStatus) || SourceStatus != TEXT("exact_ClassExport_available") ||
				!GetString(Record, TEXT("parent_class"), ParentPath) || ParentPath.IsEmpty() ||
				!GetString(Record, TEXT("class_asset_kind"), AssetKind) || AssetKind.IsEmpty())
			{
				Error = FString::Printf(TEXT("AST-required Game class type '%s' has no exact source ClassExport, parent, and asset-kind evidence."), *ClassPath);
				return false;
			}
			FSourceSupportClass Work;
			Work.Spec.AssetName = FPackageName::GetShortName(PackagePath);
			Work.Spec.PackagePath = PackagePath;
			Work.Spec.ObjectPath = PackagePath + TEXT(".") + Work.Spec.AssetName;
			Work.Spec.BlueprintAssetPath = Work.Spec.ObjectPath;
			Work.Spec.ClassPath = ClassPath;
			Work.Spec.SuperPath = ParentPath;
			Work.Spec.GraphCompleteness = TEXT("declaration_only_incomplete");
			Work.AssetKind = AssetKind;
			Work.SourceStatus = SourceStatus;
			Work.bIsTypedDependencyOnly = true;
			GetString(Record, TEXT("source_class_export_file"), Work.SourceExport);
			ClassByPath.Add(ClassPath, MoveTemp(Work));
		}

		// These two BlueprintFunctionLibrary owners are outside the field-owner
		// inventory. Their exact source ClassExports and the six exact signatures
		// are independently recorded in the PAK-backed support metadata/descriptor.
		const FString SupportMetadataPath = FPaths::Combine(WorkspaceRoot, TEXT("dumps"), TEXT("source_support_classes_metadata_batch2.json"));
		FString SupportMetadataText;
		TSharedPtr<FJsonObject> SupportMetadata;
		const TArray<TSharedPtr<FJsonValue>>* SupportDeclarations = nullptr;
		if (!FFileHelper::LoadFileToString(SupportMetadataText, *SupportMetadataPath) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(SupportMetadataText), SupportMetadata) || !SupportMetadata.IsValid() ||
			!SupportMetadata->TryGetArrayField(TEXT("declarations"), SupportDeclarations) || SupportDeclarations == nullptr)
		{
			Error = FString::Printf(TEXT("Cannot read exact BlueprintFunctionLibrary source metadata '%s'."), *SupportMetadataPath);
			return false;
		}
		struct FRequiredSourceFunctionLibrary
		{
			const TCHAR* PackagePath;
			const TCHAR* ClassPath;
			const TCHAR* ExportJson;
		};
		const FRequiredSourceFunctionLibrary RequiredLibraries[] = {
			{ TEXT("/Game/main/lib_getFunc"), TEXT("/Game/main/lib_getFunc.lib_getFunc_C"), TEXT("dumps/source_support_classes_json/main/lib_getFunc.json") },
			{ TEXT("/Game/main/lib_obj"), TEXT("/Game/main/lib_obj.lib_obj_C"), TEXT("dumps/source_support_classes_json/main/lib_obj.json") }
		};
		TSet<FString> FoundLibraryClasses;
		for (const FRequiredSourceFunctionLibrary& Expected : RequiredLibraries)
		{
			for (const TSharedPtr<FJsonValue>& Value : *SupportDeclarations)
			{
				TSharedPtr<FJsonObject> Record;
				FString PackageObjectPath, ClassObjectPath, ParentPath;
				const TSharedPtr<FJsonObject>* Evidence = nullptr;
				FString ExportJson;
				if (!GetObjectValue(Value, Record) || !GetString(Record, TEXT("packageObjectPath"), PackageObjectPath) ||
					PackageObjectPath != Expected.PackagePath) continue;
				if (!Record->TryGetStringField(TEXT("generatedClassObjectPath"), ClassObjectPath) || ClassObjectPath != Expected.ClassPath ||
					!GetString(Record, TEXT("parentClassObjectPath"), ParentPath) || ParentPath != TEXT("/Script/Engine.BlueprintFunctionLibrary") ||
					!Record->TryGetObjectField(TEXT("sourceEvidence"), Evidence) || Evidence == nullptr || !(*Evidence).IsValid() ||
					!(*Evidence)->TryGetStringField(TEXT("exportJson"), ExportJson) || ExportJson != Expected.ExportJson ||
					FoundLibraryClasses.Contains(ClassObjectPath) || ClassByPath.Contains(ClassObjectPath))
				{
					Error = FString::Printf(TEXT("Function-library source identity for '%s' is incomplete, duplicated, or not exact."), Expected.ClassPath);
					return false;
				}
				FSourceSupportClass Work;
				Work.Spec.AssetName = FPackageName::GetShortName(Expected.PackagePath);
				Work.Spec.PackagePath = Expected.PackagePath;
				Work.Spec.ObjectPath = FString(Expected.PackagePath) + TEXT(".") + Work.Spec.AssetName;
				Work.Spec.BlueprintAssetPath = Work.Spec.ObjectPath;
				Work.Spec.ClassPath = Expected.ClassPath;
				Work.Spec.SuperPath = ParentPath;
				Work.Spec.GraphCompleteness = TEXT("declaration_only_incomplete");
				Work.AssetKind = TEXT("BlueprintFunctionLibrary");
				Work.SourceStatus = TEXT("exact_ClassExport_available");
				Work.SourceExport = ExportJson;
				ClassByPath.Add(Expected.ClassPath, MoveTemp(Work));
				FoundLibraryClasses.Add(Expected.ClassPath);
			}
		}
		if (FoundLibraryClasses.Num() != UE_ARRAY_COUNT(RequiredLibraries))
		{
			Error = TEXT("The exact source ClassExports for lib_getFunc and lib_obj are not both present.");
			return false;
		}

		const TArray<TSharedPtr<FJsonValue>>* FunctionRequirements = nullptr;
		if (!Root->TryGetArrayField(TEXT("gameFunctionRequirements"), FunctionRequirements) || FunctionRequirements == nullptr)
		{
			Error = TEXT("Source support descriptor has no exact gameFunctionRequirements list.");
			return false;
		}
		TMap<FString, FString> ExpectedFunctionExports;
		ExpectedFunctionExports.Add(TEXT("/Game/main/lib_getFunc.lib_getFunc_C"), TEXT("dumps/source_support_classes_json/main/lib_getFunc.json"));
		ExpectedFunctionExports.Add(TEXT("/Game/main/lib_obj.lib_obj_C"), TEXT("dumps/source_support_classes_json/main/lib_obj.json"));
		TSet<FString> ExpectedFunctionIdentities;
		ExpectedFunctionIdentities.Add(TEXT("/Game/main/lib_getFunc.lib_getFunc_C:getMainMap"));
		ExpectedFunctionIdentities.Add(TEXT("/Game/main/lib_getFunc.lib_getFunc_C:getSandboxMaps"));
		ExpectedFunctionIdentities.Add(TEXT("/Game/main/lib_obj.lib_obj_C:obj_pawn"));
		ExpectedFunctionIdentities.Add(TEXT("/Game/main/lib_obj.lib_obj_C:obj_phys"));
		ExpectedFunctionIdentities.Add(TEXT("/Game/main/lib_obj.lib_obj_C:obj_static"));
		ExpectedFunctionIdentities.Add(TEXT("/Game/main/lib_obj.lib_obj_C:obj_trigger"));
		TSet<FString> SeenFunctionIdentities;
		for (const TSharedPtr<FJsonValue>& Value : *FunctionRequirements)
		{
			TSharedPtr<FJsonObject> Requirement;
			FString OwnerPath, Method, FunctionPath, DeclaringClass, SourceStatus, ExportJson, FunctionFlagsText;
			bool bBodyMaterialized = true;
			if (!GetObjectValue(Value, Requirement))
			{
				Error = TEXT("A game function requirement row is malformed.");
				return false;
			}
			if (!GetString(Requirement, TEXT("owner_class"), OwnerPath))
			{
				Error = TEXT("A game function requirement has no exact owner class path.");
				return false;
			}
			if (!ExpectedFunctionExports.Contains(OwnerPath)) continue;
			if (!GetString(Requirement, TEXT("method"), Method) || Method.IsEmpty() ||
				!GetString(Requirement, TEXT("function_path"), FunctionPath) || FunctionPath != OwnerPath + TEXT(".") + Method ||
				!GetString(Requirement, TEXT("declaring_class"), DeclaringClass) || DeclaringClass != OwnerPath ||
				!GetString(Requirement, TEXT("source_signature_status"), SourceStatus) || SourceStatus != TEXT("exact_source_UFunction") ||
				!GetBool(Requirement, TEXT("body_materialized"), bBodyMaterialized) || bBodyMaterialized ||
				!GetString(Requirement, TEXT("source_function_export_file"), ExportJson) || ExportJson != ExpectedFunctionExports.FindRef(OwnerPath) ||
				!GetString(Requirement, TEXT("function_flags"), FunctionFlagsText) ||
				!ExpectedFunctionIdentities.Contains(OwnerPath + TEXT(":") + Method) ||
				SeenFunctionIdentities.Contains(OwnerPath + TEXT(":") + Method))
			{
				Error = FString::Printf(TEXT("Source signature evidence for '%s.%s' is incomplete or not exact."), *OwnerPath, *Method);
				return false;
			}
			FStartupFunction Function;
			Function.Name = Method;
			Function.FlagsText = FunctionFlagsText;
			Function.FunctionKind = TEXT("ordinary_function");
			if (!ParseFunctionFlags(Function.FlagsText, Function.Flags, Error)) return false;
			const TArray<TSharedPtr<FJsonValue>>* Parameters = nullptr;
			if (!Requirement->TryGetArrayField(TEXT("parameters"), Parameters) || Parameters == nullptr || Parameters->Num() == 0)
			{
				Error = FString::Printf(TEXT("Exact source signature '%s.%s' has no parameters."), *OwnerPath, *Method);
				return false;
			}
			for (const TSharedPtr<FJsonValue>& ParamValue : *Parameters)
			{
				TSharedPtr<FJsonObject> Param;
				FString ParamName, SourceType, ParamFlags, Direction, ImportStatus;
				TSharedPtr<FJsonObject> TypeJson;
				FTypeShape Shape;
				EPropertyFlags ParsedParamFlags = CPF_None;
				const TSharedPtr<FJsonObject>* Importability = nullptr;
				if (!GetObjectValue(ParamValue, Param) || !GetString(Param, TEXT("name"), ParamName) || ParamName.IsEmpty() ||
					!GetString(Param, TEXT("source_type"), SourceType) ||
					!GetString(Param, TEXT("flags"), ParamFlags) || !ParsePropertyFlags(ParamFlags, ParsedParamFlags, Error) ||
					!GetString(Param, TEXT("direction"), Direction) || (Direction != TEXT("input") && Direction != TEXT("out")) ||
					!GetObject(Param, TEXT("type"), TypeJson) || !ParseShape(TypeJson, Shape, Error) || Shape.SourceType != SourceType ||
					!Param->TryGetObjectField(TEXT("type_importability"), Importability) || Importability == nullptr || !(*Importability).IsValid() ||
					!(*Importability)->TryGetStringField(TEXT("status"), ImportStatus) || ImportStatus != TEXT("supported"))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Parameter type or flags for exact source signature '%s.%s' are unsupported."), *OwnerPath, *Method);
					return false;
				}
				Function.Params.Add(Param);
			}
			FSourceSupportClass& Owner = ClassByPath.FindChecked(OwnerPath);
			Owner.Functions.Add(Function);
			Owner.Spec.Functions.Add(MoveTemp(Function));
			SeenFunctionIdentities.Add(OwnerPath + TEXT(":") + Method);
		}
		if (SeenFunctionIdentities.Num() != ExpectedFunctionIdentities.Num())
		{
			Error = FString::Printf(TEXT("Exact source function declaration batch is incomplete: found %d of %d required signatures."),
				SeenFunctionIdentities.Num(), ExpectedFunctionIdentities.Num());
			return false;
		}

		TArray<FStartupBlueprint> ClassOrderSpecs;
		ClassOrderSpecs.Reserve(ClassByPath.Num());
		for (const TPair<FString, FSourceSupportClass>& Pair : ClassByPath) ClassOrderSpecs.Add(Pair.Value.Spec);
		TArray<int32> ClassOrder;
		if (!BuildTopologicalOrder(ClassOrderSpecs, ClassOrder, Error)) return false;

		struct FSourceSupportKindMismatch
		{
			FString ClassPath;
			FString ActualKind;
			FString ExpectedKind;
		};
		TArray<FSourceSupportKindMismatch> KindMismatches;
		TArray<FString> ProtectedKindMismatches;
		TArray<FString> InvalidAssetIdentities;
		for (int32 Index : ClassOrder)
		{
			const FStartupBlueprint& Spec = ClassOrderSpecs[Index];
			const FSourceSupportClass& Work = ClassByPath.FindChecked(Spec.ClassPath);
			UObject* ExistingAsset = StaticLoadObject(UObject::StaticClass(), nullptr, *Work.Spec.BlueprintAssetPath,
				nullptr, LOAD_NoWarn | LOAD_Quiet);
			UBlueprint* Blueprint = Cast<UBlueprint>(ExistingAsset);
			if (Blueprint == nullptr) Blueprint = AllBlueprints.FindRef(Work.Spec.ClassPath);
			if (Blueprint == nullptr)
			{
				if (ExistingAsset != nullptr)
				{
					const FString ActualObjectKind = ExistingAsset->GetClass() != nullptr
						? ExistingAsset->GetClass()->GetPathName() : TEXT("<unknown UObject class>");
					FSourceSupportKindMismatch& Mismatch = KindMismatches.AddDefaulted_GetRef();
					Mismatch.ClassPath = Work.Spec.ClassPath;
					Mismatch.ActualKind = ActualObjectKind;
					Mismatch.ExpectedKind = Work.AssetKind;
					ProtectedKindMismatches.Add(FString::Printf(TEXT("class='%s' actualObjectClass='%s' expectedKind='%s' (not a UBlueprint; ReplaceBlueprint cannot safely recreate it)"),
						*Work.Spec.ClassPath, *ActualObjectKind, *Work.AssetKind));
					continue;
				}
				if (FullSourceClassPaths.Contains(Work.Spec.ClassPath))
				{
					ProtectedKindMismatches.Add(FString::Printf(TEXT("class='%s' is missing (full-source asset; declaration recreation is forbidden)"),
						*Work.Spec.ClassPath));
				}
				else if (FPackageName::DoesPackageExist(Work.Spec.PackagePath))
				{
					InvalidAssetIdentities.Add(FString::Printf(TEXT("class='%s' has an existing package '%s' but its exact Blueprint asset '%s' cannot be loaded"),
						*Work.Spec.ClassPath, *Work.Spec.PackagePath, *Work.Spec.BlueprintAssetPath));
				}
				continue;
			}
			if (Blueprint->GetPathName() != Work.Spec.BlueprintAssetPath)
			{
				InvalidAssetIdentities.Add(FString::Printf(TEXT("class='%s' actualAsset='%s' expectedAsset='%s'"),
					*Work.Spec.ClassPath, *Blueprint->GetPathName(), *Work.Spec.BlueprintAssetPath));
			}
			if (!IsSourceSupportAssetKindCompatible(Blueprint, Work.AssetKind))
			{
				FSourceSupportKindMismatch& Mismatch = KindMismatches.AddDefaulted_GetRef();
				Mismatch.ClassPath = Work.Spec.ClassPath;
				Mismatch.ActualKind = GetObservedSourceSupportAssetKind(Blueprint);
				Mismatch.ExpectedKind = Work.AssetKind;
				if (FullSourceClassPaths.Contains(Work.Spec.ClassPath))
				{
					ProtectedKindMismatches.Add(FString::Printf(TEXT("class='%s' actualKind='%s' expectedKind='%s' (full-source asset; declaration recreation is forbidden)"),
						*Mismatch.ClassPath, *Mismatch.ActualKind, *Mismatch.ExpectedKind));
				}
			}
		}
		for (const FSourceSupportKindMismatch& Mismatch : KindMismatches)
		{
			UE_LOG(LogTemp, Warning, TEXT("SOURCE_SUPPORT_ASSET_KIND_MISMATCH: class=%s actual=%s expected=%s"),
				*Mismatch.ClassPath, *Mismatch.ActualKind, *Mismatch.ExpectedKind);
		}
		if (InvalidAssetIdentities.Num() > 0 || ProtectedKindMismatches.Num() > 0)
		{
			Error = FString::Printf(TEXT("Source support asset-kind scan found %d kind mismatch(es), %d wrong asset identity(ies), and %d protected full-source mismatch(es); no kind replacement was attempted. %s%s"),
				KindMismatches.Num(), InvalidAssetIdentities.Num(), ProtectedKindMismatches.Num(),
				InvalidAssetIdentities.Num() > 0 ? *FString::Join(InvalidAssetIdentities, TEXT(" | ")) : TEXT(""),
				ProtectedKindMismatches.Num() > 0 ? *FString::Printf(TEXT(" %s"), *FString::Join(ProtectedKindMismatches, TEXT(" | "))) : TEXT(""));
			return false;
		}
		if (KindMismatches.Num() > 0 && !bUpdateExisting)
		{
			Error = FString::Printf(TEXT("Source support asset-kind scan found %d mismatch(es); rerun with -UpdateExisting to recreate the source-declared asset classes."), KindMismatches.Num());
			return false;
		}

		TSet<FString> KindMismatchClassPaths;
		for (const FSourceSupportKindMismatch& Mismatch : KindMismatches)
		{
			KindMismatchClassPaths.Add(Mismatch.ClassPath);
			const FSourceSupportClass& Work = ClassByPath.FindChecked(Mismatch.ClassPath);
			FString BackupError;
			if (!BackupSourceDeclarationPackage(WorkspaceRoot, Work.Spec.PackagePath, Work.Spec.AssetName,
				TEXT("task1-source-support-declaration-backup"), BackupError))
			{
				Error = BackupError;
				return false;
			}
		}

		int32 RecreatedWrongKindAssets = 0;
		TMap<UObject*, UObject*> BatchRedirects;
		TArray<TStrongObjectPtr<UObject>> OldObjectKeepAlive;
		TArray<UBlueprint*> OldBlueprintsToRetire;
		for (int32 Index : ClassOrder)
		{
			const FStartupBlueprint& Spec = ClassOrderSpecs[Index];
			FSourceSupportClass& Work = ClassByPath.FindChecked(Spec.ClassPath);
			const FString AssetObjectPath = Work.Spec.BlueprintAssetPath;
			UBlueprint* Blueprint = Cast<UBlueprint>(StaticLoadObject(UObject::StaticClass(), nullptr, *AssetObjectPath,
				nullptr, LOAD_NoWarn | LOAD_Quiet));
			if (Blueprint == nullptr) Blueprint = AllBlueprints.FindRef(Work.Spec.ClassPath);
			if (Blueprint == nullptr)
			{
				if (FPackageName::DoesPackageExist(Work.Spec.PackagePath))
				{
					Error = FString::Printf(TEXT("Exact source support package '%s' exists but its Blueprint object '%s' cannot be loaded."),
						*Work.Spec.PackagePath, *AssetObjectPath);
					return false;
				}
				if (FullSourceClassPaths.Contains(Work.Spec.ClassPath))
				{
					Error = FString::Printf(TEXT("Full-source Blueprint '%s' is missing; it cannot be recreated as a declaration shell."), *Work.Spec.ClassPath);
					return false;
				}
				UClass* ParentClass = nullptr;
				if (UBlueprint* const* ParentBlueprint = AllBlueprints.Find(Work.Spec.SuperPath)) ParentClass = (*ParentBlueprint)->GeneratedClass;
				if (ParentClass == nullptr) ParentClass = LoadObject<UClass>(nullptr, *Work.Spec.SuperPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
				if (ParentClass == nullptr || ParentClass->GetPathName() != Work.Spec.SuperPath ||
					!IsSourceSupportParentCompatible(Work.AssetKind, ParentClass))
				{
					Error = FString::Printf(TEXT("Exact source parent '%s' is unavailable or incompatible with asset kind '%s' for '%s'."),
						*Work.Spec.SuperPath, *Work.AssetKind, *Work.Spec.ClassPath);
					return false;
				}
				UPackage* Package = CreatePackage(*Work.Spec.PackagePath);
				if (Package == nullptr)
				{
					Error = FString::Printf(TEXT("Could not create exact source support package '%s'."), *Work.Spec.PackagePath);
					return false;
				}
				Package->FullyLoad();
				Blueprint = CreateSourceSupportBlueprint(ParentClass, Work.AssetKind, Package, FName(*Work.Spec.AssetName),
					FName(TEXT("SourceSupportDeclarationBatch")));
				if (Blueprint == nullptr || Blueprint->GetPathName() != AssetObjectPath || Blueprint->GeneratedClass == nullptr ||
					Blueprint->GeneratedClass->GetPathName() != Work.Spec.ClassPath || Blueprint->ParentClass != ParentClass ||
					!IsSourceSupportAssetKindCompatible(Blueprint, Work.AssetKind))
				{
					Error = FString::Printf(TEXT("Could not create exact source support Blueprint '%s' with class '%s', parent '%s', and asset kind '%s'."),
						*AssetObjectPath, *Work.Spec.ClassPath, *Work.Spec.SuperPath, *Work.AssetKind);
					return false;
				}
				Work.bWasCreated = true;
				AllBlueprints.Add(Work.Spec.ClassPath, Blueprint);
				continue;
			}

			if (KindMismatchClassPaths.Contains(Work.Spec.ClassPath))
			{
				UClass* ParentClass = nullptr;
				if (UBlueprint* const* ParentBlueprint = AllBlueprints.Find(Work.Spec.SuperPath)) ParentClass = (*ParentBlueprint)->GeneratedClass;
				if (ParentClass == nullptr) ParentClass = LoadObject<UClass>(nullptr, *Work.Spec.SuperPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
				if (ParentClass == nullptr || ParentClass->GetPathName() != Work.Spec.SuperPath ||
					!IsSourceSupportParentCompatible(Work.AssetKind, ParentClass))
				{
					Error = FString::Printf(TEXT("Cannot recreate source support class '%s': exact source parent '%s' is unavailable or incompatible with asset kind '%s'."),
						*Work.Spec.ClassPath, *Work.Spec.SuperPath, *Work.AssetKind);
					return false;
				}
				UClass* TempBlueprintClass = Work.AssetKind == TEXT("WidgetBlueprint")
					? UWidgetBlueprint::StaticClass() : UBlueprint::StaticClass();
				const FName TempName = MakeUniqueObjectName(GetTransientPackage(), TempBlueprintClass, FName(TEXT("SourceSupportKindRepair")));
				UBlueprint* ReplacementArchetype = CreateSourceSupportBlueprint(ParentClass, Work.AssetKind, GetTransientPackage(), TempName,
					FName(TEXT("SourceSupportAssetKindRepair")));
				if (ReplacementArchetype == nullptr || ReplacementArchetype->GeneratedClass == nullptr ||
					ReplacementArchetype->ParentClass != ParentClass ||
					!IsSourceSupportAssetKindCompatible(ReplacementArchetype, Work.AssetKind))
				{
					Error = FString::Printf(TEXT("Could not construct a source-kind replacement archetype for '%s' (%s)."),
						*Work.Spec.ClassPath, *Work.AssetKind);
					return false;
				}
			UBlueprint* OldBlueprint = Blueprint;
			Blueprint = RecreateSourceSupportBlueprintCommandletSafe(OldBlueprint, ReplacementArchetype,
				BatchRedirects, OldObjectKeepAlive, OldBlueprintsToRetire);
			if (Blueprint == nullptr || Blueprint->GetPathName() != AssetObjectPath || Blueprint->GeneratedClass == nullptr ||
				Blueprint->GeneratedClass->GetPathName() != Work.Spec.ClassPath || Blueprint->ParentClass != ParentClass ||
				!IsSourceSupportAssetKindCompatible(Blueprint, Work.AssetKind))
			{
				Error = FString::Printf(TEXT("Source-kind replacement did not preserve the exact source asset/class/parent for '%s' (expected kind '%s')."),
					*Work.Spec.ClassPath, *Work.AssetKind);
				return false;
			}
			auto ReplaceBlueprintMapValue = [OldBlueprint, Blueprint](TMap<FString, UBlueprint*>& Map)
			{
				for (TPair<FString, UBlueprint*>& Pair : Map)
				{
					if (Pair.Value == OldBlueprint) Pair.Value = Blueprint;
				}
			};
			ReplaceBlueprintMapValue(AllBlueprints);
			ReplaceBlueprintMapValue(CoreBlueprints);
			ReplaceBlueprintMapValue(RuntimeBlueprints);
			Work.bKindRecreated = true;
			Work.bWasCreated = true;
			++RecreatedWrongKindAssets;
			UE_LOG(LogTemp, Display, TEXT("SOURCE_SUPPORT_KIND_RECREATED: class=%s kind=%s parent=%s generated=%s skeleton=%s"),
				*Work.Spec.ClassPath, *Work.AssetKind, *Work.Spec.SuperPath,
				Blueprint->GeneratedClass ? *Blueprint->GeneratedClass->GetPathName() : TEXT("<missing>"),
				Blueprint->SkeletonGeneratedClass ? *Blueprint->SkeletonGeneratedClass->GetPathName() : TEXT("<missing>"));
			}

			const bool bAssetIdentityMatches = Blueprint->GetPathName() == AssetObjectPath;
			const bool bGeneratedClassMatches = Blueprint->GeneratedClass != nullptr &&
				Blueprint->GeneratedClass->GetPathName() == Work.Spec.ClassPath;
			if (!bAssetIdentityMatches || !bGeneratedClassMatches || !IsSourceSupportAssetKindCompatible(Blueprint, Work.AssetKind))
			{
				const FString ActualGeneratedClassPath = Blueprint->GeneratedClass != nullptr
					? Blueprint->GeneratedClass->GetPathName() : TEXT("<null>");
				const FString ActualParentClassPath = Blueprint->ParentClass != nullptr
					? Blueprint->ParentClass->GetPathName() : TEXT("<null>");
				Error = FString::Printf(
					TEXT("Existing source support class '%s' mismatch after the source-kind repair pass: asset='%s', generatedClass='%s', parent='%s', kind='%s'; expected asset='%s', class='%s', parent='%s', kind='%s'."),
					*Work.Spec.ClassPath, *Blueprint->GetPathName(), *ActualGeneratedClassPath, *ActualParentClassPath,
					*GetObservedSourceSupportAssetKind(Blueprint), *AssetObjectPath, *Work.Spec.ClassPath, *Work.Spec.SuperPath, *Work.AssetKind);
				return false;
			}

			const FString ActualParentClassPath = Blueprint->ParentClass != nullptr
				? Blueprint->ParentClass->GetPathName() : TEXT("<null>");
			if (ActualParentClassPath != Work.Spec.SuperPath)
			{
				if (!bUpdateExisting)
				{
					Error = FString::Printf(TEXT("Existing source support class '%s' parent mismatch: asset='%s', actual parent='%s', expected exact source parent='%s'; rerun with -UpdateExisting to repair this source-backed asset."),
						*Work.Spec.ClassPath, *AssetObjectPath, *ActualParentClassPath, *Work.Spec.SuperPath);
					return false;
				}
				UClass* ExpectedParentClass = nullptr;
				if (UBlueprint* const* ParentBlueprint = AllBlueprints.Find(Work.Spec.SuperPath)) ExpectedParentClass = (*ParentBlueprint)->GeneratedClass;
				if (ExpectedParentClass == nullptr) ExpectedParentClass = LoadObject<UClass>(nullptr, *Work.Spec.SuperPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
				if (ExpectedParentClass == nullptr || ExpectedParentClass->GetPathName() != Work.Spec.SuperPath ||
					!IsSourceSupportParentCompatible(Work.AssetKind, ExpectedParentClass))
				{
					Error = FString::Printf(TEXT("Cannot repair source support class '%s': exact source parent '%s' is unavailable or incompatible with asset kind '%s'; current parent remains '%s'."),
						*Work.Spec.ClassPath, *Work.Spec.SuperPath, *Work.AssetKind, *ActualParentClassPath);
					return false;
				}
				FString BackupError;
				if (!BackupSourceDeclarationPackage(WorkspaceRoot, Work.Spec.PackagePath, Work.Spec.AssetName,
					TEXT("task1-source-support-declaration-backup"), BackupError))
				{
					Error = BackupError;
					return false;
				}
				Blueprint->Modify();
				Blueprint->ParentClass = ExpectedParentClass;
				FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
				if (Blueprint->GeneratedClass == nullptr || Blueprint->GeneratedClass->GetPathName() != Work.Spec.ClassPath ||
					Blueprint->GeneratedClass->GetSuperClass() != ExpectedParentClass || Blueprint->ParentClass != ExpectedParentClass ||
					(Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings))
				{
					Error = FString::Printf(TEXT("Source-backed parent repair failed for '%s': actual parent was '%s', exact source parent is '%s', compile status=%d."),
						*Work.Spec.ClassPath, *ActualParentClassPath, *Work.Spec.SuperPath, static_cast<int32>(Blueprint->Status));
					return false;
				}
				Work.bParentRepaired = true;
			}
			AllBlueprints.Add(Work.Spec.ClassPath, Blueprint);
			if (Blueprint->GeneratedClass != nullptr) AllBlueprints.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
			if (Blueprint->SkeletonGeneratedClass != nullptr) AllBlueprints.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
		}

		if (BatchRedirects.Num() > 0)
		{
			TSet<UObject*> RelevantArchiveRoots;
			auto AddArchiveRoot = [&RelevantArchiveRoots](UObject* Object)
			{
				if (Object != nullptr) RelevantArchiveRoots.Add(Object);
			};
			for (const TPair<FString, UBlueprint*>& Pair : AllBlueprints)
			{
				UBlueprint* Blueprint = Pair.Value;
				if (Blueprint == nullptr) continue;
				AddArchiveRoot(Blueprint);
				if (UClass* GeneratedClass = Blueprint->GeneratedClass)
				{
					AddArchiveRoot(GeneratedClass);
					AddArchiveRoot(GeneratedClass->GetDefaultObject(false));
				}
				if (UClass* SkeletonClass = Blueprint->SkeletonGeneratedClass)
				{
					AddArchiveRoot(SkeletonClass);
					AddArchiveRoot(SkeletonClass->GetDefaultObject(false));
				}
			}
			int64 RedirectedReferences = 0;
			for (UObject* ArchiveRoot : RelevantArchiveRoots)
			{
				FArchiveReplaceObjectRef<UObject> Archive(ArchiveRoot, BatchRedirects,
					/*bNullPrivateRefs=*/false, /*bIgnoreOuterRef=*/false, /*bIgnoreArchetypeRef=*/false);
				RedirectedReferences += Archive.GetCount();
				if (Archive.GetCount() > 0 && ArchiveRoot->GetOutermost() != nullptr)
				{
					ArchiveRoot->GetOutermost()->SetDirtyFlag(true);
				}
			}
			for (UBlueprint* OldBlueprint : OldBlueprintsToRetire)
			{
				if (OldBlueprint != nullptr) OldBlueprint->MarkPendingKill();
			}
			UE_LOG(LogTemp, Display, TEXT("SOURCE_SUPPORT_KIND_REDIRECTS_COMPLETE: assets=%d roots=%d references=%lld"),
				OldBlueprintsToRetire.Num(), RelevantArchiveRoots.Num(), RedirectedReferences);
		}
		UE_LOG(LogTemp, Display, TEXT("SOURCE_SUPPORT_ASSET_KIND_SCAN_COMPLETE: sourceClasses=%d mismatches=%d recreated=%d protectedFullAssets=%d"),
			ClassByPath.Num(), KindMismatches.Num(), RecreatedWrongKindAssets, ProtectedKindMismatches.Num());

		TMap<FString, TArray<FEdGraphPinType>> PinTypesByClass;
		TMap<FString, TArray<bool>> FieldChangesByClass;
		TArray<FStartupBlueprint> WorkSpecs;
		TMap<FString, UBlueprint*> WorkBlueprints;
		for (TPair<FString, FSourceSupportClass>& Pair : ClassByPath)
		{
			FSourceSupportClass& Work = Pair.Value;
			UBlueprint* Blueprint = AllBlueprints.FindRef(Work.Spec.ClassPath);
			if (Blueprint == nullptr)
			{
				Error = FString::Printf(TEXT("Exact source support Blueprint '%s' is unavailable after shell creation."), *Work.Spec.ClassPath);
				return false;
			}
			TArray<FEdGraphPinType> PinTypes;
			TArray<bool> Changes;
			bool bNeedsWork = Work.bWasCreated || Work.bParentRepaired;
			for (const FSourceSupportField& Field : Work.Fields)
			{
				FEdGraphPinType PinType;
				if (!ValidateExactSourceDeclarationType(Field.Property.Type, AllBlueprints, Error) ||
					!BuildPinType(Field.Property.Type, AllBlueprints, PinType, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Required exact source field '%s.%s' has an unresolved type."), *Work.Spec.ClassPath, *Field.Property.Name);
					return false;
				}
				FProperty* Existing = Blueprint->GeneratedClass ? FindFProperty<FProperty>(Blueprint->GeneratedClass, FName(*Field.Property.Name)) : nullptr;
				bool bNeedsFieldChange = Existing == nullptr;
				if (Existing != nullptr)
				{
					FString VerifyError;
					if (VerifyPropertyShape(Existing, Field.Property.Type, AllBlueprints, VerifyError) &&
						(Existing->GetPropertyFlags() & Field.Property.Flags) == Field.Property.Flags)
					{
						bNeedsFieldChange = false;
					}
					else if (Existing->GetOwner<UClass>() == Blueprint->GeneratedClass)
					{
						bNeedsFieldChange = true;
					}
					else
					{
						Error = FString::Printf(TEXT("Inherited source field '%s.%s' conflicts with exact source type/flags: %s."),
							*Work.Spec.ClassPath, *Field.Property.Name, *VerifyError);
						return false;
					}
				}
				PinTypes.Add(MoveTemp(PinType));
				Changes.Add(bNeedsFieldChange);
				bNeedsWork |= bNeedsFieldChange;
			}
			TArray<FStartupFunction> FunctionsToAdd;
			for (const FStartupFunction& Function : Work.Functions)
			{
				for (const TSharedPtr<FJsonObject>& Param : Function.Params)
				{
					FTypeShape Shape;
					FEdGraphPinType PinType;
					if (!ParseTypedRowShape(Param, Shape, Error) ||
						!ValidateExactSourceDeclarationType(Shape, AllBlueprints, Error) ||
						!BuildPinType(Shape, AllBlueprints, PinType, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Exact source parameter type for '%s.%s' is unavailable."), *Work.Spec.ClassPath, *Function.Name);
						return false;
					}
				}
			UFunction* ExistingFunction = Blueprint->GeneratedClass
					? Blueprint->GeneratedClass->FindFunctionByName(FName(*Function.Name)) : nullptr;
				if (ExistingFunction != nullptr && ExistingFunction->GetOuter() == Blueprint->GeneratedClass)
				{
					if (!VerifySourceDeclarationFunction(Blueprint->GeneratedClass, Work.Spec.ClassPath, Function, AllBlueprints, Error)) return false;
				}
				else
				{
					FunctionsToAdd.Add(Function);
				}
			}
			Work.Spec.Functions = MoveTemp(FunctionsToAdd);
			bNeedsWork |= Work.Spec.Functions.Num() > 0;
			PinTypesByClass.Add(Work.Spec.ClassPath, MoveTemp(PinTypes));
			FieldChangesByClass.Add(Work.Spec.ClassPath, MoveTemp(Changes));
			if (!bNeedsWork) continue;
			WorkSpecs.Add(Work.Spec);
			WorkBlueprints.Add(Work.Spec.ClassPath, Blueprint);
		}

		TArray<int32> WorkOrder;
		if (WorkSpecs.Num() > 0 && !BuildTopologicalOrder(WorkSpecs, WorkOrder, Error)) return false;
		for (const FStartupBlueprint& Spec : WorkSpecs)
		{
			UBlueprint* Blueprint = WorkBlueprints.FindRef(Spec.ClassPath);
			if (Blueprint == nullptr) continue;
			FString BackupError;
			if (!ClassByPath.FindChecked(Spec.ClassPath).bWasCreated &&
				!BackupSourceDeclarationPackage(WorkspaceRoot, Spec.PackagePath, Spec.AssetName,
					TEXT("task1-source-support-declaration-backup"), BackupError))
			{
				Error = BackupError;
				return false;
			}
		}

		if (WorkSpecs.Num() > 0)
		{
			FScopedBlueprintStructuralEditBatch StructuralEdits(WorkSpecs, WorkBlueprints);
			if (!GenerateBatchSkeletons(WorkSpecs, WorkOrder, WorkBlueprints, Error)) return false;
			for (const FStartupBlueprint& Spec : WorkSpecs)
			{
				FSourceSupportClass& Work = ClassByPath.FindChecked(Spec.ClassPath);
				UBlueprint* Blueprint = WorkBlueprints.FindRef(Spec.ClassPath);
				TArray<FEdGraphPinType>& PinTypes = PinTypesByClass.FindChecked(Spec.ClassPath);
				TArray<bool>& Changes = FieldChangesByClass.FindChecked(Spec.ClassPath);
				for (int32 FieldIndex = 0; FieldIndex < Work.Fields.Num(); ++FieldIndex)
				{
					if (!Changes.IsValidIndex(FieldIndex) || !Changes[FieldIndex]) continue;
					FSourceSupportField& Field = Work.Fields[FieldIndex];
					FBPVariableDescription* ExistingVariable = Blueprint->NewVariables.FindByPredicate(
						[&Field](const FBPVariableDescription& Variable) { return Variable.VarName == FName(*Field.Property.Name); });
					if (ExistingVariable == nullptr)
					{
						if (!FBlueprintEditorUtils::AddMemberVariable(Blueprint, FName(*Field.Property.Name), PinTypes[FieldIndex]))
						{
							Error = FString::Printf(TEXT("Could not add source-backed support property '%s.%s'."), *Spec.ClassPath, *Field.Property.Name);
							return false;
						}
						ExistingVariable = Blueprint->NewVariables.FindByPredicate(
							[&Field](const FBPVariableDescription& Variable) { return Variable.VarName == FName(*Field.Property.Name); });
					}
					if (ExistingVariable == nullptr)
					{
						Error = FString::Printf(TEXT("Could not retain source-backed support property description '%s.%s'."), *Spec.ClassPath, *Field.Property.Name);
						return false;
					}
					ExistingVariable->VarType = PinTypes[FieldIndex];
					ExistingVariable->PropertyFlags = Field.Property.Flags;
					UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
					const FString OriginKey = TEXT("VotV.SourceSupportPropertyOrigin.") + Field.Property.Name;
					const FString OriginValue = FString::Printf(TEXT("kind=%s;sourceClassExport=%s;evidence=%s"),
						*Field.OriginKind, *Work.SourceExport, *Field.SourceEvidence);
					Metadata->SetValue(Blueprint, *OriginKey, *OriginValue);
				}
			}
			if (!CreateFunctionGraphs(WorkSpecs, WorkBlueprints, Error, false)) return false;
		}
		if (WorkSpecs.Num() > 0 && !GenerateBatchSkeletons(WorkSpecs, WorkOrder, WorkBlueprints, Error)) return false;

		for (int32 Index : WorkOrder)
		{
			const FStartupBlueprint& Spec = WorkSpecs[Index];
			UBlueprint* Blueprint = WorkBlueprints.FindRef(Spec.ClassPath);
			if (Blueprint == nullptr) continue;
			FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
			if (Blueprint->GeneratedClass == nullptr || Blueprint->GeneratedClass->GetPathName() != Spec.ClassPath ||
				(Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings))
			{
				Error = FString::Printf(TEXT("Source support declaration batch failed to compile '%s' (status %d)."),
					*Spec.ClassPath, static_cast<int32>(Blueprint->Status));
				return false;
			}
		}

		// Validate reflected field shape only after the ordinary parent-first compile
		// pass; GenerateBlueprintSkeleton(..., true) alone does not guarantee that
		// GeneratedClass has been replaced with the new property layout.
		for (const TPair<FString, UBlueprint*>& Pair : CoreBlueprints)
		{
			if (Pair.Value == nullptr) continue;
			if (Pair.Value->GeneratedClass != nullptr) AllBlueprints.Add(Pair.Value->GeneratedClass->GetPathName(), Pair.Value);
			if (Pair.Value->SkeletonGeneratedClass != nullptr) AllBlueprints.Add(Pair.Value->SkeletonGeneratedClass->GetPathName(), Pair.Value);
			AllBlueprints.Add(Pair.Key, Pair.Value);
		}
		for (TPair<FString, FSourceSupportClass>& Pair : ClassByPath)
		{
			FSourceSupportClass& Work = Pair.Value;
			UBlueprint* Blueprint = WorkBlueprints.FindRef(Work.Spec.ClassPath);
			if (Blueprint == nullptr) Blueprint = AllBlueprints.FindRef(Work.Spec.ClassPath);
			if (Blueprint == nullptr || Blueprint->GeneratedClass == nullptr || Blueprint->GeneratedClass->GetPathName() != Work.Spec.ClassPath)
			{
				Error = FString::Printf(TEXT("Source support class '%s' has no exact generated class after the compile pass."), *Work.Spec.ClassPath);
				return false;
			}
			AllBlueprints.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
			if (Blueprint->SkeletonGeneratedClass != nullptr) AllBlueprints.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
			AllBlueprints.Add(Work.Spec.ClassPath, Blueprint);
		}

		int32 AddedFields = 0;
		int32 VerifiedFields = 0;
		int32 CreatedShells = 0;
		for (TPair<FString, FSourceSupportClass>& Pair : ClassByPath)
		{
			FSourceSupportClass& Work = Pair.Value;
			UBlueprint* Blueprint = AllBlueprints.FindRef(Work.Spec.ClassPath);
			TArray<bool>& Changes = FieldChangesByClass.FindOrAdd(Work.Spec.ClassPath);
			for (int32 FieldIndex = 0; FieldIndex < Work.Fields.Num(); ++FieldIndex)
			{
				FSourceSupportField& Field = Work.Fields[FieldIndex];
				FProperty* Property = FindFProperty<FProperty>(Blueprint->GeneratedClass, FName(*Field.Property.Name));
				if (Property == nullptr || !VerifyPropertyShape(Property, Field.Property.Type, AllBlueprints, Error) ||
					(Property->GetPropertyFlags() & Field.Property.Flags) != Field.Property.Flags)
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Compiled source support property '%s.%s' failed exact type/flag validation."), *Work.Spec.ClassPath, *Field.Property.Name);
					return false;
				}
				if (Changes.IsValidIndex(FieldIndex) && Changes[FieldIndex]) ++AddedFields;
				else ++VerifiedFields;
			}
			for (const FStartupFunction& Function : Work.Functions)
			{
				if (!VerifySourceDeclarationFunction(Blueprint->GeneratedClass, Work.Spec.ClassPath, Function, AllBlueprints, Error)) return false;
			}
			if (Work.bWasCreated) ++CreatedShells;
			if (Blueprint->GeneratedClass != nullptr) RuntimeBlueprints.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
			if (Blueprint->SkeletonGeneratedClass != nullptr) RuntimeBlueprints.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
			RuntimeBlueprints.Add(Work.Spec.ClassPath, Blueprint);
			if (WorkBlueprints.Contains(Work.Spec.ClassPath))
			{
				UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
				Metadata->SetValue(Blueprint, TEXT("VotV.SourceGraphCompleteness"), TEXT("declaration_only_incomplete"));
				Metadata->SetValue(Blueprint, TEXT("VotV.SourceDataCompleteness"), TEXT("partial"));
				Metadata->SetValue(Blueprint, TEXT("VotV.SourceSupportDeclarationDescriptor"), TEXT("reports/startup-support-fields-descriptor.json"));
				Metadata->SetValue(Blueprint, TEXT("VotV.SourceSupportProperties"), *FString::FromInt(Work.Fields.Num()));
				if (Work.Spec.Functions.Num() > 0)
				{
					TArray<FString> AddedFunctionNames;
					for (const FStartupFunction& Function : Work.Spec.Functions) AddedFunctionNames.Add(Function.Name);
					const FString FunctionList = FString::Join(AddedFunctionNames, TEXT(","));
					Metadata->SetValue(Blueprint, TEXT("VotV.SourceSupportFunctions"), *FunctionList);
					Metadata->SetValue(Blueprint, TEXT("VotV.SourceFunctionBodiesOmitted"), *FunctionList);
					Metadata->SetValue(Blueprint, TEXT("VotV.SourceFunctionDeclarationDescriptor"), TEXT("reports/startup-support-fields-descriptor.json#gameFunctionRequirements"));
				}
				if (!SaveSourceSupportBlueprint(Blueprint, Work.Spec.PackagePath, Error)) return false;
			}
		}

		for (const TPair<FString, UBlueprint*>& Pair : CoreBlueprints)
		{
			if (Pair.Value == nullptr) continue;
			if (Pair.Value->GeneratedClass != nullptr) RuntimeBlueprints.Add(Pair.Value->GeneratedClass->GetPathName(), Pair.Value);
			if (Pair.Value->SkeletonGeneratedClass != nullptr) RuntimeBlueprints.Add(Pair.Value->SkeletonGeneratedClass->GetPathName(), Pair.Value);
			RuntimeBlueprints.Add(Pair.Key, Pair.Value);
		}
		UE_LOG(LogTemp, Display, TEXT("SOURCE_SUPPORT_DECLARATIONS_READY: requiredRefs=%d externalFieldsAddedOrCorrected=%d externalFieldsVerified=%d exactTypeShellsCreated=%d classSchemas=%d; core and five full graph assets remain on their dedicated source import paths."),
			RequiredReferenceCount, AddedFields, VerifiedFields, CreatedShells, ClassByPath.Num());
		return true;
	}

	bool VerifySourceDeclarationFunction(UClass* OwnerClass, const FString& OwnerPath,
		const FStartupFunction& SourceFunction, const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		UFunction* Function = OwnerClass ? OwnerClass->FindFunctionByName(FName(*SourceFunction.Name)) : nullptr;
		const uint32 FunctionMask = FUNC_Public | FUNC_Private | FUNC_Protected | FUNC_Static | FUNC_Const |
			FUNC_HasOutParms | FUNC_HasDefaults | FUNC_BlueprintCallable | FUNC_BlueprintEvent | FUNC_BlueprintPure | FUNC_Event;
		// UFunction subobjects use the class member-path separator ':'; the Blueprint
		// asset object itself uses '.', so comparing against OwnerPath + '.Name'
		// incorrectly rejects an otherwise exact generated-class declaration.
		if (Function == nullptr || Function->GetOuter() != OwnerClass || Function->GetPathName() != OwnerPath + TEXT(":") + SourceFunction.Name ||
			(Function->FunctionFlags & FunctionMask) != (SourceFunction.Flags & FunctionMask) ||
			Function->NumParms != SourceFunction.Params.Num())
		{
			Error = FString::Printf(TEXT("Generated function '%s.%s' declaration mismatch: found=%s outer=%s flags=0x%08x expectedFlags=0x%08x params=%d expectedParams=%d."),
				*OwnerPath, *SourceFunction.Name, Function ? *Function->GetPathName() : TEXT("<missing>"),
				Function && Function->GetOuter() ? *Function->GetOuter()->GetPathName() : TEXT("<none>"),
				Function ? uint32(Function->FunctionFlags) : 0u, uint32(SourceFunction.Flags),
				Function ? Function->NumParms : -1, SourceFunction.Params.Num());
			return false;
		}
		int32 ParamIndex = 0;
		const EPropertyFlags ParamMask = CPF_Parm | CPF_OutParm | CPF_ReturnParm | CPF_ReferenceParm | CPF_ConstParm;
		for (TFieldIterator<FProperty> It(Function, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_Parm)) continue;
			if (!SourceFunction.Params.IsValidIndex(ParamIndex))
			{
				Error = FString::Printf(TEXT("Generated function '%s.%s' has extra parameters."), *OwnerPath, *SourceFunction.Name);
				return false;
			}
			const TSharedPtr<FJsonObject>& Param = SourceFunction.Params[ParamIndex++];
			FString Name, Flags;
			FTypeShape Shape;
			EPropertyFlags ExpectedFlags = CPF_None;
			if (!GetString(Param, TEXT("name"), Name) || It->GetName() != Name ||
				!GetString(Param, TEXT("flags"), Flags) || !ParsePropertyFlags(Flags, ExpectedFlags, Error) ||
				(It->GetPropertyFlags() & ParamMask) != (ExpectedFlags & ParamMask) ||
				!ParseTypedRowShape(Param, Shape, Error) || !VerifyPropertyShape(*It, Shape, Blueprints, Error))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("Generated function '%s.%s' parameter '%s' differs from source."), *OwnerPath, *SourceFunction.Name, *Name);
				return false;
			}
		}
		if (ParamIndex != SourceFunction.Params.Num())
		{
			Error = FString::Printf(TEXT("Generated function '%s.%s' omits source parameters."), *OwnerPath, *SourceFunction.Name);
			return false;
		}
		return true;
	}

	bool ApplyExactSourceDeclarationBatch(const FString& WorkspaceRoot, TMap<FString, UBlueprint*>& RuntimeBlueprints, FString& Error)
	{
		const FString DescriptorPath = FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("startup-blueprints-descriptor.json"));
		FString Text;
		TSharedPtr<FJsonObject> Root;
		if (!FFileHelper::LoadFileToString(Text, *DescriptorPath) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid())
		{
			Error = FString::Printf(TEXT("Cannot read exact source declaration descriptor '%s'."), *DescriptorPath);
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* BlueprintRecords = nullptr;
		if (!Root->TryGetArrayField(TEXT("blueprints"), BlueprintRecords) || BlueprintRecords == nullptr)
		{
			Error = TEXT("Source declaration descriptor has no Blueprint records.");
			return false;
		}
		TSharedPtr<FJsonObject> SaveSlotRecord;
		for (const TSharedPtr<FJsonValue>& Value : *BlueprintRecords)
		{
			const TSharedPtr<FJsonObject>* Record = nullptr;
			FString AssetName;
			if (!Value.IsValid() || !Value->TryGetObject(Record) || Record == nullptr || !Record->IsValid()) continue;
			if (!(*Record)->TryGetStringField(TEXT("assetName"), AssetName) || AssetName != TEXT("saveSlot")) continue;
			if (SaveSlotRecord.IsValid()) { Error = TEXT("Source descriptor repeats saveSlot."); return false; }
			SaveSlotRecord = *Record;
		}
		const TArray<TSharedPtr<FJsonValue>>* SourceProperties = nullptr;
		int32 OriginalPropertyCount = INDEX_NONE;
		FString PackagePath, ObjectPath, ClassPath, ParentPath;
		const TSharedPtr<FJsonObject>* ClassRecord = nullptr;
		if (!SaveSlotRecord.IsValid() || !SaveSlotRecord->TryGetStringField(TEXT("packagePath"), PackagePath) ||
			PackagePath != TEXT("/Game/main/saveSlot") ||
			!SaveSlotRecord->TryGetStringField(TEXT("objectPath"), ObjectPath) ||
			ObjectPath != TEXT("/Game/main/saveSlot.saveSlot_C") ||
			!GetInt(SaveSlotRecord, TEXT("originalPropertyCount"), OriginalPropertyCount) || OriginalPropertyCount != 104 ||
			!SaveSlotRecord->TryGetArrayField(TEXT("properties"), SourceProperties) || SourceProperties == nullptr ||
			SourceProperties->Num() != 104 ||
			!SaveSlotRecord->TryGetObjectField(TEXT("class"), ClassRecord) || ClassRecord == nullptr || !ClassRecord->IsValid() ||
			!(*ClassRecord)->TryGetStringField(TEXT("classPath"), ClassPath) || ClassPath != ObjectPath ||
			!(*ClassRecord)->TryGetStringField(TEXT("superPath"), ParentPath) || ParentPath != TEXT("/Script/Engine.SaveGame"))
		{
			Error = TEXT("saveSlot source declaration does not contain its exact original class and complete 104-property schema.");
			return false;
		}
		UBlueprint* SaveSlot = LoadObject<UBlueprint>(nullptr, TEXT("/Game/main/saveSlot.saveSlot"), nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (SaveSlot == nullptr || SaveSlot->GetPathName() != TEXT("/Game/main/saveSlot.saveSlot") ||
			SaveSlot->ParentClass == nullptr || SaveSlot->ParentClass->GetPathName() != TEXT("/Script/Engine.SaveGame") ||
			SaveSlot->GeneratedClass == nullptr || SaveSlot->GeneratedClass->GetPathName() != ClassPath)
		{
			Error = TEXT("Existing saveSlot asset does not match its exact source package, class, and SaveGame parent.");
			return false;
		}

		TMap<FString, UBlueprint*> TypeBlueprints = RuntimeBlueprints;
		TArray<FStartupProperty> Properties;
		TArray<FEdGraphPinType> PinTypes;
		TSet<FString> SourceNames;
		for (int32 Index = 0; Index < SourceProperties->Num(); ++Index)
		{
			TSharedPtr<FJsonObject> PropertyJson;
			FStartupProperty Property;
			FEdGraphPinType PinType;
			if (!GetObjectValue((*SourceProperties)[Index], PropertyJson) || !ParseProperty(PropertyJson, Property, Error) ||
				SourceNames.Contains(Property.Name) || !ValidateExactSourceDeclarationType(Property.Type, TypeBlueprints, Error) ||
				!BuildPinType(Property.Type, TypeBlueprints, PinType, Error))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("saveSlot source property declaration %d is malformed, duplicated, or unsupported."), Index);
				return false;
			}
			SourceNames.Add(Property.Name);
			Properties.Add(MoveTemp(Property));
			PinTypes.Add(MoveTemp(PinType));
		}

		TArray<int32> MissingProperties;
		for (int32 Index = 0; Index < Properties.Num(); ++Index)
		{
			const FStartupProperty& Property = Properties[Index];
			FProperty* Existing = FindFProperty<FProperty>(SaveSlot->GeneratedClass, FName(*Property.Name));
			if (Existing == nullptr) { MissingProperties.Add(Index); continue; }
			EPropertyFlags ExpectedFlags = Property.Flags;
			if (Existing->GetOwner<UClass>() != SaveSlot->GeneratedClass ||
				!VerifyPropertyShape(Existing, Property.Type, TypeBlueprints, Error) ||
				(Existing->GetPropertyFlags() & ExpectedFlags) != ExpectedFlags)
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("Existing saveSlot.%s does not match its exact owner, source type, or source property flags."), *Property.Name);
				return false;
			}
		}
		if (MissingProperties.Num() == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("SOURCE_CLASS_DECLARATION_BATCH_VERIFIED asset=/Game/main/saveSlot.saveSlot_C fields=%d sourceSchema=reports/startup-saveSlot-schema.json"), Properties.Num());
		}
		else
		{
			if (!BackupSourceDeclarationPackage(WorkspaceRoot, PackagePath, TEXT("saveSlot"),
				TEXT("task1-saveSlot-source-declaration-backup"), Error)) return false;
			TArray<FStartupBlueprint> SaveSlotSpecs;
			FStartupBlueprint SaveSlotSpec;
			SaveSlotSpec.AssetName = TEXT("saveSlot"); SaveSlotSpec.PackagePath = PackagePath;
			SaveSlotSpec.ObjectPath = TEXT("/Game/main/saveSlot.saveSlot"); SaveSlotSpec.BlueprintAssetPath = SaveSlotSpec.ObjectPath;
			SaveSlotSpec.ClassPath = ClassPath; SaveSlotSpec.SuperPath = TEXT("/Script/Engine.SaveGame");
			SaveSlotSpecs.Add(SaveSlotSpec);
			TMap<FString, UBlueprint*> SaveSlotBlueprints;
			SaveSlotBlueprints.Add(ClassPath, SaveSlot);
			{
				FScopedBlueprintStructuralEditBatch StructuralEdits(SaveSlotSpecs, SaveSlotBlueprints);
				for (int32 Index : MissingProperties)
				{
					const FStartupProperty& Property = Properties[Index];
					if (!FBlueprintEditorUtils::AddMemberVariable(SaveSlot, FName(*Property.Name), PinTypes[Index]))
					{
						Error = FString::Printf(TEXT("Could not add exact source-backed saveSlot.%s declaration."), *Property.Name);
						return false;
					}
					bool bFlagsAssigned = false;
					for (FBPVariableDescription& Variable : SaveSlot->NewVariables)
					{
						if (Variable.VarName == FName(*Property.Name)) { Variable.PropertyFlags = Property.Flags; bFlagsAssigned = true; break; }
					}
					if (!bFlagsAssigned)
					{
						Error = FString::Printf(TEXT("Could not assign source property flags for saveSlot.%s."), *Property.Name);
						return false;
					}
				}
			}
            FKismetEditorUtilities::CompileBlueprint(SaveSlot, EBlueprintCompileOptions::SkipGarbageCollection);
			if (SaveSlot->GeneratedClass == nullptr || SaveSlot->GeneratedClass->GetPathName() != ClassPath ||
				(SaveSlot->Status != BS_UpToDate && SaveSlot->Status != BS_UpToDateWithWarnings))
			{
				Error = FString::Printf(TEXT("Full source-backed saveSlot property batch failed to compile (status %d)."), static_cast<int32>(SaveSlot->Status));
				return false;
			}
			for (const FStartupProperty& Property : Properties)
			{
				FProperty* Imported = FindFProperty<FProperty>(SaveSlot->GeneratedClass, FName(*Property.Name));
				if (Imported == nullptr || Imported->GetOwner<UClass>() != SaveSlot->GeneratedClass ||
					!VerifyPropertyShape(Imported, Property.Type, TypeBlueprints, Error) ||
					(Imported->GetPropertyFlags() & Property.Flags) != Property.Flags)
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Compiled saveSlot declaration omitted or altered source property '%s'."), *Property.Name);
					return false;
				}
			}
			UPackage* Package = SaveSlot->GetOutermost();
			const FString Filename = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
			UMetaData* Metadata = Package->GetMetaData();
			Metadata->SetValue(SaveSlot, TEXT("VotV.SourceGraphCompleteness"), TEXT("declaration_only_incomplete"));
			Metadata->SetValue(SaveSlot, TEXT("VotV.SourceDataCompleteness"), TEXT("partial"));
			Metadata->SetValue(SaveSlot, TEXT("VotV.SourceDeclarationFieldsAdded"), TEXT("source schema fields; full list in reports/startup-saveSlot-schema.json"));
			Metadata->SetValue(SaveSlot, TEXT("VotV.SourceDeclarationDescriptor"), TEXT("reports/startup-blueprints-descriptor.json"));
			Package->MarkPackageDirty();
			if (!UPackage::SavePackage(Package, SaveSlot, RF_Public | RF_Standalone, *Filename,
				GError, nullptr, false, true, SAVE_NoError))
			{
				Error = FString::Printf(TEXT("Could not save full source-backed saveSlot declaration '%s'."), *Filename);
				return false;
			}
			UE_LOG(LogTemp, Display, TEXT("SOURCE_CLASS_DECLARATION_BATCH_IMPORTED asset=/Game/main/saveSlot.saveSlot_C fields=%d sourceSchema=reports/startup-saveSlot-schema.json graphCompleteness=declaration_only_incomplete"), Properties.Num());
		}

		const TArray<TSharedPtr<FJsonValue>>* SourceClassDeclarations = nullptr;
		if (!Root->TryGetArrayField(TEXT("sourceClassSignatures"), SourceClassDeclarations) || SourceClassDeclarations == nullptr)
		{
			Error = TEXT("Source declaration descriptor omits its source-backed external Blueprint signatures.");
			return false;
		}
		TSharedPtr<FJsonObject> MainPlayerRecord;
		for (const TSharedPtr<FJsonValue>& Value : *SourceClassDeclarations)
		{
			const TSharedPtr<FJsonObject>* Record = nullptr;
			FString AssetName;
			if (!Value.IsValid() || !Value->TryGetObject(Record) || Record == nullptr || !Record->IsValid()) continue;
			if (!(*Record)->TryGetStringField(TEXT("assetName"), AssetName) || AssetName != TEXT("mainPlayer")) continue;
			if (MainPlayerRecord.IsValid()) { Error = TEXT("Source declaration descriptor repeats mainPlayer signature declarations."); return false; }
			MainPlayerRecord = *Record;
		}
		FString MainPlayerPackage, MainPlayerObject, MainPlayerClassPath, MainPlayerParent, MainPlayerCompleteness, MainPlayerSchema;
		const TArray<TSharedPtr<FJsonValue>>* SignatureRecords = nullptr;
		if (!MainPlayerRecord.IsValid() || !MainPlayerRecord->TryGetStringField(TEXT("packagePath"), MainPlayerPackage) ||
			MainPlayerPackage != TEXT("/Game/main/mainPlayer") ||
			!MainPlayerRecord->TryGetStringField(TEXT("objectPath"), MainPlayerObject) || MainPlayerObject != TEXT("/Game/main/mainPlayer.mainPlayer") ||
			!MainPlayerRecord->TryGetStringField(TEXT("classPath"), MainPlayerClassPath) || MainPlayerClassPath != TEXT("/Game/main/mainPlayer.mainPlayer_C") ||
			!MainPlayerRecord->TryGetStringField(TEXT("superPath"), MainPlayerParent) || MainPlayerParent != TEXT("/Script/Engine.Character") ||
			!MainPlayerRecord->TryGetStringField(TEXT("completeness"), MainPlayerCompleteness) || MainPlayerCompleteness != TEXT("declaration_only_incomplete") ||
			!MainPlayerRecord->TryGetStringField(TEXT("sourceSchema"), MainPlayerSchema) || MainPlayerSchema != TEXT("reports/startup-mainPlayer-source-schema.json") ||
			!MainPlayerRecord->TryGetArrayField(TEXT("functions"), SignatureRecords) || SignatureRecords == nullptr || SignatureRecords->Num() != 2)
		{
			Error = TEXT("mainPlayer declaration record does not match its exact source package, class, parent, and two-method signature family.");
			return false;
		}
		UBlueprint* MainPlayer = LoadObject<UBlueprint>(nullptr, *MainPlayerObject, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (MainPlayer == nullptr || MainPlayer->GetPathName() != MainPlayerObject || MainPlayer->ParentClass == nullptr ||
			MainPlayer->ParentClass->GetPathName() != MainPlayerParent || MainPlayer->GeneratedClass == nullptr ||
			MainPlayer->GeneratedClass->GetPathName() != MainPlayerClassPath)
		{
			Error = TEXT("Existing mainPlayer Blueprint does not match its exact source package, class, and Character parent.");
			return false;
		}
		FStartupBlueprint SignatureSpec;
		SignatureSpec.AssetName = TEXT("mainPlayer"); SignatureSpec.PackagePath = MainPlayerPackage;
		SignatureSpec.ObjectPath = MainPlayerObject; SignatureSpec.BlueprintAssetPath = MainPlayerObject;
		SignatureSpec.ClassPath = MainPlayerClassPath; SignatureSpec.SuperPath = MainPlayerParent;
		SignatureSpec.GraphCompleteness = TEXT("declaration_only_incomplete");
		TArray<FStartupFunction> SourceSignatures;
		TSet<FString> SignatureNames;
		TArray<FStartupBlueprint> SignatureSpecs;
		TMap<FString, UBlueprint*> SignatureBlueprints = RuntimeBlueprints;
		for (const TSharedPtr<FJsonValue>& Value : *SignatureRecords)
		{
			TSharedPtr<FJsonObject> FunctionJson;
			FStartupFunction SourceFunction;
			FString Owner, BodyStatus;
			if (!GetObjectValue(Value, FunctionJson) || !ParseFunction(FunctionJson, SourceFunction, Error) ||
				!GetString(FunctionJson, TEXT("owner"), Owner) || Owner != TEXT("mainPlayer_C") ||
				!GetString(FunctionJson, TEXT("sourceBodyStatus"), BodyStatus) || BodyStatus != TEXT("source_bytecode_available_not_imported") ||
				SourceFunction.FunctionKind != TEXT("signature_only") ||
				(SourceFunction.Name != TEXT("addFood") && SourceFunction.Name != TEXT("setActiveInterface")) ||
				SignatureNames.Contains(SourceFunction.Name))
			{
				if (Error.IsEmpty()) Error = TEXT("mainPlayer source signature record is duplicated or lacks exact source owner/body-omitted evidence.");
				return false;
			}
			SignatureNames.Add(SourceFunction.Name);
			SourceFunction.Json = FunctionJson;
			for (const TSharedPtr<FJsonObject>& Param : SourceFunction.Params)
			{
				FTypeShape Shape;
				FEdGraphPinType PinType;
				if (!ParseTypedRowShape(Param, Shape, Error) || !ValidateExactSourceDeclarationType(Shape, SignatureBlueprints, Error) ||
					!BuildPinType(Shape, SignatureBlueprints, PinType, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("mainPlayer.%s parameter type is not source-exact."), *SourceFunction.Name);
					return false;
				}
			}
			SourceSignatures.Add(SourceFunction);
		}
		if (SignatureNames.Num() != 2 || !SignatureNames.Contains(TEXT("addFood")) || !SignatureNames.Contains(TEXT("setActiveInterface")))
		{
			Error = TEXT("mainPlayer source declaration batch must contain exact addFood and setActiveInterface signatures together.");
			return false;
		}
		SignatureBlueprints.Add(MainPlayerClassPath, MainPlayer);
		for (const FStartupFunction& SourceFunction : SourceSignatures)
		{
			UFunction* Existing = MainPlayer->GeneratedClass->FindFunctionByName(FName(*SourceFunction.Name));
			if (Existing != nullptr && !VerifySourceDeclarationFunction(MainPlayer->GeneratedClass, MainPlayerClassPath,
				SourceFunction, SignatureBlueprints, Error)) return false;
			if (Existing == nullptr)
			{
				FStartupFunction* Added = &SignatureSpec.Functions.Add_GetRef(SourceFunction);
				Added->FunctionKind = TEXT("ordinary_function");
			}
		}
		if (SignatureSpec.Functions.Num() > 0)
		{
			if (!BackupSourceDeclarationPackage(WorkspaceRoot, MainPlayerPackage, TEXT("mainPlayer"),
				TEXT("task1-mainPlayer-source-signature-backup"), Error)) return false;
			SignatureSpecs.Add(SignatureSpec);
			SignatureBlueprints.Add(MainPlayerClassPath, MainPlayer);
			{
				FScopedBlueprintStructuralEditBatch StructuralEdits(SignatureSpecs, SignatureBlueprints);
				if (!CreateFunctionGraphs(SignatureSpecs, SignatureBlueprints, Error, false)) return false;
			}
			TArray<int32> SignatureOrder;
			if (!BuildTopologicalOrder(SignatureSpecs, SignatureOrder, Error) ||
				!GenerateBatchSkeletons(SignatureSpecs, SignatureOrder, SignatureBlueprints, Error)) return false;
            FKismetEditorUtilities::CompileBlueprint(MainPlayer, EBlueprintCompileOptions::SkipGarbageCollection);
			if (MainPlayer->GeneratedClass == nullptr || MainPlayer->GeneratedClass->GetPathName() != MainPlayerClassPath ||
				(MainPlayer->Status != BS_UpToDate && MainPlayer->Status != BS_UpToDateWithWarnings))
			{
				Error = FString::Printf(TEXT("mainPlayer source signature declaration batch did not compile (status %d)."), static_cast<int32>(MainPlayer->Status));
				return false;
			}
			for (const FStartupFunction& SourceFunction : SourceSignatures)
			{
				if (!VerifySourceDeclarationFunction(MainPlayer->GeneratedClass, MainPlayerClassPath, SourceFunction, SignatureBlueprints, Error)) return false;
			}
			UPackage* Package = MainPlayer->GetOutermost();
			const FString Filename = FPackageName::LongPackageNameToFilename(MainPlayerPackage, FPackageName::GetAssetPackageExtension());
			UMetaData* Metadata = Package->GetMetaData();
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceGraphCompleteness"), TEXT("declaration_only_incomplete"));
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceDataCompleteness"), TEXT("partial"));
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceDeclarationFunctionsAdded"), TEXT("addFood,setActiveInterface"));
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceFunctionBodiesOmitted"), TEXT("addFood,setActiveInterface"));
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceDeclarationDescriptor"), TEXT("reports/startup-blueprints-descriptor.json#sourceClassSignatures"));
			Package->MarkPackageDirty();
			if (!UPackage::SavePackage(Package, MainPlayer, RF_Public | RF_Standalone, *Filename,
				GError, nullptr, false, true, SAVE_NoError))
			{
				Error = FString::Printf(TEXT("Could not save source-backed mainPlayer signatures '%s'."), *Filename);
				return false;
			}
			if (MainPlayer->GeneratedClass != nullptr) RuntimeBlueprints.Add(MainPlayer->GeneratedClass->GetPathName(), MainPlayer);
			if (MainPlayer->SkeletonGeneratedClass != nullptr) RuntimeBlueprints.Add(MainPlayer->SkeletonGeneratedClass->GetPathName(), MainPlayer);
			RuntimeBlueprints.Add(MainPlayerClassPath, MainPlayer);
			UE_LOG(LogTemp, Display, TEXT("SOURCE_CLASS_SIGNATURE_BATCH_IMPORTED asset=/Game/main/mainPlayer.mainPlayer_C functions=2 graphCompleteness=declaration_only_incomplete bodies=omitted"));
		}
		else
		{
			UPackage* Package = MainPlayer->GetOutermost();
			UMetaData* Metadata = Package->GetMetaData();
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceGraphCompleteness"), TEXT("declaration_only_incomplete"));
			Metadata->SetValue(MainPlayer, TEXT("VotV.SourceDataCompleteness"), TEXT("partial"));
			if (MainPlayer->GeneratedClass != nullptr) RuntimeBlueprints.Add(MainPlayer->GeneratedClass->GetPathName(), MainPlayer);
			if (MainPlayer->SkeletonGeneratedClass != nullptr) RuntimeBlueprints.Add(MainPlayer->SkeletonGeneratedClass->GetPathName(), MainPlayer);
			RuntimeBlueprints.Add(MainPlayerClassPath, MainPlayer);
			UE_LOG(LogTemp, Display, TEXT("SOURCE_CLASS_SIGNATURE_BATCH_VERIFIED asset=/Game/main/mainPlayer.mainPlayer_C functions=2 graphCompleteness=declaration_only_incomplete bodies=omitted"));
		}
		return true;
	}

	bool CreateDelegateSignatureGraphs(const TArray<FStartupBlueprint>& Specs,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
        bool bBatchSucceeded = true;
		const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
		if (Schema == nullptr)
		{
			Error = TEXT("UE4.27 K2 graph schema is unavailable for delegate-signature declarations.");
			return false;
		}

		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("delegate_signatures"));
            const auto RunBatchItem = [&]() -> bool
            {
			UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
			if (Blueprint == nullptr)
			{
				Error = FString::Printf(TEXT("Blueprint '%s' is unavailable for delegate-signature graph creation."), *Spec.ClassPath);
				return false;
			}

			for (const FStartupFunction& Function : Spec.Functions)
			{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, FString(TEXT("delegate_signatures:")) + Function.Name);
            const auto RunBatchItem = [&]() -> bool
            {
				if (Function.FunctionKind != TEXT("delegate_signature")) return true;

				const FStartupProperty* MatchedProperty = nullptr;
				for (const FStartupProperty& Property : Spec.Properties)
				{
					if (Property.Type.Kind != TEXT("delegate") || Property.Type.SignatureFunction != Function.ObjectPath) continue;
					if (MatchedProperty != nullptr)
					{
						Error = FString::Printf(TEXT("Delegate signature '%s' is linked from more than one source property."), *Function.ObjectPath);
						return false;
					}
					MatchedProperty = &Property;
				}
				if (MatchedProperty == nullptr || !IsMulticastDelegateSourceType(MatchedProperty->SourceType) ||
					Function.ObjectPath != Spec.AssetName + TEXT("_C.") + Function.Name ||
					Function.Name != MatchedProperty->Name + TEXT("__DelegateSignature"))
				{
					Error = FString::Printf(TEXT("Delegate signature '%s.%s' does not have an exact source property/signature pair."), *Spec.AssetName, *Function.Name);
					return false;
				}
				if (FBlueprintEditorUtils::GetDelegateSignatureGraphByName(Blueprint, FName(*MatchedProperty->Name)) != nullptr)
				{
					Error = FString::Printf(TEXT("Delegate signature graph '%s.%s' already exists after generated graphs were cleared."),
						*Spec.AssetName, *MatchedProperty->Name);
					return false;
				}

				UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Blueprint, FName(*MatchedProperty->Name),
					UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
				if (Graph == nullptr)
				{
					Error = FString::Printf(TEXT("UE4.27 could not create delegate-signature graph '%s.%s'."), *Spec.AssetName, *MatchedProperty->Name);
					return false;
				}
				Graph->bEditable = false;
				Schema->CreateDefaultNodesForGraph(*Graph);
				Schema->CreateFunctionGraphTerminators(*Graph, static_cast<UClass*>(nullptr));
				Schema->AddExtraFunctionFlags(Graph, static_cast<int32>(Function.Flags & ~FUNC_Delegate));
				Schema->MarkFunctionEntryAsEditable(Graph, true);

				TArray<UK2Node_FunctionEntry*> Entries;
				Graph->GetNodesOfClass(Entries);
				if (Entries.Num() != 1)
				{
					Error = FString::Printf(TEXT("Delegate signature graph '%s.%s' has %d function entries; exactly one is required."),
						*Spec.AssetName, *MatchedProperty->Name, Entries.Num());
					return false;
				}
				UK2Node_FunctionEntry* Entry = Entries[0];
				for (const TSharedPtr<FJsonObject>& Param : Function.Params)
				{
					FString ParamName;
					FString Direction;
					FString Flags;
					FTypeShape Shape;
					FEdGraphPinType PinType;
					if (!GetString(Param, TEXT("name"), ParamName) || ParamName.IsEmpty() ||
						!GetString(Param, TEXT("direction"), Direction) || Direction != TEXT("input") ||
						!GetString(Param, TEXT("flags"), Flags) || !ParseTypedRowShape(Param, Shape, Error) ||
						!BuildPinType(Shape, Blueprints, PinType, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Delegate signature '%s.%s' has an unsupported or incomplete parameter declaration."), *Spec.AssetName, *Function.Name);
						return false;
					}
					PinType.bIsConst = PinType.bIsConst || Flags.Contains(TEXT("CPF_ConstParm"));
					if (Flags.Contains(TEXT("CPF_ReferenceParm"))) PinType.bIsReference = true;
                    if (EnsureExactSourcePin(Entry, FName(*ParamName), PinType, EGPD_Output) == nullptr)
					{
						Error = FString::Printf(TEXT("Could not create exact delegate-signature parameter '%s.%s.%s'."),
							*Spec.AssetName, *Function.Name, *ParamName);
						return false;
					}
				}

				Blueprint->DelegateSignatureGraphs.Add(Graph);
				FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, FString(TEXT("delegate_signatures:")) + Function.Name, Error);
                bBatchSucceeded = false;
            }
        }
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("delegate_signatures"), Error);
                bBatchSucceeded = false;
            }
        }
		return bBatchSucceeded;
	}

	void ClearGeneratedBlueprintForBatch(UBlueprint* Blueprint)
	{
		if (Blueprint == nullptr)
		{
			return;
		}
		TArray<UEdGraph*> DelegateGraphs = Blueprint->DelegateSignatureGraphs;
		for (UEdGraph* Graph : DelegateGraphs)
		{
			if (Graph != nullptr)
			{
				FBlueprintEditorUtils::RemoveGraph(Blueprint, Graph, EGraphRemoveFlags::None);
			}
		}
		TArray<FName> VariableNames;
		for (const FBPVariableDescription& Variable : Blueprint->NewVariables)
		{
			VariableNames.Add(Variable.VarName);
		}
		for (const FName& VariableName : VariableNames)
		{
			FBlueprintEditorUtils::RemoveMemberVariable(Blueprint, VariableName);
		}
		RemoveFunctionGraphs(Blueprint);
		TArray<UEdGraph*> Ubergraphs = Blueprint->UbergraphPages;
		for (UEdGraph* Ubergraph : Ubergraphs)
		{
			if (Ubergraph == nullptr) continue;
			const TArray<UEdGraphNode*> Nodes = Ubergraph->Nodes;
			for (UEdGraphNode* Node : Nodes)
			{
				if (Node != nullptr) Node->DestroyNode();
			}
		}
	}

	bool CreateFunctionGraphs(const TArray<FStartupBlueprint>& Specs, TMap<FString, UBlueprint*>& Blueprints,
		FString& Error, bool bBatchMode = false)
	{
        bool bBatchSucceeded = true;
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("function_signatures"));
            const auto RunBatchItem = [&]() -> bool
            {
			UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
            if (!Blueprint) { Error = TEXT("Exact Blueprint shell is unavailable for function signatures."); return false; }
			for (const FStartupFunction& Function : Spec.Functions)
			{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, FString(TEXT("function_signatures:")) + Function.Name);
            UEdGraph* CreatedGraph = nullptr;
            const auto RunBatchItem = [&]() -> bool
            {
				if (bBatchMode && Function.FunctionKind != TEXT("ordinary_function"))
				{
					return true;
				}
				// A previous temporary event signature can remain in the object's
				// namespace after removal from graph arrays. Retire it explicitly
				// before CreateNewGraph, which otherwise emits a duplicate-name ensure.
				if (UEdGraph* Existing = FindObject<UEdGraph>(Blueprint, *Function.Name))
				{
					if (Blueprint->UbergraphPages.Contains(Existing) || Blueprint->DelegateSignatureGraphs.Contains(Existing))
					{
						Error = FString::Printf(TEXT("Source function '%s.%s' conflicts with an active graph of another kind."), *Spec.ClassPath, *Function.Name);
						return false;
					}
					FBlueprintEditorUtils::RemoveGraph(Blueprint, Existing, EGraphRemoveFlags::None);
					Existing->Rename(nullptr, GetTransientPackage(), REN_DoNotDirty | REN_DontCreateRedirectors);
					Existing->SetFlags(RF_Transient);
				}
				UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Blueprint, FName(*Function.Name),
					UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
                CreatedGraph = Graph;
				FBlueprintEditorUtils::AddFunctionGraph(Blueprint, Graph, true, static_cast<UFunction*>(nullptr));
				UK2Node_FunctionEntry* Entry = nullptr;
				for (UEdGraphNode* Node : Graph->Nodes)
				{
					Entry = Cast<UK2Node_FunctionEntry>(Node);
					if (Entry) break;
				}
				if (Entry == nullptr)
				{
					Error = FString::Printf(TEXT("UE4.27 did not create a function entry for '%s.%s'."), *Spec.AssetName, *Function.Name);
					return false;
				}
				Entry->CustomGeneratedFunctionName = FName(*Function.Name);
				Entry->SetExtraFlags(Function.Flags);
				for (const TSharedPtr<FJsonObject>& LocalJson : Function.Locals)
				{
					FString LocalName;
					TSharedPtr<FJsonObject> TypeJson;
					FTypeShape Shape;
					FBPVariableDescription Local;
					if (!GetString(LocalJson, TEXT("name"), LocalName) ||
						!ParseTypedRowShape(LocalJson, Shape, Error) ||
						!BuildPinType(Shape, Blueprints, Local.VarType, Error))
                    {
                        if (!VotVImportDiagnostics::IsCollecting()) return false;
                        VotVImportDiagnostics::Add(Spec.ClassPath,
                            TEXT("local_declarations:") + Function.Name, LocalName + TEXT(": ") + Error);
                        bBatchSucceeded = false;
                        continue;
                    }
					Local.VarName = FName(*LocalName);
					Local.VarGuid = FGuid::NewGuid();
					Local.PropertyFlags |= CPF_BlueprintVisible;
					Entry->LocalVariables.Add(MoveTemp(Local));
				}
				for (const TSharedPtr<FJsonObject>& Param : Function.Params)
				{
					FString Name;
					FString Direction;
					FString ParamFlags;
					EPropertyFlags ParamPropertyFlags = CPF_None;
					TSharedPtr<FJsonObject> TypeJson;
					FTypeShape Shape;
					FEdGraphPinType PinType;
					if (!GetString(Param, TEXT("name"), Name) || !GetString(Param, TEXT("direction"), Direction) ||
						!GetString(Param, TEXT("flags"), ParamFlags) ||
						!ParsePropertyFlags(ParamFlags, ParamPropertyFlags, Error) ||
						!ParseTypedRowShape(Param, Shape, Error) ||
						!BuildPinType(Shape, Blueprints, PinType, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Exact parameter type for '%s.%s(%s)' could not be resolved."), *Spec.AssetName, *Function.Name, *Name);
						return false;
					}
					const bool bDirectionOutput = Direction == TEXT("output") || Direction == TEXT("out") || Direction == TEXT("return");
					const bool bReferenceOutput = bDirectionOutput &&
						(ParamPropertyFlags & CPF_OutParm) != CPF_None && (ParamPropertyFlags & CPF_ReferenceParm) != CPF_None;
					// UE4.27 treats CPF_OutParm|CPF_ReferenceParm as both an entry
					// value and a write-through output. CreatePinsForFunctionEntryExit
					// emits the function-entry output pin for this pair even when the
					// source descriptor labels the parameter "output".
					if (bDirectionOutput && !bReferenceOutput) continue;
                    if (Name == TEXT("__WorldContext") && Entry->FindPin(FName(*Name), EGPD_Output) != nullptr) continue;
					PinType.bIsConst = PinType.bIsConst || (ParamPropertyFlags & CPF_ConstParm) != CPF_None;
					if ((ParamPropertyFlags & CPF_ReferenceParm) != CPF_None) PinType.bIsReference = true;
                    if (EnsureExactSourcePin(Entry, FName(*Name), PinType, EGPD_Output) == nullptr)
					{
						Error = FString::Printf(TEXT("Could not create exact function input pin '%s.%s.%s'."), *Spec.AssetName, *Function.Name, *Name);
						return false;
					}
				}
				bool bHasOutput = false;
				for (const TSharedPtr<FJsonObject>& Param : Function.Params)
				{
					FString Direction;
					FString ParamFlags;
					EPropertyFlags ParamPropertyFlags = CPF_None;
					if (!GetString(Param, TEXT("direction"), Direction) || !GetString(Param, TEXT("flags"), ParamFlags) ||
						!ParsePropertyFlags(ParamFlags, ParamPropertyFlags, Error)) return false;
					const bool bDirectionOutput = Direction == TEXT("output") || Direction == TEXT("out") || Direction == TEXT("return");
					const bool bReferenceOutput = bDirectionOutput &&
						(ParamPropertyFlags & CPF_OutParm) != CPF_None && (ParamPropertyFlags & CPF_ReferenceParm) != CPF_None;
					bHasOutput |= bDirectionOutput && !bReferenceOutput;
				}
				if (bHasOutput)
				{
					UK2Node_FunctionResult* Result = NewNode<UK2Node_FunctionResult>(Graph, 1);
                    // Allocate only the fresh result's exec pin. Importing a
                    // previous reflected signature here creates stale outputs.
					Result->AllocateDefaultPins();
                    Result->FunctionReference = Entry->FunctionReference;
					for (const TSharedPtr<FJsonObject>& Param : Function.Params)
					{
						FString Name;
						FString Direction;
						FString ParamFlags;
						EPropertyFlags ParamPropertyFlags = CPF_None;
						TSharedPtr<FJsonObject> TypeJson;
						if (!GetString(Param, TEXT("name"), Name) || !GetString(Param, TEXT("direction"), Direction) ||
							!GetString(Param, TEXT("flags"), ParamFlags) || !ParsePropertyFlags(ParamFlags, ParamPropertyFlags, Error)) return false;
						const bool bDirectionOutput = Direction == TEXT("output") || Direction == TEXT("out") || Direction == TEXT("return");
						const bool bReferenceOutput = bDirectionOutput &&
							(ParamPropertyFlags & CPF_OutParm) != CPF_None && (ParamPropertyFlags & CPF_ReferenceParm) != CPF_None;
						if (!bDirectionOutput || bReferenceOutput) continue;
						FTypeShape Shape;
						FEdGraphPinType PinType;
						if (!ParseTypedRowShape(Param, Shape, Error) ||
							!BuildPinType(Shape, Blueprints, PinType, Error) ||
                            EnsureExactSourcePin(Result, FName(*Name), PinType, EGPD_Input) == nullptr)
						{
							Error = FString::Printf(TEXT("Could not create exact function output pin '%s.%s.%s'."), *Spec.AssetName, *Function.Name, *Name);
							return false;
						}
					}
                    // Pure functions still require a reachable Result while
                    // their skeleton is compiled; otherwise output parameters
                    // disappear before their source-backed bodies are emitted.
                    UEdGraphPin* EntryExec = Entry->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
                    UEdGraphPin* ResultExec = Result->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
                    if (!Connect(EntryExec, ResultExec, Error)) return false;
				}
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, FString(TEXT("function_signatures:")) + Function.Name, Error);
                // A failed signature must not leave a half-typed graph for
                // the skeleton compiler. Other exact declarations survive;
                // this missing function remains an explicit batch failure.
                if (CreatedGraph != nullptr && Blueprint->FunctionGraphs.Contains(CreatedGraph))
                {
                    FBlueprintEditorUtils::RemoveGraph(Blueprint, CreatedGraph, EGraphRemoveFlags::None);
                    CreatedGraph->Rename(nullptr, GetTransientPackage(), REN_DoNotDirty | REN_DontCreateRedirectors);
                    CreatedGraph->SetFlags(RF_Transient);
                }
                bBatchSucceeded = false;
            }
        }
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("function_signatures"), Error);
                bBatchSucceeded = false;
            }
        }
		return bBatchSucceeded;
	}

	bool MatchesExactInheritedNativeEventSignature(UFunction* ParentFunction, const FStartupFunction& SourceFunction,
		const TMap<FString, UBlueprint*>& Blueprints)
	{
		if (ParentFunction == nullptr || ParentFunction->GetOuterUClass() == nullptr ||
			!ParentFunction->GetOuterUClass()->HasAnyClassFlags(CLASS_Native) ||
			!ParentFunction->HasAllFunctionFlags(FUNC_Event | FUNC_BlueprintEvent))
		{
			return false;
		}
		const uint32 FunctionMask = FUNC_Public | FUNC_Private | FUNC_Protected | FUNC_Static | FUNC_Const |
			FUNC_HasOutParms | FUNC_HasDefaults | FUNC_BlueprintCallable | FUNC_BlueprintEvent | FUNC_BlueprintPure | FUNC_Event;
		if ((ParentFunction->FunctionFlags & FunctionMask) != (SourceFunction.Flags & FunctionMask) ||
			ParentFunction->NumParms != SourceFunction.Params.Num())
		{
			return false;
		}

		int32 ParamIndex = 0;
		const EPropertyFlags ParamMask = CPF_Parm | CPF_OutParm | CPF_ReturnParm | CPF_ReferenceParm | CPF_ConstParm;
		for (TFieldIterator<FProperty> It(ParentFunction, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_Parm)) continue;
			if (!SourceFunction.Params.IsValidIndex(ParamIndex)) return false;
			const TSharedPtr<FJsonObject>& Param = SourceFunction.Params[ParamIndex++];
			FString Name;
			FString Flags;
			EPropertyFlags ExpectedFlags = CPF_None;
			FTypeShape Shape;
			FString ShapeError;
			if (!GetString(Param, TEXT("name"), Name) || It->GetName() != Name ||
				!GetString(Param, TEXT("flags"), Flags) || !ParsePropertyFlags(Flags, ExpectedFlags, ShapeError) ||
				(It->GetPropertyFlags() & ParamMask) != (ExpectedFlags & ParamMask) ||
				!ParseTypedRowShape(Param, Shape, ShapeError) || !VerifyPropertyShape(*It, Shape, Blueprints, ShapeError))
			{
				return false;
			}
		}
		return ParamIndex == SourceFunction.Params.Num();
	}

	bool CreateEventWrapperSignatureGraphs(const TArray<FStartupBlueprint>& Specs,
		TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
        bool bBatchSucceeded = true;
		TArray<FStartupBlueprint> DeclarationSpecs;
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("event_wrapper_signatures"));
            const auto RunBatchItem = [&]() -> bool
            {
			FStartupBlueprint DeclarationSpec = Spec;
			DeclarationSpec.Functions.Reset();
			for (const FStartupFunction& Function : Spec.Functions)
			{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, FString(TEXT("event_wrapper_signatures:")) + Function.Name);
            const auto RunBatchItem = [&]() -> bool
            {
				if (Function.FunctionKind != TEXT("ubergraph_entry_wrapper")) return true;
				UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
				UClass* ParentClass = Blueprint != nullptr ? Blueprint->ParentClass : nullptr;
				UFunction* ParentFunction = ParentClass != nullptr
					? ParentClass->FindFunctionByName(FName(*Function.Name)) : nullptr;
				if (ParentFunction != nullptr && ParentFunction->GetOuterUClass() != nullptr &&
					ParentFunction->GetOuterUClass()->HasAnyClassFlags(CLASS_Native))
				{
					if (!MatchesExactInheritedNativeEventSignature(ParentFunction, Function, Blueprints))
					{
						Error = FString::Printf(TEXT("Inherited native event wrapper '%s.%s' differs from its exact source name/signature; refusing to create a duplicate temporary function graph."),
							*Spec.ClassPath, *Function.Name);
						return false;
					}
					return true;
				}
				FStartupFunction Declaration = Function;
				Declaration.FunctionKind = TEXT("ordinary_function");
				for (const TSharedPtr<FJsonObject>& Param : Declaration.Params)
				{
					FTypeShape Shape;
					FEdGraphPinType PinType;
					if (!ParseTypedRowShape(Param, Shape, Error) ||
						!ValidateExactSourceDeclarationType(Shape, Blueprints, Error) ||
						!BuildPinType(Shape, Blueprints, PinType, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Event wrapper signature '%s.%s' contains a non-exact source type."), *Spec.AssetName, *Function.Name);
						return false;
					}
				}
				DeclarationSpec.Functions.Add(MoveTemp(Declaration));
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, FString(TEXT("event_wrapper_signatures:")) + Function.Name, Error);
                bBatchSucceeded = false;
            }
        }
			if (DeclarationSpec.Functions.Num() > 0) DeclarationSpecs.Add(MoveTemp(DeclarationSpec));
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("event_wrapper_signatures"), Error);
                bBatchSucceeded = false;
            }
        }
		if (DeclarationSpecs.Num() == 0) return bBatchSucceeded;
		const bool bCreated = CreateFunctionGraphs(DeclarationSpecs, Blueprints, Error, false);
        return bCreated && bBatchSucceeded;
	}

	void RemoveEventWrapperSignatureGraphs(const TArray<FStartupBlueprint>& Specs,
		const TMap<FString, UBlueprint*>& Blueprints)
	{
		for (const FStartupBlueprint& Spec : Specs)
		{
			UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
			if (Blueprint == nullptr) continue;
			for (const FStartupFunction& Function : Spec.Functions)
			{
				if (Function.FunctionKind != TEXT("ubergraph_entry_wrapper")) continue;
				for (UEdGraph* Graph : Blueprint->FunctionGraphs)
				{
					if (Graph != nullptr && Graph->GetName() == Function.Name)
					{
						FBlueprintEditorUtils::RemoveGraph(Blueprint, Graph, EGraphRemoveFlags::None);
						break;
					}
				}
			}
		}
	}

	bool GetOrCreateBatchEventGraph(UBlueprint* Blueprint, bool bRequired, UEdGraph*& OutGraph, FString& Error)
	{
		OutGraph = nullptr;
		if (Blueprint == nullptr)
		{
			Error = TEXT("Cannot resolve an EventGraph from a null Blueprint.");
			return false;
		}
		TArray<UEdGraph*> Candidates;
		for (UEdGraph* Graph : Blueprint->UbergraphPages)
		{
			if (Graph != nullptr && Graph->GetSchema() != nullptr &&
				Graph->GetSchema()->GetGraphType(Graph) == GT_Ubergraph)
			{
				Candidates.Add(Graph);
			}
		}
		if (Candidates.Num() > 1)
		{
			Error = FString::Printf(TEXT("Blueprint '%s' has %d ubergraph pages; the cooked descriptor has no exact page identity to choose one."),
				*Blueprint->GetPathName(), Candidates.Num());
			return false;
		}
		if (Candidates.Num() == 1)
		{
			OutGraph = Candidates[0];
			return true;
		}
		if (!bRequired)
		{
			return true;
		}

		// EventGraph is UE4.27's standard K2 ubergraph page name; source node names,
		// GUIDs, and visual layout are not inferred from cooked bytecode.
		UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Blueprint, FName(TEXT("EventGraph")),
			UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
		if (Graph == nullptr)
		{
			Error = FString::Printf(TEXT("UE4.27 could not create the standard ubergraph page for '%s'."), *Blueprint->GetPathName());
			return false;
		}
		FBlueprintEditorUtils::AddUbergraphPage(Blueprint, Graph);
		OutGraph = Graph;
		return true;
	}

	bool BuildUbergraphLocalPinTypes(const TArray<FStartupBlueprint>& Specs,
		const TMap<FString, UBlueprint*>& Blueprints,
		TMap<FString, TMap<FName, FEdGraphPinType>>& OutLocalsByFunction, FString& Error)
	{
        bool bBatchSucceeded = true;
		OutLocalsByFunction.Reset();
		TSet<FString> SeenUbergraphFunctions;
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("ubergraph_local_types"));
            const auto RunBatchItem = [&]() -> bool
            {
			for (const FStartupFunction& Function : Spec.Functions)
			{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, FString(TEXT("ubergraph_local_types:")) + Function.Name);
            const auto RunBatchItem = [&]() -> bool
            {
				if (Function.FunctionKind != TEXT("ubergraph")) return true;
				if (SeenUbergraphFunctions.Contains(Function.Name))
				{
					Error = FString::Printf(TEXT("Ubergraph function name '%s' occurs in multiple assets; the source-name-only local type map would be ambiguous."), *Function.Name);
					return false;
				}
				SeenUbergraphFunctions.Add(Function.Name);
				TMap<FName, FEdGraphPinType>& FunctionLocals = OutLocalsByFunction.FindOrAdd(Function.Name);
				for (const TSharedPtr<FJsonObject>& LocalJson : Function.Locals)
				{
					FString LocalName;
					TSharedPtr<FJsonObject> TypeJson;
					FTypeShape Shape;
					FEdGraphPinType PinType;
					if (!GetString(LocalJson, TEXT("name"), LocalName) || LocalName.IsEmpty() ||
						!ParseTypedRowShape(LocalJson, Shape, Error) ||
						!BuildPinType(Shape, Blueprints, PinType, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Ubergraph '%s' has a local without an exact name/type."), *Function.Name);
						return false;
					}
					const FName Key(*LocalName);
					if (FunctionLocals.Contains(Key))
					{
						Error = FString::Printf(TEXT("Ubergraph '%s' repeats local variable '%s'."), *Function.Name, *LocalName);
						return false;
					}
					FunctionLocals.Add(Key, PinType);
				}
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, FString(TEXT("ubergraph_local_types:")) + Function.Name, Error);
                bBatchSucceeded = false;
            }
        }
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("ubergraph_local_types"), Error);
                bBatchSucceeded = false;
            }
        }
		return bBatchSucceeded;
	}

	bool BuildEventWrapperPinTypes(const FStartupBlueprint& Spec,
		const TMap<FString, UBlueprint*>& Blueprints,
		TMap<FString, TMap<FName, FEdGraphPinType>>& OutPinsByWrapper, FString& Error)
	{
		OutPinsByWrapper.Reset();
		for (const FStartupFunction& Function : Spec.Functions)
		{
			if (Function.FunctionKind != TEXT("ubergraph_entry_wrapper")) continue;
			if (OutPinsByWrapper.Contains(Function.Name))
			{
				Error = FString::Printf(TEXT("Event wrapper name '%s' is duplicated in asset '%s'."), *Function.Name, *Spec.AssetName);
				return false;
			}
			TMap<FName, FEdGraphPinType>& WrapperPins = OutPinsByWrapper.FindOrAdd(Function.Name);
			for (const TSharedPtr<FJsonObject>& Param : Function.Params)
			{
				FString Name;
				FString Flags;
				TSharedPtr<FJsonObject> TypeJson;
				FTypeShape Shape;
				FEdGraphPinType PinType;
				if (!GetString(Param, TEXT("name"), Name) || Name.IsEmpty() ||
					!GetString(Param, TEXT("flags"), Flags) ||
					!ParseTypedRowShape(Param, Shape, Error) ||
					!BuildPinType(Shape, Blueprints, PinType, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Exact event wrapper parameter '%s.%s(%s)' has an unresolved type."), *Spec.AssetName, *Function.Name, *Name);
					return false;
				}
				PinType.bIsConst = PinType.bIsConst || Flags.Contains(TEXT("CPF_ConstParm"));
				if (Flags.Contains(TEXT("CPF_ReferenceParm"))) PinType.bIsReference = true;
				const FName ParamName(*Name);
				if (WrapperPins.Contains(ParamName))
				{
					Error = FString::Printf(TEXT("Event wrapper '%s.%s' repeats parameter '%s'."), *Spec.AssetName, *Function.Name, *Name);
					return false;
				}
				WrapperPins.Add(ParamName, PinType);
			}
		}
		return true;
	}

	struct FPreparedBatchEventEntryState
	{
		TMap<FString, TMap<FName, FEdGraphPinType>> UbergraphLocalsByFunction;
		TMap<FString, TMap<FString, TMap<FName, FEdGraphPinType>>> WrapperPinTypesByClass;
		TMap<FString, TMap<FName, UK2Node_Event*>> PreparedEventNodesByClass;
		bool bPrepared = false;
	};

	void RefreshBatchClassPathMap(TMap<FString, UBlueprint*>& Blueprints)
	{
		TArray<UBlueprint*> MappedBlueprints;
		TSet<UBlueprint*> SeenBlueprints;
		for (const TPair<FString, UBlueprint*>& Pair : Blueprints)
		{
			if (Pair.Value != nullptr && !SeenBlueprints.Contains(Pair.Value))
			{
				SeenBlueprints.Add(Pair.Value);
				MappedBlueprints.Add(Pair.Value);
			}
		}
		for (UBlueprint* Blueprint : MappedBlueprints)
		{
			if (Blueprint->GeneratedClass != nullptr) Blueprints.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
			if (Blueprint->SkeletonGeneratedClass != nullptr) Blueprints.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
		}
	}

	bool PrepareBatchEventEntrySignatures(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		TMap<FString, UBlueprint*>& Blueprints, VotVAssetTools::FGraphEmissionReport& OutReport,
		FPreparedBatchEventEntryState& OutState, FString& Error)
	{
        bool bBatchSucceeded = true;
		OutState = FPreparedBatchEventEntryState();
		if (!BuildUbergraphLocalPinTypes(Specs, Blueprints, OutState.UbergraphLocalsByFunction, Error))
        {
            if (!VotVImportDiagnostics::IsCollecting()) return false;
            bBatchSucceeded = false;
        }

		bool bHasEventFunctions = false;
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("event_signatures"));
            const auto RunBatchItem = [&]() -> bool
            {
			for (const FStartupFunction& Function : Spec.Functions)
			{
				bHasEventFunctions |= Function.FunctionKind == TEXT("ubergraph") ||
					Function.FunctionKind == TEXT("ubergraph_entry_wrapper");
			}
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("event_signatures"), Error);
                bBatchSucceeded = false;
            }
        }
		if (bHasEventFunctions)
		{
			FScopedBlueprintStructuralEditBatch StructuralEdits(Specs, Blueprints);
			for (const FStartupBlueprint& Spec : Specs)
			{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("event_signatures"));
            const auto RunBatchItem = [&]() -> bool
            {
				bool bSpecHasEventFunctions = false;
				TArray<TSharedPtr<FJsonObject>> FunctionDescriptors;
				for (const FStartupFunction& Function : Spec.Functions)
				{
					FunctionDescriptors.Add(Function.Json);
					bSpecHasEventFunctions |= Function.FunctionKind == TEXT("ubergraph") ||
						Function.FunctionKind == TEXT("ubergraph_entry_wrapper");
				}
				if (!bSpecHasEventFunctions) return true;
                if (VotVImportDiagnostics::IsCollecting() && HasSourceSkeletonPrerequisiteErrors(Spec.ClassPath))
                {
                    Error = TEXT("Event node creation deferred until the class's reflected declarations are valid.");
                    return false;
                }

				UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
				UEdGraph* EventGraph = nullptr;
				TMap<FString, TMap<FName, FEdGraphPinType>>& WrapperParameterPinTypes =
					OutState.WrapperPinTypesByClass.FindOrAdd(Spec.ClassPath);
				TMap<FName, UK2Node_Event*>& PreparedEventNodes = OutState.PreparedEventNodesByClass.FindOrAdd(Spec.ClassPath);
				if (Blueprint == nullptr || !GetOrCreateBatchEventGraph(Blueprint, true, EventGraph, Error) || EventGraph == nullptr ||
					!BuildEventWrapperPinTypes(Spec, Blueprints, WrapperParameterPinTypes, Error) ||
					!VotVAssetTools::FKismetBatchGraphEmitter::EmitUbergraphEventGraph(
						Blueprint, EventGraph, Spec.Json, FunctionDescriptors, OutState.UbergraphLocalsByFunction,
						WrapperParameterPinTypes, Blueprints, OutReport, Error, true, nullptr, &PreparedEventNodes))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Exact event-entry signature preparation failed for '%s'."), *Spec.AssetName);
					return false;
				}
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("event_signatures"), Error);
                bBatchSucceeded = false;
            }
        }
			RemoveEventWrapperSignatureGraphs(Specs, Blueprints);
		}

		if (!GenerateBatchSkeletons(Specs, Order, Blueprints, Error))
        {
            if (!VotVImportDiagnostics::IsCollecting()) return false;
            bBatchSucceeded = false;
        }
		for (const TPair<FString, TMap<FName, UK2Node_Event*>>& ClassEntries : OutState.PreparedEventNodesByClass)
		{
			for (const TPair<FName, UK2Node_Event*>& Entry : ClassEntries.Value)
			{
            VotVImportDiagnostics::FScope ItemScope(ClassEntries.Key, FString(TEXT("event_entry:")) + Entry.Key.ToString());
            const auto RunBatchItem = [&]() -> bool
            {
				UK2Node_Event* EventNode = Entry.Value;
				if (EventNode == nullptr || EventNode->GetFunctionName() != Entry.Key)
				{
					Error = FString::Printf(TEXT("Prepared event signature '%s.%s' lost its source node before dependency body emission."),
						*ClassEntries.Key, *Entry.Key.ToString());
					return false;
				}
				if (EventNode->bOverrideFunction)
				{
					// Parent event pins are resolved from the current native/interface
					// signature; reconstruct only after the final parent-first skeleton.
					EventNode->ReconstructNode();
				}
				else if (UK2Node_CustomEvent* CustomEventNode = Cast<UK2Node_CustomEvent>(EventNode))
				{
					// Custom wrapper parameters live in UserDefinedPins. Reconstruct after
					// the final skeleton so KismetCompiler copies that exact signature into
					// its intermediate FunctionEntry.
					CustomEventNode->ReconstructNode();
				}
				else
				{
					// Retain the generic event path for inherited/non-custom entries.
					EventNode->UpdateDelegatePin(true);
				}
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(ClassEntries.Key, FString(TEXT("event_entry:")) + Entry.Key.ToString(), Error);
                bBatchSucceeded = false;
            }
        }
		}
		RefreshBatchClassPathMap(Blueprints);
		OutState.bPrepared = true;
		return bBatchSucceeded;
	}

	bool EmitBatchFunctionBodies(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		TMap<FString, UBlueprint*>& Blueprints, VotVAssetTools::FGraphEmissionReport& OutReport,
		FString& Error, FPreparedBatchEventEntryState* PreparedEntries = nullptr)
	{
        bool bBatchSucceeded = true;
		FPreparedBatchEventEntryState LocalPreparedEntries;
		if (PreparedEntries == nullptr) PreparedEntries = &LocalPreparedEntries;
		if (!PreparedEntries->bPrepared && !PrepareBatchEventEntrySignatures(Specs, Order, Blueprints, OutReport, *PreparedEntries, Error))
        {
            if (!VotVImportDiagnostics::IsCollecting()) return false;
            bBatchSucceeded = false;
        }

		TMap<FString, TSharedPtr<FJsonObject>> SourceFunctionDescriptors = SessionSourceFunctionDescriptors;
		for (const FStartupBlueprint& SourceSpec : Specs)
		{
			TArray<FString> OwnerPaths;
			OwnerPaths.Add(SourceSpec.ClassPath);
			if (UBlueprint* SourceBlueprint = Blueprints.FindRef(SourceSpec.ClassPath))
			{
				if (SourceBlueprint->GeneratedClass != nullptr) OwnerPaths.AddUnique(SourceBlueprint->GeneratedClass->GetPathName());
				if (SourceBlueprint->SkeletonGeneratedClass != nullptr) OwnerPaths.AddUnique(SourceBlueprint->SkeletonGeneratedClass->GetPathName());
			}
			for (const FStartupFunction& SourceFunction : SourceSpec.Functions)
			{
				for (const FString& OwnerPath : OwnerPaths)
				{
					const FString Key = OwnerPath + TEXT(".") + SourceFunction.Name;
					const TSharedPtr<FJsonObject>* Existing = SourceFunctionDescriptors.Find(Key);
					if (Existing != nullptr && *Existing != SourceFunction.Json)
					{
						Error = FString::Printf(TEXT("Source signature map repeats exact function identity '%s'."), *Key);
                        if (!VotVImportDiagnostics::IsCollecting()) return false;
                        VotVImportDiagnostics::Add(SourceSpec.ClassPath, TEXT("signature_map"), Error);
                        bBatchSucceeded = false;
                        continue;
					}
					SourceFunctionDescriptors.Add(Key, SourceFunction.Json);
				}
			}
		}
		SessionSourceFunctionDescriptors = SourceFunctionDescriptors;

		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("body_emission"));
            const auto RunBatchItem = [&]() -> bool
            {
			if (VotVImportDiagnostics::IsCollecting() && HasSourceSkeletonPrerequisiteErrors(Spec.ClassPath))
            {
                Error = TEXT("Graph bodies deferred until this class's reflected declarations are valid; no empty bodies are saved.");
                return false;
            }
            UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
			if (Blueprint == nullptr)
			{
				Error = FString::Printf(TEXT("Blueprint '%s' is unavailable for body emission."), *Spec.ClassPath);
				return false;
			}
			TArray<TSharedPtr<FJsonObject>> FunctionDescriptors;
			bool bHasEventFunctions = false;
			for (const FStartupFunction& Function : Spec.Functions)
			{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, FString(TEXT("body_emission:")) + Function.Name);
            const auto RunBatchItem = [&]() -> bool
            {
				FunctionDescriptors.Add(Function.Json);
				if (Function.FunctionKind == TEXT("ordinary_function"))
				{
					UEdGraph* FunctionGraph = nullptr;
					for (UEdGraph* Candidate : Blueprint->FunctionGraphs)
					{
						if (Candidate && Candidate->GetName() == Function.Name)
						{
							FunctionGraph = Candidate;
							break;
						}
					}
					if (FunctionGraph == nullptr || !VotVAssetTools::FKismetBatchGraphEmitter::EmitFunctionBody(
						Blueprint, FunctionGraph, Function.Json, SourceFunctionDescriptors, Blueprints, OutReport, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Exact function graph '%s.%s' was not created."), *Spec.AssetName, *Function.Name);
						return false;
					}
				}
				else if (Function.FunctionKind == TEXT("ubergraph") ||
					Function.FunctionKind == TEXT("ubergraph_entry_wrapper"))
				{
					bHasEventFunctions = true;
				}
			
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, FString(TEXT("body_emission:")) + Function.Name, Error);
                bBatchSucceeded = false;
            }
        }
			if (bHasEventFunctions)
			{
				UEdGraph* EventGraph = nullptr;
				const TMap<FString, TMap<FName, FEdGraphPinType>>* WrapperParameterPinTypes =
					PreparedEntries->WrapperPinTypesByClass.Find(Spec.ClassPath);
				const TMap<FName, UK2Node_Event*>* PreparedEventNodes = PreparedEntries->PreparedEventNodesByClass.Find(Spec.ClassPath);
				if (!GetOrCreateBatchEventGraph(Blueprint, true, EventGraph, Error) || EventGraph == nullptr ||
					WrapperParameterPinTypes == nullptr || PreparedEventNodes == nullptr ||
					!VotVAssetTools::FKismetBatchGraphEmitter::EmitUbergraphEventGraph(
						Blueprint, EventGraph, Spec.Json, FunctionDescriptors, PreparedEntries->UbergraphLocalsByFunction,
						*WrapperParameterPinTypes, Blueprints, OutReport, Error, false, PreparedEventNodes, nullptr,
						&SourceFunctionDescriptors))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("EventGraph emission failed for '%s'."), *Spec.AssetName);
					return false;
				}
			}
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("body_emission"), Error);
                bBatchSucceeded = false;
            }
            VotVImportDiagnostics::Checkpoint();
        }
		return bBatchSucceeded;
	}

	bool SetCdoDefaults(const FStartupBlueprint& Spec, UBlueprint* Blueprint, FString& Error)
	{
		UObject* Cdo = Blueprint->GeneratedClass ? Blueprint->GeneratedClass->GetDefaultObject() : nullptr;
		if (Cdo == nullptr) { Error = FString::Printf(TEXT("Blueprint '%s' has no generated class default object."), *Spec.AssetName); return false; }
		for (const FStartupProperty& PropertySpec : Spec.Properties)
		{
			if (!PropertySpec.bHasDefault) continue;
			FProperty* Property = FindFProperty<FProperty>(Blueprint->GeneratedClass, FName(*PropertySpec.Name));
			if (Property == nullptr)
			{
				UE_LOG(LogTemp, Warning, TEXT("Serialized CDO field '%s.%s' has no exact reflected property."), *Spec.AssetName, *PropertySpec.Name);
				continue;
			}
			if (!FBlueprintEditorUtils::PropertyValueFromString(Property, PropertySpec.DefaultText, reinterpret_cast<uint8*>(Cdo), Cdo))
			{
				UE_LOG(LogTemp, Warning, TEXT("UE4.27 rejected the source-proven CDO literal for '%s.%s'."), *Spec.AssetName, *PropertySpec.Name);
			}
		}
		return true;
	}

	bool VerifyBlueprint(const FStartupBlueprint& Spec, UBlueprint* Blueprint,
        const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
    {
        if (Blueprint == nullptr || Blueprint->GeneratedClass == nullptr ||
            (Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings))
        {
            Error = FString::Printf(TEXT("Blueprint '%s' is not BS_UpToDate or BS_UpToDateWithWarnings (status %d)."),
                *Spec.AssetName, Blueprint ? static_cast<int32>(Blueprint->Status) : -1);
            return false;
        }
        return true;
    }

	bool LoadBlueprints(const TArray<FStartupBlueprint>& Specs, TMap<FString, UBlueprint*>& Out, FString& Error)
	{
		for (const FStartupBlueprint& Spec : Specs)
		{
			UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, *Spec.BlueprintAssetPath);
			if (Blueprint == nullptr)
			{
				Error = FString::Printf(TEXT("Could not load Blueprint asset '%s' in VerifyOnly."), *Spec.BlueprintAssetPath);
				return false;
			}
			Out.Add(Spec.ClassPath, Blueprint);
		}
		return true;
	}

	bool SaveBlueprints(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
		TArray<FString> SavedFiles;
		for (int32 Index : Order)
		{
			const FStartupBlueprint& Spec = Specs[Index];
			UBlueprint* const* Blueprint = Blueprints.Find(Spec.ClassPath);
			UPackage* Package = Blueprint && *Blueprint ? (*Blueprint)->GetOutermost() : nullptr;
			const FString Filename = PackageFilename(Spec);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			if (Package == nullptr || !UPackage::SavePackage(Package, *Blueprint, RF_Public | RF_Standalone, *Filename,
				GError, nullptr, false, true, SAVE_NoError))
			{
				for (const FString& Saved : SavedFiles)
				{
					IFileManager::Get().Delete(*Saved, false, true, true);
					const FString Base = FPaths::ChangeExtension(Saved, TEXT(""));
					IFileManager::Get().Delete(*(Base + TEXT(".uexp")), false, true, true);
					IFileManager::Get().Delete(*(Base + TEXT(".ubulk")), false, true, true);
				}
				Error = FString::Printf(TEXT("SavePackage failed for '%s'; newly written packages were removed."), *Spec.ObjectPath);
				return false;
			}
			SavedFiles.Add(Filename);
		}
		return true;
	}

	bool LoadBatchAssetsForVerify(const TArray<FStartupBlueprint>& Specs,
		TMap<FString, UBlueprint*>& OutBlueprints, UWorld*& OutWorld, FString& Error)
	{
		OutWorld = nullptr;
		for (const FStartupBlueprint& Spec : Specs)
		{
			UBlueprint* Blueprint = nullptr;
			if (Spec.AssetKind == TEXT("World"))
			{
				if (!LoadExistingPreLoadWorld(OutWorld, Blueprint, Error)) return false;
			}
			else
			{
				Blueprint = LoadObject<UBlueprint>(nullptr, *Spec.BlueprintAssetPath);
			}
			if (!HasExactBlueprintIdentity(Blueprint, Spec))
			{
				Error = FString::Printf(TEXT("Could not load the exact batch asset/class pair '%s' / '%s'."),
					*Spec.BlueprintAssetPath, *Spec.ClassPath);
				return false;
			}
			OutBlueprints.Add(Spec.ClassPath, Blueprint);
		}
		return true;
	}

	bool CreateBatchAssets(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		bool bUpdateExisting, TMap<FString, UBlueprint*>& OutBlueprints, UWorld*& OutWorld, FString& Error)
	{
		OutWorld = nullptr;
		for (int32 Index : Order)
		{
			const FStartupBlueprint& Spec = Specs[Index];
			UBlueprint* Blueprint = nullptr;
			if (Spec.AssetKind == TEXT("World"))
			{
				Blueprint = nullptr;
				OutWorld = VotVPreLoadMapImport::CreateOrLoadPreLoadWorld(Blueprint, Error);
				if (OutWorld == nullptr || Blueprint == nullptr) return false;
			}
			else
			{
				const bool bExisting = FPackageName::DoesPackageExist(Spec.PackagePath) || FPaths::FileExists(PackageFilename(Spec));
				if (bExisting)
				{
					Blueprint = LoadObject<UBlueprint>(nullptr, *Spec.BlueprintAssetPath);
				}
				if (Blueprint == nullptr)
				{
					UClass* ParentClass = nullptr;
					if (UBlueprint* const* ParentBlueprint = OutBlueprints.Find(Spec.SuperPath))
					{
						ParentClass = (*ParentBlueprint)->GeneratedClass;
					}
					else
					{
						ParentClass = LoadObject<UClass>(nullptr, *Spec.SuperPath);
					}
					if (ParentClass == nullptr || ParentClass->GetPathName() != Spec.SuperPath)
					{
						Error = FString::Printf(TEXT("Exact parent class '%s' is unavailable for '%s'."), *Spec.SuperPath, *Spec.AssetName);
						return false;
					}
					UPackage* Package = CreatePackage(*Spec.PackagePath);
					if (Package == nullptr)
					{
						Error = FString::Printf(TEXT("Could not create original-path package '%s'."), *Spec.PackagePath);
						return false;
					}
					const EBlueprintType BlueprintType = ParentClass->IsChildOf(UBlueprintFunctionLibrary::StaticClass())
						? BPTYPE_FunctionLibrary : BPTYPE_Normal;
					Blueprint = FKismetEditorUtilities::CreateBlueprint(ParentClass, Package, FName(*Spec.AssetName),
						BlueprintType, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass(),
						FName(TEXT("KismetBatchImport")));
				}
			}

			if (!HasExactBlueprintIdentity(Blueprint, Spec))
			{
				Error = FString::Printf(TEXT("Could not resolve source asset '%s' with exact generated class '%s'."),
					*Spec.BlueprintAssetPath, *Spec.ClassPath);
				return false;
			}
			OutBlueprints.Add(Spec.ClassPath, Blueprint);
		}
		return true;
	}

	bool GenerateBatchSkeletons(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
        bool bBatchSucceeded = true;
		IConsoleVariable* SkelReinstUpdate = IConsoleManager::Get().FindConsoleVariable(TEXT("BP.bEnableSkelReinstUpdate"));
		if (SkelReinstUpdate == nullptr)
		{
			Error = TEXT("UE4.27 skeleton-reinstancing safety switch is unavailable.");
			return false;
		}
		const int32 PreviousValue = SkelReinstUpdate->GetInt();
		SkelReinstUpdate->SetWithCurrentPriority(1);
		for (int32 Index : Order)
		{
            VotVImportDiagnostics::FScope ItemScope(Specs[Index].ClassPath, TEXT("skeleton"));
            const auto RunBatchItem = [&]() -> bool
            {
			if (VotVImportDiagnostics::IsCollecting() && HasSourceSkeletonPrerequisiteErrors(Specs[Index].ClassPath))
            {
                Error = TEXT("Skeleton generation deferred for a class with invalid reflected declarations.");
                return false;
            }
            UE_LOG(LogTemp, Display, TEXT("BATCH_SKELETON_BEGIN class=%s"), *Specs[Index].ClassPath);
            VotVImportDiagnostics::Checkpoint();
            UBlueprint* Blueprint = Blueprints.FindRef(Specs[Index].ClassPath);
			if (Blueprint == nullptr)
			{
				Error = FString::Printf(TEXT("Blueprint '%s' disappeared before skeleton generation."), *Specs[Index].AssetName);
				return false;
			}
            VotVAssetTools::PrepareBlueprintComponentsForCompile(Blueprint);
			if (USimpleConstructionScript* SCS = Blueprint->SimpleConstructionScript)
            {
                TArray<USCS_Node*> Nodes = SCS->GetAllNodes();
                if (SCS->GetDefaultSceneRootNode()) Nodes.AddUnique(SCS->GetDefaultSceneRootNode());
                for (USCS_Node* Node : Nodes)
                {
                    if (Node == nullptr || Node->ComponentClass == nullptr || Node->ComponentTemplate == nullptr)
                    {
                        Error = FString::Printf(TEXT("Skeleton generation deferred: source SCS node '%s' has no usable component class/template."), *GetPathNameSafe(Node));
                        return false;
                    }
                }
            }
			// SkeletonOnly deliberately restores OriginalBPStatus in UE4.27.
			// A loaded asset's old body errors therefore cannot judge this new
			// declaration pass. Use this compile request's actual result log;
			// the full-body compile below still has to reach BS_UpToDate.
            FCompilerResultsLog SkeletonResults;
            FBlueprintCompilationManager::CompileSynchronously(FBPCompileRequest(Blueprint,
                EBlueprintCompileOptions::RegenerateSkeletonOnly | EBlueprintCompileOptions::SkipGarbageCollection,
                &SkeletonResults));
			if (Blueprint->SkeletonGeneratedClass == nullptr || SkeletonResults.NumErrors > 0)
			{
				Error = FString::Printf(TEXT("Blueprint '%s' has no usable skeleton class after generation (new skeleton errors %d; previous body status %d)."),
					*Specs[Index].AssetName, SkeletonResults.NumErrors, static_cast<int32>(Blueprint->Status));
				return false;
			}
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Specs[Index].ClassPath, TEXT("skeleton"), Error);
                bBatchSucceeded = false;
            }
        }
		SkelReinstUpdate->SetWithCurrentPriority(PreviousValue);
		return bBatchSucceeded;
	}

	bool CompileBatchBlueprints(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
        bool bBatchSucceeded = true;
		for (int32 Index : Order)
		{
            VotVImportDiagnostics::FScope ItemScope(Specs[Index].ClassPath, TEXT("compile"));
            const auto RunBatchItem = [&]() -> bool
            {
			if (VotVImportDiagnostics::IsCollecting() && VotVImportDiagnostics::HasGraphErrors(Specs[Index].ClassPath))
            {
                Error = TEXT("Full compile deferred because this class has collected source/signature/body diagnostics.");
                return false;
            }
            UE_LOG(LogTemp, Display, TEXT("BATCH_COMPILE_BEGIN class=%s"), *Specs[Index].ClassPath);
            VotVImportDiagnostics::Checkpoint();
            UBlueprint* Blueprint = Blueprints.FindRef(Specs[Index].ClassPath);
			if (Blueprint == nullptr)
			{
				Error = FString::Printf(TEXT("Blueprint '%s' disappeared before compile."), *Specs[Index].AssetName);
				return false;
			}
			if (UWidgetBlueprint* WBP = Cast<UWidgetBlueprint>(Blueprint))
			{
				if (WBP->WidgetTree == nullptr || WBP->WidgetTree->GetOuter() != WBP)
				{
					WBP->WidgetTree = NewObject<UWidgetTree>(WBP, TEXT("WidgetTree"), RF_Transactional);
				}
			}
            VotVAssetTools::PrepareBlueprintComponentsForCompile(Blueprint);
			FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::SkipGarbageCollection);
			if (Blueprint->Status == BS_Error || Blueprint->GeneratedClass == nullptr)
			{
				Error = FString::Printf(TEXT("Compile failed for exact source asset '%s' (status %d)."), *Specs[Index].ObjectPath, (int32)Blueprint->Status);
				return false;
			}
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Specs[Index].ClassPath, TEXT("compile"), Error);
                bBatchSucceeded = false;
            }
        }
		return bBatchSucceeded;
	}

	bool VerifyBatchBlueprints(const TArray<FStartupBlueprint>& Specs,
		const TMap<FString, UBlueprint*>& Blueprints, FString& Error)
	{
        bool bBatchSucceeded = true;
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope ItemScope(Spec.ClassPath, TEXT("verify"));
            const auto RunBatchItem = [&]() -> bool
            {
			if (!VerifyBlueprint(Spec, Blueprints.FindRef(Spec.ClassPath), Blueprints, Error)) return false;
		
                return true;
            };
            if (!RunBatchItem())
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("verify"), Error);
                bBatchSucceeded = false;
            }
        }
		return bBatchSucceeded;
	}

	bool VerifySingleInvocationCallNodes(const TArray<FStartupBlueprint>& Specs,
		const TMap<FString, UBlueprint*>& Blueprints, int32& OutVerifiedNodes, FString& Error)
	{
		static const FString Marker = TEXT("VotVAssetTools.SingleInvocationMultiOut");
		OutVerifiedNodes = 0;
		for (const FStartupBlueprint& Spec : Specs)
		{
			if (Spec.AssetKind == TEXT("World")) continue;
			UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
			if (Blueprint == nullptr) continue;

			TArray<UEdGraph*> Graphs;
			Blueprint->GetAllGraphs(Graphs);
			for (UEdGraph* Graph : Graphs)
			{
				if (Graph == nullptr) continue;
				for (UEdGraphNode* GraphNode : Graph->Nodes)
				{
					if (GraphNode == nullptr || !GraphNode->NodeComment.Contains(Marker, ESearchCase::CaseSensitive)) continue;
					UK2Node_CallFunction* Call = Cast<UK2Node_CallFunction>(GraphNode);
					if (Call == nullptr)
					{
						Error = FString::Printf(TEXT("Single-invocation marker is attached to a non-call node in '%s' graph '%s' node '%s'."),
							*Spec.ObjectPath, *Graph->GetName(), *GraphNode->GetName());
						return false;
					}
					const FName FunctionName = Call->GetFunctionName();
					UEdGraphPin* Execute = Call->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
					UEdGraphPin* Then = Call->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
					if (Call->IsNodePure() || Execute == nullptr || Then == nullptr)
					{
						Error = FString::Printf(TEXT("Fresh-loaded single-invocation call '%s.%s' in '%s' lost its impure mode or canonical Execute/Then pins."),
							*Spec.ObjectPath, *FunctionName.ToString(), *Graph->GetName());
						return false;
					}

				auto HasLiveExecConnection = [Graph, Call](UEdGraphPin* Pin, EEdGraphPinDirection PinDirection,
					EEdGraphPinDirection LinkedDirection, const TCHAR* PinLabel, FString& OutError)
				{
					if (Pin == nullptr || Pin->Direction != PinDirection || Pin->GetOwningNode() != Call || Pin->GetOwningNode()->GetGraph() != Graph ||
						Pin->LinkedTo.Num() != 1)
					{
						OutError = FString::Printf(TEXT("Fresh-loaded single-invocation call '%s' has no unique live %s exec connection."),
							*Call->GetPathName(), PinLabel);
						return false;
					}
					UEdGraphPin* LinkedPin = Pin->LinkedTo[0];
					if (LinkedPin == nullptr || LinkedPin->Direction != LinkedDirection || LinkedPin->GetOwningNode() == nullptr ||
						LinkedPin->GetOwningNode()->GetGraph() != Graph || !LinkedPin->LinkedTo.Contains(Pin))
					{
						OutError = FString::Printf(TEXT("Fresh-loaded single-invocation call '%s' has a stale or non-reciprocal %s exec link."),
							*Call->GetPathName(), PinLabel);
						return false;
					}
					return true;
				};
					if (!HasLiveExecConnection(Execute, EGPD_Input, EGPD_Output, TEXT("Execute"), Error) ||
						!HasLiveExecConnection(Then, EGPD_Output, EGPD_Input, TEXT("Then"), Error)) return false;
					++OutVerifiedNodes;
				}
			}
		}
		UE_LOG(LogTemp, Display, TEXT("Fresh-loaded single-invocation call invariant passed for %d tagged nodes."), OutVerifiedNodes);
		return true;
	}

	struct FBatchPackageFile
	{
		FString OriginalPath;
		FString BackupPath;
		bool bHadOriginal = false;
	};

	bool CreateBatchPackageBackups(const TArray<FStartupBlueprint>& Specs, TArray<FBatchPackageFile>& OutFiles,
		FString& OutBackupRoot, FString& Error)
	{
		OutFiles.Reset();
		OutBackupRoot = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("VotVBatchImportBackups"),
			FGuid::NewGuid().ToString(EGuidFormats::Digits));
		const TArray<FString> Extensions = { TEXT(".uasset"), TEXT(".umap"), TEXT(".uexp"), TEXT(".ubulk"), TEXT(".uptnl") };
		bool bHasExistingPackage = false;
		for (const FStartupBlueprint& Spec : Specs)
		{
			const FString BaseFilename = FPaths::ChangeExtension(PackageFilename(Spec), TEXT(""));
			for (const FString& Extension : Extensions)
			{
				FBatchPackageFile File;
				File.OriginalPath = BaseFilename + Extension;
				File.bHadOriginal = FPaths::FileExists(File.OriginalPath);
				if (File.bHadOriginal)
				{
					bHasExistingPackage = true;
					const FString RelativePackagePath = Spec.PackagePath.Mid(1).Replace(TEXT("/"), TEXT("\\")) + Extension;
					File.BackupPath = FPaths::Combine(OutBackupRoot, RelativePackagePath);
				}
				OutFiles.Add(MoveTemp(File));
			}
		}
		if (!bHasExistingPackage)
		{
			OutBackupRoot.Reset();
			return true;
		}

		for (FBatchPackageFile& File : OutFiles)
		{
			if (!File.bHadOriginal) continue;
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(File.BackupPath), true);
			if (IFileManager::Get().Copy(*File.BackupPath, *File.OriginalPath, true, true) != COPY_OK)
			{
				Error = FString::Printf(TEXT("Could not back up existing package file '%s' before batch save."), *File.OriginalPath);
				return false;
			}
		}
		return true;
	}

	bool RollbackBatchPackageFiles(const TArray<FBatchPackageFile>& Files, FString& OutError)
	{
		TArray<FString> Failures;
		for (const FBatchPackageFile& File : Files)
		{
			if (FPaths::FileExists(File.OriginalPath) &&
				!IFileManager::Get().Delete(*File.OriginalPath, false, true, true))
			{
				Failures.Add(FString::Printf(TEXT("could not remove %s"), *File.OriginalPath));
				continue;
			}
			if (!File.bHadOriginal) continue;
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(File.OriginalPath), true);
			if (!FPaths::FileExists(File.BackupPath) ||
				IFileManager::Get().Copy(*File.OriginalPath, *File.BackupPath, true, true) != COPY_OK)
			{
				Failures.Add(FString::Printf(TEXT("could not restore %s from %s"), *File.OriginalPath, *File.BackupPath));
			}
		}
		if (Failures.Num() > 0)
		{
			OutError = FString::Join(Failures, TEXT(" | "));
			return false;
		}
		return true;
	}

	bool SaveBatchAssets(const TArray<FStartupBlueprint>& Specs, const TArray<int32>& Order,
		const TMap<FString, UBlueprint*>& Blueprints, UWorld* World, FString& OutBackupRoot, FString& Error)
	{
        bool bSucceeded = true;
		for (int32 Index : Order)
		{
			const FStartupBlueprint& Spec = Specs[Index];
            VotVImportDiagnostics::FScope SaveScope(Spec.ClassPath, TEXT("save"));
            UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
            if (!Blueprint || !Blueprint->GeneratedClass || VotVImportDiagnostics::HasGraphErrors(Spec.ClassPath) ||
                (Blueprint->Status != BS_UpToDate && Blueprint->Status != BS_UpToDateWithWarnings))
            {
                UE_LOG(LogTemp, Warning, TEXT("SOURCE_PACKAGE_WITHHELD class=%s: its own source graph is incomplete; other packages may still save."), *Spec.ClassPath);
                bSucceeded = false;
                continue;
            }
            TArray<FBatchPackageFile> BackupFiles;
            TArray<FStartupBlueprint> PackageSpec;
            PackageSpec.Add(Spec);
            if (!CreateBatchPackageBackups(PackageSpec, BackupFiles, OutBackupRoot, Error))
            {
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("save_backup"), Error);
                bSucceeded = false;
                continue;
            }
            const bool bDataComplete = !VotVImportDiagnostics::HasErrors(Spec.ClassPath);
            UMetaData* Metadata = Blueprint->GetOutermost()->GetMetaData();
            Metadata->SetValue(Blueprint, TEXT("VotV.SourceGraphCompleteness"), TEXT("source_complete"));
            Metadata->SetValue(Blueprint, TEXT("VotV.SourceDataCompleteness"), bDataComplete ? TEXT("source_complete") : TEXT("partial"));
			if (Spec.AssetKind == TEXT("World"))
			{
				if (!VotVPreLoadMapImport::SavePreLoadWorld(World, Error))
				{
					FString RollbackError;
					if (!RollbackBatchPackageFiles(BackupFiles, RollbackError)) Error += TEXT(" Rollback failed: ") + RollbackError;
                    VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("save"), Error);
                    bSucceeded = false;
					continue;
				}
				UE_LOG(LogTemp, Display, TEXT("SOURCE_PACKAGE_SAVED class=%s graph=source_complete data=%s coldReload=unverified"), *Spec.ClassPath, bDataComplete ? TEXT("source_complete") : TEXT("partial"));
				continue;
			}
			UPackage* Package = Blueprint ? Blueprint->GetOutermost() : nullptr;
			if (UBlueprintGeneratedClass* BPGC = Cast<UBlueprintGeneratedClass>(Blueprint ? Blueprint->GeneratedClass : nullptr))
			{
				for (int32 BIndex = BPGC->DynamicBindingObjects.Num() - 1; BIndex >= 0; --BIndex)
				{
					if (BPGC->DynamicBindingObjects[BIndex] == nullptr || !BPGC->DynamicBindingObjects[BIndex]->IsValidLowLevel())
					{
						BPGC->DynamicBindingObjects.RemoveAt(BIndex);
					}
				}
			}
			const FString Filename = PackageFilename(Spec);
			IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
			if (Package == nullptr || !UPackage::SavePackage(Package, Blueprint, RF_Public | RF_Standalone,
				*Filename, GError, nullptr, false, true, SAVE_NoError))
			{
				FString RollbackError;
				const bool bRollbackSucceeded = RollbackBatchPackageFiles(BackupFiles, RollbackError);
				Error = FString::Printf(TEXT("SavePackage failed for '%s'; only this package's files were rolled back."), *Spec.ObjectPath);
				if (!bRollbackSucceeded) Error += TEXT(" Rollback failed: ") + RollbackError;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("save"), Error);
                bSucceeded = false;
                continue;
			}
			UE_LOG(LogTemp, Display, TEXT("SOURCE_PACKAGE_SAVED class=%s graph=source_complete data=%s coldReload=unverified"), *Spec.ClassPath, bDataComplete ? TEXT("source_complete") : TEXT("partial"));
		}
		return bSucceeded;
	}
}

namespace VotVAssetTools
{
	static bool ParseSourceGraphBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
		const TMap<FString, UBlueprint*>& Blueprints, TArray<FStartupBlueprint>& Specs,
		TArray<int32>& Order, FString& Error)
	{
		TSet<FString> Seen;
		for (const TSharedPtr<FJsonObject>& Record : Records)
		{
			FStartupBlueprint Spec;
			if (!Record.IsValid() || !VotVPreLoadDependencyImport::ValidateAndPruneDependencyAstMirror(Record, Error) ||
				!ParseBlueprint(Record, Spec, Error))
            {
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                FString Path;
                if (Record.IsValid()) Record->TryGetStringField(TEXT("objectPath"), Path);
                VotVImportDiagnostics::Add(Path, TEXT("parse_graph_record"), Error);
                continue;
            }
			// Callable dependency loading already validated and reduced the duplicate AST
			// mirror per chunk. Apply the same validator here to existing dependency
			// records, then release its small compatibility shape after ParseFunction.
			for (FStartupFunction& Function : Spec.Functions)
			{
				// AST is a parser-side validation mirror; bytecode, source export,
				// declarations, and event topology remain owned by Function.Json.
				if (Function.Json.IsValid()) Function.Json->RemoveField(TEXT("AST"));
				Function.Ast.Reset();
			}
			UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
			if (!Blueprint)
			{
				Error = FString::Printf(TEXT("Blueprint not found for source graph batch record '%s'."), *Spec.ClassPath);
                if (!VotVImportDiagnostics::IsCollecting()) return false;
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("parse_graph_record"), Error);
                continue;
			}
			if (Seen.Contains(Spec.ClassPath) || Spec.GraphCompleteness != TEXT("source_complete") ||
				Spec.Functions.Num() != Spec.OriginalFunctionCount ||
				Blueprint->GetPathName() != Spec.BlueprintAssetPath || !Blueprint->ParentClass ||
				Blueprint->ParentClass->GetPathName() != Spec.SuperPath)
			{
				UE_LOG(LogTemp, Warning, TEXT("Incomplete or mismatched source graph batch record '%s'."), *Spec.ClassPath);
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("graph_identity"), TEXT("Incomplete or mismatched exact graph identity/counts."));
                if (Seen.Contains(Spec.ClassPath)) continue;
			}
			GetObject(Record, TEXT("eventGraph"), Spec.EventGraph);
			GetObject(Record, TEXT("references"), Spec.References);
			Seen.Add(Spec.ClassPath);
			Specs.Add(MoveTemp(Spec));
		}
		Order.Reset();
		return Specs.Num() > 0 && BuildTopologicalOrder(Specs, Order, Error);
	}

	bool RestoreSourceBlueprintGraphBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
		const TMap<FString, UBlueprint*>& BlueprintsByClassPath,
		const FSourceBlueprintGraphBatchBoundary& BeforeBodyEmission, FString& Error)
	{
		TMap<FString, UBlueprint*> Blueprints = BlueprintsByClassPath;
		TArray<FStartupBlueprint> Specs;
		TArray<int32> Order;
		if (!ParseSourceGraphBatch(Records, Blueprints, Specs, Order, Error)) return false;
		FGraphEmissionReport Report;
        bool bSucceeded = true;
        auto StageResult = [&](bool Result, const TCHAR* Stage)
        {
            if (!Result)
            {
                bSucceeded = false;
                VotVImportDiagnostics::Add(TEXT("dependency_batch"), Stage, Error);
            }
            return Result;
        };
		for (const FStartupBlueprint& Spec : Specs)
		{
            VotVImportDiagnostics::FScope Scope(Spec.ClassPath, TEXT("graph_preflight"));
			if (Blueprints.FindRef(Spec.ClassPath)->BlueprintType == BPTYPE_Interface)
			{
				Error = TEXT("Executable source batch cannot substitute for interface declarations.");
                StageResult(false, TEXT("graph_kind"));
                continue;
			}
			TArray<TSharedPtr<FJsonObject>> Functions;
			bool bHasEvents = false;
			for (const FStartupFunction& Function : Spec.Functions)
			{
				Functions.Add(Function.Json);
				if (Function.FunctionKind == TEXT("ordinary_function") &&
					!FKismetBatchGraphEmitter::PreflightFunction(Function.Json, Report, Error))
				{
					UE_LOG(LogTemp, Warning, TEXT("PreflightFunction warning: %s"), *Error);
                    VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("function_preflight:") + Function.Name, Error);
                    bSucceeded = false;
				}
				bHasEvents |= Function.FunctionKind == TEXT("ubergraph") || Function.FunctionKind == TEXT("ubergraph_entry_wrapper");
			}
			if (bHasEvents && !FKismetBatchGraphEmitter::PreflightUbergraphEventGraph(Spec.Json, Functions, Report, Error))
			{
				UE_LOG(LogTemp, Warning, TEXT("PreflightUbergraphEventGraph warning for %s: %s"), *Spec.AssetName, *Error);
                VotVImportDiagnostics::Add(Spec.ClassPath, TEXT("event_preflight"), Error);
                bSucceeded = false;
			}
		}
		if (Report.HasUnsupported())
		{
			UE_LOG(LogTemp, Warning, TEXT("Source graph batch contains %d unsupported operations. Continuing."), Report.GetUnsupportedCount());
		}
		// Ensure exact source-owned native signatures are present before dependency
		// properties and graph nodes are created or any dependency skeleton compiles.
		if (BeforeBodyEmission) StageResult(BeforeBodyEmission(Blueprints, Error), TEXT("core_boundary"));
        {
            FScopedBlueprintStructuralEditBatch ClearEdits(Specs, Blueprints);
            for (const FStartupBlueprint& Spec : Specs) ClearGeneratedBlueprintForBatch(Blueprints.FindRef(Spec.ClassPath));
        }
        // AddMemberVariable rejects names still present in the old skeleton.
        // Refresh the cleared declarations first, just as the core batch does;
        // otherwise source properties such as save_main.settings are lost.
        StageResult(GenerateBatchSkeletons(Specs, Order, Blueprints, Error), TEXT("clear_skeletons"));
        FScopedBlueprintStructuralEditBatch StructuralEdits(Specs, Blueprints);
		StageResult(AddProperties(Specs, Blueprints, Error, true), TEXT("properties"));
        StageResult(CreateDelegateSignatureGraphs(Specs, Blueprints, Error), TEXT("delegate_signatures"));
        StageResult(CreateFunctionGraphs(Specs, Blueprints, Error, true), TEXT("function_signatures"));
        StageResult(CreateEventWrapperSignatureGraphs(Specs, Blueprints, Error), TEXT("event_wrapper_signatures"));
		StructuralEdits.Restore();
		StageResult(GenerateBatchSkeletons(Specs, Order, Blueprints, Error), TEXT("skeletons"));
        VotVImportDiagnostics::Checkpoint();
        FPreparedBatchEventEntryState DependencyEventEntries;
        StageResult(PrepareBatchEventEntrySignatures(Specs, Order, Blueprints, Report, DependencyEventEntries, Error), TEXT("event_signatures"));
        // The core hook now precedes EmitBatchFunctionBodies, which previously
        // registered these descriptors as a side effect. Make the complete
        // source signatures visible first, using the same descriptor objects
        // that dependency body emission will validate later in this session.
        for (const FStartupBlueprint& DependencySpec : Specs)
            for (const FStartupFunction& DependencyFunction : DependencySpec.Functions)
                SessionSourceFunctionDescriptors.Add(DependencySpec.ClassPath + TEXT(".") + DependencyFunction.Name, DependencyFunction.Json);
        if (SessionBeforeDependencyBodies)
            StageResult(SessionBeforeDependencyBodies(Blueprints, Error), TEXT("core_bodies_before_dependencies"));
		StageResult(EmitBatchFunctionBodies(Specs, Order, Blueprints, Report, Error, &DependencyEventEntries), TEXT("bodies"));
        StageResult(CompileBatchBlueprints(Specs, Order, Blueprints, Error), TEXT("compile"));
        StageResult(VerifyBatchBlueprints(Specs, Blueprints, Error), TEXT("verify"));
		UE_LOG(LogTemp, Display, TEXT("SOURCE_BLUEPRINT_GRAPH_BATCH_COLLECTED: assets=%d unsupported=%d; CDO/source objects and persistence belong to caller."),
			Specs.Num(), Report.GetUnsupportedCount());
		return bSucceeded;
	}

	bool RestoreSourceInterfaceDeclarationBatch(const TArray<TSharedPtr<FJsonObject>>& Records,
		const TMap<FString, UBlueprint*>& BlueprintsByClassPath, bool bVerifyOnly, FString& Error)
	{
		TMap<FString, UBlueprint*> Blueprints = BlueprintsByClassPath;
		TArray<FStartupBlueprint> Specs;
		TArray<int32> Order;
		if (!ParseSourceGraphBatch(Records, Blueprints, Specs, Order, Error)) return false;
		for (const FStartupBlueprint& Spec : Specs)
		{
			if (Blueprints.FindRef(Spec.ClassPath)->BlueprintType != BPTYPE_Interface || Spec.SuperPath != TEXT("/Script/CoreUObject.Interface") ||
				Spec.Properties.Num() != 0 || Spec.CompilerGeneratedPropertyCount != 0)
			{
				Error = TEXT("Source interface must retain BPTYPE_Interface, UInterface parent and no member declarations.");
				return false;
			}
			for (const FStartupFunction& Function : Spec.Functions)
			{
				if (Function.FunctionKind != TEXT("interface_declaration"))
				{
					Error = TEXT("Executable function cannot be replaced with an interface declaration.");
					return false;
				}
			}
		}
		if (!bVerifyOnly)
		{
			for (const FStartupBlueprint& Spec : Specs) ClearGeneratedBlueprintForBatch(Blueprints.FindRef(Spec.ClassPath));
			if (!CreateFunctionGraphs(Specs, Blueprints, Error, false) || !GenerateBatchSkeletons(Specs, Order, Blueprints, Error) ||
				!CompileBatchBlueprints(Specs, Order, Blueprints, Error)) return false;
		}
		for (const FStartupBlueprint& Spec : Specs)
		{
			UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
			if (!VerifyBlueprint(Spec, Blueprint, Blueprints, Error) || !Blueprint->GeneratedClass->HasAnyClassFlags(CLASS_Interface)) return false;
			int32 Functions = 0;
			for (TFieldIterator<UFunction> It(Blueprint->GeneratedClass, EFieldIteratorFlags::ExcludeSuper); It; ++It) ++Functions;
			if (Functions != Spec.Functions.Num()) { Error = FString::Printf(TEXT("Interface '%s' source function count mismatch."), *Spec.AssetName); return false; }
			for (const FStartupFunction& Source : Spec.Functions)
			{
				UFunction* Function = Blueprint->GeneratedClass->FindFunctionByName(FName(*Source.Name));
				const uint32 FlagMask = FUNC_Public | FUNC_BlueprintCallable | FUNC_BlueprintPure | FUNC_Const | FUNC_Event | FUNC_BlueprintEvent | FUNC_Static;
				if (!Function || (uint32(Function->FunctionFlags) & FlagMask) != (uint32(Source.Flags) & FlagMask) || Function->NumParms != Source.Params.Num())
				{ UE_LOG(LogTemp, Warning, TEXT("Interface '%s.%s' signature/flags mismatch."), *Spec.AssetName, *Source.Name); }
				int32 ParamIndex = 0;
				for (TFieldIterator<FProperty> It(Function, EFieldIteratorFlags::ExcludeSuper); It; ++It)
				{
					if (!It->HasAnyPropertyFlags(CPF_Parm)) continue;
					if (!Source.Params.IsValidIndex(ParamIndex) || It->GetName() != Source.Params[ParamIndex]->GetStringField(TEXT("name")))
					{ UE_LOG(LogTemp, Warning, TEXT("Interface '%s.%s' source parameter order mismatch."), *Spec.AssetName, *Source.Name); }
					++ParamIndex;
				}
				for (const TSharedPtr<FJsonObject>& Param : Source.Params)
				{
					FString Name, Flags;
					FTypeShape Shape;
					EPropertyFlags ExpectedFlags;
					if (!GetString(Param, TEXT("name"), Name) || !GetString(Param, TEXT("flags"), Flags) ||
						!ParsePropertyFlags(Flags, ExpectedFlags, Error) || !ParseTypedRowShape(Param, Shape, Error)) continue;
					FProperty* Property = FindFProperty<FProperty>(Function, FName(*Name));
					const EPropertyFlags ParamMask = CPF_Parm | CPF_OutParm | CPF_ReturnParm | CPF_ReferenceParm | CPF_ConstParm;
					if (!Property || (Property->GetPropertyFlags() & ParamMask) != (ExpectedFlags & ParamMask) ||
						!VerifyPropertyShape(Property, Shape, Blueprints, Error))
					{ UE_LOG(LogTemp, Warning, TEXT("Interface '%s.%s.%s' exact type/flags mismatch."), *Spec.AssetName, *Source.Name, *Name); }
				}
			}
		}
		return true;
	}
}

UStartupBlueprintsImportCommandlet::UStartupBlueprintsImportCommandlet()
{
	IsEditor = true;
	LogToConsole = true;
}

int32 UStartupBlueprintsImportCommandlet::Main(const FString& Params)
{
	SessionSourceFunctionDescriptors.Reset();
    SessionBeforeDependencyBodies = nullptr;
	if (!FParse::Param(*Params, TEXT("Batch")))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED: pass -Batch and an explicit -BatchDescriptor path; legacy startup-only import is disabled."));
		return 1;
	}
	const bool bVerifyOnly = FParse::Param(*Params, TEXT("VerifyOnly"));
	const bool bPreflightOnly = FParse::Param(*Params, TEXT("PreflightOnly"));
	const bool bUpdateExisting = FParse::Param(*Params, TEXT("UpdateExisting"));
	const bool bDependenciesOnly = FParse::Param(*Params, TEXT("MaterializeDependenciesOnly"));
    const bool bMapSceneOnly = FParse::Param(*Params, TEXT("MapSceneOnly"));
    TUniquePtr<VotVImportDiagnostics::FSession> DiagnosticSession;
    if (!bVerifyOnly && !bPreflightOnly && !bMapSceneOnly)
        DiagnosticSession = MakeUnique<VotVImportDiagnostics::FSession>(FPaths::ConvertRelativePathToFull(
            FPaths::Combine(FPaths::ProjectDir(), TEXT(".."), TEXT("reports"), TEXT("startup-batch-diagnostics.json"))));
    auto FinishBatch = [&](int32 ExitCode)
    {
        // Only this dedicated batch commandlet bypasses editor teardown. All
        // package writes and the final diagnostic file must finish first.
        UPackage::WaitForAsyncFileWrites();
        if (VotVImportDiagnostics::ErrorCount() > 0) ExitCode = 1;
        if (DiagnosticSession && !DiagnosticSession->Finalize(true)) return 1;
        UE_LOG(LogTemp, Display, TEXT("STARTUP_BATCH_PERSISTED_EXIT: status=%d diagnostics=%d"), ExitCode, VotVImportDiagnostics::ErrorCount());
        if (GLog) { GLog->FlushThreadedLogs(); GLog->Flush(); }
        std::fflush(nullptr);
        if (DiagnosticSession && IsRunningCommandlet()) FPlatformMisc::RequestExitWithStatus(true, static_cast<uint8>(ExitCode));
        return ExitCode;
    };
    auto StageResult = [&](bool Result, const FString& Package, const TCHAR* Stage, const FString& Message)
    {
        if (!Result)
        {
            VotVImportDiagnostics::Add(Package, Stage, Message);
            UE_LOG(LogTemp, Warning, TEXT("STARTUP_BATCH_DIAGNOSTIC package=%s stage=%s: %s"), *Package, Stage, *Message);
        }
        return Result;
    };
	if ((bVerifyOnly && bUpdateExisting) || (bPreflightOnly && (bVerifyOnly || bUpdateExisting)) ||
		(bDependenciesOnly && (bVerifyOnly || bPreflightOnly || bUpdateExisting)))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED: -PreflightOnly, -VerifyOnly, -UpdateExisting, and -MaterializeDependenciesOnly are mutually exclusive modes."));
		return 1;
	}

    if (bMapSceneOnly)
    {
        if (bVerifyOnly || bPreflightOnly || bDependenciesOnly || FParse::Param(*Params, TEXT("MaterializeDependencies")))
        {
            UE_LOG(LogTemp, Error, TEXT("-MapSceneOnly is a separate scene-maintenance mode."));
            return 1;
        }
        const FString SceneRoot = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::ProjectDir(), TEXT("..")));
        const FString SceneReport = FPaths::Combine(SceneRoot, TEXT("reports"), TEXT("preLoad-actors.json"));
        UBlueprint* SceneBlueprint = nullptr;
        FString SceneError;
        UWorld* SceneWorld = VotVPreLoadMapImport::CreateOrLoadPreLoadWorld(SceneBlueprint, SceneError);
        const bool bSceneReady = SceneWorld && VotVPreLoadMapImport::ImportPreLoadActorScene(SceneWorld, SceneReport, SceneError);
        if (!bSceneReady) UE_LOG(LogTemp, Error, TEXT("PRELOAD_SCENE_IMPORT_FAILED: %s"), *SceneError);
        if (SceneWorld)
        {
            SceneWorld->GetOutermost()->GetMetaData()->SetValue(SceneWorld, TEXT("VotV.SourceSceneCompleteness"),
                bSceneReady ? TEXT("source_complete") : TEXT("partial"));
            const bool bSaved = VotVPreLoadMapImport::SavePreLoadWorld(SceneWorld, SceneError);
            if (!bSaved) UE_LOG(LogTemp, Error, TEXT("PRELOAD_SCENE_SAVE_FAILED: %s"), *SceneError);
            if (bSceneReady && bSaved)
            {
                UE_LOG(LogTemp, Display, TEXT("PRELOAD_SCENE_IMPORT_OK: original-path map and exact source actors saved; gameplay remains separately unverified."));
                return 0;
            }
        }
        return 1;
    }

	FString DescriptorPath;
	if (!FParse::Value(*Params, TEXT("BatchDescriptor="), DescriptorPath) || DescriptorPath.IsEmpty())
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED: -BatchDescriptor must name reports/kismet-batch-descriptor.json or an explicit compatible descriptor."));
		return 1;
	}
	DescriptorPath = FPaths::ConvertRelativePathToFull(DescriptorPath);
	if (!FPaths::FileExists(DescriptorPath))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED: descriptor file does not exist: %s"), *DescriptorPath);
		return 1;
	}

	TArray<FStartupBlueprint> Specs;
	TSharedPtr<FJsonObject> DescriptorRoot;
	TArray<int32> Order;
	TMap<FString, UBlueprint*> Blueprints;
	UWorld* PreLoadWorld = nullptr;
	FString Error;
	if (!ParseBatchDescriptor(DescriptorPath, Specs, DescriptorRoot, Error) ||
		!BuildTopologicalOrder(Specs, Order, Error))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED: %s"), *Error);
		return 1;
	}
	const FString WorkspaceRoot = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(FPaths::ProjectDir(), TEXT("..")));
	const FString ActorReport = FPaths::ConvertRelativePathToFull(
		FPaths::Combine(WorkspaceRoot, TEXT("reports"), TEXT("preLoad-actors.json")));

	const bool bMaterializeDependencies = FParse::Param(*Params, TEXT("MaterializeDependencies"));
	if (bDependenciesOnly)
	{
		FString DepError;
		if (!VotVPreLoadMapImport::MaterializePreLoadDependencies(WorkspaceRoot, DepError))
		{
			UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED: %s"), *DepError);
			return 1;
		}
		UE_LOG(LogTemp, Display, TEXT("PRELOAD_DEPENDENCIES_ONLY_OK: primary Blueprint/World packages were not modified; full Kismet preflight was not run."));
		return 0;
	}

	if (bVerifyOnly)
	{
		TArray<FString> PathIssues;
		int32 VerifiedSingleInvocationCallNodes = 0;
		CheckBatchAssetPaths(Specs, true, false, PathIssues);
		if (PathIssues.Num() > 0)
		{
			UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_VERIFY_FAILED: %s"), *FString::Join(PathIssues, TEXT(" | ")));
			return 1;
		}
		if (!LoadBatchAssetsForVerify(Specs, Blueprints, PreLoadWorld, Error) ||
			!VerifyBatchBlueprints(Specs, Blueprints, Error) ||
			!VerifySingleInvocationCallNodes(Specs, Blueprints, VerifiedSingleInvocationCallNodes, Error) ||
			!VotVPreLoadMapImport::VerifyPreLoadActorScene(PreLoadWorld, ActorReport, Error))
		{
			UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_VERIFY_FAILED: %s"), *Error);
			return 1;
		}
		UE_LOG(LogTemp, Display, TEXT("STARTUP_BLUEPRINTS_BATCH_VERIFY_OK: %d source-path assets loaded with BS_UpToDate, including /Game/maps/preLoad.preLoad.umap; %d single-invocation call nodes retained their impure exec chains; no per-function smoke fixtures executed."),
			Specs.Num(), VerifiedSingleInvocationCallNodes);
		return 0;
	}

	VotVAssetTools::FGraphEmissionReport PreflightReport;
	bool bOnlyCoreObjectResourceBlockers = false;
	const bool bPreflightSucceeded = PreflightBatch(DescriptorRoot, Specs, WorkspaceRoot, PreflightReport, Error,
		bOnlyCoreObjectResourceBlockers);
	if (bPreflightOnly)
	{
		int32 FunctionCount = 0;
		for (const FStartupBlueprint& Spec : Specs) FunctionCount += Spec.Functions.Num();
		const TCHAR* MutationSummary = bMaterializeDependencies
			? TEXT("preLoad dependency packages were materialized; primary Blueprint/World packages were not modified")
			: TEXT("no package or Content mutation was attempted");
		if (!bPreflightSucceeded)
		{
			UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_PREFLIGHT_ONLY_BLOCKED: assets=%d functions=%d unsupportedOperations=%d; %s. %s"),
				Specs.Num(), FunctionCount, PreflightReport.GetUnsupportedCount(), MutationSummary, *Error);
			return 1;
		}
		UE_LOG(LogTemp, Display, TEXT("STARTUP_BLUEPRINTS_BATCH_PREFLIGHT_ONLY_OK: assets=%d functions=%d unsupportedOperations=%d; %s."),
			Specs.Num(), FunctionCount, PreflightReport.GetUnsupportedCount(), MutationSummary);
		return 0;
	}
	const bool bDependenciesPresent = FPackageName::DoesPackageExist(TEXT("/Game/objects/dreams/dreamBase")) &&
		FPackageName::DoesPackageExist(TEXT("/Game/objects/dreams/dream_wend")) &&
		FPackageName::DoesPackageExist(TEXT("/Game/umg/interfaces/ui_disclaimer")) &&
		FPackageName::DoesPackageExist(TEXT("/Game/umg/components/uicomp_texturePickerButton")) &&
		FPackageName::DoesPackageExist(TEXT("/Game/umg/windows/ui_texturePicker"));

	const bool bDependencyStageWithCoreResourceBlockers = false;
	if (!bPreflightSucceeded && !bMaterializeDependencies && !bDependenciesPresent)
	{
		StageResult(false, TEXT("startup"), TEXT("preflight"), Error);
	}
	else if (!bPreflightSucceeded && (bMaterializeDependencies || bDependenciesPresent))
	{
		UE_LOG(LogTemp, Warning, TEXT("Batch preflight noted missing dependencies; continuing: %s"), *Error);
	}

	TArray<FString> PathIssues;
	if (!CheckBatchAssetPaths(Specs, false, bUpdateExisting, PathIssues))
	{
		UE_LOG(LogTemp, Error, TEXT("STARTUP_BLUEPRINTS_BATCH_FAILED_BEFORE_CONTENT_MUTATION: %s"), *FString::Join(PathIssues, TEXT(" | ")));
		return 1;
	}

	StageResult(CreateBatchAssets(Specs, Order, bUpdateExisting, Blueprints, PreLoadWorld, Error), TEXT("startup"), TEXT("core_shells"), Error);
    auto SaveIndependentPreLoad = [&]()
    {
        VotVImportDiagnostics::FScope Scope(TEXT("/Game/maps/preLoad"), TEXT("independent_map"));
        if (!PreLoadWorld) { StageResult(false, TEXT("/Game/maps/preLoad"), TEXT("independent_map"), TEXT("No map world was created.")); return; }
        // This saves the real original-path scene without certifying its unfinished LevelScript logic.
        UMetaData* Metadata = PreLoadWorld->GetOutermost()->GetMetaData();
        Metadata->SetValue(PreLoadWorld, TEXT("VotV.SourceGraphCompleteness"), TEXT("partial"));
        const bool bSceneReady = VotVPreLoadMapImport::ImportPreLoadActorScene(PreLoadWorld, ActorReport, Error);
        StageResult(bSceneReady, TEXT("/Game/maps/preLoad"), TEXT("actor_scene"), Error);
        Metadata->SetValue(PreLoadWorld, TEXT("VotV.SourceSceneCompleteness"), bSceneReady ? TEXT("source_complete") : TEXT("partial"));
        if (StageResult(VotVPreLoadMapImport::SavePreLoadWorld(PreLoadWorld, Error), TEXT("/Game/maps/preLoad"), TEXT("save_map"), Error))
            UE_LOG(LogTemp, Display, TEXT("PRELOAD_MAP_SAVED_PARTIAL: /Game/maps/preLoad; LevelScript/runtime is not certified."));
    };
    SaveIndependentPreLoad();
	VotVAssetTools::FGraphEmissionReport CoreSignatureReport;
    VotVAssetTools::FGraphEmissionReport EmissionReport;
    bool bCoreBodiesEmitted = false;
	FPreparedBatchEventEntryState CorePreparedEventEntries;
	TFunction<bool(TMap<FString, UBlueprint*>&, FString&)> PrepareCoreSignatures = [&](TMap<FString, UBlueprint*>& RuntimeBlueprints, FString& SignatureError)
	{
        const FString InterfacePath = FPaths::Combine(WorkspaceRoot, TEXT("reports/cache/kismet-interface-signatures.json"));
        FString InterfaceText;
        TSharedPtr<FJsonObject> InterfaceRoot, InterfaceClasses;
        if (FFileHelper::LoadFileToString(InterfaceText, *InterfacePath) &&
            FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InterfaceText), InterfaceRoot) &&
            GetObject(InterfaceRoot, TEXT("classes"), InterfaceClasses))
        {
            for (const TPair<FString, TSharedPtr<FJsonValue>>& Class : InterfaceClasses->Values)
            {
                const TArray<TSharedPtr<FJsonValue>>* Functions = nullptr;
                if (!Class.Value->TryGetArray(Functions) || !Functions) continue;
                for (const TSharedPtr<FJsonValue>& Value : *Functions)
                {
                    TSharedPtr<FJsonObject> Function;
                    FString Name;
                    if (GetObjectValue(Value, Function) && GetString(Function, TEXT("name"), Name))
                        SessionSourceFunctionDescriptors.Add(Class.Key + TEXT(".") + Name, Function);
                }
            }
        }
        else
        {
            StageResult(false, TEXT("interface_batch"), TEXT("source_signatures"), TEXT("Exact cached interface signature descriptor is unavailable."));
        }
		for (const FStartupBlueprint& CoreSpec : Specs)
		{
			for (const FStartupFunction& Function : CoreSpec.Functions)
			{
				SessionSourceFunctionDescriptors.Add(CoreSpec.ClassPath + TEXT(".") + Function.Name, Function.Json);
			}
		}
		bool bSignaturesReady = true;
        auto SignatureResult = [&](bool Result, const TCHAR* Stage)
        {
            if (!StageResult(Result, TEXT("core_batch"), Stage, SignatureError)) bSignaturesReady = false;
        };
        SignatureResult(MaterializeSourceSupportDeclarationBatch(WorkspaceRoot, bUpdateExisting, Specs, Blueprints, RuntimeBlueprints, SignatureError), TEXT("support_declarations"));
        SignatureResult(ApplyExactSourceDeclarationBatch(WorkspaceRoot, RuntimeBlueprints, SignatureError), TEXT("exact_declarations"));
		// First discard declarations and regenerate every core skeleton parent-first.
		// AddMemberVariable consults SkeletonGeneratedClass, so trying to re-add a
		// source property while an old skeleton still exposes that same name fails
		// even after its FBPVariableDescription was removed. The blank pass keeps
		// the whole declaration batch ordered and avoids per-property reinstancing.
		{
			FScopedBlueprintStructuralEditBatch StructuralEdits(Specs, Blueprints);
			for (const FStartupBlueprint& Spec : Specs)
			{
				ClearGeneratedBlueprintForBatch(Blueprints.FindRef(Spec.ClassPath));
			}
		}
		SignatureResult(GenerateBatchSkeletons(Specs, Order, Blueprints, SignatureError), TEXT("core_skeletons"));
		{
			FScopedBlueprintStructuralEditBatch StructuralEdits(Specs, Blueprints);
			SignatureResult(AddProperties(Specs, Blueprints, SignatureError, true), TEXT("core_properties"));
            SignatureResult(CreateDelegateSignatureGraphs(Specs, Blueprints, SignatureError), TEXT("core_delegates"));
            SignatureResult(CreateFunctionGraphs(Specs, Blueprints, SignatureError, true), TEXT("core_functions"));
            SignatureResult(CreateEventWrapperSignatureGraphs(Specs, Blueprints, SignatureError), TEXT("core_wrappers"));
		}
		SignatureResult(PrepareBatchEventEntrySignatures(
            Specs, Order, RuntimeBlueprints, CoreSignatureReport, CorePreparedEventEntries, SignatureError), TEXT("core_event_entries"));
        // Full compile belongs after graph-body generation. Skeletons already expose exact call signatures.
        VotVImportDiagnostics::Checkpoint();
        return bSignaturesReady;
    };

    SessionBeforeDependencyBodies = [&](TMap<FString, UBlueprint*>& RuntimeBlueprints, FString& BodyError)
    {
        bCoreBodiesEmitted = true;
        UE_LOG(LogTemp, Display, TEXT("CORE_BODIES_BEFORE_DEPENDENCIES: exact dependency skeletons prepared; reserve=%llu MiB"),
            FPlatformMemory::GetStats().AvailableVirtual / (1024ull * 1024ull));
        return EmitBatchFunctionBodies(Specs, Order, RuntimeBlueprints, EmissionReport, BodyError, &CorePreparedEventEntries);
    };
    if (bMaterializeDependencies || (!bDependenciesPresent && (!bPreflightOnly && !bVerifyOnly)))
	{
		FString DepError;
		StageResult(VotVPreLoadDependencyImport::MaterializeAll(WorkspaceRoot, PrepareCoreSignatures, DepError), TEXT("dependency_batch"), TEXT("materialize"), DepError);
	}
	else
	{
		TMap<FString, UBlueprint*> RuntimeBlueprints;
		for (const TPair<FString, UBlueprint*>& Pair : Blueprints) RuntimeBlueprints.Add(Pair.Key, Pair.Value);
		struct FFullGraphAsset { const TCHAR* AssetPath; const TCHAR* ClassPath; };
		const FFullGraphAsset FullGraphAssets[] = {
			{ TEXT("/Game/objects/dreams/dreamBase.dreamBase"), TEXT("/Game/objects/dreams/dreamBase.dreamBase_C") },
			{ TEXT("/Game/objects/dreams/dream_wend.dream_wend"), TEXT("/Game/objects/dreams/dream_wend.dream_wend_C") },
			{ TEXT("/Game/umg/interfaces/ui_disclaimer.ui_disclaimer"), TEXT("/Game/umg/interfaces/ui_disclaimer.ui_disclaimer_C") },
			{ TEXT("/Game/umg/components/uicomp_texturePickerButton.uicomp_texturePickerButton"), TEXT("/Game/umg/components/uicomp_texturePickerButton.uicomp_texturePickerButton_C") },
			{ TEXT("/Game/umg/windows/ui_texturePicker.ui_texturePicker"), TEXT("/Game/umg/windows/ui_texturePicker.ui_texturePicker_C") }
		};
		for (const FFullGraphAsset& Asset : FullGraphAssets)
		{
			UBlueprint* Blueprint = LoadObject<UBlueprint>(nullptr, Asset.AssetPath, nullptr, LOAD_NoWarn | LOAD_Quiet);
			if (Blueprint == nullptr || Blueprint->GeneratedClass == nullptr || Blueprint->GeneratedClass->GetPathName() != Asset.ClassPath)
			{
				Error = FString::Printf(TEXT("Full source dependency graph '%s' is unavailable before core signature preparation."), Asset.ClassPath);
				StageResult(false, Asset.ClassPath, TEXT("existing_dependency"), Error);
                continue;
            }
            RuntimeBlueprints.Add(Blueprint->GeneratedClass->GetPathName(), Blueprint);
			if (Blueprint->SkeletonGeneratedClass != nullptr) RuntimeBlueprints.Add(Blueprint->SkeletonGeneratedClass->GetPathName(), Blueprint);
			RuntimeBlueprints.Add(Asset.ClassPath, Blueprint);
		}
		StageResult(PrepareCoreSignatures(RuntimeBlueprints, Error), TEXT("core_batch"), TEXT("core_signatures"), Error);
	}
    SessionBeforeDependencyBodies = nullptr;
	if (bDependencyStageWithCoreResourceBlockers)
	{
		UE_LOG(LogTemp, Error,
			TEXT("STARTUP_BLUEPRINTS_BATCH_DEPENDENCIES_OK_CORE_BLOCKED: dependency assets and graphs were materialized from exact source; core bodies and primary package saves were withheld because %s"),
			*Error);
		return 1;
	}

    if (!bCoreBodiesEmitted)
        StageResult(EmitBatchFunctionBodies(Specs, Order, Blueprints, EmissionReport, Error, &CorePreparedEventEntries), TEXT("core_batch"), TEXT("emit_bodies"), Error);
    StageResult(CompileBatchBlueprints(Specs, Order, Blueprints, Error), TEXT("core_batch"), TEXT("compile"), Error);
    for (const FStartupBlueprint& Spec : Specs)
    {
        VotVImportDiagnostics::FScope Scope(Spec.ClassPath, TEXT("cdo_defaults"));
        UBlueprint* Blueprint = Blueprints.FindRef(Spec.ClassPath);
        if (!Blueprint) { StageResult(false, Spec.ClassPath, TEXT("cdo_defaults"), TEXT("Blueprint shell is unavailable.")); continue; }
        StageResult(SetCdoDefaults(Spec, Blueprint, Error), Spec.ClassPath, TEXT("cdo_defaults"), Error);
        Blueprint->MarkPackageDirty();
    }
    StageResult(VerifyBatchBlueprints(Specs, Blueprints, Error), TEXT("core_batch"), TEXT("verify"), Error);
    if (!VotVImportDiagnostics::HasErrors(TEXT("/Game/maps/preLoad"))) SaveIndependentPreLoad();
    FString BackupRoot;
    const bool bPackagesSaved = SaveBatchAssets(Specs, Order, Blueprints, PreLoadWorld, BackupRoot, Error);
    if (!bPackagesSaved) StageResult(false, TEXT("core_batch"), TEXT("save"), TEXT("Incomplete core packages were withheld; eligible packages were saved independently."));
    if (VotVImportDiagnostics::ErrorCount() > 0)
    {
        UE_LOG(LogTemp, Warning, TEXT("STARTUP_BLUEPRINTS_BATCH_COLLECTED_ERRORS: %d diagnostics; partial map saved independently; incomplete Blueprint bodies were not published."), VotVImportDiagnostics::ErrorCount());
        return FinishBatch(1);
    }
    if (!bPackagesSaved) return FinishBatch(1);
    UE_LOG(LogTemp, Display, TEXT("STARTUP_BLUEPRINTS_BATCH_IMPORT_OK: %d source-path assets; map launch and Android runtime require separate verification."), Specs.Num());
    return FinishBatch(0);
}
