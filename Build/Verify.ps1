[CmdletBinding()]
param(
    [ValidateSet('Hygiene', 'Managed', 'Native', 'Automation', 'Privacy')]
    [string]$Scope = 'Hygiene',

    [string[]]$Projects = @(),
    [string[]]$Paths = @(),
    [string]$Target = 'AvidTPSTemplateEditor',
    [string]$Filter = 'AvidScript',
    [string]$EngineRoot = 'C:\UnrealEngine',
    [switch]$SkipUbtSdkSetup,
    [switch]$Json
)

$ErrorActionPreference = 'Stop'
$Stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = [System.IO.Path]::GetFullPath((Split-Path -Parent $ScriptDir))
$ProjectFile = [System.IO.Path]::GetFullPath((Join-Path $RepoRoot '../../AvidTPSTemplate.uproject'))
$DotnetHost = Join-Path $env:USERPROFILE '.dotnet\dotnet.exe'

function Initialize-SafeDotnetEnv {
    $env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = '0'
    $env:DOTNET_NOLOGO = '1'
    $env:DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE = 'true'
    $env:DOTNET_SKIP_WORKLOAD_INTEGRITY_CHECK = '1'
    $env:DOTNET_GENERATE_ASPNET_CERTIFICATE = '0'
}

function Test-PrivacyViolations {
    param([string[]]$CandidatePaths)

    $Violations = [System.Collections.Generic.List[string]]::new()
    $SecretRegex = '(?i)(-----BEGIN [A-Z ]*PRIVATE KEY-----|ghp_[A-Za-z0-9]{20,}|sk-[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16})'
    $UserPathRegex = '(?i)[A-Z]:[\\/]+Users[\\/]+(?!<)[A-Za-z0-9._-]+[\\/]+'

    $Targets = @()
    if ($CandidatePaths.Count -gt 0) {
        $Targets = @($CandidatePaths | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    }
    else {
        $Staged = @(& git -C $RepoRoot diff --cached --name-only --diff-filter=ACMR 2>$null)
        if ($Staged.Count -gt 0) {
            $Targets = $Staged
        }
        else {
            $Targets = @('AGENTS.md')
        }
    }

    foreach ($RelPath in $Targets) {
        $Full = if ([System.IO.Path]::IsPathRooted($RelPath)) { $RelPath } else { Join-Path $RepoRoot $RelPath }
        if (-not [System.IO.File]::Exists($Full)) { continue }
        $Ext = [System.IO.Path]::GetExtension($Full).ToLowerInvariant()
        if ($Ext -in @('.wasm', '.cwasm', '.dll', '.lib', '.exe', '.png', '.jpg', '.uasset', '.umap', '.bin', '.o', '.a')) { continue }
        $Content = [System.IO.File]::ReadAllText($Full)
        if ($Content -match $SecretRegex) {
            $Violations.Add("Secret marker detected in $RelPath")
        }
        if ($Content -match $UserPathRegex) {
            $Violations.Add("Machine-specific user path detected in $RelPath")
        }
    }

    return @($Violations)
}

function Invoke-HygieneCheck {
    $Failures = [System.Collections.Generic.List[string]]::new()
    $Checks = [System.Collections.Generic.List[object]]::new()

    # 1. PowerShell 7 check
    $PsOk = ($PSVersionTable.PSVersion.Major -ge 7)
    $Checks.Add([pscustomobject]@{ name = 'powershell7'; ok = $PsOk; detail = "$($PSVersionTable.PSVersion)" })
    if (-not $PsOk) { $Failures.Add("PowerShell 7+ required, got $($PSVersionTable.PSVersion)") }

    # 2. Git root check
    $GitTop = (& git -C $RepoRoot rev-parse --show-toplevel 2>&1 | Select-Object -Last 1).ToString().Trim()
    $GitOk = ($LASTEXITCODE -eq 0) -and ([System.IO.Path]::GetFullPath($GitTop).Equals($RepoRoot, [System.StringComparison]::OrdinalIgnoreCase))
    $Checks.Add([pscustomobject]@{ name = 'git_root'; ok = $GitOk; detail = $GitTop })
    if (-not $GitOk) { $Failures.Add("Git root mismatch: expected $RepoRoot, got $GitTop") }

    # 3. AGENTS.md size & single-entry check
    $AgentsPath = Join-Path $RepoRoot 'AGENTS.md'
    $AgentsExists = [System.IO.File]::Exists($AgentsPath)
    $AgentsBytes = if ($AgentsExists) { (Get-Item -LiteralPath $AgentsPath).Length } else { 0 }
    $AgentsOk = $AgentsExists -and ($AgentsBytes -le 8192)
    $Checks.Add([pscustomobject]@{ name = 'agents_md_budget'; ok = $AgentsOk; detail = "${AgentsBytes}B (limit 8192B)" })
    if (-not $AgentsOk) { $Failures.Add("AGENTS.md missing or exceeds 8 KiB budget ($AgentsBytes bytes)") }

    # 4. Markdown relative link integrity in AGENTS.md
    $BrokenLinks = [System.Collections.Generic.List[string]]::new()
    if ($AgentsExists) {
        $AgentsText = [System.IO.File]::ReadAllText($AgentsPath)
        foreach ($Match in [regex]::Matches($AgentsText, '\[[^\]]+\]\(([^)#:\s]+)(?:#[^)]+)?\)')) {
            $Link = $Match.Groups[1].Value
            if ($Link.StartsWith('http', [System.StringComparison]::OrdinalIgnoreCase)) { continue }
            $Resolved = Join-Path $RepoRoot $Link
            if (-not (Test-Path -LiteralPath $Resolved)) {
                $BrokenLinks.Add($Link)
            }
        }
    }
    $LinksOk = ($BrokenLinks.Count -eq 0)
    $Checks.Add([pscustomobject]@{ name = 'agents_md_links'; ok = $LinksOk; detail = if ($LinksOk) { 'ok' } else { ($BrokenLinks -join ', ') } })
    if (-not $LinksOk) { $Failures.Add("Broken AGENTS.md links: $($BrokenLinks -join ', ')") }

    # 5. Legacy bloat absent check
    $LegacyGone = -not (Test-Path -LiteralPath (Join-Path $RepoRoot 'AgentHarness'))
    $Checks.Add([pscustomobject]@{ name = 'legacy_harness_retired'; ok = $LegacyGone; detail = if ($LegacyGone) { 'retired' } else { 'AgentHarness still exists' } })
    if (-not $LegacyGone) { $Failures.Add('Legacy AgentHarness directory still exists') }

    # 6. Privacy check
    $PrivacyViolations = @(Test-PrivacyViolations -CandidatePaths $Paths)
    $PrivacyOk = ($PrivacyViolations.Count -eq 0)
    $Checks.Add([pscustomobject]@{ name = 'privacy_scan'; ok = $PrivacyOk; detail = if ($PrivacyOk) { 'clean' } else { ($PrivacyViolations -join '; ') } })
    foreach ($V in $PrivacyViolations) { $Failures.Add($V) }

    return [pscustomobject]@{
        scope = 'Hygiene'
        ok = ($Failures.Count -eq 0)
        elapsed_ms = [int]$Stopwatch.ElapsedMilliseconds
        checks = @($Checks)
        failures = @($Failures)
    }
}

function Invoke-ManagedCheck {
    Initialize-SafeDotnetEnv
    if (-not [System.IO.File]::Exists($DotnetHost)) {
        throw "Pinned dotnet host not found: $DotnetHost"
    }

    Push-Location $RepoRoot
    try {
        $SdkVersion = (& $DotnetHost --version 2>&1 | Select-Object -Last 1).ToString().Trim()
        if ($LASTEXITCODE -ne 0) {
            throw "Failed to resolve dotnet SDK version: $SdkVersion"
        }

        $TargetProjects = if ($Projects.Count -gt 0) { $Projects } else { @('Tools/AvidScript2.Compiler.Tests/AvidScript2.Compiler.Tests.csproj') }
        $Results = [System.Collections.Generic.List[object]]::new()
        $AllOk = $true

        foreach ($Proj in $TargetProjects) {
            $ProjFull = if ([System.IO.Path]::IsPathRooted($Proj)) { $Proj } else { Join-Path $RepoRoot $Proj }
            if (-not [System.IO.File]::Exists($ProjFull)) {
                $AllOk = $false
                $Results.Add([pscustomobject]@{ project = $Proj; ok = $false; detail = 'project file not found' })
                continue
            }

            $BuildOut = & $DotnetHost build $ProjFull -c Release --disable-build-servers -m:1 -nodeReuse:false -p:UseSharedCompilation=false 2>&1
            if ($LASTEXITCODE -ne 0) {
                $AllOk = $false
                $Results.Add([pscustomobject]@{ project = $Proj; ok = $false; stage = 'build'; detail = ($BuildOut | Select-Object -Last 10) -join "`n" })
                continue
            }

            $ProjXml = [System.IO.File]::ReadAllText($ProjFull)
            if ($ProjXml -match '<OutputType>\s*Exe\s*</OutputType>') {
                $RunOut = & $DotnetHost run --project $ProjFull -c Release --no-build --no-restore 2>&1
                $RunExit = $LASTEXITCODE
                $SummaryLine = ($RunOut | Where-Object { $_ -match '\d+\s*/\s*\d+|passed|PASS' } | Select-Object -Last 1)
                $Ok = ($RunExit -eq 0) -and ($null -ne $SummaryLine)
                if (-not $Ok) { $AllOk = $false }
                $Results.Add([pscustomobject]@{
                    project = $Proj
                    ok = $Ok
                    stage = 'run'
                    exit_code = $RunExit
                    summary = if ($null -ne $SummaryLine) { "$SummaryLine" } else { ($RunOut | Select-Object -Last 5) -join "`n" }
                })
            }
            else {
                $Results.Add([pscustomobject]@{ project = $Proj; ok = $true; stage = 'build'; summary = 'library build ok' })
            }
        }

        return [pscustomobject]@{
            scope = 'Managed'
            ok = $AllOk
            sdk_version = $SdkVersion
            elapsed_ms = [int]$Stopwatch.ElapsedMilliseconds
            results = @($Results)
        }
    }
    finally {
        Pop-Location
    }
}

function Invoke-NativeBuild {
    $BuildBat = Join-Path $EngineRoot 'Engine\Build\BatchFiles\Build.bat'
    if (-not [System.IO.File]::Exists($BuildBat)) {
        throw "UE Build.bat not found: $BuildBat"
    }
    $Out = & $BuildBat $Target 'Win64' 'Development' "-Project=$ProjectFile" '-WaitMutex' '-NoHotReloadFromIDE' 2>&1
    $ExitCode = $LASTEXITCODE
    return [pscustomobject]@{
        scope = 'Native'
        ok = ($ExitCode -eq 0)
        target = $Target
        exit_code = $ExitCode
        elapsed_ms = [int]$Stopwatch.ElapsedMilliseconds
        tail = @($Out | Select-Object -Last 15 | ForEach-Object { "$_" })
    }
}

function Invoke-UeAutomation {
    $EditorCmd = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
    if (-not [System.IO.File]::Exists($EditorCmd)) {
        throw "UnrealEditor-Cmd.exe not found: $EditorCmd"
    }
    $RunId = [System.Guid]::NewGuid().ToString('N').Substring(0, 10)
    $LogDir = Join-Path ([System.IO.Path]::GetDirectoryName($ProjectFile)) 'Saved\Logs'
    [System.IO.Directory]::CreateDirectory($LogDir) | Out-Null
    $LogPath = Join-Path $LogDir "AvidScript_Verify_${RunId}.log"

    $PrevSkip = $env:UE_SKIP_UBT_SDK_SETUP
    if ($SkipUbtSdkSetup) { $env:UE_SKIP_UBT_SDK_SETUP = '1' }
    try {
        $Args = @(
            $ProjectFile,
            "-ExecCmds=Automation RunTests $Filter;Quit",
            '-unattended', '-nopause', '-nosplash', '-NullRHI', '-NoSound',
            "-abslog=$LogPath"
        )
        & $EditorCmd @Args *> $null
        $ExitCode = $LASTEXITCODE
    }
    finally {
        if ($SkipUbtSdkSetup) {
            if ($null -eq $PrevSkip) { Remove-Item Env:\UE_SKIP_UBT_SDK_SETUP -ErrorAction SilentlyContinue }
            else { $env:UE_SKIP_UBT_SDK_SETUP = $PrevSkip }
        }
    }

    $Found = 0; $Succeeded = 0; $Failed = 0; $QueueComplete = $false
    if ([System.IO.File]::Exists($LogPath)) {
        $Lines = [System.IO.File]::ReadAllLines($LogPath)
        foreach ($Line in $Lines) {
            if ($Line -match 'Found\s+(\d+)\s+automation\s+tests') { $Found = [int]$Matches[1] }
            if ($Line -match 'Test Completed\.\s+Result=\{Success\}') { $Succeeded++ }
            if ($Line -match 'Test Completed\.\s+Result=\{Fail\}') { $Failed++ }
            if ($Line -match 'Automation Test Queue Empty|\*\*\*\* TEST COMPLETE\. EXIT CODE: 0 \*\*\*\*') { $QueueComplete = $true }
        }
    }

    $Ok = ($ExitCode -eq 0) -and ($Found -gt 0) -and ($Failed -eq 0) -and ($Succeeded -eq $Found) -and $QueueComplete
    return [pscustomobject]@{
        scope = 'Automation'
        ok = $Ok
        filter = $Filter
        exit_code = $ExitCode
        found = $Found
        succeeded = $Succeeded
        failed = $Failed
        queue_complete = $QueueComplete
        log_path = $LogPath
        elapsed_ms = [int]$Stopwatch.ElapsedMilliseconds
    }
}

$Result = switch ($Scope) {
    'Hygiene'    { Invoke-HygieneCheck }
    'Privacy'    {
        $V = @(Test-PrivacyViolations -CandidatePaths $Paths)
        [pscustomobject]@{ scope = 'Privacy'; ok = ($V.Count -eq 0); elapsed_ms = [int]$Stopwatch.ElapsedMilliseconds; violations = $V }
    }
    'Managed'    { Invoke-ManagedCheck }
    'Native'     { Invoke-NativeBuild }
    'Automation' { Invoke-UeAutomation }
}

if ($Json) {
    $Result | ConvertTo-Json -Depth 10
}
else {
    $StatusText = if ($Result.ok) { 'PASS' } else { 'FAIL' }
    Write-Output "Verify [$($Result.scope)]: $StatusText ($($Result.elapsed_ms) ms)"
    if ($null -ne $Result.checks) {
        foreach ($C in $Result.checks) {
            $Mark = if ($C.ok) { '[OK]' } else { '[FAIL]' }
            Write-Output "  $Mark $($C.name): $($C.detail)"
        }
    }
    if ($null -ne $Result.results) {
        foreach ($R in $Result.results) {
            $Mark = if ($R.ok) { '[OK]' } else { '[FAIL]' }
            $Msg = if ($null -ne $R.summary) { $R.summary } else { $R.detail }
            Write-Output "  $Mark $($R.project): $Msg"
        }
    }
    if ($null -ne $Result.failures -and $Result.failures.Count -gt 0) {
        foreach ($F in $Result.failures) { Write-Output "  ERROR: $F" }
    }
}

if (-not $Result.ok) { exit 1 }
