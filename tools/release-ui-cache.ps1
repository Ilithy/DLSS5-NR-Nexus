# UI-only release preflight reuse.
function Test-ReleaseUiRefreshScope {
    param([string[]]$Paths)
    $ui = @('tests/run-ui-layout-tests.ps1','tests/ui_layout_tests.cpp','tests/ui_menu_tests.cpp')
    $orchestration = @('tools/release-ui-cache.ps1','tools/run-release-preflight.ps1','tools/ci-core.ps1',
        'tests/run-release-ui-cache-tests.ps1')
    return (@($Paths | Where-Object { $_ -cin $ui }).Count -gt 0 -and
        @($Paths | Where-Object { $_ -cnotin ($ui + $orchestration) }).Count -eq 0)
}

function Get-ReleaseUiRefreshOrigin {
    param([string]$Repository, [string]$Previous, [string]$Current)
    if ($Previous -cnotmatch '^[0-9a-f]{40}$' -or $Current -cnotmatch '^[0-9a-f]{40}$' -or $Previous -ceq $Current) {
        throw 'UI refresh requires distinct, exact committed source identities.'
    }
    $tree = (& git --no-optional-locks -C $Repository rev-parse "${Previous}^{tree}").Trim()
    if ($LASTEXITCODE -ne 0 -or $tree -cnotmatch '^[0-9a-f]{40}$') { throw 'UI refresh origin has no source tree.' }
    $changes = @(& git --no-optional-locks -C $Repository status --porcelain=v1 --untracked-files=all)
    if ($LASTEXITCODE -ne 0 -or $changes.Count) { throw 'UI refresh requires a clean source tree.' }
    & git --no-optional-locks -C $Repository merge-base --is-ancestor $Previous $Current
    if ($LASTEXITCODE -ne 0) { throw 'UI refresh origin is not an ancestor of the current candidate.' }
    $changedPaths = @(& git --no-optional-locks -C $Repository diff --no-renames --name-only $Previous $Current)
    if ($LASTEXITCODE -ne 0 -or !(Test-ReleaseUiRefreshScope $changedPaths)) {
        throw 'Changes affect more than the isolated UI suite. Run the full Software preflight.'
    }
    return [ordered]@{commit=$Previous;tree=$tree;changes=$changedPaths}
}

function Get-ReleaseUiPriorBuildContext {
    param($CurrentContext, $Origin)
    $previous = [ordered]@{}
    foreach ($key in $CurrentContext.Keys) { $previous[$key] = $CurrentContext[$key] }
    $previous.commit = $Origin.commit
    $previous.tree = $Origin.tree
    return $previous
}

function Assert-ReleaseUiCompileSetup {
    param($Previous, $Current, [string[]]$Keys = @('BuildProject','ShaderIncludeDirectory'))
    foreach ($key in $Keys) {
        if (!$Previous -or !$Previous.ContainsKey($key) -or !$Current.ContainsKey($key)) {
            throw "Original UI refresh setup is missing $key."
        }
        $old = [string]$Previous[$key]
        $new = [string]$Current[$key]
        if ($old) { $old = [IO.Path]::GetFullPath($old) }
        if ($new) { $new = [IO.Path]::GetFullPath($new) }
        if ($old -ine $new) { throw "UI refresh setup changed: $key." }
    }
}

function Get-ReleaseUiCompilerIdentity {
    Initialize-TestBuild
    $compiler = (Get-Command cl.exe -CommandType Application).Path
    return [ordered]@{compiler=$compiler;compilerSha256=(Get-FileHash -LiteralPath $compiler).Hash;
        compilerEnvironment=@{CL=$env:CL;_CL_=$env:_CL_}}
}

function Assert-ReleaseUiCompilerIdentity {
    param($Recorded, $Current)
    if (!$Recorded -or $Recorded.compiler -ine $Current.compiler -or
        $Recorded.compilerSha256 -cne $Current.compilerSha256 -or
        [string]$Recorded.compilerEnvironment.CL -cne [string]$Current.compilerEnvironment.CL -or
        [string]$Recorded.compilerEnvironment._CL_ -cne [string]$Current.compilerEnvironment._CL_) {
        throw 'UI refresh compiler path, bytes or environment changed.'
    }
}

function Assert-ReleaseUiSuiteReceipts {
    param([string]$Directory)
    $expected = [ordered]@{
        'layout.stdout.log' = '^summary scenarios=[1-9][0-9]* languages=[1-9][0-9]* .*checks=[1-9][0-9]* failures=0$'
        'menu/menu.stdout.log' = '^production menu checks=[1-9][0-9]* failures=0;'
        'adaptive/adaptive.stdout.log' = '^PASS adaptive UI interaction cases; checks=[1-9][0-9]*$'
    }
    foreach ($name in $expected.Keys) {
        $log = Join-Path $Directory $name
        if (!(Test-Path -LiteralPath $log -PathType Leaf) -or
            @(Get-Content -LiteralPath $log | Where-Object { $_ -cmatch $expected[$name] }).Count -ne 1) {
            throw "UI refresh requires a complete dedicated receipt: $name."
        }
    }
}
