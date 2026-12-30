function obsEventSource(id){var key=String(id||'System'),device=configuredDevice(key);return device&&device.name||({jbd:'Battery BMS',heater:'Battery heater',battery:'Battery',charging:'Charging',system:'Solstice controller',storage:'History storage',solar:'Solar charging',renogy:'DC-DC charger'})[key.toLowerCase()]||key.replace(/_/g,' ')}
function obsEventMessage(message){var text=String(message||'Event');return text.replace(/^JBD\s+/i,'Battery BMS ').replace(/\bSOC\b/g,'state of charge').replace(/\bFETs?\b/g,function(v){return v==='FETs'?'battery switches':'battery switch'}).replace(/\bBLE\b/g,'Bluetooth').replace(/\bNVS\b/g,'settings memory')}
var batteryInsightSummary=null;
function batteryDailyInsights(){ // Derive bucket labels from the same selection as the request.
 var c=bankChartCache(),daily=page==='history'&&historyTab==='daily',count=daily?conceptPeriodDays().n:7; // The Battery page keeps its spread comparison.
 var days=pageSevenDays(count),dayKey=days[0].key+'|'+count,summary=batteryInsightSummary; // A different period cannot reuse old labels.
 if(c.rangeStart&&c.rangeStart!==days[0].epoch)return {levels:[],health:[],known:[],pending:true}; // Hide the old range even during the first repaint. // Cache the same daily representatives for both pages.
 if(!summary||summary.rows!==c.rows||summary.dayKey!==dayKey){
  var buckets=new Map();days.forEach(function(d){buckets.set(d.key,{label:d.label,soc:null,epoch:-1,spread:null})});
  c.rows.forEach(function(p){if(!validBatteryPageRow(p))return;var bucket=buckets.get(conceptDateKey(p.epoch,-360));if(!bucket)return;var n=Number(p.value);if(p.metric==='soc'&&Number(p.epoch)>=bucket.epoch){bucket.soc=n;bucket.epoch=Number(p.epoch)}else if(p.metric==='cell_delta'){bucket.spread=bucket.spread===null?n:Math.max(bucket.spread,n)}});
  var levels=Array.from(buckets.values(),function(d){return {label:d.label,value:d.soc}}),health=Array.from(buckets.values(),function(d){return {label:d.label,value:d.spread}});
  summary=batteryInsightSummary={rows:c.rows,dayKey:dayKey,levels:levels,health:health,known:levels.filter(function(p){return historyFinite(p.value)})};
 }
 return summary; // Use one daily representation for both destinations.
}
function batteryLevelPanel(id){ // Explain missing dates without presenting them as zero.
 if(!batteryLevelOption())return ''; // A voltage-only battery does not report percentage.
 var c=bankChartCache(),summary=batteryDailyInsights(),known=summary.known,n=summary.levels.length; // Count only actual daily measurements.
 var metric=known.length?number(known[known.length-1].value,0,'%'):''; // The latest recorded percentage can be zero.
 var period=page==='history'&&historyTab==='daily'?conceptPeriodLabel():'last 7 days'; // Keep the title and selector in agreement.
 var subtitle=period.charAt(0).toUpperCase()+period.slice(1)+' · last reading each day'; // Describe the statistic being drawn.
 var content=summary.pending?'<div class="concept-empty" role="status">Loading recorded history…</div>':insightGraph(id,summary.levels,'%','line',{},100)||pageChartEmpty(c); // Never display another range while waiting.
 var note=c.busy&&c.coveredStart?'Loading earlier days · showing from '+historyDate(c.coveredStart,-360,true):known.length&&known.length<n&&!c.error?'Readings on '+known.length+' of '+n+' days':''; // Distinguish incomplete work from missing data.
 var footer=known.length&&c.error?'<div class="concept-foot">Incomplete history · '+pageChartEmpty(c)+'</div>':note?'<p class="concept-foot">'+escapeHtml(note)+'</p>':''; // Keep failed pages retryable.
 return chartPanel('Battery level',subtitle,(id==='battery-level'?chartPauseMarkup():'')+content,metric,footer); // Reuse the standard graph container.
}
function batteryInsights(){var c=pageCharts.battery,days=pageSevenDays(),summary=batteryDailyInsights(),health=summary.health,b=jbdReadingsFor(configuredBatteryDestination())||{},fresh=b.fresh===true;
  // Current status belongs with the gauge while these charts show the recent record.
  // Align the two seven-day charts with the summary above and detailed readings below.
 var graphs=batteryLevelPanel('battery-level')+chartPanel('Cell voltage spread','Largest difference between cells each day',insightGraph('battery-spread',health,'mV','line')||pageChartEmpty(c),fresh&&historyFinite(b.cell_delta_mv)?number(b.cell_delta_mv,0,' mV')+' <small>now</small>':'',health.some(function(p){return historyFinite(p.value)})&&c.error?'<div class="concept-foot">Last loaded readings</div>':'');
 var events=c.events.filter(function(e){return Number(e.epoch)>=days[0].epoch}).slice(0,3);return '<div class="battery-insights sheet">'+graphs+chartPanel('Battery events','Recent recorded activity','<div class="concept-event-grid">'+(events.length?events.map(function(e){return '<div class="insight-event"><b>'+escapeHtml(obsEventSource(e.source))+'</b><small>'+escapeHtml(obsEventMessage(e.message))+'</small><small>'+escapeHtml(historyDate(e.epoch,-360,true)+' · '+historyTime(e.epoch))+'</small></div>'}).join(''):'<p class="concept-foot">'+(c.busy||!c.at?'Loading events…':'No matching recent events')+'</p>')+'</div>')+'</div>';
}
function solarInsights(){ // Keep weekly solar independent of previous History visits.
 loadChargeHolds(); // Share the same evidence and marker as Energy.
 var c=pageCharts.controllers,days=pageSevenDays(),ids=installedSolarControllers().map(function(d){return d.id}),colors={};ids.forEach(function(id){colors[id]=deviceFlowColour(id,'solar')});var unique=dailyUniqueRows(c.daily),daily=days.map(function(d){var parts={},seen=0;ids.forEach(function(id){var r=unique.find(function(r){return r.controller===id&&conceptDateKey(r.epoch,r.utc_offset_minutes)===d.key});if(r&&historyFinite(r.yield_kwh)&&Number(r.yield_kwh)>=0){parts[id]=Number(r.yield_kwh);seen++}});return {epoch:d.epoch,label:d.label,parts:parts,value:seen?Object.values(parts).reduce(function(a,b){return a+b},0):null}}),total=daily.filter(function(p){return historyFinite(p.value)}).reduce(function(a,p){return a+p.value},0),known=daily.filter(function(p){return historyFinite(p.value)}).length;
 var today=historyDayStart(Date.now()/1000),buckets=Array.from({length:12},function(_,i){return {hold:recordedHoldReason({epoch:today+i*7200,duration:7200}),label:String(i*2).padStart(2,'0')+':00',parts:{},value:null}});
 // Use positive increments of the logged daily-yield counter, never an assumed power integral. Skip counter resets and long sample gaps.
 ids.forEach(function(id){var reduced=c.rows.filter(function(p){return p.device===id&&p.yieldIncrement});if(reduced.length){reduced.forEach(function(p){var bi=Math.floor((p.bucketStart-today)/7200);if(bi<0||bi>=buckets.length)return;var q=buckets[bi];q.parts[id]=(q.parts[id]||0)+p.value;q.value=Object.values(q.parts).reduce(function(n,v){return n+v},0)});return}var rows=c.rows.filter(function(p){return p.device===id&&p.metric==='yield'&&Number(p.epoch)>=today}).sort(function(a,b){return a.epoch-b.epoch});for(var i=1;i<rows.length;i++){var a=rows[i-1],b=rows[i],delta=Number(b.value)-Number(a.value),dt=Number(b.epoch)-Number(a.epoch);if(!historyPointValid(a)||!historyPointValid(b)||a.value<0||b.value<0||delta<0||dt<=0||dt>7200)continue;var bi=Math.min(11,Math.floor((Number(b.epoch)-today)/7200));if(bi<0)continue;var q=buckets[bi];q.parts[id]=(q.parts[id]||0)+delta;q.value=Object.values(q.parts).reduce(function(n,v){return n+v},0)}});
 var hourly=insightGraph('solar-today',buckets,'kWh','bars',colors),held=daily.map(function(p){var day={epoch:p.epoch};p.hold=recordedHoldReason(day);return {days:[day]}}),weekly=insightGraph('solar-week',daily,'kWh','line')+chargeHoldCaption(held); // Retain every measured kWh alongside dated pauses.
 return '<div class="solar-insights">'+chartPanel('Daily solar production','By charger · two-hour intervals',chartPauseMarkup()+(hourly||pageChartEmpty(c)),'',solsticeDeviceKey())+chartPanel('Weekly production','Last 7 days · installed chargers',weekly||pageChartEmpty(c),known?number(total,2,' kWh'):'',known&&known<7?'<p class="concept-foot">'+known+' of 7 days recorded</p>':'')+'</div>';
}

