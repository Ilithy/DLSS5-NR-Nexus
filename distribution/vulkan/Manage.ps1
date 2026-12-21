[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Install','Uninstall','Plan','Apply','List')][string]$Action,
    [string]$GameExe,
    [ValidateSet('Install','Uninstall')][string]$Operation,
    [ValidateSet('Vulkan','DX')][string]$Mode = 'Vulkan',
    [switch]$Json,
    [string]$ExpectedPlan,
    [switch]$ConfirmSharedPath,
    [switch]$Yes,
    [switch]$UpgradeExisting,
    [switch]$WhatIf,
    [string]$TestStoreRoot,
    [int]$TestFailAfter = 0
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot 'GameFiles.ps1')
. (Join-Path $PSScriptRoot 'Layer.ps1')
. (Join-Path $PSScriptRoot 'FindLayer.ps1')
if ($TestFailAfter -and -not $TestStoreRoot) { throw 'Failure injection requires an isolated test store.' }
$packageRoot = Split-Path -Parent $PSScriptRoot
$request = $Action
$structured = $Json -or $request -in 'Plan','Apply','List'
function Invoke-NexusManagement {
if ($request -in 'Plan','Apply') {
    if (-not $Operation) { throw 'Specify -Operation Install or Uninstall.' }
    if ($request -eq 'Apply' -and -not $ExpectedPlan -and -not $WhatIf) { throw 'Apply requires the confirmed plan token.' }
    $Action = $Operation
} elseif ($structured -and $request -ne 'List' -and -not $WhatIf) {
    throw 'Structured execution requires -Action Apply, explicit operation and confirmed plan token.'
}
if ($request -ne "List" -and -not $GameExe) {
    if ($structured) { throw "Select the actual game EXE." }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object Windows.Forms.OpenFileDialog
    $dialog.Title = 'Select the actual x64 Vulkan game executable (not the launcher)'
    $dialog.Filter = 'Windows executables (*.exe)|*.exe'
    if ($dialog.ShowDialog() -ne [Windows.Forms.DialogResult]::OK) { return }
    $GameExe = $dialog.FileName
}

if ($TestStoreRoot) {
    $TestStoreRoot = Get-NexusFullPath $TestStoreRoot
    if (-not $TestStoreRoot.StartsWith('D:\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Test store must be on D:.' }
    $stateRoot = Join-Path $TestStoreRoot 'state'
} else {
    $stateRoot = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'NR-Nexus/VulkanInstaller'
}
$stateRoot = Get-NexusFullPath $stateRoot
$ledgerPath = Join-Path $stateRoot 'ledger.json'
$journalPath = Join-Path $stateRoot 'journal.json'
$initialLedgerHash = Get-NexusHash $ledgerPath
$initialJournalHash = Get-NexusHash $journalPath
$state = [pscustomobject]@{schema=1; lastTransaction=''; games=@(); files=@(); dirs=@()}
if ($initialLedgerHash) {
    $state = Get-Content -Raw -LiteralPath $ledgerPath | ConvertFrom-Json
    if ($state.schema -ne 1) { throw 'Unknown ledger format. No files changed.' }
}
if ($request -eq 'List') {
    return [pscustomobject]@{status='Ready';games=@($state.games | ForEach-Object {
        [pscustomobject]@{exe=$_.exe;mode=(Get-NexusLedgerMode $_);config=$_.config;addonDir=$_.addonDir;host=$_.host;paths=@($_.paths);available=[IO.File]::Exists($_.exe)}
    })}
}
$exe = Assert-NexusGameExe $GameExe
$compatibility = Join-Path $packageRoot 'Installer/Compatibility.ini'
if ($Action -eq 'Install' -and (Get-NexusIniValue $compatibility ([IO.Path]::GetFileName($exe)) 'Banned') -eq '1') {
    throw "ReShade upstream explicitly does not support installation in this game: $exe (Compatibility.ini Banned=1)."
}
$previous = @($state.games | Where-Object { $_.exe -ieq $exe -and (Get-NexusLedgerMode $_) -eq $Mode })
$otherGames = @($state.games | Where-Object { $_.exe -ine $exe -or (Get-NexusLedgerMode $_) -ne $Mode })
if ($previous.Count -gt 1) { throw 'Duplicate game ledger entries.' }
$plan = $null
$changes = @()
$legacy = @{}
$details = @()
if ($Action -eq 'Install') {
    $layer = if ($Mode -eq 'Vulkan') { Find-NexusVulkanHost -GameExe $exe -PackageVulkan $PSScriptRoot } else { Find-NexusDirectXHost -GameExe $exe -PackageVulkan $PSScriptRoot }
    $plan = Get-NexusGamePlan $exe $layer.Path $packageRoot $Mode
    if ($previous.Count -and ($previous[0].config -ine $plan.config -or $previous[0].addonDir -ine $plan.addonDir)) {
        throw 'Current ReShade paths differ from the previous installation. Uninstall that ledger entry first.'
    }
    Write-Host "Game: $exe"
    Write-Host "$Mode host (borrowed, unchanged): $($layer.Path)"
    Write-Host "Compatibility evidence: $($layer.Evidence)"
    Write-Host "Config: $($plan.config)"
    Write-Host "Add-on destination: $($plan.addonDir)"
    if ($plan.effectNotice) { Write-Warning $plan.effectNotice }
    foreach ($item in $plan.items) {
        $existing = Get-NexusHash $item.path
        $record = @($state.files | Where-Object { $_.path -ieq $item.path })
        if ($record.Count -gt 1) { throw "Duplicate ownership record: $($item.path)" }
        if ($item.ini -and $existing) {
            # A player-created or player-edited configuration is never overwritten.
            if ($record.Count -and $record[0].hash -ine $existing) {
                $record[0].owned = $false
                $record[0].hash = $existing
            }
            $details += [pscustomobject]@{path=$item.path;action="Preserve";reason="Existing configuration";before=$existing;after=$existing;originalBackup=$null}
            continue
        }
        if ($existing -and $existing -ine $item.hash) {
            if (-not $record.Count -or -not $record[0].owned -or $existing -ine $record[0].hash) {
                $oldVersion = if (-not $record.Count -or (-not $record[0].owned -and $record[0].hash -eq $existing)) { Get-NexusKnownReleaseComponent $item.relative $existing } else { $null }
                if (-not $oldVersion) { throw "Conflicting file, left unchanged: $($item.path)" }
                $legacy[$item.path] = $existing
                Write-Host "  Upgrade recognized NR Nexus release component ($oldVersion) at $($item.path); original SHA-256 $existing will be backed up and restored on uninstall."
            }
        }
        if ($record.Count -and $record[0].hash -ine $item.hash -and
            @($otherGames | Where-Object { @($_.paths) -contains $item.path }).Count) {
            throw "Shared installed file belongs to another game: $($item.path). Remove its installation first."
        }
        $fileAction = if ($legacy.ContainsKey($item.path)) {'BackupUpgrade'} elseif ($existing -eq $item.hash) {'Reuse'} elseif ($existing) {'UpdateOwned'} else {'Create'}
        $reason = if ($fileAction -eq 'BackupUpgrade') { "Recognized NR Nexus release $oldVersion; back up exact original bytes for restoration" } else { $fileAction }
        $originalHash = if ($legacy.ContainsKey($item.path)) { $existing } elseif ($record.Count -and $record[0].PSObject.Properties['originalHash']) { $record[0].originalHash } else { $null }
        $originalBackup = if ($record.Count -and $record[0].PSObject.Properties['originalBackup']) { $record[0].originalBackup } else { $null }
        $details += [pscustomobject]@{path=$item.path;action=$fileAction;reason=$reason;before=$existing;after=$item.hash;originalHash=$originalHash;originalBackup=$originalBackup}
        if ($existing -ne $item.hash) { $changes += $item; Write-Host "  Install: $($item.path)" }
    }
} else {
    if (-not $previous.Count) {
        if ($structured) { throw [System.Management.Automation.ItemNotFoundException]::new('No installation ledger for this game and mode.') }
        Write-Host 'No Nexus Vulkan installation ledger for this game.'; return
    }
    $layer = [pscustomobject]@{Path=$previous[0].host;Evidence='Recorded borrowed host; will not be altered'}
    $plan = [pscustomobject]@{config=$previous[0].config;addonDir=$previous[0].addonDir}
    Write-Host "Game: $exe"
    Write-Host "$Mode host and registration will be left unchanged."
    foreach ($path in @($previous[0].paths)) {
        $record = @($state.files | Where-Object { $_.path -ieq $path })
        if ($record.Count -ne 1) { throw "Missing ownership record: $path" }
        if (@($otherGames | Where-Object { @($_.paths) -contains $path }).Count) {
            $details += [pscustomobject]@{path=$path;action='Preserve';reason='Shared reference';before=(Get-NexusHash $path);after=(Get-NexusHash $path);originalBackup=$null}
            continue
        }
        $actualHash = Get-NexusHash $path
        $original = if ($record[0].PSObject.Properties['originalHash']) { $record[0].originalHash } else { $null }
        $backup = if ($record[0].PSObject.Properties['originalBackup']) { $record[0].originalBackup } else { $null }
        $fileAction = if ($record[0].owned -and $actualHash -eq $record[0].hash) { if ($original) {'Restore'} else {'Remove'} } else {'Preserve'}
        if ($fileAction -eq 'Restore' -and (Get-NexusHash $backup) -ne $original) { throw "Original legacy backup missing or changed: $backup" }
        $after = if ($fileAction -eq 'Restore') { $original } elseif ($fileAction -eq 'Remove') { $null } else { $actualHash }
        $details += [pscustomobject]@{path=$path;action=$fileAction;reason=if ($fileAction -eq 'Preserve') {'Borrowed or changed'} else {$fileAction};before=$actualHash;after=$after;originalHash=$original;originalBackup=$backup}
        if ($record[0].owned -and (Get-NexusHash $path) -eq $record[0].hash) {
            $changes += $record[0]
            if ($record[0].PSObject.Properties['originalHash'] -and $record[0].originalHash) {
                Write-Host "  Restore original: $path (from $($record[0].originalBackup))"
            } else { Write-Host "  Remove: $path" }
        } else {
            Write-Host "  Preserve: $path"
            if ($record[0].PSObject.Properties['originalHash'] -and $record[0].originalHash) {
                Write-Warning "Player-modified legacy replacement preserved. Original backup: $($record[0].originalBackup)"
            }
        }
    }
}
$allowedRecoveryPaths = @($details | ForEach-Object path)
if ($previous.Count) { $allowedRecoveryPaths = @($allowedRecoveryPaths + @($previous[0].paths) | Select-Object -Unique) }
if ($initialJournalHash) {
    $pending = Get-Content -Raw -LiteralPath $journalPath | ConvertFrom-Json
    if ($state.lastTransaction -ne $pending.id -and -not (Test-NexusPendingScope $pending $exe $Mode $allowedRecoveryPaths)) {
        throw 'An interrupted transaction belongs to a different game or mode. Select its original game and mode for recovery.'
    }
}
if ($structured) {
    $access = @()
    foreach ($item in $changes) {
        $access += Get-NexusPathAccess $item.path
        $access += Get-NexusPathAccess ([IO.Path]::GetDirectoryName($item.path))
    }
    $access = @($access | Sort-Object path -Unique)
    $elevationPaths = @($access | Where-Object { $_.access -eq 'NeedsPermission' })
    $blockedPaths = @($access | Where-Object { $_.access -in 'Unknown','Blocked' })
    $gameDir = [IO.Path]::GetDirectoryName($exe).TrimEnd('\') + '\'
    $shared = $Action -eq 'Install' -and (-not ($plan.addonDir.TrimEnd('\') + '\').StartsWith($gameDir,[StringComparison]::OrdinalIgnoreCase) -or -not $plan.config.StartsWith($gameDir,[StringComparison]::OrdinalIgnoreCase))
    $running = @(Get-CimInstance Win32_Process -Filter ("Name='" + [IO.Path]::GetFileName($exe).Replace("'","''") + "'") | Where-Object { $_.ExecutablePath -ieq $exe }).Count -gt 0
    $protectedProxies = @(if ($layer.PSObject.Properties["ProtectedProxies"]) { $layer.ProtectedProxies })
    $tokenData = [ordered]@{operation=$Action;mode=$Mode;exe=$exe;exeHash=(Get-NexusHash $exe);ledgerHash=$initialLedgerHash;journalHash=$initialJournalHash;host=$layer.Path;hostHash=(Get-NexusHash $layer.Path);config=$plan.config;configHash=(Get-NexusHash $plan.config);addonDir=$plan.addonDir;items=$details;shared=$shared;access=$access;protectedProxies=$protectedProxies}
    $result = [pscustomobject]@{status=if ($running -or $blockedPaths.Count) {'Conflict'} else {'Ready'};reason=if ($running) {'Close the selected game before installing or uninstalling.'} elseif ($blockedPaths.Count) {'One or more destinations are read-only or cannot be inspected.'} elseif ($initialJournalHash) {'An interrupted transaction must be recovered before this action. Refresh after recovery.'} else {''};operation=$Action;mode=$Mode;exe=$exe;host=[pscustomobject]@{path=$layer.Path;sha256=$tokenData.hostHash;action='Reuse';evidence=$layer.Evidence;protectedProxies=@($protectedProxies)};config=$plan.config;addonDir=$plan.addonDir;requiresElevation=($elevationPaths.Count -gt 0);elevationPaths=$elevationPaths;blockedPaths=$blockedPaths;requiresUpgrade=($legacy.Count -gt 0);requiresSharedConfirmation=$shared;recoveryPending=[bool]$initialJournalHash;items=$details;token=(Get-NexusPlanToken $tokenData)}
    if ($Action -eq 'Install' -and $plan.effectNotice -and -not $result.reason) { $result.reason = $plan.effectNotice }
    if ($request -eq 'Plan' -or $WhatIf) { return $result }
    if ($result.status -ne 'Ready') { return $result }
    if ($request -eq 'Apply' -and $ExpectedPlan -ne $result.token) { throw 'Plan changed. Refresh the preview before continuing.' }
    if ($shared -and -not $ConfirmSharedPath) { throw 'Confirm the shared add-on destination explicitly.' }
    if ($elevationPaths.Count) { $result.status = "Conflict"; $result.reason = "Current account cannot establish write access to all game-file destinations. Review the paths and filesystem permissions."; return $result }
    $Yes = $true
} elseif ($WhatIf) { Write-Host 'Preview only; nothing changed.'; return }
if (-not $initialJournalHash -and $legacy.Count -gt 0 -and -not $UpgradeExisting) {
    if ($Yes) { throw 'Legacy Nexus upgrade requires explicit -UpgradeExisting; no files changed.' }
    if ((Read-Host 'Type UPGRADE to accept replacing the listed known Nexus release files and retaining original backups') -cne 'UPGRADE') {
        Write-Host 'Cancelled; nothing changed.'; return
    }
    $UpgradeExisting = $true
}
if (-not $Yes) {
    if ((Read-Host 'Proceed? Type YES to confirm') -cne 'YES') { Write-Host 'Cancelled; nothing changed.'; return }
}
$processes = @(Get-CimInstance Win32_Process -Filter ("Name='" + [IO.Path]::GetFileName($exe).Replace("'","''") + "'") | Where-Object { $_.ExecutablePath -ieq $exe })
if ($processes.Count) { throw 'Close this game before installing or uninstalling.' }
[void][IO.Directory]::CreateDirectory($stateRoot)
$lock = [IO.File]::Open((Join-Path $stateRoot 'transaction.lock'),'OpenOrCreate','ReadWrite','None')
try {
    if ((Get-NexusHash $ledgerPath) -ne $initialLedgerHash) { throw "Installation ledger changed concurrently. Rerun to refresh preview." }
    if ((Get-NexusHash $journalPath) -ne $initialJournalHash) { throw 'Interrupted transaction state changed. Refresh the preview.' }
    if ([IO.File]::Exists($journalPath)) {
        $pending = Get-Content -Raw -LiteralPath $journalPath | ConvertFrom-Json
        $committed = if ([IO.File]::Exists($ledgerPath)) { (Get-Content -Raw -LiteralPath $ledgerPath | ConvertFrom-Json).lastTransaction } else { '' }
        if ($committed -ne $pending.id) {
            if (-not (Test-NexusPendingScope $pending $exe $Mode $allowedRecoveryPaths)) { throw 'Interrupted transaction belongs to a different game or mode.' }
            Undo-NexusFiles $pending
            Remove-NexusRollbackBackups $stateRoot $pending
        }
        [IO.File]::Delete($journalPath)
        throw 'Recovered an interrupted transaction. Run this action again to refresh the preview.'
    }
    if ($structured) {
        if ((Get-NexusHash $exe) -ne $tokenData.exeHash -or (Get-NexusHash $layer.Path) -ne $tokenData.hostHash -or
            (Get-NexusHash $plan.config) -ne $tokenData.configHash) { throw 'Game, host, or configuration changed since preview.' }
        foreach ($proxy in $protectedProxies) {
            if ((Get-NexusHash $proxy.path) -ne $proxy.sha256) { throw "Existing proxy changed since preview: $($proxy.path)" }
        }
        foreach ($detail in $details) {
            if ((Get-NexusHash (Get-NexusFullPath $detail.path)) -ne $detail.before) { throw "File changed since preview: $($detail.path)" }
        }
    }
    $tx = [guid]::NewGuid().ToString('N')
    $txDir = Join-Path $stateRoot "transaction-$tx"
    [void][IO.Directory]::CreateDirectory($txDir)
    $journal = [pscustomobject]@{id=$tx; exe=$exe; mode=$Mode; ops=@(); dirs=@()}
    Save-NexusJson $journalPath $journal
    try {
        $mutations = 0
        foreach ($item in $changes) {
            $actual = Get-NexusHash $item.path
            if ($structured) {
                $expected = @($details | Where-Object { $_.path -ieq $item.path })
                if ($expected.Count -ne 1 -or $actual -ne $expected[0].before) { throw "File changed since preview: $($item.path)" }
            }
            $record = @($state.files | Where-Object { $_.path -ieq $item.path })
            if ($Action -eq 'Uninstall' -and $actual -ne $item.hash) { Write-Warning "Preserved changed file: $($item.path)"; continue }
            if ($legacy.ContainsKey($item.path) -and $actual -ne $legacy[$item.path]) { throw "Legacy file changed since preview: $($item.path)" }
            if ($actual -and $actual -ne $item.hash -and -not ($UpgradeExisting -and $legacy.ContainsKey($item.path)) -and
                (-not $record.Count -or -not $record[0].owned -or $actual -ne $record[0].hash)) {
                throw "File changed since preview: $($item.path)"
            }
            Invoke-NexusFileMutation $state $journal $journalPath $txDir $item ($Action -eq 'Uninstall')
            $mutations++
            if ($TestFailAfter -gt 0 -and $mutations -eq $TestFailAfter) { throw 'Injected test failure.' }
        }
        if ($Action -eq 'Install') {
            foreach ($item in $plan.items) {
                $record = @($state.files | Where-Object { $_.path -ieq $item.path })
                if ($record.Count) {
                    if (-not $item.ini) { $record[0].hash = $item.hash }
                    if ($legacy.ContainsKey($item.path)) {
                        $replacement = @($journal.ops | Where-Object { $_.path -ieq $item.path -and $_.before -eq $legacy[$item.path] })
                        if ($replacement.Count -ne 1 -or (Get-NexusHash $replacement[0].backup) -ne $replacement[0].before) { throw "Legacy backup was not verified: $($item.path)" }
                        $record[0] | Add-Member -NotePropertyName originalHash -NotePropertyValue $replacement[0].before -Force
                        $record[0] | Add-Member -NotePropertyName originalBackup -NotePropertyValue $replacement[0].backup -Force
                        $record[0].owned = $true
                        Write-Host "Original saved: $($record[0].originalBackup)"
                    }
                } else {
                    $created = @($journal.ops | Where-Object { $_.path -ieq $item.path -and -not $_.before }).Count -gt 0
                    $newRecord = [pscustomobject]@{path=$item.path; hash=$item.hash; owned=$created; originalHash=$null; originalBackup=$null}
                    if ($legacy.ContainsKey($item.path)) {
                        $replacement = @($journal.ops | Where-Object { $_.path -ieq $item.path -and $_.before -eq $legacy[$item.path] })
                        if ($replacement.Count -ne 1 -or (Get-NexusHash $replacement[0].backup) -ne $replacement[0].before) {
                            throw "Legacy backup was not verified: $($item.path)"
                        }
                        $newRecord.owned = $true
                        $newRecord.originalHash = $replacement[0].before
                        $newRecord.originalBackup = $replacement[0].backup
                        Write-Host "Original saved: $($newRecord.originalBackup)"
                    }
                    $state.files = @($state.files) + $newRecord
                }
            }
            $oldPaths = if ($previous.Count) { @($previous[0].paths) } else { @() }
            $paths = @(@($oldPaths) + @($plan.items.path) | Select-Object -Unique)
            $state.games = $otherGames +
                [pscustomobject]@{exe=$exe; mode=$Mode; config=$plan.config; addonDir=$plan.addonDir; host=$layer.Path; paths=$paths}
        } else {
            $state.games = $otherGames
            $state.files = @($state.files | Where-Object {
                $path = $_.path
                @($state.games | Where-Object { @($_.paths) -contains $path }).Count -gt 0
            })
        }
        $state.lastTransaction = $tx
        Save-NexusJson $ledgerPath $state
        [IO.File]::Delete($journalPath)
        if ($Action -eq 'Uninstall') {
            foreach ($dir in @($state.dirs | Sort-Object Length -Descending)) {
                $prefix = $dir.TrimEnd('\') + '\'
                if (-not @($previous[0].paths | Where-Object { $_.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) }).Count) { continue }
                if (@($state.files | Where-Object { $_.path.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) }).Count) { continue }
                if ([IO.Directory]::Exists($dir) -and -not @(Get-ChildItem -LiteralPath $dir -Force).Count) {
                    [IO.Directory]::Delete($dir)
                }
            }
            $state.dirs = @($state.dirs | Where-Object { [IO.Directory]::Exists($_) })
            Save-NexusJson $ledgerPath $state
            foreach ($item in $changes) {
                if (-not $item.PSObject.Properties['originalHash'] -or -not $item.originalHash) { continue }
                # A fresh hash and the completed restoration receipt must both
                # match before deleting the retained pre-migration backup.
                $restored = @($journal.ops | Where-Object { $_.path -ieq $item.path -and $_.before -eq $item.hash -and $_.after -eq $item.originalHash })
                if ($restored.Count -eq 1 -and (Get-NexusHash $item.path) -eq $item.originalHash -and
                    -not @($state.files | Where-Object { $_.PSObject.Properties['originalBackup'] -and $_.originalBackup -ieq $item.originalBackup }).Count) {
                    Remove-NexusVerifiedBackup $stateRoot $item.originalBackup $item.originalHash
                }
            }
        }
        foreach ($op in @($journal.ops)) {
            if ($op.backup -and [IO.File]::Exists($op.backup) -and
                -not @($state.files | Where-Object { $_.PSObject.Properties['originalBackup'] -and $_.originalBackup -ieq $op.backup }).Count) {
                Remove-NexusVerifiedBackup $stateRoot $op.backup $op.before
            }
        }
        if ([IO.Directory]::Exists($txDir) -and -not @(Get-ChildItem -LiteralPath $txDir -Force).Count) { [IO.Directory]::Delete($txDir) }
        Write-Host "$Action completed. Existing $Mode host and registration were not modified."
        if ($structured) {
            foreach ($detail in $result.items) {
                if ($Action -eq 'Install' -and $detail.action -eq 'BackupUpgrade') {
                    $record = @($state.files | Where-Object { $_.path -ieq $detail.path })
                    $detail.originalBackup = $record[0].originalBackup
                }
                if ($Action -eq 'Uninstall' -and $detail.originalBackup) {
                    $detail | Add-Member -NotePropertyName backupRetained -NotePropertyValue ([IO.File]::Exists($detail.originalBackup))
                }
            }
            $result.status = "Completed"
            return $result
        }
    } catch {
        if ([IO.File]::Exists($journalPath)) {
            Undo-NexusFiles $journal
            Remove-NexusRollbackBackups $stateRoot $journal
            [IO.File]::Delete($journalPath)
        }
        throw
    }
} finally { $lock.Dispose() }

}
if ($structured) {
    try {
        $result = Invoke-NexusManagement 3>$null 6>$null
        $result | ConvertTo-Json -Depth 16 -Compress
    } catch {
        $status = if ($_.Exception -is [System.Management.Automation.ItemNotFoundException]) { 'Missing' } else { 'Conflict' }
        [pscustomobject]@{status=$status;reason=$_.Exception.Message;operation=if ($Operation) {$Operation} else {$Action};mode=$Mode;exe=$GameExe;host=$null;config=$null;addonDir=$null;requiresElevation=$false;elevationPaths=@();blockedPaths=@();requiresUpgrade=$false;requiresSharedConfirmation=$false;items=@();token=$null;games=@()} | ConvertTo-Json -Compress -Depth 16
    }
} else { Invoke-NexusManagement }
