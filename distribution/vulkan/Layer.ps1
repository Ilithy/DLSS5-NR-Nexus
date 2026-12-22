# Read-only ReShade host identity check. Never loads or modifies the DLL.
Set-StrictMode -Version Latest

function Test-NexusReShadeHost {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][AllowEmptyString()][string]$HostDll,
        [string]$PackageVulkan = $PSScriptRoot
    )

    $result = [ordered]@{
        Path = $HostDll
        Status = 'Missing'
        Compatible = $false
        Sha256 = $null
        FileVersion = $null
        Reason = 'Select an existing full add-on ReShade x64 host using the official ReShade setup.'
    }
    if ([string]::IsNullOrWhiteSpace($HostDll) -or -not [IO.File]::Exists($HostDll)) {
        return [pscustomobject]$result
    }
    try {
        $result.Path = [IO.Path]::GetFullPath($HostDll)
        $file = Get-Item -LiteralPath $result.Path -ErrorAction Stop
        $result.FileVersion = $file.VersionInfo.FileVersion
        $result.Sha256 = (Get-FileHash -LiteralPath $result.Path -Algorithm SHA256 -ErrorAction Stop).Hash
        $known = @{
            # Official full add-on 6.9.1, from the published setup payload.
            'DF86E94E6ED75C8CC19866A33064CA6467E6122F8BCDB595F8D234241540852B' = '6.9.1 official full add-on x64'
            # Official full add-on 6.9.0.2243 x64, extracted from the published Setup and verified in-game.
            '3077D9683D2A567DC86C2D936D817B6E9CB7BDD31F060EB8223F6ABD6ADDC75B' = '6.9.0.2243 official full add-on x64'
            # Official full add-on 6.8.0, verified against the published setup payload.
            '0CEE63F9C9F13F3AC909C5B4903F4DBB4B719A7AB3B4F13B0DEAF83C814B94F7' = '6.8.0 official full add-on x64'
            # This exact unofficial build registered the Nexus add-on on Vulkan via API 18.
            '32AD9A1DD5D01F1ACF3A9BC98DE1A8402565F06AA91984593ADFF0D9C14AD9D5' = '6.8.0.2 unofficial x64; Nexus API 18 registration verified in-game'
            # Nexus source-built 6.9.1 release artifact, independently checked.
            '3853727A644B6DE5AE96B4FA5AB5CC4FD05418357A9370B6D54EC59285B6EF4A' = '6.9.1 Nexus full add-on x64'
        }
        if ($known.ContainsKey($result.Sha256)) {
            $result.Status = 'KnownCompatible'
            $result.Compatible = $true
            $result.Reason = $known[$result.Sha256]
        } else {
            # A receipt identifies matching package bytes; it does not independently
            # authenticate a package. Do not promote unverified bytes to KnownCompatible.
            $packageRoot = Split-Path -Parent $PackageVulkan
            $receiptPath = Join-Path $packageRoot 'licenses/ReShade/SOURCE.json'
            $packageDll = Join-Path $packageRoot 'dxgi.dll'
            if ([IO.File]::Exists($receiptPath) -and [IO.File]::Exists($packageDll)) {
                try {
                    $receipt = Get-Content -LiteralPath $receiptPath -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
                    if ($receipt.schema -ceq 'nr-nexus-reshade-source/1' -and
                        $receipt.repository -ceq 'https://github.com/crosire/reshade' -and
                        $receipt.sourceTag -ceq 'v6.9.1' -and
                        $receipt.sourceRevision -ceq '564c6c1b0c5fe5861ce3adc3ce8573ef9ecd492a' -and
                        $receipt.dll -ceq 'dxgi.dll' -and $receipt.architecture -ceq 'x64' -and
                        $receipt.fullAddonLevel -eq 2 -and
                        $receipt.dllSha256 -match '^[A-Fa-f0-9]{64}$' -and
                        $receipt.dllBytes -eq $file.Length -and
                        $receipt.fileVersion -eq $result.FileVersion -and
                        $receipt.dllSha256 -eq $result.Sha256 -and
                        (Get-FileHash -LiteralPath $packageDll -Algorithm SHA256 -ErrorAction Stop).Hash -eq $result.Sha256) {
                        $result.Status = 'PackageConsistent'
                        $result.Reason = 'Host matches the source-built DLL and receipt in the selected package.'
                        return [pscustomobject]$result
                    }
                } catch {
                    # A malformed receipt supplies no compatibility evidence.
                }
            }
            $result.Status = 'Unknown'
            $result.Reason = 'Unrecognized host binary; use the official ReShade setup to verify or repair it. Existing files were not altered.'
        }
    } catch {
        $result.Status = 'Unreadable'
        $result.Reason = 'Existing host could not be inspected. Existing files were not altered.'
    }
    return [pscustomobject]$result
}
