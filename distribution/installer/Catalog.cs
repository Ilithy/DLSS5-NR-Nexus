using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security;
using System.Text;
using System.Text.RegularExpressions;
using System.Web.Script.Serialization;
using System.Xml;
using System.Xml.Linq;
using Microsoft.Win32;

namespace NexusSetup
{
    public sealed class StoreLaunchChoice
    {
        public string Label { get; set; }
        // A storefront display filename, never a path or launch argument.
        public string Executable { get; set; }
        public string Type { get; set; }
        public string OperatingSystems { get; set; }
        public string Architecture { get; set; }
        public bool HasExecutableDeclaration { get; set; }
    }

    public sealed class LaunchEntry
    {
        // Relative storefront metadata for display; never a file operation target.
        public string Exe { get; set; }
        public string Label { get; set; }
        public string Mode { get; set; }
    }

    public sealed class GameEntry
    {
        public string Name { get; set; }
        public string Store { get; set; }
        public string Root { get; set; }
        public string Id { get; set; }
        public List<LaunchEntry> Launches { get; set; }
        public GameEntry() { Launches = new List<LaunchEntry>(); }
        public override string ToString() { return Name + " (" + Store + ")"; }
    }

    // The catalog is inventory only: no executable search, launch commands, changes to
    // game files or automatic selection of an executable. The official installer or
    // a player's explicit selection establishes the actual installation target.
    public static class Catalog
    {
        private const int MaxRecords = 4096;
        private const int MaxRecordBytes = 4 * 1024 * 1024;

        public static List<GameEntry> ListGames()
        {
            var result = new List<GameEntry>();
            foreach (string root in RegistryInstallValues(@"Software\Valve\Steam", "SteamPath", "InstallPath"))
                result.AddRange(ReadSteam(root));
            string programFiles = Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData);
            if (!String.IsNullOrEmpty(programFiles))
                result.AddRange(ReadEpic(Path.Combine(programFiles, @"Epic\EpicGamesLauncher\Data\Manifests")));
            result.AddRange(ReadStoreRegistry(@"Software\GOG.com\Games", "GOG", "gameName", "path", null));
            result.AddRange(ReadStoreRegistry(@"Software\Microsoft\Windows\CurrentVersion\Uninstall", "Epic", "DisplayName", "InstallLocation", "EpicGames-"));
            foreach (var drive in AvailableFixedDrives())
            {
                string marker = Path.Combine(drive.RootDirectory.FullName, ".GamingRoot");
                string xboxRoot = ReadGamingRoot(marker);
                if (xboxRoot != null) result.AddRange(ReadXbox(xboxRoot));
            }
            return Distinct(result);
        }

        // Called only for the selected Steam game. Returns platform labels, never paths.
        public static List<string> DescribeSteamLaunchOptions(GameEntry game)
        {
            return ReadSteamLaunchChoices(game).Select(choice => choice.Label).ToList();
        }

        public static List<StoreLaunchChoice> ReadSteamLaunchChoices(GameEntry game)
        {
            uint id;
            if (game == null || game.Store != "Steam" || !UInt32.TryParse(game.Id, out id))
                return new List<StoreLaunchChoice>();
            foreach (string root in RegistryInstallValues(@"Software\Valve\Steam", "SteamPath", "InstallPath"))
            {
                var labels = CatalogSteamLabels.Read(root, id);
                if (labels.Count > 0) return labels;
            }
            return new List<StoreLaunchChoice>();
        }

        private static List<GameEntry> Distinct(IEnumerable<GameEntry> entries)
        {
            return entries.GroupBy(e => e.Store + "|" + e.Root, StringComparer.OrdinalIgnoreCase)
                .Select(g => g.First()).OrderBy(e => e.Name, StringComparer.CurrentCultureIgnoreCase).ToList();
        }

        private static string ExistingLocalFolder(string value)
        {
            if (String.IsNullOrWhiteSpace(value)) return null;
            try {
                string path = Path.GetFullPath(value.Replace('/', '\\')).TrimEnd('\\');
                if (path.Length < 3 || path[1] != ':' || path[2] != '\\'
                    || !Path.IsPathRooted(value) || path.Substring(2).Contains(":")) return null;
                return Directory.Exists(path) ? path : null;
            } catch (ArgumentException) { return null; }
              catch (IOException) { return null; }
              catch (NotSupportedException) { return null; }
              catch (SecurityException) { return null; }
        }

        private static GameEntry Entry(string store, string id, string name, string root)
        {
            root = ExistingLocalFolder(root);
            if (root == null || String.IsNullOrWhiteSpace(name)) return null;
            return new GameEntry { Store = store, Id = id ?? "", Name = name.Trim(), Root = root };
        }

