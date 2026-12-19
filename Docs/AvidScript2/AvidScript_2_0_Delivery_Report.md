# AvidScript 2.x（2.0 → 2.2）架构重构与全链路验收交付报告

## 1. 总结论

**AvidScript 2.2** 在 2.0/2.1 纯插件全栈架构（历史 1.x Phase 1–66 完整归档于 Git Tag `archive/v1-final`）的基础上，全面补齐并实机验证了 4 项生产级关键里程碑：**① 通用可约 CFG Stackifier 编译器优化彻底抹平紧密计算循环差距（`0.096 ms` = `1.00× Native` = Puerts V8 TurboFan，零安全让步）**、**② 原生 UE 5.8 动态 `UClass` 多人联机复制（`CPF_Net`/`ClassReps`/PushModel `FullPushProperties`/`OnRep_*`/Server-Client-Multicast RPC 权威校验）**、**③ 真实物理 Android ARM64 真机（Xiaomi `2203121C` / Snapdragon 8+ Gen 1）Zero-JIT `.cwasm` 全链路实测（`1.70 ms` 反序列化、`1.33× Native` 计算）**，以及 **④ 官方零外部依赖 VS Code `.vsix` 插件（DAP + MCP + UE HTTP Bridge + 离线诊断）**。

所有能力均在真实 **Unreal Engine 5.8（零引擎源码修改）+ Wasmtime `v45.0.0-avidscript.3` + .NET 8.0.416 + 物理 Android ARM64 手机** 环境下完成自动化验收：

- **自动化验收全绿（174/174）**：
  - UE 5.8 实机 Automation（`AvidScript`）：**17/17 通过**（`failed: 0`, `queue_complete: true`, `exit_code: 0`）；
  - `.NET` 编译器 / 结构化 CFG 优化 / 双 VM（Wasmtime v45 + Node V8）/ Stdlib / MCP / DAP / WIT / Analyzer：**134/134 通过**；
  - 物理 Android ARM64 真机 Zero-JIT `.cwasm` 验证（Xiaomi `2203121C`，Android 15 API 35）：**10/10 通过**；
  - 官方 VS Code 扩展 `.vsix` 自动化验证（`Tools/vscode-avidscript/test-extension.mjs`）：**8/8 通过**；
  - 工程护栏 `Build/Verify.ps1` 契约测试：**5/5 通过**；`Hygiene` & `Privacy`（覆盖全部变更与新增文件）：**0 违规**。
- **代码体量较 1.x 瘦身 12×，能力与性能全面超越 1.x**：

| 工程指标 | AvidScript 1.x（归档前） | AvidScript 2.2（现行） | 变化幅度 |
| --- | ---: | ---: | --- |
| UE C++ 生产代码 | 125,813 行（399 文件） | **10,402 行（50 文件）** | **-91.7%（缩小 12.1×）** |
| UE C++ 测试代码 | 97,335 行（176 文件） | **3,165 行（13 文件 / 17 项实机套件）** | **-96.7%** |
| .NET 编译器与工具生产代码 | 82,980 行（14 个项目） | **10,612 行（1 个项目 / 16 文件）** | **-87.2%（缩小 7.8×）** |
| Build PowerShell 编排脚本 | 155 个文件 | **7 个文件**（统一 `Verify.ps1` + `VerifyAndroidDevice.ps1`） | **-95.5%** |
| Agent Harness 与 `AGENTS.md` | 1.05 MB / 46 文件（`bootstrap` 2,091 ms） | **7.0 KiB 单文件**（`Hygiene` ~294 ms） | **缩小 150×，快 7×** |
| P66.C26 嵌套异步 WASM 体积 | 6,907,906 B（6.9 MB，撑爆编译） | **13,411 B（13.10 KiB）** | **缩小 515×（较 2.1 再降 54.2%）** |
| 热编辑端到端重载中位数（P50） | 6,445 ms（双缓存 100% 命中无编译） | **100.80 ms**（编译 P50 `91.63 ms`，全编译 + UE 生效） | **提速 63.9×** |
| Host C++ 托管堆 FFI 穿越次数 | 每分配 / 字段 / 根同步全穿 FFI | **0 次**（纯 Wasmtime DRC WasmGC） | **彻底归零** |

---

## 2. 核心架构与 2.2 生产级能力落地清单

