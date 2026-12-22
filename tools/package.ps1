[CmdletBinding()]
param(
    [string]$BinaryPath = (Join-Path $PSScriptRoot '../build/Release/renodx-dlss5.addon64'),
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$ReShadePackageDirectory = (Join-Path $PSScriptRoot '../.local/reshade-package/stage'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot '../dist'),
    [string]$ExpectedTag,
    [string]$XeFgTensorDirectory = '.local/xefg-tensor',
    [string]$XeFgStreamlineDirectory = '.local/xefg-streamline',
    [string]$DlssNrArchivePath = (Join-Path $PSScriptRoot '../tmp/release-package/dlssnr-runtime.zip'),
    [ValidateNotNullOrEmpty()][string]$NvidiaVfgWheelPath
)

$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path -Parent $PSScriptRoot
$taskBinary = (Resolve-Path -LiteralPath $BinaryPath).Path
$taskBinaryDirectory = Split-Path -Parent $taskBinary
$taskBuildDirectory = Split-Path -Parent $taskBinaryDirectory
if ($taskBuildDirectory -and (Test-Path -LiteralPath (Join-Path $taskBuildDirectory '.nr-nexus-test-build'))) {
    throw 'A test-only build is not a distribution candidate. Build without -ForTest in a separate directory.'
}
$taskHost = (Resolve-Path -LiteralPath $HostRoot).Path
$taskOutput = [IO.Path]::GetFullPath($OutputDirectory)

# 不执行 DLL；直接检查 PE 头及版本资源。Debug 资源不可作为发布输入。
function Read-ReleaseDll([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 64 -or [BitConverter]::ToUInt16($bytes, 0) -ne 0x5a4d) {
        throw 'Package input is not a PE DLL.'
    }
    $offset = [BitConverter]::ToInt32($bytes, 0x3c)
    if ($offset -lt 64 -or $offset -gt $bytes.Length - 26 -or
        [BitConverter]::ToUInt32($bytes, $offset) -ne 0x4550 -or
        [BitConverter]::ToUInt16($bytes, $offset + 4) -ne 0x8664 -or
        [BitConverter]::ToUInt16($bytes, $offset + 24) -ne 0x20b -or
        ([BitConverter]::ToUInt16($bytes, $offset + 22) -band 0x2000) -eq 0) {
        throw 'Package requires an AMD64 PE32+ DLL.'
    }
    if ([Diagnostics.FileVersionInfo]::GetVersionInfo($Path).IsDebug) {
        throw 'Debug binaries cannot be packaged for release.'
    }
    return ,$bytes
}
$taskBytes = Read-ReleaseDll $taskBinary
$taskVersion = & (Join-Path $PSScriptRoot 'check-version.ps1') -BinaryPath $taskBinary -ExpectedTag $ExpectedTag
$taskCommit = & git --no-optional-locks -C $taskRoot rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw 'Cannot identify source commit.' }
$taskLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/lock.json') -Raw | ConvertFrom-Json

function Assert-PinnedRepository {
    param([string]$Repository, [string]$Commit)
    $actual = & git --no-optional-locks -C $Repository rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $actual -cne $Commit) { throw "Unpinned license source: $Repository" }
}

function Read-PinnedFile {
    param([string]$Repository, [string]$Commit, [string]$Path)
    # 直接读固定提交的 Git blob，避免稀疏检出遗漏许可，或工作文件改动影响原文。
    $start = [Diagnostics.ProcessStartInfo]::new('git')
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    foreach ($argument in @('--no-optional-locks', '-C', $Repository, 'show', "${Commit}:$Path")) {
        $start.ArgumentList.Add($argument)
    }
    $process = [Diagnostics.Process]::Start($start)
    $errorTask = $process.StandardError.ReadToEndAsync()
    $memory = [IO.MemoryStream]::new()
    try {
        $process.StandardOutput.BaseStream.CopyTo($memory)
        $process.WaitForExit()
        $message = $errorTask.GetAwaiter().GetResult()
        if ($process.ExitCode -ne 0 -or $memory.Length -eq 0) { throw "Missing license input ${Path}: $message" }
        return ,$memory.ToArray()
    } finally {
        $memory.Dispose()
        $process.Dispose()
    }
}

