#if WITH_DEV_AUTOMATION_TESTS

#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Net/RepLayout.h"
#include "Networking/AvidScriptReplication.h"
#include "Runtime/AvidScriptRuntimeHost.h"
#include "UObject/CoreNet.h"
#include "UObject/UnrealType.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptNetworkingReplicationAndRpcTest,
	"AvidScript.Networking.DynamicReplicationPushModelAndRpc",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptNetworkingReplicationAndRpcTest::RunTest(const FString& Parameters)
{
	// ------------------------------------------------------------------
	// 1. Verify backward-compatible avidscript2.dynamic_types JSON parsing
	//    (both legacy `replicated_using`-only JSON and explicit `replicated` bool)
	// ------------------------------------------------------------------
	{
		const FString MetadataJson = TEXT(R"JSON({
			"schema": "avidscript2.dynamic_types.v1",
			"classes": [
				{
					"name": "AAvid22JsonCompatActor",
					"base_class": "AActor",
					"properties": [
						{ "name": "LegacyRepNotify", "type": "float", "replicated_using": "OnRep_Legacy" },
						{ "name": "ExplicitRepOnly", "type": "int", "replicated": true },
						{ "name": "LocalOnly", "type": "int" }
					],
					"functions": []
				}
			]
		})JSON");

		TArray<FAvidScriptDynamicClassSpec> ParsedSpecs;
		FString ParseErr;
		TestTrue(TEXT("Dynamic types metadata JSON parses cleanly"),
			FAvidScriptDynamicTypeRegistry::ParseMetadataJson(MetadataJson, ParsedSpecs, ParseErr));
		if (ParsedSpecs.Num() == 1 && ParsedSpecs[0].Properties.Num() == 3)
		{
			TestTrue(TEXT("Legacy replicated_using implies bReplicated == true"), ParsedSpecs[0].Properties[0].bReplicated);
			TestEqual(TEXT("Legacy replicated_using preserved"), ParsedSpecs[0].Properties[0].ReplicatedUsing, FString(TEXT("OnRep_Legacy")));
			TestTrue(TEXT("Explicit replicated:true parsed"), ParsedSpecs[0].Properties[1].bReplicated);
			TestTrue(TEXT("Explicit replicated:true has empty ReplicatedUsing"), ParsedSpecs[0].Properties[1].ReplicatedUsing.IsEmpty());
			TestFalse(TEXT("Non-replicated property defaults to bReplicated == false"), ParsedSpecs[0].Properties[2].bReplicated);
		}
		else
		{
			AddError(FString::Printf(TEXT("Unexpected parsed spec shape: %s"), *ParseErr));
			return false;
		}
	}

	// ------------------------------------------------------------------
	// 2. Compile real C# 12 replicated [UClass] Actor with RepNotify,
	//    Replicated properties, and Server / Client / NetMulticast RPCs
	// ------------------------------------------------------------------
	const FString ModuleId = TEXT("Avid22NetworkingTestModule");
	const FName ActorClassName(TEXT("AAvid22NetSoldier"));

	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	Host.UnloadModule(ModuleId);
	FAvidScriptDynamicTypeRegistry::Get().UnregisterClass(ActorClassName);
	FAvidScriptReplication::ResetStats();

	const FString NetActorCs = TEXT(R"CS(
using AvidScript;

[UClass(Blueprintable = true, BlueprintType = true)]
public class AAvid22NetSoldier : AvidActor
{
    private int _repNotifyCount;
    private float _lastNotifiedHealth;
    private int _serverRpcCount;
    private int _clientRpcCount;
    private float _lastClientDamage;
    private int _multicastRpcCount;
    private int _lastMulticastVfx;

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, ReplicatedUsing = nameof(OnRep_Health), Category = "Combat")]
    public float Health { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Replicated = true, Category = "Combat")]
    public int Ammo { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Replicated = true, Category = "Combat")]
    public string Callsign { get; set; }

    [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Local")]
    public int LocalOnlyCounter { get; set; }

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public void OnRep_Health()
    {
        _repNotifyCount = _repNotifyCount + 1;
        _lastNotifiedHealth = Health;
    }

    [UFunction(Server = true, Reliable = true, Category = "Networking")]
    public void Server_ApplyDamage(float amount, int ammoUsed, string newCallsign)
    {
        _serverRpcCount = _serverRpcCount + 1;
        Health = Health - amount;
        Ammo = Ammo - ammoUsed;
        Callsign = newCallsign;
    }

    [UFunction(Client = true, Reliable = true, Category = "Networking")]
    public void Client_ShowHitMarker(float dmg)
    {
        _clientRpcCount = _clientRpcCount + 1;
        _lastClientDamage = dmg;
    }

    [UFunction(NetMulticast = true, Reliable = true, Category = "Networking")]
    public void Multicast_PlayImpactVfx(int vfxId)
    {
        _multicastRpcCount = _multicastRpcCount + 1;
        _lastMulticastVfx = vfxId;
    }

    [UFunction(BlueprintCallable = true, Category = "Local")]
    public void TouchNonReplicated(int delta)
    {
        LocalOnlyCounter = LocalOnlyCounter + delta;
    }

    [UFunction(BlueprintCallable = true, Category = "Combat")]
    public void WriteSameHealth()
    {
        float same = Health;
        Health = same;
    }

    [UFunction(BlueprintCallable = true)]
    public int GetRepNotifyCount() => _repNotifyCount;

    [UFunction(BlueprintCallable = true)]
    public float GetLastNotifiedHealth() => _lastNotifiedHealth;

    [UFunction(BlueprintCallable = true)]
    public int GetServerRpcCount() => _serverRpcCount;

    [UFunction(BlueprintCallable = true)]
    public int GetClientRpcCount() => _clientRpcCount;

    [UFunction(BlueprintCallable = true)]
    public float GetLastClientDamage() => _lastClientDamage;

    [UFunction(BlueprintCallable = true)]
    public int GetMulticastRpcCount() => _multicastRpcCount;

    [UFunction(BlueprintCallable = true)]
    public int GetLastMulticastVfx() => _lastMulticastVfx;
}
)CS");

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	FString Error;
	if (!TestTrue(
			TEXT("C# 12 replicated Actor compiles and hot-reloads cleanly"),
			Daemon.CompileAndHotReload(ModuleId, TEXT("AAvid22NetSoldier.cs"), NetActorCs, CompileRes, ReloadRes, Error)))
	{
		AddError(FString::Printf(TEXT("Compile/Load failed: %s"), *Error));
		return false;
	}

	UWorld* ServerWorld = nullptr;
	UWorld* ClientWorld = nullptr;
	AActor* ServerActor = nullptr;
	AActor* ClientActor = nullptr;

	IConsoleVariable* PushModelCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Net.IsPushModelEnabled"));
	const bool bOrigPushModelEnabled = PushModelCVar != nullptr ? PushModelCVar->GetBool() : false;

	ON_SCOPE_EXIT
	{
		if (PushModelCVar != nullptr)
		{
			PushModelCVar->SetWithCurrentPriority(bOrigPushModelEnabled);
		}
		if (ServerActor != nullptr)
		{
			ServerActor->Destroy();
		}
		if (ClientActor != nullptr)
		{
			ClientActor->Destroy();
		}
		if (ServerWorld != nullptr)
		{
			GEngine->DestroyWorldContext(ServerWorld);
			ServerWorld->DestroyWorld(false);
		}
		if (ClientWorld != nullptr)
		{
			GEngine->DestroyWorldContext(ClientWorld);
			ClientWorld->DestroyWorld(false);
		}
		Host.UnloadModule(ModuleId);
		FAvidScriptDynamicTypeRegistry::Get().UnregisterClass(ActorClassName);
	};

	// ------------------------------------------------------------------
	// 3. Verify synthesized UE 5.8 FProperty flags, ClassReps, CDO replication,
	//    RPC UFunction flags, FClassNetCache, and PushModel FRepLayout!
	// ------------------------------------------------------------------
	UAvidScriptDynamicClass* NetClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(ActorClassName);
	if (!TestNotNull(TEXT("AAvid22NetSoldier dynamic UClass registered"), NetClass))
	{
		return false;
	}

	TestTrue(TEXT("Dynamic UClass has CLASS_ReplicationDataIsSetUp"), NetClass->HasAnyClassFlags(CLASS_ReplicationDataIsSetUp));
	TestTrue(TEXT("Dynamic UClass marks bHasReplicatedMembers == true"), NetClass->bHasReplicatedMembers);
	TestEqual(TEXT("Dynamic UClass NumReplicatedProperties == 3"), NetClass->NumReplicatedProperties, 3);

	AActor* ClassCDO = Cast<AActor>(NetClass->GetDefaultObject());
	TestNotNull(TEXT("Dynamic Actor CDO exists"), ClassCDO);
	if (ClassCDO != nullptr)
	{
		TestTrue(TEXT("Dynamic Actor CDO has GetIsReplicated() == true"), ClassCDO->GetIsReplicated());
		TestEqual(TEXT("Dynamic Actor CDO RemoteRole == ROLE_SimulatedProxy"),
			static_cast<int32>(ClassCDO->GetRemoteRole()), static_cast<int32>(ROLE_SimulatedProxy));
	}

	FFloatProperty* HealthProp = FindFProperty<FFloatProperty>(NetClass, TEXT("Health"));
	FIntProperty* AmmoProp = FindFProperty<FIntProperty>(NetClass, TEXT("Ammo"));
	FStrProperty* CallsignProp = FindFProperty<FStrProperty>(NetClass, TEXT("Callsign"));
	FIntProperty* LocalCounterProp = FindFProperty<FIntProperty>(NetClass, TEXT("LocalOnlyCounter"));

	if (!TestNotNull(TEXT("Health FFloatProperty exists"), HealthProp)
		|| !TestNotNull(TEXT("Ammo FIntProperty exists"), AmmoProp)
		|| !TestNotNull(TEXT("Callsign FStrProperty exists"), CallsignProp)
		|| !TestNotNull(TEXT("LocalOnlyCounter FIntProperty exists"), LocalCounterProp))
	{
		return false;
	}

	TestTrue(TEXT("Health has CPF_Net | CPF_RepNotify"), HealthProp->HasAllPropertyFlags(CPF_Net | CPF_RepNotify));
	TestEqual(TEXT("Health RepNotifyFunc == OnRep_Health"), HealthProp->RepNotifyFunc, FName(TEXT("OnRep_Health")));
	TestTrue(TEXT("Ammo has CPF_Net"), AmmoProp->HasAnyPropertyFlags(CPF_Net));
	TestFalse(TEXT("Ammo does not have CPF_RepNotify"), AmmoProp->HasAnyPropertyFlags(CPF_RepNotify));
	TestTrue(TEXT("Callsign has CPF_Net"), CallsignProp->HasAnyPropertyFlags(CPF_Net));
	TestFalse(TEXT("LocalOnlyCounter does not have CPF_Net"), LocalCounterProp->HasAnyPropertyFlags(CPF_Net));

	// Verify ClassReps & FirstOwnedClassRep
	TestTrue(TEXT("Health RepIndex >= FirstOwnedClassRep"), HealthProp->RepIndex >= NetClass->FirstOwnedClassRep);
	TestTrue(TEXT("Health in ClassReps at HealthProp->RepIndex"),
		NetClass->ClassReps.IsValidIndex(HealthProp->RepIndex) && NetClass->ClassReps[HealthProp->RepIndex].Property == HealthProp);
	TestTrue(TEXT("Ammo in ClassReps at AmmoProp->RepIndex"),
		NetClass->ClassReps.IsValidIndex(AmmoProp->RepIndex) && NetClass->ClassReps[AmmoProp->RepIndex].Property == AmmoProp);
	TestTrue(TEXT("Callsign in ClassReps at CallsignProp->RepIndex"),
		NetClass->ClassReps.IsValidIndex(CallsignProp->RepIndex) && NetClass->ClassReps[CallsignProp->RepIndex].Property == CallsignProp);

	// Verify RPC UFunction flags & NetFields registration
	UFunction* ServerRpcFunc = NetClass->FindFunctionByName(TEXT("Server_ApplyDamage"));
	UFunction* ClientRpcFunc = NetClass->FindFunctionByName(TEXT("Client_ShowHitMarker"));
	UFunction* MulticastRpcFunc = NetClass->FindFunctionByName(TEXT("Multicast_PlayImpactVfx"));
	UFunction* OnRepHealthFunc = NetClass->FindFunctionByName(TEXT("OnRep_Health"));
	if (!TestNotNull(TEXT("Server_ApplyDamage UFunction exists"), ServerRpcFunc)
		|| !TestNotNull(TEXT("Client_ShowHitMarker UFunction exists"), ClientRpcFunc)
		|| !TestNotNull(TEXT("Multicast_PlayImpactVfx UFunction exists"), MulticastRpcFunc)
		|| !TestNotNull(TEXT("OnRep_Health UFunction exists"), OnRepHealthFunc))
	{
		return false;
	}

	TestTrue(TEXT("Server RPC has FUNC_Net | FUNC_NetServer | FUNC_NetReliable"),
		ServerRpcFunc->HasAllFunctionFlags(FUNC_Net | FUNC_NetServer | FUNC_NetReliable));
	TestFalse(TEXT("Server RPC does not have Client/Multicast flags"),
		ServerRpcFunc->HasAnyFunctionFlags(FUNC_NetClient | FUNC_NetMulticast));

	TestTrue(TEXT("Client RPC has FUNC_Net | FUNC_NetClient | FUNC_NetReliable"),
		ClientRpcFunc->HasAllFunctionFlags(FUNC_Net | FUNC_NetClient | FUNC_NetReliable));
	TestFalse(TEXT("Client RPC does not have Server/Multicast flags"),
		ClientRpcFunc->HasAnyFunctionFlags(FUNC_NetServer | FUNC_NetMulticast));

	TestTrue(TEXT("Multicast RPC has FUNC_Net | FUNC_NetMulticast | FUNC_NetReliable"),
		MulticastRpcFunc->HasAllFunctionFlags(FUNC_Net | FUNC_NetMulticast | FUNC_NetReliable));
	TestFalse(TEXT("Multicast RPC does not have Server/Client flags"),
		MulticastRpcFunc->HasAnyFunctionFlags(FUNC_NetServer | FUNC_NetClient));

	TestTrue(TEXT("Server RPC registered in UClass::NetFields"), NetClass->NetFields.Contains(ServerRpcFunc));
	TestTrue(TEXT("Client RPC registered in UClass::NetFields"), NetClass->NetFields.Contains(ClientRpcFunc));
	TestTrue(TEXT("Multicast RPC registered in UClass::NetFields"), NetClass->NetFields.Contains(MulticastRpcFunc));

	// Verify UE 5.8 FClassNetCacheMgr indexes all dynamic replicated properties & RPCs cleanly!
	{
		FClassNetCacheMgr NetCacheMgr;
		const FClassNetCache* ClassNetCache = NetCacheMgr.GetClassNetCache(NetClass);
		if (TestNotNull(TEXT("UE FClassNetCache built for dynamic class"), ClassNetCache))
		{
			TestNotNull(TEXT("FClassNetCache contains Health"), ClassNetCache->GetFromField(HealthProp));
			TestNotNull(TEXT("FClassNetCache contains Ammo"), ClassNetCache->GetFromField(AmmoProp));
			TestNotNull(TEXT("FClassNetCache contains Callsign"), ClassNetCache->GetFromField(CallsignProp));
			TestNotNull(TEXT("FClassNetCache contains Server_ApplyDamage"), ClassNetCache->GetFromField(ServerRpcFunc));
			TestNotNull(TEXT("FClassNetCache contains Client_ShowHitMarker"), ClassNetCache->GetFromField(ClientRpcFunc));
			TestNotNull(TEXT("FClassNetCache contains Multicast_PlayImpactVfx"), ClassNetCache->GetFromField(MulticastRpcFunc));
		}
	}

	// Enable UE PushModel CVar and build a real UE 5.8 FRepLayout from our dynamic class!
	if (PushModelCVar != nullptr)
	{
		PushModelCVar->SetWithCurrentPriority(true);
	}

	TSharedPtr<FRepLayout> RepLayout = FRepLayout::CreateFromClass(NetClass);
	if (!TestTrue(TEXT("Native UE 5.8 FRepLayout::CreateFromClass succeeded"), RepLayout.IsValid() && !RepLayout->IsEmpty()))
	{
		return false;
	}
	TestTrue(TEXT("FRepLayout parent at HealthProp->RepIndex is HealthProp"),
		RepLayout->GetParentProperty(HealthProp->RepIndex) == HealthProp);
	TestTrue(TEXT("FRepLayout parent at AmmoProp->RepIndex is AmmoProp"),
		RepLayout->GetParentProperty(AmmoProp->RepIndex) == AmmoProp);
	TestTrue(TEXT("FRepLayout parent at CallsignProp->RepIndex is CallsignProp"),
		RepLayout->GetParentProperty(CallsignProp->RepIndex) == CallsignProp);

