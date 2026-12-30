var equipmentDrafts=new Map(); // Keep unsaved device edits separate from the Settings tab and out of persistent storage.
function openEquipmentSettings(key,opener){ // Route a device sheet directly to the policy it owns.
  var labels={battery:'Battery setup',charging:'Charging limits',heater:'Battery heater',inverter:'Inverter',temperature:'Cabinet fan',generator:'Generator',transfer:'Transfer switch',cabin:'Thermostat'}; // Human-facing names for the shared editor.
  if(!Object.prototype.hasOwnProperty.call(labels,key))return; // Reject obsolete links without changing navigation.
  if(key==='cabin'){openThermostat(opener);return} // Always open the instrument as a full Solstice page.
  if(key==='temperature'){ // Use the existing cabinet device if that sensor has been installed.
    var cabinet=climateLocation('Cabinet');if(cabinet){detail(cabinet.id,opener);return} // Keep the fan and its readings together.
  } // Fan settings remain available before installation.
  var fields=equipmentPolicyFields(key,settings||{}),returnTo=opener&&opener.closest&&opener.closest('#modal')?detailOpener:opener; // Restore focus outside a replaced sheet.
  if(!fields){notify('Settings unavailable for this device.');return} // Never open an empty save form.
  var form='<form class="equipment-settings-form" id="equipmentPolicyForm" data-equipment-panel="'+key+'" novalidate><section data-settings-panel="'+key+'"><div class="settings-fields">'+fields+'</div></section>'; // Build exactly one policy at a time.
  form+='<p role="status" data-equipment-notice></p></form>'; // Keep feedback and the save action together.
  if(key==='temperature'){ // Show the existing fan thresholds on its page before a sensor is paired.
    showDeviceDetail('Cabinet fan',deviceColumns(form,temperatureEditor('Cabinet',null)),returnTo,'fan','No sensor','Cabinet');return; // The fan and sensor use one Save action.
  } // The other settings pages retain their controls.
  showDeviceDetail(labels[key],form,returnTo,({charging:'charger',temperature:'fan',cabin:'system'})[key]||key); // Reuse keyboard handling, sheet placement and focus.
} // End the shared settings entry point.
function openTemperatureSetup(role,opener){ // A free location opens the measurement editor without an intervening menu.
  if(role!=='Cabin'&&role!=='Cabinet')return; // Only actual climate locations can be assigned.
  var saved=climateLocation(role);if(saved){detail(saved.id,opener);return} // A newer registry may have filled this location while Devices was open.
  showDeviceDetail(temperatureName(role),deviceColumns('',temperatureEditor(role,null)),opener,'temperature'); // Nothing is added until the address is chosen and saved.
} // Back discards a new sensor just like any other device draft.
function temperatureEditor(role,sensor){ // Use the same sensor fields for the cabinet fan and inside thermostat.
  loadHardwareRecord(sensor||null,false); // Editing an existing sensor preserves its identity, location and bus address.
  if(!sensor)Object.assign(hardwareWizard,{step:1,type:'XY-MD02',name:temperatureName(role),role:role,icon:'system',transport:'RS485',address:'board-rs485',modbus_unit_id:'',enabled:true}); // Let the installer choose the actual model and address before registration.
  hardwareWizard.inline=true;hardwareWizard.sensorSetup=true;hardwareWizard.thermostat=role==='Cabin'; // Both editors participate in the page's shared save and discard handling.
  return '<form id="hardwareWizard" class="equipment-inline thermostat-sensor" novalidate>'+equipmentEditorFields(hardwareWizard)+'</form>'+(sensor?equipmentRemoval():''); // Only a saved record has a Remove action.
} // Opening either location never writes a device.
function openThermostat(opener){ // Reach the same controls from the header and from the inside sensor.
  if(!PREVIEW&&!savedSettingsReady){ // Open immediately even while the first live readings are arriving.
    showDeviceDetail('Thermostat','<div role="status" data-thermostat-loading>Loading thermostat\u2026</div>',opener,'temperature'); // Use the real device page as the loading surface.
    var waiting=devicePageState; // Do not navigate back here after the user leaves.
    void loadSettings().then(function(){ // Join the controller's normal settings request.
      if(devicePageState!==waiting)return; // Discard a late result after Back.
      if(savedSettingsReady){var old=waiting.previousScroll;openThermostat(opener);devicePageState.previousScroll=old;return} // Replace the waiting state with the first usable form.
      var msg=q('[data-thermostat-loading]');if(msg)msg.textContent='Thermostat settings unavailable. Tap the temperature to try again.'; // A failed request must not look busy forever.
    });return; // Never present guessed settings.
  } // End first read.
  var room=cabinThermostatState(),saved=settings||{},records=saved.modular_devices||[]; // Preserve the registered identity and disabled state.
  var sensor=room.device||records.find(function(d){return environmentType(d.type)&&d.role==='Cabin'}); // Reopen a saved sensor without converting its protocol.
  var controls='<form class="equipment-settings-form thermostat-policy" id="equipmentPolicyForm" data-equipment-panel="cabin" novalidate><section data-settings-panel="cabin"><div class="settings-fields">'+cabinPolicyFields(saved)+'</div></section>'; // Keep heating independent of the battery heater.
  controls+='<p role="status" data-equipment-notice></p></form>'; // One save for the complete thermostat.
  var setup=PREVIEW||savedSettingsReady?temperatureEditor('Cabin',sensor):''; // Offer inside sensor setup alongside the furnace controls.
  var graph=room.device?'<section class="sheet history-graph room-history" data-climate-history><header><h3>Inside over 24 hours</h3></header><div class="plot-summary" id="summary-thermostat"></div><canvas class="chart" id="chart-thermostat" role="img" aria-label="Inside temperature and relative humidity" aria-describedby="summary-thermostat"></canvas><div class="legend" id="legend-thermostat"></div><div class="chart-inspect" id="inspect-thermostat">Loading readings\u2026</div></section>':''; // Reuse the History renderer and gesture targets.
  showDeviceDetail('Thermostat',deviceColumns(controls+graph,setup),opener,'temperature',room.sample.fresh?room.sample.temperature:room.device?'Unavailable':'No sensor','Inside',null,'',false); // Open a full page with ordinary navigation.
  devicePageState.thermostat=true;devicePageState.sensor=room.device&&room.device.id;render(); // Refresh only the readings while this page is open.
} // End full thermostat page.
function refreshThermostatReadings(){ // Keep a focused slider and unsaved changes intact.
  var room=cabinThermostatState(),status=q('[data-cabin-current]'); // Both equipment entry points share the same live status.
  if(status){var html=cabinCurrentRows(room);if(status.innerHTML!==html)status.innerHTML=html} // Update temperature-independent feedback in place.
  if(devicePageState&&devicePageState.thermostat){ // Only the thermostat's own primary reading is an inside temperature.
    var value=q('.equipment-summary .device-reading strong');if(value)value.textContent=room.sample.fresh?room.sample.temperature:room.device?'Unavailable':'No sensor'; // Never keep a stale reading on display.
  } // End current temperature.
  var button=q('.environment-heading [data-cabin-thermostat]'); // Leave the current focus and activation handler intact.
  if(button){var icon=thermostatSymbol(room);if(button._roomIcon!==icon){button.innerHTML=icon;button._roomIcon=icon}} // Update the symbol only when temperature or demand changes.
} // End live climate update.
var roomHistoryRead=null; // Only the displayed thermostat owns an outstanding request.
function stopThermostatHistory(){if(roomHistoryRead)roomHistoryRead.abort();roomHistoryRead=null} // Stop work immediately when leaving the page.
async function loadThermostatHistory(sensor){ // Share one cached read for both measurements.
  var chart=q('#chart-thermostat'),status=q('#inspect-thermostat');if(!sensor||!chart||!status)return; // A missing sensor cannot have current history.
  stopThermostatHistory();var reader=roomHistoryRead=new AbortController(),bounds=historyDisplayWindow('24h','',false); // Use the same time window as Trends.
  var metrics=[metricOption(sensor,'temperature_c','Inside temperature','\u00b0C'),metricOption(sensor,'humidity_pct','Humidity','%')]; // Both series belong to the configured instrument.
  var params=new URLSearchParams({device:sensor,metric:'temperature_c,humidity_pct',from:String(bounds[0]),to:String(bounds[1])}); // Never request unrelated device rows.
  function paint(rows){ // A late response cannot replace a different page.
    if(reader.signal.aborted||!chart.isConnected||reader!==roomHistoryRead)return; // Reject abandoned reads.
    var series={},count=0;metrics.forEach(function(o){var points=rows.filter(function(p){return (!p.device||p.device===sensor)&&p.metric===o.metric});points._summary=!!rows._summary;series[o.id]=points;count+=points.length}); // Keep units, gaps and identities separate.
    chart.hidden=!count;if(count)drawHistoryGraph('thermostat',metrics,series,bounds);else status.textContent='No readings recorded in the last 24 hours.'; // Never invent an empty trace.
  } // End graph update.
  try{paint(await requestDisplayHistoryRows(params,reader.signal,paint,metrics,null,false))} // Progressively paint prepared readings and retain cached intervals.
  catch(error){if(!reader.signal.aborted&&chart.isConnected){chart.hidden=true;status.textContent='Inside readings are temporarily unavailable.'}} // Honor navigation cancellation.
  finally{if(reader===roomHistoryRead)roomHistoryRead=null} // Release only this transaction.
} // End thermostat history.
var batterySaveQueue=Promise.resolve(); // Keep independent inline updates ordered when someone moves between fields quickly.
function bindBatteryCommit(form){ // Commit explicit edits through the same validation and readback as the device editor.
 form.onsubmit=function(event){ // A native change or Enter is the only commit gesture on Battery.
  event.preventDefault(); // Keep the current readings and scroll position.
  if(!form.querySelector('[data-setting-draft]'))return; // Never write merely on a refresh or a second blur.
  var changeId=form._committedEdit=(form._committedEdit||0)+1; // Only the newest committed edit in this group needs sending.
  batterySaveQueue=batterySaveQueue.then(function(){ // Wait for the preceding readback before using the next settings snapshot.
   if(changeId!==form._committedEdit||!form.querySelector('[data-setting-draft]'))return; // A later gesture or matching readback supersedes this work.
   return saveSettings({currentTarget:form,preventDefault:function(){}}); // Retain section validation, atomic profile submission and confirmed values.
  }).catch(function(){notify('Battery changes could not be saved. Review the highlighted fields.')}); // A failed request leaves its draft available.
 }; // End committed edit.
  form.addEventListener('change',function(event){ // Ordinary Battery fields retain automatic saves.
    if(!event.target.name||event.target.disabled)return; // The table submits a single structured draft.
    if(form.elements.charge_limit_profile?.value==='custom'&&form.elements.charge_limit_configured?.checked)return; // Wait for Save profile instead of activating a baseline while it is edited.
    form.requestSubmit(); // Presets and independent fields commit directly.
  }); // End inline battery commit.
 form.addEventListener('keydown',function(event){if(event.key==='Enter'&&event.target.type==='number'){event.preventDefault();event.target.blur()}}); // Commit the final numeric value without submitting twice.
} // A change made while typing remains a local draft.

