using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Security;
using System.Text.RegularExpressions;

namespace NexusSetup
{
    public sealed class InstalledVersion
    {
        public string Exe = "", Mode = "", AddonDir = "", Version = "", Reason = "";
    }

    public static class InstalledVersions
    {
        private static string Value(IDictionary<string, object> row, string key)
        {
            object value;
            return row != null && row.TryGetValue(key, out value) ? value as string ?? "" : "";
        }

        public static List<InstalledVersion> Read(IEnumerable<IDictionary<string, object>> ledger)
        {
            var result = new List<InstalledVersion>();
            if (ledger == null) return result;
            foreach (var row in ledger)
            {
                var item = new InstalledVersion {
                    Exe = Value(row, "exe"),
                    Mode = Value(row, "mode"),
                    AddonDir = Value(row, "addonDir")
                };
                ReadVersion(item);
                result.Add(item);
            }
            return result;
        }

        private static void ReadVersion(InstalledVersion item)
        {
            try
            {
                // The transaction ledger stores absolute local directories. Do
                // not fall back to the executable, current directory or package.
                if (String.IsNullOrWhiteSpace(item.AddonDir) ||
                    !Regex.IsMatch(item.AddonDir, @"^[A-Za-z]:[\\/]"))
                {
                    item.Reason = "No valid registered add-on directory.";
                    return;
                }

                string directory = Path.GetFullPath(item.AddonDir);
                string addon = Path.Combine(directory, "renodx-dlss5.addon64");
                string versionFile = Path.Combine(directory, @"NR-Nexus\VERSION.txt");
                if (!File.Exists(addon))
                {
                    item.Reason = "Registered add-on file is missing or inaccessible.";
                    return;
                }
                if (!File.Exists(versionFile))
                {
                    item.Reason = "Registered NR-Nexus/VERSION.txt is missing or inaccessible.";
                    return;
                }

                // FileVersionInfo reads version resources; it does not execute
                // the add-on or start the game.
                var pe = FileVersionInfo.GetVersionInfo(addon);
                string textVersion = null;
                foreach (string line in File.ReadLines(versionFile))
                {
                    if (!line.StartsWith("Version:", StringComparison.Ordinal)) continue;
                    if (textVersion != null)
                    {
                        item.Reason = "NR-Nexus/VERSION.txt contains more than one Version entry.";
                        return;
                    }
                    textVersion = line.Substring("Version:".Length).Trim();
                }

                if (String.IsNullOrEmpty(pe.FileVersion) || String.IsNullOrEmpty(pe.ProductVersion))
                {
                    item.Reason = "The installed add-on has no complete PE version information.";
                    return;
                }
                if (String.IsNullOrEmpty(textVersion) ||
                    !Regex.IsMatch(textVersion, @"^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$"))
                {
                    item.Reason = "NR-Nexus/VERSION.txt has no valid Version entry.";
                    return;
                }
                if (!String.Equals(pe.FileVersion, textVersion, StringComparison.Ordinal) ||
                    !String.Equals(pe.ProductVersion, textVersion, StringComparison.Ordinal))
                {
                    item.Reason = "The installed add-on PE version and NR-Nexus/VERSION.txt disagree.";
                    return;
                }

                item.Version = textVersion;
            }
            catch (IOException ex) { item.Reason = ex.Message; }
            catch (UnauthorizedAccessException ex) { item.Reason = ex.Message; }
            catch (ArgumentException ex) { item.Reason = ex.Message; }
            catch (NotSupportedException ex) { item.Reason = ex.Message; }
            catch (SecurityException ex) { item.Reason = ex.Message; }
            catch (Win32Exception ex) { item.Reason = ex.Message; }
        }
    }
}
