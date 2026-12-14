#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Components/BoxComponent.h"
#include "Components/SceneComponent.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Runtime/AvidScriptWorldSubsystem.h"
#include "UObject/UnrealType.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptTpsVerticalSliceTest,
	"AvidScript.Gameplay.PlayableTpsVerticalSlice",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptTpsVerticalSliceTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	const FString ModuleId = TEXT("TpsVerticalSlice21Module");
	Host.UnloadModule(ModuleId);

	TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("AvidScript"));
	if (!TestTrue(TEXT("AvidScript plugin located"), Plugin.IsValid()))
	{
		return false;
	}

	const FString SamplePath = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Samples/TpsGame/TpsGameplay.cs"));
	FString TpsSource;
	if (!TestTrue(TEXT("Loaded Samples/TpsGame/TpsGameplay.cs"), FFileHelper::LoadFileToString(TpsSource, *SamplePath)))
	{
		return false;
	}

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	FString Error;
	if (!TestTrue(TEXT("TpsGameplay.cs compiles to WasmGC and hot-reloads cleanly"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("TpsGameplay.cs"), TpsSource, CompileRes, ReloadRes, Error)))
	{
		AddError(Error);
		return false;
	}

	UAvidScriptDynamicClass* PlayerCls = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidTpsPlayer"));
	UAvidScriptDynamicClass* EnemyCls = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidTpsEnemy"));
	if (!TestNotNull(TEXT("AAvidTpsPlayer dynamic UClass registered"), PlayerCls) ||
		!TestNotNull(TEXT("AAvidTpsEnemy dynamic UClass registered"), EnemyCls))
	{
		Host.UnloadModule(ModuleId);
		return false;
	}

	// Create physics-enabled Game UWorld so real UE LineTraceSingleByChannel + UAvidScriptWorldSubsystem Tick run!
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, true, TEXT("AvidScriptTpsSliceWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());
	TestWorld->BeginPlay();

	AActor* Player = TestWorld->SpawnActor<AActor>(PlayerCls, FVector::ZeroVector, FRotator::ZeroRotator);
	TestNotNull(TEXT("AAvidTpsPlayer spawned"), Player);
	if (!Player)
	{
		GEngine->DestroyWorldContext(TestWorld);
		TestWorld->DestroyWorld(false);
		Host.UnloadModule(ModuleId);
		return false;
	}

	USceneComponent* PlayerRoot = NewObject<USceneComponent>(Player);
	PlayerRoot->SetMobility(EComponentMobility::Movable);
	Player->SetRootComponent(PlayerRoot);
	PlayerRoot->RegisterComponent();
	Player->SetActorLocation(FVector::ZeroVector);

	// Tick 1 frame so UAvidScriptWorldSubsystem runs Player.BeginPlay() (initializes weapon Dictionary & PlayerHandle)
	TestWorld->Tick(LEVELTICK_All, 0.05f);

	// Spawn Enemy at (600, 0, 0) from C# Player.SpawnEnemyAt -> binds UE AActor::OnDestroyed delegate!
	int64 EnemyHandle = 0;
	UFunction* SpawnEnemyFn = PlayerCls->FindFunctionByName(TEXT("SpawnEnemyAt"));
	TestNotNull(TEXT("SpawnEnemyAt UFunction exists"), SpawnEnemyFn);
	if (SpawnEnemyFn)
	{
		struct { double X = 600.0; double Y = 0.0; double Z = 0.0; int64 Ret = 0; } P;
		Player->ProcessEvent(SpawnEnemyFn, &P);
		EnemyHandle = P.Ret;
		TestTrue(TEXT("C# SpawnEnemyAt spawned live enemy with valid handle"), EnemyHandle != 0);
	}

	FAvidScriptObjectHandleResult HRes;
	AActor* Enemy = Cast<AActor>(Host.GetObjectRegistry().ResolveObject(
		FAvidScriptObjectHandle::FromUInt64(static_cast<uint64>(EnemyHandle)), HRes, false));
	TestNotNull(TEXT("Spawned AAvidTpsEnemy resolved in ObjectRegistry"), Enemy);

	if (Enemy)
	{
		UBoxComponent* EnemyHitBox = NewObject<UBoxComponent>(Enemy);
		EnemyHitBox->SetMobility(EComponentMobility::Movable);
		EnemyHitBox->InitBoxExtent(FVector(50.0, 50.0, 50.0));
		EnemyHitBox->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		EnemyHitBox->SetCollisionObjectType(ECC_WorldDynamic);
		EnemyHitBox->SetCollisionResponseToAllChannels(ECR_Block);
		EnemyHitBox->SetWorldLocation(FVector(600.0, 0.0, 0.0));
		Enemy->SetRootComponent(EnemyHitBox);
		EnemyHitBox->RegisterComponent();

		// Tick 4 frames (4 * 0.05s = 0.20s): Enemy BeginPlay sets MoveSpeed=200 & chases Player along -X (~40uu)!
		for (int32 f = 0; f < 4; ++f)
		{
			TestWorld->Tick(LEVELTICK_All, 0.05f);
		}
		const double XAfterChase = Enemy->GetActorLocation().X;
		TestTrue(
			FString::Printf(TEXT("Enemy AI Tick chased Player from X=600 toward X=0 (got X=%.2f, expected ~560)"), XAfterChase),
			XAfterChase < 570.0 && XAfterChase > 500.0);

		// Shot 1: Fire Rifle (raw 35, 20% armor -> 28 dmg => HP 100 -> 72) + starts 5-tick Burn coroutine (10 dps / 0.10s)
		UFunction* FireFn = PlayerCls->FindFunctionByName(TEXT("FireWeapon"));
		TestNotNull(TEXT("FireWeapon UFunction exists"), FireFn);
		if (FireFn)
		{
			struct FFireParams
			{
				FString WeaponName;
				FVector AimDir;
				float ReturnValue = 0.0f;
			};
			FFireParams Shot1;
			Shot1.WeaponName = TEXT("Rifle");
			Shot1.AimDir = FVector(1.0, 0.0, 0.0);
			Player->ProcessEvent(FireFn, &Shot1);
			TestTrue(FString::Printf(TEXT("Shot 1 (Rifle) hit via real UE LineTrace, remaining HP == 72 (got %.2f)"), Shot1.ReturnValue),
				FMath::IsNearlyEqual(Shot1.ReturnValue, 72.0f, 0.1f));

			FStrProperty* HudProp = FindFProperty<FStrProperty>(PlayerCls, TEXT("LastHudMessage"));
			if (TestNotNull(TEXT("LastHudMessage property exists"), HudProp))
			{
				const FString Hud1 = HudProp->GetPropertyValue_InContainer(Player);
				TestEqual(TEXT("C# 12 interpolated HIT HUD message matches"), Hud1, FString(TEXT("HIT Drone dmg=28.0 hp=72.0")));
			}

			// Step 5 frames (0.25s): triggers 2 async Burn DoT ticks (-10 HP each) -> Enemy HP drops 72 -> 52!
			for (int32 f = 0; f < 5; ++f)
			{
				TestWorld->Tick(LEVELTICK_All, 0.05f);
			}

			FFloatProperty* HealthProp = FindFProperty<FFloatProperty>(EnemyCls, TEXT("Health"));
			if (TestNotNull(TEXT("Enemy Health UProperty exists"), HealthProp))
			{
				const float HpAfterBurn = HealthProp->GetPropertyValue_InContainer(Enemy);
				TestTrue(FString::Printf(TEXT("Async Burn DoT reduced UE Enemy Health UProperty from 72 -> 52 (got %.2f)"), HpAfterBurn),
					FMath::IsNearlyEqual(HpAfterBurn, 52.0f, 0.1f));
			}

			// Shot 2: Fire Shotgun (raw 80, 20% armor -> 64 dmg => lethal kill!)
			// Must destroy Enemy -> fire UE OnDestroyed multicast delegate -> increment KillCount to 1
			// -> cancel remaining 3 burn coroutine ticks via DestroyCancellationToken!
			FFireParams Shot2;
			Shot2.WeaponName = TEXT("Shotgun");
			Shot2.AimDir = FVector(1.0, 0.0, 0.0);
			Player->ProcessEvent(FireFn, &Shot2);
			TestTrue(FString::Printf(TEXT("Shot 2 (Shotgun) lethal kill returned 0 HP (got %.2f)"), Shot2.ReturnValue),
				FMath::IsNearlyEqual(Shot2.ReturnValue, 0.0f, 0.01f));

			// Tick 1 more frame to make sure cancelled burn coroutine produces zero stray ticks or traps!
			TestWorld->Tick(LEVELTICK_All, 0.05f);

			FIntProperty* KillProp = FindFProperty<FIntProperty>(PlayerCls, TEXT("KillCount"));
			if (TestNotNull(TEXT("KillCount UProperty exists"), KillProp))
			{
				TestEqual(TEXT("UE OnDestroyed multicast delegate incremented C# KillCount == 1"),
					KillProp->GetPropertyValue_InContainer(Player), 1);
			}

			if (HudProp)
			{
				const FString Hud2 = HudProp->GetPropertyValue_InContainer(Player);
				TestEqual(TEXT("C# 12 interpolated KILL HUD message matches"),
					Hud2, FString(TEXT("KILL Drone dmg=64.0 kills=1 weapons=2")));
			}

			if (UFunction* TelemetryFn = PlayerCls->FindFunctionByName(TEXT("ReadTelemetryCode")))
			{
				struct { int32 Ret = 0; } TP;
				Player->ProcessEvent(TelemetryFn, &TP);
				// BurnTicksApplied(2)*100 + BurnCancelledCount(1)*10 + EndPlayCount(1) == 211
				TestEqual(TEXT("Telemetry proves BurnTicks=2, BurnCancelled=1, EndPlay=1 (code=211)"), TP.Ret, 211);
			}
		}
	}

	if (Player) Player->Destroy();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	TestEqual(TEXT("All DelegateBridge proxies cleaned up after TPS vertical slice"),
		Host.GetDelegateBridge().GetActiveBindingCount(), 0);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
