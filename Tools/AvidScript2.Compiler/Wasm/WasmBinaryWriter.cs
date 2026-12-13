using System.Buffers.Binary;
using System.Text;

namespace AvidScript2.Compiler.Wasm;

public enum WasmKind : byte
{
    Void = 0x40,
    I32 = 0x7F,
    I64 = 0x7E,
    F32 = 0x7D,
    F64 = 0x7C,
    FuncRef = 0x70,
    AnyRef = 0x6E,
    EqRef = 0x6D,
    ExnRef = 0x69,
    RefNull = 0x63,
    Ref = 0x64,
    // Packed storage types for GC structs/arrays
    I8 = 0x78,
    I16 = 0x77
}

public readonly record struct WasmValType(WasmKind Kind, int TypeIdx = -1)
{
    public static readonly WasmValType I32 = new(WasmKind.I32);
    public static readonly WasmValType I64 = new(WasmKind.I64);
    public static readonly WasmValType F32 = new(WasmKind.F32);
    public static readonly WasmValType F64 = new(WasmKind.F64);
    public static readonly WasmValType I8 = new(WasmKind.I8);
    public static readonly WasmValType I16 = new(WasmKind.I16);
    public static readonly WasmValType FuncRef = new(WasmKind.FuncRef);
    public static WasmValType RefNull(int typeIdx) => new(WasmKind.RefNull, typeIdx);
    public static WasmValType Ref(int typeIdx) => new(WasmKind.Ref, typeIdx);

    public bool IsRef => Kind is WasmKind.RefNull or WasmKind.Ref or WasmKind.FuncRef or WasmKind.AnyRef or WasmKind.EqRef or WasmKind.ExnRef;

    public void WriteTo(WasmByteBuffer buf)
    {
        buf.WriteByte((byte)Kind);
        if (Kind is WasmKind.RefNull or WasmKind.Ref)
        {
            buf.WriteSleb32(TypeIdx);
        }
    }
}

/// <summary>
/// Compact, zero-overhead WebAssembly 3.0 + WasmGC + Wasm Exceptions binary buffer writer.
/// </summary>
public sealed class WasmByteBuffer
{
    private byte[] _data;
    private int _len;

    public WasmByteBuffer(int initialCapacity = 256)
    {
        _data = new byte[initialCapacity];
    }

    public int Length => _len;

    private void Ensure(int extra)
    {
        if (_len + extra <= _data.Length) return;
        int next = Math.Max(_data.Length * 2, _len + extra);
        Array.Resize(ref _data, next);
    }

    public void WriteByte(byte b)
    {
        Ensure(1);
        _data[_len++] = b;
    }

    public void WriteBytes(ReadOnlySpan<byte> bytes)
    {
        Ensure(bytes.Length);
        bytes.CopyTo(_data.AsSpan(_len));
        _len += bytes.Length;
    }

    public void WriteBuffer(WasmByteBuffer other) => WriteBytes(other.AsSpan());

    public void WriteUleb32(uint value)
    {
        Ensure(5);
        do
        {
            byte b = (byte)(value & 0x7Fu);
            value >>= 7;
            if (value != 0) b |= 0x80;
            _data[_len++] = b;
        } while (value != 0);
    }

    public void WriteUleb32(int value) => WriteUleb32((uint)value);

    public void WriteSleb32(int value)
    {
        Ensure(5);
        bool more = true;
        while (more)
        {
            byte b = (byte)(value & 0x7F);
            value >>= 7;
            if ((value == 0 && (b & 0x40) == 0) || (value == -1 && (b & 0x40) != 0))
            {
                more = false;
            }
            else
            {
                b |= 0x80;
            }
            _data[_len++] = b;
        }
    }

    public void WriteSleb64(long value)
    {
        Ensure(10);
        bool more = true;
        while (more)
        {
            byte b = (byte)(value & 0x7F);
            value >>= 7;
            if ((value == 0 && (b & 0x40) == 0) || (value == -1 && (b & 0x40) != 0))
            {
                more = false;
            }
            else
            {
                b |= 0x80;
            }
            _data[_len++] = b;
        }
    }

