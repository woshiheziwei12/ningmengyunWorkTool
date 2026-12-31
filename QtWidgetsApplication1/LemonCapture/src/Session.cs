using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.IO;
using System.Management;
using System.Text.RegularExpressions;
using System.Security.Cryptography.X509Certificates;
using System.Text;
using System.Web.Script.Serialization;

namespace LemonCapture
{
    internal sealed class Session : IDisposable
    {
        internal const string Python=@"D:\app\LemonCaptureEngine\Scripts\python.exe";
        static readonly string DataFolder=Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"LemonCapture");
        internal static readonly string Certificate=Path.Combine(DataFolder,"engine","mitmproxy-ca-cert.cer");
        internal readonly ConcurrentQueue<Record> Pending=new ConcurrentQueue<Record>();
        readonly Process engine=new Process();
        readonly Action<Session> stateChanged;
        readonly Stopwatch lifetime=Stopwatch.StartNew();
        Process target, network;
        Stopwatch selection;
        int pid;
        long loadedMs, sentMs;
        internal long ReadyMs { get; private set; }
        internal bool WasWarm { get; private set; }
        internal string Timings => (WasWarm?"已预热":"选窗时仍在加载")+"  ·  依赖加载 "+loadedMs+" ms\r\n选窗到发送 PID "+sentMs+
            " ms    ·    启动转发 "+(ReadyMs-sentMs)+" ms    ·    总等待 "+ReadyMs+" ms";
        internal void SaveTimings()
        {
            // Keep only numeric startup metrics for the most recent capture.
            try {
                string path=Path.Combine(DataFolder,"last-startup.json");
                var metrics=new {warm=WasWarm,loadMs=loadedMs,selectToSendMs=sentMs,
                    forwardMs=ReadyMs-sentMs,selectToReadyMs=ReadyMs};
                File.WriteAllText(path,new JavaScriptSerializer().Serialize(metrics));
            } catch(IOException) { } catch(UnauthorizedAccessException) { }
        }
        internal bool Expired => lifetime.Elapsed>=TimeSpan.FromMinutes(5);
        internal volatile bool Loaded;
        volatile bool sent;
        internal static bool IsBrowser(string name)
        {
            return string.Equals(name,"chrome",StringComparison.OrdinalIgnoreCase)
                || string.Equals(name,"msedge",StringComparison.OrdinalIgnoreCase);
        }
        internal static bool IsNetworkService(string command)
        {
            return command!=null && Regex.IsMatch(command,@"(?:^|\s)--type=utility(?:\s|$)")
                && Regex.IsMatch(command,@"(?:^|\s)--utility-sub-type=network\.mojom\.NetworkService(?:\s|$)");
        }
        internal static Process BrowserNetworkService(Process root)
        {
            if(!IsBrowser(root.ProcessName)) return null;
            string path=root.MainModule.FileName;
            // A browser window belongs to the UI process. Restrict lookup to its
            // direct children, never other browser instances or renderer PIDs.
            using(var query=new ManagementObjectSearcher(
                "SELECT ProcessId,CommandLine FROM Win32_Process WHERE ParentProcessId="+root.Id+
                " AND Name='"+root.ProcessName+".exe'"))
            using(var children=query.Get()) {
                foreach(ManagementObject child in children)
                using(child) {
                    if(!IsNetworkService(child["CommandLine"] as string)) continue;
                    Process service=null;
                    try {
                        service=Process.GetProcessById(Convert.ToInt32(child["ProcessId"]));
                        if(!root.HasExited && !service.HasExited && service.StartTime>=root.StartTime &&
                           service.SessionId==root.SessionId &&
                           string.Equals(path,service.MainModule.FileName,StringComparison.OrdinalIgnoreCase))
                            return service;
                    } catch(ArgumentException) { }
                      catch(InvalidOperationException) { }
                    service?.Dispose();
                }
            }
            return null;
        }
        internal static bool Trusted()
        {
            if(!File.Exists(Certificate)) return false;
            using(var cert=new X509Certificate2(Certificate)) {
                if(DateTime.Now<cert.NotBefore || DateTime.Now>cert.NotAfter) return false;
                foreach(var location in new[]{StoreLocation.CurrentUser,StoreLocation.LocalMachine})
                using(var store=new X509Store(StoreName.Root,location)) {
                    store.Open(OpenFlags.ReadOnly|OpenFlags.OpenExistingOnly);
                    if(store.Certificates.Find(X509FindType.FindByThumbprint,cert.Thumbprint,false).Count>0)
                        return true;
                }
                return false;
            }
        }
        internal volatile bool Ready;
        internal volatile string Warning;
        internal bool Stopping { get; private set; }
        internal bool Done {get {return engine.HasExited;}}
        internal bool TargetExited {get {return target.HasExited || (network!=null && network.HasExited);}}
        internal int EngineId {get {return engine.Id;}}
        internal Session(Action<Session> changed)
        {
            stateChanged=changed;
            var script=Path.Combine(AppDomain.CurrentDomain.BaseDirectory,"engine.py");
            if(!File.Exists(Python) || !File.Exists(script)) throw new FileNotFoundException("缺少调试引擎或 engine.py，请检查安装目录。");
            engine.StartInfo=new ProcessStartInfo(Python,"-I -B -u \""+script+"\" --standby") {
                UseShellExecute=false, CreateNoWindow=true,RedirectStandardInput=true,
                RedirectStandardOutput=true,RedirectStandardError=true,StandardOutputEncoding=Encoding.UTF8
            };
            engine.OutputDataReceived+=(s,e)=>Read(e.Data);
            engine.ErrorDataReceived+=(s,e)=>{
                // Do not include engine log messages or raw URLs in diagnostics.
                string line=e.Data??"";
                if (line.IndexOf("cancelled",StringComparison.OrdinalIgnoreCase)>=0 || line.Contains("1223"))
                    Warning="Windows 未授权进程转发。";
                else if(line.Contains("ModuleNotFoundError")) Warning="调试引擎依赖缺失。";
            };
            try {
                engine.Start();
                engine.BeginOutputReadLine();
                engine.BeginErrorReadLine();
            } catch {
                engine.Dispose();
                throw;
            }
        }
        // Ownership of the process handles transfers only after validation.
        internal void SelectTarget(Process app,Process networkService,Stopwatch elapsed)
        {
            if(target!=null || Stopping || Done)
                throw new InvalidOperationException("调试引擎不可用，请重新选窗。");
            using(var self=Process.GetCurrentProcess())
                if(app.Id<=4 || app.Id==self.Id || app.HasExited || app.SessionId!=self.SessionId)
                    throw new InvalidOperationException("请选择当前登录会话中仍在运行的其他窗口。");
            if(networkService!=null && networkService.HasExited)
                throw new InvalidOperationException("浏览器网络服务已退出，请重新拖选窗口。");
            pid=app.Id;
            selection=elapsed;
            WasWarm=Loaded;
            network=networkService;
            target=app;
        }
        internal void Activate()
        {
            if(!Loaded || sent || Stopping || target==null) return;
            // Recheck the retained handles after a cold start, before authorizing forwarding.
            if(TargetExited) throw new InvalidOperationException("目标进程已退出，请重新选窗。");
            var command=Encoding.ASCII.GetBytes(pid.ToString()+(network==null?"":" "+network.Id)+"\n");
            sentMs=selection.ElapsedMilliseconds;
            sent=true;
            engine.StandardInput.BaseStream.Write(command,0,command.Length);
            engine.StandardInput.BaseStream.Flush();
        }
        void Read(string line)
        {
            if (line==null) return;
            switch(line)
            {
                case "LOADED":
                    loadedMs=lifetime.ElapsedMilliseconds;
                    Loaded=true;
                    stateChanged(this);
                    return;
                case "READY":
                    if(!sent) return;
                    ReadyMs=selection.ElapsedMilliseconds;
                    Ready=true;
                    stateChanged(this);
                    return;
                case "CLIENT_TLS": Warning="目标拒绝 TLS 连接，请检查证书信任或停止抓包。"; return;
                case "SERVER_TLS": Warning="与服务器的 TLS 连接失败，已保留证书校验。"; return;
                case "DROPPED": Warning="请求过多，已跳过部分记录。"; return;
            }
            if(!sent || !line.StartsWith("ENTRY ",StringComparison.Ordinal)) return;
            if(Pending.Count>=100) { Warning="界面繁忙，已跳过部分记录。"; return; }
            try {
                var parser=new JavaScriptSerializer {MaxJsonLength=CaptureLimits.RecordJson};
                var item=Har.Parse(parser.DeserializeObject(line.Substring(6)),pid);
                if(network!=null)
                    item.Note="窗口 PID "+pid+"，网络服务 PID "+network.Id+"。记录可能来自此实例的其他标签页。";
                Pending.Enqueue(item);
            } catch(Exception) { Warning="有一条记录无法解析，已跳过。"; }
        }
        public void Stop()
        {
            if(Stopping) return;
            Stopping=true;
            try { engine.StandardInput.Close(); } catch(IOException) { } catch(InvalidOperationException) { }
        }
        public void Dispose()
        {
            Stop();
            if(!engine.WaitForExit(4000))
            {
                // Only our own child, using its retained process handle.
                try { engine.Kill(); } catch(InvalidOperationException) { }
                engine.WaitForExit(2000);
            }
            if(engine.HasExited) engine.WaitForExit();
            engine.Dispose();
            target?.Dispose();
            network?.Dispose();
        }
    }
}
