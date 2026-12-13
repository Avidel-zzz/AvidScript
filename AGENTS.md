# AvidScript Agent Guide

本文件是 `Plugins/AvidScript` 的唯一常驻指令，只保留无法从代码直接推导的环境真相、不可妥协的工程边界与真实高频踩坑。无需任何强制 `bootstrap` 或人工路由仪式。

## 仓库与工具链真相

| 项目 | 固定值 / 规则 |
| --- | --- |
| Git 根目录 | `Plugins/AvidScript`（默认分支 `main`）；上级 `AvidTPSTemplate` 不是插件 Git 根 |
| Unreal Engine | 源码版 UE 5.8，引擎根固定为 `C:\UnrealEngine`，宿主工程 `../../AvidTPSTemplate.uproject` |
| PowerShell | 自动化与构建脚本固定使用 PowerShell 7（`pwsh -NoProfile`） |
| .NET SDK | 使用 `%USERPROFILE%\.dotnet\dotnet.exe`；`global.json` 锁定 `8.0.416`（子进程必须设置插件根 `WorkingDirectory` 以命中 `global.json`） |
| 统一验证入口 | `pwsh -NoProfile -File Build/Verify.ps1 -Scope <Hygiene\|Managed\|Native\|Automation> [-Json]` |

### .NET 进程级环境安全（强制）

启动任何 `.NET` 构建或自执行测试前，仅在**当前进程**设置以下变量（禁止写入用户/机器永久环境变量，临时缓存放仓库外）：

```powershell
$env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = '0'
$env:DOTNET_NOLOGO = '1'
$env:DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE = 'true'
$env:DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK = '1'
$env:DOTNET_GENERATE_ASPNET_CERTIFICATE = '0'
```

- 构建与测试采用单节点无常驻服务参数：`--disable-build-servers -m:1 -nodeReuse:false -p:UseSharedCompilation=false`。
- 共享同一 `obj` 的 `.NET` 测试项目须串行运行；`OutputType=Exe` 的自执行测试必须使用 `dotnet run` 并核对自报 `passed/total`（静默 `dotnet test` 不算通过）。

## UE 5.8 构建与验证边界

- **禁止清理构建**：默认使用 `no-clean`、`-WaitMutex`、`-NoHotReloadFromIDE`。不得清理 `Binaries/`、`Intermediate/`、`Saved/`、`DerivedDataCache/` 或 Editor target 来“修构建”。隔离构建后先恢复 canonical Editor target 再核对 `BuildId`。
- **聚焦 Runtime Automation**：使用已有 Editor 二进制，不涉及平台 SDK / Cook / Shipping 时仅在进程级设置 `UE_SKIP_UBT_SDK_SETUP=1`（防止 UE 5.8 启动期触发 `Build.bat` 并发拉起 MSBuild）。
- **Automation 证据**：每个 Editor 进程只传一个 `Automation RunTests <Prefix>` 过滤器与唯一 `-abslog`，同时核对 `Found == Completed == Succeeded`、`Failed == 0`、队列清空与退出码为 0。构建和 Automation 不能替代 PIE、网络、视觉或 Shipping 人工验收。
- **进程树与安全**：不结束用户的 Unreal Editor 或外部编译器进程；任务级内存/超时保护须覆盖完整子进程树，超限时仅终止本任务创建的子进程。

## 安全与工作树纪律

