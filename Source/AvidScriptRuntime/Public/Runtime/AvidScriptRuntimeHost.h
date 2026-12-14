#pragma once

#include "CoreMinimal.h"
#include "AvidScriptAotPrecompiler.h"
#include "AvidScriptWasmComponent.h"
#include "Debugging/AvidScriptDebugController.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Events/AvidScriptDelegateBridge.h"
#include "Reflection/AvidScriptReflectionBridge.h"
#include "Safety/AvidScriptObjectRegistry.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

class FAvidScriptWasmEngine;
class FAvidScriptWasmInstance;
class FAvidScriptWasmModule;

struct FAvidScriptWitFuncBinding
{
	FString FunctionName;
	TArray<EAvidScriptWitValKind> ParamKinds;
	bool bHasReturn = false;
	EAvidScriptWitValKind ReturnKind = EAvidScriptWitValKind::S32;
};

struct FAvidScriptWitComponentReloadResult
{
	bool bSucceeded = false;
	FString ComponentId;
	FString InterfaceName;
	double LoadAndInstantiateMs = 0.0;
};

struct FAvidScriptModuleReloadResult
{
	bool bSucceeded = false;
	bool bAnyStructuralChange = false;
	FString ModuleId;
	FString WasmSha256;
	double LoadAndInstantiateMs = 0.0;
	TArray<FName> RegisteredClasses;
	TArray<FName> StructurallyReloadedClasses;
};

/**
 * AvidScript 2.0 end-to-end runtime host:
 * - Owns Wasmtime v45 (WasmGC + Wasm Exceptions + Epoch watchdog) engine
 * - Owns {Slot, Generation} FAvidScriptObjectRegistry for fail-closed UObject safety
 * - Loads/hot-reloads WasmGC modules transactionally (candidate failure preserves live state)
 * - Synthesizes/reinstances dynamic UClasses from `avidscript2.dynamic_types` custom section
 * - Binds generalized UE FFI host imports (O(1) property access, 64-bit LWC FVector/FRotator, UTF-16 FString)
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptRuntimeHost
{
public:
	struct FLoadedModule;
	struct FLoadedWitComponent;

	FAvidScriptRuntimeHost();
	~FAvidScriptRuntimeHost();

	static FAvidScriptRuntimeHost& Get();

	bool Initialize(FString& OutError);
	bool IsInitialized() const { return WasmEngine.IsValid(); }

	bool LoadOrReloadModule(
		const FString& ModuleId,
		TConstArrayView<uint8> WasmBytes,
		FAvidScriptModuleReloadResult& OutResult,
		FString& OutError,
		bool bUseSpeedTier = false);

	/** Zero-JIT Shipping loader: deserializes a precompiled `.cwasm` AOT artifact directly into UE 5.8 (<2ms). */
	bool LoadPrecompiledModule(
		const FString& ModuleId,
		TConstArrayView<uint8> PrecompiledCwasmBytes,
		const FString& DynamicTypesMetadataJson,
		EAvidScriptAotTarget HostTarget,
		FAvidScriptModuleReloadResult& OutResult,
		FString& OutError);

	bool CallModuleExportFast(
		const FString& ModuleId,
		const FString& ExportName,
		TConstArrayView<struct FAvidScriptWasmValue> Args,
		struct FAvidScriptWasmValue* OptionalOutResult,
		FString& OutError);

	bool GetModuleLinearMemory(const FString& ModuleId, TArrayView<uint8>& OutMemory);

	bool LoadOrReloadWitComponent(
		const FString& ComponentId,
		const FString& InterfaceName,
		TConstArrayView<uint8> ComponentBytes,
		TConstArrayView<FAvidScriptWitFuncBinding> ExportedFuncs,
		FAvidScriptWitComponentReloadResult& OutResult,
		FString& OutError);

	bool UnloadWitComponent(const FString& ComponentId);

	bool PumpAsyncTicks(const FString& ModuleId, int32& OutCompletedCount, FString& OutError);
	int32 PumpAllModulesFrame(float DeltaSeconds);
	void DispatchActorBeginPlay(AActor* Actor);
	void DispatchActorTick(AActor* Actor, float DeltaSeconds);
	void DispatchActorEndPlay(AActor* Actor);
	void DispatchActorEndPlayByHandle(const FString& ModuleId, const FString& ClassName, bool bHasEndPlay, uint64 PackedHandle);
	void DispatchScriptEvent(const FString& ModuleId, int32 EventId, uint64 TargetPackedHandle, uint64 PayloadPackedHandle);
	void UnbindActor(AActor* Actor);
	bool ExecuteEphemeralProbe(
		TConstArrayView<uint8> WasmBytes,
		const FString& ExportName,
		UObject* OptionalTargetObject,
		FString& OutResultText,
		double& OutRunMs,
		FString& OutError);
	bool UnloadModule(const FString& ModuleId);
	void Shutdown();

	FAvidScriptObjectRegistry& GetObjectRegistry() { return ObjectRegistry; }
	const FAvidScriptObjectRegistry& GetObjectRegistry() const { return ObjectRegistry; }
	FAvidScriptReflectionBridge& GetReflectionBridge() { return ReflectionBridge; }
	FAvidScriptDelegateBridge& GetDelegateBridge() { return DelegateBridge; }
	FAvidScriptDebugController& GetDebugController() { return DebugController; }
	FString GetLastRuntimeError() const { return LastRuntimeError; }
	void GetLoadedModuleSummaries(TArray<TPair<FString, TArray<FName>>>& OutModules) const;

private:
	void BuildHostImports(TArray<struct FAvidScriptWasmHostImport>& OutImports, const FString& OwningModuleId = FString());
	void BuildRawFastHostImports(TArray<struct FAvidScriptWasmRawHostImport>& OutRawImports);
	UObject* ResolveHandleChecked(int64 PackedHandle, FString& OutTrapMessage) const;
	FProperty* ResolveScriptPropertyChecked(int64 PackedHandle, int32 PropIndex, UObject*& OutObject, FString& OutTrapMessage) const;
	void BindDynamicClassFunctions(
		UAvidScriptDynamicClass* DynClass,
		const FAvidScriptDynamicClassSpec& Spec,
		const TSharedRef<FLoadedModule>& LoadedMod);

	TSharedPtr<FAvidScriptWasmEngine> WasmEngine;
	TSharedPtr<FAvidScriptWasmEngine> SpeedWasmEngine;
	TMap<EAvidScriptAotTarget, TSharedPtr<FAvidScriptWasmEngine>> AotDeserializeEngines;
	FAvidScriptObjectRegistry ObjectRegistry;
	FAvidScriptReflectionBridge ReflectionBridge;
	FAvidScriptDelegateBridge DelegateBridge;
	FAvidScriptDebugController DebugController;
	TMap<FString, TSharedPtr<FLoadedModule>> LoadedModules;
	TMap<FString, TSharedPtr<FLoadedWitComponent>> LoadedWitComponents;
	FString LastRuntimeError;
	uint64 DefaultEpochDeadline = 100000;
};
