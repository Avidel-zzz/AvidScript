#if WITH_DEV_AUTOMATION_TESTS

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "UObject/UnrealType.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptEndToEndCSharpHotReloadTest,
	"AvidScript.EndToEnd.CSharpToWasmGcStructuralHotReload",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptEndToEndCSharpHotReloadTest::RunTest(const FString& Parameters)
{
	const FString ModuleId = TEXT("Avid2E2EWeaponModule");
	const FName ActorClassName(TEXT("AAvid2HeroWeaponActor"));

	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	Host.UnloadModule(ModuleId);
	FAvidScriptDynamicTypeRegistry::Get().UnregisterClass(ActorClassName);

	// ------------------------------------------------------------------
	// 1. Real C# 12 v1 -> Persistent Daemon (in-memory) -> Wasmtime v45 WasmGC -> Dynamic UClass
	// ------------------------------------------------------------------
	const FString CSharpV1 = TEXT(R"CS(
using AvidScript;

[UClass(Blueprintable = true, BlueprintType = true)]
public class AAvid2HeroWeaponActor : AvidActor
{
    private int _swingCount;

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
    public float Damage { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
    public string Label { get; set; }

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public double ComputeHitDamage(int combo)
    {
        _swingCount = _swingCount + 1;
        return (double)Damage * combo + _swingCount;
    }

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public string RenameLabel(string prefix)
    {
        Label = prefix + "_" + Label;
        return Label;
    }

    [UFunction(BlueprintCallable = true, Category = "Movement")]
    public FVector MoveUpLwc(double deltaZ)
    {
        FVector loc = GetActorLocation();
        FVector next = new FVector(loc.X + 100000.25, loc.Y - 50000.5, loc.Z + deltaZ);
        SetActorLocation(next);
        return GetActorLocation();
    }
}
)CS");

	FAvidScriptDaemonCompileResult CompileV1;
	FAvidScriptModuleReloadResult ReloadV1;
	FString Error;
	if (!TestTrue(
			TEXT("v1 CompileAndHotReload succeeds"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("AAvid2HeroWeaponActor.cs"), CSharpV1, CompileV1, ReloadV1, Error)))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("v1 initial registration is structural"), ReloadV1.bAnyStructuralChange);

	UAvidScriptDynamicClass* ClassV1 = FAvidScriptDynamicTypeRegistry::Get().FindClass(ActorClassName);
	if (!TestNotNull(TEXT("Dynamic UClass v1 registered"), ClassV1))
	{
		Host.UnloadModule(ModuleId);
		return false;
	}

	// Spawn a real live AActor in an initialized UWorld (with a movable RootComponent for SetActorLocation!)
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("Avid2E2EWorld"));
	if (!TestNotNull(TEXT("Created test UWorld"), TestWorld))
	{
		Host.UnloadModule(ModuleId);
		return false;
	}
	TestWorld->InitializeActorsForPlay(FURL());

	FActorSpawnParameters SpawnParams;
	SpawnParams.Name = TEXT("HeroWeaponLiveActor");
	AActor* ActorV1 = TestWorld->SpawnActor<AActor>(ClassV1, FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("Spawned dynamic C# Actor v1"), ActorV1))
	{
		TestWorld->DestroyWorld(false);
		Host.UnloadModule(ModuleId);
		return false;
	}
	USceneComponent* RootComp = NewObject<USceneComponent>(ActorV1, TEXT("DynamicRoot"));
	RootComp->SetMobility(EComponentMobility::Movable);
	ActorV1->SetRootComponent(RootComp);
	RootComp->RegisterComponent();

	// Mutate UE UPROPERTY values from host side (simulating Editor Details / Blueprint)
	FFloatProperty* DamagePropV1 = FindFProperty<FFloatProperty>(ClassV1, TEXT("Damage"));
	FStrProperty* LabelPropV1 = FindFProperty<FStrProperty>(ClassV1, TEXT("Label"));
	TestNotNull(TEXT("Damage property exists on v1"), DamagePropV1);
	TestNotNull(TEXT("Label property exists on v1"), LabelPropV1);
	DamagePropV1->SetPropertyValue_InContainer(ActorV1, 77.5f);
	LabelPropV1->SetPropertyValue_InContainer(ActorV1, TEXT("Blade"));

	// Invoke C# ComputeHitDamage(3): reads UE Damage (77.5) * 3 + _swingCount(1) = 233.5, second call = 234.5!
	struct FComputeHitParams { int32 Combo; double ReturnValue; };
	UFunction* ComputeFuncV1 = ClassV1->FindFunctionByName(TEXT("ComputeHitDamage"));
	TestNotNull(TEXT("ComputeHitDamage UFunction exists"), ComputeFuncV1);
	{
		FComputeHitParams P1{ 3, 0.0 };
		ActorV1->ProcessEvent(ComputeFuncV1, &P1);
		TestEqual(TEXT("v1 ComputeHitDamage(3) call #1 reads UE Damage + WasmGC field"), P1.ReturnValue, 233.5);

		FComputeHitParams P2{ 3, 0.0 };
		ActorV1->ProcessEvent(ComputeFuncV1, &P2);
		TestEqual(TEXT("v1 ComputeHitDamage(3) call #2 preserves WasmGC _swingCount"), P2.ReturnValue, 234.5);
	}

	// Invoke C# RenameLabel("Hero"): tests UTF-16 FString param, UE UPROPERTY read+write sync, and FString return!
	struct FRenameLabelParams { FString Prefix; FString ReturnValue; };
	UFunction* RenameFuncV1 = ClassV1->FindFunctionByName(TEXT("RenameLabel"));
	TestNotNull(TEXT("RenameLabel UFunction exists"), RenameFuncV1);
	{
		FRenameLabelParams RP{ TEXT("Hero"), TEXT("") };
		ActorV1->ProcessEvent(RenameFuncV1, &RP);
		TestEqual(TEXT("v1 RenameLabel returns Hero_Blade"), RP.ReturnValue, FString(TEXT("Hero_Blade")));
		TestEqual(TEXT("v1 UE Label UPROPERTY updated by C#"), LabelPropV1->GetPropertyValue_InContainer(ActorV1), FString(TEXT("Hero_Blade")));
	}

	// Invoke C# MoveUpLwc(125.5): tests 64-bit LWC FVector host FFI + FVector return!
	struct FMoveUpParams { double DeltaZ; FVector ReturnValue; };
	UFunction* MoveFuncV1 = ClassV1->FindFunctionByName(TEXT("MoveUpLwc"));
	TestNotNull(TEXT("MoveUpLwc UFunction exists"), MoveFuncV1);
	{
		FMoveUpParams MP{ 125.5, FVector::ZeroVector };
		ActorV1->ProcessEvent(MoveFuncV1, &MP);
		TestEqual(TEXT("v1 64-bit LWC Location.X"), MP.ReturnValue.X, 100000.25);
		TestEqual(TEXT("v1 64-bit LWC Location.Y"), MP.ReturnValue.Y, -50000.5);
		TestEqual(TEXT("v1 64-bit LWC Location.Z"), MP.ReturnValue.Z, 125.5);
		TestEqual(TEXT("v1 real UE Actor->GetActorLocation().Z"), ActorV1->GetActorLocation().Z, 125.5);
	}

	// ------------------------------------------------------------------
	// 2. BODY-ONLY HOT RELOAD (v2): Edit method body only -> warm daemon <300ms, same UClass*, same AActor*
	// ------------------------------------------------------------------
	const FString CSharpV2 = CSharpV1.Replace(
		TEXT("return (double)Damage * combo + _swingCount;"),
		TEXT("return (double)Damage * combo * 2.0;"));

	FAvidScriptDaemonCompileResult CompileV2;
	FAvidScriptModuleReloadResult ReloadV2;
	if (!TestTrue(
			TEXT("v2 body-only CompileAndHotReload succeeds"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("AAvid2HeroWeaponActor.cs"), CSharpV2, CompileV2, ReloadV2, Error)))
	{
		AddError(Error);
		TestWorld->DestroyWorld(false);
		Host.UnloadModule(ModuleId);
		return false;
	}
	TestFalse(TEXT("v2 body-only reload has bAnyStructuralChange == false"), ReloadV2.bAnyStructuralChange);
	TestTrue(
		FString::Printf(TEXT("v2 warm compile roundtrip < 300ms (got %.1fms, compiler=%.1fms, load=%.1fms)"),
			CompileV2.RoundtripMs, CompileV2.TotalMs, ReloadV2.LoadAndInstantiateMs),
		CompileV2.RoundtripMs < 300.0);

	{
		FComputeHitParams P{ 3, 0.0 };
		ActorV1->ProcessEvent(ComputeFuncV1, &P);
		TestEqual(TEXT("v2 hot-reloaded ComputeHitDamage(3) == 77.5 * 3 * 2"), P.ReturnValue, 465.0);
	}

	// ------------------------------------------------------------------
	// 3. STRUCTURAL HOT RELOAD (v3): Add brand new 64-bit double [UProperty] CritScale
	//    + brand new [UFunction] GetCritDamage(int) — ZERO UHT, ZERO C++, ZERO Editor restart!
	// ------------------------------------------------------------------
	const FString CSharpV3 = TEXT(R"CS(
using AvidScript;

[UClass(Blueprintable = true, BlueprintType = true)]
public class AAvid2HeroWeaponActor : AvidActor
{
    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
    public float Damage { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
    public string Label { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
    public double CritScale { get; set; }

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public double ComputeHitDamage(int combo) => (double)Damage * combo * 2.0;

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public string RenameLabel(string prefix)
    {
        Label = prefix + "_" + Label;
        return Label;
    }

    [UFunction(BlueprintCallable = true, Category = "Movement")]
    public FVector MoveUpLwc(double deltaZ)
    {
        FVector loc = GetActorLocation();
        FVector next = new FVector(loc.X, loc.Y, loc.Z + deltaZ);
        SetActorLocation(next);
        return GetActorLocation();
    }

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public double GetCritDamage(int combo) => (double)Damage * CritScale * combo;
}
)CS");

	FAvidScriptDaemonCompileResult CompileV3;
	FAvidScriptModuleReloadResult ReloadV3;
	if (!TestTrue(
			TEXT("v3 structural CompileAndHotReload succeeds"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("AAvid2HeroWeaponActor.cs"), CSharpV3, CompileV3, ReloadV3, Error)))
	{
		AddError(Error);
		TestWorld->DestroyWorld(false);
		Host.UnloadModule(ModuleId);
		return false;
	}
	TestTrue(TEXT("v3 structural reload detected"), ReloadV3.bAnyStructuralChange);
	TestTrue(
		FString::Printf(TEXT("v3 warm structural compile < 300ms (got %.1fms)"), CompileV3.RoundtripMs),
		CompileV3.RoundtripMs < 300.0);

	UAvidScriptDynamicClass* ClassV3 = FAvidScriptDynamicTypeRegistry::Get().FindClass(ActorClassName);
	TestNotNull(TEXT("Dynamic UClass v3 registered"), ClassV3);
	TestNotEqual(TEXT("v3 created fresh UClass*"), ClassV3, ClassV1);

	AActor* ActorV3 = nullptr;
	for (TActorIterator<AActor> It(TestWorld, ClassV3); It; ++It)
	{
		ActorV3 = *It;
		break;
	}
	if (!TestNotNull(TEXT("Live Actor automatically reinstanced to ClassV3"), ActorV3))
	{
		TestWorld->DestroyWorld(false);
		Host.UnloadModule(ModuleId);
		return false;
	}

	// Verify Damage (77.5f), Label ("Hero_Blade"), AND moved LWC Location (Z=125.5) survived structural hot reload!
	FFloatProperty* DamagePropV3 = FindFProperty<FFloatProperty>(ClassV3, TEXT("Damage"));
	FStrProperty* LabelPropV3 = FindFProperty<FStrProperty>(ClassV3, TEXT("Label"));
	FDoubleProperty* CritPropV3 = FindFProperty<FDoubleProperty>(ClassV3, TEXT("CritScale"));
	TestNotNull(TEXT("v3 Damage property preserved"), DamagePropV3);
	TestNotNull(TEXT("v3 Label property preserved"), LabelPropV3);
	TestNotNull(TEXT("v3 new CritScale double property created"), CritPropV3);
	TestEqual(TEXT("v3 migrated Damage == 77.5f"), DamagePropV3->GetPropertyValue_InContainer(ActorV3), 77.5f);
	TestEqual(TEXT("v3 migrated Label == Hero_Blade"), LabelPropV3->GetPropertyValue_InContainer(ActorV3), FString(TEXT("Hero_Blade")));
	TestEqual(TEXT("v3 preserved RootComponent LWC Location.Z == 125.5"), ActorV3->GetActorLocation().Z, 125.5);

	// Set brand new CritScale = 2.5 and invoke brand new C# UFunction GetCritDamage(2) -> 77.5 * 2.5 * 2 = 387.5!
	CritPropV3->SetPropertyValue_InContainer(ActorV3, 2.5);
	UFunction* CritFuncV3 = ClassV3->FindFunctionByName(TEXT("GetCritDamage"));
	TestNotNull(TEXT("v3 new GetCritDamage UFunction exists"), CritFuncV3);
	{
		FComputeHitParams P{ 2, 0.0 };
		ActorV3->ProcessEvent(CritFuncV3, &P);
		TestEqual(TEXT("v3 GetCritDamage(2) == 77.5 * 2.5 * 2"), P.ReturnValue, 387.5);
	}

	// ------------------------------------------------------------------
	// 4. TRANSACTIONAL SAFETY (v4): Broken C# returns structured Roslyn diagnostic & leaves v3 live Actor running!
	// ------------------------------------------------------------------
	const FString BrokenCSharpV4 = TEXT("using AvidScript;\npublic class Broken { public int Bad( => ; }");
	FAvidScriptDaemonCompileResult CompileV4;
	FAvidScriptModuleReloadResult ReloadV4;
	FString BrokenError;
	TestFalse(
		TEXT("v4 broken C# fails cleanly without crashing Editor"),
		Daemon.CompileAndHotReload(ModuleId, TEXT("Broken.cs"), BrokenCSharpV4, CompileV4, ReloadV4, BrokenError));
	TestTrue(TEXT("v4 returns structured Roslyn diagnostics"), CompileV4.Diagnostics.Num() > 0);
	{
		FComputeHitParams P{ 2, 0.0 };
		ActorV3->ProcessEvent(CritFuncV3, &P);
		TestEqual(TEXT("Live v3 Actor continues executing untouched after failed reload"), P.ReturnValue, 387.5);
	}

	// Clean teardown + UE GC safety check
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	Daemon.Stop();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

#endif
