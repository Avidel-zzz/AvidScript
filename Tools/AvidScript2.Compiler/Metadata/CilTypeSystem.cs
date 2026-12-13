using System.Collections.Immutable;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Reflection.PortableExecutable;

namespace AvidScript2.Compiler.Metadata;

public enum CilTypeKind
{
    Void,
    Boolean, SByte, Byte, Int16, UInt16, Int32, UInt32, Int64, UInt64, Single, Double, Char, IntPtr, UIntPtr,
    String,
    Object,
    Class,
    Struct,
    Enum,
    Interface,
    Delegate,
    Array,
    ByRef,
    GenericTypeParam,
    GenericMethodParam
}

public sealed class CilType : IEquatable<CilType>
{
    public CilTypeKind Kind { get; }
    public TypeDefinitionHandle DefHandle { get; }
    public string FullName { get; }
    public CilType[] TypeArgs { get; }
    public CilType? ElementType { get; }
    public int GenericIndex { get; }
    public string Key { get; }

    public static readonly CilType Void = new(CilTypeKind.Void, "System.Void");
    public static readonly CilType Boolean = new(CilTypeKind.Boolean, "System.Boolean");
    public static readonly CilType SByte = new(CilTypeKind.SByte, "System.SByte");
    public static readonly CilType Byte = new(CilTypeKind.Byte, "System.Byte");
    public static readonly CilType Int16 = new(CilTypeKind.Int16, "System.Int16");
    public static readonly CilType UInt16 = new(CilTypeKind.UInt16, "System.UInt16");
    public static readonly CilType Int32 = new(CilTypeKind.Int32, "System.Int32");
    public static readonly CilType UInt32 = new(CilTypeKind.UInt32, "System.UInt32");
    public static readonly CilType Int64 = new(CilTypeKind.Int64, "System.Int64");
    public static readonly CilType UInt64 = new(CilTypeKind.UInt64, "System.UInt64");
    public static readonly CilType Single = new(CilTypeKind.Single, "System.Single");
    public static readonly CilType Double = new(CilTypeKind.Double, "System.Double");
    public static readonly CilType Char = new(CilTypeKind.Char, "System.Char");
    public static readonly CilType IntPtr = new(CilTypeKind.IntPtr, "System.IntPtr");
    public static readonly CilType UIntPtr = new(CilTypeKind.UIntPtr, "System.UIntPtr");
    public static readonly CilType String = new(CilTypeKind.String, "System.String");
    public static readonly CilType Object = new(CilTypeKind.Object, "System.Object");

    private CilType(CilTypeKind kind, string fullName)
    {
        Kind = kind;
        FullName = fullName;
        TypeArgs = System.Array.Empty<CilType>();
        Key = fullName;
    }

    public CilType(CilTypeKind kind, TypeDefinitionHandle defHandle, string fullName, CilType[] typeArgs)
    {
        Kind = kind;
        DefHandle = defHandle;
        FullName = fullName;
        TypeArgs = typeArgs;
        Key = typeArgs.Length == 0
            ? fullName
            : $"{fullName}<{string.Join(",", typeArgs.Select(t => t.Key))}>";
    }

    private CilType(CilTypeKind kind, CilType element)
    {
        Kind = kind;
        ElementType = element;
        FullName = kind == CilTypeKind.Array ? $"{element.FullName}[]" : $"{element.FullName}&";
        TypeArgs = System.Array.Empty<CilType>();
        Key = kind == CilTypeKind.Array ? $"{element.Key}[]" : $"{element.Key}&";
    }

    private CilType(CilTypeKind kind, int index)
    {
        Kind = kind;
        GenericIndex = index;
        FullName = kind == CilTypeKind.GenericTypeParam ? $"!{index}" : $"!!{index}";
        TypeArgs = System.Array.Empty<CilType>();
        Key = FullName;
    }

    public static CilType MakeArray(CilType elem) => new(CilTypeKind.Array, elem);
    public static CilType MakeByRef(CilType elem) => new(CilTypeKind.ByRef, elem);
    public static CilType MakeGenericTypeParam(int index) => new(CilTypeKind.GenericTypeParam, index);
    public static CilType MakeGenericMethodParam(int index) => new(CilTypeKind.GenericMethodParam, index);

