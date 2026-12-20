[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$WorkDirectory,
    [Parameter(Mandatory)][string]$BuildRun,
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$StageName = 'stage'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = (Resolve-Path -LiteralPath $WorkDirectory).Path
$run = (Resolve-Path -LiteralPath $BuildRun).Path
$runPrefix = (Join-Path $root 'runs') + [IO.Path]::DirectorySeparatorChar
if (-not $run.StartsWith($runPrefix, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Use a completed build under the assigned ReShade runs directory.'
}
$stage = Join-Path $root $StageName
if (Test-Path -LiteralPath $stage) { throw "Choose an unused stage name: $stage" }
$lockPath = Join-Path $PSScriptRoot '../../host/reshade-build.lock.json'
$noticeLockPath = Join-Path $PSScriptRoot '../../host/reshade-notices.lock.json'
$lock = Get-Content -Raw -LiteralPath $lockPath | ConvertFrom-Json
$noticeLock = Get-Content -Raw -LiteralPath $noticeLockPath | ConvertFrom-Json
if ($noticeLock.sourceRevision -cne $lock.source.revision) { throw 'Notice lock does not match the ReShade source.' }
$build = Get-Content -Raw -LiteralPath (Join-Path $run 'build-inputs.json') | ConvertFrom-Json
$inputs = Get-Content -Raw -LiteralPath (Join-Path $run 'source-inputs.json') | ConvertFrom-Json
$lockHash = (Get-FileHash -LiteralPath $lockPath).Hash
if ($build.lockSha256 -cne $lockHash -or $build.revision -cne $lock.source.revision) { throw 'Build lock does not match the run.' }
foreach ($dependency in @(@{name='ReShade';archive=$lock.source.archive}) + @($lock.dependencies)) {
    $used = @($inputs | Where-Object name -CEQ $dependency.name)
    if ($used.Count -ne 1 -or $used[0].sha256 -cne $dependency.archive.sha256) {
        throw "Staging requires the byte-exact official archive for $($dependency.name). Build without the git-archive caches."
    }
}
foreach ($registry in $lock.generatorRegistries) {
    $inputRecord = @($inputs | Where-Object name -CEQ $registry.name)
    $generatedFrom = @($build.khronos | Where-Object name -CEQ $registry.filename)
    if ($inputRecord.Count -ne 1 -or $inputRecord[0].revision -cne $registry.revision -or
        $inputRecord[0].filename -cne $registry.filename -or $inputRecord[0].sha256 -cne $registry.sha256 -or
        $generatedFrom.Count -ne 1 -or $generatedFrom[0].sha256 -cne $registry.sha256) {
        throw "GLAD registry does not match the locked build input: $($registry.name)"
    }
}

$savedTemp = @{}
foreach ($name in 'TEMP','TMP','TMPDIR') { $savedTemp[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
try {
    $env:TEMP = $env:TMP = $env:TMPDIR = Join-Path $run 'temp'
    $source = Join-Path $run 'source'
    $dll = Join-Path $source 'bin/x64/Release/ReShade64.dll'
    $pe = & $build.dumpbin /nologo /headers /exports /dependents $dll
    if ($LASTEXITCODE -ne 0) { throw 'dumpbin PE inspection failed.' }
    $pe | Set-Content -LiteralPath (Join-Path $run 'pe-inspection.txt') -Encoding utf8NoBOM
    $peText = $pe -join "`n"
    if ($peText -notmatch '8664 machine \(x64\)' -or $peText -notmatch 'File Type: DLL') { throw 'Expected an x64 DLL.' }
    $exports = @('CreateDXGIFactory','CreateDXGIFactory1','CreateDXGIFactory2','D3D11CreateDevice',
        'D3D11CreateDeviceAndSwapChain','D3D12CreateDevice','ReShadeRegisterAddon','ReShadeUnregisterAddon',
        'ReShadeRegisterEvent','ReShadeGetImGuiFunctionTable')
    foreach ($export in $exports) {
        if ($peText -notmatch "(?m)\b$export\s*$") { throw "Missing DLL export $export." }
    }
    if ($peText -match 'PresentContinuation') { throw 'Unexpected private host export.' }
    $version = (Get-Item -LiteralPath $dll).VersionInfo
    $release = $lock.source.tag.TrimStart('v')
    if ($version.FileVersion -cne "$release.1" -or $version.ProductVersion -cne "$release UNOFFICIAL") { throw 'Unexpected PE version.' }
    $api = [int]([regex]::Match((Get-Content -Raw -LiteralPath (Join-Path $source 'include/reshade.hpp')),
            '(?m)^#define RESHADE_API_VERSION (\d+)').Groups[1].Value)
    $compilerLog = Get-Content -Raw -LiteralPath (Join-Path $source 'intermediate/ReShade/x64/Release/ReShade.tlog/CL.command.1.tlog')
    $flags = @("RESHADE_ADDON=$($lock.fullAddonLevel)", 'RESHADE_API_LIBRARY_EXPORT', 'RESHADE_GUI', 'NDEBUG')
    if ($api -ne $lock.addonApi -or @($flags | Where-Object { $compilerLog -notmatch "\b$_\b" }).Count -ne 0) {
        throw 'The built target must use the locked add-on API and full add-on release flags.'
    }
    $noticePayloads = foreach ($notice in $noticeLock.notices) {
        if ($notice.name -notmatch '^[A-Za-z0-9][A-Za-z0-9._-]+$') { throw 'Notice names must be flat.' }
        $originRoot = if ($notice.location -ceq 'source') { $source } else { Join-Path $root 'archives' }
        $file = [IO.Path]::GetFullPath((Join-Path $originRoot $notice.file))
        if (-not $file.StartsWith($originRoot + '\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Notice source escaped its root.' }
        if ($notice.location -ceq 'archives' -and -not (Test-Path -LiteralPath $file)) {
            & curl.exe --fail --silent --show-error --location --retry 2 --output $file $notice.url
            if ($LASTEXITCODE -ne 0) { throw "Could not retrieve $($notice.name)." }
        }
        $bytes = [IO.File]::ReadAllBytes($file)
        $sourceHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
        if ($sourceHash -cne $notice.sourceSha256) { throw "Notice source hash mismatch: $($notice.name)." }
        if ($notice.PSObject.Properties['offset']) {
            $bytes = [byte[]]$bytes[$notice.offset..($notice.offset + $notice.length - 1)]
        }
        $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes))
        if ($hash -cne $notice.sha256) { throw "Notice payload hash mismatch: $($notice.name)." }
        [ordered]@{path="licenses/ReShade/Runtime/$($notice.name)"; sha256=$hash; bytes=$bytes;
            source=$notice.url; sourceSha256=$sourceHash}
    }

    $manifestPath = Join-Path $source $noticeLock.vulkanManifest.file
    $manifestBytes = [IO.File]::ReadAllBytes($manifestPath)
    $manifestHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($manifestBytes))
    if ($manifestHash -cne $noticeLock.vulkanManifest.sha256) { throw 'Vulkan manifest differs from locked ReShade source.' }
    [void][IO.Directory]::CreateDirectory((Join-Path $stage 'Vulkan'))
    [IO.File]::WriteAllBytes((Join-Path $stage 'Vulkan/ReShade64.json'), $manifestBytes)
    [void][IO.Directory]::CreateDirectory((Join-Path $stage 'licenses/ReShade/Runtime'))
    foreach ($notice in $noticePayloads) { [IO.File]::WriteAllBytes((Join-Path $stage $notice.path), $notice.bytes) }
    Copy-Item -LiteralPath $dll -Destination (Join-Path $stage 'dxgi.dll')
    $dllHash = (Get-FileHash -LiteralPath (Join-Path $stage 'dxgi.dll')).Hash
    if ($dllHash -cne (Get-FileHash -LiteralPath $dll).Hash) { throw 'Staged DLL differs from the build.' }
    $shader = Get-Item -LiteralPath (Join-Path $source 'res/shaders/imgui_ps_4_0.cso')
    [ordered]@{schema='nr-nexus-reshade-source/1'; repository=$lock.source.repository; sourceTag=$lock.source.tag;
        sourceRevision=$lock.source.revision; sourceTree=$lock.source.tree; buildLockSha256=$lockHash;
        noticeLockSha256=(Get-FileHash -LiteralPath $noticeLockPath).Hash; configuration=$lock.configuration;
        architecture=$lock.architecture; solutionPlatform=$lock.solutionPlatform; dll='dxgi.dll'; dllSha256=$dllHash;
        dllBytes=(Get-Item -LiteralPath $dll).Length; fileVersion=$version.FileVersion; productVersion=$version.ProductVersion;
        addonApi=$api; fullAddonLevel=$lock.fullAddonLevel; compilerDefinitions=$flags;
        toolchain=@{msvc=$lock.toolchain.msvc; windowsSdk=$lock.toolchain.windowsSdk; python=$lock.toolchain.python;
            msbuild=$build.msbuildFileVersion};
        inputs=$inputs; khronos=$build.khronos; verifiedExports=$exports;
        generatedGuiShader=@{name=$shader.Name; bytes=$shader.Length; sha256=(Get-FileHash -LiteralPath $shader.FullName).Hash};
        vulkanManifest=@{path='Vulkan/ReShade64.json'; sourcePath=$noticeLock.vulkanManifest.file; sha256=$manifestHash};
        notices=@($noticePayloads | ForEach-Object { @{path=$_.path; sha256=$_.sha256; source=$_.source; sourceSha256=$_.sourceSha256} })
    } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $stage 'SOURCE.json') -Encoding utf8NoBOM
    Write-Output "Verified stage: $stage"
    Write-Output "DLL SHA-256: $dllHash"
} finally {
    foreach ($name in $savedTemp.Keys) { [Environment]::SetEnvironmentVariable($name, $savedTemp[$name], 'Process') }
}
