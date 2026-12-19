#include "Runtime/AvidScriptRuntimeHost.h"

#include "AvidScriptHash.h"
#include "AvidScriptWasmEngine.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/ActorComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DrawDebugHelpers.h"
#include "Engine/HitResult.h"
#include "Engine/OverlapResult.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Networking/AvidScriptReplication.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogAvidScript2Runtime, Log, All);

namespace AvidScript2RuntimeHostInternal
{
	constexpr int32 ScratchInboundParamsOffset = 4096;
	constexpr int32 ScratchInboundParamStride = 256;
	constexpr int32 ScratchOutboundReturnOffset = 16384;

	static FString NormalizeScalarToken(const FString& Raw)
	{
		FString T = Raw.TrimStartAndEnd();
		if (T == TEXT("System.Int32") || T == TEXT("int")) return TEXT("int");
		if (T == TEXT("System.Int64") || T == TEXT("long")) return TEXT("long");
		if (T == TEXT("System.Single") || T == TEXT("float")) return TEXT("float");
		if (T == TEXT("System.Double") || T == TEXT("double")) return TEXT("double");
		if (T == TEXT("System.Boolean") || T == TEXT("bool")) return TEXT("bool");
		if (T == TEXT("System.String") || T == TEXT("string")) return TEXT("string");
		if (T == TEXT("System.Void") || T == TEXT("void")) return TEXT("void");
		return T;
	}

	static bool ValidateScratchRange(const TArrayView<uint8>& Mem, int32 Offset, int32 ByteCount, FString& OutTrap)
	{
		if (Offset < 0 || ByteCount < 0 || static_cast<int64>(Offset) + static_cast<int64>(ByteCount) > Mem.Num())
		{
			OutTrap = FString::Printf(TEXT("WASM scratch memory out of bounds (offset=%d, bytes=%d, size=%d)."), Offset, ByteCount, Mem.Num());
			return false;
		}
		return true;
	}

	static bool ReadUtf16FromScratch(const TArrayView<uint8>& Mem, int32 Offset, int32 CharCount, FString& OutString, FString& OutTrap)
	{
		OutString.Reset();
		if (CharCount <= 0)
		{
			return true;
		}
		if (!ValidateScratchRange(Mem, Offset, CharCount * static_cast<int32>(sizeof(UTF16CHAR)), OutTrap))
		{
			return false;
		}
		const UTF16CHAR* Src = reinterpret_cast<const UTF16CHAR*>(Mem.GetData() + Offset);
		OutString.Reserve(CharCount);
		for (int32 i = 0; i < CharCount; ++i)
		{
			OutString.AppendChar(static_cast<TCHAR>(Src[i]));
		}
		return true;
	}

	static bool WriteUtf16ToScratch(const TArrayView<uint8>& Mem, int32 Offset, int32 MaxChars, const FString& InString, int32& OutWrittenChars, FString& OutTrap)
	{
		const int32 Len = FMath::Min(InString.Len(), FMath::Max(0, MaxChars));
		OutWrittenChars = Len;
		if (Len == 0)
		{
			return true;
		}
		if (!ValidateScratchRange(Mem, Offset, Len * static_cast<int32>(sizeof(UTF16CHAR)), OutTrap))
		{
			return false;
		}
		UTF16CHAR* Dst = reinterpret_cast<UTF16CHAR*>(Mem.GetData() + Offset);
		for (int32 i = 0; i < Len; ++i)
		{
			Dst[i] = static_cast<UTF16CHAR>(InString[i]);
		}
		return true;
	}
}

struct FAvidScriptRuntimeHost::FLoadedModule
{
	FString ModuleId;
	FString WasmSha256;
	TSharedPtr<FAvidScriptWasmModule> CompiledModule;
	TUniquePtr<FAvidScriptWasmInstance> ActiveInstance;
	TArray<FName> RegisteredClassNames;
};

struct FAvidScriptRuntimeHost::FLoadedWitComponent
{
	FString ComponentId;
	FString InterfaceName;
	TSharedPtr<FAvidScriptWasmComponent> CompiledComponent;
	TUniquePtr<FAvidScriptWasmComponentInstance> ActiveInstance;
	TArray<FAvidScriptWitFuncBinding> Bindings;
};

FAvidScriptRuntimeHost::FAvidScriptRuntimeHost()
	: ReflectionBridge(ObjectRegistry)
{
}

FAvidScriptRuntimeHost::~FAvidScriptRuntimeHost()
{
	Shutdown();
}

FAvidScriptRuntimeHost& FAvidScriptRuntimeHost::Get()
{
	static FAvidScriptRuntimeHost Singleton;
	return Singleton;
}

bool FAvidScriptRuntimeHost::Initialize(FString& OutError)
{
	OutError.Reset();
	if (WasmEngine.IsValid())
	{
		return true;
	}

	FAvidScriptWasmEngineConfig Config;
	Config.bEnableGc = true;
	Config.bEnableExceptions = true;
	Config.bEnableTailCall = true;
	Config.bEnableEpochInterruption = true;
	Config.bOptimizeForSpeed = false; // Fast Cranelift compile for Editor hot reload

	WasmEngine = FAvidScriptWasmEngine::Create(Config, OutError);
	return WasmEngine.IsValid();
}

UObject* FAvidScriptRuntimeHost::ResolveHandleChecked(int64 PackedHandle, FString& OutTrapMessage) const
{
	if (!IsInGameThread())
	{
		OutTrapMessage = TEXT("UE host FFI call rejected off Game Thread.");
		return nullptr;
	}
	const FAvidScriptObjectHandle Handle = FAvidScriptObjectHandle::FromUInt64(static_cast<uint64>(PackedHandle));
	FAvidScriptObjectHandleResult HandleRes;
	UObject* Obj = ObjectRegistry.ResolveObject(Handle, HandleRes, false);
	if (Obj == nullptr)
	{
		OutTrapMessage = HandleRes.ErrorMessage;
		return nullptr;
	}
	return Obj;
}

FProperty* FAvidScriptRuntimeHost::ResolveScriptPropertyChecked(
	int64 PackedHandle,
	int32 PropIndex,
	UObject*& OutObject,
	FString& OutTrapMessage) const
{
	OutObject = ResolveHandleChecked(PackedHandle, OutTrapMessage);
	if (OutObject == nullptr)
	{
		return nullptr;
	}
	const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(OutObject->GetClass());
	if (DynClass == nullptr)
	{
		OutTrapMessage = TEXT("Target UObject is not an instance of UAvidScriptDynamicClass.");
		return nullptr;
	}
	FProperty* Prop = DynClass->GetScriptPropertyByIndex(PropIndex);
	if (Prop == nullptr)
	{
		OutTrapMessage = FString::Printf(TEXT("Script property index %d out of range on class '%s'."), PropIndex, *DynClass->GetName());
		return nullptr;
	}
	return Prop;
}

void FAvidScriptRuntimeHost::BuildRawFastHostImports(TArray<FAvidScriptWasmRawHostImport>& OutRawImports)
{
	using K = EAvidScriptWasmValKind;
	FAvidScriptObjectRegistry* RegistryPtr = &ObjectRegistry;

	auto AddRaw = [&](const TCHAR* Name, TArray<K> Params, TArray<K> Results, FAvidScriptWasmRawCallback Fn)
	{
		FAvidScriptWasmRawHostImport Imp;
		Imp.ModuleName = TEXT("ue");
		Imp.FunctionName = Name;
		Imp.Params = MoveTemp(Params);
		Imp.Results = MoveTemp(Results);
		Imp.RawCallback = Fn;
		Imp.UserData = RegistryPtr;
		OutRawImports.Add(MoveTemp(Imp));
	};

	auto ResolveFastPropPtr = [](void* UserData, int64 PackedHandle, int32 PropIdx, EAvidScriptFastPropKind ExpectedKind, void*& OutPtr) -> const char*
	{
		if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
		const FAvidScriptObjectRegistry* Reg = static_cast<const FAvidScriptObjectRegistry*>(UserData);
		UObject* Obj = Reg->ResolveObjectFast(static_cast<uint64>(PackedHandle));
		if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle in fast property FFI.";
		const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
		if (UNLIKELY(DynClass == nullptr)) return "Target UObject is not a UAvidScriptDynamicClass.";
		const FAvidScriptFastPropSlot* Slot = DynClass->GetFastScriptPropertySlot(PropIdx);
		if (UNLIKELY(Slot == nullptr || Slot->Offset < 0 || Slot->Kind != ExpectedKind)) return "Fast property index or type mismatch.";
		OutPtr = reinterpret_cast<uint8*>(Obj) + Slot->Offset;
		return nullptr;
	};
	(void)ResolveFastPropPtr; // helper pattern inlined in static lambdas below

	// --- Sub-100ns Direct O(1) Member-Offset Scalar UPROPERTY Accessors (100% {Slot,Generation} checked!) ---
	AddRaw(TEXT("prop_get_i32"), { K::I64, K::I32 }, { K::I32 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Int32)) return "Expected int32 script property.";
			A[0].I32 = *reinterpret_cast<const int32*>(reinterpret_cast<const uint8*>(Obj) + S->Offset);
			return nullptr;
		});

	AddRaw(TEXT("prop_set_i32"), { K::I64, K::I32, K::I32 }, {},
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Int32)) return "Expected int32 script property.";
			int32* Dst = reinterpret_cast<int32*>(reinterpret_cast<uint8*>(Obj) + S->Offset);
			const int32 NewVal = A[2].I32;
			if (UNLIKELY(S->bReplicated))
			{
				if (*Dst != NewVal)
				{
					*Dst = NewVal;
					FAvidScriptReplication::MarkPropertyDirtyByRepIndex(Obj, S->RepIndex);
				}
			}
			else
			{
				*Dst = NewVal;
			}
			return nullptr;
		});

	AddRaw(TEXT("prop_get_i64"), { K::I64, K::I32 }, { K::I64 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Int64)) return "Expected int64 script property.";
			A[0].I64 = *reinterpret_cast<const int64*>(reinterpret_cast<const uint8*>(Obj) + S->Offset);
			return nullptr;
		});

	AddRaw(TEXT("prop_set_i64"), { K::I64, K::I32, K::I64 }, {},
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Int64)) return "Expected int64 script property.";
			int64* Dst = reinterpret_cast<int64*>(reinterpret_cast<uint8*>(Obj) + S->Offset);
			const int64 NewVal = A[2].I64;
			if (UNLIKELY(S->bReplicated))
			{
				if (*Dst != NewVal)
				{
					*Dst = NewVal;
					FAvidScriptReplication::MarkPropertyDirtyByRepIndex(Obj, S->RepIndex);
				}
			}
			else
			{
				*Dst = NewVal;
			}
			return nullptr;
		});

	AddRaw(TEXT("prop_get_f32"), { K::I64, K::I32 }, { K::F32 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Float)) return "Expected float script property.";
			A[0].F32 = *reinterpret_cast<const float*>(reinterpret_cast<const uint8*>(Obj) + S->Offset);
			return nullptr;
		});

	AddRaw(TEXT("prop_set_f32"), { K::I64, K::I32, K::F32 }, {},
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Float)) return "Expected float script property.";
			float* Dst = reinterpret_cast<float*>(reinterpret_cast<uint8*>(Obj) + S->Offset);
			const float NewVal = A[2].F32;
			if (UNLIKELY(S->bReplicated))
			{
				if (FMemory::Memcmp(Dst, &NewVal, sizeof(float)) != 0)
				{
					*Dst = NewVal;
					FAvidScriptReplication::MarkPropertyDirtyByRepIndex(Obj, S->RepIndex);
				}
			}
			else
			{
				*Dst = NewVal;
			}
			return nullptr;
		});

	AddRaw(TEXT("prop_get_f64"), { K::I64, K::I32 }, { K::F64 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Double)) return "Expected double script property.";
			A[0].F64 = *reinterpret_cast<const double*>(reinterpret_cast<const uint8*>(Obj) + S->Offset);
			return nullptr;
		});

	AddRaw(TEXT("prop_set_f64"), { K::I64, K::I32, K::F64 }, {},
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Double)) return "Expected double script property.";
			double* Dst = reinterpret_cast<double*>(reinterpret_cast<uint8*>(Obj) + S->Offset);
			const double NewVal = A[2].F64;
			if (UNLIKELY(S->bReplicated))
			{
				if (FMemory::Memcmp(Dst, &NewVal, sizeof(double)) != 0)
				{
					*Dst = NewVal;
					FAvidScriptReplication::MarkPropertyDirtyByRepIndex(Obj, S->RepIndex);
				}
			}
			else
			{
				*Dst = NewVal;
			}
			return nullptr;
		});

	AddRaw(TEXT("prop_get_bool"), { K::I64, K::I32 }, { K::I32 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Bool)) return "Expected bool script property.";
			A[0].I32 = (*reinterpret_cast<const bool*>(reinterpret_cast<const uint8*>(Obj) + S->Offset)) ? 1 : 0;
			return nullptr;
		});

	AddRaw(TEXT("prop_set_bool"), { K::I64, K::I32, K::I32 }, {},
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			UObject* Obj = static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64));
			if (UNLIKELY(Obj == nullptr)) return "Invalid or stale UObject handle.";
			const UAvidScriptDynamicClass* DC = Cast<UAvidScriptDynamicClass>(Obj->GetClass());
			const FAvidScriptFastPropSlot* S = DC ? DC->GetFastScriptPropertySlot(A[1].I32) : nullptr;
			if (UNLIKELY(S == nullptr || S->Kind != EAvidScriptFastPropKind::Bool)) return "Expected bool script property.";
			bool* Dst = reinterpret_cast<bool*>(reinterpret_cast<uint8*>(Obj) + S->Offset);
			const bool NewVal = (A[2].I32 != 0);
			if (UNLIKELY(S->bReplicated))
			{
				if (*Dst != NewVal)
				{
					*Dst = NewVal;
					FAvidScriptReplication::MarkPropertyDirtyByRepIndex(Obj, S->RepIndex);
				}
			}
			else
			{
				*Dst = NewVal;
			}
			return nullptr;
		});

	// --- Register-Passed 64-bit LWC Actor Transform Fast Primitives (ZERO linear scratch roundtrip!) ---
	AddRaw(TEXT("actor_get_loc_x"), { K::I64 }, { K::F64 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			AActor* Actor = Cast<AActor>(static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64)));
			if (UNLIKELY(Actor == nullptr)) return "Invalid or stale AActor handle.";
			A[0].F64 = Actor->GetActorLocation().X;
			return nullptr;
		});

	AddRaw(TEXT("actor_get_loc_y"), { K::I64 }, { K::F64 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			AActor* Actor = Cast<AActor>(static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64)));
			if (UNLIKELY(Actor == nullptr)) return "Invalid or stale AActor handle.";
			A[0].F64 = Actor->GetActorLocation().Y;
			return nullptr;
		});

	AddRaw(TEXT("actor_get_loc_z"), { K::I64 }, { K::F64 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			AActor* Actor = Cast<AActor>(static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64)));
			if (UNLIKELY(Actor == nullptr)) return "Invalid or stale AActor handle.";
			A[0].F64 = Actor->GetActorLocation().Z;
			return nullptr;
		});

	AddRaw(TEXT("actor_set_loc_xyz"), { K::I64, K::F64, K::F64, K::F64 }, { K::I32 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			AActor* Actor = Cast<AActor>(static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64)));
			if (UNLIKELY(Actor == nullptr)) return "Invalid or stale AActor handle.";
			A[0].I32 = Actor->SetActorLocation(FVector(A[1].F64, A[2].F64, A[3].F64), false, nullptr, ETeleportType::TeleportPhysics) ? 1 : 0;
			return nullptr;
		});

	AddRaw(TEXT("actor_add_offset_xyz"), { K::I64, K::F64, K::F64, K::F64 }, { K::I32 },
		[](void* UD, FAvidScriptWasmRawVal* A, int32) -> const char*
		{
			if (UNLIKELY(!IsInGameThread())) return "UE fast FFI rejected off Game Thread.";
			AActor* Actor = Cast<AActor>(static_cast<const FAvidScriptObjectRegistry*>(UD)->ResolveObjectFast(static_cast<uint64>(A[0].I64)));
			if (UNLIKELY(Actor == nullptr)) return "Invalid or stale AActor handle.";
			Actor->AddActorWorldOffset(FVector(A[1].F64, A[2].F64, A[3].F64), false, nullptr, ETeleportType::TeleportPhysics);
			A[0].I32 = 1;
			return nullptr;
		});
}

