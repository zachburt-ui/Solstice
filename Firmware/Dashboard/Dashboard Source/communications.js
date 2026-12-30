async function fetchWithTimeout(url,options,timeoutMs,binary=false){ // Keep the timeout active until all requested bytes arrive.
 var controller=new AbortController(),parent=options&&options.signal,cancel=function(){controller.abort()},timer=window.setTimeout(cancel,timeoutMs||5000),next=Object.assign({},options||{},{signal:controller.signal});
 if(parent){if(parent.aborted)cancel();else parent.addEventListener('abort',cancel,{once:true})}
 try{
  var response=await fetch(url,next),body=binary?await response.arrayBuffer():await response.text(); // Never convert binary graph records through UTF-8.
  if(binary)return {ok:response.ok,status:response.status,headers:response.headers,arrayBuffer:async()=>body}; // Preserve the original bytes and verification headers.
  return {ok:response.ok,status:response.status,headers:response.headers,text:async function(){return body},json:async function(){return JSON.parse(body)}};
 }finally{window.clearTimeout(timer);if(parent)parent.removeEventListener('abort',cancel)}
}
var savedSettingsReady=false; // Inventory arrives before saved policy and cannot unlock editing.
var dashboardSettingsRead=null,settingsRecoveryPending=false,hasLiveDashboardState=false; // Coalesce reads and reserve one automatic recovery after startup.
function recoverDashboardSettings(){ // Restore saved settings after the controller returns.
  if(page==='history'||!settingsRecoveryPending||!hasLiveDashboardState||!settingsLoadError)return; // Wait for both a failed startup read and a successful snapshot.
  settingsRecoveryPending=false; // Consume the retry before awaiting it.
  void loadSettings().then(function(){if(!settingsLoadError&&(page==='overview'||(page==='settings'&&!q('#settingsForm'))))render()}); // Preserve any form already being edited.
}
async function loadSettings(){if(PREVIEW){settings={battery_chemistry:"lifepo4",charge_voltage_enabled:true,battery_charge_max_v:14.6,charge_pause_v:14.2,charge_resume_v:13.5,line_supply_a:15,line_full_draw_a:14.6,line_reserve_a:0,line_restart_ms:5000,line_meter_id:'', // Match the preview's example load only, never a live input rating.
    charge_limit_profile:'lf230',charge_limit_band_max:8,charge_limit_preset:{through_c:55,mid_pct:80,high_pct:90,bands:[{from_c:10,above:false,rates:[.37,.37,.12]},{from_c:25,above:false,rates:[1,.8,.5]},{from_c:45,above:true,rates:[.5,.5,.4]}]}, // An editable copy is available in preview only.
    charge_limit_configured:true,charge_limit_lf230:true,charge_limit_preheat:true,charge_limit_heat_c:12,charge_limit_stage_ms:5000,charge_limit_ac_a:65,charge_limit_dc_a:60,charge_limit_override_manual:true,charge_limit_a:300,charge_limit_recovery_a:0,charge_limit_min_off_ms:30000,inverter_cutoff_soc_pct:2,inverter_restart_soc_pct:50,inverter_reserve_soc_pct:2,mode:'storage',active_soc_target_pct:100,logging_interval_s:60,logging_reserve_mib:512,generator_installed:true,generator_feedback_enabled:true,generator_auto:true,generator_soc_configured:true,generator_start_soc_pct:5,generator_recovery_soc_pct:15,heater_control:true,heater_mode:'automatic',heater_start_c:5,heater_stop_c:10,heater_target_c:10,heater_max_c:35,inverter_do:1,ats_transfer_assist_do:2,ac_charger_do:3,camper_dc_do:4,fan_do:5,renogy_do:6,generator_do:7,spare_do:8,ro1_name:'',ro2_name:'',ro3_name:'',ro4_name:'',ro5_name:'',ro6_name:'',ro7_name:'',ro8_name:'',source_a_di:1,source_b_di:2,ats_position_a_di:3,ats_position_b_di:4,vehicle_power_di:5,generator_feedback_di:6,spare_di1:7,spare_di2:8,source_a_active_low:true,source_b_active_low:true,ats_position_a_active_low:true,ats_position_b_active_low:true,vehicle_power_active_low:true,generator_feedback_active_low:true,ats_transfer_assist_active_high:true,ac_charger_active_high:true,camper_dc_active_high:true,fan_active_high:true,generator_active_high:true,ats_natural_grace_ms:1000,ats_transfer_timeout_ms:5000,critical_load_shed_soc_pct:5,critical_load_restore_soc_pct:15,soc_low_pct:55,soc_high_pct:75,soc_ceiling_pct:80,fan_on_c:45,fan_off_c:38,generator_interface:0,generator_start_ms:60000,generator_stop_ms:30000,generator_warmup_ms:60000,generator_cooldown_ms:180000,generator_min_run_ms:600000,generator_min_off_ms:300000,generator_lockout_ms:600000,inverter_remote_mode:'maintained',inverter_remote_auto_soc:true,inverter_remote_pulse_ms:500,inverter_remote_feedback_timeout_ms:5000,balance_start_mv:15,balance_clear_mv:5,balance_delay_s:60,modular_devices:[{id:'TriStar60',type:'TriStar60',name:'Tristar60',display_order:2,role:'Solar charging',icon:'solar',connection:'Ethernet',address:'192.0.2.60',enabled:true},{id:'ProStar40',type:'ProStar40',name:'Prostar40',display_order:3,role:'Solar charging',icon:'solar',connection:'USB',address:'Preview UMC-1',enabled:true},{id:'SmartSolar30',type:'SmartSolar30',name:'Smartsolar30',display_order:1,role:'Solar charging',icon:'solar',connection:'Bluetooth LE',address:'AA:BB:CC:DD:EE:30',enabled:true},{id:'jbd',type:'JBD',name:'Battery',role:'House battery',icon:'battery',connection:'Bluetooth LE',address:'AA:BB:CC:DD:EE:40',enabled:true},{id:'dc_load_meter',type:'SmartShunt',name:'Camper DC loads',role:'Camper DC loads',icon:'loads',connection:'Bluetooth LE',address:'AA:BB:CC:DD:EE:50',enabled:true},{id:'inverter_load_meter',type:'SmartShunt',name:'Camper AC loads',role:'Inverter AC loads',icon:'loads',connection:'Bluetooth LE',enabled:true},{id:'pzem_ac',type:'PZEM-016',name:'AC power monitor',role:'AC power monitoring',icon:'loads',connection:'RS485',transport:'RS485',address:'board-rs485',modbus_unit_id:1,enabled:true},{id:'renogy',type:'Renogy',system_role:true,name:'Renogy60',display_order:5,role:'Vehicle charging',icon:'truck',connection:'Board I/O',transport:'Board I/O',address:'board',serial:'5,6,1,1',enabled:true},{id:'ac_charger',type:'AC Charger',system_role:true,name:'Vevor65',display_order:4,role:'AC battery charging',icon:'charger',connection:'Board I/O',transport:'Board I/O',address:'board',serial:'8000003',enabled:true},{id:'inverter',type:'Inverter',system_role:true,name:'Inverter',role:'AC loads',icon:'inverter',connection:'Board I/O',transport:'Board I/O',address:'board',serial:'8000002',enabled:true},{id:'generator',type:'Generator',system_role:true,name:'Generator',role:'Generator',icon:'generator',connection:'Board I/O',transport:'Board I/O',address:'board',serial:'6,7,1,1',enabled:true}]};return} // Preview reads the local fixture.
  if(dashboardSettingsRead)return dashboardSettingsRead; // Join a pending read or manual retry.
  dashboardSettingsRead=(async function(){ // Bound the controller request on a slower VPN connection.
    try{var response=await fetchWithTimeout("/api/v1/settings",{cache:"no-store"},12000);if(!response.ok)throw new Error("settings "+response.status);var loaded=await response.json();if(!loaded||!validDeviceRegistry(loaded.modular_devices))throw Error("Incomplete saved settings");normalizeLinePowerFields(loaded);settings=loaded;savedSettingsReady=true;settingsLoadError=""} // Never replace the configured inventory with an incomplete reply.
    catch(error){savedSettingsReady=false;settingsLoadError="Saved settings could not be loaded. Try again."} // Keep manual retry available after a failure.
  })(); // Share the operation with all callers.
  try{await dashboardSettingsRead}finally{dashboardSettingsRead=null} // Release the completed request.
}
async function loadEvents(){if(PREVIEW){events=[{timestamp:"09:14",source:"renogy",severity:"info",message:"Input transition measured; measured input transition 138 W"},{timestamp:"08:01",source:"jbd",severity:"info",message:"Cell spread within balance criteria"}];return}try{var response=await fetchWithTimeout("/api/v1/events?limit=100",{cache:"no-store"},5000);events=response.ok?await response.json():[]}catch(error){events=[]}}
 function refreshVisibleState(){refreshPhoneStatus();updateNetworkStatus();if(q('#modal.open'))refreshChargeVoltageReadings();if(typeof refreshThermostatReadings==='function'&&q('.environment-heading'))refreshThermostatReadings();var online=q("#online"),text=q("#onlineText"),version=q("#version"),connected=!!(state&&!stateLoadError&&((state.wifi&&state.wifi.online)||(state.ethernet&&state.ethernet.online)||(state.hotspot&&state.hotspot.online)));if(online)online.classList.toggle("live",connected);if(text)text.textContent=PREVIEW?"Preview":page==='history'&&hasLiveDashboardState?"History":stateLoadError?"Offline - last update failed":!hasLiveDashboardState?"Connecting":connected?"Connected":"Offline";if(version)version.textContent=!PREVIEW&&!hasLiveDashboardState?(stateLoadError?VERSION_UNAVAILABLE_LABEL:"Connecting"):(state&&state.version||VERSION_UNAVAILABLE_LABEL)}
