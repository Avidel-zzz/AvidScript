#include "Reflection/AvidScriptReflectionBridge.h"

#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/HitResult.h"
#include "GameFramework/Actor.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

namespace AvidScriptReflectCodecInternal
{
	static bool CheckRange(const TArrayView<uint8>& Mem, int32 Offset, int32 Bytes, int32 MaxEnd, FString& OutTrap)
	{
		const int32 Limit = FMath::Min(Mem.Num(), MaxEnd);
		if (Offset < 0 || Bytes < 0 || static_cast<int64>(Offset) + static_cast<int64>(Bytes) > Limit)
		{
			OutTrap = FString::Printf(TEXT("Reflection scratch buffer bounds exceeded (offset=%d, bytes=%d, limit=%d)."), Offset, Bytes, Limit);
			return false;
		}
		return true;
	}

	static bool WriteLenPrefixedString(TArrayView<uint8> Mem, int32& InOutOffset, int32 MaxEnd, const FString& Str, FString& OutTrap)
	{
		const int32 CharLen = Str.Len();
		const int32 TotalBytes = 4 + CharLen * static_cast<int32>(sizeof(UTF16CHAR));
		if (!CheckRange(Mem, InOutOffset, TotalBytes, MaxEnd, OutTrap))
		{
			return false;
		}
		*reinterpret_cast<int32*>(Mem.GetData() + InOutOffset) = CharLen;
		InOutOffset += 4;
		UTF16CHAR* Dst = reinterpret_cast<UTF16CHAR*>(Mem.GetData() + InOutOffset);
		for (int32 i = 0; i < CharLen; ++i)
		{
			Dst[i] = static_cast<UTF16CHAR>(Str[i]);
		}
		InOutOffset += CharLen * static_cast<int32>(sizeof(UTF16CHAR));
		return true;
	}

	static bool ReadLenPrefixedString(TArrayView<uint8> Mem, int32& InOutOffset, int32 MaxEnd, FString& OutStr, FString& OutTrap)
	{
		OutStr.Reset();
		if (!CheckRange(Mem, InOutOffset, 4, MaxEnd, OutTrap))
		{
			return false;
		}
		const int32 CharLen = *reinterpret_cast<const int32*>(Mem.GetData() + InOutOffset);
		InOutOffset += 4;
		if (CharLen <= 0)
		{
			return true;
		}
		const int32 ByteLen = CharLen * static_cast<int32>(sizeof(UTF16CHAR));
		if (!CheckRange(Mem, InOutOffset, ByteLen, MaxEnd, OutTrap))
		{
			return false;
		}
		const UTF16CHAR* Src = reinterpret_cast<const UTF16CHAR*>(Mem.GetData() + InOutOffset);
		OutStr.Reserve(CharLen);
		for (int32 i = 0; i < CharLen; ++i)
		{
			OutStr.AppendChar(static_cast<TCHAR>(Src[i]));
		}
		InOutOffset += ByteLen;
		return true;
	}
}

FAvidScriptReflectionBridge::FAvidScriptReflectionBridge(FAvidScriptObjectRegistry& InObjectRegistry)
	: ObjectRegistry(InObjectRegistry)
{
}

void FAvidScriptReflectionBridge::Reset()
{
	CachedFunctions.Reset();
	FunctionTokenMap.Reset();
	CachedProperties.Reset();
	PropertyTokenMap.Reset();
}

UClass* FAvidScriptReflectionBridge::FindClassByName(const FString& ClassName) const
{
	if (ClassName.IsEmpty())
	{
		return nullptr;
	}
	if (UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(FName(*ClassName)))
	{
		return DynClass;
	}
	if (UClass* Exact = FindFirstObject<UClass>(*ClassName, EFindFirstObjectOptions::NativeFirst))
	{
		return Exact;
	}
	// Strip leading UE C++ prefix 'A' or 'U' (e.g. "AActor" -> "Actor", "USceneComponent" -> "SceneComponent")
	if (ClassName.Len() > 1 && (ClassName[0] == TEXT('A') || ClassName[0] == TEXT('U')))
	{
		const FString Stripped = ClassName.RightChop(1);
		if (UClass* Found = FindFirstObject<UClass>(*Stripped, EFindFirstObjectOptions::NativeFirst))
		{
			return Found;
		}
	}
	return nullptr;
}

