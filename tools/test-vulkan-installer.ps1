[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$PackageDirectory,
    [Parameter(Mandatory)][string]$OfficialHostDll,
    [Parameter(Mandatory)][string]$LegacyAddonPath,
    [string]$OutputDirectory,
    [string]$TestGameExe = 'build/Release/embed_file.exe'
)
# Runs only the packaged CLI against an explicitly isolated read-only
# layer-discovery store. The game executable is a synthetic fixture, never run.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project-paths.ps1')
$package = (Resolve-Path -LiteralPath $PackageDirectory).Path
$official = (Resolve-Path -LiteralPath $OfficialHostDll).Path
$legacyAddon = (Resolve-Path -LiteralPath $LegacyAddonPath).Path
$exeSource = (Resolve-Path -LiteralPath (Join-Path $repo $TestGameExe)).Path
if (-not $OutputDirectory) { $OutputDirectory = 'tmp/vulkan-installer-tests-' + [guid]::NewGuid().ToString('N') }
$root = Resolve-NexusProjectPath -Root $repo -Path $OutputDirectory
if (-not $root.StartsWith((Join-Path $repo 'tmp') + '\', [StringComparison]::OrdinalIgnoreCase) -or
    (Test-Path -LiteralPath $root)) { throw 'Choose a new directory under project tmp/.' }
$winps = Join-Path $env:SystemRoot 'System32/WindowsPowerShell/v1.0/powershell.exe'
$beforeTemp = @($env:TEMP,$env:TMP,$env:TMPDIR)
$environmentNames = @('RESHADE_BASE_PATH_OVERRIDE','DISABLE_VK_LAYER_reshade_1','VK_IMPLICIT_LAYER_PATH','VK_ADD_IMPLICIT_LAYER_PATH','VK_LOADER_LAYERS_DISABLE')
$environmentBefore = @{}
foreach ($name in $environmentNames) { $environmentBefore[$name] = [Environment]::GetEnvironmentVariable($name,'Process') }
$results = [Collections.Generic.List[object]]::new()
$script:passed = 0
$script:cliNumber = 0
function Assert-InstallerTest([bool]$Condition,[string]$Message) {
    if (-not $Condition) { throw $Message }
    $script:passed++
}
function New-Directory([string]$Path) {
    [void][IO.Directory]::CreateDirectory($Path)
    return $Path
}
function Write-Text([string]$Path,[string]$Text) {
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($Path))
    [IO.File]::WriteAllText($Path,$Text,[Text.UTF8Encoding]::new($false))
}
function Get-Hash([string]$Path) {
    if (-not [IO.File]::Exists($Path)) { return $null }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}
