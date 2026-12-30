var settingsNotice="";
var networkSavePending=false;
var previewNetworkSettings={wifi_ssid:'Preview Wi-Fi',wifi_password_set:true,
 ethernet_settings:{mode:'manual',ip:'192.0.2.10',subnet:'255.255.255.0',gateway:'',dns:''},
 hotspot_settings:{enabled:false,ssid:'',channel:0,password_set:false}};

var phoneGateway='',phoneSample=null,phoneKnown=false,phoneLastPoll=0,phoneReadFailed=false; // Track the commissioned router accessory independently of the camper battery.
function phoneStatusGateway(){ // Use the reported or saved camper gateway, and only query private IPv4 addresses.
 var address=String((state&&state.ethernet&&state.ethernet.gateway)||(settings&&settings.ethernet_settings&&settings.ethernet_settings.gateway)||''); // The wired installation stores its router address with the connection.
 var parts=address.split('.').map(Number); // Require four actual IPv4 octets before constructing the private URL.
 return /^\d{1,3}(\.\d{1,3}){3}$/.test(address)&&parts.every(function(n){return n<=255})&&(parts[0]===10||parts[0]===192&&parts[1]===168||parts[0]===172&&parts[1]>=16&&parts[1]<=31)?address:''; // Never request an arbitrary hostname from configuration.
}
function phoneCurrentStatus(sample,now){ // A reachable router can still have a disconnected or unresponsive phone.
 if(!sample||sample.status==='waiting')return 'Waiting for readings'; // No first observation has arrived.
 var age=now/1000-sample.sampled_at; // Compare the sample's timestamp to the actual time of display.
 if(phoneReadFailed||!Number.isFinite(age)||age< -60||age>100)return 'Reading unavailable'; // Expire the last successful poll even if its values look valid.
 return sample.status==='connected'?'Connected':sample.status==='disconnected'?'Disconnected':'Phone unavailable'; // Preserve the difference between a removed cable and unreadable iOS data.
}
function phoneCellular(sample,now){ // Resolve the age of the phone's own signal report separately from the router's USB sample.
 var bars=sample.cell_bars,stamp=sample.cell_reported_at,age=now/1000-stamp; // Keep zero distinct from a missing value.
 if(!Number.isInteger(bars)||bars<0||bars>4||!Number.isSafeInteger(stamp)||stamp<=0||age< -60)return {brief:'',label:'Awaiting iPhone report',stamp:''}; // A phone can be online before its first Shortcut report.
 var time=new Date(stamp*1000).toLocaleString(); // Keep the last report readable even after its five-minute freshness window.
 if(age>300)return {brief:'',label:'Last reported '+bars+' of 4 bars',stamp:time}; // Exclude old signal readings from Overview.
 return {brief:bars+(bars===1?' bar':' bars'),label:bars+' of 4 bars',stamp:time}; // Include a genuine zero in both views.
}
function phoneRows(){ // Render only measured values from the active router.
 var s=phoneSample||{},status=phoneCurrentStatus(phoneSample,Date.now()),live=status==='Connected',recent=live||status==='Disconnected'||status==='Phone unavailable'; // Fresh route status is available even if the phone is unplugged.
 var num=(v,min,max)=>Number.isInteger(v)&&v>=min&&v<=max; // Preserve a measured zero without turning null into zero.
 var battery=live&&num(s.battery_pct,0,100)?s.battery_pct+'%':'Unavailable',power=live&&typeof s.charging==='boolean'?(s.charging?'Charging':'Not charging'):'Unavailable'; // Charging and external power have independent meanings.
 var body=row('USB connection',status);
 if(recent&&typeof s.usb_uplink==='boolean')body+=row('Internet via iPhone',s.usb_uplink?'Yes':'No'); // The default route proves which interface the router selected.
 if(live){body+=row('Battery',battery)+row('Charging',power);if(typeof s.external_power==='boolean')body+=row('External power',s.external_power?'Connected':'Disconnected');} // Never display old battery values as current.
 if(live&&num(s.voltage_mv,2000,5500))body+=row('Battery voltage',(s.voltage_mv/1000).toFixed(2)+' V'); // Convert the phone's millivolts for display.
 if(live&&num(s.cycles,0,100000))body+=row('Battery cycles',String(s.cycles)); // Keep the charge cycle count distinct from the house battery counters.
 if(live&&num(s.usb_mbps,1,40000))body+=row('USB link rate',s.usb_mbps+' Mbps'); // This is a negotiated interface rate.
 if(live&&s.sim_ready===true)body+=row('SIM','Ready'); // Only show an affirmative SIM indication when iOS supplied it.
 var signal=phoneCellular(s,Date.now()); // Source the count exclusively from the phone's report.
 if(live){body+=row('Cellular signal',signal.label);if(signal.stamp)body+=row('Signal reported',signal.stamp);} // Keep tether status and radio observations independent.
 if(Number.isFinite(s.sampled_at)&&s.sampled_at>0)body+=row('Last reading',new Date(s.sampled_at*1000).toLocaleString()); // Leave the timestamp visible for expired observations.
 return {brief:live?[battery==='Unavailable'?'':battery,signal.brief].filter(Boolean).join(' · ')||status:status,body:body}; // Show the latest battery and current bars beside Solstice controller.
}
function paintPhoneStatus(){ // Update only the accessory without redrawing the power map or replacing form drafts.
 var detail=phoneRows(),button=q('[data-phone-open]'); // Both dashboard surfaces read the same sample.
 if(button){button.hidden=!phoneKnown;button.querySelector('[data-phone-brief]').textContent=detail.brief;button.onclick=function(){showDeviceDetail('iPhone','<div data-phone-sheet>'+detail.body+'</div>',button,'phone')};} // The whole label opens the existing accessible sheet.
 var section=q('[data-phone-network]');if(section)section.hidden=!phoneKnown; // An uncommissioned gateway does not create an equipment entry.
 document.querySelectorAll('[data-phone-sheet],[data-phone-network-rows]').forEach(function(el){if(el.phoneMarkup!==detail.body){el.innerHTML=detail.body;el.phoneMarkup=detail.body}}); // Update a visible sheet in place.
}
function refreshPhoneStatus(){ // Run only on views that use this optional telemetry, outside the main snapshot fetch.
 if(page!=='overview'&&!(page==='settings'&&settingsSection==='network')&&!q('#modal.open [data-phone-sheet]'))return; // No USB or network work for unrelated tabs.
 var gw=PREVIEW?'preview':phoneStatusGateway(); // Local preview never contacts hardware.
 if(gw!==phoneGateway){phoneGateway=gw;phoneSample=null;phoneKnown=false;phoneLastPoll=0;phoneReadFailed=false;} // Discard measurements when the installation changes router.
 if(PREVIEW){phoneKnown=true;phoneSample={schema:1,status:'connected',sampled_at:Math.floor(Date.now()/1000),battery_pct:76,charging:true,external_power:true,cycles:320,voltage_mv:4015,usb_mbps:480,sim_ready:true,usb_uplink:true};paintPhoneStatus();return;} // Exercise the preview link using clearly isolated example telemetry.
 paintPhoneStatus();if(!gw||document.hidden||Date.now()-phoneLastPoll<30000)return; // Bind a newly rendered link immediately and limit asynchronous requests.
 phoneLastPoll=Date.now(); // Coalesce overlapping full renders and settings-only refreshes.
 fetchWithTimeout('http://'+gw+'/cgi-bin/solstice-phone',{mode:'cors',credentials:'omit',referrerPolicy:'no-referrer',cache:'no-store',redirect:'error'},4500).then(function(response){if(!response.ok)throw Error('Phone status unavailable');return response.json()}).then(function(sample){ // Fetch the single read-only router report.
  if(gw!==phoneGateway)return;if(!sample||sample.schema!==1||!['connected','disconnected','unreadable','waiting'].includes(sample.status))throw Error('Invalid phone status'); // Only display a recognized router response.
  phoneSample=sample;phoneKnown=true;phoneReadFailed=false;paintPhoneStatus(); // Publish the new observations together.
 }).catch(function(){if(gw===phoneGateway){phoneReadFailed=true;paintPhoneStatus()}}); // Preserve a known accessory but remove all live claims after a failed poll.
}