- 工作树可能并存用户未提交改动与进行中的实验分支：**默认保留全部无关脏文件**，禁止回退、覆盖或顺手格式化无关文件。
- 禁止使用 `git reset --hard`、`git checkout --`、`git clean`、rebase 或 force-push，除非用户明确授权具体目标。
- 提交必须使用**精确路径白名单**并核对 staged diff；禁止提交密钥、凭据、`C:\Users\<name>\` 个人路径、构建缓存或日志。未收到明确提交/推送授权时不主动 push。
- 面向人阅读的架构、设计与交付文档默认使用中文，代码标识符、路径、命令与日志保持原语言；README 声明必须与当前真实可复现状态一致。

## 架构方向与模块导航

本仓库当前为 **AvidScript 2.0** 纯净主线（历史 1.x Phase 1–66 代码已完整归档于 Git Tag `archive/v1-final`）：以**纯插件零引擎魔改、Wasmtime v45 原生 WasmGC/Exceptions 沙箱、标准 C# 完整语义（CIL→WasmGC）、运行时动态 `UClass` 结构热重载、亚秒级编译体验与 AI-Native 闭环**为核心目标，全面对标并超越 Puerts 与 Unreal AngelScript。

- **AvidScript 2.0 核心架构 RFC**：[Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md](Docs/AvidScript2/RFC-001_AvidScript_2_0_Architecture.md)
- **核心模块**：`Source/AvidScriptCore`（基础件）→ `Source/AvidScriptVM`（Wasmtime v45 隔离层）→ `Source/AvidScriptRuntime`（动态 `UClass` + 安全句柄表）→ `Source/AvidScriptEditor`（Reinstancer 热重载与编辑器工具）；`Tools/AvidScript2.Compiler`（标准 CIL→WasmGC 内存编译器）。

### 不可妥协的系统底线

1. **安全隔离**：`ObjectHandle` 绝非裸 `UObject*`；跨边界访问必须校验 registry、代际、类型、World、Game Thread 与生命周期，异常输入一律 fail-closed。
2. **依赖单向与 VM 隔离**：Runtime/Bindings 不泄漏具体 VM（Wasmtime/WAMR）实现类型，Runtime 不依赖 Editor-only API，保留 Packaged/Mobile/AOT 边界。
3. **无手工逐 API 包装**：UE 反射 API 统一由自动反射生成器与签名族高速通道驱动，不在运行时热路径做字符串查找或每调用分配。
4. **事务式热重载**：候选加载、校验、迁移与提交保持原子性；任何脚本错误或候选失败均安全回滚，绝不拖垮 UE Editor。

## UE 5.8 与 AvidScript 真实高频踩坑（Top 10）

1. **Unity Build 重定义**：UE C++ 会合并翻译单元，私有 helper 须使用领域限定名；同一命名空间下的匿名命名空间不能防跨 `.cpp` 冲突。
2. **跨模块 `dllimport`**：头文件内联跨模块 accessor 缺失 `.cpp` 导出定义会导致链接失败；修改公共 Runtime 结构体布局后须增量重链 Editor。
3. **零帧 `UFunction` 崩溃**：无参无返回值 `UFunction` 的 `ParmsSize == 0`，不可传 `nullptr` 给 `UStruct::InitializeStruct`；`FrameSize == 0` 时 `ProcessEvent` 直接传 `nullptr`。
4. **动态反射对象防 GC**：挂载到常驻/Disregard-for-GC `UClass::FuncMap` 的动态 `UFunction` 或反射对象必须正确 Root / Outer 归属，否则 GC 回收引发悬空崩溃。
5. **UE 5.8 `UObject` 抽象基类**：测试不可直接 `NewObject<UObject>()`（带 `CLASS_Abstract`）；`UBlueprint::GeneratedClass` 是 `TSubclassOf`，传给模板前调用 `.Get()`。
6. **Windows SHA-256 坑**：`FPlatformMisc::GetSHA256Signature` 在 Windows 上会触发断言，使用项目自身 SHA-256 实现。
7. **UBT `.Build.cs` JSON 解析**：UE 5.8 内置 .NET 10 RulesAssembly 与 `System.Text.Json` 存在引用冲突，`.Build.cs` 统一使用 `EpicGames.Core.JsonObject`。
8. **UAT 磁盘不足伪成功**：低磁盘空间下 `RunUAT` 可能返回退出码 `0` / `BUILD SUCCESSFUL` 但截断 `.ucas`，打包验证必须校验实际产物完整性。
9. **常驻编译进程锁句柄**：常驻 `CSharpCompilerWorker` 会锁定输出 DLL 与重定向日志句柄，更新/检查前先优雅停止。
10. **基准公平性**：性能比较必须冻结 workload、运行模式、warmup、样本与正确性断言；绝不关闭安全/代际检查换取跑分，也不把微基准包装成全面领先。
