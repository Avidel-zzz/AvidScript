#include "Reflection/AvidScriptReflectionGenerator.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/HitResult.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace AvidScriptReflectGenInternal
{
	struct FCSharpTypeMapping
	{
		bool bSupported = false;
		FString CSharpType;
		FString Kind; // "i32", "i64", "f32", "f64", "bool", "str", "vec3", "rot3", "hit", "obj"
	};

	static FCSharpTypeMapping MapPropertyToCSharp(const FProperty* Prop, const TSet<UClass*>* GeneratedClasses = nullptr)
	{
		FCSharpTypeMapping M;
		if (Prop == nullptr) return M;

		if (CastField<FIntProperty>(Prop) != nullptr) { M.bSupported = true; M.CSharpType = TEXT("int"); M.Kind = TEXT("i32"); return M; }
		if (CastField<FInt64Property>(Prop) != nullptr) { M.bSupported = true; M.CSharpType = TEXT("long"); M.Kind = TEXT("i64"); return M; }
		if (CastField<FFloatProperty>(Prop) != nullptr) { M.bSupported = true; M.CSharpType = TEXT("float"); M.Kind = TEXT("f32"); return M; }
		if (CastField<FDoubleProperty>(Prop) != nullptr) { M.bSupported = true; M.CSharpType = TEXT("double"); M.Kind = TEXT("f64"); return M; }
		if (CastField<FBoolProperty>(Prop) != nullptr) { M.bSupported = true; M.CSharpType = TEXT("bool"); M.Kind = TEXT("bool"); return M; }
		if (CastField<FByteProperty>(Prop) != nullptr || CastField<FEnumProperty>(Prop) != nullptr) { M.bSupported = true; M.CSharpType = TEXT("int"); M.Kind = TEXT("i32"); return M; }
		if (CastField<FStrProperty>(Prop) != nullptr || CastField<FNameProperty>(Prop) != nullptr || CastField<FTextProperty>(Prop) != nullptr)
		{
			M.bSupported = true; M.CSharpType = TEXT("string"); M.Kind = TEXT("str"); return M;
		}
		if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
		{
			M.bSupported = true;
			M.Kind = TEXT("obj");
			if (GeneratedClasses != nullptr && ObjProp->PropertyClass != nullptr && GeneratedClasses->Contains(ObjProp->PropertyClass))
			{
				M.CSharpType = FString(ObjProp->PropertyClass->GetPrefixCPP()) + ObjProp->PropertyClass->GetName();
			}
			else
			{
				M.CSharpType = TEXT("AvidScript.AvidObject");
			}
			return M;
		}
		if (const FStructProperty* SP = CastField<FStructProperty>(Prop))
		{
			if (SP->Struct == TBaseStructure<FVector>::Get()) { M.bSupported = true; M.CSharpType = TEXT("AvidScript.FVector"); M.Kind = TEXT("vec3"); return M; }
			if (SP->Struct == TBaseStructure<FRotator>::Get()) { M.bSupported = true; M.CSharpType = TEXT("AvidScript.FRotator"); M.Kind = TEXT("rot3"); return M; }
			if (SP->Struct == FHitResult::StaticStruct()) { M.bSupported = true; M.CSharpType = TEXT("AvidScript.FHitResult"); M.Kind = TEXT("hit"); return M; }
			if (SP->Struct != nullptr && SP->Struct->GetFName() == TEXT("GameplayTag")) { M.bSupported = true; M.CSharpType = TEXT("string"); M.Kind = TEXT("str"); return M; }
		}
		return M;
	}

	static FString SanitizeCSharpIdent(const FString& Raw)
	{
		FString Out;
		Out.Reserve(Raw.Len() + 2);
		for (int32 i = 0; i < Raw.Len(); ++i)
		{
			const TCHAR C = Raw[i];
			if (FChar::IsAlnum(C) || C == TEXT('_'))
			{
				Out.AppendChar(C);
			}
		}
		if (Out.IsEmpty() || FChar::IsDigit(Out[0]))
		{
			Out = TEXT("_") + Out;
		}
		static const TSet<FString> Keywords = {
			TEXT("object"), TEXT("string"), TEXT("in"), TEXT("out"), TEXT("ref"), TEXT("params"),
			TEXT("base"), TEXT("event"), TEXT("class"), TEXT("struct"), TEXT("default"), TEXT("new"),
			TEXT("lock"), TEXT("fixed"), TEXT("operator"), TEXT("override"), TEXT("checked"), TEXT("unchecked")
		};
		if (Keywords.Contains(Out))
		{
			Out = TEXT("@") + Out;
		}
		return Out;
	}

	static UClass* ResolveClassByAnyName(const FString& Name)
	{
		if (UClass* Exact = FindFirstObject<UClass>(*Name, EFindFirstObjectOptions::NativeFirst))
		{
			return Exact;
		}
		if (Name.Len() > 1 && (Name[0] == TEXT('A') || Name[0] == TEXT('U')))
		{
			return FindFirstObject<UClass>(*Name.RightChop(1), EFindFirstObjectOptions::NativeFirst);
		}
		return nullptr;
	}

	static FString GetPrefixedUeClassName(const UClass* Cls)
	{
		return FString(Cls->GetPrefixCPP()) + Cls->GetName();
	}

	static TSharedPtr<FJsonObject> DescribeStructOrClass(const UStruct* Struct, bool bIsClass)
	{
		TSharedPtr<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("kind"), bIsClass ? TEXT("class") : TEXT("struct"));
		Obj->SetStringField(TEXT("name"), Struct->GetName());
		Obj->SetStringField(TEXT("cpp_name"), FString(Struct->GetPrefixCPP()) + Struct->GetName());
		if (const UStruct* Super = Struct->GetSuperStruct())
		{
			Obj->SetStringField(TEXT("super"), FString(Super->GetPrefixCPP()) + Super->GetName());
		}

		TArray<TSharedPtr<FJsonValue>> PropsArr;
		for (TFieldIterator<FProperty> It(Struct, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			const FProperty* Prop = *It;
			TSharedPtr<FJsonObject> PObj = MakeShared<FJsonObject>();
			PObj->SetStringField(TEXT("name"), Prop->GetName());
			PObj->SetStringField(TEXT("ue_type"), Prop->GetCPPType());
			const FCSharpTypeMapping M = MapPropertyToCSharp(Prop);
			if (M.bSupported)
			{
				PObj->SetStringField(TEXT("csharp_type"), M.CSharpType);
			}
			PObj->SetBoolField(TEXT("edit"), Prop->HasAnyPropertyFlags(CPF_Edit));
			PObj->SetBoolField(TEXT("blueprint_visible"), Prop->HasAnyPropertyFlags(CPF_BlueprintVisible));
			PObj->SetBoolField(TEXT("replicated"), Prop->HasAnyPropertyFlags(CPF_Net));
			PropsArr.Add(MakeShared<FJsonValueObject>(PObj));
		}
		Obj->SetArrayField(TEXT("properties"), PropsArr);

		if (bIsClass)
		{
			const UClass* Cls = Cast<UClass>(Struct);
			TArray<TSharedPtr<FJsonValue>> FuncsArr;
			for (TFieldIterator<UFunction> It(Cls, EFieldIteratorFlags::ExcludeSuper); It; ++It)
			{
				const UFunction* Func = *It;
				if (!Func->HasAnyFunctionFlags(FUNC_Public)) continue;
				TSharedPtr<FJsonObject> FObj = MakeShared<FJsonObject>();
				FObj->SetStringField(TEXT("name"), Func->GetName());
				FObj->SetBoolField(TEXT("static"), Func->HasAnyFunctionFlags(FUNC_Static));
				FObj->SetBoolField(TEXT("blueprint_callable"), Func->HasAnyFunctionFlags(FUNC_BlueprintCallable));
				FString RetType = TEXT("void");
				TArray<TSharedPtr<FJsonValue>> ParmsArr;
				for (TFieldIterator<FProperty> PIt(Func); PIt && (PIt->PropertyFlags & CPF_Parm); ++PIt)
				{
					const FProperty* Parm = *PIt;
					if (Parm->HasAnyPropertyFlags(CPF_ReturnParm))
					{
						RetType = Parm->GetCPPType();
					}
					else
					{
						TSharedPtr<FJsonObject> ParamObj = MakeShared<FJsonObject>();
						ParamObj->SetStringField(TEXT("name"), Parm->GetName());
						ParamObj->SetStringField(TEXT("ue_type"), Parm->GetCPPType());
						ParamObj->SetBoolField(TEXT("out"), Parm->HasAnyPropertyFlags(CPF_OutParm) && !Parm->HasAnyPropertyFlags(CPF_ConstParm));
						ParmsArr.Add(MakeShared<FJsonValueObject>(ParamObj));
					}
				}
				FObj->SetStringField(TEXT("return_type"), RetType);
				FObj->SetArrayField(TEXT("parameters"), ParmsArr);
				FuncsArr.Add(MakeShared<FJsonValueObject>(FObj));
			}
			Obj->SetArrayField(TEXT("functions"), FuncsArr);
		}

		return Obj;
	}
}

