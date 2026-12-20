using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Windows.Forms;

namespace NexusSetup
{
    public sealed class OfficialSetupInfo
    {
        public string Path { get; internal set; }
        public string Sha256 { get; internal set; }
        public bool HashMatches { get; internal set; }
        public string Signer { get; internal set; }
        public string SignatureStatus { get; internal set; }
        public bool CanOpen { get; internal set; }
    }

    // Only verifies the pinned vendor download and optionally opens its ordinary interactive UI.
    // No choice of target, silent install, elevation request or shared-layer mutation belongs here.
    public static class OfficialSetup
    {
        public const string Version = "6.9.1";
        public const string ExpectedHostSha256 = "DF86E94E6ED75C8CC19866A33064CA6467E6122F8BCDB595F8D234241540852B";
        public const string DownloadPage = "https://reshade.me/#download";
        public const string DownloadUrl = "https://reshade.me/downloads/ReShade_Setup_6.9.1_Addon.exe";
        public const string ExpectedSha256 = "BBC176D567B1C4F68B91F1362FB24F3F607104A494F431D99427C2D819551F5A";

        public static OfficialSetupInfo Inspect(string path)
        {
            string full = System.IO.Path.GetFullPath(path);
            if (!String.Equals(System.IO.Path.GetExtension(full), ".exe", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Select the original ReShade Full Add-on Setup executable.");
            using (var file = new FileStream(full, FileMode.Open, FileAccess.Read, FileShare.Read))
                return InspectLocked(full, file);
        }

        private static OfficialSetupInfo InspectLocked(string full, FileStream file)
        {
            var result = new OfficialSetupInfo { Path = full, Signer = "(none)", SignatureStatus = "Not checked" };
            using (var sha = SHA256.Create())
                result.Sha256 = BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "");
            result.HashMatches = String.Equals(result.Sha256, ExpectedSha256, StringComparison.OrdinalIgnoreCase);
            if (!result.HashMatches)
            {
                result.SignatureStatus = "File differs from the pinned official download";
                return result;
            }

            try
            {
                using (var signed = X509Certificate.CreateFromSignedFile(full))
                using (var cert = new X509Certificate2(signed))
                    result.Signer = cert.Subject;
            }
            catch (CryptographicException)
            {
                result.Signer = "(no readable embedded signer)";
            }

            uint status = VerifyAuthenticode(full);
            result.SignatureStatus = status == 0
                ? "Trusted by Windows Authenticode"
                : "Windows Authenticode did not establish trust (0x" + status.ToString("X8", CultureInfo.InvariantCulture) + ")";
            result.CanOpen = result.HashMatches && status == 0;
            return result;
        }

        public static void OpenDownloadPage()
        {
            Process.Start(new ProcessStartInfo(DownloadPage) { UseShellExecute = true });
        }

        // This returns a launch receipt, not an installation or process-completion receipt.
        // The UI should subsequently ask the user to confirm Setup finished and recheck facts read-only.
        public static bool PromptAndOpen(IWin32Window owner, string path)
        {
            using (var process = PromptAndOpenProcess(owner, path)) return process != null;
        }

        public static Process PromptAndOpenProcess(IWin32Window owner, string path, string selectedGame = null)
        {
            if(selectedGame != null && (Discovery.InspectSelectedExecutable(selectedGame).Status != "Checked" || selectedGame.IndexOf('"') >= 0))
                throw new ArgumentException("Select a supported game before opening the official Setup.");
            string full = System.IO.Path.GetFullPath(path);
            if (!String.Equals(System.IO.Path.GetExtension(full), ".exe", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Select the original ReShade Full Add-on Setup executable.");
            using (var file = new FileStream(full, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                var info = InspectLocked(full, file);
                string summary = "ReShade " + Version + " Full Add-on Setup\nSource: " + DownloadUrl
                    + "\nFile: " + info.Path + "\nSHA-256: " + info.Sha256 + "\nSigner: " + info.Signer
                    + "\nWindows signature: " + info.SignatureStatus;
                if (!info.CanOpen)
                {
                    MessageBox.Show(owner, summary + "\n\nSetup was not opened. See the official download page for the current vendor release and support.",
                        "ReShade Setup verification", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return null;
                }

                if (MessageBox.Show(owner, summary
                    + "\n\nOpen the official interactive Setup? Confirm the graphics API in its own window."
                    + (selectedGame == null ? "" : "\nSelected game: " + selectedGame)
                    + "\nVulkan installation may affect a shared component. Review Setup's choices before confirming."
                    + "\nOpening Setup does not install Nexus. Return to this window after Setup completes.",
                    "Open official ReShade Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Question,
                    MessageBoxDefaultButton.Button2) != DialogResult.Yes)
                    return null;

                return Process.Start(new ProcessStartInfo(full) { UseShellExecute = true, Arguments = selectedGame == null ? "" : "\"" + selectedGame + "\"" });
            }
        }

        // Standard Windows Authenticode policy. A nonzero result is never treated as trusted.
        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        private struct TrustFile
        {
            public uint Size;
            [MarshalAs(UnmanagedType.LPWStr)]
            public string Path;
            public IntPtr File;
            public IntPtr KnownSubject;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct TrustData
        {
            public uint Size;
            public IntPtr PolicyCallbackData;
            public IntPtr ClientData;
            public uint UiChoice;
            public uint RevocationChecks;
            public uint UnionChoice;
            public IntPtr FileInfo;
            public uint StateAction;
            public IntPtr StateData;
            public IntPtr UrlReference;
            public uint ProviderFlags;
            public uint UiContext;
            public IntPtr SignatureSettings;
        }

        [DllImport("wintrust.dll", ExactSpelling = true)]
        private static extern uint WinVerifyTrust(IntPtr hwnd, ref Guid action, ref TrustData data);

        private static uint VerifyAuthenticode(string path)
        {
            var file = new TrustFile { Size = (uint)Marshal.SizeOf(typeof(TrustFile)), Path = path };
            IntPtr buffer = Marshal.AllocHGlobal((int)file.Size);
            try
            {
                Marshal.StructureToPtr(file, buffer, false);
                var data = new TrustData
                {
                    Size = (uint)Marshal.SizeOf(typeof(TrustData)),
                    UiChoice = 2, // WTD_UI_NONE (verification only)
                    RevocationChecks = 1, // WTD_REVOKE_WHOLECHAIN
                    UnionChoice = 1, // WTD_CHOICE_FILE
                    FileInfo = buffer,
                    StateAction = 1, // WTD_STATEACTION_VERIFY
                    ProviderFlags = 0x40 // WTD_REVOCATION_CHECK_CHAIN
                };
                var action = new Guid("00AAC56B-CD44-11D0-8CC2-00C04FC295EE");
                try { return WinVerifyTrust(new IntPtr(-1), ref action, ref data); }
                finally
                {
                    data.StateAction = 2; // WTD_STATEACTION_CLOSE
                    WinVerifyTrust(new IntPtr(-1), ref action, ref data);
                }
            }
            finally
            {
                Marshal.DestroyStructure(buffer, typeof(TrustFile));
                Marshal.FreeHGlobal(buffer);
            }
        }
    }
}