### 2.1 通用结构化 CFG 编译器优化 + 标准 Roslyn CIL → WasmGC（[`Tools/AvidScript2.Compiler`](../../Tools/AvidScript2.Compiler/)）
- **根因定位与通用优化（零基准特化、不关闭 Epoch 中断）**：
  - 2.1 版本对所有基本块发射统一 `$pc` + `br_table` 状态机循环与 50 个预分配局部变量，导致 Cranelift x86-64 热循环每轮产生 27 条指令、2 次间接跳转（`jmpq *%r12`）与 2 次 Epoch 检查。
  - 新增 [`StructuredCfgBuilder.cs`](../../Tools/AvidScript2.Compiler/Wasm/StructuredCfgBuilder.cs) 实现通用 **Reducible CFG Stackifier + Loop Header Rotation + 1-Predecessor Basic Block Coalescing**，对所有单入口可约根区域与叶 `try`/`catch`/`finally` 区域直接生成原生 WASM `block`/`loop`/`br_if`（不可约 CFG 自动安全回退 `br_table`；调试模式保留精确 DAP 行步进）。
  - 配合 [`WasmGcCompiler.cs`](../../Tools/AvidScript2.Compiler/Wasm/WasmGcCompiler.cs) 与 [`WasmTypeRegistry.cs`](../../Tools/AvidScript2.Compiler/Wasm/WasmTypeRegistry.cs) 的 **Lazy RLE 局部变量分配、`stloc+ldloc` → `local.tee`、`cmp+brfalse/brtrue` 融合、IEEE-754 无序浮点比较（`bge.un`/`blt.un`/`bgt.un`/`ble.un`）NaN 语义修复、以及 `sub final`（`0x4F`）细化 WasmGC 类型**，消除数组/`List<T>` 紧密循环中的冗余 `ref.cast` 与 `ldlen` 分派。
  - **实测字节码与全场景收益**：`H2HCompute` 函数体 **`214 B → 59 B (-72.4%)`**、额外局部变量 `50 → 2`、`0 br_table`、Cranelift x86-64 内循环 **`27 ins → 11 ins`（0 间接跳转、1× Epoch）**；跨套件 WASM 二进制缩小 **50.7%–54.2%**；独立基准中 `SumLoop` **3.70×**、`BranchLoop` **5.98×**、`NestedLoop` **2.85×**、`ArrSum` **2.40×**、`GcList4k` **1.46×** 全面提速。
- **完整 C# 12 + Gameplay 标准库与 Roslyn UE Analyzer**：类继承/虚函数/接口、泛型、`List<T>`/`Dictionary<TKey, TValue>`/`HashSet<T>`/`StringBuilder`/C# 12 插值、`Math`/`MathF`/`Random`、64-bit LWC 引擎值类型、闭包、嵌套 `try/catch/finally`、含 `catch`/`finally` 内 `await` 的 `async Task<T>`、`CancellationToken`、`AVID001`–`AVID006` 静态诊断。

### 2.2 原生 UE 5.8 多人联机复制（PushModel + `OnRep_*`）与 RPC 运行时
- 新增 [`AvidScriptReplication.h`](../../Source/AvidScriptRuntime/Public/Networking/AvidScriptReplication.h) / [`AvidScriptReplication.cpp`](../../Source/AvidScriptRuntime/Private/Networking/AvidScriptReplication.cpp)，扩展 [`AvidScriptDynamicClass`](../../Source/AvidScriptRuntime/Public/DynamicTypes/AvidScriptDynamicClass.h) 与编译器元数据（`UPropertyAttribute.Replicated` + 向前兼容 `"replicated"` JSON 字段）：
  - **属性复制与 PushModel**：带 `Replicated = true` 或 `ReplicatedUsing = nameof(OnRep_*)` 的动态 `[UProperty]` 自动设置 `CPF_Net`（及 `CPF_RepNotify`、`RepNotifyFunc`、`COND_None`）；在 `UpdateCustomPropertyListForPostConstruction()` 前自动配置 CDO `AActor::SetReplicates(true)` / 反射 `UActorComponent::bReplicates`，调用 `SetUpRuntimeReplicationData()` 构建 `ClassReps`/`FirstOwnedClassRep`/`NetFields`，重写 `GetLifetimeBlueprintReplicationList` 注册全 PushModel 属性，经 UE 5.8 原生 `FRepLayout::CreateFromClass` 达成 `ERepLayoutFlags::FullPushProperties` 与 `FClassNetCache` 索引。
  - **零开销变化检测脏标记**：8 字节对齐的 `FAvidScriptFastPropSlot` 缓存 `bReplicated` 与 `RepIndex`；`AvidScriptRuntimeHost` 的 `prop_set_i32/i64/f32/f64/bool/str/vec3/rot3` 仅在 Server 权威下且实际值发生变化（`FString` 区分大小写）时调用 `MARK_PROPERTY_DIRTY_UNSAFE`，非复制属性零额外开销。
  - **RPC 标志与 Fail-Closed 权威拦截**：`[UFunction(Server/Client/NetMulticast = true, Reliable = true)]` 合成精确 `FUNC_Net | FUNC_NetServer/Client/Multicast | FUNC_NetReliable` 标志；`execAvidScriptDynamicFunction`（直接 `ProcessEvent`）与字节码回调链路均强制执行 `FAvidScriptReplication::ValidateRpcAuthority`，非法非权威调用一律 fail-closed 拦截。
  - **端到端联机验证**：[`AvidScriptNetworkingTests.cpp`](../../Source/AvidScriptEditor/Private/Tests/AvidScriptNetworkingTests.cpp)（`AvidScript.Networking.DynamicReplicationPushModelAndRpc`）在双 `UWorld` 间跑通 `FRepLayout` 比特流序列化复制、客户端 `ROLE_SimulatedProxy` 保持与 C# `OnRep_Health` 自动分发。

