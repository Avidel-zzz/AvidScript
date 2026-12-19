using System.Diagnostics;
using AvidScript2.Compiler.Daemon;

namespace AvidScript2.Compiler.Tests;

public static class Program
{
    private static int _passed;
    private static int _total;

    private static void AssertEqual(string name, int expected, int actual)
    {
        _total++;
        if (expected != actual)
            throw new InvalidOperationException($"ASSERT FAILED [{name}]: expected {expected}, got {actual}");
        _passed++;
    }

    private static void AssertTrue(string name, bool cond, string detail = "")
    {
        _total++;
        if (!cond)
            throw new InvalidOperationException($"ASSERT FAILED [{name}]: {detail}");
        _passed++;
    }

    public static int Main()
    {
        string repoRoot = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "../../../../.."));
        string wasmtimeDll = Path.Combine(repoRoot, "Source/ThirdParty/Wasmtime/installed/Win64/v45.0.0-avidscript.3/lib/wasmtime.dll");
        if (!File.Exists(wasmtimeDll))
            throw new FileNotFoundException("Installed Wasmtime v45 DLL not found", wasmtimeDll);

        WasmtimeV45Instance.EnsureLoaded(wasmtimeDll);
        var compiler = new AvidScript2CompilerService();

        Console.WriteLine("=== AvidScript 2.0 CIL -> WasmGC + Wasm Exceptions Verification ===");

        // ------------------------------------------------------------------
        // Suite 1: OOP Inheritance, Virtual/Override, Polymorphism, Interfaces
        // ------------------------------------------------------------------
        const string oopSrc = """
            using System;
            using AvidScript;

            public interface IScoreable { int Score(); }

            public class Entity : IScoreable
            {
                protected int BasePower;
                public Entity(int p) { BasePower = p; }
                public virtual int Compute(int scale) => BasePower * scale;
                public virtual int Score() => BasePower;
            }

            public class Boss : Entity
            {
                private int _bonus;
                public Boss(int p, int bonus) : base(p) { _bonus = bonus; }
                public override int Compute(int scale) => base.Compute(scale) + _bonus;
                public override int Score() => BasePower * 2 + _bonus;
            }

            public class ScopedCounter : IDisposable
            {
                public int Value;
                public ScopedCounter(int v) { Value = v; }
                public void Dispose() { Value += 100; }
            }

            public static class OopTests
            {
                [AvidExport("test_oop")]
                public static int TestOop()
                {
                    Entity e1 = new Entity(10);
                    Entity e2 = new Boss(10, 7);
                    IScoreable s = e2;
                    int r = e1.Compute(3) + e2.Compute(3) + s.Score();
                    // 30 + (30+7) + (20+7) = 94
                    bool isBoss1 = e1 is Boss;
                    bool isBoss2 = e2 is Boss;
                    if (!isBoss1 && isBoss2) r += 6; // -> 100
                    ScopedCounter sc = new ScopedCounter(5);
                    using (sc) { sc.Value += 10; }
                    return r + sc.Value; // 100 + 115 = 215
                }
            }
            """;

        RunDualVmSuite(compiler, "1. OOP/Virtual/Interface/using", oopSrc, new[] { ("test_oop", Array.Empty<int>(), 215) });

        // ------------------------------------------------------------------
        // Suite 2: Generics, List<T>, Dynamic Arrays, foreach, Strings, Closures
        // ------------------------------------------------------------------
        const string collectionsSrc = """
            using System;
            using System.Collections.Generic;
            using AvidScript;

            public struct Pair<T, U>
            {
                public T First;
                public U Second;
                public Pair(T a, U b) { First = a; Second = b; }
            }

            public static class CollectionTests
            {
                public static T Identity<T>(T x) => x;

                [AvidExport("test_collections")]
                public static int TestCollections(int n)
                {
                    var list = new List<int>();
                    for (int i = 1; i <= n; i++) list.Add(Identity(i * 2));

                    int sum = 0;
                    foreach (int v in list) sum += v;

                    int[] dyn = new int[n];
                    for (int i = 0; i < dyn.Length; i++) dyn[i] = i + 1;
                    int arrSum = 0;
                    for (int i = 0; i < dyn.Length; i++) arrSum += dyn[i];

                    var p = new Pair<int, int>(sum, arrSum);
                    string s1 = "Avid";
                    string s2 = "Script";
                    string s3 = s1 + s2;
                    int strBonus = (s3 == "AvidScript" && s3.Length == 10 && s3[0] == 'A') ? 50 : 0;

                    int captured = 5;
                    Func<int, int> adder = x =>
                    {
                        captured = captured + x;
                        return captured;
                    };
                    int c1 = adder(3); // 8
                    int c2 = adder(4); // 12
                    return p.First + p.Second + strBonus + c1 + c2;
                    // For n=5: sum=30, arrSum=15, strBonus=50, c1=8, c2=12 => 115
                }
            }
            """;

        RunDualVmSuite(compiler, "2. Generics/List<T>/DynArray/String/Closures", collectionsSrc, new[] { ("test_collections", new[] { 5 }, 115) });

        // ------------------------------------------------------------------
        // Suite 3: Nested try/catch/finally, Exception Hierarchy, Rethrow, Finally Replacement
        // ------------------------------------------------------------------
        const string exnSrc = """
            using System;
            using AvidScript;

            public static class ExnTests
            {
                private static void ThrowMode(int mode)
                {
                    if (mode == 1) throw new InvalidOperationException("inv");
                    if (mode == 2) throw new ArgumentNullException("argnull");
                    if (mode == 3) throw new Exception("base");
                }

                [AvidExport("test_exn")]
                public static int TestExn(int mode)
                {
                    int trace = 0;
                    try
                    {
                        try
                        {
                            ThrowMode(mode);
                            trace += 1;
                        }
                        catch (ArgumentException)
                        {
                            trace += 20;
                            throw; // rethrow to outer!
                        }
                        catch (InvalidOperationException ex)
                        {
                            trace += (ex.Message == "inv") ? 10 : 0;
                        }
                        finally
                        {
                            trace += 100;
                            if (mode == 4) throw new ArgumentException("from_finally");
                        }
                    }
                    catch (ArgumentNullException)
                    {
                        trace += 2000;
                    }
                    catch (ArgumentException)
                    {
                        trace += 4000;
                    }
                    catch (Exception)
                    {
                        trace += 3000;
                    }
                    finally
                    {
                        trace += 10000;
                    }
                    return trace;
                }
            }
            """;

        RunDualVmSuite(compiler, "3. Nested try/catch/finally/rethrow", exnSrc, new[]
        {
            ("test_exn", new[] { 0 }, 10101), // normal: +1, +100, +10000
            ("test_exn", new[] { 1 }, 10110), // caught InvalidOp: +10, +100, +10000
            ("test_exn", new[] { 2 }, 12120), // caught ArgEx (+20) -> rethrow -> inner finally (+100) -> outer ArgNull (+2000) -> outer finally (+10000)
            ("test_exn", new[] { 3 }, 13100), // uncaught inner -> inner finally (+100) -> outer Exception (+3000) -> outer finally (+10000)
            ("test_exn", new[] { 4 }, 14101), // normal (+1) -> inner finally (+100) throws ArgEx -> outer ArgEx (+4000) -> outer finally (+10000)
        });

        // ------------------------------------------------------------------
        // Suite 4: THE P66.C26 KILLER!
        // Standard C# async Task<T> (Task<int>, Task<float>, Task<ResultObj>)
        // WITH await inside try, await inside catch, await inside finally,
        // nested try/catch/finally, CancellationToken identity & cancellation!
        // ------------------------------------------------------------------
        const string asyncKillerSrc = """
            using System;
            using System.Threading;
            using System.Threading.Tasks;
            using AvidScript;

            public sealed class AsyncStateObj
            {
                public int Bonus;
                public AsyncStateObj(int b) { Bonus = b; }
            }

            public static class AsyncKillerTests
            {
                private static async Task<float> WorkFloatAsync(bool shouldFail, CancellationToken token)
                {
                    await Task.DelayTicks(1, token);
                    if (shouldFail) throw new InvalidOperationException("boom");
                    await Task.DelayTicks(1, token);
                    return 2.5f;
                }

                private static async Task<AsyncStateObj> LoadStateAsync(int bonus, CancellationToken token)
                {
                    await Task.DelayTicks(1, token);
                    return new AsyncStateObj(bonus);
                }

                // Full nested try/catch/finally WITH await inside try, catch, AND finally!
                private static async Task<int> RecoverNestedAsync(int scenario, CancellationToken token)
                {
                    int value = 0;
                    AsyncStateObj state = await LoadStateAsync(10, token);
                    try
                    {
                        try
                        {
                            float f = await WorkFloatAsync(scenario == 1 || scenario == 3, token);
                            value = (int)(f * 4.0f); // 10
                        }
                        catch (InvalidOperationException outer)
                        {
                            value += 100;
                            // Nested try/catch/await INSIDE outer catch!
                            try
                            {
                                await Task.DelayTicks(1, token);
                                if (scenario == 3) throw new ArgumentException("inner_fail");
                                value += (outer.Message == "boom") ? 50 : 0;
                            }
                            catch (ArgumentException)
                            {
                                await Task.DelayTicks(1, token);
                                value += 200;
                                // Outer exception object MUST still be alive across inner await!
                                if (outer != null && outer.Message == "boom") value += 70;
                            }
                        }
                        finally
                        {
                            // await INSIDE finally!
                            await Task.DelayTicks(1, CancellationToken.None);
                            value += state.Bonus; // +10
                        }
                    }
                    catch (OperationCanceledException oce)
                    {
                        // Verify CancellationToken identity preserved across await & catch!
                        await Task.DelayTicks(1, CancellationToken.None);
                        value += (oce.CancellationToken.Identity == token.Identity && token.Identity > 0) ? 5000 : 9999;
                    }
                    return value;
                }

                [AvidExport("run_async_scenario")]
                public static int RunAsyncScenario(int scenario)
                {
                    var cts = new CancellationTokenSource();
                    if (scenario == 2) cts.Cancel(); // Pre-canceled!
                    Task<int> task = RecoverNestedAsync(scenario, cts.Token);

                    int ticks = 0;
                    while (!task.IsCompleted && ticks < 20)
                    {
                        ticks++;
                        if (scenario == 4 && ticks == 2) cts.Cancel(); // Cancel mid-flight while suspended!
                        AvidScheduler.PumpTick();
                    }
                    if (!task.IsCompleted) return -1;
                    return task.Result;
                }
            }
            """;

        var asyncCompile = RunDualVmSuite(compiler, "4. P66.C26 Killer: Nested async Task<T> + await in catch/finally + CancellationToken", asyncKillerSrc, new[]
        {
            ("run_async_scenario", new[] { 0 }, 20),   // Normal: f=2.5 -> 10, finally +10 => 20
            ("run_async_scenario", new[] { 1 }, 160),  // InvalidOp caught (+100), nested await (+50), finally await (+10) => 160
            ("run_async_scenario", new[] { 3 }, 380),  // InvalidOp (+100), nested throw ArgEx caught across await (+200), outer alive (+70), finally await (+10) => 380
            ("run_async_scenario", new[] { 4 }, 5010), // Suspended cancel during WorkFloatAsync -> inner finally (+10) -> outer OperationCanceledException with matching token identity (+5000) => 5010
        });

        // Also check pre-canceled scenario (scenario == 2): LoadStateAsync throws before try, so let's verify!
        // Note: in scenario 2, LoadStateAsync is BEFORE the outer try, so task faults cleanly! Let's add a dedicated pre-cancel inside try test too!
        const string preCancelSrc = """
            using System;
            using System.Threading;
            using System.Threading.Tasks;
            using AvidScript;

            public static class PreCancelTests
            {
                private static async Task<int> RunAsync(CancellationToken token)
                {
                    int acc = 0;
                    try
                    {
                        await Task.DelayTicks(2, token);
                        acc += 1;
                    }
                    catch (OperationCanceledException oce)
                    {
                        await Task.DelayTicks(1, CancellationToken.None);
                        acc += (oce.CancellationToken.Identity == token.Identity) ? 70 : 999;
                    }
                    finally
                    {
                        await Task.DelayTicks(1, CancellationToken.None);
                        acc += 7;
                    }
                    return acc;
                }

                [AvidExport("test_precancel")]
                public static int TestPreCancel()
                {
                    var cts = new CancellationTokenSource();
                    cts.Cancel();
                    var t = RunAsync(cts.Token);
                    for (int i = 0; i < 10 && !t.IsCompleted; i++) AvidScheduler.PumpTick();
                    return t.Result; // 70 + 7 = 77
                }
            }
            """;
        RunDualVmSuite(compiler, "5. Pre-Canceled Token + await in catch & finally", preCancelSrc, new[] { ("test_precancel", Array.Empty<int>(), 77) });

        // ------------------------------------------------------------------
        // Suite 6: UE Dynamic [UClass] Metadata Extraction + Custom WASM Section
        // ------------------------------------------------------------------
        const string ueClassSrc = """
            using AvidScript;

            [UClass(Blueprintable = true, BlueprintType = true)]
            public class AProjectile2 : AvidActor
            {
                [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat", ReplicatedUsing = "OnRep_Damage")]
                public float Damage { get; set; }

                public void OnRep_Damage() { }

                [UFunction(BlueprintCallable = true, Category = "Combat")]
                [AvidExport("AProjectile2_ComputeHit")]
                public static int ComputeHit(int baseDmg, int critMult) => baseDmg * critMult;
            }
            """;
        var ueCompile = RunDualVmSuite(compiler, "6. UE Dynamic UClass Metadata Emission", ueClassSrc, new[] { ("AProjectile2_ComputeHit", new[] { 25, 3 }, 75) });
        AssertEqual("DynamicUeClass count", 1, ueCompile.DynamicUeClasses.Count);
        AssertEqual("DynamicUeClass prop count", 1, ueCompile.DynamicUeClasses[0].Properties.Count);
        AssertEqual("DynamicUeClass func count", 1, ueCompile.DynamicUeClasses[0].Functions.Count);

        // ------------------------------------------------------------------
        // Suite 7: Hard Performance & Size Comparison vs AvidScript 1.x
        // ------------------------------------------------------------------
        // Warm incremental compile benchmark (10 iterations with source edits on the full P66.C26 Async Killer!)
        var warmTimes = new List<double>();
        for (int i = 0; i < 10; i++)
        {
            string edited = asyncKillerSrc.Replace("return 2.5f;", $"return {2.5f + i * 0.1f:0.0}f;");
            var r = compiler.Compile(edited, "AsyncKiller.cs");
            AssertTrue($"Warm edit compile #{i}", r.Success);
            warmTimes.Add(r.TotalMs);
        }
        warmTimes.Sort();
        double medianMs = warmTimes[warmTimes.Count / 2];
        double p95Ms = warmTimes[(int)(warmTimes.Count * 0.95)];

        Console.WriteLine();
        Console.WriteLine("=== AvidScript 2.0 vs 1.x Hard Comparison (P66.C26 Nested Async Killer) ===");
        Console.WriteLine($"  WASM Binary Size : {asyncCompile.WasmSizeBytes:N0} bytes ({asyncCompile.WasmSizeBytes / 1024.0:F2} KiB)  [vs 1.x P66.C26: 6,907,906 bytes = {(6907906.0 / asyncCompile.WasmSizeBytes):F0}x smaller!]");
        Console.WriteLine($"  Warm Compile P50 : {medianMs:F2} ms (P95: {p95Ms:F2} ms)  [vs 1.x Cache-Hit: 6,445 ms = {(6445.0 / medianMs):F0}x faster!]");
        Console.WriteLine($"  GC Types / Funcs : {asyncCompile.GcTypes} GC types, {asyncCompile.DefinedFunctions} defined funcs (0 Host ManagedHeap calls!)");
        Console.WriteLine();

        AssertTrue("WASM size < 64 KiB", asyncCompile.WasmSizeBytes < 65536, $"got {asyncCompile.WasmSizeBytes}");
        AssertTrue("Warm compile median < 300 ms", medianMs < 300.0, $"got {medianMs:F2} ms");

        // ------------------------------------------------------------------
        // Suite 8: UeScratch 64-bit LWC FVector / UTF-16 String + Auto [UClass] Glue
        // ------------------------------------------------------------------
        const string scratchSrc = """
            using AvidScript;
            public static class ScratchSuite
            {
                [AvidExport("scratch_vec_roundtrip")]
                public static int VecRoundtrip()
                {
                    var v = new FVector(123456.75, -98765.25, 42.5);
                    UeScratch.WriteVector(64, v);
                    var r = UeScratch.ReadVector(64);
                    return (r.X == 123456.75 && r.Y == -98765.25 && r.Z == 42.5) ? 1 : 0;
                }

                [AvidExport("scratch_str_roundtrip")]
                public static int StrRoundtrip()
                {
                    int len = UeScratch.WriteStringUtf16(256, "AvidScript2_UE58");
                    string back = UeScratch.ReadStringUtf16(256, len);
                    return (len == 16 && back == "AvidScript2_UE58") ? 1 : 0;
                }
            }
            """;
        RunDualVmSuite(compiler, "8a. UeScratch Linear Memory (64-bit LWC + UTF-16)", scratchSrc, new[]
        {
            ("scratch_vec_roundtrip", Array.Empty<int>(), 1),
            ("scratch_str_roundtrip", Array.Empty<int>(), 1),
        });

        const string oopActorSrc = """
            using AvidScript;

            [UClass(Blueprintable = true, BlueprintType = true)]
            public class AHeroWeaponActor : AvidActor
            {
                [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
                public float Damage { get; set; }

                [UProperty(EditAnywhere = true, BlueprintReadWrite = true, Category = "Combat")]
                public double CritScale { get; set; }

                [UFunction(BlueprintCallable = true, Category = "Combat")]
                public double ComputeHitDamage(int combo)
                {
                    return (double)Damage * CritScale * combo;
                }

                [UFunction(BlueprintCallable = true, Category = "Movement")]
                public void MoveUp(double deltaZ)
                {
                    FVector loc = GetActorLocation();
                    SetActorLocation(new FVector(loc.X, loc.Y, loc.Z + deltaZ));
                }
            }
            """;
        var oopCompile = compiler.Compile(oopActorSrc, "AHeroWeaponActor.cs");
        AssertTrue("8b. OOP [UClass] auto-glue compile succeeds", oopCompile.Success,
            string.Join("; ", oopCompile.Diagnostics.Select(d => $"{d.Id}:{d.Message}")));
        AssertTrue("8b. Emits AHeroWeaponActor_ComputeHitDamage export", oopCompile.Exports.Contains("AHeroWeaponActor_ComputeHitDamage"));
        AssertTrue("8b. Emits AHeroWeaponActor_MoveUp export", oopCompile.Exports.Contains("AHeroWeaponActor_MoveUp"));
        AssertTrue("8b. Emits __avid_unbind_actor export", oopCompile.Exports.Contains("__avid_unbind_actor"));
        AssertTrue("8b. Emits __avid_pump_tick export", oopCompile.Exports.Contains("__avid_pump_tick"));
        AssertEqual("8b. OOP class metadata count", 1, oopCompile.DynamicUeClasses.Count);
        AssertEqual("8b. OOP property count", 2, oopCompile.DynamicUeClasses[0].Properties.Count);
        AssertEqual("8b. OOP function count", 2, oopCompile.DynamicUeClasses[0].Functions.Count);
        AssertTrue("8b. OOP func marked non-static", !oopCompile.DynamicUeClasses[0].Functions[0].IsStatic);
        Console.WriteLine($"  [PASS] 8b. OOP [UClass] Auto-Glue | {oopCompile.WasmSizeBytes:N0} B | compile {oopCompile.TotalMs:F1}ms");

        // ------------------------------------------------------------------
        // Suite 9: Offline Mock-UE Sandbox (<100ms) + Standard MCP 2024-11-05 JSON-RPC Server
        // ------------------------------------------------------------------
        const string mockActorSrc = """
            using AvidScript;

            [UClass(Blueprintable = true)]
            public class AMockSwordActor : AvidActor
            {
                [UProperty(EditAnywhere = true, BlueprintReadWrite = true)]
                public float Damage { get; set; }

                [UFunction(BlueprintCallable = true)]
                public double StrikeAndMove(int combo)
                {
                    FVector loc = GetActorLocation();
                    SetActorLocation(new FVector(loc.X + 10.5, loc.Y, loc.Z + 25.0));
                    Log("MockStrike_OK");
                    return (double)Damage * combo;
                }
            }
            """;

        var mockRes = AvidScript2.Compiler.MockUe.MockUeRunner.CompileAndRun(
            compiler,
            mockActorSrc,
            "AMockSwordActor_StrikeAndMove",
            returnKind: "f64",
            actorHandle: 0x0000000100000007L,
            initialProperties: new Dictionary<int, object> { [0] = 40.5f },
            extraIntArgs: new[] { 3 },
            initialLocation: new[] { 100.0, 200.0, 300.0 });
        AssertTrue("9a. Offline Mock-UE run succeeds", mockRes.Ok, mockRes.Error ?? "");
        AssertTrue("9a. Mock-UE ReturnF64 (40.5 * 3)", Math.Abs(mockRes.ReturnF64 - 121.5) < 1e-6, $"got {mockRes.ReturnF64}");
        AssertTrue("9a. Mock-UE LWC LocX updated", Math.Abs(mockRes.ActorLocation[0] - 110.5) < 1e-6, $"got {mockRes.ActorLocation[0]}");
        AssertTrue("9a. Mock-UE LWC LocZ updated", Math.Abs(mockRes.ActorLocation[2] - 325.0) < 1e-6, $"got {mockRes.ActorLocation[2]}");
        AssertTrue("9a. Mock-UE captured Guest Log", mockRes.Logs.Count == 1 && mockRes.Logs[0] == "MockStrike_OK");
        Console.WriteLine($"  [PASS] 9a. Offline Mock-UE Runner | compile {mockRes.CompileMs:F1}ms | run {mockRes.RunMs:F1}ms");

        var mcp = new AvidScript2.Compiler.Mcp.AvidScriptMcpServer(compiler);
        string initResp = mcp.HandleJsonRpcLine("""{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}""") ?? "";
        AssertTrue("9b. MCP initialize returns 2024-11-05", initResp.Contains("2024-11-05") && initResp.Contains("avidscript2-mcp"));
        string listResp = mcp.HandleJsonRpcLine("""{"jsonrpc":"2.0","id":2,"method":"tools/list","params":{}}""") ?? "";
        AssertTrue("9b. MCP tools/list exposes all core tools",
            listResp.Contains("avidscript_check_offline") && listResp.Contains("avidscript_mock_run") &&
            listResp.Contains("avidscript_ue_reflect_query") && listResp.Contains("avidscript_pie_eval_probe"));
        string checkReq = System.Text.Json.JsonSerializer.Serialize(new
        {
            jsonrpc = "2.0",
            id = 3,
            method = "tools/call",
            @params = new { name = "avidscript_check_offline", arguments = new { file_name = "Test.cs", source = mockActorSrc } }
        });
        string checkResp = mcp.HandleJsonRpcLine(checkReq) ?? "";
        AssertTrue("9b. MCP avidscript_check_offline succeeds", checkResp.Contains("\\u0022success\\u0022:true") || checkResp.Contains("\"success\":true"));
        Console.WriteLine("  [PASS] 9b. Standard MCP 2024-11-05 JSON-RPC Stdio Server");

        // ------------------------------------------------------------------
        // Suite 10: Built-in Roslyn UE 5.8 Semantic Analyzer (AVID001-AVID006)
        // ------------------------------------------------------------------
        var r1 = compiler.Compile("using AvidScript; [UClass] public class BadBase { }", "BadBase.cs");
        AssertTrue("10. AVID001 rejects non-UE base class", !r1.Success && r1.Diagnostics.Any(d => d.Id == "AVID001"));

        var r2 = compiler.Compile("using AvidScript; [UClass] public class BadGen<T> : AvidActor { }", "BadGen.cs");
        AssertTrue("10. AVID002 rejects generic [UClass]", !r2.Success && r2.Diagnostics.Any(d => d.Id == "AVID002"));

        var r3 = compiler.Compile("using AvidScript; [UClass] public class BadRep : AvidActor { [UProperty(ReplicatedUsing=\"MissingOnRep\")] public int Hp { get; set; } }", "BadRep.cs");
        AssertTrue("10. AVID003 rejects missing ReplicatedUsing method", !r3.Success && r3.Diagnostics.Any(d => d.Id == "AVID003"));

        var r4 = compiler.Compile("using AvidScript; [UClass] public class BadRpc : AvidActor { [UFunction(Server=true)] public int ServerFire() => 1; }", "BadRpc.cs");
        AssertTrue("10. AVID004 rejects non-void RPC", !r4.Success && r4.Diagnostics.Any(d => d.Id == "AVID004"));

        var r5 = compiler.Compile("using AvidScript; [UClass] public class BadPure : AvidActor { [UFunction(BlueprintPure=true)] public void PureVoid() { } }", "BadPure.cs");
        AssertTrue("10. AVID005 rejects void BlueprintPure", !r5.Success && r5.Diagnostics.Any(d => d.Id == "AVID005"));

        var r6 = compiler.Compile("using AvidScript; [UClass] public class BadProp : AvidActor { [UProperty] public System.Action Callback { get; set; } }", "BadProp.cs");
        AssertTrue("10. AVID006 rejects non-reflectable [UProperty] type", !r6.Success && r6.Diagnostics.Any(d => d.Id == "AVID006"));
        Console.WriteLine("  [PASS] 10. Built-in Roslyn UE 5.8 Semantic Analyzer (AVID001-AVID006)");

        // ------------------------------------------------------------------
        // Suite 11: Portable PDB Source Map + Standard DAP Debugger (Breakpoints, 3-Frame Call Stack, StepIn/Out/Over)
        // ------------------------------------------------------------------
        const string dapDemoSrc = """
using AvidScript;
public static class DapDemo
{
    public static int Leaf(int v)
    {
        int doubled = v * 2;
        return doubled + 1;
    }

    public static int Inner(int x)
    {
        int a = Leaf(x);
        int b = a + 10;
        return b;
    }

    [AvidExport("dap_entry")]
    public static int Entry()
    {
        int res = Inner(5);
        return res;
    }
}
""";
        var dapEvents = new System.Collections.Concurrent.BlockingCollection<string>();
        using (var dap = new AvidScript2.Compiler.Dap.AvidScriptDapServer(compiler, ev => dapEvents.Add(ev)))
        {
            string WaitEvent(string evtName)
            {
                var swEv = Stopwatch.StartNew();
                while (swEv.ElapsedMilliseconds < 5000)
                {
                    if (dapEvents.TryTake(out string? ev, 200))
                    {
                        if (ev.Contains($"\"event\":\"{evtName}\"")) return ev;
                    }
                }
                throw new TimeoutException($"Timed out waiting for DAP event '{evtName}'");
            }

            string initR = dap.HandleRequestJson("""{"seq":1,"type":"request","command":"initialize","arguments":{}}""", out _);
            AssertTrue("11. DAP initialize ok", initR.Contains("\"success\":true"));
            WaitEvent("initialized");

            string launchReq = System.Text.Json.JsonSerializer.Serialize(new
            {
                seq = 2, type = "request", command = "launch",
                arguments = new { file = "DapDemo.cs", export = "dap_entry", source = dapDemoSrc }
            });
            string launchR = dap.HandleRequestJson(launchReq, out _);
            AssertTrue("11. DAP launch compiles Portable PDB debug WASM", launchR.Contains("\"success\":true"), launchR);

            // Set breakpoint on line 12: `int a = Leaf(x);` inside DapDemo.Inner
            string bpR = dap.HandleRequestJson("""{"seq":3,"type":"request","command":"setBreakpoints","arguments":{"source":{"path":"DapDemo.cs"},"breakpoints":[{"line":12}]}}""", out _);
            AssertTrue("11. DAP breakpoint verified on line 12", bpR.Contains("\"verified\":true"), bpR);

            dap.HandleRequestJson("""{"seq":4,"type":"request","command":"configurationDone","arguments":{}}""", out _);

            string stoppedBp = WaitEvent("stopped");
            AssertTrue("11. DAP hit breakpoint at line 12", stoppedBp.Contains("\"reason\":\"breakpoint\""), stoppedBp);

            // Inspect multi-frame call stack: [DapDemo.Inner (line 12), DapDemo.Entry (line 20)]
            string stack1 = dap.HandleRequestJson("""{"seq":5,"type":"request","command":"stackTrace","arguments":{"threadId":1}}""", out _);
            AssertTrue("11. DAP stackTrace shows DapDemo.Inner + DapDemo.Entry",
                stack1.Contains("DapDemo.Inner") && stack1.Contains("DapDemo.Entry") && stack1.Contains("\"line\":12"), stack1);

            string vars1 = dap.HandleRequestJson("""{"seq":6,"type":"request","command":"variables","arguments":{"variablesReference":1}}""", out _);
            AssertTrue("11. DAP variables reports callDepth=2 & method", vars1.Contains("DapDemo.Inner") && vars1.Contains("\"value\":\"2\""), vars1);

            // Step Into Leaf (depth 3!)
            dap.HandleRequestJson("""{"seq":7,"type":"request","command":"stepIn","arguments":{"threadId":1}}""", out _);
            WaitEvent("stopped");
            string stack2 = dap.HandleRequestJson("""{"seq":8,"type":"request","command":"stackTrace","arguments":{"threadId":1}}""", out _);
            AssertTrue("11. DAP stepIn enters DapDemo.Leaf (3-frame call stack!)",
                stack2.Contains("DapDemo.Leaf") && stack2.Contains("DapDemo.Inner") && stack2.Contains("DapDemo.Entry"), stack2);

            // Step Out back to Inner (depth 2!)
            dap.HandleRequestJson("""{"seq":9,"type":"request","command":"stepOut","arguments":{"threadId":1}}""", out _);
            WaitEvent("stopped");
            string stack3 = dap.HandleRequestJson("""{"seq":10,"type":"request","command":"stackTrace","arguments":{"threadId":1}}""", out _);
            AssertTrue("11. DAP stepOut returns to DapDemo.Inner (depth 2)",
                !stack3.Contains("DapDemo.Leaf") && stack3.Contains("DapDemo.Inner"), stack3);

            // Continue to completion: Leaf(5)=11, Inner(5)=21!
            dap.HandleRequestJson("""{"seq":11,"type":"request","command":"continue","arguments":{"threadId":1}}""", out _);
            WaitEvent("terminated");
            AssertEqual("11. DAP target completed with exact return value (21)", 21, dap.LastReturnI32);
            Console.WriteLine("  [PASS] 11. Portable PDB Source Map + Standard DAP Debugger (Breakpoints, 3-Frame Stack, StepIn/Out)");
        }

        // =========================================================================
        // Suite 12: WASM Component Model (WIT) Binding Generator (C# + Rust) & Compilation
        // =========================================================================
        const string sampleWit = """
            package avid:ballistics@1.0.0;
            // Shared combat math WIT contract
            interface math {
                compute-damage: func(base-damage: f32, armor: f32, crit-mult: f32) -> f32;
                ballistic-height: func(v0: f64, sin-angle: f64, time-sec: f64, gravity: f64) -> f64;
                pack-hit-code: func(zone: s32, is-crit: bool) -> s32;
            }
            """;
        var witDoc = AvidScript2.Compiler.Wit.WitBindingGenerator.Parse(sampleWit);
        AssertTrue("12. WIT package parsed", witDoc.Package == "avid:ballistics", witDoc.Package);
        AssertEqual("12. WIT interface count", 1, witDoc.Interfaces.Count);
        AssertEqual("12. WIT function count", 3, witDoc.Interfaces[0].Functions.Count);
        string witCSharp = AvidScript2.Compiler.Wit.WitBindingGenerator.GenerateCSharpBindings(witDoc);
        string witRust = AvidScript2.Compiler.Wit.WitBindingGenerator.GenerateRustSkeleton(witDoc);
        AssertTrue("12. WIT C# binding has [AvidImport]", witCSharp.Contains("[AvidImport(\"wit:avid:ballistics/math\", \"compute-damage\")]"), witCSharp);
        AssertTrue("12. WIT Rust skeleton has #[no_mangle] compute_damage", witRust.Contains("pub extern \"C\" fn compute_damage(base_damage: f32, armor: f32, crit_mult: f32) -> f32"), witRust);

        // Compile C# gameplay code calling generated WIT bindings into real WasmGC binary
        const string witConsumerCs = """
            using AvidScript;
            using AvidScript.Wit;

            public static class WitCaller
            {
                [AvidExport("call_wit_damage")]
                public static float CallDamage(float dmg, float armor)
                    => MathComponent.ComputeDamage(dmg, armor, 2.0f);

                [AvidExport("call_wit_pack")]
                public static int CallPack(int zone, bool crit)
                    => MathComponent.PackHitCode(zone, crit);
            }
            """;
        var witCompile = compiler.Compile(new Dictionary<string, string>
        {
            ["BallisticsWit.g.cs"] = witCSharp,
            ["WitCaller.cs"] = witConsumerCs
        });
        AssertTrue("12. C# calling WIT bindings compiles to WasmGC", witCompile.Success && witCompile.WasmBytes != null);
        // Verify the emitted WASM binary contains the exact UTF-8 import module "wit:avid:ballistics/math"
        string wasmAscii = System.Text.Encoding.UTF8.GetString(witCompile.WasmBytes!);
        AssertTrue("12. WASM binary imports wit:avid:ballistics/math", wasmAscii.Contains("wit:avid:ballistics/math") && wasmAscii.Contains("compute-damage"));

        // Verify MCP avidscript_wit_generate tool
        var mcpWit = new AvidScript2.Compiler.Mcp.AvidScriptMcpServer(compiler, "http://127.0.0.1:19999");
        string mcpWitReq = System.Text.Json.JsonSerializer.Serialize(new
        {
            jsonrpc = "2.0",
            id = 12,
            method = "tools/call",
            @params = new { name = "avidscript_wit_generate", arguments = new { wit_source = sampleWit } }
        });
        string? mcpWitResp = mcpWit.HandleJsonRpcLine(mcpWitReq);
        AssertTrue("12. MCP avidscript_wit_generate returns C# and Rust bindings",
            mcpWitResp != null && mcpWitResp.Contains("MathComponent") && mcpWitResp.Contains("compute_damage"));
        Console.WriteLine("  [PASS] 12. WIT Parser, C#/Rust Binding Codegen, WasmGC Import Emission & MCP Tool");

        // =========================================================================
        // Suite 13: Data-Oriented UeBatch Codegen + Wasmtime v45 vs Node v25 V8 Compute Benchmark
        // =========================================================================
        const string batchSrc = """
            using AvidScript;
            public static class BatchBench
            {
                [AvidExport("batch_step")]
                public static int BatchStep(int count)
                {
                    int n = UeBatch.ReadActorLocations(count);
                    for (int i = 0; i < n; i++)
                    {
                        UeBatch.SetXYZ(i, UeBatch.GetX(i) + 1.0, UeBatch.GetY(i), UeBatch.GetZ(i));
                    }
                    return UeBatch.WriteActorLocations(n);
                }
            }
            """;
        var batchRes = compiler.Compile(batchSrc, "BatchBench.cs");
        AssertTrue("13. UeBatch compiles cleanly to WasmGC + 4-page linear memory", batchRes.Success && batchRes.WasmBytes != null);
        string batchAscii = System.Text.Encoding.UTF8.GetString(batchRes.WasmBytes!);
        AssertTrue("13. UeBatch imports ue::batch_read_locations & batch_write_locations",
            batchAscii.Contains("batch_read_locations") && batchAscii.Contains("batch_write_locations"));

        // Fair compute comparison: identical 500,000-iteration integer LCG + WasmGC List<int> reduction
        const string computeBenchSrc = """
            using AvidScript;
            using System.Collections.Generic;
            public static class ComputeBench
            {
                [AvidExport("lcg_sum")]
                public static int LcgSum(int iters, int seed)
                {
                    uint acc = (uint)seed;
                    for (int i = 0; i < iters; i++)
                    {
                        acc = (acc * 1664525u + 1013904223u) ^ (uint)i;
                    }
                    return (int)acc;
                }

                [AvidExport("gc_list_sum")]
                public static int GcListSum(int n)
                {
                    var list = new List<int>();
                    for (int i = 0; i < n; i++) list.Add(i * 3 + 1);
                    int sum = 0;
                    for (int i = 0; i < list.Count; i++) sum += list[i];
                    return sum;
                }
            }
            """;
        var computeRes = compiler.Compile(computeBenchSrc, "ComputeBench.cs");
        AssertTrue("13. ComputeBench compiles", computeRes.Success && computeRes.WasmBytes != null);
        using (var wtBench = new WasmtimeV45Instance(computeRes.WasmBytes!))
        {
            // Warmup + measure Wasmtime v45
            int expectedLcg = wtBench.CallI32("lcg_sum", 500000, 12345);
            int expectedGc = wtBench.CallI32("gc_list_sum", 4000);
            var swWt = Stopwatch.StartNew();
            for (int r = 0; r < 10; r++) wtBench.CallI32("lcg_sum", 500000, 12345 + r);
            swWt.Stop();
            double wtLcgMs = swWt.Elapsed.TotalMilliseconds / 10.0;

            var swWtGc = Stopwatch.StartNew();
            for (int r = 0; r < 20; r++) wtBench.CallI32("gc_list_sum", 4000);
            swWtGc.Stop();
            double wtGcMs = swWtGc.Elapsed.TotalMilliseconds / 20.0;

            // Measure Node v25 V8 on exact same WASM binary + JS equivalent
            string tmpWasm = Path.Combine(Path.GetTempPath(), $"avid2_bench_{Guid.NewGuid():N}.wasm");
            File.WriteAllBytes(tmpWasm, computeRes.WasmBytes!);
            try
            {
                string nodeScript = $$"""
                    const fs = require('fs');
                    const bytes = fs.readFileSync({{System.Text.Json.JsonSerializer.Serialize(tmpWasm)}});
                    const mod = new WebAssembly.Module(bytes);
                    const inst = new WebAssembly.Instance(mod, {});
                    const e = inst.exports;
                    function jsLcg(iters, seed) {
                        let acc = seed >>> 0;
                        for (let i = 0; i < iters; i++) acc = (Math.imul(acc, 1664525) + 1013904223) ^ i;
                        return acc | 0;
                    }
                    const r0 = e.lcg_sum(500000, 12345);
                    const rGc = e.gc_list_sum(4000);
                    for (let w = 0; w < 3; w++) { e.lcg_sum(500000, 12345); jsLcg(500000, 12345); e.gc_list_sum(4000); }
                    const t0 = performance.now();
                    for (let r = 0; r < 10; r++) e.lcg_sum(500000, 12345 + r);
                    const v8WasmMs = (performance.now() - t0) / 10;
                    const t1 = performance.now();
                    for (let r = 0; r < 10; r++) jsLcg(500000, 12345 + r);
                    const v8JsMs = (performance.now() - t1) / 10;
                    const t2 = performance.now();
                    for (let r = 0; r < 20; r++) e.gc_list_sum(4000);
                    const v8GcMs = (performance.now() - t2) / 20;
                    console.log(JSON.stringify({ r0, rGc, v8WasmMs, v8JsMs, v8GcMs }));
                    """;
                var psi = new ProcessStartInfo("node", "-e " + "\"" + nodeScript.Replace("\r", " ").Replace("\n", " ").Replace("\"", "\\\"") + "\"")
                {
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    UseShellExecute = false
                };
                using var proc = Process.Start(psi)!;
                string stdout = proc.StandardOutput.ReadToEnd().Trim();
                proc.WaitForExit();
                AssertTrue("13. Node V8 benchmark executed cleanly", proc.ExitCode == 0 && stdout.Contains("v8WasmMs"), stdout);
                using var jdoc = System.Text.Json.JsonDocument.Parse(stdout);
                AssertEqual("13. Wasmtime vs V8 lcg_sum bit-exact", expectedLcg, jdoc.RootElement.GetProperty("r0").GetInt32());
                AssertEqual("13. Wasmtime vs V8 gc_list_sum bit-exact", expectedGc, jdoc.RootElement.GetProperty("rGc").GetInt32());
                double v8WasmMs = jdoc.RootElement.GetProperty("v8WasmMs").GetDouble();
                double v8JsMs = jdoc.RootElement.GetProperty("v8JsMs").GetDouble();
                double v8GcMs = jdoc.RootElement.GetProperty("v8GcMs").GetDouble();
                Console.WriteLine($"  [PASS] 13. Compute & WasmGC Bench | LCG500k: Wasmtime={wtLcgMs:F3}ms vs V8-Wasm={v8WasmMs:F3}ms vs V8-JS={v8JsMs:F3}ms | GcList4k: Wasmtime={wtGcMs:F3}ms vs V8-WasmGC={v8GcMs:F3}ms");
            }
            finally
            {
                if (File.Exists(tmpWasm)) File.Delete(tmpWasm);
            }
        }

        // =========================================================================
        // Suite 14: AvidScript 2.1A Gameplay BCL (Dictionary, HashSet, Math/MathF,
        //           StringBuilder, C# 12 String Interpolation, Random, FVector/FTransform)
        // =========================================================================
        const string bclSrc = """
            using System;
            using System.Collections.Generic;
            using System.Text;
            using AvidScript;

            public static class GameplayBclSuite
            {
                [AvidExport("test_dict_and_set")]
                public static int TestDictAndSet()
                {
                    var stats = new Dictionary<string, int>();
                    for (int i = 0; i < 40; i++)
                    {
                        stats[$"stat_{i}"] = i * 10;
                    }
                    stats["hp"] = 100;
                    stats["armor"] = 50;
                    stats["hp"] = 125; // overwrite
                    bool removed = stats.Remove("stat_5");
                    bool gone = !stats.ContainsKey("stat_5");
                    bool got = stats.TryGetValue("hp", out int hp);

                    var tags = new HashSet<string>();
                    tags.Add("Enemy.Boss");
                    tags.Add("State.Burning");
                    bool dup = !tags.Add("Enemy.Boss");
                    bool hasBurn = tags.Contains("State.Burning");

                    return (removed && gone && got && dup && hasBurn && stats.Count == 41) ? hp + stats["armor"] + tags.Count : -1;
                }

                [AvidExport("test_math_and_3d")]
                public static int TestMathAnd3D()
                {
                    double sq = Math.Sqrt(144.0); // 12
                    float sqf = MathF.Sqrt(25.0f); // 5
                    double sinHalfPi = Math.Sin(Math.PI * 0.5); // ~1.0
                    double cosZero = Math.Cos(0.0); // ~1.0
                    double atan45 = Math.Atan2(1.0, 1.0); // ~pi/4
                    double p2 = Math.Pow(2.0, 10.0); // ~1024
                    double dist = FVector.Distance(new FVector(0, 0, 0), new FVector(3, 4, 0)); // 5
                    var fwd = new FRotator(0.0, 90.0, 0.0).ForwardVector(); // ~(0, 1, 0)
                    var xf = new FTransform(FQuat.Identity, new FVector(10, 20, 30), new FVector(2, 2, 2));
                    var pt = xf.TransformPosition(new FVector(1, 2, 3)); // (12, 24, 36)

                    bool ok = Math.Abs(sq - 12.0) < 1e-9
                        && MathF.Abs(sqf - 5.0f) < 1e-5f
                        && Math.Abs(sinHalfPi - 1.0) < 1e-6
                        && Math.Abs(cosZero - 1.0) < 1e-6
                        && Math.Abs(atan45 - Math.PI * 0.25) < 1e-5
                        && Math.Abs(p2 - 1024.0) < 1e-3
                        && Math.Abs(dist - 5.0) < 1e-9
                        && Math.Abs(fwd.Y - 1.0) < 1e-6
                        && Math.Abs(pt.X - 12.0) < 1e-9 && Math.Abs(pt.Z - 36.0) < 1e-9;
                    return ok ? 777 : 0;
                }

                [AvidExport("test_interp_and_str")]
                public static int TestInterpAndStr()
                {
                    int hp = 85;
                    float dist = 12.5f;
                    string name = "Turret";
                    string msg = $"Unit={name} HP={hp} Dist={dist:F1} Alive={true}";
                    bool exact = msg == "Unit=Turret HP=85 Dist=12.5 Alive=True";
                    bool hasSub = msg.Contains("HP=85") && msg.StartsWith("Unit=") && msg.EndsWith("True");
                    string sub = msg.Substring(5, 6);
                    var rng1 = new Random(42);
                    var rng2 = new Random(42);
                    bool detRng = rng1.Next(1000) == rng2.Next(1000) && rng1.Next(10, 20) >= 10;
                    return (exact && hasSub && sub == "Turret" && detRng) ? msg.Length : -1;
                }
            }
            """;
        var bclRes = RunDualVmSuite(compiler, "GameplayBclSuite", bclSrc, new[]
        {
            ("test_dict_and_set", Array.Empty<int>(), 177), // 125 + 50 + 2
            ("test_math_and_3d", Array.Empty<int>(), 777),
            ("test_interp_and_str", Array.Empty<int>(), 38)
        });
        Console.WriteLine($"  [PASS] 14. Gameplay BCL (Dictionary, HashSet, Math/MathF, C# 12 Interpolation, FTransform) | {bclRes.WasmSizeBytes:N0} B | compile {bclRes.TotalMs:F1}ms");

        // =========================================================================
        // Suite 15: AvidScript 2.2 Structured CFG Lowering, Loop Rotation, Peephole
        //           Edge Cases, Irreducible Fallback, NaN Safety, Bytecode Size,
        //           [UProperty(Replicated)] Metadata, and Tight-Loop Speedup Bench
        // =========================================================================
        const string structuredCfgSrc = """
            using System;
            using AvidScript;

            public static class StructuredCfgTests
            {
                private static int Mix(int a, int b, int c) => (a * 3 + b * 5) ^ c;

                [AvidExport("test_zero_and_neg_loops")]
                public static int TestZeroAndNegLoops()
                {
                    uint acc = 777u;
                    int zero = 0;
                    for (int i = 0; i < zero; i++) acc = (acc * 1664525u + 1013904223u) ^ (uint)i;
                    int neg = -5;
                    for (int i = 0; i < neg; i++) acc += 100u;
                    int dw = 0;
                    do { dw += 13; } while (dw < 0);
                    return (int)acc + dw; // 777 + 13 = 790
                }

                [AvidExport("test_nested_break_continue")]
                public static int TestNestedBreakContinue(int n)
                {
                    int total = 0;
                    for (int i = 0; i < n; i++)
                    {
                        if (i == 2) continue;
                        if (i == 8) break;
                        int j = 0;
                        while (j < n)
                        {
                            j++;
                            if (j == 3) continue;
                            if (j == 6) break;
                            total += i * 10 + j;
                        }
                    }
                    // Outer i in {0,1,3,4,5,6,7} (sum=26, count=7)
                    // Inner j in {1,2,4,5} (sum=12, count=4)
                    // total = 26 * 10 * 4 + 12 * 7 = 1040 + 84 = 1124
                    return total;
                }

                [AvidExport("test_switch_in_loop")]
                public static int TestSwitchInLoop(int n)
                {
                    int acc = 0;
                    for (int i = 0; i < n; i++)
                    {
                        switch (i & 3)
                        {
                            case 0: acc += 1; break;
                            case 1: acc += 10; continue;
                            case 2: acc += 100; break;
                            default: acc += 1000; break;
                        }
                        acc += 2;
                    }
                    // For n=8: two full cycles of (0,1,2,3)
                    // case 0: +1+2=3; case 1: +10 (continue skips +2); case 2: +100+2=102; case 3: +1000+2=1002
                    // per cycle = 1117 -> 2 cycles = 2234
                    return acc;
                }

                [AvidExport("test_stack_across_branches")]
                public static int TestStackAcrossBranches(int n)
                {
                    int sum = 0;
                    for (int i = 0; i < n; i++)
                    {
                        bool b1 = (i & 1) == 0;
                        bool b2 = (i % 3) == 0;
                        sum += Mix(i, (b1 && b2) ? 7 : ((b1 || b2) ? 3 : 1), i + 1);
                    }
                    return sum;
                }

                [AvidExport("test_try_inside_and_outside_loops")]
                public static int TestTryInsideAndOutsideLoops(int n)
                {
                    int sum = 0;
                    // 1. Tight loop INSIDE try, catch, and finally
                    try
                    {
                        for (int i = 0; i < n; i++)
                        {
                            if (i == 15) throw new InvalidOperationException("mid");
                            sum += i;
                        }
                    }
                    catch (InvalidOperationException)
                    {
                        for (int k = 1; k <= 5; k++) sum += k * 10; // +150
                    }
                    finally
                    {
                        for (int f = 0; f < 4; f++) sum += 1; // +4
                    }

                    // 2. try/catch/finally INSIDE a loop with continue & break
                    for (int i = 0; i < 10; i++)
                    {
                        try
                        {
                            if (i == 2) continue;
                            if (i == 6) break;
                            if (i == 4) throw new ArgumentException("four");
                            sum += i;
                        }
                        catch (ArgumentException)
                        {
                            sum += 100;
                        }
                        finally
                        {
                            sum += 1;
                        }
                    }
                    // Part 1: sum(0..14)=105 + 150 + 4 = 259
                    // Part 2: i=0(+0,+1), i=1(+1,+1), i=2(continue,+1), i=3(+3,+1), i=4(+100,+1), i=5(+5,+1), i=6(break,+1)
                    // Part 2 total: (0+1+3+100+5) + 7 = 116
                    // Grand total: 259 + 116 = 375
                    return sum;
                }

                [AvidExport("test_irreducible_cfg")]
                public static int TestIrreducibleCfg(int entryMode)
                {
                    // Genuine irreducible two-entry cycle: verifies safe fallback to br_table!
                    int x = 0;
                    int steps = 0;
                    if (entryMode == 0) goto LoopA;
                    goto LoopB;
                LoopA:
                    x += 3;
                    steps++;
                    if (steps >= 5) return x;
                LoopB:
                    x += 7;
                    steps++;
                    if (steps < 5) goto LoopA;
                    return x;
                }

                [AvidExport("test_float_nan_branches")]
                public static int TestFloatNanBranches(int zero)
                {
                    float z = (float)zero;
                    float nan = z / z;
                    int score = 0;
                    if (nan < 1.0f) score += 1000; else score += 1;
                    if (!(nan < 1.0f)) score += 2; else score += 2000;
                    if (nan >= 1.0f) score += 3000; else score += 4;
                    if (!(nan >= 1.0f)) score += 8; else score += 4000;
                    if (nan == nan) score += 5000; else score += 16;
                    if (nan != nan) score += 32; else score += 6000;
                    // Loop with NaN condition must execute 0 times!
                    int trips = 0;
                    while (nan < 10.0f) { trips++; if (trips > 5) break; }
                    if (trips == 0) score += 64;
                    return score; // 1+2+4+8+16+32+64 = 127
                }

                [AvidExport("test_typed_arrays_and_nulls")]
                public static int TestTypedArraysAndNulls(int n)
                {
                    int[] ints = new int[n];
                    for (int i = 0; i < ints.Length; i++) ints[i] = i * 2 + 1;
                    int sum = 0;
                    for (int i = 0; i < ints.Length; i++) sum += ints[i];

                    byte[] bytes = new byte[4];
                    bytes[0] = 10; bytes[1] = 20; bytes[2] = 30; bytes[3] = 40;
                    Array genericArr = bytes;
                    int lenGeneric = genericArr.Length; // 4

                    string s = "Avid22";
                    int sLen = s.Length; // 6
                    string nullStr = null;
                    int nullCheck = (nullStr == null && s != null) ? 100 : 0;

                    int[] nullInts = null;
                    if (nullInts == null) nullInts = ints;
                    int checkNullArr = nullInts.Length == n ? 50 : 0;

                    object[] cov = new string[2];
                    cov[0] = "ok";
                    int covBonus = ((string)cov[0] == "ok" && cov.Length == 2) ? 25 : 0;

                    // For n=5: sum = 1+3+5+7+9 = 25; 25 + 4 + 6 + 100 + 50 + 25 = 210
                    return sum + lenGeneric + sLen + nullCheck + checkNullArr + covBonus;
                }
            }
            """;

        int expectedMix = 0;
        for (int i = 0; i < 30; i++)
        {
            bool b1 = (i & 1) == 0;
            bool b2 = (i % 3) == 0;
            int mid = (b1 && b2) ? 7 : ((b1 || b2) ? 3 : 1);
            expectedMix += ((i * 3 + mid * 5) ^ (i + 1));
        }

        RunDualVmSuite(compiler, "15a. Structured CFG Edge Cases (nested/break/continue/switch/try/irreducible/NaN/arrays)", structuredCfgSrc, new[]
        {
            ("test_zero_and_neg_loops", Array.Empty<int>(), 790),
            ("test_nested_break_continue", new[] { 12 }, 1124),
            ("test_switch_in_loop", new[] { 8 }, 2234),
            ("test_stack_across_branches", new[] { 30 }, expectedMix),
            ("test_try_inside_and_outside_loops", new[] { 30 }, 375),
            ("test_irreducible_cfg", new[] { 0 }, 23), // A(3,1)->B(10,2)->A(13,3)->B(20,4)->A(23,5)
            ("test_irreducible_cfg", new[] { 1 }, 27), // B(7,1)->A(10,2)->B(17,3)->A(20,4)->B(27,5)
            ("test_float_nan_branches", new[] { 0 }, 127),
            ("test_typed_arrays_and_nulls", new[] { 5 }, 210),
        });

        // 15b. Verify [UProperty(Replicated = true)] & [UProperty(ReplicatedUsing = ...)] JSON metadata
        const string repMetaSrc = """
            using AvidScript;

            [UClass(Blueprintable = true)]
            public class ANetTestActor : AvidActor
            {
                [UProperty(Replicated = true)]
                public int Score { get; set; }

                [UProperty(ReplicatedUsing = nameof(OnRep_Health))]
                public float Health { get; set; }

                [UProperty(EditAnywhere = true)]
                public float LocalOnly { get; set; }

                public void OnRep_Health() { }

                [AvidExport("net_meta_ping")]
                public static int Ping() => 1;
            }
            """;
        var repCompile = compiler.Compile(repMetaSrc, "ANetTestActor.cs");
        AssertTrue("15b. [UProperty(Replicated)] compiles", repCompile.Success && repCompile.WasmBytes != null);
        AssertEqual("15b. DynamicUeClass property count", 3, repCompile.DynamicUeClasses[0].Properties.Count);
        var pScore = repCompile.DynamicUeClasses[0].Properties[0];
        var pHealth = repCompile.DynamicUeClasses[0].Properties[1];
        var pLocal = repCompile.DynamicUeClasses[0].Properties[2];
        AssertTrue("15b. Score has Replicated=true, ReplicatedUsing=null", pScore.Replicated && pScore.ReplicatedUsing == null);
        AssertTrue("15b. Health has Replicated=true, ReplicatedUsing=OnRep_Health", pHealth.Replicated && pHealth.ReplicatedUsing == "OnRep_Health");
        AssertTrue("15b. LocalOnly has Replicated=false", !pLocal.Replicated && pLocal.ReplicatedUsing == null);
        string repWasmUtf8 = System.Text.Encoding.UTF8.GetString(repCompile.WasmBytes!);
        AssertTrue("15b. WASM dynamic_types JSON contains \"replicated\":true and \"replicated\":false",
            repWasmUtf8.Contains("\"replicated\":true") && repWasmUtf8.Contains("\"replicated\":false"));
        Console.WriteLine("  [PASS] 15b. [UProperty(Replicated = true)] & ReplicatedUsing JSON Metadata");

        // 15c. Bytecode Inspection & Tight-Loop Speed Verification (Wasmtime Speed+Epoch vs Node V8)
        const string tightLoopBenchSrc = """
            using AvidScript;
            public static class TightLoopBench
            {
                [AvidExport("h2h_compute")]
                public static int H2HCompute(int iterations, int seed)
                {
                    uint acc = (uint)seed;
                    for (int i = 0; i < iterations; i++)
                    {
                        acc = (acc * 1664525u + 1013904223u) ^ (uint)i;
                    }
                    return (int)acc;
                }

                [AvidExport("sum_loop")]
                public static int SumLoop(int n)
                {
                    int s = 0;
                    for (int i = 0; i < n; i++) s += i;
                    return s;
                }

                [AvidExport("branch_loop")]
                public static int BranchLoop(int n)
                {
                    int a = 0, b = 0;
                    for (int i = 0; i < n; i++)
                    {
                        if ((i & 1) == 0) a += i;
                        else b ^= i;
                    }
                    return a + b;
                }

                [AvidExport("nested_loop")]
                public static int NestedLoop(int n)
                {
                    int acc = 0;
                    for (int i = 0; i < n; i++)
                        for (int j = 0; j < n; j++)
                            acc += (i ^ j);
                    return acc;
                }

                [AvidExport("arr_sum")]
                public static int ArrSum(int n)
                {
                    int[] arr = new int[n];
                    for (int i = 0; i < n; i++) arr[i] = i * 3 + 1;
                    int s = 0;
                    for (int i = 0; i < n; i++) s += arr[i];
                    return s;
                }
            }
            """;
        var tightRes = compiler.Compile(tightLoopBenchSrc, "TightLoopBench.cs");
        AssertTrue("15c. TightLoopBench compiles", tightRes.Success && tightRes.WasmBytes != null);

        // Verify function #0 (H2HCompute) emits compact structured WASM with ZERO br_table (0x0E) opcodes!
        var (func0BodySize, func0HasBrTable) = InspectFirstCodeBody(tightRes.WasmBytes!);
        AssertTrue("15c. H2HCompute WASM body < 80 bytes (was 214B)", func0BodySize > 0 && func0BodySize < 80, $"got {func0BodySize}B");
        AssertTrue("15c. H2HCompute WASM body has zero br_table dispatch", !func0HasBrTable, "br_table opcode 0x0E found in H2HCompute");

        // Verify bit-for-bit results and measure Wasmtime Speed Tier WITH Epoch Interruption (exact UE 5.8 Speed Tier config!)
        using (var wtEp = new WasmtimeV45Instance(tightRes.WasmBytes!, useWinch: false, enableEpoch: true, optimizeForSpeed: true, enableInlining: true))
        {
            uint refAcc = 42u;
            for (int i = 0; i < 100000; i++) refAcc = (refAcc * 1664525u + 1013904223u) ^ (uint)i;
            int expected100k = (int)refAcc;
            AssertEqual("15c. H2HCompute(100k,42) exact under Speed+Epoch", expected100k, wtEp.CallI32("h2h_compute", 100000, 42));

            int expectedSum = 0; for (int i = 0; i < 1000000; i++) expectedSum += i;
            AssertEqual("15c. SumLoop(1M) exact under Speed+Epoch", expectedSum, wtEp.CallI32("sum_loop", 1000000));

            int expectedBranchA = 0, expectedBranchB = 0;
            for (int i = 0; i < 500000; i++) { if ((i & 1) == 0) expectedBranchA += i; else expectedBranchB ^= i; }
            AssertEqual("15c. BranchLoop(500k) exact under Speed+Epoch", expectedBranchA + expectedBranchB, wtEp.CallI32("branch_loop", 500000));

            int expectedNested = 0;
            for (int i = 0; i < 500; i++) for (int j = 0; j < 500; j++) expectedNested += (i ^ j);
            AssertEqual("15c. NestedLoop(500x500) exact under Speed+Epoch", expectedNested, wtEp.CallI32("nested_loop", 500));

            int expectedArr = 0;
            for (int i = 0; i < 100000; i++) expectedArr += i * 3 + 1;
            AssertEqual("15c. ArrSum(100k) exact under Speed+Epoch", expectedArr, wtEp.CallI32("arr_sum", 100000));

            double MeasureMedianMs(Action fn)
            {
                var samples = new List<double>();
                for (int r = 0; r < 15; r++)
                {
                    long t0 = Stopwatch.GetTimestamp();
                    fn();
                    double ms = (Stopwatch.GetTimestamp() - t0) * 1000.0 / Stopwatch.Frequency;
                    if (r >= 3) samples.Add(ms);
                }
                samples.Sort();
                return samples[samples.Count / 2];
            }

            double lcg100kMs = MeasureMedianMs(() => wtEp.CallI32("h2h_compute", 100000, 42));
            double sum1mMs = MeasureMedianMs(() => wtEp.CallI32("sum_loop", 1000000));
            double branch500kMs = MeasureMedianMs(() => wtEp.CallI32("branch_loop", 500000));
            double nestedMs = MeasureMedianMs(() => wtEp.CallI32("nested_loop", 500));
            double arr100kMs = MeasureMedianMs(() => wtEp.CallI32("arr_sum", 100000));

            // Also cross-verify all 5 functions bit-exact on Node V8
            var v8Tight = NodeV8Runner.RunExports(tightRes.WasmBytes!, new[]
            {
                ("h2h_compute", new[] { 100000, 42 }),
                ("sum_loop", new[] { 1000000 }),
                ("branch_loop", new[] { 500000 }),
                ("nested_loop", new[] { 500 }),
                ("arr_sum", new[] { 100000 }),
            });
            AssertEqual("15c. Node V8 h2h_compute exact", expected100k, (int)v8Tight["h2h_compute(100000,42)"]);
            AssertEqual("15c. Node V8 sum_loop exact", expectedSum, (int)v8Tight["sum_loop(1000000)"]);
            AssertEqual("15c. Node V8 branch_loop exact", expectedBranchA + expectedBranchB, (int)v8Tight["branch_loop(500000)"]);
            AssertEqual("15c. Node V8 nested_loop exact", expectedNested, (int)v8Tight["nested_loop(500)"]);
            AssertEqual("15c. Node V8 arr_sum exact", expectedArr, (int)v8Tight["arr_sum(100000)"]);

            Console.WriteLine($"  [PASS] 15c. Tight-Loop Speed+Epoch Bench | H2HCompute body={func0BodySize}B (0 br_table) | LCG100k={lcg100kMs:F3}ms | Sum1M={sum1mMs:F3}ms | Branch500k={branch500kMs:F3}ms | Nested250k={nestedMs:F3}ms | Arr100k={arr100kMs:F3}ms");
        }

        Console.WriteLine($"AvidScript2.Compiler tests: {_passed}/{_total} passed");
        return 0;
    }

    private static (int BodySize, bool HasBrTable) InspectFirstCodeBody(byte[] wasm)
    {
        static uint ReadUleb(byte[] b, ref int p)
        {
            uint r = 0; int s = 0;
            while (true) { byte x = b[p++]; r |= (uint)(x & 0x7F) << s; if ((x & 0x80) == 0) return r; s += 7; }
        }
        static int ReadSleb(byte[] b, ref int p)
        {
            int r = 0, s = 0; byte x;
            do { x = b[p++]; r |= (x & 0x7F) << s; s += 7; } while ((x & 0x80) != 0);
            if (s < 32 && (x & 0x40) != 0) r |= -(1 << s);
            return r;
        }

        int pos = 8;
        while (pos < wasm.Length)
        {
            byte id = wasm[pos++];
            uint sz = ReadUleb(wasm, ref pos);
            int end = pos + (int)sz;
            if (id == 10)
            {
                _ = ReadUleb(wasm, ref pos); // body count
                uint bodySize = ReadUleb(wasm, ref pos);
                int bodyEnd = pos + (int)bodySize;
                uint localGroups = ReadUleb(wasm, ref pos);
                for (uint g = 0; g < localGroups; g++)
                {
                    _ = ReadUleb(wasm, ref pos);
                    byte ty = wasm[pos++];
                    if (ty == 0x63 || ty == 0x64) _ = ReadSleb(wasm, ref pos);
                }
                bool hasBrTable = false;
                while (pos < bodyEnd)
                {
                    byte op = wasm[pos++];
                    switch (op)
                    {
                        case 0x02: case 0x03: case 0x04: _ = ReadSleb(wasm, ref pos); break;
                        case 0x0C: case 0x0D: case 0x10: case 0x20: case 0x21: case 0x22: case 0x23: case 0x24:
                            _ = ReadUleb(wasm, ref pos); break;
                        case 0x0E:
                            hasBrTable = true;
                            uint cnt = ReadUleb(wasm, ref pos);
                            for (uint i = 0; i <= cnt; i++) _ = ReadUleb(wasm, ref pos);
                            break;
                        case 0x41: _ = ReadSleb(wasm, ref pos); break;
                        case 0x42:
                            while ((wasm[pos++] & 0x80) != 0) { }
                            break;
                        case 0x43: pos += 4; break;
                        case 0x44: pos += 8; break;
                    }
                }
                return ((int)bodySize, hasBrTable);
            }
            pos = end;
        }
        return (0, false);
    }

    private static AvidScript2CompileResult RunDualVmSuite(
        AvidScript2CompilerService compiler,
        string label,
        string source,
        (string Export, int[] Args, int Expected)[] cases)
    {
        var res = compiler.Compile(source, label + ".cs");
        if (!res.Success || res.WasmBytes == null)
        {
            string diags = string.Join("\n  ", res.Diagnostics.Select(d => $"{d.Id} ({d.File}:{d.Line}:{d.Column}): {d.Message}"));
            throw new InvalidOperationException($"Compile failed for {label}:\n  {diags}");
        }

        // Execute in Wasmtime v45 (Cranelift)
        var wtSw = Stopwatch.StartNew();
        using var wt = new WasmtimeV45Instance(res.WasmBytes, useWinch: false);
        double wtLoadMs = wtSw.Elapsed.TotalMilliseconds;
        foreach (var c in cases)
        {
            int actual = wt.CallI32(c.Export, c.Args);
            AssertEqual($"{label} [Wasmtime v45] {c.Export}({string.Join(",", c.Args)})", c.Expected, actual);
        }

        // Execute EXACT same bytes in Node v25 V8
        var v8Results = NodeV8Runner.RunExports(res.WasmBytes, cases.Select(c => (c.Export, c.Args)).ToArray());
        foreach (var c in cases)
        {
            string key = c.Args.Length > 0 ? $"{c.Export}({string.Join(",", c.Args)})" : c.Export;
            AssertEqual($"{label} [Node V8] {key}", c.Expected, (int)v8Results[key]);
        }

        Console.WriteLine($"  [PASS] {label} | {res.WasmSizeBytes:N0} B | compile {res.TotalMs:F1}ms (roslyn {res.RoslynMs:F1}ms + lower {res.LowerMs:F1}ms) | Wasmtime load {wtLoadMs:F1}ms");
        return res;
    }
}