void FAvidScriptRuntimeHost::BuildHostImports(TArray<FAvidScriptWasmHostImport>& OutImports, const FString& OwningModuleId)
{
	using K = EAvidScriptWasmValKind;

	auto AddModuleImport = [&](const TCHAR* ModName, const TCHAR* Name, TArray<K> Params, TArray<K> Results, FAvidScriptWasmHostCallback Cb)
	{
		FAvidScriptWasmHostImport Imp;
		Imp.ModuleName = ModName;
		Imp.FunctionName = Name;
		Imp.Params = MoveTemp(Params);
		Imp.Results = MoveTemp(Results);
		Imp.Callback = MoveTemp(Cb);
		OutImports.Add(MoveTemp(Imp));
	};

	auto AddImport = [&](const TCHAR* Name, TArray<K> Params, TArray<K> Results, FAvidScriptWasmHostCallback Cb)
	{
		AddModuleImport(TEXT("ue"), Name, MoveTemp(Params), MoveTemp(Results), MoveTemp(Cb));
	};

	// --- O(1) Typed UPROPERTY Accessors (non-scalar scratch helpers; hot scalars live in BuildRawFastHostImports!) ---
	AddImport(TEXT("prop_get_str"), { K::I64, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UObject* Obj = nullptr;
			FProperty* Prop = ResolveScriptPropertyChecked(Args[0].As.I64, Args[1].As.I32, Obj, Trap);
			const FStrProperty* StrProp = CastField<FStrProperty>(Prop);
			if (StrProp == nullptr)
			{
				if (Trap.IsEmpty()) Trap = TEXT("Property type mismatch: expected FString.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for prop_get_str.");
				return false;
			}
			const FString Val = StrProp->GetPropertyValue_InContainer(Obj);
			int32 Written = 0;
			if (!AvidScript2RuntimeHostInternal::WriteUtf16ToScratch(Mem, Args[2].As.I32, Args[3].As.I32, Val, Written, Trap))
			{
				return false;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(Written);
			return true;
		});

	AddImport(TEXT("prop_set_str"), { K::I64, K::I32, K::I32, K::I32 }, {},
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			UObject* Obj = nullptr;
			FProperty* Prop = ResolveScriptPropertyChecked(Args[0].As.I64, Args[1].As.I32, Obj, Trap);
			const FStrProperty* StrProp = CastField<FStrProperty>(Prop);
			if (StrProp == nullptr)
			{
				if (Trap.IsEmpty()) Trap = TEXT("Property type mismatch: expected FString.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for prop_set_str.");
				return false;
			}
			FString Val;
			if (!AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[2].As.I32, Args[3].As.I32, Val, Trap))
			{
				return false;
			}
			if ((StrProp->PropertyFlags & CPF_Net) != 0)
			{
				const FString OldVal = StrProp->GetPropertyValue_InContainer(Obj);
				if (!OldVal.Equals(Val, ESearchCase::CaseSensitive))
				{
					StrProp->SetPropertyValue_InContainer(Obj, Val);
					FAvidScriptReplication::MarkPropertyDirty(Obj, StrProp);
				}
			}
			else
			{
				StrProp->SetPropertyValue_InContainer(Obj, Val);
			}
			return true;
		});

	AddImport(TEXT("prop_get_vec3"), { K::I64, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UObject* Obj = nullptr;
			FProperty* Prop = ResolveScriptPropertyChecked(Args[0].As.I64, Args[1].As.I32, Obj, Trap);
			const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (StructProp == nullptr || StructProp->Struct != TBaseStructure<FVector>::Get())
			{
				if (Trap.IsEmpty()) Trap = TEXT("Property type mismatch: expected FVector.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[2].As.I32, 24, Trap))
			{
				return false;
			}
			const FVector* Vec = StructProp->ContainerPtrToValuePtr<FVector>(Obj);
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + Args[2].As.I32);
			Dst[0] = Vec->X;
			Dst[1] = Vec->Y;
			Dst[2] = Vec->Z;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("prop_set_vec3"), { K::I64, K::I32, K::I32 }, {},
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			UObject* Obj = nullptr;
			FProperty* Prop = ResolveScriptPropertyChecked(Args[0].As.I64, Args[1].As.I32, Obj, Trap);
			const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (StructProp == nullptr || StructProp->Struct != TBaseStructure<FVector>::Get())
			{
				if (Trap.IsEmpty()) Trap = TEXT("Property type mismatch: expected FVector.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[2].As.I32, 24, Trap))
			{
				return false;
			}
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + Args[2].As.I32);
			FVector* Vec = StructProp->ContainerPtrToValuePtr<FVector>(Obj);
			const FVector NewVec(Src[0], Src[1], Src[2]);
			if ((StructProp->PropertyFlags & CPF_Net) != 0)
			{
				if (*Vec != NewVec)
				{
					*Vec = NewVec;
					FAvidScriptReplication::MarkPropertyDirty(Obj, StructProp);
				}
			}
			else
			{
				*Vec = NewVec;
			}
			return true;
		});

	AddImport(TEXT("prop_get_rot3"), { K::I64, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UObject* Obj = nullptr;
			FProperty* Prop = ResolveScriptPropertyChecked(Args[0].As.I64, Args[1].As.I32, Obj, Trap);
			const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (StructProp == nullptr || StructProp->Struct != TBaseStructure<FRotator>::Get())
			{
				if (Trap.IsEmpty()) Trap = TEXT("Property type mismatch: expected FRotator.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[2].As.I32, 24, Trap))
			{
				return false;
			}
			const FRotator* Rot = StructProp->ContainerPtrToValuePtr<FRotator>(Obj);
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + Args[2].As.I32);
			Dst[0] = Rot->Pitch;
			Dst[1] = Rot->Yaw;
			Dst[2] = Rot->Roll;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("prop_set_rot3"), { K::I64, K::I32, K::I32 }, {},
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			UObject* Obj = nullptr;
			FProperty* Prop = ResolveScriptPropertyChecked(Args[0].As.I64, Args[1].As.I32, Obj, Trap);
			const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (StructProp == nullptr || StructProp->Struct != TBaseStructure<FRotator>::Get())
			{
				if (Trap.IsEmpty()) Trap = TEXT("Property type mismatch: expected FRotator.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[2].As.I32, 24, Trap))
			{
				return false;
			}
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + Args[2].As.I32);
			FRotator* Rot = StructProp->ContainerPtrToValuePtr<FRotator>(Obj);
			const FRotator NewRot(Src[0], Src[1], Src[2]);
			if ((StructProp->PropertyFlags & CPF_Net) != 0)
			{
				if (*Rot != NewRot)
				{
					*Rot = NewRot;
					FAvidScriptReplication::MarkPropertyDirty(Obj, StructProp);
				}
			}
			else
			{
				*Rot = NewRot;
			}
			return true;
		});

	// --- Native 64-bit LWC Actor Transform & Object Host Calls ---
	AddImport(TEXT("actor_get_location"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr)
			{
				if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[1].As.I32, 24, Trap))
			{
				return false;
			}
			const FVector Loc = Actor->GetActorLocation();
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + Args[1].As.I32);
			Dst[0] = Loc.X;
			Dst[1] = Loc.Y;
			Dst[2] = Loc.Z;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("actor_set_location"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr)
			{
				if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[1].As.I32, 24, Trap))
			{
				return false;
			}
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + Args[1].As.I32);
			const bool bMoved = Actor->SetActorLocation(FVector(Src[0], Src[1], Src[2]));
			Res[0] = FAvidScriptWasmValue::MakeI32(bMoved ? 1 : 0);
			return true;
		});

	AddImport(TEXT("actor_get_rotation"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr)
			{
				if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[1].As.I32, 24, Trap))
			{
				return false;
			}
			const FRotator Rot = Actor->GetActorRotation();
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + Args[1].As.I32);
			Dst[0] = Rot.Pitch;
			Dst[1] = Rot.Yaw;
			Dst[2] = Rot.Roll;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("actor_set_rotation"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr)
			{
				if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor.");
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[1].As.I32, 24, Trap))
			{
				return false;
			}
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + Args[1].As.I32);
			const bool bRotated = Actor->SetActorRotation(FRotator(Src[0], Src[1], Src[2]));
			Res[0] = FAvidScriptWasmValue::MakeI32(bRotated ? 1 : 0);
			return true;
		});

	// --- AvidScript 2.1B Full UE 5.8 Gameplay APIs (Transform, Offset, SpawnActor, Destroy, Components, LineTrace, Overlap, Multicast Events) ---
	AddImport(TEXT("actor_get_transform"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor."); return false; }
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[1].As.I32, 80, Trap)) return false;
			const FTransform Xf = Actor->GetActorTransform();
			const FQuat Q = Xf.GetRotation();
			const FVector L = Xf.GetLocation();
			const FVector S = Xf.GetScale3D();
			double* Dst = reinterpret_cast<double*>(Mem.GetData() + Args[1].As.I32);
			Dst[0] = Q.X; Dst[1] = Q.Y; Dst[2] = Q.Z; Dst[3] = Q.W;
			Dst[4] = L.X; Dst[5] = L.Y; Dst[6] = L.Z;
			Dst[7] = S.X; Dst[8] = S.Y; Dst[9] = S.Z;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("actor_set_transform"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor."); return false; }
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[1].As.I32, 80, Trap)) return false;
			const double* Src = reinterpret_cast<const double*>(Mem.GetData() + Args[1].As.I32);
			const FTransform Xf(FQuat(Src[0], Src[1], Src[2], Src[3]), FVector(Src[4], Src[5], Src[6]), FVector(Src[7], Src[8], Src[9]));
			const bool bOk = Actor->SetActorTransform(Xf, false, nullptr, ETeleportType::TeleportPhysics);
			Res[0] = FAvidScriptWasmValue::MakeI32(bOk ? 1 : 0);
			return true;
		});

	AddImport(TEXT("actor_add_world_offset"), { K::I64, K::F64, K::F64, K::F64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor."); return false; }
			Actor->AddActorWorldOffset(FVector(Args[1].As.F64, Args[2].As.F64, Args[3].As.F64), Args[4].As.I32 != 0);
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("actor_get_world"), { K::I64 }, { K::I64 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UObject* Obj = ResolveHandleChecked(Args[0].As.I64, Trap);
			if (Obj == nullptr) return false;
			UWorld* World = Obj->GetWorld();
			if (World == nullptr)
			{
				Res[0] = FAvidScriptWasmValue::MakeI64(0);
				return true;
			}
			FAvidScriptObjectHandleResult HRes;
			const FAvidScriptObjectHandle H = ObjectRegistry.RegisterObject(World, HRes, false);
			Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(H.ToUInt64()));
			return true;
		});

	AddImport(TEXT("actor_destroy"), { K::I64 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor."); return false; }
			Res[0] = FAvidScriptWasmValue::MakeI32(Actor->Destroy() ? 1 : 0);
			return true;
		});

	auto ResolveUeClass = [](const FString& Name) -> UClass*
	{
		if (UAvidScriptDynamicClass* Dyn = FAvidScriptDynamicTypeRegistry::Get().FindClass(FName(*Name))) return Dyn;
		if (UClass* Exact = FindFirstObject<UClass>(*Name, EFindFirstObjectOptions::NativeFirst)) return Exact;
		if (Name.Len() > 1 && (Name[0] == TEXT('A') || Name[0] == TEXT('U')))
		{
			return FindFirstObject<UClass>(*Name.RightChop(1), EFindFirstObjectOptions::NativeFirst);
		}
		return nullptr;
	};

	AddImport(TEXT("actor_get_component"), { K::I64, K::I32, K::I32 }, { K::I64 },
		[this, ResolveUeClass](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor."); return false; }
			TArrayView<uint8> Mem;
			FString ClassName;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[1].As.I32, Args[2].As.I32, ClassName, Trap)) return false;
			UClass* CompClass = ResolveUeClass(ClassName);
			if (CompClass == nullptr || !CompClass->IsChildOf(UActorComponent::StaticClass()))
			{
				Res[0] = FAvidScriptWasmValue::MakeI64(0);
				return true;
			}
			UActorComponent* Comp = Actor->GetComponentByClass(CompClass);
			if (Comp == nullptr)
			{
				Res[0] = FAvidScriptWasmValue::MakeI64(0);
				return true;
			}
			FAvidScriptObjectHandleResult HRes;
			const FAvidScriptObjectHandle H = ObjectRegistry.RegisterObject(Comp, HRes, false);
			Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(H.ToUInt64()));
			return true;
		});

	AddImport(TEXT("actor_add_component"), { K::I64, K::I32, K::I32, K::I32 }, { K::I64 },
		[this, ResolveUeClass](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("Handle does not resolve to an AActor."); return false; }
			TArrayView<uint8> Mem;
			FString ClassName;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[1].As.I32, Args[2].As.I32, ClassName, Trap)) return false;
			UClass* CompClass = ResolveUeClass(ClassName);
			if (CompClass == nullptr || !CompClass->IsChildOf(UActorComponent::StaticClass()))
			{
				Trap = FString::Printf(TEXT("actor_add_component: '%s' is not a valid UActorComponent subclass."), *ClassName);
				return false;
			}
			UActorComponent* Comp = NewObject<UActorComponent>(Actor, CompClass);
			if (Comp == nullptr) { Res[0] = FAvidScriptWasmValue::MakeI64(0); return true; }
			if (USceneComponent* SceneComp = Cast<USceneComponent>(Comp))
			{
				if (Args[3].As.I32 != 0 || Actor->GetRootComponent() == nullptr)
				{
					Actor->SetRootComponent(SceneComp);
				}
				else
				{
					SceneComp->SetupAttachment(Actor->GetRootComponent());
				}
			}
			Comp->RegisterComponent();
			FAvidScriptObjectHandleResult HRes;
			const FAvidScriptObjectHandle H = ObjectRegistry.RegisterObject(Comp, HRes, false);
			Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(H.ToUInt64()));
			return true;
		});

	AddImport(TEXT("world_spawn_actor"), { K::I64, K::I32, K::I32, K::I32 }, { K::I64 },
		[this, ResolveUeClass](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("world_spawn_actor: handle does not resolve to a UWorld."); return false; }
			TArrayView<uint8> Mem;
			FString ClassName;
			if (!Ctx.GetLinearMemory(Mem)
				|| !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[1].As.I32, Args[2].As.I32, ClassName, Trap)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Args[3].As.I32, 48, Trap))
			{
				return false;
			}
			UClass* SpawnClass = ResolveUeClass(ClassName);
			if (SpawnClass == nullptr || !SpawnClass->IsChildOf(AActor::StaticClass()))
			{
				Trap = FString::Printf(TEXT("world_spawn_actor: '%s' is not a valid AActor subclass."), *ClassName);
				return false;
			}
			const double* Xf = reinterpret_cast<const double*>(Mem.GetData() + Args[3].As.I32);
			const FVector Loc(Xf[0], Xf[1], Xf[2]);
			const FRotator Rot(Xf[3], Xf[4], Xf[5]);
			FActorSpawnParameters Params;
			Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			AActor* Spawned = World->SpawnActor<AActor>(SpawnClass, Loc, Rot, Params);
			if (Spawned == nullptr) { Res[0] = FAvidScriptWasmValue::MakeI64(0); return true; }
			FAvidScriptObjectHandleResult HRes;
			const FAvidScriptObjectHandle H = ObjectRegistry.RegisterObject(Spawned, HRes, false);
			Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(H.ToUInt64()));
			return true;
		});

	AddImport(TEXT("world_line_trace_single"), { K::I64, K::I32, K::I32, K::I32, K::I64 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("world_line_trace_single: handle does not resolve to a UWorld."); return false; }
			TArrayView<uint8> Mem;
			const int32 InOff = Args[1].As.I32;
			const int32 OutOff = Args[2].As.I32;
			if (!Ctx.GetLinearMemory(Mem)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, InOff, 48, Trap)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, OutOff, 128, Trap))
			{
				return false;
			}
			const double* Pts = reinterpret_cast<const double*>(Mem.GetData() + InOff);
			const FVector Start(Pts[0], Pts[1], Pts[2]);
			const FVector End(Pts[3], Pts[4], Pts[5]);
			FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(AvidScriptLineTrace), false);
			if (Args[4].As.I64 != 0)
			{
				FString IgnoreTrap;
				if (AActor* IgnoreActor = Cast<AActor>(ResolveHandleChecked(Args[4].As.I64, IgnoreTrap)))
				{
					QueryParams.AddIgnoredActor(IgnoreActor);
				}
			}
			FHitResult Hit;
			const ECollisionChannel Channel = static_cast<ECollisionChannel>(FMath::Clamp(Args[3].As.I32, 0, 31));
			const bool bHit = World->LineTraceSingleByChannel(Hit, Start, End, Channel, QueryParams);
			if (!bHit)
			{
				Res[0] = FAvidScriptWasmValue::MakeI32(0);
				return true;
			}

			// Write FHitResult in exact UeReflect.ReadHitResult layout:
			// [0]=BlockingHit(i32), [4]=Distance(f32), [8]=ImpactPoint(3*f64), [32]=ImpactNormal(3*f64), [56]=HitActorHandle(i64), [64]=BoneName(len-prefixed UTF16)
			uint8* OutPtr = Mem.GetData() + OutOff;
			*reinterpret_cast<int32*>(OutPtr + 0) = Hit.bBlockingHit ? 1 : 0;
			*reinterpret_cast<float*>(OutPtr + 4) = Hit.Distance;
			double* ImpPt = reinterpret_cast<double*>(OutPtr + 8);
			ImpPt[0] = Hit.ImpactPoint.X; ImpPt[1] = Hit.ImpactPoint.Y; ImpPt[2] = Hit.ImpactPoint.Z;
			double* ImpNrm = reinterpret_cast<double*>(OutPtr + 32);
			ImpNrm[0] = Hit.ImpactNormal.X; ImpNrm[1] = Hit.ImpactNormal.Y; ImpNrm[2] = Hit.ImpactNormal.Z;
			uint64 HitActorPacked = 0;
			if (AActor* HitActor = Hit.GetActor())
			{
				FAvidScriptObjectHandleResult HRes;
				HitActorPacked = ObjectRegistry.RegisterObject(HitActor, HRes, false).ToUInt64();
			}
			*reinterpret_cast<int64*>(OutPtr + 56) = static_cast<int64>(HitActorPacked);
			const FString BoneStr = Hit.BoneName.IsNone() ? FString() : Hit.BoneName.ToString();
			int32 WrittenChars = 0;
			if (!AvidScript2RuntimeHostInternal::WriteUtf16ToScratch(Mem, OutOff + 68, 256, BoneStr, WrittenChars, Trap))
			{
				return false;
			}
			*reinterpret_cast<int32*>(OutPtr + 64) = WrittenChars;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("world_overlap_sphere_actors"), { K::I64, K::I32, K::F64, K::I32, K::I64, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("world_overlap_sphere_actors: handle does not resolve to a UWorld."); return false; }
			const int32 CenterOff = Args[1].As.I32;
			const double Radius = Args[2].As.F64;
			const int32 OutHandlesOff = Args[5].As.I32;
			const int32 MaxCount = FMath::Clamp(Args[6].As.I32, 0, 256);
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, CenterOff, 24, Trap)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, OutHandlesOff, MaxCount * 8, Trap))
			{
				return false;
			}
			const double* C = reinterpret_cast<const double*>(Mem.GetData() + CenterOff);
			FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(AvidScriptOverlapSphere), false);
			if (Args[4].As.I64 != 0)
			{
				FString IgnoreTrap;
				if (AActor* IgnoreActor = Cast<AActor>(ResolveHandleChecked(Args[4].As.I64, IgnoreTrap)))
				{
					QueryParams.AddIgnoredActor(IgnoreActor);
				}
			}
			TArray<FOverlapResult> Overlaps;
			const ECollisionChannel Channel = static_cast<ECollisionChannel>(FMath::Clamp(Args[3].As.I32, 0, 31));
			World->OverlapMultiByChannel(Overlaps, FVector(C[0], C[1], C[2]), FQuat::Identity, Channel, FCollisionShape::MakeSphere(static_cast<float>(Radius)), QueryParams);

			TSet<AActor*> Seen;
			int64* DstHandles = reinterpret_cast<int64*>(Mem.GetData() + OutHandlesOff);
			int32 Written = 0;
			for (const FOverlapResult& Ov : Overlaps)
			{
				if (Written >= MaxCount) break;
				AActor* HitActor = Ov.GetActor();
				if (HitActor == nullptr || Seen.Contains(HitActor)) continue;
				Seen.Add(HitActor);
				FAvidScriptObjectHandleResult HRes;
				DstHandles[Written++] = static_cast<int64>(ObjectRegistry.RegisterObject(HitActor, HRes, false).ToUInt64());
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(Written);
			return true;
		});

	AddImport(TEXT("event_bind_multicast"), { K::I64, K::I32, K::I32, K::I32 }, { K::I32 },
		[this, OwningModuleId](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UObject* Target = ResolveHandleChecked(Args[0].As.I64, Trap);
			if (Target == nullptr) return false;
			TArrayView<uint8> Mem;
			FString PropName;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[1].As.I32, Args[2].As.I32, PropName, Trap)) return false;
			FString BindErr;
			const bool bOk = DelegateBridge.BindMulticastDelegate(
				OwningModuleId,
				Target,
				static_cast<uint64>(Args[0].As.I64),
				PropName,
				Args[3].As.I32,
				BindErr);
			if (!bOk)
			{
				UE_LOG(LogAvidScript2Runtime, Warning, TEXT("event_bind_multicast failed: %s"), *BindErr);
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(bOk ? 1 : 0);
			return true;
		});

	AddImport(TEXT("event_unbind"), { K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString&) -> bool
		{
			Res[0] = FAvidScriptWasmValue::MakeI32(DelegateBridge.UnbindEvent(Args[0].As.I32) ? 1 : 0);
			return true;
		});

	// --- Networking Authority, Visual StaticMesh Attachment, Debug Drawing, and World Queries ---
	AddImport(TEXT("world_net_mode"), { K::I64 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("world_net_mode: handle does not resolve to a UWorld."); return false; }
			Res[0] = FAvidScriptWasmValue::MakeI32(static_cast<int32>(World->GetNetMode()));
			return true;
		});

	AddImport(TEXT("world_get_time_seconds"), { K::I64 }, { K::F64 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("world_get_time_seconds: handle does not resolve to a UWorld."); return false; }
			Res[0] = FAvidScriptWasmValue::MakeF64(static_cast<double>(World->GetTimeSeconds()));
			return true;
		});

	AddImport(TEXT("actor_has_authority"), { K::I64 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("actor_has_authority: handle does not resolve to an AActor."); return false; }
			Res[0] = FAvidScriptWasmValue::MakeI32(Actor->HasAuthority() ? 1 : 0);
			return true;
		});

	AddImport(TEXT("actor_set_replicates"), { K::I64, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("actor_set_replicates: handle does not resolve to an AActor."); return false; }
			Actor->SetReplicates(Args[1].As.I32 != 0);
			Actor->SetReplicateMovement(Args[2].As.I32 != 0);
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("actor_attach_static_mesh"), { K::I64, K::I32, K::I32, K::I32, K::I32, K::I32 }, { K::I64 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("actor_attach_static_mesh: handle does not resolve to an AActor."); return false; }
			TArrayView<uint8> Mem;
			FString MeshPath, MatPath;
			const int32 ParamsOff = Args[5].As.I32;
			if (!Ctx.GetLinearMemory(Mem)
				|| !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[1].As.I32, Args[2].As.I32, MeshPath, Trap)
				|| !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[3].As.I32, Args[4].As.I32, MatPath, Trap)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, ParamsOff, 56, Trap))
			{
				return false;
			}
			const double* Vecs = reinterpret_cast<const double*>(Mem.GetData() + ParamsOff);
			const FVector Scale(Vecs[0], Vecs[1], Vecs[2]);
			const FVector RelOffset(Vecs[3], Vecs[4], Vecs[5]);
			const int32 Flags = *reinterpret_cast<const int32*>(Mem.GetData() + ParamsOff + 48);
			const bool bEnableCollision = (Flags & 1) != 0;
			const bool bSetAsRoot = (Flags & 2) != 0;

			UStaticMesh* Mesh = MeshPath.IsEmpty() ? nullptr : LoadObject<UStaticMesh>(nullptr, *MeshPath);
			if (Mesh == nullptr)
			{
				Mesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
			}
			UStaticMeshComponent* MeshComp = NewObject<UStaticMeshComponent>(Actor);
			if (MeshComp == nullptr) { Res[0] = FAvidScriptWasmValue::MakeI64(0); return true; }
			MeshComp->SetMobility(EComponentMobility::Movable);
			if (Mesh != nullptr) MeshComp->SetStaticMesh(Mesh);
			if (!MatPath.IsEmpty())
			{
				if (UMaterialInterface* Mat = LoadObject<UMaterialInterface>(nullptr, *MatPath))
				{
					MeshComp->SetMaterial(0, Mat);
				}
			}
			MeshComp->SetRelativeScale3D(Scale);
			MeshComp->SetRelativeLocation(RelOffset);
			MeshComp->SetCanEverAffectNavigation(false);
			if (bEnableCollision)
			{
				MeshComp->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
				MeshComp->SetCollisionObjectType(ECC_WorldDynamic);
				MeshComp->SetCollisionResponseToAllChannels(ECR_Block);
			}
			else
			{
				MeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			}

			if (bSetAsRoot || Actor->GetRootComponent() == nullptr)
			{
				const FTransform SavedXf = Actor->GetActorTransform();
				Actor->SetRootComponent(MeshComp);
				MeshComp->SetWorldLocationAndRotation(SavedXf.GetLocation(), SavedXf.GetRotation());
				MeshComp->SetRelativeScale3D(Scale);
			}
			else
			{
				MeshComp->SetupAttachment(Actor->GetRootComponent());
			}
			MeshComp->RegisterComponent();

			FAvidScriptObjectHandleResult HRes;
			Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(ObjectRegistry.RegisterObject(MeshComp, HRes, false).ToUInt64()));
			return true;
		});

	AddImport(TEXT("actor_set_mesh_color"), { K::I64, K::F32, K::F32, K::F32, K::F32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			AActor* Actor = Cast<AActor>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (Actor == nullptr) { if (Trap.IsEmpty()) Trap = TEXT("actor_set_mesh_color: handle does not resolve to an AActor."); return false; }
			UMeshComponent* MeshComp = Actor->FindComponentByClass<UMeshComponent>();
			if (MeshComp == nullptr) { Res[0] = FAvidScriptWasmValue::MakeI32(0); return true; }
			UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(MeshComp->GetMaterial(0));
			if (Mid == nullptr)
			{
				UMaterialInterface* BaseMat = MeshComp->GetMaterial(0);
				if (BaseMat == nullptr)
				{
					BaseMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/LevelPrototyping/Materials/M_FlatCol.M_FlatCol"));
				}
				if (BaseMat != nullptr)
				{
					Mid = MeshComp->CreateAndSetMaterialInstanceDynamicFromMaterial(0, BaseMat);
				}
			}
			if (Mid == nullptr) { Res[0] = FAvidScriptWasmValue::MakeI32(0); return true; }
			const FLinearColor Col(Args[1].As.F32, Args[2].As.F32, Args[3].As.F32, 1.0f);
			const float Emissive = Args[4].As.F32;
			Mid->SetVectorParameterValue(TEXT("BaseColor"), Col);
			Mid->SetVectorParameterValue(TEXT("Color"), Col);
			Mid->SetVectorParameterValue(TEXT("Tint"), Col);
			Mid->SetVectorParameterValue(TEXT("Param"), Col);
			Mid->SetVectorParameterValue(TEXT("EmissiveColor"), Col * FMath::Max(1.0f, Emissive));
			Mid->SetScalarParameterValue(TEXT("Emissive"), Emissive);
			Mid->SetScalarParameterValue(TEXT("EmissiveStrength"), Emissive);
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("world_draw_debug_line"), { K::I64, K::I32, K::F32, K::F32 }, {},
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) return false;
			TArrayView<uint8> Mem;
			const int32 Off = Args[1].As.I32;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Off, 64, Trap)) return false;
			const double* Pts = reinterpret_cast<const double*>(Mem.GetData() + Off);
			const float* Col = reinterpret_cast<const float*>(Mem.GetData() + Off + 48);
			const FLinearColor Lc(Col[0], Col[1], Col[2], Col[3]);
			DrawDebugLine(World, FVector(Pts[0], Pts[1], Pts[2]), FVector(Pts[3], Pts[4], Pts[5]),
				Lc.ToFColor(true), false, Args[2].As.F32, 0, Args[3].As.F32);
			return true;
		});

	AddImport(TEXT("world_draw_debug_sphere"), { K::I64, K::I32, K::F32, K::F32, K::F32 }, {},
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) return false;
			TArrayView<uint8> Mem;
			const int32 Off = Args[1].As.I32;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Off, 40, Trap)) return false;
			const double* C = reinterpret_cast<const double*>(Mem.GetData() + Off);
			const float* Col = reinterpret_cast<const float*>(Mem.GetData() + Off + 24);
			const FLinearColor Lc(Col[0], Col[1], Col[2], Col[3]);
			DrawDebugSphere(World, FVector(C[0], C[1], C[2]), Args[2].As.F32, 16,
				Lc.ToFColor(true), false, Args[3].As.F32, 0, Args[4].As.F32);
			return true;
		});

	AddImport(TEXT("world_draw_debug_cylinder"), { K::I64, K::I32, K::F32, K::F32, K::F32 }, {},
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) return false;
			TArrayView<uint8> Mem;
			const int32 Off = Args[1].As.I32;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Off, 64, Trap)) return false;
			const double* Pts = reinterpret_cast<const double*>(Mem.GetData() + Off);
			const float* Col = reinterpret_cast<const float*>(Mem.GetData() + Off + 48);
			const FLinearColor Lc(Col[0], Col[1], Col[2], Col[3]);
			DrawDebugCylinder(World, FVector(Pts[0], Pts[1], Pts[2]), FVector(Pts[3], Pts[4], Pts[5]),
				Args[2].As.F32, 16, Lc.ToFColor(true), false, Args[3].As.F32, 0, Args[4].As.F32);
			return true;
		});

	AddImport(TEXT("world_find_actor_by_class"), { K::I64, K::I32, K::I32 }, { K::I64 },
		[this, ResolveUeClass](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UWorld* World = Cast<UWorld>(ResolveHandleChecked(Args[0].As.I64, Trap));
			if (World == nullptr) return false;
			TArrayView<uint8> Mem;
			FString ClassName;
			if (!Ctx.GetLinearMemory(Mem) || !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[1].As.I32, Args[2].As.I32, ClassName, Trap)) return false;
			UClass* TargetClass = ResolveUeClass(ClassName);
			if (TargetClass == nullptr || !TargetClass->IsChildOf(AActor::StaticClass()))
			{
				Res[0] = FAvidScriptWasmValue::MakeI64(0);
				return true;
			}
			for (TActorIterator<AActor> It(World, TargetClass); It; ++It)
			{
				AActor* Found = *It;
				if (IsValid(Found) && !Found->IsActorBeingDestroyed())
				{
					FAvidScriptObjectHandleResult HRes;
					Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(ObjectRegistry.RegisterObject(Found, HRes, false).ToUInt64()));
					return true;
				}
			}
			Res[0] = FAvidScriptWasmValue::MakeI64(0);
			return true;
		});

	// --- Data-Oriented Batch Actor Transform Channel (1 FFI crossing for up to 4,096 Actors, full {Slot,Generation} safety per handle) ---
	AddImport(TEXT("batch_read_locations"), { K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			if (!IsInGameThread())
			{
				Trap = TEXT("UE batch_read_locations rejected off Game Thread.");
				return false;
			}
			const int32 HandlesOff = Args[0].As.I32;
			const int32 OutVecsOff = Args[1].As.I32;
			const int32 Count = Args[2].As.I32;
			if (Count < 0 || Count > 4096)
			{
				Trap = FString::Printf(TEXT("batch_read_locations count %d out of range [0..4096]."), Count);
				return false;
			}
			if (Count == 0)
			{
				Res[0] = FAvidScriptWasmValue::MakeI32(0);
				return true;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, HandlesOff, Count * 8, Trap)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, OutVecsOff, Count * 24, Trap))
			{
				return false;
			}
			const int64* Handles = reinterpret_cast<const int64*>(Mem.GetData() + HandlesOff);
			double* OutVecs = reinterpret_cast<double*>(Mem.GetData() + OutVecsOff);
			for (int32 i = 0; i < Count; ++i)
			{
				UObject* Obj = ObjectRegistry.ResolveObjectFast(static_cast<uint64>(Handles[i]));
				AActor* Actor = Cast<AActor>(Obj);
				if (UNLIKELY(Actor == nullptr))
				{
					Trap = FString::Printf(TEXT("batch_read_locations[%d]: handle does not resolve to a live AActor."), i);
					return false;
				}
				const FVector Loc = Actor->GetActorLocation();
				OutVecs[i * 3 + 0] = Loc.X;
				OutVecs[i * 3 + 1] = Loc.Y;
				OutVecs[i * 3 + 2] = Loc.Z;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(Count);
			return true;
		});

	AddImport(TEXT("batch_write_locations"), { K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			if (!IsInGameThread())
			{
				Trap = TEXT("UE batch_write_locations rejected off Game Thread.");
				return false;
			}
			const int32 HandlesOff = Args[0].As.I32;
			const int32 InVecsOff = Args[1].As.I32;
			const int32 Count = Args[2].As.I32;
			if (Count < 0 || Count > 4096)
			{
				Trap = FString::Printf(TEXT("batch_write_locations count %d out of range [0..4096]."), Count);
				return false;
			}
			if (Count == 0)
			{
				Res[0] = FAvidScriptWasmValue::MakeI32(0);
				return true;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, HandlesOff, Count * 8, Trap)
				|| !AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, InVecsOff, Count * 24, Trap))
			{
				return false;
			}
			const int64* Handles = reinterpret_cast<const int64*>(Mem.GetData() + HandlesOff);
			const double* InVecs = reinterpret_cast<const double*>(Mem.GetData() + InVecsOff);
			for (int32 i = 0; i < Count; ++i)
			{
				UObject* Obj = ObjectRegistry.ResolveObjectFast(static_cast<uint64>(Handles[i]));
				AActor* Actor = Cast<AActor>(Obj);
				if (UNLIKELY(Actor == nullptr))
				{
					Trap = FString::Printf(TEXT("batch_write_locations[%d]: handle does not resolve to a live AActor."), i);
					return false;
				}
				Actor->SetActorLocation(FVector(InVecs[i * 3 + 0], InVecs[i * 3 + 1], InVecs[i * 3 + 2]), false, nullptr, ETeleportType::TeleportPhysics);
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(Count);
			return true;
		});

	AddImport(TEXT("object_get_name"), { K::I64, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			UObject* Obj = ResolveHandleChecked(Args[0].As.I64, Trap);
			if (Obj == nullptr)
			{
				return false;
			}
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for object_get_name.");
				return false;
			}
			int32 Written = 0;
			if (!AvidScript2RuntimeHostInternal::WriteUtf16ToScratch(Mem, Args[1].As.I32, Args[2].As.I32, Obj->GetName(), Written, Trap))
			{
				return false;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(Written);
			return true;
		});

	AddImport(TEXT("log_info"), { K::I32, K::I32 }, {},
		[](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for log_info.");
				return false;
			}
			FString Msg;
			if (!AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[0].As.I32, Args[1].As.I32, Msg, Trap))
			{
				return false;
			}
			UE_LOG(LogAvidScript2Runtime, Log, TEXT("[Guest] %s"), *Msg);
			return true;
		});

	// --- Generalized O(1) Cached UE Reflection FFI ---
	AddImport(TEXT("reflect_resolve_func"), { K::I32, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_resolve_func.");
				return false;
			}
			FString ClassName, FuncName;
			if (!AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[0].As.I32, Args[1].As.I32, ClassName, Trap)
				|| !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[2].As.I32, Args[3].As.I32, FuncName, Trap))
			{
				return false;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(ReflectionBridge.ResolveFunction(ClassName, FuncName));
			return true;
		});

	AddImport(TEXT("reflect_resolve_prop"), { K::I32, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_resolve_prop.");
				return false;
			}
			FString ClassName, PropName;
			if (!AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[0].As.I32, Args[1].As.I32, ClassName, Trap)
				|| !AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, Args[2].As.I32, Args[3].As.I32, PropName, Trap))
			{
				return false;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(ReflectionBridge.ResolveProperty(ClassName, PropName));
			return true;
		});

	AddImport(TEXT("reflect_invoke"), { K::I64, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_invoke.");
				return false;
			}
			const bool bOk = ReflectionBridge.InvokeFunction(Args[0].As.I64, Args[1].As.I32, Mem, Args[2].As.I32, Args[3].As.I32, Trap);
			if (!bOk) return false;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("reflect_get_prop"), { K::I64, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_get_prop.");
				return false;
			}
			const int32 Written = ReflectionBridge.GetPropertyBytes(Args[0].As.I64, Args[1].As.I32, Mem, Args[2].As.I32, Args[3].As.I32, Trap);
			if (Written < 0) return false;
			Res[0] = FAvidScriptWasmValue::MakeI32(Written);
			return true;
		});

	AddImport(TEXT("reflect_set_prop"), { K::I64, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_set_prop.");
				return false;
			}
			if (!ReflectionBridge.SetPropertyBytes(Args[0].As.I64, Args[1].As.I32, Mem, Args[2].As.I32, Args[3].As.I32, Trap))
			{
				return false;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("reflect_array_len"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			const int32 Len = ReflectionBridge.GetArrayLength(Args[0].As.I64, Args[1].As.I32, Trap);
			if (Len < 0) return false;
			Res[0] = FAvidScriptWasmValue::MakeI32(Len);
			return true;
		});

	AddImport(TEXT("reflect_array_clear"), { K::I64, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			if (!ReflectionBridge.ClearArray(Args[0].As.I64, Args[1].As.I32, Trap)) return false;
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	AddImport(TEXT("reflect_array_get"), { K::I64, K::I32, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_array_get.");
				return false;
			}
			const int32 Written = ReflectionBridge.GetArrayElement(Args[0].As.I64, Args[1].As.I32, Args[2].As.I32, Mem, Args[3].As.I32, Args[4].As.I32, Trap);
			if (Written < 0) return false;
			Res[0] = FAvidScriptWasmValue::MakeI32(Written);
			return true;
		});

	AddImport(TEXT("reflect_array_add"), { K::I64, K::I32, K::I32, K::I32 }, { K::I32 },
		[this](FAvidScriptWasmCallContext& Ctx, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue> Res, FString& Trap) -> bool
		{
			TArrayView<uint8> Mem;
			if (!Ctx.GetLinearMemory(Mem))
			{
				Trap = TEXT("Linear scratch memory unavailable for reflect_array_add.");
				return false;
			}
			if (!ReflectionBridge.AddArrayElement(Args[0].As.I64, Args[1].As.I32, Mem, Args[2].As.I32, Args[3].As.I32, Trap))
			{
				return false;
			}
			Res[0] = FAvidScriptWasmValue::MakeI32(1);
			return true;
		});

	// --- Portable PDB Debug Probes (imported ONLY by enable_debug=true WASM builds; zero overhead in Release) ---
	AddModuleImport(TEXT("debug"), TEXT("enter"), { K::I32 }, {},
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString&) -> bool
		{
			DebugController.OnEnter(Args[0].As.I32);
			return true;
		});

	AddModuleImport(TEXT("debug"), TEXT("step"), { K::I32, K::I32, K::I32 }, {},
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString&) -> bool
		{
			DebugController.OnStep(Args[0].As.I32, Args[1].As.I32, Args[2].As.I32);
			return true;
		});

	AddModuleImport(TEXT("debug"), TEXT("exit"), { K::I32 }, {},
		[this](FAvidScriptWasmCallContext&, TConstArrayView<FAvidScriptWasmValue> Args, TArrayView<FAvidScriptWasmValue>, FString&) -> bool
		{
			DebugController.OnExit(Args[0].As.I32);
			return true;
		});

	// --- Native WASM Component Model (WIT) Polyglot Interop Bridges ---
	auto WitToWasmKind = [](EAvidScriptWitValKind Kind) -> K
	{
		switch (Kind)
		{
		case EAvidScriptWitValKind::Bool:
		case EAvidScriptWitValKind::S32:
		case EAvidScriptWitValKind::U32: return K::I32;
		case EAvidScriptWitValKind::S64:
		case EAvidScriptWitValKind::U64: return K::I64;
		case EAvidScriptWitValKind::F32: return K::F32;
		case EAvidScriptWitValKind::F64: return K::F64;
		default: return K::I32;
		}
	};

	for (const TPair<FString, TSharedPtr<FLoadedWitComponent>>& CompPair : LoadedWitComponents)
	{
		const TSharedPtr<FLoadedWitComponent>& Comp = CompPair.Value;
		if (!Comp.IsValid()) continue;
		const FString ImportModName = TEXT("wit:") + Comp->InterfaceName;
		const TWeakPtr<FLoadedWitComponent> WeakComp = Comp;
		const FString ExportIface = Comp->InterfaceName;

		for (const FAvidScriptWitFuncBinding& Binding : Comp->Bindings)
		{
			TArray<K> ParamWasmKinds;
			ParamWasmKinds.Reserve(Binding.ParamKinds.Num());
			for (const EAvidScriptWitValKind PK : Binding.ParamKinds)
			{
				ParamWasmKinds.Add(WitToWasmKind(PK));
			}
			TArray<K> ResultWasmKinds;
			if (Binding.bHasReturn)
			{
				ResultWasmKinds.Add(WitToWasmKind(Binding.ReturnKind));
			}

			FAvidScriptWitFuncBinding CapturedBinding = Binding;
			AddModuleImport(*ImportModName, *Binding.FunctionName, MoveTemp(ParamWasmKinds), MoveTemp(ResultWasmKinds),
				[this, WeakComp, ExportIface, CapturedBinding](
					FAvidScriptWasmCallContext&,
					TConstArrayView<FAvidScriptWasmValue> Args,
					TArrayView<FAvidScriptWasmValue> Res,
					FString& Trap) -> bool
				{
					TSharedPtr<FLoadedWitComponent> LiveComp = WeakComp.Pin();
					if (!LiveComp.IsValid() || !LiveComp->ActiveInstance.IsValid())
					{
						Trap = FString::Printf(TEXT("WIT component for '%s/%s' is unloaded."), *ExportIface, *CapturedBinding.FunctionName);
						return false;
					}
					TArray<FAvidScriptWitValue, TInlineAllocator<8>> WitArgs;
					WitArgs.Reserve(Args.Num());
					for (int32 i = 0; i < Args.Num() && i < CapturedBinding.ParamKinds.Num(); ++i)
					{
						switch (CapturedBinding.ParamKinds[i])
						{
						case EAvidScriptWitValKind::Bool: WitArgs.Add(FAvidScriptWitValue::MakeBool(Args[i].As.I32 != 0)); break;
						case EAvidScriptWitValKind::S32:  WitArgs.Add(FAvidScriptWitValue::MakeS32(Args[i].As.I32)); break;
						case EAvidScriptWitValKind::U32:  WitArgs.Add(FAvidScriptWitValue::MakeU32(static_cast<uint32>(Args[i].As.I32))); break;
						case EAvidScriptWitValKind::S64:  WitArgs.Add(FAvidScriptWitValue::MakeS64(Args[i].As.I64)); break;
						case EAvidScriptWitValKind::U64:  WitArgs.Add(FAvidScriptWitValue::MakeU64(static_cast<uint64>(Args[i].As.I64))); break;
						case EAvidScriptWitValKind::F32:  WitArgs.Add(FAvidScriptWitValue::MakeF32(Args[i].As.F32)); break;
						case EAvidScriptWitValKind::F64:  WitArgs.Add(FAvidScriptWitValue::MakeF64(Args[i].As.F64)); break;
						default: break;
						}
					}

					LiveComp->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
					TArray<FAvidScriptWitValue> WitResults;
					if (!LiveComp->ActiveInstance->CallFunction(ExportIface, CapturedBinding.FunctionName, WitArgs, WitResults, Trap))
					{
						return false;
					}
					if (CapturedBinding.bHasReturn && WitResults.Num() == 1 && Res.Num() == 1)
					{
						switch (CapturedBinding.ReturnKind)
						{
						case EAvidScriptWitValKind::Bool: Res[0] = FAvidScriptWasmValue::MakeI32(WitResults[0].BoolVal ? 1 : 0); break;
						case EAvidScriptWitValKind::S32:  Res[0] = FAvidScriptWasmValue::MakeI32(WitResults[0].S32Val); break;
						case EAvidScriptWitValKind::U32:  Res[0] = FAvidScriptWasmValue::MakeI32(static_cast<int32>(WitResults[0].U32Val)); break;
						case EAvidScriptWitValKind::S64:  Res[0] = FAvidScriptWasmValue::MakeI64(WitResults[0].S64Val); break;
						case EAvidScriptWitValKind::U64:  Res[0] = FAvidScriptWasmValue::MakeI64(static_cast<int64>(WitResults[0].U64Val)); break;
						case EAvidScriptWitValKind::F32:  Res[0] = FAvidScriptWasmValue::MakeF32(WitResults[0].F32Val); break;
						case EAvidScriptWitValKind::F64:  Res[0] = FAvidScriptWasmValue::MakeF64(WitResults[0].F64Val); break;
						default: break;
						}
					}
					return true;
				});
		}
	}
}

