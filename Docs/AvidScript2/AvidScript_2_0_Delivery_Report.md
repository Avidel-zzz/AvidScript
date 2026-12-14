# AvidScript 2.x（2.0 → 2.1）架构重构与全链路验收交付报告

## 1. 总结论

**AvidScript 2.1** 已在 2.0 全栈架构重构（历史 1.x Phase 1–66 归档于 Git Tag `archive/v1-final`）的基础上，补齐了**真实游戏开发必需的 C# 12 标准库、UE 5.8 Gameplay/物理/多播委托运行时、Shipping AOT 自动打包与启动加载、16.5 ns 直连安全 FFI 快路径、真实可玩 TPS 垂直切片，以及同进程 UE 5.8 对标 Tencent Puerts V8 的严格实机基准**。所有能力均在真实 **Unreal Engine 5.8（零引擎源码修改）+ Wasmtime v45 + .NET 8.0.416** 环境下完成自动化验收：

- **自动化验收全绿（118/118）**：
  - UE 5.8 实机 Automation：**16/16 通过**（`failed: 0`, `queue_complete: true`, `exit_code: 0`）；
  - `.NET` 编译器 / 双 VM（Wasmtime v45 + Node v25 V8）/ Stdlib / MCP / DAP / WIT / Analyzer：**97/97 通过**；
  - 工程护栏 `Build/Verify.ps1` 契约测试：**5/5 通过**；`Hygiene` & `Privacy`：**0 违规**。
- **代码体量瘦身 13.5×，功能与性能全面反超 1.x**：

| 工程指标 | AvidScript 1.x（归档前） | AvidScript 2.1（现行） | 变化幅度 |
| --- | ---: | ---: | --- |
| UE C++ 生产代码 | 125,813 行（399 文件） | **9,306 行（48 文件）** | **-92.6%（缩小 13.5×）** |
| UE C++ 测试代码 | 97,335 行（176 文件） | **2,907 行（16 项实机套件）** | **-97.0%** |
| .NET 编译器与工具生产代码 | 82,980 行（14 个项目） | **8,923 行（1 个项目 / 15 文件）** | **-89.2%（缩小 9.3×）** |
| Build PowerShell 编排脚本 | 155 个文件 | **6 个文件**（统一 `Verify.ps1`） | **-96.1%** |
| Agent Harness 与 `AGENTS.md` | 1.05 MB / 46 文件（`bootstrap` 2,091 ms） | **7.0 KiB 单文件**（`Hygiene` ~250 ms） | **缩小 150×，快 8×** |
| P66.C26 嵌套异步 WASM 体积 | 6,907,906 B（6.9 MB，撑爆编译） | **28,311 B（27.65 KiB）** | **缩小 244×** |
| 热编辑端到端重载中位数（P50） | 6,445 ms（双缓存 100% 命中无编译） | **47–198 ms**（真实修改全编译 + UE 生效） | **提速 32×–136×** |
| Host C++ 托管堆 FFI 穿越次数 | 每分配 / 字段 / 根同步全穿 FFI | **0 次**（纯 Wasmtime DRC WasmGC） | **彻底归零** |

---

## 2. 核心架构与 2.1 游戏开发实战能力落地清单

### 2.1 标准 Roslyn CIL → WasmGC（DRC）+ Wasm 3.0 Exceptions + Gameplay 级标准库
- 位于 [`Tools/AvidScript2.Compiler`](../../Tools/AvidScript2.Compiler/)，零外部 NuGet 依赖，内建零依赖微型 `AvidScript.CoreLib`。
- 直接消费标准 Roslyn 内存发射的 ECMA-335 CIL，彻底消灭 1.x 的 Semantic v59、Guest IR v43、87 个侧车验证器与 Host 序列化托管堆。
- **完整 C# 12 + Gameplay 标准库能力**：
  - 面向对象与异步：类继承、`virtual`/`override`/`base`、接口分派、`is` 类型转换、`using`/`IDisposable`、泛型、闭包与委托、嵌套 `try/catch/finally`、**含 `catch`/`finally` 内 `await` 的通用 `async Task<T>`**、`CancellationToken`；
  - 容器与字符串：`List<T>`、`Dictionary<TKey, TValue>`（开放寻址动态扩容哈希表）、`HashSet<T>`、`EqualityComparer<T>`、`StringBuilder`、**原生 C# 12 字符串插值 `$"KILL {name} dmg={dmg:F1}"`**（`DefaultInterpolatedStringHandler`）、`Substring`/`Contains`/`IndexOf`/`StartsWith`/`EndsWith`；
  - 数学与引擎值类型：单指令硬件 WASM 数学内建（`Math`/`MathF`: `Sqrt`/`Abs`/`Floor`/`Ceiling`/`Round`/`Truncate`）+ 高精度纯 WASM 三角/指数/对数（`Sin`/`Cos`/`Tan`/`Atan2`/`Pow`/`Exp`/`Log`/`Clamp`/`Lerp`）、`Random`、完整 64-bit LWC `FVector`/`FRotator`/`FQuat`/`FTransform`/`FLinearColor`。
