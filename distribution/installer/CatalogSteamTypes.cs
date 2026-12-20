using System;
using System.Collections.Generic;
using System.IO;
using System.Security;

namespace NexusSetup
{
    // Inventory-only classifier for the Steam v42 shard index. Format reference:
    // https://github.com/xPaw/SteamAppInfo#shard-files-version-42
    // The index already exposes the common/type flags; no product tokens, binary
    // VDF data, launch commands or executable paths are needed for classification.
    internal static class CatalogSteamTypes
    {
        internal static Dictionary<uint, uint> ReadInstalledTypes(string steamRoot, HashSet<uint> appIds)
        {
            var result = new Dictionary<uint, uint>();
            if (appIds.Count == 0) return result;
            string directory = Path.Combine(steamRoot, @"appcache\appinfo");
            for (int shard = 0; shard < 256; ++shard)
            {
                string file = Path.Combine(directory, "appinfo_" + shard.ToString("x2") + ".vdf");
                try {
                    if (!File.Exists(file) || (File.GetAttributes(file) & FileAttributes.ReparsePoint) != 0)
                        continue;
                    using (var stream = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                    using (var reader = new BinaryReader(stream))
                        foreach (var type in ReadShard(reader, shard, appIds))
                            result[type.Key] = type.Value;
                } catch (IOException) { } catch (UnauthorizedAccessException) { }
                  catch (SecurityException) { }
            }
            return result;
        }

        private static Dictionary<uint, uint> ReadShard(BinaryReader reader, int shard, HashSet<uint> appIds)
        {
            var records = new Dictionary<uint, uint>();
            var stream = reader.BaseStream;
            if (stream.Length < 44 || reader.ReadUInt32() != 0x0756442a ||
                reader.ReadUInt32() != 1 || reader.ReadUInt32() != shard ||
                reader.ReadUInt32() != 256) return records;
            uint count = reader.ReadUInt32();
            uint indexSize = reader.ReadUInt32();
            // Limit the index to actual file size. Ignore string and data sections.
            long end = 44L + indexSize;
            if (end > stream.Length || count > indexSize / 57L) return records;
            stream.Position = 44;
            for (uint i = 0; i < count; i++)
            {
                if (end - stream.Position < 16) return new Dictionary<uint, uint>();
                uint id = reader.ReadUInt32();
                stream.Position += 8; // offset and data size
                uint summarySize = reader.ReadUInt32();
                long next = stream.Position + summarySize;
                if (summarySize < 41 || next > end) return new Dictionary<uint, uint>();
                if (appIds.Contains(id)) {
                    stream.Position += 37; // change number, update, token, prerelease and SHA-1
                    uint type = reader.ReadUInt32();
                    if (records.ContainsKey(id)) return new Dictionary<uint, uint>();
                    records.Add(id, type);
                }
                stream.Position = next;
            }
            return stream.Position == end ? records : new Dictionary<uint, uint>();
        }

        internal static bool IsExplicitNonGame(uint type)
        {
            // Steam game and playable demo are appropriate game inventory items.
            // Unknown/zero is intentionally left for the player to identify.
            return type != 0 && type != 1 && type != 8;
        }
    }
}
