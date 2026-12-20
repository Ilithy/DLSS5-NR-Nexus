# Read-only installed version regression using real, project-controlled add-on PE inputs.
param(
    [Parameter(Mandatory)][string]$OlderAddonPath,
    [Parameter(Mandatory)][string]$NewerAddonPath,
    [Parameter(Mandatory)][string]$OlderVersion,
    [Parameter(Mandatory)][string]$NewerVersion
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $repo 'tests/test-support.ps1')
$older = (Resolve-Path -LiteralPath $OlderAddonPath).Path
$newer = (Resolve-Path -LiteralPath $NewerAddonPath).Path
$root = Resolve-NexusProjectPath -Root $repo -Path ('tmp/game-installer-1221/engine/versions-' + [guid]::NewGuid().ToString('N'))
if ($root -notlike 'D:\*' -or (Test-Path -LiteralPath $root)) { throw 'Expected a fresh D: output.' }
$priorTemp = @($env:TEMP,$env:TMP,$env:TMPDIR)
$root = Initialize-TestOutput $root
$env:TEMP = $env:TMP = $env:TMPDIR = $root
$outcome = 'Failed'
function Make-Fixture([string]$Name,[string]$Addon,[string]$Text) {
    $dir = Join-Path $root "fixtures/$Name"
    [void][IO.Directory]::CreateDirectory((Join-Path $dir 'NR-Nexus'))
    if ($Addon) {
        [void](Add-TestReadOnlyInputLink -Directory $root -Source $Addon -Destination (Join-Path $dir 'renodx-dlss5.addon64'))
    }
    if ($Text) {
        $path = Join-Path $dir 'NR-Nexus/VERSION.txt'
        [IO.File]::WriteAllText($path,$Text)
        Register-TestDisposable -Directory $root -Path $path -Kind 'synthetic-version-metadata'
    }
    return $dir
}
function Fixture-Hashes {
    return @(Get-ChildItem -LiteralPath (Join-Path $root 'fixtures') -File -Recurse |
        Sort-Object FullName | ForEach-Object { "$($_.FullName)=$((Get-FileHash -LiteralPath $_.FullName).Hash)" }) -join "`n"
}
try {
    $oldText = "Version: $OlderVersion`nTag: v$OlderVersion`nSource: synthetic`n"
    $newText = "Version: $NewerVersion`nTag: v$NewerVersion`nSource: synthetic`n"
    $null = Make-Fixture 'old' $older $oldText
    $null = Make-Fixture 'new' $newer $newText
    $null = Make-Fixture 'mismatch' $older $newText
    $null = Make-Fixture 'missing-text' $older ''
    $null = Make-Fixture 'missing-addon' '' $oldText
    $bad = Make-Fixture 'invalid-pe' '' $oldText
    [IO.File]::WriteAllText((Join-Path $bad 'renodx-dlss5.addon64'),'not a PE')
    $null = Make-Fixture 'duplicate-text' $older ($oldText + "Version: $OlderVersion`n")
    $null = Make-Fixture 'invalid-text' $older "Tag: v$OlderVersion`n"
    $before = Fixture-Hashes
    $harness = Join-Path $root 'Harness.cs'
    $binary = Join-Path $root 'InstalledVersionTests.exe'
    $test = @"
using System;
using System.Collections.Generic;
using System.IO;
using NexusSetup;
class Harness {
    static int checks;
    static void Check(bool ok, string name) { if (!ok) throw new Exception(name); Console.WriteLine("PASS " + name); checks++; }
    static IDictionary<string,object> Row(string exe,string mode,string addon) {
        return new Dictionary<string,object>{{"exe",exe},{"mode",mode},{"addonDir",addon}};
    }
    public static void Main(string[] args) {
        string root=args[0],old=args[1],current=args[2];
        string exe=Path.Combine(root,"offline.exe");
        Func<string,string> folder = name=>Path.Combine(root,name);
        var rows=new [] {
            Row(exe,"DX",folder("old")),
            Row(Path.Combine(root,"new.exe"),"Vulkan",folder("new")),
            Row(exe,"Vulkan",folder("old")),
            Row(exe,"DX",folder("mismatch")),
            Row(exe,"DX",folder("missing-text")),
            Row(exe,"DX",folder("missing-addon")),
            Row(exe,"DX",folder("invalid-pe")),
            Row(exe,"DX",folder("duplicate-text")),
            Row(exe,"DX",folder("invalid-text")),
            Row(exe,"DX","relative"),
            Row(exe,"DX","")
        };
        var result=InstalledVersions.Read(rows);
        Check(result.Count==rows.Length,"one result per registration");
        Check(result[0].Version==old && result[0].Exe==exe && result[0].Mode=="DX" && result[0].AddonDir==folder("old"),"exact older release, offline game and preserved ledger keys");
        Check(result[1].Version==current,"exact newer release");
        Check(result[2].Version==old && result[2].Mode=="Vulkan","same directory across existing modes");
        Check(result[3].Version=="" && result[3].Reason.Contains("disagree"),"mismatched PE/text rejected");
        Check(result[4].Version=="" && result[4].Reason.Contains("VERSION.txt"),"missing text");
        Check(result[5].Version=="" && result[5].Reason.Contains("add-on file"),"missing add-on");
        Check(result[6].Version=="" && result[6].Reason.Length>0,"invalid PE");
        Check(result[7].Version=="" && result[7].Reason.Contains("more than one"),"duplicate version entries");
        Check(result[8].Version=="" && result[8].Reason.Contains("no valid"),"invalid version text");
        Check(result[9].Version=="" && result[9].Reason.Length>0 && result[10].Version=="" && result[10].Reason.Length>0,"no guessing absent or relative ledger destination");
        Check(InstalledVersions.Read(null).Count==0,"empty registration list");
        Console.WriteLine("PASS all " + checks + " checks");
    }
}
"@
    [IO.File]::WriteAllText($harness,$test)
    $csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    & $csc /nologo /target:exe /platform:x64 "/out:$binary" (Join-Path $repo 'distribution/installer/InstalledVersions.cs') $harness
    if ($LASTEXITCODE -ne 0) { throw 'Installed version test compile failed' }
    $output = & $binary (Join-Path $root 'fixtures') $OlderVersion $NewerVersion
    $output | Write-Host
    if ($LASTEXITCODE -ne 0 -or (Fixture-Hashes) -cne $before) { throw 'Installed version test failed or modified fixture bytes' }
    @{status='Passed';output=@($output);olderSha256=(Get-FileHash -LiteralPath $older).Hash;newerSha256=(Get-FileHash -LiteralPath $newer).Hash;sourceSha256=(Get-FileHash (Join-Path $repo 'distribution/installer/InstalledVersions.cs')).Hash} |
        ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $root 'results.json') -Encoding utf8
    $outcome = 'Passed'
    Write-Host "Receipt: $root/results.json"
} finally {
    foreach ($file in Get-ChildItem -LiteralPath $root -File -Recurse | Where-Object Name -notin 'artifact-lifecycle.json','results.json') {
        Register-TestDisposable -Directory $root -Path $file.FullName -Kind 'synthetic-version-fixture'
    }
    Complete-TestOutput $root -Outcome $outcome
    $env:TEMP,$env:TMP,$env:TMPDIR = $priorTemp
}