#if WITH_PUSH_MODEL
	if (FAvidScriptReplication::IsPushModelEnabled())
	{
		TestTrue(TEXT("Health registered as UE PushModel property in FRepLayout"), RepLayout->IsPushModelProperty(HealthProp->RepIndex));
		TestTrue(TEXT("Ammo registered as UE PushModel property in FRepLayout"), RepLayout->IsPushModelProperty(AmmoProp->RepIndex));
		TestTrue(TEXT("Callsign registered as UE PushModel property in FRepLayout"), RepLayout->IsPushModelProperty(CallsignProp->RepIndex));
		TestTrue(TEXT("Dynamic Actor FRepLayout achieves FullPushProperties"),
			EnumHasAnyFlags(RepLayout->GetFlags(), ERepLayoutFlags::FullPushProperties));
	}
#endif

	// ------------------------------------------------------------------
	// 4. Spawn live Server & Client actors across two separate UWorlds,
	//    test PushModel dirty marks, fail-closed RPC authority,
	//    FRepLayout wire replication, and OnRep_Health C# dispatch!
	// ------------------------------------------------------------------
	ServerWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptNetServerWorld"));
	FWorldContext& ServerCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	ServerCtx.SetCurrentWorld(ServerWorld);
	ServerWorld->InitializeActorsForPlay(FURL());
	ServerWorld->BeginPlay();

	ClientWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptNetClientWorld"));
	FWorldContext& ClientCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	ClientCtx.SetCurrentWorld(ClientWorld);
	ClientWorld->InitializeActorsForPlay(FURL());
	ClientWorld->BeginPlay();

	ServerActor = ServerWorld->SpawnActor<AActor>(NetClass, FVector::ZeroVector, FRotator::ZeroRotator);
	ClientActor = ClientWorld->SpawnActor<AActor>(NetClass, FVector::ZeroVector, FRotator::ZeroRotator);
	if (!TestNotNull(TEXT("Spawned ServerActor"), ServerActor) || !TestNotNull(TEXT("Spawned ClientActor"), ClientActor))
	{
		return false;
	}

	TestTrue(TEXT("Spawned ServerActor inherited GetIsReplicated() == true"), ServerActor->GetIsReplicated());
	TestTrue(TEXT("Spawned ClientActor inherited GetIsReplicated() == true"), ClientActor->GetIsReplicated());

	// Configure ServerActor (Authority) vs ClientActor (SimulatedProxy)
	HealthProp->SetPropertyValue_InContainer(ServerActor, 100.0f);
	AmmoProp->SetPropertyValue_InContainer(ServerActor, 30);
	CallsignProp->SetPropertyValue_InContainer(ServerActor, TEXT("Vanguard"));
	LocalCounterProp->SetPropertyValue_InContainer(ServerActor, 1);

	ClientActor->SetRole(ROLE_SimulatedProxy);
	HealthProp->SetPropertyValue_InContainer(ClientActor, 100.0f);
	AmmoProp->SetPropertyValue_InContainer(ClientActor, 30);
	CallsignProp->SetPropertyValue_InContainer(ClientActor, TEXT("Vanguard"));
	LocalCounterProp->SetPropertyValue_InContainer(ClientActor, 777);

	auto CallGetterI32 = [&](AActor* Target, const TCHAR* FuncName) -> int32
	{
		UFunction* Fn = NetClass->FindFunctionByName(FuncName);
		if (Fn == nullptr) return -9999;
		struct { int32 Ret = 0; } P;
		Target->ProcessEvent(Fn, &P);
		return P.Ret;
	};
	auto CallGetterF32 = [&](AActor* Target, const TCHAR* FuncName) -> float
	{
		UFunction* Fn = NetClass->FindFunctionByName(FuncName);
		if (Fn == nullptr) return -9999.0f;
		struct { float Ret = 0.0f; } P;
		Target->ProcessEvent(Fn, &P);
		return P.Ret;
	};

	// 4a. Non-replicated property write & identical-value write emit ZERO PushModel dirty marks
	FAvidScriptReplication::ResetStats();
	if (UFunction* TouchFn = NetClass->FindFunctionByName(TEXT("TouchNonReplicated")))
	{
		struct { int32 Delta = 5; } P;
		ServerActor->ProcessEvent(TouchFn, &P);
		TestEqual(TEXT("Non-replicated LocalOnlyCounter updated to 6"), LocalCounterProp->GetPropertyValue_InContainer(ServerActor), 6);
		TestEqual(TEXT("Non-replicated write emitted 0 PushModel dirty marks"),
			static_cast<int64>(FAvidScriptReplication::GetStats().PushModelDirtyMarks), int64(0));
	}
	if (UFunction* SameHealthFn = NetClass->FindFunctionByName(TEXT("WriteSameHealth")))
	{
		ServerActor->ProcessEvent(SameHealthFn, nullptr);
		TestEqual(TEXT("No-op identical write emitted 0 PushModel dirty marks"),
			static_cast<int64>(FAvidScriptReplication::GetStats().PushModelDirtyMarks), int64(0));
	}

	// 4b. Authorized Server RPC executes on ServerActor and marks all 3 mutated replicated properties dirty via PushModel
	struct FServerApplyDamageParams
	{
		float Amount = 0.0f;
		int32 AmmoUsed = 0;
		FString NewCallsign;
	};
	TestEqual(TEXT("Server_ApplyDamage ParmsSize matches struct layout"),
		static_cast<int32>(ServerRpcFunc->ParmsSize), static_cast<int32>(sizeof(FServerApplyDamageParams)));

	{
		FServerApplyDamageParams SrvParams{ 37.5f, 6, TEXT("Ghost-1") };
		FString RejectReason;
		TestTrue(TEXT("Server RPC allowed & executed on ROLE_Authority ServerActor"),
			FAvidScriptReplication::InvokeRpcChecked(ServerActor, ServerRpcFunc, &SrvParams, RejectReason));
		TestTrue(TEXT("Server RPC produced empty RejectReason"), RejectReason.IsEmpty());
		TestEqual(TEXT("ServerActor Health mutated to 62.5"), HealthProp->GetPropertyValue_InContainer(ServerActor), 62.5f);
		TestEqual(TEXT("ServerActor Ammo mutated to 24"), AmmoProp->GetPropertyValue_InContainer(ServerActor), 24);
		TestEqual(TEXT("ServerActor Callsign mutated to Ghost-1"), CallsignProp->GetPropertyValue_InContainer(ServerActor), FString(TEXT("Ghost-1")));
		TestEqual(TEXT("ServerActor C# _serverRpcCount == 1"), CallGetterI32(ServerActor, TEXT("GetServerRpcCount")), 1);
		TestEqual(TEXT("Mutating 3 replicated properties triggered exactly 3 PushModel dirty marks"),
			static_cast<int64>(FAvidScriptReplication::GetStats().PushModelDirtyMarks), int64(3));
	}

	// 4c. Fail-closed RPC authority checks on non-authority ClientActor (ROLE_SimulatedProxy)
	{
		FString RejectReason;
		TestFalse(TEXT("ValidateRpcAuthority rejects Server RPC on ROLE_SimulatedProxy"),
			FAvidScriptReplication::ValidateRpcAuthority(ClientActor, ServerRpcFunc, RejectReason));
		TestTrue(TEXT("Rejection reason mentions Server authority"), RejectReason.Contains(TEXT("Server authority")));

		FServerApplyDamageParams IllegalParams{ 50.0f, 10, TEXT("Spoofed") };
		TestFalse(TEXT("InvokeRpcChecked rejects illegal Server RPC on ClientActor"),
			FAvidScriptReplication::InvokeRpcChecked(ClientActor, ServerRpcFunc, &IllegalParams, RejectReason));

		// Also verify UE 5.8's own ProcessEvent absorbs illegal Server RPC on ROLE_SimulatedProxy!
		ClientActor->ProcessEvent(ServerRpcFunc, &IllegalParams);

		TestEqual(TEXT("ClientActor Health untouched after rejected Server RPC"), HealthProp->GetPropertyValue_InContainer(ClientActor), 100.0f);
		TestEqual(TEXT("ClientActor Ammo untouched after rejected Server RPC"), AmmoProp->GetPropertyValue_InContainer(ClientActor), 30);
		TestEqual(TEXT("ClientActor Callsign untouched after rejected Server RPC"), CallsignProp->GetPropertyValue_InContainer(ClientActor), FString(TEXT("Vanguard")));
		TestEqual(TEXT("ClientActor C# _serverRpcCount remains 0"), CallGetterI32(ClientActor, TEXT("GetServerRpcCount")), 0);

		// Multicast broadcast initiation requires Server authority
		TestFalse(TEXT("Client proxy rejected for NetMulticast InitiateBroadcast"),
			FAvidScriptReplication::ValidateRpcAuthority(ClientActor, MulticastRpcFunc, RejectReason, EAvidScriptRpcCallPhase::InitiateBroadcast));
		TestTrue(TEXT("Server authority allowed for NetMulticast InitiateBroadcast"),
			FAvidScriptReplication::ValidateRpcAuthority(ServerActor, MulticastRpcFunc, RejectReason, EAvidScriptRpcCallPhase::InitiateBroadcast));
	}

	// 4d. Real UE 5.8 FRepLayout bitstream replication from ServerWorld -> ClientWorld
	//     + automatic OnRep_Health C# callback dispatch!
	{
		TArray<FName> NotifiedProps;
		FString RepErr;
		TestTrue(TEXT("FRepLayout snapshot replication ServerActor -> ClientActor succeeded"),
			FAvidScriptReplication::ReplicateSnapshotAndDispatchRepNotifies(*RepLayout, ServerActor, ClientActor, &NotifiedProps, &RepErr));
		TestTrue(TEXT("No replication error"), RepErr.IsEmpty());

		TestEqual(TEXT("ClientActor preserved ROLE_SimulatedProxy after replication"),
			static_cast<int32>(ClientActor->GetLocalRole()), static_cast<int32>(ROLE_SimulatedProxy));
		TestEqual(TEXT("ClientActor replicated Health == 62.5"), HealthProp->GetPropertyValue_InContainer(ClientActor), 62.5f);
		TestEqual(TEXT("ClientActor replicated Ammo == 24"), AmmoProp->GetPropertyValue_InContainer(ClientActor), 24);
		TestEqual(TEXT("ClientActor replicated Callsign == Ghost-1"), CallsignProp->GetPropertyValue_InContainer(ClientActor), FString(TEXT("Ghost-1")));
		TestEqual(TEXT("ClientActor non-replicated LocalOnlyCounter remained 777"), LocalCounterProp->GetPropertyValue_InContainer(ClientActor), 777);

		TestEqual(TEXT("Exactly 1 RepNotify fired (Health)"), NotifiedProps.Num(), 1);
		if (NotifiedProps.Num() == 1)
		{
			TestEqual(TEXT("Notified property is Health"), NotifiedProps[0], FName(TEXT("Health")));
		}
		TestEqual(TEXT("ClientActor C# OnRep_Health executed once"), CallGetterI32(ClientActor, TEXT("GetRepNotifyCount")), 1);
		TestEqual(TEXT("ClientActor C# OnRep_Health observed replicated Health == 62.5"), CallGetterF32(ClientActor, TEXT("GetLastNotifiedHealth")), 62.5f);

		// Replicating again with identical state must NOT fire duplicate OnRep_Health!
		NotifiedProps.Reset();
		TestTrue(TEXT("Idempotent FRepLayout replication succeeded"),
			FAvidScriptReplication::ReplicateSnapshotAndDispatchRepNotifies(*RepLayout, ServerActor, ClientActor, &NotifiedProps, &RepErr));
		TestEqual(TEXT("No duplicate RepNotifies on unchanged state"), NotifiedProps.Num(), 0);
		TestEqual(TEXT("ClientActor C# OnRep_Health count stayed 1"), CallGetterI32(ClientActor, TEXT("GetRepNotifyCount")), 1);

		// Direct DispatchRepNotifyByName helper also invokes C# OnRep_Health cleanly
		TestTrue(TEXT("Direct DispatchRepNotifyByName(Health) succeeded"),
			FAvidScriptReplication::DispatchRepNotifyByName(ClientActor, TEXT("Health")));
		TestEqual(TEXT("ClientActor C# OnRep_Health count incremented to 2"), CallGetterI32(ClientActor, TEXT("GetRepNotifyCount")), 2);
	}

	// 4e. Client RPC & NetMulticast RPC execution into C# handlers
	{
		FString RejectReason;
		struct FClientHitParams { float Dmg = 37.5f; };
		FClientHitParams CliParams{ 37.5f };
		TestTrue(TEXT("Client RPC executes on ClientActor proxy"),
			FAvidScriptReplication::InvokeRpcChecked(ClientActor, ClientRpcFunc, &CliParams, RejectReason));
		TestEqual(TEXT("ClientActor C# _clientRpcCount == 1"), CallGetterI32(ClientActor, TEXT("GetClientRpcCount")), 1);
		TestEqual(TEXT("ClientActor C# _lastClientDamage == 37.5"), CallGetterF32(ClientActor, TEXT("GetLastClientDamage")), 37.5f);

		struct FMulticastVfxParams { int32 VfxId = 909; };
		FMulticastVfxParams McParams{ 909 };
		TestTrue(TEXT("NetMulticast RPC executes on ServerActor"),
			FAvidScriptReplication::InvokeRpcChecked(ServerActor, MulticastRpcFunc, &McParams, RejectReason));
		TestTrue(TEXT("NetMulticast RPC executes on ClientActor"),
			FAvidScriptReplication::InvokeRpcChecked(ClientActor, MulticastRpcFunc, &McParams, RejectReason));
		TestEqual(TEXT("ServerActor C# _multicastRpcCount == 1"), CallGetterI32(ServerActor, TEXT("GetMulticastRpcCount")), 1);
		TestEqual(TEXT("ServerActor C# _lastMulticastVfx == 909"), CallGetterI32(ServerActor, TEXT("GetLastMulticastVfx")), 909);
		TestEqual(TEXT("ClientActor C# _multicastRpcCount == 1"), CallGetterI32(ClientActor, TEXT("GetMulticastRpcCount")), 1);
		TestEqual(TEXT("ClientActor C# _lastMulticastVfx == 909"), CallGetterI32(ClientActor, TEXT("GetLastMulticastVfx")), 909);
	}

	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
