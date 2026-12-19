#pragma once

#include "CoreMinimal.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Templates/Function.h"
#include "AvidScriptDynamicClass.generated.h"

struct FAvidScriptDynamicPropertySpec
{
	FName Name;
	FString TypeName; // "float", "double", "int", "long", "bool", "string", "FName", "FVector", "FRotator", "FTransform", "AActor", "UObject"
	bool bEditAnywhere = false;
	bool bBlueprintReadWrite = false;
	bool bBlueprintReadOnly = false;
	FString Category = TEXT("AvidScript");
	bool bReplicated = false;
	FString ReplicatedUsing;
};

struct FAvidScriptDynamicParameterSpec
{
	FName Name;
	FString TypeName;
};

struct FAvidScriptDynamicFunctionSpec
{
	FName Name;
	FString ExportName;
	FString ReturnType = TEXT("void");
	TArray<FAvidScriptDynamicParameterSpec> Parameters;
	bool bIsStatic = false;
	bool bBlueprintCallable = true;
	bool bBlueprintPure = false;
	bool bBlueprintNativeEvent = false;
	bool bServerRpc = false;
	bool bClientRpc = false;
	bool bMulticastRpc = false;
	bool bReliable = false;
	FString Category = TEXT("AvidScript");
};

struct FAvidScriptDynamicClassSpec
{
	FName ClassName;
	FString BaseClassName = TEXT("AActor");
	bool bBlueprintable = true;
	bool bBlueprintType = true;
	bool bHasBeginPlay = false;
	bool bHasTick = false;
	bool bHasEndPlay = false;
	TArray<FAvidScriptDynamicPropertySpec> Properties;
	TArray<FAvidScriptDynamicFunctionSpec> Functions;

	AVIDSCRIPTRUNTIME_API FString ComputeStructuralSignature() const;
};

using FAvidScriptDynamicFunctionHandler = TFunction<void(UObject* Context, FFrame& Stack, RESULT_DECL)>;
using FAvidScriptDynamicReinstanceCallback = TFunction<void(UClass* OldClass, UClass* NewClass)>;

enum class EAvidScriptFastPropKind : uint8
{
	Other = 0,
	Int32,
	Int64,
	Float,
	Double,
	Bool
};

struct FAvidScriptFastPropSlot
{
	int32 Offset = INDEX_NONE;
	EAvidScriptFastPropKind Kind = EAvidScriptFastPropKind::Other;
	uint8 bReplicated = 0;
	uint16 RepIndex = MAX_uint16;
};

/**
 * Pure-plugin runtime-synthesized UE UClass for AvidScript 2.0.
 * Enables zero-UHT, zero-C++-rebuild, zero-Editor-restart structural hot reload
 * (adding/modifying UPROPERTY/UFUNCTION/defaults) while remaining a first-class UBlueprintGeneratedClass.
 */
UCLASS()
class AVIDSCRIPTRUNTIME_API UAvidScriptDynamicClass : public UBlueprintGeneratedClass
{
	GENERATED_BODY()

public:
	uint32 StructuralGeneration = 0;
	FString StructuralSignature;
	FString OwningModuleId;
	bool bHasScriptBeginPlay = false;
	bool bHasScriptTick = false;
	bool bHasScriptEndPlay = false;
	bool bHasReplicatedMembers = false;
	TArray<FProperty*> OrderedScriptProperties;
	TArray<FAvidScriptFastPropSlot> FastScriptPropertySlots;
	TMap<FName, FAvidScriptDynamicFunctionHandler> FunctionHandlers;

	virtual void GetLifetimeBlueprintReplicationList(TArray<class FLifetimeProperty>& OutLifetimeProps) const override;

	FProperty* GetScriptPropertyByIndex(int32 PropIndex) const
	{
		return OrderedScriptProperties.IsValidIndex(PropIndex) ? OrderedScriptProperties[PropIndex] : nullptr;
	}

	FORCEINLINE const FAvidScriptFastPropSlot* GetFastScriptPropertySlot(int32 PropIndex) const
	{
		return FastScriptPropertySlots.IsValidIndex(PropIndex) ? &FastScriptPropertySlots[PropIndex] : nullptr;
	}

	void RegisterFunctionHandler(FName FunctionName, FAvidScriptDynamicFunctionHandler Handler);
	const FAvidScriptDynamicFunctionHandler* FindFunctionHandler(FName FunctionName) const;

	DECLARE_FUNCTION(execAvidScriptDynamicFunction);
};

/**
 * Registry and builder for AvidScript 2.0 dynamic UE classes.
 * Consumes the exact JSON emitted in the WASM custom section `avidscript2.dynamic_types`.
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptDynamicTypeRegistry
{
public:
	static FAvidScriptDynamicTypeRegistry& Get();

	/** Optional Editor hook invoking FBlueprintCompileReinstancer::ReplaceInstancesOfClass. */
	void SetReinstanceCallback(FAvidScriptDynamicReinstanceCallback Callback);

	/** Parses `avidscript2.dynamic_types.v1` JSON into class specs. */
	static bool ParseMetadataJson(
		const FString& JsonText,
		TArray<FAvidScriptDynamicClassSpec>& OutSpecs,
		FString& OutError);

	/**
	 * Creates or hot-reloads a dynamic UClass in-memory.
	 * - Body-only change (identical structural signature): reuses existing UClass*, sets bOutStructuralChange = false.
	 * - Structural change (new/edited properties or function signatures): builds new UClass*, retires old UClass*,
	 *   and triggers Editor reinstancing of live instances with property migration.
	 */
	UAvidScriptDynamicClass* RegisterOrUpdateClass(
		const FAvidScriptDynamicClassSpec& Spec,
		bool& bOutStructuralChange,
		FString& OutError);

	UAvidScriptDynamicClass* FindClass(FName ClassName) const;

	/** Cleanly retires and unroots a dynamic class (for tests and shutdown). */
	void UnregisterClass(FName ClassName);

private:
	UPackage* GetOrCreateDynamicPackage();
	UClass* ResolveBaseClass(const FString& BaseClassName) const;
	FProperty* CreatePropertyForType(
		FFieldVariant Owner,
		FName Name,
		const FString& TypeName,
		FString& OutError) const;
	UAvidScriptDynamicClass* BuildClassObject(
		UPackage* OuterPackage,
		const FAvidScriptDynamicClassSpec& Spec,
		UClass* SuperClass,
		uint32 Generation,
		const FString& Signature,
		FString& OutError);

	TWeakObjectPtr<UPackage> DynamicPackage;
	TMap<FName, TWeakObjectPtr<UAvidScriptDynamicClass>> ActiveClasses;
	FAvidScriptDynamicReinstanceCallback ReinstanceCallback;
};
