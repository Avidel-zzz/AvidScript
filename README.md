# AvidScript 2.2

![Unreal Engine 5.8](https://img.shields.io/badge/Unreal%20Engine-5.8-313131?logo=unrealengine&logoColor=white)
![C# 12 → WasmGC](https://img.shields.io/badge/C%23%2012-%E2%86%92%20WasmGC-512BD4?logo=csharp&logoColor=white)
![Win64 + Android ARM64 Verified](https://img.shields.io/badge/platform-Win64%20%7C%20Android%20ARM64%20Verified%20%7C%20iOS%20Cross--AOT-0078D4?logo=android&logoColor=white)
[![MIT](https://img.shields.io/badge/license-MIT-green)](LICENSE)

**AvidScript 2.2** 是面向 Unreal Engine 5.8 的**纯插件（零引擎源码修改）、标准 C# 12 → WasmGC + Wasm 3.0 Exceptions、1.00× Native 紧密计算循环、14.4 ns 直连安全 FFI、原生 UE 5.8 动态 `UClass` 多人联机复制（PushModel + `OnRep_*` + Server/Client/Multicast RPC）、物理 Android ARM64 真机 Zero-JIT AOT、官方零依赖 VS Code `.vsix` 插件、多语言 WIT 互操作、且原生面向 AI 友好（MCP / Mock-UE / PIE Probe / 沙箱永不崩 Editor）**的次世代脚本框架。

> **当前状态：AvidScript 2.2 已完成全量自动化验收 174/174 全绿（17/17 UE 5.8 实机 Automation + 134/134 编译器/双 VM/DAP/MCP/WIT/Analyzer 测试 + 10/10 物理 Android ARM64 真机 Zero-JIT 验证 + 8/8 VS Code `.vsix` 扩展测试 + 5/5 工程护栏契约测试）。**
> 完整交付与同进程对测报告见 [AvidScript 2.x 架构重构与全链路验收交付报告](Docs/AvidScript2/AvidScript_2_0_Delivery_Report.md)；架构设计见 [RFC-001](Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md)；历史 1.x 代码（Phase 1–66）完整归档于 Git Tag `archive/v1-final`。

---

## 同进程 UE 5.8 实测对比（Native C++ vs AvidScript 2.2 vs Puerts V8）

所有数据来自同一 UE 5.8 进程、同一 `UWorld`、同一批 1,000 个真实 `AActor` 与同一 `FPlatformTime::Seconds()` 时钟的自动化实测（`AvidScript.Benchmark.HeadToHeadVsPuertsAndNative`；AvidScript 2.2 **全程保留 100% `{Slot, Generation}` 防野指针检查、Wasmtime Epoch 安全中断与 PushModel 脏标记支持，零基准特化**）：

| 实测场景 | Native UE C++ | **AvidScript 2.2（实测）** | Tencent Puerts V8（同进程实测） | AvidScript 2.2 相对表现 |
| --- | ---: | ---: | ---: | --- |
| **纯整数紧密循环（10 万次 LCG）** | 0.096 ms | **0.096 ms（1.00× Native，含 Epoch）** | 0.096 ms（V8 TurboFan） | **追平 Native C++ 与 V8（较 2.1 的 0.188 ms 提速 1.96×）** |
| **单 `UPROPERTY` Get/Set（10 万次）** | 1.9 ns/pair | **14.4 ns/op（28.8 ns/pair）** | 55.0 ns/op（110.0 ns/pair） | **快于 Puerts V8 3.83×**（含 PushModel 检查仍快于 AngelScript Editor VM 21.4 ns） |
| **单 Actor 64-bit LWC 位置 Get+Set** | 153.2 ns/pair | **175.1 ns/pair**（寄存器直传） | 标准 `K2`：2,192.6 ns / 标量 `FastCall`：599.7 ns | **快于 Puerts 标准 12.52×，快于 Puerts 标量 3.42×** |
| **1,000 真实 Actor 帧更新（Batch 通道）** | 0.162 ms | **0.172 ms（1.06× Native）** | 标准 `K2`：2.615 ms / 标量 `FastCall`：0.586 ms | **快于 Puerts 标准 15.24×，快于 Puerts 标量 3.41×** |
| **1,000 真实 Actor 帧更新（逐 Actor 直连）** | 0.162 ms | **0.197 ms（1.22× Native）** | 标准 `K2`：2.615 ms / 标量 `FastCall`：0.586 ms | **无需批处理亦快于 Puerts 标准 13.30×** |

---

## 核心特性（全部经 UE 5.8 与物理 ARM64 真机验证）

1. **通用结构化 CFG 编译器优化 + 标准 Roslyn CIL → WasmGC（[`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/)）**
   - 内建通用 **Reducible CFG Stackifier + Loop Header Rotation + 1-Pred Block Coalescing + Lazy RLE 局部变量分配 + `local.tee`/比较跳转融合 + `sub final` WasmGC 细化类型**（零基准特化、不可约 CFG 自动回退 `br_table`），将所有 C# 循环直接降维为原生 WASM `block`/`loop`/`br_if`：`H2HCompute` 函数体从 214 B 缩减至 **59 B（-72.4%，0 `br_table`）**，各完整套件 WASM 体积整体缩小 **50%–54%**，实测纯计算紧密循环达 **0.096 ms（1.00× Native）**。
   - 完整支持标准 C# 12 OOP 继承/虚函数/接口、泛型、`List<T>`、`Dictionary<TKey, TValue>`、`HashSet<T>`、`StringBuilder`、原生字符串插值 `$"HP={hp:F1}"`、硬件 WASM `Math`/`MathF`、`Random`、64-bit LWC `FVector`/`FRotator`/`FQuat`/`FTransform`/`FLinearColor`、闭包、嵌套 `try/catch/finally`、含 `catch`/`finally` 内 `await` 的 `async Task<T>`、`CancellationToken` 及 Roslyn UE 语义分析器（`AVID001`–`AVID006`）。
2. **原生 UE 5.8 多人联机复制（PushModel + `OnRep_*`）与 RPC 运行时（[`Source/AvidScriptRuntime/Public/Networking/AvidScriptReplication.h`](Source/AvidScriptRuntime/Public/Networking/AvidScriptReplication.h)）**
   - 动态 C# `[UClass]` 支持 `[UProperty(Replicated = true)]` 与 `[UProperty(ReplicatedUsing = nameof(OnRep_Health))]`：自动合成 `CPF_Net` / `CPF_RepNotify` / `RepNotifyFunc`、`ClassReps`、`FirstOwnedClassRep`、CDO `SetReplicates(true)`、`FClassNetCache` 与 UE 5.8 **`FRepLayout` `FullPushProperties`**。
   - C# 在 Server 权威侧修改复制属性时零开销自动触发变化检测与 **`MARK_PROPERTY_DIRTY_UNSAFE`** PushModel 脏标记；属性同步到达客户端自动分发执行 C# `OnRep_*` 回调。
   - `[UFunction(Server/Client/NetMulticast = true, Reliable = true)]` 自动合成 `FUNC_Net | FUNC_NetServer/Client/Multicast | FUNC_NetReliable` 与 `UClass::NetFields`，运行期对非法非权威调用实施 fail-closed 权威拦截。
3. **真实物理 Android ARM64 真机 Zero-JIT `.cwasm` 验证（[`Build/VerifyAndroidDevice.ps1`](Build/VerifyAndroidDevice.ps1)）**
   - 交叉编译与 Win64 严格同 ABI 的 Android ARM64 `v45.0.0-avidscript.3` 静态库并条件接入 [`AvidScriptVM.Build.cs`](Source/AvidScriptVM/AvidScriptVM.Build.cs)（未安装 Android 预编译库时不影响 Win64 构建）。
   - 在真实物理机 **Xiaomi `2203121C`（`thor`，Snapdragon 8+ Gen 1，Android 15 / API 35，`arm64-v8a`）** 上跑通 **10/10** 全量实测：真实 C# 12 WasmGC 模块（`18,304 B` → `609,728 B` ARM64 ELF64 `.cwasm`）**Zero-JIT 反序列化 `1.70 ms`**、实例化+33 宿主 FFI 导入 **`0.25 ms`**、跨架构安全拒绝 Win64 `x86_64` `.cwasm`、WasmGC 容器/插值 + Wasm 3.0 Exceptions + `async Task<int>` + 64-bit LWC FFI 全部精准通过、**100k LCG 计算 `0.2424 ms` vs Native `0.1817 ms`（`1.33×` Native）**、4,000 对象分配 + DRC GC **`0.0074 ms`**。
4. **官方零外部依赖 VS Code 扩展 `.vsix`（[`Tools/vscode-avidscript`](Tools/vscode-avidscript/)）**
   - 纯 Node CommonJS 实现（无需 `npm install`），通过确定性 OPC 打包产出 [`dist/avidscript-ue-2.2.0.vsix`](Tools/vscode-avidscript/dist/avidscript-ue-2.2.0.vsix)（8/8 自动化测试通过）。
   - 开箱提供 WasmGC stdio DAP 调试器（`type: "avidscript"`）、离线 `check` 与保存自动诊断波浪线（`CS*` / `AVID001`–`AVID006`）、实时 UE 编辑器 HTTP Bridge 热重载/Stub 生成/运行时状态栏检查、一键生成便携 `.vscode/mcp.json` 与 `$avidscript` 问题匹配器。
5. **纯插件动态 `UClass` 结构热重载、Gameplay/物理/委托桥接与 AI-Native 闭环**
   - 零 UE 源码魔改、零 UHT/C++ 重编、零重启 Editor；完整 Gameplay API（`SpawnActor`、`LineTraceSingle`、`OverlapSphereActors`、`UAvidScriptDelegateProxy` 通用多播委托桥、强类型 OOP Stub）、Shipping 4 平台 AOT 打包与启动恢复、标准 DAP/WIT/MCP 2024-11-05 与离线 Mock-UE 沙箱。

---

## 模块布局

| 目录 | 职责 |
| --- | --- |
| [`Source/AvidScriptCore`](Source/AvidScriptCore/) | 无 UObject 依赖基础件（SHA-256 等） |
| [`Source/AvidScriptVM`](Source/AvidScriptVM/) | 隔离封装 Wasmtime v45（WasmGC / Exceptions / Raw Direct Unchecked FFI / WIT Component / Cross-Arch AOT / Android ARM64 条件链接） |
| [`Source/AvidScriptRuntime`](Source/AvidScriptRuntime/) | `FAvidScriptRuntimeHost`、`UAvidScriptWorldSubsystem`、动态 `UClass`、**`FAvidScriptReplication`（PushModel + RPC + `OnRep_*`）**、通用多播委托桥、通用反射桥、`UeBatch`、`FAvidScriptPackageLoader`、`FAvidScriptObjectRegistry` |
| [`Source/AvidScriptEditor`](Source/AvidScriptEditor/) | 常驻编译守护进程客户端、强类型反射 Stub 生成器、Reinstancer、Shipping AOT 打包器、AI HTTP Bridge、工作区脚手架、DirectoryWatcher、17 项实机 Automation 测试 |
| [`Tools/AvidScript2.Compiler`](Tools/AvidScript2.Compiler/) | C# 12 CIL → WasmGC 内存编译器（含 `StructuredCfgBuilder` 通用优化）、Gameplay 级微型 CoreLib、Roslyn UE Analyzer、DAP 服务器、MCP 2024-11-05 服务器、Mock-UE 沙箱、WIT 生成器、`daemon`/`check` CLI |
| [`Tools/AndroidAotRunner`](Tools/AndroidAotRunner/) | 原生 Android ARM64 NDK Zero-JIT `.cwasm` 验证运行器与 Wasmtime `v45.0.0-avidscript.3` 交叉编译脚本 |
| [`Tools/vscode-avidscript`](Tools/vscode-avidscript/) | 官方零依赖 VS Code 扩展（DAP + MCP + UE HTTP Bridge + 离线诊断 + 确定性 `.vsix` 打包与 8/8 测试） |
| [`Samples/TpsGame`](Samples/TpsGame/) | 真实可玩 C# 12 TPS 垂直切片（追击 AI + 物理射线 + 异步灼烧 DoT + `OnDestroyed` 击杀回调 + 插值 HUD） |
| [`Samples/WitBallistics`](Samples/WitBallistics/) | 标准 `.wit` 契约与 Rust `#[no_mangle]` 计算模块示例 |
| [`Build/Verify.ps1`](Build/Verify.ps1) | 统一工程验证入口（`Hygiene` / `Privacy` / `Managed` / `Native` / `Automation`） |

---

## 快速验证与常用 CLI

前置环境：UE 5.8 源码版（`C:\UnrealEngine`）、PowerShell 7、[.NET SDK 8.0.416](global.json) 与托管 Wasmtime v45 依赖（`pwsh -NoProfile -File Build/InstallWasmtimeDependency.ps1 -Mode Install`）。

```powershell
# 1. 仓库卫生、隐私扫描与护栏契约测试（5/5）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Hygiene
pwsh -NoProfile -File Tests/Verify/Test-Verify.ps1

# 2. AvidScript 2.2 编译器 + 结构化优化 + 双 VM / Stdlib / DAP / MCP / WIT / Analyzer 全量验证（134/134）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Managed

# 3. UE 5.8 no-clean UBT 增量构建
pwsh -NoProfile -File Build/Verify.ps1 -Scope Native

# 4. UE 5.8 实机全量 Automation 验证（17/17，含多人联机 PushModel/RPC 与 Puerts V8 同进程对测）
pwsh -NoProfile -File Build/Verify.ps1 -Scope Automation -Filter AvidScript -SkipUbtSdkSetup

# 5. 物理 Android ARM64 真机 Zero-JIT .cwasm 全量验证（需连接 ADB ARM64 设备，10/10）
pwsh -NoProfile -File Build/VerifyAndroidDevice.ps1

# 6. VS Code 扩展自动化测试（8/8）与确定性 .vsix 打包
node Tools/vscode-avidscript/test-extension.mjs
pwsh -NoProfile -File Tools/vscode-avidscript/package-vsix.ps1
```

CLI 子命令（`dotnet Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll <cmd>`）：
- `check <file_or_dir>` — 无 Editor 离线极速语义校验与编译；
- `mock-run <file.cs> <export> [retKind]` — 无 Editor 离线 Wasmtime Mock-UE 行为执行；
- `mcp [--ue-url http://127.0.0.1:19847]` — 启动标准 MCP 2024-11-05 Stdio 服务器；
- `dap` — 启动标准 DAP 调试适配器服务器（对接 VS Code / Rider）；
- `wit-gen <contract.wit> [out.g.cs]` — 生成 C# + Rust WIT 跨语言绑定；
- `daemon` — 启动常驻内存 JSON 编译守护进程。

## 当前诚实边界

- **iOS 物理真机运行**：桌面主机已验证 `aarch64-apple-ios` 交叉 AOT `.cwasm` 预编译与镜像头，但尚未接入物理 iOS 设备完成端到端运行验证。
- **完整 .NET BCL**：微型 `AvidScript.CoreLib` 覆盖高频游戏开发容器与数学/异步能力，不包含完整 .NET BCL（如 `System.Text.Json`、正则、完整 LINQ 扩展、`System.Reflection` 或第三方 NuGet）。

## 许可证

[MIT](LICENSE)。第三方许可证：[Wasmtime](Source/ThirdParty/Wasmtime/README.md)。Unreal Engine 不包含在本仓库中。
