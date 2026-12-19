using System.Diagnostics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Serialization;
using AvidScript2.Compiler.Daemon;

namespace AvidScript2.Compiler.MockUe;

public sealed class MockUeActorState
{
    public long Handle { get; init; }
    public string Name { get; set; } = "MockActor_0";
    public double LocX { get; set; }
    public double LocY { get; set; }
    public double LocZ { get; set; }
    public double Pitch { get; set; }
    public double Yaw { get; set; }
    public double Roll { get; set; }
    public Dictionary<int, object> Properties { get; } = new();
}

public sealed class MockUeRunResult
{
    [JsonPropertyName("ok")] public bool Ok { get; init; }
    [JsonPropertyName("compile_ms")] public double CompileMs { get; init; }
    [JsonPropertyName("run_ms")] public double RunMs { get; init; }
    [JsonPropertyName("return_i32")] public int ReturnI32 { get; init; }
    [JsonPropertyName("return_f64")] public double ReturnF64 { get; init; }
    [JsonPropertyName("actor_location")] public double[] ActorLocation { get; init; } = Array.Empty<double>();
    [JsonPropertyName("logs")] public IReadOnlyList<string> Logs { get; init; } = Array.Empty<string>();
    [JsonPropertyName("error")] public string? Error { get; init; }
    [JsonPropertyName("diagnostics")] public IReadOnlyList<Frontend.CompilerDiagnostic> Diagnostics { get; init; } = Array.Empty<Frontend.CompilerDiagnostic>();
}

/// <summary>
/// Headless offline Mock-UE Wasmtime v45 execution sandbox (zero UE Editor startup, <50ms run).
/// Lets AI Coding Agents and developers run real C# 12 [UClass] gameplay logic, 64-bit LWC FVector transforms,
/// [UProperty] sync, and async Task&lt;T&gt; coroutines directly on the CLI or over MCP.
/// </summary>
public sealed unsafe class MockUeRunner
{
    private static IntPtr _libHandle;
    private static readonly object _libLock = new();

    public static string? ResolveDefaultWasmtimeDll()
    {
        string? envPath = Environment.GetEnvironmentVariable("AVIDSCRIPT_WASMTIME_DLL");
        if (!string.IsNullOrEmpty(envPath) && File.Exists(envPath)) return envPath;

        string dir = AppContext.BaseDirectory;
        for (int i = 0; i < 8 && dir != null; i++)
        {
            string[] candidates =
            {
                Path.Combine(dir, "Source", "ThirdParty", "Wasmtime", "installed", "Win64", "v45.0.0-avidscript.3", "lib", "wasmtime.dll"),
                Path.Combine(dir, "Source", "ThirdParty", "Wasmtime", "installed", "Win64", "v45.0.0", "lib", "wasmtime.dll"),
                Path.Combine(dir, "Binaries", "Win64", "wasmtime.dll"),
            };
            foreach (string c in candidates)
            {
                if (File.Exists(c)) return c;
            }
            dir = Directory.GetParent(dir)?.FullName!;
        }
        return null;
    }

    public static void EnsureWasmtimeLoaded(string? explicitDllPath = null)
    {
        lock (_libLock)
        {
            if (_libHandle != IntPtr.Zero) return;
            string dll = explicitDllPath ?? ResolveDefaultWasmtimeDll()
                ?? throw new FileNotFoundException("Could not locate Wasmtime v45 DLL (set AVIDSCRIPT_WASMTIME_DLL or run from Plugins/AvidScript).");
            _libHandle = NativeLibrary.Load(dll);
            NativeLibrary.SetDllImportResolver(typeof(MockUeRunner).Assembly, (name, _, _) =>
                name == "wasmtime" ? _libHandle : IntPtr.Zero);
        }
    }

