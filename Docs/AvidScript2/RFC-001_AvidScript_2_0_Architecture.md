# RFC-001：AvidScript 2.0 核心技术路线与架构设计

- **状态**：已冻结为 2.0 主线技术方案（配合 Spike #1/#2 实测验证）
- **定位**：纯插件（零 UE 引擎源码修改）、WASM 现代特性原生（WasmGC + Wasm Exceptions + Component Model）、完整标准 C# 语义、运行时动态 `UClass` 结构热重载、亚秒级编译迭代、天生面向 AI 友好的次世代 Unreal Engine 脚本框架。

---

## 1. 为什么必须切向 2.0（1.x 架构诊断结论）

AvidScript 1.x 用 ~36.3 万行代码证明了两项关键能力：
1. **纯插件 WASM 沙箱可行**：无需像 Unreal AngelScript 那样维护 100+ 处 UE 源码补丁，且通过 `{Slot, Generation}` `ObjectHandle`、Epoch 熔断和事务回滚做到“脚本出错绝不拖垮 Editor”。
2. **UE FFI 性能可显著超越 Puerts V8**：Generated S1 / Data-Oriented 通道在微基准和 Gameplay 帧测试上领先 Puerts Static **1.3×–7.6×**（Gameplay Small/Dense 达 **4.4× / 3.3×**）。

但 1.x 在底层选型上积累了不可持续的架构债务：
- **手搓 C# 子集前端引发组合爆炸**：`Roslyn AST -> Semantic JSON (v59) -> Guest IR JSON (v43) -> WASM 1.0` 已堆积 87 个独立验证器、28 个侧车计划字段和 22 个 Descriptor 版本，仍缺失继承、接口、BCL、动态数组、字符串操作和公开 `Task<T>`。
- **Host 侧序列化托管堆是根本性性能与体积死穴**：每次分配、读写字段、根同步都打包二进制指令跨 `avid_managed_heap_v1` FFI 到 C++，导致 P66.C26 仅 2 个 `async` 方法就生成 **6.9 MB** WASM 代码段并撑爆 2 GiB 编译保护。
- **磁盘 JSON + PowerShell 编排扼杀开发循环**：`semantic.json` 高达 36.83 MiB（缩进文本解析 3 遍），导致 100% 缓存命中热构建仍需 **6.45 秒**（冷构建 **24.41 秒**）。
- **静态 UHT C++ 外壳锁死结构热更**：修改任意 `[UProperty]`/`[UFunction]` 必须重跑 UHT/UBT 并重启 Editor。
- **反射白名单残缺且反直觉**：手工维护 Profile JSON，拒绝含字符串/容器的 `UStruct`（`FHitResult`/`FGameplayTag` 不可用），`FVector` 降级 `f32`，业务层需手写 `Release()`。
- **未利用仓库已内置的 Wasmtime v45 现代能力**：经核查 `Source/ThirdParty/Wasmtime/installed/Win64/v45.0.0-avidscript.3/include/wasmtime/conf.h`，当前已链接的 Wasmtime v45 **原生内置了 `WASMTIME_FEATURE_GC`（DRC 延迟引用计数 GC）、`wasm_exceptions`、`wasm_function_references`、`wasm_tail_call`、`WASMTIME_FEATURE_WINCH`（单遍极速 JIT）、`WASMTIME_FEATURE_CRANELIFT`、`WASMTIME_FEATURE_ALL_ARCH`、`WASMTIME_FEATURE_PULLEY` 与 `WASMTIME_FEATURE_COMPONENT_MODEL`**——1.x 却停留在 WASM 1.0 MVP 上手搓一切！

---

## 2. AvidScript 2.0 总体架构