- 内建 **Roslyn UE 5.8 语义分析器**（[`UeSemanticAnalyzer.cs`](../../Tools/AvidScript2.Compiler/Analysis/UeSemanticAnalyzer.cs)）：编译期静态拦截 `AVID001`–`AVID006`。

### 2.2 完整 UE 5.8 Gameplay API、通用多播委托桥与可玩 TPS 垂直切片
- **12 项核心 UE 5.8 Gameplay 原生导入**：`UeWorld.SpawnActor`、`ActorDestroy`、`AddActorWorldOffset`、`GetActorTransform`/`SetActorTransform`、`GetComponentByClass`/`AddComponentByClass`、`ActorGetWorld`、真实物理 `UeWorld.LineTraceSingle`（`UWorld::LineTraceSingleByChannel` → 完整 `FHitResult`）与 `UeWorld.OverlapSphereActors`（`UWorld::OverlapMultiByChannel`）。
- **通用 UE 动态多播委托桥接**：[`UAvidScriptDelegateProxy`](../../Source/AvidScriptRuntime/Public/Events/AvidScriptDelegateBridge.h) 通过重写 `ProcessEvent` 通用绑定任意 UE `FMulticastDelegateProperty`（`AActor::OnDestroyed`、碰撞重叠、`UButton::OnClicked`、Blueprint Event Dispatcher）并回调 C# Lambda；由 `FGCObject` 托管防 GC，模块热更/卸载自动解绑归零。
- **强类型 OOP UE Stub 生成**：[`AvidScriptReflectionGenerator`](../../Source/AvidScriptEditor/Public/Reflection/AvidScriptReflectionGenerator.h) 生成强类型 `AActor`、`UObject`、`USceneComponent` 等封装类（告别裸 `long`），配合 [`AvidScriptReflectionBridge`](../../Source/AvidScriptRuntime/Public/Reflection/AvidScriptReflectionBridge.h) 零手动 `Release()`。
- **端到端可玩 TPS 垂直切片**：[`Samples/TpsGame/TpsGameplay.cs`](../../Samples/TpsGame/TpsGameplay.cs) 与 [`AvidScript.Gameplay.PlayableTpsVerticalSlice`](../../Source/AvidScriptEditor/Private/Tests/AvidScriptTpsVerticalSliceTests.cpp) 在真实物理 `UWorld` 中跑通：`Dictionary` 武器配置、`AAvidTpsEnemy.Tick` 实机追击 AI、步枪真实物理射线命中 + `async void` 灼烧 DoT 协程持续扣血、霰弹枪致命击杀触发 UE `OnDestroyed` 回调 C# 递增 `KillCount`、C# 12 插值 HUD 日志校验、以及 `DestroyCancellationToken` 自动取消剩余灼烧协程。

