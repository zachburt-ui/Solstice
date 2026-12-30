function normalizePreviewSettings(){
  if(!PREVIEW||!settings)return;
  Object.assign(settings,{mode:'active',inverter_do:1,ats_transfer_assist_do:2,ac_charger_do:3,camper_dc_do:4,fan_do:5,renogy_do:6,generator_do:7,spare_do:8,ro1_name:'',ro2_name:'',ro3_name:'',ro4_name:'',ro5_name:'',ro6_name:'',ro7_name:'',ro8_name:'',source_a_di:1,source_b_di:2,ats_output_feedback:true,camper_ac_di:3,camper_ac_active_low:true,ats_position_a_di:4,ats_position_b_di:5,vehicle_power_di:6,generator_feedback_di:7,spare_di1:0,spare_di2:0,source_a_active_low:true,source_b_active_low:true,ats_position_a_active_low:true,ats_position_b_active_low:true,vehicle_power_active_low:true,generator_feedback_active_low:true,ats_transfer_assist_active_high:true,ac_charger_active_high:true,camper_dc_active_high:true,fan_active_high:true,generator_active_high:true,ats_natural_grace_ms:1000,ats_transfer_timeout_ms:5000,critical_load_shed_soc_pct:5,critical_load_restore_soc_pct:15,generator_installed:true,generator_feedback_enabled:true});
  var records=settings.modular_devices||[];
  var ac=records.find(function(device){return device.type==='AC Charger'||device.id==='ac_charger'});if(ac)Object.assign(ac,{id:'ac_charger',type:'AC Charger',display_order:4,role:'AC battery charging',serial:'8000003'});
  var renogy=records.find(function(device){return device.type==='Renogy'});if(renogy)Object.assign(renogy,{display_order:5,serial:'8000001'});
  var inverter=records.find(function(device){return device.type==='Inverter'});if(inverter)Object.assign(inverter,{name:'Inverter',serial:'8000002'});
  var generator=records.find(function(device){return device.type==='Generator'});if(generator)generator.serial='8000004';
  if(!records.some(function(device){return device.type==='PZEM-016'}))records.push({id:'pzem_ac',type:'PZEM-016',name:'AC power monitor',role:'AC power monitoring',icon:'loads',connection:'RS485',transport:'RS485',address:'board-rs485',serial:'',modbus_unit_id:1,enabled:true});
  records=records.filter(function(d){return !(d.id==='inverter_load_meter'&&d.type==='SmartShunt')});
  var inverterShunt=records.find(function(d){return d.type==='SmartShunt'&&d.role==='Camper DC loads'});
  if(inverterShunt){inverterShunt.name='Inverter DC Input';inverterShunt.role='Inverter AC loads'}
  if(!records.some(function(d){return d.type==='PZEM-017'}))records.push({id:'PZEM-017',type:'PZEM-017',name:'Camper DC Loads',role:'Camper DC loads',icon:'loads',connection:'RS485',transport:'RS485',address:'board-rs485',modbus_unit_id:2,enabled:true});
  settings.modular_devices=records;
  mock.pzem_dc=[{id:'PZEM-017',name:'Camper DC Loads',unit_id:2,fresh:true,connected:true,voltage_v:13.48,current_a:18.3,power_w:246.7,energy_wh:770,alarm:false,response_failures:0}];
  mock.energy_counters.heater_wh=432.8;
  if(mock.daily_energy&&Array.isArray(mock.daily_energy.boundaries)&&!mock.daily_energy.boundaries.some(function(r){return r.controller==='_heater'})){var heaterDay=mock.daily_energy.boundaries[0]||{};mock.daily_energy.boundaries.push(Object.assign({},heaterDay,{controller:'_heater',energy_wh:86.4,yield_kwh:.0864,basis:'heater_runtime_estimate',quality:'estimated'}))}
  var io=mock.local_io||(mock.local_io={});Object.assign(io,{inverter_do:1,ats_transfer_assist_do:2,ac_charger_do:3,camper_dc_do:4,fan_do:5,renogy_do:6,generator_do:7,spare_do:8,ro1_name:'',ro2_name:'',ro3_name:'',ro4_name:'',ro5_name:'',ro6_name:'',ro7_name:'',ro8_name:'',source_a_di:1,source_a_known:true,source_a_present:false,source_b_di:2,source_b_known:true,source_b_present:true,ats_output_feedback:true,camper_ac_di:3,camper_ac_known:true,camper_ac_present:true,ats_position_a_di:4,ats_position_a_known:true,ats_position_a:false,ats_position_b_di:5,ats_position_b_known:true,ats_position_b:true,vehicle_power_di:6,vehicle_power_known:true,vehicle_power_available:false,generator_feedback_di:7,generator_feedback_known:true,generator_running:false});
  io.inputs=Array.from({length:8},function(_,i){return{channel:i+1,raw_high:i===1||i===2,debounced_known:i<7,debounced_high:i===1||i===2}});io.outputs=Array.from({length:8},function(_,i){return{channel:i+1,mode:'auto',requested_high:false,latch_known:true,latch_high:i===3||i===4,pin_known:true,pin_high:i===3||i===4}});
  mock.ats={requested:'auto',effective:'b',confirmed:'b',position:'unknown',feedback_basis:'output_voltage',contact_a:false,contact_b:true,phase:'confirmed',fault:false,reason:'Source B and camper AC confirmed',transfer_assist_active:false,output_ac_valid:true,output_voltage_v:120.1};
  mock.ac_flow={source_a_available:false,source_b_available:true,ats_position:'unknown',supplying_source:'b',feedback_basis:'output_voltage',ats_phase:'confirmed',ats_fault:false,transfer_assist_active:false,ats_output_ac_valid:true,vehicle_power_available:false,renogy_enable_known:true,renogy_enabled:false,ac_charger_enable_known:true,ac_charger_enabled:false,generator_running:false,camper_dc_master_known:true,camper_dc_master_enabled:true,camper_dc_load_fresh:true,camper_dc_load_w:246.7,inverter_load_fresh:true,inverter_load_w:161.76,ac_meter:mock.pzem_ac&&mock.pzem_ac[0]||null};
}
var loadSettingsBeforePreviewNormalization=loadSettings;
loadSettings=async function(){await loadSettingsBeforePreviewNormalization();normalizePreviewSettings()};

var previewBankCurves=new Map(); // Keep simulation edits isolated by chemistry, just like a restored configuration.
function previewBankProfileChange(saved,body){ // Emulate the same selected-curve readback without device traffic.
  if(!body.battery_chemistry||body.battery_chemistry===saved.battery_chemistry)return; // Editing one field cannot switch chemistry.
  var old={},next=previewBankCurves.get(body.battery_chemistry)||{}; // Use a blank curve for a new type.
  bankProfileKeys.forEach(function(key){var id='bank_profile_'+key;old[id]=Number(saved[id])||0;saved[id]=Number(next[id])||0}); // Preserve inactive values in this session.
  previewBankCurves.set(saved.battery_chemistry,old);saved.bank_profile_kind=body.battery_chemistry; // Expose the selected chemistry at readback.
} // End simulated battery profiles.
