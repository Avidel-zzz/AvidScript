# AvidScript 2.1

![Unreal Engine 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8-313131?logo=unrealengine&logoColor=white)
![C# 12 → WasmGC](https://img.shields.io/badge/C%23%2012-%E2%86%92%20WasmGC-512BD4?logo=csharp&logoColor=white)
![Win64 + Cross-AOT](https://img.shields.io/badge/platform-Win64%20%7C%20Android%2FiOS%20Cross--AOT-0078D4?logo=windows&logoColor=white)
[![MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

**AvidScript 2.1** 是面向 Unreal Engine 5.8 的**纯插件（零引擎源码修改）、标准 C# 12 → WasmGC + Wasm 3.0 Exceptions、16.5 ns 直连安全 FFI、运行时动态 `UClass` 结构热重载、完整 UE Gameplay/物理/多播委托桥接、多语言 WIT 互操作、且原生面向 AI 友好（MCP / Mock-UE / PIE Probe / 沙箱永不崩 Editor）**的次世代脚本框架。

> **当前状态：AvidScript 2.1 已完成真实可玩 TPS 玩法垂直切片与同进程 UE 5.8 对标 Tencent Puerts V8 真机实测，全量自动化验收 118/118 全绿（16/16 UE 5.8 实机 Automation + 97/97 双 VM 编译器/DAP/MCP/WIT/Analyzer 测试 + 5/5 工程护栏契约测试）。**
> 完整交付与同进程对测报告见 [AvidScript 2.x 架构重构与全链路验收交付报告](Docs/AvidScript2/AvidScript_2_0_Delivery_Report.md)；架构设计见 [RFC-001](Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md)；历史 1.x 代码（Phase 1–66）完整归档于 Git Tag `archive/v1-final`。

---

## 同进程 UE 5.8 实测对比（Native C++ vs AvidScript 2.1 vs Puerts V8）

所有数据来自同一 UE 5.8 进程、同一 `UWorld`、同一批 1,000 个真实 `AActor` 与同一 `FPlatformTime::Seconds()` 时钟的自动化实测（`AvidScript.Benchmark.HeadToHeadVsPuertsAndNative`；AvidScript 2.1 **全程保留 100% `{Slot, Generation}` 防野指针安全检查**）：

| 实测场景 | Native UE C++ | **AvidScript 2.1（实测）** | Tencent Puerts V8（同进程实测） | AvidScript 2.1 相对表现 |
| --- | ---: | ---: | ---: | --- |
| **单 `UPROPERTY` Get/Set（10 万次）** | 1.1 ns/op | **16.5–16.8 ns/op**（33.1–33.7 ns/pair） | 57.3 ns/op（114.5 ns/pair） | **快于 Puerts V8 3.40×**（快于 AngelScript Editor VM 21.4 ns 约 22%） |
| **单 Actor 64-bit LWC 位置 Get+Set** | 168.2 ns/pair | **195.8 ns/pair**（寄存器直传） | 标准 `K2`：1,488.2 ns / 标量 `FastCall`：515.6 ns | **快于 Puerts 标准 7.60×，快于 Puerts 标量 2.63×** |
| **1,000 真实 Actor 帧更新（Batch 通道）** | 0.180 ms | **0.196 ms（1.09× Native）** | 标准 `K2`：2.362 ms / 标量 `FastCall`：0.557 ms | **快于 Puerts 标准 12.02×，快于 Puerts 标量 2.83×** |
| **1,000 真实 Actor 帧更新（逐 Actor 直连）** | 0.180 ms | **0.210 ms（1.17× Native）** | 标准 `K2`：2.362 ms / 标量 `FastCall`：0.557 ms | **无需批处理亦快于 Puerts 标准 11.24×** |
| **纯整数紧密循环（10 万次 LCG）** | 0.104 ms | 0.188 ms（Cranelift 含 Epoch 检查） | **0.096 ms**（V8 TurboFan 循环展开） | 纯紧密循环 V8 领先 ~1.96×（实测如实披露） |

---

## 核心特性（全部经 UE 5.8 实机验证）

1. **标准 Roslyn CIL → WasmGC（DRC）+ Wasm 3.0 Exceptions + Gameplay 级标准库（[`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/)）**
   - 直接消费标准 Roslyn 内存发射的 ECMA-335 CIL + 零外部依赖微型 `AvidScript.CoreLib`，完整支持标准 C# 12 OOP 继承/虚函数/接口、泛型、`List<T>`、`Dictionary<TKey, TValue>`、`HashSet<T>`、`StringBuilder`、**原生 C# 12 字符串插值 `$"HP={hp:F1}"`**、硬件单指令 WASM `Math`/`MathF`、`Random`、64-bit LWC `FVector`/`FRotator`/`FQuat`/`FTransform`/`FLinearColor`、闭包、嵌套 `try/catch/finally`、**含 `catch`/`finally` 内 `await` 的通用 `async Task<T>`** 与 `CancellationToken`。
   - 内建 **Roslyn UE 5.8 语义分析器（`AVID001`–`AVID006`）**，编译期拦截非法 `[UClass]`/`[UProperty]`/`[UFunction]`/RPC 声明。
2. **完整 UE 5.8 Gameplay API、通用多播委托桥接与可玩 TPS 垂直切片（[`Samples/TpsGame/TpsGameplay.cs`](Samples/TpsGame/TpsGameplay.cs)）**
   - 开箱支持 `UeWorld.SpawnActor`、`ActorDestroy`、`AddActorWorldOffset`、`GetActorTransform`/`SetActorTransform`、`GetComponentByClass`/`AddComponentByClass`、真实物理 `UeWorld.LineTraceSingle`（完整 `FHitResult`）与 `UeWorld.OverlapSphereActors`。
   - [`UAvidScriptDelegateProxy`](Source/AvidScriptRuntime/Public/Events/AvidScriptDelegateBridge.h) 通用拦截任意 UE `FMulticastDelegateProperty`（`OnDestroyed`、碰撞重叠、`UButton::OnClicked`、Blueprint Event Dispatcher）并回调 C# Lambda，卸载/热更自动解绑防泄漏。
   - 强类型 OOP UE Stub 生成器自动产出 `AActor`、`UObject`、`USceneComponent` 等类型化封装（告别裸 `long` 句柄），零手动 `Release()`。
3. **纯插件动态 `UClass` 结构热重载 & 自动 Actor 生命周期**
   - 零 UE 源码魔改、零 UHT/C++ 重编、零重启 Editor：增删改 `[UProperty]`/`[UFunction]` 自动通过 `UAvidScriptDynamicClass` + `FBlueprintCompileReinstancer` 原地迁移 live `AActor` 状态；语法或运行期错误触发原子事务回滚，**绝不拖垮 UE Editor**。
   - `UAvidScriptWorldSubsystem` 自动驱动 `BeginPlay` / `Tick(float)` / `EndPlay` 与 `AvidScheduler.DelaySeconds()` 异步协程，销毁时自动取消 `DestroyCancellationToken`。
4. **Shipping AOT 一键打包 + 启动自动恢复 + 跨平台预编译**
   - Editor 启动自动恢复项目脚本工作区；`Tools -> AvidScript 2.0 -> Package AOT (.cwasm) for Shipping` 一键为 **Win64 Universal（无 AVX2 硬锁）/ Win64 x86-64-v3 / Android ARM64 / iOS ARM64** 产出 `manifest.json` + `.cwasm`（4 平台共 ~600 ms）。
   - Shipping 运行时 [`FAvidScriptPackageLoader`](Source/AvidScriptRuntime/Public/Runtime/AvidScriptPackageLoader.h) 在 `!WITH_EDITOR` 启动时 **1.46–2.02 ms Zero-JIT** 自动反序列化并注册所有动态 `UClass`（注：Android/iOS 真机运行待物理设备接入验证）。
5. **标准 DAP 调试器 + WIT 多语言互操作（C# + Rust）+ 原生 AI-Friendly MCP 闭环**
   - Portable PDB + 标准 `Content-Length:` DAP（`AvidScript2.Compiler dap`，Release 零探针开销）；标准 `.wit` C#/Rust 绑定生成与原地热替换（[`Samples/WitBallistics/`](Samples/WitBallistics/)）；标准 MCP 2024-11-05 服务器（8 工具）+ 仅限回环的 UE HTTP Bridge（`127.0.0.1:19847`）+ 离线 Mock-UE 沙箱。

---

## 模块布局

| 目录 | 职责 |
| --- | --- |
| [`Source/AvidScriptCore`](Source/AvidScriptCore/) | 无 UObject 依赖基础件（SHA-256 等） |
| [`Source/AvidScriptVM`](Source/AvidScriptVM/) | 隔离封装 Wasmtime v45（WasmGC / Exceptions / Raw Direct Unchecked FFI / WIT Component / Cross-Arch AOT） |
| [`Source/AvidScriptRuntime`](Source/AvidScriptRuntime/) | `FAvidScriptRuntimeHost`、`UAvidScriptWorldSubsystem`、动态 `UClass`、通用多播委托桥、通用反射桥、`UeBatch`、`FAvidScriptPackageLoader`、`FAvidScriptDebugController`、`FAvidScriptObjectRegistry` |
| [`Source/AvidScriptEditor`](Source/AvidScriptEditor/) | 常驻编译守护进程客户端、强类型反射 Stub 生成器、Reinstancer、Shipping AOT 打包器、AI HTTP Bridge、工作区脚手架、DirectoryWatcher、16 项实机 Automation 测试 |
| [`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/) | C# 12 CIL → WasmGC 内存编译器、Gameplay 级微型 CoreLib、Roslyn UE Analyzer、DAP 服务器、MCP 2024-11-05 服务器、Mock-UE 沙箱、WIT 生成器、`daemon`/`check` CLI |
| [`Samples/TpsGame`](Samples/TpsGame/) | 真实可玩 C# 12 TPS 垂直切片（追击 AI + 物理射线 + 异步灼烧 DoT + `OnDestroyed` 击杀回调 + 插值 HUD） |
| [`Samples/WitBallistics`](Samples/WitBallistics/) | 标准 `.wit` 契约与 Rust `#[no_mangle]` 计算模块示例 |
| [`Build/Verify.ps1`](Build/Verify.ps1) | 统一工程验证入口（`Hygiene` / `Privacy` / `Managed` / `Native` / `Automation`） |

---

## 快速验证与常用 CLI

前置环境：UE 5.8 源码版（`C:\UnrealEngine`）、PowerShell 7、[.NET SDK 8.0.416](global.json) 与托管 Wasmtime v45 依赖（`pwsh -NoProfile -File Build/InstallWasmtimeDependency.ps1 -Mode Install`）。

```powershell
# 1. 仓库卫生、隐私扫描与护栏契约测试
pwsh -NoProfile -File Build/Verify.ps1 -Scope Hygiene
pwsh -NoProfile -File Tests/Verify/Test-Verify.ps1

# 2. AvidScript 2.1 编译器 + 双 VM / Stdlib / DAP / MCP / WIT / Analyzer 全量验证（97/97）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Managed

# 3. UE 5.8 no-clean UBT 增量构建
pwsh -NoProfile -File Build/Verify.ps1 -Scope Native

# 4. UE 5.8 实机全量 Automation 验证（16/16，含 TPS 垂直切片与 Puerts V8 同进程对测）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Automation -Filter AvidScript -SkipUbtSdkSetup
```

CLI 子命令（`dotnet Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll <cmd>`）：
- `check <file_or_dir>` — 无 Editor 离线极速语义校验与编译；
- `mock-run <file.cs> <export> [retKind]` — 无 Editor 离线 Wasmtime Mock-UE 行为执行；
- `mcp [--ue-url http://127.0.0.1:19847]` — 启动标准 MCP 2024-11-05 Stdio 服务器；
- `dap` — 启动标准 DAP 调试适配器服务器（对接 VS Code / Rider）；
- `wit-gen <contract.wit> [out.g.cs]` — 生成 C# + Rust WIT 跨语言绑定；
- `daemon` — 启动常驻内存 JSON 编译守护进程。

## 许可证

[MIT](LICENSE)。第三方许可证：[Wasmtime](Source/ThirdParty/Wasmtime/README.md)。Unreal Engine 不包含在本仓库中。
