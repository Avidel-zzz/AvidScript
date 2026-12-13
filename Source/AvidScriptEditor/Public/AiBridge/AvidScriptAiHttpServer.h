#pragma once

#include "CoreMinimal.h"
#include "HttpRouteHandle.h"

class IHttpRouter;

/**
 * Loopback-only (127.0.0.1 / ::1) HTTP IPC bridge inside UE 5.8 Editor for external MCP clients
 * (`AvidScript2.Compiler mcp`) and AI Coding Agents.
 * Routes:
 * - GET  /avidscript/health
 * - POST /avidscript/tool  (JSON body forwarded directly to FAvidScriptAiBridge::ExecuteToolRequestJson)
 */
class AVIDSCRIPTEDITOR_API FAvidScriptAiHttpServer
{
public:
	static FAvidScriptAiHttpServer& Get();

	bool Start(uint32 InPort, FString& OutError);
	void Stop();
	bool IsRunning() const { return bIsRunning; }
	uint32 GetPort() const { return BoundPort; }

private:
	bool bIsRunning = false;
	uint32 BoundPort = 0;
	TSharedPtr<IHttpRouter> Router;
	FHttpRouteHandle HealthRouteHandle;
	FHttpRouteHandle ToolRouteHandle;
};
