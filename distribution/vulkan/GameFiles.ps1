# Game-file ownership and rollback for Vulkan installation.
Set-StrictMode -Version Latest

function Get-NexusHash([string]$Path) {
    if (-not [IO.File]::Exists($Path)) { return $null }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Get-NexusFullPath([string]$Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if ($full.StartsWith('\\') -or $full.Substring(2).Contains(':')) { throw "Unsupported path: $full" }
    # Reject junctions/symlinks along the resolved path; ownership must be unambiguous.
    $probe = $full
    while ($probe) {
        if (Test-Path -LiteralPath $probe) {
            if ((Get-Item -LiteralPath $probe -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Reparse point requires manual installation: $probe"
            }
        }
        $parent = [IO.Path]::GetDirectoryName($probe)
        if ($parent -eq $probe) { break }
        $probe = $parent
    }
    return $full
}

function Assert-NexusGameExe([string]$Path) {
    $exe = Get-NexusFullPath $Path
    if (-not [IO.File]::Exists($exe) -or [IO.Path]::GetExtension($exe) -ine '.exe') { throw "Select the actual game EXE: $exe" }
    $stream = [IO.File]::OpenRead($exe)
    $reader = New-Object IO.BinaryReader($stream)
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d -or $stream.Length -lt 64) { throw 'Not a Windows executable.' }
        $stream.Position = 60
        $peOffset = $reader.ReadInt32()
        if ($peOffset -lt 0 -or $peOffset -gt ($stream.Length - 6)) { throw 'Invalid PE header.' }
        $stream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) { throw 'This Vulkan installer supports x64 game executables only.' }
    } finally { $reader.Dispose() }
    return $exe
}


function Get-NexusLegacyAddon([string]$Path, [string]$Incoming) {
    if ([IO.Path]::GetFileName($Path) -ine 'renodx-dlss5.addon64' -or -not [IO.File]::Exists($Path)) { return $null }
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    if ($info.ProductName -cne 'NR Nexus' -or $info.FileDescription -cne 'DLSS Neural Rendering Add-on for RenoDX' -or
        $info.OriginalFilename -ine 'renodx-dlss5.addon64' -or $info.ProductVersion -notmatch '^(\d+\.\d+\.\d+)(?:-dev\.\d+)?$') { return $null }
    $oldVersion = [version]$Matches[1]
    $newInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($Incoming)
    if ($newInfo.ProductName -cne 'NR Nexus' -or $newInfo.OriginalFilename -ine 'renodx-dlss5.addon64' -or
        $newInfo.ProductVersion -notmatch '^(\d+\.\d+\.\d+)(?:-dev\.\d+)?$' -or $oldVersion -ge [version]$Matches[1]) { return $null }
    $file = [IO.File]::OpenRead($Path)
    $reader = New-Object IO.BinaryReader($file)
    try {
        if ($file.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5a4d) { return $null }
        $file.Position = 60
        $offset = $reader.ReadInt32()
        if ($offset -lt 0 -or $offset -gt ($file.Length - 24)) { return $null }
        $file.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) { return $null }
        $file.Position = $offset + 22
        if (-not ($reader.ReadUInt16() -band 0x2000)) { return $null }
    } finally { $reader.Dispose() }
    return $info.ProductVersion
}

function Get-NexusIniValue([string]$Path, [string]$Section, [string]$Key) {
    if (-not [IO.File]::Exists($Path)) { return $null }
    $active = $false
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        if ($line -match '^\s*\[([^\]]+)\]\s*$') { $active = $Matches[1] -ieq $Section; continue }
        if ($active -and $line -match ('^\s*' + [regex]::Escape($Key) + '\s*=(.*)$')) {
            return $Matches[1].Trim().Replace(',,', ',')
        }
    }
    return $null
}

