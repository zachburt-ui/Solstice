// Use the existing configured device colours and measured daily records for the combined energy bars.
function solsticeYieldSegments(day){ // Draw only positive, recorded charger energy; missing readings remain incomplete.
  var rows=day.rows||[],total=rows.reduce(function(n,r){return n+(historyFinite(r.yield_kwh)?Math.max(0,Number(r.yield_kwh)):0)},0); // Normalize against the actual positive energy contributions.
  if(!total)return ''; // Leave zero or unavailable bars empty.
  return rows.filter(function(r){return historyFinite(r.yield_kwh)&&Number(r.yield_kwh)>0}).map(function(r){return '<i class="device-yield" style="--device-swatch:'+escapeHtml(deviceFlowColour(r.controller,'solar'))+';height:'+(Number(r.yield_kwh)/total*100)+'%"></i>'}).join(''); // Reuse the Overview colour palette.
}
function solsticeDeviceKey(){ // Label the same configured device colours used on Overview.
  return '<div class="solstice-device-key" aria-label="Solar charger legend">'+configuredSolarHistoryNames().map(function(id){return '<span><i style="--device-swatch:'+escapeHtml(deviceFlowColour(id,'solar'))+'"></i>'+escapeHtml(devicePresentation(id).name||id)+'</span>'}).join('')+'</div>'; // Preserve device identity and names.
}
function historyPeriodOptions(selected){ // All History graphs expose the same choices in the same order.
  var options='<option value="24h">24 hours</option><option value="7d">7 days</option><option value="30d">30 days</option><option value="90d">90 days</option><option value="365d">1 year</option><option value="all">All recorded data</option>'; // Keep the descriptive names in the native selector.
  return options.replace('value="'+selected+'"','value="'+selected+'" selected'); // Use the range retained by this graph.
} // End the one shared period selector.
function solsticeHistoryChoices(){ // Replace common History dropdowns visually while retaining their tested native change handlers.
  ['dailyHistoryRange','historyRange','equipmentRange'].forEach(function(id){ // Preserve advanced measurement and calendar controls.
    var select=document.getElementById(id);if(!select||select.hidden||select.options.length<2||select.options.length>16)return; // Keep unusual or disabled controls native.
    var label=select.closest('label');if(!label)return; // Work only with the original labelled selectors.
    var group=document.createElement('div'),timeBar=['dailyHistoryRange','historyRange','equipmentRange'].includes(id);group.className='solstice-choices'+(timeBar?' history-time-bar':'')+(id==='historySection'?' section-choices':'');group.setAttribute('role','group');group.setAttribute('aria-label',label.firstChild&&label.firstChild.textContent.trim()||id); // Mark every elapsed or rolling period selector for one shared time-bar treatment while keeping solar scope and calendar controls distinct.
    Array.from(select.options).forEach(function(option){ // Preserve every available choice and the currently selected value.
      var b=document.createElement('button');b.type='button';b.textContent=timeBar?({'24h':'24H','7d':'7D','30d':'30D','90d':'90D','365d':'Year','all':'All'}[option.value]||option.textContent):option.textContent;b.disabled=select.disabled||option.disabled;b.setAttribute('aria-pressed',String(option.value===select.value)); // Reflect the selected state without altering the data model.
      b.onclick=function(){if(select.value===option.value)return;select.value=option.value;Array.from(group.children).forEach(function(child){child.setAttribute('aria-pressed',String(child===b))});select.dispatchEvent(new Event('change',{bubbles:true}));}; // Route the interaction through the original application handler.
      group.appendChild(b); // Mount the visible control.
    });
    if(id==='historySection'){document.querySelectorAll('[data-history-jump]').forEach(function(j){var exists=Array.from(select.options).some(function(o){return o.value===j.dataset.historyJump});j.hidden=!exists;j.onclick=function(){select.value=j.dataset.historyJump;select.dispatchEvent(new Event('change',{bubbles:true}))}})} // Reuse existing History navigation.
    select.hidden=true;label.classList.add('solstice-choice-label');label.appendChild(group);var toolbar=label.closest('.history-toolbar');if(toolbar)toolbar.classList.add('solstice-choice-toolbar'); // Leave the original select available to existing code.
  });
}

