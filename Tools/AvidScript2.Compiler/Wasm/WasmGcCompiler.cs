using System.Reflection;
using System.Reflection.Metadata;
using System.Text;
using System.Text.Json;
using AvidScript2.Compiler.Frontend;
using AvidScript2.Compiler.Metadata;

namespace AvidScript2.Compiler.Wasm;

public sealed class WasmGcCompiler
{
    private readonly WasmModulePlan _plan;
    private readonly IReadOnlyList<DynamicUeClassMetadata> _ueClasses;
    private readonly PortablePdbDebugMap? _debugMap;

    public WasmGcCompiler(WasmModulePlan plan, IReadOnlyList<DynamicUeClassMetadata> ueClasses, PortablePdbDebugMap? debugMap = null)
    {
        _plan = plan;
        _ueClasses = ueClasses;
        _debugMap = debugMap;
    }

    public byte[] CompileModule()
    {
        // Compile all defined function bodies first (may intern extra helper func types if needed)
        var definedFuncTypes = new List<int>();
        var definedBodies = new List<WasmByteBuffer>();

        // 1. Defined CIL methods
        foreach (var m in _plan.DefinedMethods)
        {
            definedFuncTypes.Add(m.FuncTypeIdx);
            definedBodies.Add(CompileCilMethod(m));
        }

        // 2. Struct value-type helpers (new_default, clone, reset, copy)
        int fnVoidToObj = _plan.InternFuncType(new WasmFuncSig(Array.Empty<WasmValType>(), new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }));
        int fnObjToObj = _plan.InternFuncType(new WasmFuncSig(new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }, new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }));
        int fnObjToVoid = _plan.InternFuncType(new WasmFuncSig(new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }, Array.Empty<WasmValType>()));
        int fnObjObjToVoid = _plan.InternFuncType(new WasmFuncSig(new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx), WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }, Array.Empty<WasmValType>()));

        foreach (var st in _plan.Structs.Values)
        {
            if (st.CilType.Kind != CilTypeKind.Struct) continue;
            definedFuncTypes.Add(fnVoidToObj);
            definedBodies.Add(EmitStructNewDefault(st));
            definedFuncTypes.Add(fnObjToObj);
            definedBodies.Add(EmitStructClone(st));
            definedFuncTypes.Add(fnObjToVoid);
            definedBodies.Add(EmitStructReset(st));
            definedFuncTypes.Add(fnObjObjToVoid);
            definedBodies.Add(EmitStructCopy(st));
        }

        // 3. Lazy .cctor ensure helpers
        int fnVoidToVoid = _plan.InternFuncType(new WasmFuncSig(Array.Empty<WasmValType>(), Array.Empty<WasmValType>()));
        foreach (var kv in _plan.CctorGuardGlobals)
        {
            definedFuncTypes.Add(fnVoidToVoid);
            definedBodies.Add(EmitCctorEnsure(kv.Key, kv.Value));
        }

        // 4. Virtual / interface dispatchers
        foreach (var disp in _plan.VirtualDispatches.Values)
        {
            definedFuncTypes.Add(disp.FuncTypeIdx);
            definedBodies.Add(EmitVirtualDispatcher(disp));
        }

        // 5. Static delegate trampolines (drop unused target param)
        foreach (var m in _plan.Methods.Values)
        {
            if (m.DelegateTrampolineSlot > 0 && m.IsStatic)
            {
                var delSig = _plan.BuildWasmMethodSig(m.Signature, isStatic: false);
                definedFuncTypes.Add(_plan.InternFuncType(delSig));
                definedBodies.Add(EmitStaticDelegateTrampoline(m, delSig));
            }
        }

        // 6. Delegate multicast invokers
        foreach (var inv in _plan.DelegateInvokers.Values)
        {
            definedFuncTypes.Add(_plan.InternFuncType(inv.DelSig));
            definedBodies.Add(EmitDelegateInvoker(inv.CallIndirectTypeIdx, inv.DelSig));
        }

        // 7. String.Concat & String.Equals intrinsics
        int fnObjObjToObj = _plan.InternFuncType(new WasmFuncSig(
            new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx), WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) },
            new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }));
        int fnObjObjToI32 = _plan.InternFuncType(new WasmFuncSig(
            new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx), WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) },
            new[] { WasmValType.I32 }));

        definedFuncTypes.Add(fnObjObjToObj);
        definedBodies.Add(EmitStringConcat());
        definedFuncTypes.Add(fnObjObjToI32);
        definedBodies.Add(EmitStringEquals());
        if (_plan.UsesStringFromChars)
        {
            int fnObjI32I32ToObj = _plan.InternFuncType(new WasmFuncSig(
                new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx), WasmValType.I32, WasmValType.I32 },
                new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }));
            definedFuncTypes.Add(fnObjI32I32ToObj);
            definedBodies.Add(EmitStringFromChars());
        }
        if (_plan.UsesLinearMemory)
        {
            int fnI32I32ToObj = _plan.InternFuncType(new WasmFuncSig(
                new[] { WasmValType.I32, WasmValType.I32 },
                new[] { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) }));
            definedFuncTypes.Add(fnI32I32ToObj);
            definedBodies.Add(EmitReadStringFromScratch());
        }

        // Assemble final WASM binary in strict WebAssembly 3.0 section order
        var wasm = new WasmByteBuffer(8192);
        wasm.WriteBytes(new byte[] { 0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00 });

        // Allocate standalone top-level func types for host imports OUTSIDE the GC rec group.
        // Under WasmGC isorecursive typing, a func type inside a multi-type rec group is distinct
        // from a standalone host func type created via wasm_functype_new.
        var standaloneImportTypes = new List<WasmFuncSig>();
        var standaloneImportTypeMap = new Dictionary<string, int>(StringComparer.Ordinal);
        int baseStandaloneIdx = _plan.RecTypeWriters.Count;
        foreach (var imp in _plan.ImportedMethods)
        {
            var sig = _plan.BuildWasmMethodSig(imp.Signature, imp.IsStatic);
            if (!standaloneImportTypeMap.TryGetValue(sig.SigKey, out int typeIdx))
            {
                typeIdx = baseStandaloneIdx + standaloneImportTypes.Count;
                standaloneImportTypes.Add(sig);
                standaloneImportTypeMap[sig.SigKey] = typeIdx;
            }
            imp.FuncTypeIdx = typeIdx;
        }

        // Section 1: Type (1 GC rec group + N standalone host import func types)
        {
            var sec = new WasmByteBuffer(1024);
            sec.WriteUleb32(1 + standaloneImportTypes.Count);
            sec.WriteByte(0x4E); // rec group for GC types & internal func types
            sec.WriteUleb32(_plan.RecTypeWriters.Count);
            foreach (var w in _plan.RecTypeWriters) w(sec);
            foreach (var sig in standaloneImportTypes)
            {
                sec.WriteByte(0x60);
                sec.WriteUleb32(sig.Params.Length);
                foreach (var p in sig.Params) p.WriteTo(sec);
                sec.WriteUleb32(sig.Results.Length);
                foreach (var r in sig.Results) r.WriteTo(sec);
            }
            wasm.WriteSection(1, sec);
        }

        // Section 2: Import
        if (_plan.ImportedMethods.Count > 0)
        {
            var sec = new WasmByteBuffer(256);
            sec.WriteUleb32(_plan.ImportedMethods.Count);
            foreach (var imp in _plan.ImportedMethods)
            {
                sec.WriteUtf8String(imp.ImportInfo!.Value.Module);
                sec.WriteUtf8String(imp.ImportInfo!.Value.Name);
                sec.WriteByte(0x00); // func import
                sec.WriteUleb32(imp.FuncTypeIdx);
            }
            wasm.WriteSection(2, sec);
        }

        // Section 3: Function
        {
            var sec = new WasmByteBuffer(definedFuncTypes.Count * 2 + 8);
            sec.WriteUleb32(definedFuncTypes.Count);
            foreach (int tidx in definedFuncTypes) sec.WriteUleb32(tidx);
            wasm.WriteSection(3, sec);
        }

        // Section 4: Table (delegate funcref table if any delegate target or invoker exists)
        if (_plan.FuncTableEntries.Count > 0 || _plan.DelegateInvokers.Count > 0)
        {
            var sec = new WasmByteBuffer(16);
            sec.WriteUleb32(1);
            sec.WriteByte(0x70); // funcref
            sec.WriteByte(0x00); // min only
            sec.WriteUleb32(1 + _plan.FuncTableEntries.Count);
            wasm.WriteSection(4, sec);
        }

        // Section 5: Memory (4 pages = 256 KiB scratch + data-oriented batch buffer when UeScratch is used)
        if (_plan.UsesLinearMemory)
        {
            var sec = new WasmByteBuffer(8);
            sec.WriteUleb32(1);
            sec.WriteByte(0x00); // min only
            sec.WriteUleb32(4);  // 4 pages (256 KiB: 64 KiB scalar/reflect scratch + 192 KiB batch lane)
            wasm.WriteSection(5, sec);
        }

        // Section 13 (0x0D): Tag (MUST precede Global section!)
        {
            var sec = new WasmByteBuffer(8);
            sec.WriteUleb32(1); // 1 exception tag (tag 0)
            sec.WriteByte(0x00); // exception attribute
            sec.WriteUleb32(WasmModulePlan.ExnTagFuncTypeIdx);
            wasm.WriteSection(13, sec);
        }

        // Section 6: Global (static fields + cctor guards)
        if (_plan.TotalGlobals > 0)
        {
            var globalTypes = new WasmValType[_plan.TotalGlobals];
            for (int i = 0; i < globalTypes.Length; i++) globalTypes[i] = WasmValType.I32;
            foreach (var sf in _plan.StaticFields.Values) globalTypes[sf.GlobalIdx] = sf.WasmType;
            foreach (var g in _plan.CctorGuardGlobals.Values) globalTypes[g] = WasmValType.I32;

            var sec = new WasmByteBuffer(_plan.TotalGlobals * 8 + 8);
            sec.WriteUleb32(_plan.TotalGlobals);
            for (int i = 0; i < _plan.TotalGlobals; i++)
            {
                var gt = globalTypes[i];
                gt.WriteTo(sec);
                sec.WriteByte(0x01); // mutable
                EmitDefaultInitConst(sec, gt);
                sec.EmitEnd();
            }
            wasm.WriteSection(6, sec);
        }

        // Section 7: Export
        {
            var exports = _plan.DefinedMethods.Where(m => m.ExportName != null).ToList();
            int exportCount = exports.Count + (_plan.UsesLinearMemory ? 1 : 0);
            var sec = new WasmByteBuffer(exportCount * 24 + 16);
            sec.WriteUleb32(exportCount);
            foreach (var exp in exports)
            {
                sec.WriteUtf8String(exp.ExportName!);
                sec.WriteByte(0x00); // func
                sec.WriteUleb32(exp.FuncIdx);
            }
            if (_plan.UsesLinearMemory)
            {
                sec.WriteUtf8String("memory");
                sec.WriteByte(0x02); // memory
                sec.WriteUleb32(0);
            }
            wasm.WriteSection(7, sec);
        }

        // Section 9: Element (populate delegate funcref table at offset 1)
        if (_plan.FuncTableEntries.Count > 0)
        {
            var sec = new WasmByteBuffer(_plan.FuncTableEntries.Count * 4 + 16);
            sec.WriteUleb32(1); // 1 segment
            sec.WriteByte(0x00); // active segment, table 0
            sec.EmitI32Const(1);
            sec.EmitEnd();
            sec.WriteUleb32(_plan.FuncTableEntries.Count);
            foreach (int fIdx in _plan.FuncTableEntries) sec.WriteUleb32(fIdx);
            wasm.WriteSection(9, sec);
        }

        // Section 12 (0x0C): DataCount (required for array.new_data)
        if (_plan.PassiveDataSegments.Count > 0)
        {
            var sec = new WasmByteBuffer(8);
            sec.WriteUleb32(_plan.PassiveDataSegments.Count);
            wasm.WriteSection(12, sec);
        }

        // Section 10: Code
        {
            var sec = new WasmByteBuffer(4096);
            sec.WriteUleb32(definedBodies.Count);
            foreach (var body in definedBodies)
            {
                sec.WriteUleb32(body.Length);
                sec.WriteBuffer(body);
            }
            wasm.WriteSection(10, sec);
        }

        // Section 11: Data (passive UTF-16 string literal segments)
        if (_plan.PassiveDataSegments.Count > 0)
        {
            var sec = new WasmByteBuffer(1024);
            sec.WriteUleb32(_plan.PassiveDataSegments.Count);
            foreach (var seg in _plan.PassiveDataSegments)
            {
                sec.WriteByte(0x01); // passive
                sec.WriteUleb32(seg.Length);
                sec.WriteBytes(seg);
            }
            wasm.WriteSection(11, sec);
        }

        // Section 0: Custom metadata for UE Dynamic UClass registration
        if (_ueClasses.Count > 0)
        {
            byte[] metaJson = JsonSerializer.SerializeToUtf8Bytes(new
            {
                schema = "avidscript2.dynamic_types.v1",
                classes = _ueClasses
            });
            wasm.WriteCustomSection("avidscript2.dynamic_types", metaJson);
        }

        // Section 0: Custom Portable PDB debug source map when compiled with enableDebug
        if (_debugMap != null && _debugMap.Methods.Count > 0)
        {
            wasm.WriteCustomSection("avidscript2.debug_map", _debugMap.ToCustomSectionUtf8Json());
        }

        return wasm.ToArray();
    }

    private static void EmitDefaultInitConst(WasmByteBuffer b, WasmValType vt)
    {
        switch (vt.Kind)
        {
            case WasmKind.I32: b.EmitI32Const(0); break;
            case WasmKind.I64: b.EmitI64Const(0); break;
            case WasmKind.F32: b.EmitF32Const(0f); break;
            case WasmKind.F64: b.EmitF64Const(0.0); break;
            case WasmKind.RefNull: b.EmitRefNull(vt.TypeIdx); break;
            default: throw new NotSupportedException($"No default const for {vt}");
        }
    }

    // ==================== Struct & Runtime Helper Emitters ====================

    private WasmByteBuffer EmitStructNewDefault(WasmStructInfo st)
    {
        var b = new WasmByteBuffer(64);
        b.WriteUleb32(0); // 0 locals
        b.EmitI32Const(st.TypeId);
        foreach (var f in st.AllFields)
        {
            if (f.FieldType.Kind == CilTypeKind.Struct)
            {
                b.EmitCall(_plan.Structs[f.FieldType.Key].NewDefaultFuncIdx);
            }
            else
            {
                EmitDefaultInitConst(b, f.StorageType.Kind is WasmKind.I8 or WasmKind.I16 ? WasmValType.I32 : f.StorageType);
            }
        }
        b.EmitStructNew(st.WasmTypeIdx);
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStructClone(WasmStructInfo st)
    {
        var b = new WasmByteBuffer(96);
        // param 0: (ref null Object); local 1: (ref null st.WasmTypeIdx)
        b.WriteUleb32(1);
        b.WriteUleb32(1);
        WasmValType.RefNull(st.WasmTypeIdx).WriteTo(b);

        b.EmitLocalGet(0);
        b.EmitRefIsNull();
        b.EmitIfVoid();
        b.EmitCall(st.NewDefaultFuncIdx);
        b.EmitReturn();
        b.EmitEnd();

        b.EmitLocalGet(0);
        b.EmitRefCastNull(st.WasmTypeIdx);
        b.EmitLocalSet(1);

        b.EmitI32Const(st.TypeId);
        foreach (var f in st.AllFields)
        {
            b.EmitLocalGet(1);
            EmitStructGetField(b, st.WasmTypeIdx, f);
            if (f.FieldType.Kind == CilTypeKind.Struct)
            {
                b.EmitCall(_plan.Structs[f.FieldType.Key].CloneFuncIdx);
            }
        }
        b.EmitStructNew(st.WasmTypeIdx);
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStructReset(WasmStructInfo st)
    {
        var b = new WasmByteBuffer(96);
        // param 0: (ref null Object); local 1: (ref null st.WasmTypeIdx)
        b.WriteUleb32(1);
        b.WriteUleb32(1);
        WasmValType.RefNull(st.WasmTypeIdx).WriteTo(b);

        b.EmitLocalGet(0);
        b.EmitRefIsNull();
        b.EmitIfVoid();
        b.EmitReturn();
        b.EmitEnd();

        b.EmitLocalGet(0);
        b.EmitRefCastNull(st.WasmTypeIdx);
        b.EmitLocalSet(1);

        foreach (var f in st.AllFields)
        {
            b.EmitLocalGet(1);
            if (f.FieldType.Kind == CilTypeKind.Struct)
                b.EmitCall(_plan.Structs[f.FieldType.Key].NewDefaultFuncIdx);
            else
                EmitDefaultInitConst(b, f.StorageType.Kind is WasmKind.I8 or WasmKind.I16 ? WasmValType.I32 : f.StorageType);
            b.EmitStructSet(st.WasmTypeIdx, f.WasmFieldIndex);
        }
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStructCopy(WasmStructInfo st)
    {
        var b = new WasmByteBuffer(96);
        // param 0: dst, param 1: src; locals 2,3: typed dst/src
        b.WriteUleb32(1);
        b.WriteUleb32(2);
        WasmValType.RefNull(st.WasmTypeIdx).WriteTo(b);

        b.EmitLocalGet(0);
        b.EmitRefCastNull(st.WasmTypeIdx);
        b.EmitLocalSet(2);

        b.EmitLocalGet(1);
        b.EmitRefIsNull();
        b.EmitIfVoid();
        b.EmitLocalGet(0);
        b.EmitCall(st.ResetFuncIdx);
        b.EmitReturn();
        b.EmitEnd();

        b.EmitLocalGet(1);
        b.EmitRefCastNull(st.WasmTypeIdx);
        b.EmitLocalSet(3);

        foreach (var f in st.AllFields)
        {
            b.EmitLocalGet(2);
            b.EmitLocalGet(3);
            EmitStructGetField(b, st.WasmTypeIdx, f);
            if (f.FieldType.Kind == CilTypeKind.Struct)
                b.EmitCall(_plan.Structs[f.FieldType.Key].CloneFuncIdx);
            b.EmitStructSet(st.WasmTypeIdx, f.WasmFieldIndex);
        }
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitCctorEnsure(string typeKey, int guardGlobal)
    {
        var b = new WasmByteBuffer(32);
        b.WriteUleb32(0);
        b.EmitGlobalGet(guardGlobal);
        b.EmitIfVoid();
        b.EmitReturn();
        b.EmitEnd();
        b.EmitI32Const(1);
        b.EmitGlobalSet(guardGlobal);

        // Find .cctor method for this typeKey
        var cctor = _plan.DefinedMethods.FirstOrDefault(m => m.Key.DeclaringType.Key == typeKey && m.Key.MethodName == ".cctor");
        if (cctor != null)
        {
            b.EmitCall(cctor.FuncIdx);
        }
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitVirtualDispatcher(WasmVirtualDispatchInfo disp)
    {
        var b = new WasmByteBuffer(128);
        // local tid = param0.type_id
        b.WriteUleb32(1);
        b.WriteUleb32(1);
        WasmValType.I32.WriteTo(b);

        int tidLocal = disp.Signature.Params.Length;
        b.EmitLocalGet(0);
        b.EmitStructGet(WasmModulePlan.ObjectTypeIdx, 0);
        b.EmitLocalSet(tidLocal);

        foreach (var impl in disp.Implementations)
        {
            b.EmitLocalGet(tidLocal);
            b.EmitI32Const(impl.TypeId);
            b.WriteByte(0x46); // i32.eq
            b.EmitIfVoid();
            for (int i = 0; i < disp.Signature.Params.Length; i++) b.EmitLocalGet(i);
            b.EmitCall(impl.Impl.FuncIdx);
            b.EmitReturn();
            b.EmitEnd();
        }

        // Fallback: if TargetMethod itself is concrete (non-abstract), call it; else unreachable
        if (_plan.Methods.TryGetValue(disp.TargetMethod.Key, out var baseM) && baseM.FuncIdx >= 0 && !baseM.IsAbstract)
        {
            for (int i = 0; i < disp.Signature.Params.Length; i++) b.EmitLocalGet(i);
            b.EmitCall(baseM.FuncIdx);
            b.EmitReturn();
        }
        else
        {
            b.EmitUnreachable();
        }
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStaticDelegateTrampoline(WasmMethodInfo m, WasmFuncSig delSig)
    {
        var b = new WasmByteBuffer(32);
        b.WriteUleb32(0);
        // Skip param 0 (unused delegate target), forward params 1..N
        for (int i = 1; i < delSig.Params.Length; i++) b.EmitLocalGet(i);
        b.EmitCall(m.FuncIdx);
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitDelegateInvoker(int callIndirectTypeIdx, WasmFuncSig delSig)
    {
        var b = new WasmByteBuffer(96);
        // param 0 = delegate (ref null Object), params 1..N = args
        // local cur = (ref null Delegate)
        int curLocal = delSig.Params.Length;
        b.WriteUleb32(1);
        b.WriteUleb32(1);
        WasmValType.RefNull(WasmModulePlan.DelegateTypeIdx).WriteTo(b);

        b.EmitLocalGet(0);
        b.EmitRefCastNull(WasmModulePlan.DelegateTypeIdx);
        b.EmitLocalSet(curLocal);

        if (delSig.Results.Length == 0)
        {
            // Multicast loop for void delegates
            b.EmitBlockVoid();
            b.EmitLoopVoid();
            b.EmitLocalGet(curLocal);
            b.EmitRefIsNull();
            b.EmitBrIf(1);

            b.EmitLocalGet(curLocal);
            b.EmitStructGet(WasmModulePlan.DelegateTypeIdx, 1); // target
            for (int i = 1; i < delSig.Params.Length; i++) b.EmitLocalGet(i);
            b.EmitLocalGet(curLocal);
            b.EmitStructGet(WasmModulePlan.DelegateTypeIdx, 2); // table_slot
            b.EmitCallIndirect(callIndirectTypeIdx);

            b.EmitLocalGet(curLocal);
            b.EmitStructGet(WasmModulePlan.DelegateTypeIdx, 3); // next
            b.EmitLocalSet(curLocal);
            b.EmitBr(0);
            b.EmitEnd();
            b.EmitEnd();
        }
        else
        {
            // Single/last result delegate
            b.EmitLocalGet(curLocal);
            b.EmitStructGet(WasmModulePlan.DelegateTypeIdx, 1); // target
            for (int i = 1; i < delSig.Params.Length; i++) b.EmitLocalGet(i);
            b.EmitLocalGet(curLocal);
            b.EmitStructGet(WasmModulePlan.DelegateTypeIdx, 2); // table_slot
            b.EmitCallIndirect(callIndirectTypeIdx);
        }
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitReadStringFromScratch()
    {
        // param 0: byteOffset (i32), param 1: charCount (i32) -> (ref null Object)
        var b = new WasmByteBuffer(128);
        // locals: 2: arr (ref null CharArr), 3: i (i32)
        b.WriteUleb32(2);
        b.WriteUleb32(1); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b); // local 2
        b.WriteUleb32(1); WasmValType.I32.WriteTo(b); // local 3

        // arr = array.new_default(charCount)
        b.EmitLocalGet(1);
        b.EmitArrayNewDefault(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalSet(2);

        // for (i = 0; i < charCount; i++) arr[i] = i32.load16_u(byteOffset + (i << 1))
        b.EmitI32Const(0); b.EmitLocalSet(3);
        b.EmitBlockVoid(); b.EmitLoopVoid();
        b.EmitLocalGet(3); b.EmitLocalGet(1); b.WriteByte(0x4E); b.EmitBrIf(1); // i >= charCount
        b.EmitLocalGet(2);
        b.EmitLocalGet(3);
        b.EmitLocalGet(0);
        b.EmitLocalGet(3); b.EmitI32Const(1); b.WriteByte(0x74); // i << 1
        b.WriteByte(0x6A); // byteOffset + (i << 1)
        b.WriteByte(0x2F); b.WriteUleb32(0); b.WriteUleb32(0); // i32.load16_u
        b.EmitArraySet(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalGet(3); b.EmitI32Const(1); b.WriteByte(0x6A); b.EmitLocalSet(3);
        b.EmitBr(0);
        b.EmitEnd(); b.EmitEnd();

        // return struct.new String(type_id=2, arr as non-null)
        b.EmitI32Const(2);
        b.EmitLocalGet(2);
        b.EmitRefAsNonNull();
        b.EmitStructNew(WasmModulePlan.StringTypeIdx);
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStringConcat()
    {
        // param 0: a (ref null Object), param 1: b (ref null Object) -> (ref null Object)
        var b = new WasmByteBuffer(256);
        // locals: 2: arrA (ref null CharArr), 3: arrB (ref null CharArr), 4: lenA i32, 5: lenB i32, 6: res (ref null CharArr), 7: i i32
        b.WriteUleb32(3);
        b.WriteUleb32(2); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b); // 2, 3
        b.WriteUleb32(2); WasmValType.I32.WriteTo(b); // 4, 5
        b.WriteUleb32(1); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b); // 6 -> wait: need local 7 too!
        // Rewrite cleanly with 4 groups:
        b = new WasmByteBuffer(256);
        b.WriteUleb32(4);
        b.WriteUleb32(2); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b); // 2, 3
        b.WriteUleb32(2); WasmValType.I32.WriteTo(b); // 4, 5
        b.WriteUleb32(1); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b); // 6
        b.WriteUleb32(1); WasmValType.I32.WriteTo(b); // 7

        // lenA
        b.EmitLocalGet(0); b.EmitRefIsNull(); b.WriteByte(0x45); // !is_null
        b.EmitIfVoid();
        b.EmitLocalGet(0); b.EmitRefCastNull(WasmModulePlan.StringTypeIdx); b.EmitStructGet(WasmModulePlan.StringTypeIdx, 1);
        b.EmitLocalTee(2); b.EmitArrayLen(); b.EmitLocalSet(4);
        b.EmitEnd();

        // lenB
        b.EmitLocalGet(1); b.EmitRefIsNull(); b.WriteByte(0x45);
        b.EmitIfVoid();
        b.EmitLocalGet(1); b.EmitRefCastNull(WasmModulePlan.StringTypeIdx); b.EmitStructGet(WasmModulePlan.StringTypeIdx, 1);
        b.EmitLocalTee(3); b.EmitArrayLen(); b.EmitLocalSet(5);
        b.EmitEnd();

        // res = array.new_default(lenA + lenB)
        b.EmitLocalGet(4); b.EmitLocalGet(5); b.WriteByte(0x6A); // i32.add
        b.EmitArrayNewDefault(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalSet(6);

        // copy A
        b.EmitI32Const(0); b.EmitLocalSet(7);
        b.EmitBlockVoid(); b.EmitLoopVoid();
        b.EmitLocalGet(7); b.EmitLocalGet(4); b.WriteByte(0x4E); b.EmitBrIf(1); // i >= lenA
        b.EmitLocalGet(6); b.EmitLocalGet(7); b.EmitLocalGet(2); b.EmitLocalGet(7); b.EmitArrayGetU(WasmModulePlan.CharArrayTypeIdx);
        b.EmitArraySet(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalGet(7); b.EmitI32Const(1); b.WriteByte(0x6A); b.EmitLocalSet(7);
        b.EmitBr(0);
        b.EmitEnd(); b.EmitEnd();

        // copy B
        b.EmitI32Const(0); b.EmitLocalSet(7);
        b.EmitBlockVoid(); b.EmitLoopVoid();
        b.EmitLocalGet(7); b.EmitLocalGet(5); b.WriteByte(0x4E); b.EmitBrIf(1); // i >= lenB
        b.EmitLocalGet(6); b.EmitLocalGet(4); b.EmitLocalGet(7); b.WriteByte(0x6A);
        b.EmitLocalGet(3); b.EmitLocalGet(7); b.EmitArrayGetU(WasmModulePlan.CharArrayTypeIdx);
        b.EmitArraySet(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalGet(7); b.EmitI32Const(1); b.WriteByte(0x6A); b.EmitLocalSet(7);
        b.EmitBr(0);
        b.EmitEnd(); b.EmitEnd();

        // return struct.new String(type_id=2, ref.as_non_null(res))
        b.EmitI32Const(2);
        b.EmitLocalGet(6);
        b.EmitRefAsNonNull();
        b.EmitStructNew(WasmModulePlan.StringTypeIdx);
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStringEquals()
    {
        var b = new WasmByteBuffer(256);
        // params: 0=a, 1=b; locals: 2=arrA, 3=arrB, 4=len, 5=i
        b.WriteUleb32(2);
        b.WriteUleb32(2); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b);
        b.WriteUleb32(2); WasmValType.I32.WriteTo(b);

        // ref.eq(a, b) -> true
        b.EmitLocalGet(0); b.EmitLocalGet(1); b.EmitRefEq();
        b.EmitIfVoid(); b.EmitI32Const(1); b.EmitReturn(); b.EmitEnd();

        // either null -> false
        b.EmitLocalGet(0); b.EmitRefIsNull(); b.EmitLocalGet(1); b.EmitRefIsNull(); b.WriteByte(0x72); // i32.or
        b.EmitIfVoid(); b.EmitI32Const(0); b.EmitReturn(); b.EmitEnd();

        b.EmitLocalGet(0); b.EmitRefCastNull(WasmModulePlan.StringTypeIdx); b.EmitStructGet(WasmModulePlan.StringTypeIdx, 1); b.EmitLocalSet(2);
        b.EmitLocalGet(1); b.EmitRefCastNull(WasmModulePlan.StringTypeIdx); b.EmitStructGet(WasmModulePlan.StringTypeIdx, 1); b.EmitLocalSet(3);

        b.EmitLocalGet(2); b.EmitArrayLen(); b.EmitLocalTee(4);
        b.EmitLocalGet(3); b.EmitArrayLen(); b.WriteByte(0x47); // i32.ne
        b.EmitIfVoid(); b.EmitI32Const(0); b.EmitReturn(); b.EmitEnd();

        b.EmitI32Const(0); b.EmitLocalSet(5);
        b.EmitBlockVoid(); b.EmitLoopVoid();
        b.EmitLocalGet(5); b.EmitLocalGet(4); b.WriteByte(0x4E); b.EmitBrIf(1);
        b.EmitLocalGet(2); b.EmitLocalGet(5); b.EmitArrayGetU(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalGet(3); b.EmitLocalGet(5); b.EmitArrayGetU(WasmModulePlan.CharArrayTypeIdx);
        b.WriteByte(0x47); // i32.ne
        b.EmitIfVoid(); b.EmitI32Const(0); b.EmitReturn(); b.EmitEnd();
        b.EmitLocalGet(5); b.EmitI32Const(1); b.WriteByte(0x6A); b.EmitLocalSet(5);
        b.EmitBr(0);
        b.EmitEnd(); b.EmitEnd();

        b.EmitI32Const(1);
        b.EmitEnd();
        return b;
    }

    private WasmByteBuffer EmitStringFromChars()
    {
        var charArrInfo = _plan.GetArrayInfo(CilType.Char);
        var b = new WasmByteBuffer(160);
        // params: 0=charArrObj(ref null 0), 1=start(i32), 2=len(i32)
        // locals: 3=rawSrc(ref null rawCharArr), 4=dst(ref null CharArrayTypeIdx), 5=i(i32)
        b.WriteUleb32(3);
        b.WriteUleb32(1); WasmValType.RefNull(charArrInfo.RawArrayTypeIdx).WriteTo(b);
        b.WriteUleb32(1); WasmValType.RefNull(WasmModulePlan.CharArrayTypeIdx).WriteTo(b);
        b.WriteUleb32(1); WasmValType.I32.WriteTo(b);

        // dst = array.new_default(len)
        b.EmitLocalGet(2);
        b.EmitArrayNewDefault(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalSet(4);

        // if (charArrObj != null && len > 0)
        b.EmitLocalGet(0); b.EmitRefIsNull(); b.WriteByte(0x45); // !is_null
        b.EmitLocalGet(2); b.EmitI32Const(0); b.WriteByte(0x4A); // len > 0 (i32.gt_s)
        b.WriteByte(0x71); // i32.and
        b.EmitIfVoid();
        b.EmitLocalGet(0); b.EmitRefCastNull(charArrInfo.WrapperStructTypeIdx); b.EmitStructGet(charArrInfo.WrapperStructTypeIdx, 1);
        b.EmitLocalSet(3);
        b.EmitI32Const(0); b.EmitLocalSet(5);
        b.EmitBlockVoid(); b.EmitLoopVoid();
        b.EmitLocalGet(5); b.EmitLocalGet(2); b.WriteByte(0x4E); b.EmitBrIf(1); // i >= len
        b.EmitLocalGet(4); b.EmitLocalGet(5);
        b.EmitLocalGet(3); b.EmitLocalGet(1); b.EmitLocalGet(5); b.WriteByte(0x6A); // start + i
        b.EmitArrayGetU(charArrInfo.RawArrayTypeIdx);
        b.EmitArraySet(WasmModulePlan.CharArrayTypeIdx);
        b.EmitLocalGet(5); b.EmitI32Const(1); b.WriteByte(0x6A); b.EmitLocalSet(5);
        b.EmitBr(0);
        b.EmitEnd(); b.EmitEnd();
        b.EmitEnd();

        b.EmitI32Const(2);
        b.EmitLocalGet(4);
        b.EmitRefAsNonNull();
        b.EmitStructNew(WasmModulePlan.StringTypeIdx);
        b.EmitEnd();
        return b;
    }

    private static void EmitStructGetField(WasmByteBuffer b, int structTypeIdx, WasmFieldLayout f)
    {
        if (f.StorageType.Kind is WasmKind.I8 or WasmKind.I16)
        {
            if (f.FieldType.IsSignedSmallInt) b.EmitStructGetS(structTypeIdx, f.WasmFieldIndex);
            else b.EmitStructGetU(structTypeIdx, f.WasmFieldIndex);
        }
        else
        {
            b.EmitStructGet(structTypeIdx, f.WasmFieldIndex);
        }
    }

    // ==================== CIL Method -> Hierarchical try_table + br_table Compiler ====================

    private sealed class BasicBlock
    {
        public int Id;
        public int StartOffset;
        public int EndOffset;
        public List<CilInstruction> Instructions { get; } = new();
        public List<WasmValType>? EntryStack;
    }

    private sealed class RegionNode
    {
        public int StartOffset;
        public int EndOffset;
        public bool IsTryCatchGroup;
        public bool IsTryFinallyGroup;
        public List<int> DirectBlocks { get; } = new();
        public List<RegionNode> ChildGroups { get; } = new();
        // For TryCatchGroup:
        public RegionNode? TryBody;
        public List<(CilType CatchType, int HandlerStartBlock, RegionNode HandlerBody)> CatchClauses { get; } = new();
        public int CatchExnLocal = -1;
        // For TryFinallyGroup:
        public int FinallyEntryBlock = -1;
        public RegionNode? FinallyBody;
        public int FinHasExnLocal = -1;
        public int FinExnLocal = -1;
        public int FinLeavePcLocal = -1;

        public HashSet<int> CoveredBlocks { get; } = new();
    }

    private WasmByteBuffer CompileCilMethod(WasmMethodInfo method)
    {
        var body = method.DecodedBody!;
        var ctx = new GenericContext(method.Key.DeclaringType.TypeArgs, method.Key.MethodTypeArgs);
        var cilLocals = _plan.Asm.DecodeLocals(body.LocalSignature, ctx);

        // Parameter types (including implicit 'this' at arg 0 for instance methods)
        var argTypes = new List<CilType>();
        if (!method.IsStatic) argTypes.Add(method.Key.DeclaringType);
        argTypes.AddRange(method.Signature.ParameterTypes);
        int wasmParamCount = argTypes.Count;

        // Detect which non-struct locals/args have their address taken via ldloca/ldarga (promote to RefCell!)
        var addrTakenLocals = new HashSet<int>();
        var addrTakenArgs = new HashSet<int>();
        foreach (var ins in body.Instructions)
        {
            if (ins.OpCode is ILOpCode.Ldloca or ILOpCode.Ldloca_s)
            {
                if (cilLocals[ins.IntArg].Kind != CilTypeKind.Struct) addrTakenLocals.Add(ins.IntArg);
            }
            else if (ins.OpCode is ILOpCode.Ldarga or ILOpCode.Ldarga_s)
            {
                if (argTypes[ins.IntArg].Kind != CilTypeKind.Struct && argTypes[ins.IntArg].Kind != CilTypeKind.ByRef)
                    addrTakenArgs.Add(ins.IntArg);
            }
        }

        // Partition instructions into Basic Blocks
        var blocks = BuildBasicBlocks(body, out var offsetToBlock);

        // Build hierarchical exception region tree
        var rootRegion = BuildRegionTree(body, blocks, offsetToBlock, ctx);

        // Allocate WASM locals (lazily allocate pc, spill, and scratch temp locals only when actually used!)
        var extraLocals = new List<WasmValType>();
        int AllocLocal(WasmValType vt)
        {
            int idx = wasmParamCount + extraLocals.Count;
            extraLocals.Add(vt);
            return idx;
        }

        // Promoted arg cells
        var argCellLocals = new Dictionary<int, int>();
        foreach (int aIdx in addrTakenArgs)
        {
            argCellLocals[aIdx] = AllocLocal(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
        }

        // CIL locals mapping (use refined concrete WasmGC types for non-addr-taken invariant arrays,
        // strings, and classes so inner loops avoid redundant ref.cast and type_id ldlen dispatch!)
        var cilLocalIdx = new int[cilLocals.Length];
        var cilLocalWasmTypes = new WasmValType[cilLocals.Length];
        for (int i = 0; i < cilLocals.Length; i++)
        {
            if (addrTakenLocals.Contains(i))
            {
                cilLocalWasmTypes[i] = WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx);
            }
            else
            {
                cilLocalWasmTypes[i] = GetRefinedLocalValType(cilLocals[i]);
            }
            cilLocalIdx[i] = AllocLocal(cilLocalWasmTypes[i]);
        }

        // Allocate locals for exception regions (only when try/catch/finally exists)
        AllocateRegionLocals(rootRegion, AllocLocal);

        // Compute stack shapes at every basic block entry (abstract interpretation)
        ComputeBlockEntryStacks(blocks, offsetToBlock, body.ExceptionRegions, argTypes, cilLocals, ctx);

        // Lazy pcLocal (WebAssembly guarantees i32 locals are zero-initialized to block 0!)
        int pcLocal = -1;
        int GetPcLocal() => pcLocal >= 0 ? pcLocal : (pcLocal = AllocLocal(WasmValType.I32));

        // Lazy cross-block spill locals (only allocated when a method actually carries values across branches/newobj/calls)
        var spillLocals = new Dictionary<(int Depth, WasmKind Kind), int>();
        int GetSpillLocal(int depth, WasmValType vt)
        {
            WasmKind normKind = vt.Kind is WasmKind.I32 or WasmKind.I64 or WasmKind.F32 or WasmKind.F64
                ? vt.Kind
                : WasmKind.RefNull;
            var key = (depth, normKind);
            if (!spillLocals.TryGetValue(key, out int idx))
            {
                WasmValType allocVt = normKind == WasmKind.RefNull
                    ? WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)
                    : new WasmValType(normKind);
                idx = AllocLocal(allocVt);
                spillLocals[key] = idx;
            }
            return idx;
        }

        // Lazy scratch temps for swap/dup/stfld/stelem/call
        int tmpI32A = -1, tmpI32B = -1, tmpI64A = -1, tmpF32A = -1, tmpF64A = -1, tmpObjA = -1, tmpObjB = -1;
        int GetTmpI32A() => tmpI32A >= 0 ? tmpI32A : (tmpI32A = AllocLocal(WasmValType.I32));
        int GetTmpI32B() => tmpI32B >= 0 ? tmpI32B : (tmpI32B = AllocLocal(WasmValType.I32));
        int GetTmpI64A() => tmpI64A >= 0 ? tmpI64A : (tmpI64A = AllocLocal(WasmValType.I64));
        int GetTmpF32A() => tmpF32A >= 0 ? tmpF32A : (tmpF32A = AllocLocal(WasmValType.F32));
        int GetTmpF64A() => tmpF64A >= 0 ? tmpF64A : (tmpF64A = AllocLocal(WasmValType.F64));
        int GetTmpObjA() => tmpObjA >= 0 ? tmpObjA : (tmpObjA = AllocLocal(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)));
        int GetTmpObjB() => tmpObjB >= 0 ? tmpObjB : (tmpObjB = AllocLocal(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)));

        int GetTmpLocal(WasmValType vt, bool second = false) => vt.Kind switch
        {
            WasmKind.I32 => second ? GetTmpI32B() : GetTmpI32A(),
            WasmKind.I64 => GetTmpI64A(),
            WasmKind.F32 => GetTmpF32A(),
            WasmKind.F64 => GetTmpF64A(),
            _ => second ? GetTmpObjB() : GetTmpObjA()
        };

        var blockSummaries = new StructuredCfgBuilder.BlockSummary[blocks.Count];
        for (int i = 0; i < blocks.Count; i++)
        {
            blockSummaries[i] = new StructuredCfgBuilder.BlockSummary
            {
                Id = blocks[i].Id,
                Instructions = blocks[i].Instructions,
                EntryStack = blocks[i].EntryStack
            };
        }

        // Emit code buffer
        var code = new WasmByteBuffer(512);

        // Prologue: initialize promoted arg cells, promoted local cells, and struct locals (non-null default!)
        foreach (var kv in argCellLocals)
        {
            int cellType = WasmModulePlan.GetRefCellTypeIdx(argTypes[kv.Key]);
            code.EmitI32Const(4);
            code.EmitLocalGet(kv.Key);
            code.EmitStructNew(cellType);
            code.EmitLocalSet(kv.Value);
        }
        for (int i = 0; i < cilLocals.Length; i++)
        {
            if (addrTakenLocals.Contains(i))
            {
                int cellType = WasmModulePlan.GetRefCellTypeIdx(cilLocals[i]);
                code.EmitI32Const(4);
                EmitDefaultInitConst(code, WasmModulePlan.ToStackValType(cilLocals[i]));
                code.EmitStructNew(cellType);
                code.EmitLocalSet(cilLocalIdx[i]);
            }
            else if (cilLocals[i].Kind == CilTypeKind.Struct)
            {
                code.EmitCall(_plan.Structs[cilLocals[i].Key].NewDefaultFuncIdx);
                code.EmitLocalSet(cilLocalIdx[i]);
            }
        }

        // Value-type params passed by value: clone on entry so callee mutations don't alias caller!
        for (int i = 0; i < argTypes.Count; i++)
        {
            if (i == 0 && !method.IsStatic) continue; // 'this' of a struct method IS passed by ref!
            if (argTypes[i].Kind == CilTypeKind.Struct)
            {
                code.EmitLocalGet(i);
                code.EmitCall(_plan.Structs[argTypes[i].Key].CloneFuncIdx);
                code.EmitLocalSet(i);
            }
        }

        DebugMethodInfo? dbgMethod = null;
        if (_debugMap != null && _plan.DebugEnterFuncIdx >= 0 && _debugMap.TryGetMethod(method.Key.MethodHandle, out var foundDbg))
        {
            dbgMethod = foundDbg;
            code.EmitI32Const(dbgMethod.Id);
            code.EmitCall(_plan.DebugEnterFuncIdx);
        }

        var emitCtx = new MethodEmitState(
            method, ctx, argTypes, cilLocals, argCellLocals, addrTakenLocals, cilLocalIdx, cilLocalWasmTypes,
            GetPcLocal, blocks, blockSummaries, offsetToBlock, GetSpillLocal, GetTmpLocal,
            GetTmpI32A, GetTmpI32B, GetTmpObjA, GetTmpObjB, dbgMethod);

        EmitRegion(code, rootRegion, emitCtx, enclosingCatchExnLocal: -1, isRootRegion: true, knownEntryBlock: 0);

        // End of function fallback (if control exits root region without explicit ret)
        if (method.Signature.ReturnType.Kind != CilTypeKind.Void)
        {
            code.EmitUnreachable();
        }
        else if (dbgMethod != null && _plan.DebugExitFuncIdx >= 0)
        {
            code.EmitI32Const(dbgMethod.Id);
            code.EmitCall(_plan.DebugExitFuncIdx);
        }
        code.EmitEnd();

        // Prepend run-length-encoded locals header
        var runs = new List<(int Count, WasmValType Type)>();
        foreach (var vt in extraLocals)
        {
            if (runs.Count > 0 && runs[^1].Type == vt)
                runs[^1] = (runs[^1].Count + 1, vt);
            else
                runs.Add((1, vt));
        }
        var fullBody = new WasmByteBuffer(code.Length + runs.Count * 4 + 8);
        fullBody.WriteUleb32(runs.Count);
        foreach (var (count, vt) in runs)
        {
            fullBody.WriteUleb32(count);
            vt.WriteTo(fullBody);
        }
        fullBody.WriteBuffer(code);
        return fullBody;
    }

    private WasmValType GetRefinedLocalValType(CilType t)
    {
        if (t.Kind == CilTypeKind.String)
            return WasmValType.RefNull(WasmModulePlan.StringTypeIdx);
        if (t.Kind == CilTypeKind.Array && t.ElementType != null
            && (t.ElementType.IsPrimitiveScalar || t.ElementType.Kind is CilTypeKind.Struct or CilTypeKind.String)
            && _plan.Arrays.TryGetValue(WasmModulePlan.CanonicalArrayKey(t.ElementType), out var ai))
            return WasmValType.RefNull(ai.WrapperStructTypeIdx);
        if (t.Kind == CilTypeKind.Class && _plan.Structs.TryGetValue(t.Key, out var st))
            return WasmValType.RefNull(st.WasmTypeIdx);
        return WasmModulePlan.ToStackValType(t);
    }

    private sealed class MethodEmitState
    {
        public WasmMethodInfo Method { get; }
        public GenericContext GenCtx { get; }
        public List<CilType> ArgTypes { get; }
        public System.Collections.Immutable.ImmutableArray<CilType> CilLocals { get; }
        public Dictionary<int, int> ArgCellLocals { get; }
        public HashSet<int> AddrTakenLocals { get; }
        public int[] CilLocalIdx { get; }
        public WasmValType[] CilLocalWasmTypes { get; }
        public List<BasicBlock> Blocks { get; }
        public StructuredCfgBuilder.BlockSummary[] BlockSummaries { get; }
        public Dictionary<int, int> OffsetToBlock { get; }
        public Func<int, WasmValType, int> GetSpillLocal { get; }
        public Func<WasmValType, bool, int> GetTmpLocal { get; }
        public DebugMethodInfo? DebugMethod { get; }

        private readonly Func<int> _getPcLocal;
        private readonly Func<int> _getTmpI32A;
        private readonly Func<int> _getTmpI32B;
        private readonly Func<int> _getTmpObjA;
        private readonly Func<int> _getTmpObjB;

        public int PcLocal => _getPcLocal();
        public int TmpI32A => _getTmpI32A();
        public int TmpI32B => _getTmpI32B();
        public int TmpObjA => _getTmpObjA();
        public int TmpObjB => _getTmpObjB();

        public MethodEmitState(
            WasmMethodInfo method,
            GenericContext genCtx,
            List<CilType> argTypes,
            System.Collections.Immutable.ImmutableArray<CilType> cilLocals,
            Dictionary<int, int> argCellLocals,
            HashSet<int> addrTakenLocals,
            int[] cilLocalIdx,
            WasmValType[] cilLocalWasmTypes,
            Func<int> getPcLocal,
            List<BasicBlock> blocks,
            StructuredCfgBuilder.BlockSummary[] blockSummaries,
            Dictionary<int, int> offsetToBlock,
            Func<int, WasmValType, int> getSpillLocal,
            Func<WasmValType, bool, int> getTmpLocal,
            Func<int> getTmpI32A,
            Func<int> getTmpI32B,
            Func<int> getTmpObjA,
            Func<int> getTmpObjB,
            DebugMethodInfo? debugMethod)
        {
            Method = method;
            GenCtx = genCtx;
            ArgTypes = argTypes;
            CilLocals = cilLocals;
            ArgCellLocals = argCellLocals;
            AddrTakenLocals = addrTakenLocals;
            CilLocalIdx = cilLocalIdx;
            CilLocalWasmTypes = cilLocalWasmTypes;
            _getPcLocal = getPcLocal;
            Blocks = blocks;
            BlockSummaries = blockSummaries;
            OffsetToBlock = offsetToBlock;
            GetSpillLocal = getSpillLocal;
            GetTmpLocal = getTmpLocal;
            _getTmpI32A = getTmpI32A;
            _getTmpI32B = getTmpI32B;
            _getTmpObjA = getTmpObjA;
            _getTmpObjB = getTmpObjB;
            DebugMethod = debugMethod;
        }
    }

    private List<BasicBlock> BuildBasicBlocks(DecodedCilBody body, out Dictionary<int, int> offsetToBlock)
    {
        var leaders = new SortedSet<int>();
        if (body.Instructions.Count > 0) leaders.Add(body.Instructions[0].Offset);

        foreach (var er in body.ExceptionRegions)
        {
            leaders.Add(er.TryStart);
            leaders.Add(er.HandlerStart);
            if (body.Instructions.Any(i => i.Offset == er.TryEnd)) leaders.Add(er.TryEnd);
            if (body.Instructions.Any(i => i.Offset == er.HandlerEnd)) leaders.Add(er.HandlerEnd);
        }

        foreach (var ins in body.Instructions)
        {
            if (IsBranchOrLeave(ins.OpCode))
            {
                leaders.Add(ins.IntArg);
                leaders.Add(ins.NextOffset);
            }
            else if (ins.OpCode == ILOpCode.Switch)
            {
                foreach (int t in ins.SwitchTargets!) leaders.Add(t);
                leaders.Add(ins.NextOffset);
            }
            else if (ins.OpCode is ILOpCode.Ret or ILOpCode.Throw or ILOpCode.Rethrow or ILOpCode.Endfinally)
            {
                leaders.Add(ins.NextOffset);
            }
        }

        var leaderList = leaders.ToList();
        var blocks = new List<BasicBlock>();
        offsetToBlock = new Dictionary<int, int>();

        int idx = 0;
        for (int li = 0; li < leaderList.Count; li++)
        {
            int start = leaderList[li];
            int end = li + 1 < leaderList.Count ? leaderList[li + 1] : int.MaxValue;
            while (idx < body.Instructions.Count && body.Instructions[idx].Offset < start) idx++;
            if (idx >= body.Instructions.Count || body.Instructions[idx].Offset >= end) continue;

            var blk = new BasicBlock { Id = blocks.Count, StartOffset = start };
            while (idx < body.Instructions.Count && body.Instructions[idx].Offset < end)
            {
                blk.Instructions.Add(body.Instructions[idx]);
                idx++;
            }
            blk.EndOffset = blk.Instructions[^1].NextOffset;
            offsetToBlock[blk.StartOffset] = blk.Id;
            blocks.Add(blk);
        }
        return blocks;
    }

    private RegionNode BuildRegionTree(
        DecodedCilBody body,
        List<BasicBlock> blocks,
        Dictionary<int, int> offsetToBlock,
        GenericContext ctx)
    {
        int totalStart = blocks.Count > 0 ? blocks[0].StartOffset : 0;
        int totalEnd = blocks.Count > 0 ? blocks[^1].EndOffset : 0;

        // Group exception clauses sharing identical (TryStart, TryEnd)
        var groups = new List<RegionNode>();
        var groupedByTry = body.ExceptionRegions
            .GroupBy(er => (er.TryStart, er.TryEnd))
            .OrderBy(g => g.Key.TryStart)
            .ThenByDescending(g => g.Max(x => x.HandlerEnd) - g.Key.TryStart)
            .ToList();

        foreach (var grp in groupedByTry)
        {
            int tryStart = grp.Key.TryStart;
            int tryEnd = grp.Key.TryEnd;
            var clauses = grp.ToList();
            bool hasFinally = clauses.Any(c => c.Kind == ExceptionRegionKind.Finally);
            int fullEnd = clauses.Max(c => c.HandlerEnd);

            if (hasFinally)
            {
                var fin = clauses.First(c => c.Kind == ExceptionRegionKind.Finally);
                var node = new RegionNode
                {
                    StartOffset = tryStart,
                    EndOffset = fullEnd,
                    IsTryFinallyGroup = true,
                    TryBody = new RegionNode { StartOffset = tryStart, EndOffset = tryEnd },
                    FinallyEntryBlock = offsetToBlock[fin.HandlerStart],
                    FinallyBody = new RegionNode { StartOffset = fin.HandlerStart, EndOffset = fin.HandlerEnd }
                };
                groups.Add(node);
            }
            else
            {
                var node = new RegionNode
                {
                    StartOffset = tryStart,
                    EndOffset = fullEnd,
                    IsTryCatchGroup = true,
                    TryBody = new RegionNode { StartOffset = tryStart, EndOffset = tryEnd }
                };
                foreach (var c in clauses.Where(x => x.Kind == ExceptionRegionKind.Catch))
                {
                    var catchType = c.CatchType.IsNil ? CilType.Object : _plan.Asm.ResolveEntityType(c.CatchType, ctx);
                    node.CatchClauses.Add((
                        catchType,
                        offsetToBlock[c.HandlerStart],
                        new RegionNode { StartOffset = c.HandlerStart, EndOffset = c.HandlerEnd }));
                }
                groups.Add(node);
            }
        }

        // Nest each group into its tightest enclosing region (Root, TryBody, CatchHandler, or FinallyBody)
        var root = new RegionNode { StartOffset = totalStart, EndOffset = totalEnd };
        var containers = new List<RegionNode> { root };
        foreach (var g in groups)
        {
            if (g.TryBody != null) containers.Add(g.TryBody);
            if (g.FinallyBody != null) containers.Add(g.FinallyBody);
            foreach (var cc in g.CatchClauses) containers.Add(cc.HandlerBody);
        }

        foreach (var g in groups)
        {
            // Find tightest container that strictly encloses [g.StartOffset, g.EndOffset] (or equals StartOffset with strictly larger EndOffset)
            RegionNode? best = null;
            foreach (var c in containers)
            {
                if (ReferenceEquals(c, g.TryBody) || ReferenceEquals(c, g.FinallyBody) || g.CatchClauses.Any(x => ReferenceEquals(x.HandlerBody, c)))
                    continue;
                if (c.StartOffset <= g.StartOffset && g.EndOffset <= c.EndOffset)
                {
                    // Avoid picking self-equivalent spans if parent is strictly smaller
                    if (best == null || (c.EndOffset - c.StartOffset) < (best.EndOffset - best.StartOffset))
                    {
                        best = c;
                    }
                }
            }
            (best ?? root).ChildGroups.Add(g);
        }

        // Assign each basic block to its tightest containing container
        foreach (var blk in blocks)
        {
            RegionNode? best = null;
            foreach (var c in containers)
            {
                if (c.StartOffset <= blk.StartOffset && blk.EndOffset <= c.EndOffset)
                {
                    if (best == null || (c.EndOffset - c.StartOffset) < (best.EndOffset - best.StartOffset))
                        best = c;
                }
            }
            (best ?? root).DirectBlocks.Add(blk.Id);
        }

        // Compute covered block sets bottom-up
        void ComputeCovered(RegionNode r)
        {
            foreach (int bId in r.DirectBlocks) r.CoveredBlocks.Add(bId);
            foreach (var g in r.ChildGroups)
            {
                if (g.TryBody != null) { ComputeCovered(g.TryBody); g.CoveredBlocks.UnionWith(g.TryBody.CoveredBlocks); }
                if (g.FinallyBody != null) { ComputeCovered(g.FinallyBody); g.CoveredBlocks.UnionWith(g.FinallyBody.CoveredBlocks); }
                foreach (var cc in g.CatchClauses) { ComputeCovered(cc.HandlerBody); g.CoveredBlocks.UnionWith(cc.HandlerBody.CoveredBlocks); }
                r.CoveredBlocks.UnionWith(g.CoveredBlocks);
            }
        }
        ComputeCovered(root);
        return root;
    }

    private static void AllocateRegionLocals(RegionNode r, Func<WasmValType, int> alloc)
    {
        foreach (var g in r.ChildGroups)
        {
            if (g.IsTryCatchGroup)
            {
                g.CatchExnLocal = alloc(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                AllocateRegionLocals(g.TryBody!, alloc);
                foreach (var cc in g.CatchClauses) AllocateRegionLocals(cc.HandlerBody, alloc);
            }
            else if (g.IsTryFinallyGroup)
            {
                g.FinHasExnLocal = alloc(WasmValType.I32);
                g.FinExnLocal = alloc(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                g.FinLeavePcLocal = alloc(WasmValType.I32);
                AllocateRegionLocals(g.TryBody!, alloc);
                AllocateRegionLocals(g.FinallyBody!, alloc);
            }
        }
    }

    private void ComputeBlockEntryStacks(
        List<BasicBlock> blocks,
        Dictionary<int, int> offsetToBlock,
        List<CilExceptionRegion> exnRegions,
        List<CilType> argTypes,
        System.Collections.Immutable.ImmutableArray<CilType> cilLocals,
        GenericContext ctx)
    {
        if (blocks.Count == 0) return;
        var work = new Queue<int>();

        void Seed(int blkId, List<WasmValType> stack)
        {
            if (blocks[blkId].EntryStack != null) return;
            blocks[blkId].EntryStack = new List<WasmValType>(stack);
            work.Enqueue(blkId);
        }

        Seed(0, new List<WasmValType>());
        foreach (var er in exnRegions)
        {
            if (er.Kind == ExceptionRegionKind.Catch)
                Seed(offsetToBlock[er.HandlerStart], new List<WasmValType> { WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) });
            else if (er.Kind == ExceptionRegionKind.Finally)
                Seed(offsetToBlock[er.HandlerStart], new List<WasmValType>());
        }

        while (work.Count > 0)
        {
            int id = work.Dequeue();
            var blk = blocks[id];
            var st = new List<WasmValType>(blk.EntryStack!);
            bool fallsThrough = true;

            for (int i = 0; i < blk.Instructions.Count; i++)
            {
                var ins = blk.Instructions[i];
                switch (ins.OpCode)
                {
                    case ILOpCode.Nop: case ILOpCode.Break: case ILOpCode.Volatile: case ILOpCode.Tail: case ILOpCode.Readonly:
                    case ILOpCode.Constrained:
                        break;

                    case ILOpCode.Ldarg_0: case ILOpCode.Ldarg_1: case ILOpCode.Ldarg_2: case ILOpCode.Ldarg_3:
                    case ILOpCode.Ldarg_s: case ILOpCode.Ldarg:
                    {
                        int a = ins.OpCode switch
                        {
                            ILOpCode.Ldarg_0 => 0, ILOpCode.Ldarg_1 => 1, ILOpCode.Ldarg_2 => 2, ILOpCode.Ldarg_3 => 3,
                            _ => ins.IntArg
                        };
                        st.Add(WasmModulePlan.ToStackValType(argTypes[a]));
                        break;
                    }
                    case ILOpCode.Ldarga_s: case ILOpCode.Ldarga:
                    case ILOpCode.Ldloca_s: case ILOpCode.Ldloca:
                    case ILOpCode.Ldnull: case ILOpCode.Ldstr:
                        st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                        break;

                    case ILOpCode.Starg_s: case ILOpCode.Starg:
                    case ILOpCode.Stloc_0: case ILOpCode.Stloc_1: case ILOpCode.Stloc_2: case ILOpCode.Stloc_3:
                    case ILOpCode.Stloc_s: case ILOpCode.Stloc:
                    case ILOpCode.Pop:
                        Pop(st, 1);
                        break;

                    case ILOpCode.Ldloc_0: case ILOpCode.Ldloc_1: case ILOpCode.Ldloc_2: case ILOpCode.Ldloc_3:
                    case ILOpCode.Ldloc_s: case ILOpCode.Ldloc:
                    {
                        int l = ins.OpCode switch
                        {
                            ILOpCode.Ldloc_0 => 0, ILOpCode.Ldloc_1 => 1, ILOpCode.Ldloc_2 => 2, ILOpCode.Ldloc_3 => 3,
                            _ => ins.IntArg
                        };
                        st.Add(WasmModulePlan.ToStackValType(cilLocals[l]));
                        break;
                    }

                    case ILOpCode.Ldc_i4_m1: case ILOpCode.Ldc_i4_0: case ILOpCode.Ldc_i4_1: case ILOpCode.Ldc_i4_2:
                    case ILOpCode.Ldc_i4_3: case ILOpCode.Ldc_i4_4: case ILOpCode.Ldc_i4_5: case ILOpCode.Ldc_i4_6:
                    case ILOpCode.Ldc_i4_7: case ILOpCode.Ldc_i4_8: case ILOpCode.Ldc_i4_s: case ILOpCode.Ldc_i4:
                    case ILOpCode.Ldftn: case ILOpCode.Sizeof:
                        st.Add(WasmValType.I32);
                        break;

                    case ILOpCode.Ldc_i8: st.Add(WasmValType.I64); break;
                    case ILOpCode.Ldc_r4: st.Add(WasmValType.F32); break;
                    case ILOpCode.Ldc_r8: st.Add(WasmValType.F64); break;
                    case ILOpCode.Dup: st.Add(st[^1]); break;

                    case ILOpCode.Ldind_i1: case ILOpCode.Ldind_u1: case ILOpCode.Ldind_i2: case ILOpCode.Ldind_u2:
                    case ILOpCode.Ldind_i4: case ILOpCode.Ldind_u4: case ILOpCode.Ldind_i:
                        Pop(st, 1); st.Add(WasmValType.I32); break;
                    case ILOpCode.Ldind_i8: Pop(st, 1); st.Add(WasmValType.I64); break;
                    case ILOpCode.Ldind_r4: Pop(st, 1); st.Add(WasmValType.F32); break;
                    case ILOpCode.Ldind_r8: Pop(st, 1); st.Add(WasmValType.F64); break;
                    case ILOpCode.Ldind_ref: Pop(st, 1); st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;

                    case ILOpCode.Stind_i1: case ILOpCode.Stind_i2: case ILOpCode.Stind_i4: case ILOpCode.Stind_i8:
                    case ILOpCode.Stind_r4: case ILOpCode.Stind_r8: case ILOpCode.Stind_ref: case ILOpCode.Stind_i:
                    case ILOpCode.Stobj:
                        Pop(st, 2); break;

                    case ILOpCode.Initobj: Pop(st, 1); break;
                    case ILOpCode.Ldobj:
                    {
                        var t = _plan.Asm.ResolveEntityType(ins.Token, ctx);
                        Pop(st, 1); st.Add(WasmModulePlan.ToStackValType(t)); break;
                    }

                    case ILOpCode.Add: case ILOpCode.Sub: case ILOpCode.Mul: case ILOpCode.Div: case ILOpCode.Div_un:
                    case ILOpCode.Rem: case ILOpCode.Rem_un: case ILOpCode.And: case ILOpCode.Or: case ILOpCode.Xor:
                    case ILOpCode.Shl: case ILOpCode.Shr: case ILOpCode.Shr_un:
                    case ILOpCode.Add_ovf: case ILOpCode.Add_ovf_un: case ILOpCode.Sub_ovf: case ILOpCode.Sub_ovf_un:
                    case ILOpCode.Mul_ovf: case ILOpCode.Mul_ovf_un:
                    {
                        var lhs = st[^2];
                        Pop(st, 2);
                        st.Add(lhs);
                        break;
                    }
                    case ILOpCode.Neg: case ILOpCode.Not: break;

                    case ILOpCode.Conv_i1: case ILOpCode.Conv_u1: case ILOpCode.Conv_i2: case ILOpCode.Conv_u2:
                    case ILOpCode.Conv_i4: case ILOpCode.Conv_u4: case ILOpCode.Conv_i: case ILOpCode.Conv_u:
                    case ILOpCode.Conv_ovf_i1: case ILOpCode.Conv_ovf_u1: case ILOpCode.Conv_ovf_i2: case ILOpCode.Conv_ovf_u2:
                    case ILOpCode.Conv_ovf_i4: case ILOpCode.Conv_ovf_u4: case ILOpCode.Conv_ovf_i: case ILOpCode.Conv_ovf_u:
                        Pop(st, 1); st.Add(WasmValType.I32); break;
                    case ILOpCode.Conv_i8: case ILOpCode.Conv_u8: case ILOpCode.Conv_ovf_i8: case ILOpCode.Conv_ovf_u8:
                        Pop(st, 1); st.Add(WasmValType.I64); break;
                    case ILOpCode.Conv_r4: Pop(st, 1); st.Add(WasmValType.F32); break;
                    case ILOpCode.Conv_r8: case ILOpCode.Conv_r_un: Pop(st, 1); st.Add(WasmValType.F64); break;

                    case ILOpCode.Ceq: case ILOpCode.Cgt: case ILOpCode.Cgt_un: case ILOpCode.Clt: case ILOpCode.Clt_un:
                        Pop(st, 2); st.Add(WasmValType.I32); break;

                    case ILOpCode.Ldlen: Pop(st, 1); st.Add(WasmValType.I32); break;
                    case ILOpCode.Newarr: Pop(st, 1); st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;
                    case ILOpCode.Ldelem_i1: case ILOpCode.Ldelem_u1: case ILOpCode.Ldelem_i2: case ILOpCode.Ldelem_u2:
                    case ILOpCode.Ldelem_i4: case ILOpCode.Ldelem_u4: case ILOpCode.Ldelem_i:
                        Pop(st, 2); st.Add(WasmValType.I32); break;
                    case ILOpCode.Ldelem_i8: Pop(st, 2); st.Add(WasmValType.I64); break;
                    case ILOpCode.Ldelem_r4: Pop(st, 2); st.Add(WasmValType.F32); break;
                    case ILOpCode.Ldelem_r8: Pop(st, 2); st.Add(WasmValType.F64); break;
                    case ILOpCode.Ldelem_ref: case ILOpCode.Ldelema:
                        Pop(st, 2); st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;
                    case ILOpCode.Ldelem:
                    {
                        var et = _plan.Asm.ResolveEntityType(ins.Token, ctx);
                        Pop(st, 2); st.Add(WasmModulePlan.ToStackValType(et)); break;
                    }
                    case ILOpCode.Stelem_i: case ILOpCode.Stelem_i1: case ILOpCode.Stelem_i2: case ILOpCode.Stelem_i4:
                    case ILOpCode.Stelem_i8: case ILOpCode.Stelem_r4: case ILOpCode.Stelem_r8: case ILOpCode.Stelem_ref:
                    case ILOpCode.Stelem:
                        Pop(st, 3); break;

                    case ILOpCode.Box: case ILOpCode.Isinst: case ILOpCode.Castclass:
                        Pop(st, 1); st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;
                    case ILOpCode.Unbox_any:
                    {
                        var t = _plan.Asm.ResolveEntityType(ins.Token, ctx);
                        Pop(st, 1); st.Add(WasmModulePlan.ToStackValType(t)); break;
                    }

                    case ILOpCode.Ldfld:
                    {
                        var (decl, fh, _) = _plan.Asm.ResolveField(ins.Token, ctx);
                        var ft = _plan.Asm.DecodeFieldType(fh, new GenericContext(decl.TypeArgs, Array.Empty<CilType>()));
                        Pop(st, 1); st.Add(WasmModulePlan.ToStackValType(ft)); break;
                    }
                    case ILOpCode.Ldflda:
                        Pop(st, 1); st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;
                    case ILOpCode.Stfld: Pop(st, 2); break;
                    case ILOpCode.Ldsfld:
                    {
                        var (decl, fh, _) = _plan.Asm.ResolveField(ins.Token, ctx);
                        var ft = _plan.Asm.DecodeFieldType(fh, new GenericContext(decl.TypeArgs, Array.Empty<CilType>()));
                        st.Add(WasmModulePlan.ToStackValType(ft)); break;
                    }
                    case ILOpCode.Ldsflda: st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;
                    case ILOpCode.Stsfld: Pop(st, 1); break;

                    case ILOpCode.Newobj:
                    {
                        var mk = _plan.Asm.ResolveMethod(ins.Token, ctx);
                        var sig = _plan.Asm.DecodeMethodSignature(mk.MethodHandle, new GenericContext(mk.DeclaringType.TypeArgs, mk.MethodTypeArgs));
                        Pop(st, sig.ParameterTypes.Length);
                        st.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                        break;
                    }
                    case ILOpCode.Call: case ILOpCode.Callvirt:
                    {
                        var mk = _plan.Asm.ResolveMethod(ins.Token, ctx);
                        var mdef = _plan.Asm.Md.GetMethodDefinition(mk.MethodHandle);
                        bool isStat = (mdef.Attributes & MethodAttributes.Static) != 0;
                        var sig = _plan.Asm.DecodeMethodSignature(mk.MethodHandle, new GenericContext(mk.DeclaringType.TypeArgs, mk.MethodTypeArgs));
                        Pop(st, sig.ParameterTypes.Length + (isStat ? 0 : 1));
                        if (sig.ReturnType.Kind != CilTypeKind.Void) st.Add(WasmModulePlan.ToStackValType(sig.ReturnType));
                        break;
                    }

                    case ILOpCode.Br: case ILOpCode.Br_s:
                        Seed(offsetToBlock[ins.IntArg], st);
                        fallsThrough = false;
                        break;
                    case ILOpCode.Leave: case ILOpCode.Leave_s:
                        st.Clear();
                        Seed(offsetToBlock[ins.IntArg], st);
                        fallsThrough = false;
                        break;
                    case ILOpCode.Brfalse: case ILOpCode.Brfalse_s: case ILOpCode.Brtrue: case ILOpCode.Brtrue_s:
                        Pop(st, 1);
                        Seed(offsetToBlock[ins.IntArg], st);
                        break;
                    case ILOpCode.Beq: case ILOpCode.Beq_s: case ILOpCode.Bge: case ILOpCode.Bge_s:
                    case ILOpCode.Bgt: case ILOpCode.Bgt_s: case ILOpCode.Ble: case ILOpCode.Ble_s:
                    case ILOpCode.Blt: case ILOpCode.Blt_s: case ILOpCode.Bne_un: case ILOpCode.Bne_un_s:
                    case ILOpCode.Bge_un: case ILOpCode.Bge_un_s: case ILOpCode.Bgt_un: case ILOpCode.Bgt_un_s:
                    case ILOpCode.Ble_un: case ILOpCode.Ble_un_s: case ILOpCode.Blt_un: case ILOpCode.Blt_un_s:
                        Pop(st, 2);
                        Seed(offsetToBlock[ins.IntArg], st);
                        break;
                    case ILOpCode.Switch:
                        Pop(st, 1);
                        foreach (int t in ins.SwitchTargets!) Seed(offsetToBlock[t], st);
                        break;
                    case ILOpCode.Ret: case ILOpCode.Throw: case ILOpCode.Rethrow: case ILOpCode.Endfinally:
                        st.Clear();
                        fallsThrough = false;
                        break;
                }
            }

            if (fallsThrough && id + 1 < blocks.Count)
            {
                Seed(id + 1, st);
            }
        }
    }

    private static void Pop(List<WasmValType> st, int count)
    {
        if (count > 0) st.RemoveRange(st.Count - count, count);
    }

    private void EmitRegion(
        WasmByteBuffer b,
        RegionNode region,
        MethodEmitState state,
        int enclosingCatchExnLocal,
        bool isRootRegion = false,
        int knownEntryBlock = -1)
    {
        // Fast path: pure basic-block single-entry reducible region -> direct structured WASM control flow
        // (direct block/loop/br_if, loop header rotation, 1-pred block coalescing, 0 pc/br_table overhead!)
        if (region.ChildGroups.Count == 0 && knownEntryBlock >= 0 && region.DirectBlocks.Count > 0)
        {
            var plan = StructuredCfgBuilder.TryBuild(
                state.BlockSummaries,
                state.OffsetToBlock,
                region.CoveredBlocks,
                knownEntryBlock,
                isRootRegion,
                allowTransformations: state.DebugMethod == null);
            if (plan != null)
            {
                EmitStructuredRegion(b, plan, state, enclosingCatchExnLocal);
                return;
            }
        }

        EmitRegionBrTable(b, region, state, enclosingCatchExnLocal);
    }

    private void EmitRegionBrTable(WasmByteBuffer b, RegionNode region, MethodEmitState state, int enclosingCatchExnLocal)
    {
        // Entries dispatched by this region: DirectBlocks + ChildGroups
        var entries = new List<(bool IsGroup, int BlockId, RegionNode? Group)>();
        foreach (int bId in region.DirectBlocks) entries.Add((false, bId, null));
        foreach (var g in region.ChildGroups) entries.Add((true, -1, g));

        if (entries.Count == 0) return;

        int k = entries.Count;
        int totalBlocks = state.Blocks.Count;
        int exitDepthFromInner = k + 1;

        // Build br_table mapping global block id -> local entry index (or exitDepthFromInner)
        var table = new int[totalBlocks];
        for (int g = 0; g < totalBlocks; g++) table[g] = exitDepthFromInner;

        for (int ei = 0; ei < k; ei++)
        {
            var e = entries[ei];
            if (!e.IsGroup)
            {
                table[e.BlockId] = ei;
            }
            else
            {
                // Entering a child group when $pc lands inside its TryBody
                foreach (int cb in e.Group!.TryBody!.CoveredBlocks) table[cb] = ei;
            }
        }

        b.EmitBlockVoid(); // $exit_region
        b.EmitLoopVoid();  // $dispatch

        for (int i = 0; i < k; i++) b.EmitBlockVoid(); // $b_{k-1} .. $b_0

        b.EmitLocalGet(state.PcLocal);
        b.EmitBrTable(table, exitDepthFromInner);

        for (int ei = 0; ei < k; ei++)
        {
            b.EmitEnd(); // closes $b_{ei}
            int dispatchDepth = (k - 1) - ei;
            int exitDepth = k - ei;

            var e = entries[ei];
            if (!e.IsGroup)
            {
                bool terminatedWithReturnOrThrow = EmitBasicBlock(b, state.Blocks[e.BlockId], state, enclosingCatchExnLocal, dispatchDepth, exitDepth);
                if (!terminatedWithReturnOrThrow)
                {
                    b.EmitBr(dispatchDepth);
                }
            }
            else
            {
                EmitExceptionGroup(b, e.Group!, state, enclosingCatchExnLocal);
                b.EmitBr(dispatchDepth);
            }
        }

        b.EmitEnd(); // closes $dispatch
        b.EmitEnd(); // closes $exit_region
    }

    private void EmitStructuredRegion(WasmByteBuffer b, StructuredCfgPlan plan, MethodEmitState s, int enclosingCatchExnLocal)
    {
        var activeScopes = new List<StructuredScopeOpen>();
        if (plan.NeedsRegionExitBlock)
        {
            b.EmitBlockVoid(); // outermost $region_exit (index 0)
            activeScopes.Add(new StructuredScopeOpen(IsLoop: false, TargetPos: -1, LoopEndPos: -1));
        }

        int RegionExitDepth(int extraNesting = 0) => (activeScopes.Count - 1) + extraNesting;

        int LabelDepthForNode(int targetNodeId, int currentPos, int extraNesting = 0)
        {
            int targetPos = plan.NodeIdToPos[targetNodeId];
            bool wantLoop = targetPos <= currentPos;
            for (int idx = activeScopes.Count - 1; idx >= 0; idx--)
            {
                var sc = activeScopes[idx];
                if (sc.IsLoop == wantLoop && sc.TargetPos == targetPos)
                    return (activeScopes.Count - 1 - idx) + extraNesting;
            }
            throw new InvalidOperationException(
                $"Structured CFG missing {(wantLoop ? "loop" : "block")} label for targetPos={targetPos} from pos={currentPos} in {s.Method.Key}");
        }

        void SpillStack(List<WasmValType> stack)
        {
            for (int d = stack.Count - 1; d >= 0; d--)
                b.EmitLocalSet(s.GetSpillLocal(d, stack[d]));
        }

        void EmitUnconditionalTarget(CfgTarget target, int currentPos, int extraNesting = 0)
        {
            if (target.IsExternal)
            {
                if (target.IsNone)
                {
                    if (plan.NeedsRegionExitBlock)
                    {
                        b.EmitI32Const(-1);
                        b.EmitLocalSet(s.PcLocal);
                        b.EmitBr(RegionExitDepth(extraNesting));
                    }
                    return;
                }
                b.EmitI32Const(target.Id);
                b.EmitLocalSet(s.PcLocal);
                b.EmitBr(RegionExitDepth(extraNesting));
                return;
            }

            int dstPos = plan.NodeIdToPos[target.Id];
            if (extraNesting == 0 && dstPos == currentPos + 1)
                return; // zero-cost fallthrough!
            b.EmitBr(LabelDepthForNode(target.Id, currentPos, extraNesting));
        }

        void EmitCondJumpToTarget(CfgTarget target, int currentPos)
        {
            if (target.IsExternal)
            {
                b.EmitIfVoid();
                if (target.IsNone)
                {
                    b.EmitI32Const(-1);
                    b.EmitLocalSet(s.PcLocal);
                }
                else
                {
                    b.EmitI32Const(target.Id);
                    b.EmitLocalSet(s.PcLocal);
                }
                b.EmitBr(RegionExitDepth(extraNesting: 1));
                b.EmitEnd();
                return;
            }

            b.EmitBrIf(LabelDepthForNode(target.Id, currentPos));
        }

        int n = plan.OrderedNodes.Count;
        for (int p = 0; p < n; p++)
        {
            for (int c = 0; c < plan.CloseCountBeforePos[p]; c++)
            {
                activeScopes.RemoveAt(activeScopes.Count - 1);
                b.EmitEnd();
            }

            foreach (var sc in plan.OpensAtPos[p])
            {
                if (sc.IsLoop) b.EmitLoopVoid();
                else b.EmitBlockVoid();
                activeScopes.Add(sc);
            }

            var node = plan.OrderedNodes[p];
            var stack = new List<WasmValType>(node.EntryStack);
            for (int d = 0; d < stack.Count; d++)
            {
                b.EmitLocalGet(s.GetSpillLocal(d, stack[d]));
            }

            // Detect compare + brtrue/brfalse fusion at the end of node.Instructions
            int bodyEnd = node.Instructions.Count;
            int fusedKind = 0; // 0=none, 1=ldnull+ceq, 2=ldnull+cgt.un, 3=ldc.i4.0+ceq, 4=cmp(ceq/clt/clt.un/cgt/cgt.un)
            ILOpCode fusedCmpOp = default;
            if (node.TermKind == CfgTerminatorKind.CondBranch
                && node.TerminatorInstruction is { } termIns
                && termIns.OpCode is ILOpCode.Brfalse or ILOpCode.Brfalse_s or ILOpCode.Brtrue or ILOpCode.Brtrue_s
                && node.BranchTarget != node.FallthroughTarget
                && bodyEnd >= 1
                && !HasDebugStep(s, termIns))
            {
                var lastBody = node.Instructions[bodyEnd - 1];
                if (!HasDebugStep(s, lastBody))
                {
                    if (bodyEnd >= 2 && lastBody.OpCode == ILOpCode.Ceq
                        && node.Instructions[bodyEnd - 2].OpCode == ILOpCode.Ldnull
                        && !HasDebugStep(s, node.Instructions[bodyEnd - 2]))
                    {
                        fusedKind = 1;
                        bodyEnd -= 2;
                    }
                    else if (bodyEnd >= 2 && lastBody.OpCode == ILOpCode.Cgt_un
                        && node.Instructions[bodyEnd - 2].OpCode == ILOpCode.Ldnull
                        && !HasDebugStep(s, node.Instructions[bodyEnd - 2]))
                    {
                        fusedKind = 2;
                        bodyEnd -= 2;
                    }
                    else if (bodyEnd >= 2 && lastBody.OpCode == ILOpCode.Ceq
                        && node.Instructions[bodyEnd - 2].OpCode == ILOpCode.Ldc_i4_0
                        && !HasDebugStep(s, node.Instructions[bodyEnd - 2]))
                    {
                        fusedKind = 3;
                        bodyEnd -= 2;
                    }
                    else if (lastBody.OpCode is ILOpCode.Ceq or ILOpCode.Clt or ILOpCode.Clt_un or ILOpCode.Cgt or ILOpCode.Cgt_un)
                    {
                        fusedKind = 4;
                        fusedCmpOp = lastBody.OpCode;
                        bodyEnd -= 1;
                    }
                }
            }

            CilType? constrainedType = null;
            bool dummyTerm = false;
            EmitBodyInstructions(b, node.Instructions, bodyEnd, stack, s, ref constrainedType, enclosingCatchExnLocal,
                static _ => { }, 0, 0, ref dummyTerm);

            if (node.TerminatorInstruction is { } dbgTerm && HasDebugStep(s, dbgTerm))
            {
                var dbgSp = s.DebugMethod!.OffsetToPoint[dbgTerm.Offset];
                b.EmitI32Const(s.DebugMethod.Id);
                b.EmitI32Const(dbgSp.Line);
                b.EmitI32Const(dbgSp.Column);
                b.EmitCall(_plan.DebugStepFuncIdx);
            }

            switch (node.TermKind)
            {
                case CfgTerminatorKind.Fallthrough:
                case CfgTerminatorKind.Jump:
                    SpillStack(stack);
                    EmitUnconditionalTarget(node.FallthroughTarget, p);
                    break;

                case CfgTerminatorKind.Leave:
                    while (stack.Count > 0) { b.EmitDrop(); Pop(stack, 1); }
                    EmitUnconditionalTarget(node.FallthroughTarget, p);
                    break;

                case CfgTerminatorKind.CondBranch:
                {
                    var term = node.TerminatorInstruction!;
                    var t = node.BranchTarget;
                    var f = node.FallthroughTarget;

                    if (t == f)
                    {
                        // Degenerate conditional branch where taken & fallthrough target the same block
                        if (term.OpCode is ILOpCode.Brfalse or ILOpCode.Brfalse_s or ILOpCode.Brtrue or ILOpCode.Brtrue_s)
                        {
                            b.EmitDrop();
                            Pop(stack, 1);
                        }
                        else
                        {
                            b.EmitDrop();
                            b.EmitDrop();
                            Pop(stack, 2);
                        }
                        SpillStack(stack);
                        EmitUnconditionalTarget(t, p);
                        break;
                    }

                    bool fIsNext = !f.IsExternal && plan.NodeIdToPos[f.Id] == p + 1;
                    bool tIsNext = !t.IsExternal && plan.NodeIdToPos[t.Id] == p + 1;
                    bool invert = !fIsNext && tIsNext;
                    CfgTarget jumpTarget = invert ? f : t;
                    CfgTarget otherTarget = invert ? t : f;

                    // Emit condition producing a single i32 (1 = take jumpTarget)
                    if (fusedKind == 1)
                    {
                        // ldnull + ceq + brtrue/brfalse
                        bool isTrue = term.OpCode is ILOpCode.Brtrue or ILOpCode.Brtrue_s;
                        bool wantNull = invert ? !isTrue : isTrue;
                        Pop(stack, 1);
                        b.EmitRefIsNull();
                        if (!wantNull) b.WriteByte(0x45); // i32.eqz
                    }
                    else if (fusedKind == 2)
                    {
                        // ldnull + cgt.un (ref != null) + brtrue/brfalse
                        bool isTrue = term.OpCode is ILOpCode.Brtrue or ILOpCode.Brtrue_s;
                        bool wantNonNull = invert ? !isTrue : isTrue;
                        Pop(stack, 1);
                        b.EmitRefIsNull();
                        if (wantNonNull) b.WriteByte(0x45); // i32.eqz
                    }
                    else if (fusedKind == 3)
                    {
                        // ldc.i4.0 + ceq (val == 0) + brtrue/brfalse
                        bool isTrue = term.OpCode is ILOpCode.Brtrue or ILOpCode.Brtrue_s;
                        bool wantZero = invert ? !isTrue : isTrue;
                        var top = stack[^1];
                        Pop(stack, 1);
                        if (top.IsRef)
                        {
                            b.EmitRefIsNull();
                            if (!wantZero) b.WriteByte(0x45);
                        }
                        else if (top.Kind == WasmKind.I64)
                        {
                            b.WriteByte(0x50); // i64.eqz
                            if (!wantZero) b.WriteByte(0x45);
                        }
                        else
                        {
                            if (wantZero) b.WriteByte(0x45); // i32.eqz (else raw i32 is already truthy!)
                        }
                    }
                    else if (fusedKind == 4)
                    {
                        bool isTrue = term.OpCode is ILOpCode.Brtrue or ILOpCode.Brtrue_s;
                        bool wantTrue = invert ? !isTrue : isTrue;
                        var vt = stack[^2];
                        Pop(stack, 2);
                        var ck = fusedCmpOp switch
                        {
                            ILOpCode.Ceq => CompareKind.Eq,
                            ILOpCode.Clt => CompareKind.LtS,
                            ILOpCode.Clt_un => CompareKind.LtU,
                            ILOpCode.Cgt => CompareKind.GtS,
                            _ => vt.IsRef ? CompareKind.Ne : CompareKind.GtU
                        };
                        EmitCompareWithSense(b, vt, ck, wantTrue);
                    }
                    else if (term.OpCode is ILOpCode.Brfalse or ILOpCode.Brfalse_s or ILOpCode.Brtrue or ILOpCode.Brtrue_s)
                    {
                        bool isTrue = term.OpCode is ILOpCode.Brtrue or ILOpCode.Brtrue_s;
                        bool wantTrue = invert ? !isTrue : isTrue;
                        var top = stack[^1];
                        Pop(stack, 1);
                        if (top.IsRef)
                        {
                            b.EmitRefIsNull();
                            if (wantTrue) b.WriteByte(0x45);
                        }
                        else if (top.Kind == WasmKind.I64)
                        {
                            b.WriteByte(0x50);
                            if (wantTrue) b.WriteByte(0x45);
                        }
                        else
                        {
                            if (!wantTrue) b.WriteByte(0x45);
                        }
                    }
                    else
                    {
                        var vt = stack[^2];
                        Pop(stack, 2);
                        var ck = term.OpCode switch
                        {
                            ILOpCode.Beq or ILOpCode.Beq_s => CompareKind.Eq,
                            ILOpCode.Bne_un or ILOpCode.Bne_un_s => CompareKind.Ne,
                            ILOpCode.Bgt or ILOpCode.Bgt_s => CompareKind.GtS,
                            ILOpCode.Bgt_un or ILOpCode.Bgt_un_s => CompareKind.GtU,
                            ILOpCode.Bge or ILOpCode.Bge_s => CompareKind.GeS,
                            ILOpCode.Bge_un or ILOpCode.Bge_un_s => CompareKind.GeU,
                            ILOpCode.Blt or ILOpCode.Blt_s => CompareKind.LtS,
                            ILOpCode.Blt_un or ILOpCode.Blt_un_s => CompareKind.LtU,
                            ILOpCode.Ble or ILOpCode.Ble_s => CompareKind.LeS,
                            _ => CompareKind.LeU
                        };
                        EmitCompareWithSense(b, vt, ck, wantTrue: !invert);
                    }

                    // If surviving stack is non-empty, save condition and spill surviving stack once for BOTH paths
                    if (stack.Count > 0)
                    {
                        b.EmitLocalSet(s.TmpI32B);
                        SpillStack(stack);
                        b.EmitLocalGet(s.TmpI32B);
                    }

                    EmitCondJumpToTarget(jumpTarget, p);
                    if (!fIsNext && !tIsNext)
                    {
                        EmitUnconditionalTarget(otherTarget, p);
                    }
                    break;
                }

                case CfgTerminatorKind.Switch:
                {
                    Pop(stack, 1);
                    var targets = node.SwitchTargets!;
                    var fall = node.FallthroughTarget;
                    bool allInternal = !fall.IsExternal && targets.All(x => !x.IsExternal);

                    if (stack.Count > 0)
                    {
                        b.EmitLocalSet(s.TmpI32A);
                        SpillStack(stack);
                        if (allInternal) b.EmitLocalGet(s.TmpI32A);
                    }
                    else if (!allInternal)
                    {
                        b.EmitLocalSet(s.TmpI32A);
                    }

                    if (allInternal)
                    {
                        var labels = new int[targets.Length];
                        for (int i = 0; i < targets.Length; i++)
                            labels[i] = LabelDepthForNode(targets[i].Id, p);
                        int defLabel = LabelDepthForNode(fall.Id, p);
                        b.EmitBrTable(labels, defLabel);
                    }
                    else
                    {
                        for (int i = 0; i < targets.Length; i++)
                        {
                            b.EmitLocalGet(s.TmpI32A);
                            b.EmitI32Const(i);
                            b.WriteByte(0x46); // i32.eq
                            EmitCondJumpToTarget(targets[i], p);
                        }
                        EmitUnconditionalTarget(fall, p);
                    }
                    break;
                }

                case CfgTerminatorKind.Return:
                    if (s.Method.Signature.ReturnType.Kind == CilTypeKind.Struct)
                    {
                        b.EmitCall(_plan.Structs[s.Method.Signature.ReturnType.Key].CloneFuncIdx);
                    }
                    if (s.DebugMethod != null && _plan.DebugExitFuncIdx >= 0)
                    {
                        b.EmitI32Const(s.DebugMethod.Id);
                        b.EmitCall(_plan.DebugExitFuncIdx);
                    }
                    b.EmitReturn();
                    stack.Clear();
                    break;

                case CfgTerminatorKind.Throw:
                    b.EmitThrow(0);
                    stack.Clear();
                    break;

                case CfgTerminatorKind.Rethrow:
                    b.EmitLocalGet(enclosingCatchExnLocal);
                    b.EmitThrow(0);
                    stack.Clear();
                    break;

                case CfgTerminatorKind.Endfinally:
                    b.EmitI32Const(-1);
                    b.EmitLocalSet(s.PcLocal);
                    b.EmitBr(RegionExitDepth());
                    stack.Clear();
                    break;
            }
        }

        // Close scopes ending after the last block
        for (int c = 0; c < plan.CloseCountBeforePos[n]; c++)
        {
            activeScopes.RemoveAt(activeScopes.Count - 1);
            b.EmitEnd();
        }

        if (plan.NeedsRegionExitBlock)
        {
            activeScopes.RemoveAt(activeScopes.Count - 1);
            b.EmitEnd();
        }
    }

    private static bool HasDebugStep(MethodEmitState s, CilInstruction ins)
        => s.DebugMethod != null && s.DebugMethod.OffsetToPoint.ContainsKey(ins.Offset);

    private static bool TryGetLdlocIndex(CilInstruction ins, out int localIdx)
    {
        switch (ins.OpCode)
        {
            case ILOpCode.Ldloc_0: localIdx = 0; return true;
            case ILOpCode.Ldloc_1: localIdx = 1; return true;
            case ILOpCode.Ldloc_2: localIdx = 2; return true;
            case ILOpCode.Ldloc_3: localIdx = 3; return true;
            case ILOpCode.Ldloc_s:
            case ILOpCode.Ldloc:
                localIdx = ins.IntArg; return true;
            default:
                localIdx = -1; return false;
        }
    }

    private static bool TryGetLdargIndex(CilInstruction ins, out int argIdx)
    {
        switch (ins.OpCode)
        {
            case ILOpCode.Ldarg_0: argIdx = 0; return true;
            case ILOpCode.Ldarg_1: argIdx = 1; return true;
            case ILOpCode.Ldarg_2: argIdx = 2; return true;
            case ILOpCode.Ldarg_3: argIdx = 3; return true;
            case ILOpCode.Ldarg_s:
            case ILOpCode.Ldarg:
                argIdx = ins.IntArg; return true;
            default:
                argIdx = -1; return false;
        }
    }

    private static CompareKind InvertCompareKind(CompareKind ck) => ck switch
    {
        CompareKind.Eq => CompareKind.Ne,
        CompareKind.Ne => CompareKind.Eq,
        CompareKind.LtS => CompareKind.GeS,
        CompareKind.GeS => CompareKind.LtS,
        CompareKind.LtU => CompareKind.GeU,
        CompareKind.GeU => CompareKind.LtU,
        CompareKind.GtS => CompareKind.LeS,
        CompareKind.LeS => CompareKind.GtS,
        CompareKind.GtU => CompareKind.LeU,
        CompareKind.LeU => CompareKind.GtU,
        _ => ck
    };

    private static void EmitCompareWithSense(WasmByteBuffer b, WasmValType vt, CompareKind ck, bool wantTrue)
    {
        if (vt.IsRef || vt.Kind is WasmKind.I32 or WasmKind.I64)
        {
            EmitCompare(b, vt, wantTrue ? ck : InvertCompareKind(ck));
            return;
        }

        // IEEE-754 floating-point exact ordered vs unordered (NaN-safe) lowering:
        //   Ordered:   Eq(eq), LtS(lt), GtS(gt), LeS(le), GeS(ge)  [false on NaN]
        //   Unordered: Ne(ne), LtU(!ge), GtU(!le), LeU(!gt), GeU(!lt) [true on NaN]
        // Negating an unordered compare cancels the i32.eqz directly!
        if (!wantTrue)
        {
            switch (ck)
            {
                case CompareKind.Eq: EmitCompare(b, vt, CompareKind.Ne); return;
                case CompareKind.Ne: EmitCompare(b, vt, CompareKind.Eq); return;
                case CompareKind.LtU: EmitCompare(b, vt, CompareKind.GeS); return;
                case CompareKind.GtU: EmitCompare(b, vt, CompareKind.LeS); return;
                case CompareKind.LeU: EmitCompare(b, vt, CompareKind.GtS); return;
                case CompareKind.GeU: EmitCompare(b, vt, CompareKind.LtS); return;
                default:
                    EmitCompare(b, vt, ck);
                    b.WriteByte(0x45); // i32.eqz
                    return;
            }
        }
        EmitCompare(b, vt, ck);
    }

    private void EmitExceptionGroup(WasmByteBuffer b, RegionNode group, MethodEmitState state, int enclosingCatchExnLocal)
    {
        if (group.IsTryCatchGroup)
        {
            int tryEntryBlk = state.OffsetToBlock.TryGetValue(group.TryBody!.StartOffset, out int tb) ? tb : -1;
            b.EmitBlockVoid(); // $after_catch
            b.EmitBlockType(WasmModulePlan.ExnBlockTypeIdx); // $on_throw: () -> (ref null Object)
            b.EmitTryTableCatch(tagIdx: 0, catchLabelIdx: 0);
            EmitRegion(b, group.TryBody!, state, enclosingCatchExnLocal, isRootRegion: false, knownEntryBlock: tryEntryBlk);
            b.EmitEnd(); // end try_table
            b.EmitBr(1); // normal exit -> $after_catch
            b.EmitEnd(); // end $on_throw (stack has caught (ref null Object))

            b.EmitLocalSet(group.CatchExnLocal);

            foreach (var cc in group.CatchClauses)
            {
                b.EmitLocalGet(group.CatchExnLocal);
                int targetWasmType = _plan.GetWasmConcreteTypeIdx(cc.CatchType);
                b.EmitRefTest(targetWasmType);
                b.EmitIfVoid();
                // Spill caught exception to catch block entry slot 0
                b.EmitLocalGet(group.CatchExnLocal);
                b.EmitLocalSet(state.GetSpillLocal(0, WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)));
                b.EmitI32Const(cc.HandlerStartBlock);
                b.EmitLocalSet(state.PcLocal);
                EmitRegion(b, cc.HandlerBody, state, enclosingCatchExnLocal: group.CatchExnLocal, isRootRegion: false, knownEntryBlock: cc.HandlerStartBlock);
                b.EmitBr(1); // break out of `if` AND `$after_catch`
                b.EmitEnd(); // end if
            }

            // Unmatched exception: rethrow!
            b.EmitLocalGet(group.CatchExnLocal);
            b.EmitThrow(0);

            b.EmitEnd(); // end $after_catch
        }
        else if (group.IsTryFinallyGroup)
        {
            int tryEntryBlk = state.OffsetToBlock.TryGetValue(group.TryBody!.StartOffset, out int tb) ? tb : -1;
            b.EmitI32Const(0);
            b.EmitLocalSet(group.FinHasExnLocal);

            b.EmitBlockVoid(); // $run_finally
            b.EmitBlockType(WasmModulePlan.ExnBlockTypeIdx); // $on_throw
            b.EmitTryTableCatch(tagIdx: 0, catchLabelIdx: 0);
            EmitRegion(b, group.TryBody!, state, enclosingCatchExnLocal, isRootRegion: false, knownEntryBlock: tryEntryBlk);
            b.EmitEnd(); // end try_table
            // Normal exit via leave: $pc already holds leave target
            b.EmitLocalGet(state.PcLocal);
            b.EmitLocalSet(group.FinLeavePcLocal);
            b.EmitBr(1); // jump to $run_finally
            b.EmitEnd(); // end $on_throw (exception on stack)

            b.EmitLocalSet(group.FinExnLocal);
            b.EmitI32Const(1);
            b.EmitLocalSet(group.FinHasExnLocal);
            b.EmitEnd(); // end $run_finally

            // Execute finally region
            b.EmitI32Const(group.FinallyEntryBlock);
            b.EmitLocalSet(state.PcLocal);
            EmitRegion(b, group.FinallyBody!, state, enclosingCatchExnLocal, isRootRegion: false, knownEntryBlock: group.FinallyEntryBlock);

            // Endfinally completed normally (did not throw a replacement exception):
            b.EmitLocalGet(group.FinHasExnLocal);
            b.EmitIfVoid();
            b.EmitLocalGet(group.FinExnLocal);
            b.EmitThrow(0);
            b.EmitElse();
            b.EmitLocalGet(group.FinLeavePcLocal);
            b.EmitLocalSet(state.PcLocal);
            b.EmitEnd();
        }
    }

    private bool EmitBasicBlock(
        WasmByteBuffer b,
        BasicBlock blk,
        MethodEmitState s,
        int enclosingCatchExnLocal,
        int dispatchDepth,
        int exitDepth)
    {
        // Unreachable block?
        if (blk.EntryStack == null)
        {
            b.EmitUnreachable();
            return true;
        }

        // Reload spilled entry stack values
        var stack = new List<WasmValType>(blk.EntryStack);
        for (int d = 0; d < stack.Count; d++)
        {
            b.EmitLocalGet(s.GetSpillLocal(d, stack[d]));
        }

        void SpillAndJump(int targetBlockId)
        {
            for (int d = stack.Count - 1; d >= 0; d--)
            {
                b.EmitLocalSet(s.GetSpillLocal(d, stack[d]));
            }
            b.EmitI32Const(targetBlockId);
            b.EmitLocalSet(s.PcLocal);
        }

        CilType? constrainedType = null;
        bool terminated = false;

        EmitBodyInstructions(b, blk.Instructions, blk.Instructions.Count, stack, s, ref constrainedType, enclosingCatchExnLocal, SpillAndJump, dispatchDepth, exitDepth, ref terminated);

        if (!terminated)
        {
            if (blk.Id + 1 < s.Blocks.Count)
            {
                SpillAndJump(blk.Id + 1);
            }
            else
            {
                // Reached end of last block cleanly
                b.EmitI32Const(-1);
                b.EmitLocalSet(s.PcLocal);
            }
        }
        return terminated;
    }

    private void EmitBodyInstructions(
        WasmByteBuffer b,
        List<CilInstruction> instructions,
        int count,
        List<WasmValType> stack,
        MethodEmitState s,
        ref CilType? constrainedType,
        int enclosingCatchExnLocal,
        Action<int> spillAndJump,
        int dispatchDepth,
        int exitDepth,
        ref bool terminated)
    {
        for (int i = 0; i < count; i++)
        {
            var ins = instructions[i];
            if (s.DebugMethod != null && _plan.DebugStepFuncIdx >= 0 && s.DebugMethod.OffsetToPoint.TryGetValue(ins.Offset, out var dbgSp))
            {
                b.EmitI32Const(s.DebugMethod.Id);
                b.EmitI32Const(dbgSp.Line);
                b.EmitI32Const(dbgSp.Column);
                b.EmitCall(_plan.DebugStepFuncIdx);
            }
            switch (ins.OpCode)
            {
                case ILOpCode.Nop: case ILOpCode.Break: case ILOpCode.Volatile: case ILOpCode.Tail: case ILOpCode.Readonly:
                    break;

                case ILOpCode.Constrained:
                    constrainedType = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                    continue;

                case ILOpCode.Ldarg_0: case ILOpCode.Ldarg_1: case ILOpCode.Ldarg_2: case ILOpCode.Ldarg_3:
                case ILOpCode.Ldarg_s: case ILOpCode.Ldarg:
                {
                    int a = ins.OpCode switch { ILOpCode.Ldarg_0 => 0, ILOpCode.Ldarg_1 => 1, ILOpCode.Ldarg_2 => 2, ILOpCode.Ldarg_3 => 3, _ => ins.IntArg };
                    if (s.ArgCellLocals.TryGetValue(a, out int cellLoc))
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(s.ArgTypes[a]);
                        b.EmitLocalGet(cellLoc);
                        b.EmitRefCastNull(cellType);
                        b.EmitStructGet(cellType, 1);
                    }
                    else
                    {
                        b.EmitLocalGet(a);
                    }
                    stack.Add(WasmModulePlan.ToStackValType(s.ArgTypes[a]));
                    break;
                }

                case ILOpCode.Starg_s: case ILOpCode.Starg:
                {
                    int a = ins.IntArg;
                    if (s.ArgTypes[a].Kind != CilTypeKind.Struct && !s.ArgCellLocals.ContainsKey(a)
                        && i + 1 < count
                        && TryGetLdargIndex(instructions[i + 1], out int nextA) && nextA == a
                        && !HasDebugStep(s, instructions[i + 1]))
                    {
                        b.EmitLocalTee(a);
                        i++;
                        break;
                    }
                    if (s.ArgTypes[a].Kind == CilTypeKind.Struct)
                    {
                        b.EmitCall(_plan.Structs[s.ArgTypes[a].Key].CloneFuncIdx);
                    }
                    if (s.ArgCellLocals.TryGetValue(a, out int cellLoc))
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(s.ArgTypes[a]);
                        var vt = stack[^1];
                        int tmp = s.GetTmpLocal(vt, false);
                        b.EmitLocalSet(tmp);
                        b.EmitLocalGet(cellLoc);
                        b.EmitRefCastNull(cellType);
                        b.EmitLocalGet(tmp);
                        b.EmitStructSet(cellType, 1);
                    }
                    else
                    {
                        b.EmitLocalSet(a);
                    }
                    Pop(stack, 1);
                    break;
                }

                case ILOpCode.Ldarga_s: case ILOpCode.Ldarga:
                {
                    int a = ins.IntArg;
                    if (s.ArgCellLocals.TryGetValue(a, out int cellLoc))
                        b.EmitLocalGet(cellLoc);
                    else
                        b.EmitLocalGet(a); // Struct or ByRef already is a mutable ref!
                    stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                    break;
                }

                case ILOpCode.Ldloc_0: case ILOpCode.Ldloc_1: case ILOpCode.Ldloc_2: case ILOpCode.Ldloc_3:
                case ILOpCode.Ldloc_s: case ILOpCode.Ldloc:
                {
                    int l = ins.OpCode switch { ILOpCode.Ldloc_0 => 0, ILOpCode.Ldloc_1 => 1, ILOpCode.Ldloc_2 => 2, ILOpCode.Ldloc_3 => 3, _ => ins.IntArg };
                    if (s.AddrTakenLocals.Contains(l))
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(s.CilLocals[l]);
                        b.EmitLocalGet(s.CilLocalIdx[l]);
                        b.EmitRefCastNull(cellType);
                        b.EmitStructGet(cellType, 1);
                        stack.Add(WasmModulePlan.ToStackValType(s.CilLocals[l]));
                    }
                    else
                    {
                        b.EmitLocalGet(s.CilLocalIdx[l]);
                        stack.Add(s.CilLocalWasmTypes[l]);
                    }
                    break;
                }

                case ILOpCode.Stloc_0: case ILOpCode.Stloc_1: case ILOpCode.Stloc_2: case ILOpCode.Stloc_3:
                case ILOpCode.Stloc_s: case ILOpCode.Stloc:
                {
                    int l = ins.OpCode switch { ILOpCode.Stloc_0 => 0, ILOpCode.Stloc_1 => 1, ILOpCode.Stloc_2 => 2, ILOpCode.Stloc_3 => 3, _ => ins.IntArg };
                    if (s.CilLocals[l].Kind != CilTypeKind.Struct && !s.AddrTakenLocals.Contains(l))
                    {
                        var localWt = s.CilLocalWasmTypes[l];
                        if (localWt.Kind == WasmKind.RefNull && localWt.TypeIdx != WasmModulePlan.ObjectTypeIdx
                            && stack[^1].TypeIdx != localWt.TypeIdx)
                        {
                            b.EmitRefCastNull(localWt.TypeIdx);
                            stack[^1] = localWt;
                        }
                        if (i + 1 < count
                            && TryGetLdlocIndex(instructions[i + 1], out int nextL) && nextL == l
                            && !HasDebugStep(s, instructions[i + 1]))
                        {
                            b.EmitLocalTee(s.CilLocalIdx[l]);
                            stack[^1] = localWt;
                            i++;
                            break;
                        }
                        b.EmitLocalSet(s.CilLocalIdx[l]);
                        Pop(stack, 1);
                        break;
                    }
                    if (s.CilLocals[l].Kind == CilTypeKind.Struct)
                    {
                        b.EmitCall(_plan.Structs[s.CilLocals[l].Key].CloneFuncIdx);
                    }
                    if (s.AddrTakenLocals.Contains(l))
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(s.CilLocals[l]);
                        var vt = stack[^1];
                        int tmp = s.GetTmpLocal(vt, false);
                        b.EmitLocalSet(tmp);
                        b.EmitLocalGet(s.CilLocalIdx[l]);
                        b.EmitRefCastNull(cellType);
                        b.EmitLocalGet(tmp);
                        b.EmitStructSet(cellType, 1);
                    }
                    else
                    {
                        b.EmitLocalSet(s.CilLocalIdx[l]);
                    }
                    Pop(stack, 1);
                    break;
                }

                case ILOpCode.Ldloca_s: case ILOpCode.Ldloca:
                {
                    int l = ins.IntArg;
                    b.EmitLocalGet(s.CilLocalIdx[l]); // Either RefCell or mutable Struct ref!
                    stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                    break;
                }

                case ILOpCode.Ldnull:
                    b.EmitRefNull(WasmModulePlan.ObjectTypeIdx);
                    stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                    break;

                case ILOpCode.Ldc_i4_m1: b.EmitI32Const(-1); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_0: b.EmitI32Const(0); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_1: b.EmitI32Const(1); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_2: b.EmitI32Const(2); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_3: b.EmitI32Const(3); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_4: b.EmitI32Const(4); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_5: b.EmitI32Const(5); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_6: b.EmitI32Const(6); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_7: b.EmitI32Const(7); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_8: b.EmitI32Const(8); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i4_s: case ILOpCode.Ldc_i4: b.EmitI32Const(ins.IntArg); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldc_i8: b.EmitI64Const(ins.LongArg); stack.Add(WasmValType.I64); break;
                case ILOpCode.Ldc_r4: b.EmitF32Const(ins.FloatArg); stack.Add(WasmValType.F32); break;
                case ILOpCode.Ldc_r8: b.EmitF64Const(ins.DoubleArg); stack.Add(WasmValType.F64); break;

                case ILOpCode.Ldstr:
                {
                    string str = _plan.Asm.Md.GetUserString(ins.UserString);
                    var (dataIdx, charLen, _) = _plan.StringLiterals[str];
                    b.EmitI32Const(2); // String type_id
                    b.EmitI32Const(0); // byte offset in passive segment
                    b.EmitI32Const(charLen); // char count
                    b.EmitArrayNewData(WasmModulePlan.CharArrayTypeIdx, dataIdx);
                    b.EmitStructNew(WasmModulePlan.StringTypeIdx);
                    stack.Add(WasmValType.RefNull(WasmModulePlan.StringTypeIdx));
                    break;
                }

                case ILOpCode.Dup:
                {
                    var vt = stack[^1];
                    int tmp = s.GetTmpLocal(vt, false);
                    b.EmitLocalTee(tmp);
                    b.EmitLocalGet(tmp);
                    var tmpVt = vt.IsRef ? WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx) : vt;
                    stack[^1] = tmpVt;
                    stack.Add(tmpVt);
                    break;
                }

                case ILOpCode.Pop:
                    b.EmitDrop();
                    Pop(stack, 1);
                    break;

                // Indirect loads/stores via RefCell or Struct
                case ILOpCode.Ldind_i1: case ILOpCode.Ldind_u1: case ILOpCode.Ldind_i2: case ILOpCode.Ldind_u2:
                case ILOpCode.Ldind_i4: case ILOpCode.Ldind_u4: case ILOpCode.Ldind_i:
                    b.EmitRefCastNull(WasmModulePlan.RefCellI32Idx);
                    b.EmitStructGet(WasmModulePlan.RefCellI32Idx, 1);
                    Pop(stack, 1); stack.Add(WasmValType.I32); break;
                case ILOpCode.Ldind_i8:
                    b.EmitRefCastNull(WasmModulePlan.RefCellI64Idx);
                    b.EmitStructGet(WasmModulePlan.RefCellI64Idx, 1);
                    Pop(stack, 1); stack.Add(WasmValType.I64); break;
                case ILOpCode.Ldind_r4:
                    b.EmitRefCastNull(WasmModulePlan.RefCellF32Idx);
                    b.EmitStructGet(WasmModulePlan.RefCellF32Idx, 1);
                    Pop(stack, 1); stack.Add(WasmValType.F32); break;
                case ILOpCode.Ldind_r8:
                    b.EmitRefCastNull(WasmModulePlan.RefCellF64Idx);
                    b.EmitStructGet(WasmModulePlan.RefCellF64Idx, 1);
                    Pop(stack, 1); stack.Add(WasmValType.F64); break;
                case ILOpCode.Ldind_ref:
                    b.EmitRefCastNull(WasmModulePlan.RefCellObjIdx);
                    b.EmitStructGet(WasmModulePlan.RefCellObjIdx, 1);
                    Pop(stack, 1); stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;

                case ILOpCode.Stind_i1: case ILOpCode.Stind_i2: case ILOpCode.Stind_i4: case ILOpCode.Stind_i:
                    EmitStind(b, WasmModulePlan.RefCellI32Idx, WasmValType.I32, s); Pop(stack, 2); break;
                case ILOpCode.Stind_i8:
                    EmitStind(b, WasmModulePlan.RefCellI64Idx, WasmValType.I64, s); Pop(stack, 2); break;
                case ILOpCode.Stind_r4:
                    EmitStind(b, WasmModulePlan.RefCellF32Idx, WasmValType.F32, s); Pop(stack, 2); break;
                case ILOpCode.Stind_r8:
                    EmitStind(b, WasmModulePlan.RefCellF64Idx, WasmValType.F64, s); Pop(stack, 2); break;
                case ILOpCode.Stind_ref:
                    EmitStind(b, WasmModulePlan.RefCellObjIdx, WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx), s); Pop(stack, 2); break;

                case ILOpCode.Initobj:
                {
                    var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                    if (t.Kind == CilTypeKind.Struct)
                    {
                        b.EmitCall(_plan.Structs[t.Key].ResetFuncIdx);
                    }
                    else
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(t);
                        b.EmitRefCastNull(cellType);
                        EmitDefaultInitConst(b, WasmModulePlan.ToStackValType(t));
                        b.EmitStructSet(cellType, 1);
                    }
                    Pop(stack, 1);
                    break;
                }

                case ILOpCode.Ldobj:
                {
                    var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                    if (t.Kind == CilTypeKind.Struct)
                    {
                        b.EmitCall(_plan.Structs[t.Key].CloneFuncIdx);
                    }
                    else
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(t);
                        b.EmitRefCastNull(cellType);
                        b.EmitStructGet(cellType, 1);
                    }
                    Pop(stack, 1);
                    stack.Add(WasmModulePlan.ToStackValType(t));
                    break;
                }

                case ILOpCode.Stobj:
                {
                    var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                    if (t.Kind == CilTypeKind.Struct)
                    {
                        b.EmitCall(_plan.Structs[t.Key].CopyFuncIdx);
                    }
                    else
                    {
                        int cellType = WasmModulePlan.GetRefCellTypeIdx(t);
                        EmitStind(b, cellType, WasmModulePlan.ToStackValType(t), s);
                    }
                    Pop(stack, 2);
                    break;
                }

                // Arithmetic & Bitwise
                case ILOpCode.Add: case ILOpCode.Add_ovf: case ILOpCode.Add_ovf_un:
                {
                    var vt = stack[^2];
                    EmitBinOp(b, vt, 0x6A, 0x7C, 0x92, 0xA0);
                    Pop(stack, 2);
                    stack.Add(vt);
                    break;
                }

                default:
                    // Handled below via helper to keep switch clean
                    EmitExtendedInstruction(b, ins, stack, s, ref constrainedType, enclosingCatchExnLocal, spillAndJump, dispatchDepth, exitDepth, ref terminated);
                    break;
            }

            if (ins.OpCode != ILOpCode.Constrained) constrainedType = null;
            if (terminated) break;
        }
    }

    private void EmitExtendedInstruction(
        WasmByteBuffer b,
        CilInstruction ins,
        List<WasmValType> stack,
        MethodEmitState s,
        ref CilType? constrainedType,
        int enclosingCatchExnLocal,
        Action<int> spillAndJump,
        int dispatchDepth,
        int exitDepth,
        ref bool terminated)
    {
        switch (ins.OpCode)
        {
            case ILOpCode.Sub: case ILOpCode.Sub_ovf: case ILOpCode.Sub_ovf_un:
            {
                var vt = stack[^2];
                EmitBinOp(b, vt, 0x6B, 0x7D, 0x93, 0xA1);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Mul: case ILOpCode.Mul_ovf: case ILOpCode.Mul_ovf_un:
            {
                var vt = stack[^2];
                EmitBinOp(b, vt, 0x6C, 0x7E, 0x94, 0xA2);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Div:
            {
                var vt = stack[^2];
                EmitBinOp(b, vt, 0x6D, 0x7F, 0x95, 0xA3);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Div_un:
            {
                var vt = stack[^2];
                b.WriteByte(vt.Kind == WasmKind.I64 ? (byte)0x80 : (byte)0x6E);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Rem:
            {
                var vt = stack[^2];
                b.WriteByte(vt.Kind == WasmKind.I64 ? (byte)0x81 : (byte)0x6F);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Rem_un:
            {
                var vt = stack[^2];
                b.WriteByte(vt.Kind == WasmKind.I64 ? (byte)0x82 : (byte)0x70);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.And:
            {
                var vt = stack[^2];
                b.WriteByte(vt.Kind == WasmKind.I64 ? (byte)0x83 : (byte)0x71);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Or:
            {
                var vt = stack[^2];
                b.WriteByte(vt.Kind == WasmKind.I64 ? (byte)0x84 : (byte)0x72);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Xor:
            {
                var vt = stack[^2];
                b.WriteByte(vt.Kind == WasmKind.I64 ? (byte)0x85 : (byte)0x73);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Shl:
            {
                var vt = stack[^2];
                if (vt.Kind == WasmKind.I64) { b.WriteByte(0xAD); b.WriteByte(0x86); } // i64.extend_i32_u; i64.shl
                else b.WriteByte(0x74);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Shr:
            {
                var vt = stack[^2];
                if (vt.Kind == WasmKind.I64) { b.WriteByte(0xAD); b.WriteByte(0x87); }
                else b.WriteByte(0x75);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Shr_un:
            {
                var vt = stack[^2];
                if (vt.Kind == WasmKind.I64) { b.WriteByte(0xAD); b.WriteByte(0x88); }
                else b.WriteByte(0x76);
                Pop(stack, 2); stack.Add(vt); break;
            }
            case ILOpCode.Neg:
            {
                var vt = stack[^1];
                if (vt.Kind == WasmKind.I32) { b.EmitLocalSet(s.TmpI32A); b.EmitI32Const(0); b.EmitLocalGet(s.TmpI32A); b.WriteByte(0x6B); }
                else if (vt.Kind == WasmKind.I64) { int t = s.GetTmpLocal(vt, false); b.EmitLocalSet(t); b.EmitI64Const(0); b.EmitLocalGet(t); b.WriteByte(0x7D); }
                else if (vt.Kind == WasmKind.F32) b.WriteByte(0x8C);
                else if (vt.Kind == WasmKind.F64) b.WriteByte(0x9A);
                break;
            }
            case ILOpCode.Not:
            {
                var vt = stack[^1];
                if (vt.Kind == WasmKind.I64) { b.EmitI64Const(-1); b.WriteByte(0x85); }
                else { b.EmitI32Const(-1); b.WriteByte(0x73); }
                break;
            }

            // Conversions
            case ILOpCode.Conv_i1: case ILOpCode.Conv_ovf_i1:
                EmitToI32(b, stack[^1]); b.WriteByte(0xC0); Pop(stack, 1); stack.Add(WasmValType.I32); break; // i32.extend8_s
            case ILOpCode.Conv_u1: case ILOpCode.Conv_ovf_u1:
                EmitToI32(b, stack[^1]); b.EmitI32Const(0xFF); b.WriteByte(0x71); Pop(stack, 1); stack.Add(WasmValType.I32); break;
            case ILOpCode.Conv_i2: case ILOpCode.Conv_ovf_i2:
                EmitToI32(b, stack[^1]); b.WriteByte(0xC1); Pop(stack, 1); stack.Add(WasmValType.I32); break; // i32.extend16_s
            case ILOpCode.Conv_u2: case ILOpCode.Conv_ovf_u2:
                EmitToI32(b, stack[^1]); b.EmitI32Const(0xFFFF); b.WriteByte(0x71); Pop(stack, 1); stack.Add(WasmValType.I32); break;
            case ILOpCode.Conv_i4: case ILOpCode.Conv_u4: case ILOpCode.Conv_i: case ILOpCode.Conv_u:
            case ILOpCode.Conv_ovf_i4: case ILOpCode.Conv_ovf_u4: case ILOpCode.Conv_ovf_i: case ILOpCode.Conv_ovf_u:
                EmitToI32(b, stack[^1]); Pop(stack, 1); stack.Add(WasmValType.I32); break;
            case ILOpCode.Conv_i8: case ILOpCode.Conv_ovf_i8:
                EmitToI64(b, stack[^1], unsigned: false); Pop(stack, 1); stack.Add(WasmValType.I64); break;
            case ILOpCode.Conv_u8: case ILOpCode.Conv_ovf_u8:
                EmitToI64(b, stack[^1], unsigned: true); Pop(stack, 1); stack.Add(WasmValType.I64); break;
            case ILOpCode.Conv_r4:
                EmitToF32(b, stack[^1]); Pop(stack, 1); stack.Add(WasmValType.F32); break;
            case ILOpCode.Conv_r8: case ILOpCode.Conv_r_un:
                EmitToF64(b, stack[^1], ins.OpCode == ILOpCode.Conv_r_un); Pop(stack, 1); stack.Add(WasmValType.F64); break;

            // Comparisons
            case ILOpCode.Ceq:
                EmitCompare(b, stack[^2], CompareKind.Eq); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Cgt:
                EmitCompare(b, stack[^2], CompareKind.GtS); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Cgt_un:
                // Note: Roslyn emits `cgt.un` on (ref, null) to mean `ref != null`!
                if (stack[^2].IsRef) { b.EmitRefEq(); b.WriteByte(0x45); }
                else EmitCompare(b, stack[^2], CompareKind.GtU);
                Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Clt:
                EmitCompare(b, stack[^2], CompareKind.LtS); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Clt_un:
                EmitCompare(b, stack[^2], CompareKind.LtU); Pop(stack, 2); stack.Add(WasmValType.I32); break;

            // Arrays
            case ILOpCode.Newarr:
            {
                var et = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                var arrInfo = _plan.GetArrayInfo(et);
                b.EmitLocalSet(s.TmpI32A); // len
                b.EmitI32Const(arrInfo.TypeId);
                b.EmitLocalGet(s.TmpI32A);
                b.EmitArrayNewDefault(arrInfo.RawArrayTypeIdx);
                b.EmitStructNew(arrInfo.WrapperStructTypeIdx);
                Pop(stack, 1);
                stack.Add(WasmValType.RefNull(arrInfo.WrapperStructTypeIdx));
                break;
            }
            case ILOpCode.Ldlen:
            {
                // Fast path: receiver already has refined WasmGC array wrapper type -> 2 instructions!
                var recvType = stack[^1];
                WasmArrayInfo? knownArr = null;
                if (recvType.Kind == WasmKind.RefNull && recvType.TypeIdx != WasmModulePlan.ObjectTypeIdx)
                {
                    foreach (var ai in _plan.Arrays.Values)
                    {
                        if (ai.WrapperStructTypeIdx == recvType.TypeIdx) { knownArr = ai; break; }
                    }
                }
                if (knownArr != null)
                {
                    b.EmitStructGet(knownArr.WrapperStructTypeIdx, 1);
                    b.EmitArrayLen();
                }
                else
                {
                    b.EmitLocalSet(s.TmpObjA);
                    b.EmitLocalGet(s.TmpObjA);
                    b.EmitStructGet(WasmModulePlan.ObjectTypeIdx, 0);
                    b.EmitLocalSet(s.TmpI32A);
                    b.EmitBlockVal(WasmValType.I32);
                    foreach (var ai in _plan.Arrays.Values)
                    {
                        b.EmitLocalGet(s.TmpI32A);
                        b.EmitI32Const(ai.TypeId);
                        b.WriteByte(0x46);
                        b.EmitIfVoid();
                        b.EmitLocalGet(s.TmpObjA);
                        b.EmitRefCastNull(ai.WrapperStructTypeIdx);
                        b.EmitStructGet(ai.WrapperStructTypeIdx, 1);
                        b.EmitArrayLen();
                        b.EmitBr(1);
                        b.EmitEnd();
                    }
                    b.EmitUnreachable();
                    b.EmitEnd();
                }
                Pop(stack, 1);
                stack.Add(WasmValType.I32);
                break;
            }

            case ILOpCode.Ldelem_i1: EmitLdelem(b, CilType.SByte, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Ldelem_u1: EmitLdelem(b, CilType.Byte, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Ldelem_i2: EmitLdelem(b, CilType.Int16, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Ldelem_u2: EmitLdelem(b, CilType.UInt16, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Ldelem_i4: case ILOpCode.Ldelem_u4: case ILOpCode.Ldelem_i:
                EmitLdelem(b, CilType.Int32, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.I32); break;
            case ILOpCode.Ldelem_i8: EmitLdelem(b, CilType.Int64, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.I64); break;
            case ILOpCode.Ldelem_r4: EmitLdelem(b, CilType.Single, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.F32); break;
            case ILOpCode.Ldelem_r8: EmitLdelem(b, CilType.Double, s, stack[^2].TypeIdx); Pop(stack, 2); stack.Add(WasmValType.F64); break;
            case ILOpCode.Ldelem_ref:
                EmitLdelemRefDynamic(b, s); Pop(stack, 2); stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); break;
            case ILOpCode.Ldelem:
            {
                var et = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                EmitLdelem(b, et, s, stack[^2].TypeIdx);
                Pop(stack, 2);
                stack.Add(WasmModulePlan.ToStackValType(et));
                break;
            }

            case ILOpCode.Stelem_i1: EmitStelem(b, CilType.Byte, s, stack[^3].TypeIdx); Pop(stack, 3); break;
            case ILOpCode.Stelem_i2: EmitStelem(b, CilType.Int16, s, stack[^3].TypeIdx); Pop(stack, 3); break;
            case ILOpCode.Stelem_i4: case ILOpCode.Stelem_i: EmitStelem(b, CilType.Int32, s, stack[^3].TypeIdx); Pop(stack, 3); break;
            case ILOpCode.Stelem_i8: EmitStelem(b, CilType.Int64, s, stack[^3].TypeIdx); Pop(stack, 3); break;
            case ILOpCode.Stelem_r4: EmitStelem(b, CilType.Single, s, stack[^3].TypeIdx); Pop(stack, 3); break;
            case ILOpCode.Stelem_r8: EmitStelem(b, CilType.Double, s, stack[^3].TypeIdx); Pop(stack, 3); break;
            case ILOpCode.Stelem_ref: EmitStelemRefDynamic(b, s); Pop(stack, 3); break;
            case ILOpCode.Stelem:
            {
                var et = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                EmitStelem(b, et, s, stack[^3].TypeIdx);
                Pop(stack, 3);
                break;
            }

            // Boxing & Type Tests
            case ILOpCode.Box:
            {
                var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                if (t.IsPrimitiveScalar)
                {
                    int boxType = WasmModulePlan.GetBoxTypeIdx(t);
                    var vt = WasmModulePlan.ToStackValType(t);
                    int tmp = s.GetTmpLocal(vt, false);
                    b.EmitLocalSet(tmp);
                    b.EmitI32Const(boxType); // distinct type_id per boxed primitive
                    b.EmitLocalGet(tmp);
                    b.EmitStructNew(boxType);
                }
                else if (t.Kind == CilTypeKind.Struct)
                {
                    b.EmitCall(_plan.Structs[t.Key].CloneFuncIdx);
                }
                // reference types are already (ref null Object)
                Pop(stack, 1);
                stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                break;
            }
            case ILOpCode.Unbox_any:
            {
                var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                if (t.IsPrimitiveScalar)
                {
                    int boxType = WasmModulePlan.GetBoxTypeIdx(t);
                    b.EmitRefCastNull(boxType);
                    b.EmitStructGet(boxType, 1);
                }
                else if (t.Kind == CilTypeKind.Struct)
                {
                    b.EmitCall(_plan.Structs[t.Key].CloneFuncIdx);
                }
                else
                {
                    int wt = _plan.GetWasmConcreteTypeIdx(t);
                    if (wt != WasmModulePlan.ObjectTypeIdx) b.EmitRefCastNull(wt);
                }
                Pop(stack, 1);
                stack.Add(WasmModulePlan.ToStackValType(t));
                break;
            }
            case ILOpCode.Isinst:
            {
                var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                int wt = _plan.GetWasmConcreteTypeIdx(t);
                b.EmitLocalTee(s.TmpObjA);
                b.EmitRefTest(wt);
                b.WriteByte(0x04); WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx).WriteTo(b); // if (result (ref null 0))
                b.EmitLocalGet(s.TmpObjA);
                b.EmitElse();
                b.EmitRefNull(WasmModulePlan.ObjectTypeIdx);
                b.EmitEnd();
                Pop(stack, 1);
                stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                break;
            }
            case ILOpCode.Castclass:
            {
                var t = _plan.Asm.ResolveEntityType(ins.Token, s.GenCtx);
                int wt = _plan.GetWasmConcreteTypeIdx(t);
                if (wt != WasmModulePlan.ObjectTypeIdx && stack[^1].TypeIdx != wt)
                {
                    b.EmitRefCastNull(wt);
                    stack[^1] = WasmValType.RefNull(wt);
                }
                break;
            }

            // Instance & Static Fields
            case ILOpCode.Ldfld:
            case ILOpCode.Ldflda:
            {
                var (decl, _, fname) = _plan.Asm.ResolveField(ins.Token, s.GenCtx);
                var st = _plan.Structs[decl.Key];
                var fl = st.AllFields.First(f => f.Name == fname);
                if (stack[^1].TypeIdx != st.WasmTypeIdx)
                    b.EmitRefCastNull(st.WasmTypeIdx);
                EmitStructGetField(b, st.WasmTypeIdx, fl);
                Pop(stack, 1);
                stack.Add(ins.OpCode == ILOpCode.Ldflda
                    ? WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)
                    : (fl.StorageType.Kind is WasmKind.I8 or WasmKind.I16 ? WasmValType.I32 : fl.StorageType));
                break;
            }
            case ILOpCode.Stfld:
            {
                var (decl, _, fname) = _plan.Asm.ResolveField(ins.Token, s.GenCtx);
                var st = _plan.Structs[decl.Key];
                var fl = st.AllFields.First(f => f.Name == fname);
                var valWt = WasmModulePlan.ToStackValType(fl.FieldType);
                if (fl.FieldType.Kind == CilTypeKind.Struct)
                    b.EmitCall(_plan.Structs[fl.FieldType.Key].CloneFuncIdx);
                int valTmp = s.GetTmpLocal(valWt, false);
                b.EmitLocalSet(valTmp);
                if (stack[^2].TypeIdx != st.WasmTypeIdx)
                    b.EmitRefCastNull(st.WasmTypeIdx);
                b.EmitLocalGet(valTmp);
                if (fl.StorageType.Kind == WasmKind.RefNull && fl.StorageType.TypeIdx != WasmModulePlan.ObjectTypeIdx)
                    b.EmitRefCastNull(fl.StorageType.TypeIdx);
                b.EmitStructSet(st.WasmTypeIdx, fl.WasmFieldIndex);
                Pop(stack, 2);
                break;
            }
            case ILOpCode.Ldsfld:
            {
                var (decl, fh, fname) = _plan.Asm.ResolveField(ins.Token, s.GenCtx);
                if (_plan.CctorEnsureFuncs.TryGetValue(decl.Key, out int ensureFn) &&
                    !(s.Method.Key.DeclaringType.Key == decl.Key && s.Method.Key.MethodName == ".cctor"))
                {
                    b.EmitCall(ensureFn);
                }
                var sf = _plan.EnsureStaticField(decl, fh, fname);
                b.EmitGlobalGet(sf.GlobalIdx);
                stack.Add(sf.WasmType);
                break;
            }
            case ILOpCode.Stsfld:
            {
                var (decl, fh, fname) = _plan.Asm.ResolveField(ins.Token, s.GenCtx);
                if (_plan.CctorEnsureFuncs.TryGetValue(decl.Key, out int ensureFn) &&
                    !(s.Method.Key.DeclaringType.Key == decl.Key && s.Method.Key.MethodName == ".cctor"))
                {
                    b.EmitCall(ensureFn);
                }
                var sf = _plan.EnsureStaticField(decl, fh, fname);
                if (sf.FieldType.Kind == CilTypeKind.Struct)
                    b.EmitCall(_plan.Structs[sf.FieldType.Key].CloneFuncIdx);
                b.EmitGlobalSet(sf.GlobalIdx);
                Pop(stack, 1);
                break;
            }

            // Delegates & Object Construction & Calls
            case ILOpCode.Ldftn:
            {
                var target = _plan.Asm.ResolveMethod(ins.Token, s.GenCtx);
                int slot = _plan.Methods[target.Key].DelegateTrampolineSlot;
                b.EmitI32Const(slot);
                stack.Add(WasmValType.I32);
                break;
            }
            case ILOpCode.Newobj:
            {
                var ctorKey = _plan.Asm.ResolveMethod(ins.Token, s.GenCtx);
                var ctorInfo = _plan.Methods[ctorKey.Key];
                int pCount = ctorInfo.Signature.ParameterTypes.Length;

                if (ctorKey.DeclaringType.Kind == CilTypeKind.Delegate)
                {
                    // Stack: [target: Object, slot: i32] -> struct.new Delegate(3, target, slot, null)
                    b.EmitLocalSet(s.TmpI32A); // slot
                    b.EmitLocalSet(s.TmpObjA); // target
                    b.EmitI32Const(3);         // Delegate type_id
                    b.EmitLocalGet(s.TmpObjA);
                    b.EmitLocalGet(s.TmpI32A);
                    b.EmitRefNull(WasmModulePlan.DelegateTypeIdx);
                    b.EmitStructNew(WasmModulePlan.DelegateTypeIdx);
                    Pop(stack, 2);
                    stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                    break;
                }

                // Save ctor arguments to spill locals in reverse, allocate object, push object + args, call .ctor, return object!
                var argLocals = new int[pCount];
                for (int i = pCount - 1; i >= 0; i--)
                {
                    var vt = stack[^1];
                    int loc = s.GetSpillLocal(i, vt); // Wait: what if outer stack has live items? Better: use fresh temp or offset by baseDepth!
                    Pop(stack, 1);
                    // Wait: let's NOT clobber spill locals used by entry stack? Actually we are INSIDE a block, spill locals are completely free during block execution!
                    argLocals[i] = s.GetSpillLocal(i, vt);
                    b.EmitLocalSet(argLocals[i]);
                }

                var st = _plan.Structs[ctorKey.DeclaringType.Key];
                // Allocate initialized object (type_id + default fields, with nested structs allocated via NewDefault!)
                if (st.CilType.Kind == CilTypeKind.Struct)
                {
                    b.EmitCall(st.NewDefaultFuncIdx);
                }
                else
                {
                    b.EmitI32Const(st.TypeId);
                    foreach (var f in st.AllFields)
                    {
                        if (f.FieldType.Kind == CilTypeKind.Struct)
                            b.EmitCall(_plan.Structs[f.FieldType.Key].NewDefaultFuncIdx);
                        else
                            EmitDefaultInitConst(b, f.StorageType.Kind is WasmKind.I8 or WasmKind.I16 ? WasmValType.I32 : f.StorageType);
                    }
                    b.EmitStructNew(st.WasmTypeIdx);
                }

                b.EmitLocalTee(s.TmpObjA); // push 'this' for .ctor
                for (int i = 0; i < pCount; i++) b.EmitLocalGet(argLocals[i]);
                if (ctorInfo.FuncIdx >= 0) b.EmitCall(ctorInfo.FuncIdx);
                else { b.EmitDrop(); for (int i = 0; i < pCount; i++) b.EmitDrop(); }

                b.EmitLocalGet(s.TmpObjA);
                stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx));
                break;
            }

            case ILOpCode.Call:
            case ILOpCode.Callvirt:
            {
                var rawTarget = _plan.Asm.ResolveMethod(ins.Token, s.GenCtx);
                var target = (ins.OpCode == ILOpCode.Callvirt && constrainedType != null)
                    ? FindConcreteOrFallback(constrainedType, rawTarget)
                    : rawTarget;
                var mInfo = _plan.Methods[target.Key];

                // Lazy .cctor check when calling a static method on another type
                if (mInfo.IsStatic && _plan.CctorEnsureFuncs.TryGetValue(target.DeclaringType.Key, out int cctorFn) &&
                    !(s.Method.Key.DeclaringType.Key == target.DeclaringType.Key && s.Method.Key.MethodName == ".cctor"))
                {
                    b.EmitCall(cctorFn);
                }

                // Intrinsics
                if (mInfo.IsIntrinsic)
                {
                    EmitIntrinsicCall(b, target, mInfo, stack, s);
                    break;
                }

                int totalArgs = mInfo.Signature.ParameterTypes.Length + (mInfo.IsStatic ? 0 : 1);

                if (ins.OpCode == ILOpCode.Callvirt && constrainedType != null)
                {
                    // Constrained call on generic param T (struct or class)
                    if (constrainedType.Kind != CilTypeKind.Struct)
                    {
                        // Dereference RefCell holding the object reference at bottom of call args
                        int baseDepth = stack.Count - totalArgs;
                        var saved = new (int Loc, WasmValType Vt)[totalArgs];
                        for (int i = totalArgs - 1; i >= 0; i--)
                        {
                            var vt = stack[baseDepth + i];
                            int loc = s.GetSpillLocal(i, vt);
                            saved[i] = (loc, vt);
                            b.EmitLocalSet(loc);
                        }
                        b.EmitLocalGet(saved[0].Loc);
                        b.EmitRefCastNull(WasmModulePlan.RefCellObjIdx);
                        b.EmitStructGet(WasmModulePlan.RefCellObjIdx, 1);
                        for (int i = 1; i < totalArgs; i++) b.EmitLocalGet(saved[i].Loc);
                    }
                    b.EmitCall(mInfo.FuncIdx);
                }
                else if (ins.OpCode == ILOpCode.Callvirt && _plan.VirtualDispatches.TryGetValue(target.Key, out var disp))
                {
                    b.EmitCall(disp.FuncIdx);
                }
                else
                {
                    b.EmitCall(mInfo.FuncIdx >= 0 ? mInfo.FuncIdx : throw new InvalidOperationException($"Unassigned FuncIdx for {target.Key} (abstract={mInfo.IsAbstract}, intrinsic={mInfo.IsIntrinsic})"));
                }

                Pop(stack, totalArgs);
                if (mInfo.Signature.ReturnType.Kind != CilTypeKind.Void)
                    stack.Add(WasmModulePlan.ToStackValType(mInfo.Signature.ReturnType));
                break;
            }

            // Branches, Switches, Leave, Ret, Throw, Rethrow, Endfinally
            case ILOpCode.Br: case ILOpCode.Br_s:
                spillAndJump(s.OffsetToBlock[ins.IntArg]);
                b.EmitBr(dispatchDepth);
                terminated = true;
                break;

            case ILOpCode.Leave: case ILOpCode.Leave_s:
                // Leave clears evaluation stack and jumps out of try/catch
                while (stack.Count > 0) { b.EmitDrop(); Pop(stack, 1); }
                b.EmitI32Const(s.OffsetToBlock[ins.IntArg]);
                b.EmitLocalSet(s.PcLocal);
                b.EmitBr(dispatchDepth);
                terminated = true;
                break;

            case ILOpCode.Brfalse: case ILOpCode.Brfalse_s:
            case ILOpCode.Brtrue: case ILOpCode.Brtrue_s:
            {
                bool isTrue = ins.OpCode is ILOpCode.Brtrue or ILOpCode.Brtrue_s;
                var top = stack[^1];
                Pop(stack, 1);
                if (top.IsRef)
                {
                    b.EmitRefIsNull();
                    if (isTrue) b.WriteByte(0x45); // !is_null
                }
                else if (top.Kind == WasmKind.I64)
                {
                    b.WriteByte(0x50); // i64.eqz
                    if (isTrue) b.WriteByte(0x45);
                }
                else
                {
                    if (!isTrue) b.WriteByte(0x45); // i32.eqz
                }
                EmitConditionalBranch(b, stack, s, s.OffsetToBlock[ins.IntArg], dispatchDepth);
                break;
            }

            case ILOpCode.Beq: case ILOpCode.Beq_s:
            case ILOpCode.Bne_un: case ILOpCode.Bne_un_s:
            case ILOpCode.Bgt: case ILOpCode.Bgt_s: case ILOpCode.Bgt_un: case ILOpCode.Bgt_un_s:
            case ILOpCode.Bge: case ILOpCode.Bge_s: case ILOpCode.Bge_un: case ILOpCode.Bge_un_s:
            case ILOpCode.Blt: case ILOpCode.Blt_s: case ILOpCode.Blt_un: case ILOpCode.Blt_un_s:
            case ILOpCode.Ble: case ILOpCode.Ble_s: case ILOpCode.Ble_un: case ILOpCode.Ble_un_s:
            {
                var vt = stack[^2];
                Pop(stack, 2);
                var ck = ins.OpCode switch
                {
                    ILOpCode.Beq or ILOpCode.Beq_s => CompareKind.Eq,
                    ILOpCode.Bne_un or ILOpCode.Bne_un_s => CompareKind.Ne,
                    ILOpCode.Bgt or ILOpCode.Bgt_s => CompareKind.GtS,
                    ILOpCode.Bgt_un or ILOpCode.Bgt_un_s => CompareKind.GtU,
                    ILOpCode.Bge or ILOpCode.Bge_s => CompareKind.GeS,
                    ILOpCode.Bge_un or ILOpCode.Bge_un_s => CompareKind.GeU,
                    ILOpCode.Blt or ILOpCode.Blt_s => CompareKind.LtS,
                    ILOpCode.Blt_un or ILOpCode.Blt_un_s => CompareKind.LtU,
                    ILOpCode.Ble or ILOpCode.Ble_s => CompareKind.LeS,
                    _ => CompareKind.LeU
                };
                EmitCompare(b, vt, ck);
                EmitConditionalBranch(b, stack, s, s.OffsetToBlock[ins.IntArg], dispatchDepth);
                break;
            }

            case ILOpCode.Switch:
            {
                Pop(stack, 1);
                b.EmitLocalSet(s.TmpI32A);
                // Spill any surviving stack before branching so `if` blocks have void stack effect
                for (int d = stack.Count - 1; d >= 0; d--)
                    b.EmitLocalSet(s.GetSpillLocal(d, stack[d]));
                for (int i = 0; i < ins.SwitchTargets!.Length; i++)
                {
                    b.EmitLocalGet(s.TmpI32A);
                    b.EmitI32Const(i);
                    b.WriteByte(0x46); // i32.eq
                    b.EmitIfVoid();
                    b.EmitI32Const(s.OffsetToBlock[ins.SwitchTargets[i]]);
                    b.EmitLocalSet(s.PcLocal);
                    b.EmitBr(dispatchDepth + 1);
                    b.EmitEnd();
                }
                for (int d = 0; d < stack.Count; d++)
                    b.EmitLocalGet(s.GetSpillLocal(d, stack[d]));
                break;
            }

            case ILOpCode.Ret:
                if (s.Method.Signature.ReturnType.Kind == CilTypeKind.Struct)
                {
                    b.EmitCall(_plan.Structs[s.Method.Signature.ReturnType.Key].CloneFuncIdx);
                }
                if (s.DebugMethod != null && _plan.DebugExitFuncIdx >= 0)
                {
                    b.EmitI32Const(s.DebugMethod.Id);
                    b.EmitCall(_plan.DebugExitFuncIdx);
                }
                b.EmitReturn();
                stack.Clear();
                terminated = true;
                break;

            case ILOpCode.Throw:
                b.EmitThrow(0);
                stack.Clear();
                terminated = true;
                break;

            case ILOpCode.Rethrow:
                b.EmitLocalGet(enclosingCatchExnLocal);
                b.EmitThrow(0);
                stack.Clear();
                terminated = true;
                break;

            case ILOpCode.Endfinally:
                b.EmitI32Const(-1);
                b.EmitLocalSet(s.PcLocal);
                b.EmitBr(exitDepth);
                stack.Clear();
                terminated = true;
                break;

            default:
                throw new NotSupportedException($"Unhandled CIL opcode {ins.OpCode} in {s.Method.Key}");
        }
    }

    private static void EmitConditionalBranch(WasmByteBuffer b, List<WasmValType> survivingStack, MethodEmitState s, int targetBlockId, int dispatchDepth)
    {
        if (survivingStack.Count == 0)
        {
            b.EmitIfVoid();
            b.EmitI32Const(targetBlockId);
            b.EmitLocalSet(s.PcLocal);
            b.EmitBr(dispatchDepth + 1);
            b.EmitEnd();
            return;
        }
        // Save condition, spill surviving stack OUTSIDE `if`, branch if true, else reload stack
        b.EmitLocalSet(s.TmpI32B);
        for (int d = survivingStack.Count - 1; d >= 0; d--)
            b.EmitLocalSet(s.GetSpillLocal(d, survivingStack[d]));
        b.EmitLocalGet(s.TmpI32B);
        b.EmitIfVoid();
        b.EmitI32Const(targetBlockId);
        b.EmitLocalSet(s.PcLocal);
        b.EmitBr(dispatchDepth + 1);
        b.EmitEnd();
        for (int d = 0; d < survivingStack.Count; d++)
            b.EmitLocalGet(s.GetSpillLocal(d, survivingStack[d]));
    }

    private CilMethodKey FindConcreteOrFallback(CilType concrete, CilMethodKey ifaceOrVirt)
    {
        var cur = concrete;
        var expectedSig = _plan.Asm.DecodeMethodSignature(
            ifaceOrVirt.MethodHandle,
            new GenericContext(ifaceOrVirt.DeclaringType.TypeArgs, ifaceOrVirt.MethodTypeArgs));

        while (cur != null && !cur.DefHandle.IsNil)
        {
            var td = _plan.Asm.Md.GetTypeDefinition(cur.DefHandle);
            var ctx = new GenericContext(cur.TypeArgs, ifaceOrVirt.MethodTypeArgs);
            foreach (var mh in td.GetMethods())
            {
                var md = _plan.Asm.Md.GetMethodDefinition(mh);
                if ((md.Attributes & MethodAttributes.Static) != 0) continue;
                string name = _plan.Asm.Md.GetString(md.Name);
                if (name != ifaceOrVirt.MethodName && !name.EndsWith("." + ifaceOrVirt.MethodName, StringComparison.Ordinal)) continue;
                if (md.GetGenericParameters().Count != ifaceOrVirt.MethodTypeArgs.Length) continue;
                var sig = _plan.Asm.DecodeMethodSignature(mh, ctx);
                if (sig.ParameterTypes.Length != expectedSig.ParameterTypes.Length) continue;
                var cand = new CilMethodKey(cur, mh, name, ifaceOrVirt.MethodTypeArgs);
                if (_plan.Methods.ContainsKey(cand.Key)) return cand;
            }
            cur = _plan.Asm.GetBaseType(cur);
        }
        return ifaceOrVirt;
    }

    private void EmitIntrinsicCall(WasmByteBuffer b, CilMethodKey target, WasmMethodInfo mInfo, List<WasmValType> stack, MethodEmitState s)
    {
        if (target.DeclaringType.FullName == "AvidScript.UeScratch")
        {
            switch (target.MethodName)
            {
                case "ReadI32":
                    b.WriteByte(0x28); b.WriteUleb32(0); b.WriteUleb32(0); // i32.load
                    Pop(stack, 1); stack.Add(WasmValType.I32); return;
                case "WriteI32":
                    b.WriteByte(0x36); b.WriteUleb32(0); b.WriteUleb32(0); // i32.store
                    Pop(stack, 2); return;
                case "ReadI64":
                    b.WriteByte(0x29); b.WriteUleb32(0); b.WriteUleb32(0); // i64.load
                    Pop(stack, 1); stack.Add(WasmValType.I64); return;
                case "WriteI64":
                    b.WriteByte(0x37); b.WriteUleb32(0); b.WriteUleb32(0); // i64.store
                    Pop(stack, 2); return;
                case "ReadF32":
                    b.WriteByte(0x2A); b.WriteUleb32(0); b.WriteUleb32(0); // f32.load
                    Pop(stack, 1); stack.Add(WasmValType.F32); return;
                case "WriteF32":
                    b.WriteByte(0x38); b.WriteUleb32(0); b.WriteUleb32(0); // f32.store
                    Pop(stack, 2); return;
                case "ReadF64":
                    b.WriteByte(0x2B); b.WriteUleb32(0); b.WriteUleb32(0); // f64.load
                    Pop(stack, 1); stack.Add(WasmValType.F64); return;
                case "WriteF64":
                    b.WriteByte(0x39); b.WriteUleb32(0); b.WriteUleb32(0); // f64.store
                    Pop(stack, 2); return;
                case "ReadU16":
                    b.WriteByte(0x2F); b.WriteUleb32(0); b.WriteUleb32(0); // i32.load16_u
                    Pop(stack, 1); stack.Add(WasmValType.I32); return;
                case "WriteU16":
                    b.WriteByte(0x3B); b.WriteUleb32(0); b.WriteUleb32(0); // i32.store16
                    Pop(stack, 2); return;
                case "ReadStringUtf16":
                    b.EmitCall(_plan.ReadStringFromScratchFuncIdx);
                    Pop(stack, 2); stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); return;
            }
        }
        if (target.DeclaringType.FullName == "System.Math")
        {
            switch (target.MethodName)
            {
                case "Abs":      b.WriteByte(0x99); Pop(stack, 1); stack.Add(WasmValType.F64); return; // f64.abs
                case "Ceiling":  b.WriteByte(0x9B); Pop(stack, 1); stack.Add(WasmValType.F64); return; // f64.ceil
                case "Floor":    b.WriteByte(0x9C); Pop(stack, 1); stack.Add(WasmValType.F64); return; // f64.floor
                case "Truncate": b.WriteByte(0x9D); Pop(stack, 1); stack.Add(WasmValType.F64); return; // f64.trunc
                case "Round":    b.WriteByte(0x9E); Pop(stack, 1); stack.Add(WasmValType.F64); return; // f64.nearest
                case "Sqrt":     b.WriteByte(0x9F); Pop(stack, 1); stack.Add(WasmValType.F64); return; // f64.sqrt
            }
        }
        if (target.DeclaringType.FullName == "System.MathF")
        {
            switch (target.MethodName)
            {
                case "Abs":      b.WriteByte(0x8B); Pop(stack, 1); stack.Add(WasmValType.F32); return; // f32.abs
                case "Ceiling":  b.WriteByte(0x8D); Pop(stack, 1); stack.Add(WasmValType.F32); return; // f32.ceil
                case "Floor":    b.WriteByte(0x8E); Pop(stack, 1); stack.Add(WasmValType.F32); return; // f32.floor
                case "Truncate": b.WriteByte(0x8F); Pop(stack, 1); stack.Add(WasmValType.F32); return; // f32.trunc
                case "Round":    b.WriteByte(0x90); Pop(stack, 1); stack.Add(WasmValType.F32); return; // f32.nearest
                case "Sqrt":     b.WriteByte(0x91); Pop(stack, 1); stack.Add(WasmValType.F32); return; // f32.sqrt
            }
        }
        if (target.DeclaringType.Kind == CilTypeKind.String)
        {
            switch (target.MethodName)
            {
                case "FromChars":
                    b.EmitCall(_plan.StringFromCharsFuncIdx);
                    Pop(stack, 3); stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); return;
                case "get_Length":
                    if (stack[^1].TypeIdx != WasmModulePlan.StringTypeIdx)
                        b.EmitRefCastNull(WasmModulePlan.StringTypeIdx);
                    b.EmitStructGet(WasmModulePlan.StringTypeIdx, 1);
                    b.EmitArrayLen();
                    Pop(stack, 1); stack.Add(WasmValType.I32); return;
                case "get_Chars":
                case "get_Item":
                    b.EmitLocalSet(s.TmpI32A);
                    if (stack[^2].TypeIdx != WasmModulePlan.StringTypeIdx)
                        b.EmitRefCastNull(WasmModulePlan.StringTypeIdx);
                    b.EmitStructGet(WasmModulePlan.StringTypeIdx, 1);
                    b.EmitLocalGet(s.TmpI32A);
                    b.EmitArrayGetU(WasmModulePlan.CharArrayTypeIdx);
                    Pop(stack, 2); stack.Add(WasmValType.I32); return;
                case "Concat":
                    b.EmitCall(_plan.StringConcatFuncIdx);
                    Pop(stack, 2); stack.Add(WasmValType.RefNull(WasmModulePlan.ObjectTypeIdx)); return;
                case "Equals":
                    b.EmitCall(_plan.StringEqualsFuncIdx);
                    Pop(stack, 2); stack.Add(WasmValType.I32); return;
            }
        }
        if (target.DeclaringType.FullName == "System.Array" && target.MethodName == "get_Length")
        {
            var recvType = stack[^1];
            WasmArrayInfo? knownArr = null;
            if (recvType.Kind == WasmKind.RefNull && recvType.TypeIdx != WasmModulePlan.ObjectTypeIdx)
            {
                foreach (var ai in _plan.Arrays.Values)
                {
                    if (ai.WrapperStructTypeIdx == recvType.TypeIdx) { knownArr = ai; break; }
                }
            }
            if (knownArr != null)
            {
                b.EmitStructGet(knownArr.WrapperStructTypeIdx, 1);
                b.EmitArrayLen();
            }
            else
            {
                b.EmitLocalSet(s.TmpObjA);
                b.EmitLocalGet(s.TmpObjA);
                b.EmitStructGet(WasmModulePlan.ObjectTypeIdx, 0);
                b.EmitLocalSet(s.TmpI32A);
                b.EmitBlockVal(WasmValType.I32);
                foreach (var ai in _plan.Arrays.Values)
                {
                    b.EmitLocalGet(s.TmpI32A); b.EmitI32Const(ai.TypeId); b.WriteByte(0x46);
                    b.EmitIfVoid();
                    b.EmitLocalGet(s.TmpObjA); b.EmitRefCastNull(ai.WrapperStructTypeIdx); b.EmitStructGet(ai.WrapperStructTypeIdx, 1); b.EmitArrayLen();
                    b.EmitBr(1);
                    b.EmitEnd();
                }
                b.EmitUnreachable();
                b.EmitEnd();
            }
            Pop(stack, 1); stack.Add(WasmValType.I32); return;
        }
        if (target.DeclaringType.Kind == CilTypeKind.Delegate && target.MethodName == "Invoke")
        {
            var delSig = _plan.BuildWasmMethodSig(mInfo.Signature, isStatic: false);
            var (invFuncIdx, _, _) = _plan.DelegateInvokers[delSig.SigKey];
            b.EmitCall(invFuncIdx);
            Pop(stack, 1 + mInfo.Signature.ParameterTypes.Length);
            if (mInfo.Signature.ReturnType.Kind != CilTypeKind.Void)
                stack.Add(WasmModulePlan.ToStackValType(mInfo.Signature.ReturnType));
            return;
        }
        throw new NotSupportedException($"Unhandled intrinsic {target}");
    }

    private void EmitLdelem(WasmByteBuffer b, CilType et, MethodEmitState s, int receiverTypeIdx)
    {
        var ai = _plan.GetArrayInfo(et);
        b.EmitLocalSet(s.TmpI32A); // index
        if (receiverTypeIdx != ai.WrapperStructTypeIdx)
            b.EmitRefCastNull(ai.WrapperStructTypeIdx);
        b.EmitStructGet(ai.WrapperStructTypeIdx, 1);
        b.EmitLocalGet(s.TmpI32A);
        if (ai.StorageType.Kind is WasmKind.I8 or WasmKind.I16)
        {
            if (et.IsSignedSmallInt) b.EmitArrayGetS(ai.RawArrayTypeIdx);
            else b.EmitArrayGetU(ai.RawArrayTypeIdx);
        }
        else
        {
            b.EmitArrayGet(ai.RawArrayTypeIdx);
        }
    }

    private void EmitStelem(WasmByteBuffer b, CilType et, MethodEmitState s, int receiverTypeIdx)
    {
        var ai = _plan.GetArrayInfo(et);
        var valWt = WasmModulePlan.ToStackValType(et);
        if (et.Kind == CilTypeKind.Struct) b.EmitCall(_plan.Structs[et.Key].CloneFuncIdx);
        int valTmp = s.GetTmpLocal(valWt, false);
        b.EmitLocalSet(valTmp);
        b.EmitLocalSet(s.TmpI32B); // index (TmpI32B so it never collides with TmpI32A when valWt is I32!)
        if (receiverTypeIdx != ai.WrapperStructTypeIdx)
            b.EmitRefCastNull(ai.WrapperStructTypeIdx);
        b.EmitStructGet(ai.WrapperStructTypeIdx, 1);
        b.EmitLocalGet(s.TmpI32B);
        b.EmitLocalGet(valTmp);
        b.EmitArraySet(ai.RawArrayTypeIdx);
    }

    private void EmitLdelemRefDynamic(WasmByteBuffer b, MethodEmitState s)
    {
        b.EmitLocalSet(s.TmpI32A); // index
        b.EmitLocalSet(s.TmpObjA); // arr
        b.EmitLocalGet(s.TmpObjA);
        b.EmitStructGet(WasmModulePlan.ObjectTypeIdx, 0);
        b.EmitLocalSet(s.TmpI32B);
        b.EmitBlockType(WasmModulePlan.ExnBlockTypeIdx);
        foreach (var ai in _plan.Arrays.Values.Where(a => a.StorageType.IsRef))
        {
            b.EmitLocalGet(s.TmpI32B); b.EmitI32Const(ai.TypeId); b.WriteByte(0x46);
            b.EmitIfVoid();
            b.EmitLocalGet(s.TmpObjA); b.EmitRefCastNull(ai.WrapperStructTypeIdx); b.EmitStructGet(ai.WrapperStructTypeIdx, 1);
            b.EmitLocalGet(s.TmpI32A); b.EmitArrayGet(ai.RawArrayTypeIdx);
            b.EmitBr(1);
            b.EmitEnd();
        }
        b.EmitUnreachable();
        b.EmitEnd();
    }

    private void EmitStelemRefDynamic(WasmByteBuffer b, MethodEmitState s)
    {
        b.EmitLocalSet(s.TmpObjB); // val
        b.EmitLocalSet(s.TmpI32A); // index
        b.EmitLocalSet(s.TmpObjA); // arr
        b.EmitLocalGet(s.TmpObjA);
        b.EmitStructGet(WasmModulePlan.ObjectTypeIdx, 0);
        b.EmitLocalSet(s.TmpI32B);
        b.EmitBlockVoid();
        foreach (var ai in _plan.Arrays.Values.Where(a => a.StorageType.IsRef))
        {
            b.EmitLocalGet(s.TmpI32B); b.EmitI32Const(ai.TypeId); b.WriteByte(0x46);
            b.EmitIfVoid();
            b.EmitLocalGet(s.TmpObjA); b.EmitRefCastNull(ai.WrapperStructTypeIdx); b.EmitStructGet(ai.WrapperStructTypeIdx, 1);
            b.EmitLocalGet(s.TmpI32A); b.EmitLocalGet(s.TmpObjB); b.EmitArraySet(ai.RawArrayTypeIdx);
            b.EmitBr(1);
            b.EmitEnd();
        }
        b.EmitUnreachable();
        b.EmitEnd();
    }

    private static void EmitStind(WasmByteBuffer b, int cellTypeIdx, WasmValType valWt, MethodEmitState s)
    {
        int tmp = s.GetTmpLocal(valWt, false);
        b.EmitLocalSet(tmp);
        b.EmitRefCastNull(cellTypeIdx);
        b.EmitLocalGet(tmp);
        b.EmitStructSet(cellTypeIdx, 1);
    }

    private static void EmitBinOp(WasmByteBuffer b, WasmValType vt, byte opI32, byte opI64, byte opF32, byte opF64)
    {
        b.WriteByte(vt.Kind switch
        {
            WasmKind.I32 => opI32,
            WasmKind.I64 => opI64,
            WasmKind.F32 => opF32,
            WasmKind.F64 => opF64,
            _ => throw new NotSupportedException($"BinOp on {vt}")
        });
    }

    private static void EmitToI32(WasmByteBuffer b, WasmValType src)
    {
        switch (src.Kind)
        {
            case WasmKind.I32: break;
            case WasmKind.I64: b.WriteByte(0xA7); break; // i32.wrap_i64
            case WasmKind.F32: b.WriteByte(0xA8); break; // i32.trunc_f32_s
            case WasmKind.F64: b.WriteByte(0xAA); break; // i32.trunc_f64_s
        }
    }

    private static void EmitToI64(WasmByteBuffer b, WasmValType src, bool unsigned)
    {
        switch (src.Kind)
        {
            case WasmKind.I32: b.WriteByte(unsigned ? (byte)0xAD : (byte)0xAC); break;
            case WasmKind.I64: break;
            case WasmKind.F32: b.WriteByte(unsigned ? (byte)0xAF : (byte)0xAE); break;
            case WasmKind.F64: b.WriteByte(unsigned ? (byte)0xB1 : (byte)0xB0); break;
        }
    }

    private static void EmitToF32(WasmByteBuffer b, WasmValType src)
    {
        switch (src.Kind)
        {
            case WasmKind.I32: b.WriteByte(0xB2); break;
            case WasmKind.I64: b.WriteByte(0xB4); break;
            case WasmKind.F32: break;
            case WasmKind.F64: b.WriteByte(0xB6); break;
        }
    }

    private static void EmitToF64(WasmByteBuffer b, WasmValType src, bool unsigned)
    {
        switch (src.Kind)
        {
            case WasmKind.I32: b.WriteByte(unsigned ? (byte)0xB8 : (byte)0xB7); break;
            case WasmKind.I64: b.WriteByte(unsigned ? (byte)0xBA : (byte)0xB9); break;
            case WasmKind.F32: b.WriteByte(0xBB); break;
            case WasmKind.F64: break;
        }
    }

    private enum CompareKind { Eq, Ne, LtS, LtU, GtS, GtU, LeS, LeU, GeS, GeU }

    private static void EmitCompare(WasmByteBuffer b, WasmValType vt, CompareKind ck)
    {
        if (vt.IsRef)
        {
            b.EmitRefEq();
            if (ck == CompareKind.Ne) b.WriteByte(0x45);
            return;
        }
        byte op = (vt.Kind, ck) switch
        {
            (WasmKind.I32, CompareKind.Eq) => 0x46, (WasmKind.I32, CompareKind.Ne) => 0x47,
            (WasmKind.I32, CompareKind.LtS) => 0x48, (WasmKind.I32, CompareKind.LtU) => 0x49,
            (WasmKind.I32, CompareKind.GtS) => 0x4A, (WasmKind.I32, CompareKind.GtU) => 0x4B,
            (WasmKind.I32, CompareKind.LeS) => 0x4C, (WasmKind.I32, CompareKind.LeU) => 0x4D,
            (WasmKind.I32, CompareKind.GeS) => 0x4E, (WasmKind.I32, CompareKind.GeU) => 0x4F,

            (WasmKind.I64, CompareKind.Eq) => 0x51, (WasmKind.I64, CompareKind.Ne) => 0x52,
            (WasmKind.I64, CompareKind.LtS) => 0x53, (WasmKind.I64, CompareKind.LtU) => 0x54,
            (WasmKind.I64, CompareKind.GtS) => 0x55, (WasmKind.I64, CompareKind.GtU) => 0x56,
            (WasmKind.I64, CompareKind.LeS) => 0x57, (WasmKind.I64, CompareKind.LeU) => 0x58,
            (WasmKind.I64, CompareKind.GeS) => 0x59, (WasmKind.I64, CompareKind.GeU) => 0x5A,

            (WasmKind.F32, CompareKind.Eq) => 0x5B, (WasmKind.F32, CompareKind.Ne) => 0x5C,
            (WasmKind.F32, CompareKind.LtS) => 0x5D,
            (WasmKind.F32, CompareKind.GtS) => 0x5E,
            (WasmKind.F32, CompareKind.LeS) => 0x5F,
            (WasmKind.F32, CompareKind.GeS) => 0x60,
            (WasmKind.F32, CompareKind.LtU) => 0x60, // !(a >= b) -> emit ge + eqz below
            (WasmKind.F32, CompareKind.GtU) => 0x5F, // !(a <= b) -> emit le + eqz below
            (WasmKind.F32, CompareKind.LeU) => 0x5E, // !(a > b)  -> emit gt + eqz below
            (WasmKind.F32, CompareKind.GeU) => 0x5D, // !(a < b)  -> emit lt + eqz below

            (WasmKind.F64, CompareKind.Eq) => 0x61, (WasmKind.F64, CompareKind.Ne) => 0x62,
            (WasmKind.F64, CompareKind.LtS) => 0x63,
            (WasmKind.F64, CompareKind.GtS) => 0x64,
            (WasmKind.F64, CompareKind.LeS) => 0x65,
            (WasmKind.F64, CompareKind.GeS) => 0x66,
            (WasmKind.F64, CompareKind.LtU) => 0x66, // !(a >= b)
            (WasmKind.F64, CompareKind.GtU) => 0x65, // !(a <= b)
            (WasmKind.F64, CompareKind.LeU) => 0x64, // !(a > b)
            (WasmKind.F64, CompareKind.GeU) => 0x63, // !(a < b)
            _ => throw new NotSupportedException($"Compare {ck} on {vt}")
        };
        b.WriteByte(op);
        if (vt.Kind is WasmKind.F32 or WasmKind.F64
            && ck is CompareKind.LtU or CompareKind.GtU or CompareKind.LeU or CompareKind.GeU)
        {
            b.WriteByte(0x45); // i32.eqz for IEEE-754 unordered comparison
        }
    }

    private static bool IsBranchOrLeave(ILOpCode op) => op is
        ILOpCode.Br or ILOpCode.Br_s or ILOpCode.Leave or ILOpCode.Leave_s or
        ILOpCode.Brfalse or ILOpCode.Brfalse_s or ILOpCode.Brtrue or ILOpCode.Brtrue_s or
        ILOpCode.Beq or ILOpCode.Beq_s or ILOpCode.Bge or ILOpCode.Bge_s or
        ILOpCode.Bgt or ILOpCode.Bgt_s or ILOpCode.Ble or ILOpCode.Ble_s or
        ILOpCode.Blt or ILOpCode.Blt_s or ILOpCode.Bne_un or ILOpCode.Bne_un_s or
        ILOpCode.Bge_un or ILOpCode.Bge_un_s or ILOpCode.Bgt_un or ILOpCode.Bgt_un_s or
        ILOpCode.Ble_un or ILOpCode.Ble_un_s or ILOpCode.Blt_un or ILOpCode.Blt_un_s;
}
