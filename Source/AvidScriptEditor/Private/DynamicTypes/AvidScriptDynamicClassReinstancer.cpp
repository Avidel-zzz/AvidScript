#include "DynamicTypes/AvidScriptDynamicClass.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Kismet2/KismetReinstanceUtilities.h"
#include "Misc/AutomationTest.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace AvidScriptEditorDynamicTypesInternal
{
	static void ReinstanceDynamicClassInEditor(UClass* OldClass, UClass* NewClass)
	{
		if (OldClass == nullptr || NewClass == nullptr)
		{
			return;
		}
		TSet<UObject*> ObjectsThatShouldUseOldStuff;
		FReplaceInstancesOfClassParameters Params;
		Params.ObjectsThatShouldUseOldStuff = &ObjectsThatShouldUseOldStuff;
		Params.bReplaceReferencesToOldClasses = true;
		Params.bPreserveRootComponent = true;
		FBlueprintCompileReinstancer::ReplaceInstancesOfClass(OldClass, NewClass, Params);
	}

	struct FAutoRegisterDynamicReinstancer
	{
		FAutoRegisterDynamicReinstancer()
		{
			FAvidScriptDynamicTypeRegistry::Get().SetReinstanceCallback(&ReinstanceDynamicClassInEditor);
		}
	};

	static FAutoRegisterDynamicReinstancer GAutoRegisterDynamicReinstancer;
}

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptDynamicTypesStructuralHotReloadTest,
	"AvidScript.DynamicTypes.StructuralHotReload",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptDynamicTypesStructuralHotReloadTest::RunTest(const FString& Parameters)
{
	FAvidScriptDynamicTypeRegistry& Registry = FAvidScriptDynamicTypeRegistry::Get();
	Registry.SetReinstanceCallback(&AvidScriptEditorDynamicTypesInternal::ReinstanceDynamicClassInEditor);

	const FName TestClassName(TEXT("AAvid2DynamicProjectileProbe"));
	Registry.UnregisterClass(TestClassName);

	// 1. Parse exact `avidscript2.dynamic_types.v1` JSON (identical format emitted by AvidScript2.Compiler)
	const FString MetadataV1 = TEXT(R"JSON({
		"schema": "avidscript2.dynamic_types.v1",
		"classes": [{
			"name": "AAvid2DynamicProjectileProbe",
			"base_class": "AvidActor",
			"blueprintable": true,
			"blueprint_type": true,
			"properties": [
				{ "name": "Damage", "type": "float", "edit_anywhere": true, "blueprint_read_write": true, "category": "Combat" }
			],
			"functions": [
				{
					"name": "ComputeHit",
					"export_name": "AAvid2DynamicProjectileProbe_ComputeHit",
					"return_type": "int",
					"parameters": [
						{ "name": "baseDmg", "type": "int" },
						{ "name": "critMult", "type": "int" }
					],
					"blueprint_callable": true,
					"category": "Combat"
				}
			]
		}]
	})JSON");

	TArray<FAvidScriptDynamicClassSpec> SpecsV1;
	FString Error;
	if (!TestTrue(TEXT("Parse dynamic_types v1 JSON"), FAvidScriptDynamicTypeRegistry::ParseMetadataJson(MetadataV1, SpecsV1, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Parsed 1 class spec"), SpecsV1.Num(), 1);

	bool bStructuralV1 = false;
	UAvidScriptDynamicClass* ClassV1 = Registry.RegisterOrUpdateClass(SpecsV1[0], bStructuralV1, Error);
	if (!TestNotNull(TEXT("Created dynamic UClass v1"), ClassV1))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Initial registration is structural"), bStructuralV1);

	// Bind live script handler for ComputeHit(baseDmg, critMult) => baseDmg * critMult
	ClassV1->RegisterFunctionHandler(TEXT("ComputeHit"), [](UObject* Context, FFrame& Stack, RESULT_DECL)
	{
		P_GET_PROPERTY(FIntProperty, BaseDmg);
		P_GET_PROPERTY(FIntProperty, CritMult);
		P_FINISH;
		*static_cast<int32*>(RESULT_PARAM) = BaseDmg * CritMult;
	});

	// Spawn a real Actor instance in a real initialized UWorld
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("Avid2DynamicReloadWorld"));
	if (!TestNotNull(TEXT("Created test UWorld"), TestWorld))
	{
		Registry.UnregisterClass(TestClassName);
		return false;
	}
	TestWorld->InitializeActorsForPlay(FURL());

	FActorSpawnParameters SpawnParams;
	SpawnParams.Name = TEXT("Avid2DynamicProjectileInstance");
	AActor* ActorV1 = TestWorld->SpawnActor<AActor>(ClassV1, FVector::ZeroVector, FRotator::ZeroRotator, SpawnParams);
	if (!TestNotNull(TEXT("Spawned dynamic Actor in UWorld"), ActorV1))
	{
		TestWorld->DestroyWorld(false);
		Registry.UnregisterClass(TestClassName);
		return false;
	}

	// Mutate UPROPERTY Damage = 77.5f
	FFloatProperty* DamagePropV1 = FindFProperty<FFloatProperty>(ClassV1, TEXT("Damage"));
	if (!TestNotNull(TEXT("Found dynamic FFloatProperty Damage"), DamagePropV1))
	{
		TestWorld->DestroyWorld(false);
		Registry.UnregisterClass(TestClassName);
		return false;
	}
	DamagePropV1->SetPropertyValue_InContainer(ActorV1, 77.5f);

	// Invoke dynamic UFUNCTION ComputeHit(25, 3) via standard UE ProcessEvent
	struct FComputeHitParams { int32 BaseDmg; int32 CritMult; int32 ReturnValue; };
	UFunction* ComputeHitV1 = ClassV1->FindFunctionByName(TEXT("ComputeHit"));
	if (!TestNotNull(TEXT("Found dynamic UFunction ComputeHit"), ComputeHitV1))
	{
		TestWorld->DestroyWorld(false);
		Registry.UnregisterClass(TestClassName);
		return false;
	}
	FComputeHitParams CallV1 { 25, 3, 0 };
	ActorV1->ProcessEvent(ComputeHitV1, &CallV1);
	TestEqual(TEXT("v1 ProcessEvent ComputeHit(25, 3)"), CallV1.ReturnValue, 75);

	// 2. Body-Only Hot Reload (same schema -> zero reinstancing, same UClass*, same Actor*)
	bool bStructuralBodyOnly = true;
	UAvidScriptDynamicClass* ClassBodyReload = Registry.RegisterOrUpdateClass(SpecsV1[0], bStructuralBodyOnly, Error);
	TestFalse(TEXT("Body-only reload reports bStructuralChange == false"), bStructuralBodyOnly);
	TestEqual(TEXT("Body-only reload reuses identical UClass*"), ClassBodyReload, ClassV1);

	// Swap handler to simulate updated WASM body (2x boost)
	ClassBodyReload->RegisterFunctionHandler(TEXT("ComputeHit"), [](UObject* Context, FFrame& Stack, RESULT_DECL)
	{
		P_GET_PROPERTY(FIntProperty, BaseDmg);
		P_GET_PROPERTY(FIntProperty, CritMult);
		P_FINISH;
		*static_cast<int32*>(RESULT_PARAM) = BaseDmg * CritMult * 2;
	});
	FComputeHitParams CallBody { 25, 3, 0 };
	ActorV1->ProcessEvent(ComputeHitV1, &CallBody);
	TestEqual(TEXT("Body-only reloaded ComputeHit(25, 3)"), CallBody.ReturnValue, 150);

	// 3. STRUCTURAL HOT RELOAD: Add new 64-bit double UPROPERTY `CritScale` + new UFUNCTION `GetScaledDamage()`
	//    ZERO UHT, ZERO C++ compile, ZERO Editor restart!
	const FString MetadataV2 = TEXT(R"JSON({
		"schema": "avidscript2.dynamic_types.v1",
		"classes": [{
			"name": "AAvid2DynamicProjectileProbe",
			"base_class": "AvidActor",
			"blueprintable": true,
			"blueprint_type": true,
			"properties": [
				{ "name": "Damage", "type": "float", "edit_anywhere": true, "blueprint_read_write": true, "category": "Combat" },
				{ "name": "CritScale", "type": "double", "edit_anywhere": true, "blueprint_read_write": true, "category": "Combat" }
			],
			"functions": [
				{
					"name": "ComputeHit",
					"export_name": "AAvid2DynamicProjectileProbe_ComputeHit",
					"return_type": "int",
					"parameters": [
						{ "name": "baseDmg", "type": "int" },
						{ "name": "critMult", "type": "int" }
					],
					"blueprint_callable": true,
					"category": "Combat"
				},
				{
					"name": "GetScaledDamage",
					"export_name": "AAvid2DynamicProjectileProbe_GetScaledDamage",
					"return_type": "double",
					"parameters": [],
					"blueprint_callable": true,
					"blueprint_pure": true,
					"category": "Combat"
				}
			]
		}]
	})JSON");

	TArray<FAvidScriptDynamicClassSpec> SpecsV2;
	if (!TestTrue(TEXT("Parse dynamic_types v2 JSON"), FAvidScriptDynamicTypeRegistry::ParseMetadataJson(MetadataV2, SpecsV2, Error)))
	{
		AddError(Error);
		TestWorld->DestroyWorld(false);
		Registry.UnregisterClass(TestClassName);
		return false;
	}

	bool bStructuralV2 = false;
	UAvidScriptDynamicClass* ClassV2 = Registry.RegisterOrUpdateClass(SpecsV2[0], bStructuralV2, Error);
	if (!TestNotNull(TEXT("Rebuilt dynamic UClass v2"), ClassV2))
	{
		AddError(Error);
		TestWorld->DestroyWorld(false);
		Registry.UnregisterClass(TestClassName);
		return false;
	}
	TestTrue(TEXT("Structural reload reports bStructuralChange == true"), bStructuralV2);
	TestNotEqual(TEXT("Structural reload created fresh UClass*"), ClassV2, ClassV1);
	TestEqual(TEXT("Structural generation incremented to 2"), ClassV2->StructuralGeneration, 2u);

	// Locate the automatically reinstanced live Actor in TestWorld!
	AActor* ActorV2 = nullptr;
	for (TActorIterator<AActor> It(TestWorld, ClassV2); It; ++It)
	{
		ActorV2 = *It;
		break;
	}
	if (!TestNotNull(TEXT("Live Actor automatically reinstanced to ClassV2"), ActorV2))
	{
		TestWorld->DestroyWorld(false);
		Registry.UnregisterClass(TestClassName);
		return false;
	}

	// Verify existing property value `Damage = 77.5f` was preserved across structural reload!
	FFloatProperty* DamagePropV2 = FindFProperty<FFloatProperty>(ClassV2, TEXT("Damage"));
	TestNotNull(TEXT("Found preserved Damage property on v2"), DamagePropV2);
	if (DamagePropV2 != nullptr)
	{
		const float MigratedDamage = DamagePropV2->GetPropertyValue_InContainer(ActorV2);
		TestEqual(TEXT("Migrated Damage preserved across structural reload"), MigratedDamage, 77.5f);
	}

	// Verify brand-new 64-bit double UPROPERTY `CritScale` works!
	FDoubleProperty* CritScaleProp = FindFProperty<FDoubleProperty>(ClassV2, TEXT("CritScale"));
	TestNotNull(TEXT("Found newly added FDoubleProperty CritScale"), CritScaleProp);
	if (CritScaleProp != nullptr)
	{
		CritScaleProp->SetPropertyValue_InContainer(ActorV2, 2.5);
	}

	// Register and invoke brand-new UFUNCTION `GetScaledDamage()` reading BOTH migrated Damage & new CritScale!
	ClassV2->RegisterFunctionHandler(TEXT("GetScaledDamage"), [DamagePropV2, CritScaleProp](UObject* Context, FFrame& Stack, RESULT_DECL)
	{
		P_FINISH;
		const float Dmg = DamagePropV2->GetPropertyValue_InContainer(Context);
		const double Scale = CritScaleProp->GetPropertyValue_InContainer(Context);
		*static_cast<double*>(RESULT_PARAM) = static_cast<double>(Dmg) * Scale;
	});

	UFunction* GetScaledFunc = ClassV2->FindFunctionByName(TEXT("GetScaledDamage"));
	TestNotNull(TEXT("Found newly added UFunction GetScaledDamage"), GetScaledFunc);
	if (GetScaledFunc != nullptr)
	{
		double ScaledResult = 0.0;
		ActorV2->ProcessEvent(GetScaledFunc, &ScaledResult);
		TestEqual(TEXT("v2 ProcessEvent GetScaledDamage() == 77.5 * 2.5"), ScaledResult, 193.75);
	}

	// Clean teardown + GC safety verification
	TestWorld->DestroyWorld(false);
	Registry.UnregisterClass(TestClassName);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

#endif
