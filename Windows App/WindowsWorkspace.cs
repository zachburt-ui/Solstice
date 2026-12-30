using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Reflection;
using System.Text;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;

// Each installation owns its interface. Only data requests cross the private network.
internal sealed class WindowsWorkspace : IDisposable
{
    private readonly WebView2 surface=new WebView2{Dock=DockStyle.Fill,DefaultBackgroundColor=Color.Black,AccessibleName="Solstice dashboard",TabStop=true};
    private readonly HttpClient api=new HttpClient(new HttpClientHandler{AllowAutoRedirect=false,UseProxy=false,UseCookies=false,AutomaticDecompression=DecompressionMethods.GZip|DecompressionMethods.Deflate}){Timeout=TimeSpan.FromSeconds(65)};
    private readonly JavaScriptSerializer json=new JavaScriptSerializer{MaxJsonLength=8388608};
    private readonly Uri controller,origin;
    private readonly string profile;
    private readonly bool check;
    private readonly byte[] local;
    private CoreWebView2 core;
    private int pagesServed,polls,prohibitedWrites;
    private bool disposed,documentLoaded,guideRequested;
    private readonly Timer statusTick=new Timer{Interval=3000};
    public event Action<string> Status;
    public event Func<Keys,bool> Shortcut;
    public string Connection {get;private set;}
    public bool Ready {get{return !disposed&&core!=null;}}
    public WindowsWorkspace(Uri endpoint,string folder,bool verify)
    {
        controller=endpoint;profile=folder;check=verify;
        using(var sha=System.Security.Cryptography.SHA256.Create()){
            var name=BitConverter.ToString(sha.ComputeHash(Encoding.UTF8.GetBytes(endpoint.AbsoluteUri))).Replace("-","").Substring(0,24);
            origin=new Uri("https://camper-"+name+".solstice.invalid/");
        }
        using(var file=Assembly.GetExecutingAssembly().GetManifestResourceStream("Solstice.Interface"))
        using(var reader=new StreamReader(file,Encoding.UTF8)){
            string source=reader.ReadToEnd();
            // The guide belongs to the installed app and works with no connection to the controller.
            int end=source.LastIndexOf("</body>",StringComparison.OrdinalIgnoreCase);
            if(end<0)throw new InvalidDataException("The Windows interface is incomplete.");
            using(var help=Assembly.GetExecutingAssembly().GetManifestResourceStream("Solstice.Guide"))
            using(var manual=new StreamReader(help,Encoding.UTF8)){
                source=source.Insert(end,manual.ReadToEnd());
            }
            // Route the existing tether reading through the same native transport as the other equipment.
            source=source.Replace("'http://'+gw+'/cgi-bin/solstice-phone'","'/phone/'+gw+'/cgi-bin/solstice-phone'");
            local=Encoding.UTF8.GetBytes(source);
        }
    }
    public async Task Start(Panel parent)
    {
        Directory.CreateDirectory(profile);
        parent.Controls.Add(surface);surface.BringToFront();
        var env=await CoreWebView2Environment.CreateAsync(null,Path.Combine(profile,"Interface"));
        if(disposed)return;
        await surface.EnsureCoreWebView2Async(env);
        if(disposed)return;
        core=surface.CoreWebView2;
        core.Settings.AreHostObjectsAllowed=false;
        core.Settings.IsWebMessageEnabled=false;
        core.Settings.IsStatusBarEnabled=false;
        core.Settings.IsPasswordAutosaveEnabled=false;
        core.Settings.IsGeneralAutofillEnabled=false;
        core.Settings.AreDevToolsEnabled=false;
        core.Settings.AreBrowserAcceleratorKeysEnabled=false;
        core.DownloadStarting+=SaveExport;
        core.Settings.IsSwipeNavigationEnabled=false;
        core.Settings.AreDefaultContextMenusEnabled=true;
        core.Settings.IsZoomControlEnabled=true;
        core.AddWebResourceRequestedFilter("*",CoreWebView2WebResourceContext.All);
        core.WebResourceRequested+=Serve;
        core.NavigationStarting+=delegate(object sender,CoreWebView2NavigationStartingEventArgs e){
            Uri target;e.Cancel=!Uri.TryCreate(e.Uri,UriKind.Absolute,out target)||!IsDocument(target);
        };
        core.NewWindowRequested+=delegate(object sender,CoreWebView2NewWindowRequestedEventArgs e){
            e.Handled=true;Uri target;
            if(e.IsUserInitiated&&Uri.TryCreate(e.Uri,UriKind.Absolute,out target)&&IsDocument(target))core.Navigate(target.AbsoluteUri);
        };
        core.PermissionRequested+=delegate(object sender,CoreWebView2PermissionRequestedEventArgs e){e.State=CoreWebView2PermissionState.Deny;};
        surface.KeyDown+=delegate(object sender,KeyEventArgs e){
            if(Shortcut!=null&&Shortcut(e.KeyData)){e.Handled=true;e.SuppressKeyPress=true;}
        };
        double saved;
        string zoom=Path.Combine(profile,"zoom.txt");
        if(!check&&File.Exists(zoom)&&double.TryParse(File.ReadAllText(zoom),System.Globalization.NumberStyles.Float,System.Globalization.CultureInfo.InvariantCulture,out saved)&&saved>=.65&&saved<=2)surface.ZoomFactor=saved;
        surface.ZoomFactorChanged+=delegate{
            if(!check&&!disposed)try{File.WriteAllText(zoom,surface.ZoomFactor.ToString("R",System.Globalization.CultureInfo.InvariantCulture));}catch(IOException){}
        };
        core.ProcessFailed+=delegate(object sender,CoreWebView2ProcessFailedEventArgs e){
            if(Ready&&e.ProcessFailedKind==CoreWebView2ProcessFailedKind.RenderProcessExited)core.Reload();
        };
        core.NavigationCompleted+=delegate(object sender,CoreWebView2NavigationCompletedEventArgs e){
            if(disposed)return;
            documentLoaded=e.IsSuccess;
            if(documentLoaded&&guideRequested)OpenGuide();
            RefreshStatus();
        };
        core.Navigate(origin.AbsoluteUri);
        statusTick.Tick+=delegate{RefreshStatus();};statusTick.Start();
        if(!check)surface.Focus();
    }
    private void SaveExport(object sender,CoreWebView2DownloadStartingEventArgs args){
        if(check){args.Cancel=true;return;}
        var wait=args.GetDeferral();
        surface.BeginInvoke(new Action(delegate{
            try{
                using(var save=new SaveFileDialog{FileName=Path.GetFileName(args.ResultFilePath),Title="Save Solstice export",OverwritePrompt=true}){
                    if(save.ShowDialog(surface.FindForm())==DialogResult.OK)args.ResultFilePath=save.FileName;
                    else args.Cancel=true;
                }
            }finally{wait.Complete();}
        }));
    }
    private bool IsDocument(Uri uri){
        return origin.IsBaseOf(uri)&&(uri.AbsolutePath=="/"||uri.AbsolutePath=="/health"||uri.AbsolutePath=="/pages");
    }
    private CoreWebView2WebResourceResponse Reply(int code,string type,byte[] body,string headers=""){
        return core.Environment.CreateWebResourceResponse(new MemoryStream(body,false),code,code>=200&&code<300?"OK":"Unavailable",
            "Content-Type: "+type+"\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"+headers);
    }
    private static bool PrivateGateway(string value){
        IPAddress ip;if(!IPAddress.TryParse(value,out ip)||ip.AddressFamily!=System.Net.Sockets.AddressFamily.InterNetwork)return false;
        var b=ip.GetAddressBytes();return b[0]==10||(b[0]==192&&b[1]==168)||(b[0]==172&&b[1]>=16&&b[1]<=31);
    }
    private async void Serve(object sender,CoreWebView2WebResourceRequestedEventArgs e)
    {
        if(!Ready)return;
        var r=e.Request;
        Uri uri;
        if(!Uri.TryCreate(r.Uri,UriKind.Absolute,out uri))return;
        if(uri.Scheme=="blob"||uri.Scheme=="data")return;
        if(e.ResourceContext==CoreWebView2WebResourceContext.Document&&IsDocument(uri)&&r.Method=="GET"){
            pagesServed++;
            e.Response=Reply(200,"text/html; charset=utf-8",local,"Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src 'self' data: blob:; connect-src 'self'; font-src data:; worker-src blob:; base-uri 'none'; frame-ancestors 'none'\r\n");
            return;
        }
        Uri destination=null;
        string path=uri.AbsolutePath;
        if(origin.IsBaseOf(uri)&&e.ResourceContext!=CoreWebView2WebResourceContext.Document){
            if(path.StartsWith("/api/v1/",StringComparison.Ordinal)||(path=="/"&&uri.Query=="?overview_state=1"))
                destination=new Uri(controller,uri.PathAndQuery);
            else if(path.StartsWith("/phone/",StringComparison.Ordinal)&&r.Method=="GET"){
                var parts=path.Split('/');
                if(parts.Length==5&&PrivateGateway(parts[2])&&parts[3]=="cgi-bin"&&parts[4]=="solstice-phone")
                    destination=new Uri("http://"+parts[2]+"/cgi-bin/solstice-phone");
            }
        }
        if(check&&r.Method!="GET"){prohibitedWrites++;destination=null;}
        if(destination==null){e.Response=Reply(404,"text/plain",new byte[0]);return;}
        var deferral=e.GetDeferral();
        try{
            using(var request=new HttpRequestMessage(new HttpMethod(r.Method),destination)){
                if(r.Content!=null){
                    using(var copy=new MemoryStream()){
                        r.Content.CopyTo(copy);
                        request.Content=new ByteArrayContent(copy.ToArray());
                    }
                }
                foreach(var pair in r.Headers){
                    string name=pair.Key,value=pair.Value;
                    if(name.Equals("Content-Type",StringComparison.OrdinalIgnoreCase)&&request.Content!=null)request.Content.Headers.TryAddWithoutValidation(name,value);
                    else if(name.StartsWith("X-",StringComparison.OrdinalIgnoreCase)||name.Equals("Range",StringComparison.OrdinalIgnoreCase)||name.Equals("If-Match",StringComparison.OrdinalIgnoreCase)||name.Equals("Accept",StringComparison.OrdinalIgnoreCase))request.Headers.TryAddWithoutValidation(name,value);

                }
                using(var reply=await api.SendAsync(request)){
                    var bytes=await reply.Content.ReadAsByteArrayAsync();
                    if(!Ready)return;
                    if(reply.IsSuccessStatusCode&&(uri.Query=="?overview_state=1"||path=="/api/v1/snapshot"))polls++;
                    var extra=new StringBuilder();
                    foreach(var header in reply.Headers.Concat(reply.Content.Headers)){
                        if(header.Key.StartsWith("X-",StringComparison.OrdinalIgnoreCase)||new[]{"ETag","Content-Range","Content-Disposition","Retry-After","Last-Modified"}.Contains(header.Key,StringComparer.OrdinalIgnoreCase))
                            extra.Append(header.Key+": "+string.Join(", ",header.Value)+"\r\n");
                    }
                    e.Response=Reply((int)reply.StatusCode,reply.Content.Headers.ContentType==null?"application/octet-stream":reply.Content.Headers.ContentType.ToString(),bytes,extra.ToString());
                }
            }
        }catch(Exception error){
            Debug.WriteLine(error.Message);
            if(Ready)e.Response=Reply(503,"application/json",Encoding.UTF8.GetBytes("{\"error\":\"Controller unavailable\"}"));
        }finally{try{deferral.Complete();}catch(System.Runtime.InteropServices.COMException){}}
    }

