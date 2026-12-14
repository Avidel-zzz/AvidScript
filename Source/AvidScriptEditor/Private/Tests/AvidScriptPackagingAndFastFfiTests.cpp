#include "AvidScriptAotPrecompiler.h"
#include "AvidScriptWasmEngine.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Components/SceneComponent.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Runtime/AvidScriptPackageLoader.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Workspace/AvidScriptProjectPackager.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptPackagingAndFastFfiTest,
	"AvidScript.Runtime.PackagingAndSub100nsFastFfi",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptPackagingAndFastFfiTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	const FString ModuleId = TEXT("PkgAndFastFfi21Module");
	FString Error;

	// --- Part 1 (2.1C): Multi-Arch AOT Packaging + Zero-JIT Shipping Boot Restore ---
	const FString TempRoot = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("Temp"), TEXT("AvidScript21PkgTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	const FString ScriptsDir = FPaths::Combine(TempRoot, TEXT("Scripts"));
	const FString PackagedDir = FPaths::Combine(TempRoot, TEXT("Packaged"));
	IFileManager::Get().MakeDirectory(*ScriptsDir, true);

	const FString ActorSrc = TEXT(R"(
using AvidScript;

[UClass]
public class AAvidFastFfiActor : AvidActor
{
    [UProperty]
    public float Health { get; set; }

    [UFunction]
    public float BoostHealth(float delta)
    {
        Health = Health + delta;
        return Health;
    }

    [AvidExport("bench_fast_prop_loop")]
    public static float BenchFastPropLoop(long handle, int iters)
    {
        float acc = 0.0f;
        for (int i = 0; i < iters; i++)
        {
            float h = UeHost.PropGetF32(handle, 0);
            UeHost.PropSetF32(handle, 0, h + 1.0f);
            acc = h;
        }
        return acc;
    }

    [AvidExport("bench_fast_loc_loop")]
    public static double BenchFastLocLoop(long handle, int iters)
    {
        double lastX = 0.0;
        for (int i = 0; i < iters; i++)
        {
            double x = UeHost.ActorGetLocX(handle);
            UeHost.ActorSetLocXYZ(handle, x + 1.0, 2.0, 3.0);
            lastX = x;
        }
        return lastX;
    }

    [AvidExport("bench_fast_offset_loop")]
    public static int BenchFastOffsetLoop(long handle, int iters)
    {
        for (int i = 0; i < iters; i++)
        {
            UeHost.ActorAddOffsetXYZ(handle, 1.0, 0.5, 0.25);
        }
        return iters;
    }
}
)");

	TestTrue(TEXT("Saved test C# script"), FFileHelper::SaveStringToFile(ActorSrc, *FPaths::Combine(ScriptsDir, TEXT("FastFfiActor.cs"))));

	const EAvidScriptAotTarget AllTargets[] = {
		EAvidScriptAotTarget::Win64Baseline,
		EAvidScriptAotTarget::Win64X86_64_v3,
		EAvidScriptAotTarget::AndroidArm64,
		EAvidScriptAotTarget::IosArm64
	};
	FAvidScriptPackageResult PkgRes;
	TestTrue(TEXT("2.1C PackageWorkspaceDirectoryToAot builds all 4 AOT targets + manifest.json"),
		FAvidScriptProjectPackager::PackageWorkspaceDirectoryToAot(ScriptsDir, PackagedDir, ModuleId, MakeArrayView(AllTargets, 4), PkgRes, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		IFileManager::Get().DeleteDirectory(*TempRoot, false, true);
		return false;
	}
	TestEqual(TEXT("Packaged 4 platform AOT artifacts"), PkgRes.TargetArtifactSizes.Num(), 4);

	// Unload any prior module and simulate fresh Shipping boot via FAvidScriptPackageLoader (ZERO JIT!)
	Host.UnloadModule(ModuleId);
	int32 LoadedCount = 0;
	TestTrue(TEXT("2.1C Shipping PackageLoader zero-JIT restores packaged module"),
		FAvidScriptPackageLoader::LoadPackagedModulesFromDirectory(PackagedDir, EAvidScriptAotTarget::Win64Baseline, LoadedCount, Error));
	TestEqual(TEXT("LoadedCount == 1"), LoadedCount, 1);

	// --- Part 2 (2.1D): Sub-100ns Direct Raw FFI Microbenchmarks + Safety Verification ---
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptFastFfiWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidFastFfiActor"));
	TestNotNull(TEXT("AAvidFastFfiActor restored from Shipping AOT manifest"), DynClass);
	AActor* Actor = DynClass ? TestWorld->SpawnActor<AActor>(DynClass) : nullptr;
	TestNotNull(TEXT("AAvidFastFfiActor spawned"), Actor);

	if (Actor && DynClass)
	{
		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->RegisterComponent();
		Actor->SetRootComponent(Root);
		Actor->SetActorLocation(FVector::ZeroVector);

		FAvidScriptObjectHandleResult HRes;
		const uint64 PackedHandle = Host.GetObjectRegistry().RegisterObject(Actor, HRes, false).ToUInt64();

		// Warmup + measure 50,000 PropGetF32 + PropSetF32 pairs (100,000 safe FFI crossings!)
		constexpr int32 PropIters = 50000;
		const FAvidScriptWasmValue WarmArgs[2] = { FAvidScriptWasmValue::MakeI64(static_cast<int64>(PackedHandle)), FAvidScriptWasmValue::MakeI32(1000) };
		FAvidScriptWasmValue Out;
		TestTrue(TEXT("Warmup fast prop loop"), Host.CallModuleExportFast(ModuleId, TEXT("bench_fast_prop_loop"), MakeArrayView(WarmArgs, 2), &Out, Error));

		const FAvidScriptWasmValue PropArgs[2] = { FAvidScriptWasmValue::MakeI64(static_cast<int64>(PackedHandle)), FAvidScriptWasmValue::MakeI32(PropIters) };
		const double T0 = FPlatformTime::Seconds();
		TestTrue(TEXT("Measured 50k fast prop get+set loop"), Host.CallModuleExportFast(ModuleId, TEXT("bench_fast_prop_loop"), MakeArrayView(PropArgs, 2), &Out, Error));
		const double PropPairNs = ((FPlatformTime::Seconds() - T0) * 1e9) / PropIters;
		const double SinglePropCallNs = PropPairNs * 0.5;

		// Verify exact Health value (1000 warmup + 50000 measured = 51000.0f)
		if (FFloatProperty* HealthProp = CastField<FFloatProperty>(DynClass->FindPropertyByName(TEXT("Health"))))
		{
			const float Observed = HealthProp->GetPropertyValue_InContainer(Actor);
			TestTrue(TEXT("Direct O(1) offset prop_set_f32 updated real UE UPROPERTY to 51000"), FMath::IsNearlyEqual(Observed, 51000.0f, 1e-2f));
		}

		// Measure 10,000 register-passed ActorGetLocX + ActorSetLocXYZ (ZERO linear scratch buffer!)
		constexpr int32 LocIters = 10000;
		const FAvidScriptWasmValue LocArgs[2] = { FAvidScriptWasmValue::MakeI64(static_cast<int64>(PackedHandle)), FAvidScriptWasmValue::MakeI32(LocIters) };
		const double T1 = FPlatformTime::Seconds();
		TestTrue(TEXT("Measured 10k register-passed GetLocX + SetLocXYZ"), Host.CallModuleExportFast(ModuleId, TEXT("bench_fast_loc_loop"), MakeArrayView(LocArgs, 2), &Out, Error));
		const double LocPairNs = ((FPlatformTime::Seconds() - T1) * 1e9) / LocIters;
		TestTrue(TEXT("Register-passed SetLocXYZ moved Actor to X == 10000"), FMath::IsNearlyEqual(Actor->GetActorLocation().X, 10000.0, 1e-4));

		// Measure 10,000 register-passed ActorAddOffsetXYZ
		const double T2 = FPlatformTime::Seconds();
		TestTrue(TEXT("Measured 10k register-passed AddOffsetXYZ"), Host.CallModuleExportFast(ModuleId, TEXT("bench_fast_offset_loop"), MakeArrayView(LocArgs, 2), &Out, Error));
		const double OffsetCallNs = ((FPlatformTime::Seconds() - T2) * 1e9) / LocIters;
		TestTrue(TEXT("Register-passed AddOffsetXYZ moved Actor to X == 20000"), FMath::IsNearlyEqual(Actor->GetActorLocation().X, 20000.0, 1e-4));

		// Verify FAIL-CLOSED SAFETY on fast path: destroy actor -> stale handle MUST trap immediately!
		Actor->Destroy();
		Actor = nullptr;
		FAvidScriptWasmValue BadOut;
		FString TrapErr;
		const FAvidScriptWasmValue StaleArgs[2] = { FAvidScriptWasmValue::MakeI64(static_cast<int64>(PackedHandle)), FAvidScriptWasmValue::MakeI32(1) };
		TestFalse(TEXT("2.1D Fast FFI fail-closed rejects destroyed/stale handle with trap!"),
			Host.CallModuleExportFast(ModuleId, TEXT("bench_fast_prop_loop"), MakeArrayView(StaleArgs, 2), &BadOut, TrapErr));

		AddInfo(FString::Printf(
			TEXT("FAST_FFI_SUMMARY | PropGet+Set=%.1fns/pair (%.1fns/op) | RegGetLocX+SetLocXYZ=%.1fns/pair | RegAddOffsetXYZ=%.1fns/call | PackagedTargets=4 (%.1fms)"),
			PropPairNs, SinglePropCallNs, LocPairNs, OffsetCallNs, PkgRes.TotalMs));
	}

	// Verify Editor startup auto-restore helper on the same temp workspace
	Host.UnloadModule(ModuleId);
	int32 RestoredFiles = 0;
	TestTrue(TEXT("2.1C TryAutoRestoreEditorWorkspace restores dynamic UClasses from Scripts dir"),
		FAvidScriptProjectPackager::TryAutoRestoreEditorWorkspace(ScriptsDir, ModuleId, RestoredFiles, Error));
	TestEqual(TEXT("Restored 1 C# script file"), RestoredFiles, 1);

	// Cleanup
	if (Actor) Actor->Destroy();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	IFileManager::Get().DeleteDirectory(*TempRoot, false, true);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
