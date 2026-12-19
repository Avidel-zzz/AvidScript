using System.Diagnostics;
using System.Text;
using System.Text.Json.Serialization;
using AvidScript2.Compiler.Analysis;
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
    [property: JsonPropertyName("replicated_using")] string? ReplicatedUsing,
    [property: JsonPropertyName("replicated")] bool Replicated = false);

public sealed record DynamicUeParameterMetadata(
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("type")] string Type);

public sealed record DynamicUeFunctionMetadata(
    [property: JsonPropertyName("name")] string Name,
    [property: JsonPropertyName("export_name")] string ExportName,
    [property: JsonPropertyName("return_type")] string ReturnType,
    [property: JsonPropertyName("parameters")] IReadOnlyList<DynamicUeParameterMetadata> Parameters,
    [property: JsonPropertyName("is_static")] bool IsStatic,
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
    [property: JsonPropertyName("has_begin_play")] bool HasBeginPlay,
    [property: JsonPropertyName("has_tick")] bool HasTick,
    [property: JsonPropertyName("has_end_play")] bool HasEndPlay,
    [property: JsonPropertyName("properties")] IReadOnlyList<DynamicUePropertyMetadata> Properties,
    [property: JsonPropertyName("functions")] IReadOnlyList<DynamicUeFunctionMetadata> Functions);

public sealed class CilEmitResult
{
    public bool Success { get; init; }
    public byte[]? PeBytes { get; init; }
    public byte[]? PdbBytes { get; init; }
    public IReadOnlyList<CompilerDiagnostic> Diagnostics { get; init; } = Array.Empty<CompilerDiagnostic>();
    public IReadOnlyList<DynamicUeClassMetadata> DynamicUeClasses { get; init; } = Array.Empty<DynamicUeClassMetadata>();
    public double RoslynMs { get; init; }
}

/// <summary>
/// Compiles standard C# source directly to an in-memory ECMA-335 PE/CIL stream using bundled Roslyn.
/// Keeps the parsed CoreLib tree cached and automatically synthesizes instance dispatch/property-sync
/// glue for [UClass] types so gameplay C# needs zero [AvidExport] or manual marshaling boilerplate.
/// </summary>
public sealed class RoslynCilEmitter
{
    private static readonly CSharpParseOptions ParseOptions =
        CSharpParseOptions.Default.WithLanguageVersion(LanguageVersion.CSharp12);

    private static readonly SyntaxTree CachedCoreLibTree =
        CSharpSyntaxTree.ParseText(AvidCoreLibSource.Source, ParseOptions, path: "AvidCoreLib.cs", encoding: Encoding.UTF8);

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

    private sealed record SynthesizedClassInfo(
        INamedTypeSymbol Symbol,
        DynamicUeClassMetadata Metadata,
        List<(int Index, IPropertySymbol Symbol, string NormType)> SyncedProps,
        List<(IMethodSymbol Symbol, DynamicUeFunctionMetadata Meta)> InstanceFuncs);

