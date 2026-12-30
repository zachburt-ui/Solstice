function historyTrendMarkup(){ // Choose measurements, then inspect the graph. Advanced calendar and zoom controls remain accessible.
 return '<div class="obs-detail-range"><details class="obs-history-tools" data-panel-state="trend-calendar"><summary>Choose a specific day</summary><div class="obs-tool-grid"><label class="trend-range">Date<input type="date" id="trendDate"></label><div class="obs-tool-row"><button type="button" class="action" id="trendPrevious">‹ Earlier</button><button type="button" class="action" id="trendNext">Later ›</button></div></div></details></div>'+
 '<section class="obs-measurements"><h3>Measurements</h3><div class="history-controls"><label class="trend-select primary-trace">Primary<select id="historyPrimary"></select></label><label class="trend-select comparison-trace">Compare with<select id="historyComparison"></select></label><div class="history-actions"><button class="action primary" id="historyApply" type="button">Show chart</button><button class="action" id="historyAdd" type="button">Add comparison</button><button class="action" id="historyClear" type="button">Clear comparisons</button></div></div><p id="chartStatus" role="status">Choose the measurements to display.</p></section>'+
 '<section class="history-plot" aria-labelledby="trendPlotTitle"><h3 id="trendPlotTitle">Recorded trends</h3><div class="plot-summary" id="summary-trendChart"></div><canvas class="chart" id="trendChart" height="300" role="img" aria-labelledby="trendPlotTitle" aria-describedby="summary-trendChart"></canvas><div class="legend" id="chartLegend"></div><div class="chart-inspect" id="chartInspect" aria-live="polite">No sample selected.</div>'+obsChartTools('trendChart','<button type="button" class="action" id="exportTrend" disabled>Export CSV</button>')+'</section>';
}
function obsChartTools(id,extra){ // Keep the original zoom, pan, reset and export identifiers in a compact disclosure.
 return '<details class="obs-history-tools" data-panel-state="chart-tools-'+escapeHtml(id)+'"><summary>Chart tools <small>Zoom, move &amp; export</small></summary><div class="obs-tool-grid"><div class="obs-tool-row"><button type="button" class="action" data-chart-zoom="'+id+'" data-factor="0.5">Zoom in</button><button type="button" class="action" data-chart-zoom="'+id+'" data-factor="2">Zoom out</button><button type="button" class="action" data-chart-pan="'+id+'" data-direction="-1">‹ Earlier</button><button type="button" class="action" data-chart-pan="'+id+'" data-direction="1">Later ›</button></div><div class="obs-tool-row"><button type="button" class="action" data-chart-display="'+id+'" aria-pressed="'+(obsRawCharts[id]===true)+'">'+(obsRawCharts[id]?'Show averaged trend':'Show individual samples')+'</button><button type="button" class="action" data-chart-reset="'+id+'">Full range</button>'+(extra||'')+'</div></div></details>';
}

