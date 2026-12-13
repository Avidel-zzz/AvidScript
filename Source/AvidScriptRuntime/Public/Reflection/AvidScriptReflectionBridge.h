#pragma once

#include "CoreMinimal.h"
#include "Safety/AvidScriptObjectRegistry.h"

/**
 * Generalized cached UE 5.8 reflection bridge for AvidScript 2.0.
 * - Resolves UClass/UFunction/FProperty once into dense integer tokens (O(1) hot path, zero string lookup per call).
 * - Marshals scalars, UTF-16 FString/FName/FText, 64-bit LWC FVector/FRotator, compound UStructs (FHitResult, FGameplayTag),
 *   {Slot, Generation} UObject* handles, and TArray<T> (including TArray<UObject*>) with ZERO manual Release().
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptReflectionBridge
{
public:
	explicit FAvidScriptReflectionBridge(FAvidScriptObjectRegistry& InObjectRegistry);

	int32 ResolveFunction(const FString& ClassName, const FString& FunctionName);
	int32 ResolveProperty(const FString& ClassName, const FString& PropertyName);

	bool InvokeFunction(
		int64 PackedObjHandle,
		int32 FuncToken,
		TArrayView<uint8> ScratchMem,
		int32 ArgsOffset,
		int32 OutOffset,
		FString& OutTrapMessage);

	int32 GetPropertyBytes(
		int64 PackedObjHandle,
		int32 PropToken,
		TArrayView<uint8> ScratchMem,
		int32 OutOffset,
		int32 MaxBytes,
		FString& OutTrapMessage);

	bool SetPropertyBytes(
		int64 PackedObjHandle,
		int32 PropToken,
		TArrayView<uint8> ScratchMem,
		int32 InOffset,
		int32 ByteLen,
		FString& OutTrapMessage);

	int32 GetArrayLength(int64 PackedObjHandle, int32 PropToken, FString& OutTrapMessage);
	bool ClearArray(int64 PackedObjHandle, int32 PropToken, FString& OutTrapMessage);
	int32 GetArrayElement(
		int64 PackedObjHandle,
		int32 PropToken,
		int32 Index,
		TArrayView<uint8> ScratchMem,
		int32 OutOffset,
		int32 MaxBytes,
		FString& OutTrapMessage);
	bool AddArrayElement(
		int64 PackedObjHandle,
		int32 PropToken,
		TArrayView<uint8> ScratchMem,
		int32 InOffset,
		int32 ByteLen,
		FString& OutTrapMessage);

	void Reset();

private:
	struct FCachedFunction
	{
		TWeakObjectPtr<UClass> OwnerClass;
		TWeakObjectPtr<UFunction> Function;
		TArray<FProperty*> InputParams;
		TArray<FProperty*> OutputParams;
		FProperty* ReturnParam = nullptr;
	};

	struct FCachedProperty
	{
		TWeakObjectPtr<UClass> OwnerClass;
		FName PropertyName;
		FProperty* Property = nullptr;
	};

	UClass* FindClassByName(const FString& ClassName) const;
	UObject* ResolveTargetObject(int64 PackedHandle, FString& OutTrapMessage) const;
	FProperty* ResolveLiveProperty(int32 PropToken, UObject* TargetObj, FString& OutTrapMessage);

	bool WritePropertyValue(
		const FProperty* Prop,
		const void* ValuePtr,
		TArrayView<uint8> Mem,
		int32& InOutOffset,
		int32 MaxEndOffset,
		FString& OutTrapMessage);

	bool ReadPropertyValue(
		const FProperty* Prop,
		void* OutValuePtr,
		TArrayView<uint8> Mem,
		int32& InOutOffset,
		int32 MaxEndOffset,
		FString& OutTrapMessage);

	FAvidScriptObjectRegistry& ObjectRegistry;
	TArray<FCachedFunction> CachedFunctions;
	TMap<FString, int32> FunctionTokenMap;
	TArray<FCachedProperty> CachedProperties;
	TMap<FString, int32> PropertyTokenMap;
};
