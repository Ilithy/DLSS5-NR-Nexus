[CmdletBinding()]
param(
    [string]$RenodxRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [Parameter(Mandatory)][string]$ToolRoot,
    [string]$BuildDirectory,
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')][string]$Configuration = 'Release',
    [switch]$ImeDiagnostics,
    [switch]$DevControl,
    [switch]$LookChainExit,
    [switch]$ForTest
)

$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$taskBuild = Resolve-NexusBuildDirectory -Root $taskRoot -Path $BuildDirectory -DevControl:$DevControl
$taskTestMarker = Join-Path $taskBuild '.nr-nexus-test-build'
if ($ForTest) {
    $taskTmpPrefix = (Join-Path $taskRoot 'tmp') + [IO.Path]::DirectorySeparatorChar
    if (-not $BuildDirectory -or -not $taskBuild.StartsWith($taskTmpPrefix, [StringComparison]::OrdinalIgnoreCase)) {
        throw '-ForTest requires a dedicated -BuildDirectory below this checkout tmp/.'
    }
    if ((Test-Path -LiteralPath $taskBuild) -and
        (Get-ChildItem -LiteralPath $taskBuild -Force | Select-Object -First 1) -and
        -not (Test-Path -LiteralPath $taskTestMarker -PathType Leaf)) {
        throw '-ForTest cannot reuse a nonempty ordinary or release build directory.'
    }
} elseif (Test-Path -LiteralPath $taskTestMarker) {
    throw 'A test-only build tree cannot be reused for distribution.'
}
& (Join-Path $PSScriptRoot 'check-version.ps1') | Format-List
& (Join-Path $PSScriptRoot 'check-branding.ps1')
$taskSource = (Resolve-Path -LiteralPath $RenodxRoot).Path
# The host is not read-only: nmake writes next to its Detours sources.
$taskDetours = Resolve-NexusProjectPath -Root $taskRoot -Path (Join-Path $taskSource 'external/Detours/src')
$taskTools = (Resolve-Path -LiteralPath $ToolRoot).Path
$taskAddon = Join-Path $taskSource 'src/addons/dlss5'
$taskLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/lock.json') -Raw | ConvertFrom-Json
if ((& git --no-optional-locks -C $taskSource rev-parse HEAD) -cne $taskLock.host.commit) {
    throw 'The build requires the RenoDX commit pinned in host/lock.json.'
}
foreach ($taskInput in $taskLock.compatibility.files.PSObject.Properties) {
    if ((Get-FileHash -LiteralPath (Join-Path $taskSource $taskInput.Name)).Hash -cne $taskInput.Value) {
        throw "Host compatibility input differs from host/lock.json: $($taskInput.Name). Apply the current host/renodx-compat.patch."
    }
}
$taskHostChanges = @(& git --no-optional-locks -C $taskSource diff --name-only --ignore-submodules=all HEAD -- . ':(exclude)external' ':(exclude)src/addons/dlss5')
if ($LASTEXITCODE -ne 0 -or (Compare-Object ($taskHostChanges | Sort-Object) @($taskLock.compatibility.files.PSObject.Properties.Name | Sort-Object))) {
    throw 'Host modifications must be limited to the pinned compatibility files.'
}
foreach ($taskDependency in $taskLock.dependencies) {
    $taskDependencyRoot = Join-Path $taskSource $taskDependency.path
    if ((& git --no-optional-locks -C $taskDependencyRoot rev-parse HEAD) -cne $taskDependency.commit) {
        throw "Dependency commit differs from host/lock.json: $($taskDependency.path)"
    }
    & git --no-optional-locks -C $taskDependencyRoot diff --quiet --ignore-submodules=all HEAD
    if ($LASTEXITCODE -ne 0) { throw "Dependency inputs are modified: $($taskDependency.path)" }
}
$taskSourceFiles = @(Get-ChildItem -LiteralPath $taskRoot -File | Where-Object Extension -In @('.cpp','.hpp','.h') | ForEach-Object Name)
$taskSourceFiles += @(Get-ChildItem -LiteralPath (Join-Path $taskRoot 'shaders'),(Join-Path $taskRoot 'ui'),(Join-Path $taskRoot 'sr'),(Join-Path $taskRoot 'temporal') -File -Recurse | ForEach-Object { [IO.Path]::GetRelativePath($taskRoot, $_.FullName) })
foreach ($taskFile in $taskSourceFiles + @('version.h', 'cmake/nexus-version.cmake')) {
    if ((Get-FileHash -LiteralPath (Join-Path $taskAddon $taskFile)).Hash -cne
        (Get-FileHash -LiteralPath (Join-Path $taskRoot $taskFile)).Hash) {
        throw "The host's dlss5 source differs from this checkout: $taskFile"
    }
}
$taskVsWhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$taskVsRoot = & $taskVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $taskVsRoot) { throw 'Visual Studio 2022 C++ BuildTools are required.' }
$taskCmake = Join-Path $taskVsRoot 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$taskVcVars = Join-Path $taskVsRoot 'VC/Auxiliary/Build/vcvarsall.bat'
$taskTmp = Resolve-NexusBuildTemp -Root $taskRoot -Preferred $env:TMPDIR
[void][IO.Directory]::CreateDirectory($taskTmp)
$taskOldTemp = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = $taskTmp
    if ($ForTest) {
        [void][IO.Directory]::CreateDirectory($taskBuild)
        [IO.File]::WriteAllText($taskTestMarker, 'test-only: runtime assets are staged per fixture')
    }
    # The host CMake target only tracks detours.cpp; rebuild the small static library
    # from all pinned inputs so an old generated include/library cannot be reused.
    Push-Location -LiteralPath $taskDetours
    try {
        & $env:ComSpec /d /c "call `"$taskVcVars`" amd64 10.0.26100.0 -vcvars_ver=14.44 >nul && nmake /nologo /A ARCH=X64"
        if ($LASTEXITCODE -ne 0) { throw "Pinned Detours rebuild failed: $LASTEXITCODE" }
    } finally {
        Pop-Location
    }
    $taskCxx = '/DWIN32 /D_WINDOWS /W3 /GR /EHsc /utf-8'
    if ($LookChainExit) { $taskCxx += ' /DNR_NEXUS_CHAIN_EXIT_DEFAULT' }
    $taskArguments = @(
        '-S', $taskSource, '-B', $taskBuild, '-G', 'Visual Studio 17 2022', '-A', 'x64',
        ('-DCMAKE_PROJECT_renodx_INCLUDE=' + (Join-Path $taskRoot 'cmake/nexus-version.cmake')),
        ('-DRENODX_SHADER_SOURCE_ROOT_dlss5:PATH=' + (Join-Path $taskRoot 'shaders')),
        ('-DFXC_BIN=' + (Join-Path $taskTools 'fxc.exe')),
        ('-DDXC_BIN=' + (Join-Path $taskTools 'dxc.exe')),
        ('-DSLANGC_BIN=' + (Join-Path $taskTools 'slangc.exe')),
        '-DRENODX_BUILD_TESTS=OFF',
        ('-DNR_NEXUS_IME_DIAGNOSTICS=' + $(if ($ImeDiagnostics) { 'ON' } else { 'OFF' })),
        ('-DNR_NEXUS_DEV_CONTROL=' + $(if ($DevControl) { 'ON' } else { 'OFF' })),
        '-DCMAKE_SYSTEM_VERSION=10.0.26100.0',
        ('-DCMAKE_CXX_FLAGS=' + $taskCxx),
        '-DCMAKE_MODULE_LINKER_FLAGS=/DELAYLOAD:winhttp.dll'
    )
    & $taskCmake @taskArguments
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed: $LASTEXITCODE" }
    $taskBuildArguments = @('--build', $taskBuild, '--config', $Configuration, '--target', 'dlss5', '--parallel', '2')
    if ($ForTest) {
        # The VS dlss5 post-build event only deploys the distribution runtime.
        $taskBuildArguments += @('--', '/p:PostBuildEventUseInBuild=false')
    }
    & $taskCmake @taskBuildArguments
    if ($LASTEXITCODE -ne 0) { throw "dlss5 build failed: $LASTEXITCODE" }
    if (-not $ForTest) {
        # A clean ReShade installation searches the base directory for effects.
        & $taskCmake -E copy_if_different (Join-Path $taskRoot 'distribution/NR Nexus.fx') (Join-Path $taskBuild "$Configuration/NR Nexus.fx")
        if ($LASTEXITCODE -ne 0) { throw "NR Nexus.fx deployment failed: $LASTEXITCODE" }
        # The optional VFX wheel may be prepared after an otherwise up-to-date build.
        $taskVfxLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
        $taskVsr = $taskVfxLock.videoSuperResolution
        $taskVsrSource = Join-Path $taskRoot ".local/temporal/nvidia-vfx-python-$($taskVfxLock.wheel.version)/nvvfx/libs/$($taskVsr.dll)"
        if (Test-Path -LiteralPath $taskVsrSource -PathType Leaf) {
            if ((Get-FileHash -LiteralPath $taskVsrSource -Algorithm SHA256).Hash -ine $taskVsr.sha256) {
                throw 'NVIDIA VSR runtime SHA-256 does not match host/nvidia-vfg-lock.json.'
            }
            & $taskCmake -E copy_if_different $taskVsrSource (Join-Path $taskBuild "$Configuration/NR-Nexus/$($taskVsr.dll)")
            if ($LASTEXITCODE -ne 0) { throw "NVIDIA VSR deployment failed: $LASTEXITCODE" }
        }
    }
} finally {
    $env:TEMP = $taskOldTemp[0]
    $env:TMP = $taskOldTemp[1]
    $env:TMPDIR = $taskOldTemp[2]
}
