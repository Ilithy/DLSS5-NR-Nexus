#requires -Version 7.0
<#
.SYNOPSIS
Compares the production XeFG Tensor path with the locked Intel SDK on an NVIDIA GPU.
.DESCRIPTION
The default receiver keeps real SDK output textures offscreen. -RealPresent submits them
to a hidden DXGI chain instead. No game is launched. Run setup-temporal.ps1 and
setup-xefg-tensor.ps1 first. -BaselineOnly skips the latter dependency.
-PackageTemporalDirectory uses the verified runtime files from an extracted
package instead of the local SDK and option directories.

-Streamline uses the production staged receiver and real NVIDIA Host. Run
setup-xefg-streamline.ps1 first. A hidden run checks tagging, group submission
and provider inputs. -Streamline -Foreground opens the test window and requires
at least two consecutive fully interpolated groups during measurement. Losing
focus fails it. Use -SourceFps 35 to simulate a game producing 35 sources/s.
Use -Multiplier 5,6 -Streamline to check the higher DLSS MFG output modes
with the XeSS-FG model. By default source submission runs uncapped. Before each SL arm the launcher
waits up to 60 seconds for an active NVIDIA updater and a stable mapping file.

-Streamline -Dx11Bridge produces the same scene on D3D11 and shares color,
motion and depth with the D3D12 managed ingress queue. It exercises the production
guide capture and first-read receipts on one adapter, without the game frontend.
The dx11_bridge fields report completed fences and each source's handoff.

Each arm runs in its own process. The JSON frames array describes the seed base
and three output groups. Phase zero is the right base, other phases are k/N.
Tensor differences cover all pixels of each image in R10G10B10A2 code values.
In Streamline mode these are the I...B inputs to DLSS-G. The groups array records
the distinct NVIDIA and provider results. Accepted counts one SL Present per
source, or one Intel output picture for the two other receiver types.
The timed sources follow capture and warmup. Present queue timestamps include
queue waits and host submission gaps. They do not isolate kernel execution.
For SL the CPU intervals run from source preparation to proxy Present return,
and from one such return to the next. These are not display or input latencies.
Each A/B summary reports observed throughput and queue times. Any pixel mismatch,
missing phase, Tensor fallback, or mismatch in the pinned SDK's 21 kernel launches
per interpolated image fails the run. There is no timing threshold.
#>
[CmdletBinding()]
param(
    [ValidateNotNullOrEmpty()][ValidateSet(2, 3, 4, 5, 6)][int[]]$Multiplier = @(3, 4, 2),
    [ValidateRange(640, 3840)][int]$Width = 640,
    [ValidateRange(360, 2160)][int]$Height = 360,
    [ValidateRange(1, 100)][int]$Warmup = 12,
    [ValidateRange(2, 512)][int]$Samples = 64,
    [ValidateScript({ $_ -eq 0 -or ($_ -ge 10 -and $_ -le 240) })][int]$SourceFps = 0,
    [switch]$BaselineOnly,
    [switch]$RealPresent,
    [switch]$Streamline,
    [switch]$Dx11Bridge,
    [switch]$Foreground,
    [string]$PackageTemporalDirectory,
    [string]$OutputDirectory = "tmp/xefg-tensor-$([guid]::NewGuid().ToString('N'))",
    [switch]$DevControl
)

$ErrorActionPreference = 'Stop'

