using System.Text.Json;
using AvidScript2.Compiler.Daemon;
using AvidScript2.Compiler.Dap;
using AvidScript2.Compiler.Mcp;
using AvidScript2.Compiler.MockUe;
using AvidScript2.Compiler.Wit;

namespace AvidScript2.Compiler;

public static class Program
{
    public static int Main(string[] args)
    {
        var service = new AvidScript2CompilerService();
        if (args.Length >= 2 && args[0] == "compile")
        {
            string inputCs = args[1];
            string outputWasm = args.Length >= 3 ? args[2] : Path.ChangeExtension(inputCs, ".wasm");
            string src = File.ReadAllText(inputCs);
            var res = service.Compile(src, Path.GetFileName(inputCs));
            if (res.Success && res.WasmBytes != null)
            {
                Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(outputWasm))!);
                File.WriteAllBytes(outputWasm, res.WasmBytes);
            }
            Console.WriteLine(JsonSerializer.Serialize(res, new JsonSerializerOptions { WriteIndented = true }));
            return res.Success ? 0 : 1;
        }

        if (args.Length >= 2 && args[0] == "check")
        {
            // Headless offline verification for AI Agents (zero UE Editor startup, <100ms!)
            var sources = new Dictionary<string, string>(StringComparer.Ordinal);
            for (int i = 1; i < args.Length; i++)
            {
                string p = args[i];
                if (Directory.Exists(p))
                {
                    foreach (string file in Directory.GetFiles(p, "*.cs", SearchOption.AllDirectories))
                    {
                        sources[Path.GetRelativePath(p, file).Replace('\\', '/')] = File.ReadAllText(file);
                    }
                }
                else if (File.Exists(p))
                {
                    sources[Path.GetFileName(p)] = File.ReadAllText(p);
                }
            }
            var res = service.Compile(sources);
            Console.WriteLine(JsonSerializer.Serialize(res, new JsonSerializerOptions { WriteIndented = true }));
            return res.Success ? 0 : 1;
        }

        if (args.Length >= 2 && args[0] == "emit-corelib")
        {
            string outPath = Path.GetFullPath(args[1]);
            Directory.CreateDirectory(Path.GetDirectoryName(outPath)!);
            File.WriteAllText(outPath, CoreLib.AvidCoreLibSource.Source);
            Console.WriteLine(JsonSerializer.Serialize(new { ok = true, path = outPath, bytes = CoreLib.AvidCoreLibSource.Source.Length }));
            return 0;
        }

        if (args.Length >= 1 && args[0] == "dap")
        {
            var dap = new AvidScriptDapServer(service);
            return dap.RunStdioLoop(Console.OpenStandardInput(), Console.OpenStandardOutput());
        }

        if (args.Length >= 2 && args[0] == "wit-gen")
        {
            string witText = File.ReadAllText(args[1]);
            var doc = WitBindingGenerator.Parse(witText);
            string csCode = WitBindingGenerator.GenerateCSharpBindings(doc);
            string rsCode = WitBindingGenerator.GenerateRustSkeleton(doc);
            if (args.Length >= 3)
            {
                string outCs = Path.GetFullPath(args[2]);
                Directory.CreateDirectory(Path.GetDirectoryName(outCs)!);
                File.WriteAllText(outCs, csCode);
            }
            Console.WriteLine(JsonSerializer.Serialize(new { ok = true, document = doc, csharp = csCode, rust = rsCode }, new JsonSerializerOptions { WriteIndented = true }));
            return 0;
        }

        if (args.Length >= 1 && args[0] == "mcp")
        {
            string ueUrl = "http://127.0.0.1:19847";
            for (int i = 1; i < args.Length - 1; i++)
            {
                if (args[i] == "--ue-url") ueUrl = args[i + 1];
            }
            var mcp = new AvidScriptMcpServer(service, ueUrl);
            return mcp.RunStdioLoop(Console.In, Console.Out);
        }

        if (args.Length >= 3 && args[0] == "mock-run")
        {
            string src = File.ReadAllText(args[1]);
            string exportName = args[2];
            string retKind = args.Length >= 4 ? args[3] : "f64";
            var runRes = MockUeRunner.CompileAndRun(service, src, exportName, retKind);
            Console.WriteLine(JsonSerializer.Serialize(runRes, new JsonSerializerOptions { WriteIndented = true }));
            return runRes.Ok ? 0 : 1;
        }

        if (args.Length >= 1 && args[0] == "daemon")
        {
            // Persistent line-delimited JSON stdin/stdout daemon (zero cold startup, <50ms warm incremental)
            string? line;
            while ((line = Console.ReadLine()) != null)
            {
                if (string.IsNullOrWhiteSpace(line)) continue;
                try
                {
                    using var doc = JsonDocument.Parse(line);
                    string cmd = doc.RootElement.GetProperty("cmd").GetString() ?? "";
                    if (cmd == "quit") break;
                    if (cmd == "ping")
                    {
                        Console.WriteLine("{\"ok\":true,\"version\":\"2.0\"}");
                        Console.Out.Flush();
                        continue;
                    }
                    if (cmd == "compile_source" || cmd == "compile_sources")
                    {
                        bool enableDebug = doc.RootElement.TryGetProperty("enable_debug", out var dbgEl) && dbgEl.ValueKind == JsonValueKind.True;
                        AvidScript2CompileResult res;
                        if (doc.RootElement.TryGetProperty("sources", out var sourcesEl) && sourcesEl.ValueKind == JsonValueKind.Object)
                        {
                            var map = new Dictionary<string, string>(StringComparer.Ordinal);
                            foreach (var prop in sourcesEl.EnumerateObject())
                            {
                                map[prop.Name] = prop.Value.GetString() ?? "";
                            }
                            res = service.Compile(map, enableDebug: enableDebug);
                        }
                        else
                        {
                            string fileName = doc.RootElement.TryGetProperty("file_name", out var fnEl)
                                ? (fnEl.GetString() ?? "Script.cs")
                                : "Script.cs";
                            string source = doc.RootElement.GetProperty("source").GetString() ?? "";
                            res = service.Compile(source, fileName, enableDebug: enableDebug);
                        }
                        var payload = new
                        {
                            success = res.Success,
                            wasm_base64 = res.Success && res.WasmBytes != null ? Convert.ToBase64String(res.WasmBytes) : "",
                            wasm_size_bytes = res.WasmSizeBytes,
                            wasm_sha256 = res.WasmSha256,
                            roslyn_ms = res.RoslynMs,
                            lower_ms = res.LowerMs,
                            total_ms = res.TotalMs,
                            defined_functions = res.DefinedFunctions,
                            gc_types = res.GcTypes,
                            exports = res.Exports,
                            dynamic_ue_classes = res.DynamicUeClasses,
                            diagnostics = res.Diagnostics
                        };
                        Console.WriteLine(JsonSerializer.Serialize(payload));
                        Console.Out.Flush();
                        continue;
                    }
                    if (cmd == "compile")
                    {
                        string path = doc.RootElement.GetProperty("input").GetString()!;
                        string output = doc.RootElement.GetProperty("output").GetString()!;
                        var res = service.Compile(File.ReadAllText(path), Path.GetFileName(path));
                        if (res.Success && res.WasmBytes != null)
                        {
                            Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(output))!);
                            File.WriteAllBytes(output, res.WasmBytes);
                        }
                        Console.WriteLine(JsonSerializer.Serialize(res));
                        Console.Out.Flush();
                        continue;
                    }
                    Console.WriteLine(JsonSerializer.Serialize(new { success = false, error = $"Unknown daemon command '{cmd}'" }));
                    Console.Out.Flush();
                }
                catch (Exception ex)
                {
                    Console.WriteLine(JsonSerializer.Serialize(new { success = false, error = ex.Message }));
                    Console.Out.Flush();
                }
            }
            return 0;
        }

        Console.WriteLine("AvidScript 2.0 CIL -> WasmGC + Wasm Exceptions Compiler");
        Console.WriteLine("Usage:");
        Console.WriteLine("  AvidScript2.Compiler compile <input.cs> [output.wasm]");
        Console.WriteLine("  AvidScript2.Compiler check <file_or_dir> [...]");
        Console.WriteLine("  AvidScript2.Compiler daemon");
        return 0;
    }
}
