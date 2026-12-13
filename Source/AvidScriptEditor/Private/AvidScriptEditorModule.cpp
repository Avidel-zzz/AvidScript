#include "AvidScriptEditorModule.h"

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Compiler/AvidScriptWorkspaceWatcher.h"
#include "Modules/ModuleManager.h"

void FAvidScriptEditorModule::StartupModule()
{
}

void FAvidScriptEditorModule::ShutdownModule()
{
	FAvidScriptWorkspaceWatcher::Get().StopWatching();
	FAvidScriptCompilerDaemonClient::Get().Stop();
}

IMPLEMENT_MODULE(FAvidScriptEditorModule, AvidScriptEditor)
