#pragma once

#include "CoreMinimal.h"

/**
 * AI-Native JSON-RPC / MCP Tool Bridge inside UE 5.8 Editor.
 * Exposes structured, low-context, crash-safe tools for AI Coding Agents:
 * - ue_reflect_query: on-demand UE UClass/UScriptStruct schema inspection (FHitResult, AActor, project classes, dynamic classes)
 * - generate_stubs: auto-generate strongly typed C# OOP stubs for requested UE classes
 * - script_reload: sub-100ms in-memory C# -> WasmGC compile + transactional hot reload with structured Roslyn diagnostics
 * - runtime_inspect: inspect live loaded modules, dynamic classes, object registry handle count, and last runtime error
 */
class AVIDSCRIPTEDITOR_API FAvidScriptAiBridge
{
public:
	static FString ExecuteToolRequestJson(const FString& RequestJson);
};
