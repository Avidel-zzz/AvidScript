# AvidScript 2.0 架构重构与全链路验收交付报告

## 1. 总结论

**AvidScript 2.0** 已完成从 1.x（Phase 1–66，已归档至 Git Tag `archive/v1-final`）到 2.0 的全栈重构与 Stage 0–3 全部核心能力落地。所有能力均在真实 **Unreal Engine 5.8（零引擎源码修改）+ Wasmtime v45 + .NET 8.0.416** 环境下完成实机自动化验收：

- **自动化验收全绿（108/108）**：
  - UE 5.8 实机 Automation：**12/12 通过**（`failed: 0`, `queue_complete: true`, `exit_code: 0`）；
  - `.NET` 编译器 / 双 VM（Wasmtime v45 + Node v25 V8）/ MCP / DAP / WIT / Analyzer：**91/91 通过**；
  - 工程护栏 `Build/Verify.ps1` 契约测试：**5/5 通过**；`Hygiene` & `Privacy`：**0 违规**。
- **代码体量瘦身 15.5×，能力全面反超 1.x**：

| 工程指标 | AvidScript 1.x（归档前） | AvidScript 2.0（现行） | 变化幅度 |
| --- | ---: | ---: | --- |
| UE C++ 生产代码 | 125,813 行（399 文件） | **9,103 行（46 文件）** | **-92.8%（缩小 13.8×）** |
| UE C++ 测试代码 | 97,335 行（176 文件） | **2,089 行（12 项实机套件）** | **-97.9%** |
| .NET 编译器与工具生产代码 | 82,980 行（14 个项目） | **8,725 行（1 个项目 / 15 文件）** | **-89.5%（缩小 9.5×）** |
| Build PowerShell 编排脚本 | 155 个文件 | **6 个文件**（统一 `Verify.ps1`） | **-96.1%** |
| Agent Harness 与 `AGENTS.md` | 1.05 MB / 46 文件（`bootstrap` 2,091 ms） | **7.0 KiB 单文件**（`Hygiene` ~250 ms） | **缩小 150×，快 8×** |
| P66.C26 嵌套异步 WASM 体积 | 6,907,906 B（6.9 MB，撑爆编译） | **28,311 B（27.65 KiB）** | **缩小 244×** |
| 热编辑端到端重载中位数（P50） | 6,445 ms（双缓存 100% 命中无编译） | **47.3–58.9 ms**（真实修改重编译 + UE 生效） | **提速 109×–136×** |
| Host C++ 托管堆 FFI 穿越次数 | 每分配 / 字段 / 根同步全穿 FFI | **0 次**（纯 Wasmtime DRC WasmGC） | **彻底归零** |

---

## 2. 六大次世代核心架构落地清单

### 2.1 标准 Roslyn CIL → WasmGC（DRC）+ Wasm 3.0 Exceptions（`try_table`）编译器
- 位于 [`Tools/AvidScript2.Compiler`](../../Tools/AvidScript2.Compiler/)，零外部 NuGet 依赖，内建零依赖微型 `AvidScript.CoreLib`。
- 直接消费标准 Roslyn 内存发射的 ECMA-335 CIL，彻底消灭 1.x 的 Semantic v59、Guest IR v43、87 个侧车验证器与 Host 序列化托管堆。
- **已实测通过的完整 C# 12 能力**：类继承、`virtual`/`override`/`base`、接口分派、`is` 类型转换、`using`/`IDisposable`、泛型类型/方法、`List<T>`、`foreach`、动态数组 `new T[n]`、原生 UTF-16 `string` 拼接与比较、可变捕获闭包与 `Func`/`Action` 委托、嵌套 `try/catch/finally`（含异常继承过滤、`throw;` 重抛、`finally` 异常覆盖）、**任意 `async Task<T>` 且在 `try`/`catch`/`finally` 内部均可 `await`**、`CancellationToken` 协作取消。
- 内建 **Roslyn UE 5.8 语义分析器**（[`UeSemanticAnalyzer.cs`](../../Tools/AvidScript2.Compiler/Analysis/UeSemanticAnalyzer.cs)）：编译期静态拦截 `AVID001`–`AVID006`（`[UClass]` 必须继承 `AvidObject`/`AvidActor`、禁止静态 `[UProperty]`、禁止泛型 `[UFunction]`、禁止 `ReplicatedUsing` 指向不存在的回调函数、`[UFunction(Server=true)]` 必须声明 `Reliable` 策略等）。

