using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;

namespace NexusSetup
{
    public sealed class ExecutableInspection
    {
        public string Path { get; internal set; }
        public bool IsX64 { get; internal set; }
        public bool IsBanned { get; internal set; }
        public bool CompatibilityChecked { get; internal set; }
        public string Status { get; internal set; }
        public string Reason { get; internal set; }
    }

    // This is a static inspection of one file explicitly selected by the player.
    // It does not launch, load, modify or discover executables.
    public static class Discovery
    {
        private const string CompatibilityHash =
            "19FE5B9761AA10286E3B11A55F155A65E1534A075CD995084204762F68212DF3";

        public static ExecutableInspection InspectSelectedExecutable(string path, string compatibilityPath = null)
        {
            var result = new ExecutableInspection { Path = path, Status = "Invalid", Reason = "Select an existing game EXE." };
            try
            {
                if (String.IsNullOrWhiteSpace(path) || !Path.IsPathRooted(path))
                    return result;
                result.Path = Path.GetFullPath(path);
                if (!String.Equals(Path.GetExtension(result.Path), ".exe", StringComparison.OrdinalIgnoreCase) ||
                    !File.Exists(result.Path))
                    return result;

                // Only the filename facts from the pinned upstream ban table are consulted.
                var banned = ReadBanTable(compatibilityPath);
                result.CompatibilityChecked = banned != null;
                result.IsBanned = banned != null && banned.Contains(Path.GetFileName(result.Path));
                if (result.IsBanned)
                {
                    result.Status = "Banned";
                    result.Reason = "ReShade upstream explicitly marks this executable as unsupported for installation (Banned=1).";
                    return result;
                }

                using (var reader = new BinaryReader(File.Open(result.Path, FileMode.Open, FileAccess.Read, FileShare.Read)))
                {
                    var stream = reader.BaseStream;
                    if (stream.Length < 64 || reader.ReadUInt16() != 0x5a4d)
                    {
                        result.Reason = "Invalid Windows executable header.";
                        return result;
                    }
                    stream.Position = 60;
                    int peOffset = reader.ReadInt32();
                    if (peOffset < 64 || peOffset > stream.Length - 26)
                    {
                        result.Reason = "Invalid PE header offset.";
                        return result;
                    }
                    stream.Position = peOffset;
                    if (reader.ReadUInt32() != 0x4550)
                    {
                        result.Reason = "Invalid PE signature.";
                        return result;
                    }
                    ushort machine = reader.ReadUInt16();
                    stream.Position = peOffset + 20;
                    ushort optionalSize = reader.ReadUInt16();
                    ushort characteristics = reader.ReadUInt16();
                    if (optionalSize < 2 || peOffset + 24L + optionalSize > stream.Length ||
                        (characteristics & 0x0002) == 0 || (characteristics & 0x2000) != 0)
                    {
                        result.Reason = "Invalid executable characteristics or optional header.";
                        return result;
                    }
                    result.IsX64 = machine == 0x8664 && reader.ReadUInt16() == 0x20b;
                }
                if (!result.IsX64)
                {
                    result.Status = "UnsupportedArchitecture";
                    result.Reason = "Only AMD64 Windows executables are supported.";
                    return result;
                }
                result.Status = result.CompatibilityChecked ? "Checked" : "Unverified";
                result.Reason = result.CompatibilityChecked
                    ? "AMD64 executable; no explicit ban in the pinned upstream table. Actual graphics mode and runtime compatibility are not established."
                    : "AMD64 executable; the pinned compatibility table could not be verified.";
            }
            catch (ArgumentException) { }
            catch (IOException) { result.Reason = "Cannot inspect the selected executable."; }
            catch (UnauthorizedAccessException) { result.Reason = "The selected executable is not readable."; }
            catch (NotSupportedException) { }
            return result;
        }

        private static HashSet<string> ReadBanTable(string compatibilityPath)
        {
            try
            {
                if (String.IsNullOrEmpty(compatibilityPath))
                    compatibilityPath = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "Installer", "Compatibility.ini");
                byte[] bytes = System.Text.Encoding.UTF8.GetBytes(File.ReadAllText(compatibilityPath).Replace("\r\n", "\n"));
                using (var sha = SHA256.Create())
                    if (!String.Equals(BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-", ""), CompatibilityHash, StringComparison.OrdinalIgnoreCase))
                        return null;
                var entries = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                string section = null;
                using (var reader = new StreamReader(new MemoryStream(bytes)))
                {
                    string line;
                    while ((line = reader.ReadLine()) != null)
                    {
                        line = line.Trim();
                        if (line.StartsWith("[", StringComparison.Ordinal) && line.EndsWith("]", StringComparison.Ordinal))
                            section = line.Substring(1, line.Length - 2);
                        else if (line == "Banned=1" && section != null)
                            entries.Add(section);
                    }
                }
                return entries;
            }
            catch (IOException) { return null; }
            catch (UnauthorizedAccessException) { return null; }
            catch (ArgumentException) { return null; }
        }
    }
}