void FAvidScriptRuntimeHost::BindDynamicClassFunctions(
	UAvidScriptDynamicClass* DynClass,
	const FAvidScriptDynamicClassSpec& Spec,
	const TSharedRef<FLoadedModule>& LoadedMod)
{
	const TWeakPtr<FLoadedModule> WeakMod = LoadedMod;

	for (const FAvidScriptDynamicFunctionSpec& FuncSpec : Spec.Functions)
	{
		const FName FuncName = FuncSpec.Name;
		const FString ExportName = FuncSpec.ExportName;
		const FString ReturnType = AvidScript2RuntimeHostInternal::NormalizeScalarToken(FuncSpec.ReturnType);
		const bool bIsStatic = FuncSpec.bIsStatic;
		const bool bIsRpc = FuncSpec.bServerRpc || FuncSpec.bClientRpc || FuncSpec.bMulticastRpc;

		TArray<FString> ParamTypes;
		ParamTypes.Reserve(FuncSpec.Parameters.Num());
		for (const FAvidScriptDynamicParameterSpec& P : FuncSpec.Parameters)
		{
			ParamTypes.Add(AvidScript2RuntimeHostInternal::NormalizeScalarToken(P.TypeName));
		}

		DynClass->RegisterFunctionHandler(
			FuncSpec.Name,
			[this, WeakMod, FuncName, ExportName, ReturnType, bIsStatic, bIsRpc, ParamTypes](UObject* Context, FFrame& Stack, RESULT_DECL)
			{
				const bool bWasBytecodeCall = (Stack.Code != nullptr);
				// Step 1: Read all incoming UE parameters from FFrame& Stack before P_FINISH
				TArray<FAvidScriptWasmValue, TInlineAllocator<8>> WasmArgs;
				TArray<FString, TInlineAllocator<4>> PendingStringParams;
				TArray<FVector, TInlineAllocator<4>> PendingVectorParams;
				TArray<FRotator, TInlineAllocator<4>> PendingRotatorParams;
				TArray<TPair<int32, int32>, TInlineAllocator<4>> ScratchBindings; // (argIndex, kind: 1=str, 2=vec, 3=rot)

				if (!bIsStatic)
				{
					FAvidScriptObjectHandleResult HandleRes;
					const FAvidScriptObjectHandle Handle = ObjectRegistry.RegisterObject(Context, HandleRes, false);
					WasmArgs.Add(FAvidScriptWasmValue::MakeI64(static_cast<int64>(Handle.ToUInt64())));
				}

				for (int32 pi = 0; pi < ParamTypes.Num(); ++pi)
				{
					const FString& PT = ParamTypes[pi];
					if (PT == TEXT("int"))
					{
						int32 Val = 0;
						Stack.StepCompiledIn<FIntProperty>(&Val);
						WasmArgs.Add(FAvidScriptWasmValue::MakeI32(Val));
					}
					else if (PT == TEXT("long"))
					{
						int64 Val = 0;
						Stack.StepCompiledIn<FInt64Property>(&Val);
						WasmArgs.Add(FAvidScriptWasmValue::MakeI64(Val));
					}
					else if (PT == TEXT("float"))
					{
						float Val = 0.0f;
						Stack.StepCompiledIn<FFloatProperty>(&Val);
						WasmArgs.Add(FAvidScriptWasmValue::MakeF32(Val));
					}
					else if (PT == TEXT("double"))
					{
						double Val = 0.0;
						Stack.StepCompiledIn<FDoubleProperty>(&Val);
						WasmArgs.Add(FAvidScriptWasmValue::MakeF64(Val));
					}
					else if (PT == TEXT("bool"))
					{
						bool Val = false;
						Stack.StepCompiledIn<FBoolProperty>(&Val);
						WasmArgs.Add(FAvidScriptWasmValue::MakeI32(Val ? 1 : 0));
					}
					else if (PT == TEXT("string"))
					{
						FString Val;
						Stack.StepCompiledIn<FStrProperty>(&Val);
						const int32 SlotOffset = AvidScript2RuntimeHostInternal::ScratchInboundParamsOffset + pi * AvidScript2RuntimeHostInternal::ScratchInboundParamStride;
						PendingStringParams.Add(MoveTemp(Val));
						ScratchBindings.Add(TPair<int32, int32>(SlotOffset, 1));
						WasmArgs.Add(FAvidScriptWasmValue::MakeI32(SlotOffset));
					}
					else if (PT == TEXT("FVector"))
					{
						FVector Val = FVector::ZeroVector;
						Stack.StepCompiledIn<FStructProperty>(&Val);
						const int32 SlotOffset = AvidScript2RuntimeHostInternal::ScratchInboundParamsOffset + pi * AvidScript2RuntimeHostInternal::ScratchInboundParamStride;
						PendingVectorParams.Add(Val);
						ScratchBindings.Add(TPair<int32, int32>(SlotOffset, 2));
						WasmArgs.Add(FAvidScriptWasmValue::MakeI32(SlotOffset));
					}
					else if (PT == TEXT("FRotator"))
					{
						FRotator Val = FRotator::ZeroRotator;
						Stack.StepCompiledIn<FStructProperty>(&Val);
						const int32 SlotOffset = AvidScript2RuntimeHostInternal::ScratchInboundParamsOffset + pi * AvidScript2RuntimeHostInternal::ScratchInboundParamStride;
						PendingRotatorParams.Add(Val);
						ScratchBindings.Add(TPair<int32, int32>(SlotOffset, 3));
						WasmArgs.Add(FAvidScriptWasmValue::MakeI32(SlotOffset));
					}
					else
					{
						UObject* ObjParam = nullptr;
						Stack.StepCompiledIn<FObjectProperty>(&ObjParam);
						FAvidScriptObjectHandleResult ParamHandleRes;
						const FAvidScriptObjectHandle ParamHandle = ObjParam != nullptr
							? ObjectRegistry.RegisterObject(ObjParam, ParamHandleRes, false)
							: FAvidScriptObjectHandle();
						WasmArgs.Add(FAvidScriptWasmValue::MakeI64(static_cast<int64>(ParamHandle.ToUInt64())));
					}
				}

				P_FINISH;

				// Enforce fail-closed RPC authority on bytecode calls (direct ProcessEvent calls were already checked in execAvidScriptDynamicFunction).
				if (bIsRpc && bWasBytecodeCall && Context != nullptr)
				{
					if (const UFunction* RpcFunc = Context->GetClass()->FindFunctionByName(FuncName))
					{
						FString RejectReason;
						if (!FAvidScriptReplication::ValidateRpcAuthority(Context, RpcFunc, RejectReason))
						{
							LastRuntimeError = RejectReason;
							UE_LOG(LogAvidScript2Runtime, Warning, TEXT("%s"), *LastRuntimeError);
							return;
						}
					}
				}

				// Step 2: Resolve live WasmGC module instance
				TSharedPtr<FLoadedModule> Mod = WeakMod.Pin();
				if (!Mod.IsValid() || !Mod->ActiveInstance.IsValid())
				{
					LastRuntimeError = FString::Printf(TEXT("AvidScript module for '%s' is not loaded."), *ExportName);
					UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
					return;
				}

				// Step 3: Populate scratch memory for any string / FVector / FRotator parameters
				if (ScratchBindings.Num() > 0)
				{
					TArrayView<uint8> Mem;
					if (!Mod->ActiveInstance->GetLinearMemory(Mem))
					{
						LastRuntimeError = FString::Printf(TEXT("Export '%s' requires linear scratch memory."), *ExportName);
						UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
						return;
					}
					int32 StrIdx = 0, VecIdx = 0, RotIdx = 0;
					FString ScratchErr;
					for (const TPair<int32, int32>& Binding : ScratchBindings)
					{
						const int32 Off = Binding.Key;
						if (Binding.Value == 1)
						{
							const FString& S = PendingStringParams[StrIdx++];
							int32 Written = 0;
							if (!AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Off, 4, ScratchErr)
								|| !AvidScript2RuntimeHostInternal::WriteUtf16ToScratch(Mem, Off + 4, (AvidScript2RuntimeHostInternal::ScratchInboundParamStride - 4) / 2, S, Written, ScratchErr))
							{
								LastRuntimeError = ScratchErr;
								UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
								return;
							}
							*reinterpret_cast<int32*>(Mem.GetData() + Off) = Written;
						}
						else if (Binding.Value == 2)
						{
							const FVector& V = PendingVectorParams[VecIdx++];
							if (!AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Off, 24, ScratchErr))
							{
								LastRuntimeError = ScratchErr;
								return;
							}
							double* Dst = reinterpret_cast<double*>(Mem.GetData() + Off);
							Dst[0] = V.X; Dst[1] = V.Y; Dst[2] = V.Z;
						}
						else if (Binding.Value == 3)
						{
							const FRotator& R = PendingRotatorParams[RotIdx++];
							if (!AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, Off, 24, ScratchErr))
							{
								LastRuntimeError = ScratchErr;
								return;
							}
							double* Dst = reinterpret_cast<double*>(Mem.GetData() + Off);
							Dst[0] = R.Pitch; Dst[1] = R.Yaw; Dst[2] = R.Roll;
						}
					}
				}

				// Step 4: Execute inside Wasmtime v45 sandbox via fast cached unchecked call path (never crashes UE Editor on guest trap!)
				Mod->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
				const bool bExpectReturn = (RESULT_PARAM != nullptr && ReturnType != TEXT("void") && !ReturnType.IsEmpty());
				FAvidScriptWasmValue FastResult;
				FString CallError;
				if (!Mod->ActiveInstance->CallExportFast(ExportName, WasmArgs, bExpectReturn ? &FastResult : nullptr, CallError))
				{
					const FString StackTrace = DebugController.FormatCallStack();
					DebugController.ResetCallStack();
					LastRuntimeError = StackTrace.IsEmpty()
						? FString::Printf(TEXT("Guest trap in '%s': %s"), *ExportName, *CallError)
						: FString::Printf(TEXT("Guest trap in '%s': %s\nC# CallStack:\n%s"), *ExportName, *CallError, *StackTrace);
					UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
					return;
				}

				// Step 5: Write return value back into UE RESULT_PARAM
				if (!bExpectReturn)
				{
					return;
				}

				if (ReturnType == TEXT("int") && FastResult.Kind == EAvidScriptWasmValKind::I32)
				{
					*static_cast<int32*>(RESULT_PARAM) = FastResult.As.I32;
				}
				else if (ReturnType == TEXT("long") && FastResult.Kind == EAvidScriptWasmValKind::I64)
				{
					*static_cast<int64*>(RESULT_PARAM) = FastResult.As.I64;
				}
				else if (ReturnType == TEXT("float") && FastResult.Kind == EAvidScriptWasmValKind::F32)
				{
					*static_cast<float*>(RESULT_PARAM) = FastResult.As.F32;
				}
				else if (ReturnType == TEXT("double") && FastResult.Kind == EAvidScriptWasmValKind::F64)
				{
					*static_cast<double*>(RESULT_PARAM) = FastResult.As.F64;
				}
				else if (ReturnType == TEXT("bool") && FastResult.Kind == EAvidScriptWasmValKind::I32)
				{
					*static_cast<bool*>(RESULT_PARAM) = (FastResult.As.I32 != 0);
				}
				else if (ReturnType == TEXT("string") && FastResult.Kind == EAvidScriptWasmValKind::I32)
				{
					TArrayView<uint8> Mem;
					FString OutStr, ReadErr;
					if (Mod->ActiveInstance->GetLinearMemory(Mem)
						&& AvidScript2RuntimeHostInternal::ReadUtf16FromScratch(Mem, AvidScript2RuntimeHostInternal::ScratchOutboundReturnOffset, FastResult.As.I32, OutStr, ReadErr))
					{
						*static_cast<FString*>(RESULT_PARAM) = MoveTemp(OutStr);
					}
				}
				else if (ReturnType == TEXT("FVector"))
				{
					TArrayView<uint8> Mem;
					FString ReadErr;
					if (Mod->ActiveInstance->GetLinearMemory(Mem)
						&& AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, AvidScript2RuntimeHostInternal::ScratchOutboundReturnOffset, 24, ReadErr))
					{
						const double* Src = reinterpret_cast<const double*>(Mem.GetData() + AvidScript2RuntimeHostInternal::ScratchOutboundReturnOffset);
						*static_cast<FVector*>(RESULT_PARAM) = FVector(Src[0], Src[1], Src[2]);
					}
				}
				else if (ReturnType == TEXT("FRotator"))
				{
					TArrayView<uint8> Mem;
					FString ReadErr;
					if (Mod->ActiveInstance->GetLinearMemory(Mem)
						&& AvidScript2RuntimeHostInternal::ValidateScratchRange(Mem, AvidScript2RuntimeHostInternal::ScratchOutboundReturnOffset, 24, ReadErr))
					{
						const double* Src = reinterpret_cast<const double*>(Mem.GetData() + AvidScript2RuntimeHostInternal::ScratchOutboundReturnOffset);
						*static_cast<FRotator*>(RESULT_PARAM) = FRotator(Src[0], Src[1], Src[2]);
					}
				}
			});
	}
}