function Snapshot-Tree([string]$Path) {
    $inventory = @()
    if (Test-Path -LiteralPath $Path) {
        $inventory = @(Get-ChildItem -LiteralPath $Path -Recurse -Force -File | Sort-Object FullName |
            ForEach-Object { [IO.Path]::GetRelativePath($Path,$_.FullName) + '=' + (Get-Hash $_.FullName) })
    }
    return $inventory -join [Environment]::NewLine
}
function Get-Ledger([string]$Store) {
    $path = Join-Path $Store 'state/ledger.json'
    if (-not (Test-Path -LiteralPath $path)) { return @{games=@();files=@()} }
    return Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
}
function Read-GameCount([string]$Store) { return @( (Get-Ledger $Store).games ).Count }
function New-Scenario([string]$Name) {
    $path = New-Directory (Join-Path $root $Name)
    $store = New-Directory (Join-Path $path 'test-store')
    $gameRoot = New-Directory (Join-Path $path 'games')
    $hostRoot = New-Directory (Join-Path $path 'borrowed-host')
    $hostFile = Join-Path $hostRoot 'ReShade64.dll'
    Copy-Item -LiteralPath $official -Destination $hostFile
    Copy-Item -LiteralPath (Join-Path $package 'Vulkan/ReShade64.json') -Destination (Join-Path $hostRoot 'ReShade64.json')
    $untouched = Join-Path $path 'unrelated'
    Write-Text (Join-Path $untouched 'marker.txt') 'unchanged unrelated file'
    return [pscustomobject]@{root=$path;store=$store;games=$gameRoot;host=$hostFile;hostDir=$hostRoot;unrelated=$untouched}
}
function New-Game($Scenario,[string]$Name,[string]$Ini = $null) {
    $dir = New-Directory (Join-Path $Scenario.games $Name)
    $exe = Join-Path $dir 'game-x64.exe'
    Copy-Item -LiteralPath $exeSource -Destination $exe
    Write-Text (Join-Path $dir 'dxgi.dll') 'unrelated pre-existing DXGI proxy'
    Write-Text (Join-Path $dir 'save.dat') 'unrelated original save'
    if ($null -ne $Ini -and $Ini -ne '') { Write-Text (Join-Path $dir 'ReShade.ini') $Ini }
    return [pscustomobject]@{dir=$dir;exe=$exe}
}
function Set-TestLayers($Scenario,[object[]]$Layers) {
    # Only this file supplies the test discovery layer inventory.
    $json = ConvertTo-Json -InputObject @($Layers) -Depth 8
    Write-Text (Join-Path $Scenario.store 'layers.json') $json
}
function Layer($Scenario,[int]$Value=0,[string]$Manifest=(Join-Path $Scenario.hostDir 'ReShade64.json')) {
    return [pscustomobject]@{Manifest=$Manifest;Enabled=($Value -eq 0);Source='HKCU'}
}
function Invoke-Installer($Scenario,$Game,[string]$Action,[bool]$Success,[string]$Case,[string[]]$Extra=@(),
                          [string]$PackageRoot=$script:fixturePackage,[switch]$CmdWrapper) {
    $script:cliNumber++
    $log = Join-Path $root ('cli-{0:00}-{1}.log' -f $script:cliNumber,$Case)
    $inventory = Snapshot-Tree $Scenario.hostDir
    $untouched = Snapshot-Tree $Scenario.unrelated
    $registry = Get-Hash (Join-Path $Scenario.store 'layers.json')
    $args = @('-NoLogo','-NoProfile','-ExecutionPolicy','Bypass','-NonInteractive','-File',
        (Join-Path $PackageRoot 'Vulkan/Manage.ps1'),'-Action',$Action,
        '-GameExe',$Game.exe,'-Yes','-TestStoreRoot',$Scenario.store) + $Extra
    # Explicit TestStoreRoot, all fixture paths under D:/project/tmp; no real layer writes.
    $oldLayerFile = $env:NR_NEXUS_TEST_LAYER_FILE
    $oldModulePath = $env:PSModulePath
    try {
        $env:NR_NEXUS_TEST_LAYER_FILE = Join-Path $Scenario.store 'layers.json'
        if ($CmdWrapper) {
            # Launch the actual packaged .cmd from a PowerShell 7 parent whose
            # module path deliberately excludes Windows PowerShell modules.
            # The batch entry must establish the built-in module path itself.
            $env:PSModulePath = New-Directory (Join-Path $root 'isolated-parent-modules')
            $wrapper = Join-Path $PackageRoot ("Vulkan/$Action.cmd")
            $wrapperArgs = @('-GameExe',$Game.exe,'-Yes','-TestStoreRoot',$Scenario.store) + $Extra
            $cli = & $wrapper @wrapperArgs 2>&1
        } else {
            $cli = & $winps @args 2>&1
        }
        $code = $LASTEXITCODE
    } finally {
        $env:PSModulePath = $oldModulePath
        $env:NR_NEXUS_TEST_LAYER_FILE = $oldLayerFile
    }
    $cli | Out-String | Set-Content -LiteralPath $log -Encoding utf8
    $results.Add([pscustomobject]@{Case=$Case;Action=$Action;ExpectedSuccess=$Success;ExitCode=$code;Log=$log;Entry=$(if ($CmdWrapper) { "$Action.cmd" } else { 'Manage.ps1' })})
    Assert-InstallerTest (($code -eq 0) -eq $Success) "$Case returned unexpected exit code $code. $log"
    if (-not $Success) {
        $reasons = @{
            'missing-layer'='No installed x64 ReShade Vulkan layer found'; 'disabled-layer'='layer registration is disabled';
            'environment-disabled'='disabled by DISABLE_VK_LAYER_reshade_1'; 'unknown-layer'='compatibility not established';
            'multiple-layer'='Multiple ReShade Vulkan manifests found'; 'payload-conflict'='Conflicting file';
            'partial-failure'='Injected test failure'; 'legacy-no-consent'='requires explicit -UpgradeExisting';
            'legacy-failure'='Injected test failure'; 'unknown-upgrade'='Conflicting file'
        }
        if ($reasons.ContainsKey($Case)) {
            Assert-InstallerTest (($cli | Out-String) -match [regex]::Escape($reasons[$Case])) "$Case failed for the wrong reason; $log"
        }
    }
    Assert-InstallerTest ((Snapshot-Tree $Scenario.hostDir) -ceq $inventory) "$Case altered the borrowed host"
    Assert-InstallerTest ((Snapshot-Tree $Scenario.unrelated) -ceq $untouched) "$Case altered unrelated data"
    Assert-InstallerTest ((Get-Hash (Join-Path $Scenario.store 'layers.json')) -ceq $registry) "$Case modified simulated registry"
}
function New-ReducedPackage([string]$Name,[bool]$Upgrade=$false) {
    # Installer accepts a hash-bound payload manifest, so most cases can use a
    # deliberately small package instead of repeatedly copying all model DLLs.
    # Actual ZIP inventory is checked separately by run-package-tests.ps1.
    $dir = New-Directory (Join-Path $root $Name)
    $vulkan = New-Directory (Join-Path $dir 'Vulkan')
    foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $package 'Vulkan') -File |
        Where-Object {$_.Name -ne 'PAYLOAD.json'})) {
        Copy-Item -LiteralPath $file.FullName -Destination $vulkan
    }
    # Replace only the registration enumeration provider in the isolated
    # fixture; actual manifest parsing, effective-layer selection, identity
    # validation, and installer CLI remain production code.
    $discovery = Join-Path $vulkan 'FindLayer.ps1'
    $provider = @"