### 2.3 16.5 ns 直连安全 FFI 快路径 + Data-Oriented Batch 通道
- **`ResolveObjectFast` + `FastScriptPropertySlots` + Raw C Trampoline**：
  - [`FAvidScriptObjectRegistry::ResolveObjectFast`](../../Source/AvidScriptRuntime/Public/Safety/AvidScriptObjectRegistry.h) 内联执行完整的 `{Slot, Generation}` + `bOccupied` + `IsValid(Obj)` 防野指针检查（零 `FString` 分配，销毁后悬空句柄立即 fail-closed trap）；
  - `UAvidScriptDynamicClass` 预计算 `FastScriptPropertySlots` 字节偏移表；
  - [`FAvidScriptWasmEngine`](../../Source/AvidScriptVM/Public/AvidScriptWasmEngine.h) 新增 `FAvidScriptWasmRawHostImport`（直接操作 `wasmtime_val_raw_t*`，消除 `TFunction`/`TArray` 分配），绑定 10 个标量 `[UProperty]` 访问器与 5 个寄存器直传 64-bit LWC Actor 位置导入（`actor_get_loc_x/y/z`、`actor_set_loc_xyz`、`actor_add_offset_xyz`）。
- **`UeBatch` Data-Oriented 批量通道**：单次 FFI 穿越读写最多 4,096 个 Actor 的 64-bit LWC `FVector`（逐句柄强制 `{Slot, Generation}` 安全校验）。

### 2.4 纯插件动态 `UClass` 结构热重载、Shipping AOT 打包与生命周期闭环
- **纯插件零 UE 源码魔改**：`UAvidScriptDynamicClass : UBlueprintGeneratedClass` + `FBlueprintCompileReinstancer` 实现免编 C++、免重启 Editor 的结构热更；语法或运行期 trap 原子回滚，**绝不崩 Editor**。
- **全自动工程闭环**：
  - Editor 启动自动恢复项目脚本工作区（[`FAvidScriptProjectPackager::TryAutoRestoreEditorWorkspace`](../../Source/AvidScriptEditor/Public/Workspace/AvidScriptProjectPackager.h)）；
  - `Tools -> AvidScript 2.0 -> Package AOT (.cwasm) for Shipping` 一键为 4 个平台（Win64 Universal Baseline / Win64 x86-64-v3 / Android ARM64 / iOS ARM64）产出 `manifest.json` + `.cwasm`；
  - Shipping 运行时 [`FAvidScriptPackageLoader`](../../Source/AvidScriptRuntime/Public/Runtime/AvidScriptPackageLoader.h) 在 `!WITH_EDITOR` 启动时 **1.46–2.02 ms Zero-JIT** 反序列化并恢复全部动态 `UClass`。
- **生态与 AI-Native**：Portable PDB + 标准 DAP（Release 0 开销）、WIT 多语言（C# + Rust 原地热替换）、标准 MCP 2024-11-05（8 工具）+ 回环 HTTP IPC（`127.0.0.1:19847`）+ 离线 Mock-UE 沙箱。

---

## 3. 实测性能基线（同进程 UE 5.8 公平对测，100% 真实复现，未关闭任何安全检查）

以下数据来自同一 UE 5.8 Development Editor 进程自动化实测日志（`AvidScript_Verify_6e0bd6514f.log`）。其中 `AvidScript.Benchmark.HeadToHeadVsPuertsAndNative` 在**同一 `UWorld`、同一批 1,000 个真实 `AActor`、同一 `FPlatformTime::Seconds()` 时钟**下对比 Native C++、AvidScript 2.1 与 Tencent Puerts V8：
- 对 Puerts V8 给足最优公平条件：纯整数循环使用 `Math.imul` 触发 V8 TurboFan 原生 32-bit 乘法；1,000 Actor 循环前预先缓存 JS `AActor` 引用数组（不计 `TArray::Get(i)` 开销）；同时实测**标准 UE 反射 API（`K2_GetActorLocation`/`K2_SetActorLocation`）**与**标量 `FastCall` UFUNCTION（`GetActorLocX`/`SetActorLocXYZ`/`AddActorOffsetXYZ`）**；
- AvidScript 2.1 全程保留 **100% `{Slot, Generation}` + `IsValid(Obj)` 句柄安全校验**与 WASM 沙箱边界。