UObject* FAvidScriptReflectionBridge::ResolveTargetObject(int64 PackedHandle, FString& OutTrapMessage) const
{
	if (!IsInGameThread())
	{
		OutTrapMessage = TEXT("UE reflection bridge call rejected off Game Thread.");
		return nullptr;
	}
	const FAvidScriptObjectHandle Handle = FAvidScriptObjectHandle::FromUInt64(static_cast<uint64>(PackedHandle));
	FAvidScriptObjectHandleResult Res;
	UObject* Obj = ObjectRegistry.ResolveObject(Handle, Res, false);
	if (Obj == nullptr)
	{
		OutTrapMessage = Res.ErrorMessage;
		return nullptr;
	}
	return Obj;
}

int32 FAvidScriptReflectionBridge::ResolveFunction(const FString& ClassName, const FString& FunctionName)
{
	const FString Key = ClassName + TEXT("::") + FunctionName;
	if (const int32* Existing = FunctionTokenMap.Find(Key))
	{
		return *Existing;
	}

	UClass* Cls = FindClassByName(ClassName);
	if (Cls == nullptr)
	{
		return 0;
	}
	UFunction* Func = Cls->FindFunctionByName(FName(*FunctionName));
	if (Func == nullptr)
	{
		return 0;
	}

	FCachedFunction Entry;
	Entry.OwnerClass = Cls;
	Entry.Function = Func;
	for (TFieldIterator<FProperty> It(Func); It && (It->PropertyFlags & CPF_Parm); ++It)
	{
		FProperty* Parm = *It;
		if (Parm->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			Entry.ReturnParam = Parm;
		}
		else if (Parm->HasAnyPropertyFlags(CPF_OutParm) && !Parm->HasAnyPropertyFlags(CPF_ConstParm))
		{
			Entry.OutputParams.Add(Parm);
			if (Parm->HasAnyPropertyFlags(CPF_ReferenceParm))
			{
				Entry.InputParams.Add(Parm);
			}
		}
		else
		{
			Entry.InputParams.Add(Parm);
		}
	}

	const int32 Token = CachedFunctions.Add(MoveTemp(Entry)) + 1;
	FunctionTokenMap.Add(Key, Token);
	return Token;
}

int32 FAvidScriptReflectionBridge::ResolveProperty(const FString& ClassName, const FString& PropertyName)
{
	const FString Key = ClassName + TEXT("::") + PropertyName;
	if (const int32* Existing = PropertyTokenMap.Find(Key))
	{
		return *Existing;
	}

	UClass* Cls = FindClassByName(ClassName);
	if (Cls == nullptr)
	{
		return 0;
	}
	FProperty* Prop = Cls->FindPropertyByName(FName(*PropertyName));
	if (Prop == nullptr)
	{
		return 0;
	}

	FCachedProperty Entry;
	Entry.OwnerClass = Cls;
	Entry.PropertyName = FName(*PropertyName);
	Entry.Property = Prop;
	const int32 Token = CachedProperties.Add(MoveTemp(Entry)) + 1;
	PropertyTokenMap.Add(Key, Token);
	return Token;
}

