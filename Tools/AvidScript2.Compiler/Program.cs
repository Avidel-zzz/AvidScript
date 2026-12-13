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
            // Persistent line-delimited JSON stdin/stdout daemon (zero cold startup, <100ms incremental)
            string? line;
            while ((line = Console.ReadLine()) != null)
            {
                if (string.IsNullOrWhiteSpace(line)) continue;
                try
                {
                    using var doc = JsonDocument.Parse(line);
                    string cmd = doc.RootElement.GetProperty("cmd").GetString() ?? "";
                    if (cmd == "quit") break;
                    if (cmd == "compile")
                    {
                        string path = doc.RootElement.GetProperty("input").GetString()!;
                        string output = doc.RootElement.GetProperty("output").GetString()!;
                        var res = service.Compile(File.ReadAllText(path), Path.GetFileName(path));
                        if (res.Success && res.WasmBytes != null)
                        {
                            File.WriteAllBytes(output, res.WasmBytes);
                        }
                        Console.WriteLine(JsonSerializer.Serialize(res));
                    }
                }
                catch (Exception ex)
                {
                    Console.WriteLine(JsonSerializer.Serialize(new { success = false, error = ex.Message }));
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
