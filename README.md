# AvidScript 2.0

![Unreal Engine 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8-313131?logo=unrealengine&logoColor=white)
![C# 12 → WasmGC](https://img.shields.io/badge/C%23%2012-%E2%86%92%20WasmGC-512BD4?logo=csharp&logoColor=white)
![Win64 + Cross-AOT](https://img.shields.io/badge/platform-Win64%20%7C%20Android%2FiOS%20Cross--AOT-0078D4?logo=windows&logoColor=white)
[![MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

**AvidScript 2.0** 是面向 Unreal Engine 5.8 的**纯插件（零引擎源码修改）、标准 C# 12 → WasmGC + Wasm 3.0 Exceptions、运行时动态 `UClass` 结构热重载、多语言 WIT 互操作、且原生面向 AI 友好（MCP / Mock-UE / PIE Probe / 沙箱永不崩 Editor）**的次世代脚本框架。

> **当前状态：AvidScript 2.0（Stage 0–3 全部核心里程碑）已全部落地并实机通过全量自动化验证：12/12 UE 5.8 实机 Automation + 91/91 双 VM 编译器/DAP/MCP/WIT/Analyzer 测试 + 5/5 工程护栏契约测试 = 108/108 全绿。**
> 完整交付与实测报告见 [AvidScript 2.0 架构重构与全链路验收交付报告](Docs/AvidScript2/AvidScript_2_0_Delivery_Report.md)；架构设计见 [RFC-001](Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md)；历史 1.x 代码（Phase 1–66）完整归档于 Git Tag `archive/v1-final`。

---

## 核心特性（全部经 UE 5.8 实机验证）

1. **标准 Roslyn CIL → WasmGC（DRC）+ Wasm 3.0 Exceptions（[`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/)）**
   - 直接消费标准 Roslyn 内存发射的 ECMA-335 CIL + 零外部依赖微型 `AvidScript.CoreLib`，完整支持标准 C# 12 OOP 继承/虚函数/接口、泛型、`List<T>`、动态数组、原生 UTF-16 `string`、闭包、嵌套 `try/catch/finally`、**含 `catch`/`finally` 内 `await` 的通用 `async Task<T>`** 与 `CancellationToken`。
   - 内建 **Roslyn UE 5.8 语义分析器（`AVID001`–`AVID006`）**，编译期拦截非法 `[UClass]`/`[UProperty]`/`[UFunction]`/RPC 声明。
   - 复杂嵌套异步 WASM 仅 **27.65 KiB**（较 1.x 6.9 MB 缩小 **244×**），热编辑端到端重载中位数 **47.3–58.9 ms**（较 1.x 6.45 秒提速 **109×–136×**）。
2. **纯插件动态 `UClass` 结构热重载 & 自动 Actor 生命周期**
   - 零 UE 源码魔改、零 UHT/C++ 重编、零重启 Editor：增删改 `[UProperty]`/`[UFunction]` 自动通过 `UAvidScriptDynamicClass` + `FBlueprintCompileReinstancer` 原地迁移 live `AActor` 状态；语法或运行期错误触发原子事务回滚，**绝不拖垮 UE Editor**。
   - `UAvidScriptWorldSubsystem` 自动驱动动态 Actor 的 `BeginPlay` / `Tick(float)` / `EndPlay` 与 `AvidScheduler.DelaySeconds()` 异步协程，销毁时自动触发 `DestroyCancellationToken`。
3. **全量自动 UE 反射、高速 FFI 与 Data-Oriented Batch 通道**
   - 按需扫描实机 UE 反射生成 C# OOP 继承 Stub（零手工白名单、零手动 `Release()`），原生支持 **64-bit LWC `FVector`/`FRotator`、`FHitResult`、`FGameplayTag`、`TArray<FString>`、`TArray<AActor*>`**，全程受 `{Slot, Generation}` `FAvidScriptObjectRegistry` 防野指针保护。
   - 实机 UE 5.8 性能基准：**100k 纯计算 1.01× Native C++（500k 整数计算与 Node v25 V8 持平）**；**1,000 真实 UE Actor 64-bit LWC 帧更新通过 `UeBatch` 通道达 184 ns/actor（1.16×–1.17× Native C++，全量 `{Slot, Generation}` 校验）**。
4. **标准 DAP 调试器 + WIT 多语言互操作（C# + Rust）**
   - Portable PDB 源码映射 + 标准 `Content-Length:` 帧协议 DAP 服务器（`AvidScript2.Compiler dap`），支持断点、多帧 C# 调用栈、`stepIn`/`next`/`stepOut`/`continue`，**Release 模式 0 探针开销**。
   - 标准 `.wit` 解析与 C# / Rust 双向绑定生成器（`AvidScript2.Compiler wit-gen`，示例见 [`Samples/WitBallistics/`](Samples/WitBallistics/)），支持 C# WasmGC 调用独立 WIT 计算模块与不重载 C# 的原地热替换。
5. **原生 AI-Friendly 工具闭环（MCP + 回环 HTTP IPC + Mock-UE + PIE Probe）**
   - 标准 MCP 2024-11-05 JSON-RPC Stdio 服务器（`AvidScript2.Compiler mcp`）暴露 8 个工具：`avidscript_check_offline`、`avidscript_mock_run`（无 Editor <10 ms 行为单测）、`avidscript_wit_generate`、`avidscript_ue_reflect_query`、`avidscript_generate_stubs`、`avidscript_script_reload`、`avidscript_pie_eval_probe`、`avidscript_runtime_inspect`。
   - UE Editor 内置仅限本机回环的 HTTP Bridge（`127.0.0.1:19847`）与 `Tools -> AvidScript 2.0` 工作区一键脚手架菜单。
6. **跨架构静态 AOT 预编译（Win64 Universal / x86-64-v3 / Android ARM64 / iOS ARM64）**
   - [`FAvidScriptAotPrecompiler`](Source/AvidScriptVM/Public/AvidScriptAotPrecompiler.h) 支持 4 平台交叉预编译 `.cwasm`（解除 1.x Win64 AVX2 硬件锁），UE 运行时支持 **1.63 ms Zero-JIT 反序列化执行**与跨架构 fail-closed 安全校验（注：Android/iOS 真机运行待后续物理设备接入验证）。

---

## 模块布局

| 目录 | 职责 |
| --- | --- |
| [`Source/AvidScriptCore`](Source/AvidScriptCore/) | 无 UObject 依赖基础件（SHA-256 等） |
| [`Source/AvidScriptVM`](Source/AvidScriptVM/) | 隔离封装 Wasmtime v45（WasmGC / Exceptions / Fast Unchecked FFI / WIT Component / Cross-Arch AOT） |
| [`Source/AvidScriptRuntime`](Source/AvidScriptRuntime/) | `FAvidScriptRuntimeHost`、`UAvidScriptWorldSubsystem`、动态 `UClass`、通用反射桥、`UeBatch`、`FAvidScriptDebugController`、`FAvidScriptObjectRegistry` |
| [`Source/AvidScriptEditor`](Source/AvidScriptEditor/) | 常驻编译守护进程客户端、全量自动反射 Stub 生成器、Reinstancer、AI HTTP Bridge、工作区脚手架、DirectoryWatcher、12 项实机 Automation 测试 |
| [`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/) | C# 12 CIL → WasmGC 内存编译器、Roslyn UE Analyzer、DAP 服务器、MCP 2024-11-05 服务器、Mock-UE 沙箱、WIT 生成器、`daemon`/`check` CLI |
| [`Samples/WitBallistics`](Samples/WitBallistics/) | 标准 `.wit` 契约与 Rust `#[no_mangle]` 计算模块示例 |
| [`Build/Verify.ps1`](Build/Verify.ps1) | 统一工程验证入口（`Hygiene` / `Privacy` / `Managed` / `Native` / `Automation`） |

---

## 快速验证与常用 CLI

前置环境：UE 5.8 源码版（`C:\UnrealEngine`）、PowerShell 7、[.NET SDK 8.0.416](global.json) 与托管 Wasmtime v45 依赖（`pwsh -NoProfile -File Build/InstallWasmtimeDependency.ps1 -Mode Install`）。

```powershell
# 1. 仓库卫生、隐私扫描与护栏契约测试
pwsh -NoProfile -File Build/Verify.ps1 -Scope Hygiene
pwsh -NoProfile -File Tests/Verify/Test-Verify.ps1

# 2. AvidScript 2.0 编译器 + 双 VM / DAP / MCP / WIT / Analyzer 全量验证（91/91）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Managed

# 3. UE 5.8 no-clean UBT 增量构建
pwsh -NoProfile -File Build/Verify.ps1 -Scope Native

# 4. UE 5.8 实机全量 Automation 验证（12/12）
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