bool FAvidScriptRuntimeHost::LoadOrReloadModule(
	const FString& ModuleId,
	TConstArrayView<uint8> WasmBytes,
	FAvidScriptModuleReloadResult& OutResult,
	FString& OutError,
	const bool bUseSpeedTier)
{
	OutResult = FAvidScriptModuleReloadResult();
	OutResult.ModuleId = ModuleId;
	OutError.Reset();

	const double StartTime = FPlatformTime::Seconds();
	if (!Initialize(OutError))
	{
		return false;
	}

	TSharedPtr<FAvidScriptWasmEngine> TargetEngine = WasmEngine;
	if (bUseSpeedTier)
	{
		if (!SpeedWasmEngine.IsValid())
		{
			FAvidScriptWasmEngineConfig SpeedCfg;
			SpeedCfg.bEnableGc = true;
			SpeedCfg.bEnableExceptions = true;
			SpeedCfg.bEnableTailCall = true;
			SpeedCfg.bEnableEpochInterruption = true;
			SpeedCfg.bOptimizeForSpeed = true;
			SpeedCfg.bEnableCompilerInlining = true;
			SpeedWasmEngine = FAvidScriptWasmEngine::Create(SpeedCfg, OutError);
			if (!SpeedWasmEngine.IsValid())
			{
				return false;
			}
		}
		TargetEngine = SpeedWasmEngine;
	}

	// Phase 1 (Transactional Candidate Preparation — live state untouched on failure!)
	TSharedPtr<FAvidScriptWasmModule> CandidateModule = TargetEngine->CompileModule(WasmBytes, OutError);
	if (!CandidateModule.IsValid())
	{
		return false;
	}

	TArray<FAvidScriptDynamicClassSpec> ClassSpecs;
	FString MetadataJson;
	if (FAvidScriptWasmEngine::ExtractCustomSectionUtf8(WasmBytes, TEXT("avidscript2.dynamic_types"), MetadataJson))
	{
		if (!FAvidScriptDynamicTypeRegistry::ParseMetadataJson(MetadataJson, ClassSpecs, OutError))
		{
			return false;
		}
	}

	FString DebugMapJson;
	const bool bHasDebugMap = FAvidScriptWasmEngine::ExtractCustomSectionUtf8(WasmBytes, TEXT("avidscript2.debug_map"), DebugMapJson);

	TArray<FAvidScriptWasmHostImport> HostImports;
	BuildHostImports(HostImports, ModuleId);
	TArray<FAvidScriptWasmRawHostImport> RawHostImports;
	BuildRawFastHostImports(RawHostImports);
	TUniquePtr<FAvidScriptWasmInstance> CandidateInstance = FAvidScriptWasmInstance::Instantiate(
		CandidateModule.ToSharedRef(),
		HostImports,
		DefaultEpochDeadline,
		OutError,
		RawHostImports);
	if (!CandidateInstance.IsValid())
	{
		return false;
	}

	// Verify all declared dynamic UFunction exports exist in candidate WASM before committing!
	for (const FAvidScriptDynamicClassSpec& Spec : ClassSpecs)
	{
		for (const FAvidScriptDynamicFunctionSpec& Func : Spec.Functions)
		{
			if (!CandidateInstance->HasExport(Func.ExportName))
			{
				OutError = FString::Printf(
					TEXT("Candidate WASM module '%s' is missing required UFunction export '%s'."),
					*ModuleId,
					*Func.ExportName);
				return false;
			}
		}
	}

	// Phase 2 (Atomic Commit): Swap active WasmGC instance and register/reinstance dynamic UClasses
	TSharedPtr<FLoadedModule> Slot;
	if (TSharedPtr<FLoadedModule>* Existing = LoadedModules.Find(ModuleId))
	{
		Slot = *Existing;
	}
	else
	{
		Slot = MakeShared<FLoadedModule>();
		Slot->ModuleId = ModuleId;
		LoadedModules.Add(ModuleId, Slot);
	}

	Slot->WasmSha256 = FAvidScriptHash::Sha256Hex(WasmBytes);
	Slot->CompiledModule = CandidateModule;
	Slot->ActiveInstance = MoveTemp(CandidateInstance);
	Slot->RegisteredClassNames.Reset();
	DelegateBridge.UnbindModuleEvents(ModuleId);

	DebugController.ResetCallStack();
	if (bHasDebugMap)
	{
		FString DebugMapErr;
		if (!DebugController.LoadDebugMapJson(DebugMapJson, DebugMapErr))
		{
			UE_LOG(LogAvidScript2Runtime, Warning, TEXT("Failed to parse avidscript2.debug_map: %s"), *DebugMapErr);
		}
	}
	else
	{
		DebugController.ClearDebugMap();
	}

	FAvidScriptDynamicTypeRegistry& TypeRegistry = FAvidScriptDynamicTypeRegistry::Get();
	for (const FAvidScriptDynamicClassSpec& Spec : ClassSpecs)
	{
		bool bStructuralChange = false;
		UAvidScriptDynamicClass* DynClass = TypeRegistry.RegisterOrUpdateClass(Spec, bStructuralChange, OutError);
		if (DynClass == nullptr)
		{
			return false;
		}
		DynClass->OwningModuleId = ModuleId;
		BindDynamicClassFunctions(DynClass, Spec, Slot.ToSharedRef());
		Slot->RegisteredClassNames.Add(Spec.ClassName);
		OutResult.RegisteredClasses.Add(Spec.ClassName);
		if (bStructuralChange)
		{
			OutResult.bAnyStructuralChange = true;
			OutResult.StructurallyReloadedClasses.Add(Spec.ClassName);
		}
	}

	OutResult.bSucceeded = true;
	OutResult.WasmSha256 = Slot->WasmSha256;
	OutResult.LoadAndInstantiateMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	return true;
}