    public bool IsPrimitiveI32 => Kind is CilTypeKind.Boolean or CilTypeKind.SByte or CilTypeKind.Byte
        or CilTypeKind.Int16 or CilTypeKind.UInt16 or CilTypeKind.Int32 or CilTypeKind.UInt32
        or CilTypeKind.Char or CilTypeKind.IntPtr or CilTypeKind.UIntPtr or CilTypeKind.Enum;

    public bool IsPrimitiveI64 => Kind is CilTypeKind.Int64 or CilTypeKind.UInt64;
    public bool IsPrimitiveF32 => Kind == CilTypeKind.Single;
    public bool IsPrimitiveF64 => Kind == CilTypeKind.Double;
    public bool IsPrimitiveScalar => IsPrimitiveI32 || IsPrimitiveI64 || IsPrimitiveF32 || IsPrimitiveF64;
    public bool IsSignedSmallInt => Kind is CilTypeKind.SByte or CilTypeKind.Int16;
    public bool IsUnsignedSmallInt => Kind is CilTypeKind.Boolean or CilTypeKind.Byte or CilTypeKind.UInt16 or CilTypeKind.Char;
    public bool IsUnsignedInt => Kind is CilTypeKind.Boolean or CilTypeKind.Byte or CilTypeKind.UInt16 or CilTypeKind.UInt32 or CilTypeKind.UInt64 or CilTypeKind.Char or CilTypeKind.UIntPtr;
    public bool IsGcObjectRef => Kind is CilTypeKind.Object or CilTypeKind.String or CilTypeKind.Class
        or CilTypeKind.Struct or CilTypeKind.Interface or CilTypeKind.Delegate or CilTypeKind.Array;

    public CilType Substitute(CilType[] typeArgs, CilType[] methodArgs) => Kind switch
    {
        CilTypeKind.GenericTypeParam => typeArgs[GenericIndex],
        CilTypeKind.GenericMethodParam => methodArgs[GenericIndex],
        CilTypeKind.Array => MakeArray(ElementType!.Substitute(typeArgs, methodArgs)),
        CilTypeKind.ByRef => MakeByRef(ElementType!.Substitute(typeArgs, methodArgs)),
        _ when TypeArgs.Length > 0 => new CilType(
            Kind, DefHandle, FullName,
            TypeArgs.Select(a => a.Substitute(typeArgs, methodArgs)).ToArray()),
        _ => this
    };

    public bool Equals(CilType? other) => other is not null && Key == other.Key;
    public override bool Equals(object? obj) => obj is CilType other && Equals(other);
    public override int GetHashCode() => Key.GetHashCode(StringComparison.Ordinal);
    public override string ToString() => Key;
}

public readonly record struct GenericContext(CilType[] TypeArgs, CilType[] MethodArgs)
{
    public static readonly GenericContext Empty = new(Array.Empty<CilType>(), Array.Empty<CilType>());
}

public sealed record CilMethodKey(
    CilType DeclaringType,
    MethodDefinitionHandle MethodHandle,
    string MethodName,
    CilType[] MethodTypeArgs)
{
    public string Key { get; } = MethodTypeArgs.Length == 0
        ? $"{DeclaringType.Key}::{MethodName}#{MetadataTokens.GetRowNumber(MethodHandle)}"
        : $"{DeclaringType.Key}::{MethodName}<{string.Join(",", MethodTypeArgs.Select(t => t.Key))}>#{MetadataTokens.GetRowNumber(MethodHandle)}";

    public bool Equals(CilMethodKey? other) => other is not null && Key == other.Key;
    public override int GetHashCode() => Key.GetHashCode(StringComparison.Ordinal);
    public override string ToString() => Key;
}

public sealed class CilAssemblyReader : IDisposable
{
    public PEReader PeReader { get; }
    public MetadataReader Md { get; }
    private readonly Dictionary<TypeDefinitionHandle, string> _typeNames = new();
    private readonly Dictionary<string, TypeDefinitionHandle> _typesByName = new(StringComparer.Ordinal);
    private readonly CilSignatureProvider _sigProvider;

    public CilAssemblyReader(byte[] peBytes)
    {
        PeReader = new PEReader(new MemoryStream(peBytes, writable: false));
        Md = PeReader.GetMetadataReader();
        _sigProvider = new CilSignatureProvider(this);

        foreach (var tdHandle in Md.TypeDefinitions)
        {
            string fullName = ComputeFullName(tdHandle);
            _typeNames[tdHandle] = fullName;
            _typesByName[fullName] = tdHandle;
        }
    }