    public CilEmitResult Emit(IReadOnlyDictionary<string, string> userSources, string moduleName = "AvidScript2.Module", bool enableDebug = false)
    {
        var sw = Stopwatch.StartNew();
        var userTrees = new List<SyntaxTree>(userSources.Count);
        foreach (var kv in userSources.OrderBy(k => k.Key, StringComparer.Ordinal))
        {
            userTrees.Add(CSharpSyntaxTree.ParseText(kv.Value, ParseOptions, path: kv.Key, encoding: Encoding.UTF8));
        }

        // Incremental clone from BaseCoreCompilation reuses CoreLib binding!
        var compilation = BaseCoreCompilation
            .WithAssemblyName(moduleName)
            .AddSyntaxTrees(userTrees);
        if (enableDebug)
        {
            compilation = compilation.WithOptions(compilation.Options.WithOptimizationLevel(OptimizationLevel.Debug));
        }

        // Run built-in Roslyn UE 5.8 semantic analyzer (AVID001-AVID006)
        var ueDiagnostics = UeSemanticAnalyzer.Analyze(compilation);
        if (ueDiagnostics.Any(d => d.Severity == "Error"))
        {
            sw.Stop();
            return new CilEmitResult
            {
                Success = false,
                PeBytes = null,
                Diagnostics = ueDiagnostics,
                DynamicUeClasses = Array.Empty<DynamicUeClassMetadata>(),
                RoslynMs = sw.Elapsed.TotalMilliseconds
            };
        }

        var (ueClasses, synthClasses) = ExtractUeClasses(compilation);
        string? glueSource = BuildDynamicGlueSource(synthClasses);
        if (glueSource != null)
        {
            compilation = compilation.AddSyntaxTrees(
                CSharpSyntaxTree.ParseText(glueSource, ParseOptions, path: "AvidScript2.DynamicGlue.g.cs", encoding: Encoding.UTF8));
        }

        using var peStream = new MemoryStream(capacity: 32 * 1024);
        using var pdbStream = enableDebug ? new MemoryStream(capacity: 16 * 1024) : null;
        EmitResult emitResult = enableDebug
            ? compilation.Emit(peStream, pdbStream, options: new EmitOptions(debugInformationFormat: DebugInformationFormat.PortablePdb, runtimeMetadataVersion: "v4.0.30319"))
            : compilation.Emit(peStream, options: new EmitOptions(runtimeMetadataVersion: "v4.0.30319"));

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

        sw.Stop();
        return new CilEmitResult
        {
            Success = emitResult.Success,
            PeBytes = emitResult.Success ? peStream.ToArray() : null,
            PdbBytes = emitResult.Success && pdbStream != null ? pdbStream.ToArray() : null,
            Diagnostics = diagnostics,
            DynamicUeClasses = emitResult.Success ? ueClasses : Array.Empty<DynamicUeClassMetadata>(),
            RoslynMs = sw.Elapsed.TotalMilliseconds
        };
    }

    private static (IReadOnlyList<DynamicUeClassMetadata>, List<SynthesizedClassInfo>) ExtractUeClasses(CSharpCompilation compilation)
    {
        var list = new List<DynamicUeClassMetadata>();
        var synth = new List<SynthesizedClassInfo>();
        CollectTypes(compilation.Assembly.GlobalNamespace, list, synth);
        return (list, synth);
    }

