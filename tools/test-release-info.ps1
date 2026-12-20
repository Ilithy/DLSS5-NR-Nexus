[CmdletBinding()]
param([Parameter(Mandatory)][string]$ReleaseInfo, [switch]$Online)
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path -LiteralPath $ReleaseInfo).Path
foreach ($inputText in 'null', '{}', '[1]', '["1.0.0", 2]', '{broken', 'true') {
    $response = $inputText | & $exe | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0 -or $response.status -cne 'Unavailable') {
        throw "Invalid stdin did not return an unavailable response: $inputText"
    }
}
$response = & $exe '--unexpected' | ConvertFrom-Json
if ($LASTEXITCODE -ne 0 -or $response.status -cne 'Unavailable') { throw 'Command arguments must not be accepted.' }
if ($Online) {
    $response = '["0.0.0","65535.65535.65535","invalid"]' | & $exe | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0) { throw 'Release query helper failed.' }
    if ($response.status -eq 'Unavailable') {
        Write-Warning "Official GET unavailable: $($response.reason)"
        return
    }
    if ($response.status -cne 'Ready' -or $response.version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+' -or
        !$response.page.StartsWith('https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/', [StringComparison]::Ordinal) -or
        $response.comparisons.'0.0.0' -cne 'Update' -or $response.comparisons.'65535.65535.65535' -cne 'Ahead' -or
        $response.comparisons.invalid -cne 'Unknown') { throw 'Release response or comparison contract mismatch.' }
    Write-Host "Official GET passed: $($response.version)"
}
Write-Host 'ReleaseInfo stdin / argument contract passed.'
