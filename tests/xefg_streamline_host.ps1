# Native D3D12, no game. Hidden runs check the no-focus path. Only the
# foreground run requires actual extra presents and all provider phases.
[CmdletBinding()]
param(
    [switch]$Foreground,
    [switch]$NativeBaseline,
    [switch]$NativeInference,
    [switch]$ColorOnly,
    [switch]$DebugLayer,
    [switch]$BuildOnly,
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/xefg-streamline-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
if ($ColorOnly -and ($NativeBaseline -or $NativeInference)) {
    throw 'ColorOnly requires the external frame provider and cannot run native DLSS-G inference.'
}
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
. (Join-Path $PSScriptRoot 'test-support.ps1')
$output = Initialize-TestOutput $OutputDirectory
$priorTemp = @{ TEMP = $env:TEMP; TMP = $env:TMP }
$outcome = 'Failed'
try {
    $env:TEMP = $env:TMP = $output
    Initialize-TestBuild $VcVars64
    $sdk = Join-Path $root '.local/xefg-streamline'
    $lock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
    $intel = (Get-Content -LiteralPath (Join-Path $root 'host/temporal-lock.json') -Raw | ConvertFrom-Json).intel_xess.directory
    $hashes = [ordered]@{}
    foreach ($image in $lock.runtime) {
        $path = Join-Path $sdk ([IO.Path]::GetFileName($image.path))
        $hashes[$path] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash
        if ($hashes[$path] -ne $image.sha256) { throw "Streamline runtime identity mismatch at $path" }
    }
    $exe = Join-Path $output 'xefg_streamline_host_tests.exe'
    $obj = [IO.Path]::ChangeExtension($exe, '.obj')
    $source = Join-Path $PSScriptRoot 'xefg_streamline_host_tests.cpp'
    $deps = Join-Path $output 'dependencies.json'
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
        "/I$root", "/I$HostRoot/external/Streamline/include", "/I$root/.local/temporal/$intel/inc",
        $source, "/Fo$obj", "/Fe$exe", '/sourceDependencies', $deps)
    if ($NativeInference) {
        if ($NativeBaseline) { throw 'NativeBaseline runs without provider observation.' }
        $arguments += '/DNEXUS_STREAMLINE_TEST_NATIVE_INFERENCE=1'
    }
    if (-not $NativeBaseline) {
        $detours = Join-Path $HostRoot 'external/Detours/lib.X64/detours.lib'
        $arguments += @('/DXEFG_STREAMLINE_TEST_PROVIDER=1', "/I$HostRoot/external/DLSS/include",
            "/I$HostRoot/external/Detours/src", $detours)
        $hashes[$detours] = (Get-FileHash -LiteralPath $detours).Hash
    }
    $arguments += @('/link','d3d12.lib','dxgi.lib','dxguid.lib','uuid.lib','user32.lib','advapi32.lib')
    Register-TestCompilerOutput $output -ObjectPath $obj -ExecutablePath $exe
    if (-not $BuildOnly) { Register-TestDisposable $output $exe 'fixture-executable' }
    $arguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'arguments.json') -Encoding utf8
    & cl.exe @arguments *> (Join-Path $output 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw "Streamline fixture compilation failed. See $output/compile.log" }
    $includes = (Get-Content -LiteralPath $deps -Raw | ConvertFrom-Json).Data.Includes
    foreach ($path in @($source, $PSCommandPath, $exe) + $includes) {
        if ($path.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) {
            $hashes[$path] = (Get-FileHash -LiteralPath $path).Hash
        }
    }
    $hashes | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $output 'hashes.json') -Encoding utf8
    if (-not $BuildOnly) {
        $options = @('"' + $sdk + '"')
        if ($Foreground) { $options += '--foreground' }
        if ($DebugLayer) { $options += '--debug' }
        if ($ColorOnly) { $options += '--color-only' }
        Invoke-TestProcess -Executable $exe -Directory $output -Name 'host' -Arguments $options |
            Where-Object { $_ -match '^(host |adapter |ngx_loaded |mode=|D3D12 messages=)' }
    }
    $outcome = 'Passed'
} finally {
    $env:TEMP = $priorTemp.TEMP
    $env:TMP = $priorTemp.TMP
    Complete-TestOutput $output -Outcome $outcome
    Write-Output "Streamline fixture $output"
}
