# Build the distributable dxgi.dll from the pinned upstream ReShade sources.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PythonExe,
    [string]$WorkDirectory = (Join-Path $PSScriptRoot '../.local/reshade-package'),
    [string[]]$ArchiveCache = @()
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($WorkDirectory)
[void][IO.Directory]::CreateDirectory($root)
if ((Get-Item -LiteralPath $root).Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw 'Use a dedicated non-reparsed directory for the ReShade build.'
}
$lockPath = Join-Path $PSScriptRoot '../host/reshade-build.lock.json'
$lock = Get-Content -Raw -LiteralPath $lockPath | ConvertFrom-Json
$python = (Resolve-Path -LiteralPath $PythonExe).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$msbuild = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild/**/Bin/amd64/MSBuild.exe' |
    Select-Object -First 1
$vsRoot = & $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -property installationPath |
    Select-Object -First 1
if (-not $msbuild -or -not $vsRoot) { throw 'Visual Studio x64 MSBuild was not found.' }
$vcBin = Join-Path $vsRoot "VC/Tools/MSVC/$($lock.toolchain.msvc)/bin/Hostx64/x64"
if (-not (Test-Path -LiteralPath (Join-Path $vcBin 'cl.exe') -PathType Leaf)) { throw 'The locked MSVC toolset is missing.' }
$sdkHeaders = Join-Path ${env:ProgramFiles(x86)} "Windows Kits/10/Include/$($lock.toolchain.windowsSdk)/um/windows.h"
if (-not (Test-Path -LiteralPath $sdkHeaders -PathType Leaf)) { throw 'The locked Windows SDK is missing.' }

