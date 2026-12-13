#include "AiBridge/AvidScriptAiHttpServer.h"

#include "AiBridge/AvidScriptAiBridge.h"
#include "HttpPath.h"
#include "HttpRequestHandler.h"
#include "HttpResultCallback.h"
#include "HttpServerModule.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "IPAddress.h"

namespace AvidScriptAiHttpInternal
{
	static bool IsLoopbackPeer(const FHttpServerRequest& Request)
	{
		if (!Request.PeerAddress.IsValid())
		{
			return true; // Direct in-process router query
		}
		const FString PeerIp = Request.PeerAddress->ToString(false);
		return PeerIp == TEXT("127.0.0.1") || PeerIp == TEXT("::1") || PeerIp == TEXT("localhost");
	}
}

FAvidScriptAiHttpServer& FAvidScriptAiHttpServer::Get()
{
	static FAvidScriptAiHttpServer Singleton;
	return Singleton;
}

bool FAvidScriptAiHttpServer::Start(const uint32 InPort, FString& OutError)
{
	OutError.Reset();
	if (bIsRunning && BoundPort == InPort)
	{
		return true;
	}
	Stop();

	FHttpServerModule& HttpServer = FHttpServerModule::Get();
	Router = HttpServer.GetHttpRouter(InPort, true);
	if (!Router.IsValid())
	{
		OutError = FString::Printf(TEXT("Failed to bind UE HTTPServer router on port %u."), InPort);
		return false;
	}

	HealthRouteHandle = Router->BindRoute(
		FHttpPath(TEXT("/avidscript/health")),
		EHttpServerRequestVerbs::VERB_GET,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) -> bool
		{
			if (!AvidScriptAiHttpInternal::IsLoopbackPeer(Request))
			{
				TUniquePtr<FHttpServerResponse> Resp = FHttpServerResponse::Create(TEXT("{\"ok\":false,\"error\":\"loopback_only\"}"), TEXT("application/json"));
				Resp->Code = EHttpServerResponseCodes::Denied;
				OnComplete(MoveTemp(Resp));
				return true;
			}
			TUniquePtr<FHttpServerResponse> Resp = FHttpServerResponse::Create(TEXT("{\"ok\":true,\"service\":\"avidscript2-editor-bridge\",\"version\":\"2.0\"}"), TEXT("application/json"));
			Resp->Code = EHttpServerResponseCodes::Ok;
			OnComplete(MoveTemp(Resp));
			return true;
		}));

	ToolRouteHandle = Router->BindRoute(
		FHttpPath(TEXT("/avidscript/tool")),
		EHttpServerRequestVerbs::VERB_POST,
		FHttpRequestHandler::CreateLambda([](const FHttpServerRequest& Request, const FHttpResultCallback& OnComplete) -> bool
		{
			if (!AvidScriptAiHttpInternal::IsLoopbackPeer(Request))
			{
				TUniquePtr<FHttpServerResponse> Resp = FHttpServerResponse::Create(TEXT("{\"ok\":false,\"error\":\"loopback_only\"}"), TEXT("application/json"));
				Resp->Code = EHttpServerResponseCodes::Denied;
				OnComplete(MoveTemp(Resp));
				return true;
			}

			const FUTF8ToTCHAR Converter(reinterpret_cast<const ANSICHAR*>(Request.Body.GetData()), Request.Body.Num());
			const FString BodyStr(Converter.Length(), Converter.Get());
			const FString ResultJson = FAvidScriptAiBridge::ExecuteToolRequestJson(BodyStr);

			TUniquePtr<FHttpServerResponse> Resp = FHttpServerResponse::Create(ResultJson, TEXT("application/json"));
			Resp->Code = EHttpServerResponseCodes::Ok;
			OnComplete(MoveTemp(Resp));
			return true;
		}));

	HttpServer.StartAllListeners();
	BoundPort = InPort;
	bIsRunning = true;
	return true;
}

void FAvidScriptAiHttpServer::Stop()
{
	if (Router.IsValid())
	{
		if (HealthRouteHandle.IsValid())
		{
			Router->UnbindRoute(HealthRouteHandle);
			HealthRouteHandle.Reset();
		}
		if (ToolRouteHandle.IsValid())
		{
			Router->UnbindRoute(ToolRouteHandle);
			ToolRouteHandle.Reset();
		}
		Router.Reset();
	}
	if (bIsRunning && FHttpServerModule::IsAvailable())
	{
		FHttpServerModule::Get().StopAllListeners();
	}
	bIsRunning = false;
	BoundPort = 0;
}
