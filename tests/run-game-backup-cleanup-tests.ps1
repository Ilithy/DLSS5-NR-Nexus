$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'test-support.ps1')
$tokens = $null
$parseErrors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile(
    (Join-Path $PSScriptRoot '../tools/run-fg-acceptance.ps1'), [ref]$tokens, [ref]$parseErrors)
if ($parseErrors.Count) { throw $parseErrors[0] }
foreach ($name in @('Remove-FgAcceptanceBinaryBackups','Get-FgAcceptanceRuntimePlan',
                    'Get-FgAcceptanceCompanionPlan','Get-FgAcceptanceOpenFileHash','Write-FgAcceptanceProtectedFile',
                    'Set-FgAcceptanceProtectedFixture','Set-FgAcceptanceCompanionFixture','Restore-FgAcceptanceProtectedFixture','Set-OptiFgDisabled')) {
    $definition = $ast.Find({param($node)
        $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name
    }, $true)
    if (-not $definition) { throw "Missing acceptance helper: $name" }
    . ([scriptblock]::Create($definition.Extent.Text))
}
$backupDecision = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
        $node.Extent.Text.StartsWith('if (-not $taskRuntimePlan.reused)')
}, $true)
$runtimeInstall = $ast.Find({param($node)
    $node -is [Management.Automation.Language.IfStatementAst] -and
        $node.Extent.Text.StartsWith('if ($NrRuntimePath -and -not $taskRuntimePlan.reused)')
}, $true)
if (-not $backupDecision -or -not $runtimeInstall) { throw 'Missing runtime reuse wiring' }
$selectRuntimeBackup = [scriptblock]::Create($backupDecision.Extent.Text)
$installRuntime = [scriptblock]::Create($runtimeInstall.Extent.Text)
$outer = $ast.Find({param($node)
    $node -is [Management.Automation.Language.TryStatementAst] -and
        $node.Finally -and $node.Finally.Extent.Text -match 'ACCEPTANCE_BACKUP_CLEANUP='
}, $true)
if (-not $outer) { throw 'Missing unconditional wrapper finalizer' }
$finalize = [scriptblock]::Create(($outer.Finally.Statements.Extent.Text -join "`n"))
$root = Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/tests/game-backup-' + [guid]::NewGuid().ToString('N'))
$savedRaw = $env:NR_NEXUS_TEST_KEEP_RAW
$savedBudget = $env:NR_NEXUS_TEST_BUDGET_BYTES
$checks = 0
$script:gameActive = $false
# Workspace sweeping has its own lifecycle tests; isolate wrapper fixtures.
function Invoke-TestWorkspaceMaintenance {}
# Synthetic observations only; no game or desktop operations.
function Get-Process {
    param([string[]]$Name, $ErrorAction)
    if ($script:gameActive) { [pscustomobject]@{Name='CrashReporter';Id=12345} }
}
function Assert-BackupTest([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw $Message }
    $script:checks++
}
function New-BackupFixture([string]$Name, [switch]$Legacy) {
    $directory = Join-Path $root ('acceptance-' + $Name)
    if ($Legacy) { [void][IO.Directory]::CreateDirectory($directory) }
    else {
        $directory = Initialize-TestOutput $directory
        $state = $global:NexusTestOutputs[$directory]
        $state.retainedPaths = @('backup')
        $state | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $directory 'artifact-lifecycle.json')
    }
    [void][IO.Directory]::CreateDirectory((Join-Path $directory 'backup'))
    foreach ($name in @('nvngx_dlssnr.dll','original.addon','original.addon64','helper.exe','ReShade.ini','hash.sha256')) {
        [IO.File]::WriteAllText((Join-Path $directory "backup/$name"), 'synthetic ' + $name)
    }
    $receipt = @{restored=$true;candidate_retained=$false;test_exit_code=1;original_files=@(@{sha256='evidence'})}
    $receipt | ConvertTo-Json -Depth 6 | Set-Content (Join-Path $directory 'receipt.json')
    return $directory
}
function Save-FixtureReceipt([string]$Directory, [hashtable]$Overrides) {
    $receipt = Get-Content (Join-Path $Directory 'receipt.json') -Raw | ConvertFrom-Json -AsHashtable
    foreach ($key in $Overrides.Keys) { $receipt[$key] = $Overrides[$key] }
    $receipt | ConvertTo-Json -Depth 6 | Set-Content (Join-Path $Directory 'receipt.json')
}
try {
    $env:NR_NEXUS_TEST_KEEP_RAW = '0'
    $env:NR_NEXUS_TEST_BUDGET_BYTES = '0'
    $taskGame = Join-Path $root 'runtime-fixture'
    [void][IO.Directory]::CreateDirectory($taskGame)
    $installedRuntime = Join-Path $taskGame 'nvngx_dlssnr.dll'
    $requestedRuntime = Join-Path $taskGame 'requested.dll'
    [IO.File]::WriteAllText($installedRuntime, 'synthetic runtime')
    [IO.File]::WriteAllText($requestedRuntime, 'synthetic runtime')
    foreach ($NrRuntimePath in @($installedRuntime,$requestedRuntime)) {
        $taskRuntimePlan = Get-FgAcceptanceRuntimePlan $NrRuntimePath $installedRuntime
        Assert-BackupTest $taskRuntimePlan.reused 'Identical runtime bytes were not reused'
        $taskBackupFiles = @('other-input.ini')
        . $selectRuntimeBackup
        Assert-BackupTest ($installedRuntime -notin $taskBackupFiles) 'Reused runtime was selected for backup'
        $timestamp = [DateTime]::UtcNow.AddDays(-2)
        [IO.File]::SetLastWriteTimeUtc($installedRuntime, $timestamp)
        . $installRuntime
        Assert-BackupTest ([IO.File]::GetLastWriteTimeUtc($installedRuntime) -eq $timestamp) 'Reused runtime was overwritten'
        $identity = $taskRuntimePlan | ConvertTo-Json | ConvertFrom-Json
        Assert-BackupTest ($identity.sha256 -eq (Get-FileHash $NrRuntimePath).Hash -and
            $identity.original_sha256 -eq $identity.sha256 -and
            $identity.requested_path -eq $NrRuntimePath -and $identity.installed_path -eq $installedRuntime -and
            $identity.version -ceq [string](Get-Item $NrRuntimePath).VersionInfo.FileVersion -and
            $identity.original_version -ceq [string](Get-Item $installedRuntime).VersionInfo.FileVersion) 'Runtime receipt identity lost hash/path/version'
    }
    $NrRuntimePath = $requestedRuntime
    [IO.File]::WriteAllText($requestedRuntime, 'different synthetic runtime')
    $taskRuntimePlan = Get-FgAcceptanceRuntimePlan $NrRuntimePath $installedRuntime
    Assert-BackupTest (-not $taskRuntimePlan.reused -and $taskRuntimePlan.sha256 -ne $taskRuntimePlan.original_sha256) 'Different runtime bytes were reused'
    $taskBackupFiles = @('other-input.ini')
    . $selectRuntimeBackup
    Assert-BackupTest ($installedRuntime -in $taskBackupFiles) 'Changed runtime was not selected for restoration backup'
    . $installRuntime
    Assert-BackupTest ((Get-FileHash $installedRuntime).Hash -eq $taskRuntimePlan.sha256) 'Changed runtime was not installed'

    $bundle = Join-Path $root 'companion-fixture/bundle'
    $oldGame = Join-Path $root 'companion-fixture/installed'
    foreach ($dir in @($bundle, $oldGame)) {
        [void][IO.Directory]::CreateDirectory((Join-Path $dir 'NR-Nexus'))
    }
    $entry = Join-Path $bundle 'renodx-dlss5.addon64'
    $candidate = Join-Path $bundle 'NR-Nexus/nexus-temporal.dll'
    $original = Join-Path $oldGame 'NR-Nexus/nexus-temporal.dll'
    [IO.File]::WriteAllText($candidate, 'synthetic fixture candidate')
    [IO.File]::WriteAllText($original, 'synthetic fixture original')
    $expect = @{sha256=(Get-FileHash -LiteralPath $candidate).Hash}
    Assert-BackupTest ($null -eq (Get-FgAcceptanceCompanionPlan $null $entry $oldGame $true)) 'Omitted companion changed the original deployment'
    $invalid = $false
    try { $null = Get-FgAcceptanceCompanionPlan $expect $entry $oldGame $false } catch { $invalid = $true }
    Assert-BackupTest $invalid 'Companion installation was accepted without verified restore mode'
    $invalid = $false
    try { $null = Get-FgAcceptanceCompanionPlan @{sha256=('0' * 64)} $entry $oldGame $true } catch { $invalid = $true }
    Assert-BackupTest $invalid 'Incorrect companion hash was accepted'
    $plan = Get-FgAcceptanceCompanionPlan $expect $entry $oldGame $true
    Assert-BackupTest (-not $plan.reused -and $plan.original_sha256 -eq (Get-FileHash -LiteralPath $original).Hash) 'Changed companion was not accounted for'
    $saved = Join-Path $root 'fixture-ground-truth.dll'
    [IO.File]::WriteAllText($saved, 'synthetic fixture original')
    $originalRecord = @{path=$original; backup=$saved; sha256=$plan.original_sha256}
    [IO.File]::WriteAllText($original, 'synthetic external companion change')
    $invalid = $false
    try { Set-FgAcceptanceCompanionFixture $plan $originalRecord } catch { $invalid = $true }
    Assert-BackupTest ($invalid -and [IO.File]::ReadAllText($original) -eq 'synthetic external companion change') 'The fixture replaced a changed original'
    [IO.File]::WriteAllText($original, 'synthetic fixture original')
    & {
        $copyReal = (Get-Command Write-FgAcceptanceProtectedFile -CommandType Function).ScriptBlock
        $copyState = @{attempts=0; partial=$false; locked=$false}
        function Write-FgAcceptanceProtectedFile([IO.Stream]$Source, [IO.FileStream]$Target, [string]$Digest) {
            $copyState.attempts++
            if ($copyState.attempts -eq 1) {
                try {
                    $other = [IO.File]::Open($Target.Name, 'Open', 'Write', 'ReadWrite')
                    $other.Dispose()
                } catch { $copyState.locked = $true }
                $Target.Position = 0
                $Target.WriteByte(255)
                $Target.SetLength(1)
                $Target.Flush($true)
                $copyState.partial = $Target.Length -eq 1
                throw 'Synthetic partial companion write'
            }
            & $copyReal $Source $Target $Digest
        }
        $interrupted = $false
        try { Set-FgAcceptanceCompanionFixture $plan $originalRecord } catch {
            $interrupted = $_.Exception.Message -match 'Synthetic partial companion write'
        }
        Assert-BackupTest ($interrupted -and $copyState.attempts -eq 2 -and $copyState.partial -and $copyState.locked -and
            (Get-FileHash -LiteralPath $original).Hash -eq $originalRecord.sha256 -and
            (Get-FileHash -LiteralPath $saved).Hash -eq $originalRecord.sha256) 'Failed protected companion write did not roll back before unlocking'
    }
    Set-FgAcceptanceCompanionFixture $plan $originalRecord
    Assert-BackupTest ((Get-FileHash -LiteralPath $original).Hash -eq $expect.sha256) 'The actual companion installed differs from the verified candidate'
    $exact = Get-FgAcceptanceCompanionPlan $expect $entry $oldGame $true
    $timestamp = [DateTime]::UtcNow.AddDays(-2)
    [IO.File]::SetLastWriteTimeUtc($original, $timestamp)
    Set-FgAcceptanceCompanionFixture $exact
    Assert-BackupTest ($exact.reused -and [IO.File]::GetLastWriteTimeUtc($original) -eq $timestamp) 'Identical companion was unexpectedly replaced'

    $restore = $ast.Find({param($node)
        $node -is [Management.Automation.Language.IfStatementAst] -and
        $node.Extent.Text.StartsWith('if ($taskChanged -and $taskRunning.Count -eq 0)')
    }, $true)
    if (-not $restore) { throw 'Missing protected file restore boundary' }
    $restoreFiles = [scriptblock]::Create($restore.Extent.Text)
    $taskOriginal = @($originalRecord)
    $taskCompanionPlan = $plan
    $taskChanged = $true
    $taskRunning = @()
    $taskUpdatePreferences = $null
    $RestoreInstallation = $true
    $taskReceipt = [ordered]@{isolated_addons=@(); restored=$false}
    . $restoreFiles
    Assert-BackupTest ($taskReceipt.restored -and (Get-FileHash -LiteralPath $original).Hash -eq $plan.original_sha256) 'Protected exit did not restore the verified original companion'
    [IO.File]::WriteAllText($original, 'synthetic different file after game')
    $taskReceipt = [ordered]@{isolated_addons=@(); restored=$false}
    . $restoreFiles
    Assert-BackupTest (-not $taskReceipt.restored -and $taskReceipt.restore_pending -and
        [IO.File]::ReadAllText($original) -eq 'synthetic different file after game' -and
        (Test-Path -LiteralPath $saved)) 'Recovery overwrote a companion change that was outside the test'

    $inner = $ast.Find({param($node)
        $node -is [Management.Automation.Language.TryStatementAst] -and $node.Finally -and
            $node.Finally.Extent.Text -match 'restore_pending' -and $node.Finally.Extent.Text -match 'Could not collect'
    }, $true)
    if (-not $inner) { throw 'Missing game/log finally block' }
    $restoreAndReport = [scriptblock]::Create(($inner.Finally.Statements.Extent.Text -join [char]10))
    & {
        # Interrupt the XeFG write after staging the companion and private SR.
        $taskGame = $oldGame
        $taskRun = (New-Item -ItemType Directory -Path (Join-Path $root 'intel-restore')).FullName
        $taskReceiptPath = Join-Path $taskRun 'receipt.json'
        $taskIntelPlans = @()
        $taskCompanionAttempts = @()
        $taskChanged = $false
        $taskOriginal = @($originalRecord)
        [IO.File]::WriteAllText($original, 'synthetic fixture original')
        $gameSr = Join-Path $oldGame 'nvngx_dlss.dll'
        [IO.File]::WriteAllText($gameSr, 'game-owned SR')
        foreach ($dll in 'nvngx_dlss.dll','libxell.dll','libxess_fg.dll') {
            $source = Join-Path $bundle "NR-Nexus/$dll"
            $installed = Join-Path $oldGame "NR-Nexus/$dll"
            $backup = Join-Path $taskRun $dll
            [IO.File]::WriteAllText($source, "candidate $dll")
            $initial = if ($dll -eq 'libxell.dll') { "candidate $dll" } else { "original $dll" }
            [IO.File]::WriteAllText($installed, $initial)
            $runtime = Get-FgAcceptanceCompanionPlan @{sha256=(Get-FileHash $source).Hash} $entry $oldGame $true $dll
            if ($dll -eq 'nvngx_dlss.dll') { $taskSrRuntimePlan = $runtime }
            else { $taskIntelPlans += $runtime }
            if (-not $runtime.reused) {
                [IO.File]::WriteAllText($backup, $initial)
                $taskOriginal += @{path=$installed; backup=$backup; sha256=$runtime.original_sha256}
            }
        }
        Assert-BackupTest ($taskIntelPlans[0].reused -and -not $taskIntelPlans[1].reused) 'Intel DLL reuse selection lost'
        $stage = $inner.Body.Statements[0]
        if (-not $stage.Extent.Text.Contains('Set-FgAcceptanceCompanionFixture')) { throw 'Missing companion deployment loop' }
        $stageFiles = [scriptblock]::Create($stage.Extent.Text)
        [IO.File]::WriteAllText($source, 'candidate changed before deployment')
        $taskReceipt = [ordered]@{isolated_addons=@(); test_exit_code=1; restored=$false}
        $interrupted = $false
        try { . $stageFiles } catch { $interrupted = $_.Exception.Message -match 'changed before installation' }
        Assert-BackupTest ($interrupted -and (Get-FileHash $original).Hash -eq $plan.sha256 -and
            (Get-FileHash $taskSrRuntimePlan.installed_path).Hash -eq $taskSrRuntimePlan.sha256) 'Interrupted Intel fixture did not exercise partial staging'
        . $restoreAndReport
        Assert-BackupTest ($taskReceipt.restored -and (Get-FileHash $original).Hash -eq $plan.original_sha256 -and
            (Get-FileHash $installed).Hash -eq $runtime.original_sha256 -and
            (Get-FileHash $taskSrRuntimePlan.installed_path).Hash -eq $taskSrRuntimePlan.original_sha256 -and
            [IO.File]::ReadAllText($gameSr) -ceq 'game-owned SR') 'Partial deployment left a changed private runtime or game SR behind'
    }
    $taskRun = (New-Item -ItemType Directory -Path (Join-Path $root 'failed-log-restore')).FullName
    $taskReceiptPath = Join-Path $taskRun 'receipt.json'
    $taskGame = $oldGame
    $gameLog = Join-Path $taskGame 'ReShade.log'
    [IO.File]::WriteAllText($gameLog, 'synthetic log held open')
    [IO.File]::WriteAllText($original, 'synthetic fixture original')
    Set-FgAcceptanceCompanionFixture $plan $originalRecord
    $cfg = Join-Path $taskGame 'synthetic-settings.ini'
    $oldSettings = Join-Path $root 'fixture-settings-backup.ini'
    [IO.File]::WriteAllText($cfg, 'synthetic test settings')
    [IO.File]::WriteAllText($oldSettings, 'synthetic original settings')
    $taskOriginal = @($originalRecord, @{path=$cfg; backup=$oldSettings; sha256=(Get-FileHash -LiteralPath $oldSettings).Hash})
    $taskReceipt = [ordered]@{isolated_addons=@(); test_exit_code=0; restored=$false}
    $held = [IO.File]::Open($gameLog, 'Open', 'Read', 'None')
    try { . $restoreAndReport | Out-Null } finally { $held.Dispose() }
    $reported = Get-Content -LiteralPath $taskReceiptPath -Raw | ConvertFrom-Json -AsHashtable
    Assert-BackupTest ($reported.restored -and $reported.test_exit_code -eq 1 -and
        $reported.log_collection_errors.Count -eq 1 -and $reported.log_collection_errors[0].file -eq 'ReShade.log' -and
        (Get-FileHash -LiteralPath $original).Hash -eq $plan.original_sha256 -and
        (Get-FileHash -LiteralPath $cfg).Hash -eq $taskOriginal[1].sha256) 'Log read failure skipped protected file restoration'

    $plannedOpti = $ast.Find({param($node)
        $node -is [Management.Automation.Language.IfStatementAst] -and
            $node.Extent.Text.StartsWith('if ($DisableOptiScalerFg -or $PassThroughOptiScalerFg)') -and $node.Extent.Text.Contains('$taskOptiPlan =')
    }, $true)
    $applyOpti = $ast.Find({param($node)
        $node -is [Management.Automation.Language.IfStatementAst] -and
            $node.Extent.Text.StartsWith('if ($taskOptiPlan)') -and $node.Extent.Text.Contains('Set-FgAcceptanceProtectedFixture')
    }, $true)
    if (-not $plannedOpti -or -not $applyOpti) { throw 'Missing guarded OptiScaler fixture wiring' }
    $planOptiFg = [scriptblock]::Create($plannedOpti.Extent.Text)
    $disableOptiFg = [scriptblock]::Create($applyOpti.Extent.Text)
    $taskOptiPath = Join-Path $oldGame 'OptiScaler.ini'
    $optiSaved = Join-Path $root 'original-OptiScaler.ini'
    $optiText = '[FrameGen]', 'Enabled = true', 'FGInput=dlssg', 'FGOutput=xefg', '[DLSS]', 'Quality = 2', '' -join [char]10
    [IO.File]::WriteAllText($taskOptiPath, $optiText)
    [IO.File]::WriteAllText($optiSaved, $optiText)
    $optiOriginal = @{path=$taskOptiPath; backup=$optiSaved; sha256=(Get-FileHash -LiteralPath $optiSaved).Hash}
    $taskOriginal = @($optiOriginal)
    $taskOptiPlan = $null
    $XeFGUiComposition = -1
    $DisableOptiScalerFg = $false
    $PassThroughOptiScalerFg = $false
    . $planOptiFg
    . $disableOptiFg
    Assert-BackupTest ($null -eq $taskOptiPlan -and [IO.File]::ReadAllText($taskOptiPath) -ceq $optiText) 'Omitting the OptiScaler switch changed the game configuration'
    $DisableOptiScalerFg = $true
    . $planOptiFg
    . $disableOptiFg
    Assert-BackupTest ([IO.File]::ReadAllText($taskOptiPath) -ceq $optiText.Replace('Enabled = true','Enabled = false') -and
        $taskReceipt.test_optiscaler_fg_config_sha256 -eq (Get-FileHash -LiteralPath $taskOptiPath).Hash) 'Guarded OptiScaler fixture changed unrelated settings or did not verify actual bytes'
    . $restoreFiles
    Assert-BackupTest ($taskReceipt.restored -and (Get-FileHash -LiteralPath $taskOptiPath).Hash -eq $optiOriginal.sha256) 'OptiScaler fixture original was not restored'
    $DisableOptiScalerFg = $false
    $PassThroughOptiScalerFg = $true
    . $planOptiFg
    . $disableOptiFg
    $nativeOpti = $optiText.Replace('Enabled = true','Enabled = false').Replace('FGInput=dlssg','FGInput = NoFG').Replace('FGOutput=xefg','FGOutput = NoFG')
    Assert-BackupTest ([IO.File]::ReadAllText($taskOptiPath) -ceq $nativeOpti -and
        $taskReceipt.test_optiscaler_fg_config_sha256 -eq (Get-FileHash -LiteralPath $taskOptiPath).Hash) 'OptiScaler FG pass-through did not install the exact requested bytes'
    . $restoreFiles
    Assert-BackupTest ($taskReceipt.restored -and (Get-FileHash -LiteralPath $taskOptiPath).Hash -eq $optiOriginal.sha256) 'OptiScaler pass-through did not restore the original'
    . $disableOptiFg
    [IO.File]::WriteAllText($taskOptiPath, $optiText + 'external edit')
    . $restoreFiles
    Assert-BackupTest (-not $taskReceipt.restored -and $taskReceipt.restore_pending -match 'OptiScaler.ini' -and
        [IO.File]::ReadAllText($taskOptiPath) -ceq ($optiText + 'external edit')) 'External OptiScaler edit was overwritten'
    $taskOptiPlan = $null

    $taskRun = New-BackupFixture 'failed-test-restored'
    $taskReceiptPath = Join-Path $taskRun 'receipt.json'
    $receiptHash = (Get-FileHash $taskReceiptPath).Hash
    $taskOutcome = 'Failed'
    & $finalize | Out-Null
    $marker = Get-Content (Join-Path $taskRun 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
    Assert-BackupTest ($marker.status -eq 'Failed' -and $marker.cleanup.Count -eq 4) 'Failed test did not clean restored backups through wrapper finalizer'
    Assert-BackupTest (-not (Test-Path (Join-Path $taskRun 'backup/nvngx_dlssnr.dll'))) 'Restored runtime survived'
    Assert-BackupTest ((Get-FileHash $taskReceiptPath).Hash -eq $receiptHash) 'Receipt or hashes changed'
    foreach ($name in @('ReShade.ini','hash.sha256')) {
        Assert-BackupTest (Test-Path (Join-Path $taskRun "backup/$name")) 'Configuration/hash evidence removed'
    }
    $again = Remove-FgAcceptanceBinaryBackups $taskReceiptPath
    Assert-BackupTest ($again.status -eq 'protected') 'History call ignored active owner'
    $taskRun = New-BackupFixture 'passed-test'
    $taskReceiptPath = Join-Path $taskRun 'receipt.json'
    $taskOutcome = 'Passed'
    & $finalize | Out-Null
    $marker = Get-Content (Join-Path $taskRun 'artifact-lifecycle.json') -Raw | ConvertFrom-Json
    Assert-BackupTest ($marker.status -eq 'Passed' -and $marker.cleanup.Count -eq 4) 'Passing run did not complete lifecycle cleanup'
    $taskOutcome = 'Failed'
    $taskRun = New-BackupFixture 'missing-receipt'
    $taskReceiptPath = Join-Path $taskRun 'receipt.json'
    Remove-Item -LiteralPath $taskReceiptPath
    & $finalize | Out-Null
    Assert-BackupTest (Test-Path (Join-Path $taskRun 'backup/nvngx_dlssnr.dll')) 'Missing receipt lost recovery backup'

    foreach ($case in @('restore-failed','restore-pending','candidate-retained','raw-env','raw-marker','raw-receipt','active-game')) {
        if ($case -eq 'raw-marker') { $env:NR_NEXUS_TEST_KEEP_RAW = '1' }
        $taskRun = New-BackupFixture $case
        $env:NR_NEXUS_TEST_KEEP_RAW = '0'
        switch ($case) {
            'restore-failed' { Save-FixtureReceipt $taskRun @{restored=$false} }
            'restore-pending' { Save-FixtureReceipt $taskRun @{restore_pending='exit required'} }
            'candidate-retained' { Save-FixtureReceipt $taskRun @{restored=$false;candidate_retained=$true} }
            'raw-env' { $env:NR_NEXUS_TEST_KEEP_RAW = '1' }
            'raw-receipt' { Save-FixtureReceipt $taskRun @{keepRawArtifacts=$true} }
            'active-game' { $script:gameActive = $true }
        }
        $taskReceiptPath = Join-Path $taskRun 'receipt.json'
        & $finalize | Out-Null
        Assert-BackupTest (Test-Path (Join-Path $taskRun 'backup/nvngx_dlssnr.dll')) "Protected backup removed: $case"
        $script:gameActive = $false
        $env:NR_NEXUS_TEST_KEEP_RAW = '0'
        $markerPath = Join-Path $taskRun 'artifact-lifecycle.json'
        $marker = Get-Content $markerPath -Raw | ConvertFrom-Json -AsHashtable
        $marker.ownerPid = 0
        if ($case -eq 'restore-failed') { $marker.status = 'Running' }
        $marker | ConvertTo-Json -Depth 8 | Set-Content $markerPath
        Invoke-TestOutputMaintenance -Root $root -CapacityBudgetBytes 1
        Assert-BackupTest (Test-Path (Join-Path $taskRun 'backup/nvngx_dlssnr.dll')) "Maintenance removed protected backup: $case"
    }

    $legacy = New-BackupFixture 'legacy' -Legacy
    $receiptPath = Join-Path $legacy 'receipt.json'
    $result = Remove-FgAcceptanceBinaryBackups $receiptPath
    Assert-BackupTest ($result.status -eq 'protected') 'Ownerless history accepted without explicit confirmation'
    $script:gameActive = $true
    $result = Remove-FgAcceptanceBinaryBackups $receiptPath -LegacyProcessesStopped
    Assert-BackupTest ($result.status -eq 'protected') 'History call ignored live crash reporter'
    $script:gameActive = $false
    $result = Remove-FgAcceptanceBinaryBackups $receiptPath -LegacyProcessesStopped
    Assert-BackupTest ($result.deleted_files -eq 4 -and $result.deleted_bytes -gt 0) 'Confirmed synthetic history did not clean binaries'
    $result = Remove-FgAcceptanceBinaryBackups $receiptPath -LegacyProcessesStopped
    Assert-BackupTest ($result.deleted_files -eq 0 -and $result.status -eq 'cleaned') 'Cleanup is not repeatable'
    foreach ($path in @((Join-Path $root 'receipt.json'), (Join-Path $PSScriptRoot 'acceptance-outside/receipt.json'))) {
        $rejected = $false
        try { Remove-FgAcceptanceBinaryBackups $path -LegacyProcessesStopped | Out-Null } catch { $rejected = $true }
        Assert-BackupTest $rejected 'Cleanup accepted a path outside its run boundary'
    }
    $linked = New-BackupFixture 'reparse' -Legacy
    $link = Join-Path $linked 'backup/linked'
    New-Item -ItemType Junction -Path $link -Target (Join-Path $legacy 'backup') | Out-Null
    try {
        $rejected = $false
        try { Remove-FgAcceptanceBinaryBackups (Join-Path $linked 'receipt.json') -LegacyProcessesStopped | Out-Null } catch { $rejected = $true }
        Assert-BackupTest $rejected 'Reparse point inside backup accepted'
        Assert-BackupTest (Test-Path (Join-Path $linked 'backup/nvngx_dlssnr.dll')) 'Deleted files before boundary validation'
    } finally { Remove-Item -LiteralPath $link }
    Write-Output "PASS: $checks backup lifecycle checks (synthetic only)"
} finally {
    $env:NR_NEXUS_TEST_KEEP_RAW = $savedRaw
    $env:NR_NEXUS_TEST_BUDGET_BYTES = $savedBudget
    Remove-Item Function:Get-Process
    if (Test-Path -LiteralPath $root) {
        Assert-TestArtifactPath $root
        Remove-Item -LiteralPath $root -Recurse
    }
}
