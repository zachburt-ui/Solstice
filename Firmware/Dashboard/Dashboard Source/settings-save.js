function formValue(form,name){var el=form.elements[name];if(!el)return null;if(el.type==="checkbox")return el.checked;return el.value}
function showNetworkNotice(message){
 settingsNotice=message;
 var notice=q('#settingsNotice');if(notice)notice.textContent=message;
}
function networkSaveButtons(){
 document.querySelectorAll('.network-form button[type="submit"]').forEach(function(button){button.disabled=networkSavePending});
}
function hotspotRestartRequired(enabled,channel,saved){
 return enabled!==!!saved.enabled||(enabled&&channel===0&&Number(saved.channel)>0);
}
function bindNetworkSettings(){
 [['wifi','#networkWifi'],['ethernet','#networkEthernet'],['hotspot','#networkHotspot']].forEach(function(entry){
  var form=q(entry[1]);if(!form)return;
  form.onsubmit=function(event){event.preventDefault();return saveNetworkSettings(entry[0],form)};
  if(entry[0]==='ethernet')form.elements.ethernet_mode.onchange=function(){
   form.querySelector('.network-manual').hidden=this.value!=='manual';
  };
  if(entry[0]==='hotspot')form.elements.hotspot_mode.onchange=form.elements.hotspot_channel.onchange=function(){
   var hotspot=form.elements.hotspot_mode.value==='hotspot',channel=Number(form.elements.hotspot_channel.value); // Keep station credentials visible independently of the selected mode.
   form.querySelector('.network-mode-fields').hidden=!hotspot;
   var saved=(PREVIEW?previewNetworkSettings:settings).hotspot_settings||{},submit=form.querySelector('button[type="submit"]');
   if(submit)submit.textContent=hotspotRestartRequired(hotspot,channel,saved)?'Save and restart Solstice':'Save Wi-Fi mode';
  };
  if(entry[0]==='ethernet')form.elements.ethernet_mode.onchange(); // Match restored addressing drafts to the visible fields.
  if(entry[0]==='hotspot')form.elements.hotspot_mode.onchange(); // Match restored Wi-Fi drafts to the visible fields.
 }); // Bind each independent network operation.
}
function networkPayload(connection,form){
 var value=function(name){return formValue(form,name)};
 if(connection==='wifi')return {wifi_ssid:value('wifi_ssid'),wifi_password:value('wifi_password')};
 if(connection==='hotspot'){
   var enabled=value('hotspot_mode')==='hotspot',saved=(PREVIEW?previewNetworkSettings:settings).hotspot_settings||{};
   var channel=enabled?Number(value('hotspot_channel')):saved.channel||0;
   return {enabled:enabled,restart:hotspotRestartRequired(enabled,channel,saved),ssid:enabled?value('hotspot_ssid').trim():saved.ssid||'',
    password:enabled?value('hotspot_password'):'',channel:channel};
 }
 var mode=value('ethernet_mode');
 return mode==='manual'?{mode:mode,ip:value('ethernet_ip').trim(),subnet:value('ethernet_subnet').trim(),gateway:value('ethernet_gateway').trim(),dns:value('ethernet_dns').trim()}:{mode:mode};
}
function savePreviewNetworkSettings(connection,body){
 if(connection==='ethernet'){
  previewNetworkSettings.ethernet_settings=Object.assign({ip:'',subnet:'',gateway:'',dns:''},body);
  mock.ethernet.ip=body.mode==='manual'?body.ip:'192.0.2.10';
 }else if(connection==='wifi'){
  previewNetworkSettings.wifi_ssid=body.wifi_ssid;
  mock.wifi.ssid=body.wifi_ssid;
 }else{
  previewNetworkSettings.hotspot_settings={enabled:body.enabled,ssid:body.ssid,channel:body.channel,password_set:!!body.password||previewNetworkSettings.hotspot_settings.password_set};
  mock.hotspot={online:body.enabled,forwarding:false,ip:body.enabled?'192.168.4.1':''};
  mock.wifi.paused=body.enabled;
  mock.wifi.online=!body.enabled&&!!previewNetworkSettings.wifi_ssid;
 }
}
async function saveNetworkSettings(connection,form){
 if(networkSavePending||firmwareUpload.active)return; // Serialize network updates and firmware transfer.
 var notice=q('#settingsNotice');if(notice&&form.appendChild)form.appendChild(notice); // Put the outcome next to the network action the owner used.
 var sent=Array.from(form.elements||[]).filter(function(el){return el.name}).map(function(el){return [el,el.value]}); // Retain only submitted values until this request finishes.
 function clearSentDrafts(){sent.forEach(function(pair){var el=pair[0];if(el.value!==pair[1])return;if(el.dataset)delete el.dataset.settingDraft;clearDashboardDraft(el.id,pair[1]);if(el.type==='password')el.value=''})} // Keep newer edits and clear only passwords actually submitted.
 var body=networkPayload(connection,form),savedHotspot=(PREVIEW?previewNetworkSettings:settings).hotspot_settings||{};
 if(connection==='wifi'&&!body.wifi_ssid){showNetworkNotice('Enter a Wi-Fi network name.');return}
 if(connection==='hotspot'&&((body.password&&!/^[ -~]{8,63}$/.test(body.password))||(body.enabled&&(!body.ssid||(!body.password&&!savedHotspot.password_set))))){
  showNetworkNotice('Choose a hotspot name and a password of 8 to 63 standard characters.');return;
 }
 if(PREVIEW){savePreviewNetworkSettings(connection,body);clearSentDrafts();updateNetworkStatus();showNetworkNotice('Settings saved.');return} // Keep drafts in other sections when previewing a network save.
 var endpoint=connection==='wifi'?'/api/v1/settings':'/api/v1/network/'+connection;
 networkSavePending=true;networkSaveButtons();showNetworkNotice('Saving…');
 try{
  var response=await fetchWithTimeout(endpoint,{method:'PUT',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)},8000);
  var result=await response.json();
  if(!response.ok)throw new Error(result.error||'Network settings could not be saved.');
  clearSentDrafts(); // Accept the fields that still match the submitted values.
  if(connection==='wifi')settings=result;
  var pending=connection==='wifi'?result.wifi_profile_state==='scheduled':result.pending===true;
  if(!pending){showNetworkNotice(connection==='wifi'&&result.wifi_profile_state==='saved-for-station'?
    'Wi-Fi saved for when the hotspot is off.':'Settings saved.');return}
  showNetworkNotice(connection==='wifi'?'Trying the new Wi-Fi network. Join that network to reconnect.':connection==='ethernet'?'Checking the new Ethernet connection…':(body.restart?'Solstice is restarting to change Wi-Fi mode.':'Updating the hotspot...'));
  await monitorNetworkChange(connection);
 }catch(error){showNetworkNotice(error.name==='AbortError'?'Connection interrupted. Reopen Network to check your settings.':error.message||'Network settings could not be saved.')}
 finally{networkSavePending=false;networkSaveButtons()}
}
async function monitorNetworkChange(connection){
 var complete={wifi:{connected:'Connected to the new Wi-Fi network.','previous-network-restored':'The previous Wi-Fi network was restored.','restored-after-reboot':'The previous Wi-Fi network was restored.'},
  ethernet:{saved:'Ethernet settings saved.',restored:'The previous Ethernet settings were restored.','restore-failed':'Restart Solstice to retry the saved Ethernet settings.'},
  hotspot:{saved:'Wi-Fi mode saved.',restored:'The previous Wi-Fi mode was restored.',unavailable:'The Wi-Fi mode could not be applied.','address-conflict':'The hotspot address overlaps another network.'}}[connection];
 var deadline=Date.now()+65000;
 while(Date.now()<deadline){
  await new Promise(function(resolve){window.setTimeout(resolve,2500)});
  try{
   var response=await fetchWithTimeout('/api/v1/health',{cache:'no-store'},3500);
   if(!response.ok)continue;
   var health=await response.json(),status=health[connection];
   if(!status||!Object.prototype.hasOwnProperty.call(complete,status.profile_change))continue;
   var saved=await fetchWithTimeout('/api/v1/settings',{cache:'no-store'},3500);
   if(saved.ok)settings=await saved.json();
   if(state)Object.assign(state,{wifi:health.wifi,ethernet:health.ethernet,hotspot:health.hotspot});
   updateNetworkStatus();
   showNetworkNotice(complete[status.profile_change]);
   return;
  }catch(error){}
 }
 showNetworkNotice('Connection changed or could not be confirmed. Reopen Network from a connected address to check your settings.');
}
function cellTableMatches(a,b){ // Allow only serialization differences in numeric settings readback.
  if(typeof a==='number')return Number.isFinite(b)&&Math.abs(a-b)<=Math.max(1,Math.abs(a))*1e-6; // Match firmware float precision.
  if(a&&typeof a==='object')return !!b&&typeof b==='object'&&Array.isArray(a)===Array.isArray(b)&&Object.keys(a).length===Object.keys(b).length&&Object.keys(a).every(function(k){return cellTableMatches(a[k],b[k])}); // Preserve band order and boundary ownership.
  return a===b; // Booleans are exact.
} // End profile verification.
async function saveSettings(event){event.preventDefault();var form=event.currentTarget,body={},submitted={}; // Own only the form the operator submitted.
 var equipment=form.dataset&&form.dataset.equipmentPanel,section=equipment||settingsSection; // Save the selected panel only.
 if(!PREVIEW&&(!savedSettingsReady||settingsLoadError||dashboardSettingsRead)){report('Wait for saved settings before editing.');return} // A snapshot alone cannot supply policy values.
 var activePanel=typeof form.querySelector==="function"?form.querySelector("[data-settings-panel=\""+section+"\"]"):null;var button=event.submitter;if(button&&button.disabled)return; // Suppress repeat submissions of the active action.
 function report(message){ // Keep validation and save feedback with its own editor, even when the main tab changes.
   if(equipment){var status=form.querySelector('[data-equipment-notice]');if(status)status.textContent=message;return} // Do not move the Settings notice out of the page.
   var notice=typeof q==='function'?q('#settingsNotice'):null;if(notice&&button&&button.parentElement)button.parentElement.appendChild(notice);showNetworkNotice(message)} // Report the result next to the initiating action.
 function applied(){Array.prototype.forEach.call(form.elements,function(el){if(!el.dataset||!Object.prototype.hasOwnProperty.call(body,el.name))return;var current=el.type==='checkbox'?el.checked:el.value;if(current!==submitted[el.name])return;delete el.dataset.settingDraft;if(equipment)equipmentDrafts.delete(equipment+':'+el.name);else clearDashboardDraft(el.id,current);var saved=settings[el.name];if(saved==null)return;if(el.type==='checkbox')el.checked=!!saved;else if(el.name==='charge_limit_cells')el.value=JSON.stringify(saved);else el.value=el.dataset.milliseconds==='true'?String(saved/1000):el.name.startsWith('bank_profile_')&&saved===0?'':String(saved)}); // Clear only fields whose readback matched the original submission.
    if(equipment==='battery'&&form.dispatchEvent)form.dispatchEvent(new Event('solstice-battery-saved')); // Update dependent profile fields without a page reload.
    report(event.devicePage?'':'Settings saved.')} // Keep confirmation on the owning form. // Show persisted values while keeping any newer drafts.
 if(activePanel){ // Check the current editor before collecting changed fields.
  var invalid=Array.from(activePanel.querySelectorAll("input,select,textarea")).find(function(el){ // Keep native feedback on the first invalid entry.
   if(section==='cabin'&&event.devicePage&&(el.name==='furnace_target_c'||el.name==='furnace_freeze_c')&&el.dataset&&!el.dataset.settingDraft)return false; // An untouched older value must never prevent switching Off.
   return !!el.name&&!el.disabled&&typeof el.checkValidity==="function"&&!el.checkValidity(); // Check both the range and the half-degree step.
  }); // End field check.
  if(invalid){invalid.reportValidity();return} // Keep the draft in view for correction.
 } // End current editor validation.
 Array.prototype.forEach.call(form.elements,function(el){if(!el.name||el.disabled&&section!=='charging')return; // Collect only writable fields.
   var panel=typeof el.closest==="function"?el.closest("[data-settings-panel]"):null;if(panel&&panel.dataset.settingsPanel!==section)return;submitted[el.name]=el.type==="checkbox"?el.checked:el.value;if(el.type==="checkbox")body[el.name]=el.checked;else if(el.dataset&&el.dataset.wiringSense!==undefined)body[el.name]=el.value==='true'; // Send real booleans for both terminal choices.
  else if(section==='cabin'&&el.value===''&&el.dataset.settingDraft)body[el.name]=null; // A deliberate clear removes a saved thermostat value.
   else if(el.value!=="")body[el.name]=el.type==="number"?(el.dataset&&el.dataset.milliseconds==="true"?Math.round(Number(el.value)*1000):Number(el.value)):el.value});
  if(section==='line'&&body.line_supply_a!==undefined)body.line_supply_a=Number(body.line_supply_a); // Send the selected current as a numeric value.
  if(section==='lineMeter'&&submitted.line_meter_id==='')body.line_meter_id=''; // Clear an explicit mapping only on a deliberate edit.
  if(section==='lineCharger'){ // Empty fields must not silently keep a stale rating.
    var missing=Array.from(form.elements).find(function(e){return e.name&&!e.disabled&&e.value===''}); // Require all four numbers when commissioning a charger.
    if(missing){report('Enter the full AC draw, DC output, reserve and restart delay.');return} // No estimate from live current.
  } // End charger validation.
 if(section==='battery'){var curveError=profileSubmission(form,body,settings);if(curveError){report(curveError);return}} // Keep a partial or mismatched profile out of the settings file.
 if(form.dataset&&(form.dataset.batteryInline!==undefined||event.devicePage)){ // Do not resend unrelated settings or inferred defaults from inline editors.
  Object.keys(body).forEach(function(key){ // Retain complete interdependent profile and current-limit fields.
   var field=form.elements[key],profile=key.startsWith('bank_profile_')&&body.bank_profile_kind!=null; // The controller validates a curve together.
   var current=key.startsWith('charge_limit_')&&['charge_limit_configured','charge_limit_lf230','charge_limit_profile'].some(function(name){var input=form.elements[name];return input&&input.dataset.settingDraft}); // Keep choices and ratings together when changing strategy.
   if(!profile&&!current&&!(field&&field.dataset.settingDraft))delete body[key]; // Send only confirmed edits in this form.
  }); // Finish the change set.
  if(!Object.keys(body).length){report('Check the edited value.');return} // Avoid empty settings requests.
 } // Regular Settings and device saves retain their explicit form submission.
 if(section==='heater'&&'heater_stop_c' in body&&settings.heater_target_c!=null&&!('heater_target_c' in body))body.heater_target_c=settings.heater_target_c; // Editing a warm limit must not change the ordinary heating target.
 if(section==='charging'&&Object.keys(body).some(function(key){return key.startsWith('charge_limit_')})){ // Validate only a deliberate limit edit.
   var limits=Object.assign({},settings,body); // Include saved values for unchanged fields in this inline group.
    if(limits.charge_limit_profile!=='custom'||!limits.charge_limit_configured){ // Changing away from Custom must leave its saved table untouched.
      delete body.charge_limit_cells; // Do not send the hidden editor's preset or unsaved values.
    }else if(body.charge_limit_cells!=null||!settings.charge_limit_cells){ // New selections require a complete table.
      var table=null;try{table=JSON.parse(form.elements.charge_limit_cells.value)}catch(e){} // Reject an incomplete edit without mutating settings.
      var problem=cellTableError(table,settings.charge_limit_band_max);if(problem){report(problem);return} // Validate before any linked equipment write.
      body.charge_limit_cells=table; // The controller applies the selection and table atomically.
    } // End temperature profile payload.
   if(!limits.charge_limit_configured){ // Preserve the equipment ratings and selected profile when disabling the limit.
     Object.assign(body,{charge_limit_override_manual:false,charge_limit_a:0,charge_limit_recovery_a:0,charge_limit_min_off_ms:0}); // Preserve the established unconfigured state.
    }else if(limits.charge_limit_profile?limits.charge_limit_profile!=='fixed':limits.charge_limit_lf230){ // Use the same current ceiling for both adaptive profiles.
     if(!(limits.charge_limit_a>0)||![limits.charge_limit_ac_a,limits.charge_limit_dc_a].every(function(v){return historyFinite(v)&&v>=0})){report('Check the maximum current and charger ratings.');return} // Do not issue a partial current request.
     if(!(limits.charge_limit_stage_ms>0&&limits.charge_limit_min_off_ms>0)){report('Enter the intervals between starts and after high current.');return} // Catch an empty duration before a card write.
     delete body.charge_limit_recovery_a;delete body.charge_limit_override_manual; // Staged recovery uses measured headroom instead of a resume threshold.
   }else{ // Retain fixed mode support on earlier releases.
     var limitError=validateChargeLimitSettings(limits);if(limitError){report(limitError);return} // Keep an invalid fixed recovery value out of storage.
   } // End strategy validation.
 } // End current edits.
 if(section==='cabin'){ // Require a complete, valid policy before accepting any request for automatic heat.
    if(body.furnace_do!==undefined)body.furnace_do=Number(body.furnace_do); // The shared select transports a channel as text.
   var heatError=validateCabinProfile(Object.assign({},settings,body));if(heatError){report(heatError);return} // Keep an invalid draft available for correction.
 } // End thermostat validation.
 if(section==='temperature'){ // Heater and fan settings share a screen but each edit owns only its changed values.
   Object.keys(body).forEach(function(key){ // Compare typed values with the same saved policy used to render the fields.
     if(body[key]===settings[key]||(settings[key]==null&&!form.elements[key].dataset.settingDraft))delete body[key]; // Never submit untouched display defaults.
   }); // Keep a changed threshold even if the other controls are untouched.
   if('fan_on_c' in body||'fan_off_c' in body){ // Validate both effective temperatures before sending a partial change.
     var high=Number(body.fan_on_c??settings.fan_on_c)*10,low=Number(body.fan_off_c??settings.fan_off_c)*10; // Work in tenths on both sides of the API.
     var ceiling=cabinetTemperatureMax(); // Apply the same sensor range on a partial edit.
     if(!Number.isInteger(high)||!Number.isInteger(low)||high<200||high>ceiling*10||low<150||low>750||high-low<=10){report('Set fan on between 20 and '+ceiling+' °C and off at least 1.1 °C lower, down to 15 °C.');return} // Keep the draft available for correction.
   } // Unrelated heater saves do not rewrite fan thresholds.
   if(!Object.keys(body).length){report('No changes to save.');return} // Avoid a redundant card write.
 } // Leave the existing validation of other panels intact.
 if(section==='charging'&&!validChargeVoltages(Object.assign({},settings,body))){report("Set resume below pause and keep pause within the battery maximum.");return}var interfaceKeys=['inverter_remote_mode','inverter_remote_pulse_ms','inverter_remote_feedback_timeout_ms','inverter_do','source_a_di','source_a_active_low'],remoteKeys=['inverter_remote_mode','inverter_remote_auto_soc','inverter_remote_pulse_ms','inverter_remote_feedback_timeout_ms'],interfaceChanged=interfaceKeys.some(function(k){return Object.prototype.hasOwnProperty.call(body,k)&&String(body[k])!==String(settings[k])});if(interfaceChanged&&body.inverter_remote_mode==='unconfigured'){body.inverter_remote_auto_soc=false;body.inverter_remote_feedback_timeout_ms=0;body.inverter_remote_pulse_ms=0}var remoteTouched=interfaceChanged||remoteKeys.some(function(k){return Object.prototype.hasOwnProperty.call(body,k)&&String(body[k])!==String(settings[k])});if(remoteTouched){var remoteError=validateInverterRemoteSettings(Object.assign({},settings,body));if(remoteError){report(remoteError);return}}var inverterError=section==='inverter'&&validateInverterSocSettings(Object.assign({},settings,body));if(inverterError){report(inverterError);return}var generatorError=section==='generator'&&validateGeneratorSocSettings(Object.assign({},settings,body));if(generatorError){report(generatorError);return}var balanceError=section==='battery'&&validateBalanceSettings(Object.assign({},settings,body));if(balanceError){report(balanceError);return}var assignmentError=section==='io'&&validateIoAssignments(Object.assign({},settings,body));if(assignmentError){report(assignmentError);return}if(event.preflight)return {body:body,applied:applied,report:report}; // Let a device validate every edited group before writing any of them.
 if(PREVIEW){if(section==='battery')previewBankProfileChange(settings,body);Object.keys(body).forEach(function(k){settings[k]=body[k]});if(body.charge_limit_profile)settings.charge_limit_lf230=body.charge_limit_profile==='lf230';if(mock.line_charge){Object.assign(mock.line_charge,{supply_a:settings.line_supply_a,output_a:settings.charge_limit_ac_a,full_draw_a:settings.line_full_draw_a,reserve_a:settings.line_reserve_a});if(state)state.line_charge={...mock.line_charge}}if(remoteTouched&&mock.inverter_remote){mock.inverter_remote.mode=settings.inverter_remote_mode;mock.inverter_remote.automatic_soc=settings.inverter_remote_auto_soc;mock.inverter_remote.feedback_timeout_ms=settings.inverter_remote_feedback_timeout_ms}applied();if(interfaceChanged&&form.dispatchEvent)form.dispatchEvent(new Event('solstice-interface-saved'));return true}if(button)button.disabled=true;report("Saving…"); // Keep the originating button busy until the controller replies.
 try{if(!PREVIEW){setControlPending(true);notify("Saving…",true);report("Saving…")}var response=await fetchWithTimeout("/api/v1/settings",{method:"PUT",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)},30000);if(!response.ok){var failure=await response.json();throw new Error(failure.error||"Settings could not be saved.")}var result=await response.json();if(result.pending){settingsNotice="Applying network settings...";notify(settingsNotice);await monitorNetworkChange("wifi");return}if(('fan_on_c' in body||'fan_off_c' in body)&&['fan_on_c','fan_off_c'].some(function(key){return result[key]!== (body[key]??settings[key])}))throw new Error('Fan settings did not match. Review both temperatures.'); // Keep drafts until the pair reads back.
 if(equipment&&Object.keys(body).some(function(key){ // A successful HTTP reply alone cannot confirm a saved device policy.
   var requested=body[key],saved=result[key]; // Compare numeric fields at their configured field precision.
    if(key==='charge_limit_cells')return !cellTableMatches(requested,saved); // Require field-by-field readback of the complete saved profile.
   if(typeof requested==='number')return typeof saved!=='number'||!Number.isFinite(saved)||Math.abs(saved-requested)>0.0001; // Permit controller float formatting.
   return saved!==requested; // A missing field never counts as readback.
 }))throw new Error('Saved settings differ. Review your changes.'); // Preserve the draft on failure.
 settings=result;applied();if(section==="charging")document.querySelectorAll('form[data-equipment-panel="heater"]').forEach(function(entry){if(entry.syncChargeHeat)entry.syncChargeHeat()});if(!event.devicePage)notify("Settings saved.");if(interfaceChanged&&form.dispatchEvent)form.dispatchEvent(new Event('solstice-interface-saved'));return true}catch(error){var message=error.name==="AbortError"?"Save outcome unknown. Check settings before retrying.":error.message||"Settings unavailable";if(section==="io")message=wiringMessage(message);report(message);notify(message)}finally{if(!PREVIEW)setControlPending(false);if(button)button.disabled=false}} // Report a pending network trial before confirming the settings save.
