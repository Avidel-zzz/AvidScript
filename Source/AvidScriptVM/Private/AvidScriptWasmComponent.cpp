#include "AvidScriptWasmComponent.h"
#include "AvidScriptWasmEngineInternal.h"

#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
namespace AvidScriptWasmComponentPrivate
{
	static void ToComponentVal(const FAvidScriptWitValue& In, wasmtime_component_val_t& Out)
	{
		FMemory::Memzero(Out);
		switch (In.Kind)
		{
		case EAvidScriptWitValKind::Bool: Out.kind = WASMTIME_COMPONENT_BOOL; Out.of.boolean = In.BoolVal; break;
		case EAvidScriptWitValKind::S32:  Out.kind = WASMTIME_COMPONENT_S32;  Out.of.s32 = In.S32Val; break;
		case EAvidScriptWitValKind::U32:  Out.kind = WASMTIME_COMPONENT_U32;  Out.of.u32 = In.U32Val; break;
		case EAvidScriptWitValKind::S64:  Out.kind = WASMTIME_COMPONENT_S64;  Out.of.s64 = In.S64Val; break;
		case EAvidScriptWitValKind::U64:  Out.kind = WASMTIME_COMPONENT_U64;  Out.of.u64 = In.U64Val; break;
		case EAvidScriptWitValKind::F32:  Out.kind = WASMTIME_COMPONENT_F32;  Out.of.f32 = In.F32Val; break;
		case EAvidScriptWitValKind::F64:  Out.kind = WASMTIME_COMPONENT_F64;  Out.of.f64 = In.F64Val; break;
		case EAvidScriptWitValKind::String:
		{
			Out.kind = WASMTIME_COMPONENT_STRING;
			const FTCHARToUTF8 Utf8(*In.StringVal);
			wasm_byte_vec_new(&Out.of.string, static_cast<size_t>(Utf8.Length()), Utf8.Get());
			break;
		}
		}
	}

	static bool FromComponentVal(const wasmtime_component_val_t& In, FAvidScriptWitValue& Out)
	{
		switch (In.kind)
		{
		case WASMTIME_COMPONENT_BOOL: Out = FAvidScriptWitValue::MakeBool(In.of.boolean); return true;
		case WASMTIME_COMPONENT_S32:  Out = FAvidScriptWitValue::MakeS32(In.of.s32); return true;
		case WASMTIME_COMPONENT_U32:  Out = FAvidScriptWitValue::MakeU32(In.of.u32); return true;
		case WASMTIME_COMPONENT_S64:  Out = FAvidScriptWitValue::MakeS64(In.of.s64); return true;
		case WASMTIME_COMPONENT_U64:  Out = FAvidScriptWitValue::MakeU64(In.of.u64); return true;
		case WASMTIME_COMPONENT_F32:  Out = FAvidScriptWitValue::MakeF32(In.of.f32); return true;
		case WASMTIME_COMPONENT_F64:  Out = FAvidScriptWitValue::MakeF64(In.of.f64); return true;
		case WASMTIME_COMPONENT_STRING:
		{
			const FUTF8ToTCHAR Conv(In.of.string.data, static_cast<int32>(In.of.string.size));
			Out = FAvidScriptWitValue::MakeString(FString(Conv.Length(), Conv.Get()));
			return true;
		}
		default:
			return false;
		}
	}
}
#endif

namespace AvidScriptWitCoreAdapter
{
	static bool IsComponentBinary(TConstArrayView<uint8> Bytes)
	{
		// WebAssembly Component binary header: \0asm + version 0x0001000d (layer 1)
		return Bytes.Num() >= 8
			&& Bytes[0] == 0x00 && Bytes[1] == 0x61 && Bytes[2] == 0x73 && Bytes[3] == 0x6d
			&& Bytes[6] == 0x01 && Bytes[7] == 0x00;
	}

