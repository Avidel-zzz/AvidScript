#include "AvidScriptWasmEngine.h"
#include "AvidScriptWasmEngineInternal.h"

#include "AvidScriptHash.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"

#ifndef AVIDSCRIPT_WASMTIME_DLL_SHA256
#define AVIDSCRIPT_WASMTIME_DLL_SHA256 "unavailable"
#endif

#if PLATFORM_ANDROID && AVIDSCRIPT_WITH_WASMTIME
// UE Android bundles nongnu libunwind which shadows NDK LLVM libunwind and omits
// __register_frame/__deregister_frame. Wasmtime only uses these for optional native
// DWARF backtrace registration (Wasm traps and Wasm 3.0 exceptions use Wasmtime's
// internal tables), matching Wasmtime's own fallback in unix/unwind.rs.
extern "C"
{
	__attribute__((weak)) void __register_frame(const void*) {}
	__attribute__((weak)) void __deregister_frame(const void*) {}
}
#endif

namespace AvidScriptWasmEnginePrivate
{
bool ReadLeb128U32(TConstArrayView<uint8> Bytes, int32& InOutOffset, uint32& OutValue)
{
	uint32 Result = 0;
	uint32 Shift = 0;
	while (InOutOffset < Bytes.Num() && Shift < 35)
	{
		const uint8 Byte = Bytes[InOutOffset++];
		Result |= static_cast<uint32>(Byte & 0x7fu) << Shift;
		if ((Byte & 0x80u) == 0)
		{
			OutValue = Result;
			return true;
		}
		Shift += 7;
	}
	return false;
}

#if AVIDSCRIPT_WITH_WASMTIME
#if PLATFORM_WINDOWS
FCriticalSection GWasmtimeDllLock;
void* GWasmtimeDllHandle = nullptr;
#endif

bool EnsureWasmtimeRuntimeLoaded(FString& OutError)
{
#if PLATFORM_WINDOWS
	FScopeLock Lock(&GWasmtimeDllLock);
	if (GWasmtimeDllHandle != nullptr)
	{
		return true;
	}

	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AvidScript"));
	if (!Plugin.IsValid())
	{
		OutError = TEXT("AvidScript plugin descriptor could not be resolved.");
		return false;
	}

	const FString ExpectedSha = FString(UTF8_TO_TCHAR(AVIDSCRIPT_WASMTIME_DLL_SHA256)).ToLower();
	const FString Candidates[] = {
		FPaths::Combine(Plugin->GetBaseDir(), TEXT("Binaries/Win64/wasmtime.dll")),
		FPaths::Combine(Plugin->GetBaseDir(), TEXT("Source/ThirdParty/Wasmtime/installed/Win64/v45.0.0-avidscript.3/lib/wasmtime.dll")),
		FPaths::Combine(Plugin->GetBaseDir(), TEXT("Source/ThirdParty/Wasmtime/installed/Win64/v45.0.0/lib/wasmtime.dll"))
	};

	for (const FString& Candidate : Candidates)
	{
		if (!FPaths::FileExists(Candidate))
		{
			continue;
		}

		TArray<uint8> DllBytes;
		if (!FFileHelper::LoadFileToArray(DllBytes, *Candidate))
		{
			continue;
		}
		const FString ObservedSha = FAvidScriptHash::Sha256Hex(DllBytes);
		if (ExpectedSha != TEXT("unavailable") && !ObservedSha.Equals(ExpectedSha, ESearchCase::CaseSensitive))
		{
			continue;
		}

		GWasmtimeDllHandle = FPlatformProcess::GetDllHandle(*Candidate);
		if (GWasmtimeDllHandle != nullptr)
		{
			return true;
		}
	}

	OutError = FString::Printf(
		TEXT("Unable to load verified Wasmtime v45 DLL (expected sha256=%s)."),
		*ExpectedSha);
	return false;
#else
	return true;
#endif
}

FString ConsumeWasmtimeError(wasmtime_error_t* Error)
{
	if (Error == nullptr)
	{
		return FString();
	}
	wasm_name_t Message;
	wasmtime_error_message(Error, &Message);
	const FUTF8ToTCHAR Converter(Message.data, static_cast<int32>(Message.size));
	FString Result(Converter.Length(), Converter.Get());
	wasm_byte_vec_delete(&Message);
	wasmtime_error_delete(Error);
	return Result;
}

FString ConsumeWasmTrap(wasm_trap_t* Trap)
{
	if (Trap == nullptr)
	{
		return FString();
	}
	wasm_message_t Message;
	wasm_trap_message(Trap, &Message);
	const FUTF8ToTCHAR Converter(Message.data, static_cast<int32>(Message.size));
	FString Result(Converter.Length(), Converter.Get());
	wasm_byte_vec_delete(&Message);
	wasm_trap_delete(Trap);
	return Result;
}

wasm_valtype_t* MakeWasmValType(const EAvidScriptWasmValKind Kind)
{
	switch (Kind)
	{
	case EAvidScriptWasmValKind::I32: return wasm_valtype_new_i32();
	case EAvidScriptWasmValKind::I64: return wasm_valtype_new_i64();
	case EAvidScriptWasmValKind::F32: return wasm_valtype_new_f32();
	case EAvidScriptWasmValKind::F64: return wasm_valtype_new_f64();
	default: return wasm_valtype_new_i32();
	}
}

wasmtime_val_t ToWasmtimeVal(const FAvidScriptWasmValue& Value)
{
	wasmtime_val_t Out{};
	switch (Value.Kind)
	{
	case EAvidScriptWasmValKind::I32:
		Out.kind = WASMTIME_I32;
		Out.of.i32 = Value.As.I32;
		break;
	case EAvidScriptWasmValKind::I64:
		Out.kind = WASMTIME_I64;
		Out.of.i64 = Value.As.I64;
		break;
	case EAvidScriptWasmValKind::F32:
		Out.kind = WASMTIME_F32;
		Out.of.f32 = Value.As.F32;
		break;
	case EAvidScriptWasmValKind::F64:
		Out.kind = WASMTIME_F64;
		Out.of.f64 = Value.As.F64;
		break;
	}
	return Out;
}

bool FromWasmtimeVal(const wasmtime_val_t& In, FAvidScriptWasmValue& Out)
{
	switch (In.kind)
	{
	case WASMTIME_I32:
		Out = FAvidScriptWasmValue::MakeI32(In.of.i32);
		return true;
	case WASMTIME_I64:
		Out = FAvidScriptWasmValue::MakeI64(In.of.i64);
		return true;
	case WASMTIME_F32:
		Out = FAvidScriptWasmValue::MakeF32(In.of.f32);
		return true;
	case WASMTIME_F64:
		Out = FAvidScriptWasmValue::MakeF64(In.of.f64);
		return true;
	default:
		return false;
	}
}

class FCallerWasmContext final : public FAvidScriptWasmCallContext
{
public:
	explicit FCallerWasmContext(wasmtime_caller_t* InCaller)
		: Caller(InCaller)
	{
	}

