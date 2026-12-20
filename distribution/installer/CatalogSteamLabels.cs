using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security;
using System.Text;

namespace NexusSetup
{
    // Selected-game display only. Steam's v42 format is documented by
    // https://github.com/xPaw/SteamAppInfo#shard-files-version-42 .
    // Return platform launch labels, not executable paths or launch arguments.
    internal static class CatalogSteamLabels
    {
        private static uint Shard(uint id)
        {
            unchecked {
                id ^= id >> 16; id *= 0x85ebca6bu; id ^= id >> 13;
                id *= 0xc2b2ae35u; id ^= id >> 16; return id & 255;
            }
        }

        internal static List<StoreLaunchChoice> Read(string steamRoot, uint id)
        {
            uint shard = Shard(id);
            string file = Path.Combine(steamRoot, @"appcache\appinfo", "appinfo_" + shard.ToString("x2") + ".vdf");
            try {
                using (var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                using (var reader = new BinaryReader(stream))
                    return ReadFile(reader, shard, id);
            } catch (IOException) { } catch (UnauthorizedAccessException) { }
              catch (SecurityException) { } catch (ArgumentException) { }
            return new List<StoreLaunchChoice>();
        }

        private static List<StoreLaunchChoice> ReadFile(BinaryReader reader, uint shard, uint wanted)
        {
            Stream s = reader.BaseStream;
            var empty = new List<StoreLaunchChoice>();
            if (s.Length < 44 || reader.ReadUInt32() != 0x0756442a ||
                reader.ReadUInt32() != 1 || reader.ReadUInt32() != shard ||
                reader.ReadUInt32() != 256) return empty;
            uint count = reader.ReadUInt32(), indexSize = reader.ReadUInt32(), strings = reader.ReadUInt32(),
                tableSize = reader.ReadUInt32(), dataSize = reader.ReadUInt32();
            long tableStart = 44L + indexSize, dataStart = tableStart + tableSize;
            if (dataStart + dataSize > s.Length || count > indexSize / 57L ||
                tableSize > 8 * 1024 * 1024 || strings > tableSize) return empty;
            s.Position = 44;
            long entry = 0; uint entrySize = 0;
            for (uint i = 0; i < count; ++i)
            {
                if (tableStart - s.Position < 16) return empty;
                uint id = reader.ReadUInt32(), offset = reader.ReadUInt32(), size = reader.ReadUInt32(),
                    summarySize = reader.ReadUInt32();
                long end = s.Position + summarySize;
                if (summarySize < 41 || end > tableStart) return empty;
                if (id == wanted) {
                    if (entry != 0 || (long)offset + size > dataSize || size <= 20 || size > 4*1024*1024) return empty;
                    entry = dataStart + offset; entrySize = size;
                }
                s.Position = end;
            }
            if (s.Position != tableStart || entry == 0) return empty;
            var keys = new List<string>();
            for (uint i = 0; i < strings; ++i) keys.Add(ReadString(reader, dataStart, true));
            if (s.Position != dataStart) return empty;
            s.Position = entry + 20; // skip binary-data hash
            var labels = new List<StoreLaunchChoice>();
            Walk(reader, entry + entrySize, keys, 0, "", labels);
            return labels;
        }

        private static string ReadString(BinaryReader reader, long end, bool capture)
        {
            var bytes = capture ? new List<byte>() : null;
            while (reader.BaseStream.Position < end) {
                byte b = reader.ReadByte();
                if (b == 0) return capture ? Encoding.UTF8.GetString(bytes.ToArray()) : "";
                if (capture) {
                    if (bytes.Count >= 4096) throw new InvalidDataException("Long display string.");
                    bytes.Add(b);
                }
            }
            throw new EndOfStreamException();
        }
        private static byte Tag(BinaryReader reader, long end)
        {
            if (reader.BaseStream.Position >= end) throw new EndOfStreamException();
            return reader.ReadByte();
        }
        private static string Key(BinaryReader reader, long end, List<string> keys)
        {
            if (end - reader.BaseStream.Position < 4) throw new EndOfStreamException();
            uint id = reader.ReadUInt32();
            if (id >= keys.Count) throw new InvalidDataException("Bad string key.");
            return keys[(int)id];
        }
        private static void Skip(BinaryReader reader, long end, byte tag)
        {
            int size;
            switch (tag) {
                case 1: ReadString(reader, end, false); return;
                case 2: case 3: case 4: case 6: size = 4; break;
                case 7: case 10: size = 8; break;
                default: throw new InvalidDataException("Unknown binary key-value type.");
            }
            if (end - reader.BaseStream.Position < size) throw new EndOfStreamException();
            reader.BaseStream.Position += size;
        }
        private static string DisplayLeaf(string text)
        {
            // Never resolve this value against a filesystem path.
            string[] parts = text.Split('\\','/');
            string leaf = parts[parts.Length - 1];
            if (leaf.Length == 0 || leaf.Length > 128 || leaf.Any(c => Char.IsControl(c) || "<>:\"|?*".IndexOf(c) >= 0) ||
                !leaf.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) return "";
            return leaf;
        }
        private static string Clean(string s) { return new string(s.Where(c => !Char.IsControl(c)).Take(128).ToArray()).Trim(); }
        private static bool Same(string a, string b) { return String.Equals(a, b, StringComparison.OrdinalIgnoreCase); }
        private static void Walk(BinaryReader reader, long end, List<string> keys, int depth, string state, List<StoreLaunchChoice> labels)
        {
            if (depth > 32) throw new InvalidDataException("Unexpected metadata nesting.");
            for (;;) {
                byte type = Tag(reader, end);
                if (type == 8) return;
                string key = Key(reader, end, keys);
                if (type != 0) { Skip(reader, end, type); continue; }
                string next = "";
                if (depth == 0 && Same(key, "appinfo")) next = "appinfo";
                else if ((depth == 0 || state == "appinfo") && Same(key, "config")) next = "config";
                else if (state == "config" && Same(key, "launch")) next = "launch";
                else if (state == "launch") {
                    ReadOption(reader, end, keys, depth + 1, labels);
                    continue;
                }
                Walk(reader, end, keys, depth + 1, next, labels);
            }
        }
        private static void ReadOption(BinaryReader reader, long end, List<string> keys, int depth, List<StoreLaunchChoice> labels)
        {
            string title = "", os = "", launchType = "", osArch = "", filename = ""; bool declared = false;
            for (;;) {
                byte type = Tag(reader, end);
                if (type == 8) break;
                string key = Key(reader, end, keys);
                if (type == 0 && Same(key, "config")) {
                    for (;;) {
                        byte sub = Tag(reader, end); if (sub == 8) break;
                        string name = Key(reader, end, keys);
                        if (sub == 1 && Same(name, "oslist")) os = ReadString(reader, end, true);
                        else if (sub == 1 && Same(name, "osarch")) osArch = ReadString(reader, end, true);
                        else if (sub == 0) Walk(reader, end, keys, depth + 2, "", labels);
                        else Skip(reader, end, sub);
                    }
                } else if (type == 1 && Same(key, "description"))
                    title = ReadString(reader, end, true);
                else if (type == 1 && Same(key, "type")) launchType = ReadString(reader, end, true);
                else if (type == 1 && Same(key, "oslist"))
                    os = ReadString(reader, end, true);
                else if (type == 1 && Same(key, "executable")) {
                    // Discard all parent path components. Retain a plain display leaf only.
                    filename = DisplayLeaf(ReadString(reader, end, true)); declared = true;
                } else if (type == 0) Walk(reader, end, keys, depth + 1, "", labels);
                else Skip(reader, end, type);
            }
            if ((!declared && String.IsNullOrWhiteSpace(title)) || (os.Length != 0 && !os.Split(',').Any(x => Same(x.Trim(), "windows")))) return;
            title = new string(title.Where(c => !Char.IsControl(c)).Take(128).ToArray()).Trim();
            labels.Add(new StoreLaunchChoice { Label = title.Length == 0 ? "Steam launch option (unnamed)" : title, Executable = filename, Type = Clean(launchType), OperatingSystems = Clean(os), Architecture = Clean(osArch), HasExecutableDeclaration = declared });
        }
    }
}