FProperty* FAvidScriptReflectionBridge::ResolveLiveProperty(int32 PropToken, UObject* TargetObj, FString& OutTrapMessage)
{
	const int32 Idx = PropToken - 1;
	if (!CachedProperties.IsValidIndex(Idx))
	{
		OutTrapMessage = FString::Printf(TEXT("Invalid reflection property token %d."), PropToken);
		return nullptr;
	}
	FCachedProperty& Entry = CachedProperties[Idx];
	// Re-resolve if target object belongs to a structurally hot-reloaded dynamic class
	if (TargetObj != nullptr && TargetObj->GetClass() != Entry.OwnerClass.Get())
	{
		if (FProperty* DynamicProp = TargetObj->GetClass()->FindPropertyByName(Entry.PropertyName))
		{
			return DynamicProp;
		}
	}
	if (Entry.Property == nullptr || !Entry.OwnerClass.IsValid())
	{
		OutTrapMessage = FString::Printf(TEXT("Cached reflection property '%s' is no longer valid."), *Entry.PropertyName.ToString());
		return nullptr;
	}
	return Entry.Property;
}

bool FAvidScriptReflectionBridge::WritePropertyValue(
	const FProperty* Prop,
	const void* ValuePtr,
	TArrayView<uint8> Mem,
	int32& InOutOffset,
	int32 MaxEndOffset,
	FString& OutTrapMessage)
{
	if (const FIntProperty* IntProp = CastField<FIntProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		*reinterpret_cast<int32*>(Mem.GetData() + InOutOffset) = IntProp->GetPropertyValue(ValuePtr);
		InOutOffset += 4;
		return true;
	}
	if (const FInt64Property* Int64Prop = CastField<FInt64Property>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 8, MaxEndOffset, OutTrapMessage)) return false;
		*reinterpret_cast<int64*>(Mem.GetData() + InOutOffset) = Int64Prop->GetPropertyValue(ValuePtr);
		InOutOffset += 8;
		return true;
	}
	if (const FFloatProperty* FloatProp = CastField<FFloatProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		*reinterpret_cast<float*>(Mem.GetData() + InOutOffset) = FloatProp->GetPropertyValue(ValuePtr);
		InOutOffset += 4;
		return true;
	}
	if (const FDoubleProperty* DoubleProp = CastField<FDoubleProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 8, MaxEndOffset, OutTrapMessage)) return false;
		*reinterpret_cast<double*>(Mem.GetData() + InOutOffset) = DoubleProp->GetPropertyValue(ValuePtr);
		InOutOffset += 8;
		return true;
	}
	if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		*reinterpret_cast<int32*>(Mem.GetData() + InOutOffset) = BoolProp->GetPropertyValue(ValuePtr) ? 1 : 0;
		InOutOffset += 4;
		return true;
	}
	if (const FByteProperty* ByteProp = CastField<FByteProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		*reinterpret_cast<int32*>(Mem.GetData() + InOutOffset) = static_cast<int32>(ByteProp->GetPropertyValue(ValuePtr));
		InOutOffset += 4;
		return true;
	}
	if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		const int64 EnumVal = EnumProp->GetUnderlyingProperty()->GetSignedIntPropertyValue(ValuePtr);
		*reinterpret_cast<int32*>(Mem.GetData() + InOutOffset) = static_cast<int32>(EnumVal);
		InOutOffset += 4;
		return true;
	}
	if (const FStrProperty* StrProp = CastField<FStrProperty>(Prop))
	{
		return AvidScriptReflectCodecInternal::WriteLenPrefixedString(Mem, InOutOffset, MaxEndOffset, StrProp->GetPropertyValue(ValuePtr), OutTrapMessage);
	}
	if (const FNameProperty* NameProp = CastField<FNameProperty>(Prop))
	{
		return AvidScriptReflectCodecInternal::WriteLenPrefixedString(Mem, InOutOffset, MaxEndOffset, NameProp->GetPropertyValue(ValuePtr).ToString(), OutTrapMessage);
	}
	if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
	{
		return AvidScriptReflectCodecInternal::WriteLenPrefixedString(Mem, InOutOffset, MaxEndOffset, TextProp->GetPropertyValue(ValuePtr).ToString(), OutTrapMessage);
	}
	if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 8, MaxEndOffset, OutTrapMessage)) return false;
		UObject* Obj = ObjProp->GetObjectPropertyValue(ValuePtr);
		int64 Packed = 0;
		if (IsValid(Obj))
		{
			FAvidScriptObjectHandleResult Res;
			Packed = static_cast<int64>(ObjectRegistry.RegisterObject(Obj, Res, false).ToUInt64());
		}
		*reinterpret_cast<int64*>(Mem.GetData() + InOutOffset) = Packed;
		InOutOffset += 8;
		return true;
	}
	if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
	{
		if (StructProp->Struct == TBaseStructure<FVector>::Get())
		{
			if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 24, MaxEndOffset, OutTrapMessage)) return false;
			const FVector* V = static_cast<const FVector*>(ValuePtr);
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + InOutOffset);
			Dst[0] = V->X; Dst[1] = V->Y; Dst[2] = V->Z;
			InOutOffset += 24;
			return true;
		}
		if (StructProp->Struct == TBaseStructure<FRotator>::Get())
		{
			if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 24, MaxEndOffset, OutTrapMessage)) return false;
			const FRotator* R = static_cast<const FRotator*>(ValuePtr);
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + InOutOffset);
			Dst[0] = R->Pitch; Dst[1] = R->Yaw; Dst[2] = R->Roll;
			InOutOffset += 24;
			return true;
		}
		if (StructProp->Struct == FHitResult::StaticStruct())
		{
			if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 64, MaxEndOffset, OutTrapMessage)) return false;
			const FHitResult* Hit = static_cast<const FHitResult*>(ValuePtr);
			uint8* Base = Mem.GetData() + InOutOffset;
			*reinterpret_cast<int32*>(Base + 0) = Hit->bBlockingHit ? 1 : 0;
			*reinterpret_cast<float*>(Base + 4) = Hit->Distance;
			double* Pt = reinterpret_cast<double*>(Base + 8);
			Pt[0] = Hit->ImpactPoint.X; Pt[1] = Hit->ImpactPoint.Y; Pt[2] = Hit->ImpactPoint.Z;
			double* Nrm = reinterpret_cast<double*>(Base + 32);
			Nrm[0] = Hit->ImpactNormal.X; Nrm[1] = Hit->ImpactNormal.Y; Nrm[2] = Hit->ImpactNormal.Z;
			int64 ActorHandle = 0;
			if (AActor* HitActor = Hit->GetActor(); IsValid(HitActor))
			{
				FAvidScriptObjectHandleResult Res;
				ActorHandle = static_cast<int64>(ObjectRegistry.RegisterObject(HitActor, Res, false).ToUInt64());
			}
			*reinterpret_cast<int64*>(Base + 56) = ActorHandle;
			InOutOffset += 64;
			return AvidScriptReflectCodecInternal::WriteLenPrefixedString(Mem, InOutOffset, MaxEndOffset, Hit->BoneName.ToString(), OutTrapMessage);
		}
		if (StructProp->Struct != nullptr && StructProp->Struct->GetFName() == TEXT("GameplayTag"))
		{
			if (const FNameProperty* TagNameProp = FindFProperty<FNameProperty>(StructProp->Struct, TEXT("TagName")))
			{
				const FName TagName = TagNameProp->GetPropertyValue_InContainer(ValuePtr);
				return AvidScriptReflectCodecInternal::WriteLenPrefixedString(Mem, InOutOffset, MaxEndOffset, TagName.ToString(), OutTrapMessage);
			}
		}
	}

	OutTrapMessage = FString::Printf(TEXT("Unsupported UE reflection property type '%s' for '%s'."), *Prop->GetCPPType(), *Prop->GetName());
	return false;
}