async function loadOverviewState(signal){ // An interactive write supersedes background status, including a pending second route.
  var first=window.solsticeFirstSnapshot,paths=["/?overview_state=1","/api/v1/snapshot"],lastError=null;
  if(first){
    window.solsticeFirstSnapshot=null;
    var timer,early;
    try{
      early=await Promise.race([first.response,new Promise(function(resolve){timer=setTimeout(function(){resolve(null)},12000)})]);
    }finally{clearTimeout(timer);first.controller.abort()}
    if(early&&performance.now()-early.at<=3000){try{return acceptDashboardSnapshot(early.value)}catch(error){lastError=error}} // Use a first snapshot only while its telemetry is current.
    // Retry the compact route first even when the speculative read failed. The full diagnostic response is the final fallback.
  }
  for(var i=0;i<paths.length;i++){
    try{
      var response=await fetchWithTimeout(paths[i],{cache:"no-store",signal:signal},12000); // Cancel the actual network read when a switch is pressed.
      if(response.status===404&&i===0)continue; // Only an older controller needs a different snapshot URL.
      if(!response.ok)throw Error("state "+response.status); // Transport failures are not a reason to fetch the same state twice.
      var value=JSON.parse(await response.text());
      return acceptDashboardSnapshot(value);
    }catch(error){throw error} // Never block a control behind a redundant full snapshot.
  }
  throw lastError||Error("state request failed");
}
var refreshInFlight=false,refreshTask=null,backgroundRead=null; // Track a single replaceable read independently of user writes.
function interruptDashboardRead(){ // Let user input preempt lower priority telemetry immediately.
  if(backgroundRead)backgroundRead.abort(); // The response might already be buffered, so also discard its result below.
  var first=window.solsticeFirstSnapshot;if(first){window.solsticeFirstSnapshot=null;first.controller.abort()} // Retire a startup read captured before this command.
}
// Fast Controls sampling updates only readbacks, leaving focused controls and
// editable names in place. The normal refresh keeps its existing cadence.
function refreshRelayReadbacks(){ // Keep output feedback current even while an operator is editing a relay name.
  var io=state&&state.local_io||{},outputs=io.outputs||[]; // Read the map and values from one sample.
  document.querySelectorAll('[data-terminal-output]').forEach(function(card){ // Refresh every displayed output alongside the inputs.
    var p=terminalOutputReading(Number(card.dataset.terminalOutput),io),status=card.querySelector('[role="status"]'); // Use the current channel, not its array offset.
   var name=card.querySelector('h3'),label=card.querySelector('[data-output-status]'); // Leave focus and the relay shortcut in place.
   if(name&&name.textContent!==p.name)name.textContent=p.name; // Follow live relay assignments.
   if(label&&label.textContent!==p.label)label.textContent=p.label; // Keep the same plain status after each reading.
    if(status)status.className='charger-charge-row '+p.tone; // Show unknown or conflicting signals distinctly.
  }); // No extra network request is needed.
  document.querySelectorAll('.output-command[id]').forEach(function(card){ // Update text in place to preserve keyboard focus and draft names.
    var channel=Number(card.id.slice('relay-output-'.length)),sample=outputs.find(function(o){return o.channel===channel})||{},plan=relayControlState(channel,sample.mode,sample),feedback=relayOutputFeedback(sample,plan); // Match the physical channel, regardless of display name.
    var status=card.querySelector('[role="status"]'),label=status&&status.querySelector('span'); // Leave controls untouched during readback.
    if(label&&label.textContent!==feedback.label)label.textContent=feedback.label; // Announce an actual change once.
    if(status)status.className='charger-charge-row '+feedback.tone; // Update the visible shape with the observed state.
    var group=card.querySelector('.relay-switches'); // Every assignment uses the shared switch row.
    var name=card.querySelector('[data-output-name]'),title=relayDisplayName(channel,localChannelRole('outputs',channel,io)); // Never show a stale assignment after a remap.
    if(name&&name.textContent!==title)name.textContent=title; // Preserve an unchanged row.
    var warning=card.querySelector('[data-relay-warning]'),advice=relayAutoWarning(plan.role); // Follow live reassignment without replacing the focused switches.
    if(warning&&warning.textContent!==advice)warning.textContent=advice; // Update the note even while feedback is pending.
    if(!group||controlCommandPending)return; // Wait for command completion before changing an action under the pointer.
    if(plan.automatic===false)card.dataset.overrideMode=plan.target?'on':'off';else card.removeAttribute('data-override-mode'); // Keep the manual indicator in sync.
    var wrapper=document.createElement('div');wrapper.innerHTML=relayOutputButtons(channel,sample.mode,false,sample,plan); // Resolve the new action from the same sample as the label.
    var next=wrapper.firstElementChild;if(group.isEqualNode(next))return; // Leave both switches alone when neither reading changed.
    updateLiveView(group,next); // Keep the original Output and Auto buttons under the user's finger or keyboard focus.
    bindRelayCommands(group); // A changed assignment or reading must use the current action on the same relay row.
  }); // Keep other relay rows intact.
} // End of relay refresh.
function refreshInputReadbacks(){ // Update the physical and logical readbacks without replacing active controls.
 var io=state&&state.local_io||{},local=state&&state.local_devices||[];
 document.querySelectorAll('[data-input-lamp]').forEach(function(lamp){ // Fast samples update every lamp without replacing its button.
  var channel=Number(lamp.dataset.inputLamp),p=inputCardPresentation(channel,io,local); // Share the Terminal view's state rules.
  lamp.dataset.tone=p.tone;lamp.setAttribute('aria-expanded',String(selectedInput===channel)); // Keep expansion and state independent.
  lamp.setAttribute('aria-label','DI'+channel+' '+p.name+', '+p.label); // Name the role and state even when the colour cannot be seen.

 }); // Do not touch the editable relay names.
 if(typeof document.getElementById==='function'){var details=document.getElementById('inputDetail');if(details){details.hidden=!selectedInput;details.innerHTML=selectedInput?terminalDetails(selectedInput,io,local):''}} // Update just the expanded terminal once per sample.
 document.querySelectorAll('[data-input-channel]').forEach(function(card){
  var p=inputCardPresentation(Number(card.dataset.inputChannel),io,local),row=card.querySelector('.charger-charge-row'),label=card.querySelector('[data-input-status]'),signal=card.querySelector('[data-input-signal]');
  var title=card.querySelector('h3');if(title&&title.textContent!==p.name)title.textContent=p.name; // Match a changed input role without waiting for a page rebuild.
  if(row)row.className='charger-charge-row '+p.tone; // Pair tone and signal in this poll.
  if(label&&label.textContent!==p.label)label.textContent=p.label;
   if(signal&&signal.textContent!==p.signal)signal.textContent=p.signal; // Use voltage at the owner's terminal on every refresh.
 });
}
var nextControlReadAt=0,lastDashboardReadAt=0; // Reserve bandwidth for the full dashboard while keeping fast contacts responsive.
function refreshTransferReadbacks(sample){ // Use the same Controls response for the terminals and the source selector.
  var a=sample.ats,io=sample.local_io||state.local_io; // An older controller only refreshes transfer information on the normal snapshot.
  if(!a||a.hardware!=='Dual contactor'||!io)return; // Do not mix a legacy transfer with dual-contact readings.
  state.ats=a; // Keep the selected source and the actual contact indications independent.
  state.ac_flow=Object.assign({},state.ac_flow,{ats_position:a.position,ats_phase:a.phase,ats_fault:a.fault,ats_output_ac_valid:a.output_ac_valid,supplying_source:a.effective||'unknown', // Replace the previous source even during release.
    source_a_available:a.source_a_available,source_b_available:a.source_b_available}); // Only the controller can determine whether a contact sample has expired.
  var icon=q('.ac-flow-switch[data-flow-id="ats"]'); // Update the transfer map with the same observation as its switches.
  if(icon){ // Never remount the power flow or restart the animated paths for a contact read.
    var source=acFlowState(),label=icon.querySelector('em'),missing=noAcSources(source); // Map the measured input through the installed equipment.
    if(label)label.textContent=missing&&source.ats_output_ac_valid!==true?'No AC source':source.ats_output_ac_valid===false?'Camper AC off':acSupplyLabel(source); // Match the primary status.
    icon.dataset.noAc=String(missing);icon.classList.toggle('fault',a.fault===true); // Keep fault and availability independent.
    document.querySelectorAll('[data-ac-kind]').forEach(function(item){ // Update the equipment highlights as a single group.
      var kind=item.dataset.acKind,on=source.ats_source==='line_power'; // Use the observed supply instead of the requested one.
      item.classList.toggle('selected',kind==='load'?source.ats_output_ac_valid===true:on&&(kind==='generator'?source.generator_running===true:source.generator_running!==true)); // Match the active route.
      if(kind==='load')item.dataset.noAc=String(missing); // Match the transfer icon.
    });
  }
  var summary=q('.io-transfer-summary'); // Terminals shows the current request next to its measured result.
  if(summary){ // Preserve the live region and only change labels when needed.
    var labels=transferIoLabels(),status=summary.querySelector('strong'),selection=summary.querySelector('span'); // Reuse normal terminal wording.
    if(status&&status.textContent!==labels.status)status.textContent=labels.status; // Never infer delivery from the command.
    if(selection&&selection.textContent!==labels.selection)selection.textContent=labels.selection; // A request may change before the output does.
  } // Equipment uses the buttons below instead.
  var f=acFlowState(),view=transferControlState(f); // Share one set of current AC observations.
  document.querySelectorAll('.transfer-selection').forEach(function(tile){tile.classList.toggle('no-ac',noAcSources(f))}); // Clear the red cue as soon as either source recovers.
  document.querySelectorAll('[data-transfer-status]').forEach(function(node){if(node.textContent!==view.status)node.textContent=view.status}); // Preserve focus on the neighboring controls.
  document.querySelectorAll('button[data-transfer-auto]').forEach(function(button){ // Keep the next manual request tied to the latest confirmed supply.
    button.disabled=view.autoDisabled;button.dataset.commandValue=view.next||''; // Never send an old selection after a source drops.
    button.toggleAttribute('data-unknown',view.automatic===null); // An unknown command is not manual.
    if(view.automatic===null){button.removeAttribute('aria-checked');button.removeAttribute('role')}else{button.setAttribute('role','switch');button.setAttribute('aria-checked',String(view.automatic))} // Preserve switch semantics without replacing the focused node.
  }); // End automatic transfer refresh.
  document.querySelectorAll('button[data-transfer-source]').forEach(function(button){ // Refresh the original focusable element in both layouts.
    var item=view.sourceSwitch(button.dataset.transferSource); // Identify by source even when the next action is Off.
    button.dataset.commandValue=item.value;button.disabled=item.disabled; // Make manual selection available once ownership has changed.
    button.setAttribute('aria-checked',String(item.checked)); // Reflect the confirmed AC path as it changes under Auto.
  }); // Keep automatic transfers visible without rebuilding the card.
  document.querySelectorAll('[data-transfer-cancel]').forEach(function(button){ // Pending starts need a cancellation before any contact has closed.
    button.hidden=!view.cancel;button.disabled=!view.cancel||view.disabled('off'); // Hide the action while normal switches can stop the load.
  }); // Restore the ordinary switch-only layout as soon as the transfer completes.
  document.querySelectorAll('[data-transfer-recovery]').forEach(function(row){ // Update Overview and Controls without replacing the focused button.
    var button=row.querySelector('button'),issue=row.querySelector('[data-transfer-issue]'); // Each rendered control owns its recovery row.
    row.hidden=!view.resetVisible;button.disabled=!view.reset||view.disabled('off'); // Never enable reset during a command or without release.
    button.dataset.commandValue=view.reset;if(issue.textContent!==view.resetReason)issue.textContent=view.resetReason; // Invalidate stale actions and explain missing feedback.
  }); // Keep the original source selectors unchanged.
} // End transfer update.
async function readControlSamples(signal,sourceOnly){ // Take a compact snapshot of contacts and command state. // Load only the values that the input and relay rows use.
  var response=await fetchWithTimeout(sourceOnly?'/api/v1/control-readings?transfer=1':'/api/v1/control-readings',{cache:'no-store',signal:signal},8000); // Never fetch unrelated data to observe pickup.
  if(!response.ok)throw Error('Control readings '+response.status); // A failed response must not overwrite the last full snapshot.
  var sample=await response.json(); // A transfer-only reply intentionally omits other equipment.
  if(sourceOnly&&sample.ats&&sample.ats.hardware==='Dual contactor')return sample; // The complete observed transfer state is present.
  if(!sample.local_io||!Array.isArray(sample.local_devices))throw Error('Incomplete control readings');normalizeLinePowerFields(sample.local_io,sample.ats); // Require both controls collections.
  return sample; // Settings, network state and other equipment remain owned by the full refresh.
}
var followTransfer=false; // Use the existing contact sampling cadence while a source changes.
function applyControlReadings(sample){ // Apply one coherent board and contact sample to the visible controls.
    if(sample.local_io&&state.line_charge&&Number.isInteger(sample.local_io.charger_restart_s))state.line_charge.restart_remaining_s=sample.local_io.charger_restart_s; // Use the fast relay reading for an existing restart delay.
    if(sample.local_io&&sample.local_devices){state.local_io=sample.local_io;state.local_devices=sample.local_devices;refreshInputReadbacks()} // Update the existing Controls rows.
    refreshTransferReadbacks(sample); // Apply the latest source before computing manual source switches.
    if(page==='controls')refreshRelayReadbacks(); // Show actual terminals and requests together.
    var a=sample.ats;followTransfer=!!(a&&!a.fault&&!a.inverter_start_timeout&&(a.inverter_starting||['opening','qualifying','both-open','closing'].includes(a.phase))); // Finish as soon as the sequence settles.
} // Both taps and normal polling use this path.
async function refreshControlsInputs(){ // Reconcile actual pickup separately from the accepted source selection.
  var overview=page==='overview'&&followTransfer; // Most Overview reads need no extra contact traffic.
  if((page!=='controls'&&!overview)||document.hidden||controlCommandPending||refreshInFlight||Date.now()<nextControlReadAt)return; // Give writes priority.
  if(!PREVIEW&&(!state||!state.version||!availableDeviceRegistry()||(!followTransfer&&Date.now()-lastDashboardReadAt>3000))){await refresh();return} // Keep normal live data fresh.
  var started=Date.now(),read=backgroundRead=new AbortController();refreshInFlight=true; // A new command can cancel a poll.
  try{ // Accept only evidence captured after the last command.
    refreshTask=PREVIEW?Promise.resolve(state):readControlSamples(read.signal,overview); // Request only source feedback on Overview.
    var sample=await refreshTask;if(read.signal.aborted||(page!=='controls'&&page!=='overview'))return; // Ignore superseded polls.
    applyControlReadings(sample); // Keep background readings and manual switch results in the same order.
  }catch(error){if(!read.signal.aborted){followTransfer=false;nextControlReadAt=Date.now()+3000}} // A real failure returns to normal status polling.
  finally{backgroundRead=null;if(!read.signal.aborted&&!followTransfer)nextControlReadAt=Math.max(nextControlReadAt,Date.now()+Math.min(3000,Date.now()-started));refreshInFlight=false;refreshTask=null} // Keep one read in flight.
}
function fastPowerRefresh(){ // Speed up live measurements only after a successful response and outside a changeover.
  return (page==='overview'||page==='battery')&&hasLiveDashboardState&&!stateLoadError&&!followTransfer&&!document.hidden&&!controlCommandPending&&!refreshInFlight&&!dashboardSettingsRead; // Keep recovery and equipment feedback ahead of extra reads.
} // End live power timing.
function scheduledDashboardRefresh(){ // Avoid competition from unnecessary background requests.
  if(page==='history'&&historyTab==='daily')retryVisibleCalendar(); // Resume a failed visible solar chart after a network interruption.
  if(page==='history'&&typeof scheduleDashboardWarm==='function')scheduleDashboardWarm(); // Resume an interrupted queue on the existing tick without polling live state.
  if(page==='history'||document.hidden||dashboardSettingsRead||refreshInFlight||controlCommandPending)return; // Keep the visible chart independent of live refresh.
  if((pageChartRequest||dailyHistoryLoading||conceptBoundaryBusy)&&Date.now()-lastDashboardReadAt<9000)return;
  void refresh();
}
document.addEventListener('visibilitychange',function(){ // Restart reads skipped while the phone was asleep.
  if(document.hidden){if(typeof leaveRelayPage==='function')leaveRelayPage();stopZoomHistory();stopDashboardPlot();return} // Do not start or continue speculative graph traffic off screen.
  if(PREVIEW)return; // Local simulation has no controller reader.
  if(page==='history'&&(historyTab==='daily'||historyTab==='totals')){render();return} // Rendering joins pending reads and starts expired or missing graphs.
  if(pageCharts[page])void loadPageCharts(page); // Resume an unstarted Battery or Solar graph even without a live repaint.
  scheduledDashboardRefresh(); // Preserve normal polling on other pages.
});
async function refresh(){
  if(controlCommandPending)return; // Keep the normal readback path active during uploads.
  if(refreshInFlight)return refreshTask;
  var read=backgroundRead=new AbortController();refreshInFlight=true;lastDashboardReadAt=Date.now(); // Preserve the identity of this specific read. // Guarantee room for full snapshots between compact input reads.
  refreshTask=(async function(){
    var preserve=page==="history"||page==="settings"||(typeof devicePageState!=='undefined'&&devicePageState)||((page==="controls"||page==="battery")&&document.activeElement&&/^(INPUT|TEXTAREA|SELECT)$/.test(document.activeElement.tagName))||batteryModeSaving,hadState=!!(state&&typeof state==='object'); // Preserve any device or form editor already being used.
    try{
      if(PREVIEW){syncPreviewOperatingState();state=JSON.parse(JSON.stringify(mock));applyFlags()}
      else{var next=await loadOverviewState(read.signal);if(read.signal.aborted)return;state=next;hasLiveDashboardState=true;lastDashboardReadAt=Date.now();recoverDashboardSettings()} // A successful snapshot releases the pending startup retry.
      stateLoadError="";
     }catch(error){ // Failed status must not reconstruct a working page or report an intentional abort as a disconnection.
      if(read.signal.aborted)return; // A newer action owns the screen.
      stateLoadError=error&&error.message?String(error.message):"state request failed"; // Block new starts while actual status is unknown.
      if(!hadState)state=disconnectedState();else if(hasLiveDashboardState){ // Preserve the last complete page on a failed read.
        refreshVisibleState();refreshTransferReadbacks(state); // Keep connectivity and source indications current.
        if(page==='controls'){refreshRelayReadbacks();if(relayPageVisible())leaveRelayPage()} // Show offline feedback and stop renewing a lost session.
        return; // No old observation should appear as a new measurement.
      } // Keep current edits and focus.
    }
    var pause=q('[data-charge-pause]');if(pause){var message=chartPauseText();pause.hidden=!message;pause.textContent=message} // Keep the current charging decision accurate without losing the inspected bar.
    if(page==='history'&&q('#historyDevicesPending')&&availableDeviceRegistry())render();
    else if(typeof refreshDevicePage==='function'&&refreshDevicePage()){} // Rebuild an open registry device from fresh telemetry while its drafts remain in memory.
    else (preserve||controlCommandPending||sidebarPointerActive)?refreshVisibleState():render();
  })();
  try{await refreshTask}finally{backgroundRead=null;refreshInFlight=false;refreshTask=null;if(typeof scheduleDashboardWarm==='function')scheduleDashboardWarm()}
}
var firstDashboardPage='',firstDashboardAt=0; // Preserve only the last requested tab during streaming.
if(!PREVIEW&&window.solsticeFirstSnapshot&&!new URLSearchParams(location.search).get('page')){ // Deep links open directly on their requested page.
 window.solsticeFirstSnapshot.response.then(function(first){ // The existing state request already overlaps the dashboard download.
  if(typeof bindDynamic==='function'||!first||performance.now()-first.at>3000)return; // Leave a late snapshot to the normal startup path.
  try{state=acceptDashboardSnapshot(first.value)}catch(error){return} // An incomplete response still receives normal startup recovery.
  firstDashboardAt=first.at;hasLiveDashboardState=true;render(true); // Paint fresh live results while the rest of the file arrives.
 }); // Do not chain a second request or start a second poller.
}