$taskFiles = [ordered]@{}
$taskFiles['renodx-dlss5.addon64'] = $taskBytes
foreach ($taskFile in @('LICENSE', 'THIRD_PARTY_NOTICES.md')) {
    $taskFiles["licenses/$taskFile"] = [IO.File]::ReadAllBytes((Join-Path $taskRoot $taskFile))
    if ($taskFiles["licenses/$taskFile"].Length -eq 0) { throw "Empty package input: $taskFile" }
}
# Temporal files come from this exact candidate tree, not a mutable game
# installation or a different build. The lock checks vendor/model identities;
# the companion loads from the same private directory as its CRT and vendor DLLs.
$taskTemporalLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/temporal-lock.json') -Raw | ConvertFrom-Json
$taskCompanionName = 'NR-Nexus/nexus-temporal.dll'
$taskCompanion = Join-Path $taskBinaryDirectory $taskCompanionName
if (-not (Test-Path -LiteralPath $taskCompanion -PathType Leaf)) { throw "Missing temporal companion in the candidate tree: $taskCompanionName" }
$taskFiles[$taskCompanionName] = [IO.File]::ReadAllBytes($taskCompanion)
if ($taskFiles[$taskCompanionName].Length -lt 64 -or [BitConverter]::ToUInt16($taskFiles[$taskCompanionName], 0) -ne 0x5a4d) {
    throw 'Temporal companion is not a PE DLL.'
}
foreach ($taskTemporalInput in $taskTemporalLock.redistributables) {
    if ($taskTemporalInput.package -cnotmatch '^NR-Nexus/[a-zA-Z0-9_.-]+\.dll$') {
        throw "Invalid private runtime destination: $($taskTemporalInput.package)"
    }
    $taskInputPath = [IO.Path]::GetFullPath((Join-Path $taskBinaryDirectory $taskTemporalInput.package))
    if (-not $taskInputPath.StartsWith($taskBinaryDirectory + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
        -not (Test-Path -LiteralPath $taskInputPath -PathType Leaf)) {
        throw "Missing temporal candidate input: $($taskTemporalInput.package)"
    }
    $taskFiles[$taskTemporalInput.package] = [IO.File]::ReadAllBytes($taskInputPath)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskFiles[$taskTemporalInput.package])) -ine $taskTemporalInput.sha256) {
        throw "Temporal candidate input differs from its fixed source: $($taskTemporalInput.package)"
    }
}
foreach ($taskTemporalLicense in $taskTemporalLock.licenses) {
    $taskLicensePath = Join-Path $taskRoot $taskTemporalLicense.source
    if (-not (Test-Path -LiteralPath $taskLicensePath -PathType Leaf) -or
        (Get-FileHash -LiteralPath $taskLicensePath -Algorithm SHA256).Hash -ine $taskTemporalLicense.sha256) {
        throw "Missing or changed temporal license: $($taskTemporalLicense.source)"
    }
    $taskFiles[$taskTemporalLicense.package] = [IO.File]::ReadAllBytes($taskLicensePath)
}
$taskTemporalSummary = [ordered]@{
    FidelityFX = [ordered]@{Version = $taskTemporalLock.fidelityfx.version; Commit = $taskTemporalLock.fidelityfx.commit}
    DlssSR = [ordered]@{Version = $taskTemporalLock.dlss_sr.version; Commit = $taskTemporalLock.dlss_sr.commit}
    Depth = [ordered]@{Missing = 'fixed-plane'; ModelBundled = $false}
    VisualCRuntime = $taskTemporalLock.msvc.version
    Inputs = @($taskTemporalLock.redistributables | Select-Object package, sha256)
}
if ($PSBoundParameters.ContainsKey('NvidiaVfgWheelPath')) {
    $taskVfgLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
    $taskVfgWheel = (Resolve-Path -LiteralPath $NvidiaVfgWheelPath).Path
    $taskVfgEntries = [ordered]@{}
    $taskVfgRuntimeDirectory = 'NR-Nexus/nvidia-vfg/nvvfx/libs'
    foreach ($taskName in $taskVfgLock.runtime) {
        $taskVfgEntries["$taskVfgRuntimeDirectory/$taskName"] = "nvvfx/libs/$taskName"
    }
    # NGX resolves VSR beside the SR runtime in the add-on's private feature directory.
    $taskVsrName = $taskVfgLock.videoSuperResolution.dll
    $taskVfgEntries["NR-Nexus/$taskVsrName"] = "nvvfx/libs/$taskVsrName"
    foreach ($taskName in $taskVfgLock.licenses) {
        $taskVfgEntries["licenses/temporal/NVIDIA-VFG/$taskName"] = "nvidia_vfx-$($taskVfgLock.wheel.version).dist-info/licenses/packaging/$taskName"
    }

    # Verify and read the same wheel handle. The feature DLL already contains the model weights.
    $taskVfgStream = [IO.File]::OpenRead($taskVfgWheel)
    try {
        $taskVfgHash = (Get-FileHash -InputStream $taskVfgStream -Algorithm SHA256).Hash
        if ($taskVfgHash -ine $taskVfgLock.wheel.sha256) { throw 'NVIDIA VFG wheel SHA-256 does not match the pinned input.' }
        $taskVfgStream.Position = 0
        $taskVfgZip = [IO.Compression.ZipArchive]::new($taskVfgStream, [IO.Compression.ZipArchiveMode]::Read, $true)
        try {
            $taskVfgInputs = foreach ($taskName in $taskVfgEntries.Keys) {
                $taskVfgSource = $taskVfgEntries[$taskName]
                $taskVfgEntry = $taskVfgZip.GetEntry($taskVfgSource)
                if ($null -eq $taskVfgEntry -or $taskVfgEntry.Length -eq 0) { throw "Missing NVIDIA VFG wheel entry: $taskVfgSource" }
                $taskVfgReader = [IO.BinaryReader]::new($taskVfgEntry.Open())
                try { $taskVfgBytes = $taskVfgReader.ReadBytes([int]$taskVfgEntry.Length) }
                finally { $taskVfgReader.Dispose() }
                if ($taskVfgBytes.Length -ne $taskVfgEntry.Length) { throw "Incomplete NVIDIA VFG wheel entry: $taskVfgSource" }
                $taskFiles[$taskName] = $taskVfgBytes
                [ordered]@{source = $taskVfgSource; package = $taskName;
                    sha256 = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskVfgBytes))}
            }
        } finally { $taskVfgZip.Dispose() }
    } finally { $taskVfgStream.Dispose() }

    $taskTemporalSummary['NvidiaVfg'] = [ordered]@{
        SdkVersion = $taskVfgLock.sdkVersion
        Wheel = $taskVfgLock.wheel
        EmbeddedModelPackage = "$taskVfgRuntimeDirectory/$($taskVfgLock.embeddedModelDll)"
        VideoSuperResolution = $taskVfgLock.videoSuperResolution
        Inputs = @($taskVfgInputs)
    }
}


