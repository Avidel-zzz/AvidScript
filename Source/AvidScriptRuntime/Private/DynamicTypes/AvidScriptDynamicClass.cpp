#include "DynamicTypes/AvidScriptDynamicClass.h"

#include "Components/ActorComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GameFramework/Actor.h"
#include "Networking/AvidScriptReplication.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogAvidScriptDynamicClass, Log, All);

namespace AvidScriptDynamicTypesInternal
{
	static FString NormalizeTypeToken(const FString& InType)
	{
		FString Trimmed = InType.TrimStartAndEnd();
		if (Trimmed.Equals(TEXT("System.Single"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("float"), ESearchCase::CaseSensitive))
		{
			return TEXT("float");
		}
		if (Trimmed.Equals(TEXT("System.Double"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("double"), ESearchCase::CaseSensitive))
		{
			return TEXT("double");
		}
		if (Trimmed.Equals(TEXT("System.Int32"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("int"), ESearchCase::CaseSensitive))
		{
			return TEXT("int");
		}
		if (Trimmed.Equals(TEXT("System.Int64"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("long"), ESearchCase::CaseSensitive))
		{
			return TEXT("long");
		}
		if (Trimmed.Equals(TEXT("System.Boolean"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("bool"), ESearchCase::CaseSensitive))
		{
			return TEXT("bool");
		}
		if (Trimmed.Equals(TEXT("System.String"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("string"), ESearchCase::CaseSensitive))
		{
			return TEXT("string");
		}
		if (Trimmed.Equals(TEXT("System.Void"), ESearchCase::CaseSensitive) || Trimmed.Equals(TEXT("void"), ESearchCase::CaseSensitive))
		{
			return TEXT("void");
		}
		return Trimmed;
	}

	static void ReadOptionalBoolField(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, bool& OutVal)
	{
		bool Tmp = false;
		if (Obj.IsValid() && Obj->TryGetBoolField(Key, Tmp))
		{
			OutVal = Tmp;
		}
	}

	static void ReadOptionalStringField(const TSharedPtr<FJsonObject>& Obj, const TCHAR* Key, FString& OutVal)
	{
		FString Tmp;
		if (Obj.IsValid() && Obj->TryGetStringField(Key, Tmp))
		{
			OutVal = Tmp;
		}
	}
}

FString FAvidScriptDynamicClassSpec::ComputeStructuralSignature() const
{
	FString Sig;
	Sig.Reserve(256);
	Sig += ClassName.ToString();
	Sig += TEXT(":");
	Sig += BaseClassName;
	Sig += bBlueprintable ? TEXT("|bp=1") : TEXT("|bp=0");
	Sig += bBlueprintType ? TEXT("|bpt=1") : TEXT("|bpt=0");

	for (const FAvidScriptDynamicPropertySpec& Prop : Properties)
	{
		Sig += TEXT("|P:");
		Sig += Prop.Name.ToString();
		Sig += TEXT(":");
		Sig += AvidScriptDynamicTypesInternal::NormalizeTypeToken(Prop.TypeName);
		Sig += Prop.bEditAnywhere ? TEXT(":e1") : TEXT(":e0");
		Sig += Prop.bBlueprintReadWrite ? TEXT(":rw1") : TEXT(":rw0");
		Sig += Prop.bBlueprintReadOnly ? TEXT(":ro1") : TEXT(":ro0");
		Sig += (Prop.bReplicated || !Prop.ReplicatedUsing.IsEmpty()) ? TEXT(":rep1") : TEXT(":rep0");
		Sig += TEXT(":");
		Sig += Prop.ReplicatedUsing;
	}

	for (const FAvidScriptDynamicFunctionSpec& Func : Functions)
	{
		Sig += TEXT("|F:");
		Sig += Func.Name.ToString();
		Sig += TEXT("->");
		Sig += AvidScriptDynamicTypesInternal::NormalizeTypeToken(Func.ReturnType);
		Sig += TEXT("(");
		for (int32 i = 0; i < Func.Parameters.Num(); ++i)
		{
			if (i > 0) Sig += TEXT(",");
			Sig += Func.Parameters[i].Name.ToString();
			Sig += TEXT(":");
			Sig += AvidScriptDynamicTypesInternal::NormalizeTypeToken(Func.Parameters[i].TypeName);
		}
		Sig += TEXT(")");
		if (Func.bServerRpc) Sig += TEXT(":srv");
		if (Func.bClientRpc) Sig += TEXT(":cli");
		if (Func.bMulticastRpc) Sig += TEXT(":mc");
		if (Func.bReliable) Sig += TEXT(":rel");
		if (Func.bBlueprintPure) Sig += TEXT(":pure");
	}
	return Sig;
}

void UAvidScriptDynamicClass::GetLifetimeBlueprintReplicationList(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	FAvidScriptReplication::PopulateLifetimeReplicationList(this, OutLifetimeProps);
}

void UAvidScriptDynamicClass::RegisterFunctionHandler(FName FunctionName, FAvidScriptDynamicFunctionHandler Handler)
{
	FunctionHandlers.Add(FunctionName, MoveTemp(Handler));
}

const FAvidScriptDynamicFunctionHandler* UAvidScriptDynamicClass::FindFunctionHandler(FName FunctionName) const
{
	const UClass* Cur = this;
	while (Cur != nullptr)
	{
		if (const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Cur))
		{
			if (const FAvidScriptDynamicFunctionHandler* Found = DynClass->FunctionHandlers.Find(FunctionName))
			{
				return Found;
			}
		}
		Cur = Cur->GetSuperClass();
	}
	return nullptr;
}

DEFINE_FUNCTION(UAvidScriptDynamicClass::execAvidScriptDynamicFunction)
{
	UFunction* InvokedFunc = Stack.CurrentNativeFunction != nullptr
		? Stack.CurrentNativeFunction
		: Cast<UFunction>(Stack.Node);
	if (InvokedFunc != nullptr && Context != nullptr)
	{
		// Fail-closed RPC authority enforcement for direct ProcessEvent / network calls (Stack.Code == nullptr).
		// Bytecode calls (Stack.Code != nullptr) step parameters first inside the handler and enforce authority right after P_FINISH.
		if (Stack.Code == nullptr && InvokedFunc->HasAnyFunctionFlags(FUNC_Net))
		{
			FString RejectReason;
			if (!FAvidScriptReplication::ValidateRpcAuthority(Context, InvokedFunc, RejectReason))
			{
				UE_LOG(LogAvidScriptDynamicClass, Warning, TEXT("%s"), *RejectReason);
				P_FINISH;
				return;
			}
		}

		if (const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Context->GetClass()))
		{
			if (const FAvidScriptDynamicFunctionHandler* Handler = DynClass->FindFunctionHandler(InvokedFunc->GetFName()))
			{
				(*Handler)(Context, Stack, RESULT_PARAM);
				return;
			}
		}
	}
	P_FINISH;
}

FAvidScriptDynamicTypeRegistry& FAvidScriptDynamicTypeRegistry::Get()
{
	static FAvidScriptDynamicTypeRegistry Instance;
	return Instance;
}

void FAvidScriptDynamicTypeRegistry::SetReinstanceCallback(FAvidScriptDynamicReinstanceCallback Callback)
{
	ReinstanceCallback = MoveTemp(Callback);
}

bool FAvidScriptDynamicTypeRegistry::ParseMetadataJson(
	const FString& JsonText,
	TArray<FAvidScriptDynamicClassSpec>& OutSpecs,
	FString& OutError)
{
	OutSpecs.Reset();
	OutError.Reset();

	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		OutError = TEXT("Failed to parse avidscript2.dynamic_types JSON.");
		return false;
	}

	FString Schema;
	if (!Root->TryGetStringField(TEXT("schema"), Schema) || Schema != TEXT("avidscript2.dynamic_types.v1"))
	{
		OutError = FString::Printf(TEXT("Unsupported dynamic_types schema '%s'."), *Schema);
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* ClassesArray = nullptr;
	if (!Root->TryGetArrayField(TEXT("classes"), ClassesArray) || ClassesArray == nullptr)
	{
		OutError = TEXT("Missing 'classes' array in dynamic_types metadata.");
		return false;
	}

	for (const TSharedPtr<FJsonValue>& ClassVal : *ClassesArray)
	{
		const TSharedPtr<FJsonObject> ClassObj = ClassVal.IsValid() ? ClassVal->AsObject() : nullptr;
		if (!ClassObj.IsValid())
		{
			OutError = TEXT("Invalid class entry in dynamic_types metadata.");
			return false;
		}

		FString NameStr;
		if (!ClassObj->TryGetStringField(TEXT("name"), NameStr) || NameStr.IsEmpty())
		{
			OutError = TEXT("Dynamic class missing 'name'.");
			return false;
		}

		FAvidScriptDynamicClassSpec Spec;
		Spec.ClassName = FName(*NameStr);
		AvidScriptDynamicTypesInternal::ReadOptionalStringField(ClassObj, TEXT("base_class"), Spec.BaseClassName);
		AvidScriptDynamicTypesInternal::ReadOptionalBoolField(ClassObj, TEXT("blueprintable"), Spec.bBlueprintable);
		AvidScriptDynamicTypesInternal::ReadOptionalBoolField(ClassObj, TEXT("blueprint_type"), Spec.bBlueprintType);
		AvidScriptDynamicTypesInternal::ReadOptionalBoolField(ClassObj, TEXT("has_begin_play"), Spec.bHasBeginPlay);
		AvidScriptDynamicTypesInternal::ReadOptionalBoolField(ClassObj, TEXT("has_tick"), Spec.bHasTick);
		AvidScriptDynamicTypesInternal::ReadOptionalBoolField(ClassObj, TEXT("has_end_play"), Spec.bHasEndPlay);

		const TArray<TSharedPtr<FJsonValue>>* PropsArray = nullptr;
		if (ClassObj->TryGetArrayField(TEXT("properties"), PropsArray) && PropsArray != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& PropVal : *PropsArray)
			{
				const TSharedPtr<FJsonObject> PropObj = PropVal.IsValid() ? PropVal->AsObject() : nullptr;
				if (!PropObj.IsValid()) continue;

				FAvidScriptDynamicPropertySpec PropSpec;
				FString PropName;
				if (!PropObj->TryGetStringField(TEXT("name"), PropName) || PropName.IsEmpty()) continue;
				PropSpec.Name = FName(*PropName);
				PropObj->TryGetStringField(TEXT("type"), PropSpec.TypeName);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(PropObj, TEXT("edit_anywhere"), PropSpec.bEditAnywhere);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(PropObj, TEXT("blueprint_read_write"), PropSpec.bBlueprintReadWrite);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(PropObj, TEXT("blueprint_read_only"), PropSpec.bBlueprintReadOnly);
				AvidScriptDynamicTypesInternal::ReadOptionalStringField(PropObj, TEXT("category"), PropSpec.Category);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(PropObj, TEXT("replicated"), PropSpec.bReplicated);
				AvidScriptDynamicTypesInternal::ReadOptionalStringField(PropObj, TEXT("replicated_using"), PropSpec.ReplicatedUsing);
				if (!PropSpec.ReplicatedUsing.IsEmpty())
				{
					PropSpec.bReplicated = true;
				}
				Spec.Properties.Add(MoveTemp(PropSpec));
			}
		}

		const TArray<TSharedPtr<FJsonValue>>* FuncsArray = nullptr;
		if (ClassObj->TryGetArrayField(TEXT("functions"), FuncsArray) && FuncsArray != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& FuncVal : *FuncsArray)
			{
				const TSharedPtr<FJsonObject> FuncObj = FuncVal.IsValid() ? FuncVal->AsObject() : nullptr;
				if (!FuncObj.IsValid()) continue;

				FAvidScriptDynamicFunctionSpec FuncSpec;
				FString FuncName;
				if (!FuncObj->TryGetStringField(TEXT("name"), FuncName) || FuncName.IsEmpty()) continue;
				FuncSpec.Name = FName(*FuncName);
				AvidScriptDynamicTypesInternal::ReadOptionalStringField(FuncObj, TEXT("export_name"), FuncSpec.ExportName);
				AvidScriptDynamicTypesInternal::ReadOptionalStringField(FuncObj, TEXT("return_type"), FuncSpec.ReturnType);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("is_static"), FuncSpec.bIsStatic);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("blueprint_callable"), FuncSpec.bBlueprintCallable);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("blueprint_pure"), FuncSpec.bBlueprintPure);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("blueprint_native_event"), FuncSpec.bBlueprintNativeEvent);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("server_rpc"), FuncSpec.bServerRpc);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("client_rpc"), FuncSpec.bClientRpc);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("multicast_rpc"), FuncSpec.bMulticastRpc);
				AvidScriptDynamicTypesInternal::ReadOptionalBoolField(FuncObj, TEXT("reliable"), FuncSpec.bReliable);
				AvidScriptDynamicTypesInternal::ReadOptionalStringField(FuncObj, TEXT("category"), FuncSpec.Category);

				const TArray<TSharedPtr<FJsonValue>>* ParamsArray = nullptr;
				if (FuncObj->TryGetArrayField(TEXT("parameters"), ParamsArray) && ParamsArray != nullptr)
				{
					for (const TSharedPtr<FJsonValue>& ParamVal : *ParamsArray)
					{
						const TSharedPtr<FJsonObject> ParamObj = ParamVal.IsValid() ? ParamVal->AsObject() : nullptr;
						if (!ParamObj.IsValid()) continue;
						FAvidScriptDynamicParameterSpec ParamSpec;
						FString PName;
						if (!ParamObj->TryGetStringField(TEXT("name"), PName) || PName.IsEmpty()) continue;
						ParamSpec.Name = FName(*PName);
						ParamObj->TryGetStringField(TEXT("type"), ParamSpec.TypeName);
						FuncSpec.Parameters.Add(MoveTemp(ParamSpec));
					}
				}
				Spec.Functions.Add(MoveTemp(FuncSpec));
			}
		}

		OutSpecs.Add(MoveTemp(Spec));
	}
	return true;
}