bool FAvidScriptReflectionBridge::ReadPropertyValue(
	const FProperty* Prop,
	void* OutValuePtr,
	TArrayView<uint8> Mem,
	int32& InOutOffset,
	int32 MaxEndOffset,
	FString& OutTrapMessage)
{
	if (const FIntProperty* IntProp = CastField<FIntProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		IntProp->SetPropertyValue(OutValuePtr, *reinterpret_cast<const int32*>(Mem.GetData() + InOutOffset));
		InOutOffset += 4;
		return true;
	}
	if (const FInt64Property* Int64Prop = CastField<FInt64Property>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 8, MaxEndOffset, OutTrapMessage)) return false;
		Int64Prop->SetPropertyValue(OutValuePtr, *reinterpret_cast<const int64*>(Mem.GetData() + InOutOffset));
		InOutOffset += 8;
		return true;
	}
	if (const FFloatProperty* FloatProp = CastField<FFloatProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		FloatProp->SetPropertyValue(OutValuePtr, *reinterpret_cast<const float*>(Mem.GetData() + InOutOffset));
		InOutOffset += 4;
		return true;
	}
	if (const FDoubleProperty* DoubleProp = CastField<FDoubleProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 8, MaxEndOffset, OutTrapMessage)) return false;
		DoubleProp->SetPropertyValue(OutValuePtr, *reinterpret_cast<const double*>(Mem.GetData() + InOutOffset));
		InOutOffset += 8;
		return true;
	}
	if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		BoolProp->SetPropertyValue(OutValuePtr, *reinterpret_cast<const int32*>(Mem.GetData() + InOutOffset) != 0);
		InOutOffset += 4;
		return true;
	}
	if (const FByteProperty* ByteProp = CastField<FByteProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		ByteProp->SetPropertyValue(OutValuePtr, static_cast<uint8>(*reinterpret_cast<const int32*>(Mem.GetData() + InOutOffset)));
		InOutOffset += 4;
		return true;
	}
	if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 4, MaxEndOffset, OutTrapMessage)) return false;
		const int32 Val = *reinterpret_cast<const int32*>(Mem.GetData() + InOutOffset);
		EnumProp->GetUnderlyingProperty()->SetIntPropertyValue(OutValuePtr, static_cast<int64>(Val));
		InOutOffset += 4;
		return true;
	}
	if (const FStrProperty* StrProp = CastField<FStrProperty>(Prop))
	{
		FString S;
		if (!AvidScriptReflectCodecInternal::ReadLenPrefixedString(Mem, InOutOffset, MaxEndOffset, S, OutTrapMessage)) return false;
		StrProp->SetPropertyValue(OutValuePtr, MoveTemp(S));
		return true;
	}
	if (const FNameProperty* NameProp = CastField<FNameProperty>(Prop))
	{
		FString S;
		if (!AvidScriptReflectCodecInternal::ReadLenPrefixedString(Mem, InOutOffset, MaxEndOffset, S, OutTrapMessage)) return false;
		NameProp->SetPropertyValue(OutValuePtr, FName(*S));
		return true;
	}
	if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
	{
		FString S;
		if (!AvidScriptReflectCodecInternal::ReadLenPrefixedString(Mem, InOutOffset, MaxEndOffset, S, OutTrapMessage)) return false;
		TextProp->SetPropertyValue(OutValuePtr, FText::FromString(S));
		return true;
	}
	if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
	{
		if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 8, MaxEndOffset, OutTrapMessage)) return false;
		const int64 Packed = *reinterpret_cast<const int64*>(Mem.GetData() + InOutOffset);
		InOutOffset += 8;
		UObject* ResolvedObj = nullptr;
		if (Packed != 0)
		{
			ResolvedObj = ResolveTargetObject(Packed, OutTrapMessage);
			if (ResolvedObj == nullptr) return false;
			if (ObjProp->PropertyClass != nullptr && !ResolvedObj->IsA(ObjProp->PropertyClass))
			{
				OutTrapMessage = FString::Printf(
					TEXT("Object handle type mismatch for '%s': expected '%s', got '%s'."),
					*Prop->GetName(),
					*ObjProp->PropertyClass->GetName(),
					*ResolvedObj->GetClass()->GetName());
				return false;
			}
		}
		ObjProp->SetObjectPropertyValue(OutValuePtr, ResolvedObj);
		return true;
	}
	if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
	{
		if (StructProp->Struct == TBaseStructure<FVector>::Get())
		{
			if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 24, MaxEndOffset, OutTrapMessage)) return false;
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + InOutOffset);
			*static_cast<FVector*>(OutValuePtr) = FVector(Src[0], Src[1], Src[2]);
			InOutOffset += 24;
			return true;
		}
		if (StructProp->Struct == TBaseStructure<FRotator>::Get())
		{
			if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 24, MaxEndOffset, OutTrapMessage)) return false;
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + InOutOffset);
			*static_cast<FRotator*>(OutValuePtr) = FRotator(Src[0], Src[1], Src[2]);
			InOutOffset += 24;
			return true;
		}
		if (StructProp->Struct == FHitResult::StaticStruct())
		{
			if (!AvidScriptReflectCodecInternal::CheckRange(Mem, InOutOffset, 64, MaxEndOffset, OutTrapMessage)) return false;
			FHitResult* Hit = static_cast<FHitResult*>(OutValuePtr);
			const uint8* Base = Mem.GetData() + InOutOffset;
			Hit->bBlockingHit = (*reinterpret_cast<const int32*>(Base + 0) != 0);
			Hit->Distance = *reinterpret_cast<const float*>(Base + 4);
			const double* Pt = reinterpret_cast<const double*>(Base + 8);
			Hit->ImpactPoint = FVector(Pt[0], Pt[1], Pt[2]);
			const double* Nrm = reinterpret_cast<const double*>(Base + 32);
			Hit->ImpactNormal = FVector(Nrm[0], Nrm[1], Nrm[2]);
			const int64 ActorHandle = *reinterpret_cast<const int64*>(Base + 56);
			if (ActorHandle != 0)
			{
				UObject* Obj = ResolveTargetObject(ActorHandle, OutTrapMessage);
				if (Obj == nullptr) return false;
				if (AActor* Actor = Cast<AActor>(Obj))
				{
					Hit->HitObjectHandle = FActorInstanceHandle(Actor);
				}
			}
			else
			{
				Hit->HitObjectHandle = FActorInstanceHandle();
			}
			InOutOffset += 64;
			FString BoneStr;
			if (!AvidScriptReflectCodecInternal::ReadLenPrefixedString(Mem, InOutOffset, MaxEndOffset, BoneStr, OutTrapMessage))
			{
				return false;
			}
			Hit->BoneName = FName(*BoneStr);
			return true;
		}
		if (StructProp->Struct != nullptr && StructProp->Struct->GetFName() == TEXT("GameplayTag"))
		{
			if (const FNameProperty* TagNameProp = FindFProperty<FNameProperty>(StructProp->Struct, TEXT("TagName")))
			{
				FString TagStr;
				if (!AvidScriptReflectCodecInternal::ReadLenPrefixedString(Mem, InOutOffset, MaxEndOffset, TagStr, OutTrapMessage)) return false;
				TagNameProp->SetPropertyValue_InContainer(OutValuePtr, FName(*TagStr));
				return true;
			}
		}
	}

	OutTrapMessage = FString::Printf(TEXT("Unsupported UE reflection property type '%s' for '%s'."), *Prop->GetCPPType(), *Prop->GetName());
	return false;
}

