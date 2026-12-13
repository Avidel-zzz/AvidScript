#if WITH_DEV_AUTOMATION_TESTS

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Runtime/AvidScriptWorldSubsystem.h"
#include "UObject/UnrealType.h"
#include "Workspace/AvidScriptWorkspaceScaffolder.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptWorldLifecycleAsyncAndWorkspaceTest,
	"AvidScript.Lifecycle.WorldTickAsyncAndWorkspace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptWorldLifecycleAsyncAndWorkspaceTest::RunTest(const FString& Parameters)
{
	const FString ModuleId = TEXT("Avid2LifecycleModule");
	const FName ActorClassName(TEXT("AAvid2TickerAsyncActor"));

	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();
	Host.UnloadModule(ModuleId);
	FAvidScriptDynamicTypeRegistry::Get().UnregisterClass(ActorClassName);

	// 1. Real C# 12 Actor with BeginPlay + async void DelaySeconds + Tick(dt) + EndPlay + DestroyCancellationToken
	const FString LifecycleCs = TEXT(R"CS(
using AvidScript;
using System.Threading.Tasks;

[UClass(Blueprintable = true)]
public class AAvid2TickerAsyncActor : AvidActor
{
    public static int AsyncDoneCount;
    public static int AsyncCancelledCount;
    public static int EndPlayCount;

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true)]
    public int TickCalls { get; set; }

    public override void BeginPlay()
    {
        RunShortTimerAsync();
        RunLongTimerAsync();
    }

    private async void RunShortTimerAsync()
    {
        await AvidScheduler.DelaySeconds(0.10f, DestroyCancellationToken);
        AsyncDoneCount = AsyncDoneCount + 1;
    }

    private async void RunLongTimerAsync()
    {
        try
        {
            await AvidScheduler.DelaySeconds(10.0f, DestroyCancellationToken);
        }
        catch (System.OperationCanceledException)
        {
            AsyncCancelledCount = AsyncCancelledCount + 1;
        }
    }

    public override void Tick(float deltaSeconds)
    {
        TickCalls = TickCalls + 1;
        FVector loc = GetActorLocation();
        SetActorLocation(new FVector(loc.X, loc.Y, loc.Z + 100.0 * (double)deltaSeconds));
    }

    public override void EndPlay()
    {
        EndPlayCount = EndPlayCount + 1;
    }

    [UFunction(BlueprintCallable = true)]
    public int ReadStatusMask()
    {
        return AsyncDoneCount * 100 + AsyncCancelledCount * 10 + EndPlayCount;
    }
}
)CS");

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	FString Error;
	if (!TestTrue(
			TEXT("Lifecycle C# compile & reload succeeds"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("AAvid2TickerAsyncActor.cs"), LifecycleCs, CompileRes, ReloadRes, Error)))
	{
		AddError(Error);
		return false;
	}

	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(ActorClassName);
	if (!TestNotNull(TEXT("Dynamic lifecycle UClass created"), DynClass))
	{
		Host.UnloadModule(ModuleId);
		return false;
	}
	TestTrue(TEXT("bHasScriptBeginPlay detected"), DynClass->bHasScriptBeginPlay);
	TestTrue(TEXT("bHasScriptTick detected"), DynClass->bHasScriptTick);
	TestTrue(TEXT("bHasScriptEndPlay detected"), DynClass->bHasScriptEndPlay);

	// Create real Game UWorld + WorldContext -> UAvidScriptWorldSubsystem auto-initializes & ticks!
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("Avid2LifecycleWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	UAvidScriptWorldSubsystem* Subsystem = TestWorld->GetSubsystem<UAvidScriptWorldSubsystem>();
	TestNotNull(TEXT("UAvidScriptWorldSubsystem created automatically for Game UWorld"), Subsystem);

	AActor* LiveActor = TestWorld->SpawnActor<AActor>(DynClass, FVector::ZeroVector, FRotator::ZeroRotator);
	USceneComponent* RootComp = NewObject<USceneComponent>(LiveActor, TEXT("LifecycleRoot"));
	RootComp->SetMobility(EComponentMobility::Movable);
	LiveActor->SetRootComponent(RootComp);
	RootComp->RegisterComponent();

	// Step UWorld 3 frames of 0.05s (= 0.15s total):
	// - BeginPlay starts RunShortTimerAsync (0.10s) and RunLongTimerAsync (10.0s)
	// - Tick runs 3 times -> TickCalls == 3, Location.Z == 15.0
	// - PumpAllModulesFrame resumes RunShortTimerAsync after 0.10s -> AsyncDoneCount == 1!
	for (int32 Frame = 0; Frame < 3; ++Frame)
	{
		TestWorld->Tick(LEVELTICK_All, 0.05f);
	}

	FIntProperty* TickCallsProp = FindFProperty<FIntProperty>(DynClass, TEXT("TickCalls"));
	TestNotNull(TEXT("TickCalls property exists"), TickCallsProp);
	TestEqual(TEXT("3 world ticks invoked C# Tick(dt) 3 times"), TickCallsProp->GetPropertyValue_InContainer(LiveActor), 3);
	TestTrue(
		FString::Printf(TEXT("C# Tick moved live UE Actor to Z ~= 15.0 (got %.3f)"), LiveActor->GetActorLocation().Z),
		FMath::IsNearlyEqual(LiveActor->GetActorLocation().Z, 15.0, 0.01));

	UFunction* ReadStatusFunc = DynClass->FindFunctionByName(TEXT("ReadStatusMask"));
	TestNotNull(TEXT("ReadStatusMask function exists"), ReadStatusFunc);
	int32 MaskBeforeDestroy = 0;
	LiveActor->ProcessEvent(ReadStatusFunc, &MaskBeforeDestroy);
	TestEqual(TEXT("Before Destroy: AsyncDone=1, Cancelled=0, EndPlay=0 (mask=100)"), MaskBeforeDestroy, 100);

	// Destroy Actor & tick once -> EndPlay runs AND DestroyCancellationToken cancels RunLongTimerAsync!
	LiveActor->Destroy();
	TestWorld->Tick(LEVELTICK_All, 0.05f);

	// Spawn a probe instance to read static counters via ReadStatusMask()
	AActor* ReaderActor = TestWorld->SpawnActor<AActor>(DynClass, FVector::ZeroVector, FRotator::ZeroRotator);
	int32 MaskAfterDestroy = 0;
	ReaderActor->ProcessEvent(ReadStatusFunc, &MaskAfterDestroy);
	TestEqual(TEXT("After Destroy: AsyncDone=1, Cancelled=1, EndPlay=1 (mask=111)"), MaskAfterDestroy, 111);

	// 2. Verify FAvidScriptWorkspaceScaffolder produces a real compilable VS Code / Rider workspace
	const FString TempWorkspace = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp/Avid2WorkspaceTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	if (!TestTrue(TEXT("CreateOrUpdateWorkspace succeeds"), FAvidScriptWorkspaceScaffolder::CreateOrUpdateWorkspace(TempWorkspace, Error)))
	{
		AddError(Error);
	}
	else
	{
		TestTrue(TEXT("Workspace .csproj exists"), FPaths::FileExists(FPaths::Combine(TempWorkspace, TEXT("AvidScript.Gameplay.csproj"))));
		TestTrue(TEXT("Workspace AvidCoreLib.g.cs exists"), FPaths::FileExists(FPaths::Combine(TempWorkspace, TEXT("Generated/AvidCoreLib.g.cs"))));
		TestTrue(TEXT("Workspace UnrealEngine.g.cs exists"), FPaths::FileExists(FPaths::Combine(TempWorkspace, TEXT("Generated/UnrealEngine.g.cs"))));
		TestTrue(TEXT("Workspace starter HeroActor.cs exists"), FPaths::FileExists(FPaths::Combine(TempWorkspace, TEXT("HeroActor.cs"))));

		// Compile the scaffolded HeroActor.cs + UnrealEngine.g.cs through the live daemon!
		FString StubsText, HeroText;
		FFileHelper::LoadFileToString(StubsText, *FPaths::Combine(TempWorkspace, TEXT("Generated/UnrealEngine.g.cs")));
		FFileHelper::LoadFileToString(HeroText, *FPaths::Combine(TempWorkspace, TEXT("HeroActor.cs")));
		TMap<FString, FString> WsSources;
		WsSources.Add(TEXT("UnrealEngine.g.cs"), StubsText);
		WsSources.Add(TEXT("HeroActor.cs"), HeroText);
		FAvidScriptDaemonCompileResult WsCompile;
		FString WsErr;
		if (!TestTrue(TEXT("Scaffolded starter workspace compiles cleanly to WasmGC"), Daemon.CompileSources(WsSources, WsCompile, WsErr)))
		{
			AddError(WsErr);
		}
		IFileManager::Get().DeleteDirectory(*TempWorkspace, false, true);
	}

	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	Daemon.Stop();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

#endif
