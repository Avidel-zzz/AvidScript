using System.Collections.Concurrent;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using AvidScript2.Compiler.Daemon;
using AvidScript2.Compiler.Metadata;
using AvidScript2.Compiler.MockUe;

namespace AvidScript2.Compiler.Dap;

/// <summary>
/// Standard Debug Adapter Protocol (DAP) server with Content-Length framing for VS Code &amp; Rider.
/// Supports line breakpoints, real multi-frame C# call stacks, Step Into (stepIn), Step Over (next),
/// Step Out (stepOut), Continue, and variable/frame inspection inside live Wasmtime v45 WasmGC execution.
/// </summary>
public sealed unsafe class AvidScriptDapServer : IDisposable
{
    private enum StepMode { Continue, StepIn, StepOver, StepOut }

    private sealed class FrameRecord
    {
        public int MethodId;
        public string Name = "";
        public string File = "";
        public int Line;
        public int Column;
    }

    private readonly AvidScript2CompilerService _compiler;
    private readonly Action<string> _emitEvent;
    private readonly object _lock = new();
    private readonly ManualResetEventSlim _resumeGate = new(false);
    private readonly Dictionary<string, HashSet<int>> _breakpoints = new(StringComparer.OrdinalIgnoreCase);
    private readonly List<FrameRecord> _callStack = new();

    private int _seq = 1;
    private string _launchSource = "";
    private string _launchFile = "Script.cs";
    private string _launchExport = "main";
    private byte[]? _compiledWasm;
    private PortablePdbDebugMap? _debugMap;
    private StepMode _stepMode = StepMode.Continue;
    private int _stepStartDepth;
    private int _stepStartLine;
    private int _hitCount;
    private volatile bool _stopRequested;
    private volatile bool _isPaused;
    private Thread? _workerThread;
    public bool IsPaused => _isPaused;
    public int LastReturnI32 { get; private set; }
    public string? LastRunError { get; private set; }

    public AvidScriptDapServer(AvidScript2CompilerService compiler, Action<string>? onEvent = null)
    {
        _compiler = compiler;
        _emitEvent = onEvent ?? (_ => { });
    }

    public static void WriteDapFrame(Stream stream, string jsonPayload)
    {
        byte[] body = Encoding.UTF8.GetBytes(jsonPayload);
        byte[] header = Encoding.ASCII.GetBytes($"Content-Length: {body.Length}\r\n\r\n");
        stream.Write(header);
        stream.Write(body);
        stream.Flush();
    }

    public static string? ReadDapFrame(Stream stream)
    {
        int contentLength = -1;
        var headerLine = new List<byte>(64);
        while (true)
        {
            int b = stream.ReadByte();
            if (b < 0) return null;
            if (b == '\n')
            {
                string line = Encoding.ASCII.GetString(headerLine.ToArray()).Trim();
                headerLine.Clear();
                if (line.Length == 0) break;
                if (line.StartsWith("Content-Length:", StringComparison.OrdinalIgnoreCase))
                {
                    contentLength = int.Parse(line.Substring("Content-Length:".Length).Trim());
                }
            }
            else if (b != '\r')
            {
                headerLine.Add((byte)b);
            }
        }
        if (contentLength <= 0) return null;
        byte[] buf = new byte[contentLength];
        int read = 0;
        while (read < contentLength)
        {
            int n = stream.Read(buf, read, contentLength - read);
            if (n <= 0) return null;
            read += n;
        }
        return Encoding.UTF8.GetString(buf);
    }

    public int RunStdioLoop(Stream input, Stream output)
    {
        object writeLock = new();
        void Send(string json)
        {
            lock (writeLock) WriteDapFrame(output, json);
        }

        var server = new AvidScriptDapServer(_compiler, Send);
        string? msg;
        while ((msg = ReadDapFrame(input)) != null)
        {
            string resp = server.HandleRequestJson(msg, out bool shouldExit);
            Send(resp);
            if (shouldExit) break;
        }
        server.Dispose();
        return 0;
    }

