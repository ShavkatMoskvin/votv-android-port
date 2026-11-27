#pragma once

#include "CoreMinimal.h"
#include "EdGraph/EdGraphPin.h"

class UBlueprint;
class UEdGraph;
class UK2Node_Event;
class FJsonObject;

namespace VotVAssetTools
{
	/** Per-function evidence about operations materialized as native K2 graph nodes. */
	struct FGraphEmissionReport
	{
		TMap<FString, int32> EmittedOpcodeFamilies;
		TMap<FString, int32> UnsupportedOpcodeFamilies;
		TArray<FString> UnsupportedOperations;

		void RecordEmitted(const FString& OpcodeFamily);
		void RecordUnsupported(const FString& OpcodeFamily, const FString& Detail);
		int32 GetUnsupportedCount() const;
		bool HasUnsupported() const { return GetUnsupportedCount() > 0; }
	};

	/** Exact source identity for the one ubergraph computed jump that dispatches verified event routes. */
	struct FEventEntryDispatchIdentity
	{
		FString SourceId;
		int32 SourceOffset = INDEX_NONE;
		int32 BytecodeIndex = INDEX_NONE;
	};

	/**
	 * Builds function bodies from parsed source bytecode descriptors. The caller
	 * creates the original-path Blueprint, function graph, signature and local
	 * variable descriptions first. Unknown or unresolvable operations are
	 * reported as unsupported and make emission fail; they are never replaced by
	 * empty or no-op bodies.
	 */
	class FKismetBatchGraphEmitter
	{
	public:
		static bool PreflightFunction(
			const TSharedPtr<FJsonObject>& FunctionDescriptor,
			FGraphEmissionReport& OutReport,
			FString& OutError);

		/** Preflights source event wrappers and their original ubergraph entry offsets. */
		static bool PreflightUbergraphEventGraph(
			const TSharedPtr<FJsonObject>& BlueprintDescriptor,
			const TArray<TSharedPtr<FJsonObject>>& FunctionDescriptors,
			FGraphEmissionReport& OutReport,
			FString& OutError);

		static bool EmitFunctionBody(
			UBlueprint* Blueprint,
			UEdGraph* Graph,
			const TSharedPtr<FJsonObject>& FunctionDescriptor,
			const TMap<FString, TSharedPtr<FJsonObject>>& SourceFunctionDescriptors,
			const TMap<FString, UBlueprint*>& BlueprintsByClassPath,
			FGraphEmissionReport& OutReport,
			FString& OutError);

		/**
		 * Emits original ubergraph basic blocks into the real EventGraph and routes
		 * source event wrappers directly to their bytecode-offset-mapped entries.
		 * UE's generated ExecuteUbergraph function is deliberately not represented
		 * as a separately named function graph.
		 */
		static bool EmitUbergraphEventGraph(
			UBlueprint* Blueprint,
			UEdGraph* EventGraph,
			const TSharedPtr<FJsonObject>& BlueprintDescriptor,
			const TArray<TSharedPtr<FJsonObject>>& FunctionDescriptors,
			const TMap<FString, TMap<FName, FEdGraphPinType>>& UbergraphLocalsByFunction,
			const TMap<FString, TMap<FName, FEdGraphPinType>>& WrapperParameterPinTypes,
			const TMap<FString, UBlueprint*>& BlueprintsByClassPath,
			FGraphEmissionReport& OutReport,
			FString& OutError,
			bool bPrepareEntrySignaturesOnly = false,
			const TMap<FName, UK2Node_Event*>* PreparedEventNodes = nullptr,
			TMap<FName, UK2Node_Event*>* OutPreparedEventNodes = nullptr,
			const TMap<FString, TSharedPtr<FJsonObject>>* SourceFunctionDescriptors = nullptr);
	};
}