| 实测场景 | Native UE C++ | **AvidScript 2.1（实测）** | Tencent Puerts V8（同进程实测） | 参考对照（AngelScript / 1.x） |
| --- | ---: | ---: | ---: | --- |
| **单 `UPROPERTY` Get+Set（50k 对 = 100k 次）** | 2.2 ns/pair (1.1 ns/op) | **33.1–33.7 ns/pair（16.5–16.8 ns/op）** | 114.5 ns/pair（57.3 ns/op） | **Avid 2.1 快于 Puerts V8 3.40×**；快于 AngelScript Editor VM（21.4 ns）约 **22%** |
| **单 Actor 64-bit LWC 位置 Get+Set（10k 对）** | 168.2 ns/pair | **195.8–200.4 ns/pair**（寄存器直传，仅高于 Native +27.6 ns） | 标准 `K2`：**1,488.2 ns/pair**<br>标量 `FastCall`：**515.6 ns/pair** | **Avid 2.1 快于 Puerts 标准 7.60×，快于 Puerts 标量 2.63×** |
| **1,000 真实 UE Actor 帧更新（Batch 通道）** | 0.180 ms (180 ns/actor) | **0.196–0.200 ms（196–200 ns/actor = 1.09×–1.13× Native）** | 标准 `K2`：**2.362 ms**<br>标量 `FastCall`：**0.557 ms** | **Avid 2.1 Batch 快于 Puerts 标准 12.02×，快于 Puerts 标量 2.83×** |
| **1,000 真实 UE Actor 帧更新（逐 Actor 直连）** | 0.180 ms (180 ns/actor) | **0.210 ms（210 ns/actor = 1.17× Native）** | 标准 `K2`：**2.362 ms**<br>标量 `FastCall`：**0.557 ms** | **无需批处理亦快于 Puerts 标准 11.24×，快于 Puerts 标量 2.65×** |
| **纯整数紧密循环（100k LCG，校验位一致）** | 0.104 ms | 0.188 ms（Cranelift 含 Epoch 检查） | **0.096 ms**（V8 TurboFan 循环展开） | 纯紧密循环 V8 领先 ~1.96×（实测如实披露） |
| **热编辑增量重载（端到端 P50 / P95）** | — | **198.12 ms / 222.18 ms**（编译 110.6 ms，含 1.5× 扩容后的完整 CoreLib） | 需 TS 编译 + V8 Reload | 1.x 缓存全命中 **6,445 ms**（仍快 **32.5×**）；AngelScript 100–300 ms |
| **4 平台 AOT 一键打包 + Zero-JIT 启动恢复** | — | 4 平台打包 **657.8 ms**；Zero-JIT 加载 **1.46–2.02 ms** | V8 需运行时解析/JIT | 解除 1.x AVX2 硬锁，全平台静态 ELF `.cwasm` |

---

## 4. 全部 16 项 UE 5.8 实机 Automation 验证清单