function Get-NexusGamePlan([string]$Exe, [string]$HostDll, [string]$PackageRoot) {
    $gameDir = [IO.Path]::GetDirectoryName($Exe)
    $hostDir = [IO.Path]::GetDirectoryName($HostDll)
    $base = $gameDir
    $localIni = Join-Path $gameDir 'ReShade.ini'
    $override = Get-NexusIniValue $localIni 'INSTALL' 'BasePath'
    if (-not $override) { $override = $env:RESHADE_BASE_PATH_OVERRIDE }
    if ($override) {
        if (-not [IO.Path]::IsPathRooted($override)) { $override = Join-Path $hostDir $override }
        $override = Get-NexusFullPath $override
        if ([IO.Directory]::Exists($override)) { $base = $override }
    }
    $ini = Get-NexusFullPath (Join-Path $base 'ReShade.ini')
    $addonDir = $base
    $addonPath = Get-NexusIniValue $ini 'ADDON' 'AddonPath'
    if ($addonPath) {
        if ([IO.Path]::IsPathRooted($addonPath)) { $addonDir = $addonPath }
        else { $addonDir = Join-Path $base $addonPath }
    }
    $addonDir = Get-NexusFullPath $addonDir
    $manifestPath = Join-Path $PackageRoot 'Vulkan/PAYLOAD.json'
    $manifest = ConvertFrom-Json -InputObject (Get-Content -LiteralPath $manifestPath -Raw)
    $items = @()
    $seen = @{}
    foreach ($entry in $manifest) {
        $relative = [string]$entry.path
        if ($relative -notmatch '^(renodx-dlss5\.addon64|NR-Nexus/[A-Za-z0-9_. /-]+)$' -or
            @($relative.Split('/') | Where-Object { $_ -in @('', '.', '..') -or $_.EndsWith('.') -or $_.EndsWith(' ') }).Count) {
            throw "Unexpected payload path: $relative"
        }
        if ($seen.ContainsKey($relative)) { throw "Duplicate payload: $relative" }
        $seen[$relative] = $true
        $source = Get-NexusFullPath (Join-Path $PackageRoot $relative)
        $destination = Get-NexusFullPath (Join-Path $addonDir $relative)
        if ($entry.sha256 -notmatch '^[0-9a-fA-F]{64}$' -or (Get-NexusHash $source) -ine $entry.sha256) { throw "Payload verification failed: $relative" }
        $items += [pscustomobject]@{path=$destination; source=$source; hash=[string]$entry.sha256; ini=$false}
    }
    if (-not $seen.ContainsKey('renodx-dlss5.addon64') -or -not $seen.ContainsKey('NR-Nexus/VERSION.txt')) { throw 'Incomplete Nexus payload.' }
    if (-not [IO.File]::Exists($ini)) {
        $bytes = [Text.Encoding]::UTF8.GetBytes("[ADDON]" + [Environment]::NewLine)
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = ([BitConverter]::ToString($sha.ComputeHash($bytes))).Replace('-', '') } finally { $sha.Dispose() }
        $items += [pscustomobject]@{path=$ini; source=$null; hash=$hash; ini=$true}
    } else {
        $items += [pscustomobject]@{path=$ini; source=$null; hash=(Get-NexusHash $ini); ini=$true}
    }
    return [pscustomobject]@{exe=$Exe; config=$ini; addonDir=$addonDir; items=@($items)}
}

function Save-NexusJson([string]$Path, $Data) {
    $temp = "$Path.new"
    [IO.File]::WriteAllText($temp, ($Data | ConvertTo-Json -Depth 12), (New-Object Text.UTF8Encoding($false)))
    if ([IO.File]::Exists($Path)) { [IO.File]::Replace($temp,$Path,"$Path.old"); [IO.File]::Delete("$Path.old") }
    else { [IO.File]::Move($temp,$Path) }
}

function Add-NexusDirectories([string]$Directory, $State, $Journal, [string]$JournalPath) {
    $missing = @()
    while (-not [IO.Directory]::Exists($Directory)) { $missing = @($Directory) + $missing; $Directory = [IO.Path]::GetDirectoryName($Directory) }
    foreach ($dir in $missing) {
        $Journal.dirs = @($Journal.dirs) + $dir
        Save-NexusJson $JournalPath $Journal
        [void][IO.Directory]::CreateDirectory($dir)
        $State.dirs = @($State.dirs) + $dir
    }
}

