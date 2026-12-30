function equipmentTitle(type){ // Resolve the same product names in Add, Settings and detail.
  var product=hardwareDeviceChoices().find(function(d){return d.id===type}); // Use only supported product names.
  return product?product.name:'Device'; // Unknown equipment still has an accessible title.
} // End product label.
function equipmentRow(title,icon,subtitle,detail,action,disabled){ // Make the entire row the only destination for this item.
  var arrow='<span class="equipment-chevron" aria-hidden="true">&#8250;</span>'; // Match the Settings navigation disclosure.
  var caption=subtitle&&String(subtitle).trim().toLocaleLowerCase()!==String(title).trim().toLocaleLowerCase()?'<small>'+escapeHtml(subtitle)+'</small>':''; // Skip repeated saved names without changing meaningful role text.
  return '<button type="button" class="equipment-entry'+(disabled?' is-disabled':'')+'" '+action+'><span class="settings-symbol" aria-hidden="true">'+glyph(icon||'system')+'</span><span class="equipment-caption"><strong>'+escapeHtml(title)+'</strong>'+caption+'</span><span class="equipment-route">'+escapeHtml(detail||'')+'</span>'+arrow+'</button>'; // Escape saved display names and compact connection labels.
} // End shared device row.
function hardwareRegistry(s){ // Show saved devices exactly once and retain access to disabled ones.
  var records=Array.isArray(s.modular_devices)?s.modular_devices:[]; // A new installation starts empty.
  function render(d){ // Resolve identity and the active assignment without exposing private data.
    var type=equipmentTitle(d.type),title=d.name||type,id=escapeHtml(d.id); // Display the saved name verbatim.
    var assignment=d.type==='SmartShunt'?shuntCircuitTitle(d.role):environmentType(d.type)?temperatureName(d.role):pzemType(d.type)?d.role:''; // Keep the role available when the name already spells out the product.
    var subtitle=title.trim().toLowerCase()===type.toLowerCase()?assignment:type; // A saved circuit name never hides the meter model.
    var link=d.connection||d.transport||''; // Keep technical addresses inside the device.
    var route=link==='Bluetooth LE'?'Bluetooth':link==='Board I/O'?'Wired':link==='RS485'&&d.modbus_unit_id?'RS485 \u00b7 '+d.modbus_unit_id:link; // Distinguish instruments sharing one bus.
    if(puhAddressOf(d))route='Renogy PUH'; // Identify monitored inverters in the existing equipment directory.
    return equipmentRow(title,d.icon,subtitle,d.enabled===false?'Disabled':route,'data-equipment-detail="'+id+'" data-device="'+id+'"',d.enabled===false); // Include an accessible edit path even when offline.
  } // End device mapping.
  var groups=[['Batteries & meters',['JBD','SmartShunt','PZEM-016','PZEM-017']],['Solar',['TriStar60','SmartSolar30','ProStar40','SunSaverMPPT']],['Power',['AC Charger','Renogy','Inverter','Generator']],['Climate',[]],['Temperature sensors',['XY-MD02','JRTH424']]]; // Group by the job, independently of installation order.
  var displayed=new Set(); // Preserve unrecognized and disabled equipment once.
  function group(title,rows){return rows?'<section class="equipment-set"><h4>'+title+'</h4><div class="equipment-rows">'+rows+'</div></section>':''} // Hide empty headings.
  var body=groups.map(function(g){ // Use short sections instead of a separate built-in submenu.
    var devices=records.filter(function(d){return d.enabled!==false&&g[1].includes(d.type)}).sort(deviceDisplayOrder); // Honor saved order within each section.
    var rows=devices.map(function(d){displayed.add(d);return render(d)}).join(''); // Place installed devices once.
    if(g[0]==='Power'&&s.transfer_design)rows+=equipmentRow('Transfer switch','transfer','','','data-transfer-details'); // Treat the transfer assembly like the other equipment.
    if(g[0]==='Climate'){ // A control has its own entry even when its sensor has not arrived.
      rows+=equipmentRow('Furnace','flame','Thermostat','','data-equipment-settings="cabin"'); // Open the existing thermostat without assigning a relay.
      if(Number(s.fan_do))rows+=equipmentRow('Cabinet fan','fan','Temperature limits','','data-equipment-settings="temperature"'); // Preserve the existing settings for the assigned fan.
    } // These are built-in controls, never fabricated device records.
    if(g[0]==='Temperature sensors'){ // List unassigned temperature locations alongside installed sensors.
      ['Cabinet','Cabin'].forEach(function(role){ // One sensor can own the fan and a different sensor can own the furnace.
        if(records.some(function(d){return environmentType(d.type)&&d.role===role}))return; // An existing sensor, including a disabled one, already has its own editor.
        var cabinet=role==='Cabinet'; // Only cabinet air belongs to the fan.
        rows+=equipmentRow(temperatureName(role),'temperature',cabinet?'Add sensor for fan':'Add sensor for furnace','','data-add-temperature="'+role+'"'); // Enter the selected location in one tap, even on a narrow phone.
      }); // Saved sensors replace their setup rows immediately.
    } // Use the same directory layout as the meters.
    if(g[0]==='Batteries & meters'&&!configuredBatteryDestination())rows=equipmentRow('Battery profile','battery','','','data-equipment-settings="battery"')+rows; // Permit setup before the first battery monitor is connected.
    return group(g[0],rows); // Share one row style across local and connected devices.
  }).join(''); // End present equipment.
  body+=group('Other devices',records.filter(function(d){return d.enabled!==false&&!displayed.has(d)}).map(render).join('')); // Preserve existing device access during migrations.
  body+=group('Disabled',records.filter(function(d){return d.enabled===false}).map(render).join('')); // Avoid an empty disabled category.
  var empty=records.length?'':'<p class="equipment-empty">No devices configured</p>'; // A single action can start setup from scratch.
  return '<div class="equipment-directory"><div class="equipment-heading"><h3>Devices</h3><button type="button" class="equipment-add" id="addHardware"><span class="equipment-add-symbol" aria-hidden="true">'+glyph('devices')+'</span><span>Add device</span></button></div>'+empty+body+'</div>'; // Keep the primary action in the header with the shared device glyph.
} // End configured inventory.
function hardwareDeviceChoices(){ // Keep supported add paths explicit and grouped by the actual driver family.
  return [{id:'TriStar60',name:'Morningstar TriStar',icon:'solar',connection:'Ethernet'},{id:'SmartSolar30',name:'Victron SmartSolar',icon:'solar',connection:'Bluetooth LE or VE.Direct USB',defaultConnection:'Bluetooth LE'},{id:'ProStar40',name:'Morningstar ProStar',icon:'solar',connection:'Ethernet or USB',defaultConnection:'USB'},{id:'SunSaverMPPT',name:'Morningstar SunSaver MPPT',icon:'solar',connection:'USB'},{id:'JBD',name:'JBD battery',icon:'battery',connection:'Bluetooth LE'},{id:'SmartShunt',name:'Victron SmartShunt',icon:'loads',connection:'Bluetooth LE'},{id:'PZEM-016',name:'Peacefair PZEM-016',icon:'loads',connection:'RS485'},{id:'PZEM-017',name:'Peacefair PZEM-017',icon:'loads',connection:'RS485'},{id:'XY-MD02',name:'Senzooe XY-MD02',icon:'system',connection:'RS485'},{id:'JRTH424',name:'JRTH424 environment sensor',icon:'system',connection:'RS485'},{id:'Renogy',name:'Vehicle charger',icon:'truck',connection:'Wired',defaultConnection:'Board I/O'},{id:'AC Charger',name:'VEVOR AC Charger',icon:'charger',connection:'Wired',defaultConnection:'Board I/O'},{id:'Generator',name:'Generator',icon:'generator',connection:'Wired',defaultConnection:'Board I/O'},{id:'Inverter',name:'Inverter',icon:'inverter',connection:'Wired',defaultConnection:'Board I/O'}]; // Show the connection at the camper and retain each device's stored transport.
}
function morningstarUsbType(type){return type==='ProStar40'||type==='SunSaverMPPT'}
function environmentType(type){return type==='XY-MD02'||type==='JRTH424'} // These models share the two climate locations.
function temperatureName(role){return role==='Cabinet'?'Cabinet temperature':role==='Cabin'?'Inside temperature':'Temperature sensor'} // Translate the stored locations into shared device names.
function climateSensors(){return configuredDevices().filter(function(d){return environmentType(d.type)})} // Respect disabled and removed equipment in every view.
function climateLocation(role){var matches=climateSensors().filter(function(d){return d.role===role});return matches.length===1?matches[0]:null} // Never select an ambiguous reading.
function cabinetTemperatureMax(){return climateLocation('Cabinet')?.type==='XY-MD02'?60:80} // The cabinet model sets the highest temperature it can report.
function rs485MeasurementType(type){return pzemType(type)||environmentType(type)} // Share unit ownership rules across every configured RS485 meter.
function nextRs485UnitId(records){for(var unit=1;unit<=247;unit++)if(!records.some(function(d){return d.enabled!==false&&rs485MeasurementType(d.type)&&Number(d.modbus_unit_id)===unit}))return unit;return 0} // Select the first free active-bus unit without reusing an enabled PZEM owner.
function nextEnvironmentRole(records){return ['Cabinet','Cabin'].find(function(role){return !records.some(function(d){return d.enabled!==false&&environmentType(d.type)&&d.role===role})})||''} // Keep each optional sensor role independently owned.
function proStarEthernet(type,transport){return type==='ProStar40'&&transport==='Ethernet'}
function validProStarIp(address){
  var parts=address.split('.');
  return parts.length===4&&parts.every(function(p){return /^(0|[1-9][0-9]{0,2})$/.test(p)&&Number(p)<=255})&&
    Number(parts[0])>0&&Number(parts[0])!==127&&Number(parts[0])<224;
}
function localEquipmentType(type){return ['Renogy','AC Charger','Generator','Inverter'].indexOf(type)>=0}
function additionalLocalEquipmentRecords(){return configuredLocalDevices()}
function localEquipmentFeedbackKnown(d){var live=(state&&state.local_devices||[]).find(function(x){return x.id===d.id});return !!(live&&live.enabled!==false&&live.feedback_known===true&&typeof live.active==='boolean')}
function localEquipmentFeedbackActive(d){var live=(state&&state.local_devices||[]).find(function(x){return x.id===d.id});return !!(localEquipmentFeedbackKnown(d)&&live.active===true)}
function additionalLocalEquipment(){return additionalLocalEquipmentRecords().filter(localEquipmentFeedbackActive)}
function localAssignmentError(w,records){
 var inputs={},outputs={},id=w.id||(w.type==='AC Charger'?'ac_charger':w.type.toLowerCase());

 if(!w.id&&records.some(function(d){return d.id===id}))id+='-new';
 ['inverter_contactor_do','line_power_contactor_do','inverter_do','ats_transfer_assist_do','ac_charger_do','camper_dc_do','fan_do','renogy_do','generator_do','spare_do','furnace_do'].forEach(function(k){var owner={inverter_do:'inverter',ac_charger_do:'ac_charger',renogy_do:'renogy',generator_do:'generator'}[k];if(Number(settings[k])&&(!owner||owner!==w.id))outputs[Number(settings[k])]=true}); // Retain the configured AC input icon and relay allocation.
 records.forEach(function(d){if(d.id===w.id||d.enabled===false||!localEquipmentType(d.type))return;var pair=(d.serial||'0,0').split(',');if(Number(pair[0]))inputs[Number(pair[0])]=true;if(Number(pair[1]))outputs[Number(pair[1])]=true});
 return w.enabled!==false&&((Number(w.input)&&inputs[Number(w.input)])||(Number(w.output)&&outputs[Number(w.output)]))?'That channel is assigned to another device. Choose a free channel or None.':'';
}
var hardwareWizard=null,hardwareWizardFocus=null;
function hardwareWizardForm(){ // Resolve the active form instead of reading a stale hidden modal copy.
  return q('[data-device-page] form#hardwareWizard')||q('#modal.open form#hardwareWizard'); // The full device page owns inline edits; the open modal owns enrollment.
}
function closeHardwareWizard(){
  var modal=q('#modal'),body=q('#modalbody');hardwareWizard=null;if(body)body.innerHTML='';if(modal){modal.classList.remove('open');modal.removeAttribute('aria-labelledby');modal.onkeydown=null;modal.onclick=null;} // Remove every wizard node so a later enrollment cannot duplicate field IDs.
  var returnFocus=hardwareWizardFocus&&hardwareWizardFocus.isConnected?hardwareWizardFocus:q('#addHardware');if(returnFocus&&returnFocus.focus)returnFocus.focus();
  hardwareWizardFocus=null;
}
function openHardwareWizard(id,removeDirect){ // Route existing devices straight into the single equipment page.
  if(id){detail(id,document.activeElement);return} // Existing devices never need a second editor.
  hardwareWizardFocus=document.activeElement; // Restore focus after enrollment.
  loadHardwareRecord(null,false);renderHardwareWizard(); // Begin a clean record with no inherited credentials.
} // End enrollment entry.
function loadHardwareRecord(record,removeDirect){ // Copy the selected record without mutating saved settings.
  hardwareWizard={id:record?record.id:'',step:record?1:0,type:record?(record.type||record.id):'TriStar60',name:record?(record.name||record.id):'',role:record?(record.role||fixedEquipmentRole(record.type)):'',icon:record?(record.icon||'solar'):'solar',transport:record?(record.connection||record.transport):'Ethernet',address:record?(record.address||''):'',serial:record?(record.serial||''):'',pairing_pin:'',pairing_pin_set:record?record.pairing_pin_set===true||record.pin_set===true:false,private_key_set:record?record.key_set===true||record.key_present===true||record.private_key_set===true:false,controller_serial_set:record?record.controller_serial_set===true:false,jbd_hardware_id:record?(record.jbd_hardware_id||''):'',jbd_software_version:record&&Number(record.jbd_software_version)>0?String(record.jbd_software_version):'',modbus_unit_id:record&&record.modbus_unit_id!=null?record.modbus_unit_id:1,key:'',enabled:record?record.enabled!==false:true}; // Seed only this device and leave saved credentials private.
  hardwareWizard.puh_address=puhAddressOf(record);hardwareWizard.inverter_model=hardwareWizard.puh_address?'puh':'generic'; // Preserve every existing wired inverter as Generic.
  hardwareWizard.puh_manual=false; // A saved address remains selected even away from the camper.
  hardwareWizard.shunt_rating_a=record&&record.shunt_rating_a>0?record.shunt_rating_a:''; // Unknown ratings stay blank until supplied.
  hardwareWizard.shunt_orientation=record&&record.shunt_orientation==='reversed'?'reversed':'normal'; // Preserve each meter's own sign convention.
  if(record&&record.type==='SmartShunt')hardwareWizard.role=shuntCircuit(record.role); // Match the displayed role to the legacy input name.
  var endpoint=proStarEthernet(hardwareWizard.type,hardwareWizard.transport)?hardwareWizard.address.split(':'):[];
  hardwareWizard.ethernet_address=endpoint[0]||'';
  hardwareWizard.tcp_port=endpoint[1]||'502';
  hardwareWizard.usb_address=endpoint.length?'':hardwareWizard.address;
  if(endpoint.length)hardwareWizard.address=hardwareWizard.ethernet_address;
  var pair=hardwareWizard.serial.split(',');hardwareWizard.input=Number(pair[0])||0;hardwareWizard.output=Number(pair[1])||0;hardwareWizard.input_low=pair[2]!=='0';hardwareWizard.output_high=pair[3]!=='0';
} // End record restoration.
function hardwareName(type,records){ // Give the first and every additional unit a usable name without typing.
  var base=({TriStar60:'TriStar',SmartSolar30:'SmartSolar',ProStar40:'ProStar',SunSaverMPPT:'SunSaver MPPT',JBD:'Battery',SmartShunt:'SmartShunt','PZEM-016':'AC monitor','PZEM-017':'DC monitor','XY-MD02':'Temperature sensor',JRTH424:'Temperature sensor',Renogy:'Vehicle charger','AC Charger':'AC charger'})[type]||equipmentTitle(type); // Do not infer installed capacity from a driver ID.
  var names=new Set(records.map(function(d){return String(d.name||'').trim().toLowerCase()})),name=base,n=1; // Retain unique, editable labels on the power diagram.
  while(names.has(name.toLowerCase()))name=base+' '+(++n); // Reuse a free name without reusing any device identity.
  return name; // The server issues a separate stable ID.
} // End automatic display naming.
function fixedEquipmentRole(type){ // Retain the saved protocol vocabulary for types with only one job.
  return ({'JBD':'House battery','PZEM-016':'AC power monitoring','Inverter':'AC loads','Generator':'Generator','Renogy':'Vehicle charging','AC Charger':'AC battery charging'})[type]||(solarControllerType(type)?'Solar charging':''); // Firmware dispatch is by product type and connection.
} // End fixed purpose lookup.
function equipmentAssignment(w){ // Only ask the owner questions that change what Solstice measures.
  if(environmentType(w.type))return selectField('Temperature for','setup_role',w.role,[{value:'Cabinet',label:'Cabinet fan'},{value:'Cabin',label:'Furnace'}]); // Match the thermostat and fan inputs exactly.
  if(w.type==='PZEM-017')return selectField('Measures','setup_role',w.role,[{value:'Camper DC loads',label:'Camper DC loads'},{value:'Additional DC circuit',label:'Separate DC circuit'}]); // Give separate circuits their own history.
  if(w.type!=='SmartShunt')return ''; // Fixed-purpose products do not need a purpose field.
  var ratings=[300,500,1000,2000],rating=Number(w.shunt_rating_a)||0; // Include common ratings without overwriting a saved calibration.
  if(rating&&!ratings.includes(rating))ratings.push(rating); // Round-trip other installed sizes.
  var choices=[{value:'',label:'Unspecified'}].concat(ratings.map(function(amps){return {value:amps,label:amps+' A'}})); // Empty is explicitly unconfigured.
  return selectField('Measures','setup_role',w.role,shuntChoices(w.role))+selectField('Shunt rating','setup_shunt_rating_a',rating||'',choices)+selectField('Current direction','setup_shunt_orientation',w.shunt_orientation,[{value:'normal',label:'Normal'},{value:'reversed',label:'Reversed'}]); // Use the registry's circuit values, never a typed explanation.
} // End measurement choices.
function equipmentEditorFields(w){ // Share a single form between initial pairing and existing device pages.
  var identity=equipmentAssignment(w); // Put the measurement or control assignment ahead of cosmetic choices.
  if(w.sensorSetup&&!w.id)identity=selectField('Sensor model','setup_type',w.type,hardwareDeviceChoices().filter(function(d){return environmentType(d.id)}).map(function(d){return {value:d.id,label:d.name}}))+identity; // Both temperature pages use the supported sensor list.
  identity+=wizardField(w.type==='SmartShunt'?'Circuit name':'Name','name',w.name,'Optional name'); // Custom names remain optional.
  var icons=[['solar','Solar'],['battery','Battery'],['charger','AC charger'],['loads','Loads'],['inverter','Inverter'],['truck','Vehicle'],['line_power','Line Power'],['generator','Generator'],['system','Environment']]; // Reuse the dashboard symbols.
  identity+=selectField('Icon','setup_icon',w.icon==='shore'?'line_power':w.icon,icons.map(function(pair){return {value:pair[0],label:pair[1]}})); // Keep the saved symbol editable.
  if(w.id)identity+=checkField('Enabled','setup_enabled',w.enabled); // New devices start enabled.
  var link='<section class="equipment-block"><h3>'+(localEquipmentType(w.type)&&w.type!=='Inverter'?'Wiring':'Connection')+'</h3><div class="equipment-fields" id="equipmentConnection">'+wizardConnectionFields(w)+'</div></section>'; // Give credentials a permanent, predictable location.
  var commit=w.inline?'':'<div class="equipment-commit"><button type="submit" class="action primary">'+(w.id?'Save device':'Add device')+'</button></div>'; // Only the standalone add flow needs its own submission.
  return '<section class="equipment-block"><h3>Device</h3><div class="equipment-fields">'+identity+'</div></section>'+link+'<p id="wizardError" class="wizard-error" role="alert"></p>'+commit; // Existing equipment shares the device page action.
} // End shared editor.
function equipmentEditor(record){ // Prepare one editor for the selected saved device, including disabled equipment.
  if(!hardwareWizard||!hardwareWizard.inline||hardwareWizard.id!==record.id)loadHardwareRecord(record,false); // Keep an in-progress inline draft intact when telemetry redraws the page.
  hardwareWizard.inline=true; // Reuse the detail sheet and its close/keyboard handling.
  return '<form id="hardwareWizard" class="equipment-inline" novalidate>'+equipmentEditorFields(hardwareWizard)+'</form>'; // Keep policy forms separate to avoid submitting unrelated settings.
} // End inline editor.
function equipmentRemoval(){ // Put the destructive action after all normal settings, away from the main list.
  return '<div class="equipment-removal"><button type="button" id="wizardAskRemove">Remove device</button><div id="equipmentRemovalConfirm" hidden><p>Remove this device? Recorded history will stay available.</p><div><button type="button" id="wizardBack">Keep device</button><button type="button" id="wizardRemove">Remove</button></div><p role="alert" id="removeError"></p></div></div>'; // Ask only after an explicit removal tap.
} // End removal.
function bindHardwareFields(w,form){ // Rebind only changing connection fields, leaving scroll, settings and unsaved values intact.
  form=form||hardwareWizardForm();if(!form)return; // Never bind a hidden duplicate form.
  var purpose=form.querySelector('#setup_role'),name=form.querySelector('#setup_name'); // Keep default names meaningful when the assignment changes.
  if(purpose&&name){ // Never change a custom device name just because its address changed.
    var label=function(){return environmentType(w.type)?temperatureName(purpose.value):shuntCircuitTitle(purpose.value)}; // Use the same wording as the visible choice.
    var previous=label(),initialName=w.name; // Remember the old generated name while the user considers another circuit.
    purpose.onchange=function(){ // Show the suggested name before the single page save.
      var next=label(),current=name.value.trim(); // Preserve owner names that differ from the assignment.
      if(!current||current.toLowerCase()===previous.toLowerCase()||!w.id&&current===initialName)name.value=next; // Only follow the role for an untouched or generated name.
      previous=next; // Repeated changes in one edit follow the last choice.
    }; // The existing form reads both visible values on Save.
  } // Contacts, chargers and other fixed-purpose devices have no role selector.
  bindPuhFields(w,form); // The same controls serve initial setup and the full Inverter page.
  var transport=form.querySelector('#setup_transport'); // Some devices use a fixed transport.
  if(transport)transport.onchange=function(){ // A transport change replaces just the relevant fields.
    var before=w.transport;wizardRead(form);if(before===w.transport)return; // Capture drafts before replacing the connection.
    w.address='';w.ethernet_address='';w.usb_address='';w.serial='';w.key='';w.pairing_pin=''; // Never transfer credentials to a different endpoint.
     var connection=form.querySelector('#equipmentConnection');if(connection)connection.innerHTML=wizardConnectionFields(w);bindHardwareFields(w,form); // Leave every other section intact.
     var next=form.querySelector('#setup_address');if(next)next.focus({preventScroll:true}); // Keep the new address field within keyboard reach.
  }; // End transport choice.
  var identity=form.querySelector('[data-use-jbd-identity]');if(identity)identity.onclick=function(){ // Use only the currently matched identity.
    wizardRead(form);var live=matchingJbdLiveIdentity(w);if(!live){var error=form.querySelector('#wizardError');if(error)error.textContent='Reconnect this battery to read its identity.';return} // Prevent another pack's metadata being adopted.
    var hardware=form.querySelector('#setup_jbd_hardware_id'),software=form.querySelector('#setup_jbd_software_version');if(hardware)hardware.value=w.jbd_hardware_id=live.hardware_id;if(software)software.value=w.jbd_software_version=String(live.software_version);if(hardware)hardware.dispatchEvent(new Event('input',{bubbles:true})); // Fill the two linked fields together.
  }; // End identity adoption.
} // End connection actions.
function bindInlineHardware(){ // Wire the device form without replacing the containing sheet.
  var root=q('[data-device-page]'),w=hardwareWizard,form=root&&root.querySelector('form#hardwareWizard');if(!w||!w.inline||!form)return; // Other detail sheets are read-only or manage a policy.
  form.onsubmit=saveHardwareWizard;bindHardwareFields(w,form); // Use the same registry write as enrollment.
  var remove=root.querySelector('#wizardAskRemove'),confirm=root.querySelector('#equipmentRemovalConfirm'),keep=root.querySelector('#wizardBack'),submit=root.querySelector('#wizardRemove'); // Keep the confirmation inside the active page.
  if(!remove||!confirm||!keep||!submit)return; // A new inside sensor has no saved record to remove.
  remove.onclick=function(){remove.hidden=true;confirm.hidden=false;keep.focus()}; // Make the non-destructive choice first.
  keep.onclick=function(){confirm.hidden=true;remove.hidden=false;remove.focus()}; // Cancel without losing any inputs.
  submit.onclick=async function(){ // Remove only the selected record.
    submit.disabled=keep.disabled=true; // Ignore repeated submissions.
    try{await removeHardwareRecord(w.id,true);if(hardwareWizard===w){closeDeviceDetail();render()}} // Refresh only the originating view.
    catch(error){if(hardwareWizard===w){q('#removeError').textContent=error.message||'Could not remove this device.';submit.disabled=keep.disabled=false}} // Keep an actionable failure next to Remove.
  }; // End deletion.
} // End inline bindings.
function wizardField(label,name,value,placeholder,type){return field(label,'setup_'+name,value,placeholder||'',type||'text')}
function wizardPrivateNote(saved,label){return saved?'<small class="private-marker">'+escapeHtml(label)+' saved</small>':''} // Never put a secret into the rendered document.
function wizardIdentityValue(value){return String(value==null?'':value).trim().toLowerCase()} // Compare saved transport identities without treating MAC case or surrounding whitespace as a replacement.
function wizardPrivateSaved(record,key){return !!(record&&(record[key+'_set']===true||record[key+'_present']===true||record['private_'+key+'_set']===true||(key==='pairing_pin'&&record.pin_set===true)))} // Read current and legacy backend markers without returning the secret itself.
function normalizeWizardConnection(w){ // Clear fields that belong to a different transport or device family.
  if(w.type!=='SmartSolar30'&&w.type!=='SmartShunt'){w.key='';w.private_key_set=false;} // Never carry a Victron key into another family.
  if(w.type!=='SmartSolar30'){w.pairing_pin='';w.pairing_pin_set=false;} // Only SmartSolar uses the pairing PIN in this wizard.
  if(w.transport!=='Bluetooth LE'){w.key='';w.pairing_pin='';} // Switching to USB or Ethernet must not reuse radio secrets.
  if(w.type!=='SmartSolar30'||w.transport!=='Bluetooth LE')w.serial=w.type==='SmartSolar30'&&w.transport==='USB'?w.serial:''; // Keep only the serial field required by the selected SmartSolar transport.
  if(w.type!=='JBD'){w.jbd_hardware_id='';w.jbd_software_version='';} // Keep JBD identity metadata out of every other family.
}
function wizardRead(form){
  if(!hardwareWizard)return;
  form=form||hardwareWizardForm();if(!form)return; // Read only the visible owner of the current edit.
  var transport=hardwareWizard.transport;
  form.querySelectorAll('[name]').forEach(function(el){ // Preserve ordinary form values and saved wiring when editing a device.
    var key=el.name.replace(/^setup_/,''); // Convert form names to the device draft.
    hardwareWizard[key]=el.type==='checkbox'?el.checked:el.dataset&&el.dataset.wiringSense!==undefined?el.value==='true':el.value; // A reversed connection must remain false.
  });
  if(hardwareWizard.type==='ProStar40'){
    hardwareWizard[transport==='Ethernet'?'ethernet_address':'usb_address']=hardwareWizard.address;
    hardwareWizard.address=hardwareWizard[hardwareWizard.transport==='Ethernet'?'ethernet_address':'usb_address'];
  }
  normalizeWizardConnection(hardwareWizard); // Remove stale family credentials immediately after a field read.
}
function matchingJbdLiveIdentity(w){ // Restrict live identity reuse to the unchanged enrolled JBD record.
  if(!w||w.type!=='JBD'||!w.id)return null; // New records have no trusted saved address to match.
  var record=(settings.modular_devices||[]).find(function(d){return d.id===w.id}),live=jbdReadingsFor(record); // Read the saved identity and current public telemetry together.
  if(!record||!live||record.address!==w.address||live.hardware_id_live!==true||live.hardware_id_known!==true||!live.hardware_id||!Number.isInteger(Number(live.software_version))||Number(live.software_version)<1||Number(live.software_version)>255)return null; // Reject stale, unknown or mismatched identity.
  return live; // Return only the public hardware and software values.
}
function inverterProfileFields(w){ // Keep the power remote wired for both profiles.
  if(w.type!=='Inverter'||!(PREVIEW||settings.puh_monitor||puhAddressOf(w)))return ''; // A paired dashboard may reach an older controller during an update.
  var html=selectField('Model','setup_inverter_model',w.inverter_model||'generic',[{value:'generic',label:'Generic'},{value:'puh',label:'Renogy PUH'}]); // The unit reports the precise size.
  if(w.inverter_model!=='puh')return html; // A Generic inverter requires no radio settings.
  var mac=String(w.puh_address||'').trim().toUpperCase(),choices=[{value:'',label:'Choose nearby'}]; // Never pair to the first advertisement automatically.
  if(mac&&!w.puh_manual)choices.push({value:mac,label:mac}); // The saved unit remains available while powered down.
  choices.push({value:'manual',label:'Enter address…'}); // Supply a connection path for a hidden device.
  html+=selectField('Bluetooth','setup_puh_peer',w.puh_manual?'manual':mac,choices); // Refresh nearby choices in place.
  if(w.puh_manual)html+=wizardField('Bluetooth address','puh_address',w.puh_address,'AA:BB:CC:DD:EE:FF'); // Only linking the device can require typing.
  return html; // Keep the input and relay selectors below the model.
} // All choices use existing Solstice form geometry.
function bindPuhFields(w,form){ // Reuse the equipment editor instead of a separate pairing screen.
  var profile=form.querySelector('#setup_inverter_model'),peer=form.querySelector('#setup_puh_peer');if(!profile)return; // Other device types are unchanged.
  function redraw(focus){ // Replace only this device's connection fields.
    var box=form.querySelector('#equipmentConnection');if(!box)return; // Ignore a dismissed page.
    box.innerHTML=wizardConnectionFields(w);bindHardwareFields(w,form); // Preserve the rest of the form and any unsaved edits.
    var el=form.querySelector(focus);if(el)el.focus({preventScroll:true}); // Keep the user's place.
  } // An edit never writes to the hardware until saved.
  profile.onchange=function(){wizardRead(form);redraw('#setup_inverter_model')}; // Preserve the wiring while changing the Bluetooth option.
  if(!peer)return; // No discovery requests on Generic.
  peer.onchange=function(){ // Keep an explicit choice until the owner saves it.
    wizardRead(form);w.puh_manual=peer.value==='manual';if(!w.puh_manual)w.puh_address=peer.value; // Do not lose a manually typed address on redraw.
    redraw(w.puh_manual?'#setup_puh_address':'#setup_puh_peer'); // Switch directly between selection and address entry.
  }; // Use current discovery information without initiating connections.
  var busy=false;async function nearby(){ // Recheck when the picker is revisited after powering on a device.
    if(busy||PREVIEW||!settings.puh_monitor)return;busy=true; // Avoid duplicate requests on touch and mouse.
    try{ // Reading the scanner cache does not stop other devices.
      var response=await fetchWithTimeout('/api/v1/inverters/nearby',{cache:'no-store'},4000);if(!response.ok)return; // Manual linking stays available.
      var units=await response.json();if(!peer.isConnected||w!==hardwareWizard||!Array.isArray(units))return; // A late answer cannot modify a replacement form.
      var chosen=peer.value; // Preserve the selected unit even if it has stopped advertising.
      Array.from(peer.options).forEach(function(o){if(o.dataset.discovered&&o.value!==chosen)o.remove()}); // Remove previous sightings that are no longer present.
      units.sort(function(a,b){return b.rssi-a.rssi}).forEach(function(u){ // Offer the strongest nearby candidate first.
        var address=String(u.address||'').toUpperCase();if(!validPuhMac(address)||Array.from(peer.options).some(function(o){return o.value===address}))return; // Ignore invalid and duplicate addresses.
        if((settings.modular_devices||[]).some(function(d){return d.enabled!==false&&d.id!==w.id&&inverterRadioAddress(d)===address}))return; // Already owned by another device.
        var option=new Option(address,address);option.dataset.discovered='1';peer.add(option,peer.options.length-1); // Keep Enter address last.
      }); // Never change the draft just because a result arrived.
      peer.value=chosen;peer.options[0].textContent=peer.options.length>2?'Choose nearby':'None nearby'; // Make discovery state visible in the selector.
    }catch(error){if(peer.isConnected)peer.options[0].textContent='Scan unavailable'}finally{busy=false} // Entering an address is still possible without a scan.
  } // No recurring background work for the picker.
  peer.onfocus=nearby;nearby(); // Query once on opening and again on demand.
} // Existing Save and Remove actions still own persistence.
function wizardConnectionFields(w){ // Render only fields valid for the selected driver and transport.
  if(localEquipmentType(w.type)){ // Use the same two connection choices for adding and editing equipment.
    var relay=inverterProfileFields(w)+wiringPair('Relay output','setup_output',w.output,'Output','setup_output_high',w.output_high!==false); // Output requests can close either contact.
    var lineCharger=w.type==='AC Charger'&&(w.id?w.id==='ac_charger':!(settings.modular_devices||[]).some(function(d){return d.id==='ac_charger'})); // Only the main line charger shares Line Power feedback.
    if(lineCharger&&!Number(w.input))return relay; // Preserve an older assignment for correction without suggesting an extra wire.
    var label=({Inverter:'Inverter AC',Renogy:'Vehicle power',Generator:'Generator running'})[w.type]||'Feedback input'; // Name the signal seen at the terminal.
    return relay+wiringPair(label,'setup_input',w.input,'Input','setup_input_low',w.input_low!==false); // A voltage on the input is the usual indication.
  }
  var transports=w.type==='SmartSolar30'?[{value:'Bluetooth LE',label:'Bluetooth'},{value:'USB',label:'VE.Direct USB'}]:w.type==='ProStar40'?[{value:'Ethernet',label:'Ethernet (EMC-1)'},{value:'USB',label:'USB (UMC-1)'}]:[{value:w.transport,label:w.transport==='Bluetooth LE'?'Bluetooth':w.transport}]; // Offer only transports the driver understands.
  var body=transports.length>1?selectField('Connect using','setup_transport',w.transport,transports):''; // Hide choices with only one possible transport.
  if(!rs485MeasurementType(w.type))body+=wizardField(w.transport==='Bluetooth LE'?'Bluetooth address':w.transport==='Ethernet'?'Network address':'Cable identity','address',w.address,w.transport==='Bluetooth LE'?'AA:BB:CC:DD:EE:FF':''); // The onboard bus is assigned by the driver.
  if(proStarEthernet(w.type,w.transport))body+=wizardField('TCP port','tcp_port',w.tcp_port,'502','number'); // Keep the bridge port beside its network address.
  if((w.type==='SmartSolar30'||w.type==='SmartShunt')&&w.transport==='Bluetooth LE')body+=wizardField('Instant Readout key','key',w.key,w.private_key_set?'Saved':'32 hexadecimal characters','password')+wizardPrivateNote(w.private_key_set,'Bluetooth key'); // Never show or copy the saved key.
  if(w.type==='SmartSolar30'&&w.transport==='Bluetooth LE')body+=wizardField('Bluetooth pairing PIN','pairing_pin',w.pairing_pin,w.pairing_pin_set?'Saved':'Six digits','password')+wizardPrivateNote(w.pairing_pin_set,'Pairing PIN')+wizardField('Controller serial number','serial',w.serial,'For example: HQ0000X0000')+wizardPrivateNote(w.controller_serial_set,'Controller serial'); // SmartSolar private control needs its own serial and PIN.
  if(w.type==='SmartSolar30'&&w.transport==='USB')body+=wizardField('Cable serial number','serial',w.serial,''); // USB identity is independent of Bluetooth credentials.
  if(w.type==='JBD'){ // Keep the optional public BMS identity independent from Bluetooth credentials.
    body+=wizardField('Battery hardware ID','jbd_hardware_id',w.jbd_hardware_id,'Optional, up to 31 characters'); // Store only the owner-supplied public model identity.
    body+=wizardField('Battery software version','jbd_software_version',w.jbd_software_version,'Optional, 1 to 255','number'); // Store the public firmware byte when known.
    var live=matchingJbdLiveIdentity(w);if(live)body+='<button type="button" class="action" data-use-jbd-identity>Use battery details</button>'; // Offer live identity only for the same enrolled record.
  }
  if(morningstarUsbType(w.type)||rs485MeasurementType(w.type)){ // Use the unit programmed in the instrument.
    var units=Array.from({length:247},function(_,i){return {value:i+1,label:String(i+1)}}); // List valid unicast addresses.
    if(rs485MeasurementType(w.type)&&w.enabled!==false){ // Choose among free bus addresses only.
      var occupied=new Set((settings.modular_devices||[]).filter(function(d){return d.id!==w.id&&d.enabled!==false&&rs485MeasurementType(d.type)}).map(function(d){return Number(d.modbus_unit_id)})); // Include both meters and both temperature models.
      units=units.filter(function(opt){return !occupied.has(opt.value)}); // Keep the current unit selectable when editing its owner.
    } // Other transports have separate address spaces.
    if(!Number(w.modbus_unit_id))units.unshift({value:'',label:'Select address'}); // Never assume a factory sensor address.
    body+=selectField('Modbus address','setup_modbus_unit_id',w.modbus_unit_id||'',units); // Keep the submitted unit numeric in the request.
  } // End bus address.
  return body; // Return only the fields belonging to this device family.
}
function renderHardwareWizard(){
  var w=hardwareWizard;if(!w)return;var body='';
   if(w.step===0){body='<div class="device-choices">'+hardwareDeviceChoices().map(function(d){return '<button type="button" class="device-choice" data-choose-device="'+d.id+'" data-connection="'+(d.defaultConnection||d.connection)+'"><span class="hardware-icon">'+glyph(d.icon)+'</span><strong>'+escapeHtml(d.name)+'</strong><small>'+escapeHtml(d.connection)+'</small></button>'}).join('')+'</div>';
  }else{ // Keep the selected device's configuration on a single page.
    body=equipmentEditorFields(w)+'<button type="button" class="action" id="wizardBack">Change device type</button>'; // Revisiting the type discards only unsaved new-device fields.
  } // End visible fields.
  var modal=q('#modal'); // Use the same presentation and close action as any other equipment.
  q('#modalbody').innerHTML='<h2 id="wizardTitle">'+(w.step===0?'Add device':escapeHtml(equipmentTitle(w.type)))+'</h2><form id="hardwareWizard" novalidate>'+body+'</form>'; // Keep the selected product apparent.
  q('#modalbody').scrollTop=0;modal.setAttribute('aria-labelledby','wizardTitle');modal.classList.add('open'); // Begin at the title.
  var form=modal.querySelector('form#hardwareWizard');form.onsubmit=w.step===1?saveHardwareWizard:function(e){e.preventDefault()}; // Never submit the product chooser.
  modal.querySelectorAll('[data-choose-device]').forEach(function(el){el.onclick=function(){ // Only present actual supported transports.
    var choice=hardwareDeviceChoices().find(function(d){return d.id===el.dataset.chooseDevice});if(!choice)return; // Ignore detached choices.
    var records=settings.modular_devices||[];loadHardwareRecord(null,false);w=hardwareWizard; // Reset secrets and wiring before changing product type.
    w.type=choice.id;w.name=hardwareName(w.type,records);w.role=fixedEquipmentRole(w.type);w.icon=choice.icon;w.transport=choice.defaultConnection||choice.connection; // Match the advertised driver.
    if(w.type==='SmartShunt')w.role='Custom DC branch'; // Selecting another role is optional and never double-counts by default.
    if(w.type==='PZEM-017')w.role=configuredDcLoad()?'Additional DC circuit':'Camper DC loads'; // Do not silently displace another meter.
    if(rs485MeasurementType(w.type)){w.address='board-rs485';w.modbus_unit_id=nextRs485UnitId(records)} // The physical bus is fixed.
    if(environmentType(w.type)){w.role=nextEnvironmentRole(records)||'';w.name=temperatureName(w.role);w.modbus_unit_id=''} // Ask for the actual instrument address and offer the free location.
    if(localEquipmentType(w.type))w.address='board'; // Channel selections supply its physical endpoint.
    w.step=1;renderHardwareWizard(); // Open the setup form directly after choosing a product.
  }}); // End product choices.
  var back=form&&form.querySelector('#wizardBack');if(back)back.onclick=function(){loadHardwareRecord(null,false);renderHardwareWizard()}; // Clear private entries when returning.
  bindHardwareFields(w,form); // The same transport and identity controls serve enrolled equipment.
  q('#close').onclick=closeHardwareWizard;
  modal.onclick=function(event){if(event.target===modal)closeHardwareWizard()}; // Backdrop dismissal uses the same cleanup as Close and Escape.
  modal.onkeydown=function(event){
    if(event.key==='Escape'){event.preventDefault();closeHardwareWizard();return}
    if(event.key!=='Tab')return;
    var items=Array.prototype.filter.call(q('#modal').querySelectorAll('button,input,select,[tabindex="0"]'),function(el){return !el.disabled&&el.getClientRects().length}),first=items[0],last=items[items.length-1];
    if(event.shiftKey&&document.activeElement===first){event.preventDefault();last.focus()}
    else if(!event.shiftKey&&document.activeElement===last){event.preventDefault();first.focus()}
  };
  var first=form&&form.querySelector('input,button');if(first&&first.focus)first.focus();
}
function invalidatePreviewConnection(device){
  if(!PREVIEW||!device)return;
  [mock,state].forEach(function(model){if(!model)return;
    if(device.type==='Inverter')model.inverter_readings=(model.inverter_readings||[]).filter(function(v){return v.id!==device.id}); // Discard only the previous peer's samples.
    else if(device.type==='JBD'){var pack=jbdReadingsFor(device,model);if(pack){pack.fresh=pack.connected=pack.cells_fresh=pack.control_ready=pack.hardware_id_live=false;}}
    else if(device.type==='PZEM-017'){(model.pzem_dc||[]).forEach(function(reading){if(reading.id===device.id){reading.fresh=false;reading.connected=false;}});if(device.role==='Camper DC loads'&&model.dc_load_meter)model.dc_load_meter.fresh=false;}
    else if(device.type==='PZEM-016'){(model.pzem_ac||[]).forEach(function(reading){if(reading.id===device.id){reading.fresh=false;reading.connected=false;reading.response_failures=(Number(reading.response_failures)||0)+1;}});if(model.ac_flow)model.ac_flow.ac_meter=null;}
    else if(environmentType(device.type)){(model.environment_sensors||[]).forEach(function(reading){if(reading.id===device.id){reading.fresh=false;reading.connected=false;reading.temperature_c=null;reading.humidity_pct=null;}});if(model.thermostat){['cabinet','cabin'].forEach(function(role){if(model.thermostat[role]&&model.thermostat[role].id===device.id)model.thermostat[role].fresh=false;});}} // Retire the edited sensor without creating thermostat demand.
    else if(device.type==='SmartShunt'){ // Clear only the instrument edited in the local simulation.
      if(shuntIsDedicated(device.role)){var key=shuntCircuit(device.role)==='Inverter DC'?'inverter_load_meter':'dc_load_meter';if(model[key]){model[key].fresh=false;model[key].enabled=false;}} // Reset the owning shared meter.
      else model.device_meters=(model.device_meters||[]).filter(function(reading){return reading.id!==device.id}); // Leave other independent instruments untouched.
    } // Retire this instrument's old measurements.
    else (model.controllers||[]).forEach(function(c){if(c.id===device.id){c.fresh=false;c.control_online=false;c.health='offline';}});
  });
}
async function saveHardwareWizard(event){
  event.preventDefault();var form=event.currentTarget||hardwareWizardForm();wizardRead(form);var w=hardwareWizard;if(!w||!form)return;
  if(!w.name.trim())w.name=hardwareName(w.type,settings.modular_devices||[]); // The display name is optional.
  var address=w.address.trim();
  if(proStarEthernet(w.type,w.transport)){
    if(!/^[0-9]{1,5}$/.test(w.tcp_port)||Number(w.tcp_port)<1||Number(w.tcp_port)>65535){
      var portError=form.querySelector('#wizardError');if(portError)portError.textContent='Enter a TCP port from 1 to 65535.';return;
    }
    if(Number(w.tcp_port)!==502)address+=':'+Number(w.tcp_port);
  }
  if(localEquipmentType(w.type)){address='board';w.serial=[Number(w.input)||0,Number(w.output)||0,w.input_low?1:0,w.output_high?1:0].join(',');}
  if(w.type==='Inverter'&&w.inverter_model==='puh')address='puh:'+String(w.puh_address||'').trim().toUpperCase(); // Keep the remote wiring separate from the Bluetooth address.
  var originalIdentity=w.id?(settings.modular_devices||[]).find(function(d){return d.id===w.id}):null; // Compare replacement identity only against the same saved record.
  var originalAddress=wizardIdentityValue(originalIdentity&&originalIdentity.address),submittedAddress=wizardIdentityValue(address),originalTransport=wizardIdentityValue(originalIdentity&&(originalIdentity.connection||originalIdentity.transport)),submittedTransport=wizardIdentityValue(w.transport); // Normalize the exact saved MAC or cable identity and transport before deciding replacement.
  var sameIdentity=!!(originalIdentity&&originalAddress===submittedAddress&&originalTransport===submittedTransport),identityChanged=!!(originalIdentity&&!sameIdentity); // Returning to the original address and transport restores the saved-credential path.
  var originalKeySaved=wizardPrivateSaved(originalIdentity,'key'),originalPinSaved=wizardPrivateSaved(originalIdentity,'pairing_pin'),originalSerial=String(originalIdentity&&originalIdentity.serial||'').trim(); // Retain only private markers and the public SmartSolar serial for replacement checks.
  if(identityChanged&&w.type==='JBD'&&originalIdentity){var oldHardware=String(originalIdentity.jbd_hardware_id||''),oldSoftware=String(originalIdentity.jbd_software_version==null?'':originalIdentity.jbd_software_version);if(String(w.jbd_hardware_id||'').trim()===oldHardware&&String(w.jbd_software_version||'').trim()===oldSoftware){w.jbd_hardware_id='';w.jbd_software_version='';}} // Never carry saved public identity metadata onto replacement hardware.
  var error=!w.role.trim()?'Select an assignment.':validateHardwareRecord(w.type,w.transport,address,(w.key||'').trim(),(w.pairing_pin||'').trim(),w.serial.trim(),!!w.id,w.pairing_pin_set); // The transport and typed assignment determine validity.
  if(!error&&identityChanged&&(w.type==='SmartSolar30'||w.type==='SmartShunt')&&w.transport==='Bluetooth LE'&&!w.key.trim()&&originalKeySaved)error='Enter the new Bluetooth key for this replacement device, or keep the existing address.'; // Do not attach an old key to new hardware even when the edit marker is still set.
  if(!error&&identityChanged&&w.type==='SmartSolar30'&&w.transport==='Bluetooth LE'&&!w.pairing_pin.trim()&&originalPinSaved)error='Enter the new Bluetooth pairing PIN for this replacement device, or keep the existing address.'; // Do not reuse an old PIN across replacement hardware.
  if(!error&&identityChanged&&w.type==='SmartSolar30'&&originalSerial&&w.serial.trim()===originalSerial)error='Enter the new SmartSolar controller serial for this replacement device, or keep the existing address.'; // A replacement controller needs its own public serial, including a Bluetooth-to-USB change.
  if(!error&&w.type==='SmartShunt'&&w.shunt_rating_a!==''&&w.shunt_rating_a!=null&&(!Number.isFinite(Number(w.shunt_rating_a))||Number(w.shunt_rating_a)<=0||Number(w.shunt_rating_a)>100000))error='Enter the rating in amps or leave it blank.'; // Disallow invalid ratings before submitting the record.
  if(!error&&w.type==='JBD'&&!!String(w.jbd_hardware_id||'').trim()!==!!String(w.jbd_software_version||'').trim())error='Enter both JBD identity fields or leave both blank.'; // Keep public hardware identity as an atomic pair.
  if(!error&&w.type==='JBD'&&String(w.jbd_hardware_id||'').trim().length>31)error='Use a JBD hardware ID of 31 characters or fewer.'; // Match the retained record limit.
  if(!error&&w.type==='JBD'&&String(w.jbd_software_version||'').trim()&&(!Number.isInteger(Number(w.jbd_software_version))||Number(w.jbd_software_version)<1||Number(w.jbd_software_version)>255))error='Enter a JBD software version from 1 to 255.'; // Keep the protocol byte in range.
  if(!error&&w.type==='SmartShunt'&&w.id&&w.enabled&&!w.address.trim())error='Add the Bluetooth address and Instant Readout key before enabling this device.';
  if(!error&&(morningstarUsbType(w.type)||rs485MeasurementType(w.type))&&(!Number.isInteger(Number(w.modbus_unit_id))||Number(w.modbus_unit_id)<1||Number(w.modbus_unit_id)>247))error='Choose a Modbus address from 1 to 247.';
  if(!error&&environmentType(w.type)&&w.role!=='Cabinet'&&w.role!=='Cabin')error='Choose Cabinet fan or Furnace for this sensor.'; // Match the backend role allow-list.
  if(!error&&(unescape(encodeURIComponent(w.name)).length>47||unescape(encodeURIComponent(w.role)).length>31))error='Use a shorter name or purpose.';
  if(error){var wizardError=form.querySelector('#wizardError');if(wizardError)wizardError.textContent=error;return}
  var button=form.querySelector('button[type=submit]');if(button&&!event.preflight){button.disabled=true;button.textContent='Saving...'} // Validate the whole device page before starting any write.
  try{
    var body=w.id?{id:w.id,name:w.name,role:w.role,icon:w.icon,enabled:w.enabled,transport:w.transport,address:w.address.trim(),key:(w.key||'').trim(),pairing_pin:(w.pairing_pin||'').trim(),serial:w.serial.trim()}:{family:localEquipmentType(w.type)?'Local equipment':w.type==='SmartSolar30'?'Victron SmartSolar':w.type==='JBD'?'JBD':w.type==='SmartShunt'?'Victron SmartShunt':w.type==='PZEM-016'?'PZEM AC meter':w.type==='PZEM-017'?'PZEM DC meter':environmentType(w.type)?w.type+' environment sensor':'Morningstar',name:w.type,display_name:w.name,role:w.role,icon:w.icon,transport:w.transport,address:w.address.trim(),key:(w.key||'').trim(),pairing_pin:(w.pairing_pin||'').trim(),serial:w.serial.trim()};
    body.address=address;
    if(w.type==='JBD'){body.jbd_hardware_id=String(w.jbd_hardware_id||'').trim();body.jbd_software_version=String(w.jbd_software_version||'').trim()?Number(w.jbd_software_version):0;} // Submit the optional JBD identity pair without exposing or inventing it.
    if(morningstarUsbType(w.type)||rs485MeasurementType(w.type))body.modbus_unit_id=Number(w.modbus_unit_id);
    if(w.type==='SmartShunt'){ // Submit the measurement settings in the same transaction as the Bluetooth identity.
      body.shunt_rating_a=Number(w.shunt_rating_a||0);body.shunt_orientation=w.shunt_orientation||'normal'; // A blank field clears an unknown or old rating.
      var original=(settings.modular_devices||[]).find(function(d){return d.id===w.id}); // Preserve an unchanged legacy wire identifier.
      if(original&&shuntCircuit(original.role)===shuntCircuit(w.role))body.role=original.role; // A name change alone cannot reassign the meter.
    } // No other device family inherits these fields.
    var registered=settings.modular_devices||[];
    var radio=inverterRadioAddress({type:w.type,address:address,transport:w.transport}); // A PUH can share the radio but never another device's address.
    if(radio&&w.enabled!==false&&registered.some(function(d){return d.id!==w.id&&d.enabled!==false&&inverterRadioAddress(d)===radio}))throw Error('That Bluetooth address is already in use.'); // Match firmware validation on both save paths.
    if(w.enabled!==false&&rs485MeasurementType(w.type)&&registered.some(function(d){return d.id!==w.id&&d.enabled!==false&&rs485MeasurementType(d.type)&&Number(d.modbus_unit_id)===Number(w.modbus_unit_id)}))throw Error('That RS485 Modbus address is already configured.');
    if(w.enabled!==false&&environmentType(w.type)&&registered.some(function(d){return d.id!==w.id&&d.enabled!==false&&environmentType(d.type)&&d.role===w.role}))throw Error(temperatureName(w.role)+' already has a sensor.'); // Identify the occupied location before writing anything.
    if(w.enabled!==false&&w.role==='Camper DC loads'&&registered.some(function(d){return d.id!==w.id&&d.enabled!==false&&(d.type==='SmartShunt'||d.type==='PZEM-017')&&d.role===w.role}))throw Error('Another meter already measures Camper DC loads.');
    if(w.enabled!==false&&w.type==='SmartShunt'&&shuntCircuit(w.role)==='Inverter DC'&&registered.some(function(d){return d.id!==w.id&&d.enabled!==false&&d.type==='SmartShunt'&&shuntCircuit(d.role)==='Inverter DC'}))throw Error('Another meter already measures Inverter DC input.'); // Check both legacy and current assignments before saving settings.
    if(originalIdentity&&localEquipmentType(w.type)&&String(originalIdentity.serial||'').split(',').length===2&&w.serial===originalIdentity.serial+',1,1')body.serial=originalIdentity.serial; // Retain legacy two-field ownership on a name-only edit.
    if(event.preflight)return true; // The same complete payload checks apply before equipment and setting writes.
    if(PREVIEW){var records=settings.modular_devices||(settings.modular_devices=[]);if(localEquipmentType(w.type)){var conflict=localAssignmentError(w,records);if(conflict)throw Error(conflict);if(w.type==='Generator'&&!w.id&&records.some(function(d){return d.type==='Generator'}))throw Error('Edit the configured generator.');}if(w.type==='SmartShunt'&&w.enabled!==false&&shuntIsDedicated(w.role)&&records.some(function(d){return d.type==='SmartShunt'&&d.id!==w.id&&d.enabled!==false&&shuntCircuit(d.role)===shuntCircuit(w.role)}))throw Error('Another shunt already measures this circuit. Change its assignment first.');if(w.id){var prior=records.find(function(d){return d.id===w.id});if(prior.role!==body.role||w.type==='SmartShunt'&&(prior.shunt_orientation||'normal')!==body.shunt_orientation||prior.address!==address||prior.connection!==w.transport||Number(prior.modbus_unit_id||1)!==Number(w.modbus_unit_id)||w.key){invalidatePreviewConnection(prior);invalidatePreviewConnection(w);}Object.assign(prior,body,{connection:w.transport,key_set:!!body.key||sameIdentity&&originalKeySaved,pairing_pin_set:!!body.pairing_pin||sameIdentity&&originalPinSaved});delete prior.key;delete prior.pairing_pin;}else{var id=localEquipmentType(w.type)?(w.type==='AC Charger'?'ac_charger':w.type.toLowerCase()):w.type==='JBD'?'jbd':w.type==='SmartShunt'?(!shuntIsDedicated(w.role)?'SmartShunt':shuntCircuit(w.role)==='Inverter DC'?'inverter_load_meter':'dc_load_meter'):w.type,n=2;if(w.type==='JBD'&&records.some(function(d){return d.type==='JBD'&&String(d.address).toLowerCase()===address.toLowerCase()}))throw Error('This battery is already configured. Edit its device instead.');var baseId=id;while(records.some(function(d){return d.id===id}))id=baseId+'-'+n++;records.push({id:id,type:w.type,jbd_hardware_id:body.jbd_hardware_id,jbd_software_version:body.jbd_software_version,key_set:!!body.key,pairing_pin_set:!!body.pairing_pin,system_role:localEquipmentType(w.type)&&id===baseId,name:w.name,role:w.role,icon:w.icon,connection:w.transport,transport:w.transport,address:address,serial:w.serial,shunt_rating_a:body.shunt_rating_a,shunt_orientation:body.shunt_orientation,modbus_unit_id:(morningstarUsbType(w.type)||rs485MeasurementType(w.type))?Number(w.modbus_unit_id):undefined,enabled:!(w.type==='SmartShunt'&&!w.address.trim()&&!(w.key||'').trim()),fresh:false,health:'offline'})}}
    else await writeDeviceRecord('/api/v1/devices',w.id?'PUT':'POST',body); // Send once and keep the inventory tied to this response.
    if(hardwareWizard!==w)return; // A late response must never affect a new editor.
    if(event.devicePage)return true; // The page handles confirmation and restores the same reading after all changes.
    if(w.thermostat){hardwareWizard=null;openThermostat(detailOpener);notify(w.id?'Sensor updated':'Sensor added');return} // Return directly to the working thermometer.
    if(w.inline)closeDeviceDetail();else closeHardwareWizard(); // Restore the original page after confirmed readback.
    render();var opener=q(w.id?'[data-equipment-detail="'+w.id+'"]':'#addHardware');if(opener&&opener.focus)opener.focus({preventScroll:true});notify(w.id?'Device updated':'Device added'); // Return focus to the saved record.
  }catch(error){var failure=form.querySelector('#wizardError');if(hardwareWizard!==w||!failure)return;failure.textContent=wiringMessage(error.message||'Could not save this device.');if(button){button.disabled=false;button.textContent=w.id?'Save changes':'Add device'}}
}

