[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$CandidateManifest,
    [Parameter(Mandatory)][string]$GameBinaryDirectory,
    [string]$Python,
    [string]$TargetPath = (Join-Path (Split-Path $PSScriptRoot -Parent) '.local/game-test/witcher3-steam.json'),
    [string]$Save,
    [string]$OutputRoot = (Join-Path (Split-Path $PSScriptRoot -Parent) 'artifacts/game-tests'),
    [ValidateSet('smoke','menu')][string]$Scenario = 'smoke',
    [ValidateRange(0,900)][int]$CaptureHoldSeconds = 90,
    [string]$CaptureScript,
    [switch]$GpuTimers,
    [ValidateRange(-1,3600)][int]$TelemetrySeconds = -1,
    [switch]$SdrGameOutput,
    [switch]$StartNrDisabled,
    [switch]$EnableStreamlineFallback,
    [switch]$SrOnly,
    [ValidateSet('Game','FSR','XeSS','DLSS')][string]$SrProvider = 'Game',
    [switch]$UnifiedSr,
    [ValidateSet(0,10,11,12,13)][int]$SrPreset = -1,
    [ValidateRange(0,7)][int]$SrQuality = -1,
    [ValidateRange(0,100)][double]$SrRatioPercent,
    [switch]$SrUnifiedRatio,
    [switch]$StandaloneXeFg3x,
    [switch]$DisableOptiScalerFg,
    [switch]$PassThroughOptiScalerFg,
    [string]$NvidiaVfgSdkDirectory,
    [ValidateRange(2,8)][int]$NvidiaVfgMultiplier = 2,
    [ValidateRange(0,2)][int]$NvidiaVfgModel = 1,
    [ValidateRange(0,300)][int]$NvidiaVfgSourceFps = 0,
    [switch]$CleanEnvironment,
    [switch]$BlockOptionalHudless,
    [ValidateRange(-1,1)][int]$XeFGUiComposition = -1,
    [switch]$DisableXeFGSdkDetours,
    [switch]$ShowGameHud,
    [switch]$IsolateOverlayKey,
    [switch]$ModelDiagnosticCapture,
    [string]$NrRuntimePath,
    [ValidateRange(-1,3)][int]$NrPreset = -1,
    [ValidateRange(-1,2)][int]$NrPass2Preset = -1,
    [ValidateRange(0,4)][int]$NrPasses = 0,
    [ValidateRange(-1,2)][int]$NrHookPoint = -1,
    [ValidateRange(-1,3)][int]$NrPass2Stage = -1,
    [ValidateRange(-1,3)][int]$NrPass3Stage = -1,
    [ValidateRange(-1,3)][int]$NrPass4Stage = -1,
    [ValidateRange(-1,1)][int]$NrEditReuse = -1,
    [ValidateRange(-1,3)][int]$NrCodecMode = -1,
    [ValidateRange(-1,2)][int]$NrFeedMode = -1,
    [string]$LookReplaySourceResolution,
    [switch]$UncapGameFps,
    [switch]$XeFgGpuCapture,
    [switch]$XeFgExtensionLogging,
    [ValidateSet('T0','T1','T2','T3','T4','T5','T6','GRect','BRect','DepthFar','DepthFarOff')][string]$ControlMaskCase,
    [switch]$ControlMaskUseCoreContext,
    [ValidateRange(-1,1)][int]$ControlMaskAutoMask = -1,
    [ValidateRange(-1,3)][int]$ControlMaskBlendMode = -1,
    [double]$ControlMaskDepthNear = -1,
    [double]$ControlMaskDepthFar = -1,
    [ValidateRange(0,4096)][int]$ControlMaskGpuSamples = 0,
    [ValidateRange(1,300)][int]$ControlMaskGpuSeconds = 120,
    [ValidateRange(0,60)][int]$ControlMaskGpuWarmupSeconds = 6,
    [switch]$InstallOnly,
    [switch]$ManualImeSession,
    [switch]$RestoreInstallation,
    [switch]$AddonAbsentControl,
    [string]$UpdatePreferencesPath
)
$ErrorActionPreference = 'Stop'
$taskSrOverrides = [ordered]@{}
if ($PSBoundParameters.ContainsKey('UnifiedSr')) { $taskSrOverrides.NRUnifiedDLSSSR = [int][bool]$UnifiedSr }
if ($SrPreset -ge 0) { $taskSrOverrides.NRDLSSSRPreset = $SrPreset }
if ($SrQuality -ge 0) { $taskSrOverrides.NRDLSSSRQuality = $SrQuality }
if ($PSBoundParameters.ContainsKey('SrUnifiedRatio') -or $PSBoundParameters.ContainsKey('SrRatioPercent')) {
    $taskSrOverrides.NRDLSSSRUnifiedRatio = [int][bool]$SrUnifiedRatio
    if ($PSBoundParameters.ContainsKey('SrRatioPercent')) {
        if (-not [double]::IsFinite($SrRatioPercent) -or [Math]::Round($SrRatioPercent, 2) -ne $SrRatioPercent -or
                ($SrRatioPercent -gt 0 -and $SrRatioPercent -lt 33.33)) {
            throw 'Use 0 for the game default or a percentage from 33.33 to 100 with at most two decimals.'
        }
        $points = [int][Math]::Round(100 * $SrRatioPercent)
        if ($SrUnifiedRatio) {
            if ($SrQuality -gt 0) { throw 'Choose a game mode or -SrUnifiedRatio for this ratio, not both.' }
            $taskSrOverrides.NRDLSSSRGlobalRatio = $points
        } else {
            if ($SrQuality -lt 1) { throw 'Specify -SrQuality 1..7 to edit a game mode or opt into -SrUnifiedRatio.' }
            $modes = 'Performance','Balanced','Quality','UltraPerformance','UltraQuality','NativeAA','UltraQualityPlus'
            $taskSrOverrides['NRDLSSSRRatio' + $modes[$SrQuality - 1]] = $points
        }
    }
}
if ($StandaloneXeFg3x) {
    if (-not $SrOnly -or -not $RestoreInstallation -or $InstallOnly -or $NrHookPoint -ne 2 -or $NrPasses -ne 1 -or
            $NvidiaVfgSdkDirectory -or $StartNrDisabled) {
        throw 'StandaloneXeFg3x requires -RestoreInstallation -SrOnly -NrHookPoint 2 -NrPasses 1, with NR on and no VFG.'
    }
    $taskSrOverrides.NeuralUplift = 1
    $taskSrOverrides.NRPresentGuides = 0
    $taskSrOverrides.NRTemporalGuideEstimation = 0
    $taskSrOverrides.NRIndependentFG = 2
    $taskSrOverrides.NRIndependentFGBackend = 1
    $taskSrOverrides.NRIndependentXeFGFrames = 2
    $taskSrOverrides.NRIndependentXeFGDynamic = 0
}
if (($SrProvider -ne 'Game' -or $taskSrOverrides.Count) -and -not $SrOnly) {
    throw 'SR overrides require -SrOnly and -RestoreInstallation.'
}
if ($taskSrOverrides.Count -and $AddonAbsentControl) {
    throw 'Nexus SR settings require the add-on to be present.'
}
if ($PSBoundParameters.ContainsKey('UpdatePreferencesPath') -and (-not $RestoreInstallation -or $InstallOnly)) {
    throw '-UpdatePreferencesPath requires -RestoreInstallation and a game run; -InstallOnly is not supported.'
}
if ($LookReplaySourceResolution -and (-not $RestoreInstallation -or $InstallOnly -or -not $SrOnly -or
        -not $DisableOptiScalerFg -or -not $CaptureScript -or $NrHookPoint -ne 0 -or $NrPasses -ne 2 -or
        $NrPass2Stage -ne 0 -or $NrCodecMode -ne 3 -or $NrFeedMode -ne 1 -or $StartNrDisabled -or
        $UncapGameFps -or $ShowGameHud -or $NrEditReuse -ge 0 -or $ControlMaskCase)) {
    throw 'Look replay source requires a restored automatic two-pass Upscaled Display/Feed v1 capture without frame generation.'
}
if ($UncapGameFps -and (-not $RestoreInstallation -or $InstallOnly)) {
    throw 'UncapGameFps requires a restored test session, not InstallOnly.'
}
if ($DisableOptiScalerFg -and (-not $RestoreInstallation -or $InstallOnly)) {
    throw 'DisableOptiScalerFg requires a restored test session, not InstallOnly.'
}
if ($NvidiaVfgSourceFps -gt 0 -and (-not $NvidiaVfgSdkDirectory -or $UncapGameFps)) {
    throw '-NvidiaVfgSourceFps requires the VFG SDK directory and its own game FPS limit.'
}
$taskGameFpsLimit = if ($UncapGameFps) { 0 } elseif ($NvidiaVfgSourceFps -gt 0) { $NvidiaVfgSourceFps }
if ($NvidiaVfgSdkDirectory) {
    if (-not $RestoreInstallation -or $InstallOnly) {
        throw '-NvidiaVfgSdkDirectory requires a restored game run.'
    }
    $NvidiaVfgSdkDirectory = (Resolve-Path -LiteralPath $NvidiaVfgSdkDirectory).Path
    if (-not (Test-Path -LiteralPath $NvidiaVfgSdkDirectory -PathType Container)) { throw 'Missing NVIDIA VFG SDK directory.' }
    $PSBoundParameters['NvidiaVfgSdkDirectory'] = $NvidiaVfgSdkDirectory
} elseif ($PSBoundParameters.ContainsKey('NvidiaVfgMultiplier') -or $PSBoundParameters.ContainsKey('NvidiaVfgModel')) {
    throw '-NvidiaVfgMultiplier and -NvidiaVfgModel require -NvidiaVfgSdkDirectory.'
}
if ($PassThroughOptiScalerFg -and (-not $RestoreInstallation -or $InstallOnly -or $DisableOptiScalerFg -or
        $CleanEnvironment -or $SrOnly -or $ControlMaskCase -or $XeFGUiComposition -ge 0)) {
    throw 'PassThroughOptiScalerFg requires a restored game run without another FG override.'
}
if ($NrEditReuse -ge 0 -and (-not $RestoreInstallation -or $InstallOnly -or $ControlMaskCase -or $SrOnly -or
        $NrPreset -ne 2 -or $NrPasses -ne 1 -or $NrHookPoint -ne 2 -or
        -not $BlockOptionalHudless -or $XeFGUiComposition -ne 0 -or $SdrGameOutput)) {
    throw 'NrEditReuse requires a restored HDR XeFG single-Backbuffer Present test: model B, one pass, blocked optional HUDless and UIComposition 0.'
}
if ($XeFgGpuCapture -and (-not $StartNrDisabled -or -not $GpuTimers -or $ControlMaskGpuSamples -le 0)) {
    throw 'XeFgGpuCapture requires StartNrDisabled, GpuTimers and a positive sample target.'
}
if ($XeFgExtensionLogging -and -not $XeFgGpuCapture) {
    throw 'XeFgExtensionLogging requires the protected XeFgGpuCapture session.'
}
if ($XeFgGpuCapture -and $NrEditReuse -lt 0 -and
    (-not $RestoreInstallation -or $InstallOnly -or $ControlMaskCase -or $SrOnly -or $SdrGameOutput -or
        $NrPreset -ne 1 -or $NrPasses -ne 1 -or $NrHookPoint -notin @(0,2) -or
        -not $BlockOptionalHudless -or $XeFGUiComposition -ne 0 -or -not $CaptureScript)) {
    throw 'Scripted XeFgGpuCapture requires a restored HDR XeFG session with CaptureScript, preset 1, one pass, Upscaled or Present, blocked optional HUDless and UIComposition 0.'
}
if ($ControlMaskUseCoreContext) {
    throw '-ControlMaskUseCoreContext is retired: production uses the owned backend. Use the offline tools/run-tests.ps1 -Suite fg-native entry for P0 Core diagnostics.'
}
if ($ModelDiagnosticCapture -and ($InstallOnly -or -not $RestoreInstallation)) {
    throw '-ModelDiagnosticCapture requires a restored test session, not InstallOnly.'
}
. (Join-Path $PSScriptRoot 'game-test/resolve-python.ps1')
$taskRepository = Split-Path $PSScriptRoot -Parent
if ($CaptureScript) {
    if ($CaptureHoldSeconds -eq 0 -or $ManualImeSession -or $InstallOnly) { throw '-CaptureScript requires an automatic capture hold, not ManualImeSession or InstallOnly.' }
    $taskCapturePath = [IO.Path]::GetFullPath($CaptureScript)
    $taskRepository = Split-Path $PSScriptRoot -Parent
    if (-not (Test-Path -LiteralPath $taskCapturePath -PathType Leaf) -or [IO.Path]::GetExtension($taskCapturePath) -ne '.py' -or
        -not (@('tools','tmp') | Where-Object { $taskCapturePath.StartsWith((Join-Path $taskRepository $_) + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) })) {
        throw 'Capture script must be a Python file below repository tools/ or tmp/.'
    }
    $CaptureScript = $taskCapturePath
    $PSBoundParameters['CaptureScript'] = $taskCapturePath
}
if (($PSBoundParameters.ContainsKey('ControlMaskAutoMask') -or $PSBoundParameters.ContainsKey('ControlMaskBlendMode')) -and -not $ControlMaskCase) {
    throw 'ControlMask parameter overrides require an explicit protected -ControlMaskCase.'
}
$taskHasMaskNear = $PSBoundParameters.ContainsKey('ControlMaskDepthNear')
$taskHasMaskFar = $PSBoundParameters.ContainsKey('ControlMaskDepthFar')
if ($taskHasMaskNear -ne $taskHasMaskFar) {
    throw 'ControlMask depth threshold overrides require both -ControlMaskDepthNear and -ControlMaskDepthFar.'
}
if ($taskHasMaskNear) {
    if ($ControlMaskCase -notin @('DepthFar','DepthFarOff')) {
        throw 'ControlMask depth threshold overrides require a protected DepthFar case.'
    }
    if ([double]::IsNaN($ControlMaskDepthNear) -or [double]::IsInfinity($ControlMaskDepthNear) -or
        [double]::IsNaN($ControlMaskDepthFar) -or [double]::IsInfinity($ControlMaskDepthFar) -or
        $ControlMaskDepthNear -lt 0 -or $ControlMaskDepthNear -ge $ControlMaskDepthFar -or $ControlMaskDepthFar -gt 1) {
        throw 'ControlMask depth thresholds must satisfy 0 <= Near < Far <= 1.'
    }
}
if ($ControlMaskGpuSamples -gt 0 -and ((-not $ControlMaskCase -and -not $XeFgGpuCapture) -or -not $GpuTimers)) {
    throw 'ControlMask raw capture requires an explicit protected ControlMask case and existing -GpuTimers.'
}
if ($ControlMaskGpuSamples -gt 0 -and $ControlMaskGpuWarmupSeconds -ge $ControlMaskGpuSeconds) {
    throw 'ControlMask GPU warmup must be shorter than the bounded sampling window.'
}
if ($ControlMaskCase -in @('DepthFar','DepthFarOff') -and
    (-not $RestoreInstallation -or $InstallOnly -or -not $NrRuntimePath -or
        $NrPreset -notin @(1,2) -or $NrPasses -ne 1 -or
        $NrHookPoint -ne 2 -or $SrOnly -or $ControlMaskUseCoreContext)) {
    throw 'Depth-far requires a restored one-pass A/B case using the Present hook and owned backend.'
}
if ($ControlMaskCase -and [string]::IsNullOrWhiteSpace($Save)) {
    throw 'ControlMask game cases require an explicit -Save for this launch.'
}
if ($ControlMaskCase -and ([IO.Path]::GetFileName($Save) -cne $Save -or -not $Save.EndsWith('.sav', [StringComparison]::Ordinal))) {
    throw '-Save for a ControlMask game case must be a .sav filename within the configured save directory.'
}
if ($ControlMaskCase -and $ControlMaskCase -notin @('DepthFar','DepthFarOff') -and
    (-not $RestoreInstallation -or $InstallOnly -or -not $SrOnly -or
        -not $NrRuntimePath -or $NrPreset -notin @(1,2) -or $NrPasses -gt 1 -or $NrHookPoint -gt 0)) {
    throw 'ControlMask requires -RestoreInstallation, -SrOnly, exact -NrRuntimePath, explicit model A/B and single-pass Upscaled.'
}
if ($ManualImeSession -and ($Scenario -ne 'menu' -or $CaptureHoldSeconds -eq 0 -or $InstallOnly -or -not $RestoreInstallation)) {
    throw '-ManualImeSession requires menu, a nonzero hold and -RestoreInstallation; installation-only is not supported.'
}
if ($AddonAbsentControl -and $InstallOnly) { throw 'An absent-add-on control cannot be retained without a test' }
if ($DisableXeFGSdkDetours -and -not $StartNrDisabled) {
    throw '-DisableXeFGSdkDetours requires -StartNrDisabled for the startup-only isolation probe'
}
if ($XeFGUiComposition -ge 0 -and (-not $RestoreInstallation -or $InstallOnly)) {
    throw 'UI Composition tests require a protected session and -RestoreInstallation'
}
if (($TelemetrySeconds -ge 0 -or $SrOnly -or $NrRuntimePath -or $NrPreset -ge 0 -or $NrPass2Preset -ge 0 -or $NrPasses -gt 0 -or
        $EnableStreamlineFallback -or $NrHookPoint -ge 0 -or $NrPass2Stage -ge 0 -or $NrPass3Stage -ge 0 -or
        $NrPass4Stage -ge 0 -or $NrCodecMode -ge 0 -or $NrFeedMode -ge 0) -and
    (-not $RestoreInstallation -or $InstallOnly)) {
    throw 'Model tests require a protected session and -RestoreInstallation; -InstallOnly is not supported.'
}
if ($Scenario -eq 'smoke' -and -not $InstallOnly -and [string]::IsNullOrWhiteSpace($Save)) {
    throw 'Smoke game tests require an explicit -Save before installation.'
}
function Get-FgAcceptanceRuntimePlan {
    param([string]$RuntimePath, [string]$InstalledPath)
    $requestedHash = (Get-FileHash -LiteralPath $RuntimePath -Algorithm SHA256).Hash
    $installedHash = (Get-FileHash -LiteralPath $InstalledPath -Algorithm SHA256).Hash
    return [ordered]@{
        requested_path=$RuntimePath; installed_path=$InstalledPath
        sha256=$requestedHash; original_sha256=$installedHash
        version=[string](Get-Item -LiteralPath $RuntimePath).VersionInfo.FileVersion
        original_version=[string](Get-Item -LiteralPath $InstalledPath).VersionInfo.FileVersion
        reused=($requestedHash -eq $installedHash)
    }
}
function Get-FgAcceptanceCompanionPlan {
    param($Expected, [string]$CandidatePath, [string]$GameDirectory, [bool]$CanRestore,
          [ValidateSet('nexus-temporal.dll','libxess_fg.dll','libxell.dll','nvngx_dlss.dll')][string]$FileName = 'nexus-temporal.dll')
    if ($null -eq $Expected) { return $null }
    if (-not $CanRestore) { throw 'A temporal companion fixture requires a protected game run with -RestoreInstallation.' }
    $relative = "NR-Nexus/$FileName"
    $source = Join-Path (Split-Path -LiteralPath $CandidatePath) $relative
    $installed = Join-Path $GameDirectory $relative
    if ($Expected.sha256 -notmatch '^[A-Fa-f0-9]{64}$') { throw 'The candidate temporal companion needs its SHA-256.' }
    foreach ($path in @($source, $installed)) {
        $file = Get-Item -LiteralPath $path
        $directory = Get-Item -LiteralPath $file.DirectoryName
        if ($file.PSIsContainer -or $file.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint) -or
                $directory.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) { throw 'Invalid temporal companion file or directory.' }
    }
    $plan = Get-FgAcceptanceRuntimePlan $source $installed
    if ($plan.sha256 -ne $Expected.sha256) { throw "Frozen candidate temporal companion hash mismatch: $FileName" }
    return $plan
}