bool FAvidScriptRuntimeHost::LoadPrecompiledModule(
	const FString& ModuleId,
	TConstArrayView<uint8> PrecompiledCwasmBytes,
	const FString& DynamicTypesMetadataJson,
	const EAvidScriptAotTarget HostTarget,
	FAvidScriptModuleReloadResult& OutResult,
	FString& OutError)
{
	OutResult = FAvidScriptModuleReloadResult();
	OutResult.ModuleId = ModuleId;
	OutError.Reset();

	const double StartTime = FPlatformTime::Seconds();

	TSharedPtr<FAvidScriptWasmEngine> AotEngine = AotDeserializeEngines.FindRef(HostTarget);
	if (!AotEngine.IsValid())
	{
		AotEngine = FAvidScriptAotPrecompiler::CreateDeserializeEngine(HostTarget, OutError);
		if (!AotEngine.IsValid())
		{
			return false;
		}
		AotDeserializeEngines.Add(HostTarget, AotEngine);
	}

	TSharedPtr<FAvidScriptWasmModule> CandidateModule = AotEngine->DeserializeModule(PrecompiledCwasmBytes, OutError);
	if (!CandidateModule.IsValid())
	{
		return false;
	}

	TArray<FAvidScriptDynamicClassSpec> ClassSpecs;
	if (!DynamicTypesMetadataJson.IsEmpty())
	{
		if (!FAvidScriptDynamicTypeRegistry::ParseMetadataJson(DynamicTypesMetadataJson, ClassSpecs, OutError))
		{
			return false;
		}
	}

	TArray<FAvidScriptWasmHostImport> HostImports;
	BuildHostImports(HostImports, ModuleId);
	TArray<FAvidScriptWasmRawHostImport> RawHostImports;
	BuildRawFastHostImports(RawHostImports);
	TUniquePtr<FAvidScriptWasmInstance> CandidateInstance = FAvidScriptWasmInstance::Instantiate(
		CandidateModule.ToSharedRef(),
		HostImports,
		DefaultEpochDeadline,
		OutError,
		RawHostImports);
	if (!CandidateInstance.IsValid())
	{
		return false;
	}

	TSharedPtr<FLoadedModule> Slot;
	if (TSharedPtr<FLoadedModule>* Existing = LoadedModules.Find(ModuleId))
	{
		Slot = *Existing;
	}
	else
	{
		Slot = MakeShared<FLoadedModule>();
		Slot->ModuleId = ModuleId;
		LoadedModules.Add(ModuleId, Slot);
	}

	Slot->WasmSha256 = FAvidScriptHash::Sha256Hex(PrecompiledCwasmBytes);
	Slot->CompiledModule = CandidateModule;
	Slot->ActiveInstance = MoveTemp(CandidateInstance);
	Slot->RegisteredClassNames.Reset();

	FAvidScriptDynamicTypeRegistry& TypeRegistry = FAvidScriptDynamicTypeRegistry::Get();
	for (const FAvidScriptDynamicClassSpec& Spec : ClassSpecs)
	{
		bool bStructuralChange = false;
		UAvidScriptDynamicClass* DynClass = TypeRegistry.RegisterOrUpdateClass(Spec, bStructuralChange, OutError);
		if (DynClass == nullptr)
		{
			return false;
		}
		DynClass->OwningModuleId = ModuleId;
		BindDynamicClassFunctions(DynClass, Spec, Slot.ToSharedRef());
		Slot->RegisteredClassNames.Add(Spec.ClassName);
		OutResult.RegisteredClasses.Add(Spec.ClassName);
		if (bStructuralChange)
		{
			OutResult.bAnyStructuralChange = true;
			OutResult.StructurallyReloadedClasses.Add(Spec.ClassName);
		}
	}

	OutResult.bSucceeded = true;
	OutResult.WasmSha256 = Slot->WasmSha256;
	OutResult.LoadAndInstantiateMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	return true;
}