    public void WriteF32(float value)
    {
        Ensure(4);
        BinaryPrimitives.WriteSingleLittleEndian(_data.AsSpan(_len, 4), value);
        _len += 4;
    }

    public void WriteF64(double value)
    {
        Ensure(8);
        BinaryPrimitives.WriteDoubleLittleEndian(_data.AsSpan(_len, 8), value);
        _len += 8;
    }

    public void WriteUtf8String(string s)
    {
        int byteCount = Encoding.UTF8.GetByteCount(s);
        WriteUleb32(byteCount);
        Ensure(byteCount);
        Encoding.UTF8.GetBytes(s, _data.AsSpan(_len, byteCount));
        _len += byteCount;
    }

    public void WriteSection(byte sectionId, WasmByteBuffer payload)
    {
        WriteByte(sectionId);
        WriteUleb32(payload.Length);
        WriteBuffer(payload);
    }

    public void WriteCustomSection(string name, ReadOnlySpan<byte> payload)
    {
        var sec = new WasmByteBuffer(name.Length + payload.Length + 16);
        sec.WriteUtf8String(name);
        sec.WriteBytes(payload);
        WriteSection(0x00, sec);
    }

    // --- Structured Control Flow & Exception Handling ---
    public void EmitUnreachable() => WriteByte(0x00);
    public void EmitNop() => WriteByte(0x01);
    public void EmitBlockVoid() { WriteByte(0x02); WriteByte(0x40); }
    public void EmitBlockType(int typeIdx) { WriteByte(0x02); WriteSleb32(typeIdx); }
    public void EmitBlockVal(WasmValType vt)
    {
        WriteByte(0x02);
        vt.WriteTo(this);
    }
    public void EmitLoopVoid() { WriteByte(0x03); WriteByte(0x40); }
    public void EmitIfVoid() { WriteByte(0x04); WriteByte(0x40); }
    public void EmitElse() => WriteByte(0x05);
    public void EmitEnd() => WriteByte(0x0B);
    public void EmitBr(int labelIdx) { WriteByte(0x0C); WriteUleb32(labelIdx); }
    public void EmitBrIf(int labelIdx) { WriteByte(0x0D); WriteUleb32(labelIdx); }
    public void EmitBrTable(ReadOnlySpan<int> labels, int defaultLabel)
    {
        WriteByte(0x0E);
        WriteUleb32(labels.Length);
        for (int i = 0; i < labels.Length; i++) WriteUleb32(labels[i]);
        WriteUleb32(defaultLabel);
    }
    public void EmitReturn() => WriteByte(0x0F);
    public void EmitCall(int funcIdx)
    {
        if (funcIdx < 0) throw new InvalidOperationException($"Invalid negative Wasm function index {funcIdx}");
        WriteByte(0x10);
        WriteUleb32(funcIdx);
    }
    public void EmitCallIndirect(int typeIdx, int tableIdx = 0)
    {
        WriteByte(0x11);
        WriteUleb32(typeIdx);
        WriteUleb32(tableIdx);
    }
    public void EmitDrop() => WriteByte(0x1A);
    public void EmitThrow(int tagIdx) { WriteByte(0x08); WriteUleb32(tagIdx); }

    /// <summary>
    /// Standard WebAssembly 3.0 try_table catching a single tag into catchLabelIdx.
    /// </summary>
    public void EmitTryTableCatch(int tagIdx, int catchLabelIdx)
    {
        WriteByte(0x1F);      // try_table
        WriteByte(0x40);      // void blocktype
        WriteUleb32(1);       // 1 catch clause
        WriteByte(0x00);      // catch (tag -> label)
        WriteUleb32(tagIdx);
        WriteUleb32(catchLabelIdx);
    }

    // --- Locals & Globals ---
    public void EmitLocalGet(int idx) { WriteByte(0x20); WriteUleb32(idx); }
    public void EmitLocalSet(int idx) { WriteByte(0x21); WriteUleb32(idx); }
    public void EmitLocalTee(int idx) { WriteByte(0x22); WriteUleb32(idx); }
    public void EmitGlobalGet(int idx) { WriteByte(0x23); WriteUleb32(idx); }
    public void EmitGlobalSet(int idx) { WriteByte(0x24); WriteUleb32(idx); }

