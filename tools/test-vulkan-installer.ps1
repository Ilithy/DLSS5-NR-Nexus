[CmdletBinding(DefaultParameterSetName='Reduced')]
param(
    [Parameter(Mandatory,ParameterSetName='Reduced')][string]$PackageDirectory,
    [Parameter(Mandatory)][string]$OfficialHostDll,
    [Parameter(Mandatory,ParameterSetName='Reduced')][string]$LegacyAddonPath,
    [Parameter(Mandatory,ParameterSetName='FullLegacy')][string]$LegacyPackageZip,
    [Parameter(Mandatory,ParameterSetName='FullLegacy')][string]$CandidatePackageZip,
    [switch]$WorkingEngine,
    [switch]$StructuredOnly,
    [string]$OptiScalerFixtureDll,
    [string]$Official690FixtureDll,
    [string]$OutputDirectory,
    [string]$TestGameExe = 'build/Release/embed_file.exe'
)
# Runs only the packaged CLI against an explicitly isolated read-only
# layer-discovery store. The game executable is a synthetic fixture, never run.
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $repo 'tests/test-support.ps1')
$package = if ($PackageDirectory) { (Resolve-Path -LiteralPath $PackageDirectory).Path } else { $null }
$official = (Resolve-Path -LiteralPath $OfficialHostDll).Path
$legacyAddon = if ($LegacyAddonPath) { (Resolve-Path -LiteralPath $LegacyAddonPath).Path } else { $null }
$legacyZip = if ($LegacyPackageZip) { (Resolve-Path -LiteralPath $LegacyPackageZip).Path } else { $null }
$candidateZip = if ($CandidatePackageZip) { (Resolve-Path -LiteralPath $CandidatePackageZip).Path } else { $null }
$script:fullReceipt = $null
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
$fixtureRoots = [Collections.Generic.List[string]]::new()
$outcome = 'Failed'
function Assert-InstallerTest([bool]$Condition,[string]$Message) {
    if (-not $Condition) { throw $Message }
    $script:passed++
}
function Register-FixtureRoot([string]$Path) {
    $owned = Resolve-NexusProjectPath -Root $repo -Path $Path
    if (-not $owned.StartsWith($root + '\',[StringComparison]::OrdinalIgnoreCase) -or (Test-Path -LiteralPath $owned)) {
        throw 'Fixture root must be a fresh path inside this test run.'
    }
    $fixtureRoots.Add($owned)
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
    $path = Join-Path $root $Name
    Register-FixtureRoot $path
    [void](New-Directory $path)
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
            'full-legacy-no-consent'='requires explicit -UpgradeExisting'; 'full-legacy-failure'='Injected test failure';
            'full-legacy-tainted'='Conflicting file'
        }
        if ($reasons.ContainsKey($Case)) {
            Assert-InstallerTest (($cli | Out-String) -match [regex]::Escape($reasons[$Case])) "$Case failed for the wrong reason; $log"
        }
    }
    Assert-InstallerTest ((Snapshot-Tree $Scenario.hostDir) -ceq $inventory) "$Case altered the borrowed host"
    Assert-InstallerTest ((Snapshot-Tree $Scenario.unrelated) -ceq $untouched) "$Case altered unrelated data"
    Assert-InstallerTest ((Get-Hash (Join-Path $Scenario.store 'layers.json')) -ceq $registry) "$Case modified simulated registry"
}
function Add-FixtureDiscovery([string]$VulkanDirectory) {
    # Replace only the registration enumeration provider in the isolated
    # fixture; actual manifest parsing, effective-layer selection, identity
    # validation, and installer CLI remain production code.
    $discovery = Join-Path $VulkanDirectory 'FindLayer.ps1'
    $provider = @"

function Get-NexusVulkanRegistrations {
    if (-not `$env:NR_NEXUS_TEST_LAYER_FILE) { throw 'Test fixture requires its isolated registry inventory.' }
    `$decoded = Get-Content -LiteralPath `$env:NR_NEXUS_TEST_LAYER_FILE -Raw | ConvertFrom-Json
    foreach (`$item in `$decoded) { `$item }
}
"@
    [IO.File]::AppendAllText($discovery,$provider,[Text.UTF8Encoding]::new($false))
}
function New-ReducedPackage([string]$Name,[bool]$Upgrade=$false) {
    # Installer accepts a hash-bound payload manifest, so most cases can use a
    # deliberately small package instead of repeatedly copying all model DLLs.
    # Actual ZIP inventory is checked separately by run-package-tests.ps1.
    $dir = Join-Path $root $Name
    Register-FixtureRoot $dir
    [void](New-Directory $dir)
    $vulkan = New-Directory (Join-Path $dir 'Vulkan')
    foreach ($file in @(Get-ChildItem -LiteralPath (Join-Path $package 'Vulkan') -File |
        Where-Object {$_.Name -ne 'PAYLOAD.json' -and (-not $WorkingEngine -or $_.Name -ne 'ReShade64.dll')})) {
        Copy-Item -LiteralPath $file.FullName -Destination $vulkan
    }
    if ($WorkingEngine) {
        foreach ($file in @('Manage.ps1','GameFiles.ps1','Layer.ps1','FindLayer.ps1')) {
            Copy-Item -LiteralPath (Join-Path $repo "distribution/vulkan/$file") -Destination $vulkan -Force
        }
        Write-Text (Join-Path $vulkan 'Compatibility.ini') "[cs2.exe]`r`nBanned=1"
    }
    Add-FixtureDiscovery $vulkan
    Copy-Item -LiteralPath (Join-Path $package 'dxgi.dll') -Destination (Join-Path $dir 'dxgi.dll')
    Copy-Item -LiteralPath (Join-Path $package 'renodx-dlss5.addon64') -Destination $dir
    [void](New-Directory (Join-Path $dir 'NR-Nexus'))
    Write-Text (Join-Path $dir 'NR-Nexus/VERSION.txt') $(if ($Upgrade) {'fixture version 2'} else {'fixture version 1'})
    Write-Text (Join-Path $dir 'NR-Nexus/fixture-payload.dat') $(if ($Upgrade) {'new fixture payload'} else {'fixture payload'})
    $files = @('renodx-dlss5.addon64','NR-Nexus/VERSION.txt','NR-Nexus/fixture-payload.dat')
    if ($WorkingEngine -or (Test-Path -LiteralPath (Join-Path $package 'reshade-shaders/Shaders/NR Nexus.fx') -PathType Leaf)) {
        [void](New-Directory (Join-Path $dir 'reshade-shaders/Shaders'))
        Write-Text (Join-Path $dir 'reshade-shaders/Shaders/NR Nexus.fx') 'fixture effect'
        $files += 'reshade-shaders/Shaders/NR Nexus.fx'
    }
    $manifest = @($files |
        ForEach-Object { [pscustomobject]@{path=$_;sha256=(Get-Hash (Join-Path $dir $_))} })
    Write-Text (Join-Path $vulkan 'PAYLOAD.json') (ConvertTo-Json -InputObject $manifest)
    return $dir
}
function Assert-Installed($Game,[string]$AddonDirectory=$Game.dir,[string]$PackageRoot=$script:fixturePackage) {
    foreach ($entry in @(Get-Content -LiteralPath (Join-Path $PackageRoot 'Vulkan/PAYLOAD.json') -Raw | ConvertFrom-Json)) {
        $destination = if ($entry.path -ceq 'reshade-shaders/Shaders/NR Nexus.fx') { Join-Path $Game.dir 'NR Nexus.fx' } else { Join-Path $AddonDirectory $entry.path }
        Assert-InstallerTest ((Get-Hash $destination) -ieq $entry.sha256) "Installed file hash differs: $($entry.path)"
    }
    Assert-InstallerTest ([IO.File]::Exists((Join-Path $Game.dir 'ReShade.ini'))) 'ReShade.ini absent after install'
}
function Expand-InstallerFixture([string]$Zip,[string]$Destination) {
    # Independent writable fixture: installation and discovery intentionally modify this copy.
    [void](New-Directory $Destination)
    $archive = [IO.Compression.ZipFile]::OpenRead($Zip)
    try {
        $rootPrefix = [IO.Path]::GetFullPath($Destination).TrimEnd('\') + '\'
        $seen = @{}
        foreach ($entry in $archive.Entries) {
            $relative = $entry.FullName.Replace('/','\')
            $path = [IO.Path]::GetFullPath((Join-Path $Destination $relative))
            if ([IO.Path]::IsPathRooted($relative) -or -not $path.StartsWith($rootPrefix,[StringComparison]::OrdinalIgnoreCase)) {
                throw "Unsafe ZIP entry: $relative"
            }
            if ($entry.Name -eq '') { [void](New-Directory $path); continue }
            if ($seen.ContainsKey($path)) { throw "Duplicate ZIP entry: $relative" }
            $seen[$path] = $true
            [void](New-Directory ([IO.Path]::GetDirectoryName($path)))
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$path,$false)
        }
        return $seen.Count
    } finally { $archive.Dispose() }
}
function Invoke-FullLegacyPackageTest {
    $oldHash = Get-Hash $legacyZip
    $newHash = Get-Hash $candidateZip
    $prior = switch ($oldHash) {
        '175E86AB71B7D2F5C5DB6F15BDFAF9D9F8A95208ECEA163C6DE4CADFF9ECB1B6' { '1.7.0' }
        'B64F1789CFC8D55877A27CB1FAC0F7C28EC6C2112F1169C8484173650D80974F' { '1.8.0' }
        default { throw 'Full legacy fixture must be an authenticated public v1.7.0 or v1.8.0 package.' }
    }
    Assert-InstallerTest ($prior -in @('1.7.0','1.8.0')) 'Prior ZIP provenance'
    $script:package = Join-Path $root 'full-candidate-package'
    Register-FixtureRoot $script:package
    $newFiles = Expand-InstallerFixture $candidateZip $script:package
    $scriptInputs = @(Get-ChildItem -LiteralPath (Join-Path $script:package 'Vulkan') -File |
        Where-Object Extension -in @('.ps1','.cmd') | ForEach-Object {[pscustomobject]@{path=$_.Name;sha256=(Get-Hash $_.FullName)}})
    foreach ($file in $scriptInputs | Where-Object path -in @('Manage.ps1','GameFiles.ps1','FindLayer.ps1','Layer.ps1','Install.cmd','Uninstall.cmd')) {
        Assert-InstallerTest ((Get-Hash (Join-Path $repo ('distribution/vulkan/' + $file.path))) -eq $file.sha256) "Candidate script does not match working source: $($file.path)"
    }
    Add-FixtureDiscovery (Join-Path $script:package 'Vulkan')
    $script:fixturePackage = $script:package
    $scenario = New-Scenario 'full-package-upgrade'
    $gameDir = Join-Path $scenario.games 'full prior package'
    $oldFiles = Expand-InstallerFixture $legacyZip $gameDir
    $game = [pscustomobject]@{dir=$gameDir;exe=(Join-Path $gameDir 'game-x64.exe')}
    Copy-Item -LiteralPath $exeSource -Destination $game.exe
    Write-Text (Join-Path $game.dir 'ReShade.ini') (@('[ADDON]','[GENERAL]','PresetPath=OriginalPreset.ini') -join [Environment]::NewLine)
    Write-Text (Join-Path $game.dir 'save.dat') 'unrelated original save'
    Write-Text (Join-Path $game.dir 'OriginalPreset.ini') 'unrelated original preset'
    Set-TestLayers $scenario @((Layer $scenario))
    $baseline = Snapshot-Tree $game.dir
    $manifest = @(Get-Content -LiteralPath (Join-Path $script:package 'Vulkan/PAYLOAD.json') -Raw | ConvertFrom-Json)
    $replacements = [Collections.Generic.List[object]]::new()
    $newPayload = @()
    $borrowedPayload = @()
    foreach ($entry in $manifest) {
        $sourcePath = Join-Path $script:package $entry.path
        $newPayloadHash = Get-Hash $sourcePath
        Assert-InstallerTest ($newPayloadHash -eq $entry.sha256) "Candidate manifest hash mismatch: $($entry.path)"
        $oldPayloadHash = Get-Hash (Join-Path $game.dir $entry.path)
        if (-not $oldPayloadHash) { $newPayload += $entry.path; continue }
        if ($oldPayloadHash -eq $newPayloadHash) { $borrowedPayload += $entry.path; continue }
        $replacements.Add([pscustomobject]@{path=$entry.path;oldSha256=$oldPayloadHash;newSha256=$newPayloadHash})
    }
    $expected = @('NR-Nexus/nexus-temporal.dll','NR-Nexus/VERSION.txt','renodx-dlss5.addon64')
    if ($prior -eq '1.7.0') { $expected += 'NR-Nexus/DEPENDENCIES.json' }
    $actual = @($replacements | ForEach-Object path | Sort-Object)
    Assert-InstallerTest ($replacements.Count -eq $expected.Count -and
        @(Compare-Object -ReferenceObject ($expected | Sort-Object) -DifferenceObject $actual).Count -eq 0) 'Unexpected set of differences between complete legacy and current payloads'
    $script:fullReceipt = [ordered]@{
        priorVersion=$prior;oldZipSha256=$oldHash;candidateZipSha256=$newHash;oldFiles=$oldFiles;candidateFiles=$newFiles;installerInputs=$scriptInputs;
        replacements=$replacements.ToArray();replacementCount=$replacements.Count;newPayload=$newPayload;borrowedPayload=$borrowedPayload;
        restoredReplacementCount=0;removedBackupCount=0;addedPayloadRemovedCount=0;playerEditOriginalBackupPreserved=$false
    }
    Invoke-Installer $scenario $game 'Install' $true 'full-legacy-preview' @('-WhatIf') $script:package -CmdWrapper
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Full package preview mutated original files'
    Invoke-Installer $scenario $game 'Install' $false 'full-legacy-no-consent' @() $script:package -CmdWrapper
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Full package changed without explicit upgrade consent'
    Invoke-Installer $scenario $game 'Install' $false 'full-legacy-failure' @('-UpgradeExisting','-TestFailAfter','2') $script:package -CmdWrapper
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Partial full-package failure did not restore entire original installation'
    Assert-InstallerTest (@(Get-ChildItem -LiteralPath (Join-Path $scenario.store 'state') -Recurse -File -Filter 'backup-*').Count -eq 0) 'Verified rollback left redundant original backups'

    Invoke-Installer $scenario $game 'Install' $true 'full-legacy-upgrade' @('-UpgradeExisting') $script:package -CmdWrapper
    Assert-Installed $game $game.dir $script:package
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 1) 'Full upgrade did not establish one game ledger'
    $ledger = Get-Ledger $scenario.store
    foreach ($file in $replacements) {
        $path = Join-Path $game.dir $file.path
        $record = @($ledger.files | Where-Object path -eq $path)
        Assert-InstallerTest ($record.Count -eq 1 -and $record[0].owned -and $record[0].originalHash -eq $file.oldSha256 -and
            (Get-Hash $record[0].originalBackup) -eq $file.oldSha256 -and (Get-Hash $path) -eq $file.newSha256) "Missing exact backup for $($file.path)"
    }
    $changedOwnership = @($ledger.files | Where-Object {$_.PSObject.Properties['originalHash'] -and $_.originalHash})
    Assert-InstallerTest ($changedOwnership.Count -eq $replacements.Count) 'Unexpected or incomplete original-file backup list'
    $originalBackups = @($changedOwnership | ForEach-Object originalBackup)
    Invoke-Installer $scenario $game 'Uninstall' $true 'full-legacy-restore' @() $script:package -CmdWrapper
    foreach ($file in $replacements) {
        Assert-InstallerTest ((Get-Hash (Join-Path $game.dir $file.path)) -eq $file.oldSha256) "Original bytes not restored: $($file.path)"
        $script:fullReceipt.restoredReplacementCount++
    }
    foreach ($backup in $originalBackups) {
        Assert-InstallerTest (-not (Test-Path -LiteralPath $backup)) "Redundant original backup was not removed after exact restoration: $backup"
        $script:fullReceipt.removedBackupCount++
    }
    Assert-InstallerTest (@(Get-ChildItem -LiteralPath (Join-Path $scenario.store 'state') -Recurse -File -Filter 'backup-*').Count -eq 0) 'Successful uninstall left orphan backups'
    foreach ($file in $newPayload) {
        Assert-InstallerTest (-not (Test-Path -LiteralPath (Join-Path $game.dir $file))) "New owned file not removed on uninstall: $file"
        $script:fullReceipt.addedPayloadRemovedCount++
    }
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Read-GameCount $scenario.store) -eq 0) 'Full uninstall did not reproduce original complete game tree'
    # Edit one genuine old component. The whole transaction must reject,
    # not merely preserve that file while upgrading incompatible siblings.
    $tampered = Join-Path $game.dir 'NR-Nexus/nexus-temporal.dll'
    [IO.File]::AppendAllText($tampered,'user modification fixture marker')
    $changedBaseline = Snapshot-Tree $game.dir
    Assert-InstallerTest ($changedBaseline -cne $baseline) 'Tamper fixture did not alter old component'
    Invoke-Installer $scenario $game 'Install' $false 'full-legacy-tainted' @('-UpgradeExisting') $script:package -CmdWrapper
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $changedBaseline -and (Read-GameCount $scenario.store) -eq 0) 'Tainted component rejection mutated other files'
    # Restore our own deliberately tainted fixture from the immutable old ZIP,
    # then check the inverse case: the player changes an already upgraded file.
    $archive = [IO.Compression.ZipFile]::OpenRead($legacyZip)
    try {
        $entry = $archive.GetEntry('NR-Nexus/nexus-temporal.dll')
        if (-not $entry) { throw 'Missing original temporal entry in authenticated prior ZIP' }
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry,$tampered,$true)
    } finally { $archive.Dispose() }
    Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline) 'Could not restore controlled fixture for player-edit test'
    Invoke-Installer $scenario $game 'Install' $true 'full-legacy-reupgrade' @('-UpgradeExisting') $script:package -CmdWrapper
    $ledger = Get-Ledger $scenario.store
    $record = @($ledger.files | Where-Object path -eq $tampered)[0]
    $preservedBackup = $record.originalBackup
    $preservedHash = $record.originalHash
    $otherBackups = @($ledger.files | Where-Object {$_.PSObject.Properties['originalHash'] -and $_.originalHash -and $_.path -ne $tampered} |
        ForEach-Object originalBackup)
    [IO.File]::AppendAllText($tampered,'player changed current installed component')
    $playerHash = Get-Hash $tampered
    Invoke-Installer $scenario $game 'Uninstall' $true 'full-legacy-player-edit' @() $script:package -CmdWrapper
    Assert-InstallerTest ((Get-Hash $tampered) -eq $playerHash -and (Get-Hash $preservedBackup) -eq $preservedHash) 'Player-edited replacement or genuine old backup was lost'
    foreach ($file in $replacements | Where-Object path -ne 'NR-Nexus/nexus-temporal.dll') {
        Assert-InstallerTest ((Get-Hash (Join-Path $game.dir $file.path)) -eq $file.oldSha256) "Other original bytes were not restored: $($file.path)"
    }
    foreach ($backup in $otherBackups) {
        Assert-InstallerTest (-not (Test-Path -LiteralPath $backup)) 'Redundant backup remains for restored component'
    }
    $backups = @(Get-ChildItem -LiteralPath (Join-Path $scenario.store 'state') -Recurse -File -Filter 'backup-*')
    Assert-InstallerTest ($backups.Count -eq 1 -and $backups[0].FullName -eq $preservedBackup) 'Unexpected or missing retained backup after player edit'
    Assert-InstallerTest ((Read-GameCount $scenario.store) -eq 0) 'Player edit left stale game ownership'
    $script:fullReceipt.playerEditOriginalBackupPreserved = $true
    Assert-InstallerTest ((Get-Hash $legacyZip) -eq $oldHash -and (Get-Hash $candidateZip) -eq $newHash) 'Test changed an immutable ZIP input'
    Write-Host "PASS full prior package: old SHA256=$oldHash candidate SHA256=$newHash; restored=$($script:fullReceipt.restoredReplacementCount) replaced=$($replacements.Count) removed=$($script:fullReceipt.addedPayloadRemovedCount); $script:passed assertions"
}

