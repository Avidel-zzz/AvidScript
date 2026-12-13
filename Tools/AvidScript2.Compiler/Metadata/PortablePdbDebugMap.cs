using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace AvidScript2.Compiler.Metadata;

public sealed record DebugSequencePoint(int IlOffset, string File, int Line, int Column);

public sealed class DebugMethodInfo
{
    [JsonPropertyName("id")] public int Id { get; init; }
    [JsonPropertyName("name")] public string Name { get; init; } = "";
    [JsonPropertyName("file")] public string File { get; init; } = "";
    [JsonPropertyName("lines")] public List<int> Lines { get; } = new();
    [JsonIgnore] public Dictionary<int, DebugSequencePoint> OffsetToPoint { get; } = new();
}

/// <summary>
/// Reads Roslyn-emitted Portable PDB metadata in memory and produces a compact
/// `avidscript2.debug_map.v1` source map for DAP debugging & multi-frame UE call stacks.
/// </summary>
public sealed class PortablePdbDebugMap
{
    private readonly Dictionary<int, DebugMethodInfo> _byMethodRow = new();
    public List<DebugMethodInfo> Methods { get; } = new();

    public static PortablePdbDebugMap Parse(CilAssemblyReader asm, byte[] pdbBytes)
    {
        var map = new PortablePdbDebugMap();
        using var pdbStream = new MemoryStream(pdbBytes, writable: false);
        using var provider = MetadataReaderProvider.FromPortablePdbStream(pdbStream);
        var pdb = provider.GetMetadataReader();

        int nextMethodId = 1;
        foreach (var dbgHandle in pdb.MethodDebugInformation)
        {
            var dbgInfo = pdb.GetMethodDebugInformation(dbgHandle);
            if (dbgInfo.SequencePointsBlob.IsNil) continue;

            var mh = dbgHandle.ToDefinitionHandle();
            int row = MetadataTokens.GetRowNumber(mh);

            string? primaryFile = null;
            var offsetMap = new Dictionary<int, DebugSequencePoint>();
            var uniqueLines = new SortedSet<int>();

            foreach (var sp in dbgInfo.GetSequencePoints())
            {
                if (sp.IsHidden || sp.Document.IsNil) continue;
                var doc = pdb.GetDocument(sp.Document);
                string fileName = pdb.GetString(doc.Name);
                // Skip internal CoreLib & synthetic glue so users step purely in their own C# code!
                if (fileName.Equals("AvidCoreLib.cs", StringComparison.OrdinalIgnoreCase)
                    || fileName.Equals("AvidScript2.DynamicGlue.g.cs", StringComparison.OrdinalIgnoreCase))
                {
                    continue;
                }
                primaryFile ??= fileName;
                if (!offsetMap.ContainsKey(sp.Offset))
                {
                    offsetMap[sp.Offset] = new DebugSequencePoint(sp.Offset, fileName, sp.StartLine, sp.StartColumn);
                    uniqueLines.Add(sp.StartLine);
                }
            }

            if (offsetMap.Count == 0 || primaryFile == null) continue;

            var md = asm.Md.GetMethodDefinition(mh);
            var declTd = asm.Md.GetTypeDefinition(md.GetDeclaringType());
            string typeName = asm.Md.GetString(declTd.Name);
            string methodName = asm.Md.GetString(md.Name);

            var entry = new DebugMethodInfo
            {
                Id = nextMethodId++,
                Name = $"{typeName}.{methodName}",
                File = primaryFile
            };
            entry.Lines.AddRange(uniqueLines);
            foreach (var kv in offsetMap) entry.OffsetToPoint[kv.Key] = kv.Value;

            map._byMethodRow[row] = entry;
            map.Methods.Add(entry);
        }

        return map;
    }

    public bool TryGetMethod(MethodDefinitionHandle mh, out DebugMethodInfo info)
    {
        return _byMethodRow.TryGetValue(MetadataTokens.GetRowNumber(mh), out info!);
    }

    public DebugMethodInfo? FindById(int id)
    {
        int idx = id - 1;
        return idx >= 0 && idx < Methods.Count ? Methods[idx] : null;
    }

    public byte[] ToCustomSectionUtf8Json()
    {
        return JsonSerializer.SerializeToUtf8Bytes(new
        {
            schema = "avidscript2.debug_map.v1",
            methods = Methods
        });
    }
}