function networkStatusValues(){
 var current=state&&!stateLoadError?state:{},wifi=current.wifi,ethernet=current.ethernet,hotspot=current.hotspot;
 var address=function(connection){return connection.online&&connection.ip?' · '+connection.ip:''};
 return {
  wifi:!wifi?'Unavailable':wifi.idle_reason==='wired_gateway'?'Standby · Ethernet connected':wifi.paused?'Paused while hotspot is on':wifi.online?('Connected'+address(wifi)):'Disconnected',
  ethernet:!ethernet?'Unavailable':ethernet.online?('Connected'+address(ethernet)):ethernet.link?'Waiting for an address':'Disconnected',
  hotspot:!hotspot?'Unavailable':hotspot.online?('On'+address(hotspot)):((PREVIEW?previewNetworkSettings:settings).hotspot_settings||{}).enabled?'Unavailable':'Off',
  sharing:!hotspot?'Unavailable':hotspot.forwarding?'Sharing modem internet':hotspot.online?'Waiting for wired internet':'Off'
 };
}
function wiredDeviceStatus(device){
 if(stateLoadError||!state)return 'Unavailable';
 if(!state.ethernet||!state.ethernet.online)return 'Offline';
 var live=(state.controllers||[]).find(function(c){return c.id===device.id});
 return live&&live.fresh===true&&live.enabled!==false?'Connected':'Offline';
}
function updateNetworkStatus(){
 if(page!=='settings')return;
 var status=networkStatusValues();
 Object.keys(status).forEach(function(key){var row=q('[data-network-status="'+key+'"]');if(row&&row.textContent!==status[key])row.textContent=status[key]});
 document.querySelectorAll('[data-wired-device-status]').forEach(function(row){
   var device=configuredDevice(row.dataset.wiredDeviceStatus);
   if(device){var status=wiredDeviceStatus(device);if(row.textContent!==status)row.textContent=status;}
 });
}
function directoryLink(label,url,newTab){return '<a href="'+escapeHtml(url)+'"'+(newTab?' target="_blank" rel="noopener noreferrer"':'')+'>'+escapeHtml(label)+'</a>'} // Escape labels and targets while keeping external device pages separate.
function directoryDashboardUrl(id,preview){return (preview?'?page=':'/?page=')+encodeURIComponent(id)} // The live directory has its own path; the offline preview uses one shared document.
function equipmentDirectory(records,compact){ // Build links from the saved equipment list whenever this page is opened.
  var links=[]; // Collect only pages offered by installed equipment.
  records.filter(function(d){return d&&d.enabled!==false}).forEach(function(d){ // Exclude removed and disabled devices.
    var name=d.name||d.id,type=String(d.type||d.family||''),transport=d.connection||d.transport; // Keep the owner's display name independent of the supported protocol.
    if(/smartsolar/i.test(type)&&!PREVIEW)links.push(directoryLink(name+' charge profile','/api/v1/charger-preset?id='+encodeURIComponent(d.id)+'&details=1')); // Include the profile only for a compatible device.
    if(transport!=='Ethernet'||!/prostar|tristar|sunsaver/i.test(type))return; // Ethernet Morningstar devices expose LiveView pages.
    var host=String(d.address||'').split(':')[0],octets=host.split('.'); // Discard the Modbus port because LiveView serves HTTP.
    if(octets.length!==4||!octets.every(function(v){return /^(0|[1-9]\d{0,2})$/.test(v)&&Number(v)<=255}))return; // Reject arbitrary URLs and ambiguous IP literals from device records.
    links.push(directoryLink(compact?'Device page':name,'http://'+host+'/',compact),directoryLink(compact?'Network settings':name+' network settings','http://'+host+'/network.html',compact)); // Link both management pages at the saved address.
  });
  return links; // An empty list represents a real installation with no compatible devices.
}
async function beginDirectory(){ // Show navigable pages before waiting for the device registry.
  q('#version').textContent='Page directory';document.title='Solstice pages';document.body.classList.add('reading-health'); // Use the shared reading layout.
  q('#nav').hidden=true;q('#previewtools').hidden=true; // Directory navigation lives with its page groups.
  var base=PREVIEW?'?health=1&report=':'/health?report='; // Offline previews stay inside their own document.
  function section(title,links){return card(title,'<nav class="health-links">'+links.join('')+'</nav>')} // Use the same link spacing in each group.
  function paint(devices,message){ // Preserve static navigation when equipment information is unavailable.
    var equipment=equipmentDirectory(devices); // Use only the records supplied by the current controller.
    q('#app').innerHTML=directoryLink('‹ Dashboard',directoryDashboardUrl('overview',PREVIEW))+sectionTitle('','Pages','')+section('Dashboard',pages().map(function(p){return directoryLink(p.label,directoryDashboardUrl(p.id,PREVIEW))}))+ // Resolve each configured view at the real dashboard entry point.
      section('Health and diagnostics',Object.keys(diagnosticReports).map(function(id){return directoryLink(diagnosticReports[id][0],base+id)}))+ // Keep the directory and report navigation in sync.
      card('Equipment',equipment.length?'<nav class="health-links">'+equipment.join('')+'</nav>':'<p class="muted">'+escapeHtml(message||'No equipment pages configured.')+'</p>')+ // Keep a failed lookup distinct from an empty installation.
      (PREVIEW?'':section('Data and downloads',[['Settings data (JSON)','settings'],['Equipment data (JSON)','devices'],['Configuration storage','configuration-storage'],['Daily history','history/daily'],['Event history','history/events'],['Trends','trends'],['Export CSV','export.csv']].map(function(r){return directoryLink(r[0],'/api/v1/'+r[1])}))); // Offer read-only data and the export from the real controller.
  }
  async function update(){ // Make an equipment retry available if a previous lookup timed out.
    q('#refresh').disabled=true; // Prevent overlapping registry requests.
    try{ // Keep all static destinations usable across transient failures.
      if(PREVIEW)await loadSettings(); // Use the same example equipment as the dashboard.
      else{var r=await fetchWithTimeout('/api/v1/devices',{cache:'no-store'},8000);if(!r.ok)throw Error();var data=await r.json();if(!Array.isArray(data.devices))throw Error();settings.modular_devices=data.devices} // Fetch only the registry and reject incomplete responses.
      paint(configuredDevices(),'');q('#onlineText').textContent=PREVIEW?'Preview':'Connected';q('#online').classList.add('live'); // Update dashboard visibility and equipment links together.
    }catch(error){q('#onlineText').textContent='Unavailable';q('#online').classList.remove('live');paint(configuredDevices(),'Could not load equipment. Use Refresh to try again.')} // Distinguish an unavailable inventory from the absence of configured devices.
    finally{q('#refresh').disabled=false} // Allow a retry after every completion path.
  }
  paint([],'Loading equipment...');q('#refresh').onclick=update;await update(); // Display the directory immediately and complete the registry section asynchronously.
}
