#include "Compiler/AvidScriptCompilerDaemonClient.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Base64.h"
#include "Misc/Paths.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

FAvidScriptCompilerDaemonClient::FAvidScriptCompilerDaemonClient() = default;

FAvidScriptCompilerDaemonClient::~FAvidScriptCompilerDaemonClient()
{
	Stop();
}

FAvidScriptCompilerDaemonClient& FAvidScriptCompilerDaemonClient::Get()
{
	static FAvidScriptCompilerDaemonClient Singleton;
	return Singleton;
}

bool FAvidScriptCompilerDaemonClient::IsRunning() const
{
	return ProcHandle.IsValid() && FPlatformProcess::IsProcRunning(const_cast<FProcHandle&>(ProcHandle));
}

bool FAvidScriptCompilerDaemonClient::EnsureStarted(FString& OutError)
{
	OutError.Reset();
	if (IsRunning())
	{
		return true;
	}
	Stop();

	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AvidScript"));
	if (!Plugin.IsValid())
	{
		OutError = TEXT("AvidScript plugin descriptor unavailable.");
		return false;
	}
	const FString PluginDir = FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir());
	const FString CompilerDll = FPaths::Combine(
		PluginDir,
		TEXT("Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll"));
	if (!FPaths::FileExists(CompilerDll))
	{
		OutError = FString::Printf(
			TEXT("AvidScript2.Compiler.dll not found at '%s'. Run Build/Verify.ps1 -Scope Managed first."),
			*CompilerDll);
		return false;
	}

	const FString UserProfile = FPlatformMisc::GetEnvironmentVariable(TEXT("USERPROFILE"));
	FString DotnetExe = FPaths::Combine(UserProfile, TEXT(".dotnet/dotnet.exe"));
	if (!FPaths::FileExists(DotnetExe))
	{
		DotnetExe = TEXT("dotnet");
	}

	if (!FPlatformProcess::CreatePipe(StdoutReadParent, StdoutWriteChild, false))
	{
		OutError = TEXT("Failed to create compiler daemon stdout pipe.");
		Stop();
		return false;
	}
	if (!FPlatformProcess::CreatePipe(StdinReadChild, StdinWriteParent, true))
	{
		OutError = TEXT("Failed to create compiler daemon stdin pipe.");
		Stop();
		return false;
	}

	// Enforce process-local safe .NET environment (never modifies machine/user PATH)
	FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_ADD_GLOBAL_TOOLS_TO_PATH"), TEXT("0"));
	FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_NOLOGO"), TEXT("1"));
	FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE"), TEXT("true"));
	FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK"), TEXT("1"));
	FPlatformMisc::SetEnvironmentVar(TEXT("DOTNET_GENERATE_ASPNET_CERTIFICATE"), TEXT("0"));

	const FString Args = FString::Printf(TEXT("\"%s\" daemon"), *CompilerDll);
	uint32 ProcId = 0;
	ProcHandle = FPlatformProcess::CreateProc(
		*DotnetExe,
		*Args,
		false,
		true,
		true,
		&ProcId,
		0,
		*PluginDir,
		StdoutWriteChild,
		StdinReadChild);

	if (!ProcHandle.IsValid())
	{
		OutError = FString::Printf(TEXT("Failed to spawn AvidScript2.Compiler daemon (%s %s)."), *DotnetExe, *Args);
		Stop();
		return false;
	}

	FString PongLine;
	if (!SendLineAndReadReply(TEXT("{\"cmd\":\"ping\"}"), PongLine, 15.0, OutError))
	{
		Stop();
		return false;
	}
	return true;
}

void FAvidScriptCompilerDaemonClient::Stop()
{
	if (ProcHandle.IsValid())
	{
		if (FPlatformProcess::IsProcRunning(ProcHandle))
		{
			if (StdinWriteParent != nullptr)
			{
				const char QuitCmd[] = "{\"cmd\":\"quit\"}\n";
				FPlatformProcess::WritePipe(StdinWriteParent, reinterpret_cast<const uint8*>(QuitCmd), static_cast<int32>(sizeof(QuitCmd) - 1));
			}
			const double WaitStart = FPlatformTime::Seconds();
			while (FPlatformProcess::IsProcRunning(ProcHandle) && (FPlatformTime::Seconds() - WaitStart) < 1.5)
			{
				FPlatformProcess::Sleep(0.01f);
			}
			if (FPlatformProcess::IsProcRunning(ProcHandle))
			{
				FPlatformProcess::TerminateProc(ProcHandle, true);
			}
		}
		FPlatformProcess::CloseProc(ProcHandle);
		ProcHandle.Reset();
	}

	if (StdoutReadParent != nullptr || StdoutWriteChild != nullptr)
	{
		FPlatformProcess::ClosePipe(StdoutReadParent, StdoutWriteChild);
		StdoutReadParent = nullptr;
		StdoutWriteChild = nullptr;
	}
	if (StdinReadChild != nullptr || StdinWriteParent != nullptr)
	{
		FPlatformProcess::ClosePipe(StdinReadChild, StdinWriteParent);
		StdinReadChild = nullptr;
		StdinWriteParent = nullptr;
	}
	ReadBuffer.Reset();
}

