var PREVIEW=location.protocol==="file:"||(location.protocol==="http:"&&location.hostname==="127.0.0.1"&&(location.pathname==="/solstice-preview/"||/\/Dashboard\.html$/.test(location.pathname)));
var motionReduced=window.matchMedia?window.matchMedia("(prefers-reduced-motion: reduce)"):{matches:false};
var state=null,settings={},settingsLoadError="",stateLoadError="",events=[],page="overview",frame=0,energyFrame=0,acEnergyFrame=0,FLOW_DASH_DIVISOR=180,FLOW_PARTICLE_PERIOD_MS=2600,FLOW_LOW_W=1,FLOW_HIGH_W=2000,FLOW_INTENSITY_EXPONENT=0.55,VERSION_UNAVAILABLE_LABEL="Unavailable";
var flags={};
function q(selector){return document.querySelector(selector)}
function escapeHtml(value){return String(value==null?"":value).replace(/[&<>"']/g,function(c){return{"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]})}
function number(value,decimals,unit){var n=Number(value);return value===null||value===undefined||value===""||!Number.isFinite(n)?"":n.toFixed(decimals||0)+(unit||"")}
function fresh(value){return !!(value&&value.fresh)}
function validDeviceRegistry(records){
 if(!Array.isArray(records))return false;var ids=new Set();return records.every(function(d){if(!d||typeof d.id!=='string'||!d.id||typeof d.type!=='string'||!d.type||ids.has(d.id))return false;ids.add(d.id);return true});
}
function availableDeviceRegistry(){
  if(validDeviceRegistry(settings&&settings.modular_devices))return settings.modular_devices;
  return validDeviceRegistry(state&&state.modular_devices)?state.modular_devices:null;
}
function normalizeLinePowerFields(io,ats){ // Accept snapshots from before the Line Power rename during a rolling update.
 if(io&&io.line_power_contactor_do===undefined&&io.shore_contactor_do!==undefined)io.line_power_contactor_do=io.shore_contactor_do; // Preserve a current zero assignment.
 if(ats&&ats.line_power_command===undefined&&ats.shore_command!==undefined)ats.line_power_command=ats.shore_command; // Preserve an explicit Off reading.
} // Normalize only at the network boundary.
function acceptDashboardSnapshot(value){
 if(!value||typeof value.version!=='string'||!value.version||!value.battery||!value.local_io||!Array.isArray(value.controllers)||!validDeviceRegistry(value.modular_devices))throw Error('Incomplete controller snapshot');
 // The complete live registry is the same configured inventory used by Settings. Do not reconstruct it from online equipment.
 normalizeLinePowerFields(value.local_io,value.ats); // Share the wire conversion with fast control samples.
 if(!PREVIEW)settings.modular_devices=value.modular_devices; // Keep Settings paired with live device metadata.
 return value;
}
function configuredDevices(){return (availableDeviceRegistry()||[]).filter(function(d){return d&&d.enabled!==false})}
function configuredDevice(id){return configuredDevices().find(function(d){return d.id===id})}
function configuredType(type){return configuredDevices().filter(function(d){return d.type===type})}
function puhAddressOf(d){return d&&d.type==='Inverter'&&/^puh:/i.test(d.address||'')?d.address.slice(4).toUpperCase():''} // A Generic record has only its saved board wiring.
function inverterRadioAddress(d){return puhAddressOf(d)||((d.connection||d.transport)==='Bluetooth LE'?String(d.address||'').toUpperCase():'')} // A wired PUH shares the same Bluetooth address space.
function deviceConnectionLabel(d){ // Keep the installed connection readable without exposing private values.
  if(!d)return 'Connection unavailable'; // Do not invent a transport for a missing record.
  var transport=d.connection||d.transport||'Unconfigured'; // Prefer the saved connection name used by Settings.
  if(transport==='Board I/O'){ // A board-wired device is identified by its terminals.
    var pair=String(d.serial||'').split(','); // Never print the stored direction bits.
    return [Number(pair[1])?'RO'+Number(pair[1]):'',Number(pair[0])?'DI'+Number(pair[0]):''].filter(Boolean).join(' · ')||'Wired'; // Omit unused connections.
  }
  return transport+(d.address?' · '+d.address:''); // Keep network and radio identities unchanged.
}
function devicePrivateMarker(d){ // Describe saved private material without returning the material itself.
  if(!d)return ''; // Missing equipment has no saved credential state.
  var markers=[]; // Collect only capability markers for the device card.
  if(d.key_set===true||d.key_present===true||d.private_key_set===true)markers.push('key saved'); // Keep the Bluetooth key private.
  if(d.pairing_pin_set===true||d.pin_set===true)markers.push('pairing PIN saved'); // Keep the pairing PIN private.
  if(d.controller_serial_set===true)markers.push('controller serial saved'); // Keep private control identity summarized only.
  return markers.length?'Private details: '+markers.join(', '):''; // An empty marker never claims a secret exists.
}
function solarControllerType(type){return /smartsolar|tristar|prostar|sunsaver|solar/i.test(String(type||''))}
function deviceDisplayOrder(a,b){var av=Number(a.display_order),bv=Number(b.display_order);return (Number.isFinite(av)?av:65535)-(Number.isFinite(bv)?bv:65535)}
function configuredSolarDevices(){return configuredDevices().filter(function(d){return solarControllerType(d.type||d.family)}).sort(deviceDisplayOrder)}
function configuredBattery(){ // Use the paired BMS for every cell display and battery command.
  var units=configuredType('JBD'),paired=String(settings&&settings.jbd_mac||'').trim().toLowerCase(); // Standby and removed records cannot claim the live session.
  if(paired)return units.find(function(unit){return String(unit.address||'').trim().toLowerCase()===paired})||null; // Never display a different unit under the paired name.
  return units.find(function(d){return d.id==='jbd'})||null; // A compact snapshot has no pairing address and must be unambiguous.
} // The common bank shunt remains a separate measurement choice.
function jbdReadingsFor(device,model){ // Resolve an exact saved battery, including in the local editor.
  if(!device||device.type!=='JBD'||device.enabled===false)return null; // Reject a disabled or different device before consulting the snapshot.
  var source=(model||state||{}).battery||{},house=Array.isArray(source.packs)?device.id==='jbd':configuredBattery()?.id===device.id; // The original object remains the house session only.
  var b=house?source.jbd:(source.packs||[]).find(function(p){return p.id===device.id}); // Extra batteries have independent identities.
  if(!b||b.id&&b.id!==device.id)return null; // Do not reuse a reading after a removal.
  var saved=String(device.address||'').trim().toLowerCase(),seen=String(b.address||'').trim().toLowerCase(); // Normalize letter case without changing the stored identity.
  if(seen?seen!==saved:!house||!PREVIEW&&String(settings&&settings.jbd_mac||'').toLowerCase()!==saved)return null; // Older snapshots are valid only for their saved primary pairing.
  return b; // Never substitute a second pack for missing telemetry.
} // End of live identity resolution.
function configuredBatteryDestination(){return typeof configuredBankMonitor==='function'?configuredBankMonitor():configuredBattery()} // Allow the Battery page to open for a selected bank meter without widening BMS controls.
function shuntCircuit(role){return role==='Inverter AC loads'?'Inverter DC':role} // Normalize the saved inverter alias without changing older settings.
function configuredShunt(role){return configuredType('SmartShunt').find(function(d){return shuntCircuit(d.role)===shuntCircuit(role)})||null} // Look up the instrument by circuit, not by its editable name.
function shuntCategory(role){ // Classify each circuit once for the equipment and chart selectors.
  switch(shuntCircuit(role)){ // Keep existing additional meters accessible by their saved purpose.
    case 'Battery bank':return 'battery'; // The bank meter is independent of the BMS.
    case 'Solar branch':return 'performance'; // Display branch power alongside the solar controllers.
    case 'AC charger DC':case 'DC-DC charger':return 'sources'; // Record the output side of a charging source.
    case 'Inverter DC':case 'Additional AC circuit':return 'inverter'; // This measurement is on the DC input.
    default:return 'loads'; // Camper and custom branches remain separate circuits.
  } // Complete the equipment map.
} // End shunt categorization.
function shuntIsDedicated(role){return role==='Camper DC loads'||shuntCircuit(role)==='Inverter DC'} // Only these two roles own shared measurement boundaries.
function shuntIsSigned(role){return !shuntIsDedicated(role)&&!/^Additional /.test(role||'')} // Preserve historic consumption-only meters.
function shuntCircuitTitle(role){return ({'Inverter DC':'Inverter DC input','AC charger DC':'AC charger DC output','Custom DC branch':'Other DC circuit','Additional DC circuit':'Separate DC circuit','Additional AC circuit':'Separate AC circuit (DC input)'})[shuntCircuit(role)]||role} // Use the same circuit label when editing or reading.
function circuitMetric(d,quantity){ // Keep the same instrument's history separate after a purpose change.
  var prefix=({'Battery bank':'bank','Solar branch':'solar_dc','AC charger DC':'charger_dc','DC-DC charger':'vehicle_dc','Custom DC branch':'branch'})[d.role]; // Match the logger's role-specific series.
  return (prefix||(d.id==='inverter_load_meter'?'branch':'load'))+'_'+quantity; // Preserve legacy load data without borrowing reserved inverter channels.
} // Use for both equipment charts and custom overlays.
function shuntChoices(role){ // Offer installed legacy choices without assigning an old ambiguous purpose to new meters.
  var roles=['Battery bank','Inverter DC','Camper DC loads','Solar branch','AC charger DC','DC-DC charger','Custom DC branch']; // The owner chooses a measurement boundary, never an implicit total.
  if(/^Additional /.test(role||''))roles.push(role); // Permit an unchanged legacy save.
  return roles.map(function(value){return {value:value,label:shuntCircuitTitle(value)}}); // Share labels between the list and the detail sheet.
} // Finish the circuit options.
function configuredDcLoad(){return configuredDevices().find(function(d){return (d.type==='SmartShunt'||d.type==='PZEM-017')&&d.role==='Camper DC loads'})||null}
function pzemType(type){return type==='PZEM-016'||type==='PZEM-017'}
function configuredPzemAc(){ // Match the controller's selected incoming-current channel.
  var meters=configuredType('PZEM-016'),id=settings&&settings.line_meter_id; // Only a single unambiguous meter can be selected implicitly.
  return id?meters.find(function(d){return d.id===id})||null:meters.length===1?meters[0]:null; // Missing or ambiguous readings cannot imply zero.
} // End AC measurement selection.
function pzemAcReading(id){return (state&&Array.isArray(state.pzem_ac)?state.pzem_ac:[]).find(function(d){return d&&d.id===id})||null}
function configuredLocalDevices(){return configuredDevices().filter(function(d){return localEquipmentType(d.type)}).sort(deviceDisplayOrder)}
function configuredLocalType(type){var canonical={Inverter:'inverter',Generator:'generator',Renogy:'renogy','AC Charger':'ac_charger'}[type];return configuredLocalDevices().find(function(d){return d.type===type&&(d.system_role===true||(d.system_role===undefined&&d.id===canonical))})||null} // Only the designated registry record owns the system measurements and commands.
function deviceVisible(id){return flags[id]!==false}
function batteryLive(){var d=configuredBattery();return !!(d&&deviceVisible(d.id)&&state&&state.battery&&state.battery.jbd&&state.battery.jbd.fresh)}
function loadsLive(){var d=configuredDcLoad();return !!(d&&deviceVisible(d.id)&&state&&state.dc_load_meter&&state.dc_load_meter.fresh)}
function camperDcLoadsVisible(){var d=configuredDcLoad(),flow=state&&state.ac_flow||{};if(d&&!deviceVisible(d.id))return false;return loadsLive()||(flow.camper_dc_master_known===true&&typeof flow.camper_dc_master_enabled==='boolean')}
function localSourceSense(name){
 var io=state&&state.local_io||{},flow=state&&state.ac_flow||{};
 if(name==='source_b'||name==='ac_charger'||name==='line_power'||name==='shore')return typeof flow.source_b_available==='boolean'?flow.source_b_available:io.source_b_known===true?io.source_b_present===true:null; // Recognize Line Power without changing the installed device identity.
 if(name==='renogy')return typeof flow.vehicle_power_available==='boolean'?flow.vehicle_power_available:io.vehicle_power_known===true?io.vehicle_power_available===true:null;
 if(name==='inverter'||name==='source_a')return typeof flow.source_a_available==='boolean'?flow.source_a_available:io.source_a_known===true?io.source_a_present===true:null;
 return null
}
function localDeviceRecord(device){return (state&&state.local_devices||[]).find(function(item){return item.id===device.id})||null}
function localDeviceOutputState(device){
  var record=localDeviceRecord(device),io=state&&state.local_io||{},parts=String(device&&device.serial||'').split(','),channel=Number(parts[1])||0,sample=(io.outputs||[]).find(function(item){return item.channel===channel}),activeHigh=parts[3]!=='0',known=!!(record&&typeof record.latch_on==='boolean'),enabled=known?record.latch_on:null;
  if(!known&&sample&&sample.latch_known===true){known=true;enabled=sample.latch_high===activeHigh;}
  return {known:known,enabled:enabled,channel:channel,mode:sample&&sample.mode||'auto'};
}
function localChargerState(device){
 var isRenogy=device&&device.type==='Renogy',flow=state&&state.ac_flow||{},source=isRenogy?flow.vehicle_power_available:flow.source_b_available,record=localDeviceRecord(device),output=localDeviceOutputState(device);
 if(device&&device.system_role!==true)source=record&&record.enabled!==false&&record.feedback_known===true&&typeof record.active==='boolean'?record.active:null; // Use this additional charger's own contact for its availability.
 var inputKnown=typeof source==='boolean',inputActive=inputKnown&&source===true,ac=acFlowState(),sourcePermitted=device.system_role!==true||isRenogy||(ac.ats_source==='line_power'&&ac.ats_output_ac_valid===true&&flow.ac_charger_source_permitted!==false); // Recognize Line Power without changing the installed device identity.
 return {device:device,inputKnown:inputKnown,inputActive:inputActive,enableKnown:output.known,enabled:output.enabled,sourcePermitted:sourcePermitted,active:inputKnown&&inputActive&&sourcePermitted&&output.enabled===true,mode:output.mode,record:record};
}
function localChargerActive(device){return localChargerState(device).active}
function localChargerStatusText(status){if(status.device&&status.device.system_role!==true)return !status.inputKnown?'Input unknown':!status.inputActive?'Input inactive':!status.enableKnown?'Input active':status.enabled?'Input active · enabled':'Input active · enable off'; // Describe this device using its own contact and output.
 if(!status.inputKnown)return status.device&&status.device.type==='Renogy'?'Vehicle power unknown':'Source B unknown';if(!status.inputActive)return status.device&&status.device.type==='Renogy'?'Vehicle power unavailable':'Source B unavailable';if(!status.sourcePermitted)return 'Not charging · Source B is not supplying camper AC';if(status.enableKnown&&status.enabled===false)return 'Source available · enable off';if(!status.enableKnown)return 'Source available · enable unknown';return status.device&&status.device.type==='Renogy'?'Vehicle power available · enabled':'Source B available · AC Charger enabled'}