bool FAvidScriptRuntimeHost::CallModuleExportFast(
	const FString& ModuleId,
	const FString& ExportName,
	TConstArrayView<FAvidScriptWasmValue> Args,
	FAvidScriptWasmValue* OptionalOutResult,
	FString& OutError)
{
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(ModuleId);
	if (Found == nullptr || !Found->IsValid() || !(*Found)->ActiveInstance.IsValid())
	{
		OutError = FString::Printf(TEXT("Module '%s' is not loaded."), *ModuleId);
		return false;
	}
	(*Found)->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
	return (*Found)->ActiveInstance->CallExportFast(ExportName, Args, OptionalOutResult, OutError);
}

bool FAvidScriptRuntimeHost::GetModuleLinearMemory(const FString& ModuleId, TArrayView<uint8>& OutMemory)
{
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(ModuleId);
	if (Found == nullptr || !Found->IsValid() || !(*Found)->ActiveInstance.IsValid())
	{
		return false;
	}
	return (*Found)->ActiveInstance->GetLinearMemory(OutMemory);
}

bool FAvidScriptRuntimeHost::LoadOrReloadWitComponent(
	const FString& ComponentId,
	const FString& InterfaceName,
	TConstArrayView<uint8> ComponentBytes,
	TConstArrayView<FAvidScriptWitFuncBinding> ExportedFuncs,
	FAvidScriptWitComponentReloadResult& OutResult,
	FString& OutError)
{
	OutResult = FAvidScriptWitComponentReloadResult();
	OutResult.ComponentId = ComponentId;
	OutResult.InterfaceName = InterfaceName;
	OutError.Reset();

	const double StartTime = FPlatformTime::Seconds();
	if (!Initialize(OutError))
	{
		return false;
	}

	TSharedPtr<FAvidScriptWasmComponent> CandidateComp = FAvidScriptWasmComponent::Compile(
		WasmEngine.ToSharedRef(),
		ComponentBytes,
		OutError);
	if (!CandidateComp.IsValid())
	{
		return false;
	}

	TUniquePtr<FAvidScriptWasmComponentInstance> CandidateInst = FAvidScriptWasmComponentInstance::Instantiate(
		CandidateComp.ToSharedRef(),
		DefaultEpochDeadline,
		OutError);
	if (!CandidateInst.IsValid())
	{
		return false;
	}

	TSharedPtr<FLoadedWitComponent> Slot;
	if (TSharedPtr<FLoadedWitComponent>* Existing = LoadedWitComponents.Find(ComponentId))
	{
		Slot = *Existing;
	}
	else
	{
		Slot = MakeShared<FLoadedWitComponent>();
		Slot->ComponentId = ComponentId;
		LoadedWitComponents.Add(ComponentId, Slot);
	}

	Slot->InterfaceName = InterfaceName;
	Slot->CompiledComponent = CandidateComp;
	Slot->ActiveInstance = MoveTemp(CandidateInst);
	Slot->Bindings = TArray<FAvidScriptWitFuncBinding>(ExportedFuncs.GetData(), ExportedFuncs.Num());

	OutResult.bSucceeded = true;
	OutResult.LoadAndInstantiateMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	return true;
}

