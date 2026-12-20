using System;
using System.IO;
using System.Collections.Generic;
using System.Linq;

namespace NexusSetup
{
    public sealed class GameMode
    {
        public string Exe, Api, Label;
        public override string ToString() { return Label; }
    }

    // Only game launch entries are resolved here. The rendering host is selected by ReShade,
    // never by scanning for DLL names or executable imports in a third-party application.
    public static class GameSelection
    {
        public static List<GameMode> Choices(GameEntry game)
        {
            var result = new List<GameMode>();
            if (game == null || !Directory.Exists(game.Root)) return result;
            Action<string,string,string> add = (file, api, label) => {
                if (String.IsNullOrWhiteSpace(file)) return;
                string root, path;
                try {
                    root = Path.GetFullPath(game.Root).TrimEnd(Path.DirectorySeparatorChar) + Path.DirectorySeparatorChar;
                    path = Path.GetFullPath(Path.IsPathRooted(file) ? file : Path.Combine(root, file));
                } catch (ArgumentException) { return; } catch (NotSupportedException) { return; }
                if (!path.StartsWith(root, StringComparison.OrdinalIgnoreCase) ||
                    !path.EndsWith(".exe", StringComparison.OrdinalIgnoreCase) || !File.Exists(path)) return;
                string mode = String.Equals(api, "Vulkan", StringComparison.OrdinalIgnoreCase) ? "Vulkan" :
                    String.Equals(api, "DX", StringComparison.OrdinalIgnoreCase) ? "DX" : null;
                foreach (string candidate in mode == null ? new [] {"DX", "Vulkan"} : new [] {mode}) {
                    if (result.Any(m => m.Api == candidate && String.Equals(m.Exe,path,StringComparison.OrdinalIgnoreCase))) continue;
                    string name = String.IsNullOrWhiteSpace(label) ? Path.GetFileName(path) : label;
                    result.Add(new GameMode {Exe=path, Api=candidate, Label=name+" · "+(candidate=="DX"?(game.Store=="Steam" && game.Id=="1086940"?"DirectX 11":"DirectX 11/12"):"Vulkan")});
                }
            };

            // These store/product IDs and launch executables also drive the repository's
            // protected real-game tests. They distinguish game modes, not installation paths.
            if (game.Store == "Steam") {
                switch (game.Id) {
                case "1086940":
                    add(@"bin\bg3.exe", "Vulkan", "Baldur’s Gate 3");
                    add(@"bin\bg3_dx11.exe", "DX", "Baldur’s Gate 3"); break;
                case "1332010": add(@"Hk_project\Binaries\Win64\Stray-Win64-Shipping.exe", "DX", "Stray"); break;
                case "1611430": add(@"TBC\Binaries\Win64\TBC-Win64-Shipping.exe", "DX", game.Name); break;
                case "1729740": add(@"Luto\Binaries\Win64\Luto-Win64-Shipping.exe","DX",game.Name); break;
                case "637650": add("ffxv_s.exe","DX",game.Name); break;
                case "1446780": add("MonsterHunterRise.exe","DX",game.Name); break;
                case "1030840": add("mafiadefinitiveedition.exe","DX",game.Name); break;
                case "1326470": add("SonsOfTheForest.exe","DX",game.Name); break;
                case "1543030": add(@"Pal7\Binaries\Win64\Pal7-Win64-Shipping.exe","DX",game.Name); break;
                }
            }
            if (result.Count == 0 && game.Launches != null)
                foreach (var launch in game.Launches) add(launch.Exe, launch.Mode, launch.Label);
            return result;
        }
    }
}
