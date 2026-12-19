[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'tmp/ci-tests/core'),
    [string]$BuildProject = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.vcxproj'),
    [string]$ShaderIncludeDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build/dlss5.include'),
    [hashtable]$ReusableSuites = @{},
    [hashtable]$ReusableIndependentCases = @{},
    [string]$ResumeFrom,
    [string]$UiRefreshOriginCommit,
    [string]$PartialAllCheckpoint,
    [hashtable]$PartialAllSetup = @{}
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $repo 'tests/test-support.ps1')
. (Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1')
. (Join-Path $PSScriptRoot 'release-ui-cache.ps1')
. (Join-Path $PSScriptRoot 'release-all-resume.ps1')
$OutputDirectory = Initialize-TestOutput $OutputDirectory
$previousCl = $env:CL
$outcome = 'Failed'
$policySuites = @('edit-reuse-policy','present-frame-policy','capability-policy','adaptive-resolution')
$srSuites = @('sr-policy','sr-driver','sr-provider-resolution','sr-ffx-dx12','sr-ffx-vk','sr-fsr2-dx12','sr-fsr2-dx11','sr-fsr2-vk','sr-fsr3-dx11','sr-xess-dx12','sr-xess-vk')
$suites = @('native','sdr-policy','hdr-policy','scope','config','constants','stage-plan') +
    $policySuites + $srSuites + @('copy-slots','temporal-guides','temporal-submission','standalone-camera','standalone-xefg','standalone-vfg','temporal-media','temporal-opti-ffx','temporal-ffx-vulkan','lifecycle','fg-native','look-motion-ring','update','update-lifecycle')
$explicitOffSuites = $srSuites + @('fg-native','look-motion-ring','adaptive-resolution','update','update-lifecycle','temporal-guides','temporal-submission','standalone-camera','standalone-xefg','standalone-vfg','temporal-media','temporal-opti-ffx','temporal-ffx-vulkan')
$independentCases = [ordered]@{
    'native-prefg-resolution'='^PASS native-prefg-resolution hardware=0 steady_pairs_observed='
    'present-chain'='^PASS B1 WARP format=DXGI_FORMAT_R8G8B8A8_UNORM source_input='
    'adaptive-status'='^PASS case=adaptive-status evidence=MOCK$'
    'output-framerate-registration'='^PASS case=output-framerate-registration evidence=WARP\+MOCK dev=0$'
    'output-framerate-sdk'='^PASS output SDK callback ownership and count provenance evidence=MOCK$'
    'native-options-delayed'='^PASS case=native-options-delayed evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-contracts-public'='^PASS case=nr-edit-reuse-contracts-public evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-render-contracts'='^PASS case=nr-edit-reuse-render-contracts evidence=WARP\+MOCK dev=0$'
    'look-chain-exit'='^PASS case=look-chain-exit evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-present-contracts'='^PASS case=nr-edit-reuse-present-contracts evidence=WARP\+MOCK dev=0$'
    'nr-edit-reuse-xefg-contracts'='^PASS case=nr-edit-reuse-xefg-contracts evidence=WARP\+MOCK dev=0$'
}
$adaptiveContractReceipts = @{
    'nr-edit-reuse-render-contracts'='^ADAPTIVE_DELIVERY_RENDER evidence=WARP\+MOCK rejected_sr_color_restored=1 recovered_reset=1$'
    'nr-edit-reuse-present-contracts'=@(
        '^ADAPTIVE_DELIVERY_PRESENT evidence=WARP\+MOCK failed_signal_writes=1 recovered_reset=1 base_claim_delta=0$'
        '^ADAPTIVE_OUTPUT_SOURCE evidence=WARP\+MOCK framed_tags=1 legacy_tags=1 actual_sr=1 release_revoked=1$'
        '^ADAPTIVE_OUTPUT_NGX evidence=WARP\+MOCK stages=Render,Upscaled intermediate=1 full_copy=1 rejected_partial_recording_unsubmitted=1$'
    )
    'nr-edit-reuse-xefg-contracts'='^ADAPTIVE_DELIVERY_XEFG evidence=WARP\+MOCK rejected_proxy=1 restored_anchor=1 late_receipt=ignored$'
}
$summary = [ordered]@{ schema='nr-nexus-ci-core/1'; status='Running'
    sourceCommit=(& git --no-optional-locks -C $repo rev-parse HEAD)
    sourceTree=(& git --no-optional-locks -C $repo rev-parse 'HEAD^{tree}')
    evidence='STATIC / CPU / MOCK / WARP+MOCK'; suites=$suites; independent=@() }

function Get-CoreCaseReceipt([string]$Case, [string]$Stdout, [string]$Pattern) {
    # A mistyped flag can return zero after running the default FG group.
    $receipts = @(Get-Content -LiteralPath $Stdout | Where-Object { $_ -cmatch $Pattern })
    if ($receipts.Count -ne 1) { throw "Missing or ambiguous receipt for $Case`: $Stdout" }
    return $receipts[0]
}


function Resume-CoreParityFinalization {
    param([string]$PriorDirectory, [string]$Repository, $CurrentContext, $Registration, [hashtable]$Partial, [hashtable]$CompileInputs)
    if (!$PriorDirectory) { return }
    Assert-TestArtifactPath $PriorDirectory
    $priorPath = Join-Path $PriorDirectory 'result.json'
    if (!(Test-Path -LiteralPath $priorPath -PathType Leaf)) { return }
    $prior = Get-Content -LiteralPath $priorPath -Raw | ConvertFrom-Json -AsHashtable
    if ($prior['schema'] -cne 'nr-nexus-ci-core/1' -or $prior['status'] -cne 'Failed' -or
        !$prior['releaseParity'] -or $prior.releaseParity.status -cne 'Failed' -or
        !$prior.releaseParity.builds['ui'] -or !$prior['candidateReceiptContracts'] -or
        $prior.candidateReceiptContracts.status -cne 'Passed' -or !$prior['lookAccumulation'] -or
        $prior.lookAccumulation.status -cne 'passed' -or @($prior.independent | Where-Object status -CNE 'Passed').Count) { return }
    $previous = [string]$prior.sourceCommit
    if ($previous -cnotmatch '^[0-9a-f]{40}$') { return }
    & git --no-optional-locks -C $Repository merge-base --is-ancestor $previous $CurrentContext.commit
    if ($LASTEXITCODE -ne 0) { return }
    $tree = (& git --no-optional-locks -C $Repository rev-parse "$previous^{tree}").Trim()
    $changed = @(& git --no-optional-locks -C $Repository diff --name-only $previous $CurrentContext.commit)
    if ($LASTEXITCODE -ne 0 -or $tree -cne $prior.sourceTree -or @($changed | Where-Object {
        $_ -cnotin @('README.md','tools/ci-core.ps1','tools/check-release-experiment-parity.ps1','tools/release-experiment-parity.json','tools/release-all-resume.ps1','tools/run-release-preflight.ps1')
    }).Count -or @(git --no-optional-locks -C $Repository status --porcelain=v1 --untracked-files=all).Count) { return }

    $setup = Get-Content -LiteralPath (Join-Path (Split-Path -Parent $PriorDirectory) 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
    Assert-ReleaseUiCompileSetup $setup.setup $CompileInputs
    $previousContext = Get-ReleaseUiPriorBuildContext $CurrentContext @{commit=$previous;tree=$tree}
    $ordinary = Get-Content -LiteralPath (Join-Path $PriorDirectory 'ordinary-origins.json') -Raw | ConvertFrom-Json -AsHashtable
    $dev = Get-Content -LiteralPath (Join-Path $PriorDirectory 'dev-origins.json') -Raw | ConvertFrom-Json -AsHashtable
    $hashes = @{}
    $readerPath = Join-Path $PSScriptRoot 'check-release-experiment-parity.ps1'
    $reader = @{runnerPath=$readerPath;runnerHashes=@(Get-ReleasePairReaderHashes $Repository $previous)}
    foreach ($suite in $suites) {
        $dir = $ordinary[$suite]
        Assert-TestArtifactPath $dir
        $state = Get-Content -LiteralPath (Join-Path $dir 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or (Split-Path -Leaf $dir) -cne $suite) {
            throw "Missing prior ordinary suite: $suite."
        }
        if ($state.sourceCommit -cne $previous) {
            if (!$Partial -or $state.sourceCommit -cne $Partial.commit -or
                $dir -ine (Read-ReleaseAllPassedSuite $Partial $suite $hashes)) {
                throw "Unverified prior source for ordinary suite: $suite."
            }
        } else {
            if ($suite -cin @('config','constants')) {
                $null = Get-CoreCaseReceipt $suite (Join-Path $dir 'run.log') '^status=passed$'
                $map = Get-Content -LiteralPath (Join-Path $dir 'input-hashes.json') -Raw | ConvertFrom-Json -AsHashtable
                $inputs = @($map.GetEnumerator() | ForEach-Object { @{path=$_.Key;sha256=$_.Value} })
            } elseif ($suite -ceq 'lifecycle') {
                $exit = Get-Content -LiteralPath (Join-Path $dir 'host-exit.json') -Raw | ConvertFrom-Json -AsHashtable
                $null = Get-CoreCaseReceipt $suite (Join-Path $dir 'host.stdout.log') '^[1-9][0-9]* checks, 0 failures; process exit naturally reclaims pinned DLLs$'
                $outputs = @(Get-Content -LiteralPath (Join-Path $dir 'outputs.json') -Raw | ConvertFrom-Json -AsHashtable)
                if ($exit.exit_code -ne 0 -or !(Test-ReleaseAllManifestInputs $outputs $hashes $null)) { throw 'Lifecycle output differs.' }
                $inputs = @(Get-Content -LiteralPath (Join-Path $dir 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable) +
                    @(Get-Content -LiteralPath (Join-Path $dir 'dependency-inputs.json') -Raw | ConvertFrom-Json -AsHashtable)
            } else {
                $record = Get-Content -LiteralPath (Join-Path $dir 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($record.suite -cne $suite -or $record.build -cne 'passed' -or $record.run -cne 'passed') {
                    throw "Missing ordinary suite evidence: $suite."
                }
                $inputs = @(Get-Content -LiteralPath (Join-Path $dir 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable)
            }
            if (!(Test-ReleaseAllManifestInputs $inputs $hashes $reader)) { throw "Ordinary suite inputs changed: $suite." }
        }
    }
    $ordinary['bridge-motion'] = Join-Path $PriorDirectory 'bridge-suites/bridge-motion'
    $ordinary['ui'] = Join-Path $PriorDirectory 'suites/ui'
    $dev['ui'] = Join-Path $PriorDirectory 'dev-suites/ui'
    $suiteNames = @($Registration.rows | ForEach-Object { $_.cases | ForEach-Object { $_.suite } } | Sort-Object -Unique)
    $builds = @{}
    $compiler = Get-ReleaseUiCompilerIdentity
    foreach ($suite in $suiteNames) {
        $off = $ordinary[$suite]; $on = $dev[$suite]
        if (!$off -or !$on) { throw "Missing completed Core paths: $suite." }
        foreach ($variant in @(@{mode='Off';path=$off},@{mode='On';path=$on})) {
            Assert-TestArtifactPath $variant.path
            $state = Get-Content -LiteralPath (Join-Path $variant.path 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            $expected = $previous
            if ($suite -ceq 'update' -and $variant.mode -ceq 'Off' -and $Partial -and
                $off -ieq (Read-ReleaseAllPassedSuite $Partial $suite $hashes)) { $expected = $Partial.commit }
            if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $expected) {
                throw "Missing exact completed Core receipt: $suite $($variant.mode)."
            }
        }
        if ($suite -ceq 'ui') {
            $pair = [ordered]@{}
            foreach ($mode in 'Off','On') {
                $directory = if ($mode -ceq 'Off') { $off } else { $on }
                $record = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
                $id = $record.buildIdentity
                $manifest = Get-Content -LiteralPath (Join-Path $directory 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable
                if (!(Test-ReleaseAllManifestInputs @($manifest.inputs) $hashes $null)) { throw "Monitor session inputs changed: $mode." }
                $null = Get-CoreCaseReceipt "monitor-session/$mode" (Join-Path $directory 'monitor-session.stdout.log') '^PASS production monitor session evidence cases; checks=[1-9][0-9]*$'
                if ($record.build -cne 'passed' -or $record.run -cne 'passed' -or $id.mode -cne $mode -or
                    $id.cases -cnotcontains 'monitor-session' -or
                    (Get-FileHash -LiteralPath (Join-Path $directory 'ui-menu-tests.exe')).Hash -cne $id.executableSha256) {
                    throw "Missing completed monitor-session $mode identity."
                }
                $pair[$mode] = $id
            }
            if ($pair.Off.executableSha256 -ceq $pair.On.executableSha256) { throw 'Monitor session requires distinct executables.' }
            $builds[$suite] = $pair
        } else {
            $offContext = $previousContext
            if ($suite -ceq 'update' -and $Partial -and $off -ieq (Read-ReleaseAllPassedSuite $Partial $suite $hashes)) {
                $partialTree = (& git --no-optional-locks -C $Repository rev-parse "$($Partial.commit)^{tree}").Trim()
                $offContext = Get-ReleaseUiPriorBuildContext $CurrentContext @{commit=$Partial.commit;tree=$partialTree}
            }
            $pair = Assert-ReleaseParityBuildPair $suite $off $on $previousContext $offContext $reader.runnerHashes
            Assert-ReleaseUiCompilerIdentity $pair.Off $compiler
            Assert-ReleaseUiCompilerIdentity $pair.On $compiler
            $builds[$suite] = $pair
        }
    }
    foreach ($suite in $policySuites) {
        $policy = Get-Content -LiteralPath (Join-Path $ordinary[$suite] 'result.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($policy.dependency_policy -cne 'passed') { throw "Missing static dependency isolation: $suite." }
    }
    $devController = Get-Content -LiteralPath (Join-Path $dev['adaptive-resolution'] 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    if ($devController.dependency_policy -cne 'passed') { throw 'DEV controller requires STATIC dependency isolation.' }
    $caseDirs = @{}
    $seen = @{}
    foreach ($case in $independentCases.Keys) {
        # The DEV decision has the same name as the ordinary checkpoint.
        $completed = @($prior.independent | Where-Object {
            $_.name -ceq $case -and $_.executableSha256 -ceq $builds['fg-native'].Off.executableSha256
        })
        $fresh = $ReusableIndependentCases[$case]
        if ($completed.Count -ne 1) {
            throw "Finalization needs the verified independent checkpoint: $case."
        }
        if ($fresh -and $fresh.executableSha256 -cne $completed[0].executableSha256) { throw "Independent EXE differs: $case." }
        $caseDir = if ($fresh) { $fresh.logs } else { $completed[0].logs }
        $caseSource = if ($fresh) { $CurrentContext.commit } else { $previous }
        Assert-TestArtifactPath $caseDir
        $done = Get-Content -LiteralPath (Join-Path $caseDir 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($done.status -cne 'Passed' -or $done.sourceCommit -cne $caseSource) { throw "Independent checkpoint source differs: $case." }
        $caseDirs[$case] = $caseDir
        $log = Join-Path $caseDir 'test.stdout.log'
        $seen[$case] = Get-CoreCaseReceipt $case $log $independentCases[$case]
        if ($adaptiveContractReceipts.ContainsKey($case)) { foreach ($pattern in $adaptiveContractReceipts[$case]) { $null = Get-CoreCaseReceipt $case $log $pattern } }
    }
    $bridgeLog = Join-Path $ordinary['bridge-motion'] 'warp-edit-reuse-production.stdout.log'
    $null = Get-CoreCaseReceipt 'bridge-edit-reuse-production' $bridgeLog '^PASS case=bridge-edit-reuse-production evidence=WARP\+MOCK dev=0$'
    $decision = Get-CoreCaseReceipt 'native-present-decision' (Join-Path $dev['fg-native'] 'native-present-decision.stdout.log') '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$'
    $rows = @(foreach ($row in $Registration.rows) {
        $cases = @(foreach ($case in $row.cases) {
            $pair = $builds[$case.suite]
            if ($pair.On.cases -cnotcontains $case.name) { throw "Missing DEV invocation: $($case.suite)/$($case.name)" }
            $off = if ($case.suite -ceq 'fg-native' -and $caseDirs[$case.name]) { Join-Path $caseDirs[$case.name] 'test.stdout.log' } else {
                if ($pair.Off.cases -cnotcontains $case.name) { throw "Missing ordinary invocation: $($case.suite)/$($case.name)" }
                Join-Path $ordinary[$case.suite] "$($case.log).stdout.log"
            }
            $r = Compare-ReleaseParityCase $row.id $case $off (Join-Path $dev[$case.suite] "$($case.log).stdout.log")
            $r.suite = $case.suite
            $r.ordinaryExeSha256 = $pair.Off.executableSha256
            $r.devExeSha256 = $pair.On.executableSha256
            $r
        })
        @{id=$row.id;status='Passed';cases=$cases}
    })
    $accumulationDir = Join-Path $PriorDirectory 'look-accumulation'
    $accState = Get-Content -LiteralPath (Join-Path $accumulationDir 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
    $accInputs = Get-Content -LiteralPath (Join-Path $accumulationDir 'inputs.json') -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
    $accInputs = @($accInputs.GetEnumerator() | ForEach-Object { @{path=$_.Key;sha256=$_.Value} })
    if ($accState.sourceCommit -cne $previous -or $accState.status -cne 'Passed' -or
        !(Test-ReleaseAllManifestInputs @($accInputs) $hashes $null)) { throw 'NR edit accumulation inputs changed.' }
    $result = Get-Content -LiteralPath (Join-Path $PriorDirectory 'look-accumulation/result.json') -Raw | ConvertFrom-Json -AsHashtable
    $log = Join-Path $PriorDirectory 'look-accumulation/warp.log'
    if ($result.status -cne 'passed' -or $result.logSha256 -cne (Get-FileHash -LiteralPath $log).Hash) {
        throw 'NR edit accumulation checkpoint differs from its WARP log.'
    }
    $result['receipt'] = Get-CoreCaseReceipt 'look-accumulation' $log '^PASS NR edit accumulation: CPU motion/publication and [1-9][0-9]* WARP shader cases\. No NGX or game\.$'
    return @{
        previous=$previous;ordinary=$ordinary;dev=$dev;builds=$builds;rows=$rows;prior=$prior;accumulation=$result
        decision=$decision;bridgeLog=$bridgeLog;independent=$seen;caseDirectories=$caseDirs
    }
}
try {
    $candidateReceiptChecks = @(& (Join-Path $repo 'tests/candidate_acceptance_tests.ps1'))
    $candidateReceipt = @($candidateReceiptChecks | Where-Object {
        $_ -is [string] -and $_ -cmatch '^PASS candidate acceptance: [1-9][0-9]* receipt negatives, input drift and preflight integration\.$'
    })
    if ($candidateReceipt.Count -ne 1) { throw 'Candidate receipt validation contracts did not complete.' }
    $summary['candidateReceiptContracts'] = @{status='Passed'; evidence='CPU'; receipt=$candidateReceipt[0]}

    $registration = Get-ReleaseParityRegistration -SourceRoot $repo -AllowPending
    $summary['releaseParity'] = [ordered]@{ status='Running'; pending=$registration.pending; rows=@(); builds=@{} }
    if ($registration.pending.Count) {
        $summary.releaseParity.status = 'Pending'
        throw "Release parity migration pending: $($registration.pending -join ', ')."
    }
    $hostRoot = Join-Path $repo '.local/renodx'
    $buildContext = Get-ReleaseParityBuildContext $repo $hostRoot
    $parityCases = @($registration.rows | ForEach-Object { $_.cases })
    $pairedFgCases = @($parityCases | Where-Object suite -CEQ 'fg-native' | ForEach-Object name | Select-Object -Unique)
    $pairedBridgeCases = @($parityCases | Where-Object suite -CEQ 'bridge-motion' | ForEach-Object name | Select-Object -Unique)
    foreach ($case in $parityCases | Where-Object { $_.suite -ceq 'fg-native' -and $_.log -cne 'adaptive-inline' }) {
        $independentCases[$case.name] = $case.receipt.Replace('{dev}', '0')
    }
    $devCases = @($pairedFgCases + 'native-present-decision' | Select-Object -Unique)
    # -SoftwareOnly controls runner selection; the compile guard also rejects
    # any accidental native adapter path inside the existing FG fixtures.
    if ("$previousCl" -notmatch '(?i)(?:^|\s)[/-]D\s*NR_NEXUS_TEST_WARP_ONLY(?:\s|$)') {
        $env:CL = ($previousCl + ' /DNR_NEXUS_TEST_WARP_ONLY').Trim()
    }
    $compileInputs = @{BuildProject=$BuildProject; ShaderIncludeDirectory=$ShaderIncludeDirectory}
    $suiteOutput = Join-Path $OutputDirectory 'suites'
    $devOutput = Join-Path $OutputDirectory 'dev-suites'
    $previousDev = @{}
    if ($ResumeFrom) {
        Assert-TestArtifactPath $ResumeFrom
        $previousDevPath = Join-Path $ResumeFrom 'dev-origins.json'
        if (Test-Path -LiteralPath $previousDevPath -PathType Leaf) {
            $previousDev = Get-Content -LiteralPath $previousDevPath -Raw | ConvertFrom-Json -AsHashtable
        }
    }
    $uiPriorContext = $null
    $uiPairs = @{}
    if ($UiRefreshOriginCommit) {
        if (!$ResumeFrom) { throw 'Release UI refresh requires a previous core checkpoint.' }
        $origin = Get-ReleaseUiRefreshOrigin $repo $UiRefreshOriginCommit $summary.sourceCommit
        $uiPriorContext = Get-ReleaseUiPriorBuildContext $buildContext $origin
        $previousAllOrigin = Get-Content -LiteralPath (Join-Path (Split-Path -Parent $ResumeFrom) 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
        Assert-ReleaseUiCompileSetup $previousAllOrigin.setup $compileInputs
        $uiCompiler = Get-ReleaseUiCompilerIdentity
        $origin['compiler'] = $uiCompiler
        $origin['setup'] = $compileInputs
        $summary['uiRefreshOrigin'] = $origin
        & (Join-Path $repo 'tests/run-release-ui-cache-tests.ps1')
    }
    function Read-UiUnchangedPair([string]$Suite, [string]$Off, [string]$On) {
        if (!$uiPriorContext -or !$Off -or !$On) { return }
        try {
            Assert-TestArtifactPath $Off
            Assert-TestArtifactPath $On
            foreach ($directory in @($Off,$On)) {
                $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
                if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $uiPriorContext.commit) { return }
            }
            $pair = Assert-ReleaseParityBuildPair $Suite $Off $On $uiPriorContext
            Assert-ReleaseUiCompilerIdentity $pair.Off $uiCompiler
            Assert-ReleaseUiCompilerIdentity $pair.On $uiCompiler
            foreach ($case in @($parityCases | Where-Object suite -CEQ $Suite)) {
                if ($pair.On.cases -cnotcontains $case.name) {
                    throw "Missing DEV invocation: $($case.name)"
                }
                foreach ($mode in 'Off','On') {
                    if ($mode -ceq 'Off' -and $Suite -ceq 'fg-native' -and $independentCases.Contains($case.name)) { continue }
                    if ($mode -ceq 'Off' -and $pair.Off.cases -cnotcontains $case.name) { throw "Missing ordinary invocation: $($case.name)" }
                    $directory = if ($mode -ceq 'Off') { $Off } else { $On }
                    $variant = if ($mode -ceq 'Off') { '0' } else { '1' }
                    $log = Join-Path $directory "$($case.log).stdout.log"
                    $null = Get-CoreCaseReceipt "$Suite/$($case.name)" $log $case.receipt.Replace('{dev}', $variant)
                }
            }
            if ($Suite -ceq 'fg-native') {
                $null = Get-CoreCaseReceipt 'native-present-decision' (Join-Path $On 'native-present-decision.stdout.log') '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$'
            }
            return @{off=$Off;on=$On}
        } catch { Write-Host ('Re-running {0}: {1}' -f $Suite,$_.Exception.Message) }
    }
    $partialAll = $null
    $partialVerified = @{}
    if ($PartialAllCheckpoint) {
        $partialAll = Get-ReleaseAllResumeOrigin $PartialAllCheckpoint $repo $PartialAllSetup
    }
    $finalization = Resume-CoreParityFinalization $ResumeFrom $repo $buildContext $registration $partialAll $compileInputs
    if ($finalization) {
        $summary['finalizationOrigin'] = @{directory=$ResumeFrom;sourceCommit=$finalization.previous}
        $summary['reusedSuites'] = $finalization.ordinary
        $summary['reusedDevSuites'] = $finalization.dev
        $summary['lookAccumulation'] = $finalization.accumulation
        $fg = $finalization.ordinary['fg-native']
        $summary['adaptiveInlineReceipt'] = Get-CoreCaseReceipt 'adaptive-inline' (Join-Path $fg 'adaptive-inline.stdout.log') '^PASS case=adaptive-inline evidence=WARP\+MOCK dev=0$'
        $summary['adaptiveFgServiceReceipt'] = Get-CoreCaseReceipt 'adaptive-fg-service' (Join-Path $fg 'adaptive-fg-service.stdout.log') '^PASS adaptive single/dual-color two-Pass Service evidence=WARP\+MOCK frames=[0-9]+ source_successes=[0-9]+ model_calls=[0-9]+ preparation_calls=[0-9]+ preparation_failures=[0-9]+$'
        $summary.independent = @(foreach ($case in $independentCases.Keys) {
            $priorCase = @($finalization.prior.independent | Where-Object {
                $_.name -ceq $case -and $_.executableSha256 -ceq $finalization.builds['fg-native'].Off.executableSha256
            })
            if ($priorCase.Count -ne 1 -or $priorCase[0].receipt -cne $finalization.independent[$case]) { throw "Core case checkpoint differs: $case." }
            $priorCase[0].logs = $finalization.caseDirectories[$case]
            $priorCase[0].reused = $true
            $priorCase[0]
        })
        $bridge = @($finalization.prior.independent | Where-Object name -CEQ 'bridge-edit-reuse-production')
        if ($bridge.Count -ne 1 -or $bridge[0].executableSha256 -cne $finalization.builds['bridge-motion'].Off.executableSha256) {
            throw 'Bridge receipt differs.'
        }
        $summary.independent += $bridge[0]
        $summary.independent += @{name='native-present-decision';status='Passed';evidence='WARP+MOCK';
            receipt=$finalization.decision;executableSha256=$finalization.builds['fg-native'].On.executableSha256}
        $caseDirs = $finalization.caseDirectories
        $summary['presentFrameTrace'] = & (Join-Path $PSScriptRoot 'check-present-frame-traces.ps1') -OrdinaryLog (Join-Path $caseDirs['nr-edit-reuse-present-contracts'] 'test.stdout.log') -XefgLog (Join-Path $caseDirs['nr-edit-reuse-xefg-contracts'] 'test.stdout.log')
        $summary['inlineFrameTrace'] = & (Join-Path $PSScriptRoot 'check-inline-frame-traces.ps1') -PublicLog (Join-Path $caseDirs['nr-edit-reuse-contracts-public'] 'test.stdout.log') -BridgeLog $finalization.bridgeLog
        $summary.releaseParity.builds = $finalization.builds
        $summary.releaseParity.rows = $finalization.rows
        $summary.releaseParity.status = 'Passed'
        $outcome = 'Passed'
        Write-Host 'Finalized the prior Core builds and cases after rechecking their inputs and receipts.'
        return
    }
    $accumulation = Join-Path $OutputDirectory 'look-accumulation'
    & (Join-Path $repo 'tests/run-look-accumulation-tests.ps1') -OutputDirectory $accumulation
    $accumulationResult = Get-Content -LiteralPath (Join-Path $accumulation 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    $accumulationLog = Join-Path $accumulation 'warp.log'
    if ($accumulationResult.status -cne 'passed' -or $accumulationResult.logSha256 -cne (Get-FileHash -LiteralPath $accumulationLog).Hash) {
        throw 'NR edit accumulation requires a complete CPU and WARP receipt.'
    }
    $summary['lookAccumulation'] = $accumulationResult
    $summary['lookAccumulation']['receipt'] = Get-CoreCaseReceipt 'look-accumulation' $accumulationLog         '^PASS NR edit accumulation: CPU motion/publication and [1-9][0-9]* WARP shader cases\. No NGX or game\.$'
    function Get-CoreOrdinaryContext([string]$Suite, [string]$Directory, $DefaultContext) {
        if ($partialAll -and $Directory -ieq (Read-ReleaseAllPassedSuite $partialAll $Suite $partialVerified)) {
            $tree = (& git --no-optional-locks -C $repo rev-parse "$($partialAll.commit)^{tree}").Trim()
            return Get-ReleaseUiPriorBuildContext $DefaultContext @{commit=$partialAll.commit;tree=$tree}
        }
        return $DefaultContext
    }
    $ordinary = @{}
    $reusedSuites = [ordered]@{}
    $priorOrdinary = @{}
    if ($ResumeFrom) {
        Assert-TestArtifactPath $ResumeFrom
        $priorOrigins = Join-Path $ResumeFrom 'ordinary-origins.json'
        if (Test-Path -LiteralPath $priorOrigins -PathType Leaf) {
            $priorOrdinary = Get-Content -LiteralPath $priorOrigins -Raw | ConvertFrom-Json -AsHashtable
        }
    }
    $needed = @(foreach ($suite in $suites) {
        $ordinary[$suite] = Join-Path $suiteOutput $suite
        $candidate = if ($priorOrdinary[$suite]) { $priorOrdinary[$suite] } elseif ($ResumeFrom) { Join-Path $ResumeFrom "suites/$suite" }
        $candidates = @($ReusableSuites[$suite], $candidate) | Where-Object { $_ } | Select-Object -Unique
        foreach ($candidate in $candidates) {
            $directory = [IO.Path]::GetFullPath($candidate)
            Assert-TestArtifactPath $directory
            $resultPath = Join-Path $directory 'result.json'
            $inputsPath = Join-Path $directory 'inputs.json'
            # Legacy config, constants and lifecycle runners do not all emit
            # the current result and input manifests.
            $marker = Join-Path $directory 'artifact-lifecycle.json'
            if (!(Test-Path -LiteralPath $marker -PathType Leaf) -or
                !(Test-Path -LiteralPath $resultPath -PathType Leaf) -or !(Test-Path -LiteralPath $inputsPath -PathType Leaf)) {
                continue
            }
            $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
            $result = Get-Content -LiteralPath $resultPath -Raw | ConvertFrom-Json -AsHashtable
            $identity = $result['buildIdentity']
            $buildEvidenceContext = $buildContext
            $sourceMatched = $state.sourceCommit -ceq $summary.sourceCommit
            $verifiedPartialSuite = $false
            if (!$sourceMatched -and $partialAll -and $state.sourceCommit -ceq $partialAll.commit -and
                $directory -ieq (Read-ReleaseAllPassedSuite $partialAll $suite $partialVerified)) {
                $priorTree = (& git --no-optional-locks -C $repo rev-parse "$($partialAll.commit)^{tree}").Trim()
                $buildEvidenceContext = Get-ReleaseUiPriorBuildContext $buildContext @{commit=$partialAll.commit;tree=$priorTree}
                $sourceMatched = $true
                $verifiedPartialSuite = $true
            }
            $explicitOff = $suite -notin $explicitOffSuites -or
                ($identity -and $identity.mode -ceq 'Off' -and $identity.softwareOnly -eq $true -and
                    ($identity.source | ConvertTo-Json -Depth 5 -Compress) -ceq ($buildEvidenceContext | ConvertTo-Json -Depth 5 -Compress))
            if ($uiPriorContext -and $state.sourceCommit -ceq $uiPriorContext.commit -and $suite -in $explicitOffSuites) {
                $on = if ($previousDev[$suite]) { $previousDev[$suite] } else { Join-Path $ResumeFrom "dev-suites/$suite" }
                $pair = Read-UiUnchangedPair $suite $directory $on
                if ($pair) {
                    $ordinary[$suite] = $directory
                    $reusedSuites[$suite] = $directory
                    $uiPairs[$suite] = $pair
                    break
                }
            }
            if ($state.status -ceq 'Passed' -and $sourceMatched -and
                $result.suite -ceq $suite -and $result.build -ceq 'passed' -and $result.run -ceq 'passed' -and $explicitOff) {
                $manifest = Get-Content -LiteralPath $inputsPath -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
                $inputChanged = @(if (!$verifiedPartialSuite) { $manifest | Where-Object {
                    (Get-FileHash -LiteralPath $_.path).Hash -cne $_.sha256
                } })
                if (@($manifest).Count -and !$inputChanged.Count) {
                    # Targeted runs share the suite executable and can omit registered output paths.
                    if ($suite -cin @('standalone-xefg','standalone-vfg')) {
                        try {
                            foreach ($case in @($parityCases | Where-Object suite -CEQ $suite)) {
                                $log = Join-Path $directory "$($case.log).stdout.log"
                                $null = Get-CoreCaseReceipt "$suite/$($case.name)" $log $case.receipt.Replace('{dev}', '0')
                            }
                        } catch {
                            Write-Host ('Re-running ordinary {0}: {1}' -f $suite,$_.Exception.Message)
                            continue
                        }
                    }
                    $ordinary[$suite] = $directory
                    $reusedSuites[$suite] = $directory
                    break
                }
            }
        }
        if (!$reusedSuites.Contains($suite)) { $suite }
    })
    $ordinary | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'ordinary-origins.json') -Encoding utf8
    if ($needed.Count) {
        $baseRun = @{Suite=$needed; SoftwareOnly=$true; UiPreview='None'; OutputDirectory=$suiteOutput; RetentionMode='Standard'}
        if (@($needed | Where-Object { $_ -in $explicitOffSuites }).Count) { $baseRun.DevControlMode = 'Off' }
        & (Join-Path $PSScriptRoot 'run-tests.ps1') @baseRun @compileInputs
    }
    $summary['reusedSuites'] = $reusedSuites
    foreach ($policySuite in $policySuites) {
        $policy = Get-Content -LiteralPath (Join-Path $ordinary[$policySuite] 'result.json') -Raw | ConvertFrom-Json
        if ($policy.suite -cne $policySuite -or $policy.build -cne 'passed' -or $policy.run -cne 'passed' -or
            $policy.dependency_policy -cne 'passed') {
            throw "$policySuite requires a passing CPU run and STATIC dependency check."
        }
    }
    $fg = $ordinary['fg-native']
    $executable = Join-Path $fg 'fg_native_tests.exe'
    $executableHash = (Get-FileHash -LiteralPath $executable).Hash
    $caseDirectories = @{}
    $inputs = @(Get-Content -LiteralPath (Join-Path $fg 'inputs.json') -Raw | ConvertFrom-Json)
    $summary['adaptiveInlineReceipt'] = Get-CoreCaseReceipt 'adaptive-inline' (Join-Path $fg 'adaptive-inline.stdout.log') `
        '^PASS case=adaptive-inline evidence=WARP\+MOCK dev=0$'
    $summary['adaptiveFgServiceReceipt'] = Get-CoreCaseReceipt 'adaptive-fg-service' (Join-Path $fg 'adaptive-fg-service.stdout.log') `
        '^PASS adaptive single/dual-color two-Pass Service evidence=WARP\+MOCK frames=[0-9]+ source_successes=[0-9]+ model_calls=[0-9]+ preparation_calls=[0-9]+ preparation_failures=[0-9]+$'
    foreach ($case in $independentCases.Keys) {
        foreach ($input in $inputs) {
            if ((Get-FileHash -LiteralPath $input.path).Hash -cne $input.sha256) { throw "Core input changed: $($input.path)" }
        }
        $reuse = $ReusableIndependentCases[$case]
        $reused = ($reuse -and $reuse.executableSha256 -ceq $executableHash)
        if ($reused) {
            $directory = [IO.Path]::GetFullPath($reuse.logs)
            Assert-TestArtifactPath $directory
            $state = Get-Content -LiteralPath (Join-Path $directory 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
            if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $summary.sourceCommit) {
                throw "Reused core case lacks a successful current-source run: $case"
            }
        } else {
            $directory = Initialize-TestOutput (Join-Path $OutputDirectory $case)
            Invoke-TestProcess $executable $directory 'test' @("--$case") -TimeoutMilliseconds 180000
        }
        $caseDirectories[$case] = $directory
        $stdout = Join-Path $directory 'test.stdout.log'
        $receipt = Get-CoreCaseReceipt $case $stdout $independentCases[$case]
        $caseResult = @{name=$case;status='Passed';receipt=$receipt;logs=$directory;reused=[bool]$reused
            evidence=$(if ($case -in @('adaptive-status','output-framerate-sdk')) { 'MOCK' } else { 'WARP+MOCK' })
            executableSha256=$executableHash}
        if ($adaptiveContractReceipts.ContainsKey($case)) {
            $caseResult.adaptiveContractReceipts = @(foreach ($pattern in $adaptiveContractReceipts[$case]) {
                Get-CoreCaseReceipt "$case adaptive contract $pattern" $stdout $pattern
            })
        }
        if (!$reused) { Complete-TestOutput $directory }
        $summary.independent += $caseResult
    }
    $summary['presentFrameTrace'] = & (Join-Path $PSScriptRoot 'check-present-frame-traces.ps1') `
        -OrdinaryLog (Join-Path $caseDirectories['nr-edit-reuse-present-contracts'] 'test.stdout.log') `
        -XefgLog (Join-Path $caseDirectories['nr-edit-reuse-xefg-contracts'] 'test.stdout.log')
    foreach ($input in $inputs) {
        if ((Get-FileHash -LiteralPath $input.path).Hash -cne $input.sha256) { throw "Core input changed: $($input.path)" }
    }

    $bridgeOutput = Join-Path $OutputDirectory 'bridge-suites'
    $bridge = Join-Path $bridgeOutput 'bridge-motion'
    if ($uiPriorContext) {
        $previousBridge = Join-Path $ResumeFrom 'bridge-suites/bridge-motion'
        $bridgeDev = if ($previousDev['bridge-motion']) { $previousDev['bridge-motion'] } else { Join-Path $ResumeFrom 'dev-suites/bridge-motion' }
        $pair = Read-UiUnchangedPair 'bridge-motion' $previousBridge $bridgeDev
        if ($pair) {
            $bridge = $pair.off
            $uiPairs['bridge-motion'] = $pair
        }
    }
    if (!$uiPairs['bridge-motion']) {
        & (Join-Path $PSScriptRoot 'run-tests.ps1') -Suite bridge-motion -BridgeCase $pairedBridgeCases -DevControlMode Off `
            -SoftwareOnly -UiPreview None -OutputDirectory $bridgeOutput -RetentionMode Standard @compileInputs
    }
    $bridgeResult = Get-Content -LiteralPath (Join-Path $bridge 'result.json') -Raw | ConvertFrom-Json
    if ($bridgeResult.suite -cne 'bridge-motion' -or $bridgeResult.build -cne 'passed' -or $bridgeResult.run -cne 'passed') {
        throw 'Bridge production edit reuse requires a passing Bridge build and run.'
    }
    $bridgeStdout = Join-Path $bridge 'warp-edit-reuse-production.stdout.log'
    $bridgeReceipt = Get-CoreCaseReceipt 'bridge-edit-reuse-production' $bridgeStdout `
        '^PASS case=bridge-edit-reuse-production evidence=WARP\+MOCK dev=0$'
    $summary.independent += @{name='bridge-edit-reuse-production';status='Passed';evidence='WARP+MOCK';receipt=$bridgeReceipt
        executableSha256=(Get-FileHash -LiteralPath (Join-Path $bridge 'd3d11_bridge_motion_tests.exe')).Hash}
    $summary['inlineFrameTrace'] = & (Join-Path $PSScriptRoot 'check-inline-frame-traces.ps1') `
        -PublicLog (Join-Path $caseDirectories['nr-edit-reuse-contracts-public'] 'test.stdout.log') -BridgeLog $bridgeStdout

    $devSuites = $explicitOffSuites + 'bridge-motion'
    $ordinaryBuilds = @{ 'bridge-motion'=$bridge }
    foreach ($suite in $explicitOffSuites) { $ordinaryBuilds[$suite] = $ordinary[$suite] }
    $devBuilds = @{}
    $devReused = [ordered]@{}
    $neededDev = @(foreach ($suite in $devSuites) {
        $devBuilds[$suite] = Join-Path $devOutput $suite
        if ($uiPairs[$suite]) {
            $devBuilds[$suite] = $uiPairs[$suite].on
            $devReused[$suite] = $uiPairs[$suite].on
            continue
        }
        if ($ResumeFrom) {
            $candidate = if ($previousDev[$suite]) { $previousDev[$suite] } else { Join-Path $ResumeFrom "dev-suites/$suite" }
            Assert-TestArtifactPath $candidate
            $marker = Join-Path $candidate 'artifact-lifecycle.json'
            if (Test-Path -LiteralPath $marker -PathType Leaf) {
                try {
                    $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
                    if ($state.status -ceq 'Passed') {
                        $pair = Assert-ReleaseParityBuildPair $suite $ordinaryBuilds[$suite] $candidate $buildContext (Get-CoreOrdinaryContext $suite $ordinaryBuilds[$suite] $buildContext)
                        foreach ($case in @($parityCases | Where-Object suite -CEQ $suite)) {
                            if ($pair.On.cases -cnotcontains $case.name) { throw "Missing DEV invocation: $($case.name)" }
                            $log = Join-Path $candidate "$($case.log).stdout.log"
                            $null = Get-CoreCaseReceipt "$suite/$($case.name)" $log $case.receipt.Replace('{dev}', '1')
                        }
                        if ($suite -ceq 'fg-native') {
                            $decisionLog = Join-Path $candidate 'native-present-decision.stdout.log'
                            $null = Get-CoreCaseReceipt 'native-present-decision' $decisionLog '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$'
                        }
                        $devBuilds[$suite] = $candidate
                        $devReused[$suite] = $candidate
                        continue
                    }
                } catch { Write-Host ('Re-running DEV {0}: {1}' -f $suite,$_.Exception.Message) }
            }
        }
        $suite
    })
    $devBuilds | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'dev-origins.json') -Encoding utf8
    $summary['reusedDevSuites'] = $devReused
    $summary['uiUnchangedPairs'] = $uiPairs
    if ($neededDev.Count) {
        $devRun = @{ Suite=$neededDev; DevControlMode='On'; SoftwareOnly=$true; UiPreview='None'
            OutputDirectory=$devOutput; RetentionMode='Standard' }
        if ($neededDev -contains 'fg-native') { $devRun.NativeCase = $devCases }
        if ($neededDev -contains 'bridge-motion') { $devRun.BridgeCase = $pairedBridgeCases }
        & (Join-Path $PSScriptRoot 'run-tests.ps1') @devRun @compileInputs
    }
    $monitorPair = [ordered]@{}
    foreach ($mode in 'Off','On') {
        $suiteRoot = if ($mode -eq 'Off') { $suiteOutput } else { $devOutput }
        $directory = Join-Path $suiteRoot 'ui'
        & (Join-Path $repo 'tests/run-ui-layout-tests.ps1') -MonitorSessionMode $mode `
            -OutputDirectory $directory -RetentionMode Standard @compileInputs
        $null = Get-CoreCaseReceipt "monitor-session/$mode" (Join-Path $directory 'monitor-session.stdout.log') `
            '^PASS production monitor session evidence cases; checks=[1-9][0-9]*$'
        $result = Get-Content -LiteralPath (Join-Path $directory 'result.json') -Raw | ConvertFrom-Json -AsHashtable
        if ($result.build -cne 'passed' -or $result.run -cne 'passed' -or $result.buildIdentity.mode -cne $mode) {
            throw "UI monitor session requires a completed $mode run."
        }
        $monitorPair[$mode] = $result.buildIdentity
    }
    if ($monitorPair.Off.executableSha256 -ceq $monitorPair.On.executableSha256) {
        throw 'UI monitor session requires distinct ordinary and DEV executables.'
    }
    $summary.releaseParity.builds['ui'] = $monitorPair
    $after = Get-ReleaseParityBuildContext $repo $hostRoot
    if (($after | ConvertTo-Json -Depth 5 -Compress) -cne ($buildContext | ConvertTo-Json -Depth 5 -Compress)) {
        throw 'Core source or locked dependencies changed between the two modes.'
    }
    foreach ($suite in $ordinaryBuilds.Keys) {
        $pairContext = if ($uiPairs[$suite]) { $uiPriorContext } else { $buildContext }
        $summary.releaseParity.builds[$suite] = Assert-ReleaseParityBuildPair $suite $ordinaryBuilds[$suite] `
            $devBuilds[$suite] $pairContext (Get-CoreOrdinaryContext $suite $ordinaryBuilds[$suite] $pairContext)
    }
    $ordinaryBuilds['ui'] = Join-Path $suiteOutput 'ui'
    $devBuilds['ui'] = Join-Path $devOutput 'ui'
    $devController = Get-Content -LiteralPath (Join-Path $devBuilds['adaptive-resolution'] 'result.json') -Raw | ConvertFrom-Json
    if ($devController.dependency_policy -cne 'passed') { throw 'DEV controller requires STATIC dependency isolation.' }
    $devFg = $summary.releaseParity.builds['fg-native'].On.directory
    $summary.independent += @{name='native-present-decision';status='Passed';evidence='WARP+MOCK'
        receipt=(Get-CoreCaseReceipt 'native-present-decision' (Join-Path $devFg 'native-present-decision.stdout.log') `
            '^PASS case=native-present-decision evidence=WARP\+MOCK dev=1$')
        executableSha256=$summary.releaseParity.builds['fg-native'].On.executableSha256}
    foreach ($row in $registration.rows) {
        $cases = @(foreach ($case in $row.cases) {
            $pair = $summary.releaseParity.builds[$case.suite]
            if ($pair.On.cases -cnotcontains $case.name) { throw "Missing DEV invocation: $($case.suite)/$($case.name)" }
            $offDirectory = $ordinaryBuilds[$case.suite]
            $offLogName = "$($case.log).stdout.log"
            if ($case.suite -ceq 'fg-native' -and $independentCases.Contains($case.name)) {
                $offDirectory = $caseDirectories[$case.name]
                $offLogName = 'test.stdout.log'
            } elseif ($pair.Off.cases -cnotcontains $case.name) {
                throw "Missing ordinary invocation: $($case.suite)/$($case.name)"
            }
            $receipt = Compare-ReleaseParityCase $row.id $case (Join-Path $offDirectory $offLogName) `
                (Join-Path $devBuilds[$case.suite] "$($case.log).stdout.log")
            $receipt['suite'] = $case.suite
            $receipt['ordinaryExeSha256'] = $pair.Off.executableSha256
            $receipt['devExeSha256'] = $pair.On.executableSha256
            $receipt
        })
        $summary.releaseParity.rows += @{ id=$row.id; status='Passed'; cases=$cases }
    }
    $summary.releaseParity.status = 'Passed'
    $outcome = 'Passed'
} finally {
    $env:CL = $previousCl
    $summary.status = $outcome
    if ($summary.Contains('releaseParity') -and $summary.releaseParity.status -eq 'Running') {
        $summary.releaseParity.status = 'Failed'
    }
    $summary | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath (Join-Path $OutputDirectory 'result.json') -Encoding utf8
    foreach ($directory in @($global:NexusTestOutputs.Keys | Where-Object {
        $_ -eq $OutputDirectory -or $_.StartsWith($OutputDirectory + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
    } | Sort-Object Length -Descending)) { Complete-TestOutput $directory -Outcome $outcome }
}