foreach ($taskDocument in @('README.md', 'docs/USER_GUIDE.md')) {
    $taskDocumentPath = Join-Path $taskRoot $taskDocument
    if (-not (Test-Path -LiteralPath $taskDocumentPath -PathType Leaf)) { throw "Missing package input: $taskDocument" }
    $taskDocumentText = [Text.UTF8Encoding]::new($false, $true).GetString([IO.File]::ReadAllBytes($taskDocumentPath))
    if ([string]::IsNullOrWhiteSpace($taskDocumentText)) { throw "Empty package input: $taskDocument" }
}

$taskEffect = 'NR Nexus.fx'
$taskEffectBytes = [IO.File]::ReadAllBytes((Join-Path $taskBinaryDirectory $taskEffect))
if (-not $taskEffectBytes.Length -or
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskEffectBytes)) -cne
        (Get-FileHash -LiteralPath (Join-Path $taskRoot "distribution/$taskEffect")).Hash) {
    throw 'Candidate NR Nexus.fx differs from the distribution source.'
}
$taskEffectEntry = "reshade-shaders/Shaders/NR Nexus.fx"
$taskFiles[$taskEffectEntry] = $taskEffectBytes

# Read only the pinned production files, not the candidate or game directory.
# Setup can compile/extract into an isolated job directory; packaging never downloads or
# includes compiler/SDK/debug inputs or arbitrary files found alongside the runtime.
$taskXeFgTensorLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/xefg-tensor-lock.json') -Raw | ConvertFrom-Json
$taskXeFgStreamlineLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/xefg-streamline-lock.json') -Raw | ConvertFrom-Json
$taskXeFgTensorPath = & (Join-Path $PSScriptRoot 'setup-xefg-tensor.ps1') -OutputDirectory $XeFgTensorDirectory -VerifyOnly
$taskXeFgStreamlinePath = & (Join-Path $PSScriptRoot 'setup-xefg-streamline.ps1') -OutputDirectory $XeFgStreamlineDirectory -VerifyOnly
$taskXeFgTensorEntry = 'NR-Nexus/' + $taskXeFgTensorLock.fatbin.file
$taskXeFgInputs = @(
    [pscustomobject]@{ path = $taskXeFgTensorPath; package = $taskXeFgTensorEntry; sha256 = $taskXeFgTensorLock.fatbin.sha256 }
    foreach ($taskInput in $taskXeFgStreamlineLock.runtime + $taskXeFgStreamlineLock.licenses) {
        $taskInputName = [IO.Path]::GetFileName($taskInput.path)
        [pscustomobject]@{ path = (Join-Path $taskXeFgStreamlinePath $taskInputName);
            package = "NR-Nexus/streamline/$taskInputName"; sha256 = $taskInput.sha256 }
    }
)
foreach ($taskInput in $taskXeFgInputs) {
    $taskInputBytes = [IO.File]::ReadAllBytes($taskInput.path)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskInputBytes)) -ine $taskInput.sha256) {
        throw "XeFG package input differs from its fixed source: $($taskInput.package)"
    }
    $taskFiles[$taskInput.package] = $taskInputBytes
}
$taskTemporalSummary['XeFg'] = [ordered]@{
    TensorNvccVersion = $taskXeFgTensorLock.nvcc
    StreamlineSdkVersion = $taskXeFgStreamlineLock.sdkVersion
    Inputs = @($taskXeFgInputs | Select-Object package, sha256)
}
# The app-local DXGI proxy comes from a pinned source build with full add-on support.
$taskReShadeSource = Join-Path $ReShadePackageDirectory 'SOURCE.json'
if (-not (Test-Path -LiteralPath $taskReShadeSource -PathType Leaf)) {
    throw 'Missing the source-built ReShade package. Run tools/setup-bundled-reshade.ps1 first.'
}
$taskReShadeSource = (Resolve-Path -LiteralPath $taskReShadeSource).Path
$taskReShadeRoot = Split-Path -Parent $taskReShadeSource
$taskReShadeLockPath = Join-Path $taskRoot 'host/reshade-build.lock.json'
$taskReShadeNoticePath = Join-Path $taskRoot 'host/reshade-notices.lock.json'
$taskReShadeLock = Get-Content -Raw -LiteralPath $taskReShadeLockPath | ConvertFrom-Json
$taskReShadeNoticeLock = Get-Content -Raw -LiteralPath $taskReShadeNoticePath | ConvertFrom-Json
$taskReShadeReceipt = Get-Content -Raw -LiteralPath $taskReShadeSource | ConvertFrom-Json
if ($taskReShadeReceipt.schema -cne 'nr-nexus-reshade-source/1' -or
    $taskReShadeReceipt.sourceTag -cne $taskReShadeLock.source.tag -or
    $taskReShadeReceipt.sourceRevision -cne $taskReShadeLock.source.revision -or
    $taskReShadeReceipt.sourceTree -cne $taskReShadeLock.source.tree -or
    $taskReShadeNoticeLock.sourceRevision -cne $taskReShadeLock.source.revision -or
    $taskReShadeReceipt.buildLockSha256 -cne (Get-FileHash -LiteralPath $taskReShadeLockPath).Hash -or
    $taskReShadeReceipt.noticeLockSha256 -cne (Get-FileHash -LiteralPath $taskReShadeNoticePath).Hash -or
    $taskReShadeReceipt.configuration -cne 'Release' -or $taskReShadeReceipt.architecture -cne 'x64' -or
    $taskReShadeReceipt.dll -cne 'dxgi.dll' -or $taskReShadeReceipt.fullAddonLevel -ne 2 -or
    $taskReShadeReceipt.addonApi -ne $taskReShadeLock.addonApi) {
    throw 'ReShade package provenance does not match the pinned full add-on build.'
}
$taskReShadeDllPath = Join-Path $taskReShadeRoot 'dxgi.dll'
$taskReShadeDll = Read-ReleaseDll $taskReShadeDllPath
$taskReShadeVersion = [Diagnostics.FileVersionInfo]::GetVersionInfo($taskReShadeDllPath)
$taskReShadeProduct = $taskReShadeLock.source.tag.TrimStart('v') + ' UNOFFICIAL'
if ($taskReShadeDll.Length -ne $taskReShadeReceipt.dllBytes -or
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskReShadeDll)) -cne $taskReShadeReceipt.dllSha256 -or
    $taskReShadeVersion.FileVersion -cne $taskReShadeReceipt.fileVersion -or
    $taskReShadeVersion.ProductVersion -cne $taskReShadeReceipt.productVersion -or $taskReShadeVersion.ProductVersion -cne $taskReShadeProduct) {
    throw 'The ReShade DLL differs from its source build receipt.'
}
$taskFiles['dxgi.dll'] = $taskReShadeDll
$taskVulkanManifest = [IO.File]::ReadAllBytes((Join-Path $taskReShadeRoot 'Vulkan/ReShade64.json'))
$taskVulkanManifestHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskVulkanManifest))
if ($taskVulkanManifestHash -cne $taskReShadeNoticeLock.vulkanManifest.sha256 -or
    $taskVulkanManifestHash -cne $taskReShadeReceipt.vulkanManifest.sha256 -or
    $taskReShadeReceipt.vulkanManifest.path -cne 'Vulkan/ReShade64.json' -or
    $taskReShadeReceipt.vulkanManifest.sourcePath -cne $taskReShadeNoticeLock.vulkanManifest.file) {
    throw 'Vulkan manifest differs from its pinned ReShade source receipt.'
}
$taskFiles['Vulkan/ReShade64.dll'] = $taskReShadeDll
$taskFiles['Vulkan/ReShade64.json'] = $taskVulkanManifest
foreach ($taskVulkanEntry in @('Install.cmd','Uninstall.cmd','Manage.ps1','GameFiles.ps1','Layer.ps1','FindLayer.ps1')) {
    $taskFiles["Vulkan/$taskVulkanEntry"] = [IO.File]::ReadAllBytes((Join-Path $taskRoot "distribution/vulkan/$taskVulkanEntry"))
}
$taskFiles['licenses/ReShade/SOURCE.json'] = [IO.File]::ReadAllBytes($taskReShadeSource)
foreach ($taskNotice in $taskReShadeNoticeLock.notices) {
    if ($taskNotice.name -cnotmatch '^[A-Za-z0-9][A-Za-z0-9._-]+$') { throw 'Invalid ReShade notice name.' }
    $taskRelativeNotice = "licenses/ReShade/Runtime/$($taskNotice.name)"
    $taskNoticeBytes = [IO.File]::ReadAllBytes((Join-Path $taskReShadeRoot $taskRelativeNotice))
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskNoticeBytes)) -cne $taskNotice.sha256) {
        throw "ReShade notice differs from its pinned source: $($taskNotice.name)"
    }
    $taskFiles[$taskRelativeNotice] = $taskNoticeBytes
}
$taskImageNames = @('quality', 'multipass', 'results', 'diagnostics', 'advanced', 'themes', 'presets',
    'quality-zh', 'multipass-zh', 'results-zh', 'diagnostics-zh', 'advanced-zh', 'themes-zh', 'presets-zh',
    'overview', 'overview-zh', 'dlss-sr', 'dlss-sr-zh', 'video-sr', 'video-sr-zh')
