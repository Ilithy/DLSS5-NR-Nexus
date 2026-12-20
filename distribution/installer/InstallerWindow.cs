using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace NexusSetup
{
    internal static class Entry
    {
        [STAThread] static void Main(string[] args) {
            Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
            string store=null;
            if(args.Length!=0) {
                if(args.Length!=2 || args[0]!="--test-store" || !Path.IsPathRooted(args[1])) return;
                store=Path.GetFullPath(args[1]);
                if(!store.StartsWith(@"D:\",StringComparison.OrdinalIgnoreCase) || !Directory.Exists(store))return;
            }
            Application.Run(new InstallerWindow(store));
        }
    }

    public sealed class InstallerWindow : Form
    {
        private readonly GameManager engine;
        private readonly TextBox search=new TextBox(), details=new TextBox();
        private readonly ListBox games=new ListBox();
        private readonly ComboBox modes=new ComboBox();
        private readonly CheckBox expand=new CheckBox();
        private readonly Label summary=new Label(), title=new Label(), storefront=new Label();
        private readonly Button choose=new Button(), folder=new Button(), install=new Button(), remove=new Button(), refresh=new Button();
        private List<GameEntry> known=new List<GameEntry>();
        private List<IDictionary<string,object>> ledger=new List<IDictionary<string,object>>();
        private IDictionary<string,object> current;
        private int edition;
        private bool busy, opRemove, rebuilding;
        private readonly bool zh=CultureInfo.CurrentUICulture.TwoLetterISOLanguageName=="zh";
        private string T(string en,string cn) { return zh?cn:en; }
        private GameEntry Game {get{return games.SelectedItem as GameEntry;}}
        private GameMode Mode {get{return modes.SelectedItem as GameMode;}}
        private void SetButton(Button b,string name,string text,EventHandler click) { b.Name=name;b.AutoSize=true;b.Text=text;b.Click+=click; }
        internal InstallerWindow(string testStore) {
            engine=new GameManager(testStore);
            Text=T("NR Nexus Manager","NR Nexus 管理器"); Name="NexusSetup";
            StartPosition=FormStartPosition.CenterScreen; MinimumSize=new Size(740,550);Size=new Size(900,690);
            Font=new Font("Segoe UI",10f);AutoScaleMode=AutoScaleMode.Dpi;
            var layout=new TableLayoutPanel {Dock=DockStyle.Fill,ColumnCount=1,RowCount=9,Padding=new Padding(18)};
            Controls.Add(layout);layout.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,100));
            int[] heights={36,32,-36,38,36,75,28,-25,50};
            foreach(int h in heights)layout.RowStyles.Add(new RowStyle(h<0?SizeType.Percent:SizeType.Absolute,Math.Abs(h)));
            title.Dock=DockStyle.Fill;title.Text=T("Select a game to install NR Nexus","选择要安装 NR Nexus 的游戏");title.Font=new Font(Font.FontFamily,15f,FontStyle.Bold);layout.Controls.Add(title);
            var bar=new TableLayoutPanel{Dock=DockStyle.Fill,RowCount=1,ColumnCount=2};bar.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));bar.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,100));bar.Controls.Add(new Label{AutoSize=true,Text=T("Search games","搜索游戏")});search.Name="GameSearch";search.Dock=DockStyle.Fill;bar.Controls.Add(search);layout.Controls.Add(bar);
            games.Name="InstalledGames";games.Dock=DockStyle.Fill;games.IntegralHeight=false;layout.Controls.Add(games);
            var browse=new FlowLayoutPanel{Dock=DockStyle.Fill,WrapContents=false};
            SetButton(folder,"BrowseFolder",T("Browse folder…","浏览游戏文件夹…"),BrowseFolder);
            SetButton(choose,"BrowseExe",T("Select game EXE…","选择游戏 EXE…"),BrowseExe);
            SetButton(refresh,"RefreshGames",T("Refresh","重新扫描"),async (s,e)=>await Reload());
            storefront.Name="StorefrontLaunchLabels";storefront.AutoSize=false;storefront.Size=new Size(310,32);storefront.TextAlign=ContentAlignment.MiddleLeft;storefront.AutoEllipsis=true;
            browse.Controls.AddRange(new Control[]{folder,choose,refresh,storefront});layout.Controls.Add(browse);
            modes.Name="GraphicsMode";modes.DropDownStyle=ComboBoxStyle.DropDownList;modes.Dock=DockStyle.Fill;layout.Controls.Add(modes);
            summary.Name="InstallSummary";summary.Dock=DockStyle.Fill;summary.TextAlign=ContentAlignment.MiddleLeft;summary.AutoEllipsis=true;layout.Controls.Add(summary);
            expand.Name="FullDetails";expand.Text=T("Show full paths, host evidence and planned file changes","显示完整路径、宿主依据和文件改动");expand.Dock=DockStyle.Fill;layout.Controls.Add(expand);
            details.Name="PlanDetails";details.Multiline=true;details.ReadOnly=true;details.Dock=DockStyle.Fill;details.ScrollBars=ScrollBars.Vertical;details.Visible=false;layout.Controls.Add(details);
            var footer=new FlowLayoutPanel{Dock=DockStyle.Fill,WrapContents=false,FlowDirection=FlowDirection.RightToLeft};
            SetButton(install,"InstallNexus",T("Install","安装"),async (s,e)=>await ConfirmApply());
            SetButton(remove,"UninstallNexus",T("Uninstall Nexus…","卸载 Nexus…"),async (s,e)=>await Preview(true));
            var versions=new Button();
            SetButton(versions,"ManageVersions",T("Versions…","版本管理…"),(s,e)=>{
                using(var view=new VersionWindow(()=>engine.Invoke("List",null,null).Rows("games").ToList(),known)){view.ShowDialog(this);}
            });
            footer.Controls.AddRange(new Control[]{install,remove,versions});layout.Controls.Add(footer);
            install.Enabled=remove.Enabled=false;search.TextChanged+=(s,e)=>Filter();
            games.SelectedIndexChanged+=(s,e)=>SelectGame();
            modes.SelectedIndexChanged+=async(s,e)=>{if(!rebuilding)await Preview(false);};
            expand.CheckedChanged+=(s,e)=>details.Visible=expand.Checked;
            Shown+=async(s,e)=>await Reload();
            FormClosing+=(s,e)=>{if(busy)e.Cancel=true;};
        }
        private async Task Reload() {
            int n=++edition;
            summary.Text=T("Reading local game libraries…","正在读取本地游戏库…");
            try {
                var found=await Task.Run(()=>Catalog.ListGames());
                if(IsDisposed||n!=edition)return;
                known=found;Filter();
                var rows=await Task.Run(()=>engine.Invoke("List",null,null));
                if(IsDisposed)return;
                ledger=rows.Rows("games").ToList();
                foreach(var r in ledger) {
                    string x=r.Str("exe"); if(x=="" || known.Any(item=>IsUnder(x,item.Root)))continue;
                    var g=new GameEntry{Name=Path.GetFileNameWithoutExtension(x),Id=x,Store=T("Installed by Nexus","Nexus 安装记录"),Root=Path.GetDirectoryName(x)};
                    g.Launches.Add(new LaunchEntry{Exe=x,Label=g.Name,Mode=r.Str("mode")}); known.Add(g);
                }
                if(Game==null) Filter();
                else if(Mode!=null) remove.Enabled=Owned(Mode);
            } catch(Exception ex){if(!IsDisposed)summary.Text=T("Library or installation record could not be read: ","无法读取游戏库或安装记录：")+ex.Message;}
        }
        private static bool IsUnder(string x,string root) {
            return !String.IsNullOrEmpty(root)&&x.StartsWith(root.TrimEnd('\\')+"\\",StringComparison.OrdinalIgnoreCase);
        }
        private bool Owned(GameMode m) {
            return m!=null && ledger.Any(r=>String.Equals(r.Str("exe"),m.Exe,StringComparison.OrdinalIgnoreCase)&&r.Str("mode")==m.Api);
        }
        private void Filter() {
            if(busy)return; ++edition; var previous=Game; rebuilding=true;games.BeginUpdate();games.Items.Clear();
            foreach(var g in known.Where(x=>(x.Name+" "+x.Store).IndexOf(search.Text,StringComparison.CurrentCultureIgnoreCase)>=0))
                games.Items.Add(g);
            if(previous!=null && games.Items.Contains(previous))games.SelectedItem=previous;
            games.EndUpdate();rebuilding=false;SelectGame();
        }
        private void SelectGame() {
            if(rebuilding||busy)return; ++edition;current=null;install.Enabled=false;remove.Enabled=false;
            rebuilding=true;modes.Items.Clear(); details.Text="";
            storefront.Text="";
            if(Game!=null){
                var game=Game; var reading=ShowStorefrontLabels(game);
                foreach(var m in GameSelection.Choices(game))modes.Items.Add(m);
            }
            if(modes.Items.Count==1)modes.SelectedIndex=0;
            rebuilding=false;
            if(Mode!=null){var pending=Preview(false); return;}
            if(Game==null)summary.Text=T("Select a game. If it isn’t listed, browse its folder or executable.","请选择游戏。未找到？可以浏览游戏文件夹或 EXE。");
            else if(!Directory.Exists(Game.Root))summary.Text=T("This game library is currently unavailable.","此游戏库当前不可访问。");
            else summary.Text=modes.Items.Count>0?T("Choose the mode you use in the game launcher.","选择平时在游戏启动器使用的图形模式。"):
                T("Select the game's executable. The file picker will start in its installed folder.","请选择游戏 EXE，文件选择器会从该游戏的安装文件夹打开。");
            if(Game!=null)details.Text=Game.Name+Environment.NewLine+Game.Root;
        }
        private async Task ShowStorefrontLabels(GameEntry game) {
            try {
                var labels=await Task.Run(()=>Catalog.DescribeSteamLaunchOptions(game));
                if(!IsDisposed && Game==game && labels.Count!=0)
                    storefront.Text=T("Steam: ","Steam 启动项：")+String.Join(" / ",labels);
            } catch(IOException) { /* Storefront data is optional; selection remains available. */ }
        }
        private void BrowseFolder(object s,EventArgs e) {
            using(var d=new FolderBrowserDialog{ShowNewFolderButton=false,Description=T("Select the game folder","选择游戏文件夹")}) {
                if(d.ShowDialog(this)!=DialogResult.OK)return;
                var g=known.FirstOrDefault(x=>String.Equals(x.Root,d.SelectedPath,StringComparison.OrdinalIgnoreCase))??Catalog.FromFolder(d.SelectedPath);
                if(g==null)return;
                if(!known.Contains(g))known.Add(g); search.Clear();Filter();games.SelectedItem=g;
                if(modes.Items.Count==0)BrowseExe(this,EventArgs.Empty);
            }
        }
        private void BrowseExe(object s,EventArgs e) {
            using(var d=new OpenFileDialog{Title=T("Select the actual game executable","选择实际的游戏程序"),Filter="Windows EXE (*.exe)|*.exe",CheckFileExists=true}) {
                if(Game!=null && Directory.Exists(Game.Root))d.InitialDirectory=Game.Root;
                if(d.ShowDialog(this)!=DialogResult.OK)return;
                var check=Discovery.InspectSelectedExecutable(d.FileName);if(check.Status!="Checked"){summary.Text=check.Reason;install.Enabled=false;return;}
                var g=known.FirstOrDefault(x=>IsUnder(d.FileName,x.Root))??new GameEntry{Name=Path.GetFileNameWithoutExtension(d.FileName),Store=T("Selected file","手选文件"),Root=Path.GetDirectoryName(d.FileName),Id=d.FileName};
                var preferred=GameSelection.Choices(g); var matches=preferred.Where(x=>String.Equals(x.Exe,d.FileName,StringComparison.OrdinalIgnoreCase)).ToList();
                if(matches.Count==0 && preferred.Count!=0 && !String.Equals(d.FileName,g.Id,StringComparison.OrdinalIgnoreCase)) {
                    MessageBox.Show(this,T("Select a listed rendering mode for this game, not a launcher.","请为这个游戏选择列出的渲染模式，而不是启动器。")); 
                } else if(preferred.Count==0 || matches.Count==0)g.Launches.Insert(0,new LaunchEntry{Exe=d.FileName,Label=Path.GetFileName(d.FileName),Mode=""});
                if(!known.Contains(g))known.Add(g);search.Clear();Filter();games.SelectedItem=g;SelectGame();
            }
        }
        private string FileAction(string action) {
            switch(action) {
                case "Create": return T("Install","安装");
                case "Reuse": return T("Keep existing file","沿用已有文件");
                case "UpdateOwned": return T("Update Nexus file","更新 Nexus 文件");
                case "BackupUpgrade": return T("Back up and upgrade","备份并升级");
                case "Preserve": return T("Leave unchanged","原样保留");
                case "Restore": return T("Restore original","恢复原件");
                case "Remove": return T("Remove Nexus file","移除 Nexus 文件");
                default: return action;
            }
        }
        private string Describe(IDictionary<string,object> r, GameMode mode, bool completed) {
            var lines=new List<string>{mode.Exe};
            var host=r.Obj("host");
            if(host!=null) {
                lines.Add(T("ReShade host: ","ReShade 宿主：")+host.Str("path"));
                lines.Add(host.Str("evidence"));
                foreach(var file in host.Rows("protectedProxies"))
                    lines.Add(T("Other plugin kept: ","原样保留其他插件：")+file.Str("productName")+" "+file.Str("path"));
            }
            foreach(var field in new[]{"config","addonDir","reason"})
                if(r.Str(field)!="")lines.Add(r.Str(field));
            foreach(var path in r.Rows("blockedPaths").Concat(r.Rows("elevationPaths")))lines.Add(path.Str("path"));
            foreach(var item in r.Rows("items")) {
                lines.Add(FileAction(item.Str("action"))+" · "+item.Str("path"));
                if(completed && item.Str("originalBackup")!="" &&
                   (item.Str("action")=="BackupUpgrade" || item.Flag("backupRetained")))
                    lines.Add(T("  Original retained at: ","  原件备份：")+item.Str("originalBackup"));
            }
            return String.Join(Environment.NewLine,lines.Where(line=>!String.IsNullOrWhiteSpace(line)));
        }
        private async Task Preview(bool uninstall) {
            if(busy)return; int n=++edition; current=null;var m=Mode;opRemove=uninstall;
            install.Enabled=false;remove.Enabled=Owned(m)&&!uninstall; details.Clear();
            if(m==null)return;
            var checkedExe=Discovery.InspectSelectedExecutable(m.Exe);
            if(!uninstall && checkedExe.Status!="Checked"){summary.Text=checkedExe.Reason;return;}
            summary.Text=T("Checking selected game and installed host…","正在核对该游戏和已安装宿主…");
            try {
                var r=await Task.Run(()=>engine.Invoke("Plan",uninstall?"Uninstall":"Install",m));
                if(IsDisposed||edition!=n)return; current=r; string status=r.Str("status");
                details.Text=Describe(r,m,false);
                if(status=="Missing"&&!uninstall){install.Text=T("Set up ReShade…","安装 ReShade…");install.Enabled=true; summary.Text=T("A compatible host is missing. Install full add-on ReShade first.","未找到兼容宿主。请先安装完整 Add-on 版 ReShade。"); return;}
                if(status!="Ready"){
                    summary.Text=(status=="Conflict"?T("Existing files kept. ","已原样保留现有文件。"):"")+r.Str("reason");return;
                }
                var host=r.Obj("host");
                summary.Text=(uninstall?T("Uninstall Nexus; keep the ReShade host.","卸载 Nexus；保留 ReShade 宿主。"):
                    T("Reuse verified ReShade; install Nexus in ","沿用已核验的 ReShade，Nexus 安装位置：")+r.Str("addonDir"))+
                    Environment.NewLine+(r.Flag("requiresUpgrade")?T("Recognized older files will be backed up and restored on uninstall.","将备份已确认的旧版文件，卸载时恢复。"):"");
                if(host.Rows("protectedProxies").Any())
                    summary.Text+=Environment.NewLine+T("The other graphics plugin will keep its current name and location.","其他图形插件会保留原文件名和位置。");
                install.Text=uninstall?T("Confirm uninstall…","确认卸载…"):r.Flag("requiresUpgrade")?T("Back up and upgrade…","备份并升级…"):T("Install Nexus","安装 Nexus");
                install.Enabled=true;
            } catch(Exception ex){if(edition==n&&!IsDisposed)summary.Text=ex.Message;}
        }
        private void LockUi(bool value) {
            busy=value;games.Enabled=modes.Enabled=search.Enabled=choose.Enabled=folder.Enabled=refresh.Enabled=!value;
            install.Enabled=!value&&current!=null;remove.Enabled=!value&&!opRemove&&Owned(Mode);
        }
        private async Task ConfirmApply() {
            if(busy||current==null||Mode==null)return;
            var m=Mode;var r=current;bool uninstall=opRemove;
            if(r.Str("status")=="Missing"&&!uninstall){await HostFlow(m);return;}
            if(r.Str("status")!="Ready")return;
            if(r.Flag("requiresElevation")){
                summary.Text=T("The selected file action requires administrator permission. No files were changed: ","所选文件操作需要管理员权限，尚未修改文件：")+
                    String.Join(", ",r.Rows("elevationPaths").Select(x=>x.Str("path")));
                return;
            }
            string caption=uninstall?T("Uninstall Nexus","卸载 Nexus"):r.Flag("requiresUpgrade")?T("Back up and upgrade Nexus","备份并升级 Nexus"):T("Install Nexus","安装 Nexus");
            string notice=Game.Name+Environment.NewLine+m.Exe+Environment.NewLine+r.Str("addonDir")+Environment.NewLine+
                (r.Flag("requiresSharedConfirmation")?T("This add-on directory is outside the selected game. It may be shared with other games. Continue?","插件目录位于所选游戏之外，其他游戏可能也使用它。继续？"):"");
            if(r.Flag("requiresUpgrade"))notice+=Environment.NewLine+T("Original files to back up: ","将备份的原文件：")+String.Join(", ",r.Rows("items").Where(x=>x.Str("action")=="BackupUpgrade").Select(x=>Path.GetFileName(x.Str("path"))));
            if(MessageBox.Show(this,notice,caption,MessageBoxButtons.OKCancel,MessageBoxIcon.Information,MessageBoxDefaultButton.Button2)!=DialogResult.OK)return;
            LockUi(true);
            try {
                var result=await Task.Run(()=>engine.Invoke("Apply",uninstall?"Uninstall":"Install",m,r.Str("token"),r.Flag("requiresUpgrade"),r.Flag("requiresSharedConfirmation")));
                details.Text=Describe(result,m,result.Str("status")=="Completed");
                if(result.Str("status")!="Completed"){summary.Text=result.Str("reason");return;}
                var records=await Task.Run(()=>engine.Invoke("List",null,null));ledger=records.Rows("games").ToList();
                summary.Text=uninstall?T("Nexus uninstalled. Player changes and the ReShade host were kept.","Nexus 已卸载；玩家改动和 ReShade 宿主已保留。"):
                    T("Files installed. Launch the game normally to verify loading.","文件已安装。请正常启动游戏以验证实际加载。");
                current=null;opRemove=false;
            } catch(Exception ex){summary.Text=ex.Message;}
            finally{LockUi(false);}
        }
        private async Task HostFlow(GameMode selected) {
            try { HostHandoff.Check(selected); } catch(Exception ex) {summary.Text=ex.Message;return;}
            var choice=MessageBox.Show(this,T("A compatible ReShade host is missing. Use an existing official Full Add-on Setup (Yes), or visit the official download page (No). No Nexus files will be installed before the host is verified.","未找到兼容宿主。选择“是”使用已有的官方完整 Add-on 安装器，“否”打开官网下载页。宿主核验通过前不会写入 Nexus 文件。"),
                "ReShade "+OfficialSetup.Version,MessageBoxButtons.YesNoCancel,MessageBoxIcon.Question,MessageBoxDefaultButton.Button3);
            if(choice==DialogResult.No) {
                try { OfficialSetup.OpenDownloadPage(); } catch(Exception ex){summary.Text=ex.Message;return;}
                if(MessageBox.Show(this,T("After the official installation finishes, choose OK to recheck this game. If Windows blocked Setup, cancel; Nexus will leave the game unchanged.","官方安装完成后点“确定”重新检查本游戏。如果 Windows 阻止了安装，请点“取消”，Nexus 会原样保留游戏。"),"ReShade",MessageBoxButtons.OKCancel,MessageBoxIcon.Information,MessageBoxDefaultButton.Button2)!=DialogResult.OK)return;
            } else if(choice!=DialogResult.Yes)return;
            else using(var d=new OpenFileDialog{Title="ReShade Full Add-on Setup",Filter="ReShade Setup (*.exe)|*.exe"}) {
                if(d.ShowDialog(this)!=DialogResult.OK)return;
                LockUi(true);
                try {
                    HostHandoff.Check(selected);
                    using(var proc=OfficialSetup.PromptAndOpenProcess(this,d.FileName,selected.Exe)) {
                        if(proc==null)return;
                        await Task.Run(()=>proc.WaitForExit());
                        // UAC can replace the original vendor process. Do not infer successful setup from its exit.
                        if(MessageBox.Show(this,T("Have you finished the visible official ReShade Setup? Recheck the selected game now.","是否已在官方 ReShade 安装器中完成操作？将重新检查所选游戏。"),"ReShade",MessageBoxButtons.YesNo,MessageBoxIcon.Question,MessageBoxDefaultButton.Button2)!=DialogResult.Yes)return;
                    }
                } catch(Exception ex){summary.Text=ex.Message;return;}
                finally {LockUi(false);}
            }
            await Preview(false);
            if(current!=null&&current.Str("status")=="Ready") {
                var host=current.Obj("host");
                if(host==null||!String.Equals(host.Str("sha256"),OfficialSetup.ExpectedHostSha256,StringComparison.OrdinalIgnoreCase)) {
                    current=null;install.Enabled=false;summary.Text=T("The installed host does not match the expected official release. Nexus files were not installed.","实际宿主与预期的官方版本不符，尚未安装 Nexus 文件。");return;
                }
                await ConfirmApply();
            }
        }
    }
}