```mermaid
flowchart TB
    subgraph Authoring["开发与 AI 入口层"]
        CS["标准 C# 12/13 Gameplay 源码\n(统一 OOP: class AMyActor : AActor)"]
        Rust["可选高性能模块\n(Rust / WIT Component)"]
        IDE["IDE (VS Code / Rider)\nRoslyn LSP + Analyzer + DAP"]
        MCP["AI-Native MCP / CLI Bridge\n按需反射检索 · 亚秒热更 · PIE 断言探针"]
    end

    subgraph Daemon["AvidScript 2.0 常驻编译守护进程 (纯内存零 JSON 落盘)"]
        Roslyn["标准 Roslyn (csc) 增量编译\n+ 微型 WASM-Native CoreLib"]
        CIL["ECMA-335 CIL + PDB (内存流)"]
        Lower["CIL -> WasmGC + Wasm Exceptions\n结构化控制流 (br_table) + DWARF"]
        Mock["离线 Mock-UE 极速单测沙箱 (<500ms)"]
        Roslyn --> CIL --> Lower
        Lower --> Mock
    end

    subgraph UE["Unreal Engine 5.8 纯插件运行时 (无引擎魔改)"]
        DynUClass["Editor: 动态 UAvidScriptDynamicClass\n(动态 FProperty/UFunction + Reinstancer 零重启热更)\nShipping: 可选静态 AOT Shell"]
        AutoRefl["全量自动 UE 反射生成器\n(64-bit LWC · FHitResult · 全容器 · 零 Release)"]
        FFI["泛化高速 FFI\n(签名族直连 Thunk · Blittable 零拷贝 · Batch Lane)"]
        Sandbox["事务热更 & 安全边界\n({Slot,Gen} ObjectHandle · Epoch 熔断 · 回滚)"]
        VM["统一 Wasmtime v45 分层执行引擎\nEditor: Winch/Cranelift JIT · Shipping: 全平台静态 AOT (.o/.a)\n原生 WasmGC(DRC) + Wasm Exceptions + Component Model"]
    end

    CS --> Roslyn
    Rust --> VM
    IDE <--> Daemon
    IDE <--> VM
    MCP <--> Daemon
    MCP <--> UE
    Lower -- "内存 IPC (<300ms)" --> VM
    AutoRefl --> Roslyn
    DynUClass <--> FFI <--> Sandbox <--> VM
```

---

## 3. 六大核心技术决策（已冻结）

### 决策 1：废弃自研 C# 语义子集，采用“标准 Roslyn CIL → WasmGC + Wasm Exceptions”
- **核心原理**：让工业级 Roslyn (`Microsoft.CodeAnalysis.CSharp`) 承担 100% C# 12/13 语法解析、类型检查、泛型约束、模式匹配、闭包提升、`foreach`、`using`、以及 **`async/await` 状态机生成**，在内存中直接发射标准 **ECMA-335 CIL PE + Portable PDB**。
- **零 36 MB JSON、零 59/43 版本树**：AvidScript 2.0 编译器通过 `System.Reflection.Metadata` 直接从内存 PE 读取 CIL 指令与元数据，单遍降低为紧凑的标准 **WasmGC + Wasm Exceptions + `br_table`** 二进制模块。
- **WasmGC（Wasmtime DRC）彻底替代 Host C++ 托管堆**：
  - C# 类、数组、字符串、闭包、`List<T>`、`Dictionary<K,V>`、`Task<T>` 全部映射为原生 **WasmGC `struct` / `array`** 对象，保留在 VM 内部，采用 Wasmtime 内置的 **Deferred Reference Counting（DRC）低延迟 GC**（无长停顿 STW，且对象分配与字段读写均为单条本地机器指令，**0 次 Host FFI 穿越**）。
  - 类继承与虚分派通过 WasmGC **subtyping (`sub` / `ref.cast` / `call_ref` vtable struct)** 原生表达；泛型采用按需单态化（值类型精准布局、引用类型共享或特化）。
- **原生 Wasm Exceptions 替代 SRet Outcome 重写**：
  - C# `throw` / `try` / `catch` / `finally` 直接编译为标准 WASM `tag` + `try_table` + `throw` + `throw_ref`（配合 `finally` 块统一出口），彻底消除 `CSharpLanguageOutcomeRewriter` 的全调用图 ABI 污染。