function bindEquipmentPolicy(form){ // Restore the matching policy without copying any device credential to a draft.
  if(form.dataset.bound)return;form.dataset.bound='1'; // Sheet content survives the dashboard polling cycle.
  var key=form.dataset.equipmentPanel,notice=form.querySelector('[data-equipment-notice]'); // Keep feedback local.
  Array.from(form.elements).forEach(function(el){ // Restore by name so unrelated panel layout changes cannot shift inputs.
    if(!el.name||!equipmentDrafts.has(key+':'+el.name))return; // Skip actions and unchanged fields.
    var value=equipmentDrafts.get(key+':'+el.name); // Never substitute a default for a deliberate zero.
    if(el.type==='checkbox')el.checked=value;else el.value=value; // Preserve exact text including an unfinished blank.
    el.dataset.settingDraft='1';notice.textContent='Unsaved changes'; // State remains explicit after reopening.
  }); // Finish restoring before dependent fields synchronize.
  function edited(event){ // Keyboard, tap and thermostat adjustments share the same draft route.
    var el=event.target;if(!el.name||el.type==='password'||el.type==='file')return; // A policy contains no private credentials.
    el.dataset.settingDraft='1';equipmentDrafts.set(key+':'+el.name,draftValue(el));notice.textContent='Unsaved changes'; // Failed saves and navigation preserve the entered value.
  } // End local draft handler.
  form.addEventListener('input',edited);form.addEventListener('change',edited); // Selects need change on older mobile browsers.
  bindChargeLimitSettings(form);bindInverterRemoteSettings(form);form.onsubmit=saveSettings; // Reuse the existing API, cross-field validators and save readback.
  if(key==='line')bindLineConnection(form); // Keep the direct connection selection within the common page.
  if(key==='cabin')bindCabinTarget(form); // Only this sheet owns a temperature slider.
  if(key==='battery'&&form.elements.battery_chemistry){ // A type change must display the newly selected curve and eligible controls.
    var savedType=settings.battery_chemistry; // Never mix a previous type's limits into another chemistry.
    function changingType(){ // Disable the old profile until the new selection has been confirmed.
      var changing=form.elements.battery_chemistry.value!==savedType; // The existing saved values still belong to their original type.
      bankProfileKeys.forEach(function(k){var input=form.elements['bank_profile_'+k];if(input)input.disabled=changing}); // A change in chemistry never reprograms a charger.
      if(changing)notice.textContent=form.dataset.batteryInline!==undefined?'Updating battery type...':'Save to load settings for this battery type.'; // Explain the one explicit transition.
    } // End type selection.
    form.elements.battery_chemistry.addEventListener('change',changingType);changingType(); // Include drafts restored after leaving the page.
    form.addEventListener('solstice-battery-saved',function(){ // Keep the user on the same page and at the same scroll position.
      if(savedType===settings.battery_chemistry)return; // Preserve any simultaneous edits to unrelated fields.
      savedType=settings.battery_chemistry;var fields=form.querySelector('.settings-fields');if(!fields)return; // Ignore an editor that has been closed.
      fields.innerHTML=equipmentPolicyFields('battery',settings); // Replace the saved profile and chemistry-dependent controls in place.
      form.elements.battery_chemistry.addEventListener('change',changingType); // Reattach the handler to the new selector.
      if(devicePageState&&form.id==='equipmentPolicyForm')devicePageState.body=form.outerHTML; // Preserve the updated standalone form through later redraws.
    }); // End saved profile refresh.
  } // End chemistry-specific behavior.
  if(form.dataset&&form.dataset.batteryInline!==undefined)bindBatteryCommit(form); // Register after chemistry and charging dependencies are in sync.
} // End one-time policy bindings.

