#include "AvidScriptAotPrecompiler.h"
#include "AvidScriptWasmEngineInternal.h"

#include "AvidScriptHash.h"
#include "HAL/PlatformTime.h"

namespace AvidScriptAotPrivate
{
#if AVIDSCRIPT_WITH_WASMTIME
	static bool ConfigureAotConfig(wasm_config_t* Cfg, EAvidScriptAotTarget Target, FString& OutError)
	{
		const FString Triple = FAvidScriptAotPrecompiler::GetTargetTriple(Target);
		const FTCHARToUTF8 TripleUtf8(*Triple);
		if (wasmtime_error_t* TargetErr = wasmtime_config_target_set(Cfg, TripleUtf8.Get()))
		{
			OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(TargetErr);
			return false;
		}

		wasmtime_config_strategy_set(Cfg, WASMTIME_STRATEGY_CRANELIFT);
		wasmtime_config_cranelift_opt_level_set(Cfg, WASMTIME_OPT_LEVEL_SPEED);
#if defined(AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN) && AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN
		avidscript_wasmtime_config_compiler_inlining_set(Cfg, AVIDSCRIPT_WASMTIME_INLINING_ALL);
#endif
		wasmtime_config_wasm_function_references_set(Cfg, true);
		wasmtime_config_wasm_gc_set(Cfg, true);
		wasmtime_config_wasm_exceptions_set(Cfg, true);
		wasmtime_config_wasm_tail_call_set(Cfg, true);
		wasmtime_config_epoch_interruption_set(Cfg, true);

		if (Target == EAvidScriptAotTarget::Win64X86_64_v3)
		{
			wasmtime_config_cranelift_flag_enable(Cfg, "has_sse42");
			wasmtime_config_cranelift_flag_enable(Cfg, "has_popcnt");
			wasmtime_config_cranelift_flag_enable(Cfg, "has_avx");
			wasmtime_config_cranelift_flag_enable(Cfg, "has_avx2");
			wasmtime_config_cranelift_flag_enable(Cfg, "has_bmi1");
			wasmtime_config_cranelift_flag_enable(Cfg, "has_bmi2");
			wasmtime_config_cranelift_flag_enable(Cfg, "has_fma");
		}
		// Win64Baseline intentionally leaves x86_64 at universal baseline (no AVX2 required).
		// AndroidArm64 & IosArm64 use standard AArch64 NEON baseline automatically from triple.
		return true;
	}
#endif
}

FString FAvidScriptAotPrecompiler::GetTargetTriple(const EAvidScriptAotTarget Target)
{
	switch (Target)
	{
	case EAvidScriptAotTarget::Win64Baseline:  return TEXT("x86_64-pc-windows-msvc");
	case EAvidScriptAotTarget::Win64X86_64_v3: return TEXT("x86_64-pc-windows-msvc");
	case EAvidScriptAotTarget::AndroidArm64:   return TEXT("aarch64-linux-android");
	case EAvidScriptAotTarget::IosArm64:       return TEXT("aarch64-apple-ios");
	default:                                   return TEXT("x86_64-pc-windows-msvc");
	}
}

FString FAvidScriptAotPrecompiler::GetCpuProfile(const EAvidScriptAotTarget Target)
{
	switch (Target)
	{
	case EAvidScriptAotTarget::Win64Baseline:  return TEXT("x86-64-baseline");
	case EAvidScriptAotTarget::Win64X86_64_v3: return TEXT("x86-64-v3");
	case EAvidScriptAotTarget::AndroidArm64:   return TEXT("aarch64-android");
	case EAvidScriptAotTarget::IosArm64:       return TEXT("aarch64-ios");
	default:                                   return TEXT("x86-64-baseline");
	}
}

bool FAvidScriptAotPrecompiler::Precompile(
	TConstArrayView<uint8> WasmBytes,
	const EAvidScriptAotTarget Target,
	FAvidScriptAotArtifact& OutArtifact,
	FString& OutError)
{
	OutArtifact = FAvidScriptAotArtifact();
	OutArtifact.Target = Target;
	OutArtifact.TargetTriple = GetTargetTriple(Target);
	OutArtifact.CpuProfile = GetCpuProfile(Target);
	OutError.Reset();

#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return false;
#else
	if (!AvidScriptWasmInternal::EnsureWasmtimeRuntimeLoaded(OutError))
	{
		return false;
	}

	const double T0 = FPlatformTime::Seconds();
	wasm_config_t* Cfg = wasm_config_new();
	if (Cfg == nullptr)
	{
		OutError = TEXT("wasm_config_new failed.");
		return false;
	}

	if (!AvidScriptAotPrivate::ConfigureAotConfig(Cfg, Target, OutError))
	{
		wasm_config_delete(Cfg);
		return false;
	}

	wasm_engine_t* Engine = wasm_engine_new_with_config(Cfg);
	if (Engine == nullptr)
	{
		OutError = FString::Printf(TEXT("wasm_engine_new_with_config failed for AOT target '%s'."), *OutArtifact.TargetTriple);
		return false;
	}

#if defined(AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN) && AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN
	wasm_byte_vec_t Precompiled{};
	wasmtime_error_t* PrecompileErr = avidscript_wasmtime_engine_precompile_module(
		Engine,
		WasmBytes.GetData(),
		static_cast<size_t>(WasmBytes.Num()),
		&Precompiled);
	wasm_engine_delete(Engine);

	if (PrecompileErr != nullptr)
	{
		OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(PrecompileErr);
		return false;
	}

	OutArtifact.PrecompiledBytes.SetNumUninitialized(static_cast<int32>(Precompiled.size));
	if (Precompiled.size > 0)
	{
		FMemory::Memcpy(OutArtifact.PrecompiledBytes.GetData(), Precompiled.data, Precompiled.size);
	}
	wasm_byte_vec_delete(&Precompiled);
#else
	wasm_engine_delete(Engine);
	OutError = TEXT("Cross-arch AOT precompilation requires the AvidScript Wasmtime performance toolchain.");
	return false;
#endif

	OutArtifact.ArtifactSha256 = FAvidScriptHash::Sha256Hex(OutArtifact.PrecompiledBytes);
	OutArtifact.PrecompileMs = (FPlatformTime::Seconds() - T0) * 1000.0;
	return true;
#endif
}

TSharedPtr<FAvidScriptWasmEngine> FAvidScriptAotPrecompiler::CreateDeserializeEngine(
	const EAvidScriptAotTarget HostTarget,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	if (!AvidScriptWasmInternal::EnsureWasmtimeRuntimeLoaded(OutError))
	{
		return nullptr;
	}
	wasm_config_t* Cfg = wasm_config_new();
	if (Cfg == nullptr)
	{
		OutError = TEXT("wasm_config_new failed.");
		return nullptr;
	}
	if (!AvidScriptAotPrivate::ConfigureAotConfig(Cfg, HostTarget, OutError))
	{
		wasm_config_delete(Cfg);
		return nullptr;
	}
	wasm_engine_t* RawEngine = wasm_engine_new_with_config(Cfg);
	if (RawEngine == nullptr)
	{
		OutError = TEXT("wasm_engine_new_with_config failed for AOT deserialize engine.");
		return nullptr;
	}
	return FAvidScriptWasmEngine::CreateFromRawEngine(RawEngine);
#endif
}