function dailyCalendarRows(rows){ // Add explicit empty dates without manufacturing a measurement.
  if(!rows.length||typeof conceptPeriodDays!=='function')return rows; // Preserve loading and genuinely empty states.
  var period=conceptPeriodDays(),byDate=new Map(rows.map(function(day){return [conceptDateKey(day.epoch,day.utc_offset_minutes),day]})),complete=[]; // Index only the rows actually returned by the controller.
  if(period.n>4000)return rows; // Limit calendar expansion while retaining all original observations.
  for(var i=0;i<period.n;i++){ // Match the same bounded calendar used by the compact chart.
    var epoch=period.start+i*86400,key=conceptDateKey(epoch,-360),actual=byDate.get(key); // Match the installed reporting offset.
    complete.push(actual||{epoch:epoch,utc_offset_minutes:-360,rows:[],yield_kwh:null,partial:true}); // A missing day remains visibly unavailable.
  }
  return complete; // Never infer energy, coverage or charger details for an absent date.
} // End explicit daily calendar construction.
function dailyGraph(scope,title,comparison){ // Reuse the period-wide scale when the user inspects a day or individual charger.
  comparison=comparison||dailySolarComparison();var list=dailyDataKey&&dailyDataKey!==dailyViewKey()?[]:dailyCalendarRows(comparison.days); // Keep missing calendar dates aligned across every daily graph.
  if(scope!=='all'){var byDate=new Map(dailyGroups(scope).map(function(d){return [d.epoch,d]}));list=list.map(function(day){return byDate.get(day.epoch)||{epoch:day.epoch,utc_offset_minutes:day.utc_offset_minutes,rows:[],yield_kwh:null,partial:true}});} // Leave missing observations empty without shifting dates or selecting a different day.
  if(!list.length){var pending=dailyHistoryLoading||(!dailyHistoryError&&dailyDataKey!==dailyViewKey());return '<section class="history-graph"><h3>'+escapeHtml(title)+'</h3>'+(pending?'<div class="daily-loading-plot" aria-busy="true">Loading recorded days…</div>':dailyHistoryError?'<p class="history-empty">History unavailable</p>':'<p class="history-empty">No recorded solar energy for this period.</p>')+'</section>';} // Keep failed, loading and genuinely empty periods visibly distinct.
  var factor=comparison.factor,unit=comparison.unit,scale=comparison.scale,selected=list.find(function(d){return d.epoch===selectedDailyEpoch})||list[list.length-1],known=list.filter(function(d){return historyFinite(d.yield_kwh)}),sum=known.reduce(function(t,d){return t+d.yield_kwh},0),partial=list.some(function(d){return d.partial}),selectedCycles=historyCycleDelta(selected.epoch),cycleStatus=dailyCycleLoading?'Loading charge cycles...':dailyCycleError?'Charge cycles unavailable':'';
 var axis='<div class="daily-axis">'+scale.ticks.map(function(v){return '<span style="bottom:'+((v-scale.min)/(scale.max-scale.min)*100)+'%">'+axisNumber(v,scale.step)+' '+unit+'</span>'}).join('')+'</div>';
 var guides='<div class="daily-grid-lines" aria-hidden="true">'+scale.ticks.map(function(value){return '<i style="bottom:'+((value-scale.min)/(scale.max-scale.min)*100)+'%"></i>'}).join('')+'</div>'; // Place grid lines at the same energy values as the vertical labels.
 var indices=list.length===1?[0]:list.length<=7?list.map(function(_,i){return i}):[0,Math.floor((list.length-1)/2),list.length-1]; // Keep fitted dates legible on a phone.
 var dates='<div class="daily-fit-dates" aria-hidden="true">'+indices.map(function(i){var day=list[i];return '<span style="--place:'+((i+.5)/list.length*100)+'%">'+escapeHtml(historyDate(day.epoch,day.utc_offset_minutes,true))+'</span>'}).join('')+'</div>'; // Align each date to the same chronological column as its bar.
 var bars='<div class="daily-chart">'+list.map(function(d){var value=historyFinite(d.yield_kwh)?d.yield_kwh*factor:null,level=value===null?0:(value-scale.min)/(scale.max-scale.min)*100,total=(Number(d.bulk_s)||0)+(Number(d.absorption_s)||0)+(Number(d.float_s)||0),stages=total&&!d.bulk_sMissing&&!d.absorption_sMissing&&!d.float_sMissing?[['bulk_s','bulk'],['absorption_s','absorption'],['float_s','float']].map(function(s){var portion=(Number(d[s[0]])||0)/total*100;return portion>0?'<i class="'+s[1]+'" style="height:'+portion+'%"></i>':''}).join(''):'',cycles=historyCycleDelta(d.epoch),cycleText=historyFinite(cycles)?' / '+cycles+' charge cycles':'';if(scope==='all')stages=solsticeYieldSegments(d);return '<button type="button" class="daily-column '+(d===selected?'on':'')+'" aria-pressed="'+String(d===selected)+'" style="--bar-level:'+level+'%" data-history-day="'+d.epoch+'" aria-label="'+escapeHtml(historyDate(d.epoch,d.utc_offset_minutes,false)+': '+(value===null?'Unavailable':number(value,2,' '+unit))+cycleText+(d.faults?' / '+d.faults+' fault events':'')+(d.partial?' incomplete':''))+'"><span class="daily-value">'+(value===null?'Unavailable':number(value,1,''))+(d.partial?'*':'')+'</span><div class="bar" style="height:'+Math.max(0,level)+'%;min-height:'+(value>0?'2':'0')+'px">'+stages+'</div><small>'+(d.faults?'<span title="Fault recorded" aria-hidden="true" style="color:var(--warn)">&#9679; </span>':'')+historyDate(d.epoch,d.utc_offset_minutes,true)+'</small></button>'}).join('')+'</div>';
 var details=dailyDayDetails(selected); // Render only the equipment readings for this day.
 return '<section class="history-graph" data-history-scope="'+escapeHtml(scope)+'"><header><h3>'+escapeHtml(title)+'</h3><span>'+(known.length?number(sum,2,' kWh')+' recorded in period':'No recorded energy')+(partial?' - incomplete':'')+'</span></header>'+(scope==='all'?solsticeDeviceKey():'<div class="history-stage-key" aria-label="Charging-stage legend"><span><i class="bulk"></i>Bulk</span><span><i class="absorption"></i>Absorption</span><span><i class="float"></i>Float</span></div><p class="history-stage-caption">Bar height = recorded energy. Segments = share of recorded charging-stage time, not energy by stage.</p>')+'<div class="daily-scaled" data-days="'+list.length+'">'+axis+guides+bars+dates+'</div><div class="daily-day-heading">'+dailyDayHeading(selected)+'</div><p class="history-note" data-cycle-status-day="'+selected.epoch+'">'+cycleStatus+'</p><details class="daily-details"><summary>Day details</summary><div class="daily-detail-grid">'+details+'</div></details></section>'}
