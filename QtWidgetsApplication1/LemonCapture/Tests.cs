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
        static void TestStopLayout(MainWindow window)
        {
            var flags=BindingFlags.Instance|BindingFlags.NonPublic;
            var stop=(Button)typeof(MainWindow).GetField("stop",flags).GetValue(window);
            var header=stop.Parent;
            var original=window.Size;
            int margin=header.ClientSize.Width-stop.Right;
            foreach(int width in new[]{original.Width,window.MinimumSize.Width,original.Width+360}) {
                window.Width=width;
                Check(stop.Visible && header.ClientRectangle.Contains(stop.Bounds) &&
                      margin>0 && header.ClientSize.Width-stop.Right==margin &&
                      header.Controls.OfType<Label>().All(label=>label.Right<stop.Left),
                      "stop button inside header, clear of labels at width "+window.Width);
            }
            window.Size=original;
        }
        static Process IdleTarget()
        {
            return Process.Start(new ProcessStartInfo(Application.ExecutablePath,"--wait-for-eof"){
                UseShellExecute=false,RedirectStandardInput=true,CreateNoWindow=true
            });
        }
        // Called from test_https.py in a temporary directory with a mock OS
        // redirector. The only target is a child created by the test itself.
        static void TestReadyPipe()
        {
            using(var signal=new System.Threading.AutoResetEvent(false))
            using(var engine=new Session(_=>signal.Set()))
            using(var target=IdleTarget()) {
                try {
                    Check(signal.WaitOne(12000) && engine.Loaded && !engine.Ready,"LOADED before forwarding");
                    var watch=Stopwatch.StartNew();
                    engine.SelectTarget(Process.GetProcessById(target.Id),null,watch);
                    engine.Activate();
                    Check(signal.WaitOne(8000) && engine.Ready && engine.WasWarm,"READY after sending PID");
                    Console.WriteLine("WARM READY "+engine.ReadyMs+" ms (mock redirector)");
                    engine.Stop();
                    Check(System.Threading.SpinWait.SpinUntil(()=>engine.Done,5000),"engine stops on pipe close");
                } finally {
                    target.StandardInput.Close();
                    target.WaitForExit(3000);
                }
            }
        }
        static void TestWarmup()
        {
            var flags=BindingFlags.Instance|BindingFlags.NonPublic;
            using(var ui=new MainWindow()) {
                object Field(string name)=>typeof(MainWindow).GetField(name,flags).GetValue(ui);
                void WaitUntil(Func<bool> condition) {
                    var watch=Stopwatch.StartNew();
                    while(!condition() && !ui.IsDisposed && watch.ElapsedMilliseconds<15000) {
                        Application.DoEvents();
                        System.Threading.Thread.Sleep(5);
                    }
                    if(ui.IsDisposed) throw new InvalidOperationException("Warmup test window was closed");
                    if(!condition()) throw new TimeoutException("Warmup timed out: "+Field("phase")+" "+Field("lastState")+" "+Field("standbyNote"));
                }
                ((NotifyIcon)Field("tray")).Visible=false;
                ui.ShowInTaskbar=false;ui.Opacity=0;ui.Show();
                WaitUntil(()=>Field("standby") is Session s && s.Loaded);
                var first=(Session)Field("standby");
                Check(Field("session")==null && !first.Ready && !first.Done &&
                    !((Button)Field("stop")).Enabled,"warmup alone never reports a live session");
                first.Stop();
                WaitUntil(()=>Field("standby")==null);
                var rows=(List<Record>)Field("rows");
                rows.Add(new Record{Url="preserved"});
                // Select a separate process, then cancel before pumping LOADED.
                using(var target=IdleTarget()) {
                    try {
                        typeof(MainWindow).GetMethod("StartTarget",flags).Invoke(ui,new object[]{target.Id});
                        Check(Field("session") is Session active && !active.Ready,"early selection waits for startup");
                        ((Button)Field("stop")).PerformClick();
                        Check(((Session)Field("session")).Stopping,"cancel closes engine input immediately");
                        WaitUntil(()=>Field("session")==null && Field("standby") is Session s && s.Loaded);
                        Check(rows.Count==1 && rows[0].Url=="preserved" && Field("standby")!=first,
                            "cancel preserves old rows and prepares a fresh engine");
                        var next=(Session)Field("standby");
                        next.SelectTarget(Process.GetProcessById(target.Id),null,Stopwatch.StartNew());
                        target.StandardInput.Close();
                        Check(target.WaitForExit(3000),"fixture exited before activation");
                        bool rejected=false;
                        try {next.Activate();} catch(InvalidOperationException) {rejected=true;}
                        Check(rejected && !next.Ready,"exited target rejected before forwarding");
                    } finally {
                        if(!target.HasExited) target.StandardInput.Close();
                    }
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
                TestStopLayout(ui);
                for(int i=0;i<4;i++) {
                    if(i==1) ui.Close();
                    typeof(MainWindow).GetField("nextOffer",flags).SetValue(ui,DateTime.MinValue);
                    typeof(MainWindow).GetMethod("CheckOffer",flags).Invoke(ui,null);
                    WaitUntil(()=>server.IsFaulted || !(bool)Field("checkingOffer"));
                    if(server.IsFaulted) server.GetAwaiter().GetResult();
                    if(i<2) {
                        Check(ui.Visible && starts.Count==i+1 && starts[i]==current.Id &&
                            ((Label)Field("title")).Text.Contains(current.Id.ToString()) &&
                            ((Button)Field("stop")).Enabled && ((Button)Field("stop")).Text=="取消启动" &&
                            !((Button)Field("import")).Enabled && !((Button)Field("pick")).Enabled,
                            "automatic start with visible target and stop control "+(i+1));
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
        static void TestCapacity()
        {
            var parser=new JavaScriptSerializer {MaxJsonLength=CaptureLimits.RecordJson};
            // Worst-case escaping must survive both live parsing and history serialization.
            string body=new string('\u0001',CaptureLimits.Body);
            var record=new Record {Url="https://example.test/large",RequestBody=body,ResponseBody=body};
            Check(CaptureText.Body(body)==body,"4 MiB body boundary retained");
            Check(parser.Deserialize<Record[]>(CaptureHistory.Serialize(new[]{record}))[0].ResponseBody==body,
                "two maximum escaped bodies survive JSON export");
            var folder=Path.Combine(Path.GetTempPath(),"LemonCapture-capacity-"+Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(folder);
            try {
                using(var archive=new AssistedArchive(folder,Guid.NewGuid().ToString("N"))) {
                    archive.Add(record);
                    Check(parser.Deserialize<Record[]>(File.ReadAllText(archive.Commit()))[0].RequestBody==body,
                        "large escaped record survives AI history");
                }
                string path=Path.Combine(folder,"large.har");
                string entry=parser.Serialize(new {request=new {url=record.Url,method="POST",
                    headers=new[]{new {name="Cookie",value=new string('h',65536)}},
                    postData=new {text=new string('x',200000),mimeType="text/plain"}},
                    response=new {status=200}});
                using(var writer=new StreamWriter(path)) {
                    writer.Write("{\"log\":{\"entries\":[");
                    for(int i=0;i<130;i++) {if(i>0) writer.Write(',');writer.Write(entry);}
                    writer.Write("]}}");
                }
                var imported=Har.Read(path);
                Check(new FileInfo(path).Length>24*1024*1024 && imported.Count==130 &&
                    imported[0].RequestBody.Length==200000 && imported[0].RequestHeaders.Contains(new string('h',65536)),
                    "HAR above old file, body, header and character limits imports");
                using(var stream=new FileStream(path,FileMode.Create)) stream.SetLength((long)CaptureLimits.HarBytes+1);
                bool rejected=false;
                try {Har.Read(path);} catch(InvalidDataException) {rejected=true;}
                Check(rejected,"HAR above 256 MiB rejected before reading");
            } finally {Directory.Delete(folder,true);}
            using(var window=new MainWindow(_=>{})) {
                var flags=BindingFlags.Instance|BindingFlags.NonPublic;
                var add=typeof(MainWindow).GetMethod("Add",flags);
                var rows=(List<Record>)typeof(MainWindow).GetField("rows",flags).GetValue(window);
                for(int i=0;i<CaptureLimits.Records+1;i++) add.Invoke(window,new object[]{new Record {Url=i.ToString()}});
                Check(rows.Count==CaptureLimits.Records && rows[0].Url=="1","30000 rows retained, oldest evicted at boundary");
                var watch=Stopwatch.StartNew();
                typeof(MainWindow).GetMethod("RefreshRows",flags).Invoke(window,null);
                var visible=(Record[])typeof(MainWindow).GetMethod("FilteredRecords",flags).Invoke(window,null);
                Check(visible.Length==CaptureLimits.Records && visible[0].Url=="1",
                    "30000 rows available to filtered export in "+watch.ElapsedMilliseconds+" ms");
                typeof(MainWindow).GetMethod("ClearRows",flags).Invoke(window,null);
                int retained=CaptureLimits.RetainedCharacters/record.Size;
                for(int i=0;i<retained+1;i++) add.Invoke(window,new object[]{record});
                Check(rows.Count==retained && rows.Count>1,"80 million character retention boundary");
            }
        }
        [STAThread] public static int Main(string[] args)
        {
            try {
                Windows.SetProcessDPIAware();
                Application.EnableVisualStyles();
                if(args.Length>0 && args[0]=="--target") return Target();
                if(args.Length==1 && args[0]=="--wait-for-eof") {Console.ReadLine();return 0;}
                if(args.Length==1 && args[0]=="--check-ready-pipe") {TestReadyPipe();return 0;}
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
                TestWarmup();
                Check(MainWindow.CaptureStatus(0,null).Contains("抓包已就绪"),"ready for the first request");
                Check(MainWindow.CaptureStatus(3,null).Contains("3"),"captured request count");
                Check(MainWindow.CaptureStatus(0,"TLS 失败").Contains("TLS 失败"),"TLS warning visible before first request");
                foreach(var body in new[]{"page=1&password=private&%74oken=a%2Bb&flag",
                    " {\"code\":123456,\"password\":\"private\",\"nested\":[{\"token\":\"private\"}],\"n\":1.2300} \r\n",
                    "{\"password\":\"unfinished", "<token>private</token>", "plain private", " \r\n"})
                    Check(CaptureText.Body(body)==body,"body text preserved verbatim");
                Check(!CaptureText.Body(new string('x',CaptureLimits.Body+1)).Contains("xxx"),"large payload skipped");
                var js=new JavaScriptSerializer();
                var obj=new {
                    startedDateTime="2026-12-15T07:00:00.123", time=48,
                    request=new {url="https://user:pass@example.test/demo?%74oken=private&flag#private", method="POST",
                        headers=new[]{new {name="Authorization",value="private"},new {name="Cookie",value="session=private"},
                            new {name="X-Custom",value="private"},new {name="X-Request-Id",value="test-42"}},
                        postData=new {text="{\"batch\":7,\"password\":\"private\"}",mimeType="application/json"}},
                    response=new {status=200,headers=new[]{new {name="Set-Cookie",value="private"}},
                        content=new {text="{\"result\":[{\"token\":\"private\",\"message\":\"已完成\"}]}",mimeType="application/json"}}
                };
                var live=Har.Parse(js.DeserializeObject(js.Serialize(obj)),42);
                Check(live.Url==obj.request.url && live.RequestBody==obj.request.postData.text &&
                    live.ResponseBody==obj.response.content.text,"live URL and body values unchanged");
                foreach(var header in obj.request.headers)
                    Check(live.RequestHeaders.Contains(header.name+": "+header.value),"request header value retained");
                Check(live.ResponseHeaders.Contains("Set-Cookie: private"),"response cookie retained");
                var folder=Path.Combine(Path.GetTempPath(),"LemonCapture-"+Guid.NewGuid().ToString("N"));
                string id=Guid.NewGuid().ToString("N");
                TestCapacity();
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
                    for(int i=1;i<CaptureLimits.Records+1;++i) archive.Add(live);
                    Check(Directory.GetFiles(folder,"*.json").Length==1,"pending history not listed");
                    automated=archive.Commit();
                }
                var exported=File.ReadAllText(automated);
                Check(new JavaScriptSerializer{MaxJsonLength=CaptureLimits.ExportJson}.DeserializeObject(exported) is object[] result && result.Length==CaptureLimits.Records+1,
                    "AI archive survives UI retention limit");
                Check(js.Deserialize<Record[]>(File.ReadAllText(manual))[0].RequestBody==obj.request.postData.text &&
                    new JavaScriptSerializer{MaxJsonLength=CaptureLimits.ExportJson}.Deserialize<Record[]>(exported)[CaptureLimits.Records].ResponseBody==obj.response.content.text,
                    "manual and AI history preserve body values");
                File.Delete(manual);File.Delete(automated);Directory.Delete(folder);
                Check(live.Pid==42 && live.Matches("batch") && live.Matches("已完成") && live.Matches("POST"),"live HTTPS entry and body filter");
                string path=Path.GetTempFileName();
                try {
                    File.WriteAllText(path,js.Serialize(new {log=new {entries=new[]{obj}}}));
                    var file=Har.Read(path);
                    Check(file.Count==1 && file[0].ResponseBody==live.ResponseBody,"HAR and live consistent");
                    Check(file[0].Url==obj.request.url && file[0].RequestHeaders==live.RequestHeaders &&
                        file[0].ResponseHeaders==live.ResponseHeaders && file[0].RequestBody==obj.request.postData.text,
                        "HAR URL, headers and body remain unredacted");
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