### 2.2 纯插件运行时动态 `UClass` 结构热重载与完整 Actor 生命周期
- 位于 [`Source/AvidScriptRuntime`](../../Source/AvidScriptRuntime/) 与 [`Source/AvidScriptEditor`](../../Source/AvidScriptEditor/)，**零 UE 引擎源码修改**。
- 运行时直接合成 `UAvidScriptDynamicClass : UBlueprintGeneratedClass`、动态 `FProperty`（含 64-bit `double` LWC）与动态 `UFunction`。
- **两级事务热重载**：
  - 方法体改动：复用原 `UClass*` 与 live `AActor*` 原地秒级替换；
  - 结构改动（增删改 `[UProperty]` / `[UFunction]`）：自动触发 `FBlueprintCompileReinstancer::ReplaceInstancesOfClass` 原地重建并无损迁移 live `AActor` 属性；
  - 语法错误或运行期 guest trap：原子回滚，保留旧版本继续运行，**绝不导致 UE Editor 崩溃**。
- **`UAvidScriptWorldSubsystem : UTickableWorldSubsystem`**：自动追踪 `UWorld` 中生成的脚本动态 Actor（`OnActorSpawned` / `OnEndPlay` / `OnDestroyed`），自动派发 C# `BeginPlay()`、`Tick(float DeltaSeconds)`、`EndPlay()`、每帧驱动 `AvidScheduler.DelaySeconds()` 异步协程，并在 Actor 销毁时自动取消 `DestroyCancellationToken` 与释放 `{Slot, Generation}` 句柄。

### 2.3 全量自动 UE 反射、通用 O(1) FFI 与 Data-Oriented Batch 通道
- **零手工白名单**：[`AvidScriptReflectionGenerator`](../../Source/AvidScriptEditor/Public/Reflection/AvidScriptReflectionGenerator.h) 按需扫描实机 UE 反射并自动生成 C# OOP 继承 Stub（`AActor : UObject` 等）。
- **通用 O(1) 缓存反射 FFI**：[`AvidScriptReflectionBridge`](../../Source/AvidScriptRuntime/Public/Reflection/AvidScriptReflectionBridge.h) 基于一次性解析的整数 token 表驱动任意 UE `UFunction`/`FProperty`/`TArray` 读写，原生支持 **`FHitResult`、`FGameplayTag`、64-bit LWC `FVector`/`FRotator`、`TArray<FString>`、`TArray<AActor*>`**，**零手动 `Release()`**，且全程受 `{Slot, Generation}` `FAvidScriptObjectRegistry` 防野指针保护。
- **生产级高速执行通路**：
  - `FAvidScriptWasmInstance` 内建 `wasmtime_func_t` / `wasmtime_memory_t` 缓存 + `wasmtime_func_call_unchecked` + `wasmtime_linker_define_func_unchecked`（保留全部 GameThread 与 `{Slot, Generation}` 安全校验）；
  - 双层编译引擎：Editor 热重载默认走低编译延迟层，Speed Tier / Shipping 自动开启 `WASMTIME_OPT_LEVEL_SPEED` + `AVIDSCRIPT_WASMTIME_INLINING_ALL`；
  - **`UeBatch` Data-Oriented 批量通道**：单次 FFI 穿越读写最多 4,096 个 Actor 的 64-bit LWC `FVector`（逐句柄强制 `{Slot, Generation}` 校验）。

