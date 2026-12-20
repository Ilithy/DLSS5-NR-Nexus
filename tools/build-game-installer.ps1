[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [ValidatePattern('^[a-f0-9]{40}$')][string]$SourceCommit
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$source = Join-Path $root 'distribution/installer'
$output = [IO.Path]::GetFullPath($OutputDirectory)
$version = & (Join-Path $PSScriptRoot 'check-version.ps1')
$revision = (& git --no-optional-locks -C $root rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify installer source commit.' }
$sources = @(Get-ChildItem -LiteralPath $source -File -Filter '*.cs' | Sort-Object Name)
if (-not $sources.Count) { throw 'No game installer C# sources found.' }
$compatibility = Join-Path $source 'data/Compatibility.ini'
if (-not (Test-Path -LiteralPath $compatibility -PathType Leaf)) { throw 'Missing installer compatibility facts.' }
$compatibilityHash = (Get-FileHash -LiteralPath $compatibility -Algorithm SHA256).Hash
$compatibilitySource = [IO.File]::ReadAllText((Join-Path $source 'Discovery.cs'))
if ([regex]::Match($compatibilitySource, 'CompatibilityHash\s*=\s*"([A-F0-9]{64})"').Groups[1].Value -cne $compatibilityHash) {
    throw 'The compatibility facts differ from the pin compiled into the installer.'
}
$officialSource = [IO.File]::ReadAllText((Join-Path $source 'OfficialSetup.cs'))
$officialVersion = [regex]::Match($officialSource, 'const string Version = "([^"]+)"').Groups[1].Value
$officialSha = [regex]::Match($officialSource, 'const string ExpectedSha256 = "([A-F0-9]{64})"').Groups[1].Value
$officialUrl = [regex]::Match($officialSource, 'const string DownloadUrl = "([^"]+)"').Groups[1].Value
$hostTag = (Get-Content -LiteralPath (Join-Path $root 'host/reshade-build.lock.json') -Raw | ConvertFrom-Json).source.tag
if (-not $officialVersion -or "v$officialVersion" -cne $hostTag -or -not $officialSha -or
    $officialUrl -cne "https://reshade.me/downloads/ReShade_Setup_$($officialVersion)_Addon.exe") {
    throw 'Update the official Full Add-on Setup pin alongside the ReShade source lock.'
}
if ($SourceCommit) {
    if ($revision -cne $SourceCommit) { throw 'Installer source commit differs from package source.' }
    $changes = @(& git --no-optional-locks -C $root status --porcelain --untracked-files=all -- 'distribution/installer' 'version.h' 'brand.h' 'host/reshade-build.lock.json')
    if ($LASTEXITCODE -ne 0 -or $changes.Count) { throw 'Freeze installer source and compatibility facts before packaging.' }
}
$compiler = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
if (-not (Test-Path -LiteralPath $compiler -PathType Leaf)) { throw 'The Windows .NET Framework x64 C# compiler is required.' }

[void][IO.Directory]::CreateDirectory($output)
$exe = Join-Path $output 'NR-Nexus-Manager.exe'
if ([IO.File]::Exists($exe)) { throw "Installer build target already exists: $exe" }
$metadata = Join-Path $output ("metadata-" + [guid]::NewGuid().ToString('N') + '.cs')
$brand = Get-Content -LiteralPath (Join-Path $root 'brand.h') -Raw
$name = [regex]::Match($brand, '(?m)^#define NR_NEXUS_NAME "([^"]+)"').Groups[1].Value
if (-not $name) { throw 'Missing shared product name.' }
$attributes = @"
using System.Reflection;
[assembly: AssemblyTitle("$name Manager")]
[assembly: AssemblyProduct("$name Manager")]
[assembly: AssemblyDescription("$name Manager")]
[assembly: AssemblyCompany("$name project")]
[assembly: AssemblyVersion("$($version.NumericFileVersion)")]
[assembly: AssemblyFileVersion("$($version.NumericFileVersion)")]
[assembly: AssemblyInformationalVersion("$($version.Version)")]
"@
# Keep compiler scratch data with this invocation; do not change system settings.
$oldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
$env:TEMP = $env:TMP = $env:TMPDIR = $output
try {
    [IO.File]::WriteAllText($metadata, $attributes, [Text.UTF8Encoding]::new($true))
    $compilerArguments = @('/nologo', '/target:winexe', '/platform:x64', '/optimize+', '/langversion:5',
        '/codepage:65001', ('/out:' + $exe),
        '/reference:System.Windows.Forms.dll', '/reference:System.Drawing.dll',
        '/reference:System.Web.Extensions.dll', '/reference:System.Xml.Linq.dll')
    $messages = @(& $compiler @compilerArguments @($sources.FullName) $metadata 2>&1)
    if ($LASTEXITCODE -ne 0) { throw ('Installer compilation failed: ' + ($messages -join [Environment]::NewLine)) }
    $bytes = [IO.File]::ReadAllBytes($exe)
    $offset = [BitConverter]::ToInt32($bytes, 0x3c)
    $fileVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    if ([BitConverter]::ToUInt32($bytes, $offset) -ne 0x4550 -or
        [BitConverter]::ToUInt16($bytes, $offset + 4) -ne 0x8664 -or
        [BitConverter]::ToUInt16($bytes, $offset + 24) -ne 0x20b -or
        [BitConverter]::ToUInt16($bytes, $offset + 92) -ne 2 -or
        $fileVersion.FileVersion -cne $version.NumericFileVersion -or
        $fileVersion.ProductVersion -cne $version.Version -or $fileVersion.ProductName -cne "$name Manager") {
        throw 'Installer executable architecture, GUI subsystem or version metadata mismatch.'
    }
    [pscustomobject]@{
        Path = $exe
        Version = $version.Version
        Source = $revision
        Sha256 = (Get-FileHash -LiteralPath $exe -Algorithm SHA256).Hash
        CompatibilityPath = $compatibility
        CompatibilitySha256 = $compatibilityHash
        OfficialSetupVersion = $officialVersion
        OfficialSetupSha256 = $officialSha
        OfficialSetupUrl = $officialUrl
    }
} catch {
    if ([IO.File]::Exists($exe)) { [IO.File]::Delete($exe) }
    throw
} finally {
    if ([IO.File]::Exists($metadata)) { [IO.File]::Delete($metadata) }
    $env:TEMP = $oldTemp[0]
    $env:TMP = $oldTemp[1]
    $env:TMPDIR = $oldTemp[2]
}
