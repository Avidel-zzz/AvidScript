#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "AvidScriptWorldSubsystem.generated.h"

class AActor;

/**
 * Automatic UE 5.8 World Tick & Actor Lifecycle driver for AvidScript 2.0.
 * - Hooks UWorld::AddOnActorSpawnedHandler to track any spawned UAvidScriptDynamicClass AActor.
 * - Automatically dispatches BeginPlay(), per-frame Tick(DeltaSeconds), and EndPlay() + DestroyCancellationToken.
 * - Automatically pumps AvidScheduler.PumpFrame(DeltaSeconds) every UE frame so async Task / async void coroutines
 *   execute seamlessly on UE's native game loop with zero boilerplate.
 */
UCLASS()
class AVIDSCRIPTRUNTIME_API UAvidScriptWorldSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;
	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;

	void TrackDynamicActor(AActor* Actor);

private:
	struct FTrackedDynamicActor
	{
		TWeakObjectPtr<AActor> Actor;
		FString OwningModuleId;
		FString ClassName;
		uint64 PackedHandle = 0;
		bool bHasBeginPlay = false;
		bool bHasTick = false;
		bool bHasEndPlay = false;
		bool bBegunPlay = false;
	};

	void HandleActorSpawned(AActor* SpawnedActor);

	UFUNCTION()
	void HandleActorEndPlay(AActor* Actor, EEndPlayReason::Type EndPlayReason);

	UFUNCTION()
	void HandleActorDestroyed(AActor* Actor);

	FDelegateHandle ActorSpawnedHandle;
	TArray<FTrackedDynamicActor> TrackedActors;
};
