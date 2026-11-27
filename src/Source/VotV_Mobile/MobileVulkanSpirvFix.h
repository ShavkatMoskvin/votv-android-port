#pragma once

#include "CoreMinimal.h"

namespace MobileVulkanSpirvFix
{
inline bool HasConflictingSampleMaskInAndOut(const uint32* Words, size_t WordCount)
{
	if (!Words || WordCount < 5 || Words[0] != 0x07230203u)
	{
		return false;
	}

	TSet<uint32> BuiltInSampleMaskIds;
	size_t ValidEndWord = WordCount;
	size_t Index = 5;
	while (Index < WordCount)
	{
		const uint32 Word = Words[Index];
		const uint32 WordLen = Word >> 16;
		const uint32 OpCode = Word & 0xFFFFu;
		if (WordLen == 0 || Index + WordLen > WordCount)
		{
			ValidEndWord = Index;
			break;
		}
		// OpDecorate (71) <TargetId> BuiltIn (11) SampleMask (20)
		if (OpCode == 71u && WordLen >= 4u && Words[Index + 2] == 11u && Words[Index + 3] == 20u)
		{
			BuiltInSampleMaskIds.Add(Words[Index + 1]);
		}
		Index += WordLen;
	}

	if (BuiltInSampleMaskIds.Num() == 0)
	{
		return false;
	}

	bool bHasInput = false;
	bool bHasOutput = false;
	Index = 5;
	while (Index < ValidEndWord)
	{
		const uint32 Word = Words[Index];
		const uint32 WordLen = Word >> 16;
		const uint32 OpCode = Word & 0xFFFFu;
		// OpVariable (59) <ResultType> <ResultId> <StorageClass>
		if (OpCode == 59u && WordLen >= 4u && BuiltInSampleMaskIds.Contains(Words[Index + 2]))
		{
			const uint32 StorageClass = Words[Index + 3];
			if (StorageClass == 1u)
			{
				bHasInput = true;
			}
			else if (StorageClass == 3u)
			{
				bHasOutput = true;
			}
			if (bHasInput && bHasOutput)
			{
				return true;
			}
		}
		Index += WordLen;
	}

	return false;
}

/**
 * Rewrites a SPIR-V fragment shader containing conflicting Input + Output BuiltIn SampleMask
 * decorations (which causes Adreno 660 QGL vkCreateGraphicsPipelines to return VK_ERROR_UNKNOWN).
 * Replaces Input SampleMask loads with OpConstant 0xFFFFFFFF (via OpCopyObject) and removes the
 * Input (and optionally Output) SampleMask variable, decorations, access chains, stores, and entry point interface IDs.
 */
inline bool SanitizeAdrenoSampleMaskSpirv(
	const uint32* Words,
	size_t WordCount,
	bool bStripOutput,
	TArray<uint32>& OutWords)
{
	OutWords.Reset();
	if (!Words || WordCount < 5 || Words[0] != 0x07230203u)
	{
		return false;
	}

	// Pass 1: locate valid instruction boundary (ignore trailing zero padding) and BuiltIn SampleMask IDs.
	TSet<uint32> BuiltInSampleMaskIds;
	size_t ValidEndWord = WordCount;
	size_t Index = 5;
	while (Index < WordCount)
	{
		const uint32 Word = Words[Index];
		const uint32 WordLen = Word >> 16;
		const uint32 OpCode = Word & 0xFFFFu;
		if (WordLen == 0 || Index + WordLen > WordCount)
		{
			ValidEndWord = Index;
			break;
		}
		if (OpCode == 71u && WordLen >= 4u && Words[Index + 2] == 11u && Words[Index + 3] == 20u)
		{
			BuiltInSampleMaskIds.Add(Words[Index + 1]);
		}
		Index += WordLen;
	}

	if (BuiltInSampleMaskIds.Num() == 0)
	{
		return false;
	}

	// Pass 2: classify SampleMask variables (Input=1, Output=3), derived access chains, loads, and OpTypeInt IDs.
	TSet<uint32> IntTypeIds;
	TSet<uint32> InVars;
	TSet<uint32> OutVars;
	TSet<uint32> InAcs;
	TSet<uint32> OutAcs;
	TSet<uint32> NeededElTypes;
	TMap<size_t, uint32> LoadTargets;

	Index = 5;
	while (Index < ValidEndWord)
	{
		const uint32 Word = Words[Index];
		const uint32 WordLen = Word >> 16;
		const uint32 OpCode = Word & 0xFFFFu;

		if (OpCode == 21u && WordLen >= 2u) // OpTypeInt
		{
			IntTypeIds.Add(Words[Index + 1]);
		}
		else if (OpCode == 59u && WordLen >= 4u) // OpVariable
		{
			const uint32 ResultId = Words[Index + 2];
			const uint32 StorageClass = Words[Index + 3];
			if (BuiltInSampleMaskIds.Contains(ResultId))
			{
				if (StorageClass == 1u)
				{
					InVars.Add(ResultId);
				}
				else if (StorageClass == 3u)
				{
					OutVars.Add(ResultId);
				}
			}
		}
		else if ((OpCode == 65u || OpCode == 66u) && WordLen >= 4u) // OpAccessChain / OpInBoundsAccessChain
		{
			const uint32 ResultId = Words[Index + 2];
			const uint32 BaseId = Words[Index + 3];
			if (InVars.Contains(BaseId))
			{
				InAcs.Add(ResultId);
			}
			else if (OutVars.Contains(BaseId))
			{
				OutAcs.Add(ResultId);
			}
		}
		else if (OpCode == 61u && WordLen >= 4u) // OpLoad
		{
			const uint32 ResultType = Words[Index + 1];
			const uint32 PointerId = Words[Index + 3];
			if (InAcs.Contains(PointerId) || InVars.Contains(PointerId))
			{
				NeededElTypes.Add(ResultType);
				LoadTargets.Add(Index, ResultType);
			}
		}

		Index += WordLen;
	}

	// Only rewrite shaders that have BOTH Input and Output SampleMask (exact Adreno QGL bug trigger).
	if (InVars.Num() == 0 || OutVars.Num() == 0)
	{
		return false;
	}

	for (const uint32 ElType : NeededElTypes)
	{
		if (!IntTypeIds.Contains(ElType))
		{
			return false;
		}
	}

	TSet<uint32> RemoveVars = InVars;
	TSet<uint32> RemoveAcs = InAcs;
	if (bStripOutput)
	{
		RemoveVars.Append(OutVars);
		RemoveAcs.Append(OutAcs);
	}

	TArray<uint32> SortedElTypes = NeededElTypes.Array();
	SortedElTypes.Sort();

	uint32 NewBound = Words[3];
	TMap<uint32, uint32> ConstForType;
	for (const uint32 ElType : SortedElTypes)
	{
		ConstForType.Add(ElType, NewBound++);
	}

	OutWords.Reserve(static_cast<int32>(ValidEndWord) + SortedElTypes.Num() * 4);
	for (int32 HeaderIdx = 0; HeaderIdx < 5; ++HeaderIdx)
	{
		OutWords.Add(Words[HeaderIdx]);
	}
	OutWords[3] = NewBound;

	TSet<uint32> EmittedConstTypes;
	Index = 5;
	while (Index < ValidEndWord)
	{
		const uint32 Word = Words[Index];
		const uint32 WordLen = Word >> 16;
		const uint32 OpCode = Word & 0xFFFFu;

		// Skip debug names, decorations, variables, access chains, and (if stripping output) stores.
		if (OpCode == 5u && WordLen >= 2u && RemoveVars.Contains(Words[Index + 1])) // OpName
		{
			Index += WordLen;
			continue;
		}
		if ((OpCode == 71u || OpCode == 56u) && WordLen >= 2u && RemoveVars.Contains(Words[Index + 1])) // OpDecorate / OpDecorateId
		{
			Index += WordLen;
			continue;
		}
		if (OpCode == 59u && WordLen >= 4u && RemoveVars.Contains(Words[Index + 2])) // OpVariable
		{
			Index += WordLen;
			continue;
		}
		if ((OpCode == 65u || OpCode == 66u) && WordLen >= 4u && RemoveAcs.Contains(Words[Index + 2])) // OpAccessChain / OpInBoundsAccessChain
		{
			Index += WordLen;
			continue;
		}
		if (bStripOutput && OpCode == 62u && WordLen >= 3u && (OutAcs.Contains(Words[Index + 1]) || OutVars.Contains(Words[Index + 1]))) // OpStore
		{
			Index += WordLen;
			continue;
		}

		// Filter removed interface variables from OpEntryPoint (15).
		if (OpCode == 15u && WordLen >= 4u)
		{
			uint32 NameWord = 3u;
			while (NameWord < WordLen)
			{
				const uint32 NameChunk = Words[Index + NameWord];
				++NameWord;
				if ((NameChunk & 0xFFu) == 0u ||
					((NameChunk >> 8) & 0xFFu) == 0u ||
					((NameChunk >> 16) & 0xFFu) == 0u ||
					((NameChunk >> 24) & 0xFFu) == 0u)
				{
					break;
				}
			}

			const int32 EntryStartIdx = OutWords.Num();
			for (uint32 Offset = 0; Offset < NameWord; ++Offset)
			{
				OutWords.Add(Words[Index + Offset]);
			}
			for (uint32 Offset = NameWord; Offset < WordLen; ++Offset)
			{
				const uint32 InterfaceId = Words[Index + Offset];
				if (!RemoveVars.Contains(InterfaceId))
				{
					OutWords.Add(InterfaceId);
				}
			}
			const uint32 NewEntryLen = static_cast<uint32>(OutWords.Num() - EntryStartIdx);
			OutWords[EntryStartIdx] = (NewEntryLen << 16) | 15u;

			Index += WordLen;
			continue;
		}

		// Replace Input SampleMask OpLoad (61) with OpCopyObject (83) referencing Const 0xFFFFFFFF.
		if (const uint32* ElTypePtr = LoadTargets.Find(Index))
		{
			const uint32 ElType = *ElTypePtr;
			const uint32 ConstId = ConstForType[ElType];
			OutWords.Add((4u << 16) | 83u);
			OutWords.Add(ElType);
			OutWords.Add(Words[Index + 2]);
			OutWords.Add(ConstId);
			Index += WordLen;
			continue;
		}

		for (uint32 Offset = 0; Offset < WordLen; ++Offset)
		{
			OutWords.Add(Words[Index + Offset]);
		}

		// Emit OpConstant 0xFFFFFFFF right after the corresponding OpTypeInt declaration.
		if (OpCode == 21u && WordLen >= 2u)
		{
			const uint32 TypeId = Words[Index + 1];
			if (const uint32* ConstIdPtr = ConstForType.Find(TypeId))
			{
				if (!EmittedConstTypes.Contains(TypeId))
				{
					EmittedConstTypes.Add(TypeId);
					OutWords.Add((4u << 16) | 43u);
					OutWords.Add(TypeId);
					OutWords.Add(*ConstIdPtr);
					OutWords.Add(0xFFFFFFFFu);
				}
			}
		}

		Index += WordLen;
	}

	return EmittedConstTypes.Num() == NeededElTypes.Num();
}
} // namespace MobileVulkanSpirvFix