UPackage* FAvidScriptDynamicTypeRegistry::GetOrCreateDynamicPackage()
{
	if (UPackage* Existing = DynamicPackage.Get())
	{
		return Existing;
	}

	const TCHAR* PackageName = TEXT("/Script/AvidScriptDynamic");
	UPackage* Pkg = FindPackage(nullptr, PackageName);
	if (Pkg == nullptr)
	{
		Pkg = CreatePackage(PackageName);
		Pkg->SetPackageFlags(PKG_CompiledIn);
		Pkg->AddToRoot();
	}
	DynamicPackage = Pkg;
	return Pkg;
}

UClass* FAvidScriptDynamicTypeRegistry::ResolveBaseClass(const FString& BaseClassName) const
{
	if (BaseClassName.Equals(TEXT("AvidActor")) || BaseClassName.Equals(TEXT("AActor")) || BaseClassName.Equals(TEXT("Actor")))
	{
		return AActor::StaticClass();
	}
	if (BaseClassName.Equals(TEXT("AvidActorComponent")) || BaseClassName.Equals(TEXT("UActorComponent")) || BaseClassName.Equals(TEXT("ActorComponent")))
	{
		return UActorComponent::StaticClass();
	}
	if (BaseClassName.Equals(TEXT("UObject")) || BaseClassName.Equals(TEXT("Object")))
	{
		return UObject::StaticClass();
	}

	if (UAvidScriptDynamicClass* DynBase = FindClass(FName(*BaseClassName)))
	{
		return DynBase;
	}

	return FindFirstObject<UClass>(*BaseClassName, EFindFirstObjectOptions::NativeFirst);
}

