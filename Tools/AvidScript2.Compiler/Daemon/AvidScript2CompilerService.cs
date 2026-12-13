using System.Diagnostics;
using System.Security.Cryptography;
using System.Text.Json.Serialization;
using AvidScript2.Compiler.Frontend;
using AvidScript2.Compiler.Metadata;
using AvidScript2.Compiler.Wasm;

namespace AvidScript2.Compiler.Daemon;

public sealed class AvidScript2CompileResult
{
    [JsonPropertyName("success")] public bool Success { get; init; }
    [JsonPropertyName("wasm_bytes")] [JsonIgnore] public byte[]? WasmBytes { get; init; }
    [JsonPropertyName("wasm_size_bytes")] public int WasmSizeBytes { get; init; }
    [JsonPropertyName("wasm_sha256")] public string WasmSha256 { get; init; } = "";
    [JsonPropertyName("roslyn_ms")] public double RoslynMs { get; init; }
    [JsonPropertyName("lower_ms")] public double LowerMs { get; init; }
    [JsonPropertyName("total_ms")] public double TotalMs { get; init; }
    [JsonPropertyName("defined_functions")] public int DefinedFunctions { get; init; }
    [JsonPropertyName("gc_types")] public int GcTypes { get; init; }
    [JsonPropertyName("exports")] public IReadOnlyList<string> Exports { get; init; } = Array.Empty<string>();
    [JsonPropertyName("dynamic_ue_classes")] public IReadOnlyList<DynamicUeClassMetadata> DynamicUeClasses { get; init; } = Array.Empty<DynamicUeClassMetadata>();
    [JsonPropertyName("diagnostics")] public IReadOnlyList<CompilerDiagnostic> Diagnostics { get; init; } = Array.Empty<CompilerDiagnostic>();
    [JsonIgnore] public PortablePdbDebugMap? DebugMap { get; init; }
}

/// <summary>
/// Pure in-memory AvidScript 2.0 compiler pipeline:
/// Standard C# Source -> Roslyn CIL PE (in-memory) -> WasmGC + Wasm Exceptions binary (in-memory).
/// Zero intermediate disk JSON, zero schema version explosion, sub-100ms warm incremental builds.
/// </summary>
public sealed class AvidScript2CompilerService
{
    private readonly RoslynCilEmitter _emitter = new();

    public AvidScript2CompileResult Compile(string sourceCode, string fileName = "Script.cs", string moduleName = "AvidScript2.Module", bool enableDebug = false)
        => Compile(new Dictionary<string, string> { [fileName] = sourceCode }, moduleName, enableDebug);

    public AvidScript2CompileResult Compile(IReadOnlyDictionary<string, string> sources, string moduleName = "AvidScript2.Module", bool enableDebug = false)
    {
        var totalSw = Stopwatch.StartNew();
        var cilResult = _emitter.Emit(sources, moduleName, enableDebug);
        if (!cilResult.Success || cilResult.PeBytes == null)
        {
            totalSw.Stop();
            return new AvidScript2CompileResult
            {
                Success = false,
                RoslynMs = cilResult.RoslynMs,
                TotalMs = totalSw.Elapsed.TotalMilliseconds,
                Diagnostics = cilResult.Diagnostics
            };
        }

        var lowerSw = Stopwatch.StartNew();
        using var asm = new CilAssemblyReader(cilResult.PeBytes);
        PortablePdbDebugMap? debugMap = enableDebug && cilResult.PdbBytes != null
            ? PortablePdbDebugMap.Parse(asm, cilResult.PdbBytes)
            : null;
        var plan = new WasmModulePlan(asm);
        plan.DiscoverFromExports(enableDebug: debugMap != null);
        var compiler = new WasmGcCompiler(plan, cilResult.DynamicUeClasses, debugMap);
        byte[] wasmBytes = compiler.CompileModule();
        lowerSw.Stop();
        totalSw.Stop();

        string sha = Convert.ToHexString(SHA256.HashData(wasmBytes)).ToLowerInvariant();
        var exports = plan.DefinedMethods
            .Where(m => m.ExportName != null)
            .Select(m => m.ExportName!)
            .ToList();

        return new AvidScript2CompileResult
        {
            Success = true,
            WasmBytes = wasmBytes,
            WasmSizeBytes = wasmBytes.Length,
            WasmSha256 = sha,
            RoslynMs = cilResult.RoslynMs,
            LowerMs = lowerSw.Elapsed.TotalMilliseconds,
            TotalMs = totalSw.Elapsed.TotalMilliseconds,
            DefinedFunctions = plan.DefinedMethods.Count,
            GcTypes = plan.RecTypeWriters.Count,
            Exports = exports,
            DynamicUeClasses = cilResult.DynamicUeClasses,
            Diagnostics = cilResult.Diagnostics,
            DebugMap = debugMap
        };
    }
}
