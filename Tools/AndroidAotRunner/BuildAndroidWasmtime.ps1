[CmdletBinding()]
param(
    [string]$AndroidNdkRoot = '',
    [int]$AndroidApiLevel = 28,
    [string]$RustToolchain = '1.93.0-x86_64-pc-windows-msvc',
    [string]$CacheRoot = ''
)

$ErrorActionPreference = 'Stop'
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $ScriptDir '..\..'))
if ([string]::IsNullOrWhiteSpace($CacheRoot)) {
    $CacheRoot = Join-Path ([System.Environment]::GetFolderPath('LocalApplicationData')) 'AvidScript\WasmtimePerformanceToolchain'
}
$CacheRoot = [System.IO.Path]::GetFullPath($CacheRoot)

function Resolve-NdkBin {
    param([string]$Explicit)
    $Candidates = [System.Collections.Generic.List[string]]::new()
    if (-not [string]::IsNullOrWhiteSpace($Explicit)) { $Candidates.Add($Explicit) }
    if (-not [string]::IsNullOrWhiteSpace($env:ANDROID_NDK_ROOT)) { $Candidates.Add($env:ANDROID_NDK_ROOT) }
    if (-not [string]::IsNullOrWhiteSpace($env:NDKROOT)) { $Candidates.Add($env:NDKROOT) }

    $SdkCandidates = @(
        $env:ANDROID_SDK_ROOT,
        $env:ANDROID_HOME,
        (Join-Path ([System.Environment]::GetFolderPath('LocalApplicationData')) 'Android\Sdk'),
        'D:\Android\Sdk',
        'C:\Android\Sdk'
    ) | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }

    foreach ($Sdk in $SdkCandidates) {
        $NdkBase = Join-Path $Sdk 'ndk'
        if (Test-Path -LiteralPath $NdkBase -PathType Container) {
            foreach ($Dir in (Get-ChildItem -LiteralPath $NdkBase -Directory | Sort-Object Name -Descending)) {
                $Candidates.Add($Dir.FullName)
            }
        }
    }

    foreach ($Candidate in $Candidates) {
        $BinDir = Join-Path $Candidate 'toolchains\llvm\prebuilt\windows-x86_64\bin'
        if (Test-Path -LiteralPath (Join-Path $BinDir 'clang.exe') -PathType Leaf) {
            return [System.IO.Path]::GetFullPath($BinDir)
        }
    }
    throw 'Android NDK LLVM bin directory not found. Set ANDROID_NDK_ROOT or pass -AndroidNdkRoot.'
}

$LockPath = Join-Path $RepoRoot 'Source\ThirdParty\Wasmtime\PerformanceToolchain\WasmtimePerformanceToolchain.lock.json'
$Lock = Get-Content -LiteralPath $LockPath -Raw | ConvertFrom-Json
$PatchPath = Join-Path $RepoRoot ([string]$Lock.patch.relative_path)
$ArchiveDir = Join-Path $CacheRoot 'archives'
$ArchivePath = Join-Path $ArchiveDir ([string]$Lock.upstream.source_archive.name)

if (-not (Test-Path -LiteralPath $ArchivePath -PathType Leaf)) {
    New-Item -ItemType Directory -Force -Path $ArchiveDir | Out-Null
    Write-Host "Downloading pinned Wasmtime v45.0.0 source archive..."
    Invoke-WebRequest -Uri ([string]$Lock.upstream.source_archive.url) -OutFile $ArchivePath
}

$ActualZipSha = (Get-FileHash -LiteralPath $ArchivePath -Algorithm SHA256).Hash.ToLowerInvariant()
if ($ActualZipSha -cne [string]$Lock.upstream.source_archive.sha256) {
    throw "Source archive SHA-256 mismatch: $ActualZipSha"
}

$PatchText = [System.IO.File]::ReadAllText($PatchPath).TrimStart([char]0xFEFF).Replace("`r`n", "`n").Replace("`r", "`n")
$PatchBytes = [System.Text.UTF8Encoding]::new($false).GetBytes($PatchText)
$PatchSha = [Convert]::ToHexString([System.Security.Cryptography.SHA256]::HashData($PatchBytes)).ToLowerInvariant()
if ($PatchSha -cne [string]$Lock.patch.canonical_sha256) {
    throw "Performance patch SHA-256 mismatch: $PatchSha"
}

$Key = "$(($Lock.upstream.source_archive.sha256).Substring(0, 16))-$($PatchSha.Substring(0, 16))"
$PreparedRoot = Join-Path $CacheRoot "sources\$Key"
$SourceRoot = Join-Path $PreparedRoot ([string]$Lock.upstream.source_archive.root)
$PreparedMarker = Join-Path $SourceRoot '.avidscript-prepared-source.json'

