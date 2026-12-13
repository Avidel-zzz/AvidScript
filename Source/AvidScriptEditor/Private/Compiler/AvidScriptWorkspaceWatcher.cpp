#include "Compiler/AvidScriptWorkspaceWatcher.h"

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "DirectoryWatcherModule.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogAvidScript2Watcher, Log, All);

FAvidScriptWorkspaceWatcher& FAvidScriptWorkspaceWatcher::Get()
{
	static FAvidScriptWorkspaceWatcher Singleton;
	return Singleton;
}

bool FAvidScriptWorkspaceWatcher::StartWatching(const FString& DirectoryPath, const FString& ModuleId, FString& OutError)
{
	OutError.Reset();
	StopWatching();

	const FString FullDir = FPaths::ConvertRelativePathToFull(DirectoryPath);
	if (!FPaths::DirectoryExists(FullDir))
	{
		OutError = FString::Printf(TEXT("Workspace directory does not exist: %s"), *FullDir);
		return false;
	}

	FDirectoryWatcherModule& WatcherModule = FModuleManager::LoadModuleChecked<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
	IDirectoryWatcher* Watcher = WatcherModule.Get();
	if (Watcher == nullptr)
	{
		OutError = TEXT("UE IDirectoryWatcher service is unavailable.");
		return false;
	}

	WatchedDirectory = FullDir;
	TargetModuleId = ModuleId;

	const bool bRegistered = Watcher->RegisterDirectoryChangedCallback_Handle(
		WatchedDirectory,
		IDirectoryWatcher::FDirectoryChanged::CreateRaw(this, &FAvidScriptWorkspaceWatcher::OnDirectoryChanged),
		WatchHandle,
		0);

	if (!bRegistered)
	{
		OutError = FString::Printf(TEXT("Failed to register DirectoryWatcher for %s"), *WatchedDirectory);
		return false;
	}

	bIsWatching = true;
	return true;
}

void FAvidScriptWorkspaceWatcher::StopWatching()
{
	if (bIsWatching && WatchHandle.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("DirectoryWatcher")))
	{
		FDirectoryWatcherModule& WatcherModule = FModuleManager::GetModuleChecked<FDirectoryWatcherModule>(TEXT("DirectoryWatcher"));
		if (IDirectoryWatcher* Watcher = WatcherModule.Get())
		{
			Watcher->UnregisterDirectoryChangedCallback_Handle(WatchedDirectory, WatchHandle);
		}
	}
	WatchHandle.Reset();
	bIsWatching = false;
	WatchedDirectory.Reset();
	TargetModuleId.Reset();
}

bool FAvidScriptWorkspaceWatcher::ReloadWatchedDirectoryNow(FString& OutError)
{
	OutError.Reset();
	if (WatchedDirectory.IsEmpty() || !FPaths::DirectoryExists(WatchedDirectory))
	{
		OutError = TEXT("No active watched workspace directory.");
		return false;
	}

	TArray<FString> CsFiles;
	IFileManager::Get().FindFilesRecursive(CsFiles, *WatchedDirectory, TEXT("*.cs"), true, false);
	if (CsFiles.Num() == 0)
	{
		OutError = TEXT("No .cs files found in workspace directory.");
		return false;
	}

	TMap<FString, FString> Sources;
	for (const FString& AbsPath : CsFiles)
	{
		FString Text;
		if (FFileHelper::LoadFileToString(Text, *AbsPath))
		{
			FString RelPath = AbsPath;
			FPaths::MakePathRelativeTo(RelPath, *(WatchedDirectory + TEXT("/")));
			Sources.Add(RelPath, MoveTemp(Text));
		}
	}

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	if (!FAvidScriptCompilerDaemonClient::Get().CompileAndHotReloadSources(TargetModuleId, Sources, CompileRes, ReloadRes, OutError))
	{
		UE_LOG(LogAvidScript2Watcher, Warning, TEXT("AvidScript auto-reload failed (%s): %s"), *TargetModuleId, *OutError);
		return false;
	}

	UE_LOG(LogAvidScript2Watcher, Log,
		TEXT("AvidScript auto-reloaded '%s' (%d files) in %.1fms (compile=%.1fms, load=%.1fms, structural=%s)"),
		*TargetModuleId, Sources.Num(), CompileRes.RoundtripMs + ReloadRes.LoadAndInstantiateMs,
		CompileRes.TotalMs, ReloadRes.LoadAndInstantiateMs,
		ReloadRes.bAnyStructuralChange ? TEXT("true") : TEXT("false"));
	return true;
}

void FAvidScriptWorkspaceWatcher::OnDirectoryChanged(const TArray<FFileChangeData>& FileChanges)
{
	bool bHasCsChange = false;
	for (const FFileChangeData& Change : FileChanges)
	{
		if (Change.Filename.EndsWith(TEXT(".cs"), ESearchCase::IgnoreCase))
		{
			bHasCsChange = true;
			break;
		}
	}
	if (bHasCsChange)
	{
		FString Error;
		ReloadWatchedDirectoryNow(Error);
	}
}