	virtual bool GetLinearMemory(TArrayView<uint8>& OutMemory) override
	{
		if (Caller == nullptr)
		{
			return false;
		}
		wasmtime_extern_t Extern{};
		if (!wasmtime_caller_export_get(Caller, "memory", 6, &Extern))
		{
			return false;
		}
		if (Extern.kind != WASMTIME_EXTERN_MEMORY)
		{
			wasmtime_extern_delete(&Extern);
			return false;
		}
		wasmtime_context_t* Ctx = wasmtime_caller_context(Caller);
		uint8* Data = wasmtime_memory_data(Ctx, &Extern.of.memory);
		const size_t Size = wasmtime_memory_data_size(Ctx, &Extern.of.memory);
		OutMemory = TArrayView<uint8>(Data, static_cast<int32>(Size));
		return true;
	}

private:
	wasmtime_caller_t* Caller = nullptr;
};

struct FHostImportTrampolineData
{
	TArray<EAvidScriptWasmValKind> ParamKinds;
	TArray<EAvidScriptWasmValKind> ResultKinds;
	FAvidScriptWasmHostCallback Callback;
};

wasm_trap_t* HostImportUncheckedTrampoline(
	void* Env,
	wasmtime_caller_t* Caller,
	wasmtime_val_raw_t* ArgsAndResults,
	size_t NumArgsAndResults)
{
	FHostImportTrampolineData* Data = static_cast<FHostImportTrampolineData*>(Env);
	if (Data == nullptr || !Data->Callback)
	{
		return wasmtime_trap_new("Unbound AvidScript host import", 30);
	}

	const int32 NumParams = Data->ParamKinds.Num();
	const int32 NumResults = Data->ResultKinds.Num();
	TArray<FAvidScriptWasmValue, TInlineAllocator<8>> AvidArgs;
	AvidArgs.SetNumUninitialized(NumParams);
	for (int32 Index = 0; Index < NumParams; ++Index)
	{
		switch (Data->ParamKinds[Index])
		{
		case EAvidScriptWasmValKind::I32: AvidArgs[Index] = FAvidScriptWasmValue::MakeI32(ArgsAndResults[Index].i32); break;
		case EAvidScriptWasmValKind::I64: AvidArgs[Index] = FAvidScriptWasmValue::MakeI64(ArgsAndResults[Index].i64); break;
		case EAvidScriptWasmValKind::F32: AvidArgs[Index] = FAvidScriptWasmValue::MakeF32(ArgsAndResults[Index].f32); break;
		case EAvidScriptWasmValKind::F64: AvidArgs[Index] = FAvidScriptWasmValue::MakeF64(ArgsAndResults[Index].f64); break;
		}
	}

	TArray<FAvidScriptWasmValue, TInlineAllocator<4>> AvidResults;
	AvidResults.SetNum(NumResults);
	for (int32 Index = 0; Index < NumResults; ++Index)
	{
		AvidResults[Index].Kind = Data->ResultKinds[Index];
	}

	FCallerWasmContext CallContext(Caller);
	FString TrapMessage;
	if (!Data->Callback(CallContext, AvidArgs, AvidResults, TrapMessage))
	{
		const FTCHARToUTF8 Utf8(TrapMessage.IsEmpty() ? TEXT("Host import failed") : *TrapMessage);
		return wasmtime_trap_new(Utf8.Get(), static_cast<size_t>(Utf8.Length()));
	}

	for (int32 Index = 0; Index < NumResults; ++Index)
	{
		switch (Data->ResultKinds[Index])
		{
		case EAvidScriptWasmValKind::I32: ArgsAndResults[Index].i32 = AvidResults[Index].As.I32; break;
		case EAvidScriptWasmValKind::I64: ArgsAndResults[Index].i64 = AvidResults[Index].As.I64; break;
		case EAvidScriptWasmValKind::F32: ArgsAndResults[Index].f32 = AvidResults[Index].As.F32; break;
		case EAvidScriptWasmValKind::F64: ArgsAndResults[Index].f64 = AvidResults[Index].As.F64; break;
		}
	}
	return nullptr;
}

void FinalizeHostImportTrampolineData(void* Env)
{
	delete static_cast<FHostImportTrampolineData*>(Env);
}

struct FRawHostImportTrampolineData
{
	FAvidScriptWasmRawCallback Fn = nullptr;
	void* UserData = nullptr;
};

wasm_trap_t* RawHostImportTrampoline(
	void* Env,
	wasmtime_caller_t*,
	wasmtime_val_raw_t* ArgsAndResults,
	size_t NumArgsAndResults)
{
	const FRawHostImportTrampolineData* Data = static_cast<const FRawHostImportTrampolineData*>(Env);
	const char* Err = Data->Fn(Data->UserData, reinterpret_cast<FAvidScriptWasmRawVal*>(ArgsAndResults), static_cast<int32>(NumArgsAndResults));
	if (UNLIKELY(Err != nullptr))
	{
		return wasmtime_trap_new(Err, FCStringAnsi::Strlen(Err));
	}
	return nullptr;
}

void FinalizeRawHostImportTrampolineData(void* Env)
{
	delete static_cast<FRawHostImportTrampolineData*>(Env);
}
#endif
} // namespace AvidScriptWasmEnginePrivate

