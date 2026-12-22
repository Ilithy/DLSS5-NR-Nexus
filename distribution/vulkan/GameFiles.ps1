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


# Exact immutable component identities from independently SHA-256 verified
# public GitHub release archives. No local installed metadata is trusted.
# v0.9.0 NR-Nexus-v0.9.0-5c00a7a8-windows-x64.zip archive SHA-256 083099171D54E03153390B66F1166441C02355E4C7FC1C12373F9D7AB4B4D416
# v1.7.0 NR-Nexus-v1.7.0-2dfb3d4a-windows-x64.zip archive SHA-256 175E86AB71B7D2F5C5DB6F15BDFAF9D9F8A95208ECEA163C6DE4CADFF9ECB1B6
# v1.8.0 NR-Nexus-v1.8.0-f2ef2e4a-windows-x64.zip archive SHA-256 B64F1789CFC8D55877A27CB1FAC0F7C28EC6C2112F1169C8484173650D80974F
function Get-NexusKnownReleaseComponent([string]$Relative, [string]$Hash) {
    $index = @'
NR-Nexus/DEPENDENCIES.json|3EDF1EE75EB9F7272582E36BB7CC9D6BB72CF9D8616FE265C364C39DEAD405BA|1.7.0
NR-Nexus/DEPENDENCIES.json|CCDDDD085FCCB562715E379A94295CC509D149044601A1516E2BCB07894A4FA0|1.8.0
NR-Nexus/VERSION.txt|ADDD6CF6CCC2718437B75264A50F4D87E7BB45BCD01E5F60E4B0DDCAFA9130C1|1.8.0
NR-Nexus/VERSION.txt|B4E8A66AA40F10BB0138520BB7476B7508BE3F072D78EBB356907CF29A923269|1.7.0
NR-Nexus/WinPixEventRuntime.dll|81ADCFD8253C3489BE720DA7E30F16004DC9A1F02A8B418C6C3AEF4993032E6D|1.7.0, 1.8.0
NR-Nexus/libxell.dll|D2030DCD694FDA8F2EC7E044B13E6DB8F0B56D4BA9113A5EFAD334E3F3DED8C7|1.7.0, 1.8.0
NR-Nexus/libxess_fg.dll|EC5E0C65E075570C6EDE72618BB666D0BE0C2E10B2EA9762C0FE8CB8E375AB27|1.7.0, 1.8.0
NR-Nexus/msvcp140.dll|0F885B509A685D2BBFA652FED26B5FB31D88FBDAB0A978C641D1C7B8AA460AA9|1.7.0, 1.8.0
NR-Nexus/msvcp140_1.dll|BFAD5AEF4C63A669E3C140655CDFDF395B6C979B400A447BD5DCB65ED8826C3D|1.7.0, 1.8.0
NR-Nexus/nexus-ffx-dx12.dll|12A5081257EC95B0B53AD51B4A87FB3C03F97FE0BBB59F9496968F8D50EF93A6|1.7.0, 1.8.0
NR-Nexus/nexus-temporal.dll|6B41CE2109370D7475F5D4F8F2389E5E93B62334D6DCAD0A4AA43A3CCCB2A6BB|1.7.0
NR-Nexus/nexus-temporal.dll|DEC3E7B0F56608F111312283DFF64B396D3AA7C5892D25478D865DF6D1ABD876|1.8.0
NR-Nexus/nvidia-vfg/nvvfx/libs/NVCVImage.dll|689A64586C804468127647B7ED24ACC36A9A9780502FFE95AD11AA4FE3286A39|1.7.0, 1.8.0
NR-Nexus/nvidia-vfg/nvvfx/libs/NVVideoEffects.dll|C6B042FC57BDB6BEA88C9C52CB951582377D3F1643ACF52A52D197195A1EA8F4|1.7.0, 1.8.0
NR-Nexus/nvidia-vfg/nvvfx/libs/cudart64_12.dll|663B5FE65AA6C654B8B085A879F49DEB19F2CB033B8F2FF8DFFD06CDEFE0D1DB|1.7.0, 1.8.0
NR-Nexus/nvidia-vfg/nvvfx/libs/nvVFXVideoFrameGeneration.dll|270CF4FFF9329908F9770D306CB51B910EE04323AF5520CD02A98A2E22ABA795|1.7.0, 1.8.0
NR-Nexus/nvidia-vfg/nvvfx/libs/nvngxruntime.dll|D2DBD1993000A2EED2C7AD8CD417FFC738EA180003DAACF190E737121869D637|1.7.0, 1.8.0
NR-Nexus/nvngx_dlss.dll|D00B5B0AB29C3CA101B70C3A5ECB3A01B7EF33766A3383A28A18623083E6123E|1.7.0, 1.8.0
NR-Nexus/nvngx_dlssnr.dll|CDFA6C1EC784867182164C7836F324F087B5C9F374D0C9FE46F54999FEABF3ED|1.7.0, 1.8.0
NR-Nexus/nvngx_vsr.dll|0CC98643A76C05CA6D73EC81A898D545B18E5C080667D72854A1BFAEBD56E1ED|1.8.0
NR-Nexus/streamline/3rd-party-licenses.md|CB251639994465F31D2178C16ACEDF1FF4F9CEF1C370A09782ED36D4C86C1DCA|1.7.0, 1.8.0
NR-Nexus/streamline/license.txt|7B6F23E7D6F3AD6292F9308D2B42CDC3D82AE4E9B2ABB55F230279D83BEDD43D|1.7.0, 1.8.0
NR-Nexus/streamline/nvngx_dlss.license.txt|3027F23CA5A46DD9CB8183FBD522983A86F64D7DAAC5982912BF9F214671F294|1.7.0, 1.8.0
NR-Nexus/streamline/nvngx_dlssg.dll|8D59D49B36410DD6B62FEF2503A5871D347415BD85D943FA0848563A95DD50C7|1.7.0, 1.8.0
NR-Nexus/streamline/reflex.license.txt|EBF83C07FB3B2939908C3795D887AFDE3161C89A28BA391724EFC784CE1BDABE|1.7.0, 1.8.0
NR-Nexus/streamline/sl.common.dll|38EEA3B4209AFC455636EA372B5933D65FCC13BECEC6C84D101DCFC4D8648F75|1.7.0, 1.8.0
NR-Nexus/streamline/sl.dlss_g.dll|3ED9538DF724993BEA8A050195A6A78B9C8C8A566D5B05ADE477AAB3C390E90F|1.7.0, 1.8.0
NR-Nexus/streamline/sl.interposer.dll|B1D7395AEBD7B9722841D64DCF7433680020B6A8E421F851C16D5BA0C2182EDF|1.7.0, 1.8.0
NR-Nexus/streamline/sl.pcl.dll|5698C38E722318681F215C9FE68E45B9BEDD51378ACC699D8EEE26E961E57770|1.7.0, 1.8.0
NR-Nexus/streamline/sl.reflex.dll|443577E869352436FF7EC8F4D9C90418D3E95368436CE219261E0F4F07A38122|1.7.0, 1.8.0
NR-Nexus/vcruntime140.dll|D5E4D9A3E835FA679450145D6A7D94E36573A509317111904D9B3712C30D9066|1.7.0, 1.8.0
NR-Nexus/vcruntime140_1.dll|1F2D41C4AA5DB0BC33EBF7B66D72943A817D7CE6CBE880502A9403823633093F|1.7.0, 1.8.0
NR-Nexus/xefg_cuda_layers.fatbin|F62B452413629C2C813E2107FA094A4540E900633B36D4BE083CADA691DFD351|1.7.0, 1.8.0
renodx-dlss5.addon64|2145C2F3B8F863CD5CEC7ED118B16892C4F1795C0AE8F4160F2DBE758AA2DB03|0.9.0
renodx-dlss5.addon64|593426BC68854C8F794E53E6C45623BD39F23D6D18F2FCE169EF033BBAE2F4E3|1.7.0
renodx-dlss5.addon64|E45EB500D373E568AB131BD1BEBAAA275795F4F4B85C02954B0D24CC14EFC9E3|1.8.0
'@
    foreach ($line in $index -split '\r?\n') {
        $fields = $line.Split('|')
        if ($fields[0] -ceq $Relative -and $fields[1] -ieq $Hash) { return $fields[2] }
    }
    return $null
}

