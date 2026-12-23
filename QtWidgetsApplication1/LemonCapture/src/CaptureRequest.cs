using System;
using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Text;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Collections.Generic;
using Microsoft.Win32.SafeHandles;

namespace LemonCapture
{
    internal sealed class CaptureRequest
    {
        internal string Id;
        internal int Pid;
        internal long Birth;

        internal static CaptureRequest Parse(Dictionary<string,object> data)
        {
            if(!Guid.TryParseExact(data["id"] as string,"N",out Guid id) ||
               !(data["pid"] is int pid) || pid<=4 ||
               !long.TryParse(data["birth"] as string,out long birth) || birth<=0)
                throw new InvalidDataException("无效的工作助手请求。");
            return new CaptureRequest {Id=id.ToString("N"),Pid=pid,Birth=birth};
        }
    }

    // One elevated window is paired with one desktop process. A standalone
    // window never accepts automatic requests from a local pipe.
    internal sealed class DesktopLink : IDisposable
    {
        readonly Process desktop;
        readonly string pipeName;
        internal event Action RestoreRequested;
        internal event Action<string> ExportFilteredRequested;
        internal Task ReportExport(string ticket,string id,int count)
        {
            return Send(new {protocolVersion=1,action="filtered-result",ticket,id,count});
        }
        internal DesktopLink(Process desktop,string pipeName)
        {
            this.desktop=desktop;
            this.pipeName=pipeName;
        }
        internal bool Exited {get {return desktop.HasExited;}}
        public void Dispose() { desktop.Dispose(); }

        internal static DesktopLink Connect(string[] args)
        {
            if(args.Length==0) return null;
            if(args.Length!=2 || args[0]!="--desktop" || !int.TryParse(args[1],out int pid) || pid<=4)
                throw new ArgumentException("无效的工作助手启动参数。");
            var owner=Process.GetProcessById(pid);
            try {
                using(var current=Process.GetCurrentProcess())
                using(var identity=WindowsIdentity.GetCurrent()) {
                    if(!new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator) ||
                       owner.HasExited || owner.SessionId!=current.SessionId || owner.StartTime>current.StartTime ||
                       !IsDesktopPath(AppDomain.CurrentDomain.BaseDirectory,owner.MainModule.FileName))
                        throw new ArgumentException("请从当前工作助手打开网络抓包。");
                    return new DesktopLink(owner,"LemonWorkTool.Capture.v1."+identity.User.Value);
                }
            } catch { owner.Dispose(); throw; }
        }
        internal static bool IsDesktopPath(string folder,string path)
        {
            foreach(string relative in new[]{@"..",@"..\..\Release",@"..\..\Debug"}) {
                var expected=Path.GetFullPath(Path.Combine(folder,relative,"QtWidgetsApplication1.exe"));
                if(string.Equals(expected,path,StringComparison.OrdinalIgnoreCase)) return true;
            }
            return false;
        }

        internal async Task<CaptureRequest> Offer(bool busy)
        {
            var data=await Send(new {protocolVersion=1,action="available",idle=true,busy}).ConfigureAwait(false);
            if(data==null || !data.ContainsKey("id")) return null;
            return CaptureRequest.Parse(data);
        }
        internal async Task<bool> Report(CaptureRequest request,string state,int count,long length=0)
        {
            var data=await Send(new {protocolVersion=1,action="progress",id=request.Id,state,count,bytes=length.ToString()}).ConfigureAwait(false);
            return data==null || data["stop"] is true;
        }
        async Task<Dictionary<string,object>> Send(object payload)
        {
            var serializer=new JavaScriptSerializer();
            var message=serializer.Serialize(payload)+"\n";
            using(var pipe=new NamedPipeClientStream(".",pipeName,PipeDirection.InOut,
                PipeOptions.Asynchronous,TokenImpersonationLevel.Identification))
            {
                var operation=Exchange(pipe,Encoding.UTF8.GetBytes(message));
                // Resume on the calling UI thread for window activation.
                if(await Task.WhenAny(operation,Task.Delay(2200))!=operation)
                    throw new TimeoutException();
                var answer=serializer.Deserialize<Dictionary<string,object>>(await operation);
                if(!(answer["ok"] is true)) return null;
                var data=(Dictionary<string,object>)answer["data"];
                if(data.TryGetValue("restore",out object restore) && restore is true) RestoreRequested?.Invoke();
                if(data.TryGetValue("exportFiltered",out object ticket) && Guid.TryParseExact(ticket as string,"N",out Guid parsed))
                    ExportFilteredRequested?.Invoke(parsed.ToString("N"));
                return data;
            }
        }