namespace AvidScriptWasmInternal
{
#if AVIDSCRIPT_WITH_WASMTIME
bool EnsureWasmtimeRuntimeLoaded(FString& OutError)
{
	return AvidScriptWasmEnginePrivate::EnsureWasmtimeRuntimeLoaded(OutError);
}

FString ConsumeWasmtimeError(wasmtime_error_t* Error)
{
	return AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
}

FString ConsumeWasmTrap(wasm_trap_t* Trap)
{
	return AvidScriptWasmEnginePrivate::ConsumeWasmTrap(Trap);
}
#endif
}

struct FAvidScriptWasmModule::FImpl
{
#if AVIDSCRIPT_WITH_WASMTIME
	wasmtime_module_t* Module = nullptr;
	~FImpl()
	{
		if (Module != nullptr)
		{
			wasmtime_module_delete(Module);
			Module = nullptr;
		}
	}
#endif
};

struct FAvidScriptWasmInstance::FImpl
{
	TSharedPtr<FAvidScriptWasmModule> Module;
#if AVIDSCRIPT_WITH_WASMTIME
	struct FCachedExportFunc
	{
		wasmtime_func_t Func{};
		int32 ParamCount = 0;
		int32 ResultCount = 0;
		EAvidScriptWasmValKind FirstResultKind = EAvidScriptWasmValKind::I32;
	};

	wasmtime_store_t* Store = nullptr;
	wasmtime_instance_t Instance{};
	TMap<FString, FCachedExportFunc> ExportCache;
	bool bCheckedMemory = false;
	bool bHasMemory = false;
	wasmtime_memory_t CachedMemory{};

	~FImpl()
	{
		if (Store != nullptr)
		{
			wasmtime_store_delete(Store);
			Store = nullptr;
		}
	}
#endif
};

FAvidScriptWasmEngine::FAvidScriptWasmEngine(TUniquePtr<FImpl> InImpl)
	: Impl(MoveTemp(InImpl))
{
}

FAvidScriptWasmEngine::~FAvidScriptWasmEngine() = default;

