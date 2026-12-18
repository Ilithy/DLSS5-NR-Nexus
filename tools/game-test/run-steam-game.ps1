[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Game,
    [string]$Scene = 'window',
    [string]$SaveName,
    [string]$CandidateDirectory,
    [string]$ExternalAddonPath,
    [string]$ReferenceDirectory,
    [switch]$BridgeCurseFsr2,
    [ValidateSet('auto','controller','keyboard')][string]$InputMode = 'auto',
    [string]$ControllerPath,
    [string[]]$LaunchArgument,
    [string]$CaptureScript,
    [ValidateRange(0,360)][int]$CaptureSeconds = 0,
    [string]$OutputRoot,
    [string]$Python,
    [switch]$Preflight
)
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
. (Join-Path $PSScriptRoot 'resolve-python.ps1')
. (Join-Path $PSScriptRoot 'normal-context.ps1')
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
try {
    $temp = Resolve-NrNexusLauncherTemp $root
    $env:TEMP = $env:TMP = $env:TMPDIR = $temp
    $Python = Resolve-NrNexusPython -RequestedPath $Python -RepositoryRoot $root
    $PSBoundParameters['Python'] = $Python
    $relayed = Invoke-NormalGameTestContext -EntryScript $PSCommandPath -Parameters $PSBoundParameters -Python $Python
    if ($null -ne $relayed) { exit $relayed }

    $arguments = @('-B', (Join-Path $PSScriptRoot 'steam_game.py'), '--game', $Game, '--scene', $Scene)
    if ($SaveName) { $arguments += @('--save-name', $SaveName) }
    if ($OutputRoot) { $arguments += @('--output-root', $OutputRoot) }
    if ($CandidateDirectory) { $arguments += @('--candidate-dir', $CandidateDirectory) }
    if ($ExternalAddonPath) { $arguments += @('--external-addon-path', $ExternalAddonPath) }
    if ($ReferenceDirectory) { $arguments += @('--reference-dir', $ReferenceDirectory) }
    if ($BridgeCurseFsr2) { $arguments += '--bridge-curse-fsr2' }
    $arguments += @('--input-mode', $InputMode)
    if ($ControllerPath) { $arguments += @('--controller-path', $ControllerPath) }
    foreach ($argument in $LaunchArgument) { $arguments += "--launch-arg=$argument" }
    if ($CaptureScript) { $arguments += @('--capture-script', $CaptureScript) }
    if ($CaptureSeconds) { $arguments += @('--capture-seconds', "$CaptureSeconds") }
    if ($Preflight) { $arguments += '--preflight' }
    & $Python @arguments
    exit $LASTEXITCODE
} finally {
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
}