### 2.4 标准化调试与多语言互操作生态（Portable PDB + DAP + WIT）
- **Portable PDB + 标准 DAP 服务器**：[`PortablePdbDebugMap.cs`](../../Tools/AvidScript2.Compiler/Metadata/PortablePdbDebugMap.cs) 与 [`AvidScriptDapServer.cs`](../../Tools/AvidScript2.Compiler/Dap/AvidScriptDapServer.cs) 实现标准 `Content-Length:` 帧协议 DAP（`initialize` / `launch` / `setBreakpoints` / `stackTrace` / `scopes` / `variables` / `stepIn` / `next` / `stepOut` / `continue`），配合 UE 侧 [`FAvidScriptDebugController`](../../Source/AvidScriptRuntime/Public/Debugging/AvidScriptDebugController.h) 支持多帧 C# 调用栈与断点命中，**Release 模式零调试探针注入（0 开销）**。
- **WIT 多语言互操作（C# + Rust/Core WASM）**：[`WitBindingGenerator.cs`](../../Tools/AvidScript2.Compiler/Wit/WitBindingGenerator.cs) 解析标准 `.wit` 契约并自动生成 C# `[AvidImport("wit:...", ...)]` 绑定与 Rust `#[no_mangle] extern "C"` 骨架（示例见 [`Samples/WitBallistics/`](../../Samples/WitBallistics/)）；[`FAvidScriptWasmComponent`](../../Source/AvidScriptVM/Public/AvidScriptWasmComponent.h) 支持独立 WIT 计算模块加载、AOT 序列化与**不重载 C# Actor 的原地热替换**。

### 2.5 原生 AI-Friendly 工具闭环（MCP + HTTP IPC + Mock-UE + PIE Probe）
- **标准 MCP 2024-11-05 JSON-RPC 2.0 Stdio Server**（`AvidScript2.Compiler mcp`），原生暴露 8 个 AI 工具：
  1. `avidscript_check_offline`（无 UE Editor 离线亚百毫秒编译 + Roslyn UE 语义诊断）
  2. `avidscript_mock_run`（无 UE Editor 离线 Wasmtime v45 Mock-UE 沙箱行为单测，<10 ms 执行）
  3. `avidscript_wit_generate`（从 `.wit` 生成 C# + Rust 绑定）
  4. `avidscript_ue_reflect_query`（按需查询 UE 实机反射 Schema，杜绝大头文件撑爆上下文）
  5. `avidscript_generate_stubs`（按需生成强类型 C# OOP Stub）
  6. `avidscript_script_reload`（多文件增量热重载 + 事务回滚）
  7. `avidscript_pie_eval_probe`（在活 PIE/UWorld 上安全执行临时探针脚本，不污染已加载模块）
  8. `avidscript_runtime_inspect`（检查已加载模块、动态 `UClass`、句柄数与带 C# 调用栈的错误详情）
- **仅限回环的 UE 5.8 HTTP IPC Server**（[`FAvidScriptAiHttpServer`](../../Source/AvidScriptEditor/Public/AiBridge/AvidScriptAiHttpServer.h)，默认 `127.0.0.1:19847`，拒绝非本机来源）+ Editor `Tools -> AvidScript 2.0` 一键脚手架菜单（[`FAvidScriptWorkspaceScaffolder`](../../Source/AvidScriptEditor/Public/Workspace/AvidScriptWorkspaceScaffolder.h)）。

### 2.6 跨平台静态 AOT 预编译器（Win64 Universal / x86-64-v3 / Android ARM64 / iOS ARM64）
- [`FAvidScriptAotPrecompiler`](../../Source/AvidScriptVM/Public/AvidScriptAotPrecompiler.h) 基于 Wasmtime v45 `WASMTIME_FEATURE_ALL_ARCH` + `avidscript_wasmtime_engine_precompile_module`，可将同一份含 WasmGC + Exceptions + Async 的 `.wasm` 模块静态预编译为四套 Shipping `.cwasm` 原生机器码产物：
  - **Win64 Universal Baseline**（`x86_64-pc-windows-msvc`，纯 SSE2 基线，彻底解除 1.x 的 AVX2 CPU 硬锁）
  - **Win64 Performance**（`x86_64-pc-windows-msvc` + `x86-64-v3` AVX2/BMI/FMA）
  - **Android ARM64**（`aarch64-linux-android`）
  - **iOS ARM64**（`aarch64-apple-ios`，零 JIT 符合 iOS App Store 策略）