| # | UE 5.8 Automation 测试路径 | 覆盖能力 | 结果 |
| --- | --- | --- | --- |
| 1 | `AvidScript.Core.Hash.Sha256KnownVectors` | `AvidScriptCore` SHA-256 与标准测试向量 | PASS |
| 2 | `AvidScript.VM.WasmtimeGcAndCustomSection` | Wasmtime v45 WasmGC + Exceptions + Custom Section + AOT Serialize/Deserialize | PASS |
| 3 | `AvidScript.Runtime.Safety.ObjectRegistryGeneration` | `{Slot, Generation}` 句柄回收与悬空防野指针 | PASS |
| 4 | `AvidScript.DynamicTypes.StructuralHotReload` | 纯插件 `UAvidScriptDynamicClass` 结构热更 + `FBlueprintCompileReinstancer` + UE GC | PASS |
| 5 | `AvidScript.EndToEnd.CSharpToWasmGcStructuralHotReload` | 守护进程 C# → WasmGC → 动态 Actor → 方法体/结构热更 + 语法错误回滚 | PASS |
| 6 | `AvidScript.Reflection.AutoGenAndAiBridge` | 强类型自动 UE 反射 Stub + `FHitResult`/`FGameplayTag`/`TArray` FFI + AI Bridge | PASS |
| 7 | `AvidScript.AiBridge.HttpServerAndPieProbe` | 回环 HTTP IPC Server（`/health` + `/tool`）+ PIE 临时探针沙箱 | PASS |
| 8 | `AvidScript.Lifecycle.WorldTickAsyncAndWorkspace` | `UAvidScriptWorldSubsystem` 自动 `BeginPlay`/`Tick`/`EndPlay` + `DelaySeconds` + 脚手架 | PASS |
| 9 | `AvidScript.Debug.SourceMapBreakpointsAndCallStack` | Portable PDB 断点命中 + 多帧 C# 调用栈 + Release 零探针开销 | PASS |
| 10 | `AvidScript.ComponentModel.CSharpAndWitComputeInterop` | C# WasmGC ↔ Rust/Core-WASM WIT 跨语言调用 + 独立 WIT 模块原地热替换 | PASS |
| 11 | `AvidScript.Benchmark.FastFfiBatchLaneAndThroughput` | 热重载 P50/P95 + 100k 计算 + 1,000 Actor Batch Lane + `ProcessEvent` 实测 | PASS |
| 12 | `AvidScript.Aot.CrossArchPrecompileAndZeroJitRun` | Win64 Baseline/v3 + Android/iOS ARM64 交叉 AOT + Zero-JIT `.cwasm` 实机执行 | PASS |
| 13 | `AvidScript.Gameplay.WorldPhysicsComponentsAndDelegates` | 强类型 Stub + `SpawnActor` + Transform/Offset + 真实物理射线/球体重叠 + `OnDestroyed` 多播委托 | PASS |
| 14 | `AvidScript.Runtime.PackagingAndSub100nsFastFfi` | 4 平台 AOT 打包 + Zero-JIT 启动恢复 + 16.5 ns 直连 FFI + 销毁句柄 fail-closed trap | PASS |
| 15 | `AvidScript.Gameplay.PlayableTpsVerticalSlice` | 完整可玩 TPS 切片：追击 AI + `Dictionary`/`HashSet`/插值 + 物理射线 + 异步 DoT + `OnDestroyed` 击杀 | PASS |
| 16 | `AvidScript.Benchmark.HeadToHeadVsPuertsAndNative` | 同进程 UE 5.8 公平对测：Native C++ vs AvidScript 2.1 vs Tencent Puerts V8（4 类工作负载） | PASS |

---

## 5. 诚实的生产边界与后续演进项

AvidScript 2.1 现已具备直接开发单机/原型/中小规模真实 UE 5.8 游戏玩法的能力，且在所有 UE 引擎边界性能指标上大幅领先 Puerts V8，同时保持零引擎源码魔改与完整 WASM 沙箱安全。以下仍存在的生产边界如实标注，供后续 2.2/2.3 路线规划：

1. **纯紧密整数计算循环与 V8 TurboFan / AngelScript Shipping C++ 转译的差距**：在 100k LCG 紧密循环上，Wasmtime Cranelift（含安全 Epoch 中断检查，0.188 ms）目前慢于 V8 TurboFan（0.096 ms）；且本机未安装 Hazelight 魔改版 Unreal AngelScript 引擎分支，因此与 AngelScript Editor VM（21.4 ns）的对比引用自仓库 Phase 65.D38 历史实测数据，未同进程对比 AngelScript Shipping Static JIT C++ 转译路径。
2. **多人联机网络复制（Replication / RPC 运行时）**：编译器与 Analyzer 已支持 `[UProperty(ReplicatedUsing=...)]` 和 `[UFunction(Server/Client/NetMulticast/Reliable)]` 元数据与静态校验，但 2.x 尚未接入完整的 PushModel 网络属性复制、入站 RPC 权威校验与多进程 DS 联机压测。
3. **移动与主机真机运行**：Android ARM64 与 iOS ARM64 已在 Win64 主机完成真实交叉 AOT `.cwasm` 打包与镜像头校验，但尚未在物理 Android / iOS 真机上链接运行对应平台 Wasmtime 静态库。
4. **IDE 商店打包与高级标准库**：标准 DAP / MCP 协议服务器可直接接入 VS Code / Rider / AI 客户端，但尚未打包发布独立 `.vsix` 插件；微型 CoreLib 覆盖日常游戏逻辑（`List`/`Dictionary`/`HashSet`/`StringBuilder`/插值/`Math`/`MathF`/`Random`/async），不含完整 .NET BCL（如 `System.Text.Json`、正则、LINQ 全部扩展、反射 `System.Reflection` 或第三方 NuGet）。
