[CmdletBinding()]
param(
    [string]$BinaryPath = (Join-Path $PSScriptRoot '../build/Release/renodx-dlss5.addon64'),
    [string]$HostRoot = (Join-Path $PSScriptRoot '../.local/renodx'),
    [string]$ReShadePackageDirectory = (Join-Path $PSScriptRoot '../.local/reshade-package/stage'),
    [string]$OutputDirectory = (Join-Path $PSScriptRoot ('../tmp/package-tests-' + [guid]::NewGuid().ToString('N'))),
    [string]$XeFgTensorDirectory = '.local/xefg-tensor',
    [string]$XeFgStreamlineDirectory = '.local/xefg-streamline',
    [ValidateNotNullOrEmpty()][string]$NvidiaVfgWheelPath
)

$ErrorActionPreference = 'Stop'
$taskRoot = Split-Path -Parent $PSScriptRoot
$taskPackage = Join-Path $taskRoot 'tools/package.ps1'
$taskBinary = (Resolve-Path -LiteralPath $BinaryPath).Path
$taskHost = (Resolve-Path -LiteralPath $HostRoot).Path
$taskVersion = & (Join-Path $taskRoot 'tools/check-version.ps1') -BinaryPath $taskBinary
$taskTemporalLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/temporal-lock.json') -Raw | ConvertFrom-Json
$taskReShadeNotices = Get-Content -LiteralPath (Join-Path $taskRoot 'host/reshade-notices.lock.json') -Raw | ConvertFrom-Json
$taskCompanionName = 'NR-Nexus/nexus-temporal.dll'
$taskCompanionPath = Join-Path (Split-Path $taskBinary -Parent) $taskCompanionName
# 仅在新项目的隔离输出下生成测试夹具；不替换真实输入或安装环境。
. (Join-Path $PSScriptRoot 'test-support.ps1')
$taskOutput = Initialize-TestOutput $OutputDirectory
$taskPassed = 0

function Assert-Test {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw $Message }
}

function Assert-PackageRejected {
    param([hashtable]$Arguments, [string]$MessagePattern)
    $rejected = $false
    try { & $taskPackage @Arguments | Out-Null }
    catch {
        if (($_.Exception.Message + ' ' + $_.FullyQualifiedErrorId) -notmatch $MessagePattern) { throw "Wrong rejection: $($_.Exception.Message)" }
        $rejected = $true
    }
    Assert-Test $rejected "Package was not rejected: $MessagePattern"
    $script:taskPassed++
}

function Read-ZipText([string]$Name) {
    $reader = [IO.StreamReader]::new($taskZip.GetEntry($Name).Open(), [Text.UTF8Encoding]::new($false, $true))
    try { return $reader.ReadToEnd() } finally { $reader.Dispose() }
}

function Assert-DocumentLinks([string]$Name, [string]$Text, [hashtable]$Documents, [string[]]$Paths, [bool]$Source = $false) {
    $chineseStart = $Text.IndexOf('## 简体中文', [StringComparison]::Ordinal)
    $englishStart = $Text.IndexOf('## English', [StringComparison]::Ordinal)
    Assert-Test ([regex]::Matches($Text, '(?m)^## 简体中文\r?$').Count -eq 1 -and
        [regex]::Matches($Text, '(?m)^## English\r?$').Count -eq 1 -and
        $englishStart -lt $chineseStart) "Expected one English section followed by one Chinese section in $Name"
    Assert-Test ($Text.Substring(0, $englishStart).Contains('[English](#english) · [简体中文](#简体中文)')) "Language navigation missing in $Name"
    $englishImages = @()
    $chineseImages = @()
    foreach ($image in [regex]::Matches($Text, '!\[[^\]]*\]\(([^\s)]+)\)')) {
        $imageTarget = $image.Groups[1].Value
        $file = [IO.Path]::GetFileName($imageTarget)
        $chinese = $image.Index -gt $chineseStart
        # Game comparison images are language-neutral; both sections reuse the same asset.
        if ($imageTarget -cmatch '^(?:https://github\.com/williamstosh/RenoDX-DLSSNR-Nexus/blob/[a-f0-9]{40}/)?docs/compare/assets/[a-z0-9/-]+/(?:preview|readme)\.(?:webp|png|jpg)$') {
            if ($chinese) { $chineseImages += $imageTarget } else { $englishImages += $imageTarget }
            continue
        }
        Assert-Test (($file -cmatch '-zh\.webp$') -eq $chinese) "Image language mismatch in ${Name}: $file"
        if ($chinese) { $chineseImages += $file -creplace '-zh\.webp$', '.webp' }
        else { $englishImages += $file }
    }
    Assert-Test ($englishImages.Count -gt 0 -and $englishImages.Count -eq $chineseImages.Count -and
        -not (Compare-Object $englishImages $chineseImages -CaseSensitive)) "Unpaired language images in $Name"
    foreach ($link in [regex]::Matches($Text, '\]\(([^\s)]+)\)')) {
        $target = $link.Groups[1].Value
        if ($target -match '^(?:[a-zA-Z][a-zA-Z0-9+.-]*:|//)') { continue }
        $parts = $target -split '#', 2
        $path = if ($parts[0]) {
            [IO.Path]::GetRelativePath($taskRoot, [IO.Path]::GetFullPath(
                (Join-Path (Split-Path (Join-Path $taskRoot $Name) -Parent) $parts[0]))) -replace '\\', '/'
        } else { $Name }
        $exists = if ($Source) { Test-Path -LiteralPath (Join-Path $taskRoot $path) } else { $Paths -ccontains $path }
        Assert-Test $exists "Broken relative link in ${Name}: $target"
        if ($parts.Count -ne 2 -or -not $parts[1]) { continue }
        Assert-Test ($Documents.ContainsKey($path)) "Unverified anchor target in ${Name}: $target"
        $anchors = [Collections.Generic.List[string]]::new()
        $duplicates = @{}
        foreach ($heading in [regex]::Matches($Documents[$path], '(?m)^#{1,6}\s+(.+?)\s*#*\r?$')) {
            $slug = $heading.Groups[1].Value.ToLowerInvariant()
            $slug = [regex]::Replace($slug, '\[([^\]]+)\]\([^)]*\)', '$1')
            $slug = [regex]::Replace($slug, '<[^>]+>', '')
            $slug = [regex]::Replace($slug, '[^\p{L}\p{M}\p{N}_\-\s]', '') -replace '\s', '-'
            $base = $slug
            if ($duplicates.ContainsKey($base)) { $duplicates[$base]++; $slug += '-' + $duplicates[$base] }
            else { $duplicates[$base] = 0 }
            $anchors.Add($slug)
        }
        foreach ($anchor in [regex]::Matches($Documents[$path], '<(?:a|h[1-6])\b[^>]*(?:id|name)=["'']([^"'']+)["'']')) {
            $anchors.Add($anchor.Groups[1].Value)
        }
        Assert-Test ($anchors -ccontains [Uri]::UnescapeDataString($parts[1])) "Broken anchor in ${Name}: $target"
    }
}