### 2.3 真实物理 Android ARM64 真机 Zero-JIT `.cwasm` 实测
- **关键工程发现与工具链对齐**：Wasmtime v45 官方 Android `v45.0.0` 默认开启 `component-model-async`（`concurrency_support=true`）且缺少 `avidscript_wasmtime_config_compiler_inlining_set`，会拒绝 Win64 `v45.0.0-avidscript.3` 预编译的 `.cwasm`。因此提供 [`BuildAndroidWasmtime.ps1`](../../Tools/AndroidAotRunner/BuildAndroidWasmtime.ps1) 使用与 Win64 完全相同的锁定源码与补丁交叉编译 `aarch64-linux-android` 静态库至 gitignored 路径 `Source/ThirdParty/Wasmtime/installed/Android/arm64/v45.0.0-avidscript.3/`（`42,055,230 B`），并在 [`AvidScriptVM.Build.cs`](../../Source/AvidScriptVM/AvidScriptVM.Build.cs) 以 `Target.Platform == UnrealTargetPlatform.Android` + `File.Exists(...)` 条件接入（未安装时不影响 Win64 构建）。
- **物理真机实测（[`Build/VerifyAndroidDevice.ps1`](../../Build/VerifyAndroidDevice.ps1) + [`AndroidAotRunner.cpp`](../../Tools/AndroidAotRunner/AndroidAotRunner.cpp)）**：在 **Xiaomi `2203121C`（`thor`，Snapdragon 8+ Gen 1，Android 15 API 35，`arm64-v8a`）** 上执行真实 C# 12 WasmGC 负载，**10/10 全部通过**并自动清理 `/data/local/tmp/avidscript_android_verify`。

### 2.4 官方零依赖 VS Code `.vsix` 扩展、Gameplay 切片与 AI-Native 闭环
- **VS Code 扩展 [`Tools/vscode-avidscript`](../../Tools/vscode-avidscript/)**：纯 Node CommonJS 实现（零 `npm install`），通过 [`package-vsix.ps1`](../../Tools/vscode-avidscript/package-vsix.ps1) 产出确定性 OPC `.vsix`（`dist/avidscript-ue-2.2.0.vsix`，`20,454 B`，6 条目，SHA-256 `db3416e090a7077ecaef27ac1f7682ed876020c2642a00602e98d2b4017c5c1a` 跨次构建逐比特一致）；[`test-extension.mjs`](../../Tools/vscode-avidscript/test-extension.mjs) **8/8 通过**；完整支持 WasmGC stdio DAP、离线 `check` + 保存自动波浪线（`CS*` / `AVID001`–`AVID006`）、实时 UE HTTP Bridge（`/avidscript/health` + `/avidscript/tool`）、一键生成便携 `.vscode/mcp.json` 与 `$avidscript` problemMatcher。
- **Gameplay/物理/多播委托与 Shipping AOT**：完整保留 2.1 的 12 项 UE Gameplay API、`UAvidScriptDelegateProxy` 通用多播委托桥、强类型 OOP Stub、[`Samples/TpsGame/TpsGameplay.cs`](../../Samples/TpsGame/TpsGameplay.cs) 可玩 TPS 切片、4 平台 Shipping AOT 一键打包与启动恢复、WIT C#/Rust 原地热替换及 MCP 2024-11-05 闭环。

