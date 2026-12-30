function quickSwitchRow(label,name,checked,attributes,disabled,description,primary,allowUnknown){ // Every Quick controls action uses one labelled row and one native keyboard target.
 var known=typeof checked==='boolean',locked=(!known&&!allowUnknown)||disabled||controlCommandPending||!!stateLoadError&&!allowUnknown; // Relay rows may send a direct level even when their feedback is unknown.
 return '<div class="quick-ownership-row'+(primary?' quick-primary':'')+'"><span>'+(label==='Automatic control'?'<span class="full-switch-label">Automatic control</span><span class="short-switch-label">Auto</span>':escapeHtml(label))+'</span><button type="button" '+(known?'role="switch" ':'')+'class="quick-power-switch" aria-label="'+escapeHtml(name+(known?'':', state unavailable'))+'"'+(known?' aria-checked="'+String(checked)+'"':' data-unknown="true"')+(description||!known?' aria-description="'+escapeHtml(!known?'State unavailable.':description)+'"':'')+attributes+(locked?' disabled':'')+'><span class="quick-switch-track" aria-hidden="true"></span></button></div>'; // Show an unavailable track with no on/off thumb and retain the device-specific name.
}
function overviewOwnershipSwitch(equipment,attributes,automatic,disabled){ // Keep power ownership independent from the measured output.
 return quickSwitchRow('Auto',equipment+' automatic control',automatic,attributes,disabled); // Touch and keyboard use the existing transaction.
}
function overviewGeneratorControl(quick){
  var device=configuredLocalType('Generator');if(!device)return '';
  var g=state&&state.generator||{},known=g.running_known===true&&typeof g.running==='boolean',label=known?(g.running?'Running':'Stopped'):'Unknown',style=g.fault||g.ac_source_unavailable?'fault':known?(g.running?'charging':'stopped'):'unavailable';
 var phaseText=({starting:'Starting',warmup:'Warming up',cooldown:'Cooling down',stopping:'Stopping'})[String(g.phase||'').toLowerCase()];if(phaseText)label=phaseText+(known?(g.running?' · running':' · stopped'):''); // Distinguish the sequencer's progress from measured running feedback.
 var feedback='<div class="charger-charge-row '+style+'" role="status"><i class="charge-dot" aria-hidden="true"></i><span>'+label+'</span></div>'; // Pair the measured state with its text and status mark.
 var phase=String(g.phase||'').toLowerCase(),stopping=['cooldown','stopping'].indexOf(phase)>=0,transition=['starting','warmup','cooldown','stopping'].indexOf(phase)>=0,missing=!generatorOutputChannel()||phase==='manual'; // Reuse the same safety gates for the compact Overview actions.
 var name=device.name||device.id,runRequested=typeof g.command_on==='boolean'?g.command_on:null; // The relay request is distinct from the running feedback displayed above it.
 var controls=quick?quickSwitchRow('Manual On',name+' run request',runRequested,' data-generator="'+(runRequested?'stop':'start')+'"',missing||stopping||(!runRequested&&(transition||g.running===true)),'Requests a sequenced start or stop.',true):generatorControlButtons(g,true); // Allow an existing start or warmup request to be stopped while the sequencer is active.
 var ownership=quick?overviewOwnershipSwitch(name,' data-generator="automatic" data-generator-value="'+(g.automatic_enabled?'false':'true')+'"',g.automatic_enabled,(missing&&!g.automatic_enabled)||transition):''; // Preserve ownership interlocks during transitions.
 var alert=(g.fault||g.phase==='fault'||g.ac_source_unavailable?'<p role="alert">'+escapeHtml(g.reason||(g.ac_source_unavailable?'Generator is running but Source B AC is unavailable':'Generator control fault'))+'</p>':''); // Show the same equipment fault on both pages.
 if(quick)return quickControlTile(device.name||'Generator',feedback,controls,alert+equipmentFaultRecoveryMarkup('generator'),false,ownership,device.icon||'generator',device.id); // Place ownership below the explicit physical actions.
 return '<section class="sheet control auxiliary-command ac-power-control overview-generator"><div><h3 class="rail-title">'+escapeHtml(device.name||'Generator')+'</h3>'+feedback+alert+'</div>'+controls+'</section>'; // Keep the existing full Controls layout and bindings.
}
function powerFlowSolarControllers(){return installedSolarControllers().filter(function(c){return c.enabled!==false&&c.fresh===true&&deviceVisible(c.id)})} // Show connected zero-output chargers and omit records without fresh measurements.
function chargerFlowRow(markup,count,kind){return markup?'<div class="charger-row '+kind+'" style="--charger-columns:'+Math.min(3,count)+'">'+markup+'</div>':''}
function installedSolarControllers(){return configuredSolarDevices().map(function(d){var current=(state&&state.controllers||[]).find(function(c){return c.id===d.id});return current?Object.assign({},d,current,{name:d.name||current.name,icon:d.icon||current.icon,enabled:true}):Object.assign({},d,{name:d.name||d.id,enabled:true,fresh:false,health:'offline'})}).map(function(c){var d=devicePresentation(c.id);return Object.assign({},c,{name:d.name||c.name,icon:d.icon||c.icon||'solar'})})}
function devicePower(controller){return controller&&historyFinite(controller.charge_power_w)?Number(controller.charge_power_w):null}
function glyph(kind){ // Use one symbol for the AC source across all pages.
  if(kind==='shore')kind='line_power'; // Decode icons saved on older cards.
  // Frozen icon registry: every silhouette stays in a 24x24 viewBox, uses the
  // shared 1.5 stroke, and is optically fitted to the same approximately 16px frame.
  /* Frozen icon registry. Exact paths are maintained in ..\\Documents\\UI_ICON_REFERENCE.md; change only on explicit owner request. */
   var paths=Object.freeze({flame:'<path d="M13.4 2.25c.6 4.7 5.85 7.2 5.85 12.1a7.25 7.25 0 0 1-14.5 0c0-2.6 1.34-5.05 3.78-7.15-.15 1.9.5 3.2 1.48 3.97 2.67-3.12 3.56-5.47 3.39-8.92Z"/><path d="M9.1 18.1c0-1.7 1.4-3.1 2.9-4.9 1.5 1.8 2.9 3.2 2.9 4.9a2.9 2.9 0 0 1-5.8 0Z"/>', // Distinct flame for a confirmed heat request.
   io:'<rect x="3" y="4" width="18" height="16" rx="2"/><path d="M6 8h5m-2-2 2 2-2 2m9 6h-5m2-2-2 2 2 2M6 14v4m12-12v4"/>',logging:'<path d="M6 3h9l4 4v14H6zM15 3v5h4M9 12h7m-7 4h7"/>',updates:'<path d="M12 3v12m-4-4 4 4 4-4M4 15v5h16v-5"/>',devices:'<rect x="3" y="3" width="7" height="7" rx="1.5"/><rect x="14" y="3" width="7" height="7" rx="1.5"/><rect x="3" y="14" width="7" height="7" rx="1.5"/><rect x="14" y="14" width="7" height="7" rx="1.5"/>',temperature:'<path d="M10 14V5a2 2 0 0 1 4 0v9a4 4 0 1 1-4 0zM12 8v9"/><circle cx="12" cy="17" r="1"/>',ethernet:'<rect x="3" y="3" width="18" height="18" rx="3"/><path d="M6 6h12v9h-3v3H9v-3H6zM8 6v4m2.7-4v4m2.6-4v4M16 6v4"/>',phone:'<rect x="7" y="3" width="10" height="18" rx="2.5"/><path d="M10 5h4m-3 13.5h2"/>',solar:'<path d="M6 12h12l2 6H4zM10 12l-1 6m5-6 1 6M5 15h14M9 18l-1 3m7-3 1 3M6 21h12"/><circle cx="17" cy="6" r="2"/><path d="M17 2v1m0 6v1m-4-4h1m6 0h1"/>',truck:'<path d="M4 10v7h1m4 0h6m4 0h1v-6h-2l-3-4h-3v10M12 11h6m-3-4v4M8 6l-3 5h3l-1 2 3-4H8z"/><circle cx="7" cy="17" r="2"/><circle cx="17" cy="17" r="2"/>',line_power:'<path d="M7 4v8m10-8v8M4 12h16M6 12v3a6 6 0 0 0 12 0v-3M12 20v-4"/>',generator:'<path d="M4 10h11l3 3v6H4zM7 10V7h5v3m6 3h2v4h-2M7 14h3m2 0h3M7 19v2m7-2v2"/><circle cx="8" cy="16" r="1.25"/><circle cx="14" cy="16" r="1.25"/>',charger:'<rect x="5" y="7" width="14" height="14" rx="2"/><path d="M9 7V4h6v3M13 10l-4 5h3l-1 3 5-5h-3z"/>',battery:'<rect x="5" y="7" width="14" height="14" rx="2"/><path d="M9 7V4h6v3M9 14h6m-3-3v6"/>',inverter:'<rect x="4" y="5" width="16" height="14" rx="2"/><path d="M7 9h4m-4 3h1m2 0h1m2 2c1-4 3 4 4 0M7 19v2m10-2v2"/>',loads:'<path d="M8 4h8v5h4l-8 11v-7H8z"/>',bus:'<path d="M4 8h16M4 16h16M12 4v4m0 8v4"/><circle cx="4" cy="8" r="1.1"/><circle cx="20" cy="8" r="1.1"/><circle cx="4" cy="16" r="1.1"/><circle cx="20" cy="16" r="1.1"/>',transfer:'<path d="M6 4v16m12-16v16M6 8h5m2 8h5M10 6l4 4M10 18l4-4"/>',system:'<rect x="4" y="13" width="16" height="7" rx="2"/><path d="M6 13V8m12 5V8M8 6a6 6 0 0 1 8 0M10 9a3 3 0 0 1 4 0M7 17h1m3 0h1"/>'}); // Use the same Line Power identity for saved icons and energy totals.
   var opticalTransforms=Object.freeze({truck:'translate(-2.4 -4) scale(1.2 1.3)',loads:'translate(-6.67 0) scale(1.333 1)'});
   var transform=opticalTransforms[kind]||'';
   return '<svg class="icon-glyph" viewBox="0 0 24 24" aria-hidden="true"><g'+(transform?' transform="'+transform+'"':'')+'>'+(paths[kind]||paths.system)+'</g></svg>';
}
function devicePresentation(id){if(id==='_heater')return {name:'Battery heater',icon:'heater'};var role=id==='loads'?'Camper DC loads':id==='inverter'?'Inverter AC loads':'';if(role)return (id==='loads'?configuredDcLoad():configuredLocalType('Inverter')||configuredShunt(role))||{};if(id==='battery')return configuredBatteryDestination()||{};return configuredDevice(id)||{}}
function isDailyBoundary(id){return /^(_|PZEM-017|SmartShunt|dc_load_meter|inverter_load_meter)/.test(id||'')}
function additionalShuntDevices(){return configuredType('SmartShunt').filter(function(d){return !shuntIsDedicated(d.role)})} // Route each independent meter by its stable ID.
function shuntsForSection(section){return additionalShuntDevices().filter(function(d){return shuntCategory(d.role)===section})} // Use one list for charts and equipment details.
function shuntMeter(id){ // Use the assigned circuit even if the saved ID still describes a previous role.
  var device=configuredDevice(id); // Ignore disabled and removed meters.
  if(!state||!device||device.type!=='SmartShunt')return null; // Other instruments have separate readings.
  var role=shuntCircuit(device.role); // Older inverter assignments still use the AC load label.
  if(role==='Inverter DC')return configuredShunt(role)?.id===id&&state.inverter_load_meter?.enabled===true?state.inverter_load_meter:null; // Only the selected inverter shunt owns its DC input.
  if(role==='Camper DC loads')return configuredDcLoad()?.id===id?state.dc_load_meter||null:null; // A different load meter cannot supply this shunt's page.
  return (state.device_meters||[]).find(function(d){return d.id===id&&(!d.monitored_role||shuntCircuit(d.monitored_role)===role)})||null; // Other circuits carry an ID and, on current releases, their assigned role.
} // The reader owns routing. The display still checks freshness and each measured value.
function dailyRecord(id){var d=state&&state.daily_energy||{};if(d.current_day===false)return null;return (isDailyBoundary(id)?d.boundaries||[]:d.controllers||[]).find(function(v){return v.controller===id||(id==='_line_power'&&v.controller==='_shore')})} // Use the same Line Power identity for saved icons and energy totals.
function dailyWh(id){var d=dailyRecord(id);return d&&historyFinite(d.energy_wh)?Number(d.energy_wh):d&&historyFinite(d.yield_kwh)?Number(d.yield_kwh)*1000:null}
function todayEnergy(){var d=state&&state.daily_energy||{};if(d.current_day===false)d={};var solar=(d.controllers||[]).filter(function(v){return historyFinite(v.yield_kwh)});return {total_solar_wh:solar.length?solar.reduce(function(n,v){return n+Number(v.yield_kwh)*1000},0):null,battery_charge_wh:dailyWh('_battery_charge'),battery_discharge_wh:dailyWh('_battery_discharge'),dc_load_wh:dailyWh('_dc_load'),inverter_ac_load_wh:dailyWh('_inverter_ac_load'),renogy_wh:dailyWh('_renogy'),ac_charger_wh:dailyWh('_line_power'),generator_wh:dailyWh('_generator'),heater_wh:dailyWh('_heater')}} // Use the same Line Power identity for saved icons and energy totals.
function deviceDailyKey(id){ // Map a diagram device to its own current-day readings.
  if(id==='loads')return '_dc_load'; // Use the camper DC boundary.
  if(id==='inverter')return '_inverter_ac_load'; // Keep the measured inverter circuit available when only its shunt is installed.
  var d=configuredDevice(id); // Resolve the configured device before borrowing any shared energy counter.
  return d&&d.system_role===true?({Renogy:'_renogy','AC Charger':'_line_power',Generator:'_generator'}[d.type]||id):id; // Extra equipment can only show a row recorded under its own ID.
}
function batteryDayBalance(){ // Compare the two BMS energy counters for the same reporting day.
  var charged=dailyWh('_battery_charge'),discharged=dailyWh('_battery_discharge'); // Keep an absent direction distinct from a measured zero.
  var net=historyFinite(charged)&&historyFinite(discharged)?charged-discharged:null; // Subtract before display rounding.
  var direction=net===null?'':Math.abs(net)<0.5?'balanced':net>0?'in':'out'; // Avoid displaying zero Wh with a direction.
  return {charged:charged,discharged:discharged,net:net,direction:direction}; // Preserve both source readings for the visible breakdown.
}
function batteryDayText(balance){ // Use the same direction on the gauge and in equipment details.
  return balance.net===null?'Unavailable':number(Math.abs(balance.net),0,' Wh')+' '+balance.direction; // Report magnitude and direction together.
}
function deviceDailyRows(id){ // Open the relevant device's daily energy breakdown.
  var ids=id==='battery'?['_battery_charge','_battery_discharge']:[deviceDailyKey(id)]; // Show only the energy assigned to the selected device.
  return (id==='battery'?row('Net battery today',batteryDayText(batteryDayBalance())):'')+ids.map(function(key){var d=dailyRecord(key),label=key==='_battery_charge'?'Charged today':key==='_battery_discharge'?'Discharged today':'Today',value=dailyWh(key);return row(label,historyFinite(value)?number(value,0,' Wh'):'Unavailable')+(d&&d.basis==='inferred_source'?row('Energy source','Calculated contribution'):'')}).join('');
}
function deviceHoverText(id){
  var c=(state&&state.controllers||[]).find(function(v){return v.id===id}),b=state&&state.battery&&state.battery.jbd,m=id==='loads'?state&&state.dc_load_meter:id==='inverter'?state&&state.inverter_load_meter:shuntMeter(id); // A meter's hover and its page share the same source.
  var text=[],measurement=function(value,freshValue,decimals,unit){return freshValue&&historyFinite(value)?number(value,decimals,unit):'Unavailable'};
  var device=id==='loads'?configuredDcLoad():configuredDevice(id);
  if(device&&pzemType(device.type)){
    var ac=(device.type==='PZEM-017'?(state&&state.pzem_dc||[]).find(function(m){return m.id===device.id}):pzemAcReading(device.id))||{},fresh=ac.fresh===true;
    var values=['Voltage: '+measurement(ac.voltage_v,fresh,device.type==='PZEM-017'?2:1,' V'),'Current: '+measurement(ac.current_a,fresh,3,' A'),'Power: '+measurement(ac.power_w,fresh,1,' W'),'Energy: '+measurement(ac.energy_wh,fresh,0,' Wh'),'Frequency: '+measurement(ac.frequency_hz,fresh,1,' Hz'),'Power factor: '+measurement(ac.power_factor,fresh,2,'')];return (device.type==='PZEM-017'?values.slice(0,4):values).join(' | ');
  }
  if(c){if(chargerFault(c))text.push(chargerFault(c));text.push('Charge voltage: '+measurement(c.battery_voltage_v,c.fresh,2,' V'),'Charge current: '+measurement(c.charge_current_a,c.fresh,1,' A'))}
  else if(id==='battery'&&b){text.push('Voltage: '+measurement(b.voltage_v,b.fresh,2,' V'),b.fresh?batteryCurrentText(b):'Current unavailable','Net battery today: '+batteryDayText(batteryDayBalance()),'Charged today: '+(historyFinite(dailyWh('_battery_charge'))?number(dailyWh('_battery_charge'),0,' Wh'):'Unavailable'),'Discharged today: '+(historyFinite(dailyWh('_battery_discharge'))?number(dailyWh('_battery_discharge'),0,' Wh'):'Unavailable'));return text.join(' | ')}
  else if(m){var signed=device&&device.type==='SmartShunt'&&shuntIsSigned(device.role);text.push('Voltage: '+measurement(m.voltage_sense_v,m.fresh,2,' V'),'Current: '+measurement(signed?m.current_a:m.load_current_a,m.fresh,1,' A'))} // Report direction for bidirectional circuits.
  else if(configuredDevice(id)&&localEquipmentType(configuredDevice(id).type)){text.push('Voltage: Unavailable','Current: Unavailable')}
  var energy=dailyWh(deviceDailyKey(id));text.push('Today: '+(historyFinite(energy)?number(energy,0,' Wh'):'Unavailable'));return text.join(' | '); // Use the same daily record as device details.
}