- **微型 WASM-Native CoreLib（`AvidScript.CoreLib`）**：
  - 提供零 CLR 依赖的最小核心基类库：`Object`、`String`、`Exception` 继承树、`Array`、`List<T>`、`Dictionary<K,V>`、`Span<T>`、`Task` / `Task<T>` / `AsyncTaskMethodBuilder<T>`、`CancellationToken` / `CancellationTokenSource`。
  - 因为 `AsyncTaskMethodBuilder<T>` 是标准 C# 编译器协议，**所有标准 `async Task<T>`（包括 `catch`/`finally` 内 `await`、嵌套异常、取消传播）由 Roslyn 自动生成状态机并直接执行**，编译器无需一行手写异步 CFG 降级逻辑！
- **控制流代码生成**：使用结构化分支与 `br_table` 块分派，彻底取代 1.x 的线性 `if (pc == k)` 大循环。

### 决策 2：统一 Wasmtime v45 分层执行引擎（淘汰 WAMR 解释器包袱）
- **Editor 热更层**：使用 Wasmtime **Winch**（单遍毫秒级编译）或 Cranelift 快速模式 + **Pooling Allocator**，实现毫秒级模块实例化与热替换。
- **Production / Shipping 层**：使用 Wasmtime **Cranelift 优化 AOT** + `WASMTIME_FEATURE_ALL_ARCH`：
  - Win64 提供通用 `x86-64` 基线与 `x86-64-v3` 双档（解除硬性 AVX2 CPU 门槛）；
  - Android (`aarch64-linux-android`) 与 iOS (`aarch64-apple-ios`) 及主机采用 **静态原生 AOT 目标文件（`.o`/`.a`）直接链接进游戏可执行文件**，彻底解决 iOS 禁止 JIT 与 WAMR 解释器慢 60 倍的问题；
  - 保留 **Pulley** 作为极端受限环境的便携回退，退役独立 WAMR 维护成本。

### 决策 3：纯插件运行时动态 `UClass`（零重启结构热重载，不魔改 UE 源码）
- **Editor 开发期**：新增 `UAvidScriptDynamicClass : public UBlueprintGeneratedClass`（运行时动态反射合成），通过 UE 5.8 公开 `CoreUObject` / `UnrealEd` API 完成：
  1. 根据编译器导出的精简类型元数据（类名、父类、类标志、`FProperty` 列表、`UFunction` 签名与 RPC/Blueprint 标志、默认属性值）动态创建/重建 `UAvidScriptDynamicClass`、`FProperty`、`UFunction`（`SetNativeFunc` 绑定统一高速分发器，正确 Root 防 GC）、`Bind()`、`StaticLink(true)`、`AssembleReferenceTokenStream()`、`SetUpRuntimeReplicationData()`；
  2. 结构变更时（增/删/改 `[UProperty]`、`[UFunction]`、默认值、组件或 Blueprint 子类），通过 **`FBlueprintCompileReinstancer` / `ReplaceInstancesOfClass`** 原地迁移关卡与 PIE 中已有实例状态并刷新依赖蓝图节点——**无需 UHT、无需 UBT 重编 C++、无需重启 Editor**！
  3. 仅修改方法体时走轻量 **WASM 字节码原子替换**（< 300ms 生效，保留实例字段与蓝图引用）。
- **Shipping 发布期**：可选继续使用动态类（零 C++ 生成负担），或对热路径关键类一键生成静态 C++ AOT Shell，兼顾极限启动速度与性能。

