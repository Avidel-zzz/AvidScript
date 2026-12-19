[CmdletBinding()]
param(
    [string]$DeviceSerial = '',
    [string]$AndroidSdkRoot = '',
    [string]$AndroidNdkRoot = '',
    [int]$AndroidApiLevel = 28,
    [switch]$KeepDeviceFiles,
    [switch]$Json
)

$ErrorActionPreference = 'Stop'
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = [System.IO.Path]::GetFullPath((Split-Path -Parent $ScriptDir))

function Initialize-SafeDotnetEnv {
    $env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = '0'
    $env:DOTNET_NOLOGO = '1'
    $env:DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE = 'true'
    $env:DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK = '1'
    $env:DOTNET_GENERATE_ASPNET_CERTIFICATE = '0'
}

function Resolve-AndroidSdkRoot {
    param([string]$Explicit)
    $Candidates = [System.Collections.Generic.List[string]]::new()
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) { $Candidates.Add($Explicit) }
    if (-not [string]::IsNullOrWhiteSpace($env:ANDROID_SDK_ROOT)) { $Candidates.Add($env:ANDROID_SDK_ROOT) }
    if (-not [string]::IsNullOrWhiteSpace($env:ANDROID_HOME)) { $Candidates.Add($env:ANDROID_HOME) }
    $LocalSdk = Join-Path ([System.Environment]::GetFolderPath('LocalApplicationData')) 'Android\Sdk'
    $Candidates.Add($LocalSdk)
    $Candidates.Add('D:\Android\Sdk')
    $Candidates.Add('C:\Android\Sdk')

    foreach ($Candidate in $Candidates) {
        $Adb = Join-Path $Candidate 'platform-tools\adb.exe'
        if (Test-Path -LiteralPath $Adb -PathType Leaf) {
            return [System.IO.Path]::GetFullPath($Candidate)
        }
    }
    throw 'Android SDK (platform-tools/adb.exe) not found. Set ANDROID_SDK_ROOT or pass -AndroidSdkRoot.'
}

function Resolve-AndroidNdkRoot {
    param(
        [string]$Explicit,
        [Parameter(Mandatory = $true)][string]$SdkRoot
    )
    $Candidates = [System.Collections.Generic.List[string]]::new()
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) { $Candidates.Add($Explicit) }
    if (-not [string]::IsNullOrWhiteSpace($env:ANDROID_NDK_ROOT)) { $Candidates.Add($env:ANDROID_NDK_ROOT) }
    if (-not [string]::IsNullOrWhiteSpace($env:NDKROOT)) { $Candidates.Add($env:NDKROOT) }

    $NdkBase = Join-Path $SdkRoot 'ndk'
    if (Test-Path -LiteralPath $NdkBase -PathType Container) {
        $InstalledNdks = @(Get-ChildItem -LiteralPath $NdkBase -Directory | Sort-Object Name -Descending)
        foreach ($Dir in $InstalledNdks) {
            $Candidates.Add($Dir.FullName)
        }
    }

    foreach ($Candidate in $Candidates) {
        $ToolDir = Join-Path $Candidate 'toolchains\llvm\prebuilt\windows-x86_64\bin'
        if (Test-Path -LiteralPath $ToolDir -PathType Container) {
            return [System.IO.Path]::GetFullPath($Candidate)
        }
    }
    throw 'Android NDK (toolchains/llvm/prebuilt/windows-x86_64/bin) not found. Set ANDROID_NDK_ROOT or pass -AndroidNdkRoot.'
}

function Resolve-DeviceSerial {
    param(
        [Parameter(Mandatory = $true)][string]$AdbPath,
        [string]$Explicit
    )
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) {
        return $Explicit
    }
    $Lines = @(& $AdbPath devices)
    foreach ($Line in $Lines) {
        if ($Line -match '^([^\s]+)\s+device\b') {
            return $Matches[1]
        }
    }
    throw 'No connected authorized Android ADB device found. Connect an ARM64 Android device with USB debugging enabled.'
}

