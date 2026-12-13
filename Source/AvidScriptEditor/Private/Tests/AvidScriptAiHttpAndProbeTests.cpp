#if WITH_DEV_AUTOMATION_TESTS

#include "AiBridge/AvidScriptAiBridge.h"
#include "AiBridge/AvidScriptAiHttpServer.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Dom/JsonObject.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HttpServerModule.h"
#include "HttpServerRequest.h"
#include "HttpServerResponse.h"
#include "IHttpRouter.h"
#include "Misc/AutomationTest.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptAiHttpAndPieProbeTest,
	"AvidScript.AiBridge.HttpServerAndPieProbe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptAiHttpAndPieProbeTest::RunTest(const FString& Parameters)
{
	constexpr uint32 TestPort = 19877;
	FAvidScriptAiHttpServer& Server = FAvidScriptAiHttpServer::Get();
	FString Error;
	if (!TestTrue(TEXT("Start loopback AI HTTP server"), Server.Start(TestPort, Error)))
	{
		AddError(Error);
		return false;
	}

	TSharedPtr<IHttpRouter> Router = FHttpServerModule::Get().GetHttpRouter(TestPort, false);
	if (!TestTrue(TEXT("Resolve bound HTTP router"), Router.IsValid()))
	{
		Server.Stop();
		return false;
	}

	// 1. Verify GET /avidscript/health via HTTP router
	{
		TSharedRef<FHttpServerRequest> Req = MakeShared<FHttpServerRequest>();
		Req->Verb = EHttpServerRequestVerbs::VERB_GET;
		Req->RelativePath = FHttpPath(TEXT("/avidscript/health"));
		FString HealthBody;
		EHttpServerResponseCodes HealthCode = EHttpServerResponseCodes::Unknown;
		Router->Query(Req, [&HealthBody, &HealthCode](TUniquePtr<FHttpServerResponse> Resp)
		{
			if (Resp.IsValid())
			{
				HealthCode = Resp->Code;
				const FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Resp->Body.GetData()), Resp->Body.Num());
				HealthBody = FString(Conv.Length(), Conv.Get());
			}
		});
		TestEqual(TEXT("GET /avidscript/health returns 200 OK"), HealthCode, EHttpServerResponseCodes::Ok);
		TestTrue(TEXT("Health JSON identifies avidscript2-editor-bridge"), HealthBody.Contains(TEXT("avidscript2-editor-bridge")));
	}

	// 2. Spawn live Actor in test UWorld and execute ephemeral pie_eval_probe over POST /avidscript/tool!
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::PIE, false, TEXT("Avid2PieProbeWorld"));
	TestWorld->InitializeActorsForPlay(FURL());
	FAvidScriptAiBridge::SetProbeWorldOverride(TestWorld);

	FActorSpawnParameters SpawnParams;
	SpawnParams.Name = TEXT("ProbeTargetHero");
	AActor* TargetActor = TestWorld->SpawnActor<AActor>(AActor::StaticClass(), FVector(1200.5, -300.25, 450.75), FRotator::ZeroRotator, SpawnParams);
	USceneComponent* RootComp = NewObject<USceneComponent>(TargetActor, TEXT("ProbeRoot"));
	RootComp->SetMobility(EComponentMobility::Movable);
	TargetActor->SetRootComponent(RootComp);
	RootComp->RegisterComponent();
	TargetActor->SetActorLocation(FVector(1200.5, -300.25, 450.75));

	const FString ProbeCSharp = TEXT(R"CS(
using AvidScript;
public static class PieProbe
{
    [AvidExport("probe_main")]
    public static double InspectTarget(long actorHandle)
    {
        AvidActor a = new AvidActor { NativeHandle = actorHandle };
        FVector loc = a.GetActorLocation();
        return loc.X + loc.Y + loc.Z;
    }
}
)CS");

	FString ReqBody;
	{
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ReqBody);
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("tool"), TEXT("pie_eval_probe"));
		Writer->WriteValue(TEXT("export_name"), TEXT("probe_main"));
		Writer->WriteValue(TEXT("target_actor_name"), TEXT("ProbeTargetHero"));
		Writer->WriteValue(TEXT("source"), ProbeCSharp);
		Writer->WriteObjectEnd();
		Writer->Close();
	}

	TSharedRef<FHttpServerRequest> PostReq = MakeShared<FHttpServerRequest>();
	PostReq->Verb = EHttpServerRequestVerbs::VERB_POST;
	PostReq->RelativePath = FHttpPath(TEXT("/avidscript/tool"));
	const FTCHARToUTF8 BodyUtf8(*ReqBody);
	PostReq->Body.Append(reinterpret_cast<const uint8*>(BodyUtf8.Get()), BodyUtf8.Length());

	FString PostRespBody;
	EHttpServerResponseCodes PostCode = EHttpServerResponseCodes::Unknown;
	Router->Query(PostReq, [&PostRespBody, &PostCode](TUniquePtr<FHttpServerResponse> Resp)
	{
		if (Resp.IsValid())
		{
			PostCode = Resp->Code;
			const FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Resp->Body.GetData()), Resp->Body.Num());
			PostRespBody = FString(Conv.Length(), Conv.Get());
		}
	});

	TestEqual(TEXT("POST /avidscript/tool returns 200 OK"), PostCode, EHttpServerResponseCodes::Ok);
	TSharedPtr<FJsonObject> RespObj;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(PostRespBody);
	if (TestTrue(TEXT("pie_eval_probe response parses as JSON"), FJsonSerializer::Deserialize(Reader, RespObj) && RespObj.IsValid()))
	{
		if (!TestTrue(TEXT("pie_eval_probe ok == true"), RespObj->GetBoolField(TEXT("ok"))))
		{
			AddError(PostRespBody);
		}
		else
		{
			// 1200.5 + (-300.25) + 450.75 = 1351.0
			const double Val = FCString::Atod(*RespObj->GetStringField(TEXT("result")));
			TestEqual(TEXT("pie_eval_probe inspected live PIE Actor LWC location sum"), Val, 1351.0);
		}
	}

	FAvidScriptAiBridge::SetProbeWorldOverride(nullptr);
	TestWorld->DestroyWorld(false);
	Server.Stop();
	FAvidScriptCompilerDaemonClient::Get().Stop();
	return true;
}

#endif
