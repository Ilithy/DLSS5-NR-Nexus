# Reuse completed child suites of a failed, ordinary Software Suite all.
function Get-ReleaseAllResumeOrigin {
    param([string]$Checkpoint, [string]$Repository, [hashtable]$Setup)
    $Checkpoint = [IO.Path]::GetFullPath($Checkpoint)
    Assert-TestArtifactPath $Checkpoint
    $run = Get-Content -LiteralPath (Join-Path $Checkpoint 'result.json') -Raw | ConvertFrom-Json -AsHashtable
    $setupReceipt = Get-Content -LiteralPath (Join-Path $Checkpoint 'all-origin.json') -Raw | ConvertFrom-Json -AsHashtable
    $all = Join-Path $Checkpoint 'all'
    if ($run.mode -cne 'Software' -or $run.status -cne 'Failed' -or $setupReceipt.directory -ine $all) {
        throw 'Partial All resume requires the failed original Software run and its own All directory.'
    }
    Assert-TestArtifactPath $all
    $state = Get-Content -LiteralPath (Join-Path $all 'artifact-lifecycle.json') -Raw | ConvertFrom-Json -AsHashtable
    $previous = [string]$run.sourceCommit
    $current = [string](& git --no-optional-locks -C $Repository rev-parse HEAD)
    if ($state.status -cne 'Failed' -or $state.sourceCommit -cne $previous -or
        $state.entry -ine (Join-Path $Repository 'tools/run-tests.ps1') -or
        $previous -cnotmatch '^[0-9a-f]{40}$' -or $current -cnotmatch '^[0-9a-f]{40}$') {
        throw 'Partial All resume has no exact failed All source receipt.'
    }
    Assert-ReleaseUiCompileSetup $setupReceipt.setup $Setup @('BuildProject','ShaderIncludeDirectory','PythonExecutable','VulkanIncludeDirectory')
    & git --no-optional-locks -C $Repository merge-base --is-ancestor $previous $current
    if ($LASTEXITCODE -ne 0) { throw 'Partial All source is not an ancestor of the current candidate.' }
    $dirty = @(& git --no-optional-locks -C $Repository status --porcelain=v1 --untracked-files=all)
    if ($LASTEXITCODE -ne 0 -or $dirty.Count) { throw 'Partial All resume requires a clean current checkout.' }
    $paths = @(& git --no-optional-locks -C $Repository diff --no-renames --name-only $previous $current)
    if ($LASTEXITCODE -ne 0 -or @($paths | Where-Object {
        $_ -cnotmatch '^(README\.md|docs/(USER_GUIDE\.md|releases/[^/]+\.md)|tests/[^/]+\.(cpp|hpp)|dlssnr\.hpp|ui/independent_fg_panel\.hpp|ui/lang/zh-(Hans|Hant)\.hpp)$' -and
        $_ -cnotin @('tools/release-all-resume.ps1','tools/run-tests.ps1','tools/run-release-preflight.ps1','tools/ci-core.ps1','tools/check-release-experiment-parity.ps1')
    }).Count) { throw 'Partial All resume does not cover changes outside the tested fixtures, frame generation UI or reviewed runners.' }
    $compiled = Get-Content -LiteralPath (Join-Path $all 'update/result.json') -Raw | ConvertFrom-Json -AsHashtable
    if ($compiled.buildIdentity.source.commit -cne $previous -or $compiled.buildIdentity.mode -cne 'Off' -or
        $compiled.buildIdentity.softwareOnly -ne $true) { throw 'The prior All compiler receipt is not ordinary Software.' }
    Assert-ReleaseUiCompilerIdentity $compiled.buildIdentity (Get-ReleaseUiCompilerIdentity)
    # Only the reviewed opt-in resume wiring may differ in the previous
    # run-tests manifest; do not exempt subsequent changes to that runner.
    $activation = [string](& git --no-optional-locks -C $Repository log -1 --diff-filter=A --format=%H HEAD -- tools/release-all-resume.ps1)
    $runnerHashes = @()
    if ($activation -cmatch '^[0-9a-f]{40}$') {
        & git --no-optional-locks -C $Repository diff --quiet $activation HEAD -- tools/run-tests.ps1
        $newRunnerMatches = $LASTEXITCODE -eq 0
        & git --no-optional-locks -C $Repository diff --quiet $previous "$activation^" -- tools/run-tests.ps1
        if ($newRunnerMatches -and $LASTEXITCODE -eq 0) {
            $blob = @(& git --no-optional-locks -C $Repository show "${previous}:tools/run-tests.ps1")
            if ($LASTEXITCODE -eq 0 -and $blob.Count) {
                $text = ($blob -join "`n") + "`n"
                $runnerHashes = @($text,$text.Replace("`n","`r`n") | ForEach-Object {
                    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
                })
            }
        }
    }
    return @{path=$all;commit=$previous;runnerPath=(Join-Path $Repository 'tools/run-tests.ps1');runnerHashes=$runnerHashes}
}

