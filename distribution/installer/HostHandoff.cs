using System;
using System.IO;
using System.Linq;
using Microsoft.Win32;

namespace NexusSetup
{
    internal static class HostHandoff
    {
        // Official Setup can clean up other ReShade installations and edit its target's files.
        // Only hand it a clean, chosen game. It retains its normal API selection and Windows UI.
        internal static void Check(GameMode mode) {
            if(Discovery.InspectSelectedExecutable(mode.Exe).Status!="Checked")
                throw new InvalidOperationException("The selected game was not approved by the compatibility check.");
            string dir=Path.GetDirectoryName(mode.Exe);
            foreach(string name in new[]{"dxgi.dll","d3d11.dll","d3d12.dll","d3d10.dll","d3d9.dll","opengl32.dll","ReShade.ini","GShade.ini","ReShadePreset.ini","ReShade.log"}) {
                string path=Path.Combine(dir,name);
                if(File.Exists(path))throw new InvalidOperationException("Existing file kept: "+path+". This game’s configuration needs review in the official ReShade Setup before Nexus can continue.");
            }
            if(mode.Api!="Vulkan")return;
            string shared=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData),"ReShade");
            if(Directory.Exists(shared)&&Directory.EnumerateFileSystemEntries(shared).Any())
                throw new InvalidOperationException("A shared ReShade directory already exists. Review it in ReShade; Nexus will not replace it: "+shared);
            foreach(RegistryView view in new[]{RegistryView.Registry32,RegistryView.Registry64})
                foreach(RegistryHive hive in new[]{RegistryHive.CurrentUser,RegistryHive.LocalMachine})
                    using(var baseKey=RegistryKey.OpenBaseKey(hive,view))
                        using(var key=baseKey.OpenSubKey(@"SOFTWARE\Khronos\Vulkan\ImplicitLayers",false)){
                            if(key!=null&&key.GetValueNames().Any(x=>Path.GetFileName(x).StartsWith("ReShade",StringComparison.OrdinalIgnoreCase)))
                                throw new InvalidOperationException("An existing ReShade Vulkan registration requires review. Nothing was changed.");
                        }
        }
    }
}