### 决策 4：全量自动 UE 反射 + 64-bit LWC + 统一 OOP 模型 + 零手动 `Release()`
- **零手工 Profile Allowlist**：Editor 后台按模块自动扫描全部引擎与项目 `UCLASS` / `USTRUCT` / `UENUM` / `UINTERFACE` / `Delegate`，增量生成强类型 C# Stub（支持类继承体系，彻底消灭手工逐层向上转型）。
- **完整 UE5 类型覆盖**：
  - 原生 64-bit `double` LWC `FVector` / `FRotator` / `FTransform` / `FQuat`（Blittable 零拷贝布局）；
  - 支持含 `FString`/`FName`/`FText`/`TArray`/`TMap`/`TSet`/`TWeakObjectPtr` 的任意复合 `UStruct`（**`FHitResult`、`FGameplayTag` 开箱即用**）；
  - 支持含 `UObject*` 的 `TArray`/`TMap`/`TSet`（通过 `{Slot, Generation}` 安全句柄自动映射）；
  - **消灭所有手工 `Release()`**：临时 UE 句柄/容器/文本通过 WasmGC 生命周期或帧级 Scoped Arena 自动释放；
  - **统一 OOP 语法**：全部脚本统一为继承 UE 类的普通 C# 类（`class AMyActor : AActor`），彻底退役 `[UnmanagedCallersOnly]` 静态类双轨制。
- **泛化高速 FFI**：以**签名族通用 Thunk + Blittable 零拷贝共享内存视图 + Batch/ECS 数据通道**统一取代 1.x 的 23 个手写 C trampoline 特例与 22 版 Descriptor 代码，让常规 Gameplay 代码普享高性能。

### 决策 5：标准 IDE 与多语言生态（Roslyn Analyzer + DAP + WIT Component Model）
- **编辑期实时诊断**：随工作区自动挂载 **Roslyn Analyzer + Source Generator**，在 VS Code / Rider 键入时即标红非 Game Thread 调用、无效复制标志、不安全生命周期捕获。
- **标准 DAP 调试器**：结合 Wasmtime `debug_info` / DWARF 与轻量 DAP Server，提供 VS Code / Rider 一键 F5 附加、条件断点、Step Over/Into/Out、完整调用栈、异步因果链与 UE 对象属性检视。
- **WASM Component Model (WIT)**：直接复用 Wasmtime v45 内置的 `WASMTIME_FEATURE_COMPONENT_MODEL`，用标准 `.wit` 接口实现 **C# + Rust 高性能计算模块** 的类型安全双向互操作，不造私有跨语言 JSON 协议。

### 决策 6：原生 AI-Friendly（AI-Native）架构设计（对标并超越 Puerts & AngelScript 的杀手锏）
| AI-Native 支柱 | 具体设计 | 对 AI 编程代理的价值 |
|---|---|---|
| **1. 零方言幻觉陷阱** | 100% 标准 C# + 全量自动 UE API + 统一 OOP 类继承 | AI 按训练先验写出的自然 C# 代码一次编译通过，不再反复撞上隐藏子集报错 |
| **2. 内置 UE Runtime MCP / CLI Bridge** | 插件内置轻量本地 IPC/MCP 服务，暴露 4 个核心能力：<br>• `ue_reflect_query(class/struct/bp)`：按需查真实项目反射与蓝图资产签名（无需塞几十 MB 头文件进上下文）<br>• `script_reload()`：亚秒级增量编译热更，返回结构化 JSON 诊断 + 精确行号 + 修复候选<br>• `pie_eval_probe(expr/assert)`：在运行中 PIE 安全执行只读/受控断言探针<br>• `runtime_inspect(actor/errors/perf)`：抓取带源码映射的异常因果栈与帧耗时火焰图 | 让 AI 形成“查反射 → 写脚本 → <300ms 热更 → 跑 PIE 断言 → 读结构化错误自愈”的完整自动闭环 |
| **3. 离线 Mock-UE 极速验证器** | 编译守护进程内置无 Editor 的 Headless Mock-UE 执行器 | 无需启动 20 秒 / 2 GiB 的 UE Editor，**<500ms** 内完成编译 + 行为单测 |
| **4. 永不崩 Editor 的沙箱安全气囊** | WASM 内存隔离 + `{Slot, Generation}` 句柄 + Epoch 死循环熔断 + 原子事务回滚 | AI 自主高频改码就算写出死循环、空指针或逻辑崩坏，**UE Editor 零崩溃**，自动回滚旧版本并吐出诊断包 |

