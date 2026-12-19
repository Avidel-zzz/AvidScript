using System;
using System.Collections.Generic;
using System.Text;
using System.Threading.Tasks;
using AvidScript;

public abstract class AndroidCombatUnit
{
    public string Name { get; }
    public int BasePower { get; }

    protected AndroidCombatUnit(string name, int basePower)
    {
        Name = name;
        BasePower = basePower;
    }

    public abstract int ComputeRating(int multiplier);
}

public sealed class AndroidSquadUnit : AndroidCombatUnit
{
    public int Shield { get; }

    public AndroidSquadUnit(string name, int basePower, int shield)
        : base(name, basePower)
    {
        Shield = shield;
    }

    public override int ComputeRating(int multiplier) => BasePower * multiplier + Shield;
}

[UClass]
public class AAvidAndroidVerifyActor : AvidActor
{
    [UProperty]
    public int Score { get; set; }

    [UProperty]
    public float Health { get; set; }

    [UProperty]
    public string Label { get; set; }

    [AvidExport("verify_wasmgc_collections_and_strings")]
    public static int VerifyWasmGcCollectionsAndStrings(int count)
    {
        var units = new List<AndroidCombatUnit>();
        var scoreMap = new Dictionary<string, int>();

        for (int i = 1; i <= count; i++)
        {
            string key = $"Unit_{i}";
            var unit = new AndroidSquadUnit(key, i * 10, i * 3);
            units.Add(unit);
            scoreMap.Add(key, unit.ComputeRating(2));
        }

        // Update an entry and remove another to verify hash-table overwrite + tombstone paths
        if (scoreMap.ContainsKey("Unit_1"))
        {
            scoreMap["Unit_1"] = scoreMap["Unit_1"] + 50;
        }
        bool removed = scoreMap.Remove("Unit_2");

        int total = 0;
        var sb = new StringBuilder();
        for (int i = 0; i < units.Count; i++)
        {
            var u = units[i];
            if (scoreMap.TryGetValue(u.Name, out int val))
            {
                total += val;
            }
            if (i == 0)
            {
                sb.Append($"First={u.Name}:{u.ComputeRating(2)}");
            }
        }

        string summary = $"{sb.ToString()}|Count={scoreMap.Count}|Removed={(removed ? 1 : 0)}|Total={total}";
        if (!summary.StartsWith("First=Unit_1:23|") || !summary.Contains($"Total={total}"))
        {
            return -1;
        }

        int written = UeScratch.WriteStringUtf16(UeScratch.HostOffset, summary);
        UeHost.LogInfo(UeScratch.HostOffset, written);
        return total;
    }

    [AvidExport("verify_exceptions_and_finally")]
    public static int VerifyExceptionsAndFinally(int triggerThrow)
    {
        int acc = 0;

        // 1. Nested try/catch/finally with typed exception discrimination
        try
        {
            try
            {
                acc += 10;
                if (triggerThrow != 0)
                {
                    throw new InvalidOperationException("arm64_exc");
                }
                acc += 1000;
            }
            catch (ArgumentException)
            {
                // Must NOT match InvalidOperationException
                acc += 9999;
            }
            finally
            {
                acc += 100;
            }
        }
        catch (InvalidOperationException ex)
        {
            acc += 200 + ex.Message.Length;
        }
        finally
        {
            acc += 50;
        }

        // 2. Non-throwing try/finally path
        try
        {
            acc += 7;
        }
        finally
        {
            acc += 3;
        }

        return acc;
    }

    private static async Task<int> ComputeAsyncBonus(int n)
    {
        var items = new List<int>();
        for (int i = 1; i <= n; i++)
        {
            items.Add(i * 10);
        }

        int sum = 0;
        try
        {
            await Task.DelayTicks(2);
            for (int i = 0; i < items.Count; i++)
            {
                sum += items[i];
            }
            if (n > 0)
            {
                throw new InvalidOperationException("async_bonus");
            }
        }
        catch (InvalidOperationException ex)
        {
            sum += 6 + ex.Message.Length; // 6 + 11 = 17
        }
        finally
        {
            sum += 13;
        }
        return sum;
    }

    [AvidExport("verify_async_task")]
    public static int VerifyAsyncTask(int n)
    {
        int captured = -1;
        var task = ComputeAsyncBonus(n);
        task.GetAwaiter().OnCompleted(() => { captured = task.Result; });

        int ticks = 0;
        while (!task.IsCompleted && ticks < 32)
        {
            AvidScheduler.PumpTick();
            ticks++;
        }

        if (!task.IsCompleted || ticks != 2)
        {
            return -100 - ticks;
        }
        return captured;
    }

    [AvidExport("verify_host_ffi_and_lwc")]
    public static int VerifyHostFfiAndLwc(long actorHandle, int deltaScore)
    {
        int curScore = UeHost.PropGetI32(actorHandle, 0);
        int nextScore = curScore + deltaScore;
        UeHost.PropSetI32(actorHandle, 0, nextScore);

        float curHealth = UeHost.PropGetF32(actorHandle, 1);
        UeHost.PropSetF32(actorHandle, 1, curHealth + 25.5f);

        string oldLabel = UeHost.ReadPropString(actorHandle, 2);
        string newLabel = $"ARM64_{oldLabel}_{nextScore}";
        UeHost.WritePropString(actorHandle, 2, newLabel);

        UeHost.ActorGetLocation(actorHandle, UeScratch.HostOffset);
        FVector loc = UeScratch.ReadVector(UeScratch.HostOffset);
        FVector moved = new FVector(loc.X + 1000000.25, loc.Y - 500000.5, loc.Z + 12.75);
        UeScratch.WriteVector(UeScratch.HostOffset, moved);
        UeHost.ActorSetLocation(actorHandle, UeScratch.HostOffset);
        UeHost.ActorAddOffsetXYZ(actorHandle, 250.5, 125.25, 0.125);

        int auth = UeHost.ActorHasAuthority(actorHandle);
        double finalX = UeHost.ActorGetLocX(actorHandle);
        string logMsg = $"FFI_OK:{newLabel}:Auth={auth}:X={(int)finalX}";
        int logLen = UeScratch.WriteStringUtf16(UeScratch.HostOffset, logMsg);
        UeHost.LogInfo(UeScratch.HostOffset, logLen);

        return nextScore + auth;
    }

    [AvidExport("verify_lcg_compute")]
    public static int VerifyLcgCompute(int iterations, int seed)
    {
        uint acc = (uint)seed;
        for (int i = 0; i < iterations; i++)
        {
            acc = (acc * 1664525u + 1013904223u) ^ (uint)i;
        }
        return (int)acc;
    }

    [AvidExport("verify_wasmgc_stress")]
    public static int VerifyWasmGcStress(int count)
    {
        int checksum = 0;
        for (int i = 0; i < count; i++)
        {
            var u = new AndroidSquadUnit($"Tmp_{i}", i & 255, (i * 3) & 63);
            checksum = (checksum * 31) ^ u.ComputeRating(2);
        }
        return checksum;
    }
}
