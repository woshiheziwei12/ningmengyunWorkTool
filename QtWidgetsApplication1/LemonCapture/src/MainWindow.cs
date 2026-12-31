using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Security.Principal;
using System.Text;
using System.Windows.Forms;
using System.Threading.Tasks;

namespace LemonCapture
{
    internal sealed class MainWindow : Form
    {
        static readonly Color Navy=Color.FromArgb(23,42,66), Teal=Color.FromArgb(0,119,109);
        static readonly Color Blue=Color.FromArgb(43,99,155);
        static readonly Color DisabledText=Color.FromArgb(64,83,104);
        static readonly Color Info=Color.FromArgb(186,214,225), Waiting=Color.FromArgb(255,213,132),
            ReadyColor=Color.FromArgb(116,240,190);
        readonly ToolTip startupInfo=new ToolTip();
        readonly Label title=new Label(), state=new Label(), foot=new Label();
        readonly TextBox search=new TextBox();
        readonly Button pick=new Button(), stop=new Button(), import=new Button();
        readonly DataGridView grid=new DataGridView();
        readonly List<Record> rows=new List<Record>();
        readonly TabControl details=new TabControl();
        readonly Highlight mark=new Highlight();
        readonly Action<int> startTarget;
        readonly Timer pulse=new Timer {Interval=175};
        readonly NotifyIcon tray=new NotifyIcon();
        readonly ContextMenuStrip trayMenu=new ContextMenuStrip();
        readonly ToolStripMenuItem trayStop=new ToolStripMenuItem("停止抓包");
        readonly Icon idleIcon=CaptureIcon(Teal), activeIcon=CaptureIcon(Color.FromArgb(198,55,52));
        bool trayHintShown, exiting;
        readonly int self=Process.GetCurrentProcess().Id;
        Session session, standby;
        readonly bool preheat;
        string standbyNote;
        int candidate, size, evicted;
        bool dragging, refreshing;
        string targetName="未选择目标", lastState="拖动准星选窗，等抓包就绪后再操作。";
        string previousTarget;
        bool waitingForEngine;
        DateTime stopAt;
        CaptureRequest request;
        AssistedArchive archive;
        string phase;
        bool reporting;
        bool checkingOffer, finishing;
        readonly DesktopLink desktop;
        DateTime nextOffer;
        DateTime nextReport;
        [STAThread] static void Main(string[] args)
        {
            Windows.SetProcessDPIAware();
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            DesktopLink link;
            try { link=DesktopLink.Connect(args); }
            catch(Exception ex) { MessageBox.Show(ex.Message,"LemonCapture");return; }
            using(link) Application.Run(new MainWindow(null,link));
        }