foreach ($taskImage in $taskImageNames) {
    $taskSourcePath = "docs/images/ui/$taskImage.webp"
    $taskDestination = "images/ui/$taskImage.webp"
    $taskFiles[$taskDestination] = [IO.File]::ReadAllBytes((Join-Path $taskRoot $taskSourcePath))
    if ($taskFiles[$taskDestination].Length -eq 0) { throw "Empty package input: $taskSourcePath" }
}
$taskGuide = & (Join-Path $PSScriptRoot 'build-offline-guide.ps1') -SourceRoot $taskRoot -SourceCommit $taskCommit
$taskFiles['NR-Nexus-Guide·玩家指南.html'] = $taskGuide.Bytes
Assert-PinnedRepository $taskHost $taskLock.host.commit
$taskFiles['licenses/RenoDX/LICENSE'] = Read-PinnedFile $taskHost $taskLock.host.commit 'LICENSE'
$taskHostNotices = foreach ($taskHeader in @(
    'src/utils/directx.hpp', 'src/utils/float16.hpp', 'src/utils/path.hpp', 'src/utils/vtable.hpp',
    'src/utils/detour.hpp', 'src/utils/log.hpp', 'src/utils/format.hpp', 'src/utils/png.hpp'
)) {
    $taskText = [Text.Encoding]::UTF8.GetString((Read-PinnedFile $taskHost $taskLock.host.commit $taskHeader))
    $taskNotice = [regex]::Match($taskText, '(?s)\A\s*(/\*.*?\*/)')
    if (-not $taskNotice.Success -or $taskNotice.Value -notmatch 'Copyright') { throw "Missing RenoDX copyright: $taskHeader" }
    "$taskHeader`n$($taskNotice.Groups[1].Value)"
}
$taskFiles['licenses/RenoDX/NOTICE.txt'] = [Text.Encoding]::UTF8.GetBytes(($taskHostNotices -join "`n`n") + "`n")
$taskLicenseInputs = @(
    @('external/Detours', 'LICENSE.md', 'licenses/Detours/LICENSE.md'),
    @('external/reshade', 'LICENSE.md', 'licenses/ReShade/LICENSE.md'),
    @('external/reshade/deps/imgui', 'LICENSE.txt', 'licenses/DearImGui/LICENSE.txt'),
    @('external/json', 'LICENSE.MIT', 'licenses/nlohmann-json/LICENSE.MIT'),
    @('external/Streamline', 'license.txt', 'licenses/Streamline/license.txt'),
    @('external/DLSS', 'LICENSE.txt', 'licenses/NVIDIA-DLSS/LICENSE.txt')
)
foreach ($taskInput in $taskLicenseInputs) {
    $taskDependency = @($taskLock.dependencies | Where-Object path -CEQ $taskInput[0])
    if ($taskDependency.Count -ne 1) { throw "Missing dependency lock: $($taskInput[0])" }
    $taskRepository = Join-Path $taskHost $taskInput[0]
    Assert-PinnedRepository $taskRepository $taskDependency[0].commit
    $taskFiles[$taskInput[2]] = Read-PinnedFile $taskRepository $taskDependency[0].commit $taskInput[1]
}

