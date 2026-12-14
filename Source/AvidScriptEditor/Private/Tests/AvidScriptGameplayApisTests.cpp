#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Components/BoxComponent.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Reflection/AvidScriptReflectionGenerator.h"
#include "Runtime/AvidScriptRuntimeHost.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptGameplayApisTest,
	"AvidScript.Gameplay.WorldPhysicsComponentsAndDelegates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptGameplayApisTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	const FString ModuleId = TEXT("Gameplay21BTestModule");
	FString Error;

	// --- Step 1: Verify strongly-typed OOP UObject Stub generation (no raw `long` for AActor/UObject returns!) ---
	FString GeneratedStubs;
	TestTrue(TEXT("Generate strongly-typed UE stubs for Actor & SceneComponent"),
		FAvidScriptReflectionGenerator::GenerateCSharpStubsForClasses({ TEXT("Actor"), TEXT("SceneComponent") }, GeneratedStubs, Error));
	TestTrue(TEXT("AActor::GetOwner returns strongly-typed AActor (not long)"),
		GeneratedStubs.Contains(TEXT("public AActor GetOwner()")) || GeneratedStubs.Contains(TEXT("public AActor GetParentActor()")));

	// --- Step 2: Compile real C# 12 gameplay script exercising SpawnActor, Components, Transform, LineTrace, OverlapSphere, and UE Multicast Delegates ---
	const FString GameplayCs = TEXT(R"(
using System;
using System.Collections.Generic;
using AvidScript;

[UClass]
public class AAvid21Target : AvidActor
{
    [UProperty]
    public float Health { get; set; }
}

[UClass]
public class AAvid21Shooter : AvidActor
{
    private static int _destroyedEventCount;
    private static long _lastDestroyedHandle;

    [UFunction]
    public long SpawnTargetAt(double x, double y, double z)
    {
        long world = GetWorldHandle();
        long target = UeWorld.SpawnActor(world, "AAvid21Target", new FVector(x, y, z), FRotator.Zero);
        if (target != 0L)
        {
            _destroyedEventCount = 0;
            _lastDestroyedHandle = 0L;
            UeEvents.BindMulticast(target, "OnDestroyed", (tgt, payload) =>
            {
                _destroyedEventCount = _destroyedEventCount + 1;
                _lastDestroyedHandle = payload;
            });
        }
        return target;
    }

    [UFunction]
    public int VerifyMoveAndTransform()
    {
        AddActorWorldOffset(new FVector(10.0, 20.0, 30.0), false);
        FTransform xf = GetActorTransform();
        xf.Scale3D = new FVector(2.0, 2.0, 2.0);
        SetActorTransform(xf);
        FTransform xf2 = GetActorTransform();
        bool ok = Math.Abs(xf2.Location.X - 10.0) < 1e-4
            && Math.Abs(xf2.Location.Z - 30.0) < 1e-4
            && Math.Abs(xf2.Scale3D.X - 2.0) < 1e-4;
        return ok ? 1 : 0;
    }

    [UFunction]
    public int FireTraceAndOverlap(long expectedTarget)
    {
        long world = GetWorldHandle();
        // Ray from (0,0,0) -> (1000,0,0) should hit target box placed at (500,0,0)
        bool hit = UeWorld.LineTraceSingle(
            world,
            new FVector(0.0, 0.0, 0.0),
            new FVector(1000.0, 0.0, 0.0),
            out FHitResult hr,
            UeWorld.ECC_Visibility,
            NativeHandle);

        var overlaps = UeWorld.OverlapSphereActors(
            world,
            new FVector(500.0, 0.0, 0.0),
            200.0,
            UeWorld.ECC_Visibility,
            NativeHandle,
            16);

        bool foundInOverlap = overlaps.Contains(expectedTarget);
        if (hit && hr.BlockingHit && hr.HitActorHandle == expectedTarget && hr.Distance > 300.0f && hr.Distance < 510.0f && foundInOverlap)
        {
            // Destroy the target from C# -> MUST trigger UE AActor::OnDestroyed multicast delegate back into C#!
            UeHost.ActorDestroy(expectedTarget);
            return (_destroyedEventCount == 1 && _lastDestroyedHandle == expectedTarget) ? 100 : -2;
        }
        return -1;
    }
}
)");

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	TMap<FString, FString> Sources;
	Sources.Add(TEXT("UeStubs.g.cs"), GeneratedStubs);
	Sources.Add(TEXT("Gameplay21B.cs"), GameplayCs);
	TestTrue(TEXT("Gameplay 2.1B + Strongly-Typed UE Stubs compile & hot-reload cleanly"),
		Daemon.CompileAndHotReloadSources(ModuleId, Sources, CompileRes, ReloadRes, Error));
	if (!Error.IsEmpty())
	{
		AddError(FString::Printf(TEXT("Compile/Load error: %s"), *Error));
		return false;
	}

	// --- Step 3: Spawn live UE 5.8 UWorld WITH Physics Scene enabled so real LineTrace & Overlap work! ---
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, true, TEXT("AvidScriptGameplay21BWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());
	TestWorld->BeginPlay();

	UAvidScriptDynamicClass* ShooterCls = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvid21Shooter"));
	TestNotNull(TEXT("AAvid21Shooter registered"), ShooterCls);
	AActor* Shooter = ShooterCls ? TestWorld->SpawnActor<AActor>(ShooterCls, FVector::ZeroVector, FRotator::ZeroRotator) : nullptr;
	TestNotNull(TEXT("AAvid21Shooter spawned"), Shooter);

	if (Shooter && ShooterCls)
	{
		// Add root component so Transform/Offset works
		USceneComponent* Root = NewObject<USceneComponent>(Shooter);
		Root->RegisterComponent();
		Shooter->SetRootComponent(Root);

		// Test Transform & AddActorWorldOffset
		if (UFunction* MoveFn = ShooterCls->FindFunctionByName(TEXT("VerifyMoveAndTransform")))
		{
			struct { int32 Ret = 0; } P;
			Shooter->ProcessEvent(MoveFn, &P);
			TestEqual(TEXT("AddActorWorldOffset + Get/SetActorTransform verified"), P.Ret, 1);
		}

		// Spawn AAvid21Target at (500, 0, 0) from C# AND bind UE OnDestroyed multicast delegate!
		int64 TargetHandle = 0;
		if (UFunction* SpawnFn = ShooterCls->FindFunctionByName(TEXT("SpawnTargetAt")))
		{
			struct { double X = 500.0; double Y = 0.0; double Z = 0.0; int64 Ret = 0; } P;
			Shooter->ProcessEvent(SpawnFn, &P);
			TargetHandle = P.Ret;
			TestTrue(TEXT("C# UeWorld.SpawnActor returned valid target handle"), TargetHandle != 0);
		}

		// Give the spawned target a real UE BoxComponent blocking Visibility so Physics LineTrace & Overlap hit it!
		FAvidScriptObjectHandleResult HRes;
		AActor* TargetActor = Cast<AActor>(Host.GetObjectRegistry().ResolveObject(
			FAvidScriptObjectHandle::FromUInt64(static_cast<uint64>(TargetHandle)), HRes, false));
		TestNotNull(TEXT("Spawned AAvid21Target resolved in ObjectRegistry"), TargetActor);
		if (TargetActor)
		{
			UBoxComponent* Box = NewObject<UBoxComponent>(TargetActor);
			Box->InitBoxExtent(FVector(50.0, 50.0, 50.0));
			Box->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			Box->SetCollisionObjectType(ECC_WorldDynamic);
			Box->SetCollisionResponseToAllChannels(ECR_Block);
			Box->SetWorldLocation(FVector(500.0, 0.0, 0.0));
			TargetActor->SetRootComponent(Box);
			Box->RegisterComponent();
		}

		// Execute real UE 5.8 LineTraceSingleByChannel + OverlapSphereActors + ActorDestroy -> UE Multicast Delegate callback into C#!
		if (UFunction* TraceFn = ShooterCls->FindFunctionByName(TEXT("FireTraceAndOverlap")))
		{
			struct { int64 Expected = 0; int32 Ret = 0; } P;
			P.Expected = TargetHandle;
			Shooter->ProcessEvent(TraceFn, &P);
			TestEqual(TEXT("Real UE LineTrace + OverlapSphere + OnDestroyed Multicast Delegate callback into C# passed (100)"), P.Ret, 100);
		}
	}

	// Cleanup
	if (Shooter) Shooter->Destroy();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	TestEqual(TEXT("UnloadModule cleaned up all live DelegateBridge proxies"), Host.GetDelegateBridge().GetActiveBindingCount(), 0);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
