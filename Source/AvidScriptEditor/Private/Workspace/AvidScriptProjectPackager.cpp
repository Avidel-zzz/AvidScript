#include "Workspace/AvidScriptProjectPackager.h"

#include "AvidScriptWasmEngine.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace AvidScriptPackagerInternal
{
	static bool CollectWorkspaceCSharpSources(const FString& ScriptsDir, TMap<FString, FString>& OutSources, FString& OutError)
	{
		OutSources.Reset();
		if (!FPaths::DirectoryExists(ScriptsDir))
		{
			OutError = FString::Printf(TEXT("Scripts directory '%s' does not exist."), *ScriptsDir);
			return false;
		}
		TArray<FString> FoundFiles;
		IFileManager::Get().FindFilesRecursive(FoundFiles, *ScriptsDir, TEXT("*.cs"), true, false);
		FoundFiles.Sort();
		for (const FString& FullPath : FoundFiles)
		{
			// Skip IDE-only CoreLib & build artifacts inside obj/bin
			const FString Norm = FullPath.Replace(TEXT("\\"), TEXT("/"));
			if (Norm.Contains(TEXT("/obj/")) || Norm.Contains(TEXT("/bin/")) || Norm.EndsWith(TEXT("AvidCoreLib.g.cs")))
			{
				continue;
			}
			FString Text;
			if (!FFileHelper::LoadFileToString(Text, *FullPath))
			{
				OutError = FString::Printf(TEXT("Failed to read '%s'."), *FullPath);
				return false;
			}
			FString Rel = FullPath;
			FPaths::MakePathRelativeTo(Rel, *(ScriptsDir + TEXT("/")));
			OutSources.Add(Rel, MoveTemp(Text));
		}
		return true;
	}
}

bool FAvidScriptProjectPackager::PackageWorkspaceDirectoryToAot(
	const FString& ScriptsDir,
	const FString& OutputPackagedRootDir,
	const FString& ModuleId,
	TConstArrayView<EAvidScriptAotTarget> Targets,
	FAvidScriptPackageResult& OutResult,
	FString& OutError)
{
	OutResult = FAvidScriptPackageResult();
	OutError.Reset();
	const double T0 = FPlatformTime::Seconds();

	TMap<FString, FString> Sources;
	if (!AvidScriptPackagerInternal::CollectWorkspaceCSharpSources(ScriptsDir, Sources, OutError))
	{
		return false;
	}
	if (Sources.Num() == 0)
	{
		OutError = FString::Printf(TEXT("No user .cs files found under '%s'."), *ScriptsDir);
		return false;
	}
	OutResult.SourceFileCount = Sources.Num();

	FAvidScriptDaemonCompileResult CompileRes;
	if (!FAvidScriptCompilerDaemonClient::Get().CompileSources(Sources, CompileRes, OutError, /*bEnableDebug=*/false))
	{
		return false;
	}

	FString DynamicTypesJson;
	FAvidScriptWasmEngine::ExtractCustomSectionUtf8(CompileRes.WasmBytes, TEXT("avidscript2.dynamic_types"), DynamicTypesJson);

	const FString ModuleDir = FPaths::Combine(OutputPackagedRootDir, ModuleId);
	IFileManager::Get().MakeDirectory(*ModuleDir, true);

	TSharedRef<FJsonObject> TargetsJson = MakeShared<FJsonObject>();
	for (const EAvidScriptAotTarget Target : Targets)
	{
		FAvidScriptAotArtifact Artifact;
		if (!FAvidScriptAotPrecompiler::Precompile(CompileRes.WasmBytes, Target, Artifact, OutError))
		{
			return false;
		}
		const FString FileName = FString::Printf(TEXT("module.%s.cwasm"), *Artifact.CpuProfile);
		const FString FullPath = FPaths::Combine(ModuleDir, FileName);
		if (!FFileHelper::SaveArrayToFile(Artifact.PrecompiledBytes, *FullPath))
		{
			OutError = FString::Printf(TEXT("Failed to save AOT binary '%s'."), *FullPath);
			return false;
		}
		TargetsJson->SetStringField(Artifact.CpuProfile, FileName);
		OutResult.TargetArtifactSizes.Add(Artifact.CpuProfile, Artifact.PrecompiledBytes.Num());
	}

	TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
	Manifest->SetStringField(TEXT("schema"), TEXT("avidscript2.package.v1"));
	Manifest->SetStringField(TEXT("module_id"), ModuleId);
	Manifest->SetStringField(TEXT("wasm_sha256"), CompileRes.WasmSha256);
	Manifest->SetStringField(TEXT("dynamic_types_json"), DynamicTypesJson);
	Manifest->SetObjectField(TEXT("targets"), TargetsJson);

	FString ManifestText;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&ManifestText);
	FJsonSerializer::Serialize(Manifest, Writer);

	const FString ManifestPath = FPaths::Combine(ModuleDir, TEXT("manifest.json"));
	if (!FFileHelper::SaveStringToFile(ManifestText, *ManifestPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		OutError = FString::Printf(TEXT("Failed to save manifest '%s'."), *ManifestPath);
		return false;
	}

	OutResult.bSucceeded = true;
	OutResult.OutputModuleDir = ModuleDir;
	OutResult.ManifestPath = ManifestPath;
	OutResult.TotalMs = (FPlatformTime::Seconds() - T0) * 1000.0;
	return true;
}

bool FAvidScriptProjectPackager::TryAutoRestoreEditorWorkspace(
	const FString& ScriptsDir,
	const FString& ModuleId,
	int32& OutCompiledFileCount,
	FString& OutError)
{
	OutCompiledFileCount = 0;
	OutError.Reset();
	if (!FPaths::DirectoryExists(ScriptsDir))
	{
		return true; // No workspace yet -> clean no-op
	}
	TMap<FString, FString> Sources;
	if (!AvidScriptPackagerInternal::CollectWorkspaceCSharpSources(ScriptsDir, Sources, OutError))
	{
		return false;
	}
	if (Sources.Num() == 0)
	{
		return true;
	}
	OutCompiledFileCount = Sources.Num();
	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	return FAvidScriptCompilerDaemonClient::Get().CompileAndHotReloadSources(ModuleId, Sources, CompileRes, ReloadRes, OutError, false);
}