function localChargerTone(status){return status.active?'charging':status.inputKnown&&status.inputActive&&(!status.sourcePermitted||status.enableKnown&&status.enabled===false)?'not-charging':'unavailable'}
function acChargerLive(){var d=configuredLocalType('AC Charger');return !!(d&&deviceVisible(d.id)&&localChargerActive(d))}
function renogyIndicated(){var d=configuredLocalType('Renogy');return !!(d&&deviceVisible(d.id)&&localChargerActive(d))}
function renogyLive(){return !!(renogyIndicated()&&!acChargerLive()&&!generatorLive()&&batteryLive()&&loadsLive()&&state.power_balance&&state.power_balance.source_attribution==='renogy'&&Number.isFinite(Number(state.power_balance.natural_power_w)))}
function generatorOutputChannel(){var d=configuredLocalType('Generator');return d?Number((d.serial||'0,0').split(',')[1])||0:0}
function generatorControlSummary(g){
  if(!generatorOutputChannel())return 'No output assigned';
  var phase=String(g.phase||'off').toLowerCase();
  if(phase==='manual')return 'Manual relay control - use Output status';
  if(phase==='cooldown')return 'Cooling down - output '+(g.command_on?'on':'off');
  if(phase==='stopping')return 'Stopping - output '+(g.command_on?'on':'off');
  if(phase==='fault')return 'Control fault - '+(g.reason||'check details');
  if(g.command_on)return (phase==='starting'?'Start requested':phase==='warmup'?'Warming up':'Output on')+(g.running_known?(g.running?' - running confirmed':' - waiting for running feedback'):' - running unconfirmed');
  return (g.automatic_enabled&&!generatorInstalled()?'Auto waiting for generator setup':g.automatic_enabled?'Auto - output off':'Output off')+(g.running_known?(g.running?' - still running':' - stopped confirmed'):'');
}
 function overviewActionButton(label,attributes,selected,disabled){
   var data=(attributes||[]).map(function(attribute){return ' '+attribute[0]+'="'+escapeHtml(attribute[1])+'"'}).join('');
   return '<button type="button"'+data+' class="overview-action '+(selected?'selected':'')+'" aria-pressed="'+(selected?'true':'false')+'"'+(disabled?' disabled':'')+'>'+escapeHtml(label)+'</button>';
 }
 function overviewActionGroup(label,buttons){var content=buttons.join(''),hasSwitch=buttons.some(function(button){return button.indexOf('quick-ownership-row')>=0});return '<div class="overview-actions'+(hasSwitch?' overview-switch-group':'')+'" role="group" aria-label="'+escapeHtml(label)+'">'+content+'</div>'} // Let persistent choices retain the shared switch geometry while momentary buttons keep their existing group.
 function generatorControlButtons(g,showSelection){
   var stopping=['cooldown','stopping'].indexOf(String(g.phase||'').toLowerCase())>=0,missing=!generatorOutputChannel()||String(g.phase||'').toLowerCase()==='manual';
   var startSelected=!g.automatic_enabled&&g.running_known===true&&g.running===true,stopSelected=!g.automatic_enabled&&g.running_known===true&&g.running===false;
   var momentary=overviewActionGroup('Generator start and stop',[
     overviewActionButton('Start',[['data-generator','start']],showSelection&&startSelected,missing||g.command_on||stopping),
     overviewActionButton(stopping?'Stopping...':'Stop',[['data-generator','stop']],showSelection&&stopSelected,missing||stopping||(!g.command_on&&String(g.phase||'off').toLowerCase()==='off'))
   ]); // Start and Stop remain explicit sequenced actions rather than persistent switches.
   var automatic=quickSwitchRow('Auto','Generator automatic control',typeof g.automatic_enabled==='boolean'?g.automatic_enabled:null,' data-generator="automatic" data-generator-value="'+(g.automatic_enabled?'false':'true')+'"',missing&&!g.automatic_enabled,'Select automatic generator control.'); // Automatic ownership is the persistent two-state policy.
   return '<div class="generator-control-set">'+momentary+'<div class="generator-auto-switch">'+automatic+'</div></div>'; // Keep the one-time actions visually separate from Auto.
}
function generatorLive(){var d=configuredLocalType('Generator'),g=state&&state.generator,phase=String(g&&g.phase||"").toLowerCase(),activePhases=["starting","warmup","running","cooldown","stopping"];return !!(d&&deviceVisible(d.id)&&g&&(g.command_on===true||g.running===true||activePhases.indexOf(phase)>=0))}
function generatorInstalled(){return !!configuredLocalType('Generator')}
function historyFinite(v){return v!==null&&v!==undefined&&v!==''&&Number.isFinite(Number(v))} // Reject absent and nonnumeric readings on every page, including the first live frame.