function Get-NexusIniValue([string]$Path, [string]$Section, [string]$Key, [switch]$AsList) {
    if (-not [IO.File]::Exists($Path)) { return $null }
    $active = $false
    foreach ($line in [IO.File]::ReadAllLines($Path)) {
        if ($line -match '^\s*\[([^\]]+)\]\s*$') { $active = $Matches[1] -ieq $Section; continue }
        if ($active -and $line -match ('^\s*' + [regex]::Escape($Key) + '\s*=(.*)$')) {
            if ($AsList) {
                # ReShade escapes literal commas in a list as ",,".
                foreach ($entry in $Matches[1].Trim().Replace(',,', [string][char]0).Split(',')) {
                    $entry.Replace([string][char]0, ',')
                }
                continue
            }
            return $Matches[1].Trim().Replace(',,', ',')
        }
    }
    if (-not $AsList) { return $null }
}

function Get-NexusEffectDestination([string]$Base, [string]$Ini) {
    # The runtime defaults to the base directory. ReShade Setup normally
    # configures the Shaders directory instead. Never write to arbitrary paths
    # from the player's INI, or install two markers when both paths are active.
    $paths = Get-NexusIniValue $Ini 'GENERAL' 'EffectSearchPaths' -AsList
    if ($null -eq $paths) { $paths = '.' }
    $standard = Join-Path $Base 'reshade-shaders/Shaders'
    $targets = @()
    foreach ($path in $paths) {
        $dir = ($path.Replace('/', '\') -replace '\\\*\*$', '').TrimEnd('\')
        if ($dir -eq '.' -or $dir -eq $Base.TrimEnd('\')) {
            $targets += Join-Path $Base 'NR Nexus.fx'
            if ($path.EndsWith('**')) {
                # A recursive base search already sees a marker in Shaders.
                $targets = @((Join-Path $Base 'NR Nexus.fx'), (Join-Path $standard 'NR Nexus.fx'))
                break
            }
        } elseif ($dir -in 'reshade-shaders\Shaders', '.\reshade-shaders\Shaders', $standard) {
            $targets += Join-Path $standard 'NR Nexus.fx'
        }
    }
    $targets = @($targets | Select-Object -Unique)
    $existing = @($targets | Where-Object { [IO.File]::Exists($_) })
    if ($existing.Count -eq 1) { return $existing[0] }
    if (-not $existing.Count -and $targets.Count) { return $targets[0] }
    return $null
}

function Get-NexusGamePlan([string]$Exe, [string]$HostDll, [string]$PackageRoot, [string]$Mode = "Vulkan") {
    $gameDir = [IO.Path]::GetDirectoryName($Exe)
    $hostDir = [IO.Path]::GetDirectoryName($HostDll)
    $base = if ($Mode -eq "DX") { $hostDir } else { $gameDir }
    $localIni = Join-Path $gameDir 'ReShade.ini'
    $override = Get-NexusIniValue $localIni 'INSTALL' 'BasePath'

    if ($override) {
        if (-not [IO.Path]::IsPathRooted($override)) { $override = Join-Path $hostDir $override }
        $override = Get-NexusFullPath $override
        if ([IO.Directory]::Exists($override)) { $base = $override } else { $override = $null }
    }
    if (-not $override -and $env:RESHADE_BASE_PATH_OVERRIDE) {
        $environmentBase = $env:RESHADE_BASE_PATH_OVERRIDE
        if (-not [IO.Path]::IsPathRooted($environmentBase)) { $environmentBase = Join-Path $hostDir $environmentBase }
        $environmentBase = Get-NexusFullPath $environmentBase
        if ([IO.Directory]::Exists($environmentBase)) { $base = $environmentBase }
    }
    $ini = Get-NexusFullPath (Join-Path $base 'ReShade.ini')
    $disabled = Get-NexusIniValue $ini 'ADDON' 'DisabledAddons'
    $addonName = 'renodx-dlss5.addon64'
    if ($disabled -match '(?:^|,)\s*NR Nexus\s*(?:,|$)' -or $disabled -match ('@' + [regex]::Escape($addonName) + '(?:,|$)')) {
        throw "NR Nexus is disabled in $ini. Enable the add-on in ReShade before installing."
    }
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
    $effectEntry = 'reshade-shaders/Shaders/NR Nexus.fx'
    $effectNotice = ''
    foreach ($entry in $manifest) {
        $relative = [string]$entry.path
        if (($relative -cne $effectEntry -and $relative -ne $addonName -and $relative -notmatch '^NR-Nexus/[A-Za-z0-9_. /-]+$') -or
            @($relative.Split('/') | Where-Object { $_ -in @('', '.', '..') -or $_.EndsWith('.') -or $_.EndsWith(' ') }).Count) {
            throw "Unexpected payload path: $relative"
        }
        if ($seen.ContainsKey($relative)) { throw "Duplicate payload: $relative" }
        $seen[$relative] = $true
        $source = Get-NexusFullPath (Join-Path $PackageRoot $relative)
        if ($entry.sha256 -notmatch '^[0-9a-fA-F]{64}$' -or (Get-NexusHash $source) -ine $entry.sha256) { throw "Payload verification failed: $relative" }
        if ($relative -ceq $effectEntry) {
            $effectPath = Get-NexusEffectDestination $base $ini
            if (-not $effectPath) {
                $effectNotice = 'NR Nexus.fx was skipped. To sort Present NR, place one copy in a ReShade effect search path.'
                continue
            }
            $destination = Get-NexusFullPath $effectPath
        } else {
            $destination = Get-NexusFullPath (Join-Path $addonDir $relative)
        }
        $items += [pscustomobject]@{path=$destination; source=$source; relative=$relative; hash=[string]$entry.sha256; ini=$false}
    }
    if (-not $seen.ContainsKey($addonName) -or -not $seen.ContainsKey('NR-Nexus/VERSION.txt')) { throw 'Incomplete Nexus payload.' }
    if (-not [IO.File]::Exists($ini)) {
        $bytes = [Text.Encoding]::UTF8.GetBytes("[ADDON]" + [Environment]::NewLine)
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $hash = ([BitConverter]::ToString($sha.ComputeHash($bytes))).Replace('-', '') } finally { $sha.Dispose() }
        $items += [pscustomobject]@{path=$ini; source=$null; hash=$hash; ini=$true}
    } else {
        $items += [pscustomobject]@{path=$ini; source=$null; hash=(Get-NexusHash $ini); ini=$true}
    }
    return [pscustomobject]@{exe=$Exe; config=$ini; addonDir=$addonDir; items=@($items); effectNotice=$effectNotice}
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

# Only remove a hash-verified backup actually owned by this installer, and
# only after the last reference is gone. Never recursively delete a directory.
function Remove-NexusVerifiedBackup([string]$StateRoot, [string]$Backup, [string]$Hash) {
    if (-not $Backup -or -not $Hash) { return }
    $full = Get-NexusFullPath $Backup
    $directory = [IO.Path]::GetDirectoryName($full)
    if ([IO.Path]::GetDirectoryName($directory) -ine $StateRoot -or
        [IO.Path]::GetFileName($directory) -notmatch '^transaction-[a-f0-9]{32}$' -or
        [IO.Path]::GetFileName($full) -notmatch '^backup-[a-f0-9]{32}$') {
        Write-Warning "Backup is outside installer ownership, preserved: $Backup"
        return
    }
    if ((Get-NexusHash $full) -ne $Hash) {
        Write-Warning "Backup missing or changed, preserved: $Backup"
        return
    }
    [IO.File]::Delete($full)
    if (-not @(Get-ChildItem -LiteralPath $directory -Force).Count) { [IO.Directory]::Delete($directory) }
}

function Remove-NexusRollbackBackups([string]$StateRoot, $Journal) {
    foreach ($op in @($Journal.ops)) {
        if ($op.backup -and $op.before -and (Get-NexusHash $op.path) -eq $op.before) {
            Remove-NexusVerifiedBackup $StateRoot $op.backup $op.before
        }
    }
    $dir = Join-Path $StateRoot ("transaction-" + $Journal.id)
    if ($Journal.id -match '^[a-f0-9]{32}$' -and [IO.Directory]::Exists($dir) -and
        -not @(Get-ChildItem -LiteralPath $dir -Force).Count) { [IO.Directory]::Delete($dir) }
}

# DX is a borrowed-host path only. Never place or rename a graphics proxy.
function Find-NexusDirectXHost([string]$GameExe, [string]$PackageVulkan) {
    $dir = [IO.Path]::GetDirectoryName($GameExe)
    $found = @()
    $other = @()
    foreach ($name in @('dxgi.dll','d3d11.dll','d3d12.dll','d3d10.dll','d3d9.dll','opengl32.dll','dinput8.dll','ddraw.dll','ReShade64.dll','ReShade.dll')) {
        $dll = Join-Path $dir $name
        if (-not [IO.File]::Exists($dll)) { continue }
        $identity = Test-NexusReShadeHost -HostDll (Get-NexusFullPath $dll) -PackageVulkan $PackageVulkan
        try { $loaded = Test-NexusPreviousGameLoad $GameExe $identity } catch { $loaded = $false }
        $compatible = $identity.Compatible -or $identity.Status -eq 'PackageConsistent'
        # A non-proxy DLL sitting next to a game is not a configured host by
        # itself; require evidence it actually loaded in the selected game.
        $nonProxy = $name -in 'ReShade64.dll','ReShade.dll'
        if (($compatible -and (-not $nonProxy -or $loaded)) -or ($identity.Status -eq 'Unknown' -and $loaded)) {
            $found += [pscustomobject]@{Path=$identity.Path; Evidence=$identity.Reason; PreviouslyLoaded=$loaded}
        } else {
            # Product metadata is a display hint only, never compatibility evidence.
            $productName = $null
            try {
                if ((Get-Item -LiteralPath $dll).VersionInfo.ProductName -ieq 'OptiScaler') { $productName = 'OptiScaler' }
            } catch { }
            $other += [pscustomobject]@{path=$identity.Path;sha256=$identity.Sha256;reason=$identity.Reason;productName=$productName}
        }
    }
    if ($found.Count -gt 1) { throw 'Multiple compatible graphics hosts found. Resolve the host conflict before continuing.' }
    if ($found.Count -eq 0 -and -not $other.Count) {
        throw [System.Management.Automation.ItemNotFoundException]::new('No compatible DirectX ReShade host found. Install full add-on ReShade using its official setup, then refresh.')
    }
    if ($found.Count -eq 0 -or ($other.Count -and -not $found[0].PreviouslyLoaded)) {
        $labels = @($other | ForEach-Object { if ($_.productName) { "$($_.productName) ($($_.path))" } else { $_.path } })
        throw "Existing graphics proxy has unverified full add-on compatibility or no independently verified ReShade load: $($labels -join ', '). Existing files left unchanged."
    }
    $selected = $found[0]
    if ($other.Count) { $selected.Evidence += '; independently loaded in the selected game; other existing proxies will be preserved.' }
    $selected | Add-Member -NotePropertyName ProtectedProxies -NotePropertyValue @($other)
    return $selected
}

function Get-NexusLedgerMode($Game) {
    if ($Game.PSObject.Properties['mode']) { return $Game.mode }
    return 'Vulkan'
}

# Read ACLs without creating a probe file. The result is advisory: filesystem
# policy and concurrent changes can still reject a later transaction.
function Get-NexusPathAccess([string]$Path) {
    $probe = $Path
    while (-not (Test-Path -LiteralPath $probe)) { $probe = [IO.Path]::GetDirectoryName($probe) }
    try {
        $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
        try {
            $principal = [Security.Principal.WindowsPrincipal]::new($identity)
            $allowed = [Security.AccessControl.FileSystemRights]0
            $denied = [Security.AccessControl.FileSystemRights]0
            foreach ($rule in (Get-Acl -LiteralPath $probe).GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
                if ($rule.PropagationFlags -band [Security.AccessControl.PropagationFlags]::InheritOnly) { continue }
                if ($rule.IdentityReference -ne $identity.User -and -not $principal.IsInRole($rule.IdentityReference)) { continue }
                if ($rule.AccessControlType -eq 'Deny') { $denied = $denied -bor $rule.FileSystemRights }
                else { $allowed = $allowed -bor $rule.FileSystemRights }
            }
            $required = [Security.AccessControl.FileSystemRights]::Modify
            if (($denied -band $required) -or ($allowed -band $required) -ne $required) {
                return [pscustomobject]@{path=$Path; access='NeedsPermission'; reason="Current account lacks modify rights in $probe"}
            }
            if ([IO.File]::Exists($Path) -and ((Get-Item -LiteralPath $Path).Attributes -band [IO.FileAttributes]::ReadOnly)) {
                return [pscustomobject]@{path=$Path; access='Blocked'; reason='Existing file is read-only'}
            }
            return [pscustomobject]@{path=$Path; access='Writable'; reason='Current account has modify rights'}
        } finally { $identity.Dispose() }
    } catch { return [pscustomobject]@{path=$Path; access='Unknown'; reason=$_.Exception.Message} }
}

function Get-NexusPlanToken($Data) {
    $bytes = [Text.Encoding]::UTF8.GetBytes((ConvertTo-Json -InputObject $Data -Depth 16 -Compress))
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return ([BitConverter]::ToString($sha.ComputeHash($bytes))).Replace('-', '') } finally { $sha.Dispose() }
}

# New journals identify the selected game and mode. A legacy uncommitted
# journal is only recoverable here if its exact paths belong to this plan.
function Test-NexusPendingScope($Pending,[string]$Exe,[string]$Mode,[string[]]$AllowedPaths) {
    if ($Pending.PSObject.Properties['exe']) {
        return $Pending.exe -ieq $Exe -and (Get-NexusLedgerMode $Pending) -eq $Mode
    }
    foreach ($op in @($Pending.ops)) {
        if ($op.path -notin $AllowedPaths) { return $false }
    }
    foreach ($dir in @($Pending.dirs)) {
        $prefix = $dir.TrimEnd('\') + '\'
        if (-not @($AllowedPaths | Where-Object { $_.StartsWith($prefix,[StringComparison]::OrdinalIgnoreCase) }).Count) { return $false }
    }
    return $true
}