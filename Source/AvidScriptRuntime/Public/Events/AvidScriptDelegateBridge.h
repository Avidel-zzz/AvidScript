#pragma once

#include "CoreMinimal.h"
#include "UObject/GCObject.h"
#include "UObject/Object.h"
#include "AvidScriptDelegateBridge.generated.h"

/**
 * Generic UObject proxy allowing AvidScript 2.1 C# delegates to bind to ANY UE 5.8
 * dynamic multicast delegate (OnDestroyed, OnActorBeginOverlap, OnComponentBeginOverlap,
 * UButton::OnClicked, Blueprint Event Dispatchers, etc.) with zero generated UHT glue.
 */
UCLASS()
class AVIDSCRIPTRUNTIME_API UAvidScriptDelegateProxy : public UObject
{
	GENERATED_BODY()

public:
	FString ModuleId;
	int32 EventId = 0;
	uint64 TargetPackedHandle = 0;
	TWeakObjectPtr<UObject> BoundTarget;
	FName BoundPropertyName;
	const UFunction* BoundSignatureFunc = nullptr;

	UFUNCTION()
	void HandleDynamicEvent();

	virtual void ProcessEvent(UFunction* Function, void* Parms) override;
};

/**
 * Owns and GC-roots live UAvidScriptDelegateProxy instances and cleans them up
 * automatically on Unbind, module hot-reload, or module unload.
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptDelegateBridge : public FGCObject
{
public:
	~FAvidScriptDelegateBridge();

	bool BindMulticastDelegate(
		const FString& ModuleId,
		UObject* TargetObject,
		uint64 TargetPackedHandle,
		const FString& DelegatePropertyName,
		int32 EventId,
		FString& OutError);

	bool UnbindEvent(int32 EventId);
	void UnbindModuleEvents(const FString& ModuleId);
	void UnbindAll();

	int32 GetActiveBindingCount() const { return ProxiesByEventId.Num(); }

	// FGCObject
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FAvidScriptDelegateBridge"); }

private:
	void DetachProxy(UAvidScriptDelegateProxy* Proxy);
	TMap<int32, TObjectPtr<UAvidScriptDelegateProxy>> ProxiesByEventId;
};
