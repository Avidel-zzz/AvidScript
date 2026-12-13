# AvidScript 2.0

![Unreal Engine 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8-313131?logo=unrealengine&logoColor=white)
![C# → WasmGC](https://img.shields.io/badge/C%23-%E2%86%92%20WasmGC-512BD4?logo=csharp&logoColor=white)
![Win64](https://img.shields.io/badge/platform-Win64-0078D4?logo=windows&logoColor=white)
[![MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

**AvidScript 2.0** 是面向 Unreal Engine 5.8 的**纯插件（零引擎源码魔改）、WasmGC + Wasm Exceptions 原生、标准 C# 完整语义、支持运行时动态 `UClass` 结构热重载且面向 AI 友好**的次世代脚本框架。

> **当前状态：AvidScript 2.0 重构主线（Stage 2A 基线已落地，进入 Stage 2B 端到端集成）。**
> 历史 AvidScript 1.x 代码（Phase 1–66）已完整归档于 Git Tag `archive/v1-final`，当前 `main` 已彻底清除 1.x 历史包袱，保留纯 2.0 极简架构。完整技术方案见 [RFC-001：AvidScript 2.0 核心技术路线与架构设计](Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md)。

## 核心架构

1. **标准 Roslyn CIL → WasmGC + Wasm 3.0 Exceptions（[Tools/AvidScript2.Compiler](Tools/AvidScript2.Compiler/)）**
   - 直接消费标准 Roslyn 内存发射的 ECMA-335 CIL，搭配零外部依赖的微型 `AvidScript.CoreLib`，单遍编译为标准 **WasmGC（DRC）+ `try_table` + `br_table`** 二进制模块。
   - 完整支持标准 C# OOP 继承/虚分派/接口、泛型、`List<T>`、动态数组、字符串、闭包、嵌套 `try/catch/finally` 及**含 `catch`/`finally` 内 `await` 的通用 `async Task<T>`**。
   - 实测（Wasmtime v45 + V8 双后端 **41/41 通过**）：增量编译中位数 **27.4 ms**，复杂嵌套异步模块体积 **27.4 KiB**，零 Host 托管堆 FFI 穿越。
2. **统一 Wasmtime v45 现代虚拟机层（[Source/AvidScriptVM](Source/AvidScriptVM/)）**
   - 零 VM 实现类型泄漏、零 WAMR 解释器包袱，启用原生 `wasm_gc`、`wasm_exceptions`、`wasm_tail_call`、`epoch_interruption` 与自定义 Section（`avidscript2.dynamic_types`）解析。
3. **纯插件动态 `UClass` 结构热重载与代际安全（[Source/AvidScriptRuntime](Source/AvidScriptRuntime/) / [Source/AvidScriptEditor](Source/AvidScriptEditor/)）**
   - 零 UE 引擎源码修改，通过 `UAvidScriptDynamicClass : UBlueprintGeneratedClass` 与 `FBlueprintCompileReinstancer` 在运行时动态合成/重建 `UClass`、`FProperty`（含 64-bit `double` LWC）和 `UFunction`，实现**免 UHT、免 C++ 重编、免重启 Editor** 的结构热重载与 live Actor 状态无损迁移。
   - `{Slot, Generation}` `FAvidScriptObjectRegistry` 句柄表保障跨边界零野指针与 fail-closed 类型安全。

## 模块布局

| 目录 | 职责 |
| --- | --- |
| [`Source/AvidScriptCore`](Source/AvidScriptCore/) | 无 UObject 依赖基础件（SHA-256 等） |
| [`Source/AvidScriptVM`](Source/AvidScriptVM/) | 隔离封装 Wasmtime v45（WasmGC / Exceptions / Epoch / AOT 序列化） |
| [`Source/AvidScriptRuntime`](Source/AvidScriptRuntime/) | 运行时动态 `UClass`、`FAvidScriptObjectRegistry` 安全边界 |
| [`Source/AvidScriptEditor`](Source/AvidScriptEditor/) | Editor 期 `FBlueprintCompileReinstancer` 结构热重载集成 |
| [`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/) | 内存直通标准 C# CIL → WasmGC 编译器与守护服务 |
| [`Build/Verify.ps1`](Build/Verify.ps1) | 统一工程验证入口（`Hygiene` / `Privacy` / `Managed` / `Native` / `Automation`） |

## 验证命令

前置环境：UE 5.8 源码版（`C:\UnrealEngine`）、PowerShell 7、[.NET SDK 8.0.416](global.json) 与托管 Wasmtime v45 依赖（`pwsh -NoProfile -File Build/InstallWasmtimeDependency.ps1 -Mode Install`）。

```powershell
# 仓库卫生与隐私检查
pwsh -NoProfile -File Build/Verify.ps1 -Scope Hygiene

# AvidScript 2.0 编译器 + Wasmtime v45 / V8 双 VM 自检（41/41）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Managed

# UE 5.8 no-clean UBT 增量构建
pwsh -NoProfile -File Build/Verify.ps1 -Scope Native

# UE 5.8 实机 Automation 验证（Core + VM WasmGC + ObjectRegistry + DynamicTypes）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Automation -Filter AvidScript -SkipUbtSdkSetup
```

## 当前阶段与边界

- **已完成**：Stage 0（Harness 现代化）、Stage 1（CIL→WasmGC 41/41 + 动态 `UClass` 结构热重载实机通过）、Stage 2A（卸载 ~40 万行 1.x 历史包袱，精简为 4 模块极简 2.0 基线并通过全量构建与 Automation）。
- **进行中（Stage 2B）**：打通 Compiler Daemon → Wasmtime v45 → 动态 `UClass` 端到端热重载执行、全量自动 UE 反射 Stub 生成器与泛化高速 FFI、内置 AI-Native UE Runtime MCP / CLI Bridge。
- **未验收**：Shipping / Android / iOS 静态 AOT 打包、真多人联机验收与 Stage 3 同引擎同语义三方（Puerts / AngelScript）正式基准对测。

## 许可证

[MIT](LICENSE)。第三方许可证：[Wasmtime](Source/ThirdParty/Wasmtime/README.md)。Unreal Engine 不包含在本仓库中。
