var solsticeToastTimer=null;
function notify(message,pending){var n=q("#toast");if(!n)return;if(solsticeToastTimer!==null)window.clearTimeout(solsticeToastTimer);solsticeToastTimer=null;n.textContent=message;n.classList.add("show");if(!pending)solsticeToastTimer=window.setTimeout(function(){n.classList.remove("show");solsticeToastTimer=null},5000)}
function reportCommandPersistence(result){
  if(result.settings_saved===false){notify('Not saved: '+(result.settings_error||result.message||'Settings write could not be confirmed.')+' — check before restarting.');return false}
  if(result.settings_saved===true){notify('Settings saved'+(result.accepted===false?' — equipment request not confirmed': ''));return true}
  // Backward compatibility: a physical command is not a confirmed settings write.
  notify(result.message||'Command accepted');return null;
}
function commandDeliveryNotice(error){ // A missing reply cannot establish whether equipment acted.
  return error&&['AbortError','TypeError','SyntaxError'].includes(error.name)?'Command outcome unknown. Checking current equipment status.':error&&error.message||'Command unavailable'; // Keep a rejected command distinct from a lost acknowledgement.
} // Use the same wording for equipment and raw relay controls.
async function reconcileCommandReadback(signal){ // Let a closing relay page abandon its own read without affecting equipment commands.
  var first=window.solsticeFirstSnapshot;if(first){window.solsticeFirstSnapshot=null;first.controller.abort()} // A prefetched pre-command snapshot cannot establish the result.
  try{ // Only the current page may publish a recovery reading.
    var sample=await loadOverviewState(signal);if(signal&&signal.aborted)return; // A late reply cannot replace readings on the reopened page.
    state=sample;stateLoadError='';hasLiveDashboardState=true;lastDashboardReadAt=Date.now(); // Preserve navigation and form drafts.
  }catch(error){if(signal&&signal.aborted)return;stateLoadError=error&&error.message||'Status refresh failed';throw error} // Closing Relays is not a connection failure.
} // The caller retains its normal pending indicator until this read finishes.
var relayPageSession=null,relayRowMessages=Object.create(null); // Keep ownership and status local to this page.
function relayRowNotice(channel,plan){ // Show messages only on the affected output.
  var entry=relayRowMessages[channel],view=state.local_io&&state.local_io.relay_view; // A new boot or command can change the live view.
  if(!entry)return ''; // Leave unrelated rows alone.
  if(entry.role!==plan.role||!entry.pending&&entry.view!==view){delete relayRowMessages[channel];return ''} // Never carry an old result onto a new assignment.
  return entry.text; // The caller escapes text before insertion.
} // A message does not select the switch.
function paintRelayRows(){ // Preserve focus and scroll position after a tap.
  if(!relayPageVisible())return; // A late reply must not reopen Relays.
  if(typeof refreshRelayReadbacks==='function')refreshRelayReadbacks();else if(!controlCommandPending)render(); // Support initial paint before live refresh is ready.
} // Only the rows need updating.
function relayPageVisible(){ // A physical request belongs to the visible relay controls.
  return page==='controls'&&controlSection==='relays'&&!document.hidden&&!(typeof devicePageState!=='undefined'&&devicePageState); // Subtabs, device pages and hidden browser tabs all release.
} // End page visibility.
function newRelaySession(){ // A reopened page never adopts an old request.
  var bytes=window.crypto.getRandomValues(new Uint8Array(12)); // Distinguish concurrent clients without saving an identifier.
  return {id:Array.from(bytes,function(x){return x.toString(16).padStart(2,'0')}).join(''),timer:null,requests:new AbortController()}; // Keep pending replies local to this visit.
} // End session creation.
async function relayRequest(session,operation,fields){ // The private dashboard and remote operation share the controller endpoint.
  var body=Object.assign({target:'relay',operation:operation,session:session.id,request_id:'ro-'+Date.now()},fields); // A session release carries no switch value.
  var options={method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body),keepalive:operation==='release'}; // Let page exit send one final handback.
  if(operation!=='release')options.signal=session.requests.signal; // Stop waiting for the old page's replies without cancelling its return to Auto.
  var response=await fetchWithTimeout('/api/v1/commands',options,5000),result=await response.json(); // A delivery error never causes a second actuation.
  if(!response.ok||result.accepted!==true){ // Separate a confirmed rejection from a lost response.
    var failure=Error(result.message||'Relay did not switch'); // Show the controller's reason for the selected output.
    failure.relayRejected=response.status===409&&result.accepted===false&&result.request_id===body.request_id; // Only a matching reply can rule out uncertain delivery.
    throw failure; // No automatic retry of an output command.
  } // End controller refusal.
  return result; // Output feedback comes separately.
} // End request transport.
function renewRelayPage(session){ // Keep overrides only while this specific page has control.
  if(session!==relayPageSession||PREVIEW)return; // Never keep an old page alive from a new one.
  if(session.timer!==null)window.clearTimeout(session.timer); // Only one renewal at a time.
  session.timer=window.setTimeout(async function(){ // A missed exit is bounded by the controller timeout.
    if(session!==relayPageSession)return; // A pending timer cannot resurrect an old request.
    if(!relayPageVisible()||stateLoadError){leaveRelayPage();return} // No unseen renewals after leaving the controls.
    try{await relayRequest(session,'renew');renewRelayPage(session)} // Renewal cannot select or restart a load.
    catch(error){if(session===relayPageSession){leaveRelayPage();nextControlReadAt=0;void refreshControlsInputs()}} // A fresh sample confirms release without replaying any command.
  },Math.max(500,Math.floor(state.local_io.relay_timeout_ms/3))); // Use the timeout advertised by the connected controller.
} // End session renewal.
function previewRelay(channel,mode){ // Preview requested modes without inventing live contact or heater feedback.
  for(var io of new Set([mock.local_io,state.local_io])){ // Keep the preview model and open view in agreement.
    for(var output of io.outputs||[]){ // Match only the selected row and its paired source.
      if(!channel||output.channel===channel)output.temporary=mode; // A page exit clears every preview override independently.
    } // End simulated rows.
  } // End preview models.
} // End request preview.
async function refreshReleasedRelays(session){ // A release changes the revision required by the next deliberate tap.
  if(session.busy){session.refreshDue=true;return} // Let the cancelled command finish before reading the returned rows.
  if(document.hidden||page==='history'||controlCommandPending||relayPageSession)return; // A new visit or a newer command owns its own feedback.
  if(relayPageVisible()&&refreshTask&&backgroundRead){ // An earlier relay poll may still contain the previous Manual selection.
    var oldRead=refreshTask;interruptDashboardRead(); // Stop the older poll rather than treating it as confirmation of Auto.
    try{await oldRead}catch(error){} // Cancellation is expected when a release overtakes a poll.
  } // Wait only for the cancelled poll to unwind.
  if(!document.hidden&&page!=='history'&&!controlCommandPending&&!relayPageSession)void refresh(); // Read current state without resending any switch command.
} // End release readback.
function leaveRelayPage(){ // Release immediately, even if navigation interrupts the first command.
  relayRowMessages=Object.create(null); // Discard results from the previous test.
  var session=relayPageSession;if(!session)return; // Browsing or leaving an untouched page sends nothing.
  relayPageSession=null;if(session.timer!==null)window.clearTimeout(session.timer); // Cut off further renewals before sending the release.
  session.requests.abort(); // A stalled reply from this visit must not keep the switches busy when Relays reopens.
  if(PREVIEW){previewRelay(0,'auto');return} // A local preview never addresses a controller.
  void relayRequest(session,'release').then(function(){ // The controller clears only this page's requests.
    void refreshReleasedRelays(session); // Never reuse a reading taken before the release.
  }).catch(function(){if(!document.hidden)notify('Checking return to Auto. The controller will release the switches automatically.')}); // The independent device timeout still runs.
} // End page release.
window.addEventListener('pagehide',leaveRelayPage); // Includes closing, reloading and the browser back/forward cache.
async function relayCommand(channel,mode,role){ // All eight switches send their actual RO number.
  if(controlCommandPending||!relayPageVisible())return; // Do not replay a click after leaving this view.
  var io=state&&state.local_io||{}; // Keep current relay view metadata for the page-owned command.
  if(!['on','off','auto'].includes(mode)){notify('Choose On, Off or Auto.');return} // Keep the output action limited to the selected relay level.
  var session=relayPageSession||(relayPageSession=newRelaySession()),sent=false,reading=false; // An exit can release the first command while it is in transit.
  var notice=relayRowMessages[channel]={role:role,pending:true,text:mode==='auto'?'Returning to Auto…':mode==='on'?'Turning on…':'Turning off…'}; // Identify the selected relay immediately.
  session.busy=true;setControlPending(true);paintRelayRows(); // Track this page's pending command until cancellation finishes.
  try{ // Command once and reconcile physical feedback.
    if(PREVIEW){previewRelay(channel,mode);return} // Change intent only in the preview.
    sent=true;var result=await relayRequest(session,'temporary',{view:io.relay_view,role:role,channel:channel,value:mode}); // No persistent setting is changed.
    if(session!==relayPageSession)return; // Ignore a late acknowledgement after navigation.
    renewRelayPage(session); // A visible owner may keep an accepted manual request active.
    reading=true; // Never replay a command after a missing response.
    { // A relay switch needs only the live input and output readings.
      try{ // Check the updated control revision before accepting another tap.
        var sample=await readControlSamples(session.requests.signal); // Cancel only this page's pending reading on exit.
        if(session!==relayPageSession||!relayPageVisible())return; // A departed page has already handed control back.
        if(!sample.local_io.relay_view||!Array.isArray(sample.local_io.outputs)||!sample.local_io.outputs.some(function(o){return o.channel===channel}))throw Error('Relay feedback unavailable'); // Reject incomplete switch data.
        applyControlReadings(sample); // A high output and a closed contact are separate readings.
      }catch(readError){ // A stale display must not allow a blind second command.
        if(session!==relayPageSession||!relayPageVisible())return; // Ignore a late read after leaving Relays.
        await reconcileCommandReadback(session.requests.signal); // Cancel the fallback read too if this page closes.
      } // End the readback.
    } // End maintained relay feedback.
    if(session!==relayPageSession)return; // Navigation already released the command.
    var held=(state.local_io.outputs||[]).some(function(o){return o.temporary==='on'||o.temporary==='off'}); // No renewal traffic for an automatic bank.
    if(!held){window.clearTimeout(session.timer);relayPageSession=null} // Individual Auto may have cleared the final output.
    if(result.message&&mode==='auto')notify(result.message); // Explain explicit handback without an extra confirmation.
  }catch(error){ // A lost reply must never turn into a repeated command.
    if(session!==relayPageSession||!relayPageVisible())return; // Ignore replies from a test that already ended.
    notice.text=reading?'Output unconfirmed':error.relayRejected?(mode==='auto'?'Auto':mode==='on'?'On':'Off')+' declined · '+error.message:'Command unconfirmed'; // Keep the reason beside this switch.
    notice.failed=true; // Keep a refused action visible until the next change.
    notify(commandDeliveryNotice(error)); // Preserve the connection-loss notice.
    if(sent&&!reading&&session===relayPageSession){ // Ignore replies after an exit has already cancelled this session.
      try{ // Reconcile the actual output after an unsuccessful command.
        await reconcileCommandReadback(session.requests.signal); // A lost reply gets one read and no retry.
        var current=state.local_io&&state.local_io.outputs; // Use feedback captured after this tap.
        if(error.relayRejected&&session===relayPageSession&&session.timer===null&&Array.isArray(current)&&current.some(function(o){return o.channel===channel&&o.temporary==='auto'}))relayPageSession=null; // An unused page release would invalidate the next tap's fresh revision.
      }catch(readError){notify('Relay feedback unavailable')} // Keep the conservative release path for uncertain delivery.
    } // End rejection readback.
    if(session===relayPageSession && (stateLoadError||session.timer===null))leaveRelayPage(); // Release any possible override when a page did not establish ownership.
  }finally{ // Do not reopen the page the operator just left.
    if(notice===relayRowMessages[channel]){ // Navigation clears notices for the previous test.
      if(notice.failed){notice.pending=false;notice.view=state.local_io&&state.local_io.relay_view} // Bind an error to the reconciled view.
      else delete relayRowMessages[channel]; // Use the measured result after a successful operation.
    } // Never copy a command value into pin feedback.
    session.busy=false;setControlPending(false);nextControlReadAt=0; // Resume input polling immediately.
    if(session.refreshDue)void refreshReleasedRelays(session); // A fast release reply may have arrived before the earlier command ended.
    paintRelayRows(); // Show the latest switch position and physical output separately.
  } // End operation.
} // End temporary relay command.
var controlCommandPending=false,sidebarPointerActive=false;
function setControlPending(pending){
  controlCommandPending=pending;
  if(pending&&!PREVIEW){interruptDashboardRead();cancelDashboardWarm(null);cancelExactChart();if(equipmentFetchController){++equipmentRequest;equipmentFetchController.abort();equipmentFetchController=null}if(trendFetchController){++trendRequest;trendFetchController.abort();trendFetchController=null}} // Operator commands take precedence over display and explicit raw reads. // Background reads yield to operator commands.
  document.querySelectorAll('.overview-actions,.quick-ownership-row,.equipment-recovery,.transfer-recovery').forEach(function(group){ // Hold every source choice together during dispatch.
    group.setAttribute('aria-busy',pending?'true':'false');
    group.querySelectorAll('button').forEach(function(button){
      if(pending){button.dataset.wasDisabled=button.disabled?'true':'false';button.disabled=true}
      else if(button.dataset.wasDisabled!==undefined){button.disabled=button.dataset.wasDisabled==='true';delete button.dataset.wasDisabled}
    });
  });
}
async function command(target,operation,value){
  if(controlCommandPending)return; // Only a pending equipment command owns this command path.
  if(operation==='discharge_fet'&&String(value).split('@')[0]==='false'&&!confirm('Turn off battery discharge? This can cut power to the camper and Solstice.'))return; // Avoid losing the control connection from a stray tap.
  var transferReply=null; // Update the same switches after pending state has been released.
  var temporary=target==='ats'&&dualTransferInstalled()||target==='relay'||operation==='charge_fet'||operation==='discharge_fet'||operation==='pack_heat'||operation==='acknowledge_safety'; // A dual source request changes live demand only.
  notify(temporary?'Applying…':'Saving…',true);
  try{
    setControlPending(true);
    if(!PREVIEW&&(!hasLiveDashboardState||stateLoadError)){notify('Status unavailable. Check the equipment and try again.');return} // Never dispatch a queued action after a failed read.
    if(target==='ats'&&operation==='reset_transfer'&&(!value||transferControlState(acFlowState()).reset!==value)){notify('Transfer status changed. Check the current supply.');return} // Never submit a stale reset after a refresh.
    const result=await dispatchCommand(target,operation,value); // Each click sends at most one command.
    if(PREVIEW){state=JSON.parse(JSON.stringify(mock));applyFlags()}
    else if(target==='ats'&&dualTransferInstalled()){ // Source changes only need the transfer state.
      transferReply=result&&result.ats?result:await readControlSamples(); // Read compact feedback once on old firmware or an interrupted reply.
      if(!transferReply.ats||transferReply.ats.hardware!=='Dual contactor')throw Error('Transfer status unavailable'); // Never infer pickup from command acceptance.
    }else await reconcileCommandReadback(); // Other commands can affect the battery, heaters and solar policy.
    stateLoadError='';
  }catch(error){stateLoadError=error.message||'Status refresh failed';notify('Current equipment status unavailable: '+stateLoadError)}
  finally{ // Refresh the current charger from the reconciled snapshot while preserving the open editor.
   setControlPending(false); // Re-enable interaction once the single command and its readback finish.
   if(transferReply){ // Selection and contact position can change at different times.
     refreshTransferReadbacks(transferReply); // Retain switch focus and scroll position.
     if(page==='controls'&&controlSection==='relays')refreshRelayReadbacks(); // A source selection updates both relay rows immediately.
     followTransfer=true;nextControlReadAt=0; // Let the existing cadence follow physical movement.
    }else if(!['enable','mode'].includes(operation)||typeof refreshDevicePage!=='function'||!refreshDevicePage())render(); // Preserve unfinished charger edits when toggling ownership.
 } // End command cleanup.
} // End dashboard command.
async function dispatchCommand(target,operation,value){ // Dispatch one selection without mapping dual contactors onto the inverter remote.
 var sourceRequest=target==='ats'&&operation==='source',dualSource=sourceRequest&&dualTransferInstalled(); // Distinguish the dual controller from the original automatic switch.
 var sourceNotice=dualSource?transferSelectionName(value)+' requested':sourceRequest?(value==='source-a'?'Switching to inverter':value==='source-b'?'Switching to Line Power':''):''; // A request does not confirm power.
 if(target==='heater'&&operation==='set'){target='jbd';operation='heater';value=value==='automatic'?'auto':value} // Preserve the existing non-transfer operations.
 // Temporary RO commands use relayCommand and never write equipment configuration.
 if(PREVIEW){ // Simulate intent without inventing feedback.
    if(operation==='mode'&&mock.line_charge&&configuredLocalType('AC Charger')?.id===target){ // Preview changes the request without fabricating a relay reading.
      mock.line_charge.auto=value==='auto';mock.line_charge.requested=value==='on'||value==='auto'&&mock.line_charge.heat_requested; // Match manual and automatic ownership.
      mock.line_charge.reason=value==='off'?'Manual Off':mock.line_charge.requested?'Waiting for permission':'Target reached';return; // Preview never commands equipment.
    } // End preview charger request.
  if((target==='ats'&&operation==='reset_transfer')||(target==='jbd'&&operation==='acknowledge_safety')||(target==='generator'&&operation==='reset_fault')){notify('Reset is unavailable in preview.');return} // Preview cannot acknowledge a controller fault.
  if(dualSource){mock.ats=Object.assign({},mock.ats,{requested:value});notify(sourceNotice);return} // Do not simulate position, supply or inverter changes.
 if(operation==='charge_fet'||operation==='discharge_fet'||operation==='pack_heat'){var pack=jbdReadingsFor(configuredDevice(target),mock),parts=String(value).split('@');if(!pack||parts[1]&&parts[1]!==pack.address)throw Error('Battery changed. Reopen its controls.');pack[operation==='pack_heat'?'heater_timed_requested':operation]=parts[0]==='true';return} // Simulate only the selected switch.
 if(target==="jbd"&&operation==="heater"){ // Mirror the timed request and its release in the local preview only.
  var hb=mock.battery.jbd,was=hb.heater_timed_requested,heat=mock.line_charge; // Keep one shared primary battery reading.
  settings.heater_mode=value==="auto"?"automatic":value;hb.heater_mode=settings.heater_mode; // Use the persisted selection names.
  var ht=hb.temperatures_c||[],cold=ht.length===3?Math.min(ht[1],ht[2]):NaN,hot=Math.max.apply(null,ht); // P1 cannot by itself start a cycle.
  var assist=value==='auto'&&!!(settings.charge_limit_preheat&&mock.charge_limit?.preheat_requested); // Preview only a configured request.
  var normal=settings.heater_target_c??settings.heater_stop_c,targetC=value==='on'?settings.heater_max_c:assist?Math.max(normal,settings.charge_limit_heat_c):normal; // Keep comfort and preheat targets separate.
  hb.heater_timed_requested=value==="on"||(value==="auto"&&cold<targetC&&hot<settings.heater_stop_c&&(cold<=settings.heater_start_c||was||assist)); // Respect both cell probes and the warmest limit.
  hb.heater_timed_pending=false;hb.heater_timed_waiting=false;hb.heater_timed_accepted=hb.heater_timed_requested; // Mock a reply without setting the heater bit.
  hb.heater_timed_last_ack_ms=hb.heater_timed_requested?Date.now():0;hb.heater_timed_window_open=!!(was&&!hb.heater_timed_requested); // Model the final pulse on release.
  hb._heater_stop_until=hb.heater_timed_window_open?Date.now()+10000:0;hb.heater_command_path="timed_e4"; // Preview follows the timed request protocol.
  if(heat)Object.assign(heat,{heat_requested:hb.heater_timed_requested,heat_accepted:hb.heater_timed_accepted,heat_for_charge:assist,heater_on:hb.heater_timed_requested||hb.heater_timed_window_open?null:false, // No simulated physical confirmation.
   heater_c:Number.isFinite(cold)?cold:null,target_c:targetC,heat_reason:hb.heater_timed_requested?'Heat requested':hb.heater_timed_window_open?'Stopping':value==='off'?'Battery managed':cold>=targetC?'Target reached':'Standby'}); // Update all preview views together.
  await refresh();return; // No live command from the preview.
 } // End preview heat command.
 if(target==="ats"&&operation==="source"){if(!["source-a","source-b","auto"].includes(value))throw Error("Choose Source A, Source B or Auto");if(value==="source-b"&&acFlowState().source_b_available!==true)throw Error("Source B AC must be present before requesting transfer to B");target="inverter";operation=value==="auto"?"automatic":"power";value=value==="auto"?"true":value==="source-a"?"on":"off";}if(target==="inverter"){var remote=mock.inverter_remote;if(operation==="power"){remote.automatic=false;remote.target_on=value==="on"}else if(operation==="automatic")remote.automatic=value===true||value==="true";settings.inverter_remote_auto_soc=remote.automatic;syncPreviewOperatingState();notify(sourceNotice||"Preview inverter command");return}if(target==="camper_dc_loads"&&operation==="automatic"){mock.local_io.camper_dc_mode=value===true||value==="true"?'auto':'manual';await refresh();return}if(target==="camper_dc_loads"&&operation==="mode"){mock.local_io.camper_dc_mode=value;mock.ac_flow=mock.ac_flow||{};mock.ac_flow.camper_dc_master_known=true;mock.ac_flow.camper_dc_master_enabled=value==="on"||(value==="auto"&&settings.mode==="active");await refresh();return}var previewController=(mock.controllers||[]).find(function(controller){return controller.id===target});if(previewController&&operation==="enable"){var previewEnabled=value===true||value==="true"||value==="1";previewController.manual_stop_requested=!previewEnabled;previewController.charging_enabled=previewEnabled;var previewCommand=(mock.solar_automation.direct_commands||[]).find(function(item){return item.controller_id===target});if(previewCommand){previewCommand.command_on=previewEnabled;previewCommand.acknowledged=true}await refresh();notify("Preview command: "+target+" "+(previewEnabled?"enabled":"disabled"));return}if(target==="generator"&&(operation==="start"||operation==="stop")){var running=operation==="start";Object.assign(mock.generator,{command_on:running,running_known:true,running:running,phase:running?"running":"off",automatic_enabled:false});await refresh();return}if(target==="generator"&&operation==="automatic"){mock.generator.automatic_enabled=value===true||value==="true";settings.generator_auto=mock.generator.automatic_enabled;await refresh()}notify("Preview command: "+target+" "+operation);return}try{var response=await fetchWithTimeout("/api/v1/commands",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({request_id:"ui-"+Date.now(),target:target,operation:operation,value:value})},30000);var result=await response.json();if(result.settings_saved===false){reportCommandPersistence(result);return result}if(!response.ok||result.accepted===false){if(result.settings_saved===true){notify('Settings saved — '+(result.message||'equipment request not confirmed'));return}throw new Error(result.error||result.message||"Command rejected")} // Legacy preview and normal request delivery.
 if(target==='ats'&&operation==='reset_transfer'){notify('Transfer reset to Off');return result} // The board has verified the stopped state and saved Off.
 if(dualSource){notify(sourceNotice);return result} // Use the returned command and contact state independently.
 if(target==='jbd'&&operation==='acknowledge_safety'){notify('Battery protection reset');return} // The backend cleared only the existing battery latch.
 if(target==='generator'&&operation==='reset_fault'){if(result.settings_saved===true)settings.generator_auto=false;notify(result.message||'Generator fault reset');return} // Reset leaves the saved generator Auto preference off.
 var persisted=reportCommandPersistence(result);if(target==="jbd"&&operation==="heater"&&persisted===true)settings.heater_mode=value==="auto"?"automatic":value;if(target==="generator"&&operation==="automatic"&&persisted===true)settings.generator_auto=value===true||value==="true";}catch(error){notify(commandDeliveryNotice(error));return result}}