    [StructLayout(LayoutKind.Sequential)] private struct WasmByteVec { public nuint Size; public byte* Data; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmValTypeVec { public nuint Size; public IntPtr* Data; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmtimeInstance { public ulong StoreId; public nuint Private; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmtimeFunc { public ulong StoreId; public IntPtr Private; }
    [StructLayout(LayoutKind.Sequential)] private struct WasmtimeMemory { public ulong StoreId; public uint P1; public uint P2; }

    [StructLayout(LayoutKind.Explicit, Size = 32)]
    private struct WasmtimeExtern
    {
        [FieldOffset(0)] public byte Kind;
        [FieldOffset(8)] public WasmtimeFunc Func;
        [FieldOffset(8)] public WasmtimeMemory Memory;
    }

    [StructLayout(LayoutKind.Explicit, Size = 16)]
    private struct WasmtimeValRaw
    {
        [FieldOffset(0)] public int I32;
        [FieldOffset(0)] public long I64;
        [FieldOffset(0)] public float F32;
        [FieldOffset(0)] public double F64;
    }

    private const byte WASM_I32 = 0;
    private const byte WASM_I64 = 1;
    private const byte WASM_F32 = 2;
    private const byte WASM_F64 = 3;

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
    [DllImport("wasmtime")] [return: MarshalAs(UnmanagedType.I1)] private static extern bool wasmtime_caller_export_get(
        IntPtr caller, byte* name, nuint nameLen, out WasmtimeExtern item);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_caller_context(IntPtr caller);
    [DllImport("wasmtime")] private static extern byte* wasmtime_memory_data(IntPtr ctx, in WasmtimeMemory mem);
    [DllImport("wasmtime")] private static extern nuint wasmtime_memory_data_size(IntPtr ctx, in WasmtimeMemory mem);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_func_call_unchecked(
        IntPtr ctx, in WasmtimeFunc func, WasmtimeValRaw* argsAndResults, nuint len, out IntPtr trap);
    [DllImport("wasmtime")] private static extern void wasmtime_error_message(IntPtr err, out WasmByteVec msg);
    [DllImport("wasmtime")] private static extern void wasmtime_error_delete(IntPtr err);
    [DllImport("wasmtime")] private static extern void wasm_trap_message(IntPtr trap, out WasmByteVec msg);
    [DllImport("wasmtime")] private static extern void wasm_trap_delete(IntPtr trap);
    [DllImport("wasmtime")] private static extern void wasm_byte_vec_delete(ref WasmByteVec vec);

    private sealed class MockHostState
    {
        public Dictionary<long, MockUeActorState> Actors { get; } = new();
        public List<string> Logs { get; } = new();

        public MockUeActorState GetActor(long handle)
        {
            if (!Actors.TryGetValue(handle, out var a))
            {
                a = new MockUeActorState { Handle = handle, Name = $"MockActor_{handle}" };
                Actors[handle] = a;
            }
            return a;
        }
    }

    private sealed class EnvPayload
    {
        public required MockHostState State;
        public required int Opcode;
    }

    private static bool TryGetMem(IntPtr caller, out byte* data, out int size)
    {
        byte* memName = stackalloc byte[6] { (byte)'m', (byte)'e', (byte)'m', (byte)'o', (byte)'r', (byte)'y' };
        if (wasmtime_caller_export_get(caller, memName, 6, out var ext) && ext.Kind == 3)
        {
            IntPtr ctx = wasmtime_caller_context(caller);
            data = wasmtime_memory_data(ctx, in ext.Memory);
            size = (int)wasmtime_memory_data_size(ctx, in ext.Memory);
            return true;
        }
        data = null;
        size = 0;
        return false;
    }

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static IntPtr HostDispatch(IntPtr env, IntPtr caller, WasmtimeValRaw* vals, nuint len)
    {
        var payload = (EnvPayload)GCHandle.FromIntPtr(env).Target!;
        var state = payload.State;
        switch (payload.Opcode)
        {
            case 1: // prop_get_i32(h, idx) -> i32
                vals[0].I32 = state.GetActor(vals[0].I64).Properties.TryGetValue(vals[1].I32, out var vi) ? Convert.ToInt32(vi) : 0;
                break;
            case 2: // prop_set_i32(h, idx, v)
                state.GetActor(vals[0].I64).Properties[vals[1].I32] = vals[2].I32;
                break;
            case 3: // prop_get_i64
                vals[0].I64 = state.GetActor(vals[0].I64).Properties.TryGetValue(vals[1].I32, out var vl) ? Convert.ToInt64(vl) : 0L;
                break;
            case 4: // prop_set_i64
                state.GetActor(vals[0].I64).Properties[vals[1].I32] = vals[2].I64;
                break;
            case 5: // prop_get_f32
                vals[0].F32 = state.GetActor(vals[0].I64).Properties.TryGetValue(vals[1].I32, out var vf) ? Convert.ToSingle(vf) : 0f;
                break;
            case 6: // prop_set_f32
                state.GetActor(vals[0].I64).Properties[vals[1].I32] = vals[2].F32;
                break;
            case 7: // prop_get_f64
                vals[0].F64 = state.GetActor(vals[0].I64).Properties.TryGetValue(vals[1].I32, out var vd) ? Convert.ToDouble(vd) : 0.0;
                break;
            case 8: // prop_set_f64
                state.GetActor(vals[0].I64).Properties[vals[1].I32] = vals[2].F64;
                break;
            case 9: // prop_get_bool
                vals[0].I32 = state.GetActor(vals[0].I64).Properties.TryGetValue(vals[1].I32, out var vb) && Convert.ToBoolean(vb) ? 1 : 0;
                break;
            case 10: // prop_set_bool
                state.GetActor(vals[0].I64).Properties[vals[1].I32] = vals[2].I32 != 0;
                break;
            case 11: // prop_get_str(h, idx, outOff, maxChars) -> len
                if (TryGetMem(caller, out byte* m11, out int sz11))
                {
                    string s = state.GetActor(vals[0].I64).Properties.TryGetValue(vals[1].I32, out var vs) ? (vs?.ToString() ?? "") : "";
                    int off = vals[2].I32; int maxC = vals[3].I32;
                    int n = Math.Min(s.Length, Math.Max(0, maxC));
                    if (off >= 0 && off + n * 2 <= sz11)
                    {
                        for (int i = 0; i < n; i++) *(ushort*)(m11 + off + i * 2) = s[i];
                        vals[0].I32 = n;
                    }
                    else vals[0].I32 = 0;
                }
                else vals[0].I32 = 0;
                break;
            case 12: // prop_set_str(h, idx, inOff, charLen)
                if (TryGetMem(caller, out byte* m12, out int sz12))
                {
                    int off = vals[2].I32; int n = vals[3].I32;
                    string s = (n > 0 && off >= 0 && off + n * 2 <= sz12)
                        ? Encoding.Unicode.GetString(m12 + off, n * 2) : "";
                    state.GetActor(vals[0].I64).Properties[vals[1].I32] = s;
                }
                break;
            case 13: // actor_get_location(h, outOff) -> 1
                if (TryGetMem(caller, out byte* m13, out int sz13))
                {
                    var a = state.GetActor(vals[0].I64);
                    int off = vals[1].I32;
                    if (off >= 0 && off + 24 <= sz13)
                    {
                        double* d = (double*)(m13 + off);
                        d[0] = a.LocX; d[1] = a.LocY; d[2] = a.LocZ;
                    }
                }
                vals[0].I32 = 1;
                break;
            case 14: // actor_set_location(h, inOff) -> 1
                if (TryGetMem(caller, out byte* m14, out int sz14))
                {
                    var a = state.GetActor(vals[0].I64);
                    int off = vals[1].I32;
                    if (off >= 0 && off + 24 <= sz14)
                    {
                        double* d = (double*)(m14 + off);
                        a.LocX = d[0]; a.LocY = d[1]; a.LocZ = d[2];
                    }
                }
                vals[0].I32 = 1;
                break;
            case 15: // actor_get_rotation(h, outOff) -> 1
                if (TryGetMem(caller, out byte* m15, out int sz15))
                {
                    var a = state.GetActor(vals[0].I64);
                    int off = vals[1].I32;
                    if (off >= 0 && off + 24 <= sz15)
                    {
                        double* d = (double*)(m15 + off);
                        d[0] = a.Pitch; d[1] = a.Yaw; d[2] = a.Roll;
                    }
                }
                vals[0].I32 = 1;
                break;
            case 16: // actor_set_rotation(h, inOff) -> 1
                if (TryGetMem(caller, out byte* m16, out int sz16))
                {
                    var a = state.GetActor(vals[0].I64);
                    int off = vals[1].I32;
                    if (off >= 0 && off + 24 <= sz16)
                    {
                        double* d = (double*)(m16 + off);
                        a.Pitch = d[0]; a.Yaw = d[1]; a.Roll = d[2];
                    }
                }
                vals[0].I32 = 1;
                break;
            case 17: // object_get_name(h, outOff, maxChars) -> len
                if (TryGetMem(caller, out byte* m17, out int sz17))
                {
                    string name = state.GetActor(vals[0].I64).Name;
                    int off = vals[1].I32; int maxC = vals[2].I32;
                    int n = Math.Min(name.Length, Math.Max(0, maxC));
                    if (off >= 0 && off + n * 2 <= sz17)
                    {
                        for (int i = 0; i < n; i++) *(ushort*)(m17 + off + i * 2) = name[i];
                        vals[0].I32 = n;
                    }
                    else vals[0].I32 = 0;
                }
                else vals[0].I32 = 0;
                break;
            case 18: // log_info(inOff, charCount)
                if (TryGetMem(caller, out byte* m18, out int sz18))
                {
                    int off = vals[0].I32; int n = vals[1].I32;
                    string msg = (n > 0 && off >= 0 && off + n * 2 <= sz18)
                        ? Encoding.Unicode.GetString(m18 + off, n * 2) : "";
                    state.Logs.Add(msg);
                }
                break;
            case 19: // actor_get_loc_x(h) -> f64
                vals[0].F64 = state.GetActor(vals[0].I64).LocX;
                break;
            case 20: // actor_get_loc_y(h) -> f64
                vals[0].F64 = state.GetActor(vals[0].I64).LocY;
                break;
            case 21: // actor_get_loc_z(h) -> f64
                vals[0].F64 = state.GetActor(vals[0].I64).LocZ;
                break;
            case 22: // actor_set_loc_xyz(h, x, y, z) -> i32
            {
                var a = state.GetActor(vals[0].I64);
                a.LocX = vals[1].F64; a.LocY = vals[2].F64; a.LocZ = vals[3].F64;
                vals[0].I32 = 1;
                break;
            }
            case 23: // actor_add_offset_xyz(h, dx, dy, dz) -> i32
            {
                var a = state.GetActor(vals[0].I64);
                a.LocX += vals[1].F64; a.LocY += vals[2].F64; a.LocZ += vals[3].F64;
                vals[0].I32 = 1;
                break;
            }
            case 24: // actor_has_authority(h) -> 1 (mock standalone authority)
                vals[0].I32 = 1;
                break;
            case 25: // world_net_mode(w) -> 0 (Standalone)
                vals[0].I32 = 0;
                break;
            case 26: // world_get_time_seconds(w) -> f64
                vals[0].F64 = 1.0;
                break;
            case 27: // actor_set_replicates / actor_set_mesh_color -> 1
                vals[0].I32 = 1;
                break;
            case 28: // actor_attach_static_mesh / world_find_actor_by_class -> 0L
                vals[0].I64 = 0;
                break;
            case 29: // void debug draws
                break;
            default:
                vals[0].I32 = 0;
                break;
        }
        return IntPtr.Zero;
    }

    public static MockUeRunResult CompileAndRun(
        AvidScript2CompilerService compiler,
        string sourceCode,
        string exportName,
        string returnKind = "f64",
        long actorHandle = 0x0000000100000001L,
        Dictionary<int, object>? initialProperties = null,
        int[]? extraIntArgs = null,
        double[]? initialLocation = null,
        string? wasmtimeDllPath = null)
    {
        var compileRes = compiler.Compile(sourceCode, "MockUeScript.cs");
        if (!compileRes.Success || compileRes.WasmBytes == null)
        {
            return new MockUeRunResult
            {
                Ok = false,
                CompileMs = compileRes.TotalMs,
                Error = "Compilation failed.",
                Diagnostics = compileRes.Diagnostics
            };
        }

        EnsureWasmtimeLoaded(wasmtimeDllPath);
        var sw = Stopwatch.StartNew();

        var hostState = new MockHostState();
        var actor = hostState.GetActor(actorHandle);
        if (initialLocation is { Length: >= 3 })
        {
            actor.LocX = initialLocation[0];
            actor.LocY = initialLocation[1];
            actor.LocZ = initialLocation[2];
        }
        if (initialProperties != null)
        {
            foreach (var kv in initialProperties) actor.Properties[kv.Key] = kv.Value;
        }

        var pinnedHandles = new List<GCHandle>();
        IntPtr cfg = wasm_config_new();
        wasmtime_config_wasm_gc_set(cfg, true);
        wasmtime_config_wasm_exceptions_set(cfg, true);
        wasmtime_config_wasm_function_references_set(cfg, true);
        wasmtime_config_wasm_tail_call_set(cfg, true);

        IntPtr engine = wasm_engine_new_with_config(cfg);
        IntPtr store = IntPtr.Zero;
        IntPtr module = IntPtr.Zero;
        IntPtr linker = IntPtr.Zero;

        try
        {
            store = wasmtime_store_new(engine, IntPtr.Zero, IntPtr.Zero);
            IntPtr ctx = wasmtime_store_context(store);

            fixed (byte* pWasm = compileRes.WasmBytes)
            {
                ThrowIfErr(wasmtime_module_new(engine, pWasm, (nuint)compileRes.WasmBytes.Length, out module), "module_new");
            }

            linker = wasmtime_linker_new(engine);

            void Bind(string name, byte[] ps, byte[] rs, int opcode)
            {
                wasm_valtype_vec_new_uninitialized(out var pVec, (nuint)ps.Length);
                for (int i = 0; i < ps.Length; i++) pVec.Data[i] = wasm_valtype_new(ps[i]);
                wasm_valtype_vec_new_uninitialized(out var rVec, (nuint)rs.Length);
                for (int i = 0; i < rs.Length; i++) rVec.Data[i] = wasm_valtype_new(rs[i]);
                IntPtr ft = wasm_functype_new(ref pVec, ref rVec);
                var gcH = GCHandle.Alloc(new EnvPayload { State = hostState, Opcode = opcode });
                pinnedHandles.Add(gcH);
                byte[] modBytes = Encoding.UTF8.GetBytes("ue");
                byte[] nameBytes = Encoding.UTF8.GetBytes(name);
                fixed (byte* pm = modBytes)
                fixed (byte* pn = nameBytes)
                {
                    ThrowIfErr(wasmtime_linker_define_func_unchecked(
                        linker, pm, (nuint)modBytes.Length, pn, (nuint)nameBytes.Length, ft,
                        &HostDispatch, GCHandle.ToIntPtr(gcH), IntPtr.Zero), name);
                }
                wasm_functype_delete(ft);
            }

            Bind("prop_get_i32", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I32 }, 1);
            Bind("prop_set_i32", new[] { WASM_I64, WASM_I32, WASM_I32 }, Array.Empty<byte>(), 2);
            Bind("prop_get_i64", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I64 }, 3);
            Bind("prop_set_i64", new[] { WASM_I64, WASM_I32, WASM_I64 }, Array.Empty<byte>(), 4);
            Bind("prop_get_f32", new[] { WASM_I64, WASM_I32 }, new[] { WASM_F32 }, 5);
            Bind("prop_set_f32", new[] { WASM_I64, WASM_I32, WASM_F32 }, Array.Empty<byte>(), 6);
            Bind("prop_get_f64", new[] { WASM_I64, WASM_I32 }, new[] { WASM_F64 }, 7);
            Bind("prop_set_f64", new[] { WASM_I64, WASM_I32, WASM_F64 }, Array.Empty<byte>(), 8);
            Bind("prop_get_bool", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I32 }, 9);
            Bind("prop_set_bool", new[] { WASM_I64, WASM_I32, WASM_I32 }, Array.Empty<byte>(), 10);
            Bind("prop_get_str", new[] { WASM_I64, WASM_I32, WASM_I32, WASM_I32 }, new[] { WASM_I32 }, 11);
            Bind("prop_set_str", new[] { WASM_I64, WASM_I32, WASM_I32, WASM_I32 }, Array.Empty<byte>(), 12);
            Bind("actor_get_location", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I32 }, 13);
            Bind("actor_set_location", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I32 }, 14);
            Bind("actor_get_rotation", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I32 }, 15);
            Bind("actor_set_rotation", new[] { WASM_I64, WASM_I32 }, new[] { WASM_I32 }, 16);
            Bind("object_get_name", new[] { WASM_I64, WASM_I32, WASM_I32 }, new[] { WASM_I32 }, 17);
            Bind("log_info", new[] { WASM_I32, WASM_I32 }, Array.Empty<byte>(), 18);
            Bind("actor_get_loc_x", new[] { WASM_I64 }, new[] { WASM_F64 }, 19);
            Bind("actor_get_loc_y", new[] { WASM_I64 }, new[] { WASM_F64 }, 20);
            Bind("actor_get_loc_z", new[] { WASM_I64 }, new[] { WASM_F64 }, 21);
            Bind("actor_set_loc_xyz", new[] { WASM_I64, WASM_F64, WASM_F64, WASM_F64 }, new[] { WASM_I32 }, 22);
            Bind("actor_add_offset_xyz", new[] { WASM_I64, WASM_F64, WASM_F64, WASM_F64 }, new[] { WASM_I32 }, 23);
            Bind("actor_has_authority", new[] { WASM_I64 }, new[] { WASM_I32 }, 24);
            Bind("world_net_mode", new[] { WASM_I64 }, new[] { WASM_I32 }, 25);
            Bind("world_get_time_seconds", new[] { WASM_I64 }, new[] { WASM_F64 }, 26);
            Bind("actor_set_replicates", new[] { WASM_I64, WASM_I32, WASM_I32 }, new[] { WASM_I32 }, 27);
            Bind("actor_set_mesh_color", new[] { WASM_I64, WASM_F32, WASM_F32, WASM_F32, WASM_F32 }, new[] { WASM_I32 }, 27);
            Bind("actor_attach_static_mesh", new[] { WASM_I64, WASM_I32, WASM_I32, WASM_I32, WASM_I32, WASM_I32 }, new[] { WASM_I64 }, 28);
            Bind("world_find_actor_by_class", new[] { WASM_I64, WASM_I32, WASM_I32 }, new[] { WASM_I64 }, 28);
            Bind("world_draw_debug_line", new[] { WASM_I64, WASM_I32, WASM_F32, WASM_F32 }, Array.Empty<byte>(), 29);
            Bind("world_draw_debug_sphere", new[] { WASM_I64, WASM_I32, WASM_F32, WASM_F32, WASM_F32 }, Array.Empty<byte>(), 29);
            Bind("world_draw_debug_cylinder", new[] { WASM_I64, WASM_I32, WASM_F32, WASM_F32, WASM_F32 }, Array.Empty<byte>(), 29);

            ThrowIfErr(wasmtime_linker_instantiate(linker, ctx, module, out var instance, out var instTrap), "instantiate");
            ThrowIfTrap(instTrap, "instantiate");

            byte[] expBytes = Encoding.UTF8.GetBytes(exportName);
            WasmtimeExtern ext;
            fixed (byte* pe = expBytes)
            {
                if (!wasmtime_instance_export_get(ctx, in instance, pe, (nuint)expBytes.Length, out ext) || ext.Kind != 0)
                    throw new InvalidOperationException($"Export '{exportName}' not found.");
            }

            int extraCount = extraIntArgs?.Length ?? 0;
            bool passHandle = actorHandle != 0;
            int totalArgs = (passHandle ? 1 : 0) + extraCount;
            int bufLen = Math.Max(1, totalArgs);
            var buf = stackalloc WasmtimeValRaw[bufLen];
            int argPos = 0;
            if (passHandle) buf[argPos++].I64 = actorHandle;
            if (extraIntArgs != null)
            {
                for (int i = 0; i < extraIntArgs.Length; i++) buf[argPos++].I32 = extraIntArgs[i];
            }

            ThrowIfErr(wasmtime_func_call_unchecked(ctx, in ext.Func, buf, (nuint)bufLen, out var callTrap), exportName);
            ThrowIfTrap(callTrap, exportName);

            sw.Stop();
            return new MockUeRunResult
            {
                Ok = true,
                CompileMs = compileRes.TotalMs,
                RunMs = sw.Elapsed.TotalMilliseconds,
                ReturnI32 = returnKind == "i32" ? buf[0].I32 : 0,
                ReturnF64 = returnKind == "f64" ? buf[0].F64 : (returnKind == "f32" ? buf[0].F32 : (returnKind == "i32" ? buf[0].I32 : 0.0)),
                ActorLocation = new[] { actor.LocX, actor.LocY, actor.LocZ },
                Logs = hostState.Logs
            };
        }
        catch (Exception ex)
        {
            sw.Stop();
            return new MockUeRunResult
            {
                Ok = false,
                CompileMs = compileRes.TotalMs,
                RunMs = sw.Elapsed.TotalMilliseconds,
                Error = ex.Message,
                Logs = hostState.Logs
            };
        }
        finally
        {
            if (linker != IntPtr.Zero) wasmtime_linker_delete(linker);
            if (module != IntPtr.Zero) wasmtime_module_delete(module);
            if (store != IntPtr.Zero) wasmtime_store_delete(store);
            if (engine != IntPtr.Zero) wasm_engine_delete(engine);
            foreach (var h in pinnedHandles) if (h.IsAllocated) h.Free();
        }
    }

    private static void ThrowIfErr(IntPtr err, string ctx)
    {
        if (err == IntPtr.Zero) return;
        wasmtime_error_message(err, out var vec);
        string msg = Encoding.UTF8.GetString(new ReadOnlySpan<byte>(vec.Data, (int)vec.Size));
        wasm_byte_vec_delete(ref vec);
        wasmtime_error_delete(err);
        throw new InvalidOperationException($"Wasmtime error ({ctx}): {msg}");
    }

    private static void ThrowIfTrap(IntPtr trap, string ctx)
    {
        if (trap == IntPtr.Zero) return;
        wasm_trap_message(trap, out var vec);
        string msg = Encoding.UTF8.GetString(new ReadOnlySpan<byte>(vec.Data, (int)vec.Size));
        wasm_byte_vec_delete(ref vec);
        wasm_trap_delete(trap);
        throw new InvalidOperationException($"Wasmtime trap ({ctx}): {msg}");
    }
}