function batteryChargeCompletionText(reading,target){ // Report only the SOC target supported by the installed measurement source.
 if(!reading||!reading.fresh||!historyFinite(reading.soc_pct)||!historyFinite(target))return 'Unavailable'; // Do not infer progress from expired or absent battery data.
 return Number(reading.soc_pct)>=Number(target)?'Target reached':'Below target'; // Target attainment does not prove a complete charge.
} // End charge target status.

function batteryInlineSettings(){ // Place the same validated policy fields directly below the bank readings.
 if(!settings||!PREVIEW&&(!savedSettingsReady||settingsLoadError))return '<p role="status">Battery settings unavailable.</p>'; // Never render editable fallback values before the saved document is ready.
 function group(key,title){ // One form owns each related set of values.
  var fields=equipmentPolicyFields(key,settings);if(!fields)return ''; // Only show applicable policies for installed equipment.
  return '<form class="equipment-settings-form" data-battery-inline data-equipment-panel="'+key+'" novalidate><section data-settings-panel="'+key+'"><h3>'+title+'</h3><div class="settings-fields">'+fields+'</div><p role="status" data-equipment-notice></p></section></form>'; // Keep feedback within the edited area and avoid shortcut buttons.
 } // Finish the same group for a shunt or BMS.
 return '<div class="sheet battery-inline-settings device-page">'+group('battery','Battery setup')+group('charging','Charging limits')+group('heater','Battery heater')+'</div>'; // Use the same form and switch components as each equipment page.
} // Close the inline setup group.

