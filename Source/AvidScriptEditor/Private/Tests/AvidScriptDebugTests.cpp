#include "Compiler/AvidScriptCompilerDaemonClient.h"
#include "Debugging/AvidScriptDebugController.h"
#include "DynamicTypes/AvidScriptDynamicClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Runtime/AvidScriptRuntimeHost.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAvidScriptDebugSourceMapTest,
	"AvidScript.Debug.SourceMapBreakpointsAndCallStack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)

bool FAvidScriptDebugSourceMapTest::RunTest(const FString& Parameters)
{
	FAvidScriptRuntimeHost& Host = FAvidScriptRuntimeHost::Get();
	FAvidScriptCompilerDaemonClient& Daemon = FAvidScriptCompilerDaemonClient::Get();
	FAvidScriptDebugController& Debugger = Host.GetDebugController();

	const FString ModuleId = TEXT("DebugSourceMapTestModule");
	const FString FileName = TEXT("DebugActor.cs");
	// Line numbers are explicit comments so breakpoint targeting is crystal clear:
	const FString SourceCode =
		TEXT("using AvidScript;\n")                                            // 1
		TEXT("\n")                                                             // 2
		TEXT("[UClass]\n")                                                     // 3
		TEXT("public class AAvidDebugActor : AvidActor\n")                     // 4
		TEXT("{\n")                                                            // 5
		TEXT("    private int ComputeInner(int x)\n")                          // 6
		TEXT("    {\n")                                                        // 7
		TEXT("        int doubled = x * 2;\n")                                 // 8
		TEXT("        return doubled + 5;\n")                                  // 9  <-- breakpoint target
		TEXT("    }\n")                                                        // 10
		TEXT("\n")                                                             // 11
		TEXT("    [UFunction]\n")                                              // 12
		TEXT("    public int ComputeOuter(int n)\n")                           // 13
		TEXT("    {\n")                                                        // 14
		TEXT("        int inner = ComputeInner(n);\n")                         // 15
		TEXT("        return inner + 1;\n")                                    // 16
		TEXT("    }\n")                                                        // 17
		TEXT("}\n");                                                           // 18

	// --- Step 1: Compile with Portable PDB Debug Info enabled ---
	FAvidScriptDaemonCompileResult CompileRes;
	FAvidScriptModuleReloadResult ReloadRes;
	FString Error;
	TestTrue(
		TEXT("Debug-enabled compile + hot reload succeeds"),
		Daemon.CompileAndHotReload(ModuleId, FileName, SourceCode, CompileRes, ReloadRes, Error, true));
	if (!Error.IsEmpty())
	{
		AddError(FString::Printf(TEXT("Debug compile/load error: %s"), *Error));
		return false;
	}

	// Create real UE 5.8 test UWorld
	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false, TEXT("AvidScriptDebugWorld"));
	TestNotNull(TEXT("TestWorld created"), TestWorld);
	FWorldContext& WorldCtx = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldCtx.SetCurrentWorld(TestWorld);
	TestWorld->InitializeActorsForPlay(FURL());

	UAvidScriptDynamicClass* DynClass = FAvidScriptDynamicTypeRegistry::Get().FindClass(TEXT("AAvidDebugActor"));
	TestNotNull(TEXT("Dynamic class AAvidDebugActor registered"), DynClass);
	AActor* Actor = DynClass ? TestWorld->SpawnActor<AActor>(DynClass) : nullptr;
	TestNotNull(TEXT("AAvidDebugActor spawned"), Actor);

	// --- Step 2: Set line breakpoint inside ComputeInner (line 9) and invoke ComputeOuter(10) ---
	Debugger.ClearBreakpoints();
	int32 CallbackHits = 0;
	TArray<FAvidScriptDebugStackFrame> CapturedStack;
	Debugger.SetBreakpoint(FileName, 9);
	Debugger.SetBreakpointCallback([&](const TArray<FAvidScriptDebugStackFrame>& Stack)
	{
		++CallbackHits;
		CapturedStack = Stack;
	});

	if (Actor && DynClass)
	{
		UFunction* OuterFn = DynClass->FindFunctionByName(TEXT("ComputeOuter"));
		TestNotNull(TEXT("ComputeOuter UFunction found"), OuterFn);
		if (OuterFn)
		{
			struct FComputeOuterParams
			{
				int32 N = 10;
				int32 ReturnValue = 0;
			} Params;
			Actor->ProcessEvent(OuterFn, &Params);
			TestEqual(TEXT("ComputeOuter(10) == (10*2+5)+1 == 26"), Params.ReturnValue, 26);
		}
	}

	TestEqual(TEXT("Line 9 breakpoint fired exactly once"), CallbackHits, 1);
	TestTrue(TEXT("Captured multi-frame C# call stack has >= 2 frames (ComputeOuter -> ComputeInner)"), CapturedStack.Num() >= 2);
	if (CapturedStack.Num() >= 2)
	{
		const FAvidScriptDebugStackFrame& TopFrame = CapturedStack.Last();
		const FAvidScriptDebugStackFrame& CallerFrame = CapturedStack[CapturedStack.Num() - 2];
		TestTrue(TEXT("Top frame is ComputeInner"), TopFrame.MethodName.Contains(TEXT("ComputeInner")));
		TestEqual(TEXT("Top frame file is DebugActor.cs"), TopFrame.File, FileName);
		TestEqual(TEXT("Top frame line is 9"), TopFrame.Line, 9);
		TestTrue(TEXT("Caller frame is ComputeOuter"), CallerFrame.MethodName.Contains(TEXT("ComputeOuter")));
		TestEqual(TEXT("Caller frame file is DebugActor.cs"), CallerFrame.File, FileName);
		TestEqual(TEXT("Caller frame line is 15"), CallerFrame.Line, 15);
	}
	TestTrue(TEXT("Debug steps were recorded during Debug build"), Debugger.GetTotalDebugSteps() > 0);
	AddInfo(FString::Printf(
		TEXT("Stage 3.3 UE Debug verified: hit %s:9 with %d-frame C# stack (%d total debug steps)."),
		*FileName,
		CapturedStack.Num(),
		Debugger.GetTotalDebugSteps()));

	// --- Step 3: Hot-reload SAME source in Release mode (bEnableDebug=false) -> ZERO debug overhead ---
	Debugger.SetBreakpointCallback(nullptr);
	FAvidScriptDaemonCompileResult RelCompile;
	FAvidScriptModuleReloadResult RelReload;
	TestTrue(
		TEXT("Release hot reload succeeds"),
		Daemon.CompileAndHotReload(ModuleId, FileName, SourceCode, RelCompile, RelReload, Error, false));
	TestEqual(TEXT("Release reload resets debug step count to 0"), Debugger.GetTotalDebugSteps(), 0);

	if (Actor && DynClass)
	{
		UFunction* OuterFn = DynClass->FindFunctionByName(TEXT("ComputeOuter"));
		if (OuterFn)
		{
			struct FComputeOuterParams
			{
				int32 N = 20;
				int32 ReturnValue = 0;
			} Params;
			Actor->ProcessEvent(OuterFn, &Params);
			TestEqual(TEXT("Release ComputeOuter(20) == 46"), Params.ReturnValue, 46);
		}
	}
	TestEqual(TEXT("Release execution invokes ZERO debug host probes"), Debugger.GetTotalDebugSteps(), 0);

	// Cleanup
	Debugger.ClearBreakpoints();
	if (Actor) Actor->Destroy();
	GEngine->DestroyWorldContext(TestWorld);
	TestWorld->DestroyWorld(false);
	Host.UnloadModule(ModuleId);
	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS
