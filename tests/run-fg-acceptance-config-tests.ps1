$ErrorActionPreference = 'Stop'
# Load only pure configuration functions, never the game entry.
$tokens = $null
$parseErrors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile(
    (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1'), [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw $parseErrors[0] }
foreach ($name in @('Set-FgPresentSection','Set-StreamlineFallback','Set-XeFgUiComposition','Set-XeFgExtensionLogging','Get-ControlMaskSettings','Get-NrTestColorSettings','Get-NrEditReuseSettings','Set-WitcherFpsLimit','Get-WitcherSrSettings','Set-WitcherGameSettings','Restore-WitcherGameSettings','Set-ModelDiagnosticSection','Set-OptiFgDisabled','Copy-ControlMaskGpuEvidence')) {
    $definition = $ast.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name}, $true)
    if ($null -eq $definition) { throw "Missing production transform: $name" }
    . ([scriptblock]::Create($definition.Extent.Text))
}
$extensionFixture = "[XeFG]`r`nUnlockMFG=true`r`nExtraPacing=true`r`nDisableLogging=true`r`n"
if ((Set-XeFgExtensionLogging $extensionFixture) -cne $extensionFixture.Replace('DisableLogging=true','DisableLogging=false')) {
    throw 'Extension logging changed unrelated pacing or config bytes'
}
foreach ($invalidExtension in @($extensionFixture.Replace('DisableLogging=true', ''), ($extensionFixture + "DisableLogging=false`r`n"))) {
    $rejected = $false
    try { Set-XeFgExtensionLogging $invalidExtension | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Extension logging accepted a missing or ambiguous setting' }
}
$fpsFixture = "[Rendering]`r`nVSync=false`r`nHdrEnabled=true`r`nDLSSGMode=1`r`n[Engine]`r`nLimitFPS=120`r`n[StartupFlow]`r`nLaunchCounter=8`r`n"
foreach ($fps in 0,30) {
    if ((Set-WitcherFpsLimit $fpsFixture $fps) -cne $fpsFixture.Replace('LimitFPS=120', "LimitFPS=$fps")) {
        throw 'Changing the FPS limit changed unrelated game settings or line endings'
    }
}
foreach ($invalidFps in @($fpsFixture.Replace('LimitFPS=120', ''), ($fpsFixture + "LimitFPS=60`r`n"))) {
    $rejected = $false
    try { Set-WitcherFpsLimit $invalidFps 0 | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'The FPS override accepted a missing or ambiguous limit' }
}
foreach ($invalidSession in @(@(), @('-RestoreInstallation','-InstallOnly'))) {
    $rejection = & pwsh.exe -NoProfile -File (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1') `
        -CandidateManifest 'unused-synthetic-candidate' -GameBinaryDirectory 'unused-synthetic-game' `
        -UncapGameFps @invalidSession 2>&1
    if ($LASTEXITCODE -eq 0 -or ($rejection -join "`n") -notmatch 'UncapGameFps requires a restored test session') {
        throw 'FPS override must reject unprotected sessions before touching installation inputs'
    }
}
$replayGameFixture = "[Viewport]`r`nResolution=`"3840x2160`"`r`nFullScreenMode=1`r`nHdrEnabled=true`r`nEnableDLSSRR=true`r`nDLSSGMode=1`r`nXessFrameGeneration=true`r`nFSRFramegen=1`r`nLimitFPS=120`r`n"
$replayPlan = Get-WitcherSrSettings 'Game' '1920x1080' $true
$replayEdited = Set-WitcherGameSettings $replayGameFixture $replayPlan
if ($replayEdited -notmatch 'Resolution="1920x1080"' -or $replayEdited -notmatch 'FullScreenMode=1' -or
        $replayEdited -notmatch 'HdrEnabled=false' -or $replayEdited -notmatch 'DLSSGMode=0' -or
        $replayEdited -notmatch 'LimitFPS=120') { throw 'Look replay changed the wrong game settings' }
$replayRestored = Restore-WitcherGameSettings $replayGameFixture $replayEdited $replayPlan
if ($replayRestored.conflicts.Count -or $replayRestored.text -cne $replayGameFixture) { throw 'Look replay settings did not roundtrip' }
$replayDrift = Restore-WitcherGameSettings $replayGameFixture ($replayEdited.Replace('LimitFPS=120','LimitFPS=90').Replace('1920x1080','1600x900')) $replayPlan
if ($replayDrift.conflicts -cne 'Resolution' -or $replayDrift.text -cne $replayGameFixture.Replace('LimitFPS=120','LimitFPS=90').Replace('3840x2160','1600x900')) {
    throw 'Look replay recovery overwrote unrelated/current settings'
}
foreach ($badSize in '3840x2160','1920x1200','0x1080') {
    $rejected = $false
    try { Get-WitcherSrSettings 'Game' $badSize $true | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw "Look replay accepted $badSize" }
}
$srFixture = $replayGameFixture + "[PostProcess]`r`nAAMode=1`r`nFSR2Quality=0`r`nXESSQuality=0`r`nDLSSQuality=0`r`n"
$srOnly = $srFixture.Replace('EnableDLSSRR=true','EnableDLSSRR=false').Replace('DLSSGMode=1','DLSSGMode=0').
    Replace('XessFrameGeneration=true','XessFrameGeneration=false').Replace('FSRFramegen=1','FSRFramegen=0')
foreach ($case in @(
    @('Game', $srOnly),
    @('FSR', $srOnly.Replace('AAMode=1','AAMode=5').Replace('FSR2Quality=0','FSR2Quality=2')),
    @('XeSS', $srOnly.Replace('AAMode=1','AAMode=7').Replace('XESSQuality=0','XESSQuality=4')),
    @('DLSS', $srOnly.Replace('AAMode=1','AAMode=6').Replace('DLSSQuality=0','DLSSQuality=1'))
)) {
    $plan = Get-WitcherSrSettings $case[0] '' $false
    $edited = Set-WitcherGameSettings $srFixture $plan
    if ($edited -cne $case[1]) { throw "Wrong SR provider or unrelated configuration change: $($case[0])" }
    $restored = Restore-WitcherGameSettings $srFixture $edited $plan
    if ($restored.conflicts.Count -or $restored.text -cne $srFixture) { throw 'SR settings round-trip failed' }
}
$plan = Get-WitcherSrSettings XeSS '' $false
foreach ($invalid in @($srFixture.Replace('XESSQuality=0',''), ($srFixture + "AAMode=6`r`n"))) {
    $rejected = $false
    try { Set-WitcherGameSettings $invalid $plan | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Ambiguous or missing game SR setting accepted' }
}
$edited = Set-WitcherGameSettings $srFixture $plan
$plan.LimitFPS = '0'
$plan.HudVisibility = 'true'
$drift = $edited.Replace('XESSQuality=4','XESSQuality=2').Replace('LimitFPS=120','LimitFPS=0') + "[Hud]`r`nHudVisibility=true`r`n"
$restored = Restore-WitcherGameSettings $srFixture $drift $plan
if ($restored.conflicts.Count -ne 1 -or $restored.conflicts[0] -cne 'XESSQuality' -or
        $restored.text -cne $srFixture.Replace('XESSQuality=0','XESSQuality=2')) {
    throw 'SR recovery lost a concurrent change or left a temporary game override'
}
# Run parameter binding and only the mapping/guards before any installation code.
$srStatements = $ast.EndBlock.Statements | Where-Object { $_.Extent.Text -match '\$taskSrOverrides' -and
    $_.Extent.StartOffset -lt $ast.Find({param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst]}, $true).Extent.StartOffset }
$srParameters = $ast.ParamBlock.Parameters | Where-Object { $_.Name.VariablePath.UserPath -in
    @('SrProvider','SrOnly','UnifiedSr','SrPreset','SrQuality','SrRatioPercent','SrUnifiedRatio','AddonAbsentControl','StandaloneXeFg3x',
      'RestoreInstallation','InstallOnly','NrHookPoint','NrPasses','NvidiaVfgSdkDirectory','StartNrDisabled') }
$bindSr = [scriptblock]::Create('param(' + ($srParameters.Extent.Text -join ',') + ")`n" +
    ($srStatements.Extent.Text -join "`n") + "`nreturn `$taskSrOverrides")
if ((& $bindSr -SrOnly).Count -ne 0) { throw 'Default SR test changed Nexus settings' }
$overrides = & $bindSr -SrOnly -SrProvider XeSS -UnifiedSr -SrPreset 11 -SrQuality 3
if ($overrides.Count -ne 3 -or $overrides.NRUnifiedDLSSSR -ne 1 -or $overrides.NRDLSSSRPreset -ne 11 -or
        $overrides.NRDLSSSRQuality -ne 3) { throw 'Nexus SR config mapping failed' }
$balanced = & $bindSr -SrOnly -UnifiedSr -SrQuality 2 -SrRatioPercent 66.67
if ($balanced.Count -ne 4 -or $balanced.NRDLSSSRRatioBalanced -ne 6667 -or
        $balanced.NRDLSSSRUnifiedRatio -ne 0) { throw 'Per-mode SR ratio changed unrelated settings' }
$unified = & $bindSr -SrOnly -SrUnifiedRatio -SrRatioPercent 50
if ($unified.Count -ne 2 -or $unified.NRDLSSSRGlobalRatio -ne 5000 -or
        $unified.NRDLSSSRUnifiedRatio -ne 1) { throw 'Global SR ratio requires explicit opt-in' }
if ((& $bindSr -SrOnly -SrQuality 7 -SrRatioPercent 0).NRDLSSSRRatioUltraQualityPlus -ne 0) {
    throw 'XeSS Ultra Quality+ must be reset independently'
}
foreach ($invalidRatio in @(@{SrRatioPercent=55},@{SrRatioPercent=33.32;SrQuality=2},
        @{SrRatioPercent=58.001;SrQuality=2},@{SrRatioPercent=60;SrQuality=2;SrUnifiedRatio=$true})) {
    $rejected = $false
    try { & $bindSr -SrOnly @invalidRatio | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Ambiguous or invalid render ratio accepted' }
}
$xeFgSession = @{SrOnly=$true; StandaloneXeFg3x=$true; RestoreInstallation=$true; NrHookPoint=2; NrPasses=1}
$native = & $bindSr @xeFgSession -SrProvider FSR -UnifiedSr
if ($native.NRUnifiedDLSSSR -ne 1 -or $native.NeuralUplift -ne 1 -or $native.NRPresentGuides -ne 0 -or
        $native.NRIndependentFG -ne 2 -or $native.NRIndependentFGBackend -ne 1 -or $native.NRIndependentXeFGFrames -ne 2 -or
        $native.NRIndependentXeFGDynamic -ne 0 -or $native.NRTemporalGuideEstimation -ne 0) {
    throw 'Native-only XeFG must use the fixed 3x backend with Present guides and no estimators'
}
foreach ($override in @(@{NrHookPoint=0},@{NrPasses=2},@{InstallOnly=$true},@{RestoreInstallation=$false},
        @{StartNrDisabled=$true},@{NvidiaVfgSdkDirectory='synthetic'},@{SrOnly=$false})) {
    $invalid = $xeFgSession.Clone()
    foreach ($entry in $override.GetEnumerator()) { $invalid[$entry.Key] = $entry.Value }
    $rejected = $false
    try { & $bindSr @invalid | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Incompatible native XeFG session accepted' }
}
foreach ($invalid in @(@{SrProvider='FSR'}, @{UnifiedSr=$true}, @{SrOnly=$true; SrPreset=9},
        @{SrOnly=$true; SrQuality=8}, @{SrOnly=$true; UnifiedSr=$true; AddonAbsentControl=$true})) {
    $rejected = $false
    try { & $bindSr @invalid | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Invalid SR option combination accepted' }
}
$defaultColor = Get-NrTestColorSettings -1 -1
$displayV1 = Get-NrTestColorSettings 3 1
$legacy = Get-NrTestColorSettings 0 -1
$feedOnly = Get-NrTestColorSettings -1 2
if ($defaultColor.Count -ne 0 -or $displayV1.Count -ne 2 -or $displayV1.NRCodecMode -ne 3 -or $displayV1.NRFeedMode -ne 1 -or
        $legacy.Count -ne 1 -or $legacy.NRCodecMode -ne 0 -or $feedOnly.Count -ne 1 -or $feedOnly.NRFeedMode -ne 2) {
    throw 'Protected HDR defaults or explicit startup color overrides changed'
}
foreach ($optionalColor in @(@('-NrCodecMode','3'), @('-NrFeedMode','1'))) {
    foreach ($invalidSession in @(@(), @('-RestoreInstallation','-InstallOnly'))) {
        $rejection = & pwsh.exe -NoProfile -File (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1') `
            -CandidateManifest 'unused-synthetic-candidate' -GameBinaryDirectory 'unused-synthetic-game' @optionalColor @invalidSession 2>&1
        if ($LASTEXITCODE -eq 0 -or ($rejection -join "`n") -notmatch 'Model tests require a protected session') {
            throw 'Color override must reject permanent installation before accessing inputs'
        }
    }
}
$cacheBaseline = Get-NrEditReuseSettings 0
$cacheCandidate = Get-NrEditReuseSettings 1
if ($cacheBaseline.NREditReuse -ne 0 -or $cacheCandidate.NREditReuse -ne 1) { throw 'Cache A/B selection lost' }
$cacheBaseline.Remove('NREditReuse')
$cacheCandidate.Remove('NREditReuse')
if (($cacheBaseline | ConvertTo-Json -Compress) -cne ($cacheCandidate | ConvertTo-Json -Compress)) {
    throw 'Cache baseline and candidate must use identical remaining settings'
}
foreach ($invalidSession in @(@(), @('-RestoreInstallation','-InstallOnly'))) {
    $rejection = & pwsh.exe -NoProfile -File (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1') `
        -CandidateManifest 'unused-synthetic-candidate' -GameBinaryDirectory 'unused-synthetic-game' `
        -NrEditReuse 1 @invalidSession 2>&1
    if ($LASTEXITCODE -eq 0 -or ($rejection -join "`n") -notmatch 'NrEditReuse requires a restored HDR XeFG') {
        throw 'Cache test must reject unsupported sessions before touching installation inputs'
    }
}
$global:LASTEXITCODE = 0
$acceptanceEntry = Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1'
$scriptedXeFg = @{
    CandidateManifest='unused-synthetic-candidate'; GameBinaryDirectory='unused-synthetic-game'; Save='synthetic.sav'
    Python=(Join-Path $PSScriptRoot ('missing-' + [guid]::NewGuid().ToString('N') + '.exe'))
    XeFgGpuCapture=$true; RestoreInstallation=$true; StartNrDisabled=$true; GpuTimers=$true
    BlockOptionalHudless=$true; XeFGUiComposition=0; NrPreset=1; NrPasses=1; NrHookPoint=0
    CaptureScript=(Join-Path $PSScriptRoot '../tools/game-test/static_capture.py')
    ControlMaskGpuSamples=1024; ControlMaskGpuSeconds=90; ControlMaskGpuWarmupSeconds=1
}
# A missing explicit interpreter stops accepted fixtures before deployment.
foreach ($probe in @(
    @{Overrides=@{}; Expected='Python interpreter is missing'},
    @{Overrides=@{NrHookPoint=2}; Expected='Python interpreter is missing'},
    @{Overrides=@{NrHookPoint=2; NrPreset=2; NrEditReuse=0; CaptureScript=''}; Expected='Python interpreter is missing'},
    @{Overrides=@{NrHookPoint=2; NrPreset=2; NrEditReuse=1; CaptureScript=''}; Expected='Python interpreter is missing'},
    @{Overrides=@{RestoreInstallation=$false}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{InstallOnly=$true}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{CaptureScript=''}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{CaptureHoldSeconds=0}; Expected='CaptureScript requires an automatic capture hold'},
    @{Overrides=@{NrPreset=2}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{NrPasses=2}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{NrHookPoint=1}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{XeFGUiComposition=1}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{BlockOptionalHudless=$false}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{SrOnly=$true}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{SdrGameOutput=$true}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{ControlMaskCase='DepthFar'}; Expected='Scripted XeFgGpuCapture requires'},
    @{Overrides=@{StartNrDisabled=$false}; Expected='XeFgGpuCapture requires StartNrDisabled'},
    @{Overrides=@{GpuTimers=$false}; Expected='XeFgGpuCapture requires StartNrDisabled'},
    @{Overrides=@{ControlMaskGpuSamples=0}; Expected='XeFgGpuCapture requires StartNrDisabled'},
    @{Overrides=@{ControlMaskGpuSeconds=1}; Expected='warmup must be shorter'})) {
    $session = $scriptedXeFg.Clone()
    foreach ($key in $probe.Overrides.Keys) { $session[$key] = $probe.Overrides[$key] }
    $message = ''
    try { & $acceptanceEntry @session | Out-Null } catch { $message = $_.Exception.Message }
    if (-not $message.Contains($probe.Expected)) {
        throw "Unexpected XeFG capture preflight for $($probe.Overrides | ConvertTo-Json -Compress): $message"
    }
}
$gpuSettings = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
    $node.Extent.Text.StartsWith('if ($ControlMaskCase -or $XeFgGpuCapture)')
}, $true)
if ($null -eq $gpuSettings) { throw 'Missing production GPU capture settings' }
$captureKeys = [scriptblock]::Create(@'
$XeFgGpuCapture = $true
$ControlMaskCase = ''
$ControlMaskGpuSamples = 1024
$ControlMaskGpuSeconds = 90
$ControlMaskGpuWarmupSeconds = 1
$taskModelSettings = @{}
'@ + "`n" + $gpuSettings.Extent.Text + "`n" + '$taskModelSettings')
$settings = & $captureKeys
if ($settings.Count -ne 4 -or $settings.NRXeFgGpuCapture -ne 1 -or
    $settings.NRControlMaskGpuCaptureSamples -ne 1024 -or $settings.NRControlMaskGpuCaptureSeconds -ne 90 -or
    $settings.NRControlMaskGpuCaptureWarmupSeconds -ne 1) { throw 'Scripted XeFG capture must write exactly the four diagnostic keys' }
$diagnosticFixture = "[RenoDX.DLSS5]`nNRToggleKey=117`nNRScreenshotKey=116`nNRScreenshotSource=0`nNRDebugCapturePlanes=0`nNRIntensity=0.75`n"
$diagnosticExpected = $diagnosticFixture.Replace('NRScreenshotKey=116','NRScreenshotKey=121').Replace('NRScreenshotSource=0','NRScreenshotSource=2').Replace('NRDebugCapturePlanes=0','NRDebugCapturePlanes=1')
if ((Set-ModelDiagnosticSection $diagnosticFixture) -cne $diagnosticExpected) {
    throw 'Model diagnostic override changed an unrelated setting or left its capture configuration incomplete'
}
if ((Set-ModelDiagnosticSection $diagnosticExpected) -cne $diagnosticExpected) {
    throw 'Model diagnostic override does not preserve an already configured session'
}
$diagnosticConflictRejected = $false
try { Set-ModelDiagnosticSection ($diagnosticFixture.Replace('NRToggleKey=117','NRToggleKey=121')) | Out-Null }
catch { $diagnosticConflictRejected = $true }
if (-not $diagnosticConflictRejected) { throw 'Model diagnostic hotkey conflicts with the NR toggle' }
foreach ($invalidSession in @(@(), @('-RestoreInstallation','-InstallOnly'))) {
    $rejection = & pwsh.exe -NoProfile -File (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1') `
        -CandidateManifest 'unused-synthetic-candidate' -GameBinaryDirectory 'unused-synthetic-game' -Python 'unused-synthetic-python' `
        -ModelDiagnosticCapture @invalidSession 2>&1
    if ($LASTEXITCODE -eq 0 -or ($rejection -join "`n") -notmatch 'ModelDiagnosticCapture requires a restored test session') {
        throw 'Model diagnostic session did not reject before inspecting or changing installation inputs'
    }
}
$global:LASTEXITCODE = 0
$fixture = "[Other]`nUIComposition = true`n[XeFG]`nUIComposition = true`nInterpolationCount = 3`n[After]`nUIComposition = true`n"
$fgFixture = "[Other]`nEnabled = true`n[FrameGen]`nEnabled = true`nFGOutput = XeFG`n[After]`nEnabled = true`n"
if ((Set-OptiFgDisabled $fgFixture) -cne $fgFixture.Replace("[FrameGen]`nEnabled = true", "[FrameGen]`nEnabled = false")) {
    throw 'P0 FG disable changed unrelated settings'
}
foreach ($invalid in @('[Other]', "[FrameGen]`n", "[FrameGen]`nEnabled=true`nEnabled=false", "[FrameGen]`nEnabled=true`n[FrameGen]`nEnabled=true")) {
    $rejected = $false
    try { Set-OptiFgDisabled $invalid | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Ambiguous OptiScaler FrameGen configuration accepted' }
}
$native = "[FrameGen]`r`nEnabled=true`r`nFGInput=dlssg`r`nFGOutput=xefg`r`n[Other]`r`nFGOutput=other`r`n"
$nativeExpected = $native.Replace('Enabled=true','Enabled = false').Replace('FGInput=dlssg','FGInput = NoFG').Replace('FGOutput=xefg','FGOutput = NoFG')
if ((Set-OptiFgDisabled $native -PassThrough) -cne $nativeExpected) {
    throw 'OptiScaler FG pass-through changed unrelated settings or left an interception route selected'
}
foreach ($invalidNative in @($native.Replace('FGInput=dlssg',''), $native.Replace('FGOutput=xefg',"FGOutput=xefg`r`nfgoutput=nofg"))) {
    $rejected = $false
    try { Set-OptiFgDisabled $invalidNative -PassThrough | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Missing or ambiguous OptiScaler native FG route accepted' }
}
foreach ($invalidNativeSession in @(@(), @('-RestoreInstallation','-InstallOnly'), @('-RestoreInstallation','-DisableOptiScalerFg'), @('-RestoreInstallation','-SrOnly'))) {
    $rejection = & pwsh.exe -NoProfile -File (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1') `
        -CandidateManifest 'unused-synthetic-candidate' -GameBinaryDirectory 'unused-synthetic-game' -Python 'unused-synthetic-python' `
        -PassThroughOptiScalerFg @invalidNativeSession 2>&1
    if ($LASTEXITCODE -eq 0 -or ($rejection -join "`n") -notmatch 'PassThroughOptiScalerFg requires a restored game run') {
        throw 'Native FG pass-through did not reject before changing installation inputs'
    }
}
$global:LASTEXITCODE = 0
$disabled = Set-XeFgUiComposition $fixture $false
if ($disabled -cne $fixture.Replace("[XeFG]`nUIComposition = true", "[XeFG]`nUIComposition = false")) {
    throw 'XeFG override changed unrelated sections or settings'
}
if ((Set-XeFgUiComposition $disabled $true) -cne $fixture) { throw 'XeFG override cannot round-trip' }
if ((Set-StreamlineFallback "[RenoDX.DLSS5]`nEnableHooks=2`nNRHookPoint=2`n") -cne "[RenoDX.DLSS5]`nEnableHooks=1`nNRHookPoint=2`n") {
    throw 'Streamline fallback changed unrelated test settings'
}
if ((Set-StreamlineFallback "[RenoDX.DLSS5]`nNRHookPoint=2`n") -cne "[RenoDX.DLSS5]`nNRHookPoint=2`nEnableHooks=1`n") {
    throw 'Streamline fallback was not added when absent'
}
foreach ($invalid in @("[RenoDX.DLSS5]`nEnableHooks=1`nEnableHooks=2`n")) {
    $rejected = $false
    try { Set-StreamlineFallback $invalid | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Ambiguous EnableHooks configuration accepted' }
}
foreach ($invalid in @('[Other]', "[XeFG]`n", "[XeFG]`nUIComposition=true`n[XeFG]`nUIComposition=false", "[XeFG]`nUIComposition=true`nUIComposition=false")) {
    $rejected = $false
    try { Set-XeFgUiComposition $invalid $false | Out-Null } catch { $rejected = $true }
    if (-not $rejected) { throw 'Ambiguous configuration accepted' }
}
foreach ($initialMarker in @('', "NRPresentBlockHudlessConfigVersion=0`n")) {
    foreach ($single in @($true,$false)) {
        $section = Set-FgPresentSection ("[RenoDX.DLSS5]`nNRHookPoint=0`nNRPresentBlockHudless=1`n" + $initialMarker) $single
        if ($section -notmatch '(?m)^NRPresentBlockHudlessConfigVersion=1\r?$' -or
            $section -notmatch ('(?m)^NRPresentBlockHudless=' + [int]$single + '\r?$') -or
            $section -notmatch '(?m)^NRHookPoint=2\r?$') { throw 'Explicit test policy lost to migration' }
    }
}
foreach ($case in @('T0','T1','T2','T3','T4','T5','T6','GRect','BRect','DepthFar','DepthFarOff')) {
    $settings = Get-ControlMaskSettings $case
    if ($case -in @('DepthFar','DepthFarOff')) {
        if ($settings.NRControlMaskUseCoreContext -ne 0) { throw "Present case retained Upscaled Core Context: $case" }
    } elseif ($settings.ContainsKey('NRControlMaskUseCoreContext')) {
        throw "Non-depth-far case changed the Core Context preference: $case"
    }
    $expectedHook = if ($case -in @('DepthFar','DepthFarOff')) { 2 } else { 0 }
    $expectedEnabled = if ($case -eq 'T0' -or $case -eq 'DepthFarOff') { 0 } else { 1 }
    if ($settings.NRHookPoint -ne $expectedHook -or $settings.NRPasses -ne 1 -or
        $settings.NRFollowInputRes -ne 0 -or $settings.NRResolutionScale -ne 1 -or
        $settings.NRAutoMask -ne 0 -or $settings.NRControlMaskBlendMode -ne 0 -or $settings.NRScreenshotSource -ne 2 -or
        $settings.NRControlMaskEnabled -ne $expectedEnabled -or
        $settings.NRLocalTone -ne 1 -or $settings.NRLocalStructure -ne 1 -or
        $settings.NRStyle -ne 2 -or $settings.NRIntensity -ne 1 -or
        [double]$settings.NRSkinStructure -ne 0.8 -or $settings.NRSkinIndependent -ne 1 -or
        $settings.NRUICorrection -ne 0) { throw "Unsafe P0 baseline: $case" }
    $expected = switch ($case) {
        T0 { @(0,1,1,1) }; T1 { @(1,1,1,1) }; T2 { @(0,0,1,1) }; T3 { @(0,0.5,1,1) }
        T4 { @(0,1,0,1) }; T5 { @(0,1,1,0) }; T6 { @(2,1,1,1) }
        GRect { @(3,1,1,1) }; BRect { @(4,1,1,1) }
        DepthFar { @(5,1,1,1) }; DepthFarOff { @(5,1,1,1) }
    }
    $actual = @($settings.NRControlMaskMode, $settings.NRControlMaskRed,
                $settings.NRControlMaskGreen, $settings.NRControlMaskBlue)
    for ($i = 0; $i -lt 4; ++$i) {
        if ([double]$actual[$i] -ne $expected[$i]) { throw "Incorrect P0 probe: $case" }
    }
    if ($case -in @('DepthFar','DepthFarOff') -and
        ([double]$settings.NRControlMaskDepthNear -ne 0.7 -or [double]$settings.NRControlMaskDepthFar -ne 0.9)) {
        throw "Incorrect depth-far thresholds: $case"
    }
}
$captureGuard = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
    $node.Extent.Text.StartsWith('if ($ControlMaskGpuSamples -gt')
}, $true)
if ($null -eq $captureGuard) { throw 'Missing raw capture guard' }
$validateCapture = [scriptblock]::Create("param(`$ControlMaskGpuSamples,`$ControlMaskCase,`$GpuTimers)`n" + $captureGuard.Extent.Text)
& $validateCapture 1000 'T0' $true
& $validateCapture 0 '' $false
foreach ($probe in @(@(1000,'',$true), @(1000,'GRect',$false))) {
    $rejected = $false
    try { & $validateCapture @probe } catch { $rejected = $true }
    if (-not $rejected) { throw 'Raw capture accepted without the protected case or existing timers' }
}
$controlMaskGuard = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
    $node.Extent.Text.StartsWith('if ($ControlMaskCase -and') -and
    $node.Extent.Text.Contains("-notin @('DepthFar','DepthFarOff')")
}, $true)
if ($null -eq $controlMaskGuard) { throw 'Missing protected ControlMask entry guard' }
$validateControlMask = [scriptblock]::Create(@'
param($RestoreInstallation, $InstallOnly, $SrOnly, $NrRuntimePath, $NrPreset, $NrPasses, $NrHookPoint)
$ControlMaskCase = 'T0'
$Save = 'ManualSave_outdoor.sav'
'@ + "`n" + $controlMaskGuard.Extent.Text)
& $validateControlMask $true $false $true 'synthetic-runtime.dll' 2 1 0
foreach ($invalid in @(
    @($false,$false,$true,'synthetic-runtime.dll',2,1,0),
    @($true,$true,$true,'synthetic-runtime.dll',2,1,0),
    @($true,$false,$false,'synthetic-runtime.dll',2,1,0),
    @($true,$false,$true,'',2,1,0),
    @($true,$false,$true,'synthetic-runtime.dll',0,1,0),
    @($true,$false,$true,'synthetic-runtime.dll',2,2,0),
    @($true,$false,$true,'synthetic-runtime.dll',2,1,2))) {
    $rejected = $false
    try { & $validateControlMask @invalid } catch { $rejected = $true }
    if (-not $rejected) { throw 'Unprotected ControlMask entry accepted' }
}
$upscaledDepthFar = Get-ControlMaskSettings 'DepthFar' 0 $true
$upscaledDepthFarOff = Get-ControlMaskSettings 'DepthFarOff' 0 $true
if ($upscaledDepthFar.NRHookPoint -ne 0 -or $upscaledDepthFar.NRControlMaskUseCoreContext -ne 1 -or
    $upscaledDepthFarOff.NRHookPoint -ne 0 -or $upscaledDepthFarOff.NRControlMaskUseCoreContext -ne 1) {
    throw 'Legacy settings helper did not preserve the historical Core Context value'
}
$coreGuard = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
    $node.Extent.Text.StartsWith('if ($ControlMaskUseCoreContext)')
}, $true)
if ($null -eq $coreGuard) { throw 'Missing retired Core Context entry guard' }
$validateCore = [scriptblock]::Create('param($ControlMaskUseCoreContext)' + [Environment]::NewLine + $coreGuard.Extent.Text)
& $validateCore $false
$rejected = $false
try { & $validateCore $true } catch {
    $rejected = $_.Exception.Message -like '*is retired*owned backend*offline*fg-native*'
}
if (-not $rejected) { throw 'Retired Core Context request was not explicitly rejected' }
$depthFarGuard = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
    $node.Extent.Text.StartsWith('if ($ControlMaskCase -in @(''DepthFar''')
}, $true)
if ($null -eq $depthFarGuard) { throw 'Missing protected depth-far entry guard' }
$validateDepthFar = [scriptblock]::Create(@'
param($RestoreInstallation, $InstallOnly, $SrOnly, $NrRuntimePath, $NrPreset, $NrPasses, $NrHookPoint, $ControlMaskUseCoreContext)
$ControlMaskCase = 'DepthFar'
$Save = 'ManualSave_outdoor.sav'
'@ + [Environment]::NewLine + $depthFarGuard.Extent.Text)
& $validateDepthFar $true $false $false 'runtime.dll' 2 1 2 $false
foreach ($invalid in @(
    @($false,$false,$false,'runtime.dll',2,1,2,$false),
    @($true,$true,$false,'runtime.dll',2,1,2,$false),
    @($true,$false,$true,'runtime.dll',2,1,2,$false),
    @($true,$false,$false,'',2,1,2,$false),
    @($true,$false,$false,'runtime.dll',0,1,2,$false),
    @($true,$false,$false,'runtime.dll',2,2,2,$false),
    @($true,$false,$false,'runtime.dll',2,1,0,$false),
    @($true,$false,$false,'runtime.dll',2,1,2,$true),
    @($true,$false,$true,'runtime.dll',2,1,0,$false),
    @($true,$false,$true,'runtime.dll',2,1,0,$true),
    @($true,$false,$false,'runtime.dll',2,1,0,$true))) {
    $rejected = $false
    try { & $validateDepthFar @invalid } catch { $rejected = $true }
    if (-not $rejected) { throw 'Unsupported or unprotected depth-far route accepted' }
}
$captureFixture = Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/controlmask-capture-config-' + [guid]::NewGuid().ToString('N'))
$captureSource = Join-Path $captureFixture 'source'
[void][IO.Directory]::CreateDirectory($captureSource)
'old evidence' | Set-Content -LiteralPath (Join-Path $captureSource 'control-mask-old.json') -Encoding utf8
'{"schema":"control_mask_capture_v1","status":"incomplete"}' | Set-Content -LiteralPath (Join-Path $captureSource 'control-mask-new.incomplete.json') -Encoding utf8
$terminal = @{schema='control_mask_capture_v1';status='terminal';summary=@{
    reason='target_reached';actual_valid=3;dropped=0;overflow=0;pending_stop=0};events=@(1..3 | ForEach-Object {
        @{status='valid';samples=1;context=@{ngx_accepted=$true};timing_us=@{eval=4000}}
    })}
$terminal | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $captureSource 'control-mask-new.json') -Encoding utf8
$copied = Copy-ControlMaskGpuEvidence $captureSource (Join-Path $captureFixture 'complete') @('control-mask-old.json') 3
if (-not $copied.target_reached -or $copied.files.Count -ne 2 -or (Test-Path (Join-Path $captureFixture 'complete/control-mask-old.json'))) {
    throw 'Raw capture did not preserve the new-only evidence boundary'
}
$terminal.events = @($terminal.events[0])
$terminal | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $captureSource 'control-mask-new.json') -Encoding utf8
$inconsistent = Copy-ControlMaskGpuEvidence $captureSource (Join-Path $captureFixture 'inconsistent') @('control-mask-old.json') 3
if ($inconsistent.target_reached) { throw 'A summary with missing raw samples was accepted' }
$terminal.scope = 'xefg_single_backbuffer_service'
$terminal.events = @(
    @{status='valid';samples=1;context=@{ngx_accepted=$true};xefg=@{output_ready=$true;model_evaluates=1;refresh=$true;reuse=$false};timing_us=@{eval=4000;service_total=4600;staging=100;writeback=100}},
    @{status='valid';samples=1;context=@{ngx_accepted=$false};xefg=@{output_ready=$true;model_evaluates=0;refresh=$false;reuse=$true};timing_us=@{eval=200;service_total=800;staging=100;writeback=100}},
    @{status='valid';samples=1;context=@{ngx_accepted=$true};xefg=@{output_ready=$true;model_evaluates=1;refresh=$true;reuse=$false};timing_us=@{eval=4000;service_total=4600;staging=100;writeback=100}}
)
$terminal | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $captureSource 'control-mask-new.json') -Encoding utf8
$xefg = Copy-ControlMaskGpuEvidence $captureSource (Join-Path $captureFixture 'xefg') @('control-mask-old.json') 3 -XeFg
if (-not $xefg.target_reached) { throw 'A completed XeFG reuse sample incorrectly required NR Evaluate' }
$terminal.events[1].timing_us.Remove('service_total')
$terminal | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $captureSource 'control-mask-new.json') -Encoding utf8
$xefgMissing = Copy-ControlMaskGpuEvidence $captureSource (Join-Path $captureFixture 'xefg-missing') @('control-mask-old.json') 3 -XeFg
if ($xefgMissing.target_reached) { throw 'A missing whole-service GPU timing was accepted' }
$rejected = $false
try { Copy-ControlMaskGpuEvidence $captureSource (Join-Path $captureFixture 'complete') @('control-mask-old.json') 3 | Out-Null } catch { $rejected = $true }
if (-not $rejected) { throw 'Existing evidence was overwritten' }
Write-Host "FG acceptance config, T0-T6/GRect/BRect and raw-capture guards/export passed; synthetic evidence: $captureFixture"