var equipmentRange='7d',equipmentDate='',equipmentRequest=0,equipmentData={},equipmentHidden={},equipmentZoom={},trendZoom=null,equipmentPanels=[],equipmentActiveRangeKey=''; // Track the displayed range for complete-data exports.
function metricOption(device,metric,label,unit){return {id:device+'_'+metric,device:device,metric:metric,label:label,unit:unit}}
function localDeviceHistoryOptions(device){var channels=(device.serial||'0,0').split(','),options=[];if(Number(channels[0]))options.push(metricOption(device.id,'device_active',(device.name||device.id)+' input feedback','bool'));if(Number(channels[1]))options.push(metricOption(device.id,'output_on',(device.name||device.id)+' output request','bool'));return options}
function equipmentDefinitions(section,wholeFleet){ // Use the same configured panels for foreground and background reads.
 section=section||historyTab; // An idle read must not change the visible History selection.
 var panels=[],add=function(id,title,options){panels.push({id:id,title:title,options:options})},m=metricOption;
 if(section==='heater'&&configuredType('JBD').length){ // Show each pack's own power beside the installation-wide energy total.
   configuredType('JBD').forEach(function(d){add(d.id==='jbd'?'heater_power':d.id+'_heater_power',(d.name||'Battery')+' - estimated heater power',[m(d.id,'heater_power','Estimated power','W')])}); // Match the exact recorded ID.
   add('heater_energy','Estimated heater energy',[m('counters','heater_wh','Estimated total','Wh')]); // One total for the installation.
 } // This section has no synthetic thermal readings.
 if(section==='performance') installedSolarControllers().filter(function(c){return wholeFleet||historySolarScope==='all'||historySolarScope===c.id}).forEach(function(c){add(c.id+'_output',c.name+' - charging',[m(c.id,'charge_power','Output power','W'),m(c.id,'charge_current','Output current','A'),m(c.id,'maximum_power_today','Maximum power today','W')]);add(c.id+'_solar',c.name+' - solar array',[m(c.id,'pv_voltage','Solar voltage','V'),m(c.id,'pv_current','Solar current','A')]);add(c.id+'_temperature',c.name+' - temperature',[m(c.id,'temperature','Controller temperature','C')])});
 if(section==='battery'){ // Include each registered pack beside the independently enumerated bank meters below.
   var packs=configuredType('JBD'); // Preserve the registered order for a multi-pack installation.
   packs.forEach(function(d){ // All options in this group must use the same device ID.
     var read=jbdReadingsFor(d)||{},name=packs.length>1?(d.name||d.id)+' - ':''; // Use configured names for peer charts.
     function j(metric,label,unit){return m(d.id,metric,label,unit)} // Pass the saved identity to History.
     function packPanel(key,title,options){add(d.id==='jbd'?key:d.id+'_'+key,name+title,options)} // Preserve the original primary panel identifiers.
     packPanel('battery_voltage','Battery voltage and state of charge',[j('battery_voltage','Voltage','V'),j('soc','State of charge','%')]); // Keep voltage and level together.
     packPanel('battery_current','Battery current and power',[j('battery_current','Current: charging / discharging','A'),j('battery_power','Power: charging / discharging','W')]); // Both directions share this source.
     packPanel('battery_capacity','Capacity and charge cycles',[j('remaining_ah','Remaining capacity','Ah'),j('cycle_count','Charge cycles','cycles')]); // Never aggregate unrelated cycles.
     var temps=read.temperatures_c||[]; // Enumerate only the probes reported for this battery.
     if(temps.length)packPanel('battery_temperature','Battery temperatures',temps.map(function(_,i){return j('temperature_'+(i+1),'Probe '+(i+1),'C')})); // Use the local probe order.
     packPanel('battery_states','Battery states',[j('charge_fet','Charge enabled','bool'),j('discharge_fet','Discharge enabled','bool'),Object.assign(j('heater_power','Heater','bool'),{heaterActivity:true,sourceUnit:'W'}),j('balancing','Balancing','bool')]); // Use this pack's control history.
   }); // Bank meters have their own metric families below.
 } // End of battery panel generation.
 if(section==='cells')configuredType('JBD').forEach(function(d){ // Generate cell series from each actual pack.
   var b=jbdReadingsFor(d)||{},prefix=d.id==='jbd'?'':d.id+'_',title=configuredType('JBD').length>1?(d.name||d.id)+' - ':''; // Preserve single battery view labels.
   if(b.cells_mv&&b.cells_mv.length)add(prefix+'cells',title+'Cell voltages',b.cells_mv.map(function(_,i){return m(d.id,'cell_'+(i+1),'Cell '+(i+1),'mV')})); // Do not assume a four-cell bank.
   add(prefix+'cell_spread',title+'Cell spread',[m(d.id,'cell_delta','Cell spread','mV')]); // Keep saved spread accessible while waiting for current readings.
 }); // Each chart uses its own pack's saved channel.
 if(section==='loads')configuredType('PZEM-017').filter(function(d){return d.role!=='Camper DC loads'}).forEach(function(d){add(d.id+'_dc_meter',d.name||'DC loads',[m(d.id,'load_voltage','Voltage','V'),m(d.id,'load_current','Current','A'),m(d.id,'load_power','Power','W'),m(d.id,'energy_wh','Energy','Wh')])});
 if(section==='loads')configuredType('PZEM-016').forEach(function(d){add(d.id+'_ac_meter',d.name||'AC power monitor',[m(d.id,'voltage','Voltage','V'),m(d.id,'current','Current','A'),m(d.id,'power','Active power','W'),m(d.id,'energy_wh','Energy','Wh'),m(d.id,'frequency_hz','Frequency','Hz'),m(d.id,'power_factor','Power factor','')])}); // Keep AC detail quantities available in equipment History under the same stable ID.
 if(section==='loads'&&configuredDcLoad()){var loadDevice=configuredDcLoad(),loadName=loadDevice.name||'DC loads',pzem=loadDevice.type==='PZEM-017',meterId=pzem?loadDevice.id:'dc_load_meter';add('camper_power',loadName+' power',[m(meterId,pzem?'load_power':'dc_load_power','Measured load power','W')]);add('camper_current',loadName+' current and voltage',[m(meterId,pzem?'load_current':'dc_load_current','Measured load current','A'),m(meterId,pzem?'load_voltage':'dc_load_voltage','Voltage','V')]);if(pzem)add('camper_energy',loadName+' energy',[m(meterId,'energy_wh','Energy','Wh')])}
 if(section==='sources'){
  configuredLocalDevices().filter(function(d){return d.type!=='Inverter'}).forEach(function(d){ // Offer only the measurements logged under this device ID.
    var options=localDeviceHistoryOptions(d); // Carry this device's input and output series.
    if(d.system_role===true)options.unshift(m(d.id,'calculated_power','Calculated charging power','W')); // The shared electrical calculation belongs only to the system source.
    if(options.length)add(d.id+'_source',d.name||d.id,options); // Omit a chart when the unit has no recorded parameters.
  });
 }
 if(section==='inverter')configuredType('Inverter').forEach(function(d){ // Keep a separate series for each saved inverter.
   var options=localDeviceHistoryOptions(d),title=d.name||d.id;if(options.length)add(d.id+'_contacts',title,options); // Preserve wired feedback through profile changes.
   if(!puhAddressOf(d))return; // Do not create empty Bluetooth graphs on Generic installations.
   function panel(key,label,fields){add(d.id+'_puh_'+key,title+' · '+label,fields.map(function(f){return m(d.id,f[0],f[1],f[2])}))} // Each metric uses the original registered device ID.
   panel('load','Load',[['load_w','Active power','W'],['load_va','Apparent power','VA']]); // Keep active and apparent power separate.
   panel('voltage','AC voltage',[['ac_in_v','Input','V'],['ac_out_v','Output','V']]); // Compare the two measured sides.
   panel('current','AC current',[['ac_in_a','Input','A'],['ac_out_a','Output','A'],['load_a','Load','A']]); // Use only recorded currents.
   panel('hz','Frequency',[['ac_in_hz','Input','Hz'],['ac_out_hz','Output','Hz']]); // Use the measured input and output frequencies.
   panel('dc','DC input',[['battery_v','Battery voltage','V'],['battery_a','Battery current','A']]); // Never fill missing current with an estimate.
   panel('temp','Temperature',[['temperature_c','Inverter','C']]); // The inverter temperature is separate from cell temperatures.
 }); // The existing History range selector applies to all PUH panels.
 if(section==='inverter'&&state&&state.inverter_load_meter&&state.inverter_load_meter.enabled){add('inverter_power','AC Loads - measured DC input',[m('inverter_load_meter','load_power','DC input power','W')]);add('inverter_current','Inverter input current and voltage',[m('inverter_load_meter','load_current','Input current','A'),m('inverter_load_meter','load_voltage','Input voltage','V')])}
 shuntsForSection(section).forEach(function(d){ // Route branch histories by instrument ID without counting them as charger totals.
   if(d.role==='Battery bank')add(d.id+'_level',(d.name||'Battery bank')+' - charge level',[m(d.id,'bank_soc','State of charge','%')]); // Keep the selected meter and every other bank instrument individually inspectable.
   var name=d.name||shuntCircuitTitle(d.role); // The saved display name distinguishes simultaneous instruments.
   add(d.id+'_power',name+' - power',[m(d.id,circuitMetric(d,'power'),'Measured power','W')]); // Keep the established metric names across upgrades.
   add(d.id+'_readings',name+' - current and voltage',[m(d.id,circuitMetric(d,'current'),'Measured current','A'),m(d.id,circuitMetric(d,'voltage'),'Voltage','V')]); // Signed current keeps both directions of a bank reading.
 }); // Include every independent instrument in its own category.
 return panels}
