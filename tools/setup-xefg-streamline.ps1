#Requires -Version 7.0
# Prepare the pinned NVIDIA production runtime and its original notices.
# Supply -Archive to use a downloaded SDK ZIP. -VerifyOnly never downloads or writes.
[CmdletBinding()]
param(
    [string]$Archive,
    [string]$OutputDirectory = '.local/xefg-streamline',
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
$target = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
$missing = foreach ($file in $lock.runtime + $lock.licenses) {
    $path = Resolve-NexusProjectPath -Root $root -Path (Join-Path $target ([IO.Path]::GetFileName($file.path)))
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -cne $file.sha256) {
            throw "Streamline input differs from the lock. Preserving the existing file: $path"
        }
    } elseif ($VerifyOnly) {
        throw "Missing Streamline input: $path"
    } else {
        $file
    }
}

if ($missing) {
    $work = Resolve-NexusProjectPath -Root $root -Path ('tmp/streamline-' + [guid]::NewGuid().ToString('N'))
    [void][IO.Directory]::CreateDirectory($work)
    $download = Join-Path $work 'sdk.zip'
    $partial = Join-Path $work 'input.partial'
    try {
        if ($Archive) {
            $Archive = (Resolve-Path -LiteralPath $Archive).Path
        } else {
            Invoke-WebRequest -Uri $lock.archive.url -OutFile $download
            $Archive = $download
        }
        if ((Get-FileHash -LiteralPath $Archive -Algorithm SHA256).Hash -cne $lock.archive.sha256) {
            throw 'Official NVIDIA Streamline SDK archive hash mismatch.'
        }
        $zip = [IO.Compression.ZipFile]::OpenRead($Archive)
        try {
            [void][IO.Directory]::CreateDirectory($target)
            foreach ($file in $missing) {
                $entry = $zip.GetEntry($file.path)
                if (-not $entry) { throw "Missing Streamline archive entry: $($file.path)" }
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $partial)
                if ((Get-FileHash -LiteralPath $partial -Algorithm SHA256).Hash -cne $file.sha256) {
                    throw "Streamline archive entry hash mismatch: $($file.path)"
                }
                [IO.File]::Move($partial, (Join-Path $target $entry.Name))
            }
        } finally {
            $zip.Dispose()
        }
    } finally {
        [IO.File]::Delete($partial)
        [IO.File]::Delete($download)
        [IO.Directory]::Delete($work)
    }
}
Write-Host "NVIDIA Streamline $($lock.sdkVersion) verified: $target"
return $target
