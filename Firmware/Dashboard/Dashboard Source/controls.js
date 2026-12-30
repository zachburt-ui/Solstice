function solarControllerChargeState(c){ // Keep observed charger permission separate from the saved operator preference.
 if(!c||c.fresh!==true)return null; // Expired samples cannot confirm a stop.
 if(c.charge_stop_observed===true&&String(c.stage||'').toLowerCase()==='disconnected')return false; // Two measured idle readings establish a monitored stop.
 if(String(c.kind||c.type).toLowerCase()==='prostar40'&&Object.prototype.hasOwnProperty.call(c,'charge_disconnect_coil')){ // This model can report a clear coil while its state remains disconnected.
  if(c.charge_disconnect_coil===true)return false; // A set disconnect bit is an explicit stop.
  if(c.charge_disconnect_coil!==false||String(c.stage||'').toLowerCase()==='disconnected')return null; // A clear command bit alone cannot prove charging permission.
  return typeof c.charging_enabled==='boolean'?c.charging_enabled:null; // Let the current controller sample establish the operating state.
 } // Other devices supply their own permission.
 return typeof c.charging_enabled==='boolean'?c.charging_enabled:null; // Read the normal device permission where available.
} // End measured charger state.
function chargerEnableLabel(value){ // A measured permission or output has three possible states.
 return value===true?'Enabled':value===false?'Disabled':'Unconfirmed'; // Unknown feedback must never imply a verified stop.
} // End shared charger wording.
function chargerEnableMark(value){ // Use the same label and indicator on each source in the flow and on the Solar page.
 var tone=value===true?'on':value===false?'off':'unknown'; // Output watts do not set this indicator.
 return '<em class="charger-enable" data-enable="'+tone+'"><i aria-hidden="true"></i>'+chargerEnableLabel(value)+'</em>'; // Keep the state readable without colour.
} // End shared charger indicator.
function solarStageSummary(c){ // Preserve faults, operator requests, night and regulatory stages alongside the enable state.
 var status=chargerOperatingStatus(c),permission=solarControllerChargeState(c); // Read the confirmed state and the operating stage independently.
 if(!c||!c.fresh||chargerFault(c)||c.manual_stop_requested)return status; // Never suppress actionable information.
 if(status==='Online \u00b7 Off')return permission===true?'Idle':permission===false?'':'Off'; // A SmartSolar waiting for light can report Off while enabled.
 return status.replace(/^Online \u00b7 /,''); // A current stage already establishes communication.
} // End stage wording.
function solarChargingChoice(c){ // The Allow charging switch releases or applies the operator hold.
 if(!c||!c.fresh)return null; // Do not invent a choice for missing equipment.
 return typeof c.manual_stop_requested==='boolean'?!c.manual_stop_requested:solarControllerChargeState(c); // Automatic pauses do not change the saved choice.
} // End operator preference.
function solarDisplayWatts(c){ // Apply the ProStar display threshold once for all live views.
  if(!c||!historyFinite(c.charge_power_w))return null; // Preserve an unavailable reading.
  var watts=Number(c.charge_power_w); // Leave the source sample available for diagnostics and accounting.
  return String(c.kind||c.type).toLowerCase()==='prostar40'&&watts>=0&&watts<0.1?0:watts; // Suppress only the flickering fraction below one tenth of a watt.
} // End live solar display conversion.
function solarIdleStage(c){return ['off','disconnected','night','checking sunlight'].includes(String(c&&c.stage||'').toLowerCase())} // A non-producing stage keeps the line and charging dot still.
function chargerOperatingStatus(c){ // Describe actual operation independently of what the owner allows.
 if(!c||!c.fresh)return c?sourceStatus(c):'Unavailable'; // Telemetry must be current.
 var fault=chargerFault(c);if(fault)return 'Online · '+fault; // Keep equipment faults visible during a stop.
 var stage=String(c.stage||'').toLowerCase(),allowed=solarControllerChargeState(c); // Evaluate the observed stage before interpreting a command.
 if(c.manual_stop_requested===true){ // A saved stop alone does not establish zero output.
  if(Number(c.charge_power_w)>=0.5||Number(c.charge_current_a)>0.05)return 'Off requested · Still charging'; // Show actual delivery even if the charger reports stopped.
  if(allowed!==false)return stage==='disconnected'?'Disconnected \u00b7 Checking output':'Off requested \u00b7 Checking output'; // Keep the saved switch Off while the first matched readings arrive.
 } // Normal charging stages follow below.
 if(stage==='disconnected')return allowed===false?'Online · Off':'Online · Charging disconnected'; // Name a verified stop consistently and retain the uncertain state when feedback is missing.
 if(stage==='night'||stage==='checking sunlight')return 'Online · '+(stage==='night'?'Night':'Checking sunlight'); // Preserve the difference between no light and a stop.
 return c.stage&&c.stage!=='Unknown'?'Online · '+c.stage:'Online'; // Show a real stage whenever available.
} // End charger operating status.
function solarControllerControlAvailable(c){return !!(c&&c.enabled!==false&&c.fresh===true&&c.control_online===true)} // Require a live control path.
function solarControllerControlReason(c){ // Describe the operator action on both surfaces.
 if(!c||c.enabled===false)return 'Control unavailable for this device'; // Disabled devices have no control path.
 if(!c.fresh)return 'Control unavailable while offline'; // Reject stale actions.
 if(!solarControllerControlAvailable(c))return 'Monitoring only'; // A read path alone cannot control a charger.
 if(solarChargingChoice(c)===null)return 'Waiting for charging permission'; // Wait until a real choice is available.
 return c.manual_stop_requested===true?'Allow automatic charging':'Pause charging'; // Releasing a hold never forces a start.
} // End control description.
function solarControllerCommandButtons(c,primary){ // Share the switch and command target between both locations.
 var allowed=solarChargingChoice(c),unavailable=!solarControllerControlAvailable(c)||allowed===null; // A missing choice must not become an On command.
 return quickSwitchRow('Allow charging',(c.name||c.id)+' allow charging',allowed,' data-solar-controller="'+escapeHtml(c.id)+'" data-solar-value="'+(allowed?'false':'true')+'"',unavailable,solarControllerControlReason(c),!!primary); // Bind only this registered device.
} // End charger switch.
function solarControllerControlCards(){ // Build a control card for every enabled charger.
 var cards=installedSolarControllers().map(function(c){ // Preserve equipment order.
  var chargeState=solarControllerChargeState(c),status=solarStageSummary(c); // Keep live activity independent of operator intent.
  var watts=c.fresh&&historyFinite(c.charge_power_w)?flowWattsText(solarDisplayWatts(c)):''; // Keep a measured zero visible.
  var pending=c.fresh&&c.manual_stop_requested&&(chargeState!==false||Number(c.charge_power_w)>=0.5||Number(c.charge_current_a)>0.05); // Surface any conflicting output.
  var tone=chargerFault(c)?'control-fault':!c.fresh||pending||status==='Unavailable'?'unavailable':chargeState===true?'charging':chargeState===false?'stopped':'unavailable'; // The dot describes the enable state while watts show delivery.
  var feedback='<div class="charger-charge-row '+tone+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+escapeHtml(c.fresh&&!chargerFault(c)&&!pending?chargerEnableLabel(chargeState)+(status?' \u00b7 '+status:''):status)+'</span>'+(watts?'<small class="solar-measured">'+escapeHtml(watts)+'</small>':'')+'</div>'; // Keep the state and watts together.
  return quickControlTile(c.name||c.id,feedback,solarControllerCommandButtons(c,false),'',false,'','solar',c.id,'solar-controller-command'); // Use the same permission action as the device page.
 }).join(''); // Omit absent equipment.
 return cards?'<section class="solar-bank"><div class="equipment-labels"><h2>Solar chargers</h2><span>Allow</span></div>'+cards+'</section>':''; // Reuse the standard control grid.
} // End charger cards.
function localSettingEnabled(key){var value=settings&&settings[key];return value===true||value===1||value==='1'||value==='true'}
function ioRoleNames(map){ // Name the actual installation while preserving the older transfer switch.
 var dual=map.transfer_design==='Dual contactor'; // A dual layout senses two separate contactors.
 return { // Use the same terms on the wiring form and the live terminal list.
  source_a_di:dual?'Inverter AC':'Source A AC Present',source_b_di:dual?'Line Power':'Source B AC Present', // Identify each supply before the switch.
  camper_ac_di:dual?'Camper AC output':'Camper AC Output Present', // Keep delivered AC separate from either supply.
  ats_position_a_di:dual?'Inverter contactor':map.ats_output_feedback?'ATS A Contact':'ATS Position A', // Match the configured feedback type.
  ats_position_b_di:dual?'Line Power contactor':map.ats_output_feedback?'ATS B Contact':'ATS Position B', // Use the source name at both ends of the circuit.
  vehicle_power_di:dual?'Vehicle power':'Vehicle Power Available',generator_feedback_di:dual?'Generator running':'Generator Feedback', // An assigned input does not imply a start relay.
  spare_di1:'Spare',spare_di2:'Spare', // Retain explicit spare assignments on older installations.
  inverter_do:dual?'Inverter remote':'Inverter Remote',ats_transfer_assist_do:'B→A Transfer Assist', // Only the legacy design uses assist.
  inverter_contactor_do:'Inverter contactor',line_power_contactor_do:'Line Power contactor', // Keep the contactors distinct from the inverter remote.
  ac_charger_do:dual?'AC charger SSR':'AC Charger SSR Enable',camper_dc_do:dual?'Camper DC loads':'Camper DC Loads', // Identify the load switched by the output.
  fan_do:dual?'Cabinet fan':'Cabinet Fan',renogy_do:dual?'Renogy enable':'Renogy Enable', // Keep legacy equipment labels intact.
  generator_do:dual?'Generator start':'Generator Start',furnace_do:'Furnace',spare_do:'Spare' // A zero assignment is never a physical channel.
 }; // End of shared names.
} // End of wiring vocabulary.
function canonicalLocalRole(bank,channel,io){ // Resolve a channel using the same record that supplied its readings.
 var live=io||(state&&state.local_io)||{},saved=settings||{}; // Cold startup can have hardware readings before Settings.
 var map=live.assignments_valid!==undefined||live.transfer_design?live:saved; // A fresh zero must win over an older assignment.
 if(map.assignments_valid===false)return {name:'Check wiring map',builtIn:'invalid',key:''}; // Do not interpret conflicting channels.
 var roles=bank==='inputs'?{source_a_di:'source-a',source_b_di:'source-b',camper_ac_di:'camper-ac',ats_position_a_di:'ats-position-a',ats_position_b_di:'ats-position-b',vehicle_power_di:'vehicle-power',generator_feedback_di:'generator-feedback',spare_di1:'spare-input',spare_di2:'spare-input'}: // Use physical roles independently of their channel numbers.
  {inverter_contactor_do:'inverter-contactor',line_power_contactor_do:'line-power-contactor',inverter_do:'inverter-remote',ats_transfer_assist_do:'ats-transfer-assist',ac_charger_do:'ac-charger-enable',camper_dc_do:'camper-dc',fan_do:'fan',renogy_do:'renogy-enable',generator_do:'generator',furnace_do:'furnace',spare_do:'spare-output'}; // Match each output role once.
 for(var key in roles){ // Only configured channels can receive names.
  if(key==='ats_transfer_assist_do'&&map.transfer_design==='Dual contactor')continue; // The removed assist cannot reappear.
  var assigned=key.startsWith('spare_di')&&map[key]==null?saved[key]:map[key]; // The fast endpoint omits optional spare labels.
  if(channel>0&&Number(assigned)===channel)return {name:ioRoleNames(map)[key],builtIn:roles[key],key:key}; // Keep the exact assignment for detail views.
 } // No role was assigned to this terminal.
 return null; // Keep unused channels visible without guessing a load.
} // End channel lookup.
function localChannelRole(bank,channel,io){return canonicalLocalRole(bank,channel,io)} // Reuse one mapping across Controls.
function relayDisplayName(channel,role){ // Show the assignment even after the owner names or rewires a row.
  var name=role&&role.name||'Unassigned',alias=String((settings||{})['ro'+channel+'_name']||'').trim(); // An alias never replaces the wiring map.
  return alias&&alias!==name?name+' · '+alias:name; // Match the name on Terminals without printing it twice.
} // Use the same label on first paint and on later updates.
function relayControlState(channel,mode,sample){ // Follow the live wiring map and a single temporary command for each output.
  var io=state&&state.local_io||{},role=localChannelRole('outputs',channel,io),kind=role&&role.builtIn,held=sample&&sample.temporary; // Never derive a role from a default channel.
  var activeHigh=sample&&typeof sample.active_high==='boolean'?sample.active_high:true; // Each channel reports its configured electrical polarity.
  var pin=sample&&sample.pin_known===true&&typeof sample.pin_high==='boolean'?sample.pin_high:null; // Keep the sampled electrical pin level separate from relay state.
  var mismatch=pin!==null&&sample.latch_known===true&&typeof sample.latch_high==='boolean'&&sample.latch_high!==pin; // Conflicting readings are unknown.
  var selection=held==='on'||held==='off'?held:mode; // The session request overrides the sampled channel mode.
  if(!['auto','on','off'].includes(selection))selection='auto'; // Missing mode data must leave the row in its reported owner state.
  var automatic=selection==='auto'; // Keep the Auto switch state independent of physical relay feedback.
  var on=mismatch||pin===null?null:pin===activeHigh,disabled=false,reason=''; // Translate physical pin feedback into logical relay On or Off.
  var equipment='',contactRow=kind==='inverter-contactor'||kind==='line-power-contactor'; // Separate equipment feedback from the physical relay.
  if(kind==='inverter-contactor'||kind==='line-power-contactor'){ // Use the shared supply and the two independent position readings.
    var view=transferControlState(acFlowState()),source=kind==='inverter-contactor'?'source-a':'source-b'; // Both rows have the same Auto action.
    var contact=(state.ats||{})[source==='source-a'?'contact_a':'contact_b']; // The position switch measures the contactor independently of its relay driver.
    var camper=io.camper_ac_known===false?null:typeof io.camper_ac_present==='boolean'?io.camper_ac_present:(state.ats||{}).output_ac_valid; // Use the load-side observation, including a confirmed absence.
    equipment=contact===true?(on===false?'Contactor still closed':'Contactor closed'):contact===false?'Contactor open':'Contact unknown'; // The coil and auxiliary contact can differ.
    equipment+=' · '+(camper===true?'Camper AC on':camper===false?'Camper AC off':'Camper AC unknown'); // Keep voltage separate from contact position.
    if(automatic&&((state.ats||{}).fault||!on||contact!==true||camper!==true))reason=view.status; // Automatic transfer status never blocks the output switch.
  }else if(kind==='ac-charger-enable'){ // One authoritative reason covers capacity, warm-up and battery limitations.
    var charge=automatic?lineLive():null;reason=automatic&&pin!==true?acChargerWait(charge):''; // Charger limits explain Auto only and do not govern a relay selection.
    if(automatic&&!reason&&charge&&charge.commanded===true&&pin!==true)reason='Checking charger output'; // Keep automatic command and output evidence separate.
  }else if(kind==='furnace'||kind==='fan'){ // Explain the assigned sensor independently of the output selection.
    var inside=kind==='furnace',sensor=climateLocation(inside?'Cabin':'Cabinet'),name=inside?'Inside sensor':'Cabinet sensor'; // Resolve by equipment role, never by fixed channel.
    if(!availableDeviceRegistry())equipment='Checking sensors'; // Wait for the live registry during startup.
    else if(!sensor)equipment=name+' not configured'; // Distinguish missing configuration from an unanswered request.
    else if(!environmentSample(sensor).fresh)equipment=name+' unavailable'; // A stale reading cannot establish temperature.
    else if(inside&&automatic&&on===false&&cabinThermostatState().mode==='off')equipment='Thermostat off'; // Do not suggest a fault for a normal Off selection.
  }else if(kind==='renogy-enable'&&automatic&&pin===true&&io.vehicle_power_available===false)reason='No vehicle power'; // Automatic status never gates the row switch.
  else if(kind==='inverter-remote'){ // Keep inverter AC feedback separate from the direct relay level.
    var remote=inverterRemoteSnapshot(); // Fresh AC proof is distinct from the button pulse.
    if(remote)equipment=remote.feedback_fresh&&typeof remote.ac_present==='boolean'?(remote.ac_present?'Inverter AC on':'Inverter AC off'):'Inverter AC unknown'; // Never substitute AC presence for the relay reading.
  } // End assignment-specific status.
  var target=automatic?null:selection==='on'; // Keep operator intent separate so a second tap cancels an outstanding command.
  var latchOn=sample&&sample.latch_known===true&&typeof sample.latch_high==='boolean'?sample.latch_high===activeHigh:null; // Use the independently sampled latch only when pin feedback is unavailable.
  return {on:on,target:target,automatic:automatic,holdOn:on===null?latchOn:on,disabled:disabled,reason:reason,role:kind||'',name:role&&role.name||'Unassigned',equipment:equipment,operating:on,contactRow:contactRow,activeHigh:activeHigh}; // Both first paint and fast polling use this state.
} // End switch state.
function relayAutoWarning(role){ // Keep the note visible before the first tap, which can enter Manual directly.
  switch(role){ // Match the live assignment, never a particular relay number.
    case 'inverter-contactor':return "Do not energize while the Line Power contactor is closed."; // Explain the inverter-contactor assignment without changing its action.
    case 'line-power-contactor':return "Do not energize while the inverter contactor is closed."; // Explain the line-power-contactor assignment without changing its action.
    case 'inverter-remote':return "Auto checks battery limits before starting the inverter. This is the remote switch."; // Explain the inverter-remote assignment without changing its action.
    case 'ac-charger-enable':return "Do not charge from the inverter. Auto checks Line Power, spare capacity and battery limits."; // Explain the ac-charger-enable assignment without changing its action.
    case 'camper-dc':return "Auto disconnects DC loads in Storage or at critically low charge."; // Explain the camper-dc assignment without changing its action.
    case 'fan':return "Auto runs the fan when the cabinet is hot. Check temperature before switching it off."; // Explain the fan assignment without changing its action.
    case 'renogy-enable':return "Auto requires vehicle power and battery charging permission."; // Explain the renogy-enable assignment without changing its action.
    case 'furnace':return "Auto follows the thermostat. On requests heat without a temperature check."; // Explain the furnace assignment without changing its action.
    case 'generator':return "Use the generator controls for the normal start and stop sequence."; // Explain the generator assignment without changing its action.
    case 'ats-transfer-assist':return "Auto times this output during transfer. Do not hold it on."; // Explain the ats-transfer-assist assignment without changing its action.
    case 'spare-output':return "Check the connected load before switching this spare output."; // Explain the spare-output assignment without changing its action.
    default:return "Unassigned. Check the wiring before switching this output."; // Do not carry a former equipment warning over to an unassigned output.
  } // End assignment selection.
} // End advisory text.
function relayOutputButtons(channel,mode,disabled,sample,plan){ // Keep independent Output and Auto controls beside every relay row.
  var p=plan||relayControlState(channel,mode,sample),label='RO'+channel,held=p.automatic===false; // Show who owns this output independently of its measured level.
  function attrs(value){return ' aria-describedby="relay-note-'+channel+'" data-relay-channel="'+channel+'" data-relay-mode="'+value+'" data-relay-role="'+escapeHtml(p.role||'')+'"'} // No saved equipment setting on this surface.
  var next=p.operating||held&&p.target?'off':'on',action=p.reason||'Temporary manual control'; // Always offer Off for a high output or a pending start.
  if(held&&p.on!==null&&p.target!==p.on)action=(p.target?'Cancel start':'Turn off')+(p.reason?' · '+p.reason:''); // A late Off must never turn a second Off tap into On.
  var power=quickSwitchRow('Output',label+' '+p.name,p.on,attrs(next),disabled||p.disabled,action,true,true); // The selected colour follows relay feedback and remains directly operable when unknown.
  var holdValue=p.holdOn===true?'on':'off',autoAction=p.automatic?holdValue:'auto'; // Turning Auto off holds the current sampled output level.
  var auto=quickSwitchRow('Auto',label+' automatic control',p.automatic,attrs(autoAction),disabled||p.disabled,p.automatic?'Turn Auto off and hold the current output':'Return this relay to Auto',false,true); // Keep an independent Auto switch beside every relay output.
  var resume='<div class="relay-auto-control">'+auto+'</div>'; // Place both standard switches in the shared Output and Auto columns.
  return '<div class="relay-switches">'+power+resume+'</div>'; // Display the physical switch first and the handoff beside it.
} // End relay controls.
var controlSection='equipment'; // Keep the selected Controls group while a sheet is open.
function relayOutputFeedback(sample,plan){ // Keep command, observed pin and equipment feedback in one live status.
  if(stateLoadError)return {tone:'unavailable',label:'Offline'}; // Discard previously displayed colours immediately.
  var pin=sample.pin_known===true&&typeof sample.pin_high==='boolean',stored=sample.latch_known===true&&typeof sample.latch_high==='boolean'; // Missing feedback is distinct from a low pin.
  var activeHigh=plan&&typeof plan.activeHigh==='boolean'?plan.activeHigh:sample.active_high!==false,logicalOn=plan&&typeof plan.on==='boolean'?plan.on:pin?sample.pin_high===activeHigh:null; // Translate physical readback for both normal and standalone render calls.
  var mismatch=pin&&stored&&sample.pin_high!==sample.latch_high; // Do not paint an unconfirmed selection green.
  var label=mismatch?'Output mismatch':logicalOn!==null?(logicalOn?'Output on':'Output off'):'Output unknown'; // Apply configured polarity to the measured pin level.
  var target=plan&&plan.automatic===false?plan.target:null; // A manual request is never inferred from an automatic command.
  var tone=mismatch?'fault':!pin?'unavailable':logicalOn?'charging':'stopped'; // Only measured logical output can show the active colour.
  if(plan&&plan.equipment)label+=' · '+plan.equipment; // Report separate evidence even while a contact moves.
  var note=plan&&typeof relayRowNotice==='function'?relayRowNotice(sample.channel,plan):''; // Only the affected row reports the last tap.
  if(note)label+=' · '+note; // A refused operation needs a persistent reason at the switch.
  else if(plan&&plan.reason)label+=' · '+plan.reason; // Use the latest live explanation when no command is pending.
  else if(!mismatch&&target===null&&typeof sample.requested_high==='boolean'&&(!pin||sample.requested_high!==sample.pin_high))label+=sample.requested_high===activeHigh?' · Commanded on':' · Commanded off'; // Convert the requested pin level with channel polarity.
  if(target!==null)label=(target?'Manual On':'Manual Off')+' · '+label; // Keep the selection visible when the output disagrees.
  return {tone:tone,label:label}; // Leave rendering and HTML escaping with the caller.
} // End measured relay status.
function outputCommandCards(){
 var io=state&&state.local_io||{},outputs=io.outputs||[];
 return Array.from({length:8},function(_,index){
  var channel=index+1,sample=outputs.find(function(item){return item.channel===channel})||{},role=localChannelRole('outputs',channel),title=relayDisplayName(channel,role),mode=sample.mode,plan=relayControlState(channel,mode,sample),feedback=relayOutputFeedback(sample,plan); // Keep the selected override independent of the sampled physical pin. // Preserve draft labels without masking assigned hardware.
  var label='<div class="relay-label"><span class="kicker">RO'+channel+'</span><strong data-output-name>'+escapeHtml(title)+'</strong></div>'; // Edit names in Settings, keep Controls focused on operation.
  var warning='<span class="relay-warning" id="relay-note-'+channel+'" data-relay-warning>'+escapeHtml(relayAutoWarning(plan.role))+'</span>'; // Associate both switches with their own visible advisory.
  return '<section class="control-row output-command" id="relay-output-'+channel+'"'+(plan.automatic===false?' data-override-mode="'+(plan.target?'on':'off')+'"':'')+' tabindex="-1"><div class="channel-card-head">'+label+'<div class="charger-charge-row '+feedback.tone+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+escapeHtml(feedback.label)+'</span></div></div>'+relayOutputButtons(channel,mode,false,sample,plan)+warning+'</section>'; // Keep custom relay labels separate from roles and show both independent switches.
 }).join('');
}
function inputRoleState(role,io,local){
 var key=role&&role.key&&role.key.replace(/_di$/,''); // Use the actual signal paired with the assignment.
 var fields={source_a:'source_a_present',source_b:'source_b_present',camper_ac:'camper_ac_present',ats_position_a:'ats_position_a',ats_position_b:'ats_position_b',vehicle_power:'vehicle_power_available',generator_feedback:'generator_running'}; // Match the controller's interpreted readings.
 var value=io[fields[key]],known=!!fields[key]&&io[key+'_known']===true&&typeof value==='boolean'; // A missing reading cannot mean inactive.
 return {known:known,active:known&&value}; // Polarity has already been applied by the controller.
} // End logical input reading.
function inputCardPresentation(channel,io,local){ // The role and physical pin are different facts; neither is inferred from the other.
 var role=localChannelRole('inputs',channel,io),status=inputRoleState(role,io,local),sample=(io.inputs||[]).find(function(d){return Number(d.channel)===channel})||{}; // Match each reading to its own assignment.
 var signalKnown=!stateLoadError&&sample.debounced_known===true&&typeof sample.debounced_high==='boolean'; // Show stable pin level separately.
 var known=!stateLoadError&&status.known,assigned=!!role&&role.builtIn!=='spare-input'; // Unassigned channels can still report their electrical level.
 var terms=['Active','Inactive']; // Preserve legacy signal wording.
 if(io.transfer_design==='Dual contactor'&&role){ // Report what the sensor indicates rather than a relay request.
  if(['source-a','source-b','camper-ac'].includes(role.builtIn))terms=['AC detected','No AC signal']; // A sense input is not a voltage measurement.
  if(['ats-position-a','ats-position-b'].includes(role.builtIn))terms=['Closed signal','No closed signal']; // Lack of a closed signal cannot prove isolation.
 } // The remaining digital inputs use ordinary active and inactive labels.
 var terminal=signalKnown?(sample.debounced_high?'No voltage':'Voltage present'):'Unavailable'; // The isolated input pulls low when voltage is applied across the field terminals.
 return {name:role?role.name:'Unassigned',label:known?terms[status.active?0:1]:assigned?'Unavailable':'Not assigned',tone:known?(status.active?'charging':'stopped'):'unavailable',signal:terminal}; // Keep equipment feedback independent of contact selection.
} // End terminal presentation.
var selectedInput=0; // Preserve the open explanation across readbacks.
function terminalDetails(channel,io,local){ // Expose the assigned role and actual signal without a second control path.
 var p=inputCardPresentation(channel,io,local),role=localChannelRole('inputs',channel,io),key=role&&role.key.replace(/_di$/,''); // Use the current channel assignment.
 var sampleName=key==='ats_position_a'||key==='ats_position_b'?'Contact feedback':'Equipment state'; // A contact signal is distinct from the source voltage.
 var stamp=key&&io[(key==='generator_feedback'?'generator':key)+'_sample_ms'],seconds=Number(state.uptime_s)-Math.floor(Number(stamp)/1000); // Compare only measurements from the same controller clock.
 var age=!stateLoadError&&Number(stamp)>0&&Number.isFinite(seconds)&&seconds>=0?(seconds===0?'Under 1 s':seconds+' s'):'Unavailable'; // Never turn a missing timestamp into a fresh reading.
 var related={source_a:'Inverter',source_b:'Line Power',camper_ac:'AC source',ats_position_a:'AC source',ats_position_b:'AC source',vehicle_power:'Vehicle charger',generator_feedback:'Generator'}; // Link by assigned role independently of physical channel number.
 return '<strong>DI'+channel+' · '+escapeHtml(p.name)+'</strong>'+row(sampleName,p.label)+row('Input',p.signal)+row('Updated',age)+(related[key]?row('Related control',related[key]):''); // Explain the terminal in the same terms as Wiring.
} // Terminal details end here.
function inputStrip(io,local){ // Keep every input accessible from all three control views.
 var lamps=Array.from({length:8},function(_,i){ // The board exposes eight physical inputs.
  var channel=i+1,p=inputCardPresentation(channel,io,local); // Reuse the interpreted state shown in Terminals.
  return '<button type="button" data-input-lamp="'+channel+'" data-tone="'+p.tone+'" aria-expanded="'+(selectedInput===channel)+'" aria-controls="inputDetail" aria-label="'+escapeHtml('DI'+channel+' '+p.name+', '+p.label)+'"><i aria-hidden="true"></i>DI'+channel+'</button>'; // Text remains available independently of the lamp colour.
 }).join(''); // Keep terminal order fixed.
 return '<div class="obs-history-context"><span>Digital inputs</span></div><div class="input-strip" role="group" aria-label="Digital inputs">'+lamps+'</div><div id="inputDetail"'+(selectedInput?'>'+terminalDetails(selectedInput,io,local):' hidden>')+'</div>'; // Start compact and disclose the selected input on demand.
} // No control request is made by the strip.
function inputStateCards(){ // Keep every input visible, including unassigned inputs with a valid electrical sample.
 var io=state&&state.local_io||{},local=state&&state.local_devices||[];
 return Array.from({length:8},function(_,index){
  var channel=index+1,p=inputCardPresentation(channel,io,local);
  return '<section class="control-row input-card" aria-label="Input '+channel+'" data-input-channel="'+channel+'"><div class="channel-card-head"><div class="di-identity"><span class="di-channel">DI'+channel+'</span><h3>'+escapeHtml(p.name)+'</h3></div><div class="di-readback"><div class="charger-charge-row '+p.tone+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span data-input-status>'+p.label+'</span></div><span class="di-signal" data-input-signal>'+p.signal+'</span></div></div></section>'; // Show the field voltage indication without a second status color.
 }).join(''); // The two readings are plain language even for an unassigned terminal.
}
function heaterReason(s){ // Keep the heater target distinct from the battery charge target.
 if(s.heater_on===true)return 'Heater on'; // A positive independent indication takes priority.
 var reason=s.heat_reason||''; // Only show a reason for a condition the owner needs to understand.
 if(reason&& !['Heat requested','Heating','Standby','Battery managed','Target reached','Waiting for battery'].includes(reason))return reason; // Preserve temperature and protection messages.
 if(s.heat_requested)return s.heat_accepted===true?'Heater on':'Waiting for battery'; // Acceptance expires with the battery's current heating interval.
 return s.heater_on===false?'Heater off':'Unavailable'; // Missing feedback cannot establish Off.
} // End heater wording.
function heaterRequestStatus(b){ // Use the shared decision for the primary battery and each additional pack's own readings.
 b=b||{}; // No device means no asserted operation.
 if(PREVIEW&&b.heater_timed_window_open&&b._heater_stop_until&&Date.now()>=b._heater_stop_until){ // End the simulated release only in preview.
  b.heater_timed_window_open=false; // The previous timed request has expired.
  if(state?.battery?.jbd===b&&state.line_charge?.heat_reason==='Stopping')Object.assign(state.line_charge,{heater_on:false,heat_reason:b.heater_mode==='off'?'Battery managed':'Standby'}); // Keep the simulated pages aligned.
 } // Live expiry belongs to the controller.
 var heat=state?.battery?.jbd===b&&!stateLoadError&&state.line_charge; // A secondary battery never inherits the house pack's decision.
 if(heat&&heat.heat_accepted!=null&&heat.heat_reason)return heaterReason(heat); // Share the main battery's answer with Overview and the charger.
 if(!b.fresh)return 'Unavailable'; // Never reuse stale operation or acknowledgements.
 if(b.heater_state_known&&b.heater_on===true)return 'Heater on'; // Independent positive feedback is required.
 if(b.heater_timed_supported===false||b.heater_command_retry_suppressed)return 'Unavailable'; // Never present an unsupported request as active.
 if(b.heater_timed_requested)return b.heater_timed_accepted===true&&!b.heater_timed_waiting?'Heater on':'Waiting for battery'; // A previous reply cannot confirm a new interval.
 if(b.heater_timed_window_open)return 'Stopping'; // A final pulse may remain after a release.
 if(b.heater_mode==='off'&&b.heater_state_known&&b.heater_on===false)return 'Heater off'; // The pack may also operate its own heater.
 if(b.heater_control_result==='Battery protection stopped timed heater refresh')return 'Battery protection'; // Explain a pack inhibit.
 if(b.heater_control_result==='Temperature limit stopped timed heater refresh')return 'Temperature limit'; // Explain a thermal stop.
 return b.heater_state_known&&b.heater_on===false?'Heater off':'Unavailable'; // Unknown readings retain their own label.
} // End of heater status.
function heaterEnergyRows(){var today=dailyWh('_heater'),total=state&&state.energy_counters&&state.energy_counters.heater_wh;return row('Estimated today',historyFinite(today)?number(today,1,' Wh'):'Unavailable')+row('Estimated total',historyFinite(total)?number(total,1,' Wh'):'Unavailable')}
function batteryControlCard(overview){
 if(!configuredBattery())return '';
 var b=state&&state.battery&&state.battery.jbd||{},mode=b.heater_mode||settings.heater_mode,status=heaterRequestStatus(b),style=status==='Heater on'?'charging':status==='Heater off'?'stopped':'unavailable'; // Use the normal on and off indicators across both controls.

 var feedback='<div class="charger-charge-row '+style+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+escapeHtml(status)+'</span></div>'; // Pair the measured state with its text and status mark.
 var valid=['on','off','automatic'].includes(mode),manual=mode==='on',auto=mode==='automatic'; // Track the user's request independently from thermostat activity.
 var manualHeat=quickCommandRow('Manual On','Battery heater manual control',valid?manual:null,'heater','set',manual?'off':'on',auto||!manual&&(!b.fresh||b.heater_timed_supported===false),'Off leaves the battery in control.',true); // Never display automatic heating as a manual start.
 var automatic=quickCommandRow('Auto','Battery heater automatic control',valid?auto:null,'heater','set',auto?'off':'automatic',false,'Off leaves the battery in control.'); // Off ends the controller's periodic request.
 if(overview)return quickControlTile('Battery heater',feedback,manualHeat,'',false,automatic,'battery'); // Match Controls.
 var buttons=overviewActionGroup('Battery heater control',[manualHeat,automatic]); // Keep both rows aligned.
 return '<section class="'+(overview?'ac-power-control overview-battery-heater':'control-row')+'"><div><h3 class="rail-title">Battery heater</h3>'+feedback+'</div>'+buttons+'</section>'; // Keep the existing full Controls layout and bindings.
}
function controlGroup(title,content,layout){ // Group the installed actions by the operator's task.
  return content?'<section class="control-section"><div class="control-section-heading"><h2>'+escapeHtml(title)+'</h2></div><div class="'+(layout||'sheet controls-list')+'">'+content+'</div></section>':''; // Omit empty groups.
}
function terminalOutputReading(channel,io){ // Link a labelled output to the current pin sample.
 var role=localChannelRole('outputs',channel,io),sample=(io.outputs||[]).find(function(o){return Number(o.channel)===channel})||{}; // Do not assume readings arrive in order.
 var name=relayDisplayName(channel,role); // Keep the assigned role visible under a custom name.
 var feedback=relayOutputFeedback(stateLoadError?{}:sample); // Use the same relay state on both Controls views.
 return {name:name,label:feedback.label,tone:feedback.tone}; // Never report the driver's signal as proof of a moving contact.
} // End board readback.
function terminalOutputs(io){ // Match the channel and reading columns of the input bank.
 return Array.from({length:8},function(_,i){ // Retain physical order for comparison with the panel.
  var channel=i+1,p=terminalOutputReading(channel,io); // Reuse the same reading as the live poll.
  return '<section class="control-row input-card output-card" data-terminal-output="'+channel+'"><div class="channel-card-head"><div class="di-identity"><span class="di-channel">RO'+channel+'</span><h3>'+escapeHtml(p.name)+'</h3></div>'+ // Keep names and output numbers together.
    '<div class="di-readback"><div class="charger-charge-row '+p.tone+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span data-output-status>'+p.label+'</span></div></div>'+ // Relay output is separate from equipment feedback.
   '<button class="relay-detail-link" type="button" aria-label="View relay '+channel+'" data-relay-detail="'+channel+'">›</button></div></section>'; // Jump to the same relay without actuating it.
 }).join(''); // The input rows already show contact and supply feedback.
} // End relay readback.
function transferIoLabels(){ // Keep fast refresh and the initial terminal view identical.
 var a=state&&state.ats||{}; // Use transfer state, never the AC presence lamps, for this status.
 var intent=transferSelectionName(a.requested); // Use identical source names on both control pages.
 var label=a.fault?'Transfer fault':a.commissioned===false||a.phase==='locked'?'Transfer unavailable':a.commissioned!==true?'Transfer status unavailable':a.phase==='confirmed'&&a.output_ac_valid===true&&(a.effective==='source-a'||a.effective==='source-b')?'Supply confirmed':a.phase==='open'?'No AC supply':'Transfer pending'; // Only live feedback can confirm delivery.
 return {status:label,selection:intent==='Unknown'?'Selection unknown':intent+' requested'}; // Never guess the requested source.
} // The labels are derived from the same transfer sample.
function transferIoStatus(io){ // Distinguish requested policy from actual service.
 if(io.transfer_design!=='Dual contactor')return ''; // Legacy controls retain their existing layout.
 var labels=transferIoLabels(); // Keep the labels independently updatable.
 return '<div class="io-transfer-summary" role="status"><strong>'+labels.status+'</strong><span>'+labels.selection+'</span></div>'; // No controls are present on this readback row.
} // End terminal transfer banner.
function equipmentFaultRecoveryMarkup(kind){ // Put each real equipment latch beside its normal control.
 var battery=kind==='battery',b=state&&state.battery&&state.battery.jbd||{},g=state&&state.generator||{},fault=battery?b.charge_protection_latched===true:g.fault===true; // Do not turn native errors or automatic recovery into resettable latches.
 var available=battery?b.charge_protection_reset_ready===true:g.fault_reset_ready===true,reason=battery?b.charge_protection_reset_reason:g.fault_reset_reason; // Use the backend's current evidence rather than recreating eligibility.
 var busy=controlCommandPending||firmwareUpload.active||!!(state&&state.ota&&state.ota.update_active)||!!stateLoadError; // Reset shares command serialization and update handling with the equipment.
 var label=battery?'Reset battery protection':'Reset generator fault',target=battery?'jbd':'generator',operation=battery?'acknowledge_safety':'reset_fault'; // Keep reset distinct from a start or FET request.
 return '<div class="transfer-recovery equipment-recovery"'+(fault?'':' hidden')+'><span role="status">'+escapeHtml(fault?(reason||'Current equipment status unavailable'):'')+'</span><button type="button" data-command-target="'+target+'" data-command-operation="'+operation+'" data-command-value=""'+(!fault||!available||busy?' disabled':'')+'>'+label+'</button></div>'; // Preserve a visible explanation when a continuing condition prevents reset.
} // End equipment fault recovery.
function batterySwitchControls(onlyId){ // Keep battery controls in registration order with an independent switch state per pack.
  var packs=configuredType('JBD').filter(function(pack){return !onlyId||pack.id===onlyId}); // Removed and disabled records have no controls.
  return packs.map(function(device){ // Build all actions from a single live identity.
    var b=jbdReadingsFor(device)||{},house=device.id==='jbd',name=packs.length>1?device.name||device.id:'Battery'; // Prefer the user's own pack names.
    var guard=house&&state&&state.charge_voltage&&state.charge_voltage.backstop||{}; // A second battery cannot borrow the house reset or its explanation.
    var fresh=b.fresh===true&&!stateLoadError,ready=fresh&&(PREVIEW||b.control_ready===true||house&&b.control_ready===undefined&&b.hardware_id_live===true); // Retain compatibility with earlier house-only snapshots.
    function toggle(label,key){ // Read the actual FET state independently from permission to change it.
      var field=key==='pack_heat'?'heater_timed_requested':key,value=fresh&&typeof b[field]==='boolean'?b[field]:null; // A request is distinct from confirmed heat.
      var wait=value===null?'Waiting for battery':!ready?'Check battery identity':guard.pending?'Checking battery switch':value===false&&key==='charge_fet'?(guard.charge_wait||''):''; // Explain which reading the controller needs.
      var next=(value?'false':'true')+(b.address?'@'+b.address:''); // Bind delayed selections to the displayed address.
      var control=quickCommandRow(label,name+' '+label,value,device.id,key,next,!!wait,wait,true); // Reuse the aligned switch component.
      return quickControlTile(label,escapeHtml(wait),control,'',false,'','battery','','battery-switch'); // Preserve the native touch target.
    } // One command addresses only the selected session.
    var extra=!house&&b.heater_timed_supported?toggle('Request heat','pack_heat'):''; // The house heater keeps its own automatic controller.
    var heading='battery-switch-title-'+escapeHtml(device.id); // Keep headings distinct for each pack.
    return '<section class="battery-bank" aria-labelledby="'+heading+'"><h2 id="'+heading+'">'+escapeHtml(name)+'</h2>'+toggle('Charge FET','charge_fet')+toggle('Discharge FET','discharge_fet')+extra+(house?equipmentFaultRecoveryMarkup('battery'):'')+'</section>'; // Never duplicate global protection controls.
  }).join(''); // No empty battery section for a shunt-only configuration.
} // End of registered battery controls.
function controlsView(){ // Normal camper commands precede electrical service functions.
  var tabs='<div class="section-tabs control-tabs" role="group" aria-label="Controls view">'+['equipment','terminals','relays'].map(function(item){ // Use the same segmented buttons while waiting for equipment.
    return '<button type="button" data-control-section="'+item+'" aria-pressed="'+(controlSection===item)+'">'+item[0].toUpperCase()+item.slice(1)+'</button>'; // Mark the selected view independently of telemetry.
  }).join('')+'</div>'; // End the three section buttons.
  var heading=sectionTitle('','Controls','')+'<div class="controls-workspace"><div class="control-head">'+tabs; // Keep the title and selector at one position.
  if(!PREVIEW&&(!state||!state.version||stateLoadError||!availableDeviceRegistry())){ // Withhold command markup until readings are current.
    var failed=stateLoadError&&stateLoadError!=='Refreshing live readings'; // Returning from History starts a routine read.
  return heading+inputStrip({},[])+'</div><div class="sheet controls-pending" role="status">'+(failed?'Controls unavailable while disconnected.':'Loading equipment\u2026')+'</div></div>'; // Reserve both bars during reconnect without displaying stale lights.
  } // Commands below this point use fresh telemetry.
  var hasBattery=!!configuredBattery(); // Hide battery-specific commands when the pack is absent.
  var mode=hasBattery?'<div class="mode-summary">'+batteryModeControl(false)+'</div>':''; // Lead with the operating mode on all screens.
  var supply=acTransferControlMarkup(true); // Keep the transfer request independent of the battery group.
  var source=supply?'<div class="source-choice">'+supply+'</div>':''; // Avoid an empty source card.
 var power=mode+source,bank=batterySwitchControls(); // Exclude absent groups from the desktop column count.
 var primary=power||bank?'<div class="primary-controls">'+(power?'<div class="equipment-labels"><h2>Power</h2></div>'+power:'')+bank+'</div>':''; // Put Mode and AC above each battery pair on every screen.
  var switches=camperDcLoadsControl(true)+inverterPowerControlMarkup(true)+overviewGeneratorControl(true)+batteryControlCard(true); // Keep the command attributes, ownership, pending guards and physical status of every row.
 var equipment=switches?'<section class="equipment-bank"><div class="equipment-labels"><h2>Equipment</h2><span>Manual On</span><span>Auto</span></div>'+switches+'</section>':''; // Use a single aligned label row for the whole bank.
  var dc=state&&state.local_io||{},ac=state&&state.ac_flow||{},latch=(dc.outputs||[]).find(function(o){return o.channel===Number(dc.camper_dc_do||settings.camper_dc_do)}),inv=inverterRemoteSnapshot(); // Preserve explicit service commands when a normal physical switch cannot show its state.
  var recovery=(configuredLocalType('Inverter')&&!(inv&&inv.feedback_fresh===true&&typeof inv.ac_present==='boolean')?inverterPowerControlMarkup(false):'')+(!(ac.camper_dc_master_known===true&&typeof ac.camper_dc_master_enabled==='boolean')&&!(latch&&latch.latch_known===true&&typeof latch.latch_high==='boolean'&&typeof settings.camper_dc_active_high==='boolean')?camperDcLoadsControl(false):''); // Keep unknown-state manual commands separate from normal switches.
  var manual=((state&&state.local_io&&state.local_io.outputs)||[]).filter(function(o){return o.mode==='on'||o.mode==='off'}); // Link to an actual forced output without hiding the normal equipment controls.
  var activeLinks=manual.length?'<nav class="active-relays" aria-label="Active relay overrides"><strong>Active overrides</strong>'+manual.map(function(o){var channel=Number(o.channel),label=settings['ro'+channel+'_name']||(localChannelRole('outputs',channel)||{}).name||('Output '+channel);return '<a data-relay-detail="'+channel+'" href="#relay-output-'+channel+'">'+escapeHtml(label)+' &middot; Forced '+escapeHtml(o.mode)+'</a>'}).join('')+'</nav>':''; // Jump directly to each forced output without commanding a relay.
  var overrides=controlSection==='relays'?'<div id="relay-overrides">'+controlGroup('Relay overrides','<p class="relay-bank-note">Supervised testing only. Leave Relays to return to Auto.</p>'+outputCommandCards(),'sheet controls-list relay-bank')+'</div>':''; // One instruction, eight aligned controls and no name editor.
  var terminals=transferIoStatus(dc)+controlGroup('Digital inputs',inputStateCards(),'sheet controls-list input-list')+controlGroup('Relay outputs',terminalOutputs(dc),'sheet controls-list input-list output-list'); // Keep readback independent of the raw commands.
 var groups=primary+equipment+solarControllerControlCards(); // Give every installed equipment family the same column structure.
 var commands=groups?'<div class="sheet command-lists">'+groups+'</div>':''; // One full-width surface with straight separators.
 var panel=controlSection==='relays'?overrides:controlSection==='terminals'?terminals:commands+controlGroup('Manual commands without feedback',recovery); // Keep unavailable-device actions separate from measured states.
  var content='<div class="control-banks" data-view="'+escapeHtml(controlSection)+'">'+panel+'</div>'; // Lay out complete groups without repeating mobile controls.
  return heading+inputStrip(dc,state.local_devices||[])+'</div>'+(controlSection==='relays'?'':activeLinks)+content+'</div>'; // Keep active overrides visible on every view.
}