FProperty* FAvidScriptDynamicTypeRegistry::CreatePropertyForType(
	FFieldVariant Owner,
	FName Name,
	const FString& TypeName,
	FString& OutError) const
{
	const FString Norm = AvidScriptDynamicTypesInternal::NormalizeTypeToken(TypeName);
	if (Norm == TEXT("float"))
	{
		return new FFloatProperty(Owner, Name);
	}
	if (Norm == TEXT("double"))
	{
		return new FDoubleProperty(Owner, Name);
	}
	if (Norm == TEXT("int"))
	{
		return new FIntProperty(Owner, Name);
	}
	if (Norm == TEXT("long"))
	{
		return new FInt64Property(Owner, Name);
	}
	if (Norm == TEXT("bool"))
	{
		FBoolProperty* BoolProp = new FBoolProperty(Owner, Name);
		BoolProp->SetBoolSize(sizeof(bool), true);
		return BoolProp;
	}
	if (Norm == TEXT("string"))
	{
		return new FStrProperty(Owner, Name);
	}
	if (Norm == TEXT("FName"))
	{
		return new FNameProperty(Owner, Name);
	}
	if (Norm == TEXT("FVector") || Norm == TEXT("FRotator") || Norm == TEXT("FTransform") || Norm == TEXT("FHitResult") || Norm == TEXT("FGameplayTag"))
	{
		const FString StructName = Norm.RightChop(1); // Vector / Rotator / Transform / HitResult / GameplayTag
		UScriptStruct* FoundStruct = FindFirstObject<UScriptStruct>(*StructName, EFindFirstObjectOptions::NativeFirst);
		if (FoundStruct == nullptr)
		{
			OutError = FString::Printf(TEXT("Could not locate UE UScriptStruct '%s'."), *Norm);
			return nullptr;
		}
		FStructProperty* StructProp = new FStructProperty(Owner, Name);
		StructProp->Struct = FoundStruct;
		return StructProp;
	}
	if (Norm.StartsWith(TEXT("TArray<")) && Norm.EndsWith(TEXT(">")))
	{
		const FString InnerTypeName = Norm.Mid(7, Norm.Len() - 8).TrimStartAndEnd();
		FArrayProperty* ArrayProp = new FArrayProperty(Owner, Name);
		FProperty* InnerProp = CreatePropertyForType(ArrayProp, Name, InnerTypeName, OutError);
		if (InnerProp == nullptr)
		{
			delete ArrayProp;
			return nullptr;
		}
		ArrayProp->AddCppProperty(InnerProp);
		return ArrayProp;
	}
	if (Norm == TEXT("AActor") || Norm == TEXT("UObject"))
	{
		FObjectProperty* ObjProp = new FObjectProperty(Owner, Name);
		ObjProp->SetPropertyClass(Norm == TEXT("AActor") ? AActor::StaticClass() : UObject::StaticClass());
		return ObjProp;
	}

	OutError = FString::Printf(TEXT("Unsupported dynamic property type '%s' for '%s'."), *TypeName, *Name.ToString());
	return nullptr;
}

