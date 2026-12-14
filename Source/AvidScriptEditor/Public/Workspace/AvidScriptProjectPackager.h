#pragma once

#include "AvidScriptAotPrecompiler.h"
#include "CoreMinimal.h"

struct FAvidScriptPackageResult
{
	bool bSucceeded = false;
	FString OutputModuleDir;
	FString ManifestPath;
	int32 SourceFileCount = 0;
	TMap<FString, int32> TargetArtifactSizes;
	double TotalMs = 0.0;
};

/**
 * Editor-side Shipping packager and startup workspace auto-restorer:
 * - Compiles a C# workspace into multi-arch AOT `.cwasm` + `manifest.json` bundles in Content/AvidScript/
 * - Auto-restores Scripts/AvidScript dynamic UClasses on Editor startup so placed script Actors & Blueprints resolve automatically.
 */
class AVIDSCRIPTEDITOR_API FAvidScriptProjectPackager
{
public:
	static bool PackageWorkspaceDirectoryToAot(
		const FString& ScriptsDir,
		const FString& OutputPackagedRootDir,
		const FString& ModuleId,
		TConstArrayView<EAvidScriptAotTarget> Targets,
		FAvidScriptPackageResult& OutResult,
		FString& OutError);

	static bool TryAutoRestoreEditorWorkspace(
		const FString& ScriptsDir,
		const FString& ModuleId,
		int32& OutCompiledFileCount,
		FString& OutError);
};
