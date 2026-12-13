# AvidScript 2.0

![Unreal Engine 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8-313131?logo=unrealengine&logoColor=white)
![C# → WasmGC](https://img.shields.io/badge/C%23-%E2%86%92%20WasmGC-512BD4?logo=csharp&logoColor=white)
![Win64](https://img.shields.io/badge/platform-Win64-0078D4?logo=windows&logoColor=white)
[![MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

**AvidScript 2.0** 是面向 Unreal Engine 5.8 的**纯插件（零引擎源码魔改）、WasmGC + Wasm Exceptions 原生、标准 C# 12 完整语义、支持运行时动态 `UClass` 结构热重载且面向 AI 友好**的次世代脚本框架。

> **当前状态：Stage 2（砍旧立新 + 端到端全链路 + 全量自动反射 + AI-Native Bridge）已全部落地并实机通过 UE 5.8 Automation 验证（6/6 UE 实机测试 + 54/54 双 VM 编译器测试）。**
> 历史 AvidScript 1.x 代码（Phase 1–66）已完整归档于 Git Tag `archive/v1-final`。完整架构设计见 [RFC-001：AvidScript 2.0 核心技术路线与架构设计](Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md)。

## 核心能力（全部经 UE 5.8 实机验证）

1. **标准 Roslyn CIL → WasmGC + Wasm 3.0 Exceptions（[Tools/AvidScript2.Compiler](Tools/AvidScript2.Compiler/)）**
   - 直接消费标准 Roslyn 内存发射的 ECMA-335 CIL + 零外部依赖微型 `AvidScript.CoreLib`，单遍编译为标准 **WasmGC（DRC）+ `try_table` + `br_table`**，彻底消除 1.x 的 Semantic v59 / Guest IR v43 / Host 序列化托管堆。
   - 完整支持标准 C# 12 OOP 继承/虚分派/接口、泛型、`List<T>`、动态数组、原生 UTF-16 字符串、闭包、嵌套 `try/catch/finally`、**含 `catch`/`finally` 内 `await` 的通用 `async Task<T>`** 与 `CancellationToken`。
   - 常驻纯内存 JSON 守护进程（`daemon`）与离线无 Editor 校验模式（`check`）：双 VM（Wasmtime v45 + Node V8）**54/54 通过**，复杂嵌套异步 WASM 仅 **27.4 KiB**（较 1.x 6.9 MB 缩小 **247×**），热编译中位数 **27.4 ms**（较 1.x 6.45 秒提速 **235×**）。
2. **纯插件运行时动态 `UClass` 结构热重载（[Source/AvidScriptRuntime](Source/AvidScriptRuntime/) / [Source/AvidScriptEditor](Source/AvidScriptEditor/)）**
   - 零 UE 引擎源码修改、零 UHT/C++ 重编、零重启 Editor：修改方法体走轻量子弹替换；增删改 `[UProperty]`/`[UFunction]` 自动经 `UAvidScriptDynamicClass` + `FBlueprintCompileReinstancer` 原地迁移 live `AActor` 属性与组件变换。
   - 语法错误或运行期 trap 触发原子事务回滚，**绝不拖垮 UE Editor**。
3. **全量自动 UE 反射 + 通用 O(1) 缓存 FFI（零手工白名单、零手动 `Release()`）**
   - [AvidScriptReflectionGenerator](Source/AvidScriptEditor/Public/Reflection/AvidScriptReflectionGenerator.h) 按需扫描实机 UE 反射并自动生成 C# OOP 继承 Stub（`AActor : UObject` 等）。
   - [AvidScriptReflectionBridge](Source/AvidScriptRuntime/Public/Reflection/AvidScriptReflectionBridge.h) 基于一次性解析的整数 token 表驱动通用 `ProcessEvent` 与属性/数组读写，原生态支持 **64-bit LWC `FVector`/`FRotator`、`FHitResult`、`FGameplayTag`、`TArray<FString>`、`TArray<AActor*>`**，并全程受 `{Slot, Generation}` `FAvidScriptObjectRegistry` 防野指针保护。
4. **AI-Native 工具闭环与工作区监听**
   - [AvidScriptAiBridge](Source/AvidScriptEditor/Public/AiBridge/AvidScriptAiBridge.h) 提供结构化 JSON 工具接口：`ue_reflect_query`（按需查反射 Schema，零上下文膨胀）、`generate_stubs`、`script_reload`（多文件亚秒热更 + 精确 Roslyn 诊断行号）、`runtime_inspect`。
   - [AvidScriptWorkspaceWatcher](Source/AvidScriptEditor/Public/Compiler/AvidScriptWorkspaceWatcher.h) 集成 UE `IDirectoryWatcher` 自动保存即热重载。

## 模块布局

| 目录 | 职责 |
| --- | --- |
| [`Source/AvidScriptCore`](Source/AvidScriptCore/) | 无 UObject 依赖基础件（SHA-256 等） |
| [`Source/AvidScriptVM`](Source/AvidScriptVM/) | 隔离封装 Wasmtime v45（WasmGC / Exceptions / Epoch / Custom Section / AOT） |
| [`Source/AvidScriptRuntime`](Source/AvidScriptRuntime/) | `FAvidScriptRuntimeHost`、动态 `UClass`、通用反射 FFI 桥、`FAvidScriptObjectRegistry` |
| [`Source/AvidScriptEditor`](Source/AvidScriptEditor/) | 常驻编译守护进程客户端、全量自动反射 Stub 生成器、Reinstancer、AI Bridge、DirectoryWatcher |
| [`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/) | 标准 C# CIL → WasmGC 内存编译器、常驻 `daemon` 与离线 `check` CLI |
| [`Build/Verify.ps1`](Build/Verify.ps1) | 统一工程验证入口（`Hygiene` / `Privacy` / `Managed` / `Native` / `Automation`） |

## 验证命令

前置环境：UE 5.8 源码版（`C:\UnrealEngine`）、PowerShell 7、[.NET SDK 8.0.416](global.json) 与托管 Wasmtime v45 依赖（`pwsh -NoProfile -File Build/InstallWasmtimeDependency.ps1 -Mode Install`）。

```powershell
# 仓库卫生与隐私检查
pwsh -NoProfile -File Build/Verify.ps1 -Scope Hygiene

# AvidScript 2.0 编译器 + Wasmtime v45 / V8 双 VM 自检（54/54）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Managed

# UE 5.8 no-clean UBT 增量构建
pwsh -NoProfile -File Build/Verify.ps1 -Scope Native

# UE 5.8 实机全量 Automation 验证（6/6：Core + VM WasmGC + ObjectRegistry + DynamicTypes + EndToEnd + AutoReflection/AI Bridge）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Automation -Filter AvidScript -SkipUbtSdkSetup
```

## 下一阶段（Stage 3）

- 标准 DAP 调试器与 Roslyn Analyzer；
- 独立 MCP Stdio / Loopback Server 适配器与 PIE 场景断言探针；
- Wasmtime 原生 **WASM Component Model (WIT)** C# + Rust 互通；
- Win64 / Android / iOS 静态 AOT（`.o`/`.a`）打包及同引擎同语义三方（Puerts / Unreal AngelScript）正式性能基准对测。

## 许可证

[MIT](LICENSE)。第三方许可证：[Wasmtime](Source/ThirdParty/Wasmtime/README.md)。Unreal Engine 不包含在本仓库中。