UAvidScriptDynamicClass* FAvidScriptDynamicTypeRegistry::BuildClassObject(
	UPackage* OuterPackage,
	const FAvidScriptDynamicClassSpec& Spec,
	UClass* SuperClass,
	uint32 Generation,
	const FString& Signature,
	FString& OutError)
{
	UAvidScriptDynamicClass* NewClass = NewObject<UAvidScriptDynamicClass>(
		OuterPackage,
		Spec.ClassName,
		RF_Public | RF_Standalone | RF_Transient);

	NewClass->StructuralGeneration = Generation;
	NewClass->StructuralSignature = Signature;
	NewClass->bHasScriptBeginPlay = Spec.bHasBeginPlay;
	NewClass->bHasScriptTick = Spec.bHasTick;
	NewClass->bHasScriptEndPlay = Spec.bHasEndPlay;
	NewClass->SetSuperStruct(SuperClass);
	NewClass->ClassConstructor = SuperClass->ClassConstructor;
	NewClass->ClassVTableHelperCtorCaller = SuperClass->ClassVTableHelperCtorCaller;
	NewClass->CppClassStaticFunctions = SuperClass->CppClassStaticFunctions;
	NewClass->ClassConfigName = SuperClass->ClassConfigName;
	NewClass->ClassFlags |= (SuperClass->ClassFlags & CLASS_ScriptInherit) | CLASS_CompiledFromBlueprint;
	NewClass->ClassCastFlags |= SuperClass->ClassCastFlags;

#if WITH_EDITORONLY_DATA
	if (Spec.bBlueprintable)
	{
		NewClass->SetMetaData(TEXT("IsBlueprintBase"), TEXT("true"));
	}
	if (Spec.bBlueprintType)
	{
		NewClass->SetMetaData(TEXT("BlueprintType"), TEXT("true"));
	}
#endif

	// Add UPROPERTYs in reverse so ChildProperties linked list preserves declaration order
	int32 ReplicatedPropCount = 0;
	NewClass->OrderedScriptProperties.SetNumZeroed(Spec.Properties.Num());
	for (int32 i = Spec.Properties.Num() - 1; i >= 0; --i)
	{
		const FAvidScriptDynamicPropertySpec& PropSpec = Spec.Properties[i];
		FProperty* NewProp = CreatePropertyForType(NewClass, PropSpec.Name, PropSpec.TypeName, OutError);
		if (NewProp == nullptr)
		{
			return nullptr;
		}
		NewClass->OrderedScriptProperties[i] = NewProp;

		EPropertyFlags Flags = CPF_None;
		if (PropSpec.bEditAnywhere) Flags |= CPF_Edit;
		if (PropSpec.bBlueprintReadWrite) Flags |= CPF_BlueprintVisible;
		if (PropSpec.bBlueprintReadOnly) Flags |= (CPF_BlueprintVisible | CPF_BlueprintReadOnly);
		const bool bHasRepNotify = !PropSpec.ReplicatedUsing.IsEmpty();
		const bool bIsReplicated = PropSpec.bReplicated || bHasRepNotify;
		if (bIsReplicated)
		{
			Flags |= CPF_Net;
			++ReplicatedPropCount;
			if (bHasRepNotify)
			{
				Flags |= CPF_RepNotify;
				NewProp->RepNotifyFunc = FName(*PropSpec.ReplicatedUsing);
			}
			NewProp->SetBlueprintReplicationCondition(COND_None);
		}
		NewProp->SetPropertyFlags(Flags);
#if WITH_EDITORONLY_DATA
		if (!PropSpec.Category.IsEmpty())
		{
			NewProp->SetMetaData(TEXT("Category"), *PropSpec.Category);
		}
#endif
		NewClass->AddCppProperty(NewProp);
	}

	// Add dynamic UFUNCTIONs (outered to NewClass and rooted via NewClass)
	bool bHasAnyNetRpc = false;
	for (const FAvidScriptDynamicFunctionSpec& FuncSpec : Spec.Functions)
	{
		UFunction* NewFunc = NewObject<UFunction>(NewClass, FuncSpec.Name, RF_Public | RF_Transient);
		EFunctionFlags FuncFlags = FUNC_Public | FUNC_Native;
		if (FuncSpec.bBlueprintCallable) FuncFlags |= FUNC_BlueprintCallable;
		if (FuncSpec.bBlueprintPure) FuncFlags |= (FUNC_BlueprintCallable | FUNC_BlueprintPure);
		if (FuncSpec.bBlueprintNativeEvent) FuncFlags |= (FUNC_Event | FUNC_BlueprintEvent);
		const bool bIsNetRpc = FuncSpec.bServerRpc || FuncSpec.bClientRpc || FuncSpec.bMulticastRpc;
		if (FuncSpec.bServerRpc) FuncFlags |= (FUNC_Net | FUNC_NetServer);
		if (FuncSpec.bClientRpc) FuncFlags |= (FUNC_Net | FUNC_NetClient);
		if (FuncSpec.bMulticastRpc) FuncFlags |= (FUNC_Net | FUNC_NetMulticast);
		if (bIsNetRpc && FuncSpec.bReliable) FuncFlags |= FUNC_NetReliable;
		bHasAnyNetRpc |= bIsNetRpc;
		NewFunc->FunctionFlags = FuncFlags;

		// Return property added first (reverse linked list -> ends up last in param list)
		const FString NormRet = AvidScriptDynamicTypesInternal::NormalizeTypeToken(FuncSpec.ReturnType);
		if (NormRet != TEXT("void") && !NormRet.IsEmpty())
		{
			FProperty* RetProp = CreatePropertyForType(NewFunc, TEXT("ReturnValue"), FuncSpec.ReturnType, OutError);
			if (RetProp == nullptr)
			{
				return nullptr;
			}
			RetProp->SetPropertyFlags(CPF_Parm | CPF_OutParm | CPF_ReturnParm);
			NewFunc->AddCppProperty(RetProp);
		}

		// Parameters added in reverse so ChildProperties linked list preserves exact param order
		for (int32 pi = FuncSpec.Parameters.Num() - 1; pi >= 0; --pi)
		{
			const FAvidScriptDynamicParameterSpec& ParamSpec = FuncSpec.Parameters[pi];
			FProperty* ParamProp = CreatePropertyForType(NewFunc, ParamSpec.Name, ParamSpec.TypeName, OutError);
			if (ParamProp == nullptr)
			{
				return nullptr;
			}
			ParamProp->SetPropertyFlags(CPF_Parm);
			NewFunc->AddCppProperty(ParamProp);
		}

		NewClass->AddNativeFunction(*FuncSpec.Name.ToString(), &UAvidScriptDynamicClass::execAvidScriptDynamicFunction);
		NewFunc->SetNativeFunc(&UAvidScriptDynamicClass::execAvidScriptDynamicFunction);
		NewFunc->Bind();
		NewFunc->StaticLink(true);

		NewFunc->Next = NewClass->Children;
		NewClass->Children = NewFunc;
		NewClass->AddFunctionToFunctionMap(NewFunc, FuncSpec.Name);
	}

	NewClass->Bind();
	NewClass->StaticLink(true);

	NewClass->AssembleReferenceTokenStream(true);
	UObject* ClassDefaultObject = NewClass->GetDefaultObject(); // Synthesize CDO first!
	FAvidScriptReplication::ConfigureClassReplicationDefaults(
		NewClass,
		ClassDefaultObject,
		ReplicatedPropCount,
		bHasAnyNetRpc);
	NewClass->UpdateCustomPropertyListForPostConstruction();
	NewClass->SetUpRuntimeReplicationData();

	// Precompute O(1) direct member offsets, scalar kinds, and PushModel RepIndex AFTER SetUpRuntimeReplicationData()!
	NewClass->FastScriptPropertySlots.SetNum(NewClass->OrderedScriptProperties.Num());
	for (int32 i = 0; i < NewClass->OrderedScriptProperties.Num(); ++i)
	{
		FProperty* P = NewClass->OrderedScriptProperties[i];
		FAvidScriptFastPropSlot& Slot = NewClass->FastScriptPropertySlots[i];
		if (P == nullptr) continue;
		Slot.Offset = P->GetOffset_ForInternal();
		if ((P->PropertyFlags & CPF_Net) != 0 && NewClass->ClassReps.IsValidIndex(P->RepIndex))
		{
			Slot.bReplicated = 1;
			Slot.RepIndex = P->RepIndex;
		}
		if (CastField<FIntProperty>(P) != nullptr)        Slot.Kind = EAvidScriptFastPropKind::Int32;
		else if (CastField<FInt64Property>(P) != nullptr) Slot.Kind = EAvidScriptFastPropKind::Int64;
		else if (CastField<FFloatProperty>(P) != nullptr) Slot.Kind = EAvidScriptFastPropKind::Float;
		else if (CastField<FDoubleProperty>(P) != nullptr) Slot.Kind = EAvidScriptFastPropKind::Double;
		else if (const FBoolProperty* BP = CastField<FBoolProperty>(P))
		{
			if (BP->IsNativeBool()) Slot.Kind = EAvidScriptFastPropKind::Bool;
		}
	}

	NewClass->AddToRoot();
	return NewClass;
}