bool FAvidScriptReflectionBridge::InvokeFunction(
	int64 PackedObjHandle,
	int32 FuncToken,
	TArrayView<uint8> ScratchMem,
	int32 ArgsOffset,
	int32 OutOffset,
	FString& OutTrapMessage)
{
	if (!IsInGameThread())
	{
		OutTrapMessage = TEXT("UE reflection invoke rejected off Game Thread.");
		return false;
	}
	const int32 Idx = FuncToken - 1;
	if (!CachedFunctions.IsValidIndex(Idx))
	{
		OutTrapMessage = FString::Printf(TEXT("Invalid reflection function token %d."), FuncToken);
		return false;
	}

	const FCachedFunction& Entry = CachedFunctions[Idx];
	UFunction* Func = Entry.Function.Get();
	UClass* OwnerClass = Entry.OwnerClass.Get();
	if (Func == nullptr || OwnerClass == nullptr)
	{
		OutTrapMessage = TEXT("Cached UFunction is no longer valid.");
		return false;
	}

	UObject* TargetObj = nullptr;
	if (PackedObjHandle == 0 && Func->HasAnyFunctionFlags(FUNC_Static))
	{
		TargetObj = OwnerClass->GetDefaultObject();
	}
	else
	{
		TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
		if (TargetObj == nullptr)
		{
			return false;
		}
		if (!TargetObj->IsA(OwnerClass))
		{
			OutTrapMessage = FString::Printf(
				TEXT("Target object '%s' is not an instance of '%s' for '%s'."),
				*TargetObj->GetClass()->GetName(),
				*OwnerClass->GetName(),
				*Func->GetName());
			return false;
		}
	}

	// Zero-frame UFunction fast path (never pass nullptr to UStruct::InitializeStruct!)
	if (Func->ParmsSize == 0)
	{
		TargetObj->ProcessEvent(Func, nullptr);
		return true;
	}

	uint8* ParmsBuf = static_cast<uint8*>(FMemory::Malloc(Func->ParmsSize, FMath::Max<uint32>(Func->GetMinAlignment(), 16u)));
	Func->InitializeStruct(ParmsBuf);

	int32 InCursor = ArgsOffset;
	for (FProperty* InParm : Entry.InputParams)
	{
		void* ParmAddr = InParm->ContainerPtrToValuePtr<void>(ParmsBuf);
		if (!ReadPropertyValue(InParm, ParmAddr, ScratchMem, InCursor, ScratchMem.Num(), OutTrapMessage))
		{
			Func->DestroyStruct(ParmsBuf);
			FMemory::Free(ParmsBuf);
			return false;
		}
	}

	TargetObj->ProcessEvent(Func, ParmsBuf);

	int32 OutCursor = OutOffset;
	bool bWriteOk = true;
	if (Entry.ReturnParam != nullptr)
	{
		const void* RetAddr = Entry.ReturnParam->ContainerPtrToValuePtr<void>(ParmsBuf);
		bWriteOk = WritePropertyValue(Entry.ReturnParam, RetAddr, ScratchMem, OutCursor, ScratchMem.Num(), OutTrapMessage);
	}
	for (FProperty* OutParm : Entry.OutputParams)
	{
		if (!bWriteOk) break;
		const void* OutAddr = OutParm->ContainerPtrToValuePtr<void>(ParmsBuf);
		bWriteOk = WritePropertyValue(OutParm, OutAddr, ScratchMem, OutCursor, ScratchMem.Num(), OutTrapMessage);
	}

	Func->DestroyStruct(ParmsBuf);
	FMemory::Free(ParmsBuf);
	return bWriteOk;
}

