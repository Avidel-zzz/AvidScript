#include "AiBridge/AvidScriptAiBridge.h"

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Editor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Reflection/AvidScriptReflectionGenerator.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace AvidScriptAiBridgeInternal
{
	static TWeakObjectPtr<UWorld> GProbeWorldOverride;

	static UWorld* ResolveProbeWorld()
	{
		if (UWorld* OverrideWorld = GProbeWorldOverride.Get())
		{
			return OverrideWorld;
		}
		if (GEditor != nullptr)
		{
			if (GEditor->PlayWorld != nullptr)
			{
				return GEditor->PlayWorld;
			}
			return GEditor->GetEditorWorldContext().World();
		}
		return nullptr;
	}

	static FString SerializeJson(const TSharedRef<FJsonObject>& Obj)
	{
		FString Out;
		const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(Obj, Writer);
		return Out;
	}

	static FString MakeErrorJson(const FString& ErrorMessage)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), false);
		Root->SetStringField(TEXT("error"), ErrorMessage);
		return SerializeJson(Root);
	}
}

FString FAvidScriptAiBridge::ExecuteToolRequestJson(const FString& RequestJson)
{
	TSharedPtr<FJsonObject> Req;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(RequestJson);
	if (!FJsonSerializer::Deserialize(Reader, Req) || !Req.IsValid())
	{
		return AvidScriptAiBridgeInternal::MakeErrorJson(TEXT("Invalid JSON request."));
	}

	FString ToolName;
	if (!Req->TryGetStringField(TEXT("tool"), ToolName) || ToolName.IsEmpty())
	{
		return AvidScriptAiBridgeInternal::MakeErrorJson(TEXT("Missing required 'tool' field."));
	}

	if (ToolName == TEXT("ue_reflect_query"))
	{
		FString Query;
		Req->TryGetStringField(TEXT("query"), Query);
		int32 MaxResults = 16;
		Req->TryGetNumberField(TEXT("max_results"), MaxResults);
		return FAvidScriptReflectionGenerator::QueryReflectionSchemaJson(Query, MaxResults);
	}

	if (ToolName == TEXT("generate_stubs"))
	{
		const TArray<TSharedPtr<FJsonValue>>* TypesArr = nullptr;
		if (!Req->TryGetArrayField(TEXT("types"), TypesArr) || TypesArr == nullptr || TypesArr->Num() == 0)
		{
			return AvidScriptAiBridgeInternal::MakeErrorJson(TEXT("generate_stubs requires non-empty 'types' array."));
		}
		TArray<FString> TypeNames;
		for (const TSharedPtr<FJsonValue>& Val : *TypesArr)
		{
			if (Val.IsValid()) TypeNames.Add(Val->AsString());
		}
		FString CSharpSource, Error;
		if (!FAvidScriptReflectionGenerator::GenerateCSharpStubsForClasses(TypeNames, CSharpSource, Error))
		{
			return AvidScriptAiBridgeInternal::MakeErrorJson(Error);
		}
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), true);
		Root->SetNumberField(TEXT("source_length"), CSharpSource.Len());
		Root->SetStringField(TEXT("csharp_source"), CSharpSource);
		return AvidScriptAiBridgeInternal::SerializeJson(Root);
	}

	if (ToolName == TEXT("script_reload"))
	{
		FString ModuleId = TEXT("DefaultWorkspace");
		Req->TryGetStringField(TEXT("module_id"), ModuleId);

		TMap<FString, FString> Sources;
		const TSharedPtr<FJsonObject>* SourcesObj = nullptr;
		if (Req->TryGetObjectField(TEXT("sources"), SourcesObj) && SourcesObj != nullptr && SourcesObj->IsValid())
		{
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Pair : (*SourcesObj)->Values)
			{
				if (Pair.Value.IsValid()) Sources.Add(Pair.Key, Pair.Value->AsString());
			}
		}
		else
		{
			FString FileName = TEXT("Script.cs");
			FString Source;
			Req->TryGetStringField(TEXT("file_name"), FileName);
			if (!Req->TryGetStringField(TEXT("source"), Source))
			{
				return AvidScriptAiBridgeInternal::MakeErrorJson(TEXT("script_reload requires 'source' or 'sources'."));
			}
			Sources.Add(FileName, Source);
		}

		FAvidScriptDaemonCompileResult CompileRes;
		FAvidScriptModuleReloadResult ReloadRes;
		FString Error;
		const bool bOk = FAvidScriptCompilerDaemonClient::Get().CompileAndHotReloadSources(
			ModuleId, Sources, CompileRes, ReloadRes, Error);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bOk);
		Root->SetStringField(TEXT("module_id"), ModuleId);
		Root->SetBoolField(TEXT("compile_ok"), CompileRes.bSuccess);
		Root->SetBoolField(TEXT("structural_change"), ReloadRes.bAnyStructuralChange);
		Root->SetNumberField(TEXT("compile_roundtrip_ms"), CompileRes.RoundtripMs);
		Root->SetNumberField(TEXT("compiler_total_ms"), CompileRes.TotalMs);
		Root->SetNumberField(TEXT("reload_ms"), ReloadRes.LoadAndInstantiateMs);
		Root->SetNumberField(TEXT("wasm_size_bytes"), CompileRes.WasmBytes.Num());
		if (!Error.IsEmpty())
		{
			Root->SetStringField(TEXT("error"), Error);
		}

		TArray<TSharedPtr<FJsonValue>> ClassesArr;
		for (const FName Cls : ReloadRes.RegisteredClasses)
		{
			ClassesArr.Add(MakeShared<FJsonValueString>(Cls.ToString()));
		}
		Root->SetArrayField(TEXT("registered_classes"), ClassesArr);

		TArray<TSharedPtr<FJsonValue>> DiagsArr;
		for (const FAvidScriptCompilerDiagnostic& D : CompileRes.Diagnostics)
		{
			TSharedPtr<FJsonObject> DObj = MakeShared<FJsonObject>();
			DObj->SetStringField(TEXT("id"), D.Id);
			DObj->SetStringField(TEXT("severity"), D.Severity);
			DObj->SetStringField(TEXT("message"), D.Message);
			DObj->SetStringField(TEXT("file"), D.File);
			DObj->SetNumberField(TEXT("line"), D.Line);
			DObj->SetNumberField(TEXT("column"), D.Column);
			DiagsArr.Add(MakeShared<FJsonValueObject>(DObj));
		}
		Root->SetArrayField(TEXT("diagnostics"), DiagsArr);
		return AvidScriptAiBridgeInternal::SerializeJson(Root);
	}

	if (ToolName == TEXT("pie_eval_probe"))
	{
		FString Source;
		FString ExportName = TEXT("probe_main");
		FString TargetActorName;
		if (!Req->TryGetStringField(TEXT("source"), Source) || Source.IsEmpty())
		{
			return AvidScriptAiBridgeInternal::MakeErrorJson(TEXT("pie_eval_probe requires non-empty 'source'."));
		}
		Req->TryGetStringField(TEXT("export_name"), ExportName);
		Req->TryGetStringField(TEXT("target_actor_name"), TargetActorName);

		UObject* TargetObject = nullptr;
		if (!TargetActorName.IsEmpty())
		{
			UWorld* ProbeWorld = AvidScriptAiBridgeInternal::ResolveProbeWorld();
			if (ProbeWorld == nullptr)
			{
				return AvidScriptAiBridgeInternal::MakeErrorJson(TEXT("No active PIE/Editor UWorld available for pie_eval_probe."));
			}
			for (TActorIterator<AActor> It(ProbeWorld); It; ++It)
			{
				AActor* Candidate = *It;
				if (IsValid(Candidate)
					&& (Candidate->GetName().Equals(TargetActorName, ESearchCase::IgnoreCase)
						|| Candidate->GetActorLabel().Equals(TargetActorName, ESearchCase::IgnoreCase)))
				{
					TargetObject = Candidate;
					break;
				}
			}
			if (TargetObject == nullptr)
			{
				return AvidScriptAiBridgeInternal::MakeErrorJson(
					FString::Printf(TEXT("Target actor '%s' not found in active UWorld."), *TargetActorName));
			}
		}

		FAvidScriptDaemonCompileResult CompileRes;
		FString Error;
		const bool bCompiled = FAvidScriptCompilerDaemonClient::Get().CompileSource(
			TEXT("PieEvalProbe.cs"), Source, CompileRes, Error);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("compile_ms"), CompileRes.TotalMs);
		Root->SetNumberField(TEXT("compile_roundtrip_ms"), CompileRes.RoundtripMs);

		TArray<TSharedPtr<FJsonValue>> DiagsArr;
		for (const FAvidScriptCompilerDiagnostic& D : CompileRes.Diagnostics)
		{
			TSharedPtr<FJsonObject> DObj = MakeShared<FJsonObject>();
			DObj->SetStringField(TEXT("id"), D.Id);
			DObj->SetStringField(TEXT("severity"), D.Severity);
			DObj->SetStringField(TEXT("message"), D.Message);
			DObj->SetNumberField(TEXT("line"), D.Line);
			DObj->SetNumberField(TEXT("column"), D.Column);
			DiagsArr.Add(MakeShared<FJsonValueObject>(DObj));
		}
		Root->SetArrayField(TEXT("diagnostics"), DiagsArr);

		if (!bCompiled)
		{
			Root->SetBoolField(TEXT("ok"), false);
			Root->SetStringField(TEXT("error"), Error);
			return AvidScriptAiBridgeInternal::SerializeJson(Root);
		}

		FString ResultText;
		double RunMs = 0.0;
		const bool bRan = FAvidScriptRuntimeHost::Get().ExecuteEphemeralProbe(
			CompileRes.WasmBytes, ExportName, TargetObject, ResultText, RunMs, Error);
		Root->SetBoolField(TEXT("ok"), bRan);
		Root->SetNumberField(TEXT("run_ms"), RunMs);
		if (bRan)
		{
			Root->SetStringField(TEXT("result"), ResultText);
		}
		else
		{
			Root->SetStringField(TEXT("error"), Error);
		}
		return AvidScriptAiBridgeInternal::SerializeJson(Root);
	}

	if (ToolName == TEXT("runtime_inspect"))
	{
		FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), true);
		Root->SetBoolField(TEXT("initialized"), Host.IsInitialized());
		Root->SetNumberField(TEXT("live_object_handles"), Host.GetObjectRegistry().GetLiveHandleCount());
		Root->SetStringField(TEXT("last_runtime_error"), Host.GetLastRuntimeError());

		TArray<TPair<FString, TArray<FName>>> Modules;
		Host.GetLoadedModuleSummaries(Modules);
		TArray<TSharedPtr<FJsonValue>> ModArr;
		for (const auto& Mod : Modules)
		{
			TSharedPtr<FJsonObject> MObj = MakeShared<FJsonObject>();
			MObj->SetStringField(TEXT("module_id"), Mod.Key);
			TArray<TSharedPtr<FJsonValue>> ClsArr;
			for (const FName ClassName : Mod.Value)
			{
				TSharedPtr<FJsonObject> CObj = MakeShared<FJsonObject>();
				CObj->SetStringField(TEXT("name"), ClassName.ToString());
				if (const UAvidScriptDynamicClass* Dyn = FAvidScriptDynamicTypeRegistry::Get().FindClass(ClassName))
				{
					CObj->SetNumberField(TEXT("structural_generation"), static_cast<double>(Dyn->StructuralGeneration));
					CObj->SetNumberField(TEXT("property_count"), Dyn->OrderedScriptProperties.Num());
					CObj->SetNumberField(TEXT("function_count"), Dyn->FunctionHandlers.Num());
				}
				ClsArr.Add(MakeShared<FJsonValueObject>(CObj));
			}
			MObj->SetArrayField(TEXT("classes"), ClsArr);
			ModArr.Add(MakeShared<FJsonValueObject>(MObj));
		}
		Root->SetArrayField(TEXT("modules"), ModArr);
		return AvidScriptAiBridgeInternal::SerializeJson(Root);
	}

	return AvidScriptAiBridgeInternal::MakeErrorJson(FString::Printf(TEXT("Unknown AvidScript AI Bridge tool '%s'."), *ToolName));
}

void FAvidScriptAiBridge::SetProbeWorldOverride(UWorld* InWorld)
{
	AvidScriptAiBridgeInternal::GProbeWorldOverride = InWorld;
}