UAvidScriptDynamicClass* FAvidScriptDynamicTypeRegistry::RegisterOrUpdateClass(
	const FAvidScriptDynamicClassSpec& Spec,
	bool& bOutStructuralChange,
	FString& OutError)
{
	bOutStructuralChange = false;
	OutError.Reset();

	if (Spec.ClassName.IsNone())
	{
		OutError = TEXT("Dynamic class name cannot be empty.");
		return nullptr;
	}

	UClass* SuperClass = ResolveBaseClass(Spec.BaseClassName);
	if (SuperClass == nullptr)
	{
		OutError = FString::Printf(TEXT("Could not resolve base class '%s'."), *Spec.BaseClassName);
		return nullptr;
	}

	const FString NewSig = Spec.ComputeStructuralSignature();
	UPackage* OuterPkg = GetOrCreateDynamicPackage();

	UAvidScriptDynamicClass* OldClass = FindClass(Spec.ClassName);
	if (OldClass != nullptr && OldClass->StructuralSignature == NewSig)
	{
		// Body-only hot reload: zero structural change, zero reinstancing!
		OldClass->bHasScriptBeginPlay = Spec.bHasBeginPlay;
		OldClass->bHasScriptTick = Spec.bHasTick;
		OldClass->bHasScriptEndPlay = Spec.bHasEndPlay;
		bOutStructuralChange = false;
		return OldClass;
	}

	uint32 NextGen = 1;
	if (OldClass != nullptr)
	{
		NextGen = OldClass->StructuralGeneration + 1;
		// Retire old class name so new UClass can claim the canonical FName cleanly
		OldClass->ClassFlags |= (CLASS_NewerVersionExists | CLASS_Deprecated);
		const FName RetiredName = MakeUniqueObjectName(
			OuterPkg,
			UAvidScriptDynamicClass::StaticClass(),
			FName(*FString::Printf(TEXT("REINST_%s_Gen%u"), *Spec.ClassName.ToString(), OldClass->StructuralGeneration)));
		OldClass->Rename(*RetiredName.ToString(), OuterPkg, REN_DontCreateRedirectors | REN_NonTransactional);
	}

	UAvidScriptDynamicClass* NewClass = BuildClassObject(OuterPkg, Spec, SuperClass, NextGen, NewSig, OutError);
	if (NewClass == nullptr)
	{
		// Roll back old class name if building candidate failed
		if (OldClass != nullptr)
		{
			OldClass->ClassFlags &= ~(CLASS_NewerVersionExists | CLASS_Deprecated);
			OldClass->Rename(*Spec.ClassName.ToString(), OuterPkg, REN_DontCreateRedirectors | REN_NonTransactional);
		}
		return nullptr;
	}

	ActiveClasses.Add(Spec.ClassName, NewClass);
	bOutStructuralChange = true;

	if (OldClass != nullptr)
	{
		// Preserve existing function handlers across structural reload until caller refreshes them
		NewClass->FunctionHandlers = OldClass->FunctionHandlers;
		if (ReinstanceCallback)
		{
			ReinstanceCallback(OldClass, NewClass);
		}
		OldClass->RemoveFromRoot();
	}

	return NewClass;
}

