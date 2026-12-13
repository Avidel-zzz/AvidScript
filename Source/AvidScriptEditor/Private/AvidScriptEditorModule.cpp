#include "AvidScriptEditorModule.h"

#include "AiBridge/AvidScriptAiHttpServer.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Compiler/AvidScriptWorkspaceWatcher.h"
#include "Modules/ModuleManager.h"

void FAvidScriptEditorModule::StartupModule()
{
}

void FAvidScriptEditorModule::ShutdownModule()
{
	FAvidScriptAiHttpServer::Get().Stop();
	FAvidScriptWorkspaceWatcher::Get().StopWatching();
	FAvidScriptCompilerDaemonClient::Get().Stop();
}

IMPLEMENT_MODULE(FAvidScriptEditorModule, AvidScriptEditor)
