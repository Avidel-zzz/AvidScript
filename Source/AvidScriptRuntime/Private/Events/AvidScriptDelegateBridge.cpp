#include "Events/AvidScriptDelegateBridge.h"

#include "Runtime/AvidScriptRuntimeHost.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

void UAvidScriptDelegateProxy::HandleDynamicEvent()
{
	// Intercepted generically inside ProcessEvent so any UE multicast delegate signature works.
}

void UAvidScriptDelegateProxy::ProcessEvent(UFunction* Function, void* Parms)
{
	if (Function != nullptr && Function->GetFName() == TEXT("HandleDynamicEvent") && EventId > 0)
	{
		uint64 PayloadHandle = 0;
		if (BoundSignatureFunc != nullptr && Parms != nullptr)
		{
			UObject* FirstObj = nullptr;
			UObject* DistinctObj = nullptr;
			for (TFieldIterator<FProperty> It(BoundSignatureFunc); It && (It->PropertyFlags & CPF_Parm); ++It)
			{
				if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(*It))
				{
					UObject* Val = ObjProp->GetObjectPropertyValue_InContainer(Parms);
					if (Val != nullptr)
					{
						if (FirstObj == nullptr) FirstObj = Val;
						if (DistinctObj == nullptr && Val != BoundTarget.Get())
						{
							DistinctObj = Val;
						}
					}
				}
			}
			UObject* Chosen = DistinctObj != nullptr ? DistinctObj : FirstObj;
			if (Chosen != nullptr)
			{
				FAvidScriptObjectHandleResult Res;
				const FAvidScriptObjectHandle H = FAvidScriptRuntimeHost::Get().GetObjectRegistry().RegisterObject(Chosen, Res, false);
				PayloadHandle = H.ToUInt64();
			}
		}

		FAvidScriptRuntimeHost::Get().DispatchScriptEvent(ModuleId, EventId, TargetPackedHandle, PayloadHandle);
		return;
	}

	Super::ProcessEvent(Function, Parms);
}

FAvidScriptDelegateBridge::~FAvidScriptDelegateBridge()
{
	UnbindAll();
}

void FAvidScriptDelegateBridge::DetachProxy(UAvidScriptDelegateProxy* Proxy)
{
	if (Proxy == nullptr) return;
	if (UObject* Target = Proxy->BoundTarget.Get())
	{
		if (const FMulticastDelegateProperty* MulticastProp = FindFProperty<FMulticastDelegateProperty>(Target->GetClass(), Proxy->BoundPropertyName))
		{
			FScriptDelegate ScriptDel;
			ScriptDel.BindUFunction(Proxy, TEXT("HandleDynamicEvent"));
			MulticastProp->RemoveDelegate(ScriptDel, Target);
		}
	}
	Proxy->EventId = 0;
	Proxy->BoundTarget.Reset();
}

bool FAvidScriptDelegateBridge::BindMulticastDelegate(
	const FString& ModuleId,
	UObject* TargetObject,
	const uint64 TargetPackedHandle,
	const FString& DelegatePropertyName,
	const int32 EventId,
	FString& OutError)
{
	OutError.Reset();
	if (TargetObject == nullptr || !IsValid(TargetObject))
	{
		OutError = TEXT("Cannot bind multicast delegate on null or invalid UObject.");
		return false;
	}
	if (EventId <= 0)
	{
		OutError = TEXT("Delegate EventId must be positive.");
		return false;
	}

	const FName PropName(*DelegatePropertyName);
	const FMulticastDelegateProperty* MulticastProp = FindFProperty<FMulticastDelegateProperty>(TargetObject->GetClass(), PropName);
	if (MulticastProp == nullptr)
	{
		OutError = FString::Printf(
			TEXT("Multicast delegate property '%s' not found on class '%s'."),
			*DelegatePropertyName,
			*TargetObject->GetClass()->GetName());
		return false;
	}

	UnbindEvent(EventId);

	UAvidScriptDelegateProxy* Proxy = NewObject<UAvidScriptDelegateProxy>(GetTransientPackage());
	Proxy->ModuleId = ModuleId;
	Proxy->EventId = EventId;
	Proxy->TargetPackedHandle = TargetPackedHandle;
	Proxy->BoundTarget = TargetObject;
	Proxy->BoundPropertyName = PropName;
	Proxy->BoundSignatureFunc = MulticastProp->SignatureFunction;

	FScriptDelegate ScriptDel;
	ScriptDel.BindUFunction(Proxy, TEXT("HandleDynamicEvent"));
	MulticastProp->AddDelegate(MoveTemp(ScriptDel), TargetObject);

	ProxiesByEventId.Add(EventId, Proxy);
	return true;
}

bool FAvidScriptDelegateBridge::UnbindEvent(const int32 EventId)
{
	TObjectPtr<UAvidScriptDelegateProxy> Removed;
	if (!ProxiesByEventId.RemoveAndCopyValue(EventId, Removed))
	{
		return false;
	}
	DetachProxy(Removed.Get());
	return true;
}

void FAvidScriptDelegateBridge::UnbindModuleEvents(const FString& ModuleId)
{
	TArray<int32> ToRemove;
	for (const TPair<int32, TObjectPtr<UAvidScriptDelegateProxy>>& Pair : ProxiesByEventId)
	{
		if (Pair.Value != nullptr && Pair.Value->ModuleId == ModuleId)
		{
			ToRemove.Add(Pair.Key);
		}
	}
	for (const int32 Id : ToRemove)
	{
		UnbindEvent(Id);
	}
}

void FAvidScriptDelegateBridge::UnbindAll()
{
	for (const TPair<int32, TObjectPtr<UAvidScriptDelegateProxy>>& Pair : ProxiesByEventId)
	{
		DetachProxy(Pair.Value.Get());
	}
	ProxiesByEventId.Reset();
}

void FAvidScriptDelegateBridge::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (TPair<int32, TObjectPtr<UAvidScriptDelegateProxy>>& Pair : ProxiesByEventId)
	{
		Collector.AddReferencedObject(Pair.Value);
	}
}