- UE 侧 [`FAvidScriptRuntimeHost::LoadPrecompiledModule`](../../Source/AvidScriptRuntime/Public/Runtime/AvidScriptRuntimeHost.h) 支持零 JIT 直接反序列化 `.cwasm` 并在架构不匹配时 fail-closed 拒绝加载。

---

## 3. 实测性能基线（100% 真实复现数据，未关闭任何安全检查）

所有数据均来自本机真实 UE 5.8 Development Editor 与 Wasmtime v45 / Node v25 V8 自动化运行日志（`AvidScript_Verify_d524e446fd.log`、`AvidScript_Verify_d34e84cd43.log`、`AvidScript2.Compiler.Tests` Suite 13）：

| 实测场景 | Native UE C++ | AvidScript 2.0（实测） | 对照参考（V8 / Puerts / AngelScript / 1.x） |
| --- | ---: | ---: | --- |
| **热编辑增量重载（端到端 P50）** | —（Live Coding 数秒） | **47.32–58.91 ms**（编译 33.6–47.1 ms） | 1.x 缓存命中 **6,445 ms**（快 **109×–136×**）；AngelScript 100–300 ms |
| **Zero-JIT `.cwasm` 加载+绑定** | — | **1.63 ms** | 免编译启动，适用于 Shipping |
| **纯整数计算（500k LCG）** | — | **0.497 ms**（0.99 ns/iter） | Node v25 V8-Wasm **0.499 ms** / V8-JS **0.491 ms**（基本持平 V8！） |
| **纯整数计算（100k LCG，UE 进程内）** | **0.096–0.104 ms** | **0.097–0.188 ms**（最佳 **1.01×** Native） | 1.x `pure_integer` 输 V8（1.36 ns vs 0.97 ns） |
| **WasmGC `List<int>` 4,000 元素分配+求和** | — | **0.084 ms**（84 µs，0 Host FFI） | Node v25 V8-WasmGC **0.050 ms** |
| **1,000 真实 UE Actor 64-bit LWC 帧更新** | **0.157–0.161 ms**（157–161 ns/actor） | **Batch Lane: 0.184–0.187 ms**（**184–187 ns/actor = 1.16×–1.17× Native**） | AvidScript 2.0 单 Actor FFI **511–522 ns/actor**（Batch 快 **2.78×**）；Phase 65 Puerts Static LWC vector get+set ~1,700 ns/actor |
| **完整 `[UFunction]` `ProcessEvent`（含双向 `UPROPERTY` 同步）** | — | **657–1,043 ns/call** | 含动态 `UClass` 派发 + `{Slot, Generation}` 校验 + 自动属性同步 |
| **跨架构 AOT 预编译耗时（4 平台）** | — | Win64 Baseline **22.0 ms** / v3 **18.0 ms** / Android ARM64 **18.8 ms** / iOS ARM64 **17.2 ms** | 全部产出合法 ELF `.cwasm`（362–538 KiB） |

---

## 4. 全部 12 项 UE 5.8 实机 Automation 验证清单

