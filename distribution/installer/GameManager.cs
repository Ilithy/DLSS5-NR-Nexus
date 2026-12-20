using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

namespace NexusSetup
{
    internal static class Data
    {
        public static string Str(this IDictionary<string,object> o,string k) {
            object v; return o != null && o.TryGetValue(k,out v) && v!=null ? Convert.ToString(v) : "";
        }
        public static IDictionary<string,object> Obj(this IDictionary<string,object> o,string k) {
            object v; return o!=null && o.TryGetValue(k,out v) ? v as IDictionary<string,object> : null;
        }
        public static IEnumerable<IDictionary<string,object>> Rows(this IDictionary<string,object> o,string k) {
            object v; var a=o!=null && o.TryGetValue(k,out v) ? v as IEnumerable : null;
            return a==null ? Enumerable.Empty<IDictionary<string,object>>() : a.Cast<object>().OfType<IDictionary<string,object>>();
        }
        public static bool Flag(this IDictionary<string,object> o,string k) {
            return String.Equals(o.Str(k),"True",StringComparison.OrdinalIgnoreCase);
        }
    }

    internal sealed class GameManager
    {
        private readonly string script, store, shell;
        private readonly bool pwsh;
        internal GameManager(string testStore) {
            string package=AppDomain.CurrentDomain.BaseDirectory;
            script=Path.Combine(package,@"Vulkan\Manage.ps1");
            store=testStore;
            string seven=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles),@"PowerShell\7\pwsh.exe");
            pwsh=File.Exists(seven);
            shell=pwsh ? seven : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System),@"WindowsPowerShell\v1.0\powershell.exe");
        }
        internal static string Quote(string value) {
            if(value.IndexOfAny(new[]{'"','\r','\n','\0'})!=-1)throw new ArgumentException("Invalid path or identifier.");
            // The runner never uses a command shell. Double trailing separators for the Windows argument parser.
            return "\""+value+new string('\\',value.Length-value.TrimEnd('\\').Length)+"\"";
        }
        internal List<IDictionary<string,object>> ListGames() {
            return ParseListGames(Invoke("List",null,null));
        }
        internal static List<IDictionary<string,object>> ParseListGames(IDictionary<string,object> response) {
            if(!String.Equals(response.Str("status"),"Ready",StringComparison.Ordinal)) {
                string reason=response.Str("reason");
                throw new InvalidOperationException(String.IsNullOrWhiteSpace(reason)?"The installation record could not be read.":reason);
            }
            object data;
            if(!response.TryGetValue("games",out data)||!(data is IList))
                throw new InvalidDataException("Invalid installation record response.");
            var rows=new List<IDictionary<string,object>>();
            foreach(var row in (IList)data) {
                var record=row as IDictionary<string,object>;
                if(record==null)throw new InvalidDataException("Invalid installation record response.");
                rows.Add(record);
            }
            return rows;
        }
        internal IDictionary<string,object> Invoke(string action, string operation, GameMode mode,
                                                 string token=null,bool upgrade=false,bool shared=false) {
            if(!File.Exists(script))throw new FileNotFoundException("Extract the entire NR Nexus ZIP before starting NR Nexus Manager.",script);
            var args=new List<string>{"-NoLogo","-NoProfile","-NonInteractive","-File",Quote(script),"-Action",action,"-Json"};
            if(mode!=null)args.AddRange(new[]{"-Operation",operation,"-Mode",mode.Api,"-GameExe",Quote(mode.Exe)});
            if(token!=null)args.AddRange(new[]{"-ExpectedPlan",Quote(token)});
            if(upgrade)args.Add("-UpgradeExisting"); if(shared)args.Add("-ConfirmSharedPath");
            if(store!=null)args.AddRange(new[]{"-TestStoreRoot",Quote(store)});
            var si=new ProcessStartInfo(shell,String.Join(" ",args)) {
                UseShellExecute=false, CreateNoWindow=true, RedirectStandardOutput=true, RedirectStandardError=true,
                WorkingDirectory=AppDomain.CurrentDomain.BaseDirectory
            };
            if(pwsh){si.StandardOutputEncoding=Encoding.UTF8;si.StandardErrorEncoding=Encoding.UTF8;}
            si.EnvironmentVariables.Remove("PSModulePath");
            using(var p=Process.Start(si)){
                var a=p.StandardOutput.ReadToEndAsync(); var b=p.StandardError.ReadToEndAsync(); p.WaitForExit();
                Task.WaitAll(a,b);
                if(p.ExitCode!=0 || String.IsNullOrWhiteSpace(a.Result)){
                    string detail=b.Result.Trim();
                    throw new InvalidOperationException("The installed PowerShell runtime could not run the packaged transaction. Windows and organization policies were left unchanged.\n"+detail);
                }
                var result=new JavaScriptSerializer{MaxJsonLength=4194304}.DeserializeObject(a.Result) as IDictionary<string,object>;
                if(result==null || result.Str("status")=="")throw new InvalidDataException("Invalid installer response.");
                return result;
            }
        }
    }
}