function Get-NexusVulkanRegistrations {
    if (-not `$env:NR_NEXUS_TEST_LAYER_FILE) { throw 'Test fixture requires its isolated registry inventory.' }
    `$decoded = Get-Content -LiteralPath `$env:NR_NEXUS_TEST_LAYER_FILE -Raw | ConvertFrom-Json
    foreach (`$item in `$decoded) { `$item }
}
"@
    [IO.File]::AppendAllText($discovery,$provider,[Text.UTF8Encoding]::new($false))
    Copy-Item -LiteralPath (Join-Path $package 'dxgi.dll') -Destination (Join-Path $dir 'dxgi.dll')
    Copy-Item -LiteralPath (Join-Path $package 'renodx-dlss5.addon64') -Destination $dir
    [void](New-Directory (Join-Path $dir 'NR-Nexus'))
    Write-Text (Join-Path $dir 'NR-Nexus/VERSION.txt') $(if ($Upgrade) {'fixture version 2'} else {'fixture version 1'})
    Write-Text (Join-Path $dir 'NR-Nexus/fixture-payload.dat') $(if ($Upgrade) {'new fixture payload'} else {'fixture payload'})
    $manifest = @('renodx-dlss5.addon64','NR-Nexus/VERSION.txt','NR-Nexus/fixture-payload.dat' |
        ForEach-Object { [pscustomobject]@{path=$_;sha256=(Get-Hash (Join-Path $dir $_))} })
    Write-Text (Join-Path $vulkan 'PAYLOAD.json') (ConvertTo-Json -InputObject $manifest)
    return $dir
}
function Assert-Installed($Game,[string]$AddonDirectory=$Game.dir,[string]$PackageRoot=$script:fixturePackage) {
    foreach ($entry in @(Get-Content -LiteralPath (Join-Path $PackageRoot 'Vulkan/PAYLOAD.json') -Raw | ConvertFrom-Json)) {
        Assert-InstallerTest ((Get-Hash (Join-Path $AddonDirectory $entry.path)) -ieq $entry.sha256) "Installed file hash differs: $($entry.path)"
    }
    Assert-InstallerTest ([IO.File]::Exists((Join-Path $Game.dir 'ReShade.ini'))) 'ReShade.ini absent after install'
}
try {
    [void](New-Directory $root)
    $env:TEMP=$env:TMP=$env:TMPDIR=(New-Directory (Join-Path $root 'temp'))
    foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name,$null,'Process') }
    Write-Host "cwd=$repo output=$root TEMP=$env:TEMP TMP=$env:TMP TMPDIR=$env:TMPDIR"
    Assert-InstallerTest ((& $winps -NoLogo -NoProfile -Command '$PSVersionTable.PSVersion.ToString()') -like '5.1.*') 'Windows PowerShell 5.1 is required'
    $script:fixturePackage = New-ReducedPackage 'package-fixture'
    $upgradePackage = New-ReducedPackage 'package-upgrade' $true

    Assert-InstallerTest ($PSVersionTable.PSVersion.Major -ge 7) 'CMD wrapper regression requires a PowerShell 7 parent'
    $scenario = New-Scenario 'cmd-wrapper'
    $game = New-Game $scenario 'game with spaces'
    Set-TestLayers $scenario @((Layer $scenario))
    $baseline = Snapshot-Tree $game.dir
    $modulePathBefore = $env:PSModulePath
    Invoke-Installer $scenario $game 'Install' $true 'wrapper-install' @() $script:fixturePackage -CmdWrapper
    Assert-Installed $game
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 1) 'Install.cmd failed to record the game'
    Invoke-Installer $scenario $game 'Uninstall' $true 'wrapper-uninstall' @() $script:fixturePackage -CmdWrapper
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Uninstall.cmd did not restore the fixture'
    Assert-InstallerTest ($env:PSModulePath -ceq $modulePathBefore) 'Parent process module path was not restored'

    $scenario = New-Scenario 'missing'
    $game = New-Game $scenario 'fixture'
    Set-TestLayers $scenario @()
    $baseline = Snapshot-Tree $game.dir
    Invoke-Installer $scenario $game 'Install' $false 'missing-layer'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Missing layer changed a game or ledger'

    $scenario = New-Scenario 'disabled'
    $game = New-Game $scenario 'fixture'
    Set-TestLayers $scenario @((Layer $scenario 1))
    $baseline = Snapshot-Tree $game.dir
    Invoke-Installer $scenario $game 'Install' $false 'disabled-layer'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Disabled layer changed a game or ledger'

    $scenario = New-Scenario 'environment-disabled'
    $game = New-Game $scenario 'fixture'
    Set-TestLayers $scenario @((Layer $scenario))
    $baseline = Snapshot-Tree $game.dir
    try {
        $env:DISABLE_VK_LAYER_reshade_1 = '1'
        Invoke-Installer $scenario $game 'Install' $false 'environment-disabled'
    } finally { $env:DISABLE_VK_LAYER_reshade_1 = $null }
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Environment-disabled layer changed a game or ledger'

    $scenario = New-Scenario 'unknown'
    $game = New-Game $scenario 'fixture'
    Write-Text $scenario.host 'Unknown host payload'
    Set-TestLayers $scenario @((Layer $scenario))
    $baseline = Snapshot-Tree $game.dir
    Invoke-Installer $scenario $game 'Install' $false 'unknown-layer'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Unknown layer changed a game or ledger'

    $scenario = New-Scenario 'multiple'
    $game = New-Game $scenario 'fixture'
    $other = New-Directory (Join-Path $scenario.root 'other-host')
    Copy-Item -LiteralPath $official -Destination (Join-Path $other 'ReShade64.dll')
    Copy-Item -LiteralPath (Join-Path $package 'Vulkan/ReShade64.json') -Destination (Join-Path $other 'ReShade64.json')
    $otherBefore = Snapshot-Tree $other
    Set-TestLayers $scenario @((Layer $scenario),(Layer $scenario 0 (Join-Path $other 'ReShade64.json')))
    $baseline = Snapshot-Tree $game.dir
    Invoke-Installer $scenario $game 'Install' $false 'multiple-layer'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Snapshot-Tree $other) -ceq $otherBefore -and
        (Read-GameCount $scenario.store) -eq 0) 'Multiple layers changed a game, host or ledger'

    $scenario = New-Scenario 'compatible'
    $a = New-Game $scenario 'game A'
    $b = New-Game $scenario 'game B'
    Set-TestLayers $scenario @((Layer $scenario))
    $aBefore = Snapshot-Tree $a.dir
    $bBefore = Snapshot-Tree $b.dir
    Invoke-Installer $scenario $a 'Install' $true 'preview-only' @('-WhatIf')
    Assert-InstallerTest ((Snapshot-Tree $a.dir) -ceq $aBefore -and (Read-GameCount $scenario.store) -eq 0) 'Preview wrote files or ledger'
    Invoke-Installer $scenario $a 'Install' $true 'first-game'
    Assert-Installed $a
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 1) 'First game was not recorded exactly once'
    $installedA = Snapshot-Tree $a.dir
    Invoke-Installer $scenario $a 'Install' $true 'repeat-install'
    Assert-InstallerTest ((Snapshot-Tree $a.dir) -ceq $installedA -and (Read-GameCount $scenario.store) -eq 1) 'Repeated install duplicated or altered files'
    Invoke-Installer $scenario $b 'Install' $true 'second-game'
    Assert-Installed $b
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 2) 'Second game not recorded'
    Assert-InstallerTest ((Snapshot-Tree $a.dir) -ceq $installedA) 'Installing game B changed game A'
    Invoke-Installer $scenario $a 'Install' $true 'owned-upgrade' @() $upgradePackage
    Assert-Installed $a $a.dir $upgradePackage
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 2) 'Upgrade duplicated reference'
    Invoke-Installer $scenario $a 'Uninstall' $true 'first-uninstall'
    Assert-InstallerTest ((Snapshot-Tree $a.dir) -ceq $aBefore -and (Read-GameCount $scenario.store) -eq 1) 'Uninstall did not restore first game'
    Assert-Installed $b
    Invoke-Installer $scenario $b 'Uninstall' $true 'last-uninstall'
    Assert-InstallerTest ((Snapshot-Tree $b.dir) -ceq $bBefore -and (Read-GameCount $scenario.store) -eq 0) 'Last uninstall did not restore second game'

    $scenario = New-Scenario 'shared-addons'
    $shared = New-Directory (Join-Path $scenario.root 'shared addons')
    $ini = "[ADDON]" + [Environment]::NewLine + "AddonPath=$shared" + [Environment]::NewLine + "[GENERAL]" + [Environment]::NewLine + "PresetPath=original.ini"
    $a = New-Game $scenario 'one' $ini
    $b = New-Game $scenario 'two' $ini
    $aBefore = Snapshot-Tree $a.dir
    $bBefore = Snapshot-Tree $b.dir
    Set-TestLayers $scenario @((Layer $scenario))
    $borrowed = Join-Path $shared 'renodx-dlss5.addon64'
    Copy-Item -LiteralPath (Join-Path $script:fixturePackage 'renodx-dlss5.addon64') -Destination $borrowed
    $sharedBefore = Snapshot-Tree $shared
    Invoke-Installer $scenario $a 'Install' $true 'shared-first'
    Invoke-Installer $scenario $b 'Install' $true 'shared-second'
    Assert-Installed $a $shared
    Assert-InstallerTest ((Snapshot-Tree $a.dir) -ceq $aBefore -and (Snapshot-Tree $b.dir) -ceq $bBefore) 'Existing configuration or DXGI was altered'
    Invoke-Installer $scenario $a 'Uninstall' $true 'shared-uninstall-one'
    Assert-Installed $b $shared
    Invoke-Installer $scenario $b 'Uninstall' $true 'shared-uninstall-last'
    Assert-InstallerTest ((Snapshot-Tree $shared) -ceq $sharedBefore -and (Read-GameCount $scenario.store) -eq 0) 'Shared payload or borrowed file ownership incorrect'

    $scenario = New-Scenario 'conflict'
    $game = New-Game $scenario 'fixture'
    Write-Text (Join-Path $game.dir 'renodx-dlss5.addon64') 'unrelated conflicting addon'
    Set-TestLayers $scenario @((Layer $scenario))
    $baseline = Snapshot-Tree $game.dir
    Invoke-Installer $scenario $game 'Install' $false 'payload-conflict'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Conflicting file was changed'

    Invoke-Installer $scenario $game 'Install' $false 'unknown-upgrade' @('-UpgradeExisting')
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline) 'Upgrade opt-in overwrote an unknown add-on'

    $scenario = New-Scenario 'legacy-upgrade'
    $game = New-Game $scenario 'fixture' "[ADDON]`r`n[GENERAL]`r`nPresetPath=OriginalPreset.ini"
    $legacyPath = Join-Path $game.dir 'renodx-dlss5.addon64'
    Copy-Item -LiteralPath $legacyAddon -Destination $legacyPath
    $oldHash = Get-Hash $legacyPath
    $baseline = Snapshot-Tree $game.dir
    Set-TestLayers $scenario @((Layer $scenario))
    Invoke-Installer $scenario $game 'Install' $true 'legacy-preview' @('-WhatIf')
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Legacy preview changed files'
    Invoke-Installer $scenario $game 'Install' $false 'legacy-no-consent'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Legacy upgrade was not explicitly authorized'
    Invoke-Installer $scenario $game 'Install' $false 'legacy-failure' @('-UpgradeExisting','-TestFailAfter','1')
    Assert-InstallerTest ((Get-Hash $legacyPath) -eq $oldHash -and (Snapshot-Tree $game.dir) -ceq $baseline -and
        (Read-GameCount $scenario.store) -eq 0) 'Failure did not restore original legacy add-on'
    Invoke-Installer $scenario $game 'Install' $true 'legacy-authorized' @('-UpgradeExisting')
    Assert-Installed $game
    $record = @((Get-Ledger $scenario.store).files | Where-Object { $_.path -eq $legacyPath })[0]
    Assert-InstallerTest ($record.originalHash -eq $oldHash -and (Get-Hash $record.originalBackup) -eq $oldHash) 'Original legacy add-on backup not recorded and verified'
    Invoke-Installer $scenario $game 'Uninstall' $true 'legacy-uninstall'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Uninstall did not restore the legacy add-on and original files'
    Invoke-Installer $scenario $game 'Install' $true 'legacy-reinstall' @('-UpgradeExisting')
    $record = @((Get-Ledger $scenario.store).files | Where-Object { $_.path -eq $legacyPath })[0]
    $backupPath = $record.originalBackup
    Write-Text $legacyPath 'player edited replacement after installation'
    $edited = Get-Hash $legacyPath
    Invoke-Installer $scenario $game 'Uninstall' $true 'legacy-player-edit-uninstall'
    Assert-InstallerTest ((Get-Hash $legacyPath) -eq $edited -and (Get-Hash $backupPath) -eq $oldHash) 'Modified replacement or original backup lost during uninstall'
    $scenario = New-Scenario 'rollback'
    $game = New-Game $scenario 'fixture'
    Set-TestLayers $scenario @((Layer $scenario))
    $baseline = Snapshot-Tree $game.dir
    Invoke-Installer $scenario $game 'Install' $false 'partial-failure' @('-TestFailAfter','2')
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Interrupted operation did not roll back'
    Invoke-Installer $scenario $game 'Install' $true 'retry-after-rollback'
    Assert-Installed $game
    Invoke-Installer $scenario $game 'Uninstall' $true 'retry-uninstall'
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline) 'Failed transaction recovery left game changes'

    $scenario = New-Scenario 'player-edit'
    $game = New-Game $scenario 'fixture'
    Set-TestLayers $scenario @((Layer $scenario))
    Invoke-Installer $scenario $game 'Install' $true 'player-edit-install'
    $iniPath = Join-Path $game.dir 'ReShade.ini'
    $payloadPath = Join-Path $game.dir 'NR-Nexus/fixture-payload.dat'
    Write-Text $iniPath '[GENERAL]'
    Write-Text $payloadPath 'player changed installed payload'
    $iniHash = Get-Hash $iniPath
    $payloadHash = Get-Hash $payloadPath
    Invoke-Installer $scenario $game 'Uninstall' $true 'player-edit-uninstall'
    Assert-InstallerTest ((Get-Hash $iniPath) -eq $iniHash -and (Get-Hash $payloadPath) -eq $payloadHash) 'Uninstall removed player edits'
    Assert-InstallerTest (-not (Test-Path -LiteralPath (Join-Path $game.dir 'renodx-dlss5.addon64'))) 'Uninstall left untouched owned add-on'
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 0) 'Player edits kept a stale game reference'
    Write-Host "PASS Vulkan installer: $script:passed assertions, $($results.Count) WinPS CLI invocations"
} finally {
    if (Test-Path -LiteralPath $root) {
        @{assertions=$script:passed;invocations=$results.ToArray();utc=[DateTime]::UtcNow.ToString('o')} |
            ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $root 'results.json') -Encoding utf8
    }
    foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name,$environmentBefore[$name],'Process') }
    $env:TEMP,$env:TMP,$env:TMPDIR=$beforeTemp
}