function equipmentMarkup(){equipmentPanels=equipmentDefinitions();var toolbar='<div class="obs-detail-range">'+(historyTab==='performance'?solarHistoryPicker(configuredSolarHistoryNames()):'')+'<details class="obs-history-tools" data-panel-state="equipment-calendar"><summary>Choose a specific day</summary><div class="obs-tool-grid"><label class="daily-scope">Date<input type="date" id="equipmentDate" value="'+equipmentDate+'"></label><div class="obs-tool-row"><button type="button" class="action" id="equipmentPrevious">‹ Earlier</button><button type="button" class="action" id="equipmentNext">Later ›</button><button type="button" class="action" id="equipmentRefresh">Refresh</button></div></div></details></div>';

 if(historyTab==='battery'){var ec=state&&state.energy_counters||{},pack=jbdReadingsFor(configuredBatteryDestination())||{};toolbar+='<section class="history-graph"><h3>Battery history</h3>'+row('Recorded energy charged',historyFinite(ec.battery_charge_wh)?number(ec.battery_charge_wh/1000,3,' kWh'):'Unavailable')+row('Recorded energy discharged',historyFinite(ec.battery_discharge_wh)?number(ec.battery_discharge_wh/1000,3,' kWh'):'Unavailable')+row('Charge below full',pack.fresh===true&&historyFinite(pack.remaining_ah)&&historyFinite(pack.nominal_capacity_ah)&&Number(pack.nominal_capacity_ah)>=Number(pack.remaining_ah)?number(Number(pack.nominal_capacity_ah)-Number(pack.remaining_ah),1,' Ah'):'Unavailable')+row('Battery charge cycles',historyFinite(pack.cycle_count)&&pack.fresh===true&&Number.isInteger(Number(pack.cycle_count))&&Number(pack.cycle_count)>=0?String(Number(pack.cycle_count)):'Unavailable')+'</section>'} // Keep battery-pack observations separate from load-branch shunt readings.
 return toolbar+'<div class="history-graphs">'+(equipmentPanels.length?equipmentPanels.map(function(p){return '<section class="history-graph"><header><h3>'+escapeHtml(p.title)+'</h3></header><div class="plot-summary" id="summary-'+p.id+'"></div><canvas class="chart" id="chart-'+p.id+'" height="300" role="img" aria-label="'+escapeHtml(p.title)+'" aria-describedby="summary-'+p.id+'"></canvas><div class="legend" id="legend-'+p.id+'"></div><div class="chart-inspect" id="inspect-'+p.id+'">Loading recorded samples...</div>'+obsChartTools(p.id,'<button type="button" class="action" data-export-chart="'+p.id+'">Export CSV</button>')+'</section>'}).join(''):'<div class="history-empty">No inverter meter is configured. Its history becomes available when configured.</div>')+'</div>'}
