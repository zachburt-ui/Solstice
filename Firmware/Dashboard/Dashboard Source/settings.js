function cabinPolicyFields(s){ // Work even before the first inside reading.
  var room=cabinThermostatState(),ready=PREVIEW||Object.prototype.hasOwnProperty.call(s,'furnace_mode'); // Gate editing on actual controller support.
  var body='<div class="wide room-controls"><div data-cabin-current>'+cabinCurrentRows(room)+'</div>'; // Pair live comfort readings with the target and heat selector.
  if(!ready)return body+'</div><p class="wide muted">Waiting for thermostat settings.</p>'; // A pending settings response is never a saved profile.
  var mapped=PREVIEW||Object.prototype.hasOwnProperty.call(s,'furnace_do'),assigned=Number(s.furnace_do)||0; // Older versions are read-only for wiring.
  var allowed=[{value:0,label:'Unassigned'}]; // A selection is always deliberate.
  if(mapped)for(var n=1;n<=8;n++){ // Offer only unused outputs and the current mapping.
    var owner=localChannelRole('outputs',n,s),taken=(s.modular_devices||[]).some(function(d){return d.enabled!==false&&localEquipmentType(d.type)&&Number(String(d.serial||'').split(',')[1])===n}); // Include additional equipment records.
    if(n===assigned||!owner&&!taken)allowed.push({value:n,label:'RO'+n}); // The final server-side map also checks conflicts at save time.
  } // End available relay list.
  var heatMin=10,heatMax=30,increment=0.5; // Share the camper comfort range across the number, slider and step controls.
  body+='<div class="wide thermostat-setpoint">'+chargeLimitNumberField('Target (\u00b0C)','furnace_target_c',s.furnace_target_c,heatMin,heatMax,increment,false); // Preserve an unset or previously saved target.
  body+='<div class="thermostat-target-adjust"><button type="button" data-cabin-step="-'+increment+'" aria-label="Lower by half a degree">&#8722;</button>'; // Use the same change as a slider step.
  body+='<input type="range" min="'+heatMin+'" max="'+heatMax+'" step="'+increment+'" aria-label="Target temperature" data-cabin-range>'; // Restrict choices without changing the measured temperature.
  body+='<button type="button" data-cabin-step="'+increment+'" aria-label="Raise by half a degree">+</button></div></div>'; // Keep the paired adjustment beside the slider.
  var mode=s.furnace_mode||'off'; // Use the saved request even when the inside sensor is temporarily stale.
  body+='<input type="hidden" name="furnace_mode" value="'+escapeHtml(mode)+'"><div class="section-tabs thermostat-modes" role="group" aria-label="Heating mode">'; // Submit only the selected mode.
  body+=[['off','Off'],['auto','Auto'],['freeze','Freeze protection']].map(function(item){ // Use the same segmented choices as the Controls page.
    return '<button type="button" data-cabin-mode value="'+item[0]+'" aria-pressed="'+(mode===item[0])+'">'+item[1]+'</button>'; // Choosing a mode edits this draft, never the output directly.
  }).join('')+'</div></div><div class="wide room-settings"><h3>Furnace settings</h3>'; // Leave all setup on this page.
  if(mapped)body+=selectField('Furnace output','furnace_do',assigned,allowed); // Name the output where the request is managed.
  if(!mapped&&!(state&&state.thermostat&&state.thermostat.enabled))body+='<p class="wide muted">Furnace output setup needs updated firmware.</p>'; // Old firmware cannot accept an assignment.
  body+=chargeLimitNumberField('Freeze protection (\u00b0C)','furnace_freeze_c',s.furnace_freeze_c,3,10,increment,false); // This is a separate low-temperature target.
  body+=chargeLimitNumberField('Restart difference (\u00b0C)','furnace_hysteresis_c',s.furnace_hysteresis_c,0.1,125,0.1,false); // Preserve existing furnace cycling settings.
  return body+chargeLimitNumberField('Minimum on time (s)','furnace_min_on_s',s.furnace_min_on_s,1,65535,1,false)+chargeLimitNumberField('Minimum off time (s)','furnace_min_off_s',s.furnace_min_off_s,1,65535,1,false)+'</div>'; // Keep both minimum intervals with the furnace setup.
} // End thermostat fields.
function cabinCurrentRows(room){ // Show the live state separately from draft changes.
  var current=room&&room.sample&&room.sample.fresh,heating=!!(current&&room.heat_requested); // Suppress stale demand before redrawing the flame.
  var message=heating?'Heat requested':!room||!room.device?'Add an inside sensor':!current?'Reading unavailable':room.mode==='off'?'Heating off':room.demand_available?'At rest':'Heat request unavailable'; // Factory ignition is not measured.
  return '<div class="thermostat-now'+(heating?' heating':'')+'"><span class="furnace-symbol" aria-hidden="true">'+glyph('flame')+'</span><span>'+message+'</span><span class="thermostat-humidity">Humidity '+escapeHtml(current?room.sample.humidity:'\u2014')+'</span></div>'; // A neutral symbol is not an active call.
} // End demand status.
function bindCabinTarget(form){ // Keep fine controls synchronized with the one submitted value.
  var target=form.elements.furnace_target_c,mode=form.elements.furnace_mode,range=form.querySelector('[data-cabin-range]'),outlet=form.elements.furnace_do; // The relay is optional on older builds.
  if(!target||!range||!mode){var save=form.querySelector('button[type=submit]');if(save)save.disabled=true;return} // Only an unloaded profile is unavailable.
  var choices=Array.from(form.querySelectorAll('[data-cabin-mode]')); // Each choice belongs to this thermostat only.
  function allowMode(){ // Use the draft selection so a single save can enable a fully configured thermostat.
    var usable=outlet?Number(outlet.value)>0&&!!cabinThermostatState().device:!!(state&&state.thermostat&&state.thermostat.enabled); // Sensor and output must both be chosen.
    choices.forEach(function(btn){btn.disabled=!usable&&btn.value!=='off';btn.setAttribute('aria-pressed',String(btn.value===mode.value))}); // Keep Off available when a sensor is removed.
  } // End eligibility.
  choices.forEach(function(btn){btn.onclick=function(){if(btn.disabled||btn.value===mode.value)return;mode.value=btn.value;mode.dispatchEvent(new Event('change',{bubbles:true}));allowMode()}}); // Record a draft mode without bypassing the normal save path.
  if(outlet)outlet.onchange=function(){if(!Number(outlet.value)&&mode.value!=='off'){mode.value='off';mode.dispatchEvent(new Event('change',{bubbles:true}))}allowMode()};allowMode(); // Unassigning the relay never leaves an active mode behind.
  var low=Number(range.min),high=Number(range.max),step=Number(range.step); // Read the very same limits used by the displayed slider.
  function choice(value){return Math.min(high,Math.max(low,Math.round(value/step)*step))} // Keep the ends exact even for an older tenth-degree value.
  function sync(){ // Follow typed edits without changing the saved setting.
    var set=target.value!==''&&Number.isFinite(Number(target.value)); // An empty field is not a request to heat.
    target.placeholder=low+'\u2013'+high;range.hidden=false; // Show the available comfort range before setup.
    range.value=choice(set?Number(target.value):(low+high)/2).toFixed(1); // Park at the middle when no target is saved.
    if(range.setAttribute)range.setAttribute('aria-valuetext',set&&target.validity.valid?target.value+' \u00b0C':set?'Choose a temperature in range':'No target selected'); // Distinguish a parked thumb from a selected temperature.
    form.querySelectorAll('[data-cabin-step]').forEach(function(btn){ // Stop travel at both ends.
      var next=Number(range.value)+Number(btn.dataset.cabinStep); // Start from the visible thumb, including on first use.
      btn.disabled=next<low||next>high; // Keep the first and last half-degree available.
    }); // End button update.
  } // End field synchronization.
  function adjust(value){target.value=choice(value).toFixed(1);target.dispatchEvent(new Event('input',{bubbles:true}))} // Save through the existing equipment editor.
  range.oninput=function(){adjust(Number(range.value))};target.addEventListener('input',sync); // Support dragging, keys and direct entry.
  form.querySelectorAll('[data-cabin-step]').forEach(function(btn){btn.onclick=function(){adjust(Number(range.value)+Number(btn.dataset.cabinStep))}}); // Never step outside the shared range.
  sync(); // Apply the saved limits on opening.
} // End thermostat binding.
function validateCabinProfile(p){ // Mirror the accepted SD constraints before sending changes.
  var goal=p.furnace_target_c,frost=p.furnace_freeze_c,drop=p.furnace_hysteresis_c; // Preserve real zero-degree values.
  if(goal!=null&&frost!=null&&frost>goal)return 'Freeze protection cannot exceed the target.'; // Keep freeze below comfort heat.
  if(drop!=null&&[goal,frost].some(function(k){return k!=null&&k-drop<-40}))return 'Choose a smaller restart difference.'; // Require a measurable threshold.
  if(p.furnace_mode==='off')return ''; // Partial profiles can be saved with heating off.
  if(p.furnace_do!=null?!Number(p.furnace_do):!state.thermostat||state.thermostat.enabled!==true)return 'No furnace output is assigned.'; // Match the proposed mapping.
  if(!cabinThermostatState().device)return 'Add an inside sensor first.'; // Only a registered room sensor supports a heat request.
  return (p.furnace_mode==='auto'?goal:frost)==null||drop==null||!p.furnace_min_on_s||!p.furnace_min_off_s?'Set the temperature, restart difference and minimum cycle times.':''; // Never invent equipment settings.
} // End thermostat checks.
function equipmentPolicyFields(key,s){ // Construct only the selected editor, with the same fields for all entry points.
  if(key==='lineCharger'){ // One AC allowance for starts and an independent DC rating for battery protection.
    return chargeLimitNumberField('Full AC draw (A)','line_full_draw_a',s.line_full_draw_a||'',0.001,100,'any',false)+ // Never estimate AC from the DC rating.
      chargeLimitNumberField('DC output (A)','charge_limit_ac_a',s.charge_limit_ac_a||'',0,null,'any',false)+ // Preserve the fitted output until edited.
      chargeLimitNumberField('Reserve (A)','line_reserve_a',s.line_reserve_a,0,50,'any',false)+durationField('Restart delay','line_restart_ms',s.line_restart_ms,5000,3600000,false)+ // Restore only after a stable measured interval.
      '<p class="wide muted">Use the charger\u2019s maximum AC input. Appliances get priority.</p>'; // Do not use a taper-current reading.
  } // End charger fields.
  if(key==='lineMeter'){ // Only ask for a choice when the incoming current sensor is ambiguous or already assigned.
    var monitors=configuredType('PZEM-016'); // Keep the Line Power assignment visible even with just one available meter.
    var options=[{value:'',label:monitors.length===1?'Automatic':'Select monitor'}].concat(monitors.map(function(d){return {value:d.id,label:(d.name||d.id)+(d.modbus_unit_id?' · '+d.modbus_unit_id:'')}})); // Distinguish meters with the same name by their selected bus address.
    if(s.line_meter_id&&!monitors.some(function(d){return d.id===s.line_meter_id}))options.push({value:s.line_meter_id,label:'Monitor unavailable'}); // Preserve missing assignments until explicitly replaced.
    return selectField('Appliances and charger','line_meter_id',s.line_meter_id||'',options); // Supply rating remains on Line Power.
  } // End meter selection.
 if(key==='cabin')return cabinPolicyFields(s); // Keep the optional room thermostat out of general configuration.
 if(key==='battery'){ // One battery profile owns bank measurement, charging mode and low-charge policy.
  const lithium=!!s&&s.battery_chemistry==='lifepo4'; // Only an explicit saved chemistry may expose lithium-only policy fields.
  var balancePolicy='<h4 class="wide">Cell balancing</h4>'+chargeLimitNumberField('Start spread (mV)','balance_start_mv',s.balance_start_mv,1,65535,1,false)+chargeLimitNumberField('Completion spread (mV)','balance_clear_mv',s.balance_clear_mv,0,65534,1,false)+chargeLimitNumberField('Delay (seconds)','balance_delay_s',s.balance_delay_s,1,2147483,1,false)+'<p class="wide muted">A sustained cell spread requests charging to 100%. The request ends after the cells remain within the completion spread.</p>'; // Leave balancing tied to real cell data.
  var storage=selectField("Operating mode","mode",s.mode||"active",[{value:"active",label:"Active Camping"},{value:"storage",label:"Storage"}])+'<p class="wide muted">Storage uses the charging range below.</p>'+'<h4 class="wide">Storage charging</h4>'+chargeLimitNumberField('Start charging at (%)','soc_low_pct',s.soc_low_pct==null?55:s.soc_low_pct,20,90,0.1,false)+chargeLimitNumberField('Stop charging at (%)','soc_high_pct',s.soc_high_pct==null?75:s.soc_high_pct,25,95,0.1,false)+chargeLimitNumberField('Saved ceiling · reference only (%)','soc_ceiling_pct',s.soc_ceiling_pct==null?80:s.soc_ceiling_pct,27,99,0.1,false); // Preserve the configured band for lithium only.
  var shedding='<h4 class="wide">DC load protection</h4>'+chargeLimitNumberField('Turn DC loads off below (%)','critical_load_shed_soc_pct',s.critical_load_shed_soc_pct==null?5:s.critical_load_shed_soc_pct,0,95,0.1,false)+chargeLimitNumberField('Restore DC loads above (%)','critical_load_restore_soc_pct',s.critical_load_restore_soc_pct==null?15:s.critical_load_restore_soc_pct,1,100,0.1,false); // A bank meter can supply charge level independent of the BMS.
  return batteryProfileFields(s)+manufacturerFields(s)+(lithium?storage:'')+shedding+(lithium&&configuredBattery()?balancePolicy:''); // Never apply lithium-only policy to lead or custom profiles.
 } // End battery policy.
 if(key==='charging')return chargeVoltageSettingsMarkup(s)+chargeLimitSettingsMarkup(s); // Per-controller setpoints belong to the selected charger only.
 if(key==='heater'){ // The JBD heater is independent of the cabin thermostat.
  var heater='<p class="muted">Heating may continue for a few seconds after you turn it off.</p>'+checkField("Enable battery heater control","heater_control",s.heater_control!==false)+chargeLimitNumberField('Start when coldest reaches (°C)','heater_start_c',s.heater_start_c==null?5:s.heater_start_c,-40,20,0.1,false)+chargeLimitNumberField('Coldest probe target (°C)','heater_target_c',s.heater_target_c==null?(s.heater_stop_c==null?10:s.heater_stop_c):s.heater_target_c,-40,40,0.1,false)+chargeLimitNumberField('Warmest probe limit in Auto (°C)','heater_stop_c',s.heater_stop_c==null?10:s.heater_stop_c,-30,40,0.1,false)+chargeLimitNumberField('Manual heater limit (°C)','heater_max_c',s.heater_max_c==null?35:s.heater_max_c,5,60,0.1,false); // Live changes in draw supply heater estimates without a wattage setting.
    if(typeof s.charge_limit_preheat==='boolean'){ // Keep maintenance and charge assistance together on the same Battery page.
      heater+=checkField('Preheat for charging','charge_limit_preheat',s.charge_limit_preheat); // Preserve the separate Auto heater control.
      heater+=chargeLimitNumberField('Charge preheat target (\u00b0C)','charge_limit_heat_c',s.charge_limit_heat_c,10,40,0.1,false); // Use the controller's saved target even in winter.
      heater+='<p class="wide muted" data-preheat-guidance>Auto can warm cold cells before charging.</p>'; // Both temperature profiles can request heat.
    }
  return configuredBattery()?heater:''; // Never show a heater for a shunt-only bank.
 } // End heater policy.
 if(key==='inverter'){ // Keep the switch type, automatic control and battery limits on the same page.
  var inverterSettings=inverterRemoteSettingsMarkup(s)+'<h4 class="wide">Battery protection</h4>'+chargeLimitNumberField('Turn inverter off below (%)','inverter_cutoff_soc_pct',s.inverter_cutoff_soc_pct,0,100,0.1,false)+chargeLimitNumberField('Allow inverter restart at (%)','inverter_restart_soc_pct',s.inverter_restart_soc_pct,0,100,0.1,false)+chargeLimitNumberField('Emergency switching reserve (%)','inverter_reserve_soc_pct',s.inverter_reserve_soc_pct,0,100,0.1,false);
  return inverterSettings; // Route every inverter edit through the existing validation and save.
 } // End inverter policy.
 if(key==='temperature'){ // Cabinet temperature is separate from cabin and cell temperatures.
  var localIo=chargeLimitNumberField('Turn fan on at (°C)','fan_on_c',s.fan_on_c??'',20.0,cabinetTemperatureMax(),0.1,false)+chargeLimitNumberField('Turn fan off at (°C)','fan_off_c',s.fan_off_c??'',15.0,Math.min(75,cabinetTemperatureMax()-1.1),0.1,false); // Keep the trip and release values inside the fitted sensor range.
  return localIo; // Hardware polarity and pin assignment remain in I/O.
 } // End fan policy.
 if(key==='generator'){ // Offer generator timing only for a configured unit.
  var generator='<h4 class="wide">Generator control</h4>'+checkField("Enable automatic generator control","generator_auto",s.generator_auto===true)+checkField('Use generator running feedback','generator_feedback_enabled',s.generator_feedback_enabled!==false)+selectField("Generator interface","generator_interface",s.generator_interface==null?0:s.generator_interface,[{value:0,label:"Contact / maintained"},{value:1,label:"Pulse"},{value:2,label:"Latched"}])+'<h4 class="wide">Automatic charge targets</h4>'+checkField('Use generator-specific charge targets','generator_soc_configured',s.generator_soc_configured===true)+chargeLimitNumberField('Start at or below (%)','generator_start_soc_pct',s.generator_start_soc_pct,0,100,0.1,false)+chargeLimitNumberField('Stop at (%)','generator_recovery_soc_pct',s.generator_recovery_soc_pct,0,100,0.1,false)+'<h4 class="wide">Timing</h4>'+durationField("Start timeout","generator_start_ms",s.generator_start_ms==null?60000:s.generator_start_ms,1000,3600000,false)+durationField("Stop timeout","generator_stop_ms",s.generator_stop_ms==null?30000:s.generator_stop_ms,1000,3600000,false)+durationField("Warm-up","generator_warmup_ms",s.generator_warmup_ms==null?60000:s.generator_warmup_ms,0,3600000,false)+durationField("Cool-down","generator_cooldown_ms",s.generator_cooldown_ms==null?180000:s.generator_cooldown_ms,0,3600000,false)+durationField("Minimum runtime","generator_min_run_ms",s.generator_min_run_ms==null?600000:s.generator_min_run_ms,0,86400000,false)+durationField("Minimum off time","generator_min_off_ms",s.generator_min_off_ms==null?300000:s.generator_min_off_ms,0,86400000,false)+durationField("Restart lockout","generator_lockout_ms",s.generator_lockout_ms==null?600000:s.generator_lockout_ms,0,86400000,false);
  return generator; // Preserve the owner's saved start and stop choices.
 } // End generator policy.
 if(key==='transfer'&&s.transfer_design!=='Dual contactor')return '<h4 class="wide">Source selection</h4>'+checkField('Use output voltage to confirm transfer','ats_output_feedback',s.ats_output_feedback===true)+checkField('Transfer switch prefers the inverter','ats_a_priority',s.ats_a_priority===true)+'<h4 class="wide">Transfer timing</h4>'+durationField('Transfer grace period','ats_natural_grace_ms',s.ats_natural_grace_ms==null?1000:s.ats_natural_grace_ms,0,30000,false)+durationField('Transfer timeout','ats_transfer_timeout_ms',s.ats_transfer_timeout_ms==null?5000:s.ats_transfer_timeout_ms,500,30000,false); // Existing single-switch installations retain their selector controls.
 return ''; // No engineering timing fields for the interlocked transfer switch.
} // End shared equipment editor fields.
function networkSettingsMarkup(s){
 if(PREVIEW)s=Object.assign({},s,previewNetworkSettings);
 var current=networkStatusValues(),ethernet=s.ethernet_settings||{},hotspot=s.hotspot_settings||{};
 var hotspotMode=hotspot.enabled===true;
 var row=function(label,key){return '<div class="row"><span>'+label+'</span><b data-network-status="'+key+'">'+escapeHtml(current[key])+'</b></div>'};
 var button=function(label){return '<div class="wide settings-save"><button class="action primary" type="submit" '+(networkSavePending?'disabled':'')+'>'+label+'</button></div>'};
 var wired=configuredDevices().filter(function(d){return (d.connection||d.transport)==='Ethernet'}).sort(deviceDisplayOrder);
 var equipment=wired.map(function(d){
   var links=equipmentDirectory([d],true); // Resolve supported pages once from the current device record.
   return '<div class="hardware-item"><span class="hardware-icon">'+glyph(d.icon||'solar')+'</span><div><strong>'+
     escapeHtml(d.name||d.id)+'</strong><small>'+escapeHtml(d.address||'')+'</small></div><b data-wired-device-status="'+
     escapeHtml(d.id)+'">'+wiredDeviceStatus(d)+'</b>'+ // Keep the connection state beside the configured device.
     (links.length?'<nav class="network-device-links" aria-label="'+escapeHtml(d.name||d.id)+' pages">'+links.join('')+'</nav>':'')+'</div>'; // Place each supported device page next to its current saved address.
 }).join('');
 var manual='<fieldset class="wide settings-fields network-manual" '+(ethernet.mode==='manual'?'':'hidden')+' aria-label="Manual address">'+
  field('IP address','ethernet_ip',ethernet.ip,'')+field('Subnet mask','ethernet_subnet',ethernet.subnet,'')+
  field('Gateway','ethernet_gateway',ethernet.gateway,'Optional')+field('DNS server','ethernet_dns',ethernet.dns,'Optional')+'</fieldset>';
 return '<section class="settings-panel" data-settings-panel="network" '+(settingsSection==='network'?'':'hidden')+'><header><h3>Network</h3></header>'+ // Explain this page without exposing implementation details.
  '<section class="network-disclosure" data-phone-network hidden><h4>iPhone</h4><div data-phone-network-rows></div></section>'+ // Present uplink observations in the existing Network settings.
  '<div class="network-disclosure"><h4>Ethernet</h4>'+row('Connection','ethernet')+ // Keep Ethernet visible like the Wi-Fi editor.
   '<form id="networkEthernet" class="settings-fields network-form">'+
    selectField('IP address assignment','ethernet_mode',ethernet.mode,[{value:'dhcp',label:'Automatic'},{value:'manual',label:'Manual'}])+manual+
    button('Save Ethernet')+'</form></div>'+
  (equipment?'<div class="network-form network-disclosure"><h4>Ethernet devices</h4><div class="hardware-list">'+equipment+'</div></div>':'')+ // Show device pages before the network configuration forms.
  '<section class="network-disclosure" id="networkWifiDetails" aria-labelledby="wifiTitle"><h4 id="wifiTitle">Wi-Fi</h4>'+row('Connection','wifi')+ // Keep the primary connection controls visible at the top of Network.
   '<form id="networkWifi" class="settings-fields network-form">'+ // Reuse the existing station credentials save handler.
    field('Network name','wifi_ssid',s.wifi_ssid||'','')+field('Wi-Fi password','wifi_password','','Leave blank to keep saved password','password')+ // Retain the saved name without displaying the password.
    '<p class="wide muted">'+(hotspotMode?'Saved for when you switch to joining a network.':'Changing networks can disconnect this page.')+'</p>'+button('Save Wi-Fi')+'</form>'+ // Keep the network mode and save action clear.
  '<div class="wireless-mode">'+row('Hotspot','hotspot')+row('Internet sharing','sharing')+ // Keep Wi-Fi mode visible without a separate expansion state.
  '<form id="networkHotspot" class="settings-fields network-form">'+
   selectField('Wi-Fi mode','hotspot_mode',hotspotMode?'hotspot':'station',[
    {value:'hotspot',label:'Use Solstice hotspot'},{value:'station',label:'Join another Wi-Fi network'}])+
   '<fieldset class="wide settings-fields network-mode-fields" '+(hotspotMode?'':'hidden')+' aria-label="Hotspot settings">'+
    field('Hotspot name','hotspot_ssid',hotspot.ssid,'Network name')+
    field('Hotspot password','hotspot_password','',hotspot.password_set?'Leave blank to keep saved password':'8 to 63 characters','password')+
    selectField('Wi-Fi channel','hotspot_channel',hotspot.channel||0,[{value:0,label:'Auto'}].concat(
      Array.from({length:11},function(_,i){return {value:i+1,label:String(i+1)};})))+
    '<p class="wide muted">Phones can open Solstice and share the wired internet connection.</p>'+
   '</fieldset>'+button('Save Wi-Fi mode')+'</form>'+
  '</div></section>'+ // Keep all wireless controls together before Ethernet.
  '<div class="health-links"><a href="'+(PREVIEW?'?health=1':'/health')+'">Health and diagnostics</a><a href="'+(PREVIEW?'?directory=1':'/pages')+'">All pages</a></div>'+ // Keep the full read-only reports one step away from Network settings.
  '</section>';
}
function settingsView(){
  if(settingsLoadError)return sectionTitle('','Settings','')+'<section class="sheet"><h3>Settings could not load</h3><p>'+escapeHtml(settingsLoadError)+'</p><button class="action" id="retrySettings" type="button">Try again</button></section>';
  if((!PREVIEW&&!savedSettingsReady)||!Array.isArray(settings&&settings.modular_devices))return sectionTitle('','Settings','')+'<section class="sheet"><p role="status">Loading settings...</p></section>';
  var s=settings||{};if(PREVIEW)s=Object.assign({balance_start_mv:15,balance_clear_mv:5,balance_delay_s:60},s);
  var paired=s.transfer_design==='Dual contactor'; // Keep legacy-only choices away from the paired installation.
  var names=ioRoleNames(s); // Show the same role descriptions as the live terminal view.
  var outputKeys=['inverter_do','ats_transfer_assist_do','ac_charger_do','camper_dc_do','fan_do','renogy_do','generator_do','spare_do']; // Keep the saved key for every editable role.
  var inputs=['source_a_di','source_b_di','camper_ac_di','ats_position_a_di','ats_position_b_di','vehicle_power_di','generator_feedback_di','spare_di1','spare_di2']; // Include both spare assignments in the saved form.
  var contacts=paired?['inverter_contactor_do','line_power_contactor_do'].map(function(key){ // Display protected assignments with the other relay outputs.
   var n=Number(s[key]);return row(names[key],n>0&&n<=8?'RO'+n:'Unassigned'); // Never invent a relay for a missing assignment.
  }).join(''):''; // Legacy switching has no contactor pair.
  var outputMap='<h4 class="wide">Relay outputs</h4>'+(s.furnace_do?'<div class="wide rows">'+row('Furnace','RO'+Number(s.furnace_do))+'</div>':'')+(paired?'<div class="wide rows">'+contacts+'</div>':'')+outputKeys.map(function(key){ // Keep the normal save action and the fixed pair separate.
   if(paired&&key==='ats_transfer_assist_do')return ''; // The legacy assist has been removed.
   var polarityKey=['ats_transfer_assist_do','ac_charger_do','camper_dc_do','fan_do','generator_do'].includes(key)?key.slice(0,-3)+'_active_high':''; // Retain the hardware-supported output polarities only.
    return wiringPair(names[key],key,s[key],'Output',polarityKey,s[polarityKey]!==false); // Energizing the relay connects COM to NO.
  }).join(''); // End of output assignment fields.
  var relayLabels='<h4 class="wide">Relay labels</h4>'+Array.from({length:8},function(_,i){ // Show a role beside every optional custom label.
   var n=i+1,role=localChannelRole('outputs',n,s); // Describe the saved form instead of the last screen's edit.
   return field('RO'+n+' · '+(role?role.name:'Unassigned'),'ro'+n+'_name',s['ro'+n+'_name']||'','Optional'); // Preserve user-defined aliases.
  }).join(''); // End of alias fields.
  var inputMap='<h4 class="wide">Digital inputs</h4>'+inputs.map(function(key,i){ // Reuse the same identity for both signal and polarity.
   var label=key.startsWith('spare_di')?'Spare input '+key.slice(-1):names[key]; // Keep both spare assignments directly editable.
    var keyForInput=key.endsWith('_di')?key.slice(0,-3)+'_active_low':''; // Spare inputs have no equipment action.
    return wiringPair(label,key,s[key],'Input',keyForInput,s[keyForInput]===true); // Show the external voltage condition.
  }).join(''); // End of digital assignments.
  var acIo=outputMap+inputMap+relayLabels; // Each channel and polarity is edited once, with labels at the end.
  var historyRecording=boundedNumberField("Record every (seconds)","logging_interval_s",s.logging_interval_s==null?60:s.logging_interval_s,10,3600,"seconds")+boundedNumberField("Keep free on the SD card (MiB)","logging_reserve_mib",s.logging_reserve_mib==null?512:s.logging_reserve_mib,16,4096,"MiB")+'<p class="muted">Keep recorded days until space is needed. Solstice removes the oldest completed records only when needed to keep this amount of space free on the memory card.</p>';

  var sections=[['network','Network','Ethernet, Wi-Fi and device pages'],['devices','Devices','Equipment and connections'],['io','Wiring','Relay and input connections'],['logging','Recording','History and SD storage'],['updates','Software Update','Firmware and dashboard']]; // Preserve the Settings directory.

  if(!sections.some(function(item){return item[0]===settingsSection}))settingsSection='devices'; // Empty or migrated settings still land on Devices.
  var groups='<section class="settings-panel" data-settings-panel="devices" '+(settingsSection==='devices'?'':'hidden')+'>'+hardwareRegistry(s)+'</section>'+settingsGroup('io','Wiring',acIo)+settingsGroup('logging','Recording',historyRecording); // Keep device records, wiring and recording separate.
  var families=[['Connections',['devices','network']],['System',['io','logging','updates']]]; // Keep the original two groups.
  var navigation='<nav class="settings-navigation" aria-label="Settings sections"><input class="settings-search" id="settingsSearch" type="search" placeholder="Search settings" aria-label="Search settings"><button type="button" class="sheet feature-hero settings-system-hero" data-settings-category="devices"><div class="feature-lead"><span class="concept-orb">'+glyph('system')+'</span><span class="feature-copy"><strong>Solstice System</strong><small>Add or manage devices</small></span><span class="feature-arrow" aria-hidden="true">›</span></div></button><div class="settings-categories">'+families.map(function(family){ // Describe the destination without implying a connection status.
    var buttons=family[1].map(function(id){var entry=sections.find(function(section){return section[0]===id}),title=entry[1],selected=settingsSection===id; // Keep the names identical in the list and detail.
      return '<button type="button" data-settings-category="'+id+'" class="settings-category '+(selected?'selected':'')+'" aria-pressed="'+selected+'"><span class="settings-symbol" aria-hidden="true">'+glyph(({network:'ethernet',devices:'devices',io:'io',logging:'logging',updates:'updates'})[id])+'</span><span class="settings-row-text"><strong>'+escapeHtml(title)+'</strong><small>'+escapeHtml(entry[2])+'</small></span></button>'; // Native buttons support touch and keyboard activation.
    }).join(''); // Complete one group.
    return '<section class="settings-family"><h4>'+family[0]+'</h4><div>'+buttons+'</div></section>'; // Give each group a shared surface.
  }).join('')+'</div><p id="settingsEmpty" role="status" hidden>No matching settings</p></nav>'; // Explain an empty search.
  var updates='<section class="settings-panel" data-settings-panel="updates" '+(settingsSection==='updates'?'':'hidden')+'>'+firmwareUpdatePanel()+'</section>';
  return sectionTitle('', 'Settings','')+'<p class="draft-notice" id="draftNotice" hidden>Unsaved changes</p><p id="settingsNotice" role="status" aria-live="polite">'+escapeHtml(settingsNotice)+'</p><div class="settings-layout'+(settingsIndexOpen?' show-index':'')+'">'+navigation+'<div class="settings-content"><button class="settings-back" id="allSettings" type="button">All settings</button>'+networkSettingsMarkup(s)+'<form class="sheet settings-form" id="settingsForm" novalidate '+(settingsSection==='updates'||settingsSection==='network'?'hidden':'')+'>'+groups+'<div class="settings-save" id="settingsSave" data-draft-label="Unsaved changes" '+((settingsSection==='devices')?'hidden':'')+'><button class="action primary" type="submit">Save changes</button></div></form>'+updates+'</div></div>';
}
