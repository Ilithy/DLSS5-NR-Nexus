using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.Threading.Tasks;
using System.Windows.Forms;

namespace NexusSetup
{
    // Storefront inventory only. A selection in this window never becomes an installation target.
    internal sealed class SteamLaunchWindow : Form
    {
        private readonly bool zh=CultureInfo.CurrentUICulture.TwoLetterISOLanguageName=="zh";
        private string T(string en,string cn){return zh?cn:en;}
        internal SteamLaunchWindow(GameEntry game) {
            Text=T("Steam launch options","Steam 启动项")+" · "+game.Name;
            StartPosition=FormStartPosition.CenterParent;MinimumSize=new Size(650,400);Size=new Size(810,485);
            Font=new Font("Segoe UI",10);AutoScaleMode=AutoScaleMode.Dpi;
            var panel=new TableLayoutPanel{Dock=DockStyle.Fill,ColumnCount=1,RowCount=6,Padding=new Padding(15)};
            panel.ColumnStyles.Add(new ColumnStyle(SizeType.Percent,100));Controls.Add(panel);
            foreach(var style in new[]{new RowStyle(SizeType.Absolute,41),new RowStyle(SizeType.Absolute,24),new RowStyle(SizeType.Absolute,37),new RowStyle(SizeType.Absolute,45),new RowStyle(SizeType.Percent,100),new RowStyle(SizeType.Absolute,46)})panel.RowStyles.Add(style);
            panel.Controls.Add(new Label{Text=game.Name+" · Steam "+game.Id,Dock=DockStyle.Fill,Font=new Font(Font.FontFamily,14,FontStyle.Bold)});
            panel.Controls.Add(new Label{Text=T("Game folder reported by Steam","Steam 记录的游戏文件夹"),Dock=DockStyle.Fill});
            panel.Controls.Add(new TextBox{Name="SteamLibraryFolder",Text=game.Root,ReadOnly=true,Dock=DockStyle.Fill});
            var status=new Label{Name="SteamOptionStatus",Dock=DockStyle.Fill,TextAlign=ContentAlignment.MiddleLeft,Text=T("Reading this game's local Steam record…","正在读取该游戏的本地 Steam 记录…")};
            panel.Controls.Add(status);
            var list=new ListView{Name="SteamDeclaredOptions",View=View.Details,Dock=DockStyle.Fill,FullRowSelect=true,HideSelection=false,MultiSelect=false};
            list.Columns.Add(T("Steam option","商店启动项"),212);list.Columns.Add(T("Program name","声明的程序名"),215);list.Columns.Add(T("Steam type","商店类型"),110);
            list.Columns.Add(T("Platform / architecture","平台 / 架构"),172);panel.Controls.Add(list);
            var footer=new FlowLayoutPanel{Dock=DockStyle.Fill,FlowDirection=FlowDirection.RightToLeft};
            var close=new Button{Text=T("Close","关闭"),AutoSize=true,DialogResult=DialogResult.OK};footer.Controls.Add(close);panel.Controls.Add(footer);CancelButton=close;
            Shown+=async(s,e)=>{
                try {
                    var choices=await Task.Run(()=>Catalog.ReadSteamLaunchChoices(game));
                    if(IsDisposed)return;
                    foreach(var x in choices)list.Items.Add(new ListViewItem(new[]{String.IsNullOrEmpty(x.Label)?T("Unnamed option","未命名启动项"):x.Label,
                        String.IsNullOrEmpty(x.Executable)?T("Not listed","未列出"):x.Executable,String.IsNullOrEmpty(x.Type)?"—":x.Type,
                        String.IsNullOrEmpty((x.OperatingSystems+x.Architecture).Trim())?"—":(x.OperatingSystems+" "+x.Architecture).Trim()}));
                    status.Text=choices.Count==0?T("No Windows launch options were found in this local Steam record.","本机 Steam 记录未提供此游戏的 Windows 启动项。"):
                        T("Steam lists these Windows options. Some open a launcher. Selecting a row here does not launch or install anything.","这些是 Steam 声明的 Windows 启动项，可能指向启动器。选中行只供查看，不会启动或安装。");
                } catch(Exception ex){if(!IsDisposed)status.Text=T("Could not read Steam's local listing: ","无法读取本机 Steam 记录：")+ex.Message;}
            };
        }
    }
}