var dailyCompact=true,historyExpanded=false; // Retain the chart presentation through data refreshes and period changes.
// Build the daily charts and controls for the selected period.
var drawingDailyHistory=null; // The current synchronous chart render owns the index; new data always gets a new index.
function dailyHistoryMarkup(){ // Resolve shared measurements once for all charts on this paint.
  var previous=drawingDailyHistory,byDevice=new Map(),cycleDays=new Map(),rows=dailyUniqueRows(dailyDataKey===dailyViewKey()?dailyHistoryData:[]); // Retain the actual publication and deduplicate once.
  rows.forEach(function(record){var group=byDevice.get(record.controller);if(!group){group=[];byDevice.set(record.controller,group)}group.push(record)}); // A controller chart sees only its own samples.
  (dailyCycleData||[]).forEach(function(point){if(!historyPointValid(point))return;var stamp=Number(point.epoch),day=historyDayStart(stamp),range=cycleDays.get(day);if(!range){cycleDays.set(day,{first:point,last:point,count:1});return}range.count++;if(stamp<Number(range.first.epoch))range.first=point;if(stamp>=Number(range.last.epoch))range.last=point}); // Find boundary readings once, including out-of-order or tied samples.
  drawingDailyHistory={rows:rows,byDevice:byDevice,cycleDays:cycleDays}; // Share only within this paint so edits, reporting offset, registry and date range cannot become stale.
  try{return renderDailyHistoryMarkup()}finally{drawingDailyHistory=previous} // Preserve independent exports and later day selections.
}