function Get-FgAcceptanceOpenFileHash([IO.Stream]$Stream) {
    $Stream.Position = 0
    return [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Stream))
}

function Write-FgAcceptanceProtectedFile([IO.Stream]$Source, [IO.FileStream]$Target, [string]$Digest) {
    $Source.Position = 0
    $Target.Position = 0
    $Source.CopyTo($Target)
    $Target.SetLength($Target.Position)
    $Target.Flush($true)
    if ((Get-FgAcceptanceOpenFileHash $Target) -ne $Digest) { throw 'Protected fixture write verification failed.' }
}

function Set-FgAcceptanceProtectedFixture([IO.Stream]$Source, $Plan, $Original) {
    if ($Original.path -ne $Plan.installed_path -or $Original.sha256 -ne $Plan.original_sha256) {
        throw 'Missing matching original fixture backup.'
    }
    $backup = $installed = $null
    try {
        $backup = [IO.File]::Open($Original.backup, 'Open', 'Read', 'Read')
        $installed = [IO.File]::Open($Plan.installed_path, 'Open', 'ReadWrite', 'None')
        if ((Get-FgAcceptanceOpenFileHash $source) -ne $Plan.sha256 -or
                (Get-FgAcceptanceOpenFileHash $installed) -ne $Plan.original_sha256 -or
                (Get-FgAcceptanceOpenFileHash $backup) -ne $Original.sha256) {
            throw 'Protected fixture or its backup changed before installation.'
        }
        try {
            Write-FgAcceptanceProtectedFile $source $installed $Plan.sha256
        } catch {
            $writeError = $_
            # Keep the destination locked until our own incomplete write has been undone.
            try { Write-FgAcceptanceProtectedFile $backup $installed $Original.sha256 } catch {
                throw "Fixture install failed ($($writeError.Exception.Message)); its rollback failed ($($_.Exception.Message)). Preserve the original D: backup."
            }
            throw $writeError
        }
    } finally {
        foreach ($file in @($installed, $backup)) { if ($file) { $file.Dispose() } }
    }
}

function Set-FgAcceptanceCompanionFixture($Plan, $Original) {
    if ($null -eq $Plan -or $Plan.reused) { return }
    $source = [IO.File]::Open($Plan.requested_path, 'Open', 'Read', 'Read')
    try { Set-FgAcceptanceProtectedFixture $source $Plan $Original } finally { $source.Dispose() }
}

function Restore-FgAcceptanceProtectedFixture($Plan, $Original) {
    if (-not (Test-Path -LiteralPath $Original.path -PathType Leaf)) { return $false }
    $installed = $backup = $null
    try {
        $installed = [IO.File]::Open($Original.path, 'Open', 'ReadWrite', 'None')
        $digest = Get-FgAcceptanceOpenFileHash $installed
        if ($digest -eq $Original.sha256) { return $true }
        if ($digest -ne $Plan.sha256) { return $false }
        $backup = [IO.File]::Open($Original.backup, 'Open', 'Read', 'Read')
        if ((Get-FgAcceptanceOpenFileHash $backup) -ne $Original.sha256) {
            throw 'Original protected fixture backup no longer matches.'
        }
        Write-FgAcceptanceProtectedFile $backup $installed $Original.sha256
        return $true
    } finally {
        foreach ($file in @($installed, $backup)) { if ($file) { $file.Dispose() } }
    }
}