    public void Dispose() => PeReader.Dispose();

    public string GetTypeFullName(TypeDefinitionHandle handle)
    {
        if (_typeNames.TryGetValue(handle, out var cached)) return cached;
        return ComputeFullName(handle);
    }

    private string ComputeFullName(TypeDefinitionHandle handle)
    {
        var td = Md.GetTypeDefinition(handle);
        string name = Md.GetString(td.Name);
        var declaring = td.GetDeclaringType();
        if (!declaring.IsNil)
        {
            return $"{ComputeFullName(declaring)}+{name}";
        }
        string ns = Md.GetString(td.Namespace);
        return string.IsNullOrEmpty(ns) ? name : $"{ns}.{name}";
    }

    public CilType ResolveTypeDef(TypeDefinitionHandle handle, CilType[]? typeArgs = null)
    {
        string fullName = GetTypeFullName(handle);
        switch (fullName)
        {
            case "System.Void": return CilType.Void;
            case "System.Boolean": return CilType.Boolean;
            case "System.SByte": return CilType.SByte;
            case "System.Byte": return CilType.Byte;
            case "System.Int16": return CilType.Int16;
            case "System.UInt16": return CilType.UInt16;
            case "System.Int32": return CilType.Int32;
            case "System.UInt32": return CilType.UInt32;
            case "System.Int64": return CilType.Int64;
            case "System.UInt64": return CilType.UInt64;
            case "System.Single": return CilType.Single;
            case "System.Double": return CilType.Double;
            case "System.Char": return CilType.Char;
            case "System.IntPtr": return CilType.IntPtr;
            case "System.UIntPtr": return CilType.UIntPtr;
            case "System.String": return CilType.String;
            case "System.Object": return CilType.Object;
        }

        var td = Md.GetTypeDefinition(handle);
        var attrs = td.Attributes;
        CilTypeKind kind;
        if ((attrs & System.Reflection.TypeAttributes.Interface) != 0)
        {
            kind = CilTypeKind.Interface;
        }
        else
        {
            string? baseName = GetBaseTypeRawName(td);
            kind = baseName switch
            {
                "System.ValueType" => CilTypeKind.Struct,
                "System.Enum" => CilTypeKind.Enum,
                "System.Delegate" or "System.MulticastDelegate" => CilTypeKind.Delegate,
                _ => CilTypeKind.Class
            };
        }

        return new CilType(kind, handle, fullName, typeArgs ?? Array.Empty<CilType>());
    }

    public CilType? GetBaseType(CilType type)
    {
        if (type.DefHandle.IsNil || type.Kind is CilTypeKind.Interface or CilTypeKind.Object or CilTypeKind.String or CilTypeKind.Array)
            return null;

        var td = Md.GetTypeDefinition(type.DefHandle);
        if (td.BaseType.IsNil) return null;
        var ctx = new GenericContext(type.TypeArgs, Array.Empty<CilType>());
        return ResolveEntityType(td.BaseType, ctx);
    }

    public List<CilType> GetImplementedInterfaces(CilType type)
    {
        var result = new List<CilType>();
        if (type.DefHandle.IsNil) return result;
        var ctx = new GenericContext(type.TypeArgs, Array.Empty<CilType>());
        var td = Md.GetTypeDefinition(type.DefHandle);
        foreach (var implHandle in td.GetInterfaceImplementations())
        {
            var impl = Md.GetInterfaceImplementation(implHandle);
            result.Add(ResolveEntityType(impl.Interface, ctx));
        }
        var baseType = GetBaseType(type);
        if (baseType != null && baseType.Kind == CilTypeKind.Class)
        {
            foreach (var iface in GetImplementedInterfaces(baseType))
            {
                if (!result.Contains(iface)) result.Add(iface);
            }
        }
        return result;
    }

    private string? GetBaseTypeRawName(TypeDefinition td)
    {
        if (td.BaseType.IsNil) return null;
        return td.BaseType.Kind switch
        {
            HandleKind.TypeDefinition => GetTypeFullName((TypeDefinitionHandle)td.BaseType),
            HandleKind.TypeReference => GetTypeRefFullName((TypeReferenceHandle)td.BaseType),
            _ => null
        };
    }