function Invoke-Adb {
    param(
        [Parameter(Mandatory = $true)][string]$AdbPath,
        [Parameter(Mandatory = $true)][string]$Serial,
        [Parameter(Mandatory = $true)][string[]]$Arguments
    )
    $Out = & $AdbPath -s $Serial @Arguments 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "adb failed (exit $LASTEXITCODE): $($Out -join "`n")"
    }
    return @($Out)
}

function Invoke-WasmtimeAotPrecompile {
    param(
        [Parameter(Mandatory = $true)][string]$WinWasmtimeDll,
        [Parameter(Mandatory = $true)][byte[]]$WasmBytes,
        [Parameter(Mandatory = $true)][string]$TargetTriple
    )

    if (-not ('AvidScriptAndroidAotPrecompilerBridge' -as [type])) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static unsafe class AvidScriptAndroidAotPrecompilerBridge
{
    [StructLayout(LayoutKind.Sequential)]
    public struct WasmByteVec { public UIntPtr Size; public IntPtr Data; }

    private static IntPtr _lib;

    [DllImport("avidscript_wasmtime_aot")] private static extern IntPtr wasm_config_new();
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasm_config_delete(IntPtr cfg);
    [DllImport("avidscript_wasmtime_aot")] private static extern IntPtr wasmtime_config_target_set(IntPtr cfg, [MarshalAs(UnmanagedType.LPUTF8Str)] string target);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_strategy_set(IntPtr cfg, byte strategy);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_cranelift_opt_level_set(IntPtr cfg, byte level);
    [DllImport("avidscript_wasmtime_aot")] private static extern void avidscript_wasmtime_config_compiler_inlining_set(IntPtr cfg, byte mode);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_wasm_function_references_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_wasm_gc_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_wasm_exceptions_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_wasm_tail_call_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_config_epoch_interruption_set(IntPtr cfg, [MarshalAs(UnmanagedType.I1)] bool enable);
    [DllImport("avidscript_wasmtime_aot")] private static extern IntPtr wasm_engine_new_with_config(IntPtr cfg);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasm_engine_delete(IntPtr engine);
    [DllImport("avidscript_wasmtime_aot")] private static extern IntPtr avidscript_wasmtime_engine_precompile_module(IntPtr engine, byte* wasm, UIntPtr len, out WasmByteVec ret);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasm_byte_vec_delete(ref WasmByteVec vec);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_error_message(IntPtr err, out WasmByteVec msg);
    [DllImport("avidscript_wasmtime_aot")] private static extern void wasmtime_error_delete(IntPtr err);

    private static string ConsumeErr(IntPtr err)
    {
        wasmtime_error_message(err, out var vec);
        byte[] buf = new byte[(int)vec.Size];
        if (buf.Length > 0) Marshal.Copy(vec.Data, buf, 0, buf.Length);
        wasm_byte_vec_delete(ref vec);
        wasmtime_error_delete(err);
        return Encoding.UTF8.GetString(buf);
    }

    public static byte[] Precompile(string dllPath, byte[] wasmBytes, string triple)
    {
        if (_lib == IntPtr.Zero)
        {
            _lib = NativeLibrary.Load(dllPath);
            NativeLibrary.SetDllImportResolver(typeof(AvidScriptAndroidAotPrecompilerBridge).Assembly,
                (name, _, _) => name == "avidscript_wasmtime_aot" ? _lib : IntPtr.Zero);
        }
        IntPtr cfg = wasm_config_new();
        IntPtr err = wasmtime_config_target_set(cfg, triple);
        if (err != IntPtr.Zero)
        {
            wasm_config_delete(cfg);
            throw new InvalidOperationException("target_set failed: " + ConsumeErr(err));
        }

        // Exact mirror of FAvidScriptAotPrecompiler::ConfigureAotConfig
        wasmtime_config_strategy_set(cfg, 1);                      // WASMTIME_STRATEGY_CRANELIFT
        wasmtime_config_cranelift_opt_level_set(cfg, 1);           // WASMTIME_OPT_LEVEL_SPEED
        avidscript_wasmtime_config_compiler_inlining_set(cfg, 1);  // AVIDSCRIPT_WASMTIME_INLINING_ALL
        wasmtime_config_wasm_function_references_set(cfg, true);
        wasmtime_config_wasm_gc_set(cfg, true);
        wasmtime_config_wasm_exceptions_set(cfg, true);
        wasmtime_config_wasm_tail_call_set(cfg, true);
        wasmtime_config_epoch_interruption_set(cfg, true);

        IntPtr engine = wasm_engine_new_with_config(cfg);
        if (engine == IntPtr.Zero)
        {
            throw new InvalidOperationException("wasm_engine_new_with_config failed for " + triple);
        }
        try
        {
            WasmByteVec outVec;
            fixed (byte* p = wasmBytes)
            {
                err = avidscript_wasmtime_engine_precompile_module(engine, p, (UIntPtr)wasmBytes.Length, out outVec);
            }
            if (err != IntPtr.Zero)
            {
                throw new InvalidOperationException("precompile_module failed: " + ConsumeErr(err));
            }
            byte[] res = new byte[(int)outVec.Size];
            if (res.Length > 0) Marshal.Copy(outVec.Data, res, 0, res.Length);
            wasm_byte_vec_delete(ref outVec);
            return res;
        }
        finally
        {
            wasm_engine_delete(engine);
        }
    }
}
"@ -CompilerOptions '/unsafe'
    }

    return [AvidScriptAndroidAotPrecompilerBridge]::Precompile($WinWasmtimeDll, $WasmBytes, $TargetTriple)
}

$SdkRoot = Resolve-AndroidSdkRoot -Explicit $AndroidSdkRoot
$NdkRoot = Resolve-AndroidNdkRoot -Explicit $AndroidNdkRoot -SdkRoot $SdkRoot
$AdbPath = Join-Path $SdkRoot 'platform-tools\adb.exe'
$NdkClang = Join-Path $NdkRoot "toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android$AndroidApiLevel-clang++.cmd"
if (-not (Test-Path -LiteralPath $NdkClang -PathType Leaf)) {
    throw "Android NDK C++ compiler not found: $NdkClang"
}

$Serial = Resolve-DeviceSerial -AdbPath $AdbPath -Explicit $DeviceSerial

$WinWasmtimeDll = Join-Path $RepoRoot 'Source\ThirdParty\Wasmtime\installed\Win64\v45.0.0-avidscript.3\lib\wasmtime.dll'
if (-not (Test-Path -LiteralPath $WinWasmtimeDll -PathType Leaf)) {
    throw "Win64 Wasmtime v45.0.0-avidscript.3 DLL not found: $WinWasmtimeDll"
}

$AndroidWasmtimeRoot = Join-Path $RepoRoot 'Source\ThirdParty\Wasmtime\installed\Android\arm64\v45.0.0-avidscript.3'
$AndroidInclude = Join-Path $AndroidWasmtimeRoot 'include'
$AndroidStaticLib = Join-Path $AndroidWasmtimeRoot 'lib\libwasmtime.a'
if (-not (Test-Path -LiteralPath $AndroidStaticLib -PathType Leaf)) {
    throw "Android ARM64 Wasmtime v45.0.0-avidscript.3 static library not found: $AndroidStaticLib"
}

$RunnerCpp = Join-Path $RepoRoot 'Tools\AndroidAotRunner\AndroidAotRunner.cpp'
$WorkloadCs = Join-Path $RepoRoot 'Tools\AndroidAotRunner\AndroidVerifyWorkload.cs'
if (-not (Test-Path -LiteralPath $RunnerCpp -PathType Leaf)) { throw "Runner source missing: $RunnerCpp" }
if (-not (Test-Path -LiteralPath $WorkloadCs -PathType Leaf)) { throw "Workload C# missing: $WorkloadCs" }

$DotnetHost = Join-Path $env:USERPROFILE '.dotnet\dotnet.exe'
if (-not (Test-Path -LiteralPath $DotnetHost -PathType Leaf)) {
    throw "Pinned dotnet host not found: $DotnetHost"
}
Initialize-SafeDotnetEnv

$CompilerDll = Join-Path $RepoRoot 'Tools\AvidScript2.Compiler\bin\Release\net8.0\AvidScript2.Compiler.dll'
if (-not (Test-Path -LiteralPath $CompilerDll -PathType Leaf)) {
    $CompilerProj = Join-Path $RepoRoot 'Tools\AvidScript2.Compiler\AvidScript2.Compiler.csproj'
    Push-Location $RepoRoot
    try {
        & $DotnetHost build $CompilerProj -c Release --disable-build-servers -m:1 -nodeReuse:false -p:UseSharedCompilation=false | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Failed to build AvidScript2.Compiler (exit $LASTEXITCODE)" }
    }
    finally { Pop-Location }
}

# Query device identity
$Manufacturer = ((Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', 'getprop', 'ro.product.manufacturer')) -join '').Trim()
$Model = ((Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', 'getprop', 'ro.product.model')) -join '').Trim()
$DeviceCodename = ((Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', 'getprop', 'ro.product.device')) -join '').Trim()
$AndroidRelease = ((Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', 'getprop', 'ro.build.version.release')) -join '').Trim()
$AndroidSdkInt = ((Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', 'getprop', 'ro.build.version.sdk')) -join '').Trim()
$CpuAbi = ((Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', 'getprop', 'ro.product.cpu.abi')) -join '').Trim()

$TempDir = Join-Path ([System.IO.Path]::GetTempPath()) ('avidscript_android_verify_' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $TempDir | Out-Null
$DeviceDir = '/data/local/tmp/avidscript_android_verify'

try {
    # 1. Compile real AvidScript 2.1 C# 12 workload -> WasmGC .wasm
    $WasmPath = Join-Path $TempDir 'android_verify.wasm'
    Push-Location $RepoRoot
    try {
        $CompileOut = & $DotnetHost $CompilerDll compile $WorkloadCs $WasmPath 2>&1
        if ($LASTEXITCODE -ne 0) {
            throw "AvidScript2.Compiler failed (exit $LASTEXITCODE): $($CompileOut -join "`n")"
        }
    }
    finally { Pop-Location }
    $CompileMeta = ($CompileOut -join "`n") | ConvertFrom-Json
    $WasmBytes = [System.IO.File]::ReadAllBytes($WasmPath)

    # 2. Cross-precompile for AndroidArm64 (aarch64-linux-android) & Win64Baseline (negative test)
    $SwPre = [System.Diagnostics.Stopwatch]::StartNew()
    $Arm64CwasmBytes = Invoke-WasmtimeAotPrecompile -WinWasmtimeDll $WinWasmtimeDll -WasmBytes $WasmBytes -TargetTriple 'aarch64-linux-android'
    $SwPre.Stop()
    $PrecompileArm64Ms = [Math]::Round($SwPre.Elapsed.TotalMilliseconds, 2)

    $Win64CwasmBytes = Invoke-WasmtimeAotPrecompile -WinWasmtimeDll $WinWasmtimeDll -WasmBytes $WasmBytes -TargetTriple 'x86_64-pc-windows-msvc'

    $Arm64CwasmPath = Join-Path $TempDir 'android_verify.arm64.cwasm'
    $Win64CwasmPath = Join-Path $TempDir 'android_verify.win64.cwasm'
    [System.IO.File]::WriteAllBytes($Arm64CwasmPath, $Arm64CwasmBytes)
    [System.IO.File]::WriteAllBytes($Win64CwasmPath, $Win64CwasmBytes)

    # 3. Cross-compile native Android ARM64 verification runner with NDK
    $RunnerBin = Join-Path $TempDir 'avidscript_android_aot_runner'
    $SwBuild = [System.Diagnostics.Stopwatch]::StartNew()
    $BuildOut = & $NdkClang '-std=c++17' '-O2' '-ffunction-sections' '-fdata-sections' '-Wl,--gc-sections' `
        "-I$AndroidInclude" $RunnerCpp $AndroidStaticLib '-lm' '-ldl' '-llog' '-o' $RunnerBin 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "NDK clang++ build failed (exit $LASTEXITCODE): $($BuildOut -join "`n")"
    }
    $SwBuild.Stop()
    $RunnerBytes = (Get-Item -LiteralPath $RunnerBin).Length

    # 4. Push to physical Android ARM64 device and execute
    Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('shell', "rm -rf $DeviceDir && mkdir -p $DeviceDir") | Out-Null
    Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('push', $RunnerBin, "$DeviceDir/avidscript_android_aot_runner") | Out-Null
    Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('push', $Arm64CwasmPath, "$DeviceDir/android_verify.arm64.cwasm") | Out-Null
    Invoke-Adb -AdbPath $AdbPath -Serial $Serial -Arguments @('push', $Win64CwasmPath, "$DeviceDir/android_verify.win64.cwasm") | Out-Null

    $DeviceCmd = "chmod +x $DeviceDir/avidscript_android_aot_runner && $DeviceDir/avidscript_android_aot_runner --cwasm $DeviceDir/android_verify.arm64.cwasm --reject-cwasm $DeviceDir/android_verify.win64.cwasm --json"
    $RawRunOut = & $AdbPath -s $Serial shell $DeviceCmd 2>&1
    $DeviceExit = $LASTEXITCODE
    $RunJsonText = ($RawRunOut | ForEach-Object { $_.ToString() }) -join "`n"
    $DeviceResult = $RunJsonText | ConvertFrom-Json

    $Report = [ordered]@{
        ok = ($DeviceExit -eq 0) -and ($DeviceResult.ok -eq $true)
        device = [ordered]@{
            serial = $Serial
            manufacturer = $Manufacturer
            model = $Model
            codename = $DeviceCodename
            android_version = $AndroidRelease
            android_sdk = [int]$AndroidSdkInt
            cpu_abi = $CpuAbi
        }
        toolchain = [ordered]@{
            wasmtime_version = 'v45.0.0-avidscript.3'
            android_static_lib_bytes = (Get-Item -LiteralPath $AndroidStaticLib).Length
            runner_binary_bytes = $RunnerBytes
            ndk_build_ms = [Math]::Round($SwBuild.Elapsed.TotalMilliseconds, 1)
        }
        artifacts = [ordered]@{
            wasm_bytes = $WasmBytes.Length
            wasm_defined_functions = $CompileMeta.defined_functions
            wasm_gc_types = $CompileMeta.gc_types
            arm64_cwasm_bytes = $Arm64CwasmBytes.Length
            arm64_precompile_ms = $PrecompileArm64Ms
            win64_cwasm_bytes = $Win64CwasmBytes.Length
        }
        verification = $DeviceResult
    }

    if ($Json) {
        $Report | ConvertTo-Json -Depth 8
    }
    else {
        Write-Host "=== AvidScript 2.2 Physical Android ARM64 Zero-JIT Verification ==="
        Write-Host "Device   : $Manufacturer $Model ($DeviceCodename) | Android $AndroidRelease (API $AndroidSdkInt) | ABI=$CpuAbi | Serial=$Serial"
        Write-Host "Wasmtime : v45.0.0-avidscript.3 (aarch64-linux-android, static lib=$((Get-Item -LiteralPath $AndroidStaticLib).Length)B, runner=${RunnerBytes}B)"
        Write-Host "Artifact : WasmGC=$($WasmBytes.Length)B ($($CompileMeta.defined_functions) funcs, $($CompileMeta.gc_types) GC types) -> ARM64 .cwasm=$($Arm64CwasmBytes.Length)B (precompiled in ${PrecompileArm64Ms}ms)"
        Write-Host "Results  : $($DeviceResult.passed)/$($DeviceResult.total) checks passed"
        Write-Host "Timings  : Zero-JIT Deserialize=$($DeviceResult.zero_jit_deserialize_ms)ms | Instantiate=$($DeviceResult.instantiate_ms)ms | 100k LCG ARM64: Wasm=$($DeviceResult.lcg_100k_wasm_median_ms)ms vs Native=$($DeviceResult.lcg_100k_native_median_ms)ms | DRC GC=$($DeviceResult.drc_gc_collect_ms)ms"
        foreach ($Chk in $DeviceResult.checks) {
            $Tag = if ($Chk.passed) { 'PASS' } else { 'FAIL' }
            Write-Host "  [$Tag] $($Chk.name): $($Chk.detail)"
        }
    }

    if (-not $Report.ok) {
        exit 1
    }
}
finally {
    if (-not $KeepDeviceFiles) {
        & $AdbPath -s $Serial shell "rm -rf $DeviceDir" 2>&1 | Out-Null
    }
    if (Test-Path -LiteralPath $TempDir) {
        Remove-Item -LiteralPath $TempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
