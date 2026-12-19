using System.Runtime.InteropServices;
using System.Text;

namespace AvidScript2.Compiler.Tests;

/// <summary>
/// Direct P/Invoke harness into AvidScript's actual installed Wasmtime v45.0.0-avidscript.3 DLL
/// with WasmGC (DRC) + Wasm Exceptions + Typed Function References + Tail Calls enabled.
/// </summary>
public sealed unsafe class WasmtimeV45Instance : IDisposable
{
    private static IntPtr _libHandle;

    public static void EnsureLoaded(string dllPath)
    {
        if (_libHandle != IntPtr.Zero) return;
        _libHandle = NativeLibrary.Load(dllPath);
        NativeLibrary.SetDllImportResolver(typeof(WasmtimeV45Instance).Assembly, (name, _, _) =>
            name == "wasmtime" ? _libHandle : IntPtr.Zero);
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct WasmByteVec { public nuint Size; public byte* Data; }

    [StructLayout(LayoutKind.Sequential)]
    private struct WasmtimeInstance { public ulong StoreId; public nuint Private; }

    [StructLayout(LayoutKind.Sequential)]
    private struct WasmtimeFunc { public ulong StoreId; public IntPtr Private; }

    [StructLayout(LayoutKind.Explicit, Size = 32)]
    private struct WasmtimeExtern
    {
        [FieldOffset(0)] public byte Kind;
        [FieldOffset(8)] public WasmtimeFunc Func;
    }

    [StructLayout(LayoutKind.Explicit, Size = 16)]
    private struct WasmtimeValRaw
    {
        [FieldOffset(0)] public int I32;
        [FieldOffset(0)] public long I64;
        [FieldOffset(0)] public float F32;
        [FieldOffset(0)] public double F64;
    }

    [DllImport("wasmtime")] private static extern IntPtr wasm_config_new();
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_gc_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_exceptions_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_function_references_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_wasm_tail_call_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_epoch_interruption_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("wasmtime")] private static extern void wasmtime_config_strategy_set(IntPtr cfg, byte strategy);
    [DllImport("wasmtime")] private static extern void wasmtime_config_cranelift_opt_level_set(IntPtr cfg, byte level);
    [DllImport("wasmtime")] private static extern void avidscript_wasmtime_config_compiler_inlining_set(IntPtr cfg, byte mode);
    [DllImport("wasmtime")] private static extern void wasmtime_context_set_epoch_deadline(IntPtr ctx, ulong ticks);
    [DllImport("wasmtime")] private static extern IntPtr wasm_engine_new_with_config(IntPtr cfg);
    [DllImport("wasmtime")] private static extern void wasm_engine_delete(IntPtr engine);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_store_new(IntPtr engine, IntPtr data, IntPtr finalizer);
    [DllImport("wasmtime")] private static extern void wasmtime_store_delete(IntPtr store);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_store_context(IntPtr store);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_module_new(IntPtr engine, byte* bytes, nuint len, out IntPtr module);
    [DllImport("wasmtime")] private static extern void wasmtime_module_delete(IntPtr module);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_instance_new(IntPtr ctx, IntPtr module, IntPtr imports, nuint nimports, out WasmtimeInstance instance, out IntPtr trap);
    [DllImport("wasmtime")] [return: MarshalAs(UnmanagedType.I1)] private static extern bool wasmtime_instance_export_get(IntPtr ctx, in WasmtimeInstance instance, byte* name, nuint nameLen, out WasmtimeExtern item);
    [DllImport("wasmtime")] private static extern IntPtr wasmtime_func_call_unchecked(IntPtr ctx, in WasmtimeFunc func, WasmtimeValRaw* argsAndResults, nuint len, out IntPtr trap);
    [DllImport("wasmtime")] private static extern void wasmtime_error_message(IntPtr err, out WasmByteVec msg);
    [DllImport("wasmtime")] private static extern void wasmtime_error_delete(IntPtr err);
    [DllImport("wasmtime")] private static extern void wasm_trap_message(IntPtr trap, out WasmByteVec msg);
    [DllImport("wasmtime")] private static extern void wasm_trap_delete(IntPtr trap);
    [DllImport("wasmtime")] private static extern void wasm_byte_vec_delete(ref WasmByteVec vec);

    private IntPtr _engine;
    private IntPtr _store;
    private IntPtr _ctx;
    private IntPtr _module;
    private WasmtimeInstance _instance;