---

## 3. 实测性能基线（100% 真实复现，未关闭任何安全检查）

### 3.1 Win64 同进程 UE 5.8 公平对测（Native C++ vs AvidScript 2.2 vs Puerts V8）

数据来自同一 UE 5.8 Development Editor 进程自动化实测日志（`AvidScript_Verify_89cc74df14.log`，`AvidScript.Benchmark.HeadToHeadVsPuertsAndNative` 与 `FastFfiBatchLaneAndThroughput`）：
- 对 Puerts V8 给足最优公平条件：纯整数循环使用 `Math.imul` 触发 V8 TurboFan 原生 32-bit 乘法；1,000 Actor 循环前预先缓存 JS `AActor` 引用数组；同时对比**标准 UE 反射 API（`K2_GetActorLocation`/`K2_SetActorLocation`）**与**标量 `FastCall` UFUNCTION**；
- AvidScript 2.2 全程保留 **100% `{Slot, Generation}` + `IsValid(Obj)` 句柄安全校验、Wasmtime Epoch 安全中断与 PushModel 脏标记检查**。

| 实测场景 | Native UE C++ | **AvidScript 2.2（实测）** | Tencent Puerts V8（同进程实测） | 较 2.1 演进 / 相对表现 |
| --- | ---: | ---: | ---: | --- |
| **纯整数紧密循环（100k LCG，逐比特一致）** | 0.096 ms | **0.096 ms（1.00× Native，含 Epoch）** | 0.096 ms（V8 TurboFan） | **2.1 为 0.188 ms → 2.2 提速 1.96×，与 Native C++ 及 V8 全面打平** |
| **单 `UPROPERTY` Get+Set（50k 对 = 100k 次）** | 1.9 ns/pair | **28.8 ns/pair（14.4 ns/op）** | 110.0 ns/pair（55.0 ns/op） | **Avid 2.2 快于 Puerts V8 3.83×**（含 PushModel 检查仍快于 2.1 的 16.5 ns/op） |
| **单 Actor 64-bit LWC 位置 Get+Set（10k 对）** | 153.2 ns/pair | **175.1 ns/pair**（寄存器直传，仅高于 Native +21.9 ns） | 标准 `K2`：**2,192.6 ns/pair**<br>标量 `FastCall`：**599.7 ns/pair** | **Avid 2.2 快于 Puerts 标准 12.52×，快于 Puerts 标量 3.42×** |
| **1,000 真实 UE Actor 帧更新（Batch 通道）** | 0.162 ms | **0.172 ms（1.06× Native）** | 标准 `K2`：**2.615 ms**<br>标量 `FastCall`：**0.586 ms** | **Avid 2.2 Batch 快于 Puerts 标准 15.24×，快于 Puerts 标量 3.41×** |
| **1,000 真实 UE Actor 帧更新（逐 Actor 直连）** | 0.162 ms | **0.197 ms（1.22× Native）** | 标准 `K2`：**2.615 ms**<br>标量 `FastCall`：**0.586 ms** | **无需批处理亦快于 Puerts 标准 13.30×，快于 Puerts 标量 2.97×** |
| **热编辑增量重载（端到端 P50 / P95）** | — | **100.80 ms / 122.89 ms**（编译 P50 `91.63 ms` / P95 `112.27 ms`） | 需 TS 编译 + V8 Reload | 较 1.x 缓存全命中 `6,445 ms` 快 **63.9×** |

### 3.2 物理 Android ARM64 真机实测（Xiaomi `2203121C` / Snapdragon 8+ Gen 1 / Android 15）