$taskArguments = @{
    BinaryPath = $taskBinary
    HostRoot = $taskHost
    ReShadePackageDirectory = $ReShadePackageDirectory
    OutputDirectory = (Join-Path $taskOutput 'valid')
    ExpectedTag = $taskVersion.Tag
    XeFgTensorDirectory = $XeFgTensorDirectory
    XeFgStreamlineDirectory = $XeFgStreamlineDirectory
}
$taskTensorLock = Get-Content -Raw -LiteralPath (Join-Path $taskRoot 'host/xefg-tensor-lock.json') | ConvertFrom-Json
$taskStreamlineLock = Get-Content -Raw -LiteralPath (Join-Path $taskRoot 'host/xefg-streamline-lock.json') | ConvertFrom-Json
$taskXeFgExpected = [ordered]@{}
$taskXeFgExpected["NR-Nexus/$($taskTensorLock.fatbin.file)"] = $taskTensorLock.fatbin.sha256
foreach ($taskEntry in $taskStreamlineLock.runtime + $taskStreamlineLock.licenses) {
    $taskXeFgExpected["NR-Nexus/streamline/$([IO.Path]::GetFileName($taskEntry.path))"] = $taskEntry.sha256
}
$taskVfgExpected = [ordered]@{}
$taskVfgLock = $null
if ($PSBoundParameters.ContainsKey('NvidiaVfgWheelPath')) {
    $taskArguments.NvidiaVfgWheelPath = (Resolve-Path -LiteralPath $NvidiaVfgWheelPath).Path
    $taskVfgLock = Get-Content -LiteralPath (Join-Path $taskRoot 'host/nvidia-vfg-lock.json') -Raw | ConvertFrom-Json
    foreach ($taskName in $taskVfgLock.runtime) {
        $taskVfgExpected["NR-Nexus/nvidia-vfg/nvvfx/libs/$taskName"] = "nvvfx/libs/$taskName"
    }
    foreach ($taskName in $taskVfgLock.licenses) {
        $taskVfgExpected["licenses/temporal/NVIDIA-VFG/$taskName"] = "nvidia_vfx-$($taskVfgLock.wheel.version).dist-info/licenses/packaging/$taskName"
    }
}
$taskResult = & $taskPackage @taskArguments
Assert-Test ($taskResult.Version -ceq $taskVersion.Version -and $taskResult.Tag -ceq $taskVersion.Tag) 'Package version mismatch.'
Assert-Test ([IO.Path]::GetFileName($taskResult.ArchivePath) -ceq ($taskVersion.ArchiveStem + '-windows-x64.zip')) 'ArchiveStem was not reused.'
$taskZip = [IO.Compression.ZipFile]::OpenRead($taskResult.ArchivePath)
try {
    $taskNames = @($taskZip.Entries | ForEach-Object FullName)
    $taskExpected = @('renodx-dlss5.addon64', 'LICENSE', 'THIRD_PARTY_NOTICES.md', 'README.md', 'USER_GUIDE.md', 'NR-Nexus-Guide.html', 'VERSION.txt',
        'licenses/RenoDX/LICENSE', 'licenses/RenoDX/NOTICE.txt', 'licenses/Detours/LICENSE.md',
        'licenses/ReShade/LICENSE.md', 'licenses/DearImGui/LICENSE.txt', 'licenses/nlohmann-json/LICENSE.MIT',
        'licenses/nlohmann-json/NOTICE.txt', 'licenses/Streamline/license.txt', 'licenses/Streamline/NOTICE.txt',
        'licenses/NVIDIA-DLSS/LICENSE.txt')
    $taskExpected += @($taskCompanionName, 'NR-Nexus/DEPENDENCIES.json', 'dxgi.dll', 'licenses/ReShade/SOURCE.json')
    $taskExpected += @($taskReShadeNotices.notices | ForEach-Object { "licenses/ReShade/Runtime/$($_.name)" })
    $taskExpected += @($taskTemporalLock.redistributables | ForEach-Object package)
    $taskExpected += @($taskTemporalLock.licenses | ForEach-Object package)
    $taskExpected += @($taskXeFgExpected.Keys)
    $taskExpected += @($taskVfgExpected.Keys)
    $taskImageNames = @('quality', 'multipass', 'results', 'diagnostics', 'advanced', 'themes', 'presets',
        'quality-zh', 'multipass-zh', 'results-zh', 'diagnostics-zh', 'advanced-zh', 'themes-zh', 'presets-zh',
        'overview', 'overview-zh', 'dlss-sr', 'dlss-sr-zh')
    $taskExpected += @($taskImageNames | ForEach-Object { "images/ui/$_.webp" })
    Assert-Test ($taskNames.Count -eq $taskExpected.Count -and
        -not (Compare-Object $taskExpected $taskNames -CaseSensitive)) 'Complete ZIP whitelist mismatch.'
    $taskBinaries = @($taskNames | Where-Object { $_ -match '(?i)\.(addon64|dll|exe|pdb|lib|exp|ini|bin|fatbin|onnx|safetensors)$' })
    $taskExpectedBinaries = @('renodx-dlss5.addon64', 'dxgi.dll', $taskCompanionName) + @($taskTemporalLock.redistributables | ForEach-Object package)
    $taskExpectedBinaries += @($taskXeFgExpected.Keys | Where-Object { $_ -cmatch '\.(dll|fatbin)$' })
    $taskExpectedBinaries += @($taskVfgExpected.Keys | Where-Object { $_ -clike '*.dll' })
    Assert-Test ($taskBinaries.Count -eq $taskExpectedBinaries.Count -and
        -not (Compare-Object $taskBinaries $taskExpectedBinaries -CaseSensitive)) 'Unexpected binary/config/model in ZIP.'
    $taskReShadeReceipt = Read-ZipText 'licenses/ReShade/SOURCE.json' | ConvertFrom-Json
    $taskReShadeStream = $taskZip.GetEntry('dxgi.dll').Open()
    try { $taskReShadeHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskReShadeStream)) }
    finally { $taskReShadeStream.Dispose() }
    Assert-Test ($taskReShadeHash -ceq $taskReShadeReceipt.dllSha256 -and
        $taskReShadeHash -ceq (Get-FileHash -LiteralPath (Join-Path $ReShadePackageDirectory 'dxgi.dll')).Hash -and
        $taskReShadeReceipt.fullAddonLevel -eq 2) 'Archived ReShade differs from the verified full add-on source build.'
    $taskDa2Files = @($taskNames | Where-Object { $_ -match '(?i)\.onnx$|(^|/)(DirectML|onnxruntime(?:_providers_shared)?)\.dll$' })
    Assert-Test ($taskDa2Files.Count -eq 0) 'The ZIP contains a DA2 graph or runtime.'
    foreach ($taskPrivateDll in @('nvngx_dlss.dll', 'msvcp140.dll', 'msvcp140_1.dll', 'vcruntime140.dll', 'vcruntime140_1.dll', 'WinPixEventRuntime.dll')) {
        Assert-Test ($taskNames -ccontains "NR-Nexus/$taskPrivateDll" -and $taskNames -notcontains $taskPrivateDll) "Temporal dependency must stay out of the game root: $taskPrivateDll"
    }
    foreach ($taskTemporalInput in @($taskTemporalLock.redistributables) + @($taskTemporalLock.licenses)) {
        $taskInputStream = $taskZip.GetEntry($taskTemporalInput.package).Open()
        $taskHasher = [Security.Cryptography.SHA256]::Create()
        try { $taskHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskInputStream)) }
        finally { $taskHasher.Dispose(); $taskInputStream.Dispose() }
        Assert-Test ($taskHash -ieq $taskTemporalInput.sha256) "Temporal input identity changed: $($taskTemporalInput.package)"
    }
    $taskTemporalSummary = Read-ZipText 'NR-Nexus/DEPENDENCIES.json' | ConvertFrom-Json
    Assert-Test ($taskTemporalSummary.FidelityFX.Commit -ceq $taskTemporalLock.fidelityfx.commit -and
        $taskTemporalSummary.DlssSR.Commit -ceq $taskTemporalLock.dlss_sr.commit -and
        $taskTemporalSummary.DlssSR.Version -ceq $taskTemporalLock.dlss_sr.version -and
        $taskTemporalSummary.Depth.Missing -ceq 'fixed-plane' -and
        $taskTemporalSummary.Depth.ModelBundled -eq $false -and
        $taskTemporalSummary.VisualCRuntime -ceq $taskTemporalLock.msvc.version) 'Temporal source metadata mismatch.'
    $taskXeFgSummary = $taskTemporalSummary.XeFg
    Assert-Test ($taskXeFgSummary.TensorNvccVersion -ceq $taskTensorLock.nvcc -and
        $taskXeFgSummary.StreamlineSdkVersion -ceq $taskStreamlineLock.sdkVersion -and
        $taskXeFgSummary.Inputs.Count -eq $taskXeFgExpected.Count -and
        -not (Compare-Object @($taskXeFgExpected.Keys) @($taskXeFgSummary.Inputs.package) -CaseSensitive)) 'XeFG package receipt mismatch.'
    foreach ($taskInput in $taskXeFgSummary.Inputs) {
        $taskPackedInput = $taskZip.GetEntry($taskInput.package).Open()
        try { $taskInputHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskPackedInput)) }
        finally { $taskPackedInput.Dispose() }
        Assert-Test ($taskInputHash -ieq $taskXeFgExpected[$taskInput.package] -and
            $taskInputHash -ieq $taskInput.sha256) "XeFG bytes or receipt differ from the lock: $($taskInput.package)"
    }
    $taskPassed++
    $taskVfgSummary = $taskTemporalSummary.NvidiaVfg
    if ($taskVfgLock) {
        Assert-Test ($taskVfgSummary.SdkVersion -ceq $taskVfgLock.sdkVersion -and
            $taskVfgSummary.Wheel.filename -ceq $taskVfgLock.wheel.filename -and
            $taskVfgSummary.Wheel.url -ceq $taskVfgLock.wheel.url -and
            $taskVfgSummary.Wheel.version -ceq $taskVfgLock.wheel.version -and
            $taskVfgSummary.Wheel.sha256 -ceq $taskVfgLock.wheel.sha256 -and
            $taskVfgSummary.EmbeddedModelPackage -ceq 'NR-Nexus/nvidia-vfg/nvvfx/libs/nvVFXVideoFrameGeneration.dll') 'NVIDIA VFG source metadata mismatch.'
        Assert-Test ($taskVfgSummary.Inputs.Count -eq $taskVfgExpected.Count -and
            -not (Compare-Object @($taskVfgExpected.Keys) @($taskVfgSummary.Inputs.package) -CaseSensitive)) 'NVIDIA VFG receipt whitelist mismatch.'
        $taskVfgWheelZip = [IO.Compression.ZipFile]::OpenRead($taskArguments.NvidiaVfgWheelPath)
        try {
            foreach ($taskVfgInput in $taskVfgSummary.Inputs) {
                $taskName = $taskVfgInput.package
                Assert-Test ($taskVfgInput.source -ceq $taskVfgExpected[$taskName]) "NVIDIA VFG wheel path mismatch: $taskName"
                $taskVfgSource = $taskVfgWheelZip.GetEntry($taskVfgInput.source).Open()
                $taskVfgPacked = $taskZip.GetEntry($taskName).Open()
                try {
                    $taskVfgSourceHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskVfgSource))
                    $taskVfgPackedHash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($taskVfgPacked))
                    Assert-Test ($taskVfgPackedHash -ceq $taskVfgSourceHash -and
                        $taskVfgPackedHash -ceq $taskVfgInput.sha256) "NVIDIA VFG bytes changed: $taskName"
                } finally { $taskVfgPacked.Dispose(); $taskVfgSource.Dispose() }
            }
        } finally { $taskVfgWheelZip.Dispose() }
        $taskPassed++
    } else {
        Assert-Test ($null -eq $taskVfgSummary) 'Default archive gained optional NVIDIA VFG metadata.'
    }
    $taskCompanionStream = $taskZip.GetEntry($taskCompanionName).Open()
    $taskHasher = [Security.Cryptography.SHA256]::Create()
    try { $taskCompanionHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskCompanionStream)) }
    finally { $taskHasher.Dispose(); $taskCompanionStream.Dispose() }
    Assert-Test ($taskCompanionHash -ceq (Get-FileHash -LiteralPath $taskCompanionPath).Hash) 'Archived companion differs from this candidate.'
    foreach ($taskEntry in $taskZip.Entries) {
        Assert-Test ($taskEntry.FullName -notmatch '\\|(^|/)\.\.(/|$)|^/') 'Invalid archive path.'
        Assert-Test ($taskEntry.Length -gt 0) "Empty ZIP entry: $($taskEntry.FullName)"
    }
    $taskAddonStream = $taskZip.GetEntry('renodx-dlss5.addon64').Open()
    $taskHasher = [Security.Cryptography.SHA256]::Create()
    try { $taskAddonHash = [Convert]::ToHexString($taskHasher.ComputeHash($taskAddonStream)) }
    finally { $taskHasher.Dispose(); $taskAddonStream.Dispose() }
    Assert-Test ($taskAddonHash -ceq (Get-FileHash -LiteralPath $taskBinary).Hash) 'Archived add-on differs from real build.'
    $taskGuideStream = $taskZip.GetEntry('NR-Nexus-Guide.html').Open()
    $taskGuideMemory = [IO.MemoryStream]::new()
    try { $taskGuideStream.CopyTo($taskGuideMemory); $taskGuideBytes = $taskGuideMemory.ToArray() }
    finally { $taskGuideStream.Dispose(); $taskGuideMemory.Dispose() }
    $taskCommit = & git --no-optional-locks -C $taskRoot rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Cannot identify guide source commit.' }
    $taskGuideChecks = & (Join-Path $PSScriptRoot 'run-offline-guide-tests.ps1') -GuideBytes $taskGuideBytes -SourceCommit $taskCommit -OutputDirectory (Join-Path $taskOutput 'offline-guide')
    foreach ($taskDocument in @('LICENSE', 'THIRD_PARTY_NOTICES.md')) {
        $taskReader = [IO.StreamReader]::new($taskZip.GetEntry($taskDocument).Open())
        try { $taskText = $taskReader.ReadToEnd() } finally { $taskReader.Dispose() }
        Assert-Test ($taskText -ceq [IO.File]::ReadAllText((Join-Path $taskRoot $taskDocument))) "Document changed: $taskDocument"
    }
    $taskCommit = & git --no-optional-locks -C $taskRoot rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Cannot identify README source commit.' }
    Assert-Test ((Read-ZipText 'VERSION.txt') -ceq "Version: $($taskVersion.Version)`nTag: $($taskVersion.Tag)`nSource: $taskCommit`n") 'Package source identity mismatch.'
    $taskMapping = @{'README.md'='README.md'; 'docs/USER_GUIDE.md'='USER_GUIDE.md';
        'LICENSE'='LICENSE'; 'THIRD_PARTY_NOTICES.md'='THIRD_PARTY_NOTICES.md'}
    foreach ($taskImage in $taskImageNames) {
        $taskMapping["docs/images/ui/$taskImage.webp"] = "images/ui/$taskImage.webp"
        $taskStream = $taskZip.GetEntry("images/ui/$taskImage.webp").Open()
        $taskMemory = [IO.MemoryStream]::new()
        try { $taskStream.CopyTo($taskMemory); $taskImageBytes = $taskMemory.ToArray() }
        finally { $taskStream.Dispose(); $taskMemory.Dispose() }
        Assert-Test ([Convert]::ToBase64String($taskImageBytes) -ceq [Convert]::ToBase64String(
            [IO.File]::ReadAllBytes((Join-Path $taskRoot "docs/images/ui/$taskImage.webp")))) "Image source mismatch: $taskImage"
    }
    foreach ($taskDocument in @('README.md', 'USER_GUIDE.md')) {
        $taskPackedText = Read-ZipText $taskDocument
        Assert-Test ($taskPackedText -notmatch 'img\.shields\.io/|github-badges:') "Online badges leaked to packaged document: $taskDocument"
        foreach ($taskImageLink in [regex]::Matches($taskPackedText, '!\[[^\]]*\]\(([^)]+)\)')) {
            $taskTarget = $taskImageLink.Groups[1].Value
            if ($taskTarget -match '^(?:[a-zA-Z][a-zA-Z0-9+.-]*:|//)' -or $taskTarget.StartsWith('#')) { continue }
            Assert-Test ($taskNames -contains $taskTarget) "Document image is not packaged: $taskTarget"
        }
    }
    $taskSourceDocuments = @{}
    $taskPackedDocuments = @{}
    foreach ($taskSourceDocument in @('README.md', 'docs/USER_GUIDE.md', 'LICENSE', 'THIRD_PARTY_NOTICES.md')) {
        $taskSourceDocuments[$taskSourceDocument] = [IO.File]::ReadAllText(
            (Join-Path $taskRoot $taskSourceDocument), [Text.UTF8Encoding]::new($false, $true))
        $taskPackedDocuments[$taskMapping[$taskSourceDocument]] = Read-ZipText $taskMapping[$taskSourceDocument]
    }
    # The comparison guide stays online; validate its source anchors before packaging links to it.
    $taskSourceDocuments['docs/GAME_COMPARISONS.md'] = [IO.File]::ReadAllText(
        (Join-Path $taskRoot 'docs/GAME_COMPARISONS.md'), [Text.UTF8Encoding]::new($false, $true))
    foreach ($taskSourceDocument in @('README.md', 'docs/USER_GUIDE.md')) {
        $taskSourceText = $taskSourceDocuments[$taskSourceDocument]
        $taskPackedText = $taskPackedDocuments[$taskMapping[$taskSourceDocument]]
        Assert-Test (-not [string]::IsNullOrWhiteSpace($taskPackedText)) "Empty document: $taskSourceDocument"
        Assert-Test ($taskSourceText -match '[\u4e00-\u9fff]' -and $taskPackedText -match '[\u4e00-\u9fff]') "Chinese UTF-8 content missing: $taskSourceDocument"
        $taskSourceLinks = @([regex]::Matches($taskSourceText, '\]\(([^\s)]+)\)'))
        $taskPackageLinks = @([regex]::Matches($taskPackedText, '\]\(([^\s)]+)\)'))
        Assert-Test ($taskSourceLinks.Count -eq $taskPackageLinks.Count) "Link count changed: $taskSourceDocument"
        for ($taskIndex = 0; $taskIndex -lt $taskSourceLinks.Count; $taskIndex++) {
            $taskTarget = $taskSourceLinks[$taskIndex].Groups[1].Value
            $taskExpectedTarget = $taskTarget
            if (-not ($taskTarget.StartsWith('#') -or $taskTarget -match '^(?:[a-zA-Z][a-zA-Z0-9+.-]*:|//)')) {
                $taskParts = $taskTarget -split '#', 2
                $taskPath = [IO.Path]::GetRelativePath($taskRoot, [IO.Path]::GetFullPath(
                    (Join-Path (Split-Path (Join-Path $taskRoot $taskSourceDocument) -Parent) $taskParts[0]))) -replace '\\', '/'
                $taskExpectedTarget = if ($taskMapping.ContainsKey($taskPath)) { $taskMapping[$taskPath] }
                    else { "https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/blob/$taskCommit/$taskPath" }
                if ($taskParts.Count -eq 2) { $taskExpectedTarget += '#' + $taskParts[1] }
            }
            Assert-Test ($taskPackageLinks[$taskIndex].Groups[1].Value -ceq $taskExpectedTarget) "Wrong packaged link: $taskTarget"
        }
        if ($taskSourceDocument -ceq 'README.md') {
            $taskSourceText = [regex]::Replace($taskSourceText, '(?ms)^<!-- github-badges:start -->\r?\n.*?^<!-- github-badges:end -->\r?\n(?:\r?\n)?', '')
            $taskSourceText = $taskSourceText.Replace('<h1 align="center"><img src="docs/images/logo.svg" alt="NR-Nexus" width="680"></h1>', "# NR Nexus`n`n**DLSS Neural Rendering Add-on for ReShade**")
            Assert-Test ($taskPackedText.StartsWith('# NR Nexus') -and $taskPackedText.Contains('**DLSS Neural Rendering Add-on for ReShade**') -and -not $taskPackedText.Contains('docs/images/logo.svg')) 'Packaged README logo text fallback missing.'
        }
        # 除链接目标和已审查的 Logo 文字替代外，文档正文保持一致。
        $taskLinkPattern = '(?<=\]\()[^\s)]+(?=\))'
        Assert-Test ([regex]::Replace($taskPackedText, $taskLinkPattern, '<link>') -ceq
            [regex]::Replace($taskSourceText, $taskLinkPattern, '<link>')) "Document source mismatch: $taskSourceDocument"
        Assert-DocumentLinks $taskSourceDocument $taskSourceText $taskSourceDocuments @($taskMapping.Keys) $true
        Assert-DocumentLinks $taskMapping[$taskSourceDocument] $taskPackedText $taskPackedDocuments $taskNames
        # 原问题复现：链接仍有效，但中文章节误用了英文图片，必须拒绝。
        $taskWrongLanguage = $taskSourceText -creplace '-zh\.webp', '.webp'
        $taskRejectedLanguage = $false
        try { Assert-DocumentLinks $taskSourceDocument $taskWrongLanguage $taskSourceDocuments @($taskMapping.Keys) $true }
        catch {
            if ($_.Exception.Message -notmatch 'Image language mismatch') { throw }
            $taskRejectedLanguage = $true
        }
        Assert-Test $taskRejectedLanguage "Mixed-language screenshots were accepted in $taskSourceDocument"
    }
    $taskReader = [IO.StreamReader]::new($taskZip.GetEntry('licenses/nlohmann-json/NOTICE.txt').Open())
    try { $taskJsonNotice = $taskReader.ReadToEnd() } finally { $taskReader.Dispose() }
    foreach ($taskCopyright in @('Niels Lohmann', 'Björn Hoehrmann', 'Florian Loitsch', 'Evan Nemerson', 'The Abseil Authors')) {
        Assert-Test $taskJsonNotice.Contains($taskCopyright) "Missing JSON copyright: $taskCopyright"
    }
    $taskReader = [IO.StreamReader]::new($taskZip.GetEntry('licenses/Streamline/NOTICE.txt').Open())
    try { $taskStreamlineNotice = $taskReader.ReadToEnd() } finally { $taskReader.Dispose() }
    Assert-Test ($taskStreamlineNotice -match 'Copyright \(c\) 2022-2023 NVIDIA CORPORATION') 'Streamline header copyright lost.'
} finally { $taskZip.Dispose() }
$taskArchiveHash = (Get-FileHash -LiteralPath $taskResult.ArchivePath).Hash.ToLowerInvariant()
$taskChecksumText = [IO.File]::ReadAllText($taskResult.ChecksumPath)
Assert-Test ($taskChecksumText -ceq "$taskArchiveHash  $([IO.Path]::GetFileName($taskResult.ArchivePath))`n") 'SHA256 sidecar mismatch.'
$taskPassed++