TSharedPtr<FAvidScriptWasmEngine> FAvidScriptWasmEngine::Create(
	const FAvidScriptWasmEngineConfig& Config,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	if (!AvidScriptWasmEnginePrivate::EnsureWasmtimeRuntimeLoaded(OutError))
	{
		return nullptr;
	}

	wasm_config_t* WasmConfig = wasm_config_new();
	if (WasmConfig == nullptr)
	{
		OutError = TEXT("wasm_config_new failed.");
		return nullptr;
	}

	wasmtime_config_strategy_set(WasmConfig, WASMTIME_STRATEGY_CRANELIFT);
	wasmtime_config_cranelift_opt_level_set(
		WasmConfig,
		Config.bOptimizeForSpeed ? WASMTIME_OPT_LEVEL_SPEED : WASMTIME_OPT_LEVEL_NONE);
#if defined(AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN) && AVIDSCRIPT_WITH_WASMTIME_PERFORMANCE_TOOLCHAIN
	if (Config.bEnableCompilerInlining)
	{
		avidscript_wasmtime_config_compiler_inlining_set(WasmConfig, AVIDSCRIPT_WASMTIME_INLINING_ALL);
	}
#endif
	wasmtime_config_wasm_function_references_set(WasmConfig, Config.bEnableGc);
	wasmtime_config_wasm_gc_set(WasmConfig, Config.bEnableGc);
	wasmtime_config_wasm_exceptions_set(WasmConfig, Config.bEnableExceptions);
	wasmtime_config_wasm_tail_call_set(WasmConfig, Config.bEnableTailCall);
	wasmtime_config_epoch_interruption_set(WasmConfig, Config.bEnableEpochInterruption);
#ifdef WASMTIME_FEATURE_COMPONENT_MODEL
	wasmtime_config_wasm_component_model_set(WasmConfig, Config.bEnableComponentModel);
#endif

	wasm_engine_t* RawEngine = wasm_engine_new_with_config(WasmConfig);
	if (RawEngine == nullptr)
	{
		OutError = TEXT("wasm_engine_new_with_config failed.");
		return nullptr;
	}

	TUniquePtr<FImpl> EngineImpl = MakeUnique<FImpl>();
	EngineImpl->Engine = RawEngine;
	return TSharedPtr<FAvidScriptWasmEngine>(new FAvidScriptWasmEngine(MoveTemp(EngineImpl)));
#endif
}

TSharedPtr<FAvidScriptWasmEngine> FAvidScriptWasmEngine::CreateFromRawEngine(void* RawEnginePtr)
{
#if !AVIDSCRIPT_WITH_WASMTIME
	return nullptr;
#else
	if (RawEnginePtr == nullptr)
	{
		return nullptr;
	}
	TUniquePtr<FImpl> EngineImpl = MakeUnique<FImpl>();
	EngineImpl->Engine = static_cast<wasm_engine_t*>(RawEnginePtr);
	return TSharedPtr<FAvidScriptWasmEngine>(new FAvidScriptWasmEngine(MoveTemp(EngineImpl)));
#endif
}

bool FAvidScriptWasmEngine::ExtractCustomSection(
	TConstArrayView<uint8> WasmBytes,
	const FString& SectionName,
	TArray<uint8>& OutPayload)
{
	OutPayload.Reset();
	if (WasmBytes.Num() < 8
		|| WasmBytes[0] != 0x00 || WasmBytes[1] != 0x61 || WasmBytes[2] != 0x73 || WasmBytes[3] != 0x6d)
	{
		return false;
	}

	const FTCHARToUTF8 TargetNameUtf8(*SectionName);
	int32 Offset = 8;
	while (Offset < WasmBytes.Num())
	{
		const uint8 SectionId = WasmBytes[Offset++];
		uint32 SectionSize = 0;
		if (!AvidScriptWasmEnginePrivate::ReadLeb128U32(WasmBytes, Offset, SectionSize))
		{
			return false;
		}
		if (static_cast<int64>(Offset) + static_cast<int64>(SectionSize) > WasmBytes.Num())
		{
			return false;
		}
		const int32 SectionEnd = Offset + static_cast<int32>(SectionSize);
		if (SectionId == 0)
		{
			int32 Cursor = Offset;
			uint32 NameLen = 0;
			if (!AvidScriptWasmEnginePrivate::ReadLeb128U32(WasmBytes, Cursor, NameLen)
				|| static_cast<int64>(Cursor) + static_cast<int64>(NameLen) > SectionEnd)
			{
				return false;
			}
			const int32 PayloadStart = Cursor + static_cast<int32>(NameLen);
			if (static_cast<int32>(NameLen) == TargetNameUtf8.Length()
				&& FMemory::Memcmp(WasmBytes.GetData() + Cursor, TargetNameUtf8.Get(), NameLen) == 0)
			{
				const int32 PayloadLen = SectionEnd - PayloadStart;
				OutPayload.SetNumUninitialized(PayloadLen);
				if (PayloadLen > 0)
				{
					FMemory::Memcpy(OutPayload.GetData(), WasmBytes.GetData() + PayloadStart, PayloadLen);
				}
				return true;
			}
		}
		Offset = SectionEnd;
	}
	return false;
}

bool FAvidScriptWasmEngine::ExtractCustomSectionUtf8(
	TConstArrayView<uint8> WasmBytes,
	const FString& SectionName,
	FString& OutUtf8Text)
{
	OutUtf8Text.Reset();
	TArray<uint8> Payload;
	if (!ExtractCustomSection(WasmBytes, SectionName, Payload))
	{
		return false;
	}
	const FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(Payload.GetData()), Payload.Num());
	OutUtf8Text = FString(Converter.Length(), Converter.Get());
	return true;
}

TSharedPtr<FAvidScriptWasmModule> FAvidScriptWasmEngine::CompileModule(
	TConstArrayView<uint8> WasmBytes,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	wasmtime_module_t* RawModule = nullptr;
	wasmtime_error_t* Error = wasmtime_module_new(
		Impl->Engine,
		WasmBytes.GetData(),
		static_cast<size_t>(WasmBytes.Num()),
		&RawModule);
	if (Error != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
		return nullptr;
	}

	TUniquePtr<FAvidScriptWasmModule::FImpl> ModuleImpl = MakeUnique<FAvidScriptWasmModule::FImpl>();
	ModuleImpl->Module = RawModule;
	return TSharedPtr<FAvidScriptWasmModule>(new FAvidScriptWasmModule(AsShared(), MoveTemp(ModuleImpl)));
#endif
}

