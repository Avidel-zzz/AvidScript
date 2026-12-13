#pragma once

#include "AvidScriptWasmEngine.h"

enum class EAvidScriptAotTarget : uint8
{
	/** Universal x86-64 Windows target (SSE2 baseline, zero AVX2 requirement — solves 1.x AVX2 CPU lock-in). */
	Win64Baseline,
	/** High-performance desktop x86-64-v3 Windows target (SSE4.2 + AVX2 + BMI1/2 + FMA). */
	Win64X86_64_v3,
	/** Android ARM64 cross-compiled static AOT target (aarch64-linux-android). */
	AndroidArm64,
	/** iOS ARM64 zero-JIT App-Store-compliant static AOT target (aarch64-apple-ios). */
	IosArm64
};

struct FAvidScriptAotArtifact
{
	EAvidScriptAotTarget Target = EAvidScriptAotTarget::Win64Baseline;
	FString TargetTriple;
	FString CpuProfile;
	TArray<uint8> PrecompiledBytes;
	FString ArtifactSha256;
	double PrecompileMs = 0.0;
};

/**
 * Cross-architecture static AOT precompiler backed by Wasmtime v45 (WASMTIME_FEATURE_ALL_ARCH).
 * Precompiles WasmGC + Wasm Exceptions + Tail-Call modules into Shipping `.cwasm` native code artifacts
 * for Win64 (Universal Baseline & x86-64-v3), Android ARM64, and iOS ARM64 with zero JIT at runtime.
 */
class AVIDSCRIPTVM_API FAvidScriptAotPrecompiler
{
public:
	static FString GetTargetTriple(EAvidScriptAotTarget Target);
	static FString GetCpuProfile(EAvidScriptAotTarget Target);

	/** Cross-compiles WasmBytes into a serialized Wasmtime `.cwasm` AOT artifact for Target. */
	static bool Precompile(
		TConstArrayView<uint8> WasmBytes,
		EAvidScriptAotTarget Target,
		FAvidScriptAotArtifact& OutArtifact,
		FString& OutError);

	/** Creates a matching zero-JIT deserialization engine configured for the specified host AOT target profile. */
	static TSharedPtr<FAvidScriptWasmEngine> CreateDeserializeEngine(
		EAvidScriptAotTarget HostTarget,
		FString& OutError);
};
