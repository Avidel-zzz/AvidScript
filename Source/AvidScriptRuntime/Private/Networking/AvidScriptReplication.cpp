#include "Networking/AvidScriptReplication.h"

#include "Components/ActorComponent.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/CriticalSection.h"
#include "Net/Core/PushModel/PushModel.h"
#include "Net/RepLayout.h"
#include "Serialization/BitReader.h"
#include "Serialization/BitWriter.h"
#include "UObject/CoreNet.h"
#include "UObject/UnrealType.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogAvidScriptReplication, Log, All);

namespace AvidScriptReplicationInternal
{
	static std::atomic<uint64> GPushModelDirtyMarks{ 0 };
	static std::atomic<uint64> GRepNotifiesDispatched{ 0 };
	static std::atomic<uint64> GRpcAuthorityAllowed{ 0 };
	static std::atomic<uint64> GRpcAuthorityRejected{ 0 };
	static FCriticalSection GRejectionReasonMutex;
	static FString GLastRpcRejectionReason;

	static void SetLastRejectionReason(const FString& Reason)
	{
		FScopeLock Lock(&GRejectionReasonMutex);
		GLastRpcRejectionReason = Reason;
	}

	static bool HasServerAuthorityForMutation(const UObject* Object)
	{
		if (const AActor* Actor = Cast<AActor>(Object))
		{
			return Actor->HasAuthority() && Actor->GetNetMode() != NM_Client;
		}
		if (const UActorComponent* Comp = Cast<UActorComponent>(Object))
		{
			if (const AActor* Owner = Comp->GetOwner())
			{
				return Owner->HasAuthority() && Owner->GetNetMode() != NM_Client;
			}
			return false;
		}
		if (const AActor* OuterActor = Object->GetTypedOuter<AActor>())
		{
			return OuterActor->HasAuthority() && OuterActor->GetNetMode() != NM_Client;
		}
		return true;
	}

	static void ResolveAuthorityContext(
		const UObject* Context,
		bool& bOutHasAuthority,
		ENetMode& OutNetMode,
		ENetRole& OutLocalRole)
	{
		bOutHasAuthority = false;
		OutNetMode = NM_Standalone;
		OutLocalRole = ROLE_None;

		if (const AActor* Actor = Cast<AActor>(Context))
		{
			bOutHasAuthority = Actor->HasAuthority();
			OutNetMode = Actor->GetNetMode();
			OutLocalRole = Actor->GetLocalRole();
			return;
		}

		if (const UActorComponent* Comp = Cast<UActorComponent>(Context))
		{
			if (const AActor* Owner = Comp->GetOwner())
			{
				bOutHasAuthority = Owner->HasAuthority();
				OutNetMode = Owner->GetNetMode();
				OutLocalRole = Owner->GetLocalRole();
			}
			return;
		}

		if (const AActor* OuterActor = Context->GetTypedOuter<AActor>())
		{
			bOutHasAuthority = OuterActor->HasAuthority();
			OutNetMode = OuterActor->GetNetMode();
			OutLocalRole = OuterActor->GetLocalRole();
		}
	}

	struct FRepNotifySnapshotEntry
	{
		const FProperty* Property = nullptr;
		uint8* OldValueBuffer = nullptr;
	};
}

void FAvidScriptReplication::ConfigureClassReplicationDefaults(
	UAvidScriptDynamicClass* DynClass,
	UObject* ClassDefaultObject,
	const int32 OwnedReplicatedPropertyCount,
	const bool bHasAnyNetRpc)
{
	if (DynClass == nullptr || ClassDefaultObject == nullptr)
	{
		return;
	}

	DynClass->NumReplicatedProperties = FMath::Max(0, OwnedReplicatedPropertyCount);

	bool bSuperHasReplicated = false;
	if (const UAvidScriptDynamicClass* SuperDyn = Cast<UAvidScriptDynamicClass>(DynClass->GetSuperClass()))
	{
		bSuperHasReplicated = SuperDyn->bHasReplicatedMembers;
	}

	DynClass->bHasReplicatedMembers = (OwnedReplicatedPropertyCount > 0) || bHasAnyNetRpc || bSuperHasReplicated;
	if (!DynClass->bHasReplicatedMembers)
	{
		return;
	}

	if (AActor* ActorCDO = Cast<AActor>(ClassDefaultObject))
	{
		// Safe on CDO: bActorInitialized is false and LocalRole is ROLE_Authority.
		// Calling before UpdateCustomPropertyListForPostConstruction() ensures spawned
		// instances inherit bReplicates == true and RemoteRole == ROLE_SimulatedProxy!
		ActorCDO->SetReplicates(true);
	}
	else if (UActorComponent* CompCDO = Cast<UActorComponent>(ClassDefaultObject))
	{
		// UActorComponent::SetIsReplicatedByDefault is protected and SetIsReplicated asserts on CDOs;
		// set the reflected UPROPERTY bReplicates directly so spawned components inherit replication cleanly.
		if (const FBoolProperty* RepProp = FindFProperty<FBoolProperty>(UActorComponent::StaticClass(), TEXT("bReplicates")))
		{
			RepProp->SetPropertyValue_InContainer(CompCDO, true);
		}
	}
}