bool FAvidScriptRuntimeHost::UnloadWitComponent(const FString& ComponentId)
{
	return LoadedWitComponents.Remove(ComponentId) > 0;
}

bool FAvidScriptRuntimeHost::PumpAsyncTicks(const FString& ModuleId, int32& OutCompletedCount, FString& OutError)
{
	OutCompletedCount = 0;
	OutError.Reset();
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(ModuleId);
	if (Found == nullptr || !Found->IsValid() || !(*Found)->ActiveInstance.IsValid())
	{
		OutError = FString::Printf(TEXT("Module '%s' is not loaded."), *ModuleId);
		return false;
	}
	if (!(*Found)->ActiveInstance->HasExport(TEXT("__avid_pump_tick")))
	{
		return true;
	}
	(*Found)->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
	return (*Found)->ActiveInstance->CallExportI32(TEXT("__avid_pump_tick"), {}, OutCompletedCount, OutError);
}

int32 FAvidScriptRuntimeHost::PumpAllModulesFrame(const float DeltaSeconds)
{
	int32 TotalCompleted = 0;
	for (const TPair<FString, TSharedPtr<FLoadedModule>>& Pair : LoadedModules)
	{
		const TSharedPtr<FLoadedModule>& Mod = Pair.Value;
		if (!Mod.IsValid() || !Mod->ActiveInstance.IsValid()) continue;
		if (!Mod->ActiveInstance->HasExport(TEXT("__avid_pump_frame"))) continue;

		Mod->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
		const FAvidScriptWasmValue Arg = FAvidScriptWasmValue::MakeF32(DeltaSeconds);
		int32 Completed = 0;
		FString Err;
		if (Mod->ActiveInstance->CallExportI32(TEXT("__avid_pump_frame"), MakeArrayView(&Arg, 1), Completed, Err))
		{
			TotalCompleted += Completed;
		}
		else
		{
			LastRuntimeError = FString::Printf(TEXT("Guest trap in __avid_pump_frame (%s): %s"), *Pair.Key, *Err);
			UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
		}
	}
	return TotalCompleted;
}

