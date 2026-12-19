using System.Reflection;
using System.Reflection.Metadata;
using AvidScript2.Compiler.Metadata;

namespace AvidScript2.Compiler.Wasm;

public sealed record WasmFieldLayout(
    string Name,
    FieldDefinitionHandle FieldHandle,
    CilType DeclaringType,
    CilType FieldType,
    int WasmFieldIndex,
    WasmValType StorageType);

public sealed class WasmStructInfo
{
    public required CilType CilType { get; init; }
    public required int WasmTypeIdx { get; init; }
    public required int TypeId { get; init; }
    public int BaseWasmTypeIdx { get; init; }
    public List<WasmFieldLayout> AllFields { get; } = new();
    public int NewDefaultFuncIdx { get; set; } = -1;
    public int CloneFuncIdx { get; set; } = -1;
    public int ResetFuncIdx { get; set; } = -1;
    public int CopyFuncIdx { get; set; } = -1;
}

public sealed class WasmArrayInfo
{
    public required CilType ElementType { get; init; }
    public required int RawArrayTypeIdx { get; init; }
    public required int WrapperStructTypeIdx { get; init; }
    public required int TypeId { get; init; }
    public required WasmValType StorageType { get; init; }
}

public sealed class WasmStaticFieldInfo
{
    public required string Key { get; init; }
    public required CilType DeclaringType { get; init; }
    public required CilType FieldType { get; init; }
    public required int GlobalIdx { get; init; }
    public required WasmValType WasmType { get; init; }
}

public sealed class WasmMethodInfo
{
    public required CilMethodKey Key { get; init; }
    public required MethodSignature<CilType> Signature { get; init; }
    public required bool IsStatic { get; init; }
    public required bool IsVirtual { get; init; }
    public required bool IsAbstract { get; init; }
    public required bool IsConstructor { get; init; }
    public required bool IsIntrinsic { get; init; }
    public (string Module, string Name)? ImportInfo { get; init; }
    public string? ExportName { get; init; }
    public int FuncIdx { get; set; } = -1;
    public int FuncTypeIdx { get; set; } = -1;
    public int DelegateTrampolineSlot { get; set; } = -1;
    public int DelegateTrampolineFuncIdx { get; set; } = -1;
    public DecodedCilBody? DecodedBody { get; set; }
}

public sealed record WasmFuncSig(WasmValType[] Params, WasmValType[] Results)
{
    public string SigKey { get; } =
        $"({string.Join(",", Params.Select(p => $"{(byte)p.Kind}:{p.TypeIdx}"))})->({string.Join(",", Results.Select(r => $"{(byte)r.Kind}:{r.TypeIdx}"))})";
}

public sealed class WasmVirtualDispatchInfo
{
    public required string DispatchKey { get; init; }
    public required CilMethodKey TargetMethod { get; init; }
    public required WasmFuncSig Signature { get; init; }
    public int FuncIdx { get; set; } = -1;
    public int FuncTypeIdx { get; set; } = -1;
    public List<(int TypeId, int WasmTypeIdx, WasmMethodInfo Impl)> Implementations { get; } = new();
}

/// <summary>
/// Discovers the reachable monomorphized CIL type/method graph from exported roots and
/// builds a single compact WasmGC recursive type section, global table, function table,
/// and virtual/interface dispatch metadata.
/// </summary>
public sealed class WasmModulePlan
{
    // Reserved core type indices inside the rec type group
    public const int ObjectTypeIdx = 0;
    public const int CharArrayTypeIdx = 1;
    public const int StringTypeIdx = 2;
    public const int DelegateTypeIdx = 3;
    public const int ExnTagFuncTypeIdx = 4;
    public const int ExnBlockTypeIdx = 5;
    public const int RefCellI32Idx = 6;
    public const int RefCellI64Idx = 7;
    public const int RefCellF32Idx = 8;
    public const int RefCellF64Idx = 9;
    public const int RefCellObjIdx = 10;
    public const int BoxI32Idx = 11;
    public const int BoxI64Idx = 12;
    public const int BoxF32Idx = 13;
    public const int BoxF64Idx = 14;
    public const int BoxBoolIdx = 15;
    public const int BoxCharIdx = 16;