function equipmentSettingsActions(id,d){ // Expose device-specific settings only when their selected hardware is enabled.
  var type=d&&d.type,body='',serial=d&&d.id?String(d.id):String(id||'device'); // The user may enter by flow node, tile or registry row.
  function inline(key,label){ // Keep each policy visible in the selected device page without a submenu hop.
    var fields=equipmentPolicyFields(key,settings||{});if(!fields)return ''; // Omit policies unavailable on this controller.
    var formId='equipmentPolicy-'+key+'-'+serial.replace(/[^A-Za-z0-9_-]/g,'-'); // Give repeated device pages distinct form identities.
    return '<form class="equipment-settings-form" id="'+escapeHtml(formId)+'" data-equipment-panel="'+escapeHtml(key)+'" novalidate><section data-settings-panel="'+escapeHtml(key)+'"><h3>'+escapeHtml(label)+'</h3><div class="settings-fields">'+fields+'</div></section><p role="status" data-equipment-notice></p></form>'; // Reuse the existing policy fields and save path.
  } // End inline policy form.
  if(id==='battery'){ // Shared cell and charging policy belongs to the bank, never to every individual sensor.
    body+=inline('battery','Battery setup')+inline('charging','Charging limits'); // Keep one shared editor for each decision.
    if(configuredBattery())body+=inline('heater','Battery heater'); // A stand-alone shunt cannot control a heater.
  } // End battery actions.
  if(d&&(!localEquipmentType(type)||configuredLocalType(type)&&configuredLocalType(type).id===d.id)){ // Only a configured system role may change a shared output policy.
    if(type==='Inverter')body+=inline('inverter','Inverter settings'); // Keep configuration here and the complete interface trace in Health.
    if(type==='AC Charger'&&settings.line_supply_a)body+=inline('lineCharger','Charger settings'); // The full AC draw and DC rating belong to this charger.
    if(type==='PZEM-016'&&settings.line_supply_a)body+=inline('lineMeter','Line Power monitor'); // Resolve more than one installed meter here.
    if(type==='Generator')body+=inline('generator','Generator settings'); // Keep automatic operation with the configured unit.
  } // End local equipment actions.
  if(environmentType(type)&&d.role==='Cabin')body+=inline('cabin','Thermostat'); // Cabinet samples never become room heat demand.
  if(environmentType(type)&&d.role==='Cabinet'&&Number(settings.fan_do))body+=inline('temperature','Cabinet fan'); // Reuse the cabinet policy.
  if(id==='transfer'&&settings&&settings.transfer_design)body+=inline('transfer','Transfer settings'); // Keep legacy transfer timing beside its readback.
  return body; // Leave unsupported actions out of the device sheet.
} // End equipment actions.
function chargingLimitRows(s){ // Show the actual controlling probe, including upper-band limits.
  var policy=state&&state.charge_limit||{},required=historyFinite(s.required_c),lower=historyFinite(s.minimum_c); // A missing limit is different from a deliberate zero.
  var sameThreshold=lower&&required&&!s.cooling&&s.minimum_c===s.required_c&&!!s.minimum_exclusive===!!s.exclusive; // Keep distinct temperatures and boundary rules visible without repeating an identical minimum.
  var edge=s.cooling?(s.exclusive?'< ':'\u2264 '):(s.exclusive?'> ':'\u2265 '); // Respect inclusive and exclusive boundaries.
  return row('Cell temperature',lineValue(s.cell_c,' \u00b0C'))+row('Battery charge limit',lineValue(policy.effective_a,' A'))+ // Current applies to the whole battery.
    (lower?row('Charging minimum',(s.minimum_exclusive?'> ':'\u2265 ')+lineValue(s.minimum_c,' \u00b0C')):'')+ // The minimum differs from the temperature needed for full output.
    (required&&!sameThreshold?row(s.cooling?'Cool cells to':'Charger needs',edge+lineValue(s.required_c,' \u00b0C')):''); // Show the actual next usable boundary.
} // End shared charging limits.
function heatingRows(s){ // Separate the battery's reply from its independent heating indication.
  var status=heaterReason(s); // Match the status in Quick Controls.
  var feedback=s.heater_on===true?'Heating':s.heater_on===false&&!s.heat_requested?'Off':'Unconfirmed'; // An active timed command does not measure pad current.
  var detail=s.heat_reason==='Target reached'&&status==='Heater off'?row('Reason','Target reached'):''; // Keep the stop reason near its temperature.
  return row('Status',status)+row('Pad feedback',feedback)+row('Coldest cells',lineValue(s.heater_c,' \u00b0C'))+ // Use the same controlling pair as Overview.
    row(s.heat_for_charge?'Preheat target':'Heater target',lineValue(s.target_c,' \u00b0C'))+detail; // Keep charger limits and reasons in Operation.
} // End of shared battery heat rows.
function chargerRoomRows(s){ // Show measured solar and the applicable battery allowance in the same units.
  var room=chargerRoom(s),limit=state&&state.charge_limit||{}; // Use this snapshot only.
  if(stateLoadError||!limit.feedback_fresh||!limit.adaptive||!historyFinite(limit.solar_a))return ''; // Omit a total that cannot be verified.
  var rows=row('Solar output now',lineValue(limit.solar_a,' A',2)); // Distinguish actual production from rated battery current.
  if(!room)return rows; // Show the individual sources only if the requested charger cannot start.
  room.solar.forEach(function(source){ // Match readings to the owner's equipment names.
    if(!source.id||!historyFinite(source.amps)||source.amps<=0)return; // A zero output cannot explain a hold.
    var device=configuredDevice(source.id); // Use the saved name when available.
    rows+=row(device&&device.name||source.id,lineValue(source.amps,' A',2)); // Each contributor reports current delivered, never its rating.
  }); // End measured solar contributions.
  if(room.reserved>0)rows+=row('Other chargers',lineValue(room.reserved,' A')); // Only switch-only devices need their full output available.
  return rows+row('Available for this charger',lineValue(room.free,' A')); // The required current appears on the adjacent row.
} // End charge limit details.
function lineHeadroomRows(s){ // Explain the actual Line Power test at the point where the operator sees the countdown.
  if(!['Checking AC current','Charger restart delay','Appliances using Line Power'].includes(s.reason)||s.relay_on!==false)return ''; // The measured total below only represents other appliances while the relay is off.
  if(![s.supply_a,s.full_draw_a,s.reserve_a].every(historyFinite))return ''; // Do not invent a limit for an unconfigured circuit.
  var room=s.supply_a-s.full_draw_a-s.reserve_a; // Keep the same allowance as the controller.
  return row('Other appliances',lineValue(s.current_a,' A'))+row('Maximum before charging',lineValue(room,' A')); // Explain the observed value and the required maximum.
} // End supply check.
function lineChargerGroups(s){ // Explain appliance priority and battery permission in one place.
  var shunt=configuredShunt('AC charger DC'),meter=shunt&&shuntMeter(shunt.id); // Only the dedicated DC shunt can measure this charger.
  var observed=!shunt?'Not metered':meter&&meter.fresh===true?lineValue(meter.current_a,' A'):'Unavailable'; // Bank current includes the other sources and loads.
  var mode=state.solar_automation&&state.solar_automation.mode||settings.mode; // This is the system mode, independent of the charger switch.
  return deviceGroup('Operation',row('Status',lineChargerWaitingForHeat(s)?'Waiting for heat':acChargerWait(s)||s.reason||'Unavailable')+(lineChargerWaitingForHeat(s)&&s.reason?row('Charge decision',s.reason):'')+row('Mode',mode==='active'?'Active':mode==='storage'?'Storage':'Unavailable')+ // Lead with the reason.
    row('Request',s.requested==null?'Unavailable':s.requested?'Yes':'No')+row('Permission',s.permitted==null?'Unavailable':s.permitted?'Allowed':'Waiting')+ // Do not equate demand and permission.
    row('Command',s.commanded==null?'Unavailable':s.commanded?'On':'Off')+row('Charger relay',chargerEnableLabel(s.relay_on))+row('Measured output',observed))+ // Separate feedback and actual charging.
    deviceGroup('Line Power',lineHeadroomRows(s)+row('Connected supply',lineValue(s.supply_a,' A',0))+row('Total current',acFlowState().ats_source==='line_power'?lineValue(s.current_a,' A',3):'Unavailable')+ // Never attribute inverter current to Line Power.
    row('Charger draw from Line Power',s.full_draw_a>0?lineValue(s.full_draw_a,' A',3):'Not set')+row('Reserve',lineValue(s.reserve_a,' A')))+ // Explain the budget before a start.
    deviceGroup('Battery',row('Maximum to battery',lineValue(s.output_a,' A'))+chargingLimitRows(s)+chargerRoomRows(s)+row('Net battery current',lineValue(s.net_a,' A')))+deviceGroup('Heating',heatingRows(s)); // Use the same bank limits as Battery.
} // End AC charger readings.
function lineChargerControls(d,s){ // Both manual and automatic requests follow the same controller permissions.
  var disabled=!!stateLoadError||!s.installed,manual=s.auto===false&&s.requested===true; // Show the requested mode even while charging is held.
  var power=quickCommandRow('Manual On',d.name+' manual',manual,d.id,'mode',manual?'off':'on',disabled,'Requests charging within the available limits.',true); // A manual request cannot override protection.
  var auto=quickCommandRow('Auto',d.name+' automatic',s.auto===true,d.id,'mode',s.auto?'off':'auto',disabled,'Follow the battery charging request.',false); // Leaving Auto starts in Off.
  return deviceCommands(quickControlTile('Charging','',power,'',false,auto,'charger'),'Power'); // Follow the same switch columns as the inverter.
} // End AC charger controls.
function lineConnectionMarkup(){ // Choose the actual connection here, without exposing unrelated charger settings.
  var selected=settings&&settings.line_supply_a,live=lineLive(),value=selected||live.supply_a; // Never substitute the battery rating.
  var choices=[15,20,30,50].map(function(amps){ // Use the standard equal-width segmented control.
    return '<button type="button" data-line-amps value="'+amps+'" aria-pressed="'+(value===amps)+'"'+(!selected?' disabled':'')+'>'+amps+' A</button>'; // Commit one deliberate selection.
  }).join(''); // Keep all four ratings on one row.
  return '<form class="equipment-settings-form" data-equipment-panel="line" novalidate><section data-settings-panel="line"><h3>Connected supply</h3><div class="settings-fields"><div class="wide section-tabs line-choices" role="group" aria-label="Line Power connection">'+choices+'</div><input type="hidden" name="line_supply_a" value="'+escapeHtml(value||'')+'"></div></section><p role="status" data-equipment-notice></p></form>'; // Feedback stays with the changed value.
} // End connection control.
function bindLineConnection(form){ // One selection saves only the connected supply.
  var buttons=Array.from(form.querySelectorAll('[data-line-amps]')),input=form.elements.line_supply_a; // Keep the current value visible while saving.
  buttons.forEach(function(control){control.onclick=async function(){ // No dialog or secondary page.
    if(form.inert||input.value===control.value)return; // Suppress redundant writes.
    var before=input.value;input.value=control.value;form.inert=true; // One request at a time.
    try{ // Keep the last confirmed value when the save fails.
      if(!await saveSettings({currentTarget:form,preventDefault:function(){}})){input.value=before;return} // Use the existing verified settings response.
      buttons.forEach(function(item){item.setAttribute('aria-pressed',String(item.value===input.value))}); // Update the selected segment only after readback.

      if(form.isConnected)refreshDevicePage(); // Leave the live measurements in place.
    }finally{form.inert=false} // Restore interaction on success or error.
  }}); // End selection binding.
} // End Line Power save.
function openLineConnection(opener,renderNow){ // The plug and transfer switch own different actions.
  var s=lineLive(),supply=settings&&settings.line_supply_a||s.supply_a,f=acFlowState(); // One supply for both AC decisions.
  var status=s.memory_fault?'Check fault memory':s.overload?'Overload':f.ats_source==='line_power'?'Supplying camper':f.source_b_available===true?'Available':f.source_b_available===false?'Disconnected':'Unavailable'; // Separate plug availability and contact position.
  var current=f.ats_source==='line_power'?lineValue(s.current_a,' A',3):'Unavailable'; // Do not attribute inverter output to Line Power.
  var body=deviceGroup('Line Power',row('Status',status)+row('Current',current)+row('Voltage',f.ats_source==='line_power'?lineValue(s.voltage_v,' V'):'Unavailable')); // Keep the meter and connection together.
  showDeviceDetail('Line Power',deviceColumns(deviceReadings(body),lineConnectionMarkup()),opener,'line_power',lineValue(supply,' A',0),'Supply limit',null,'',false); // Reuse the standard full page with a direct Back action.
  devicePageState.linePower=true;if(renderNow!==false)render(); // Refresh telemetry without replacing an in-flight selection.
} // End Line Power page.
function showTransferDetails(opener){
  if(opener&&opener.dataset.acKind==='line_power'){openLineConnection(opener);return} // The Line Power plug opens the supply selector. // Read controller-confirmed supply and the downstream AC monitor independently.
  var meter=configuredPzemAc(),sample=meter&&pzemAcReading(meter.id),live=sample&&sample.fresh===true; // Supply loss can power down the downstream instrument.
  var body='<section class="device-group"><h3>Supply and output</h3>'+transferDetailReadings()+'</section>'; // Keep demand and contact positions distinct.
  if(meter)body+=deviceGroup('Camper AC',row('Voltage',live&&historyFinite(sample.voltage_v)?number(sample.voltage_v,1,' V'):'Unavailable')+row('Power',live&&historyFinite(sample.power_w)?number(sample.power_w,0,' W'):'Unavailable')); // Never infer voltage from coil state.
  if(settings&&settings.transfer_design){ // Present the transfer's own live configuration without leaving the page.
    var assignments=dualTransferInstalled()?['inverter_contactor_do','line_power_contactor_do']:['ats_transfer_assist_do']; // Resolve only the selected hardware.
    var roleNames=ioRoleNames(settings); // Use exactly the same labels as Wiring.
    body+=deviceGroup('Channel assignments',assignments.concat(['source_a_di','source_b_di','ats_position_a_di','ats_position_b_di','camper_ac_di']).map(function(key){ // Include both sources, both positions and output feedback.
      var channel=Number(settings[key]); // Never assign a default pin for an empty channel.
      return row(roleNames[key],Number.isInteger(channel)&&channel>0&&channel<=8?(key.endsWith('_do')?'RO':'DI')+channel:'Unassigned'); // Display the actual saved channel.
    }).join('')); // Match the other device reading groups.
  } // End assignment details.
  body=deviceReadings(body); // Keep the assignments on the same surface as supply state.
  if(!dualTransferInstalled()&&settings&&settings.transfer_design)body+=equipmentSettingsActions('transfer',null); // Existing single-switch installations retain timing controls inline.
  showDeviceDetail('AC transfer switch',body,opener,'transfer',acSupplyLabel(acFlowState()),'Camper AC supply'); // Do not issue commands on entry.
} // End transfer details.
function shuntReadings(meter,input){
  var value=function(v,d,u){return meter&&meter.fresh&&historyFinite(v)?number(v,d,u):'Unavailable'};
  return row(input?'DC input voltage':'Voltage',value(meter&&meter.voltage_sense_v,2,' V'))+row(input?'DC input current':'Load current',value(meter&&meter.load_current_a,1,' A'))+row(input?'DC input power':'Load power',value(meter&&meter.load_power_w,0,' W'));
}
function circuitReadings(d,m=shuntMeter(d.id)){ // The device page passes the exact sample used in its heading.
  var signed=shuntIsSigned(d.role); // Branches that carry both directions use the signed fields.
  function reading(k,decimals,unit){return m&&m.fresh===true&&historyFinite(m[k])?number(m[k],decimals,unit):'Unavailable'} // Never display stale values as fresh or missing power as zero.
  return row('Voltage',reading('voltage_sense_v',2,' V'))+row('Current',reading(signed?'current_a':'load_current_a',2,' A'))+row('Power',reading(signed?'power_w':'load_power_w',1,' W')); // Use current after the meter's configured orientation.
} // Keep voltage, current and power in one group.
function circuitPanels(section,role,inPage){ // Share measurements between a tab and its corresponding detail sheet.
  return shuntsForSection(section).filter(function(d){return !role||d.role===role}).map(function(d){ // Keep AC and vehicle charging distinct.
    if(inPage)return deviceGroup(d.name||shuntCircuitTitle(d.role),circuitReadings(d)); // Keep the circuit on the same reading surface as its device.
    return '<section class="sheet battery-subpanel"><h3>'+escapeHtml(d.name||shuntCircuitTitle(d.role))+'</h3><div class="rows">'+circuitReadings(d)+'</div></section>'; // Escape the user-entered name once.
  }).join(''); // Render no placeholder for absent hardware.
} // Leave aggregate power and controller telemetry unchanged.
function deviceColumns(readings,setup){ // Use a single full page for all equipment, including an offline or unassigned unit.
 var editor=setup?'<div class="sheet equipment-setup">'+setup+'</div>':''; // Keep fields directly accessible without opening another page.
 return (readings?'<div class="equipment-live">'+readings+'</div>':'')+editor; // The reading column collapses naturally when no live fields apply.
} // Never create a blank sibling to fill a layout gap.
function deviceReadings(body){ // Use one full-width, continuous list of device measurements.
 return body?'<div class="sheet equipment-readings">'+body+'</div>':''; // Reuse the Battery grouping and omit an empty list.
} // Leave each native form outside the live readouts.
function deviceCommands(rows,caption){ // Use Controls for live actions without repeating device navigation.
 if(!rows)return ''; // A monitoring-only device has no command group.
 var heading=caption?'<div class="equipment-labels"><h2>'+escapeHtml(caption)+'</h2><span>Manual On</span><span>Auto</span></div>':''; // Live control pairs stay aligned with the equipment header.
  return '<div class="command-lists equipment-commands"><div class="equipment-bank">'+heading+rows+'</div></div>'; // Place the same control bank directly alongside the primary measurement.
} // Preserve the same switches everywhere.