	static FAvidScriptWasmValue ToCoreVal(const FAvidScriptWitValue& In)
	{
		switch (In.Kind)
		{
		case EAvidScriptWitValKind::Bool: return FAvidScriptWasmValue::MakeI32(In.BoolVal ? 1 : 0);
		case EAvidScriptWitValKind::S32:  return FAvidScriptWasmValue::MakeI32(In.S32Val);
		case EAvidScriptWitValKind::U32:  return FAvidScriptWasmValue::MakeI32(static_cast<int32>(In.U32Val));
		case EAvidScriptWitValKind::S64:  return FAvidScriptWasmValue::MakeI64(In.S64Val);
		case EAvidScriptWitValKind::U64:  return FAvidScriptWasmValue::MakeI64(static_cast<int64>(In.U64Val));
		case EAvidScriptWitValKind::F32:  return FAvidScriptWasmValue::MakeF32(In.F32Val);
		case EAvidScriptWitValKind::F64:  return FAvidScriptWasmValue::MakeF64(In.F64Val);
		default: return FAvidScriptWasmValue::MakeI32(0);
		}
	}

	static FAvidScriptWitValue FromCoreVal(const FAvidScriptWasmValue& In)
	{
		switch (In.Kind)
		{
		case EAvidScriptWasmValKind::I32: return FAvidScriptWitValue::MakeS32(In.As.I32);
		case EAvidScriptWasmValKind::I64: return FAvidScriptWitValue::MakeS64(In.As.I64);
		case EAvidScriptWasmValKind::F32: return FAvidScriptWitValue::MakeF32(In.As.F32);
		case EAvidScriptWasmValKind::F64: return FAvidScriptWitValue::MakeF64(In.As.F64);
		default: return FAvidScriptWitValue::MakeS32(0);
		}
	}
}

struct FAvidScriptWasmComponent::FImpl
{
	bool bIsNativeComponent = false;
	TSharedPtr<FAvidScriptWasmModule> CoreModule;
#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	wasmtime_component_t* Component = nullptr;
	~FImpl()
	{
		if (Component != nullptr)
		{
			wasmtime_component_delete(Component);
			Component = nullptr;
		}
	}
#endif
};