function Undo-NexusFiles($Journal) {
    $ops = @($Journal.ops)
    [array]::Reverse($ops)
    foreach ($op in $ops) {
        $actual = Get-NexusHash $op.path
        if ($op.before -and (Get-NexusHash $op.backup) -ieq $op.before) {
            if (-not $actual -or $actual -ieq $op.after) {
                [IO.File]::Copy($op.backup,$op.path,$true)
            } elseif ($actual -ine $op.before) { Write-Warning "Preserved changed file: $($op.path)" }
        } elseif (-not $op.before -and $actual -and $actual -ieq $op.after) {
            [IO.File]::Delete($op.path)
        } elseif ($actual -and $actual -ine $op.before) { Write-Warning "Preserved changed file: $($op.path)" }
    }
    foreach ($dir in @($Journal.dirs | Sort-Object Length -Descending)) {
        if ([IO.Directory]::Exists($dir) -and -not @(Get-ChildItem -LiteralPath $dir -Force).Count) { [IO.Directory]::Delete($dir) }
    }
}

function Invoke-NexusFileMutation($State, $Journal, [string]$JournalPath, [string]$TxDir, $Item, [bool]$Remove) {
    $path = Get-NexusFullPath $Item.path
    $before = Get-NexusHash $path
    $restore = $Remove -and $Item.PSObject.Properties['originalHash'] -and $Item.originalHash
    if ($restore -and (Get-NexusHash $Item.originalBackup) -ne $Item.originalHash) { throw "Original legacy backup missing or changed: $($Item.originalBackup)" }
    $after = if ($restore) { $Item.originalHash } elseif ($Remove) { $null } else { $Item.hash }
    if ($before -eq $after) { return }
    $backup = $null
    if ($before) {
        $backup = Join-Path $TxDir ("backup-" + [guid]::NewGuid().ToString('N'))
        [IO.File]::Copy($path,$backup)
        if ((Get-NexusHash $backup) -ne $before) { throw "File changed during backup: $path" }
    }
    $Journal.ops = @($Journal.ops) + [pscustomobject]@{path=$path; before=$before; after=$after; backup=$backup}
    Save-NexusJson $JournalPath $Journal
    if ((Get-NexusHash $path) -ne $before) { throw "File changed: $path" }
    if ($Remove -and -not $restore) { [IO.File]::Delete($path); return }
    Add-NexusDirectories ([IO.Path]::GetDirectoryName($path)) $State $Journal $JournalPath
    # Stage in the target directory for an atomic rename, also on another volume.
    $stage = Join-Path ([IO.Path]::GetDirectoryName($path)) ('.nexus-stage-' + [guid]::NewGuid().ToString('N'))
    try {
        if ($restore) { [IO.File]::Copy($Item.originalBackup,$stage) }
        elseif ($Item.ini) {
            $content = [Text.Encoding]::UTF8.GetBytes("[ADDON]" + [Environment]::NewLine)
            [IO.File]::WriteAllBytes($stage,$content)
        } else { [IO.File]::Copy($Item.source,$stage) }
        if ((Get-NexusHash $stage) -ne $after -or (Get-NexusHash $path) -ne $before) {
            throw "Staged hash or destination changed: $path"
        }
        if ($before) {
            [IO.File]::Replace($stage,$path,"$stage.old")
            if ((Get-NexusHash "$stage.old") -ne $before) { throw "Replaced file changed during transaction: $path. Latest original saved at $stage.old" }
            [IO.File]::Delete("$stage.old")
        } else { [IO.File]::Move($stage,$path) }
        if ((Get-NexusHash $path) -ne $after) { throw "Installed payload hash mismatch: $path" }
    } finally {
        if ([IO.File]::Exists($stage)) { [IO.File]::Delete($stage) }
    }
}