    public string HandleRequestJson(string requestJson, out bool shouldExit)
    {
        shouldExit = false;
        using var doc = JsonDocument.Parse(requestJson);
        var root = doc.RootElement;
        int reqSeq = root.TryGetProperty("seq", out var sEl) ? sEl.GetInt32() : 0;
        string cmd = root.GetProperty("command").GetString() ?? "";
        JsonElement args = root.TryGetProperty("arguments", out var aEl) ? aEl : default;

        try
        {
            switch (cmd)
            {
                case "initialize":
                    EmitDapEvent("initialized", new { });
                    return MakeResponse(reqSeq, cmd, true, new
                    {
                        supportsConfigurationDoneRequest = true,
                        supportsStepBack = false,
                        supportsTerminateRequest = true
                    });

                case "launch":
                    _launchFile = args.TryGetProperty("file", out var fEl) ? (fEl.GetString() ?? "Script.cs") : "Script.cs";
                    _launchExport = args.TryGetProperty("export", out var eEl) ? (eEl.GetString() ?? "main") : "main";
                    _launchSource = args.TryGetProperty("source", out var srcEl)
                        ? (srcEl.GetString() ?? "")
                        : File.ReadAllText(_launchFile);

                    var comp = _compiler.Compile(
                        new Dictionary<string, string> { [_launchFile] = _launchSource },
                        moduleName: "AvidScript2.DebugModule",
                        enableDebug: true);
                    if (!comp.Success || comp.WasmBytes == null)
                    {
                        return MakeErrorResponse(reqSeq, cmd, "Debug compilation failed: " + string.Join("; ", comp.Diagnostics.Select(d => d.Message)));
                    }
                    _compiledWasm = comp.WasmBytes;
                    _debugMap = comp.DebugMap;
                    return MakeResponse(reqSeq, cmd, true, new { });

                case "setBreakpoints":
                {
                    string file = args.GetProperty("source").GetProperty("path").GetString()
                        ?? args.GetProperty("source").GetProperty("name").GetString() ?? _launchFile;
                    string key = Path.GetFileName(file);
                    var lines = new HashSet<int>();
                    var verifiedList = new List<object>();
                    if (args.TryGetProperty("breakpoints", out var bps) && bps.ValueKind == JsonValueKind.Array)
                    {
                        foreach (var bp in bps.EnumerateArray())
                        {
                            int ln = bp.GetProperty("line").GetInt32();
                            lines.Add(ln);
                            bool verified = _debugMap == null || _debugMap.Methods.Any(m =>
                                Path.GetFileName(m.File).Equals(key, StringComparison.OrdinalIgnoreCase) && m.Lines.Contains(ln));
                            verifiedList.Add(new { verified, line = ln });
                        }
                    }
                    lock (_lock) { _breakpoints[key] = lines; }
                    return MakeResponse(reqSeq, cmd, true, new { breakpoints = verifiedList });
                }

                case "configurationDone":
                    StartWorkerExecution();
                    return MakeResponse(reqSeq, cmd, true, new { });

                case "threads":
                    return MakeResponse(reqSeq, cmd, true, new { threads = new[] { new { id = 1, name = "AvidScript Main Thread" } } });

                case "stackTrace":
                {
                    List<object> frames = new();
                    lock (_lock)
                    {
                        for (int i = _callStack.Count - 1; i >= 0; i--)
                        {
                            var f = _callStack[i];
                            frames.Add(new
                            {
                                id = i + 1,
                                name = f.Name,
                                source = new { name = Path.GetFileName(f.File), path = f.File },
                                line = f.Line,
                                column = f.Column
                            });
                        }
                    }
                    return MakeResponse(reqSeq, cmd, true, new { stackFrames = frames, totalFrames = frames.Count });
                }

                case "scopes":
                    return MakeResponse(reqSeq, cmd, true, new
                    {
                        scopes = new[] { new { name = "Frame Info", variablesReference = 1, expensive = false } }
                    });

                case "variables":
                {
                    int depth;
                    int curLine;
                    string curMethod;
                    lock (_lock)
                    {
                        depth = _callStack.Count;
                        curLine = depth > 0 ? _callStack[^1].Line : 0;
                        curMethod = depth > 0 ? _callStack[^1].Name : "";
                    }
                    return MakeResponse(reqSeq, cmd, true, new
                    {
                        variables = new[]
                        {
                            new { name = "$method", value = curMethod, type = "string", variablesReference = 0 },
                            new { name = "$line", value = curLine.ToString(), type = "int", variablesReference = 0 },
                            new { name = "$callDepth", value = depth.ToString(), type = "int", variablesReference = 0 },
                            new { name = "$debugSteps", value = _hitCount.ToString(), type = "int", variablesReference = 0 }
                        }
                    });
                }

                case "continue":
                    Resume(StepMode.Continue);
                    return MakeResponse(reqSeq, cmd, true, new { allThreadsContinued = true });

                case "next":
                    Resume(StepMode.StepOver);
                    return MakeResponse(reqSeq, cmd, true, new { });

                case "stepIn":
                    Resume(StepMode.StepIn);
                    return MakeResponse(reqSeq, cmd, true, new { });

                case "stepOut":
                    Resume(StepMode.StepOut);
                    return MakeResponse(reqSeq, cmd, true, new { });

                case "disconnect":
                case "terminate":
                    shouldExit = true;
                    _stopRequested = true;
                    _resumeGate.Set();
                    _workerThread?.Join(2000);
                    return MakeResponse(reqSeq, cmd, true, new { });

                default:
                    return MakeErrorResponse(reqSeq, cmd, $"Unsupported DAP command '{cmd}'");
            }
        }
        catch (Exception ex)
        {
            return MakeErrorResponse(reqSeq, cmd, ex.Message);
        }
    }

