#include "Tests/AvidScriptPuertsBenchBridge.h"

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

#if AVIDSCRIPT_WITH_PUERTS_BENCH
#include "JSLogger.h"
#include "JSModuleLoader.h"
#include "JsEnv.h"
#endif

#if WITH_DEV_AUTOMATION_TESTS

namespace AvidScriptHeadToHeadInternal
{
	static double MedianOf(TArray<double> Values)
	{
		if (Values.Num() == 0) return 0.0;
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	static int32 NativeLcgCompute(int32 Iterations, int32 Seed)
	{
		uint32 Acc = static_cast<uint32>(Seed);
		for (int32 i = 0; i < Iterations; ++i)
		{
			Acc = (Acc * 1664525u + 1013904223u) ^ static_cast<uint32>(i);
		}
		return static_cast<int32>(Acc);
	}

#if AVIDSCRIPT_WITH_PUERTS_BENCH
	class FInMemoryBenchJsLoader : public PUERTS_NAMESPACE::DefaultJSModuleLoader
	{
	public:
		FInMemoryBenchJsLoader(const FString& InScriptRoot, const FString& InVirtualModuleName, const FString& InJsSource)
			: PUERTS_NAMESPACE::DefaultJSModuleLoader(InScriptRoot)
			, VirtualModuleName(InVirtualModuleName)
			, JsSource(InJsSource)
		{
		}

		virtual bool Search(const FString& RequiredDir, const FString& RequiredModule, FString& Path, FString& AbsolutePath) override
		{
			if (RequiredModule == VirtualModuleName || RequiredModule == VirtualModuleName + TEXT(".js"))
			{
				Path = TEXT("__in_memory__/avid_puerts_h2h_bench.js");
				AbsolutePath = Path;
				return true;
			}
			return PUERTS_NAMESPACE::DefaultJSModuleLoader::Search(RequiredDir, RequiredModule, Path, AbsolutePath);
		}

		virtual bool Load(const FString& Path, TArray<uint8>& Content) override
		{
			if (Path == TEXT("__in_memory__/avid_puerts_h2h_bench.js"))
			{
				FTCHARToUTF8 Utf8(*JsSource);
				Content.SetNumUninitialized(Utf8.Length());
				if (Utf8.Length() > 0)
				{
					FMemory::Memcpy(Content.GetData(), Utf8.Get(), Utf8.Length());
				}
				return true;
			}
			return PUERTS_NAMESPACE::DefaultJSModuleLoader::Load(Path, Content);
		}

	private:
		FString VirtualModuleName;
		FString JsSource;
	};
#endif
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptHeadToHeadPuertsTest,
	"AvidScript.Benchmark.HeadToHeadVsPuertsAndNative",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptHeadToHeadPuertsTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	const FString ModuleId = TEXT("HeadToHeadPuerts21Module");
	Host.UnloadModule(ModuleId);
	FString Error;

	// --- Step 1: Compile AvidScript 2.1 benchmark module (Speed Tier + Direct Raw FFI + UeBatch) ---
	const FString AvidBenchCs = TEXT(R"(
using AvidScript;

[UClass]
public class AAvidH2HPropActor : AvidActor
{
    [UProperty]
    public float Health { get; set; }

    [AvidExport("h2h_compute")]
    public static int H2HCompute(int iterations, int seed)
    {
        uint acc = (uint)seed;
        for (int i = 0; i < iterations; i++)
        {
            acc = (acc * 1664525u + 1013904223u) ^ (uint)i;
        }
        return (int)acc;
    }

    [AvidExport("h2h_prop_loop")]
    public static float H2HPropLoop(long handle, int iters)
    {
        float last = 0.0f;
        for (int i = 0; i < iters; i++)
        {
            float h = UeHost.PropGetF32(handle, 0);
            UeHost.PropSetF32(handle, 0, h + 1.0f);
            last = h;
        }
        return last;
    }

    [AvidExport("h2h_single_loc_loop")]
    public static double H2HSingleLocLoop(long handle, int iters)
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

    [AvidExport("h2h_single_frame_1000")]
    public static int H2HSingleFrame1000(int count, double dx, double dy, double dz)
    {
        for (int i = 0; i < count; i++)
        {
            long h = UeScratch.ReadI64(UeBatch.HandlesOffset + (i << 3));
            UeHost.ActorAddOffsetXYZ(h, dx, dy, dz);
        }
        return count;
    }

    [AvidExport("h2h_batch_frame_1000")]
    public static int H2HBatchFrame1000(int count, double dx, double dy, double dz)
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

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	if (!TestTrue(TEXT("Compile AvidScript 2.1 H2H module"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("H2HBench.cs"), AvidBenchCs, CompileRes, ReloadRes, Error)))
	{
		AddError(Error);
		return false;
	}
	if (!TestTrue(TEXT("Load AvidScript 2.1 H2H module in Speed Tier"),
			Host.LoadOrReloadModule(ModuleId, CompileRes.WasmBytes, ReloadRes, Error, /*bUseSpeedTier=*/true)))
	{
		AddError(Error);
		return false;
	}

	// --- Step 2: Setup shared UE 5.8 UWorld + 1,000 real AActors + shared Bridge UObject ---
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidH2HPuertsWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	constexpr int32 ActorCount = 1000;
	constexpr int32 ComputeIters = 100000;
	constexpr int32 ComputeRounds = 15;
	constexpr int32 PropIters = 50000;
	constexpr int32 SingleLocIters = 10000;
	constexpr int32 FrameRounds = 12;

	UAvidScriptPuertsBenchBridge* Bridge = NewObject<UAvidScriptPuertsBenchBridge>(TestWorld);
	Bridge->AddToRoot();
	Bridge->BenchActors.Reserve(ActorCount);

	TArray<int64> PackedHandles;
	PackedHandles.Reserve(ActorCount);
	for (int32 i = 0; i < ActorCount; ++i)
	{
		AActor* A = TestWorld->SpawnActor<AActor>();
		USceneComponent* Root = NewObject<USceneComponent>(A);
		Root->SetMobility(EComponentMobility::Movable);
		Root->RegisterComponent();
		A->SetRootComponent(Root);
		A->SetActorLocation(FVector(static_cast<double>(i), 0.0, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
		Bridge->BenchActors.Add(A);

		FAvidScriptObjectHandleResult HRes;
		PackedHandles.Add(static_cast<int64>(Host.GetObjectRegistry().RegisterObject(A, HRes, false).ToUInt64()));
	}

	// Copy exact 1,000 actor handles into AvidScript linear scratch memory once
	TArrayView<uint8> ScratchMem;
	TestTrue(TEXT("Linear scratch accessible"), Host.GetModuleLinearMemory(ModuleId, ScratchMem));
	if (ScratchMem.Num() >= 65536 + ActorCount * 8)
	{
		FMemory::Memcpy(ScratchMem.GetData() + 65536, PackedHandles.GetData(), ActorCount * sizeof(int64));
	}

	// Spawn a dynamic AAvidH2HPropActor for AvidScript UPROPERTY benchmark (same float Health layout!)
	UAvidScriptDynamicClass* PropCls = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidH2HPropActor"));
	AActor* PropActor = PropCls ? TestWorld->SpawnActor<AActor>(PropCls) : nullptr;
	TestNotNull(TEXT("AAvidH2HPropActor spawned"), PropActor);
	FAvidScriptObjectHandleResult PropHRes;
	const uint64 PropActorHandle = PropActor ? Host.GetObjectRegistry().RegisterObject(PropActor, PropHRes, false).ToUInt64() : 0;

	// --- Step 3: Measure Native UE 5.8 C++ & AvidScript 2.1 on all 4 identical workloads ---
	// 3.1 Pure Compute LCG (100k iters, 12 measured rounds after 3 warmup)
	TArray<double> NativeComputeSamples, AvidComputeSamples;
	int32 ExpectedComputeFinal = 0;
	for (int32 r = 0; r < ComputeRounds; ++r)
	{
		const int32 Seed = 42 + r;
		const double T0 = FPlatformTime::Seconds();
		const int32 NativeVal = AvidScriptHeadToHeadInternal::NativeLcgCompute(ComputeIters, Seed);
		const double NativeMs = (FPlatformTime::Seconds() - T0) * 1000.0;

		const FAvidScriptWasmValue Args[2] = { FAvidScriptWasmValue::MakeI32(ComputeIters), FAvidScriptWasmValue::MakeI32(Seed) };
		FAvidScriptWasmValue Out;
		const double T1 = FPlatformTime::Seconds();
		TestTrue(TEXT("Avid compute succeeds"), Host.CallModuleExportFast(ModuleId, TEXT("h2h_compute"), MakeArrayView(Args, 2), &Out, Error));
		const double AvidMs = (FPlatformTime::Seconds() - T1) * 1000.0;
		TestEqual(TEXT("Avid compute matches Native bit-for-bit"), Out.As.I32, NativeVal);
		ExpectedComputeFinal = NativeVal;

		if (r >= 3)
		{
			NativeComputeSamples.Add(NativeMs);
			AvidComputeSamples.Add(AvidMs);
		}
	}
	const double NativeComputeMs = AvidScriptHeadToHeadInternal::MedianOf(NativeComputeSamples);
	const double AvidComputeMs = AvidScriptHeadToHeadInternal::MedianOf(AvidComputeSamples);

	// 3.2 Single UPROPERTY Get+Set (50k pairs = 100k ops, after 1k warmup)
	volatile float NativePropSink = 0.0f;
	Bridge->Health = 0.0f;
	for (int32 w = 0; w < 1000; ++w) Bridge->Health = Bridge->Health + 1.0f;
	const double TPropNat0 = FPlatformTime::Seconds();
	for (int32 i = 0; i < PropIters; ++i)
	{
		const float H = Bridge->Health;
		Bridge->Health = H + 1.0f;
		NativePropSink = H;
	}
	const double NativePropPairNs = ((FPlatformTime::Seconds() - TPropNat0) * 1e9) / PropIters;

	{
		const FAvidScriptWasmValue Warm[2] = { FAvidScriptWasmValue::MakeI64(static_cast<int64>(PropActorHandle)), FAvidScriptWasmValue::MakeI32(1000) };
		const FAvidScriptWasmValue Run[2] = { FAvidScriptWasmValue::MakeI64(static_cast<int64>(PropActorHandle)), FAvidScriptWasmValue::MakeI32(PropIters) };
		FAvidScriptWasmValue Out;
		TestTrue(TEXT("Avid prop warmup"), Host.CallModuleExportFast(ModuleId, TEXT("h2h_prop_loop"), MakeArrayView(Warm, 2), &Out, Error));
		const double T0 = FPlatformTime::Seconds();
		TestTrue(TEXT("Avid prop measured"), Host.CallModuleExportFast(ModuleId, TEXT("h2h_prop_loop"), MakeArrayView(Run, 2), &Out, Error));
		const double AvidPropPairNs = ((FPlatformTime::Seconds() - T0) * 1e9) / PropIters;

		// 3.3 Single-Actor 64-bit LWC Location Get+Set (10k pairs, after 500 warmup)
		AActor* SingleActor = Bridge->BenchActors[0];
		SingleActor->SetActorLocation(FVector::ZeroVector, false, nullptr, ETeleportType::TeleportPhysics);
		for (int32 w = 0; w < 500; ++w)
		{
			const double X = SingleActor->GetActorLocation().X;
			SingleActor->SetActorLocation(FVector(X + 1.0, 2.0, 3.0), false, nullptr, ETeleportType::TeleportPhysics);
		}
		const double TLocNat0 = FPlatformTime::Seconds();
		for (int32 i = 0; i < SingleLocIters; ++i)
		{
			const double X = SingleActor->GetActorLocation().X;
			SingleActor->SetActorLocation(FVector(X + 1.0, 2.0, 3.0), false, nullptr, ETeleportType::TeleportPhysics);
		}
		const double NativeSingleLocPairNs = ((FPlatformTime::Seconds() - TLocNat0) * 1e9) / SingleLocIters;

		SingleActor->SetActorLocation(FVector::ZeroVector, false, nullptr, ETeleportType::TeleportPhysics);
		const FAvidScriptWasmValue LocWarm[2] = { FAvidScriptWasmValue::MakeI64(PackedHandles[0]), FAvidScriptWasmValue::MakeI32(500) };
		const FAvidScriptWasmValue LocRun[2] = { FAvidScriptWasmValue::MakeI64(PackedHandles[0]), FAvidScriptWasmValue::MakeI32(SingleLocIters) };
		TestTrue(TEXT("Avid single loc warmup"), Host.CallModuleExportFast(ModuleId, TEXT("h2h_single_loc_loop"), MakeArrayView(LocWarm, 2), &Out, Error));
		const double TLocAvid0 = FPlatformTime::Seconds();
		TestTrue(TEXT("Avid single loc measured"), Host.CallModuleExportFast(ModuleId, TEXT("h2h_single_loc_loop"), MakeArrayView(LocRun, 2), &Out, Error));
		const double AvidSingleLocPairNs = ((FPlatformTime::Seconds() - TLocAvid0) * 1e9) / SingleLocIters;
		TestTrue(TEXT("Avid single loc moved Actor[0] to X == 10500"), FMath::IsNearlyEqual(SingleActor->GetActorLocation().X, 10500.0, 1e-4));

		// Reset Actor[0] to (0,0,0) before 1,000-Actor frame test
		SingleActor->SetActorLocation(FVector::ZeroVector, false, nullptr, ETeleportType::TeleportPhysics);

		// 3.4 1,000 Real UE 5.8 Actors Frame Update (10 measured frames after 2 warmup frames)
		TArray<double> NativeFrameSamples, AvidSingleFrameSamples, AvidBatchFrameSamples;
		for (int32 r = 0; r < FrameRounds; ++r)
		{
			const double TN0 = FPlatformTime::Seconds();
			for (int32 i = 0; i < ActorCount; ++i)
			{
				FVector L = Bridge->BenchActors[i]->GetActorLocation();
				L.X += 1.0; L.Y += 0.5; L.Z += 0.25;
				Bridge->BenchActors[i]->SetActorLocation(L, false, nullptr, ETeleportType::TeleportPhysics);
			}
			const double NatMs = (FPlatformTime::Seconds() - TN0) * 1000.0;

			const FAvidScriptWasmValue FArgs[4] = {
				FAvidScriptWasmValue::MakeI32(ActorCount),
				FAvidScriptWasmValue::MakeF64(1.0),
				FAvidScriptWasmValue::MakeF64(0.5),
				FAvidScriptWasmValue::MakeF64(0.25)
			};
			const double TS0 = FPlatformTime::Seconds();
			TestTrue(TEXT("Avid single-FFI 1000-actor frame succeeds"),
				Host.CallModuleExportFast(ModuleId, TEXT("h2h_single_frame_1000"), MakeArrayView(FArgs, 4), &Out, Error));
			const double AvidSingleMs = (FPlatformTime::Seconds() - TS0) * 1000.0;

			const double TB0 = FPlatformTime::Seconds();
			TestTrue(TEXT("Avid batch 1000-actor frame succeeds"),
				Host.CallModuleExportFast(ModuleId, TEXT("h2h_batch_frame_1000"), MakeArrayView(FArgs, 4), &Out, Error));
			const double AvidBatchMs = (FPlatformTime::Seconds() - TB0) * 1000.0;

			if (r >= 2)
			{
				NativeFrameSamples.Add(NatMs);
				AvidSingleFrameSamples.Add(AvidSingleMs);
				AvidBatchFrameSamples.Add(AvidBatchMs);
			}
		}
		const double NativeFrameMs = AvidScriptHeadToHeadInternal::MedianOf(NativeFrameSamples);
		const double AvidSingleFrameMs = AvidScriptHeadToHeadInternal::MedianOf(AvidSingleFrameSamples);
		const double AvidBatchFrameMs = AvidScriptHeadToHeadInternal::MedianOf(AvidBatchFrameSamples);

		// --- Step 4: Run Tencent Puerts V8 in the EXACT SAME UE 5.8 process & UWorld on the EXACT SAME 1,000 Actors! ---
#if AVIDSCRIPT_WITH_PUERTS_BENCH
		// Reset Actors[0..999] to clean baseline for Puerts run
		for (int32 i = 0; i < ActorCount; ++i)
		{
			Bridge->BenchActors[i]->SetActorLocation(FVector(static_cast<double>(i), 0.0, 0.0), false, nullptr, ETeleportType::TeleportPhysics);
		}
		Bridge->Health = 0.0f;

		const FString PuertsBenchJs = TEXT(R"JS(
const puerts = require('puerts');
const UE = require('ue');
const bridge = puerts.argv.getByName('Bridge');

function median(arr) {
    arr.sort((a, b) => a - b);
    return arr[Math.floor(arr.length / 2)];
}

function lcgCompute(iterations, seed) {
    let acc = seed >>> 0;
    for (let i = 0; i < iterations; i++) {
        acc = (Math.imul(acc, 1664525) + 1013904223) >>> 0;
        acc = (acc ^ i) >>> 0;
    }
    return acc | 0;
}

try {
    // Cache JS actor references outside all timed loops so Puerts is NOT penalized for TArray::Get(i)!
    const actors = [];
    const actorCount = bridge.BenchActors.Num();
    for (let i = 0; i < actorCount; i++) {
        actors.push(bridge.BenchActors.Get(i));
    }

    // 1. Pure Compute LCG (100k iters, 12 measured rounds after 3 warmup)
    const computeSamples = [];
    let lastCompute = 0;
    for (let r = 0; r < 15; r++) {
        const t0 = bridge.NowMs();
        lastCompute = lcgCompute(100000, 42 + r);
        const dt = bridge.NowMs() - t0;
        if (r >= 3) computeSamples.push(dt);
    }
    bridge.PuertsComputeMs = median(computeSamples);
    bridge.PuertsComputeResult = lastCompute;

    // 2. Single UPROPERTY Get+Set (50k pairs = 100k ops, after 1k warmup)
    bridge.Health = 0.0;
    for (let w = 0; w < 1000; w++) {
        bridge.Health = bridge.Health + 1.0;
    }
    const tProp0 = bridge.NowMs();
    for (let i = 0; i < 50000; i++) {
        const h = bridge.Health;
        bridge.Health = h + 1.0;
    }
    bridge.PuertsPropPairNs = ((bridge.NowMs() - tProp0) * 1e6) / 50000.0;

    // 3a. Single-Actor 64-bit LWC Location Get+Set via STANDARD UE Reflection (K2_GetActorLocation / K2_SetActorLocation)
    const a0 = actors[0];
    const hitRef = puerts.$ref(undefined);
    for (let w = 0; w < 500; w++) {
        const loc = a0.K2_GetActorLocation();
        loc.X += 1.0; loc.Y = 2.0; loc.Z = 3.0;
        a0.K2_SetActorLocation(loc, false, hitRef, true);
    }
    const tStdLoc0 = bridge.NowMs();
    for (let i = 0; i < 10000; i++) {
        const loc = a0.K2_GetActorLocation();
        loc.X += 1.0; loc.Y = 2.0; loc.Z = 3.0;
        a0.K2_SetActorLocation(loc, false, hitRef, true);
    }
    bridge.PuertsStdLocPairNs = ((bridge.NowMs() - tStdLoc0) * 1e6) / 10000.0;

    // 3b. Single-Actor 64-bit LWC Location Get+Set via SCALAR FastCall UFUNCTION (apples-to-apples scalar signature!)
    for (let w = 0; w < 500; w++) {
        const x = bridge.GetActorLocX(a0);
        bridge.SetActorLocXYZ(a0, x + 1.0, 2.0, 3.0);
    }
    const tScaLoc0 = bridge.NowMs();
    for (let i = 0; i < 10000; i++) {
        const x = bridge.GetActorLocX(a0);
        bridge.SetActorLocXYZ(a0, x + 1.0, 2.0, 3.0);
    }
    bridge.PuertsScalarLocPairNs = ((bridge.NowMs() - tScaLoc0) * 1e6) / 10000.0;

    // 4a. 1,000 Real UE Actors Frame Update via STANDARD K2_GetActorLocation / K2_SetActorLocation
    const stdFrameSamples = [];
    for (let r = 0; r < 12; r++) {
        const t0 = bridge.NowMs();
        for (let i = 0; i < actorCount; i++) {
            const act = actors[i];
            const loc = act.K2_GetActorLocation();
            loc.X += 1.0; loc.Y += 0.5; loc.Z += 0.25;
            act.K2_SetActorLocation(loc, false, hitRef, true);
        }
        const dt = bridge.NowMs() - t0;
        if (r >= 2) stdFrameSamples.push(dt);
    }
    bridge.PuertsActors1000StdFrameMs = median(stdFrameSamples);

    // 4b. 1,000 Real UE Actors Frame Update via SCALAR FastCall AddActorOffsetXYZ
    const scalarFrameSamples = [];
    for (let r = 0; r < 12; r++) {
        const t0 = bridge.NowMs();
        for (let i = 0; i < actorCount; i++) {
            bridge.AddActorOffsetXYZ(actors[i], 1.0, 0.5, 0.25);
        }
        const dt = bridge.NowMs() - t0;
        if (r >= 2) scalarFrameSamples.push(dt);
    }
    bridge.PuertsActors1000ScalarFrameMs = median(scalarFrameSamples);

    bridge.bPuertsCompleted = true;
} catch (err) {
    bridge.PuertsError = String(err && err.stack ? err.stack : err);
    bridge.bPuertsCompleted = false;
}
)JS");

		{
			auto Loader = std::make_shared<AvidScriptHeadToHeadInternal::FInMemoryBenchJsLoader>(
				TEXT("JavaScript"), TEXT("AvidPuertsH2HBench"), PuertsBenchJs);
			auto Logger = std::make_shared<PUERTS_NAMESPACE::FDefaultLogger>();
			TUniquePtr<PUERTS_NAMESPACE::FJsEnv> JsEnv = MakeUnique<PUERTS_NAMESPACE::FJsEnv>(Loader, Logger, -1);

			TArray<TPair<FString, UObject*>> JsArgs;
			JsArgs.Add(TPair<FString, UObject*>(TEXT("Bridge"), Bridge));
			JsEnv->Start(TEXT("AvidPuertsH2HBench"), JsArgs);
			JsEnv.Reset(); // Cleanly destroy V8 isolate BEFORE tearing down TestWorld!
		}

		if (!TestTrue(FString::Printf(TEXT("Puerts V8 same-process benchmark completed cleanly (err=%s)"), *Bridge->PuertsError),
				Bridge->bPuertsCompleted))
		{
			AddError(Bridge->PuertsError);
		}
		TestEqual(TEXT("Puerts V8 LCG compute matches Native & AvidScript bit-for-bit"), Bridge->PuertsComputeResult, ExpectedComputeFinal);
		TestTrue(TEXT("Puerts V8 UPROPERTY Health accumulated exact 51000.0"), FMath::IsNearlyEqual(Bridge->Health, 51000.0f, 1e-2f));

		AddInfo(FString::Printf(
			TEXT("HEAD_TO_HEAD_SUMMARY | Compute100k: Native=%.3fms Avid2.1=%.3fms PuertsV8=%.3fms | PropGetSetPair: Native=%.1fns Avid2.1=%.1fns (%.1fns/op) PuertsV8=%.1fns (%.1fns/op, Avid=%.2fx faster) | SingleLocPair: Native=%.1fns Avid2.1=%.1fns PuertsStdK2=%.1fns (Avid=%.2fx faster) PuertsScalar=%.1fns (Avid=%.2fx faster) | Actors1000Frame: Native=%.3fms AvidBatch=%.3fms (%.2fx Native) AvidSingleReg=%.3fms PuertsStdK2=%.3fms (AvidBatch=%.2fx faster, AvidSingle=%.2fx faster) PuertsScalar=%.3fms (AvidBatch=%.2fx faster)"),
			NativeComputeMs, AvidComputeMs, Bridge->PuertsComputeMs,
			NativePropPairNs, AvidPropPairNs, AvidPropPairNs * 0.5, Bridge->PuertsPropPairNs, Bridge->PuertsPropPairNs * 0.5,
			AvidPropPairNs > 0.0 ? (Bridge->PuertsPropPairNs / AvidPropPairNs) : 0.0,
			NativeSingleLocPairNs, AvidSingleLocPairNs,
			Bridge->PuertsStdLocPairNs, AvidSingleLocPairNs > 0.0 ? (Bridge->PuertsStdLocPairNs / AvidSingleLocPairNs) : 0.0,
			Bridge->PuertsScalarLocPairNs, AvidSingleLocPairNs > 0.0 ? (Bridge->PuertsScalarLocPairNs / AvidSingleLocPairNs) : 0.0,
			NativeFrameMs,
			AvidBatchFrameMs, NativeFrameMs > 0.0 ? (AvidBatchFrameMs / NativeFrameMs) : 0.0,
			AvidSingleFrameMs,
			Bridge->PuertsActors1000StdFrameMs,
			AvidBatchFrameMs > 0.0 ? (Bridge->PuertsActors1000StdFrameMs / AvidBatchFrameMs) : 0.0,
			AvidSingleFrameMs > 0.0 ? (Bridge->PuertsActors1000StdFrameMs / AvidSingleFrameMs) : 0.0,
			Bridge->PuertsActors1000ScalarFrameMs,
			AvidBatchFrameMs > 0.0 ? (Bridge->PuertsActors1000ScalarFrameMs / AvidBatchFrameMs) : 0.0));
#else
		AddInfo(FString::Printf(
			TEXT("HEAD_TO_HEAD_SUMMARY (Puerts absent) | Compute100k: Native=%.3fms Avid2.1=%.3fms | PropGetSetPair: Native=%.1fns Avid2.1=%.1fns | SingleLocPair: Native=%.1fns Avid2.1=%.1fns | Actors1000Frame: Native=%.3fms AvidBatch=%.3fms AvidSingleReg=%.3fms"),
			NativeComputeMs, AvidComputeMs, NativePropPairNs, AvidPropPairNs, NativeSingleLocPairNs, AvidSingleLocPairNs, NativeFrameMs, AvidBatchFrameMs, AvidSingleFrameMs));
#endif
	}

	// Cleanup
	if (PropActor) PropActor->Destroy();
	for (AActor* A : Bridge->BenchActors) { if (A) A->Destroy(); }
	Bridge->BenchActors.Reset();
	Bridge->RemoveFromRoot();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
