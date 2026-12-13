using System.Diagnostics;
using System.Text.Json;

namespace AvidScript2.Compiler.Tests;

public static class NodeV8Runner
{
    public static Dictionary<string, double> RunExports(byte[] wasmBytes, (string Name, int[] Args)[] calls)
    {
        string tmpDir = Path.Combine(Path.GetTempPath(), "avidscript2_v8_" + Guid.NewGuid().ToString("N")[..8]);
        Directory.CreateDirectory(tmpDir);
        try
        {
            string wasmPath = Path.Combine(tmpDir, "mod.wasm");
            File.WriteAllBytes(wasmPath, wasmBytes);
            string callsJson = JsonSerializer.Serialize(calls.Select(c => new { name = c.Name, args = c.Args }));
            string js = """
                const fs = require('fs');
                const bytes = fs.readFileSync(process.argv[2]);
                const calls = JSON.parse(process.argv[3]);
                const mod = new WebAssembly.Module(bytes);
                const inst = new WebAssembly.Instance(mod);
                const out = {};
                for (const c of calls) {
                    const key = c.args.length ? `${c.name}(${c.args.join(',')})` : c.name;
                    out[key] = Number(inst.exports[c.name](...c.args));
                }
                console.log(JSON.stringify(out));
                """;
            string jsPath = Path.Combine(tmpDir, "run.js");
            File.WriteAllText(jsPath, js);

            var psi = new ProcessStartInfo("node", $"\"{jsPath}\" \"{wasmPath}\" \"{callsJson.Replace("\"", "\\\"")}\"")
            {
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false
            };
            using var proc = Process.Start(psi)!;
            string stdout = proc.StandardOutput.ReadToEnd();
            string stderr = proc.StandardError.ReadToEnd();
            proc.WaitForExit();
            if (proc.ExitCode != 0)
                throw new InvalidOperationException($"Node V8 failed (exit {proc.ExitCode}): {stderr}\n{stdout}");

            return JsonSerializer.Deserialize<Dictionary<string, double>>(stdout.Trim())!;
        }
        finally
        {
            try { Directory.Delete(tmpDir, recursive: true); } catch { }
        }
    }
}