    private string GetTypeRefFullName(TypeReferenceHandle trHandle)
    {
        var tr = Md.GetTypeReference(trHandle);
        string name = Md.GetString(tr.Name);
        string ns = Md.GetString(tr.Namespace);
        return string.IsNullOrEmpty(ns) ? name : $"{ns}.{name}";
    }

    public CilType ResolveEntityType(EntityHandle handle, GenericContext ctx)
    {
        switch (handle.Kind)
        {
            case HandleKind.TypeDefinition:
                return ResolveTypeDef((TypeDefinitionHandle)handle);
            case HandleKind.TypeReference:
            {
                string fullName = GetTypeRefFullName((TypeReferenceHandle)handle);
                if (_typesByName.TryGetValue(fullName, out var td))
                    return ResolveTypeDef(td);
                throw new NotSupportedException($"External TypeReference not found in AvidCoreLib: {fullName}");
            }
            case HandleKind.TypeSpecification:
            {
                var ts = Md.GetTypeSpecification((TypeSpecificationHandle)handle);
                return ts.DecodeSignature(_sigProvider, ctx);
            }
            default:
                throw new NotSupportedException($"Unsupported type entity handle kind: {handle.Kind}");
        }
    }

    public MethodSignature<CilType> DecodeMethodSignature(MethodDefinitionHandle handle, GenericContext ctx)
    {
        var md = Md.GetMethodDefinition(handle);
        return md.DecodeSignature(_sigProvider, ctx);
    }

    public CilType DecodeFieldType(FieldDefinitionHandle handle, GenericContext ctx)
    {
        var fd = Md.GetFieldDefinition(handle);
        return fd.DecodeSignature(_sigProvider, ctx);
    }

    public ImmutableArray<CilType> DecodeLocals(StandaloneSignatureHandle handle, GenericContext ctx)
    {
        if (handle.IsNil) return ImmutableArray<CilType>.Empty;
        var sig = Md.GetStandaloneSignature(handle);
        return sig.DecodeLocalSignature(_sigProvider, ctx);
    }

    public (CilType DeclaringType, FieldDefinitionHandle FieldHandle, string FieldName) ResolveField(EntityHandle token, GenericContext ctx)
    {
        if (token.Kind == HandleKind.FieldDefinition)
        {
            var fh = (FieldDefinitionHandle)token;
            var fd = Md.GetFieldDefinition(fh);
            var decl = ResolveTypeDef(fd.GetDeclaringType());
            return (decl, fh, Md.GetString(fd.Name));
        }
        if (token.Kind == HandleKind.MemberReference)
        {
            var mr = Md.GetMemberReference((MemberReferenceHandle)token);
            var decl = ResolveEntityType(mr.Parent, ctx);
            string fieldName = Md.GetString(mr.Name);
            var td = Md.GetTypeDefinition(decl.DefHandle);
            foreach (var fh in td.GetFields())
            {
                if (Md.GetString(Md.GetFieldDefinition(fh).Name) == fieldName)
                    return (decl, fh, fieldName);
            }
            throw new InvalidOperationException($"Field {fieldName} not found on {decl}");
        }
        throw new NotSupportedException($"Unsupported field token kind: {token.Kind}");
    }

    public CilMethodKey ResolveMethod(EntityHandle token, GenericContext ctx)
    {
        if (token.Kind == HandleKind.MethodDefinition)
        {
            var mh = (MethodDefinitionHandle)token;
            var mdef = Md.GetMethodDefinition(mh);
            var decl = ResolveTypeDef(mdef.GetDeclaringType());
            return new CilMethodKey(decl, mh, Md.GetString(mdef.Name), Array.Empty<CilType>());
        }
        if (token.Kind == HandleKind.MemberReference)
        {
            var mr = Md.GetMemberReference((MemberReferenceHandle)token);
            var decl = ResolveEntityType(mr.Parent, ctx);
            string name = Md.GetString(mr.Name);
            var mrSig = mr.DecodeMethodSignature(_sigProvider, new GenericContext(decl.TypeArgs, ctx.MethodArgs));
            var mh = FindMatchingMethodDef(decl, name, mrSig, Array.Empty<CilType>());
            return new CilMethodKey(decl, mh, name, Array.Empty<CilType>());
        }
        if (token.Kind == HandleKind.MethodSpecification)
        {
            var ms = Md.GetMethodSpecification((MethodSpecificationHandle)token);
            var mArgs = ms.DecodeSignature(_sigProvider, ctx).ToArray();
            if (ms.Method.Kind == HandleKind.MethodDefinition)
            {
                var mh = (MethodDefinitionHandle)ms.Method;
                var mdef = Md.GetMethodDefinition(mh);
                var decl = ResolveTypeDef(mdef.GetDeclaringType());
                return new CilMethodKey(decl, mh, Md.GetString(mdef.Name), mArgs);
            }
            if (ms.Method.Kind == HandleKind.MemberReference)
            {
                var mr = Md.GetMemberReference((MemberReferenceHandle)ms.Method);
                var decl = ResolveEntityType(mr.Parent, ctx);
                string name = Md.GetString(mr.Name);
                var mrSig = mr.DecodeMethodSignature(_sigProvider, new GenericContext(decl.TypeArgs, mArgs));
                var mh = FindMatchingMethodDef(decl, name, mrSig, mArgs);
                return new CilMethodKey(decl, mh, name, mArgs);
            }
        }
        throw new NotSupportedException($"Unsupported method token kind: {token.Kind}");
    }