    private static void CollectTypes(INamespaceSymbol ns, List<DynamicUeClassMetadata> output, List<SynthesizedClassInfo> synth)
    {
        foreach (var member in ns.GetMembers())
        {
            if (member is INamespaceSymbol childNs)
            {
                CollectTypes(childNs, output, synth);
            }
            else if (member is INamedTypeSymbol typeSymbol)
            {
                var uclassAttr = FindAttribute(typeSymbol, "AvidScript.UClassAttribute");
                if (uclassAttr != null)
                {
                    var props = new List<DynamicUePropertyMetadata>();
                    var syncedProps = new List<(int Index, IPropertySymbol Symbol, string NormType)>();
                    var funcs = new List<DynamicUeFunctionMetadata>();
                    var instanceFuncs = new List<(IMethodSymbol Symbol, DynamicUeFunctionMetadata Meta)>();

                    bool hasBeginPlay = false;
                    bool hasTick = false;
                    bool hasEndPlay = false;

                    foreach (var m in typeSymbol.GetMembers())
                    {
                        if (m is IMethodSymbol lcMethod && lcMethod.MethodKind == MethodKind.Ordinary && !lcMethod.IsStatic)
                        {
                            if (lcMethod.Name == "BeginPlay" && lcMethod.Parameters.Length == 0) hasBeginPlay = true;
                            else if (lcMethod.Name == "Tick" && lcMethod.Parameters.Length == 1) hasTick = true;
                            else if (lcMethod.Name == "EndPlay" && lcMethod.Parameters.Length == 0) hasEndPlay = true;
                        }
                        if (m is IPropertySymbol prop)
                        {
                            var uprop = FindAttribute(prop, "AvidScript.UPropertyAttribute");
                            if (uprop != null)
                            {
                                string dispType = NormalizeUeTypeName(prop.Type);
                                string? replicatedUsing = GetStringNamedArg(uprop, "ReplicatedUsing");
                                bool replicated = GetBoolNamedArg(uprop, "Replicated") || !string.IsNullOrWhiteSpace(replicatedUsing);
                                int propIndex = props.Count;
                                props.Add(new DynamicUePropertyMetadata(
                                    Name: prop.Name,
                                    Type: dispType,
                                    EditAnywhere: GetBoolNamedArg(uprop, "EditAnywhere"),
                                    BlueprintReadWrite: GetBoolNamedArg(uprop, "BlueprintReadWrite"),
                                    BlueprintReadOnly: GetBoolNamedArg(uprop, "BlueprintReadOnly"),
                                    Category: GetStringNamedArg(uprop, "Category") ?? "AvidScript",
                                    ReplicatedUsing: replicatedUsing,
                                    Replicated: replicated));
                                if (prop.GetMethod?.DeclaredAccessibility == Accessibility.Public &&
                                    prop.SetMethod?.DeclaredAccessibility == Accessibility.Public)
                                {
                                    syncedProps.Add((propIndex, prop, dispType));
                                }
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

                                var fMeta = new DynamicUeFunctionMetadata(
                                    Name: method.Name,
                                    ExportName: exportName,
                                    ReturnType: NormalizeUeTypeName(method.ReturnType),
                                    Parameters: method.Parameters
                                        .Select(p => new DynamicUeParameterMetadata(p.Name, NormalizeUeTypeName(p.Type)))
                                        .ToList(),
                                    IsStatic: method.IsStatic,
                                    BlueprintCallable: GetBoolNamedArg(ufunc, "BlueprintCallable"),
                                    BlueprintPure: GetBoolNamedArg(ufunc, "BlueprintPure"),
                                    BlueprintNativeEvent: GetBoolNamedArg(ufunc, "BlueprintNativeEvent"),
                                    ServerRpc: GetBoolNamedArg(ufunc, "Server"),
                                    ClientRpc: GetBoolNamedArg(ufunc, "Client"),
                                    MulticastRpc: GetBoolNamedArg(ufunc, "NetMulticast"),
                                    Reliable: GetBoolNamedArg(ufunc, "Reliable"),
                                    Category: GetStringNamedArg(ufunc, "Category") ?? "AvidScript");

                                funcs.Add(fMeta);
                                if (!method.IsStatic && exportAttr == null)
                                {
                                    instanceFuncs.Add((method, fMeta));
                                }
                            }
                        }
                    }

                    var classMeta = new DynamicUeClassMetadata(
                        Name: typeSymbol.Name,
                        BaseClass: typeSymbol.BaseType?.Name ?? "Object",
                        Blueprintable: GetBoolNamedArg(uclassAttr, "Blueprintable"),
                        BlueprintType: GetBoolNamedArg(uclassAttr, "BlueprintType"),
                        HasBeginPlay: hasBeginPlay,
                        HasTick: hasTick,
                        HasEndPlay: hasEndPlay,
                        Properties: props,
                        Functions: funcs);

                    output.Add(classMeta);
                    if (instanceFuncs.Count > 0 || hasBeginPlay || hasTick || hasEndPlay)
                    {
                        synth.Add(new SynthesizedClassInfo(typeSymbol, classMeta, syncedProps, instanceFuncs));
                    }
                }
            }
        }
    }

