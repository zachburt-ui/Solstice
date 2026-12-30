/* Dedicated page history: History follows its period. Equipment summaries keep the latest week. */
var pageCharts={battery:{at:0,busy:false,rows:[],events:[],error:'',rangeStart:0,retryAt:0,retried:false,verifiedWindow:null},controllers:{at:0,busy:false,rows:[],daily:[],error:'',rangeStart:0,retryAt:0,retried:false}}, pageChartRequest=null;
function pageChartRange(tab){ // Match the selected solar calendar only on the History summary.
 var now=Math.floor(Date.now()/1000),today=historyDayStart(now); // Anchor each reporting date to the controller's offset.
 var daily=page==='history'&&historyTab==='daily'&&tab!=='controllers'; // A background week must never replace an open long chart.
 return [daily?conceptPeriodDays().start:today-6*86400,now]; // Other tabs show a week regardless of the last History selection.
} // Include the latest complete recorded sample, not merely the preceding minute.
function pageChartTarget(){return page==='history'&&historyTab==='daily'&&dailyHistoryRange!=='24h'?'battery':page==='battery'||page==='controllers'?page:null} // One shared Battery read across the two destinations.
function pageChartVisible(tab){return pageChartTarget()===tab} // A background preload is not a visible error notification.
function pageChartPoints(rows,device,metric){return rows.filter(function(p){return p.device===device&&p.metric===metric&&historyPointValid(p)}).sort(function(a,b){return a.epoch-b.epoch})}
function batteryLevelOption(){ // Read the level from the selected bank instrument only.
 var d=configuredBankMonitor();if(!d||settings&&settings.battery_monitor_id==='voltage_only')return null; // A voltage sensor cannot supply a percentage.
 return metricOption(d.id,d.type==='SmartShunt'?'bank_soc':'soc','Battery level','%'); // Keep the logger's actual equipment ID.
} // End battery level selection.
function bankChartIdentity(){ // A changed address or measurement purpose retires the previous view.
 var d=configuredBankMonitor();return JSON.stringify([d&&d.id,d&&d.address,d&&d.role,settings&&settings.battery_monitor_id]); // Include explicit voltage-only selection.
} // End meter identity.
function bankChartCache(){ // Discard only the old battery view when changing instruments.
 var cache=pageCharts.battery,key=bankChartIdentity(); // Never invalidate unrelated solar history.
 if(cache.bankKey!==undefined&&cache.bankKey!==key){ // Release requests attached to the former instrument.
  if(cache.owner)cache.owner.abort(); // A late response cannot paint a replacement meter.
  cache=pageCharts.battery={at:0,busy:false,rows:[],events:[],error:'',rangeStart:0,retryAt:0,retried:false,verifiedWindow:null}; // Discard old range coverage and partial progress.
 } // End invalidation.
 cache.bankKey=key;return cache; // Retain every range while the source is unchanged.
} // End meter-specific calendar cache.
function batteryPageOptions(){ // A bank shunt has no individual cell voltages.
 var level=batteryLevelOption(),options=level?[level]:[]; // Start with the chosen monitor when level is available.
 var source=configuredBankMonitor();if(source&&source.type==='JBD')options.push(metricOption(source.id,'cell_delta','Cell spread','mV')); // Cell measurements still belong to the BMS.
 return options; // Preserve the meter ID when the two signals come from different instruments.
} // End active battery measurements.
function validBatteryPageRow(p){return p&&((p.metric==='soc'&&p.device===batteryLevelOption()?.device)||(p.metric==='cell_delta'&&p.device===configuredBankMonitor()?.id&&configuredBankMonitor().type==='JBD'))&&historyPointValid(p)&&(['fresh','measured'].includes(p.quality)||p.plotSummary&&p.quality==='summary'||(PREVIEW&&p.quality==='simulated'))&&((p.metric==='soc'&&p.unit==='%'&&Number(p.value)>=0&&Number(p.value)<=100)||(p.metric==='cell_delta'&&p.unit==='mV'&&Number(p.value)>=0))} // Missing and invalid readings are not daily zeroes.
function batteryDayReducer(range){var days=new Map();return {add:function(p){if(!validBatteryPageRow(p)||Number(p.epoch)<range[0]||Number(p.epoch)>range[1])return;var key=historyDayStart(Number(p.epoch)),day=days.get(key)||{};if(p.metric==='soc'){if(!day.soc||Number(p.epoch)>=Number(day.soc.epoch))day.soc=p}else if(!day.spread||Number(p.value)>Number(day.spread.value))day.spread=p;days.set(key,day)},result:function(){return Array.from(days.values()).flatMap(function(day){return [day.soc,day.spread].filter(Boolean)})}}} // The compressed and checked-page paths use the same measured daily representatives.
function reduceBatteryPageRows(rows,range){var reducer=batteryDayReducer(range);rows.forEach(reducer.add);return reducer.result()}
var readyBatteryWeek=null; // Retain the actual level and spread together, independently of the selected calendar.
async function currentBatteryWeek(params,signal,force){ // Share the prepared week between the Battery and Energy views.
 var identity=historyDisplayIdentity(),key=JSON.stringify([identity,params.get('from'),Math.floor(Date.now()/60000)]); // Never cross a card replacement, reporting day or sample minute.
 if(!identity)return requestExactHistoryPages(params,signal,null,true); // Anonymous responses belong to one caller only.
 var task=readyBatteryWeek; // A period change may reuse a request that is still in flight.
 if(!task||task.key!==key||force||task.controller.signal.aborted){ // A new minute can contain a newer level.
  task=readyBatteryWeek={key:key,users:0,controller:new AbortController(),complete:false}; // Keep one transport owner across subscribers.
  task.result=requestExactHistoryPages(params,task.controller.signal,null,true).then(function(rows){task.complete=true;return rows}).catch(function(error){if(readyBatteryWeek===task)readyBatteryWeek=null;throw error}); // Never retain a rejected response.
 } // A complete result is shared until the next logged minute.
 var attached=true;task.users++; // A chart can be replaced before its read resolves.
 function leave(){ // Give a same-turn range change the opportunity to adopt the read.
  if(!attached)return;attached=false;task.users--; // Each subscriber leaves exactly once.
  if(!task.users&&!task.complete)queueMicrotask(function(){if(!task.users&&!task.complete)task.controller.abort()}); // Commands cancel any truly abandoned work.
 } // A new viewer owns its own cancellation signal.
 signal.addEventListener('abort',leave,{once:true});if(signal.aborted)leave(); // Cover cancellation before attachment.
 try{var rows=await task.result;if(signal.aborted||identity!==historyDisplayIdentity())throw Error('History request cancelled');return rows.slice()} // Keep the shared response immutable.
 finally{signal.removeEventListener('abort',leave);leave()} // Release this subscriber on success or failure.
} // End live week reuse.
async function prepareBatteryCalendar(identity,eligible){ // Extend the shared daily endpoint cache in the controller's supported 90-day windows.
 if(!batteryLevelOption())return true; // Voltage-only setups have no battery level calendar.
 var cache=bankChartCache(),now=Math.floor(Date.now()/1000),today=historyDayStart(now); // Do not replace a visible chart or its selected range.
 var first=today-89*86400,dates=dashboardDailyCache.get('0|true'); // Cover the common calendar choices before the longer archive.
 if(dates&&dates.rows.length)first=dates.rows.reduce(function(start,row){return Number(row.epoch)>0?Math.min(start,historyDayStart(row.epoch)):start},first); // Do not read years of empty days.
 while(eligible()&&identity===historyDisplayIdentity()&&!pendingDashboardPlot){ // Admit only one background reader at a time.
  var calendar=cache.calendar,prior=calendar&&calendar.identity===identity&&calendar.end<=now&&historyDayStart(calendar.end)===today?calendar.start:today-6*86400; // Preserve a verified week or larger calendar.
  if(prior<=first&&calendar&&now-calendar.end<240)return true; // Previously prepared dates need no further queries.
  var start=prior<=first?prior:Math.max(first,prior-90*86400),active={controller:new AbortController(),visible:false,identity:identity,key:'calendar'}; // Limit each extension to one closed-day page.
  pendingDashboardPlot=active; // Let a command or manual chart release the worker.
  try{ // Keep the partial month separate until it is verified.
   var rows=await readBatteryPageRows([start,now],active.controller.signal,null,calendar,identity,true,false); // Request only days before the cache boundary.
   if(active.controller.signal.aborted||identity!==historyDisplayIdentity()||cache!==bankChartCache()||cache.calendar!==calendar)return false; // Never overwrite a later visible chart.
   cache.calendar={identity:identity,start:start,end:now,rows:rows}; // Daily levels are independent of the visible cell spread series.
  }catch(error){return false} // Resume unfinished calendar work on the next refresh.
  finally{if(pendingDashboardPlot===active)pendingDashboardPlot=null} // Release the reader before extending another block.
 } // Stop after a command, storage change or foreground request.
 return false; // Continue the remaining days when quiet again.
} // Closed days remain available across period changes.
async function readBatteryPageRows(range,signal,progress,calendar,identity,liveWeek,force){ // Extend a verified reporting calendar, newest readings first. // Reduce longer periods server-side without sending minute samples.
 var level=batteryLevelOption(); // Reserve the dedicated week reducer for its native BMS stream.
 if(!level||level.device!=='jbd'){ // Read other bank instruments from the shared prepared History cache.
  var signals=range[1]-range[0]>=7*86400?(level?[level]:[]):batteryPageOptions(); // Long calendars show only level.
  if(!signals.length)return []; // Never request all equipment for an empty selection.
  var query=new URLSearchParams({from:String(range[0]),to:String(range[1]),pairs:JSON.stringify(signals.map(o=>({device:o.device,metric:o.metric})))}); // Query only requested pairs.
  var sampleRows=await requestDisplayHistoryRows(query,signal,null,signals,null,force,true); // Reuse the same plot blocks as Trends.
  if(signal.aborted)throw Error('History request cancelled'); // A new selection supersedes these results.
  return sampleRows.map(function(p){ // Keep each day's final real value and maximum cell spread.
   var spread=p.metric==='cell_delta'; // Cell spread always belongs to the BMS.
   return Object.assign({},p,{metric:spread?'cell_delta':'soc',epoch:p.plotSummary?p.lastEpoch:p.epoch,value:p.plotSummary?(spread?p.max:p.lastValue):p.value}); // Keep original records and their quality unchanged.
  }); // End representative selection.
 } // End alternate meter read.
 if(range[1]-range[0]>=7*86400){ // Preserve the combined level and spread path for one week.
  var rows=[],stop=range[1],today=historyDayStart(stop); // Freeze the end time across all pages.
  if(calendar&&identity&&calendar.identity===identity&&calendar.end<=stop&&historyDayStart(calendar.end)===today){ // Exclude a replaced card, restart, clock reversal or date change.
   var covered=Math.max(range[0],calendar.start); // Intersect the new period with the verified calendar.
   rows=calendar.rows.filter(function(p){return p.metric==='soc'&&p.epoch>=covered&&p.epoch<=stop}); // Render real values now, even when the card is busy.
   if(progress&&covered>range[0])progress(rows,covered); // Never block the first visible data on a new read.
   if(stop-calendar.end>=60){ // The logged series advances once a minute.
    var week=await readBatteryPageRows([today-6*86400,stop],signal,null,null,null,liveWeek,force); // Use the ready response only for a stale open day.
    if(signal.aborted)throw Error('History request cancelled'); // Do not merge a superseded selection.
    rows=rows.filter(function(p){return p.epoch<today}).concat(week.filter(function(p){return p.metric==='soc'&&p.epoch>=today})); // Keep every verified closed date.
   }
   stop=covered-1; // Request the missing prefix once.
  }
  if(liveWeek&&state&&state.history_queries&&state.history_queries.battery_week&&stop>=today-6*86400){ // A cold long request straddles two separately prepared calendars.
   var weekStart=today-6*86400; // The older calendar ends one second before the live week.
   var recent=await readBatteryPageRows([weekStart,range[1]],signal,null,null,null,true,force); // Use the ready week even after a direct visit to 30D or Year.
   if(signal.aborted)throw Error('History request cancelled'); // Never publish results after a period change.
   rows=recent.filter(function(p){return p.metric==='soc'&&p.epoch>=weekStart&&p.epoch<=range[1]}); // Remove spread records and future measurements from daily levels.
   if(progress)progress(rows,weekStart); // Show the measured week while the controller supplies older dates.
   stop=weekStart-1; // Every subsequent request now fits the prepared closed calendar.
  } // Historical queries and verified warm ranges keep their existing bounds.
  while(stop>=range[0]){ // One response covers up to ninety complete reporting dates.
   var start=Math.max(range[0],historyDayStart(stop)-89*86400); // Keep page boundaries at local midnight.
   var query=new URLSearchParams({device:'jbd',metric:'soc',from:String(start),to:String(stop)}); // Only level appears here.
   var chunk=await requestExactHistoryPages(query,signal,null,'battery-levels'); // Use the same checked CSV transport as the week.
   if(signal.aborted)throw Error('History request cancelled'); // Never publish abandoned pages.
   rows=chunk.concat(rows);stop=start-1; // Prepend older dates without counting midnight twice.
   if(progress&&stop>=range[0])progress(rows,start); // Partial coverage is visible but never cached as complete.
  } // All selected dates have been checked.
  return rows; // Preserve original epochs and quality.
 } // The seven-day path also serves the Battery tab.
 var params=new URLSearchParams({device:'jbd',metric:'soc,cell_delta',from:String(range[0]),to:String(range[1])}),capabilities=state&&state.history_queries||{}; // Use the existing documented source identities.
 if(capabilities.battery_days&&capabilities.exact_pages){
  // Avoid scanning the original multi-device CSV just to produce fourteen daily points when its selected identity frames already exist.
  // The index readiness flag is advisory and may be stale after entering History (live polling stops there).
   if(capabilities.battery_week){ // Only live graphs request the controller’s complete reporting week.
    if(liveWeek){ // Do not invalidate six closed dates when a sample arrives during transit.
     var day=historyDayStart(range[1]); // Keep the original day even across midnight.
     params.set('from',String(day-6*86400));params.set('to',String(day+86399)); // Match the indexed calendar exactly.
    } // An explicit historical cutoff stays exact.
    var reply=liveWeek?await currentBatteryWeek(params,signal,force):await requestExactHistoryPages(params,signal,null,true); // Read both daily measurements in a single response.
    if(!liveWeek)return reply; // Preserve the caller's explicit time bounds.
    var visible=Math.min(day+86399,Math.floor(Date.now()/1000)); // Include a new reading through arrival time only.
    return reply.filter(function(row){return row.epoch>=range[0]&&row.epoch<=visible}); // Exclude any dates already held by a recent refresh.
   } // Continue to support devices without the weekly capability.
  try{var indexed=await requestBrowserHistoryRows(params,signal,null,batteryDayReducer(range));if(indexed!==null)return indexed}catch(error){if(signal.aborted)throw error} // Do not gate a current server-side index on a possibly stale browser snapshot.
  return requestExactHistoryPages(params,signal,null,true); // If coverage is not prepared, perform one complete verified reduction; never label a partial result complete.
 }
 return requestHistoryRows(params,signal); // An older installed firmware uses the proven detailed reader.
}
// Refresh only the recent reporting days after a complete seven-day read. Storage/boot identity,
// explicit refresh and clock reversal always require a new complete verified window.
function batteryPageReadWindow(cache,range,identity,force){
 var saved=cache.verifiedWindow,tail=Math.max(range[0],historyDayStart(range[1])-86400);
 return !force&&identity&&saved&&saved.identity===identity&&saved.start===range[0]&&saved.end<=range[1]&&saved.end>=tail?[tail,range[1]]:range;
}
function retryPageCharts(tab){var cache=pageCharts[tab];if(!cache||cache.busy)return;cache.error='';cache.retryAt=0;cache.retried=false;cache.at=0;void loadPageCharts(tab,false,true);if(pageChartVisible(tab))render()} // A failed request never becomes a successful ten-minute cache entry.
async function loadPageCharts(requestedTab,background,force){
 var tab=requestedTab||pageChartTarget(),cache=tab==='battery'?bankChartCache():pageCharts[tab];if(!cache||!availableDeviceRegistry()||controlCommandPending||firmwareUpload.active||document.hidden||(tab==='battery'&&!batteryPageOptions().length))return; // No history request competes with an operator command or an unconfigured battery.
 if(tab==='battery'&&page==='history'&&historyTab==='daily'&&dailyHistoryRange==='all'&&dailyDataKey!==dailyViewKey()&&dailyFailedKey!==dailyViewKey())return; // Wait for the oldest recorded date only for All.
 var range=pageChartRange(tab),now=range[1],today=historyDayStart(now); // Read the selector before joining any pending request.
 if(cache.busy&&cache.rangeStart===range[0])return cache.promise; // Join an active load for the same selection.
 const saved=cache.calendar; // A complete calendar already includes all its shorter selections.
 if(tab==='battery'&&page==='history'&&!force&&!cache.busy&&cache.rangeStart!==range[0]&&saved&&saved.identity===historyDisplayIdentity()&&saved.start<=range[0]&&saved.end<=now&&historyDayStart(saved.end)===today){ // Use calendar levels only where spread is not required.
  cache.rows=saved.rows.filter(p=>p.epoch>=range[0]&&p.epoch<=now);cache.rangeStart=range[0];cache.at=saved.end*1000;cache.error='';cache.verifiedWindow=null; // Keep the complete calendar available for Back.
  if(pageChartVisible(tab))render();return; // The next normal refresh updates today's record.
 } // Share only the exact period in flight.
 if(cache.busy){if(background)return;cancelPageCharts()} // A foreground period change supersedes the old chart.
 if(cache.rangeStart!==range[0]){cache.rows=[];if(tab==='battery')cache.verifiedWindow=null;if(tab==='controllers')cache.daily=[];cache.at=0;cache.error='';cache.retryAt=0;cache.retried=false;cache.rangeStart=range[0]} // Never reuse yesterday's window after midnight.
 if(!force&&((cache.at&&Date.now()-cache.at<600000)||Date.now()<cache.retryAt))return; // Only a complete successful response earns the normal cache lifetime.
 if(pageChartRequest){
  if(background)return;
  if(tab==='controllers'&&pageChartRequest.solsticeTab==='battery'){
   if(!cache.daily.length&&!cache.dailyPending){cache.dailyPending=true;var captureRange=range[0],captureIdentity=historyDisplayIdentity();void readDashboardDaily(7,false).then(function(rows){if(cache.rangeStart===captureRange&&historyDisplayIdentity()===captureIdentity)cache.daily=rows}).catch(function(){}).finally(function(){cache.dailyPending=false;if(pageChartVisible(tab)&&cache.daily.length)render()})}
   return; // Daily production can paint immediately; finish the shared battery scan before opening another trend job.
  }
  cancelPageCharts();
 } // A foreground destination has priority over unrelated preload work.
 if(!background&&typeof stopDashboardPlot==='function')stopDashboardPlot(tab==='controllers'||tab==='battery'&&page==='history'&&historyTab==='daily'); // A new visible chart lacking prepared data takes the reader.
 if(tab==='battery'&&force)cache.calendar=null; // Refresh explicitly requests a fresh read of the entire range.
 var abort=new AbortController();pageChartRequest=abort;abort.solsticeTab=tab;abort.background=!!background;cache.busy=true;cache.owner=abort;cache.coveredStart=0;cache.error='';
 cache.promise=(async function(){try{
 if(tab==='battery'){
  var options=batteryPageOptions(),rows;
  if(PREVIEW){rows=options.flatMap(function(o){return previewHistorySamples(o,range).map(function(p){return Object.assign(p,{device:o.device,metric:o.metric,unit:o.unit})})});cache.events=[{epoch:now-3600,source:'Battery',message:'Battery heater active'},{epoch:now-86400,source:'Charging',message:'Charging disconnected'}]}
  else{
   var identity=historyDisplayIdentity(),windowRange=batteryPageReadWindow(cache,range,identity,force);
   rows=await readBatteryPageRows(windowRange,abort.signal,function(partial,start){ // Very long periods can arrive in several responses.
    if(abort.signal.aborted||identity!==historyDisplayIdentity()||cache.owner!==abort)return; // Reject stale callbacks across navigation and reboots.
    cache.rows=partial;cache.coveredStart=start;if(pageChartVisible(tab))render(); // Show exactly which dates are ready.
   },cache.calendar,identity,true,force); // Reuse only a completed selection for the same controller and card.
   if(abort.signal.aborted||identity!==historyDisplayIdentity()||cache!==bankChartCache())return; // Never merge a response across replacement media or reboot.
   if(windowRange[0]>range[0])rows=cache.rows.filter(function(p){return Number(p.epoch)<windowRange[0]}).concat(rows); // Retain only previously verified closed days; replace the recent days with actual readings.
   if(windowRange[1]-windowRange[0]<7*86400)range[1]=Math.min(today+86399,Math.floor(Date.now()/1000)); // Preserve valid samples received during a weekly request.
   cache.verifiedWindow=identity?{identity:identity,start:range[0],end:range[1]}:null; // Only a successfully checked response can advance the window.
  }
  if(abort.signal.aborted)return;cache.coveredStart=0;cache.rows=reduceBatteryPageRows(rows.map(function(p){return Object.assign({},p,{device:p.device||'jbd',metric:p.metric==='bank_soc'?'soc':p.metric})}),range);cache.at=Date.now(); // Publish verified daily data before the independent event request.
  if(!PREVIEW&&identity&&range[1]-range[0]>=6*86400&&(!cache.calendar||cache.calendar.identity!==identity||cache.calendar.start>=range[0]||cache.calendar.end>now||historyDayStart(cache.calendar.end)!==today)){ // Keep the widest completed calendar for this boot, card and day.
   var reused=range[1]-range[0]>=7*86400&&cache.calendar&&cache.calendar.identity===identity&&now>=cache.calendar.end&&now-cache.calendar.end<60&&historyDayStart(cache.calendar.end)===today; // A period change must not make an old sample look newer.
   cache.calendar={identity:identity,start:range[0],end:reused?cache.calendar.end:now,rows:cache.rows}; // Partial or rejected pages never reach this point.
  }
  if(!PREVIEW&&pageChartVisible(tab))render();
  if(!PREVIEW&&page!=='history')try{var ev=await readDashboardRecentEvents();if(!abort.signal.aborted)cache.events=ev.filter(function(e){return /battery|jbd|heater|charg/i.test(String(e.source||'')+' '+String(e.message||''))})}catch(e){/* An events failure cannot invalidate measured battery charts. */}
 }else{
  var ids=installedSolarControllers().map(function(c){return c.id});
  if(PREVIEW){cache.daily=previewDailyRows().filter(function(row){return row.epoch>=range[0]});cache.rows=ids.flatMap(function(id,k){return Array.from({length:25},function(_,i){var ep=today+(now-today)*i/24;return {device:id,metric:'yield',epoch:ep,value:(.3+.12*k)*Math.pow(i/24,1.6),quality:'simulated'}})})}
  else if(typeof preparedHistoryEnabled==='function'&&preparedHistoryEnabled()){ // Solar uses the exact same interval data as the Energy tab.
    cache.daily=await readDashboardDaily(7,force);if(abort.signal.aborted)return; // Weekly production can draw independently.
    if(pageChartVisible(tab))render(); // Keep the week visible while waiting for the rolling counters.
    const intervals=await sharedRollingEnergy(abort.signal,force);if(abort.signal.aborted)return; // Join active reads instead of restarting at midnight.
    cache.rows=intervals.rows.filter(p=>p.bucketStart>=today); // Solar starts at the reporting midnight.
  } // Earlier controllers retain their supported display format.
  else{var dayRows=await readDashboardDaily(7,force);if(abort.signal.aborted)return;cache.daily=dayRows;var allRows=[];if(pageChartVisible(tab))render();var limit=state&&state.history_queries&&Number(state.history_queries.full_resolution_pairs)===16?16:9;for(var i=0;i<ids.length;i+=limit){var group=ids.slice(i,i+limit),p=new URLSearchParams({pairs:JSON.stringify(group.map(function(id){return {device:id,metric:'yield'}})),from:String(today),to:String(now)});var records=await requestDisplayHistoryRows(p,abort.signal,null,null,'yield-plot',force);if(abort.signal.aborted)return;allRows=allRows.concat(records)}cache.rows=allRows} // Keep weekly solar data visible even while today's yield loads.
 }
 if(!abort.signal.aborted){cache.at=Date.now();cache.retryAt=0;cache.retried=false;cache.error=''}
 }catch(e){if(!abort.signal.aborted){cache.error=String(e&&e.message||'History request failed');cache.at=0;cache.retryAt=Date.now()+10000; // A transient transport or storage failure must not poison both graphs for ten minutes.
  if(!cache.retried){cache.retried=true;window.setTimeout(function(){if(pageChartVisible(tab)&&!cache.busy&&!controlCommandPending&&!firmwareUpload.active&&cache.error)void loadPageCharts(tab,false,true)},10000)}else cache.retryAt=Number.POSITIVE_INFINITY; // One automatic retry, then a deliberate Retry action.
 }}finally{if(cache.owner===abort){cache.busy=false;cache.owner=null;cache.promise=null}if(pageChartRequest===abort)pageChartRequest=null;if((pageChartVisible(tab)||(tab==='battery'&&page==='controllers'))&&!controlCommandPending&&!firmwareUpload.active&&!document.hidden)render()}
 })();return cache.promise;
}
function cancelPageCharts(){ // Release the cancelled owner now so another period can start immediately.
 if(!pageChartRequest)return; // No pending series.
 var old=pageChartRequest,cache=pageCharts[old.solsticeTab]; // Only the active owner may clear its own pending state.
 if(cache&&cache.owner===old){cache.busy=false;cache.promise=null;cache.owner=null} // The late finally block must not clear a newer read.
 pageChartRequest=null;old.abort(); // Also stop the previous controller job.
} // An already completed window remains valid. // Abort only the unrelated request; its owner releases server jobs.
function pageChartEmpty(cache){var tab=cache===pageCharts.battery?'battery':'controllers';return '<div class="concept-empty" role="status">'+(cache.busy?'Loading recorded history…':cache.error?'Historical readings unavailable <button type="button" class="action" data-insight-retry="'+tab+'" title="'+escapeHtml(cache.error)+'">Retry</button>':!cache.at?'Loading recorded history…':'No recorded samples for this period')+'</div>'} // Distinguish pending, empty and failed reads, with explicit recovery.
function chartPanel(title,sub,content,metric,extra){return '<section class="concept-card page-insight"><header><div><h3>'+title+'</h3><p>'+sub+'</p></div>'+(metric?'<div class="concept-net"><strong>'+metric+'</strong></div>':'')+'</header>'+content+(extra||'')+'</section>'}
/* Mark measured samples and bridge internal gaps with a separate dashed stroke. */
function insightGraph(id,points,unit,mode,colors,maxOverride){
 var W=360,H=184,L=45,R=12,T=12,B=29,pw=W-L-R,ph=H-T-B;
 var values=points.map(function(p){return p.value}).filter(historyFinite).map(Number);if(!values.length&&!points.some(p=>p.hold))return '';
 var sc=maxOverride?{min:0,max:maxOverride,step:maxOverride/4,ticks:[0,maxOverride/4,maxOverride/2,maxOverride*3/4,maxOverride]}:chartScale(values.concat([0]),true),span=sc.max-sc.min||1;
 var y=function(v){return T+(sc.max-v)/span*ph},x=function(i){return L+(i+.5)*pw/points.length},zero=y(0),svg='<svg class="concept-plot insight-plot" viewBox="0 0 '+W+' '+H+'" role="img" aria-label="'+escapeHtml(id)+'"><defs><linearGradient id="'+id+'-fill" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#29f2bd" stop-opacity=".58"/><stop offset="1" stop-color="#29f2bd" stop-opacity=".02"/></linearGradient>';
 Object.keys(colors||{}).forEach(function(k,i){svg+='<linearGradient id="'+id+'-c'+i+'" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#fff"/><stop offset=".13" stop-color="'+colors[k]+'"/><stop offset=".65" stop-color="'+colors[k]+'"/><stop offset="1" stop-color="'+colors[k]+'" stop-opacity=".48"/></linearGradient>'});svg+='</defs>';
 sc.ticks.forEach(function(v){svg+='<path d="M'+L+' '+y(v)+' H'+(W-R)+'" stroke="currentColor" stroke-opacity="'+(v===0?.45:.19)+'" '+(v===0?'':'stroke-dasharray="3 4"')+'/><text x="'+(L-5)+'" y="'+(y(v)+3)+'" text-anchor="end">'+escapeHtml(axisNumber(v,sc.step))+(v===sc.ticks[sc.ticks.length-1]?' '+unit:'')+'</text>'});
 if(mode==='bars'){var keys=Object.keys(colors),bw=Math.min(35,pw/points.length*.66);points.forEach(function(p,i){if(!historyFinite(p.value))return;var base=0,xx=x(i)-bw/2,hh=Math.max(0,zero-y(p.value));svg+='<defs><clipPath id="'+id+'-clip'+i+'"><rect x="'+xx+'" y="'+y(p.value)+'" width="'+bw+'" height="'+hh+'" rx="4"/></clipPath></defs><g clip-path="url(#'+id+'-clip'+i+')">';keys.forEach(function(k,j){var n=p.parts[k];if(!historyFinite(n)||n<=0)return;svg+='<rect x="'+xx+'" y="'+y(base+n)+'" width="'+bw+'" height="'+(y(base)-y(base+n))+'" fill="url(#'+id+'-c'+j+')"><title>'+escapeHtml(k+' '+number(n,1,' '+unit))+'</title></rect>';base+=n});svg+='</g>'})}
 else{var run=[],prior=null;function finish(){if(!run.length)return;var line=run.map(function(p,i){return (i?'L':'M')+p.x+' '+p.y}).join(' ');if(run.length>1)svg+='<path d="'+line+' L'+run[run.length-1].x+' '+zero+' L'+run[0].x+' '+zero+' Z" fill="url(#'+id+'-fill)"/><path d="'+line+'" fill="none" stroke="#35ffc3" stroke-width="8" stroke-opacity=".17" stroke-linejoin="round"/><path class="insight-line" d="'+line+'" fill="none" stroke="#a3ffe2" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"/>';run.forEach(function(p){svg+='<circle cx="'+p.x+'" cy="'+p.y+'" r="'+(points.length>90?.85:points.length>30?1.35:2.5)+'" fill="#72ffd0" stroke="#e4fff7" stroke-width=".8"><title>'+escapeHtml(p.label+': '+number(p.value,1,' '+unit))+'</title></circle>'});run=[]} // Shade only uninterrupted readings.
  points.forEach(function(p,i){ // Keep missing dates in their original positions.
   if(!historyFinite(p.value)){finish();return} // No point or tooltip during a gap.
   var point={x:x(i),y:y(p.value),value:p.value,label:p.label}; // Use the same scale as the solid line.
   if(prior&&!run.length)svg+='<path class="insight-bridge" d="M'+prior.x+' '+prior.y+' L'+point.x+' '+point.y+'" fill="none" stroke="currentColor" stroke-opacity=".72" stroke-width="1.7" stroke-dasharray="4 3"><title>Estimated between readings</title></path>'; // Interpolate only between observed dates.
   run.push(point);prior=point; // Keep the original value for inspection.
  });finish(); // Draw the pause after the line to preserve contrast.

 } // Bar charts keep missing dates empty.
 points.forEach(function(p,i){if(p.hold)svg+=chargeHoldMarker(x(i),historyFinite(p.value)?Math.max(T+5,y(p.value)-10):zero-11)}); // Draw confirmed pauses on lines and bars without covering the value.
 var step=Math.max(1,Math.ceil(points.length/7));points.forEach(function(p,i){if(i%step===0)svg+='<text x="'+x(i)+'" y="'+(H-8)+'" text-anchor="middle">'+escapeHtml(p.label)+'</text>'});return svg+'</svg>';
}
function pageSevenDays(count){var t=historyDayStart(Date.now()/1000);count=count||7;return Array.from({length:count},function(_,i){var ep=t-(count-1-i)*86400;return {epoch:ep,label:historyDate(ep,-360,true),key:conceptDateKey(ep,-360)}})}
