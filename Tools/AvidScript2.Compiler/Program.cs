using System.Text.Json;
using AvidScript2.Compiler.Daemon;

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

        if (args.Length >= 1 && args[0] == "daemon")
        {
            // Persistent line-delimited JSON stdin/stdout daemon (zero cold startup, <100ms incremental, pure in-memory IPC)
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
                    if (cmd == "compile_source")
                    {
                        string fileName = doc.RootElement.TryGetProperty("file_name", out var fnEl)
                            ? (fnEl.GetString() ?? "Script.cs")
                            : "Script.cs";
                        string source = doc.RootElement.GetProperty("source").GetString() ?? "";
                        var res = service.Compile(source, fileName);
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
        Console.WriteLine("  AvidScript2.Compiler daemon");
        return 0;
    }
}