        static Button ActionButton(string label,Color color,EventHandler action,Button b=null)
        {
            b=b??new Button();
            b.Text=label; b.FlatStyle=FlatStyle.Flat; b.FlatAppearance.BorderSize=0;
            b.BackColor=color; b.ForeColor=Color.White; b.Cursor=Cursors.Hand;
            b.Size=new Size(102,34); b.Margin=new Padding(0,0,9,0);
            b.Paint+=PaintDisabledButton;
            b.Click+=action;
            return b;
        }
        static void PaintDisabledButton(object sender,PaintEventArgs e)
        {
            var button=(Button)sender;
            if(button.Enabled) return;
            // Flat buttons otherwise draw system gray text over the active background.
            var bounds=button.ClientRectangle;
            e.Graphics.Clear(Color.FromArgb(224,232,241));
            ControlPaint.DrawBorder(e.Graphics,bounds,Color.FromArgb(157,175,194),ButtonBorderStyle.Solid);
            bounds.X+=button.Padding.Left;
            bounds.Width-=button.Padding.Horizontal;
            TextRenderer.DrawText(e.Graphics,button.Text,button.Font,bounds,DisabledText,
                TextFormatFlags.HorizontalCenter|TextFormatFlags.VerticalCenter|TextFormatFlags.SingleLine);
        }
        internal MainWindow(Action<int> startTarget=null,DesktopLink link=null)
        {
            desktop=link;
            preheat=startTarget==null;
            this.startTarget=startTarget??StartTarget;
            Text="LemonCapture   ·   网络调试";
            using(var identity=WindowsIdentity.GetCurrent())
                if(new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator))
                    Text+="   ·   管理员";
            if(desktop!=null) {
                Text+="   ·   工作助手已授权";
                desktop.RestoreRequested+=RestoreWindow;
                desktop.ExportFilteredRequested+=ExportFiltered;
            }
            Text+="   ·   关闭窗口收起到托盘";
            Icon=idleIcon;
            trayMenu.Items.Add("打开抓包窗口",null,(s,e)=>RestoreWindow());
            trayStop.Click+=(s,e)=>Stop();
            trayMenu.Items.Add(trayStop);
            trayMenu.Items.Add(new ToolStripSeparator());
            trayMenu.Items.Add("退出抓包工具",null,(s,e)=>ExitTool());
            tray.ContextMenuStrip=trayMenu;
            tray.MouseClick+=(s,e)=>{if(e.Button==MouseButtons.Left) RestoreWindow();};
            tray.BalloonTipClicked+=(s,e)=>RestoreWindow();
            Font=new Font("Microsoft YaHei UI",9.5f);
            AutoScaleMode=AutoScaleMode.Dpi; AutoScaleDimensions=new SizeF(96,96);
            ClientSize=new Size(1070,720);
            MinimumSize=new Size(1000,600);
            StartPosition=FormStartPosition.CenterScreen;
            BackColor=Color.FromArgb(244,247,250); ForeColor=Navy;
            // Establish the design width before WinForms computes right anchor distances.
            var top=new Panel {Dock=DockStyle.Top,Width=ClientSize.Width,Height=96,BackColor=Navy};
            ActionButton("拖动选窗",Teal,null,pick);
            pick.Size=new Size(115,58); pick.Location=new Point(20,19);
            pick.Padding=new Padding(28,0,0,0); pick.Cursor=Cursors.Cross;
            pick.Paint+=(s,e)=>{
                if(request!=null) return;
                var g=e.Graphics;
                g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
                float scale=pick.Height/58f;
                g.ScaleTransform(scale,scale);
                using(var pen=new Pen(pick.Enabled?Color.White:DisabledText,1.8f)) {
                    g.DrawEllipse(pen,15,19,20,20);g.DrawEllipse(pen,22,26,6,6);
                    g.DrawLine(pen,25,14,25,22);g.DrawLine(pen,25,36,25,44);
                    g.DrawLine(pen,10,29,18,29);g.DrawLine(pen,32,29,40,29);
                }
            };
            pick.MouseDown+=BeginPick; pick.MouseMove+=MovePick; pick.MouseUp+=FinishPick;
            pick.MouseCaptureChanged+=(s,e)=>{
                if(dragging && !pick.Capture && IsHandleCreated)
                    BeginInvoke(new Action(()=>{if(dragging && !pick.Capture) CancelPick();}));
            };
            KeyPreview=true;
            KeyDown+=(s,e)=>{if(e.KeyCode==Keys.Escape && dragging) CancelPick();};
            title.Font=new Font(Font.FontFamily,14f,FontStyle.Bold);
            title.SetBounds(155,16,740,34);state.SetBounds(157,55,755,28);
            foreach(var l in new[]{title,state}) {
                l.AutoEllipsis=true; l.Anchor=AnchorStyles.Top|AnchorStyles.Left|AnchorStyles.Right;
                l.ForeColor=l==title?Color.White:Color.FromArgb(186,214,225);
            }
            ActionButton("停止抓包",Color.FromArgb(196,48,56),(s,e)=>Stop(),stop);
            stop.Location=new Point(top.ClientSize.Width-stop.Width-20,(top.Height-stop.Height)/2);
            stop.Anchor=AnchorStyles.Top|AnchorStyles.Right;stop.Enabled=false;
            top.Controls.AddRange(new Control[]{pick,title,state,stop});
            var bar=new FlowLayoutPanel {Dock=DockStyle.Top,Height=62,Padding=new Padding(20,14,0,0),WrapContents=false};
            search.Width=180; search.Margin=new Padding(0,5,15,0);
            search.TextChanged+=(s,e)=>RefreshRows();
            bar.Controls.AddRange(new Control[]{
                new Label {Text="搜索",AutoSize=true,Margin=new Padding(0,7,8,0)},search,
                ActionButton("导出筛选结果",Teal,Export),
                ActionButton("导入 HAR",Blue,Import,import),
                ActionButton("清空",Blue,(s,e)=>ClearRows()),
                ActionButton("7 天历史",Blue,(s,e)=>OpenHistory()),
                ActionButton("证书说明",Blue,(s,e)=>CertificateHelp())});
            Shown+=(s,e)=>{PrepareEngine();CheckOffer();};
            var split=new SplitContainer {Dock=DockStyle.Fill,Orientation=Orientation.Horizontal,
                Size=new Size(1000,500),SplitterDistance=245,Panel1MinSize=90,Panel2MinSize=110,SplitterWidth=8};
            grid.Dock=DockStyle.Fill; grid.RowHeadersVisible=false;grid.ReadOnly=true;
            grid.MultiSelect=false;grid.SelectionMode=DataGridViewSelectionMode.FullRowSelect;
            grid.AllowUserToAddRows=false;grid.AllowUserToDeleteRows=false;grid.AllowUserToResizeRows=false;
            grid.BackgroundColor=Color.White;grid.BorderStyle=BorderStyle.None;grid.CellBorderStyle=DataGridViewCellBorderStyle.SingleHorizontal;
            grid.GridColor=Color.FromArgb(231,236,241);grid.EnableHeadersVisualStyles=false;
            grid.ColumnHeadersDefaultCellStyle.BackColor=Color.FromArgb(228,236,243);
            grid.ColumnHeadersDefaultCellStyle.ForeColor=Navy;grid.ColumnHeadersHeight=34;grid.RowTemplate.Height=32;
            grid.DefaultCellStyle.SelectionBackColor=Color.FromArgb(210,243,235);
            grid.DefaultCellStyle.SelectionForeColor=Navy;
            foreach(var col in new[]{"时间","来源","方法","状态","请求地址","耗时"}) {
                int index=grid.Columns.Add(col,col);
                grid.Columns[index].SortMode=DataGridViewColumnSortMode.NotSortable;
                grid.Columns[index].Width=index==0?126:index==5?98:77;
            }
            grid.Columns[4].AutoSizeMode=DataGridViewAutoSizeColumnMode.Fill;
            grid.SelectionChanged+=(s,e)=>ShowDetails();
            split.Panel1.Controls.Add(grid);
            details.Dock=DockStyle.Fill;
            foreach(var label in new[]{"概览","请求头","请求正文","响应头","响应正文"}) {
                var page=new TabPage(label);
                page.Controls.Add(new TextBox {Multiline=true,ReadOnly=true,ScrollBars=ScrollBars.Both,WordWrap=false,
                    Dock=DockStyle.Fill,BackColor=Color.White,BorderStyle=BorderStyle.None,Font=new Font("Consolas",11)});
                page.Padding=new Padding(10);page.BackColor=Color.White;details.TabPages.Add(page);
            }
            split.Panel2.Controls.Add(details);
            var main=new Panel {Dock=DockStyle.Fill,Padding=new Padding(20,0,20,0)};
            main.Controls.Add(split);
            foot.Dock=DockStyle.Bottom;foot.Height=38;foot.Padding=new Padding(18,8,0,0);
            Controls.Add(main); Controls.Add(bar); Controls.Add(top); Controls.Add(foot);
            pulse.Tick+=(s,e)=>Poll();pulse.Start();
            UpdateStatus(); RefreshRows();
            tray.Visible=true;
        }
        static Icon CaptureIcon(Color color)
        {
            using(var bitmap=new Bitmap(32,32))
            using(var g=Graphics.FromImage(bitmap))
            using(var brush=new SolidBrush(color))
            using(var pen=new Pen(Color.White,2.5f)) {
                g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
                g.FillEllipse(brush,0,0,32,32);
                g.DrawEllipse(pen,7,7,18,18);
                g.DrawLine(pen,16,3,16,12);g.DrawLine(pen,16,20,16,29);
                g.DrawLine(pen,3,16,12,16);g.DrawLine(pen,20,16,29,16);
                var handle=bitmap.GetHicon();
                try {return (Icon)Icon.FromHandle(handle).Clone();}
                finally {Windows.DestroyIcon(handle);}
            }
        }
        void RestoreWindow()
        {
            if(exiting || IsDisposed || Disposing) return;
            if(!Visible) Show();
            if(WindowState==FormWindowState.Minimized) WindowState=FormWindowState.Normal;
            PrepareEngine();
            Activate();
        }
        void PrepareEngine()
        {
            if(!preheat || exiting || session!=null || standby!=null) return;
            standbyNote=null;
            try {standby=new Session(EngineChanged);}
            catch(Exception) {standbyNote="预热不可用，选窗后重试";}
            UpdateStatus();
        }
        void MaintainStandby()
        {
            if(standby==null) return;
            if(standby.Done) {
                standbyNote=standby.Stopping?"预热已休眠":(standby.Warning??"预热已退出，选窗后重试");
                standby.Dispose();
                standby=null;
                UpdateStatus();
            } else if(standby.Expired && !dragging && request==null && !standby.Stopping) {
                standby.Stop();
                UpdateStatus();
            }
        }
        // Called on the pipe reader thread. Never block it on the UI thread or
        // let a delayed notification activate a newer target.
        void EngineChanged(Session source)
        {
            try {
                BeginInvoke(new Action(()=>{
                    if(IsDisposed || exiting) return;
                    if(source==standby) UpdateStatus();
                    else if(source==session) AdvanceStartup();
                }));
            } catch(InvalidOperationException) { /* Window already closed. */ }
        }
        void AdvanceStartup()
        {
            if(!waitingForEngine || session.Stopping || session.Done) return;
            if(session.Loaded && !session.Ready) {
                try {
                    session.Activate();
                    lastState="正在启动网络转发，请稍候…";
                } catch(Exception err) {
                    session.Warning="无法启动转发  ·  "+err.Message;
                    Stop();
                    return;
                }
            }
            if(session.Ready) {
                waitingForEngine=false;
                ClearRows();search.Clear();phase="running";
                startupInfo.SetToolTip(state,session.Timings);
                lastState=CaptureStatus(0,session.Warning);
                Task.Run(session.SaveTimings);
                nextReport=DateTime.MinValue;
                ReportProgress();
            }
            UpdateStatus();
        }
        void ExitTool()
        {
            if(exiting) return;
            exiting=true;
            Close();
        }
        void OpenHistory()
        {
            try {
                Directory.CreateDirectory(CaptureHistory.Folder);
                Process.Start(new ProcessStartInfo(CaptureHistory.Folder){UseShellExecute=true});
            } catch(Exception err) {foot.Text=err.Message;}
        }
        async void CheckOffer()
        {
            if(desktop==null || checkingOffer || finishing || request!=null || exiting ||
               DateTime.UtcNow<nextOffer) return;
            checkingOffer=true;
            nextOffer=DateTime.UtcNow.AddSeconds(1);
            try {
                var offer=await desktop.Offer(dragging || !Enabled || session!=null);
                if(offer==null) return;
                if(IsDisposed || exiting || !Enabled || request!=null || session!=null || dragging) {
                    NotifyCompletion(offer,"cancelled",0);return;
                }
                RestoreWindow();
                request=offer;
                phase="starting";
                nextReport=DateTime.MinValue;
                targetName="AI 调试    ·    PID "+offer.Pid;
                lastState="正在核对目标进程…";
                UpdateStatus();
                // Recheck cancellation after the window is visible, before launching the engine.
                bool cancelled=await desktop.Report(offer,phase,0);
                if(IsDisposed || request!=offer) return;
                if(cancelled || desktop.Exited || exiting || !Enabled) {Stop();return;}
                using(var target=Process.GetProcessById(offer.Pid)) {
                    if(target.HasExited || target.StartTime.ToFileTimeUtc()!=offer.Birth ||
                       target.SessionId!=Process.GetCurrentProcess().SessionId)
                        throw new InvalidOperationException("目标进程已变化，请重新发起调试。");
                    startTarget(offer.Pid);
                }
            } catch(Exception err) {
                if(IsDisposed) return;
                if(request!=null && session==null) {
                    lastState="无法开始抓包  ·  "+err.Message;
                    FinishRequest("failed");
                } else foot.Text="暂时无法连接工作助手，将重试。";
            }
            finally {checkingOffer=false;}
        }
        async void ReportProgress()
        {
            if(request==null || session==null || reporting || DateTime.UtcNow<nextReport) return;
            reporting=true;
            nextReport=DateTime.UtcNow.AddSeconds(1);
            var work=request;
            try {
                long length=0;
                if(phase=="running" && archive!=null) {
                    try {length=archive.PublishLength();}
                    catch(IOException ex) {Stop();foot.Text=ex.Message;return;}
                }
                bool stopRequested=await desktop.Report(work,phase,archive?.Count??0,length);
                if(request!=work || !stopRequested || IsDisposed) return;
                Stop();
            } catch(Exception) {
                if(!IsDisposed && request==work) {
                    Stop();
                    foot.Text="工作助手连接中断，已请求停止抓包。";
                }
            } finally {reporting=false;}
        }
        void FinishRequest(string result)
        {
            if(request==null) return;
            var work=request;request=null;
            NotifyCompletion(work,result,archive?.Count??0);
            try {archive?.Dispose();} catch(IOException) {foot.Text="请检查历史目录的可用空间和权限。";}
            archive=null;
            if(result=="cancelled" || (result=="failed" && phase=="starting")) targetName="AI 调试未开始";
            UpdateStatus();
        }
        async void NotifyCompletion(CaptureRequest work,string result,int count)
        {
            finishing=true;
            try {await desktop.Report(work,result,count);}
            catch(Exception) { /* History remains available independently of the desktop. */ }
            finally {finishing=false;}
        }
        void CertificateHelp()
        {
            MessageBox.Show(this,"首次启动采集时，引擎在当前用户目录生成本地调试证书文件。程序不会安装证书或更改系统信任。"
                +"\r\n\r\n若目标不信任调试证书，HTTPS 可能失败。请先停止抓包，再决定是否单独授权证书变更。证书固定的应用可能仍不兼容。"
                +"\r\n\r\n公开证书文件"+(File.Exists(Session.Certificate)?"（已生成）":"（未生成）")+"\r\n"+Session.Certificate
                +"\r\n\r\n请勿分享引擎目录或私钥文件。","HTTPS 调试说明");
        }
        void UpdateStatus()
        {
            if (dragging) return;
            title.Text=targetName;
            bool active=session!=null || request!=null;
            bool running=session!=null && phase=="running";
            bool warming=standby!=null && !standby.Loaded && !standby.Stopping;
            string idle=standby==null?standbyNote:standby.Stopping?"预热已休眠":warming?"正在预热":"预热完成";
            state.ForeColor=running && session.Warning==null ? ReadyColor : active || warming ? Waiting : Info;
            state.Text=active ? lastState+(running?"    ·    就绪耗时 "+session.ReadyMs+" ms":"")
                : (idle==null?"":idle+"    ·    ")+lastState;
            pick.Enabled=session==null && request==null;
            pick.Text=request==null?"拖动选窗":"AI 调试";
            pick.Padding=request==null?new Padding(28,0,0,0):Padding.Empty;
            import.Enabled=session==null && request==null;
            stop.Text=active && phase=="starting"?"取消启动":"停止抓包";
            stop.Enabled=session!=null ? !session.Stopping : request!=null;
            trayStop.Text=stop.Text;
            trayStop.Enabled=stop.Enabled;
            var icon=active?activeIcon:idleIcon;
            if(tray.Icon!=icon) tray.Icon=icon;
            string status=!active?"空闲":phase=="saving"?"正在停止":phase=="starting"?"正在启动":"正在抓包";
            string hint="LemonCapture · "+status+(active?" · PID "+(request?.Pid??currentPid):"");
            if(tray.Text!=hint) tray.Text=hint;
        }
        void BeginPick(object sender,MouseEventArgs e)
        {
            if (e.Button!=MouseButtons.Left || session!=null || request!=null) return;
            PrepareEngine();
            dragging=true; candidate=0;pick.Capture=true;
            Cursor.Current=Cursors.Cross;
            state.ForeColor=Info;
            title.Text="将准星拖到目标窗口";state.Text="松开选窗，等抓包就绪后再操作  ·  Esc 取消";
        }
        void MovePick(object sender,MouseEventArgs e)
        {
            if(!dragging) return;
            Cursor.Current=Cursors.Cross;
            var hwnd=Windows.GetAncestor(Windows.WindowFromPoint(pick.PointToScreen(e.Location)),2);
            Windows.GetWindowThreadProcessId(hwnd,out int id);
            if(id==self || id<=4) {candidate=0;mark.Hide();title.Text="将准星拖到目标窗口";state.Text="松开或按 Esc 取消";return;}
            mark.Mark(Windows.Bounds(hwnd));
            if(id==candidate) return;
            try {using(var app=Process.GetProcessById(id)) {
                title.Text=app.ProcessName+".exe    ·    PID "+id;
                state.Text="松开选窗，等抓包就绪后再操作  ·  Esc 取消"
                    +(Session.IsBrowser(app.ProcessName)?"  ·  此浏览器实例的其他标签页和下载也在范围内":"")
                    +(rows.Count>0?"  ·  启动成功后替换列表":"");
                candidate=id;
            }} catch(Exception) {candidate=0;mark.Hide();}
        }
        void CancelPick()
        {
            dragging=false;pick.Capture=false;mark.Hide();UpdateStatus();
            Cursor.Current=Cursors.Default;
        }
        void FinishPick(object sender,MouseEventArgs e)
        {
            if(!dragging || e.Button!=MouseButtons.Left) return;
            MovePick(sender,e);CancelPick();
            if(candidate!=0) startTarget(candidate);
        }
        int currentPid;
        void StartTarget(int pid)
        {
            var elapsed=Stopwatch.StartNew();
            Process app=null,network=null;
            try {
                app=Process.GetProcessById(pid);
                if(request!=null && (app.HasExited || app.StartTime.ToFileTimeUtc()!=request.Birth))
                    throw new InvalidOperationException("目标进程已变化，请重新发起调试。");
                string name=app.ProcessName+".exe    ·    PID "+pid;
                network=Session.BrowserNetworkService(app);
                if(Session.IsBrowser(app.ProcessName) && network==null)
                    throw new InvalidOperationException("找不到此窗口所属的浏览器网络服务。请打开网页后重试，或从开发者工具导出 HAR 后导入。");
                if(network!=null) name+="    ·    网络 PID "+network.Id;
                bool trusted=Session.Trusted();
                if(request!=null) archive=new AssistedArchive(CaptureHistory.Folder,request.Id);
                if(standby!=null && (standby.Done || standby.Stopping)) {
                    standby.Dispose(); standby=null;
                }
                if(standby==null) standby=new Session(EngineChanged);
                standby.SelectTarget(app,network,elapsed);
                session=standby; standby=null; app=null; network=null;
                startupInfo.SetToolTip(state,null);
                currentPid=pid;phase="starting";targetEnded=false;
                previousTarget=targetName; waitingForEngine=true; targetName=name;
                lastState="正在加载调试引擎，请稍候…";
                if(!trusted) foot.Text="Windows 尚未信任调试证书，HTTPS 可能失败。";
                AdvanceStartup();
            } catch(Exception err) { lastState="无法开始抓包  ·  "+err.Message;FinishRequest("failed"); }
            finally {app?.Dispose();network?.Dispose();}
            UpdateStatus();
        }
        bool targetEnded;
        void Stop(bool exited=false)
        {
            if(session==null) {
                if(request!=null) {lastState="已取消本次调试。";FinishRequest("cancelled");}
                return;
            }
            if(session.Stopping) return;
            phase="saving";
            targetEnded=exited;
            session.Stop();stopAt=DateTime.UtcNow;lastState="正在停止…";UpdateStatus();
        }
        internal static string CaptureStatus(int count, string warning)
        {
            if(warning!=null) return "已收到 "+count+" 条    ·    "+warning;
            return count==0 ? "抓包已就绪    ·    可以操作目标窗口，等待首条请求"
                            : "正在抓包    ·    已收到 "+count+" 条 HTTP / HTTPS 记录";
        }
        void Poll()
        {
            if(desktop!=null && desktop.Exited && !exiting) {
                ExitTool();return;
            }
            MaintainStandby();
            CheckOffer();
            ReportProgress();
            if(session==null) return;
            if(!session.Stopping && session.TargetExited) Stop(true);
            bool done=session.Done;
            bool timeout=session.Stopping && (DateTime.UtcNow-stopAt).TotalSeconds>6;
            if(done || timeout) {
                bool started=!waitingForEngine;
                bool stopped=session.Stopping;
                try {session.Dispose();}
                catch(Exception ex) {lastState="停止失败，请检查引擎 PID "+session.EngineId+"  "+ex.Message;UpdateStatus();return;}
                if(waitingForEngine) { targetName=previousTarget; waitingForEngine=false; }
                else Drain();
                lastState=stopped?(started?"已停止，保留当前记录。":session.Warning??"已取消启动，保留当前记录。")
                    :(session.Warning??"启动失败或引擎已退出，请检查 Windows 授权和引擎安装。");
                if(stopped && targetEnded) lastState="目标进程或网络服务已退出。已停止抓包，请重新拖选。";
                session=null;
                if(request!=null) {
                    string outcome=stopped?"completed":"failed";
                    if(!started) outcome=stopped?"cancelled":"failed";
                    else if(archive==null) outcome="failed";
                    else try {
                        string path=archive.Commit();
                        foot.Text="AI 调试记录已保存    ·    "+path;
                    } catch(Exception err) {outcome="failed";foot.Text="保存失败  ·  "+err.Message;}
                    FinishRequest(outcome);
                }
                if(exiting) {Close();return;}
                if(stopped || started) PrepareEngine();
            } else {
                if(waitingForEngine && session.Loaded) AdvanceStartup();
                if(!waitingForEngine) Drain();
                if(!session.Stopping && session.Ready)
                    lastState=CaptureStatus(rows.Count+evicted,session.Warning);
            }
            UpdateStatus();
        }
        void Drain()
        {
            bool changed=false;
            while(session.Pending.TryDequeue(out Record r)) {
                if(archive!=null) {
                    try {archive.Add(r);}
                    catch(Exception err) {
                        try {archive.Dispose();} catch(IOException) {}
                        archive=null;Stop();
                        lastState="历史记录写入失败  ·  "+err.Message;
                    }
                }
                Add(r);changed=true;
            }
            if(changed)RefreshRows();
        }
        void Add(Record r)
        {
            rows.Add(r);size+=r.Size;
            while(rows.Count>CaptureLimits.Records || size>CaptureLimits.RetainedCharacters) {size-=rows[0].Size;rows.RemoveAt(0);evicted++;}
        }
        void ClearRows()
        {
            rows.Clear();size=evicted=0;RefreshRows();
        }
        void RefreshRows()
        {
            var previous=grid.CurrentRow?.Tag;
            int first=grid.FirstDisplayedScrollingRowIndex;
            refreshing=true;grid.SuspendLayout();
            try {
                grid.Rows.Clear();
                var term=search.Text.Trim();
                int selected=0;
                foreach(var r in rows) {
                    if(!r.Matches(term)) continue;
                    string time=r.Time;
                    if (DateTime.TryParse(time,out DateTime dt)) time=dt.ToString("HH:mm:ss.fff");
                    int i=grid.Rows.Add(time,r.Source,r.Method,r.Status,r.Url,r.Duration);
                    grid.Rows[i].Tag=r;
                    if(ReferenceEquals(r,previous)) selected=i;
                    if(r.Status=="失败" || (int.TryParse(r.Status,out int code) && code>=400))
                        grid.Rows[i].Cells[3].Style.ForeColor=Color.Firebrick;
                }
                if(grid.Rows.Count>0) {
                    grid.CurrentCell=grid.Rows[selected].Cells[0];
                    if(first>=0 && first<grid.Rows.Count) grid.FirstDisplayedScrollingRowIndex=first;
                }
            } finally {grid.ResumeLayout();refreshing=false;}
            foot.Text="显示 "+grid.Rows.Count+" / "+rows.Count+" 条    ·    已淘汰 "+evicted+" 条    ·    "
                +(request!=null?"AI 调试结束后自动保存原始字段值":"手动导出会保留 7 天历史副本");
            ShowDetails();
        }
        void ShowDetails()
        {
            if(refreshing) return;
            var r=grid.CurrentRow?.Tag as Record;
            var fields=r==null?new[]{"暂无请求。拖动准星选择窗口，或导入 HAR 文件。","","","",""}:
                new[]{r.Summary,r.RequestHeaders,r.RequestBody,r.ResponseHeaders,r.ResponseBody};
            for(int i=0;i<fields.Length;i++) {
                var box=details.TabPages[i].Controls[0];
                string text=string.IsNullOrEmpty(fields[i])?"（无内容）":fields[i];
                if(box.Text!=text) box.Text=text;
            }
        }
        void Import(object sender,EventArgs e)
        {
            using(var dlg=new OpenFileDialog {Filter="HTTP Archive (*.har)|*.har"}) {
                if(dlg.ShowDialog()!=DialogResult.OK) return;
                try {
                    var data=Har.Read(dlg.FileName);
                    if(rows.Count!=0 && MessageBox.Show(this,"导入将替换当前列表，继续吗？","导入 HAR",MessageBoxButtons.OKCancel)!=DialogResult.OK)return;
                    ClearRows();search.Clear();foreach(var r in data) Add(r); RefreshRows();
                    targetName="HAR    ·    "+Path.GetFileName(dlg.FileName);lastState="离线查看    ·    未启动代理";UpdateStatus();
                } catch(Exception) {MessageBox.Show(this,"请检查 HAR 是否有效，文件上限 256 MiB，最多 30000 条、约 8000 万字符。","导入失败");}
            }
        }
        Record[] FilteredRecords()
        {
            return grid.Rows.Cast<DataGridViewRow>().Select(row=>(Record)row.Tag).ToArray();
        }
        async void ExportFiltered(string ticket)
        {
            if(IsDisposed || exiting) return;
            int count=-1;
            string id="";
            try {
                // Freeze the same rows in the same order as the button, on the UI thread.
                var records=FilteredRecords();
                if(records.Length!=0) {
                    var path=await Task.Run(()=>CaptureHistory.Save(CaptureHistory.Folder,CaptureHistory.Serialize(records)));
                    id=Path.GetFileNameWithoutExtension(path).Substring("manual-".Length);
                }
                count=records.Length;
                if(!IsDisposed) foot.Text=count==0?"当前没有可导出的记录。":"工作助手已导出 "+count+" 条筛选结果到 7 天历史。";
            } catch(Exception) {
                if(!IsDisposed) foot.Text="工作助手导出失败，请检查历史目录。";
            }
            try {await desktop.ReportExport(ticket,id,count);}
            catch(Exception) {if(!IsDisposed) foot.Text="导出结果回传失败，请核对 7 天历史。";}
        }
        void Export(object sender,EventArgs e)
        {
            var records=FilteredRecords();
            if(records.Length==0) { foot.Text="当前没有可导出的记录。";return; }
            using(var dlg=new SaveFileDialog {Filter="分析文件 (*.json)|*.json",FileName="LemonCapture-"+DateTime.Now.ToString("yyyyMMdd-HHmmss")+".json"}) {
                if(dlg.ShowDialog(this)!=DialogResult.OK)return;
                try {
                    string json=CaptureHistory.Serialize(records);
                    File.WriteAllText(dlg.FileName,json,new UTF8Encoding(false));
                    try {CaptureHistory.Save(CaptureHistory.Folder,json);}
                    catch(Exception err) {foot.Text="已导出，历史副本写入失败  ·  "+err.Message;return;}
                    foot.Text="已导出 "+records.Length+" 条    ·    "+dlg.FileName;
                } catch(Exception err) {foot.Text="导出失败  ·  "+err.Message;}
            }
        }
        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if(e.CloseReason==CloseReason.UserClosing) {
                if(!exiting) {
                    e.Cancel=true;
                    if(dragging) CancelPick();
                    Hide();
                    if(!trayHintShown) {
                        trayHintShown=true;
                        tray.ShowBalloonTip(3000,"抓包工具已收起到托盘",
                            (session!=null || request!=null?"当前抓包仍在继续。":"")+"点击图标恢复窗口，右键可停止抓包或退出。",ToolTipIcon.Info);
                    }
                    return;
                }
                if(session!=null) {Stop();e.Cancel=true;return;}
            }
            if(request!=null) FinishRequest("cancelled");
            base.OnFormClosing(e);
        }
        protected override void Dispose(bool disposing)
        {
            if(disposing) {
                if(desktop!=null) {
                    desktop.RestoreRequested-=RestoreWindow;
                    desktop.ExportFilteredRequested-=ExportFiltered;
                }
                pulse.Dispose();tray.Visible=false;tray.Dispose();trayMenu.Dispose();idleIcon.Dispose();activeIcon.Dispose();
                startupInfo.Dispose();mark.Dispose();standby?.Dispose();session?.Dispose();archive?.Dispose();
            }
            base.Dispose(disposing);
        }
    }
}
