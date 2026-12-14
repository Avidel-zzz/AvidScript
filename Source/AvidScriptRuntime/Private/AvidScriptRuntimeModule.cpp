#include "AvidScriptRuntimeModule.h"

#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Runtime/AvidScriptPackageLoader.h"
#include "Runtime/AvidScriptRuntimeHost.h"

DEFINE_LOG_CATEGORY_STATIC(LogAvidScriptRuntimeModule, Log, All);

void FAvidScriptRuntimeModule::StartupModule()
{
#if !WITH_EDITOR
	// In Packaged / Shipping builds, auto-discover and zero-JIT deserialize Content/AvidScript/*.cwasm
	FCoreDelegates::OnPostEngineInit.AddLambda([]()
	{
		const FString PackagedDir = FPaths::Combine(FPaths::ProjectContentDir(), TEXT("AvidScript"));
		int32 LoadedCount = 0;
		FString Err;
		if (!FAvidScriptPackageLoader::LoadPackagedModulesFromDirectory(
				PackagedDir,
				FAvidScriptPackageLoader::GetCurrentPlatformDefaultTarget(),
				LoadedCount,
				Err))
		{
			UE_LOG(LogAvidScriptRuntimeModule, Error, TEXT("AvidScript Shipping AOT auto-load failed: %s"), *Err);
		}
		else if (LoadedCount > 0)
		{
			UE_LOG(LogAvidScriptRuntimeModule, Log, TEXT("AvidScript Shipping AOT auto-loaded %d module(s)."), LoadedCount);
		}
	});
#endif
}

void FAvidScriptRuntimeModule::ShutdownModule()
{
	FAvidScriptRuntimeHost::Get().Shutdown();
}

IMPLEMENT_MODULE(FAvidScriptRuntimeModule, AvidScriptRuntime)