        public static GameEntry FromFolder(string selectedFolder)
        {
            string root = ExistingLocalFolder(selectedFolder);
            return root == null ? null : Entry("Manual", "", Path.GetFileName(root), root);
        }

        private static string ReadText(string file)
        {
            try {
                var info = new FileInfo(file);
                if (!info.Exists || info.Length > MaxRecordBytes ||
                    (info.Attributes & FileAttributes.ReparsePoint) != 0) return null;
                return File.ReadAllText(file);
            } catch (IOException) { return null; }
              catch (UnauthorizedAccessException) { return null; }
              catch (SecurityException) { return null; }
        }

        private static string[] Entries(string directory, string pattern, bool dirs = false)
        {
            if (!Directory.Exists(directory)) return new string[0];
            try {
                var dir = new DirectoryInfo(directory);
                if ((dir.Attributes & FileAttributes.ReparsePoint) != 0) return new string[0];
                return (dirs ? Directory.EnumerateDirectories(directory, pattern) :
                    Directory.EnumerateFiles(directory, pattern)).Take(MaxRecords).ToArray();
            } catch (IOException) { return new string[0]; }
              catch (UnauthorizedAccessException) { return new string[0]; }
              catch (SecurityException) { return new string[0]; }
        }

        private sealed class VdfNode
        {
            public string Value;
            public Dictionary<string, VdfNode> Children = new Dictionary<string, VdfNode>(StringComparer.OrdinalIgnoreCase);
            public VdfNode Get(string key) { VdfNode child; return Children.TryGetValue(key, out child) ? child : null; }
            public string Text(string key) { var node = Get(key); return node == null ? null : node.Value; }
        }

        private static VdfNode ParseVdf(string text)
        {
            if (text == null) return null;
            var tokens = Regex.Matches(text, "\\s+|//[^\\r\\n]*|\"(?:\\\\.|[^\"\\\\])*\"|[{}]", RegexOptions.CultureInvariant);
            int offset = 0;
            var stack = new Stack<VdfNode>();
            var root = new VdfNode();
            stack.Push(root);
            string key = null;
            foreach (Match token in tokens)
            {
                if (token.Index != offset) return null;
                offset += token.Length;
                string value = token.Value;
                if (Char.IsWhiteSpace(value[0]) || value.StartsWith("//", StringComparison.Ordinal)) continue;
                if (value == "}") {
                    if (key != null || stack.Count == 1) return null;
                    stack.Pop(); continue;
                }
                if (value == "{") {
                    if (key == null || stack.Count >= 32) return null;
                    var child = new VdfNode();
                    stack.Peek().Children[key] = child;
                    key = null;
                    stack.Push(child); continue;
                }
                value = value.Substring(1, value.Length - 2).Replace("\\\\", "\\").Replace("\\\"", "\"");
                if (key == null) key = value;
                else { stack.Peek().Children[key] = new VdfNode { Value = value }; key = null; }
            }
            return stack.Count == 1 && key == null && offset == text.Length ? root : null;
        }

        private static string ChildFolder(string parent, string leaf)
        {
            if (String.IsNullOrWhiteSpace(leaf) || leaf == "." || leaf == ".." ||
                leaf.IndexOfAny(new[] { '\\', '/', ':' }) >= 0) return null;
            return ExistingLocalFolder(Path.Combine(parent, leaf));
        }

        public static List<GameEntry> ReadSteam(string steamRoot)
        {
            var records = new List<GameEntry>();
            steamRoot = ExistingLocalFolder(steamRoot);
            if (steamRoot == null) return records;
            var roots = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { steamRoot };
            var vdf = ParseVdf(ReadText(Path.Combine(steamRoot, @"steamapps\libraryfolders.vdf")));
            var folders = vdf == null ? null : vdf.Get("libraryfolders");
            if (folders != null)
                foreach (var pair in folders.Children) {
                    int number;
                    if (!Int32.TryParse(pair.Key, out number)) continue;
                    string library = ExistingLocalFolder(pair.Value.Text("path") ?? pair.Value.Value);
                    if (library != null) roots.Add(library);
                }
            foreach (string root in roots.Take(128))
                foreach (string manifest in Entries(Path.Combine(root, "steamapps"), "appmanifest_*.acf"))
                {
                    var data = ParseVdf(ReadText(manifest));
                    var app = data == null ? null : data.Get("AppState");
                    if (app == null) continue;
                    string id = app.Text("appid");
                    uint number;
                    if (!UInt32.TryParse(id, out number) || Path.GetFileName(manifest) != "appmanifest_" + id + ".acf") continue;
                    uint flags;
                    if (!UInt32.TryParse(app.Text("StateFlags"), out flags) || (flags & 4) == 0) continue;
                    string folder = ChildFolder(Path.Combine(root, @"steamapps\common"), app.Text("installdir"));
                    var game = Entry("Steam", id, app.Text("name"), folder);
                    if (game != null) records.Add(game);
                }
            var requestedIds = new HashSet<uint>(records.Select(game => UInt32.Parse(game.Id)));
            var types = CatalogSteamTypes.ReadInstalledTypes(steamRoot, requestedIds);
            return Distinct(records.Where(game => {
                uint type;
                return !types.TryGetValue(UInt32.Parse(game.Id), out type) || !CatalogSteamTypes.IsExplicitNonGame(type);
            }));
        }