struct FAvidScriptWasmComponentInstance::FImpl
{
	TSharedPtr<FAvidScriptWasmComponent> Component;
	TUniquePtr<FAvidScriptWasmInstance> CoreInstance;
#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	wasmtime_store_t* Store = nullptr;
	wasmtime_component_instance_t Instance{};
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

FAvidScriptWasmComponent::FAvidScriptWasmComponent(TSharedPtr<FAvidScriptWasmEngine> InEngine, TUniquePtr<FImpl> InImpl)
	: Engine(MoveTemp(InEngine))
	, Impl(MoveTemp(InImpl))
{
}

FAvidScriptWasmComponent::~FAvidScriptWasmComponent() = default;

TSharedPtr<FAvidScriptWasmComponent> FAvidScriptWasmComponent::Compile(
	const TSharedRef<FAvidScriptWasmEngine>& Engine,
	TConstArrayView<uint8> ComponentBytes,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	if (AvidScriptWitCoreAdapter::IsComponentBinary(ComponentBytes))
	{
#if defined(WASMTIME_FEATURE_COMPONENT_MODEL)
		wasmtime_component_t* RawComp = nullptr;
		wasmtime_error_t* Error = wasmtime_component_new(
			Engine->GetImpl()->Engine,
			ComponentBytes.GetData(),
			static_cast<size_t>(ComponentBytes.Num()),
			&RawComp);
		if (Error != nullptr)
		{
			OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(Error);
			return nullptr;
		}
		TUniquePtr<FImpl> CompImpl = MakeUnique<FImpl>();
		CompImpl->bIsNativeComponent = true;
		CompImpl->Component = RawComp;
		return TSharedPtr<FAvidScriptWasmComponent>(new FAvidScriptWasmComponent(Engine, MoveTemp(CompImpl)));
#else
		OutError = TEXT("Wasmtime DLL was built without WASMTIME_FEATURE_COMPONENT_MODEL; compile WIT target as a Core WASM module.");
		return nullptr;
#endif
	}

	// Standard Core WASM module adhering to WIT contract (Rust wasm32-unknown-unknown / C / Zig / AvidScript)
	TSharedPtr<FAvidScriptWasmModule> Mod = Engine->CompileModule(ComponentBytes, OutError);
	if (!Mod.IsValid())
	{
		return nullptr;
	}
	TUniquePtr<FImpl> CompImpl = MakeUnique<FImpl>();
	CompImpl->bIsNativeComponent = false;
	CompImpl->CoreModule = Mod;
	return TSharedPtr<FAvidScriptWasmComponent>(new FAvidScriptWasmComponent(Engine, MoveTemp(CompImpl)));
#endif
}

TSharedPtr<FAvidScriptWasmComponent> FAvidScriptWasmComponent::Deserialize(
	const TSharedRef<FAvidScriptWasmEngine>& Engine,
	TConstArrayView<uint8> PrecompiledBytes,
	FString& OutError)
{
	OutError.Reset();
#if !AVIDSCRIPT_WITH_WASMTIME
	OutError = TEXT("AvidScriptVM was built without Wasmtime support.");
	return nullptr;
#else
	// Try Core AOT deserialization first (zero-JIT Wasmtime .cwasm)
	FString CoreErr;
	TSharedPtr<FAvidScriptWasmModule> CoreMod = Engine->DeserializeModule(PrecompiledBytes, CoreErr);
	if (CoreMod.IsValid())
	{
		TUniquePtr<FImpl> CompImpl = MakeUnique<FImpl>();
		CompImpl->bIsNativeComponent = false;
		CompImpl->CoreModule = CoreMod;
		return TSharedPtr<FAvidScriptWasmComponent>(new FAvidScriptWasmComponent(Engine, MoveTemp(CompImpl)));
	}
#if defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	wasmtime_component_t* RawComp = nullptr;
	wasmtime_error_t* Error = wasmtime_component_deserialize(
		Engine->GetImpl()->Engine,
		PrecompiledBytes.GetData(),
		static_cast<size_t>(PrecompiledBytes.Num()),
		&RawComp);
	if (Error == nullptr)
	{
		TUniquePtr<FImpl> CompImpl = MakeUnique<FImpl>();
		CompImpl->bIsNativeComponent = true;
		CompImpl->Component = RawComp;
		return TSharedPtr<FAvidScriptWasmComponent>(new FAvidScriptWasmComponent(Engine, MoveTemp(CompImpl)));
	}
	OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(Error);
	return nullptr;
#else
	OutError = CoreErr;
	return nullptr;
#endif
#endif
}

bool FAvidScriptWasmComponent::Serialize(TArray<uint8>& OutBytes, FString& OutError) const
{
	OutBytes.Reset();
	OutError.Reset();
	if (!Impl.IsValid())
	{
		OutError = TEXT("Invalid WIT component.");
		return false;
	}
	if (!Impl->bIsNativeComponent && Impl->CoreModule.IsValid())
	{
		return Impl->CoreModule->Serialize(OutBytes, OutError);
	}
#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	wasm_byte_vec_t Vec{};
	wasmtime_error_t* Error = wasmtime_component_serialize(Impl->Component, &Vec);
	if (Error != nullptr)
	{
		OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(Error);
		return false;
	}
	OutBytes.SetNumUninitialized(static_cast<int32>(Vec.size));
	if (Vec.size > 0)
	{
		FMemory::Memcpy(OutBytes.GetData(), Vec.data, Vec.size);
	}
	wasm_byte_vec_delete(&Vec);
	return true;
#else
	OutError = TEXT("Native component serialization unavailable.");
	return false;
#endif
}

FAvidScriptWasmComponentInstance::FAvidScriptWasmComponentInstance(TUniquePtr<FImpl> InImpl)
	: Impl(MoveTemp(InImpl))
{
}

FAvidScriptWasmComponentInstance::~FAvidScriptWasmComponentInstance() = default;

TUniquePtr<FAvidScriptWasmComponentInstance> FAvidScriptWasmComponentInstance::Instantiate(
	const TSharedRef<FAvidScriptWasmComponent>& Component,
	const uint64 InitialEpochDeadline,
	FString& OutError)
{
	OutError.Reset();
	if (!Component->GetImpl()->bIsNativeComponent)
	{
		TUniquePtr<FAvidScriptWasmInstance> CoreInst = FAvidScriptWasmInstance::Instantiate(
			Component->GetImpl()->CoreModule.ToSharedRef(),
			{},
			InitialEpochDeadline,
			OutError);
		if (!CoreInst.IsValid())
		{
			return nullptr;
		}
		TUniquePtr<FImpl> InstImpl = MakeUnique<FImpl>();
		InstImpl->Component = Component;
		InstImpl->CoreInstance = MoveTemp(CoreInst);
		return TUniquePtr<FAvidScriptWasmComponentInstance>(new FAvidScriptWasmComponentInstance(MoveTemp(InstImpl)));
	}

#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	wasm_engine_t* RawEngine = Component->GetEngine()->GetImpl()->Engine;
	wasmtime_store_t* Store = wasmtime_store_new(RawEngine, nullptr, nullptr);
	if (Store == nullptr)
	{
		OutError = TEXT("wasmtime_store_new failed for WIT component.");
		return nullptr;
	}
	wasmtime_context_t* Context = wasmtime_store_context(Store);
	if (InitialEpochDeadline > 0)
	{
		wasmtime_context_set_epoch_deadline(Context, InitialEpochDeadline);
	}

	wasmtime_component_linker_t* Linker = wasmtime_component_linker_new(RawEngine);
	if (Linker == nullptr)
	{
		wasmtime_store_delete(Store);
		OutError = TEXT("wasmtime_component_linker_new failed.");
		return nullptr;
	}

	wasmtime_component_instance_t RawInst{};
	wasmtime_error_t* Error = wasmtime_component_linker_instantiate(
		Linker,
		Context,
		Component->GetImpl()->Component,
		&RawInst);
	wasmtime_component_linker_delete(Linker);

	if (Error != nullptr)
	{
		OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(Error);
		wasmtime_store_delete(Store);
		return nullptr;
	}

	TUniquePtr<FImpl> InstImpl = MakeUnique<FImpl>();
	InstImpl->Component = Component;
	InstImpl->Store = Store;
	InstImpl->Instance = RawInst;
	return TUniquePtr<FAvidScriptWasmComponentInstance>(new FAvidScriptWasmComponentInstance(MoveTemp(InstImpl)));
#else
	OutError = TEXT("Native component instantiation unavailable.");
	return nullptr;
#endif
}

bool FAvidScriptWasmComponentInstance::CallFunction(
	const FString& InterfaceName,
	const FString& FunctionName,
	TConstArrayView<FAvidScriptWitValue> Args,
	TArray<FAvidScriptWitValue>& OutResults,
	FString& OutError)
{
	OutResults.Reset();
	OutError.Reset();

	if (Impl->CoreInstance.IsValid())
	{
		// Resolve export in canonical WIT order:
		// 1. "<interface>#<func>" (explicit WIT interface-scoped export)
		// 2. "<func>" (kebab-case WIT export)
		// 3. "<func_snake>" (standard Rust #[no_mangle] extern "C" export!)
		const FString ScopedName = InterfaceName.IsEmpty() ? FunctionName : (InterfaceName + TEXT("#") + FunctionName);
		const FString SnakeName = FunctionName.Replace(TEXT("-"), TEXT("_"));

		FString ResolvedExport;
		if (Impl->CoreInstance->HasExport(ScopedName))
		{
			ResolvedExport = ScopedName;
		}
		else if (Impl->CoreInstance->HasExport(FunctionName))
		{
			ResolvedExport = FunctionName;
		}
		else if (Impl->CoreInstance->HasExport(SnakeName))
		{
			ResolvedExport = SnakeName;
		}
		else
		{
			OutError = FString::Printf(
				TEXT("WIT module missing exported function '%s' (checked '%s', '%s', '%s')."),
				*FunctionName, *ScopedName, *FunctionName, *SnakeName);
			return false;
		}

		TArray<FAvidScriptWasmValue, TInlineAllocator<8>> CoreArgs;
		CoreArgs.Reserve(Args.Num());
		for (const FAvidScriptWitValue& A : Args)
		{
			CoreArgs.Add(AvidScriptWitCoreAdapter::ToCoreVal(A));
		}

		TArray<FAvidScriptWasmValue> CoreResults;
		if (!Impl->CoreInstance->CallExport(ResolvedExport, CoreArgs, CoreResults, OutError))
		{
			return false;
		}
		OutResults.Reserve(CoreResults.Num());
		for (const FAvidScriptWasmValue& R : CoreResults)
		{
			OutResults.Add(AvidScriptWitCoreAdapter::FromCoreVal(R));
		}
		return true;
	}

#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	wasmtime_context_t* Context = wasmtime_store_context(Impl->Store);
	wasmtime_component_export_index_t* IfaceExport = nullptr;
	if (!InterfaceName.IsEmpty())
	{
		const FTCHARToUTF8 IfaceUtf8(*InterfaceName);
		IfaceExport = wasmtime_component_instance_get_export_index(
			&Impl->Instance, Context, nullptr, IfaceUtf8.Get(), static_cast<size_t>(IfaceUtf8.Length()));
		if (IfaceExport == nullptr)
		{
			OutError = FString::Printf(TEXT("WIT component export interface '%s' not found."), *InterfaceName);
			return false;
		}
	}

	const FTCHARToUTF8 FnUtf8(*FunctionName);
	wasmtime_component_export_index_t* FnExport = wasmtime_component_instance_get_export_index(
		&Impl->Instance, Context, IfaceExport, FnUtf8.Get(), static_cast<size_t>(FnUtf8.Length()));
	if (IfaceExport != nullptr) wasmtime_component_export_index_delete(IfaceExport);
	if (FnExport == nullptr)
	{
		OutError = FString::Printf(TEXT("WIT component function '%s/%s' not found."), *InterfaceName, *FunctionName);
		return false;
	}

	wasmtime_component_func_t Func{};
	const bool bFoundFunc = wasmtime_component_instance_get_func(&Impl->Instance, Context, FnExport, &Func);
	wasmtime_component_export_index_delete(FnExport);
	if (!bFoundFunc)
	{
		OutError = FString::Printf(TEXT("WIT export '%s/%s' is not a callable function."), *InterfaceName, *FunctionName);
		return false;
	}

	wasmtime_component_func_type_t* FuncType = wasmtime_component_func_type(&Func, Context);
	wasmtime_component_valtype_t ResValType{};
	const bool bHasResult = wasmtime_component_func_type_result(FuncType, &ResValType);
	if (bHasResult) wasmtime_component_valtype_delete(&ResValType);
	wasmtime_component_func_type_delete(FuncType);

	TArray<wasmtime_component_val_t, TInlineAllocator<8>> NativeArgs;
	NativeArgs.SetNumZeroed(Args.Num());
	for (int32 i = 0; i < Args.Num(); ++i)
	{
		AvidScriptWasmComponentPrivate::ToComponentVal(Args[i], NativeArgs[i]);
	}

	wasmtime_component_val_t NativeResult{};
	wasmtime_error_t* CallErr = wasmtime_component_func_call(
		&Func, Context,
		NativeArgs.Num() > 0 ? NativeArgs.GetData() : nullptr, static_cast<size_t>(NativeArgs.Num()),
		bHasResult ? &NativeResult : nullptr, bHasResult ? 1 : 0);

	for (wasmtime_component_val_t& ArgVal : NativeArgs)
	{
		wasmtime_component_val_delete(&ArgVal);
	}

	if (CallErr != nullptr)
	{
		OutError = AvidScriptWasmInternal::ConsumeWasmtimeError(CallErr);
		return false;
	}

	if (bHasResult)
	{
		FAvidScriptWitValue Converted;
		const bool bConverted = AvidScriptWasmComponentPrivate::FromComponentVal(NativeResult, Converted);
		wasmtime_component_val_delete(&NativeResult);
		if (!bConverted)
		{
			OutError = FString::Printf(TEXT("Unsupported WIT return value kind from '%s/%s'."), *InterfaceName, *FunctionName);
			return false;
		}
		OutResults.Add(MoveTemp(Converted));
	}
	return true;
#else
	OutError = TEXT("WIT component instance is invalid.");
	return false;
#endif
}

void FAvidScriptWasmComponentInstance::SetEpochDeadline(const uint64 RelativeTicks)
{
	if (Impl.IsValid() && Impl->CoreInstance.IsValid())
	{
		Impl->CoreInstance->SetEpochDeadline(RelativeTicks);
		return;
	}
#if AVIDSCRIPT_WITH_WASMTIME && defined(WASMTIME_FEATURE_COMPONENT_MODEL)
	if (Impl.IsValid() && Impl->Store != nullptr)
	{
		wasmtime_context_set_epoch_deadline(wasmtime_store_context(Impl->Store), RelativeTicks);
	}
#endif
}
