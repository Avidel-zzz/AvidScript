using AvidScript2.Compiler.Frontend;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;

namespace AvidScript2.Compiler.Analysis;

/// <summary>
/// Built-in Roslyn UE 5.8 semantic analyzer for AvidScript 2.0.
/// Catches Unreal reflection, replication, RPC, and [UClass]/[UProperty]/[UFunction] authoring bugs
/// at compile time with structured AVID001-AVID006 diagnostics (file, line, column, actionable message).
/// </summary>
public static class UeSemanticAnalyzer
{
    private static readonly HashSet<string> SupportedUePropertyTypes = new(StringComparer.Ordinal)
    {
        "int", "long", "float", "double", "bool", "string",
        "System.Int32", "System.Int64", "System.Single", "System.Double", "System.Boolean", "System.String",
        "AvidScript.FVector", "AvidScript.FRotator", "AvidScript.FTransform",
        "AvidScript.FHitResult", "AvidScript.FGameplayTag",
        "AvidScript.AvidActor", "AvidScript.AvidObject", "AvidScript.AvidActorComponent",
        "System.Collections.Generic.List<int>",
        "System.Collections.Generic.List<string>",
        "System.Collections.Generic.List<AvidScript.AvidActor>",
        "System.Collections.Generic.List<AvidScript.AvidObject>",
    };

    public static List<CompilerDiagnostic> Analyze(CSharpCompilation compilation)
    {
        var diagnostics = new List<CompilerDiagnostic>();
        WalkNamespace(compilation.Assembly.GlobalNamespace, diagnostics);
        return diagnostics;
    }

    private static void WalkNamespace(INamespaceSymbol ns, List<CompilerDiagnostic> diagnostics)
    {
        foreach (var member in ns.GetMembers())
        {
            if (member is INamespaceSymbol childNs)
            {
                WalkNamespace(childNs, diagnostics);
            }
            else if (member is INamedTypeSymbol typeSym)
            {
                AnalyzeType(typeSym, diagnostics);
            }
        }
    }

    private static void AnalyzeType(INamedTypeSymbol typeSym, List<CompilerDiagnostic> diagnostics)
    {
        var uclassAttr = FindAttr(typeSym, "AvidScript.UClassAttribute");
        if (uclassAttr == null) return;

        // AVID002: [UClass] cannot be static or generic
        if (typeSym.IsStatic || typeSym.IsGenericType)
        {
            AddError(diagnostics, "AVID002",
                $"[UClass] '{typeSym.Name}' cannot be static or generic (unsupported by Unreal Engine UClass reflection).",
                typeSym);
        }

        // AVID001: [UClass] must inherit from AvidObject / AvidActor / AvidActorComponent or another [UClass]
        if (!InheritsFromUeBase(typeSym))
        {
            AddError(diagnostics, "AVID001",
                $"[UClass] '{typeSym.Name}' must inherit from AvidActor, AvidActorComponent, AvidObject, or another [UClass].",
                typeSym);
        }

        var methodNames = new HashSet<string>(
            typeSym.GetMembers().OfType<IMethodSymbol>().Where(m => m.MethodKind == MethodKind.Ordinary).Select(m => m.Name),
            StringComparer.Ordinal);

        foreach (var m in typeSym.GetMembers())
        {
            if (m is IPropertySymbol prop)
            {
                var uprop = FindAttr(prop, "AvidScript.UPropertyAttribute");
                if (uprop == null) continue;

                // AVID006: Supported UE property type check
                string dispType = prop.Type.ToDisplayString();
                if (!SupportedUePropertyTypes.Contains(dispType) && !InheritsFromUeBase(prop.Type as INamedTypeSymbol))
                {
                    AddError(diagnostics, "AVID006",
                        $"[UProperty] '{typeSym.Name}.{prop.Name}' has unsupported UE reflection type '{dispType}'.",
                        prop);
                }

                // AVID003: ReplicatedUsing callback must exist on class
                string? repFunc = GetStringNamedArg(uprop, "ReplicatedUsing");
                if (!string.IsNullOrWhiteSpace(repFunc) && !methodNames.Contains(repFunc))
                {
                    AddError(diagnostics, "AVID003",
                        $"[UProperty] '{typeSym.Name}.{prop.Name}' declares ReplicatedUsing=\"{repFunc}\", but no method '{repFunc}' exists on '{typeSym.Name}'.",
                        prop);
                }
            }
            else if (m is IMethodSymbol method && method.MethodKind == MethodKind.Ordinary)
            {
                var ufunc = FindAttr(method, "AvidScript.UFunctionAttribute");
                if (ufunc == null) continue;

                bool isRpc = GetBoolNamedArg(ufunc, "Server")
                    || GetBoolNamedArg(ufunc, "Client")
                    || GetBoolNamedArg(ufunc, "NetMulticast");
                bool isPure = GetBoolNamedArg(ufunc, "BlueprintPure");

                // AVID004: UE RPCs must return void
                if (isRpc && method.ReturnType.SpecialType != SpecialType.System_Void)
                {
                    AddError(diagnostics, "AVID004",
                        $"[UFunction] RPC '{typeSym.Name}.{method.Name}' must return void (found '{method.ReturnType.ToDisplayString()}').",
                        method);
                }

                // AVID005: BlueprintPure functions cannot return void
                if (isPure && method.ReturnType.SpecialType == SpecialType.System_Void)
                {
                    AddError(diagnostics, "AVID005",
                        $"[UFunction(BlueprintPure = true)] '{typeSym.Name}.{method.Name}' must return a non-void value.",
                        method);
                }
            }
        }
    }

    private static bool InheritsFromUeBase(INamedTypeSymbol? sym)
    {
        var cur = sym?.BaseType;
        while (cur != null)
        {
            string full = cur.ToDisplayString();
            if (full is "AvidScript.AvidActor" or "AvidScript.AvidActorComponent" or "AvidScript.AvidObject")
                return true;
            if (FindAttr(cur, "AvidScript.UClassAttribute") != null)
                return true;
            cur = cur.BaseType;
        }
        return false;
    }

    private static void AddError(List<CompilerDiagnostic> list, string id, string msg, ISymbol sym)
    {
        var loc = sym.Locations.FirstOrDefault();
        var span = loc != null ? loc.GetLineSpan() : default;
        list.Add(new CompilerDiagnostic(
            Id: id,
            Severity: "Error",
            Message: msg,
            File: span.Path ?? "",
            Line: span.StartLinePosition.Line + 1,
            Column: span.StartLinePosition.Character + 1));
    }

    private static AttributeData? FindAttr(ISymbol sym, string fullName)
    {
        foreach (var a in sym.GetAttributes())
        {
            if (a.AttributeClass?.ToDisplayString() == fullName) return a;
        }
        return null;
    }

    private static bool GetBoolNamedArg(AttributeData attr, string name)
    {
        foreach (var kv in attr.NamedArguments)
            if (kv.Key == name && kv.Value.Value is bool b) return b;
        return false;
    }

    private static string? GetStringNamedArg(AttributeData attr, string name)
    {
        foreach (var kv in attr.NamedArguments)
            if (kv.Key == name && kv.Value.Value is string s) return s;
        return null;
    }
}
