$ErrorActionPreference = 'Stop'
$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '../..'))
$VerifyScript = Join-Path $RepoRoot 'Build/Verify.ps1'

$Passed = 0
$Total = 0

function Assert-Test {
    param([bool]$Condition, [string]$Name)
    $script:Total++
    if (-not $Condition) {
        throw "FAILED: $Name"
    }
    $script:Passed++
}

# 1. Hygiene passes and returns valid JSON within 2s
$JsonOut = & pwsh -NoProfile -File $VerifyScript -Scope Hygiene -Json
Assert-Test ($LASTEXITCODE -eq 0) 'Hygiene exit code 0'
$Parsed = ($JsonOut -join "`n") | ConvertFrom-Json
Assert-Test ($Parsed.ok -eq $true) 'Hygiene ok=true'
Assert-Test ($Parsed.elapsed_ms -lt 2000) "Hygiene fast (<2000ms, got $($Parsed.elapsed_ms)ms)"

# 2. Privacy check rejects synthetic secret/path
$TempFile = Join-Path ([System.IO.Path]::GetTempPath()) ("avidscript_privacy_" + [Guid]::NewGuid().ToString('N') + ".txt")
try {
    $FakeLeak = 'C:' + '\Users\' + 'TestUser\secret.txt'
    [System.IO.File]::WriteAllText($TempFile, "leak path $FakeLeak`n")
    $PrivOut = & pwsh -NoProfile -File $VerifyScript -Scope Privacy -Paths $TempFile -Json
    Assert-Test ($LASTEXITCODE -ne 0) 'Privacy rejects private user path'
    $PrivParsed = ($PrivOut -join "`n") | ConvertFrom-Json
    Assert-Test ($PrivParsed.ok -eq $false) 'Privacy ok=false on leak'
}
finally {
    if ([System.IO.File]::Exists($TempFile)) { Remove-Item -LiteralPath $TempFile -Force }
}

Write-Output "Verify contract tests: $Passed/$Total passed"
