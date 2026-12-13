#include "AvidScriptEditorModule.h"

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Modules/ModuleManager.h"

void FAvidScriptEditorModule::StartupModule()
{
}

void FAvidScriptEditorModule::ShutdownModule()
{
	FAvidScriptCompilerDaemonClient::Get().Stop();
}

IMPLEMENT_MODULE(FAvidScriptEditorModule, AvidScriptEditor)