FString FAvidScriptReflectionGenerator::QueryReflectionSchemaJson(const FString& Filter, int32 MaxResults)
{
	const FString Trimmed = Filter.TrimStartAndEnd();
	const int32 Cap = FMath::Clamp(MaxResults, 1, 128);

	TArray<TSharedPtr<FJsonValue>> Matches;

	// Exact matches first (UScriptStruct and UClass)
	auto MatchesFilter = [&Trimmed](const UStruct* S) -> bool
	{
		if (Trimmed.IsEmpty()) return true;
		const FString Name = S->GetName();
		const FString CppName = FString(S->GetPrefixCPP()) + Name;
		return Name.Contains(Trimmed, ESearchCase::IgnoreCase) || CppName.Contains(Trimmed, ESearchCase::IgnoreCase);
	};

	auto IsExactFilter = [&Trimmed](const UStruct* S) -> bool
	{
		const FString Name = S->GetName();
		const FString CppName = FString(S->GetPrefixCPP()) + Name;
		return Name.Equals(Trimmed, ESearchCase::IgnoreCase) || CppName.Equals(Trimmed, ESearchCase::IgnoreCase);
	};

	TArray<const UStruct*> ExactStructs;
	TArray<const UStruct*> PartialStructs;
	TArray<const UClass*> ExactClasses;
	TArray<const UClass*> PartialClasses;

	for (TObjectIterator<UScriptStruct> It; It; ++It)
	{
		const UScriptStruct* S = *It;
		if (!IsValid(S) || !MatchesFilter(S)) continue;
		if (IsExactFilter(S)) ExactStructs.Add(S);
		else if (PartialStructs.Num() < Cap) PartialStructs.Add(S);
	}

	for (TObjectIterator<UClass> It; It; ++It)
	{
		const UClass* C = *It;
		if (!IsValid(C) || C->HasAnyClassFlags(CLASS_Deprecated | CLASS_NewerVersionExists) || !MatchesFilter(C)) continue;
		if (IsExactFilter(C)) ExactClasses.Add(C);
		else if (PartialClasses.Num() < Cap) PartialClasses.Add(C);
	}

	for (const UClass* C : ExactClasses)
	{
		if (Matches.Num() >= Cap) break;
		Matches.Add(MakeShared<FJsonValueObject>(AvidScriptReflectGenInternal::DescribeStructOrClass(C, true)));
	}
	for (const UStruct* S : ExactStructs)
	{
		if (Matches.Num() >= Cap) break;
		Matches.Add(MakeShared<FJsonValueObject>(AvidScriptReflectGenInternal::DescribeStructOrClass(S, false)));
	}
	for (const UClass* C : PartialClasses)
	{
		if (Matches.Num() >= Cap) break;
		Matches.Add(MakeShared<FJsonValueObject>(AvidScriptReflectGenInternal::DescribeStructOrClass(C, true)));
	}
	for (const UStruct* S : PartialStructs)
	{
		if (Matches.Num() >= Cap) break;
		Matches.Add(MakeShared<FJsonValueObject>(AvidScriptReflectGenInternal::DescribeStructOrClass(S, false)));
	}

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetBoolField(TEXT("ok"), true);
	Root->SetStringField(TEXT("query"), Trimmed);
	Root->SetNumberField(TEXT("count"), Matches.Num());
	Root->SetArrayField(TEXT("types"), Matches);

	FString JsonOut;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&JsonOut);
	FJsonSerializer::Serialize(Root, Writer);
	return JsonOut;
}