    // --- Constants ---
    public void EmitI32Const(int v) { WriteByte(0x41); WriteSleb32(v); }
    public void EmitI64Const(long v) { WriteByte(0x42); WriteSleb64(v); }
    public void EmitF32Const(float v) { WriteByte(0x43); WriteF32(v); }
    public void EmitF64Const(double v) { WriteByte(0x44); WriteF64(v); }

    // --- Reference & WasmGC Opcodes (0xD0..0xD4, 0xFB) ---
    public void EmitRefNull(int typeIdx) { WriteByte(0xD0); WriteSleb32(typeIdx); }
    public void EmitRefIsNull() => WriteByte(0xD1);
    public void EmitRefEq() => WriteByte(0xD3);
    public void EmitRefAsNonNull() => WriteByte(0xD4);

    public void EmitStructNew(int typeIdx) { WriteByte(0xFB); WriteUleb32(0); WriteUleb32(typeIdx); }
    public void EmitStructNewDefault(int typeIdx) { WriteByte(0xFB); WriteUleb32(1); WriteUleb32(typeIdx); }
    public void EmitStructGet(int typeIdx, int fieldIdx) { WriteByte(0xFB); WriteUleb32(2); WriteUleb32(typeIdx); WriteUleb32(fieldIdx); }
    public void EmitStructGetS(int typeIdx, int fieldIdx) { WriteByte(0xFB); WriteUleb32(3); WriteUleb32(typeIdx); WriteUleb32(fieldIdx); }
    public void EmitStructGetU(int typeIdx, int fieldIdx) { WriteByte(0xFB); WriteUleb32(4); WriteUleb32(typeIdx); WriteUleb32(fieldIdx); }
    public void EmitStructSet(int typeIdx, int fieldIdx) { WriteByte(0xFB); WriteUleb32(5); WriteUleb32(typeIdx); WriteUleb32(fieldIdx); }

    public void EmitArrayNew(int typeIdx) { WriteByte(0xFB); WriteUleb32(6); WriteUleb32(typeIdx); }
    public void EmitArrayNewDefault(int typeIdx) { WriteByte(0xFB); WriteUleb32(7); WriteUleb32(typeIdx); }
    public void EmitArrayNewFixed(int typeIdx, int count) { WriteByte(0xFB); WriteUleb32(8); WriteUleb32(typeIdx); WriteUleb32(count); }
    public void EmitArrayNewData(int typeIdx, int dataIdx) { WriteByte(0xFB); WriteUleb32(9); WriteUleb32(typeIdx); WriteUleb32(dataIdx); }
    public void EmitArrayGet(int typeIdx) { WriteByte(0xFB); WriteUleb32(11); WriteUleb32(typeIdx); }
    public void EmitArrayGetS(int typeIdx) { WriteByte(0xFB); WriteUleb32(12); WriteUleb32(typeIdx); }
    public void EmitArrayGetU(int typeIdx) { WriteByte(0xFB); WriteUleb32(13); WriteUleb32(typeIdx); }
    public void EmitArraySet(int typeIdx) { WriteByte(0xFB); WriteUleb32(14); WriteUleb32(typeIdx); }
    public void EmitArrayLen() { WriteByte(0xFB); WriteUleb32(15); }

    public void EmitRefTest(int typeIdx) { WriteByte(0xFB); WriteUleb32(20); WriteSleb32(typeIdx); }
    public void EmitRefTestNull(int typeIdx) { WriteByte(0xFB); WriteUleb32(21); WriteSleb32(typeIdx); }
    public void EmitRefCast(int typeIdx) { WriteByte(0xFB); WriteUleb32(22); WriteSleb32(typeIdx); }
    public void EmitRefCastNull(int typeIdx) { WriteByte(0xFB); WriteUleb32(23); WriteSleb32(typeIdx); }

    public ReadOnlySpan<byte> AsSpan() => _data.AsSpan(0, _len);
    public byte[] ToArray() => _data.AsSpan(0, _len).ToArray();
}
