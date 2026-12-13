#pragma once

#include "Modules/ModuleInterface.h"

class AVIDSCRIPTEDITOR_API FAvidScriptEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
};
