[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('Install','Uninstall')][string]$Action,
    [string]$GameExe,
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
if (-not $GameExe) {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object Windows.Forms.OpenFileDialog
    $dialog.Title = 'Select the actual x64 Vulkan game executable (not the launcher)'
    $dialog.Filter = 'Windows executables (*.exe)|*.exe'
    if ($dialog.ShowDialog() -ne [Windows.Forms.DialogResult]::OK) { return }
    $GameExe = $dialog.FileName
}
$exe = Assert-NexusGameExe $GameExe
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
$state = [pscustomobject]@{schema=1; lastTransaction=''; games=@(); files=@(); dirs=@()}
if ($initialLedgerHash) {
    $state = Get-Content -Raw -LiteralPath $ledgerPath | ConvertFrom-Json
    if ($state.schema -ne 1) { throw 'Unknown ledger format. No files changed.' }
}
$previous = @($state.games | Where-Object { $_.exe -ieq $exe })
if ($previous.Count -gt 1) { throw 'Duplicate game ledger entries.' }
$plan = $null
$changes = @()
$legacy = @{}
if ($Action -eq 'Install') {
    $layer = Find-NexusVulkanHost -GameExe $exe -PackageVulkan $PSScriptRoot
    $plan = Get-NexusGamePlan $exe $layer.Path $packageRoot
    if ($previous.Count -and ($previous[0].config -ine $plan.config -or $previous[0].addonDir -ine $plan.addonDir)) {
        throw 'Current ReShade paths differ from the previous installation. Uninstall that ledger entry first.'
    }
    Write-Host "Game: $exe"
    Write-Host "Vulkan host (borrowed, unchanged): $($layer.Path)"
    Write-Host "Compatibility evidence: $($layer.Evidence)"
    Write-Host "Config: $($plan.config)"
    Write-Host "Add-on destination: $($plan.addonDir)"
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
            @($state.games | Where-Object { $_.exe -ine $exe -and @($_.paths) -contains $item.path }).Count) {
            throw "Shared installed file belongs to another game: $($item.path). Remove its installation first."
        }
        if ($existing -ne $item.hash) { $changes += $item; Write-Host "  Install: $($item.path)" }
    }
} else {
    if (-not $previous.Count) { Write-Host 'No Nexus Vulkan installation ledger for this game.'; return }
    Write-Host "Game: $exe"
    Write-Host 'Vulkan host and registration will be left unchanged.'
    foreach ($path in @($previous[0].paths)) {
        $record = @($state.files | Where-Object { $_.path -ieq $path })
        if ($record.Count -ne 1) { throw "Missing ownership record: $path" }
        if (@($state.games | Where-Object { $_.exe -ine $exe -and @($_.paths) -contains $path }).Count) { continue }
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
if ($WhatIf) { Write-Host 'Preview only; nothing changed.'; return }
if ($legacy.Count -gt 0 -and -not $UpgradeExisting) {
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
    if ([IO.File]::Exists($journalPath)) {
        $pending = Get-Content -Raw -LiteralPath $journalPath | ConvertFrom-Json
        $committed = if ([IO.File]::Exists($ledgerPath)) { (Get-Content -Raw -LiteralPath $ledgerPath | ConvertFrom-Json).lastTransaction } else { '' }
        if ($committed -ne $pending.id) { Undo-NexusFiles $pending; Remove-NexusRollbackBackups $stateRoot $pending }
        [IO.File]::Delete($journalPath)
        throw 'Recovered an interrupted transaction. Run this action again to refresh the preview.'
    }
    if ((Get-NexusHash $ledgerPath) -ne $initialLedgerHash) { throw 'Installation ledger changed concurrently. Rerun to refresh preview.' }
    $tx = [guid]::NewGuid().ToString('N')
    $txDir = Join-Path $stateRoot "transaction-$tx"
    [void][IO.Directory]::CreateDirectory($txDir)
    $journal = [pscustomobject]@{id=$tx; ops=@(); dirs=@()}
    Save-NexusJson $journalPath $journal
    try {
        $mutations = 0
        foreach ($item in $changes) {
            $actual = Get-NexusHash $item.path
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
            $state.games = @($state.games | Where-Object { $_.exe -ine $exe }) +
                [pscustomobject]@{exe=$exe; config=$plan.config; addonDir=$plan.addonDir; host=$layer.Path; paths=$paths}
        } else {
            $state.games = @($state.games | Where-Object { $_.exe -ine $exe })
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
        Write-Host "$Action completed. Existing Vulkan host and registration were not modified."
    } catch {
        if ([IO.File]::Exists($journalPath)) {
            Undo-NexusFiles $journal
            Remove-NexusRollbackBackups $stateRoot $journal
            [IO.File]::Delete($journalPath)
        }
        throw
    }
} finally { $lock.Dispose() }