function Remove-FgAcceptanceBinaryBackups {
    param([Parameter(Mandatory)][string]$ReceiptPath, [switch]$CurrentRun, [switch]$LegacyProcessesStopped)
    # Load test-support.ps1 before calling this function independently. A legacy
    # receipt has no owner; its caller must also confirm the game has exited.
    $receiptPath = [IO.Path]::GetFullPath($ReceiptPath)
    $run = [IO.Path]::GetDirectoryName($receiptPath)
    # AST-extracted callers have no PSScriptRoot; the shared helper retains its
    # source location and therefore the actual repository boundary.
    $supportDirectory = Split-Path -Parent (Get-Command Assert-TestArtifactPath).ScriptBlock.File
    $repo = [IO.Path]::GetFullPath((Join-Path $supportDirectory '..'))
    if ([IO.Path]::GetFileName($receiptPath) -ne 'receipt.json' -or
        [IO.Path]::GetFileName($run) -notlike 'acceptance-*' -or
        -not (@('tmp','artifacts') | Where-Object {
            $run.StartsWith((Join-Path $repo $_) + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
        })) { throw 'Backup cleanup requires a repository acceptance run receipt.' }
    Assert-TestArtifactPath $receiptPath
    $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json -AsHashtable
    $result = [ordered]@{status='protected'; deleted_files=0; deleted_bytes=[long]0}
    if ($env:NR_NEXUS_TEST_KEEP_RAW -eq '1' -or $receipt['keepRawArtifacts'] -or
        $receipt['restored'] -isnot [bool] -or -not $receipt['restored'] -or
        $receipt['restore_pending'] -or $receipt['candidate_retained']) { return $result }
    if (@(Get-Process -Name witcher3,CrashReporter -ErrorAction SilentlyContinue).Count) { return $result }
    $markerPath = Join-Path $run 'artifact-lifecycle.json'
    $state = $null
    if (Test-Path -LiteralPath $markerPath) {
        Assert-TestArtifactPath $markerPath
        $marker = Get-Content -LiteralPath $markerPath -Raw | ConvertFrom-Json -AsHashtable
        if ($marker.schema -ne 'nr-nexus-test-output/1' -or $marker['keepRawArtifacts']) { return $result }
        if ($CurrentRun) {
            $state = $global:NexusTestOutputs[$run]
            if (-not $state -or $state.ownerPid -ne $PID -or $marker.ownerPid -ne $PID -or
                $state.runId -ne $marker.runId -or $state.status -ne 'Running') {
                throw 'Backup cleanup ownership changed.'
            }
        } elseif (Test-TestOutputOwnerActive ([int]$marker.ownerPid)) { return $result }
    } elseif ($CurrentRun -or -not $LegacyProcessesStopped) { return $result }
    $backup = Join-Path $run 'backup'
    Assert-TestArtifactPath $backup
    if (-not (Test-Path -LiteralPath $backup -PathType Container)) { return $result }
    $items = @(Get-ChildItem -LiteralPath $backup -Force)
    foreach ($item in $items) { Assert-TestArtifactPath $item.FullName }
    $binaries = @($items | Where-Object { -not $_.PSIsContainer -and $_.Extension -in @('.dll','.addon','.addon64','.exe') })
    if ($CurrentRun) {
        foreach ($item in $binaries) {
            Register-TestDisposable -Directory $run -Path $item.FullName -Kind 'restored-game-binary-backup'
        }
        # Release only while disposing verified, redundant binary copies. Keep
        # the backup directory protected from later generic budget compaction.
        $retained = $state.retainedPaths
        try {
            $state.retainedPaths = @($retained | Where-Object { $_ -ne 'backup' })
            Remove-TestRegisteredDisposables $run $state
        } finally {
            $state.retainedPaths = $retained
            $state | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $markerPath -Encoding utf8
        }
    } else {
        foreach ($item in $binaries) {
            Remove-Item -LiteralPath $item.FullName -ErrorAction Stop
        }
    }
    foreach ($item in $binaries) {
        if (-not (Test-Path -LiteralPath $item.FullName)) {
            $result.deleted_files++; $result.deleted_bytes += $item.Length
        }
    }
    $result.status = if ($result.deleted_files -eq $binaries.Count) { 'cleaned' } else { 'incomplete' }
    return $result
}
function Set-WitcherFpsLimit([string]$Text, [uint32]$Limit) {
    if ([regex]::Matches($Text, '(?m)^LimitFPS=[0-9]+\r?$').Count -ne 1) {
        throw 'Expected one explicit LimitFPS game setting'
    }
    return [regex]::Replace($Text, '(?m)^LimitFPS=[0-9]+(?=\r?$)', "LimitFPS=$Limit")
}
function Get-WitcherSrSettings([string]$Provider, [string]$Resolution, [bool]$RequestSdr) {
    $settings = [ordered]@{
        EnableDLSSRR='false'; DLSSGMode='0'; XessFrameGeneration='false'; FSRFramegen='0'
    }
    # graphics.xml stores PostProcess values independently of the UI option indices.
    switch ($Provider) {
        'FSR'  { $settings.AAMode = '5'; $settings.FSR2Quality = '2' }
        'XeSS' { $settings.AAMode = '7'; $settings.XESSQuality = '4' }
        'DLSS' { $settings.AAMode = '6'; $settings.DLSSQuality = '1' }
    }
    if ($Resolution) {
        $size = [regex]::Match($Resolution, '^([1-9][0-9]{2,3})x([1-9][0-9]{2,3})$')
        if (-not $size.Success -or [int]$size.Groups[1].Value -gt 1920 -or [int]$size.Groups[2].Value -gt 1080) {
            throw 'Look replay source resolution must fit each capture plane within 1920x1080.'
        }
        $settings.Resolution = '"' + $Resolution + '"'
    }
    if ($RequestSdr) { $settings.HdrEnabled = 'false' }
    return $settings
}
function Set-WitcherGameSettings([string]$Text, $Settings) {
    foreach ($setting in $Settings.GetEnumerator()) {
        $pattern = '(?m)^' + [regex]::Escape($setting.Key) + '=([^\r\n]+)(?=\r?$)'
        if ([regex]::Matches($Text, $pattern).Count -ne 1) {
            throw "Expected one explicit $($setting.Key) game setting"
        }
        $Text = [regex]::Replace($Text, $pattern, $setting.Key + '=' + $setting.Value)
    }
    return $Text
}
function Restore-WitcherGameSettings([string]$Original, [string]$Current, $Settings) {
    $conflicts = @()
    foreach ($setting in $Settings.GetEnumerator()) {
        $pattern = '(?m)^' + [regex]::Escape($setting.Key) + '=([^\r\n]+)(?=\r?$)'
        $before = [regex]::Matches($Original, $pattern)
        $after = [regex]::Matches($Current, $pattern)
        if ($setting.Key -eq 'HudVisibility' -and $before.Count -eq 0 -and $after.Count -le 1) {
            # The HUD option may have been inserted into a file that omits defaults.
            if ($after.Count -eq 0) { continue }
            if ($after[0].Groups[1].Value -cne $setting.Value) {
                $conflicts += $setting.Key
                continue
            }
            $Current = [regex]::Replace($Current, '(?m)^HudVisibility=true(?:\r?\n|$)', '')
            if ($Original -notmatch '(?m)^\[Hud\]\r?$') {
                $Current = [regex]::Replace($Current, '(?m)^\[Hud\](?:\r?\n)?\z', '')
            }
        } elseif ($before.Count -ne 1 -or $after.Count -ne 1) {
            $conflicts += $setting.Key
        } elseif ($after[0].Groups[1].Value -ceq $setting.Value) {
            $Current = $Current.Substring(0, $after[0].Index) + $before[0].Value + $Current.Substring($after[0].Index + $after[0].Length)
        } elseif ($after[0].Value -cne $before[0].Value) {
            $conflicts += $setting.Key
        }
    }
    return @{text=$Current; conflicts=$conflicts}
}
function Get-NrTestColorSettings([ValidateRange(-1,3)][int]$CodecMode, [ValidateRange(-1,2)][int]$FeedMode) {
    $settings = @{}
    if ($CodecMode -ge 0) { $settings.NRCodecMode = $CodecMode }
    if ($FeedMode -ge 0) { $settings.NRFeedMode = $FeedMode }
    return $settings
}
function Get-NrEditReuseSettings([ValidateRange(0,1)][int]$Enabled) {
    return @{
        NREditReuse=$Enabled; NeuralUplift=1
        NRFollowInputRes=0; NRResolutionScale=1; NRAdaptiveEnabled=0
        NRLookMode=0; NRDetailStability=1; NRControlMaskEnabled=0; NRAutoMask=0
        NRPresentPreFg=1; NRPresentGuides=1; NRPresentUICorrection=0
    }
}
function Get-ControlMaskSettings(
    [ValidateSet('T0','T1','T2','T3','T4','T5','T6','GRect','BRect','DepthFar','DepthFarOff')][string]$Case,
    [int]$HookPoint = 2, [bool]$UseCoreContext = $false) {
    $settings = @{
        NRHookPoint=0; NRPasses=1; NRFollowInputRes=0; NRResolutionScale=1; NRScreenshotSource=2
        NRAutoMask=0; NRControlMaskEnabled=[int]($Case -ne 'T0')
        NRControlMaskMode=0; NRControlMaskBlendMode=0
        NRControlMaskRed=1; NRControlMaskGreen=1; NRControlMaskBlue=1
        NRLocalTone=1; NRLocalStructure=1; NRStyle=2; NRIntensity=1
        NRSkinStructure='0.8'; NRSkinIndependent=1; NRUICorrection=0
    }
    switch ($Case) {
        T1 { $settings.NRControlMaskMode = 1 }
        T2 { $settings.NRControlMaskRed = 0 }
        T3 { $settings.NRControlMaskRed = '0.5' }
        T4 { $settings.NRControlMaskGreen = 0 }
        T5 { $settings.NRControlMaskBlue = 0 }
        T6 { $settings.NRControlMaskMode = 2 }
        GRect { $settings.NRControlMaskMode = 3 }
        BRect { $settings.NRControlMaskMode = 4 }
        DepthFar {
            $settings.NRHookPoint = $HookPoint
            $settings.NRControlMaskMode = 5
            $settings.NRControlMaskUseCoreContext = [int]$UseCoreContext
            $settings.NRControlMaskDepthNear = '0.7'
            $settings.NRControlMaskDepthFar = '0.9'
        }
        DepthFarOff {
            $settings.NRHookPoint = $HookPoint
            $settings.NRControlMaskEnabled = 0
            $settings.NRControlMaskMode = 5
            $settings.NRControlMaskUseCoreContext = [int]$UseCoreContext
            $settings.NRControlMaskDepthNear = '0.7'
            $settings.NRControlMaskDepthFar = '0.9'
        }
    }
    return $settings
}
function Set-ModelDiagnosticSection([string]$Text) {
    if ($Text -match '(?m)^NRToggleKey=121\r?$') {
        throw 'F10 is already the NR toggle; choose another profile before model diagnostics.'
    }
    foreach ($entry in @{NRScreenshotKey=121; NRScreenshotSource=2; NRDebugCapturePlanes=1}.GetEnumerator()) {
        $pattern = '(?m)^' + $entry.Key + '=[^\r\n]*'
        $line = $entry.Key + '=' + $entry.Value
        if ($Text -match $pattern) {
            $Text = [regex]::Replace($Text, $pattern, $line)
        } else {
            $Text = $Text.TrimEnd() + "`r`n$line`r`n"
        }
    }
    return $Text
}
function Set-OptiFgDisabled([string]$Text, [switch]$PassThrough) {
    $sections = [regex]::Matches($Text, '(?ms)^\[FrameGen\]\r?\n(?:(?!^\[).)*')
    if ($sections.Count -ne 1) { throw 'Expected one OptiScaler FrameGen section' }
    $section = $sections[0]
    if ([regex]::Matches($section.Value, '(?m)^Enabled\s*=[^\r\n]*').Count -ne 1) {
        throw 'Expected one explicit OptiScaler FrameGen Enabled setting'
    }
    $updated = [regex]::Replace($section.Value, '(?m)^Enabled\s*=[^\r\n]*', 'Enabled = false')
    if ($PassThrough) {
        # OptiScaler selects its Streamline FG interception from these routes, even when Enabled is false.
        foreach ($key in @('FGInput','FGOutput')) {
            $pattern = '(?im)^' + $key + '[ \t]*=[^\r\n]*'
            if ([regex]::Matches($updated, $pattern).Count -ne 1) {
                throw "Expected one explicit OptiScaler FrameGen $key setting"
            }
            $updated = [regex]::Replace($updated, $pattern, "$key = NoFG")
        }
    }
    return $Text.Substring(0,$section.Index) + $updated + $Text.Substring($section.Index+$section.Length)
}
function Copy-ControlMaskGpuEvidence([string]$Directory, [string]$OutputDirectory, [string[]]$BeforeNames, [int]$Target, [switch]$XeFg) {
    $files = @(Get-ChildItem -LiteralPath $Directory -Filter 'control-mask-*.json' -File -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notin $BeforeNames })
    if ($files.Count -gt 32) { throw 'Unexpected number of new ControlMask GPU evidence files' }
    [void][IO.Directory]::CreateDirectory($OutputDirectory)
    $records = @()
    $complete = @()
    foreach ($file in $files) {
        if ($file.Length -gt 32MB) { throw 'ControlMask GPU evidence exceeds the bounded export size' }
        $copy = Join-Path $OutputDirectory $file.Name
        if (Test-Path -LiteralPath $copy) { throw 'Refusing to replace ControlMask GPU evidence' }
        Copy-Item -LiteralPath $file.FullName -Destination $copy -ErrorAction Stop
        $record = [ordered]@{file=$file.Name;sha256=(Get-FileHash -LiteralPath $copy).Hash;status='unreadable'}
        try {
            $json = Get-Content -LiteralPath $copy -Raw | ConvertFrom-Json
            $record.status = $json.status
            if ($json.status -eq 'terminal' -and $json.schema -eq 'control_mask_capture_v1') {
                $record.summary = $json.summary
                $validEvents = @($json.events | Where-Object { $_.status -eq 'valid' })
                $invalidEvents = @($validEvents | Where-Object { $_.samples -ne 1 -or $null -eq $_.timing_us })
                if ($XeFg) {
                    if ($json.scope -ne 'xefg_single_backbuffer_service') { throw 'Missing full XeFG service timing scope' }
                    $invalidEvents += @($validEvents | Where-Object {
                        -not $_.xefg.output_ready -or $null -eq $_.timing_us.service_total -or
                        $null -eq $_.timing_us.staging -or $null -eq $_.timing_us.writeback -or
                        ($_.xefg.model_evaluates -eq 0 -and -not $_.xefg.reuse)
                    })
                } else {
                    $invalidEvents += @($validEvents | Where-Object { -not $_.context.ngx_accepted })
                }
                if ($validEvents.Count -ne $json.summary.actual_valid -or $invalidEvents.Count) {
                    throw 'GPU summary does not match the actual valid raw records'
                }
                if ($json.summary.reason -eq 'target_reached' -and $json.summary.actual_valid -ge $Target -and
                    $json.summary.dropped -eq 0 -and $json.summary.overflow -eq 0 -and $json.summary.pending_stop -eq 0) {
                    $complete += $file.Name
                }
            }
        } catch { $record.error = $_.Exception.Message }
        $records += $record
    }
    return [ordered]@{target_valid_samples=$Target;target_reached=($complete.Count -eq 1);files=$records
        measurement=$(if ($XeFg) { 'Full single-Backbuffer XeFG service GPU cost; CPU service entry intervals are not display intervals.' }
            else { 'Original per-pass GPU Evaluate interval includes mask generation; not independent mask cost.' })}
}
function Set-FgPresentSection([string]$Text, [bool]$BlockHudless) {
    if ($Text -notmatch '(?m)^NRHookPoint=') { throw 'NRHookPoint is missing' }
    $Text = [regex]::Replace($Text, '(?m)^NRHookPoint=[^\r\n]*', 'NRHookPoint=2')
    # Explicit test choices must survive the production one-time migration.
    if ($Text -match '(?m)^NRPresentBlockHudlessConfigVersion=') {
        $Text = [regex]::Replace($Text, '(?m)^NRPresentBlockHudlessConfigVersion=[^\r\n]*', 'NRPresentBlockHudlessConfigVersion=1')
    } else {
        $Text = $Text.TrimEnd() + "`r`nNRPresentBlockHudlessConfigVersion=1`r`n"
    }
    $taskPolicy = 'NRPresentBlockHudless=' + [int]$BlockHudless
    if ($Text -match '(?m)^NRPresentBlockHudless=') {
        return [regex]::Replace($Text, '(?m)^NRPresentBlockHudless=[^\r\n]*', $taskPolicy)
    }
    return $Text.TrimEnd() + "`r`n$taskPolicy`r`n`r`n"
}
function Set-StreamlineFallback([string]$Text) {
    $pattern = '(?m)^EnableHooks=[^\r\n]*'
    $matches = [regex]::Matches($Text, $pattern)
    if ($matches.Count -gt 1) { throw 'Ambiguous EnableHooks setting' }
    if ($matches.Count -eq 1) { return [regex]::Replace($Text, $pattern, 'EnableHooks=1') }
    $lineEnding = if ($Text.Contains("`r`n")) { "`r`n" } else { "`n" }
    return $Text.TrimEnd() + $lineEnding + 'EnableHooks=1' + $lineEnding
}
function Set-XeFgUiComposition([string]$Text, [bool]$Enabled) {
    $sections = [regex]::Matches($Text, '(?ms)^\[XeFG\]\r?\n(?:(?!^\[).)*')
    if ($sections.Count -ne 1) { throw 'Expected one XeFG configuration section' }
    $section = $sections[0]
    if ([regex]::Matches($section.Value, '(?m)^UIComposition\s*=').Count -ne 1) {
        throw 'Expected one explicit XeFG UIComposition setting'
    }
    $value = ('UIComposition = ' + $Enabled.ToString().ToLowerInvariant())
    $updated = [regex]::Replace($section.Value, '(?m)^UIComposition\s*=[^\r\n]*', $value)
    return $Text.Substring(0,$section.Index) + $updated + $Text.Substring($section.Index+$section.Length)
}
function Set-XeFgDetourSetting([string]$Text, [bool]$Enabled) {
    $taskPolicy = 'NRXeFGSdkDetours=' + [int]$Enabled
    if ($Text -match '(?m)^NRXeFGSdkDetours=') {
        return [regex]::Replace($Text, '(?m)^NRXeFGSdkDetours=[^\r\n]*', $taskPolicy)
    }
    return $Text.TrimEnd() + [Environment]::NewLine + $taskPolicy + [Environment]::NewLine + [Environment]::NewLine
}
function Set-XeFgExtensionLogging([string]$Text) {
    $pattern = '(?m)^DisableLogging[^\S\r\n]*=[^\S\r\n]*(true|false)[^\S\r\n]*(?=\r?$)'
    if ([regex]::Matches($Text, $pattern).Count -ne 1) { throw 'Expected one XeFGUnlock DisableLogging setting' }
    return [regex]::Replace($Text, $pattern, 'DisableLogging=false')
}
function Read-FgAcceptanceUpdatePreferences([string]$Path, [string]$RepositoryRoot) {
    if ([string]::IsNullOrWhiteSpace($Path) -or $Path -match '\p{Cc}') {
        throw '-UpdatePreferencesPath must name a JSON file below repository tmp/ or artifacts/.'
    }
    $utf8 = [Text.UTF8Encoding]::new($false, $true)
    $null = $utf8.GetByteCount($Path)
    $source = Resolve-NexusProjectPath -Root $RepositoryRoot -Path $Path
    if ([IO.Path]::GetExtension($source) -ine '.json' -or
        -not (@('tmp','artifacts') | Where-Object {
            $source.StartsWith((Join-Path $RepositoryRoot $_) + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
        }) -or -not (Test-Path -LiteralPath $source -PathType Leaf)) {
        throw '-UpdatePreferencesPath must name a JSON file below repository tmp/ or artifacts/.'
    }

    $bytes = [IO.File]::ReadAllBytes($source)
    $json = $utf8.GetString($bytes)
    if ($json.StartsWith([char]0xFEFF)) { $json = $json.Substring(1) }
    $document = [System.Text.Json.JsonDocument]::Parse($json, [System.Text.Json.JsonDocumentOptions]::new())
    $requested = [ordered]@{}
    try {
        if ($document.RootElement.ValueKind -ne 'Object') { throw 'Update preferences must be a JSON object.' }
        foreach ($property in $document.RootElement.EnumerateObject()) {
            $name = $property.Name
            $value = $property.Value
            if ($name -cnotin @('AutoCheck','DownloadDirectory','NextAutoCheckUtc') -or $requested.Contains($name)) {
                throw 'Update preferences contain an unknown or duplicate field.'
            }
            switch ($name) {
                'AutoCheck' {
                    if ($value.ValueKind -notin @('True','False')) { throw 'AutoCheck must be a JSON boolean.' }
                    $requested[$name] = $value.GetBoolean()
                }
                'DownloadDirectory' {
                    if ($value.ValueKind -ne 'String') { throw 'DownloadDirectory must be a JSON string.' }
                    $directory = $value.GetString()
                    if ($directory -match '\p{Cc}' -or $directory.IndexOfAny([IO.Path]::GetInvalidPathChars()) -ge 0 -or
                        $directory.EndsWith(' ') -or ($directory -ne '' -and -not [IO.Path]::IsPathFullyQualified($directory))) {
                        throw 'DownloadDirectory must be empty or a fully qualified path that ReShade can preserve.'
                    }
                    $requested[$name] = $directory
                }
                'NextAutoCheckUtc' {
                    $utc = 0L
                    if ($value.ValueKind -ne 'Number' -or -not $value.TryGetInt64([ref]$utc) -or $utc -lt 0) {
                        throw 'NextAutoCheckUtc must be a nonnegative JSON int64.'
                    }
                    $requested[$name] = $utc
                }
            }
        }
        if ($requested.Count -ne 3) { throw 'Update preferences require AutoCheck, DownloadDirectory and NextAutoCheckUtc.' }
    } finally {
        $document.Dispose()
    }
    return [ordered]@{
        source_sha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
        requested=$requested
    }
}
function Set-FgAcceptanceUpdateSection([string]$Text, $Preferences) {
    $name = 'RenoDX.DLSS5.Update'
    $headers = [regex]::Matches($Text, '(?m)^[ \t]*\[[^\r\n]*(?:\r?\n|\z)')
    $section = $null
    $bodyEnd = $Text.Length
    foreach ($header in $headers) {
        if ($header.Value.Split(']', 2)[0].Trim([char[]]" `t`r`n[") -ceq $name) {
            if ($null -ne $section) { throw "Duplicate [$name] sections in ReShade.ini." }
            $section = $header
        } elseif ($null -ne $section -and $bodyEnd -eq $Text.Length) {
            $bodyEnd = $header.Index
        }
    }
    $newline = [regex]::Match($Text, '\r?\n').Value
    if ($null -ne $section) {
        $sectionNewline = [regex]::Match($section.Value, '\r?\n\z').Value
        if ($sectionNewline) { $newline = $sectionNewline }
    }
    if (-not $newline) { $newline = [Environment]::NewLine }
    # ReShade's scalar string format doubles literal commas inside a value.
    $values = @(
        "AutoCheck=$([int]$Preferences.AutoCheck)"
        "DownloadDirectory=$($Preferences.DownloadDirectory.Replace(',', ',,'))"
        "NextAutoCheckUtc=$($Preferences.NextAutoCheckUtc.ToString([Globalization.CultureInfo]::InvariantCulture))"
    ) -join $newline
    if ($null -eq $section) {
        if ($Text.Length -gt 0 -and -not $Text.EndsWith("`n")) { $Text += $newline }
        return $Text + "[$name]" + $newline + $values + $newline
    }

    $bodyStart = $section.Index + $section.Length
    $body = $Text.Substring($bodyStart, $bodyEnd - $bodyStart)
    # Remove old entries for these keys so ReShade reads exactly one value per key.
    $body = [regex]::Replace($body, '(?m)^[ \t]*(?:AutoCheck|DownloadDirectory|NextAutoCheckUtc)[ \t]*(?:=[^\r\n]*)?(?:\r?\n|\z)', '')
    $prefix = $Text.Substring(0, $bodyStart)
    if (-not $prefix.EndsWith("`n")) { $prefix += $newline }
    return $prefix + $values + $newline + $body + $Text.Substring($bodyEnd)
}
function Set-FgAcceptanceConfigFixture([string]$Path, [byte[]]$Bytes) {
    # Install a separate file at ReShade's normal path so it can flush normally.
    $staged = Join-Path ([IO.Path]::GetDirectoryName($Path)) ('.nr-nexus-' + [guid]::NewGuid().ToString('N') + '.tmp')
    $stream = [IO.File]::Open($staged, 'CreateNew', 'Write', 'None')
    try {
        try { $stream.Write($Bytes, 0, $Bytes.Length) } finally { $stream.Dispose() }
        if ([IO.File]::Exists($Path)) {
            [IO.File]::Replace($staged, $Path, [NullString]::Value)
        } else {
            [IO.File]::Move($staged, $Path)
        }
    } finally {
        [IO.File]::Delete($staged)
    }
}
function Get-FgAcceptanceUpdateEvidence([byte[]]$Bytes) {
    $text = [Text.UTF8Encoding]::new($false, $true).GetString($Bytes).TrimStart([char]0xFEFF)
    $sections = [regex]::Matches($text, '(?ms)^[ \t]*\[RenoDX\.DLSS5\.Update\][ \t]*\r?$\n?(?:(?!^[ \t]*\[).)*')
    return [ordered]@{
        final_sha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($Bytes))
        update_section=$(if ($sections.Count -eq 1) { $sections[0].Value })
    }
}
function Restore-FgAcceptanceConfigFixture($Original) {
    $bytes = [IO.File]::ReadAllBytes($Original.backup)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)) -ne $Original.sha256) {
        throw 'Update preferences restoration backup hash mismatch'
    }
    Set-FgAcceptanceConfigFixture $Original.path $bytes
    if ((Get-FileHash -LiteralPath $Original.path).Hash -ne $Original.sha256) {
        throw 'Acceptance restoration hash mismatch'
    }
}
$taskRoot = Split-Path -Parent $PSScriptRoot
$taskUpdatePreferences = $null
if ($PSBoundParameters.ContainsKey('UpdatePreferencesPath')) {
    . (Join-Path $PSScriptRoot 'project-paths.ps1')
    $taskUpdatePreferences = Read-FgAcceptanceUpdatePreferences $UpdatePreferencesPath $taskRoot
}
$OutputRoot = [IO.Path]::GetFullPath($OutputRoot)
if (-not (@('tmp','artifacts') | Where-Object { $OutputRoot.StartsWith((Join-Path $taskRoot $_) + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) })) {
    throw 'Acceptance output must remain below repository tmp/ or artifacts/.'
}
$Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $taskRepository
$PSBoundParameters['Python'] = $Python
. (Join-Path $PSScriptRoot 'game-test/normal-context.ps1')
$taskContextExitCode = Invoke-NormalGameTestContext -EntryScript $PSCommandPath -Parameters $PSBoundParameters -Python $Python
if ($null -ne $taskContextExitCode) { exit $taskContextExitCode }
if (-not (Test-Path -LiteralPath $TargetPath -PathType Leaf)) { throw 'Missing local target configuration.' }
$taskTarget = Get-Content -LiteralPath $TargetPath -Raw | ConvertFrom-Json
$taskPerformanceTarget = [double]$taskTarget.performance_target_fps
if ($taskPerformanceTarget -le 0) { throw 'Configure performance_target_fps in the local target.' }
$taskGame = (Resolve-Path -LiteralPath $GameBinaryDirectory).Path
$taskGpuDirectory = Join-Path $taskGame 'NR Diagnostics'
$taskGpuBefore = @(Get-ChildItem -LiteralPath $taskGpuDirectory -Filter 'control-mask-*.json' -File -ErrorAction SilentlyContinue | ForEach-Object Name)
$taskManifestPath = (Resolve-Path -LiteralPath $CandidateManifest).Path
$taskManifest = Get-Content -LiteralPath $taskManifestPath -Raw | ConvertFrom-Json
$taskCandidate = $taskManifest.candidate_dll.copy
$taskDll = Join-Path $taskGame 'renodx-dlss5.addon64'
$taskConfig = Join-Path $taskGame 'ReShade.ini'
$taskGameConfig = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'The Witcher 3/dx12user.settings'
$taskBackupFiles = @($taskDll, $taskConfig)
$taskCompanionPlan = Get-FgAcceptanceCompanionPlan $taskManifest.candidate_temporal_companion $taskCandidate.path $taskGame (
    $RestoreInstallation -and -not $InstallOnly -and -not $AddonAbsentControl)
