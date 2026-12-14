#pragma once

#include "AvidScriptAotPrecompiler.h"
#include "CoreMinimal.h"

/**
 * Discovers and zero-JIT loads packaged AvidScript 2.x AOT bundles
 * (`<RootDir>/<ModuleId>/manifest.json` + `.cwasm`) for Packaged / Shipping builds.
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptPackageLoader
{
public:
	static EAvidScriptAotTarget GetCurrentPlatformDefaultTarget();

	static bool LoadPackagedModulesFromDirectory(
		const FString& PackagedRootDir,
		EAvidScriptAotTarget HostTarget,
		int32& OutLoadedCount,
		FString& OutError);
};
