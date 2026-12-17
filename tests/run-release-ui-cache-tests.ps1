[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
. (Join-Path $PSScriptRoot '../tools/release-ui-cache.ps1')
$cases = @(
    @{accept=$true; paths=@('tests/run-ui-layout-tests.ps1')},
    @{accept=$true; paths=@('tests/ui_menu_tests.cpp','tools/run-release-preflight.ps1','tools/ci-core.ps1')},
    @{accept=$true; paths=@('tests/ui_layout_tests.cpp')},
    @{accept=$false; paths=@()},
    @{accept=$false; paths=@('tools/run-release-preflight.ps1','tools/ci-core.ps1')},
    @{accept=$false; paths=@('tests/ui_menu_tests.cpp','tests/test-support.ps1')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tools/run-tests.ps1')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tests/fg_native_tests.cpp')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','dlssnr.hpp')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','host/lock.json')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tools/check-release-experiment-parity.ps1')},
    @{accept=$false; paths=@('tests/run-ui-layout-tests.ps1','tools/release-experiment-parity.json')}
)
foreach ($case in $cases) {
    if ((Test-ReleaseUiRefreshScope $case.paths) -ne $case.accept) {
        throw "Unexpected cache disposition for: $($case.paths -join ', ')"
    }
}
$current = [ordered]@{commit='new';tree='new-tree';hostCommit='host';hostPatchSha256='same';
    dependencies=[ordered]@{dependency='same'};workingInputs=[ordered]@{}}
$prior = Get-ReleaseUiPriorBuildContext $current @{commit='old';tree='old-tree'}
if ($prior.commit -cne 'old' -or $prior.tree -cne 'old-tree' -or $current.commit -cne 'new' -or
    $current.tree -cne 'new-tree' -or $prior.hostCommit -cne $current.hostCommit -or
    $prior.hostPatchSha256 -cne $current.hostPatchSha256 -or
    ($prior.dependencies | ConvertTo-Json -Compress) -cne ($current.dependencies | ConvertTo-Json -Compress)) {
    throw 'Cache source rebinding changed current input/host identity.'
}
"PASS UI-only preflight scope: $($cases.Count) positive and negative checks, immutable context."

$setup = @{BuildProject=(Join-Path $PSScriptRoot 'dlss5.vcxproj');ShaderIncludeDirectory=(Join-Path $PSScriptRoot 'compiled-shaders')}
Assert-ReleaseUiCompileSetup $setup $setup
$compiler = @{compiler=(Join-Path $PSScriptRoot 'cl.exe');compilerSha256=('A' * 64);
    compilerEnvironment=@{CL='/DNR_NEXUS_TEST_WARP_ONLY';_CL_=''}}
Assert-ReleaseUiCompilerIdentity $compiler $compiler
foreach ($case in @(
    { Assert-ReleaseUiCompileSetup $setup @{BuildProject=$setup.BuildProject} },
    { Assert-ReleaseUiCompileSetup $setup @{BuildProject=$setup.BuildProject;ShaderIncludeDirectory=(Join-Path $PSScriptRoot 'foreign-shaders')} },
    { $different=$compiler.Clone();$different.compiler=Join-Path $PSScriptRoot 'copied/cl.exe';Assert-ReleaseUiCompilerIdentity $compiler $different },
    { $different=$compiler.Clone();$different.compilerSha256='B' * 64;Assert-ReleaseUiCompilerIdentity $compiler $different },
    { $different=$compiler.Clone();$different.compilerEnvironment=@{CL='/DOTHER';_CL_=''};Assert-ReleaseUiCompilerIdentity $compiler $different },
    { $different=$compiler.Clone();$different.compilerEnvironment=@{CL=$compiler.compilerEnvironment.CL;_CL_='/DOTHER'};Assert-ReleaseUiCompilerIdentity $compiler $different }
)) {
    $rejected = $false
    try { & $case } catch { $rejected = $true }
    if (!$rejected) { throw 'A changed build or compiler identity was accepted.' }
}
'PASS UI-only preflight build identity: 2 same-input controls, 6 mismatch controls.'
