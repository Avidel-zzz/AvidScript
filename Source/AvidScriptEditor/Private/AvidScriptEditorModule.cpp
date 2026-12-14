#include "AvidScriptEditorModule.h"

#include "AiBridge/AvidScriptAiHttpServer.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Compiler/AvidScriptWorkspaceWatcher.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"
#include "Workspace/AvidScriptProjectPackager.h"
#include "Workspace/AvidScriptWorkspaceScaffolder.h"

DEFINE_LOG_CATEGORY_STATIC(LogAvidScript2Editor, Log, All);

namespace AvidScriptEditorMenuInternal
{
	static FString GetDefaultWorkspaceDir()
	{
		return FPaths::Combine(FPaths::ProjectDir(), TEXT("Scripts/AvidScript"));
	}

	static void RegisterMenus()
	{
		if (!UToolMenus::IsToolMenuUIEnabled())
		{
			return;
		}
		UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools"));
		if (ToolsMenu == nullptr)
		{
			return;
		}

		FToolMenuSection& Section = ToolsMenu->FindOrAddSection(TEXT("AvidScript2"));
		Section.AddSubMenu(
			TEXT("AvidScript2SubMenu"),
			NSLOCTEXT("AvidScript2", "MenuTitle", "AvidScript 2.0"),
			NSLOCTEXT("AvidScript2", "MenuTooltip", "AvidScript 2.0 WasmGC C# scripting and AI-Native tools"),
			FNewToolMenuDelegate::CreateLambda([](UToolMenu* SubMenu)
			{
				FToolMenuSection& Sub = SubMenu->AddSection(TEXT("Actions"), NSLOCTEXT("AvidScript2", "Actions", "Workspace & Runtime"));
				Sub.AddMenuEntry(
					TEXT("CreateWorkspace"),
					NSLOCTEXT("AvidScript2", "CreateWorkspace", "Create / Refresh C# 2.0 Workspace"),
					NSLOCTEXT("AvidScript2", "CreateWorkspaceTip", "Generate IDE-ready .csproj, CoreLib, UE reflection stubs, and starter Actor in Scripts/AvidScript"),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([]()
					{
						FString Err;
						if (FAvidScriptWorkspaceScaffolder::CreateOrUpdateWorkspace(GetDefaultWorkspaceDir(), Err))
						{
							UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.0 workspace ready at %s"), *GetDefaultWorkspaceDir());
						}
						else
						{
							UE_LOG(LogAvidScript2Editor, Error, TEXT("AvidScript 2.0 workspace error: %s"), *Err);
						}
					})));

				Sub.AddMenuEntry(
					TEXT("ToggleWatch"),
					NSLOCTEXT("AvidScript2", "ToggleWatch", "Toggle Auto Hot-Reload Watcher"),
					NSLOCTEXT("AvidScript2", "ToggleWatchTip", "Watch Scripts/AvidScript/*.cs for sub-100ms structural hot reload on save"),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([]()
					{
						FAvidScriptWorkspaceWatcher& Watcher = FAvidScriptWorkspaceWatcher::Get();
						if (Watcher.IsWatching())
						{
							Watcher.StopWatching();
							UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.0 workspace watcher stopped."));
						}
						else
						{
							FString Err;
							if (Watcher.StartWatching(GetDefaultWorkspaceDir(), TEXT("ProjectWorkspace"), Err))
							{
								Watcher.ReloadWatchedDirectoryNow(Err);
								UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.0 workspace watcher started."));
							}
							else
							{
								UE_LOG(LogAvidScript2Editor, Error, TEXT("Failed to start watcher: %s"), *Err);
							}
						}
					})));

				Sub.AddMenuEntry(
					TEXT("ToggleAiBridge"),
					NSLOCTEXT("AvidScript2", "ToggleAiBridge", "Toggle AI-Native MCP HTTP Bridge (127.0.0.1:19847)"),
					NSLOCTEXT("AvidScript2", "ToggleAiBridgeTip", "Expose loopback-only reflection query, hot reload, and PIE probe endpoints for external MCP clients"),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([]()
					{
						FAvidScriptAiHttpServer& Http = FAvidScriptAiHttpServer::Get();
						if (Http.IsRunning())
						{
							Http.Stop();
							UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.0 AI HTTP Bridge stopped."));
						}
						else
						{
							FString Err;
							if (Http.Start(19847, Err))
							{
								UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.0 AI HTTP Bridge listening on http://127.0.0.1:19847"));
							}
							else
							{
								UE_LOG(LogAvidScript2Editor, Error, TEXT("Failed to start AI HTTP Bridge: %s"), *Err);
							}
						}
					})));

				Sub.AddMenuEntry(
					TEXT("PackageShippingAot"),
					NSLOCTEXT("AvidScript2", "PackageShippingAot", "Package AOT (.cwasm) for Shipping"),
					NSLOCTEXT("AvidScript2", "PackageShippingAotTip", "Precompile Scripts/AvidScript into Content/AvidScript multi-arch .cwasm bundles for zero-JIT Shipping boot"),
					FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([]()
					{
						const FString OutRoot = FPaths::Combine(FPaths::ProjectContentDir(), TEXT("AvidScript"));
						const EAvidScriptAotTarget Targets[] = {
							EAvidScriptAotTarget::Win64Baseline,
							EAvidScriptAotTarget::Win64X86_64_v3,
							EAvidScriptAotTarget::AndroidArm64,
							EAvidScriptAotTarget::IosArm64
						};
						FAvidScriptPackageResult Res;
						FString Err;
						if (FAvidScriptProjectPackager::PackageWorkspaceDirectoryToAot(
								GetDefaultWorkspaceDir(), OutRoot, TEXT("ProjectWorkspace"), MakeArrayView(Targets, 4), Res, Err))
						{
							UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.1 packaged %d scripts -> %s in %.1fms"),
								Res.SourceFileCount, *Res.ManifestPath, Res.TotalMs);
						}
						else
						{
							UE_LOG(LogAvidScript2Editor, Error, TEXT("AvidScript 2.1 AOT packaging failed: %s"), *Err);
						}
					})));
			}));
	}
}