$taskNegative = $taskArguments.Clone()
$taskNegative.Remove('NvidiaVfgWheelPath')
Assert-PackageRejected $taskNegative 'Refusing to overwrite'
Assert-Test ((Get-FileHash -LiteralPath $taskResult.ArchivePath).Hash.ToLowerInvariant() -ceq $taskArchiveHash) 'Existing ZIP changed.'
Assert-Test ([IO.File]::ReadAllText($taskResult.ChecksumPath) -ceq $taskChecksumText) 'Existing checksum changed.'
$taskNegative.OutputDirectory = Join-Path $taskOutput 'rejected'
$taskNegative.ExpectedTag = 'v999.0.0-package-mismatch'
Assert-PackageRejected $taskNegative 'Tag must equal'
$taskNegative.ExpectedTag = $taskVersion.Tag
$taskNegative.BinaryPath = Join-Path $taskOutput 'missing.addon64'
Assert-PackageRejected $taskNegative 'PathNotFound'
$taskNegative.BinaryPath = $taskBinary
$taskNegative.HostRoot = Join-Path $taskOutput 'missing-host'
Assert-PackageRejected $taskNegative 'PathNotFound'
$taskNegative.HostRoot = $taskHost
$taskNegative.ReShadePackageDirectory = Join-Path $taskOutput 'missing-reshade'
Assert-PackageRejected $taskNegative 'Missing the source-built ReShade package'
$taskNegative.ReShadePackageDirectory = $ReShadePackageDirectory

