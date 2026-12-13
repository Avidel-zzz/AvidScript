#pragma once

#include "CoreMinimal.h"

/**
 * Scaffolds a ready-to-code VS Code / Rider / Visual Studio C# 12 gameplay workspace for AvidScript 2.0:
 * - AvidScript.Gameplay.csproj (zero missing CLR references, full Roslyn IntelliSense)
 * - Generated/AvidCoreLib.g.cs (CoreLib API declarations)
 * - Generated/UnrealEngine.g.cs (auto-reflected UE 5.8 OOP inheritance stubs)
 * - HeroActor.cs (starter [UClass] sample with BeginPlay/Tick/async coroutine; never overwrites user edits)
 */
class AVIDSCRIPTEDITOR_API FAvidScriptWorkspaceScaffolder
{
public:
	static bool CreateOrUpdateWorkspace(const FString& WorkspaceRoot, FString& OutError);
};
