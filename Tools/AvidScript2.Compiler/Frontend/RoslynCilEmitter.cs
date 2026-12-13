using System.Diagnostics;
using System.Text.Json.Serialization;
using AvidScript2.Compiler.CoreLib;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.Emit;

namespace AvidScript2.Compiler.Frontend;

public sealed record CompilerDiagnostic(
    [property: JsonPropertyName("id")] string Id,
    [property: JsonPropertyName("severity")] string Severity,
    [property: JsonPropertyName("message")] string Message,
    [property: JsonPropertyName("file")] string File,
    [property: JsonPropertyName("line")] int Line,
    [property: JsonPropertyName("column")] int Column);

public sealed record DynamicUePropertyMetadata(
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("type")] string Type,
    [property: JsonPropertyName("edit_anywhere")] bool EditAnywhere,
    [property: JsonPropertyName("blueprint_read_write")] bool BlueprintReadWrite,
    [property: JsonPropertyName("blueprint_read_only")] bool BlueprintReadOnly,
    [property: JsonPropertyName("category")] string Category,
    [property: JsonPropertyName("replicated_using")] string? ReplicatedUsing);

public sealed record DynamicUeParameterMetadata(
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("type")] string Type);

public sealed record DynamicUeFunctionMetadata(
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("export_name")] string ExportName,
    [property: JsonPropertyName("return_type")] string ReturnType,
    [property: JsonPropertyName("parameters")] IReadOnlyList<DynamicUeParameterMetadata> Parameters,
    [property: JsonPropertyName("blueprint_callable")] bool BlueprintCallable,
    [property: JsonPropertyName("blueprint_pure")] bool BlueprintPure,
    [property: JsonPropertyName("blueprint_native_event")] bool BlueprintNativeEvent,
    [property: JsonPropertyName("server_rpc")] bool ServerRpc,
    [property: JsonPropertyName("client_rpc")] bool ClientRpc,
    [property: JsonPropertyName("multicast_rpc")] bool MulticastRpc,
    [property: JsonPropertyName("reliable")] bool Reliable,
    [property: JsonPropertyName("category")] string Category);

public sealed record DynamicUeClassMetadata(
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("base_class")] string BaseClass,
    [property: JsonPropertyName("blueprintable")] bool Blueprintable,
    [property: JsonPropertyName("blueprint_type")] bool BlueprintType,
    [property: JsonPropertyName("properties")] IReadOnlyList<DynamicUePropertyMetadata> Properties,
    [property: JsonPropertyName("functions")] IReadOnlyList<DynamicUeFunctionMetadata> Functions);

public sealed class CilEmitResult
{
    public bool Success { get; init; }
    public byte[]? PeBytes { get; init; }
    public IReadOnlyList<CompilerDiagnostic> Diagnostics { get; init; } = Array.Empty<CompilerDiagnostic>();
    public IReadOnlyList<DynamicUeClassMetadata> DynamicUeClasses { get; init; } = Array.Empty<DynamicUeClassMetadata>();
    public double RoslynMs { get; init; }
}

/// <summary>
/// Compiles standard C# source directly to an in-memory ECMA-335 PE/CIL stream using bundled Roslyn.
/// Keeps the parsed CoreLib tree cached so incremental warm compiles complete in milliseconds.
/// </summary>
public sealed class RoslynCilEmitter
{
    private static readonly CSharpParseOptions ParseOptions =
        CSharpParseOptions.Default.WithLanguageVersion(LanguageVersion.CSharp12);

    private static readonly SyntaxTree CachedCoreLibTree =
        CSharpSyntaxTree.ParseText(AvidCoreLibSource.Source, ParseOptions, path: "AvidCoreLib.cs");

    private static readonly CSharpCompilation BaseCoreCompilation = CSharpCompilation.Create(
        assemblyName: "AvidScript2.Module",
        syntaxTrees: new[] { CachedCoreLibTree },
        references: Array.Empty<MetadataReference>(),
        options: new CSharpCompilationOptions(
            OutputKind.DynamicallyLinkedLibrary,
            optimizationLevel: OptimizationLevel.Release,
            allowUnsafe: false,
            checkOverflow: false,
            deterministic: true,
            concurrentBuild: false));

    public CilEmitResult Emit(IReadOnlyDictionary<string, string> userSources, string moduleName = "AvidScript2.Module")
    {
        var sw = Stopwatch.StartNew();
        var userTrees = new List<SyntaxTree>(userSources.Count);
        foreach (var kv in userSources.OrderBy(k => k.Key, StringComparer.Ordinal))
        {
            userTrees.Add(CSharpSyntaxTree.ParseText(kv.Value, ParseOptions, path: kv.Key));
        }

        // Incremental clone from BaseCoreCompilation reuses CoreLib binding!
        var compilation = BaseCoreCompilation
            .WithAssemblyName(moduleName)
            .AddSyntaxTrees(userTrees);

        using var peStream = new MemoryStream(capacity: 32 * 1024);
        EmitResult emitResult = compilation.Emit(peStream);

        var diagnostics = emitResult.Diagnostics
            .Where(d => d.Severity >= DiagnosticSeverity.Warning && d.Id is not ("CS0626" or "CS0649" or "CS0169" or "CS0414" or "CS0660" or "CS0661" or "CS8618" or "CS8600" or "CS8601" or "CS8602" or "CS8603" or "CS8604" or "CS8625"))
            .Select(d =>
            {
                var span = d.Location.GetLineSpan();
                return new CompilerDiagnostic(
                    Id: d.Id,
                    Severity: d.Severity.ToString(),
                    Message: d.GetMessage(),
                    File: span.Path ?? "",
                    Line: span.StartLinePosition.Line + 1,
                    Column: span.StartLinePosition.Character + 1);
            })
            .ToList();

        var ueClasses = emitResult.Success
            ? ExtractUeClasses(compilation)
            : Array.Empty<DynamicUeClassMetadata>();

        sw.Stop();
        return new CilEmitResult
        {
            Success = emitResult.Success,
            PeBytes = emitResult.Success ? peStream.ToArray() : null,
            Diagnostics = diagnostics,
            DynamicUeClasses = ueClasses,
            RoslynMs = sw.Elapsed.TotalMilliseconds
        };
    }