---

## 4. 竞品全面对标目标（AvidScript 2.0 vs Puerts vs Unreal AngelScript）

| 维度 | Unreal AngelScript | Tencent Puerts | **AvidScript 2.0 目标** |
|---|---|---|---|
| **引擎侵入性** | 需维护 100+ 处 UE 源码补丁 | 纯插件 | **纯插件（零引擎魔改）** |
| **语言与 AI 语料** | AngelScript（小众语法） | TypeScript（丰富） | **标准 C# 12/13 + 可选 Rust WIT（顶流语料 + 强类型）** |
| **热重载速度（方法体）** | 100–300 ms | 100–500 ms | **≤ 300 ms（纯内存常驻 Daemon）** |
| **结构热重载（增改属性/函数）** | 免重启 Editor | 动态类免重启 | **纯插件动态 `UClass` + Reinstancer 免重启 Editor** |
| **Crash 隔离安全** | 共享进程内存（易崩 Editor） | V8 崩溃/野指针风险 | **WASM 内存沙箱 + Epoch 熔断 + 事务回滚（永不崩 Editor）** |
| **UE FFI & 玩法性能** | Editor VM 快 / Shipping 转 C++ | V8 JIT 快 / FFI 偏贵 | **Wasmtime Cranelift AOT + Blittable 零拷贝 + Batch Lane（超越 Puerts，Shipping 逼近原生）** |
| **全平台（含 iOS/主机）** | 静态转译 C++ | QuickJS / V8 jitless | **Wasmtime 全架构静态 AOT `.o`/`.a`（零 JIT 依赖）** |
| **AI-Native 闭环** | 无原生 MCP/离线沙箱 | 无原生 MCP/沙箱回滚 | **内置 UE MCP Bridge + 离线 Mock-UE + 结构化自愈诊断** |

---

## 5. 分阶段落地与立即验证的 Spike 门槛

- **Stage 0（已完成）**：现代化 `AGENTS.md`、退役 1 MB 旧 Harness 与失效 Phase 状态机、落地统一可执行 `Build/Verify.ps1`、清理 110 个死 worktree 与历史临时垃圾。
- **Stage 1（当前执行 — 双核心原型实证）**：
  - **Spike #1（`Tools/AvidScript2.Compiler`）**：从零构建标准 **Roslyn CIL → WasmGC + Wasm Exceptions** 内存直通编译器与微型 CoreLib，实测编译真实标准 C#（类继承、虚方法、`List<T>`、泛型、嵌套 `try/catch/finally`、**含 `catch`/`finally` 内 `await` 的通用 `async Task<T>`**），用 Node/V8 与 Wasmtime 实跑对比 .NET Oracle，硬门槛：**增量编译 < 300ms、WASM 体积比 1.x P66.C26 的 6.9 MB 缩小 100× 以上（< 64 KB）**。
  - **Spike #2（`Source/AvidScriptDynamicTypes`）**：在 UE 5.8 中以纯插件实现 `UAvidScriptDynamicClass : UBlueprintGeneratedClass` 动态类/属性/函数构建与结构变更热重建（含 GC Root 安全与实例迁移），通过 no-clean UBT 编译与真实 UE 5.8 Automation 验证。
- **Stage 2（核心替换与大瘦身）**：上线常驻 Compiler Daemon + 全量自动 UE 反射生成器 + 64-bit LWC + 泛化高速 FFI，全面删除 1.x 的 Semantic v1–v59 / IR v1–v43 / Descriptor v2–v22 / Host 序列化托管堆与上帝文件，将生产模块与 Benchmark/Demo 彻底解耦。
- **Stage 3（次世代体验与发布验收）**：DAP 调试 + Roslyn Analyzer + 内置 UE Runtime MCP Bridge + WIT C#/Rust 互通 + Win64/Android/iOS 静态 AOT + 同引擎同语义三方正式对测。
