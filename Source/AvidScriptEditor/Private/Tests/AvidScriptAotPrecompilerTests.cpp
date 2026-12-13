#include "AvidScriptAotPrecompiler.h"
#include "AvidScriptWasmEngine.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Components/SceneComponent.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Runtime/AvidScriptRuntimeHost.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptCrossArchAotTest,
	"AvidScript.Aot.CrossArchPrecompileAndZeroJitRun",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptCrossArchAotTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	const FString ModuleId = TEXT("AotZeroJitTestModule");
	FString Error;

	// Full AvidScript 2.0 workload: WasmGC List<int> + nested try/catch/finally + async Task<int> + 64-bit LWC FVector + [UClass]
	const FString SourceCode = TEXT(R"(
using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using AvidScript;

[UClass]
public class AAvidAotActor : AvidActor
{
    [UProperty]
    public int Score { get; set; }

    private async Task<int> ComputeAsyncBonus(int n)
    {
        var items = new List<int>();
        for (int i = 1; i <= n; i++) items.Add(i * 10);
        int sum = 0;
        try
        {
            await Task.DelayTicks(1);
            for (int i = 0; i < items.Count; i++) sum += items[i];
            if (n > 0) throw new InvalidOperationException("bonus");
        }
        catch (InvalidOperationException)
        {
            sum += 7;
        }
        finally
        {
            sum += 3;
        }
        return sum;
    }

    [UFunction]
    public int RunWorkload(int n)
    {
        var loc = GetActorLocation();
        SetActorLocation(new FVector(loc.X + 1000000.25, loc.Y + 250.5, loc.Z + 12.75));
        int acc = 0;
        var t = ComputeAsyncBonus(n);
        t.GetAwaiter().OnCompleted(() => { acc = t.Result; });
        while (!t.IsCompleted) AvidScheduler.PumpTick();
        Score = Score + acc;
        return Score;
    }
}
)");

	// Step 1: Compile C# -> WasmGC binary via warm daemon
	FAvidScriptDaemonCompileResult CompileRes;
	TestTrue(TEXT("AOT source compiles to WasmGC"), Daemon.CompileSource(TEXT("AotActor.cs"), SourceCode, CompileRes, Error));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	FString DynamicTypesMetaJson;
	TestTrue(TEXT("Extracted avidscript2.dynamic_types metadata"),
		FAvidScriptWasmEngine::ExtractCustomSectionUtf8(CompileRes.WasmBytes, TEXT("avidscript2.dynamic_types"), DynamicTypesMetaJson));

	// Step 2: Cross-compile the EXACT SAME WasmGC + Wasm Exceptions binary to ALL 4 Shipping AOT targets!
	FAvidScriptAotArtifact WinBaseline, WinV3, AndroidArm64, IosArm64;
	TestTrue(TEXT("AOT precompile Win64Baseline (universal x86-64, zero AVX2)"),
		FAvidScriptAotPrecompiler::Precompile(CompileRes.WasmBytes, EAvidScriptAotTarget::Win64Baseline, WinBaseline, Error));
	if (!Error.IsEmpty()) { AddError(FString::Printf(TEXT("Win64Baseline error: %s"), *Error)); return false; }

	TestTrue(TEXT("AOT precompile Win64X86_64_v3 (AVX2/BMI/FMA)"),
		FAvidScriptAotPrecompiler::Precompile(CompileRes.WasmBytes, EAvidScriptAotTarget::Win64X86_64_v3, WinV3, Error));
	if (!Error.IsEmpty()) { AddError(FString::Printf(TEXT("Win64X86_64_v3 error: %s"), *Error)); return false; }

	TestTrue(TEXT("AOT cross-precompile AndroidArm64 (aarch64-linux-android)"),
		FAvidScriptAotPrecompiler::Precompile(CompileRes.WasmBytes, EAvidScriptAotTarget::AndroidArm64, AndroidArm64, Error));
	if (!Error.IsEmpty()) { AddError(FString::Printf(TEXT("AndroidArm64 error: %s"), *Error)); return false; }

	TestTrue(TEXT("AOT cross-precompile IosArm64 (aarch64-apple-ios, zero-JIT App Store)"),
		FAvidScriptAotPrecompiler::Precompile(CompileRes.WasmBytes, EAvidScriptAotTarget::IosArm64, IosArm64, Error));
	if (!Error.IsEmpty()) { AddError(FString::Printf(TEXT("IosArm64 error: %s"), *Error)); return false; }

	// Verify all 4 artifacts have valid Wasmtime ELF container magic (\x7FELF) and distinct cross-arch outputs
	auto HasElfMagic = [](const TArray<uint8>& B) -> bool
	{
		return B.Num() > 64 && B[0] == 0x7F && B[1] == 'E' && B[2] == 'L' && B[3] == 'F';
	};
	TestTrue(TEXT("Win64Baseline .cwasm has valid Wasmtime ELF image"), HasElfMagic(WinBaseline.PrecompiledBytes));
	TestTrue(TEXT("Win64X86_64_v3 .cwasm has valid Wasmtime ELF image"), HasElfMagic(WinV3.PrecompiledBytes));
	TestTrue(TEXT("AndroidArm64 .cwasm has valid Wasmtime ELF image"), HasElfMagic(AndroidArm64.PrecompiledBytes));
	TestTrue(TEXT("IosArm64 .cwasm has valid Wasmtime ELF image"), HasElfMagic(IosArm64.PrecompiledBytes));
	TestTrue(TEXT("ARM64 Android artifact differs from Win64 x86-64 artifact"), AndroidArm64.ArtifactSha256 != WinBaseline.ArtifactSha256);
	TestTrue(TEXT("ARM64 iOS artifact differs from Win64 x86-64 artifact"), IosArm64.ArtifactSha256 != WinBaseline.ArtifactSha256);

	// Step 3: Verify Architecture Safety — loading iOS ARM64 .cwasm on Win64 host MUST fail closed!
	FAvidScriptModuleReloadResult BadReload;
	FString RejectErr;
	TestFalse(TEXT("Win64 host fail-closed rejects iOS ARM64 .cwasm"),
		Host.LoadPrecompiledModule(TEXT("BadIosOnWin64"), IosArm64.PrecompiledBytes, DynamicTypesMetaJson, EAvidScriptAotTarget::Win64Baseline, BadReload, RejectErr));

	// Step 4: Load Win64Baseline .cwasm via ZERO-JIT Deserialization and execute full workload in live UE 5.8 UWorld!
	FAvidScriptModuleReloadResult AotReload;
	TestTrue(TEXT("Zero-JIT Win64Baseline .cwasm loads cleanly into UE RuntimeHost"),
		Host.LoadPrecompiledModule(ModuleId, WinBaseline.PrecompiledBytes, DynamicTypesMetaJson, EAvidScriptAotTarget::Win64Baseline, AotReload, Error));
	if (!Error.IsEmpty())
	{
		AddError(FString::Printf(TEXT("LoadPrecompiledModule error: %s"), *Error));
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptAotWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidAotActor"));
	TestNotNull(TEXT("Dynamic UClass AAvidAotActor registered from AOT metadata"), DynClass);
	AActor* Actor = DynClass ? TestWorld->SpawnActor<AActor>(DynClass) : nullptr;
	TestNotNull(TEXT("AAvidAotActor spawned"), Actor);
	if (Actor && DynClass)
	{
		USceneComponent* Root = NewObject<USceneComponent>(Actor);
		Root->RegisterComponent();
		Actor->SetRootComponent(Root);
		Actor->SetActorLocation(FVector(5.0, 10.0, 20.0));

		if (FIntProperty* ScoreProp = CastField<FIntProperty>(DynClass->FindPropertyByName(TEXT("Score"))))
		{
			ScoreProp->SetPropertyValue_InContainer(Actor, 100);
		}

		// n=4 -> List sums 10+20+30+40=100, catch +7, finally +3 = 110; Score = 100 + 110 = 210!
		if (UFunction* RunFn = DynClass->FindFunctionByName(TEXT("RunWorkload")))
		{
			struct { int32 N = 4; int32 Ret = 0; } P;
			Actor->ProcessEvent(RunFn, &P);
			TestEqual(TEXT("Zero-JIT AOT WasmGC+Exceptions+Async returns exact 210"), P.Ret, 210);
		}

		const FVector Loc = Actor->GetActorLocation();
		TestTrue(TEXT("Zero-JIT AOT preserves 64-bit LWC double precision (1000005.25, 260.5, 32.75)"),
			FMath::IsNearlyEqual(Loc.X, 1000005.25, 1e-6)
			&& FMath::IsNearlyEqual(Loc.Y, 260.5, 1e-6)
			&& FMath::IsNearlyEqual(Loc.Z, 32.75, 1e-6));
	}

	AddInfo(FString::Printf(
		TEXT("AOT_SUMMARY | Win64Baseline=%dB (%.1fms) | Win64v3=%dB (%.1fms) | AndroidArm64=%dB (%.1fms) | IosArm64=%dB (%.1fms) | ZeroJitDeserializeAndBind=%.2fms"),
		WinBaseline.PrecompiledBytes.Num(), WinBaseline.PrecompileMs,
		WinV3.PrecompiledBytes.Num(), WinV3.PrecompileMs,
		AndroidArm64.PrecompiledBytes.Num(), AndroidArm64.PrecompileMs,
		IosArm64.PrecompiledBytes.Num(), IosArm64.PrecompileMs,
		AotReload.LoadAndInstantiateMs));

	// Cleanup
	if (Actor) Actor->Destroy();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