$run = Join-Path $root ('runs/' + [DateTime]::UtcNow.ToString('yyyyMMdd-HHmmss-fff'))
$source = Join-Path $run 'source'
$childTemp = Join-Path $run 'temp'
$savedEnvironment = @{}
foreach ($name in 'TEMP','TMP','TMPDIR','LOCALAPPDATA','APPDATA','MSBUILDDISABLENODEREUSE','PYTHONPATH',
                  'PYTHONDONTWRITEBYTECODE','PIP_NO_INDEX','PIP_NO_CACHE_DIR','PIP_DISABLE_PIP_VERSION_CHECK','PATH') {
    $savedEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
$setupLock = [IO.File]::Open((Join-Path $root '.setup.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {
    if (Test-Path -LiteralPath (Join-Path $root 'stage')) {
        throw 'A ReShade package is already staged. Use it or choose a fresh WorkDirectory.'
    }
    $env:TEMP = $env:TMP = $env:TMPDIR = $childTemp
    $env:LOCALAPPDATA = Join-Path $childTemp 'local'
    $env:APPDATA = Join-Path $childTemp 'roaming'
    [void][IO.Directory]::CreateDirectory($env:LOCALAPPDATA)
    [void][IO.Directory]::CreateDirectory($env:APPDATA)
    $env:MSBUILDDISABLENODEREUSE = '1'
    $env:PYTHONDONTWRITEBYTECODE = '1'
    $env:PIP_NO_INDEX = $env:PIP_NO_CACHE_DIR = $env:PIP_DISABLE_PIP_VERSION_CHECK = '1'
    $env:PYTHONPATH = Join-Path $run 'python-tools'
    $env:PATH = (Split-Path -Parent $python) + ';' + $env:PATH
    $pythonVersion = & $python -I --version
    if ($LASTEXITCODE -ne 0 -or $pythonVersion -cne "Python $($lock.toolchain.python)") {
        throw "Use $($lock.toolchain.python) x64 for the locked GLAD wheel. Actual: $pythonVersion"
    }

    $prepare = @('--lock', $lockPath, '--work', $root, '--run', $run, '--archives', (Join-Path $root 'archives'))
    foreach ($cache in $ArchiveCache) { $prepare += @('--cache', (Resolve-Path -LiteralPath $cache).Path) }
    & $python -I -B (Join-Path $PSScriptRoot 'reshade-package/prepare_sources.py') @prepare
    if ($LASTEXITCODE -ne 0) { throw 'Pinned source preparation failed.' }

    # The generated header is absent from the official archive. Seed the tag
    # version as git describe would so the unmodified Release prebuild sets .1.
    $version = $lock.source.tag.TrimStart('v')
    $versionHeader = Join-Path $source 'res/version.h'
    if (Test-Path -LiteralPath $versionHeader) { throw 'Unexpected tracked version header in the source archive.' }
    [IO.File]::WriteAllText($versionHeader, "#pragma once`r`n#define VERSION_FULL $version.0`r`n", [Text.Encoding]::ASCII)

    [xml]$project = Get-Content -Raw -LiteralPath (Join-Path $source 'deps/glad.vcxproj')
    $glad = Join-Path $source 'deps/glad'
    $config = $project.Project.PropertyGroup | Where-Object { $_.SelectSingleNode("*[local-name()='GladVulkanVersion']") }
    $apis = @($config.GladGLVersion, $config.GladWGLVersion, $config.GladVulkanVersion) -join ','
    $extensions = (@($config.GladGLExtensions, $config.GladWGLExtensions, $config.GladVulkanExtensions) -join ',').Replace(';', ',')
    # Use GLAD's offline loader for the pinned XML and auxiliary headers.
    $specifications = foreach ($file in 'gl.xml','wgl.xml','vk.xml') {
        Get-Item -LiteralPath (Join-Path $glad "glad/files/$file")
    }
    $gladArgs = @('-B', '-m', 'glad', '--out-path', 'target', '--quiet', '--reproducible', '--api', $apis, '--extensions', $extensions, 'c', '--mx')
    Push-Location -LiteralPath $glad
    try {
        & $python @gladArgs
        if ($LASTEXITCODE -ne 0) { throw 'GLAD generation failed.' }
    } finally {
        Pop-Location
    }

    $buildArgs = @((Join-Path $source 'ReShade.sln'), '/t:ReShade', "/p:Configuration=$($lock.configuration)",
        "/p:Platform=$($lock.solutionPlatform)", "/p:VCToolsVersion=$($lock.toolchain.msvc)",
        "/p:WindowsTargetPlatformVersion=$($lock.toolchain.windowsSdk)", '/p:CL_MPCount=4', '/m:2', '/nr:false',
        '/nologo', '/v:minimal', "/bl:$run/build.binlog")
    [ordered]@{schema='nr-nexus-reshade-local-build/1'; revision=$lock.source.revision; temp=$childTemp;
        lockSha256=(Get-FileHash -LiteralPath $lockPath).Hash; python=$python; pythonVersion=$pythonVersion;
        msbuild=$msbuild; msbuildFileVersion=(Get-Item -LiteralPath $msbuild).VersionInfo.FileVersion;
        compiler=(Join-Path $vcBin 'cl.exe'); dumpbin=(Join-Path $vcBin 'dumpbin.exe'); buildArgs=$buildArgs; gladArgs=$gladArgs;
        khronos=@($specifications | ForEach-Object { @{ name=$_.Name; sha256=(Get-FileHash -LiteralPath $_.FullName).Hash } })
    } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run 'build-inputs.json') -Encoding utf8NoBOM
    Write-Output "Build evidence: $run"
    & $msbuild @buildArgs 2>&1 | Tee-Object -FilePath (Join-Path $run 'build.log')
    if ($LASTEXITCODE -ne 0) { throw "ReShade build failed ($LASTEXITCODE)." }
    & (Join-Path $PSScriptRoot 'reshade-package/stage.ps1') -WorkDirectory $root -BuildRun $run
} finally {
    $setupLock.Dispose()
    foreach ($name in $savedEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $savedEnvironment[$name], 'Process')
    }
}
