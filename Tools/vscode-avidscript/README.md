# AvidScript 2.2 for Unreal Engine (VS Code Extension)

面向 **Unreal Engine 5.8 + AvidScript 2.2（C# 12 → WasmGC）** 的官方零外部依赖 VS Code 扩展（`avidscript.avidscript-ue`）。扩展采用纯 CommonJS Node 实现，无需 `npm install`，直接对接真实的 `AvidScript2.Compiler.dll` CLI/DAP/MCP 与 UE 5.8 编辑器回环 HTTP Bridge。

## 核心能力

1. **WasmGC 标准 DAP 调试器（`type: "avidscript"`）**
   - 通过 `DebugAdapterExecutable` 直接以 stdio 启动 `dotnet <AvidScript2.Compiler.dll> dap`，支持 C# 行断点、调用栈、单步（Step In / Over / Out）与变量检查。
   - 支持直接按 `F5` 调试当前打开的 `.cs` 脚本，或在 `.vscode/launch.json` 中配置 `file` / `export` / `source` / `compilerDllPath`。
2. **离线编译与 Roslyn / UE 语义诊断（`avidscript.checkOffline` + 保存自动检查）**
   - 调用 `dotnet <AvidScript2.Compiler.dll> check <path>`（无需启动 UE Editor），将 `CS*` 与 `AVID001`–`AVID006` 诊断直接映射为 VS Code `DiagnosticCollection` 波浪线与 Problems 面板条目。
   - 默认开启保存时自动检查（`avidscript.autoCheckOnSave`），自动跳过 `*.Build.cs`、`*.Target.cs`、`*.g.cs`、`Generated/`、`obj/`、`bin/` 及编译器源码目录。
3. **实时 UE 5.8 编辑器热重载（`avidscript.hotReloadUe`）**
   - 向 UE 编辑器回环 HTTP Bridge（`POST http://127.0.0.1:19847/avidscript/tool`，`tool: "script_reload"`）发送当前 C# 源码，事务式编译热更动态 `UClass`，弹窗显示 `compile_roundtrip_ms` / `reload_ms` 及结构变更状态，并同步刷新诊断波浪线。
4. **强类型 UE C# 反射 Stub 刷新（`avidscript.generateStubs`）**
   - 向 `POST /avidscript/tool`（`tool: "generate_stubs"`）请求实时 UE 5.8 反射元数据，将生成的强类型 C# Stub 写入工作区（默认 `Generated/UnrealEngine.g.cs`）。
5. **实时 UE 运行时状态检查与状态栏指示器（`avidscript.inspectRuntime`）**
   - 状态栏实时轮询 `GET /avidscript/health` 显示 UE Bridge 连接状态；点击或执行命令调用 `POST /avidscript/tool`（`tool: "runtime_inspect"`），在 Output 面板展示已加载模块、动态 `UClass` 列表及活跃 `ObjectRegistry` 句柄数。
6. **一键生成 AI-Native MCP 配置（`avidscript.writeMcpConfig`）**
   - 在工作区生成或无损合并 `.vscode/mcp.json`，以标准 stdio 模式挂载 `dotnet <AvidScript2.Compiler.dll> mcp --ue-url <ueBridgeUrl>`（携带进程级安全 `.NET` 环境变量，不写入个人本机路径），供 VS Code / Copilot / Cursor / Claude / T3 等 AI 代理直接使用全部 8 项 AvidScript MCP 工具。
7. **任务问题匹配器（`$avidscript`）**
   - 贡献 `problemMatchers` 中的 `$avidscript`，可在 `.vscode/tasks.json` 中直接解析 `File(line,col): error AVID001: ...` 与 `CS*` 输出。

## 安装 `.vsix`

```bash
code --install-extension Plugins/AvidScript/Tools/vscode-avidscript/dist/avidscript-ue-2.2.0.vsix
```

## 调试配置示例（`.vscode/launch.json`）

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "type": "avidscript",
      "request": "launch",
      "name": "AvidScript 2.2: Debug Active C# Script",
      "file": "${file}",
      "export": "main"
    }
  ]
}
```

## 配置项

| 设置键 | 默认值 | 说明 |
| --- | --- | --- |
| `avidscript.compilerDllPath` | `""` | `AvidScript2.Compiler.dll` 路径；留空时自动探测 `Plugins/AvidScript/Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll` 与 `Tools/AvidScript2.Compiler/bin/Release/net8.0/AvidScript2.Compiler.dll` |
| `avidscript.ueBridgeUrl` | `http://127.0.0.1:19847` | UE 5.8 编辑器回环 HTTP Bridge 地址（`/avidscript/health` 与 `/avidscript/tool`） |
| `avidscript.autoCheckOnSave` | `true` | 保存玩法 `.cs` 文件时自动执行离线检查并更新诊断波浪线 |
| `avidscript.dotnetPath` | `""` | 可选 `dotnet` 宿主路径；留空时在 Windows 上优先检测 `%USERPROFILE%\.dotnet\dotnet.exe`，否则使用 `PATH` 中的 `dotnet` |
| `avidscript.moduleId` | `DefaultWorkspace` | 热重载时传递给 UE 编辑器的目标模块 ID |
| `avidscript.stubTypes` | `["Actor", "SceneComponent", "Pawn", "Character"]` | 生成 UE C# Stub 时的默认反射类型列表 |
| `avidscript.stubOutputPath` | `Generated/UnrealEngine.g.cs` | 生成的 UE C# Stub 保存路径（相对工作区根目录） |
| `avidscript.statusPollIntervalMs` | `10000` | UE Bridge 状态栏健康检查轮询间隔（ms，`0` 表示关闭轮询） |

## 打包与自动化验证

打包确定性 OPC `.vsix`（PowerShell 7，无第三方依赖）：

```powershell
pwsh -NoProfile -File Plugins/AvidScript/Tools/vscode-avidscript/package-vsix.ps1
```

运行零依赖 Node 自动化验证（Manifest 校验、Mock VS Code 激活与释放、DAP 工厂、诊断解析、本地回环 HTTP Bridge 集成、`.vscode/mcp.json` 生成、`.vsix` OPC 归档完整性与隐私扫描）：

```bash
node Plugins/AvidScript/Tools/vscode-avidscript/test-extension.mjs
```