$taskNoTensor = $taskNegative.Clone()
$taskNoTensor.XeFgTensorDirectory = Join-Path $taskOutput 'missing-xefg-tensor'
Assert-PackageRejected $taskNoTensor 'Missing or mismatched XeFG tensor module'
$taskWrongStreamlineDirectory = Join-Path $taskOutput 'wrong-xefg-streamline'
[void][IO.Directory]::CreateDirectory($taskWrongStreamlineDirectory)
[IO.File]::WriteAllText((Join-Path $taskWrongStreamlineDirectory 'sl.interposer.dll'), 'Not the pinned production DLL.')
$taskWrongStreamline = $taskNegative.Clone()
$taskWrongStreamline.XeFgStreamlineDirectory = $taskWrongStreamlineDirectory
Assert-PackageRejected $taskWrongStreamline 'Streamline input differs from the lock'

$taskFakePath = Join-Path $taskOutput 'fake.addon64'
[IO.File]::WriteAllText($taskFakePath, 'This is not a plugin.')
$taskVfgNegative = $taskNegative.Clone()
$taskVfgNegative.NvidiaVfgWheelPath = $taskFakePath
Assert-PackageRejected $taskVfgNegative 'NVIDIA VFG wheel SHA-256 does not match'
$taskNegative.BinaryPath = $taskFakePath
Assert-PackageRejected $taskNegative 'not a PE DLL'

