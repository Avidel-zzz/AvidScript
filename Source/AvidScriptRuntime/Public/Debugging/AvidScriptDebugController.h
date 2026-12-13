#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

struct FAvidScriptDebugStackFrame
{
	int32 MethodId = 0;
	FString MethodName;
	FString File;
	int32 Line = 0;
	int32 Column = 0;
};

using FAvidScriptBreakpointHitCallback = TFunction<void(const TArray<FAvidScriptDebugStackFrame>& CallStack)>;

/**
 * Runtime Portable-PDB debug source map and live multi-frame C# call-stack controller.
 * Zero overhead in Release WASM builds (only invoked when module is compiled with enable_debug=true).
 */
class AVIDSCRIPTRUNTIME_API FAvidScriptDebugController
{
public:
	bool LoadDebugMapJson(const FString& DebugMapJson, FString& OutError);
	void ClearDebugMap();

	void SetBreakpoint(const FString& FileName, int32 Line);
	void ClearBreakpoints();
	void SetBreakpointCallback(FAvidScriptBreakpointHitCallback Callback);

	void OnEnter(int32 MethodId);
	void OnStep(int32 MethodId, int32 Line, int32 Column);
	void OnExit(int32 MethodId);
	void ResetCallStack();

	const TArray<FAvidScriptDebugStackFrame>& GetCurrentCallStack() const { return CallStack; }
	const TArray<FAvidScriptDebugStackFrame>& GetLastBreakpointCallStack() const { return LastBreakpointCallStack; }
	int32 GetTotalDebugSteps() const { return TotalSteps; }
	FString FormatCallStack() const;

private:
	struct FMethodMeta
	{
		int32 Id = 0;
		FString Name;
		FString File;
	};

	TMap<int32, FMethodMeta> MethodsById;
	TMap<FString, TSet<int32>> BreakpointsByFile;
	TArray<FAvidScriptDebugStackFrame> CallStack;
	TArray<FAvidScriptDebugStackFrame> LastBreakpointCallStack;
	FAvidScriptBreakpointHitCallback BreakpointCallback;
	int32 TotalSteps = 0;
};
