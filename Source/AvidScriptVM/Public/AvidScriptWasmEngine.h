#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

enum class EAvidScriptWasmValKind : uint8
{
	I32,
	I64,
	F32,
	F64
};

struct FAvidScriptWasmValue
{
	EAvidScriptWasmValKind Kind = EAvidScriptWasmValKind::I32;
	union
	{
		int32 I32;
		int64 I64;
		float F32;
		double F64;
	} As{0};

	static FAvidScriptWasmValue MakeI32(const int32 Value)
	{
		FAvidScriptWasmValue V;
		V.Kind = EAvidScriptWasmValKind::I32;
		V.As.I32 = Value;
		return V;
	}

	static FAvidScriptWasmValue MakeI64(const int64 Value)
	{
		FAvidScriptWasmValue V;
		V.Kind = EAvidScriptWasmValKind::I64;
		V.As.I64 = Value;
		return V;
	}

	static FAvidScriptWasmValue MakeF32(const float Value)
	{
		FAvidScriptWasmValue V;
		V.Kind = EAvidScriptWasmValKind::F32;
		V.As.F32 = Value;
		return V;
	}

	static FAvidScriptWasmValue MakeF64(const double Value)
	{
		FAvidScriptWasmValue V;
		V.Kind = EAvidScriptWasmValKind::F64;
		V.As.F64 = Value;
		return V;
	}
};

struct FAvidScriptWasmEngineConfig
{
	bool bEnableGc = true;
	bool bEnableExceptions = true;
	bool bEnableTailCall = true;
	bool bEnableEpochInterruption = true;
	bool bEnableComponentModel = true;
	bool bOptimizeForSpeed = false;
	bool bEnableCompilerInlining = false;
};

class FAvidScriptWasmCallContext
{
public:
	virtual ~FAvidScriptWasmCallContext() = default;
	virtual bool GetLinearMemory(TArrayView<uint8>& OutMemory) = 0;
};

using FAvidScriptWasmHostCallback = TFunction<bool(
	FAvidScriptWasmCallContext& Context,
	TConstArrayView<FAvidScriptWasmValue> Args,
	TArrayView<FAvidScriptWasmValue> Results,
	FString& OutTrapMessage)>;

struct FAvidScriptWasmHostImport
{
	FString ModuleName;
	FString FunctionName;
	TArray<EAvidScriptWasmValKind> Params;
	TArray<EAvidScriptWasmValKind> Results;
	FAvidScriptWasmHostCallback Callback;
};

class FAvidScriptWasmModule;
class FAvidScriptWasmInstance;

class AVIDSCRIPTVM_API FAvidScriptWasmEngine : public TSharedFromThis<FAvidScriptWasmEngine>
{
public:
	struct FImpl;

	~FAvidScriptWasmEngine();

	static TSharedPtr<FAvidScriptWasmEngine> Create(
		const FAvidScriptWasmEngineConfig& Config,
		FString& OutError);

	static bool ExtractCustomSection(
		TConstArrayView<uint8> WasmBytes,
		const FString& SectionName,
		TArray<uint8>& OutPayload);

	static bool ExtractCustomSectionUtf8(
		TConstArrayView<uint8> WasmBytes,
		const FString& SectionName,
		FString& OutUtf8Text);

	TSharedPtr<FAvidScriptWasmModule> CompileModule(
		TConstArrayView<uint8> WasmBytes,
		FString& OutError);

	TSharedPtr<FAvidScriptWasmModule> DeserializeModule(
		TConstArrayView<uint8> PrecompiledBytes,
		FString& OutError);

	void IncrementEpoch();

	FImpl* GetImpl() const { return Impl.Get(); }

private:
	friend class FAvidScriptAotPrecompiler;
	static TSharedPtr<FAvidScriptWasmEngine> CreateFromRawEngine(void* RawEnginePtr);
	explicit FAvidScriptWasmEngine(TUniquePtr<FImpl> InImpl);
	TUniquePtr<FImpl> Impl;
};

class AVIDSCRIPTVM_API FAvidScriptWasmModule : public TSharedFromThis<FAvidScriptWasmModule>
{
public:
	struct FImpl;

	~FAvidScriptWasmModule();

	bool Serialize(TArray<uint8>& OutBytes, FString& OutError) const;
	TSharedPtr<FAvidScriptWasmEngine> GetEngine() const { return Engine; }
	FImpl* GetImpl() const { return Impl.Get(); }

private:
	friend class FAvidScriptWasmEngine;
	FAvidScriptWasmModule(TSharedPtr<FAvidScriptWasmEngine> InEngine, TUniquePtr<FImpl> InImpl);

	TSharedPtr<FAvidScriptWasmEngine> Engine;
	TUniquePtr<FImpl> Impl;
};

class AVIDSCRIPTVM_API FAvidScriptWasmInstance
{
public:
	struct FImpl;

	~FAvidScriptWasmInstance();

	static TUniquePtr<FAvidScriptWasmInstance> Instantiate(
		const TSharedRef<FAvidScriptWasmModule>& Module,
		TConstArrayView<FAvidScriptWasmHostImport> HostImports,
		uint64 InitialEpochDeadline,
		FString& OutError);

	bool HasExport(const FString& ExportName) const;

	bool CallExport(
		const FString& ExportName,
		TConstArrayView<FAvidScriptWasmValue> Args,
		TArray<FAvidScriptWasmValue>& OutResults,
		FString& OutError);

	bool CallExportI32(
		const FString& ExportName,
		TConstArrayView<FAvidScriptWasmValue> Args,
		int32& OutResult,
		FString& OutError);

	/** Zero-allocation fast unchecked call path for cached scalar exports (eliminates boxing and export lookup per call). */
	bool CallExportFast(
		const FString& ExportName,
		TConstArrayView<FAvidScriptWasmValue> Args,
		FAvidScriptWasmValue* OptionalOutResult,
		FString& OutError);

	void SetEpochDeadline(uint64 RelativeTicks);
	bool CollectGarbage(FString& OutError);
	bool GetLinearMemory(TArrayView<uint8>& OutMemory);

private:
	explicit FAvidScriptWasmInstance(TUniquePtr<FImpl> InImpl);
	TUniquePtr<FImpl> Impl;
};