    public WasmtimeV45Instance(byte[] wasmBytes, bool useWinch = false, bool enableEpoch = false, bool optimizeForSpeed = true, bool enableInlining = false)
    {
        IntPtr cfg = wasm_config_new();
        wasmtime_config_wasm_gc_set(cfg, true);
        wasmtime_config_wasm_exceptions_set(cfg, true);
        wasmtime_config_wasm_function_references_set(cfg, true);
        wasmtime_config_wasm_tail_call_set(cfg, true);
        wasmtime_config_epoch_interruption_set(cfg, enableEpoch);
        if (useWinch)
        {
            wasmtime_config_strategy_set(cfg, 2); // WASMTIME_STRATEGY_WINCH = 2
        }
        else
        {
            wasmtime_config_strategy_set(cfg, 1); // WASMTIME_STRATEGY_CRANELIFT = 1
            wasmtime_config_cranelift_opt_level_set(cfg, (byte)(optimizeForSpeed ? 1 : 0));
            if (enableInlining) avidscript_wasmtime_config_compiler_inlining_set(cfg, 1);
        }

        _engine = wasm_engine_new_with_config(cfg);
        if (_engine == IntPtr.Zero) throw new InvalidOperationException("wasm_engine_new_with_config failed");

        _store = wasmtime_store_new(_engine, IntPtr.Zero, IntPtr.Zero);
        _ctx = wasmtime_store_context(_store);
        if (enableEpoch) wasmtime_context_set_epoch_deadline(_ctx, 1_000_000);

        fixed (byte* ptr = wasmBytes)
        {
            IntPtr err = wasmtime_module_new(_engine, ptr, (nuint)wasmBytes.Length, out _module);
            ThrowIfError(err, "wasmtime_module_new");
        }

        IntPtr instErr = wasmtime_instance_new(_ctx, _module, IntPtr.Zero, 0, out _instance, out IntPtr trap);
        ThrowIfError(instErr, "wasmtime_instance_new");
        ThrowIfTrap(trap, "wasmtime_instance_new");
    }

    public int CallI32(string exportName, params int[] args)
    {
        var func = GetExportFunc(exportName);
        int bufLen = Math.Max(1, args.Length);
        var buf = stackalloc WasmtimeValRaw[bufLen];
        for (int i = 0; i < args.Length; i++) buf[i].I32 = args[i];

        IntPtr err = wasmtime_func_call_unchecked(_ctx, in func, buf, (nuint)bufLen, out IntPtr trap);
        ThrowIfError(err, exportName);
        ThrowIfTrap(trap, exportName);
        return buf[0].I32;
    }

    public float CallF32(string exportName, params int[] args)
    {
        var func = GetExportFunc(exportName);
        int bufLen = Math.Max(1, args.Length);
        var buf = stackalloc WasmtimeValRaw[bufLen];
        for (int i = 0; i < args.Length; i++) buf[i].I32 = args[i];

        IntPtr err = wasmtime_func_call_unchecked(_ctx, in func, buf, (nuint)bufLen, out IntPtr trap);
        ThrowIfError(err, exportName);
        ThrowIfTrap(trap, exportName);
        return buf[0].F32;
    }

    private WasmtimeFunc GetExportFunc(string exportName)
    {
        byte[] utf8 = Encoding.UTF8.GetBytes(exportName);
        fixed (byte* p = utf8)
        {
            if (!wasmtime_instance_export_get(_ctx, in _instance, p, (nuint)utf8.Length, out var item) || item.Kind != 0)
                throw new InvalidOperationException($"Export function '{exportName}' not found");
            return item.Func;
        }
    }

    private static void ThrowIfError(IntPtr err, string context)
    {
        if (err == IntPtr.Zero) return;
        wasmtime_error_message(err, out var vec);
        string msg = Encoding.UTF8.GetString(new ReadOnlySpan<byte>(vec.Data, (int)vec.Size));
        wasm_byte_vec_delete(ref vec);
        wasmtime_error_delete(err);
        throw new InvalidOperationException($"Wasmtime error in {context}: {msg}");
    }

    private static void ThrowIfTrap(IntPtr trap, string context)
    {
        if (trap == IntPtr.Zero) return;
        wasm_trap_message(trap, out var vec);
        string msg = Encoding.UTF8.GetString(new ReadOnlySpan<byte>(vec.Data, (int)vec.Size));
        wasm_byte_vec_delete(ref vec);
        wasm_trap_delete(trap);
        throw new InvalidOperationException($"Wasmtime trap in {context}: {msg}");
    }

    public void Dispose()
    {
        if (_module != IntPtr.Zero) { wasmtime_module_delete(_module); _module = IntPtr.Zero; }
        if (_store != IntPtr.Zero) { wasmtime_store_delete(_store); _store = IntPtr.Zero; }
        if (_engine != IntPtr.Zero) { wasm_engine_delete(_engine); _engine = IntPtr.Zero; }
    }
}
