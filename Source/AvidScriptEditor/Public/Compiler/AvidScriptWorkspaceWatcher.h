#pragma once

#include "CoreMinimal.h"
#include "IDirectoryWatcher.h"

/**
 * Watches a project C# script workspace directory via UE IDirectoryWatcher and automatically triggers
 * sub-100ms in-memory incremental compile + structural hot reload on `.cs` save.
 */
class AVIDSCRIPTEDITOR_API FAvidScriptWorkspaceWatcher
{
public:
	static FAvidScriptWorkspaceWatcher& Get();

	bool StartWatching(const FString& DirectoryPath, const FString& ModuleId, FString& OutError);
	void StopWatching();
	bool ReloadWatchedDirectoryNow(FString& OutError);
	bool IsWatching() const { return bIsWatching; }

private:
	void OnDirectoryChanged(const TArray<FFileChangeData>& FileChanges);

	bool bIsWatching = false;
	FString WatchedDirectory;
	FString TargetModuleId;
	FDelegateHandle WatchHandle;
};