$taskBytes = [IO.File]::ReadAllBytes($taskBinary)
$taskPeOffset = [BitConverter]::ToInt32($taskBytes, 0x3c)
$taskX86Bytes = [byte[]]$taskBytes.Clone()
[BitConverter]::GetBytes([uint16]0x14c).CopyTo($taskX86Bytes, $taskPeOffset + 4)
$taskX86Path = Join-Path $taskOutput 'wrong-machine.addon64'
[IO.File]::WriteAllBytes($taskX86Path, $taskX86Bytes)
$taskNegative.BinaryPath = $taskX86Path
Assert-PackageRejected $taskNegative 'requires an AMD64'

# VS_FIXEDFILEINFO 的 Debug 标志模拟误传 Debug 构建，不需另编译或加载 DLL。
$taskDebugBytes = [byte[]]$taskBytes.Clone()
$taskVersionOffsets = @(for ($taskOffset = 0; $taskOffset -le $taskDebugBytes.Length - 52; $taskOffset += 4) {
    if ([BitConverter]::ToUInt32($taskDebugBytes, $taskOffset) -eq [uint32]::Parse('FEEF04BD', [Globalization.NumberStyles]::HexNumber) -and
        [BitConverter]::ToUInt32($taskDebugBytes, $taskOffset + 4) -eq 0x10000) { $taskOffset }
})
Assert-Test ($taskVersionOffsets.Count -eq 1) 'Expected one VS_FIXEDFILEINFO for Debug fixture.'
[BitConverter]::GetBytes([uint32]0x3f).CopyTo($taskDebugBytes, $taskVersionOffsets[0] + 24)
[BitConverter]::GetBytes([uint32]1).CopyTo($taskDebugBytes, $taskVersionOffsets[0] + 28)
$taskDebugPath = Join-Path $taskOutput 'debug.addon64'
[IO.File]::WriteAllBytes($taskDebugPath, $taskDebugBytes)
$taskNegative.BinaryPath = $taskDebugPath
Assert-PackageRejected $taskNegative 'Debug binaries cannot'
Assert-Test (-not (Test-Path -LiteralPath $taskNegative.OutputDirectory)) 'Rejected inputs left package output.'

