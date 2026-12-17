[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$HostRoot = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/renodx'),
    [string]$ShaderIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.include'),
    [string]$BuildProject = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.vcxproj'),
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/tests/ui-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [ValidateSet('Quick','Full')][string]$SnapshotMode,
    [switch]$DevControlOnly,
    [ValidateSet('Off','On')][string]$MonitorSessionMode,
    [ValidateSet('Standard','Full','Acceptance')][string]$RetentionMode = $(if ($env:NR_NEXUS_TEST_RETENTION) { $env:NR_NEXUS_TEST_RETENTION } else { 'Standard' })
)
$ErrorActionPreference = 'Stop'
if ($MonitorSessionMode -and ($SnapshotMode -or $DevControlOnly -or
    $env:CL -match 'NR_NEXUS_DEV_CONTROL\b' -or $env:_CL_ -match 'NR_NEXUS_DEV_CONTROL\b')) {
    throw 'Monitor session parity requires an explicit mode without snapshot, DEV-only or compiler environment overrides.'
}
. (Join-Path $PSScriptRoot 'test-support.ps1')
$RetentionMode = @('Standard','Full','Acceptance') | Where-Object { $_ -ieq $RetentionMode } | Select-Object -First 1
$OutputDirectory = Initialize-TestOutput $OutputDirectory -RetentionMode $RetentionMode
$timer = [Diagnostics.Stopwatch]::StartNew()
Initialize-TestBuild $VcVars64
$imguiRoot = Join-Path $HostRoot 'external/reshade/deps/imgui'
$executable = Join-Path $OutputDirectory 'ui-layout-tests.exe'
$sources = @((Join-Path $SourceRoot 'tests/ui_layout_tests.cpp'))
$sources += @('imgui.cpp','imgui_draw.cpp','imgui_tables.cpp','imgui_widgets.cpp') | ForEach-Object { Join-Path $imguiRoot $_ }
if (-not $SnapshotMode -and -not $DevControlOnly -and -not $MonitorSessionMode) {
$arguments = @('/nologo','/std:c++20','/EHsc','/O2','/MT','/utf-8','/DNOMINMAX',"/I$SourceRoot","/I$imguiRoot")
$arguments += $sources
$arguments += @("/Fo$OutputDirectory/", "/Fe$executable")
Register-TestCompilerOutput $OutputDirectory -ObjectPath @($sources | ForEach-Object { Join-Path $OutputDirectory ([IO.Path]::GetFileNameWithoutExtension($_) + '.obj') }) -ExecutablePath $executable
$arguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'layout-arguments.json') -Encoding utf8
& cl.exe @arguments *> (Join-Path $OutputDirectory 'compile.log')
if ($LASTEXITCODE -ne 0) { throw "UI test build failed: $OutputDirectory/compile.log" }
Invoke-TestProcess $executable $OutputDirectory 'layout'
}
$projectInputs = Get-TestProjectInputs $BuildProject $SourceRoot $HostRoot $ShaderIncludeDirectory
$menuExecutable = Join-Path $OutputDirectory 'ui-menu-tests.exe'
$menuDirectory = Join-Path $OutputDirectory 'menu'
New-Item -ItemType Directory -Path $menuDirectory | Out-Null
$sources[0] = Join-Path $SourceRoot 'tests/ui_menu_tests.cpp'
$arguments = @('/nologo','/std:c++20','/EHsc','/W3','/O2','/MT','/utf-8','/DNOMINMAX','/DWIN32=1','/DRESHADE_ADDON=2',
    '/DIMGUI_ENABLE_TEST_ENGINE','/bigobj','/Gy','/Gw')