    private async void RefreshStatus(){
        if(!Ready)return;
        try{
            string report=await core.ExecuteScriptAsync("typeof state==='object'&&state&&state.version?((typeof stateLoadError!=='undefined'&&stateLoadError?'Reconnecting':'Live')+'  '+state.version):location.pathname==='/'?'Connecting':'Diagnostics'");
            if(!Ready)return;
            Connection=json.Deserialize<string>(report);
            if(Status!=null)Status(Connection);
        }catch(Exception error){Debug.WriteLine(error.Message);}
    }
    public void OpenGuide(){
        guideRequested=true;
        if(!Ready||!documentLoaded)return;
        guideRequested=false;
        Run("openSolsticeGuide()");
    }
    public async void Run(string expression){
        if(!Ready)return;
        try{await core.ExecuteScriptAsync(expression);}
        catch(Exception e){Debug.WriteLine(e.Message);}
    }
    public void Page(int index){
        var id=new[]{"overview","battery","controllers","history","controls","settings"}[index];
        Run("typeof navigateDashboard==='function'?navigateDashboard('"+id+"',true):location.assign('/?page="+id+"')");
    }
    public void Cycle(int delta){Run("if(typeof pages==='function'){const list=pages().map(p=>p.id);navigateDashboard(list[(list.indexOf(page)+list.length+"+delta+")%list.length],true)}");}
    public void Refresh(){Run("document.getElementById('refresh')?document.getElementById('refresh').click():location.reload()");}
    public void History(bool back){if(!Ready)return;if(back&&core.CanGoBack)core.GoBack();if(!back&&core.CanGoForward)core.GoForward();}
    public void Zoom(double amount){if(Ready)surface.ZoomFactor=amount==0?1:Math.Max(.65,Math.Min(2,surface.ZoomFactor+amount));}
    public void Print(){if(Ready)core.ShowPrintUI(CoreWebView2PrintDialogKind.System);}
    public void Edit(int index){
        if(!Ready)return;
        surface.Focus();
        if(index==3){
            try{if(Clipboard.ContainsText())Run("if(document.activeElement.matches('textarea,input,[contenteditable=true]'))document.execCommand('insertText',false,"+json.Serialize(Clipboard.GetText())+")");}
            catch(System.Runtime.InteropServices.ExternalException){}
        }else Run("document.execCommand('"+new[]{"undo","cut","copy","","selectAll"}[index]+"')");
    }
    public async Task<bool> Leave(Form owner){
        if(!Ready||check)return true;
        try{
            string pending=await core.ExecuteScriptAsync("Boolean((typeof firmwareUpload!=='undefined'&&firmwareUpload.active)||(typeof controlCommandPending!=='undefined'&&controlCommandPending)||document.querySelector('[data-setting-draft]'))");
            if(pending=="true"&&MessageBox.Show(owner,"A change or transfer is pending. Leave this controller anyway?","Solstice",MessageBoxButtons.YesNo,MessageBoxIcon.Warning)!=DialogResult.Yes)return false;
            if(Ready&&await core.ExecuteScriptAsync("typeof relayPageSession!=='undefined'&&!!relayPageSession")=="true"){
                await core.ExecuteScriptAsync("leaveRelayPage()");
                await Task.Delay(450);
            }
        }catch(Exception error){Debug.WriteLine(error.Message);}
        return true;
    }
    // Diagnostic mode uses a separate profile, never writes, never activates the window and exits after readback.
    public async Task<bool> VerifyGuide(){
        // Open from the same command as Help and F1, even before the local document is ready.
        OpenGuide();
        for(int i=0;i<80&&Ready;i++){
            await Task.Delay(125);
            if(!documentLoaded)continue;
            var guide=await core.ExecuteScriptAsync(@"(()=>{
                const g=document.getElementById('solsticeGuide'); // Read only the embedded guide.
                if(!g||!g.open)return null; // Wait for the queued Help request.
                const f=g.querySelector('#guideFind'),n=g.querySelectorAll('article').length; // Check the full book.
                f.value='VEVOR';f.dispatchEvent(new Event('input')); // Look up a charger by name.
                const ok=g.querySelector('#guideTopics button:not([hidden])')&&g.querySelector('article:not([hidden])').textContent.toLowerCase().includes('vevor'); // Check the displayed answer.
                f.value='';f.dispatchEvent(new Event('input')); // Return to common tasks.
                const link=g.querySelector('article:not([hidden]) a[href=""#wiring""]'); // Open the wiring map from the landing page.
                if(link)link.click(); // Exercise the real internal link.
                const map=g.querySelector('article:not([hidden])[data-chapter=wiring]'); // Verify selection without an API call.
                const bus=g.querySelector('article[data-chapter=rs-485-and-modbus-rtu]'); // Include the wired meter table.
                const net=g.querySelector('article[data-chapter=ethernet-and-modbus-tcp]'); // Include the Ethernet addresses.
                const valid=ok&&map&&bus&&net&&bus.textContent.includes('PZEM-017')&&net.textContent.includes('EMC-1')&&net.textContent.includes('TCP 502'); // Require the expected device paths.
                g.close();return [!!valid,n]; // Close only the diagnostic dialog.
            })()");
            if(guide=="null")continue;
            Console.WriteLine("guide="+guide);
            return guide.StartsWith("[true,")&&prohibitedWrites==0;
        }
        return false;
    }
    public async Task<bool> Verify(){
        string result="";int tabCount=0;bool relays=false;
        string tests="(()=>{if(typeof pages!=='function'||typeof state!=='object'||!state||!state.version||!document.getElementById('overviewQuick'))return '';const q=document.getElementById('overviewQuick'),s=[...q.querySelectorAll('[role=switch]')];return [state.version,PREVIEW,pages().length,s.length,s.every(b=>b.getAttribute('aria-label')&&b.hasAttribute('aria-checked')&&b.getBoundingClientRect().width>0),q.scrollWidth<=q.clientWidth+1].join('|')})()";
        for(int i=0;i<70&&Ready;i++){
            await Task.Delay(400);
            result=json.Deserialize<string>(await core.ExecuteScriptAsync(tests))??"";
            if(result.Contains("|false|6|")&&polls>=2)break;
        }
        Console.WriteLine("local_interface={0} reads={1} quick={2}",pagesServed,polls,result);
        if(result==""||!result.EndsWith("|true|true")||!result.Contains("|false|6|")||polls<2)return false;
        // Report the visible arithmetic and the source ages from the same live render without issuing a command.
        Console.WriteLine("dc_comparison="+await core.ExecuteScriptAsync("(()=>{const e=document.querySelector('.dc-balance'),b=state.battery||{};return [e&&e.innerText,e&&e.scrollWidth<=e.clientWidth+1,b.bank?.power_age_ms,b.jbd?.basic_interval_ms,state.inverter_load_meter?.power_age_ms,document.querySelectorAll('.live-on-dot').length,b.jbd?.heater_power_w_estimate,document.querySelector('[data-device=ac_charger]')?.innerText]})()"));
        if(!await VerifyGuide())return false;
        var charging=await core.ExecuteScriptAsync(@"Array.from(document.querySelectorAll('#busboard .map-device .charger-enable'),item=>[item.closest('button').dataset.device,item.textContent])");
        Console.WriteLine("charger_status="+charging);
        foreach(string id in new[]{"controls","battery","controllers","settings","history","overview"}){
            if(id=="controls"){
                Console.WriteLine("opening="+await core.ExecuteScriptAsync("document.querySelector('[data-open-relay-overrides]').click();[page,controlSection,document.querySelectorAll('[data-relay-channel]').length]"));
                await Task.Delay(350);
            }
            string active=id=="controls"?await core.ExecuteScriptAsync("page"):await core.ExecuteScriptAsync("navigateDashboard('"+id+"',true);page");
            if(active==json.Serialize(id))tabCount++;
            if(id=="controls"){
                string pairs=await core.ExecuteScriptAsync("Array.from({length:8},(_,i)=>document.querySelectorAll('#relay-output-'+(i+1)+' [data-relay-channel]').length).join(',')");
                string warnings=await core.ExecuteScriptAsync("Array.from(document.querySelectorAll('[data-relay-warning]')).filter(note=>note.textContent.trim()&&note.getBoundingClientRect().height>0).length");
                string prostar=await core.ExecuteScriptAsync("[0,0.0206,0.0999,0.1,0.5244].map(w=>solarDisplayWatts({kind:'ProStar40',charge_power_w:w})).join(',')");
                Console.WriteLine("relay_advisories={0} prostar_display={1}",warnings,prostar);
                relays=pairs==json.Serialize("2,2,2,2,2,2,2,2")&&warnings=="8"&&prostar==json.Serialize("0,0,0,0.1,0.5244");
                Console.WriteLine("relay_switches={0}",pairs);
                Console.WriteLine(await core.ExecuteScriptAsync("[page,controlSection,document.querySelectorAll(\'[data-relay-channel]\').length,document.querySelectorAll(\'[id^=relay-output-]\').length]"));
            }
            await Task.Delay(250);
        }
        Console.WriteLine("tabs={0} blocked_writes={1} document_bytes={2}",tabCount,prohibitedWrites,local.Length);
        return pagesServed==1&&tabCount==6&&relays&&prohibitedWrites==0;
    }
    public void Dispose(){
        if(disposed)return;
        disposed=true;statusTick.Dispose();api.Dispose();surface.Dispose();core=null;
    }
}