        // Show a store's own relative filename as a hint only. It is not an
        // installation target and must not be passed to an automated write action.
        private static void AddLaunchHint(GameEntry game, string declared, string label)
        {
            if (String.IsNullOrWhiteSpace(declared)) return;
            try {
                string relative = declared.Replace('/', '\\');
                if (Path.IsPathRooted(relative) || relative.IndexOf(':') >= 0 ||
                    !String.Equals(Path.GetExtension(relative), ".exe", StringComparison.OrdinalIgnoreCase) ||
                    relative.Split('\\').Any(p => String.IsNullOrWhiteSpace(p) || p == "." || p == ".."))
                    return;
                string full = Path.GetFullPath(Path.Combine(game.Root, relative));
                if (!full.StartsWith(game.Root + "\\", StringComparison.OrdinalIgnoreCase) || !File.Exists(full))
                    return;
                for (string part = full; !String.Equals(part, game.Root, StringComparison.OrdinalIgnoreCase);
                    part = Path.GetDirectoryName(part)) {
                    if (part == null || (File.GetAttributes(part) & FileAttributes.ReparsePoint) != 0) return;
                }
                if (!game.Launches.Any(e => String.Equals(e.Exe, relative, StringComparison.OrdinalIgnoreCase)))
                    game.Launches.Add(new LaunchEntry { Exe = relative, Label = label, Mode = "" });
            } catch (ArgumentException) { } catch (IOException) { }
              catch (UnauthorizedAccessException) { } catch (SecurityException) { }
              catch (NotSupportedException) { }
        }

        private static string Field(IDictionary<string,object> data, string name)
        {
            object value;
            return data.TryGetValue(name, out value) ? value as string : null;
        }
        public static List<GameEntry> ReadEpic(string manifestDirectory)
        {
            var records = new List<GameEntry>();
            var serializer = new JavaScriptSerializer { MaxJsonLength = MaxRecordBytes, RecursionLimit = 40 };
            foreach (string manifest in Entries(manifestDirectory, "*.item"))
            {
                string text = ReadText(manifest);
                if (text == null) continue;
                try {
                    var data = serializer.DeserializeObject(text) as IDictionary<string,object>;
                    if (data == null) continue;
                    object incomplete;
                    if (data.TryGetValue("bIsIncompleteInstall", out incomplete) && incomplete is bool && (bool)incomplete) continue;
                    string app = Field(data, "AppName");
                    string main = Field(data, "MainGameAppName");
                    if (!String.IsNullOrWhiteSpace(main) && !String.Equals(main, app, StringComparison.OrdinalIgnoreCase)) continue;
                    var game = Entry("Epic", app, Field(data, "DisplayName"), Field(data, "InstallLocation"));
                    if (game != null) {
                        AddLaunchHint(game, Field(data, "LaunchExecutable"), "Epic launch record");
                        records.Add(game);
                    }
                } catch (ArgumentException) { }
                  catch (InvalidOperationException) { }
            }
            return Distinct(records);
        }

        private static IEnumerable<RegistryKey> RegistryRoots(string name)
        {
            var result = new List<RegistryKey>();
            foreach (var hive in new[] { RegistryHive.CurrentUser, RegistryHive.LocalMachine })
                foreach (var view in new[] { RegistryView.Registry64, RegistryView.Registry32 })
                    try {
                        using (var baseKey = RegistryKey.OpenBaseKey(hive, view)) {
                            var key = baseKey.OpenSubKey(name, false);
                            if (key != null) result.Add(key);
                        }
                    } catch (UnauthorizedAccessException) { }
                      catch (SecurityException) { }
                      catch (IOException) { }
            return result;
        }