UAvidScriptDynamicClass* FAvidScriptDynamicTypeRegistry::FindClass(FName ClassName) const
{
	if (const TWeakObjectPtr<UAvidScriptDynamicClass>* Found = ActiveClasses.Find(ClassName))
	{
		return Found->Get();
	}
	return nullptr;
}

void FAvidScriptDynamicTypeRegistry::UnregisterClass(FName ClassName)
{
	if (TWeakObjectPtr<UAvidScriptDynamicClass>* Found = ActiveClasses.Find(ClassName))
	{
		if (UAvidScriptDynamicClass* Cls = Found->Get())
		{
			Cls->ClassFlags |= (CLASS_NewerVersionExists | CLASS_Deprecated);
			if (UPackage* Pkg = GetOrCreateDynamicPackage())
			{
				const FName RetiredName = MakeUniqueObjectName(
					Pkg,
					UAvidScriptDynamicClass::StaticClass(),
					FName(*FString::Printf(TEXT("REINST_UNREG_%s_%u"), *ClassName.ToString(), Cls->StructuralGeneration)));
				Cls->Rename(*RetiredName.ToString(), Pkg, REN_DontCreateRedirectors | REN_NonTransactional);
			}
			Cls->RemoveFromRoot();
		}
		ActiveClasses.Remove(ClassName);
	}
}