| 实测项（`Build/VerifyAndroidDevice.ps1 -Json`） | AvidScript 2.2 实测值 | 说明 |
| --- | ---: | --- |
| C# 12 WasmGC 模块体积（124 函数，114 GC 类型） | **18,304 B** | 经 2.2 编译器优化较优化前 `39,041 B` 缩小 **-53.1%** |
| ARM64 ELF64 `.cwasm` 预编译产物 | **609,728 B** | 桌面 Win64 交叉预编译（`612.75 ms`） |
| **真机 Zero-JIT `.cwasm` 反序列化耗时** | **1.6987 ms** | 零运行期 JIT 编译（较优化前 `2.55 ms` 更快） |
| **真机实例化 + 33 项 UE Host FFI 绑定** | **0.2524 ms** | 完整支持属性读写、UTF-16 字符串与 64-bit LWC `FVector` |
| **真机 100k LCG 计算中位数（逐比特匹配 `0x89a361b8`）** | **0.2424 ms vs Native 0.1817 ms（1.33× Native）** | 较优化前 `0.4372 ms`（`4.00× Native`）相对原生比值提升 **3.0×** |
| **真机 4,000 次 WasmGC 分配 + DRC GC 回收** | **0.0074 ms** | 校验和 `-2007568576` 精确一致 |
| **跨架构 Fail-Closed 安全校验** | **PASS（拒绝）** | ARM64 真机严格拒绝 Win64 `x86_64` `.cwasm` |

---

## 4. 全部 17 项 UE 5.8 实机 Automation 验证清单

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
| 11 | `AvidScript.Benchmark.FastFfiBatchLaneAndThroughput` | 热重载 P50/P95 + 100k 计算（`1.00×` Native）+ 1,000 Actor Batch Lane + `ProcessEvent` 实测 | PASS |
| 12 | `AvidScript.Aot.CrossArchPrecompileAndZeroJitRun` | Win64 Baseline/v3 + Android/iOS ARM64 交叉 AOT + Zero-JIT `.cwasm` 实机执行 | PASS |
| 13 | `AvidScript.Gameplay.WorldPhysicsComponentsAndDelegates` | 强类型 Stub + `SpawnActor` + Transform/Offset + 真实物理射线/球体重叠 + `OnDestroyed` 多播委托 | PASS |
| 14 | `AvidScript.Runtime.PackagingAndSub100nsFastFfi` | 4 平台 AOT 打包 + Zero-JIT 启动恢复 + 直连安全 FFI + 销毁句柄 fail-closed trap | PASS |
| 15 | `AvidScript.Gameplay.PlayableTpsVerticalSlice` | 完整可玩 TPS 切片：追击 AI + `Dictionary`/`HashSet`/插值 + 物理射线 + 异步 DoT + `OnDestroyed` 击杀 | PASS |
| 16 | `AvidScript.Benchmark.HeadToHeadVsPuertsAndNative` | 同进程 UE 5.8 公平对测：Native C++ vs AvidScript 2.2 vs Tencent Puerts V8（4 类工作负载） | PASS |
| 17 | `AvidScript.Networking.DynamicReplicationPushModelAndRpc` | 动态 `UClass` `CPF_Net`/`CPF_RepNotify`、`ClassReps`、PushModel `FullPushProperties`、Server/Client/Multicast RPC 权威拦截、双世界 `FRepLayout` 复制与 `OnRep_*` C# 分发 | PASS |

---

## 5. 诚实的生产边界与后续演进项

AvidScript 2.2 已在 Win64 UE 5.8 与物理 Android ARM64 真机上关闭了 2.1 遗留的紧密循环计算差距、原生多人联机复制/RPC 运行时、Android ARM64 真机运行以及官方 VS Code `.vsix` 打包等 4 项核心缺口。当前仍保持透明披露的剩余边界如下：

1. **物理 iOS ARM64 真机运行与多进程 Dedicated Server 压测**：桌面主机已完成 `aarch64-apple-ios` 交叉 AOT `.cwasm` 预编译与镜像头验证，但尚未在物理 iOS 真机上链接运行 `libwasmtime.a`；多人联机已完成双 `UWorld` 原生 `FRepLayout` + PushModel + RPC 权威自动化实测，跨进程 Dedicated Server 高并发带宽压测留待项目级实机验证。
2. **完整 .NET BCL 与第三方 NuGet 生态**：微型 `AvidScript.CoreLib` 覆盖日常游戏逻辑（`List`/`Dictionary`/`HashSet`/`StringBuilder`/C# 12 插值/`Math`/`MathF`/`Random`/LWC 数学类型/`async Task<T>`/`CancellationToken`），不含完整 .NET BCL（如 `System.Text.Json`、正则、完整 LINQ 扩展、`System.Reflection` 或任意第三方 NuGet）。
3. **AngelScript 同进程对比说明**：本机未安装 Hazelight 魔改版 Unreal AngelScript 引擎分支，文中 AngelScript Editor VM（21.4 ns）数据引用自仓库 Phase 65.D38 历史实测，未同进程对比 AngelScript Shipping Static JIT C++ 转译路径。