bool FAvidScriptCompilerDaemonClient::SendLineAndReadReply(
	const FString& RequestLine,
	FString& OutReplyLine,
	const double TimeoutSeconds,
	FString& OutError)
{
	OutReplyLine.Reset();
	if (!IsRunning() || StdinWriteParent == nullptr || StdoutReadParent == nullptr)
	{
		OutError = TEXT("AvidScript2.Compiler daemon is not running.");
		return false;
	}

	const FTCHARToUTF8 Utf8Req(*RequestLine);
	TArray<uint8> Packet;
	Packet.Reserve(Utf8Req.Length() + 1);
	Packet.Append(reinterpret_cast<const uint8*>(Utf8Req.Get()), Utf8Req.Length());
	Packet.Add(static_cast<uint8>('\n'));

	int32 TotalWritten = 0;
	while (TotalWritten < Packet.Num())
	{
		int32 WrittenNow = 0;
		if (!FPlatformProcess::WritePipe(
				StdinWriteParent,
				Packet.GetData() + TotalWritten,
				Packet.Num() - TotalWritten,
				&WrittenNow)
			|| WrittenNow <= 0)
		{
			OutError = TEXT("Failed writing request to AvidScript2.Compiler daemon stdin.");
			return false;
		}
		TotalWritten += WrittenNow;
	}

	const double Start = FPlatformTime::Seconds();
	while ((FPlatformTime::Seconds() - Start) < TimeoutSeconds)
	{
		TArray<uint8> Chunk;
		if (FPlatformProcess::ReadPipeToArray(StdoutReadParent, Chunk) && Chunk.Num() > 0)
		{
			ReadBuffer.Append(Chunk);
		}

		int32 NewlineIndex = INDEX_NONE;
		for (int32 i = 0; i < ReadBuffer.Num(); ++i)
		{
			if (ReadBuffer[i] == '\n')
			{
				NewlineIndex = i;
				break;
			}
		}

		if (NewlineIndex != INDEX_NONE)
		{
			int32 LineLen = NewlineIndex;
			if (LineLen > 0 && ReadBuffer[LineLen - 1] == '\r')
			{
				--LineLen;
			}
			const FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(ReadBuffer.GetData()), LineLen);
			OutReplyLine = FString(Converter.Length(), Converter.Get());
			ReadBuffer.RemoveAt(0, NewlineIndex + 1, EAllowShrinking::No);
			return true;
		}

		if (!FPlatformProcess::IsProcRunning(ProcHandle))
		{
			OutError = TEXT("AvidScript2.Compiler daemon exited unexpectedly while waiting for reply.");
			return false;
		}
		FPlatformProcess::Sleep(0.001f);
	}

	OutError = FString::Printf(TEXT("Timed out waiting for AvidScript2.Compiler daemon reply after %.1fs."), TimeoutSeconds);
	return false;
}

bool FAvidScriptCompilerDaemonClient::CompileSource(
	const FString& FileName,
	const FString& CSharpSource,
	FAvidScriptDaemonCompileResult& OutResult,
	FString& OutError,
	const bool bEnableDebug)
{
	TMap<FString, FString> Single;
	Single.Add(FileName, CSharpSource);
	return CompileSources(Single, OutResult, OutError, bEnableDebug);
}