if (-not (Test-Path -LiteralPath $PreparedMarker -PathType Leaf)) {
    if (Test-Path -LiteralPath $PreparedRoot) { Remove-Item -LiteralPath $PreparedRoot -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $PreparedRoot | Out-Null
    [System.IO.Compression.ZipFile]::ExtractToDirectory($ArchivePath, $PreparedRoot)
    $CanonicalPatch = Join-Path $PreparedRoot 'avidscript-locked.patch'
    [System.IO.File]::WriteAllBytes($CanonicalPatch, $PatchBytes)
    Push-Location $SourceRoot
    try {
        & git apply --unidiff-zero --whitespace=nowarn $CanonicalPatch
        if ($LASTEXITCODE -ne 0) { throw "git apply failed (exit $LASTEXITCODE)" }
    }
    finally { Pop-Location }
    [ordered]@{
        source_sha256 = [string]$Lock.upstream.source_archive.sha256
        patch_sha256 = $PatchSha
    } | ConvertTo-Json | Set-Content -Path $PreparedMarker -Encoding UTF8
}

$NdkBin = Resolve-NdkBin -Explicit $AndroidNdkRoot
& rustup target add --toolchain $RustToolchain aarch64-linux-android | Out-Null
if ($LASTEXITCODE -ne 0) { throw "rustup target add aarch64-linux-android failed" }

$env:CC_aarch64_linux_android = Join-Path $NdkBin 'clang.exe'
$env:CXX_aarch64_linux_android = Join-Path $NdkBin 'clang++.exe'
$env:AR_aarch64_linux_android = Join-Path $NdkBin 'llvm-ar.exe'
$env:CFLAGS_aarch64_linux_android = "--target=aarch64-linux-android$AndroidApiLevel"
$env:CXXFLAGS_aarch64_linux_android = "--target=aarch64-linux-android$AndroidApiLevel"
$env:CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER = Join-Path $NdkBin "aarch64-linux-android$AndroidApiLevel-clang.cmd"
$env:CARGO_TARGET_AARCH64_LINUX_ANDROID_AR = Join-Path $NdkBin 'llvm-ar.exe'
$env:CARGO_TARGET_DIR = Join-Path $CacheRoot 'cargo-target-android-arm64'
$env:CARGO_PROFILE_RELEASE_LTO = 'thin'

Push-Location $SourceRoot
try {
    & cargo "+$RustToolchain" build `
        --manifest-path 'crates/c-api/artifact/Cargo.toml' `
        --target aarch64-linux-android `
        --release `
        --no-default-features `
        --features 'cranelift,parallel-compilation,gc,gc-drc,disable-logging'
    if ($LASTEXITCODE -ne 0) { throw "cargo cross-compile failed (exit $LASTEXITCODE)" }
}
finally { Pop-Location }

$OutLib = Join-Path $env:CARGO_TARGET_DIR 'aarch64-linux-android\release\libwasmtime.a'
$OutSo = Join-Path $env:CARGO_TARGET_DIR 'aarch64-linux-android\release\libwasmtime.so'
$InstallRoot = Join-Path $RepoRoot 'Source\ThirdParty\Wasmtime\installed\Android\arm64\v45.0.0-avidscript.3'
$IncludeDir = Join-Path $InstallRoot 'include'
$LibDir = Join-Path $InstallRoot 'lib'
if (Test-Path -LiteralPath $InstallRoot) { Remove-Item -LiteralPath $InstallRoot -Recurse -Force }
New-Item -ItemType Directory -Force -Path $IncludeDir, $LibDir | Out-Null

& cmake -DWASMTIME_DISABLE_ALL_FEATURES=ON `
    -DWASMTIME_FEATURE_CRANELIFT=ON `
    -DWASMTIME_FEATURE_PARALLEL_COMPILATION=ON `
    -DWASMTIME_FEATURE_GC=ON `
    -DWASMTIME_FEATURE_GC_DRC=ON `
    -DWASMTIME_FEATURE_DISABLE_LOGGING=ON `
    "-DCMAKE_INSTALL_PREFIX=$InstallRoot" `
    -P (Join-Path $SourceRoot 'crates\c-api\cmake\install-headers.cmake')
if ($LASTEXITCODE -ne 0) { throw "cmake install-headers failed (exit $LASTEXITCODE)" }

Copy-Item -LiteralPath $OutLib -Destination (Join-Path $LibDir 'libwasmtime.a') -Force
Copy-Item -LiteralPath $OutSo -Destination (Join-Path $LibDir 'libwasmtime.so') -Force
Copy-Item -LiteralPath (Join-Path $SourceRoot 'LICENSE') -Destination (Join-Path $InstallRoot 'LICENSE') -Force

$ShaA = (Get-FileHash -LiteralPath (Join-Path $LibDir 'libwasmtime.a') -Algorithm SHA256).Hash.ToLowerInvariant()
$ShaSo = (Get-FileHash -LiteralPath (Join-Path $LibDir 'libwasmtime.so') -Algorithm SHA256).Hash.ToLowerInvariant()
[ordered]@{
    schema_version = 1
    toolchain_id = 'avidscript-wasmtime-v45.0.0-patchset.3-android-arm64'
    version = 'v45.0.0-avidscript.3'
    platform = 'Android'
    architecture = 'arm64'
    target_triple = 'aarch64-linux-android'
    android_api_level = $AndroidApiLevel
    features = @('cranelift', 'parallel-compilation', 'gc', 'gc-drc', 'disable-logging')
    static_library_sha256 = $ShaA
    shared_library_sha256 = $ShaSo
} | ConvertTo-Json -Depth 4 | Set-Content -Path (Join-Path $InstallRoot '.avidscript-wasmtime-performance-managed.json') -Encoding UTF8

Write-Host "Installed Android ARM64 Wasmtime v45.0.0-avidscript.3: libwasmtime.a ($((Get-Item $OutLib).Length)B, sha256=$ShaA)"