var conceptBoundaryRows=[],conceptBoundaryAt=0,conceptBoundaryBusy=false,conceptBoundaryError=false,conceptEventRows=[],conceptEventError=false;
function conceptPeriodDays(){var n={'7d':7,'30d':30,'90d':90,'365d':365}[dailyHistoryRange]||0,solar=dailyGroups('all'),bounds=dailyDataKey===dailyViewKey()?conceptBoundaryRows:[],epochs=solar.concat(bounds).map(function(r){return Number(r.epoch)}).filter(Number.isFinite),today=historyDayStart(Date.now()/1000),end=Math.max.apply(null,[today].concat(epochs)),start=n?end-(n-1)*86400:Math.min.apply(null,[end].concat(epochs));return {start:start,end:end,n:Math.max(1,Math.round((end-start)/86400)+1)}}
function conceptDateKey(epoch,offset){return new Date((Number(epoch)+(offset==null?-360:Number(offset))*60)*1000).toISOString().slice(0,10)}
function conceptPeriodLabel(){return {'7d':'last 7 days','30d':'last 30 days','90d':'last 90 days','365d':'last year','all':'all recorded days'}[dailyHistoryRange]||'selected period'}
async function conceptLoadContext(force){if(conceptBoundaryBusy||(!force&&conceptEventsAt&&Date.now()-conceptEventsAt<600000))return;var generation=++eventReadGeneration;conceptBoundaryBusy=true;conceptEventError=false;try{if(PREVIEW){var today=historyDayStart(Date.now()/1000);conceptBoundaryRows=[];for(var i=0;i<14;i++){var net=Math.round(Math.sin((13-i)*.83-1.4)*150+30);conceptBoundaryRows.push({epoch:today-i*86400,controller:'_battery_charge',energy_wh:210+net,utc_offset_minutes:-360,partial:i===0},{epoch:today-i*86400,controller:'_battery_discharge',energy_wh:210,utc_offset_minutes:-360,partial:i===0})}conceptEventRows=[{epoch:Date.now()/1000-3600,source:'Heater',message:'Battery heater active'},{epoch:Date.now()/1000-86400,source:'Charging',message:'Charging disconnected'},{epoch:Date.now()/1000-172800,source:'Generator',message:'Generator started'}];}else{ // Keep earlier events on a transient failure.
    var rows=await readDashboardRecentEvents(force); // Join the Battery reader for the same controller.
    if(generation!==eventReadGeneration)return; // A restart or navigation released this request.
    conceptEventRows=rows; // Replace the previous events only after a complete response.
    pageCharts.battery.events=rows.filter(function(e){return /battery|jbd|heater|charg/i.test(String(e.source||'')+' '+String(e.message||''))}); // Carry the same verified events back to Battery.
  } // Preview events are already complete.
  if(PREVIEW)conceptBoundaryAt=Date.now(); // The preview owns simulated boundary rows.
  conceptEventsAt=Date.now(); // Only successful reads qualify for reuse.
 }catch(error){if(generation===eventReadGeneration)conceptEventError=true} // Cancellation stays silent.
 finally{if(generation===eventReadGeneration){conceptBoundaryBusy=false;if((page==='history'&&historyTab==='daily')||page==='battery')render()}} // Never release a replacement reader.
}
var conceptEventsAt=0;
var obsDailyBucket=null; // The selected bar is a real recorded day or an explicitly grouped range.
var chargeHoldCoverage=null; // A verified wider policy timeline serves every included date.
var chargeHoldRanges=[],chargeHoldTask=null,chargeHoldKey='',chargeHoldError=false; // Historical decisions use the completed daily response as their identity.
function chargeHoldMarker(cx,cy){return '<g class="charge-hold-marker" aria-hidden="true" fill="currentColor"><rect x="'+(cx-3.5)+'" y="'+(cy-4)+'" width="2.5" height="8" rx="1"/><rect x="'+(cx+1)+'" y="'+(cy-4)+'" width="2.5" height="8" rx="1"/></g>'} // Draw the two bars at the day center above the baseline.
function recordedHoldReason(day){ // A hold may start or finish at any time within the reporting interval.
 if(!day||!Number.isFinite(day.epoch))return ''; // No present-day state is evidence of a historical pause.
 const end=day.epoch+(day.duration||86400); // Solar and Energy also have two-hour columns.
 const reasons=chargeHoldRanges.filter(h=>h[0]<end&&h[1]>day.epoch).map(h=>['','Storage mode','Charge target reached','Battery voltage','Charge current limit'][h[2]]); // Use half-open intervals so midnight belongs to one day.
 return [...new Set(reasons.filter(Boolean))].join(', '); // A pause remains true alongside measured production or an unavailable reading.
} // End recorded decision lookup.
function chargeHoldCaption(points){ // Describe grouped bars using the actual held dates.
 var dates=points.flatMap(function(p){return p.days||[]}).filter(recordedHoldReason),runs=[]; // Base the annotation only on policy evidence.
 dates.forEach(function(d){var last=runs[runs.length-1],reason=recordedHoldReason(d);if(last&&last.to+86400===d.epoch&&last.reason===reason)last.to=d.epoch;else runs.push({from:d.epoch,to:d.epoch,reason:reason})}); // Merge adjacent days only.
 return runs.map(function(r){var range=historyDate(r.from,-360,true)+(r.from===r.to?'':' – '+historyDate(r.to,-360,true));return '<p class="concept-foot charge-hold"><strong>Charging paused</strong> · '+escapeHtml(range+' · '+r.reason)+'</p>'}).join(''); // Always visible without tapping a day.
}
function loadChargeHolds(){ // The initial solar and battery charts never wait for the historical decisions.
 const weekly=page==='controllers',visible=()=>page==='controllers'||page==='history'&&historyTab==='daily'; // Share the dated evidence with a direct Solar visit.
 if(PREVIEW||!visible()||(weekly?!pageCharts.controllers.daily.length:!dailyHistoryLoaded||dailyDataKey!==dailyViewKey()))return; // Do not seek dates before the production chart loads.
 var start=weekly?pageSevenDays()[0].epoch:dailyHistoryRange==='24h'?historyDayStart(Date.now()/1000)-86400:conceptPeriodDays().start,key=String(start)+'|'+(weekly?pageCharts.controllers.at:dailyLoadAt)+'|'+historyDisplayIdentity(); // Match the seven visible reporting days.
 if(!weekly&&batteryLevelOption()){ // Solar production does not require Battery to be opened first.
  var battery=pageCharts.battery; // Its completion or error triggers another render.
  if(battery.busy||(!battery.error&&(!battery.at||battery.rangeStart>start)))return; // Let every selected page finish before starting the event scan.
 } // A solar-only installation needs no battery request.
 const identity=historyDisplayIdentity(),prior=chargeHoldCoverage; // Scope completed and in-flight coverage to one recording.
 if(chargeHoldTask&&!chargeHoldTask.signal.aborted&&chargeHoldTask.recording===identity&&chargeHoldTask.from<=start)return; // A pending week includes the day, even when the date control changes.
 if(prior&&prior.identity!==identity){chargeHoldCoverage=null;chargeHoldRanges=[]} // Never show another card's charge decisions. // A filtered calendar never changes historical charging decisions.
 if(prior&&prior.identity===historyDisplayIdentity()&&prior.start<=start&&Date.now()-prior.at<300000&&historyDayStart(prior.at/1000)===historyDayStart(Date.now()/1000)){chargeHoldRanges=prior.rows;chargeHoldError=false;return} // Reuse confirmed empty timelines too.
 if(start<=0||chargeHoldKey===key)return; // A repaint cannot duplicate the same request.
 if(chargeHoldTask)chargeHoldTask.abort(); // An older period must not overwrite a replacement.
 var controller=new AbortController();controller.from=start;controller.recording=identity;chargeHoldTask=controller;chargeHoldKey=key;chargeHoldRanges=[];chargeHoldError=false; // Blank unresolved markers while switching periods.
 (async function(){try{ // Let background storage slices finish without a long HTTP transaction.
  for(var attempt=0;attempt<24;attempt++){ // Bound the wait for a busy or unavailable card.
   if(controller.signal.aborted||!visible())return; // A different tab can retry later.
   var response=await fetchWithTimeout('/api/v1/history/charge-holds?from='+start,{cache:'no-store',signal:controller.signal},8000); // Fetch only compact timestamps.
   if(!response.ok)throw Error('Unavailable');var data=await response.json(); // A partial response provides no new proof.
   if(controller.signal.aborted||chargeHoldTask!==controller||historyDisplayIdentity()!==identity)return; // Keep a new selection intact.
   if(!Array.isArray(data.holds)||data.failed||!data.holds.every(function(h){return Array.isArray(h)&&h.length===3&&h.every(Number.isInteger)&&h[0]>0&&h[1]>h[0]&&h[2]>=1&&h[2]<=4}))throw Error('Unavailable'); // Reject incomplete intervals.
   chargeHoldRanges=data.holds; // Completed intervals remain useful during a longer scan.
   if(data.ready){chargeHoldCoverage={identity:identity,start:start,at:Date.now(),rows:data.holds};return} // Store complete decisions only after the controller reaches the requested day. // No polling once the selected window is covered.
   await new Promise(function(resolve){setTimeout(resolve,Math.min(2000,400+attempt*200))}); // Leave bandwidth for graph data.
  }
  throw Error('Unavailable'); // Do not silently equate a timeout with normal charging.
 }catch(error){if(!controller.signal.aborted)chargeHoldError=true}finally{ // An interrupted read may be retried on the next visit.
  if(chargeHoldTask===controller){chargeHoldTask=null;if(visible())render();else chargeHoldKey=''} // Never redraw an inactive page.
 }})(); // This task never issues device commands.
}
function conceptPlot(){var period=conceptPeriodDays(),solar= dailyDataKey===dailyViewKey()?dailyGroups(historySolarScope):[],lookup=new Map(solar.map(function(d){return [conceptDateKey(d.epoch,d.utc_offset_minutes),d]}));

 var dates=[];for(var i=0;i<period.n;i++){var ep=period.start+i*86400,k=conceptDateKey(ep,-360),d=lookup.get(k);dates.push({epoch:ep,key:k,value:d&&historyFinite(d.yield_kwh)?Number(d.yield_kwh)*1000:null,rows:d?d.rows:[],partial:d&&d.partial})}
 // Aggregate longer periods for readability, retaining missing-data gaps and actual recorded totals.
 var stride=Math.max(1,Math.ceil(dates.length/30)),points=[];for(var j=0;j<dates.length;j+=stride){var group=dates.slice(j,j+stride),valid=group.filter(function(d){return historyFinite(d.value)}),sums={};group.forEach(function(d){d.rows.forEach(function(r){if(historyFinite(r.yield_kwh))sums[r.controller]=(sums[r.controller]||0)+Number(r.yield_kwh)*1000})});points.push({epoch:group[0].epoch,end:group[group.length-1].epoch,value:valid.length?valid.reduce(function(n,d){return n+d.value},0):null,partial:valid.length!==group.length||group.some(function(d){return d.partial}),days:group,sums:sums})}
 var valid=dates.filter(function(d){return historyFinite(d.value)}),total=valid.reduce(function(n,d){return n+d.value},0),max=Math.max.apply(null,[0].concat(points.filter(function(p){return historyFinite(p.value)}).map(function(p){return Math.abs(p.value)}))),factor=max>=1000?1000:1,unit=factor===1000?'kWh':'Wh',scale=chartScale(points.filter(function(p){return historyFinite(p.value)}).map(function(p){return p.value/factor}).concat([0]),true),W=340,H=178,L=42,R=10,T=13,B=31,pw=W-L-R,ph=H-T-B,span=scale.max-scale.min||1,y=function(v){return T+(scale.max-v/factor)/span*ph},x=function(i){return L+(i+.5)*pw/points.length},zero=y(0),svg='<svg class="concept-plot" viewBox="0 0 '+W+' '+H+'" role="img" aria-label="'+'Recorded solar energy'+'"><defs><linearGradient id="netfill-'+'solar'+'" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#39efaf" stop-opacity=".54"/><stop offset="1" stop-color="#80edd0" stop-opacity=".03"/></linearGradient></defs>';
 scale.ticks.forEach(function(v){var yy=y(v*factor);svg+='<path d="M'+L+' '+yy+' H'+(W-R)+'" stroke="currentColor" stroke-opacity="'+(v===0?.43:.15)+'" '+(v===0?'':'stroke-dasharray="3 3"')+'/><text x="'+(L-5)+'" y="'+(yy+3)+'" text-anchor="end">'+escapeHtml(axisNumber(v,scale.step))+(v===scale.ticks[scale.ticks.length-1]?' '+unit:'')+'</text>'});
 var bw=Math.min(32,pw/points.length*.67);points.forEach(function(p,i){if(!historyFinite(p.value)){svg+='<circle cx="'+x(i)+'" cy="'+(zero-2)+'" r="1.5" fill="currentColor" opacity=".45"/>';return}var baseline=0,xx=x(i)-bw/2,id='barclip'+i,hh=Math.max(0,zero-y(p.value));svg+='<defs><clipPath id="'+id+'"><rect x="'+xx+'" y="'+y(p.value)+'" width="'+bw+'" height="'+hh+'" rx="3.6"/></clipPath></defs><g clip-path="url(#'+id+')"><title>'+escapeHtml(historyDate(p.epoch,-360,true)+': '+number(p.value/factor,2,' '+unit))+'</title>';Object.keys(p.sums).forEach(function(key){var amount=p.sums[key],color=deviceFlowColour(key,'solar'),gid='alpine-'+i+'-'+Object.keys(p.sums).indexOf(key);svg+='<defs><linearGradient id="'+gid+'" x1="0" y1="0" x2="0" y2="1"><stop stop-color="#ffffff" stop-opacity=".95"/><stop offset=".10" stop-color="'+escapeHtml(color)+'"/><stop offset=".42" stop-color="'+escapeHtml(color)+'" stop-opacity="1"/><stop offset="1" stop-color="'+escapeHtml(color)+'" stop-opacity=".53"/></linearGradient></defs>';svg+='<rect x="'+xx+'" y="'+y(baseline+amount)+'" width="'+bw+'" height="'+Math.max(0,y(baseline)-y(baseline+amount))+'" fill="url(#'+gid+')" stroke="'+escapeHtml(color)+'" stroke-opacity=".45" stroke-width=".4"/>';baseline+=amount});svg+='</g>'})
 points.forEach(function(p,i){if(p.days.some(recordedHoldReason))svg+=chargeHoldMarker(x(i),historyFinite(p.value)?Math.max(T+5,y(p.value)-10):zero-11)}); // Share the same pause symbol across bar and line charts.
 points.forEach(function(p,i){var selected=obsDailyBucket&&obsDailyBucket.start===p.epoch&&obsDailyBucket.end===p.end;var label=historyDate(p.epoch,-360,true)+(p.end!==p.epoch?' – '+historyDate(p.end,-360,true):'')+': '+(historyFinite(p.value)?number(p.value,0,' Wh'):'No recorded energy');if(p.days.some(recordedHoldReason))label+=' · Charging paused';var hitWidth=pw/points.length;svg+='<rect class="obs-bar-hit'+(selected?' selected':'')+'" data-obs-bar-start="'+p.epoch+'" data-obs-bar-end="'+p.end+'" x="'+(x(i)-hitWidth/2+1)+'" y="'+T+'" width="'+Math.max(1,hitWidth-2)+'" height="'+ph+'" rx="4" fill="transparent" stroke="'+(selected?'#93ffe1':'transparent')+'" stroke-width="1" tabindex="0" role="button" aria-pressed="'+!!selected+'" aria-label="'+escapeHtml(label)+'"><title>'+escapeHtml(label)+'</title></rect>'});
 var step=Math.ceil(points.length/7);points.forEach(function(p,i){if(i%step===0||i===points.length-1&&points.length%step===0)svg+='<text x="'+x(i)+'" y="'+(H-8)+'" text-anchor="middle">'+escapeHtml(historyDate(p.epoch,-360,true))+'</text>'});svg+='</svg>';
 return {svg:svg,total:total,valid:valid.length,partial:valid.length!==dates.length||dates.some(function(d){return d.partial}),count:dates.length,stride:stride,points:points};}