function validPuhMac(mac){return /^[0-9a-f]{2}(:[0-9a-f]{2}){5}$/i.test(mac)&&!/^(00:){5}00$|^(ff:){5}ff$/i.test(mac)} // Match the controller's endpoint rules.
function validateHardwareRecord(name,transport,address,key,pairingPin,serial,keepKey,keepPin){if(localEquipmentType(name)){if(name==='Inverter'&&address!=='board'&&(!address.startsWith('puh:')||!validPuhMac(address.slice(4))))return 'Choose a nearby inverter or enter its Bluetooth address.';if(transport!=='Board I/O'||!/^[0-8],[0-8],[01],[01]$/.test(serial))return 'Choose valid input and output channels.';return ''}if((name==="TriStar60"&&transport!=="Ethernet")||(name==="SmartSolar30"&&transport!=="Bluetooth LE"&&transport!=="USB")||(environmentType(name)&&transport!=='RS485')||(morningstarUsbType(name)&&transport!=="USB"&&!proStarEthernet(name,transport))||(pzemType(name)&&transport!=="RS485")||((name==="JBD"||name==="SmartShunt")&&transport!=="Bluetooth LE")){return "identity and transport combination is not allow-listed"}if(name==="SmartShunt"&&transport==="Bluetooth LE"&&!address&&!key)return "";if((pzemType(name)||environmentType(name))&&!address)address='board-rs485';if(proStarEthernet(name,transport)){
  var endpoint=address.split(':');
  if(!validProStarIp(endpoint[0])||endpoint.length>2||(endpoint.length===2&&(!/^[0-9]{1,5}$/.test(endpoint[1])||Number(endpoint[1])<1||Number(endpoint[1])>65535)))return "Enter a valid EMC-1 IPv4 address and TCP port.";
}if(!address&&name!=='ProStar40')return "Enter the device address or cable identity.";if(transport==="Bluetooth LE"&&!/^[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}$/.test(address)){return "Bluetooth LE hardware address is invalid"}if((name==="SmartSolar30"||name==="SmartShunt")&&transport==="Bluetooth LE"&&!(keepKey&&!key)&&!/^[0-9A-Fa-f]{32}$/.test(key)){return "The Bluetooth key must contain 32 hexadecimal characters"}if(name==="SmartSolar30"&&transport==="Bluetooth LE"&&(!(keepPin&&!pairingPin)&&!/^\d{6}$/.test(pairingPin)))return "The Bluetooth pairing PIN must contain six digits";if(name==="SmartSolar30"&&transport==="Bluetooth LE"&&!serial)return "Enter the controller serial number for private control";if(name==="SmartSolar30"&&transport==="USB"&&!serial)return "SmartSolar30 VE.Direct serial is required";return ""}
async function addHardwareRecord(){notify("Use Add device to configure hardware.")}
var inventoryWriteBusy=false,inventoryNeedsRead=false; // A lost reply must be reconciled before another write.
async function readDeviceOutcome(){ // Read both runtime membership and durable storage before permitting a retry.
 const list=await fetchWithTimeout('/api/v1/devices',{cache:'no-store'},10000); // Bypass a cached list after an interrupted edit.
 if(!list.ok)throw Error('Device list unavailable.'); // Keep the previous list intact.
 const result=await list.json();if(!Array.isArray(result.devices))throw Error('Device list unavailable.'); // Refuse an incomplete inventory.
 const storage=await fetchWithTimeout('/api/v1/configuration-storage',{cache:'no-store'},10000); // A live change alone cannot verify persistence.
 if(!storage.ok)throw Error('Storage status unavailable.'); // The next attempt remains read-only.
 await storage.json();settings.modular_devices=result.devices;if(state)state.modular_devices=result.devices;inventoryNeedsRead=false; // Update the source used by both views.
}
async function writeDeviceRecord(path,method,body){ // Share add, edit and remove outcomes across the wizard.
 if(inventoryWriteBusy)throw Error('A device change is still in progress.'); // One write at a time.
 inventoryWriteBusy=true;let known=false; // Until a valid reply arrives, the outcome is uncertain.
 try{ // Always release the edit lock on a timeout.
  if(inventoryNeedsRead){known=true;await readDeviceOutcome();render();throw Error('Device list refreshed. Check it before trying again.')} // Never replay a stale request.
  const reply=await fetchWithTimeout(path,{method:method,headers:{'Content-Type':'application/json'},body:JSON.stringify(body)},30000); // Bound the whole device save.
  const result=await reply.json(); // Handle a truncated reply as unknown.
  if(result.applied_in_memory===true)throw Error('Changed on this controller. Save failed. Check before restarting.'); // Reconcile even on HTTP 503.
  if(!reply.ok){known=reply.status>=400&&reply.status<500;throw Error(result.error||'Device change unavailable.')} // Distinguish a validation rejection.
  if(!Array.isArray(result.devices)||result.saved!==true)throw Error('Save was not confirmed.'); // Never erase the list on a missing field.
  settings.modular_devices=result.devices;if(state)state.modular_devices=result.devices; // Publish the verified list once.
 }catch(error){ // Preserve a different open wizard while the earlier request completes.
  if(known)throw error;inventoryNeedsRead=true; // A failed read retains the retry barrier.
  try{await readDeviceOutcome();render()}catch(ignored){} // A failed second read must not trigger another write.
  throw Error(error.message.startsWith('Changed on this controller.')?error.message:'Save unconfirmed. Check Devices before trying again.'); // Distinguish an ambiguous outcome.
 }finally{inventoryWriteBusy=false} // Unlock after reconciliation finishes.
}
async function removeHardwareRecord(id,showInlineError){if(PREVIEW){invalidatePreviewConnection((settings.modular_devices||[]).find(function(d){return d.id===id}));settings.modular_devices=(settings.modular_devices||[]).filter(function(d){return d.id!==id});notify(id+" removed from preview");render();return}try{await writeDeviceRecord("/api/v1/devices?id="+encodeURIComponent(id),"DELETE",{id:id});notify("Device removed");render()}catch(error){if(showInlineError)throw error;notify(error.message||"Hardware removal unavailable")}} // Use the same single-write path for removal.
async function updateHardwareRecord(button){var editor=button.closest("[data-edit-id]"),id=editor&&editor.dataset.editId,name=editor&&editor.querySelector("[data-device-name]").value.trim(),role=editor&&editor.querySelector("[data-device-role]").value.trim(),enabled=!!(editor&&editor.querySelector("[data-device-enabled]").checked),body={id:id,name:name,role:role,enabled:enabled};if(!id||!name||!role){notify("Name and role are required");return}if(PREVIEW){var record=(settings.modular_devices||[]).find(function(d){return d.id===id});if(record){record.name=name;record.role=role;record.enabled=enabled}notify(name+" updated in preview");render();return}try{var response=await fetch("/api/v1/devices",{method:"PUT",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)}),data=await response.json();if(!response.ok)throw new Error(data.error||"device "+response.status);settings.modular_devices=data.devices||[];notify(name+" updated");render()}catch(error){notify(error.message||"Device update unavailable")}}
function bindInverterRemoteSettings(form){
 var mode=form.elements.inverter_remote_mode,automatic=form.elements.inverter_remote_auto_soc,pulse=q('#inverterRemotePulseField'),timeout=form.elements.inverter_remote_feedback_timeout_ms; // Bind just the mode and its applicable inputs.
 if(!mode||!automatic)return; // Other device forms have no inverter fields.
 function sync(){ // Keep the draft useful when switching between maintained and push-button interfaces.
  var off=mode.value==='unconfigured'; // No interface means no automatic commands.
  if(pulse)pulse.hidden=mode.value!=='pulse_toggle'; // A maintained switch needs no pulse length.
  if(timeout)timeout.disabled=off||inverterRemoteInterfaceLocked(); // A running inverter cannot be remapped.
  automatic.disabled=off; // Keep manual ownership selectable on either supported interface.
 } // End inverter field state.
 form.addEventListener('solstice-interface-saved',sync);mode.addEventListener('change',sync);sync(); // Refresh without losing the selected Auto value.
} // End inverter setup binding.
function bindChargeLimitSettings(form){ // Keep the settings accessible inline and keep the draft in the same form.
  var fields=form.elements,enabled=fields.charge_limit_configured,choice=fields.charge_limit_profile,profile=choice||fields.charge_limit_lf230; // Use the new selector when available.
  if(fields.charge_limit_preheat){ // Assisted heat is relevant only when both automatic policies are available.
    var heat=fields.charge_limit_preheat,target=fields.charge_limit_heat_c; // Leave ordinary heater settings independent.
    form.syncChargeHeat=function(){ // Update dependent fields without discarding any edits.
      var available=settings.charge_limit_configured&&(settings.charge_limit_lf230||settings.charge_limit_profile==='custom')&&(!fields.heater_control||fields.heater_control.checked); // A disabled heater cannot assist charging.
      heat.closest('.row').hidden=heat.disabled=!available; // Avoid showing an inactive switch.
      target.closest('.field').hidden=target.disabled=!available||!heat.checked; // Only offer a target while preheat is selected.
      var hint=form.querySelector('[data-preheat-guidance]');if(hint)hint.hidden=!available; // Keep guidance with the relevant switch.
    };
    heat.addEventListener('change',form.syncChargeHeat);if(fields.heater_control)fields.heater_control.addEventListener('change',form.syncChargeHeat);form.syncChargeHeat(); // Apply immediately, including restored drafts.
  }
  if(!enabled)return; // Other equipment does not own the charge profile.
  if(choice)bindCellTable(form); // Stage table edits before binding any automatic save.
  function sync(){ // Switch visible settings without re-rendering or overwriting a draft.
    var adaptive=!!(enabled.checked&&profile&&(choice?choice.value!=='fixed':profile.checked)); // Preserve the older preset switch on older firmware.
    if(choice){ // Keep a saved table when another profile is selected.
      var editor=form.querySelector('[data-cell-editor]');if(editor)editor.hidden=!adaptive||choice.value!=='custom'; // No nested navigation.
    } // End editor visibility.
    function show(name,visible){ // Hide each whole label and control together.
      var input=fields[name];if(!input)return;input.disabled=!enabled.checked||!visible; // Exclude hidden controls from ordinary input validation.
      var row=input.closest&&input.closest('.field,.row');if(row)row.hidden=!enabled.checked||!visible; // Retain focus on the switch which changed.
    } // End field visibility.
    show('charge_limit_a',true);show('charge_limit_lf230',true); // One shared maximum in either mode.
    show('charge_limit_profile',true); // One authoritative battery profile.
    ['charge_limit_override_manual','charge_limit_recovery_a'].forEach(function(name){show(name,!adaptive)}); // Fixed-only recovery controls have no role in adaptive mode.
    show('charge_limit_min_off_ms',true); // Both modes wait for a verified stop after an overload.
    var pause=fields.charge_limit_min_off_ms;if(enabled.checked&&adaptive&&pause&&!Number(pause.value)&&!pause.dataset.settingDraft)pause.value='30'; // Offer an editable pause only when the owner selects the adaptive profile.
    ['charge_limit_ac_a','charge_limit_dc_a','charge_limit_stage_ms'].forEach(function(name){show(name,adaptive)}); // Only the automatic scheduler reserves full ratings.
    if(form.querySelectorAll)form.querySelectorAll('[data-cell-guidance]').forEach(function(row){row.hidden=!adaptive}); // Keep inactive explanatory text out of the way.
  } // End of visibility update.
  enabled.addEventListener('change',sync);if(profile)profile.addEventListener('change',sync);sync(); // Use the same initial and edited layout.
} // Same binding for Battery and the paired draft.
document.addEventListener('pointerdown',function(event){sidebarPointerActive=!!(event.target.closest&&event.target.closest('.overview-actions'))},true);
document.addEventListener('pointerup',function(){window.setTimeout(function(){sidebarPointerActive=false},0)},true);
document.addEventListener('pointercancel',function(){sidebarPointerActive=false},true);