bool FAvidScriptReflectionGenerator::GenerateCSharpStubsForClasses(
	TConstArrayView<FString> ClassNames,
	FString& OutCSharpSource,
	FString& OutError)
{
	OutCSharpSource.Reset();
	OutError.Reset();

	// Resolve requested classes + full super-class chain so C# inheritance matches UE 1:1
	TArray<UClass*> OrderedClasses;
	TSet<UClass*> Visited;
	TFunction<void(UClass*)> CollectWithSuper = [&](UClass* Cls)
	{
		if (Cls == nullptr || Visited.Contains(Cls)) return;
		if (UClass* Super = Cls->GetSuperClass())
		{
			CollectWithSuper(Super);
		}
		Visited.Add(Cls);
		OrderedClasses.Add(Cls);
	};

	for (const FString& RequestedName : ClassNames)
	{
		UClass* Cls = AvidScriptReflectGenInternal::ResolveClassByAnyName(RequestedName);
		if (Cls == nullptr)
		{
			OutError = FString::Printf(TEXT("UE UClass '%s' not found in live reflection registry."), *RequestedName);
			return false;
		}
		CollectWithSuper(Cls);
	}

	FString Src;
	Src.Reserve(16384);
	Src += TEXT("// Auto-generated by AvidScript 2.0 Full UE Reflection Generator (zero manual allowlist)\n");
	Src += TEXT("namespace AvidScript.Unreal\n{\n");

	TMap<const UClass*, TSet<FString>> ClassEmittedMethods;

	for (UClass* Cls : OrderedClasses)
	{
		const FString CSharpClassName = AvidScriptReflectGenInternal::GetPrefixedUeClassName(Cls);
		const UClass* Super = Cls->GetSuperClass();
		const FString BaseDecl = Super != nullptr
			? AvidScriptReflectGenInternal::GetPrefixedUeClassName(Super)
			: TEXT("AvidScript.AvidObject");

		Src += FString::Printf(TEXT("    public class %s : %s\n    {\n"), *CSharpClassName, *BaseDecl);
		Src += FString::Printf(TEXT("        public %s() { }\n"), *CSharpClassName);
		Src += FString::Printf(TEXT("        public %s(long handle) { NativeHandle = handle; }\n"), *CSharpClassName);

		TSet<FString> EmittedMethodNames;
		if (Super != nullptr)
		{
			if (const TSet<FString>* SuperMethods = ClassEmittedMethods.Find(Super))
			{
				EmittedMethodNames.Append(*SuperMethods);
			}
		}
		EmittedMethodNames.Add(TEXT("GetName"));
		EmittedMethodNames.Add(TEXT("Log"));
		EmittedMethodNames.Add(TEXT("ToString"));
		EmittedMethodNames.Add(TEXT("Equals"));
		EmittedMethodNames.Add(TEXT("GetHashCode"));

		for (TFieldIterator<UFunction> It(Cls, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			const UFunction* Func = *It;
			if (!Func->HasAnyFunctionFlags(FUNC_BlueprintCallable)) continue;
			if (Func->HasAnyFunctionFlags(FUNC_Delegate | FUNC_MulticastDelegate | FUNC_BlueprintEvent)) continue;

			const FString MethodName = AvidScriptReflectGenInternal::SanitizeCSharpIdent(Func->GetName());
			if (EmittedMethodNames.Contains(MethodName) || MethodName == CSharpClassName) continue;

			// Validate all params & return type are supported by UeReflect binary codec (no out-only non-return params for v1 stub)
			bool bAllSupported = true;
			AvidScriptReflectGenInternal::FCSharpTypeMapping RetMap;
			bool bHasReturn = false;
			TArray<TPair<FString, AvidScriptReflectGenInternal::FCSharpTypeMapping>> Params;

			for (TFieldIterator<FProperty> PIt(Func); PIt && (PIt->PropertyFlags & CPF_Parm); ++PIt)
			{
				const FProperty* Parm = *PIt;
				const auto Map = AvidScriptReflectGenInternal::MapPropertyToCSharp(Parm, &Visited);
				if (!Map.bSupported)
				{
					bAllSupported = false;
					break;
				}
				if (Parm->HasAnyPropertyFlags(CPF_ReturnParm))
				{
					bHasReturn = true;
					RetMap = Map;
				}
				else if (Parm->HasAnyPropertyFlags(CPF_OutParm) && !Parm->HasAnyPropertyFlags(CPF_ConstParm))
				{
					// Skip multi-out methods in compact stub emitter for now
					bAllSupported = false;
					break;
				}
				else
				{
					Params.Add(TPair<FString, AvidScriptReflectGenInternal::FCSharpTypeMapping>(
						AvidScriptReflectGenInternal::SanitizeCSharpIdent(Parm->GetName()), Map));
				}
			}

			if (!bAllSupported) continue;
			EmittedMethodNames.Add(MethodName);

			const bool bIsStatic = Func->HasAnyFunctionFlags(FUNC_Static);
			const FString TokenField = FString::Printf(TEXT("_tok_%s"), *MethodName);
			Src += FString::Printf(TEXT("        private static int %s;\n"), *TokenField);

			FString ParamDeclStr;
			for (int32 i = 0; i < Params.Num(); ++i)
			{
				if (i > 0) ParamDeclStr += TEXT(", ");
				ParamDeclStr += FString::Printf(TEXT("%s %s"), *Params[i].Value.CSharpType, *Params[i].Key);
			}

			const FString RetTypeStr = bHasReturn ? RetMap.CSharpType : TEXT("void");
			Src += FString::Printf(
				TEXT("        public %s%s %s(%s)\n        {\n"),
				bIsStatic ? TEXT("static ") : TEXT(""),
				*RetTypeStr,
				*MethodName,
				*ParamDeclStr);

			Src += FString::Printf(
				TEXT("            if (%s == 0) %s = AvidScript.UeReflect.ResolveFunction(\"%s\", \"%s\");\n"),
				*TokenField, *TokenField, *Cls->GetName(), *Func->GetName());

			Src += TEXT("            int __off = AvidScript.UeReflect.ArgsOffset;\n");
			for (const auto& P : Params)
			{
				const FString& K = P.Value.Kind;
				if (K == TEXT("i32"))      Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteI32(__off, %s); __off += 4;\n"), *P.Key);
				else if (K == TEXT("i64")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteI64(__off, %s); __off += 8;\n"), *P.Key);
				else if (K == TEXT("f32")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteF32(__off, %s); __off += 4;\n"), *P.Key);
				else if (K == TEXT("f64")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteF64(__off, %s); __off += 8;\n"), *P.Key);
				else if (K == TEXT("bool")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteI32(__off, %s ? 1 : 0); __off += 4;\n"), *P.Key);
				else if (K == TEXT("str")) Src += FString::Printf(TEXT("            __off += AvidScript.UeReflect.WriteLenPrefixedString(__off, %s);\n"), *P.Key);
				else if (K == TEXT("vec3")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteVector(__off, %s); __off += 24;\n"), *P.Key);
				else if (K == TEXT("rot3")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteRotator(__off, %s); __off += 24;\n"), *P.Key);
				else if (K == TEXT("hit")) Src += FString::Printf(TEXT("            __off += AvidScript.UeReflect.WriteHitResult(__off, %s);\n"), *P.Key);
				else if (K == TEXT("obj")) Src += FString::Printf(TEXT("            AvidScript.UeScratch.WriteI64(__off, %s != null ? %s.NativeHandle : 0L); __off += 8;\n"), *P.Key, *P.Key);
			}

			Src += FString::Printf(
				TEXT("            AvidScript.UeHost.ReflectInvoke(%s, %s, AvidScript.UeReflect.ArgsOffset, AvidScript.UeReflect.OutOffset);\n"),
				bIsStatic ? TEXT("0L") : TEXT("NativeHandle"),
				*TokenField);

			if (bHasReturn)
			{
				const FString& K = RetMap.Kind;
				if (K == TEXT("i32"))      Src += TEXT("            return AvidScript.UeScratch.ReadI32(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("i64")) Src += TEXT("            return AvidScript.UeScratch.ReadI64(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("f32")) Src += TEXT("            return AvidScript.UeScratch.ReadF32(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("f64")) Src += TEXT("            return AvidScript.UeScratch.ReadF64(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("bool")) Src += TEXT("            return AvidScript.UeScratch.ReadI32(AvidScript.UeReflect.OutOffset) != 0;\n");
				else if (K == TEXT("str")) Src += TEXT("            int __n; return AvidScript.UeReflect.ReadLenPrefixedString(AvidScript.UeReflect.OutOffset, out __n);\n");
				else if (K == TEXT("vec3")) Src += TEXT("            return AvidScript.UeScratch.ReadVector(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("rot3")) Src += TEXT("            return AvidScript.UeScratch.ReadRotator(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("hit")) Src += TEXT("            return AvidScript.UeReflect.ReadHitResult(AvidScript.UeReflect.OutOffset);\n");
				else if (K == TEXT("obj")) Src += FString::Printf(TEXT("            long __objH = AvidScript.UeScratch.ReadI64(AvidScript.UeReflect.OutOffset); return __objH == 0L ? null : new %s(__objH);\n"), *RetMap.CSharpType);
			}

			Src += TEXT("        }\n");
		}

		ClassEmittedMethods.Add(Cls, MoveTemp(EmittedMethodNames));
		Src += TEXT("    }\n\n");
	}

	Src += TEXT("}\n");
	OutCSharpSource = MoveTemp(Src);
	return true;
}
