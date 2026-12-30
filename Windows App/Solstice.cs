using System.Collections.Generic;
using System.Drawing.Drawing2D;
using System.Drawing.Printing;
using System.Globalization;
using System.Linq;
using System.Net.Http;
using System.Web.Script.Serialization;
// Native Windows controls and charts read the private controller API directly.
using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Net;
using System.Reflection;
using System.Text;
using System.Threading.Tasks;
using System.Windows.Forms;
internal static class Program
{
    // Starts the client or handles the two installer/runtime command-line probes.
    [STAThread]
    private static void Main(string[] args)
    {
        // Keep command-line version output useful to installers and support scripts.
        if (HasArgument(args, "--version"))
        {
            Console.WriteLine(GetVersion());
            return;
        }

        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        Application.Run(new SolsticeWindow(HasArgument(args,"--verify-native"),HasArgument(args,"--verify-desktop"),HasArgument(args,"--basic")));
    }

    // Reads an assembly version supplied by the generated version file during packaging.
    private static string GetVersion()
    {
        // Use the entry assembly instead of duplicating a revision number in source.
        Version version = Assembly.GetEntryAssembly().GetName().Version;
        return version == null ? "0.0.0.0" : version.ToString(3);
    }

    // Matches a command-line switch without depending on its argument order.
    private static bool HasArgument(string[] args, string expected)
    {
        // A null array is unusual but should not make an installer probe fail.
        if (args == null)
            return false;
        // Compare switches ordinally so command-line behavior is deterministic.
        foreach (string arg in args)
            if (string.Equals(arg, expected, StringComparison.OrdinalIgnoreCase))
                return true;
        return false;
    }
}

internal sealed class SolsticeWindow : Form
{
    private const string DefaultControllerUrl = "http://solstice.local/";
    // The application data root is stable across revisions and installer upgrades.
    private readonly string applicationDataRoot = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Solstice Windows");
    private readonly string settingsPath;
    private Uri controllerUri;
    private bool choosingAddress;

    [System.Runtime.InteropServices.DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr window,int attribute,ref int value,int size);
    private readonly Stopwatch startup = Stopwatch.StartNew();

    private WindowsWorkspace workspace;
    private Panel content;
    private bool desktopCheck,closing,closeReady;
    private ToolStripMenuItem workspaceState;
    public SolsticeWindow(bool native,bool check,bool basic)
    {
        AutoScaleMode=AutoScaleMode.None; // Desktop surfaces and child bounds share native pixel coordinates.
        desktopCheck=check;nativeCheck=native||check;
        if(nativeCheck)
        {
            ShowInTaskbar = false;
            Opacity = 0;
            Environment.ExitCode = 2;
            applicationDataRoot = Path.Combine(Path.GetTempPath(), check?"Solstice-Desktop-Check":"Solstice-Native-Check");
        }
        Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        settingsPath = Path.Combine(applicationDataRoot, "controller.txt");
        // Set the product identity used by the taskbar, installer and window chrome.
        Text = "Solstice";
        Name = "SolsticeWindowsClient";
        StartPosition = FormStartPosition.CenterScreen;
        MinimumSize = new Size(990, 670);
        Size = new Size(1280, 820);
        BackColor = Color.FromArgb(12, 13, 15);
        ForeColor = Color.FromArgb(235, 239, 238);
        BuildChrome();
        // Apply the selected private endpoint without performing network work in the constructor.
        controllerUri = LoadControllerUri();

        // Use the native dark caption when the Windows compositor supports it.
        HandleCreated+=delegate{int enabled=1;DwmSetWindowAttribute(Handle,20,ref enabled,4);};
        Recall();
        if(!native&&!basic)rail.Visible=false;
        Shown+=delegate{if(native||basic)Navigate(0,false);else StartWorkspace();};
    }

