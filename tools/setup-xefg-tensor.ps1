#Requires -Version 7.0
# Build only the GPU code. No CUDA installation or application-side CUDA runtime is needed.
[CmdletBinding()]
param(
    [string]$OutputDirectory = '.local/xefg-tensor',
    [string]$CacheDirectory = '.local/xefg-tensor/cache',
    [switch]$Offline,
    [switch]$VerifyOnly
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-tensor-lock.json') -Raw | ConvertFrom-Json
if ($lock.schema -ne 1) { throw 'Unsupported XeFG tensor tool lock.' }
$directory = Resolve-NexusProjectPath -Root $root -Path $OutputDirectory
$target = Resolve-NexusProjectPath -Root $root -Path (Join-Path $directory $lock.fatbin.file)

function Test-XeFgFatbin {
    param([string]$Path)
    return (Test-Path -LiteralPath $Path -PathType Leaf) -and
        (Get-Item -LiteralPath $Path).Length -eq $lock.fatbin.size -and
        (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ieq $lock.fatbin.sha256
}

if ($VerifyOnly) {
    if (-not (Test-XeFgFatbin $target)) { throw "Missing or mismatched XeFG tensor module: $target" }
    return $target
}

$cache = Resolve-NexusProjectPath -Root $root -Path $CacheDirectory
$cuda = Resolve-NexusProjectPath -Root $root -Path (Join-Path $directory '13.2')
$temp = Resolve-NexusBuildTemp -Root $root -Preferred $env:TMPDIR
foreach ($path in $cache, $cuda, $temp) {
    [void][IO.Directory]::CreateDirectory($path)
}
foreach ($component in $lock.components) {
    $archive = Resolve-NexusProjectPath -Root $root -Path (Join-Path $cache (Split-Path -Leaf $component.path))
    if (-not (Test-Path -LiteralPath $archive -PathType Leaf)) {
        if ($Offline) { throw "Missing offline archive: $archive" }
        $url = [Uri]::new([Uri]$lock.manifest, $component.path)
        Invoke-WebRequest -Uri $url -OutFile "$archive.partial"
        if ((Get-FileHash -LiteralPath "$archive.partial").Hash -ine $component.sha256) {
            throw "CUDA download hash mismatch: $url"
        }
        Move-Item -LiteralPath "$archive.partial" -Destination $archive
    } elseif ((Get-FileHash -LiteralPath $archive).Hash -ine $component.sha256) {
        throw "CUDA cache hash mismatch: $archive"
    }
    & tar.exe -xf $archive --strip-components 1 -C $cuda
    if ($LASTEXITCODE -ne 0) { throw "CUDA extraction failed: $archive" }
    if ($component.path.StartsWith('cuda_cccl/')) {
        # CCCL and the compiler install different notices under the same name.
        Move-Item -LiteralPath (Join-Path $cuda 'LICENSE') -Destination (Join-Path $cuda 'LICENSE-cccl') -Force
    }
}

$nvcc = Join-Path $cuda 'bin/nvcc.exe'
$version = & $nvcc --version
if ($LASTEXITCODE -ne 0 -or -not ($version -like "*, V$($lock.nvcc)")) { throw 'CUDA compiler version mismatch.' }
$vsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$vsRoot = & $vsWhere -latest -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vsRoot) { throw 'Visual Studio 2022 C++ BuildTools are required.' }
$vcVars = Join-Path $vsRoot 'VC/Auxiliary/Build/vcvars64.bat'
$source = Join-Path $root 'shaders/xefg_tensor/xefg_cuda_layers.cu'
$architectures = (75, 86, 89, 120 | ForEach-Object { "-gencode arch=compute_$_,code=sm_$_" }) -join ' '
$output = Join-Path $temp ("xefg-{0}.fatbin" -f [guid]::NewGuid().ToString('N'))
$priorTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $temp
    & $env:ComSpec /d /c "call `"$vcVars`" -vcvars_ver=14.44 >nul && `"$nvcc`" -fatbin -O3 -Xcompiler=/utf-8 $architectures -o `"$output`" `"$source`"" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "XeFG tensor kernel compilation failed: $LASTEXITCODE" }
    if (-not (Test-XeFgFatbin $output)) { throw 'The CUDA compiler output differs from the pinned kernel module.' }
    if (-not (Test-XeFgFatbin $target)) {
        Move-Item -LiteralPath $output -Destination $target -Force
    }
} finally {
    $env:TEMP, $env:TMP, $env:TMPDIR = $priorTemp
    if (Test-Path -LiteralPath $output -PathType Leaf) { Remove-Item -LiteralPath $output }
}
return $target
