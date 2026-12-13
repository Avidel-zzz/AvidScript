#pragma once

#include "CoreMinimal.h"

/**
 * Automatic UE 5.8 reflection scanner & C# 12 OOP stub generator (zero manual Profile JSON allowlist).
 * - QueryReflectionSchemaJson: on-demand compact JSON schema query for AI Coding Agents (UClass, UScriptStruct, UEnum).
 * - GenerateCSharpStubsForClasses: emits idiomatic C# inheritance wrappers backed by cached O(1) UeReflect tokens.
 */
class AVIDSCRIPTEDITOR_API FAvidScriptReflectionGenerator
{
public:
	static FString QueryReflectionSchemaJson(const FString& Filter, int32 MaxResults = 16);

	static bool GenerateCSharpStubsForClasses(
		TConstArrayView<FString> ClassNames,
		FString& OutCSharpSource,
		FString& OutError);
};
