#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformProcess.h"
#include "Runtime/AvidScriptRuntimeHost.h"

struct FAvidScriptCompilerDiagnostic
{
	FString Id;
	FString Severity;
	FString Message;
	FString File;
	int32 Line = 0;
	int32 Column = 0;
};

struct FAvidScriptDaemonCompileResult
{
	bool bSuccess = false;
	TArray<uint8> WasmBytes;
	FString WasmSha256;
	double RoslynMs = 0.0;
	double LowerMs = 0.0;
	double TotalMs = 0.0;
	double RoundtripMs = 0.0;
	int32 DefinedFunctions = 0;
	int32 GcTypes = 0;
	TArray<FString> Exports;
	TArray<FAvidScriptCompilerDiagnostic> Diagnostics;
};

/**
 * Persistent in-memory IPC client for Tools/AvidScript2.Compiler (stdin/stdout line-delimited JSON).
 * Eliminates cold .NET startup and intermediate disk JSON; delivers sub-100ms warm C# -> WasmGC builds inside UE Editor.
 */
class AVIDSCRIPTEDITOR_API FAvidScriptCompilerDaemonClient
{
public:
	FAvidScriptCompilerDaemonClient();
	~FAvidScriptCompilerDaemonClient();

	static FAvidScriptCompilerDaemonClient& Get();

	bool EnsureStarted(FString& OutError);
	bool IsRunning() const;
	void Stop();

	bool CompileSource(
		const FString& FileName,
		const FString& CSharpSource,
		FAvidScriptDaemonCompileResult& OutResult,
		FString& OutError,
		bool bEnableDebug = false);

	bool CompileSources(
		const TMap<FString, FString>& Sources,
		FAvidScriptDaemonCompileResult& OutResult,
		FString& OutError,
		bool bEnableDebug = false);

	/** One-shot Editor workflow: compile C# in-memory via warm daemon and transactionally hot-reload into UE RuntimeHost. */
	bool CompileAndHotReload(
		const FString& ModuleId,
		const FString& FileName,
		const FString& CSharpSource,
		FAvidScriptDaemonCompileResult& OutCompile,
		FAvidScriptModuleReloadResult& OutReload,
		FString& OutError,
		bool bEnableDebug = false);

	bool CompileAndHotReloadSources(
		const FString& ModuleId,
		const TMap<FString, FString>& Sources,
		FAvidScriptDaemonCompileResult& OutCompile,
		FAvidScriptModuleReloadResult& OutReload,
		FString& OutError,
		bool bEnableDebug = false);

private:
	bool SendLineAndReadReply(const FString& RequestLine, FString& OutReplyLine, double TimeoutSeconds, FString& OutError);

	FProcHandle ProcHandle;
	void* StdoutReadParent = nullptr;
	void* StdoutWriteChild = nullptr;
	void* StdinReadChild = nullptr;
	void* StdinWriteParent = nullptr;
	TArray<uint8> ReadBuffer;
};