TSharedPtr<FAvidScriptWasmModule> FAvidScriptWasmEngine::DeserializeModule(
	TConstArrayView<uint8> PrecompiledBytes,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	wasmtime_module_t* RawModule = nullptr;
	wasmtime_error_t* Error = wasmtime_module_deserialize(
		Impl->Engine,
		PrecompiledBytes.GetData(),
		static_cast<size_t>(PrecompiledBytes.Num()),
		&RawModule);
	if (Error != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
		return nullptr;
	}

	TUniquePtr<FAvidScriptWasmModule::FImpl> ModuleImpl = MakeUnique<FAvidScriptWasmModule::FImpl>();
	ModuleImpl->Module = RawModule;
	return TSharedPtr<FAvidScriptWasmModule>(new FAvidScriptWasmModule(AsShared(), MoveTemp(ModuleImpl)));
#endif
}

void FAvidScriptWasmEngine::IncrementEpoch()
{
#if AVIDSCRIPT_WITH_WASMTIME
	if (Impl.IsValid() && Impl->Engine != nullptr)
	{
		wasmtime_engine_increment_epoch(Impl->Engine);
	}
#endif
}

FAvidScriptWasmModule::FAvidScriptWasmModule(
	TSharedPtr<FAvidScriptWasmEngine> InEngine,
	TUniquePtr<FImpl> InImpl)
	: Engine(MoveTemp(InEngine))
	, Impl(MoveTemp(InImpl))
{
}

FAvidScriptWasmModule::~FAvidScriptWasmModule() = default;

bool FAvidScriptWasmModule::Serialize(TArray<uint8>& OutBytes, FString& OutError) const
{
	OutBytes.Reset();
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return false;
#else
	wasm_byte_vec_t Bytes{};
	wasmtime_error_t* Error = wasmtime_module_serialize(Impl->Module, &Bytes);
	if (Error != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
		return false;
	}
	OutBytes.SetNumUninitialized(static_cast<int32>(Bytes.size));
	if (Bytes.size > 0)
	{
		FMemory::Memcpy(OutBytes.GetData(), Bytes.data, Bytes.size);
	}
	wasm_byte_vec_delete(&Bytes);
	return true;
#endif
}

FAvidScriptWasmInstance::FAvidScriptWasmInstance(TUniquePtr<FImpl> InImpl)
	: Impl(MoveTemp(InImpl))
{
}

FAvidScriptWasmInstance::~FAvidScriptWasmInstance() = default;