var retainedEventsPage=null,retainedEventsLoading=false,retainedEventsError='',retainedEventsRequest=0,retainedEventsBack=[];
async function loadRetainedEvents(cursor,back){
 var request=++retainedEventsRequest;retainedEventsLoading=true;retainedEventsError='';if(!cursor){retainedEventsBack=[]}else if(!back&&retainedEventsPage)retainedEventsBack.push(retainedEventsPage);
 if(page==='history'&&historyTab==='events')render();
 try{var result;if(PREVIEW){var offset=cursor?Number(cursor.before):0;result={events:[],available:true,source:'microSD',error:null,has_more:offset<50,next_path:'/events.jsonl',next_before:offset+25,next_generation:1,skipped_records:0};for(var i=0;i<25;i++)result.events.push({epoch:Math.floor(Date.now()/1000)-(offset+i)*180,severity:i%9===0?'warning':'info',source:'System',message:i%9===0?'Controller response recovered':'Device readings recorded'})}else{var params=new URLSearchParams({limit:'25'});if(cursor){params.set('path',cursor.path);params.set('before',cursor.before);params.set('generation',cursor.generation)}var response=await fetchWithTimeout('/api/v1/history/events?'+params,{cache:'no-store'},5000);if(!response.ok)throw new Error('Stored events could not be loaded.');result=await response.json()}
 if(request!==retainedEventsRequest)return;if(result.error&&result.error!=='durable_storage_unavailable')throw new Error(result.error==='cursor_expired'?'The log changed. Load newest events to continue.':'Stored events could not be read. Retry or load newest events.');retainedEventsPage=result;
 }catch(error){if(request===retainedEventsRequest)retainedEventsError=error.message||'Stored events could not be loaded.'}finally{if(request===retainedEventsRequest){retainedEventsLoading=false;if(page==='history'&&historyTab==='events')render()}}
}
function historyEventsMarkup(){var result=retainedEventsPage,rows=result&&result.events||[];return '<div class="history-toolbar"><button class="action" id="eventsNewest" type="button" '+(retainedEventsLoading?'disabled':'')+'>Newest events</button><button class="action" id="eventsPrevious" type="button" '+(!retainedEventsBack.length||retainedEventsLoading?'disabled':'')+'>Newer</button><button class="action" id="eventsOlder" type="button" '+(!result||!result.has_more||retainedEventsLoading?'disabled':'')+'>Older</button></div>'+(retainedEventsLoading?'<p class="history-note" role="status">Loading stored events...</p>':'')+(retainedEventsError?'<p class="history-note" role="alert">'+escapeHtml(retainedEventsError)+'</p>':'')+(result&&result.source==='memory'?'<p class="history-note">Storage is unavailable. Showing events from this boot only.</p>':'')+'<div class="rows">'+(rows.length?rows.map(function(e){return row(e.epoch?historyDate(e.epoch,-360,true)+' '+historyTime(e.epoch):'Time unavailable',escapeHtml((e.source||'System')+' / '+(e.message||'')))}).join(''):retainedEventsLoading?'':result?'No events on this page.':'Load newest events to view stored history.')+'</div>'+(result&&result.skipped_records?'<p class="history-note">'+result.skipped_records+' incomplete records were skipped.</p>':'')}
var obsLoggerHealth=null,obsLoggerHealthError='',obsStorageSample=null,obsStorageBusy=false; // No live poll on History.
function obsLoggerHealthMarkup(){var data=obsLoggerHealth;if(!data)return '<p class="history-note">'+escapeHtml(obsLoggerHealthError||'Loading recorder details…')+'</p>';var labels={samples_saved:'Samples saved this boot',samples_missed:'Samples missed this boot',write_retries:'SD write retries',queue_depth:'Samples awaiting write',queue_capacity:'Pending queue capacity',queue_high_water:'Peak pending samples',queue_overflows:'Queue overflows',capture_failures:'Capture failures',schedule_missed:'Missed scheduling intervals',jbd_stale_samples:'Stale JBD basic samples',jbd_cell_stale_samples:'Stale JBD cell samples',jbd_temperature_stale_samples:'Stale JBD temperature samples'};return Object.keys(labels).filter(function(key){return historyFinite(data[key])}).map(function(key){return row(labels[key],String(data[key]))}).join('')+(historyFinite(data.last_sample_epoch)&&data.last_sample_epoch>0?row('Last saved sample',historyDate(data.last_sample_epoch,-360,false)+' '+historyTime(data.last_sample_epoch)):'');}
async function readObsLoggerHealth(){ // Read one compact report on entry or explicit refresh.
 if(obsStorageBusy)return;obsStorageBusy=true;var button=q('#obsReadLogger');if(button)button.disabled=true; // Coalesce repeated navigation and taps.
 try{ // Keep diagnostics out of the live equipment state.
  if(PREVIEW){obsLoggerHealth={samples_saved:310,samples_missed:0,write_retries:0,last_sample_epoch:Math.floor(Date.now()/1000)}} // Use local fixtures only.
  else{ // Older controllers ignore scope and still return the same fields.
   var response=await fetchWithTimeout('/api/v1/snapshot?scope=storage',{cache:'no-store'},12000);if(!response.ok)throw Error(); // One request and no timer.
   var snapshot=await response.json(),stats=snapshot.control_timing&&snapshot.control_timing.trend_log; // Reject incomplete replies.
   if(!stats||!snapshot.storage)throw Error();obsLoggerHealth=stats;obsStorageSample={storage:snapshot.storage,storage_retention:snapshot.storage_retention}; // Cache only the fields this page uses.
  }
  obsLoggerHealthError=''; // Clear an old failure only after a complete read.
 }catch(error){obsLoggerHealth=null;obsStorageSample=null;obsLoggerHealthError='Storage details unavailable. Tap Refresh to try again.'} // Retry only by user action.
 finally{obsStorageBusy=false;if(page==='history'&&historyTab==='storage')render()} // Ignore late responses after navigation.
}
function historyStorageMarkup(){var sample=obsStorageSample||state||{},st=sample.storage||{},policy=sample.storage_retention||{},missing=obsLoggerHealthError||!st.online?'Unavailable':obsStorageSample?'Busy · Refresh':'Loading…';return card('History storage',row('Storage',st.online?(st.type||'Available'):'Unavailable')+row('Record interval',number(policy.interval_s||st.interval_s,0,' seconds'))+row('Reported capacity',historyFinite(st.total_bytes)?number(st.total_bytes/1073741824,2,' GB'):missing)+row('Reported used',historyFinite(st.used_bytes)?number(st.used_bytes/1048576,1,' MB'):missing)+row('Space kept free',historyFinite(policy.free_space_reserve_bytes)?number(policy.free_space_reserve_bytes/1048576,0,' MB'):'Unavailable')+row('Retention',policy.rotation==='oldest_completed_segment_when_below_reserve'?'Oldest completed records are removed only when memory card space falls below the amount kept free':policy.rotation==='current_and_one_previous_file_per_stream'?'Limited internal storage: current and previous file per stream':'Unavailable'))+'<div class="obs-logger-readout" id="obsLoggerHealth">'+obsLoggerHealthMarkup()+'</div><button class="action" type="button" id="obsReadLogger">Refresh storage details</button><a class="action" href="/api/v1/export.csv" download>Export recorded telemetry</a><p class="history-note">The graph range does not delete history. Daily exports are available in Solar energy. Missing measurements remain unavailable.</p>'}
function dailyTotalsMarkup(){
  if(!dailyHistoryLoaded||dailyDataKey!=='totals')return dailyHistoryError&&dailyFailedKey==='totals'?'':'<p role="status">Loading daily totals…</p>'; // Never offer a chart subset as the full ledger.
  var records=dailyHistoryData.filter(function(d){return d.controller&&isDailyBoundary(d.controller)}),current=state&&state.daily_energy;
  if(current)(current.boundaries||[]).forEach(function(d){records=records.filter(function(v){return !(v.controller===d.controller&&v.epoch===d.epoch)});records.push(d)});
  var days=Array.from(new Set(records.map(function(d){return Number(d.epoch)}).filter(Boolean))).sort(function(a,b){return b-a}),day=days.includes(selectedDailyEpoch)?selectedDailyEpoch:days[0];
  if(day&&configuredSolarDevices().length&&!records.some(function(r){return r.epoch===day&&r.controller==='_net_solar'}))records.push({epoch:day,controller:'_net_solar'}); // Historical days without coincident measurements have no net value.
  var names={'_net_solar':'Net solar','_battery_charge':'Battery charged','_battery_discharge':'Battery discharged','_dc_load':'Camper DC loads','_inverter_ac_load':'AC loads (DC input)','_renogy':'Vehicle charging','_line_power':'AC charging','_generator':'Generator charging','_heater':'Battery heater'}; // Resolve the original AC charger series without duplicating energy.
  return '<div class="history-toolbar"><label class="daily-scope">Day<select id="dailyTotalsDay">'+days.map(function(d){return '<option value="'+d+'" '+(d===day?'selected':'')+'>'+historyDate(d,-360,false)+'</option>'}).join('')+'</select></label></div>'+card('Daily energy',records.filter(function(d){return Number(d.epoch)===day}).map(function(d){var wh=historyFinite(d.energy_wh)?d.energy_wh:historyFinite(d.yield_kwh)?Number(d.yield_kwh)*1000:null,id=d.controller==='_shore'?'line_power':d.controller.slice(1),label=names['_'+id]||devicePresentation(d.controller).name||'Energy use';if(['renogy','line_power','generator'].includes(id)){var owner=configuredLocalType({renogy:'Renogy',line_power:'AC Charger',generator:'Generator'}[id]);if(owner)label=owner.name||label;}if(d.controller==='_inverter_ac_load')label=(devicePresentation('inverter').name||'AC loads')+' (DC input)';if(d.controller==='_net_solar')return row(label,historyFinite(wh)?number(wh,1,' Wh')+(d.partial?' · '+number(d.covered_s/3600,1,' h measured'):''):'No overlapping readings');return row(label+(d.partial?' *':''),historyFinite(wh)?number(wh,0,' Wh'):'Unavailable')}).join('')||(dailyHistoryLoading||dailyHistoryError||dailyDataKey!==dailyViewKey()?'':'<p>No daily records yet.</p>'))+'<p class="history-note">Midnight to midnight, Alberta Time. * Based on the readings available. External charging is calculated from available source measurements.</p>'; // Resolve the original AC charger series without duplicating energy.
}
function historyPanel(){return historyTab==='summary'?historySummary():historyTab==='totals'?dailyTotalsMarkup():historyTab==='daily'?dailyHistoryMarkup():historyTab==='trends'?historyTrendMarkup():historyTab==='events'?historyEventsMarkup():historyTab==='storage'?historyStorageMarkup():equipmentMarkup()}
function historyDisplayControls(){return '<div class="history-display">'+(historyTab==='daily'?'<button type="button" class="action" id="compactHistory" aria-pressed="'+dailyCompact+'">'+ (dailyCompact?'Actual spacing':'Fit to screen')+'</button>':'')+'<button type="button" class="action" id="expandHistory">'+(historyExpanded?'Done':'Expand chart')+'</button></div>'} // Use one fit/expand control set in the chart's current location.
function historyPeriodBar(){ // Keep exactly one date bar above every chart and outside all panel-specific styles.
  var id=historyTab==='daily'?'dailyHistoryRange':historyTab==='trends'?'historyRange':'equipmentRange'; // Keep native controls compatible with existing shortcuts.
  var selected=historyTab==='daily'?dailyHistoryRange:historyTab==='trends'?historyRange:equipmentRange; // Render the active chart's retained selection before shared synchronization runs.
  return '<div class="history-period-row"><label>Period<select id="'+id+'">'+historyPeriodOptions(selected)+'</select></label></div>'; // All readers keep one shared ordered bar without displaying another tab's selection.
} // End common period row.
function chooseHistoryPeriod(value){ // Calendar navigation and zoom belong to the old period.
  dailyHistoryRange=equipmentRange=historyRange=value; // Carry the selection from Energy to any other graph.
  selectedDailyEpoch=0;obsDailyBucket=null;equipmentDate=trendDate=''; // Leave a specific day when changing rolling periods.
  equipmentZoom={};trendZoom=null; // Remove only the old graph placement.
} // End shared period selection.
var historyClearBusy=false,historyClearNotice='',historyClearError=false; // Preserve progress and failures across navigation.
function historyClearHeading(){ // Give the recorder one compact action beside the shared History title.
  const button='<button class="history-erase" id="historyClearAction" type="button" aria-label="Clear History" title="Clear History"'+(historyClearBusy?' disabled':'')+'><svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M4 6h16M9 6V3h6v3M6 6l1 14h10l1-14M10 10v6m4-6v6"/></svg><span>Clear</span></button>'; // Keep the destructive choice separate from comparison selection.
  return sectionTitle('','History','').replace('<h1','<div class="history-erase-heading"><h1').replace('</h1>','</h1>'+button+'</div>'); // Keep title, sun and page spacing on the same baseline.
} // End of History heading.
function historyClearStatusMarkup(){ // Leave the layout unchanged when there is no action to report.
  return '<div id="historyClearStatus" role="status" aria-live="polite"'+(historyClearError?' class="error"':'')+'>'+escapeHtml(historyClearNotice)+'</div>'; // Only render escaped messages.
} // End of recorder notice.
function historyClearMessage(text,failed){ // Keep progress up to date even when the user navigates away.
  historyClearNotice=text;historyClearError=!!failed; // Persist the latest status until the next render.
  const status=q('#historyClearStatus'),button=q('#historyClearAction'); // Both elements are optional away from History.
  if(status){status.textContent=text;status.classList.toggle('error',historyClearError)} // Show errors inline without covering the chart.
  if(button)button.disabled=historyClearBusy; // Block only duplicate erase requests.
} // End of progress update.
async function recorderStatus(url,options){ // Read a bounded response without ever replaying a write.
  const r=await fetchWithTimeout(url,Object.assign({cache:'no-store',credentials:'same-origin'},options),10000); // Honor the normal controller session.
  const body=await r.json().catch(()=>null); // A previous firmware may lack the endpoint.
  if(!r.ok||!body)throw Error(body&&body.error||'Could not reach the recorder.'); // Keep a failed request visible.
  return body; // Allow only the caller to accept completion.
} // End of recorder request.
async function forgetClearedHistory(identity){ // Drop only recorded data, leaving live controls and unsaved settings intact.
  if(!identity||!state)return; // A new tab without live data has no active record to retire.
  state.history_cache_id=identity;reconcileHistoryIdentity(true); // Cancel old readers and retire daily, event, equipment and trend data in one place.
  graphMemory.clear();graphMemoryIdentity=identity;graphCatalog=null;graphCatalogRead=null;graphImportRevision='';graphImportCheck=0; // Discard sealed segments too, including pending catalog ownership.
  displayHistoryCacheIdentity=identity; // Do not import a saved display from the previous recording.
  try{localStorage.removeItem(displayHistoryStorage)}catch(ignore){} // Keep other browser preferences and drafts.
  const db=await graphDatabase(); // A private session may have no persistent chart store.
  if(db)await new Promise((resolve,reject)=>{ // Wait for the transaction before reporting browser cleanup.
    const tx=db.transaction('blocks','readwrite'); // Only the dashboard chart cache belongs to this action.
    tx.oncomplete=resolve;tx.onerror=tx.onabort=()=>reject(Error('History cleared. Browser cache unavailable.')); // Distinguish a browser error from controller failure.
    tx.objectStore('blocks').clear(); // Prevent an archived key from being reused after reset.
  }); // End of graph store transaction.
  if(page==='history'&&!devicePageState)render(); // Never rebuild a device form or Settings draft in another tab.
} // End of cache retirement.
async function clearHistoryFromDashboard(){ // One confirmation starts exactly one recording reset.
  if(historyClearBusy)return; // Guard taps and re-renders while the logging worker is active.
  if(PREVIEW){historyClearMessage('Clear History on the controller.',true);return} // Never erase a live recorder from a local preview.
  if(!window.confirm('Clear all recorded days, graphs and events? This can\u2019t be undone. Settings and lifetime totals stay.'))return; // Describe the exact destructive scope.
  historyClearBusy=true;historyClearMessage('Clearing history\u2026'); // Keep the rest of History available.
  try{ // Never retry a destructive POST after a lost response.
    const snapshot=await recorderStatus('/api/v1/snapshot'),before=snapshot.history_cache_id; // Bind the confirmation to a real recording.
    if(!before||before!==historyDisplayIdentity())throw Error('Recording changed. Open History again.'); // Reject a stale tab before posting.
    const path='/api/v1/history/clear',deadline=Date.now()+120000; // Bound progress polling independently of request timeouts.
    let status=await recorderStatus(path,{method:'POST',headers:{'Content-Type':'application/json','X-Solstice-Request':'1'},body:JSON.stringify({confirm:'Clear History',history_cache_id:before})}); // The controller accepts no file paths.
    while(status.state==='clearing'&&Date.now()<deadline){ // Only GET requests can follow the initial POST.
      if(status.removed)historyClearMessage('Clearing history\u2026 '+status.removed+' files removed.'); // Show actual work during a long card operation.
      await new Promise(resolve=>window.setTimeout(resolve,600));status=await recorderStatus(path); // Allow the logger to finish and verify the day.
    } // End of progress reads.
    if(status.state!=='complete'||!status.history_cache_id||status.history_cache_id===before)throw Error(status.error||'Clear History could not be confirmed.'); // Do not claim completion on a timeout.
    const identity=status.history_cache_id; // Pass the exact new identity to other open tabs.
    try{localStorage.setItem('solstice.history.cleared',JSON.stringify([before,identity]))}catch(ignore){} // Storage events are received only in other windows.
    await forgetClearedHistory(identity); // Do not leave old graphs behind after clearing the card.
    historyClearMessage('History cleared.'); // Report verified controller completion and browser cleanup.
  }catch(error){historyClearMessage(error.name==='AbortError'?'Clear History could not be confirmed.':error.message,true)} // Preserve the failure until the owner chooses another action.
  finally{historyClearBusy=false;historyClearMessage(historyClearNotice,historyClearError)} // Restore the action on every exit.
} // End of the clear flow.
if(typeof window!=='undefined'&&window.addEventListener)window.addEventListener('storage',event=>{ // Retire another tab\u2019s old charts without broadcasting a reply.
  if(event.key!=='solstice.history.cleared'||!event.newValue)return; // Ignore unrelated settings updates.
  try{const [before,after]=JSON.parse(event.newValue);if(typeof after==='string'&&after&&historyDisplayIdentity()===before)void forgetClearedHistory(after).catch(()=>historyClearMessage('History cleared. Browser cache unavailable.',true))}catch(ignore){} // Only reset a tab still showing the retired recording.
}); // End of cross-tab reset handling.
function historyView(){ // Compose the active History section, its controls and its loading or retry state.
  var title=historyClearHeading()+historyClearStatusMarkup();
  if(!availableDeviceRegistry()){
    var message=stateLoadError&&settingsLoadError?'Waiting for the controller to reconnect.':'Loading equipment...';
    return title+'<section class="sheet chartbox"><p class="history-empty" role="status" id="historyDevicesPending">'+message+'</p></section>';
  }
  var tabs=historyTabs();
  var failed=(historyTab==='daily'||historyTab==='totals')&&dailyHistoryError&&dailyFailedKey===dailyViewKey();
  var retry=failed?'<p role="status">Daily readings could not load. <button type="button" class="action" id="retryDailyHistory">Try again</button></p>':'';
  var charted=historyTab==='daily'||historyTab==='trend'||historyTab==='trends'||isEquipmentHistorySection(historyTab); // Expand daily and time-series charts in the same reading surface.
  var display=charted?historyDisplayControls():''; // Provide fit and enlargement next to the relevant chart.
  if(!charted)historyExpanded=false; // Other History sections use their ordinary page.
  var toolMarkup='<div class="history-view-tools">'+tabs+'</div>';var body=(charted?historyPeriodBar():'')+retry+'<div id="historyContent">'+historyPanel()+'</div>';
  var content=(historyExpanded?'<div class="obs-history-expand">'+display+'</div>':'')+toolMarkup+body+(!historyExpanded&&historyTab!=='daily'&&charted?'<div class="obs-history-expand">'+display+'</div>':''); // Keep the close action in expanded mode.
  return title+(historyExpanded?'<dialog id="expandedHistory" class="sheet chartbox history-expanded" aria-label="Expanded history">'+content+'</dialog>':'<section class="sheet chartbox obs-history-shell">'+content+'</section>');

}