int32 FAvidScriptReflectionBridge::GetPropertyBytes(
	int64 PackedObjHandle,
	int32 PropToken,
	TArrayView<uint8> ScratchMem,
	int32 OutOffset,
	int32 MaxBytes,
	FString& OutTrapMessage)
{
	UObject* TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
	if (TargetObj == nullptr) return -1;
	FProperty* Prop = ResolveLiveProperty(PropToken, TargetObj, OutTrapMessage);
	if (Prop == nullptr) return -1;

	int32 Cursor = OutOffset;
	const void* ValPtr = Prop->ContainerPtrToValuePtr<void>(TargetObj);
	if (!WritePropertyValue(Prop, ValPtr, ScratchMem, Cursor, OutOffset + MaxBytes, OutTrapMessage))
	{
		return -1;
	}
	return Cursor - OutOffset;
}

bool FAvidScriptReflectionBridge::SetPropertyBytes(
	int64 PackedObjHandle,
	int32 PropToken,
	TArrayView<uint8> ScratchMem,
	int32 InOffset,
	int32 ByteLen,
	FString& OutTrapMessage)
{
	UObject* TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
	if (TargetObj == nullptr) return false;
	FProperty* Prop = ResolveLiveProperty(PropToken, TargetObj, OutTrapMessage);
	if (Prop == nullptr) return false;

	int32 Cursor = InOffset;
	void* ValPtr = Prop->ContainerPtrToValuePtr<void>(TargetObj);
	return ReadPropertyValue(Prop, ValPtr, ScratchMem, Cursor, InOffset + ByteLen, OutTrapMessage);
}

