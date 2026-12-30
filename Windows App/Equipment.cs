// Native Controls and Settings panel for the Solstice Windows client.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Drawing;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Text;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

// Keeps controls and settings on the controller API without creating a second dashboard.
internal sealed class Equipment : Panel
{
    // The panel owns only private controller HTTP operations and never stores credentials.
    private readonly HttpClient api = new HttpClient(new HttpClientHandler { UseProxy = false, AllowAutoRedirect = false, AutomaticDecompression = DecompressionMethods.GZip }) { Timeout = TimeSpan.FromSeconds(30) };
    // JavaScriptSerializer is already used by the native desktop readings implementation.
    private readonly JavaScriptSerializer json = new JavaScriptSerializer();
    // The Overview and Controls page share one command path.
    private readonly Panel quick = new SurfacePanel { Width = 272, Height = 420, BackColor = Studio.Canvas, Padding = new Padding(12,10,12,10), AutoScroll = false };
    // The page body scrolls independently while preserving the selected navigation page.
    private readonly Panel body = new Panel { Dock = DockStyle.Fill, AutoScroll = true, BackColor = Studio.Canvas, Padding = new Padding(32,0,48,16) };
    // Draft settings stay in controls until the owner explicitly saves them.
    private readonly Dictionary<string, TextBox> fields = new Dictionary<string, TextBox>(StringComparer.OrdinalIgnoreCase);
    // Original values allow PUT bodies to contain only intentional edits.
    private readonly Dictionary<string, string> savedValues = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
    // Current endpoint is updated on every Display call.
    private Uri address;
    // Snapshot values are retained for command readback and current-state labels.
    private Dictionary<string, object> snapshot;
    // Settings are loaded from the snapshot when supplied and from the controller when required.
    private Dictionary<string, object> settings;
    // Controls avoid rebuilding while a page is being edited.
    private bool settingsBuilt;
    // Tracks the last dynamic registry so unchanged snapshots do not reset focus.
    private string controlShape = string.Empty;
    // A command is serialized to avoid overlapping physical requests.
    private bool commandBusy;
    // Relay overrides are held only while the native Relays surface is in use.
    private readonly Dictionary<int, RelayRow> relayRows = new Dictionary<int, RelayRow>();
    // The controller's relay lease is renewed without replaying the selected output command.
    private readonly Timer relayRenew = new Timer { Interval = 4000 };
    // The current page-owned lease identifier, if a relay is temporarily under Manual control.
    private string relaySession;

    // Notifies the owning shell that telemetry should be refreshed after a save or command.
    public event Action Changed;
    public event Action OpenRelays;
    public void ScrollToRelays(){
        RelayRow first;
        if(relayRows.TryGetValue(1,out first))body.ScrollControlIntoView(first.Panel);
    }

    // Exposes the compact Overview controls surface.
    public Control Quick { get { return quick; } }

    // Constructs an initially empty native panel with no network work.
    public Equipment()
    {
        quick.Name="QuickControls";quick.AccessibleName="Quick controls";
        quick.AccessibleRole=AccessibleRole.Grouping;
        body.AccessibleName="Equipment and relays";
        Dock = DockStyle.Fill;
        BackColor = Studio.Canvas;
        Controls.Add(body);
        quick.Visible = true;
        quick.ClientSizeChanged+=delegate{
            if(quick.Controls.Count!=1)return;
            var sheet=quick.Controls[0] as Panel;
            if(sheet!=null&&!sheet.IsDisposed)sheet.Height=Fit(sheet,true,quick.ClientSize.Height-quick.Padding.Vertical);
        };
        quick.Controls.Add(new Label{Text="Connecting…",ForeColor=Studio.Dim});
        // Renew an accepted relay lease without replaying the physical output command.
        relayRenew.Tick += async delegate { await RenewRelaySession(); };
        // Leaving Controls releases any temporary relay ownership held by this client.
        VisibleChanged += delegate { if (!Visible) ReleaseRelaySession(); };
    }

