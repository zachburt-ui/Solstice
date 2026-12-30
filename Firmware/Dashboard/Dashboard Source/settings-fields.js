function field(label,name,value,placeholder,type,disabled){var inputType=type==="number"?"number":type==="password"?"password":"text";return '<div class="field"><label for="'+name+'">'+escapeHtml(label)+'</label><input id="'+name+'" name="'+name+'" type="'+inputType+'" value="'+escapeHtml(value==null?"":value)+'" placeholder="'+escapeHtml(placeholder||"")+'" '+(disabled?"disabled":"")+'></div>'}
function durationField(label,name,value,minMs,maxMs,disabled){return '<div class="field"><label for="'+name+'">'+escapeHtml(label)+' (seconds)</label><input id="'+name+'" name="'+name+'" type="number" min="'+(minMs/1000)+'" max="'+(maxMs/1000)+'" step="0.001" data-milliseconds="true" value="'+escapeHtml(value==null?'':value/1000)+'" '+(disabled?'disabled':'')+'></div>'} // Display saved durations in seconds while retaining their exact millisecond precision.
function boundedNumberField(label,name,value,min,max,unit){return '<div class="field"><label for="'+name+'">'+escapeHtml(label)+'</label><input id="'+name+'" name="'+name+'" type="number" min="'+min+'" max="'+max+'" step="1" value="'+escapeHtml(value==null?"":value)+'"><small>Choose '+min+' to '+max+' '+escapeHtml(unit)+'.</small></div>'}
function validateInverterSocSettings(s){
  var values=[s.inverter_reserve_soc_pct,s.inverter_cutoff_soc_pct,s.inverter_restart_soc_pct];
  if(values.every(function(v){return v==null}))return '';
  return values.every(historyFinite)&&Number(values[0])>=0&&Number(values[0])<=Number(values[1])&&Number(values[1])<Number(values[2])&&Number(values[2])<=100?'':'Inverter percentages must satisfy reserve <= cutoff < restart, within 0 to 100%.';
}
function validateGeneratorSocSettings(s){
  if(s.generator_soc_configured!==true)return '';
  var low=s.generator_start_soc_pct,high=s.generator_recovery_soc_pct;
  return !historyFinite(low)||!historyFinite(high)||Number(low)<0||Number(high)>100||Number(low)>=Number(high)?'Generator charge targets must be between 0 and 100%, with start below recovery.':'';
}
function batteryProfileFields(s){ // Keep chemistry and measurement selection together on the Battery form.
  var supported=PREVIEW||Object.prototype.hasOwnProperty.call(s||{},'battery_chemistry'); // Older controllers must show a clear capability boundary.
  if(!supported)return '<h4 class="wide">Battery profile</h4><p class="wide muted">Battery profile selection is unavailable on this controller version.</p>'; // Never invent a saved profile field.
  var options=[{value:'auto',label:'Automatic selection'},{value:'voltage_only',label:'Voltage only'}]; // These are the only general measurement choices.
  configuredDevices().filter(function(d){return d.type==='JBD'||d.type==='SmartShunt'&&d.role==='Battery bank'}).forEach(function(d){options.push({value:d.id,label:(d.name||d.id)+' · '+d.type})}); // List real enabled bank instruments by stable ID.
  return '<h4 class="wide">Battery profile</h4>'+selectField('Chemistry','battery_chemistry',s.battery_chemistry||'lifepo4',[{value:'lifepo4',label:'LiFePO4'},{value:'flooded',label:'Flooded lead-acid'},{value:'agm',label:'AGM'},{value:'gel',label:'Gel'},{value:'custom',label:'Custom'}])+field('Capacity (Ah)','battery_capacity_ah',s.battery_capacity_ah==null?0:s.battery_capacity_ah,'0 if unknown','number')+selectField('Measurement source','battery_monitor_id',s.battery_monitor_id||'auto',options)+'<p class="wide muted">Voltage only hides current and charge level. Automatic storage charging and balancing require LiFePO4.</p>'; // Do not add chemistry-specific charge voltages here.
}
var bankProfileKeys=['max_v','resume_v','absorption_v','float_v','mv_c','charged_v','tail_a','seconds','days']; // Keep every optional manufacturer setting together.
function manufacturerFields(s){ // One inline form with the same numeric fields as other Solstice equipment.
  if(!PREVIEW&&!Object.prototype.hasOwnProperty.call(s,'bank_profile_kind'))return ''; // Do not advertise unsavable fields on an earlier release.
  function entry(label,key,min,max,step){var name='bank_profile_'+key;return chargeLimitNumberField(label,name,s[name]||'',min,max,step,false)} // Empty fields have no invented manufacturer value.
  return '<h4 class="wide">Charge profile</h4><p class="wide muted">Use whole-bank values from the battery maker at 25 \u00b0C. Leave empty to use charger settings.</p>'+ // No automatic writes to the attached chargers.
    entry('Maximum (V)','max_v',0,327.67,0.01)+entry('Resume below (V)','resume_v',0,327.67,0.01)+ // A configured profile needs both limits.
    entry('Absorption (V)','absorption_v',0,327.67,0.01)+entry('Float (V)','float_v',0,327.67,0.01)+ // Float is optional and never guessed.
    entry('Temperature adjustment (mV/\u00b0C)','mv_c',-99999,null,0.01)+ // Apply the coefficient to an actual cell temperature only.
    '<h4 class="wide">Full charge detection</h4><p class="wide muted">Use voltage and taper current together for the whole interval.</p>'+ // This is independent of the percentage target.
    entry('Charged voltage (V)','charged_v',0,327.67,0.01)+entry('Tail current (A)','tail_a',0,null,0.01)+entry('Hold for (seconds)','seconds',0,65535,1)+ // Settings come from the battery maker.
    (s.battery_chemistry==='lifepo4'?entry('Storage charge interval (days)','days',0,65535,1):''); // No lithium maintenance cycle on other types.
} // End inline charger profile.
function profileSubmission(form,body,s){ // Submit a complete validated curve only when the owner has changed one of its values.
  var names=bankProfileKeys.map(function(k){return 'bank_profile_'+k}),different=body.battery_chemistry&&body.battery_chemistry!==s.battery_chemistry; // Never attach one profile's values to another.
  var changed=names.some(function(key){var field=form.elements[key];return field&&Number(field.value||0)!==Number(s[key]||0)}); // A cleared numeric entry is an intentional zero.
  names.forEach(function(key){delete body[key]}); // A save to other battery fields must not rewrite manufacturer data.
  if(!changed)return ''; // Let the user change chemistry without touching its curve.
  if(different)return 'Save the current profile before changing battery type.'; // Keep the existing draft visible for correction.
  body.bank_profile_kind=s.battery_chemistry; // The controller rejects a different live type.
  names.forEach(function(key){var input=form.elements[key];body[key]=input?Number(input.value||0):0}); // Supply every value, including cleared optional ones.
  if(names.every(function(k){return body[k]===0}))return ''; // Permit explicit removal of this profile.
  if(!(body.bank_profile_resume_v>0&&body.bank_profile_resume_v<body.bank_profile_absorption_v&&body.bank_profile_absorption_v<=body.bank_profile_max_v&&body.bank_profile_float_v<=body.bank_profile_absorption_v))return 'Set resume below absorption and absorption at or below maximum. Float cannot exceed absorption.'; // Match card validation.
  if((body.bank_profile_charged_v||body.bank_profile_tail_a||body.bank_profile_seconds||body.bank_profile_days)&&!(body.bank_profile_charged_v>body.bank_profile_resume_v&&body.bank_profile_charged_v<=body.bank_profile_absorption_v&&body.bank_profile_tail_a>0&&body.bank_profile_seconds>0))return 'Set a charged voltage above resume and up to absorption, a tail current and a hold time.'; // No false full-charge claim.
  return ''; // Every entered value can be checked against readback.
} // End profile preparation.
function bankCeiling(s){ // Keep the charger edit form within both saved ceilings.
  var a=Number(s.battery_charge_max_v)||0,b=Number(s.bank_profile_max_v)||0;return a&&b?Math.min(a,b):a||b; // No guessed value can authorize writing to a charger.
} // End edit ceiling.
function validateBalanceSettings(s){
  if(['balance_start_mv','balance_clear_mv','balance_delay_s'].every(function(k){return s[k]==null}))return '';
  var start=Number(s.balance_start_mv),clear=Number(s.balance_clear_mv),delay=Number(s.balance_delay_s);
  return Number.isInteger(start)&&start>=1&&start<=65535&&Number.isInteger(clear)&&clear>=0&&clear<start&&Number.isInteger(delay)&&delay>=1&&delay<=2147483?'':'Use whole numbers for balance settings, with completion spread below start spread and a positive delay.';
}
function chargeLimitSettingsAvailable(s){return !!(s&&typeof s.charge_limit_configured==='boolean'&&typeof s.charge_limit_override_manual==='boolean'&&historyFinite(s.charge_limit_a)&&historyFinite(s.charge_limit_recovery_a)&&Number.isInteger(s.charge_limit_min_off_ms)&&s.charge_limit_min_off_ms>=0&&s.charge_limit_min_off_ms<=2147483647)}
function validateChargeLimitSettings(s){if(!chargeLimitSettingsAvailable(s))return 'Charge-current ceiling settings are unavailable or invalid.';if(!s.charge_limit_configured)return s.charge_limit_override_manual===false&&s.charge_limit_a===0&&s.charge_limit_recovery_a===0&&s.charge_limit_min_off_ms===0?'':'Unconfigured charge-current ceiling values must be false, false, 0, 0, and 0.';return Number(s.charge_limit_a)>0&&Number(s.charge_limit_recovery_a)>=0&&Number(s.charge_limit_recovery_a)<Number(s.charge_limit_a)&&Number.isInteger(s.charge_limit_min_off_ms)&&s.charge_limit_min_off_ms>=1&&s.charge_limit_min_off_ms<=2147483647?'':'Enter a positive current limit, a recovery current from zero up to but not including the limit, and a positive minimum pause.'}
function chargeLimitNumberField(label,name,value,min,max,step,disabled){return '<div class="field"><label for="'+name+'">'+escapeHtml(label)+'</label><input id="'+name+'" name="'+name+'" type="number" min="'+min+'" '+(max==null?'':'max="'+max+'" ')+'step="'+step+'" value="'+escapeHtml(value==null?'':value)+'" '+(disabled?'disabled':'')+'></div>'}
function checkField(label,name,checked,disabled,spoken){ // Use the same physical switch for all true or false settings.
 var identity=spoken?' aria-label="'+escapeHtml(spoken)+'"':''; // Clarify short repeated polarity labels for each assigned device.
 return '<label class="row wide" for="'+name+'"><span>'+escapeHtml(label)+'</span><input id="'+name+'" name="'+name+'" type="checkbox" role="switch" '+(checked?"checked":"")+' '+(disabled?"disabled":"")+identity+'></label>'; // Keep native submit and focus behavior.
} // Match the command track and minimum hit area.
function selectField(label,name,value,options,disabled){return '<div class="field"><label for="'+name+'">'+escapeHtml(label)+'</label><select id="'+name+'" name="'+name+'" '+(disabled?"disabled":"")+'>'+options.map(function(o){return '<option value="'+escapeHtml(o.value)+'" '+(String(o.value)===String(value)?"selected":"")+'>'+escapeHtml(o.label)+'</option>'}).join("")+'</select></div>'}
function channelField(label,name,value,fallback,kind){ // Match the markings at the wiring terminals throughout setup.
  var prefix=kind==='Input'?'DI':'RO',options=[{value:0,label:'None'}]; // Unassigned is distinct from terminal 1.
  for(var n=1;n<=8;n++)options.push({value:n,label:prefix+n}); // Use the same names as Controls.
  return selectField(label,name,value==null?fallback:value,options); // Preserve the saved channel on edit.
}
function wiringMessage(message){ // Describe existing controller errors using the names on the Wiring screen.
  if(message==='I/O polarity values require true or false')return 'Choose the polarity for each assigned terminal.'; // Keep the transport format out of user messages.
  if(message==='The selected output must have a confirmed off state before assigning it or changing its polarity.')return 'Wait for the relay to turn off before changing its polarity.'; // Keep the controller's release check intact.
  return String(message).replace('Unassign an output before reversing its polarity.','Set the relay to None and save before changing its polarity.'); // Preserve other faults and any channel-specific reason.
}
function wiringPair(label,name,channel,kind,key,normal){ // Map the saved board convention to what the owner connects.
  var socket=channelField(label,name,channel,0,kind); // Keep fixed wiring and spare terminals free of unused choices.
  var caption='Polarity'; // Use the same field name for every configurable terminal.
  var choices=['Active high','Active low']; // True means voltage at a DI terminal or an energized RO, including the input board's inversion.
  var connection=key?selectField(caption,key,String(normal),[{value:'true',label:choices[0]},{value:'false',label:choices[1]}]):''; // Retain both standard and reversed wiring.
  if(connection)connection=connection.replace('<select ','<select data-wiring-sense aria-label="'+escapeHtml(label+' · '+caption)+'" '); // Tie repeated field names to the equipment.
  return '<div class="wide channel-assignment">'+socket+connection+'</div>'; // Place each choice alongside the matching terminal.
}
function validateIoAssignments(values){ // Reserve contactor outputs even when the editable form omits them.
 var wiring=typeof settings==='object'&&settings||{}; // Work with older installations without a transfer profile.
 values=Object.assign({inverter_contactor_do:wiring.inverter_contactor_do,line_power_contactor_do:wiring.line_power_contactor_do},values); // Keep the original form draft unchanged.
 var groups=[["inverter_contactor_do","line_power_contactor_do","inverter_do","ats_transfer_assist_do","ac_charger_do","camper_dc_do","fan_do","renogy_do","generator_do","spare_do","furnace_do"],["source_a_di","source_b_di","camper_ac_di","ats_position_a_di","ats_position_b_di","vehicle_power_di","generator_feedback_di","spare_di1","spare_di2"]];for(var g=0;g<groups.length;g++){var used={};for(var i=0;i<groups[g].length;i++){var key=groups[g][i];if(values[key]==null)continue;var n=Number(values[key]);if(!Number.isInteger(n)||n<0||n>8)return "Choose None or a channel from 1 to 8.";if(n&&used[n])return (g?"Input ":"Output ")+n+" is assigned more than once.";if(n)used[n]=true}}return ""}
