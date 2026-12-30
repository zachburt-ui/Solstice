var dailyHistoryLoading=false,dailyHistoryLoaded=false,dailyHistoryError=false,dailyDataKey='',dailyLoadingKey='',dailyLoadSequence=0,dailyReadController=null,dailyReadTask=null;
var dailyFailedKey='',eventReadGeneration=0; // Failures and cancellations never acquire the previous data's success key.
var dailyLoadAt=0,dailyCycleChecked={},dailyCycleTriedAt=0;
function dailyViewKey(){return historyTab==='totals'?'totals':'solar|'+dailyHistoryRange}
function selectedCycleDay(){
  var days=dailyGroups(historySolarScope);
  if(!days.length)return 0;
  return days.some(function(d){return d.epoch===selectedDailyEpoch})?selectedDailyEpoch:days[days.length-1].epoch;
}
function cycleCounterDevice(){ // Tie charge cycles to the monitored pack, never to a different battery.
  var source=configuredBatteryDestination(); // Use the same selection as the Battery tab.
  return source&&source.type==='JBD'?source:null; // A bank shunt alone does not supply JBD charge cycles.
} // End cycle-source selection.
var dailyCycleOwner=''; // A source change also invalidates previously stored endpoints.
async function readDailyCycleEndpoints(day,signal){
  var pack=cycleCounterDevice();if(!pack)return []; // Capture its identity before any asynchronous read.
  var end=Math.min(day+86399,Math.floor(Date.now()/1000));
  if(end<day)return [];
  var read=async function(from,to){
    var rows=await requestHistoryRows(new URLSearchParams({device:pack.id,metric:'cycle_count',from:String(from),to:String(to)}),signal);
    return rows.filter(function(p){return p.metric==='cycle_count'&&historyPointValid(p)&&Number(p.epoch)>=from&&Number(p.epoch)<=to}).sort(function(a,b){return a.epoch-b.epoch});
  };
  // One exact query yields both endpoints without repeating the SD scan.
  if(typeof state!=='undefined'&&state&&state.history_queries&&state.history_queries.exact_pages){
    var rows=await read(day,end);
    return rows.length>1?[rows[0],rows[rows.length-1]]:rows;
  }
  // Keep the small-window strategy for old sampled firmware.
  var span=900;
  if(end-day<2*span)return read(day,end);
  var first=await read(day,day+span-1);
  if(!first.length)return read(day,end);
  var last=await read(end-span+1,end);
  return last.length?[first[0],last[last.length-1]]:read(day,end);
}
async function loadBatteryCycleHistory(){
  var day=selectedCycleDay();if(!day)return;
  var pack=cycleCounterDevice(),owner=pack?pack.id+'@'+pack.address:''; // Scope a saved day to the exact battery.
  if(owner!==dailyCycleOwner){dailyCycleChecked={};dailyCycleData=[];dailyCycleOwner=owner;dailyCycleRangeKey='';} // Clear cached results from the previous source.
  var key=owner+'|'+day,nowMs=Date.now();
  if(dailyCycleRangeKey===key&&(dailyCycleLoading||nowMs-dailyCycleTriedAt<60000))return;
  if(dailyCycleChecked[day]&&nowMs-dailyCycleChecked[day]<(day===historyDayStart(nowMs/1000)?60000:3600000)){
    if(dailyCycleController){++dailyCycleRequest;dailyCycleController.abort();dailyCycleController=null}
    dailyCycleRangeKey=key;dailyCycleLoading=false;dailyCycleError='';return;
  }
  dailyCycleTriedAt=nowMs;
  var generation=++dailyCycleRequest;
  if(dailyCycleController)dailyCycleController.abort();
  dailyCycleController=null;
  dailyCycleRangeKey=key;
  if(!pack){dailyCycleData=[];dailyCycleError='No configured battery counter';dailyCycleLoading=false;return}
  dailyCycleRangeKey=key;dailyCycleLoading=true;dailyCycleError='';
  if(PREVIEW){
    var now=Math.floor(Date.now()/86400)*86400+21600;
    dailyCycleData=Array.from({length:112},function(_,i){return{epoch:now-13*86400+i*3*3600,value:12+Math.floor(i/8),unit:'cycles',quality:'simulated'}});
    dailyCycleLoading=false;refreshDailyCycleText(day);return; // Preserve the preview's selected evidence.
  }
  dailyCycleController=new AbortController();
  try{
    var values=await readDailyCycleEndpoints(day,dailyCycleController.signal);
    if(generation!==dailyCycleRequest)return;
    var readings=values.filter(function(p){return p.metric==='cycle_count'&&historyPointValid(p)&&historyDayStart(Number(p.epoch))===day}).sort(function(a,b){return a.epoch-b.epoch});
    dailyCycleData=dailyCycleData.filter(function(p){return historyDayStart(Number(p.epoch))!==day});
    if(readings.length){dailyCycleData.push(readings[0]);if(readings.length>1)dailyCycleData.push(readings[readings.length-1])}
    else dailyCycleError='No retained battery cycle samples';
    dailyCycleChecked[day]=Date.now();
  }catch(error){
    if(generation===dailyCycleRequest)dailyCycleError=error.message||'The retained cycle history could not be loaded';
  }finally{
    if(generation===dailyCycleRequest){dailyCycleTriedAt=Date.now();dailyCycleController=null;dailyCycleLoading=false;refreshDailyCycleText(day)} // Preserve samples and fault details already on screen.
  }
}
var dailyRetryAt=0; // Only an unsuccessful calendar read schedules another request.
function retryVisibleCalendar(){ // The History page normally suppresses live polling while inspecting saved data.
  if(PREVIEW||page!=='history'||historyTab!=='daily'||dailyHistoryRange==='24h'||document.hidden||controlCommandPending||firmwareUpload.active||dashboardSettingsRead||refreshInFlight)return; // Preserve normal background and command priorities.
  if(!dailyHistoryError||dailyFailedKey!==dailyViewKey()||dailyHistoryLoading||Date.now()<dailyRetryAt)return; // Keep the original range and never start overlapping requests.
  void loadDailyHistory(false,true); // Reuse a complete calendar received since the failure or retry the selected period in place.
} // A successful reply ends recovery without disturbing the selected charger.
function unpackDailyHistory(data){
  if(Array.isArray(data))return data;
  if(!data||!Array.isArray(data.columns)||!Array.isArray(data.rows))throw Error();
  return data.rows.map(function(row){
    if(!Array.isArray(row))return row;
    if(row.length!==data.columns.length)throw Error();
    return Object.fromEntries(data.columns.map(function(key,i){return [key,row[i]]}));
  });
}
// One shared request per selected period, reused by the Solar page and History.
var dashboardDailyCache=new Map(),dashboardDailyPending=new Map(),dashboardEventsCache=null,dashboardEventsPending=null;
var rollingEnergy=null,rollingRead=null; // The daily totals never replace the last verified hourly data.
function rollingEnergyKey(){return JSON.stringify([historyDisplayIdentity(),installedSolarControllers().map(function(c){return c.id}),bankChartIdentity()])} // A replaced card or changed fleet invalidates the rolling day.
function rollingDayReady(){ // One recorded day may serve multiple visits and charger selections.
 return !!(rollingEnergy&&rollingEnergy.key===rollingEnergyKey()&&Date.now()>=rollingEnergy.at&&Date.now()-rollingEnergy.at<300000); // Keep the same freshness window as the calendar.
} // End rolling cache validation.
function stopRollingRead(){if(rollingRead&&!rollingRead.visible){rollingRead.controller.abort();rollingRead=null}} // Preserve a request already adopted by a visible chart.
async function sharedRollingEnergy(signal,force){ // Let the visible Energy tab adopt its pending hourly readings.
 var key=rollingEnergyKey(); // Keep the same freshness window as the period selectors.
 if(!force&&rollingDayReady())return rollingEnergy; // A return visit reuses the last complete rolling day.
 var task=rollingRead; // Share one promise rather than starting a second reader.
 if(!task||task.key!==key||task.controller.signal.aborted||force){ // Explicit refresh, cancellation or new equipment requires another read.
  if(task)task.controller.abort(); // Discard incomplete results from the old selection.
  task=rollingRead={key:key,controller:new AbortController(),visible:false}; // The owner remains independent of the selected date button.
  task.done=readRollingEnergy(task.controller.signal,force,function(partial){ // Publish the first chart while waiting for the second.
   if(task!==rollingRead||task.controller.signal.aborted||key!==rollingEnergyKey())return; // Ignore a superseded request.
   task.partial=partial;if(task.visible&&page==='history'&&historyTab==='daily'&&dailyHistoryRange==='24h')render(); // Never put provisional data into the completed cache.
  }).then(function(data){ // Use real solar increments and hourly endpoints only.
   if(task.controller.signal.aborted||key!==rollingEnergyKey())throw Error('Hourly readings cancelled'); // Reject results from a different source.
   data.key=key;data.at=Date.now();rollingEnergy=data;return data; // Only a complete read is reusable.
  }).finally(function(){if(rollingRead===task)rollingRead=null}); // Never clear a replacement request.
 } // A matching pending user selection follows the existing reader.
 var cancel=function(){task.controller.abort()}; // A visible request owns cancellation after joining.
 if(signal){task.visible=true;signal.addEventListener('abort',cancel,{once:true});if(signal.aborted)cancel()} // Commands and date changes keep priority.
 try{return await task.done}finally{if(signal)signal.removeEventListener('abort',cancel)} // Release the short-lived selection handler.
} // This single entry point serves preparation and display. // Publish a complete rolling window separately from the calendar table.
function rollingCounterPoints(series,ids,start,end){ // Share a verified counter interval between Solar and Energy.
 const rows=[]; // Keep the charger identity and actual observation time of each increase.
 ids.forEach((id,i)=>{ // A reset on one controller cannot affect another.
  let previous=null; // Never bridge a missing segment.
  const blocks=series[i].slice().sort((a,b)=>a.firstEpoch-b.firstEpoch); // File rotation can split a five-minute interval.
  function take(epoch,value){ // Only difference successive confirmed counter endpoints in the selected day.
   if(epoch<start||epoch>end||value<0||!Number.isFinite(value)){previous=null;return} // Never count production from outside the interval.
   if(previous&&epoch>previous.epoch&&epoch-previous.epoch<=7200&&value>=previous.value){ // Drop reset edges and long gaps.
    rows.push({device:id,metric:'yield',epoch,bucketStart:epoch,unit:'kWh',value:value-previous.value,yieldIncrement:true}); // Group at draw time against the selected two-hour boundaries.
   } // A decrease starts a fresh baseline.
   previous={epoch,value}; // Keep real endpoints only.
  } // End endpoint reduction.
  for(const p of blocks){ // Do not manufacture a rise through a counter reset or a missing observation.
   if(p.flags&1)previous=null; // A discontinuity cannot carry a prior value.
   take(p.firstEpoch,p.firstValue); // Boundary between consecutive bins.
   if(p.lastEpoch!==p.firstEpoch){if(p.flags&1||p.min<p.firstValue||p.max>p.lastValue)previous=null;take(p.lastEpoch,p.lastValue)} // Count within-bin changes only when extrema support them.
  } // End selected data.
 });return rows; // Empty and zero yield remain different.
} // End shared counter processing.
async function preparedRollingEnergy(signal,force,ids,start,end){ // Read the rolling day in one pass for the entire installed fleet.
 const battery=batteryLevelOption(),options=ids.map(device=>({device,metric:'yield',unit:'kWh'})); // Use configured devices only.
 if(battery)options.push(battery); // The battery level shares this transfer.
 const allowed=()=>!signal.aborted&&!document.hidden&&!controlCommandPending&&!firmwareUpload.active; // A hidden page or a control takes priority.
 for(let attempt=0;attempt<4&&allowed();++attempt){ // A minute can commit between the catalog and block reads.
  try{ // Keep a consistent range across all requests.
   const catalog=await preparedManifest(force||attempt>0); // Use the directory request already started by bootstrap.
   if(!catalog)throw Object.assign(Error('Preparing History'),{status:503}); // Yield the card to a pending log commit.
   const sources=catalog.sources.filter(s=>s[2]>=start&&s[1]<=end); // No unopened week, month or year is needed for this day.
   if(!catalog.complete&&(!sources.length||sources[sources.length-1][1]>start))return null; // During the initial archive import only, the older reader still owns missing dates.
   const series=[];for(let i=0;i<options.length;i+=4)series.push(...await graphSeries(sources,options.slice(i,i+4),300,allowed)); // Four full rings fit the 64 KiB limit.
   const rows=rollingCounterPoints(series,ids,start,end); // Retain timestamps so both pages can share the same data.
   const levels=battery?series[ids.length].filter(p=>p.lastEpoch>=start&&p.lastEpoch<=end).map(p=>({epoch:p.lastEpoch,value:p.lastValue})):[]; // Draw actual last battery levels per hour.
   return {start,ids,rows,levels}; // Commit both charts together.
  }catch(error){ // An error cannot silently start a fresh raw scan.
   if(!allowed()||![409,503].includes(error.status)||attempt===3)throw error; // Retry only a measured busy or changed segment.
   graphCatalog=null;await new Promise(resolve=>setTimeout(resolve,120*(attempt+1))); // Wait between storage turns.
  } // End one read.
 } // End bounded retries.
 throw Error('Solar interval read cancelled'); // Preserve cancellation semantics.
} // End prepared rolling day.
async function readRollingEnergy(signal,force,showSolar){ // Use the same recorded counter increments as the Solar page.
  var end=Math.floor(Date.now()/60000)*60,start=end-86399,ids=installedSolarControllers().map(function(c){return c.id}),rows=[],levels=[]; // Twelve adjacent two-hour bins ending at the last minute.
  if(PREVIEW)return {start:start,ids:ids,rows:[],levels:[]};
  if(typeof preparedHistoryEnabled==='function'&&preparedHistoryEnabled()){ // Start the same prepared day from any page.
    const result=await preparedRollingEnergy(signal,force,ids,start,end);if(result)return result; // Never fetch a second copy when the directory already covers this period.
  } // A board still preparing earlier dates can use its original counter reader. // Only actual measurements contribute to the live chart.
  for(var offset=0;offset<ids.length;offset+=9){ // Use the established group size for older controllers.
    var pairs=ids.slice(offset,offset+9).map(function(id){return {device:id,metric:'yield'}}); // Preserve configured identities and meter units.
    var query=new URLSearchParams({pairs:JSON.stringify(pairs),from:String(start),to:String(end)}); // A daily counter reset never creates negative production.
    rows=rows.concat(await requestDisplayHistoryRows(query,signal,null,null,'yield-plot',force)); // The controller filters invalid and widely separated pairs.
    if(signal.aborted)throw Error('Solar interval read cancelled'); // A new selection owns the chart.
  } // Complete every group before publishing its values.
  const level=batteryLevelOption();if(level){ // Include the battery curve only when this installation has one.
    if(rows.length&&showSolar)showSolar({start:start,ids:ids,rows:rows,levels:[],pending:true}); // Publish only completed solar intervals while waiting for battery levels.
    var levelQuery=new URLSearchParams({device:level.device,metric:level.metric,from:String(start),to:String(end)}); // The battery and chargers share identical endpoints.
    levels=await requestDisplayHistoryRows(levelQuery,signal,null,[level],null,force,true); // Keep the last observation in each interval.
  } // Finish the paired display read.
  return {start:start,ids:ids,rows:rows,levels:levels}; // Never put interval statistics into the daily CSV.
} // End the rolling energy reader.
function dailySummaryDays(range){return {'24h':1,'7d':7,'30d':30,'90d':90,'365d':365}[range]||0}
async function fetchPreparedDaily(url,signal,force){ // The HTTP task alone owns daily archive preparation; preserve combined summaries and cache reuse.
  for(var attempt=0;attempt<3;attempt++){ // The caller owns one deadline and one cancellation signal for the entire selected range.
    if(signal&&signal.aborted)throw Error('Daily read cancelled'); // Never reissue a superseded selection.
    try{ // Keep network failures separate from a malformed daily schema.
      var response=await fetch(url,{cache:'no-store',signal:signal}); // Request only the original URL.
      if(!response.ok){var unavailable=Error('Daily readings unavailable');unavailable.permanent=![408,429,500,502,503,504].includes(response.status);throw unavailable} // Only a temporary response may be retried.
      var data=await response.json(); // Discard a truncated JSON document completely.
      if(signal&&signal.aborted)throw Error('Daily read cancelled'); // Refuse data after a page or range change.
      return unpackDailyHistory(data); // Publish a single complete set of readings.
    }catch(error){ // A dropped response or a brief busy period can end before the existing deadline.
      if(signal&&signal.aborted||error.name==='AbortError'||error.permanent||attempt===2)throw error; // Honor cancellation and the retry limit.
      await new Promise(function(done){setTimeout(done,attempt?750:250)}); // Leave the card free between attempts.
    } // Validate the active signal before issuing the next request.
  } // A final failed attempt returns control to the visible retry button.
} // End the shared daily read.
function presentSavedCalendar(){ // Bind a matching saved period before the view creates its first SVG.
  if(PREVIEW||historyTab!=='daily'||dailyHistoryRange==='24h'||dailyHistoryLoading||dailyHistoryError&&dailyFailedKey===dailyViewKey())return; // Rolling energy and failed reads have their own feedback.
  const now=Math.floor(Date.now()/1000),today=historyDayStart(now),key=dailyViewKey(),days=dailySummaryDays(dailyHistoryRange); // Align the first sample to the reporting day.
  const full=dashboardDailyCache.get('0|true'); // A successful full response also covers dates without readings.
  if(full&&historyDayStart(full.at/1000)===today&&(dailyDataKey!==key||full.at>dailyLoadAt)){ // Never replace more recent points for the same range.
    const first=today-(days-1)*86400; // Select by date without assuming there is a sample every day.
    dailyHistoryData=days?full.rows.filter(r=>Number(r.epoch)>=first):full.rows; // Preserve the complete source array.
    dailyDataKey=key;dailyHistoryLoaded=true;dailyHistoryError=false;dailyLoadAt=full.at; // Preserve freshness so today's open record can refresh.
    conceptBoundaryRows=dailyHistoryData.filter(r=>r.controller==='_battery_charge'||r.controller==='_battery_discharge'); // Keep the same bounds on both battery bars.
    conceptBoundaryAt=full.at;conceptBoundaryError=false; // Keep the same read time for all totals.
  } // Daily levels may be ready independently of solar.
  const cache=pageCharts.battery,saved=cache.calendar; // Do not let an old card or reboot repopulate the display.
  if(!saved||cache.busy||saved.identity!==historyDisplayIdentity()||saved.end>now||historyDayStart(saved.end)!==today||!days&&dailyDataKey!==key)return; // All requires actual calendar bounds.
  const first=days?today-(days-1)*86400:conceptPeriodDays().start; // Align the series with the daily chart axis.
  if(saved.start>first||cache.rangeStart===first&&cache.at>=saved.end*1000)return; // Only replace with matching or newer coverage.
  cache.rows=saved.rows.filter(p=>p.epoch>=first&&p.epoch<=now);cache.rangeStart=first;cache.at=saved.end*1000; // Show confirmed points synchronously.
  cache.verifiedWindow=null;cache.error='';cache.coveredStart=0; // A daily snapshot cannot certify a detailed window.
} // The normal refresh path updates these records without clearing the chart.
function readDashboardDaily(days,force){
  var combined=!!(state&&state.history_queries&&state.history_queries.daily_summary),key=String(days)+'|'+combined;
  var current=dashboardDailyPending.get(key),saved=dashboardDailyCache.get(key);
  if(current&&!current.controller.signal.aborted)return current.promise;
  if(!force&&saved&&Date.now()-saved.at<600000)return Promise.resolve(saved.rows); // Exact calendar hit.
  if(!force&&combined&&days>0){ // Solar and Energy can take the last seven days from a larger completed period.
    var pending=dashboardDailyPending.get('0|true'); // An in-flight whole calendar can feed a newly selected shorter view.
    if(pending&&!pending.controller.signal.aborted){ // Never attach to a cancelled controller request.
      var start=historyDayStart(Date.now()/1000)-(days-1)*86400; // Match the displayed calendar day boundaries.
      return pending.promise.then(function(rows){return rows.filter(function(row){return Number(row.epoch)>=start})}); // Share verified rows without starting another transfer.
    } // Otherwise search completed calendars below.
    for(var entry of dashboardDailyCache){ // Never reuse an incomplete response.
      var available=Number(entry[0].split('|')[0]); // Zero denotes the complete retained calendar.
      if(!entry[0].endsWith('|true')||available&&available<days||Date.now()-entry[1].at>=600000)continue; // Require matching shape and freshness.
      var first=historyDayStart(Date.now()/1000)-(days-1)*86400; // Match the controller's reporting boundary.
      return Promise.resolve(entry[1].rows.filter(function(row){return Number(row.epoch)>=first})); // Slice local dates instead of requesting the same totals.
    } // End wider calendar lookup.
  } // End shared date reuse.
  var controller=new AbortController(),request={controller:controller,promise:null};
  request.promise=(async function(){
    var deadline=window.setTimeout(function(){controller.abort()},days&&days<=30?30000:60000);
    try{
      var url='/api/v1/history/daily?view='+(combined?'summary&window=calendar':'solar')+'&format=columns&days='+(combined?days:(days===7?30:days));
      var rows=await fetchPreparedDaily(url,controller.signal,force);
      if(controller.signal.aborted)throw Error('Daily read cancelled');
      // Older firmware has no combined view. Do not silently substitute zero battery totals.
      if(!combined&&batteryLevelOption()){
        var boundary=await fetch('/api/v1/history/daily',{cache:'no-store',signal:controller.signal});
        if(!boundary.ok)throw Error('Daily battery readings unavailable');
        var values=unpackDailyHistory(await boundary.json()).filter(function(r){return r.controller==='_battery_charge'||r.controller==='_battery_discharge'});
        if(days){var oldest=historyDayStart(Date.now()/1000)-(days-1)*86400;values=values.filter(function(r){return Number(r.epoch)>=oldest})}
        rows=rows.concat(values);
      }
      if(controller.signal.aborted)throw Error('Daily read cancelled');
      dashboardDailyCache.set(key,{at:Date.now(),rows:rows});
      return rows;
    }finally{window.clearTimeout(deadline);if(dashboardDailyPending.get(key)===request)dashboardDailyPending.delete(key)}
  })();dashboardDailyPending.set(key,request);return request.promise;
}
function readDashboardRecentEvents(force){
  if(dashboardEventsPending)return dashboardEventsPending.promise;
  if(!force&&dashboardEventsCache&&Date.now()-dashboardEventsCache.at<600000)return Promise.resolve(dashboardEventsCache.rows);
  var controller=new AbortController(),request={controller:controller,promise:null};
  request.promise=(async function(){try{
    var response=await fetchWithTimeout('/api/v1/history/events?limit=25',{cache:'no-store',signal:controller.signal},8000);
    if(!response.ok)throw Error('Events unavailable');var data=await response.json();if(data.error||!Array.isArray(data.events))throw Error('Events unavailable');if(controller.signal.aborted)throw Error('Events cancelled');
    dashboardEventsCache={at:Date.now(),rows:data.events};return data.events;
  }finally{if(dashboardEventsPending===request)dashboardEventsPending=null}})();dashboardEventsPending=request;return request.promise;
}
function stopDashboardSharedReads(keepDays,keepEvents,keepCalendar){
  dashboardDailyPending.forEach(function(r,key){if(keepCalendar&&key==='0|true')return;if(keepDays===null||!key.startsWith(String(keepDays)+'|')){dashboardDailyPending.delete(key);r.controller.abort()}});
  if(!keepEvents&&typeof chargeHoldTask!=='undefined'&&chargeHoldTask&&page!=='controllers'&&!(page==='history'&&historyTab==='daily')){chargeHoldTask.abort();chargeHoldTask=null;chargeHoldKey='';chargeHoldRanges=[]} // Cancel a replaced period without suppressing its retry.
  if(!keepEvents&&dashboardEventsPending){var r=dashboardEventsPending;dashboardEventsPending=null;++eventReadGeneration;conceptBoundaryBusy=false;r.controller.abort()}
}
function previewDailyRows(){var today=historyDayStart(Date.now()/1000);var samples=[];configuredSolarHistoryNames().forEach(function(id,k){for(var day=13;day>=0;day--){var value=(1+Math.sin(day*.7+k)*.4)*(k+1)*.65;samples.push({epoch:today-day*86400,controller:id,yield_kwh:value,charge_ah:value*1000/13.5,max_power_w:220+k*170,max_pv_voltage_v:37+k*4,min_battery_v:12.8,max_battery_v:14.2,bulk_s:7200,absorption_s:3600,float_s:14400,faults:day===4?1:0,quality:'calculated',utc_offset_minutes:-360,partial:day===0,covered_s:day===0?3600:86400,expected_s:day===0?7200:86400,current:day===0})}});return samples} // Both weekly views use the same simulated log.
async function loadDailyHistory(force,background){ // Publish the selected period only if it still owns the response.
  if(!availableDeviceRegistry())return;
  var key=dailyViewKey();
  if(dailyHistoryLoading&&dailyLoadingKey===key){if(!background)showHistoryProgress(true);return dailyReadTask} // A foreground visit joins the preload already in flight.
  if(!force&&dailyHistoryLoaded&&!dailyHistoryError&&dailyDataKey===key&&Date.now()-dailyLoadAt<600000)return;
  if(dailyReadController)dailyReadController.abort(); // Cancel only the superseded date selection.
  if(!force&&historyTab==='daily'&&dailyHistoryRange==='24h'&&rollingDayReady()){ // No controller work is required when the seven-day view prepared the day.
    ++dailyLoadSequence;dailyHistoryData=[];dailyHistoryLoaded=true;dailyHistoryLoading=false;dailyHistoryError=false;dailyFailedKey=''; // Adopt the verified rolling data synchronously.
    dailyDataKey=key;dailyLoadAt=rollingEnergy.at;dailyReadController=null;dailyReadTask=null;showHistoryProgress(false);return; // The same frame already drew these values.
  } // End ready day selection.
  var sequence=++dailyLoadSequence;dailyHistoryLoading=true;dailyHistoryError=false;dailyFailedKey='';dailyLoadingKey=key;if(!background)showHistoryProgress(true);
  if(PREVIEW&&(historyTab==='totals'||dailyHistoryRange!=='24h')){dailyHistoryData=previewDailyRows();dailyHistoryLoading=false;dailyHistoryLoaded=true;dailyDataKey=key;dailyLoadAt=Date.now();render();return}
  var controller=new AbortController();dailyReadController=controller;
  var days=dailySummaryDays(dailyHistoryRange),totals=historyTab==='totals';
  dailyReadTask=(async function(){
    try{
      var rows; // Hold the new reading until the request still owns this view.
      if(!totals&&days===1){await sharedRollingEnergy(controller.signal,force);rows=[]} // The last 24 hours cross midnight and cannot use today's total.
      else if(totals){ // Full raw totals remain an explicit on-demand view.
        var deadline=window.setTimeout(function(){controller.abort()},60000);
        try{rows=await fetchPreparedDaily('/api/v1/history/daily',controller.signal,force)}finally{window.clearTimeout(deadline)}
      }else rows=await readDashboardDaily(days,force);
      if(sequence!==dailyLoadSequence)return; // A new range or navigation already retired this read.
      if(controller.signal.aborted)throw Error('Daily readings timed out'); // A deadline belongs to the current reader.
      dailyHistoryData=rows;dailyHistoryLoaded=true;dailyDataKey=key;dailyLoadAt=Date.now();dailyHistoryError=false; // Publish rows and range together on success.
      if(!totals&&typeof conceptBoundaryRows!=='undefined'){ // Share only the battery totals from this verified response.
        conceptBoundaryRows=rows.filter(function(r){return r.controller==='_battery_charge'||r.controller==='_battery_discharge'}); // Keep charging separate from discharge.
        conceptBoundaryAt=dailyLoadAt;conceptBoundaryError=false; // Match the publication time of the chart.
      } // Earlier totals must never become this chart's data.
    }catch(error){ // Retain the last good range under its original name.
      if(sequence!==dailyLoadSequence)return; // A cancelled read cannot put the new range in error.
      dailyHistoryError=true;dailyFailedKey=key;dailyRetryAt=Date.now()+15000; // Offer an immediate manual retry even when the request timed out.
    }finally{if(sequence===dailyLoadSequence){ // Only release the current reader.
      dailyHistoryLoading=false;dailyReadController=null;dailyReadTask=null; // Completion alone does not certify data.
      if(page==='history'&&(historyTab==='daily'||historyTab==='totals'))render();
    }}
  })();return dailyReadTask;
}