    // Renders Controls or Settings from the latest real snapshot while preserving drafts and focus.
    private readonly Panel preferences = new Panel { Dock = DockStyle.Fill, AutoScroll = true, BackColor = Studio.Canvas, Padding = new Padding(32,0,48,16), Visible=false };
    private bool loadingSettings;
    private readonly Label feedback=new Label{Text="Reading settings…",ForeColor=Studio.Dim,Height=27,Width=500};
    private readonly Dictionary<string,Label> states=new Dictionary<string,Label>();
    public bool Busy { get{return commandBusy;} }
    public bool HasDraft {get{return fields.Values.Any(t=>t.Modified);}}
    public void ResetController()
    {
        ReleaseRelaySession();relayRows.Clear();
        feedback.Parent=null;address=null;settings=null;snapshot=null;controlShape=null;settingsBuilt=false;
        savedValues.Clear();fields.Clear();states.Clear();
        Clear(body);Clear(preferences);Clear(quick);
    }
    private static void Clear(Control c){while(c.Controls.Count>0)c.Controls[0].Dispose();}
    public void Display(bool showSettings, Dictionary<string,object> currentSnapshot,Uri controllerAddress)
    {
        // Settings is outside the supervised relay surface, so return any lease before switching pages.
        if(showSettings)ReleaseRelaySession();
        snapshot=currentSnapshot;address=controllerAddress;
        if(preferences.Parent==null)Controls.Add(preferences);
        var devices=DesktopReadings.ListOf(Get(snapshot,"controllers")).Where(c=>Yes(Get(c,"enabled"))).ToArray();
        var registered=DesktopReadings.ListOf(Get(snapshot,"modular_devices")).Where(c=>Yes(Get(c,"enabled"))).ToArray();
        string shape=json.Serialize(registered.Select(c=>new[]{Get(c,"id"),Get(c,"name"),Get(c,"type")}).Concat(devices.Select(c=>new[]{Get(c,"id"),Get(c,"name")})))
            +"|"+Get(Get(snapshot,"ats"),"hardware")+"|"+Get(Get(snapshot,"generator"),"installed")+"|"+Get(Get(snapshot,"local_io"),"camper_dc_do");
        if(shape!=controlShape){
            controlShape=shape;states.Clear();
            MakeControls(quick,true,devices,registered);
            MakeControls(body,false,devices,registered);
        }
        if(showSettings&&!settingsBuilt){BuildSettings();settingsBuilt=true;}
        body.Visible=!showSettings;preferences.Visible=showSettings;
        if(showSettings&&!loadingSettings&&settings==null&&!commandBusy)LoadSettingsIfNeeded();
        UpdateStatuses(devices);
        UpdateRelays();
        if(body.Visible)foreach(Control channel in body.Controls.Find("channels",true))channel.Invalidate();
    }
    private static object Get(object owner,string key){return DesktopReadings.Get(owner,key);}
    private static bool Yes(object value){return DesktopReadings.Yes(value);}
    private static string NameOf(object item){return Convert.ToString(Get(item,"name")??Get(item,"id"));}
    private sealed class SurfacePanel : Panel
    {
        public SurfacePanel(){DoubleBuffered=true;ResizeRedraw=true;BackColor=Studio.Canvas;}
        protected override void OnPaint(PaintEventArgs e){
            base.OnPaint(e);
            var g=e.Graphics;g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            Studio.Surface(g,1,1,Width-3,Height-3);
            if(AccessibleName=="Quick controls")Studio.Sunlight(g,this);
        }
    }
    // Keeps one relay's assignment, feedback and two independent switches together.
    private sealed class RelayRow
    {
        // The row moves as one unit when the Controls page is resized.
        public Panel Panel;
        public bool HoldOn;
        // The assignment remains separate from the observed physical output.
        public Label Title;
        // The feedback line reports the pin and ownership state.
        public Label Feedback;
        public Label Warning;
        // Output is direct in Manual; Automatic hands only this row to Solstice.
        public Switch Output;
        public Switch Automatic;
        public int Channel;
        public string Role;
        // The temporary selection drives the next direct command while feedback catches up.
        public string Requested;
    }
    private static Panel Header(string title){
        var head=new Panel{Height=96,Margin=Padding.Empty,BackColor=Studio.Canvas};
        head.Paint+=delegate(object sender,PaintEventArgs e){
            Studio.Sunlight(e.Graphics,head);
            using(var f=new Font("Segoe UI",34,FontStyle.Bold,GraphicsUnit.Pixel))
                e.Graphics.DrawString(title,f,Brushes.White,0,13);
        };
        head.Resize+=delegate{head.Invalidate();};
        return head;
    }
    private void MakeControls(Control host,bool compact,object[] devices,object[] registry)
    {
        host.SuspendLayout();Clear(host);
        var sheet=new ControlRow{Dock=DockStyle.Top,BackColor=compact?Studio.Face:Studio.Canvas,Name=compact?"QuickSheet":"ControlSheet"};
        host.Controls.Add(sheet);
        var groups=compact?new SurfacePanel[0]:new[]{new SurfacePanel(),new SurfacePanel(),new SurfacePanel()};
        // Relay ownership is a full-width bank below equipment commands, matching the dashboard's Relays view.
        var relayBank=compact?null:new SurfacePanel();
        var columns=new Panel[]{sheet,sheet,sheet};
        if(compact){
            sheet.Controls.Add(new RowLabel{Text="Quick controls",Height=36,Width=128,ForeColor=Color.White,BackColor=Studio.Face,Font=new Font("Segoe UI",17,FontStyle.Bold,GraphicsUnit.Pixel),TextAlign=ContentAlignment.MiddleLeft});
            var jump=new Button{Text="Relay overrides \u203a",Name="openRelays",AccessibleName="Open relay overrides",BackColor=Studio.Face,FlatStyle=FlatStyle.Flat,ForeColor=Studio.Mint,Font=new Font("Segoe UI Semibold",11,GraphicsUnit.Pixel)};
            jump.FlatAppearance.BorderSize=0;
            jump.Click+=delegate{if(OpenRelays!=null)OpenRelays();};
            sheet.Controls.Add(jump);
        }else{
            var head=Header("Controls");sheet.Controls.Add(head);
            var status=new Panel{Height=58,BackColor=Studio.Canvas};
            status.Paint+=delegate(object sender,PaintEventArgs ev){Channels(ev.Graphics,status.Width);};
            status.Name="channels";sheet.Controls.Add(status);
            var names=new[]{"Power","Equipment","Solar chargers"};
            for(int i=0;i<3;i++){
                var group=groups[i];sheet.Controls.Add(group);columns[i]=group;
                group.Controls.Add(new Label{BackColor=Color.Transparent,Text=names[i],Height=32,Width=202,Location=new Point(16,14),ForeColor=Color.White,Font=new Font("Segoe UI Semibold",18,GraphicsUnit.Pixel)});
            }
            relayBank.Controls.Add(new Label{BackColor=Color.Transparent,Text="Relays",Height=32,Width=202,Location=new Point(16,14),ForeColor=Color.White,Font=new Font("Segoe UI Semibold",18,GraphicsUnit.Pixel)});
            sheet.Controls.Add(relayBank);
        }
        Func<string,object> deviceOf=type=>registry.FirstOrDefault(c=>Convert.ToString(Get(c,"type"))==type);
        if(!compact||deviceOf("JBD")!=null)AddAction(columns[0],compact,"Operating mode","system","mode",false);
        if(deviceOf("Inverter")!=null||DualTransfer)AddAction(columns[0],compact,"Camper AC Loads","ats","source",false);
        if(Get(Get(snapshot,"local_io"),"camper_dc_do")!=null||Yes(Get(Get(snapshot,"ac_flow"),"camper_dc_master_known")))
            AddAction(columns[1],compact,"Camper DC loads","camper_dc_loads","mode",true);
        if(!compact&&deviceOf("Inverter")!=null)AddAction(columns[1],false,NameOf(deviceOf("Inverter"))+" remote","inverter","power",true);
        if(deviceOf("Generator")!=null&&Yes(Get(Get(snapshot,"generator"),"installed")))
            AddAction(columns[1],compact,NameOf(deviceOf("Generator")),"generator","start",true);
        if(deviceOf("JBD")!=null)AddAction(columns[1],compact,"Battery heater","jbd","heater",true);
        // The fan is controlled by its assigned output in Relays.
        if(compact){
            // Use the same equipment order as the dashboard, skipping unconfigured devices.
            string[] order={"system","camper_dc_loads","ats","generator","jbd"};
            foreach(Panel row in sheet.Controls.OfType<Panel>().OrderBy(p=>Array.IndexOf(order,(string)p.Tag)).ToArray())
                sheet.Controls.SetChildIndex(row,sheet.Controls.Count-1);
        }
        if(!compact)foreach(object c in devices)AddAction(columns[2],false,NameOf(c),Convert.ToString(Get(c,"id")),"enable",false);
        if(!compact)BuildRelayRows(relayBank);
        Action resize=delegate{
            if(sheet.IsDisposed)return;
            if(compact){
                sheet.Height=Fit(sheet,true,host.ClientSize.Height-host.Padding.Vertical);
                return;
            }
            int w=sheet.ClientSize.Width,col=Math.Max(230,(w-32)/3),full=0;
            sheet.Controls[0].SetBounds(0,0,w,96);
            sheet.Controls["channels"].SetBounds(0,98,w,58);
            for(int i=0;i<3;i++){
                var group=groups[i];group.Left=i*(col+16);group.Top=168;group.Width=i==2?Math.Max(220,w-group.Left):col;
                group.Height=Fit(group,false,0);full=Math.Max(full,group.Bottom);
            }
            if(relayBank!=null){
                relayBank.Width=w;
                relayBank.SetBounds(0,full+16,w,FitRelays(relayBank));
                full=relayBank.Bottom;
            }
            sheet.Height=full+14;
        };
        sheet.Layout+=delegate{if(sheet.Tag!=null){sheet.Tag=null;resize();}};
        int lastWidth=-1;
        sheet.Resize+=delegate{
            if(sheet.IsDisposed||lastWidth==sheet.Width)return;
            lastWidth=sheet.Width;resize();
        };
        host.ResumeLayout(true);resize();
    }
    private void Channels(Graphics g,int w){
        if(snapshot==null||w<300)return;
        g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
        Studio.Surface(g,1,1,w-3,55,18);
        var io=Get(snapshot,"local_io");
        var pins=DesktopReadings.ListOf(Get(io,"inputs")).Concat(DesktopReadings.ListOf(Get(io,"outputs"))).ToArray();
        for(int i=0;i<pins.Length;i++){
            bool input=Get(pins[i],"debounced_known")!=null;
            bool known=Yes(Get(pins[i],input?"debounced_known":"pin_known")),high=Yes(Get(pins[i],input?"debounced_high":"pin_high"));
            int x=(int)((i+.5)*w/pins.Length);
            using(var pen=new Pen(known?high?Studio.Mint:Studio.Dim:Color.Gray,2)){
                if(known&&high)g.FillEllipse(pen.Brush,x-4,11,9,9);else g.DrawEllipse(pen,x-4,11,8,8);
            }
            TextRenderer.DrawText(g,(input?"DI ":"RO ")+Get(pins[i],"channel")+(known?"":" ?"),Font,new Rectangle(x-27,25,54,22),known&&high?Studio.Mint:Studio.Dim,TextFormatFlags.HorizontalCenter|TextFormatFlags.VerticalCenter);
        }
    }
    // Creates the eight independent output rows without hiding unassigned channels.
    private void BuildRelayRows(Panel bank)
    {
        relayRows.Clear();
        for(int channel=1;channel<=8;channel++){
            var row=new RelayRow{Channel=channel,Panel=new ControlRow{Tag="relay"+channel,Height=76,AccessibleName="RO"+channel},
                Title=new Label{BackColor=Studio.Face,UseMnemonic=false,AutoEllipsis=true,ForeColor=Color.White,Font=new Font("Segoe UI Semibold",15,GraphicsUnit.Pixel)},
                Feedback=new Label{BackColor=Studio.Face,UseMnemonic=false,AutoEllipsis=true,ForeColor=Studio.Dim,Font=new Font("Segoe UI",13,GraphicsUnit.Pixel)},
                Warning=new Label{BackColor=Studio.Face,UseMnemonic=false,ForeColor=Color.FromArgb(241,200,133),Font=new Font("Segoe UI",12,GraphicsUnit.Pixel)},
                Output=new Switch{Text="Output",Name="RO"+channel+"Output"},Automatic=new Switch{Text="Auto",Name="RO"+channel+"Auto"}};
            row.Output.Tag="output";row.Automatic.Tag="auto";
            row.Panel.Controls.Add(row.Title);row.Panel.Controls.Add(row.Feedback);row.Panel.Controls.Add(row.Warning);row.Panel.Controls.Add(row.Output);row.Panel.Controls.Add(row.Automatic);
            RelayRow current=row;
            row.Output.Click+=delegate{if(!commandBusy)RelayCommand(current.Channel,current.Output.Active||current.Requested=="on"?"off":"on");};
            row.Automatic.Click+=delegate{if(!commandBusy)RelayCommand(current.Channel,current.Automatic.Active?(current.HoldOn?"on":"off"):"auto");};
            bank.Controls.Add(row.Panel);relayRows[channel]=row;
        }
    }
    // Places labels and both switches in stable columns at desktop and 125 percent DPI.
    private int FitRelays(Panel bank)
    {
        int width=Math.Max(520,bank.ClientSize.Width-30),y=52;
        foreach(RelayRow relay in relayRows.Values.OrderBy(r=>r.Channel)){
            int manual=80,automatic=80,outputX=width-manual-automatic-14;
            relay.Panel.TabIndex=relay.Channel;relay.Panel.SetBounds(15,y,width,106);
            relay.Title.SetBounds(16,8,Math.Max(160,outputX-28),25);
            relay.Feedback.SetBounds(16,31,Math.Max(160,outputX-28),34);
            relay.Warning.SetBounds(16,65,Math.Max(160,outputX-28),39);
            relay.Output.SetBounds(outputX,25,manual,56);
            relay.Automatic.SetBounds(outputX+manual+14,25,automatic,56);
            y+=106;
        }
        return y+12;
    }
    // Resolves the same built-in role vocabulary used by the dashboard wiring map.
    private string RelayRole(int channel)
    {
        object io=Get(snapshot,"local_io");
        var roles=new[]{new[]{"inverter_contactor_do","inverter-contactor","Inverter contactor"},new[]{"line_power_contactor_do","line-power-contactor","Line Power contactor"},new[]{"inverter_do","inverter-remote","Inverter remote"},new[]{"ats_transfer_assist_do","ats-transfer-assist","Transfer assist"},new[]{"ac_charger_do","ac-charger-enable","AC charger SSR"},new[]{"camper_dc_do","camper-dc","Camper DC loads"},new[]{"fan_do","fan","Cabinet fan"},new[]{"renogy_do","renogy-enable","Renogy enable"},new[]{"generator_do","generator","Generator start"},new[]{"furnace_do","furnace","Furnace"},new[]{"spare_do","spare-output","Spare output"}};
        if(object.Equals(Get(io,"assignments_valid"),false))return "";
        foreach(var item in roles)if(!(DualTransfer&&item[1]=="ats-transfer-assist")&&Convert.ToInt32(Get(io,item[0])??0)==channel)return item[1];
        return "";
    }
    // Uses the live wiring map first and an optional saved alias second.
    private string RelayTitle(int channel)
    {
        string role=RelayRole(channel),name=role=="inverter-contactor"?"Inverter contactor":role=="line-power-contactor"?"Line Power contactor":role=="inverter-remote"?"Inverter remote":role=="ac-charger-enable"?"AC charger SSR":role=="camper-dc"?"Camper DC loads":role=="fan"?"Cabinet fan":role=="renogy-enable"?"Renogy enable":role=="generator"?"Generator start":role=="furnace"?"Furnace":role=="ats-transfer-assist"?"Transfer assist":"Unassigned";
        string alias=Convert.ToString(Get(settings,"ro"+channel+"_name"));
        return string.IsNullOrWhiteSpace(alias)||alias==name?name:name+" \u00b7 "+alias;
    }
    // Updates relay labels, owner state and observed pin feedback without inferring a physical result from a command.
    private static string AutoWarning(string role){
        switch(role){
            case "inverter-contactor":return "Do not energize while the Line Power contactor is closed.";
            case "line-power-contactor":return "Do not energize while the inverter contactor is closed.";
            case "inverter-remote":return "Auto checks battery limits before starting the inverter. This is the remote switch.";
            case "ac-charger-enable":return "Do not charge from the inverter. Auto checks Line Power, spare capacity and battery limits.";
            case "camper-dc":return "Auto disconnects DC loads in Storage or at critically low charge.";
            case "fan":return "Auto runs the fan when the cabinet is hot. Check temperature before switching it off.";
            case "renogy-enable":return "Auto requires vehicle power and battery charging permission.";
            case "furnace":return "Auto follows the thermostat. On requests heat without a temperature check.";
            case "generator":return "Use the generator controls for the normal start and stop sequence.";
            case "ats-transfer-assist":return "Auto times this output during transfer. Do not hold it on.";
            case "spare-output":return "Check the connected load before switching this spare output.";
            default:return "Unassigned. Check the wiring before switching this output.";
        }
    }
    private void UpdateRelays()
    {
        if(relayRows.Count==0)return;
        var outputs=DesktopReadings.ListOf(Get(Get(snapshot,"local_io"),"outputs"));
        foreach(RelayRow relay in relayRows.Values){
            var sample=outputs.FirstOrDefault(o=>Convert.ToInt32(Get(o,"channel")??0)==relay.Channel);
            relay.Role=RelayRole(relay.Channel);
            var title="RO"+relay.Channel+"  "+RelayTitle(relay.Channel);
            relay.Title.Text=title;
            bool high=!object.Equals(Get(sample,"active_high"),false);
            bool known=Yes(Get(sample,"pin_known"))&&Get(sample,"pin_high") is bool;
            bool stored=Yes(Get(sample,"latch_known"))&&Get(sample,"latch_high") is bool;
            bool pin=Yes(Get(sample,"pin_high"))==high,latch=Yes(Get(sample,"latch_high"))==high;
            bool mismatch=known&&stored&&pin!=latch;
            string mode=Convert.ToString(Get(sample,"mode")),temporary=Convert.ToString(Get(sample,"temporary"));
            relay.Requested=temporary=="on"||temporary=="off"?temporary:mode=="on"||mode=="off"?mode:null;
            relay.HoldOn=known&&!mismatch?pin:stored&&latch;
            string command=relay.Requested!=null?"Manual "+relay.Requested:"Auto"+(Get(sample,"requested_high") is bool?(Yes(Get(sample,"requested_high"))==high?" on":" off"):"");
            string indication=mismatch?"Output mismatch":!known?"Output unknown":pin?"Output on":"Output off";
            string equipment="";
            if(relay.Role=="line-power-contactor"||relay.Role=="inverter-contactor"){
                var contact=Get(Get(snapshot,"ats"),relay.Role=="inverter-contactor"?"contact_a":"contact_b");
                var io=Get(snapshot,"local_io");
                equipment=!(contact is bool)?"Contact unknown":!Yes(contact)?"Contactor open":known&&!pin?"Contactor still closed":"Contactor closed";
                equipment+=" \u00b7 Camper AC "+(!Yes(Get(io,"camper_ac_known"))?"unknown":Yes(Get(io,"camper_ac_present"))?"on":"off");
            }else if(relay.Role=="inverter-remote"){
                var remote=Get(snapshot,"inverter_remote");
                equipment="Inverter AC "+(!Yes(Get(remote,"feedback_fresh"))?"unknown":Yes(Get(remote,"ac_present"))?"on":"off");
            }else if(relay.Role=="fan"||relay.Role=="furnace"){
                // Match the live sensor assignment and its address without changing relay ownership.
                bool inside=relay.Role=="furnace";
                string location=inside?"Cabin":"Cabinet",name=inside?"Inside sensor":"Cabinet sensor";
                var sensor=DesktopReadings.ListOf(Get(snapshot,"modular_devices")).FirstOrDefault(d=>
                    !object.Equals(Get(d,"enabled"),false)&&Convert.ToString(Get(d,"role"))==location&&
                    (Convert.ToString(Get(d,"type"))=="JRTH424"||Convert.ToString(Get(d,"type"))=="XY-MD02"));
                if(sensor==null)equipment=name+" not configured";
                else if(!DesktopReadings.ListOf(Get(snapshot,"environment_sensors")).Any(d=>
                    Convert.ToString(Get(d,"id"))==Convert.ToString(Get(sensor,"id"))&&Convert.ToString(Get(d,"role"))==location&&
                    Convert.ToString(Get(d,"unit_id"))==Convert.ToString(Get(sensor,"modbus_unit_id"))&&Yes(Get(d,"fresh"))&&
                    Get(d,"temperature_c")!=null&&Get(d,"humidity_pct")!=null))equipment=name+" unavailable";
                else if(inside&&known&&!pin&&relay.Requested==null&&Convert.ToString(Get(Get(snapshot,"thermostat"),"mode"))=="off")equipment="Thermostat off";
            }else if(relay.Role=="renogy-enable"&&object.Equals(Get(Get(snapshot,"local_io"),"vehicle_power_available"),false))equipment="No vehicle power";
            string feedbackText=command+" \u00b7 "+indication+(equipment.Length==0?"":" \u00b7 "+equipment);
            if(known&&!mismatch&&relay.Requested!=null&&pin!=(relay.Requested=="on"))feedbackText+=" \u00b7 Command differs from output";
            relay.Feedback.Text=feedbackText;
            relay.Warning.Text=AutoWarning(relay.Role);
            feedbackText+=". "+relay.Warning.Text;
            relay.Output.AccessibleName=title+" output";relay.Automatic.AccessibleName=title+" automatic control";
            relay.Output.ShowState(known&&!mismatch?(bool?)pin:null,!commandBusy,feedbackText);
            relay.Automatic.ShowState(relay.Requested==null,!commandBusy,feedbackText);
        }
    }
    // Sends one modern temporary relay command and never retries a missing response.
    private async void RelayCommand(int channel,string mode)
    {
        if(commandBusy||address==null||!Visible||!Enabled)return;
        commandBusy=true;UpdateRelays();
        if(string.IsNullOrEmpty(relaySession))relaySession=Guid.NewGuid().ToString("N").Substring(0,24);
        string sent=relaySession;
        try{
            bool accepted=await RelayRequest("temporary",sent,channel,mode);
            if(IsDisposed||sent!=relaySession)return;
            if(!accepted)MessageBox.Show(this,"The controller rejected RO"+channel+".","Relays",MessageBoxButtons.OK,MessageBoxIcon.Warning);
            else relayRenew.Start();
            RaiseChanged();
        }catch(Exception){if(!IsDisposed&&sent==relaySession){ReleaseRelaySession();RaiseChanged();MessageBox.Show(this,"Relay outcome is unknown. Refresh current readings before trying again.","Relays",MessageBoxButtons.OK,MessageBoxIcon.Warning);}}
        finally{commandBusy=false;if(!IsDisposed)UpdateRelays();}
    }
    // Renews the page lease only; it does not select or replay any output.
    private async Task RenewRelaySession()
    {
        string sent=relaySession;
        if(string.IsNullOrEmpty(sent)||address==null||!Visible||!Enabled)return;
        relayRenew.Stop();
        try{
            bool ok=await RelayRequest("renew",sent,0,null);
            if(sent!=relaySession||IsDisposed)return;
            if(ok)relayRenew.Start();else{relaySession=null;RaiseChanged();}
        }catch(Exception){if(sent==relaySession&&!IsDisposed){ReleaseRelaySession();RaiseChanged();}}
    }