$taskIntelPlans = @()
$taskSrRuntimePlan = $null
if ($UnifiedSr -or $StandaloneXeFg3x) {
    $taskLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/temporal-lock.json') -Raw | ConvertFrom-Json
}
if ($UnifiedSr) {
    $taskExpected = @($taskLock.redistributables | Where-Object package -ceq 'NR-Nexus/nvngx_dlss.dll')
    if ($taskExpected.Count -ne 1) { throw 'Missing or ambiguous DLSS SR runtime lock.' }
    $taskSrRuntimePlan = Get-FgAcceptanceCompanionPlan $taskExpected[0] $taskCandidate.path $taskGame $RestoreInstallation 'nvngx_dlss.dll'
}
if ($StandaloneXeFg3x) {
    if (-not $taskCompanionPlan) { throw 'StandaloneXeFg3x requires candidate_temporal_companion in the manifest.' }
    foreach ($taskLibrary in 'libxess_fg.dll','libxell.dll') {
        $taskExpected = @($taskLock.redistributables | Where-Object package -eq "NR-Nexus/$taskLibrary")
        if ($taskExpected.Count -ne 1) { throw "Missing or ambiguous Intel runtime lock: $taskLibrary" }
        $taskIntelPlans += Get-FgAcceptanceCompanionPlan $taskExpected[0] $taskCandidate.path $taskGame $RestoreInstallation $taskLibrary
    }
}
foreach ($taskPlan in @($taskCompanionPlan, $taskSrRuntimePlan) + $taskIntelPlans) {
    if ($taskPlan -and -not $taskPlan.reused) { $taskBackupFiles += $taskPlan.installed_path }
}
$taskExtensionConfig = $null
if ($XeFgExtensionLogging) {
    $taskExtensionConfig = Join-Path $taskGame 'OptiScaler/plugins/XeFGUnlock.ini'
    if (-not (Test-Path -LiteralPath $taskExtensionConfig -PathType Leaf)) { throw 'Missing installed XeFGUnlock config' }
    $taskBackupFiles += $taskExtensionConfig
}
$taskRuntimePlan = $null
if ($NrRuntimePath) {
    $taskRuntimeVersion = (Get-Item -LiteralPath $NrRuntimePath).VersionInfo
    if ($taskRuntimeVersion.FileMajorPart -ne 310 -or $taskRuntimeVersion.FileMinorPart -ne 9 -or
        $taskRuntimeVersion.FileBuildPart -ne 16 -or $taskRuntimeVersion.FilePrivatePart -ne 0) {
        throw 'The dual-model test requires the identified 310.9.16 runtime.'
    }
    $taskRuntimePlan = Get-FgAcceptanceRuntimePlan $NrRuntimePath (Join-Path $taskGame 'nvngx_dlssnr.dll')
    if (-not $taskRuntimePlan.reused) { $taskBackupFiles += Join-Path $taskGame 'nvngx_dlssnr.dll' }
}
$taskOptiPath = Join-Path $taskGame 'OptiScaler.ini'
if ($DisableOptiScalerFg -or $PassThroughOptiScalerFg -or $CleanEnvironment -or $XeFGUiComposition -ge 0 -or
    ($ControlMaskCase -and $ControlMaskCase -notin @('DepthFar','DepthFarOff'))) {
    $taskBackupFiles += $taskOptiPath
}
if ($CleanEnvironment) {
    $taskBackupFiles += Join-Path $taskGame 'ReShadePreset.ini'
}
if ($SdrGameOutput -or $ShowGameHud -or $SrOnly -or $null -ne $taskGameFpsLimit) {
    if (-not (Test-Path -LiteralPath $taskGameConfig -PathType Leaf)) { throw 'Missing game HDR settings file' }
    $taskBackupFiles += $taskGameConfig
}
$taskSrSettings = $null
if ($SrOnly) {
    $taskSrSettings = Get-WitcherSrSettings $SrProvider $LookReplaySourceResolution ([bool]$SdrGameOutput)
    $null = Set-WitcherGameSettings ([IO.File]::ReadAllText($taskGameConfig)) $taskSrSettings
}
if ($SdrGameOutput) {
    $taskHdrMatches = [regex]::Matches([IO.File]::ReadAllText($taskGameConfig), '(?m)^HdrEnabled=(true|false)\r?$')
    if ($taskHdrMatches.Count -ne 1) { throw 'Expected one explicit HdrEnabled game setting' }
}
if ($null -ne $taskGameFpsLimit) {
    $taskFpsText = [IO.File]::ReadAllText($taskGameConfig)
    $null = Set-WitcherFpsLimit $taskFpsText $taskGameFpsLimit
    $taskOriginalFpsLimit = [int][regex]::Match($taskFpsText, '(?m)^LimitFPS=([0-9]+)\r?$').Groups[1].Value
}
if ($ShowGameHud) {
    $taskHudText = [IO.File]::ReadAllText($taskGameConfig)
    $taskHudMatches = [regex]::Matches($taskHudText, '(?m)^HudVisibility=[^\r\n]*')
    if ($taskHudMatches.Count -gt 1 -or
        ($taskHudMatches.Count -eq 1 -and $taskHudMatches[0].Value -notmatch '^HudVisibility=(true|false)$') -or
        [regex]::Matches($taskHudText, '(?m)^\[Hud\]\r?$').Count -gt 1) {
        throw 'Ambiguous or invalid HudVisibility game setting'
    }
}
foreach ($taskFile in @($taskBackupFiles) + @($taskCandidate.path)) {
    if (-not (Test-Path -LiteralPath $taskFile -PathType Leaf)) { throw "Missing acceptance input: $taskFile" }
}
if ((Get-FileHash -LiteralPath $taskCandidate.path).Hash -ne $taskCandidate.sha256) { throw 'Frozen candidate hash mismatch' }
$taskRunning = @(Get-Process -Name witcher3,CrashReporter -ErrorAction SilentlyContinue)
if ($taskRunning.Count) { throw 'Game or crash reporter is already running; installation was not changed' }
if ($taskUpdatePreferences) {
    $null = Set-FgAcceptanceUpdateSection ([IO.File]::ReadAllText($taskConfig)) $taskUpdatePreferences.requested
}
$taskRun = Join-Path $OutputRoot ('acceptance-' + [DateTime]::UtcNow.ToString('yyyyMMddTHHmmssZ'))
. (Join-Path $PSScriptRoot '../tests/test-support.ps1')
# Keep acceptance cleanup scoped to this output; run-tests owns workspace-wide sweeps.
$taskRun = Initialize-TestOutput $taskRun
$taskOutputState = $global:NexusTestOutputs[$taskRun]
# This protection survives wrapper failure and orphan/budget maintenance.
$taskOutputState.retainedPaths = @('backup')
$taskOutputState | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $taskRun 'artifact-lifecycle.json') -Encoding utf8
$taskReceiptPath = Join-Path $taskRun 'receipt.json'
$taskGameRuns = Join-Path $taskRun 'game-runs'
$taskOutcome = 'Failed'
$taskConfigBackupLock = $null
try {
$taskBackup = Join-Path $taskRun 'backup'
New-Item -ItemType Directory -Path $taskBackup | Out-Null
$taskOriginal = @()
foreach ($taskFile in $taskBackupFiles) {
    $taskCopy = Join-Path $taskBackup (Split-Path -Leaf $taskFile)
    Copy-Item -LiteralPath $taskFile -Destination $taskCopy
    $taskHash = (Get-FileHash -LiteralPath $taskFile).Hash
    if ((Get-FileHash -LiteralPath $taskCopy).Hash -ne $taskHash) { throw 'Acceptance backup hash mismatch' }
    $taskOriginal += [ordered]@{path=$taskFile;backup=$taskCopy;sha256=$taskHash}
}
$taskReceipt = [ordered]@{
    started_utc=[DateTimeOffset]::UtcNow.ToString('o'); manifest=$taskManifestPath
    selected_save=$Save
    candidate_sha256=$taskCandidate.sha256; original_files=$taskOriginal
    installation_verified=$false; runtime_verified=$false; restored=$false
    test_exit_code=$null; visual_quality='not_tested'; performance_target_fps=$taskPerformanceTarget
    gpu_timers_requested=[bool]$GpuTimers
    requested_telemetry_seconds=$TelemetrySeconds
    nr_model_test=@{runtime=$NrRuntimePath; main=$NrPreset; pass2=$NrPass2Preset; passes=$NrPasses}
    nr_color_test=(Get-NrTestColorSettings $NrCodecMode $NrFeedMode)
    nr_runtime_test=$taskRuntimePlan
    temporal_companion_test=$taskCompanionPlan
    sr_runtime_test=$taskSrRuntimePlan
    standalone_xefg_3x=$(if ($StandaloneXeFg3x) { @{intel_runtime=$taskIntelPlans} } else { $null })
    nr_stage_test=@{hook=$NrHookPoint; pass2=$NrPass2Stage; pass3=$NrPass3Stage; pass4=$NrPass4Stage}
    nr_edit_reuse_test=$(if ($NrEditReuse -ge 0) { Get-NrEditReuseSettings $NrEditReuse } else { $null })
    control_mask_case=$ControlMaskCase
    requested_control_mask_use_core_context=[bool]$ControlMaskUseCoreContext
    requested_control_mask_auto_mask=$ControlMaskAutoMask
    requested_control_mask_blend_mode=$ControlMaskBlendMode
    requested_control_mask_depth_near=$(if ($taskHasMaskNear) { $ControlMaskDepthNear } else { $null })
    requested_control_mask_depth_far=$(if ($taskHasMaskFar) { $ControlMaskDepthFar } else { $null })
    control_mask_gpu_capture=@{target_valid_samples=$ControlMaskGpuSamples; seconds=$ControlMaskGpuSeconds; warmup_seconds=$ControlMaskGpuWarmupSeconds}
    xefg_gpu_capture=[bool]$XeFgGpuCapture
    xefg_extension_logging=[bool]$XeFgExtensionLogging
    look_replay_game_settings=$(if ($LookReplaySourceResolution) { $taskSrSettings } else { $null })
    temporary_game_sdr=[bool]$SdrGameOutput
    game_fps_limit=$(if ($null -ne $taskGameFpsLimit) { @{original=$taskOriginalFpsLimit; requested=$taskGameFpsLimit; configured=$false} } else { $null })
    start_nr_disabled=[bool]$StartNrDisabled
    requested_sr_only=[bool]$SrOnly
    sr_test=$(if ($SrOnly) { @{provider=$SrProvider; game_settings=$taskSrSettings; nexus_settings=$taskSrOverrides} } else { $null })
    nvidia_vfg_test=$(if ($NvidiaVfgSdkDirectory) { @{multiplier=$NvidiaVfgMultiplier; model=$NvidiaVfgModel} } else { $null })
    pass_through_optiscaler_fg_requested=[bool]$PassThroughOptiScalerFg
    clean_environment=[bool]$CleanEnvironment
    block_optional_hudless=[bool]$BlockOptionalHudless
    requested_xefg_ui_composition=$XeFGUiComposition
    disable_xefg_sdk_detours=[bool]$DisableXeFGSdkDetours
    temporary_game_hud_visible=[bool]$ShowGameHud
    temporary_overlay_key=$(if ($IsolateOverlayKey) { 'F7' } else { $null })
    model_diagnostic_capture=[bool]$ModelDiagnosticCapture
    enable_streamline_fallback_requested=[bool]$EnableStreamlineFallback
    install_only=[bool]$InstallOnly
    manual_ime_session=[bool]$ManualImeSession
    candidate_retained=$false; test_changes_restored=$false
    capture_run_owner_id=$taskOutputState.runId
    keepRawArtifacts=($env:NR_NEXUS_TEST_KEEP_RAW -eq '1')
    isolated_addons=@()
}
if ($taskUpdatePreferences) {
    $taskReceipt.restore_installation = [bool]$RestoreInstallation
    $taskUpdatePreferences.run_id = $taskOutputState.runId
    $taskReceipt.update_preferences = $taskUpdatePreferences
}
$taskReceiptPath = Join-Path $taskRun 'receipt.json'
$taskReceipt | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $taskReceiptPath -Encoding utf8
if ($taskUpdatePreferences) {
    $taskConfigOriginal = $taskOriginal | Where-Object { $_.path -eq $taskConfig }
    $taskConfigBackupLock = [IO.File]::Open($taskConfigOriginal.backup, 'Open', 'Read', 'Read')
    $taskFixtureArguments = @('-B', (Join-Path $PSScriptRoot 'game-test/runner.py'), '--target', $TargetPath,
        '--output-root', $taskGameRuns, '--scenario', $Scenario, '--capture-hold-seconds', "$CaptureHoldSeconds",
        '--update-preferences-receipt', $taskReceiptPath, '--local-output-maintenance')
    if ($Save) { $taskFixtureArguments += @('--save', $Save) }
    if ($CaptureScript) { $taskFixtureArguments += @('--capture-script', $CaptureScript) }
    if ($ManualImeSession) { $taskFixtureArguments += '--manual-ime-session' }
    & $Python @taskFixtureArguments --preflight | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'Update preferences fixture preflight failed before installation.' }
    if ($AddonAbsentControl) { $taskFixtureArguments += '--addon-absent-control' }
}
$taskOptiPlan = $null
if ($DisableOptiScalerFg -or $PassThroughOptiScalerFg) {
    $taskOptiOriginal = $taskOriginal | Where-Object { $_.path -eq $taskOptiPath }
    $taskOptiBytes = [IO.File]::ReadAllBytes($taskOptiOriginal.backup)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskOptiBytes)) -ne $taskOptiOriginal.sha256) {
        throw 'OptiScaler configuration backup hash mismatch'
    }
    $taskOptiUtf8 = [Text.UTF8Encoding]::new($false, $true)
    $taskOptiText = Set-OptiFgDisabled ($taskOptiUtf8.GetString($taskOptiBytes)) -PassThrough:$PassThroughOptiScalerFg
    if ($XeFGUiComposition -ge 0) { $taskOptiText = Set-XeFgUiComposition $taskOptiText ($XeFGUiComposition -eq 1) }
    $taskOptiBytes = $taskOptiUtf8.GetBytes($taskOptiText)
    $taskOptiPlan = @{
        installed_path=$taskOptiPath; original_sha256=$taskOptiOriginal.sha256
        sha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskOptiBytes))
    }
}
$taskChanged = $false
$taskCompanionAttempts = @()
try {
    foreach ($taskPlan in @($taskCompanionPlan, $taskSrRuntimePlan) + $taskIntelPlans) {
        if (-not $taskPlan -or $taskPlan.reused) { continue }
        $taskCompanionOriginal = $taskOriginal | Where-Object { $_.path -eq $taskPlan.installed_path }
        $taskCompanionAttempts += $taskCompanionOriginal
        Set-FgAcceptanceCompanionFixture $taskPlan $taskCompanionOriginal
    }
    $taskChanged = $true
    if ($taskExtensionConfig) {
        $taskExtensionText = [IO.File]::ReadAllText($taskExtensionConfig)
        [IO.File]::WriteAllText($taskExtensionConfig, (Set-XeFgExtensionLogging $taskExtensionText), [Text.UTF8Encoding]::new($false))
    }
    if ($CleanEnvironment) {
        $taskOtherAddons = @(Get-ChildItem -LiteralPath $taskGame -File | Where-Object {
            $_.Extension -in @('.addon', '.addon64') -and $_.FullName -ne $taskDll
        })
        foreach ($taskAddon in $taskOtherAddons) {
            $taskResolved = (Resolve-Path -LiteralPath $taskAddon.FullName).Path
            if ([IO.Path]::GetDirectoryName($taskResolved) -ne $taskGame) { throw 'Add-on outside the game directory' }
            $taskIsolated = Join-Path $taskBackup $taskAddon.Name
            $taskAddonHash = (Get-FileHash -LiteralPath $taskResolved).Hash
            Copy-Item -LiteralPath $taskResolved -Destination $taskIsolated
            if ((Get-FileHash -LiteralPath $taskIsolated).Hash -ne $taskAddonHash) { throw 'Add-on backup mismatch' }
            $taskIsolation = [ordered]@{path=$taskResolved;backup=$taskIsolated;sha256=$taskAddonHash;isolated=$false}
            $taskReceipt.isolated_addons += $taskIsolation
            $taskReceipt | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $taskReceiptPath -Encoding utf8
            $taskDisabledPath = $taskResolved + '.fg-clean-disabled'
            if (Test-Path -LiteralPath $taskDisabledPath) { throw 'Existing isolated add-on target' }
            Move-Item -LiteralPath $taskResolved -Destination $taskDisabledPath
            $taskIsolation.isolated = $true
            $taskIsolation.disabled_path = $taskDisabledPath
            $taskReceipt | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $taskReceiptPath -Encoding utf8
        }
    }
    if ($AddonAbsentControl) {
        # A verified backup is already in original_files. Keep the control
        # absence explicit; finally restores the original project candidate.
        Remove-Item -LiteralPath $taskDll
        $taskReceipt.addon_absent_control = $true
    } else {
        Copy-Item -LiteralPath $taskCandidate.path -Destination $taskDll
        if ((Get-FileHash -LiteralPath $taskDll).Hash -ne $taskCandidate.sha256) { throw 'Installed candidate hash mismatch' }
    }
    if ($NrRuntimePath -and -not $taskRuntimePlan.reused) {
        Copy-Item -LiteralPath $NrRuntimePath -Destination (Join-Path $taskGame 'nvngx_dlssnr.dll')
        if ((Get-FileHash -LiteralPath $NrRuntimePath).Hash -ne
            (Get-FileHash -LiteralPath (Join-Path $taskGame 'nvngx_dlssnr.dll')).Hash) {
            throw 'Installed NR runtime hash mismatch'
        }
    }
    if ($taskOptiPlan) {
        $taskOptiStream = [IO.MemoryStream]::new($taskOptiBytes, $false)
        try { Set-FgAcceptanceProtectedFixture $taskOptiStream $taskOptiPlan $taskOptiOriginal } finally { $taskOptiStream.Dispose() }
        $taskReceipt.test_optiscaler_fg_config_sha256 = $taskOptiPlan.sha256
        if ($XeFGUiComposition -ge 0) { $taskReceipt.test_xefg_config_sha256 = $taskOptiPlan.sha256 }
    } else {
        if ($ControlMaskCase -and $ControlMaskCase -notin @('DepthFar','DepthFarOff')) {
            [IO.File]::WriteAllText($taskOptiPath,
                (Set-OptiFgDisabled ([IO.File]::ReadAllText($taskOptiPath))), [Text.UTF8Encoding]::new($false))
            $taskReceipt.test_optiscaler_fg_config_sha256 = (Get-FileHash -LiteralPath $taskOptiPath).Hash
        }
        if ($XeFGUiComposition -ge 0) {
            [IO.File]::WriteAllText($taskOptiPath,
                (Set-XeFgUiComposition ([IO.File]::ReadAllText($taskOptiPath)) ($XeFGUiComposition -eq 1)),
                [Text.UTF8Encoding]::new($false))
            $taskReceipt.test_xefg_config_sha256 = (Get-FileHash -LiteralPath $taskOptiPath).Hash
        }
    }
    $taskConfigText = [IO.File]::ReadAllText($taskConfig)
    if ($IsolateOverlayKey) {
        # Home also toggles the game's HUD in some profiles. Only the backed-up
        # ReShade input section is changed; the whole file is restored in finally.
        $taskInputSections = [regex]::Matches($taskConfigText, '(?ms)^\[INPUT\]\r?\n(?:(?!^\[).)*')
        if ($taskInputSections.Count -ne 1) { throw 'Expected one ReShade INPUT section' }
        $taskInput = $taskInputSections[0]
        if ([regex]::Matches($taskInput.Value, '(?m)^KeyOverlay=').Count -ne 1) { throw 'Expected one overlay shortcut' }
        $taskInputText = [regex]::Replace($taskInput.Value, '(?m)^KeyOverlay=[^\r\n]*', 'KeyOverlay=118,0,0,0')
        $taskConfigText = $taskConfigText.Substring(0,$taskInput.Index) + $taskInputText + $taskConfigText.Substring($taskInput.Index+$taskInput.Length)
    }
    $taskSection = [regex]::Match($taskConfigText, '(?ms)^\[RenoDX\.DLSS5\]\r?\n(?:(?!^\[).)*')
    if (-not $taskSection.Success) { throw 'RenoDX configuration section is missing' }
    $taskSectionText = $taskSection.Value
    $taskSectionText = Set-FgPresentSection $taskSectionText ([bool]$BlockOptionalHudless)
    $taskSectionText = Set-XeFgDetourSetting $taskSectionText (-not [bool]$DisableXeFGSdkDetours)
    if ($EnableStreamlineFallback) { $taskSectionText = Set-StreamlineFallback $taskSectionText }
    $taskModelSettings = Get-NrTestColorSettings $NrCodecMode $NrFeedMode
    foreach ($taskSetting in $taskSrOverrides.GetEnumerator()) {
        $taskModelSettings[$taskSetting.Key] = $taskSetting.Value
    }
    if ($NvidiaVfgSdkDirectory) {
        $taskModelSettings.NRIndependentFG = 1
        $taskModelSettings.NRIndependentFGBackend = 2
        $taskModelSettings.NRIndependentVFGSdkDirectory = $NvidiaVfgSdkDirectory
        $taskModelSettings.NRIndependentVFGMultiplier = $NvidiaVfgMultiplier
        $taskModelSettings.NRIndependentVFGModel = $NvidiaVfgModel
        $taskModelSettings.NRTemporalGuideEstimation = 0
    }
    if ($TelemetrySeconds -ge 0) { $taskModelSettings.NRTelemetrySeconds = $TelemetrySeconds }
    if ($NrPreset -ge 0) { $taskModelSettings.NRPreset = $NrPreset }
    if ($NrPass2Preset -ge 0) { $taskModelSettings.NRPass2Preset = $NrPass2Preset }
    if ($NrPasses -gt 0) { $taskModelSettings.NRPasses = $NrPasses }
    if ($NrHookPoint -ge 0) { $taskModelSettings.NRHookPoint = $NrHookPoint }
    if ($NrPass2Stage -ge 0) { $taskModelSettings.NRPass2Stage = $NrPass2Stage }
    if ($NrPass3Stage -ge 0) { $taskModelSettings.NRPass3Stage = $NrPass3Stage }
    if ($NrPass4Stage -ge 0) { $taskModelSettings.NRPass4Stage = $NrPass4Stage }
    if ($LookReplaySourceResolution) {
        # Keep the title labels visible to the game runner; the original INI is restored afterward.
        foreach ($taskSetting in @{
            UiMonitorVisible=0; NeuralUplift=1; NRFollowInputRes=0; NRResolutionScale=1; NRPass2ResolutionMode=0
            NRLookUpsample=2; NRColorStrength=1; NRPass2Color=1; NRSourceEncoding=0; NRLinearUnitNits=0
            NRFoveatedEnabled=0; NRAdaptiveEnabled=0; NREditReuse=0; NRControlMaskEnabled=0; NRIndependentFG=0
            NREditAccumulationMode=1; NREditAccumulationMs=80; NRPass2LookFollowPass1=1
        }.GetEnumerator()) {
            $taskModelSettings[$taskSetting.Key] = $taskSetting.Value
        }
    }
    if ($NrEditReuse -ge 0) {
        foreach ($taskSetting in (Get-NrEditReuseSettings $NrEditReuse).GetEnumerator()) {
            $taskModelSettings[$taskSetting.Key] = $taskSetting.Value
        }
    }
    if ($ControlMaskCase) {
        foreach ($taskSetting in (Get-ControlMaskSettings $ControlMaskCase $NrHookPoint ([bool]$ControlMaskUseCoreContext)).GetEnumerator()) {
            $taskModelSettings[$taskSetting.Key] = $taskSetting.Value
        }
        if ($ControlMaskAutoMask -ge 0) { $taskModelSettings.NRAutoMask = $ControlMaskAutoMask }
        if ($ControlMaskBlendMode -ge 0) { $taskModelSettings.NRControlMaskBlendMode = $ControlMaskBlendMode }
        if ($taskHasMaskNear) {
            $taskModelSettings.NRControlMaskDepthNear = $ControlMaskDepthNear.ToString('R', [Globalization.CultureInfo]::InvariantCulture)
            $taskModelSettings.NRControlMaskDepthFar = $ControlMaskDepthFar.ToString('R', [Globalization.CultureInfo]::InvariantCulture)
        }
    }
    if ($ControlMaskCase -or $XeFgGpuCapture) {
        $taskModelSettings.NRXeFgGpuCapture = [int][bool]$XeFgGpuCapture
        $taskModelSettings.NRControlMaskGpuCaptureSamples = $ControlMaskGpuSamples
        $taskModelSettings.NRControlMaskGpuCaptureSeconds = $ControlMaskGpuSeconds
        $taskModelSettings.NRControlMaskGpuCaptureWarmupSeconds = $ControlMaskGpuWarmupSeconds
    }
    foreach ($taskEntry in $taskModelSettings.GetEnumerator()) {
        $taskPattern = '(?m)^' + $taskEntry.Key + '=[^\r\n]*'
        $taskLine = $taskEntry.Key + '=' + $taskEntry.Value
        if ($taskSectionText -match $taskPattern) {
            $taskSectionText = [regex]::Replace($taskSectionText, $taskPattern, [Text.RegularExpressions.MatchEvaluator]{ $taskLine })
        } else {
            $taskSectionText = $taskSectionText.TrimEnd() + "`r`n$taskLine`r`n"
        }
    }
    if ($CleanEnvironment) {
        foreach ($taskKey in @('NRDebugXeFgObserve','NRDebugXeFgService','NRDebugCapturePlanes','NRDebugXeFgReadbackGuides','NRGpuTimers','NRCostMeter')) {
            $taskSectionText = [regex]::Replace($taskSectionText, '(?m)^' + $taskKey + '=[^\r\n]*', $taskKey + '=0')
        }
        $taskPresetPath = Join-Path $taskGame 'ReShadePreset.ini'
        $taskPresetText = [IO.File]::ReadAllText($taskPresetPath)
        if ([regex]::Matches($taskPresetText, '(?m)^Techniques=').Count -ne 1) { throw 'Expected one ReShade effects list' }
        $taskPresetText = [regex]::Replace($taskPresetText, '(?m)^Techniques=[^\r\n]*', 'Techniques=')
        [IO.File]::WriteAllText($taskPresetPath, $taskPresetText, [Text.UTF8Encoding]::new($false))
        $taskReceipt.clean_config_hashes = @($taskPresetPath).ForEach({
            [ordered]@{path=$_;sha256=(Get-FileHash -LiteralPath $_).Hash}
        })
        $taskReceipt.retained_overlays = @('NVIDIA game overlay (user requested)', 'OptiScaler FPS overlay (user requested)')
    }
    if ($ModelDiagnosticCapture) {
        # F5 also quicksaves in Witcher 3. This backed-up session uses F10
        # for the existing model diagnostic and enables its optional planes.
        $taskSectionText = Set-ModelDiagnosticSection $taskSectionText
    }
    if ($StartNrDisabled) {
        if ($taskSectionText -notmatch '(?m)^NeuralUplift=') { throw 'NeuralUplift is missing' }
        $taskSectionText = [regex]::Replace($taskSectionText, '(?m)^NeuralUplift=[^\r\n]*', 'NeuralUplift=0')
    }
    if ($GpuTimers) {
        if ($taskSectionText -notmatch '(?m)^NRGpuTimers=') { throw 'NRGpuTimers is missing' }
        $taskSectionText = [regex]::Replace($taskSectionText, '(?m)^NRGpuTimers=[^\r\n]*', 'NRGpuTimers=1')
    }
    $taskConfigText = $taskConfigText.Substring(0,$taskSection.Index) + $taskSectionText + $taskConfigText.Substring($taskSection.Index+$taskSection.Length)
    if ($taskUpdatePreferences) {
        $taskConfigText = Set-FgAcceptanceUpdateSection $taskConfigText $taskUpdatePreferences.requested
        $taskConfigBytes = [Text.Encoding]::UTF8.GetBytes($taskConfigText)
        Set-FgAcceptanceConfigFixture $taskConfig $taskConfigBytes
    } else {
        [IO.File]::WriteAllText($taskConfig, $taskConfigText, [Text.UTF8Encoding]::new($false))
    }
    if ($taskSrSettings) {
        $taskGameConfigText = [IO.File]::ReadAllText($taskGameConfig)
        $taskGameOriginal = $taskOriginal | Where-Object { $_.path -eq $taskGameConfig }
        if ((Get-FileHash -LiteralPath $taskGameConfig).Hash -ne $taskGameOriginal.sha256) {
            throw 'SR game configuration changed after backup'
        }
        [IO.File]::WriteAllText($taskGameConfig, (Set-WitcherGameSettings $taskGameConfigText $taskSrSettings),
            [Text.UTF8Encoding]::new($false))
        $taskReceipt.test_game_config_sha256 = (Get-FileHash -LiteralPath $taskGameConfig).Hash
    } elseif ($SdrGameOutput) {
        $taskGameConfigText = [IO.File]::ReadAllText($taskGameConfig)
        $taskGameConfigText = [regex]::Replace($taskGameConfigText, '(?m)^HdrEnabled=(true|false)(?=\r?$)', 'HdrEnabled=false')
        [IO.File]::WriteAllText($taskGameConfig, $taskGameConfigText, [Text.UTF8Encoding]::new($false))
        $taskReceipt.test_game_config_sha256 = (Get-FileHash -LiteralPath $taskGameConfig).Hash
    }
    if ($null -ne $taskGameFpsLimit) {
        [IO.File]::WriteAllText($taskGameConfig,
            (Set-WitcherFpsLimit ([IO.File]::ReadAllText($taskGameConfig)) $taskGameFpsLimit),
            [Text.UTF8Encoding]::new($false))
        if ([regex]::Matches([IO.File]::ReadAllText($taskGameConfig), "(?m)^LimitFPS=$taskGameFpsLimit\r?$").Count -ne 1) {
            throw 'Requested game FPS limit was not written'
        }
        $taskReceipt.game_fps_limit.configured = $true
        if ($taskSrSettings) { $taskSrSettings.LimitFPS = [string]$taskGameFpsLimit }
        $taskReceipt.test_game_config_sha256 = (Get-FileHash -LiteralPath $taskGameConfig).Hash
    }
    if ($ShowGameHud) {
        $taskGameConfigText = [IO.File]::ReadAllText($taskGameConfig)
        if ($taskHudMatches.Count -eq 1) {
            $taskGameConfigText = [regex]::Replace($taskGameConfigText, '(?m)^HudVisibility=(true|false)(?=\r?$)', 'HudVisibility=true')
        } elseif ($taskGameConfigText -match '(?m)^\[Hud\]\r?$') {
            $taskGameConfigText = [regex]::Replace($taskGameConfigText, '(?m)^\[Hud\]\r?$', "[Hud]`r`nHudVisibility=true")
        } else {
            # The game may omit default-valued HUD settings on save. The
            # temporary section belongs to the same whole-file restore guard.
            $taskGameConfigText = $taskGameConfigText.TrimEnd() + "`r`n[Hud]`r`nHudVisibility=true`r`n"
        }
        [IO.File]::WriteAllText($taskGameConfig, $taskGameConfigText, [Text.UTF8Encoding]::new($false))
        if ($taskSrSettings) { $taskSrSettings.HudVisibility = 'true' }
        $taskReceipt.test_game_config_sha256 = (Get-FileHash -LiteralPath $taskGameConfig).Hash
    }
    $taskReceipt.test_config_sha256 = (Get-FileHash -LiteralPath $taskConfig).Hash
    if ($taskUpdatePreferences -and $taskReceipt.test_config_sha256 -ne
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskConfigBytes))) {
        throw 'Update preferences configuration copy hash mismatch'
    }
    $taskReceipt.installation_verified = $true
    $taskReceipt | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $taskReceiptPath -Encoding utf8
    Write-Output "ACCEPTANCE_RECEIPT=$taskReceiptPath"
    if ($InstallOnly) {
        $taskReceipt.test_exit_code = 0
    } elseif ($taskUpdatePreferences) {
        & $Python @taskFixtureArguments
        $taskReceipt.test_exit_code = $LASTEXITCODE
    } else {
        & (Join-Path $PSScriptRoot 'run-game-test.ps1') -Python $Python -TargetPath $TargetPath -OutputRoot $taskGameRuns -Scenario $Scenario -Save $Save -CaptureHoldSeconds $CaptureHoldSeconds -CaptureScript $CaptureScript -Retries 0 -AddonAbsentControl:$AddonAbsentControl -ManualImeSession:$ManualImeSession -LocalOutputMaintenance
        $taskReceipt.test_exit_code = $LASTEXITCODE
    }
} finally {
    if (-not $taskChanged -and $taskCompanionAttempts.Count) {
        # A later DLL can fail after an earlier one was replaced. Other files are still untouched.
        $taskOriginal = $taskCompanionAttempts
        $taskChanged = $true
    }
    if (-not $InstallOnly) {
        foreach ($taskLog in @('ReShade.log','OptiScaler.log','RenoDX-DLSS5-crash.log')) {
            $taskPath = Join-Path $taskGame $taskLog
            try {
                if (Test-Path -LiteralPath $taskPath -PathType Leaf) { Copy-Item -LiteralPath $taskPath -Destination (Join-Path $taskRun $taskLog) }
            } catch {
                $taskReceipt.log_collection_errors = @($taskReceipt.log_collection_errors | Where-Object { $_ })
                $taskReceipt.log_collection_errors += @{file=$taskLog; error=$_.Exception.Message}
                $taskReceipt.test_exit_code = 1
                Write-Warning ('Could not collect {0}: {1}' -f $taskLog, $_.Exception.Message) -WarningAction Continue
            }
        }
    }
    $taskRunning = @(Get-Process -Name witcher3,CrashReporter -ErrorAction SilentlyContinue)
    if ($taskChanged -and $taskUpdatePreferences -and $taskRunning.Count) {
        $taskReceipt.restore_pending = 'Waiting for game/crash reporter exit with the original ReShade.ini backup locked'
        try {
            $taskReceipt | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $taskReceiptPath -Encoding utf8
        } catch {
            Write-Warning "Could not write pending restore receipt: $($_.Exception.Message)"
        }
        Write-Warning $taskReceipt.restore_pending
        do {
            Start-Sleep -Seconds 2
            $taskRunning = @(Get-Process -Name witcher3,CrashReporter -ErrorAction SilentlyContinue)
        } while ($taskRunning.Count)
        $taskReceipt.Remove('restore_pending')
    }
    if ($taskChanged -and $taskRunning.Count -eq 0) {
        if ($taskUpdatePreferences -and $taskReceipt.installation_verified) {
            try {
                $taskReceipt.update_preferences.test_configuration = Get-FgAcceptanceUpdateEvidence ([IO.File]::ReadAllBytes($taskConfig))
                if ($null -eq $taskReceipt.update_preferences.test_configuration.update_section) {
                    throw 'Expected one saved [RenoDX.DLSS5.Update] section.'
                }
            } catch {
                $taskReceipt.update_preferences.evidence_error = $_.Exception.Message
                $taskReceipt.test_exit_code = 1
            }
        }
        $taskRestoreIssues = @()
        foreach ($taskFile in $taskOriginal) {
            $taskProtectedPlan = @($taskCompanionPlan, $taskSrRuntimePlan, $taskOptiPlan) + $taskIntelPlans |
                Where-Object { $_ -and $_.installed_path -eq $taskFile.path }
            if ($taskProtectedPlan) {
                $taskName = Split-Path -Leaf $taskFile.path
                try {
                    if (-not (Restore-FgAcceptanceProtectedFixture $taskProtectedPlan $taskFile)) {
                        $taskRestoreIssues += "$taskName changed outside the test; preserve its original backup and current file."
                    }
                } catch {
                    $taskRestoreIssues += "Restore of $taskName failed; preserve its original backup: $($_.Exception.Message)"
                }
                continue
            }
            if ($taskSrSettings -and $taskFile.path -eq $taskGameConfig) {
                if ((Get-FileHash -LiteralPath $taskFile.backup).Hash -ne $taskFile.sha256) {
                    throw 'SR game configuration backup mismatch'
                }
                $currentHash = (Get-FileHash -LiteralPath $taskGameConfig).Hash
                if ($currentHash -eq $taskReceipt.test_game_config_sha256) {
                    Copy-Item -LiteralPath $taskFile.backup -Destination $taskGameConfig
                    if ((Get-FileHash -LiteralPath $taskGameConfig).Hash -ne $taskFile.sha256) { throw 'SR game configuration restore hash mismatch' }
                } elseif ($currentHash -ne $taskFile.sha256 -and $taskReceipt.test_game_config_sha256) {
                    $current = [IO.File]::ReadAllText($taskGameConfig)
                    $restore = Restore-WitcherGameSettings ([IO.File]::ReadAllText($taskFile.backup)) $current $taskSrSettings
                    if ((Get-FileHash -LiteralPath $taskGameConfig).Hash -ne $currentHash) {
                        $taskRestoreIssues += 'Game configuration changed during SR restoration; retained untouched.'
                    } else {
                        if ($current -cne $restore.text) {
                            [IO.File]::WriteAllText($taskGameConfig, $restore.text, [Text.UTF8Encoding]::new($false))
                        }
                        if ($restore.conflicts.Count) {
                            $taskRestoreIssues += ('Game configuration changed outside the SR test: ' + ($restore.conflicts -join ', '))
                        }
                    }
                }
                $taskReceipt.sr_test.restored_sha256 = (Get-FileHash -LiteralPath $taskGameConfig).Hash
                $taskReceipt.sr_test.original_bytes_restored = ($taskReceipt.sr_test.restored_sha256 -eq $taskFile.sha256)
                if ($LookReplaySourceResolution) {
                    $taskReceipt.look_replay_game_config_restored_sha256 = $taskReceipt.sr_test.restored_sha256
                    $taskReceipt.look_replay_original_bytes_restored = $taskReceipt.sr_test.original_bytes_restored
                }
                continue
            }
            if ($taskUpdatePreferences -and $taskFile.path -eq $taskConfig) {
                Restore-FgAcceptanceConfigFixture $taskFile
            } else {
                Copy-Item -LiteralPath $taskFile.backup -Destination $taskFile.path
                if ((Get-FileHash -LiteralPath $taskFile.path).Hash -ne $taskFile.sha256) { throw 'Acceptance restoration hash mismatch' }
            }
        }
        foreach ($taskAddon in $taskReceipt.isolated_addons) {
            if (-not $taskAddon.isolated) { continue }
            if (Test-Path -LiteralPath $taskAddon.path) { throw 'Refusing to overwrite add-on created during the test' }
            if ((Get-FileHash -LiteralPath $taskAddon.disabled_path).Hash -ne $taskAddon.sha256) { throw 'Isolated add-on changed; preserve backups' }
            Move-Item -LiteralPath $taskAddon.disabled_path -Destination $taskAddon.path
            if ((Get-FileHash -LiteralPath $taskAddon.path).Hash -ne $taskAddon.sha256) { throw 'Add-on restoration mismatch' }
        }
        $taskReceipt.restored = $taskRestoreIssues.Count -eq 0
        $taskReceipt.test_changes_restored = $taskReceipt.restored
        if ($taskRestoreIssues.Count) {
            $taskReceipt.restore_pending = $taskRestoreIssues -join '; '
            $taskReceipt.test_exit_code = 1
        }
        # The user wants each new project build left installed. Restore all
        # temporary test settings first, then retain only the DLL and its
        # selected Present input policy. External references still restore.
        if ($taskReceipt.installation_verified -and -not $RestoreInstallation -and -not $AddonAbsentControl -and $null -ne $taskManifest.addon_repository) {
            if ((Get-FileHash -LiteralPath $taskCandidate.path).Hash -ne $taskCandidate.sha256) { throw 'Frozen candidate changed before retention' }
            Copy-Item -LiteralPath $taskCandidate.path -Destination $taskDll
            if ((Get-FileHash -LiteralPath $taskDll).Hash -ne $taskCandidate.sha256) { throw 'Retained candidate hash mismatch' }
            $taskRetainedText = [IO.File]::ReadAllText($taskConfig)
            $taskRetainedSections = [regex]::Matches($taskRetainedText, '(?ms)^\[RenoDX\.DLSS5\]\r?\n(?:(?!^\[).)*')
            if ($taskRetainedSections.Count -ne 1) { throw 'Expected one RenoDX section after restoration' }
            $taskRetainedSection = $taskRetainedSections[0]
            $taskRetainedBody = Set-FgPresentSection $taskRetainedSection.Value ([bool]$BlockOptionalHudless)
            $taskRetainedBody = Set-XeFgDetourSetting $taskRetainedBody (-not [bool]$DisableXeFGSdkDetours)
            $taskRetainedText = $taskRetainedText.Substring(0,$taskRetainedSection.Index) + $taskRetainedBody + $taskRetainedText.Substring($taskRetainedSection.Index+$taskRetainedSection.Length)
            [IO.File]::WriteAllText($taskConfig, $taskRetainedText, [Text.UTF8Encoding]::new($false))
            $taskReceipt.retained_files = @($taskDll,$taskConfig).ForEach({[ordered]@{path=$_;sha256=(Get-FileHash -LiteralPath $_).Hash}})
            $taskReceipt.candidate_retained = $true
            $taskReceipt.restored = $false
        }
    } elseif ($taskChanged) {
        $taskReceipt.restore_pending = 'Game/crash reporter remains alive; preserve backup and restore after safe exit'
    }
    if ($ControlMaskGpuSamples -gt 0 -and $taskRunning.Count -eq 0) {
        try {
            $taskReceipt.control_mask_gpu_result = Copy-ControlMaskGpuEvidence $taskGpuDirectory (Join-Path $taskRun 'raw-gpu') $taskGpuBefore $ControlMaskGpuSamples -XeFg:$XeFgGpuCapture
            if (-not $taskReceipt.control_mask_gpu_result.target_reached) { $taskReceipt.test_exit_code = 1 }
        } catch {
            $taskReceipt.control_mask_gpu_result = @{target_reached=$false;error=$_.Exception.Message}
            $taskReceipt.test_exit_code = 1
        }
    }
    $taskReceipt.finished_utc = [DateTimeOffset]::UtcNow.ToString('o')
    $taskReceipt | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $taskReceiptPath -Encoding utf8
    Write-Output "ACCEPTANCE_RECEIPT=$taskReceiptPath"
}
if ($taskReceipt.test_exit_code -eq 0 -and ($taskReceipt.restored -or $taskReceipt.candidate_retained)) { $taskOutcome = 'Passed' }
} finally {
    if ($taskConfigBackupLock) { $taskConfigBackupLock.Dispose() }
    try {
        if (Test-Path -LiteralPath $taskReceiptPath -PathType Leaf) {
            $taskCleanup = Remove-FgAcceptanceBinaryBackups -ReceiptPath $taskReceiptPath -CurrentRun
            Write-Output ("ACCEPTANCE_BACKUP_CLEANUP=" + ($taskCleanup | ConvertTo-Json -Compress))
            if ($taskReceipt.test_changes_restored -and -not $taskReceipt.restore_pending -and
                (Test-Path -LiteralPath $taskGameRuns -PathType Container)) {
                foreach ($taskGameRun in Get-ChildItem -LiteralPath $taskGameRuns -Directory) {
                    if (-not (Test-Path -LiteralPath (Join-Path $taskGameRun.FullName 'artifact-lifecycle.json') -PathType Leaf)) { continue }
                    & $Python -B (Join-Path $PSScriptRoot 'game-test/cleanup_artifacts.py') --root $taskGameRun.FullName --finish-recovered
                    if ($LASTEXITCODE -ne 0) { Write-Warning "Game capture cleanup remains pending: $($taskGameRun.FullName)" }
                }
            }
        }
    } catch {
        Write-Warning "Acceptance backup cleanup stopped: $($_.Exception.Message)"
    }
    Complete-TestOutput -Directory $taskRun -Outcome $taskOutcome
}
if ($taskReceipt.test_exit_code -ne 0) { exit 1 }
