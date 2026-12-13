#if WITH_DEV_AUTOMATION_TESTS

#include "AiBridge/AvidScriptAiBridge.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Dom/JsonObject.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/UnrealType.h"

namespace AvidScriptReflectAiTestInternal
{
	static TSharedPtr<FJsonObject> ParseJsonObj(const FString& Text)
	{
		TSharedPtr<FJsonObject> Obj;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Text);
		if (FJsonSerializer::Deserialize(Reader, Obj))
		{
			return Obj;
		}
		return nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptAutoReflectionAndAiBridgeTest,
	"AvidScript.Reflection.AutoGenAndAiBridge",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptAutoReflectionAndAiBridgeTest::RunTest(const FString& Parameters)
{
	const FString ModuleId = TEXT("Avid2ReflectAiModule");
	const FName ActorClassName(TEXT("AAvid2ReflectProbeActor"));

	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	Host.UnloadModule(ModuleId);
	FAvidScriptDynamicTypeRegistry::Get().UnregisterClass(ActorClassName);

	// 1. AI Bridge: ue_reflect_query on FHitResult (impossible in 1.x!) & AActor
	{
		const FString HitQueryResp = FAvidScriptAiBridge::ExecuteToolRequestJson(
			TEXT("{\"tool\":\"ue_reflect_query\",\"query\":\"HitResult\",\"max_results\":5}"));
		TSharedPtr<FJsonObject> HitJson = AvidScriptReflectAiTestInternal::ParseJsonObj(HitQueryResp);
		if (!TestTrue(TEXT("ue_reflect_query(HitResult) returns valid JSON"), HitJson.IsValid() && HitJson->GetBoolField(TEXT("ok"))))
		{
			return false;
		}
		TestTrue(TEXT("HitResult query found >= 1 type"), HitJson->GetIntegerField(TEXT("count")) >= 1);
		TestTrue(TEXT("HitResult schema contains ImpactPoint & BoneName"),
			HitQueryResp.Contains(TEXT("ImpactPoint")) && HitQueryResp.Contains(TEXT("BoneName")));
	}

	// 2. AI Bridge: generate_stubs for AActor & USceneComponent (ZERO manual Profile JSON!)
	FString GeneratedStubsCs;
	{
		const FString StubsResp = FAvidScriptAiBridge::ExecuteToolRequestJson(
			TEXT("{\"tool\":\"generate_stubs\",\"types\":[\"Actor\",\"SceneComponent\"]}"));
		TSharedPtr<FJsonObject> StubsJson = AvidScriptReflectAiTestInternal::ParseJsonObj(StubsResp);
		if (!TestTrue(TEXT("generate_stubs succeeds"), StubsJson.IsValid() && StubsJson->GetBoolField(TEXT("ok"))))
		{
			AddError(StubsResp);
			return false;
		}
		GeneratedStubsCs = StubsJson->GetStringField(TEXT("csharp_source"));
		TestTrue(TEXT("Generated stubs preserve OOP inheritance AActor : UObject"),
			GeneratedStubsCs.Contains(TEXT("class AActor : UObject")));
		TestTrue(TEXT("Generated stubs include SetActorScale3D & GetActorScale3D"),
			GeneratedStubsCs.Contains(TEXT("SetActorScale3D")) && GeneratedStubsCs.Contains(TEXT("GetActorScale3D")));
		TestTrue(TEXT("Generated stubs include SetActorHiddenInGame"),
			GeneratedStubsCs.Contains(TEXT("SetActorHiddenInGame")));
	}

	// 3. AI Bridge: multi-file script_reload combining Auto-Generated UE Stubs + User C# [UClass]
	//    Tests:
	//    - Reflected AActor::SetActorScale3D / GetActorScale3D / SetActorHiddenInGame (ZERO manual C++ wrappers!)
	//    - Compound UStruct FHitResult [UProperty] (LWC FVector + Distance + FName BoneName + {Slot,Gen} HitActor!)
	//    - TArray<FString> & TArray<AActor*> [UProperty] with {Slot, Generation} safety and ZERO Release()!
	const FString UserScriptCs = TEXT(R"CS(
using AvidScript;
using AvidScript.Unreal;
using System.Collections.Generic;

[UClass(Blueprintable = true, BlueprintType = true)]
public class AAvid2ReflectProbeActor : AvidActor
{
    private static int _propLastHit;
    private static int _propTags;
    private static int _propTargets;

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Physics")]
    public FHitResult LastHit { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Tags")]
    public List<string> Tags { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
    public List<AvidActor> Targets { get; set; }

    [UFunction(BlueprintCallable = true, Category = "ReflectionTest")]
    public double ExerciseAutoReflectionAndComplexTypes(double scaleX)
    {
        // A. Call auto-generated UE reflection stubs (ZERO manual per-API C++ wrapper!)
        AActor selfActor = new AActor(NativeHandle);
        selfActor.SetActorScale3D(new FVector(scaleX, 2.5, 4.0));
        FVector readScale = selfActor.GetActorScale3D();
        selfActor.SetActorHiddenInGame(true);

        // B. Read & mutate real UE FHitResult compound struct property (impossible in 1.x!)
        if (_propLastHit == 0) _propLastHit = UeReflect.ResolveProperty("AAvid2ReflectProbeActor", "LastHit");
        FHitResult hit = UeReflect.GetHitResultProperty(NativeHandle, _propLastHit);
        double hitCheck = (hit.BlockingHit && hit.BoneName == "Head" && hit.HitActorHandle == NativeHandle)
            ? (hit.ImpactPoint.X + hit.Distance)
            : -1.0;

        hit.Distance = 99.25f;
        hit.BoneName = "Spine_03";
        UeReflect.SetHitResultProperty(NativeHandle, _propLastHit, hit);

        // C. Mutate TArray<FString> & TArray<AActor*> with {Slot, Generation} handle safety (ZERO manual Release!)
        if (_propTags == 0) _propTags = UeReflect.ResolveProperty("AAvid2ReflectProbeActor", "Tags");
        if (_propTargets == 0) _propTargets = UeReflect.ResolveProperty("AAvid2ReflectProbeActor", "Targets");
        UeReflect.ArrayClear(NativeHandle, _propTags);
        UeReflect.ArrayAddString(NativeHandle, _propTags, "Fire");
        UeReflect.ArrayAddString(NativeHandle, _propTags, "Crit");
        string secondTag = UeReflect.ArrayGetString(NativeHandle, _propTags, 1);

        UeReflect.ArrayClear(NativeHandle, _propTargets);
        UeReflect.ArrayAddObjectHandle(NativeHandle, _propTargets, NativeHandle);
        long firstTarget = UeReflect.ArrayGetObjectHandle(NativeHandle, _propTargets, 0);

        double bonus = (secondTag == "Crit" && firstTarget == NativeHandle) ? readScale.X : -1000.0;
        return hitCheck + bonus;
    }
}
)CS");

	FString ReloadReqJson;
	{
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ReloadReqJson);
		Writer->WriteObjectStart();
		Writer->WriteValue(TEXT("tool"), TEXT("script_reload"));
		Writer->WriteValue(TEXT("module_id"), ModuleId);
		Writer->WriteObjectStart(TEXT("sources"));
		Writer->WriteValue(TEXT("GeneratedUeStubs.cs"), GeneratedStubsCs);
		Writer->WriteValue(TEXT("AAvid2ReflectProbeActor.cs"), UserScriptCs);
		Writer->WriteObjectEnd();
		Writer->WriteObjectEnd();
		Writer->Close();
	}

	const FString ReloadResp = FAvidScriptAiBridge::ExecuteToolRequestJson(ReloadReqJson);
	TSharedPtr<FJsonObject> ReloadJson = AvidScriptReflectAiTestInternal::ParseJsonObj(ReloadResp);
	if (!TestTrue(TEXT("AI Bridge script_reload (auto stubs + user C#) succeeds"), ReloadJson.IsValid() && ReloadJson->GetBoolField(TEXT("ok"))))
	{
		AddError(ReloadResp);
		return false;
	}

	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(ActorClassName);
	if (!TestNotNull(TEXT("Dynamic UClass AAvid2ReflectProbeActor created"), DynClass))
	{
		Host.UnloadModule(ModuleId);
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("Avid2ReflectWorld"));
	TestWorld->InitializeActorsForPlay(FURL());

	AActor* LiveActor = TestWorld->SpawnActor<AActor>(DynClass, FVector::ZeroVector, FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("Spawned AAvid2ReflectProbeActor"), LiveActor))
	{
		TestWorld->DestroyWorld(false);
		Host.UnloadModule(ModuleId);
		return false;
	}
	USceneComponent* RootComp = NewObject<USceneComponent>(LiveActor, TEXT("ReflectRoot"));
	RootComp->SetMobility(EComponentMobility::Movable);
	LiveActor->SetRootComponent(RootComp);
	RootComp->RegisterComponent();

	// Seed real UE FHitResult on the live Actor before invoking C#!
	FStructProperty* HitProp = FindFProperty<FStructProperty>(DynClass, TEXT("LastHit"));
	FArrayProperty* TagsProp = FindFProperty<FArrayProperty>(DynClass, TEXT("Tags"));
	FArrayProperty* TargetsProp = FindFProperty<FArrayProperty>(DynClass, TEXT("Targets"));
	TestNotNull(TEXT("Dynamic FHitResult property created"), HitProp);
	TestNotNull(TEXT("Dynamic TArray<FString> property created"), TagsProp);
	TestNotNull(TEXT("Dynamic TArray<AActor*> property created"), TargetsProp);

	FHitResult* HitPtr = HitProp->ContainerPtrToValuePtr<FHitResult>(LiveActor);
	HitPtr->bBlockingHit = true;
	HitPtr->Distance = 42.5f;
	HitPtr->ImpactPoint = FVector(50000.25, 10.0, 20.0);
	HitPtr->ImpactNormal = FVector(0.0, 0.0, 1.0);
	HitPtr->BoneName = FName(TEXT("Head"));
	HitPtr->HitObjectHandle = FActorInstanceHandle(LiveActor);

	struct FExerciseParams { double ScaleX; double ReturnValue; };
	UFunction* ExerciseFunc = DynClass->FindFunctionByName(TEXT("ExerciseAutoReflectionAndComplexTypes"));
	TestNotNull(TEXT("Found ExerciseAutoReflectionAndComplexTypes UFunction"), ExerciseFunc);

	FExerciseParams CallParams{ 3.5, 0.0 };
	LiveActor->ProcessEvent(ExerciseFunc, &CallParams);

	// Expected: 50000.25 (LWC ImpactPoint.X) + 42.5 (Distance) + 3.5 (reflected GetActorScale3D().X) = 50046.25!
	TestEqual(TEXT("Auto-reflected UE APIs + FHitResult + TArray<FString>/TArray<AActor*> result"), CallParams.ReturnValue, 50046.25);
	TestEqual(TEXT("Reflected SetActorScale3D mutated live UE Actor scale"), LiveActor->GetActorScale3D(), FVector(3.5, 2.5, 4.0));
	TestTrue(TEXT("Reflected SetActorHiddenInGame(true) hid live UE Actor"), LiveActor->IsHidden());
	TestEqual(TEXT("C# mutated FHitResult.Distance written back to UE"), HitPtr->Distance, 99.25f);
	TestEqual(TEXT("C# mutated FHitResult.BoneName written back to UE"), HitPtr->BoneName, FName(TEXT("Spine_03")));

	// Verify real UE TArray<FString> & TArray<AActor*> contents on host side!
	{
		FScriptArrayHelper TagsHelper(TagsProp, TagsProp->ContainerPtrToValuePtr<void>(LiveActor));
		TestEqual(TEXT("UE TArray<FString> length == 2"), TagsHelper.Num(), 2);
		FStrProperty* InnerStr = CastField<FStrProperty>(TagsProp->Inner);
		TestEqual(TEXT("UE TArray<FString>[0] == Fire"), InnerStr->GetPropertyValue(TagsHelper.GetRawPtr(0)), FString(TEXT("Fire")));
		TestEqual(TEXT("UE TArray<FString>[1] == Crit"), InnerStr->GetPropertyValue(TagsHelper.GetRawPtr(1)), FString(TEXT("Crit")));

		FScriptArrayHelper TargetsHelper(TargetsProp, TargetsProp->ContainerPtrToValuePtr<void>(LiveActor));
		TestEqual(TEXT("UE TArray<AActor*> length == 1"), TargetsHelper.Num(), 1);
		FObjectPropertyBase* InnerObj = CastField<FObjectPropertyBase>(TargetsProp->Inner);
		TestEqual(TEXT("UE TArray<AActor*>[0] == LiveActor"), InnerObj->GetObjectPropertyValue(TargetsHelper.GetRawPtr(0)), static_cast<UObject*>(LiveActor));
	}

	// 4. AI Bridge: runtime_inspect returns complete live runtime state
	{
		const FString InspectResp = FAvidScriptAiBridge::ExecuteToolRequestJson(TEXT("{\"tool\":\"runtime_inspect\"}"));
		TSharedPtr<FJsonObject> InspectJson = AvidScriptReflectAiTestInternal::ParseJsonObj(InspectResp);
		TestTrue(TEXT("runtime_inspect ok"), InspectJson.IsValid() && InspectJson->GetBoolField(TEXT("ok")));
		TestTrue(TEXT("runtime_inspect reports initialized & live module"),
			InspectJson->GetBoolField(TEXT("initialized")) && InspectResp.Contains(ModuleId) && InspectResp.Contains(TEXT("AAvid2ReflectProbeActor")));
		TestTrue(TEXT("runtime_inspect reports live object handles > 0"), InspectJson->GetIntegerField(TEXT("live_object_handles")) > 0);
	}

	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	FAvidScriptCompilerDaemonClient::Get().Stop();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

#endif
