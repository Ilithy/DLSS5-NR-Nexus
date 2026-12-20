<#
.SYNOPSIS
Local release checks. Software is the default; native modes require a separately
coordinated device window and never start a game.
.DESCRIPTION
Before freezing a release candidate, compare the current stable version on reshade.me and its upstream tag
with host/reshade-build.lock.json. If newer, update the pinned sources, dependencies and notices, rebuild the
full add-on host, and verify the resulting root dxgi.dll in the package before running preflight.
Software runs Suite all, existing independent stage/resolution/FG cases,
the core ordinary/DEV parity, and the CI evidence and Publishing tool tests.
Core reuses exact ordinary suite receipts and independent runs when available.
ReuseAllOutputDirectory may reuse a completed all run only when its source and
recorded inputs still match. ResumeFrom uses a prior Software output, reuses
its verified all output and matching successful independent cases, and runs
failed or unreached cases in a new OutputDirectory.
NativeGpu runs real D3D12 with model stand-ins. NativeNgx requires the FG case's
native inline handoff report and the paired full/on-demand adaptive preparation
cost reports. NativeNgx requires an explicit SR runtime.
CandidateAcceptance checks receipts for one specified candidate and run. It
launches no workload and reports missing host evidence as PendingHost.
#>
[CmdletBinding()]
param(
    [ValidateSet('Software','NativeGpu','NativeNgx','CandidateAcceptance')][string]$Mode = 'Software',
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/release-preflight/' + [guid]::NewGuid().ToString('N'))),
    [string]$ReuseAllOutputDirectory,
    [string]$ResumeFrom,
    [string]$BuildProject = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.vcxproj'),
    [string]$ShaderIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.include'),
    [switch]$RefreshFg,
    [switch]$RefreshUi,
    [string]$PythonExecutable,
    [string]$VulkanIncludeDirectory,
    [string]$NativeNgxProjectIdPath,
    [string]$NativeNgxSdkLibraryDirectory,
    [string]$NativeNgxRuntimePath,
    [string]$NativeNgxSrRuntimePath,
    [string]$CandidateReceipt,
    [string]$CandidateDll,
    [string]$CandidateRunId,
    [string]$CandidateOfflineCase,
    [string[]]$CandidateOfflineStages,
    [string]$CandidateHostCase,
    [string[]]$CandidateHostStages
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $repo 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'release-ui-cache.ps1')
. (Join-Path $PSScriptRoot 'release-all-resume.ps1')