    public CilAssemblyReader Asm { get; }
    public List<Action<WasmByteBuffer>> RecTypeWriters { get; } = new();
    public Dictionary<string, int> FuncTypeCache { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, WasmStructInfo> Structs { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, WasmArrayInfo> Arrays { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, WasmStaticFieldInfo> StaticFields { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, int> CctorGuardGlobals { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, int> CctorEnsureFuncs { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, WasmMethodInfo> Methods { get; } = new(StringComparer.Ordinal);
    public List<WasmMethodInfo> ImportedMethods { get; } = new();
    public List<WasmMethodInfo> DefinedMethods { get; } = new();
    public Dictionary<string, WasmVirtualDispatchInfo> VirtualDispatches { get; } = new(StringComparer.Ordinal);
    public Dictionary<string, (int DataIdx, int CharLen, int HelperFuncIdx)> StringLiterals { get; } = new(StringComparer.Ordinal);
    public List<byte[]> PassiveDataSegments { get; } = new();
    public List<int> FuncTableEntries { get; } = new(); // index 0 unused (slot 0 = null), slots 1..N are func indices
    public Dictionary<string, (int InvokeFuncIdx, int CallIndirectTypeIdx, WasmFuncSig DelSig)> DelegateInvokers { get; } = new(StringComparer.Ordinal);

    // Intrinsic helper func indices
    public int StringConcatFuncIdx { get; set; } = -1;
    public int StringEqualsFuncIdx { get; set; } = -1;
    public int StringFromCharsFuncIdx { get; set; } = -1;
    public int ReadStringFromScratchFuncIdx { get; set; } = -1;
    public int DelegateCombineFuncIdx { get; set; } = -1;
    public int DebugEnterFuncIdx { get; set; } = -1;
    public int DebugStepFuncIdx { get; set; } = -1;
    public int DebugExitFuncIdx { get; set; } = -1;
    public bool UsesLinearMemory { get; set; }
    public bool UsesStringFromChars { get; set; }
    public int TotalGlobals { get; private set; }
    private int _nextTypeId = 10; // 1=Object, 2=String, 3=Delegate, 4..9=RefCells/Boxes

    public WasmModulePlan(CilAssemblyReader asm)
    {
        Asm = asm;
        InitCoreTypes();
    }

    private void InitCoreTypes()
    {
        // 0: Object = (sub (struct (field i32)))
        AddRecType(b => { b.WriteByte(0x50); b.WriteByte(0x00); b.WriteByte(0x5F); b.WriteUleb32(1); b.WriteByte(0x7F); b.WriteByte(0x00); });
        // 1: CharArray = (array (mut i16))
        AddRecType(b => { b.WriteByte(0x5E); b.WriteByte(0x77); b.WriteByte(0x01); });
        // 2: String = (sub final 0 (struct (field i32) (field (ref 1))))
        AddRecType(b =>
        {
            b.WriteByte(0x4F); b.WriteByte(0x01); b.WriteUleb32(ObjectTypeIdx);
            b.WriteByte(0x5F); b.WriteUleb32(2);
            b.WriteByte(0x7F); b.WriteByte(0x00);
            WasmValType.Ref(CharArrayTypeIdx).WriteTo(b); b.WriteByte(0x00);
        });
        // 3: Delegate = (sub final 0 (struct (field i32) (field (mut (ref null 0))) (field (mut i32)) (field (mut (ref null 3)))))
        AddRecType(b =>
        {
            b.WriteByte(0x4F); b.WriteByte(0x01); b.WriteUleb32(ObjectTypeIdx);
            b.WriteByte(0x5F); b.WriteUleb32(4);
            b.WriteByte(0x7F); b.WriteByte(0x00);
            WasmValType.RefNull(ObjectTypeIdx).WriteTo(b); b.WriteByte(0x01);
            b.WriteByte(0x7F); b.WriteByte(0x01);
            WasmValType.RefNull(DelegateTypeIdx).WriteTo(b); b.WriteByte(0x01);
        });
        // 4: ExnTagFunc = (func (param (ref null 0)))
        AddRecType(b =>
        {
            b.WriteByte(0x60);
            b.WriteUleb32(1); WasmValType.RefNull(ObjectTypeIdx).WriteTo(b);
            b.WriteUleb32(0);
        });
        // 5: ExnBlock = (func (result (ref null 0)))
        AddRecType(b =>
        {
            b.WriteByte(0x60);
            b.WriteUleb32(0);
            b.WriteUleb32(1); WasmValType.RefNull(ObjectTypeIdx).WriteTo(b);
        });
        // 6..10: RefCells (sub 0 (struct (field i32) (field (mut T))))
        AddSingleFieldSub0(WasmValType.I32, mutable: true);
        AddSingleFieldSub0(WasmValType.I64, mutable: true);
        AddSingleFieldSub0(WasmValType.F32, mutable: true);
        AddSingleFieldSub0(WasmValType.F64, mutable: true);
        AddSingleFieldSub0(WasmValType.RefNull(ObjectTypeIdx), mutable: true);
        // 11..16: Boxed primitives (sub 0 (struct (field i32) (field (mut T))))
        AddSingleFieldSub0(WasmValType.I32, mutable: true); // BoxI32
        AddSingleFieldSub0(WasmValType.I64, mutable: true); // BoxI64
        AddSingleFieldSub0(WasmValType.F32, mutable: true); // BoxF32
        AddSingleFieldSub0(WasmValType.F64, mutable: true); // BoxF64
        AddSingleFieldSub0(WasmValType.I32, mutable: true); // BoxBool
        AddSingleFieldSub0(WasmValType.I32, mutable: true); // BoxChar
    }

    private void AddSingleFieldSub0(WasmValType fieldType, bool mutable)
    {
        AddRecType(b =>
        {
            b.WriteByte(0x4F); b.WriteByte(0x01); b.WriteUleb32(ObjectTypeIdx);
            b.WriteByte(0x5F); b.WriteUleb32(2);
            b.WriteByte(0x7F); b.WriteByte(0x00);
            fieldType.WriteTo(b); b.WriteByte(mutable ? (byte)0x01 : (byte)0x00);
        });
    }

    public int AddRecType(Action<WasmByteBuffer> writer)
    {
        int idx = RecTypeWriters.Count;
        RecTypeWriters.Add(writer);
        return idx;
    }

    public int InternFuncType(WasmFuncSig sig)
    {
        if (FuncTypeCache.TryGetValue(sig.SigKey, out int idx)) return idx;
        idx = AddRecType(b =>
        {
            b.WriteByte(0x60);
            b.WriteUleb32(sig.Params.Length);
            foreach (var p in sig.Params) p.WriteTo(b);
            b.WriteUleb32(sig.Results.Length);
            foreach (var r in sig.Results) r.WriteTo(b);
        });
        FuncTypeCache[sig.SigKey] = idx;
        return idx;
    }

    public static WasmValType ToStackValType(CilType t)
    {
        if (t.Kind == CilTypeKind.Void) throw new InvalidOperationException("Void is not a value type");
        if (t.IsPrimitiveI32) return WasmValType.I32;
        if (t.IsPrimitiveI64) return WasmValType.I64;
        if (t.IsPrimitiveF32) return WasmValType.F32;
        if (t.IsPrimitiveF64) return WasmValType.F64;
        return WasmValType.RefNull(ObjectTypeIdx);
    }

    public static WasmValType ToFieldStorageType(CilType t)
    {
        if (t.Kind is CilTypeKind.Boolean or CilTypeKind.Byte or CilTypeKind.SByte) return WasmValType.I8;
        if (t.Kind is CilTypeKind.Char or CilTypeKind.Int16 or CilTypeKind.UInt16) return WasmValType.I16;
        return ToStackValType(t);
    }

    public static int GetRefCellTypeIdx(CilType elemType)
    {
        if (elemType.IsPrimitiveI32) return RefCellI32Idx;
        if (elemType.IsPrimitiveI64) return RefCellI64Idx;
        if (elemType.IsPrimitiveF32) return RefCellF32Idx;
        if (elemType.IsPrimitiveF64) return RefCellF64Idx;
        return RefCellObjIdx;
    }

    public static int GetBoxTypeIdx(CilType primType) => primType.Kind switch
    {
        CilTypeKind.Boolean => BoxBoolIdx,
        CilTypeKind.Char => BoxCharIdx,
        _ when primType.IsPrimitiveI32 => BoxI32Idx,
        _ when primType.IsPrimitiveI64 => BoxI64Idx,
        _ when primType.IsPrimitiveF32 => BoxF32Idx,
        _ when primType.IsPrimitiveF64 => BoxF64Idx,
        _ => ObjectTypeIdx
    };

    public WasmStructInfo EnsureStructType(CilType type)
    {
        if (Structs.TryGetValue(type.Key, out var existing)) return existing;
        if (type.Kind is not (CilTypeKind.Class or CilTypeKind.Struct))
            throw new InvalidOperationException($"Cannot build struct layout for {type} ({type.Kind})");

        int baseWasmIdx = ObjectTypeIdx;
        var allFields = new List<WasmFieldLayout>();

        var baseType = Asm.GetBaseType(type);
        if (baseType != null && baseType.Kind == CilTypeKind.Class)
        {
            var baseInfo = EnsureStructType(baseType);
            baseWasmIdx = baseInfo.WasmTypeIdx;
            allFields.AddRange(baseInfo.AllFields);
        }

        // Field index 0 is always type_id (i32)
        var td = Asm.Md.GetTypeDefinition(type.DefHandle);
        var ctx = new GenericContext(type.TypeArgs, Array.Empty<CilType>());
        foreach (var fh in td.GetFields())
        {
            var fd = Asm.Md.GetFieldDefinition(fh);
            if ((fd.Attributes & FieldAttributes.Static) != 0) continue;
            var fType = Asm.DecodeFieldType(fh, ctx);
            WasmValType storage;
            if (fType.Kind == CilTypeKind.String)
            {
                storage = WasmValType.RefNull(StringTypeIdx);
            }
            else if (fType.Kind == CilTypeKind.Array && fType.ElementType != null
                && (fType.ElementType.IsPrimitiveScalar || fType.ElementType.Kind == CilTypeKind.String))
            {
                storage = WasmValType.RefNull(EnsureArrayType(fType.ElementType).WrapperStructTypeIdx);
            }
            else
            {
                storage = ToFieldStorageType(fType);
            }
            int wasmFieldIdx = 1 + allFields.Count;
            allFields.Add(new WasmFieldLayout(
                Name: Asm.Md.GetString(fd.Name),
                FieldHandle: fh,
                DeclaringType: type,
                FieldType: fType,
                WasmFieldIndex: wasmFieldIdx,
                StorageType: storage));
        }

        int typeId = _nextTypeId++;
        bool isFinal = type.Kind == CilTypeKind.Struct || (td.Attributes & TypeAttributes.Sealed) != 0;
        int wasmTypeIdx = AddRecType(b =>
        {
            b.WriteByte(isFinal ? (byte)0x4F : (byte)0x50); // final sub for structs & sealed classes
            b.WriteByte(0x01);
            b.WriteUleb32(baseWasmIdx);
            b.WriteByte(0x5F); // struct
            b.WriteUleb32(1 + allFields.Count);
            b.WriteByte(0x7F); b.WriteByte(0x00); // field 0: immutable i32 type_id
            foreach (var f in allFields)
            {
                f.StorageType.WriteTo(b);
                b.WriteByte(0x01); // mutable
            }
        });

        var info = new WasmStructInfo
        {
            CilType = type,
            WasmTypeIdx = wasmTypeIdx,
            TypeId = typeId,
            BaseWasmTypeIdx = baseWasmIdx
        };
        info.AllFields.AddRange(allFields);
        Structs[type.Key] = info;

        // Also ensure any nested struct field types are registered
        foreach (var f in allFields)
        {
            if (f.FieldType.Kind == CilTypeKind.Struct) EnsureStructType(f.FieldType);
            else if (f.FieldType.Kind == CilTypeKind.Array) EnsureArrayType(f.FieldType.ElementType!);
        }

        return info;
    }

    public static string CanonicalArrayKey(CilType elemType) => elemType.Kind switch
    {
        CilTypeKind.Boolean or CilTypeKind.Byte or CilTypeKind.SByte => "__arr_i8",
        CilTypeKind.Char or CilTypeKind.Int16 or CilTypeKind.UInt16 => "__arr_i16",
        CilTypeKind.Int32 or CilTypeKind.UInt32 => "__arr_i32",
        CilTypeKind.Int64 or CilTypeKind.UInt64 => "__arr_i64",
        CilTypeKind.Single => "__arr_f32",
        CilTypeKind.Double => "__arr_f64",
        _ => elemType.Key
    };

    public WasmArrayInfo GetArrayInfo(CilType elemType) => Arrays[CanonicalArrayKey(elemType)];

    public WasmArrayInfo EnsureArrayType(CilType elemType)
    {
        string key = CanonicalArrayKey(elemType);
        if (Arrays.TryGetValue(key, out var existing)) return existing;
        var storage = ToFieldStorageType(elemType);
        int rawArrIdx = AddRecType(b =>
        {
            b.WriteByte(0x5E); // array
            storage.WriteTo(b);
            b.WriteByte(0x01); // mutable
        });
        int wrapperIdx = AddRecType(b =>
        {
            b.WriteByte(0x4F); b.WriteByte(0x01); b.WriteUleb32(ObjectTypeIdx); // sub final Object
            b.WriteByte(0x5F); b.WriteUleb32(2);
            b.WriteByte(0x7F); b.WriteByte(0x00);
            WasmValType.RefNull(rawArrIdx).WriteTo(b); b.WriteByte(0x00); // immutable raw array ref
        });
        var info = new WasmArrayInfo
        {
            ElementType = elemType,
            RawArrayTypeIdx = rawArrIdx,
            WrapperStructTypeIdx = wrapperIdx,
            TypeId = _nextTypeId++,
            StorageType = storage
        };
        Arrays[key] = info;
        if (elemType.Kind == CilTypeKind.Struct) EnsureStructType(elemType);
        return info;
    }

    public int GetWasmConcreteTypeIdx(CilType type) => type.Kind switch
    {
        CilTypeKind.Object => ObjectTypeIdx,
        CilTypeKind.String => StringTypeIdx,
        CilTypeKind.Delegate => DelegateTypeIdx,
        CilTypeKind.Array => EnsureArrayType(type.ElementType!).WrapperStructTypeIdx,
        CilTypeKind.Class or CilTypeKind.Struct => EnsureStructType(type).WasmTypeIdx,
        CilTypeKind.Interface => ObjectTypeIdx,
        _ when type.IsPrimitiveScalar => GetBoxTypeIdx(type),
        _ => ObjectTypeIdx
    };

    public WasmStaticFieldInfo EnsureStaticField(CilType declType, FieldDefinitionHandle fh, string fieldName)
    {
        string key = $"{declType.Key}::{fieldName}";
        if (StaticFields.TryGetValue(key, out var existing)) return existing;
        var ctx = new GenericContext(declType.TypeArgs, Array.Empty<CilType>());
        var fType = Asm.DecodeFieldType(fh, ctx);
        var wt = ToStackValType(fType);
        int globalIdx = TotalGlobals++;
        var info = new WasmStaticFieldInfo
        {
            Key = key,
            DeclaringType = declType,
            FieldType = fType,
            GlobalIdx = globalIdx,
            WasmType = wt
        };
        StaticFields[key] = info;
        if (fType.Kind == CilTypeKind.Struct) EnsureStructType(fType);
        else if (fType.Kind == CilTypeKind.Array) EnsureArrayType(fType.ElementType!);
        return info;
    }

    public int InternStringLiteral(string value)
    {
        if (StringLiterals.TryGetValue(value, out var existing)) return existing.DataIdx;
        byte[] utf16 = System.Text.Encoding.Unicode.GetBytes(value);
        int dataIdx = PassiveDataSegments.Count;
        PassiveDataSegments.Add(utf16);
        StringLiterals[value] = (dataIdx, value.Length, -1);
        return dataIdx;
    }

    public WasmFuncSig BuildWasmMethodSig(MethodSignature<CilType> cilSig, bool isStatic)
    {
        var p = new List<WasmValType>(cilSig.ParameterTypes.Length + (isStatic ? 0 : 1));
        if (!isStatic) p.Add(WasmValType.RefNull(ObjectTypeIdx));
        foreach (var pt in cilSig.ParameterTypes) p.Add(ToStackValType(pt));
        var r = cilSig.ReturnType.Kind == CilTypeKind.Void
            ? Array.Empty<WasmValType>()
            : new[] { ToStackValType(cilSig.ReturnType) };
        return new WasmFuncSig(p.ToArray(), r);
    }

    public bool HasStaticCctor(CilType declType, out MethodDefinitionHandle cctorHandle)
    {
        cctorHandle = default;
        if (declType.DefHandle.IsNil) return false;
        var td = Asm.Md.GetTypeDefinition(declType.DefHandle);
        foreach (var mh in td.GetMethods())
        {
            var md = Asm.Md.GetMethodDefinition(mh);
            if (Asm.Md.GetString(md.Name) == ".cctor")
            {
                cctorHandle = mh;
                return true;
            }
        }
        return false;
    }

    public int AllocateCctorGuardGlobal(CilType declType)
    {
        if (CctorGuardGlobals.TryGetValue(declType.Key, out int g)) return g;
        g = TotalGlobals++;
        CctorGuardGlobals[declType.Key] = g;
        return g;
    }

    /// <summary>
    /// Full reachability & monomorphization discovery from all [AvidExport] roots.
    /// </summary>
    public void DiscoverFromExports(bool enableDebug = false)
    {
        var queue = new Queue<CilMethodKey>();

        void EnqueueMethod(CilMethodKey key)
        {
            if (Methods.ContainsKey(key.Key)) return;
            var mdef = Asm.Md.GetMethodDefinition(key.MethodHandle);
            bool isStatic = (mdef.Attributes & MethodAttributes.Static) != 0;
            bool isVirtual = (mdef.Attributes & MethodAttributes.Virtual) != 0;
            bool isAbstract = (mdef.Attributes & MethodAttributes.Abstract) != 0;
            bool isCtor = key.MethodName == ".ctor";
            var ctx = new GenericContext(key.DeclaringType.TypeArgs, key.MethodTypeArgs);
            var sig = Asm.DecodeMethodSignature(key.MethodHandle, ctx);
            var (exportName, importInfo) = Asm.ReadMethodCustomAttributes(key.MethodHandle);

            bool isScratchIntrinsic =
                key.DeclaringType.FullName == "AvidScript.UeScratch" && mdef.RelativeVirtualAddress == 0 &&
                key.MethodName is "ReadI32" or "WriteI32" or "ReadI64" or "WriteI64" or "ReadF32" or "WriteF32" or "ReadF64" or "WriteF64" or "ReadU16" or "WriteU16" or "ReadStringUtf16";
            if (isScratchIntrinsic) UsesLinearMemory = true;

            bool isStringFromChars =
                key.DeclaringType.Kind == CilTypeKind.String && mdef.RelativeVirtualAddress == 0 && key.MethodName == "FromChars";
            if (isStringFromChars)
            {
                UsesStringFromChars = true;
                EnsureArrayType(CilType.Char);
            }

            bool isMathIntrinsic =
                (key.DeclaringType.FullName is "System.Math" or "System.MathF") && mdef.RelativeVirtualAddress == 0 &&
                key.MethodName is "Sqrt" or "Abs" or "Floor" or "Ceiling" or "Round" or "Truncate";

            bool isIntrinsic =
                isScratchIntrinsic ||
                isStringFromChars ||
                isMathIntrinsic ||
                (key.DeclaringType.Kind == CilTypeKind.String && mdef.RelativeVirtualAddress == 0 && key.MethodName is "get_Length" or "get_Chars" or "get_Item" or "Concat" or "Equals") ||
                (key.DeclaringType.FullName == "System.Array" && mdef.RelativeVirtualAddress == 0 && key.MethodName == "get_Length") ||
                (key.DeclaringType.Kind == CilTypeKind.Delegate && key.MethodName is ".ctor" or "Invoke");

            var info = new WasmMethodInfo
            {
                Key = key,
                Signature = sig,
                IsStatic = isStatic,
                IsVirtual = isVirtual,
                IsAbstract = isAbstract,
                IsConstructor = isCtor,
                IsIntrinsic = isIntrinsic,
                ImportInfo = importInfo,
                ExportName = exportName
            };
            Methods[key.Key] = info;

            if (key.DeclaringType.Kind is CilTypeKind.Class or CilTypeKind.Struct)
                EnsureStructType(key.DeclaringType);
            foreach (var pt in sig.ParameterTypes) RegisterTypeRefs(pt);
            if (sig.ReturnType.Kind != CilTypeKind.Void) RegisterTypeRefs(sig.ReturnType);

            if (HasStaticCctor(key.DeclaringType, out var cctorMh) && key.MethodName != ".cctor")
            {
                AllocateCctorGuardGlobal(key.DeclaringType);
                EnqueueMethod(new CilMethodKey(key.DeclaringType, cctorMh, ".cctor", Array.Empty<CilType>()));
            }

            if (importInfo.HasValue)
            {
                ImportedMethods.Add(info);
                return;
            }
            if (isAbstract || isIntrinsic || mdef.RelativeVirtualAddress == 0)
            {
                return;
            }

            info.DecodedBody = CilBodyDecoder.Decode(Asm.PeReader.GetMethodBody(mdef.RelativeVirtualAddress));
            DefinedMethods.Add(info);
            queue.Enqueue(key);
        }

        void RegisterTypeRefs(CilType t)
        {
            if (t.Kind == CilTypeKind.ByRef) { RegisterTypeRefs(t.ElementType!); return; }
            if (t.Kind == CilTypeKind.Array) { EnsureArrayType(t.ElementType!); RegisterTypeRefs(t.ElementType!); return; }
            if (t.Kind is CilTypeKind.Class or CilTypeKind.Struct) EnsureStructType(t);
        }

        // Seed roots: all [AvidExport] methods + AvidScheduler.PumpTick + AvidScheduler.PendingCount
        foreach (var tdHandle in Asm.Md.TypeDefinitions)
        {
            var td = Asm.Md.GetTypeDefinition(tdHandle);
            if (td.GetGenericParameters().Count > 0) continue;
            var declType = Asm.ResolveTypeDef(tdHandle);
            foreach (var mh in td.GetMethods())
            {
                var (exportName, importInfo) = Asm.ReadMethodCustomAttributes(mh);
                if (exportName != null || (enableDebug && importInfo.HasValue && importInfo.Value.Module == "debug"))
                {
                    string mName = Asm.Md.GetString(Asm.Md.GetMethodDefinition(mh).Name);
                    EnqueueMethod(new CilMethodKey(declType, mh, mName, Array.Empty<CilType>()));
                }
            }
        }

        // Track virtual/interface call sites so we resolve concrete implementations as new types appear
        var virtualCalls = new List<CilMethodKey>();
        var delegateTargets = new HashSet<string>(StringComparer.Ordinal);

        void ProcessVirtualResolutions()
        {
            // Snapshot concrete types discovered so far
            var concreteTypes = Structs.Values.ToList();
            foreach (var targetKey in virtualCalls)
            {
                string dKey = targetKey.Key;
                if (!VirtualDispatches.TryGetValue(dKey, out var disp))
                {
                    var ctx = new GenericContext(targetKey.DeclaringType.TypeArgs, targetKey.MethodTypeArgs);
                    var sig = Asm.DecodeMethodSignature(targetKey.MethodHandle, ctx);
                    disp = new WasmVirtualDispatchInfo
                    {
                        DispatchKey = dKey,
                        TargetMethod = targetKey,
                        Signature = BuildWasmMethodSig(sig, isStatic: false)
                    };
                    VirtualDispatches[dKey] = disp;
                }

                foreach (var st in concreteTypes)
                {
                    if (disp.Implementations.Any(x => x.TypeId == st.TypeId)) continue;
                    if (!IsAssignableTo(st.CilType, targetKey.DeclaringType)) continue;
                    var implKey = ResolveVirtualImplementation(st.CilType, targetKey);
                    if (implKey != null)
                    {
                        EnqueueMethod(implKey);
                        if (Methods.TryGetValue(implKey.Key, out var implInfo) && !implInfo.IsAbstract)
                        {
                            disp.Implementations.Add((st.TypeId, st.WasmTypeIdx, implInfo));
                        }
                    }
                }
            }
        }

        // Fixed-point worklist
        while (queue.Count > 0)
        {
            while (queue.Count > 0)
            {
                var mk = queue.Dequeue();
                var mInfo = Methods[mk.Key];
                var body = mInfo.DecodedBody!;
                var ctx = new GenericContext(mk.DeclaringType.TypeArgs, mk.MethodTypeArgs);

                foreach (var loc in Asm.DecodeLocals(body.LocalSignature, ctx))
                    RegisterTypeRefs(loc);

                foreach (var er in body.ExceptionRegions)
                {
                    if (er.Kind == ExceptionRegionKind.Catch && !er.CatchType.IsNil)
                        RegisterTypeRefs(Asm.ResolveEntityType(er.CatchType, ctx));
                }

                CilType? constrainedType = null;
                foreach (var ins in body.Instructions)
                {
                    switch (ins.OpCode)
                    {
                        case ILOpCode.Constrained:
                            constrainedType = Asm.ResolveEntityType(ins.Token, ctx);
                            RegisterTypeRefs(constrainedType);
                            continue;

                        case ILOpCode.Ldstr:
                            InternStringLiteral(Asm.Md.GetUserString(ins.UserString));
                            break;

                        case ILOpCode.Newarr:
                            EnsureArrayType(Asm.ResolveEntityType(ins.Token, ctx));
                            break;

                        case ILOpCode.Box:
                        case ILOpCode.Unbox:
                        case ILOpCode.Unbox_any:
                        case ILOpCode.Isinst:
                        case ILOpCode.Castclass:
                        case ILOpCode.Initobj:
                        case ILOpCode.Ldobj:
                        case ILOpCode.Stobj:
                        case ILOpCode.Ldelem:
                        case ILOpCode.Stelem:
                        case ILOpCode.Ldelema:
                            RegisterTypeRefs(Asm.ResolveEntityType(ins.Token, ctx));
                            break;

                        case ILOpCode.Ldfld:
                        case ILOpCode.Ldflda:
                        case ILOpCode.Stfld:
                        {
                            var (decl, _, _) = Asm.ResolveField(ins.Token, ctx);
                            RegisterTypeRefs(decl);
                            break;
                        }

                        case ILOpCode.Ldsfld:
                        case ILOpCode.Ldsflda:
                        case ILOpCode.Stsfld:
                        {
                            var (decl, fh, fname) = Asm.ResolveField(ins.Token, ctx);
                            EnsureStaticField(decl, fh, fname);
                            if (HasStaticCctor(decl, out var cctorMh))
                            {
                                AllocateCctorGuardGlobal(decl);
                                EnqueueMethod(new CilMethodKey(decl, cctorMh, ".cctor", Array.Empty<CilType>()));
                            }
                            break;
                        }

                        case ILOpCode.Ldftn:
                        {
                            var target = Asm.ResolveMethod(ins.Token, ctx);
                            EnqueueMethod(target);
                            delegateTargets.Add(target.Key);
                            break;
                        }

                        case ILOpCode.Newobj:
                        {
                            var target = Asm.ResolveMethod(ins.Token, ctx);
                            RegisterTypeRefs(target.DeclaringType);
                            EnqueueMethod(target);
                            break;
                        }

                        case ILOpCode.Call:
                        {
                            var target = Asm.ResolveMethod(ins.Token, ctx);
                            EnqueueMethod(target);
                            break;
                        }

                        case ILOpCode.Callvirt:
                        {
                            var target = Asm.ResolveMethod(ins.Token, ctx);
                            if (constrainedType != null)
                            {
                                var concrete = ResolveVirtualImplementation(constrainedType, target) ?? target;
                                EnqueueMethod(concrete);
                            }
                            else if (target.DeclaringType.Kind == CilTypeKind.Delegate && target.MethodName == "Invoke")
                            {
                                EnqueueMethod(target);
                                var delSig = BuildWasmMethodSig(Methods[target.Key].Signature, isStatic: false);
                                if (!DelegateInvokers.ContainsKey(delSig.SigKey))
                                {
                                    int indirectTypeIdx = InternFuncType(delSig);
                                    DelegateInvokers[delSig.SigKey] = (-1, indirectTypeIdx, delSig);
                                }
                            }
                            else
                            {
                                EnqueueMethod(target);
                                var mdef = Asm.Md.GetMethodDefinition(target.MethodHandle);
                                if ((mdef.Attributes & MethodAttributes.Virtual) != 0 && target.DeclaringType.Kind is CilTypeKind.Class or CilTypeKind.Interface or CilTypeKind.Object)
                                {
                                    if (!virtualCalls.Contains(target)) virtualCalls.Add(target);
                                }
                            }
                            break;
                        }
                    }
                    constrainedType = null;
                }
            }

            int beforeCount = Methods.Count;
            ProcessVirtualResolutions();
            if (Methods.Count == beforeCount && queue.Count == 0) break;
        }

        // Assign function indices:
        // 1. Imported functions come FIRST (WebAssembly rule!)
        int nextFuncIdx = 0;
        foreach (var imp in ImportedMethods)
        {
            var sig = BuildWasmMethodSig(imp.Signature, imp.IsStatic);
            imp.FuncTypeIdx = InternFuncType(sig);
            imp.FuncIdx = nextFuncIdx++;
            if (imp.ImportInfo.HasValue && imp.ImportInfo.Value.Module == "debug")
            {
                if (imp.ImportInfo.Value.Name == "enter") DebugEnterFuncIdx = imp.FuncIdx;
                else if (imp.ImportInfo.Value.Name == "step") DebugStepFuncIdx = imp.FuncIdx;
                else if (imp.ImportInfo.Value.Name == "exit") DebugExitFuncIdx = imp.FuncIdx;
            }
        }

        // 2. Defined CIL methods
        foreach (var def in DefinedMethods)
        {
            var sig = BuildWasmMethodSig(def.Signature, def.IsStatic);
            def.FuncTypeIdx = InternFuncType(sig);
            def.FuncIdx = nextFuncIdx++;
        }

        // 3. Struct helpers (new_default, clone, reset, copy) for all C# structs
        foreach (var st in Structs.Values)
        {
            if (st.CilType.Kind == CilTypeKind.Struct)
            {
                st.NewDefaultFuncIdx = nextFuncIdx++;
                st.CloneFuncIdx = nextFuncIdx++;
                st.ResetFuncIdx = nextFuncIdx++;
                st.CopyFuncIdx = nextFuncIdx++;
            }
        }

        // 4. Lazy .cctor ensure helpers
        foreach (var key in CctorGuardGlobals.Keys.ToList())
        {
            CctorEnsureFuncs[key] = nextFuncIdx++;
        }

        // 5. Virtual / interface dispatchers
        foreach (var disp in VirtualDispatches.Values)
        {
            disp.FuncTypeIdx = InternFuncType(disp.Signature);
            disp.FuncIdx = nextFuncIdx++;
        }

        // 6. Delegate trampolines (normalize static vs instance target to uniform (target, args...) -> ret)
        // Slot 0 reserved as null
        FuncTableEntries.Clear();
        foreach (var targetKey in delegateTargets)
        {
            var m = Methods[targetKey];
            m.DelegateTrampolineSlot = 1 + FuncTableEntries.Count;
            if (m.IsStatic)
            {
                // Static target needs a 1-line wrapper that drops the unused target param
                m.DelegateTrampolineFuncIdx = nextFuncIdx++;
                FuncTableEntries.Add(m.DelegateTrampolineFuncIdx);
            }
            else
            {
                m.DelegateTrampolineFuncIdx = m.FuncIdx;
                FuncTableEntries.Add(m.FuncIdx);
            }
        }

        // 7. Delegate multicast invokers
        foreach (var sigKey in DelegateInvokers.Keys.ToList())
        {
            var cur = DelegateInvokers[sigKey];
            DelegateInvokers[sigKey] = (nextFuncIdx++, cur.CallIndirectTypeIdx, cur.DelSig);
        }

        // 8. CoreLib intrinsics: String.Concat, String.Equals, optional String.FromChars, optional UeScratch.ReadStringUtf16
        StringConcatFuncIdx = nextFuncIdx++;
        StringEqualsFuncIdx = nextFuncIdx++;
        if (UsesStringFromChars)
        {
            StringFromCharsFuncIdx = nextFuncIdx++;
        }
        if (UsesLinearMemory)
        {
            ReadStringFromScratchFuncIdx = nextFuncIdx++;
        }
    }

    private bool IsAssignableTo(CilType concrete, CilType target)
    {
        if (concrete.Equals(target)) return true;
        if (target.Kind == CilTypeKind.Object) return true;
        if (target.Kind == CilTypeKind.Interface)
        {
            return Asm.GetImplementedInterfaces(concrete).Contains(target);
        }
        var cur = Asm.GetBaseType(concrete);
        while (cur != null)
        {
            if (cur.Equals(target)) return true;
            cur = Asm.GetBaseType(cur);
        }
        return false;
    }

    private CilMethodKey? ResolveVirtualImplementation(CilType concrete, CilMethodKey ifaceOrVirt)
    {
        // Search up inheritance chain for matching method name & parameter count
        var cur = concrete;
        var expectedSig = Asm.DecodeMethodSignature(
            ifaceOrVirt.MethodHandle,
            new GenericContext(ifaceOrVirt.DeclaringType.TypeArgs, ifaceOrVirt.MethodTypeArgs));

        string explicitIfaceName = $"{ifaceOrVirt.DeclaringType.FullName}.{ifaceOrVirt.MethodName}";

        while (cur != null && !cur.DefHandle.IsNil)
        {
            var td = Asm.Md.GetTypeDefinition(cur.DefHandle);
            var ctx = new GenericContext(cur.TypeArgs, ifaceOrVirt.MethodTypeArgs);

            // Check explicit interface implementation first, then regular name
            foreach (var mh in td.GetMethods())
            {
                var md = Asm.Md.GetMethodDefinition(mh);
                if ((md.Attributes & MethodAttributes.Static) != 0) continue;
                string name = Asm.Md.GetString(md.Name);
                if (name != ifaceOrVirt.MethodName && !name.EndsWith("." + ifaceOrVirt.MethodName, StringComparison.Ordinal))
                    continue;
                if (md.GetGenericParameters().Count != ifaceOrVirt.MethodTypeArgs.Length) continue;
                var sig = Asm.DecodeMethodSignature(mh, ctx);
                if (sig.ParameterTypes.Length != expectedSig.ParameterTypes.Length) continue;
                return new CilMethodKey(cur, mh, name, ifaceOrVirt.MethodTypeArgs);
            }
            cur = Asm.GetBaseType(cur);
        }
        return null;
    }
}