    private MethodDefinitionHandle FindMatchingMethodDef(CilType decl, string name, MethodSignature<CilType> expectedSig, CilType[] methodArgs)
    {
        if (decl.DefHandle.IsNil)
        {
            if (decl.Kind == CilTypeKind.String && _typesByName.TryGetValue("System.String", out var strTd))
            {
                decl = new CilType(CilTypeKind.String, strTd, "System.String", Array.Empty<CilType>());
            }
            else if (decl.Kind == CilTypeKind.Object && _typesByName.TryGetValue("System.Object", out var objTd))
            {
                decl = new CilType(CilTypeKind.Object, objTd, "System.Object", Array.Empty<CilType>());
            }
            else if (decl.Kind == CilTypeKind.Array && _typesByName.TryGetValue("System.Array", out var arrTd))
            {
                decl = new CilType(CilTypeKind.Array, arrTd, "System.Array", Array.Empty<CilType>());
            }
        }

        var td = Md.GetTypeDefinition(decl.DefHandle);
        var mCtx = new GenericContext(decl.TypeArgs, methodArgs);
        MethodDefinitionHandle? fallback = null;
        foreach (var mh in td.GetMethods())
        {
            var mdef = Md.GetMethodDefinition(mh);
            if (Md.GetString(mdef.Name) != name) continue;
            if (mdef.GetGenericParameters().Count != methodArgs.Length) continue;
            var sig = DecodeMethodSignature(mh, mCtx);
            if (sig.ParameterTypes.Length != expectedSig.ParameterTypes.Length) continue;
            fallback ??= mh;
            bool match = true;
            for (int i = 0; i < sig.ParameterTypes.Length; i++)
            {
                if (!sig.ParameterTypes[i].Equals(expectedSig.ParameterTypes[i]))
                {
                    match = false;
                    break;
                }
            }
            if (match) return mh;
        }
        if (fallback.HasValue) return fallback.Value;
        throw new InvalidOperationException($"Method {name} not found on {decl}");
    }

    public (string? ExportName, (string Module, string Name)? ImportInfo) ReadMethodCustomAttributes(MethodDefinitionHandle mh)
    {
        string? exportName = null;
        (string Module, string Name)? importInfo = null;
        var mdef = Md.GetMethodDefinition(mh);
        foreach (var caHandle in mdef.GetCustomAttributes())
        {
            var ca = Md.GetCustomAttribute(caHandle);
            string? attrTypeName = null;
            if (ca.Constructor.Kind == HandleKind.MethodDefinition)
            {
                var ctor = Md.GetMethodDefinition((MethodDefinitionHandle)ca.Constructor);
                attrTypeName = GetTypeFullName(ctor.GetDeclaringType());
            }
            else if (ca.Constructor.Kind == HandleKind.MemberReference)
            {
                var mr = Md.GetMemberReference((MemberReferenceHandle)ca.Constructor);
                if (mr.Parent.Kind == HandleKind.TypeDefinition)
                    attrTypeName = GetTypeFullName((TypeDefinitionHandle)mr.Parent);
            }

            if (attrTypeName == "AvidScript.AvidExportAttribute")
            {
                var val = ca.DecodeValue(_sigProvider);
                if (val.FixedArguments.Length == 1 && val.FixedArguments[0].Value is string s)
                    exportName = s;
            }
            else if (attrTypeName == "AvidScript.AvidImportAttribute")
            {
                var val = ca.DecodeValue(_sigProvider);
                if (val.FixedArguments.Length == 2 && val.FixedArguments[0].Value is string mod && val.FixedArguments[1].Value is string nm)
                    importInfo = (mod, nm);
            }
        }
        return (exportName, importInfo);
    }