    // Builds the application toolbar and the disconnected retry surface.
    private void BuildChrome()
    {
        DesktopMenu();
        content = new Panel { Dock = DockStyle.Fill, Margin = Padding.Empty, Padding = Padding.Empty };
        Controls.Add(content);
        content.BringToFront();
        var desktop=new Panel{Dock=DockStyle.Fill};
        var ranges=new FlowLayoutPanel{Anchor=AnchorStyles.Right|AnchorStyles.Top,Width=252,Height=36,FlowDirection=FlowDirection.RightToLeft,WrapContents=false,BackColor=Studio.Canvas};
        readings.Resize+=delegate{ranges.Location=new Point(readings.Width/2-ranges.Width/2,46);};
        foreach(int period in new[]{90,30,7}){
            var range=new RadioButton{Appearance=Appearance.Button,FlatStyle=FlatStyle.Flat,Text=period+" days",Width=72,Height=29,Font=new Font("Segoe UI Semibold",9),TextAlign=ContentAlignment.MiddleCenter,Checked=period==7,BackColor=Studio.Face,ForeColor=Color.White};
            range.FlatAppearance.BorderSize=0;range.FlatAppearance.CheckedBackColor=Color.FromArgb(38,89,80);
            range.CheckedChanged+=delegate{if(range.Checked){readings.Period=period;readings.Invalidate();}};
            ranges.Controls.Add(range);
        }
        desktop.Controls.Add(readings);readings.Controls.Add(ranges);ranges.BringToFront();
        content.Controls.Add(desktop);

        content.Controls.Add(equipment);
        readings.Controls.Add(equipment.Quick);
        readings.Quick=equipment.Quick;
        equipment.OpenRelays+=delegate{Navigate(4,true);equipment.ScrollToRelays();};
        readings.PageRequested+=delegate(int target){Navigate(target,true);};
        equipment.Changed+=delegate{pendingRefresh=readings.Loading;ReadNative();};
    }
    private readonly Equipment equipment=new Equipment();
    private readonly DesktopReadings readings = new DesktopReadings { Dock=DockStyle.Fill };
    private readonly Timer liveTimer = new Timer { Interval=5000 };
    private readonly HttpClient api = new HttpClient(new HttpClientHandler { UseProxy=false,AllowAutoRedirect=false,AutomaticDecompression=DecompressionMethods.GZip }) { Timeout=TimeSpan.FromSeconds(12) };
    private readonly Stack<int> previous=new Stack<int>(), next=new Stack<int>();
    private int section=-1, generation;
    private bool fullscreen, nativeCheck;
    protected override bool ShowWithoutActivation {get{return nativeCheck;}}
    private Rectangle savedBounds;
    private FormWindowState savedState;
    private DateTime calendarDue;
    private bool pendingRefresh;
    private readonly List<Button> links=new List<Button>();
    private readonly Panel rail = new Panel { Dock=DockStyle.Top, Height=66, BackColor=Color.Black };
    private readonly Label connection=new Label { Dock=DockStyle.Bottom,Height=65,ForeColor=Color.FromArgb(151,215,200),TextAlign=ContentAlignment.MiddleCenter };
    private string BoundsFile {get{return Path.Combine(applicationDataRoot,"window.txt");}}
    private void Remember()
    {
        if( nativeCheck || fullscreen || WindowState==FormWindowState.Minimized)return;
        Rectangle r=WindowState==FormWindowState.Maximized?RestoreBounds:Bounds;
        try { Directory.CreateDirectory(applicationDataRoot);File.WriteAllText(BoundsFile,string.Join(",",r.X,r.Y,r.Width,r.Height,(int)WindowState)); }
        catch(IOException) { }
    }
    private void Recall()
    {
        if(nativeCheck|| !File.Exists(BoundsFile))return;
        try{
            var a=File.ReadAllText(BoundsFile).Split(',').Select(int.Parse).ToArray();
            if(a.Length!=5)return;
            var r=new Rectangle(a[0],a[1],a[2],a[3]);
            if(!Screen.AllScreens.Any(s=>s.WorkingArea.Contains(new Point(r.X+64,r.Y+16))))return;
            StartPosition=FormStartPosition.Manual;Bounds=r;
            if(a[4]==(int)FormWindowState.Maximized)WindowState=FormWindowState.Maximized;
        }catch(Exception error){Debug.WriteLine(error.Message);}
    }
    private static ToolStripMenuItem Item(string caption,Keys keys,Action action)
    {
        var item=new ToolStripMenuItem(caption){ShortcutKeys=keys};
        item.Click+=delegate{action();};
        return item;
    }
    private TextBox Editor()
    {
        Control current=ActiveControl;
        while(current!=null&&!(current is TextBox)){
            Control next=current.Controls.Cast<Control>().FirstOrDefault(c=>c.ContainsFocus);
            if(next==null)break;
            current=next;
        }
        var input=current as TextBox;
        return input!=null&&input.Visible&&input.Enabled?input:null;
    }
    private bool CanEdit(int op)
    {
        if(workspace!=null)return workspace.Ready;
        var input=Editor();
        if(input==null)return op==2&&section<4&&readings.Online;
        if(op==0)return !input.ReadOnly&&input.CanUndo;
        if(op==1||op==2)return !input.UseSystemPasswordChar&&input.SelectionLength>0&&(op==2||!input.ReadOnly);
        if(op==4)return input.TextLength>0;
        try{return !input.ReadOnly&&Clipboard.ContainsText();}catch(System.Runtime.InteropServices.ExternalException){return false;}
    }
    private void Modify(int op)
    {
        if(workspace!=null){workspace.Edit(op);return;}
        if(!CanEdit(op))return;
        var field=Editor();
        try{
            if(field==null){Clipboard.SetText(readings.CopyReadings());return;}
            switch(op){
                case 0:field.Undo();break;
                case 1:field.Cut();break;
                case 2:field.Copy();break;
                case 3:field.Paste();break;
                case 4:field.SelectAll();break;
            }
        }catch(System.Runtime.InteropServices.ExternalException){MessageBox.Show(this,"The clipboard is busy. Try again.","Edit");}
    }
    private ToolStripMenuItem EditMenu()
    {
        var edit=new ToolStripMenuItem("&Edit");
        string[] labels={"&Undo","Cu&t","&Copy","&Paste","Select &all"};
        Keys[] keys={Keys.Z,Keys.X,Keys.C,Keys.V,Keys.A};
        var actions=new List<ToolStripMenuItem>();
        for(int i=0;i<labels.Length;i++){
            int op=i;
            if(i==1||i==4)edit.DropDownItems.Add(new ToolStripSeparator());
            var item=Item(labels[i],Keys.None,delegate{Modify(op);});
            item.ShortcutKeyDisplayString="Ctrl+"+keys[i];actions.Add(item);edit.DropDownItems.Add(item);
        }
        edit.DropDownOpening+=delegate{
            for(int i=0;i<labels.Length;i++)actions[i].Enabled=CanEdit(i);
            actions[2].Text=Editor()==null&&section<4?"&Copy readings":"&Copy";
        };
        return edit;
    }
    private DateTime levelDue;
    private int levelsGeneration=-1;
    private async Task LoadLevels(int session,long today)
    {
        if(levelsGeneration==session||DateTime.UtcNow<levelDue||today<=0)return;
        levelsGeneration=session;
        long job=0;bool finished=false;
        var endpoint=controllerUri;
        try{
            var result=new Dictionary<long,double[]>();
            for(int recent=1;recent>=0;recent--){
                if(recent==0&&readings.LevelStart==today){
                    foreach(var kv in readings.Measures)if(kv.Key<today-6*86400)result[kv.Key]=kv.Value;
                    break;
                }
                string path=recent==1?"format=battery-days&from="+(today-6*86400)+"&to="+(today+86399):"format=battery-levels&from="+(today-89*86400)+"&to="+(today-6*86400-1);
                int ack=0,busy=0;finished=false;job=0;
                for(int pass=0;pass<36&&!finished;pass++){
                    if(IsDisposed||generation!=session)return;
                    string parameters=job==0?path+"&ready=1":"job_id="+job+"&exact_page=1&ack="+ack;
                    using(var reply=await api.GetAsync(new Uri(endpoint,"api/v1/trends?"+parameters))){
                        // Resume the exact page without discarding previously verified rows.
                        if((reply.StatusCode==HttpStatusCode.ServiceUnavailable||(int)reply.StatusCode==429)&&busy++<6){
                            await Task.Delay(Math.Min(1200,250*busy));continue;
                        }
                        if(reply.StatusCode==HttpStatusCode.Accepted){
                            var meta=new JavaScriptSerializer().DeserializeObject(await reply.Content.ReadAsStringAsync());
                            long id=(long)(DesktopReadings.Number(DesktopReadings.Get(meta,"job_id"))??0);
                            if(id<=0||job!=0&&job!=id)throw new InvalidDataException();
                            job=id;await Task.Delay(220);continue;
                        }
                        reply.EnsureSuccessStatusCode();
                        byte[] bytes=await reply.Content.ReadAsByteArrayAsync();
                        Func<string,string> header=name=>reply.Headers.GetValues("X-History-"+name).Single();
                        if(bytes.Length>65536||header("Id")!=job.ToString()||header("Exact-Page")!=(ack+1).ToString())throw new InvalidDataException();
                        uint hash=2166136261;
                        foreach(byte v in bytes)hash=unchecked((hash^v)*16777619);
                        if(hash.ToString()!=header("Checksum")||bytes.Length>0&&bytes.Last()!=10)throw new InvalidDataException();
                        foreach(string row in Encoding.UTF8.GetString(bytes).Split(new[]{'\n'},StringSplitOptions.RemoveEmptyEntries)){
                            string[] item=row.TrimEnd('\r').Split(',');
                            if(item.Length!=8||item[3]!="jbd"||item[2]!="synced"||item[7]!="measured"&&item[7]!="fresh")continue;
                            long when=long.Parse(item[0],CultureInfo.InvariantCulture);
                            long day=today+(long)Math.Floor((when-today)/86400.0)*86400;
                            if(day>today||day<today-89*86400)continue;
                            var point=DesktopReadings.Number(item[5]);if(!point.HasValue)continue;
                            if(!result.ContainsKey(day))result[day]=new[]{double.NaN,double.NaN};
                            if(item[4]=="soc"&&item[6]=="%"&&point>=0&&point<=100)result[day][0]=point.Value;
                            if(item[4]=="cell_delta"&&item[6]=="mV"&&point>=0)result[day][1]=point.Value;
                        }
                        finished=header("Complete")=="1";ack++;
                    }
                }
                if(!finished)throw new InvalidDataException();
                if(job!=0){using(var release=await api.GetAsync(new Uri(endpoint,"api/v1/trends?release_job_id="+job))){}job=0;}
                if(IsDisposed||generation!=session)return;
                if(recent==1){foreach(var pair in result)readings.Measures[pair.Key]=pair.Value;readings.Invalidate();}
            }
            if(IsDisposed||generation!=session)return;
            readings.Measures=result;readings.LevelStart=today;levelDue=DateTime.UtcNow.AddMinutes(2);
            readings.LevelMessage="No measurements";readings.Invalidate();
        }catch(Exception error){
            if(nativeCheck)Console.Error.WriteLine(error.Message);
            if(!IsDisposed&&generation==session){levelDue=DateTime.UtcNow.AddSeconds(45);readings.LevelMessage="Readings unavailable";readings.Invalidate();}
        }finally{
            if(job!=0&&!IsDisposed)CloseRead(endpoint,job,finished);
            if(levelsGeneration==session)levelsGeneration=-1;
        }
    }
    // This runtime requires asynchronous cleanup outside a finally block.
    private async void CloseRead(Uri endpoint,long job,bool finished){
        try{
            using(var reply=await api.GetAsync(new Uri(endpoint,"api/v1/trends?"+(finished?"release":"cancel")+"_job_id="+job))){}
        }catch(Exception error){if(nativeCheck)Console.Error.WriteLine(error.Message);}
    }
    private DateTime nextPhone;
    private async void ReadPhone(Dictionary<string,object> snapshot,int id)
    {
        if(nativeCheck||DateTime.UtcNow<nextPhone)return;
        nextPhone=DateTime.UtcNow.AddSeconds(40);
        IPAddress gw;string host=Convert.ToString(DesktopReadings.Get(DesktopReadings.Get(snapshot,"ethernet"),"gateway"));
        if(!IPAddress.TryParse(host,out gw)||gw.AddressFamily!=System.Net.Sockets.AddressFamily.InterNetwork||IPAddress.IsLoopback(gw))return;
        var uri=new Uri("http://"+gw+"/cgi-bin/solstice-phone");if(!IsAllowedController(uri))return;
        string status="";
        try{
            var sample=new JavaScriptSerializer().Deserialize<Dictionary<string,object>>(await api.GetStringAsync(uri));
            double age=(DateTime.UtcNow-new DateTime(1970,1,1)).TotalSeconds-(DesktopReadings.Number(DesktopReadings.Get(sample,"sampled_at"))??0);
            var pct=DesktopReadings.Number(DesktopReadings.Get(sample,"battery_pct"));
            if(DesktopReadings.Number(DesktopReadings.Get(sample,"schema"))==1&&age>=-60&&age<=100&&Convert.ToString(DesktopReadings.Get(sample,"status"))=="connected"&&pct>=0&&pct<=100)
                status="iPhone "+pct.Value.ToString("0")+"%";
        }catch(HttpRequestException){}catch(TaskCanceledException){}catch(ArgumentException){}catch(InvalidOperationException){}
        if(!IsDisposed&&generation==id){readings.Phone=status;readings.Invalidate();}
    }
    private void DesktopMenu()
    {
        var menu = new MenuStrip { Dock=DockStyle.Top,Font=new Font("Segoe UI",9.5f),Padding=new Padding(6,3,6,3),BackColor=Studio.Rail,ForeColor=Color.White,Renderer=new NightMenu() };
        var file = new ToolStripMenuItem("&File");
        file.DropDownItems.Add(Item("&Connect to controller...",Keys.Control|Keys.L,ChooseController));
        file.DropDownItems.Add(new ToolStripSeparator());
        file.DropDownItems.Add(Item("Save daily readings as &CSV...",Keys.Control|Keys.S,ExportDaily));
        file.DropDownItems.Add(Item("&Print...",Keys.Control|Keys.P,PrintPage));
        file.DropDownItems.Add(new ToolStripSeparator());
        file.DropDownItems.Add(Item("E&xit",Keys.Alt|Keys.F4,Close));
        var view = new ToolStripMenuItem("&View");
        view.DropDownItems.Add(Item("&Back",Keys.Alt|Keys.Left,delegate{MovePage(previous,next);}));
        view.DropDownItems.Add(Item("&Forward",Keys.Alt|Keys.Right,delegate{MovePage(next,previous);}));
        view.DropDownItems.Add(Item("&Refresh",Keys.F5,RefreshCurrent));
        view.DropDownItems.Add(new ToolStripSeparator());
        string[] pages={"Overview","Battery","Solar","History","Controls","Settings"};
        for(int i=0;i<pages.Length;i++){
            int index=i;
            view.DropDownItems.Add(Item(pages[i],Keys.Control|(Keys)((int)Keys.D1+i),delegate{Navigate(index,true);}));
            var button=new SideAction { Page=i>=4?i+1:i,Text=pages[i],Dock=DockStyle.Top,TextAlign=ContentAlignment.MiddleLeft,Height=54,Font=new Font("Segoe UI",10f),FlatStyle=FlatStyle.Flat,ForeColor=ForeColor,Padding=new Padding(15,0,0,0),Cursor=Cursors.Hand };
            button.FlatAppearance.BorderSize=0;
            button.Name="Tab"+pages[i];button.AccessibleName=pages[i];button.TabIndex=i;
            button.AccessibleRole=AccessibleRole.PageTab;
            button.Click+=delegate{Navigate(index,true);};
            links.Add(button);
        }
        view.DropDownItems.Add(new ToolStripSeparator());
        view.DropDownItems.Add(Item("Zoom &in",Keys.Control|Keys.Oemplus,delegate{Zoom(0.1);}));
        view.DropDownItems.Add(Item("Zoom &out",Keys.Control|Keys.OemMinus,delegate{Zoom(-0.1);}));
        view.DropDownItems.Add(Item("&Actual size",Keys.Control|Keys.D0,delegate{Zoom(0);}));
        view.DropDownItems.Add(Item("&Full screen",Keys.F11,FullScreen));
        var help = new ToolStripMenuItem("&Help");
        help.DropDownItems.Add(Item("&Solstice guide",Keys.F1,Guide));
        help.DropDownItems.Add(Item("&Connection details",Keys.None,ConnectionDetails));
        help.DropDownItems.Add(Item("&About Solstice",Keys.None,ShowAbout));
        workspaceState=new ToolStripMenuItem("Connecting"){Alignment=ToolStripItemAlignment.Right,ForeColor=Studio.Mint,Visible=false,AccessibleName="Connection details"};
        workspaceState.Click+=delegate{ConnectionDetails();};
        menu.Items.AddRange(new ToolStripItem[]{file,EditMenu(),view,help,workspaceState});
        Controls.Add(rail);
        connection.Dock=DockStyle.None;connection.ForeColor=Studio.Mint;connection.Width=142;
        rail.Controls.Add(connection);
        connection.AccessibleName="Controller connection";
        var refresh=new Button{Name="RefreshReadings",AccessibleName="Refresh readings",Text="\u21bb",Font=new Font("Segoe UI Symbol",21,GraphicsUnit.Pixel),BackColor=Studio.Rail,ForeColor=Studio.Dim,Cursor=Cursors.Hand,FlatStyle=FlatStyle.Flat,TabIndex=6};
        refresh.FlatAppearance.BorderSize=0;
        refresh.Click+=delegate{RefreshCurrent();};
        rail.Controls.Add(refresh);
        rail.TabIndex=0;rail.AccessibleName="Solstice pages";rail.AccessibleRole=AccessibleRole.PageTabList;
        foreach(var link in links){link.Dock=DockStyle.None;rail.Controls.Add(link);}
        Action layout=delegate{
            int cell=Math.Min(116,Math.Max(85,(rail.Width-380)/6)),x=(rail.Width-6*cell)/2-6;
            for(int i=0;i<links.Count;i++)links[i].Bounds=new Rectangle(x+i*cell,10,cell,46);
            int end=x+6*cell+9;
            connection.Width=Math.Min(132,rail.Width-36-end-40);
            connection.BackColor=Studio.Rail;connection.Location=new Point(rail.Width-36-connection.Width,0);
            refresh.SetBounds(end+Math.Max(0,(connection.Left-end-40)/2),13,40,40);rail.Invalidate();
        };
        rail.Resize+=delegate{layout();};layout();
        rail.Paint+=delegate(object sender,PaintEventArgs e){
            Graphics g=e.Graphics;g.SmoothingMode=SmoothingMode.AntiAlias;
            Studio.Round(g,Studio.Rail,24,-24,rail.Width-48,89,20);
            Studio.Icon(g,0,45,18,30);
            using(var font=new Font("Segoe UI",16,FontStyle.Bold,GraphicsUnit.Pixel))
                g.DrawString("Solstice",font,Brushes.White,86,22);
            Studio.Surface(g,links[0].Left-4,6,links[0].Width*6+8,54,27);
        };
        MainMenuStrip=menu;Controls.Add(menu);
        liveTimer.Tick+=delegate{ReadNative();};
        FormClosing+=delegate(object sender,FormClosingEventArgs e){
            if(workspace!=null&&!nativeCheck&&!closeReady&&e.CloseReason==CloseReason.UserClosing){
                e.Cancel=true;if(!closing)BeginInvoke(new Action(FinishClose));return;
            }
            if(e.CloseReason==CloseReason.UserClosing&&(equipment.HasDraft||equipment.Busy)&&MessageBox.Show(this,"Close while changes are pending? Unsaved edits will be lost.","Solstice",MessageBoxButtons.YesNo,MessageBoxIcon.Warning)!=DialogResult.Yes){e.Cancel=true;return;}
            equipment.ReleaseRelaySession();
            Remember();
        };
        FormClosed+=delegate{if(workspace!=null)workspace.Dispose();liveTimer.Dispose();api.Dispose();};
    }

