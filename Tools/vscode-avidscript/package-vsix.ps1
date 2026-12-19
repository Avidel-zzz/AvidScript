[CmdletBinding()]
param(
    [string]$OutputPath = '',
    [switch]$Json
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.IO.Compression

$ExtRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$PackageJsonPath = Join-Path $ExtRoot 'package.json'
if (-not [System.IO.File]::Exists($PackageJsonPath)) {
    throw "package.json not found at $PackageJsonPath"
}

$Pkg = Get-Content -LiteralPath $PackageJsonPath -Raw -Encoding utf8 | ConvertFrom-Json -Depth 20
$Name = [string]$Pkg.name
$DisplayName = [string]$Pkg.displayName
$Version = [string]$Pkg.version
$Publisher = [string]$Pkg.publisher
$Description = [string]$Pkg.description
$EngineVscode = [string]$Pkg.engines.vscode
$Categories = if ($null -ne $Pkg.categories) { (@($Pkg.categories) -join ',') } else { 'Other' }
$Tags = if ($null -ne $Pkg.keywords) { (@($Pkg.keywords) -join ',') } else { '' }
$IconRel = if ($null -ne $Pkg.icon -and -not [string]::IsNullOrWhiteSpace([string]$Pkg.icon)) { ([string]$Pkg.icon).Replace('\', '/').TrimStart('/') } else { '' }

foreach ($Req in @(
    @{ k = 'name'; v = $Name },
    @{ k = 'displayName'; v = $DisplayName },
    @{ k = 'version'; v = $Version },
    @{ k = 'publisher'; v = $Publisher },
    @{ k = 'engines.vscode'; v = $EngineVscode }
)) {
    if ([string]::IsNullOrWhiteSpace($Req.v)) {
        throw "Required package.json field '$($Req.k)' is missing or empty."
    }
}

if ([string]::IsNullOrWhiteSpace($OutputPath)) {
    $DistDir = Join-Path $ExtRoot 'dist'
    [System.IO.Directory]::CreateDirectory($DistDir) | Out-Null
    $OutputPath = Join-Path $DistDir "$Name-$Version.vsix"
}
else {
    $OutputPath = [System.IO.Path]::GetFullPath($OutputPath)
    $OutParent = Split-Path -Parent $OutputPath
    if (-not [string]::IsNullOrWhiteSpace($OutParent)) {
        [System.IO.Directory]::CreateDirectory($OutParent) | Out-Null
    }
}

function ConvertTo-XmlEscaped {
    param([string]$Text)
    if ($null -eq $Text) { return '' }
    return [System.Security.SecurityElement]::Escape($Text)
}

# Explicit whitelist of runtime extension files packed into extension/...
$ExtensionFiles = [System.Collections.Generic.List[string]]::new()
$ExtensionFiles.Add('package.json')
$ExtensionFiles.Add('extension.js')
$ExtensionFiles.Add('README.md')
if (-not [string]::IsNullOrWhiteSpace($IconRel)) {
    $ExtensionFiles.Add($IconRel)
}

$FileEntries = [System.Collections.Generic.SortedDictionary[string, byte[]]]::new([System.StringComparer]::Ordinal)
$ContentTypesByExt = [System.Collections.Generic.SortedDictionary[string, string]]::new([System.StringComparer]::OrdinalIgnoreCase)
$ContentTypesByExt['vsixmanifest'] = 'text/xml'

$MimeMap = @{
    'json' = 'application/json'
    'js'   = 'application/javascript'
    'md'   = 'text/markdown'
    'png'  = 'image/png'
    'svg'  = 'image/svg+xml'
    'txt'  = 'text/plain'
    'xml'  = 'text/xml'
}

foreach ($Rel in $ExtensionFiles) {
    $NormRel = $Rel.Replace('\', '/').TrimStart('/')
    $FullPath = Join-Path $ExtRoot ($NormRel.Replace('/', [System.IO.Path]::DirectorySeparatorChar))
    if (-not [System.IO.File]::Exists($FullPath)) {
        throw "Extension payload file not found: $FullPath"
    }
    $Bytes = [System.IO.File]::ReadAllBytes($FullPath)
    $ArchivePath = "extension/$NormRel"
    $FileEntries[$ArchivePath] = $Bytes

    $Ext = [System.IO.Path]::GetExtension($NormRel).TrimStart('.').ToLowerInvariant()
    if (-not [string]::IsNullOrWhiteSpace($Ext)) {
        $ContentTypesByExt[$Ext] = if ($MimeMap.ContainsKey($Ext)) { $MimeMap[$Ext] } else { 'application/octet-stream' }
    }
}

$Utf8NoBom = [System.Text.UTF8Encoding]::new($false)

# 1. Build [Content_Types].xml (ECMA-376 OPC compliant, no leading dots in Extension)
$CtLines = [System.Collections.Generic.List[string]]::new()
$CtLines.Add('<?xml version="1.0" encoding="utf-8"?>')
$CtLines.Add('<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">')
foreach ($Kv in $ContentTypesByExt.GetEnumerator()) {
    $CtLines.Add("  <Default Extension=`"$(ConvertTo-XmlEscaped $Kv.Key)`" ContentType=`"$(ConvertTo-XmlEscaped $Kv.Value)`"/>")
}
$CtLines.Add('</Types>')
$ContentTypesXml = ($CtLines -join "`n") + "`n"
$FileEntries['[Content_Types].xml'] = $Utf8NoBom.GetBytes($ContentTypesXml)

# 2. Build extension.vsixmanifest (VSIX 2.0 schema)
$IconElement = if (-not [string]::IsNullOrWhiteSpace($IconRel)) {
    "    <Icon>extension/$(ConvertTo-XmlEscaped $IconRel)</Icon>"
} else { '' }
$IconAsset = if (-not [string]::IsNullOrWhiteSpace($IconRel)) {
    "    <Asset Type=`"Microsoft.VisualStudio.Services.Icons.Default`" Path=`"extension/$(ConvertTo-XmlEscaped $IconRel)`" Addressable=`"true`"/>"
} else { '' }

$ManifestLines = [System.Collections.Generic.List[string]]::new()
$ManifestLines.Add('<?xml version="1.0" encoding="utf-8"?>')
$ManifestLines.Add('<PackageManifest Version="2.0.0" xmlns="http://schemas.microsoft.com/developer/vsx-schema/2011" xmlns:d="http://schemas.microsoft.com/developer/vsx-schema-design/2011">')
$ManifestLines.Add('  <Metadata>')
$ManifestLines.Add("    <Identity Language=`"en-US`" Id=`"$(ConvertTo-XmlEscaped $Name)`" Version=`"$(ConvertTo-XmlEscaped $Version)`" Publisher=`"$(ConvertTo-XmlEscaped $Publisher)`"/>")
$ManifestLines.Add("    <DisplayName>$(ConvertTo-XmlEscaped $DisplayName)</DisplayName>")
$ManifestLines.Add("    <Description xml:space=`"preserve`">$(ConvertTo-XmlEscaped $Description)</Description>")
$ManifestLines.Add("    <Tags>$(ConvertTo-XmlEscaped $Tags)</Tags>")
$ManifestLines.Add("    <Categories>$(ConvertTo-XmlEscaped $Categories)</Categories>")
$ManifestLines.Add('    <GalleryFlags>Public</GalleryFlags>')
$ManifestLines.Add('    <Properties>')
$ManifestLines.Add("      <Property Id=`"Microsoft.VisualStudio.Code.Engine`" Value=`"$(ConvertTo-XmlEscaped $EngineVscode)`"/>")
$ManifestLines.Add('      <Property Id="Microsoft.VisualStudio.Code.ExtensionDependencies" Value=""/>')
$ManifestLines.Add('      <Property Id="Microsoft.VisualStudio.Code.ExtensionPack" Value=""/>')
$ManifestLines.Add('      <Property Id="Microsoft.VisualStudio.Code.ExtensionKind" Value="workspace"/>')
$ManifestLines.Add('      <Property Id="Microsoft.VisualStudio.Code.LocalizedLanguages" Value=""/>')
$ManifestLines.Add('    </Properties>')
if (-not [string]::IsNullOrWhiteSpace($IconElement)) {
    $ManifestLines.Add($IconElement)
}
$ManifestLines.Add('  </Metadata>')
$ManifestLines.Add('  <Installation>')
$ManifestLines.Add('    <InstallationTarget Id="Microsoft.VisualStudio.Code"/>')
$ManifestLines.Add('  </Installation>')
$ManifestLines.Add('  <Dependencies/>')
$ManifestLines.Add('  <Assets>')
$ManifestLines.Add('    <Asset Type="Microsoft.VisualStudio.Code.Manifest" Path="extension/package.json" Addressable="true"/>')
$ManifestLines.Add('    <Asset Type="Microsoft.VisualStudio.Services.Content.Details" Path="extension/README.md" Addressable="true"/>')
if (-not [string]::IsNullOrWhiteSpace($IconAsset)) {
    $ManifestLines.Add($IconAsset)
}
$ManifestLines.Add('  </Assets>')
$ManifestLines.Add('</PackageManifest>')

$ManifestXml = ($ManifestLines -join "`n") + "`n"
$FileEntries['extension.vsixmanifest'] = $Utf8NoBom.GetBytes($ManifestXml)

# 3. Write deterministic ZIP archive atomically via temp file
$FixedTimestamp = [System.DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [System.TimeSpan]::Zero)
$TempPath = "$OutputPath.stage"
if ([System.IO.File]::Exists($TempPath)) {
    [System.IO.File]::Delete($TempPath)
}

try {
    $Fs = [System.IO.File]::Open($TempPath, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None)
    try {
        $Zip = [System.IO.Compression.ZipArchive]::new($Fs, [System.IO.Compression.ZipArchiveMode]::Create, $false)
        try {
            foreach ($Kv in $FileEntries.GetEnumerator()) {
                $Entry = $Zip.CreateEntry($Kv.Key, [System.IO.Compression.CompressionLevel]::Optimal)
                $Entry.LastWriteTime = $FixedTimestamp
                $Stream = $Entry.Open()
                try {
                    $Stream.Write($Kv.Value, 0, $Kv.Value.Length)
                }
                finally {
                    $Stream.Dispose()
                }
            }
        }
        finally {
            $Zip.Dispose()
        }
    }
    finally {
        $Fs.Dispose()
    }

    # 4. Self-verify generated OPC VSIX archive before moving into place
    $VerifyFs = [System.IO.File]::OpenRead($TempPath)
    try {
        $VerifyZip = [System.IO.Compression.ZipArchive]::new($VerifyFs, [System.IO.Compression.ZipArchiveMode]::Read, $false)
        try {
            $EntryNames = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
            foreach ($E in $VerifyZip.Entries) {
                if ($E.FullName.Contains('\')) {
                    throw "Invalid backslash in VSIX entry path: $($E.FullName)"
                }
                [void]$EntryNames.Add($E.FullName)
            }

            foreach ($MustHave in @('[Content_Types].xml', 'extension.vsixmanifest', 'extension/package.json', 'extension/extension.js', 'extension/README.md')) {
                if (-not $EntryNames.Contains($MustHave)) {
                    throw "VSIX verification failed: missing required entry '$MustHave'"
                }
            }

            # Verify XML parseability and Asset path references
            $CtEntry = $VerifyZip.GetEntry('[Content_Types].xml')
            $CtReader = [System.IO.StreamReader]::new($CtEntry.Open(), $Utf8NoBom)
            try { [xml]$CtDoc = $CtReader.ReadToEnd() } finally { $CtReader.Dispose() }
            if ($null -eq $CtDoc.Types) { throw '[Content_Types].xml root <Types> missing.' }

            $ManEntry = $VerifyZip.GetEntry('extension.vsixmanifest')
            $ManReader = [System.IO.StreamReader]::new($ManEntry.Open(), $Utf8NoBom)
            try { [xml]$ManDoc = $ManReader.ReadToEnd() } finally { $ManReader.Dispose() }
            if ($null -eq $ManDoc.PackageManifest) { throw 'extension.vsixmanifest root <PackageManifest> missing.' }

            foreach ($Asset in $ManDoc.PackageManifest.Assets.Asset) {
                $AssetPath = [string]$Asset.Path
                if (-not $EntryNames.Contains($AssetPath)) {
                    throw "extension.vsixmanifest references missing asset '$AssetPath'"
                }
            }

            $PkgEntry = $VerifyZip.GetEntry('extension/package.json')
            $PkgReader = [System.IO.StreamReader]::new($PkgEntry.Open(), $Utf8NoBom)
            try { $ParsedPkg = $PkgReader.ReadToEnd() | ConvertFrom-Json -Depth 20 } finally { $PkgReader.Dispose() }
            if ($ParsedPkg.name -ne $Name -or $ParsedPkg.version -ne $Version) {
                throw 'extension/package.json identity mismatch inside VSIX.'
            }
        }
        finally {
            $VerifyZip.Dispose()
        }
    }
    finally {
        $VerifyFs.Dispose()
    }

    if ([System.IO.File]::Exists($OutputPath)) {
        [System.IO.File]::Delete($OutputPath)
    }
    [System.IO.File]::Move($TempPath, $OutputPath)
}
finally {
    if ([System.IO.File]::Exists($TempPath)) {
        [System.IO.File]::Delete($TempPath)
    }
}

$FinalInfo = Get-Item -LiteralPath $OutputPath
$Sha256 = (Get-FileHash -LiteralPath $OutputPath -Algorithm SHA256).Hash.ToLowerInvariant()

$Result = [pscustomobject]@{
    ok          = $true
    vsix_path   = $OutputPath
    size_bytes  = [int64]$FinalInfo.Length
    sha256      = $Sha256
    entry_count = $FileEntries.Count
    entries     = @($FileEntries.Keys)
    extension   = "$Publisher.$Name@$Version"
}

if ($Json) {
    $Result | ConvertTo-Json -Depth 5
}
else {
    Write-Output "Packaged VSIX: $($Result.extension)"
    Write-Output "  Path:    $($Result.vsix_path)"
    Write-Output "  Size:    $($Result.size_bytes) bytes"
    Write-Output "  Entries: $($Result.entry_count) ($($Result.entries -join ', '))"
    Write-Output "  SHA-256: $($Result.sha256)"
}