TUniquePtr<FAvidScriptWasmInstance> FAvidScriptWasmInstance::Instantiate(
	const TSharedRef<FAvidScriptWasmModule>& Module,
	TConstArrayView<FAvidScriptWasmHostImport> HostImports,
	const uint64 InitialEpochDeadline,
	FString& OutError,
	TConstArrayView<FAvidScriptWasmRawHostImport> RawHostImports)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	wasm_engine_t* Engine = Module->GetEngine()->GetImpl()->Engine;
	wasmtime_store_t* Store = wasmtime_store_new(Engine, nullptr, nullptr);
	if (Store == nullptr)
	{
		OutError = TEXT("wasmtime_store_new failed.");
		return nullptr;
	}

	wasmtime_context_t* Context = wasmtime_store_context(Store);
	if (InitialEpochDeadline > 0)
	{
		wasmtime_context_set_epoch_deadline(Context, InitialEpochDeadline);
	}

	wasmtime_linker_t* Linker = wasmtime_linker_new(Engine);
	if (Linker == nullptr)
	{
		wasmtime_store_delete(Store);
		OutError = TEXT("wasmtime_linker_new failed.");
		return nullptr;
	}

	for (const FAvidScriptWasmHostImport& Import : HostImports)
	{
		wasm_valtype_vec_t ParamVec{};
		wasm_valtype_vec_new_uninitialized(&ParamVec, static_cast<size_t>(Import.Params.Num()));
		for (int32 Index = 0; Index < Import.Params.Num(); ++Index)
		{
			ParamVec.data[Index] = AvidScriptWasmEnginePrivate::MakeWasmValType(Import.Params[Index]);
		}

		wasm_valtype_vec_t ResultVec{};
		wasm_valtype_vec_new_uninitialized(&ResultVec, static_cast<size_t>(Import.Results.Num()));
		for (int32 Index = 0; Index < Import.Results.Num(); ++Index)
		{
			ResultVec.data[Index] = AvidScriptWasmEnginePrivate::MakeWasmValType(Import.Results[Index]);
		}

		wasm_functype_t* FuncType = wasm_functype_new(&ParamVec, &ResultVec);
		auto* TrampolineData = new AvidScriptWasmEnginePrivate::FHostImportTrampolineData();
		TrampolineData->ParamKinds = Import.Params;
		TrampolineData->ResultKinds = Import.Results;
		TrampolineData->Callback = Import.Callback;

		const FTCHARToUTF8 ModUtf8(*Import.ModuleName);
		const FTCHARToUTF8 FnUtf8(*Import.FunctionName);
		wasmtime_error_t* DefineErr = wasmtime_linker_define_func_unchecked(
			Linker,
			ModUtf8.Get(),
			static_cast<size_t>(ModUtf8.Length()),
			FnUtf8.Get(),
			static_cast<size_t>(FnUtf8.Length()),
			FuncType,
			&AvidScriptWasmEnginePrivate::HostImportUncheckedTrampoline,
			TrampolineData,
			&AvidScriptWasmEnginePrivate::FinalizeHostImportTrampolineData);
		wasm_functype_delete(FuncType);

		if (DefineErr != nullptr)
		{
			OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(DefineErr);
			wasmtime_linker_delete(Linker);
			wasmtime_store_delete(Store);
			return nullptr;
		}
	}

	// Register direct zero-overhead raw C host imports (3-instruction trampoline!)
	for (const FAvidScriptWasmRawHostImport& RawImp : RawHostImports)
	{
		wasm_valtype_vec_t ParamVec{};
		wasm_valtype_vec_new_uninitialized(&ParamVec, static_cast<size_t>(RawImp.Params.Num()));
		for (int32 Index = 0; Index < RawImp.Params.Num(); ++Index)
		{
			ParamVec.data[Index] = AvidScriptWasmEnginePrivate::MakeWasmValType(RawImp.Params[Index]);
		}

		wasm_valtype_vec_t ResultVec{};
		wasm_valtype_vec_new_uninitialized(&ResultVec, static_cast<size_t>(RawImp.Results.Num()));
		for (int32 Index = 0; Index < RawImp.Results.Num(); ++Index)
		{
			ResultVec.data[Index] = AvidScriptWasmEnginePrivate::MakeWasmValType(RawImp.Results[Index]);
		}

		wasm_functype_t* FuncType = wasm_functype_new(&ParamVec, &ResultVec);
		auto* RawData = new AvidScriptWasmEnginePrivate::FRawHostImportTrampolineData();
		RawData->Fn = RawImp.RawCallback;
		RawData->UserData = RawImp.UserData;

		const FTCHARToUTF8 ModUtf8(*RawImp.ModuleName);
		const FTCHARToUTF8 FnUtf8(*RawImp.FunctionName);
		wasmtime_error_t* DefineErr = wasmtime_linker_define_func_unchecked(
			Linker,
			ModUtf8.Get(),
			static_cast<size_t>(ModUtf8.Length()),
			FnUtf8.Get(),
			static_cast<size_t>(FnUtf8.Length()),
			FuncType,
			&AvidScriptWasmEnginePrivate::RawHostImportTrampoline,
			RawData,
			&AvidScriptWasmEnginePrivate::FinalizeRawHostImportTrampolineData);
		wasm_functype_delete(FuncType);

		if (DefineErr != nullptr)
		{
			OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(DefineErr);
			wasmtime_linker_delete(Linker);
			wasmtime_store_delete(Store);
			return nullptr;
		}
	}

	wasmtime_instance_t RawInstance{};
	wasm_trap_t* Trap = nullptr;
	wasmtime_error_t* Error = wasmtime_linker_instantiate(
		Linker,
		Context,
		Module->GetImpl()->Module,
		&RawInstance,
		&Trap);
	wasmtime_linker_delete(Linker);

	if (Error != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
		wasmtime_store_delete(Store);
		return nullptr;
	}
	if (Trap != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmTrap(Trap);
		wasmtime_store_delete(Store);
		return nullptr;
	}

	TUniquePtr<FImpl> InstanceImpl = MakeUnique<FImpl>();
	InstanceImpl->Module = Module;
	InstanceImpl->Store = Store;
	InstanceImpl->Instance = RawInstance;
	return TUniquePtr<FAvidScriptWasmInstance>(new FAvidScriptWasmInstance(MoveTemp(InstanceImpl)));
#endif
}

bool FAvidScriptWasmInstance::HasExport(const FString& ExportName) const
{
#if !AVIDSCRIPT_WITH_WASMTIME
	return false;
#else
	if (!Impl.IsValid() || Impl->Store == nullptr)
	{
		return false;
	}
	const FTCHARToUTF8 NameUtf8(*ExportName);
	wasmtime_extern_t Extern{};
	if (!wasmtime_instance_export_get(
			wasmtime_store_context(Impl->Store),
			&Impl->Instance,
			NameUtf8.Get(),
			static_cast<size_t>(NameUtf8.Length()),
			&Extern))
	{
		return false;
	}
	wasmtime_extern_delete(&Extern);
	return true;
#endif
}