function segment(target,value,label,selected,operation,disabled,current){return '<button type="button" data-command-target="'+escapeHtml(target)+'" data-command-operation="'+escapeHtml(operation||'set')+'" data-command-value="'+escapeHtml(value)+'" aria-pressed="'+(selected===true)+'" '+(current?'aria-current="true" ':'')+(disabled?'disabled':'')+' class="'+(selected?"selected":"")+'">'+escapeHtml(label)+'</button>'} // Confirmed supply and manual demand have distinct semantics.
 var settingsSection='devices', settingsIndexOpen=true; // Open on the saved directory.
function settingsGroup(id,title,body){var content=body;return '<section class="settings-panel" data-settings-panel="'+escapeHtml(id)+'" '+(settingsSection===id?'':'hidden')+'><header><h3>'+escapeHtml(title)+'</h3></header><div class="settings-fields">'+content+'</div></section>'} // Keep Battery profile fields in the existing Battery panel and save form.
function selectSettingsSection(id){
 var panels=Array.from(document.querySelectorAll('.settings-layout [data-settings-panel]'));if(!panels.some(function(panel){return panel.dataset.settingsPanel===id}))return;
 settingsSection=id;panels.forEach(function(panel){panel.hidden=panel.dataset.settingsPanel!==id});
 document.querySelectorAll('[data-settings-category]').forEach(function(button){var selected=button.dataset.settingsCategory===id;button.classList.toggle('selected',selected);button.setAttribute('aria-pressed',String(selected))});
 var form=q('#settingsForm'),save=q('#settingsSave');if(form)form.hidden=id==='updates'||id==='network';if(save)save.hidden=id==='devices';
}
var inverterRemoteModes=['unconfigured','maintained','pulse_toggle'];
function inverterRemoteSnapshot(){return state&&state.inverter_remote&&typeof state.inverter_remote==='object'?state.inverter_remote:null}
function inverterRemoteInterfaceLocked(){var remote=inverterRemoteSnapshot();return !!(remote&&(remote.pulse_active===true||remote.pulse_waiting_feedback===true||remote.output_active===true))}
function inverterRemoteModeLabel(mode){return mode==='maintained'?'Maintained contact':mode==='pulse_toggle'?'Pulse-toggle contact':mode==='unconfigured'?'Unconfigured':'Unknown'}
function inverterRemoteSettingsAvailable(s){var timeoutOk=Number.isInteger(s&&s.inverter_remote_feedback_timeout_ms)&&s.inverter_remote_feedback_timeout_ms>=0&&s.inverter_remote_feedback_timeout_ms<=2147483647||PREVIEW&&s&&s.inverter_remote_feedback_timeout_ms===null;return !!(s&&timeoutOk&&inverterRemoteModes.indexOf(s.inverter_remote_mode)>=0&&typeof s.inverter_remote_auto_soc==='boolean'&&Number.isInteger(s.inverter_remote_pulse_ms)&&s.inverter_remote_pulse_ms>=0&&s.inverter_remote_pulse_ms<=2147483647)}
function validateInverterRemoteSettings(s){if(!inverterRemoteSettingsAvailable(s))return 'Inverter remote settings are unavailable or invalid.';var timeout=s.inverter_remote_feedback_timeout_ms;if(s.inverter_remote_mode==='unconfigured'&&(s.inverter_remote_auto_soc||timeout!==0))return 'Turn off Auto and set the startup limit to zero when no switch is selected.';if(s.inverter_remote_mode!=='unconfigured'&&(!Number.isInteger(timeout)||timeout<=0))return 'Configured inverter modes require a positive feedback timeout.';if(s.inverter_remote_mode==='pulse_toggle'&&s.inverter_remote_pulse_ms<=0)return 'Pulse-toggle mode requires a pulse duration greater than zero.';return ''}
function inverterRemoteSettingsMarkup(s){
 var inverter=configuredLocalType('Inverter');if(!inverter)return '<h4 class="wide">Power control</h4><p class="wide muted">Configure an Inverter device before choosing its remote interface.</p>';
 if(!inverterRemoteSettingsAvailable(s))return '<h4 class="wide">Power control</h4><p class="wide muted">Inverter remote settings are unavailable from the controller.</p>';
 var locked=inverterRemoteInterfaceLocked(),mode=s.inverter_remote_mode,pulseHidden=mode!=='pulse_toggle',timeout=s.inverter_remote_feedback_timeout_ms; // Use the selected switch to control the applicable fields.
 var modeField=selectField('Power switch','inverter_remote_mode',mode,[{value:'unconfigured',label:'Not set up'},{value:'maintained',label:'On/off switch'},{value:'pulse_toggle',label:'Push button'}],locked);
 var pulseField='<div class="field wide" id="inverterRemotePulseField" '+(pulseHidden?'hidden':'')+'><label for="inverter_remote_pulse_ms">Button press length (seconds)</label><input id="inverter_remote_pulse_ms" name="inverter_remote_pulse_ms" type="number" min="0" max="2147483.647" step="0.001" data-milliseconds="true" value="'+(s.inverter_remote_pulse_ms/1000)+'" '+(locked?'disabled':'')+'><small></small></div>',timeoutField='<div class="field wide"><label for="inverter_remote_feedback_timeout_ms">Start timeout (seconds)</label><input id="inverter_remote_feedback_timeout_ms" name="inverter_remote_feedback_timeout_ms" type="number" min="0" max="2147483.647" step="0.001" data-milliseconds="true" value="'+(Number.isInteger(timeout)?timeout/1000:'')+'" '+(locked?'disabled':'')+'></div>';
 var autoDisabled=mode==='unconfigured'; // Auto needs a selected interface. Live output checks still govern wiring edits.
 return '<h4 class="wide">Power control</h4>'+modeField+pulseField+timeoutField+checkField('Allow automatic inverter control','inverter_remote_auto_soc',s.inverter_remote_auto_soc,autoDisabled); // Keep setup and ownership together without a second switch for the same decision.
}
function inverterRemoteStatusMarkup(inverter){
 var remote=inverterRemoteSnapshot();if(!inverter)return '';
 var mode=remote?inverterRemoteModeLabel(remote.mode):'Unknown',target=remote&&typeof remote.target_on==='boolean'?(remote.target_on?'On':'Off'):'Unknown',output=remote&&typeof remote.output_active==='boolean'?(remote.output_active?'Active':'Inactive'):'Unknown',fresh=remote&&typeof remote.feedback_fresh==='boolean'?(remote.feedback_fresh?'Fresh':'Not fresh'):'Unknown',ac=remote&&typeof remote.ac_present==='boolean'?((remote.feedback_fresh===true?'Fresh · ':'Not fresh · Last value: ')+(remote.ac_present?'Present':'Not present')):'Unknown',pulse=remote?(remote.pulse_active===true?'Active':remote.pulse_waiting_feedback===true?'Waiting for feedback':remote.pulse_active===false?'Inactive':'Unknown'):'Unknown',timeout=remote&&Number.isInteger(remote.feedback_timeout_ms)?remote.feedback_timeout_ms:null,timedOut=remote&&typeof remote.feedback_timed_out==='boolean'?(remote.feedback_timed_out?'Timed out':'No timeout reported'):'Unknown';
 return '<div class="wide rows inverter-remote-status"><h4>Current inverter interface status</h4>'+row('Interface',mode)+row('Automatic source control',remote&&typeof remote.automatic_soc==='boolean'?(remote.automatic_soc?'On':'Off'):'Unknown')+row('Requested target',target)+row('Output readback',output)+row('Feedback freshness',fresh)+row('AC-present feedback',ac)+row('Pulse',pulse)+row('Feedback timeout',timeout===null?'Unknown':number(timeout,0,' ms'))+row('Feedback timeout status',timedOut)+(remote&&remote.reason?row('Reason',remote.reason):'')+'</div>';
}
function validChargeVoltages(v){
  if(!v.charge_voltage_enabled&&!v.charge_pause_v&&!v.charge_resume_v)return true;
  return [v.charge_pause_v,v.charge_resume_v].every(function(n){return typeof n==='number'&&Number.isFinite(n)&&n>0&&n<=327.67&&Math.abs(n*100-Math.round(n*100))<0.00001})&&v.charge_resume_v<v.charge_pause_v&&v.charge_pause_v<=v.battery_charge_max_v;
}
function chargerProfileRows(c){
  var id=escapeHtml(c.id),bounds=chargerProfileBounds(c); // The page heading already names this charger.
  var rows=['absorption','float'].map(function(field){
    var value=c[field+'_setting_v'],known=c.fresh&&historyFinite(value),label=field==='absorption'?'Absorption':'Float';
    var key='charger-'+id+'-'+field;
    return '<div class="field"><label for="'+key+'">'+label+' (V)</label><input id="'+key+'" type="number" required min="'+bounds.min+'" max="'+bounds.max+'" step="0.01" data-charge-profile="'+id+'" data-charge-field="'+field+'" data-readback="'+(known?Number(value).toFixed(2):'')+'" '+(known?'value="'+Number(value).toFixed(2)+'"':'placeholder="Unavailable" disabled')+'></div>'; // Track changes against the measured register, with one page save.
  }).join('');
  var preset=c.charge_preset||{},smart=c.kind==='SmartSolar30';
  var presetButton=smart?'<button class="button secondary" type="button" data-charge-preset="'+id+'" '+(preset.type===255&&!preset.pending?'hidden ':'')+(c.fresh&&preset.type&&(!preset.pending||preset.restoring)?'':'disabled')+'>'+(preset.restoring?'Restore rotary preset':'Enable voltage editing')+'</button>':'';
  return presetButton+rows+'<div class="wide muted" role="status" data-profile-result="'+id+'"></div>'; // Show each device's actual values once, without echoing unrelated bank targets.
}
function chargerProfileBounds(c){
  var min=Number(c&&c.voltage_setting_min_v)||0.01,max=Number(c&&c.voltage_setting_max_v)||327.67;
  return {min:min,max:Math.min(max,bankCeiling(settings)||327.67)};
}
function chargeGuardReading(){ // The independent switch has no editable threshold or bypass.
 var b=state&&state.battery&&state.battery.jbd||{},guard=state&&state.charge_voltage&&state.charge_voltage.backstop; // Read from the current controller only.
 if(stateLoadError||!guard||!b.fresh||!historyFinite(b.voltage_v))return 'Unavailable'; // Do not represent old measurements as active protection.
 if(guard.pending)return 'Checking charge switch'; // Wait for the next independent battery read.
 if(b.charge_fet===false&&guard.charge_wait)return guard.charge_wait; // Explain recovery using the live guard.
 if(guard.holding)return b.charge_fet===false?'Charging blocked':'Stop unconfirmed'; // A command alone is insufficient.
 if(b.charge_fet===false)return 'Charge switch off'; // Never attribute a manual stop to the guard.
 if(Number(b.voltage_v)>14.60)return 'Above limit · Check battery'; // Report an exceeded pack cutoff independently of the cell measurements.
 if(guard.cell_limit_mv&&b.cells_fresh!==true)return 'Cell readings unavailable'; // An advertised cell cutoff needs current cell readings before reporting a normal condition.
 if(guard.cell_high===true)return 'Cell above limit · Check battery'; // Preserve the independent high-cell result even below the pack cutoff.
 return 'Within limit'; // Fresh pack and supported cell checks are both below their cutoffs.
}
function chargeCutoffRows(){ // Keep the fixed pack cutoff visible on every controller and add the group limit only when reported.
 var guard=state&&state.charge_voltage&&state.charge_voltage.backstop||{},cellLimit=Number(guard.cell_limit_mv); // Older controllers omit the cell threshold rather than advertising a default.
 var rows=row('Pack cutoff','Above 14.60 V'); // The pack limit is fixed and applies to the pack-only case.
 if(Number.isFinite(cellLimit)&&cellLimit>0)rows+=row('Highest group cutoff',number(cellLimit/1000,3,' V')+' or higher'); // Name the capable-controller limit by the highest fresh group it protects.
 return rows; // Do not invent group wording or a threshold when the controller did not report one.
}
function chargeVoltageSettingsMarkup(s){
  var b=batteryBankReadings()||{}; // Show the same selected monitor used by the charge policy.
  return '<h4 class="wide">Battery charge voltages</h4><div class="wide rows" id="charge-pack-meter">'+row('Bank voltage',b.fresh&&historyFinite(b.voltage_v)?number(b.voltage_v,2,' V'):'Unavailable')+'</div>'+
    (configuredBattery()?'<div class="wide rows" id="charge-guard-meter">'+row('Overvoltage protection',chargeGuardReading())+chargeCutoffRows()+'</div>':'')+ // Only a configured BMS can report protection.
    '<p class="wide muted">Turning off charger limits prevents automatic restart.</p>'+ // Describe the effect without transport details.
    chargeLimitNumberField('Battery manufacturer maximum (V)','battery_charge_max_v',s.battery_charge_max_v||'',0.01,327.67,0.01,false)+
    checkField('Use battery voltage limits','charge_voltage_enabled',s.charge_voltage_enabled)+
    chargeLimitNumberField('Pause charging at (V)','charge_pause_v',s.charge_pause_v||'',0.01,327.67,0.01,false)+
    chargeLimitNumberField('Allow charging again at (V)','charge_resume_v',s.charge_resume_v||'',0.01,327.67,0.01,false)+
    '<p class="wide muted">Charging can resume after 30 seconds at or below the resume setting. Battery protection stays active.</p>'; // Keep shared limits together above device-specific settings.
}
async function enableChargePreset(button){
  var id=button.dataset.chargePreset,panel=button.closest('form');
  var c=installedSolarControllers().find(function(item){return item.id===id});
  var feedback=Array.from(panel.querySelectorAll('[data-profile-result]')).find(function(el){return el.dataset.profileResult===id});
  if(!c||!c.charge_preset||!c.charge_preset.type||!c.fresh)return;
  button.disabled=true;button.dataset.saving='1';feedback.textContent='Checking charge settings...';
  try{
    var status=c.charge_preset;
    if(PREVIEW){status={type:255,pending:false,message:'Voltage editing enabled. Existing settings confirmed.'}}
    else{
      var response=await fetchWithTimeout('/api/v1/charger-preset',{method:'PUT',headers:{'Content-Type':'application/json'},body:JSON.stringify({id:id,expected_preset:status.type})},10000);
      status=await response.json();if(!response.ok)throw new Error(status.error||'Could not change the charge preset.');
      for(var attempt=0;status.pending&&attempt<22;attempt++){
        await new Promise(function(resolve){setTimeout(resolve,1300)});
        response=await fetchWithTimeout('/api/v1/charger-preset?id='+encodeURIComponent(id),{cache:'no-store'},5500);
        status=await response.json();if(!response.ok)throw new Error(status.error||'Could not check the preset.');
      }
    }
    var live=state&&state.controllers&&state.controllers.find(function(item){return item.id===id});if(live)live.charge_preset=status;
    feedback.textContent=status.message||(status.pending?'Checking charge settings...':'Check the charger preset.');
  }catch(error){feedback.textContent=error.message||'Could not check the charger preset.'}
  finally{delete button.dataset.saving;refreshChargeVoltageReadings()}
}
async function saveChargerVoltage(button){
  var id=button.dataset.chargeProfile,field=button.dataset.chargeField,c=installedSolarControllers().find(function(item){return item.id===id});
  var input=document.getElementById('charger-'+id+'-'+field),panel=button.closest('[data-settings-panel]')||button.closest('form');
  var feedback=Array.from(panel.querySelectorAll('[data-profile-result]')).find(function(el){return el.dataset.profileResult===id});
  var buttons=Array.from(panel.querySelectorAll('[data-charge-profile]')).filter(function(el){return el.dataset.chargeProfile===id});
  if(!c||!c.fresh||!input||!input.reportValidity()||!input.value)return;
  var proposed=Number(input.value),current=input.dataset.readback===''?null:Number(input.dataset.readback);
  if(!historyFinite(current)||!Number.isFinite(proposed))return;
  buttons.forEach(function(el){el.disabled=true;el.dataset.saving='1'}); feedback.textContent='Checking charger...';
  try{
    var actual,notice;
    if(PREVIEW){
      var other=c[(field==='absorption'?'float':'absorption')+'_setting_v'];
      if(proposed!==current&&c.charge_preset&&c.charge_preset.type!==255)throw new Error('Select Enable voltage editing for this charger first.');
      if(proposed!==current&&(!bankCeiling(settings)||proposed>bankCeiling(settings)))throw new Error('Check the battery maximum in Charging.');
      if(proposed<=0||(field==='absorption'?proposed<other:proposed>other))throw new Error('Float must be at or below absorption.');
      actual=proposed;
      var peer=mock.controllers.find(function(item){return item.id===id});if(peer)peer[field+'_setting_v']=actual;
      notice='Preview setting saved.';
    }else{
      var response=await fetchWithTimeout('/api/v1/charger-voltage',{method:'PUT',headers:{'Content-Type':'application/json'},body:JSON.stringify({id:id,field:field,voltage_v:proposed,expected_v:Number(current.toFixed(2))})},10000);
      var result=await response.json();if(!response.ok)throw new Error(result.error||'Could not start the change.');
      for(var attempt=0;result.pending&&attempt<24;attempt++){
        await new Promise(function(resolve){setTimeout(resolve,550)});
        response=await fetchWithTimeout('/api/v1/charger-voltage?request='+encodeURIComponent(result.request),{cache:'no-store'},5500);
        result=await response.json();if(!response.ok)throw new Error(result.error||'Could not check the charger.');
      }
      if(result.pending||!result.verified)throw new Error(result.message||'Readback unavailable. Reopen Charging to check this value.');
      actual=result.voltage_v;notice=result.message;
    }
    var live=state&&state.controllers&&state.controllers.find(function(item){return item.id===id});if(live)live[field+'_setting_v']=actual;
    input.value=input.dataset.readback=Number(actual).toFixed(2);feedback.textContent=notice||'';return true; // Only a verified register reading clears the edited value.
  }catch(error){feedback.textContent=error.message||'Charger setting could not be verified.'}
  finally{buttons.forEach(function(el){delete el.dataset.saving;el.disabled=el.dataset.readback===''});refreshChargeVoltageReadings()} // Resume measured updates for these inputs only after the response.
}
function refreshChargeVoltageReadings(){
  var panel=q('#charge-pack-meter');if(!panel&&!q('[data-charge-profile]'))return; // Device pages can edit the regulator without duplicating the bank policy.
  var guard=q('#charge-guard-meter b');if(guard)guard.textContent=chargeGuardReading(); // Leave every unsaved charging input untouched.
  var b=batteryBankReadings()||{},live=!stateLoadError,pack=panel&&panel.querySelector('b'); // Never switch back to a different monitor on refresh.
  if(pack)pack.textContent=live&&b.fresh&&historyFinite(b.voltage_v)?number(b.voltage_v,2,' V'):'Unavailable';
  var peers=installedSolarControllers();
  document.querySelectorAll('[data-charge-preset]').forEach(function(button){
    if(button.dataset.saving)return;
    var c=peers.find(function(item){return item.id===button.dataset.chargePreset}),p=c&&c.charge_preset||{};
    button.hidden=p.type===255&&!p.pending;
    button.disabled=!(live&&c&&c.fresh&&p.type&&(!p.pending||p.restoring));
    button.textContent=p.restoring?'Restore rotary preset':'Enable voltage editing';
  });
  document.querySelectorAll('[data-charge-profile]').forEach(function(button){
    if(button.dataset.saving)return;
    var id=button.dataset.chargeProfile,field=button.dataset.chargeField,c=peers.find(function(item){return item.id===id});
    var input=document.getElementById('charger-'+id+'-'+field);if(!input)return;
    var known=!!(live&&c&&c.fresh&&historyFinite(c[field+'_setting_v']));
    var bounds=chargerProfileBounds(c);input.min=bounds.min;input.max=bounds.max;
    if(input.value===input.dataset.readback&&document.activeElement!==input){
      input.value=input.dataset.readback=known?Number(c[field+'_setting_v']).toFixed(2):'';
    }
    input.disabled=button.disabled=!known;
  });
}
function cellTableError(p,max){ // Validate the complete draft before changing the active battery limits.
  if(!p||!Array.isArray(p.bands)||!p.bands.length||p.bands.length>max)return 'Add a temperature range.'; // Keep the controller capacity visible.
  if(![p.mid_pct,p.high_pct,p.through_c].every(Number.isFinite)||!(p.mid_pct>0&&p.mid_pct<p.high_pct&&p.high_pct<100))return 'Set the two charge levels in order between 0 and 100% and enter the last temperature.'; // Exclude full charge.
  for(var i=0;i<p.bands.length;i++){ // Never silently reorder or merge entered limits.
    var b=p.bands[i]; // Each lower edge also ends the preceding range.
    if(!b||!Number.isFinite(b.from_c)||typeof b.above!=='boolean'||(!i&&b.above)||i&&b.from_c<=p.bands[i-1].from_c||b.from_c>=p.through_c)return 'Enter increasing temperatures below the final temperature.'; // Subzero starts are valid.
    if(!Array.isArray(b.rates)||b.rates.length!==3||!b.rates.every(function(rate){return Number.isFinite(rate)&&rate>=0}))return 'Fill each C-rate with zero or more.'; // Allow rising and falling rates.
  } // Every cell must be valid before saving.
  return ''; // The controller repeats validation before committing.
} // End draft checks.
function cellEditorMarkup(s){ // Use a single saved table across the Battery tab and Battery device.
  var seed=s.charge_limit_cells||s.charge_limit_preset; // Starting from the controller's exact preset never modifies that preset.
  if(!seed)return ''; // An unavailable preset must not be guessed.
  return '<div class="wide cell-editor" data-cell-editor hidden><h4>Custom cell profile</h4>'+ // Inline with the existing charge controls.
    '<input type="hidden" name="charge_limit_cells" value="'+escapeHtml(JSON.stringify(seed))+'"><div data-cell-table></div>'+ // One atomic payload, including all three C-rate columns.
    '<div class="cell-actions"><button type="button" data-cell-add>Add range</button><button type="button" data-cell-pop>Remove last</button></div>'+ // Avoid an action attached to every value.
    '<div class="cell-actions"><button type="button" data-cell-copy>Copy EVE LF230</button><button type="submit" data-cell-apply hidden>Save profile</button></div></div>'; // Use the existing device Save outside the Battery tab.
} // End Custom editor shell.
function bindCellTable(form){ // Rehydrate drafts after a fresh battery snapshot without writing a partial profile.
  var box=form.querySelector('[data-cell-editor]');if(!box)return; // Older releases do not expose the table.
  var field=form.elements.charge_limit_cells,grid=box.querySelector('[data-cell-table]'),max=settings.charge_limit_band_max; // Observe the current editor limit.
  var add=box.querySelector('[data-cell-add]'),pop=box.querySelector('[data-cell-pop]'),apply=box.querySelector('[data-cell-apply]'); // Keep actions local to this form.
  var draft=JSON.parse(field.value);apply.hidden=form.dataset.batteryInline===undefined; // Keep one Save action per page.
  function numeric(name,label,value,nonnegative){ // Unnamed inputs cannot leak into other settings writes.
    return '<input type="number" step="any" '+(nonnegative?'min="0" inputmode="decimal" ':'')+'aria-label="'+escapeHtml(label)+'" data-cell-number="'+name+'" value="'+escapeHtml(value==null?'':value)+'">'; // Negative temperatures remain enterable.
  } // End number control.
  function labels(){ // Illustrate how the C-rates become bank amperes without a hidden capacity assumption.
    var levels=[draft.mid_pct,draft.high_pct,draft.high_pct],capacity=lineLive().capacity_ah; // The firmware uses the applicable configured and measured bank capacity.
    grid.querySelectorAll('[data-rate-title]').forEach(function(el,i){el.textContent=(i===2?'> ':'\u2264 ')+(levels[i]??'\u2014')+'%'}); // Column edges include equality on the lower charge band.
    grid.querySelectorAll('[data-rate-amps]').forEach(function(el){ // Compute examples only, never controller permission.
      var key=el.dataset.rateAmps.split('-'),rate=draft.bands[key[0]].rates[key[1]]; // Use the currently edited rate.
      el.textContent=capacity>0&&Number.isFinite(rate)&&rate>=0?number(capacity*rate,1,' A'):''; // Leave the conversion blank if measurements are missing.
    }); // End bank conversion.
  } // End column headers.
  function draw(){ // Rebuild only on structural changes, never during a keystroke.
    var summary=[['mid_pct','First %'],['high_pct','Next %'],['through_c','End \u00b0C']].map(function(k){return '<label>'+k[1]+numeric(k[0],k[1],draft[k[0]],k[0]!=='through_c')+'</label>'}).join(''); // Two charge breakpoints and the final inclusive temperature.
    var rows=draft.bands.map(function(b,i){ // Adjacent ranges share one boundary.
      var start=i?'<select data-cell-above="'+i+'" aria-label="Range '+(i+1)+' begins"><option value="0">\u2265</option><option value="1"'+(b.above?' selected':'')+'>&gt;</option></select>':'<span>\u2265</span>'; // Retain the preset's inclusive 45 degree upper edge.
      return '<div class="cell-start">'+start+numeric('from-'+i,'Range '+(i+1)+' starts in degrees Celsius',b.from_c,false)+'</div>'+b.rates.map(function(r,j){ // Pair each C-rate with its converted current.
        var key=i+'-'+j;return '<div>'+numeric('rate-'+key,'Range '+(i+1)+', charge band '+(j+1)+' C-rate',r,true)+'<small data-rate-amps="'+key+'"></small></div>'; // Keep units visible without shrinking controls.
      }).join(''); // End rates.
    }).join(''); // End steps.
    grid.innerHTML='<div class="cell-limits">'+summary+'</div><p class="muted">Bank C-rate by charge level. Each step holds until the next. Outside this range and at 100%, charging stops.</p>'+ // State stepped semantics and total bank ownership.
      '<div class="cell-bands"><span>From \u00b0C</span><span data-rate-title></span><span data-rate-title></span><span data-rate-title></span>'+rows+'</div>'; // One aligned grid.
    add.disabled=draft.bands.length>=max;pop.disabled=draft.bands.length===1;labels(); // Always keep one step.
  } // End structural redraw.
  function changed(redraw){ // Stage the whole table without a network request.
    if(redraw)draw();else labels();field.value=JSON.stringify(draft);field.dispatchEvent(new Event('input',{bubbles:true})); // The existing draft tracker protects unsaved changes.
  } // End draft publication.
  grid.oninput=function(event){ // Preserve incomplete edits as null until all cells are filled.
    var e=event.target;if(!e.dataset.cellNumber)return; // Select changes are handled separately.
    var keys=e.dataset.cellNumber.split('-'),v=Number.isFinite(e.valueAsNumber)?e.valueAsNumber:null; // Never convert blank to zero.
    if(keys[0]==='from')draft.bands[keys[1]].from_c=v;else if(keys[0]==='rate')draft.bands[keys[1]].rates[keys[2]]=v;else draft[keys[0]]=v; // Update the precise cell.
    changed(false); // Leave keyboard focus on the edited field.
  }; // End numeric edits.
  grid.onchange=function(event){var e=event.target;if(e.dataset.cellAbove!==undefined){draft.bands[e.dataset.cellAbove].above=e.value==='1';changed(false)}}; // Apply the comparison to its own lower edge.
  add.onclick=function(){if(draft.bands.length<max){draft.bands.push({from_c:null,above:false,rates:[null,null,null]});changed(true)}}; // Never guess a rate.
  pop.onclick=function(){if(draft.bands.length>1){draft.bands.pop();changed(true)}}; // Remove only the last draft step.
  box.querySelector('[data-cell-copy]').onclick=function(){draft=JSON.parse(JSON.stringify(settings.charge_limit_preset));changed(true)}; // Copy only on an explicit edit.
  draw(); // First display uses saved Custom values when present.
} // End inline table.
function chargeLimitSettingsMarkup(s){ // Keep both strategies on the existing Battery form.
  if(!chargeLimitSettingsAvailable(s))return '<h4 class="wide">Charge current</h4><p class="wide muted">Settings unavailable.</p>'; // Older controllers must not advertise a mode they cannot run.
  var enabled=s.charge_limit_configured,available=typeof s.charge_limit_lf230==='boolean',adaptive=available&&(s.charge_limit_lf230||s.charge_limit_profile==='custom'); // Share the temperature controls across both profiles.
  var fields='<h4 class="wide">Charge current</h4>'+checkField('Limit charging','charge_limit_configured',enabled); // Keep the standard switch and one bank ceiling.
  fields+=chargeLimitNumberField('Maximum current (A)','charge_limit_a',s.charge_limit_a||'',0,null,'any',!enabled); // Do not fill in a guessed installation rating.
  if(available){ // Only the selected chemistry and bank can qualify this profile on the controller.
    if(s.charge_limit_profile){ // Keep the saved Custom table when selecting a preset.
      fields+=selectField('Cell profile','charge_limit_profile',s.charge_limit_profile,[{value:'lf230',label:'EVE LF230'},{value:'custom',label:'Custom'},{value:'fixed',label:'Fixed current'}],!enabled)+cellEditorMarkup(s); // Use the normal chooser and one inline table.
    }else{ // Retain editing on older controllers.
    fields+=checkField('EVE LF230 automatic limits','charge_limit_lf230',adaptive,!enabled); // Keep the exact reference visible and selectable.
    fields+='<p class="wide muted" data-cell-guidance>Charging can start at 10 \u00b0C. It slows as the battery fills.</p>'; // Describe what the selection actually changes.
    fields+=chargeLimitNumberField('Line Power charger rating (A)','charge_limit_ac_a',s.charge_limit_ac_a||0,0,null,'any',!adaptive); // Reserve its full maximum because the controller can only switch it.
    } // End profile choice.
    fields+=chargeLimitNumberField('Vehicle charger rating (A)','charge_limit_dc_a',s.charge_limit_dc_a||0,0,null,'any',!adaptive); // Independent of the Line Power source.
    fields+='<p class="wide muted" data-cell-guidance>Zero keeps the vehicle charger off.</p>'; // AC settings live with the AC charger.
    fields+=durationField('Between charger starts','charge_limit_stage_ms',s.charge_limit_stage_ms,1,2147483647,!enabled||!adaptive); // Show the minimum time between new sources.
  } // End adaptive settings.
  return fields+checkField('Include manual chargers','charge_limit_override_manual',s.charge_limit_override_manual,!enabled||adaptive)+chargeLimitNumberField('Resume at or below (A)','charge_limit_recovery_a',s.charge_limit_recovery_a,0,null,'any',!enabled||adaptive)+durationField('Pause after high current','charge_limit_min_off_ms',s.charge_limit_min_off_ms,1,2147483647,!enabled); // Fixed-current profiles retain their original controls.
} // End current supervision form.
function inverterRemoteControlCard(){var content=inverterPowerControlMarkup();return content?'<section class="control-row device-control">'+content+'</section>':''}