function Archive-NativeExecutable([string]$Directory) {
    $Directory = [IO.Path]::GetFullPath($Directory)
    $result = Get-Content -LiteralPath (Join-Path $Directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    $identity = $result['buildIdentity']
    if ($result['build'] -cne 'passed' -or $result['run'] -cne 'passed' -or
        $identity['mode'] -cne 'Off' -or $identity['executable'] -cne 'fg_native_tests.exe') {
        throw 'Native NGX run has no completed ordinary EXE identity.'
    }
    $executable = Join-Path $Directory $identity.executable
    if ((Get-FileHash -LiteralPath $executable).Hash -ine $identity.executableSha256) {
        throw 'Native NGX EXE SHA-256 differs from its run result.'
    }
    $inputPath = Join-Path $Directory 'inputs.json'
    if ((Get-FileHash -LiteralPath $inputPath).Hash -ine $identity['inputsSha256']) {
        throw 'Native NGX input manifest SHA-256 differs from its build identity.'
    }
    $inputs = Get-Content -LiteralPath $inputPath -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
    $detours = @($inputs | Where-Object { $_['path'] -is [string] -and $_.path -match '[\\/]Detours[\\/]lib\.X64[\\/]detours\.lib$' })
    if ($detours.Count -ne 1 -or -not [IO.Path]::IsPathFullyQualified($detours[0].path) -or
        $detours[0]['sha256'] -isnot [string] -or $detours[0].sha256 -notmatch '\A[0-9a-f]{64}\z') {
        throw 'Native NGX inputs must identify one actual Detours link library.'
    }
    $linkInput = $detours[0]
    if ((Get-FileHash -LiteralPath $linkInput.path).Hash -ine $linkInput.sha256) {
        throw 'Native NGX Detours SHA-256 differs from its actual build input.'
    }
    $archive = Join-Path $Directory 'inputs/fg_native_tests.exe'
    $frozenLibrary = Join-Path $Directory 'inputs/detours.lib'
    $manifestPath = Join-Path $Directory 'inputs/detours-manifest.json'
    Assert-TestArtifactPath $archive
    [void][IO.Directory]::CreateDirectory((Split-Path $archive -Parent))
    [IO.File]::Copy($linkInput.path, $frozenLibrary)
    $frozenHash = (Get-FileHash -LiteralPath $frozenLibrary).Hash
    if ($frozenHash -ine $linkInput.sha256) { throw 'Archived native Detours SHA-256 differs from its actual build input.' }
    [IO.File]::Move($executable, $archive)
    @{path=$linkInput.path; sha256=$linkInput.sha256; frozenPath=$frozenLibrary; frozenSha256=$frozenHash} |
        ConvertTo-Json | Set-Content -LiteralPath $manifestPath -Encoding utf8
    return @{
        executable=@{path=$archive; sha256=$identity.executableSha256}
        frozenInputsManifest=@{path=$manifestPath; sha256=(Get-FileHash -LiteralPath $manifestPath).Hash}
    }
}

function Read-IndependentCheckpoint([string]$Directory, [string]$Fingerprint) {
    if (!$Directory) { return }
    Assert-TestArtifactPath $Directory
    $receiptPath = Join-Path $Directory 'checkpoint.json'
    if (!(Test-Path -LiteralPath $receiptPath -PathType Leaf)) { return }
    try {
        $receipt = Get-Content -LiteralPath $receiptPath -Raw | ConvertFrom-Json -AsHashtable
        $state = Get-Content -LiteralPath (Join-Path $Directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or $receipt.schema -cne 'nr-nexus-preflight-case/1' -or
            $receipt.identity -cne $Fingerprint) { return }
        foreach ($name in @('test.stdout.log','test.stderr.log')) {
            if ((Get-FileHash -LiteralPath (Join-Path $Directory $name)).Hash -cne $receipt.logs[$name]) { return }
        }
        return $receipt
    } catch {
        Write-Warning "Ignoring unusable checkpoint: $Directory ($($_.Exception.Message))"
    }
}

function Write-IndependentCheckpoint([string]$Directory, [string]$Fingerprint, [string]$SourceCommit) {
    $receipt = @{schema='nr-nexus-preflight-case/1';identity=$Fingerprint;sourceCommit=$SourceCommit;logs=@{}}
    foreach ($name in @('test.stdout.log','test.stderr.log')) {
        $receipt.logs[$name] = (Get-FileHash -LiteralPath (Join-Path $Directory $name)).Hash
    }
    $path = Join-Path $Directory 'checkpoint.json'
    [IO.File]::WriteAllText("$path.tmp", ($receipt | ConvertTo-Json -Depth 4))
    [IO.File]::Move("$path.tmp", $path)
}

$resumeFg = $null
if ($ResumeFrom) {
    if ($Mode -ne 'Software') { throw '-ResumeFrom requires Software mode.' }
    $ResumeFrom = [IO.Path]::GetFullPath($ResumeFrom)
    Assert-TestArtifactPath $ResumeFrom
    $prior = Get-Content -LiteralPath (Join-Path $ResumeFrom 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
    if ([IO.Path]::GetFileName($prior.entry) -cne 'run-release-preflight.ps1') {
        throw 'ResumeFrom must identify a prior release preflight.'
    }
    $originPath = Join-Path $ResumeFrom 'all-origin.json'
    $priorResult = Join-Path $ResumeFrom 'result.json'
    $origin = if (Test-Path -LiteralPath $originPath -PathType Leaf) {
        Get-Content -LiteralPath $originPath -Raw | ConvertFrom-Json -AsHashtable
    } elseif (Test-Path -LiteralPath $priorResult -PathType Leaf) {
        (Get-Content -LiteralPath $priorResult -Raw | ConvertFrom-Json -AsHashtable)['allEvidence']
    }
    $resumeAll = if ($origin -and $origin['directory']) { $origin.directory } else { Join-Path $ResumeFrom 'all' }
    $resumeFg = if ($origin) { $origin['fgDirectory'] }
    $sameSetup = $true
    if ($origin -and $origin['setup']) {
        foreach ($key in @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')) {
            $value = Get-Variable -Name $key -ValueOnly
            if ($PSBoundParameters.ContainsKey($key) -and $value -ne $origin.setup[$key]) { $sameSetup = $false }
            if (!$PSBoundParameters.ContainsKey($key)) { Set-Variable -Name $key -Value $origin.setup[$key] }
        }
    }
    if (!$sameSetup) { $resumeFg = $null }
    if ($RefreshUi) {
        if (!$origin -or !$origin['directory'] -or ($ReuseAllOutputDirectory -and
                [IO.Path]::GetFullPath($ReuseAllOutputDirectory) -ine [IO.Path]::GetFullPath($origin.directory))) {
            throw 'UI refresh requires the original All directory recorded by the resume checkpoint.'
        }
        Assert-ReleaseUiCompileSetup $origin['setup'] @{
            BuildProject=$BuildProject;ShaderIncludeDirectory=$ShaderIncludeDirectory
            PythonExecutable=$PythonExecutable;VulkanIncludeDirectory=$VulkanIncludeDirectory
        } @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')
    }
    if ($sameSetup -and !$ReuseAllOutputDirectory -and $resumeAll) {
        Assert-TestArtifactPath $resumeAll
        $marker = Join-Path $resumeAll 'artifact-lifecycle.json'
        if ((Test-Path -LiteralPath $marker -PathType Leaf) -and
            (Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable).status -ceq 'Passed') {
            $ReuseAllOutputDirectory = $resumeAll
        }
    }
    $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
    if ($OutputDirectory -eq $ResumeFrom -or $OutputDirectory.StartsWith(
        $ResumeFrom + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'Resume needs a new output directory outside the previous output.'
    }
}
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$source = (& git --no-optional-locks -C $repo rev-parse HEAD).Trim()
$previousCl = $env:CL
$outcome = 'Failed'
$checks = [Collections.Generic.List[object]]::new()
$nativeCases = @('stage-chain','stage-resolution','same-stage-resolution','render-stage-resolution',
    'present-stage-resolution','native-prefg-resolution','source-lifecycle','feature-switch',
    'native-required-menu','native-owner-idle','native-options-resume','native-options-delayed',
    'native-guide-contract','native-present-decision','present-chain',
    'nr-edit-reuse-contracts','nr-edit-reuse-xefg-contracts')
$bridgeCases = @('stage-resolution','same-stage-resolution','render-stage-resolution','present-stage-resolution')
$summary = [ordered]@{
    schema='nr-nexus-local-preflight/1'; mode=$Mode; sourceCommit=$source
    workingTreeFiles=@(& git --no-optional-locks -C $repo diff --name-only)
    startedUtc=[DateTimeOffset]::UtcNow.ToString('o'); status='Running'
    entrySha256=(Get-FileHash $PSCommandPath).Hash; checks=$checks
    candidateAcceptance=@{status='NotEvaluated'; candidateComplete=$false}
    limits=@('No game or dynamic visual acceptance.',
        'Software uses NR/FG model stand-ins; native modes are separate.',
        'Bridge and native-present-decision fixtures do not assert all InfoQueue messages.',
        'Adaptive inline retains its existing initial phase; no new phase matrix.')
}
try {
    if ($Mode -eq 'CandidateAcceptance') {
        $summary.limits = @('Receipt verification for the selected candidate and cases.', 'Subjective VISUAL is outside this check.')
        . (Join-Path $PSScriptRoot 'check-candidate-acceptance.ps1')
        $candidate = Test-CandidateAcceptance -ReceiptPath $CandidateReceipt -DllPath $CandidateDll -RunId $CandidateRunId `
            -OfflineCase $CandidateOfflineCase -OfflineStages $CandidateOfflineStages `
            -HostCase $CandidateHostCase -HostStages $CandidateHostStages
        $summary.candidateAcceptance = $candidate
        if (-not $candidate.candidateComplete) {
            $outcome = $candidate.status
            throw "Candidate acceptance $($candidate.status): $($candidate.reason)"
        }
    } elseif ($Mode -eq 'Software') {
        if ("$previousCl" -notmatch '(?i)(?:^|\s)[/-]D\s*NR_NEXUS_TEST_WARP_ONLY(?:\s|$)') {
            $env:CL = ($previousCl + ' /DNR_NEXUS_TEST_WARP_ONLY').Trim()
        }
        $compileInputs = @{BuildProject=$BuildProject; ShaderIncludeDirectory=$ShaderIncludeDirectory}
        $all = if ($ReuseAllOutputDirectory) { [IO.Path]::GetFullPath($ReuseAllOutputDirectory) } else { Join-Path $OutputDirectory 'all' }
        Assert-TestArtifactPath $all
        $originPath = Join-Path $OutputDirectory 'all-origin.json'
        $setup = $compileInputs + @{PythonExecutable=$PythonExecutable;VulkanIncludeDirectory=$VulkanIncludeDirectory}
        @{directory=$all;setup=$setup} | ConvertTo-Json | Set-Content -LiteralPath $originPath -Encoding utf8
        if (-not $ReuseAllOutputDirectory) {
            $arguments = @{Suite=@('all');SoftwareOnly=$true;UiPreview='None';OutputDirectory=$all
                RetentionMode='Standard';DevControlMode='Off'}
            if ($PythonExecutable) { $arguments.PythonExecutable = $PythonExecutable }
            if ($VulkanIncludeDirectory) { $arguments.VulkanIncludeDirectory = $VulkanIncludeDirectory }
            if ($ResumeFrom -and $sameSetup -and $resumeAll -eq (Join-Path $ResumeFrom 'all')) {
                $oldMarker = Join-Path $resumeAll 'artifact-lifecycle.json'
                if ((Test-Path -LiteralPath $oldMarker -PathType Leaf) -and
                    (Get-Content -LiteralPath $oldMarker -Raw | ConvertFrom-Json -AsHashtable).status -ceq 'Failed') {
                    $arguments.ResumeSoftwareAll = $ResumeFrom
                }
            }
            & (Join-Path $PSScriptRoot 'run-tests.ps1') @arguments @compileInputs
        }
        $allState = Get-Content (Join-Path $all 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($allState.status -ne 'Passed') { throw 'Suite all has no successful terminal record.' }
        # The recorded compiler inputs below bind each retained result to its
        # actual code and dependencies, including uncommitted fixture fixes.
        & git --no-optional-locks -C $repo diff --quiet $allState.sourceCommit $source -- tools/run-tests.ps1 tests/test-support.ps1
        if ($LASTEXITCODE -ne 0) { throw 'Suite all runner changed; run a fresh all precheck.' }
        $partialAllSuites = @{}
        $partialAllCheckpoint = $null
        $partialAllOrigin = $null
        $partialAllRecord = Join-Path $all 'resumed-suites.json'
        if (Test-Path -LiteralPath $partialAllRecord -PathType Leaf) {
            $partial = Get-Content -LiteralPath $partialAllRecord -Raw | ConvertFrom-Json -AsHashtable
            $partialAllSuites = $partial.suites
            $partialAllCheckpoint = $partial.checkpoint
            $partialAllOrigin = Get-ReleaseAllResumeOrigin $partialAllCheckpoint $repo $setup
        }
        $uiOrigin = $null
        $originalUi = if ($partialAllSuites['ui']) { $partialAllSuites['ui'] } else { Join-Path $all 'ui' }
        $uiDirectory = $originalUi
        $originalFg = if ($partialAllSuites['fg-native']) { $partialAllSuites['fg-native'] } else { Join-Path $all 'fg-native' }
        $bridgeDirectory = if ($partialAllSuites['bridge-motion']) { $partialAllSuites['bridge-motion'] } else { Join-Path $all 'bridge-motion' }
        $fgDirectory = $originalFg
        if (!$RefreshFg -and $resumeFg -and $all -eq $resumeAll) {
            Assert-TestArtifactPath $resumeFg
            $fgDirectory = $resumeFg
        }
        if ($RefreshFg) {
            $fgRoot = Join-Path $OutputDirectory 'refreshed-fg'
            # No NativeCase: preserve the default groups before additions.
            & (Join-Path $PSScriptRoot 'run-tests.ps1') -Suite fg-native -DevControlMode Off -SoftwareOnly -UiPreview None -OutputDirectory $fgRoot @compileInputs
            $fgDirectory = Join-Path $fgRoot 'fg-native'
        }
        if ($RefreshUi) {
            if (!$ReuseAllOutputDirectory -or !$ResumeFrom) { throw '-RefreshUi requires a completed All checkpoint via -ResumeFrom.' }
            $uiOrigin = Get-ReleaseUiRefreshOrigin $repo $allState.sourceCommit $source
            $compiler = Get-ReleaseUiCompilerIdentity
            foreach ($directory in @($fgDirectory, (Join-Path $all 'bridge-motion'))) {
                $build = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                Assert-ReleaseUiCompilerIdentity $build.buildIdentity $compiler
            }
            $uiOrigin['compiler'] = $compiler
            $uiOrigin['setup'] = $setup
            $uiRoot = Join-Path $OutputDirectory 'refreshed-ui'
            $selectors = @('NR_NEXUS_UI_SNAPSHOTS','NR_NEXUS_DOC_CAPTURES','NR_NEXUS_ADAPTIVE_UI_ONLY',
                'NR_NEXUS_DEV_CONTROL_ONLY','NR_NEXUS_MONITOR_SESSION_ONLY','NR_NEXUS_STAGE_REENTRY_UI_ONLY',
                'NR_NEXUS_STAGE_SWITCH_UI_ONLY','NR_NEXUS_MONITOR_PERFORMANCE','NR_NEXUS_PROFILE_MENU_COST','NR_NEXUS_UX_REPRO')
            $oldSelectors = @{}
            try {
                foreach ($key in $selectors) {
                    $oldSelectors[$key] = [Environment]::GetEnvironmentVariable($key,'Process')
                    Remove-Item -LiteralPath "Env:$key" -ErrorAction SilentlyContinue
                    if (Test-Path -LiteralPath "Env:$key") { throw "UI selector remained set: $key." }
                }
                & (Join-Path $PSScriptRoot 'run-tests.ps1') -Suite ui -SoftwareOnly -UiPreview None -OutputDirectory $uiRoot @compileInputs
            } finally {
                foreach ($key in $oldSelectors.Keys) {
                    if ($null -eq $oldSelectors[$key]) { Remove-Item -LiteralPath "Env:$key" -ErrorAction SilentlyContinue }
                    else { Set-Item -LiteralPath "Env:$key" -Value $oldSelectors[$key] }
                }
            }
            $uiDirectory = Join-Path $uiRoot 'ui'
            Assert-ReleaseUiSuiteReceipts $uiDirectory
        }
        @{directory=$all;fgDirectory=$fgDirectory;setup=$setup} | ConvertTo-Json | Set-Content -LiteralPath $originPath -Encoding utf8
        $differentFg = $fgDirectory -ne $originalFg
        $differentUi = $uiDirectory -ne $originalUi
        $verified = @{}
        $checkoutEquivalent = @{}
        $pairReaderPath = Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1'
        $pairReaderHashes = if ($ReuseAllOutputDirectory) { @(Get-ReleasePairReaderHashes $repo $allState.sourceCommit) } else { @() }
        $partialManifestPaths = @{}
        $inputFiles = @(Get-ChildItem -LiteralPath $all -Filter '*inputs.json' -File -Recurse | Where-Object {
            (!$differentFg -or $_.DirectoryName -ne $originalFg) -and
                (!$differentUi -or ($_.DirectoryName -ne $originalUi -and
                    !$_.DirectoryName.StartsWith($originalUi + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)))
        })
        foreach ($suite in $partialAllSuites.Keys) {
            $dir = $partialAllSuites[$suite]
            Assert-TestArtifactPath $dir
            if ($suite -cnotmatch '^[a-z][a-z0-9-]*$' -or $suite -cne (Split-Path $dir -Leaf)) {
                throw "Resumed All suite key differs from its original directory: $suite"
            }
            $unchangedSource = Read-ReleaseAllPassedSuite $partialAllOrigin $suite $verified
            if (!$unchangedSource -or $unchangedSource -ine $dir) { throw "Unusable resumed All suite: $dir" }
            foreach ($manifest in Get-ChildItem -LiteralPath $dir -Filter '*inputs.json' -File -Recurse) {
                $partialManifestPaths[$manifest.FullName] = $true
                $inputFiles += $manifest
            }
        }
        if ($differentFg) { $inputFiles += Get-Item (Join-Path $fgDirectory 'inputs.json') }
        if ($differentUi) { $inputFiles += @(Get-ChildItem -LiteralPath $uiDirectory -Filter '*inputs.json' -File -Recurse) }
        foreach ($file in $inputFiles) {
            $data = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json -AsHashtable
            $inputs = if ($data -is [Collections.IDictionary]) { $data['inputs'] } else { $data }
            foreach ($inputRecord in $inputs) {
                if (-not $inputRecord.path -or -not $inputRecord.sha256) { throw "Unsupported input record: $($file.Name)" }
                if (-not $verified.ContainsKey($inputRecord.path)) {
                    $verified[$inputRecord.path] = (Get-FileHash -LiteralPath $inputRecord.path).Hash
                }
                if ($verified[$inputRecord.path] -ne $inputRecord.sha256) {
                    if ($inputRecord.path -ieq $pairReaderPath -and $inputRecord.sha256 -in $pairReaderHashes) { continue }
                    if ($partialManifestPaths[$file.FullName] -and $inputRecord.path -ieq $partialAllOrigin.runnerPath -and
                        $inputRecord.sha256 -in $partialAllOrigin.runnerHashes) { continue }
                    # A branch checkout can turn the same committed LF input
                    # into CRLF. Accept only these exact blob-derived bytes;
                    # external dependencies and other changes still fail.
                    if (-not $checkoutEquivalent.ContainsKey($inputRecord.path)) {
                        $relative = [IO.Path]::GetRelativePath($repo, $inputRecord.path).Replace('\','/')
                        if ($relative.StartsWith('../') -or [IO.Path]::IsPathRooted($relative)) {
                            throw "Suite all input changed: $($inputRecord.path)"
                        }
                        $gitBlob = [Diagnostics.Process]::new()
                        $gitBlob.StartInfo = [Diagnostics.ProcessStartInfo]::new('git')
                        $gitBlob.StartInfo.WorkingDirectory = $repo
                        $gitBlob.StartInfo.UseShellExecute = $false
                        $gitBlob.StartInfo.CreateNoWindow = $true
                        $gitBlob.StartInfo.RedirectStandardOutput = $true
                        $gitBlob.StartInfo.RedirectStandardError = $true
                        foreach ($argument in @('cat-file','blob',"$($allState.sourceCommit):$relative")) { $gitBlob.StartInfo.ArgumentList.Add($argument) }
                        $bytes = [IO.MemoryStream]::new()
                        try {
                            [void]$gitBlob.Start()
                            $gitBlob.StandardOutput.BaseStream.CopyTo($bytes)
                            $gitError = $gitBlob.StandardError.ReadToEnd()
                            $gitBlob.WaitForExit()
                            if ($gitBlob.ExitCode -ne 0) { throw "Cannot verify source input: $relative ($gitError)" }
                            $blob = $bytes.ToArray()
                        } finally { $bytes.Dispose(); $gitBlob.Dispose() }
                        $utf8 = [Text.UTF8Encoding]::new($false, $true)
                        $blobText = $utf8.GetString($blob)
                        if ($blobText.Contains("`r") -or $blobText.Contains([char]0)) { throw "Input is not a committed LF text file: $relative" }
                        $hashes = @([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($blob)),
                            [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($utf8.GetBytes($blobText.Replace("`n","`r`n")))))
                        if ($verified[$inputRecord.path] -notin $hashes) { throw "Suite all input changed: $($inputRecord.path)" }
                        $checkoutEquivalent[$inputRecord.path] = $hashes
                    }
                    if ($inputRecord.sha256 -notin $checkoutEquivalent[$inputRecord.path]) { throw "Suite all recorded input differs from source: $($inputRecord.path)" }
                }
            }
        }
        $summary['allEvidence'] = @{directory=$all;sourceCommit=$allState.sourceCommit;reused=[bool]$ReuseAllOutputDirectory;verifiedInputs=$verified.Count;checkoutLineEndingsOnly=@($checkoutEquivalent.Keys);fgDirectory=$fgDirectory;refreshedFg=[bool]$RefreshFg;uiDirectory=$uiDirectory;refreshedUi=[bool]$RefreshUi;uiRefreshOrigin=$uiOrigin;resumedSuites=$partialAllSuites}
        $required = @('report','ui','presets','unicode-input','branding','native','sdr-policy','lastgasp',
            'hdr-policy','scope','config','constants','control-mask','control-mask-execution','vulkan-control-mask',
            'fg-xefg','fg-native','lifecycle','bridge-motion','stage-plan','edit-reuse-policy',
            'present-frame-policy','capability-policy','adaptive-resolution','copy-slots')
        $reusableSuites = @{}
        foreach ($suite in $required) {
            $directory = if ($suite -eq 'fg-native') { $fgDirectory } elseif ($suite -eq 'ui') { $uiDirectory }
                elseif ($partialAllSuites[$suite]) { $partialAllSuites[$suite] } else { Join-Path $all $suite }
            $state = Get-Content (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            if ($state.status -ne 'Passed' -or ($suite -ceq 'ui' -and $differentUi -and $state.sourceCommit -cne $source)) {
                throw "Suite did not complete at the expected source: $suite"
            }
            $checks.Add(@{name="all/$suite";status='Passed';sourceCommit=$state.sourceCommit;evidence=$directory})
            if ($state.sourceCommit -ceq $source -or ($uiOrigin -and $state.sourceCommit -ceq $uiOrigin.commit)) {
                $reusableSuites[$suite] = $directory
            }
        }
        foreach ($suite in @('update','update-lifecycle')) {
            $reusableSuites[$suite] = Join-Path $all $suite
        }
        foreach ($suite in $partialAllSuites.Keys) { $reusableSuites[$suite] = $partialAllSuites[$suite] }
        $vulkan = $checks | Where-Object name -EQ 'all/vulkan-control-mask'
        $vulkan.status = 'NotRun'
        $vulkan['reason'] = 'Build passed; execution requires native Vulkan GPU/loader.'
        foreach ($case in @('test','f5-mixed','control-mask','adaptive-fg-service','adaptive-inline','present-guide-models')) {
            if (-not (Test-Path (Join-Path $fgDirectory "$case.stdout.log"))) { throw "Default FG group is missing: $case" }
        }
        $defaultLog = Get-Content (Join-Path $fgDirectory 'test.stdout.log') -Raw
        if ($defaultLog -notmatch 'D3D12 debug layer: enabled' -or $defaultLog -notmatch 'errors=0') {
            throw 'Required default FG Debug Layer/InfoQueue validation is absent; not a passed graphics-state check.'
        }
        $extra = Initialize-TestOutput (Join-Path $OutputDirectory 'independent')
        $plan = @($nativeCases | ForEach-Object { @{name="fg/$_";log="fg-$_";exe=(Join-Path $fgDirectory 'fg_native_tests.exe');arguments=@("--$_");evidence=$(if ($_ -eq 'source-lifecycle') {'CPU'} else {'WARP+MOCK'})} })
        $plan += @($bridgeCases | ForEach-Object { @{name="bridge/$_";log="bridge-$_";exe=(Join-Path $bridgeDirectory 'd3d11_bridge_motion_tests.exe');arguments=@('--warp',"--$_");evidence='WARP+MOCK'} })
        foreach ($case in $plan) { $checks.Add(@{name=$case.name;status='NotRun';reason='not reached';evidence=$case.evidence}) }
        $reusableCases = @{}
        $runnerHashes = @((Get-FileHash -LiteralPath $PSCommandPath).Hash,
            (Get-FileHash -LiteralPath (Join-Path $repo 'tests/test-support.ps1')).Hash)
        $priorRunnerHashes = @()
        if ($ResumeFrom -and $sameSetup -and $all -eq $resumeAll -and $prior.sourceCommit -cmatch '^[0-9a-f]{40}$') {
            $previousScript = @(& git --no-optional-locks -C $repo show "$($prior.sourceCommit):tools/run-release-preflight.ps1")
            if ($LASTEXITCODE -eq 0 -and $previousScript.Count) {
                # The runner SHA is a coarse guard. Recover old fingerprints
                # only when the actual independent plan and invocation are unchanged.
                $oldText = ($previousScript -join "`n") + "`n"
                $nowText = [IO.File]::ReadAllText($PSCommandPath).Replace("`r`n","`n")
                $marker = '        $runtimeIdentity = [ordered]@{'
                $oldStart = $oldText.LastIndexOf($marker)
                $oldCore = $oldText.Substring($oldStart, $oldText.LastIndexOf('        $extraOutcome =')-$oldStart)
                $nowStart = $nowText.LastIndexOf($marker)
                $nowCore = $nowText.Substring($nowStart, $nowText.LastIndexOf('        $extraOutcome =')-$nowStart)
                $start = '        $extra = Initialize-TestOutput'
                $end = '        $runnerHashes ='
                function Get-IndependentPlan([string]$Text) {
                    $from = $Text.IndexOf($start); $to = $Text.IndexOf($end, $from)
                    return $Text.Substring($from, $to-$from)
                }
                $first = $nowCore.IndexOf('                if (!$checkpoint -and $priorRunnerHashes.Count) {')
                $next = $nowCore.IndexOf("`n                if ("+'$checkpoint'+') {', $first)
                $normalized = $nowCore.Remove($first, $next-$first+1)
                if (($normalized -ceq $oldCore) -and (Get-IndependentPlan $oldText) -ceq (Get-IndependentPlan $nowText)) {
                    $priorResultBody = Get-Content -LiteralPath (Join-Path $ResumeFrom 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                    $originalSha = [string]$priorResultBody.entrySha256
                    $priorRunnerHashes = @($oldText,$oldText.Replace("`n","`r`n") | ForEach-Object {
                        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
                    } | Where-Object { $_ -ceq $originalSha })
                }
            }
        }
        $runtimeIdentity = [ordered]@{
            os=[Environment]::OSVersion.VersionString
            architecture=[Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString()
            flags=@(Get-ChildItem Env:NR_NEXUS_TEST_* | Where-Object Name -NotIn @('NR_NEXUS_TEST_RETENTION','NR_NEXUS_TEST_KEEP_RAW') |
                Sort-Object Name | ForEach-Object { "$($_.Name)=$($_.Value)" })
        }
        $caseInputs = @{}
        foreach ($case in $plan) {
            $record = $checks | Where-Object name -EQ $case.name
            $caseOutput = Initialize-TestOutput (Join-Path $extra $case.log)
            $record['logs'] = $caseOutput
            try {
                if (!$caseInputs.ContainsKey($case.exe)) {
                    $manifest = Join-Path (Split-Path -Parent $case.exe) 'inputs.json'
                    $caseInputs[$case.exe] = @((Get-FileHash -LiteralPath $case.exe).Hash,
                        (Get-FileHash -LiteralPath $manifest).Hash)
                    $built = (Get-Content -LiteralPath (Join-Path (Split-Path -Parent $case.exe) 'result.json') -Raw |
                        ConvertFrom-Json -AsHashtable).buildIdentity
                    if (!$built -or $built.executableSha256 -cne $caseInputs[$case.exe][0] -or
                        $built.inputsSha256 -cne $caseInputs[$case.exe][1]) {
                        throw "Independent case inputs differ from build receipt: $($case.exe)"
                    }
                }
                $identityJson = ConvertTo-Json -InputObject @($case.name, $case.arguments, $runnerHashes,
                    $runtimeIdentity, $caseInputs[$case.exe]) -Compress -Depth 5
                $fingerprint = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData(
                    [Text.Encoding]::UTF8.GetBytes($identityJson)))
                $record['executableSha256'] = $caseInputs[$case.exe][0]
                $oldCase = if ($ResumeFrom) { Join-Path $ResumeFrom "independent/$($case.log)" }
                $checkpoint = Read-IndependentCheckpoint $oldCase $fingerprint
                if (!$checkpoint -and $priorRunnerHashes.Count) {
                    $priorFingerprints = @(foreach ($oldHash in $priorRunnerHashes) {
                        $oldIdentity = ConvertTo-Json -InputObject @($case.name,$case.arguments,
                            @($oldHash,$runnerHashes[1]),$runtimeIdentity,$caseInputs[$case.exe]) -Compress -Depth 5
                        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($oldIdentity)))
                    })
                    foreach ($priorFingerprint in $priorFingerprints) {
                        $checkpoint = Read-IndependentCheckpoint $oldCase $priorFingerprint
                        if ($checkpoint) { break }
                    }
                }
                if ($checkpoint) {
                    foreach ($name in @('test.stdout.log','test.stderr.log')) {
                        Copy-Item -LiteralPath (Join-Path $oldCase $name) -Destination (Join-Path $caseOutput $name)
                    }
                    $record['reusedFrom'] = $oldCase
                } else {
                    Invoke-TestProcess $case.exe $caseOutput 'test' $case.arguments -TimeoutMilliseconds 180000
                }
                Write-IndependentCheckpoint $caseOutput $fingerprint $(if ($checkpoint) { $checkpoint.sourceCommit } else { $source })
                Complete-TestOutput $caseOutput
                $record.status = 'Passed'; [void]$record.Remove('reason')
                if ($case.name.StartsWith('fg/')) { $reusableCases[$case.name.Substring(3)] = $record }
            } catch {
                $record.status = 'Failed'; $record.reason = $_.Exception.Message
                Complete-TestOutput $caseOutput -Outcome Failed
            }
        }
        $extraOutcome = if (@($checks | Where-Object status -EQ 'Failed').Count) {'Failed'} else {'Passed'}
        Complete-TestOutput $extra -Outcome $extraOutcome
        foreach ($name in @('NATIVE_GPU','NATIVE_NGX','same-stage-model-pair','same-stage-mixed-pair')) {
            $checks.Add(@{name=$name;status='NotRun';reason='Requires a separately coordinated native window.'})
        }
        foreach ($name in @('IN_GAME','VISUAL','DEV-only diagnostics/control','HDR format variants')) {
            $checks.Add(@{name=$name;status='NotRun';reason='Outside the selected release preflight scope; no result inferred from other cases.'})
        }
        if ($extraOutcome -eq 'Failed') { throw 'Independent preflight cases failed; see individual results.' }

        foreach ($test in @('evidence','publishing')) {
            $directory = Join-Path $OutputDirectory "ci-$test"
            & (Join-Path $repo "tests/run-ci-$test-tests.ps1") -OutputDirectory $directory
            $resultPath = Join-Path $directory 'result.json'
            $result = Get-Content -LiteralPath $resultPath -Raw | ConvertFrom-Json -AsHashtable
            if ($result.status -cne 'Passed') { throw "Local CI $test tests did not pass." }
            $checks.Add(@{name="ci/$test";status='Passed';sourceCommit=$source;evidence=$resultPath
                evidenceSha256=(Get-FileHash -LiteralPath $resultPath).Hash})
        }
        $core = Join-Path $OutputDirectory 'ci-core'
        & (Join-Path $PSScriptRoot 'ci-core.ps1') -OutputDirectory $core -ReusableSuites $reusableSuites `
            -ReusableIndependentCases $reusableCases -UiRefreshOriginCommit $(if ($uiOrigin) { $uiOrigin.commit }) `
            -PartialAllCheckpoint $partialAllCheckpoint -PartialAllSetup $setup `
            -ResumeFrom $(if ($ResumeFrom) { Join-Path $ResumeFrom "ci-core" }) @compileInputs
        $corePath = Join-Path $core 'result.json'
        $coreResult = Get-Content -LiteralPath $corePath -Raw | ConvertFrom-Json -AsHashtable
        $tree = (& git --no-optional-locks -C $repo rev-parse 'HEAD^{tree}').Trim()
        if ($coreResult.status -cne 'Passed' -or $coreResult.releaseParity.status -cne 'Passed' -or
            $coreResult.sourceCommit -cne $source -or $coreResult.sourceTree -cne $tree) {
            throw 'Local CI core lacks exact-source Passed parity evidence.'
        }
        $checks.Add(@{name='ci/core';status='Passed';sourceCommit=$source;sourceTree=$tree;evidence=$corePath
            evidenceSha256=(Get-FileHash -LiteralPath $corePath).Hash})
    } else {
        if ($ReuseAllOutputDirectory -or $RefreshUi) { throw 'Native mode does not rerun or consume Suite all.' }
        if ($previousCl -match 'NR_NEXUS_TEST_WARP_ONLY') { throw 'Native mode conflicts with the inherited WARP-only build guard.' }
        $summary['softwareDefaultGroups'] = 'NotRun in this native branch; use the separate Software result.'
        $arguments = @{Suite=@('fg-native');OutputDirectory=(Join-Path $OutputDirectory 'native');RetentionMode='Standard'}
        if ($Mode -eq 'NativeGpu') {
            # Compile once, then keep separate receipts for the existing core,
            # pre-FG and copy-chain cases affected by the release fixes.
            $arguments.BuildOnly = $true
            $hardwareCases = @('native-full-hardware','native-prefg-resolution-hardware','present-chain-hardware')
            foreach ($case in $hardwareCases) {
                $checks.Add(@{name=$case;status='NotRun';evidence='NATIVE_GPU+MOCK';reason='not started'})
            }
            $hardwareOutcome = 'Failed'
            try {
                & (Join-Path $PSScriptRoot 'run-tests.ps1') @arguments
                $executable = Join-Path $arguments.OutputDirectory 'fg-native/fg_native_tests.exe'
                foreach ($record in $checks) {
                    $caseOutput = Initialize-TestOutput (Join-Path $OutputDirectory $record.name)
                    $record['logs'] = $caseOutput
                    $record['executableSha256'] = (Get-FileHash $executable).Hash
                    try {
                        Invoke-TestProcess $executable $caseOutput 'test' @("--$($record.name)") -TimeoutMilliseconds 180000
                        Complete-TestOutput $caseOutput
                        $record.status='Passed'; [void]$record.Remove('reason')
                    } catch {
                        $record.status='Failed'; $record.reason=$_.Exception.Message
                        Complete-TestOutput $caseOutput -Outcome Failed
                        throw
                    }
                }
                $hardwareOutcome = 'Passed'
            } finally {
                # BuildOnly deliberately retains its registration until its
                # caller has finished consuming the compiled executable.
                foreach ($directory in @((Join-Path $arguments.OutputDirectory 'fg-native'), $arguments.OutputDirectory)) {
                    if (Test-Path (Join-Path $directory 'artifact-lifecycle.json')) {
                        Complete-TestOutput $directory -Outcome $hardwareOutcome
                    }
                }
            }
        } else {
            $fgCase = 'control-mask-native-ngx-fg'
            $resizeCase = 'control-mask-native-ngx-resize'
            $checks.Add(@{name=$fgCase;case=$fgCase;status='NotRun';evidence='NATIVE_GPU+NATIVE_NGX+MOCK_XeFG';
                output=$arguments.OutputDirectory;reason='not reached';
                report=(Join-Path $arguments.OutputDirectory 'fg-native/xefg-inline-handoff-native.json')})
            foreach ($condition in @('full','on-demand')) {
                $name = "adaptive-preparation-cost-$condition"
                $output = Join-Path $OutputDirectory $name
                $directory = Join-Path $output 'fg-native'
                $checks.Add(@{name=$name;case=$resizeCase;condition=$condition;status='NotRun';
                    evidence='NATIVE_GPU+NATIVE_NGX';output=$output;reason='not reached';
                    stdout=(Join-Path $directory "$resizeCase.stdout.log");
                    report=(Join-Path $directory 'adaptive-preparation-cost.json')})
            }
            foreach ($pair in @(@('NativeNgxProjectIdPath',$NativeNgxProjectIdPath),@('NativeNgxSdkLibraryDirectory',$NativeNgxSdkLibraryDirectory),@('NativeNgxRuntimePath',$NativeNgxRuntimePath))) {
                if (-not $pair[1] -or -not (Test-Path -LiteralPath $pair[1])) {
                    $reason = "Native NGX dependency missing: $($pair[0])"
                    foreach ($record in $checks) { $record.reason = $reason }
                    throw $reason
                }
                $arguments[$pair[0]] = $pair[1]
            }
            if (-not $NativeNgxSrRuntimePath -or -not (Test-Path -LiteralPath $NativeNgxSrRuntimePath -PathType Leaf)) {
                $reason = 'Native NGX dependency missing: -NativeNgxSrRuntimePath must point to an existing SR DLL.'
                foreach ($record in $checks) { $record.reason = $reason }
                throw $reason
            }
            $arguments.NativeNgxSrRuntimePath = $NativeNgxSrRuntimePath
            $arguments.DevControlMode = 'Off'
            $previousCost = $env:NR_NEXUS_TEST_RESIZE_PREPARATION_COST
            $fullInput = $null
            foreach ($record in $checks) {
                $arguments.NativeCase = @($record.case)
                $arguments.OutputDirectory = $record.output
                $condition = $record['condition']
                try {
                    if ($condition) { $env:NR_NEXUS_TEST_RESIZE_PREPARATION_COST = $condition }
                    & (Join-Path $PSScriptRoot 'run-tests.ps1') @arguments
                    if ($condition) {
                        $expected = "PASS adaptive-preparation-cost evidence=NATIVE_GPU+NATIVE_NGX condition=$condition levels=3 passes=1 steady_per_tier=24 readbacks=2"
                        if (@(Get-Content -LiteralPath $record.stdout | Where-Object { $_ -ceq $expected }).Count -ne 1) {
                            throw "Expected exactly one '$expected' in $($record.stdout)."
                        }
                        $cost = Get-Content -LiteralPath $record.report -Raw | ConvertFrom-Json -AsHashtable
                        if ($cost['schema'] -cne 'nr-nexus-adaptive-preparation-cost/1' -or $cost['status'] -cne 'Passed' -or
                            $cost['evidence'] -cne 'NATIVE_GPU+NATIVE_NGX' -or $cost['condition'] -cne $condition -or
                            $cost['host_sr'] -cne 'NATIVE_NGX' -or $cost['requested_model'] -cne 'B' -or
                            $cost['passes'] -ne 1 -or $cost['plan']['levels'] -ne 3 -or -not $cost['input']) {
                            throw "Invalid adaptive preparation cost receipt for $condition."
                        }
                        $inputIdentity = ConvertTo-Json -InputObject $cost.input -Depth 8 -Compress
                        if ($condition -eq 'full') { $fullInput = $inputIdentity }
                        elseif ($inputIdentity -cne $fullInput) { throw 'Full and on-demand cost receipts have different inputs.' }
                    } else {
                        $handoff = Get-Content -LiteralPath $record.report -Raw | ConvertFrom-Json -AsHashtable
                        $expectedStages = @('Present', 'Render', 'Present', 'Upscaled', 'Present')
                        if ($handoff -isnot [Collections.IDictionary] -or
                            $handoff['schema'] -cne 'nr-nexus-xefg-inline-handoff/1' -or
                            $handoff['status'] -cne 'Passed' -or $handoff['evidence'] -cne $record.evidence -or
                            $handoff['case'] -cne 'xefg-held-inline-handoff' -or
                            $handoff['phases'] -isnot [array] -or $handoff.phases.Count -ne $expectedStages.Count) {
                            throw 'Native FG requires a Passed xefg-held-inline-handoff report with all five phases.'
                        }
                        if ($handoff['sr_evidence'] -cne 'NATIVE_NGX' -or
                            $handoff['sdk_fg']['on_samples'] -lt 10 -or $handoff['sdk_fg']['off_samples'] -ne 0) {
                            throw 'Native handoff requires real SR and FG held on across all delivered frames.'
                        }
                        $previousSequence = 0L
                        for ($phaseIndex = 0; $phaseIndex -lt $expectedStages.Count; $phaseIndex++) {
                            $phase = $handoff.phases[$phaseIndex]
                            if ($phase -isnot [Collections.IDictionary] -or $phase['stage'] -isnot [string] -or
                                $phase.stage -cne $expectedStages[$phaseIndex] -or $phase['frames'] -isnot [array] -or
                                $phase.frames.Count -ne 2) {
                                throw "Native FG handoff phase $($phaseIndex + 1) must be $($expectedStages[$phaseIndex])."
                            }
                            foreach ($frame in $phase.frames) {
                                if ($frame['accepted_evaluate_sequence'] -le $previousSequence -or
                                    $frame['delivery_complete'] -ne $true -or $frame['readback_complete'] -ne $true -or
                                    $frame['readback_pixels'] -le 0 -or $frame['gpu_fence_healthy'] -ne $true -or
                                    $frame['readback_fence_value'] -le 0 -or
                                    $frame['readback_fence_completed'] -lt $frame.readback_fence_value -or
                                    $frame['sdk_fg_enabled'] -ne $true) {
                                    throw 'Native FG handoff lacks a fresh accepted Evaluate, complete delivery or healthy readback.'
                                }
                                $previousSequence = $frame.accepted_evaluate_sequence
                            }
                        }
                        $nestedDeliveries = $handoff['nested_sr_deliveries']
                        if ($nestedDeliveries -isnot [array] -or $nestedDeliveries.Count -ne 2) {
                            throw 'Native nested SR requires two actual delivered frames.'
                        }
                        $nestedAccepted = 0L
                        $nestedCompleted = 0L
                        foreach ($frame in $nestedDeliveries) {
                            if ($frame -isnot [Collections.IDictionary] -or $frame['delivery'] -cne 'DELIVERED' -or
                                $frame['accepted_evaluate_sequence'] -isnot [long] -or $frame.accepted_evaluate_sequence -le $nestedAccepted -or
                                $frame['completed_group_sequence'] -isnot [long] -or $frame.completed_group_sequence -le $nestedCompleted -or
                                $frame['readback_pixels'] -isnot [long] -or $frame.readback_pixels -le 0 -or
                                $frame['readback_fence_value'] -isnot [long] -or $frame.readback_fence_value -le 0 -or
                                $frame['readback_fence_completed'] -isnot [long] -or $frame.readback_fence_completed -lt $frame.readback_fence_value -or
                                $frame['gpu_fence_healthy'] -isnot [bool] -or -not $frame.gpu_fence_healthy -or
                                $frame['sdk_fg_enabled'] -isnot [bool] -or -not $frame.sdk_fg_enabled -or
                                $frame['outer_enhanced_output_matches'] -isnot [bool] -or -not $frame.outer_enhanced_output_matches) {
                                throw 'Native nested SR requires distinct accepted and completed sequences with healthy delivered readback and matching outer output.'
                            }
                            $nestedAccepted = $frame.accepted_evaluate_sequence
                            $nestedCompleted = $frame.completed_group_sequence
                        }
                        $nestedFailure = $handoff['nested_sr_failure']
                        if ($nestedFailure -isnot [Collections.IDictionary] -or
                            $nestedFailure['evidence'] -cne 'NATIVE_GPU+MOCK_SR_FAILURE' -or
                            $nestedFailure['nr_evaluate_count'] -isnot [long] -or $nestedFailure.nr_evaluate_count -ne 0 -or
                            $nestedFailure['new_completed_groups'] -isnot [long] -or $nestedFailure.new_completed_groups -ne 0 -or
                            $nestedFailure['output_unchanged'] -isnot [bool] -or -not $nestedFailure.output_unchanged) {
                            throw 'Native nested SR failure must preserve output with zero NR Evaluate and zero new completed groups.'
                        }
                        $nestedSourceOutput = $handoff['nested_source_output']
                        if ($nestedSourceOutput -isnot [Collections.IDictionary] -or $nestedSourceOutput['status'] -cne 'NotRun' -or
                            $nestedSourceOutput['reason'] -isnot [string] -or [string]::IsNullOrWhiteSpace($nestedSourceOutput.reason)) {
                            throw 'Native nested SourceOutput must remain NotRun with its reported format limitation.'
                        }
                        $record.stages = @($handoff.phases | ForEach-Object stage)
                        $record.nestedSrDeliveries = $nestedDeliveries
                        $record.nestedSrFailure = $nestedFailure
                        $record.nestedSourceOutput = $nestedSourceOutput
                    }
                    $record.reportSha256 = (Get-FileHash -LiteralPath $record.report).Hash
                    $caseDirectory = Join-Path $record.output 'fg-native'
                    $archive = Archive-NativeExecutable $caseDirectory
                    $record.executable = $archive.executable
                    $record.frozenInputsManifest = $archive.frozenInputsManifest
                    $record.status = 'Passed'
                    [void]$record.Remove('reason')
                } catch {
                    $record.status = 'Failed'
                    $record.reason = $_.Exception.Message
                    throw
                } finally {
                    $env:NR_NEXUS_TEST_RESIZE_PREPARATION_COST = $previousCost
                }
            }
        }
    }
    if ((& git --no-optional-locks -C $repo rev-parse HEAD).Trim() -ne $source) { throw 'Source commit changed during preflight.' }
    $outcome = 'Passed'
} catch {
    $summary['error'] = $_.Exception.Message
    throw
} finally {
    $env:CL = $previousCl
    $summary.status = $outcome
    $summary['finishedUtc'] = [DateTimeOffset]::UtcNow.ToString('o')
    $summary | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    Complete-TestOutput $OutputDirectory -Outcome $(if ($outcome -eq 'Passed') { 'Passed' } else { 'Failed' })
    if ($Mode -ne 'CandidateAcceptance') {
        try { Invoke-TestWorkspaceMaintenanceIfDue }
        catch { Write-Warning "Historical test maintenance could not run: $($_.Exception.Message)" }
    }
}