    public async void ReleaseRelaySession()
    {
        string session=relaySession;if(string.IsNullOrEmpty(session))return;
        relaySession=null;relayRenew.Stop();
        try{await RelayRequest("release",session,0,null);}catch(Exception){}
    }
    // Posts a relay lease operation using the controller's current relay view revision.
    private async Task<bool> RelayRequest(string operation,string session,int channel,string mode)
    {
        var body=new Dictionary<string,object>{{"request_id","windows-relay-"+DateTime.UtcNow.Ticks},{"target","relay"},{"operation",operation},{"session",session}};
        if(operation=="temporary"){
            body["view"]=Get(Get(snapshot,"local_io"),"relay_view");body["role"]=RelayRole(channel);body["channel"]=channel;body["value"]=mode;
        }
        using(var timeout=new System.Threading.CancellationTokenSource(5000))
        using(var content=new StringContent(json.Serialize(body),Encoding.UTF8,"application/json"))
        using(var response=await api.PostAsync(new Uri(address,"api/v1/commands"),content,timeout.Token)){
            string payload=await response.Content.ReadAsStringAsync();Dictionary<string,object> result=null;try{result=json.Deserialize<Dictionary<string,object>>(payload);}catch(Exception){}
            return response.IsSuccessStatusCode&&Yes(Get(result,"accepted"));
        }
    }
    private bool DualTransfer {get{return object.Equals(Get(Get(snapshot,"ats"),"hardware"),"Dual contactor");}}
    // Draw each surface from the same fixed artwork origin without recursively painting transparent parents.
    private static void PaintRowBackground(Graphics g,Control tile){
        g.Clear(tile.BackColor);
        for(var p=tile;p!=null;p=p.Parent){
            if(p.Name=="QuickSheet"){Studio.Sunlight(g,tile);break;}
        }
    }
    private sealed class RowLabel:Label{
        protected override void OnPaintBackground(PaintEventArgs e){PaintRowBackground(e.Graphics,this);}
    }
    private sealed class ControlRow:Panel
    {
        public ControlRow(){DoubleBuffered=true;ResizeRedraw=true;BackColor=Studio.Face;}
        protected override void OnPaintBackground(PaintEventArgs e){PaintRowBackground(e.Graphics,this);}
    }
    private int Fit(Panel group,bool compact,int available)
    {
        var rows=group.Controls.OfType<Panel>().ToArray();
        int x=compact?0:15,y=compact?40:49,width=Math.Max(174,group.ClientSize.Width-2*x);
        if(compact&&group.Controls["openRelays"]!=null)group.Controls["openRelays"].SetBounds(125,1,Math.Max(92,width-125),34);
        int peers=Math.Max(1,rows.Count(r=>(string)r.Tag!="system"));
        int minHeight=y+rows.Sum(r=>(string)r.Tag=="system"?48:(string)r.Tag=="ats"?(DualTransfer?102:76):62);
        var reset=group.Controls["transferReset"] as Button;
        if(reset!=null&&reset.Tag!=null)minHeight+=68;
        int spare=compact?Math.Max(0,available-minHeight):0;
        if(compact&&quick.AutoScroll!=(minHeight>available))quick.AutoScroll=minHeight>available;
        int index=0;
        foreach(Panel row in rows){
            string id=(string)row.Tag;
            bool system=id=="system",ats=id=="ats",transfer=ats&&DualTransfer;
            int extra=system?0:(index+1)*spare/peers-index*spare/peers;
            int rh=(system?48:ats?(transfer?102:76):compact?62:84)+extra;
            if(!system)index++;
            row.TabIndex=y;
            row.SetBounds(x,y,width,rh);
            var toggles=row.Controls.OfType<Switch>().ToArray();
            int manual=compact?72:Math.Min(86,Math.Max(66,(width-100)/2)),automatic=compact?54:62;
            int start=width-manual-(toggles.Length==2?automatic:0);
            foreach(Label label in row.Controls.OfType<Label>()){
                bool reading=label.Name=="reading";
                label.Visible=!system;
                if(ats){
                    int split=Math.Min(width-76,Math.Max(compact?118:156,width/2));
                    label.TextAlign=reading?ContentAlignment.MiddleRight:ContentAlignment.MiddleLeft;
                    label.SetBounds(reading?split:0,3+extra/2,reading?width-split:split,26);
                }else{
                    int indent=0;
                    if(!reading&&id=="camper_dc_loads")label.Text="Camper DC Loads";
                    int titleH=compact?Math.Min(36,rh-24):34;
                    int textTop=(rh-titleH-21)/2;
                    label.SetBounds(indent,reading?textTop+titleH:textTop,Math.Max(36,start-indent-1),reading?21:titleH);
                }
            }
            int col=0;
            foreach(var toggle in toggles){
                if(transfer){
                    int w=(width-4)/3;
                    toggle.SetBounds(col==0?0:col==1?w+5:width-w+2,33+extra/2,col==0?w+5:col==1?w-3:w-2,60);
                    col++;
                }else if(system||ats)toggle.SetBounds(0,ats?28+extra/2:(rh-44)/2,width,44);
                else{
                    bool auto=(string)toggle.Tag=="auto";
                    toggle.SetBounds(auto?width-automatic:start,(rh-56)/2,auto?automatic:manual,56);
                }
            }
            y+=rh;
            if(ats&&reset!=null&&reset.Tag!=null){reset.SetBounds(x,y,width,66);y+=68;}
        }
        return y+(compact?0:12);
    }