# A valid add-on without its companion, or with a mismatched vendor DLL,
# must not produce a seemingly complete player package.
$taskTemporalFixture = Join-Path $taskOutput 'temporal-candidate'
[void][IO.Directory]::CreateDirectory($taskTemporalFixture)
$taskTemporalBinary = Join-Path $taskTemporalFixture 'renodx-dlss5.addon64'
Copy-Item -LiteralPath $taskBinary -Destination $taskTemporalBinary
$taskNegative.BinaryPath = $taskTemporalBinary
Assert-PackageRejected $taskNegative 'Missing temporal companion'
$taskFixtureCompanion = Join-Path $taskTemporalFixture $taskCompanionName
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskFixtureCompanion))
Copy-Item -LiteralPath $taskCompanionPath -Destination $taskFixtureCompanion
$taskFirstTemporalInput = $taskTemporalLock.redistributables[0]
Assert-Test ($taskFirstTemporalInput.package -ceq 'NR-Nexus/nvngx_dlss.dll') 'Expected a private DLSS SR input.'
[IO.File]::WriteAllText((Join-Path $taskTemporalFixture 'nvngx_dlss.dll'), 'Game-owned SR must not be packaged.')
Assert-PackageRejected $taskNegative 'Missing temporal candidate input: NR-Nexus/nvngx_dlss.dll'
$taskWrongRuntime = Join-Path $taskTemporalFixture $taskFirstTemporalInput.package
[void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskWrongRuntime))
[IO.File]::WriteAllText($taskWrongRuntime, 'Not the pinned runtime.')
Assert-PackageRejected $taskNegative 'Temporal candidate input differs'
$taskNegative.BinaryPath = $taskBinary