bool FAvidScriptWasmInstance::CallExport(
	const FString& ExportName,
	TConstArrayView<FAvidScriptWasmValue> Args,
	TArray<FAvidScriptWasmValue>& OutResults,
	FString& OutError)
{
	OutResults.Reset();
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return false;
#else
	wasmtime_context_t* Context = wasmtime_store_context(Impl->Store);
	const FTCHARToUTF8 NameUtf8(*ExportName);
	wasmtime_extern_t Extern{};
	if (!wasmtime_instance_export_get(
			Context,
			&Impl->Instance,
			NameUtf8.Get(),
			static_cast<size_t>(NameUtf8.Length()),
			&Extern))
	{
		OutError = FString::Printf(TEXT("WASM export '%s' not found."), *ExportName);
		return false;
	}
	if (Extern.kind != WASMTIME_EXTERN_FUNC)
	{
		wasmtime_extern_delete(&Extern);
		OutError = FString::Printf(TEXT("WASM export '%s' is not a function."), *ExportName);
		return false;
	}

	wasm_functype_t* FuncType = wasmtime_func_type(Context, &Extern.of.func);
	const wasm_valtype_vec_t* ExpectedResults = wasm_functype_results(FuncType);
	const size_t NumResults = ExpectedResults != nullptr ? ExpectedResults->size : 0;
	wasm_functype_delete(FuncType);

	TArray<wasmtime_val_t, TInlineAllocator<8>> WasmArgs;
	WasmArgs.Reserve(Args.Num());
	for (const FAvidScriptWasmValue& Arg : Args)
	{
		WasmArgs.Add(AvidScriptWasmEnginePrivate::ToWasmtimeVal(Arg));
	}

	TArray<wasmtime_val_t, TInlineAllocator<4>> WasmResults;
	WasmResults.SetNumZeroed(static_cast<int32>(NumResults));

	wasm_trap_t* Trap = nullptr;
	wasmtime_error_t* Error = wasmtime_func_call(
		Context,
		&Extern.of.func,
		WasmArgs.Num() > 0 ? WasmArgs.GetData() : nullptr,
		static_cast<size_t>(WasmArgs.Num()),
		WasmResults.Num() > 0 ? WasmResults.GetData() : nullptr,
		NumResults,
		&Trap);

	if (Error != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
		return false;
	}
	if (Trap != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmTrap(Trap);
		return false;
	}

	OutResults.Reserve(WasmResults.Num());
	for (wasmtime_val_t& Res : WasmResults)
	{
		FAvidScriptWasmValue Converted;
		if (!AvidScriptWasmEnginePrivate::FromWasmtimeVal(Res, Converted))
		{
			wasmtime_val_unroot(&Res);
			OutError = FString::Printf(TEXT("Export '%s' returned an unsupported WASM value kind."), *ExportName);
			return false;
		}
		OutResults.Add(Converted);
	}
	return true;
#endif
}

bool FAvidScriptWasmInstance::CallExportI32(
	const FString& ExportName,
	TConstArrayView<FAvidScriptWasmValue> Args,
	int32& OutResult,
	FString& OutError)
{
	TArray<FAvidScriptWasmValue> Results;
	if (!CallExport(ExportName, Args, Results, OutError))
	{
		return false;
	}
	if (Results.Num() != 1 || Results[0].Kind != EAvidScriptWasmValKind::I32)
	{
		OutError = FString::Printf(TEXT("Export '%s' did not return a single i32."), *ExportName);
		return false;
	}
	OutResult = Results[0].As.I32;
	return true;
}