void FAvidScriptReplication::PopulateLifetimeReplicationList(
	const UAvidScriptDynamicClass* DynClass,
	TArray<FLifetimeProperty>& OutLifetimeProps)
{
	if (DynClass == nullptr)
	{
		return;
	}

	for (TFieldIterator<FProperty> It(DynClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
	{
		const FProperty* Prop = *It;
		if (Prop != nullptr && (Prop->GetPropertyFlags() & CPF_Net) != 0)
		{
			if (DynClass->ClassReps.IsValidIndex(Prop->RepIndex))
			{
				const ELifetimeCondition Condition = Prop->GetBlueprintReplicationCondition();
				for (int32 ArrayIdx = 0; ArrayIdx < Prop->ArrayDim; ++ArrayIdx)
				{
					OutLifetimeProps.AddUnique(FLifetimeProperty(
						Prop->RepIndex + ArrayIdx,
						Condition,
						REPNOTIFY_OnChanged,
						/*bInIsPushBased=*/ true));
				}
			}
		}
	}

	if (const UBlueprintGeneratedClass* SuperBPClass = Cast<UBlueprintGeneratedClass>(DynClass->GetSuperStruct()))
	{
		SuperBPClass->GetLifetimeBlueprintReplicationList(OutLifetimeProps);
	}
}

bool FAvidScriptReplication::IsPushModelCompiledIn()
{
#if WITH_PUSH_MODEL
	return true;
#else
	return false;
#endif
}

bool FAvidScriptReplication::IsPushModelEnabled()
{
#if WITH_PUSH_MODEL
	return IS_PUSH_MODEL_ENABLED();
#else
	return false;
#endif
}

bool FAvidScriptReplication::MarkPropertyDirtyByRepIndex(UObject* Object, const int32 RepIndex)
{
	if (UNLIKELY(!IsInGameThread() || !IsValid(Object) || RepIndex < 0))
	{
		return false;
	}

	if (!AvidScriptReplicationInternal::HasServerAuthorityForMutation(Object))
	{
		return false;
	}

	const UClass* ObjClass = Object->GetClass();
	if (UNLIKELY(ObjClass == nullptr
		|| !ObjClass->HasAnyClassFlags(CLASS_ReplicationDataIsSetUp)
		|| !ObjClass->ClassReps.IsValidIndex(RepIndex)))
	{
		return false;
	}

#if WITH_PUSH_MODEL
	MARK_PROPERTY_DIRTY_UNSAFE(Object, RepIndex);
#endif

	AvidScriptReplicationInternal::GPushModelDirtyMarks.fetch_add(1, std::memory_order_relaxed);
	return true;
}

bool FAvidScriptReplication::MarkPropertyDirty(UObject* Object, const FProperty* Property)
{
	if (UNLIKELY(!IsValid(Object) || Property == nullptr || (Property->PropertyFlags & CPF_Net) == 0))
	{
		return false;
	}

	return MarkPropertyDirtyByRepIndex(Object, Property->RepIndex);
}

bool FAvidScriptReplication::MarkPropertyDirtyByName(UObject* Object, const FName PropertyName)
{
	if (!IsValid(Object) || PropertyName.IsNone())
	{
		return false;
	}

	const UClass* ObjClass = Object->GetClass();
	const FProperty* Prop = ObjClass != nullptr ? ObjClass->FindPropertyByName(PropertyName) : nullptr;
	return MarkPropertyDirty(Object, Prop);
}

EAvidScriptRpcKind FAvidScriptReplication::ClassifyRpcFunction(const UFunction* Function)
{
	if (Function == nullptr || (Function->FunctionFlags & FUNC_Net) == 0)
	{
		return EAvidScriptRpcKind::None;
	}
	if ((Function->FunctionFlags & FUNC_NetServer) != 0)
	{
		return EAvidScriptRpcKind::Server;
	}
	if ((Function->FunctionFlags & FUNC_NetClient) != 0)
	{
		return EAvidScriptRpcKind::Client;
	}
	if ((Function->FunctionFlags & FUNC_NetMulticast) != 0)
	{
		return EAvidScriptRpcKind::NetMulticast;
	}
	return EAvidScriptRpcKind::None;
}

bool FAvidScriptReplication::ValidateRpcAuthority(
	const UObject* Context,
	const UFunction* Function,
	FString& OutRejectReason,
	const EAvidScriptRpcCallPhase Phase)
{
	OutRejectReason.Reset();

	if (!IsValid(Context) || Function == nullptr)
	{
		OutRejectReason = TEXT("RPC authority check rejected: null or invalid UObject/UFunction.");
		AvidScriptReplicationInternal::GRpcAuthorityRejected.fetch_add(1, std::memory_order_relaxed);
		AvidScriptReplicationInternal::SetLastRejectionReason(OutRejectReason);
		return false;
	}

	const EAvidScriptRpcKind RpcKind = ClassifyRpcFunction(Function);
	if (RpcKind == EAvidScriptRpcKind::None)
	{
		return true;
	}

	bool bHasAuthority = false;
	ENetMode NetMode = NM_Standalone;
	ENetRole LocalRole = ROLE_None;
	AvidScriptReplicationInternal::ResolveAuthorityContext(Context, bHasAuthority, NetMode, LocalRole);

	const bool bIsServerAuthority = bHasAuthority && (NetMode != NM_Client);

	if (Phase == EAvidScriptRpcCallPhase::ExecuteHandler)
	{
		switch (RpcKind)
		{
		case EAvidScriptRpcKind::Server:
			if (!bIsServerAuthority)
			{
				OutRejectReason = FString::Printf(
					TEXT("Server RPC '%s' rejected on '%s': lacks Server authority (LocalRole=%d, NetMode=%d)."),
					*Function->GetName(),
					*Context->GetName(),
					static_cast<int32>(LocalRole),
					static_cast<int32>(NetMode));
				AvidScriptReplicationInternal::GRpcAuthorityRejected.fetch_add(1, std::memory_order_relaxed);
				AvidScriptReplicationInternal::SetLastRejectionReason(OutRejectReason);
				return false;
			}
			break;

		case EAvidScriptRpcKind::Client:
			if (NetMode == NM_DedicatedServer)
			{
				OutRejectReason = FString::Printf(
					TEXT("Client RPC '%s' rejected on '%s': cannot execute Client handler on DedicatedServer."),
					*Function->GetName(),
					*Context->GetName());
				AvidScriptReplicationInternal::GRpcAuthorityRejected.fetch_add(1, std::memory_order_relaxed);
				AvidScriptReplicationInternal::SetLastRejectionReason(OutRejectReason);
				return false;
			}
			break;

		case EAvidScriptRpcKind::NetMulticast:
			// Multicast handlers execute on Server authority as well as receiving Client proxies.
			break;

		default:
			break;
		}
	}
	else // EAvidScriptRpcCallPhase::InitiateBroadcast
	{
		if (!bIsServerAuthority)
		{
			const TCHAR* KindLabel = RpcKind == EAvidScriptRpcKind::Server
				? TEXT("Server")
				: (RpcKind == EAvidScriptRpcKind::Client ? TEXT("Client") : TEXT("NetMulticast"));
			OutRejectReason = FString::Printf(
				TEXT("%s RPC '%s' broadcast initiation rejected on '%s': lacks Server authority (LocalRole=%d, NetMode=%d)."),
				KindLabel,
				*Function->GetName(),
				*Context->GetName(),
				static_cast<int32>(LocalRole),
				static_cast<int32>(NetMode));
			AvidScriptReplicationInternal::GRpcAuthorityRejected.fetch_add(1, std::memory_order_relaxed);
			AvidScriptReplicationInternal::SetLastRejectionReason(OutRejectReason);
			return false;
		}
	}

	AvidScriptReplicationInternal::GRpcAuthorityAllowed.fetch_add(1, std::memory_order_relaxed);
	return true;
}

bool FAvidScriptReplication::InvokeRpcChecked(
	UObject* Context,
	UFunction* Function,
	void* Parms,
	FString& OutRejectReason)
{
	OutRejectReason.Reset();
	if (!IsInGameThread())
	{
		OutRejectReason = TEXT("InvokeRpcChecked rejected off Game Thread.");
		AvidScriptReplicationInternal::GRpcAuthorityRejected.fetch_add(1, std::memory_order_relaxed);
		AvidScriptReplicationInternal::SetLastRejectionReason(OutRejectReason);
		return false;
	}

	if (!ValidateRpcAuthority(Context, Function, OutRejectReason, EAvidScriptRpcCallPhase::ExecuteHandler))
	{
		UE_LOG(LogAvidScriptReplication, Warning, TEXT("%s"), *OutRejectReason);
		return false;
	}

	if (Function->ParmsSize == 0)
	{
		Context->ProcessEvent(Function, nullptr);
		return true;
	}

	if (Parms == nullptr)
	{
		OutRejectReason = FString::Printf(
			TEXT("InvokeRpcChecked failed for '%s': null Parms buffer for non-zero ParmsSize (%u)."),
			*Function->GetName(),
			Function->ParmsSize);
		UE_LOG(LogAvidScriptReplication, Warning, TEXT("%s"), *OutRejectReason);
		return false;
	}

	Context->ProcessEvent(Function, Parms);
	return true;
}

bool FAvidScriptReplication::DispatchRepNotify(
	UObject* TargetObject,
	const FProperty* Property,
	const void* OptionalOldValuePtr,
	FString* OptionalOutError)
{
	auto Fail = [&](const FString& Msg) -> bool
	{
		if (OptionalOutError != nullptr)
		{
			*OptionalOutError = Msg;
		}
		UE_LOG(LogAvidScriptReplication, Warning, TEXT("%s"), *Msg);
		return false;
	};

	if (!IsInGameThread())
	{
		return Fail(TEXT("DispatchRepNotify rejected off Game Thread."));
	}

	if (!IsValid(TargetObject) || Property == nullptr)
	{
		return Fail(TEXT("DispatchRepNotify failed: invalid TargetObject or null Property."));
	}

	if ((Property->PropertyFlags & CPF_Net) == 0
		|| (Property->PropertyFlags & CPF_RepNotify) == 0
		|| Property->RepNotifyFunc.IsNone())
	{
		return Fail(FString::Printf(
			TEXT("DispatchRepNotify failed: property '%s' on '%s' is not marked CPF_Net|CPF_RepNotify with a RepNotifyFunc."),
			*Property->GetName(),
			*TargetObject->GetName()));
	}

	UFunction* RepNotifyFunc = TargetObject->FindFunction(Property->RepNotifyFunc);
	if (RepNotifyFunc == nullptr)
	{
		return Fail(FString::Printf(
			TEXT("DispatchRepNotify failed: RepNotify function '%s' not found on '%s'."),
			*Property->RepNotifyFunc.ToString(),
			*TargetObject->GetName()));
	}

	if (RepNotifyFunc->NumParms == 0 || RepNotifyFunc->ParmsSize == 0)
	{
		// Zero-frame UFunction: ALWAYS pass nullptr (never InitializeStruct on zero size).
		TargetObject->ProcessEvent(RepNotifyFunc, nullptr);
		AvidScriptReplicationInternal::GRepNotifiesDispatched.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

	if (RepNotifyFunc->NumParms == 1)
	{
		uint8* ParmsBuf = static_cast<uint8*>(FMemory::Malloc(
			RepNotifyFunc->ParmsSize,
			FMath::Max<uint32>(RepNotifyFunc->GetMinAlignment(), 16u)));
		RepNotifyFunc->InitializeStruct(ParmsBuf);

		if (OptionalOldValuePtr != nullptr)
		{
			for (TFieldIterator<FProperty> It(RepNotifyFunc); It && (It->PropertyFlags & CPF_Parm); ++It)
			{
				const FProperty* FirstParm = *It;
				if (FirstParm != nullptr && FirstParm->SameType(Property))
				{
					FirstParm->CopyCompleteValue(FirstParm->ContainerPtrToValuePtr<void>(ParmsBuf), OptionalOldValuePtr);
				}
				break;
			}
		}

		TargetObject->ProcessEvent(RepNotifyFunc, ParmsBuf);
		RepNotifyFunc->DestroyStruct(ParmsBuf);
		FMemory::Free(ParmsBuf);

		AvidScriptReplicationInternal::GRepNotifiesDispatched.fetch_add(1, std::memory_order_relaxed);
		return true;
	}

	return Fail(FString::Printf(
		TEXT("DispatchRepNotify failed: RepNotify function '%s' has unsupported NumParms=%d (expected 0 or 1)."),
		*RepNotifyFunc->GetName(),
		RepNotifyFunc->NumParms));
}

bool FAvidScriptReplication::DispatchRepNotifyByName(
	UObject* TargetObject,
	const FName PropertyName,
	const void* OptionalOldValuePtr,
	FString* OptionalOutError)
{
	if (!IsValid(TargetObject) || PropertyName.IsNone())
	{
		if (OptionalOutError != nullptr)
		{
			*OptionalOutError = TEXT("DispatchRepNotifyByName failed: invalid TargetObject or empty PropertyName.");
		}
		return false;
	}

	const FProperty* Prop = TargetObject->GetClass()->FindPropertyByName(PropertyName);
	return DispatchRepNotify(TargetObject, Prop, OptionalOldValuePtr, OptionalOutError);
}

bool FAvidScriptReplication::ReplicateSnapshotAndDispatchRepNotifies(
	const FRepLayout& RepLayout,
	UObject* SourceObject,
	UObject* TargetObject,
	TArray<FName>* OutNotifiedProperties,
	FString* OptionalOutError)
{
	auto Fail = [&](const FString& Msg) -> bool
	{
		if (OptionalOutError != nullptr)
		{
			*OptionalOutError = Msg;
		}
		UE_LOG(LogAvidScriptReplication, Warning, TEXT("%s"), *Msg);
		return false;
	};

	if (!IsInGameThread())
	{
		return Fail(TEXT("ReplicateSnapshotAndDispatchRepNotifies rejected off Game Thread."));
	}
	if (!IsValid(SourceObject) || !IsValid(TargetObject))
	{
		return Fail(TEXT("ReplicateSnapshotAndDispatchRepNotifies failed: invalid SourceObject or TargetObject."));
	}
	if (SourceObject->GetClass() != TargetObject->GetClass())
	{
		return Fail(TEXT("ReplicateSnapshotAndDispatchRepNotifies failed: SourceObject and TargetObject classes differ."));
	}
	if (RepLayout.IsEmpty())
	{
		return Fail(TEXT("ReplicateSnapshotAndDispatchRepNotifies failed: FRepLayout is empty."));
	}

	// Snapshot pre-replication values of dynamic RepNotify properties on TargetObject.
	TArray<AvidScriptReplicationInternal::FRepNotifySnapshotEntry> Snapshots;
	for (const UClass* Cur = TargetObject->GetClass(); Cur != nullptr; Cur = Cur->GetSuperClass())
	{
		if (Cast<UAvidScriptDynamicClass>(Cur) == nullptr)
		{
			break;
		}
		for (TFieldIterator<FProperty> It(Cur, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			const FProperty* Prop = *It;
			if (Prop != nullptr
				&& (Prop->PropertyFlags & (CPF_Net | CPF_RepNotify)) == (CPF_Net | CPF_RepNotify)
				&& !Prop->RepNotifyFunc.IsNone())
			{
				const int32 PropSize = Prop->GetSize();
				if (PropSize > 0)
				{
					uint8* OldBuf = static_cast<uint8*>(FMemory::Malloc(PropSize, FMath::Max<uint32>(Prop->GetMinAlignment(), 16u)));
					Prop->InitializeValue(OldBuf);
					Prop->CopyCompleteValue(OldBuf, Prop->ContainerPtrToValuePtr<void>(TargetObject));
					Snapshots.Add({ Prop, OldBuf });
				}
			}
		}
	}

	auto FreeSnapshots = [&]()
	{
		for (AvidScriptReplicationInternal::FRepNotifySnapshotEntry& Entry : Snapshots)
		{
			if (Entry.Property != nullptr && Entry.OldValueBuffer != nullptr)
			{
				Entry.Property->DestroyValue(Entry.OldValueBuffer);
				FMemory::Free(Entry.OldValueBuffer);
				Entry.OldValueBuffer = nullptr;
			}
		}
		Snapshots.Reset();
	};

	AActor* TargetActor = Cast<AActor>(TargetObject);
	const ENetRole SavedTargetRole = TargetActor != nullptr ? TargetActor->GetLocalRole() : ROLE_None;

	// Serialize SourceObject -> wire bitstream -> deserialize into TargetObject using native UE 5.8 FRepLayout.
	FBitWriter WireWriter(0, /*bAllowResize=*/ true);
	RepLayout.SerializeObjectReplicatedProperties(SourceObject, WireWriter);
	if (WireWriter.IsError())
	{
		FreeSnapshots();
		return Fail(TEXT("ReplicateSnapshotAndDispatchRepNotifies failed while serializing SourceObject via FRepLayout."));
	}

	FBitReader WireReader(WireWriter.GetData(), WireWriter.GetNumBits());
	RepLayout.SerializeObjectReplicatedProperties(TargetObject, WireReader);
	if (WireReader.IsError())
	{
		FreeSnapshots();
		return Fail(TEXT("ReplicateSnapshotAndDispatchRepNotifies failed while deserializing TargetObject via FRepLayout."));
	}

	// Preserve client proxy role semantics (matching UE FRepLayout::ReceiveProperties role swap).
	if (TargetActor != nullptr && SavedTargetRole < ROLE_Authority)
	{
		if (TargetActor->GetLocalRole() == ROLE_Authority)
		{
			TargetActor->SwapRoles();
		}
		if (TargetActor->GetLocalRole() != SavedTargetRole)
		{
			TargetActor->SetRole(SavedTargetRole);
		}
	}

	// Dispatch RepNotify callbacks into C# for every RepNotify property whose value changed!
	bool bAllNotifiesOk = true;
	for (const AvidScriptReplicationInternal::FRepNotifySnapshotEntry& Entry : Snapshots)
	{
		const void* NewValPtr = Entry.Property->ContainerPtrToValuePtr<void>(TargetObject);
		if (!Entry.Property->Identical(Entry.OldValueBuffer, NewValPtr))
		{
			FString NotifyErr;
			if (DispatchRepNotify(TargetObject, Entry.Property, Entry.OldValueBuffer, &NotifyErr))
			{
				if (OutNotifiedProperties != nullptr)
				{
					OutNotifiedProperties->Add(Entry.Property->GetFName());
				}
			}
			else
			{
				bAllNotifiesOk = false;
				if (OptionalOutError != nullptr && OptionalOutError->IsEmpty())
				{
					*OptionalOutError = NotifyErr;
				}
			}
		}
	}

	FreeSnapshots();
	return bAllNotifiesOk;
}

FAvidScriptReplicationStats FAvidScriptReplication::GetStats()
{
	FAvidScriptReplicationStats Out;
	Out.PushModelDirtyMarks = AvidScriptReplicationInternal::GPushModelDirtyMarks.load(std::memory_order_relaxed);
	Out.RepNotifiesDispatched = AvidScriptReplicationInternal::GRepNotifiesDispatched.load(std::memory_order_relaxed);
	Out.RpcAuthorityAllowed = AvidScriptReplicationInternal::GRpcAuthorityAllowed.load(std::memory_order_relaxed);
	Out.RpcAuthorityRejected = AvidScriptReplicationInternal::GRpcAuthorityRejected.load(std::memory_order_relaxed);
	return Out;
}

FString FAvidScriptReplication::GetLastRpcRejectionReason()
{
	FScopeLock Lock(&AvidScriptReplicationInternal::GRejectionReasonMutex);
	return AvidScriptReplicationInternal::GLastRpcRejectionReason;
}

void FAvidScriptReplication::ResetStats()
{
	AvidScriptReplicationInternal::GPushModelDirtyMarks.store(0, std::memory_order_relaxed);
	AvidScriptReplicationInternal::GRepNotifiesDispatched.store(0, std::memory_order_relaxed);
	AvidScriptReplicationInternal::GRpcAuthorityAllowed.store(0, std::memory_order_relaxed);
	AvidScriptReplicationInternal::GRpcAuthorityRejected.store(0, std::memory_order_relaxed);
	AvidScriptReplicationInternal::SetLastRejectionReason(FString());
}