function recordedChargePause(selected){ // Attribute only a timestamped policy change within the selected reporting dates.
 if(selected.days&&selected.days.some(recordedHoldReason))return ''; // The dated caption is already visible above the selection.
 var rows=conceptEventRows.filter(function(e){return e.source==='solar_policy'&&e.epoch>=selected.epoch&&e.epoch<selected.end+86400&&chargePauseReason(e.message)}); // Limit the search to events already returned for this controller.
 if(!rows.length)return ''; // Avoid treating a zero-yield day as evidence.
 var entry=rows.reduce(function(a,b){return a.epoch>b.epoch?a:b}); // Show the latest applicable event, never imply a duration.
 return '<p class="concept-foot">'+escapeHtml(historyDate(entry.epoch,-360,false)+' · '+historyTime(entry.epoch)+' · Charging paused · '+chargePauseReason(entry.message))+'</p>'; // Keep the past event attached to the inspected bar.
}
function obsDailyReadout(solar){ // Use the actual plotted bucket and its recorded charger contributions.
 var points=solar.points||[],selected=obsDailyBucket&&points.find(function(p){return p.epoch===obsDailyBucket.start&&p.end===obsDailyBucket.end});if(!selected)return '<p class="obs-history-hint">Tap a bar to inspect its recorded energy.</p>';
 var title=historyDate(selected.epoch,-360,true)+(selected.end===selected.epoch?'':' – '+historyDate(selected.end,-360,true)),parts=Object.keys(selected.sums).map(function(id){return '<span><i style="--swatch:'+escapeHtml(deviceFlowColour(id,'solar'))+'"></i>'+escapeHtml(devicePresentation(id).name||id)+' <b>'+escapeHtml(number(selected.sums[id],0,' Wh'))+'</b></span>'}).join('');
 return '<div class="obs-day-readout"><div><span>'+escapeHtml(title)+'</span><strong>'+(historyFinite(selected.value)?number(selected.value,0,' Wh'):'Unavailable')+'</strong></div>'+parts+'</div>'+recordedChargePause(selected); // Use the selected period energy and actual charger contributions.
}
function bindObsidianDailyBars(){ // A selected bar is readable with touch, mouse or keyboard; selection never requests an equipment command.
 loadChargeHolds(); // Reuse the selected range across day inspections.
 document.querySelectorAll('[data-obs-bar-start]').forEach(function(el){function pick(){obsDailyBucket={start:Number(el.dataset.obsBarStart),end:Number(el.dataset.obsBarEnd)};var actual=dailyGroups('all').find(function(d){return conceptDateKey(d.epoch,d.utc_offset_minutes)===conceptDateKey(obsDailyBucket.start,-360)});if(actual&&obsDailyBucket.start===obsDailyBucket.end)selectedDailyEpoch=actual.epoch;var top=window.scrollY;render();window.scrollTo(0,top);var replacement=q('[data-obs-bar-start="'+obsDailyBucket.start+'"]');if(replacement)replacement.focus({preventScroll:true});}el.onclick=pick;el.onkeydown=function(e){if(e.key==='Enter'||e.key===' '){e.preventDefault();pick()}}});
}
function conceptMain(){ // Keep a failed daily request distinct from an empty response.
 var solar=conceptPlot(),range=conceptPeriodLabel(),failed=dailyHistoryError&&dailyFailedKey===dailyViewKey(); // Match the failure to the selected period only.
 var pending=dailyHistoryLoading||(dailyDataKey!==dailyViewKey()&&!failed); // An older range cannot complete the current request.
 var empty=pending?'Loading recorded solar energy…':failed?'Couldn’t load solar history.':'No recorded solar energy'; // Reserve the empty message for a successful response.
 var energy=solar.valid?number(solar.total/1000,2,' kWh'):'—',note=solar.valid?'':pending?'Loading…':failed?'History unavailable':'No recorded days'; // Keep the headline consistent with the chart.
 var eventStart=conceptPeriodDays().start,events=conceptEventRows.filter(function(e){return Number(e.epoch)>=eventStart}).slice(0,3);return '<div class="concept-main"><section class="solstice-history-hero concept-hero"><div class="concept-hero-top"><span class="concept-orb">'+glyph('solar')+'</span><div><div class="daily-hero-label">'+(solar.partial&&solar.valid?'Recorded solar energy':'Solar generated')+'</div><strong class="daily-hero-value">'+energy+'</strong></div></div>'+(note?'<span class="daily-hero-caption">'+escapeHtml(note)+'</span>':'')+'</section><section class="concept-card concept-solar"><header><div><h3>Daily solar generation</h3><p>'+range+' · Select a charger to filter</p></div>'+solarHistoryPicker(configuredSolarHistoryNames())+'</header>'+chartPauseMarkup()+(solar.valid||solar.points.some(p=>p.days.some(recordedHoldReason))?solar.svg:'<div class="concept-empty">'+empty+'</div>')+(solar.valid?chargeHoldCaption(solar.points)+(chargeHoldError?'<p class="concept-foot">Charging history unavailable. Refresh to retry.</p>':'')+obsDailyReadout(solar):'')+(solar.stride>1?'<p class="concept-foot">'+solar.stride+'-day energy totals per bar</p>':'')+'</section>'+(batteryLevelOption()?batteryLevelPanel('history-battery-level'):'')+'<section class="concept-card concept-events"><button type="button" class="concept-event-heading" data-history-jump="events"><span class="concept-small-icon">'+glyph('history')+'</span><span><h3>Events</h3><p>Recent system activity</p></span><b>›</b></button><div class="concept-event-grid">'+(events.length?events.map(function(e){return '<button type="button" data-history-jump="events"><i></i><span><b>'+escapeHtml(e.source||'System')+'</b><small>'+escapeHtml(e.message||'Event')+'</small><small>'+escapeHtml(historyDate(e.epoch,-360,true))+'</small></span></button>'}).join(''):'<p class="concept-foot">'+(conceptBoundaryBusy?'Loading events…':conceptEventError?'Events unavailable':!conceptEventsAt?'Loading events…':'No recent events in selected period')+'</p>')+'</div></section></div>'} // Keep the measured total and the actual chart. Expose collection quality in Health.

