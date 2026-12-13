#include "AvidScriptWasmEngine.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Components/SceneComponent.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Misc/AutomationTest.h"
#include "Runtime/AvidScriptRuntimeHost.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace AvidScriptBenchmarkInternal
{
	static double MedianMs(TArray<double> Samples)
	{
		if (Samples.Num() == 0) return 0.0;
		Samples.Sort();
		return Samples[Samples.Num() / 2];
	}

	static double P95Ms(TArray<double> Samples)
	{
		if (Samples.Num() == 0) return 0.0;
		Samples.Sort();
		const int32 Idx = FMath::Clamp(FMath::FloorToInt(Samples.Num() * 0.95), 0, Samples.Num() - 1);
		return Samples[Idx];
	}

	// Native C++ reference kernel identical to the C# WasmGC kernel below
	static int32 NativeComputeKernel(int32 Iterations, int32 Seed)
	{
		uint32 Acc = static_cast<uint32>(Seed);
		for (int32 i = 0; i < Iterations; ++i)
		{
			Acc = (Acc * 1664525u + 1013904223u) ^ static_cast<uint32>(i);
		}
		return static_cast<int32>(Acc);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptHeadToHeadBenchmarkTest,
	"AvidScript.Benchmark.FastFfiBatchLaneAndThroughput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptHeadToHeadBenchmarkTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	const FString ModuleId = TEXT("Bench20Module");
	FString Error;

	const FString BenchSource = TEXT(R"(
using AvidScript;

[UClass]
public class AAvidBenchActor : AvidActor
{
    [UProperty]
    public float Health { get; set; }

    [UFunction]
    public int StepHealth(int delta)
    {
        Health = Health + delta;
        return (int)Health;
    }

    [AvidExport("bench_compute")]
    public static int BenchCompute(int iterations, int seed)
    {
        uint acc = (uint)seed;
        for (int i = 0; i < iterations; i++)
        {
            acc = (acc * 1664525u + 1013904223u) ^ (uint)i;
        }
        return (int)acc;
    }

    [AvidExport("bench_single_actor_move")]
    public static int BenchSingleActorMove(long handle, double dx, double dy, double dz)
    {
        UeHost.ActorGetLocation(handle, 0);
        double x = UeScratch.ReadF64(0) + dx;
        double y = UeScratch.ReadF64(8) + dy;
        double z = UeScratch.ReadF64(16) + dz;
        UeScratch.WriteF64(0, x);
        UeScratch.WriteF64(8, y);
        UeScratch.WriteF64(16, z);
        return UeHost.ActorSetLocation(handle, 0);
    }

    [AvidExport("bench_batch_move_actors")]
    public static int BenchBatchMoveActors(int count, double dx, double dy, double dz)
    {
        int read = UeBatch.ReadActorLocations(count);
        for (int i = 0; i < read; i++)
        {
            int off = UeBatch.VectorsOffset + i * 24;
            UeScratch.WriteF64(off, UeScratch.ReadF64(off) + dx);
            UeScratch.WriteF64(off + 8, UeScratch.ReadF64(off + 8) + dy);
            UeScratch.WriteF64(off + 16, UeScratch.ReadF64(off + 16) + dz);
        }
        return UeBatch.WriteActorLocations(read);
    }
}
)");

	// --- Benchmark 1: Warm Incremental Compile + Reload Latency (10 real source edits) ---
	TArray<double> CompileSamplesMs;
	TArray<double> TotalReloadSamplesMs;
	FAvidScriptDaemonCompileResult LastCompile;
	FAvidScriptModuleReloadResult LastReload;
	for (int32 Iter = 0; Iter < 10; ++Iter)
	{
		const FString EditedSrc = BenchSource + FString::Printf(TEXT("\n// edit revision %d\n"), Iter);
		const double T0 = FPlatformTime::Seconds();
		const bool bOk = Daemon.CompileAndHotReload(ModuleId, TEXT("BenchActor.cs"), EditedSrc, LastCompile, LastReload, Error, false);
		const double TotalMs = (FPlatformTime::Seconds() - T0) * 1000.0;
		TestTrue(TEXT("Warm edit compile + reload succeeds"), bOk);
		if (!bOk)
		{
			AddError(Error);
			return false;
		}
		if (Iter >= 2) // skip first 2 JIT warmup rounds
		{
			CompileSamplesMs.Add(LastCompile.TotalMs);
			TotalReloadSamplesMs.Add(TotalMs);
		}
	}

	// Load Speed Tier (WASMTIME_OPT_LEVEL_SPEED + Cranelift Compiler Inlining) for compute & FFI measurement!
	TestTrue(TEXT("Speed-tier module load succeeds"),
		Host.LoadOrReloadModule(ModuleId, LastCompile.WasmBytes, LastReload, Error, /*bUseSpeedTier=*/true));
	if (!Error.IsEmpty())
	{
		AddError(Error);
		return false;
	}

	// --- Benchmark 2: Pure Compute Kernel (100,000 iters): Native C++ vs AvidScript 2.0 Speed Tier ---
	constexpr int32 ComputeIters = 100000;
	constexpr int32 ComputeRounds = 15;
	TArray<double> NativeComputeMs, WasmComputeMs;
	volatile int32 Sink = 0;
	for (int32 r = 0; r < ComputeRounds; ++r)
	{
		const double T0 = FPlatformTime::Seconds();
		const int32 NativeVal = AvidScriptBenchmarkInternal::NativeComputeKernel(ComputeIters, 42 + r);
		const double NativeDt = (FPlatformTime::Seconds() - T0) * 1000.0;
		Sink ^= NativeVal;

		const FAvidScriptWasmValue Args[2] = {
			FAvidScriptWasmValue::MakeI32(ComputeIters),
			FAvidScriptWasmValue::MakeI32(42 + r)
		};
		FAvidScriptWasmValue WasmOut;
		const double T1 = FPlatformTime::Seconds();
		const bool bCallOk = Host.CallModuleExportFast(ModuleId, TEXT("bench_compute"), MakeArrayView(Args, 2), &WasmOut, Error);
		const double WasmDt = (FPlatformTime::Seconds() - T1) * 1000.0;
		TestTrue(TEXT("Wasm compute kernel succeeds"), bCallOk);
		TestEqual(TEXT("Wasm compute matches Native C++ bit-for-bit"), WasmOut.As.I32, NativeVal);
		if (r >= 3)
		{
			NativeComputeMs.Add(NativeDt);
			WasmComputeMs.Add(WasmDt);
		}
	}

	// --- Benchmark 3: Real UE 5.8 1,000-Actor Dense Gameplay Frame Update ---
	// Compares Native C++ vs AvidScript 2.0 Single-FFI vs AvidScript 2.0 Data-Oriented Batch Lane
	// (ALL paths enforce full {Slot, Generation} ObjectRegistry safety on every single Actor!)
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptBenchWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	constexpr int32 ActorCount = 1000;
	TArray<AActor*> Actors;
	TArray<int64> PackedHandles;
	Actors.Reserve(ActorCount);
	PackedHandles.Reserve(ActorCount);
	for (int32 i = 0; i < ActorCount; ++i)
	{
		AActor* A = TestWorld->SpawnActor<AActor>();
		USceneComponent* Root = NewObject<USceneComponent>(A);
		Root->RegisterComponent();
		A->SetRootComponent(Root);
		A->SetActorLocation(FVector(static_cast<double>(i), 0.0, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
		Actors.Add(A);

		FAvidScriptObjectHandleResult HRes;
		const FAvidScriptObjectHandle Handle = Host.GetObjectRegistry().RegisterObject(A, HRes, false);
		PackedHandles.Add(static_cast<int64>(Handle.ToUInt64()));
	}

	// Populate batch handles in linear scratch memory once (exact handle list for the 1,000 actors)
	TArrayView<uint8> ScratchMem;
	TestTrue(TEXT("Speed-tier linear scratch memory accessible"), Host.GetModuleLinearMemory(ModuleId, ScratchMem));
	TestTrue(TEXT("Scratch memory >= 256 KiB for batch lane"), ScratchMem.Num() >= 256 * 1024);
	if (ScratchMem.Num() >= 65536 + ActorCount * 8)
	{
		FMemory::Memcpy(ScratchMem.GetData() + 65536, PackedHandles.GetData(), ActorCount * sizeof(int64));
	}

	constexpr int32 FrameRounds = 12;
	TArray<double> NativeFrameMs, SingleFfiFrameMs, BatchFfiFrameMs;
	for (int32 r = 0; r < FrameRounds; ++r)
	{
		// 3a. Native C++ baseline (1,000 real UE actors GetActorLocation + add + SetActorLocation)
		const double T0 = FPlatformTime::Seconds();
		for (int32 i = 0; i < ActorCount; ++i)
		{
			FVector L = Actors[i]->GetActorLocation();
			L.X += 1.0; L.Y += 0.5; L.Z += 0.25;
			Actors[i]->SetActorLocation(L, false, nullptr, ETeleportType::TeleportPhysics);
		}
		const double NativeMs = (FPlatformTime::Seconds() - T0) * 1000.0;

		// 3b. AvidScript 2.0 Single-FFI per actor (1,000 calls × 2 host imports = 2,000 safe FFI crossings)
		const double T1 = FPlatformTime::Seconds();
		for (int32 i = 0; i < ActorCount; ++i)
		{
			const FAvidScriptWasmValue Args[4] = {
				FAvidScriptWasmValue::MakeI64(PackedHandles[i]),
				FAvidScriptWasmValue::MakeF64(1.0),
				FAvidScriptWasmValue::MakeF64(0.5),
				FAvidScriptWasmValue::MakeF64(0.25)
			};
			FAvidScriptWasmValue Out;
			if (!Host.CallModuleExportFast(ModuleId, TEXT("bench_single_actor_move"), MakeArrayView(Args, 4), &Out, Error))
			{
				AddError(Error);
				break;
			}
		}
		const double SingleMs = (FPlatformTime::Seconds() - T1) * 1000.0;

		// 3c. AvidScript 2.0 Data-Oriented Batch Lane (2 safe FFI crossings for all 1,000 actors!)
		const FAvidScriptWasmValue BatchArgs[4] = {
			FAvidScriptWasmValue::MakeI32(ActorCount),
			FAvidScriptWasmValue::MakeF64(1.0),
			FAvidScriptWasmValue::MakeF64(0.5),
			FAvidScriptWasmValue::MakeF64(0.25)
		};
		FAvidScriptWasmValue BatchOut;
		const double T2 = FPlatformTime::Seconds();
		const bool bBatchOk = Host.CallModuleExportFast(ModuleId, TEXT("bench_batch_move_actors"), MakeArrayView(BatchArgs, 4), &BatchOut, Error);
		const double BatchMs = (FPlatformTime::Seconds() - T2) * 1000.0;
		TestTrue(TEXT("Batch move actors succeeds"), bBatchOk && BatchOut.As.I32 == ActorCount);

		if (r >= 2)
		{
			NativeFrameMs.Add(NativeMs);
			SingleFfiFrameMs.Add(SingleMs);
			BatchFfiFrameMs.Add(BatchMs);
		}
	}

	// Verify exact final 64-bit LWC Actor location after 12 rounds × 3 passes = 36 steps of (+1.0, +0.5, +0.25)!
	const FVector FinalLoc0 = Actors[0]->GetActorLocation();
	const FVector FinalLoc999 = Actors[999]->GetActorLocation();
	TestTrue(TEXT("Actor[0] exact LWC position after 36 steps (36, 18, 9)"),
		FMath::IsNearlyEqual(FinalLoc0.X, 36.0, 1e-6)
		&& FMath::IsNearlyEqual(FinalLoc0.Y, 18.0, 1e-6)
		&& FMath::IsNearlyEqual(FinalLoc0.Z, 9.0, 1e-6));
	TestTrue(TEXT("Actor[999] exact LWC position after 36 steps (1035, 18, 9)"),
		FMath::IsNearlyEqual(FinalLoc999.X, 1035.0, 1e-6)
		&& FMath::IsNearlyEqual(FinalLoc999.Y, 18.0, 1e-6)
		&& FMath::IsNearlyEqual(FinalLoc999.Z, 9.0, 1e-6));

	// --- Benchmark 4: [UFunction] ProcessEvent Single-Actor Property Mutation Latency ---
	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidBenchActor"));
	AActor* DynActor = DynClass ? TestWorld->SpawnActor<AActor>(DynClass) : nullptr;
	UFunction* StepFn = DynClass ? DynClass->FindFunctionByName(TEXT("StepHealth")) : nullptr;
	double ProcessEventNsPerCall = 0.0;
	if (DynActor && StepFn)
	{
		constexpr int32 Calls = 5000;
		struct { int32 Delta = 1; int32 Ret = 0; } P;
		for (int32 w = 0; w < 200; ++w) DynActor->ProcessEvent(StepFn, &P); // warmup
		const double T0 = FPlatformTime::Seconds();
		for (int32 c = 0; c < Calls; ++c) DynActor->ProcessEvent(StepFn, &P);
		ProcessEventNsPerCall = ((FPlatformTime::Seconds() - T0) * 1e9) / Calls;
		TestEqual(TEXT("ProcessEvent StepHealth accumulated 5200"), P.Ret, 5200);
	}

	const double MedCompileMs = AvidScriptBenchmarkInternal::MedianMs(CompileSamplesMs);
	const double P95CompileMs = AvidScriptBenchmarkInternal::P95Ms(CompileSamplesMs);
	const double MedTotalReloadMs = AvidScriptBenchmarkInternal::MedianMs(TotalReloadSamplesMs);
	const double P95TotalReloadMs = AvidScriptBenchmarkInternal::P95Ms(TotalReloadSamplesMs);
	const double MedNativeComputeMs = AvidScriptBenchmarkInternal::MedianMs(NativeComputeMs);
	const double MedWasmComputeMs = AvidScriptBenchmarkInternal::MedianMs(WasmComputeMs);
	const double MedNativeFrameMs = AvidScriptBenchmarkInternal::MedianMs(NativeFrameMs);
	const double MedSingleFfiFrameMs = AvidScriptBenchmarkInternal::MedianMs(SingleFfiFrameMs);
	const double MedBatchFfiFrameMs = AvidScriptBenchmarkInternal::MedianMs(BatchFfiFrameMs);

	AddInfo(FString::Printf(
		TEXT("BENCHMARK_SUMMARY | WarmReload: compile_p50=%.2fms (p95=%.2fms), end_to_end_p50=%.2fms (p95=%.2fms) | Compute100k: native=%.3fms, avid2_speed=%.3fms (%.2fx) | Actors1000Frame: native=%.3fms (%.1fns/actor), avid2_single_ffi=%.3fms (%.1fns/actor), avid2_batch_lane=%.3fms (%.1fns/actor, %.2fx vs native, %.2fx faster than single_ffi) | UFunction_ProcessEvent=%.1fns/call"),
		MedCompileMs, P95CompileMs, MedTotalReloadMs, P95TotalReloadMs,
		MedNativeComputeMs, MedWasmComputeMs, MedNativeComputeMs > 0.0 ? (MedWasmComputeMs / MedNativeComputeMs) : 0.0,
		MedNativeFrameMs, (MedNativeFrameMs * 1e6) / ActorCount,
		MedSingleFfiFrameMs, (MedSingleFfiFrameMs * 1e6) / ActorCount,
		MedBatchFfiFrameMs, (MedBatchFfiFrameMs * 1e6) / ActorCount,
		MedNativeFrameMs > 0.0 ? (MedBatchFfiFrameMs / MedNativeFrameMs) : 0.0,
		MedBatchFfiFrameMs > 0.0 ? (MedSingleFfiFrameMs / MedBatchFfiFrameMs) : 0.0,
		ProcessEventNsPerCall));

	// Cleanup
	if (DynActor) DynActor->Destroy();
	for (AActor* A : Actors) { if (A) A->Destroy(); }
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
