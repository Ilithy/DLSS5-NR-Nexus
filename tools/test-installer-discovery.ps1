# Focused, offline checks. All generated fixtures are inert header-only files under D:.
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$temp = [IO.Path]::GetFullPath((Join-Path $root 'tmp/game-installer-1221/discovery/tests'))
if (![IO.Path]::IsPathRooted($temp) -or $temp.Substring(0,2) -ine 'D:' -or !$temp.StartsWith("$root\tmp\")) {
    throw 'Test output must be under the project D: tmp directory.'
}
New-Item -ItemType Directory -Path $temp -Force | Out-Null
$env:TEMP = $env:TMP = $env:TMPDIR = $temp
$source = Join-Path $root 'distribution/installer/Discovery.cs'
$table = Join-Path $root 'distribution/installer/data/Compatibility.ini'
$compiled = Join-Path $temp 'Discovery-test.dll'
$csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
& $csc /nologo /target:library "/out:$compiled" $source
if ($LASTEXITCODE -ne 0) { throw 'Discovery compile failed' }
[Reflection.Assembly]::LoadFrom($compiled) | Out-Null
# Synthetic metadata only, no sections, no code, no runnable entry point.
function New-PeMetadata([string]$Name,[uint16]$Machine,[uint16]$Magic) {
    $path = Join-Path $temp $Name
    $buffer = New-Object byte[] 256
    [BitConverter]::GetBytes([uint16]0x5a4d).CopyTo($buffer,0)
    [BitConverter]::GetBytes([int]64).CopyTo($buffer,60)
    [BitConverter]::GetBytes([uint32]0x4550).CopyTo($buffer,64)
    [BitConverter]::GetBytes($Machine).CopyTo($buffer,68)
    [BitConverter]::GetBytes([uint16]112).CopyTo($buffer,84)
    [BitConverter]::GetBytes([uint16]2).CopyTo($buffer,86)
    [BitConverter]::GetBytes($Magic).CopyTo($buffer,88)
    [IO.File]::WriteAllBytes($path,$buffer)
    return $path
}
function Assert-Status([string]$Path,[string]$Data,[string]$Expected) {
    $r=[NexusSetup.Discovery]::InspectSelectedExecutable($Path,$Data)
    if ($r.Status -ne $Expected) { throw "Unexpected status: $($r.Status), expected $Expected" }
}
$x64=New-PeMetadata 'synthetic64.exe' 0x8664 0x20b
$x86=New-PeMetadata 'synthetic32.exe' 0x14c 0x10b
$banned=New-PeMetadata 'CS2.exe' 0x8664 0x20b
$bad=Join-Path $temp 'bad.exe'
[IO.File]::WriteAllText($bad,'not an executable')
$altered=Join-Path $temp 'altered.ini'
[IO.File]::WriteAllText($altered,'[cs2.exe]')
Assert-Status $x64 $table 'Checked'
Assert-Status $x86 $table 'UnsupportedArchitecture'
Assert-Status $banned $table 'Banned'
Assert-Status $bad $table 'Invalid'
Assert-Status $x64 $altered 'Unverified'
Assert-Status (Join-Path $temp 'missing.exe') $table 'Invalid'
Write-Output 'Discovery metadata tests: 6 passed.'