        [DllImport("kernel32.dll")]
        static extern bool GetNamedPipeServerProcessId(SafePipeHandle pipe,out uint pid);

        async Task<string> Exchange(NamedPipeClientStream pipe,byte[] message)
        {
            await pipe.ConnectAsync(1200).ConfigureAwait(false);
            if(!GetNamedPipeServerProcessId(pipe.SafePipeHandle,out uint pid) || pid!=desktop.Id || Exited)
                throw new IOException("工作助手进程已变化。");
            await pipe.WriteAsync(message,0,message.Length).ConfigureAwait(false);
            var buffer=new byte[4096];
            int n=0;
            while(n<buffer.Length) {
                int read=await pipe.ReadAsync(buffer,n,buffer.Length-n).ConfigureAwait(false);
                if(read==0) break;
                n+=read;
                if(buffer[n-1]=='\n') return Encoding.UTF8.GetString(buffer,0,n);
            }
            throw new InvalidDataException();
        }
    }

    internal static class CaptureHistory
    {
        internal static string Folder {
            get {return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),"LemonCapture","History");}
        }
        internal static string Serialize(Record[] data)
        {
            return new JavaScriptSerializer {MaxJsonLength=CaptureLimits.ExportJson}.Serialize(data);
        }
        internal static void Prepare(string folder)
        {
            Directory.CreateDirectory(folder);
            var dir=new DirectoryInfo(folder);
            if(((dir.Attributes|dir.Parent.Attributes)&FileAttributes.ReparsePoint)!=0)
                throw new IOException("历史目录不能是链接。");
        }
        internal static string Save(string folder,string json)
        {
            Prepare(folder);
            string name="manual-"+Guid.NewGuid().ToString("N");
            string path=Path.Combine(folder,name+".json");
            string temp=Path.Combine(folder,Guid.NewGuid().ToString("N")+".tmp");
            bool created=false;
            try {
                using(var stream=new FileStream(temp,FileMode.CreateNew,FileAccess.Write,FileShare.None)) {
                    created=true;
                    using(var writer=new StreamWriter(stream,new UTF8Encoding(false))) writer.Write(json);
                }
                File.Move(temp,path);
            } finally {if(created && File.Exists(temp)) File.Delete(temp);}
            return path;
        }
    }

    // Append already-filtered records before the bounded UI evicts them.
    internal sealed class AssistedArchive : IDisposable
    {
        readonly string temp;
        readonly string path;
        readonly StreamWriter output;
        readonly JavaScriptSerializer serializer=new JavaScriptSerializer {MaxJsonLength=CaptureLimits.RecordJson};
        internal int Count {get;private set;}
        bool committed;
        internal AssistedArchive(string folder,string id)
        {
            CaptureHistory.Prepare(folder);
            path=Path.Combine(folder,"ai-"+Guid.ParseExact(id,"N").ToString("N")+".json");
            temp=path+".tmp";
            output=new StreamWriter(new FileStream(temp,FileMode.CreateNew,FileAccess.Write,FileShare.Read|FileShare.Delete),new UTF8Encoding(false));
        }
        internal long PublishLength()
        {
            output.Flush();
            return output.BaseStream.Position;
        }
        internal void Add(Record record)
        {
            output.Write(Count==0?"[":",\n");
            output.Write(serializer.Serialize(record));
            Count++;
        }
        internal string Commit()
        {
            output.Write(Count==0?"[]":"]");
            output.Dispose();
            File.Move(temp,path);
            committed=true;
            return path;
        }
        public void Dispose()
        {
            output.Dispose();
            if(!committed && File.Exists(temp)) File.Delete(temp);
        }
    }
}
