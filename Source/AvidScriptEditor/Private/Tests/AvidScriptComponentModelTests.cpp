#include "AvidScriptWasmComponent.h"
#include "AvidScriptWasmEngine.h"
#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Runtime/AvidScriptRuntimeHost.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace AvidScriptWitTestBuilder
{
	static void PushUleb(TArray<uint8>& Out, uint32 Val)
	{
		do
		{
			uint8 Byte = static_cast<uint8>(Val & 0x7Fu);
			Val >>= 7;
			if (Val != 0) Byte |= 0x80u;
			Out.Add(Byte);
		} while (Val != 0);
	}

	static void PushF32(TArray<uint8>& Out, float Val)
	{
		const uint8* P = reinterpret_cast<const uint8*>(&Val);
		Out.Append(P, 4);
	}

	static void PushF64(TArray<uint8>& Out, double Val)
	{
		const uint8* P = reinterpret_cast<const uint8*>(&Val);
		Out.Append(P, 8);
	}

	static void PushString(TArray<uint8>& Out, const char* Str)
	{
		const uint32 Len = static_cast<uint32>(FCStringAnsi::Strlen(Str));
		PushUleb(Out, Len);
		Out.Append(reinterpret_cast<const uint8*>(Str), static_cast<int32>(Len));
	}

	static void PushSection(TArray<uint8>& Mod, uint8 SectionId, const TArray<uint8>& Payload)
	{
		Mod.Add(SectionId);
		PushUleb(Mod, static_cast<uint32>(Payload.Num()));
		Mod.Append(Payload);
	}

	/**
	 * Builds a genuine pure Core WASM 1.0 binary (identical ABI to Rust `rustc --target wasm32-unknown-unknown --crate-type cdylib`)
	 * implementing Samples/WitBallistics/ballistics.wit + lib.rs:
	 *   compute_damage(base: f32, armor: f32, crit: f32) -> f32 = base * (100 / (100 + armor * ArmorScale)) * crit
	 *   ballistic_height(v0: f64, sinA: f64, t: f64, g: f64) -> f64 = v0*sinA*t - 0.5*g*t*t
	 *   pack_hit_code(zone: i32, is_crit: i32) -> i32 = (zone << 1) | (is_crit & 1)
	 */
	static TArray<uint8> BuildPureCoreBallisticsWasm(float ArmorScale)
	{
		TArray<uint8> Wasm = { 0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00 };

		// Section 1: Type section (3 function signatures)
		TArray<uint8> SecType;
		PushUleb(SecType, 3);
		// type 0: (f32, f32, f32) -> f32
		SecType.Append({ 0x60, 0x03, 0x7D, 0x7D, 0x7D, 0x01, 0x7D });
		// type 1: (f64, f64, f64, f64) -> f64
		SecType.Append({ 0x60, 0x04, 0x7C, 0x7C, 0x7C, 0x7C, 0x01, 0x7C });
		// type 2: (i32, i32) -> i32
		SecType.Append({ 0x60, 0x02, 0x7F, 0x7F, 0x01, 0x7F });
		PushSection(Wasm, 1, SecType);

		// Section 3: Function section (3 funcs -> types 0, 1, 2)
		TArray<uint8> SecFunc = { 0x03, 0x00, 0x01, 0x02 };
		PushSection(Wasm, 3, SecFunc);

		// Section 7: Export section (Rust #[no_mangle] snake_case exports matching WIT kebab-case resolution)
		TArray<uint8> SecExport;
		PushUleb(SecExport, 3);
		PushString(SecExport, "compute_damage");   SecExport.Append({ 0x00, 0x00 });
		PushString(SecExport, "ballistic_height"); SecExport.Append({ 0x00, 0x01 });
		PushString(SecExport, "pack_hit_code");    SecExport.Append({ 0x00, 0x02 });
		PushSection(Wasm, 7, SecExport);

		// Section 10: Code section
		TArray<uint8> SecCode;
		PushUleb(SecCode, 3);

		// Func 0: base * (100.0 / (100.0 + armor * ArmorScale)) * crit
		{
			TArray<uint8> Body;
			Body.Add(0x00); // 0 locals
			Body.Append({ 0x20, 0x00 }); // local.get 0 (base)
			Body.Add(0x43); PushF32(Body, 100.0f);
			Body.Add(0x43); PushF32(Body, 100.0f);
			Body.Append({ 0x20, 0x01 }); // local.get 1 (armor)
			Body.Add(0x43); PushF32(Body, ArmorScale);
			Body.Add(0x94); // f32.mul
			Body.Add(0x92); // f32.add
			Body.Add(0x95); // f32.div
			Body.Add(0x94); // f32.mul
			Body.Append({ 0x20, 0x02 }); // local.get 2 (crit)
			Body.Add(0x94); // f32.mul
			Body.Add(0x0B); // end
			PushUleb(SecCode, static_cast<uint32>(Body.Num()));
			SecCode.Append(Body);
		}

		// Func 1: (v0 * sinA * t) - (0.5 * g * t * t)
		{
			TArray<uint8> Body;
			Body.Add(0x00);
			Body.Append({ 0x20, 0x00, 0x20, 0x01, 0xA2, 0x20, 0x02, 0xA2 }); // v0 * sinA * t
			Body.Add(0x44); PushF64(Body, 0.5);
			Body.Append({ 0x20, 0x03, 0xA2, 0x20, 0x02, 0x20, 0x02, 0xA2, 0xA2 }); // 0.5 * g * (t * t)
			Body.Add(0xA1); // f64.sub
			Body.Add(0x0B);
			PushUleb(SecCode, static_cast<uint32>(Body.Num()));
			SecCode.Append(Body);
		}

		// Func 2: (zone << 1) | (is_crit & 1)
		{
			TArray<uint8> Body;
			Body.Add(0x00);
			Body.Append({ 0x20, 0x00, 0x41, 0x01, 0x74 }); // zone << 1
			Body.Append({ 0x20, 0x01, 0x41, 0x01, 0x71 }); // is_crit & 1
			Body.Add(0x72); // i32.or
			Body.Add(0x0B);
			PushUleb(SecCode, static_cast<uint32>(Body.Num()));
			SecCode.Append(Body);
		}

		PushSection(Wasm, 10, SecCode);
		return Wasm;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptComponentModelInteropTest,
	"AvidScript.ComponentModel.CSharpAndWitComputeInterop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptComponentModelInteropTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();

	const FString CompId = TEXT("BallisticsWitComp");
	const FString IfaceName = TEXT("avid:ballistics/math");
	const FString ModuleId = TEXT("BallisticsCSharpModule");
	FString Error;

	// --- Step 1: Build genuine pure WASM 1.0 module (exact Rust/C ABI for Samples/WitBallistics/ballistics.wit) ---
	const TArray<uint8> CompBytesV1 = AvidScriptWitTestBuilder::BuildPureCoreBallisticsWasm(1.0f);

	// Verify standalone WIT module AOT Serialize -> Deserialize roundtrip
	{
		FAvidScriptWasmEngineConfig Cfg;
		TSharedPtr<FAvidScriptWasmEngine> TestEng = FAvidScriptWasmEngine::Create(Cfg, Error);
		TestTrue(TEXT("WIT engine created"), TestEng.IsValid());
		if (TestEng.IsValid())
		{
			TSharedPtr<FAvidScriptWasmComponent> Comp = FAvidScriptWasmComponent::Compile(TestEng.ToSharedRef(), CompBytesV1, Error);
			TestTrue(TEXT("WIT compute module compiled"), Comp.IsValid());
			TArray<uint8> Serialized;
			TestTrue(TEXT("WIT compute module serialized for AOT"), Comp.IsValid() && Comp->Serialize(Serialized, Error));
			TSharedPtr<FAvidScriptWasmComponent> Deser = FAvidScriptWasmComponent::Deserialize(TestEng.ToSharedRef(), Serialized, Error);
			TestTrue(TEXT("WIT compute module deserialized from AOT"), Deser.IsValid());
			if (Deser.IsValid())
			{
				TUniquePtr<FAvidScriptWasmComponentInstance> Inst = FAvidScriptWasmComponentInstance::Instantiate(Deser.ToSharedRef(), 100000, Error);
				TestTrue(TEXT("AOT WIT compute module instantiated"), Inst.IsValid());
				if (Inst.IsValid())
				{
					TArray<FAvidScriptWitValue> Res;
					const FAvidScriptWitValue Args[3] = {
						FAvidScriptWitValue::MakeF32(100.0f),
						FAvidScriptWitValue::MakeF32(100.0f),
						FAvidScriptWitValue::MakeF32(2.0f)
					};
					TestTrue(TEXT("Direct WIT call compute-damage(100,100,2) resolves Rust snake_case export"),
						Inst->CallFunction(IfaceName, TEXT("compute-damage"), MakeArrayView(Args, 3), Res, Error));
					TestTrue(TEXT("Direct WIT call returns 100.0f"),
						Res.Num() == 1 && FMath::IsNearlyEqual(Res[0].F32Val, 100.0f, 1e-4f));
				}
			}
		}
	}

	// --- Step 2: Register WIT Compute Module v1 in RuntimeHost ---
	TArray<FAvidScriptWitFuncBinding> Bindings;
	{
		FAvidScriptWitFuncBinding B1;
		B1.FunctionName = TEXT("compute-damage");
		B1.ParamKinds = { EAvidScriptWitValKind::F32, EAvidScriptWitValKind::F32, EAvidScriptWitValKind::F32 };
		B1.bHasReturn = true;
		B1.ReturnKind = EAvidScriptWitValKind::F32;
		Bindings.Add(B1);

		FAvidScriptWitFuncBinding B2;
		B2.FunctionName = TEXT("ballistic-height");
		B2.ParamKinds = { EAvidScriptWitValKind::F64, EAvidScriptWitValKind::F64, EAvidScriptWitValKind::F64, EAvidScriptWitValKind::F64 };
		B2.bHasReturn = true;
		B2.ReturnKind = EAvidScriptWitValKind::F64;
		Bindings.Add(B2);

		FAvidScriptWitFuncBinding B3;
		B3.FunctionName = TEXT("pack-hit-code");
		B3.ParamKinds = { EAvidScriptWitValKind::S32, EAvidScriptWitValKind::Bool };
		B3.bHasReturn = true;
		B3.ReturnKind = EAvidScriptWitValKind::S32;
		Bindings.Add(B3);
	}

	FAvidScriptWitComponentReloadResult CompResV1;
	TestTrue(TEXT("RuntimeHost loads WIT Component v1"),
		Host.LoadOrReloadWitComponent(CompId, IfaceName, CompBytesV1, Bindings, CompResV1, Error));
	if (!Error.IsEmpty())
	{
		AddError(FString::Printf(TEXT("LoadOrReloadWitComponent v1 error: %s"), *Error));
		return false;
	}

	// --- Step 3: Compile & hot-reload C# [UClass] Actor consuming generated WIT bindings ---
	const FString CSharpActorSrc = TEXT(R"(
using AvidScript;

namespace AvidScript.Wit
{
    public static class MathComponent
    {
        [AvidImport("wit:avid:ballistics/math", "compute-damage")]
        public static extern float ComputeDamage(float baseDamage, float armor, float critMult);

        [AvidImport("wit:avid:ballistics/math", "ballistic-height")]
        public static extern double BallisticHeight(double v0, double sinAngle, double timeSec, double gravity);

        [AvidImport("wit:avid:ballistics/math", "pack-hit-code")]
        public static extern int PackHitCode(int zone, bool isCrit);
    }
}

[UClass]
public class AAvidBallisticsActor : AvidActor
{
    [UProperty]
    public float BaseDamage { get; set; }

    [UFunction]
    public float EvaluateShot(float armor, float critMult)
    {
        return AvidScript.Wit.MathComponent.ComputeDamage(BaseDamage, armor, critMult);
    }

    [UFunction]
    public double PredictHeight(double v0, double timeSec)
    {
        return AvidScript.Wit.MathComponent.BallisticHeight(v0, 0.5, timeSec, 9.8);
    }

    [UFunction]
    public int EncodeHit(int zone, bool isCrit)
    {
        return AvidScript.Wit.MathComponent.PackHitCode(zone, isCrit);
    }
}
)");

	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	TestTrue(TEXT("C# Actor calling WIT Component compiles & links cleanly"),
		Daemon.CompileAndHotReload(ModuleId, TEXT("BallisticsActor.cs"), CSharpActorSrc, CompileRes, ReloadRes, Error));
	if (!Error.IsEmpty())
	{
		AddError(FString::Printf(TEXT("C# WIT Actor compile/load error: %s"), *Error));
		return false;
	}

	// --- Step 4: Spawn real UE 5.8 Actor and verify cross-language C# WasmGC -> Pure-WASM WIT calls ---
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptWitWorld"));
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidBallisticsActor"));
	TestNotNull(TEXT("AAvidBallisticsActor dynamic UClass registered"), DynClass);
	AActor* Actor = DynClass ? TestWorld->SpawnActor<AActor>(DynClass) : nullptr;
	TestNotNull(TEXT("AAvidBallisticsActor spawned"), Actor);

	if (Actor && DynClass)
	{
		if (FFloatProperty* DmgProp = CastField<FFloatProperty>(DynClass->FindPropertyByName(TEXT("BaseDamage"))))
		{
			DmgProp->SetPropertyValue_InContainer(Actor, 120.0f);
		}

		// EvaluateShot(armor=100, crit=2.5) -> 120 * (100/200) * 2.5 = 150.0f
		if (UFunction* EvalFn = DynClass->FindFunctionByName(TEXT("EvaluateShot")))
		{
			struct { float Armor = 100.0f; float Crit = 2.5f; float Ret = 0.0f; } P;
			Actor->ProcessEvent(EvalFn, &P);
			TestTrue(TEXT("v1 C#->WIT EvaluateShot(100, 2.5) == 150.0f"), FMath::IsNearlyEqual(P.Ret, 150.0f, 1e-4f));
		}

		// PredictHeight(v0=100, t=2) -> 100*0.5*2 - 0.5*9.8*4 = 100 - 19.6 = 80.4
		if (UFunction* HeightFn = DynClass->FindFunctionByName(TEXT("PredictHeight")))
		{
			struct { double V0 = 100.0; double T = 2.0; double Ret = 0.0; } P;
			Actor->ProcessEvent(HeightFn, &P);
			TestTrue(TEXT("v1 C#->WIT PredictHeight(100, 2) == 80.4"), FMath::IsNearlyEqual(P.Ret, 80.4, 1e-6));
		}

		// EncodeHit(zone=7, crit=true) -> (7<<1)|1 = 15
		if (UFunction* PackFn = DynClass->FindFunctionByName(TEXT("EncodeHit")))
		{
			struct { int32 Zone = 7; bool bCrit = true; int32 Ret = 0; } P;
			Actor->ProcessEvent(PackFn, &P);
			TestEqual(TEXT("v1 C#->WIT EncodeHit(7, true) == 15"), P.Ret, 15);
		}

		// --- Step 5: Independent Hot-Swap of WIT Compute Module to v2 (armor-piercing: 50% armor) ---
		// WITHOUT recompiling or reloading the C# Actor!
		const TArray<uint8> CompBytesV2 = AvidScriptWitTestBuilder::BuildPureCoreBallisticsWasm(0.5f);
		FAvidScriptWitComponentReloadResult CompResV2;
		TestTrue(TEXT("WIT Component hot-swapped in-place to v2 without reloading C#"),
			Host.LoadOrReloadWitComponent(CompId, IfaceName, CompBytesV2, Bindings, CompResV2, Error));

		// Same live Actor with BaseDamage=120: 120 * (100 / (100 + 50)) * 2.5 = 200.0f!
		if (UFunction* EvalFn = DynClass->FindFunctionByName(TEXT("EvaluateShot")))
		{
			struct { float Armor = 100.0f; float Crit = 2.5f; float Ret = 0.0f; } P;
			Actor->ProcessEvent(EvalFn, &P);
			TestTrue(TEXT("v2 hot-swapped WIT EvaluateShot(100, 2.5) == 200.0f (live Actor state preserved!)"),
				FMath::IsNearlyEqual(P.Ret, 200.0f, 1e-4f));
		}

		AddInfo(FString::Printf(
			TEXT("Stage 3.4 WIT Multi-Language Interop verified: v1=%.2fms, v2 hot-swap=%.2fms, C# WasmGC <-> Rust-ABI Core WASM live interop passed!"),
			CompResV1.LoadAndInstantiateMs,
			CompResV2.LoadAndInstantiateMs));
	}

	// Cleanup
	if (Actor) Actor->Destroy();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	Host.UnloadWitComponent(CompId);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
