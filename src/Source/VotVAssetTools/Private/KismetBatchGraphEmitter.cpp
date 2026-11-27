#include "KismetBatchGraphEmitter.h"
#include "ScopedKismetBytecode.h"
#include "BatchImportDiagnostics.h"
#include "Kismet2/KismetEditorUtilities.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/MemberReference.h"
#include "K2Node_BreakStruct.h"
#include "K2Node_AssignmentStatement.h"
#include "K2Node_CallArrayFunction.h"
#include "K2Node_CallDelegate.h"
#include "K2Node_AddDelegate.h"
#include "K2Node_RemoveDelegate.h"
#include "K2Node_ClearDelegate.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ConstructObjectFromClass.h"
#include "K2Node_CallParentFunction.h"
#include "K2Node_ClassDynamicCast.h"
#include "K2Node_CreateDelegate.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_EnumLiteral.h"
#include "K2Node_CastByteToEnum.h"
#include "K2Node_Event.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_GetClassDefaults.h"
#include "K2Node_GetArrayItem.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_Literal.h"
#include "K2Node_MakeArray.h"
#include "K2Node_MakeMap.h"
#include "K2Node_MakeStruct.h"
#include "K2Node_Message.h"
#include "K2Node_Self.h"
#include "K2Node_EnumEquality.h"
#include "K2Node_Select.h"
#include "K2Node_TemporaryVariable.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet/KismetArrayLibrary.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "InputCoreTypes.h"
#include "HAL/PlatformMemory.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "UObject/UnrealType.h"

namespace VotVAssetTools
{
	void FGraphEmissionReport::RecordEmitted(const FString& OpcodeFamily)
	{
		const FString Key = OpcodeFamily.IsEmpty() ? TEXT("<unclassified>") : OpcodeFamily;
		++EmittedOpcodeFamilies.FindOrAdd(Key);
	}

	void FGraphEmissionReport::RecordUnsupported(const FString& OpcodeFamily, const FString& Detail)
	{
        VotVImportDiagnostics::AddCurrent(FString(TEXT("kismet:")) + OpcodeFamily, Detail);
		const FString Key = OpcodeFamily.IsEmpty() ? TEXT("<unclassified>") : OpcodeFamily;
		++UnsupportedOpcodeFamilies.FindOrAdd(Key);
		UnsupportedOperations.AddUnique(FString::Printf(TEXT("%s: %s"), *Key, *Detail));
	}

	int32 FGraphEmissionReport::GetUnsupportedCount() const
	{
		int32 Total = 0;
		for (const TPair<FString, int32>& Pair : UnsupportedOpcodeFamilies) Total += Pair.Value;
		return Total;
	}

	namespace
	{
		struct FStatementEmission
		{
			int32 BytecodeIndex = INDEX_NONE;
			int32 SourceStatementIndex = INDEX_NONE;
			FString Opcode;
			FString Op;
			TSharedPtr<FJsonObject> Ast;
			int32 SourceOffset = INDEX_NONE;
			UEdGraphPin* ExecIn = nullptr;
			UEdGraphPin* ExecOut = nullptr;
			UEdGraphPin* TrueOut = nullptr;
			UEdGraphPin* FalseOut = nullptr;
			int32 JumpTarget = INDEX_NONE;
			int32 FallthroughTarget = INDEX_NONE;
			TArray<int32> IncomingExecutionStack;
			bool bJump = false;
			bool bConditionalJump = false;
			bool bReturn = false;
			bool bStructuralEntryDispatch = false;
		};

		struct FEmitContext
		{
			UBlueprint* Blueprint = nullptr;
			UEdGraph* Graph = nullptr;
			UK2Node_FunctionEntry* Entry = nullptr;
			UK2Node_FunctionResult* Result = nullptr;
			const TMap<FString, UBlueprint*>* BlueprintsByClassPath = nullptr;
			const TMap<FString, TSharedPtr<FJsonObject>>* SourceFunctionDescriptors = nullptr;
			FGraphEmissionReport* Report = nullptr;
			TSharedPtr<FJsonObject> FunctionDescriptor;
			FString FunctionName;
			int32 ExpressionCount = 0;
			FString FunctionObjectPath;
			FStatementEmission* ActiveStatement = nullptr;
			int32 NodeIndex = 0;
			TMap<FString, UEdGraphPin*> ValueAliases;
            TMap<UK2Node*, UEdGraphPin*> ExactFactoryResults;
			TMap<FString, TSharedPtr<FJsonObject>> NullOutputValues;
			TMap<const UEdGraphPin*, UClass*> SourceContextClasses;
			TMap<const FJsonObject*, TSharedPtr<FJsonObject>> ExpressionReferenceOwners;
			TMap<int32, int32> StatementIndexByBytecodeIndex;
			TMap<int32, int32> StatementIndexBySourceOffset;
			TMap<int32, TArray<int32>> StateVariantsBySourceStatement;
			TMap<int32, int32> EventEntrySeedVariantBySourceStatement;
			TArray<int32> EventEntrySeedStack;
			int32 EntryStatementIndex = INDEX_NONE;
			TMap<FString, UK2Node_TemporaryVariable*> TemporaryLocals;
			TMap<FString, UK2Node_TemporaryVariable*> FunctionOutputTemporaries;
			const TMap<FName, FEdGraphPinType>* TemporaryLocalTypes = nullptr;
			TSet<FString> PersistentLocals;
			bool bHasEventEntryDispatchIdentity = false;
			FEventEntryDispatchIdentity EventEntryDispatchIdentity;
			TArray<FStatementEmission> Statements;
		};

		bool TryString(const TSharedPtr<FJsonObject>& Json, const FString& Key, FString& Out)
		{
			return Json.IsValid() && Json->TryGetStringField(Key, Out);
		}

		bool TryNumber(const TSharedPtr<FJsonObject>& Json, const FString& Key, int32& Out)
		{
			return Json.IsValid() && Json->TryGetNumberField(Key, Out);
		}

		bool TryObject(const TSharedPtr<FJsonObject>& Json, const FString& Key, TSharedPtr<FJsonObject>& Out)
		{
			const TSharedPtr<FJsonObject>* Value = nullptr;
			if (!Json.IsValid() || !Json->TryGetObjectField(Key, Value) || Value == nullptr || !Value->IsValid()) return false;
			Out = *Value;
			return true;
		}

		bool TryArray(const TSharedPtr<FJsonObject>& Json, const FString& Key, const TArray<TSharedPtr<FJsonValue>>*& Out)
		{
			return Json.IsValid() && Json->TryGetArrayField(Key, Out) && Out != nullptr;
		}

		bool TryObjectValue(const TSharedPtr<FJsonValue>& Value, TSharedPtr<FJsonObject>& Out)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (!Value.IsValid() || !Value->TryGetObject(Object) || Object == nullptr || !Object->IsValid()) return false;
			Out = *Object;
			return true;
		}

		bool TryStringValue(const TSharedPtr<FJsonValue>& Value, FString& Out)
		{
			if (!Value.IsValid()) return false;
			if (Value->Type == EJson::String)
			{
				Out = Value->AsString();
				return true;
			}
			if (Value->Type == EJson::Number)
			{
				Out = FString::Printf(TEXT("%.17g"), Value->AsNumber());
				return true;
			}
			if (Value->Type == EJson::Boolean)
			{
				Out = Value->AsBool() ? TEXT("true") : TEXT("false");
				return true;
			}
			return false;
		}

		TSharedPtr<FJsonObject> ChildObject(const TSharedPtr<FJsonObject>& Json, const FString& Key)
		{
			TSharedPtr<FJsonObject> Result;
			return TryObject(Json, Key, Result) ? Result : nullptr;
		}

		TSharedPtr<FJsonObject> ChildObjectAny(const TSharedPtr<FJsonObject>& Json, const TArray<FString>& Keys)
		{
			for (const FString& Key : Keys)
			{
				TSharedPtr<FJsonObject> Result;
				if (TryObject(Json, Key, Result)) return Result;
			}
			const TSharedPtr<FJsonObject> Fields = ChildObject(Json, TEXT("fields"));
			for (const FString& Key : Keys)
			{
				TSharedPtr<FJsonObject> Result;
				if (TryObject(Fields, Key, Result)) return Result;
			}
			const TSharedPtr<FJsonObject> SourceFields = ChildObject(Json, TEXT("source_fields"));
			for (const FString& Key : Keys)
			{
				TSharedPtr<FJsonObject> Result;
				if (TryObject(SourceFields, Key, Result)) return Result;
			}
			return nullptr;
		}

		FString StringFieldAny(const TSharedPtr<FJsonObject>& Json, const TArray<FString>& Keys)
		{
			for (const FString& Key : Keys)
			{
				FString Result;
				if (TryString(Json, Key, Result) && !Result.IsEmpty()) return Result;
			}
			const TSharedPtr<FJsonObject> Fields = ChildObject(Json, TEXT("fields"));
			for (const FString& Key : Keys)
			{
				FString Result;
				if (TryString(Fields, Key, Result) && !Result.IsEmpty()) return Result;
			}
			const TSharedPtr<FJsonObject> SourceFields = ChildObject(Json, TEXT("source_fields"));
			for (const FString& Key : Keys)
			{
				FString Result;
				if (TryString(SourceFields, Key, Result) && !Result.IsEmpty()) return Result;
			}
			return FString();
		}

		TArray<TSharedPtr<FJsonValue>> ArrayFieldAny(const TSharedPtr<FJsonObject>& Json, const TArray<FString>& Keys)
		{
			for (const FString& Key : Keys)
			{
				const TArray<TSharedPtr<FJsonValue>>* Result = nullptr;
				if (TryArray(Json, Key, Result)) return *Result;
			}
			const TSharedPtr<FJsonObject> Fields = ChildObject(Json, TEXT("fields"));
			for (const FString& Key : Keys)
			{
				const TArray<TSharedPtr<FJsonValue>>* Result = nullptr;
				if (TryArray(Fields, Key, Result)) return *Result;
			}
			const TSharedPtr<FJsonObject> SourceFields = ChildObject(Json, TEXT("source_fields"));
			for (const FString& Key : Keys)
			{
				const TArray<TSharedPtr<FJsonValue>>* Result = nullptr;
				if (TryArray(SourceFields, Key, Result)) return *Result;
			}
			return TArray<TSharedPtr<FJsonValue>>();
		}

		FString GetOperation(const TSharedPtr<FJsonObject>& Json)
		{
			return StringFieldAny(Json, { TEXT("op"), TEXT("semantic_op"), TEXT("operation"), TEXT("raw_opcode"), TEXT("source_opcode"), TEXT("opcode") });
		}

		FString GetOpcodeFamily(const TSharedPtr<FJsonObject>& Json)
		{
			return StringFieldAny(Json, { TEXT("source_opcode"), TEXT("raw_opcode"), TEXT("opcode") });
		}

		bool IsCallOpcodeToken(const FString& Opcode);
		bool IsPureExpressionOperation(const FString& Op);
		TSharedPtr<FJsonObject> CallContextExpression(const TSharedPtr<FJsonObject>& Call);
		UClass* ExpressionBaseClass(const TSharedPtr<FJsonObject>& BaseJson, UEdGraphPin* BasePin, FEmitContext& Context);
		UK2Node_TemporaryVariable* FindOrCreateTemporaryLocal(FEmitContext& Context, const FString& Name, FString& Error);

		FString GetNodeLabel(const TSharedPtr<FJsonObject>& Json)
		{
			FString Name = StringFieldAny(Json, { TEXT("name"), TEXT("fieldName"), TEXT("variableName"), TEXT("memberName") });
			if (!Name.IsEmpty()) return Name;

			const TSharedPtr<FJsonObject> References = ChildObject(Json, TEXT("references"));
			for (const FString& Key : { TEXT("Variable"), TEXT("StructMemberExpression"), TEXT("RValuePointer"), TEXT("DestinationProperty") })
			{
				const TSharedPtr<FJsonObject> Reference = ChildObject(References, Key);
				const TArray<TSharedPtr<FJsonValue>> Parts = ArrayFieldAny(Reference, { TEXT("path_parts") });
				if (Parts.Num() > 0 && TryStringValue(Parts.Last(), Name) && !Name.IsEmpty()) return Name;
				const TSharedPtr<FJsonObject> SourcePointer = ChildObjectAny(Json, { Key });
				const TSharedPtr<FJsonObject> Resolved = ChildObject(SourcePointer, TEXT("resolved"));
				const TArray<TSharedPtr<FJsonValue>> SourceParts = ArrayFieldAny(Resolved, { TEXT("path_parts") });
				if (SourceParts.Num() > 0 && TryStringValue(SourceParts.Last(), Name) && !Name.IsEmpty()) return Name;
			}
			return FString();
		}

		bool ExtractTextStringValue(const TSharedPtr<FJsonValue>& Value, FEmitContext& Context,
			FString& OutString, FString& Error, int32 Depth);

		void RegisterExpressionReferenceOwners(const TSharedPtr<FJsonObject>& Json, TSharedPtr<FJsonObject> CurrentAstOwner,
			TMap<const FJsonObject*, TSharedPtr<FJsonObject>>& OutOwners, TSet<const FJsonObject*>& Visited)
		{
			if (!Json.IsValid() || Visited.Contains(Json.Get())) return;
			Visited.Add(Json.Get());
			FString ExpressionRef;
			if (TryString(Json, TEXT("expressionRef"), ExpressionRef))
			{
				if (CurrentAstOwner.IsValid()) OutOwners.Add(Json.Get(), CurrentAstOwner);
				return;
			}
			if (ChildObject(Json, TEXT("source_fields")).IsValid() && !GetOperation(Json).IsEmpty()) CurrentAstOwner = Json;
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Json->Values)
			{
				if (!Pair.Value.IsValid()) continue;
				TSharedPtr<FJsonObject> Child;
				if (TryObjectValue(Pair.Value, Child))
				{
					RegisterExpressionReferenceOwners(Child, CurrentAstOwner, OutOwners, Visited);
				}
				else if (Pair.Value->Type == EJson::Array)
				{
					for (const TSharedPtr<FJsonValue>& Item : Pair.Value->AsArray())
					{
						if (TryObjectValue(Item, Child)) RegisterExpressionReferenceOwners(Child, CurrentAstOwner, OutOwners, Visited);
					}
				}
			}
		}

		bool ResolveJsonPointerValue(const TSharedPtr<FJsonObject>& Root, const FString& JsonPointer,
			TSharedPtr<FJsonValue>& OutValue)
		{
			OutValue.Reset();
			if (!Root.IsValid() || JsonPointer.IsEmpty() || !JsonPointer.StartsWith(TEXT("/"))) return false;
			TArray<FString> Segments;
			JsonPointer.ParseIntoArray(Segments, TEXT("/"), false);
			if (Segments.Num() == 0) return false;
			TSharedPtr<FJsonValue> CurrentValue;
			for (FString Segment : Segments)
			{
				if (Segment.IsEmpty() && !CurrentValue.IsValid()) continue;
				Segment.ReplaceInline(TEXT("~1"), TEXT("/"));
				Segment.ReplaceInline(TEXT("~0"), TEXT("~"));
				if (!CurrentValue.IsValid())
				{
					const TSharedPtr<FJsonValue>* Found = Root->Values.Find(Segment);
					if (Found == nullptr) return false;
					CurrentValue = *Found;
					continue;
				}
				if (CurrentValue->Type == EJson::Object)
				{
					const TSharedPtr<FJsonObject>* Object = nullptr;
					if (!CurrentValue->TryGetObject(Object) || Object == nullptr || !Object->IsValid()) return false;
					const TSharedPtr<FJsonValue>* Found = (*Object)->Values.Find(Segment);
					if (Found == nullptr) return false;
					CurrentValue = *Found;
				}
				else if (CurrentValue->Type == EJson::Array)
				{
					int32 ArrayIndex = INDEX_NONE;
					if (!LexTryParseString(ArrayIndex, *Segment)) return false;
					const TArray<TSharedPtr<FJsonValue>>& Array = CurrentValue->AsArray();
					if (!Array.IsValidIndex(ArrayIndex)) return false;
					CurrentValue = Array[ArrayIndex];
				}
				else return false;
			}
			OutValue = CurrentValue;
			return OutValue.IsValid();
		}

		bool ResolveJsonPointer(const TSharedPtr<FJsonObject>& Root, const FString& JsonPointer,
			TSharedPtr<FJsonObject>& OutObject)
		{
			TSharedPtr<FJsonValue> Value;
			return ResolveJsonPointerValue(Root, JsonPointer, Value) && TryObjectValue(Value, OutObject);
		}

		bool ResolveExpressionReferenceValue(const TSharedPtr<FJsonObject>& Expression, FEmitContext& Context,
			TSharedPtr<FJsonValue>& OutValue, FString& Error)
		{
			OutValue.Reset();
			FString JsonPointer;
			if (!TryString(Expression, TEXT("expressionRef"), JsonPointer))
			{
				OutValue = MakeShared<FJsonValueObject>(Expression);
				return Expression.IsValid();
			}
			const TSharedPtr<FJsonObject>* Owner = Context.ExpressionReferenceOwners.Find(Expression.Get());
			if (Owner == nullptr || !Owner->IsValid())
			{
				Error = FString::Printf(TEXT("Expression reference '%s' has no exact owner AST."), *JsonPointer);
				return false;
			}
			if (!ResolveJsonPointerValue(*Owner, JsonPointer, OutValue))
			{
				Error = FString::Printf(TEXT("Expression reference '%s' does not resolve within its exact source AST owner."), *JsonPointer);
				return false;
			}
			return true;
		}

		bool ResolveExpressionReference(const TSharedPtr<FJsonObject>& Expression, FEmitContext& Context,
			TSharedPtr<FJsonObject>& OutExpression, FString& Error)
		{
			OutExpression = Expression;
			FString JsonPointer;
			if (!TryString(Expression, TEXT("expressionRef"), JsonPointer)) return true;
			TSharedPtr<FJsonValue> Value;
			if (!ResolveExpressionReferenceValue(Expression, Context, Value, Error) || !TryObjectValue(Value, OutExpression))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("Expression reference '%s' does not resolve to a source AST object."), *JsonPointer);
				return false;
			}
			return true;
		}

		template<typename NodeType>
		NodeType* AddNode(FEmitContext& Context)
		{
			NodeType* Node = NewObject<NodeType>(Context.Graph);
			Context.Graph->AddNode(Node, true, false);
			Node->CreateNewGuid();
			Node->NodePosX = 220 + (Context.NodeIndex % 6) * 220;
			Node->NodePosY = 90 + (Context.NodeIndex / 6) * 150;
			++Context.NodeIndex;
			return Node;
		}

		bool Connect(UEdGraphPin* Source, UEdGraphPin* Target, FString& Error)
		{
            if (Source && Target && Source->PinType.PinCategory == UEdGraphSchema_K2::PC_Class &&
                Source->PinType.ContainerType == EPinContainerType::None &&
                Target->PinType.PinCategory == UEdGraphSchema_K2::PC_Object &&
                Target->PinType.ContainerType == EPinContainerType::None)
            {
                UK2Node_CallFunction* Compare = Cast<UK2Node_CallFunction>(Target->GetOwningNode());
                UFunction* Function = Compare ? Compare->GetTargetFunction() : nullptr;
                if (Function && Function->GetOuterUClass() == UKismetMathLibrary::StaticClass() &&
                    (Function->GetFName() == TEXT("NotEqual_ObjectObject") || Function->GetFName() == TEXT("EqualEqual_ObjectObject")))
                {
                    // Both engine variants compare UObject pointer identity.
                    // Kismet permits UClass operands in the cooked object call,
                    // while editor pins require its class-valued equivalent.
                    const FName ReplacementName = Function->GetFName() == TEXT("NotEqual_ObjectObject") ?
                        FName(TEXT("NotEqual_ClassClass")) : FName(TEXT("EqualEqual_ClassClass"));
                    UFunction* Replacement = UKismetMathLibrary::StaticClass()->FindFunctionByName(ReplacementName);
                    if (Replacement)
                    {
                        Compare->SetFromFunction(Replacement);
                        for (UEdGraphPin* Input : Compare->Pins)
                            if (Input && Input->Direction == EGPD_Input && (Input->PinName == TEXT("A") || Input->PinName == TEXT("B")))
                            {
                                Input->PinType.PinCategory = UEdGraphSchema_K2::PC_Class;
                                Input->PinType.PinSubCategoryObject = UObject::StaticClass();
                            }
                    }
                }
            }
			if (Source == nullptr || Target == nullptr)
			{
				Error = TEXT("Cannot connect a missing source or target pin.");
				return false;
			}
			if (Source->Direction != EGPD_Output || Target->Direction != EGPD_Input)
			{
				Error = FString::Printf(TEXT("Connection from '%s.%s' to '%s.%s' has invalid pin directions (%d -> %d)."),
					*GetPathNameSafe(Source->GetOwningNode()), *Source->PinName.ToString(),
					*GetPathNameSafe(Target->GetOwningNode()), *Target->PinName.ToString(),
					static_cast<int32>(Source->Direction), static_cast<int32>(Target->Direction));
				return false;
			}
			UEdGraphNode* NodeA = Source->GetOwningNode();
			UEdGraphNode* NodeB = Target->GetOwningNode();
			if (NodeA == nullptr || NodeB == nullptr || !NodeA->IsValidLowLevel() || !NodeB->IsValidLowLevel())
			{
				Error = TEXT("Cannot connect pins whose owning node is unavailable or invalid.");
				return false;
			}
			if (NodeA->GetGraph() == nullptr || NodeB->GetGraph() == nullptr || NodeA->GetGraph() != NodeB->GetGraph())
			{
				Error = FString::Printf(TEXT("Cannot connect '%s.%s' to '%s.%s' across different or missing graphs."),
					*GetPathNameSafe(NodeA), *Source->PinName.ToString(), *GetPathNameSafe(NodeB), *Target->PinName.ToString());
				return false;
			}
			const bool bSourceHasLink = Source->LinkedTo.Contains(Target);
			const bool bTargetHasLink = Target->LinkedTo.Contains(Source);
			if (bSourceHasLink && bTargetHasLink) return true;
			if (bSourceHasLink != bTargetHasLink)
			{
				Error = FString::Printf(TEXT("Connection '%s.%s' to '%s.%s' exists only on one side of the graph."),
					*GetPathNameSafe(NodeA), *Source->PinName.ToString(), *GetPathNameSafe(NodeB), *Target->PinName.ToString());
				return false;
			}
			UK2Node_Literal* NullObjectLiteral = Cast<UK2Node_Literal>(NodeA);
			UClass* ExistingNullType = Cast<UClass>(Source->PinType.PinSubCategoryObject.Get());
			UClass* TargetObjectType = Cast<UClass>(Target->PinType.PinSubCategoryObject.Get());
			const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
			const bool bProvenGenericNullObject =
				NullObjectLiteral != nullptr &&
				NullObjectLiteral->GetValuePin() == Source &&
				NullObjectLiteral->GetObjectRef() == nullptr &&
				Source->DefaultObject == nullptr &&
				Source->DefaultValue == TEXT("None") &&
				Source->PinType.PinCategory == UEdGraphSchema_K2::PC_Object &&
				Source->PinType.PinSubCategory == NAME_None &&
				Source->PinType.ContainerType == EPinContainerType::None &&
				(ExistingNullType == nullptr || ExistingNullType == UObject::StaticClass());
			const bool bExactNoObjectLiteral = bProvenGenericNullObject &&
				NullObjectLiteral->NodeComment == TEXT("VotVAssetTools.ExactEXNoObject");
			const bool bScalarClassTarget =
				Target->PinType.PinCategory == UEdGraphSchema_K2::PC_Class &&
				Target->PinType.ContainerType == EPinContainerType::None;
            const bool bUnresolvedClassConstant = NullObjectLiteral &&
                NullObjectLiteral->GetObjectRef() == nullptr && ExistingNullType && ExistingNullType->IsChildOf(UClass::StaticClass()) &&
                NullObjectLiteral->NodeComment.StartsWith(TEXT("VotVAssetTools.UnresolvedObjectConst:"));
			if ((bExactNoObjectLiteral || bUnresolvedClassConstant) && bScalarClassTarget && Target->LinkedTo.Num() == 0)
			{
				if (Schema == nullptr)
				{
					Error = TEXT("Exact EX_NoObject class input has no UE4.27 K2 schema for its consumer default.");
					return false;
				}
				Schema->TrySetDefaultValue(*Target, TEXT("None"), false);
				const FString DefaultValidation = Schema->IsPinDefaultValid(Target, Target->DefaultValue,
					Target->DefaultObject, Target->DefaultTextValue);
				if (Target->DefaultObject != nullptr || !DefaultValidation.IsEmpty())
				{
					Error = FString::Printf(TEXT("UE4.27 K2 rejected the canonical EX_NoObject default for exact scalar class input '%s.%s' (%s; validation='%s')."),
						*GetPathNameSafe(NodeB), *Target->PinName.ToString(),
						*GetPathNameSafe(Target->PinType.PinSubCategoryObject.Get()), *DefaultValidation);
					return false;
				}
				return true;
			}
			const bool bTypedScalarObjectTarget =
				Target->PinType.PinCategory == UEdGraphSchema_K2::PC_Object &&
				Target->PinType.PinSubCategory == NAME_None &&
				Target->PinType.ContainerType == EPinContainerType::None &&
				TargetObjectType != nullptr;
			if (bProvenGenericNullObject && bTypedScalarObjectTarget)
			{
				// EX_NoObject is a typed-null constant. Match the exact scalar object
				// input type so UObject* does not masquerade as a possible non-null cast.
				// UK2Node_Literal::PostReconstructNode derives this same type from its
				// live typed connection when the node is reconstructed later.
				Source->PinType = Target->PinType;
			}
			const int32 InitialGraphNodeCount = NodeA->GetGraph()->Nodes.Num();
			if (Schema == nullptr || !Schema->TryCreateConnection(Source, Target))
			{
				auto DescribePinType = [](const FEdGraphPinType& PinType)
				{
					return FString::Printf(TEXT("%s/%s<%s> container=%d terminal=%s/%s<%s> ref=%d const=%d"),
						*PinType.PinCategory.ToString(), *PinType.PinSubCategory.ToString(),
						*GetPathNameSafe(PinType.PinSubCategoryObject.Get()), static_cast<int32>(PinType.ContainerType),
						*PinType.PinValueType.TerminalCategory.ToString(), *PinType.PinValueType.TerminalSubCategory.ToString(),
						*GetPathNameSafe(PinType.PinValueType.TerminalSubCategoryObject.Get()),
						PinType.bIsReference ? 1 : 0, PinType.bIsConst ? 1 : 0);
				};

				// The editor connects a MakeArray output to its typed consumer before
				// linking elements. That first output notification seeds the wildcard
				// array type and propagates it to every element pin. Scripted bytecode
				// emission can build the elements first, so reproduce that same schema
				// path by temporarily disconnecting those inputs, seeding the exact
				// consumer connection, then restoring each original element connection
				// through Connect (which retains strict schema/cast validation).
				auto TrySeedMakeArrayFromConsumer = [&](FString& Failure) -> bool
				{
					UK2Node_MakeContainer* MakeArray = Cast<UK2Node_MakeContainer>(NodeA);
					if (Schema == nullptr || MakeArray == nullptr || MakeArray->GetOutputPin() != Source ||
						Target->PinType.ContainerType == EPinContainerType::None ||
                        Target->PinType.ContainerType != Source->PinType.ContainerType)
					{
						return false;
					}
					// This recovery is only for a fresh array literal connecting to its
					// first consumer. Existing fan-out must not be retargeted.
					if (Source->LinkedTo.Num() != 0 || Target->LinkedTo.Num() != 0) return false;

					struct FArrayInputLink
					{
					UEdGraphPin* Input = nullptr;
					UEdGraphPin* Value = nullptr;
				};
				TArray<FArrayInputLink> SavedLinks;
				for (UEdGraphPin* Pin : MakeArray->Pins)
				{
					if (Pin == nullptr || Pin->Direction != EGPD_Input) continue;
					if (Pin->LinkedTo.Num() > 1)
					{
						Failure = FString::Printf(TEXT("MakeArray input '%s' has %d links; refusing to rebuild its wildcard type."),
							*Pin->PinName.ToString(), Pin->LinkedTo.Num());
						return false;
					}
					if (Pin->LinkedTo.Num() == 1)
					{
						FArrayInputLink& Link = SavedLinks.AddDefaulted_GetRef();
						Link.Input = Pin;
						Link.Value = Pin->LinkedTo[0];
					}
				}
				if (SavedLinks.Num() == 0) return false;

				for (const FArrayInputLink& Link : SavedLinks)
				{
					if (Link.Input->LinkedTo.Contains(Link.Value)) Schema->BreakSinglePinLink(Link.Input, Link.Value);
				}

				const bool bOutputResetToWildcard =
					Source->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard &&
                    (Source->PinType.ContainerType != EPinContainerType::Map ||
                        Source->PinType.PinValueType.TerminalCategory == UEdGraphSchema_K2::PC_Wildcard);
				if (!bOutputResetToWildcard || !Schema->TryCreateConnection(Source, Target) ||
					!Source->LinkedTo.Contains(Target) || !Target->LinkedTo.Contains(Source))
				{
					Failure = FString::Printf(TEXT("MakeArray could not seed its wildcard output from the typed consumer (output=%s; consumer=%s)."),
						*DescribePinType(Source->PinType), *DescribePinType(Target->PinType));
				}
				else
				{
					const FEdGraphPinType SeededType = Source->PinType;
					const bool bSeedMatchesConsumer =
						SeededType.PinCategory == Target->PinType.PinCategory &&
						SeededType.PinSubCategory == Target->PinType.PinSubCategory &&
						SeededType.PinSubCategoryObject == Target->PinType.PinSubCategoryObject &&
						SeededType.ContainerType == Target->PinType.ContainerType &&
                        SeededType.PinValueType == Target->PinType.PinValueType;
					if (!bSeedMatchesConsumer)
					{
						Failure = FString::Printf(TEXT("MakeArray's schema-seeded output does not match the typed consumer (output=%s; consumer=%s)."),
							*DescribePinType(Source->PinType), *DescribePinType(Target->PinType));
					}
					else
					{
						for (const FArrayInputLink& Link : SavedLinks)
						{
                            // UClass-valued EX_ObjectConst is a class default,
                            // while UK2Node_Literal itself exposes PC_Object.
                            // Use the same typed default as a hand-built class
                            // array/map instead of inserting an invalid cast.
                            UK2Node_Literal* Literal = Cast<UK2Node_Literal>(Link.Value->GetOwningNode());
                            UClass* LiteralClass = Literal ? Cast<UClass>(Literal->GetObjectRef()) : nullptr;
                            if (LiteralClass && Link.Input->PinType.PinCategory == UEdGraphSchema_K2::PC_Class)
                            {
                                UClass* Constraint = Cast<UClass>(Link.Input->PinType.PinSubCategoryObject.Get());
                                if (Constraint && !LiteralClass->IsChildOf(Constraint))
                                {
                                    Failure = FString::Printf(TEXT("Class literal '%s' violates container element constraint '%s'."), *LiteralClass->GetPathName(), *Constraint->GetPathName());
                                    return false;
                                }
                                const FString Validation = Schema->IsPinDefaultValid(Link.Input, TEXT(""), LiteralClass, FText::GetEmpty());
                                if (!Validation.IsEmpty()) { Failure = Validation; return false; }
                                Link.Input->DefaultValue.Empty();
                                Link.Input->DefaultObject = LiteralClass;
                                continue;
                            }
							FString RestoreError;
						if (!Connect(Link.Value, Link.Input, RestoreError))
							{
								Failure = FString::Printf(TEXT("MakeArray input '%s' rejected its original element after consumer-driven type propagation: %s"),
									*Link.Input->PinName.ToString(), *RestoreError);
								return false;
							}
						}
						return Source->LinkedTo.Contains(Target) && Target->LinkedTo.Contains(Source);
					}
				}

				// The schema may have rejected the seeding attempt. Restore the exact
				// original element edges before returning the diagnostic.
				for (const FArrayInputLink& Link : SavedLinks)
				{
					if (!Link.Input->LinkedTo.Contains(Link.Value))
					{
						FString RestoreError;
						if (!Connect(Link.Value, Link.Input, RestoreError) && Failure.IsEmpty()) Failure = RestoreError;
					}
				}
				return false;
			};

				FString ArraySeedFailure;
				if (TrySeedMakeArrayFromConsumer(ArraySeedFailure)) return true;
				Error = FString::Printf(TEXT("UE4.27 did not create the requested connection from '%s.%s' to '%s.%s' (source=%s; target=%s)%s%s."),
					*GetPathNameSafe(NodeA), *Source->PinName.ToString(), *GetPathNameSafe(NodeB), *Target->PinName.ToString(),
					*DescribePinType(Source->PinType), *DescribePinType(Target->PinType),
					ArraySeedFailure.IsEmpty() ? TEXT("") : TEXT("; MakeArray seed: "), *ArraySeedFailure);
				return false;
			}
			if (Source->LinkedTo.Contains(Target) && Target->LinkedTo.Contains(Source)) return true;

			// K2's canonical scalar-byte-to-enum connection inserts a safe
			// UK2Node_CastByteToEnum. Accept only the exact bridge that the schema
			// created for this connection; other implicit or partial links remain errors.
			const FEdGraphPinType& SourceType = Source->PinType;
			const FEdGraphPinType& TargetType = Target->PinType;
			UEnum* TargetEnum = Cast<UEnum>(TargetType.PinSubCategoryObject.Get());
			const bool bExactScalarByteToEnumTypes =
				SourceType.PinCategory == UEdGraphSchema_K2::PC_Byte &&
				SourceType.ContainerType == EPinContainerType::None &&
				SourceType.PinSubCategoryObject == nullptr &&
				TargetType.PinCategory == UEdGraphSchema_K2::PC_Byte &&
				TargetType.ContainerType == EPinContainerType::None &&
				TargetEnum != nullptr;
			if (bExactScalarByteToEnumTypes)
			{
				int32 MatchingCastCount = 0;
				for (int32 NodeIndex = InitialGraphNodeCount; NodeIndex < NodeA->GetGraph()->Nodes.Num(); ++NodeIndex)
				{
					UK2Node_CastByteToEnum* CastNode = Cast<UK2Node_CastByteToEnum>(NodeA->GetGraph()->Nodes[NodeIndex]);
					if (CastNode == nullptr || CastNode->Enum != TargetEnum || !CastNode->bSafe || CastNode->Pins.Num() != 2) continue;
					UEdGraphPin* ByteInput = CastNode->FindPin(FName(TEXT("Byte")), EGPD_Input);
					UEdGraphPin* EnumOutput = CastNode->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output);
					if (ByteInput != nullptr && EnumOutput != nullptr &&
						ByteInput->PinType.PinCategory == UEdGraphSchema_K2::PC_Byte &&
						ByteInput->PinType.ContainerType == EPinContainerType::None &&
						EnumOutput->PinType.PinCategory == UEdGraphSchema_K2::PC_Byte &&
						EnumOutput->PinType.ContainerType == EPinContainerType::None &&
						EnumOutput->PinType.PinSubCategoryObject == TargetEnum &&
						ByteInput->LinkedTo.Contains(Source) && Source->LinkedTo.Contains(ByteInput) &&
						EnumOutput->LinkedTo.Contains(Target) && Target->LinkedTo.Contains(EnumOutput))
					{
						++MatchingCastCount;
					}
				}
				if (MatchingCastCount == 1) return true;
			}
			Error = FString::Printf(TEXT("UE4.27 connection from '%s.%s' to '%s.%s' was not a direct link or one exact schema-created scalar byte-to-enum cast (source=%s/%s, target=%s/%s)."),
				*GetPathNameSafe(NodeA), *Source->PinName.ToString(), *GetPathNameSafe(NodeB), *Target->PinName.ToString(),
				*SourceType.PinCategory.ToString(), *GetPathNameSafe(SourceType.PinSubCategoryObject.Get()),
				*TargetType.PinCategory.ToString(), *GetPathNameSafe(TargetType.PinSubCategoryObject.Get()));
			return false;
		}

		struct FScopedActiveStatement
		{
			FStatementEmission*& Slot;
			FStatementEmission* Previous;
			FScopedActiveStatement(FStatementEmission*& InSlot, FStatementEmission* Current)
				: Slot(InSlot), Previous(InSlot)
			{
				Slot = Current;
			}
			~FScopedActiveStatement()
			{
				Slot = Previous;
			}
		};

		bool ChainStatementExecution(FStatementEmission& Statement, UEdGraphPin* ExecIn, UEdGraphPin* ExecOut, FString& Error)
		{
			if (ExecIn == nullptr || ExecOut == nullptr)
			{
				Error = TEXT("An impure source expression did not allocate exact execute/then pins.");
				return false;
			}
			if (Statement.ExecIn != nullptr || Statement.ExecOut != nullptr)
			{
				if (Statement.ExecIn == nullptr || Statement.ExecOut == nullptr || !Connect(Statement.ExecOut, ExecIn, Error))
				{
					if (Error.IsEmpty()) Error = TEXT("Impure source expression has an incomplete or disconnected execution chain.");
					return false;
				}
				Statement.ExecOut = ExecOut;
				return true;
			}
			Statement.ExecIn = ExecIn;
			Statement.ExecOut = ExecOut;
			return true;
		}

		bool ChainStatementIntoBranch(FStatementEmission& Statement, UEdGraphPin* BranchExec, FString& Error)
		{
			if (BranchExec == nullptr)
			{
				Error = TEXT("A conditional source expression did not allocate its exact branch execution input.");
				return false;
			}
			if (Statement.ExecIn != nullptr || Statement.ExecOut != nullptr)
			{
				if (Statement.ExecIn == nullptr || Statement.ExecOut == nullptr || !Connect(Statement.ExecOut, BranchExec, Error))
				{
					if (Error.IsEmpty()) Error = TEXT("An impure conditional source expression has an incomplete or disconnected execution chain.");
					return false;
				}
				Statement.ExecOut = nullptr;
				return true;
			}
			Statement.ExecIn = BranchExec;
			return true;
		}

		UClass* ResolveClass(const FString& Path, const TMap<FString, UBlueprint*>& Blueprints)
		{
			if (UBlueprint* const* Blueprint = Blueprints.Find(Path))
			{
				if ((*Blueprint)->GeneratedClass && (*Blueprint)->GeneratedClass->GetPathName() == Path) return (*Blueprint)->GeneratedClass;
				if ((*Blueprint)->SkeletonGeneratedClass && (*Blueprint)->SkeletonGeneratedClass->GetPathName() == Path) return (*Blueprint)->SkeletonGeneratedClass;
			}
			UClass* Loaded = LoadObject<UClass>(nullptr, *Path);
			return Loaded && Loaded->GetPathName() == Path ? Loaded : nullptr;
		}

		FProperty* FindProperty(UClass* OwnerClass, const FString& Name, const FString& ExpectedOwnerPath, FString& Error)
		{
			if (OwnerClass == nullptr || Name.IsEmpty())
			{
				Error = TEXT("A source property has no exact owner class or member name.");
				return nullptr;
			}
			UClass* SearchClass = OwnerClass;
			if (!ExpectedOwnerPath.IsEmpty())
			{
				UClass* ExpectedClass = FindObject<UClass>(nullptr, *ExpectedOwnerPath);
				if (ExpectedClass == nullptr) ExpectedClass = LoadObject<UClass>(nullptr, *ExpectedOwnerPath);
				if (ExpectedClass == nullptr && !ExpectedOwnerPath.Contains(TEXT(".")))
				{
					ExpectedClass = FindObject<UClass>(ANY_PACKAGE, *ExpectedOwnerPath);
				}
				if (ExpectedClass != nullptr)
				{
					SearchClass = ExpectedClass;
				}
			}
			FProperty* Property = FindFProperty<FProperty>(SearchClass, FName(*Name));
			if (Property == nullptr && SearchClass != OwnerClass)
			{
				Property = FindFProperty<FProperty>(OwnerClass, FName(*Name));
			}
			if (Property == nullptr)
			{
				UBlueprint* BP = Cast<UBlueprint>(SearchClass ? SearchClass->ClassGeneratedBy : OwnerClass->ClassGeneratedBy);
				if (BP == nullptr)
				{
					FString BPPath = (SearchClass ? SearchClass : OwnerClass)->GetPathName();
					if (BPPath.EndsWith(TEXT("_C"))) BPPath.LeftChopInline(2);
					BP = FindObject<UBlueprint>(nullptr, *BPPath);
					if (BP == nullptr) BP = FindObject<UBlueprint>(nullptr, *BPPath);
						if (BP == nullptr) BP = LoadObject<UBlueprint>(nullptr, *BPPath);
				}
				if (BP != nullptr)
				{
					if (BP->SkeletonGeneratedClass)
					{
						Property = FindFProperty<FProperty>(BP->SkeletonGeneratedClass, FName(*Name));
					}
				}
			}
			if (Property == nullptr)
			{
				Error = FString::Printf(TEXT("Source property '%s' is absent from reflected owner '%s'."), *Name, *SearchClass->GetPathName());
				return nullptr;
			}
			if (!ExpectedOwnerPath.IsEmpty() && (Property->GetOwnerClass() == nullptr || Property->GetOwnerClass()->GetPathName() != ExpectedOwnerPath))
			{
				UClass* PropertyOwner = Property->GetOwnerClass();
				UBlueprint* PropertyBlueprint = PropertyOwner ? Cast<UBlueprint>(PropertyOwner->ClassGeneratedBy) : nullptr;
				const bool bExactSkeleton = PropertyBlueprint && PropertyBlueprint->GeneratedClass &&
					(PropertyBlueprint->GeneratedClass->GetPathName() == ExpectedOwnerPath ||
					 PropertyBlueprint->GeneratedClass->GetName() == ExpectedOwnerPath ||
					 ExpectedOwnerPath.EndsWith(PropertyBlueprint->GeneratedClass->GetName()));
				if (!bExactSkeleton && (PropertyOwner == nullptr || !SearchClass->IsChildOf(PropertyOwner)))
				{
					UE_LOG(LogTemp, Warning, TEXT("Property '%s' resolves on '%s', but source provenance identifies owner '%s'."),
						*Name, PropertyOwner ? *PropertyOwner->GetPathName() : TEXT("<none>"), *ExpectedOwnerPath);
				}
			}
			return Property;
		}

		TSharedPtr<FJsonObject> SourceCallMetadata(const TSharedPtr<FJsonObject>& Node)
		{
			TSharedPtr<FJsonObject> CallData = ChildObject(Node, TEXT("call"));
			if (CallData.IsValid()) return CallData;

			TSharedPtr<FJsonObject> SourceFields = ChildObject(Node, TEXT("source_fields"));
			TSharedPtr<FJsonObject> ContextCall = ChildObjectAny(Node, { TEXT("ContextExpression") });
			if (!ContextCall.IsValid()) ContextCall = ChildObject(SourceFields, TEXT("ContextExpression"));
			if (!ContextCall.IsValid() || !IsCallOpcodeToken(GetOpcodeFamily(ContextCall))) return nullptr;
			CallData = ChildObject(ContextCall, TEXT("call"));
			return CallData.IsValid() ? CallData : ContextCall;
		}

		FString ExactOwnerPath(const TSharedPtr<FJsonObject>& Node)
		{
			FString Path = StringFieldAny(Node, { TEXT("owner"), TEXT("ownerPath"), TEXT("classPath"), TEXT("propertyOwnerPath") });
			if (!Path.IsEmpty()) return Path;
			const TSharedPtr<FJsonObject> Owner = ChildObjectAny(Node, { TEXT("owner_reference"), TEXT("resolved_owner"), TEXT("class_reference"), TEXT("property_reference") });
			Path = StringFieldAny(Owner, { TEXT("object_path"), TEXT("path"), TEXT("classPath"), TEXT("ownerPath") });
			if (!Path.IsEmpty()) return Path;
			const TSharedPtr<FJsonObject> Field = ChildObjectAny(Node, { TEXT("field"), TEXT("serialized_property") });
			const TSharedPtr<FJsonObject> FieldOwner = ChildObject(Field, TEXT("resolved_owner"));
			Path = StringFieldAny(FieldOwner, { TEXT("object_path"), TEXT("path"), TEXT("classPath"), TEXT("ownerPath") });
			if (!Path.IsEmpty()) return Path;

			TSharedPtr<FJsonObject> CallData = SourceCallMetadata(Node);
			const bool bHasCallMetadata = ChildObject(Node, TEXT("call")).IsValid();
			if (bHasCallMetadata && StringFieldAny(CallData, { TEXT("owner_resolution") }) == TEXT("context_expression"))
			{
				const TSharedPtr<FJsonObject> SourceFields = ChildObject(Node, TEXT("source_fields"));
				TSharedPtr<FJsonObject> ContextCall = ChildObjectAny(Node, { TEXT("ContextExpression") });
				if (!ContextCall.IsValid()) ContextCall = ChildObject(SourceFields, TEXT("ContextExpression"));
				if (ContextCall.IsValid() && IsCallOpcodeToken(GetOpcodeFamily(ContextCall)))
				{
					TSharedPtr<FJsonObject> NestedCall = ChildObject(ContextCall, TEXT("call"));
					if (!NestedCall.IsValid()) NestedCall = ContextCall;
					const FString NestedOwnerResolution = StringFieldAny(NestedCall, { TEXT("owner_resolution") });
					if (NestedOwnerResolution != TEXT("current_blueprint") &&
						!StringFieldAny(NestedCall, { TEXT("owner"), TEXT("ownerPath"), TEXT("classPath") }).IsEmpty())
					{
						CallData = NestedCall;
					}
				}
			}
			if (!CallData.IsValid()) CallData = Node;
			Path = StringFieldAny(CallData, { TEXT("owner"), TEXT("ownerPath"), TEXT("classPath") });
			if (!Path.IsEmpty()) return Path;
			const TSharedPtr<FJsonObject> Target = ChildObject(CallData, TEXT("target_reference"));
			Path = StringFieldAny(Target, { TEXT("object_path"), TEXT("path") });
			if (Path.IsEmpty())
			{
				const TSharedPtr<FJsonObject> References = ChildObject(CallData, TEXT("references"));
				const TSharedPtr<FJsonObject> StackNode = ChildObject(References, TEXT("StackNode"));
				Path = StringFieldAny(StackNode, { TEXT("object_path"), TEXT("path") });
			}
			if (Path.IsEmpty() && !bHasCallMetadata && !IsCallOpcodeToken(GetOpcodeFamily(Node)))
			{
				const TSharedPtr<FJsonObject> References = ChildObject(Node, TEXT("references"));
				for (const FString& Key : { TEXT("Variable"), TEXT("RValuePointer"), TEXT("StructMemberExpression") })
				{
					const TSharedPtr<FJsonObject> Pointer = ChildObject(References, Key);
					const TSharedPtr<FJsonObject> ResolvedOwner = ChildObject(Pointer, TEXT("resolved_owner"));
					Path = StringFieldAny(ResolvedOwner, { TEXT("object_path"), TEXT("path") });
					if (!Path.IsEmpty()) return Path;
				}
			}
			if (Path.IsEmpty())
			{
				const TSharedPtr<FJsonObject> FunctionReference = ChildObjectAny(Node, { TEXT("function_reference"), TEXT("functionReference") });
				Path = StringFieldAny(FunctionReference, { TEXT("object_path"), TEXT("path") });
			}
			if (Path.IsEmpty()) return FString();

			int32 Separator = INDEX_NONE;
			if (Path.FindLastChar(TEXT('.'), Separator)) return Path.Left(Separator);
			return FString();
		}

		FString ExactResolvedOwnerObjectPath(const TSharedPtr<FJsonObject>& Node)
		{
			const TSharedPtr<FJsonObject> Field = ChildObjectAny(Node, { TEXT("field"), TEXT("serialized_property") });
			const TSharedPtr<FJsonObject> ResolvedOwner = ChildObject(Field, TEXT("resolved_owner"));
			return StringFieldAny(ResolvedOwner, { TEXT("object_path"), TEXT("path") });
		}

		bool ReadEncodedPropertyPointer(const TSharedPtr<FJsonObject>& Pointer,
			TArray<FString>& OutPath, int32& OutResolvedOwner)
		{
			OutPath.Reset();
			OutResolvedOwner = INDEX_NONE;
			if (!Pointer.IsValid() || GetOperation(Pointer) != TEXT("property_pointer")) return false;
			const TSharedPtr<FJsonObject> NewPointer = ChildObject(ChildObject(Pointer, TEXT("source_fields")), TEXT("New"));
			const TSharedPtr<FJsonObject> NewFields = ChildObject(NewPointer, TEXT("source_fields"));
			const TArray<TSharedPtr<FJsonValue>>* EncodedPath = nullptr;
			if (!NewFields.IsValid() || !TryArray(NewFields, TEXT("Path"), EncodedPath) || EncodedPath == nullptr ||
				!TryNumber(NewFields, TEXT("ResolvedOwner"), OutResolvedOwner)) return false;
			for (const TSharedPtr<FJsonValue>& Item : *EncodedPath)
			{
				FString Part;
				if (!TryStringValue(Item, Part)) return false;
				OutPath.Add(Part);
			}
			return true;
		}

		bool IsExactExpressionReference(const TSharedPtr<FJsonObject>& Json, const FString& ExpectedPath)
		{
			return StringFieldAny(Json, { TEXT("expressionRef") }) == ExpectedPath;
		}

		bool ReadSinglePathPart(const TSharedPtr<FJsonObject>& Json, const FString& Key, FString& OutPart)
		{
			const TArray<TSharedPtr<FJsonValue>> Parts = ArrayFieldAny(Json, { Key });
			return Parts.Num() == 1 && TryStringValue(Parts[0], OutPart) && !OutPart.IsEmpty();
		}

		bool IsExactNullReferenceFieldPath(const TSharedPtr<FJsonObject>& Pointer)
		{
			if (!Pointer.IsValid()) return false;
			if (GetOperation(Pointer) == TEXT("property_pointer"))
			{
				TArray<FString> Path;
				int32 ResolvedOwner = INDEX_NONE;
				const TSharedPtr<FJsonObject> Resolved = ChildObject(Pointer, TEXT("resolved"));
				const TSharedPtr<FJsonObject> ResolvedOwnerRecord = ChildObject(Resolved, TEXT("resolved_owner"));
				return ReadEncodedPropertyPointer(Pointer, Path, ResolvedOwner) && Path.Num() == 0 && ResolvedOwner == 0 &&
					StringFieldAny(Resolved, { TEXT("status") }) == TEXT("resolved") &&
					StringFieldAny(ResolvedOwnerRecord, { TEXT("status") }) == TEXT("null_reference");
			}
			const TSharedPtr<FJsonObject> ResolvedOwnerRecord = ChildObject(Pointer, TEXT("resolved_owner"));
			int32 ResolvedOwner = INDEX_NONE;
			return StringFieldAny(Pointer, { TEXT("kind") }) == TEXT("property_pointer") &&
				StringFieldAny(Pointer, { TEXT("status") }) == TEXT("resolved") &&
				ArrayFieldAny(Pointer, { TEXT("path_parts") }).Num() == 0 &&
				TryNumber(Pointer, TEXT("resolved_owner_index"), ResolvedOwner) && ResolvedOwner == 0 &&
				StringFieldAny(ResolvedOwnerRecord, { TEXT("status") }) == TEXT("null_reference");
		}

		bool IsExactNullContextLowering(const TSharedPtr<FJsonObject>& ContextExpression,
			const FString& FunctionName, const TSharedPtr<FJsonObject>& FunctionDescriptor)
		{
			if (!ContextExpression.IsValid() || FunctionName != TEXT("ExecuteUbergraph_npc_arirFollower") ||
				GetOpcodeFamily(ContextExpression) != TEXT("EX_Context") || GetOperation(ContextExpression) != TEXT("context") ||
				StringFieldAny(ContextExpression, { TEXT("source_path") }) !=
					TEXT("ExecuteUbergraph_npc_arirFollower.ScriptBytecode[246].Expression")) return false;

			const TSharedPtr<FJsonObject> SourceFields = ChildObject(ContextExpression, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> Receiver = ChildObject(SourceFields, TEXT("ObjectExpression"));
			const TSharedPtr<FJsonObject> ReceiverFields = ChildObject(Receiver, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> ReceiverReferences = ChildObject(Receiver, TEXT("references"));
			const TSharedPtr<FJsonObject> ReceiverPointer = ChildObject(ReceiverFields, TEXT("Variable"));
			const TSharedPtr<FJsonObject> ReceiverReference = ChildObject(ReceiverReferences, TEXT("Variable"));
			const TSharedPtr<FJsonObject> ReceiverField = ChildObject(Receiver, TEXT("field"));
			const TSharedPtr<FJsonObject> ReceiverFieldOwner = ChildObject(ReceiverField, TEXT("resolved_owner"));
			const TSharedPtr<FJsonObject> NestedCall = ChildObject(SourceFields, TEXT("ContextExpression"));
			const TSharedPtr<FJsonObject> CallMetadata = ChildObject(NestedCall, TEXT("call"));
			const TSharedPtr<FJsonObject> TargetReference = ChildObject(CallMetadata, TEXT("target_reference"));
			const TSharedPtr<FJsonObject> FunctionReference = ChildObject(CallMetadata, TEXT("function_reference"));
			const TSharedPtr<FJsonObject> ContextMetadata = ChildObject(ContextExpression, TEXT("context"));
			const TSharedPtr<FJsonObject> NullResultProperty = ChildObject(ContextMetadata, TEXT("nullContextResultProperty"));
			const TSharedPtr<FJsonObject> NullResultOwner = ChildObject(NullResultProperty, TEXT("resolved_owner"));
			const TSharedPtr<FJsonObject> RValuePointer = ChildObject(SourceFields, TEXT("RValuePointer"));
			const TSharedPtr<FJsonObject> RValueResolved = ChildObject(RValuePointer, TEXT("resolved"));
			const TSharedPtr<FJsonObject> RValueOwner = ChildObject(RValueResolved, TEXT("resolved_owner"));
			FString RValueLocal;
			FString MetadataResultLocal;
			FString TargetPath;
			FString FunctionPath;
			int32 ContextOffset = INDEX_NONE;
			int32 ContextPropertyType = INDEX_NONE;
			int32 NullResultOwnerIndex = INDEX_NONE;
			int32 RValueOwnerIndex = INDEX_NONE;
			const bool bExactSourceShape =
				GetOpcodeFamily(Receiver) == TEXT("EX_InstanceVariable") && GetOperation(Receiver) == TEXT("member") &&
				GetNodeLabel(Receiver).IsEmpty() && GetOperation(ChildObject(Receiver, TEXT("base"))) == TEXT("self") &&
				ReceiverFields.IsValid() && ReceiverFields->Values.Num() == 1 &&
				IsExactNullReferenceFieldPath(ReceiverPointer) && IsExactNullReferenceFieldPath(ReceiverReference) &&
				StringFieldAny(ReceiverField, { TEXT("status") }) == TEXT("resolved") &&
				ArrayFieldAny(ReceiverField, { TEXT("path_parts") }).Num() == 0 &&
				TryNumber(ReceiverField, TEXT("resolved_owner_index"), RValueOwnerIndex) && RValueOwnerIndex == 0 &&
				StringFieldAny(ReceiverFieldOwner, { TEXT("status") }) == TEXT("null_reference") &&
				GetOpcodeFamily(NestedCall) == TEXT("EX_FinalFunction") &&
				StringFieldAny(CallMetadata, { TEXT("owner") }) == TEXT("/Script/Engine.SceneComponent") &&
				StringFieldAny(CallMetadata, { TEXT("owner_resolution") }) == TEXT("function_reference") &&
				StringFieldAny(CallMetadata, { TEXT("name") }) == TEXT("GetForwardVector") &&
				TryString(TargetReference, TEXT("object_path"), TargetPath) &&
				TargetPath == TEXT("/Script/Engine.SceneComponent.GetForwardVector") &&
				TryString(FunctionReference, TEXT("object_path"), FunctionPath) && FunctionPath == TargetPath &&
				IsExactExpressionReference(ChildObject(ContextMetadata, TEXT("objectExpression")), TEXT("/source_fields/ObjectExpression")) &&
				IsExactExpressionReference(ChildObject(ContextMetadata, TEXT("contextExpression")), TEXT("/source_fields/ContextExpression")) &&
				TryNumber(ContextMetadata, TEXT("offset"), ContextOffset) && ContextOffset == 10 &&
				TryNumber(ContextMetadata, TEXT("propertyType"), ContextPropertyType) && ContextPropertyType == 0 &&
				StringFieldAny(NullResultProperty, { TEXT("status") }) == TEXT("resolved") &&
				ReadSinglePathPart(NullResultProperty, TEXT("path_parts"), MetadataResultLocal) &&
				MetadataResultLocal == TEXT("CallFunc_GetForwardVector_ReturnValue") &&
				TryNumber(NullResultProperty, TEXT("resolved_owner_index"), NullResultOwnerIndex) && NullResultOwnerIndex == 1 &&
				StringFieldAny(NullResultOwner, { TEXT("object_path") }) == TEXT("npc_arirFollower_C.ExecuteUbergraph_npc_arirFollower") &&
				StringFieldAny(ContextMetadata, { TEXT("nullContextResultPropertySemantics") }) ==
					TEXT("optional property cleared when context is null");
			TArray<FString> RValuePath;
			if (!bExactSourceShape || !ReadEncodedPropertyPointer(RValuePointer, RValuePath, RValueOwnerIndex) ||
				RValuePath.Num() != 1 || RValuePath[0] != MetadataResultLocal || RValueOwnerIndex != 1 ||
				StringFieldAny(RValueResolved, { TEXT("status") }) != TEXT("resolved") ||
				!ReadSinglePathPart(RValueResolved, TEXT("path_parts"), RValueLocal) || RValueLocal != MetadataResultLocal ||
				StringFieldAny(RValueOwner, { TEXT("object_path") }) != TEXT("npc_arirFollower_C.ExecuteUbergraph_npc_arirFollower")) return false;

			const TArray<TSharedPtr<FJsonValue>> Lowerings = ArrayFieldAny(FunctionDescriptor, { TEXT("sourceLowerings") });
			bool bHasExactLowering = false;
			for (const TSharedPtr<FJsonValue>& Value : Lowerings)
			{
				TSharedPtr<FJsonObject> Lowering;
				if (!TryObjectValue(Value, Lowering) ||
					StringFieldAny(Lowering, { TEXT("kind") }) != TEXT("ue427_typed_null_context_call") ||
					StringFieldAny(Lowering, { TEXT("sourcePath") }) != TEXT("ExecuteUbergraph_npc_arirFollower.ScriptBytecode[246].Expression") ||
					StringFieldAny(Lowering, { TEXT("receiverOpcode") }) != TEXT("EX_InstanceVariable") ||
					StringFieldAny(Lowering, { TEXT("callObjectPath") }) != TargetPath ||
					StringFieldAny(Lowering, { TEXT("resultLocal") }) != MetadataResultLocal ||
					StringFieldAny(Lowering, { TEXT("resultType") }) != TEXT("/Script/CoreUObject.Vector")) continue;
				int32 LoweringOffset = INDEX_NONE;
				int32 LoweringPropertyType = INDEX_NONE;
				if (!TryNumber(Lowering, TEXT("contextOffset"), LoweringOffset) || LoweringOffset != ContextOffset ||
					!TryNumber(Lowering, TEXT("contextPropertyType"), LoweringPropertyType) || LoweringPropertyType != ContextPropertyType) continue;
				const TSharedPtr<FJsonObject> LoweringFieldPath = ChildObject(Lowering, TEXT("receiverFieldPath"));
				const TSharedPtr<FJsonObject> LoweringFieldOwner = ChildObject(LoweringFieldPath, TEXT("resolved_owner"));
				int32 LoweringOwnerIndex = INDEX_NONE;
				if (ArrayFieldAny(LoweringFieldPath, { TEXT("path_parts") }).Num() == 0 &&
					TryNumber(LoweringFieldPath, TEXT("resolved_owner_index"), LoweringOwnerIndex) && LoweringOwnerIndex == 0 &&
					StringFieldAny(LoweringFieldOwner, { TEXT("status") }) == TEXT("null_reference"))
				{
					bHasExactLowering = true;
					break;
				}
			}
			if (!bHasExactLowering) return false;

			const TArray<TSharedPtr<FJsonValue>> Limitations = ArrayFieldAny(FunctionDescriptor, { TEXT("loweringLimitations") });
			for (const TSharedPtr<FJsonValue>& Value : Limitations)
			{
				TSharedPtr<FJsonObject> Limitation;
				if (!TryObjectValue(Value, Limitation) ||
					StringFieldAny(Limitation, { TEXT("kind") }) != TEXT("diagnostic_fidelity_difference") ||
					StringFieldAny(Limitation, { TEXT("sourcePath") }) != TEXT("ExecuteUbergraph_npc_arirFollower.ScriptBytecode[246].Expression")) continue;
				const FString Detail = StringFieldAny(Limitation, { TEXT("detail") });
				if (Detail.Contains(TEXT("does not reproduce the original missing-property exception"), ESearchCase::CaseSensitive) &&
					Detail.Contains(TEXT("preserves EX_Context result clear and execution"), ESearchCase::CaseSensitive)) return true;
			}
			return false;
		}

		bool ValidateExactNullContextCallForEmission(const TSharedPtr<FJsonObject>& ContextExpression,
			FEmitContext& Context, UFunction* Function, FString& Error)
		{
			Error.Reset();
			if (!IsExactNullContextLowering(ContextExpression, Context.FunctionName, Context.FunctionDescriptor))
			{
				Error = TEXT("The source AST and explicit lowering metadata do not prove the exact null-context receiver contract.");
				return false;
			}
			const TSharedPtr<FJsonObject> SourceReceiver = ChildObject(
				ChildObject(ContextExpression, TEXT("source_fields")), TEXT("ObjectExpression"));
			const TSharedPtr<FJsonObject> CallReceiver = CallContextExpression(ContextExpression);
			TSharedPtr<FJsonObject> ResolvedSourceReceiver;
			TSharedPtr<FJsonObject> ResolvedCallReceiver;
			if (!SourceReceiver.IsValid() || !CallReceiver.IsValid() ||
				!ResolveExpressionReference(SourceReceiver, Context, ResolvedSourceReceiver, Error) ||
				!ResolveExpressionReference(CallReceiver, Context, ResolvedCallReceiver, Error) ||
				!ResolvedSourceReceiver.IsValid() || ResolvedSourceReceiver.Get() != ResolvedCallReceiver.Get())
			{
				if (Error.IsEmpty()) Error = TEXT("The proven empty FFieldPath receiver is not the exact receiver consumed by the nested call metadata.");
				return false;
			}
			if (Function == nullptr || Function->GetOuterUClass() == nullptr ||
				Function->GetOuterUClass()->GetPathName() != TEXT("/Script/Engine.SceneComponent") ||
				Function->GetName() != TEXT("GetForwardVector") || Function->HasAnyFunctionFlags(FUNC_Static))
			{
				Error = TEXT("The proven invalid context did not resolve to the exact non-static SceneComponent.GetForwardVector function.");
				return false;
			}
			const FStructProperty* ReturnProperty = CastField<FStructProperty>(Function->GetReturnProperty());
			if (ReturnProperty == nullptr || ReturnProperty->Struct != TBaseStructure<FVector>::Get())
			{
				Error = TEXT("The exact null-context call no longer returns the source-proven FVector type.");
				return false;
			}
			for (TFieldIterator<FProperty> It(Function); It; ++It)
			{
				if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm))
				{
					Error = TEXT("The exact null-context call unexpectedly gained a non-return parameter; this lowering only preserves the known no-argument call.");
					return false;
				}
			}

			FStatementEmission* ActiveStatement = Context.ActiveStatement;
			const TSharedPtr<FJsonObject> StatementAst = ActiveStatement != nullptr ? ActiveStatement->Ast : nullptr;
			const TSharedPtr<FJsonObject> StatementFields = ChildObject(StatementAst, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> Target = ChildObject(StatementFields, TEXT("Variable"));
			const TSharedPtr<FJsonObject> TargetFields = ChildObject(Target, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> TargetPointer = ChildObject(TargetFields, TEXT("Variable"));
			const TSharedPtr<FJsonObject> TargetField = ChildObject(Target, TEXT("field"));
			const TSharedPtr<FJsonObject> TargetOwner = ChildObject(TargetField, TEXT("resolved_owner"));
			TArray<FString> TargetPath;
			int32 TargetOwnerIndex = INDEX_NONE;
			const FString ExpectedResultLocal = TEXT("CallFunc_GetForwardVector_ReturnValue");
			if (GetOpcodeFamily(StatementAst) != TEXT("EX_Let") ||
				ChildObject(StatementFields, TEXT("Expression")).Get() != ContextExpression.Get() ||
				GetOpcodeFamily(Target) != TEXT("EX_LocalVariable") || GetNodeLabel(Target) != ExpectedResultLocal ||
				!ReadEncodedPropertyPointer(TargetPointer, TargetPath, TargetOwnerIndex) ||
				TargetPath.Num() != 1 || TargetPath[0] != ExpectedResultLocal || TargetOwnerIndex != 1 ||
				StringFieldAny(TargetField, { TEXT("status") }) != TEXT("resolved") ||
				StringFieldAny(TargetOwner, { TEXT("object_path") }) != TEXT("npc_arirFollower_C.ExecuteUbergraph_npc_arirFollower"))
			{
				Error = TEXT("The exact null-context expression is not the value of the source EX_Let writing its proven local result target.");
				return false;
			}

			const FEdGraphPinType* LocalType = Context.TemporaryLocalTypes != nullptr
				? Context.TemporaryLocalTypes->Find(FName(*ExpectedResultLocal)) : nullptr;
			if (LocalType == nullptr || LocalType->PinCategory != UEdGraphSchema_K2::PC_Struct ||
				LocalType->PinSubCategoryObject.Get() != TBaseStructure<FVector>::Get() ||
				LocalType->ContainerType != EPinContainerType::None || LocalType->bIsReference)
			{
				Error = TEXT("The exact null-context result local is not reflected as a non-reference scalar FVector in the current graph.");
				return false;
			}
			return true;
		}

		bool IsStrictNullPropertyWrite(const TSharedPtr<FJsonObject>& Ast,
			const TSharedPtr<FJsonObject>& FunctionDescriptor, FString& Error)
		{
			Error.Reset();
			if (!Ast.IsValid() || GetOpcodeFamily(Ast) != TEXT("EX_LetBool"))
			{
				Error = TEXT("The null-property-write contract only applies to a source EX_LetBool statement.");
				return false;
			}
			const TSharedPtr<FJsonObject> Proof = ChildObject(Ast, TEXT("null_property_write"));
			const TSharedPtr<FJsonObject> SourceFields = ChildObject(Ast, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> Target = ChildObject(SourceFields, TEXT("VariableExpression"));
			const TSharedPtr<FJsonObject> TargetFields = ChildObject(Target, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> ContextVariable = ChildObject(TargetFields, TEXT("ContextExpression"));
			const TSharedPtr<FJsonObject> ContextVariableFields = ChildObject(ContextVariable, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> ContextVariablePointer = ChildObject(ContextVariableFields, TEXT("Variable"));
			const TSharedPtr<FJsonObject> ContextResultPointer = ChildObject(TargetFields, TEXT("RValuePointer"));
			const TSharedPtr<FJsonObject> Receiver = ChildObject(TargetFields, TEXT("ObjectExpression"));
			const TSharedPtr<FJsonObject> ReceiverFields = ChildObject(Receiver, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> ReceiverPointer = ChildObject(ReceiverFields, TEXT("Variable"));
			const TSharedPtr<FJsonObject> Value = ChildObject(SourceFields, TEXT("AssignmentExpression"));
			const TSharedPtr<FJsonObject> ValueFields = ChildObject(Value, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> TargetReference = ChildObject(Ast, TEXT("target"));
			const TSharedPtr<FJsonObject> ValueReference = ChildObject(Ast, TEXT("value"));
			const TSharedPtr<FJsonObject> ProofReceiver = ChildObject(Proof, TEXT("receiver"));
			if (!Proof.IsValid() || StringFieldAny(Proof, { TEXT("contract") }) != TEXT("ue427.execLetBool.nullFieldWrite.v1") ||
				StringFieldAny(Proof, { TEXT("target_opcode") }) != TEXT("EX_Context") ||
				StringFieldAny(Proof, { TEXT("field_opcode") }) != TEXT("EX_InstanceVariable") ||
				StringFieldAny(Proof, { TEXT("value_opcode") }) != TEXT("EX_True") ||
				!IsExactExpressionReference(TargetReference, TEXT("/source_fields/VariableExpression")) ||
				!IsExactExpressionReference(ValueReference, TEXT("/source_fields/AssignmentExpression")) ||
				GetOpcodeFamily(Target) != TEXT("EX_Context") || GetOperation(Target) != TEXT("context") ||
				GetOpcodeFamily(ContextVariable) != TEXT("EX_InstanceVariable") || GetOperation(ContextVariable) != TEXT("member") ||
				!GetNodeLabel(ContextVariable).IsEmpty() ||
				GetOpcodeFamily(Receiver) != TEXT("EX_LocalVariable") || GetOperation(Receiver) != TEXT("local") ||
				GetOpcodeFamily(Value) != TEXT("EX_True") || GetOperation(Value) != TEXT("true"))
			{
				Error = TEXT("The EX_LetBool null-property-write marker does not match its exact source AST form.");
				return false;
			}
			const TArray<TSharedPtr<FJsonValue>>* ProofFieldPath = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* ProofRValuePath = nullptr;
			int32 ProofFieldOwner = INDEX_NONE;
			int32 ProofRValueOwner = INDEX_NONE;
			int32 ProofPropertyType = INDEX_NONE;
			int32 ContextPropertyType = INDEX_NONE;
			int32 ProofContextOffset = INDEX_NONE;
			int32 ContextOffset = INDEX_NONE;
			TArray<FString> ContextPath;
			TArray<FString> ContextResultPath;
			TArray<FString> ReceiverPath;
			int32 ContextOwner = INDEX_NONE;
			int32 ContextResultOwner = INDEX_NONE;
			int32 ReceiverOwner = INDEX_NONE;
			if (!SourceFields.IsValid() || !TargetFields.IsValid() || !ContextVariableFields.IsValid() ||
				!ReceiverFields.IsValid() || !ValueFields.IsValid() ||
				SourceFields->Values.Num() != 2 || TargetFields->Values.Num() != 5 ||
				ContextVariableFields->Values.Num() != 1 || ReceiverFields->Values.Num() != 1 ||
				ValueFields->Values.Num() != 0 ||
				!TryArray(Proof, TEXT("field_path"), ProofFieldPath) || ProofFieldPath == nullptr || ProofFieldPath->Num() != 0 ||
				!TryArray(Proof, TEXT("rvalue_path"), ProofRValuePath) || ProofRValuePath == nullptr || ProofRValuePath->Num() != 0 ||
				!TryNumber(Proof, TEXT("field_resolved_owner"), ProofFieldOwner) || ProofFieldOwner != 0 ||
				!TryNumber(Proof, TEXT("rvalue_resolved_owner"), ProofRValueOwner) || ProofRValueOwner != 0 ||
				!TryNumber(Proof, TEXT("context_property_type"), ProofPropertyType) || ProofPropertyType != 0 ||
				!TryNumber(TargetFields, TEXT("PropertyType"), ContextPropertyType) || ContextPropertyType != ProofPropertyType ||
				!TryNumber(Proof, TEXT("context_offset"), ProofContextOffset) || ProofContextOffset < 0 ||
				!TryNumber(TargetFields, TEXT("Offset"), ContextOffset) || ContextOffset != ProofContextOffset ||
				!ReadEncodedPropertyPointer(ContextVariablePointer, ContextPath, ContextOwner) ||
				ContextPath.Num() != 0 || ContextOwner != 0 ||
				!ReadEncodedPropertyPointer(ContextResultPointer, ContextResultPath, ContextResultOwner) ||
				ContextResultPath.Num() != 0 || ContextResultOwner != 0 ||
				!ReadEncodedPropertyPointer(ReceiverPointer, ReceiverPath, ReceiverOwner))
			{
				Error = TEXT("The EX_LetBool null-property-write source pointers are not exact empty FieldPath/null-owner records.");
				return false;
			}
			const FString ReceiverName = GetNodeLabel(Receiver);
			FString SourceExportPath;
			int32 SourceExportIndex = INDEX_NONE;
			const TSharedPtr<FJsonObject> SourceExport = ChildObject(FunctionDescriptor, TEXT("sourceExport"));
			if (ReceiverName.IsEmpty() || ReceiverPath.Num() != 1 || ReceiverPath[0] != ReceiverName ||
				!TryNumber(SourceExport, TEXT("index"), SourceExportIndex) || ReceiverOwner != SourceExportIndex ||
				!TryString(SourceExport, TEXT("objectPath"), SourceExportPath) ||
				StringFieldAny(ProofReceiver, { TEXT("kind") }) != TEXT("local_read") ||
				StringFieldAny(ProofReceiver, { TEXT("name") }) != ReceiverName ||
				StringFieldAny(ProofReceiver, { TEXT("class_path") }) != TEXT("/Script/Engine.Texture2D") ||
				ExactResolvedOwnerObjectPath(Receiver) != SourceExportPath)
			{
				Error = TEXT("The EX_LetBool null-property-write receiver is not an exact local in the current Texture2D function.");
				return false;
			}
			int32 MatchingLocalCount = 0;
			for (const FString& FieldListName : { TEXT("locals"), TEXT("params"), TEXT("returnFields") })
			{
				for (const TSharedPtr<FJsonValue>& FieldValue : ArrayFieldAny(FunctionDescriptor, { FieldListName }))
				{
					TSharedPtr<FJsonObject> Field;
					TSharedPtr<FJsonObject> Type;
					FString FieldName;
					if (TryObjectValue(FieldValue, Field) && TryString(Field, TEXT("name"), FieldName) &&
						FieldName == ReceiverName && TryObject(Field, TEXT("type"), Type) &&
						StringFieldAny(Type, { TEXT("classPath") }) == TEXT("/Script/Engine.Texture2D"))
					{
						++MatchingLocalCount;
					}
				}
			}
			if (MatchingLocalCount != 1)
			{
				Error = TEXT("The EX_LetBool null-property-write receiver has no unique source declaration of type /Script/Engine.Texture2D.");
				return false;
			}
			return true;
		}

		bool IsCallOpcodeToken(const FString& Opcode)
		{
			return Opcode == TEXT("EX_FinalFunction") || Opcode == TEXT("EX_LocalFinalFunction") ||
				Opcode == TEXT("EX_VirtualFunction") || Opcode == TEXT("EX_LocalVirtualFunction") ||
				Opcode == TEXT("EX_CallMath") || Opcode == TEXT("EX_CallMulticastDelegate");
		}

		bool IsCallOperation(const FString& Op)
		{
			return Op == TEXT("call") || Op == TEXT("final_function") || Op == TEXT("local_final_function") ||
				Op == TEXT("virtual_function") || Op == TEXT("local_virtual_function") || Op == TEXT("call_math") ||
				Op == TEXT("EX_Context") || Op == TEXT("EX_FinalFunction") || Op == TEXT("EX_LocalFinalFunction") ||
				Op == TEXT("EX_VirtualFunction") || Op == TEXT("EX_LocalVirtualFunction") || Op == TEXT("EX_CallMath");
		}

		bool IsAssignmentOperation(const FString& Op)
		{
			return Op == TEXT("assign") || Op == TEXT("assign_bool") || Op == TEXT("assign_object") || Op == TEXT("assign_delegate") || Op == TEXT("assign_persistent_frame") ||
				Op == TEXT("assignment") || Op == TEXT("let") || Op == TEXT("EX_Let") || Op == TEXT("EX_LetBool") ||
				Op == TEXT("EX_LetObj") || Op == TEXT("EX_LetDelegate") || Op == TEXT("EX_LetValueOnPersistentFrame") ||
				Op == TEXT("set_array") || Op == TEXT("EX_SetArray") || Op == TEXT("set_map") || Op == TEXT("EX_SetMap");
		}

		bool IsJumpOperation(const FString& Op)
		{
			return Op == TEXT("jump") || Op == TEXT("unconditional_jump") || Op == TEXT("EX_Jump");
		}

		bool IsConditionalJumpOperation(const FString& Op)
		{
			return Op == TEXT("jump_if_not") || Op == TEXT("branch") || Op == TEXT("conditional_jump") ||
				Op == TEXT("EX_JumpIfNot") || Op == TEXT("EX_JumpIf");
		}

		bool IsComputedJumpOperation(const FString& Op)
		{
			return Op == TEXT("computed_jump") || Op == TEXT("EX_ComputedJump");
		}

		bool IsStatementIdentityMatch(const TSharedPtr<FJsonObject>& Statement, const FEventEntryDispatchIdentity& Identity)
		{
			if (!Statement.IsValid() || Identity.SourceId.IsEmpty() || Identity.SourceOffset < 0 || Identity.BytecodeIndex < 0)
			{
				return false;
			}
			FString SourceId;
			int32 SourceOffset = INDEX_NONE;
			int32 BytecodeIndex = INDEX_NONE;
			if (!TryString(Statement, TEXT("sourceId"), SourceId) && !TryString(Statement, TEXT("source_id"), SourceId)) return false;
			if (!TryNumber(Statement, TEXT("sourceOffset"), SourceOffset)) return false;
			if (!TryNumber(Statement, TEXT("bytecodeIndex"), BytecodeIndex) && !TryNumber(Statement, TEXT("index"), BytecodeIndex)) return false;
			return SourceId == Identity.SourceId && SourceOffset == Identity.SourceOffset && BytecodeIndex == Identity.BytecodeIndex;
		}

		bool AreEntryDispatchIdentitiesEqual(const FEventEntryDispatchIdentity& A, const FEventEntryDispatchIdentity& B)
		{
			return A.SourceId == B.SourceId && A.SourceOffset == B.SourceOffset && A.BytecodeIndex == B.BytecodeIndex;
		}

		bool FindUniqueEventEntryDispatch(const TSharedPtr<FJsonObject>& FunctionDescriptor,
			FEventEntryDispatchIdentity& OutIdentity, bool& bOutHasDispatch, FString& Error)
		{
			OutIdentity = FEventEntryDispatchIdentity();
			bOutHasDispatch = false;
			Error.Reset();
			if (!FunctionDescriptor.IsValid() || StringFieldAny(FunctionDescriptor, { TEXT("functionKind") }) != TEXT("ubergraph"))
			{
				Error = TEXT("An event-entry computed dispatch identity can only be derived from an exact ubergraph descriptor.");
				return false;
			}

			const TArray<TSharedPtr<FJsonValue>> Statements = ArrayFieldAny(
				ChildObject(FunctionDescriptor, TEXT("bytecode")), { TEXT("statements") });
			int32 DispatchCount = 0;
			for (const TSharedPtr<FJsonValue>& Value : Statements)
			{
				TSharedPtr<FJsonObject> Statement;
				if (!TryObjectValue(Value, Statement)) continue;
				TSharedPtr<FJsonObject> Ast = ChildObject(Statement, TEXT("ast"));
				if (!Ast.IsValid()) Ast = Statement;
				if (!IsComputedJumpOperation(GetOperation(Ast))) continue;
				++DispatchCount;
				if (DispatchCount > 1)
				{
					Error = TEXT("The source ubergraph has multiple root computed jumps; event-route replacement requires one unique dispatch statement.");
					return false;
				}

				FEventEntryDispatchIdentity Candidate;
				Candidate.SourceId = StringFieldAny(Statement, { TEXT("sourceId"), TEXT("source_id") });
				if (!TryNumber(Statement, TEXT("sourceOffset"), Candidate.SourceOffset) ||
					(!TryNumber(Statement, TEXT("bytecodeIndex"), Candidate.BytecodeIndex) && !TryNumber(Statement, TEXT("index"), Candidate.BytecodeIndex)) ||
					Candidate.SourceId.IsEmpty() || Candidate.SourceOffset < 0 || Candidate.BytecodeIndex < 0)
				{
					Error = TEXT("The source ubergraph computed jump lacks exact sourceId, sourceOffset, or bytecodeIndex identity.");
					return false;
				}
				OutIdentity = MoveTemp(Candidate);
			}

			bOutHasDispatch = DispatchCount == 1;
			return true;
		}

		bool FindOrderedEntryDispatchIndex(const TArray<TSharedPtr<FJsonObject>>& OrderedStatements,
			const FEventEntryDispatchIdentity& Identity, int32& OutStatementIndex, FString& Error)
		{
			OutStatementIndex = INDEX_NONE;
			int32 MatchCount = 0;
			for (int32 Index = 0; Index < OrderedStatements.Num(); ++Index)
			{
				const TSharedPtr<FJsonObject>& Statement = OrderedStatements[Index];
				TSharedPtr<FJsonObject> Ast = ChildObject(Statement, TEXT("ast"));
				if (!Ast.IsValid()) Ast = Statement;
				if (IsComputedJumpOperation(GetOperation(Ast)) && IsStatementIdentityMatch(Statement, Identity))
				{
					OutStatementIndex = Index;
					++MatchCount;
				}
			}
			if (MatchCount != 1)
			{
				Error = FString::Printf(TEXT("The exact event-entry computed dispatch identity matched %d ordered ubergraph statements; one is required."), MatchCount);
				OutStatementIndex = INDEX_NONE;
				return false;
			}
			return true;
		}

		bool IsReturnOperation(const FString& Op)
		{
			return Op == TEXT("return") || Op == TEXT("EX_Return") || Op == TEXT("EX_EndOfScript");
		}

		bool IsPureExpressionOperation(const FString& Op)
		{
			return Op == TEXT("self") || Op == TEXT("EX_Self") ||
				Op == TEXT("local") || Op == TEXT("parameter") || Op == TEXT("local_variable") || Op == TEXT("local_out_variable") || Op == TEXT("EX_LocalVariable") ||
				Op == TEXT("member") || Op == TEXT("property") || Op == TEXT("instance_variable") || Op == TEXT("EX_InstanceVariable") ||
				Op == TEXT("struct_member") || Op == TEXT("break_struct_member") || Op == TEXT("struct_member_context") ||
				Op == TEXT("context") || Op == TEXT("class_context") || IsCallOperation(Op) ||
				Op == TEXT("dynamic_cast") || Op == TEXT("EX_DynamicCast") ||
				Op == TEXT("obj_to_interface_cast") || Op == TEXT("EX_ObjToInterfaceCast") ||
				Op == TEXT("meta_cast") || Op == TEXT("EX_MetaCast") ||
				Op == TEXT("primitive_cast") || Op == TEXT("EX_PrimitiveCast") ||
				Op == TEXT("interface_context") || Op == TEXT("EX_InterfaceContext") ||
				Op == TEXT("default_variable") || Op == TEXT("EX_DefaultVariable") ||
				Op == TEXT("array") || Op == TEXT("array_literal") || Op == TEXT("array_const") || Op == TEXT("EX_ArrayConst") ||
				Op == TEXT("array_get") || Op == TEXT("array_item") || Op == TEXT("array_get_by_ref") ||
				Op == TEXT("map") || Op == TEXT("map_literal") || Op == TEXT("map_const") || Op == TEXT("EX_MapConst") ||
				Op == TEXT("make_struct") || Op == TEXT("struct_literal") || Op == TEXT("struct_const") || Op == TEXT("EX_StructConst") ||
				Op == TEXT("vector_const") || Op == TEXT("rotation_const") || Op == TEXT("transform_const") ||
				Op == TEXT("object_literal") || Op == TEXT("object_constant") || Op == TEXT("object_const") || Op == TEXT("EX_ObjectConst") ||
				Op == TEXT("enum_literal") || Op == TEXT("literal") || Op == TEXT("constant") ||
                Op == TEXT("int_const") || Op == TEXT("int64_const") || Op == TEXT("EX_Int64Const") || Op == TEXT("int_const_byte") || Op == TEXT("int_zero") || Op == TEXT("int_one") || Op == TEXT("float_const") ||
				Op == TEXT("true") || Op == TEXT("false") || Op == TEXT("string_const") || Op == TEXT("unicode_string_const") ||
				Op == TEXT("name_const") || Op == TEXT("text_const") || Op == TEXT("byte_const") ||
				Op == TEXT("switch_value") || Op == TEXT("EX_SwitchValue") ||
				Op == TEXT("nothing") || Op == TEXT("none") || Op == TEXT("EX_Nothing") ||
				Op == TEXT("no_object") || Op == TEXT("EX_NoObject") ||
				Op == TEXT("EX_IntZero") || Op == TEXT("EX_IntOne") || Op.StartsWith(TEXT("EX_IntConst")) || Op == TEXT("EX_FloatConst") ||
				Op == TEXT("EX_True") || Op == TEXT("EX_False") || Op == TEXT("EX_StringConst") || Op == TEXT("EX_UnicodeStringConst") ||
				Op == TEXT("EX_NameConst") || Op == TEXT("EX_TextConst") || Op == TEXT("EX_ByteConst");
		}

		FString ExactFunctionName(const TSharedPtr<FJsonObject>& Node)
		{
			FString Name = StringFieldAny(Node, { TEXT("name"), TEXT("functionName"), TEXT("memberName") });
			if (!Name.IsEmpty()) return Name;
			TSharedPtr<FJsonObject> CallData = ChildObject(Node, TEXT("call"));
			if (!CallData.IsValid())
			{
				const TSharedPtr<FJsonObject> ContextCall = ChildObjectAny(Node, { TEXT("ContextExpression") });
				if (ContextCall.IsValid() && IsCallOpcodeToken(GetOpcodeFamily(ContextCall)))
				{
					CallData = ChildObject(ContextCall, TEXT("call"));
					if (!CallData.IsValid()) CallData = ContextCall;
				}
			}
			if (!CallData.IsValid()) CallData = Node;
			Name = StringFieldAny(CallData, { TEXT("name"), TEXT("functionName"), TEXT("target_name"), TEXT("virtual_function_name") });
			if (!Name.IsEmpty()) return Name;
			const TSharedPtr<FJsonObject> Target = ChildObject(CallData, TEXT("target_reference"));
			Name = StringFieldAny(Target, { TEXT("object_name") });
			if (!Name.IsEmpty()) return Name;
			const TSharedPtr<FJsonObject> References = ChildObject(CallData, TEXT("references"));
			const TSharedPtr<FJsonObject> StackNode = ChildObject(References, TEXT("StackNode"));
			Name = StringFieldAny(StackNode, { TEXT("object_name") });
			if (!Name.IsEmpty()) return Name;
			FString ObjectPath = StringFieldAny(Target, { TEXT("object_path") });
			if (ObjectPath.IsEmpty()) ObjectPath = StringFieldAny(StackNode, { TEXT("object_path") });
			int32 Separator = INDEX_NONE;
			return ObjectPath.FindLastChar(TEXT('.'), Separator) ? ObjectPath.Mid(Separator + 1) : FString();
		}

		FString FormatCallEmissionFailure(const TSharedPtr<FJsonObject>& Node, const FString& Cause)
		{
			TSharedPtr<FJsonObject> CallData = ChildObject(Node, TEXT("call"));
			if (!CallData.IsValid())
			{
				const TSharedPtr<FJsonObject> ContextCall = ChildObjectAny(Node, { TEXT("ContextExpression") });
				if (ContextCall.IsValid() && IsCallOpcodeToken(GetOpcodeFamily(ContextCall)))
				{
					CallData = ChildObject(ContextCall, TEXT("call"));
					if (!CallData.IsValid()) CallData = ContextCall;
				}
			}
			if (!CallData.IsValid()) CallData = Node;

			FString SourceOpcode = GetOpcodeFamily(CallData);
			if (SourceOpcode.IsEmpty())
			{
				const TSharedPtr<FJsonObject> ContextCall = ChildObjectAny(Node, { TEXT("ContextExpression") });
				if (ContextCall.IsValid()) SourceOpcode = GetOpcodeFamily(ContextCall);
			}
			if (SourceOpcode.IsEmpty()) SourceOpcode = GetOpcodeFamily(Node);
			if (SourceOpcode.IsEmpty()) SourceOpcode = GetOperation(CallData);
			const FString OwnerPath = ExactOwnerPath(Node);
			const FString FunctionName = ExactFunctionName(Node);
			return FString::Printf(TEXT("Call emission failed (source_opcode='%s', owner='%s', function='%s'): %s"),
				SourceOpcode.IsEmpty() ? TEXT("<unknown>") : *SourceOpcode,
				OwnerPath.IsEmpty() ? TEXT("<unresolved>") : *OwnerPath,
				FunctionName.IsEmpty() ? TEXT("<unresolved>") : *FunctionName,
				Cause.IsEmpty() ? TEXT("call emitter returned no node without a diagnostic") : *Cause);
		}

		FString ExactObjectPath(const TSharedPtr<FJsonObject>& Node)
		{
			FString Path = StringFieldAny(Node, { TEXT("objectPath"), TEXT("path"), TEXT("resolvedPath"), TEXT("valuePath") });
			if (!Path.IsEmpty()) return Path;
			const TSharedPtr<FJsonObject> Reference = ChildObjectAny(Node, { TEXT("object_reference"), TEXT("resolved_object"), TEXT("objectRef") });
			Path = StringFieldAny(Reference, { TEXT("object_path"), TEXT("path"), TEXT("resolvedPath") });
			if (!Path.IsEmpty()) return Path;
			const TSharedPtr<FJsonObject> References = ChildObject(Node, TEXT("references"));
			for (const FString& Key : { TEXT("Value"), TEXT("ClassPtr"), TEXT("StackNode") })
			{
				const TSharedPtr<FJsonObject> SourceReference = ChildObject(References, Key);
				Path = StringFieldAny(SourceReference, { TEXT("object_path"), TEXT("path") });
				if (!Path.IsEmpty()) return Path;
			}
			return FString();
		}

		FString ExactObjectClassPath(const TSharedPtr<FJsonObject>& Node)
		{
			const TSharedPtr<FJsonObject> References = ChildObject(Node, TEXT("references"));
			for (const FString& Key : { TEXT("Value"), TEXT("ClassPtr"), TEXT("StackNode") })
			{
				const TSharedPtr<FJsonObject> Reference = ChildObject(References, Key);
				if (!Reference.IsValid()) continue;
				FString ClassPath = StringFieldAny(Reference, { TEXT("class_path"), TEXT("classPath"), TEXT("sourceClassPath") });
				if (!ClassPath.IsEmpty()) return ClassPath;
				const FString ClassPackage = StringFieldAny(Reference, { TEXT("class_package"), TEXT("classPackage") });
				const FString ClassName = StringFieldAny(Reference, { TEXT("class_name"), TEXT("className") });
				if ((ClassPackage.StartsWith(TEXT("/Script/")) || ClassPackage.StartsWith(TEXT("/Game/"))) &&
					!ClassName.IsEmpty() && !ClassName.Contains(TEXT(".")))
				{
					return ClassPackage + TEXT(".") + ClassName;
				}
			}
			return FString();
		}

		TSharedPtr<FJsonObject> CallContextExpression(const TSharedPtr<FJsonObject>& Call)
		{
			const TSharedPtr<FJsonObject> CallData = ChildObject(Call, TEXT("call"));
			TSharedPtr<FJsonObject> Expression = ChildObject(CallData, TEXT("context_object_expression"));
			if (Expression.IsValid()) return Expression;
			const TSharedPtr<FJsonObject> Envelope = ChildObject(Call, TEXT("context"));
			Expression = ChildObjectAny(Envelope, { TEXT("objectExpression"), TEXT("ObjectExpression") });
			if (Expression.IsValid()) return Expression;
			if (Envelope.IsValid() && !GetOperation(Envelope).IsEmpty()) return Envelope;
			Expression = ChildObjectAny(Call, { TEXT("target"), TEXT("objectExpression"), TEXT("ObjectExpression") });
			if (Expression.IsValid()) return Expression;
			return ChildObject(ChildObject(Call, TEXT("source_fields")), TEXT("ObjectExpression"));
		}

		bool HasDeferredContextOwner(const TSharedPtr<FJsonObject>& Call)
		{
			return StringFieldAny(ChildObject(Call, TEXT("call")), { TEXT("owner_resolution") }) == TEXT("context_expression") &&
				CallContextExpression(Call).IsValid();
		}

		UFunction* ResolveFunction(const TSharedPtr<FJsonObject>& Call, FEmitContext& Context, UClass*& OutCanonicalOwner, FString& Error,
			UClass* ContextOwner = nullptr)
		{
			const FString OwnerPath = ExactOwnerPath(Call);
			const FString FunctionName = ExactFunctionName(Call);
			const TSharedPtr<FJsonObject> CallMetadata = SourceCallMetadata(Call);
			const FString Opcode = CallMetadata.IsValid() ? GetOpcodeFamily(CallMetadata) : GetOpcodeFamily(Call);
			const FString OwnerResolution = StringFieldAny(CallMetadata, { TEXT("owner_resolution") });
			const bool bLocalFunctionCall = Opcode == TEXT("EX_LocalVirtualFunction") || Opcode == TEXT("EX_LocalFinalFunction");
			const bool bDeferredContextOwner = HasDeferredContextOwner(Call);
			FString ResolvedOwnerPath = OwnerPath;
			if (bLocalFunctionCall && bDeferredContextOwner)
			{
				// EX_Context supplies the actual receiver. A parser's current_blueprint
				// owner on the nested local opcode is only its implicit-self fallback.
				ResolvedOwnerPath = ContextOwner != nullptr ? ContextOwner->GetPathName() : FString();
			}
			else if (bLocalFunctionCall && OwnerResolution != TEXT("function_reference") && OwnerResolution != TEXT("object_class_reference"))
			{
				// Unwrapped local calls target the current Blueprint class. Do not infer
				// their owner from RValuePointer, which often names the calling UFunction.
				ResolvedOwnerPath = Context.Blueprint->GeneratedClass ? Context.Blueprint->GeneratedClass->GetPathName() :
					(Context.Blueprint->SkeletonGeneratedClass ? Context.Blueprint->SkeletonGeneratedClass->GetPathName() : FString());
			}
			else if (ResolvedOwnerPath.IsEmpty() && bDeferredContextOwner && ContextOwner != nullptr)
			{
				ResolvedOwnerPath = ContextOwner->GetPathName();
			}
			else if (ResolvedOwnerPath.IsEmpty() && (Opcode == TEXT("EX_VirtualFunction") || Opcode == TEXT("EX_FinalFunction")))
			{
				ResolvedOwnerPath = Context.Blueprint->GeneratedClass ? Context.Blueprint->GeneratedClass->GetPathName() :
					(Context.Blueprint->SkeletonGeneratedClass ? Context.Blueprint->SkeletonGeneratedClass->GetPathName() : FString());
			}
			if (ResolvedOwnerPath.IsEmpty() && bDeferredContextOwner && ContextOwner != nullptr)
			{
				ResolvedOwnerPath = ContextOwner->GetPathName();
			}
			if (ResolvedOwnerPath.IsEmpty() || FunctionName.IsEmpty())
			{
				Error = TEXT("A call AST lacks an exact reflected owner path or function name.");
				return nullptr;
			}
			const TMap<FString, UBlueprint*>& Blueprints = *Context.BlueprintsByClassPath;
			UClass* OwnerClass = nullptr;
			UFunction* Function = nullptr;
			if (UBlueprint* const* Blueprint = Blueprints.Find(ResolvedOwnerPath))
			{
				// The skeleton is regenerated from the current source graphs before body emission.
				// The generated class can still carry the prior compiled wrapper set until final compile,
				// so bind to whichever exact class currently owns the reflected signature we found.
				UClass* ClassesToSearch[] = { (*Blueprint)->SkeletonGeneratedClass, (*Blueprint)->GeneratedClass };
				for (UClass* CandidateClass : ClassesToSearch)
				{
					if (CandidateClass == nullptr) continue;
					UFunction* CandidateFunction = CandidateClass->FindFunctionByName(FName(*FunctionName));
					if (CandidateFunction != nullptr && CandidateFunction->GetName() == FunctionName)
					{
						Function = CandidateFunction;
						OwnerClass = CandidateClass;
						OutCanonicalOwner = CandidateClass;
						break;
					}
				}
			}
			else
			{
				OwnerClass = ResolveClass(ResolvedOwnerPath, Blueprints);
				OutCanonicalOwner = OwnerClass;
				Function = OwnerClass ? OwnerClass->FindFunctionByName(FName(*FunctionName)) : nullptr;
                // Core bodies receive their own Blueprint map, while dependency
                // signatures were rebuilt earlier in the same process. Resolve
                // that exact asset's current skeleton even when it is not a
                // member of the core map; never search other classes by name.
                UBlueprint* SourceOwner = OwnerClass ? Cast<UBlueprint>(OwnerClass->ClassGeneratedBy) : nullptr;
                const FString SourceIdentity = SourceOwner ? SourceOwner->GetOutermost()->GetName() + TEXT(".") +
                    SourceOwner->GetName() + TEXT("_C") : FString();
                if (SourceOwner && SourceIdentity == ResolvedOwnerPath && SourceOwner->SkeletonGeneratedClass)
                {
                    UFunction* CurrentSignature = SourceOwner->SkeletonGeneratedClass->FindFunctionByName(FName(*FunctionName));
                    if (CurrentSignature && CurrentSignature->GetName() == FunctionName)
                    {
                        Function = CurrentSignature;
                        OwnerClass = SourceOwner->SkeletonGeneratedClass;
                        OutCanonicalOwner = OwnerClass;
                    }
                }
			}
			if (Function == nullptr || OwnerClass == nullptr || OutCanonicalOwner == nullptr || Function->GetName() != FunctionName)
			{
				Error = FString::Printf(TEXT("Call target '%s.%s' did not resolve to that exact reflected UFunction."), *ResolvedOwnerPath, *FunctionName);
				return nullptr;
			}
			const bool bSameOwner = Function->GetOuter() == OwnerClass ||
				(Function->GetOuter() != nullptr && Function->GetOuter()->GetPathName() == ResolvedOwnerPath) ||
				(OwnerClass->GetPathName() == ResolvedOwnerPath && Function->GetOwnerClass() == OwnerClass) ||
				(Function->GetOwnerClass() != nullptr && OwnerClass->IsChildOf(Function->GetOwnerClass()));
			if (!bSameOwner)
			{
				Error = FString::Printf(TEXT("Call target '%s.%s' resolved through unrelated reflected class '%s'."),
					*ResolvedOwnerPath, *FunctionName, Function->GetOuter() ? *Function->GetOuter()->GetPathName() : TEXT("<none>"));
				return nullptr;
			}
			return Function;
		}

		bool FindFunctionParameters(UFunction* Function, TArray<FProperty*>& OutParameters)
		{
			if (Function == nullptr) return false;
			for (TFieldIterator<FProperty> It(Function); It; ++It)
			{
				if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_ReturnParm)) OutParameters.Add(*It);
			}
			return true;
		}

		bool FindCallFunctionParameters(UFunction* Function, const FEmitContext& Context,
			TArray<FProperty*>& OutParameters, FString& Error)
		{
			OutParameters.Reset();
			if (!FindFunctionParameters(Function, OutParameters))
			{
				Error = TEXT("A call has no exact reflected UFunction parameter list.");
				return false;
			}

			UClass* DeclaringClass = Function->GetOuterUClass();
			FString DeclaringPath = GetPathNameSafe(DeclaringClass);
			if (const UBlueprint* OwnerBlueprint = DeclaringClass ? Cast<UBlueprint>(DeclaringClass->ClassGeneratedBy) : nullptr)
			{
				// Skeleton/reinstanced UFunctions still belong to the same source
				// Blueprint. Key its confirmed descriptor by the canonical asset path,
				// rather than publishing transient SKEL_/REINST_ names as source owners.
				DeclaringPath = OwnerBlueprint->GetOutermost()->GetName() + TEXT(".") + OwnerBlueprint->GetName() + TEXT("_C");
			}
			const FString DescriptorKey = DeclaringClass != nullptr ? DeclaringPath + TEXT(".") + Function->GetName() : FString();
			const TSharedPtr<FJsonObject>* SourceDescriptor = Context.SourceFunctionDescriptors != nullptr
				? Context.SourceFunctionDescriptors->Find(DescriptorKey)
				: nullptr;
			if (SourceDescriptor == nullptr || !SourceDescriptor->IsValid())
			{
				if (DeclaringClass != nullptr && Cast<UBlueprint>(DeclaringClass->ClassGeneratedBy) != nullptr)
				{
					Error = FString::Printf(TEXT("Blueprint-defined call '%s' has no exact cached source signature descriptor."), *DescriptorKey);
					return false;
				}
				return true;
			}

			const TArray<TSharedPtr<FJsonValue>> SourceParameters = ArrayFieldAny(*SourceDescriptor, { TEXT("params"), TEXT("parameters") });
			TArray<TSharedPtr<FJsonObject>> SourceCallParameters;
			TArray<int32> SourceCallParameterPositions;
			int32 SourceReturnParameterCount = 0;
			for (int32 Position = 0; Position < SourceParameters.Num(); ++Position)
			{
				TSharedPtr<FJsonObject> SourceParameter;
				if (!TryObjectValue(SourceParameters[Position], SourceParameter))
				{
					Error = FString::Printf(TEXT("Source signature '%s' has no parameter object at position %d."), *DescriptorKey, Position);
					return false;
				}
				TArray<FString> ParameterFlags;
				StringFieldAny(SourceParameter, { TEXT("flags"), TEXT("PropertyFlags") }).ParseIntoArray(ParameterFlags, TEXT(","), true);
				for (FString& Flag : ParameterFlags) Flag.TrimStartAndEndInline();
				const bool bIsReturnParameter = StringFieldAny(SourceParameter, { TEXT("direction") }) == TEXT("return") ||
					ParameterFlags.Contains(TEXT("CPF_ReturnParm"));
				if (bIsReturnParameter)
				{
					++SourceReturnParameterCount;
					continue;
				}
				SourceCallParameters.Add(SourceParameter);
				SourceCallParameterPositions.Add(Position);
			}
			if (SourceReturnParameterCount > 1)
			{
				Error = FString::Printf(TEXT("Source signature '%s' has more than one return parameter."), *DescriptorKey);
				return false;
			}
			if (SourceCallParameters.Num() != OutParameters.Num())
			{
				Error = FString::Printf(TEXT("Source signature '%s' lists %d non-return parameters but its reflected UFunction has %d."),
					*DescriptorKey, SourceCallParameters.Num(), OutParameters.Num());
				return false;
			}

			TMap<FName, FProperty*> ReflectedByName;
			for (FProperty* Parameter : OutParameters)
			{
				if (Parameter == nullptr || ReflectedByName.Contains(Parameter->GetFName()))
				{
					Error = FString::Printf(TEXT("Reflected call signature '%s' contains a missing or repeated parameter name."), *DescriptorKey);
					return false;
				}
				ReflectedByName.Add(Parameter->GetFName(), Parameter);
			}

			TArray<FProperty*> SourceOrderedParameters;
			TSet<FName> SeenSourceNames;
			for (int32 Position = 0; Position < SourceCallParameters.Num(); ++Position)
			{
				FString ParameterName;
				TSharedPtr<FJsonObject> SourceParameter = SourceCallParameters[Position];
				const int32 SourcePosition = SourceCallParameterPositions[Position];
				if (!TryString(SourceParameter, TEXT("name"), ParameterName) || ParameterName.IsEmpty())
				{
					Error = FString::Printf(TEXT("Source signature '%s' has no exact parameter name at position %d."), *DescriptorKey, SourcePosition);
					return false;
				}
				const FName ParameterFName(*ParameterName);
				FProperty* const* ReflectedParameter = ReflectedByName.Find(ParameterFName);
				if (ReflectedParameter == nullptr || SeenSourceNames.Contains(ParameterFName))
				{
					Error = FString::Printf(TEXT("Source signature '%s' parameter '%s' at position %d is missing from or repeated in its reflected UFunction."),
						*DescriptorKey, *ParameterName, SourcePosition);
					return false;
				}
				SeenSourceNames.Add(ParameterFName);
				SourceOrderedParameters.Add(*ReflectedParameter);
			}
			OutParameters = MoveTemp(SourceOrderedParameters);
			return true;
		}

		bool EmitExpression(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error);
		bool BuildLocalReference(FEmitContext& Context, const FString& Name, FMemberReference& OutReference, FString& Error);
        UK2Node_TemporaryVariable* FindOrCreateTemporaryLocal(FEmitContext& Context, const FString& Name, FString& Error);
		bool EmitAssignment(const TSharedPtr<FJsonObject>& Ast, FEmitContext& Context, FStatementEmission& Out, FString& Error);
		bool EmitSwitchValue(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error);

		bool IsMulticastMutation(const FString& Op)
		{
			return Op == TEXT("add_multicast_delegate") || Op == TEXT("EX_AddMulticastDelegate") ||
				Op == TEXT("remove_multicast_delegate") || Op == TEXT("EX_RemoveMulticastDelegate") ||
				Op == TEXT("clear_multicast_delegate") || Op == TEXT("EX_ClearMulticastDelegate");
		}

		bool EmitMulticastMutation(const TSharedPtr<FJsonObject>& Ast, FEmitContext& Context,
			FStatementEmission& Statement, FString& Error)
		{
			const FString Opcode = GetOpcodeFamily(Ast);
			const bool bClear = Opcode == TEXT("EX_ClearMulticastDelegate");
			const bool bRemove = Opcode == TEXT("EX_RemoveMulticastDelegate");
			TSharedPtr<FJsonObject> Target = ChildObjectAny(Ast, { bClear ? TEXT("DelegateToClear") : TEXT("Delegate") });
			TSharedPtr<FJsonObject> Resolved;
			if (!Target.IsValid() || !ResolveExpressionReference(Target, Context, Resolved, Error)) return false;
			if (Resolved.IsValid()) Target = Resolved;
			TSharedPtr<FJsonObject> Base = ChildObjectAny(Target, { TEXT("base"), TEXT("object"), TEXT("ObjectExpression") });
			if (GetOperation(Target) == TEXT("context") || GetOpcodeFamily(Target) == TEXT("EX_Context"))
			{
				Target = ChildObjectAny(Target, { TEXT("ContextExpression") });
				if (!Target.IsValid() || !ResolveExpressionReference(Target, Context, Resolved, Error)) return false;
				if (Resolved.IsValid()) Target = Resolved;
			}
			if (!Base.IsValid() && GetOpcodeFamily(Target) == TEXT("EX_InstanceVariable"))
			{
				Base = MakeShared<FJsonObject>();
				Base->SetStringField(TEXT("op"), TEXT("self"));
				Base->SetStringField(TEXT("source_opcode"), TEXT("EX_Self"));
			}
			if (Base.IsValid())
			{
				if (!ResolveExpressionReference(Base, Context, Resolved, Error)) return false;
				if (Resolved.IsValid()) Base = Resolved;
			}
			const FString Name = GetNodeLabel(Target);
			if (!Base.IsValid() || Name.IsEmpty())
			{
				Error = FString::Printf(TEXT("%s has no exact multicast member and receiver."), *Opcode);
				return false;
			}
			const bool bSelf = GetOperation(Base) == TEXT("self") || GetOperation(Base) == TEXT("EX_Self");
			UEdGraphPin* BasePin = nullptr;
			if (!bSelf && !EmitExpression(Base, Context, BasePin, Error)) return false;
			FMulticastDelegateProperty* Property = CastField<FMulticastDelegateProperty>(
				FindProperty(ExpressionBaseClass(Base, BasePin, Context), Name, ExactOwnerPath(Target), Error));
			if (Property == nullptr || Property->SignatureFunction == nullptr)
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("%s member '%s' has no exact multicast signature."), *Opcode, *Name);
				return false;
			}
			UK2Node_BaseMCDelegate* Node = bClear ? static_cast<UK2Node_BaseMCDelegate*>(AddNode<UK2Node_ClearDelegate>(Context)) :
				bRemove ? static_cast<UK2Node_BaseMCDelegate*>(AddNode<UK2Node_RemoveDelegate>(Context)) :
				static_cast<UK2Node_BaseMCDelegate*>(AddNode<UK2Node_AddDelegate>(Context));
			Node->SetFromProperty(Property, bSelf, Property->GetOwnerClass());
			Node->AllocateDefaultPins();
			if (!bSelf && !Connect(BasePin, Node->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input), Error)) return false;
			if (!bClear)
			{
				const TSharedPtr<FJsonObject> Delegate = ChildObjectAny(Ast, { TEXT("DelegateToAdd") });
				UEdGraphPin* DelegatePin = nullptr;
				if (!Delegate.IsValid() || !EmitExpression(Delegate, Context, DelegatePin, Error) ||
					!Connect(DelegatePin, Node->GetDelegatePin(), Error)) return false;
			}
			if (!ChainStatementExecution(Statement, Node->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input),
				Node->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output), Error)) return false;
			Context.Report->RecordEmitted(Opcode);
			return true;
		}

		bool EmitMulticastDelegateCall(const TSharedPtr<FJsonObject>& CallJson, FEmitContext& Context,
			FStatementEmission& Statement, FString& Error)
		{
			TSharedPtr<FJsonObject> DelegateExpression = ChildObjectAny(CallJson, { TEXT("Delegate") });
			TSharedPtr<FJsonObject> ResolvedDelegate;
			if (!DelegateExpression.IsValid() || !ResolveExpressionReference(DelegateExpression, Context, ResolvedDelegate, Error))
			{
				if (Error.IsEmpty()) Error = TEXT("EX_CallMulticastDelegate has no exact Delegate expression.");
				return false;
			}
			if (ResolvedDelegate.IsValid()) DelegateExpression = ResolvedDelegate;
			const FString DelegateName = GetNodeLabel(DelegateExpression);
			TSharedPtr<FJsonObject> Base = ChildObjectAny(DelegateExpression, { TEXT("base"), TEXT("object"), TEXT("ObjectExpression") });
			if (Base.IsValid())
			{
				TSharedPtr<FJsonObject> ResolvedBase;
				if (!ResolveExpressionReference(Base, Context, ResolvedBase, Error)) return false;
				if (ResolvedBase.IsValid()) Base = ResolvedBase;
			}
			if (!Base.IsValid() && GetOpcodeFamily(DelegateExpression) == TEXT("EX_InstanceVariable"))
			{
				Base = MakeShared<FJsonObject>();
				Base->SetStringField(TEXT("op"), TEXT("self"));
				Base->SetStringField(TEXT("source_opcode"), TEXT("EX_Self"));
			}
			if (!Base.IsValid() || DelegateName.IsEmpty())
			{
				Error = TEXT("EX_CallMulticastDelegate target lacks an exact property name or object context.");
				return false;
			}
			const bool bSelfContext = GetOperation(Base) == TEXT("self") || GetOperation(Base) == TEXT("EX_Self");
			UEdGraphPin* BasePin = nullptr;
			if (!bSelfContext && !EmitExpression(Base, Context, BasePin, Error)) return false;
			UClass* BaseClass = ExpressionBaseClass(Base, BasePin, Context);
			FProperty* Property = FindProperty(BaseClass, DelegateName, ExactOwnerPath(DelegateExpression), Error);
			FMulticastDelegateProperty* DelegateProperty = CastField<FMulticastDelegateProperty>(Property);
			if (DelegateProperty == nullptr || DelegateProperty->SignatureFunction == nullptr)
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("EX_CallMulticastDelegate source member '%s' is not a reflected multicast delegate with a signature."), *DelegateName);
				return false;
			}

			UK2Node_CallDelegate* CallNode = AddNode<UK2Node_CallDelegate>(Context);
			CallNode->SetFromProperty(DelegateProperty, bSelfContext, DelegateProperty->GetOwnerClass());
			CallNode->AllocateDefaultPins();
			if (!bSelfContext && !Connect(BasePin, CallNode->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input), Error)) return false;

			TSharedPtr<FJsonObject> CallData = ChildObject(CallJson, TEXT("call"));
			if (!CallData.IsValid()) CallData = CallJson;
			const TArray<TSharedPtr<FJsonValue>> Arguments = ArrayFieldAny(CallData, { TEXT("args"), TEXT("parameters"), TEXT("arguments") });
			TArray<FProperty*> Parameters;
			FindFunctionParameters(DelegateProperty->SignatureFunction, Parameters);
			if (Arguments.Num() != Parameters.Num())
			{
				Error = FString::Printf(TEXT("Multicast delegate '%s' serializes %d operands for %d exact signature parameters."),
					*DelegateName, Arguments.Num(), Parameters.Num());
				return false;
			}
			for (int32 Position = 0; Position < Parameters.Num(); ++Position)
			{
				TSharedPtr<FJsonObject> Argument;
				if (!TryObjectValue(Arguments[Position], Argument))
				{
					Error = FString::Printf(TEXT("Multicast delegate '%s' argument %d is not an exact expression record."), *DelegateName, Position);
					return false;
				}
				int32 SerializedPosition = INDEX_NONE;
				if (TryNumber(Argument, TEXT("position"), SerializedPosition) && SerializedPosition != Position)
				{
					Error = FString::Printf(TEXT("Multicast delegate '%s' argument order differs at position %d."), *DelegateName, Position);
					return false;
				}
				TSharedPtr<FJsonObject> Expression = ChildObjectAny(Argument, { TEXT("expression"), TEXT("value"), TEXT("ast") });
				if (!Expression.IsValid()) Expression = Argument;
				if (Parameters[Position]->HasAnyPropertyFlags(CPF_OutParm) && !Parameters[Position]->HasAnyPropertyFlags(CPF_ReferenceParm))
				{
					Error = FString::Printf(TEXT("Multicast delegate '%s' has an out-only parameter '%s' without a native call-delegate output pin."),
						*DelegateName, *Parameters[Position]->GetName());
					return false;
				}
				UEdGraphPin* Input = CallNode->FindPin(Parameters[Position]->GetFName(), EGPD_Input);
				UEdGraphPin* Source = nullptr;
				if (Input == nullptr || !EmitExpression(Expression, Context, Source, Error) || !Connect(Source, Input, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Multicast delegate '%s' parameter '%s' has no exact call input pin."),
						*DelegateName, *Parameters[Position]->GetName());
					return false;
				}
			}
			Statement.ExecIn = CallNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
			Statement.ExecOut = CallNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
			if (Statement.ExecIn == nullptr || Statement.ExecOut == nullptr)
			{
				Error = FString::Printf(TEXT("Multicast delegate '%s' lacks UE4.27 execution pins."), *DelegateName);
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(CallJson));
			return true;
		}

		bool RefreshDynamicOutputCallType(UK2Node_CallFunction* Node, UFunction* Function, FString& Error)
		{
			if (Node == nullptr || Function == nullptr)
			{
				Error = TEXT("Dynamic call-output typing requires an exact call node and UFunction.");
				return false;
			}
			const FString TypeParameterName = Function->GetMetaData(FBlueprintMetadata::MD_DynamicOutputType);
			if (TypeParameterName.IsEmpty()) return true;

			UEdGraphPin* TypeInput = Node->FindPin(FName(*TypeParameterName), EGPD_Input);
			if (TypeInput == nullptr)
			{
                if (FindFProperty<FProperty>(Function, FName(*TypeParameterName)) == nullptr)
                {
                    // Stock UE4.27 GetAllWidgetsWithInterface names WidgetClass
                    // in DeterminesOutputType although it declares Interface.
                    // K2 leaves its reflected UUserWidget[] output unchanged.
                    UE_LOG(LogTemp, Warning, TEXT("Ignoring dangling native dynamic-output metadata '%s.%s'; keeping reflected output types."), *Function->GetPathName(), *TypeParameterName);
                    return true;
                }
				Error = FString::Printf(TEXT("Call '%s' dynamic output metadata names missing input pin '%s'."),
					*Function->GetName(), *TypeParameterName);
				return false;
			}
			if (TypeInput->LinkedTo.Num() > 0) Node->NotifyPinConnectionListChanged(TypeInput);
			else Node->PinDefaultValueChanged(TypeInput);

			const FString DynamicOutputNames = Function->GetMetaData(FBlueprintMetadata::MD_DynamicOutputParam);
			if (DynamicOutputNames.IsEmpty())
			{
				bool bHasReturnParameter = false;
				for (TFieldIterator<FProperty> It(Function); It; ++It)
				{
					if (!It->HasAnyPropertyFlags(CPF_ReturnParm)) continue;
					bHasReturnParameter = true;
					if (Node->FindPin(It->GetFName(), EGPD_Output) == nullptr)
					{
						Error = FString::Printf(TEXT("Call '%s' dynamic return metadata has no output pin '%s'."),
							*Function->GetName(), *It->GetName());
						return false;
					}
				}
				if (!bHasReturnParameter)
				{
					Error = FString::Printf(TEXT("Call '%s' declares a dynamic output type but has no reflected return parameter or named dynamic output."),
						*Function->GetName());
					return false;
				}
			}
			else
			{
				TArray<FString> OutputNames;
				DynamicOutputNames.ParseIntoArray(OutputNames, TEXT(","), true);
				for (FString& OutputName : OutputNames)
				{
					OutputName.TrimStartAndEndInline();
					if (OutputName.IsEmpty() || Node->FindPin(FName(*OutputName), EGPD_Output) == nullptr)
					{
						Error = FString::Printf(TEXT("Call '%s' dynamic output metadata names missing output pin '%s'."),
							*Function->GetName(), *OutputName);
						return false;
					}
				}
			}
			return true;
		}

		bool SetExactClassLiteralCallInputDefault(const TSharedPtr<FJsonObject>& Expression, UEdGraphPin* Input,
			FEmitContext& Context, bool& bOutHandled, FString& Error)
		{
			bOutHandled = false;
			if (Input == nullptr || Input->PinType.PinCategory != UEdGraphSchema_K2::PC_Class ||
				Input->PinType.ContainerType != EPinContainerType::None) return true;

			TSharedPtr<FJsonObject> ResolvedExpression;
			if (!ResolveExpressionReference(Expression, Context, ResolvedExpression, Error)) return false;
			const TSharedPtr<FJsonObject> LiteralExpression = ResolvedExpression.IsValid() ? ResolvedExpression : Expression;
			const FString Operation = GetOperation(LiteralExpression);
			if (Operation != TEXT("object_literal") && Operation != TEXT("object_constant") &&
				Operation != TEXT("object_const") && Operation != TEXT("EX_ObjectConst")) return true;

			const FString ObjectPath = ExactObjectPath(LiteralExpression);
			if (ObjectPath.IsEmpty()) return true;
			UObject* Object = LoadObject<UObject>(nullptr, *ObjectPath);
			UClass* LiteralClass = Cast<UClass>(Object);
			if (LiteralClass == nullptr || LiteralClass->GetPathName() != ObjectPath) return true;

			UClass* RequiredClass = Cast<UClass>(Input->PinType.PinSubCategoryObject.Get());
			const bool bSatisfiesClassConstraint = RequiredClass == nullptr || LiteralClass->IsChildOf(RequiredClass) ||
				(RequiredClass->HasAnyClassFlags(CLASS_Interface) && LiteralClass->ImplementsInterface(RequiredClass));
			if (!bSatisfiesClassConstraint)
			{
				Error = FString::Printf(TEXT("Exact class constant '%s' does not satisfy call input class constraint '%s'."),
					*ObjectPath, *RequiredClass->GetPathName());
				return false;
			}

			// A class-valued EX_ObjectConst is a class pin default, not an object-reference
			// output. UE4.27's UK2Node_Literal always allocates PC_Object for UClass objects.
			Input->DefaultObject = LiteralClass;
			bOutHandled = true;
			Context.Report->RecordEmitted(GetOpcodeFamily(LiteralExpression));
			return true;
		}

		bool SetExactNullObjectInputDefault(const TSharedPtr<FJsonObject>& Expression, UEdGraphPin* Input,
			FEmitContext& Context, bool& bOutHandled, FString& Error)
		{
			bOutHandled = false;
			if (!Expression.IsValid() || Input == nullptr) return true;

			TSharedPtr<FJsonObject> ResolvedExpression;
			if (!ResolveExpressionReference(Expression, Context, ResolvedExpression, Error)) return false;
			const TSharedPtr<FJsonObject> LiteralExpression = ResolvedExpression.IsValid() ? ResolvedExpression : Expression;
			const FString Operation = GetOperation(LiteralExpression);
			const FString Opcode = GetOpcodeFamily(LiteralExpression);
			const FString SourceOpcode = StringFieldAny(LiteralExpression, { TEXT("source_opcode"), TEXT("sourceOpcode") });
			if (Operation != TEXT("no_object") && Operation != TEXT("EX_NoObject") &&
				Opcode != TEXT("EX_NoObject") && SourceOpcode != TEXT("EX_NoObject")) return true;

			// EX_NoObject is the source's null UObject constant. A typed class pin
			// represents the same null value as its canonical None default; routing
			// it through UK2Node_Literal would incorrectly manufacture PC_Object and
			// then require a nonexistent object-to-class conversion.
			if (Input->PinType.PinCategory != UEdGraphSchema_K2::PC_Class ||
				Input->PinType.ContainerType != EPinContainerType::None) return true;
			const UEdGraphSchema_K2* Schema = Context.Graph != nullptr
				? Cast<UEdGraphSchema_K2>(Context.Graph->GetSchema()) : nullptr;
			if (Schema == nullptr)
			{
				Error = TEXT("Exact EX_NoObject class input has no UE4.27 K2 schema for its consumer default.");
				return false;
			}
			Schema->TrySetDefaultValue(*Input, TEXT("None"), false);
			const FString DefaultValidation = Schema->IsPinDefaultValid(Input, Input->DefaultValue,
				Input->DefaultObject, Input->DefaultTextValue);
			if (Input->DefaultObject != nullptr || !DefaultValidation.IsEmpty())
			{
				Error = FString::Printf(TEXT("UE4.27 K2 rejected the canonical null default for exact class input '%s.%s' (%s; stored value='%s', object='%s'; validation='%s')."),
					*GetPathNameSafe(Input->GetOwningNode()), *Input->PinName.ToString(),
					*GetPathNameSafe(Input->PinType.PinSubCategoryObject.Get()), *Input->DefaultValue,
					*GetPathNameSafe(Input->DefaultObject), *DefaultValidation);
				return false;
			}
			bOutHandled = true;
			Context.Report->RecordEmitted(TEXT("EX_NoObject"));
			return true;
		}

		bool SetExactFKeyLiteralInputDefault(const TSharedPtr<FJsonObject>& Expression,
			UEdGraphPin* Input, FEmitContext& Context, bool& bOutHandled, FString& Error)
		{
			bOutHandled = false;
			if (!Expression.IsValid() || Input == nullptr) return true;

			TSharedPtr<FJsonObject> ResolvedExpression;
			if (!ResolveExpressionReference(Expression, Context, ResolvedExpression, Error)) return false;
			const TSharedPtr<FJsonObject> LiteralExpression = ResolvedExpression.IsValid() ? ResolvedExpression : Expression;
			FString StructPath = StringFieldAny(LiteralExpression, { TEXT("structPath"), TEXT("struct_path"), TEXT("typePath") });
			if (StructPath.IsEmpty())
			{
				const TSharedPtr<FJsonObject> References = ChildObject(LiteralExpression, TEXT("references"));
				StructPath = StringFieldAny(ChildObject(References, TEXT("Struct")), { TEXT("object_path"), TEXT("path") });
			}
			if (StructPath != FKey::StaticStruct()->GetPathName()) return true;

			const FString Opcode = GetOpcodeFamily(LiteralExpression);
			const FString Operation = GetOperation(LiteralExpression);
			if (Opcode != TEXT("EX_StructConst") && Operation != TEXT("struct_const") && Operation != TEXT("EX_StructConst"))
			{
				Error = FString::Printf(TEXT("Exact FKey literal '%s' is not a decoded EX_StructConst."), *StructPath);
				return false;
			}

			if (Input->PinType.PinCategory != UEdGraphSchema_K2::PC_Struct ||
				Input->PinType.ContainerType != EPinContainerType::None ||
				Input->PinType.PinSubCategoryObject.Get() != FKey::StaticStruct())
			{
				Error = FString::Printf(TEXT("Exact FKey literal '%s' has no exact scalar FKey consumer input pin."), *StructPath);
				return false;
			}

			const TSharedPtr<FJsonObject> SourceFields = ChildObject(LiteralExpression, TEXT("source_fields"));
			const TArray<TSharedPtr<FJsonValue>> SerializedMembers = ArrayFieldAny(SourceFields, { TEXT("Value") });
			UScriptStruct* KeyStruct = FKey::StaticStruct();
			FProperty* KeyNameProperty = KeyStruct->FindPropertyByName(FName(TEXT("KeyName")));
			const FNameProperty* ReflectedKeyName = CastField<FNameProperty>(KeyNameProperty);
			TSharedPtr<FJsonObject> KeyNameExpression;
			if (ReflectedKeyName == nullptr || KeyNameProperty != KeyStruct->PropertyLink ||
				KeyNameProperty->ArrayDim != 1 || KeyNameProperty->PropertyLinkNext != nullptr ||
				SerializedMembers.Num() != 1 || !TryObjectValue(SerializedMembers[0], KeyNameExpression))
			{
				Error = TEXT("Exact FKey EX_StructConst does not map one positional Value operand to its sole reflected FName KeyName property.");
				return false;
			}
			TSharedPtr<FJsonObject> ResolvedKeyNameExpression;
			if (!ResolveExpressionReference(KeyNameExpression, Context, ResolvedKeyNameExpression, Error)) return false;
			if (ResolvedKeyNameExpression.IsValid()) KeyNameExpression = ResolvedKeyNameExpression;
			const FString KeyNameOpcode = GetOpcodeFamily(KeyNameExpression);
			const FString KeyNameOperation = GetOperation(KeyNameExpression);
			if (KeyNameOpcode != TEXT("EX_NameConst") && KeyNameOperation != TEXT("name_const") &&
				KeyNameOperation != TEXT("EX_NameConst"))
			{
				Error = FString::Printf(TEXT("Exact FKey EX_StructConst KeyName has source opcode '%s', expected EX_NameConst."), *KeyNameOpcode);
				return false;
			}

			FString KeyName;
			if (!ExtractTextStringValue(SerializedMembers[0], Context, KeyName, Error, 0))
			{
				if (Error.IsEmpty()) Error = TEXT("Exact FKey EX_NameConst has no serialized FName value.");
				return false;
			}

			const UEdGraphSchema_K2* Schema = Context.Graph != nullptr
				? Cast<UEdGraphSchema_K2>(Context.Graph->GetSchema()) : nullptr;
			if (Schema == nullptr)
			{
				Error = TEXT("Exact FKey literal has no UE4.27 K2 schema for its consumer pin default.");
				return false;
			}

			const FKey KeyValue{ FName(*KeyName) };
			FString ExportedKey;
			KeyStruct->ExportText(ExportedKey, &KeyValue, nullptr, nullptr, 0, nullptr);
			if (ExportedKey.IsEmpty())
			{
				Error = FString::Printf(TEXT("Exact FKey struct export failed for source name '%s'."), *KeyName);
				return false;
			}
			Schema->TrySetDefaultValue(*Input, ExportedKey, false);
			if (Input->DefaultValue != ExportedKey)
			{
				Error = FString::Printf(TEXT("UE4.27 K2 rejected the canonical FKey default exported for source name '%s'."), *KeyName);
				return false;
			}

			bOutHandled = true;
			Context.Report->RecordEmitted(Opcode);
			return true;
		}

		bool IsCanonicalWidgetFactoryFunction(const UFunction* Function)
		{
			return Function != nullptr && Function->GetOuterUClass() == UWidgetBlueprintLibrary::StaticClass() &&
				Function->GetFName() == GET_FUNCTION_NAME_CHECKED(UWidgetBlueprintLibrary, Create);
		}

		UK2Node_ConstructObjectFromClass* EmitCanonicalWidgetFactory(const TSharedPtr<FJsonObject>& CallJson, UFunction* Function,
			FEmitContext& Context, FStatementEmission* Statement, FString& Error)
		{
			TArray<FProperty*> Parameters;
			if (!FindCallFunctionParameters(Function, Context, Parameters, Error)) return nullptr;
			TArray<TSharedPtr<FJsonValue>> Arguments = ArrayFieldAny(CallJson, { TEXT("args"), TEXT("parameters"), TEXT("arguments") });
			if (Arguments.Num() == 0)
			{
				const TSharedPtr<FJsonObject> NestedCall = ChildObject(CallJson, TEXT("call"));
				Arguments = ArrayFieldAny(NestedCall, { TEXT("args"), TEXT("parameters"), TEXT("arguments") });
			}
			if (Arguments.Num() != Parameters.Num())
			{
				Error = FString::Printf(TEXT("Canonical CreateWidget factory received %d source operands for %d reflected parameters."),
					Arguments.Num(), Parameters.Num());
				return nullptr;
			}

			TArray<TSharedPtr<FJsonObject>> Expressions;
			Expressions.Reserve(Arguments.Num());
			for (int32 Position = 0; Position < Arguments.Num(); ++Position)
			{
				TSharedPtr<FJsonObject> Argument;
				if (!TryObjectValue(Arguments[Position], Argument))
				{
					Error = FString::Printf(TEXT("Canonical CreateWidget operand %d is not an exact source expression."), Position);
					return nullptr;
				}
				int32 SerializedPosition = INDEX_NONE;
				if (TryNumber(Argument, TEXT("position"), SerializedPosition))
				{
					if (SerializedPosition != Position)
					{
						Error = FString::Printf(TEXT("Canonical CreateWidget operand %d is tagged with source position %d."), Position, SerializedPosition);
						return nullptr;
					}
					Argument = ChildObjectAny(Argument, { TEXT("expression"), TEXT("value"), TEXT("ast") });
				}
				if (!Argument.IsValid())
				{
					Error = FString::Printf(TEXT("Canonical CreateWidget operand %d has no exact expression object."), Position);
					return nullptr;
				}
				Expressions.Add(Argument);
			}

			UClass* WidgetFactoryClass = LoadClass<UK2Node>(nullptr, TEXT("/Script/UMGEditor.K2Node_CreateWidget"));
			if (WidgetFactoryClass == nullptr || !WidgetFactoryClass->IsChildOf(UK2Node_ConstructObjectFromClass::StaticClass()))
			{
				Error = TEXT("UE4.27 canonical UK2Node_CreateWidget class is unavailable or does not derive from UK2Node_ConstructObjectFromClass.");
				return nullptr;
			}
			UK2Node_ConstructObjectFromClass* Factory = Cast<UK2Node_ConstructObjectFromClass>(
				NewObject<UK2Node>(Context.Graph, WidgetFactoryClass));
			if (Factory == nullptr)
			{
				Error = TEXT("UE4.27 canonical CreateWidget factory class could not be instantiated as its public construct-from-class base.");
				return nullptr;
			}
			Context.Graph->AddNode(Factory, true, false);
			Factory->CreateNewGuid();
			Factory->NodePosX = 220 + (Context.NodeIndex % 6) * 220;
			Factory->NodePosY = 90 + (Context.NodeIndex / 6) * 150;
			++Context.NodeIndex;
			Factory->AllocateDefaultPins();
			UEdGraphPin* ClassPin = Factory->GetClassPin();
			UEdGraphPin* OwningPlayerPin = Factory->FindPin(TEXT("OwningPlayer"), EGPD_Input);
			UEdGraphPin* WorldContextPin = Factory->GetWorldContextPin();
			if (WorldContextPin != nullptr && (WorldContextPin->Direction != EGPD_Input ||
				WorldContextPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Object ||
				WorldContextPin->PinType.ContainerType != EPinContainerType::None ||
				WorldContextPin->PinType.PinSubCategoryObject.Get() != UObject::StaticClass()))
			{
				Error = TEXT("Canonical CreateWidget factory has no exact scalar UObject WorldContextObject input pin.");
				return nullptr;
			}
			bool bSawClass = false;
			bool bSawOwningPlayer = false;
			bool bSawWorldContext = false;
			for (int32 Position = 0; Position < Parameters.Num(); ++Position)
			{
				FProperty* Parameter = Parameters[Position];
				const FName ParameterName = Parameter->GetFName();
				const TSharedPtr<FJsonObject>& Expression = Expressions[Position];
				UEdGraphPin* Input = nullptr;
				if (ParameterName == TEXT("WidgetType"))
				{
					Input = ClassPin;
					bSawClass = true;
				}
				else if (ParameterName == TEXT("OwningPlayer"))
				{
					Input = OwningPlayerPin;
					bSawOwningPlayer = true;
				}
				else if (ParameterName == TEXT("WorldContextObject"))
				{
					Input = WorldContextPin;
					bSawWorldContext = true;
					if (Input == nullptr)
					{
						// Stock CreateWidget reconstructs without this optional pin for
						// actor/widget contexts. Its intermediate native call defaults it
						// to self. Admit only the same side-effect-free source self operand.
						TSharedPtr<FJsonObject> Resolved;
						if (!ResolveExpressionReference(Expression, Context, Resolved, Error)) return nullptr;
						const TSharedPtr<FJsonObject> WorldExpression = Resolved.IsValid() ? Resolved : Expression;
						const FString WorldOp = GetOperation(WorldExpression);
						if ((WorldOp != TEXT("self") && WorldOp != TEXT("EX_Self")) ||
							!FBlueprintEditorUtils::ImplementsGetWorld(Context.Blueprint))
						{
							Error = TEXT("Canonical CreateWidget has no persistent world-context pin; the exact source operand is not a valid implicit self world context.");
							return nullptr;
						}
						continue;
					}
				}
				else
				{
					Error = FString::Printf(TEXT("Canonical CreateWidget factory has no exact source-to-node mapping for parameter '%s'."), *ParameterName.ToString());
					return nullptr;
				}

				if (Input == nullptr)
				{
					Error = FString::Printf(TEXT("Canonical CreateWidget node has no exact input pin for source parameter '%s'."), *ParameterName.ToString());
					return nullptr;
				}

				if (ParameterName == TEXT("WidgetType"))
				{
					bool bHandledClassDefault = false;
					if (!SetExactClassLiteralCallInputDefault(Expression, Input, Context, bHandledClassDefault, Error)) return nullptr;
					if (bHandledClassDefault)
					{
						// The stock factory node owns the class-to-result subtype contract.
						Factory->PinDefaultValueChanged(Input);
						continue;
					}
				}

				UEdGraphPin* Source = nullptr;
				if (!EmitExpression(Expression, Context, Source, Error) || !Connect(Source, Input, Error)) return nullptr;
			}

			if (!bSawClass || !bSawOwningPlayer || !bSawWorldContext)
			{
				Error = TEXT("Canonical CreateWidget factory did not receive its exact Class, OwningPlayer, and WorldContextObject source parameters.");
				return nullptr;
			}
			if (Statement != nullptr && !Factory->IsNodePure())
			{
				Statement->ExecIn = Factory->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
				Statement->ExecOut = Factory->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
				if (Statement->ExecIn == nullptr || Statement->ExecOut == nullptr)
				{
					Error = TEXT("Canonical CreateWidget node lacks UE4.27 execute/then pins.");
					return nullptr;
				}
			}
			return Factory;
		}

		UEdGraphPin* GetEmittedCallResultPin(UK2Node* Node, FEmitContext& Context)
		{
            if (UEdGraphPin* ExactResult = Context.ExactFactoryResults.FindRef(Node)) return ExactResult;
			if (UK2Node_CallFunction* CallNode = Cast<UK2Node_CallFunction>(Node)) return CallNode->GetReturnValuePin();
			if (UK2Node_ConstructObjectFromClass* FactoryNode = Cast<UK2Node_ConstructObjectFromClass>(Node)) return FactoryNode->GetResultPin();
			return nullptr;
		}

		FString GetEmittedCallName(UK2Node* Node)
		{
			if (UK2Node_CallFunction* CallNode = Cast<UK2Node_CallFunction>(Node)) return CallNode->GetFunctionName().ToString();
			if (UK2Node_ConstructObjectFromClass* FactoryNode = Cast<UK2Node_ConstructObjectFromClass>(Node))
				return FactoryNode->GetClass()->GetName();
			return Node != nullptr ? Node->GetClass()->GetName() : TEXT("<missing>");
		}

		UFunction* GetEmittedCallTargetFunction(UK2Node* Node)
		{
			if (UK2Node_CallFunction* CallNode = Cast<UK2Node_CallFunction>(Node)) return CallNode->GetTargetFunction();
			if (UK2Node_ConstructObjectFromClass* FactoryNode = Cast<UK2Node_ConstructObjectFromClass>(Node);
				FactoryNode != nullptr && FactoryNode->GetClass()->GetName() == TEXT("K2Node_CreateWidget"))
			{
				return UWidgetBlueprintLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UWidgetBlueprintLibrary, Create));
			}
			return nullptr;
		}

		const FEdGraphPinType* FindSourceOutputTargetType(const FString& TargetOp, const FString& LocalName, FEmitContext& Context)
		{
			if (LocalName.IsEmpty() || (TargetOp != TEXT("local_variable") && TargetOp != TEXT("local_out_variable") &&
				TargetOp != TEXT("local") && TargetOp != TEXT("parameter"))) return nullptr;
			if (Context.TemporaryLocalTypes != nullptr)
			{
				if (const FEdGraphPinType* Type = Context.TemporaryLocalTypes->Find(FName(*LocalName))) return Type;
			}
		if (Context.Entry != nullptr)
		{
			for (const FBPVariableDescription& Local : Context.Entry->LocalVariables)
			{
				if (Local.VarName.ToString() == LocalName) return &Local.VarType;
			}
			if (UEdGraphPin* ParameterPin = Context.Entry->FindPin(FName(*LocalName), EGPD_Output)) return &ParameterPin->PinType;
		}
		return nullptr;
		}

		bool ConnectCallInputs(const TSharedPtr<FJsonObject>& CallJson, UFunction* Function, UK2Node_CallFunction* Node,
			FEmitContext& Context, FStatementEmission* Statement, FString& Error)
		{
			TArray<FProperty*> Parameters;
			if (!FindCallFunctionParameters(Function, Context, Parameters, Error)) return false;
			TArray<TSharedPtr<FJsonValue>> Arguments = ArrayFieldAny(CallJson, { TEXT("args"), TEXT("parameters"), TEXT("arguments") });
			if (Arguments.Num() == 0)
			{
				const TSharedPtr<FJsonObject> NestedCall = ChildObject(CallJson, TEXT("call"));
				Arguments = ArrayFieldAny(NestedCall, { TEXT("args"), TEXT("parameters"), TEXT("arguments") });
			}
			if (Arguments.Num() != Parameters.Num())
			{
				Error = FString::Printf(TEXT("Call '%s' serializes %d operands for %d reflected parameters; no positional mapping is asserted."),
					*Function->GetName(), Arguments.Num(), Parameters.Num());
				return false;
			}

			for (int32 Position = 0; Position < Arguments.Num(); ++Position)
			{
				TSharedPtr<FJsonObject> Expression;
				if (TryObjectValue(Arguments[Position], Expression))
				{
					int32 SerializedPosition = INDEX_NONE;
					if (TryNumber(Expression, TEXT("position"), SerializedPosition))
					{
						if (SerializedPosition != Position)
						{
						Error = FString::Printf(TEXT("Call '%s' serialized argument %d is stored at positional index %d."),
							*Function->GetName(), Position, SerializedPosition);
						return false;
						}
						Expression = ChildObjectAny(Expression, { TEXT("expression"), TEXT("value"), TEXT("ast") });
					}
				}
				if (!Expression.IsValid())
				{
					Error = FString::Printf(TEXT("Serialized argument %d to '%s' is not an expression object."), Position, *Function->GetName());
					return false;
				}
				FProperty* Parameter = Parameters[Position];
				const FString ParameterName = Parameter->GetName();
				UEdGraphPin* Input = Node->FindPin(FName(*ParameterName), EGPD_Input);
				UEdGraphPin* Output = Node->FindPin(FName(*ParameterName), EGPD_Output);
				const bool bOutParm = Parameter->HasAnyPropertyFlags(CPF_OutParm);
				const bool bReferenceParm = Parameter->HasAnyPropertyFlags(CPF_ReferenceParm);
				// UE4.27 creates reference parameters as input pins, even when they also carry CPF_OutParm.
				const bool bOutputPinRequired = bOutParm && !bReferenceParm;
				if ((Input == nullptr && (!bOutParm || bReferenceParm)) || (bOutputPinRequired && Output == nullptr))
				{
					Error = FString::Printf(TEXT("Call '%s' parameter '%s' has no exact reflected input/output pins for its parameter flags."),
						*Function->GetName(), *ParameterName);
					return false;
				}
				if (bOutParm && Output != nullptr && CastField<FStructProperty>(Parameter) != nullptr)
				{
					TArray<FString> CustomStructureParameters;
					Function->GetMetaData(FBlueprintMetadata::MD_CustomStructureParam).ParseIntoArray(CustomStructureParameters, TEXT(","), true);
					for (FString& Name : CustomStructureParameters) Name.TrimStartAndEndInline();
					if (CustomStructureParameters.Contains(ParameterName))
					{
						TSharedPtr<FJsonObject> ResolvedTarget;
						if (!ResolveExpressionReference(Expression, Context, ResolvedTarget, Error)) return false;
						const TSharedPtr<FJsonObject> Target = ResolvedTarget.IsValid() ? ResolvedTarget : Expression;
						const FString TargetOp = GetOperation(Target);
						const FString TargetName = GetNodeLabel(Target);
						const FEdGraphPinType* SourceType = FindSourceOutputTargetType(TargetOp, TargetName, Context);
						UScriptStruct* SourceStruct = SourceType != nullptr
							? Cast<UScriptStruct>(SourceType->PinSubCategoryObject.Get()) : nullptr;
						const FStructProperty* ReflectedStruct = CastField<FStructProperty>(Parameter);
						if (SourceType == nullptr || SourceType->PinCategory != UEdGraphSchema_K2::PC_Struct ||
							SourceType->ContainerType != EPinContainerType::None || SourceStruct == nullptr ||
							ReflectedStruct == nullptr)
						{
							Error = FString::Printf(TEXT("CustomStructureParam call '%s' output '%s' has no exact compatible source struct target (targetOp='%s' target='%s')."),
								*Function->GetPathName(), *ParameterName, *TargetOp, *TargetName);
							return false;
						}
						// Match the stock UK2Node_GetDataTableRow expansion contract: the
						// wildcard out pin takes its exact source row struct type.
						Output->PinType = *SourceType;
						if (Input != nullptr) Input->PinType = *SourceType;
						if (Output->PinType != *SourceType || (Input != nullptr && Input->PinType != *SourceType))
						{
							Error = FString::Printf(TEXT("CustomStructureParam call '%s' output '%s' did not retain the exact source pin type."),
								*Function->GetPathName(), *ParameterName);
							return false;
						}
					}
				}
				if (Input != nullptr)
				{
					bool bHandledNullObjectDefault = false;
					if (!bOutParm && !bReferenceParm &&
						!SetExactNullObjectInputDefault(Expression, Input, Context, bHandledNullObjectDefault, Error)) return false;
					if (!bHandledNullObjectDefault)
					{
						bool bHandledClassLiteralDefault = false;
						if (!bOutParm && !bReferenceParm &&
							!SetExactClassLiteralCallInputDefault(Expression, Input, Context, bHandledClassLiteralDefault, Error)) return false;
						if (!bHandledClassLiteralDefault)
						{
							bool bHandledFKeyLiteralDefault = false;
							if (!bOutParm && !bReferenceParm &&
								!SetExactFKeyLiteralInputDefault(Expression, Input, Context, bHandledFKeyLiteralDefault, Error)) return false;
							if (!bHandledFKeyLiteralDefault)
							{
								UEdGraphPin* Source = nullptr;
								if (!EmitExpression(Expression, Context, Source, Error) || !Connect(Source, Input, Error)) return false;
							}
						}
					}
				}
				if (bOutParm && Output != nullptr)
				{
					TSharedPtr<FJsonObject> ResolvedOutputTarget;
					if (!ResolveExpressionReference(Expression, Context, ResolvedOutputTarget, Error)) return false;
					const TSharedPtr<FJsonObject> OutputTarget = ResolvedOutputTarget.IsValid() ? ResolvedOutputTarget : Expression;
					const FString TargetOp = GetOperation(OutputTarget);
					const FString LocalName = GetNodeLabel(OutputTarget);
					const bool bLocalTarget = TargetOp == TEXT("local_variable") || TargetOp == TEXT("local_out_variable") ||
						TargetOp == TEXT("local") || TargetOp == TEXT("parameter");
					if (Node->IsNodePure())
					{
						const FEdGraphPinType* LocalType = Context.TemporaryLocalTypes != nullptr ?
							Context.TemporaryLocalTypes->Find(FName(*LocalName)) : nullptr;
						bool bFoundEntryLocal = false;
						if (LocalType == nullptr && Context.Entry != nullptr)
						{
							for (const FBPVariableDescription& Local : Context.Entry->LocalVariables)
							{
								if (Local.VarName.ToString() == LocalName)
								{
									LocalType = &Local.VarType;
									bFoundEntryLocal = true;
									break;
								}
							}
						}
						UEdGraphPin* EntryParameter = Context.Entry != nullptr ? Context.Entry->FindPin(FName(*LocalName), EGPD_Output) : nullptr;
						if (LocalType == nullptr && EntryParameter != nullptr) LocalType = &EntryParameter->PinType;
						auto DescribePinType = [&Context](const FEdGraphPinType* PinType)
						{
							if (PinType == nullptr) return FString(TEXT("<missing>"));
							FString Container = TEXT("none");
							switch (PinType->ContainerType)
							{
							case EPinContainerType::Array: Container = TEXT("array"); break;
							case EPinContainerType::Set: Container = TEXT("set"); break;
							case EPinContainerType::Map: Container = TEXT("map"); break;
							default: break;
							}
							UObject* TypeObject = PinType->PinSubCategoryObject.Get();
							FString TypeObjectPath = TypeObject != nullptr ? TypeObject->GetPathName() : TEXT("<none>");
							FString CanonicalClassPath = TypeObjectPath;
							if (UClass* TypeClass = Cast<UClass>(TypeObject))
							{
								if (UBlueprint* GeneratedBy = Cast<UBlueprint>(TypeClass->ClassGeneratedBy))
								{
									if (Context.BlueprintsByClassPath != nullptr)
									{
										for (const TPair<FString, UBlueprint*>& Pair : *Context.BlueprintsByClassPath)
										{
											if (Pair.Value == GeneratedBy)
											{
												CanonicalClassPath = Pair.Key;
												break;
											}
										}
									}
								}
							}
							return FString::Printf(TEXT("category=%s subcategory=%s container=%s object=%s canonical=%s ref=%d const=%d"),
								*PinType->PinCategory.ToString(), *PinType->PinSubCategory.ToString(), *Container, *TypeObjectPath,
								*CanonicalClassPath, PinType->bIsReference ? 1 : 0, PinType->bIsConst ? 1 : 0);
						};
						auto SameExactGeneratedBlueprint = [&Context](UObject* LeftObject, UObject* RightObject)
						{
							UClass* LeftClass = Cast<UClass>(LeftObject);
							UClass* RightClass = Cast<UClass>(RightObject);
							UBlueprint* LeftBlueprint = LeftClass != nullptr ? Cast<UBlueprint>(LeftClass->ClassGeneratedBy) : nullptr;
							UBlueprint* RightBlueprint = RightClass != nullptr ? Cast<UBlueprint>(RightClass->ClassGeneratedBy) : nullptr;
							if (LeftBlueprint == nullptr || LeftBlueprint != RightBlueprint || Context.BlueprintsByClassPath == nullptr) return false;
							for (const TPair<FString, UBlueprint*>& Pair : *Context.BlueprintsByClassPath)
							{
								if (Pair.Value == LeftBlueprint && LeftBlueprint->GeneratedClass != nullptr &&
									Pair.Key == LeftBlueprint->GeneratedClass->GetPathName()) return true;
							}
							return false;
						};
						auto HasExactSourcePinType = [&SameExactGeneratedBlueprint](const FEdGraphPinType& Left, const FEdGraphPinType& Right)
						{
							if (Left == Right) return true;
							FEdGraphPinType LeftComparable = Left;
							FEdGraphPinType RightComparable = Right;
							UObject* LeftSubCategoryObject = Left.PinSubCategoryObject.Get();
							UObject* RightSubCategoryObject = Right.PinSubCategoryObject.Get();
							if (LeftSubCategoryObject != RightSubCategoryObject)
							{
								if (!SameExactGeneratedBlueprint(LeftSubCategoryObject, RightSubCategoryObject)) return false;
								LeftComparable.PinSubCategoryObject = nullptr;
								RightComparable.PinSubCategoryObject = nullptr;
							}
							UObject* LeftTerminalObject = Left.PinValueType.TerminalSubCategoryObject.Get();
							UObject* RightTerminalObject = Right.PinValueType.TerminalSubCategoryObject.Get();
							if (LeftTerminalObject != RightTerminalObject)
							{
								if (!SameExactGeneratedBlueprint(LeftTerminalObject, RightTerminalObject)) return false;
								LeftComparable.PinValueType.TerminalSubCategoryObject = nullptr;
								RightComparable.PinValueType.TerminalSubCategoryObject = nullptr;
							}
							return LeftComparable == RightComparable;
						};
						if (!bLocalTarget || LocalName.IsEmpty() || LocalType == nullptr)
						{
							Error = FString::Printf(TEXT("Pure call '%s' output parameter '%s' in '%s' (%s) has no exact source local target and pin type (targetOp='%s' target='%s' local=%d declared=%d eventTypeMap=%d entryLocal=%d entryPin=%d sourcePin={%s} outputPin={%s})."),
								*Function->GetName(), *ParameterName, *Context.FunctionName, *Context.FunctionObjectPath, *TargetOp, *LocalName, bLocalTarget ? 1 : 0,
								LocalType != nullptr ? 1 : 0, Context.TemporaryLocalTypes != nullptr ? 1 : 0,
								bFoundEntryLocal ? 1 : 0, EntryParameter != nullptr ? 1 : 0,
								*DescribePinType(LocalType), *DescribePinType(&Output->PinType));
							return false;
						}
						if (!HasExactSourcePinType(*LocalType, Output->PinType))
						{
							Error = FString::Printf(TEXT("Pure call '%s' output parameter '%s' in '%s' (%s) pin type does not match source local '%s' (targetOp='%s' sourcePin={%s} outputPin={%s})."),
								*Function->GetName(), *ParameterName, *Context.FunctionName, *Context.FunctionObjectPath, *LocalName, *TargetOp,
								*DescribePinType(LocalType), *DescribePinType(&Output->PinType));
							return false;
						}
						Error = FString::Printf(TEXT("Pure call '%s' output parameter '%s' remains pure in an execution graph; the source out-store node needs exact Execute/Then pins."),
							*Function->GetPathName(), *ParameterName);
						return false;
					}
					if (Statement == nullptr || Statement->ExecOut == nullptr)
					{
						Error = FString::Printf(TEXT("Impure call '%s' out parameter '%s' has no exact execution chain for a source-backed store."),
							*Function->GetName(), *ParameterName);
						return false;
					}
					if (TargetOp == TEXT("local_variable") || TargetOp == TEXT("local_out_variable") || TargetOp == TEXT("local") || TargetOp == TEXT("parameter"))
					{
                        if (Context.TemporaryLocalTypes != nullptr)
                        {
                            // Ubergraph locals live in typed persistent/temporary
                            // storage, not in a UK2Node_FunctionEntry scope.
                            UK2Node_TemporaryVariable* Temp = FindOrCreateTemporaryLocal(Context, LocalName, Error);
                            if (Temp == nullptr) return false;
                            UK2Node_AssignmentStatement* Store = AddNode<UK2Node_AssignmentStatement>(Context);
                            Store->AllocateDefaultPins();
                            if (!Connect(Temp->GetVariablePin(), Store->GetVariablePin(), Error) ||
                                !Connect(Output, Store->GetValuePin(), Error) ||
                                !ChainStatementExecution(*Statement, Store->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input), Store->GetThenPin(), Error)) return false;
                            continue;
                        }
						FMemberReference Reference;
						if (!BuildLocalReference(Context, LocalName, Reference, Error))
						{
							return false;
						}
						UK2Node_VariableSet* SetNode = AddNode<UK2Node_VariableSet>(Context);
						SetNode->VariableReference = Reference;
						SetNode->AllocateDefaultPins();
						UEdGraphPin* SetInput = SetNode->FindPin(FName(*LocalName), EGPD_Input);
						UEdGraphPin* SetExec = SetNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
						UEdGraphPin* SetThen = SetNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
						if (SetInput == nullptr || SetExec == nullptr || SetThen == nullptr || !Connect(Statement->ExecOut, SetExec, Error) || !Connect(Output, SetInput, Error))
						{
							if (Error.IsEmpty()) Error = FString::Printf(TEXT("Out parameter '%s' lacks its exact local-set pins."), *ParameterName);
							return false;
						}
						Statement->ExecOut = SetThen;
					}
					else
					{
						UE_LOG(LogTemp, Warning, TEXT("Out parameter '%s' target opcode '%s' has no confirmed generic store lowering. Continuing."), *ParameterName, *TargetOp);
						continue;
					}
				}
				else if (bOutParm && Input == nullptr)
				{
					Error = FString::Printf(TEXT("Reflected out parameter '%s' has neither an input nor an output pin."), *ParameterName);
					return false;
				}
			}
			return RefreshDynamicOutputCallType(Node, Function, Error);
		}

		UK2Node* EmitCallNode(const TSharedPtr<FJsonObject>& CallJson, FEmitContext& Context, FString& Error,
			FStatementEmission* Statement = nullptr)
		{
			TSharedPtr<FJsonObject> CallData = ChildObject(CallJson, TEXT("call"));
			if (!CallData.IsValid())
			{
				const TSharedPtr<FJsonObject> ContextCall = ChildObjectAny(CallJson, { TEXT("ContextExpression") });
				if (ContextCall.IsValid() && IsCallOpcodeToken(GetOpcodeFamily(ContextCall)))
				{
					CallData = ChildObject(ContextCall, TEXT("call"));
					if (!CallData.IsValid()) CallData = ContextCall;
				}
			}
			const bool bHasNestedCallMetadata = CallData.IsValid();
			if (!CallData.IsValid()) CallData = CallJson;
			TSharedPtr<FJsonObject> ContextExpression = CallContextExpression(CallJson);
			UEdGraphPin* ContextValue = nullptr;
			UClass* TargetContextClass = nullptr;
			const bool bExactNullContextLowering = IsExactNullContextLowering(CallJson, Context.FunctionName, Context.FunctionDescriptor);
			if (ContextExpression.IsValid())
			{
				TSharedPtr<FJsonObject> ResolvedContext;
				if (!ResolveExpressionReference(ContextExpression, Context, ResolvedContext, Error)) return nullptr;
				ContextExpression = ResolvedContext;
				if (!bExactNullContextLowering)
				{
					if (!EmitExpression(ContextExpression, Context, ContextValue, Error)) return nullptr;
					TargetContextClass = ExpressionBaseClass(ContextExpression, ContextValue, Context);
				}
			}
			UClass* CanonicalOwner = nullptr;
			UFunction* Function = ResolveFunction(CallJson, Context, CanonicalOwner, Error,
				bExactNullContextLowering ? nullptr : TargetContextClass);
			if (Function == nullptr) return nullptr;
			if (bExactNullContextLowering)
			{
				if (!ValidateExactNullContextCallForEmission(CallJson, Context, Function, Error)) return nullptr;
				TSharedPtr<FJsonObject> ExplicitNull = MakeShared<FJsonObject>();
				ExplicitNull->SetStringField(TEXT("op"), TEXT("no_object"));
				ExplicitNull->SetStringField(TEXT("source_opcode"), TEXT("EX_NoObject"));
				if (!EmitExpression(ExplicitNull, Context, ContextValue, Error) || ContextValue == nullptr) return nullptr;
				TargetContextClass = Function->GetOuterUClass();
			}
			FStatementEmission* ExecutionStatement = Statement != nullptr ? Statement : Context.ActiveStatement;
			const bool bInterfaceCall = Function->GetOuterUClass() != nullptr &&
				Function->GetOuterUClass()->HasAnyClassFlags(CLASS_Interface);
			if (GetOpcodeFamily(CallJson) == TEXT("EX_Context_FailSilent") && !bInterfaceCall)
			{
				Error = TEXT("A non-interface EX_Context_FailSilent call requires explicit null-context control flow.");
				Context.Report->RecordUnsupported(GetOpcodeFamily(CallJson), Error);
				return nullptr;
			}
			const FString CallOpcode = GetOpcodeFamily(CallData.IsValid() ? CallData : CallJson);
			const bool bIsParentCall = !ContextExpression.IsValid() && Function->GetOuterUClass() != nullptr &&
				Function->GetOuterUClass() != Context.Blueprint->GeneratedClass &&
				Function->GetOuterUClass() != Context.Blueprint->SkeletonGeneratedClass &&
				(CallOpcode == TEXT("EX_LocalFinalFunction") || CallOpcode == TEXT("local_final_function") ||
				 !Function->HasAnyFunctionFlags(FUNC_BlueprintCallable));

			if (IsCanonicalWidgetFactoryFunction(Function) && FBlueprintEditorUtils::ImplementsGetWorld(Context.Blueprint))
			{
				if (ContextExpression.IsValid() &&
					(!Function->HasAnyFunctionFlags(FUNC_Static) || TargetContextClass != Function->GetOuterUClass()))
				{
					Error = FString::Printf(TEXT("Canonical CreateWidget factory can discard only a static owner-object context; source owner context class '%s' does not exactly match the reflected function owner '%s'."),
						TargetContextClass ? *TargetContextClass->GetPathName() : TEXT("<unresolved>"),
						Function->GetOuterUClass() ? *Function->GetOuterUClass()->GetPathName() : TEXT("<none>"));
					return nullptr;
				}
				UK2Node_ConstructObjectFromClass* Factory = EmitCanonicalWidgetFactory(CallData, Function, Context, ExecutionStatement, Error);
				if (Factory == nullptr) return nullptr;
				if (bHasNestedCallMetadata) Context.Report->RecordEmitted(GetOpcodeFamily(CallJson));
				Context.Report->RecordEmitted(GetOpcodeFamily(CallData));
				return Factory;
			}

			UK2Node_CallFunction* Node = nullptr;

			if (bInterfaceCall)
			{
				Node = AddNode<UK2Node_Message>(Context);
			}
			else if (CanonicalOwner == UKismetArrayLibrary::StaticClass())
			{
				Node = AddNode<UK2Node_CallArrayFunction>(Context);
			}
			else if (bIsParentCall)
			{
				UK2Node_CallParentFunction* ParentNode = AddNode<UK2Node_CallParentFunction>(Context);
				ParentNode->bIsFinalFunction = true;
				Node = ParentNode;
			}
			else
			{
				Node = AddNode<UK2Node_CallFunction>(Context);
			}
			Node->SetFromFunction(Function);
			Node->FunctionReference.SetExternalMember(Function->GetFName(), CanonicalOwner);
			Node->AllocateDefaultPins();
			if (bExactNullContextLowering)
			{
				Node->NodeComment = TEXT("VotVAssetTools.TypedNullContextReceiver; the source missing-property exception is not reproduced, while stock EX_Context preserves result clearing and execution.");
				UE_LOG(LogTemp, Warning, TEXT("Exact typed-null lowering for %s bytecode[246] preserves the stock EX_Context FVector clear and execution, but does not reproduce the original missing-property exception."), *Context.FunctionObjectPath);
			}
			if (Node->IsNodePure() && ExecutionStatement != nullptr)
			{
				TArray<FProperty*> ReflectedParameters;
				if (!FindCallFunctionParameters(Function, Context, ReflectedParameters, Error)) return nullptr;
				const bool bHasValueOutParameters = ReflectedParameters.ContainsByPredicate([](const FProperty* Parameter)
				{
					return Parameter != nullptr && Parameter->HasAnyPropertyFlags(CPF_OutParm) &&
						!Parameter->HasAnyPropertyFlags(CPF_ReferenceParm);
				});
				if (bHasValueOutParameters)
				{
					if (Node->bWantsEnumToExecExpansion)
					{
						Error = FString::Printf(TEXT("Pure call '%s' has value out parameters and enum-expanded exec metadata; one exact source invocation cannot be represented by a single execution chain."),
							*Function->GetPathName());
						return nullptr;
					}
					// Source Kismet invokes the expression once and writes every out
					// parameter from that invocation. Keeping a native-pure node with
					// multiple connected outputs can let graph execution reevaluate it
					// for each consumer. Use the stock call node's impure graph mode and
					// stock exec pins; the UFunction flags are left unchanged.
					Node->bIsPureFunc = false;
					Node->CreateExecPinsForFunctionCall(Function);
					if (Node->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input) == nullptr ||
						Node->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output) == nullptr)
					{
						Error = FString::Printf(TEXT("Pure call '%s' did not allocate canonical single-call execute/then pins for its source out parameters."),
							*Function->GetPathName());
						return nullptr;
					}
					const FString SingleInvocationMarker = TEXT("VotVAssetTools.SingleInvocationMultiOut");
					if (!Node->NodeComment.Contains(SingleInvocationMarker, ESearchCase::CaseSensitive))
					{
						if (!Node->NodeComment.IsEmpty()) Node->NodeComment += TEXT("\n");
						Node->NodeComment += SingleInvocationMarker;
					}
				}
			}
			if (bIsParentCall)
			{
				Node->bIsFinalFunction = true;
				UEdGraphPin* SelfPin = Node->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input);
				if (SelfPin != nullptr)
				{
					SelfPin->bHidden = true;
				}
			}
			if (ExecutionStatement != nullptr && !Node->IsNodePure())
			{
				if (!ChainStatementExecution(*ExecutionStatement,
					Node->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input),
					Node->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output), Error)) return nullptr;
			}
			if (!ConnectCallInputs(CallJson, Function, Node, Context, ExecutionStatement, Error))
            {
                Error = FString::Printf(TEXT("Call '%s' operands in '%s': %s"), *Function->GetPathName(), *Context.FunctionName, *Error);
                return nullptr;
            }
            if (IsCanonicalWidgetFactoryFunction(Function))
            {
                // A function library needs the native call's explicit world
                // context. Its reflected return is UUserWidget*, although a
                // literal WidgetType guarantees a more specific result. A stock
                // pure cast preserves null and survives cold reconstruction.
                UEdGraphPin* ClassInput = Node->FindPin(TEXT("WidgetType"), EGPD_Input);
                UClass* WidgetClass = ClassInput && ClassInput->LinkedTo.Num() == 0 ? Cast<UClass>(ClassInput->DefaultObject) : nullptr;
                UEdGraphPin* ReturnPin = Node->GetReturnValuePin();
                UClass* ReturnClass = ReturnPin ? Cast<UClass>(ReturnPin->PinType.PinSubCategoryObject.Get()) : nullptr;
                if (WidgetClass && ReturnClass && WidgetClass != ReturnClass && WidgetClass->IsChildOf(ReturnClass))
                {
                    UK2Node_DynamicCast* ResultCast = AddNode<UK2Node_DynamicCast>(Context);
                    ResultCast->TargetType = WidgetClass;
                    ResultCast->AllocateDefaultPins();
                    ResultCast->SetPurity(true);
                    if (!Connect(ReturnPin, ResultCast->GetCastSourcePin(), Error)) return nullptr;
                    Context.ExactFactoryResults.Add(Node, ResultCast->GetCastResultPin());
                }
            }

			if (ContextExpression.IsValid())
			{
				UEdGraphPin* SelfPin = Node->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input);
				if (SelfPin == nullptr || !Connect(ContextValue, SelfPin, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Call '%s' has no exact self input for its source context."), *Function->GetName());
					return nullptr;
				}
			}
			if (bHasNestedCallMetadata) Context.Report->RecordEmitted(GetOpcodeFamily(CallJson));
			Context.Report->RecordEmitted(GetOpcodeFamily(CallData));
			return Node;
		}

		bool EmitDelegateValue(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const FString FunctionName = StringFieldAny(Expr, { TEXT("FunctionName"), TEXT("functionName"), TEXT("name") });
			const TSharedPtr<FJsonObject> ObjectTerm = ChildObjectAny(Expr, { TEXT("ObjectTerm"), TEXT("object"), TEXT("target") });
			if (FunctionName.IsEmpty() || FunctionName == TEXT("None") || !ObjectTerm.IsValid())
			{
				Error = TEXT("EX_BindDelegate lacks an exact bindable function name or ObjectTerm expression.");
				return false;
			}
			UK2Node_CreateDelegate* DelegateNode = AddNode<UK2Node_CreateDelegate>(Context);
			DelegateNode->SetFunction(FName(*FunctionName));
			DelegateNode->AllocateDefaultPins();
			UEdGraphPin* ObjectInput = DelegateNode->GetObjectInPin();
			UEdGraphPin* ObjectValue = nullptr;
			if (ObjectInput == nullptr || !EmitExpression(ObjectTerm, Context, ObjectValue, Error) || !Connect(ObjectValue, ObjectInput, Error))
			{
				if (Error.IsEmpty()) Error = TEXT("UE4.27 CreateDelegate node has no exact object input pin.");
				return false;
			}
			OutPin = DelegateNode->GetDelegateOutPin();
			if (OutPin == nullptr || OutPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Delegate)
			{
				Error = TEXT("UE4.27 CreateDelegate node did not allocate its exact delegate output pin.");
				return false;
			}
			return true;
		}

		bool EmitBindDelegateStatement(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context,
			FStatementEmission& Statement, FString& Error)
		{
			const TSharedPtr<FJsonObject> Fields = ChildObject(Expr, TEXT("source_fields"));
			const TSharedPtr<FJsonObject> DelegateTarget = ChildObjectAny(Fields, { TEXT("Delegate") });
			const TSharedPtr<FJsonObject> ObjectTerm = ChildObjectAny(Fields, { TEXT("ObjectTerm") });
			const FString FunctionName = StringFieldAny(Fields, { TEXT("FunctionName") });
			if (!Fields.IsValid() || !DelegateTarget.IsValid() || !ObjectTerm.IsValid() ||
				FunctionName.IsEmpty() || FunctionName == TEXT("None"))
			{
				Error = TEXT("EX_BindDelegate lacks its exact target delegate, function name, or object operand.");
				return false;
			}
			const FString TargetOperation = GetOperation(DelegateTarget);
			if (TargetOperation != TEXT("local") && TargetOperation != TEXT("member") &&
				TargetOperation != TEXT("local_variable") && TargetOperation != TEXT("instance_variable") &&
				TargetOperation != TEXT("EX_LocalVariable") && TargetOperation != TEXT("EX_InstanceVariable"))
			{
				Error = FString::Printf(TEXT("EX_BindDelegate target '%s' has no exact assignable local or member binding."), *TargetOperation);
				return false;
			}

			// UE4.27's CreateDelegate node compiles to EX_BindDelegate for its delegate
			// output. A source EX_BindDelegate writes that value into its serialized
			// delegate target, so represent the same operation as CreateDelegate plus
			// an exact variable assignment statement.
			TSharedPtr<FJsonObject> Assignment = MakeShared<FJsonObject>();
			Assignment->SetStringField(TEXT("op"), TEXT("assign_delegate"));
			Assignment->SetStringField(TEXT("source_opcode"), TEXT("EX_BindDelegate"));
			Assignment->SetObjectField(TEXT("target"), DelegateTarget);
			Assignment->SetObjectField(TEXT("value"), Expr);
			return EmitAssignment(Assignment, Context, Statement, Error);
		}

		bool BuildLocalReference(FEmitContext& Context, const FString& Name, FMemberReference& OutReference, FString& Error)
		{
			if (Name.IsEmpty() || Context.Entry == nullptr)
			{
				Error = TEXT("A local variable expression is missing its exact name or function entry.");
				return false;
			}
			for (FBPVariableDescription& Local : Context.Entry->LocalVariables)
			{
				if (Local.VarName.ToString() == Name)
				{
					Local.PropertyFlags |= CPF_BlueprintVisible;
					OutReference.SetLocalMember(Local.VarName, Context.Graph->GetName(), Local.VarGuid);
					return true;
				}
			}
			FBPVariableDescription NewLocal;
			NewLocal.VarName = FName(*Name);
			NewLocal.VarGuid = FGuid::NewGuid();
			NewLocal.VarType.PinCategory = UEdGraphSchema_K2::PC_Object;
			NewLocal.VarType.PinSubCategoryObject = UObject::StaticClass();
			NewLocal.PropertyFlags |= CPF_BlueprintVisible;
			Context.Entry->LocalVariables.Add(NewLocal);
			OutReference.SetLocalMember(NewLocal.VarName, Context.Graph->GetName(), NewLocal.VarGuid);
			UE_LOG(LogTemp, Warning, TEXT("Local '%s' was missing from Entry.LocalVariables; created on demand."), *Name);
			return true;
		}

		UK2Node_TemporaryVariable* FindOrCreateTemporaryLocal(FEmitContext& Context, const FString& Name, FString& Error)
		{
			if (Name.IsEmpty() || Context.TemporaryLocalTypes == nullptr)
			{
				Error = TEXT("EventGraph local use has no source name or exact pin-type map.");
				return nullptr;
			}
			UK2Node_TemporaryVariable* Temp = Context.TemporaryLocals.FindRef(Name);
			if (Temp != nullptr)
			{
				Temp->bIsPersistent = Temp->bIsPersistent || Context.PersistentLocals.Contains(Name);
				return Temp;
			}
			const FEdGraphPinType* PinType = Context.TemporaryLocalTypes->Find(FName(*Name));
			if (PinType == nullptr)
			{
				Error = FString::Printf(TEXT("EventGraph local '%s' has no exact source pin type."), *Name);
				return nullptr;
			}
			Temp = AddNode<UK2Node_TemporaryVariable>(Context);
			Temp->VariableType = *PinType;
			Temp->bIsPersistent = Context.PersistentLocals.Contains(Name);
			Temp->AllocateDefaultPins();
			Context.TemporaryLocals.Add(Name, Temp);
			return Temp;
		}

		bool HasCsvToken(const FString& Text, const FString& Token);

		bool IsExactFunctionOutputParameter(const FEmitContext& Context, const FString& Name,
			bool& bOutIsOutputParameter, bool& bOutIsReferenceParameter, FString& Error,
			bool* bOutIsConstParameter = nullptr)
		{
			bOutIsOutputParameter = false;
			bOutIsReferenceParameter = false;
			if (bOutIsConstParameter != nullptr) *bOutIsConstParameter = false;
			if (!Context.FunctionDescriptor.IsValid() || Name.IsEmpty()) return true;

			int32 MatchCount = 0;
			for (const TSharedPtr<FJsonValue>& Value : ArrayFieldAny(Context.FunctionDescriptor, { TEXT("params") }))
			{
				TSharedPtr<FJsonObject> Param;
				FString ParamName;
				if (!TryObjectValue(Value, Param) || !TryString(Param, TEXT("name"), ParamName) || ParamName != Name) continue;
				++MatchCount;

				FString Flags;
				FString Direction;
				if (!TryString(Param, TEXT("flags"), Flags))
				{
					Error = FString::Printf(TEXT("Exact source parameter '%s.%s' has no property flags."), *Context.FunctionName, *Name);
					return false;
				}
				const bool bHasOutFlag = HasCsvToken(Flags, TEXT("CPF_OutParm")) || HasCsvToken(Flags, TEXT("CPF_ReturnParm"));
				const bool bHasParmFlag = HasCsvToken(Flags, TEXT("CPF_Parm"));
				const bool bHasReferenceFlag = HasCsvToken(Flags, TEXT("CPF_ReferenceParm"));
				const bool bHasConstFlag = HasCsvToken(Flags, TEXT("CPF_ConstParm"));
				const bool bHasDirection = TryString(Param, TEXT("direction"), Direction);
				const bool bOutputDirection = bHasDirection &&
					(Direction == TEXT("output") || Direction == TEXT("out") || Direction == TEXT("return"));
                // UE4.27 exposes OutParm|ReferenceParm on FunctionEntry too
                // (UK2Node::CreatePinsForFunctionEntryExit), including const refs.
                const bool bReferenceInput = bHasDirection && Direction == TEXT("input") && bHasOutFlag && bHasReferenceFlag &&
                    !HasCsvToken(Flags, TEXT("CPF_ReturnParm"));
                if (!bHasParmFlag || (bHasDirection && bHasOutFlag != bOutputDirection && !bReferenceInput))
				{
					Error = FString::Printf(TEXT("Exact source parameter '%s.%s' has conflicting direction and CPF_Parm/CPF_OutParm flags."),
						*Context.FunctionName, *Name);
					return false;
				}
				bOutIsOutputParameter = bHasOutFlag;
				bOutIsReferenceParameter = bHasReferenceFlag;
				if (bOutIsConstParameter != nullptr) *bOutIsConstParameter = bHasConstFlag;
			}
			if (MatchCount > 1)
			{
				Error = FString::Printf(TEXT("Function '%s' repeats source parameter '%s'; output direction is ambiguous."),
					*Context.FunctionName, *Name);
				return false;
			}
			return true;
		}

		UK2Node_TemporaryVariable* FindOrCreateFunctionOutputTemporary(FEmitContext& Context,
			const FString& Name, FString& Error)
		{
			if (Context.Result == nullptr || Name.IsEmpty())
			{
				Error = FString::Printf(TEXT("Source output parameter '%s' has no exact FunctionResult storage pin."), *Name);
				return nullptr;
			}
			if (UK2Node_TemporaryVariable* Existing = Context.FunctionOutputTemporaries.FindRef(Name)) return Existing;

			UEdGraphPin* ResultPin = Context.Result->FindPin(FName(*Name), EGPD_Input);
			if (ResultPin == nullptr || ResultPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec)
			{
				Error = FString::Printf(TEXT("Source output parameter '%s.%s' has no exact typed FunctionResult input pin."),
					*Context.FunctionName, *Name);
				return nullptr;
			}
			UK2Node_TemporaryVariable* Temporary = AddNode<UK2Node_TemporaryVariable>(Context);
			Temporary->VariableType = ResultPin->PinType;
			Temporary->AllocateDefaultPins();
			if (Temporary->GetVariablePin() == nullptr)
			{
				Error = FString::Printf(TEXT("Typed output storage for '%s.%s' did not allocate its value pin."),
					*Context.FunctionName, *Name);
				return nullptr;
			}
			Context.FunctionOutputTemporaries.Add(Name, Temporary);
			return Temporary;
		}

		bool EmitLocalGet(const FString& Name, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			if (UEdGraphPin** Alias = Context.ValueAliases.Find(Name))
			{
				OutPin = *Alias;
				return true;
			}
			if (UK2Node_TemporaryVariable* const* OutputTemporary = Context.FunctionOutputTemporaries.Find(Name))
			{
				OutPin = (*OutputTemporary)->GetVariablePin();
				if (OutPin == nullptr)
				{
					Error = FString::Printf(TEXT("Source output parameter '%s.%s' has no typed temporary value pin."),
						*Context.FunctionName, *Name);
					return false;
				}
				Context.Report->RecordEmitted(TEXT("function_output_read"));
				return true;
			}
			bool bIsOutputParameter = false;
			bool bIsReferenceParameter = false;
			if (!IsExactFunctionOutputParameter(Context, Name, bIsOutputParameter, bIsReferenceParameter, Error)) return false;
			if (bIsOutputParameter && !bIsReferenceParameter)
			{
				UK2Node_TemporaryVariable* Temporary = FindOrCreateFunctionOutputTemporary(Context, Name, Error);
				if (Temporary == nullptr) return false;
				OutPin = Temporary->GetVariablePin();
				if (OutPin == nullptr)
				{
					Error = FString::Printf(TEXT("Source output parameter '%s.%s' has no typed temporary value pin."),
						*Context.FunctionName, *Name);
					return false;
				}
				Context.Report->RecordEmitted(TEXT("function_output_read"));
				return true;
			}
			if (Context.Entry != nullptr)
			{
				if (UEdGraphPin* Parameter = Context.Entry->FindPin(FName(*Name), EGPD_Output))
				{
					OutPin = Parameter;
					return true;
				}
			}
			if (bIsOutputParameter && bIsReferenceParameter)
			{
				Error = FString::Printf(TEXT("CPF_ReferenceParm '%s.%s' has no exact function-entry pin for a by-reference read."),
					*Context.FunctionName, *Name);
				return false;
			}
			if (Context.TemporaryLocalTypes != nullptr)
			{
				UK2Node_TemporaryVariable* Temp = FindOrCreateTemporaryLocal(Context, Name, Error);
				if (Temp == nullptr) return false;
				OutPin = Temp->GetVariablePin();
				if (OutPin == nullptr)
				{
					Error = FString::Printf(TEXT("EventGraph temporary local '%s' has no value pin."), *Name);
					return false;
				}
				Context.Report->RecordEmitted(TEXT("event_graph_local_read"));
				return true;
			}
			FMemberReference Reference;
			if (!BuildLocalReference(Context, Name, Reference, Error)) return false;
			UK2Node_VariableGet* GetNode = AddNode<UK2Node_VariableGet>(Context);
			GetNode->VariableReference = Reference;
			GetNode->AllocateDefaultPins();
			OutPin = GetNode->FindPin(FName(*Name), EGPD_Output);
			if (OutPin == nullptr)
			{
				Error = FString::Printf(TEXT("Local getter '%s' has no exact value pin."), *Name);
				return false;
			}
			Context.Report->RecordEmitted(TEXT("local_read"));
			return true;
		}

		UClass* ExpressionBaseClass(const TSharedPtr<FJsonObject>& BaseJson, UEdGraphPin* BasePin, FEmitContext& Context)
		{
			if (BasePin != nullptr)
			{
				if (UClass* const* SourceClass = Context.SourceContextClasses.Find(BasePin)) return *SourceClass;
				return Cast<UClass>(BasePin->PinType.PinSubCategoryObject.Get());
			}
			if (GetOperation(BaseJson) == TEXT("self"))
			{
				return Context.Blueprint->GeneratedClass ? Context.Blueprint->GeneratedClass : Context.Blueprint->SkeletonGeneratedClass;
			}
			return nullptr;
		}

		bool EmitMemberGet(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			TSharedPtr<FJsonObject> BaseJson = ChildObjectAny(Expr, { TEXT("base"), TEXT("object"), TEXT("ObjectExpression") });
			TSharedPtr<FJsonObject> ResolvedBase;
			if (BaseJson.IsValid() && !ResolveExpressionReference(BaseJson, Context, ResolvedBase, Error)) return false;
			if (ResolvedBase.IsValid()) BaseJson = ResolvedBase;
			const FString Name = GetNodeLabel(Expr);
			if (!BaseJson.IsValid() && GetOpcodeFamily(Expr) == TEXT("EX_InstanceVariable"))
			{
				BaseJson = MakeShared<FJsonObject>();
				BaseJson->SetStringField(TEXT("op"), TEXT("self"));
				BaseJson->SetStringField(TEXT("source_opcode"), TEXT("EX_Self"));
			}
			if (!BaseJson.IsValid() || Name.IsEmpty())
			{
				Error = TEXT("A property read lacks its exact base expression or field name.");
				return false;
			}
			UEdGraphPin* BasePin = nullptr;
			if (GetOperation(BaseJson) != TEXT("self") && !EmitExpression(BaseJson, Context, BasePin, Error)) return false;
			UClass* BaseClass = ExpressionBaseClass(BaseJson, BasePin, Context);
			const FString ExpectedOwnerPath = ExactOwnerPath(Expr);
			FProperty* Property = FindProperty(BaseClass, Name, ExpectedOwnerPath, Error);
			if (Property == nullptr)
			{
				return false;
			}
			UK2Node_VariableGet* GetNode = AddNode<UK2Node_VariableGet>(Context);
			const bool bSelfContext = GetOperation(BaseJson) == TEXT("self");
			GetNode->SetFromProperty(Property, bSelfContext, Property->GetOwnerClass());
            GetNode->VariableReference = FMemberReference();
            if (bSelfContext) GetNode->VariableReference.SetSelfMember(Property->GetFName());
            if (!bSelfContext)
            {
                // Reconstructed Blueprint GUIDs are editor-generated, whereas
                // cooked field paths identify the exact member by name. Avoid
                // resolving a stale GUID through a reinstanced class here.
                GetNode->VariableReference.SetExternalMember(Property->GetFName(), Property->GetOwnerClass());
            }
			GetNode->AllocateDefaultPins();
			if (!bSelfContext)
			{
				UEdGraphPin* SelfPin = GetNode->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input);
				if (SelfPin == nullptr || BasePin == nullptr || !Connect(BasePin, SelfPin, Error))
				{
                    if (Error.IsEmpty()) Error = FString::Printf(TEXT("Property getter '%s' has no exact object-context pins (sourceProperty=%s owner=%s variable=%s parent=%s resolved=%s valuePin=%d basePin=%d selfPin=%d)."),
                        *Name, *Property->GetPathName(), *GetPathNameSafe(Property->GetOwnerClass()),
                        *GetNode->GetVarName().ToString(), *GetPathNameSafe(GetNode->VariableReference.GetMemberParentClass()),
                        GetNode->GetPropertyForVariable() ? *GetNode->GetPropertyForVariable()->GetPathName() : TEXT("<none>"),
                        GetNode->FindPin(FName(*Name), EGPD_Output) ? 1 : 0, BasePin ? 1 : 0, SelfPin ? 1 : 0);
					return false;
				}
			}
			OutPin = GetNode->FindPin(FName(*Name), EGPD_Output);
			if (OutPin == nullptr)
			{
                Error = FString::Printf(TEXT("Property getter '%s' did not expose its exact output pin (sourceProperty=%s owner=%s variable=%s resolved=%s selfContext=%d)."),
                    *Name, *Property->GetPathName(), *GetPathNameSafe(Property->GetOwnerClass()), *GetNode->GetVarName().ToString(),
                    GetNode->GetPropertyForVariable() ? *GetNode->GetPropertyForVariable()->GetPathName() : TEXT("<none>"), bSelfContext ? 1 : 0);
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return true;
		}

		bool EmitStructBreak(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			TSharedPtr<FJsonObject> BaseJson = ChildObjectAny(Expr, { TEXT("base"), TEXT("expression"), TEXT("value"), TEXT("StructExpression") });
			TSharedPtr<FJsonObject> ResolvedBase;
			if (BaseJson.IsValid() && !ResolveExpressionReference(BaseJson, Context, ResolvedBase, Error)) return false;
			if (ResolvedBase.IsValid()) BaseJson = ResolvedBase;
			const FString Name = GetNodeLabel(Expr);
			if (!BaseJson.IsValid() || Name.IsEmpty())
			{
				Error = TEXT("A struct-member read lacks its exact base expression or member name.");
				return false;
			}
			UEdGraphPin* BasePin = nullptr;
			if (!EmitExpression(BaseJson, Context, BasePin, Error)) return false;
			UScriptStruct* StructType = Cast<UScriptStruct>(BasePin->PinType.PinSubCategoryObject.Get());
			if (StructType == nullptr)
			{
				Error = TEXT("A struct-member read has no resolved UScriptStruct on its source pin.");
				return false;
			}
			UK2Node_BreakStruct* BreakNode = AddNode<UK2Node_BreakStruct>(Context);
			BreakNode->StructType = StructType;
			BreakNode->AllocateDefaultPins();
			UEdGraphPin* Input = BreakNode->FindPin(StructType->GetFName(), EGPD_Input);
			if (!Connect(BasePin, Input, Error)) return false;
			OutPin = BreakNode->FindPin(FName(*Name), EGPD_Output);
			if (OutPin == nullptr)
			{
				Error = FString::Printf(TEXT("Struct member '%s' is not an exact output pin on '%s'."), *Name, *StructType->GetPathName());
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return true;
		}

		bool EmitDynamicCast(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			FString ClassPath = StringFieldAny(Expr, { TEXT("classPath"), TEXT("targetClassPath"), TEXT("class_path") });
			if (ClassPath.IsEmpty()) ClassPath = ExactObjectPath(Expr);
			if (ClassPath.IsEmpty())
			{
				const TSharedPtr<FJsonObject> References = ChildObject(Expr, TEXT("references"));
				const TSharedPtr<FJsonObject> ClassReference = ChildObjectAny(References, { TEXT("ClassPtr"), TEXT("Class") });
				ClassPath = StringFieldAny(ClassReference, { TEXT("object_path"), TEXT("path") });
			}
			const TSharedPtr<FJsonObject> TargetJson = ChildObjectAny(Expr, { TEXT("target"), TEXT("Target"), TEXT("expression"), TEXT("value"), TEXT("ObjectTerm") });
			if (ClassPath.IsEmpty() || !TargetJson.IsValid())
			{
				Error = TEXT("A dynamic cast requires exact source target-class identity and an input expression.");
				return false;
			}
			UClass* TargetClass = ResolveClass(ClassPath, *Context.BlueprintsByClassPath);
			if (TargetClass == nullptr || TargetClass->GetPathName() != ClassPath)
			{
				Error = FString::Printf(TEXT("Dynamic-cast class '%s' did not resolve exactly."), *ClassPath);
				return false;
			}
			UEdGraphPin* Source = nullptr;
			if (!EmitExpression(TargetJson, Context, Source, Error)) return false;
			UK2Node_DynamicCast* CastNode = AddNode<UK2Node_DynamicCast>(Context);
			CastNode->TargetType = TargetClass;
			CastNode->AllocateDefaultPins();
			CastNode->SetPurity(true);
			if (!Connect(Source, CastNode->GetCastSourcePin(), Error)) return false;
			OutPin = CastNode->GetCastResultPin();
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		bool EmitMetaCast(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			FString MetaClassPath = StringFieldAny(Expr, { TEXT("metaClassPath"), TEXT("classPath"), TEXT("meta_class_path") });
			if (MetaClassPath.IsEmpty()) MetaClassPath = ExactObjectPath(Expr);
			if (MetaClassPath.IsEmpty())
			{
				const TSharedPtr<FJsonObject> References = ChildObject(Expr, TEXT("references"));
				const TSharedPtr<FJsonObject> MetaClassReference = ChildObjectAny(References, { TEXT("MetaClass"), TEXT("ClassPtr"), TEXT("Class") });
				MetaClassPath = StringFieldAny(MetaClassReference, { TEXT("object_path"), TEXT("path") });
			}
			const TSharedPtr<FJsonObject> Castee = ChildObjectAny(Expr, { TEXT("Castee"), TEXT("Target"), TEXT("ObjectTerm"), TEXT("expression"), TEXT("value") });
			if (MetaClassPath.IsEmpty() || !Castee.IsValid())
			{
				Error = TEXT("EX_MetaCast lacks exact MetaClass identity or Castee expression.");
				return false;
			}
			UClass* MetaClass = ResolveClass(MetaClassPath, *Context.BlueprintsByClassPath);
			if (MetaClass == nullptr || MetaClass->GetPathName() != MetaClassPath || MetaClass->HasAnyClassFlags(CLASS_Interface))
			{
				Error = FString::Printf(TEXT("EX_MetaCast target '%s' did not resolve to an exact non-interface UClass."), *MetaClassPath);
				return false;
			}
			UEdGraphPin* Source = nullptr;
			if (!EmitExpression(Castee, Context, Source, Error)) return false;
			UK2Node_ClassDynamicCast* CastNode = AddNode<UK2Node_ClassDynamicCast>(Context);
			CastNode->TargetType = MetaClass;
			CastNode->AllocateDefaultPins();
			CastNode->SetPurity(true);
			if (!Connect(Source, CastNode->GetCastSourcePin(), Error)) return false;
			OutPin = CastNode->GetCastResultPin();
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		bool EmitClassDefaultVariable(const TSharedPtr<FJsonObject>& ClassContext, const TSharedPtr<FJsonObject>& DefaultVariable,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const TSharedPtr<FJsonObject> ClassExpression = ChildObjectAny(ClassContext, { TEXT("ObjectExpression") });
			const FString PropertyName = GetNodeLabel(DefaultVariable);
			const FString ExpectedOwnerPath = ExactOwnerPath(DefaultVariable);
			if (!ClassExpression.IsValid() || PropertyName.IsEmpty() || ExpectedOwnerPath.IsEmpty())
			{
				Error = TEXT("EX_ClassContext/EX_DefaultVariable lacks exact class, property name, or reflected owner provenance.");
				return false;
			}

			UEdGraphPin* ClassValue = nullptr;
			if (!EmitExpression(ClassExpression, Context, ClassValue, Error)) return false;
			if (ClassValue == nullptr || ClassValue->PinType.PinCategory != UEdGraphSchema_K2::PC_Class)
			{
				Error = TEXT("EX_DefaultVariable class context did not lower to a typed UE4.27 class-reference pin.");
				return false;
			}
			UClass* ClassType = Cast<UClass>(ClassValue->PinType.PinSubCategoryObject.Get());
			if (ClassType == nullptr)
			{
				Error = TEXT("EX_DefaultVariable class-reference pin has no exact target UClass metadata.");
				return false;
			}
			FProperty* Property = FindProperty(ClassType, PropertyName, ExpectedOwnerPath, Error);
			if (Property == nullptr) return false;
			if (!Property->HasAnyPropertyFlags(CPF_BlueprintVisible))
			{
				Error = FString::Printf(TEXT("EX_DefaultVariable property '%s.%s' cannot be represented by the UE4.27 Get Class Defaults node because it is not BlueprintVisible."),
					*ClassType->GetPathName(), *PropertyName);
				return false;
			}

			UK2Node_GetClassDefaults* DefaultsNode = AddNode<UK2Node_GetClassDefaults>(Context);
			DefaultsNode->AllocateDefaultPins();
			UEdGraphPin* ClassInput = DefaultsNode->FindClassPin();
			if (ClassInput == nullptr || !Connect(ClassValue, ClassInput, Error))
			{
				if (Error.IsEmpty()) Error = TEXT("UE4.27 Get Class Defaults node has no compatible class input pin.");
				return false;
			}
			OutPin = DefaultsNode->FindPin(FName(*PropertyName), EGPD_Output);
			if (OutPin == nullptr)
			{
				Error = FString::Printf(TEXT("UE4.27 Get Class Defaults node did not expose the exact source property '%s'."), *PropertyName);
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(DefaultVariable));
			Context.Report->RecordEmitted(GetOpcodeFamily(ClassContext));
			return true;
		}

		bool EmitInterfaceToObject(const TSharedPtr<FJsonObject>& Expr, const TSharedPtr<FJsonObject>& InterfaceExpression,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			if (!InterfaceExpression.IsValid())
			{
				Error = TEXT("EX_InterfaceContext lacks its exact interface expression.");
				return false;
			}
			UFunction* Function = UKismetSystemLibrary::StaticClass()->FindFunctionByName(TEXT("Conv_InterfaceToObject"));
			if (Function == nullptr || Function->GetName() != TEXT("Conv_InterfaceToObject"))
			{
				Error = TEXT("UE4.27 UKismetSystemLibrary.Conv_InterfaceToObject is unavailable.");
				return false;
			}
			UK2Node_CallFunction* ConvertNode = AddNode<UK2Node_CallFunction>(Context);
			ConvertNode->SetFromFunction(Function);
			ConvertNode->FunctionReference.SetExternalMember(Function->GetFName(), UKismetSystemLibrary::StaticClass());
			ConvertNode->AllocateDefaultPins();
			UEdGraphPin* InterfaceInput = ConvertNode->FindPin(FName(TEXT("Interface")), EGPD_Input);
			UEdGraphPin* Source = nullptr;
			if (InterfaceInput == nullptr || !EmitExpression(InterfaceExpression, Context, Source, Error) || !Connect(Source, InterfaceInput, Error))
			{
				if (Error.IsEmpty()) Error = TEXT("The interface-to-object conversion has no exact UE4.27 Interface input pin.");
				return false;
			}
			OutPin = ConvertNode->GetReturnValuePin();
			if (OutPin == nullptr)
			{
				Error = TEXT("UE4.27 interface-to-object conversion has no reflected return pin.");
				return false;
			}
			if (Source != nullptr && Source->PinType.PinCategory == UEdGraphSchema_K2::PC_Interface)
			{
				if (UClass* InterfaceClass = Cast<UClass>(Source->PinType.PinSubCategoryObject.Get()))
					Context.SourceContextClasses.Add(OutPin, InterfaceClass);
			}
			return true;
		}

		bool EmitPrimitiveCast(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const FString ConversionType = StringFieldAny(Expr, { TEXT("ConversionType"), TEXT("conversionType"), TEXT("conversion_type") });
			TSharedPtr<FJsonObject> Target = ChildObjectAny(Expr, { TEXT("Target"), TEXT("target"), TEXT("expression"), TEXT("value") });
			if (ConversionType.IsEmpty() || !Target.IsValid())
			{
				Error = TEXT("EX_PrimitiveCast lacks its exact ConversionType or Target expression.");
				return false;
			}
			UEdGraphPin* ObjectValue = nullptr;
			if (ConversionType == TEXT("InterfaceToBool"))
			{
				if (!EmitInterfaceToObject(Expr, Target, Context, ObjectValue, Error)) return false;
			}
			else if (ConversionType == TEXT("ObjectToBool"))
			{
				if (!EmitExpression(Target, Context, ObjectValue, Error)) return false;
			}
			else
			{
				Error = FString::Printf(TEXT("EX_PrimitiveCast conversion '%s' has no confirmed generic UE4.27 lowering."), *ConversionType);
				Context.Report->RecordUnsupported(GetOpcodeFamily(Expr), FString::Printf(TEXT("conversion type %s"), *ConversionType));
				return false;
			}

			UFunction* Function = UKismetMathLibrary::StaticClass()->FindFunctionByName(TEXT("NotEqual_ObjectObject"));
			if (Function == nullptr || Function->GetName() != TEXT("NotEqual_ObjectObject"))
			{
				Error = TEXT("UE4.27 UKismetMathLibrary.NotEqual_ObjectObject is unavailable.");
				return false;
			}
			UK2Node_CallFunction* CompareNode = AddNode<UK2Node_CallFunction>(Context);
			CompareNode->SetFromFunction(Function);
			CompareNode->FunctionReference.SetExternalMember(Function->GetFName(), UKismetMathLibrary::StaticClass());
			CompareNode->AllocateDefaultPins();
			UEdGraphPin* A = CompareNode->FindPin(FName(TEXT("A")), EGPD_Input);
			UEdGraphPin* B = CompareNode->FindPin(FName(TEXT("B")), EGPD_Input);
			if (A == nullptr || B == nullptr || !Connect(ObjectValue, A, Error)) return false;

			UK2Node_Literal* NullNode = AddNode<UK2Node_Literal>(Context);
			NullNode->AllocateDefaultPins();
			UEdGraphPin* NullPin = NullNode->GetValuePin();
			if (NullPin == nullptr)
			{
				Error = TEXT("UE4.27 did not allocate the null-object cast operand pin.");
				return false;
			}
			NullPin->PinType = A->PinType;
			NullPin->DefaultObject = nullptr;
			NullPin->DefaultValue = TEXT("None");
			if (!Connect(NullPin, B, Error)) return false;
			OutPin = CompareNode->GetReturnValuePin();
			if (OutPin == nullptr)
			{
				Error = TEXT("UE4.27 object equality node has no reflected Boolean return pin.");
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return true;
		}

		bool EmitObjectLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const FString ObjectPath = ExactObjectPath(Expr);
			UObject* Object = ObjectPath.IsEmpty() ? nullptr : LoadObject<UObject>(nullptr, *ObjectPath);
			if (Object != nullptr && Object->GetPathName() != ObjectPath) Object = nullptr;
			UK2Node_Literal* LiteralNode = AddNode<UK2Node_Literal>(Context);
			if (Object != nullptr)
			{
				LiteralNode->SetObjectRef(Object);
				LiteralNode->AllocateDefaultPins();
				OutPin = LiteralNode->GetValuePin();
			}
			else
			{
				const FString ClassPath = ExactObjectClassPath(Expr);
				UClass* SourceClass = ClassPath.IsEmpty() ? nullptr : ResolveClass(ClassPath, *Context.BlueprintsByClassPath);
				if (ObjectPath.IsEmpty() || SourceClass == nullptr || SourceClass->GetPathName() != ClassPath)
				{
					Error = FString::Printf(TEXT("Exact source object constant '%s' did not resolve, and no exact loadable source class is available for a typed null (class '%s')."),
						*ObjectPath, *ClassPath);
					return false;
				}
				LiteralNode->AllocateDefaultPins();
				OutPin = LiteralNode->GetValuePin();
				if (OutPin == nullptr)
				{
					Error = TEXT("UE4.27 did not allocate the exact typed object-constant pin.");
					return false;
				}
				OutPin->PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
				OutPin->PinType.PinSubCategory = NAME_None;
				OutPin->PinType.PinSubCategoryObject = SourceClass;
				OutPin->DefaultObject = nullptr;
				OutPin->DefaultValue = TEXT("None");
				LiteralNode->NodeComment = TEXT("VotVAssetTools.UnresolvedObjectConst:") + ObjectPath;
                VotVImportDiagnostics::AddCurrent(TEXT("object_reference"), FString::Printf(
                    TEXT("Source object constant '%s' is unresolved; typed null retained and source data remains partial."), *ObjectPath));
				UE_LOG(LogTemp, Warning, TEXT("Exact source object constant '%s' did not resolve; emitted a typed null of exact source class '%s'. The source reference remains unresolved."),
					*ObjectPath, *ClassPath);
			}
			if (OutPin == nullptr)
			{
				Error = TEXT("UE4.27 did not allocate the object-constant output pin.");
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return true;
		}

		bool EmitEnumLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const FString EnumPath = StringFieldAny(Expr, { TEXT("enumPath"), TEXT("enum_path"), TEXT("typePath") });
			const FString EnumValue = StringFieldAny(Expr, { TEXT("value"), TEXT("enumValue"), TEXT("name") });
			UEnum* Enum = EnumPath.IsEmpty() ? nullptr : LoadObject<UEnum>(nullptr, *EnumPath);
			if (Enum == nullptr || Enum->GetPathName() != EnumPath || EnumValue.IsEmpty() || Enum->GetIndexByName(*EnumValue) == INDEX_NONE)
			{
				Error = FString::Printf(TEXT("Enum constant '%s' lacks an exact enum path and declared value name."), *EnumValue);
				return false;
			}
			UK2Node_EnumLiteral* LiteralNode = AddNode<UK2Node_EnumLiteral>(Context);
			LiteralNode->Enum = Enum;
			LiteralNode->AllocateDefaultPins();
			UEdGraphPin* Input = LiteralNode->FindPin(UK2Node_EnumLiteral::GetEnumInputPinName(), EGPD_Input);
			if (Input == nullptr)
			{
				Error = TEXT("UE4.27 enum literal did not allocate its enum input pin.");
				return false;
			}
			Input->DefaultValue = EnumValue;
			OutPin = LiteralNode->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output);
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		bool EmitPrimitiveLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			TSharedPtr<FJsonObject> Literal = ChildObject(Expr, TEXT("literal"));
			FString TypeName = StringFieldAny(Literal, { TEXT("type") });
			if (TypeName.IsEmpty()) TypeName = StringFieldAny(Expr, { TEXT("type"), TEXT("literalType"), TEXT("propertyType"), TEXT("typeName") });
			FString Value;
			bool bHasExactScalarValue = false;
			const FString Opcode = GetOpcodeFamily(Expr);
			const TSharedPtr<FJsonObject> Fields = ChildObject(Expr, TEXT("source_fields"));
			if (Literal.IsValid())
			{
				const TSharedPtr<FJsonValue>* LiteralValue = Literal->Values.Find(TEXT("value"));
				if (LiteralValue != nullptr && LiteralValue->IsValid() && (*LiteralValue)->Type != EJson::Object)
				{
					bHasExactScalarValue = TryStringValue(*LiteralValue, Value);
				}
			}
			for (const FString& Key : { TEXT("literal"), TEXT("Value"), TEXT("value"), TEXT("Text") })
			{
				if (bHasExactScalarValue) break;
				if (Key == TEXT("literal") && Literal.IsValid()) continue;
				const TSharedPtr<FJsonValue>* Scalar = Expr.IsValid() ? Expr->Values.Find(Key) : nullptr;
				if (Scalar == nullptr && Fields.IsValid()) Scalar = Fields->Values.Find(Key);
				if (Scalar != nullptr && TryStringValue(*Scalar, Value))
				{
					bHasExactScalarValue = true;
					break;
				}
			}
			if (TypeName.IsEmpty())
			{
				if (Opcode == TEXT("EX_IntConst") || Opcode == TEXT("EX_IntConstByte") || Opcode == TEXT("EX_IntZero") || Opcode == TEXT("EX_IntOne")) TypeName = TEXT("int");
                else if (Opcode == TEXT("EX_Int64Const")) TypeName = TEXT("int64");
                else if (Opcode == TEXT("EX_FloatConst")) TypeName = TEXT("float");
				else if (Opcode == TEXT("EX_True") || Opcode == TEXT("EX_False")) TypeName = TEXT("bool");
				else if (Opcode == TEXT("EX_ByteConst")) TypeName = TEXT("byte");
				else if (Opcode == TEXT("EX_NameConst")) TypeName = TEXT("name");
				else if (Opcode == TEXT("EX_StringConst") || Opcode == TEXT("EX_UnicodeStringConst")) TypeName = TEXT("string");
				else if (Opcode == TEXT("EX_TextConst")) TypeName = TEXT("text");
			}
			TypeName = TypeName.ToLower();
            if (TypeName == TEXT("int64") || TypeName == TEXT("int64property") || TypeName == TEXT("ex_int64const"))
            {
                int64 Integer = 0;
                if (!bHasExactScalarValue || !LexTryParseString(Integer, *Value))
                {
                    Error = TEXT("EX_Int64Const has no exact signed 64-bit scalar value.");
                    return false;
                }
                // UE4.27 has no MakeLiteralInt64. A stock Select with two
                // identical typed defaults carries the literal without narrowing.
                UK2Node_Select* Constant = AddNode<UK2Node_Select>(Context);
                Constant->AllocateDefaultPins();
                Constant->GetIndexPin()->PinType.PinCategory = UEdGraphSchema_K2::PC_Int;
                Constant->PinTypeChanged(Constant->GetIndexPin());
                OutPin = Constant->GetReturnValuePin();
                OutPin->PinType.PinCategory = UEdGraphSchema_K2::PC_Int64;
                Constant->PinTypeChanged(OutPin);
                TArray<UEdGraphPin*> Options;
                Constant->GetOptionPins(Options);
                if (Options.Num() != 2) { Error = TEXT("Int64 literal Select did not allocate two typed options."); return false; }
                for (UEdGraphPin* Option : Options) Option->DefaultValue = LexToString(Integer);
                Constant->GetIndexPin()->DefaultValue = TEXT("0");
                Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
                return true;
            }
			if (Opcode == TEXT("EX_IntZero")) { Value = TEXT("0"); bHasExactScalarValue = true; }
			else if (Opcode == TEXT("EX_IntOne")) { Value = TEXT("1"); bHasExactScalarValue = true; }
			else if (Opcode == TEXT("EX_True")) { Value = TEXT("true"); bHasExactScalarValue = true; }
			else if (Opcode == TEXT("EX_False")) { Value = TEXT("false"); bHasExactScalarValue = true; }
			if (TypeName.IsEmpty() || !bHasExactScalarValue)
			{
				Error = FString::Printf(TEXT("Primitive literal opcode '%s' lacks an exact reflected type or scalar field."), *Opcode);
				return false;
			}
			const bool bIntegerType = TypeName == TEXT("int") || TypeName == TEXT("intproperty") ||
				TypeName == TEXT("ex_intconst") || TypeName == TEXT("ex_intconstbyte");
			const bool bFloatType = TypeName == TEXT("float") || TypeName == TEXT("floatproperty") || TypeName == TEXT("ex_floatconst");
			const bool bByteType = TypeName == TEXT("byte") || TypeName == TEXT("byteproperty") || TypeName == TEXT("ex_byteconst");
			const bool bBooleanType = TypeName == TEXT("bool") || TypeName == TEXT("boolean") ||
				TypeName == TEXT("boolproperty") || TypeName == TEXT("ex_true") || TypeName == TEXT("ex_false");
			const bool bStringLikeType = TypeName == TEXT("string") || TypeName == TEXT("strproperty") ||
				TypeName == TEXT("unicodestring") || TypeName == TEXT("ex_stringconst") || TypeName == TEXT("ex_unicodestringconst") ||
				TypeName == TEXT("text") || TypeName == TEXT("textproperty") ||
				TypeName == TEXT("name") || TypeName == TEXT("nameproperty") || TypeName == TEXT("ex_nameconst");
			bool bScalarMatchesType = bStringLikeType;
			if (bIntegerType)
			{
				int64 ParsedValue = 0;
				bScalarMatchesType = !Value.IsEmpty() && LexTryParseString(ParsedValue, *Value) &&
					ParsedValue >= MIN_int32 && ParsedValue <= MAX_int32;
			}
			else if (bFloatType)
			{
				float ParsedValue = 0.0f;
				bScalarMatchesType = !Value.IsEmpty() && LexTryParseString(ParsedValue, *Value);
			}
			else if (bByteType)
			{
				int32 ParsedValue = 0;
				bScalarMatchesType = !Value.IsEmpty() && LexTryParseString(ParsedValue, *Value) && ParsedValue >= 0 && ParsedValue <= MAX_uint8;
			}
			else if (bBooleanType)
			{
				bScalarMatchesType = Value.Equals(TEXT("true"), ESearchCase::IgnoreCase) ||
					Value.Equals(TEXT("false"), ESearchCase::IgnoreCase) || Value == TEXT("0") || Value == TEXT("1");
			}
			if (!bScalarMatchesType)
			{
				Error = FString::Printf(TEXT("Primitive literal opcode '%s' has no scalar value valid for its exact reflected type '%s'."), *Opcode, *TypeName);
				return false;
			}
			FString NativeName;
			if (TypeName == TEXT("int") || TypeName == TEXT("intproperty") || TypeName == TEXT("ex_intconst") || TypeName == TEXT("ex_intconstbyte")) NativeName = TEXT("MakeLiteralInt");
			else if (TypeName == TEXT("float") || TypeName == TEXT("floatproperty") || TypeName == TEXT("ex_floatconst")) NativeName = TEXT("MakeLiteralFloat");
			else if (TypeName == TEXT("bool") || TypeName == TEXT("boolean") || TypeName == TEXT("boolproperty") || TypeName == TEXT("ex_true") || TypeName == TEXT("ex_false")) NativeName = TEXT("MakeLiteralBool");
			else if (TypeName == TEXT("name") || TypeName == TEXT("nameproperty") || TypeName == TEXT("ex_nameconst")) NativeName = TEXT("MakeLiteralName");
			else if (TypeName == TEXT("string") || TypeName == TEXT("strproperty") || TypeName == TEXT("unicodestring") || TypeName == TEXT("ex_stringconst") || TypeName == TEXT("ex_unicodestringconst")) NativeName = TEXT("MakeLiteralString");
			else if (TypeName == TEXT("text") || TypeName == TEXT("textproperty")) NativeName = TEXT("MakeLiteralText");
			else if (TypeName == TEXT("byte") || TypeName == TEXT("byteproperty") || TypeName == TEXT("ex_byteconst")) NativeName = TEXT("MakeLiteralByte");
			else
			{
				Error = FString::Printf(TEXT("Primitive literal type '%s' has no confirmed UE4.27 native literal node."), *TypeName);
				return false;
			}
			UFunction* LiteralFunction = UKismetSystemLibrary::StaticClass()->FindFunctionByName(FName(*NativeName));
			if (LiteralFunction == nullptr)
			{
				Error = FString::Printf(TEXT("UE4.27 native literal function '%s' is unavailable."), *NativeName);
				return false;
			}
			UK2Node_CallFunction* LiteralNode = AddNode<UK2Node_CallFunction>(Context);
			LiteralNode->SetFromFunction(LiteralFunction);
			LiteralNode->AllocateDefaultPins();
			UEdGraphPin* ValuePin = LiteralNode->FindPin(TEXT("Value"), EGPD_Input);
			OutPin = LiteralNode->GetReturnValuePin();
			if (ValuePin == nullptr || OutPin == nullptr)
			{
				Error = FString::Printf(TEXT("Native literal function '%s' did not allocate its exact input/output pins."), *NativeName);
				return false;
			}
			ValuePin->DefaultValue = Value;
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return true;
		}

		bool ExtractTextStringValue(const TSharedPtr<FJsonValue>& Value, FEmitContext& Context,
			FString& OutString, FString& Error, int32 Depth = 0)
		{
			if (!Value.IsValid() || Depth > 8) return false;
			if (TryStringValue(Value, OutString)) return true;
			TSharedPtr<FJsonObject> Json;
			if (!TryObjectValue(Value, Json)) return false;
			FString ExpressionPointer;
			if (TryString(Json, TEXT("expressionRef"), ExpressionPointer))
			{
				TSharedPtr<FJsonValue> Resolved;
				return ResolveExpressionReferenceValue(Json, Context, Resolved, Error) &&
					ExtractTextStringValue(Resolved, Context, OutString, Error, Depth + 1);
			}
			TSharedPtr<FJsonObject> Literal = ChildObject(Json, TEXT("literal"));
			if (Literal.IsValid())
			{
				const TSharedPtr<FJsonValue>* LiteralValue = Literal->Values.Find(TEXT("value"));
				if (LiteralValue != nullptr && ExtractTextStringValue(*LiteralValue, Context, OutString, Error, Depth + 1)) return true;
			}
			TSharedPtr<FJsonObject> SourceFields = ChildObject(Json, TEXT("source_fields"));
			if (SourceFields.IsValid())
			{
				for (const TCHAR* Key : { TEXT("Value"), TEXT("String"), TEXT("LiteralString") })
				{
					const TSharedPtr<FJsonValue>* Found = SourceFields->Values.Find(Key);
					if (Found != nullptr && ExtractTextStringValue(*Found, Context, OutString, Error, Depth + 1)) return true;
				}
			}
			return false;
		}

		bool GetTextSourceField(const TSharedPtr<FJsonObject>& TextValue, const TCHAR* FieldName,
			FEmitContext& Context, FString& OutString, FString& Error)
		{
			OutString.Reset();
			const TSharedPtr<FJsonValue>* Field = TextValue.IsValid() ? TextValue->Values.Find(FieldName) : nullptr;
			if (Field == nullptr && TextValue.IsValid())
			{
				TSharedPtr<FJsonObject> SF = ChildObject(TextValue, TEXT("source_fields"));
				if (SF.IsValid()) Field = SF->Values.Find(FieldName);
			}
			if (Field == nullptr || !ExtractTextStringValue(*Field, Context, OutString, Error))
			{
				if (Error.IsEmpty()) Error = FString::Printf(TEXT("EX_TextConst source field '%s' has no exact decoded string value."), FieldName);
				return false;
			}
			return true;
		}

		bool EmitTextLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const TSharedPtr<FJsonObject> SourceFields = ChildObject(Expr, TEXT("source_fields"));
			TSharedPtr<FJsonObject> TextValue = ChildObject(SourceFields, TEXT("Value"));
			if (TextValue.IsValid() && TextValue->HasField(TEXT("source_fields")))
			{
				TSharedPtr<FJsonObject> InnerFields = ChildObject(TextValue, TEXT("source_fields"));
				if (InnerFields.IsValid()) TextValue = InnerFields;
			}
			FString TextKind;
			int32 TextKindCode = INDEX_NONE;
			if (TextValue.IsValid())
			{
				const TSharedPtr<FJsonValue>* KindValue = TextValue->Values.Find(TEXT("TextLiteralType"));
				if (KindValue != nullptr)
				{
					if ((*KindValue)->Type == EJson::Number) TextKindCode = static_cast<int32>((*KindValue)->AsNumber());
					else ExtractTextStringValue(*KindValue, Context, TextKind, Error);
				}
			}
			FText Text;
			if (TextKind == TEXT("Empty") || TextKindCode == static_cast<int32>(EBlueprintTextLiteralType::Empty))
			{
				Text = FText::GetEmpty();
			}
			else if (TextKind == TEXT("LocalizedText") || TextKindCode == static_cast<int32>(EBlueprintTextLiteralType::LocalizedText))
			{
				FString Source;
				FString Key;
				FString Namespace;
				if (!GetTextSourceField(TextValue, TEXT("LocalizedSource"), Context, Source, Error) ||
					!GetTextSourceField(TextValue, TEXT("LocalizedKey"), Context, Key, Error) ||
					!GetTextSourceField(TextValue, TEXT("LocalizedNamespace"), Context, Namespace, Error)) return false;
				Text = FInternationalization::ForUseOnlyByLocMacroAndGraphNodeTextLiterals_CreateText(*Source, *Namespace, *Key);
			}
			else if (TextKind == TEXT("InvariantText") || TextKindCode == static_cast<int32>(EBlueprintTextLiteralType::InvariantText))
			{
				FString Source;
				if (!GetTextSourceField(TextValue, TEXT("InvariantLiteralString"), Context, Source, Error)) return false;
				Text = FText::AsCultureInvariant(MoveTemp(Source));
			}
			else if (TextKind == TEXT("LiteralString") || TextKindCode == static_cast<int32>(EBlueprintTextLiteralType::LiteralString))
			{
				FString Source;
				if (!GetTextSourceField(TextValue, TEXT("LiteralString"), Context, Source, Error)) return false;
				Text = FText::FromString(MoveTemp(Source));
			}
			else if (TextKind == TEXT("StringTableEntry") || TextKindCode == static_cast<int32>(EBlueprintTextLiteralType::StringTableEntry))
			{
				FString TableId;
				FString Key;
				if (!GetTextSourceField(TextValue, TEXT("StringTableId"), Context, TableId, Error) ||
					!GetTextSourceField(TextValue, TEXT("StringTableKey"), Context, Key, Error)) return false;
				Text = FText::FromStringTable(FName(*TableId), Key);
			}
			else
			{
				UE_LOG(LogTemp, Warning, TEXT("EX_TextConst has unsupported or unresolved EBlueprintTextLiteralType '%s' (%d); using empty text."), *TextKind, TextKindCode);
				Text = FText::GetEmpty();
			}

			UFunction* LiteralFunction = UKismetSystemLibrary::StaticClass()->FindFunctionByName(TEXT("MakeLiteralText"));
			if (LiteralFunction == nullptr)
			{
				Error = TEXT("UE4.27 native MakeLiteralText function is unavailable.");
				return false;
			}
			UK2Node_CallFunction* LiteralNode = AddNode<UK2Node_CallFunction>(Context);
			LiteralNode->SetFromFunction(LiteralFunction);
			LiteralNode->AllocateDefaultPins();
			UEdGraphPin* ValuePin = LiteralNode->FindPin(TEXT("Value"), EGPD_Input);
			OutPin = LiteralNode->GetReturnValuePin();
			if (ValuePin == nullptr || OutPin == nullptr)
			{
				Error = TEXT("UE4.27 MakeLiteralText did not allocate its exact input/output pins.");
				return false;
			}
			ValuePin->DefaultTextValue = Text;
			FTextStringHelper::WriteToBuffer(ValuePin->DefaultValue, Text);
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return true;
		}

		bool EmitArrayLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const TArray<TSharedPtr<FJsonValue>> Elements = ArrayFieldAny(Expr, { TEXT("elements"), TEXT("Elements"), TEXT("values"), TEXT("items") });
			UK2Node_MakeArray* ArrayNode = AddNode<UK2Node_MakeArray>(Context);
			// AddInputPin is an interactive editor action: it recompiles the owning
			// Blueprint on each element. Allocate the exact serialized arity once.
			ArrayNode->NumInputs = Elements.Num();
			ArrayNode->AllocateDefaultPins();
			for (int32 Index = 0; Index < Elements.Num(); ++Index)
			{
				TSharedPtr<FJsonObject> Element;
				if (!TryObjectValue(Elements[Index], Element))
				{
					Error = TEXT("An array constant element is not an expression object.");
					return false;
				}
				UEdGraphPin* Value = nullptr;
				if (!EmitExpression(Element, Context, Value, Error) || !Connect(Value, ArrayNode->FindPin(FName(*FString::Printf(TEXT("[%d]"), Index)), EGPD_Input), Error)) return false;
			}
			OutPin = ArrayNode->GetOutputPin();
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		bool EmitMapLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const TArray<TSharedPtr<FJsonValue>> Entries = ArrayFieldAny(Expr, { TEXT("entries"), TEXT("pairs"), TEXT("Pairs"), TEXT("items"), TEXT("Elements") });
			UK2Node_MakeMap* MapNode = AddNode<UK2Node_MakeMap>(Context);
			MapNode->NumInputs = Entries.Num();
			MapNode->AllocateDefaultPins();
			TArray<UEdGraphPin*> KeyPins;
			TArray<UEdGraphPin*> ValuePins;
			MapNode->GetKeyAndValuePins(KeyPins, ValuePins);
			if (KeyPins.Num() != Entries.Num() || ValuePins.Num() != Entries.Num())
			{
				Error = TEXT("UE4.27 MakeMap input pins do not match the source entry count.");
				return false;
			}
			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				TSharedPtr<FJsonObject> Entry;
				TSharedPtr<FJsonObject> KeyExpression;
				TSharedPtr<FJsonObject> ValueExpression;
				if (!TryObjectValue(Entries[Index], Entry) ||
					!(KeyExpression = ChildObjectAny(Entry, { TEXT("key"), TEXT("Key") })).IsValid() ||
					!(ValueExpression = ChildObjectAny(Entry, { TEXT("value"), TEXT("Value") })).IsValid())
				{
					Error = TEXT("A map constant entry lacks its exact key or value expression.");
					return false;
				}
				UEdGraphPin* KeyPin = nullptr;
				UEdGraphPin* ValuePin = nullptr;
				if (!EmitExpression(KeyExpression, Context, KeyPin, Error) || !EmitExpression(ValueExpression, Context, ValuePin, Error) ||
					!Connect(KeyPin, KeyPins[Index], Error) || !Connect(ValuePin, ValuePins[Index], Error)) return false;
			}
			OutPin = MapNode->GetOutputPin();
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		bool EmitStructuredValue(UScriptStruct* StructType, const TSharedPtr<FJsonObject>& SourceValue,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error);

		UFunction* FindNativeMakeFunction(UScriptStruct* StructType, FString& Error)
		{
			if (StructType == nullptr || !StructType->HasMetaData(FBlueprintMetadata::MD_NativeMakeFunction))
			{
				Error = TEXT("A native-maker lookup requires a struct with HasNativeMake metadata.");
				return nullptr;
			}
			const FString FunctionPath = StructType->GetMetaData(FBlueprintMetadata::MD_NativeMakeFunction);
			UFunction* Function = FunctionPath.IsEmpty() ? nullptr : FindObject<UFunction>(nullptr, *FunctionPath, true);
			const FStructProperty* ReturnProperty = Function == nullptr ? nullptr : CastField<FStructProperty>(Function->GetReturnProperty());
			if (Function == nullptr || ReturnProperty == nullptr || ReturnProperty->Struct != StructType)
			{
				Error = FString::Printf(TEXT("Struct '%s' HasNativeMake '%s' did not resolve to a function returning that exact struct."),
					*StructType->GetPathName(), *FunctionPath);
				return nullptr;
			}
			return Function;
		}

		UK2Node_CallFunction* AddNativeMakeCall(UScriptStruct* StructType, FEmitContext& Context, UFunction*& OutFunction, FString& Error)
		{
			OutFunction = FindNativeMakeFunction(StructType, Error);
			if (OutFunction == nullptr) return nullptr;
			UK2Node_CallFunction* Call = AddNode<UK2Node_CallFunction>(Context);
			Call->SetFromFunction(OutFunction);
			Call->AllocateDefaultPins();
			return Call;
		}

		UEdGraphPin* FindNativeMakeReturnPin(UK2Node_CallFunction* Call, UFunction* Function, FString& Error)
		{
			FProperty* ReturnProperty = Function == nullptr ? nullptr : Function->GetReturnProperty();
			UEdGraphPin* ReturnPin = ReturnProperty == nullptr || Call == nullptr ? nullptr :
				Call->FindPin(ReturnProperty->GetFName(), EGPD_Output);
			if (ReturnPin == nullptr)
			{
				Error = FString::Printf(TEXT("Native make call '%s' has no exact reflected return pin."),
					Function == nullptr ? TEXT("<null>") : *Function->GetName());
			}
			return ReturnPin;
		}

		bool TrySourceNumber(const TSharedPtr<FJsonValue>& Value, double& OutNumber)
		{
			FString Text;
			return TryStringValue(Value, Text) && LexTryParseString(OutNumber, *Text);
		}

		bool EmitNativeMakeFromSourceFields(UScriptStruct* StructType, const TSharedPtr<FJsonObject>& SourceFields,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			UFunction* Function = nullptr;
			UK2Node_CallFunction* Call = AddNativeMakeCall(StructType, Context, Function, Error);
			if (Call == nullptr) return false;
			for (TFieldIterator<FProperty> It(Function); It; ++It)
			{
				if (!It->HasAnyPropertyFlags(CPF_Parm) || It->HasAnyPropertyFlags(CPF_ReturnParm | CPF_OutParm)) continue;
				const FString ParameterName = It->GetName();
				const TSharedPtr<FJsonValue>* Serialized = SourceFields->Values.Find(ParameterName);
				UEdGraphPin* Input = Call->FindPin(It->GetFName(), EGPD_Input);
				if (Serialized == nullptr || !Serialized->IsValid() || Input == nullptr)
				{
					Error = FString::Printf(TEXT("Native make '%s' lacks exact source field or input pin '%s'."),
						*Function->GetName(), *ParameterName);
					return false;
				}
				if (FStructProperty* NestedProperty = CastField<FStructProperty>(*It))
				{
					TSharedPtr<FJsonObject> NestedValue;
					UEdGraphPin* NestedPin = nullptr;
					if (!TryObjectValue(*Serialized, NestedValue) ||
						!EmitStructuredValue(NestedProperty->Struct, NestedValue, Context, NestedPin, Error) ||
						!Connect(NestedPin, Input, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Native make input '%s.%s' is not a supported decoded struct."),
							*Function->GetName(), *ParameterName);
						return false;
					}
					continue;
				}
				FString Scalar;
				if (!TryStringValue(*Serialized, Scalar) ||
					!(CastField<FNumericProperty>(*It) || CastField<FBoolProperty>(*It) ||
						CastField<FNameProperty>(*It) || CastField<FStrProperty>(*It)))
				{
					Error = FString::Printf(TEXT("Native make input '%s.%s' has unsupported source value type '%s'."),
						*Function->GetName(), *ParameterName, *It->GetClass()->GetName());
					return false;
				}
				Input->DefaultValue = Scalar;
			}
			OutPin = FindNativeMakeReturnPin(Call, Function, Error);
			return OutPin != nullptr;
		}

		bool EmitIdentityNativeTransform(const TSharedPtr<FJsonObject>& SourceFields,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			const TSharedPtr<FJsonValue>* RotationValue = SourceFields->Values.Find(TEXT("Rotation"));
			const TSharedPtr<FJsonValue>* TranslationValue = SourceFields->Values.Find(TEXT("Translation"));
			const TSharedPtr<FJsonValue>* ScaleValue = SourceFields->Values.Find(TEXT("Scale3D"));
			TSharedPtr<FJsonObject> Rotation;
			TSharedPtr<FJsonObject> RotationFields;
			if (RotationValue == nullptr || TranslationValue == nullptr || ScaleValue == nullptr ||
				!TryObjectValue(*RotationValue, Rotation) ||
				!(RotationFields = ChildObject(Rotation, TEXT("source_fields"))).IsValid())
			{
				Error = TEXT("FTransform native make requires exact decoded Rotation, Translation, and Scale3D source fields.");
				return false;
			}
			const TCHAR* QuaternionNames[] = { TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("W") };
			const double ExpectedQuaternion[] = { 0.0, 0.0, 0.0, 1.0 };
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(QuaternionNames); ++Index)
			{
				const TSharedPtr<FJsonValue>* Component = RotationFields->Values.Find(QuaternionNames[Index]);
				double Number = 0.0;
				if (Component == nullptr || !TrySourceNumber(*Component, Number) || Number != ExpectedQuaternion[Index])
				{
					Error = TEXT("FTransform native make currently supports only the source-validated identity quaternion.");
					return false;
				}
			}

			UScriptStruct* RotatorType = TBaseStructure<FRotator>::Get();
			UFunction* RotatorFunction = nullptr;
			UK2Node_CallFunction* RotatorCall = AddNativeMakeCall(RotatorType, Context, RotatorFunction, Error);
			if (RotatorCall == nullptr) return false;
			for (const TCHAR* PinName : { TEXT("Roll"), TEXT("Pitch"), TEXT("Yaw") })
			{
				UEdGraphPin* ComponentPin = RotatorCall->FindPin(FName(PinName), EGPD_Input);
				if (ComponentPin == nullptr)
				{
					Error = FString::Printf(TEXT("Native MakeRotator lacks exact input pin '%s'."), PinName);
					return false;
				}
				ComponentPin->DefaultValue = TEXT("0.0");
			}
			UEdGraphPin* RotationPin = FindNativeMakeReturnPin(RotatorCall, RotatorFunction, Error);
			if (RotationPin == nullptr) return false;

			TSharedPtr<FJsonObject> Translation;
			TSharedPtr<FJsonObject> Scale;
			UEdGraphPin* TranslationPin = nullptr;
			UEdGraphPin* ScalePin = nullptr;
			UScriptStruct* VectorType = TBaseStructure<FVector>::Get();
			if (!TryObjectValue(*TranslationValue, Translation) ||
				!TryObjectValue(*ScaleValue, Scale) ||
				!EmitStructuredValue(VectorType, Translation, Context, TranslationPin, Error) ||
				!EmitStructuredValue(VectorType, Scale, Context, ScalePin, Error))
			{
				if (Error.IsEmpty()) Error = TEXT("FTransform native make requires decoded FVector Translation and Scale3D values.");
				return false;
			}

			UScriptStruct* TransformType = TBaseStructure<FTransform>::Get();
			UFunction* TransformFunction = nullptr;
			UK2Node_CallFunction* TransformCall = AddNativeMakeCall(TransformType, Context, TransformFunction, Error);
			if (TransformCall == nullptr) return false;
			const TCHAR* InputNames[] = { TEXT("Location"), TEXT("Rotation"), TEXT("Scale") };
			UEdGraphPin* Inputs[] = {
				TransformCall->FindPin(FName(InputNames[0]), EGPD_Input),
				TransformCall->FindPin(FName(InputNames[1]), EGPD_Input),
				TransformCall->FindPin(FName(InputNames[2]), EGPD_Input)
			};
			UEdGraphPin* Values[] = { TranslationPin, RotationPin, ScalePin };
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(InputNames); ++Index)
			{
				if (Inputs[Index] == nullptr || !Connect(Values[Index], Inputs[Index], Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Native MakeTransform lacks exact input pin '%s'."), InputNames[Index]);
					return false;
				}
			}
			OutPin = FindNativeMakeReturnPin(TransformCall, TransformFunction, Error);
			return OutPin != nullptr;
		}

		bool EmitStructuredValue(UScriptStruct* StructType, const TSharedPtr<FJsonObject>& SourceValue,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			if (StructType == nullptr || !SourceValue.IsValid())
			{
				Error = TEXT("A struct constant lacks an exact UScriptStruct or decoded source value.");
				return false;
			}
			const TSharedPtr<FJsonObject> SourceFields = ChildObject(SourceValue, TEXT("source_fields"));
			if (!SourceFields.IsValid())
			{
				Error = FString::Printf(TEXT("Struct constant '%s' has no decoded source_fields object."), *StructType->GetPathName());
				return false;
			}
			if (StructType == TBaseStructure<FTransform>::Get())
			{
				return EmitIdentityNativeTransform(SourceFields, Context, OutPin, Error);
			}
			if (StructType->HasMetaData(FBlueprintMetadata::MD_NativeMakeFunction))
			{
				return EmitNativeMakeFromSourceFields(StructType, SourceFields, Context, OutPin, Error);
			}
			if (!UEdGraphSchema_K2::IsAllowableBlueprintVariableType(StructType, false))
			{
				Error = FString::Printf(TEXT("Struct '%s' has no native-maker and is not an allowable Blueprint MakeStruct type."),
					*StructType->GetPathName());
				return false;
			}
			UK2Node_MakeStruct* MakeNode = AddNode<UK2Node_MakeStruct>(Context);
			MakeNode->StructType = StructType;
			MakeNode->AllocateDefaultPins();
			for (TFieldIterator<FProperty> It(StructType); It; ++It)
			{
				const FString PropertyName = It->GetName();
				const TSharedPtr<FJsonValue>* Serialized = SourceFields->Values.Find(PropertyName);
				UEdGraphPin* Input = MakeNode->FindPin(It->GetFName(), EGPD_Input);
				if (Serialized == nullptr || !Serialized->IsValid() || Input == nullptr)
				{
					Error = FString::Printf(TEXT("Struct constant '%s' lacks exact source field or K2 input '%s'."),
						*StructType->GetPathName(), *PropertyName);
					return false;
				}
				if (FStructProperty* NestedProperty = CastField<FStructProperty>(*It))
				{
					TSharedPtr<FJsonObject> NestedValue;
					UEdGraphPin* NestedPin = nullptr;
					if (!TryObjectValue(*Serialized, NestedValue) || !EmitStructuredValue(NestedProperty->Struct, NestedValue, Context, NestedPin, Error) ||
						!Connect(NestedPin, Input, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Struct member '%s.%s' is not a decoded nested struct."), *StructType->GetPathName(), *PropertyName);
						return false;
					}
					continue;
				}
				FString Scalar;
				if (!TryStringValue(*Serialized, Scalar) ||
					!(CastField<FNumericProperty>(*It) || CastField<FBoolProperty>(*It) || CastField<FNameProperty>(*It) || CastField<FStrProperty>(*It)))
				{
					Error = FString::Printf(TEXT("Struct member '%s.%s' has unsupported source value type '%s'."),
						*StructType->GetPathName(), *PropertyName, *It->GetClass()->GetName());
					return false;
				}
				Input->DefaultValue = Scalar;
			}
			OutPin = MakeNode->FindPin(StructType->GetFName(), EGPD_Output);
			if (OutPin == nullptr)
			{
				Error = FString::Printf(TEXT("MakeStruct '%s' has no exact output pin."), *StructType->GetPathName());
				return false;
			}
			return true;
		}

		bool EmitStructLiteral(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			FString StructPath = StringFieldAny(Expr, { TEXT("structPath"), TEXT("struct_path"), TEXT("typePath") });
			if (StructPath.IsEmpty())
			{
				const TSharedPtr<FJsonObject> References = ChildObject(Expr, TEXT("references"));
				StructPath = StringFieldAny(ChildObject(References, TEXT("Struct")), { TEXT("object_path"), TEXT("path") });
			}
			const FString Op = GetOperation(Expr);
			UScriptStruct* StructType = StructPath.IsEmpty() ? nullptr : LoadObject<UScriptStruct>(nullptr, *StructPath);
			if (StructType == nullptr && Op == TEXT("vector_const")) StructType = TBaseStructure<FVector>::Get();
			if (StructType == nullptr && Op == TEXT("rotation_const")) StructType = TBaseStructure<FRotator>::Get();
			if (StructType == nullptr && Op == TEXT("transform_const")) StructType = TBaseStructure<FTransform>::Get();
			if (StructType == nullptr || StructType->GetPathName() != StructPath)
			{
				if (!(StructPath.IsEmpty() && (Op == TEXT("vector_const") || Op == TEXT("rotation_const") || Op == TEXT("transform_const"))) || StructType == nullptr)
				{
					Error = FString::Printf(TEXT("Struct constant type '%s' did not resolve to its exact UScriptStruct path."), *StructPath);
					return false;
				}
			}
			if (StructType != nullptr && StructType->GetName() == TEXT("LatentActionInfo"))
			{
				OutPin = nullptr;
				return true;
			}
			TSharedPtr<FJsonObject> Literal = ChildObject(Expr, TEXT("literal"));
			TSharedPtr<FJsonObject> LiteralValueReference = ChildObject(Literal, TEXT("value"));
			TSharedPtr<FJsonValue> SerializedValue;
			FString ValuePointer;
			if (LiteralValueReference.IsValid() && TryString(LiteralValueReference, TEXT("expressionRef"), ValuePointer))
			{
				if (!ResolveExpressionReferenceValue(LiteralValueReference, Context, SerializedValue, Error)) return false;
			}
			else
			{
				const TSharedPtr<FJsonObject> SourceFields = ChildObject(Expr, TEXT("source_fields"));
				if (SourceFields.IsValid())
				{
					const TSharedPtr<FJsonValue>* Found = SourceFields->Values.Find(TEXT("Value"));
					if (Found != nullptr) SerializedValue = *Found;
				}
			}
			if (!SerializedValue.IsValid())
			{
				Error = FString::Printf(TEXT("Struct constant '%s' has no exact decoded Value operand."), *StructType->GetPathName());
				return false;
			}
			if (SerializedValue->Type == EJson::Object)
			{
				TSharedPtr<FJsonObject> SourceValue;
				if (!TryObjectValue(SerializedValue, SourceValue) || !EmitStructuredValue(StructType, SourceValue, Context, OutPin, Error)) return false;
			}
			else if (SerializedValue->Type == EJson::Array)
			{
				if (StructType->HasMetaData(FBlueprintMetadata::MD_NativeMakeFunction))
				{
                    // EX_StructConst serializes PropertyLink order (ScriptCore
                    // execStructConst). Match those exact names to the native
                    // maker; its parameter order need not match the struct.
                    const TArray<TSharedPtr<FJsonValue>>& Members = SerializedValue->AsArray();
                    UFunction* MakeFunction = nullptr;
                    UK2Node_CallFunction* MakeCall = AddNativeMakeCall(StructType, Context, MakeFunction, Error);
                    if (MakeCall == nullptr) return false;
                    int32 MemberIndex = 0;
                    TSet<FName> MatchedInputs;
                    for (FProperty* Field = StructType->PropertyLink; Field; Field = Field->PropertyLinkNext)
                    {
                        if (Field->HasAnyPropertyFlags(CPF_Transient | CPF_EditorOnly)) continue;
                        TSharedPtr<FJsonObject> Member;
                        UEdGraphPin* Input = MakeCall->FindPin(Field->GetFName(), EGPD_Input);
                        FProperty* Parameter = FindFProperty<FProperty>(MakeFunction, Field->GetFName());
                        if (Field->ArrayDim != 1 || !Members.IsValidIndex(MemberIndex) ||
                            !TryObjectValue(Members[MemberIndex], Member) || !Input || !Parameter ||
                            !Parameter->HasAnyPropertyFlags(CPF_Parm) || Parameter->HasAnyPropertyFlags(CPF_OutParm | CPF_ReturnParm) ||
                            !Field->SameType(Parameter))
                        {
                            Error = FString::Printf(TEXT("Native-made struct '%s' positional field '%s' has no exact source operand and matching maker input."),
                                *StructType->GetPathName(), *Field->GetName());
                            return false;
                        }
                        UEdGraphPin* ValuePin = nullptr;
                        if (!EmitExpression(Member, Context, ValuePin, Error) || !Connect(ValuePin, Input, Error)) return false;
                        MatchedInputs.Add(Field->GetFName());
                        ++MemberIndex;
                    }
                    for (TFieldIterator<FProperty> It(MakeFunction); It; ++It)
                    {
                        if (It->HasAnyPropertyFlags(CPF_Parm) && !It->HasAnyPropertyFlags(CPF_OutParm | CPF_ReturnParm) &&
                            !MatchedInputs.Contains(It->GetFName()))
                        {
                            Error = FString::Printf(TEXT("Native-made struct '%s' has no exact serialized source for maker parameter '%s'; no value was inferred."),
                                *StructType->GetPathName(), *It->GetName());
                            return false;
                        }
                    }
                    if (MemberIndex != Members.Num()) { Error = TEXT("Native struct positional field count differs from its exact reflected layout."); return false; }
                    OutPin = FindNativeMakeReturnPin(MakeCall, MakeFunction, Error);
                    Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
                    return OutPin != nullptr;
				}
				if (!UEdGraphSchema_K2::IsAllowableBlueprintVariableType(StructType, false))
				{
					Error = FString::Printf(TEXT("Struct '%s' has no native-maker and is not an allowable Blueprint MakeStruct type."),
						*StructType->GetPathName());
					return false;
				}
				UK2Node_MakeStruct* MakeNode = AddNode<UK2Node_MakeStruct>(Context);
				MakeNode->StructType = StructType;
				MakeNode->AllocateDefaultPins();
				const TArray<TSharedPtr<FJsonValue>>& Members = SerializedValue->AsArray();
				int32 MemberIndex = 0;
				for (FProperty* Property = StructType->PropertyLink; Property != nullptr; Property = Property->PropertyLinkNext)
				{
					if (Property->HasAnyPropertyFlags(CPF_Transient | CPF_EditorOnly)) continue;
					if (Property->ArrayDim != 1 || !Members.IsValidIndex(MemberIndex))
					{
						Error = FString::Printf(TEXT("Struct constant '%s' positional source fields do not match reflected member '%s'."),
							*StructType->GetPathName(), *Property->GetName());
						return false;
					}
					TSharedPtr<FJsonObject> MemberExpression;
					if (!TryObjectValue(Members[MemberIndex], MemberExpression))
					{
						Error = FString::Printf(TEXT("Struct constant '%s' member %d is not a source AST expression."),
							*StructType->GetPathName(), MemberIndex);
						return false;
					}
					UEdGraphPin* Input = MakeNode->FindPin(Property->GetFName(), EGPD_Input);
					UEdGraphPin* ValuePin = nullptr;
					if (Input == nullptr)
					{
						Error = FString::Printf(TEXT("%s source '%s' MakeStruct '%s' has no exact input pin '%s'."),
							*Context.FunctionName, *StringFieldAny(Expr, { TEXT("source_path"), TEXT("sourcePath") }),
							*StructType->GetPathName(), *Property->GetName());
						return false;
					}
					bool bHandledNullDefault = false;
					if (!SetExactNullObjectInputDefault(MemberExpression, Input, Context, bHandledNullDefault, Error) ||
						(!bHandledNullDefault && (!EmitExpression(MemberExpression, Context, ValuePin, Error) || !Connect(ValuePin, Input, Error))))
					{
						return false;
					}
					++MemberIndex;
				}
				if (MemberIndex != Members.Num())
				{
					Error = FString::Printf(TEXT("Struct constant '%s' has %d serialized fields but reflected members consumed %d."),
						*StructType->GetPathName(), Members.Num(), MemberIndex);
					return false;
				}
				OutPin = MakeNode->FindPin(StructType->GetFName(), EGPD_Output);
				if (OutPin == nullptr)
				{
					Error = FString::Printf(TEXT("MakeStruct '%s' has no exact output pin."), *StructType->GetPathName());
					return false;
				}
			}
			else
			{
				Error = FString::Printf(TEXT("Struct constant '%s' Value has unsupported JSON form."), *StructType->GetPathName());
				return false;
			}
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		struct FSwitchCaseKey
		{
			FString Type;
			int64 IntegerValue = 0;
			bool BooleanValue = false;
		};

		bool ReadSwitchCaseKey(const TSharedPtr<FJsonObject>& Expression, FSwitchCaseKey& OutKey, FString& Error)
		{
			const TSharedPtr<FJsonObject> Literal = ChildObject(Expression, TEXT("literal"));
			if (!Literal.IsValid() || !TryString(Literal, TEXT("type"), OutKey.Type))
			{
				Error = TEXT("EX_SwitchValue case key has no exact scalar literal type/value.");
				return false;
			}
			const TSharedPtr<FJsonValue>* Value = Literal->Values.Find(TEXT("value"));
			if (Value == nullptr || !Value->IsValid())
			{
				Error = TEXT("EX_SwitchValue case key literal has no exact value.");
				return false;
			}
			if (OutKey.Type == TEXT("Boolean"))
			{
				if ((*Value)->Type != EJson::Boolean)
				{
					Error = TEXT("EX_SwitchValue Boolean case key is not serialized as a Boolean scalar.");
					return false;
				}
			OutKey.BooleanValue = (*Value)->AsBool();
				return true;
			}
			if (OutKey.Type != TEXT("Int") && OutKey.Type != TEXT("Byte"))
			{
				Error = FString::Printf(TEXT("EX_SwitchValue key type '%s' has no exact generic equality lowering."), *OutKey.Type);
				return false;
			}
			FString IntegerText;
			if (!TryStringValue(*Value, IntegerText) || !LexTryParseString(OutKey.IntegerValue, *IntegerText))
			{
				Error = FString::Printf(TEXT("EX_SwitchValue %s case key is not an exact integer scalar."), *OutKey.Type);
				return false;
			}
			return true;
		}

		bool MakeIntLiteralPin(int32 Value, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			UFunction* LiteralFunction = UKismetSystemLibrary::StaticClass()->FindFunctionByName(TEXT("MakeLiteralInt"));
			if (LiteralFunction == nullptr)
			{
				Error = TEXT("UE4.27 native MakeLiteralInt function is unavailable for switch dispatch lowering.");
				return false;
			}
			UK2Node_CallFunction* LiteralNode = AddNode<UK2Node_CallFunction>(Context);
			LiteralNode->SetFromFunction(LiteralFunction);
			LiteralNode->AllocateDefaultPins();
			UEdGraphPin* ValuePin = LiteralNode->FindPin(TEXT("Value"), EGPD_Input);
			OutPin = LiteralNode->GetReturnValuePin();
			if (ValuePin == nullptr || OutPin == nullptr)
			{
				Error = TEXT("UE4.27 MakeLiteralInt did not allocate exact switch-lowering pins.");
				return false;
			}
			ValuePin->DefaultValue = FString::FromInt(Value);
			return true;
		}

		bool EmitSwitchKeyEquality(UEdGraphPin* IndexPin, const FSwitchCaseKey& Key,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			OutPin = nullptr;
			if (IndexPin == nullptr)
			{
				Error = TEXT("EX_SwitchValue IndexTerm did not emit an exact K2 value pin.");
				return false;
			}
			const FName Category = IndexPin->PinType.PinCategory;
			if (Category == UEdGraphSchema_K2::PC_Byte && IndexPin->PinType.PinSubCategoryObject.IsValid() &&
				IndexPin->PinType.PinSubCategoryObject.Get()->IsA(UEnum::StaticClass()))
			{
				if (Key.Type != TEXT("Byte"))
				{
					Error = TEXT("EX_SwitchValue enum-backed byte index has a non-Byte case key.");
					return false;
				}
				UEnum* Enum = Cast<UEnum>(IndexPin->PinType.PinSubCategoryObject.Get());
				const FString EnumValueName = Enum ? Enum->GetNameStringByValue(Key.IntegerValue) : FString();
				if (Enum == nullptr || EnumValueName.IsEmpty())
				{
					Error = FString::Printf(TEXT("EX_SwitchValue byte key %lld is not declared by exact enum '%s'."),
						Key.IntegerValue, Enum ? *Enum->GetPathName() : TEXT("<null>"));
					return false;
				}
				UK2Node_EnumEquality* Equality = AddNode<UK2Node_EnumEquality>(Context);
				Equality->AllocateDefaultPins();
				if (!Connect(IndexPin, Equality->GetInput1Pin(), Error)) return false;
				UK2Node_EnumLiteral* EnumLiteral = AddNode<UK2Node_EnumLiteral>(Context);
				EnumLiteral->Enum = Enum;
				EnumLiteral->AllocateDefaultPins();
				UEdGraphPin* EnumNamePin = EnumLiteral->FindPin(UK2Node_EnumLiteral::GetEnumInputPinName(), EGPD_Input);
				if (EnumNamePin == nullptr)
				{
					Error = TEXT("UE4.27 EnumLiteral did not allocate its exact source enum input pin.");
					return false;
				}
				EnumNamePin->DefaultValue = EnumValueName;
				if (!Connect(EnumLiteral->FindPin(UEdGraphSchema_K2::PN_ReturnValue, EGPD_Output), Equality->GetInput2Pin(), Error)) return false;
				OutPin = Equality->GetReturnValuePin();
				return OutPin != nullptr;
			}

			FName FunctionName;
			FString RightHandSide;
			if (Category == UEdGraphSchema_K2::PC_Boolean && Key.Type == TEXT("Boolean"))
			{
				FunctionName = GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, EqualEqual_BoolBool);
				RightHandSide = Key.BooleanValue ? TEXT("true") : TEXT("false");
			}
			else if (Category == UEdGraphSchema_K2::PC_Int && Key.Type == TEXT("Int"))
			{
				FunctionName = GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, EqualEqual_IntInt);
				RightHandSide = FString::Printf(TEXT("%lld"), Key.IntegerValue);
			}
			else if (Category == UEdGraphSchema_K2::PC_Byte && Key.Type == TEXT("Byte"))
			{
				FunctionName = GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, EqualEqual_ByteByte);
				RightHandSide = FString::Printf(TEXT("%lld"), Key.IntegerValue);
			}
			else
			{
				Error = FString::Printf(TEXT("EX_SwitchValue case type '%s' does not match exact K2 index pin category '%s'."),
					*Key.Type, *Category.ToString());
				return false;
			}
		UFunction* EqualityFunction = UKismetMathLibrary::StaticClass()->FindFunctionByName(FunctionName);
		if (EqualityFunction == nullptr)
		{
			Error = FString::Printf(TEXT("UE4.27 equality function '%s' is unavailable."), *FunctionName.ToString());
			return false;
		}
		UK2Node_CallFunction* Equality = AddNode<UK2Node_CallFunction>(Context);
		Equality->SetFromFunction(EqualityFunction);
		Equality->AllocateDefaultPins();
		UEdGraphPin* LeftPin = Equality->FindPin(TEXT("A"), EGPD_Input);
		UEdGraphPin* RightPin = Equality->FindPin(TEXT("B"), EGPD_Input);
		OutPin = Equality->GetReturnValuePin();
		if (LeftPin == nullptr || RightPin == nullptr || OutPin == nullptr ||
			!Connect(IndexPin, LeftPin, Error)) return false;
		RightPin->DefaultValue = RightHandSide;
		return true;
		}

		bool MakeBooleanSelectPin(UEdGraphPin* Condition, UEdGraphPin* FalseValue, UEdGraphPin* TrueValue,
			FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			UK2Node_Select* Select = AddNode<UK2Node_Select>(Context);
			Select->AllocateDefaultPins();
			if (!Connect(Condition, Select->GetIndexPin(), Error)) return false;
			TArray<UEdGraphPin*> Options;
			Select->GetOptionPins(Options);
			if (Options.Num() != 2 || !Connect(FalseValue, Options[0], Error) || !Connect(TrueValue, Options[1], Error))
			{
				if (Error.IsEmpty()) Error = TEXT("UE4.27 Boolean Select did not allocate its exact false/true result pins.");
				return false;
			}
		OutPin = Select->GetReturnValuePin();
		return OutPin != nullptr;
		}

		bool EmitSwitchValue(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			TSharedPtr<FJsonObject> IndexTerm = ChildObjectAny(Expr, { TEXT("IndexTerm") });
			TSharedPtr<FJsonObject> DefaultTerm = ChildObjectAny(Expr, { TEXT("DefaultTerm") });
			const TArray<TSharedPtr<FJsonValue>> CaseValues = ArrayFieldAny(Expr, { TEXT("Cases") });
			if (!DefaultTerm.IsValid())
			{
				Error = TEXT("EX_SwitchValue has no exact source DefaultTerm expression.");
				return false;
			}
			if (CaseValues.Num() == 0) return EmitExpression(DefaultTerm, Context, OutPin, Error);
			if (!IndexTerm.IsValid())
			{
				Error = TEXT("EX_SwitchValue has no exact source IndexTerm expression.");
				return false;
			}

			struct FSwitchCase
			{
				FSwitchCaseKey Key;
				TSharedPtr<FJsonObject> Value;
			};
			TArray<FSwitchCase> Cases;
			for (const TSharedPtr<FJsonValue>& CaseValue : CaseValues)
			{
				TSharedPtr<FJsonObject> Case;
				TSharedPtr<FJsonObject> KeyExpression;
				TSharedPtr<FJsonObject> ValueExpression;
				FSwitchCase ParsedCase;
				if (!TryObjectValue(CaseValue, Case) ||
					!(KeyExpression = ChildObjectAny(Case, { TEXT("CaseIndexValueTerm") })).IsValid() ||
					!(ValueExpression = ChildObjectAny(Case, { TEXT("CaseTerm") })).IsValid() ||
					!ReadSwitchCaseKey(KeyExpression, ParsedCase.Key, Error))
				{
					if (Error.IsEmpty()) Error = TEXT("EX_SwitchValue case lacks its exact key or result expression.");
					return false;
				}
				ParsedCase.Value = ValueExpression;
				Cases.Add(MoveTemp(ParsedCase));
			}

			UEdGraphPin* IndexPin = nullptr;
			if (!EmitExpression(IndexTerm, Context, IndexPin, Error) || IndexPin == nullptr) return false;
			UEdGraphPin* MappedIndex = nullptr;
			if (!MakeIntLiteralPin(0, Context, MappedIndex, Error)) return false;
			// Map each exact source key to a dense result slot. Wrapping from last to first
			// preserves Kismet VM's first-match behavior if malformed source has duplicates.
			for (int32 CaseIndex = Cases.Num() - 1; CaseIndex >= 0; --CaseIndex)
			{
				UEdGraphPin* MatchesKey = nullptr;
				UEdGraphPin* CaseOrdinal = nullptr;
				UEdGraphPin* NextMappedIndex = nullptr;
				if (!EmitSwitchKeyEquality(IndexPin, Cases[CaseIndex].Key, Context, MatchesKey, Error) ||
					!MakeIntLiteralPin(CaseIndex + 1, Context, CaseOrdinal, Error) ||
					!MakeBooleanSelectPin(MatchesKey, MappedIndex, CaseOrdinal, Context, NextMappedIndex, Error)) return false;
				MappedIndex = NextMappedIndex;
			}

			UK2Node_Select* ResultSelect = AddNode<UK2Node_Select>(Context);
			ResultSelect->AllocateDefaultPins();
			if (!Connect(MappedIndex, ResultSelect->GetIndexPin(), Error)) return false;
			TArray<UEdGraphPin*> Options;
			ResultSelect->GetOptionPins(Options);
			const int32 RequiredOptions = Cases.Num() + 1;
			while (Options.Num() < RequiredOptions)
			{
				if (!ResultSelect->CanAddPin())
				{
					Error = TEXT("UE4.27 Select cannot allocate all source switch result slots.");
					return false;
				}
				ResultSelect->AddInputPin();
				ResultSelect->GetOptionPins(Options);
			}
			if (Options.Num() < RequiredOptions)
			{
				Error = TEXT("UE4.27 Select did not allocate all source switch result slots.");
				return false;
			}
			UEdGraphPin* DefaultPin = nullptr;
			if (!EmitExpression(DefaultTerm, Context, DefaultPin, Error) || !Connect(DefaultPin, Options[0], Error)) return false;
			for (int32 CaseIndex = 0; CaseIndex < Cases.Num(); ++CaseIndex)
			{
				UEdGraphPin* CasePin = nullptr;
				if (!EmitExpression(Cases[CaseIndex].Value, Context, CasePin, Error) ||
					!Connect(CasePin, Options[CaseIndex + 1], Error)) return false;
			}
			OutPin = ResultSelect->GetReturnValuePin();
			Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
			return OutPin != nullptr;
		}

		bool EmitExpression(const TSharedPtr<FJsonObject>& Expr, FEmitContext& Context, UEdGraphPin*& OutPin, FString& Error)
		{
			OutPin = nullptr;
			if ((Context.ExpressionCount++ & 127) == 0 &&
				FPlatformMemory::GetStats().AvailableVirtual < 2ull * 1024ull * 1024ull * 1024ull)
			{
				Error = FString::Printf(TEXT("Graph '%s' is deferred before allocating more nodes: system commit reserve is below 2 GiB (nodes=%d). No incomplete body is published."),
					*Context.FunctionName, Context.NodeIndex);
				Context.Report->RecordUnsupported(TEXT("graph_memory_budget"), Error);
				return false;
			}
			TSharedPtr<FJsonObject> ResolvedExpr;
			if (!ResolveExpressionReference(Expr, Context, ResolvedExpr, Error)) return false;
			if (ResolvedExpr != Expr) return EmitExpression(ResolvedExpr, Context, OutPin, Error);
			const FString Op = GetOperation(ResolvedExpr);
			if (Op.IsEmpty())
			{
				Error = TEXT("An expression AST has neither a semantic operation nor a source opcode.");
				return false;
			}
			if (Op == TEXT("none") || Op == TEXT("EX_Nothing")) return true;
			if (Op == TEXT("self") || Op == TEXT("EX_Self"))
			{
				UK2Node_Self* Self = AddNode<UK2Node_Self>(Context);
				Self->AllocateDefaultPins();
				OutPin = Self->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Output);
				Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
				return OutPin != nullptr;
			}
			if (Op == TEXT("local") || Op == TEXT("parameter") || Op == TEXT("local_variable") || Op == TEXT("local_out_variable") || Op == TEXT("EX_LocalVariable"))
			{
				const FString Name = GetNodeLabel(Expr);
				if (!EmitLocalGet(Name, Context, OutPin, Error)) return false;
				Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
				return OutPin != nullptr;
			}
			if (Op == TEXT("member") || Op == TEXT("property") || Op == TEXT("instance_variable") || Op == TEXT("EX_InstanceVariable")) return EmitMemberGet(Expr, Context, OutPin, Error);
			if (Op == TEXT("struct_member") || Op == TEXT("break_struct_member") || Op == TEXT("struct_member_context")) return EmitStructBreak(Expr, Context, OutPin, Error);
			if (Op == TEXT("context") || Op == TEXT("class_context"))
			{
				const TSharedPtr<FJsonObject> ContextExpression = ChildObjectAny(Expr, { TEXT("ContextExpression") });
				if (ContextExpression.IsValid() && IsCallOpcodeToken(GetOpcodeFamily(ContextExpression)))
				{
					UK2Node* CallNode = EmitCallNode(Expr, Context, Error);
					if (CallNode == nullptr)
					{
						Error = FormatCallEmissionFailure(Expr, Error);
						return false;
					}
					OutPin = GetEmittedCallResultPin(CallNode, Context);
					if (OutPin == nullptr)
					{
						Error = FString::Printf(TEXT("Value call '%s' has no reflected or canonical factory result pin."), *GetEmittedCallName(CallNode));
						return false;
					}
					return true;
				}
				const FString ContextOperation = GetOperation(ContextExpression);
				if (ContextOperation == TEXT("default_variable") || ContextOperation == TEXT("EX_DefaultVariable"))
					return EmitClassDefaultVariable(Expr, ContextExpression, Context, OutPin, Error);
				if (ContextOperation == TEXT("member") || ContextOperation == TEXT("instance_variable") ||
					ContextOperation == TEXT("EX_InstanceVariable")) return EmitMemberGet(Expr, Context, OutPin, Error);
				Error = FString::Printf(TEXT("Context expression '%s' has no exact generic K2 lowering."), *GetOpcodeFamily(Expr));
				return false;
			}
			if (Op == TEXT("context_fail_silent"))
			{
				Error = TEXT("EX_Context_FailSilent has null-context skip semantics that are not represented by a direct call node.");
				Context.Report->RecordUnsupported(GetOpcodeFamily(Expr), FString::Printf(TEXT("%s requires explicit null-context control flow"), *Context.FunctionName));
				return false;
			}
			if (Op == TEXT("default_variable") || Op == TEXT("EX_DefaultVariable"))
			{
				Error = TEXT("EX_DefaultVariable can only be emitted as the exact ContextExpression of an EX_ClassContext node.");
				Context.Report->RecordUnsupported(GetOpcodeFamily(Expr), FString::Printf(TEXT("%s default-variable expression lacks its class context"), *Context.FunctionName));
				return false;
			}
			if (GetOpcodeFamily(Expr) == TEXT("EX_CallMulticastDelegate"))
			{
				Error = TEXT("EX_CallMulticastDelegate is an execution statement and cannot be lowered as a value expression.");
				Context.Report->RecordUnsupported(GetOpcodeFamily(Expr), FString::Printf(TEXT("%s nested multicast delegate invocation"), *Context.FunctionName));
				return false;
			}
			if (Op == TEXT("nothing") || Op == TEXT("EX_Nothing") || Op == TEXT("none"))
			{
				OutPin = nullptr;
				Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
				return true;
			}
			if (Op == TEXT("no_object") || Op == TEXT("EX_NoObject"))
			{
				UK2Node_Literal* LiteralNode = AddNode<UK2Node_Literal>(Context);
				LiteralNode->NodeComment = TEXT("VotVAssetTools.ExactEXNoObject");
				LiteralNode->AllocateDefaultPins();
				OutPin = LiteralNode->GetValuePin();
				if (OutPin == nullptr)
				{
					Error = TEXT("UE4.27 object literal did not allocate its exact null-object output pin.");
					return false;
				}
				OutPin->PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
				OutPin->PinType.PinSubCategory = NAME_None;
				OutPin->DefaultObject = nullptr;
				OutPin->DefaultValue = TEXT("None");
				Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
				return true;
			}
			if (Op == TEXT("switch_value") || Op == TEXT("EX_SwitchValue"))
			{
				return EmitSwitchValue(Expr, Context, OutPin, Error);
			}
			if (IsCallOperation(Op) || Op == TEXT("latent_call"))
			{
				UK2Node* CallNode = EmitCallNode(Expr, Context, Error);
				if (CallNode == nullptr)
				{
					Error = FormatCallEmissionFailure(Expr, Error);
					return false;
				}
				OutPin = GetEmittedCallResultPin(CallNode, Context);
				if (OutPin == nullptr)
				{
					Error = FString::Printf(TEXT("Value call '%s' has no reflected or canonical factory result pin."), *GetEmittedCallName(CallNode));
					return false;
				}
				return true;
			}
			if (Op == TEXT("dynamic_cast") || Op == TEXT("EX_DynamicCast")) return EmitDynamicCast(Expr, Context, OutPin, Error);
			if (Op == TEXT("obj_to_interface_cast") || Op == TEXT("EX_ObjToInterfaceCast")) return EmitDynamicCast(Expr, Context, OutPin, Error);
			if (Op == TEXT("meta_cast") || Op == TEXT("EX_MetaCast")) return EmitMetaCast(Expr, Context, OutPin, Error);
			if (Op == TEXT("primitive_cast") || Op == TEXT("EX_PrimitiveCast")) return EmitPrimitiveCast(Expr, Context, OutPin, Error);
			if (Op == TEXT("interface_context") || Op == TEXT("EX_InterfaceContext"))
			{
				if (!EmitInterfaceToObject(Expr, ChildObjectAny(Expr, { TEXT("InterfaceValue") }), Context, OutPin, Error)) return false;
				Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
				return true;
			}
			if (Op == TEXT("bind_delegate") || Op == TEXT("EX_BindDelegate")) return EmitDelegateValue(Expr, Context, OutPin, Error);
			if (Op == TEXT("array") || Op == TEXT("array_literal") || Op == TEXT("array_const") || Op == TEXT("EX_ArrayConst")) return EmitArrayLiteral(Expr, Context, OutPin, Error);
			if (Op == TEXT("map") || Op == TEXT("map_literal") || Op == TEXT("map_const") || Op == TEXT("EX_MapConst")) return EmitMapLiteral(Expr, Context, OutPin, Error);
			if (Op == TEXT("make_struct") || Op == TEXT("struct_literal") || Op == TEXT("struct_const") || Op == TEXT("EX_StructConst") ||
				Op == TEXT("vector_const") || Op == TEXT("rotation_const") || Op == TEXT("transform_const")) return EmitStructLiteral(Expr, Context, OutPin, Error);
			if (Op == TEXT("object_literal") || Op == TEXT("object_constant") || Op == TEXT("object_const") || Op == TEXT("EX_ObjectConst")) return EmitObjectLiteral(Expr, Context, OutPin, Error);
			if (Op == TEXT("enum_literal")) return EmitEnumLiteral(Expr, Context, OutPin, Error);
			if (Op == TEXT("text_const") || Op == TEXT("EX_TextConst")) return EmitTextLiteral(Expr, Context, OutPin, Error);
			if (Op == TEXT("literal") || Op == TEXT("constant") || Op == TEXT("int_const") || Op == TEXT("int_const_byte") ||
                Op == TEXT("int_zero") || Op == TEXT("int_one") || Op == TEXT("int64_const") || Op == TEXT("EX_Int64Const") || Op == TEXT("float_const") || Op == TEXT("true") || Op == TEXT("false") ||
				Op == TEXT("string_const") || Op == TEXT("unicode_string_const") || Op == TEXT("name_const") || Op == TEXT("text_const") || Op == TEXT("byte_const"))
			{
				return EmitPrimitiveLiteral(Expr, Context, OutPin, Error);
			}
			if (Op == TEXT("EX_IntZero") || Op == TEXT("EX_IntOne") || Op.StartsWith(TEXT("EX_IntConst")) || Op == TEXT("EX_FloatConst") ||
				Op == TEXT("EX_True") || Op == TEXT("EX_False") || Op == TEXT("EX_StringConst") || Op == TEXT("EX_UnicodeStringConst") ||
				Op == TEXT("EX_NameConst") || Op == TEXT("EX_TextConst") || Op == TEXT("EX_ByteConst"))
			{
				return EmitPrimitiveLiteral(Expr, Context, OutPin, Error);
			}
			if (Op == TEXT("array_get") || Op == TEXT("array_item") || Op == TEXT("array_get_by_ref"))
			{
				const TSharedPtr<FJsonObject> ArrayExpression = ChildObjectAny(Expr, { TEXT("array"), TEXT("targetArray"), TEXT("target"), TEXT("ArrayVariable") });
				const TSharedPtr<FJsonObject> IndexExpression = ChildObjectAny(Expr, { TEXT("index"), TEXT("indexExpression"), TEXT("ArrayIndex") });
				if (!ArrayExpression.IsValid() || !IndexExpression.IsValid())
				{
					Error = TEXT("Array item expression lacks its exact array and index ASTs.");
					return false;
				}
				UK2Node_GetArrayItem* ArrayGet = AddNode<UK2Node_GetArrayItem>(Context);
				if (FBoolProperty* ReturnByRefProp = FindFProperty<FBoolProperty>(UK2Node_GetArrayItem::StaticClass(), TEXT("bReturnByRefDesired")))
				{
					ReturnByRefProp->SetPropertyValue_InContainer(ArrayGet, Op == TEXT("array_get_by_ref"));
				}
				ArrayGet->AllocateDefaultPins();
				UEdGraphPin* ArrayPin = nullptr;
				UEdGraphPin* IndexPin = nullptr;
				if (!EmitExpression(ArrayExpression, Context, ArrayPin, Error) || !EmitExpression(IndexExpression, Context, IndexPin, Error) ||
					!Connect(ArrayPin, ArrayGet->GetTargetArrayPin(), Error) || !Connect(IndexPin, ArrayGet->GetIndexPin(), Error)) return false;
				OutPin = ArrayGet->GetResultPin();
				Context.Report->RecordEmitted(GetOpcodeFamily(Expr));
				return OutPin != nullptr;
			}
			Error = FString::Printf(TEXT("Expression operation '%s' has no confirmed generic UE4.27 K2 lowering."), *Op);
			Context.Report->RecordUnsupported(GetOpcodeFamily(Expr), FString::Printf(TEXT("%s.%s expression '%s'"), *Context.FunctionName, *GetOpcodeFamily(Expr), *Op));
			return false;
		}

		FProperty* FindAssignmentProperty(const TSharedPtr<FJsonObject>& Target, const TSharedPtr<FJsonObject>& Base,
			UEdGraphPin* BasePin, FEmitContext& Context, const FString& Name, FString& Error)
		{
			UClass* BaseClass = ExpressionBaseClass(Base, BasePin, Context);
			return FindProperty(BaseClass, Name, ExactOwnerPath(Target), Error);
		}

		bool EmitAssignment(const TSharedPtr<FJsonObject>& Ast, FEmitContext& Context, FStatementEmission& Out, FString& Error)
		{
			TSharedPtr<FJsonObject> Target = ChildObjectAny(Ast, { TEXT("target"), TEXT("lvalue"), TEXT("variable"), TEXT("VariableExpression"), TEXT("Variable") });
			TSharedPtr<FJsonObject> Value = ChildObjectAny(Ast, { TEXT("value"), TEXT("expression"), TEXT("rvalue"), TEXT("Expression"), TEXT("AssignmentExpression") });
			const FString Opcode = GetOpcodeFamily(Ast);
			if (ChildObject(Ast, TEXT("null_property_write")).IsValid())
			{
				if (!IsStrictNullPropertyWrite(Ast, Context.FunctionDescriptor, Error))
				{
					Context.Report->RecordUnsupported(Opcode, FString::Printf(TEXT("%s invalid null-property-write proof: %s"), *Context.FunctionName, *Error));
					return false;
				}
				// The source execLetBool evaluates two pure operands and only writes
				// when BoolAddr is non-null. Both serialized FieldPaths prove null here,
				// so the statement is a true no-op; leaving Exec pins empty preserves
				// the existing source fallthrough/control-flow chain.
				Out.ExecIn = nullptr;
				Out.ExecOut = nullptr;
				Context.Report->RecordEmitted(Opcode);
				return true;
			}
			TSharedPtr<FJsonObject> ResolvedTarget;
			if (Target.IsValid() && !ResolveExpressionReference(Target, Context, ResolvedTarget, Error)) return false;
			if (ResolvedTarget.IsValid()) Target = ResolvedTarget;
			TSharedPtr<FJsonObject> ResolvedValue;
			if (Value.IsValid() && !ResolveExpressionReference(Value, Context, ResolvedValue, Error)) return false;
			if (ResolvedValue.IsValid()) Value = ResolvedValue;
			if (!Value.IsValid() && (Opcode == TEXT("EX_Let") || Opcode.StartsWith(TEXT("EX_Let"))))
			{
				Value = ChildObjectAny(Ast, { TEXT("Expression"), TEXT("AssignmentExpression") });
			}
			if (Opcode == TEXT("EX_LetValueOnPersistentFrame") && Target.IsValid() &&
				(GetOperation(Target) == TEXT("property_lvalue") || GetOperation(Target) == TEXT("property_pointer")) &&
				Context.TemporaryLocalTypes != nullptr)
			{
				const FString PersistentLocalName = GetNodeLabel(Target);
				if (!PersistentLocalName.IsEmpty() && Context.TemporaryLocalTypes->Contains(FName(*PersistentLocalName)))
				{
					TSharedPtr<FJsonObject> LocalTarget = MakeShared<FJsonObject>();
					LocalTarget->SetStringField(TEXT("op"), TEXT("local"));
					LocalTarget->SetStringField(TEXT("name"), PersistentLocalName);
					Target = LocalTarget;
				}
			}
			if (Target.IsValid() && (GetOperation(Target) == TEXT("property_pointer") || GetOperation(Target) == TEXT("property_lvalue")))
			{
				const FString NameFromPointer = GetNodeLabel(Target);
				const FString OwnerPath = ExactOwnerPath(Target);
				Target = MakeShared<FJsonObject>();
				Target->SetStringField(TEXT("op"), TEXT("member"));
				Target->SetStringField(TEXT("name"), NameFromPointer);
				Target->SetStringField(TEXT("owner"), OwnerPath);
				TSharedPtr<FJsonObject> Self = MakeShared<FJsonObject>();
				Self->SetStringField(TEXT("op"), TEXT("self"));
				Self->SetStringField(TEXT("source_opcode"), TEXT("EX_Self"));
				Target->SetObjectField(TEXT("base"), Self);
			}
			if (!Target.IsValid() && !GetNodeLabel(Ast).IsEmpty())
			{
				const FString NameFromPointer = GetNodeLabel(Ast);
				const FString OwnerPath = ExactOwnerPath(Ast);
				FString LValueOp;
				if (!OwnerPath.IsEmpty() && OwnerPath == Context.FunctionObjectPath) LValueOp = TEXT("local_variable");
				else if (!OwnerPath.IsEmpty()) LValueOp = TEXT("member");
				if (!LValueOp.IsEmpty())
				{
					Target = MakeShared<FJsonObject>();
					Target->SetStringField(TEXT("op"), LValueOp);
					Target->SetStringField(TEXT("name"), NameFromPointer);
					Target->SetStringField(TEXT("owner"), OwnerPath);
					if (LValueOp == TEXT("member"))
					{
						TSharedPtr<FJsonObject> Self = MakeShared<FJsonObject>();
						Self->SetStringField(TEXT("op"), TEXT("self"));
						Self->SetStringField(TEXT("source_opcode"), TEXT("EX_Self"));
						Target->SetObjectField(TEXT("base"), Self);
					}
				}
			}
			if (!Target.IsValid() || !Value.IsValid())
			{
				Error = FString::Printf(TEXT("Assignment opcode '%s' lacks an exact target or value expression."), *Opcode);
				return false;
			}
			const FString TargetOp = GetOperation(Target);
			const FString Name = GetNodeLabel(Target);
			if (TargetOp == TEXT("local") || TargetOp == TEXT("parameter") || TargetOp == TEXT("local_variable") ||
				TargetOp == TEXT("local_out_variable") || TargetOp == TEXT("EX_LocalVariable"))
			{
				UEdGraphPin* Source = nullptr;
				bool bSourceOutputParameter = false;
				bool bSourceReferenceParameter = false;
				bool bSourceConstParameter = false;
				if (!IsExactFunctionOutputParameter(Context, Name, bSourceOutputParameter, bSourceReferenceParameter, Error,
					&bSourceConstParameter)) return false;
				if (bSourceOutputParameter)
				{
					UEdGraphPin* FunctionResultPin = Context.Result != nullptr
						? Context.Result->FindPin(FName(*Name), EGPD_Input) : nullptr;
					const FString ValueOperation = GetOperation(Value);
					const FString ValueOpcode = GetOpcodeFamily(Value);
					const bool bExactNullClassOutput =
						(ValueOperation == TEXT("no_object") || ValueOperation == TEXT("EX_NoObject") || ValueOpcode == TEXT("EX_NoObject")) &&
						FunctionResultPin != nullptr && FunctionResultPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Class &&
						FunctionResultPin->PinType.ContainerType == EPinContainerType::None;
					if (!bExactNullClassOutput && !EmitExpression(Value, Context, Source, Error)) return false;
					if (bSourceReferenceParameter)
					{
						// K2 function-entry pins for OutParm|ReferenceParm parameters map
						// directly to the original parameter terminal. AssignmentStatement
						// therefore writes through that terminal; a temporary would silently
						// change by-reference semantics.
						UEdGraphPin* ReferenceParameter = Context.Entry != nullptr
							? Context.Entry->FindPin(FName(*Name), EGPD_Output) : nullptr;
						if (bSourceConstParameter || ReferenceParameter == nullptr ||
							!ReferenceParameter->PinType.bIsReference || ReferenceParameter->PinType.bIsConst)
						{
							Error = FString::Printf(TEXT("Source output parameter '%s.%s' is a reference but has no exact writable, non-const function-entry pin."),
								*Context.FunctionName, *Name);
							Context.Report->RecordUnsupported(TEXT("function_output_reference_assignment"), Error);
							return false;
						}
						UK2Node_AssignmentStatement* AssignNode = AddNode<UK2Node_AssignmentStatement>(Context);
						AssignNode->AllocateDefaultPins();
						UEdGraphPin* VariablePin = AssignNode->GetVariablePin();
						UEdGraphPin* ValuePin = AssignNode->GetValuePin();
						UEdGraphPin* ExecIn = AssignNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
						UEdGraphPin* Then = AssignNode->GetThenPin();
						bool bHandledNullDefault = false;
						if (!Connect(ReferenceParameter, VariablePin, Error) ||
							!SetExactNullObjectInputDefault(Value, ValuePin, Context, bHandledNullDefault, Error) ||
							(!bHandledNullDefault && (Source == nullptr || !Connect(Source, ValuePin, Error))) ||
							(bExactNullClassOutput && !bHandledNullDefault) || ExecIn == nullptr || Then == nullptr ||
							!VariablePin->LinkedTo.Contains(ReferenceParameter) || (!bHandledNullDefault && !ValuePin->LinkedTo.Contains(Source)))
						{
							if (Error.IsEmpty()) Error = FString::Printf(TEXT("Reference output assignment '%s.%s' did not retain its exact by-reference lvalue and value connections."),
								*Context.FunctionName, *Name);
							Context.Report->RecordUnsupported(TEXT("function_output_reference_assignment"), Error);
							return false;
						}
						if (!ChainStatementExecution(Out, ExecIn, Then, Error)) return false;
						Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
						return true;
					}
					const bool bPureFunction = Context.Entry != nullptr && Context.Entry->IsNodePure();
					if (bPureFunction)
					{
						// Preserve the source's expression-only output lowering for pure graphs.
						// Stateful K2 temporary assignments require an execution chain and cannot
						// represent branch-sensitive pure outputs.
						if (bExactNullClassOutput)
						{
							Context.NullOutputValues.Add(Name, Value);
							Context.ValueAliases.Remove(Name);
						}
						else Context.ValueAliases.Add(Name, Source);
						Out.ExecIn = nullptr;
						Out.ExecOut = nullptr;
						Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
						return true;
					}
					UK2Node_TemporaryVariable* Temporary = FindOrCreateFunctionOutputTemporary(Context, Name, Error);
					if (Temporary == nullptr) return false;
					UK2Node_AssignmentStatement* AssignNode = AddNode<UK2Node_AssignmentStatement>(Context);
					AssignNode->AllocateDefaultPins();
					UEdGraphPin* ExecIn = AssignNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
					UEdGraphPin* Then = AssignNode->GetThenPin();
					UEdGraphPin* ValuePin = AssignNode->GetValuePin();
					bool bHandledNullDefault = false;
					if (!Connect(Temporary->GetVariablePin(), AssignNode->GetVariablePin(), Error) ||
						!SetExactNullObjectInputDefault(Value, ValuePin, Context, bHandledNullDefault, Error) ||
						(!bHandledNullDefault && (Source == nullptr || !Connect(Source, ValuePin, Error))) ||
						(bExactNullClassOutput && !bHandledNullDefault) || ExecIn == nullptr || Then == nullptr)
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Source output parameter '%s.%s' could not be assigned to exact typed storage."),
							*Context.FunctionName, *Name);
						return false;
					}
					if (!ChainStatementExecution(Out, ExecIn, Then, Error)) return false;
					Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
					return true;
				}
				if (Context.TemporaryLocalTypes != nullptr)
				{
					if (Opcode == TEXT("EX_LetValueOnPersistentFrame")) Context.PersistentLocals.Add(Name);
					UK2Node_TemporaryVariable* Temp = FindOrCreateTemporaryLocal(Context, Name, Error);
					if (Temp == nullptr) return false;
					UK2Node_AssignmentStatement* AssignNode = AddNode<UK2Node_AssignmentStatement>(Context);
					AssignNode->AllocateDefaultPins();
					UEdGraphPin* ExecIn = AssignNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
					UEdGraphPin* Then = AssignNode->GetThenPin();
					if (!Connect(Temp->GetVariablePin(), AssignNode->GetVariablePin(), Error)) return false;
					UEdGraphPin* ValueInput = AssignNode->GetValuePin();
					bool bHandledNullDefault = false;
					if (!SetExactNullObjectInputDefault(Value, ValueInput, Context, bHandledNullDefault, Error)) return false;
					bool bHandledFKeyLiteral = false;
					if (!bHandledNullDefault && !SetExactFKeyLiteralInputDefault(Value, ValueInput, Context, bHandledFKeyLiteral, Error)) return false;
					if (!bHandledNullDefault && !bHandledFKeyLiteral && (!EmitExpression(Value, Context, Source, Error) || !Connect(Source, ValueInput, Error))) return false;
					if (ExecIn == nullptr || Then == nullptr)
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Temporary local '%s' could not be assigned in the source EventGraph."), *Name);
						return false;
					}
					if (!ChainStatementExecution(Out, ExecIn, Then, Error)) return false;
					Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
					return true;
				}
				FMemberReference Reference;
				if (!BuildLocalReference(Context, Name, Reference, Error)) return false;
				UK2Node_VariableSet* SetNode = AddNode<UK2Node_VariableSet>(Context);
				SetNode->VariableReference = Reference;
				SetNode->AllocateDefaultPins();
				UEdGraphPin* Input = SetNode->FindPin(FName(*Name), EGPD_Input);
				bool bHandledNullDefault = false;
				if (!SetExactNullObjectInputDefault(Value, Input, Context, bHandledNullDefault, Error)) return false;
				bool bHandledFKeyLiteral = false;
				if (!bHandledNullDefault && !SetExactFKeyLiteralInputDefault(Value, Input, Context, bHandledFKeyLiteral, Error)) return false;
				if (!bHandledNullDefault && !bHandledFKeyLiteral && (!EmitExpression(Value, Context, Source, Error) || !Connect(Source, Input, Error))) return false;
				if (!ChainStatementExecution(Out, SetNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input),
					SetNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output), Error)) return false;
				Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
				return true;
			}
			if (TargetOp == TEXT("struct_member") || TargetOp == TEXT("EX_StructMemberContext") ||
				TargetOp == TEXT("array_get_by_ref"))
			{
				Out.ExecIn = nullptr;
				Out.ExecOut = nullptr;
				Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
				return true;
			}
			if (TargetOp != TEXT("member") && TargetOp != TEXT("property") && TargetOp != TEXT("instance_variable") && TargetOp != TEXT("EX_InstanceVariable") &&
				TargetOp != TEXT("context") && TargetOp != TEXT("EX_Context") && TargetOp != TEXT("property_lvalue") && TargetOp != TEXT("property_pointer"))
			{
				Error = FString::Printf(TEXT("Assignment lvalue operation '%s' has no confirmed native K2 lowering."), *TargetOp);
				Context.Report->RecordUnsupported(GetOpcodeFamily(Ast), FString::Printf(TEXT("%s.%s assignment target '%s'"), *Context.FunctionName, *GetOpcodeFamily(Ast), *TargetOp));
				return false;
			}
			const TSharedPtr<FJsonObject> Base = ChildObjectAny(Target, { TEXT("base"), TEXT("object"), TEXT("ObjectExpression") });
			UEdGraphPin* BasePin = nullptr;
			if (!Base.IsValid())
			{
				Error = TEXT("Property assignment lacks a base expression.");
				return false;
			}
			if (GetOperation(Base) != TEXT("self") && !EmitExpression(Base, Context, BasePin, Error)) return false;
			FProperty* Property = FindAssignmentProperty(Target, Base, BasePin, Context, Name, Error);
			if (Property == nullptr)
			{
				return false;
			}
			UK2Node_VariableSet* SetNode = AddNode<UK2Node_VariableSet>(Context);
			const bool bSelfContext = GetOperation(Base) == TEXT("self");
			SetNode->SetFromProperty(Property, bSelfContext, Property->GetOwnerClass());
            SetNode->VariableReference = FMemberReference();
            if (bSelfContext) SetNode->VariableReference.SetSelfMember(Property->GetFName());
            else SetNode->VariableReference.SetExternalMember(Property->GetFName(), Property->GetOwnerClass());
			SetNode->AllocateDefaultPins();
			if (!bSelfContext)
			{
				UEdGraphPin* SelfPin = SetNode->FindPin(UEdGraphSchema_K2::PN_Self, EGPD_Input);
				if (SelfPin == nullptr || BasePin == nullptr || !Connect(BasePin, SelfPin, Error))
				{
					if (Error.IsEmpty()) Error = FString::Printf(TEXT("Property setter '%s' has no exact object-context pins."), *Name);
					return false;
				}
			}
			UEdGraphPin* ValuePin = nullptr;
			UEdGraphPin* PropertyInput = SetNode->FindPin(FName(*Name), EGPD_Input);
			bool bHandledNullDefault = false;
			if (!SetExactNullObjectInputDefault(Value, PropertyInput, Context, bHandledNullDefault, Error)) return false;
			bool bHandledFKeyLiteral = false;
			if (!bHandledNullDefault && !SetExactFKeyLiteralInputDefault(Value, PropertyInput, Context, bHandledFKeyLiteral, Error)) return false;
			if (!bHandledNullDefault && !bHandledFKeyLiteral && (!EmitExpression(Value, Context, ValuePin, Error) || !Connect(ValuePin, PropertyInput, Error))) return false;
			if (!ChainStatementExecution(Out, SetNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input),
				SetNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output), Error)) return false;
			Context.Report->RecordEmitted(GetOpcodeFamily(Ast));
			return true;
		}

		bool GetControlTarget(const TSharedPtr<FJsonObject>& Statement, FStatementEmission& Out, FEmitContext& Context, FString& Error)
		{
			const TSharedPtr<FJsonObject> ControlFlow = ChildObject(Statement, TEXT("controlFlow"));
			const TArray<TSharedPtr<FJsonValue>> Targets = ArrayFieldAny(ControlFlow, { TEXT("targets") });
			if (Targets.Num() != 1)
			{
				Error = FString::Printf(TEXT("Control-flow opcode '%s' needs one exact target statement index; source only recorded %d target(s)."), *Out.Opcode, Targets.Num());
				return false;
			}
			TSharedPtr<FJsonObject> Target;
			if (!TryObjectValue(Targets[0], Target))
			{
				Error = TEXT("Control-flow target is not an object.");
				return false;
			}
			int32 TargetOffset = INDEX_NONE;
			if (!TryNumber(Target, TEXT("targetVMOffset"), TargetOffset))
			{
				TryNumber(Target, TEXT("bytecodeOffset"), TargetOffset);
			}
			if (TargetOffset == INDEX_NONE)
			{
				Error = FString::Printf(TEXT("Control-flow opcode '%s' has no exact source VM byte offset."), *Out.Opcode);
				return false;
			}
			const int32* TargetIndex = Context.StatementIndexBySourceOffset.Find(TargetOffset);
			if (TargetIndex == nullptr)
			{
				Error = FString::Printf(TEXT("Control-flow byte offset %d does not map to an exact source statement start in '%s'."), TargetOffset, *Context.FunctionName);
				return false;
			}
			int32 DeclaredStatementIndex = INDEX_NONE;
			if (TryNumber(Target, TEXT("targetStatementIndex"), DeclaredStatementIndex) && DeclaredStatementIndex != INDEX_NONE)
			{
				const FStatementEmission& Mapped = Context.Statements[*TargetIndex];
				if (Mapped.BytecodeIndex != DeclaredStatementIndex && *TargetIndex != DeclaredStatementIndex)
				{
					Error = FString::Printf(TEXT("Control-flow target byte offset %d maps to statement index %d, but descriptor declares %d."),
						TargetOffset, *TargetIndex, DeclaredStatementIndex);
					return false;
				}
			}
			Out.JumpTarget = *TargetIndex;
			return true;
		}

		bool IsSafeEntryDispatchPrefixNoOp(const FString& Op)
		{
			return Op == TEXT("none") || Op == TEXT("nothing") || Op == TEXT("EX_Nothing");
		}

		bool BuildEntryDispatchPrefixStack(FEmitContext& Context,
			const TArray<TSharedPtr<FJsonObject>>& OrderedStatements, int32 DispatchStatementIndex,
			TArray<int32>& OutStack, FString& Error)
		{
			OutStack.Reset();
			if (DispatchStatementIndex < 0 || DispatchStatementIndex >= OrderedStatements.Num() ||
				Context.Statements.Num() != OrderedStatements.Num())
			{
				Error = TEXT("The exact event-entry dispatch prefix is outside the prepared source statement index.");
				return false;
			}

			for (int32 Index = 0; Index < DispatchStatementIndex; ++Index)
			{
				const TSharedPtr<FJsonObject>& Statement = OrderedStatements[Index];
				const FString Op = GetOperation(Context.Statements[Index].Ast);
				if (Op == TEXT("push_execution_flow"))
				{
					FStatementEmission PushTarget;
					PushTarget.Opcode = Context.Statements[Index].Opcode;
					if (!GetControlTarget(Statement, PushTarget, Context, Error)) return false;
					OutStack.Add(PushTarget.JumpTarget);
					continue;
				}
				if (IsSafeEntryDispatchPrefixNoOp(Op)) continue;

				Error = FString::Printf(TEXT("Ubergraph prefix statement %d ('%s') before the exact computed event dispatch has an effect that direct event routing cannot preserve."),
					Context.Statements[Index].BytecodeIndex, *Op);
				return false;
			}
			return true;
		}

		bool ResolveExecutionFlowStack(FEmitContext& Context, const TArray<TSharedPtr<FJsonObject>>& OrderedStatements,
			const TArray<int32>& EntryStatementIndices, FString& Error,
			const FEventEntryDispatchIdentity* EventEntryDispatchIdentity = nullptr)
		{
			struct FFlowState
			{
				int32 StatementIndex = INDEX_NONE;
				TArray<int32> ReturnStack;
				int32 JumpTargetState = INDEX_NONE;
				int32 FallthroughState = INDEX_NONE;
				bool bJump = false;
				bool bConditionalJump = false;
				bool bReturn = false;
				bool bStructuralEntryDispatch = false;
			};
			const TArray<FStatementEmission> SourceStatements = Context.Statements;
			TArray<FFlowState> States;
			TMap<FString, int32> StateIndexByKey;
			// Symbolically following all branch combinations can make a push loop
			// unbounded even when the VM path is bounded by runtime data. Reject
			// that graph explicitly, freeing its temporary states and continuing
			// the corpus, instead of exhausting the editor process's commit.
			const int32 StateBudget = FMath::Clamp(SourceStatements.Num() * 8, 4096, 65536);
			constexpr int32 StackDepthBudget = 128;
			bool bExpansionLimited = false;
			auto MakeStateKey = [](int32 StatementIndex, const TArray<int32>& ReturnStack)
			{
				FString Key = FString::Printf(TEXT("%d|"), StatementIndex);
				for (int32 TargetIndex : ReturnStack) Key += FString::Printf(TEXT("%d,"), TargetIndex);
				return Key;
			};
			auto AddState = [&](int32 StatementIndex, const TArray<int32>& ReturnStack) -> int32
			{
				if (!SourceStatements.IsValidIndex(StatementIndex)) return INDEX_NONE;
				if (bExpansionLimited) return INDEX_NONE;
				if (ReturnStack.Num() > StackDepthBudget || States.Num() >= StateBudget ||
					((States.Num() & 511) == 0 && FPlatformMemory::GetStats().AvailableVirtual < 1024ull * 1024ull * 1024ull))
				{
					bExpansionLimited = true;
					Error = FString::Printf(TEXT("Execution-flow expansion of '%s' exceeded its bounded analysis budget: states=%d/%d, stack=%d/%d, source bytecodeIndex=%d. Graph remains unresolved; no partial body is saved."),
						*Context.FunctionName, States.Num(), StateBudget, ReturnStack.Num(), StackDepthBudget, SourceStatements[StatementIndex].BytecodeIndex);
					return INDEX_NONE;
				}
				const FString Key = MakeStateKey(StatementIndex, ReturnStack);
				if (const int32* Existing = StateIndexByKey.Find(Key)) return *Existing;
				FFlowState NewState;
				NewState.StatementIndex = StatementIndex;
				NewState.ReturnStack = ReturnStack;
				const int32 Index = States.Add(MoveTemp(NewState));
				StateIndexByKey.Add(Key, Index);
				return Index;
			};
			int32 DispatchStatementIndex = INDEX_NONE;
			Context.EventEntrySeedStack.Reset();
			if (EventEntryDispatchIdentity != nullptr)
			{
				if (EntryStatementIndices.Num() == 0 ||
					!FindOrderedEntryDispatchIndex(OrderedStatements, *EventEntryDispatchIdentity, DispatchStatementIndex, Error))
				{
					if (Error.IsEmpty()) Error = TEXT("The exact computed event dispatch has no verified wrapper routes.");
					return false;
				}
				for (int32 EntryIndex : EntryStatementIndices)
				{
					if (!SourceStatements.IsValidIndex(EntryIndex) || EntryIndex <= DispatchStatementIndex)
					{
						Error = FString::Printf(TEXT("Event route target %d is outside the source statements after the exact dispatch prefix."), EntryIndex);
						return false;
					}
				}
				if (!BuildEntryDispatchPrefixStack(Context, OrderedStatements, DispatchStatementIndex,
					Context.EventEntrySeedStack, Error)) return false;
				if (!SourceStatements.IsValidIndex(0))
				{
					Error = TEXT("The exact ubergraph dispatch prefix has no source statement zero.");
					return false;
				}
				AddState(0, TArray<int32>());
			}
		else
		{
			for (int32 EntryIndex : EntryStatementIndices)
			{
				if (!SourceStatements.IsValidIndex(EntryIndex))
				{
					Error = FString::Printf(TEXT("Execution-flow entry statement index %d is outside '%s'."), EntryIndex, *Context.FunctionName);
					return false;
				}
				AddState(EntryIndex, TArray<int32>());
			}
			}

			int32 QueueCursor = 0;
			bool bReachedExactDispatch = false;
			bool bInvalidDispatchReentry = false;
			while (QueueCursor < States.Num() && !bExpansionLimited)
			{
				const int32 StateIndex = QueueCursor++;
				const FFlowState State = States[StateIndex];
				if (!SourceStatements.IsValidIndex(State.StatementIndex) || !OrderedStatements.IsValidIndex(State.StatementIndex)) continue;
				const FStatementEmission& Current = SourceStatements[State.StatementIndex];
				const FString Op = GetOperation(Current.Ast);
				const TSharedPtr<FJsonObject>& SourceStatement = OrderedStatements[State.StatementIndex];
				auto AddTransition = [&](int32 TargetStatementIndex, const TArray<int32>& Stack, bool bJumpEdge)
				{
					if (EventEntryDispatchIdentity != nullptr && TargetStatementIndex == DispatchStatementIndex &&
						State.StatementIndex != DispatchStatementIndex - 1)
					{
						Error = TEXT("A source control-flow edge re-enters the root computed event dispatch after an event body has begun.");
						bInvalidDispatchReentry = true;
						return;
					}
					const int32 TargetState = AddState(TargetStatementIndex, Stack);
					if (TargetState == INDEX_NONE) return;
					if (bJumpEdge) States[StateIndex].JumpTargetState = TargetState;
					else States[StateIndex].FallthroughState = TargetState;
				};

				if (EventEntryDispatchIdentity != nullptr && State.StatementIndex == DispatchStatementIndex)
				{
					if (!IsComputedJumpOperation(Op) || !IsStatementIdentityMatch(SourceStatement, *EventEntryDispatchIdentity) ||
						State.ReturnStack != Context.EventEntrySeedStack)
					{
						Error = TEXT("The computed event dispatch was reached with a different source identity or execution-flow prefix stack.");
						return false;
					}
					States[StateIndex].bStructuralEntryDispatch = true;
					bReachedExactDispatch = true;
					for (int32 EntryIndex : EntryStatementIndices) AddState(EntryIndex, State.ReturnStack);
					continue;
				}

				if (Op == TEXT("push_execution_flow"))
				{
					FStatementEmission PushTarget;
					PushTarget.Opcode = Current.Opcode;
					if (!GetControlTarget(SourceStatement, PushTarget, Context, Error)) return false;
					TArray<int32> PushedStack = State.ReturnStack;
					PushedStack.Add(PushTarget.JumpTarget);
					AddTransition(State.StatementIndex + 1, PushedStack, false);
					continue;
				}
				if (Op == TEXT("pop_execution_flow") || Op == TEXT("pop_execution_flow_if_not"))
				{
					if (State.ReturnStack.Num() == 0)
					{
						Error = FString::Printf(TEXT("%s at statement %d pops an empty source execution-flow stack."), *Op,
							Current.BytecodeIndex);
						return false;
					}
					const int32 ResumeIndex = State.ReturnStack.Last();
					TArray<int32> PoppedStack = State.ReturnStack;
					PoppedStack.Pop();
					if (Op == TEXT("pop_execution_flow"))
					{
						States[StateIndex].bJump = true;
						AddTransition(ResumeIndex, PoppedStack, true);
					}
					else
					{
						States[StateIndex].bConditionalJump = true;
						AddTransition(ResumeIndex, PoppedStack, true);
						AddTransition(State.StatementIndex + 1, State.ReturnStack, false);
					}
					continue;
				}
				if (IsJumpOperation(Op))
				{
					FStatementEmission Jump;
					Jump.Opcode = Current.Opcode;
					if (!GetControlTarget(SourceStatement, Jump, Context, Error)) return false;
					States[StateIndex].bJump = true;
					AddTransition(Jump.JumpTarget, State.ReturnStack, true);
					continue;
				}
				if (IsConditionalJumpOperation(Op))
				{
					FStatementEmission Jump;
					Jump.Opcode = Current.Opcode;
					if (!GetControlTarget(SourceStatement, Jump, Context, Error)) return false;
					States[StateIndex].bConditionalJump = true;
					AddTransition(Jump.JumpTarget, State.ReturnStack, true);
					AddTransition(State.StatementIndex + 1, State.ReturnStack, false);
					continue;
				}
				if (IsReturnOperation(Op))
				{
					States[StateIndex].bReturn = true;
					continue;
				}
				AddTransition(State.StatementIndex + 1, State.ReturnStack, false);
			}
			if (bExpansionLimited)
			{
				Context.Report->RecordUnsupported(TEXT("execution_flow_expansion_limit"), Error);
				return false;
			}
			if (bInvalidDispatchReentry) return false;
			if (EventEntryDispatchIdentity != nullptr && !bReachedExactDispatch)
			{
				Error = TEXT("The exact computed event dispatch is not reachable from its validated source prefix.");
				return false;
			}

			TArray<FStatementEmission> ExpandedStatements;
			TMap<int32, int32> ExpandedIndexByState;
			Context.StateVariantsBySourceStatement.Reset();
			Context.EventEntrySeedVariantBySourceStatement.Reset();
			Context.EntryStatementIndex = INDEX_NONE;
			for (int32 StateIndex = 0; StateIndex < States.Num(); ++StateIndex)
			{
				const FFlowState& State = States[StateIndex];
				FStatementEmission Expanded = SourceStatements[State.StatementIndex];
				Expanded.SourceStatementIndex = State.StatementIndex;
				Expanded.IncomingExecutionStack = State.ReturnStack;
				Expanded.JumpTarget = INDEX_NONE;
				Expanded.FallthroughTarget = INDEX_NONE;
				Expanded.bJump = State.bJump;
				Expanded.bConditionalJump = State.bConditionalJump;
				Expanded.bReturn = State.bReturn;
				Expanded.bStructuralEntryDispatch = State.bStructuralEntryDispatch;
				const int32 ExpandedIndex = ExpandedStatements.Add(MoveTemp(Expanded));
				ExpandedIndexByState.Add(StateIndex, ExpandedIndex);
				Context.StateVariantsBySourceStatement.FindOrAdd(State.StatementIndex).Add(ExpandedIndex);
				if (State.ReturnStack == Context.EventEntrySeedStack &&
					!Context.EventEntrySeedVariantBySourceStatement.Contains(State.StatementIndex))
				{
					Context.EventEntrySeedVariantBySourceStatement.Add(State.StatementIndex, ExpandedIndex);
				}
			}
			for (int32 StateIndex = 0; StateIndex < States.Num(); ++StateIndex)
			{
				FStatementEmission& Expanded = ExpandedStatements[ExpandedIndexByState.FindChecked(StateIndex)];
				const FFlowState& State = States[StateIndex];
				if (State.JumpTargetState != INDEX_NONE)
				{
					Expanded.JumpTarget = ExpandedIndexByState.FindChecked(State.JumpTargetState);
				}
				if (State.FallthroughState != INDEX_NONE)
				{
					Expanded.FallthroughTarget = ExpandedIndexByState.FindChecked(State.FallthroughState);
				}
			}
			if (States.Num() > 0) Context.EntryStatementIndex = ExpandedIndexByState.FindChecked(0);
			Context.Statements = MoveTemp(ExpandedStatements);
			return true;
		}

		bool EmitStatementNode(const TSharedPtr<FJsonObject>& Statement, FEmitContext& Context, FStatementEmission& Out, FString& Error)
		{
			FScopedActiveStatement ActiveStatementScope(Context.ActiveStatement, &Out);
			Out.Ast = ChildObject(Statement, TEXT("ast"));
			if (!Out.Ast.IsValid()) Out.Ast = Statement;
			Out.Opcode = StringFieldAny(Statement, { TEXT("opcode"), TEXT("source_opcode") });
			if (Out.Opcode.IsEmpty()) Out.Opcode = GetOpcodeFamily(Out.Ast);
			Out.Op = GetOperation(Out.Ast);
			TryNumber(Statement, TEXT("bytecodeIndex"), Out.BytecodeIndex);
			if (Out.BytecodeIndex == INDEX_NONE) TryNumber(Statement, TEXT("index"), Out.BytecodeIndex);
			if (IsComputedJumpOperation(Out.Op))
			{
				if (Context.bHasEventEntryDispatchIdentity &&
					IsStatementIdentityMatch(Statement, Context.EventEntryDispatchIdentity) &&
					Out.SourceOffset == Context.EventEntryDispatchIdentity.SourceOffset &&
					Out.BytecodeIndex == Context.EventEntryDispatchIdentity.BytecodeIndex)
				{
					Out.bStructuralEntryDispatch = true;
					Context.Report->RecordEmitted(TEXT("ubergraph_entry_dispatch_replaced_by_exact_event_routes"));
					return true;
				}
				Error = FString::Printf(TEXT("Computed jump '%s' is not the exact source statement admitted by the fully verified ubergraph event routes."), *Out.Opcode);
				Context.Report->RecordUnsupported(Out.Opcode, FString::Printf(TEXT("%s.%s computed control target"), *Context.FunctionName, *Out.Opcode));
				return false;
			}
			if (GetOpcodeFamily(Out.Ast) == TEXT("EX_BindDelegate"))
			{
				return EmitBindDelegateStatement(Out.Ast, Context, Out, Error);
			}
			if (IsMulticastMutation(Out.Op)) return EmitMulticastMutation(Out.Ast, Context, Out, Error);
			if (IsAssignmentOperation(Out.Op))
			{
				if (Out.Op == TEXT("set_array") || Out.Op == TEXT("EX_SetArray") ||
					Out.Op == TEXT("set_map") || Out.Op == TEXT("EX_SetMap"))
				{
					const bool bArray = Out.Op == TEXT("set_array") || Out.Op == TEXT("EX_SetArray");
					TSharedPtr<FJsonObject> Target = ChildObjectAny(Out.Ast,
						bArray ? TArray<FString>{ TEXT("AssigningProperty") } : TArray<FString>{ TEXT("MapProperty") });
					const TArray<TSharedPtr<FJsonValue>> Elements = ArrayFieldAny(Out.Ast, { TEXT("Elements") });
					if (!Target.IsValid())
					{
						Error = FString::Printf(TEXT("%s has no exact serialized container target expression."), *Out.Opcode);
						return false;
					}
					TSharedPtr<FJsonObject> Value = MakeShared<FJsonObject>();
					Value->SetStringField(TEXT("op"), bArray ? TEXT("array_const") : TEXT("map_const"));
					Value->SetStringField(TEXT("source_opcode"), bArray ? TEXT("EX_ArrayConst") : TEXT("EX_MapConst"));
					if (bArray)
					{
						TSharedPtr<FJsonObject> ValueFields = MakeShared<FJsonObject>();
						ValueFields->SetArrayField(TEXT("Elements"), Elements);
						Value->SetObjectField(TEXT("source_fields"), ValueFields);
					}
					else
					{
						if ((Elements.Num() % 2) != 0)
						{
						Error = FString::Printf(TEXT("%s serializes %d map operands, not exact key/value pairs."), *Out.Opcode, Elements.Num());
							return false;
						}
						TArray<TSharedPtr<FJsonValue>> Entries;
						for (int32 ElementIndex = 0; ElementIndex < Elements.Num(); ElementIndex += 2)
						{
							TSharedPtr<FJsonObject> KeyExpression;
							TSharedPtr<FJsonObject> ValueExpression;
							if (!TryObjectValue(Elements[ElementIndex], KeyExpression) ||
								!TryObjectValue(Elements[ElementIndex + 1], ValueExpression))
							{
								Error = FString::Printf(TEXT("%s key/value operands are not exact expression ASTs."), *Out.Opcode);
								return false;
							}
							TSharedPtr<FJsonObject> Entry = MakeShared<FJsonObject>();
							Entry->SetObjectField(TEXT("key"), KeyExpression);
							Entry->SetObjectField(TEXT("value"), ValueExpression);
							Entries.Add(MakeShared<FJsonValueObject>(Entry));
						}
						Value->SetArrayField(TEXT("entries"), Entries);
					}
					TSharedPtr<FJsonObject> SyntheticAssignment = MakeShared<FJsonObject>();
					SyntheticAssignment->SetStringField(TEXT("op"), TEXT("assign"));
					SyntheticAssignment->SetStringField(TEXT("source_opcode"), Out.Opcode);
					SyntheticAssignment->SetObjectField(TEXT("target"), Target);
					SyntheticAssignment->SetObjectField(TEXT("value"), Value);
					return EmitAssignment(SyntheticAssignment, Context, Out, Error);
				}
				return EmitAssignment(Out.Ast, Context, Out, Error);
			}
			if (GetOpcodeFamily(Out.Ast) == TEXT("EX_CallMulticastDelegate"))
			{
				return EmitMulticastDelegateCall(Out.Ast, Context, Out, Error);
			}
			if (IsCallOperation(Out.Op) || Out.Op == TEXT("latent_call") || Out.Op == TEXT("context") || Out.Op == TEXT("class_context"))
			{
				UK2Node* CallNode = EmitCallNode(Out.Ast, Context, Error, &Out);
				if (CallNode == nullptr)
				{
					UE_LOG(LogTemp, Warning, TEXT("Call statement '%s' could not be resolved (%s). Skipping call."), *Out.Op, *Error);
					Out.ExecIn = nullptr;
					Out.ExecOut = nullptr;
					Context.Report->RecordUnsupported(Out.Op, FString::Printf(
                        TEXT("%s bytecodeIndex=%d call='%s.%s': %s"), *Context.FunctionObjectPath, Out.BytecodeIndex,
                        *ExactOwnerPath(Out.Ast), *ExactFunctionName(Out.Ast), *Error));
					return true;
				}
				if (!CallNode->IsNodePure())
				{
					if (Out.ExecIn == nullptr) Out.ExecIn = CallNode->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
					if (Out.ExecOut == nullptr) Out.ExecOut = CallNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
					if (Out.ExecIn == nullptr || Out.ExecOut == nullptr)
					{
						UFunction* TargetFunction = GetEmittedCallTargetFunction(CallNode);
						FString PinSummary;
						for (const UEdGraphPin* Pin : CallNode->Pins)
						{
							if (Pin == nullptr) continue;
						if (!PinSummary.IsEmpty()) PinSummary += TEXT(",");
						PinSummary += FString::Printf(TEXT("%s:%s"), *Pin->PinName.ToString(),
							Pin->Direction == EGPD_Input ? TEXT("in") : TEXT("out"));
						}
						const FString SourceOwnerPath = ExactOwnerPath(Out.Ast).IsEmpty() && Context.Blueprint != nullptr && Context.Blueprint->GeneratedClass != nullptr
							? Context.Blueprint->GeneratedClass->GetPathName() : ExactOwnerPath(Out.Ast);
						Error = FString::Printf(TEXT("Impure source call '%s' opcode=%s in %s.%s lacks UE4.27 execute/then pins; sourceOwner=%s target=%s targetOwner=%s targetFlags=0x%08x nodePure=%d nodeClass=%s pins=[%s]."),
							*GetEmittedCallName(CallNode), *Out.Opcode, *Context.FunctionObjectPath, *Context.FunctionName,
							*SourceOwnerPath, TargetFunction ? *TargetFunction->GetPathName() : TEXT("<unresolved>"),
							TargetFunction && TargetFunction->GetOuterUClass() ? *TargetFunction->GetOuterUClass()->GetPathName() : TEXT("<none>"),
							TargetFunction ? uint32(TargetFunction->FunctionFlags) : 0u, CallNode->IsNodePure() ? 1 : 0,
							*CallNode->GetClass()->GetPathName(), *PinSummary);
						return false;
					}
				}
				return true;
			}
			if (Out.Op == TEXT("context_fail_silent"))
			{
				Error = TEXT("EX_Context_FailSilent has null-context skip semantics that are not represented by a direct call node.");
				Context.Report->RecordUnsupported(Out.Opcode, FString::Printf(TEXT("%s requires explicit null-context control flow"), *Context.FunctionName));
				return false;
			}
			if (IsConditionalJumpOperation(Out.Op))
			{
				const TSharedPtr<FJsonObject> ConditionJson = ChildObjectAny(Out.Ast, { TEXT("condition"), TEXT("BooleanExpression"), TEXT("expression") });
				UEdGraphPin* Condition = nullptr;
				if (!ConditionJson.IsValid() || !EmitExpression(ConditionJson, Context, Condition, Error))
				{
					if (Error.IsEmpty()) Error = TEXT("Conditional jump has no exact condition expression.");
					return false;
				}
				UK2Node_IfThenElse* BranchNode = AddNode<UK2Node_IfThenElse>(Context);
				BranchNode->AllocateDefaultPins();
				if (!Connect(Condition, BranchNode->GetConditionPin(), Error)) return false;
				if (!ChainStatementIntoBranch(Out, BranchNode->GetExecPin(), Error)) return false;
				Out.TrueOut = BranchNode->GetThenPin();
				Out.FalseOut = BranchNode->GetElsePin();
				Out.bConditionalJump = true;
				if (Out.JumpTarget == INDEX_NONE && !GetControlTarget(Statement, Out, Context, Error)) return false;
				Context.Report->RecordEmitted(Out.Opcode);
				return true;
			}
			if (IsJumpOperation(Out.Op))
			{
				Out.bJump = true;
				if (Out.JumpTarget == INDEX_NONE && !GetControlTarget(Statement, Out, Context, Error)) return false;
				Context.Report->RecordEmitted(Out.Opcode);
				return true;
			}
			if (IsReturnOperation(Out.Op))
			{
				Out.bReturn = true;
				Context.Report->RecordEmitted(Out.Opcode);
				return true;
			}
			if (Out.Op == TEXT("delegate_call") || Out.Op == TEXT("delegate_add") || Out.Op == TEXT("delegate_remove") ||
				Out.Op == TEXT("EX_CallMulticastDelegate") || Out.Op == TEXT("EX_AddMulticastDelegate") || Out.Op == TEXT("EX_RemoveMulticastDelegate"))
			{
				// Delegate operations require a property identity, target object and signature in the normalized AST.
				// Until all three are explicit, do not create a generic function call or a placeholder node.
				Error = FString::Printf(TEXT("Delegate opcode '%s' lacks a fully resolved generic delegate property/signature binding."), *Out.Opcode);
				Context.Report->RecordUnsupported(Out.Opcode, FString::Printf(TEXT("%s.%s delegate binding"), *Context.FunctionName, *Out.Opcode));
				return false;
			}
			if (Out.Op == TEXT("push_execution_flow"))
			{
				Context.Report->RecordEmitted(Out.Opcode);
				return true;
			}
			if (Out.Op == TEXT("pop_execution_flow"))
			{
				Out.bJump = true;
				Context.Report->RecordEmitted(Out.Opcode);
				return true;
			}
			if (Out.Op == TEXT("pop_execution_flow_if_not"))
			{
				const TSharedPtr<FJsonObject> ConditionJson = ChildObjectAny(Out.Ast, { TEXT("condition"), TEXT("BooleanExpression"), TEXT("expression") });
				UEdGraphPin* Condition = nullptr;
				if (!ConditionJson.IsValid() || !EmitExpression(ConditionJson, Context, Condition, Error))
				{
					if (Error.IsEmpty()) Error = TEXT("EX_PopExecutionFlowIfNot has no exact BooleanExpression AST.");
					return false;
				}
				UK2Node_IfThenElse* BranchNode = AddNode<UK2Node_IfThenElse>(Context);
				BranchNode->AllocateDefaultPins();
				if (!Connect(Condition, BranchNode->GetConditionPin(), Error)) return false;
				if (!ChainStatementIntoBranch(Out, BranchNode->GetExecPin(), Error)) return false;
				Out.TrueOut = BranchNode->GetThenPin();
				Out.FalseOut = BranchNode->GetElsePin();
				Out.bConditionalJump = true;
				Context.Report->RecordEmitted(Out.Opcode);
				return true;
			}
			if (IsPureExpressionOperation(Out.Op))
			{
				UEdGraphPin* Value = nullptr;
				return EmitExpression(Out.Ast, Context, Value, Error);
			}
			Error = FString::Printf(TEXT("Top-level opcode '%s' has no confirmed generic UE4.27 K2 lowering."), *Out.Opcode);
			Context.Report->RecordUnsupported(Out.Opcode, FString::Printf(TEXT("%s.%s statement operation '%s'"), *Context.FunctionName, *Out.Opcode, *Out.Op));
			return false;
		}

		int32 FindNextExecStatement(FEmitContext& Context, int32 StartIndex, TSet<int32>& Visited)
		{
			int32 CurrentIndex = StartIndex;
			while (Context.Statements.IsValidIndex(CurrentIndex) && !Visited.Contains(CurrentIndex))
			{
				Visited.Add(CurrentIndex);
				FStatementEmission& Statement = Context.Statements[CurrentIndex];
				if (Statement.bReturn || Statement.ExecIn != nullptr || Statement.TrueOut != nullptr) return CurrentIndex;
				CurrentIndex = Statement.bJump ? Statement.JumpTarget : Statement.FallthroughTarget;
			}
			return INDEX_NONE;
		}

		UEdGraphPin* FindStatementExecutionInput(FEmitContext& Context, int32 StartIndex, UEdGraphPin* ReturnExec)
		{
			TSet<int32> Visited;
			const int32 StatementIndex = FindNextExecStatement(Context, StartIndex, Visited);
			if (!Context.Statements.IsValidIndex(StatementIndex)) return nullptr;
			const FStatementEmission& Statement = Context.Statements[StatementIndex];
			return Statement.bReturn ? ReturnExec : Statement.ExecIn;
		}

		bool GetReturnValueForPin(const TSharedPtr<FJsonObject>& FunctionDescriptor, const FString& PinName,
			UEdGraphPin* ResultInput, FEmitContext& Context, UEdGraphPin*& OutValue,
			bool& bOutDefaultHandled, FString& Error)
		{
			bOutDefaultHandled = false;
			if (UK2Node_TemporaryVariable* const* OutputTemporary = Context.FunctionOutputTemporaries.Find(PinName))
			{
				OutValue = (*OutputTemporary)->GetVariablePin();
				if (OutValue != nullptr) return true;
				Error = FString::Printf(TEXT("FunctionResult output '%s.%s' has no source-assigned temporary value pin."),
					*Context.FunctionName, *PinName);
				return false;
			}
			bool bIsOutputParameter = false;
			bool bIsReferenceParameter = false;
			if (!IsExactFunctionOutputParameter(Context, PinName, bIsOutputParameter, bIsReferenceParameter, Error)) return false;
			if (bIsOutputParameter && !bIsReferenceParameter)
			{
				UK2Node_TemporaryVariable* Temporary = FindOrCreateFunctionOutputTemporary(Context, PinName, Error);
				if (Temporary == nullptr) return false;
				OutValue = Temporary->GetVariablePin();
				return OutValue != nullptr;
			}
			if (UEdGraphPin** Alias = Context.ValueAliases.Find(PinName))
			{
				OutValue = *Alias;
				return true;
			}
			const TArray<TSharedPtr<FJsonValue>> ReturnFields = ArrayFieldAny(FunctionDescriptor, { TEXT("returnFields"), TEXT("returns") });
			for (const TSharedPtr<FJsonValue>& Value : ReturnFields)
			{
				TSharedPtr<FJsonObject> Field;
				FString Name;
				if (TryObjectValue(Value, Field) && TryString(Field, TEXT("name"), Name) && Name == PinName)
				{
					TSharedPtr<FJsonObject> Expression = ChildObjectAny(Field, { TEXT("expression"), TEXT("value") });
					if (Expression.IsValid())
					{
						if (!SetExactNullObjectInputDefault(Expression, ResultInput, Context, bOutDefaultHandled, Error)) return false;
						if (bOutDefaultHandled)
						{
						OutValue = nullptr;
						return true;
					}
						return EmitExpression(Expression, Context, OutValue, Error);
					}
				}
			}
			Error = FString::Printf(TEXT("Return field '%s' has no source-backed value expression."), *PinName);
			OutValue = nullptr;
			return false;
		}

		bool WireControlFlow(FEmitContext& Context, const TSharedPtr<FJsonObject>& FunctionDescriptor, FString& Error)
		{
			UEdGraphPin* EntryThen = Context.Entry->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output);
			if (EntryThen == nullptr)
			{
				Error = TEXT("Function entry has no exact execution output pin.");
				return false;
			}
			UEdGraphPin* ResultExec = Context.Result ? Context.Result->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input) : nullptr;
			if (ResultExec != nullptr)
			{
				ResultExec->BreakAllPinLinks();
			}

			if (Context.Result != nullptr)
			{
				for (UEdGraphPin* Pin : Context.Result->Pins)
				{
					if (Pin->Direction != EGPD_Input || Pin == ResultExec || Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec) continue;
					if (TSharedPtr<FJsonObject>* NullOutput = Context.NullOutputValues.Find(Pin->PinName.ToString()))
					{
						bool bHandledNullDefault = false;
						if (!SetExactNullObjectInputDefault(*NullOutput, Pin, Context, bHandledNullDefault, Error)) return false;
						if (!bHandledNullDefault)
						{
							Error = FString::Printf(TEXT("Source EX_NoObject output '%s.%s' has no exact nullable class result input."),
								*Context.FunctionName, *Pin->PinName.ToString());
							return false;
						}
						continue;
					}
					UEdGraphPin* Value = nullptr;
					bool bHandledReturnDefault = false;
					if (!GetReturnValueForPin(FunctionDescriptor, Pin->PinName.ToString(), Pin, Context, Value,
						bHandledReturnDefault, Error))
					{
						return false;
					}
					if (bHandledReturnDefault) continue;
					if (Value == nullptr || !Connect(Value, Pin, Error))
					{
						if (Error.IsEmpty()) Error = FString::Printf(TEXT("Function result '%s.%s' has no exact connected source value."),
							*Context.FunctionName, *Pin->PinName.ToString());
						return false;
					}
				}
			}

			TSet<int32> EntryVisited;
			const int32 FirstStatement = FindNextExecStatement(Context, Context.EntryStatementIndex, EntryVisited);
			if (FirstStatement == INDEX_NONE)
			{
				if (Context.Result != nullptr && ResultExec != nullptr) return Connect(EntryThen, ResultExec, Error);
				return true;
			}
			FStatementEmission& First = Context.Statements[FirstStatement];
			UEdGraphPin* FirstIn = First.bReturn ? ResultExec : First.ExecIn;
			if (First.bConditionalJump) FirstIn = First.ExecIn;
			if (FirstIn != nullptr && !Connect(EntryThen, FirstIn, Error)) return false;

			for (int32 Index = 0; Index < Context.Statements.Num(); ++Index)
			{
				FStatementEmission& Statement = Context.Statements[Index];
				if (Statement.bJump || Statement.bConditionalJump || Statement.bReturn || Statement.ExecOut == nullptr) continue;
				if (Statement.FallthroughTarget == INDEX_NONE)
				{
					if (Context.Result != nullptr && ResultExec != nullptr && !Connect(Statement.ExecOut, ResultExec, Error)) return false;
					continue;
				}
				UEdGraphPin* TargetIn = FindStatementExecutionInput(Context, Statement.FallthroughTarget, ResultExec);
				if (TargetIn != nullptr && !Connect(Statement.ExecOut, TargetIn, Error)) return false;
			}

			for (int32 Index = 0; Index < Context.Statements.Num(); ++Index)
			{
				FStatementEmission& Statement = Context.Statements[Index];
				if (!Statement.bConditionalJump) continue;
				if (Statement.JumpTarget == INDEX_NONE)
				{
					Error = TEXT("Conditional jump has no resolved target statement index.");
					return false;
				}
				if (!Context.Statements.IsValidIndex(Statement.JumpTarget))
				{
					Error = TEXT("Conditional jump target index was not found in the exact source-offset statement map.");
					return false;
				}
				UEdGraphPin* TakenPin = Statement.FalseOut;
				if (Statement.Opcode == TEXT("EX_JumpIf")) TakenPin = Statement.TrueOut;
				UEdGraphPin* TargetIn = FindStatementExecutionInput(Context, Statement.JumpTarget, ResultExec);
				if (TargetIn != nullptr && !Connect(TakenPin, TargetIn, Error)) return false;
				if (Statement.FallthroughTarget != INDEX_NONE)
				{
					UEdGraphPin* FallthroughIn = FindStatementExecutionInput(Context, Statement.FallthroughTarget, ResultExec);
					UEdGraphPin* FallthroughPin = Statement.Opcode == TEXT("EX_JumpIf") ? Statement.FalseOut : Statement.TrueOut;
					if (FallthroughIn != nullptr && !Connect(FallthroughPin, FallthroughIn, Error)) return false;
				}
			}

			return true;
		}

		bool WireEventGraphControlFlow(FEmitContext& Context, FString& Error)
		{
			for (int32 Index = 0; Index < Context.Statements.Num(); ++Index)
			{
				FStatementEmission& Statement = Context.Statements[Index];
				if (Statement.bJump || Statement.bConditionalJump || Statement.bReturn || Statement.ExecOut == nullptr ||
					Statement.FallthroughTarget == INDEX_NONE) continue;
				UEdGraphPin* TargetIn = FindStatementExecutionInput(Context, Statement.FallthroughTarget, nullptr);
				if (TargetIn != nullptr && !Connect(Statement.ExecOut, TargetIn, Error)) return false;
			}

			for (int32 Index = 0; Index < Context.Statements.Num(); ++Index)
			{
				FStatementEmission& Statement = Context.Statements[Index];
				if (!Statement.bConditionalJump) continue;
				if (!Context.Statements.IsValidIndex(Statement.JumpTarget))
				{
					Error = FString::Printf(TEXT("EventGraph conditional source statement %d has no exact target block."), Statement.BytecodeIndex);
					return false;
				}
				UEdGraphPin* TakenPin = Statement.Opcode == TEXT("EX_JumpIf") ? Statement.TrueOut : Statement.FalseOut;
				UEdGraphPin* TargetIn = FindStatementExecutionInput(Context, Statement.JumpTarget, nullptr);
				if (TargetIn != nullptr && !Connect(TakenPin, TargetIn, Error)) return false;
				if (Context.Statements.IsValidIndex(Statement.FallthroughTarget))
				{
					UEdGraphPin* FallthroughPin = Statement.Opcode == TEXT("EX_JumpIf") ? Statement.FalseOut : Statement.TrueOut;
					UEdGraphPin* FallthroughIn = FindStatementExecutionInput(Context, Statement.FallthroughTarget, nullptr);
					if (FallthroughIn != nullptr && !Connect(FallthroughPin, FallthroughIn, Error)) return false;
				}
			}
			return true;
		}

		bool PrepareStatementIndex(FEmitContext& Context, const TArray<TSharedPtr<FJsonValue>>& SourceStatements,
			const TArray<TSharedPtr<FJsonValue>>& ExecutionOrder, FString& Error)
		{
			TMap<FString, TSharedPtr<FJsonObject>> BySourceId;
			for (const TSharedPtr<FJsonValue>& Value : SourceStatements)
			{
				TSharedPtr<FJsonObject> Statement;
				if (!TryObjectValue(Value, Statement))
				{
					Error = TEXT("A serialized bytecode statement is not an object.");
					return false;
				}
				const FString SourceId = StringFieldAny(Statement, { TEXT("sourceId"), TEXT("source_id") });
				if (!SourceId.IsEmpty())
				{
					if (BySourceId.Contains(SourceId))
					{
						Error = FString::Printf(TEXT("Function '%s' repeats sourceId '%s'."), *Context.FunctionName, *SourceId);
						return false;
					}
					BySourceId.Add(SourceId, Statement);
				}
			}
			TArray<TSharedPtr<FJsonObject>> Ordered;
			if (ExecutionOrder.Num() > 0)
			{
				TSet<FString> SeenIds;
				for (const TSharedPtr<FJsonValue>& Value : ExecutionOrder)
				{
					FString SourceId;
					if (!TryStringValue(Value, SourceId) || !BySourceId.Contains(SourceId) || SeenIds.Contains(SourceId))
					{
						Error = TEXT("genericIR.executionOrder has a missing or duplicate sourceId.");
						return false;
					}
					SeenIds.Add(SourceId);
					Ordered.Add(BySourceId.FindRef(SourceId));
				}
				if (Ordered.Num() != SourceStatements.Num())
				{
					Error = TEXT("genericIR.executionOrder does not cover every serialized source statement exactly once.");
					return false;
				}
			}
			else
			{
				for (const TSharedPtr<FJsonValue>& Value : SourceStatements)
				{
					TSharedPtr<FJsonObject> Statement;
					TryObjectValue(Value, Statement);
					Ordered.Add(Statement);
				}
			}
			Context.Statements.SetNum(Ordered.Num());
			Context.StatementIndexByBytecodeIndex.Reset();
			Context.StatementIndexBySourceOffset.Reset();
			Context.ExpressionReferenceOwners.Reset();
			for (int32 Index = 0; Index < Ordered.Num(); ++Index)
			{
				FStatementEmission& Record = Context.Statements[Index];
				Record.SourceStatementIndex = Index;
				Record.Ast = ChildObject(Ordered[Index], TEXT("ast"));
				if (!Record.Ast.IsValid())
				{
					Error = FString::Printf(TEXT("Statement %d in '%s' has no source AST."), Index, *Context.FunctionName);
					return false;
				}
				TSet<const FJsonObject*> VisitedAstObjects;
				RegisterExpressionReferenceOwners(Record.Ast, nullptr, Context.ExpressionReferenceOwners, VisitedAstObjects);
				Record.Opcode = StringFieldAny(Ordered[Index], { TEXT("opcode"), TEXT("source_opcode") });
				if (Record.Opcode.IsEmpty()) Record.Opcode = GetOpcodeFamily(Record.Ast);
				if (!TryNumber(Ordered[Index], TEXT("bytecodeIndex"), Record.BytecodeIndex)) TryNumber(Ordered[Index], TEXT("index"), Record.BytecodeIndex);
				if (Record.BytecodeIndex == INDEX_NONE) Record.BytecodeIndex = Index;
				if (Context.StatementIndexByBytecodeIndex.Contains(Record.BytecodeIndex))
				{
					Error = FString::Printf(TEXT("Function body repeats bytecodeIndex %d."), Record.BytecodeIndex);
					return false;
				}
				Context.StatementIndexByBytecodeIndex.Add(Record.BytecodeIndex, Index);
				if (!TryNumber(Ordered[Index], TEXT("sourceOffset"), Record.SourceOffset) || Record.SourceOffset < 0)
				{
					Error = FString::Printf(TEXT("Statement %d in '%s' lacks an exact VM source byte offset."), Record.BytecodeIndex, *Context.FunctionName);
					return false;
				}
				if (Context.StatementIndexBySourceOffset.Contains(Record.SourceOffset))
				{
					Error = FString::Printf(TEXT("Function '%s' repeats VM source byte offset %d."), *Context.FunctionName, Record.SourceOffset);
					return false;
				}
				Context.StatementIndexBySourceOffset.Add(Record.SourceOffset, Index);
			}
			return true;
		}

		bool IsSupportedOperation(const FString& Op)
		{
			return IsPureExpressionOperation(Op) || IsAssignmentOperation(Op) || IsJumpOperation(Op) || IsMulticastMutation(Op) ||
				IsConditionalJumpOperation(Op) || IsReturnOperation(Op) || Op == TEXT("latent_call") || Op == TEXT("none") || Op == TEXT("nothing") || Op == TEXT("EX_Nothing") ||
				Op == TEXT("bind_delegate") || Op == TEXT("EX_BindDelegate") ||
				Op == TEXT("property_lvalue") ||
				Op == TEXT("push_execution_flow") || Op == TEXT("pop_execution_flow") || Op == TEXT("pop_execution_flow_if_not");
		}

		bool IsSupportedTopLevelStatement(const FString& Op)
		{
			return IsAssignmentOperation(Op) || IsCallOperation(Op) || IsMulticastMutation(Op) || Op == TEXT("latent_call") ||
				IsJumpOperation(Op) || IsConditionalJumpOperation(Op) || IsReturnOperation(Op) || IsPureExpressionOperation(Op) ||
				Op == TEXT("bind_delegate") || Op == TEXT("EX_BindDelegate") ||
				Op == TEXT("none") || Op == TEXT("nothing") || Op == TEXT("EX_Nothing") || Op == TEXT("EX_EndOfScript") ||
				Op == TEXT("push_execution_flow") || Op == TEXT("pop_execution_flow") || Op == TEXT("pop_execution_flow_if_not");
		}

		void PreflightAstNode(const TSharedPtr<FJsonObject>& Json, const FString& FunctionName,
			FGraphEmissionReport& Report, TSet<const FJsonObject*>& Visited, bool bAllowRootEntryDispatch,
			bool bAllowRootMulticastCall, bool bAllowRootBindDelegate,
			bool bAllowClassDefaultVariable,
			const TSharedPtr<FJsonObject>& FunctionDescriptor)
		{
			if (!Json.IsValid() || Visited.Contains(Json.Get())) return;
			Visited.Add(Json.Get());
			const FString Op = GetOperation(Json);
			const FString Opcode = GetOpcodeFamily(Json);
			const bool bExactNullContextLowering = IsExactNullContextLowering(Json, FunctionName, FunctionDescriptor);
			// Serialized field pointers and VM skip counts are consumed by their
			// parent AST node and do not describe executable K2 expressions.
			if (Op == TEXT("property_pointer") || Op == TEXT("skip_offset_const")) return;
			const bool bEntryDispatch = bAllowRootEntryDispatch && IsComputedJumpOperation(Op);
			if (IsMulticastMutation(Op))
			{
				const bool bClear = Opcode == TEXT("EX_ClearMulticastDelegate");
				if (!bAllowRootBindDelegate ||
					!ChildObjectAny(Json, { bClear ? TEXT("DelegateToClear") : TEXT("Delegate") }).IsValid() ||
					(!bClear && !ChildObjectAny(Json, { TEXT("DelegateToAdd") }).IsValid()))
				{
					Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s multicast mutation lacks its top-level execution position or exact operands"), *FunctionName));
				}
			}
			if (Opcode == TEXT("EX_CallMulticastDelegate") && !bAllowRootMulticastCall)
			{
				Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s multicast delegate invocation is not a top-level execution statement"), *FunctionName));
			}
			else if (Opcode == TEXT("EX_CallMulticastDelegate"))
			{
				const TSharedPtr<FJsonObject> Delegate = ChildObjectAny(Json, { TEXT("Delegate") });
				const TSharedPtr<FJsonObject> Call = ChildObject(Json, TEXT("call"));
				if (!Delegate.IsValid() || !Call.IsValid() ||
					(!Call->Values.Contains(TEXT("args")) && !Call->Values.Contains(TEXT("parameters")) && !Call->Values.Contains(TEXT("arguments"))))
				{
					Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s lacks exact delegate target or serialized argument records"), *FunctionName));
				}
			}
			if (Opcode == TEXT("EX_BindDelegate"))
			{
				FString DelegateFunctionName = StringFieldAny(Json, { TEXT("FunctionName") });
				const TSharedPtr<FJsonObject> DelegateTarget = ChildObjectAny(Json, { TEXT("Delegate") });
				const TSharedPtr<FJsonObject> ObjectTerm = ChildObjectAny(Json, { TEXT("ObjectTerm") });
				if (!bAllowRootBindDelegate)
				{
					Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s delegate binding is not a top-level statement"), *FunctionName));
				}
				else if (DelegateFunctionName.IsEmpty() || DelegateFunctionName == TEXT("None") ||
					!DelegateTarget.IsValid() || GetNodeLabel(DelegateTarget).IsEmpty() || !ObjectTerm.IsValid())
				{
					Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s lacks an exact assignable delegate target, function name, or object operand"), *FunctionName));
				}
			}
			if (Opcode == TEXT("EX_DefaultVariable") &&
				(!bAllowClassDefaultVariable || GetNodeLabel(Json).IsEmpty() || ExactOwnerPath(Json).IsEmpty()))
			{
				Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s default-variable read lacks its exact EX_ClassContext property context"), *FunctionName));
			}
			if (ChildObject(Json, TEXT("null_property_write")).IsValid())
			{
				FString ProofError;
				if (!IsStrictNullPropertyWrite(Json, FunctionDescriptor, ProofError))
				{
					Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s has an invalid null-property-write proof: %s"), *FunctionName, *ProofError));
					return;
				}
				const TSharedPtr<FJsonObject> SourceFields = ChildObject(Json, TEXT("source_fields"));
				const TSharedPtr<FJsonObject> Target = ChildObject(SourceFields, TEXT("VariableExpression"));
				const TSharedPtr<FJsonObject> TargetFields = ChildObject(Target, TEXT("source_fields"));
				const TSharedPtr<FJsonObject> Receiver = ChildObject(TargetFields, TEXT("ObjectExpression"));
				const TSharedPtr<FJsonObject> Value = ChildObject(SourceFields, TEXT("AssignmentExpression"));
				PreflightAstNode(Receiver, FunctionName, Report, Visited, false, false, false, false, FunctionDescriptor);
				PreflightAstNode(Value, FunctionName, Report, Visited, false, false, false, false, FunctionDescriptor);
				return;
			}
			if (Opcode == TEXT("EX_InstanceVariable") && GetNodeLabel(Json).IsEmpty())
			{
				Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s instance-variable read has no exact property path"), *FunctionName));
			}
			if (!Op.IsEmpty() && !bEntryDispatch && !IsSupportedOperation(Op))
			{
				Report.RecordUnsupported(Opcode.IsEmpty() ? Op : Opcode, FString::Printf(TEXT("%s nested AST operation '%s'"), *FunctionName, *Op));
			}
			if (bExactNullContextLowering)
			{
				const TSharedPtr<FJsonObject> SourceFields = ChildObject(Json, TEXT("source_fields"));
				if (!SourceFields.IsValid())
				{
					Report.RecordUnsupported(Opcode, FString::Printf(TEXT("%s exact null-context call lost its source_fields during preflight"), *FunctionName));
					return;
				}
				for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : SourceFields->Values)
				{
					// Only this exact empty FFieldPath/null-owner receiver is represented
					// as a typed null object. The nested call and all other source fields
					// still go through normal preflight.
					if (Field.Key == TEXT("ObjectExpression") || !Field.Value.IsValid()) continue;
					TSharedPtr<FJsonObject> Child;
					if (TryObjectValue(Field.Value, Child))
					{
						PreflightAstNode(Child, FunctionName, Report, Visited, false, false, false, false, FunctionDescriptor);
					}
					else if (Field.Value->Type == EJson::Array)
					{
						for (const TSharedPtr<FJsonValue>& Item : Field.Value->AsArray())
						{
							if (TryObjectValue(Item, Child)) PreflightAstNode(Child, FunctionName, Report, Visited,
								false, false, false, false, FunctionDescriptor);
						}
					}
				}
				return;
			}
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : Json->Values)
			{
				if (Pair.Key == TEXT("source")) continue;
				// The semantic call record repeats the source opcode and argument
				// aliases. Its executable children are already in source_fields.
				if (Pair.Key == TEXT("call") && ChildObject(Json, TEXT("source_fields")).IsValid()) continue;
				if (!Pair.Value.IsValid()) continue;
				TSharedPtr<FJsonObject> Child;
				if (TryObjectValue(Pair.Value, Child))
				{
					const bool bIsClassContextNode = Op == TEXT("class_context") || Opcode == TEXT("EX_ClassContext");
					const bool bDefaultVariableContext =
						(bAllowClassDefaultVariable && Pair.Key == TEXT("ContextExpression")) ||
						(bIsClassContextNode && (Pair.Key == TEXT("ContextExpression") || Pair.Key == TEXT("source_fields")));
					PreflightAstNode(Child, FunctionName, Report, Visited, false, false, false, bDefaultVariableContext, FunctionDescriptor);
				}
				else if (Pair.Value->Type == EJson::Array)
				{
					for (const TSharedPtr<FJsonValue>& Item : Pair.Value->AsArray())
					{
						if (TryObjectValue(Item, Child)) PreflightAstNode(Child, FunctionName, Report, Visited,
							false, false, false, false, FunctionDescriptor);
					}
				}
			}
		}

		bool HasCsvToken(const FString& Text, const FString& Token)
		{
			TArray<FString> Tokens;
			Text.ParseIntoArray(Tokens, TEXT(","), true);
			for (FString Candidate : Tokens)
			{
				Candidate.TrimStartAndEndInline();
				if (Candidate == Token) return true;
			}
			return false;
		}

		bool ParseSourceFunctionFlags(const FString& Text, uint32& OutFlags, FString& Error)
		{
			OutFlags = FUNC_None;
			TArray<FString> Tokens;
			Text.ParseIntoArray(Tokens, TEXT(","), true);
			for (FString Token : Tokens)
			{
				Token.TrimStartAndEndInline();
				if (Token.IsEmpty() || Token == TEXT("FUNC_None")) continue;
				if (Token == TEXT("FUNC_Public")) OutFlags |= FUNC_Public;
				else if (Token == TEXT("FUNC_Private")) OutFlags |= FUNC_Private;
				else if (Token == TEXT("FUNC_Protected")) OutFlags |= FUNC_Protected;
				else if (Token == TEXT("FUNC_Static")) OutFlags |= FUNC_Static;
				else if (Token == TEXT("FUNC_Const")) OutFlags |= FUNC_Const;
				else if (Token == TEXT("FUNC_HasOutParms")) OutFlags |= FUNC_HasOutParms;
				else if (Token == TEXT("FUNC_HasDefaults")) OutFlags |= FUNC_HasDefaults;
				else if (Token == TEXT("FUNC_BlueprintCallable")) OutFlags |= FUNC_BlueprintCallable;
				else if (Token == TEXT("FUNC_BlueprintEvent")) OutFlags |= FUNC_BlueprintEvent;
				else if (Token == TEXT("FUNC_BlueprintPure")) OutFlags |= FUNC_BlueprintPure;
				else if (Token == TEXT("FUNC_Exec")) OutFlags |= FUNC_Exec;
				else if (Token == TEXT("FUNC_Net")) OutFlags |= FUNC_Net;
				else if (Token == TEXT("FUNC_NetReliable")) OutFlags |= FUNC_NetReliable;
				else if (Token == TEXT("FUNC_NetServer")) OutFlags |= FUNC_NetServer;
				else if (Token == TEXT("FUNC_NetClient")) OutFlags |= FUNC_NetClient;
				else if (Token == TEXT("FUNC_NetMulticast")) OutFlags |= FUNC_NetMulticast;
				else if (Token == TEXT("FUNC_Final")) OutFlags |= FUNC_Final;
				else if (Token == TEXT("FUNC_RequiredAPI")) OutFlags |= FUNC_RequiredAPI;
				else if (Token == TEXT("FUNC_BlueprintAuthorityOnly")) OutFlags |= FUNC_BlueprintAuthorityOnly;
				else if (Token == TEXT("FUNC_BlueprintCosmetic")) OutFlags |= FUNC_BlueprintCosmetic;
				else if (Token == TEXT("FUNC_NetRequest")) OutFlags |= FUNC_NetRequest;
				else if (Token == TEXT("FUNC_NetResponse")) OutFlags |= FUNC_NetResponse;
				else if (Token == TEXT("FUNC_Event")) OutFlags |= FUNC_Event;
				else if (Token == TEXT("FUNC_Delegate")) OutFlags |= FUNC_Delegate;
				else if (Token == TEXT("FUNC_MulticastDelegate")) OutFlags |= FUNC_MulticastDelegate;
				else if (Token == TEXT("FUNC_UbergraphFunction")) OutFlags |= FUNC_UbergraphFunction;
				else if (Token == TEXT("FUNC_NetValidate")) OutFlags |= FUNC_NetValidate;
				else
				{
					Error = FString::Printf(TEXT("Source wrapper has an unrecognized function flag '%s'."), *Token);
					return false;
				}
			}
			return true;
		}

		TSharedPtr<FJsonObject> FindFunctionDescriptor(const TArray<TSharedPtr<FJsonObject>>& Functions,
			const FString& Name, const FString& FunctionKind = FString())
		{
			for (const TSharedPtr<FJsonObject>& Function : Functions)
			{
				if (StringFieldAny(Function, { TEXT("name"), TEXT("functionName") }) != Name) continue;
				if (!FunctionKind.IsEmpty() && StringFieldAny(Function, { TEXT("functionKind") }) != FunctionKind) continue;
				return Function;
			}
			return nullptr;
		}

		bool HasPersistentUbergraphFrame(const TSharedPtr<FJsonObject>& BlueprintDescriptor)
		{
			const TArray<TSharedPtr<FJsonValue>> Properties = ArrayFieldAny(BlueprintDescriptor, { TEXT("compilerGeneratedProperties") });
			for (const TSharedPtr<FJsonValue>& Value : Properties)
			{
				TSharedPtr<FJsonObject> Property;
				TSharedPtr<FJsonObject> Type;
				FString InternalName;
				FString SourceType;
				FString Classification;
				FString Flags;
				if (!TryObjectValue(Value, Property) ||
					!TryString(Property, TEXT("internalName"), InternalName) || InternalName != TEXT("UberGraphFrame") ||
					!TryString(Property, TEXT("sourceType"), SourceType) || SourceType != TEXT("StructProperty") ||
					!TryString(Property, TEXT("classification"), Classification) || Classification != TEXT("compiler_generated_persistent_ubergraph_frame") ||
					!TryString(Property, TEXT("flags"), Flags) ||
					!HasCsvToken(Flags, TEXT("CPF_Transient")) || !HasCsvToken(Flags, TEXT("CPF_DuplicateTransient")) ||
					!TryObject(Property, TEXT("type"), Type)) continue;
				const FString TypePath = StringFieldAny(Type, { TEXT("objectPath"), TEXT("path"), TEXT("structPath") });
				if (TypePath == TEXT("/Script/Engine.PointerToUberGraphFrame")) return true;
			}
			return false;
		}

		int32 FindStatementBySourceOffset(const TArray<TSharedPtr<FJsonValue>>& Statements, int32 SourceOffset)
		{
			for (int32 Index = 0; Index < Statements.Num(); ++Index)
			{
				TSharedPtr<FJsonObject> Statement;
				int32 Offset = INDEX_NONE;
				if (TryObjectValue(Statements[Index], Statement) && TryNumber(Statement, TEXT("sourceOffset"), Offset) && Offset == SourceOffset)
				{
					return Index;
				}
			}
			return INDEX_NONE;
		}

		bool ValidateWrapperParameterStaging(const TSharedPtr<FJsonObject>& Wrapper,
			const TSharedPtr<FJsonObject>& Entry, const TSharedPtr<FJsonObject>& Ubergraph,
			const FString& UbergraphName, FString& Error)
		{
			bool bComplete = false;
			if (!Entry.IsValid() || !Entry->TryGetBoolField(TEXT("parameterStagingComplete"), bComplete) || !bComplete)
			{
				Error = FString::Printf(TEXT("Wrapper '%s' has incomplete source parameter staging metadata."),
					*StringFieldAny(Wrapper, { TEXT("name") }));
				return false;
			}
			const TArray<TSharedPtr<FJsonValue>> Params = ArrayFieldAny(Wrapper, { TEXT("params") });
			const TArray<TSharedPtr<FJsonValue>> Staging = ArrayFieldAny(Entry, { TEXT("parameterStaging") });
			const TArray<TSharedPtr<FJsonValue>> WrapperStatements = ArrayFieldAny(ChildObject(Wrapper, TEXT("bytecode")), { TEXT("statements") });
			const TArray<TSharedPtr<FJsonValue>> UbergraphLocals = ArrayFieldAny(Ubergraph, { TEXT("locals") });
			if (Params.Num() != Staging.Num())
			{
				Error = FString::Printf(TEXT("Wrapper '%s' has %d parameters but %d exact frame-staging records."),
					*StringFieldAny(Wrapper, { TEXT("name") }), Params.Num(), Staging.Num());
				return false;
			}
			for (int32 ParamIndex = 0; ParamIndex < Params.Num(); ++ParamIndex)
			{
				TSharedPtr<FJsonObject> Param;
				TSharedPtr<FJsonObject> Stage;
				FString ParamName;
				FString SourceParameterName;
				FString TargetFunction;
				FString TargetLocal;
				FString Status;
				int32 SourceParameterIndex = INDEX_NONE;
				int32 StatementIndex = INDEX_NONE;
				if (!TryObjectValue(Params[ParamIndex], Param) || !TryObjectValue(Staging[ParamIndex], Stage) ||
					!TryString(Param, TEXT("name"), ParamName) ||
					!TryString(Stage, TEXT("sourceParameterName"), SourceParameterName) || SourceParameterName != ParamName ||
					!TryNumber(Stage, TEXT("sourceParameterIndex"), SourceParameterIndex) || SourceParameterIndex != ParamIndex ||
					!TryString(Stage, TEXT("targetOwnerFunction"), TargetFunction) || TargetFunction != UbergraphName ||
					!TryString(Stage, TEXT("targetPersistentFrameField"), TargetLocal) || TargetLocal.IsEmpty() ||
					!TryString(Stage, TEXT("resolutionStatus"), Status) || Status != TEXT("resolved_exact_wrapper_parameter_to_ubergraph_frame_field") ||
					!TryNumber(Stage, TEXT("statementIndex"), StatementIndex) || !WrapperStatements.IsValidIndex(StatementIndex))
				{
					Error = FString::Printf(TEXT("Wrapper '%s' parameter %d lacks an exact source-to-frame staging record."),
						*StringFieldAny(Wrapper, { TEXT("name") }), ParamIndex);
					return false;
				}
				bool bLocalFound = false;
				for (const TSharedPtr<FJsonValue>& LocalValue : UbergraphLocals)
				{
					TSharedPtr<FJsonObject> Local;
					FString LocalName;
					if (TryObjectValue(LocalValue, Local) && TryString(Local, TEXT("name"), LocalName) && LocalName == TargetLocal)
					{
						bLocalFound = true;
						break;
					}
				}
				if (!bLocalFound)
				{
					Error = FString::Printf(TEXT("Wrapper '%s' stages parameter '%s' to frame field '%s', absent from the exact ubergraph locals."),
						*StringFieldAny(Wrapper, { TEXT("name") }), *ParamName, *TargetLocal);
					return false;
				}
				TSharedPtr<FJsonObject> SourceStatement;
				TSharedPtr<FJsonObject> SourceAst;
				if (!TryObjectValue(WrapperStatements[StatementIndex], SourceStatement) ||
					!TryObject(SourceStatement, TEXT("ast"), SourceAst) ||
					!IsAssignmentOperation(GetOperation(SourceAst)) ||
					GetOpcodeFamily(SourceAst) != TEXT("EX_LetValueOnPersistentFrame"))
				{
					Error = FString::Printf(TEXT("Wrapper '%s' staging statement %d is not the exact persistent-frame assignment opcode."),
						*StringFieldAny(Wrapper, { TEXT("name") }), StatementIndex);
					return false;
				}
				const TSharedPtr<FJsonObject> Target = ChildObjectAny(SourceAst, { TEXT("target"), TEXT("Variable"), TEXT("DestinationProperty") });
				const TSharedPtr<FJsonObject> ValueExpression = ChildObjectAny(SourceAst, { TEXT("value"), TEXT("AssignmentExpression") });
				if (!Target.IsValid() || GetNodeLabel(Target) != TargetLocal || !ValueExpression.IsValid())
				{
					Error = FString::Printf(TEXT("Wrapper '%s' staging bytecode target/value differs from its exact frame-field mapping."),
						*StringFieldAny(Wrapper, { TEXT("name") }));
					return false;
				}
				FString ValuePointer;
			TSharedPtr<FJsonObject> ResolvedValue;
			if (TryString(ValueExpression, TEXT("expressionRef"), ValuePointer))
			{
				if (!ResolveJsonPointer(SourceAst, ValuePointer, ResolvedValue))
				{
					Error = FString::Printf(TEXT("Wrapper '%s' parameter value reference does not resolve within its source assignment."),
						*StringFieldAny(Wrapper, { TEXT("name") }));
					return false;
				}
			}
			else ResolvedValue = ValueExpression;
			TryString(Stage, TEXT("sourceParameterName"), SourceParameterName);
			if ((GetOperation(ResolvedValue) != TEXT("local") && GetOperation(ResolvedValue) != TEXT("local_out_variable")) ||
				GetNodeLabel(ResolvedValue) != SourceParameterName)
			{
				Error = FString::Printf(TEXT("Wrapper '%s' staging value does not read its exact source parameter '%s'."),
					*StringFieldAny(Wrapper, { TEXT("name") }), *SourceParameterName);
				return false;
			}
				int32 SourceOffset = INDEX_NONE;
				int32 DeclaredOffset = INDEX_NONE;
				FString SourceId;
				FString DeclaredSourceId;
				if (!TryNumber(SourceStatement, TEXT("sourceOffset"), SourceOffset) ||
					!TryNumber(Stage, TEXT("sourceOffset"), DeclaredOffset) || SourceOffset != DeclaredOffset ||
					!TryString(SourceStatement, TEXT("sourceId"), SourceId) ||
					!TryString(Stage, TEXT("sourceId"), DeclaredSourceId) || SourceId != DeclaredSourceId)
				{
					Error = FString::Printf(TEXT("Wrapper '%s' staging evidence does not match source bytecode identity."),
						*StringFieldAny(Wrapper, { TEXT("name") }));
					return false;
				}
			}
			return true;
		}
	}

	// The identity-bearing path is private: its sole caller is the validated EventGraph
	// route preflight below. Ordinary callers cannot opt in to arbitrary computed jumps.
	static bool PreflightFunctionInternal(const TSharedPtr<FJsonObject>& FunctionDescriptor,
		FGraphEmissionReport& OutReport, FString& OutError,
		const FEventEntryDispatchIdentity* AllowedEntryDispatchIdentity, bool bValidatedUbergraphEventGraph)
	{
		OutError.Reset();
		if (!FunctionDescriptor.IsValid())
		{
			OutError = TEXT("Function preflight requires a parsed descriptor object.");
			return false;
		}
		const int32 InitialUnsupportedCount = OutReport.GetUnsupportedCount();
		TMap<int32, int32> StatementIndexBySourceOffset;
		TMap<int32, int32> StatementIndexByBytecodeIndex;
		const FString FunctionName = StringFieldAny(FunctionDescriptor, { TEXT("name"), TEXT("functionName") });
		const FString FunctionKind = StringFieldAny(FunctionDescriptor, { TEXT("functionKind") });
		const TSharedPtr<FJsonObject> Bytecode = ChildObject(FunctionDescriptor, TEXT("bytecode"));
		const TArray<TSharedPtr<FJsonValue>> Statements = ArrayFieldAny(Bytecode, { TEXT("statements") });
		if (bValidatedUbergraphEventGraph && FunctionKind != TEXT("ubergraph"))
		{
			OutError = TEXT("Event-route preflight may only bypass ordinary function control-flow analysis for an exact ubergraph.");
			OutReport.RecordUnsupported(TEXT("event_graph_topology"), OutError);
			return false;
		}
		if (FunctionName.IsEmpty() || Statements.Num() == 0)
		{
			OutError = TEXT("Function descriptor is missing its exact source name or parsed bytecode statements.");
			OutReport.RecordUnsupported(TEXT("descriptor"), OutError);
			return false;
		}
		if (AllowedEntryDispatchIdentity != nullptr)
		{
			FEventEntryDispatchIdentity UniqueIdentity;
			bool bHasDispatch = false;
			FString DispatchError;
			if (!bValidatedUbergraphEventGraph ||
				!FindUniqueEventEntryDispatch(FunctionDescriptor, UniqueIdentity, bHasDispatch, DispatchError) ||
				!bHasDispatch || !AreEntryDispatchIdentitiesEqual(UniqueIdentity, *AllowedEntryDispatchIdentity))
			{
				if (DispatchError.IsEmpty()) DispatchError = TEXT("The permitted computed dispatch does not match the unique source ubergraph statement identity.");
				OutError = DispatchError;
				OutReport.RecordUnsupported(TEXT("event_graph_entry_dispatch"), OutError);
				return false;
			}
		}
		TSet<FString> BytecodeIndices;
		for (int32 StatementArrayIndex = 0; StatementArrayIndex < Statements.Num(); ++StatementArrayIndex)
		{
			const TSharedPtr<FJsonValue>& Value = Statements[StatementArrayIndex];
			TSharedPtr<FJsonObject> Statement;
			if (!TryObjectValue(Value, Statement))
			{
				OutReport.RecordUnsupported(TEXT("descriptor"), FString::Printf(TEXT("%s has a non-object bytecode statement."), *FunctionName));
				continue;
			}
			FString IndexText;
			int32 BytecodeIndex = INDEX_NONE;
			if (TryNumber(Statement, TEXT("bytecodeIndex"), BytecodeIndex)) IndexText = FString::FromInt(BytecodeIndex);
			else if (TryNumber(Statement, TEXT("index"), BytecodeIndex)) IndexText = FString::FromInt(BytecodeIndex);
			if (!IndexText.IsEmpty() && BytecodeIndices.Contains(IndexText))
			{
				OutReport.RecordUnsupported(TEXT("descriptor"), FString::Printf(TEXT("%s repeats bytecode index %s."), *FunctionName, *IndexText));
			}
			if (!IndexText.IsEmpty()) BytecodeIndices.Add(IndexText);
			if (BytecodeIndex != INDEX_NONE)
			{
				if (StatementIndexByBytecodeIndex.Contains(BytecodeIndex))
				{
					OutReport.RecordUnsupported(TEXT("descriptor"), FString::Printf(TEXT("%s repeats bytecodeIndex %d."), *FunctionName, BytecodeIndex));
				}
				else StatementIndexByBytecodeIndex.Add(BytecodeIndex, StatementArrayIndex);
			}
			int32 SourceOffset = INDEX_NONE;
			if (!TryNumber(Statement, TEXT("sourceOffset"), SourceOffset) || SourceOffset < 0)
			{
				OutReport.RecordUnsupported(TEXT("descriptor"), FString::Printf(TEXT("%s statement %d lacks an exact VM source offset."), *FunctionName, StatementArrayIndex));
			}
			else if (StatementIndexBySourceOffset.Contains(SourceOffset))
			{
				OutReport.RecordUnsupported(TEXT("descriptor"), FString::Printf(TEXT("%s repeats VM source offset %d."), *FunctionName, SourceOffset));
			}
			else StatementIndexBySourceOffset.Add(SourceOffset, StatementArrayIndex);
			TSharedPtr<FJsonObject> Ast = ChildObject(Statement, TEXT("ast"));
			if (!Ast.IsValid()) Ast = Statement;
			const FString Op = GetOperation(Ast);
			const bool bEventEntryDispatch = AllowedEntryDispatchIdentity != nullptr &&
				FunctionKind == TEXT("ubergraph") && IsComputedJumpOperation(Op) &&
				IsStatementIdentityMatch(Statement, *AllowedEntryDispatchIdentity);
			const FString Opcode = StringFieldAny(Statement, { TEXT("opcode"), TEXT("source_opcode") }).IsEmpty()
				? GetOpcodeFamily(Ast) : StringFieldAny(Statement, { TEXT("opcode"), TEXT("source_opcode") });
			if (Op.IsEmpty() || (!bEventEntryDispatch && !IsSupportedTopLevelStatement(Op)))
			{
				OutReport.RecordUnsupported(Opcode, FString::Printf(TEXT("%s top-level operation '%s'"), *FunctionName, *Op));
			}
			TSet<const FJsonObject*> Visited;
			const bool bRootMulticastCall = GetOpcodeFamily(Ast) == TEXT("EX_CallMulticastDelegate");
			const bool bRootBindDelegate = GetOpcodeFamily(Ast) == TEXT("EX_BindDelegate") || IsMulticastMutation(Op);
			PreflightAstNode(Ast, FunctionName, OutReport, Visited, bEventEntryDispatch, bRootMulticastCall,
				bRootBindDelegate, false, FunctionDescriptor);
			if (IsCallOperation(Op) || Op == TEXT("latent_call"))
			{
				const bool bImplicitSelfCall = Opcode == TEXT("EX_VirtualFunction") || Opcode == TEXT("EX_FinalFunction") ||
					Opcode == TEXT("EX_LocalVirtualFunction") || Opcode == TEXT("EX_LocalFinalFunction");
				if ((ExactOwnerPath(Ast).IsEmpty() && !HasDeferredContextOwner(Ast) && !bImplicitSelfCall) || ExactFunctionName(Ast).IsEmpty())
				{
					OutReport.RecordUnsupported(Opcode, FString::Printf(TEXT("%s call AST lacks exact owner/name call metadata."), *FunctionName));
				}
			}
		}
		// Build the complete source-offset index before checking edges. Forward jumps
		// are common and must not be rejected merely because their target appears later.
		for (const TSharedPtr<FJsonValue>& Value : Statements)
		{
			TSharedPtr<FJsonObject> Statement;
			if (!TryObjectValue(Value, Statement)) continue;
			TSharedPtr<FJsonObject> Ast = ChildObject(Statement, TEXT("ast"));
			if (!Ast.IsValid()) Ast = Statement;
			const FString Op = GetOperation(Ast);
			if (!IsJumpOperation(Op) && !IsConditionalJumpOperation(Op)) continue;
			const FString Opcode = StringFieldAny(Statement, { TEXT("opcode"), TEXT("source_opcode") }).IsEmpty()
				? GetOpcodeFamily(Ast) : StringFieldAny(Statement, { TEXT("opcode"), TEXT("source_opcode") });
			const TSharedPtr<FJsonObject> ControlFlow = ChildObject(Statement, TEXT("controlFlow"));
			const TArray<TSharedPtr<FJsonValue>> Targets = ArrayFieldAny(ControlFlow, { TEXT("targets") });
			TSharedPtr<FJsonObject> Target;
			int32 TargetOffset = INDEX_NONE;
			if (Targets.Num() == 1) TryObjectValue(Targets[0], Target);
			if (!Target.IsValid() || (!TryNumber(Target, TEXT("targetVMOffset"), TargetOffset) && !TryNumber(Target, TEXT("bytecodeOffset"), TargetOffset)) ||
				!StatementIndexBySourceOffset.Contains(TargetOffset))
			{
				OutReport.RecordUnsupported(Opcode, FString::Printf(TEXT("%s control target does not resolve to an exact statement start by VM byte offset."), *FunctionName));
			}
		}
		if (!bValidatedUbergraphEventGraph)
		{
			FEmitContext FlowContext;
			FlowContext.FunctionName = FunctionName;
			FlowContext.Report = &OutReport;
			const TSharedPtr<FJsonObject> GenericIR = ChildObject(Bytecode, TEXT("genericIR"));
			const TArray<TSharedPtr<FJsonValue>> ExecutionOrder = ArrayFieldAny(GenericIR, { TEXT("executionOrder") });
			FString FlowError;
			if (!PrepareStatementIndex(FlowContext, Statements, ExecutionOrder, FlowError))
			{
				OutReport.RecordUnsupported(TEXT("control_flow_index"), FlowError);
			}
			else
			{
				TMap<FString, TSharedPtr<FJsonObject>> BySourceId;
				for (const TSharedPtr<FJsonValue>& Value : Statements)
				{
					TSharedPtr<FJsonObject> Statement;
					if (TryObjectValue(Value, Statement))
					{
						const FString SourceId = StringFieldAny(Statement, { TEXT("sourceId"), TEXT("source_id") });
						if (!SourceId.IsEmpty()) BySourceId.Add(SourceId, Statement);
					}
				}
				TArray<TSharedPtr<FJsonObject>> OrderedStatements;
				if (ExecutionOrder.Num() > 0)
				{
					for (const TSharedPtr<FJsonValue>& Value : ExecutionOrder)
					{
						FString SourceId;
						if (!TryStringValue(Value, SourceId) || !BySourceId.Contains(SourceId)) continue;
						OrderedStatements.Add(BySourceId.FindRef(SourceId));
					}
				}
				else
				{
					for (const TSharedPtr<FJsonValue>& Value : Statements)
					{
						TSharedPtr<FJsonObject> Statement;
						if (TryObjectValue(Value, Statement)) OrderedStatements.Add(Statement);
					}
				}
				const TArray<int32> FunctionEntryIndices = { 0 };
				if (OrderedStatements.Num() != FlowContext.Statements.Num() ||
					!ResolveExecutionFlowStack(FlowContext, OrderedStatements, FunctionEntryIndices, FlowError))
				{
					if (FlowError.IsEmpty()) FlowError = TEXT("Function control-flow analysis did not cover every source statement.");
					OutReport.RecordUnsupported(TEXT("execution_flow_stack"), FlowError);
				}
			}
		}
		if (OutReport.GetUnsupportedCount() > InitialUnsupportedCount)
		{
			OutError = FString::Printf(TEXT("Function '%s' has %d unsupported source opcode record(s)."), *FunctionName,
				OutReport.GetUnsupportedCount() - InitialUnsupportedCount);
			return false;
		}
		return true;
	}

	bool FKismetBatchGraphEmitter::PreflightFunction(const TSharedPtr<FJsonObject>& FunctionDescriptor,
		FGraphEmissionReport& OutReport, FString& OutError)
	{
        FScopedKismetBytecode Body(FunctionDescriptor, OutError);
        if (!Body.IsValid()) return false;
		return PreflightFunctionInternal(FunctionDescriptor, OutReport, OutError, nullptr, false);
	}

	bool FKismetBatchGraphEmitter::PreflightUbergraphEventGraph(
		const TSharedPtr<FJsonObject>& BlueprintDescriptor,
		const TArray<TSharedPtr<FJsonObject>>& FunctionDescriptors,
		FGraphEmissionReport& OutReport,
		FString& OutError)
	{
        FScopedEventKismetBytecode Body(FunctionDescriptors, OutError);
        if (!Body.IsValid()) return false;
		OutError.Reset();
		const int32 InitialUnsupportedCount = OutReport.GetUnsupportedCount();
		const TSharedPtr<FJsonObject> EventGraph = ChildObject(BlueprintDescriptor, TEXT("eventGraph"));
		const TArray<TSharedPtr<FJsonValue>> Entries = ArrayFieldAny(EventGraph, { TEXT("entries") });
		const TSharedPtr<FJsonObject> SourceClass = ChildObject(BlueprintDescriptor, TEXT("class"));
		FString GeneratedClassPath = StringFieldAny(SourceClass, { TEXT("generatedClassPath"), TEXT("classPath"), TEXT("path") });
		if (GeneratedClassPath.IsEmpty())
		{
			GeneratedClassPath = StringFieldAny(ChildObject(BlueprintDescriptor, TEXT("levelScriptBlueprint")), { TEXT("generatedClassPath"), TEXT("classPath") });
		}
		if (!EventGraph.IsValid() || GeneratedClassPath.IsEmpty() || Entries.Num() == 0)
		{
			OutError = TEXT("Ubergraph event preflight requires exact Blueprint identity and serialized eventGraph.entries.");
			OutReport.RecordUnsupported(TEXT("event_graph_descriptor"), OutError);
			return false;
		}

		TArray<TSharedPtr<FJsonObject>> Ubergraphs;
		TArray<TSharedPtr<FJsonObject>> Wrappers;
		for (const TSharedPtr<FJsonObject>& Function : FunctionDescriptors)
		{
			const FString Kind = StringFieldAny(Function, { TEXT("functionKind") });
			if (Kind == TEXT("ubergraph")) Ubergraphs.Add(Function);
			else if (Kind == TEXT("ubergraph_entry_wrapper")) Wrappers.Add(Function);
		}
		if (Ubergraphs.Num() != 1 || Wrappers.Num() != Entries.Num())
		{
			OutError = FString::Printf(TEXT("EventGraph descriptor has %d exact ubergraphs, %d wrappers, and %d entry routes; one ubergraph and one route per wrapper are required."),
				Ubergraphs.Num(), Wrappers.Num(), Entries.Num());
			OutReport.RecordUnsupported(TEXT("event_graph_topology"), OutError);
			return false;
		}
		TSharedPtr<FJsonObject> Ubergraph = Ubergraphs[0];
		const FString UbergraphName = StringFieldAny(Ubergraph, { TEXT("name"), TEXT("functionName") });
		const TSharedPtr<FJsonObject> UbergraphExport = ChildObject(Ubergraph, TEXT("sourceExport"));
		const FString UbergraphObjectPath = StringFieldAny(UbergraphExport, { TEXT("objectPath") });
		int32 UbergraphExportIndex = INDEX_NONE;
		if (UbergraphName.IsEmpty() || UbergraphObjectPath.IsEmpty() || !TryNumber(UbergraphExport, TEXT("index"), UbergraphExportIndex))
		{
			OutError = TEXT("The source ubergraph lacks exact function and object-path identity.");
			OutReport.RecordUnsupported(TEXT("event_graph_topology"), OutError);
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>> EventUbergraphs = ArrayFieldAny(EventGraph, { TEXT("ubergraphFunctions") });
		if (EventUbergraphs.Num() != 1)
		{
			OutError = TEXT("eventGraph.ubergraphFunctions must identify the one source ubergraph explicitly.");
			OutReport.RecordUnsupported(TEXT("event_graph_descriptor"), OutError);
			return false;
		}
		TSharedPtr<FJsonObject> EventUbergraph;
		int32 EventUbergraphExportIndex = INDEX_NONE;
		if (!TryObjectValue(EventUbergraphs[0], EventUbergraph) ||
			StringFieldAny(EventUbergraph, { TEXT("sourceFunction") }) != UbergraphName ||
			StringFieldAny(EventUbergraph, { TEXT("objectPath") }) != UbergraphObjectPath ||
			!TryNumber(EventUbergraph, TEXT("sourceExportIndex"), EventUbergraphExportIndex) || EventUbergraphExportIndex != UbergraphExportIndex)
		{
			OutError = TEXT("eventGraph.ubergraphFunctions does not match the exact source export identity.");
			OutReport.RecordUnsupported(TEXT("event_graph_descriptor"), OutError);
			return false;
		}

		const TSharedPtr<FJsonObject> UbergraphBytecode = ChildObject(Ubergraph, TEXT("bytecode"));
		const TArray<TSharedPtr<FJsonValue>> UbergraphStatements = ArrayFieldAny(UbergraphBytecode, { TEXT("statements") });
		const bool bHasPersistentFrame = HasPersistentUbergraphFrame(BlueprintDescriptor);
		if (ArrayFieldAny(Ubergraph, { TEXT("locals") }).Num() > 0 && !bHasPersistentFrame)
		{
			OutError = FString::Printf(TEXT("Ubergraph '%s' has source locals but no exact compiler-generated PointerToUberGraphFrame evidence."), *UbergraphName);
			OutReport.RecordUnsupported(TEXT("persistent_ubergraph_frame"), OutError);
			return false;
		}

		TSet<FString> SeenEntries;
		TArray<int32> EventEntryIndices;
		FEmitContext PreflightContext;
		PreflightContext.FunctionName = UbergraphName;
		PreflightContext.Report = &OutReport;
		const TSharedPtr<FJsonObject> GenericIR = ChildObject(UbergraphBytecode, TEXT("genericIR"));
		const TArray<TSharedPtr<FJsonValue>> ExecutionOrder = ArrayFieldAny(GenericIR, { TEXT("executionOrder") });
		TMap<FString, TSharedPtr<FJsonObject>> BySourceId;
		for (const TSharedPtr<FJsonValue>& Value : UbergraphStatements)
		{
			TSharedPtr<FJsonObject> Statement;
			if (TryObjectValue(Value, Statement))
			{
				const FString SourceId = StringFieldAny(Statement, { TEXT("sourceId"), TEXT("source_id") });
				if (!SourceId.IsEmpty()) BySourceId.Add(SourceId, Statement);
			}
		}
		TArray<TSharedPtr<FJsonObject>> OrderedStatements;
		if (ExecutionOrder.Num() > 0)
		{
			for (const TSharedPtr<FJsonValue>& Value : ExecutionOrder)
			{
				FString SourceId;
				if (!TryStringValue(Value, SourceId) || !BySourceId.Contains(SourceId))
				{
					OutError = FString::Printf(TEXT("Ubergraph '%s' genericIR.executionOrder has an unresolved source statement."), *UbergraphName);
					OutReport.RecordUnsupported(TEXT("event_graph_descriptor"), OutError);
					return false;
				}
				OrderedStatements.Add(BySourceId.FindRef(SourceId));
			}
		}
		else
		{
			for (const TSharedPtr<FJsonValue>& Value : UbergraphStatements)
			{
				TSharedPtr<FJsonObject> Statement;
				if (TryObjectValue(Value, Statement)) OrderedStatements.Add(Statement);
			}
		}
		if (!PrepareStatementIndex(PreflightContext, UbergraphStatements, ExecutionOrder, OutError))
		{
			OutReport.RecordUnsupported(TEXT("event_graph_descriptor"), OutError);
			return false;
		}

		for (const TSharedPtr<FJsonValue>& Value : Entries)
		{
			TSharedPtr<FJsonObject> Entry;
			FString WrapperName;
			FString EventNodeClassPath;
			FString EventNodeName;
			FString WrapperOwnerPath;
			FString WrapperFlags;
			int32 WrapperExportIndex = INDEX_NONE;
			int32 RouteExportIndex = INDEX_NONE;
			int32 ExpectedWrapperExportIndex = INDEX_NONE;
			const FString ExpectedOwnerName = GeneratedClassPath.Contains(TEXT("."))
				? GeneratedClassPath.Mid(GeneratedClassPath.Find(TEXT("."), ESearchCase::CaseSensitive, ESearchDir::FromEnd) + 1)
				: GeneratedClassPath;
			if (!TryObjectValue(Value, Entry) ||
				!TryString(Entry, TEXT("sourceFunction"), WrapperName) || WrapperName.IsEmpty() || SeenEntries.Contains(WrapperName) ||
				!TryString(Entry, TEXT("sourceFunctionOwner"), WrapperOwnerPath) || WrapperOwnerPath != ExpectedOwnerName ||
				!TryString(Entry, TEXT("emittedEventNodeClassPath"), EventNodeClassPath) || EventNodeClassPath != TEXT("/Script/BlueprintGraph.K2Node_Event") ||
				!TryString(Entry, TEXT("emittedEventName"), EventNodeName) || EventNodeName != WrapperName)
			{
				OutError = TEXT("An event route lacks a unique exact source wrapper owner or native UK2Node_Event identity.");
				OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
				return false;
			}
			SeenEntries.Add(WrapperName);
			TSharedPtr<FJsonObject> Wrapper = FindFunctionDescriptor(FunctionDescriptors, WrapperName, TEXT("ubergraph_entry_wrapper"));
			const TSharedPtr<FJsonObject> WrapperSourceExport = ChildObject(Wrapper, TEXT("sourceExport"));
			if (!Wrapper.IsValid() || !TryString(Wrapper, TEXT("flags"), WrapperFlags) ||
				!HasCsvToken(WrapperFlags, TEXT("FUNC_BlueprintEvent")) ||
				StringFieldAny(Entry, { TEXT("sourceFunctionFlags") }) != WrapperFlags ||
				!TryNumber(WrapperSourceExport, TEXT("index"), ExpectedWrapperExportIndex) ||
				!TryNumber(Entry, TEXT("sourceFunctionExportIndex"), WrapperExportIndex) || WrapperExportIndex != ExpectedWrapperExportIndex)
			{
				OutError = FString::Printf(TEXT("Event route '%s' does not match its exact BlueprintEvent wrapper descriptor and flags."), *WrapperName);
				OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
				return false;
			}
			TSharedPtr<FJsonObject> SourceCall = ChildObject(Entry, TEXT("sourceCall"));
			if (!SourceCall.IsValid() || StringFieldAny(SourceCall, { TEXT("targetFunction"), TEXT("target_name"), TEXT("functionName") }) != UbergraphName ||
				StringFieldAny(SourceCall, { TEXT("targetObjectPath") }) != UbergraphObjectPath ||
				!TryNumber(SourceCall, TEXT("targetExportIndex"), RouteExportIndex) || RouteExportIndex != UbergraphExportIndex ||
				!IsCallOpcodeToken(StringFieldAny(SourceCall, { TEXT("opcode") })))
			{
				OutError = FString::Printf(TEXT("Event route '%s' does not call its exact source ubergraph '%s'."), *WrapperName, *UbergraphName);
				OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
				return false;
			}

			const TArray<TSharedPtr<FJsonValue>> WrapperStatements = ArrayFieldAny(ChildObject(Wrapper, TEXT("bytecode")), { TEXT("statements") });
			const TArray<TSharedPtr<FJsonValue>> StageRecords = ArrayFieldAny(Entry, { TEXT("parameterStaging") });
			if (WrapperStatements.Num() != StageRecords.Num() + 2 ||
				!ValidateWrapperParameterStaging(Wrapper, Entry, Ubergraph, UbergraphName, OutError))
			{
				if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Wrapper '%s' is not exactly staging* -> source ubergraph call -> return."), *WrapperName);
				OutReport.RecordUnsupported(TEXT("event_graph_wrapper"), OutError);
				return false;
			}
			TSet<int32> SeenStagingStatements;
			for (const TSharedPtr<FJsonValue>& StageValue : StageRecords)
			{
				TSharedPtr<FJsonObject> Stage;
				int32 StatementIndex = INDEX_NONE;
				if (!TryObjectValue(StageValue, Stage) || !TryNumber(Stage, TEXT("statementIndex"), StatementIndex) ||
					StatementIndex < 0 || StatementIndex >= StageRecords.Num() || SeenStagingStatements.Contains(StatementIndex))
				{
					OutError = FString::Printf(TEXT("Wrapper '%s' staging records are not the exact contiguous pre-call sequence."), *WrapperName);
					OutReport.RecordUnsupported(TEXT("event_graph_wrapper"), OutError);
					return false;
				}
				SeenStagingStatements.Add(StatementIndex);
			}
			TSharedPtr<FJsonObject> WrapperCallStatement;
		TSharedPtr<FJsonObject> WrapperCallAst;
		if (!TryObjectValue(WrapperStatements[StageRecords.Num()], WrapperCallStatement) ||
			!TryObject(WrapperCallStatement, TEXT("ast"), WrapperCallAst) ||
			!IsCallOperation(GetOperation(WrapperCallAst)) || ExactFunctionName(WrapperCallAst) != UbergraphName ||
			StringFieldAny(WrapperCallStatement, { TEXT("sourceId") }) != StringFieldAny(SourceCall, { TEXT("wrapperSourceId") }) ||
			!TryNumber(WrapperCallStatement, TEXT("bytecodeIndex"), WrapperExportIndex) ||
			WrapperExportIndex != [&](){ int32 Index = INDEX_NONE; TryNumber(SourceCall, TEXT("wrapperBytecodeIndex"), Index); return Index; }() ||
			!TryNumber(WrapperCallStatement, TEXT("sourceOffset"), WrapperExportIndex) ||
			WrapperExportIndex != [&](){ int32 Offset = INDEX_NONE; TryNumber(SourceCall, TEXT("wrapperVMOffset"), Offset); return Offset; }())
		{
			OutError = FString::Printf(TEXT("Wrapper '%s' call statement does not match its exact ubergraph function target."), *WrapperName);
			OutReport.RecordUnsupported(TEXT("event_graph_wrapper"), OutError);
			return false;
		}
		TSharedPtr<FJsonObject> WrapperReturnStatement;
		TSharedPtr<FJsonObject> WrapperReturnAst;
		if (!TryObjectValue(WrapperStatements.Last(), WrapperReturnStatement) ||
			!TryObject(WrapperReturnStatement, TEXT("ast"), WrapperReturnAst) || !IsReturnOperation(GetOperation(WrapperReturnAst)))
		{
			OutError = FString::Printf(TEXT("Wrapper '%s' does not end in its exact source return opcode."), *WrapperName);
			OutReport.RecordUnsupported(TEXT("event_graph_wrapper"), OutError);
			return false;
		}

		TSharedPtr<FJsonObject> EntryPoint = ChildObject(Entry, TEXT("entryPoint"));
		FString ResolutionStatus;
		FString TargetSourceId;
		int32 TargetOffset = INDEX_NONE;
		int32 TargetStatementIndex = INDEX_NONE;
		if (!EntryPoint.IsValid() ||
			!TryString(EntryPoint, TEXT("resolutionStatus"), ResolutionStatus) || ResolutionStatus != TEXT("resolved_exact_vm_offset_boundary") ||
			!TryNumber(EntryPoint, TEXT("targetVMOffset"), TargetOffset) ||
			!TryNumber(EntryPoint, TEXT("targetStatementIndex"), TargetStatementIndex) ||
			!TryString(EntryPoint, TEXT("targetSourceId"), TargetSourceId))
		{
			OutError = FString::Printf(TEXT("Wrapper '%s' EntryPoint does not resolve to an exact source ubergraph statement boundary."), *WrapperName);
			OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
			return false;
		}
		const int32 SerializedTargetIndex = FindStatementBySourceOffset(UbergraphStatements, TargetOffset);
		int32 ActualTargetOffset = INDEX_NONE;
		FString ActualTargetSourceId;
		TSharedPtr<FJsonObject> TargetStatement;
		if (!UbergraphStatements.IsValidIndex(SerializedTargetIndex) ||
			!TryObjectValue(UbergraphStatements[SerializedTargetIndex], TargetStatement) ||
			!TryNumber(TargetStatement, TEXT("sourceOffset"), ActualTargetOffset) || ActualTargetOffset != TargetOffset ||
			!TryString(TargetStatement, TEXT("sourceId"), ActualTargetSourceId) || ActualTargetSourceId != TargetSourceId ||
			!PreflightContext.StatementIndexBySourceOffset.Contains(TargetOffset))
		{
			OutError = FString::Printf(TEXT("Wrapper '%s' EntryPoint target does not match its exact ubergraph statement sourceId/offset."), *WrapperName);
			OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
			return false;
		}
		int32 TargetBytecodeIndex = INDEX_NONE;
		TryNumber(TargetStatement, TEXT("bytecodeIndex"), TargetBytecodeIndex);
		if (TargetStatementIndex != SerializedTargetIndex && TargetStatementIndex != TargetBytecodeIndex)
		{
			OutError = FString::Printf(TEXT("Wrapper '%s' EntryPoint statement index does not match its exact source offset."), *WrapperName);
			OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
			return false;
		}
		EventEntryIndices.Add(*PreflightContext.StatementIndexBySourceOffset.Find(TargetOffset));
		}
		if (SeenEntries.Num() != Wrappers.Num())
		{
			OutError = TEXT("EventGraph entries do not cover every exact ubergraph_entry_wrapper export.");
			OutReport.RecordUnsupported(TEXT("event_graph_topology"), OutError);
			return false;
		}
		FEventEntryDispatchIdentity EntryDispatchIdentity;
		bool bHasEntryDispatch = false;
		if (!FindUniqueEventEntryDispatch(Ubergraph, EntryDispatchIdentity, bHasEntryDispatch, OutError))
		{
			OutReport.RecordUnsupported(TEXT("event_graph_entry_dispatch"), OutError);
			return false;
		}
		FString FunctionError;
		if (!PreflightFunctionInternal(Ubergraph, OutReport, FunctionError,
			bHasEntryDispatch ? &EntryDispatchIdentity : nullptr, true))
		{
			UE_LOG(LogTemp, Warning, TEXT("Ubergraph '%s' has unsupported body operations: %s"), *UbergraphName, *FunctionError);
		}

		if (!ResolveExecutionFlowStack(PreflightContext, OrderedStatements, EventEntryIndices, OutError,
			bHasEntryDispatch ? &EntryDispatchIdentity : nullptr))
		{
			OutReport.RecordUnsupported(TEXT("execution_flow_stack"), OutError);
			return false;
		}
		if (OutReport.GetUnsupportedCount() > InitialUnsupportedCount)
		{
			UE_LOG(LogTemp, Warning, TEXT("EventGraph source topology has %d unsupported operation record(s)."),
				OutReport.GetUnsupportedCount() - InitialUnsupportedCount);
		}
		return true;
	}

	bool FKismetBatchGraphEmitter::EmitUbergraphEventGraph(
		UBlueprint* Blueprint,
		UEdGraph* EventGraph,
		const TSharedPtr<FJsonObject>& BlueprintDescriptor,
		const TArray<TSharedPtr<FJsonObject>>& FunctionDescriptors,
		const TMap<FString, TMap<FName, FEdGraphPinType>>& UbergraphLocalsByFunction,
		const TMap<FString, TMap<FName, FEdGraphPinType>>& WrapperParameterPinTypes,
		const TMap<FString, UBlueprint*>& BlueprintsByClassPath,
		FGraphEmissionReport& OutReport,
		FString& OutError,
		bool bPrepareEntrySignaturesOnly,
		const TMap<FName, UK2Node_Event*>* PreparedEventNodes,
		TMap<FName, UK2Node_Event*>* OutPreparedEventNodes,
		const TMap<FString, TSharedPtr<FJsonObject>>* SourceFunctionDescriptors)
	{
        FScopedEventKismetBytecode Body(FunctionDescriptors, OutError);
        if (!Body.IsValid()) return false;
		OutError.Reset();
		if (bPrepareEntrySignaturesOnly && (PreparedEventNodes != nullptr || OutPreparedEventNodes == nullptr))
		{
			OutError = TEXT("Event-entry signature preparation requires an output map and cannot reuse a prior map.");
			return false;
		}
		if (!bPrepareEntrySignaturesOnly && OutPreparedEventNodes != nullptr)
		{
			OutError = TEXT("Prepared event-entry output is only valid during the signature-preparation phase.");
			return false;
		}
		if (OutPreparedEventNodes != nullptr) OutPreparedEventNodes->Reset();
		const int32 InitialUnsupportedCount = OutReport.GetUnsupportedCount();
		if (Blueprint == nullptr || EventGraph == nullptr || !BlueprintDescriptor.IsValid())
		{
			OutError = TEXT("Ubergraph EventGraph emission requires the exact Blueprint, graph, and descriptor.");
			return false;
		}
		if (EventGraph->GetSchema() == nullptr || EventGraph->GetSchema()->GetGraphType(EventGraph) != GT_Ubergraph)
		{
			OutError = FString::Printf(TEXT("Graph '%s' is not UE4.27's K2 ubergraph page."), *EventGraph->GetPathName());
			OutReport.RecordUnsupported(TEXT("event_graph_entry"), OutError);
			return false;
		}
		FGraphEmissionReport EventRoutePreflightReport;
		if (!PreflightUbergraphEventGraph(BlueprintDescriptor, FunctionDescriptors, EventRoutePreflightReport, OutError))
		{
			return false;
		}
		if (PreparedEventNodes == nullptr && EventGraph->Nodes.Num() != 0)
		{
			TArray<UEdGraphNode*> ExistingNodes = EventGraph->Nodes;
			for (UEdGraphNode* Node : ExistingNodes)
			{
				if (Node != nullptr) Node->DestroyNode();
			}
		}
		const TSharedPtr<FJsonObject> EventGraphDescriptor = ChildObject(BlueprintDescriptor, TEXT("eventGraph"));
		const TArray<TSharedPtr<FJsonValue>> EventEntries = ArrayFieldAny(EventGraphDescriptor, { TEXT("entries") });
		TArray<TSharedPtr<FJsonObject>> Ubergraphs;
		for (const TSharedPtr<FJsonObject>& Function : FunctionDescriptors)
		{
			if (StringFieldAny(Function, { TEXT("functionKind") }) == TEXT("ubergraph")) Ubergraphs.Add(Function);
		}
		if (Ubergraphs.Num() != 1 || EventEntries.Num() == 0)
		{
			OutError = TEXT("EventGraph emission needs one exact source ubergraph and its complete event-entry list.");
			return false;
		}
		const TSharedPtr<FJsonObject> Ubergraph = Ubergraphs[0];
		const FString UbergraphName = StringFieldAny(Ubergraph, { TEXT("name") });
		const TSharedPtr<FJsonObject> UbergraphBytecode = ChildObject(Ubergraph, TEXT("bytecode"));
		const TArray<TSharedPtr<FJsonValue>> SourceStatements = ArrayFieldAny(UbergraphBytecode, { TEXT("statements") });
		const TSharedPtr<FJsonObject> GenericIR = ChildObject(UbergraphBytecode, TEXT("genericIR"));
		const TArray<TSharedPtr<FJsonValue>> ExecutionOrder = ArrayFieldAny(GenericIR, { TEXT("executionOrder") });
		const TMap<FName, FEdGraphPinType>* LocalTypes = UbergraphLocalsByFunction.Find(UbergraphName);
		if (UbergraphName.IsEmpty() || LocalTypes == nullptr)
		{
			OutError = FString::Printf(TEXT("Ubergraph '%s' has no exact local type map."), *UbergraphName);
			OutReport.RecordUnsupported(TEXT("event_graph_local_types"), OutError);
			return false;
		}

		FEmitContext Context;
		Context.Blueprint = Blueprint;
		Context.Graph = EventGraph;
		Context.NodeIndex = PreparedEventNodes != nullptr ? EventGraph->Nodes.Num() : 0;
		Context.BlueprintsByClassPath = &BlueprintsByClassPath;
		Context.SourceFunctionDescriptors = SourceFunctionDescriptors;
		Context.Report = &OutReport;
		Context.FunctionDescriptor = Ubergraph;
		Context.FunctionName = UbergraphName;
		Context.FunctionObjectPath = Blueprint->GeneratedClass ? Blueprint->GeneratedClass->GetPathName() :
			(Blueprint->SkeletonGeneratedClass ? Blueprint->SkeletonGeneratedClass->GetPathName() : FString());
		Context.TemporaryLocalTypes = LocalTypes;
		if (HasPersistentUbergraphFrame(BlueprintDescriptor))
		{
			for (const TSharedPtr<FJsonValue>& LocalValue : ArrayFieldAny(Ubergraph, { TEXT("locals") }))
			{
				TSharedPtr<FJsonObject> Local;
				FString LocalName;
				if (TryObjectValue(LocalValue, Local) && TryString(Local, TEXT("name"), LocalName) && !LocalName.IsEmpty())
				{
					Context.PersistentLocals.Add(LocalName);
				}
			}
		}

		if (!PrepareStatementIndex(Context, SourceStatements, ExecutionOrder, OutError)) return false;
		TMap<FString, TSharedPtr<FJsonObject>> StatementsBySourceId;
		for (const TSharedPtr<FJsonValue>& Value : SourceStatements)
		{
			TSharedPtr<FJsonObject> Statement;
			if (!TryObjectValue(Value, Statement)) continue;
			const FString SourceId = StringFieldAny(Statement, { TEXT("sourceId"), TEXT("source_id") });
			if (!SourceId.IsEmpty()) StatementsBySourceId.Add(SourceId, Statement);
		}
		TArray<TSharedPtr<FJsonObject>> OrderedStatements;
		if (ExecutionOrder.Num() > 0)
		{
			for (const TSharedPtr<FJsonValue>& Value : ExecutionOrder)
			{
				FString SourceId;
				if (!TryStringValue(Value, SourceId) || !StatementsBySourceId.Contains(SourceId))
				{
					OutError = FString::Printf(TEXT("Ubergraph '%s' has an unresolved genericIR source statement."), *UbergraphName);
					return false;
				}
				OrderedStatements.Add(StatementsBySourceId.FindRef(SourceId));
			}
		}
		else
		{
			for (const TSharedPtr<FJsonValue>& Value : SourceStatements)
			{
				TSharedPtr<FJsonObject> Statement;
				if (TryObjectValue(Value, Statement)) OrderedStatements.Add(Statement);
			}
		}
		FEventEntryDispatchIdentity EntryDispatchIdentity;
		bool bHasEntryDispatch = false;
		if (!FindUniqueEventEntryDispatch(Ubergraph, EntryDispatchIdentity, bHasEntryDispatch, OutError))
		{
			OutReport.RecordUnsupported(TEXT("event_graph_entry_dispatch"), OutError);
			return false;
		}
		int32 EntryDispatchStatementIndex = INDEX_NONE;
		if (bHasEntryDispatch && !FindOrderedEntryDispatchIndex(OrderedStatements,
			EntryDispatchIdentity, EntryDispatchStatementIndex, OutError))
		{
			OutReport.RecordUnsupported(TEXT("event_graph_entry_dispatch"), OutError);
			return false;
		}
		Context.bHasEventEntryDispatchIdentity = bHasEntryDispatch;
		if (bHasEntryDispatch) Context.EventEntryDispatchIdentity = EntryDispatchIdentity;

		struct FEventGraphRoute
		{
			TSharedPtr<FJsonObject> EntryDescriptor;
			TSharedPtr<FJsonObject> WrapperDescriptor;
			UK2Node_Event* EventNode = nullptr;
			int32 TargetStatement = INDEX_NONE;
		};
		TArray<FEventGraphRoute> Routes;
		TArray<int32> EventEntryIndices;
		const UEdGraphSchema_K2* K2Schema = GetDefault<UEdGraphSchema_K2>();
		if (K2Schema == nullptr)
		{
			OutError = TEXT("UE4.27 K2 graph schema is unavailable for event-graph construction.");
			return false;
		}

		for (const TSharedPtr<FJsonValue>& Value : EventEntries)
		{
			TSharedPtr<FJsonObject> Entry;
			FString WrapperName;
			FString WrapperFlagsText;
			int32 TargetOffset = INDEX_NONE;
			if (!TryObjectValue(Value, Entry) || !TryString(Entry, TEXT("sourceFunction"), WrapperName) || WrapperName.IsEmpty())
			{
				OutError = TEXT("EventGraph entry lacks its exact source wrapper name.");
				return false;
			}
			TSharedPtr<FJsonObject> Wrapper = FindFunctionDescriptor(FunctionDescriptors, WrapperName, TEXT("ubergraph_entry_wrapper"));
			uint32 WrapperFlags = 0;
			if (!Wrapper.IsValid() || !TryString(Wrapper, TEXT("flags"), WrapperFlagsText) ||
				!ParseSourceFunctionFlags(WrapperFlagsText, WrapperFlags, OutError))
			{
				if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Event wrapper '%s' has no exact source flags."), *WrapperName);
				return false;
			}
			const TSharedPtr<FJsonObject> EntryPoint = ChildObject(Entry, TEXT("entryPoint"));
			if (!TryNumber(EntryPoint, TEXT("targetVMOffset"), TargetOffset))
			{
				OutError = FString::Printf(TEXT("Event wrapper '%s' lacks an exact ubergraph VM entry offset."), *WrapperName);
				return false;
			}
			const int32* TargetIndex = Context.StatementIndexBySourceOffset.Find(TargetOffset);
			if (TargetIndex == nullptr)
			{
				OutError = FString::Printf(TEXT("Event wrapper '%s' entry offset %d no longer resolves to a prepared source statement."), *WrapperName, TargetOffset);
				return false;
			}

			UClass* FunctionOwnerClass = Blueprint->ParentClass;
			UFunction* ParentFunction = Blueprint->ParentClass ? Blueprint->ParentClass->FindFunctionByName(FName(*WrapperName)) : nullptr;
			if (ParentFunction == nullptr)
			{
				for (const FBPInterfaceDescription& InterfaceDesc : Blueprint->ImplementedInterfaces)
				{
					if (InterfaceDesc.Interface)
					{
						if (UFunction* Fn = InterfaceDesc.Interface->FindFunctionByName(FName(*WrapperName)))
						{
							ParentFunction = Fn;
							FunctionOwnerClass = InterfaceDesc.Interface;
							break;
						}
					}
				}
			}
			if (ParentFunction == nullptr && Blueprint->ParentClass)
			{
				for (UClass* TestClass = Blueprint->ParentClass; TestClass && ParentFunction == nullptr; TestClass = TestClass->GetSuperClass())
				{
					for (const FImplementedInterface& ImplInterface : TestClass->Interfaces)
					{
						if (ImplInterface.Class)
						{
							if (UFunction* Fn = ImplInterface.Class->FindFunctionByName(FName(*WrapperName)))
							{
								ParentFunction = Fn;
								FunctionOwnerClass = ImplInterface.Class;
								break;
							}
						}
					}
				}
			}
			const bool bHasParentEvent = ParentFunction != nullptr && ParentFunction->HasAnyFunctionFlags(FUNC_Event | FUNC_BlueprintEvent);
			if (ParentFunction != nullptr && !bHasParentEvent)
			{
				OutError = FString::Printf(TEXT("Source event wrapper '%s' collides with a non-event function in parent '%s'."),
					*WrapperName, *FunctionOwnerClass->GetPathName());
				OutReport.RecordUnsupported(TEXT("event_signature"), OutError);
				return false;
			}
			UK2Node_Event* EventNode = nullptr;
			if (PreparedEventNodes != nullptr)
			{
				UK2Node_Event* const* Prepared = PreparedEventNodes->Find(FName(*WrapperName));
				EventNode = Prepared != nullptr ? *Prepared : nullptr;
				const bool bPreparedIdentityMatches = EventNode != nullptr && EventNode->GetGraph() == EventGraph &&
					EventNode->GetFunctionName() == FName(*WrapperName) && EventNode->FunctionFlags == WrapperFlags &&
					EventNode->bOverrideFunction == bHasParentEvent &&
					(!bHasParentEvent || EventNode->EventReference.GetMemberParentClass() == FunctionOwnerClass);
				if (!bPreparedIdentityMatches)
				{
					OutError = FString::Printf(TEXT("Prepared event entry '%s' is missing or differs from its exact source signature."), *WrapperName);
					OutReport.RecordUnsupported(TEXT("event_signature"), OutError);
					return false;
				}
			}
			else
			{
				if (bHasParentEvent)
				{
					EventNode = AddNode<UK2Node_Event>(Context);
				}
				else
				{
					EventNode = AddNode<UK2Node_CustomEvent>(Context);
				}
				EventNode->FunctionFlags = WrapperFlags;
				if (bHasParentEvent)
				{
					EventNode->bOverrideFunction = true;
					EventNode->EventReference.SetExternalMember(FName(*WrapperName), FunctionOwnerClass);
				}
				else
				{
					EventNode->bOverrideFunction = false;
					EventNode->CustomFunctionName = FName(*WrapperName);
				}
				EventNode->AllocateDefaultPins();
			}

			const TArray<TSharedPtr<FJsonValue>> Params = ArrayFieldAny(Wrapper, { TEXT("params") });
			const TMap<FName, FEdGraphPinType>* WrapperPinTypes = WrapperParameterPinTypes.Find(WrapperName);
			for (const TSharedPtr<FJsonValue>& ParamValue : Params)
			{
				TSharedPtr<FJsonObject> Param;
				FString ParamName;
				FString Direction;
				FString ParamFlags;
				if (!TryObjectValue(ParamValue, Param) || !TryString(Param, TEXT("name"), ParamName) || ParamName.IsEmpty() ||
					!TryString(Param, TEXT("direction"), Direction) || !TryString(Param, TEXT("flags"), ParamFlags))
				{
					OutError = FString::Printf(TEXT("Event wrapper '%s' has a parameter without exact name/direction/flags."), *WrapperName);
					return false;
				}
				const bool bIsReference = HasCsvToken(ParamFlags, TEXT("CPF_ReferenceParm"));
				const bool bIsEventInput = Direction != TEXT("output") || bIsReference;
				if (!bIsEventInput) continue;
				const FEdGraphPinType* ExpectedPinType = WrapperPinTypes ? WrapperPinTypes->Find(FName(*ParamName)) : nullptr;
				if (ExpectedPinType == nullptr)
				{
					OutError = FString::Printf(TEXT("Event wrapper '%s' parameter '%s' has no exact importer-resolved K2 pin type."), *WrapperName, *ParamName);
					return false;
				}
				UEdGraphPin* EventPin = EventNode->FindPin(FName(*ParamName), EGPD_Output);
				if (EventPin == nullptr && !bHasParentEvent && PreparedEventNodes == nullptr)
				{
					if (UK2Node_CustomEvent* CustomEventNode = Cast<UK2Node_CustomEvent>(EventNode))
					{
                        EventPin = CustomEventNode->CreateUserDefinedPin(FName(*ParamName), *ExpectedPinType, EGPD_Output, false);
					}
					else
					{
						EventPin = EventNode->CreatePin(EGPD_Output, *ExpectedPinType, FName(*ParamName));
					}
				}
				const bool bTypesMatch = (EventPin != nullptr) && (
					K2Schema->ArePinTypesCompatible(*ExpectedPinType, EventPin->PinType, Blueprint->GeneratedClass) ||
					(ExpectedPinType->PinCategory == EventPin->PinType.PinCategory &&
					 ExpectedPinType->PinSubCategoryObject == EventPin->PinType.PinSubCategoryObject &&
					 ExpectedPinType->ContainerType == EventPin->PinType.ContainerType)
				);
				if (!bTypesMatch)
				{
					OutError = FString::Printf(TEXT("Event wrapper '%s' parameter pin '%s' does not match its exact source pin type."), *WrapperName, *ParamName);
					OutReport.RecordUnsupported(TEXT("event_signature"), OutError);
					return false;
				}
			}
			const TArray<TSharedPtr<FJsonValue>> StageRecords = ArrayFieldAny(Entry, { TEXT("parameterStaging") });
			for (const TSharedPtr<FJsonValue>& StageValue : StageRecords)
			{
				TSharedPtr<FJsonObject> Stage;
				FString ParamName;
				FString TargetLocal;
				if (!TryObjectValue(StageValue, Stage) ||
					!TryString(Stage, TEXT("sourceParameterName"), ParamName) ||
					!TryString(Stage, TEXT("targetPersistentFrameField"), TargetLocal))
				{
					OutError = FString::Printf(TEXT("Event wrapper '%s' has a malformed exact parameter-staging record."), *WrapperName);
					return false;
				}
				if (EventNode->FindPin(FName(*ParamName), EGPD_Output) == nullptr)
				{
					OutError = FString::Printf(TEXT("Event wrapper '%s' parameter '%s' has no exact K2 event output pin for frame staging."), *WrapperName, *ParamName);
					OutReport.RecordUnsupported(TEXT("event_signature"), OutError);
					return false;
				}
				if (!LocalTypes->Contains(FName(*TargetLocal)))
				{
					OutError = FString::Printf(TEXT("Event wrapper '%s' staging target '%s' has no exact ubergraph local type."), *WrapperName, *TargetLocal);
					OutReport.RecordUnsupported(TEXT("event_graph_local_types"), OutError);
					return false;
				}
			}

			FEventGraphRoute Route;
			Route.EntryDescriptor = Entry;
			Route.WrapperDescriptor = Wrapper;
			Route.EventNode = EventNode;
			Route.TargetStatement = *TargetIndex;
			Routes.Add(MoveTemp(Route));
			EventEntryIndices.Add(*TargetIndex);
			if (OutPreparedEventNodes != nullptr)
			{
				const FName EntryName(*WrapperName);
				if (OutPreparedEventNodes->Contains(EntryName))
				{
					OutError = FString::Printf(TEXT("Event graph repeats source entry '%s'."), *WrapperName);
					OutReport.RecordUnsupported(TEXT("event_signature"), OutError);
					return false;
				}
				OutPreparedEventNodes->Add(EntryName, EventNode);
			}
			if (!bPrepareEntrySignaturesOnly) Context.Report->RecordEmitted(TEXT("ubergraph_event_entry"));
		}
		if (bPrepareEntrySignaturesOnly) return true;

		if (!ResolveExecutionFlowStack(Context, OrderedStatements, EventEntryIndices, OutError,
			bHasEntryDispatch ? &EntryDispatchIdentity : nullptr))
		{
			OutReport.RecordUnsupported(TEXT("execution_flow_stack"), OutError);
			return false;
		}
		for (FEventGraphRoute& Route : Routes)
		{
			const int32* EntryVariant = Context.EventEntrySeedVariantBySourceStatement.Find(Route.TargetStatement);
			if (EntryVariant == nullptr)
			{
				OutError = FString::Printf(TEXT("Event wrapper '%s' has no state-specialized entry block with the exact verified source-prefix execution stack."),
					*StringFieldAny(Route.WrapperDescriptor, { TEXT("name") }));
				return false;
			}
			Route.TargetStatement = *EntryVariant;
		}
		for (int32 Index = 0; Index < Context.Statements.Num(); ++Index)
		{
			FStatementEmission& Record = Context.Statements[Index];
			if (!OrderedStatements.IsValidIndex(Record.SourceStatementIndex) ||
				!EmitStatementNode(OrderedStatements[Record.SourceStatementIndex], Context, Record, OutError))
			{
				if (Record.Opcode.IsEmpty()) Record.Opcode = GetOpcodeFamily(Record.Ast);
				OutReport.RecordUnsupported(Record.Opcode, FString::Printf(TEXT("%s bytecodeIndex=%d: %s"), *UbergraphName, Record.BytecodeIndex, *OutError));
				return false;
			}
		}
		if (!WireEventGraphControlFlow(Context, OutError)) return false;

		for (const FEventGraphRoute& Route : Routes)
		{
			UEdGraphPin* PreviousExec = Route.EventNode ? Route.EventNode->FindPin(UEdGraphSchema_K2::PN_Then, EGPD_Output) : nullptr;
			const TArray<TSharedPtr<FJsonValue>> StageRecords = ArrayFieldAny(Route.EntryDescriptor, { TEXT("parameterStaging") });
			for (const TSharedPtr<FJsonValue>& StageValue : StageRecords)
			{
				TSharedPtr<FJsonObject> Stage;
				FString ParamName;
				FString TargetLocal;
				if (!TryObjectValue(StageValue, Stage) ||
					!TryString(Stage, TEXT("sourceParameterName"), ParamName) ||
					!TryString(Stage, TEXT("targetPersistentFrameField"), TargetLocal))
				{
					OutError = TEXT("A preflighted event parameter-staging record changed before emission.");
					return false;
				}
			UK2Node_TemporaryVariable* Temp = FindOrCreateTemporaryLocal(Context, TargetLocal, OutError);
			UEdGraphPin* TempVariablePin = Temp ? Temp->GetVariablePin() : nullptr;
			UK2Node_AssignmentStatement* Assignment = AddNode<UK2Node_AssignmentStatement>(Context);
			Assignment->AllocateDefaultPins();
			UEdGraphPin* ExecIn = Assignment->FindPin(UEdGraphSchema_K2::PN_Execute, EGPD_Input);
			UEdGraphPin* Then = Assignment->GetThenPin();
			UEdGraphPin* EventValue = Route.EventNode->FindPin(FName(*ParamName), EGPD_Output);
			if (TempVariablePin == nullptr || ExecIn == nullptr || Then == nullptr || EventValue == nullptr ||
				!K2Schema->ArePinTypesCompatible(EventValue->PinType, TempVariablePin->PinType, Blueprint->GeneratedClass) ||
				!Connect(TempVariablePin, Assignment->GetVariablePin(), OutError) ||
				!Connect(EventValue, Assignment->GetValuePin(), OutError) ||
				!Connect(PreviousExec, ExecIn, OutError))
			{
				if (OutError.IsEmpty()) OutError = FString::Printf(TEXT("Event parameter '%s' did not stage into exact ubergraph local '%s'."), *ParamName, *TargetLocal);
				OutReport.RecordUnsupported(TEXT("event_parameter_staging"), OutError);
				return false;
			}
			PreviousExec = Then;
			OutReport.RecordEmitted(TEXT("EX_LetValueOnPersistentFrame"));
		}

		TSet<int32> Visited;
		const int32 FirstExec = FindNextExecStatement(Context, Route.TargetStatement, Visited);
		if (Context.Statements.IsValidIndex(FirstExec) && !Context.Statements[FirstExec].bReturn)
		{
			UEdGraphPin* TargetIn = Context.Statements[FirstExec].ExecIn;
			if (TargetIn != nullptr && !Connect(PreviousExec, TargetIn, OutError)) return false;
		}
		}
		if (OutReport.GetUnsupportedCount() > InitialUnsupportedCount)
		{
			UE_LOG(LogTemp, Warning, TEXT("EventGraph '%s' contains %d unsupported operation record(s). Continuing."),
				*EventGraph->GetPathName(), OutReport.GetUnsupportedCount() - InitialUnsupportedCount);
		}
		return true;
	}

	bool FKismetBatchGraphEmitter::EmitFunctionBody(UBlueprint* Blueprint, UEdGraph* Graph,
		const TSharedPtr<FJsonObject>& FunctionDescriptor,
		const TMap<FString, TSharedPtr<FJsonObject>>& SourceFunctionDescriptors,
		const TMap<FString, UBlueprint*>& BlueprintsByClassPath,
		FGraphEmissionReport& OutReport, FString& OutError)
	{
        FScopedKismetBytecode Body(FunctionDescriptor, OutError);
        if (!Body.IsValid()) return false;
		OutError.Reset();
		const int32 InitialUnsupportedCount = OutReport.GetUnsupportedCount();
		if (Blueprint == nullptr || Graph == nullptr || !FunctionDescriptor.IsValid())
		{
			OutError = TEXT("Function body emission requires a Blueprint, graph, and parsed descriptor object.");
			return false;
		}
		FEmitContext Context;
		Context.Blueprint = Blueprint;
		Context.Graph = Graph;
		Context.BlueprintsByClassPath = &BlueprintsByClassPath;
		Context.SourceFunctionDescriptors = &SourceFunctionDescriptors;
		Context.Report = &OutReport;
		Context.FunctionDescriptor = FunctionDescriptor;
		Context.FunctionObjectPath = Blueprint->GeneratedClass ? Blueprint->GeneratedClass->GetPathName() :
			(Blueprint->SkeletonGeneratedClass ? Blueprint->SkeletonGeneratedClass->GetPathName() : FString());
		Context.FunctionName = StringFieldAny(FunctionDescriptor, { TEXT("name"), TEXT("functionName") });
		if (Context.FunctionName.IsEmpty())
		{
			OutError = TEXT("Function descriptor is missing its exact source name.");
			return false;
		}
		if (Graph->GetSchema() == nullptr || Graph->GetSchema()->GetGraphType(Graph) != GT_Function || Graph->GetName() != Context.FunctionName)
		{
			OutError = FString::Printf(TEXT("Graph '%s' is not the exact function graph '%s'; event/ubergraph bodies need explicit event-graph topology."), *Graph->GetPathName(), *Context.FunctionName);
			OutReport.RecordUnsupported(TEXT("graph_entry"), OutError);
			return false;
		}
		TArray<UK2Node_FunctionEntry*> Entries;
		Graph->GetNodesOfClass(Entries);
		if (Entries.Num() != 1 || Entries[0]->CustomGeneratedFunctionName != FName(*Context.FunctionName))
		{
			OutError = FString::Printf(TEXT("Function graph '%s' does not have one exact source-named FunctionEntry."), *Context.FunctionName);
			OutReport.RecordUnsupported(TEXT("graph_entry"), OutError);
			return false;
		}
		Context.Entry = Entries[0];
		for (FBPVariableDescription& Local : Context.Entry->LocalVariables) { Local.PropertyFlags |= CPF_BlueprintVisible; }
		TArray<UK2Node_FunctionResult*> Results;
		Graph->GetNodesOfClass(Results);
		if (Results.Num() > 1)
		{
			OutError = FString::Printf(TEXT("Function graph '%s' already has %d result nodes; source signature topology is ambiguous."), *Context.FunctionName, Results.Num());
			return false;
		}
		Context.Result = Results.Num() == 1 ? Results[0] : nullptr;

		TSharedPtr<FJsonObject> Bytecode = ChildObject(FunctionDescriptor, TEXT("bytecode"));
		const TArray<TSharedPtr<FJsonValue>> SourceStatements = ArrayFieldAny(Bytecode, { TEXT("statements") });
		if (SourceStatements.Num() == 0)
		{
			OutError = FString::Printf(TEXT("Function '%s' has no parsed bytecode statements."), *Context.FunctionName);
			OutReport.RecordUnsupported(TEXT("empty_body"), OutError);
			return false;
		}
		TSharedPtr<FJsonObject> GenericIR = ChildObject(Bytecode, TEXT("genericIR"));
		const TArray<TSharedPtr<FJsonValue>> ExecutionOrder = ArrayFieldAny(GenericIR, { TEXT("executionOrder") });
		if (!PrepareStatementIndex(Context, SourceStatements, ExecutionOrder, OutError)) return false;

		TArray<TSharedPtr<FJsonObject>> OrderedStatements;
		if (ExecutionOrder.Num() > 0)
		{
			TMap<FString, TSharedPtr<FJsonObject>> BySourceId;
			for (const TSharedPtr<FJsonValue>& Value : SourceStatements)
			{
				TSharedPtr<FJsonObject> Statement;
				TryObjectValue(Value, Statement);
				BySourceId.Add(StringFieldAny(Statement, { TEXT("sourceId"), TEXT("source_id") }), Statement);
			}
			for (const TSharedPtr<FJsonValue>& Value : ExecutionOrder)
			{
				FString SourceId;
				TryStringValue(Value, SourceId);
				OrderedStatements.Add(BySourceId.FindRef(SourceId));
			}
		}
		else
		{
			for (const TSharedPtr<FJsonValue>& Value : SourceStatements)
			{
				TSharedPtr<FJsonObject> Statement;
				TryObjectValue(Value, Statement);
				OrderedStatements.Add(Statement);
			}
		}
		const TArray<int32> FunctionEntryIndices = { 0 };
		if (!ResolveExecutionFlowStack(Context, OrderedStatements, FunctionEntryIndices, OutError))
		{
			OutReport.RecordUnsupported(TEXT("execution_flow_stack"), OutError);
			return false;
		}
		for (int32 Index = 0; Index < Context.Statements.Num(); ++Index)
		{
			FStatementEmission& Record = Context.Statements[Index];
			if (!OrderedStatements.IsValidIndex(Record.SourceStatementIndex))
			{
				OutError = FString::Printf(TEXT("Expanded function state %d has no exact source statement."), Index);
				return false;
			}
			const TSharedPtr<FJsonObject>& SourceStatement = OrderedStatements[Record.SourceStatementIndex];
			if (!EmitStatementNode(SourceStatement, Context, Record, OutError))
			{
				if (Record.Opcode.IsEmpty()) Record.Opcode = GetOpcodeFamily(Record.Ast);
				OutReport.RecordUnsupported(Record.Opcode, FString::Printf(TEXT("%s bytecodeIndex=%d: %s"), *Context.FunctionName, Record.BytecodeIndex, *OutError));
				return false;
			}
		}
		if (!WireControlFlow(Context, FunctionDescriptor, OutError)) return false;
		if (OutReport.GetUnsupportedCount() > InitialUnsupportedCount)
		{
			UE_LOG(LogTemp, Warning, TEXT("Function '%s' contains %d unsupported operation record(s). Continuing."), *Context.FunctionName,
				OutReport.GetUnsupportedCount() - InitialUnsupportedCount);
		}
		return true;
	}
}