# 根许可未列全的版权从实际使用的头文件取原文；不改写、翻译法律文本。
$taskJson = $taskLock.dependencies | Where-Object path -CEQ 'external/json'
$taskJsonNotices = foreach ($taskHeader in @(
    'include/nlohmann/json.hpp',
    'include/nlohmann/detail/output/serializer.hpp',
    'include/nlohmann/detail/conversions/to_chars.hpp',
    'include/nlohmann/detail/meta/cpp_future.hpp',
    'include/nlohmann/thirdparty/hedley/hedley.hpp'
)) {
    $taskText = [Text.Encoding]::UTF8.GetString((Read-PinnedFile (Join-Path $taskHost $taskJson.path) $taskJson.commit $taskHeader))
    $taskLines = @([regex]::Matches($taskText, '(?m)^// SPDX-(?:FileCopyrightText|License-Identifier):[^\r\n]+') | ForEach-Object Value)
    if (-not $taskLines.Count) { throw "Missing JSON copyright: $taskHeader" }
    "$taskHeader`n$($taskLines -join "`n")"
}
$taskFiles['licenses/nlohmann-json/NOTICE.txt'] = [Text.Encoding]::UTF8.GetBytes(($taskJsonNotices -join "`n`n") + "`n")
$taskStreamline = $taskLock.dependencies | Where-Object path -CEQ 'external/Streamline'
$taskStreamlineNotices = foreach ($taskHeader in @(
    'sl_core_api.h', 'sl_struct.h', 'sl_consts.h', 'sl_version.h', 'sl_result.h',
    'sl_appidentity.h', 'sl_device_wrappers.h', 'sl_core_types.h', 'sl.h', 'sl_dlss.h', 'sl_dlss_g.h'
)) {
    $taskText = [Text.Encoding]::UTF8.GetString((Read-PinnedFile (Join-Path $taskHost $taskStreamline.path) $taskStreamline.commit "include/$taskHeader"))
    $taskNotice = [regex]::Matches($taskText, '(?s)/\*.*?\*/') | Where-Object Value -Match 'Copyright' | Select-Object -First 1
    # 部分短接口头没有版权块；它们仍由同包的上游根许可覆盖。
    if ($taskNotice) { "include/$taskHeader`n$($taskNotice.Value)" }
}
$taskFiles['licenses/Streamline/NOTICE.txt'] = [Text.Encoding]::UTF8.GetBytes(($taskStreamlineNotices -join "`n`n") + "`n")
$taskFiles['NR-Nexus/VERSION.txt'] = [Text.Encoding]::UTF8.GetBytes("Version: $($taskVersion.Version)`nTag: $($taskVersion.Tag)`nSource: $taskCommit`n")

# 仅从显式白名单创建归档，不递归复制构建目录或游戏运行环境。
$taskArchive = Join-Path $taskOutput ($taskVersion.ArchiveStem + '-windows-x64.zip')
$taskChecksum = $taskArchive + '.sha256'
if ((Test-Path -LiteralPath $taskArchive) -or (Test-Path -LiteralPath $taskChecksum)) {
    throw 'Refusing to overwrite an existing package or checksum.'
}
# The NR DLL is taken from the locked release attachment, never from a local
# game install. Hash the archive and read the entry on the same handle.
$taskNrLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/dlssnr-runtime-lock.json') -Raw | ConvertFrom-Json
if (-not (Test-Path -LiteralPath $DlssNrArchivePath -PathType Leaf)) {
    throw 'Missing the pinned DLSS NR source archive. Pass -DlssNrArchivePath or prepare tmp/release-package/dlssnr-runtime.zip.'
}
$taskNrStream = [IO.File]::OpenRead((Resolve-Path -LiteralPath $DlssNrArchivePath).Path)
try {
    if ((Get-FileHash -InputStream $taskNrStream -Algorithm SHA256).Hash -cne $taskNrLock.archive.sha256) {
        throw 'DLSS NR source archive SHA-256 does not match the lock.'
    }
    $taskNrStream.Position = 0
    $taskNrZip = [IO.Compression.ZipArchive]::new($taskNrStream, [IO.Compression.ZipArchiveMode]::Read, $true)
    try {
        $taskNrEntry = $taskNrZip.GetEntry($taskNrLock.dll.entry)
        if (-not $taskNrEntry -or $taskNrEntry.Length -le 0) { throw 'Missing DLL in the pinned DLSS NR source archive.' }
        $taskNrReader = [IO.BinaryReader]::new($taskNrEntry.Open())
        try { $taskNrBytes = $taskNrReader.ReadBytes([int]$taskNrEntry.Length) }
        finally { $taskNrReader.Dispose() }
        if ($taskNrBytes.Length -ne $taskNrEntry.Length -or
            [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskNrBytes)) -cne $taskNrLock.dll.sha256) {
            throw 'DLSS NR DLL SHA-256 does not match the lock.'
        }
    } finally { $taskNrZip.Dispose() }
} finally { $taskNrStream.Dispose() }
$taskNrPackage = 'NR-Nexus/nvngx_dlssnr.dll'
$taskFiles[$taskNrPackage] = $taskNrBytes
$taskTemporalSummary['DlssNR'] = [ordered]@{
    Version = $taskNrLock.version
    Archive = $taskNrLock.archive
    Package = $taskNrPackage
    Sha256 = $taskNrLock.dll.sha256
}
$taskFiles['NR-Nexus/DEPENDENCIES.json'] = [Text.Encoding]::UTF8.GetBytes(($taskTemporalSummary | ConvertTo-Json -Depth 8) + "`n")

