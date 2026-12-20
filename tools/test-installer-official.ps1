[CmdletBinding()]
param([Parameter(Mandatory)][string]$OfficialExe)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$inputFile = (Resolve-Path -LiteralPath $OfficialExe).Path
if (-not $repo.StartsWith('D:\', [StringComparison]::OrdinalIgnoreCase) -or
    -not $inputFile.StartsWith('D:\', [StringComparison]::OrdinalIgnoreCase)) { throw 'Test inputs and outputs must be on D:.' }
$parent = Join-Path $repo 'tmp/game-installer-1221/official'
$dir = Join-Path $parent ('verification-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $dir -Force
$dir = (Resolve-Path -LiteralPath $dir).Path
if (-not $dir.StartsWith($parent.Replace('/','\') + '\', [StringComparison]::OrdinalIgnoreCase) -or
    (Get-Item -LiteralPath $dir).LinkType) { throw 'Unexpected test output directory.' }
$previous = @($env:TEMP,$env:TMP,$env:TMPDIR)
$env:TEMP = $env:TMP = $env:TMPDIR = $dir
Push-Location -LiteralPath $repo
try {
    $source = Join-Path $dir 'Main.cs'
    $program = Join-Path $dir 'Inspect.exe'
    $modified = Join-Path $dir 'modified.exe'
    $body = @'
using System;
using System.IO;
using NexusSetup;
static class Test
{
    static void Main(string[] args)
    {
        var known = OfficialSetup.Inspect(args[0]);
        if (!known.HashMatches || known.Sha256 != OfficialSetup.ExpectedSha256)
            throw new Exception("Pinned file did not match.");
        if (known.CanOpen != (known.HashMatches && known.SignatureStatus == "Trusted by Windows Authenticode"))
            throw new Exception("Trust decision mismatch.");
        Console.WriteLine("Original: hash=" + known.Sha256);
        Console.WriteLine("Signer: " + known.Signer);
        Console.WriteLine("Windows trust: " + known.SignatureStatus + "; launch offered=" + known.CanOpen);
        File.Copy(args[0], args[1]);
        using (var stream = File.Open(args[1], FileMode.Append)) stream.WriteByte(42);
        var changed = OfficialSetup.Inspect(args[1]);
        if (changed.HashMatches || changed.CanOpen)
            throw new Exception("Modified download was accepted.");
        Console.WriteLine("Modified file: rejected");
    }
}
'@
    [IO.File]::WriteAllText($source, $body, [Text.UTF8Encoding]::new($false))
    $csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
    & $csc /nologo /langversion:5 /platform:x64 /target:exe /reference:System.Windows.Forms.dll "/out:$program" $source (Join-Path $repo 'distribution/installer/OfficialSetup.cs') (Join-Path $repo 'distribution/installer/Discovery.cs')
    if ($LASTEXITCODE -ne 0) { throw 'Compilation failed.' }
    # Read-only original download; never launch Setup, change any layer or write into a game.
    & $program $inputFile $modified
    if ($LASTEXITCODE -ne 0) { throw 'Verification tests failed.' }
} finally {
    Pop-Location
    $env:TEMP,$env:TMP,$env:TMPDIR = $previous
    foreach ($name in 'Main.cs','Inspect.exe','modified.exe') {
        $path = Join-Path $dir $name
        if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path }
    }
    if ((Get-ChildItem -Force -LiteralPath $dir | Measure-Object).Count -eq 0) {
        Remove-Item -LiteralPath $dir
    }
}
