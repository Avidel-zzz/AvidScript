#pragma once

#include "CoreMinimal.h"

class FProperty;
class FRepLayout;
class UAvidScriptDynamicClass;
class UFunction;
class UObject;
class FLifetimeProperty;

enum class EAvidScriptRpcKind : uint8
{
	None = 0,
	Server,
	Client,
	NetMulticast
};

enum class EAvidScriptRpcCallPhase : uint8
{
	/** Executing the C# implementation handler locally (server/client execution or received RPC). */
	ExecuteHandler = 0,
	/** Checking whether the caller has authority to initiate network broadcast/replication of this RPC. */
	InitiateBroadcast
};

struct FAvidScriptReplicationStats
{
	uint64 PushModelDirtyMarks = 0;
	uint64 RepNotifiesDispatched = 0;
	uint64 RpcAuthorityAllowed = 0;
	uint64 RpcAuthorityRejected = 0;
};

/**
 * Native UE 5.8 Multiplayer Replication, PushModel, RepNotify, and RPC authority runtime
 * for AvidScript 2.2 dynamically synthesized UClasses (UAvidScriptDynamicClass).
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptReplication
{
public:
	/**
	 * Configures CDO replication defaults (AActor::SetReplicates / UActorComponent::SetIsReplicatedByDefault)
	 * and NumReplicatedProperties prior to UpdateCustomPropertyListForPostConstruction().
	 */
	static void ConfigureClassReplicationDefaults(
		UAvidScriptDynamicClass* DynClass,
		UObject* ClassDefaultObject,
		int32 OwnedReplicatedPropertyCount,
		bool bHasAnyNetRpc);

	/**
	 * Populates FLifetimeProperty entries for all CPF_Net properties owned by DynClass
	 * (PushModel enabled) plus any UBlueprintGeneratedClass ancestor classes.
	 */
	static void PopulateLifetimeReplicationList(
		const UAvidScriptDynamicClass* DynClass,
		TArray<FLifetimeProperty>& OutLifetimeProps);

	/** Returns true when PushModel support is compiled into this UE 5.8 build (WITH_PUSH_MODEL). */
	static bool IsPushModelCompiledIn();

	/** Returns true when PushModel is both compiled in and enabled via Net.IsPushModelEnabled. */
	static bool IsPushModelEnabled();

	/**
	 * Marks a replicated property dirty with UE 5.8 PushModel using its precomputed RepIndex.
	 * Gated on Game Thread, Server authority, and valid ClassReps bounds.
	 */
	static bool MarkPropertyDirtyByRepIndex(UObject* Object, int32 RepIndex);

	/** Marks a replicated FProperty dirty with UE 5.8 PushModel (Server authority gated). */
	static bool MarkPropertyDirty(UObject* Object, const FProperty* Property);

	/** Marks a replicated property dirty by FName with UE 5.8 PushModel (Server authority gated). */
	static bool MarkPropertyDirtyByName(UObject* Object, FName PropertyName);

	/** Classifies a UFunction's UE RPC direction flags (Server / Client / NetMulticast / None). */
	static EAvidScriptRpcKind ClassifyRpcFunction(const UFunction* Function);

	/**
	 * Fail-closed RPC authority validator for dynamic C# [UFunction(Server/Client/NetMulticast)].
	 * - ExecuteHandler:
	 *     - Server RPC: requires Server authority (HasAuthority() && NetMode != NM_Client).
	 *     - Client RPC: rejected on NM_DedicatedServer; allowed on Client / ListenServer / Standalone.
	 *     - NetMulticast RPC: allowed on Server authority and receiving Client proxies.
	 * - InitiateBroadcast:
	 *     - Server / Client / NetMulticast broadcast initiation requires Server authority.
	 */
	static bool ValidateRpcAuthority(
		const UObject* Context,
		const UFunction* Function,
		FString& OutRejectReason,
		EAvidScriptRpcCallPhase Phase = EAvidScriptRpcCallPhase::ExecuteHandler);

	/**
	 * Invokes an RPC UFunction on Context after enforcing ValidateRpcAuthority.
	 * Safely handles zero-frame UFunctions (ParmsSize == 0 -> nullptr) and fails closed on rejection.
	 */
	static bool InvokeRpcChecked(
		UObject* Context,
		UFunction* Function,
		void* Parms,
		FString& OutRejectReason);

	/**
	 * Dispatches a property's RepNotify (OnRep_*) UFunction on TargetObject, invoking the C# handler.
	 * Supports both 0-param OnRep_Foo() and 1-param OnRep_Foo(OldValue) signatures safely.
	 */
	static bool DispatchRepNotify(
		UObject* TargetObject,
		const FProperty* Property,
		const void* OptionalOldValuePtr = nullptr,
		FString* OptionalOutError = nullptr);

	/** Convenience overload resolving PropertyName on TargetObject->GetClass() before dispatching OnRep_*. */
	static bool DispatchRepNotifyByName(
		UObject* TargetObject,
		FName PropertyName,
		const void* OptionalOldValuePtr = nullptr,
		FString* OptionalOutError = nullptr);

	/**
	 * Serializes replicated properties from SourceObject into TargetObject via UE 5.8's native
	 * FRepLayout bitstream (SerializeObjectReplicatedProperties), preserves TargetObject's client
	 * ENetRole (swapping server/client roles cleanly), and dispatches OnRep_* callbacks for any
	 * dynamic CPF_RepNotify properties whose values changed.
	 */
	static bool ReplicateSnapshotAndDispatchRepNotifies(
		const FRepLayout& RepLayout,
		UObject* SourceObject,
		UObject* TargetObject,
		TArray<FName>* OutNotifiedProperties = nullptr,
		FString* OptionalOutError = nullptr);

	/** Diagnostics & automated test telemetry counters. */
	static FAvidScriptReplicationStats GetStats();
	static FString GetLastRpcRejectionReason();
	static void ResetStats();
};