    // Keep a real Windows checkbox for keyboard and accessibility. Only live readback updates its state.
    private sealed class Switch:CheckBox
    {
        public string LeftText,RightText,NextValue;
        public bool Known {get{return CheckState!=CheckState.Indeterminate;}}
        public bool Active {get{return CheckState==CheckState.Checked;}}
        public Switch(){
            SetStyle(ControlStyles.UserPaint|ControlStyles.OptimizedDoubleBuffer|ControlStyles.AllPaintingInWmPaint|ControlStyles.Opaque|ControlStyles.ResizeRedraw,true);
            BackColor=Studio.Face;AutoCheck=false;AutoSize=false;UseVisualStyleBackColor=false;TabStop=true;
            AccessibleRole=AccessibleRole.CheckButton;CheckState=CheckState.Indeterminate;
            Cursor=Cursors.Hand;FlatStyle=FlatStyle.Flat;
        }
        public void ShowState(bool? current,bool available,string detail){
            var state=!current.HasValue?CheckState.Indeterminate:current.Value?CheckState.Checked:CheckState.Unchecked;
            if(CheckState!=state){CheckState=state;Invalidate();}
            if(Enabled!=available)Enabled=available;
            if(AccessibleDescription!=detail)AccessibleDescription=detail;
        }
        protected override void OnPaint(PaintEventArgs e)
        {
            var g=e.Graphics;
            // Cover every pixel, including the previous thumb and antialiased text, before painting a new state.
            PaintRowBackground(g,this);
            int x=(Width-48)/2,y=LeftText==null?22:7;
            using(var font=new Font("Segoe UI Semibold",12f,GraphicsUnit.Pixel)){
                const TextFormatFlags align=TextFormatFlags.VerticalCenter|TextFormatFlags.HorizontalCenter|TextFormatFlags.NoPadding|TextFormatFlags.SingleLine|TextFormatFlags.NoPrefix|TextFormatFlags.PreserveGraphicsClipping;
                if(LeftText==null)TextRenderer.DrawText(g,Text,font,new Rectangle(0,0,Width,21),Enabled?Color.White:Studio.Dim,align);
                else{
                    TextRenderer.DrawText(g,LeftText,font,new Rectangle(0,y,x-2,30),Known&&!Active?Studio.Mint:Studio.Dim,align);
                    TextRenderer.DrawText(g,RightText,font,new Rectangle(x+50,y,Width-x-50,30),Known&&Active?Studio.Mint:Studio.Dim,align);
                }
            }
            g.SmoothingMode=System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            bool bright=Active&&(Enabled||Text=="Auto");
            var start=bright?Color.FromArgb(127,255,219):Active?Color.FromArgb(49,105,91):Color.FromArgb(68,68,66);
            var end=bright?Color.FromArgb(20,158,123):Active?Color.FromArgb(24,68,57):Color.FromArgb(29,29,29);
            if(bright)Studio.Round(g,Color.FromArgb(27,Studio.Mint),x-2,y-2,52,34,17);
            using(var edge=Studio.Shape(x,y,48,30,15))
            using(var fill=new System.Drawing.Drawing2D.LinearGradientBrush(new Rectangle(x,y,48,30),start,end,90f))
            using(var pen=new Pen(bright?Studio.Mint:Color.FromArgb(103,107,105))){
                if(!Known)pen.DashStyle=System.Drawing.Drawing2D.DashStyle.Dash;
                g.FillPath(fill,edge);g.DrawPath(pen,edge);
            }
            if(Known)g.FillEllipse(Enabled?Brushes.White:Brushes.Silver,x+(Active?21:3),y+3,24,24);
            else g.DrawLine(Pens.LightGray,x+19,y+15,x+29,y+15);
            if(Focused&&ShowFocusCues)ControlPaint.DrawFocusRectangle(g,ClientRectangle,Color.White,BackColor);
        }
    }
    private void AddAction(Control stack,bool compact,string title,string target,string operation,bool two)
    {
        var box=new ControlRow{Tag=target,Width=214,Height=target=="system"?55:target=="ats"?72:67,BackColor=Studio.Face,Margin=new Padding(0,0,0,compact?1:8)};
        var titleLabel=new RowLabel{AutoEllipsis=true,UseMnemonic=false,BackColor=Studio.Face,Text=title,Location=new Point(compact?0:16,compact?5:10),Height=compact?35:23,TextAlign=ContentAlignment.MiddleLeft,Font=new Font("Segoe UI Semibold",compact?13:14,GraphicsUnit.Pixel),ForeColor=Color.White};
        var status=new RowLabel{AutoEllipsis=true,UseMnemonic=false,TextAlign=ContentAlignment.MiddleLeft,BackColor=Studio.Face,Name="reading",Location=new Point(compact?0:16,compact?39:35),Height=23,ForeColor=Studio.Dim,Font=new Font("Segoe UI",12,GraphicsUnit.Pixel)};
        box.Controls.Add(titleLabel);box.Controls.Add(status);
        box.SizeChanged+=delegate{box.Invalidate();};
        box.Paint+=delegate(object sender,PaintEventArgs ev){
            using(var divider=new Pen(Color.FromArgb(48,Color.White)))ev.Graphics.DrawLine(divider,0,0,box.Width,0);
            if(!compact||target=="system"||titleLabel.Left<21)return;
            int glyph=Array.IndexOf(new[]{"fan","camper_dc_loads","inverter","ats","generator","jbd"},target);
            if(glyph>=0)Studio.Icon(ev.Graphics,18+glyph,0,titleLabel.Top+(titleLabel.Height-21)/2,21);
        };
        states[(compact?"q":"c")+target]=status;
        bool dual=target=="ats"&&DualTransfer;
        var roles=dual?new[]{"source-b","auto","source-a"}:two?new[]{"manual","auto"}:new[]{"manual"};
        foreach(string role in roles){
            bool auto=role=="auto";
            string caption=auto?"Auto":dual?(role=="source-a"?"Inverter":"Line Power"):two?(target=="generator"?"Start":"Manual On"):"Enable";
            var button=new Switch{Tag=role,Name=(compact?"Quick_":"Controls_")+target+"_"+role,Text=caption,AccessibleName=title+" "+caption};
            if(target=="system"){button.LeftText="Active mode";button.RightText="Storage mode";button.AccessibleName="Storage mode. Off selects Active mode";}
            if(target=="ats"&&!dual){button.LeftText="Line Power";button.RightText="Inverter";button.AccessibleName="Camper AC Loads inverter supply";}
            button.Click+=delegate{
                if(!button.Known||!button.Enabled||commandBusy)return;
                if(dual){if(!string.IsNullOrEmpty(button.NextValue))SendCommand("ats","source",button.NextValue,true);return;}
                bool next=!button.Active;
                if(target=="system")SendCommand(target,"mode",next?"storage":"active",true);
                else if(target=="ats")SendCommand(target,"source",next?"source-a":"source-b",true);
                else if(operation=="enable")SendCommand(target,operation,next,true);
                else if(auto&&(target=="inverter"||target=="generator"||target=="camper_dc_loads"))SendCommand(target,"automatic",next,true);
                else if(target=="generator")SendCommand(target,next?"start":"stop",true,true);
                else SendCommand(target,operation,auto?(next?"auto":"off"):(next?"on":"off"),true);
            };
            box.Controls.Add(button);
        }
        if(dual){
            var recovery=new Button{Name="transferReset",Text="Reset transfer",Visible=false,FlatStyle=FlatStyle.Flat,ForeColor=Color.White,BackColor=Studio.Face};
            recovery.Click+=delegate{if(!string.IsNullOrEmpty(recovery.Tag as string))SendCommand("ats","reset_transfer",recovery.Tag,true);};
            stack.Controls.Add(recovery);
        }
        stack.Controls.Add(box);
    }
    private void TransferStatus(Label reading,object flow){
        var ats=Get(snapshot,"ats");
        string phase=Convert.ToString(Get(ats,"phase")),request=Convert.ToString(Get(ats,"requested")),source=Convert.ToString(Get(flow,"supplying_source"));
        bool fault=Yes(Get(ats,"fault"))||Yes(Get(flow,"ats_fault")),locked=phase=="locked"||object.Equals(Get(ats,"commissioned"),false);
        bool canStop=Yes(Get(ats,"off_supported")),line=Yes(Get(flow,"source_b_available"));
        bool inverter=DesktopReadings.ListOf(Get(snapshot,"modular_devices")).Any(d=>Yes(Get(d,"enabled"))&&object.Equals(Get(d,"type"),"Inverter"));
        object a=Get(ats,"contact_a"),b=Get(ats,"contact_b"),ac=Get(flow,"ats_output_ac_valid");
        string held=null;
        if(phase=="confirmed"&&Yes(ac)&&!fault&&!locked){
            if(source=="source-a"&&Yes(a)&&object.Equals(b,false)&&Yes(Get(flow,"source_a_available")))held=source;
            if(source=="source-b"&&Yes(b)&&object.Equals(a,false)&&line)held=source;
        }else if(canStop&&phase=="open"&&object.Equals(a,false)&&object.Equals(b,false)&&object.Equals(ac,false))held="off";
        bool auto=request=="auto",known=auto||request=="source-a"||request=="source-b"||request=="off";
        string state=fault?"Fault":locked?"Locked":held=="source-a"?"Inverter":held=="source-b"?"Line Power":held=="off"?"AC off":Yes(Get(ats,"inverter_starting"))?"Starting":Pretty(phase);
        reading.Text=state;
        string detail="Inverter contact "+Contact(a)+" \u00b7 Line Power contact "+Contact(b)+" \u00b7 Camper AC "+(!(ac is bool)?"unknown":Yes(ac)?"on":"off");
        reading.AccessibleDescription=detail;
        foreach(var sw in reading.Parent.Controls.OfType<Switch>()){
            string role=(string)sw.Tag;
            bool ownership=role=="auto",selected=ownership?auto:role==held;
            string next=ownership?(auto?held:"auto"):selected?"off":role;
            bool allowed=next=="off"?canStop:next!=null&&!fault&&!locked&&(next!="source-b"||line)&&(next!="source-a"||inverter);
            sw.NextValue=next;
            sw.ShowState(known&&(ownership||held!=null||ac is bool)?(bool?)selected:null,known&&!commandBusy&&allowed&&(ownership||!auto),detail);
        }
        Button reset=reading.Parent.Parent.Controls["transferReset"] as Button;
        if(reset!=null){
            string id=Convert.ToString(Get(ats,"transfer_reset_id"));
            bool available=phase=="fault"&&fault&&id!="";
            bool ready=available&&Yes(Get(ats,"transfer_reset_ready"));
            bool was=reset.Tag!=null;
            reset.Tag=available?id:null;reset.Enabled=ready&&!commandBusy;
            reset.Text="Reset transfer \u00b7 "+Convert.ToString(Get(ats,"reason"))+(ready?"":" "+Convert.ToString(Get(ats,"transfer_reset_reason")));
            reset.Visible=available;
            if(was!=available){var sheet=reading.Parent.Parent;if(sheet.Controls["openRelays"]==null)sheet=sheet.Parent;sheet.Tag=true;sheet.PerformLayout();}
        }
    }
    private static string Contact(object state){return !(state is bool)?"unknown":Yes(state)?"closed":"open";}
    private void UpdateStatuses(object[] devices)
    {
        var flow=Get(snapshot,"ac_flow");var batt=Get(Get(snapshot,"battery"),"jbd");
        foreach(var entry in states){
            string id=entry.Key.Substring(1),label="Waiting for feedback",selected="";
            var row=entry.Value;bool? active=null;bool safe=true;
            if(id=="ats"&&DualTransfer){TransferStatus(row,flow);continue;}
            if(id=="ats"){
                string source=Convert.ToString(Get(flow,"supplying_source"));
                if(Yes(Get(flow,"ats_output_ac_valid"))&&(source=="source-a"||source=="source-b"))active=source=="source-a";
                safe=!Yes(Get(flow,"ats_fault"))&&(!active.GetValueOrDefault()||Yes(Get(flow,"source_b_available")));
                label=active.HasValue?(active.Value?"Inverter":Yes(Get(flow,"generator_running"))?"Generator":"Line power"):"No feedback";
            }
            else if(id=="system"){selected=Convert.ToString(Get(Get(snapshot,"solar_automation"),"mode")??Get(settings,"mode"));label=selected=="storage"?"Storage":selected=="active"?"Active":"Reading mode…";}
            else if(id=="jbd"){selected=Convert.ToString(Get(batt,"heater_mode"));if(selected=="automatic")selected="auto";label=DesktopReadings.HeaterStatus(batt);safe=Yes(Get(batt,"fresh"))&&Yes(Get(batt,"heater_timed_supported"));}
            else if(id=="inverter"){var remote=Get(snapshot,"inverter_remote");selected=Yes(Get(remote,"automatic"))?"auto":Get(remote,"target_on") is bool?(Yes(Get(remote,"target_on"))?"on":"off"):"";if(Yes(Get(remote,"feedback_fresh")))label=Yes(Get(remote,"ac_present"))?"AC available":"AC off";}
            else if(id=="generator"){
                var gen=Get(snapshot,"generator");
                if(Yes(Get(gen,"running_known"))){active=Yes(Get(gen,"running"));label=active.Value?"Running":"Stopped";}
                if(Get(gen,"automatic_enabled") is bool)selected=Yes(Get(gen,"automatic_enabled"))?"auto":"manual";
            }
            else if(id=="camper_dc_loads"){selected=Convert.ToString(Get(Get(snapshot,"local_io"),"camper_dc_mode"));if(Yes(Get(flow,"camper_dc_master_known")))label=Yes(Get(flow,"camper_dc_master_enabled"))?"Enabled":"Off";}
            else{
                var c=devices.FirstOrDefault(v=>Convert.ToString(Get(v,"id"))==id);
                if(Yes(Get(c,"fresh"))){
                    label=Get(c,"charging_enabled") is bool?(Yes(Get(c,"charging_enabled"))?"Charging enabled":"Charging disabled"):"Unavailable";
                    if(Get(c,"manual_stop_requested") is bool)selected=Yes(Get(c,"manual_stop_requested"))?"false":"true";
                }
                safe=Yes(Get(c,"control_online"))&&Yes(Get(c,"fresh"));
            }
            // Keep compact feedback meaningful and fully visible beside the pair of switches.
            if(entry.Key.StartsWith("q")){
                if(label=="No heat requested")label="Standby";
                else if(label=="Battery managed")label="Battery control";
                else if(label=="Waiting for feedback")label="Waiting";
                else if(label=="AC available")label="AC on";
            }
            row.Text=label;
            if(id=="system"&&selected!="")active=selected=="storage";
            if(id=="inverter"&&Get(Get(snapshot,"inverter_remote"),"target_on") is bool)active=Yes(Get(Get(snapshot,"inverter_remote"),"target_on"));
            if(id=="jbd"&&selected!="")active=selected=="on";
            if(id=="camper_dc_loads"&&Yes(Get(flow,"camper_dc_master_known")))active=Yes(Get(flow,"camper_dc_master_enabled"));
            if(selected=="true"||selected=="false")active=selected=="true";
            foreach(var button in row.Parent.Controls.OfType<Switch>()){
                bool auto=(string)button.Tag=="auto";
                bool? value=auto?(selected==""?(bool?)null:selected=="auto"):active;
                bool permitted=id=="jbd"?(auto||safe||selected=="on"):safe;
                button.ShowState(value,value.HasValue&&permitted&&(auto||selected!="auto")&&!commandBusy,label);
            }
        }
    }
    private void BuildSettings()
    {
        var stack=new FlowLayoutPanel{Dock=DockStyle.Top,AutoSize=true,WrapContents=false,FlowDirection=FlowDirection.TopDown};
        stack.Paint+=delegate(object sender,PaintEventArgs ev){Studio.Sunlight(ev.Graphics,stack);};
        var head=Header("Settings");stack.Controls.Add(head);
        var actions=new Panel{Width=668,Height=53,Margin=Padding.Empty};
        actions.Paint+=delegate(object sender,PaintEventArgs ev){Studio.Sunlight(ev.Graphics,actions);};
        var filter=new TextBox{AccessibleName="Search settings",BackColor=Studio.Face,ForeColor=Color.White,BorderStyle=BorderStyle.FixedSingle,Font=new Font("Segoe UI",12),Location=new Point(80,9),Width=235};
        actions.Controls.Add(new Label{Text="Search",ForeColor=Studio.Dim,Location=new Point(0,12),Width=76,Height=29,Font=new Font("Segoe UI",11)});
        actions.Controls.Add(filter);
        var save=CommandButton("Save changes",SaveSettings);save.SetBounds(530,3,135,36);
        feedback.TextAlign=ContentAlignment.MiddleRight;
        actions.Controls.Add(feedback);actions.Controls.Add(save);
        stack.Controls.Add(actions);
        var empty=new Label{Text="No settings found",ForeColor=Studio.Dim,Height=38,Width=405,Visible=false};
        stack.Controls.Add(empty);
        filter.TextChanged+=delegate{
            string q=filter.Text.Trim();
            bool any=false;
            foreach(var panel in stack.Controls.OfType<SurfacePanel>()){
                bool match=panel.Controls.OfType<Label>().Any(l=>l.Text.IndexOf(q,StringComparison.CurrentCultureIgnoreCase)>=0);
                panel.Visible=match;any|=match;
            }
            empty.Visible=!any;
        };
        Action arrange=delegate{
            int w=Math.Max(600,stack.ClientSize.Width-3);
            head.Width=actions.Width=w;
            filter.Width=Math.Min(435,w-453);save.Left=w-137;
            feedback.SetBounds(filter.Right+5,9,save.Left-filter.Right-18,28);
            foreach(var panel in stack.Controls.OfType<SurfacePanel>()){
                panel.Width=w;
                foreach(var input in panel.Controls.OfType<TextBox>()){
                    input.Width=Math.Min(430,w-360);
                    input.Left=w-20-input.Width;
                }
            }
        };
        stack.Resize+=delegate{arrange();};
        AddGroup(stack,"Network","wifi_ssid|Network name","wifi_password|New password (blank keeps current)");
        AddGroup(stack,"Battery","battery_charge_max_v|Maximum charge (V)","charge_pause_v|Pause charging (V)","charge_resume_v|Resume charging (V)","balance_start_mv|Balance start (mV)","balance_clear_mv|Balance clear (mV)","balance_delay_s|Balance delay (seconds)");
        AddGroup(stack,"Temperature","heater_start_c|Heater start (°C)","heater_target_c|Preheat target (°C)","heater_stop_c|Warmest limit (°C)","fan_on_c|Fan on (°C)","fan_off_c|Fan off (°C)");
        AddGroup(stack,"Recording","logging_interval_s|Interval (seconds)","logging_reserve_mib|Space to keep free (MiB)");
        preferences.Controls.Add(stack);arrange();
        UpdateSettingsReadback();
    }
    private void AddGroup(Control stack,string title,params string[] specs)
    {
        var group=new SurfacePanel{Width=667,Height=54+specs.Length*40,Margin=new Padding(0,0,0,16)};
        group.Controls.Add(new Label{BackColor=Color.Transparent,Text=title,Font=new Font("Segoe UI Semibold",17,GraphicsUnit.Pixel),ForeColor=Studio.Mint,Location=new Point(16,12),Width=430,Height=29});
        int y=45;
        foreach(string spec in specs){
            var kv=spec.Split('|');
            var input=new TextBox{UseSystemPasswordChar=kv[0]=="wifi_password",Location=new Point(332,y),Width=315,BackColor=Studio.Canvas,ForeColor=Color.White,BorderStyle=BorderStyle.FixedSingle,Font=new Font("Segoe UI",11),Enabled=false,AccessibleName=kv[1]};
            input.TextChanged+=delegate{if(input.Focused)feedback.Text="Unsaved changes";};
            fields[kv[0]]=input;
            group.Controls.Add(new Label{BackColor=Color.Transparent,Text=kv[1],Location=new Point(16,y+3),Width=310,Height=27,Font=new Font("Segoe UI",10),ForeColor=Color.White});
            group.Controls.Add(input);y+=40;
        }
        stack.Controls.Add(group);
    }
    private async void LoadSettingsIfNeeded()
    {
        var start=address;loadingSettings=true;
        try{
            string reply=await api.GetStringAsync(new Uri(start,"api/v1/settings"));
            if(IsDisposed||address!=start)return;
            settings=json.Deserialize<Dictionary<string,object>>(reply);
            UpdateSettingsReadback();
            UpdateStatuses(DesktopReadings.ListOf(Get(snapshot,"controllers")));
        }catch(Exception){if(!IsDisposed&&start==address)feedback.Text="Settings unavailable. Reconnecting…";}
        finally{loadingSettings=false;}
    }
    private void UpdateSettingsReadback()
    {
        if(settings==null)return;
        foreach(var pair in fields){
            bool password=pair.Value.UseSystemPasswordChar;
            object value=Get(settings,pair.Key);
            pair.Value.Enabled=password?settings.ContainsKey("wifi_password_set"):value!=null;
            if(pair.Value.Modified||pair.Value.Focused)continue;
            string text=password?"":DisplayValue(value);
            savedValues[pair.Key]=text;pair.Value.Text=text;pair.Value.Modified=false;
        }
        feedback.Text=HasDraft?"Unsaved changes":"Current settings";
    }
    private async void SaveSettings()
    {
        if(commandBusy||settings==null||address==null)return;
        var changes=new Dictionary<string,object>();
        foreach(var pair in fields){
            var field=pair.Value;string old;
            if(!field.Enabled||!field.Modified||(savedValues.TryGetValue(pair.Key,out old)&&old==field.Text))continue;
            if(field.UseSystemPasswordChar&&field.Text=="")continue;
            if(pair.Key.StartsWith("wifi_"))changes[pair.Key]=field.Text;
            else{
                double? n=DesktopReadings.Number(field.Text);
                if(!n.HasValue){field.Focus();feedback.Text="Enter a valid number.";return;}
                changes[pair.Key]=n.Value;
            }
        }
        if(changes.Count==0)return;
        if(MessageBox.Show(this,"Save these changes on the controller?","Solstice settings",MessageBoxButtons.YesNo,MessageBoxIcon.Question)!=DialogResult.Yes)return;
        commandBusy=true;preferences.Enabled=false;feedback.Text="Saving…";
        try{
            using(var content=new StringContent(json.Serialize(changes),Encoding.UTF8,"application/json"))
            using(var response=await api.PutAsync(new Uri(address,"api/v1/settings"),content)){
                string payload=await response.Content.ReadAsStringAsync();
                var result=json.Deserialize<Dictionary<string,object>>(payload);
                if(!response.IsSuccessStatusCode){feedback.Text=Convert.ToString(Get(result,"error")??"Change rejected.");return;}
                var check=json.Deserialize<Dictionary<string,object>>(await api.GetStringAsync(new Uri(address,"api/v1/settings")));
                foreach(var change in changes){
                    object value=Get(check,change.Key);
                    if(change.Key=="wifi_password"? !Yes(Get(check,"wifi_password_set")) : change.Value is string? !Equals(value,change.Value):DesktopReadings.Number(value)!=DesktopReadings.Number(change.Value)){
                        feedback.Text="Change not confirmed. Check the saved values.";return;
                    }
                }
                settings=check;
                foreach(var key in changes.Keys){fields[key].Modified=false;if(fields[key].UseSystemPasswordChar)fields[key].Clear();}
                UpdateSettingsReadback();feedback.Text=changes.ContainsKey("wifi_password")?"Saved. Password present.":"Saved and verified.";RaiseChanged();
            }
        }catch(Exception){feedback.Text="Save could not be verified. Check the connection.";}
        finally{commandBusy=false;preferences.Enabled=true;}
    }
    private async void SendCommand(string target, string operation, object value, bool confirm)
    {
        if (commandBusy || address == null || !quick.Enabled)
            return;
        string identity=NameOf(DesktopReadings.ListOf(Get(snapshot,"modular_devices")).FirstOrDefault(d=>Convert.ToString(Get(d,"id"))==target));
        if(string.IsNullOrEmpty(identity))identity=target=="system"?"Operating mode":target=="fan"?"Cabinet fan":Pretty(target);
        string action=operation=="automatic"?"Auto":operation=="enable"?(Yes(value)?"Enable":"Stop"):operation=="start"||operation=="stop"?Pretty(operation):Pretty(Convert.ToString(value));
        if(operation=="heater")identity="Battery heater";
        if(target=="ats"){identity="Camper AC Loads";action=operation=="reset_transfer"?"Reset transfer":Convert.ToString(value)=="source-a"?"Inverter":Convert.ToString(value)=="source-b"?"Line Power":Pretty(Convert.ToString(value));}
        if(operation=="automatic")action=Yes(value)?"Auto":"Manual";
        if (confirm && MessageBox.Show(FindForm(), identity + "  —  " + action + "?", "Confirm action", MessageBoxButtons.YesNo, MessageBoxIcon.Question) != DialogResult.Yes)
            return;
        commandBusy = true;
        try
        {
            var body = new Dictionary<string, object> { { "request_id", "windows-" + DateTime.UtcNow.Ticks }, { "target", target }, { "operation", operation }, { "value", value } };
            using (var content = new StringContent(json.Serialize(body), Encoding.UTF8, "application/json"))
            using (HttpResponseMessage response = await api.PostAsync(new Uri(address, "api/v1/commands"), content))
            {
                string payload = await response.Content.ReadAsStringAsync();
                Dictionary<string, object> result = null;
                try { result = json.Deserialize<Dictionary<string, object>>(payload); } catch (Exception) { }
                if (!response.IsSuccessStatusCode || !Yes(Get(result,"accepted")))
                {
                    MessageBox.Show(this, Convert.ToString(Get(result, "message") ?? "The controller rejected this action."), "Controls", MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
                settings=null;RaiseChanged();
            }
        }
        catch (Exception)
        {
            MessageBox.Show(this, "Command outcome is unknown. Refresh current readings before trying again.", "Controls", MessageBoxButtons.OK, MessageBoxIcon.Warning);
        }
        finally
        {
            commandBusy = false;
        }
    }

    private void RaiseChanged(){if(Changed!=null)Changed();}
    private Button CommandButton(string text, Action action)
    {
        var button = new Button { Text = text, Width = 66, Height = 38, BackColor = Studio.Face, ForeColor = Color.White, FlatStyle = FlatStyle.Flat, Font = new Font("Segoe UI Semibold", 9F), Margin = new Padding(3) };
        button.FlatAppearance.BorderColor = Studio.Mint;
        button.FlatAppearance.BorderSize = 1;
        button.Click += delegate { action(); };
        return button;
    }
    private string DisplayValue(object value)
    {
        if (value == null)
            return string.Empty;
        return value is bool ? (((bool)value) ? "true" : "false") : Convert.ToString(value, System.Globalization.CultureInfo.InvariantCulture);
    }
    private string Pretty(string value)
    {
        if (string.IsNullOrWhiteSpace(value))
            return string.Empty;
        string text = value.Replace('_', ' ');
        return char.ToUpperInvariant(text[0]) + text.Substring(1);
    }
    protected override void Dispose(bool disposing)
    {
        if (disposing){
            relayRenew.Stop();
            relayRenew.Dispose();
            api.Dispose();
        }
        base.Dispose(disposing);
    }
}
