[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [string]$HostRoot = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/renodx'),
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
$sourceRoot = Split-Path $PSScriptRoot -Parent
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$null = New-Item -ItemType Directory -Force -Path $OutputDirectory
$OutputDirectory = (Resolve-Path -LiteralPath $OutputDirectory).Path
$previousTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
$env:TEMP = $env:TMP = $env:TMPDIR = $OutputDirectory
Push-Location -LiteralPath $sourceRoot
try {
    . (Join-Path $sourceRoot 'tests/test-support.ps1')
    Initialize-TestBuild $VcVars64
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    $exe = Join-Path $OutputDirectory 'NR-Nexus-ReleaseInfo.exe'
    $obj = Join-Path $OutputDirectory 'release-info.obj'
    $source = Join-Path $sourceRoot 'distribution/installer/native/release-info.cpp'
    $args = @('/nologo','/std:c++20','/EHsc','/W4','/WX','/MT','/O2','/utf-8','/DNOMINMAX',
        "/I$sourceRoot", "/I$HostRoot/external/json/include", "/Fo$obj", "/Fe$exe", $source,
        '/link','/INCREMENTAL:NO','/OPT:REF')
    & $compiler @args *> (Join-Path $OutputDirectory 'release-info-compile.log')
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath (Join-Path $OutputDirectory 'release-info-compile.log') -Tail 30 | Write-Host
        throw 'Release metadata helper failed to build.'
    }
    Remove-Item -LiteralPath $obj
    [pscustomobject]@{Path = $exe; Sha256 = (Get-FileHash -LiteralPath $exe).Hash}
} finally {
    Pop-Location
    $env:TEMP, $env:TMP, $env:TMPDIR = $previousTemp
}
