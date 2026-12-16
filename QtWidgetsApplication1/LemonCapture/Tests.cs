using System;
using System.IO;
using System.IO.Pipes;
using System.Threading.Tasks;
using System.Text;
using System.Linq;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using System.Drawing;
using System.Reflection;
using System.Collections.Generic;
using System.Diagnostics;
using System.Runtime.InteropServices;

namespace LemonCapture
{
    static class Tests
    {
        static void Check(bool ok,string name)
        {
            if(!ok) throw new Exception(name);
            Console.WriteLine("PASS "+name);
        }
        [DllImport("user32.dll")]
        static extern IntPtr SendMessage(IntPtr hwnd, int msg, IntPtr key, IntPtr point);
        static int Target()
        {
            using(var target=new Form { ShowInTaskbar=false, TopMost=true, Opacity=0.02,
                StartPosition=FormStartPosition.Manual, FormBorderStyle=FormBorderStyle.None }) {
                var area=Screen.PrimaryScreen.WorkingArea;
                target.Bounds=new Rectangle(area.Right-210,area.Bottom-130,180,100);
                target.Shown+=(s,e)=>Console.WriteLine(target.Handle.ToInt64());
                var guard=new Timer {Interval=10000};
                guard.Tick+=(s,e)=>target.Close();
                guard.Start(); Application.Run(target);
            }
            return 0;
        }
        static void TestPicker(MainWindow window,List<int> selections)
        {
            var flags=BindingFlags.Instance|BindingFlags.NonPublic;
            object Field(string name)=>typeof(MainWindow).GetField(name,flags).GetValue(window);
            var button=(Button)Field("pick");
            var border=(Highlight)Field("mark");
            var start=new ProcessStartInfo(Application.ExecutablePath,"--target") {
                UseShellExecute=false,RedirectStandardOutput=true,CreateNoWindow=true
            };
            using(var target=Process.Start(start)) {
                var hwnd=new IntPtr(long.Parse(target.StandardOutput.ReadLine()));
                try {
                    Application.DoEvents();
                    var rect=Windows.Bounds(hwnd);
                    var point=new Point(rect.Left+rect.Width/2,rect.Top+rect.Height/2);
                    Check(Windows.WindowFromPoint(point)==hwnd,"separate process at drop point");
                    SendMessage(button.Handle,0x201,(IntPtr)1,(IntPtr)0x000c000c);
                    Check(button.Capture && (bool)Field("dragging"),"picker starts");
                    var pt=button.PointToClient(point);
                    var coords=(IntPtr)((pt.Y<<16)|(pt.X&65535));
                    SendMessage(button.Handle,0x200,(IntPtr)1,coords);
                    Application.DoEvents();
                    Check((int)Field("candidate")==target.Id,"outside target PID");
                    Check(button.Capture && (bool)Field("dragging"),"picker stays active outside");
                    Check(border.Visible && border.Bounds==Windows.Bounds(hwnd),"outside highlight aligned");
                    Check(Cursor.Current==Cursors.Cross,"crosshair cursor outside");
                    SendMessage(button.Handle,0x202,IntPtr.Zero,coords);
                    Application.DoEvents();
                    Check(selections.SequenceEqual(new[]{target.Id}),"release selects only the external PID");
                    Check(!border.Visible && !button.Capture && !(bool)Field("dragging"),"release cleans up picker");
                    SendMessage(button.Handle,0x201,(IntPtr)1,(IntPtr)0x000c000c);
                    SendMessage(button.Handle,0x200,(IntPtr)1,coords);
                    Application.DoEvents();
                    Check(button.Capture && border.Visible,"second drag stays active");
                    typeof(Control).GetMethod("OnKeyDown",flags).Invoke(window,new object[]{new KeyEventArgs(Keys.Escape)});
                    SendMessage(button.Handle,0x202,IntPtr.Zero,coords);
                    Application.DoEvents();
                    Check(!border.Visible && !button.Capture && selections.Count==1,"Escape cancels without choosing");
                } finally {
                    typeof(MainWindow).GetMethod("CancelPick",flags).Invoke(window,null);
                    SendMessage(hwnd,0x10,IntPtr.Zero,IntPtr.Zero);
                    target.WaitForExit(3000);
                }
            }
        }
        static void TestDesktop()
        {
            Check(DesktopLink.Connect(Array.Empty<string>())==null,"standalone window ignores assisted requests");
            Check(DesktopLink.IsDesktopPath(@"D:\dev\LemonCapture\bin\",@"D:\dev\Release\QtWidgetsApplication1.exe") &&
                  DesktopLink.IsDesktopPath(@"D:\app\LemonCapture\",@"D:\app\QtWidgetsApplication1.exe") &&
                  !DesktopLink.IsDesktopPath(@"D:\app\LemonCapture\",@"D:\other\QtWidgetsApplication1.exe"),"only paired installation can send work");
            string pipe="LemonCapture.Test."+Guid.NewGuid().ToString("N");
            var starts=new List<int>();
            using(var current=Process.GetCurrentProcess())
            using(var link=new DesktopLink(Process.GetCurrentProcess(),pipe))
            using(var ui=new MainWindow(starts.Add,link)) {
                var flags=BindingFlags.Instance|BindingFlags.NonPublic;
                object Field(string key)=>typeof(MainWindow).GetField(key,flags).GetValue(ui);
                void WaitUntil(Func<bool> ready) {
                    var watch=Stopwatch.StartNew();
                    while(!ready() && watch.ElapsedMilliseconds<5000) {
                        Application.DoEvents();
                        System.Threading.Thread.Sleep(5);
                    }
                    if(!ready()) throw new TimeoutException("Test pipe did not finish.");
                }
                var server=Task.Run(()=>{
                    var json=new JavaScriptSerializer();
                    using(var stream=new NamedPipeServerStream(pipe,PipeDirection.InOut,1,PipeTransmissionMode.Byte,PipeOptions.Asynchronous)) {
                        if(!stream.WaitForConnectionAsync().Wait(5000)) throw new TimeoutException("Missing tray poll");
                        var line=new StreamReader(stream,Encoding.UTF8).ReadLine();
                        Check((string)json.Deserialize<Dictionary<string,object>>(line)["action"]=="available","idle tray polls desktop");
                        var response=Encoding.UTF8.GetBytes(json.Serialize(new {ok=true,data=new {restore=true}})+"\n");
                        stream.Write(response,0,response.Length);
                    }
                    for(int attempt=0;attempt<4;attempt++) {
                        var id=Guid.NewGuid().ToString("N");
                        string birth=(current.StartTime.ToFileTimeUtc()+(attempt==2?1:0)).ToString();
                        foreach(string step in new[]{"available","starting",attempt==2?"failed":"cancelled"}) {
                            using(var stream=new NamedPipeServerStream(pipe,PipeDirection.InOut,1,PipeTransmissionMode.Byte,PipeOptions.Asynchronous)) {
                                if(!stream.WaitForConnectionAsync().Wait(5000)) throw new TimeoutException("Missing "+step);
                                var line=new StreamReader(stream,Encoding.UTF8).ReadLine();
                                var obj=json.Deserialize<Dictionary<string,object>>(line);
                                if(step=="available" ? (string)obj["action"]!="available" :
                                   (string)obj["id"]!=id || (string)obj["state"]!=step)
                                    throw new InvalidDataException("Unexpected step: "+line);
                                object data=step=="available" ? (object)new {id,pid=current.Id,birth} : new {stop=attempt==3};
                                var response=Encoding.UTF8.GetBytes(json.Serialize(new {ok=true,data})+"\n");
                                stream.Write(response,0,response.Length);
                            }
                        }
                    }
                });
                ((Timer)Field("pulse")).Stop();
                typeof(MainWindow).GetField("trayHintShown",flags).SetValue(ui,true);
                ui.ShowInTaskbar=false;ui.Opacity=0;ui.Show();
                var tray=(NotifyIcon)Field("tray");
                var menu=tray.ContextMenuStrip;
                ui.Close();
                Check(!ui.Visible && !ui.IsDisposed && tray.Visible && !menu.Items[1].Enabled,"close to tray keeps idle window alive");
                WaitUntil(()=>(DateTime)Field("nextOffer")!=DateTime.MinValue);
                WaitUntil(()=>!(bool)Field("checkingOffer"));
                Check(ui.Visible && Field("request")==null,"desktop restores tray without starting a capture");
                for(int i=0;i<4;i++) {
                    if(i==1) ui.Close();
                    typeof(MainWindow).GetField("nextOffer",flags).SetValue(ui,DateTime.MinValue);
                    typeof(MainWindow).GetMethod("CheckOffer",flags).Invoke(ui,null);
                    WaitUntil(()=>server.IsFaulted || !(bool)Field("checkingOffer"));
                    if(server.IsFaulted) server.GetAwaiter().GetResult();
                    if(i<2) {
                        Check(ui.Visible && starts.Count==i+1 && starts[i]==current.Id &&
                            ((Label)Field("title")).Text.Contains(current.Id.ToString()) &&
                            ((Button)Field("stop")).Enabled,"automatic start with visible target and stop control "+(i+1));
                        var pending=Field("request");
                        ui.Close();
                        Check(!ui.Visible && tray.Visible && menu.Items[1].Enabled && Field("request")==pending &&
                              tray.Text.Contains(current.Id.ToString()),"close preserves request and tray status");
                        if(i==0) {
                            menu.Items[0].PerformClick();
                            Check(ui.Visible,"tray restores original window");
                            ((Button)Field("stop")).PerformClick();
                        } else {
                            menu.Items[1].PerformClick();
                            Check(!ui.Visible && Field("request")==null && !menu.Items[1].Enabled,"tray stop leaves tool running");
                        }
                    } else Check(starts.Count==2 && Field("request")==null,i==2?"PID reuse rejected":"cancel before engine startup");
                    WaitUntil(()=>!(bool)Field("finishing"));
                }
                WaitUntil(()=>server.IsCompleted);
                server.GetAwaiter().GetResult();
                ui.Close();
                menu.Items[3].PerformClick();
                Check(ui.IsDisposed && !tray.Visible,"explicit exit removes tray icon");
            }
        }
        [STAThread] public static int Main(string[] args)
        {
            try {
                Windows.SetProcessDPIAware();
                Application.EnableVisualStyles();
                if(args.Length>0 && args[0]=="--target") return Target();
                if(args.Length==2 && args[0]=="--check-chrome") {
                    using(var root=Process.GetProcessById(int.Parse(args[1]))) {
                        using(var child=Session.BrowserNetworkService(root)) {
                            Console.WriteLine("Window PID "+root.Id+"  Network PID "+(child?.Id.ToString()??"none"));
                            Check(child!=null && child.Id!=root.Id,"Chrome network service in capture scope");
                            Console.WriteLine("Windows trusts engine certificate: "+Session.Trusted());
                        }
                    }
                    return 0;
                }
                Check(Session.IsNetworkService("chrome.exe --type=utility --utility-sub-type=network.mojom.NetworkService --lang=zh-CN"),"recognize Chromium network service");
                Check(!Session.IsNetworkService("chrome.exe --type=renderer --utility-sub-type=network.mojom.NetworkService") &&
                      !Session.IsNetworkService("chrome.exe --type=utility --utility-sub-type=network.mojom.NetworkServiceFake") &&
                      !Session.IsNetworkService(null),"exclude renderers, unrelated processes and missing command lines");
                Check(!Session.IsBrowser("LemonAcctImporter") && Session.IsBrowser("Chrome") && Session.IsBrowser("msedge"),"ordinary applications retain single-process scope");
                Check(MainWindow.CaptureStatus(0,null).Contains("等待"),"idle proxy must report waiting for the first request");
                Check(MainWindow.CaptureStatus(3,null).Contains("3"),"captured request count");
                Check(MainWindow.CaptureStatus(0,"TLS 失败").Contains("TLS 失败"),"TLS warning visible before first request");
                Check(SafeText.Url("https://user:pass@localhost:9901/a?x=7&%74oken=private#private")=="https://localhost:9901/a?x=7&%74oken="+SafeText.Hidden,"URL, userinfo and escaped keys");
                Check(SafeText.Body("page=1&password=private","application/x-www-form-urlencoded")=="page=1&password="+SafeText.Hidden,"form masking");
                Check(SafeText.Header("X-Request-Id","abc")=="abc" && SafeText.Header("Traceparent","xyz")=="xyz","diagnostic headers visible");
                Check(SafeText.Header("Authorization","private")==SafeText.Hidden && SafeText.Header("Cookie","private")==SafeText.Hidden,"credential headers stay protected");
                Check(!SafeText.Body(new string('x',140000),"text/plain").Contains("xxx"),"large payload skipped");
                Check(SafeText.Body("{\"code\":500,\"message\":\"failure\"}","application/json").Contains("500"),"business error code retained");
                var js=new JavaScriptSerializer();
                var obj=new {
                    startedDateTime="2026-12-15T07:00:00.123", time=48,
                    request=new {url="https://example.test/demo?token=private", method="POST",
                        headers=new[]{new {name="Authorization",value="private"}},
                        postData=new {text="{\"batch\":7,\"password\":\"private\"}",mimeType="application/json"}},
                    response=new {status=200,headers=new[]{new {name="Set-Cookie",value="private"}},
                        content=new {text="{\"result\":[{\"token\":\"private\",\"message\":\"已完成\"}]}",mimeType="application/json"}}
                };
                var live=Har.Parse(js.DeserializeObject(js.Serialize(obj)),42);
                var folder=Path.Combine(Path.GetTempPath(),"LemonCapture-"+Guid.NewGuid().ToString("N"));
                string id=Guid.NewGuid().ToString("N");
                TestDesktop();
                string manual=CaptureHistory.Save(folder,CaptureHistory.Serialize(new[]{live}));
                string automated;
                using(var archive=new AssistedArchive(folder,id)) {
                    Check(archive.PublishLength()==0,"empty live preview");
                    archive.Add(live);
                    var flushed=archive.PublishLength();
                    using(var reader=new FileStream(Path.Combine(folder,"ai-"+id+".json.tmp"),FileMode.Open,FileAccess.Read,FileShare.ReadWrite|FileShare.Delete)) {
                        Check(reader.Length==flushed && flushed>0,"flushed byte count visible to desktop");
                        var buf=new byte[flushed];
                        Check(reader.Read(buf,0,buf.Length)==buf.Length &&
                            ((object[])js.DeserializeObject(System.Text.Encoding.UTF8.GetString(buf)+"]")).Length==1,
                            "live prefix is complete UTF-8 JSON");
                    }
                    for(int i=1;i<3100;++i) archive.Add(live);
                    Check(Directory.GetFiles(folder,"*.json").Length==1,"pending history not listed");
                    automated=archive.Commit();
                }
                var exported=File.ReadAllText(automated);
                Check(new JavaScriptSerializer{MaxJsonLength=8000000}.DeserializeObject(exported) is object[] result && result.Length==3100,
                    "AI archive survives UI retention limit");
                Check(!exported.Contains("private") && !File.ReadAllText(manual).Contains("private"),"history redacted");
                File.Delete(manual);File.Delete(automated);Directory.Delete(folder);
                Check(live.Pid==42 && live.Matches("batch") && live.Matches("已完成") && live.Matches("POST"),"live HTTPS entry and body filter");
                string path=Path.GetTempFileName();
                try {
                    File.WriteAllText(path,js.Serialize(new {log=new {entries=new[]{obj}}}));
                    var file=Har.Read(path);
                    Check(file.Count==1 && file[0].ResponseBody==live.ResponseBody,"HAR and live consistent");
                    Check(!js.Serialize(new[]{live,file[0]}).Contains("private"),"redacted JSON export");
                } finally { File.Delete(path); }
                var selections=new List<int>();
                using(var window=new MainWindow(selections.Add)) {
                    window.ShowInTaskbar=false;
                    window.Opacity=0;
                    window.Show();
                    Application.DoEvents();
                    var flags=BindingFlags.Instance|BindingFlags.NonPublic;
                    var form=window.GetType();
                    form.GetMethod("Add",flags).Invoke(window,new object[]{live});
                    form.GetMethod("RefreshRows",flags).Invoke(window,null);
                    var grid=(DataGridView)form.GetField("grid",flags).GetValue(window);
                    var search=(TextBox)form.GetField("search",flags).GetValue(window);
                    Check(grid.RowCount==1,"window list");
                    TestPicker(window,selections);
                    search.Text="no-match";Check(grid.RowCount==0,"filter excludes");
                    search.Text="已完成";Check(grid.RowCount==1,"filter response JSON");
                    using(var bitmap=new Bitmap(window.Width,window.Height)) {
                        window.DrawToBitmap(bitmap,new Rectangle(Point.Empty,window.Size));
                        bitmap.Save(Path.Combine(AppDomain.CurrentDomain.BaseDirectory,"preview.png"));
                    }
                }
                return 0;
            } catch(Exception e) {Console.Error.WriteLine(e);return 1;}
        }
    }
}
