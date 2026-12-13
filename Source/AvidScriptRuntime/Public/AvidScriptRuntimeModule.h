#pragma once

#include "Modules/ModuleInterface.h"

class AVIDSCRIPTRUNTIME_API FAvidScriptRuntimeModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;
};