    private static string? BuildDynamicGlueSource(List<SynthesizedClassInfo> synthClasses)
    {
        if (synthClasses.Count == 0) return null;

        var sb = new StringBuilder(2048);
        sb.AppendLine("namespace AvidScript2.GeneratedGlue");
        sb.AppendLine("{");
        sb.AppendLine("    public static class __AvidGlueDispatch");
        sb.AppendLine("    {");

        for (int ci = 0; ci < synthClasses.Count; ci++)
        {
            var cls = synthClasses[ci];
            string fqType = cls.Symbol.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
            sb.AppendLine($"        private static System.Collections.Generic.List<long> _keys_{ci};");
            sb.AppendLine($"        private static System.Collections.Generic.List<{fqType}> _objs_{ci};");
            sb.AppendLine($"        private static {fqType} GetOrCreate_{ci}(long handle)");
            sb.AppendLine("        {");
            sb.AppendLine($"            if (_keys_{ci} == null) {{ _keys_{ci} = new System.Collections.Generic.List<long>(); _objs_{ci} = new System.Collections.Generic.List<{fqType}>(); }}");
            sb.AppendLine($"            int n = _keys_{ci}.Count;");
            sb.AppendLine("            for (int i = 0; i < n; i++)");
            sb.AppendLine("            {");
            sb.AppendLine($"                if (_keys_{ci}[i] == handle) {{ var existing = _objs_{ci}[i]; existing.NativeHandle = handle; return existing; }}");
            sb.AppendLine("            }");
            sb.AppendLine($"            var created = new {fqType}();");
            sb.AppendLine("            created.NativeHandle = handle;");
            sb.AppendLine($"            _keys_{ci}.Add(handle);");
            sb.AppendLine($"            _objs_{ci}.Add(created);");
            sb.AppendLine("            return created;");
            sb.AppendLine("        }");

            sb.AppendLine($"        private static void Unbind_{ci}(long handle)");
            sb.AppendLine("        {");
            sb.AppendLine($"            if (_keys_{ci} == null) return;");
            sb.AppendLine($"            int n = _keys_{ci}.Count;");
            sb.AppendLine("            for (int i = 0; i < n; i++)");
            sb.AppendLine("            {");
            sb.AppendLine($"                if (_keys_{ci}[i] == handle) {{ if (_objs_{ci}[i] is AvidScript.AvidActor __a) __a.__CancelDestroyToken(); _keys_{ci}[i] = 0; _objs_{ci}[i] = null; return; }}");
            sb.AppendLine("            }");
            sb.AppendLine("        }");

            foreach (var (mSym, fMeta) in cls.InstanceFuncs)
            {
                string wasmRetType = ToWasmGlueReturnType(fMeta.ReturnType);
                var paramDecls = new List<string> { "long __handle" };
                var callArgs = new List<string>();
                for (int pi = 0; pi < fMeta.Parameters.Count; pi++)
                {
                    var p = fMeta.Parameters[pi];
                    string pName = $"__p{pi}";
                    switch (p.Type)
                    {
                        case "int":
                        case "long":
                        case "float":
                        case "double":
                            paramDecls.Add($"{p.Type} {pName}");
                            callArgs.Add(pName);
                            break;
                        case "bool":
                            paramDecls.Add($"int {pName}");
                            callArgs.Add($"({pName} != 0)");
                            break;
                        case "FVector":
                            paramDecls.Add($"int {pName}_off");
                            callArgs.Add($"AvidScript.UeScratch.ReadVector({pName}_off)");
                            break;
                        case "FRotator":
                            paramDecls.Add($"int {pName}_off");
                            callArgs.Add($"AvidScript.UeScratch.ReadRotator({pName}_off)");
                            break;
                        case "string":
                            paramDecls.Add($"int {pName}_off");
                            callArgs.Add($"AvidScript.UeScratch.ReadStringUtf16({pName}_off + 4, AvidScript.UeScratch.ReadI32({pName}_off))");
                            break;
                        default:
                            paramDecls.Add($"long {pName}");
                            callArgs.Add(pName);
                            break;
                    }
                }

                sb.AppendLine($"        [AvidScript.AvidExport(\"{fMeta.ExportName}\")]");
                sb.AppendLine($"        public static {wasmRetType} __Dispatch_{ci}_{mSym.Name}({string.Join(", ", paramDecls)})");
                sb.AppendLine("        {");
                sb.AppendLine($"            var __self = GetOrCreate_{ci}(__handle);");

                // Pull authoritative UE UPROPERTY values before calling C# method
                foreach (var (propIdx, propSym, normType) in cls.SyncedProps)
                {
                    EmitPullProperty(sb, propIdx, propSym.Name, normType);
                }

                sb.AppendLine("            try");
                sb.AppendLine("            {");
                string invocation = $"__self.{mSym.Name}({string.Join(", ", callArgs)})";
                switch (fMeta.ReturnType)
                {
                    case "void":
                        sb.AppendLine($"                {invocation};");
                        break;
                    case "bool":
                        sb.AppendLine($"                return {invocation} ? 1 : 0;");
                        break;
                    case "string":
                        sb.AppendLine($"                string __r = {invocation};");
                        sb.AppendLine("                return AvidScript.UeScratch.WriteStringUtf16(AvidScript.UeScratch.OutboundReturnOffset, __r);");
                        break;
                    case "FVector":
                        sb.AppendLine($"                AvidScript.UeScratch.WriteVector(AvidScript.UeScratch.OutboundReturnOffset, {invocation});");
                        break;
                    case "FRotator":
                        sb.AppendLine($"                AvidScript.UeScratch.WriteRotator(AvidScript.UeScratch.OutboundReturnOffset, {invocation});");
                        break;
                    default:
                        sb.AppendLine($"                return {invocation};");
                        break;
                }
                sb.AppendLine("            }");
                sb.AppendLine("            finally");
                sb.AppendLine("            {");
                if (cls.SyncedProps.Count > 0)
                {
                    sb.AppendLine("                if (!__self.__AvidIsDestroyed)");
                    sb.AppendLine("                {");
                    foreach (var (propIdx, propSym, normType) in cls.SyncedProps)
                    {
                        EmitPushProperty(sb, propIdx, propSym.Name, normType);
                    }
                    sb.AppendLine("                }");
                }
                sb.AppendLine("            }");
                sb.AppendLine("        }");
            }

            // Lifecycle exports for AvidActor subclasses (BeginPlay / Tick / EndPlay + DestroyCancellationToken)
            if (cls.Metadata.HasBeginPlay)
            {
                sb.AppendLine($"        [AvidScript.AvidExport(\"{cls.Metadata.Name}___BeginPlay\")]");
                sb.AppendLine($"        public static void __Lifecycle_{ci}_BeginPlay(long __handle)");
                sb.AppendLine("        {");
                sb.AppendLine($"            var __self = GetOrCreate_{ci}(__handle);");
                foreach (var (propIdx, propSym, normType) in cls.SyncedProps) EmitPullProperty(sb, propIdx, propSym.Name, normType);
                sb.AppendLine("            try { __self.BeginPlay(); }");
                sb.AppendLine("            finally {");
                if (cls.SyncedProps.Count > 0)
                {
                    sb.AppendLine("                if (!__self.__AvidIsDestroyed) {");
                    foreach (var (propIdx, propSym, normType) in cls.SyncedProps) EmitPushProperty(sb, propIdx, propSym.Name, normType);
                    sb.AppendLine("                }");
                }
                sb.AppendLine("            }");
                sb.AppendLine("        }");
            }
            if (cls.Metadata.HasTick)
            {
                sb.AppendLine($"        [AvidScript.AvidExport(\"{cls.Metadata.Name}___Tick\")]");
                sb.AppendLine($"        public static void __Lifecycle_{ci}_Tick(long __handle, float __deltaSeconds)");
                sb.AppendLine("        {");
                sb.AppendLine($"            var __self = GetOrCreate_{ci}(__handle);");
                foreach (var (propIdx, propSym, normType) in cls.SyncedProps) EmitPullProperty(sb, propIdx, propSym.Name, normType);
                sb.AppendLine("            try { __self.Tick(__deltaSeconds); }");
                sb.AppendLine("            finally {");
                if (cls.SyncedProps.Count > 0)
                {
                    sb.AppendLine("                if (!__self.__AvidIsDestroyed) {");
                    foreach (var (propIdx, propSym, normType) in cls.SyncedProps) EmitPushProperty(sb, propIdx, propSym.Name, normType);
                    sb.AppendLine("                }");
                }
                sb.AppendLine("            }");
                sb.AppendLine("        }");
            }
            if (cls.Metadata.HasEndPlay)
            {
                sb.AppendLine($"        [AvidScript.AvidExport(\"{cls.Metadata.Name}___EndPlay\")]");
                sb.AppendLine($"        public static void __Lifecycle_{ci}_EndPlay(long __handle)");
                sb.AppendLine("        {");
                sb.AppendLine($"            var __self = GetOrCreate_{ci}(__handle);");
                sb.AppendLine("            __self.__CancelDestroyToken();");
                foreach (var (propIdx, propSym, normType) in cls.SyncedProps) EmitPullProperty(sb, propIdx, propSym.Name, normType);
                sb.AppendLine("            try { __self.EndPlay(); }");
                sb.AppendLine("            finally {");
                sb.AppendLine($"                Unbind_{ci}(__handle);");
                sb.AppendLine("            }");
                sb.AppendLine("        }");
            }
        }

        sb.AppendLine("        [AvidScript.AvidExport(\"__avid_unbind_actor\")]");
        sb.AppendLine("        public static void __AvidUnbindActor(long handle)");
        sb.AppendLine("        {");
        for (int ci = 0; ci < synthClasses.Count; ci++)
        {
            sb.AppendLine($"            Unbind_{ci}(handle);");
        }
        sb.AppendLine("        }");

        sb.AppendLine("        [AvidScript.AvidExport(\"__avid_pump_tick\")]");
        sb.AppendLine("        public static int __AvidPumpTick() => AvidScript.AvidScheduler.PumpTick();");
        sb.AppendLine("        [AvidScript.AvidExport(\"__avid_pump_frame\")]");
        sb.AppendLine("        public static int __AvidPumpFrame(float deltaSeconds) => AvidScript.AvidScheduler.PumpFrame(deltaSeconds);");

        sb.AppendLine("    }");
        sb.AppendLine("}");
        return sb.ToString();
    }