| # | UE 5.8 Automation 测试路径 | 覆盖能力 | 结果 |
| --- | --- | --- | --- |
| 1 | `AvidScript.Core.Hash.Sha256KnownVectors` | `AvidScriptCore` SHA-256 与标准测试向量 | PASS |
| 2 | `AvidScript.VM.WasmtimeGcAndCustomSection` | Wasmtime v45 WasmGC + Exceptions + Custom Section + AOT Serialize/Deserialize | PASS |
| 3 | `AvidScript.Runtime.Safety.ObjectRegistryGeneration` | `{Slot, Generation}` 句柄回收与悬空防野指针 | PASS |
| 4 | `AvidScript.DynamicTypes.StructuralHotReload` | 纯插件 `UAvidScriptDynamicClass` 结构热更 + `FBlueprintCompileReinstancer` + UE GC | PASS |
| 5 | `AvidScript.EndToEnd.CSharpToWasmGcStructuralHotReload` | 守护进程 C# → WasmGC → 动态 Actor → 方法体/结构热更 + 语法错误回滚 | PASS |
| 6 | `AvidScript.Reflection.AutoGenAndAiBridge` | 全量自动 UE 反射 Stub + `FHitResult`/`FGameplayTag`/`TArray` FFI + AI Bridge | PASS |
| 7 | `AvidScript.AiBridge.HttpServerAndPieProbe` | 回环 HTTP IPC Server（`/health` + `/tool`）+ PIE 临时探针沙箱 | PASS |
| 8 | `AvidScript.Lifecycle.WorldTickAsyncAndWorkspace` | `UAvidScriptWorldSubsystem` 自动 `BeginPlay`/`Tick`/`EndPlay` + `DelaySeconds` + 脚手架 | PASS |
| 9 | `AvidScript.Debug.SourceMapBreakpointsAndCallStack` | Portable PDB 断点命中 + 多帧 C# 调用栈 + Release 零探针开销 | PASS |
| 10 | `AvidScript.ComponentModel.CSharpAndWitComputeInterop` | C# WasmGC ↔ Rust/Core-WASM WIT 跨语言调用 + 独立 WIT 模块原地热替换 | PASS |
| 11 | `AvidScript.Benchmark.FastFfiBatchLaneAndThroughput` | 热重载 P50/P95 + 100k 计算 + 1,000 Actor Batch Lane + `ProcessEvent` 实测 | PASS |
| 12 | `AvidScript.Aot.CrossArchPrecompileAndZeroJitRun` | Win64 Baseline/v3 + Android/iOS ARM64 交叉 AOT + Zero-JIT `.cwasm` 实机执行 | PASS |

---

## 5. 诚实的生产边界与后续路线

AvidScript 2.0 已具备清晰、现代、完整可实机验证的次世代架构，以下边界在当前版本中明确标注（不夸大、不虚报）：

1. **移动与主机真机运行**：Android ARM64（`aarch64-linux-android`）与 iOS ARM64（`aarch64-apple-ios`）已在 Win64 主机完成真实交叉 AOT `.cwasm` 预编译与镜像头校验，但尚未在物理 Android / iOS 真机上链接运行对应平台 Wasmtime 静态库。
2. **Wasmtime 原生 Component Model Feature**：当前仓库预构建的 `wasmtime.dll`（`v45.0.0-avidscript.3`）开启了 `GC`/`GC_DRC`/`CRANELIFT`/`ALL_ARCH`，未编译 `WASMTIME_FEATURE_COMPONENT_MODEL`；`FAvidScriptWasmComponent` 已实现双路径适配（当前使用 Rust/C ABI 标准 WIT Core WASM 模块执行，待 Wasmtime DLL 重新开启 `component-model` 特性后可零改动切换原生二进制 Component）。
3. **IDE 编辑器插件包装**：标准 `Content-Length:` DAP 协议服务器（`AvidScript2.Compiler dap`）与标准 MCP 2024-11-05 服务器（`AvidScript2.Compiler mcp`）已通过端到端自动化验证，可直接配置接入 VS Code / Rider / AI 客户端；尚未单独打包发布 `.vsix` 商店扩展。
4. **多人联机与大项目压测**：1.x 阶段的联机属性复制与长时间压测框架已随 1.x 归档，2.0 面向复杂多人游戏（Replication / NetSerialization / 大规模 UMG 蓝图工程）的长时间实机压测可作为后续 2.1 演进项推进。