# Install only the exact game payload recorded by this package, not unrelated root files.
$taskVulkanPayload = @($taskFiles.Keys | Where-Object { $_ -cin 'renodx-dlss5.addon64', $taskEffectEntry -or $_ -clike 'NR-Nexus/*' } | Sort-Object | ForEach-Object {
    [ordered]@{path=$_; sha256=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskFiles[$_]))}
})
$taskFiles['Vulkan/PAYLOAD.json'] = [Text.Encoding]::UTF8.GetBytes((ConvertTo-Json -InputObject $taskVulkanPayload -Depth 4) + "`n")
# Build the small GUI from this package's frozen checkout. The official
# ReShade installer is not embedded; only the project executable and the
# pinned compatibility facts are added to the existing manual package.
$taskSetupBuild = Join-Path $taskOutput ('.setup-' + [guid]::NewGuid().ToString('N'))
try {
    $taskSetup = & (Join-Path $PSScriptRoot 'build-game-installer.ps1') -OutputDirectory $taskSetupBuild -SourceCommit $taskCommit
    $taskFiles['NR-Nexus-Manager.exe'] = [IO.File]::ReadAllBytes($taskSetup.Path)
    $taskFiles['Installer/Compatibility.ini'] = [IO.File]::ReadAllBytes($taskSetup.CompatibilityPath)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskFiles['NR-Nexus-Manager.exe'])) -cne $taskSetup.Sha256 -or
        [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskFiles['Installer/Compatibility.ini'])) -cne $taskSetup.CompatibilitySha256) {
        throw 'Installer inputs changed during packaging.'
    }
    # The native helper reuses the add-on's official release metadata parser.
    # Pin its inputs to the same checkout as the manager.
    if ((& git --no-optional-locks -C $taskRoot rev-parse HEAD) -cne $taskCommit -or
        @(& git --no-optional-locks -C $taskRoot status --porcelain --untracked-files=all -- 'distribution/installer/native' 'update_release.hpp' 'tools/build-release-info.ps1' 'tests/test-support.ps1').Count) {
        throw 'Freeze release metadata helper source before packaging.'
    }
    $taskReleaseInfo = & (Join-Path $PSScriptRoot 'build-release-info.ps1') -OutputDirectory $taskSetupBuild -HostRoot $taskHost
    $taskFiles['Installer/NR-Nexus-ReleaseInfo.exe'] = [IO.File]::ReadAllBytes($taskReleaseInfo.Path)
    if ([Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskFiles['Installer/NR-Nexus-ReleaseInfo.exe'])) -cne $taskReleaseInfo.Sha256) {
        throw 'Release metadata helper changed during packaging.'
    }
    $taskSetupReceipt = [ordered]@{
        releaseInfoSha256 = $taskReleaseInfo.Sha256
        version = $taskSetup.Version
        source = $taskSetup.Source
        executableSha256 = $taskSetup.Sha256
        compatibilitySha256 = $taskSetup.CompatibilitySha256
        officialSetup = [ordered]@{
            version = $taskSetup.OfficialSetupVersion
            sha256 = $taskSetup.OfficialSetupSha256
            url = $taskSetup.OfficialSetupUrl
        }
    }
    $taskFiles['Installer/SOURCE.json'] = [Text.Encoding]::UTF8.GetBytes((ConvertTo-Json -InputObject $taskSetupReceipt) + [Environment]::NewLine)
} finally {
    $taskSetupExe = Join-Path $taskSetupBuild 'NR-Nexus-Manager.exe'
    if ([IO.File]::Exists($taskSetupExe)) { [IO.File]::Delete($taskSetupExe) }
    foreach ($name in @('NR-Nexus-ReleaseInfo.exe','release-info.obj','release-info-compile.log')) {
        $file = Join-Path $taskSetupBuild $name
        if ([IO.File]::Exists($file)) { [IO.File]::Delete($file) }
    }
    if ([IO.Directory]::Exists($taskSetupBuild)) { [IO.Directory]::Delete($taskSetupBuild, $false) }
}
[IO.Directory]::CreateDirectory($taskOutput) | Out-Null
$taskCreatedArchive = $false
$taskCreatedChecksum = $false
try {
    $taskStream = [IO.File]::Open($taskArchive, [IO.FileMode]::CreateNew, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    $taskCreatedArchive = $true
    try {
        $taskZip = [IO.Compression.ZipArchive]::new($taskStream, [IO.Compression.ZipArchiveMode]::Create, $true)
        try {
            foreach ($taskName in $taskFiles.Keys) {
                $taskEntry = $taskZip.CreateEntry($taskName, [IO.Compression.CompressionLevel]::Optimal)
                $taskEntryStream = $taskEntry.Open()
                try { $taskEntryStream.Write($taskFiles[$taskName]) } finally { $taskEntryStream.Dispose() }
            }
        } finally { $taskZip.Dispose() }
    } finally { $taskStream.Dispose() }
    $taskZip = [IO.Compression.ZipFile]::OpenRead($taskArchive)
    try {
        $taskNames = @($taskZip.Entries | ForEach-Object FullName)
        if ($taskNames.Count -ne $taskFiles.Count -or
            (Compare-Object @($taskFiles.Keys) $taskNames -CaseSensitive)) { throw 'ZIP entry whitelist mismatch.' }
        foreach ($taskName in $taskFiles.Keys) {
            $taskEntryStream = $taskZip.GetEntry($taskName).Open()
            try {
                $taskHasher = [Security.Cryptography.SHA256]::Create()
                try { $taskEmbeddedHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskEntryStream)) }
                finally { $taskHasher.Dispose() }
            } finally { $taskEntryStream.Dispose() }
            if ($taskEmbeddedHash -cne [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskFiles[$taskName]))) {
                throw "ZIP file hash mismatch: $taskName"
            }
        }
    } finally { $taskZip.Dispose() }
    $taskHash = (Get-FileHash -LiteralPath $taskArchive -Algorithm SHA256).Hash.ToLowerInvariant()
    $taskChecksumStream = [IO.File]::Open($taskChecksum, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)
    $taskCreatedChecksum = $true
    try {
        $taskChecksumBytes = [Text.Encoding]::UTF8.GetBytes("$taskHash  $([IO.Path]::GetFileName($taskArchive))`n")
        $taskChecksumStream.Write($taskChecksumBytes)
    } finally { $taskChecksumStream.Dispose() }
} catch {
    # 失败只撤回本次创建的不完整产物，不触碰已存在的发布包。
    if ($taskCreatedChecksum) { [IO.File]::Delete($taskChecksum) }
    if ($taskCreatedArchive) { [IO.File]::Delete($taskArchive) }
    throw
}
[pscustomobject]@{
    Version = $taskVersion.Version
    Tag = $taskVersion.Tag
    ArchivePath = $taskArchive
    ChecksumPath = $taskChecksum
}
