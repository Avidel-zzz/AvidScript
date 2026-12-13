using System.Net.Http;
using System.Text;
using System.Text.Json;
using AvidScript2.Compiler.Daemon;
using AvidScript2.Compiler.MockUe;
using AvidScript2.Compiler.Wit;

namespace AvidScript2.Compiler.Mcp;

/// <summary>
/// Standard Model Context Protocol (MCP 2024-11-05) JSON-RPC 2.0 stdio server for AvidScript 2.0.
/// Exposes zero-Editor offline checks/Mock-UE runs AND bridges live UE 5.8 Editor tools
/// (ue_reflect_query, generate_stubs, script_reload, pie_eval_probe, runtime_inspect) over loopback HTTP.
/// </summary>
public sealed class AvidScriptMcpServer
{
    private readonly AvidScript2CompilerService _compiler;
    private readonly string _ueBridgeUrl;
    private readonly HttpClient _http;

    public AvidScriptMcpServer(AvidScript2CompilerService compiler, string ueBridgeUrl = "http://127.0.0.1:19847")
    {
        _compiler = compiler;
        _ueBridgeUrl = ueBridgeUrl.TrimEnd('/');
        _http = new HttpClient { Timeout = TimeSpan.FromSeconds(15) };
    }

    public int RunStdioLoop(TextReader input, TextWriter output)
    {
        string? line;
        while ((line = input.ReadLine()) != null)
        {
            if (string.IsNullOrWhiteSpace(line)) continue;
            string? reply = HandleJsonRpcLine(line);
            if (reply != null)
            {
                output.WriteLine(reply);
                output.Flush();
            }
        }
        return 0;
    }

