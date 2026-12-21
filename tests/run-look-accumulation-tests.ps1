[CmdletBinding()]
param(
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/tests/look-accumulation-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$HostRoot = [IO.Path]::GetFullPath($HostRoot)
. (Join-Path $PSScriptRoot 'test-support.ps1')
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$processTemp = Join-Path $OutputDirectory 'process-temp'
Assert-TestArtifactPath $processTemp
[void][IO.Directory]::CreateDirectory($processTemp)
$priorTemp = @{ TEMP = $env:TEMP; TMP = $env:TMP; TMPDIR = $env:TMPDIR }
$env:TEMP = $processTemp
$env:TMP = $processTemp
$env:TMPDIR = $processTemp
$outcome = 'Failed'
try {
    Initialize-TestBuild $VcVars64
    $source = Join-Path $PSScriptRoot 'look_accumulation_tests.cpp'
    $shader = Join-Path $PSScriptRoot 'look_accumulation_fixture.hlsl'
    $exe = Join-Path $OutputDirectory 'look_accumulation_tests.exe'
    $object = Join-Path $OutputDirectory 'look_accumulation_tests.obj'
    $dependencies = Join-Path $OutputDirectory 'dependencies.json'
    $hashes = [ordered]@{}
    foreach ($p in @($source, $shader, (Join-Path $root 'shaders/look_accumulation.hlsli'), $PSCommandPath)) {
        $hashes[$p] = (Get-FileHash -LiteralPath $p).Hash
    }
    $arguments = @('/nologo','/std:c++20','/EHsc','/W4','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32_LEAN_AND_MEAN',
        '/DNR_NEXUS_TEST_WARP_ONLY=1', "/I$root", "/I$HostRoot/src", "/I$HostRoot/src/addons/dlss5",
        "/I$HostRoot/external/reshade/include", "/I$HostRoot/external/json/include",
        "/I$HostRoot/external/Detours/src", "/I$HostRoot/external/gtl/include",
        $source, "/Fo$object", "/Fe$exe", '/sourceDependencies', $dependencies,
        '/link','d3d12.lib','dxgi.lib','dxguid.lib','d3dcompiler.lib')
    Register-TestCompilerOutput $OutputDirectory -ObjectPath $object -ExecutablePath $exe
    $arguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'arguments.json') -Encoding utf8
    & cl.exe @arguments *> (Join-Path $OutputDirectory 'compile.log')
    if ($LASTEXITCODE -ne 0) { throw "Look accumulation fixture compilation failed: $OutputDirectory/compile.log" }
    foreach ($p in (Get-Content -LiteralPath $dependencies -Raw | ConvertFrom-Json).Data.Includes) {
        if (-not $hashes.Contains($p)) { $hashes[$p] = (Get-FileHash -LiteralPath $p).Hash }
    }
    $log = Join-Path $OutputDirectory 'warp.log'
    & $exe $shader *> $log
    if ($LASTEXITCODE -ne 0) { throw "Look accumulation execution failed: $log" }

    # Dispatch the actual Compose and x2 final-selector shaders on WARP.
    $composeSource = Join-Path $PSScriptRoot 'look_compose_tests.cpp'
    $composeShader = Join-Path $root 'shaders/look_compose.cs_5_1.hlsl'
    $selectorShader = Join-Path $root 'shaders/edit_reuse.cs_5_1.hlsl'
    $composeExe = Join-Path $OutputDirectory 'look_compose_tests.exe'
    $composeObject = Join-Path $OutputDirectory 'look_compose_tests.obj'
    $composeDependencies = Join-Path $OutputDirectory 'compose-dependencies.json'
    foreach ($p in @($composeSource, $composeShader, $selectorShader, (Join-Path $root 'shaders/look_common.hlsli'),
            (Join-Path $root 'shaders/hdr_brightness.hlsli'), (Join-Path $root 'shaders/v6_color.hlsli'),
            (Join-Path $root 'shaders/codec_math.hlsli'), (Join-Path $root 'shaders/vk_binding.hlsli'))) {
        $hashes[$p] = (Get-FileHash -LiteralPath $p).Hash
    }
    $composeArguments = $arguments | ForEach-Object {
        if ($_ -ceq $source) { $composeSource }
        elseif ($_ -ceq "/Fo$object") { "/Fo$composeObject" }
        elseif ($_ -ceq "/Fe$exe") { "/Fe$composeExe" }
        elseif ($_ -ceq $dependencies) { $composeDependencies }
        else { $_ }
    }
    Register-TestCompilerOutput $OutputDirectory -ObjectPath $composeObject -ExecutablePath $composeExe
    $composeArguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'compose-arguments.json') -Encoding utf8
    & cl.exe @composeArguments *> (Join-Path $OutputDirectory 'compile-compose.log')
    if ($LASTEXITCODE -ne 0) { throw "Look Compose fixture compilation failed: $OutputDirectory/compile-compose.log" }
    foreach ($p in (Get-Content -LiteralPath $composeDependencies -Raw | ConvertFrom-Json).Data.Includes) {
        if (-not $hashes.Contains($p)) { $hashes[$p] = (Get-FileHash -LiteralPath $p).Hash }
    }
    $composeLog = Join-Path $OutputDirectory 'compose-warp.log'
    Register-TestFixtureExecutable $OutputDirectory $composeExe
    & $composeExe $composeShader $selectorShader *> $composeLog
    if ($LASTEXITCODE -ne 0) { throw "Look Compose execution failed: $composeLog" }

    foreach ($p in $hashes.Keys) {
        if ((Get-FileHash -LiteralPath $p).Hash -cne $hashes[$p]) { throw "Input changed during verification: $p" }
    }
    $hashes | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'inputs.json') -Encoding utf8
    [ordered]@{
        status='passed'; evidence='CPU / WARP synthetic inputs; no NGX or game'
        compiler=(Get-Command cl.exe).Source
        shaderCompiler=(Get-Item (Join-Path $env:WINDIR 'System32/d3dcompiler_47.dll')).VersionInfo.FileVersion
        executableSha256=(Get-FileHash -LiteralPath $exe).Hash
        shaderSha256=$hashes[$shader]
        sharedShaderSha256=$hashes[(Join-Path $root 'shaders/look_accumulation.hlsli')]
        logSha256=(Get-FileHash -LiteralPath $log).Hash
        composeExecutableSha256=(Get-FileHash -LiteralPath $composeExe).Hash
        composeLogSha256=(Get-FileHash -LiteralPath $composeLog).Hash
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    $outcome = 'Passed'
    Write-Host "Look accumulation verified: $OutputDirectory"
} finally {
    try { Complete-TestOutput $OutputDirectory -Outcome $outcome }
    finally {
        $env:TEMP = $priorTemp.TEMP
        $env:TMP = $priorTemp.TMP
        $env:TMPDIR = $priorTemp.TMPDIR
    }
}