    private static IReadOnlyList<DynamicUeClassMetadata> ExtractUeClasses(CSharpCompilation compilation)
    {
        var list = new List<DynamicUeClassMetadata>();
        CollectTypes(compilation.Assembly.GlobalNamespace, list);
        return list;
    }

    private static void CollectTypes(INamespaceSymbol ns, List<DynamicUeClassMetadata> output)
    {
        foreach (var member in ns.GetMembers())
        {
            if (member is INamespaceSymbol childNs)
            {
                CollectTypes(childNs, output);
            }
            else if (member is INamedTypeSymbol typeSymbol)
            {
                var uclassAttr = FindAttribute(typeSymbol, "AvidScript.UClassAttribute");
                if (uclassAttr != null)
                {
                    var props = new List<DynamicUePropertyMetadata>();
                    var funcs = new List<DynamicUeFunctionMetadata>();

                    foreach (var m in typeSymbol.GetMembers())
                    {
                        if (m is IPropertySymbol prop)
                        {
                            var uprop = FindAttribute(prop, "AvidScript.UPropertyAttribute");
                            if (uprop != null)
                            {
                                props.Add(new DynamicUePropertyMetadata(
                                    Name: prop.Name,
                                    Type: prop.Type.ToDisplayString(),
                                    EditAnywhere: GetBoolNamedArg(uprop, "EditAnywhere"),
                                    BlueprintReadWrite: GetBoolNamedArg(uprop, "BlueprintReadWrite"),
                                    BlueprintReadOnly: GetBoolNamedArg(uprop, "BlueprintReadOnly"),
                                    Category: GetStringNamedArg(uprop, "Category") ?? "AvidScript",
                                    ReplicatedUsing: GetStringNamedArg(uprop, "ReplicatedUsing")));
                            }
                        }
                        else if (m is IMethodSymbol method && method.MethodKind == MethodKind.Ordinary)
                        {
                            var ufunc = FindAttribute(method, "AvidScript.UFunctionAttribute");
                            if (ufunc != null)
                            {
                                var exportAttr = FindAttribute(method, "AvidScript.AvidExportAttribute");
                                string exportName = exportAttr?.ConstructorArguments.Length > 0
                                    ? exportAttr.ConstructorArguments[0].Value?.ToString() ?? $"{typeSymbol.Name}_{method.Name}"
                                    : $"{typeSymbol.Name}_{method.Name}";

                                funcs.Add(new DynamicUeFunctionMetadata(
                                    Name: method.Name,
                                    ExportName: exportName,
                                    ReturnType: method.ReturnType.ToDisplayString(),
                                    Parameters: method.Parameters
                                        .Select(p => new DynamicUeParameterMetadata(p.Name, p.Type.ToDisplayString()))
                                        .ToList(),
                                    BlueprintCallable: GetBoolNamedArg(ufunc, "BlueprintCallable"),
                                    BlueprintPure: GetBoolNamedArg(ufunc, "BlueprintPure"),
                                    BlueprintNativeEvent: GetBoolNamedArg(ufunc, "BlueprintNativeEvent"),
                                    ServerRpc: GetBoolNamedArg(ufunc, "Server"),
                                    ClientRpc: GetBoolNamedArg(ufunc, "Client"),
                                    MulticastRpc: GetBoolNamedArg(ufunc, "NetMulticast"),
                                    Reliable: GetBoolNamedArg(ufunc, "Reliable"),
                                    Category: GetStringNamedArg(ufunc, "Category") ?? "AvidScript"));
                            }
                        }
                    }

                    output.Add(new DynamicUeClassMetadata(
                        Name: typeSymbol.Name,
                        BaseClass: typeSymbol.BaseType?.Name ?? "Object",
                        Blueprintable: GetBoolNamedArg(uclassAttr, "Blueprintable"),
                        BlueprintType: GetBoolNamedArg(uclassAttr, "BlueprintType"),
                        Properties: props,
                        Functions: funcs));
                }
            }
        }
    }

    private static AttributeData? FindAttribute(ISymbol symbol, string fullMetadataName)
    {
        foreach (var attr in symbol.GetAttributes())
        {
            if (attr.AttributeClass?.ToDisplayString() == fullMetadataName)
                return attr;
        }
        return null;
    }

    private static bool GetBoolNamedArg(AttributeData attr, string name)
    {
        foreach (var kv in attr.NamedArguments)
        {
            if (kv.Key == name && kv.Value.Value is bool b)
                return b;
        }
        return false;
    }

    private static string? GetStringNamedArg(AttributeData attr, string name)
    {
        foreach (var kv in attr.NamedArguments)
        {
            if (kv.Key == name && kv.Value.Value is string s)
                return s;
        }
        return null;
    }
}
