#Requires -Version 7.0
# Stage verified local options beside an existing Release companion.
# -WhatIf checks the inputs and previews additions. -VerifyOnly requires all selected files in place.
[CmdletBinding(SupportsShouldProcess)]
param(
    [switch]$Tensor,
    [switch]$Streamline,
    [switch]$DevControl,
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if (-not ($Tensor -or $Streamline)) { throw 'Select -Tensor, -Streamline or both.' }
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$release = Resolve-NexusProjectPath -Root $root -Path $(if ($DevControl) { 'build/dev-control/Release' } else { 'build/Release' })
foreach ($name in 'renodx-dlss5.addon64', 'nexus-temporal/nexus-temporal.dll') {
    $path = Resolve-NexusProjectPath -Root $release -Path $name
    if (-not (Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
        throw "Build the selected Release configuration first. Missing or empty file: $path"
    }
}

$target = Join-Path $release 'nexus-temporal'
$files = @(
    if ($Tensor) {
        $source = & (Join-Path $PSScriptRoot 'setup-xefg-tensor.ps1') -VerifyOnly
        $lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-tensor-lock.json') -Raw | ConvertFrom-Json
        [pscustomobject]@{ Source = $source; Name = 'xefg_cuda_layers.fatbin'; Hash = $lock.fatbin.sha256 }
    }
    if ($Streamline) {
        $folder = & (Join-Path $PSScriptRoot 'setup-xefg-streamline.ps1') -VerifyOnly
        $directory = Resolve-NexusProjectPath -Root $target -Path 'streamline'
        if (Test-Path -LiteralPath $directory -PathType Leaf) { throw "Expected a directory: $directory" }
        $lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
        foreach ($entry in $lock.runtime + $lock.licenses) {
            $name = [IO.Path]::GetFileName($entry.path)
            [pscustomobject]@{ Source = Join-Path $folder $name; Name = "streamline/$name"; Hash = $entry.sha256 }
        }
    }
)

# Check both options before changing either. Leave existing files and links untouched.
$missing = @(
    foreach ($file in $files) {
        $path = Resolve-NexusProjectPath -Root $target -Path $file.Name
        if (Test-Path -LiteralPath $path) {
            $item = Get-Item -LiteralPath $path -Force
            if ($item.PSIsContainer -or $item.LinkType -or (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ine $file.Hash) {
                throw "Refusing an unexpected XeFG destination: $path"
            }
        } elseif ($VerifyOnly) {
            throw "Missing staged XeFG file: $path"
        } else {
            $file
        }
    }
)
if ($missing.Count -gt 0) {
    if (-not $PSCmdlet.ShouldProcess($target, "Add XeFG files ($($missing.Name -join ', '))")) { return }
    foreach ($file in $missing) {
        $path = Resolve-NexusProjectPath -Root $target -Path $file.Name
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($path))
        [IO.File]::Copy($file.Source, $path, $false)
        if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ine $file.Hash) {
            throw "Staged XeFG file hash mismatch: $path"
        }
    }
}
Write-Host "Verified $($files.Count) XeFG files in $target ($($missing.Count) added)."
