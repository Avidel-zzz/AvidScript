#include "Debugging/AvidScriptDebugController.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

bool FAvidScriptDebugController::LoadDebugMapJson(const FString& DebugMapJson, FString& OutError)
{
	OutError.Reset();
	MethodsById.Reset();

	TSharedPtr<FJsonObject> Root;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(DebugMapJson);
	if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid())
	{
		OutError = TEXT("Failed to parse avidscript2.debug_map JSON.");
		return false;
	}

	const TArray<TSharedPtr<FJsonValue>>* MethodsArr = nullptr;
	if (!Root->TryGetArrayField(TEXT("methods"), MethodsArr) || MethodsArr == nullptr)
	{
		OutError = TEXT("Missing 'methods' in avidscript2.debug_map.");
		return false;
	}

	for (const TSharedPtr<FJsonValue>& Val : *MethodsArr)
	{
		const TSharedPtr<FJsonObject> Obj = Val.IsValid() ? Val->AsObject() : nullptr;
		if (!Obj.IsValid()) continue;
		FMethodMeta Meta;
		Obj->TryGetNumberField(TEXT("id"), Meta.Id);
		Obj->TryGetStringField(TEXT("name"), Meta.Name);
		Obj->TryGetStringField(TEXT("file"), Meta.File);
		if (Meta.Id > 0)
		{
			MethodsById.Add(Meta.Id, MoveTemp(Meta));
		}
	}
	return true;
}

void FAvidScriptDebugController::ClearDebugMap()
{
	MethodsById.Reset();
	CallStack.Reset();
	LastBreakpointCallStack.Reset();
	TotalSteps = 0;
}

void FAvidScriptDebugController::SetBreakpoint(const FString& FileName, int32 Line)
{
	const FString Key = FPaths::GetCleanFilename(FileName).ToLower();
	BreakpointsByFile.FindOrAdd(Key).Add(Line);
}

void FAvidScriptDebugController::ClearBreakpoints()
{
	BreakpointsByFile.Reset();
}

void FAvidScriptDebugController::SetBreakpointCallback(FAvidScriptBreakpointHitCallback Callback)
{
	BreakpointCallback = MoveTemp(Callback);
}

void FAvidScriptDebugController::OnEnter(int32 MethodId)
{
	FAvidScriptDebugStackFrame Frame;
	Frame.MethodId = MethodId;
	if (const FMethodMeta* Meta = MethodsById.Find(MethodId))
	{
		Frame.MethodName = Meta->Name;
		Frame.File = Meta->File;
	}
	else
	{
		Frame.MethodName = FString::Printf(TEXT("Method#%d"), MethodId);
	}
	CallStack.Add(MoveTemp(Frame));
}

void FAvidScriptDebugController::OnStep(int32 MethodId, int32 Line, int32 Column)
{
	++TotalSteps;
	if (CallStack.Num() > 0)
	{
		FAvidScriptDebugStackFrame& Top = CallStack.Last();
		Top.Line = Line;
		Top.Column = Column;
		const FString FileKey = FPaths::GetCleanFilename(Top.File).ToLower();
		if (const TSet<int32>* Lines = BreakpointsByFile.Find(FileKey))
		{
			if (Lines->Contains(Line))
			{
				LastBreakpointCallStack = CallStack;
				if (BreakpointCallback)
				{
					BreakpointCallback(CallStack);
				}
			}
		}
	}
}

void FAvidScriptDebugController::OnExit(int32 MethodId)
{
	if (CallStack.Num() > 0)
	{
		CallStack.Pop(EAllowShrinking::No);
	}
}

void FAvidScriptDebugController::ResetCallStack()
{
	CallStack.Reset();
}

FString FAvidScriptDebugController::FormatCallStack() const
{
	FString Out;
	for (int32 i = CallStack.Num() - 1; i >= 0; --i)
	{
		const FAvidScriptDebugStackFrame& F = CallStack[i];
		Out += FString::Printf(TEXT("  at %s (%s:%d:%d)\n"), *F.MethodName, *F.File, F.Line, F.Column);
	}
	return Out;
}
