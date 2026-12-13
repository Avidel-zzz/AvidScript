#include "Runtime/AvidScriptWorldSubsystem.h"

#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Runtime/AvidScriptRuntimeHost.h"

bool UAvidScriptWorldSubsystem::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return World != nullptr && (World->IsGameWorld() || World->WorldType == EWorldType::Editor);
}

void UAvidScriptWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (UWorld* World = GetWorld())
	{
		ActorSpawnedHandle = World->AddOnActorSpawnedHandler(
			FOnActorSpawned::FDelegate::CreateUObject(this, &UAvidScriptWorldSubsystem::HandleActorSpawned));
	}
}

void UAvidScriptWorldSubsystem::Deinitialize()
{
	if (UWorld* World = GetWorld(); World != nullptr && ActorSpawnedHandle.IsValid())
	{
		World->RemoveOnActorSpawnedHandler(ActorSpawnedHandle);
		ActorSpawnedHandle.Reset();
	}

	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	for (const FTrackedDynamicActor& Entry : TrackedActors)
	{
		if (AActor* Actor = Entry.Actor.Get())
		{
			Host.DispatchActorEndPlay(Actor);
		}
	}
	TrackedActors.Reset();
	Super::Deinitialize();
}

TStatId UAvidScriptWorldSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UAvidScriptWorldSubsystem, STATGROUP_Tickables);
}

void UAvidScriptWorldSubsystem::HandleActorSpawned(AActor* SpawnedActor)
{
	TrackDynamicActor(SpawnedActor);
}

void UAvidScriptWorldSubsystem::TrackDynamicActor(AActor* Actor)
{
	if (!IsValid(Actor))
	{
		return;
	}
	const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Actor->GetClass());
	if (DynClass == nullptr)
	{
		return;
	}
	if (!DynClass->bHasScriptBeginPlay && !DynClass->bHasScriptTick && !DynClass->bHasScriptEndPlay)
	{
		return;
	}

	for (const FTrackedDynamicActor& Existing : TrackedActors)
	{
		if (Existing.Actor.Get() == Actor)
		{
			return;
		}
	}

	FAvidScriptObjectHandleResult HandleRes;
	const FAvidScriptObjectHandle Handle = FAvidScriptRuntimeHost::Get().GetObjectRegistry().RegisterObject(Actor, HandleRes, false);

	FTrackedDynamicActor Entry;
	Entry.Actor = Actor;
	Entry.OwningModuleId = DynClass->OwningModuleId;
	Entry.ClassName = DynClass->GetName();
	Entry.PackedHandle = Handle.ToUInt64();
	Entry.bHasBeginPlay = DynClass->bHasScriptBeginPlay;
	Entry.bHasTick = DynClass->bHasScriptTick;
	Entry.bHasEndPlay = DynClass->bHasScriptEndPlay;
	Entry.bBegunPlay = false;
	Actor->OnEndPlay.AddDynamic(this, &UAvidScriptWorldSubsystem::HandleActorEndPlay);
	Actor->OnDestroyed.AddDynamic(this, &UAvidScriptWorldSubsystem::HandleActorDestroyed);
	TrackedActors.Add(MoveTemp(Entry));
}

void UAvidScriptWorldSubsystem::HandleActorEndPlay(AActor* Actor, EEndPlayReason::Type EndPlayReason)
{
	HandleActorDestroyed(Actor);
}

void UAvidScriptWorldSubsystem::HandleActorDestroyed(AActor* Actor)
{
	if (Actor == nullptr) return;
	for (int32 i = TrackedActors.Num() - 1; i >= 0; --i)
	{
		if (TrackedActors[i].Actor.Get() == Actor)
		{
			const FTrackedDynamicActor Entry = TrackedActors[i];
			TrackedActors.RemoveAtSwap(i);
			FAvidScriptRuntimeHost::Get().DispatchActorEndPlayByHandle(
				Entry.OwningModuleId, Entry.ClassName, Entry.bHasEndPlay, Entry.PackedHandle);
			break;
		}
	}
}

void UAvidScriptWorldSubsystem::Tick(const float DeltaTime)
{
	Super::Tick(DeltaTime);
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();

	for (int32 i = TrackedActors.Num() - 1; i >= 0; --i)
	{
		FTrackedDynamicActor& Entry = TrackedActors[i];
		AActor* Actor = Entry.Actor.Get();
		if (!IsValid(Actor) || Actor->IsActorBeingDestroyed())
		{
			const FTrackedDynamicActor Copy = Entry;
			TrackedActors.RemoveAtSwap(i);
			Host.DispatchActorEndPlayByHandle(Copy.OwningModuleId, Copy.ClassName, Copy.bHasEndPlay, Copy.PackedHandle);
			continue;
		}

		if (!Entry.bBegunPlay)
		{
			Entry.bBegunPlay = true;
			if (Entry.bHasBeginPlay)
			{
				Host.DispatchActorBeginPlay(Actor);
			}
		}

		if (Entry.bHasTick && IsValid(Actor) && !Actor->IsActorBeingDestroyed())
		{
			Host.DispatchActorTick(Actor, DeltaTime);
		}
	}

	// Automatically drive all C# async Task / async void coroutines (DelaySeconds / DelayTicks)
	Host.PumpAllModulesFrame(DeltaTime);
}
