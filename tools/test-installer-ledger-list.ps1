# Read-only verification of the actual Manager List invocation and version-page error display.
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $repo 'tests/test-support.ps1')
$root = Resolve-NexusProjectPath -Root $repo -Path ('tmp/game-installer-1221/engine/list-' + [guid]::NewGuid().ToString('N'))
if ($root -notlike 'D:\*' -or (Test-Path -LiteralPath $root)) { throw 'Expected a fresh D: output.' }
$priorTemp = @($env:TEMP,$env:TMP,$env:TMPDIR)
$root = Initialize-TestOutput $root
$env:TEMP = $env:TMP = $env:TMPDIR = $root
$outcome = 'Failed'
function Ledger([string]$Name,[string]$Body) {
    $dir=Join-Path $root "$Name/state"
    [void][IO.Directory]::CreateDirectory($dir)
    [IO.File]::WriteAllText((Join-Path $dir 'ledger.json'),$Body)
}
function Ledger-State {
    return @(Get-ChildItem -LiteralPath $root -Directory | Where-Object Name -in 'empty','damaged','wrong-schema','missing' |
        ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Recurse -Force } |
        Sort-Object FullName | ForEach-Object {
            if ($_.PSIsContainer) { $_.FullName } else { "$($_.FullName)=$((Get-FileHash -LiteralPath $_.FullName).Hash)" }
        }) -join "`n"
}
try {
    $source=Join-Path $repo 'distribution/vulkan'
    foreach($name in 'Manage.ps1','GameFiles.ps1','FindLayer.ps1','Layer.ps1') {
        [void](Add-TestReadOnlyInputLink -Directory $root -Source (Join-Path $source $name) -Destination (Join-Path $root "Vulkan/$name") -SharedFixtureRoot $source)
    }
    Ledger empty '{"schema":1,"lastTransaction":"","games":[],"files":[],"dirs":[]}'
    Ledger damaged '{"schema":1,"games":['
    Ledger wrong-schema '{"schema":7,"games":[]}'
    $before=Ledger-State
    $harness=Join-Path $root 'Harness.cs'
    $binary=Join-Path $root 'LedgerListTests.exe'
    $test=@"
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using NexusSetup;
[assembly:AssemblyVersion("1.8.0.0")]
[assembly:AssemblyProduct("NR Nexus Manager")]
namespace NexusSetup {
    // Unused discovery types: the fixture exercises only the real GameManager
    // List method and actual VersionWindow callback without enumerating stores.
    public sealed class GameMode { public string Api, Exe; }
    public sealed class GameEntry { public string Root, Name; }
}
class Harness {
    static int checks;
    static void Check(bool ok,string name) { if(!ok)throw new Exception(name); Console.WriteLine("PASS "+name); checks++; }
    static string Failure(Action action) {
        try { action(); } catch(InvalidOperationException ex) { return ex.Message; }
        throw new Exception("Expected a ledger failure.");
    }
    static void CheckVersionWindow(GameManager manager,string expected,bool failure) {
        using(var view=new VersionWindow(manager.ListGames,new List<GameEntry>())) {
            var field=BindingFlags.Instance|BindingFlags.NonPublic;
            var state=(Label)typeof(VersionWindow).GetField("state",field).GetValue(view);
            var browse=(Button)typeof(VersionWindow).GetField("browse",field).GetValue(view);
            typeof(Form).GetMethod("OnShown",field).Invoke(view,new object[]{EventArgs.Empty});
            var watch=Stopwatch.StartNew();
            while(!browse.Enabled && watch.ElapsedMilliseconds<10000) {
                Application.DoEvents(); Thread.Sleep(20);
            }
            Application.DoEvents();
            Check(browse.Enabled && state.Text.Contains(expected) &&
                  (failure ? state.Text.Contains("manual comparison is available") && !state.Text.Contains("No registered installs")
                           : state.Text.Contains("No registered installs")), "version page "+(failure?"preserves engine reason and manual path":"reports genuine empty ledger"));
        }
    }
    [STAThread] static void Main(string[] args) {
        Thread.CurrentThread.CurrentUICulture=CultureInfo.GetCultureInfo("en-US");
        string root=args[0];
        var empty=new GameManager(Path.Combine(root,"empty"));
        Check(empty.ListGames().Count==0,"legitimate empty ledger");
        var missing=new GameManager(Path.Combine(root,"missing"));
        Check(missing.ListGames().Count==0&&!Directory.Exists(Path.Combine(root,"missing")),"missing ledger remains absent");
        var damaged=new GameManager(Path.Combine(root,"damaged"));
        var raw=damaged.Invoke("List",null,null);
        Check(raw.Str("status")=="Conflict" && raw.Str("reason").Length>0,"actual damaged-ledger response");
        string damagedReason=Failure(()=>damaged.ListGames());
        Check(damagedReason==raw.Str("reason"),"damaged ledger reason survives manager read");
        var schema=new GameManager(Path.Combine(root,"wrong-schema"));
        var schemaRaw=schema.Invoke("List",null,null);
        Check(schemaRaw.Str("status")=="Conflict" && Failure(()=>schema.ListGames())==schemaRaw.Str("reason"),"unsupported schema reason survives manager read");
        var records=new Dictionary<string,object>{{"status","Ready"},{"games",new object[]{new Dictionary<string,object>{{"exe","fixture.exe"}}}}};
        Check(GameManager.ParseListGames(records).Single().Str("exe")=="fixture.exe","valid List rows preserved");
        CheckVersionWindow(damaged,damagedReason,true);
        CheckVersionWindow(empty,"No registered installs",false);
        Console.WriteLine("PASS all "+checks+" checks");
    }
}
"@
    [IO.File]::WriteAllText($harness,$test)
    $csc=Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    $sources=@('GameManager.cs','VersionWindow.cs','InstalledVersions.cs' | ForEach-Object { Join-Path $repo "distribution/installer/$_" })
    & $csc /nologo /target:exe /platform:x64 "/out:$binary" /r:System.Web.Extensions.dll /r:System.Windows.Forms.dll /r:System.Drawing.dll @sources $harness
    if ($LASTEXITCODE -ne 0) { throw 'Ledger list harness compile failed.' }
    $output = & $binary $root
    $output | Write-Host
    if ($LASTEXITCODE -ne 0 -or (Ledger-State) -cne $before -or (Test-Path -LiteralPath (Join-Path $root 'missing'))) {
        throw 'Ledger read test failed or altered the isolated records.'
    }
    @{status='Passed';output=@($output);sourceSha256=(Get-FileHash (Join-Path $repo 'distribution/installer/GameManager.cs')).Hash} |
        ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $root 'results.json') -Encoding utf8
    Write-Host "Receipt: $root/results.json"
    $outcome='Passed'
} finally {
    foreach($file in Get-ChildItem -LiteralPath $root -File -Recurse | Where-Object Name -notin 'results.json','artifact-lifecycle.json') {
        Register-TestDisposable -Directory $root -Path $file.FullName -Kind 'synthetic-ledger-fixture'
    }
    Complete-TestOutput $root -Outcome $outcome
    $env:TEMP,$env:TMP,$env:TMPDIR=$priorTemp
}