void FAvidScriptRuntimeHost::DispatchActorBeginPlay(AActor* Actor)
{
	if (!IsValid(Actor)) return;
	const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Actor->GetClass());
	if (DynClass == nullptr || !DynClass->bHasScriptBeginPlay) return;
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(DynClass->OwningModuleId);
	if (Found == nullptr || !Found->IsValid() || !(*Found)->ActiveInstance.IsValid()) return;

	FAvidScriptObjectHandleResult Res;
	const FAvidScriptObjectHandle Handle = ObjectRegistry.RegisterObject(Actor, Res, false);
	const FAvidScriptWasmValue Arg = FAvidScriptWasmValue::MakeI64(static_cast<int64>(Handle.ToUInt64()));
	const FString ExportName = DynClass->GetName() + TEXT("___BeginPlay");
	if ((*Found)->ActiveInstance->HasExport(ExportName))
	{
		(*Found)->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
		TArray<FAvidScriptWasmValue> Out;
		FString Err;
		if (!(*Found)->ActiveInstance->CallExport(ExportName, MakeArrayView(&Arg, 1), Out, Err))
		{
			LastRuntimeError = FString::Printf(TEXT("Guest trap in %s: %s"), *ExportName, *Err);
			UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
		}
	}
}

void FAvidScriptRuntimeHost::DispatchActorTick(AActor* Actor, const float DeltaSeconds)
{
	if (!IsValid(Actor)) return;
	const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Actor->GetClass());
	if (DynClass == nullptr || !DynClass->bHasScriptTick) return;
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(DynClass->OwningModuleId);
	if (Found == nullptr || !Found->IsValid() || !(*Found)->ActiveInstance.IsValid()) return;

	FAvidScriptObjectHandleResult Res;
	const FAvidScriptObjectHandle Handle = ObjectRegistry.RegisterObject(Actor, Res, false);
	const FAvidScriptWasmValue Args[2] = {
		FAvidScriptWasmValue::MakeI64(static_cast<int64>(Handle.ToUInt64())),
		FAvidScriptWasmValue::MakeF32(DeltaSeconds)
	};
	const FString ExportName = DynClass->GetName() + TEXT("___Tick");
	if ((*Found)->ActiveInstance->HasExport(ExportName))
	{
		(*Found)->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
		TArray<FAvidScriptWasmValue> Out;
		FString Err;
		if (!(*Found)->ActiveInstance->CallExport(ExportName, MakeArrayView(Args, 2), Out, Err))
		{
			LastRuntimeError = FString::Printf(TEXT("Guest trap in %s: %s"), *ExportName, *Err);
			UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
		}
	}
}

void FAvidScriptRuntimeHost::DispatchActorEndPlay(AActor* Actor)
{
	if (Actor == nullptr) return;
	const UAvidScriptDynamicClass* DynClass = Cast<UAvidScriptDynamicClass>(Actor->GetClass());
	if (DynClass == nullptr) return;

	FAvidScriptObjectHandleResult Res;
	const FAvidScriptObjectHandle Handle = ObjectRegistry.RegisterObject(Actor, Res, false);
	DispatchActorEndPlayByHandle(DynClass->OwningModuleId, DynClass->GetName(), DynClass->bHasScriptEndPlay, Handle.ToUInt64());
}

void FAvidScriptRuntimeHost::DispatchActorEndPlayByHandle(
	const FString& ModuleId,
	const FString& ClassName,
	const bool bHasEndPlay,
	const uint64 PackedHandle)
{
	if (PackedHandle == 0) return;
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(ModuleId);
	if (Found != nullptr && Found->IsValid() && (*Found)->ActiveInstance.IsValid())
	{
		const FAvidScriptWasmValue Arg = FAvidScriptWasmValue::MakeI64(static_cast<int64>(PackedHandle));
		const FString ExportName = ClassName + TEXT("___EndPlay");
		if (bHasEndPlay && (*Found)->ActiveInstance->HasExport(ExportName))
		{
			(*Found)->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
			TArray<FAvidScriptWasmValue> Out;
			FString Err;
			if (!(*Found)->ActiveInstance->CallExport(ExportName, MakeArrayView(&Arg, 1), Out, Err))
			{
				LastRuntimeError = FString::Printf(TEXT("Guest trap in %s: %s"), *ExportName, *Err);
				UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
			}
		}
		else if ((*Found)->ActiveInstance->HasExport(TEXT("__avid_unbind_actor")))
		{
			TArray<FAvidScriptWasmValue> Out;
			FString Err;
			(*Found)->ActiveInstance->CallExport(TEXT("__avid_unbind_actor"), MakeArrayView(&Arg, 1), Out, Err);
		}
	}
	FAvidScriptObjectHandleResult Res;
	ObjectRegistry.ReleaseHandle(FAvidScriptObjectHandle::FromUInt64(PackedHandle), Res, false);
}

void FAvidScriptRuntimeHost::DispatchScriptEvent(
	const FString& ModuleId,
	const int32 EventId,
	const uint64 TargetPackedHandle,
	const uint64 PayloadPackedHandle)
{
	TSharedPtr<FLoadedModule>* Found = LoadedModules.Find(ModuleId);
	if (Found == nullptr || !Found->IsValid() || !(*Found)->ActiveInstance.IsValid())
	{
		return;
	}
	if (!(*Found)->ActiveInstance->HasExport(TEXT("__avid_dispatch_event")))
	{
		return;
	}
	(*Found)->ActiveInstance->SetEpochDeadline(DefaultEpochDeadline);
	const FAvidScriptWasmValue Args[3] = {
		FAvidScriptWasmValue::MakeI32(EventId),
		FAvidScriptWasmValue::MakeI64(static_cast<int64>(TargetPackedHandle)),
		FAvidScriptWasmValue::MakeI64(static_cast<int64>(PayloadPackedHandle))
	};
	FAvidScriptWasmValue Out;
	FString Err;
	if (!(*Found)->ActiveInstance->CallExportFast(TEXT("__avid_dispatch_event"), MakeArrayView(Args, 3), &Out, Err))
	{
		LastRuntimeError = FString::Printf(TEXT("Guest trap in __avid_dispatch_event (%s, eventId=%d): %s"), *ModuleId, EventId, *Err);
		UE_LOG(LogAvidScript2Runtime, Error, TEXT("%s"), *LastRuntimeError);
	}
}

void FAvidScriptRuntimeHost::UnbindActor(AActor* Actor)
{
	DispatchActorEndPlay(Actor);
}

bool FAvidScriptRuntimeHost::ExecuteEphemeralProbe(
	TConstArrayView<uint8> WasmBytes,
	const FString& ExportName,
	UObject* OptionalTargetObject,
	FString& OutResultText,
	double& OutRunMs,
	FString& OutError)
{
	OutResultText.Reset();
	OutRunMs = 0.0;
	OutError.Reset();

	if (!Initialize(OutError))
	{
		return false;
	}

	const double StartTime = FPlatformTime::Seconds();
	TSharedPtr<FAvidScriptWasmModule> ProbeModule = WasmEngine->CompileModule(WasmBytes, OutError);
	if (!ProbeModule.IsValid())
	{
		return false;
	}

	TArray<FAvidScriptWasmHostImport> HostImports;
	BuildHostImports(HostImports, TEXT("__ephemeral_probe__"));
	TArray<FAvidScriptWasmRawHostImport> RawHostImports;
	BuildRawFastHostImports(RawHostImports);
	TUniquePtr<FAvidScriptWasmInstance> ProbeInstance = FAvidScriptWasmInstance::Instantiate(
		ProbeModule.ToSharedRef(),
		HostImports,
		DefaultEpochDeadline,
		OutError,
		RawHostImports);
	if (!ProbeInstance.IsValid())
	{
		return false;
	}

	TArray<FAvidScriptWasmValue, TInlineAllocator<1>> Args;
	if (OptionalTargetObject != nullptr)
	{
		FAvidScriptObjectHandleResult HandleRes;
		const FAvidScriptObjectHandle Handle = ObjectRegistry.RegisterObject(OptionalTargetObject, HandleRes, false);
		Args.Add(FAvidScriptWasmValue::MakeI64(static_cast<int64>(Handle.ToUInt64())));
	}

	TArray<FAvidScriptWasmValue> Results;
	if (!ProbeInstance->CallExport(ExportName, Args, Results, OutError))
	{
		OutRunMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
		return false;
	}

	if (Results.Num() == 1)
	{
		switch (Results[0].Kind)
		{
		case EAvidScriptWasmValKind::I32: OutResultText = FString::Printf(TEXT("%d"), Results[0].As.I32); break;
		case EAvidScriptWasmValKind::I64: OutResultText = FString::Printf(TEXT("%lld"), Results[0].As.I64); break;
		case EAvidScriptWasmValKind::F32: OutResultText = FString::SanitizeFloat(Results[0].As.F32); break;
		case EAvidScriptWasmValKind::F64: OutResultText = FString::SanitizeFloat(Results[0].As.F64); break;
		}
	}
	else
	{
		OutResultText = TEXT("void");
	}

	OutRunMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	return true;
}

bool FAvidScriptRuntimeHost::UnloadModule(const FString& ModuleId)
{
	TSharedPtr<FLoadedModule> Removed;
	if (!LoadedModules.RemoveAndCopyValue(ModuleId, Removed))
	{
		return false;
	}
	if (Removed.IsValid())
	{
		DelegateBridge.UnbindModuleEvents(ModuleId);
		FAvidScriptDynamicTypeRegistry& TypeRegistry = FAvidScriptDynamicTypeRegistry::Get();
		for (const FName ClassName : Removed->RegisteredClassNames)
		{
			TypeRegistry.UnregisterClass(ClassName);
		}
		Removed->ActiveInstance.Reset();
		Removed->CompiledModule.Reset();
	}
	return true;
}

void FAvidScriptRuntimeHost::GetLoadedModuleSummaries(TArray<TPair<FString, TArray<FName>>>& OutModules) const
{
	OutModules.Reset();
	for (const TPair<FString, TSharedPtr<FLoadedModule>>& Pair : LoadedModules)
	{
		if (Pair.Value.IsValid())
		{
			OutModules.Add(TPair<FString, TArray<FName>>(Pair.Key, Pair.Value->RegisteredClassNames));
		}
	}
}

void FAvidScriptRuntimeHost::Shutdown()
{
	TArray<FString> ModuleIds;
	LoadedModules.GetKeys(ModuleIds);
	for (const FString& Id : ModuleIds)
	{
		UnloadModule(Id);
	}
	LoadedWitComponents.Reset();
	DelegateBridge.UnbindAll();
	DebugController.ClearDebugMap();
	DebugController.ClearBreakpoints();
	DebugController.ResetCallStack();
	ReflectionBridge.Reset();
	ObjectRegistry.Reset();
	AotDeserializeEngines.Reset();
	SpeedWasmEngine.Reset();
	WasmEngine.Reset();
}