    public string? HandleJsonRpcLine(string requestLine)
    {
        using var doc = JsonDocument.Parse(requestLine);
        var root = doc.RootElement;
        string method = root.TryGetProperty("method", out var mEl) ? (mEl.GetString() ?? "") : "";
        bool hasId = root.TryGetProperty("id", out var idEl);
        object? idObj = hasId ? ExtractId(idEl) : null;

        // Notifications (no id) require no response
        if (!hasId && method.StartsWith("notifications/", StringComparison.Ordinal))
        {
            return null;
        }

        try
        {
            if (method == "initialize")
            {
                return JsonSerializer.Serialize(new
                {
                    jsonrpc = "2.0",
                    id = idObj,
                    result = new
                    {
                        protocolVersion = "2024-11-05",
                        capabilities = new { tools = new { listChanged = false } },
                        serverInfo = new { name = "avidscript2-mcp", version = "2.0.0" }
                    }
                });
            }

            if (method == "ping")
            {
                return JsonSerializer.Serialize(new { jsonrpc = "2.0", id = idObj, result = new { } });
            }

            if (method == "tools/list")
            {
                return JsonSerializer.Serialize(new
                {
                    jsonrpc = "2.0",
                    id = idObj,
                    result = new { tools = BuildToolCatalog() }
                });
            }

            if (method == "tools/call")
            {
                var parms = root.GetProperty("params");
                string toolName = parms.GetProperty("name").GetString() ?? "";
                JsonElement args = parms.TryGetProperty("arguments", out var aEl) ? aEl : default;
                string toolResultJson = ExecuteTool(toolName, args);
                return JsonSerializer.Serialize(new
                {
                    jsonrpc = "2.0",
                    id = idObj,
                    result = new
                    {
                        content = new[] { new { type = "text", text = toolResultJson } },
                        isError = false
                    }
                });
            }

            return JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = idObj,
                error = new { code = -32601, message = $"Method not found: {method}" }
            });
        }
        catch (Exception ex)
        {
            return JsonSerializer.Serialize(new
            {
                jsonrpc = "2.0",
                id = idObj,
                error = new { code = -32603, message = ex.Message }
            });
        }
    }

    private string ExecuteTool(string toolName, JsonElement args)
    {
        if (toolName == "avidscript_check_offline")
        {
            string fileName = args.ValueKind == JsonValueKind.Object && args.TryGetProperty("file_name", out var fn)
                ? (fn.GetString() ?? "Script.cs") : "Script.cs";
            string source = args.GetProperty("source").GetString() ?? "";
            var res = _compiler.Compile(source, fileName);
            return JsonSerializer.Serialize(res);
        }

        if (toolName == "avidscript_mock_run")
        {
            string source = args.GetProperty("source").GetString() ?? "";
            string exportName = args.GetProperty("export_name").GetString() ?? "";
            string returnKind = args.TryGetProperty("return_kind", out var rk) ? (rk.GetString() ?? "f64") : "f64";
            long actorHandle = args.TryGetProperty("actor_handle", out var ah) ? ah.GetInt64() : 0x0000000100000001L;
            int[]? intArgs = null;
            if (args.TryGetProperty("int_args", out var ia) && ia.ValueKind == JsonValueKind.Array)
            {
                intArgs = ia.EnumerateArray().Select(e => e.GetInt32()).ToArray();
            }
            Dictionary<int, object>? props = null;
            if (args.TryGetProperty("properties", out var pr) && pr.ValueKind == JsonValueKind.Object)
            {
                props = new Dictionary<int, object>();
                foreach (var kv in pr.EnumerateObject())
                {
                    if (int.TryParse(kv.Name, out int idx))
                    {
                        props[idx] = kv.Value.ValueKind switch
                        {
                            JsonValueKind.Number => kv.Value.GetDouble(),
                            JsonValueKind.String => kv.Value.GetString() ?? "",
                            JsonValueKind.True => true,
                            JsonValueKind.False => false,
                            _ => 0
                        };
                    }
                }
            }
            var runRes = MockUeRunner.CompileAndRun(_compiler, source, exportName, returnKind, actorHandle, props, intArgs);
            return JsonSerializer.Serialize(runRes);
        }

        if (toolName == "avidscript_wit_generate")
        {
            string witSource = args.GetProperty("wit_source").GetString() ?? "";
            string ns = args.TryGetProperty("namespace", out var nsEl) ? (nsEl.GetString() ?? "AvidScript.Wit") : "AvidScript.Wit";
            var doc = WitBindingGenerator.Parse(witSource);
            return JsonSerializer.Serialize(new
            {
                ok = true,
                document = doc,
                csharp_bindings = WitBindingGenerator.GenerateCSharpBindings(doc, ns),
                rust_skeleton = WitBindingGenerator.GenerateRustSkeleton(doc)
            });
        }

        // Live UE 5.8 Editor loopback HTTP bridge tools
        string ueTool = toolName switch
        {
            "avidscript_ue_reflect_query" => "ue_reflect_query",
            "avidscript_generate_stubs" => "generate_stubs",
            "avidscript_script_reload" => "script_reload",
            "avidscript_pie_eval_probe" => "pie_eval_probe",
            "avidscript_runtime_inspect" => "runtime_inspect",
            _ => throw new InvalidOperationException($"Unknown MCP tool '{toolName}'.")
        };

        var payload = new Dictionary<string, object?> { ["tool"] = ueTool };
        if (args.ValueKind == JsonValueKind.Object)
        {
            foreach (var p in args.EnumerateObject())
            {
                payload[p.Name] = p.Value.Clone();
            }
        }
        return ForwardToUeEditorBridge(JsonSerializer.Serialize(payload));
    }

    private string ForwardToUeEditorBridge(string requestJson)
    {
        try
        {
            using var content = new StringContent(requestJson, Encoding.UTF8, "application/json");
            using var resp = _http.PostAsync($"{_ueBridgeUrl}/avidscript/tool", content).GetAwaiter().GetResult();
            return resp.Content.ReadAsStringAsync().GetAwaiter().GetResult();
        }
        catch (Exception ex)
        {
            return JsonSerializer.Serialize(new
            {
                ok = false,
                error = $"UE 5.8 Editor AI Bridge unreachable at {_ueBridgeUrl}/avidscript/tool ({ex.Message}). Start AvidScript HTTP Bridge in Unreal Editor or use avidscript_check_offline / avidscript_mock_run."
            });
        }
    }

    private static object? ExtractId(JsonElement el) => el.ValueKind switch
    {
        JsonValueKind.Number => el.TryGetInt64(out long l) ? l : el.GetDouble(),
        JsonValueKind.String => el.GetString(),
        _ => null
    };

    private static object[] BuildToolCatalog() => new object[]
    {
        new
        {
            name = "avidscript_check_offline",
            description = "Compile and type-check standard C# 12 gameplay source to WasmGC offline without UE Editor (<100ms). Returns structured Roslyn diagnostics and dynamic UClass metadata.",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    file_name = new { type = "string", description = "Logical C# filename" },
                    source = new { type = "string", description = "Full C# 12 source code" }
                },
                required = new[] { "source" }
            }
        },
        new
        {
            name = "avidscript_mock_run",
            description = "Compile and execute AvidScript 2.0 C# gameplay code inside Wasmtime v45 Mock-UE sandbox without starting UE Editor (<100ms).",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    source = new { type = "string" },
                    export_name = new { type = "string" },
                    return_kind = new { type = "string", description = "i32 | f32 | f64 | void" },
                    actor_handle = new { type = "integer" },
                    int_args = new { type = "array", items = new { type = "integer" } },
                    properties = new { type = "object" }
                },
                required = new[] { "source", "export_name" }
            }
        },
        new
        {
            name = "avidscript_ue_reflect_query",
            description = "Query live UE 5.8 reflection schema for any UClass or UScriptStruct (e.g. HitResult, Actor, Character) without loading large headers into context.",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    query = new { type = "string" },
                    max_results = new { type = "integer" }
                },
                required = new[] { "query" }
            }
        },
        new
        {
            name = "avidscript_generate_stubs",
            description = "Auto-generate strongly typed C# 12 OOP inheritance stubs for requested live UE 5.8 classes.",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    types = new { type = "array", items = new { type = "string" } }
                },
                required = new[] { "types" }
            }
        },
        new
        {
            name = "avidscript_script_reload",
            description = "Incrementally compile and transactionally hot-reload C# gameplay scripts in live UE 5.8 Editor (including structural UProperty/UFunction changes without restarting Editor).",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    module_id = new { type = "string" },
                    file_name = new { type = "string" },
                    source = new { type = "string" },
                    sources = new { type = "object" }
                }
            }
        },
        new
        {
            name = "avidscript_pie_eval_probe",
            description = "Compile and safely execute an ephemeral C# probe against a live PIE/UWorld actor in UE 5.8 inside the WasmGC sandbox without mutating loaded modules.",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    source = new { type = "string" },
                    export_name = new { type = "string" },
                    return_kind = new { type = "string" },
                    target_actor_name = new { type = "string" }
                },
                required = new[] { "source", "export_name" }
            }
        },
        new
        {
            name = "avidscript_runtime_inspect",
            description = "Inspect live loaded AvidScript 2.0 modules, dynamic UClasses, ObjectRegistry handle count, and last runtime error in UE 5.8 Editor.",
            inputSchema = new { type = "object", properties = new { } }
        },
        new
        {
            name = "avidscript_wit_generate",
            description = "Parse a standard WebAssembly Interface Types (WIT) contract and generate strongly-typed AvidScript 2.0 C# bindings and matching Rust component skeleton.",
            inputSchema = new
            {
                type = "object",
                properties = new
                {
                    wit_source = new { type = "string", description = "Standard WIT interface definition text" },
                    @namespace = new { type = "string", description = "Optional C# namespace (default AvidScript.Wit)" }
                },
                required = new[] { "wit_source" }
            }
        }
    };
}