        private static IEnumerable<string> RegistryInstallValues(string key, params string[] names)
        {
            var result = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var item in RegistryRoots(key))
                using (item) foreach (string name in names)
                    try {
                        string value = ExistingLocalFolder(item.GetValue(name) as string);
                        if (value != null) result.Add(value);
                    } catch (IOException) { } catch (SecurityException) { } catch (UnauthorizedAccessException) { }
            return result;
        }

        private static List<GameEntry> ReadStoreRegistry(string key, string store, string nameValue, string dirValue, string prefix)
        {
            var result = new List<GameEntry>();
            foreach (var parent in RegistryRoots(key))
                using (parent) {
                    try {
                        foreach (string id in parent.GetSubKeyNames().Take(MaxRecords))
                        {
                            if (prefix != null && !id.StartsWith(prefix, StringComparison.OrdinalIgnoreCase)) continue;
                            try {
                                using (var item = parent.OpenSubKey(id, false)) {
                                    if (item == null) continue;
                                    var game = Entry(store, id, item.GetValue(nameValue) as string, item.GetValue(dirValue) as string);
                                    if (game != null) result.Add(game);
                                }
                            } catch (IOException) { } catch (SecurityException) { } catch (UnauthorizedAccessException) { }
                        }
                    } catch (IOException) { } catch (SecurityException) { } catch (UnauthorizedAccessException) { }
                }
            return Distinct(result);
        }

        private static IEnumerable<DriveInfo> AvailableFixedDrives()
        {
            try { return DriveInfo.GetDrives().Where(d => d.DriveType == DriveType.Fixed && d.IsReady).ToArray(); }
            catch (IOException) { return new DriveInfo[0]; }
            catch (UnauthorizedAccessException) { return new DriveInfo[0]; }
            catch (SecurityException) { return new DriveInfo[0]; }
        }

        // Gaming Services uses this small root marker. Read a declared root only;
        // never fall back to enumerating arbitrary drives or protected WindowsApps.
        private static string ReadGamingRoot(string marker)
        {
            try {
                var file = new FileInfo(marker);
                if (!file.Exists || file.Length < 10 || file.Length > 2048 ||
                    (file.Attributes & FileAttributes.ReparsePoint) != 0) return null;
                byte[] bytes = File.ReadAllBytes(marker);
                if (Encoding.ASCII.GetString(bytes, 0, 4) != "RGBX") return null;
                string relative = Encoding.Unicode.GetString(bytes, 8, bytes.Length - 8).TrimEnd('\0').TrimStart('\\','/');
                if (String.IsNullOrWhiteSpace(relative) || Path.IsPathRooted(relative) ||
                    relative.IndexOf(':') >= 0 || relative.Split('\\','/').Any(p => p == "." || p == "..")) return null;
                return ExistingLocalFolder(Path.Combine(file.DirectoryName, relative));
            } catch (IOException) { return null; }
              catch (ArgumentException) { return null; }
              catch (SecurityException) { return null; }
              catch (UnauthorizedAccessException) { return null; }
        }

        public static List<GameEntry> ReadXbox(string gamingRoot)
        {
            var result = new List<GameEntry>();
            foreach (string outer in Entries(gamingRoot, "*", true))
            {
                string content = Path.Combine(outer, "Content");
                // Game identity is found only in the documented package metadata.
                // No enumeration under Content, no PE reads or launch target guessing.
                string metadata = ReadText(Path.Combine(content, "MicrosoftGame.config"));
                if (metadata == null) continue;
                try {
                    using (var reader = XmlReader.Create(new StringReader(metadata), new XmlReaderSettings {
                        DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null, MaxCharactersInDocument = MaxRecordBytes })) {
                        var xml = XDocument.Load(reader);
                        if (xml.Root == null || xml.Root.Name.LocalName != "Game") continue;
                        var id = xml.Root.Elements().FirstOrDefault(x => x.Name.LocalName == "Identity");
                        var shell = xml.Root.Elements().FirstOrDefault(x => x.Name.LocalName == "ShellVisuals");
                        string name = shell == null ? null : (string)shell.Attribute("DefaultDisplayName");
                        string package = id == null ? null : (string)id.Attribute("Name");
                        if (String.IsNullOrWhiteSpace(package)) continue;
                        if (String.IsNullOrWhiteSpace(name) || name.StartsWith("ms-resource:", StringComparison.OrdinalIgnoreCase))
                            name = Path.GetFileName(outer);
                        var game = Entry("Xbox", package, name, content);
                        if (game != null) {
                            foreach (var list in xml.Root.Elements().Where(e => e.Name.LocalName == "ExecutableList"))
                                foreach (var item in list.Elements().Where(e => e.Name.LocalName == "Executable"))
                                    AddLaunchHint(game, (string)item.Attribute("Name"), "Xbox launch record");
                            // Add-on packages such as DLC can have game identity
                            // metadata without an independently launchable game.
                            if (game.Launches.Count > 0) result.Add(game);
                        }
                    }
                } catch (XmlException) { }
            }
            return Distinct(result);
        }
    }
}