function batteryView(){ // Lead with one complete pack summary before the supporting panels.
  var bank=typeof batteryBankReadings==='function'?batteryBankReadings():null,device=bank&&bank.id?configuredDevice(bank.id):configuredBatteryDestination(),b=jbdReadingsFor(device)||{},summary=bank||b,cells=b.cells_mv||[],temps=b.temperatures_c||[]; // Resolve the selected bank identity before deciding whether BMS-only details belong on this page.
  var isJbd=!!(device&&device.type==='JBD'); // A bank shunt has no individual cell probes.
  if(!isJbd){cells=[];temps=[]} // Never present unowned BMS data on a stand-alone meter.
  var showLevel=!summary.voltage_only&&(isJbd&&summary.id===device.id||historyFinite(summary.soc_pct)); // Voltage-only and unmeasured meters have no SOC gauge.
  var gauge=showLevel?'<div class="battery-hero-gauge">'+reserveGauge(false,false,true,true)+'</div>':''; // The rest of the pack card can still show useful voltage.
  var bankPanels=circuitPanels('battery',null,true); // A meter-only bank has measurements but no BMS controls.
  if(!device&&!bank&&bankPanels)return sectionTitle("","Battery","")+'<div class="battery-panels"><div class="sheet battery-readings">'+bankPanels+'</div>'+batteryInlineSettings()+'</div>'; // Display no fictional cells, charge percentage or switch state.
  if(!device&&!bank)return sectionTitle("","Battery","")+card("Add a battery","Use Settings to add a supported battery.")+batteryInlineSettings(); // Keep the empty registry state actionable.
  if(!device&&bank)device={id:bank.id,name:bank.name,type:'SmartShunt'}; // Keep the page safe if the shared selector arrives one frame after its readings.
  var cellsFresh=b.cells_fresh===true&&b.fresh===true; // Require explicit fresh cell evidence before showing cell values as current.
  var validCells=cellsFresh?cells.filter(function(v){return historyFinite(v)&&Number(v)>0}).map(Number):[]; // Reject stale or incomplete cells before calculating extremes.
  var low=validCells.length?Math.min.apply(null,validCells):null,high=validCells.length?Math.max.apply(null,validCells):null; // Compute cell highlighting from fresh values only.
  var protection=isJbd&&b.fresh&&historyFinite(b.protection_flags)?(Number(b.protection_flags)?"Active":"Clear"):"Unavailable"; // Keep protection feedback limited to a fresh JBD snapshot.
  var power=summary.fresh&&historyFinite(summary.power_w)?flowWattsText(summary.power_w):"Unavailable"; // Show selected-bank power without deriving a replacement value.
  var cellMarkup=cells.map(function(v,i){ // Render measured voltage and its position relative to the other fresh cells.
    var known=cellsFresh&&historyFinite(v)&&Number(v)>0,value=Number(v),edge=known&&high!==low?(value===low?'Low':value===high?'High':''):'';
    var level=known?Math.max(0,Math.min(100,(value-2500)/15)):0; // Display scale only: 2500–4000 mV; this is not state of charge or a protection threshold.
    return '<div class="obs-cell '+(edge==='Low'?'min':edge==='High'?'max':'')+'" data-cell="'+i+'"><div class="cell-label"><span>Cell '+(i+1)+'</span>'+(edge?'<span class="cell-edge">'+edge+'</span>':'')+'</div><b>'+(known?number(value/1000,3,''):'—')+(known?'<small> V</small>':'')+'</b><div class="cell-voltage-track" aria-hidden="true"><i style="width:'+level+'%"></i></div><span class="cell-millivolts">'+(known?number(value,0,' mV'):'Unavailable')+'</span></div>';
  }).join('');
  var temperatureRows=temps.map(function(v,i){ // Gate temperatures on the same fresh pack snapshot as the gauge.
    var known=b.fresh&&historyFinite(v); // Do not expose stale probe values as current.
    return row("Probe "+(i+1),known?number(v,1," \u00B0C"):"Unavailable"); // Use the proper degree sign and a plain unavailable state.
  }).join('');
  var guard=state&&state.charge_voltage&&state.charge_voltage.backstop; // Keep the BMS protection flags separate from the Solstice backstop.
  if(!isJbd)guard=null;else if(device.id!=='jbd')guard={holding:b.charge_protection_latched===true}; // A bank meter cannot claim JBD protection or charge-switch feedback.
  var safeguard=guard&&guard.holding?(!b.fresh?'Overvoltage protection · checking battery':b.charge_fet===false?(guard.charge_wait||'Charging paused after high voltage'):guard.pending?'Overvoltage protection · checking charge switch':'High voltage · stop unconfirmed'):''; // Only a fresh open switch confirms isolation.
  var condition=safeguard?'alert':protection==="Clear"?"clear":protection==="Active"?"alert":"unknown"; // Give the measured protection state a distinct shape and text.
   var hero='<section class="sheet battery-hero" aria-labelledby="battery-hero-title"><header><h2 id="battery-hero-title">'+escapeHtml(device.name&&device.name.toLowerCase()!=='battery'?device.name:'Pack status')+'</h2><span class="pack-condition '+condition+'">'+(safeguard||(protection==='Clear'?'BMS protections clear':protection==='Active'?'BMS protection active':'BMS protection unavailable'))+'</span></header>'+gauge+'<div class="battery-pack-power"><span>'+escapeHtml(summary.fresh&&historyFinite(summary.power_w)?Number(summary.power_w)>0?'Charging power':Number(summary.power_w)<0?'Discharging power':'Pack power':'Pack power')+'</span><strong>'+escapeHtml(power)+'</strong></div>'+'<div class="reserve-measures"><div><b>'+(summary.fresh&&historyFinite(summary.voltage_v)?number(summary.voltage_v,2,' V'):'—')+'</b><span>Voltage</span></div><div><b>'+(summary.fresh&&historyFinite(summary.current_a)?number(batteryCurrentMagnitude(summary),1,' A'):'—')+'</b><span>'+escapeHtml(summary.fresh&&historyFinite(summary.current_a)?batteryCurrentDirection(summary):'Current')+'</span></div>'+(summary.voltage_only||!isJbd&&!historyFinite(summary.remaining_ah)?'':'<div><b>'+(summary.fresh&&historyFinite(summary.remaining_ah)&&Number(summary.remaining_ah)>=0?number(summary.remaining_ah,1,' Ah'):'—')+'</b><span>Remaining</span></div>')+'</div></section>'; // Use measured pack values and preserve protection status.
  var editors=batteryInlineSettings(); // Keep each policy on this page in place of the shortcut strip.
  if(!isJbd)hero=hero.replace(/BMS protections clear|BMS protection active|BMS protection unavailable/,summary.fresh?'Battery monitor connected':'Battery monitor unavailable'); // Keep a bank meter from claiming BMS protection feedback.
  var profileSettings=settings||{},chemistryLabels={lifepo4:'LiFePO4',flooded:'Flooded lead-acid',agm:'AGM',gel:'Gel',custom:'Custom'},chemistry=chemistryLabels[profileSettings.battery_chemistry]||'Unavailable'; // Keep the saved chemistry readable without inventing a profile.
  var capacity=Number(profileSettings.battery_capacity_ah),capacityText=Number.isFinite(capacity)?capacity>0?number(capacity,1,' Ah'):'Unspecified':'Unavailable'; // Preserve zero as an explicit unknown rating.
  var monitorChoice=String(profileSettings.battery_monitor_id||'auto'),sourceName=device&&(device.name||device.id); // Resolve the selected source to its configured display identity.
  var sourceText=monitorChoice==='auto'?(sourceName?'Automatic · '+sourceName:'Automatic selection'):monitorChoice==='voltage_only'?(sourceName?'Voltage only · '+sourceName:'Voltage only'):(sourceName||'Unavailable'); // Never expose a stale internal ID as a friendly device name.
  var automation=state&&state.solar_automation||{},policyMode=automation.mode||profileSettings.mode,completionTarget=policyMode==='storage'?automation.soc_high_pct:automation.active_soc_target_pct; // Use the applied policy target rather than treating SOC itself as completion.
  var completionText=batteryChargeCompletionText(summary,completionTarget); // Never infer charge completion from SOC, a target, a float stage or a zero current alone.
  var storageText=policyMode==='storage'&&historyFinite(automation.soc_low_pct)&&historyFinite(automation.soc_high_pct)?number(automation.soc_low_pct,0,'%')+' – '+number(automation.soc_high_pct,0,'%'):policyMode==='active'&&historyFinite(automation.active_soc_target_pct)?'Active camping · '+number(automation.active_soc_target_pct,0,'%'):'Unavailable'; // Show the applied storage band or active target without guessing.
  var maxV=bankCeiling(profileSettings),limitText=maxV?'Maximum '+number(maxV,2,' V'):'No maximum set'; // Respect both the selected chemistry and independent installation ceiling.
  if(profileSettings.charge_voltage_enabled===true&&historyFinite(profileSettings.charge_pause_v)&&historyFinite(profileSettings.charge_resume_v))limitText+=' · pause '+number(profileSettings.charge_pause_v,2,' V')+' · resume '+number(profileSettings.charge_resume_v,2,' V'); // Add voltage stops only when the policy is enabled and complete.
  var charge=state&&state.charge_limit||{},currentInfo=''; // Display the controller's live allowance rather than calculate a second limit here.
  if(profileSettings.charge_limit_configured===true){ // Hide the current reading when the supervisor is disabled.
    var adaptive=profileSettings.charge_limit_lf230===true||profileSettings.charge_limit_profile==='custom',actual=adaptive?charge.effective_a:profileSettings.charge_limit_a; // Fixed and temperature-aware strategies share a single row.
    var ready=!stateLoadError&&charge.configured===true&&charge.feedback_fresh===true&&historyFinite(actual)&&(!adaptive||charge.adaptive===true); // Never present old readings as available current.
    var reason=adaptive&&ready&&charge.reason?charge.reason:charge.holding?'Charging paused':''; // Display the same decision as the controller.
    currentInfo=row('Charge limit now',ready?number(actual,1,' A')+(reason?' \u00b7 '+reason:''):'Waiting for readings'); // Separate the operating allowance from configured maximum.
  } // End current supervision.
  var alarmText=isJbd?(safeguard||protection==='Active'?'Active':protection==='Clear'?'None reported':'Unavailable'):'Monitor-only; BMS alarms unavailable'; // Keep branch-monitor status from claiming BMS protection evidence.
  var measured=state&&state.charge_voltage||{},progress={unset:'Set detection limits',waiting:'Waiting for readings',complete:'Full charge confirmed',taper:'Checking taper current',incomplete:'Not yet confirmed'}; // No fixed status stands in for evidence.
  var completion=summary.fresh&&!summary.voltage_only?progress[measured.completion]||'Unavailable':'Unavailable'; // Never infer a full charge from percentage alone.
  if(profileSettings.battery_chemistry!=='lifepo4'&&policyMode==='storage')storageText='Storage charging paused'; // Keep the lithium band off the other types.
  if(measured.storage_due&&policyMode==='storage')storageText='Scheduled full charge'; // Distinguish maintenance from normal storage.
  var references=['absorption','float','charged'].map(function(k){var value=measured[k+'_v'];return historyFinite(value)&&value>0?row({absorption:'Absorption',float:'Float',charged:'Full charge threshold'}[k],number(value,2,' V')):''}).join(''); // Show the actual adjusted reference when a valid temperature is available.
  if(profileSettings.bank_profile_mv_c&&!historyFinite(measured.maximum_v))references=row('Temperature adjustment','Waiting for cell temperature'); // Do not suggest a sensor where none exists.
  var bankInfo=row('Chemistry',chemistry)+row('Rated capacity',capacityText)+row('Measured by',sourceText); // Keep bank identity, source and configured capacity together.
  var targets=row('Charge target',completionText)+row('Full charge',completion); // Keep target progress with charge balance on monitored packs.
  var chargingInfo=(isJbd?'':targets)+row('Operating mode',storageText)+references; // A meter-only bank has no cell balancing section.
  var profilePanel='<section class="battery-subpanel battery-profile-panel"><h3>Charging</h3><div class="rows">'+chargingInfo+row('Voltage limits',limitText)+currentInfo+row('Alarms',alarmText)+'</div></section>'; // Use a full-width reading column within the same two-column layout as the meter.
  var reportedCycles=b.fresh===true&&historyFinite(b.cycle_count)&&Number.isInteger(Number(b.cycle_count))&&Number(b.cycle_count)>=0?String(Number(b.cycle_count)):'Unavailable'; // Display the BMS-reported lifetime counter, including a genuine zero.
  if(isJbd)hero=hero.replace('</section>','<div class="bms-cycle-count"><span>Battery charge cycles</span><strong>'+escapeHtml(reportedCycles)+'</strong></div></section>'); // Keep the lifetime counter scoped to the BMS that reports it.
  var energy=batteryDayBalance(); // Match the coverage used on Overview.
  var recorded=historyFinite(energy.charged)||historyFinite(energy.discharged); // A day without samples is not a zero reading.
  var today='<div class="battery-net"><span>Net energy today</span><strong>'+escapeHtml(recorded?batteryDayText(energy):'Unavailable')+'</strong></div>'; // Make the signed daily result visible beside the pack gauge.
  var totals=row('Charged',historyFinite(energy.charged)?number(energy.charged,0,' Wh'):'Unavailable')+row('Discharged',historyFinite(energy.discharged)?number(energy.discharged,0,' Wh'):'Unavailable'); // Show the two measured directions together.
 var dailyPack='<div class="battery-today"><h3>Today</h3>'+today+'<div class="rows">'+totals+'</div></div>'; // Place the daily balance in the same summary as live pack power.
 hero=hero.replace('</section>',dailyPack+'</section>'); // Match Solar with one full-width summary instead of several tiles.
  var spread=validCells.length>=2&&validCells.length===cells.length?number(high-low,0,' mV'):'\u2014'; // Only report spread when every live cell is present.
  var cellsPanel='<section class="battery-subpanel battery-cells"><div class="cell-heading"><h3>Cell voltages</h3><div class="cell-spread"><span>Spread</span><strong>'+spread+'</strong></div></div><div class="cells">'+(cellMarkup||'<span class="reading-unavailable">Cell readings unavailable</span>')+'</div></section>'; // Keep live cells together with no secondary disclosure.
  var metadata=isJbd?row('Hardware',b.hardware_id_known&&b.hardware_id?b.hardware_id:'Unavailable')+row('Software version',b.software_version?String(b.software_version):'Unavailable')+row('Protection',protection):''; // Show identification directly, with no hidden technical panel.
  var packInfo='<section class="battery-subpanel battery-identity-info"><h3>Battery details</h3><div class="rows">'+bankInfo+metadata+'</div></section>'; // Match the charging summary across the aisle.
  var heatPanel='<section class="battery-subpanel battery-thermal"><h3>Temperature and heat</h3><div class="rows">'+(temperatureRows||row('Probes','Unavailable'))+(lineLive().heat_requested!=null?heatingRows(lineLive())+chargingLimitRows(lineLive()):row("Battery heater",heaterRequestStatus(b)))+heaterEnergyRows()+'</div></section>'; // Group thermal readings and heater energy without a new interaction.
  var balancePanel='<section class="battery-subpanel battery-balance"><h3>Charge balance</h3><div class="rows">'+row("Balancing",!b.fresh?"Unavailable":b.balancing?"Active":"Inactive")+row("Balance request",!b.fresh?"Unavailable":b.balance_required?"Required":b.balance_complete?"Complete":"Not required")+balanceSetpointRows()+targets+'</div></section>'; // Keep existing balance state, setpoints and target range together.
  var reports=isJbd?batteryInsights():showLevel?batteryLevelPanel('battery-level'):''; // A shunt shows the charts available for its assigned circuit.
 var measurements=isJbd?cellsPanel+heatPanel+balancePanel:''; // Give cell readings a full row followed by paired temperature and balance details.
  var policy='<div class="battery-policy">'+chargeTargetSummary(summary.fresh&&historyFinite(summary.soc_pct)?Number(summary.soc_pct):null)+chargerStatusRows()+'</div>'; // Use the selected bank to display charge progress.
 var packSwitches=batterySwitchControls(),heatControls=batteryControlCard(true); // Reuse the same status, command, availability and independent pack identities as Controls.
 var outputs=packSwitches||heatControls?'<div class="command-lists battery-output-list">'+packSwitches+(heatControls?'<section class="equipment-bank"><div class="equipment-labels"><h2>Heating</h2><span>Manual On</span><span>Auto</span></div>'+heatControls+'</section>':'')+'</div>':''; // Keep charge and discharge paired below the matching battery name.
 var readings='<div class="sheet battery-readings"><div class="battery-strategy">'+policy+'</div>'+outputs+measurements+packInfo+profilePanel+bankPanels+'</div>'; // Position the charge policy and its controls together before the continuous measurement rows.
 return sectionTitle("","Battery","")+'<div class="battery-panels">'+hero+reports+readings+editors+'</div>'; // Keep available graphs directly below the summary at every screen width.
}
function controllerTemperatureText(c){return c.fresh&&historyFinite(c.temperature_c)?number(c.temperature_c,1,' C'):String(c.type||c.family||'').toLowerCase().indexOf('smartsolar')>=0?'Not supplied by current connection':'Unavailable'}
function controllersView(){ // Show the entire installation before expanding one charger's measurements.
  var controllers=installedSolarControllers(); // Use one installed list for the fleet reading and its equipment rows.
  var branchPanels=circuitPanels('performance'); // Branch meters must never be added to controller generation.
  if(!controllers.length&&branchPanels)return sectionTitle('','Solar','')+'<div class="solar-workspace">'+branchPanels+'</div>'; // Display a metered solar circuit without a controller.
  if(!controllers.length)return sectionTitle('','Solar','')+'<section class="sheet"><p class="history-empty">No solar chargers configured.</p></section>'; // Give an empty installation a meaningful state.
  var days=new Map(controllers.map(function(c){return [c.id,dailyRecord(c.id)]})); // Look up each installed charger's daily record once per render.
  var saved=Array.from(days.values()).filter(function(entry){return entry&&historyFinite(entry.yield_kwh)&&Number(entry.yield_kwh)>=0}); // Only count valid energy from this reporting day.
  function energy(kwh){return kwh>=1?number(kwh,2,' kWh'):number(kwh*1000,kwh>0&&kwh<.001?1:0,' Wh');} // Keep useful precision at both camper and charger scale.
  var rows=controllers.map(function(c){ // Preserve configured ordering and identity.
    var watts=c.fresh&&historyFinite(c.charge_power_w)?flowWattsText(solarDisplayWatts(c)):'—'; // Distinguish an unavailable reading from zero output.
    var status=solarStageSummary(c); // Distinguish live communications from a stopped or disconnected charging stage.
    var day=days.get(c.id),known=day&&historyFinite(day.yield_kwh)&&Number(day.yield_kwh)>=0,kwh=known?Number(day.yield_kwh):null; // Keep recorded yield available when a live sample expires.
    return '<button type="button" class="solar-summary" data-device="'+escapeHtml(c.id)+'" style="--solar-accent:'+deviceFlowColour(c.id,'solar')+'">'+glyph('solar')+'<span class="solar-name"><strong>'+escapeHtml(c.name||c.id)+'</strong>'+chargerEnableMark(solarControllerChargeState(c))+(status?'<small>'+escapeHtml(status)+'</small>':'')+'</span><span class="solar-output"><strong>'+escapeHtml(watts)+'</strong></span><span class="solar-yield"><small>Today</small><strong>'+(known?energy(kwh):'—')+'</strong>'+(known?'':'<small>No record</small>')+'</span></button>'; // Keep the measured yield next to live charger power. Sampling diagnostics are in Health.
  }).join(''); // Keep the drill-down on the existing equipment sheet.
  var reporting=controllers.filter(function(c){return c.fresh===true&&historyFinite(c.charge_power_w)}),watts=reporting.reduce(function(total,c){return total+solarDisplayWatts(c)},0); // Sum measured charger output, including genuine zero readings.
  var generated=saved.reduce(function(sum,entry){return sum+Number(entry.yield_kwh)},0); // Keep all aggregation in the recorded energy unit.
  var coverage=reporting.length!==controllers.length?'<small>'+reporting.length+' of '+controllers.length+' reporting</small>':''; // Identify missing live measurements.
  var summary='<header class="sheet solar-lead"><div class="solar-now"><span class="solar-symbol" aria-hidden="true">'+glyph('solar')+'</span><h2>Charge power</h2><strong>'+(reporting.length?flowWattsText(watts):'—')+'</strong>'+coverage+'</div><div class="solar-day"><h2>Generated today</h2><strong>'+(saved.length?energy(generated):'—')+'</strong>'+(!saved.length?'<small>No records today</small>':saved.length<controllers.length?'<small>'+saved.length+' of '+controllers.length+' chargers recorded</small>':'')+'</div></header>'; // Give one reading visual priority and pair it with today's retained energy.
  var heading='<header class="solar-list-head"><h2>Charge controllers</h2></header>'; // Keep the Solar page focused on installed readings; History remains a primary tab.
  return sectionTitle('','Solar','')+'<div class="solar-workspace">'+summary+'<section class="sheet solar-list" aria-label="Charge controllers">'+heading+'<div class="solar-device-list">'+rows+'</div></section>'+branchPanels+solarInsights()+'</div>'; // The summary leads into a single list on a phone and sits beside it on wider screens.
}
