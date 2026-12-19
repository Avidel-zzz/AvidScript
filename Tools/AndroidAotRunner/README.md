# Android ARM64 Zero-JIT AOT Verification Runner

本目录包含 AvidScript 2.2 在真实 Android ARM64 设备上验证 Wasmtime `v45.0.0-avidscript.3` Zero-JIT `.cwasm` 反序列化与运行的原生 NDK 工具链。

## 为什么需要 `v45.0.0-avidscript.3` Android 预编译库

Wasmtime v45 在 `Module::deserialize` 时会严格校验编译期与运行期的 `Tunables`（包括 `concurrency_support` 与 `inlining` 策略）。官方 `v45.0.0` Android release 默认启用 `component-model-async`（导致 `concurrency_support = true`）且不包含 `avidscript_wasmtime_config_compiler_inlining_set`，无法直接反序列化由 Win64 `v45.0.0-avidscript.3` `FAvidScriptAotPrecompiler` 交叉编译出的 `.cwasm` 产物。

因此，本目录提供 `BuildAndroidWasmtime.ps1`，使用与 Win64 完全相同的锁定源码与 `avidscript-wasmtime-v45-inlining.patch` 交叉编译 `aarch64-linux-android` 静态库到 `Source/ThirdParty/Wasmtime/installed/Android/arm64/v45.0.0-avidscript.3/`（已由 `.gitignore` 忽略，不提交大二进制）。

## 使用方式

1. 交叉编译 Android ARM64 `v45.0.0-avidscript.3`（本地缓存存在时仅首次需要）：

```powershell
pwsh -NoProfile -File Plugins/AvidScript/Tools/AndroidAotRunner/BuildAndroidWasmtime.ps1
```

2. 连接 Android ARM64 真机并运行完整 Zero-JIT 验证（自动编译 C# 12 测试模块、交叉预编译 `aarch64-linux-android` `.cwasm`、NDK 构建 runner、`adb push` 到 `/data/local/tmp/avidscript_android_verify/`、真机执行并自动清理）：

```powershell
pwsh -NoProfile -File Plugins/AvidScript/Build/VerifyAndroidDevice.ps1 [-Json]
```

## 验证覆盖项（10 项）

- ELF64 `EM_AARCH64` 预编译镜像头校验
- Zero-JIT `.cwasm` 反序列化耗时（无运行时 Cranelift JIT）
- 跨架构 Fail-Closed 安全校验（在 ARM64 上拒绝 Win64 `x86_64` `.cwasm`）
- 33 个 UE Host FFI 导入绑定与实例化耗时
- WasmGC 类/继承/虚调用、`List<T>`、`Dictionary<string, int>` 与 C# 12 字符串插值
- Wasm 3.0 异常（嵌套 `try`/`catch`/`finally` + 精确异常类型分发）
- `async Task<T>` + `await Task.DelayTicks` + 跨 `await` 异常处理
- Host FFI 双向同步（`int`/`float`/`UTF-16 string` 属性 + 64 位 LWC `double` `FVector`）
- 100k LCG 计算与原生 ARM64 C++ 逐比特一致校验及中位耗时对比
- 4,000 次 WasmGC 对象分配压测 + DRC GC 回收验证