bool FAvidScriptWasmInstance::CallExportFast(
	const FString& ExportName,
	TConstArrayView<FAvidScriptWasmValue> Args,
	FAvidScriptWasmValue* OptionalOutResult,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return false;
#else
	wasmtime_context_t* Context = wasmtime_store_context(Impl->Store);
	FImpl::FCachedExportFunc* Cached = Impl->ExportCache.Find(ExportName);
	if (Cached == nullptr)
	{
		const FTCHARToUTF8 NameUtf8(*ExportName);
		wasmtime_extern_t Extern{};
		if (!wasmtime_instance_export_get(Context, &Impl->Instance, NameUtf8.Get(), static_cast<size_t>(NameUtf8.Length()), &Extern))
		{
			OutError = FString::Printf(TEXT("WASM export '%s' not found."), *ExportName);
			return false;
		}
		if (Extern.kind != WASMTIME_EXTERN_FUNC)
		{
			wasmtime_extern_delete(&Extern);
			OutError = FString::Printf(TEXT("WASM export '%s' is not a function."), *ExportName);
			return false;
		}

		wasm_functype_t* FuncType = wasmtime_func_type(Context, &Extern.of.func);
		const wasm_valtype_vec_t* ParamsVec = wasm_functype_params(FuncType);
		const wasm_valtype_vec_t* ResultsVec = wasm_functype_results(FuncType);

		FImpl::FCachedExportFunc Entry;
		Entry.Func = Extern.of.func;
		Entry.ParamCount = ParamsVec ? static_cast<int32>(ParamsVec->size) : 0;
		Entry.ResultCount = ResultsVec ? static_cast<int32>(ResultsVec->size) : 0;
		if (Entry.ResultCount > 0 && ResultsVec && ResultsVec->data[0] != nullptr)
		{
			switch (wasm_valtype_kind(ResultsVec->data[0]))
			{
			case WASM_I32: Entry.FirstResultKind = EAvidScriptWasmValKind::I32; break;
			case WASM_I64: Entry.FirstResultKind = EAvidScriptWasmValKind::I64; break;
			case WASM_F32: Entry.FirstResultKind = EAvidScriptWasmValKind::F32; break;
			case WASM_F64: Entry.FirstResultKind = EAvidScriptWasmValKind::F64; break;
			default: Entry.FirstResultKind = EAvidScriptWasmValKind::I32; break;
			}
		}
		wasm_functype_delete(FuncType);
		Cached = &Impl->ExportCache.Add(ExportName, Entry);
	}

	if (Args.Num() != Cached->ParamCount)
	{
		OutError = FString::Printf(TEXT("Export '%s' expected %d args, got %d."), *ExportName, Cached->ParamCount, Args.Num());
		return false;
	}

	const int32 SlotCount = FMath::Max(Cached->ParamCount, Cached->ResultCount);
	wasmtime_val_raw_t StackBuf[16];
	TArray<wasmtime_val_raw_t> HeapBuf;
	wasmtime_val_raw_t* RawPtr = StackBuf;
	if (SlotCount > 16)
	{
		HeapBuf.SetNumZeroed(SlotCount);
		RawPtr = HeapBuf.GetData();
	}
	else if (SlotCount > 0)
	{
		FMemory::Memzero(StackBuf, static_cast<size_t>(SlotCount) * sizeof(wasmtime_val_raw_t));
	}

	for (int32 i = 0; i < Args.Num(); ++i)
	{
		switch (Args[i].Kind)
		{
		case EAvidScriptWasmValKind::I32: RawPtr[i].i32 = Args[i].As.I32; break;
		case EAvidScriptWasmValKind::I64: RawPtr[i].i64 = Args[i].As.I64; break;
		case EAvidScriptWasmValKind::F32: RawPtr[i].f32 = Args[i].As.F32; break;
		case EAvidScriptWasmValKind::F64: RawPtr[i].f64 = Args[i].As.F64; break;
		}
	}

	wasm_trap_t* Trap = nullptr;
	wasmtime_error_t* Error = wasmtime_func_call_unchecked(
		Context,
		&Cached->Func,
		SlotCount > 0 ? RawPtr : nullptr,
		static_cast<size_t>(SlotCount),
		&Trap);
	if (Error != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
		return false;
	}
	if (Trap != nullptr)
	{
		OutError = AvidScriptWasmEnginePrivate::ConsumeWasmTrap(Trap);
		return false;
	}

	if (OptionalOutResult != nullptr && Cached->ResultCount > 0)
	{
		switch (Cached->FirstResultKind)
		{
		case EAvidScriptWasmValKind::I32: *OptionalOutResult = FAvidScriptWasmValue::MakeI32(RawPtr[0].i32); break;
		case EAvidScriptWasmValKind::I64: *OptionalOutResult = FAvidScriptWasmValue::MakeI64(RawPtr[0].i64); break;
		case EAvidScriptWasmValKind::F32: *OptionalOutResult = FAvidScriptWasmValue::MakeF32(RawPtr[0].f32); break;
		case EAvidScriptWasmValKind::F64: *OptionalOutResult = FAvidScriptWasmValue::MakeF64(RawPtr[0].f64); break;
		}
	}
	return true;
#endif
}

void FAvidScriptWasmInstance::SetEpochDeadline(const uint64 RelativeTicks)
{
#if AVIDSCRIPT_WITH_WASMTIME
	if (Impl.IsValid() && Impl->Store != nullptr)
	{
		wasmtime_context_set_epoch_deadline(wasmtime_store_context(Impl->Store), RelativeTicks);
	}
#endif
}

bool FAvidScriptWasmInstance::CollectGarbage(FString& OutError)
{
	OutError.Reset();
#if AVIDSCRIPT_WITH_WASMTIME
	if (Impl.IsValid() && Impl->Store != nullptr)
	{
		wasmtime_error_t* Error = wasmtime_context_gc(wasmtime_store_context(Impl->Store));
		if (Error != nullptr)
		{
			OutError = AvidScriptWasmEnginePrivate::ConsumeWasmtimeError(Error);
			return false;
		}
	}
#endif
	return true;
}

bool FAvidScriptWasmInstance::GetLinearMemory(TArrayView<uint8>& OutMemory)
{
#if !AVIDSCRIPT_WITH_WASMTIME
	return false;
#else
	if (!Impl.IsValid() || Impl->Store == nullptr)
	{
		return false;
	}
	wasmtime_context_t* Context = wasmtime_store_context(Impl->Store);
	if (!Impl->bCheckedMemory)
	{
		Impl->bCheckedMemory = true;
		wasmtime_extern_t Extern{};
		if (wasmtime_instance_export_get(Context, &Impl->Instance, "memory", 6, &Extern))
		{
			if (Extern.kind == WASMTIME_EXTERN_MEMORY)
			{
				Impl->bHasMemory = true;
				Impl->CachedMemory = Extern.of.memory;
			}
			else
			{
				wasmtime_extern_delete(&Extern);
			}
		}
	}
	if (!Impl->bHasMemory)
	{
		return false;
	}
	uint8* Data = wasmtime_memory_data(Context, &Impl->CachedMemory);
	const size_t Size = wasmtime_memory_data_size(Context, &Impl->CachedMemory);
	OutMemory = TArrayView<uint8>(Data, static_cast<int32>(Size));
	return true;
#endif
}