# 复制最小源码夹具以验证文档门禁；不删除或改写生产指南。
$taskFixture = Join-Path $taskOutput 'missing-guide-source'
foreach ($taskDirectory in @('tools', 'host', 'docs')) {
    [IO.Directory]::CreateDirectory((Join-Path $taskFixture $taskDirectory)) | Out-Null
}
foreach ($taskFile in @('tools/package.ps1', 'tools/offline-readme.ps1', 'tools/check-version.ps1', 'host/lock.json', 'host/temporal-lock.json',
    'version.h', 'brand.h', 'LICENSE', 'THIRD_PARTY_NOTICES.md', 'README.md')) {
    Copy-Item -LiteralPath (Join-Path $taskRoot $taskFile) -Destination (Join-Path $taskFixture $taskFile)
}
foreach ($taskTemporalLicense in $taskTemporalLock.licenses) {
    $taskLicenseTarget = Join-Path $taskFixture $taskTemporalLicense.source
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($taskLicenseTarget))
    Copy-Item -LiteralPath (Join-Path $taskRoot $taskTemporalLicense.source) -Destination $taskLicenseTarget
}
[IO.File]::WriteAllText((Join-Path $taskFixture 'dlssnr.hpp'), '#include "version.h"' + "`n" + 'constexpr char kAddonVersion[] = "v" NR_NEXUS_VERSION;')
$taskOriginalPackage = $taskPackage
try {
    $taskPackage = Join-Path $taskFixture 'tools/package.ps1'
    $taskNegative.BinaryPath = $taskBinary
    Assert-PackageRejected $taskNegative 'Missing package input: docs/USER_GUIDE.md'
    foreach ($taskEmptyGuide in @('', " `r`n`t")) {
        [IO.File]::WriteAllText((Join-Path $taskFixture 'docs/USER_GUIDE.md'), $taskEmptyGuide)
        Assert-PackageRejected $taskNegative 'Empty package input: docs/USER_GUIDE.md'
    }
    Assert-Test (-not (Test-Path -LiteralPath $taskNegative.OutputDirectory)) 'Missing/empty guide left package output.'
} finally { $taskPackage = $taskOriginalPackage }

Complete-TestOutput $taskOutput
[pscustomobject]@{ TestsPassed = $taskPassed; GuideTestsPassed = $taskGuideChecks.TestsPassed; ArchivePath = $taskResult.ArchivePath; OutputDirectory = $taskOutput }
