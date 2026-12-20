[CmdletBinding()]
param(
    [string]$SourceRoot = (Split-Path $PSScriptRoot -Parent),
    [string]$OutputDirectory = (Join-Path (Split-Path $PSScriptRoot -Parent) ('tmp/tests/driver-game-settings-' + [guid]::NewGuid().ToString('N'))),
    [string]$VcVars64,
    [switch]$NativeWrite
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'test-support.ps1')
$OutputDirectory = Initialize-TestOutput $OutputDirectory
Initialize-TestBuild $VcVars64
$source = Join-Path $SourceRoot 'tests/driver_game_settings_tests.cpp'
$executable = Join-Path $OutputDirectory ("driver-game-settings-" + [guid]::NewGuid().ToString("N") + ".exe")
$object = Join-Path $OutputDirectory 'tests.obj'
$arguments = @('/nologo', '/std:c++20', '/EHsc', '/W4', '/O2', '/MT', '/utf-8',
    '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN', $source, "/Fo$object", "/Fe$executable")
Register-TestCompilerOutput -Directory $OutputDirectory -ObjectPath $object -ExecutablePath $executable
& cl.exe @arguments *> (Join-Path $OutputDirectory 'compile.log')
if ($LASTEXITCODE -ne 0) { throw "Driver settings test build failed: $OutputDirectory/compile.log" }
if ($NativeWrite) {
    Invoke-TestProcess $executable $OutputDirectory 'driver-settings' @('native-write')
} else {
    Invoke-TestProcess $executable $OutputDirectory 'driver-settings'
}
Complete-TestOutput $OutputDirectory -Outcome Passed
