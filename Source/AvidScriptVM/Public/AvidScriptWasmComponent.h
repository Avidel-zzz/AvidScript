#pragma once

#include "AvidScriptWasmEngine.h"

enum class EAvidScriptWitValKind : uint8
{
	Bool,
	S32,
	U32,
	S64,
	U64,
	F32,
	F64,
	String
};

struct FAvidScriptWitValue
{
	EAvidScriptWitValKind Kind = EAvidScriptWitValKind::S32;
	bool BoolVal = false;
	int32 S32Val = 0;
	uint32 U32Val = 0;
	int64 S64Val = 0;
	uint64 U64Val = 0;
	float F32Val = 0.0f;
	double F64Val = 0.0;
	FString StringVal;

	static FAvidScriptWitValue MakeBool(bool V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::Bool; R.BoolVal = V; return R; }
	static FAvidScriptWitValue MakeS32(int32 V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::S32; R.S32Val = V; return R; }
	static FAvidScriptWitValue MakeU32(uint32 V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::U32; R.U32Val = V; return R; }
	static FAvidScriptWitValue MakeS64(int64 V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::S64; R.S64Val = V; return R; }
	static FAvidScriptWitValue MakeU64(uint64 V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::U64; R.U64Val = V; return R; }
	static FAvidScriptWitValue MakeF32(float V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::F32; R.F32Val = V; return R; }
	static FAvidScriptWitValue MakeF64(double V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::F64; R.F64Val = V; return R; }
	static FAvidScriptWitValue MakeString(const FString& V) { FAvidScriptWitValue R; R.Kind = EAvidScriptWitValKind::String; R.StringVal = V; return R; }
};

/**
 * Compiled native WebAssembly Component Model (WIT) artifact backed by Wasmtime v45.
 * Enables polyglot Rust/C++/WASM compute components to interoperate safely with C# WasmGC scripts.
 */
class AVIDSCRIPTVM_API FAvidScriptWasmComponent : public TSharedFromThis<FAvidScriptWasmComponent>
{
public:
	struct FImpl;

	~FAvidScriptWasmComponent();

	static TSharedPtr<FAvidScriptWasmComponent> Compile(
		const TSharedRef<FAvidScriptWasmEngine>& Engine,
		TConstArrayView<uint8> ComponentBytes,
		FString& OutError);

	static TSharedPtr<FAvidScriptWasmComponent> Deserialize(
		const TSharedRef<FAvidScriptWasmEngine>& Engine,
		TConstArrayView<uint8> PrecompiledBytes,
		FString& OutError);

	bool Serialize(TArray<uint8>& OutBytes, FString& OutError) const;
	TSharedPtr<FAvidScriptWasmEngine> GetEngine() const { return Engine; }
	FImpl* GetImpl() const { return Impl.Get(); }

private:
	FAvidScriptWasmComponent(TSharedPtr<FAvidScriptWasmEngine> InEngine, TUniquePtr<FImpl> InImpl);

	TSharedPtr<FAvidScriptWasmEngine> Engine;
	TUniquePtr<FImpl> Impl;
};

/**
 * Live isolated WebAssembly Component Model instance supporting typed WIT interface calls.
 */
class AVIDSCRIPTVM_API FAvidScriptWasmComponentInstance
{
public:
	struct FImpl;

	~FAvidScriptWasmComponentInstance();

	static TUniquePtr<FAvidScriptWasmComponentInstance> Instantiate(
		const TSharedRef<FAvidScriptWasmComponent>& Component,
		uint64 InitialEpochDeadline,
		FString& OutError);

	bool CallFunction(
		const FString& InterfaceName,
		const FString& FunctionName,
		TConstArrayView<FAvidScriptWitValue> Args,
		TArray<FAvidScriptWitValue>& OutResults,
		FString& OutError);

	void SetEpochDeadline(uint64 RelativeTicks);

private:
	explicit FAvidScriptWasmComponentInstance(TUniquePtr<FImpl> InImpl);
	TUniquePtr<FImpl> Impl;
};