function rollingEnergyMarkup(){ // Render measured intervals without mixing in daily records or exports.
  if(rollingDayReady())loadChargeHolds(); // Share the recorded decisions for the last 24 hours.
  var ready=rollingDayReady(); // Adopt a prepared day on the first render, before the request bookkeeping runs.
  var data=(ready||dailyDataKey===dailyViewKey())&&!dailyHistoryError?rollingEnergy:rollingRead&&rollingRead.visible&&rollingRead.partial; // Do not leave a stale chart behind a changed selector.
  if(!data)return solarHistoryPicker(configuredSolarHistoryNames())+(dailyHistoryError?'':'<div class="concept-empty" role="status">Loading the last 24 hours…</div>'); // The shared retry button owns failures.
  var colours={},ids=data.ids.filter(function(id){return historySolarScope==='all'||historySolarScope===id}); // Apply the existing charger selector.
  ids.forEach(function(id){colours[id]=deviceFlowColour(id,'solar')}); // Share the colours of the other solar plots.
  var bins=Array.from({length:12},function(_,i){return {hold:recordedHoldReason({epoch:data.start+i*7200,duration:7200}),label:historyTime(data.start+i*7200),parts:{},value:null}}); // Keep missing intervals blank.
  data.rows.forEach(function(p){ // Yield increments exclude gaps and resets at the source.
    if(!p.yieldIncrement||!ids.includes(p.device)||!historyFinite(p.value))return; // Only plot counters from the selected devices.
    var bin=bins[Math.floor((p.bucketStart-data.start)/7200)];if(!bin)return; // Reject readings outside this window.
    bin.parts[p.device]=(bin.parts[p.device]||0)+p.value;bin.value=(bin.value||0)+p.value; // Keep measured zeros distinct from missing records.
  }); // Finish grouping solar energy.
  var known=bins.filter(function(b){return b.value!==null}),total=known.reduce(function(sum,b){return sum+b.value},0); // Sum the available readings alone.
  var chart=insightGraph('history-rolling-solar',bins,'kWh','bars',colours); // Use the same segmented bars as Solar.
  var html=chartPanel('Solar generated','Last 24 hours · 2-hour intervals',chartPauseMarkup()+(chart||'<div class="concept-empty">No recorded solar energy</div>'),known.length?number(total,2,' kWh'):'',solarHistoryPicker(configuredSolarHistoryNames())); // Keep the selected chargers with the measured total.
  if(batteryLevelOption()){ // Preserve the battery chart with the same time window.
    var points=Array.from({length:24},function(_,i){return {label:historyTime(data.start+i*3600),epoch:0,value:null}}); // Mark empty hours explicitly.
    data.levels.forEach(function(p){var ep=p.plotSummary?p.lastEpoch:p.epoch,v=p.plotSummary?p.lastValue:p.value,bin=points[Math.floor((ep-data.start)/3600)];if(bin&&ep>=bin.epoch&&historyFinite(v)&&v>=0&&v<=100){bin.epoch=ep;bin.value=v}}); // Pick the latest recorded level in each hour.
    html+=chartPanel('Battery level','Last 24 hours · last reading each hour',data.pending?'<div class="concept-empty" role="status">Loading battery level…</div>':insightGraph('history-rolling-level',points,'%','line',{},100)||'<div class="concept-empty">No recorded battery levels</div>',''); // Avoid drawing a line through missing hours.
  } // End the paired graph.
  return '<div class="concept-main">'+html+'</div>'; // Use the shared History layout.
} // End rolling energy display.
function solarHistoryPicker(ids){ // Use the chart legend itself to filter without a third navigation strip.
 if(!ids.length)return ''; // Hide the legend when there are no recorded chargers.
 var scope=ids.includes(historySolarScope)?historySolarScope:'all'; // Keep historical IDs when present.
 var choices=ids.map(function(id){ // Preserve the original native change handler for device shortcuts.
  return '<option value="'+escapeHtml(id)+'" '+(scope===id?'selected':'')+'>'+escapeHtml(devicePresentation(id).name||id)+'</option>'; // Match each option to its recorded identity.
 }).join(''); // Show each charger once.
 return '<div class="solstice-device-key solar-history-picker" role="group" aria-label="Filter by solar charger"><select hidden id="historySolarScope" aria-label="Solar charger"><option value="all">All chargers</option>'+choices+'</select>'+ids.map(function(id){ // Keep the selected charger discoverable at every period.
  var name=escapeHtml(devicePresentation(id).name||id),selected=scope===id; // Use the configured name in both places.
  return '<button type="button" data-chart-charger="'+escapeHtml(id)+'" aria-pressed="'+selected+'" title="'+(selected?'Show all chargers':'Show only '+name)+'"><i style="--device-swatch:'+escapeHtml(deviceFlowColour(id,'solar'))+'"></i>'+name+'</button>'; // The selected name toggles back to all.
 }).join('')+'</div>'; // Keep a single control for each charger.
} // Shared by the Energy and charger detail charts.
function renderDailyHistoryMarkup(){ // Lead with the chosen period and chart, placing management actions after the readings.
 var showRecords=expandedPanels['concept-details']===true; // Build the secondary graphs only when the owner opens Daily records.
 var comparison=showRecords?dailySolarComparison():null,controllers=configuredSolarHistoryNames(),all=historySolarScope==='all'; // Preserve the same scale across the fleet.
 if(dailyHistoryRange==='24h')return '<div class="history-polished concept-history">'+rollingEnergyMarkup()+(!historyExpanded?historyDisplayControls():'')+'</div>'; // A time interval has no complete calendar day to export.
 var graphClass='history-graphs'+(dailyCompact?' daily-compact':''); // Apply the same spacing choice to each chart.
 var primary=showRecords?dailyGraph(historySolarScope,all?'Daily solar generation':devicePresentation(historySolarScope).name||historySolarScope,comparison):''; // Render the selected chart first.
 var other=showRecords&&all?controllers.map(function(id){return dailyGraph(id,devicePresentation(id).name||id,comparison)}).join(''):''; // Avoid duplicating the selected equipment.
 var days='<div class="history-display daily-step"><button type="button" class="action" id="dailyPrevious">Previous day</button><button type="button" class="action" id="dailyNext">Next day</button></div>'; // Keep day browsing next to the primary graph.
 var tools='<div class="history-display history-file-actions"><button type="button" class="action" id="exportDaily">Export daily data</button><button type="button" class="action" id="solarPeriodReset">Start new solar period</button></div>'; // Period reset keeps its confirmation.
 return '<div class="history-polished concept-history">'+conceptMain()+'<details class="history-more" data-panel-state="concept-details"'+(showRecords?'':' data-records-pending')+'><summary>Daily records &amp; exports <small>Charger details, day-by-day readings and CSV</small></summary><div class="history-shortcuts"><button type="button" data-history-jump="battery">Battery history <span>›</span></button><button type="button" data-history-jump="totals">Daily energy details <span>›</span></button></div><div class="daily-chart-actions">'+days+(!historyExpanded?historyDisplayControls():'')+'</div><div class="'+graphClass+'">'+primary+other+'</div>'+tools+'</details></div>';

}
