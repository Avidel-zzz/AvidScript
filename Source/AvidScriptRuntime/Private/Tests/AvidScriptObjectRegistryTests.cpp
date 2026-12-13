#if WITH_DEV_AUTOMATION_TESTS

#include "Safety/AvidScriptObjectRegistry.h"

#include "Components/SceneComponent.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptObjectRegistrySafetyTest,
	"AvidScript.Runtime.Safety.ObjectRegistryGeneration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAvidScriptObjectRegistrySafetyTest::RunTest(const FString& Parameters)
{
	FAvidScriptObjectRegistry Registry;
	FAvidScriptObjectHandleResult Result;

	AActor* ActorA = NewObject<AActor>(GetTransientPackage());
	AActor* ActorB = NewObject<AActor>(GetTransientPackage());
	TestNotNull(TEXT("ActorA created"), ActorA);
	TestNotNull(TEXT("ActorB created"), ActorB);

	const FAvidScriptObjectHandle HandleA = Registry.RegisterObject(ActorA, Result);
	TestTrue(TEXT("Register ActorA succeeds"), Result.bSucceeded);
	TestTrue(TEXT("HandleA valid"), HandleA.IsValid());
	TestEqual(TEXT("Roundtrip packed uint64"), FAvidScriptObjectHandle::FromUInt64(HandleA.ToUInt64()), HandleA);

	TestEqual(TEXT("Resolve ActorA returns ActorA"), Registry.ResolveObject<AActor>(HandleA, Result), ActorA);
	TestTrue(TEXT("Resolve succeeds"), Result.bSucceeded);

	// Type mismatch fails closed.
	TestNull(TEXT("Wrong type cast fails closed"), Registry.ResolveObject<USceneComponent>(HandleA, Result));
	TestFalse(TEXT("Type mismatch sets bSucceeded=false"), Result.bSucceeded);
	TestEqual(TEXT("Type mismatch category"), Result.ErrorCategory, FString(TEXT("type_mismatch")));

	// Release bumps generation and slot reuse cannot alias old handle.
	TestTrue(TEXT("Release HandleA succeeds"), Registry.ReleaseHandle(HandleA, Result));
	TestNull(TEXT("Stale HandleA rejected"), Registry.ResolveObject(HandleA, Result));
	TestEqual(TEXT("Stale handle rejected by generation"), Result.ErrorCategory, FString(TEXT("generation_mismatch")));

	const FAvidScriptObjectHandle HandleB = Registry.RegisterObject(ActorB, Result);
	TestTrue(TEXT("Register ActorB reuses slot"), Result.bSucceeded);
	TestEqual(TEXT("Slot reused"), HandleB.Slot, HandleA.Slot);
	TestNotEqual(TEXT("Generation advanced"), HandleB.Generation, HandleA.Generation);
	TestNull(TEXT("Old HandleA still fails after slot reuse"), Registry.ResolveObject(HandleA, Result));
	TestEqual(TEXT("New HandleB resolves ActorB"), Registry.ResolveObject<AActor>(HandleB, Result), ActorB);

	return true;
}

#endif