bool FAvidScriptCompilerDaemonClient::CompileSources(
	const TMap<FString, FString>& Sources,
	FAvidScriptDaemonCompileResult& OutResult,
	FString& OutError,
	const bool bEnableDebug)
{
	OutResult = FAvidScriptDaemonCompileResult();
	OutError.Reset();

	if (!EnsureStarted(OutError))
	{
		return false;
	}

	const double StartTime = FPlatformTime::Seconds();

	FString RequestJson;
	const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
		TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&RequestJson);
	Writer->WriteObjectStart();
	Writer->WriteValue(TEXT("cmd"), TEXT("compile_sources"));
	if (bEnableDebug)
	{
		Writer->WriteValue(TEXT("enable_debug"), true);
	}
	Writer->WriteObjectStart(TEXT("sources"));
	for (const TPair<FString, FString>& Pair : Sources)
	{
		Writer->WriteValue(Pair.Key, Pair.Value);
	}
	Writer->WriteObjectEnd();
	Writer->WriteObjectEnd();
	Writer->Close();

	FString ReplyJson;
	if (!SendLineAndReadReply(RequestJson, ReplyJson, 30.0, OutError))
	{
		return false;
	}

	OutResult.RoundtripMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;

	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ReplyJson);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		OutError = TEXT("Failed to parse AvidScript2.Compiler daemon JSON response.");
		return false;
	}

	Root->TryGetBoolField(TEXT("success"), OutResult.bSuccess);
	Root->TryGetStringField(TEXT("wasm_sha256"), OutResult.WasmSha256);
	Root->TryGetNumberField(TEXT("roslyn_ms"), OutResult.RoslynMs);
	Root->TryGetNumberField(TEXT("lower_ms"), OutResult.LowerMs);
	Root->TryGetNumberField(TEXT("total_ms"), OutResult.TotalMs);
	Root->TryGetNumberField(TEXT("defined_functions"), OutResult.DefinedFunctions);
	Root->TryGetNumberField(TEXT("gc_types"), OutResult.GcTypes);

	const TArray<TSharedPtr<FJsonValue>>* ExportsArr = nullptr;
	if (Root->TryGetArrayField(TEXT("exports"), ExportsArr) && ExportsArr != nullptr)
	{
		for (const TSharedPtr<FJsonValue>& Val : *ExportsArr)
		{
			if (Val.IsValid()) OutResult.Exports.Add(Val->AsString());
		}
	}

	const TArray<TSharedPtr<FJsonValue>>* DiagsArr = nullptr;
	if (Root->TryGetArrayField(TEXT("diagnostics"), DiagsArr) && DiagsArr != nullptr)
	{
		for (const TSharedPtr<FJsonValue>& Val : *DiagsArr)
		{
			const TSharedPtr<FJsonObject> Obj = Val.IsValid() ? Val->AsObject() : nullptr;
			if (!Obj.IsValid()) continue;
			FAvidScriptCompilerDiagnostic D;
			Obj->TryGetStringField(TEXT("id"), D.Id);
			Obj->TryGetStringField(TEXT("severity"), D.Severity);
			Obj->TryGetStringField(TEXT("message"), D.Message);
			Obj->TryGetStringField(TEXT("file"), D.File);
			Obj->TryGetNumberField(TEXT("line"), D.Line);
			Obj->TryGetNumberField(TEXT("column"), D.Column);
			OutResult.Diagnostics.Add(MoveTemp(D));
		}
	}

	if (!OutResult.bSuccess)
	{
		FString DaemonErr;
		if (Root->TryGetStringField(TEXT("error"), DaemonErr) && !DaemonErr.IsEmpty())
		{
			OutError = DaemonErr;
		}
		else if (OutResult.Diagnostics.Num() > 0)
		{
			const FAvidScriptCompilerDiagnostic& First = OutResult.Diagnostics[0];
			OutError = FString::Printf(TEXT("%s (%s:%d:%d): %s"), *First.Id, *First.File, First.Line, First.Column, *First.Message);
		}
		else
		{
			OutError = TEXT("AvidScript2 compilation failed without diagnostic details.");
		}
		return false;
	}

	FString WasmBase64;
	if (!Root->TryGetStringField(TEXT("wasm_base64"), WasmBase64) || WasmBase64.IsEmpty())
	{
		OutError = TEXT("Compiler succeeded but returned empty wasm_base64 payload.");
		OutResult.bSuccess = false;
		return false;
	}
	if (!FBase64::Decode(WasmBase64, OutResult.WasmBytes))
	{
		OutError = TEXT("Failed to base64-decode WASM payload from compiler daemon.");
		OutResult.bSuccess = false;
		return false;
	}
	return true;
}

bool FAvidScriptCompilerDaemonClient::CompileAndHotReload(
	const FString& ModuleId,
	const FString& FileName,
	const FString& CSharpSource,
	FAvidScriptDaemonCompileResult& OutCompile,
	FAvidScriptModuleReloadResult& OutReload,
	FString& OutError,
	const bool bEnableDebug)
{
	TMap<FString, FString> Single;
	Single.Add(FileName, CSharpSource);
	return CompileAndHotReloadSources(ModuleId, Single, OutCompile, OutReload, OutError, bEnableDebug);
}

bool FAvidScriptCompilerDaemonClient::CompileAndHotReloadSources(
	const FString& ModuleId,
	const TMap<FString, FString>& Sources,
	FAvidScriptDaemonCompileResult& OutCompile,
	FAvidScriptModuleReloadResult& OutReload,
	FString& OutError,
	const bool bEnableDebug)
{
	OutReload = FAvidScriptModuleReloadResult();
	if (!CompileSources(Sources, OutCompile, OutError, bEnableDebug))
	{
		return false;
	}
	return FAvidScriptRuntimeHost::Get().LoadOrReloadModule(ModuleId, OutCompile.WasmBytes, OutReload, OutError);
}