    private void Resume(StepMode mode)
    {
        lock (_lock)
        {
            _stepMode = mode;
            _stepStartDepth = _callStack.Count;
            _stepStartLine = _callStack.Count > 0 ? _callStack[^1].Line : 0;
            _isPaused = false;
            _resumeGate.Set();
        }
    }

    private void OnDebugEnter(int methodId)
    {
        var m = _debugMap?.FindById(methodId);
        lock (_lock)
        {
            _callStack.Add(new FrameRecord
            {
                MethodId = methodId,
                Name = m?.Name ?? $"Method#{methodId}",
                File = m?.File ?? _launchFile,
                Line = m?.Lines.Count > 0 ? m.Lines[0] : 1,
                Column = 1
            });
        }
    }

    private void OnDebugExit(int methodId)
    {
        lock (_lock)
        {
            if (_callStack.Count > 0) _callStack.RemoveAt(_callStack.Count - 1);
        }
    }

    private void OnDebugStep(int methodId, int line, int col)
    {
        if (_stopRequested) return;
        bool shouldPause = false;
        string stopReason = "step";

        lock (_lock)
        {
            _hitCount++;
            int depth = _callStack.Count;
            if (depth > 0)
            {
                _callStack[^1].Line = line;
                _callStack[^1].Column = col;
            }
            string fileKey = Path.GetFileName(depth > 0 ? _callStack[^1].File : _launchFile);
            if (_breakpoints.TryGetValue(fileKey, out var bpSet) && bpSet.Contains(line))
            {
                shouldPause = true;
                stopReason = "breakpoint";
            }
            else if (_stepMode == StepMode.StepIn)
            {
                shouldPause = true;
                stopReason = "step";
            }
            else if (_stepMode == StepMode.StepOver && depth <= _stepStartDepth && (depth < _stepStartDepth || line != _stepStartLine))
            {
                shouldPause = true;
                stopReason = "step";
            }
            else if (_stepMode == StepMode.StepOut && depth < _stepStartDepth)
            {
                shouldPause = true;
                stopReason = "step";
            }

            if (shouldPause)
            {
                _isPaused = true;
                _resumeGate.Reset();
            }
        }

        if (shouldPause)
        {
            EmitDapEvent("stopped", new { reason = stopReason, threadId = 1, allThreadsStopped = true });
            _resumeGate.Wait();
        }
    }

    private sealed class DapEnv { public required AvidScriptDapServer Server; public required int Op; }