void FAvidScriptEditorModule::StartupModule()
{
	UToolMenus::RegisterStartupCallback(
		FSimpleMulticastDelegate::FDelegate::CreateStatic(&AvidScriptEditorMenuInternal::RegisterMenus));

	// Auto-restore Scripts/AvidScript dynamic UClasses on Editor startup (skip unattended commandlets unless Scripts dir exists)
	FCoreDelegates::GetOnPostEngineInit().AddLambda([]()
	{
		const FString ScriptsDir = AvidScriptEditorMenuInternal::GetDefaultWorkspaceDir();
		if (!FPaths::DirectoryExists(ScriptsDir))
		{
			return;
		}
		int32 FileCount = 0;
		FString Err;
		if (FAvidScriptProjectPackager::TryAutoRestoreEditorWorkspace(ScriptsDir, TEXT("ProjectWorkspace"), FileCount, Err))
		{
			if (FileCount > 0)
			{
				UE_LOG(LogAvidScript2Editor, Log, TEXT("AvidScript 2.1 auto-restored %d script file(s) from %s."), FileCount, *ScriptsDir);
			}
		}
		else
		{
			UE_LOG(LogAvidScript2Editor, Warning, TEXT("AvidScript 2.1 startup auto-restore skipped/failed: %s"), *Err);
		}
	});
}

void FAvidScriptEditorModule::ShutdownModule()
{
	UToolMenus::UnRegisterStartupCallback(this);
	FAvidScriptAiHttpServer::Get().Stop();
	FAvidScriptWorkspaceWatcher::Get().StopWatching();
	FAvidScriptCompilerDaemonClient::Get().Stop();
}

IMPLEMENT_MODULE(FAvidScriptEditorModule, AvidScriptEditor)