try {
    $root = Initialize-TestOutput $root
    Register-FixtureRoot (Join-Path $root 'temp')
    $env:TEMP=$env:TMP=$env:TMPDIR=(New-Directory (Join-Path $root 'temp'))
    foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name,$null,'Process') }
    Write-Host "cwd=$repo output=$root TEMP=$env:TEMP TMP=$env:TMP TMPDIR=$env:TMPDIR"
    Assert-InstallerTest ((& $winps -NoLogo -NoProfile -Command '$PSVersionTable.PSVersion.ToString()') -like '5.1.*') 'Windows PowerShell 5.1 is required'
    Assert-InstallerTest ($PSVersionTable.PSVersion.Major -ge 7) 'CMD wrapper regression requires a PowerShell 7 parent'
    if ($PSCmdlet.ParameterSetName -eq 'FullLegacy') {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        Invoke-FullLegacyPackageTest
        $outcome = 'Passed'
        return
    }
    if ($StructuredOnly -and -not $WorkingEngine) { throw "-StructuredOnly requires -WorkingEngine." }
    $script:fixturePackage = New-ReducedPackage 'package-fixture'
    $upgradePackage = New-ReducedPackage 'package-upgrade' $true

    if ($WorkingEngine) {
        $receiptFixture = Join-Path $root 'package-receipt'
        Register-FixtureRoot $receiptFixture
        $receiptVulkan = New-Directory (Join-Path $receiptFixture 'Vulkan')
        . (Join-Path $script:fixturePackage 'Vulkan/Layer.ps1')
        $borrowed = Join-Path $receiptFixture 'borrowed/ReShade64.dll'
        $packageDll = Join-Path $receiptFixture 'dxgi.dll'
        Write-Text $borrowed 'synthetic unrecognized host'
        Write-Text $packageDll 'synthetic unrecognized host'
        $receipt = @{
            schema='nr-nexus-reshade-source/1'; repository='https://github.com/crosire/reshade'
            sourceTag='v6.9.1'; sourceRevision='564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a'
            dll='dxgi.dll'; architecture='x64'; fullAddonLevel=2; dllBytes=(Get-Item -LiteralPath $borrowed).Length
            fileVersion=[Diagnostics.FileVersionInfo]::GetVersionInfo($borrowed).FileVersion; dllSha256=(Get-Hash $borrowed)
        }
        Write-Text (Join-Path $receiptFixture 'licenses/ReShade/SOURCE.json') ($receipt | ConvertTo-Json)
        $identity = Test-NexusReShadeHost -HostDll $borrowed -PackageVulkan $receiptVulkan
        Assert-InstallerTest ($identity.Status -ceq 'PackageConsistent' -and -not $identity.Compatible) 'Matching root DLL did not provide receipt-only evidence'
        Write-Text $packageDll 'different package file'
        $identity = Test-NexusReShadeHost -HostDll $borrowed -PackageVulkan $receiptVulkan
        Assert-InstallerTest ($identity.Status -ceq 'Unknown' -and -not $identity.Compatible) 'Mismatching root DLL retained receipt-only evidence'
    }

    if (-not $StructuredOnly) {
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
    if (Test-Path -LiteralPath (Join-Path $script:fixturePackage 'reshade-shaders/Shaders/NR Nexus.fx') -PathType Leaf) {
        # Matching effects already in each game's base directory are borrowed.
        foreach ($game in $a, $b) { Write-Text (Join-Path $game.dir 'NR Nexus.fx') 'fixture effect' }
    }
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
    Assert-InstallerTest ((Snapshot-Tree $shared) -ceq $sharedBefore -and (Read-GameCount $scenario.store) -eq 0 -and
        (Snapshot-Tree $a.dir) -ceq $aBefore -and (Snapshot-Tree $b.dir) -ceq $bBefore) 'Shared payload or borrowed file ownership incorrect'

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
    }
    if ($WorkingEngine) {
        $scenario = New-Scenario 'structured-plan'
        $game = New-Game $scenario 'structured'
        Set-TestLayers $scenario @()
        function Invoke-Structured([string]$Action, [string]$Mode, [string]$Operation, [string]$Token, [string]$Status, [string[]]$Extra=@()) {
            $script:cliNumber++
            $old = $env:NR_NEXUS_TEST_LAYER_FILE
            $env:NR_NEXUS_TEST_LAYER_FILE = Join-Path $scenario.store 'layers.json'
            try {
                $args = @('-NoLogo','-NoProfile','-NonInteractive','-File',(Join-Path $script:fixturePackage 'Vulkan/Manage.ps1'),'-Action',$Action,'-Mode',$Mode,'-GameExe',$game.exe,'-TestStoreRoot',$scenario.store)
                if ($Operation) { $args += @('-Operation',$Operation) }
                if ($Token) { $args += @('-ExpectedPlan',$Token) }
                $response = & (Get-Process -Id $PID).Path @args @Extra 2>&1
                $log = Join-Path $root ('cli-{0:00}-structured.log' -f $script:cliNumber)
                $response | Set-Content -LiteralPath $log -Encoding utf8
                $parsed = ($response | Out-String) | ConvertFrom-Json
                Assert-InstallerTest ($LASTEXITCODE -eq 0 -and $parsed.status -eq $Status) "Unexpected structured status. $log"
                $results.Add([pscustomobject]@{Case="structured-$Action-$Mode-$Operation";Status=$parsed.status;ExitCode=$LASTEXITCODE;Log=$log;Entry='Manage.ps1'})
                return $parsed
            } finally { $env:NR_NEXUS_TEST_LAYER_FILE = $old }
        }
        $baseline = Snapshot-Tree $game.dir
        $missing = Invoke-Structured Plan Vulkan Install '' Missing
        Assert-InstallerTest ($missing.reason -match 'No installed x64' -and (Snapshot-Tree $game.dir) -ceq $baseline) 'Missing layer incorrectly wrote files'
        $badManifest = Join-Path $scenario.hostDir 'ReShade64.json'
        $oldManifest = [IO.File]::ReadAllBytes($badManifest)
        try {
            Write-Text $badManifest '{"layer":{"name":"not-reshade"}}'
            Set-TestLayers $scenario @((Layer $scenario))
            $badLayer = Invoke-Structured Plan Vulkan Install '' Conflict
            Assert-InstallerTest ($badLayer.reason -match 'Unexpected ReShade layer manifest') 'Malformed ReShade manifest treated as a fresh missing layer'
        } finally { [IO.File]::WriteAllBytes($badManifest,$oldManifest); Set-TestLayers $scenario @() }
        $conflict = Invoke-Structured Plan DX Install '' Conflict
        Assert-InstallerTest ($conflict.reason -match 'unverified') 'Unknown DX host was accepted'
        [IO.File]::Delete((Join-Path $game.dir 'dxgi.dll'))
        $missing = Invoke-Structured Plan DX Install '' Missing
        Assert-InstallerTest (-not [IO.File]::Exists((Join-Path $game.dir 'dxgi.dll'))) 'Missing DX host was deployed automatically'
        Copy-Item -LiteralPath $official -Destination (Join-Path $game.dir 'dxgi.dll')
        $hostHash = Get-Hash (Join-Path $game.dir 'dxgi.dll')
        $baseline = Snapshot-Tree $game.dir
        $plan = Invoke-Structured Plan DX Install '' Ready
        Assert-InstallerTest ($plan.host.action -eq 'Reuse' -and -not $plan.requiresElevation -and (Snapshot-Tree $game.dir) -ceq $baseline -and -not (Test-Path (Join-Path $scenario.store 'state'))) 'DX preview changed files or classified permissions incorrectly'
        $noToken = Invoke-Structured Apply DX Install '' Conflict
        Assert-InstallerTest ($noToken.reason -match 'confirmed plan token') 'Missing plan token accepted'
        $jsonNoConfirm = Invoke-Structured Install DX '' '' Conflict @('-Json')
        Assert-InstallerTest ($jsonNoConfirm.reason -match 'requires -Action Apply') 'JSON output flag implicitly authorized mutation'
        $null = Invoke-Structured Install DX '' '' Ready @('-Json','-WhatIf')
        Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and -not (Test-Path (Join-Path $scenario.store 'state'))) 'Unconfirmed/preview call wrote state'
        $stale = Invoke-Structured Apply DX Install ('0' * 64) Conflict
        Assert-InstallerTest ($stale.reason -match 'Plan changed' -and (Snapshot-Tree $game.dir) -ceq $baseline) 'Stale token accepted'
        $null = Invoke-Structured Apply DX Install $plan.token Completed
        Assert-Installed $game
        Set-TestLayers $scenario @((Layer $scenario))
        $plan = Invoke-Structured Plan Vulkan Install '' Ready
        $null = Invoke-Structured Apply Vulkan Install $plan.token Completed
        $list = Invoke-Structured List DX '' '' Ready
        Assert-InstallerTest (@($list.games).Count -eq 2 -and (@($list.games.mode | Sort-Object) -join ',') -eq 'DX,Vulkan') 'DX and Vulkan modes were not separately recorded'
        $plan = Invoke-Structured Plan DX Uninstall '' Ready
        Assert-InstallerTest (@($plan.items | Where-Object action -ne 'Preserve').Count -eq 0) 'DX uninstall planned removal of shared mode files'
        $null = Invoke-Structured Apply DX Uninstall $plan.token Completed
        Assert-Installed $game
        # Mimic a released schema=1 ledger with no mode property. The legacy CMD
        # must still remove its Vulkan entry and preserve the borrowed host.
        $oldLedger = Get-Ledger $scenario.store
        foreach ($row in $oldLedger.games) { $row.PSObject.Properties.Remove('mode') }
        Write-Text (Join-Path $scenario.store 'state/ledger.json') ($oldLedger | ConvertTo-Json -Depth 16)
        $list = Invoke-Structured List DX '' '' Ready
        Assert-InstallerTest ($list.games[0].mode -eq 'Vulkan') 'Schema=1 old entry did not map to Vulkan'
        $protected = Join-Path $game.dir 'NR-Nexus/fixture-payload.dat'
        $file = Get-Item -LiteralPath $protected
        $file.IsReadOnly = $true
        try {
            $blockedPlan = Invoke-Structured Plan Vulkan Uninstall '' Conflict
            Assert-InstallerTest (-not $blockedPlan.requiresElevation -and @($blockedPlan.blockedPaths | Where-Object path -eq $protected).Count -eq 1) 'Read-only file misclassified as elevation request'
        } finally { $file.IsReadOnly = $false }
        Invoke-Installer $scenario $game Uninstall $true 'structured-vulkan-legacy-uninstall'
        Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Get-Hash (Join-Path $game.dir 'dxgi.dll')) -eq $hostHash) 'Shared mode uninstall removed borrowed host or player files'
        # Real ReShade paths: game config redirects the base to a different
        # existing directory, whose relative AddonPath is resolved from there.
        $external = New-Directory (Join-Path $scenario.root 'external-base')
        Write-Text (Join-Path $game.dir 'ReShade.ini') "[INSTALL]`r`nBasePath=$external"
        Write-Text (Join-Path $external 'ReShade.ini') "[GENERAL]`r`nEffectSearchPaths=.\custom,,."
        $custom = Invoke-Structured Plan DX Install '' Ready
        Assert-InstallerTest ($custom.reason -match 'NR Nexus\.fx.*search path' -and
            -not @($custom.items | Where-Object path -like '*\NR Nexus.fx').Count) 'Custom effect paths must be left for manual placement'
        Write-Text (Join-Path $external 'ReShade.ini') "[ADDON]`r`nAddonPath=Shared`r`n[GENERAL]`r`nEffectSearchPaths=.\reshade-shaders\Shaders\**"
        $originalAcl = Get-Acl -LiteralPath $external
        $deniedAcl = Get-Acl -LiteralPath $external
        $sid = [Security.Principal.WindowsIdentity]::GetCurrent().User
        $denyWrite = [Security.AccessControl.FileSystemAccessRule]::new($sid,[Security.AccessControl.FileSystemRights]::WriteData,[Security.AccessControl.AccessControlType]::Deny)
        $deniedAcl.AddAccessRule($denyWrite)
        try {
            Set-Acl -LiteralPath $external -AclObject $deniedAcl
            $beforeAcl = (Get-Acl -LiteralPath $external).Sddl
            $permissionPlan = Invoke-Structured Plan DX Install '' Ready
            Assert-InstallerTest ($permissionPlan.requiresElevation -and @($permissionPlan.elevationPaths).Count -gt 0) 'Protected add-on path not classified as requiring permission'
            $permissionRefusal = Invoke-Structured Apply DX Install $permissionPlan.token Conflict @('-ConfirmSharedPath')
            Assert-InstallerTest ($permissionRefusal.requiresElevation -and (Get-Acl -LiteralPath $external).Sddl -eq $beforeAcl -and -not (Test-Path (Join-Path $external 'Shared'))) 'Permission refusal altered ACL or installed payload'
        } finally { Set-Acl -LiteralPath $external -AclObject $originalAcl }
        $initialGame = Snapshot-Tree $game.dir
        $initialExternal = Snapshot-Tree $external
        $plan = Invoke-Structured Plan DX Install '' Ready
        Assert-InstallerTest ($plan.requiresSharedConfirmation -and $plan.addonDir -eq (Join-Path $external 'Shared')) 'External AddonPath plan mismatch'
        $refusal = Invoke-Structured Apply DX Install $plan.token Conflict
        Assert-InstallerTest ($refusal.reason -match 'Confirm the shared' -and (Snapshot-Tree $game.dir) -ceq $initialGame -and (Snapshot-Tree $external) -ceq $initialExternal) 'Shared confirmation refusal changed files'
        $null = Invoke-Structured Apply DX Install $plan.token Completed @('-ConfirmSharedPath')
        Assert-InstallerTest ((Get-Hash (Join-Path $external 'reshade-shaders/Shaders/NR Nexus.fx')) -eq
            (Get-Hash (Join-Path $script:fixturePackage 'reshade-shaders/Shaders/NR Nexus.fx')) -and
            -not (Test-Path -LiteralPath (Join-Path $external 'NR Nexus.fx')) -and
            -not (Test-Path -LiteralPath (Join-Path $external 'Shared/NR Nexus.fx'))) 'Effect must follow the active ReShade search path exactly once'
        $plan = Invoke-Structured Plan DX Uninstall '' Ready
        $null = Invoke-Structured Apply DX Uninstall $plan.token Completed
        Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $initialGame -and (Snapshot-Tree $external) -ceq $initialExternal) 'External path uninstall failed exact restoration'
        $legacyPath = Join-Path (Join-Path $external 'Shared') 'renodx-dlss5.addon64'
        [void](New-Directory ([IO.Path]::GetDirectoryName($legacyPath)))
        Copy-Item -LiteralPath $legacyAddon -Destination $legacyPath
        $legacyHash = Get-Hash $legacyPath
        $oldTree = Snapshot-Tree $external
        $plan = Invoke-Structured Plan DX Install '' Ready
        Assert-InstallerTest ($plan.requiresUpgrade -and @($plan.items | Where-Object { $_.action -eq 'BackupUpgrade' -and $_.originalHash -eq $legacyHash }).Count -eq 1) 'Structured preview omitted exact known original'
        $null = Invoke-Structured Apply DX Install $plan.token Conflict @('-ConfirmSharedPath')
        $null = Invoke-Structured Apply DX Install $plan.token Conflict @('-ConfirmSharedPath','-UpgradeExisting','-TestFailAfter','1')
        Assert-InstallerTest ((Snapshot-Tree $external) -ceq $oldTree) 'Refused/injected structured transaction changed legacy payload'
        $plan = Invoke-Structured Plan DX Install '' Ready
        $applied = Invoke-Structured Apply DX Install $plan.token Completed @('-ConfirmSharedPath','-UpgradeExisting')
        $backup = @($applied.items | Where-Object action -eq 'BackupUpgrade')[0].originalBackup
        Assert-InstallerTest ((Get-Hash $backup) -eq $legacyHash) 'Completed structured upgrade omitted verified original backup'
        $plan = Invoke-Structured Plan DX Uninstall '' Ready
        $restored = Invoke-Structured Apply DX Uninstall $plan.token Completed
        Assert-InstallerTest ((Snapshot-Tree $external) -ceq $oldTree -and -not (Test-Path -LiteralPath $backup)) 'Structured uninstall failed exact legacy restore or cleanup'
        $banned = Join-Path $game.dir 'cs2.exe'
        Copy-Item -LiteralPath $exeSource -Destination $banned
        $game.exe = $banned
        $blocked = Invoke-Structured Plan DX Install '' Conflict
        Assert-InstallerTest ($blocked.reason -match 'Banned=1') 'DirectX plan accepted an upstream banned executable'
        $blocked = Invoke-Structured Plan Vulkan Install '' Conflict
        Assert-InstallerTest ($blocked.reason -match 'Banned=1') 'Vulkan plan accepted an upstream banned executable'
    }
    if ($WorkingEngine) {
        $scenario = New-Scenario 'scoped-interrupted-recovery'
        $game = New-Game $scenario 'original'
        $originalGame = $game
        Set-TestLayers $scenario @((Layer $scenario))
        $baseline = Snapshot-Tree $game.dir
        $payload = Join-Path $game.dir 'renodx-dlss5.addon64'
        Copy-Item -LiteralPath (Join-Path $script:fixturePackage 'renodx-dlss5.addon64') -Destination $payload
        $pendingHash = Get-Hash $payload
        $journal = Join-Path $scenario.store 'state/journal.json'
        $txId = [guid]::NewGuid().ToString('N')
        $pending = [pscustomobject]@{id=$txId;exe=$game.exe;mode='Vulkan';ops=@([pscustomobject]@{path=$payload;before=$null;after=$pendingHash;backup=$null});dirs=@()}
        Write-Text $journal ($pending | ConvertTo-Json -Depth 8)
        $game = New-Game $scenario 'other'
        $otherBaseline = Snapshot-Tree $game.dir
        $conflict = Invoke-Structured Plan Vulkan Install '' Conflict
        Assert-InstallerTest ($conflict.reason -match 'different game or mode' -and (Get-Hash $payload) -eq $pendingHash -and (Snapshot-Tree $game.dir) -ceq $otherBaseline) 'Other game was allowed to recover unrelated pending transaction'
        $pending.PSObject.Properties.Remove('exe')
        $pending.PSObject.Properties.Remove('mode')
        Write-Text $journal ($pending | ConvertTo-Json -Depth 8)
        $conflict = Invoke-Structured Plan Vulkan Install '' Conflict
        Assert-InstallerTest ($conflict.reason -match 'different game or mode' -and (Get-Hash $payload) -eq $pendingHash) 'Legacy journal recovered through unrelated game'
        $game = $originalGame
        $recovery = Invoke-Structured Plan Vulkan Install '' Ready
        Assert-InstallerTest ($recovery.recoveryPending -and (Get-Hash $payload) -eq $pendingHash) 'Preview did not expose pending recovery without changing files'
        $recovered = Invoke-Structured Apply Vulkan Install $recovery.token Conflict
        Assert-InstallerTest ($recovered.reason -match 'Recovered an interrupted transaction' -and (Snapshot-Tree $game.dir) -ceq $baseline -and -not (Test-Path $journal)) 'Scoped recovery did not restore original interrupted state'
    }
    if ($WorkingEngine -and $Official690FixtureDll) {
        $oldHostSource = (Resolve-Path -LiteralPath $Official690FixtureDll).Path
        Assert-InstallerTest ((Get-Hash $oldHostSource) -eq '3077D9683D2A567DC86C2D936D817B6E9CB7BDD31F060EB8223F6ABD6ADDC75B') 'Wrong official ReShade 6.9.0.2243 fixture'
        $scenario = New-Scenario 'official-690-no-history'
        $game = New-Game $scenario 'game'
        Copy-Item -LiteralPath $oldHostSource -Destination (Join-Path $game.dir 'dxgi.dll') -Force
        Set-TestLayers $scenario @()
        $plan = Invoke-Structured Plan DX Install '' Ready
        Assert-InstallerTest ($plan.host.evidence -match '6.9.0.2243 official full add-on' -and -not (Test-Path (Join-Path $game.dir 'ReShade.log'))) 'Verified old official host requires game history'
    }
    if ($WorkingEngine -and $OptiScalerFixtureDll) {
        $optiSource = (Resolve-Path -LiteralPath $OptiScalerFixtureDll).Path
        if (-not $optiSource.StartsWith((Join-Path $repo 'tmp') + '\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Use an existing isolated project OptiScaler fixture, not a player installation.' }
        $optiHash = Get-Hash $optiSource
        Assert-InstallerTest ((Get-Item -LiteralPath $optiSource).VersionInfo.ProductName -eq 'OptiScaler') 'OptiScaler fixture has incorrect product identity'
        $scenario = New-Scenario 'optiscaler-coexistence'
        $game = New-Game $scenario 'game'
        Set-TestLayers $scenario @()
        $dxgi = Join-Path $game.dir 'dxgi.dll'
        Copy-Item -LiteralPath $optiSource -Destination $dxgi -Force
        $baseline = Snapshot-Tree $game.dir
        $refusal = Invoke-Structured Plan DX Install '' Conflict
        Assert-InstallerTest ($refusal.reason -match 'unverified' -and $refusal.reason -match 'OptiScaler' -and (Snapshot-Tree $game.dir) -ceq $baseline -and (Get-Hash $dxgi) -eq $optiHash) 'OptiScaler-only case overwrote or accepted unknown host'
        # This is an existing, authentic ReShade binary and a synthetic prior
        # session log, not a claim that the test game actually loaded it.
        $independent = Join-Path $game.dir 'ReShade64.dll'
        Copy-Item -LiteralPath $official -Destination $independent
        $refusal = Invoke-Structured Plan DX Install '' Conflict
        Assert-InstallerTest ((Get-Hash $dxgi) -eq $optiHash -and $refusal.reason -match 'no independently verified ReShade load') 'Dormant ReShade DLL was treated as active alongside OptiScaler'
        $version = (Get-Item -LiteralPath $independent).VersionInfo.FileVersion
        $log = Join-Path $game.dir 'ReShade.log'
        $prior = "Initializing crosire's ReShade version '$version' (64-bit) loaded from '$independent' into '$($game.exe)' (fixture)`r`nLoading add-on from 'renodx-dlss5.addon64'`r`nRegistered add-on `"NR Nexus`" v1.8.0 using ReShade API version 18"
        Write-Text $log $prior
        $baseline = Snapshot-Tree $game.dir
        $plan = Invoke-Structured Plan DX Install '' Ready
        Assert-InstallerTest ($plan.host.path -eq $independent -and @($plan.host.protectedProxies | Where-Object { $_.path -eq $dxgi -and $_.sha256 -eq $optiHash -and $_.productName -ceq 'OptiScaler' }).Count -eq 1) 'Coexistence plan did not identify exact protected OptiScaler proxy'
        Write-Text $log 'fixture record with no successful ReShade load'
        $before = Snapshot-Tree $game.dir
        $null = Invoke-Structured Apply DX Install $plan.token Conflict
        Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $before) 'Removed independent host evidence was ignored'
        Write-Text $log $prior
        $plan = Invoke-Structured Plan DX Install '' Ready
        $null = Invoke-Structured Apply DX Install $plan.token Completed
        Assert-Installed $game
        Assert-InstallerTest ((Get-Hash $dxgi) -eq $optiHash -and (Get-Hash $independent) -eq (Get-Hash $official)) 'Install touched existing OptiScaler or independent ReShade bytes'
        $plan = Invoke-Structured Plan DX Uninstall '' Ready
        $null = Invoke-Structured Apply DX Uninstall $plan.token Completed
        Assert-InstallerTest ((Snapshot-Tree $game.dir) -ceq $baseline -and (Get-Hash $optiSource) -eq $optiHash) 'Uninstall touched existing host/proxy or fixture input'
        Write-Host "PASS existing OptiScaler fixture SHA-256=$optiHash; independent ReShade SHA-256=$(Get-Hash $official)"
    }
    Write-Host "PASS Vulkan installer: $script:passed assertions, $($results.Count) CLI invocations"
    $outcome = 'Passed'
} finally {
    if (Test-Path -LiteralPath $root) {
        @{assertions=$script:passed;invocations=$results.ToArray();fullLegacy=$script:fullReceipt;utc=[DateTime]::UtcNow.ToString('o')} |
            ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $root 'results.json') -Encoding utf8
    }
    try {
        # Register only files from fixture roots we explicitly created in this
        # run. Top-level receipts/CLI logs remain; unknown paths stay untouched.
        foreach ($fixture in $fixtureRoots) {
            if (-not (Test-Path -LiteralPath $fixture -PathType Container)) { continue }
            Assert-TestArtifactPath $fixture
            foreach ($file in @(Get-ChildItem -LiteralPath $fixture -Recurse -Force -File)) {
                Register-TestDisposable -Directory $root -Path $file.FullName -Kind 'synthetic-installer-fixture'
            }
        }
        Complete-TestOutput $root -Outcome $outcome
    } finally {
        foreach ($name in $environmentNames) { [Environment]::SetEnvironmentVariable($name,$environmentBefore[$name],'Process') }
        $env:TEMP,$env:TMP,$env:TMPDIR=$beforeTemp
    }
}
