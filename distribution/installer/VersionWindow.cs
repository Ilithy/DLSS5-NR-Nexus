using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

namespace NexusSetup
{
    internal sealed class VersionWindow : Form
    {
        private readonly ListView list=new ListView();
        private readonly TextBox notes=new TextBox();
        private readonly Label state=new Label();
        private readonly Button check=new Button(), page=new Button(), browse=new Button();
        private readonly List<IDictionary<string,object>> entries;
        private readonly List<GameEntry> catalog;
        private readonly Func<List<IDictionary<string,object>>> readLedger;
        private string ledgerProblem="";
        private List<InstalledVersion> versions=new List<InstalledVersion>();
        private IDictionary<string,object> release;
        private bool checking;
        // Manager ships with the full package. Its PE reports that package's version.
        private readonly string managerVersion=FileVersionInfo.GetVersionInfo(Application.ExecutablePath).ProductVersion;
        private const string LastReleaseBeforeManager="1.8.0";
        private readonly bool zh=CultureInfo.CurrentUICulture.TwoLetterISOLanguageName=="zh";
        private string T(string en,string cn){return zh?cn:en;}
        internal VersionWindow(Func<List<IDictionary<string,object>>> readRecords,List<GameEntry> games) {
            entries=new List<IDictionary<string,object>>();catalog=games;readLedger=readRecords;
            Text=T("NR Nexus Manager · Versions","NR Nexus 管理器 · 版本管理");
            StartPosition=FormStartPosition.CenterParent;MinimumSize=new Size(700,490);Size=new Size(870,620);
            Font=new Font("Segoe UI",10);AutoScaleMode=AutoScaleMode.Dpi;
            var panel=new TableLayoutPanel{Dock=DockStyle.Fill,Padding=new Padding(15),ColumnCount=1,RowCount=5};
            Controls.Add(panel);panel.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,100));
            foreach(var row in new[]{new RowStyle(SizeType.Absolute,38),new RowStyle(SizeType.Percent,43),new RowStyle(SizeType.Absolute,32),new RowStyle(SizeType.Percent,57),new RowStyle(SizeType.Absolute,45)})panel.RowStyles.Add(row);
            state.Dock=DockStyle.Fill;state.TextAlign=ContentAlignment.MiddleLeft;panel.Controls.Add(state);
            list.Name="GameVersions";list.View=View.Details;list.Dock=DockStyle.Fill;list.FullRowSelect=true;list.HideSelection=false;
            list.Columns.Add(T("Game / mode","游戏 / 模式"),220);list.Columns.Add(T("Installed","本机版本"),100);
            list.Columns.Add(T("Latest release","最新正式版"),112);list.Columns.Add(T("Status","状态"),355);panel.Controls.Add(list);
            var caption=new Label{Text=T("Official release notes","正式版发布说明"),Dock=DockStyle.Fill,TextAlign=ContentAlignment.BottomLeft};panel.Controls.Add(caption);
            notes.Name="ReleaseNotes";notes.Multiline=true;notes.ReadOnly=true;notes.ScrollBars=ScrollBars.Vertical;notes.Dock=DockStyle.Fill;panel.Controls.Add(notes);
            var actions=new FlowLayoutPanel{Dock=DockStyle.Fill,WrapContents=false,FlowDirection=FlowDirection.RightToLeft};panel.Controls.Add(actions);
            check.Name="CheckOfficialRelease";check.Text=T("Check latest release","检查最新正式版");check.AutoSize=true;check.Click+=async(s,e)=>await Query();
            page.Name="OpenOfficialRelease";page.Text=T("Open official release page","打开官方发布页");page.AutoSize=true;page.Enabled=false;page.Click+=(s,e)=>OpenPage();
            browse.Name="CompareManualAddon";browse.Text=T("Compare manual installation…","对比手动安装…");browse.AutoSize=true;browse.Click+=async(s,e)=>await AddManual();
            actions.Controls.AddRange(new Control[]{check,page,browse});
            Shown+=async(s,e)=>{
                check.Enabled=browse.Enabled=false;
                try { var rows=await Task.Run(readLedger);if(IsDisposed)return;entries.AddRange(rows); }
                catch(Exception ex){ledgerProblem=ex.Message;}
                if(!IsDisposed)await ReadLocal();
            };
        }
        private async Task ReadLocal() {
            check.Enabled=browse.Enabled=false;state.Text=T("Reading registered game versions…","正在读取已登记的本机版本…");
            try { versions=await Task.Run(()=>InstalledVersions.Read(entries));if(IsDisposed)return;
                Render();state.Text=ledgerProblem!=""?T("Could not read the installation record; manual comparison is available. ","无法读取安装记录，仍可手选插件对比。")+ledgerProblem:versions.Count==0?T("No registered installs. You can compare a manual installation or check the latest release.","尚无已登记的安装。可选择手动安装进行对比，也可查询最新正式版。"):T("Local versions read. The online check is optional.","已读取本机版本。点“检查最新正式版”才会联网。");
            }catch(Exception ex){if(!IsDisposed)state.Text=ex.Message;}
            finally{if(!IsDisposed)check.Enabled=browse.Enabled=true;}
        }
        private string GameName(InstalledVersion x) {
            bool manual=String.IsNullOrEmpty(x.Exe);
            string where=manual ? x.AddonDir : x.Exe;
            var g=catalog.Where(it=>!String.IsNullOrEmpty(it.Root) &&
                (String.Equals(where,it.Root,StringComparison.OrdinalIgnoreCase) || where.StartsWith(it.Root.TrimEnd('\\')+"\\",StringComparison.OrdinalIgnoreCase)))
                .OrderByDescending(it=>it.Root.Length).FirstOrDefault();
            string name=g!=null?g.Name:manual?x.AddonDir:Path.GetFileNameWithoutExtension(x.Exe);
            return manual&&g!=null?name+T(" · manual installation"," · 手动安装"):String.IsNullOrEmpty(x.Mode)?name:name+" · "+x.Mode;
        }
        private void Render() {
            var comparisons=release.Obj("comparisons");list.BeginUpdate();list.Items.Clear();
            string managerStatus=T("Package version; not checked","随整包发布；尚未联网查询");
            if(release!=null) {
                var baseline=comparisons.Str(LastReleaseBeforeManager);
                if(baseline=="Ahead"||baseline=="Current")
                    managerStatus=T("This official release predates Manager","该正式包尚未包含管理器");
                else {
                    var code=comparisons.Str(managerVersion);
                    managerStatus=code=="Update"?T("Newer package available; replace manually","有新版主包，请从官方发布页手动更换"):
                        code=="Ahead"?T("Local build ahead of official package","本机构建领先正式包"):
                        code=="Current"?T("Same version as official package","与正式主包版本相同"):T("Unknown","未知");
                }
            }
            list.Items.Add(new ListViewItem(new[]{T("NR Nexus Manager (this app)","NR Nexus 管理器（本程序）"),managerVersion,release==null?"—":release.Str("version"),managerStatus}));
            foreach(var x in versions) {
                string status=String.IsNullOrEmpty(x.Version)?x.Reason:release==null?T("Not checked","尚未联网查询"):comparisons.Str(x.Version);
                switch(status) {
                    case "Current": status=T("Up to date","当前已是正式版");break;
                    case "Update": status=T("New release available","有新版可用");break;
                    case "Ahead": status=T("Ahead of release","本机版本领先正式版");break;
                    case "Unknown": case "": status=T("Unknown","版本未知");break;
                }
                list.Items.Add(new ListViewItem(new[]{GameName(x),String.IsNullOrEmpty(x.Version)?"?":x.Version,release==null?"—":release.Str("version"),status}));
            } list.EndUpdate();
        }
        private async Task AddManual() {
            using(var pick=new OpenFileDialog{Title=T("Select the installed NR Nexus add-on","选择已安装的 NR Nexus 插件"),Filter="NR Nexus (renodx-dlss5.addon64)|renodx-dlss5.addon64",CheckFileExists=true}) {
                if(pick.ShowDialog(this)!=DialogResult.OK || !Path.GetFileName(pick.FileName).Equals("renodx-dlss5.addon64",StringComparison.OrdinalIgnoreCase))return;
                string dir=Path.GetDirectoryName(pick.FileName);
                if(!entries.Any(r=>String.Equals(r.Str("addonDir"),dir,StringComparison.OrdinalIgnoreCase)))
                    entries.Add(new Dictionary<string,object>{{"addonDir",dir},{"exe",""},{"mode",""}});
                release=null;notes.Clear();page.Enabled=false;await ReadLocal();
            }
        }
        private async Task Query() {
            if(checking)return;checking=true;check.Enabled=browse.Enabled=page.Enabled=false;
            state.Text=T("Checking the official NR Nexus release…","正在查询 NR Nexus 官方正式版…");
            try {var data=await Task.Run(()=>Fetch(versions.Select(v=>v.Version).Concat(new[]{managerVersion,LastReleaseBeforeManager}).Where(s=>!String.IsNullOrEmpty(s)).Distinct().ToArray()));
                if(IsDisposed)return;
                if(data.Str("status")!="Ready")throw new InvalidOperationException(data.Str("reason"));
                release=data;notes.Text=release.Str("notes").Replace("\r\n","\n").Replace("\n",Environment.NewLine);
                state.Text=T("Latest official release: ","最新正式版：")+release.Str("tag")+"  ·  "+release.Str("published");
                page.Enabled=OfficialPage(release)!=null;
                if(HasNewManagerPackage(release))notes.Text=T("To update Manager: download the full package from the official release page, close this Manager and open the new one. Your game records stay in place.","更新管理器：从官方发布页下载完整包，关闭当前管理器，再打开新包中的管理器。已管理游戏的记录会沿用。")+Environment.NewLine+Environment.NewLine+notes.Text;
            } catch(Exception ex){if(IsDisposed)return;release=null;notes.Clear();state.Text=T("Online check unavailable. Local installations are unchanged. ","在线查询不可用，本机安装保持不变。")+ex.Message;}
            finally{if(!IsDisposed){Render();checking=false;check.Enabled=browse.Enabled=true;}}
        }
        private bool HasNewManagerPackage(IDictionary<string,object> data) {
            var c=data.Obj("comparisons");return c.Str(managerVersion)=="Update" && c.Str(LastReleaseBeforeManager)=="Update";
        }
        internal static IDictionary<string,object> Fetch(string[] localVersions) {
            string file=Path.Combine(AppDomain.CurrentDomain.BaseDirectory,@"Installer\NR-Nexus-ReleaseInfo.exe");
            if(!File.Exists(file))throw new FileNotFoundException("Extract the entire NR Nexus package to check official releases.");
            var start=new ProcessStartInfo(file){UseShellExecute=false,CreateNoWindow=true,WorkingDirectory=Path.GetDirectoryName(file),
                RedirectStandardInput=true,RedirectStandardOutput=true,RedirectStandardError=true,StandardOutputEncoding=Encoding.UTF8,StandardErrorEncoding=Encoding.UTF8};
            var json=new JavaScriptSerializer{MaxJsonLength=4*1024*1024};
            using(var process=Process.Start(start)) {
                var output=process.StandardOutput.ReadToEndAsync(); var errors=process.StandardError.ReadToEndAsync();
                process.StandardInput.WriteLine(json.Serialize(localVersions));process.StandardInput.Close();
                process.WaitForExit();Task.WaitAll(output,errors);
                var data=json.DeserializeObject(output.Result) as IDictionary<string,object>;
                if(data==null)throw new InvalidDataException("Cannot read official release information.");
                return data;
            }
        }
        private static string OfficialPage(IDictionary<string,object> data) {
            if(data==null)return null;
            string expected="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/tag/"+data.Str("tag");
            return String.Equals(data.Str("page"),expected,StringComparison.Ordinal)&&Uri.IsWellFormedUriString(expected,UriKind.Absolute)?expected:null;
        }
        private void OpenPage() {
            var url=OfficialPage(release);if(url==null)return;
            try {Process.Start(new ProcessStartInfo(url){UseShellExecute=true});}
            catch(Exception ex){state.Text=ex.Message;}
        }
    }
}