# Streamline 2.14.16 runs nvngx_update.exe asynchronously even without
# eAllowOTA. The updater can outlive the previous fixture and rewrite the
# file read by the next plugin load. Match the paths in sl.ota/ota.cpp.
function Wait-StreamlineUpdater {
    param([string]$RuntimeDirectory)
    $globalKey = 'HKEY_LOCAL_MACHINE\SOFTWARE\NVIDIA Corporation\Global\NGXCore'
    $driverKey = 'HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\nvlddmkm'
    $directories = @(
        [Microsoft.Win32.Registry]::GetValue("$driverKey\Parameters\NGXCore", 'NGXPath', $null)
        [Microsoft.Win32.Registry]::GetValue("$driverKey\NGXCore", 'NGXPath', $null)
        [Microsoft.Win32.Registry]::GetValue($globalKey, 'FullPath', $null)
        $RuntimeDirectory
    )
    $updaters = foreach ($path in $directories) {
        if ($path) { Join-Path $path 'nvngx_update.exe' }
    }
    $cache = [Microsoft.Win32.Registry]::GetValue($globalKey, 'OTACachePath', $null)
    if (-not $cache) {
        $staging = [Microsoft.Win32.Registry]::GetValue($globalKey, 'CDNServerType', 0) -eq 1
        $models = if ($staging) { 'NVIDIA/NGX/Staging/models' } else { 'NVIDIA/NGX/models' }
        $cache = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) $models
    }
    $mapping = Join-Path $cache 'config/versions/1/files/nvngx_mapping.json'
    $seen = [IO.File]::Exists($mapping)
    $previous = $null
    $observedUpdater = $false
    $timer = [Diagnostics.Stopwatch]::StartNew()
    do {
        $sample = $null
        if (Get-Process -Name nvngx_update -ErrorAction SilentlyContinue | Where-Object Path -In $updaters) {
            $observedUpdater = $true
            $reason = 'NVIDIA updater still running'
        } else {
            $reason = 'mapping not stable or invalid'
            try {
                # Allow concurrent updates. Never acquire an exclusive lock on the driver cache.
                $stream = [IO.File]::Open($mapping, 'Open', 'Read', [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
                try {
                    $seen = $true
                    $document = [Text.Json.JsonDocument]::Parse($stream)
                    try {
                        if ($document.RootElement.ValueKind -eq 'Array') { $sample = $document.RootElement.GetRawText() }
                    } finally { $document.Dispose() }
                } finally { $stream.Dispose() }
            } catch [IO.FileNotFoundException], [IO.DirectoryNotFoundException] {
                if (-not $seen) { $sample = 'absent' }
            } catch [IO.IOException], [Text.Json.JsonException] {
                $reason = 'mapping busy or incomplete'
            }
        }
        if ($null -ne $sample -and $sample -ceq $previous) {
            Write-Host "Streamline wait $($timer.ElapsedMilliseconds) ms, updater observed=$observedUpdater, mapping present=$seen"
            return
        }
        $previous = $sample
        Start-Sleep -Milliseconds 250
    } while ($timer.Elapsed.TotalSeconds -lt 60)
    throw "Timed out before Streamline initialization. $reason."
}

if ($Foreground -and -not $Streamline) { throw '-Foreground requires -Streamline.' }
if ($Dx11Bridge -and -not $Streamline) { throw '-Dx11Bridge requires -Streamline.' }
if ($Streamline -and $RealPresent) { throw 'Choose -Streamline or -RealPresent.' }
if (-not $Streamline -and ($Multiplier -contains 5 -or $Multiplier -contains 6)) { throw '5x and 6x require -Streamline.' }
if ($Streamline -and -not $PSBoundParameters.ContainsKey('Width')) { $Width = 1280 }
if ($Streamline -and -not $PSBoundParameters.ContainsKey('Height')) { $Height = 720 }
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $root 'tests/test-support.ps1')
$hostRoot = Join-Path $root '.local/renodx'
$intel = (Get-Content -LiteralPath (Join-Path $root 'host/temporal-lock.json') -Raw | ConvertFrom-Json).intel_xess
$sdk = Join-Path $root ".local/temporal/$($intel.directory)"
$bin = Join-Path $sdk 'bin'
$packageInputs = @{}
if ($PackageTemporalDirectory) {
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    $bin = Resolve-NexusProjectPath -Root $root -Path $PackageTemporalDirectory
    $packageInputs.OutputDirectory = $bin
}
$source = Join-Path $root 'tests/xefg_tensor_native.cpp'
$hlsl = Join-Path $root 'shaders/standalone_xefg_sdk_depth.cs_6_2.hlsl'
$bridgeDepth = Join-Path $root 'shaders/bridge_depth.cs_5_0.hlsl'
$compiler = Join-Path $root '.local/shader-tools/dxc.exe'
$detours = Join-Path $hostRoot 'external/Detours/lib.X64/detours.lib'
$directory = Initialize-TestOutput -Path $OutputDirectory
$environment = @{}
$outcome = 'Failed'
try {
    foreach ($variable in 'TMP', 'TEMP', 'TMPDIR') {
        $environment[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process')
        [Environment]::SetEnvironmentVariable($variable, $directory, 'Process')
    }
    $runtime = foreach ($library in 'libxess_fg.dll', 'libxell.dll') {
        $path = Join-Path $bin $library
        $entry = $intel.files | Where-Object path -eq "bin/$library"
        $hash = (Get-FileHash -LiteralPath $path).Hash
        if ($hash -ne $entry.sha256) { throw "Unexpected XeSS runtime: $library" }
        [ordered]@{ name = $library; version = $entry.pe_version; sha256 = $hash }
    }
    $modes = @('baseline')
    $tensorPath = $null
    if (-not $BaselineOnly) {
        $tensorPath = & (Join-Path $PSScriptRoot 'setup-xefg-tensor.ps1') -VerifyOnly @packageInputs
        $modes += 'tensor'
    }
    if ($Streamline) {
        $streamlineInputs = @{}
        if ($PackageTemporalDirectory) { $streamlineInputs.OutputDirectory = Join-Path $bin 'streamline' }
        $streamlinePath = & (Join-Path $PSScriptRoot 'setup-xefg-streamline.ps1') -VerifyOnly @streamlineInputs
        $streamlineLock = Get-Content -LiteralPath (Join-Path $root 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
        $runtime += $streamlineLock.runtime
    }
    Initialize-TestBuild
    $shader = Join-Path $directory 'depth.cso'
    $exe = Join-Path $directory 'xefg_tensor_native.exe'
    $obj = Join-Path $directory 'xefg_tensor_native.obj'
    $inputs = Join-Path $directory 'inputs.json'
    Register-TestCompilerOutput -Directory $directory -ObjectPath $obj -ExecutablePath $exe
    Register-TestDisposable -Directory $directory -Path $shader -Kind compiler-intermediate
    Register-TestDisposable -Directory $directory -Path $exe -Kind fixture-executable
    Register-TestDisposable -Directory $directory -Path $inputs -Kind compiler-intermediate
    & $compiler -T cs_6_2 -E main -Fo $shader $hlsl
    if ($LASTEXITCODE -ne 0) { throw 'Unable to compile the production XeFG depth shader.' }
    $options = @('/nologo', '/std:c++20', '/EHsc', '/utf-8', '/O2', '/W4', '/MT', '/bigobj', '/DNOMINMAX',
        '/DWIN32_LEAN_AND_MEAN', "/I$root", "/I$sdk/inc", "/I$hostRoot/external/Detours/src",
        "/I$hostRoot/external/Streamline/include", "/I$hostRoot/external/DLSS/include",
        "/I$hostRoot/external/json/include", '/sourceDependencies', $inputs, "/Fe$exe", "/Fo$obj")
    if ($DevControl) { $options += '/DNR_NEXUS_DEV_CONTROL' }
    & cl.exe @options $source /link $detours d3d11.lib d3d12.lib dxgi.lib dxguid.lib user32.lib advapi32.lib d3dcompiler.lib uuid.lib 2>&1 |
        Tee-Object -FilePath (Join-Path $directory 'build.log')
    if ($LASTEXITCODE -ne 0) { throw 'Native XeFG fixture build failed.' }
    $included = (Get-Content -LiteralPath $inputs -Raw | ConvertFrom-Json).Data.Includes |
        Where-Object { $_.StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase) }
    $files = @($PSCommandPath, $source, $hlsl, $compiler, $shader, $detours, $exe) + @($included)
    if ($Dx11Bridge) { $files += $bridgeDepth }
    if ($tensorPath) { $files += $tensorPath }
    $identities = Get-FileHash -LiteralPath $files | Select-Object Path, Hash
    [ordered]@{ runtime = $runtime; inputs = $identities; dev = $DevControl.IsPresent; options = $options } |
        ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $directory 'build.json') -Encoding utf8
    foreach ($factor in ($Multiplier | Select-Object -Unique)) {
        Register-TestDisposable -Directory $directory -Path (Join-Path $directory "$($factor)x.r10") -Kind gpu-readback
        foreach ($mode in $modes) {
            $run = "$($factor)x-$mode"
            $model = if ($mode -eq 'baseline') { 'baseline' } else { $tensorPath }
            $receiver = if ($Foreground) { 'foreground' } elseif ($Streamline) { 'streamline' } elseif ($RealPresent) { 'dxgi' } else { 'offscreen' }
            $arguments = @(('"' + $bin + '"'), $factor, $Width, $Height, $Warmup, $Samples, ('"' + $model + '"'), $receiver, $SourceFps)
            if ($Streamline) {
                Wait-StreamlineUpdater -RuntimeDirectory $streamlinePath
                $arguments += '"' + $streamlinePath + '"'
                if ($Dx11Bridge) { $arguments += '"' + $bridgeDepth + '"' }
            }
            Invoke-TestProcess -Executable $exe -Directory $directory -Name $run -Arguments $arguments -TimeoutMilliseconds 90000 -DeferFailureCleanup
        }
        if ($BaselineOnly) { continue }
        $baseline = Get-Content -LiteralPath (Join-Path $directory "$($factor)x-baseline.json") -Raw | ConvertFrom-Json
        $tensor = Get-Content -LiteralPath (Join-Path $directory "$($factor)x-tensor.json") -Raw | ConvertFrom-Json
        foreach ($field in 'device', 'luid_high', 'luid_low', 'driver_umd', 'receiver', 'input_api', 'source_fps', 'width', 'height', 'accepted', 'image') {
            if ($baseline.$field -ne $tensor.$field) { throw "XeFG A/B identity mismatch for $field." }
        }
        if ($Dx11Bridge) {
            foreach ($field in 'luid_high', 'luid_low', 'feature_level', 'color_slots', 'color', 'motion', 'depth') {
                if ($baseline.dx11_bridge.$field -ne $tensor.dx11_bridge.$field) { throw "DX11 A/B identity mismatch for $field." }
            }
        }
        [ordered]@{
            multiplier = $factor
            receiver = $receiver
            input_api = $tensor.input_api
            source_fps = $SourceFps
            compared_images = $tensor.frames.Count
            different_pixels = $tensor.different_pixels
            timed_launches = $tensor.tensor.timed_launches
            baseline_sources_per_second = $baseline.sources_per_second
            tensor_sources_per_second = $tensor.sources_per_second
            throughput_gain_percent = 100 * ($tensor.sources_per_second / $baseline.sources_per_second - 1)
            present_queue_p50_reduction_percent = 100 * (1 - $tensor.present_queue_p50_ms / $baseline.present_queue_p50_ms)
            present_queue_p95_reduction_percent = 100 * (1 - $tensor.present_queue_p95_ms / $baseline.present_queue_p95_ms)
        } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $directory "$($factor)x-comparison.json") -Encoding utf8
    }
    $outcome = 'Passed'
} finally {
    foreach ($variable in $environment.Keys) {
        [Environment]::SetEnvironmentVariable($variable, $environment[$variable], 'Process')
    }
    Complete-TestOutput -Directory $directory -Outcome $outcome
    Write-Host "Native XeFG evidence: $directory"
}
