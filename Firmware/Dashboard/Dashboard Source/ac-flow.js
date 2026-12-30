function lineValue(value,unit,digits){return historyFinite(value)?number(value,digits??1,unit):'Unavailable'} // Missing AC and battery readings must never look like zero.
function lineLive(){return state&&!stateLoadError&&state.line_charge||{}} // All displays consume the same fresh controller decision.
function acFlowState(){
 var flow=state&&state.ac_flow||{},io=state&&state.local_io||{},ats=state&&state.ats||{},pzem=configuredPzemAc(),pzemReading=pzem&&pzemAcReading(pzem.id);
 var position=String(flow.ats_position||ats.position||'unknown').toLowerCase();if(position==='a')position='inverter';else if(position==='b'||position==='shore')position='line_power';else if(position==='invalid')position='conflict'; // Use the confirmed source for Line Power status.
 var voltageFeedback=(flow.feedback_basis||ats.feedback_basis)==='output_voltage',source=String(flow.supplying_source||ats.confirmed||'unknown').toLowerCase(),output=typeof flow.ats_output_ac_valid==='boolean'?flow.ats_output_ac_valid:ats.output_ac_valid;source=(source==='a'||source==='source-a')?'inverter':(source==='b'||source==='source-b'||source==='shore')?'line_power':source;if(output!==true||(source!=='inverter'&&source!=='line_power'))source=output===false?'neither':'unknown'; // Use the confirmed source for Line Power status.
 var result=Object.assign({source_a_available:io.source_a_known===true&&typeof io.source_a_present==='boolean'?io.source_a_present===true:null,source_b_available:io.source_b_known===true&&typeof io.source_b_present==='boolean'?io.source_b_present===true:null,ats_position:position,ats_phase:ats.phase||'unknown',ats_fault:ats.fault===true,transfer_assist_active:ats.transfer_assist_active===true,generator_running:io.generator_feedback_known===true?io.generator_running===true:null,vehicle_power_available:io.vehicle_power_known===true?io.vehicle_power_available===true:null,ac_meter:pzemReading},flow,{ats_position:position,ats_source:source,ats_output_ac_valid:output,feedback_basis:voltageFeedback?'output_voltage':'position_contacts',ac_meter:flow.ac_meter||pzemReading}); // Unknown source indications must never count as absent. // Merge the input and transfer readings before considering installed equipment.
 if(!configuredLocalType('Generator'))result.generator_running=null; // Ignore unused or stale generator inputs across all transfer views.
 return result; // Keep source availability independent from optional generator feedback.
}
function acFlowStatus(value,on,off){return value===true?on:value===false?off:'Unknown'}
function inverterPowerControlMarkup(quick,onDevicePage){
 var inverter=configuredLocalType('Inverter');if(!inverter)return '';
 var remote=inverterRemoteSnapshot(),mode=remote&&remote.mode,validMode=mode==='maintained'||mode==='pulse_toggle',pair=String(inverter.serial||'').split(','),channelsAssigned=Number(settings.inverter_do)>0||Number(pair[1])>0,settingsReady=inverterRemoteSettingsAvailable(settings)&&Number.isInteger(settings.inverter_remote_feedback_timeout_ms)&&settings.inverter_remote_feedback_timeout_ms>0,pulseReady=mode!=='pulse_toggle'||(remote&&remote.feedback_fresh===true&&settingsReady&&settings.inverter_remote_pulse_ms>0),ready=inverter.enabled!==false&&validMode&&channelsAssigned&&settingsReady&&pulseReady,automatic=remote&&remote.automatic===true,actualOn=remote&&remote.feedback_fresh===true&&typeof remote.ac_present==='boolean'?remote.ac_present:null,disabled=!PREVIEW&&(!ready||!!stateLoadError),requestedOn=remote&&typeof remote.target_on==='boolean'?remote.target_on:mode==='maintained'&&remote&&typeof remote.output_active==='boolean'?remote.output_active:actualOn,acState=stateLoadError?'Unavailable':actualOn===true?'AC on':actualOn===false?'AC off':requestedOn===true?'On requested':requestedOn===false?'Off requested':'Unknown',fault=remote&&remote.feedback_timed_out===true?(remote.reason||'Inverter feedback timed out'):'';
 var feedback='<div class="charger-charge-row '+(actualOn===null?'unavailable':actualOn?'charging':'stopped')+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+escapeHtml(acState)+'</span></div>'; // Show actual AC feedback separately from an unconfirmed requested state.
 var name=inverter.name||inverter.id,owner=remote&&typeof remote.automatic==='boolean'?automatic:null; // Use the configured device name on both surfaces.
 var power=overviewPowerSwitch(name+' power','inverter','power',stateLoadError?null:requestedOn,disabled||owner!==false); // Show demand while Auto owns the inverter and allow manual operation after leaving Auto.
 var ownership=overviewOwnershipSwitch(name,' data-command-target="inverter" data-command-operation="automatic" data-command-value="'+(automatic?'false':'true')+'"',owner,disabled); // Keep the inverter policy separate from the AC source policy.
 var alert=(fault?'<p role="alert">'+escapeHtml(fault)+'</p>':''); // Show the same equipment fault on both pages.
 if(quick)return quickControlTile(name,feedback,power,alert,false,ownership,inverter.icon||'inverter',onDevicePage?'':inverter.id); // Share both labelled switches with the inverter detail view.
 return '<div class="ac-transfer-control inverter-power-control"><div><h3 class="rail-title">'+escapeHtml(name)+'</h3>'+feedback+'</div><div class="inverter-switches">'+power+ownership+'</div>'+alert+'</div>'; // Keep measured AC distinct from the power request in the detail sheet.
}
function acFlowMapNode(id,icon,label,status,selected,attributes){var data=(attributes||[]).map(function(attribute){return ' '+attribute[0]+'="'+escapeHtml(attribute[1])+'"'}).join(''),colour=mapEquipmentColour(id,icon,true);return '<button type="button" class="map-device ac-flow-map-device '+(selected?'selected':'')+'" style="--device-color:'+colour+'" data-flow-id="'+escapeHtml(id||'ac-node')+'"'+(id?' data-device="'+escapeHtml(id)+'" title="'+escapeHtml(deviceHoverText(id))+'"':' data-transfer-details')+data+' aria-label="Open '+escapeHtml(label)+'"><span class="object">'+glyph(icon)+'</span><strong>'+escapeHtml(label)+'</strong><em>'+escapeHtml(status)+'</em></button>'}
function noAcSources(f){ // Share one loss-of-supply cue across the map and both sets of controls.
 return !stateLoadError&&f.source_a_available===false&&f.source_b_available===false; // No source is different from choosing Off or losing telemetry.
} // Both input readings must explicitly indicate absence.
function acPowerFlowExtension(){
  var pzem=configuredPzemAc(),inverterDevice=configuredLocalType('Inverter'),generatorDevice=configuredLocalType('Generator'),hasAcRole=!!(inverterDevice||configuredLocalType('AC Charger')||generatorDevice||pzem);if(!settings||!hasAcRole)return '';
  var f=acFlowState(),position=String(f.ats_source||'unknown').toLowerCase(),phase=String(f.ats_phase||'unknown').replace(/-/g,' '),positionLabel=position==='inverter'?'Inverter':position==='line_power'?externalSupplyLabel(f):position==='neither'?'Camper AC off':position==='conflict'?'Feedback conflict':'Source unknown',acMeter=f.ac_meter&&f.ac_meter.fresh===true&&historyFinite(f.ac_meter.power_w)?f.ac_meter:null,loadStatus=acMeter?number(acMeter.power_w,0,acMeter.source==='inverter_shunt'?' W input':' W measured'):'Measurement unavailable',sourceBStatus=acFlowStatus(f.source_b_available,'Available','Unavailable'),generatorStatus=acFlowStatus(f.generator_running,'Running','Stopped'),inverterStatus=acFlowStatus(f.source_a_available,'AC present','AC unavailable'),routeActive=f.ats_output_ac_valid===true&&((position==='inverter'&&f.source_a_available===true)||(position==='line_power'&&(f.source_b_available===true||f.generator_running===true))); // Use the confirmed source for Line Power status.
  var sourceBNodes=''; // The installed inverter stays on the DC diagram even when AC feedback is unavailable.
  if(f.source_b_available!==null&&f.source_b_available!==undefined)sourceBNodes+=acFlowMapNode('','line_power','Line Power',sourceBStatus,position==='line_power'&&f.generator_running!==true,[['data-ac-kind','line_power']]); // Use the confirmed source for Line Power status.
  if(generatorDevice&&deviceVisible(generatorDevice.id)&&f.generator_running!==null&&f.generator_running!==undefined)sourceBNodes+=acFlowMapNode(generatorDevice.id,'generator',generatorDevice.name||'Generator',generatorStatus,position==='line_power'&&f.generator_running===true,[['data-ac-kind','generator']]); // Use the confirmed source for Line Power status.
  var missing=noAcSources(f); // Keep actual transfer faults separate from ordinary loss of AC.
  if(missing&&f.ats_output_ac_valid!==true)positionLabel='No AC source'; // Avoid contradicting an independently live output.
  var loadNode=acFlowMapNode(pzem?pzem.id:'','loads','AC loads',loadStatus,routeActive,[['data-ac-kind','load'],['data-no-ac',String(missing)]]); // Mark the loads icon without discarding its meter reading.
  var switchNode='<button type="button" class="junction ac-flow-switch '+(f.ats_fault===true?'fault ':'')+(position!=='unknown'?'selected':'')+'" data-no-ac="'+missing+'" data-flow-id="ats" data-transfer-details aria-label="Open AC transfer switch status"><span class="junction-mark">'+glyph('transfer')+'</span><span>Transfer</span><em>'+escapeHtml(positionLabel)+'</em></button>'; // Mark the transfer symbol without claiming a transfer fault.
  return '<section class="ac-flow-extension" id="acFlowExtension" aria-label="AC power"><h3 class="circuit-heading">AC power</h3><div class="ac-source-group ac-source-b"><div class="ac-source-nodes">'+sourceBNodes+'</div></div>'+switchNode+'<div class="sinkbank">'+loadNode+'</div></section>';
}
function externalSupplyLabel(f){ // A generator is a confirmed supply, never a placeholder for missing feedback.
 return f.generator_running===true&&configuredLocalType('Generator')?'Generator':'Line Power'; // Keep the same name on the map, in Controls and in Quick controls.
}
function acSupplyLabel(f){
 return f.ats_source==='inverter'?'Inverter':f.ats_source==='line_power'?externalSupplyLabel(f):f.ats_output_ac_valid===false?'AC off':f.ats_fault===true?'Source not confirmed':state&&state.inverter_remote&&state.inverter_remote.automatic!==true&&state.inverter_remote.target_on===true?'Inverter requested':'Checking AC source'; // Use the confirmed source for Line Power status.
}
function dualTransferInstalled(){ // Both the snapshot and the I/O view carry the selected hardware.
 return !!(state&&((state.ats||{}).hardware==='Dual contactor'||(state.local_io||{}).transfer_design==='Dual contactor')); // Use the existing switch only for the legacy design.
} // One hardware decision serves the controls and command preview.
function transferSelectionName(value){ // Keep switch captions consistent with source feedback.
 return value==='source-a'?'Inverter':value==='source-b'?'Line Power':value==='auto'?'Auto':value==='off'?'Off':'Unknown'; // Never label missing state as Auto.
} // Selection is independent of load voltage.
function transferControlState(f){ // Share selection, status and availability between initial paint and fast samples.
 var a=state.ats||{},fault=a.fault===true||f.ats_fault===true||f.ats_position==='conflict'||a.phase==='fault'; // A conflicting position takes precedence over the previous display.
 var busy=!!(stateLoadError||controlCommandPending),locked=a.commissioned!==true||a.phase==='locked'; // Read the existing firmware permissions without adding a second approval.
 var active=f.ats_output_ac_valid===true,known=typeof f.ats_output_ac_valid==='boolean'&&!stateLoadError; // Only an actual output sample can label power.
 var supply=!known?'Output unknown':!active?'AC off':fault?'Source unknown':f.ats_source==='inverter'?'Inverter':f.ats_source==='line_power'?externalSupplyLabel(f):'AC on · source unknown'; // Keep delivery separate from the selected button.
 var phase=fault?'Transfer fault':locked?'Transfer unavailable':({opening:'Opening',qualifying:'Checking source','both-open':'Both released',closing:'Closing'})[a.phase]; // Keep the actual phase visible during a change.
 if(!fault&&!locked){ // Only display progress while the transfer sequencer can act.
   if(a.inverter_start_timeout===true)phase='Inverter start timed out'; // Separate a missing AC indication from an ongoing start.
   else if(a.inverter_starting===true)phase='Starting inverter'; // Keep one plain status through startup and AC qualification.
 } // Keep the actual supply visible throughout startup.
 if(noAcSources(f)&&!active)supply='No AC source'; // Show source loss without obscuring a transfer fault or setup hold.
 var resetId=a.fault===true&&a.phase==='fault'&&typeof a.transfer_reset_id==='string'?a.transfer_reset_id:''; // Older releases cannot acknowledge a transfer fault.
 var reset=resetId&&a.transfer_reset_ready===true&&!stateLoadError?resetId:''; // The command handler independently rechecks release.
 if(fault&&a.reason)phase=a.reason; // Show the actual cause instead of assuming a missed pickup.
 var resetReason=resetId&&!reset&&!stateLoadError&&a.transfer_reset_reason?a.transfer_reset_reason:''; // Keep the recovery action separate from the source choices.
  var trip=lineLive(); // The controller owns both the reading and contactor result.
  if(fault&&trip.overload){ // Ordinary load shedding never displays a reset.
    phase='Line Power overload'+(historyFinite(trip.trip_a)?' \u00b7 '+lineValue(trip.trip_a,' A')+' / '+lineValue(trip.trip_limit_a,' A',0):''); // Keep the trip measurement after the meter loses power.
    var contact=trip.release==='open'?'Contactor open':trip.release==='failed'?'Open not confirmed':'Opening contactor'; // Never report a command as feedback.
    resetReason=contact+(resetReason?' \u00b7 '+resetReason:''); // Explain when the existing reset is unavailable.
  } // End overload feedback.
 var status=stateLoadError?'Status unavailable':phase?phase+' · '+supply:supply; // Report both the controller phase and measured supply.
 function disabled(value){ // Recheck the same choice after a source changes.
   var unavailable=value==='source-b'&&f.source_b_available!==true||value==='source-a'&&!configuredLocalType('Inverter'); // A source can be selected independently of what is currently feeding the camper.
   return busy||(value!=='off'&&(locked||fault||unavailable)); // A stop cannot request a new source.
 } // A failed sample never changes the selected source.
 var automatic=stateLoadError||!['auto','source-a','source-b','off'].includes(a.requested)?null:a.requested==='auto'; // A missing command cannot establish manual mode.
 var manual=null; // Never select an unconfirmed source when leaving automatic service.
 if(a.phase==='confirmed'&&active&&!fault&&!locked){ // Retain only the supply confirmed at the output.
   if(a.contact_a===true&&a.contact_b===false&&f.ats_source==='inverter'&&f.source_a_available===true)manual='source-a'; // Keep inverter power on manual.
   if(a.contact_b===true&&a.contact_a===false&&f.ats_source==='line_power'&&f.source_b_available===true)manual='source-b'; // Keep Line Power on manual.
 }else if(a.off_supported===true&&a.phase==='open'&&a.contact_a===false&&a.contact_b===false&&known&&!active)manual='off'; // Both contacts and the output must agree before choosing Off.
 var next=automatic?manual:'auto'; // This switch changes only the transfer source request.
 var supplying=known&&active&&manual!=='off'?manual:null; // Require confirmed contact position and AC output for the green switch in either mode.
 var canStop=a.off_supported===true; // Older paired firmware cannot be sent an unsupported Off command.
 function sourceSwitch(value){ // Use the same feedback and next command for first paint and fast updates.
   var selected=supplying===value,nextValue=selected?'off':value; // Turning off the active supply opens the transfer without starting the other source.
   var readOnly=automatic!==false||disabled(nextValue)||(selected&&!canStop); // Auto owns selection until the operator switches it off.
   return {checked:selected,disabled:readOnly,value:nextValue}; // Do not treat a start request or relay command as confirmed AC.
 } // End manual source state.
 var cancel=canStop&&!stateLoadError&&(fault||automatic===false&&a.requested!=='off'&&a.requested!==supplying); // Keep a stop available when neither source switch can yet cancel a pending transfer.
 return {status:status,reset:reset,resetVisible:!!resetId,resetReason:resetReason,request:stateLoadError?null:a.requested,supplying:supplying,disabled:disabled,automatic:automatic,next:next,autoDisabled:automatic===null||!next||disabled(next),sourceSwitch:sourceSwitch,cancel:cancel}; // All surfaces use the same command and readback rules.
} // This function never writes to equipment.
function dualTransferControl(quick,f){ // Offer each source directly, even when camper AC is off.
 var view=transferControlState(f); // Build once from the same reading as the feedback label.
 var feedback='<span role="status" data-transfer-status>'+escapeHtml(view.status)+'</span>'; // Update only this text when feedback changes.
 function sourceRow(value){ // Keep the manual sources in the same order everywhere.
   var item=view.sourceSwitch(value),label=transferSelectionName(value); // Label the physical source, even when its next command is Off.
   var attrs=' data-transfer-source="'+value+'" data-command-target="ats" data-command-operation="source" data-command-value="'+item.value+'"'; // Refresh the action independently from the stable switch identity.
   return quickSwitchRow(label,label+' for Camper AC Loads',item.checked,attrs,item.disabled); // Use the common green switch and full keyboard target.
 } // Each source follows measured supply and keeps its own command.
 var toggle=overviewOwnershipSwitch('Camper AC Loads',' data-transfer-auto data-command-target="ats" data-command-operation="source" data-command-value="'+(view.next||'')+'"',view.automatic,view.autoDisabled); // Reuse the equipment Auto switch and the normal protected command.
 var recovery='<div class="transfer-recovery" data-transfer-recovery'+(view.resetVisible?'':' hidden')+'><span data-transfer-issue>'+escapeHtml(view.resetReason)+'</span>'; // Explain continuing conditions without replacing Off.
 recovery+='<button type="button" data-command-target="ats" data-command-operation="reset_transfer" data-command-value="'+escapeHtml(view.reset)+'"'+(!view.reset||view.disabled('off')?' disabled':'')+'>Reset transfer</button></div>'; // One deliberate action cannot start either source.
 var cancel=!(state.ats&&state.ats.off_supported===true)?'':'<button type="button" class="transfer-cancel" data-transfer-cancel data-command-target="ats" data-command-operation="source" data-command-value="off"'+(view.cancel?'':' hidden')+(!view.cancel||view.disabled('off')?' disabled':'')+'>Cancel transfer</button>'; // A momentary cancellation remains accessible during startup or a fault.
 var controls='<div class="transfer-actions" role="group" aria-label="Camper AC supply">'+sourceRow('source-b')+toggle+sourceRow('source-a')+'</div>'+cancel+recovery; // Keep rare fault actions outside the three aligned switches.
 if(quick)return quickControlTile('Camper AC Loads',feedback,controls,'',false,'','transfer','','transfer-selection'+(noAcSources(f)?' no-ac':'')); // Preserve the surrounding control tile geometry.
 return '<div class="ac-transfer-control"><div><h3 class="rail-title">AC source</h3>'+feedback+controls+'</div></div>'; // Full panel uses the same choices.
} // Dual contactors do not share the legacy inverter toggle.
function acTransferControlMarkup(quick){ // Select the interface for the configured hardware.
 var f=acFlowState(),status=acSupplyLabel(f); // Read one set of AC measurements for this render.
 if(dualTransferInstalled())return dualTransferControl(quick,f); // Present all supported source requests on the dual installation.
 var inverter=f.ats_output_ac_valid===false?false:f.ats_source==='inverter'?true:f.ats_source==='line_power'?false:null; // An unknown supply must never look like line power.
 var other=f.source_b_available===true,blocked=!configuredLocalType('Inverter')||f.ats_position==='conflict'||(inverter===true&&!other); // Do not switch away from a running inverter into absent line power.
 var held=state&&state.ats&&state.ats.commissioned===false; // A commissioning hold blocks source requests.
 blocked=blocked||held; // The controller independently enforces this permission.
 var controls=quickCommandRow('Inverter','Use inverter for Camper AC Loads',inverter,'ats','source',inverter?'source-b':'source-a',blocked,'On selects inverter power. Off selects Line Power.',true); // Send one existing source command, never a relay pulse.
 var feedback='<div class="charger-charge-row '+(f.ats_output_ac_valid===true?'charging':f.ats_output_ac_valid===false?'stopped':'unavailable')+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+(f.ats_output_ac_valid===true?'On · '+escapeHtml(status):f.ats_output_ac_valid===false?'Off':'Output unknown')+'</span></div>'; // Pair the measured state with its text and status mark.
 controls=labelledSwitch('Line Power','Inverter',f.ats_output_ac_valid===true?inverter:null,controls); // Only a verified supply gets a selected label.
 if(noAcSources(f)&&f.ats_output_ac_valid!==true)feedback='<small>No AC source</small>'; // Reuse the same description on legacy hardware.
 else if(held)feedback='<small>Transfer pending setup</small>'; // Keep setup distinct from losing the source.
 else if(inverter===true&&!other)feedback+='<small>Line Power unavailable</small>'; // Explain why a live load cannot transfer.
 if(quick){ // Use identical AC switch markup in both equipment lists.
   return quickControlTile('Camper AC Loads',feedback,controls,'',false,'','transfer','',noAcSources(f)?'no-ac':''); // One switch chooses the supply without claiming to disconnect the load.
 }
 return '<div class="ac-transfer-control"><div><h3 class="rail-title">AC source</h3>'+feedback+controls+'</div></div>'; // Keep the existing full Controls layout and bindings.
}
function acPowerControlPanel(){var content=acTransferControlMarkup()+inverterPowerControlMarkup();return content?'<section class="ac-power-control"><div class="kicker">AC power control</div>'+content+'</section>':'';}
function camperDcLoadsControl(quick,onDevicePage){
 var io=state&&state.local_io||{},channel=Number(io.camper_dc_do||settings.camper_dc_do),sample=(io.outputs||[]).find(function(item){return item.channel===channel})||{},flow=state&&state.ac_flow||{},mode=io.camper_dc_mode||'auto',flowKnown=flow.camper_dc_master_known===true&&typeof flow.camper_dc_master_enabled==='boolean',latchKnown=sample.latch_known===true&&typeof sample.latch_high==='boolean'&&typeof settings.camper_dc_active_high==='boolean',known=flowKnown||latchKnown,enabled=flowKnown?flow.camper_dc_master_enabled:(latchKnown?sample.latch_high===settings.camper_dc_active_high:null),status=stateLoadError||!known?'Output unavailable':enabled?'Output on':'Output off';
 var feedback='<div class="charger-charge-row '+(stateLoadError||!known?'unavailable':enabled?'charging':'stopped')+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+escapeHtml(status)+'</span></div>'; // Pair the measured state with its text and status mark.
 var manual=overviewPowerSwitch('Camper DC loads power','camper_dc_loads','mode',known&&!stateLoadError?enabled:null,!channel||mode==='auto'); // Drive the next request from the actual output.
 var ownership=overviewOwnershipSwitch('Camper DC Loads',' data-command-target="camper_dc_loads" data-command-operation="automatic" data-command-value="'+(mode==='auto'?'false':'true')+'"',['auto','on','off','manual','manual-on','manual-off'].includes(io.camper_dc_mode)?mode==='auto':null,!channel||(!known&&mode==='auto')); // A known output can transition smoothly to manual.
 var controls=overviewActionGroup('Camper DC Loads',[manual,ownership]); // Keep the same ordered pair in each layout.
 if(quick)return quickControlTile('Camper DC Loads',feedback,manual,'',false,ownership,'loads',onDevicePage?'':'loads'); // Reuse the same output and ownership controls.
 return '<section class="ac-power-control overview-camper-dc"><div><h3 class="rail-title">Camper DC Loads</h3>'+feedback+'</div>'+controls+'</section>'; // Keep the existing full Controls layout and bindings.
}
function commandDeck(){
  var actions=[configuredBattery()?batteryModeControl(true):'',camperDcLoadsControl(true),acTransferControlMarkup(true),overviewGeneratorControl(true),batteryControlCard(true)].filter(Boolean); // Camper AC Loads owns source selection here. Controls keeps the separate inverter remote.
  var quick='<section class="overview-quick" id="overviewQuick" aria-label="Quick controls"><div class="obs-quick-heading"><h2>Quick controls</h2>'+((state&&state.local_io&&(state.local_io.outputs||[]).length)?'<button type="button" class="obs-relay-jump" data-open-relay-overrides>Relay overrides ›</button>':'')+'</div><div class="quick-equipment">'+actions.join('')+'</div></section>'; // Keep one visible group per piece of equipment without submenu navigation.
  var policy=state&&state.solar_automation||{},mode=stateLoadError?'':policy.mode||settings.mode; // Reflect the applied mode without changing a control.
  var modeLink='<button type="button" class="heading-shortcut flow-mode" data-control-section="equipment">'+(mode==='active'?'Active camping':mode==='storage'?'Storage':'Operating mode')+' ›</button>'; // Open Equipment even if the last visit was to Relays.
  var links='<div class="flow-accessories"><button class="system-link" data-device="system" type="button"><span class="controller-icon">'+glyph("system")+'</span><span>Controller</span></button><button class="system-link phone-link" type="button" data-phone-open hidden><span class="controller-icon" aria-hidden="true">'+glyph("phone")+'</span><span>iPhone <b data-phone-brief></b></span></button><a class="quick-jump" href="#overviewQuick">Quick controls ›</a></div>'; // Keep the phone conditional on actual tether data.
  var map='<div class="power-flow-stack">'+flowTotals()+'<div class="busboard" id="busboard"><canvas class="energy-canvas" aria-hidden="true" id="energyCanvas"></canvas><div class="scene">'+powerNodes()+'</div></div></div>'; // Keep the conductor origin on the rendered diagram.
  return '<section class="commanddeck">'+sectionTitle('','Power flow','',modeLink)+'<div class="commandgrid"><div class="flow-home">'+map+links+'</div>'+quick+'</div><div class="overview-summary">'+overviewNow()+ledger()+'</div></section>'; // Lead with the live map, retaining every daily drill-down.
}
function balanceSetpointRows(){ // Show Solstice's saved policy alongside the battery's measured balance status.
  var config=settings||{},start=config.balance_start_mv,clear=config.balance_clear_mv,delay=config.balance_delay_s; // Read the actual applied thresholds and delay.
  if(!Number.isInteger(start)||!Number.isInteger(clear)||!Number.isInteger(delay)||validateBalanceSettings(config))return row('Solstice balance settings','Unavailable'); // Wait for validated settings before displaying a threshold.
  return row('Request balance charge',start+' mV for '+delay+' s')+row('Complete at 100% charge',clear+' mV or less for '+delay+' s'); // The full-charge condition belongs only to completion.
}
function batteryCurrentMagnitude(b){return b&&b.fresh===true&&b.current_a!=null&&Number.isFinite(Number(b.current_a))?Math.abs(Number(b.current_a)):null}
function batteryCurrentDirection(b){var value=batteryCurrentMagnitude(b);return value===null?"Unavailable":Number(b.current_a)>0?"Charging":Number(b.current_a)<0?"Discharging":"No current detected"}
function batteryCurrentText(b){var value=batteryCurrentMagnitude(b);return value===null?"Unavailable":batteryCurrentDirection(b)+" "+number(value,1," A")}
