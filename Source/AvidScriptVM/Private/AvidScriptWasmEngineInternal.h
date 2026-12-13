#pragma once

#include "AvidScriptWasmEngine.h"

#ifndef AVIDSCRIPT_WITH_WASMTIME
#define AVIDSCRIPT_WITH_WASMTIME 0
#endif

#if AVIDSCRIPT_WITH_WASMTIME
THIRD_PARTY_INCLUDES_START
#include <wasmtime.h>
THIRD_PARTY_INCLUDES_END
#endif

struct FAvidScriptWasmEngine::FImpl
{
#if AVIDSCRIPT_WITH_WASMTIME
	wasm_engine_t* Engine = nullptr;
	~FImpl()
	{
		if (Engine != nullptr)
		{
			wasm_engine_delete(Engine);
			Engine = nullptr;
		}
	}
#endif
};

namespace AvidScriptWasmInternal
{
#if AVIDSCRIPT_WITH_WASMTIME
	bool EnsureWasmtimeRuntimeLoaded(FString& OutError);
	FString ConsumeWasmtimeError(wasmtime_error_t* Error);
	FString ConsumeWasmTrap(wasm_trap_t* Trap);
#endif
}
