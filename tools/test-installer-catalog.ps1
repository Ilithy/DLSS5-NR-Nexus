# Synthetic storefront metadata fixtures; no real game/registry writes.
# Run using PowerShell 7: ./tools/test-installer-catalog.ps1
param([switch]$RealInventory)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'project-paths.ps1')
. (Join-Path $repo 'tests/test-support.ps1')
$root = Resolve-NexusProjectPath -Root $repo -Path ('tmp/game-installer-1221/catalog/run-' + [guid]::NewGuid().ToString('N'))
if ($root -notlike 'D:\*' -or (Test-Path -LiteralPath $root)) { throw 'Expected a fresh D: output.' }
$previous = @($env:TEMP, $env:TMP, $env:TMPDIR)
$root = Initialize-TestOutput $root
$env:TEMP = $env:TMP = $env:TMPDIR = $root
$outcome = 'Failed'
try {
    $fixture = Join-Path $root 'fixtures'
    [void][IO.Directory]::CreateDirectory($fixture)
    $harness = Join-Path $root 'Harness.cs'
    $binary = Join-Path $root 'CatalogTests.exe'
    $code = @'
using System;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using NexusSetup;
class Harness {
    static int n;
    static void Check(bool ok, string message) { if (!ok) throw new Exception(message); n++; }
    static void Write(string p,string value) { Directory.CreateDirectory(Path.GetDirectoryName(p)); File.WriteAllText(p,value); }
    static string State(string root) {
        using(var sha=SHA256.Create()) return String.Join("\n",Directory.EnumerateFileSystemEntries(root,"*",SearchOption.AllDirectories).OrderBy(p=>p)
            .Select(p=>File.Exists(p)?p+Convert.ToBase64String(sha.ComputeHash(File.ReadAllBytes(p))):p).ToArray());
    }
    static string App(int id,string name,string dir,int flags) {
        return "\"AppState\" { \"appid\" \""+id+"\" \"name\" \""+name+
            "\" \"StateFlags\" \""+flags+"\" \"installdir\" \""+dir+"\" }";
    }
    static void WriteSteamIndex(string steam) {
        var dir=Path.Combine(steam,@"appcache\appinfo"); Directory.CreateDirectory(dir);
        using(var w=new BinaryWriter(File.Create(Path.Combine(dir,"appinfo_00.vdf")))){
            uint[] ids={1,2,20,21,22}; uint[] types={1,1,2,4,32};
            w.Write(0x0756442au);w.Write(1u);w.Write(0u);w.Write(256u);
            w.Write((uint)ids.Length);w.Write((uint)(ids.Length*57));
            w.Write(new byte[20]);
            for(int i=0;i<ids.Length;i++){
                w.Write(ids[i]);w.Write(0u);w.Write(0u);w.Write(41u);
                w.Write(new byte[37]);w.Write(types[i]);
            }
        }
    }
    static void WriteLabels(string steam) {
        string directory=Path.Combine(steam,@"appcache\appinfo");
        const uint id=99;
        uint shard=id; unchecked { shard^=shard>>16;shard*=0x85ebca6bu;shard^=shard>>13;shard*=0xc2b2ae35u;shard^=shard>>16; }
        shard &= 255;
        string[] keys={"appinfo","config","launch","0","1","description","executable","oslist"};
        byte[] table=System.Text.Encoding.UTF8.GetBytes(String.Join("\0",keys)+"\0");
        byte[] data;
        using(var m=new MemoryStream()) using(var d=new BinaryWriter(m)){
            d.Write(new byte[20]);
            Action<byte,uint> key=(tag,k)=>{d.Write(tag);d.Write(k);};
            Action<uint,string> text=(k,v)=>{key(1,k);d.Write(System.Text.Encoding.UTF8.GetBytes(v+"\0"));};
            key(0,0);key(0,1);key(0,2);key(0,3);
            text(5,"Example Windows mode");text(6,"private/sub/display.exe");text(7,"windows");
            d.Write((byte)8);key(0,4);text(5,"Linux only");text(6,"not-exported");text(7,"linux");
            d.Write((byte)8);d.Write((byte)8);d.Write((byte)8);d.Write((byte)8);d.Write((byte)8);
            data=m.ToArray();
        }
        using(var w=new BinaryWriter(File.Create(Path.Combine(directory,"appinfo_"+shard.ToString("x2")+".vdf")))){
            w.Write(0x0756442au);w.Write(1u);w.Write(shard);w.Write(256u);
            w.Write(1u);w.Write(57u);w.Write((uint)keys.Length);w.Write((uint)table.Length);w.Write((uint)data.Length);
            w.Write(new byte[8]);w.Write(id);w.Write(0u);w.Write((uint)data.Length);w.Write(41u);
            w.Write(new byte[37]);w.Write(1u);w.Write(table);w.Write(data);
        }
    }
    public static void Main(string[] args) {
        var root=args[0]; var steam=Path.Combine(root,"Steam"); var other=Path.Combine(root,"Other Steam");
        var one=Path.Combine(steam,@"steamapps\common\One"); var two=Path.Combine(other,@"steamapps\common\Two");
        Directory.CreateDirectory(one); Directory.CreateDirectory(two);
        Write(Path.Combine(steam,@"steamapps\libraryfolders.vdf"),
            "\"libraryfolders\" { \"1\" { \"path\" \""+other.Replace("\\","\\\\")+"\" } }");
        Write(Path.Combine(steam,@"steamapps\appmanifest_1.acf"),App(1,"Game One","One",4));
        Write(Path.Combine(other,@"steamapps\appmanifest_2.acf"),App(2,"Game Two","Two",4));
        Write(Path.Combine(other,@"steamapps\appmanifest_3.acf"),App(3,"Missing","Missing",4));
        Write(Path.Combine(other,@"steamapps\appmanifest_4.acf"),App(4,"Pending","Two",2));
        Write(Path.Combine(other,@"steamapps\appmanifest_5.acf"),App(5,"Traversal","..",4));
        Write(Path.Combine(steam,@"steamapps\appmanifest_6.acf"),"\"AppState\" { broken");
        foreach(int id in new[]{20,21,22}){
            string folder="NonGame"+id;
            Directory.CreateDirectory(Path.Combine(steam,@"steamapps\common",folder));
            Write(Path.Combine(steam,@"steamapps\appmanifest_"+id+".acf"),App(id,folder,folder,4));
        }
        WriteSteamIndex(steam);
        WriteLabels(steam);
        var epic=Path.Combine(root,"EpicManifest"); var install=Path.Combine(root,"EpicGame"); Directory.CreateDirectory(install);
        var p=install.Replace("\\","\\\\");
        Write(Path.Combine(install,@"Sub\Game.exe"),"inert filename fixture");
        Write(Path.Combine(epic,"game.item"),"{\"AppName\":\"One\",\"MainGameAppName\":\"One\",\"DisplayName\":\"Epic Game\",\"InstallLocation\":\""+p+"\",\"LaunchExecutable\":\"Sub/Game.exe\"}");
        Write(Path.Combine(epic,"dlc.item"),"{\"AppName\":\"DLC\",\"MainGameAppName\":\"One\",\"DisplayName\":\"DLC\",\"InstallLocation\":\""+p+"\"}");
        Write(Path.Combine(epic,"bad.item"),"{ broken");
        Write(Path.Combine(epic,"pending.item"),"{\"AppName\":\"Pending\",\"DisplayName\":\"Pending\",\"bIsIncompleteInstall\":true,\"InstallLocation\":\""+p+"\"}");
        var xbox=Path.Combine(root,"XboxGames");
        Write(Path.Combine(xbox,@"Game Three\Content\Game.exe"),"inert filename fixture");
        Write(Path.Combine(xbox,@"Outside.exe"),"inert filename fixture");
        Write(Path.Combine(xbox,@"Game Three\Content\MicrosoftGame.config"),"<Game><Identity Name=\"Synthetic.Game\"/><ShellVisuals DefaultDisplayName=\"Xbox Game\"/><ExecutableList><Executable Name=\"Game.exe\"/><Executable Name=\"Missing.exe\"/><Executable Name=\"../../Outside.exe\"/></ExecutableList></Game>");
        Write(Path.Combine(xbox,@"Malformed\Content\MicrosoftGame.config"),"<Game>");
        Write(Path.Combine(xbox,@"NoIdentity\Content\MicrosoftGame.config"),"<Game/>");
        Write(Path.Combine(xbox,@"DLC\Content\MicrosoftGame.config"),"<Game><Identity Name=\"Synthetic.DLC\"/><ShellVisuals DefaultDisplayName=\"Xbox DLC\"/></Game>");
        Directory.CreateDirectory(Path.Combine(xbox,@"Unknown\Content"));
        var before=State(root);
        var labels=CatalogSteamLabels.Read(steam,99);
        Check(labels.Count==1 && labels[0].Label=="Example Windows mode" && labels[0].Executable=="display.exe" && labels[0].HasExecutableDeclaration && labels[0].OperatingSystems=="windows","Only selected Windows launch display information, no parent path");
        Check(CatalogSteamLabels.Read(steam,98).Count==0,"Unselected/missing application absent");
        var s=Catalog.ReadSteam(steam);
        Check(s.Count==2,"Steam installed records only");
        Check(s.Any(g=>g.Id=="2" && g.Root==two),"Steam second library");
        Check(s.All(g=>g.Store=="Steam" && g.Launches.Count==0),"Steam inventory only");
        var e=Catalog.ReadEpic(epic);
        Check(e.Count==1 && e[0].Name=="Epic Game" && e[0].Root==install,"Epic valid entry only");
        Check(e[0].Launches.Count==1 && e[0].Launches[0].Exe==@"Sub\Game.exe" && e[0].Launches[0].Mode=="","Epic declared relative hint only");
        var x=Catalog.ReadXbox(xbox);
        Check(x.Count==1 && x[0].Id=="Synthetic.Game" && x[0].Name=="Xbox Game","Xbox game metadata only");
        Check(x[0].Launches.Count==1 && x[0].Launches[0].Exe=="Game.exe" && x[0].Launches[0].Mode=="","Xbox declared relative hint; missing and escaped records rejected");
        Check(Catalog.FromFolder(install).Root==install,"Manual folder");
        Check(Catalog.FromFolder(Path.Combine(root,"missing"))==null,"Missing manual folder");
        Check(before==State(root),"Catalog did not write fixture tree");
        Console.WriteLine("Catalog synthetic checks passed: "+n);
        if(args.Length>1){
            var live=Catalog.ListGames();
            Console.WriteLine("Real game entries: "+live.Count+", Steam: "+live.Count(g=>g.Store=="Steam")+", Xbox: "+live.Count(g=>g.Store=="Xbox"));
            Console.WriteLine("BG3 visible: "+live.Any(g=>g.Store=="Steam" && g.Id=="1086940")+", Stray visible: "+live.Any(g=>g.Store=="Steam" && g.Id=="1332010"));
            var steamGames=live.Where(g=>g.Store=="Steam").ToList();
            var known=new[]{"1086940","1332010","1611430","1729740","637650","1446780","1030840","1326470","1543030"};
            int found=0, named=0, noNamed=0, total=0, multi=0, unknown=0, unknownFound=0;
            foreach(var game in steamGames) {
                var choices=Catalog.ReadSteamLaunchChoices(game);
                bool unlisted=!known.Contains(game.Id);
                if(unlisted) unknown++;
                if(choices.Count>0) {found++; if(unlisted) unknownFound++;}
                if(choices.Count>1) multi++;
                total+=choices.Count;
                named+=choices.Count(c=>!String.IsNullOrWhiteSpace(c.Executable));
                noNamed+=choices.Count(c=>String.IsNullOrWhiteSpace(c.Executable));
                if(game.Id=="1086940" || game.Id=="1332010")
                    Console.WriteLine("Selected "+game.Id+" labels: "+choices.Count+", named: "+choices.Count(c=>!String.IsNullOrWhiteSpace(c.Executable)));
            }
            Console.WriteLine("Steam launch metadata: found="+found+" absent="+(steamGames.Count-found)+" options="+total+" withName="+named+" withoutName="+noNamed+" multiple="+multi+" outsideKnown="+unknownFound+"/"+unknown);
            Console.WriteLine("Known non-games visible: "+live.Count(g=>g.Id=="228980" || g.Id=="1905180" || (g.Store=="Xbox" && (g.Name.IndexOf("Hot Wheels",StringComparison.OrdinalIgnoreCase)>=0 || g.Name.IndexOf("Rally Adventure",StringComparison.OrdinalIgnoreCase)>=0))));
        }
    }
}
'@
    [IO.File]::WriteAllText($harness, $code, [Text.UTF8Encoding]::new($false))
    $csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    & $csc /nologo /target:exe /platform:x64 "/out:$binary" /r:System.Web.Extensions.dll /r:System.Xml.Linq.dll (Join-Path $repo 'distribution/installer/Catalog.cs') (Join-Path $repo 'distribution/installer/CatalogSteamTypes.cs') (Join-Path $repo 'distribution/installer/CatalogSteamLabels.cs') $harness
    if ($LASTEXITCODE -ne 0) { throw 'Catalog compile failed' }
    if ($RealInventory) { & $binary $fixture 'real' } else { & $binary $fixture }
    if ($LASTEXITCODE -ne 0) { throw 'Catalog test failed' }
    $outcome = 'Passed'
} finally {
    foreach ($file in Get-ChildItem -LiteralPath $root -File -Recurse | Where-Object Name -ne 'artifact-lifecycle.json') {
        Register-TestDisposable -Directory $root -Path $file.FullName -Kind 'synthetic-installer-fixture'
    }
    Complete-TestOutput $root -Outcome $outcome
    $env:TEMP, $env:TMP, $env:TMPDIR = $previous
}
