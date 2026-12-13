using System.Buffers.Binary;
using System.Reflection.Metadata;
using System.Reflection.Metadata.Ecma335;

namespace AvidScript2.Compiler.Metadata;

public sealed record CilInstruction(
    int Offset,
    int NextOffset,
    ILOpCode OpCode,
    int IntArg = 0,
    long LongArg = 0,
    float FloatArg = 0,
    double DoubleArg = 0,
    int[]? SwitchTargets = null,
    EntityHandle Token = default,
    UserStringHandle UserString = default);

public sealed record CilExceptionRegion(
    ExceptionRegionKind Kind,
    int TryStart,
    int TryEnd,
    int HandlerStart,
    int HandlerEnd,
    EntityHandle CatchType);

public sealed record DecodedCilBody(
    List<CilInstruction> Instructions,
    List<CilExceptionRegion> ExceptionRegions,
    StandaloneSignatureHandle LocalSignature);

/// <summary>
/// Full ECMA-335 CIL bytecode decoder handling standard 1-byte and 0xFE 2-byte opcodes,
/// branches, switches, tokens, user strings, and exception handling clauses.
/// </summary>
public static class CilBodyDecoder
{
    public static DecodedCilBody Decode(MethodBodyBlock body)
    {
        var il = body.GetILBytes() ?? Array.Empty<byte>();
        var list = new List<CilInstruction>(il.Length / 2 + 4);
        int pos = 0;

        while (pos < il.Length)
        {
            int start = pos;
            byte b0 = il[pos++];
            ILOpCode op;
            if (b0 == 0xFE)
            {
                byte b1 = il[pos++];
                op = (ILOpCode)(0xFE00 | b1);
            }
            else
            {
                op = (ILOpCode)b0;
            }

            switch (op)
            {
                // No operand
                case ILOpCode.Nop:
                case ILOpCode.Break:
                case ILOpCode.Ldarg_0: case ILOpCode.Ldarg_1: case ILOpCode.Ldarg_2: case ILOpCode.Ldarg_3:
                case ILOpCode.Ldloc_0: case ILOpCode.Ldloc_1: case ILOpCode.Ldloc_2: case ILOpCode.Ldloc_3:
                case ILOpCode.Stloc_0: case ILOpCode.Stloc_1: case ILOpCode.Stloc_2: case ILOpCode.Stloc_3:
                case ILOpCode.Ldnull:
                case ILOpCode.Ldc_i4_m1: case ILOpCode.Ldc_i4_0: case ILOpCode.Ldc_i4_1: case ILOpCode.Ldc_i4_2:
                case ILOpCode.Ldc_i4_3: case ILOpCode.Ldc_i4_4: case ILOpCode.Ldc_i4_5: case ILOpCode.Ldc_i4_6:
                case ILOpCode.Ldc_i4_7: case ILOpCode.Ldc_i4_8:
                case ILOpCode.Dup: case ILOpCode.Pop:
                case ILOpCode.Ret:
                case ILOpCode.Ldind_i1: case ILOpCode.Ldind_u1: case ILOpCode.Ldind_i2: case ILOpCode.Ldind_u2:
                case ILOpCode.Ldind_i4: case ILOpCode.Ldind_u4: case ILOpCode.Ldind_i8: case ILOpCode.Ldind_i:
                case ILOpCode.Ldind_r4: case ILOpCode.Ldind_r8: case ILOpCode.Ldind_ref:
                case ILOpCode.Stind_ref: case ILOpCode.Stind_i1: case ILOpCode.Stind_i2: case ILOpCode.Stind_i4:
                case ILOpCode.Stind_i8: case ILOpCode.Stind_r4: case ILOpCode.Stind_r8: case ILOpCode.Stind_i:
                case ILOpCode.Add: case ILOpCode.Sub: case ILOpCode.Mul: case ILOpCode.Div: case ILOpCode.Div_un:
                case ILOpCode.Rem: case ILOpCode.Rem_un:
                case ILOpCode.And: case ILOpCode.Or: case ILOpCode.Xor:
                case ILOpCode.Shl: case ILOpCode.Shr: case ILOpCode.Shr_un:
                case ILOpCode.Neg: case ILOpCode.Not:
                case ILOpCode.Conv_i1: case ILOpCode.Conv_i2: case ILOpCode.Conv_i4: case ILOpCode.Conv_i8:
                case ILOpCode.Conv_r4: case ILOpCode.Conv_r8: case ILOpCode.Conv_u4: case ILOpCode.Conv_u8:
                case ILOpCode.Conv_r_un: case ILOpCode.Conv_u2: case ILOpCode.Conv_u1: case ILOpCode.Conv_i: case ILOpCode.Conv_u:
                case ILOpCode.Conv_ovf_i1: case ILOpCode.Conv_ovf_u1: case ILOpCode.Conv_ovf_i2: case ILOpCode.Conv_ovf_u2:
                case ILOpCode.Conv_ovf_i4: case ILOpCode.Conv_ovf_u4: case ILOpCode.Conv_ovf_i8: case ILOpCode.Conv_ovf_u8:
                case ILOpCode.Conv_ovf_i: case ILOpCode.Conv_ovf_u:
                case ILOpCode.Throw:
                case ILOpCode.Ldlen:
                case ILOpCode.Ldelem_i1: case ILOpCode.Ldelem_u1: case ILOpCode.Ldelem_i2: case ILOpCode.Ldelem_u2:
                case ILOpCode.Ldelem_i4: case ILOpCode.Ldelem_u4: case ILOpCode.Ldelem_i8: case ILOpCode.Ldelem_i:
                case ILOpCode.Ldelem_r4: case ILOpCode.Ldelem_r8: case ILOpCode.Ldelem_ref:
                case ILOpCode.Stelem_i: case ILOpCode.Stelem_i1: case ILOpCode.Stelem_i2: case ILOpCode.Stelem_i4:
                case ILOpCode.Stelem_i8: case ILOpCode.Stelem_r4: case ILOpCode.Stelem_r8: case ILOpCode.Stelem_ref:
                case ILOpCode.Add_ovf: case ILOpCode.Add_ovf_un: case ILOpCode.Mul_ovf: case ILOpCode.Mul_ovf_un:
                case ILOpCode.Sub_ovf: case ILOpCode.Sub_ovf_un:
                case ILOpCode.Endfinally:
                case ILOpCode.Ceq: case ILOpCode.Cgt: case ILOpCode.Cgt_un: case ILOpCode.Clt: case ILOpCode.Clt_un:
                case ILOpCode.Rethrow:
                case ILOpCode.Volatile: case ILOpCode.Tail: case ILOpCode.Readonly:
                    list.Add(new CilInstruction(start, pos, op));
                    break;

                // 1-byte unsigned index (var/arg)
                case ILOpCode.Ldarg_s: case ILOpCode.Ldarga_s: case ILOpCode.Starg_s:
                case ILOpCode.Ldloc_s: case ILOpCode.Ldloca_s: case ILOpCode.Stloc_s:
                {
                    int idx = il[pos++];
                    list.Add(new CilInstruction(start, pos, op, IntArg: idx));
                    break;
                }

                // 1-byte signed int constant
                case ILOpCode.Ldc_i4_s:
                {
                    int v = (sbyte)il[pos++];
                    list.Add(new CilInstruction(start, pos, op, IntArg: v));
                    break;
                }

                // 2-byte unsigned index
                case ILOpCode.Ldarg: case ILOpCode.Ldarga: case ILOpCode.Starg:
                case ILOpCode.Ldloc: case ILOpCode.Ldloca: case ILOpCode.Stloc:
                {
                    int idx = BinaryPrimitives.ReadUInt16LittleEndian(il.AsSpan(pos, 2));
                    pos += 2;
                    list.Add(new CilInstruction(start, pos, op, IntArg: idx));
                    break;
                }

                // 4-byte int constant
                case ILOpCode.Ldc_i4:
                {
                    int v = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(pos, 4));
                    pos += 4;
                    list.Add(new CilInstruction(start, pos, op, IntArg: v));
                    break;
                }

                // 8-byte int constant
                case ILOpCode.Ldc_i8:
                {
                    long v = BinaryPrimitives.ReadInt64LittleEndian(il.AsSpan(pos, 8));
                    pos += 8;
                    list.Add(new CilInstruction(start, pos, op, LongArg: v));
                    break;
                }

                // 4-byte float constant
                case ILOpCode.Ldc_r4:
                {
                    float v = BinaryPrimitives.ReadSingleLittleEndian(il.AsSpan(pos, 4));
                    pos += 4;
                    list.Add(new CilInstruction(start, pos, op, FloatArg: v));
                    break;
                }

                // 8-byte double constant
                case ILOpCode.Ldc_r8:
                {
                    double v = BinaryPrimitives.ReadDoubleLittleEndian(il.AsSpan(pos, 8));
                    pos += 8;
                    list.Add(new CilInstruction(start, pos, op, DoubleArg: v));
                    break;
                }

                // 1-byte relative branch target
                case ILOpCode.Br_s: case ILOpCode.Brfalse_s: case ILOpCode.Brtrue_s:
                case ILOpCode.Beq_s: case ILOpCode.Bge_s: case ILOpCode.Bgt_s: case ILOpCode.Ble_s: case ILOpCode.Blt_s:
                case ILOpCode.Bne_un_s: case ILOpCode.Bge_un_s: case ILOpCode.Bgt_un_s: case ILOpCode.Ble_un_s: case ILOpCode.Blt_un_s:
                case ILOpCode.Leave_s:
                {
                    sbyte delta = (sbyte)il[pos++];
                    int target = pos + delta;
                    list.Add(new CilInstruction(start, pos, op, IntArg: target));
                    break;
                }

                // 4-byte relative branch target
                case ILOpCode.Br: case ILOpCode.Brfalse: case ILOpCode.Brtrue:
                case ILOpCode.Beq: case ILOpCode.Bge: case ILOpCode.Bgt: case ILOpCode.Ble: case ILOpCode.Blt:
                case ILOpCode.Bne_un: case ILOpCode.Bge_un: case ILOpCode.Bgt_un: case ILOpCode.Ble_un: case ILOpCode.Blt_un:
                case ILOpCode.Leave:
                {
                    int delta = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(pos, 4));
                    pos += 4;
                    int target = pos + delta;
                    list.Add(new CilInstruction(start, pos, op, IntArg: target));
                    break;
                }

                // Switch
                case ILOpCode.Switch:
                {
                    int count = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(pos, 4));
                    pos += 4;
                    int baseOffset = pos + count * 4;
                    var targets = new int[count];
                    for (int i = 0; i < count; i++)
                    {
                        int delta = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(pos, 4));
                        pos += 4;
                        targets[i] = baseOffset + delta;
                    }
                    list.Add(new CilInstruction(start, pos, op, SwitchTargets: targets));
                    break;
                }

                // User string token
                case ILOpCode.Ldstr:
                {
                    int tok = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(pos, 4));
                    pos += 4;
                    list.Add(new CilInstruction(start, pos, op, UserString: MetadataTokens.UserStringHandle(tok & 0x00FFFFFF)));
                    break;
                }

                // Metadata token (type/method/field/sig)
                case ILOpCode.Call: case ILOpCode.Callvirt: case ILOpCode.Newobj:
                case ILOpCode.Castclass: case ILOpCode.Isinst: case ILOpCode.Unbox: case ILOpCode.Unbox_any: case ILOpCode.Box:
                case ILOpCode.Newarr: case ILOpCode.Ldelema: case ILOpCode.Ldelem: case ILOpCode.Stelem:
                case ILOpCode.Ldfld: case ILOpCode.Ldflda: case ILOpCode.Stfld:
                case ILOpCode.Ldsfld: case ILOpCode.Ldsflda: case ILOpCode.Stsfld:
                case ILOpCode.Ldobj: case ILOpCode.Stobj: case ILOpCode.Initobj:
                case ILOpCode.Ldtoken: case ILOpCode.Ldftn: case ILOpCode.Ldvirtftn:
                case ILOpCode.Constrained: case ILOpCode.Sizeof:
                {
                    int tok = BinaryPrimitives.ReadInt32LittleEndian(il.AsSpan(pos, 4));
                    pos += 4;
                    list.Add(new CilInstruction(start, pos, op, Token: MetadataTokens.EntityHandle(tok)));
                    break;
                }

                default:
                    throw new NotSupportedException($"Unsupported CIL opcode 0x{(int)op:X} at offset {start}");
            }
        }

        var regions = new List<CilExceptionRegion>(body.ExceptionRegions.Length);
        foreach (var er in body.ExceptionRegions)
        {
            regions.Add(new CilExceptionRegion(
                er.Kind,
                er.TryOffset,
                er.TryOffset + er.TryLength,
                er.HandlerOffset,
                er.HandlerOffset + er.HandlerLength,
                er.CatchType));
        }

        return new DecodedCilBody(list, regions, body.LocalSignature);
    }
}
