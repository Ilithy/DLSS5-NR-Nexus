# Inspect the standard 64-bit ReShade Setup registration without loading a DLL.
function Get-NexusVulkanRegistrations {
    $subkey = 'SOFTWARE\Khronos\Vulkan\ImplicitLayers'
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    try { $elevated = (New-Object Security.Principal.WindowsPrincipal($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) }
    finally { $identity.Dispose() }
    foreach ($hive in @('LocalMachine', 'CurrentUser')) {
        if ($elevated -and $hive -eq 'CurrentUser') { continue }
        $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]$hive,[Microsoft.Win32.RegistryView]::Registry64)
        try {
            $key = $base.OpenSubKey($subkey, $false)
            if (!$key) { continue }
            try {
                foreach ($path in $key.GetValueNames()) {
                    if (![IO.Path]::IsPathRooted($path) -or [IO.Path]::GetExtension($path) -ine '.json') { continue }
                    [pscustomobject]@{ Manifest=$path; Source=$hive; Enabled=($key.GetValueKind($path) -eq 'DWord' -and $key.GetValue($path) -eq 0) }
                }
            } finally { $key.Dispose() }
        } finally { $base.Dispose() }
    }
}

function Test-NexusPreviousGameLoad([string]$GameExe, $HostInfo) {
    $log = Join-Path ([IO.Path]::GetDirectoryName($GameExe)) 'ReShade.log'
    if (!$HostInfo.FileVersion -or ![IO.File]::Exists($log) -or
        [IO.File]::GetLastWriteTimeUtc($HostInfo.Path) -gt [IO.File]::GetLastWriteTimeUtc($log)) { return $false }
    # Require the selected EXE, current DLL and version in one actual host session.
    $same = $false; $loading = $false; $registered = $false
    foreach ($line in [IO.File]::ReadLines($log)) {
        if ($line -match "Initializing crosire's ReShade version '([^']+)' \((\d+)-bit\) loaded from '(.*?)' into '(.*?)' \(") {
            $same = $Matches[1] -eq $HostInfo.FileVersion -and $Matches[2] -eq '64' -and
                    $Matches[3] -ieq $HostInfo.Path -and $Matches[4] -ieq $GameExe
            $loading = $false; $registered = $false
        } elseif ($same -and $line -match "Loading add-on from '(.*?)'") {
            $loading = [IO.Path]::GetFileName($Matches[1]) -ieq 'renodx-dlss5.addon64'
        } elseif ($same -and $loading -and $line -match 'Registered add-on "NR Nexus" v[\d.]+ using ReShade API version (\d+)') {
            $registered = [int]$Matches[1] -ge 18; $loading = $false
        }
    }
    return $same -and $registered
}

function Find-NexusVulkanHost([string]$GameExe, [string]$PackageVulkan) {
    $repair = 'Run the official ReShade Setup with full add-on support (https://reshade.me/#download), select the game EXE and Vulkan, then run Install again. Setup manages a shared layer; this installer does not change it.'
    foreach ($var in @('VK_IMPLICIT_LAYER_PATH','VK_ADD_IMPLICIT_LAYER_PATH')) {
        if ([Environment]::GetEnvironmentVariable($var)) { throw "Custom Vulkan layer discovery via $var. Cannot establish the active system installation. No files changed." }
    }
    foreach ($pattern in ([string]$env:VK_LOADER_LAYERS_DISABLE -split ',')) {
        if ($pattern -and ($pattern -in '~all~','~implicit~' -or 'VK_LAYER_reshade' -like $pattern)) {
            throw "ReShade is disabled by the Vulkan loader settings. No files changed."
        }
    }
    $found = @{}
    foreach ($reg in @(Get-NexusVulkanRegistrations)) {
        $file = [string]$reg.Manifest
        try { $json = [IO.File]::ReadAllText($file) | ConvertFrom-Json -ErrorAction Stop }
        catch {
            if ([IO.Path]::GetFileName($file) -ieq 'ReShade64.json') { throw "Cannot read ReShade layer manifest: $file. $repair" }
            continue
        }
        $layer = $json.PSObject.Properties['layer']
        if (!$layer -or !$layer.Value.PSObject.Properties['name'] -or $layer.Value.name -cne 'VK_LAYER_reshade') {
            if ([IO.Path]::GetFileName($file) -ieq 'ReShade64.json') { throw "Unexpected ReShade layer manifest: $file. $repair" }
            continue
        }
        $layer = $layer.Value
        if (!$reg.Enabled) { throw "ReShade layer registration is disabled: $file. $repair" }
        if ($layer.PSObject.Properties['disable_environment']) {
            foreach ($flag in $layer.disable_environment.PSObject.Properties) {
                if ([Environment]::GetEnvironmentVariable($flag.Name) -ceq [string]$flag.Value) { throw "ReShade is disabled by $($flag.Name). No files changed." }
            }
        }
        if (!$layer.PSObject.Properties['library_path'] -or !$layer.library_path -or $layer.type -cne 'GLOBAL') { throw "Unexpected ReShade layer manifest: $file. $repair" }
        $dll = [string]$layer.library_path
        if (![IO.Path]::IsPathRooted($dll)) { $dll = Join-Path ([IO.Path]::GetDirectoryName($file)) $dll }
        $found[$file] = [pscustomobject]@{Path=[IO.Path]::GetFullPath($dll); Manifest=$file; Source=$reg.Source; Evidence=$null}
    }
    if ($found.Count -eq 0) { throw [System.Management.Automation.ItemNotFoundException]::new("No installed x64 ReShade Vulkan layer found. $repair") }
    if ($found.Count -ne 1) { throw "Multiple ReShade Vulkan manifests found. Resolve the conflict with ReShade Setup before continuing. No files changed." }
    $record = @($found.Values)[0]
    $identity = Test-NexusReShadeHost -HostDll $record.Path -PackageVulkan $PackageVulkan
    if ($identity.Compatible -or $identity.Status -eq 'PackageConsistent') { $record.Evidence = $identity.Reason }
    elseif ($identity.Status -eq 'Unknown' -and (Test-NexusPreviousGameLoad $GameExe $identity)) { $record.Evidence = 'This host and version previously registered NR Nexus in the selected x64 game.' }
    else { throw "Full add-on compatibility not established for $($record.Path). $repair" }
    return $record
}