function deviceGroup(title,rows,service,paired){ // Use one grouped-list presentation for every device family.
 if(!rows)return ''; // Omit genuinely empty groups.
 return '<section class="device-group'+(service?' device-service':'')+(paired?' cell-series':'')+'"><h3>'+escapeHtml(title)+'</h3><div class="rows">'+rows+'</div></section>'; // Keep service readings visible without a nested disclosure step.
}
function puhReading(d){return (state.inverter_readings||[]).find(function(r){return r.id===d.id&&(!r.address||r.address.toUpperCase()===puhAddressOf(d))})||{}} // Never carry values across an inverter replacement.
function puhDeviceGroups(d,r){ // Show operating state first. Keep AC input and AC output separate from the wired controls.
  var fresh=r.fresh===true,missing=fresh?'Not reported':'Unavailable'; // Silence is never a measured zero.
  function value(key,digits,unit){return fresh&&historyFinite(r[key])?number(r[key],digits,' '+unit):missing} // Apply the normal Solstice number format.
  var mode=['Starting','Waiting','Starting','Starting','Line Power','Inverting','To Line Power','To inverter','Hybrid','','Off','Fault','Load sensing']; // Use the actual mode word, not the remote command.
  var name=String(r.model||''),size=name.match(/^(?:RIV12|R-INVT-PUH1-)([123])0/); // Size comes only from the verified model.
  var status=row('Model',size?'PUH '+size[1]+'000 W':'Renogy PUH')+row('Bluetooth',escapeHtml(r.status||'Searching')); // Show the selected profile even while disconnected.
  if(fresh&&mode[r.mode])status+=row('Mode',mode[r.mode]); // Do not invent a mode from a voltage reading.
  if(!fresh&&historyFinite(r.age_s))status+=row('Last reading',number(r.age_s,0,' s ago')); // A stale reading cannot be mistaken for live data.
  var warnings={0:'Low battery voltage',1:'High battery voltage',2:'AC input current',3:'Output overload',4:'AC input voltage high',5:'AC input voltage low',6:'High temperature',15:'Storage error'}; // Renogy warning word.
  if(fresh&&r.warnings){var messages=Object.keys(warnings).filter(function(bit){return r.warnings&(1<<bit)}).map(function(bit){return warnings[bit]});status+=row('Warning',messages.join(' · ')||'Check inverter')} // Only show active conditions.
  var faults={1:'Low battery voltage',3:'Battery disconnected',5:'Battery overcurrent',6:'High battery voltage',12:'AC input lost',13:'Bypass overload',14:'Output overload',17:'Output short circuit',20:'High temperature',21:'Fan fault',28:'AC connections reversed'}; // Retain the device code for service.
  if(fresh&&Array.isArray(r.faults)&&r.faults.length)status+=row('Fault',r.faults.map(function(code){return (faults[code]||'Code')+' '+Number(code)}).join(' · ')); // Never label unknown faults clear.
  var dc=row('Battery voltage',value('battery_v',1,'V'))+row('Battery current',value('battery_a',1,'A'))+row('Temperature',value('temperature_c',1,'°C')); // No shunt substitution.
  var output=row('Voltage',value('ac_out_v',1,'V'))+row('Current',value('ac_out_a',2,'A'))+row('Frequency',value('ac_out_hz',2,'Hz')); // Inverter output only.
  if(fresh&&historyFinite(r.load_va))output+=row('Apparent power',value('load_va',0,'VA')); // Real load power is in the title.
  var input=row('Voltage',value('ac_in_v',1,'V'))+row('Current',value('ac_in_a',2,'A'))+row('Frequency',value('ac_in_hz',2,'Hz')); // AC input is not battery current.
  return deviceGroup('Inverter',status)+deviceGroup('AC output',output)+deviceGroup('DC input',dc)+deviceGroup('AC input',input); // Use the shared page rows and headings.
} // The existing editor below keeps the wired switch and relay mapping.
function localEquipmentDetailMarkup(d){ // Preserve the installed I/O map without making relay pins the headline.
  var live=localDeviceRecord(d)||{},pair=String(d.serial||'').split(','); // Use this configured record, including installations with spare channels.
  var input=Number(live.input==null?pair[0]:live.input),output=Number(live.output==null?pair[1]:live.output); // Omit measurements the owner did not wire.
  var contact=input?row('Feedback',live.feedback_known===true&&typeof live.active==='boolean'?(live.active?'Active':'Inactive'):'Unavailable'):''; // Measured state stays independent of the request.
  var command=output?row('Requested',typeof live.command_on==='boolean'?(live.command_on?'On':'Off'):'Unavailable'):''; // Pin and latch diagnostics belong in Health.
  return deviceGroup('Status',contact+command); // Wiring assignments appear only once in the editable fields.
}
var detailOpener=null,devicePageState=null,devicePageFocusPending=false,devicePageRefreshing=false; // Keep the selected equipment in the normal dashboard view.
function deviceValueText(value,label){ // Make the useful number easy to scan and keep the unit attached.
  var text=String(value||'Unavailable'),reading=text.match(/^([+\-\u2212]?\d+(?:[.,]\d+)?)\s*(%|W|kW|Wh|kWh|A|V|\u00b0C)$/); // Only split known units from numeric values.
  return reading?escapeHtml(reading[1])+'<small>'+(reading[2]==='%'?'':'\u00a0')+escapeHtml(reading[2])+'</small>':liveStatusText(text,label); // Keep measurements formatted and identify a live On state.
} // Preserve words like Off and Unavailable.
function deviceToday(d){ // Put today's energy beside the live reading, independent of charging permission.
  if(!d.reading||!d.sourceId||d.sourceId==='battery'||d.sourceId==='system'||d.reading==='Disabled')return ''; // The bank already has signed daily totals and the system is not a meter.
  var record=configuredDevice(d.sourceId); // Only display energy attributable to this piece of equipment.
  if(!record||record.type==='JBD'||environmentType(record.type)||record.type==='SmartShunt'&&shuntIsSigned(record.role))return ''; // No duplicate energy for a battery sensor, thermometer or bidirectional circuit.
  var key=deviceDailyKey(d.sourceId),day=dailyRecord(key),wh=day&&dailyWh(key); // Use the existing summary, never another request.
  if(!day||!historyFinite(wh))return ''; // Do not present an unknown total as a measured zero.
  return '<span>'+(day.basis==='inferred_source'?'Today, estimated':'Today')+'</span><strong>'+deviceValueText(number(wh,0,' Wh'))+'</strong>'; // Keep estimates identified without a second panel.
} // End compact daily energy.
function deviceStatusLine(d){ // Tell the owner what is happening before showing detailed readings.
  if(!d.sourceId||d.fault||d.reading==='Disabled'||!state)return ''; // Faults already have their own alert above the controls.
  var record=configuredDevice(d.sourceId),charger=(state.controllers||[]).find(function(unit){return unit.id===d.sourceId}); // Always use this device, even with several of one kind.
  if(charger){ // A permission to charge is independent of actual production.
    var status=chargerOperatingStatus(charger); // Keep the confirmed operating state consistent with Solar.
    if(!charger.fresh||charger.manual_stop_requested||chargerFault(charger))return status; // Do not attribute a manual stop or a fault to storage mode.
    var pause=chartChargePause(); // Reuse the reason and configured restart level already shown on Overview.
    if(pause&&charger.charging_enabled===false&&status==='Online \u00b7 Off'&&Number(charger.charge_power_w)<0.5)return 'Off \u00b7 '+pause; // Explain why automatic charging is currently off.
    var stage=solarStageSummary(charger); // The operating stage can be idle or Night even when charging is allowed.
    return chargerEnableLabel(solarControllerChargeState(charger))+(stage?' \u00b7 '+stage:''); // Match Overview without inferring output from charger permission.
  } // End the charger summary.
  if(record&&record.type==='JBD'){ // Make the pack direction clear without requiring the user to interpret a sign.
    var battery=jbdReadingsFor(record); // Bind this summary to the selected battery.
    if(!battery||!battery.fresh)return 'Waiting for battery readings'; // Never reuse old battery current as a present direction.
    if(battery.protection_flags)return 'Battery protection active'; // Lead with an active protection when reported.
    if(historyFinite(battery.current_a))return batteryCurrentDirection(battery); // A measured zero means no current in either direction.
  } // End individual battery summary.
  if(record&&record.type==='SmartShunt')return shuntCircuitTitle(record.role)===d.label?'':shuntCircuitTitle(record.role); // Name the measured circuit once.
  if(record&&record.type==='Inverter'&&record.system_role===true){ // Use voltage feedback independently of the remote command.
    var flow=acFlowState(); // Share the same input as the power map.
    return d.commands?'':acFlowStatus(flow.source_a_available,'Inverter AC available','Inverter AC off'); // Keep output voltage separate from transfer position.
  } // End the inverter summary.
  return ''; // Avoid filler when there is no extra state to explain.
} // End live status wording.
function devicePageMarkup(){ // Render equipment details as a first-class page while preserving the six-tab shell.
  var d=devicePageState;if(!d)return ''; // A normal tab renders when no equipment is selected.
  var back=pages().find(function(item){return item.id===d.previousPage}),backLabel=back?back.label:'previous view'; // Keep the breadcrumb tied to the originating tab.
  var previous='<button type="button" class="device-page-back" data-device-page-back aria-label="Back to '+escapeHtml(backLabel)+'"><svg aria-hidden="true" viewBox="0 0 14 24"><path d="M12 2 2 12l10 10"/></svg>Back</button>'; // Make the exit a visible navigation action on every equipment page.
  var symbol='<span class="accessory-symbol" data-symbol="'+escapeHtml(d.icon||'system')+'" aria-hidden="true">'+glyph(d.icon||'system')+'</span>'; // Reuse the equipment icon from Controls in the reading, leaving the page title alone.
  var reading=d.reading?'<div class="device-reading"><span>'+escapeHtml(d.label)+'</span><strong>'+deviceValueText(d.reading,d.label)+'</strong><p data-device-status>'+escapeHtml(deviceStatusLine(d))+'</p></div>':''; // Preserve the equipment symbol even without a measured value.
  var metric=d.reading||d.commands?'<section class="sheet equipment-summary"><div class="equipment-primary">'+symbol+reading+'<div class="equipment-today">'+deviceToday(d)+'</div></div>'+(d.commands||'')+'</section>':''; // Pair the main measurement with the same live switches as Overview.
  var alert=d.fault?'<p class="device-alert" role="status">'+escapeHtml(d.fault)+'</p>':''; // Keep real equipment faults visible above the readings.
  return sectionTitle('',d.title,'','',previous)+'<section class="device-page" data-device-page aria-label="'+escapeHtml(d.title)+'">'+alert+metric+'<div class="equipment-page">'+d.body+'</div>'+deviceSaveMarkup()+'</section>'; // One edit action serves the complete route.
}
function resolveDetailOpener(opener){ // Recover a replaced source button after polling or a page switch.
  if(opener&&!opener.isConnected)opener=opener.hasAttribute('data-cabin-thermostat')?q('[data-cabin-thermostat]'):opener.hasAttribute('data-phone-open')?q('[data-phone-open]'):opener.hasAttribute('data-transfer-details')?Array.from(document.querySelectorAll('[data-transfer-details]')).find(function(el){return el.dataset.acKind===opener.dataset.acKind}):Array.from(document.querySelectorAll('#app [data-device]')).find(function(el){return el.dataset.device===opener.dataset.device}); // Resolve the current rendered trigger by stable identity.
  return opener; // Leave focus unset when the originating control no longer exists.
}
function closeDeviceDetail(){ // Return to the originating tab and focus its equipment control.
  if(!devicePageState){return} // Standalone Add Device still owns the modal close path.
  if(typeof stopThermostatHistory==='function')stopThermostatHistory(); // Do not leave a hidden chart request after Back.
  var returnScroll=devicePageState.previousScroll,priorOpener=detailOpener; // Capture focus and scroll before clearing the page.
  if(hardwareWizard&&hardwareWizard.inline)hardwareWizard=null; // Release an inline editor before replacing its page.
  devicePageState=null;detailOpener=null;devicePageFocusPending=false;render(); // Restore the normal app content and six-tab navigation.
  window.scrollTo({top:returnScroll||0,behavior:'instant'}); // Return to the saved reading position.
  var opener=resolveDetailOpener(priorOpener);if(opener&&opener.focus)opener.focus({preventScroll:true}); // Preserve keyboard and touch context.
}
function deviceSaveMarkup(){ // A single device action appears only when the user has something to save.
 return '<div class="device-save" data-device-save hidden><p role="status"></p><button class="action primary" type="button">Save</button></div>'; // This action never sends immediate switch commands.
} // Keep the inactive page free of save buttons.
function allowDeviceExit(){ // Back and the six tabs share draft protection.
 var root=document.querySelector('[data-device-page]');if(!root||!root.deviceDirty)return true; // Most navigation is read-only.
 if(root.deviceSaving)return false; // Remain on the active device during a write.
 if(!window.confirm('Discard unsaved changes?'))return false; // A cancelled exit retains the exact field values.
 root.querySelectorAll('[data-equipment-panel] [data-setting-draft]').forEach(function(el){equipmentDrafts.delete(el.form.dataset.equipmentPanel+':'+el.name)}); // Explicit discard is local to this page.
 return true; // All immediate equipment commands have independent confirmation.
} // Preserve drafts when the user keeps editing.
function bindDeviceEditing(root){ // Combine local device identity, shared policies and actual charger setpoints in a single submission.
 var actions=root.querySelector('[data-device-save]');if(!actions||root.deviceEditing)return;root.deviceEditing=true; // Bind once per routed document.
 var save=actions.querySelector('button'),status=actions.querySelector('p'),record=root.querySelector('#hardwareWizard'),wizard=hardwareWizard; // Keep a stable owner through asynchronous reads.
 var initial=new Map(),fields='input[name],select[name],textarea[name],input[data-charge-profile]'; // Exclude live switch commands and other page navigation.
 function value(el){return el.type==='checkbox'?el.checked:el.value} // Preserve zero, false and explicit clearing.
 root.querySelectorAll(fields).forEach(function(el){initial.set(el.name||el.id,value(el))}); // Keep credentials in page memory only.
 function changed(el){ // Read each live setpoint against its verified value, never a stale initial snapshot.
  if(el.hasAttribute('data-charge-profile'))return el.value===''?el.dataset.readback!=='':Number(el.value)!==Number(el.dataset.readback); // Ignore formatting-only edits.
  return value(el)!==initial.get(el.name||el.id)||el.hasAttribute('data-setting-draft')&&!root.deviceEditingStarted; // Also recover a failed policy draft after re-entry.
 } // Hardware forms have no shared global draft.
 function dirty(){return Array.from(root.querySelectorAll(fields)).filter(changed)} // Re-evaluate transport-dependent fields after a picker change.
 function update(event){ // Restore the uncluttered page when the last edit is reversed.
  if(root.deviceSaving)return; // Ignore programmatic repaints in progress.
  if(event){root.deviceEditingStarted=true;status.textContent='';if(record)record.querySelector('#wizardError').textContent=''} // Clear only outdated validation feedback.
  var edits=dirty();root.deviceDirty=edits.length>0;actions.hidden=!root.deviceDirty; // No layout change for live refreshes.
  if(event&&event.target.name&&event.target.form&&event.target.form.dataset.equipmentPanel&&!changed(event.target)){ // Reverting a change also abandons its stored draft.
   delete event.target.dataset.settingDraft;equipmentDrafts.delete(event.target.form.dataset.equipmentPanel+':'+event.target.name); // Keep unrelated drafts intact.
  } // Disabled inputs are handled by their owning validator.
 } // Do not offer an empty save.
 function message(form){ // Reveal the exact failing group instead of hiding an error below the fold.
  var notice=form&&form.querySelector('[data-equipment-notice],#wizardError,[data-profile-result]'); // Each owner already supplies its reason.
  if(notice)notice.scrollIntoView({block:'center'}); // Keep the problem within the working area.
  return new Error(notice&&notice.textContent&&notice.textContent!=='Unsaved changes'?notice.textContent:'Check the edited values.'); // Avoid the appearance of success after rejection.
 } // Inline messages remain available to screen readers.
 async function commit(event){ // One submit operation for keyboard, touch and pointer.
  event.preventDefault();if(root.deviceSaving||!root.isConnected)return; // Prevent overlapping writes.
  var edits=dirty();if(!edits.length)return; // Do not resend unchanged values.
  var policies=Array.from(new Set(edits.map(function(el){return el.form}).filter(function(f){return f&&f.dataset.equipmentPanel}))); // Only the changed owners contribute payloads.
  var hardware=record&&edits.some(function(el){return el.form===record}),voltages=edits.filter(function(el){return el.hasAttribute('data-charge-profile')}); // Keep physical setpoints distinct from SD settings.
  var guard=function(form,preflight){return {currentTarget:form,preventDefault:function(){},devicePage:true,preflight:preflight}}; // Use the same field checks as each native editor.
    root.deviceSaving=true;save.disabled=true;status.textContent='Saving...'; // Keep feedback in the standard device action area.
  var forms=Array.from(root.querySelectorAll('form'));forms.forEach(function(f){f.inert=true}); // Hold the exact edited values until readback.
  try{ // Complete local validation before sending any of the writes.
   var invalid=edits.find(function(el){return !el.disabled&&!el.checkValidity()}); // Native ranges and steps apply to every visible field.
   if(invalid){invalid.form.inert=false;invalid.reportValidity();throw new Error('Check the highlighted value.')} // Keep the attempted edit.
   if(hardware&&(wizard!==hardwareWizard||!await saveHardwareWizard(guard(record,true))))throw message(record); // Reuse the actual connection and assignment validator.
   for(var form of policies)if(!await saveSettings(guard(form,true)))throw message(form); // No policy write on incomplete input.
   if(voltages.length){ // An order change must never temporarily put float above absorption.
    var absorption=root.querySelector('[data-charge-field="absorption"]'),floating=root.querySelector('[data-charge-field="float"]'); // Read the proposed pair.
    if(voltages.some(function(el){return el.disabled||!el.value||!el.dataset.readback}))throw new Error('Wait for a current charger reading.'); // Preserve offline edits.
    if(absorption&&floating&&floating.value&&absorption.value&&Number(floating.value)>Number(absorption.value))throw new Error('Float must be at or below absorption.'); // Reject the pair together.
    if(voltages.length===2&&Number(absorption.value)<Number(floating.dataset.readback))voltages.reverse(); // Lower float first when the new pair sits below the current float.
    if(hardware&&edits.some(function(el){return el.form===record&&/^setup_(address|transport|serial|tcp_port|modbus_unit_id|key|pairing_pin)$/.test(el.name)}))throw new Error('Save the connection before adjusting the replacement charger.'); // Never redirect a pending setpoint to a different unit.
   } // Each write is individually acknowledged by its device.
   for(var group of policies){ // Serialize separate controller settings requests where the page owns multiple policy groups.
    if(!root.isConnected||!await saveSettings(guard(group,false)))throw message(group); // Stop on the first rejected group.
    group.querySelectorAll(fields).forEach(function(el){initial.set(el.name||el.id,value(el))}); // Repeated attempts do not resend accepted fields.
   } // Independent hardware and register writes use their own acknowledgement.
   for(var input of voltages)if(!root.isConnected||!await saveChargerVoltage(input))throw message(input.form); // Retain failed values and acknowledged setpoints separately.
   if(hardware&&(!root.isConnected||hardwareWizard!==wizard||!await saveHardwareWizard(guard(record,false))))throw message(record); // Apply any identity changes last.
   if(!root.isConnected)return; // Prevent a late completion from replacing a different page.
   root.deviceDirty=false;actions.hidden=true;status.textContent='';notify('Saved'); // All changed owners acknowledged their updates.
   if(hardware){ // Replace the setup fields with the confirmed registry record, forgetting private entry values.
    var top=window.scrollY,back=devicePageState.previousScroll,source=devicePageState.sourceId,opener=detailOpener; // Keep the original return destination through a device save.
    if(environmentType(wizard.type))source=wizard.id||climateLocation(wizard.role)?.id; // Find the controller-assigned ID even when an empty location just became a device.
    hardwareWizard=null; // Reopen from confirmed settings instead of a previous draft.
    if(!source){closeDeviceDetail();return} // A removed assignment has no saved page to reopen.
    detail(source,opener); // Follow a changed sensor assignment to the controls it now serves.
    if(devicePageState)devicePageState.previousScroll=back;window.scrollTo({top:top,behavior:'instant'}); // Stay on the edited device.
   } // Standalone policy and register values are already refreshed in place.
  }catch(error){status.textContent=error.message||'Could not save changes.';actions.hidden=false} // Keep drafts available after interrupted or incomplete writes.
  finally{forms.forEach(function(f){f.inert=false});root.deviceSaving=false;save.disabled=false} // Restoration is local to this exact page.
 } // A single result is shown after all affected operations.
 root.addEventListener('input',update);root.addEventListener('change',update);save.onclick=commit; // Include dynamic identity fields and keyboard adjustments.
 root.querySelectorAll('form').forEach(function(form){form.onsubmit=commit});update(); // Enter and Save follow the same path.
} // Immediate equipment actions keep their existing command handlers.
function bindDevicePage(){ // Bind the normal-page detail controls after every render and live refresh.
  var root=q('[data-device-page]');if(!root)return; // Other tabs have no device page controls.
  var back=q('[data-device-page-back]');if(back)back.onclick=function(){if(allowDeviceExit())closeDeviceDetail()}; // The visible breadcrumb is the only dismissal route.
  document.querySelectorAll('.device-page .equipment-settings-form[data-equipment-panel]').forEach(bindEquipmentPolicy); // Reuse drafts and the normal settings save endpoint.
  bindInlineHardware();bindDeviceEditing(root); // Every entry point owns the same bindings, including return from a command.
  if(devicePageState&&devicePageState.thermostat)void loadThermostatHistory(devicePageState.sensor); // Keep the chart beside the actual thermostat.
  if(devicePageFocusPending){devicePageFocusPending=false;if(back&&document.activeElement&&document.activeElement.matches?.(':focus-visible'))back.focus({preventScroll:true})} // Announce the page without hiding its breadcrumb.
}
function showDeviceDetail(title,body,opener,icon,reading,label,fault,sourceId,renderNow,commands){ // Carry the primary controls independently of connection settings.
  detailOpener=opener||document.activeElement;devicePageState={title:title,body:body,icon:icon,reading:reading,label:label,fault:fault,sourceId:sourceId||'',commands:commands||'',previousPage:page,previousScroll:window.scrollY};devicePageFocusPending=!devicePageRefreshing; // Preserve the originating tab and avoid stealing focus during a telemetry redraw.
  if(renderNow!==false)render(); // The app renderer keeps the shared header, bottom navigation and sunlight scene mounted.
}
function updateDevicePageReadings(){ // Copy fresh values into read-only rows without replacing active forms or focus.
  var root=q('[data-device-page]');if(!root||!devicePageState)return; // Leave non-registry reports untouched.
  var scratch=document.createElement('div');scratch.innerHTML=(devicePageState.commands||'')+'<div class="equipment-page">'+devicePageState.body+'</div>'; // Refresh command state without replacing active inputs.
  var currentMetric=root.querySelector('.device-reading'),freshReading=devicePageState.reading||'Unavailable';if(currentMetric){var label=currentMetric.querySelector('span'),value=currentMetric.querySelector('strong');if(label)label.textContent=devicePageState.label||'';if(value)value.innerHTML=deviceValueText(freshReading);var note=currentMetric.querySelector('[data-device-status]');if(note)note.textContent=deviceStatusLine(devicePageState)} // Update the prominent reading in place.
  var today=root.querySelector('.equipment-today'),energy=deviceToday(devicePageState);if(today&&today.innerHTML!==energy)today.innerHTML=energy; // Keep the day's total current across midnight without replacing active fields.
  var actions=root.querySelector('.equipment-commands'),freshActions=scratch.querySelector('.equipment-commands'); // Update live command attributes without changing unsaved setup fields.
  if(actions&&freshActions){ // Keep focus on the operator's selected switch.
    var previous=Array.from(actions.querySelectorAll('.quick-power-switch')),incoming=Array.from(freshActions.querySelectorAll('.quick-power-switch')); // Compare the same installed device.
    if(previous.length===incoming.length)previous.forEach(function(control,index){ // Never substitute electrical state from another device.
      var update=incoming[index];if(control.dataset.commandTarget!==update.dataset.commandTarget||control.dataset.commandOperation!==update.dataset.commandOperation)return; // Keep the existing handler bound to the same action.
      ['role','aria-checked','aria-label','aria-description','disabled','data-unknown','data-command-value','data-value'].forEach(function(key){if(update.hasAttribute(key))control.setAttribute(key,update.getAttribute(key));else control.removeAttribute(key)}); // Refresh the next action as well as the visible state.
    }); // End switch refresh.
    var messages=freshActions.querySelectorAll('.quick-feedback');actions.querySelectorAll('.quick-feedback').forEach(function(label,index){if(messages[index])label.innerHTML=messages[index].innerHTML}); // The power indicator follows the matching readback.
    var nextReset=freshActions.querySelector('.equipment-recovery'),reset=actions.querySelector('.equipment-recovery'); // Keep the existing reset path tied to its actual fault.
    if(reset&&nextReset){reset.hidden=nextReset.hidden;reset.querySelector('button').disabled=nextReset.querySelector('button').disabled;reset.querySelector('[role=status]').textContent=nextReset.querySelector('[role=status]').textContent} // Never present a stale reset.
  } // End live command refresh.
  var button=root.querySelector('[data-solar-controller]'),nextButton=scratch.querySelector('[data-solar-controller]'); // Update the one live charger choice without replacing its setup form.
  if(button&&nextButton&&button.dataset.solarController===nextButton.dataset.solarController){ // Preserve focus and the existing click handler on the same equipment.
    ['role','aria-checked','aria-label','aria-description','disabled','data-unknown','data-solar-value'].forEach(function(key){ // Synchronize command direction as well as appearance.
      if(nextButton.hasAttribute(key))button.setAttribute(key,nextButton.getAttribute(key));else button.removeAttribute(key); // Clear stale disabled and unknown states.
    }); // Leave edit fields untouched.
  } // Only charger pages have this control.
  var currentGroups=Array.from(root.querySelectorAll('.equipment-page .device-group')),freshGroups=Array.from(scratch.querySelectorAll('.equipment-page .device-group')); // Forms and removal controls are deliberately excluded.
  currentGroups.forEach(function(group){var heading=group.querySelector(':scope>h3'),fresh=freshGroups.find(function(candidate){var candidateHeading=candidate.querySelector(':scope>h3');return candidateHeading&&heading&&candidateHeading.textContent===heading.textContent});if(!fresh)return;var oldRows=Array.from(group.querySelectorAll(':scope>.rows>.row')),newRows=Array.from(fresh.querySelectorAll(':scope>.rows>.row'));if(group.closest('.equipment-readings')&&group.querySelector(':scope>.rows')&&fresh.querySelector(':scope>.rows')&&!group.querySelector('button,select,input,a')&&(oldRows.length!==newRows.length||oldRows.some(function(r,i){return r.querySelector('span')?.textContent!==newRows[i].querySelector('span')?.textContent}))){ // A rising or falling temperature can change the applicable boundary.
      group.querySelector(':scope>.rows').replaceChildren(...fresh.querySelector(':scope>.rows').childNodes);return; // Replace changed read-only labels without touching a draft or switch.
    } // Finish structural updates.
    oldRows.forEach(function(oldRow){var oldLabel=oldRow.querySelector('span'),oldValue=oldRow.querySelector('b');if(!oldLabel||!oldValue)return;var next=newRows.find(function(newRow){var nextLabel=newRow.querySelector('span');return nextLabel&&nextLabel.textContent===oldLabel.textContent});if(next){var nextValue=next.querySelector('b');if(nextValue)oldValue.textContent=nextValue.textContent}})}); // Match by group and row label so duplicate policy forms cannot be touched.
}
function refreshDevicePage(){
  if(devicePageState&&devicePageState.linePower){ // Preserve the active connection form across telemetry refreshes.
    var scroll=devicePageState.previousScroll;devicePageRefreshing=true;try{openLineConnection(detailOpener,false)}finally{devicePageRefreshing=false} // Recreate only the live view model.
    devicePageState.previousScroll=scroll;updateDevicePageReadings();return true; // Preserve the originating Overview location.
  } // End Line Power refresh. // Refresh an identified device page while leaving its forms in place.
  if(devicePageState&&devicePageState.thermostat){refreshVisibleState();return true} // Keep the current editor and its scroll position across telemetry refreshes.
  if(!devicePageState||!devicePageState.sourceId)return false; // Network and transfer reports have no registry-backed detail source.
  if(hardwareWizard&&hardwareWizard.inline)wizardRead(); // Capture every inline field before recomputing read-only content.
  var previous=devicePageState.previousScroll;devicePageRefreshing=true; // Prevent a background refresh from changing focus state.
  try{detail(devicePageState.sourceId,detailOpener,false)}finally{devicePageRefreshing=false} // Recompute the body without mounting a second form tree.
  devicePageState.previousScroll=previous;updateDevicePageReadings(); // Copy only current readings into the existing page.
  return true; // The caller must not perform a generic render that would replace drafts.
}
function transferDetailReadings(){ // Report observed switch readings without issuing a transfer.
  var f=acFlowState(),raw=state&&state.ac_flow||{},ats=state&&state.ats||{}; // Use the same feedback as the power map.
  var output=acFlowStatus(f.ats_output_ac_valid,'On','Off'),source=f.ats_output_ac_valid===false?'None':f.ats_source==='inverter'?'Inverter':f.ats_source==='line_power'?(f.generator_running===true?'Generator':'Line Power'):'Unknown'; // Do not show a requested route as a measured source.
  var fault=typeof raw.ats_fault==='boolean'?raw.ats_fault:ats.fault; // Preserve missing fault telemetry as unknown.
  var extra=''; // Keep older controllers compatible when no design is reported.
  if(dualTransferInstalled()){ // Keep the readback consistent with the hardware shown in Controls.
    var requested=transferSelectionName(ats.requested); // Show explicit Off without inventing Auto for missing data.
    extra=row('Requested source',requested)+row('Transfer',escapeHtml(ats.reason||'Checking'))+ // Separate progress from the actual supply below.
      row('Inverter command',acFlowStatus(ats.inverter_command,'On','Off'))+row('Inverter position',acFlowStatus(ats.position_a,'Closed signal','No closed signal'))+ // A silent auxiliary input cannot establish isolation.
      row('Line Power command',acFlowStatus(ats.line_power_command,'On','Off'))+row('Line Power position',acFlowStatus(ats.position_b,'Closed signal','No closed signal')); // Use matching position labels for both sources.
    var missed=ats.last_missed_pickup; // The last timed-out request is separate from the live status above.
    if(missed)extra+=row('Last missed pickup',transferSelectionName(missed.source))+row('Position seen during attempt',acFlowStatus(missed.position_seen,'Yes','No'))+row('Camper AC seen during attempt',acFlowStatus(missed.output_seen,'Yes','No')); // These sampled indications never imply continuous contact closure.
  }else if(ats.hardware==='Unconfirmed')extra=row('Transfer','Waiting for setup'); // Do not imply commissioning on a legacy card.
  return '<div class="rows">'+extra+row('Supplying source',source)+row('Camper AC output',output)+row('Inverter input',acFlowStatus(f.source_a_available,'Available','Unavailable'))+row('Line Power input',acFlowStatus(f.source_b_available,'Available','Unavailable'))+row('Transfer fault',acFlowStatus(fault,'Active','Clear'))+'</div>'; // Separate both inputs, the output and switch health.
}
function detail(id,opener,renderNow){ // Open a configured device without issuing a command.
  var title="",body="",registration=devicePresentation(id),icon=registration.icon||({Generator:'generator',Renogy:'truck',Inverter:'inverter','AC Charger':'charger','PZEM-017':'loads','PZEM-016':'loads'})[registration.type]||({system:"system",battery:"battery",inverter:"inverter",loads:"loads"})[id],reading="",label=""; // Configure the identity and main reading once for this equipment.
  var record=(availableDeviceRegistry()||[]).find(function(d){return d.id===id}); // Keep disabled entries available for editing without substituting live equipment.
  if(record&&environmentType(record.type)&&record.role==='Cabin'&&renderNow!==false){openThermostat(opener);return} // Both routes open the same full thermostat with sensor editing in place.
  if(record&&record.enabled===false){ // A disabled device has no telemetry, historical energy or active control ownership.
    var disabledBody=deviceGroup('Device',row('Type',escapeHtml(record.type))+row('Connection',escapeHtml(deviceConnectionLabel(record)||'Unassigned'))); // Share the registry description without credentials.
    disabledBody=deviceColumns(deviceReadings(disabledBody),equipmentEditor(record)+equipmentRemoval()); // Re-enable an offline device from the same page.
    showDeviceDetail(record.name||record.type,disabledBody,opener,record.icon||'system','Disabled','Status',null,id,renderNow);return; // Do not lend this record a different device's readings.
  } // End inactive record.
  if(id!=='battery'&&registration.type==='JBD'){ // A saved hardware ID is a distinct destination from the selected bank meter.
    var reported=jbdReadingsFor(registration)||{}; // Only the connected BMS owns these readings.
    icon='battery';title=registration.name||'Battery';label='State of charge'; // Open this exact device even if a shunt supplies the main gauge.
    reading=reported.fresh&&historyFinite(reported.soc_pct)?number(reported.soc_pct,0,'%'):'Unavailable'; // A stale connection cannot provide a live percentage.
    body=deviceGroup('Pack readings',row('Voltage',reported.fresh?number(reported.voltage_v,2,' V'):'Unavailable')+row('Current',reported.fresh?number(batteryCurrentMagnitude(reported),1,' A'):'Unavailable')); // Never borrow another meter's measurements.
    var live=reported.fresh===true,age=Number.isFinite(reported.age_s)?reported.age_s+' s ago':'No reading yet'; // A waiting battery may have a last observation.
    body+=deviceGroup('Connection',row('Battery',reported.connected?'Connected':'Disconnected')+(live?'':row('Last reading',age))+row('Controls',reported.control_ready?'Ready':live?'Check battery identity':'Waiting for battery')); // Do not imply readiness from a name or address.
    if(live){ // Stale switches and temperatures cannot establish present hardware state.
      body+=deviceGroup('Battery status',row('Heater',heaterRequestStatus(reported))+row('Protection',historyFinite(reported.protection_flags)?(reported.protection_flags?'Active':'Clear'):'Unavailable')+row('Charge cycles',number(reported.cycle_count,0,''))); // Use this pack's own readback.
      if(reported.cells_fresh&&reported.cells_mv&&reported.cells_mv.length)body+=deviceGroup('Cell voltages',reported.cells_mv.map(function(mv,n){return row('Cell '+(n+1),number(mv/1000,3,' V'))}).join(''),false,true); // Preserve the BMS cell order.
      if(reported.temperatures_c&&reported.temperatures_c.length)body+=deviceGroup('Temperature',reported.temperatures_c.map(function(c,n){return row('Probe '+(n+1),number(c,1,' \u00b0C'))}).join('')); // Show available probes on the correct battery.
    } // Preserve the setup link for a battery that is offline.
  }
  else if(id==="system"){title="Solstice controller";body='<div class="rows">'+row("Board","Waveshare ESP32-S3-POE-ETH-8DI-8RO")+row("Wi-Fi address",state.wifi&&state.wifi.ip||"Unavailable")+row("Ethernet address",state.ethernet&&state.ethernet.ip||"Unavailable")+row("Storage",state.storage&&state.storage.online?"Ready":"Unavailable")+row("Firmware",state.version||VERSION_UNAVAILABLE_LABEL)+'</div>'}
  else if(id==="battery"){var b=typeof batteryBankReadings==='function'?(batteryBankReadings()||{}):state.battery&&state.battery.jbd||{},batteryDevice=configuredBankMonitor()||configuredBatteryDestination();title=batteryDevice&&batteryDevice.name||devicePresentation(id).name||"Battery";body='<div class="rows">'+row("Voltage",number(b.fresh?b.voltage_v:null,2," V"))+row("Current",b.fresh?batteryCurrentText(b):"Unavailable")+row("State of charge",number(b.fresh?b.soc_pct:null,0,"%"))+'</div>'} // Use the selected bank source while leaving JBD-only details scoped to the BMS page.
  else if(id==="loads"){title=devicePresentation("loads").name||"Camper DC loads";body='<div class="rows">'+shuntReadings(state.dc_load_meter,false)+'</div>'}
  else if(id==='inverter'||registration.type==='Inverter'&&(puhAddressOf(record)||configuredLocalType('Inverter')?.id===id)){ // Independent Generic units keep their own local contact page.
    var primary=configuredLocalType('Inverter'),inverterDevice=record||(id==='inverter'?primary:null); // Only the system inverter can own the existing input shunt.
    if(inverterDevice)icon=inverterDevice.icon||icon; // Preserve the user-selected icon on primary and independent PUHs.
    var mainInverter=inverterDevice&&primary&&primary.id===inverterDevice.id,monitored=puhAddressOf(inverterDevice); // The radio is optional.
    title=inverterDevice&&inverterDevice.name||'Inverter';body=inverterDevice?localEquipmentDetailMarkup(inverterDevice):''; // Keep the remote command and feedback separate.
    if(monitored){ // Present the model's own reading before the wired details.
      var sample=puhReading(inverterDevice);body=puhDeviceGroups(inverterDevice,sample)+body; // A replacement must supply its own readings.
      if(sample.fresh&&historyFinite(sample.load_w)){label='AC load';reading=number(sample.load_w,0,' W')} // Distinguish output watts from DC input watts.
      else{label='Bluetooth';reading=sample.status||'Searching'} // Keep the owner's remote operable before connecting.
    } // Generic retains the existing local path.
    if(mainInverter&&(!monitored||state.inverter_load_meter&&state.inverter_load_meter.enabled))body+=deviceGroup(monitored?'Input shunt':'DC input',shuntReadings(state.inverter_load_meter||{},true)); // Never duplicate the same meter on a second inverter.
  } // The primary wired switch is still an existing control.
  else if(registration.type==='PZEM-016'||configuredPzemAc()&&id===configuredPzemAc().id){var pzemReading=pzemAcReading(id)||{},pzemFresh=pzemReading.fresh===true;title=registration.name||"AC power monitor";body='<div class="rows">'+row("Connection",pzemFresh?"Fresh RS485 response":"Unavailable")+row("Unit",pzemReading.unit_id==null?"Unavailable":String(pzemReading.unit_id))+(configuredPzemAc()?.id===id?row("Line Power limit",lineValue(settings.line_supply_a||lineLive().supply_a," A",0)):"")+row("Voltage",pzemFresh?number(pzemReading.voltage_v,1," V"):"Unavailable")+row("Current",pzemFresh?number(pzemReading.current_a,3," A"):"Unavailable")+row("Active power",pzemFresh?number(pzemReading.power_w,0," W"):"Unavailable")+row("Energy",pzemFresh?number(pzemReading.energy_wh,0," Wh"):"Unavailable")+row("Frequency",pzemFresh?number(pzemReading.frequency_hz,1," Hz"):"Unavailable")+row("Power factor",pzemFresh?number(pzemReading.power_factor,2,""):"Unavailable")+row("Alarm",typeof pzemReading.alarm==='boolean'?(pzemReading.alarm?"Active":"Clear"):"Unavailable")+'</div>'}
  else if(environmentType(registration.type)){ // Use the same device page for both temperature protocols.
    var location=configuredDevice(id)||registration,sample=environmentSample(location),inside=location.role==='Cabin'; // Keep disabled equipment editable.
    var zone=inside?'Inside':'Cabinet';title=location.name||zone;icon=inside?'temperature':'fan';label=zone+' temperature';reading=sample.temperature; // Show air temperature first.
    var measurements=row('Relative humidity',sample.humidity); // Humidity belongs to this sensor alone.
    if(!inside&&Number(settings.fan_do)){ // Describe the commanded output without inferring rotation.
      var fanIo=state.local_io||{},known=!stateLoadError&&fanIo.fan_do_known===true&&typeof fanIo.fan_command_on==='boolean'; // Require the relay readback.
      var output=fanIo.fan_mismatch?'Output mismatch':!known?'Unavailable':fanIo.fan_command_on?'On':'Off'; // Keep the actual output separate from sensor freshness.
      measurements+=row('Fan output',output+(fanIo.fan_override?' · Relay override':'')); // This is status only. The cabinet sensor owns the thresholds.
    } // No power switches belong on the sensor.
    body=deviceGroup('Environment',measurements); // Use the same measured-value rows as the other devices.
    if(inside)body+=deviceGroup('Heating',row('Heat demand',state.thermostat&&state.thermostat.demand_available===true&&sample.fresh?(state.thermostat.heat_requested===true?'On':'Off'):'Unavailable')); // Only the inside sensor may show heat demand.
  } // Keep the sensor readings directly on the device page.
  else if(configuredDevice(id)&&configuredDevice(id).type==='PZEM-017'){
    var dc=(state&&state.pzem_dc||[]).find(function(m){return m.id===id})||{},fresh=dc.fresh===true;
    title=configuredDevice(id).name||'DC power monitor';body='<div class="rows">'+row('Voltage',fresh?number(dc.voltage_v,2,' V'):'Unavailable')+row('Current',fresh?number(dc.current_a,2,' A'):'Unavailable')+row('Power',fresh?number(dc.power_w,1,' W'):'Unavailable')+row('Energy',fresh?number(dc.energy_wh,0,' Wh'):'Unavailable')+'</div>';
  }
  else if(registration.type==='SmartShunt'){ // Use the same layout for dedicated and independent meters opened from Devices.
    title=registration.name||shuntCircuitTitle(registration.role);label=shuntCircuitTitle(registration.role); // Keep the saved name and the measured circuit distinct.
    var circuit=shuntMeter(id),field=shuntIsSigned(registration.role)?'power_w':'load_power_w'; // A bank meter must show both directions.
    reading=circuit&&circuit.fresh===true&&historyFinite(circuit[field])?number(circuit[field],1,' W'):'Unavailable'; // Never replace a fresh zero with a missing reading.
    body=deviceGroup('Measurements',circuitReadings(registration,circuit))+deviceGroup('Meter',(registration.shunt_rating_a>0?row('Rating',number(registration.shunt_rating_a,0,' A')):'')+row('Current direction',registration.shunt_orientation==='reversed'?'Reversed':'Normal')); // Keep the meter settings alongside its readings.
  } // Do not attach this meter to a different device's detail.
  else if(configuredLocalDevices().some(function(d){return d.id===id})){var local=configuredDevice(id),g=state.generator||{};title=local.name||local.id;body=localEquipmentDetailMarkup(local);// Start with this device's own contact readings.
    if(local.system_role===true&&local.type==='Generator')body+='<div class="rows">'+row("Sequence",generatorControlSummary(g))+row("Runtime",number(g.runtime_s,0," s")||"Unavailable")+row("Contribution",number(g.power_w,0," W")||"Unavailable")+row("Reason",g.reason||"")+'</div>'+generatorControlButtons(g);else if(local.system_role===true&&(local.type==='AC Charger'||local.type==='Renogy')){ // Show the same estimate as the flow.
    if(local.type==='AC Charger'&&settings.line_supply_a){ // Keep older firmware readable during the paired update.
      var decision=lineLive();body=lineChargerGroups(decision);label='Charger'; // The current controller owns the reason and state.
      reading=!decision.installed?'Unavailable':decision.commanded?'On':decision.requested?'Waiting':'Off'; // A pending request is not a running charger.
    }else{ // Preserve the unmetered estimate for the DC charger.
      var output=localChargerState(local);body+=deviceGroup('Charger',row('Charger relay',chargerEnableLabel(output.enableKnown?output.enabled:null))); // Give the vehicle charger the same relay feedback as the Line Power charger.
      var contribution=chargerContribution(local.type); // Neither charger requires a dedicated meter.
      label=contribution&&contribution.combined?'Combined charging estimate':'Estimated charge'; // Never imply the full total belongs to both devices.
      reading=contribution?number(contribution.watts,0,' W'):'Unavailable'; // Do not treat a missing meter as zero.
      if(contribution&&contribution.partial)body+=deviceGroup('Power estimate',row('Load coverage','Partial')); // Explain why the indicated net watts may be lower than output.
    } // End charger-specific state.
    } // End AC charger details.
  } // End local equipment details.
  else {var c=installedSolarControllers().find(function(x){return x.id===id}); // Do not switch to a different charger when the selected one is absent.
    if(!c&&record&&solarControllerType(record.type))c={id:id,name:record.name,fresh:false}; // Offline registration still owns setup and history.
    if(!c)return; // Unknown identifiers cannot open an unrelated detail. // Registered offline chargers still open their own report.
    var transport=registration.connection||registration.transport;title=registration.name||c.name;icon=registration.icon||'solar';reading=c.fresh&&historyFinite(c.charge_power_w)?flowWattsText(solarDisplayWatts(c)):'Unavailable';label='Charge power'; // Promote measured output and preserve a true zero.
    var measure=function(value,places,unit){return c.fresh&&historyFinite(value)?number(value,places,unit):'Unavailable'}; // Never present an expired reading as current.
    body=deviceGroup('Charging',row('Battery voltage',measure(c.battery_voltage_v,2,' V'))+row('Charge current',measure(c.charge_current_a,2,' A'))+(chargerProtectionText(c)?row('Protection',chargerProtectionText(c)):'')); // Prioritize the output and any protection event.
    body+=deviceGroup('Solar input',row('Voltage',measure(c.pv_voltage_v,2,' V'))+row('Current',measure(c.pv_current_a,2,' A'))+row('Power',measure(c.pv_power_w,0,' W'))); // Group PV-side readings by circuit.

    body+=deviceGroup('Controller',row('Temperature',controllerTemperatureText(c))+row('Connection',proStarEthernet(registration.type,transport)?'Ethernet (EMC-1)':transport==='Bluetooth LE'?'Bluetooth':transport||'Unavailable')+row('Control',c.control_online?'Available':c.fresh?'Monitoring only':'Unavailable while offline'),true); // Keep installation and service readings available together.
  }
  if(id==='system'){reading=state.version||'';label='Firmware'} // Use the actual controller version.
  else if(id==='battery'){reading=b.fresh&&historyFinite(b.soc_pct)?number(b.soc_pct,0,'%'):'Unavailable';label='State of charge';body=deviceGroup('Pack readings',row('Voltage',b.fresh?number(b.voltage_v,2,' V')||'Unavailable':'Unavailable')+row('Current',b.fresh?batteryCurrentText(b):'Unavailable'))} // Separate the main pack reading from its electrical detail.
  else if(pzemReading){reading=pzemFresh&&historyFinite(pzemReading.power_w)?number(pzemReading.power_w,0,' W'):'Unavailable';label='AC load'} // Use measured AC output.
  else if(!label){var measured=liveFlowWatts(id);if(historyFinite(measured)){reading=number(measured,0,' W');label=registration.type==='Inverter'||id==='inverter'?'Battery draw':'Measured power'}} // Do not infer watts from a relay command.
  if(!reading&&local){ // Keep the actual registered identity and feedback even for an unmetered local device.
    var contact=localDeviceRecord(local)||{};icon=local.icon||icon; // Bind this device rather than the primary circuit.
    if(Number(contact.input)){label='Feedback';reading=contact.feedback_known===true&&typeof contact.active==='boolean'?(contact.active?'Active':'Inactive'):'Unavailable'} // Do not infer movement from a requested output.
    else if(Number(contact.output)){label='Requested';reading=typeof contact.command_on==='boolean'?(contact.command_on?'On':'Off'):'Unavailable'} // Output-only equipment has no measured contact.
    else{label='Connection';reading=deviceConnectionLabel(local)||'Unassigned'} // Keep local identity visible before wiring is assigned.
    body=body.replace(localEquipmentDetailMarkup(local),Number(contact.input)&&Number(contact.output)?deviceGroup('Output',row('Requested',typeof contact.command_on==='boolean'?(contact.command_on?'On':'Off'):'Unavailable')):''); // Keep the main status once.
  } // End of unmetered local summary.
  if(body.startsWith('<div class="rows">'))body='<section class="device-group"><h3>'+(id==='system'?'Controller details':'Measurements')+'</h3>'+body+'</section>'; // Apply a shared section to meter families with existing protocol-specific rows.
  if(id==='battery'&&settings.line_supply_a){ // The battery page separates AC permission from the thermal target.
    var charge=lineLive(),waiting=acChargerWait(charge); // Use the same decision as Overview.
    body+=deviceGroup('Charging',(waiting?row('AC charger',waiting):'')+chargingLimitRows(charge))+deviceGroup('Heating',heatingRows(charge)); // Keep the reason in Charging.
  } // End battery charging groups.
  if(id==='battery')body+=circuitPanels('battery',null,true); // Keep a bank measurement visible alongside the separately reported BMS.
  if(local&&local.system_role===true&&(local.type==='AC Charger'||local.type==='Renogy'))body+=circuitPanels('sources',local.type==='Renogy'?'DC-DC charger':'AC charger DC',true); // Do not duplicate a branch on every charger of the same type.
  if(id==='battery'||(!reading&&id!=='system'&&!environmentType(registration.type)&&registration.type!=='JBD'&&!(registration.type==='SmartShunt'&&shuntIsSigned(registration.role))&&dailyRecord(deviceDailyKey(id))))body+=deviceGroup('Energy',deviceDailyRows(id)); // Retain separate bank totals and equipment that has no primary reading.
  var commands='',setup='',editable=id==='battery'?configuredBankMonitor()||configuredBatteryDestination():configuredDevice(id)||(id==='inverter'?configuredLocalType('Inverter'):id==='loads'?configuredDcLoad():null); // Resolve the live owner before presenting actions.
  if(registration.type==='JBD'||id==='battery')commands=deviceCommands(batterySwitchControls(id==='battery'?null:id)); // One pack controls its own FETs.
  if(local&&local.system_role===true&&local.type==='AC Charger'&&settings.line_supply_a)commands=lineChargerControls(local,lineLive()); // Use the registered charger target.
  if((registration.type==='Inverter'||id==='inverter')&&configuredLocalType('Inverter')&&(id==='inverter'||configuredLocalType('Inverter').id===id))commands=deviceCommands(inverterPowerControlMarkup(true,true),'Power'); // Share the Overview rail and feedback.
  if(id==='loads')commands=deviceCommands(camperDcLoadsControl(true,true),'Power'); // Keep manual and automatic ownership adjacent.
  if(c)commands=deviceCommands(quickControlTile('Allow charging','',solarControllerCommandButtons(c,true),'',false,'','solar','','charge-permission')); // Keep the switch in the Output column, independent of telemetry rows.
  if(c&&(historyFinite(c.absorption_setting_v)||historyFinite(c.float_setting_v)||c.charge_preset||c.voltage_setting_max_v)){ // Expose only supported regulator adjustments.
    setup+='<form class="equipment-settings-form device-charge-profile" novalidate><section><h3>Charging voltages</h3><div class="settings-fields">'+chargerProfileRows(c)+'</div></section></form>'; // The charger owns these voltages, the battery page owns bank policy.
  } // No empty settings group on monitoring-only devices.
  setup+=equipmentSettingsActions(id,editable); // Include only settings managed by this equipment.
  if(record)setup+=equipmentEditor(record)+equipmentRemoval(); // Identity and connection stay together, followed by the removal action.
  body=deviceColumns(deviceReadings(body),setup); // The shared device layout adapts to the groups available.
  showDeviceDetail(title,body,opener,icon,reading,label,chargerFault(c),id,renderNow,commands); // Command rows remain alongside the reading and outside forms.
}
function naturalQuality(source){var item=(state.natural_sources||[]).find(function(x){return x.source===source});return item&&item.quality||"unknown"}
function disconnectedState(){return{version:"v1.9.5",board:"Waveshare ESP32-S3-POE-ETH-8DI-8RO",wifi:{online:false,ssid:"",ip:""},ethernet:{started:false,online:false,ip:""},storage:{online:false},local_io:{fan_do:Number(settings.fan_do)||0,fan_command_on:false,inputs:Array.from({length:8},function(_,i){return{channel:i+1,raw_high:true,debounced_known:false,debounced_high:true}}),outputs:Array.from({length:8},function(_,i){return{channel:i+1,requested_high:false,latch_known:false,latch_high:false,pin_known:false,pin_high:false}})},ats:{requested:"off",effective:"off",confirmed:"off",phase:"off",fault:false,reason:"Controller unavailable"},power_balance:{solar_charge_power_w:null,natural_power_w:null,source_attribution:"unknown",quality:"unknown"},solar_automation:{mode:"active",active_soc_target_pct:100,direct_commands:[],action:"Waiting for configured telemetry",reason:"Configured battery data are required"},battery:{jbd:{fresh:false,flow_state:"Unavailable",cells_mv:[],temperatures_c:[]}},controllers:[],local_devices:[],generator:{phase:"OFF",command_on:false,running_known:false,running:false},energy_counters:{}}}
 var rawDisconnectedState=disconnectedState;
 disconnectedState=function(){var result=rawDisconnectedState();result.version="";return result};