    private sealed class CilSignatureProvider : ISignatureTypeProvider<CilType, GenericContext>, ICustomAttributeTypeProvider<CilType>
    {
        private readonly CilAssemblyReader _owner;
        public CilSignatureProvider(CilAssemblyReader owner) => _owner = owner;

        public CilType GetPrimitiveType(PrimitiveTypeCode typeCode) => typeCode switch
        {
            PrimitiveTypeCode.Void => CilType.Void,
            PrimitiveTypeCode.Boolean => CilType.Boolean,
            PrimitiveTypeCode.SByte => CilType.SByte,
            PrimitiveTypeCode.Byte => CilType.Byte,
            PrimitiveTypeCode.Int16 => CilType.Int16,
            PrimitiveTypeCode.UInt16 => CilType.UInt16,
            PrimitiveTypeCode.Int32 => CilType.Int32,
            PrimitiveTypeCode.UInt32 => CilType.UInt32,
            PrimitiveTypeCode.Int64 => CilType.Int64,
            PrimitiveTypeCode.UInt64 => CilType.UInt64,
            PrimitiveTypeCode.Single => CilType.Single,
            PrimitiveTypeCode.Double => CilType.Double,
            PrimitiveTypeCode.Char => CilType.Char,
            PrimitiveTypeCode.IntPtr => CilType.IntPtr,
            PrimitiveTypeCode.UIntPtr => CilType.UIntPtr,
            PrimitiveTypeCode.String => CilType.String,
            PrimitiveTypeCode.Object => CilType.Object,
            _ => throw new NotSupportedException($"Unsupported primitive type: {typeCode}")
        };

        public CilType GetTypeFromDefinition(MetadataReader reader, TypeDefinitionHandle handle, byte rawTypeKind)
            => _owner.ResolveTypeDef(handle);

        public CilType GetTypeFromReference(MetadataReader reader, TypeReferenceHandle handle, byte rawTypeKind)
            => _owner.ResolveEntityType(handle, GenericContext.Empty);

        public CilType GetTypeFromSpecification(MetadataReader reader, GenericContext genericContext, TypeSpecificationHandle handle, byte rawTypeKind)
            => _owner.ResolveEntityType(handle, genericContext);

        public CilType GetSZArrayType(CilType elementType) => CilType.MakeArray(elementType);
        public CilType GetByReferenceType(CilType elementType) => CilType.MakeByRef(elementType);
        public CilType GetGenericInstantiation(CilType genericType, ImmutableArray<CilType> typeArguments)
            => new(genericType.Kind, genericType.DefHandle, genericType.FullName, typeArguments.ToArray());

        public CilType GetGenericTypeParameter(GenericContext genericContext, int index)
            => index < genericContext.TypeArgs.Length ? genericContext.TypeArgs[index] : CilType.MakeGenericTypeParam(index);

        public CilType GetGenericMethodParameter(GenericContext genericContext, int index)
            => index < genericContext.MethodArgs.Length ? genericContext.MethodArgs[index] : CilType.MakeGenericMethodParam(index);

        public CilType GetModifiedType(CilType modifier, CilType unmodifiedType, bool isRequired) => unmodifiedType;
        public CilType GetPinnedType(CilType elementType) => elementType;
        public CilType GetArrayType(CilType elementType, ArrayShape shape) => throw new NotSupportedException("Multi-dim arrays not yet supported");
        public CilType GetFunctionPointerType(MethodSignature<CilType> signature) => throw new NotSupportedException("Function pointers not supported");
        public CilType GetPointerType(CilType elementType) => throw new NotSupportedException("Unsafe pointers not supported");

        // ICustomAttributeTypeProvider
        public CilType GetSystemType() => CilType.Object;
        public CilType GetTypeFromSerializedName(string name) => CilType.Object;
        public PrimitiveTypeCode GetUnderlyingEnumType(CilType type) => PrimitiveTypeCode.Int32;
        public bool IsSystemType(CilType type) => false;
    }
}
