#include "AvidScriptEditorModule.h"

#include "AiBridge/AvidScriptAiHttpServer.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Compiler/AvidScriptWorkspaceWatcher.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ToolMenus.h"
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
			}));
	}
}

void FAvidScriptEditorModule::StartupModule()
{
	UToolMenus::RegisterStartupCallback(
		FSimpleMulticastDelegate::FDelegate::CreateStatic(&AvidScriptEditorMenuInternal::RegisterMenus));
}

void FAvidScriptEditorModule::ShutdownModule()
{
	UToolMenus::UnRegisterStartupCallback(this);
	FAvidScriptAiHttpServer::Get().Stop();
	FAvidScriptWorkspaceWatcher::Get().StopWatching();
	FAvidScriptCompilerDaemonClient::Get().Stop();
}

IMPLEMENT_MODULE(FAvidScriptEditorModule, AvidScriptEditor)
