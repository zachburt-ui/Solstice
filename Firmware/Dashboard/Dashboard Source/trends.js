function trendsOptions(){var options=[]; // Offer recorded series for the configured equipment.
 if(configuredSolarDevices().length)options.push(metricOption('counters','net_solar_wh','Net solar (Wh)','Wh')); // The signed series starts at the reporting midnight.
 climateSensors().forEach(function(d){ // Each assigned instrument owns its temperature and humidity history.
  options.push(metricOption(d.id,'temperature_c',d.name+' temperature','C')); // The unit matches the logger for an exact prepared reading.
  options.push(metricOption(d.id,'humidity_pct',d.name+' humidity','%')); // Preserve relative humidity as its own quantity.
 }); // Only enabled sensors contribute new selectors.
 configuredType('PZEM-016').forEach(function(d){[['voltage','voltage','V'],['current','current','A'],['power','power','W'],['energy_wh','energy','Wh'],['frequency_hz','frequency','Hz'],['power_factor','power factor','']].forEach(function(m){options.push(metricOption(d.id,m[0],d.name+' '+m[1],m[2]))})}); // Use the AC logger keys and keep each configured meter independent.
 configuredType('PZEM-017').forEach(function(d){[['load_voltage','voltage','V'],['load_current','current','A'],['load_power','power','W'],['energy_wh','energy','Wh']].forEach(function(m){options.push(metricOption(d.id,m[0],d.name+' '+m[1],m[2]))})}); // Use all four logger keys exactly, including accumulated energy in Wh.
var packs=configuredType('JBD'); // Build the trend selector from enabled battery identities.
if(packs.length)options.push({id:'heater_energy',label:'Estimated heater energy',device:'counters',metric:'heater_wh',unit:'Wh'}); // Offer the installation-wide counter once.
packs.forEach(function(d){ // Derive independent keys for every battery without disturbing saved primary selections.
  var current=jbdReadingsFor(d)||{},prefix=packs.length>1?(d.name||d.id)+' - ':''; // Use the actual device label and cell inventory.
  function addPackTrend(key,title,unit){options.push({id:(d.id==='jbd'?'':d.id+'_')+key,label:prefix+title,device:d.id,metric:key,unit:unit})} // Retain the existing metric namespace.
  [['heater_power','Estimated heater power','W'],['battery_voltage','Battery voltage','V'],['battery_current','Battery current','A'],['battery_power','Battery power','W'],['soc','Battery state of charge','%'],['remaining_ah','Battery remaining','Ah'],['cycle_count','Battery charge cycles','cycles'],['cell_delta','Cell delta','mV'],['protection_flags','Protection flags','flags']].forEach(function(f){addPackTrend(f[0],f[1],f[2])}); // Keep all supported measurements discoverable.
  (current.cells_mv||[]).forEach(function(_,i){addPackTrend('cell_'+(i+1),'Cell '+(i+1)+' voltage','mV')}); // Follow the actual number of cells.
  (current.temperatures_c||[]).forEach(function(_,i){addPackTrend('temperature_'+(i+1),'Probe '+(i+1),'C')}); // Follow the actual number of probes.
}); // Retain shunts and other independent meters below.
var dc=configuredDcLoad();if(dc&&dc.type!=='PZEM-017')options=options.concat([{id:"dc_load_voltage",label:(dc.name||"DC loads")+" voltage",device:dc.id,metric:"dc_load_voltage",unit:"V"},{id:"dc_load_current",label:(dc.name||"DC loads")+" current",device:dc.id,metric:"dc_load_current",unit:"A"},{id:"dc_load_power",label:(dc.name||"DC loads")+" power",device:dc.id,metric:"dc_load_power",unit:"W"}]);installedSolarControllers().forEach(function(c){[["pv_voltage","PV voltage","V"],["pv_current","PV current","A"],["pv_power","PV power","W"],["charge_current","charge current","A"],["charge_power","charge power","W"],["battery_voltage","battery voltage","V"],["temperature","temperature","C"],["yield","yield","kWh"],["maximum_power_today","maximum power today","W"]].forEach(function(metric){options.push({id:c.id+"_"+metric[0],label:c.name+" "+metric[1],device:c.id,metric:metric[0],unit:metric[2]})})});additionalShuntDevices().forEach(function(d){[['load_voltage','voltage','V'],['load_current','current','A'],['load_power','power','W']].forEach(function(m){options.push(metricOption(d.id,circuitMetric(d,m[1]),d.name+' '+m[1],m[2]))})});configuredLocalDevices().forEach(function(d){localDeviceHistoryOptions(d).forEach(function(o){options.push(o)})});return options}
var trendDate=''; // Empty selects the rolling period; calendar days use the controller's recorded UTC offset.
var trendData={},selectedHistoryMetric="battery_power",selectedHistoryMetrics=["battery_power","dc_load_power"],hiddenHistorySeries={}; // The device palette comes from the same registry lookup as Solar and History.
function trendOptions(){return trendsOptions()}
function syncHistoryControls(options){
  var selected=selectedHistoryMetrics||[],primary=q("#historyPrimary"),comparison=q("#historyComparison"),range=q("#historyRange");
  var exp=q('#exportTrend');if(exp)exp.disabled=!selected.some(function(id){return (trendData[id]||[]).length||(trendData[id]||[])._summary===true});if(primary)primary.value=selected[0]||"";if(comparison)comparison.value=selected[1]||"";if(range)range.value=historyRange;
}
function historySelection(options){
  var valid=options.map(function(o){return o.id}),picked=(selectedHistoryMetrics||[]).filter(function(id){return valid.indexOf(id)>=0});
  return picked.map(function(id){return options.find(function(o){return o.id===id})}).filter(Boolean);
}
var completedTrendKey='',completedTrendAt=0,completedTrendStatus='';
async function loadTrendData(force){
  if(arguments[0]===true&&typeof zoomHistoryReads!=='undefined')zoomHistoryReads.clear(); // Explicit rereads invalidate local detail too.
  var options=trendOptions(),selection=historySelection(options);
  if(!selection.length&&options.length&&selectedHistoryMetrics===null){selectedHistoryMetrics=["battery_power","dc_load_power"];selection=historySelection(options)}
  var key=historyRange+'|'+(typeof trendDate==='string'?trendDate:'')+'|'+selection.map(function(o){return o.device+':'+o.metric}).join('|');
  var selected=selection[0]||options[0];if(!selected)return;
  var primary=q("#historyPrimary"),comparison=q("#historyComparison"),optionMarkup=options.map(function(o){return '<option value="'+escapeHtml(o.id)+'">'+escapeHtml(o.label)+'</option>'}).join("");if(primary)primary.innerHTML=optionMarkup;if(comparison)comparison.innerHTML='<option value="">No comparison</option>'+optionMarkup;
  syncHistoryControls(options);bindHistoryControls();
  if(!selection.length){showHistoryProgress(false);if(trendFetchController){++trendRequest;trendFetchController.abort();trendFetchController=null}completedTrendKey='';trendData={};drawLoggedTrend([]);if(q("#chartStatus"))q("#chartStatus").textContent="Select one or more parameters, then load history";return}
  if(PREVIEW){
    var epoch=Math.floor(Date.now()/1000);
    options.forEach(function(o,k){if(typeof trendDate==='string'&&trendDate){var day=Date.parse(trendDate+'T06:00:00Z')/1000;trendData[o.id]=previewHistorySamples(o,[day,Math.min(epoch,day+86399)]);return}if(trendData[o.id]!==undefined)return;var noSamples=false;trendData[o.id]=noSamples?[]:Array.from({length:48},function(_,i){var base=o.unit==="%"?64:o.unit==="mV"?3368:o.id==="dc_load_power"?230:o.id==="battery_power"?310:120;return{epoch:epoch-(47-i)*600,value:Math.max(0,base+Math.sin(i*.3+k)*base*.2)}})});
    drawLoggedTrend(selection);var exp=q('#exportTrend');if(exp)exp.disabled=!selection.some(function(o){return (trendData[o.id]||[]).length||(trendData[o.id]||[])._summary===true}); // Let the preview export its displayed measurements.
    var missing=selection.filter(function(o){return !(trendData[o.id]||[]).length}).map(function(o){return o.label+" - no samples"});
    var simulated=selection.filter(function(o){return o.previewOnly}).map(function(o){return o.label+" preview only / UMC-1 simulated"});if(q("#chartStatus"))q("#chartStatus").textContent=simulated.length?"Preview only: "+simulated.join(", ")+"; no live cable evidence":missing.length?missing.join(" | "):"Preview history - aligned one-minute firmware snapshots";
    return;
  }
  if(trendFetchController&&(force||trendFetchController.historyKey!==key)){
    ++trendRequest;trendFetchController.abort();trendFetchController=null;
  }
  if(!force&&trendFetchController&&trendFetchController.historyKey===key&&!trendFetchController.signal.aborted){
    showHistoryProgress(true);drawLoggedTrend(selection);if(q('#chartStatus'))q('#chartStatus').textContent='Loading recorded samples...';return; // Keep the pending request visible on redraw.
  }
  if(!force&&completedTrendKey===key&&Date.now()-completedTrendAt<60000&&selection.every(function(o){return Array.isArray(trendData[o.id])&&!trendData[o.id]._earliest})){ // A pending archive must not hit the finished-view shortcut.
    drawLoggedTrend(selection);if(q('#chartStatus'))q('#chartStatus').textContent=completedTrendStatus;return;
  }
  if(trendFetchController)trendFetchController.abort();
  cancelExactChart();var generation=++trendRequest,controller=new AbortController();selection.forEach(function(o){obsHistoryPending.add(o.id);obsHistoryErrors.delete(o.id)});controller.historyKey=key;trendFetchController=controller;showHistoryProgress(true);var exportButton=q("#exportTrend");if(exportButton)exportButton.disabled=true; // Identify the active trend request immediately.
  var groups=[],failed=false,bounds=historyDisplayWindow(historyRange,typeof trendDate==='string'?trendDate:'',force),start=bounds?bounds[0]:null,end=bounds?bounds[1]:Math.floor(Date.now()/1000);
  const coveredIds=new Set(); // Do not send a single covered trace when the owner selects the rolling day.
  if(bounds&&!force&&!trendDate)selection.forEach(function(o){ // Keep week and day immediately available to the same selected equipment.
    const covered=coveredHistoryPeriod(trendData[o.id],bounds,historyDisplayIdentity()); // Use only the active storage identity.
    if(covered){coveredIds.add(o.id);obsHistoryPending.delete(o.id)} // Mark the cached trace complete before the next paint.
    trendData[o.id]=covered||historyWindowPreview(trendData[o.id],bounds); // Only unverified traces require further work.
  }); // Crop current traces immediately on a shorter period.
  trendReadBounds=bounds; // Preserve the exact source period for explicit raw reads and export.
  selection.forEach(function(option){if(coveredIds.has(option.id))return;var group=groups.find(function(g){return g.device===option.device&&g.options.length<8&&displaySummaryOption(g.options[0])===displaySummaryOption(option)});if(!group){group={device:option.device,options:[]};groups.push(group)}group.options.push(option)});
  if(!coveredIds.size&&groups.length>1&&selection.length<=9&&new Set(selection.map(function(o){return o.device})).size>1&&selection.every(displaySummaryOption))groups=[{device:null,options:selection}]; // Share one scan for bounded selections spanning multiple devices.
  drawLoggedTrend(selection);const hasPreview=selection.some(o=>trendData[o.id]?.length);showHistoryProgress(!hasPreview); // Keep the existing day on screen while adding fine points.
  if(q("#chartStatus"))q("#chartStatus").textContent=hasPreview?'':'Loading recorded samples...';
  for(var group of groups){
    if(generation!==trendRequest||page!=="history"||historyTab!=="trends")return;
    var params=new URLSearchParams();if(group.device===null)params.set("pairs",JSON.stringify(group.options.map(function(o){return {device:o.device,metric:o.metric}})));else{params.set("metric",group.options.map(function(o){return o.metric}).join(','));params.set("device",group.device)}if(start!==null){params.set("from",start);params.set("to",end)} // Request exact pairs together while retaining single-device caching.
    try{
      var values=await requestDisplayHistoryRows(params,controller.signal,function(partial){ // Draw available selected records without marking the scan complete.
        if(generation!==trendRequest||page!=="history"||historyTab!=="trends"||controller.signal.aborted)return; // Ignore data from an abandoned selection.
        var partialByPair=new Map();partial.forEach(function(point){var pair=JSON.stringify([point.device||group.device,point.metric]),bucket=partialByPair.get(pair);if(!bucket){bucket=[];partialByPair.set(pair,bucket)}bucket.push(point)}); // Preserve exact device and metric identity.
        group.options.forEach(function(option){var bucket=partialByPair.get(JSON.stringify([option.device,option.metric]));if(bucket&&(!trendZoom||bucket.some(function(point){return historyFinite(point.epoch)&&Number(point.epoch)>=trendZoom[0]&&Number(point.epoch)<=trendZoom[1]})))trendData[option.id]=bucket.slice()}); // Preserve a zoomed graph until provisional samples reach its visible time window.
        drawLoggedTrend(selection); // Keep the loading state until the complete result arrives.
      },group.options,null,force);
      if(generation!==trendRequest||page!=="history"||historyTab!=="trends")return;
      var valuesByMetric=new Map();values.forEach(function(point){var key=JSON.stringify([point.device||group.device,point.metric]),bucket=valuesByMetric.get(key);if(!bucket){bucket=[];valuesByMetric.set(key,bucket)}bucket.push(point)}); // Index points by both exact device and metric.
      group.options.forEach(function(option){trendData[option.id]=(valuesByMetric.get(JSON.stringify([option.device,option.metric]))||[]).slice();trendData[option.id]._summary=values._summary===true;trendData[option.id]._bounds=bounds||[0,end];if(values._earliest){trendData[option.id]._earliest=values._earliest;trendData[option.id]._bounds=[values._earliest,end]}trendData[option.id]._storage=historyDisplayIdentity();obsHistoryPending.delete(option.id);obsHistoryErrors.delete(option.id)}); // Keep same-name metrics from different devices independent.
    }catch(error){failed=true;group.options.forEach(function(o){obsHistoryPending.delete(o.id);obsHistoryErrors.set(o.id,error.message||'History read failed')})}
    if(generation!==trendRequest||page!=="history"||historyTab!=="trends")return;
    drawLoggedTrend(selection);
  }
  trendFetchController=null;showHistoryProgress(false); // Clear feedback only for the completed generation.
  var missing=selection.filter(function(o){return !(trendData[o.id]||[]).length}).map(function(o){return o.label+" - no samples"});
  const incomplete=selection.some(o=>trendData[o.id]&&trendData[o.id]._earliest); // Earlier and interior archives may finish after the visible traces arrive.
  completedTrendStatus=failed?"Some readings could not load. Load history to retry.":incomplete?"Some readings are still loading.":missing.length?missing.join(" | "):"History loaded"; // An unfinished read cannot prove an empty channel.
  if(!failed&&!incomplete){completedTrendKey=key;completedTrendAt=Date.now()}else completedTrendKey=''; // Keep the visible measurements but recheck missing periods on the next visit.
  var exp=q('#exportTrend');if(exp)exp.disabled=failed||!selection.some(function(o){return (trendData[o.id]||[]).length||(trendData[o.id]||[])._summary===true}); // Only export a completed chart.
  if(q("#chartStatus"))q("#chartStatus").textContent=completedTrendStatus;
}
var dayEvidenceController=null; // Keep at most one user-initiated inspection active across changes of date or tab.
function bindDayEvidence(root){ // Bind the installed day details after initial display or a day selection.
  root.querySelectorAll('[data-day-evidence]').forEach(function(button){button.onclick=function(){void inspectDayEvidence(button);};}); // Read only on explicit inspection.
}
async function inspectDayEvidence(button){ // Inspect a selected charger's recorded PV samples and its timestamped fault transitions.
  if(dayEvidenceController)dayEvidenceController.abort();var controller=new AbortController();dayEvidenceController=controller; // Release a previous inspection before starting another.
  var id=button.dataset.dayEvidence,day=Number(button.dataset.day),end=Math.min(day+86399,Math.floor(Date.now()/1000)),out=button.nextElementSibling; // Keep query bounds specific to this day and charger.
  button.disabled=true;out.textContent='Loading recorded samples…'; // Keep the selection and chart in place.
  try{ // Query both PV measurements together on the existing SD History path.
    var points=PREVIEW?[]:await requestHistoryRows(new URLSearchParams({device:id,metric:'pv_power,maximum_power_today',from:String(day),to:String(end)}),controller.signal); // Preview never contacts real equipment.
    var peaks={};points.forEach(function(p){if(p.device!==id||!historyPointValid(p)||p.epoch<day||p.epoch>end)return;var v=Number(p.value);if(v>=0&&(!historyFinite(peaks[p.metric])||v>peaks[p.metric]))peaks[p.metric]=v;}); // Ignore stale readings and avoid substituting output watts for PV watts.
    if(controller.signal.aborted||!out.isConnected)return;out.innerHTML=row('Highest PV sample',historyFinite(peaks.pv_power)?number(peaks.pv_power,0,' W'):'Unavailable')+row('Charger daily peak',historyFinite(peaks.maximum_power_today)?number(peaks.maximum_power_today,0,' W'):'Unavailable'); // Label measured and charger-native peaks independently.
    if(button.dataset.faults==='yes'&&!PREVIEW){var log=document.createElement('div'),more=document.createElement('button');more.type='button';more.className='action';more.textContent='Find recorded faults';out.append(log,more);var cursor=null,count=0; // Search separate event pages only when the selected day recorded a fault.
      more.onclick=async function(){more.disabled=true;more.textContent='Reading events…';try{ // Keep each operator-triggered scan bounded.
        for(var n=0;n<4;n++){if(!more.isConnected)return;var params=new URLSearchParams({limit:'50'});if(cursor){params.set('path',cursor.path);params.set('before',cursor.before);params.set('generation',cursor.generation);} // Continue from the last page rather than scanning it again.
          var response=await fetchWithTimeout('/api/v1/history/events?'+params,{cache:'no-store'},5000);if(!response.ok)throw Error();var batch=await response.json();if(!Array.isArray(batch.events)||batch.error||batch.available===false)throw Error(); // Preserve a read failure as a retryable result.
          var older=false;batch.events.forEach(function(e){var stamp=Number(e.epoch);if(stamp>0&&stamp<day)older=true;if(e.source===id&&stamp>=day&&stamp<=end&&/fault/i.test(e.message||'')){var line=document.createElement('p');line.textContent=historyTime(stamp)+' · '+e.message;log.appendChild(line);count++;}}); // Show the recorded time and message of this equipment only.
          if(older||!batch.has_more){more.hidden=true;if(!count)log.textContent='No matching fault details in the retained events.';return;} // Distinguish missing event detail from a zero daily count.
          cursor={path:batch.next_path,before:batch.next_before,generation:batch.next_generation}; // Continue through older retained event pages.
        }more.textContent='Search older events'; // Long logs stay under operator control.
      }catch(error){more.textContent='Retry event search';}finally{more.disabled=false;}}; // Keep successful earlier pages visible after a read error.
    }
  }catch(error){if(!controller.signal.aborted&&out.isConnected)out.textContent='Could not load samples. Try again.';}finally{button.disabled=false;if(dayEvidenceController===controller)dayEvidenceController=null;} // Release busy state on success, failure or cancellation.
}
function selectDailyHistoryDay(epoch,trigger){
 var graphs=Array.from(document.querySelectorAll('[data-history-scope]')),anchor=trigger&&trigger.closest?trigger.closest('[data-history-scope]'):graphs[0],top=anchor?anchor.getBoundingClientRect().top:0,root=document.scrollingElement||document.documentElement,oldBehavior=document.documentElement.style.scrollBehavior;
 if(dayEvidenceController)dayEvidenceController.abort();selectedDailyEpoch=Number(epoch)||0; // Cancel a read for the previously selected day.
 if(page==='history'&&historyTab==='daily')void loadBatteryCycleHistory();
 if(!graphs.length){render();return}
 document.documentElement.style.scrollBehavior='auto';
 try{
  var fleet=dailyGroups('all').find(function(day){return day.epoch===selectedDailyEpoch});if(!fleet)return; // Reject dates outside the recorded period.
  graphs.forEach(function(graph){ // Update the two selection marks and details without rebuilding every bar in the period.
    var scope=graph.dataset.historyScope,day=scope==='all'?fleet:dailyGroups(scope).find(function(d){return d.epoch===selectedDailyEpoch})||{epoch:fleet.epoch,utc_offset_minutes:fleet.utc_offset_minutes,rows:[],partial:true,yield_kwh:null}; // Preserve missing-device days on the shared time axis.
    var previous=graph.querySelector('.daily-column.on'),next=graph.querySelector('[data-history-day="'+selectedDailyEpoch+'"]'); // Find the two affected bars.
    if(previous&&previous!==next){previous.classList.remove('on');previous.setAttribute('aria-pressed','false');} // Clear the previous selection.
    if(next){next.classList.add('on');next.setAttribute('aria-pressed','true');} // Announce the selected day to keyboard and touch users.
    var cycleNote=graph.querySelector('[data-cycle-status-day]');if(cycleNote){cycleNote.dataset.cycleStatusDay=String(day.epoch);cycleNote.textContent=dailyCycleLoading?'Loading charge cycles…':dailyCycleError?'Charge cycles unavailable':''} // Retarget the cycle message when the user selects a different day.
    graph.querySelector('.daily-day-heading').innerHTML=dailyDayHeading(day);graph.querySelector('.daily-detail-grid').innerHTML=dailyDayDetails(day);bindDayEvidence(graph); // Refresh only the selected day's data.
  }); // Keep all other chart elements and scroll positions intact.
  if(trigger&&anchor){var details=anchor.querySelector('.daily-details');if(details)details.open=true} // A deliberate day selection reveals its readings in that graph.
  if(anchor&&root)root.scrollTop+=anchor.getBoundingClientRect().top-top;
 }finally{document.documentElement.style.scrollBehavior=oldBehavior}
}
function dailyDayStep(direction){var list=dailyGroups(historySolarScope);if(!list.length)return;var current=selectedDailyEpoch||list[list.length-1].epoch,index=list.findIndex(function(d){return d.epoch===current});if(index<0)index=direction<0?list.length:0;var next=list[Math.max(0,Math.min(list.length-1,index+direction))];if(next){selectDailyHistoryDay(next.epoch)}}
function bindHistoryControls(){ // Attach actions only to the visible History panel.
  queueMicrotask(function(){if(page==="history")solsticeHistoryChoices()}); // Enhance controls after their values and handlers are restored.
  bindDayEvidence(document); // Attach requested sample reads to the current equipment detail buttons.
  var expand=q('#expandHistory'),dialog=q('#expandedHistory'),compact=q('#compactHistory'); // Bind the current chart presentation.
  if(historyExpanded&&dialog&&!dialog.open){dialog.showModal();dialog.oncancel=function(event){event.preventDefault();historyExpanded=false;render();var back=q('#expandHistory');if(back)back.focus();};} // Restore reading position and keyboard access after Escape.
  if(expand)expand.onclick=function(){historyExpanded=!historyExpanded;render();var button=q('#expandHistory');if(button)button.focus();}; // The same button enters and exits the expanded chart.
  if(compact)compact.onclick=function(){ // Switch scale without fetching the same day records again.
    dailyCompact=!dailyCompact; // Keep the selected spacing on data refresh and on chart expansion.
    document.querySelectorAll('#historyContent .history-graphs').forEach(function(charts){ // Update every charger graph and the total together.
      charts.classList.toggle('daily-compact',dailyCompact); // Keep the same DOM buttons and selected samples.
      if(!dailyCompact)charts.querySelectorAll('.daily-chart').forEach(function(plot){var day=plot.querySelector('.daily-column.on');if(day){var target=day.getBoundingClientRect(),area=plot.getBoundingClientRect();plot.scrollLeft+=target.left-area.left+(target.width-plot.clientWidth)/2}}); // Reveal the selected day when returning to scrollable spacing without moving the page.
    });
    compact.setAttribute('aria-pressed',String(dailyCompact));compact.textContent=dailyCompact?'Actual spacing':'Fit to screen'; // Keep the button name and state current.
  };
  var reset=q('#solarPeriodReset');if(reset)reset.onclick=async function(){ // The owner intentionally starts a period for every recorded solar charger.
    if(!window.confirm('Start a new solar period for all chargers? Lifetime totals and recorded days are preserved.'))return; // Protect accidental taps.
    reset.disabled=true;try{if(PREVIEW){var c=state.energy_counters;if(c){c.solar_period_base_wh=Object.assign({},c.solar_by_id_wh);if(mock.energy_counters)mock.energy_counters.solar_period_base_wh=c.solar_period_base_wh}render()}else{await dispatchCommand('solar_history','start_period','confirm');await refresh();render()}}catch(e){notify(e.message)}finally{reset.disabled=false} // Show the stored result.
  };
  var date=q('#trendDate'),rangeControl=q('#historyRange'),today=new Date((Date.now()-21600000)).toISOString().slice(0,10); // Work in Solstice local calendar days.
  function chooseDay(value){trendDate=value;trendZoom=null;trendData={};loadTrendData(true)} // Clear data from the old selection before changing range.
  if(date){date.max=today;date.value=trendDate;date.onchange=function(){if(date.validity.valid)chooseDay(date.value)}} // Native calendar excludes future records.
  if(rangeControl)rangeControl.onchange=function(){chooseHistoryPeriod(rangeControl.value);loadTrendData(false)}; // Selecting a rolling range exits the calendar.
  ['trendPrevious','trendNext'].forEach(function(id,index){var b=q('#'+id);if(!b)return;b.disabled=Boolean(index&&(!trendDate||trendDate>=today));b.onclick=function(){var t=Date.parse((trendDate||today)+'T06:00:00Z')+(index?86400000:-86400000);chooseDay(new Date(t).toISOString().slice(0,10))}}); // Navigate adjacent recorded days.
  var exportChart=q('#exportTrend');if(exportChart)exportChart.onclick=function(){void readExactChart('trendChart',historySelection(trendOptions()),trendData,exportChart,true)}; // Fetch original readings only on explicit export.
  bindEquipmentControls();bindObsidianHistoryNavigation();bindObsidianDailyBars();
  const erase=q('#historyClearAction');if(erase)erase.onclick=clearHistoryFromDashboard; // Bind the single History action alongside ordinary chart controls.
  var retry=q('#retryDailyHistory');
  if(retry)retry.onclick=function(){retry.disabled=true;retry.textContent='Loading...';void loadDailyHistory(true)};
  var primary=q("#historyPrimary"),comparison=q("#historyComparison"),range=q("#historyRange"),apply=q("#historyApply"),clear=q("#historyClear"),add=q("#historyAdd");
  if(apply)apply.onclick=function(){selectedHistoryMetrics=[primary&&primary.value,comparison&&comparison.value].filter(Boolean).filter(function(id,index,list){return list.indexOf(id)===index});selectedHistoryMetric=selectedHistoryMetrics[0]||"";historyRange=range&&range.value||historyRange;trendZoom=null;trendData={};loadTrendData(true)};
  if(add)add.onclick=function(){var id=comparison&&comparison.value;if(id){selectedHistoryMetrics=Array.from(new Set((selectedHistoryMetrics||[]).concat(id)));trendZoom=null;loadTrendData()}};
  if(clear)clear.onclick=function(){selectedHistoryMetrics=primary&&primary.value?[primary.value]:[];selectedHistoryMetric=selectedHistoryMetrics[0]||"";trendZoom=null;trendData={};if(comparison)comparison.value="";loadTrendData()};
  var totalsDay=q("#dailyTotalsDay");if(totalsDay)totalsDay.onchange=function(){selectedDailyEpoch=Number(totalsDay.value);render()};
  document.querySelectorAll('[data-chart-charger]').forEach(function(button){ // Make the legend a direct one-tap filter.
    button.onclick=function(){ // Use the existing scope change path for both views.
      var id=button.dataset.chartCharger;solarScope.value=solarScope.value===id?'all':id; // Repeat the active choice to show the entire fleet.
      solarScope.dispatchEvent(new Event('change',{bubbles:true})); // Reuse already loaded days on the Energy page.
    }; // Only the legend owns this action.
  }); // The native control and buttons share the same recorded IDs.
  var solarScope=q("#historySolarScope"),dailyRange=q("#dailyHistoryRange");if(solarScope)solarScope.onchange=function(){historySolarScope=solarScope.value;selectedDailyEpoch=0;obsDailyBucket=null;render()};if(dailyRange){dailyRange.value=dailyHistoryRange;dailyRange.onchange=function(){chooseHistoryPeriod(dailyRange.value);render()}};
  var dailyPrevious=q("#dailyPrevious"),dailyNext=q("#dailyNext");if(dailyPrevious)dailyPrevious.onclick=function(){dailyDayStep(-1)};if(dailyNext)dailyNext.onclick=function(){dailyDayStep(1)};
  document.querySelectorAll("[data-history-day]").forEach(function(el){el.onclick=function(){selectDailyHistoryDay(el.dataset.historyDay,el)}});
  document.querySelectorAll("[data-history-tab]").forEach(function(el){el.onclick=function(){historyTab=el.dataset.historyTab;render();if(historyTab==="daily"||historyTab==="totals")loadDailyHistory()}});
}