    private void RefreshCurrent(){
        if(workspace!=null){workspace.Refresh();return;}
        calendarDue=levelDue=nextPhone=DateTime.MinValue;
        if(readings.Loading)pendingRefresh=true;else ReadNative();
    }
    private async void FinishClose(){
        if(closing)return;
        closing=true;
        try{
            if(workspace==null||await workspace.Leave(this)){closeReady=true;Close();}
        }finally{closing=false;}
    }
    private void ConnectionDetails(){
        string state=workspace==null?connection.Text:workspace.Connection;
        MessageBox.Show(this,controllerUri.AbsoluteUri+"\r\n"+state+"\r\nWindows "+GetClientVersion(),"Connection details");
    }
    private async void StartWorkspace(){
        if(workspace!=null)workspace.Dispose();
        rail.Visible=false;readings.Parent.Visible=false;equipment.Visible=false;
        workspaceState.Visible=true;workspaceState.Text="Connecting";
        try{
            workspace=new WindowsWorkspace(controllerUri,applicationDataRoot,desktopCheck);
            workspace.Shortcut+=WorkspaceShortcut;
            workspace.Status+=delegate(string value){
                workspaceState.Text=value??"Connecting";
                workspaceState.ForeColor=value!=null&&value.StartsWith("Live")?Studio.Mint:Studio.Dim;
            };
            await workspace.Start(content);
            if(desktopCheck){
                bool guideOnly=Array.IndexOf(Environment.GetCommandLineArgs(),"--guide-only")>=0;
                bool verified=guideOnly?await workspace.VerifyGuide():await workspace.Verify();
                Environment.ExitCode=verified?0:7;Close();
            }
        }catch(Exception ex){
            if(IsDisposed)return;
            if(desktopCheck){Console.Error.WriteLine(ex);Environment.ExitCode=8;Close();return;}
            if(workspace!=null)workspace.Dispose();workspace=null;
            workspaceState.Visible=false;rail.Visible=true;
            Text="Solstice - Basic view (WebView2 unavailable)";
            Navigate(0,false);
        }
    }
    private bool WorkspaceShortcut(Keys keys){
        if(workspace==null)return false;
        Keys key=keys&Keys.KeyCode;
        if(keys==Keys.F1){Guide();return true;}
        if(keys==Keys.F11||(fullscreen&&keys==Keys.Escape)){FullScreen();return true;}
        if(keys==(Keys.Control|Keys.Tab)||keys==(Keys.Control|Keys.Shift|Keys.Tab)){workspace.Cycle((keys&Keys.Shift)==0?1:-1);return true;}
        if(keys==Keys.F5||keys==(Keys.Control|Keys.R)){workspace.Refresh();return true;}
        if(keys==(Keys.Alt|Keys.Left)||keys==(Keys.Alt|Keys.Right)){workspace.History(key==Keys.Left);return true;}
        if((keys&Keys.Modifiers)!=Keys.Control)return false;
        if(key>=Keys.D1&&key<=Keys.D6){workspace.Page((int)key-(int)Keys.D1);return true;}
        if(key==Keys.L){BeginInvoke(new Action(ChooseController));return true;}
        if(key==Keys.P){BeginInvoke(new Action(PrintPage));return true;}
        if(key==Keys.S){ExportDaily();return true;}
        if(key==Keys.Oemplus||key==Keys.Add){Zoom(.1);return true;}
        if(key==Keys.OemMinus||key==Keys.Subtract){Zoom(-.1);return true;}
        if(key==Keys.D0){Zoom(0);return true;}
        return false;
    }
    private void Navigate(int index,bool remember)
    {
        if(workspace!=null){workspace.Page(index);return;}
        if(index==section)return;
        readings.Cursor=Cursors.Default;
        if(remember&&section>=0){previous.Push(section);next.Clear();}
        section=index;
        for(int i=0;i<links.Count;i++){
            ((SideAction)links[i]).Current=i==index;
            links[i].AccessibleDescription=(i==index?"Selected. ":"")+"Ctrl+"+(i+1);
            links[i].Invalidate();
            links[i].ForeColor=i==index?Color.FromArgb(122,246,202):ForeColor;
        }

        readings.Parent.Visible=index<4;
        equipment.Visible=index>=4;
        readings.Section=Math.Min(3,index);
        readings.Controls.OfType<FlowLayoutPanel>().First().Visible=index==2||index==3;
        equipment.Quick.Visible=index==0;
        ShowEquipment();
        readings.ArrangeQuick();
        readings.Invalidate();
        liveTimer.Start();
        if(readings.Snapshot==null||!readings.Online)ReadNative();
    }
    private void ShowEquipment()
    {
        equipment.Enabled=equipment.Quick.Enabled=readings.Online;
        if(!readings.Online)equipment.ReleaseRelaySession();
        if(readings.Snapshot!=null&&(section==0||section>=4))
            equipment.Display(section==5,readings.Snapshot,controllerUri);
    }
    private void MovePage(Stack<int> from,Stack<int> to)
    {
        if(workspace!=null){workspace.History(from==previous);return;}
        if(from.Count==0)return;
        to.Push(section);Navigate(from.Pop(),false);
    }
    private void FullScreen()
    {
        if(!fullscreen){
            savedBounds=WindowState==FormWindowState.Normal?Bounds:RestoreBounds;savedState=WindowState;
            WindowState=FormWindowState.Normal;FormBorderStyle=FormBorderStyle.None;
            Bounds=Screen.FromControl(this).Bounds;
        }else{FormBorderStyle=FormBorderStyle.Sizable;Bounds=savedBounds;WindowState=savedState;}
        fullscreen=!fullscreen;rail.Visible=workspace==null&&!fullscreen;MainMenuStrip.Visible=!fullscreen;
    }
    protected override bool ProcessCmdKey(ref Message msg,Keys keys)
    {
        if(workspace!=null)return WorkspaceShortcut(keys)||base.ProcessCmdKey(ref msg,keys);
        if(keys==Keys.F11||(fullscreen&&keys==Keys.Escape)){FullScreen();return true;}
        if(keys==(Keys.Control|Keys.Tab)||keys==(Keys.Control|Keys.Shift|Keys.Tab)){
            Navigate((Math.Max(0,section)+((keys&Keys.Shift)==Keys.Shift?links.Count-1:1))%links.Count,true);
            links[section].Focus();return true;
        }
        if(keys==(Keys.Control|Keys.R)){RefreshCurrent();return true;}
        if((keys&Keys.Modifiers)==Keys.Control){
            int op=Array.IndexOf(new[]{Keys.Z,Keys.X,Keys.C,Keys.V,Keys.A},keys&Keys.KeyCode);
            if(op>=0){Modify(op);return true;}
        }
        return base.ProcessCmdKey(ref msg,keys);
    }
    private void Zoom(double by)
    {
        if(workspace!=null){workspace.Zoom(by);return;}
        readings.ScaleFactor=by==0?1:Math.Max(.75,Math.Min(1.22,readings.ScaleFactor+by));readings.ArrangeQuick();readings.Invalidate();
    }
    private void Guide()
    {
        if(workspace!=null)workspace.OpenGuide();
    }
    private void ExportDaily()
    {
        if(workspace!=null){workspace.Run("if(typeof exportDailyHistory==='function'){historyTab='daily';navigateDashboard('history',true);void loadDailyHistory(false).then(()=>exportDailyHistory())}");return;}
        if(readings.Days.Count==0){MessageBox.Show(this,"Daily readings are unavailable.","Solstice");return;}
        using(var save=new SaveFileDialog{Filter="CSV files (*.csv)|*.csv",FileName="Solstice daily readings.csv"})
            if(save.ShowDialog(this)==DialogResult.OK)try{readings.SaveCsv(save.FileName);}catch(Exception e){MessageBox.Show(this,e.Message,"Save readings");}
    }
    private void PrintPage()
    {

        if(workspace!=null){workspace.Print();return;}
        if(section>=4){MessageBox.Show(this,"Select a readings page to print.","Print readings");return;}
        using(var doc=new PrintDocument())
        using(var dialog=new PrintDialog{Document=doc,UseEXDialog=true}){
            doc.DefaultPageSettings.Landscape=true;
            doc.PrintPage+=delegate(object sender,PrintPageEventArgs e){
                using(var bitmap=new Bitmap(readings.Width,readings.Height)){
                    readings.DrawToBitmap(bitmap,readings.ClientRectangle);
                    double fit=Math.Min((double)e.MarginBounds.Width/bitmap.Width,(double)e.MarginBounds.Height/bitmap.Height);
                    e.Graphics.DrawImage(bitmap,e.MarginBounds.Left,e.MarginBounds.Top,(int)(bitmap.Width*fit),(int)(bitmap.Height*fit));
                }
            };
            if(dialog.ShowDialog(this)==DialogResult.OK)try{doc.Print();}catch(Exception e){MessageBox.Show(this,e.Message,"Print");}
        }
    }
    private async void ReadNative()
    {
        if(readings.Loading || IsDisposed)return;
        int request=generation;
        readings.Loading=true;
        try{
            var json=new JavaScriptSerializer();
            string payload=await api.GetStringAsync(new Uri(controllerUri,"?overview_state=1"));
            if(IsDisposed||generation!=request||pendingRefresh)return;
            var snapshot=json.Deserialize<Dictionary<string,object>>(payload);
            if(!snapshot.ContainsKey("version")||!snapshot.ContainsKey("daily_energy"))throw new InvalidDataException();
            readings.Snapshot=snapshot;
            readings.Online=true;ShowEquipment();ReadPhone(snapshot,request);
            var first=startup.ElapsedMilliseconds;
            connection.Text="●   Live";
            readings.Invalidate();
            if(DateTime.UtcNow>=calendarDue){
                try{
                    string body=await api.GetStringAsync(new Uri(controllerUri,"api/v1/history/daily?view=summary&window=calendar&format=columns&days=0"));
                    if(IsDisposed||generation!=request)return;
                    var calendar=DesktopReadings.Calendar(json.DeserializeObject(body));
                    readings.Days=calendar;
                    readings.HistoryMessage="No daily readings";
                    calendarDue=DateTime.UtcNow.AddMinutes(1);
                }catch(Exception){readings.HistoryMessage="Daily readings unavailable";calendarDue=DateTime.UtcNow.AddSeconds(20);}
            }
            var today=(long)(DesktopReadings.Number(DesktopReadings.Get(snapshot["daily_energy"],"day_start_epoch"))??0);
            var calendarMs=startup.ElapsedMilliseconds;
            if(request==generation&&DesktopReadings.Yes(DesktopReadings.Get(snapshot["daily_energy"],"current_day"))){
                var pending=LoadLevels(request,today);
                if(nativeCheck)await pending;
            }
            if(nativeCheck){
                Console.WriteLine("levels={0} spreads={1} levels_ms={2} status={3}",readings.Measures.Count(k=>!double.IsNaN(k.Value[0])),readings.Measures.Count(k=>!double.IsNaN(k.Value[1])),startup.ElapsedMilliseconds-calendarMs,readings.LevelMessage);
                bool views=links.Count==6&&equipment.Quick.Visible&&equipment.Quick.Bottom<=readings.Height;
                for(int i=1;i<6;i++){
                    Navigate(i,false);
                    views&=i<4?readings.Visible&&readings.Section==i:equipment.Visible&&!readings.Visible;
                }
                Navigate(0,false);
                Console.WriteLine("views={0} tabs={1} quick_controls={2} native_only={3}",views,links.Count,equipment.Quick.Visible,!AppDomain.CurrentDomain.GetAssemblies().Any(a=>a.GetName().Name.Contains("WebView")));
                Console.WriteLine("native_ms={0} version={1} calendar_ms={2} days={3} page_top={4} menu_bottom={5}",first,snapshot["version"],calendarMs,readings.Days.Count,readings.Parent.Parent.Top,MainMenuStrip.Bottom);
                Environment.ExitCode=views&&readings.Days.Count>0&&readings.Parent.Parent.Top>=rail.Bottom&&rail.Top>=MainMenuStrip.Bottom?0:4;
                Close();
            }
        }catch(Exception error){
            if(!IsDisposed&&request==generation){readings.Online=false;ShowEquipment();connection.Text="Offline\r\n"+controllerUri.Host;}
            if(nativeCheck){Console.Error.WriteLine(error.Message);Close();}
        }finally{if(!IsDisposed){readings.Loading=false;readings.Invalidate();if(request!=generation||pendingRefresh){pendingRefresh=false;ReadNative();}}}
    }