function Test-ReleaseAllManifestInputs {
    param([object[]]$Inputs, [hashtable]$Verified, [hashtable]$Origin)
    if (!$Inputs.Count) { return $false }
    foreach ($entry in $Inputs) {
        $path = [string]$entry.path
        if (![IO.Path]::IsPathFullyQualified($path) -or [string]$entry.sha256 -cnotmatch '^[0-9a-fA-F]{64}$' -or
            !(Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
        if (!$Verified.ContainsKey($path)) { $Verified[$path] = (Get-FileHash -LiteralPath $path).Hash }
        if ($Verified[$path] -ine $entry.sha256 -and !($Origin -and $path -ieq $Origin.runnerPath -and
            $entry.sha256 -in $Origin.runnerHashes)) { return $false }
    }
    return $true
}

function Test-ReleaseAllLog {
    param([string]$Directory, [string]$Name, [string]$Pattern = '\S')
    $path = Join-Path $Directory $Name
    return ((Test-Path -LiteralPath $path -PathType Leaf) -and
        [bool](Select-String -LiteralPath $path -Pattern $Pattern -CaseSensitive -Quiet))
}

function Test-ReleaseAllRunEvidence {
    param([string]$Directory, [string]$Suite, [string]$Commit)
    $path = Join-Path $Directory 'result.json'
    if ($Suite -ceq 'report') {
        return ((Test-ReleaseAllLog $Directory 'privacy.stdout.log' '^Report privacy and ZIP tests passed$') -and
            (Test-ReleaseAllLog $Directory 'upload-unit.stdout.log' '^Upload unit tests passed$') -and
            (Test-ReleaseAllLog $Directory 'upload-success.stdout.log' '^Upload expectation passed; status=200 ') -and
            (Test-ReleaseAllLog $Directory 'written.stdout.log' '^[1-9][0-9]* checks, 0 failures$'))
    }
    if ($Suite -ceq 'profiles') {
        return ((Test-ReleaseAllLog $Directory 'test.stdout.log' '^[1-9][0-9]* profile store checks passed$') -and
            (Test-ReleaseAllLog $Directory 'restore.stdout.log' '^[1-9][0-9]* fresh process checks passed$'))
    }
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    $record = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json -AsHashtable
    if ($record['build'] -cne 'passed') { return $false }
    if ($Suite -ceq 'ui') {
        Assert-ReleaseUiSuiteReceipts $Directory
        return $record['run'] -ceq 'passed'
    }
    $expectedSuite = if ($Suite -ceq 'presets') { 'preset-store' } else { $Suite }
    if ($record['suite'] -cne $expectedSuite) { return $false }
    $identity = $record['buildIdentity']
    if ($identity) {
        $manifest = Join-Path $Directory 'inputs.json'
        if ($identity.source.commit -cne $Commit -or $identity.mode -cne 'Off' -or
            $identity.softwareOnly -ne $true -or (Get-FileHash -LiteralPath $manifest).Hash -cne $identity.inputsSha256) {
            return $false
        }
        if ($identity['harness'] -and (Get-FileHash -LiteralPath (Join-Path $Directory 'harness-inputs.json')).Hash -cne
            $identity.harness.inputsSha256) { return $false }
    }
    if ($Suite -ceq 'vulkan-control-mask') {
        return ($record['run'] -ceq 'not_run' -and $record['skip_reason'] -ceq 'software_only_native_gpu_required')
    }
    if ($record['run'] -cne 'passed') { return $false }
    if ($Suite -ceq 'update') {
        return ((Test-ReleaseAllLog $Directory 'unit.stdout.log') -and (Test-ReleaseAllLog $Directory 'loopback.stdout.log'))
    }
    if ($Suite -ceq 'update-lifecycle') {
        return (Test-ReleaseAllLog $Directory 'host-lifecycle.stdout.log' '^NR_RELEASE_PARITY online-update host_unload_nonblocking_rebuild_state=passed$')
    }
    if ($Suite -ceq 'foveated-nr') {
        return (Test-ReleaseAllLog $Directory 'geometry-warp.stdout.log' '^PASS warp foveated guides ')
    }
    return (Test-ReleaseAllLog $Directory 'test.stdout.log')
}

function Read-ReleaseAllPassedSuite {
    param([hashtable]$Origin, [string]$Suite, [hashtable]$Verified)
    if (!$Origin) { return }
    $directory = Join-Path $Origin.path $Suite
    Assert-TestArtifactPath $directory
    $marker = Join-Path $directory 'artifact-lifecycle.json'
    if (!(Test-Path -LiteralPath $marker -PathType Leaf)) { return }
    try {
        $state = Get-Content -LiteralPath $marker -Raw | ConvertFrom-Json -AsHashtable
        if ($state.status -cne 'Passed' -or $state.sourceCommit -cne $Origin.commit -or
            $state.mode -cne 'Standard' -or $state.keepRawArtifacts) { return }
        $files = @(Get-ChildItem -LiteralPath $directory -Force -Recurse)
        if (@($files | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count) { return }
        $manifests = @($files | Where-Object { !$_.PSIsContainer -and $_.Name -like '*inputs.json' })
        if (!$manifests.Count) { return }
        foreach ($manifest in $manifests) {
            $data = Get-Content -LiteralPath $manifest.FullName -Raw | ConvertFrom-Json -AsHashtable -NoEnumerate
            $entries = if ($data -is [Collections.IDictionary]) { $data['inputs'] } else { $data }
            if (!(Test-ReleaseAllManifestInputs @($entries) $Verified $Origin)) { return }
        }
        if (!(Test-ReleaseAllRunEvidence $directory $Suite $Origin.commit)) { return }
        return $directory
    } catch { Write-Host "Re-testing $Suite (unusable partial All evidence): $($_.Exception.Message)" }
}

# These are release evidence readers, not compiler inputs. The fixtures use
# Get-ReleaseParityBuildContext; that function and the rest of the file must
# stay byte-identical outside final ordinary/DEV pairing.
function Get-ReleasePairReaderHashes([string]$Repository, [string]$Previous) {
    if ($Previous -cnotmatch '^[0-9a-f]{40}$') { return }
    $relative = 'tools/check-release-experiment-parity.ps1'
    $oldLines = @(& git --no-optional-locks -C $Repository show "${Previous}:$relative")
    if ($LASTEXITCODE -ne 0 -or !$oldLines.Count) { return }
    $old = ($oldLines -join "`n") + "`n"
    $now = [IO.File]::ReadAllText((Join-Path $Repository $relative)).Replace("`r`n","`n")
    function Remove-PairReader([string]$Text) {
        $start = $Text.IndexOf('function Assert-ReleaseParityBuildPair(')
        $end = $Text.IndexOf('function Compare-ReleaseParityCase(', $start)
        if ($start -lt 0 -or $end -le $start) { throw 'Release parity checker function boundaries changed.' }
        return $Text.Remove($start, $end-$start)
    }
    if ((Remove-PairReader $old) -cne (Remove-PairReader $now)) { return }
    return @($old,$old.Replace("`n","`r`n") | ForEach-Object {
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($_)))
    })
}