    [StructLayout(LayoutKind.Sequential)] private struct WasmByteVec { public nuint Size; public byte* Data; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmValTypeVec { public nuint Size; public IntPtr* Data; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmtimeInstance { public ulong StoreId; public nuint Private; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmtimeFunc { public ulong StoreId; public IntPtr Private; }
    [StructLayout(LayoutKind.Explicit, Size = 32)] private struct WasmtimeExtern { [FieldOffset(0)] public byte Kind; [FieldOffset(8)] public WasmtimeFunc Func; }
    [StructLayout(LayoutKind.Explicit, Size = 16)] private struct WasmtimeValRaw { [FieldOffset(0)] public int I32; }

    [DllImport("wasmtime")] private static extern IntPtr wasm_config_new();
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_gc_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_exceptions_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_function_references_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_tail_call_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern IntPtr wasm_engine_new_with_config(IntPtr cfg);
    [DllImport("wasmtime")] private static extern void wasm_engine_delete(IntPtr engine);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_store_new(IntPtr engine, IntPtr data, IntPtr finalizer);
    [DllImport("wasmtime")] private static extern void wasmtime_store_delete(IntPtr store);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_store_context(IntPtr store);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_module_new(IntPtr engine, byte* bytes, nuint len, out IntPtr module);
    [DllImport("wasmtime")] private static extern void wasmtime_module_delete(IntPtr module);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_linker_new(IntPtr engine);
    [DllImport("wasmtime")] private static extern void wasmtime_linker_delete(IntPtr linker);
    [DllImport("wasmtime")] private static extern IntPtr wasm_valtype_new(byte kind);
    [DllImport("wasmtime")] private static extern void wasm_valtype_vec_new_uninitialized(out WasmValTypeVec vec, nuint size);
    [DllImport("wasmtime")] private static extern IntPtr wasm_functype_new(ref WasmValTypeVec parms, ref WasmValTypeVec results);
    [DllImport("wasmtime")] private static extern void wasm_functype_delete(IntPtr ft);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_linker_define_func_unchecked(
        IntPtr linker, byte* mod, nuint modLen, byte* name, nuint nameLen, IntPtr ft,
        delegate* unmanaged[Cdecl]<IntPtr, IntPtr, WasmtimeValRaw*, nuint, IntPtr> cb, IntPtr env, IntPtr finalizer);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_linker_instantiate(
        IntPtr linker, IntPtr ctx, IntPtr module, out WasmtimeInstance instance, out IntPtr trap);
    [DllImport("wasmtime")] [return: MarshalAs(UnmanagedType.I1)] private static extern bool wasmtime_instance_export_get(
        IntPtr ctx, in WasmtimeInstance instance, byte* name, nuint nameLen, out WasmtimeExtern item);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_func_call_unchecked(
        IntPtr ctx, in WasmtimeFunc func, WasmtimeValRaw* argsAndResults, nuint len, out IntPtr trap);
    [DllImport("wasmtime")] private static extern void wasmtime_error_delete(IntPtr err);
    [DllImport("wasmtime")] private static extern void wasm_trap_delete(IntPtr trap);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static IntPtr DebugCallback(IntPtr env, IntPtr caller, WasmtimeValRaw* vals, nuint len)
    {
        var e = (DapEnv)GCHandle.FromIntPtr(env).Target!;
        if (e.Op == 1) e.Server.OnDebugEnter(vals[0].I32);
        else if (e.Op == 2) e.Server.OnDebugStep(vals[0].I32, vals[1].I32, vals[2].I32);
        else if (e.Op == 3) e.Server.OnDebugExit(vals[0].I32);
        return IntPtr.Zero;
    }

    private void StartWorkerExecution()
    {
        _workerThread = new Thread(RunDebugTarget) { IsBackground = true, Name = "AvidScript2-DAP-Target" };
        _workerThread.Start();
    }

    private void RunDebugTarget()
    {
        MockUeRunner.EnsureWasmtimeLoaded();
        var pinned = new List<GCHandle>();
        IntPtr cfg = wasm_config_new();
        wasmtime_config_wasm_gc_set(cfg, true);
        wasmtime_config_wasm_exceptions_set(cfg, true);
        wasmtime_config_wasm_function_references_set(cfg, true);
        wasmtime_config_wasm_tail_call_set(cfg, true);
        IntPtr engine = wasm_engine_new_with_config(cfg);
        IntPtr store = IntPtr.Zero, module = IntPtr.Zero, linker = IntPtr.Zero;

        try
        {
            store = wasmtime_store_new(engine, IntPtr.Zero, IntPtr.Zero);
            IntPtr ctx = wasmtime_store_context(store);
            byte[] wasm = _compiledWasm ?? throw new InvalidOperationException("No compiled debug WASM.");
            fixed (byte* pw = wasm)
            {
                IntPtr err = wasmtime_module_new(engine, pw, (nuint)wasm.Length, out module);
                if (err != IntPtr.Zero) { wasmtime_error_delete(err); throw new InvalidOperationException("module_new failed"); }
            }
            linker = wasmtime_linker_new(engine);

            void BindDebug(string name, int paramCount, int op)
            {
                wasm_valtype_vec_new_uninitialized(out var pVec, (nuint)paramCount);
                for (int i = 0; i < paramCount; i++) pVec.Data[i] = wasm_valtype_new(0);
                wasm_valtype_vec_new_uninitialized(out var rVec, 0);
                IntPtr ft = wasm_functype_new(ref pVec, ref rVec);
                var h = GCHandle.Alloc(new DapEnv { Server = this, Op = op });
                pinned.Add(h);
                byte[] mb = Encoding.UTF8.GetBytes("debug");
                byte[] nb = Encoding.UTF8.GetBytes(name);
                fixed (byte* pm = mb)
                fixed (byte* pn = nb)
                {
                    IntPtr e = wasmtime_linker_define_func_unchecked(linker, pm, (nuint)mb.Length, pn, (nuint)nb.Length, ft, &DebugCallback, GCHandle.ToIntPtr(h), IntPtr.Zero);
                    if (e != IntPtr.Zero) { wasmtime_error_delete(e); throw new InvalidOperationException("define_func failed"); }
                }
                wasm_functype_delete(ft);
            }

            BindDebug("enter", 1, 1);
            BindDebug("step", 3, 2);
            BindDebug("exit", 1, 3);

            IntPtr ie = wasmtime_linker_instantiate(linker, ctx, module, out var instance, out var trap);
            if (ie != IntPtr.Zero) { wasmtime_error_delete(ie); throw new InvalidOperationException("instantiate failed"); }
            if (trap != IntPtr.Zero) { wasm_trap_delete(trap); throw new InvalidOperationException("instantiate trapped"); }

            byte[] eb = Encoding.UTF8.GetBytes(_launchExport);
            WasmtimeExtern ext;
            fixed (byte* pe = eb)
            {
                if (!wasmtime_instance_export_get(ctx, in instance, pe, (nuint)eb.Length, out ext) || ext.Kind != 0)
                    throw new InvalidOperationException($"Export '{_launchExport}' not found");
            }

            var buf = stackalloc WasmtimeValRaw[1];
            IntPtr ce = wasmtime_func_call_unchecked(ctx, in ext.Func, buf, 1, out var cTrap);
            if (ce != IntPtr.Zero) { wasmtime_error_delete(ce); throw new InvalidOperationException("call failed"); }
            if (cTrap != IntPtr.Zero) { wasm_trap_delete(cTrap); throw new InvalidOperationException("call trapped"); }
            LastReturnI32 = buf[0].I32;
        }
        catch (Exception ex)
        {
            LastRunError = ex.Message;
        }
        finally
        {
            if (linker != IntPtr.Zero) wasmtime_linker_delete(linker);
            if (module != IntPtr.Zero) wasmtime_module_delete(module);
            if (store != IntPtr.Zero) wasmtime_store_delete(store);
            if (engine != IntPtr.Zero) wasm_engine_delete(engine);
            foreach (var h in pinned) if (h.IsAllocated) h.Free();
            EmitDapEvent("exited", new { exitCode = LastRunError == null ? 0 : 1 });
            EmitDapEvent("terminated", new { });
        }
    }

    private string MakeResponse(int requestSeq, string command, bool success, object body) =>
        JsonSerializer.Serialize(new { seq = Interlocked.Increment(ref _seq), type = "response", request_seq = requestSeq, success, command, body });

    private string MakeErrorResponse(int requestSeq, string command, string message) =>
        JsonSerializer.Serialize(new { seq = Interlocked.Increment(ref _seq), type = "response", request_seq = requestSeq, success = false, command, message });

    private void EmitDapEvent(string evt, object body) =>
        _emitEvent(JsonSerializer.Serialize(new { seq = Interlocked.Increment(ref _seq), type = "event", @event = evt, body }));

    public void Dispose()
    {
        _stopRequested = true;
        _resumeGate.Set();
        _workerThread?.Join(2000);
        _resumeGate.Dispose();
    }
}