    private static void EmitPullProperty(StringBuilder sb, int propIdx, string propName, string normType)
    {
        switch (normType)
        {
            case "int": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.PropGetI32(__handle, {propIdx});"); break;
            case "long": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.PropGetI64(__handle, {propIdx});"); break;
            case "float": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.PropGetF32(__handle, {propIdx});"); break;
            case "double": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.PropGetF64(__handle, {propIdx});"); break;
            case "bool": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.PropGetBool(__handle, {propIdx}) != 0;"); break;
            case "string": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.ReadPropString(__handle, {propIdx});"); break;
            case "FVector": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.ReadPropVector(__handle, {propIdx});"); break;
            case "FRotator": sb.AppendLine($"            __self.{propName} = AvidScript.UeHost.ReadPropRotator(__handle, {propIdx});"); break;
        }
    }

    private static void EmitPushProperty(StringBuilder sb, int propIdx, string propName, string normType)
    {
        switch (normType)
        {
            case "int": sb.AppendLine($"                AvidScript.UeHost.PropSetI32(__handle, {propIdx}, __self.{propName});"); break;
            case "long": sb.AppendLine($"                AvidScript.UeHost.PropSetI64(__handle, {propIdx}, __self.{propName});"); break;
            case "float": sb.AppendLine($"                AvidScript.UeHost.PropSetF32(__handle, {propIdx}, __self.{propName});"); break;
            case "double": sb.AppendLine($"                AvidScript.UeHost.PropSetF64(__handle, {propIdx}, __self.{propName});"); break;
            case "bool": sb.AppendLine($"                AvidScript.UeHost.PropSetBool(__handle, {propIdx}, __self.{propName} ? 1 : 0);"); break;
            case "string": sb.AppendLine($"                AvidScript.UeHost.WritePropString(__handle, {propIdx}, __self.{propName});"); break;
            case "FVector": sb.AppendLine($"                AvidScript.UeHost.WritePropVector(__handle, {propIdx}, __self.{propName});"); break;
            case "FRotator": sb.AppendLine($"                AvidScript.UeHost.WritePropRotator(__handle, {propIdx}, __self.{propName});"); break;
        }
    }

    private static string ToWasmGlueReturnType(string normType) => normType switch
    {
        "void" => "void",
        "int" => "int",
        "long" => "long",
        "float" => "float",
        "double" => "double",
        "bool" => "int",
        "string" => "int",
        "FVector" => "void",
        "FRotator" => "void",
        _ => "long"
    };

    private static string NormalizeUeTypeName(ITypeSymbol type)
    {
        string s = type.ToDisplayString();
        return s switch
        {
            "AvidScript.FVector" => "FVector",
            "AvidScript.FRotator" => "FRotator",
            "AvidScript.FTransform" => "FTransform",
            "AvidScript.FHitResult" => "FHitResult",
            "AvidScript.FGameplayTag" => "FGameplayTag",
            "System.Collections.Generic.List<int>" => "TArray<int>",
            "System.Collections.Generic.List<string>" => "TArray<string>",
            "System.Collections.Generic.List<AvidScript.AvidActor>" => "TArray<AActor>",
            "System.Collections.Generic.List<AvidScript.AvidObject>" => "TArray<UObject>",
            _ => s
        };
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