    private void ShowAbout()
    {
        MessageBox.Show(this, "Solstice for Windows\r\nVersion " + GetClientVersion() + "\r\n\r\nController   " + controllerUri.Host, "About Solstice", MessageBoxButtons.OK, MessageBoxIcon.Information);
    }

    // Prompts for a private controller endpoint and persists only validated input.
    private async void ChooseController()
    {
        // Avoid overlapping dialogs if the toolbar is double-clicked.
        if(equipment.Busy||equipment.HasDraft){MessageBox.Show(this,"Finish the current change before switching controllers.","Connect");return;}
        if (choosingAddress)
            return;
        choosingAddress = true;
        try
        {
            using (Form dialog = new Form { Text = "Controller address", ClientSize = new Size(470, 145), StartPosition = FormStartPosition.CenterParent, FormBorderStyle = FormBorderStyle.FixedDialog, MinimizeBox = false, MaximizeBox = false, BackColor = Color.FromArgb(25, 27, 30), ForeColor = Color.White })
            {
                // Explain the safety boundary in plain language next to the editable endpoint.
                Label prompt = new Label { AutoSize = false, Text = "Private controller address (HTTP only):", Location = new Point(16, 14), Size = new Size(430, 22), ForeColor = Color.White };
                TextBox input = new TextBox { Text = controllerUri.AbsoluteUri, Location = new Point(16, 40), Width = 438, BackColor = Color.FromArgb(43, 46, 50), ForeColor = Color.White, BorderStyle = BorderStyle.FixedSingle };
                Button save = new Button { Text = "Use address", DialogResult = DialogResult.OK, Location = new Point(258, 86), Width = 110, BackColor = Color.FromArgb(141, 235, 191), FlatStyle = FlatStyle.Flat };
                Button cancel = new Button { Text = "Cancel", DialogResult = DialogResult.Cancel, Location = new Point(378, 86), Width = 76, BackColor = Color.FromArgb(43, 46, 50), ForeColor = Color.White, FlatStyle = FlatStyle.Flat };
                dialog.Controls.Add(prompt);
                dialog.Controls.Add(input);
                dialog.Controls.Add(save);
                dialog.Controls.Add(cancel);
                dialog.AcceptButton = save;
                dialog.CancelButton = cancel;
                if (dialog.ShowDialog(this) != DialogResult.OK)
                    return;
                Uri selected;
                if (!Uri.TryCreate(input.Text.Trim(), UriKind.Absolute, out selected) || !IsAllowedController(selected))
                {
                    MessageBox.Show(this, "Enter an HTTP address on a private controller network.", "Address not allowed", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
                if(workspace!=null&&!await workspace.Leave(this))return;
                controllerUri = NormalizeUri(selected);
                Directory.CreateDirectory(applicationDataRoot);
                File.WriteAllText(settingsPath, controllerUri.AbsoluteUri, Encoding.UTF8);
                if(workspace!=null){StartWorkspace();return;}
                ++generation;
                readings.Snapshot=null;readings.Online=false;readings.Days.Clear();calendarDue=DateTime.MinValue;

                equipment.ResetController();levelDue=DateTime.MinValue;readings.Measures.Clear();readings.LevelStart=0;nextPhone=DateTime.MinValue;readings.Phone="";ShowEquipment();connection.Text="Connecting";readings.Invalidate();ReadNative();
            }
        }
        finally
        {
            choosingAddress = false;
        }
    }

    // Loads a previously selected endpoint only when it satisfies the same safety policy.
    private Uri LoadControllerUri()
    {
        // A missing or damaged setting returns to the documented controller address.
        try
        {
            if (File.Exists(settingsPath))
            {
                Uri saved;
                if (Uri.TryCreate(File.ReadAllText(settingsPath).Trim(), UriKind.Absolute, out saved) && IsAllowedController(saved))
                    return NormalizeUri(saved);
            }
        }
        catch (IOException)
        {
            // Keep startup usable when a profile or settings file is temporarily locked.
        }
        return new Uri(DefaultControllerUrl);
    }

    // Accepts only HTTP private IPv4 addresses or local host names.
    private bool IsAllowedController(Uri target)
    {
        // Prevent cleartext traffic from leaving the local/private controller boundary.
        if (target == null || !string.IsNullOrEmpty(target.UserInfo) || !string.Equals(target.Scheme, Uri.UriSchemeHttp, StringComparison.OrdinalIgnoreCase))
            return false;
        // Permit the controller's private IPv4 ranges and mDNS names used on local networks.
        IPAddress address;
        if (IPAddress.TryParse(target.Host, out address) && address.AddressFamily == System.Net.Sockets.AddressFamily.InterNetwork)
        {
            byte[] bytes = address.GetAddressBytes();
            return bytes[0] == 10 || bytes[0] == 127 || (bytes[0] == 172 && bytes[1] >= 16 && bytes[1] <= 31) || (bytes[0] == 192 && bytes[1] == 168);
        }
        return target.Host.EndsWith(".local", StringComparison.OrdinalIgnoreCase) || string.Equals(target.Host, "localhost", StringComparison.OrdinalIgnoreCase);
    }

    private Uri NormalizeUri(Uri source)
    {
        return new Uri(source.GetLeftPart(UriPartial.Authority) + "/");
    }

    // Gets the same generated assembly version displayed by installers and About.
    private string GetClientVersion()
    {
        // Avoid a hardcoded revision that could diverge from the generated assembly metadata.
        Version version = Assembly.GetEntryAssembly().GetName().Version;
        return version == null ? "0.0.0.0" : version.ToString(3)+" build "+version.Revision;
    }
}

// The desktop views read the controller directly. No browser is created for these pages.
internal sealed class DesktopReadings : Control
{
    public class Day
    {
        public long Epoch;
        public DateTime Date;
        public double? Energy;
        public double? Peak,Charge,Discharge;
        public bool Partial;
    }
    public Dictionary<string,object> Snapshot;
    public SortedDictionary<long,Day> Days = new SortedDictionary<long,Day>();
    public int Section, Period = 7;
    public bool Online, Loading;
    public string HistoryMessage = "Preparing daily readings";
    public double ScaleFactor = 1;
    public long Selected;
    public long LevelStart;
    public Dictionary<long,double[]> Measures=new Dictionary<long,double[]>();
    public string LevelMessage="Loading recorded days…";
    public string Phone="";
    public string CopyReadings(){
        var text=new StringBuilder("Solstice · "+new[]{"Power flow","Battery","Solar","History"}[Section]+Environment.NewLine);
        object b=Get(Get(Snapshot,"battery"),"jbd");
        if(Section<2&&Online&&Yes(Get(b,"fresh")))text.AppendLine("Battery   "+Field(b,"soc_pct","0.#","%")+"   "+Field(b,"voltage_v","0.00"," V")+"   "+Field(b,"current_a","0.00"," A")+"   "+Field(b,"power_w","0.#"," W"));
        if(Section==0||Section==2)foreach(var c in ListOf(Get(Snapshot,"controllers")).Where(c=>Yes(Get(c,"enabled"))))
            text.AppendLine(Get(c,"name")+"   "+(Online&&Yes(Get(c,"fresh"))?Format(LiveChargePower(c),"0.#"," W"):"Unavailable"));
        if(Section==3)foreach(var day in visible)text.AppendLine(day.Date.ToString("yyyy-MM-dd")+"\t"+Format(day.Energy,"0.#"," Wh")+"\t"+Format(day.Charge-day.Discharge,"0.#"," Wh net battery"));
        return text.ToString();
    }
    private RectangleF plot;
    private readonly ToolTip tip = new ToolTip();
    private Day[] visible = new Day[0];
    private readonly Color ink = Color.FromArgb(244,247,250), muted = Color.FromArgb(180,185,183);
    private readonly Color mint = Color.FromArgb(143,248,215), sun = Color.FromArgb(255,194,100);
    private readonly Color surface = Color.FromArgb(18,19,19), line = Color.FromArgb(56,57,57);
    private readonly Timer animation=new Timer{Interval=64};
    public DesktopReadings()
    {
        DoubleBuffered = true;
        ResizeRedraw = true;
        BackColor = Studio.Canvas;
        AccessibleName = "Solstice readings";
        MouseLeave += delegate { Selected = 0; tip.Hide(this); Invalidate(); };
        MouseMove += Inspect;
        animation.Tick+=delegate{if(Section==0&&Online&&Visible&&FindForm()!=null&&FindForm().WindowState!=FormWindowState.Minimized&&SystemInformation.IsMenuAnimationEnabled){
            int inset=SideWidth(Width)+44;
            int right=Quick==null?Width-inset:Quick.Left;
            Invalidate(new Rectangle(inset,96,Math.Max(1,right-inset),Math.Max(1,Height-106)));
        }};
        animation.Start();
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing) {tip.Dispose();animation.Dispose();}
        base.Dispose(disposing);
    }

    public static object Get(object source, string key)
    {
        var map = source as Dictionary<string,object>;
        object value;
        return map != null && map.TryGetValue(key, out value) ? value : null;
    }
    public static bool Yes(object value) { return value is bool && (bool)value; }
    public static object[] ListOf(object item) { var array=item as System.Collections.IList; return array==null?new object[0]:array.Cast<object>().ToArray(); }
    public static double? Number(object item)
    {
        if (item == null || item is bool) return null;
        double value;
        if (!double.TryParse(Convert.ToString(item, CultureInfo.InvariantCulture), NumberStyles.Float, CultureInfo.InvariantCulture, out value) || double.IsNaN(value) || double.IsInfinity(value)) return null;
        return value;
    }
    private static string Format(double? n, string fmt, string unit)
    {
        return n.HasValue ? n.Value.ToString(fmt) + unit : "\u2014";
    }
    private static double? LiveChargePower(object sample){
        double? watts=Number(Get(sample,"charge_power_w"));
        string type=Convert.ToString(Get(sample,"kind")??Get(sample,"type"));
        return type=="ProStar40"&&watts>=0&&watts<0.1?0:watts;
    }
    private static string Field(object obj, string key, string fmt, string unit) { return Format(Number(Get(obj,key)),fmt,unit); }

    // Group by the controller's reporting day. Missing days are never drawn as zero.
    public static SortedDictionary<long,Day> Calendar(object data)
    {
        var cols = ListOf(Get(data,"columns")).Select(x=>Convert.ToString(x)).ToList();
        int time = cols.IndexOf("epoch"), id = cols.IndexOf("controller"), wh = cols.IndexOf("energy_wh");
        int basis=cols.IndexOf("basis"), peak = cols.IndexOf("max_power_w"), zone = cols.IndexOf("utc_offset_minutes"), partial = cols.IndexOf("partial");
        if (new int[]{time,id,wh,peak,zone,partial,basis}.Any(i=>i<0)) throw new InvalidDataException("Calendar fields missing");
        var dates = new SortedDictionary<long,Day>();
        var seen = new HashSet<string>();
        foreach (object raw in ListOf(Get(data,"rows")))
        {
            var row = ListOf(raw);
            if (row.Length < cols.Count || !Number(row[time]).HasValue)continue;
            string controller=Convert.ToString(row[id]),source=Convert.ToString(row[basis]);
            bool battery=source=="measured_boundary"&&(controller=="_battery_charge"||controller=="_battery_discharge");
            if(!battery&&source!="charger_output")continue;
            long epoch = Convert.ToInt64(row[time]);
            if (epoch <= 0 || !seen.Add(epoch + ":" + row[id])) continue;
            Day day;
            if (!dates.TryGetValue(epoch,out day))
            {
                var date = new DateTime(1970,1,1).AddSeconds(epoch).AddMinutes(Number(row[zone]) ?? 0);
                dates.Add(epoch,day = new Day { Epoch=epoch, Date=date.Date });
            }
            double? watts = Number(row[peak]), energy = Number(row[wh]);
            if(battery){if(controller=="_battery_charge")day.Charge=energy;else day.Discharge=energy;continue;}
            if (energy.HasValue) day.Energy = (day.Energy ?? 0) + energy;
            if (watts.HasValue) day.Peak = Math.Max(day.Peak ?? 0, watts.Value);
            day.Partial |= Yes(row[partial]) || !energy.HasValue;
        }
        return dates;
    }

    public void SaveCsv(string path)
    {
        using (var writer = new StreamWriter(path,false,Encoding.UTF8))
        {
            writer.WriteLine("Reporting day,Solar Wh,Highest individual charger W,Partial,Battery charged Wh,Battery discharged Wh,Net battery Wh");
            foreach (var day in Days.Values)
                writer.WriteLine(string.Format(CultureInfo.InvariantCulture,"{0:yyyy-MM-dd},{1:0.###},{2:0.###},{3},{4:0.###},{5:0.###},{6:0.###}",day.Date,day.Energy,day.Peak,day.Partial,day.Charge,day.Discharge,day.Charge-day.Discharge));
        }
    }

    private void TextAt(Graphics g,string text,float x,float y,float w,float h,float size,Color color,bool bold=false,bool right=false)
    {
        using(var font=new Font("Segoe UI",size, bold?FontStyle.Bold:FontStyle.Regular,GraphicsUnit.Pixel))
        using(var brush=new SolidBrush(color))
        using(var fmt=new StringFormat { Alignment=right?StringAlignment.Far:StringAlignment.Near,LineAlignment=StringAlignment.Center,Trimming=StringTrimming.EllipsisCharacter,FormatFlags=StringFormatFlags.NoWrap })
            g.DrawString(text,font,brush,new RectangleF(x,y,Math.Max(1,w),Math.Max(1,h)),fmt);
    }
    private static void Centered(Graphics g,string text,float x,float y,Color color)
    {
        using(var font=new Font("Segoe UI Semibold",12,GraphicsUnit.Pixel))
        using(var brush=new SolidBrush(color))
        using(var fmt=new StringFormat{Alignment=StringAlignment.Center,LineAlignment=StringAlignment.Center})
            g.DrawString(text,font,brush,new RectangleF(x-39,y,78,22),fmt);
    }
    private void Inspect(object sender,MouseEventArgs e)
    {
        if(Section==0){Cursor=destinations.Keys.Any(r=>r.Contains(e.X,e.Y))?Cursors.Hand:Cursors.Default;return;}
        float x=e.X/(float)ScaleFactor-chartX, y=e.Y/(float)ScaleFactor-chartY;
        if(!plot.Contains(x,y)||visible.Length==0) { if(Selected!=0){tip.Hide(this);Selected=0;Invalidate();}return; }
        int index=Math.Min(visible.Length-1,(int)((x-plot.X)*visible.Length/plot.Width));
        Day d=visible[index];
        if(d.Epoch==Selected)return;
        Selected=d.Epoch;
        tip.Show(d.Date.ToString("ddd, MMM d")+"\n"+(d.Energy.HasValue?Format(d.Energy,"0.##"," Wh"):"No recorded reading")+(d.Partial?"  (partial)":"")+"\nHighest charger output   "+Format(d.Peak,"0.#"," W")+"\nNet battery   "+Format(d.Charge-d.Discharge,"+0.#;-0.#;0"," Wh"),this,e.X+8,e.Y-68,6000);
        Invalidate();
    }
    private void Chart(Graphics g,float w,float h,float top)
    {
        TextAt(g,"Daily solar",24,top,w-200,32,19,ink,true);
        TextAt(g,Days.Count==0?HistoryMessage:"Last "+Period+" days   /   Wh",w*.44f,top,w*.56f-24,32,13,muted,false,true);
        if(Days.Count==0||h-top<122)return;
        DateTime end=Days.Last().Value.Date;
        var byDate=Days.Values.GroupBy(d=>d.Date).ToDictionary(p=>p.Key,p=>p.Last());
        visible=Enumerable.Range(1,Period).Select(i=>end.AddDays(i-Period)).Select(d=>byDate.ContainsKey(d)?byDate[d]:new Day{Date=d,Epoch=-d.Ticks}).ToArray();
        double max=Math.Max(1,visible.Max(d=>d.Energy??0));
        double tick=Math.Pow(10,Math.Floor(Math.Log10(max)))/4;
        max=Math.Ceiling(max/tick)*tick;
        plot=new RectangleF(82,top+56,w-110,h-top-104);
        using(var pen=new Pen(line))
            for(int i=0;i<=4;i++){
                float y=plot.Bottom-plot.Height*i/4;
                g.DrawLine(pen,plot.Left,y,plot.Right,y);
                TextAt(g,(max*i/4).ToString("0.#"),4,y-12,65,24,12,muted,false,true);
            }
        float slot=plot.Width/Period, bw=Math.Min(slot*.62f,58);
        using(var brush=new LinearGradientBrush(plot,Color.FromArgb(131,255,211),Color.FromArgb(22,125,106),90f))
        using(var highlight=new SolidBrush(mint))
        using(var zero=new SolidBrush(muted))
            for(int i=0;i<visible.Length;i++){
                Day d=visible[i];float x=plot.Left+(i+.5f)*slot;
                if(d.Energy.HasValue){
                    float bar=Math.Max(2,(float)(plot.Height*d.Energy.Value/max));
                    Brush fill=Selected==d.Epoch?(Brush)highlight:d.Energy==0?(Brush)zero:brush;
                    using(var barShape=Studio.Shape(x-bw/2,plot.Bottom-bar,bw,bar,Math.Min(bar/2,Math.Min(6,bw*.24f))))g.FillPath(fill,barShape);
                    if(slot>72)Centered(g,d.Energy.Value.ToString("0.#"),x,plot.Bottom-bar-24,ink);
                }
                if(i%Math.Max(1,(int)Math.Ceiling(56/slot))==0)Centered(g,d.Date.ToString("MMM d"),x,plot.Bottom+7,muted);
            }
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        base.OnPaint(e);
        // Keep the background behind all live content.
        Studio.Sunlight(e.Graphics,this);
        RenderPage(e.Graphics);
    }
    private void RenderPage(Graphics g)
    {
        g.TextRenderingHint=System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
        float scale=Section==0?1:(float)ScaleFactor, w=Width/scale,h=Height/scale;
        g.ScaleTransform(scale,scale);
        g.SmoothingMode=SmoothingMode.AntiAlias;
        destinations.Clear();plot=RectangleF.Empty;chartX=chartY=0;
        var b=Get(Get(Snapshot,"battery"),"jbd");
        if(!Online||!Yes(Get(b,"fresh")))b=null;
        var registry=ListOf(Get(Snapshot,"modular_devices"));
        var sources=ListOf(Get(Snapshot,"controllers")).Where(c=>Yes(Get(c,"enabled"))).OrderBy(c=>Number(Get(registry.FirstOrDefault(d=>Equals(Get(d,"id"),Get(c,"id"))),"display_order"))??65535).ToArray();
        var totals=ListOf(Get(Get(Snapshot,"daily_energy"),"controllers")).Select(c=>Number(Get(c,"energy_wh"))).ToArray();
        double? today=Online&&totals.Length>0&&totals.All(v=>v.HasValue)?totals.Sum():null;
        if(w<240||h<180)return;
        if(Section==0){Overview(g,w,h,b,sources,today);return;}
        string title=new[]{"Power flow","Battery","Solar","History"}[Section];
        TextAt(g,title,26,8,w-320,51,34,ink,true);
        if(Section==1){Battery(g,w,h,b);return;}
        float left=32,width=w-80,half=(width-16)/2,y=100;
        float banner=Math.Min(146,Math.Max(98,h*.181f));
        Studio.Surface(g,left,y,width,banner);
        if(Section==3){
            var rows=Days.Values.Where(d=>d.Date>Days.Last().Value.Date.AddDays(-Period)).ToList();
            var sampled=rows.Where(d=>d.Energy.HasValue).ToArray();
            var battery=rows.Where(d=>d.Charge.HasValue&&d.Discharge.HasValue).ToArray();
            double? net=battery.Length==0?(double?)null:battery.Sum(d=>d.Charge-d.Discharge);
            Reading(g,left+20,y,half-24,banner,"Solar generated",Energy(sampled.Length==0?(double?)null:sampled.Sum(d=>d.Energy)),sampled.Length+" recorded days"+(sampled.Length<Period||sampled.Any(d=>d.Partial)?"   ·   Recording gaps":""),ink);
            Reading(g,left+half+20,y,half-22,banner,"Net battery",Energy(net),battery.Length+" days with battery readings",mint);
            y+=banner+16;
            SolarChart(g,left,y,half,h-y-12);
            Trace(g,left+half+16,y,half,h-y-12,0,Period);
            return;
        }
        var powered=sources.Where(c=>Online&&Yes(Get(c,"fresh"))&&LiveChargePower(c).HasValue).ToList();
        double? watts=powered.Count==0?(double?)null:powered.Sum(c=>LiveChargePower(c));
        Reading(g,left+20,y,half-24,banner,"Charge power",Format(watts,"#,0.#"," W"),powered.Count+" of "+sources.Length+" reporting",ink);
        Reading(g,left+half+20,y,half-22,banner,"Generated today",Energy(today),"All recorded chargers",ink);
        y+=banner+12;
        TextAt(g,"Charge controllers",left,y,width,31,18,ink,true);
        y+=36;
        var daily=ListOf(Get(Get(Snapshot,"daily_energy"),"controllers"));
        int columns=Math.Max(1,Math.Min(sources.Length,(int)(width/195)));
        float card=(width-(columns-1)*14)/columns;
        float height=Math.Max(117,Math.Min(217,h*.246f));
        for(int i=0;i<sources.Length;i++){
            var c=sources[i];bool fresh=Online&&Yes(Get(c,"fresh"));
            var recorded=daily.FirstOrDefault(d=>Equals(Get(d,"controller"),Get(c,"id")));
            float x=left+i%columns*(card+14),yy=y+i/columns*(height+12);
            Studio.Surface(g,x,yy,card,height);
            float cx=x+card/2;Color accent=SourceColor(c);
            if(height>155)Studio.Icon(g,7,cx-15,yy+12,30);
            Caption(g,Convert.ToString(Get(c,"name")),cx,yy+height*.30f-6,card-10,15,ink);
            Caption(g,fresh?Convert.ToString(Get(c,"stage"))+"    "+Field(c,"pv_voltage_v","0.#"," V PV"):"Unavailable",cx,yy+height*.30f+14,card-10,12,muted,false);
            Caption(g,fresh?Format(LiveChargePower(c),"0.#"," W"):"—",cx,yy+height*.58f,card-6,Math.Min(28,height*.163f),accent);
            Studio.Round(g,line,x+18,yy+height*.72f,card-36,1,0);
            Caption(g,Online?"Today    "+Energy(Number(Get(recorded,"energy_wh"))):"Unavailable",cx,yy+height*.85f,card-6,14,ink);
        }
        if(sources.Length==0)TextAt(g,"No enabled chargers",left,y,width,38,16,muted);
        y+=sources.Length==0?48:((sources.Length+columns-1)/columns)*(height+12);
        SolarChart(g,left,y,half,h-y-12);
        Trace(g,left+half+16,y,half,h-y-12,2,Period);
    }

    private Color SourceColor(object c)
    {
        string type=Convert.ToString(Get(c,"type"))+" "+Convert.ToString(Get(c,"kind"));
        return type.IndexOf("ProStar",StringComparison.OrdinalIgnoreCase)>=0?sun:type.IndexOf("SmartSolar",StringComparison.OrdinalIgnoreCase)>=0?Color.FromArgb(95,183,255):mint;
    }
    private string Energy(double? wh){return Math.Abs(wh??0)>=1000?Format(wh/1000,"#,0.##"," kWh"):Format(wh,"#,0.#"," Wh");}
    private void Reading(Graphics g,float x,float y,float width,float height,string title,string value,string note,Color color){
        TextAt(g,title,x,y+9,width,23,15,muted,true);
        TextAt(g,value,x-2,y+29,width,height-58,Math.Min(44,height*.32f),color,true);
        TextAt(g,note,x,y+height-31,width,22,13,muted);
    }
    private void SolarChart(Graphics g,float x,float y,float w,float h){
        if(h<135)return;
        Studio.Surface(g,x,y,w,h);
        chartX=x;chartY=y;
        var previous=g.Save();
        g.TranslateTransform(x,y);
        Chart(g,w,h,11);
        g.Restore(previous);
    }
    private void Trace(Graphics g,float x,float y,float width,float height,int metric,int days)
    {
        if(height<135)return;
        Studio.Surface(g,x,y,width,height);
        TextAt(g,metric==0?"Battery level":metric==1?"Cell voltage spread":"Solar production",x+18,y+10,width-36,27,17,ink,true);
        TextAt(g,metric==0?"Last reading each day":metric==1?"Largest difference each day":"Daily yield in Wh",x+18,y+35,width-36,20,13,muted);
        var anchor=Number(Get(Get(Snapshot,"daily_energy"),"day_start_epoch"));
        if(!anchor.HasValue)return;
        double[] samples=new double[days];double high=metric==0?100:4;
        int last=-1;
        for(int i=0;i<days;i++){
            double[] pair;
            long stamp=(long)anchor.Value-(days-1-i)*86400L;
            Day day;
            samples[i]=metric==2?(Days.TryGetValue(stamp,out day)?day.Energy??double.NaN:double.NaN):Measures.TryGetValue(stamp,out pair)?pair[metric]:double.NaN;
            if(!double.IsNaN(samples[i])){last=i;high=Math.Max(high,samples[i]);}
        }
        if(last<0){Caption(g,LevelMessage,x+width/2,y+height*.61f,width,14,muted);return;}
        TextAt(g,Format(samples[last],"0.#",metric==0?"%":metric==1?" mV":" Wh"),x+width-129,y+13,110,27,19,mint,true,true);
        float l=x+53,r=x+width-28,top=y+74,bottom=y+height-32;
        using(var pen=new Pen(line)){
            for(int i=0;i<=4;i++){
                float yy=bottom-(bottom-top)*i/4;
                g.DrawLine(pen,l,yy,r,yy);TextAt(g,(high*i/4).ToString("0.#"),x+4,yy-11,38,22,12,muted,false,true);
            }
        }
        PointF? previous=null;
        using(var dot=new SolidBrush(mint))
        using(var pen=new Pen(mint,2.5f))
        using(var fill=new LinearGradientBrush(new PointF(l,top),new PointF(l,bottom),Color.FromArgb(111,mint),Color.FromArgb(2,mint))){
            for(int i=0;i<days;i++){
                float xx=l+(r-l)*i/(days-1);
                if(i%Math.Max(1,(int)Math.Ceiling(days*58/(r-l)))==0){
                    var date=new DateTime(1970,1,1).AddSeconds(anchor.Value).AddDays(i+1-days);
                    Caption(g,date.ToString("MMM d"),xx,bottom+16,68,12,muted,false);
                }
                if(double.IsNaN(samples[i])){previous=null;continue;}
                var point=new PointF(xx,bottom-(float)(samples[i]/high)*(bottom-top));
                if(previous.HasValue){
                    g.FillPolygon(fill,new[]{new PointF(previous.Value.X,bottom),previous.Value,point,new PointF(point.X,bottom)});
                    g.DrawLine(pen,previous.Value,point);
                }
                g.FillEllipse(dot,xx-3,point.Y-3,6,6);previous=point;
            }
        }
    }
    // A timed request can be acknowledged while the pad feedback bit stays clear.
    public static string HeaterStatus(object b){
        if(!Yes(Get(b,"fresh")))return "Unavailable";
        if(Yes(Get(b,"heater_command_retry_suppressed")))return "Unavailable";
        if(Yes(Get(b,"heater_timed_requested"))){
            if(Yes(Get(b,"heater_timed_waiting"))||!(Number(Get(b,"heater_timed_last_ack_ms"))>0))return "Starting";
            return "Heat requested";
        }
        if(Yes(Get(b,"heater_timed_window_open")))return "Stopping";
        if(Yes(Get(b,"heater_state_known"))&&Yes(Get(b,"heater_on")))return "Heating";
        return Convert.ToString(Get(b,"heater_mode"))=="off"?"Battery managed":"No heat requested";
    }
    private void Battery(Graphics g,float w,float h,object b)
    {
        float width=w-80,height=Math.Max(208,Math.Min(310,h*.36f)),x=32,y=102,half=(width-16)/2;
        Studio.Surface(g,x,y,width,height);
        TextAt(g,"Pack status",x+20,y+17,165,32,20,ink,true);
        var guard=Get(Get(Snapshot,"charge_voltage"),"backstop");
        bool high=Yes(Get(guard,"cell_high")),hold=Yes(Get(guard,"holding"));
        var flags=Number(Get(b,"protection_flags"));
        TextAt(g,high?"High cell voltage":hold?"Charge protection active":flags==0?"●  BMS protections clear":flags.HasValue?"Protection active":"Unavailable",x+162,y+17,245,32,13,!hold&&!high&&flags==0?mint:sun);
        var limit=Number(Get(guard,"cell_limit_mv"));
        if(limit.HasValue) TextAt(g,"Highest cell  "+Format(Number(Get(guard,"highest_cell_mv"))/1000,"0.000"," V")+"    ·    Cutoff  "+Format(limit/1000,"0.00"," V"),x+width-335,y+17,315,32,13,high?sun:muted,true,true);
        var soc=Number(Get(b,"soc_pct"));float cx=x+height*.44f,cy=y+height*.515f,r=height*.269f;
        using(var ring=new Pen(Color.FromArgb(57,61,61),10)){
            g.DrawEllipse(ring,cx-r,cy-r,r*2,r*2);ring.Color=mint;
            if(soc.HasValue)g.DrawArc(ring,cx-r,cy-r,r*2,r*2,-90,(float)Math.Min(360,Math.Max(0,soc.Value*3.6)));
        }
        Caption(g,Format(soc,"0","%"),cx,cy-6,r*2,r*.49f,ink);
        Caption(g,"State of charge",cx,cy+23,r*2,12,muted,false);
        float start=x+height*.91f,unit=(width-height*.91f)/4;
        TextAt(g,"Battery power",start,cy-71,250,26,14,muted);
        TextAt(g,Field(b,"power_w","0.#"," W"),start,cy-49,320,58,42,ink,true);
        var labels=new[]{"Voltage","Current","Remaining","Cell spread"};
        var fields=new[]{Field(b,"voltage_v","0.00"," V"),Field(b,"current_a","0.00"," A"),Field(b,"remaining_ah","0.#"," Ah"),Field(b,"cell_delta_mv","0.#"," mV")};
        for(int i=0;i<4;i++){
            TextAt(g,fields[i],start+i*unit,cy+14,unit-6,26,18,ink,true);
            TextAt(g,labels[i],start+i*unit,cy+39,unit-6,20,13,muted);
        }
        TextAt(g,"Battery charge cycles      "+Field(b,"cycle_count","0",""),x+20,y+height-34,280,26,14,muted);
        var cells=Yes(Get(b,"cells_fresh"))?ListOf(Get(b,"cells_mv")):new object[0];
        TextAt(g,string.Join("      ",cells.Select((v,i)=>"Cell "+(i+1)+"   "+Format(Number(v)/1000,"0.000"," V"))),start,y+height-35,width-height*.91f-20,26,13,muted,false,true);
        float by=y+height+14;
        var probes=Yes(Get(b,"fresh"))?ListOf(Get(b,"temperatures_c")).Select(Number).ToArray():new double?[0];
        var temps=probes.Where(v=>v.HasValue).ToList();
        string probeText=string.Join("      ",probes.Select((v,index)=>"P"+(index+1)+"   "+Format(v,"0.0"," °C")));
        bool paired=b is Dictionary<string,object>&&((Dictionary<string,object>)b).ContainsKey("heater_preheat_c");
        double? preheat=paired?Number(Get(b,"heater_preheat_c")):(temps.Count==0?null:temps.Min());
        for(int i=0;i<2;i++){
            float xx=x+i*(half+16);Studio.Surface(g,xx,by,half,92);
            if(i==0)TextAt(g,probeText,xx+147,by+49,half-166,30,14,ink,false,true);
            TextAt(g,i==0?"Battery temperature":"Battery status",xx+17,by+9,half-36,22,15,ink,true);
            TextAt(g,i==0?(paired?"Preheat · colder of P2 and P3":"Coldest probe"):HeaterStatus(b),xx+17,by+30,half-36,18,12,muted);
            TextAt(g,i==0?Format(preheat,"0.#"," °C"):Convert.ToString(Get(b,"flow_state")??"Unavailable"),xx+16,by+48,half-35,36,26,mint,true);
        }
        float gy=by+106;
        Trace(g,x,gy,half,h-gy-12,0,7);Trace(g,x+half+16,gy,half,h-gy-12,1,7);
    }
    private float chartX,chartY;
    public event Action<int> PageRequested;
    public Control Quick;
    private readonly Dictionary<RectangleF,int> destinations=new Dictionary<RectangleF,int>();
    private static int SideWidth(float width){return (int)Math.Min(272,Math.Max(256,width*.213f));}
    public void ArrangeQuick()
    {
        if(Quick==null||Section!=0)return;
        int width=SideWidth(Width);
        Quick.Bounds=new Rectangle(Width-48-width,101,width,Math.Max(1,Height-110));
    }
    protected override void OnResize(EventArgs e){base.OnResize(e);ArrangeQuick();}
    protected override void OnMouseClick(MouseEventArgs e)
    {
        base.OnMouseClick(e);
        if(Section!=0||e.Button!=MouseButtons.Left||PageRequested==null)return;
        foreach(var hit in destinations)
            if(hit.Key.Contains(e.X,e.Y)){PageRequested(hit.Value);return;}
    }
    private static void Caption(Graphics g,string text,float x,float y,float w,float size,Color color,bool strong=true)
    {
        using(var font=new Font(strong?"Segoe UI Semibold":"Segoe UI",size,GraphicsUnit.Pixel))
        using(var brush=new SolidBrush(color))
        using(var fmt=new StringFormat{Alignment=StringAlignment.Center,LineAlignment=StringAlignment.Center,Trimming=StringTrimming.EllipsisCharacter,FormatFlags=StringFormatFlags.NoWrap})
            g.DrawString(text,font,brush,new RectangleF(x-w/2,y-size,w,2*size),fmt);
    }
    private void Overview(Graphics g,float w,float h,object b,object[] sources,double? today)
    {
        const float x=32,y=101;
        float side=SideWidth(w),area=h-y-9,center=x+side+16,body=w-2*center-16;
        if(area<195||body<120)return;
        TextAt(g,"Power flow",x,8,385,51,34,ink,true);
        string mode=Online?Convert.ToString(Get(Get(Snapshot,"solar_automation"),"mode")):"";
        TextAt(g,!Online?Loading?"Connecting...":"Offline":mode=="storage"?"Storage  ›":mode=="active"?"Active camping  ›":"",x+2,56,270,24,15,mint,true);
        destinations[new RectangleF(x,56,118,24)]=4;
        float bp=area*.502f;
        Studio.Surface(g,x,y,side,bp);
        Studio.Surface(g,x,y+bp+14,side,area-bp-14);
        destinations[new RectangleF(x,y,side,bp)]=1;
        destinations[new RectangleF(x,y+bp+14,side,area-bp-14)]=3;
        float r=Math.Min(side*.155f,bp*.145f),cx=x+side*.248f,cy=y+bp*.32f;
        var soc=Number(Get(b,"soc_pct"));
        using(var ring=new Pen(Color.FromArgb(50,54,53),7))
        using(var ticks=new Pen(Color.FromArgb(91,98,97),1)){
            g.DrawEllipse(ring,cx-r,cy-r,r*2,r*2);
            for(int i=0;i<60;i++){
                float a=(float)Math.Sin(i*Math.PI/30),u=(float)Math.Cos(i*Math.PI/30);
                g.DrawLine(ticks,cx+a*(r+5),cy+u*(r+5),cx+a*(r+7),cy+u*(r+7));
            }
            ring.Color=mint;
            if(soc.HasValue)g.DrawArc(ring,cx-r,cy-r,r*2,r*2,-90,(float)Math.Max(0,Math.Min(360,soc.Value*3.6)));
        }
        Caption(g,Format(soc,"0","%"),cx,cy,110,r*.6f,ink);
        double? power=Number(Get(b,"power_w"));
        TextAt(g,power<0?"Battery discharging":power>0?"Battery charging":power==0?"No current detected":"Battery",x+side*.47f,cy-28,side*.515f,19,12,muted,true);
        TextAt(g,Format(power.HasValue?(double?)Math.Abs(power.Value):null,"0.#"," W"),x+side*.47f,cy-8,side*.51f,36,24,ink,true);
        var powers=sources.Where(c=>Online&&Yes(Get(c,"fresh"))).Select(c=>LiveChargePower(c)).ToArray();
        var policy=Online?Get(Snapshot,"solar_automation"):null;
        bool storage=mode=="storage";
        string target=storage?Field(policy,"soc_low_pct","0","%")+" – "+Field(policy,"soc_high_pct","0","%"):Field(policy,"active_soc_target_pct","0","%");
        string[] keys={"Voltage","Current",powers.Length<sources.Length?"Solar · partial":"Solar",storage?"Storage band":"Charge target"};
        string[] values={Field(b,"voltage_v","0.00"," V"),Field(b,"current_a","0.00"," A"),Format(powers.Any(p=>p.HasValue)?powers.Sum():null,"0"," W"),target};
        for(int i=0;i<4;i++){
            float row=y+bp*(.50f+i*.079f)+(i==3?11:0);
            if(i==3)Studio.Round(g,line,x+16,row-6,side-32,1,0);
            TextAt(g,keys[i],x+16,row,side*.54f,23,13,muted,i==3);
            TextAt(g,values[i],x+16,row,side-32,23,14,i==3?mint:ink,true,true);
        }
        if(storage&&soc.HasValue&&bp>259){
            float cy2=y+bp*.91f;
            Studio.Round(g,line,x+16,cy2,side-32,5,2);
            float low=(float)(Number(Get(policy,"soc_low_pct"))??0),high=(float)(Number(Get(policy,"soc_high_pct"))??0);
            if(high>low)Studio.Round(g,mint,x+16+(side-32)*low/100,cy2,(side-32)*(high-low)/100,5,2);
            Studio.Round(g,ink,x+16+(side-32)*(float)soc.Value/100,cy2-4,3,13,1);
        }
        var boundaries=Online?ListOf(Get(Get(Snapshot,"daily_energy"),"boundaries")):new object[0];
        Func<string,object> daily=id=>boundaries.FirstOrDefault(o=>Convert.ToString(Get(o,"controller"))==id);
        Func<string,double?> wh=id=>Number(Get(daily(id),"energy_wh"));
        var net=Number(Get(daily("_net_solar"),"covered_s"))>0?wh("_net_solar"):null;
        var balance=wh("_battery_charge")-wh("_battery_discharge");
        float baseY=y+bp+14,bh=area-bp-14;
        baseY+=Math.Max(0,(bh-214)/2);bh=Math.Min(214,bh);
        TextAt(g,"Today",x+17,baseY+9,side-32,30,19,ink,true);
        for(int i=0;i<2;i++){
            float yy=baseY+40+i*(bh-42)/2;
            if(i==1)Studio.Round(g,line,x+16,yy-1,side-32,1,0);
            TextAt(g,i==1?"Net battery  ›":net.HasValue?"Net solar  ›":"Solar generated  ›",x+16,yy,side-32,24,14,muted,true);
            TextAt(g,Format(i==1?(balance.HasValue?(double?)Math.Abs(balance.Value):null):net.HasValue?(double?)Math.Abs(net.Value):today,"#,0"," Wh"+(i==1?balance<0?" out":balance>0?" in":"":net<0?" deficit":net>0?" surplus":"")),x+15,yy+22,side-30,32,23,ink,true);
            if(bh>198)TextAt(g,i==1?(Yes(Get(daily("_battery_charge"),"partial"))||Yes(Get(daily("_battery_discharge"),"partial"))?"Partial day":""):net.HasValue?Format(today,"#,0"," Wh generated"):Format(wh("_heater"),"#,0"," Wh heater estimate"),x+16,yy+54,side-32,20,13,muted);
        }
        Studio.Surface(g,center,y,body,area);
        if(Online)Flow(g,center,y,body,area,b,sources.Where(c=>Yes(Get(c,"fresh"))).ToArray());
        else Caption(g,"Waiting for live readings",w/2,y+area/2,body,15,muted);
    }
    private void Cable(Graphics g,PointF a,PointF b,Color accent,double? watts)
    {
        bool lit=watts.HasValue&&Math.Abs(watts.Value)>.01;
        float mid=(a.Y+b.Y)/2;bool lateral=Math.Abs(b.X-a.X)>2*Math.Abs(b.Y-a.Y);
        using(var path=new GraphicsPath())
        using(var pen=new Pen(lit?Color.FromArgb(48,accent):Color.FromArgb(55,62,61),lit?10:1.4f)){
            if(lateral)path.AddBezier(a,new PointF((a.X+b.X)/2,a.Y),new PointF((a.X+b.X)/2,b.Y),b);
            else path.AddBezier(a,new PointF(a.X,mid),new PointF(b.X,mid),b);
            g.DrawPath(pen,path);
            if(!lit)return;
            pen.Width=1.8f+Math.Min(2,(float)Math.Sqrt(Math.Abs(watts.Value))/12);
            pen.Color=accent;g.DrawPath(pen,path);
            float phase=(float)((animationClock.Elapsed.TotalSeconds*(.22+Math.Min(.5,Math.Sqrt(Math.Abs(watts.Value))*.018)))%1);
            if(watts<0)phase=1-phase;
            if(!SystemInformation.IsMenuAnimationEnabled)return;
            for(int i=0;i<3;i++){
                float t=(phase+i)/3,u=1-t;
                float px=a.X*u*u*(u+3*t)+b.X*t*t*(t+3*u);
                float py=a.Y*u*u*u+3*mid*t*u+b.Y*t*t*t;
                if(lateral){px=a.X*u*u*u+1.5f*(a.X+b.X)*t*u+b.X*t*t*t;py=a.Y*u*u*(u+3*t)+b.Y*t*t*(t+3*u);}
                g.FillEllipse(Brushes.White,px-2,py-2,4,4);
            }
        }
    }
    private readonly Stopwatch animationClock=Stopwatch.StartNew();
    private void Pin(Graphics g,PointF p,string label,string value,int icon,int target,Color color,float r,int align=0)
    {
        for(int k=8;k>0;k-=2)using(var glow=new SolidBrush(Color.FromArgb(7,color)))g.FillEllipse(glow,p.X-r-k,p.Y-r-k,2*r+2*k,2*r+2*k);
        using(var pen=new Pen(color,1.35f)){
            g.FillEllipse(Brushes.Black,p.X-r,p.Y-r,2*r,2*r);
            g.DrawEllipse(pen,p.X-r,p.Y-r,2*r,2*r);
        }
        float s=r*1.04f;
        Studio.Icon(g,icon,p.X-s/2,p.Y-s/2,s);
        float labelX=p.X+align*(r+54),labelY=align==0?p.Y+r+11:p.Y-10;
        if(icon==10){labelX=p.X;labelY=p.Y+12;Studio.Round(g,Studio.Face,p.X-22,p.Y+3,44,18,7);}
        Caption(g,label,labelX,labelY,align==0?132:102,icon==10?10:13,ink);
        if(value!="")Caption(g,value,labelX,labelY+18,align==0?155:105,value.Contains(" W")&&!value.Contains("measured")?16:13,value.Contains(" W")&&!value.StartsWith("0 ")?color:muted);
        destinations[new RectangleF(p.X-r,p.Y-r,r*2,r*2)]=target;
    }
    private void Flow(Graphics g,float x,float y,float w,float h,object b,object[] solar)
    {
        var flow=Get(Snapshot,"ac_flow");
        var equipment=ListOf(Get(Snapshot,"modular_devices")).Where(c=>Yes(Get(c,"enabled"))).ToArray();
        Func<string,string> name=kind=>Convert.ToString(Get(equipment.FirstOrDefault(c=>Convert.ToString(Get(c,"type"))==kind),"name"));
        Func<string,bool> on=key=>Yes(Get(flow,key));
        var blue=Color.FromArgb(105,183,255);
        float r=Math.Max(13,Math.Min(22,h*.034f)),edge=Math.Max(69,w*.175f);
        var bus=new PointF(x+w/2,y+h*.368f);
        var inv=new PointF(bus.X,y+h*.513f);
        var bat=new PointF(x+edge,inv.Y);
        var dc=new PointF(x+w-edge,inv.Y);
        var charger=new PointF(x+Math.Max(122,w*.279f),bus.Y);
        var vehicle=new PointF(x+w-Math.Max(122,w*.279f),bus.Y);
        var ats=new PointF(bus.X,y+h*.82f);
        var linePower=new PointF(x+Math.Max(130,w*.25f),ats.Y-h*.05f);
        var gen=new PointF(linePower.X,ats.Y+h*.05f);
        var loads=new PointF(dc.X,ats.Y);
        bool hasInv=name("Inverter")!=""&&(on("inverter_load_fresh")||Get(flow,"source_a_available") is bool);
        bool dcKnown=on("camper_dc_master_known")||on("camper_dc_load_fresh");
        bool aux=name("AC Charger")!=""&&on("ac_charger_enable_known"),truck=name("Renogy")!=""&&on("renogy_enable_known");
        bool generator=name("Generator")!=""&&Yes(Get(Get(Snapshot,"generator"),"running_known"));
        bool lineKnown=Get(flow,"source_b_available") is bool,output=on("ats_output_ac_valid");
        bool atsKnown=Get(flow,"ats_output_ac_valid") is bool;
        var meter=Get(flow,"ac_meter");
        var ac=Yes(Get(meter,"fresh"))?Number(Get(meter,"power_w")):null;
        var input=on("inverter_load_fresh")?Number(Get(flow,"inverter_load_w")):null;
        var dcLoad=on("camper_dc_load_fresh")?Number(Get(flow,"camper_dc_load_w")):null;
        string supplying=Convert.ToString(Get(flow,"supplying_source"));
        for(int i=0;i<2;i++){
            float yy=y+(i==0?14:h*.69f);
            TextAt(g,i==0?"⎓   DC power":"∿   AC power",x+18,yy,116,24,13,i==0?mint:blue,true);
            Studio.Round(g,line,x+121,yy+12,w-142,1,0);
        }
        for(int i=0;i<solar.Length;i++){
            var pos=new PointF(solar.Length==1?bus.X:x+edge+(w-2*edge)*i/(solar.Length-1),y+h*.163f);
            Cable(g,new PointF(pos.X,pos.Y+r+41),bus,mint,LiveChargePower(solar[i]));
            Pin(g,pos,Convert.ToString(Get(solar[i],"name")),Format(LiveChargePower(solar[i]),"0.#"," W"),7,2,mint,r);
        }
        if(aux)Cable(g,charger,bus,mint,null);
        if(truck)Cable(g,vehicle,bus,mint,null);
        if(b!=null)Cable(g,bus,bat,mint,Number(Get(b,"power_w")));
        if(dcKnown)Cable(g,bus,dc,mint,dcLoad);
        if(hasInv)Cable(g,bus,inv,mint,input);
        if(atsKnown){
            if(hasInv)Cable(g,new PointF(inv.X,inv.Y+r+43),ats,blue,output&&supplying=="source-a"?ac:null);
            if(lineKnown)Cable(g,linePower,ats,blue,output&&supplying=="source-b"&&!on("generator_running")?ac:null);
            if(generator)Cable(g,gen,ats,blue,output&&supplying=="source-b"&&on("generator_running")?ac:null);
            if(output||ac.HasValue)Cable(g,ats,loads,blue,output?ac:null);
            Pin(g,ats,"Transfer",on("ats_fault")?"Fault":!output?"No output":supplying=="source-a"?"Inverter":supplying=="source-b"?(on("generator_running")?"Generator":"Line Power"):"Output live",16,4,blue,r);
        }
        if(aux)Pin(g,charger,name("AC Charger"),on("ac_charger_enabled")?"Enabled":on("ac_charger_source_permitted")?"Available":"Off",8,4,mint,r,-1);
        if(truck)Pin(g,vehicle,name("Renogy"),on("renogy_enabled")?"Enabled":on("vehicle_power_available")?"Available":"Input off",9,4,mint,r,1);
        if(b!=null||solar.Length>0||dcKnown||hasInv)Pin(g,bus,"DC bus","",10,1,mint,r+9);
        if(b!=null)Pin(g,bat,"Battery",Number(Get(b,"power_w"))==0?"No current detected":Field(b,"power_w","0;0;0"," W"),11,1,mint,r);
        if(hasInv)Pin(g,inv,name("Inverter"),input>0?Format(input,"0"," W"):on("source_a_available")?"Available":"AC off",12,4,mint,r);
        if(dcKnown)Pin(g,dc,"Camper DC loads",dcLoad.HasValue?Format(dcLoad,"0.#"," W"):on("camper_dc_master_enabled")?"Output on":"Output off",13,4,mint,r);
        if(lineKnown)Pin(g,linePower,"Line Power",on("source_b_available")&&!on("generator_running")?"Available":"Inactive",14,4,blue,r,-1);
        if(generator)Pin(g,gen,name("Generator"),on("generator_running")?"Running":"Stopped",15,4,blue,r,-1);
        if(output||ac.HasValue)Pin(g,loads,"AC loads",Format(ac,"0"," W measured"),17,4,blue,r);
        Studio.Round(g,line,x+1,y+h-33,w-2,1,0);
        Caption(g,"Controller"+(Phone==""?"":"          "+Phone),bus.X,y+h-16,w,13,ink);
    }

}

internal static class Studio
{
    public static readonly Color Mint=Color.FromArgb(120,255,220), Rail=Color.FromArgb(10,10,10), Canvas=Color.Black, Face=Color.FromArgb(16,17,17), Dim=Color.FromArgb(183,189,188);
    private static readonly Bitmap art=LoadArt();
    private static Bitmap LoadArt(){
        using(var data=Assembly.GetExecutingAssembly().GetManifestResourceStream("Artwork.png"))
        using(var png=new Bitmap(data))return new Bitmap(png);
    }
    public static void Icon(Graphics g,int id,float x,float y,float size){
        g.DrawImage(art,new RectangleF(x,y,size,size),new RectangleF(id*64,0,64,64),GraphicsUnit.Pixel);
    }
    // Paint one web lighting layer in page coordinates, including inside child panels.
    public static void Sunlight(Graphics g,Control tile){
        var page=tile;
        int x=0,y=0;
        while(page.Parent!=null&&!(page is DesktopReadings)&&!(page is Equipment)){
            x+=page.Left;y+=page.Top;
            page=page.Parent;
        }
        if(!(page is DesktopReadings)&&!(page is Equipment))return;
        var scroll=tile.Parent;
        while(scroll!=null&&scroll!=page){
            var host=scroll as ScrollableControl;
            if(host!=null&&host.AutoScroll&&host!=tile&&host.Parent is Equipment)y-=host.AutoScrollPosition.Y;
            scroll=scroll.Parent;
        }
        // Clip the same image to each native window. Text zoom never moves the sun.
        var state=g.Save();
        g.ResetTransform();
        int sx=art.Width-page.ClientSize.Width+48+x,sy=64+y;
        int left=Math.Max(0,-sx),top=Math.Max(0,64-sy);
        int width=Math.Min(tile.Width,art.Width-sx)-left,height=Math.Min(tile.Height,art.Height-sy)-top;
        if(width>0&&height>0)g.DrawImage(art,new Rectangle(left,top,width,height),sx+left,sy+top,width,height,GraphicsUnit.Pixel);
        g.Restore(state);
    }
    public static void Surface(Graphics g,float x,float y,float w,float h,float radius=19){
        if(w<1||h<1)return;
        using(var path=Shape(x,y,w,h,radius))
        using(var fill=new LinearGradientBrush(new RectangleF(x,y,w,h),Color.FromArgb(14,15,15),Color.FromArgb(7,8,8),85f))
        using(var rim=new Pen(Color.FromArgb(73,77,75))){g.FillPath(fill,path);g.DrawPath(rim,path);}
    }
    public static GraphicsPath Shape(float x,float y,float w,float h,float radius)
    {
        float d=Math.Max(.5f,Math.Min(radius*2,Math.Min(w,h)));
        var p=new GraphicsPath();p.AddArc(x,y,d,d,180,90);p.AddArc(x+w-d,y,d,d,270,90);
        p.AddArc(x+w-d,y+h-d,d,d,0,90);p.AddArc(x,y+h-d,d,d,90,90);p.CloseFigure();return p;
    }
    public static void Round(Graphics g,Color c,float x,float y,float w,float h,float r)
    {
        if(w<=0||h<=0)return;
        using(var p=Shape(x,y,w,h,r))using(var b=new SolidBrush(c))g.FillPath(b,p);
    }

}

internal sealed class SideAction : Button
{
    public int Page;
    public bool Current,Hovering;
    protected override void OnMouseEnter(EventArgs e){Hovering=true;Invalidate();base.OnMouseEnter(e);}
    protected override void OnMouseLeave(EventArgs e){Hovering=false;Invalidate();base.OnMouseLeave(e);}
    protected override void OnPaint(PaintEventArgs e)
    {
        var g=e.Graphics;g.SmoothingMode=SmoothingMode.AntiAlias;g.TextRenderingHint=System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;g.Clear(Studio.Face);
        if(Current||Hovering){
            using(var path=Studio.Shape(2,2,Width-4,Height-4,21))
            using(var brush=new LinearGradientBrush(ClientRectangle,Current?Color.FromArgb(29,111,93):Color.FromArgb(41,41,42),Color.FromArgb(14,28,25),90f))
            using(var rim=new Pen(Current?Studio.Mint:Color.FromArgb(88,88,88))){g.FillPath(brush,path);g.DrawPath(rim,path);}
        }
        // Fit the label and icon to the cell so compact widths never clip navigation text.
        float iconSize=21f,gap=5f,textSize=14f;
        using(var probe=new Font("Segoe UI Semibold",textSize,GraphicsUnit.Pixel)){
            float total=iconSize+gap+g.MeasureString(Text,probe).Width;
            if(total>Width-12){textSize=12f;iconSize=18f;gap=4f;}
        }
        using(var f=new Font("Segoe UI Semibold",textSize,GraphicsUnit.Pixel)){
            float measured=g.MeasureString(Text,f).Width;
            float total=iconSize+gap+measured;
            float start=Math.Max(6f,(Width-total)/2f);
            float top=Math.Max(8f,(Height-iconSize)/2f);
            Studio.Icon(g,Page<4?Page+1:Page,start,top,iconSize);
            var textBounds=new RectangleF(start+iconSize+gap,Math.Max(8f,(Height-f.Height)/2f),Math.Max(1f,Width-(start+iconSize+gap)-6f),f.Height+3f);
            using(var format=new StringFormat(StringFormatFlags.NoWrap)){format.Trimming=StringTrimming.EllipsisCharacter;g.DrawString(Text,f,Current?Brushes.White:Brushes.Gainsboro,textBounds,format);}
        }
        if(Focused&&ShowFocusCues)ControlPaint.DrawFocusRectangle(g,new Rectangle(10,4,Width-20,Height-8),Color.White,Studio.Face);
    }
}
internal sealed class NightMenu : ToolStripProfessionalRenderer
{
    public NightMenu(){RoundedEdges=false;}
    protected override void OnRenderToolStripBackground(ToolStripRenderEventArgs e){e.Graphics.Clear(Studio.Rail);}
    protected override void OnRenderToolStripBorder(ToolStripRenderEventArgs e){using(var p=new Pen(Color.FromArgb(36,47,62)))e.Graphics.DrawLine(p,0,e.ToolStrip.Height-1,e.ToolStrip.Width,e.ToolStrip.Height-1);}
    protected override void OnRenderImageMargin(ToolStripRenderEventArgs e){}
    protected override void OnRenderItemText(ToolStripItemTextRenderEventArgs e){e.TextColor=e.Item.Selected?Studio.Mint:Color.Gainsboro;base.OnRenderItemText(e);}
    protected override void OnRenderMenuItemBackground(ToolStripItemRenderEventArgs e){if(e.Item.Selected||e.Item.Pressed)Studio.Round(e.Graphics,Color.FromArgb(36,58,65),2,1,e.Item.Width-4,e.Item.Height-2,5);}
}
