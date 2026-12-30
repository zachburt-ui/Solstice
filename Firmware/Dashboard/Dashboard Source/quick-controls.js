var batteryModeSaving=false;
function chargePauseReason(reason){ // Translate only recorded decisions, never an idle stage or a missing reading.
 if(reason==='Storage waiting for its lower SOC threshold')return 'Storage mode'; // The configured lower threshold controls resumption.
 if(reason==='Active 100% target satisfied')return 'Charge target reached'; // The battery reached the active target.
 if(reason==='Waiting for battery voltage to fall')return 'Battery voltage'; // A voltage hold is separate from normal full-charge regulation.
 if(reason==='Charging paused by current limit; waiting for recovery current and stopped duration')return 'Charge current limit'; // The controller has confirmed the current hold.
 return ''; // An unknown reason cannot prove an intentional pause.
}
function chartChargePause(){ // Describe a live policy separately from anything in a selected historical bucket.
 if(typeof state==='undefined'||!state||stateLoadError)return ''; // Never describe an old snapshot as the present decision.
 var p=state.solar_policy||{},v=state.charge_voltage||{},limit=state.charge_limit||{}; // Use the same snapshot as the Overview.
 if(v.holding&&v.reason)return v.reason; // The controller distinguishes startup, actual limits and missing data.
 if(v.holding)return !v.battery_fresh?'Waiting for battery voltage':v.stops_confirmed?'Charging paused · Battery voltage':'Charge pause requested · Battery voltage'; // Keep a request distinct from an observed stop.
 if(limit.holding)return limit.manual_excluded?'Automatic charging paused · Current limit':limit.stops_confirmed?'Charging paused · Current limit':'Charge pause requested · Current limit'; // Manual sources can remain outside the hold.
 if(p.charge_requested===false){ // A configured operating mode alone does not establish a stop.
  var reason=chargePauseReason(p.reason),automation=state.solar_automation||{}; // Honor balance and generator overrides.
  if(reason==='Storage mode'&&historyFinite(automation.soc_low_pct))return 'Storage mode · Charging resumes at '+number(automation.soc_low_pct,0,'%'); // Show the configured restart threshold instead of making the owner decode a pause.
  if(reason)return 'Charging paused · '+reason; // Explain the intentional policy at this moment.
  if(p.reason==='Charging paused: battery SOC/current is stale or charge protection is active')return 'Charging paused · Check battery status'; // Avoid claiming a normal target hold during a protection or telemetry interruption.
 }
 var chargers=installedSolarControllers(); // Only installed equipment can establish an all-manual stop.
 if(chargers.length&&chargers.every(function(c){return c.fresh&&c.manual_stop_requested===true}))return chargers.every(function(c){return solarControllerChargeState(c)===false})?'Solar paused · Manual':'Solar pause requested · Manual'; // A single disabled charger cannot explain a fleet-wide pause.
 return ''; // Night, low sun, missing readings and ordinary idle time remain unlabelled.
}
function chartPauseText(){ // History preserves the inspected graph instead of continuously polling.
 var message=chartChargePause();if(!message)return ''; // Never leave a timestamp when there is no explicit hold.
 if(page==='history'&&lastDashboardReadAt)return new Date(lastDashboardReadAt).toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'})+' · '+message; // Identify when the live decision was read.
 return 'Now · '+message; // Solar and Battery are updated with the regular snapshot.
}
function chartPauseMarkup(){ // Use the one live note on the active chart.
 var text=chartPauseText(); // Keep raw policy strings off the chart.
 return '<p class="concept-foot" data-charge-pause'+(text?'':' hidden')+'>'+escapeHtml(text)+'</p>'; // Keep an empty position available for a new decision without rerendering the graph.
}
function lineChargerWaitingForHeat(s){ // An available external input may be waiting for the battery to finish preheating.
  var flow=state&&state.ac_flow||{},ac=acFlowState(); // Never suggest an inverter can supply the AC charger.
  return !!(s&&s.installed&&s.heat_for_charge===true&&s.heat_requested===true&&s.commanded===false&&s.relay_on===false&&s.auto!==false&&!s.overload&&!s.memory_fault&&flow.ats_fault!==true&&flow.ac_charger_source_permitted===true&&ac.ats_source==='line_power'&&ac.ats_output_ac_valid===true); // A running relay, manual stop, fault or loss of Line Power has priority.
} // Do not change charging policy or permission.
function chargerRoom(s){ // Only a confirmed reservation can explain why this charger will not fit.
  var limit=state&&state.charge_limit||{}; // Use the same snapshot as the charger's request.
  if(stateLoadError||!s||s.reason!=='Charge current limit'||!limit.feedback_fresh||!limit.adaptive||!historyFinite(limit.effective_a)||!historyFinite(limit.reserved_a)||!historyFinite(s.output_a)||s.output_a<=0)return null; // Never infer current from the selected battery percentage.
  if(!historyFinite(limit.solar_a))return null; // Never treat an incomplete solar reading as spare battery current.
  var free=Math.max(0,Math.round((limit.effective_a-limit.reserved_a-limit.solar_a)*10)/10); // Round for display only.
  return free<s.output_a?{free:free,needed:s.output_a,reserved:limit.reserved_a,solar:limit.solar_output||[]}:null; // The controller owns the permission decision.
} // End current comparison.
function lineApplianceStatus(s){ // Give every AC charger view the same reason when a camper load takes priority.
  if(s.reason==='Appliances using Line Power')return 'Paused for appliances'; // No specific appliance is identified by the shared meter.
  if(s.reason==='Charger and reserve exceed supply')return 'Charger exceeds available power'; // This setting cannot fit even when other loads are off.
  return ''; // Other operating conditions keep their own messages.
} // End Line Power messages.
function chargerMapStatus(s){ // Use short reasons on the compact diagram and the full explanation in details.
  if(lineChargerWaitingForHeat(s))return 'Waiting for heat'; // The heater can be active independently of the AC request.
  if(!s||s.commanded!==false||s.relay_on!==false||!s.requested||s.permitted!==false)return 'Available'; // A connected idle input is separate from a denied start.
  if(lineApplianceStatus(s))return lineApplianceStatus(s); // Do not label a paused charger as available.
  if(s.reason==='Checking AC current'||s.reason==='Charger restart delay')return s.restart_remaining_s>0?'Checking AC current \u00b7 '+s.restart_remaining_s+' s':'Checking AC current'; // Report the AC check without promising a start.
  return ({'Waiting for AC reading':'Reading AC amps','Checking battery voltage':'Checking voltage','Waiting for battery voltage':'Checking voltage','Battery voltage limit':'Voltage limit','Waiting for battery voltage to fall':'Voltage high','Charge current limit':'Battery current limit','Checking charger current':'Checking current'})[s.reason]||'Available'; // Avoid presenting the idle input as permission to start.
} // End compact charger label.
function acChargerWait(s){ // One AC decision for Overview and Battery, independent of the heater.
  if(!s.installed||s.requested!==true||s.permitted!==false||s.commanded!==false||!s.reason)return ''; // Describe only an actual pending charge.
  var room=chargerRoom(s); // Express the current limit in the same units on both sides.
  if(room)return 'The charger can supply '+number(room.needed,room.needed%1?1:0,' A')+'. The battery has room for '+number(room.free,room.free%1?1:0,' A')+' more.'; // A reservation is separate from measured output.
  if(lineApplianceStatus(s))return lineApplianceStatus(s); // Use the same wording on Battery and the charger page.
  if(s.reason!=='Checking AC current'&&s.reason!=='Charger restart delay')return s.reason; // Other limits keep their own explanation.
  return Number.isInteger(s.restart_remaining_s)&&s.restart_remaining_s>0?'Checking AC current \u00b7 '+s.restart_remaining_s+' s':'Checking AC current'; // This countdown follows fresh measurements, never a browser timer.
} // End separate charger reason.
function solsticeChargingStatus(){ // A request can coexist with a charger waiting for capacity.
  var policy=state&&state.solar_policy,known=policy&&typeof policy.charge_requested==='boolean';
  var requested=known&&policy.charge_requested,label=known?(requested?'Charging requested':chartChargePause()||'Charging paused'):'Charging status unavailable'; // A request does not establish permission.
  if(state&&state.charge_voltage&&state.charge_voltage.holding){
    requested=false; // Give a measured voltage hold priority.
    label=state.charge_voltage.reason||(!state.charge_voltage.battery_fresh?'Waiting for battery voltage':
        state.charge_voltage.stops_confirmed?'Paused by battery voltage':'Pause requested · waiting for charger confirmation'); // Retain older controller feedback when it has no detailed reason.
  }
  var wait=acChargerWait(lineLive()); // The line charger may wait while solar charging remains available.
  var reason=wait?'<div class="charger-charge-row not-charging"><i class="charge-dot" aria-hidden="true"></i><span>AC charger · '+escapeHtml(wait)+'</span></div>':''; // Keep the action beside the main request on Battery.
  return '<div class="charger-charge-row charging-permission '+(known?(requested?'charging':'not-charging'):'unavailable')+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+escapeHtml(label)+'</span></div>'+reason; // Status text comes from live decisions.
}
function quickCommandRow(label,name,checked,target,operation,value,disabled,description,primary){ // Attach trusted control mappings to the shared row.
 var attrs=' data-command-target="'+escapeHtml(target)+'" data-command-operation="'+escapeHtml(operation)+'" data-command-value="'+escapeHtml(value)+'"'; // Continue using the existing command dispatcher.
 return quickSwitchRow(label,name,checked,attrs,disabled,description,primary); // Keep every target's readiness rules.
}
function overviewPowerSwitch(label,target,operation,isOn,disabled){ // Measured physical power and automatic ownership have separate switches.
 var power=quickCommandRow('Manual On',label,isOn,target,operation,isOn?'off':'on',disabled,'Changing power selects manual control.',true); // Preserve the equipment command and its interlocks.
 return power; // Unknown power stays unavailable.
}
function quickControlTile(title,feedback,choices,alert,modeId,ownership,icon,deviceId,kind){ // Keep configured identity and physical feedback beside the switch.
 var symbol='<span class="accessory-symbol" data-symbol="'+escapeHtml(icon||'system')+'" aria-hidden="true">'+glyph(icon||'system')+'</span>',name=escapeHtml(title); // Reuse the matching equipment artwork from the map.
 var identity=deviceId?'<a href="#modal" class="accessory-detail" data-device="'+escapeHtml(deviceId)+'" aria-label="Open '+name+' details">'+symbol+'<span>'+name+'</span></a>':symbol+'<span>'+name+'</span>'; // Opening detail is separate from switching power.
 return '<section class="quick-item'+(modeId?' quick-storage':'')+(kind?' '+kind:'')+'"><h3>'+identity+'</h3><div class="quick-feedback">'+feedback+(alert||'')+'</div><div class="quick-choices"'+(modeId?' id="overview_battery_mode"':'')+'>'+choices+(ownership||'')+'</div></section>'; // Keep existing switch and settings handlers attached.
}
function labelledSwitch(left,right,selected,control){ // Frame one native switch with both destinations.
 var side=function(label,on){return '<span class="switch-end'+(on?' selected':'')+'">'+escapeHtml(label)+'</span>'}; // Highlight only confirmed state.
 return '<div class="switch-pair">'+side(left,selected===false)+control+side(right,selected===true)+'</div>'; // Match the thumb direction.
} // The existing button alone owns the command.
function operatingModeChoice(mode){ // The same switch is used on Overview and Controls.
 var storage=mode==='storage'?true:mode==='active'?false:null; // Unknown is neither Active nor Storage.
 var next=storage===true?'active':'storage'; // Pass the destination to the existing acknowledged mode save.
 var control=quickSwitchRow('Storage','Storage mode',storage,' value="'+next+'"',batteryModeSaving,'Off selects Active camping.',true); // Match the other equipment switches.
 return labelledSwitch('Active mode','Storage mode',storage,control); // Left is active and right is storage.
} // Leave the displayed state unchanged until confirmed.
function batteryModeControl(quick){ // Show the current policy beside its direct switch.
 var mode=state&&state.solar_automation&&state.solar_automation.mode; // Only live mode can enable switching.
 var detail=mode==='active'||mode==='storage'?'':'Mode unavailable'; // The selected label already identifies the current policy.
 return quickControlTile(quick===false?'Mode':'Operating mode',detail,operatingModeChoice(mode),'',true,'','battery'); // Both tabs render one source of truth.
}
async function saveBatteryMode(event){
  if(batteryModeSaving||controlCommandPending||firmwareUpload.active)return; // Keep Storage changes mutually exclusive with equipment commands.
  var control=event.currentTarget,value=control.value;batteryModeSaving=true;notify("Saving…",true);setControlPending(true); // Lock the complete mode selector until the save settles.
  document.querySelectorAll('#overview_battery_mode button').forEach(function(button){button.disabled=true}); // A reread or a failed save restores live availability in the final render.
  try{
    if(PREVIEW){var entering=value==='storage'&&settings.mode!=='storage';settings.mode=value;if(state&&state.solar_automation)state.solar_automation.mode=value;if(mock.solar_automation)mock.solar_automation.mode=value;if(entering){mock.inverter_remote.automatic=true;mock.inverter_remote.target_on=false;mock.local_io.camper_dc_mode='auto'}syncPreviewOperatingState();state=JSON.parse(JSON.stringify(mock));notify('Preview system mode updated')}
    else{ // Use the dedicated checked operating-mode transaction rather than a complete settings form.
      if(!hasLiveDashboardState||stateLoadError)throw new Error('Refresh readings before changing mode.'); // A failed refresh must prevent the write. // Let an already-started snapshot finish before requesting the save.
      var response=await fetchWithTimeout('/api/v1/commands',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({request_id:'mode-'+Date.now(),target:'system',operation:'mode',value:value})},30000); // Allow the checked SD transaction to finish; do not retry a state-changing command automatically.
      var result=await response.json(); // Keep command acceptance distinct from verified storage.
      if(!response.ok||!result.accepted||!result.readback_matched||result.settings_saved===false)throw new Error(result.settings_error||result.message||'System mode save was not confirmed.'); // A failed readback must never be shown as a saved setting.
      settings.mode=value; // The firmware has verified this mode in persistent storage.
      if(state&&state.solar_automation)state.solar_automation.mode=value; // The verified command has also applied the running mode.
      notify('System mode saved'); // Show success only after the dedicated transaction confirms the selection.
    }
  }catch(error){ // A failed or interrupted request might still have changed live settings.
    notify(error.name==='AbortError'?'Mode save outcome unknown. Check the current mode before retrying.':error.message||'System mode could not be saved.'); // Preserve the actual firmware reason or an uncertain transport outcome.
    if(!PREVIEW){try{state=await loadOverviewState()}catch(ignore){}} // Reread the running mode instead of trusting the old button state.
  }finally{batteryModeSaving=false;setControlPending(false);render()} // Restore command availability from the latest operating state.
}