if ($DevControlOnly -or $MonitorSessionMode -eq 'On') { $arguments += '/DNR_NEXUS_DEV_CONTROL' }
if ($MonitorSessionMode -eq 'Off') { $arguments += '/UNR_NEXUS_DEV_CONTROL' }
$arguments += @($projectInputs.Includes | ForEach-Object { "/I$_" })
$arguments += $sources
$arguments += @("/Fo$menuDirectory/", "/Fe$menuExecutable", '/link', '/OPT:REF', '/OPT:ICF') + $projectInputs.Libraries
# The full monitor fixture needs more than the Windows linker's default stack.
if ($MonitorSessionMode) { $arguments += '/STACK:2097152' }
Register-TestCompilerOutput $OutputDirectory -ObjectPath @($sources | ForEach-Object { Join-Path $menuDirectory ([IO.Path]::GetFileNameWithoutExtension($_) + '.obj') }) -ExecutablePath $menuExecutable
$arguments | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'menu-arguments.json') -Encoding utf8
@{ sourceCommit=(& git --no-optional-locks -C $SourceRoot rev-parse HEAD)
    sourceChanges=@(& git --no-optional-locks -C $SourceRoot status --porcelain=v1 --untracked-files=all)
    hostCommit=(& git --no-optional-locks -C $HostRoot rev-parse HEAD)
    retention=$RetentionMode; entry=$PSCommandPath
    inputs=@(@($sources) + @($PSCommandPath,(Join-Path $PSScriptRoot 'test-support.ps1'),$BuildProject) |
        ForEach-Object { @{path=$_;sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash} })
    fonts=@('msyh.ttc','segoeui.ttf','malgun.ttf','leelawui.ttf' | ForEach-Object {
        $path = Join-Path $env:WINDIR "Fonts/$_"
        if (Test-Path -LiteralPath $path) { @{name=$_;sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash} }
    }) } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'inputs.json') -Encoding utf8
& cl.exe @arguments *> (Join-Path $OutputDirectory 'menu-compile.log')
if ($LASTEXITCODE -ne 0) { throw "Production menu test build failed: $OutputDirectory/menu-compile.log" }
$previousSnapshotMode = $env:NR_NEXUS_UI_SNAPSHOTS
$previousAdaptiveOnly = $env:NR_NEXUS_ADAPTIVE_UI_ONLY
$previousDevControlOnly = $env:NR_NEXUS_DEV_CONTROL_ONLY
$previousMonitorSessionOnly = $env:NR_NEXUS_MONITOR_SESSION_ONLY
try {
    if ($DevControlOnly) { $env:NR_NEXUS_DEV_CONTROL_ONLY = '1' }
    if ($SnapshotMode) { $env:NR_NEXUS_UI_SNAPSHOTS = $SnapshotMode }
    if ($MonitorSessionMode) {
        $env:NR_NEXUS_UI_SNAPSHOTS = $null
        $env:NR_NEXUS_ADAPTIVE_UI_ONLY = $null
        $env:NR_NEXUS_DEV_CONTROL_ONLY = $null
        $env:NR_NEXUS_MONITOR_SESSION_ONLY = '1'
        # Focused monitor coverage also reloads real INIs and checks config migrations.
        Invoke-TestProcess $menuExecutable $OutputDirectory 'monitor-session' -TimeoutMilliseconds 90000
    } else {
        # The complete production matrix renders over 13,000 frames across themes,
        # languages and DPI sizes. Keep its bound separate from focused 45s cases
        # so slower hosted runners can finish the same assertions without retries.
        Invoke-TestProcess $menuExecutable $menuDirectory 'menu' -TimeoutMilliseconds 180000
    }
    if (-not $SnapshotMode -and -not $previousAdaptiveOnly -and -not $DevControlOnly -and -not $MonitorSessionMode) {
        # Reuse the binary in a fresh process so adaptive fixtures cannot
        # inherit the complete menu matrix's configuration or ImGui state.
        $adaptiveDirectory = Join-Path $OutputDirectory 'adaptive'
        New-Item -ItemType Directory -Path $adaptiveDirectory | Out-Null
        $env:NR_NEXUS_ADAPTIVE_UI_ONLY = '1'
        Invoke-TestProcess $menuExecutable $adaptiveDirectory 'adaptive'
    }
} finally {
    $env:NR_NEXUS_UI_SNAPSHOTS = $previousSnapshotMode
    $env:NR_NEXUS_ADAPTIVE_UI_ONLY = $previousAdaptiveOnly
    $env:NR_NEXUS_DEV_CONTROL_ONLY = $previousDevControlOnly
    $env:NR_NEXUS_MONITOR_SESSION_ONLY = $previousMonitorSessionOnly
}
$timer.Stop()
$result = @{build='passed';run='passed';retention=$RetentionMode;seconds=$timer.Elapsed.TotalSeconds
    snapshotMode=$SnapshotMode; scope='real ImGui layout, synthetic live status; no game or GPU inference'}
if ($MonitorSessionMode) {
    $result['buildIdentity'] = @{mode=$MonitorSessionMode;cases=@('monitor-session')
        executableSha256=(Get-FileHash -LiteralPath $menuExecutable).Hash}
}
$result | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding utf8
Complete-TestOutput $OutputDirectory