int32 FAvidScriptReflectionBridge::GetArrayLength(int64 PackedObjHandle, int32 PropToken, FString& OutTrapMessage)
{
	UObject* TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
	if (TargetObj == nullptr) return -1;
	FArrayProperty* ArrayProp = CastField<FArrayProperty>(ResolveLiveProperty(PropToken, TargetObj, OutTrapMessage));
	if (ArrayProp == nullptr)
	{
		if (OutTrapMessage.IsEmpty()) OutTrapMessage = TEXT("Target property is not a TArray.");
		return -1;
	}
	FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(TargetObj));
	return Helper.Num();
}

bool FAvidScriptReflectionBridge::ClearArray(int64 PackedObjHandle, int32 PropToken, FString& OutTrapMessage)
{
	UObject* TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
	if (TargetObj == nullptr) return false;
	FArrayProperty* ArrayProp = CastField<FArrayProperty>(ResolveLiveProperty(PropToken, TargetObj, OutTrapMessage));
	if (ArrayProp == nullptr)
	{
		if (OutTrapMessage.IsEmpty()) OutTrapMessage = TEXT("Target property is not a TArray.");
		return false;
	}
	FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(TargetObj));
	Helper.EmptyValues();
	return true;
}

int32 FAvidScriptReflectionBridge::GetArrayElement(
	int64 PackedObjHandle,
	int32 PropToken,
	int32 Index,
	TArrayView<uint8> ScratchMem,
	int32 OutOffset,
	int32 MaxBytes,
	FString& OutTrapMessage)
{
	UObject* TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
	if (TargetObj == nullptr) return -1;
	FArrayProperty* ArrayProp = CastField<FArrayProperty>(ResolveLiveProperty(PropToken, TargetObj, OutTrapMessage));
	if (ArrayProp == nullptr)
	{
		if (OutTrapMessage.IsEmpty()) OutTrapMessage = TEXT("Target property is not a TArray.");
		return -1;
	}
	FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(TargetObj));
	if (!Helper.IsValidIndex(Index))
	{
		OutTrapMessage = FString::Printf(TEXT("TArray index %d out of bounds (len=%d)."), Index, Helper.Num());
		return -1;
	}
	int32 Cursor = OutOffset;
	if (!WritePropertyValue(ArrayProp->Inner, Helper.GetRawPtr(Index), ScratchMem, Cursor, OutOffset + MaxBytes, OutTrapMessage))
	{
		return -1;
	}
	return Cursor - OutOffset;
}

bool FAvidScriptReflectionBridge::AddArrayElement(
	int64 PackedObjHandle,
	int32 PropToken,
	TArrayView<uint8> ScratchMem,
	int32 InOffset,
	int32 ByteLen,
	FString& OutTrapMessage)
{
	UObject* TargetObj = ResolveTargetObject(PackedObjHandle, OutTrapMessage);
	if (TargetObj == nullptr) return false;
	FArrayProperty* ArrayProp = CastField<FArrayProperty>(ResolveLiveProperty(PropToken, TargetObj, OutTrapMessage));
	if (ArrayProp == nullptr)
	{
		if (OutTrapMessage.IsEmpty()) OutTrapMessage = TEXT("Target property is not a TArray.");
		return false;
	}
	FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(TargetObj));
	const int32 NewIndex = Helper.AddValue();
	int32 Cursor = InOffset;
	if (!ReadPropertyValue(ArrayProp->Inner, Helper.GetRawPtr(NewIndex), ScratchMem, Cursor, InOffset + ByteLen, OutTrapMessage))
	{
		Helper.RemoveValues(NewIndex, 1);
		return false;
	}
	return true;
}
