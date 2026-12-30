var obsHistoryPending=new Set(),obsHistoryErrors=new Map();
var graphModels={},graphColors=['#83f5cf','#e3e9e5','#59b67e','#b6cf98','#39c8a5','#a0b0a7'];
function historyPointValid(p){return p&&historyFinite(p.value)&&historyFinite(p.epoch)&&Number(p.epoch)>0&&p.time_quality!=='unsynced'&&['stale','unknown','invalid','unavailable','unsynced'].indexOf(p.quality)<0}
var historyPreparedSeries=new WeakMap(),historyEmptySeries=[]; // Cache only immutable published arrays, allowing replaced readings to be collected.
function prepareHistorySeries(points){var cached=historyPreparedSeries.get(points);if(cached&&cached.length===points.length&&cached.first===points[0]&&cached.last===points[points.length-1])return cached;var sorted=points.slice().sort(function(a,b){return a.epoch-b.epoch}),intervals=[];sorted.forEach(function(p,i){if(i&&p.epoch>sorted[i-1].epoch)intervals.push(p.epoch-sorted[i-1].epoch)});intervals.sort(function(a,b){return a-b});cached={length:points.length,first:points[0],last:points[points.length-1],points:sorted,valid:sorted.filter(historyPointValid),gap:Math.max(150,(intervals[Math.floor(intervals.length/2)]||60)*2.5)};historyPreparedSeries.set(points,cached);return cached} // Sort and calculate gaps once per unchanged published data array.
var obsHeaterActivityCache=new WeakMap();
function obsHeaterActivitySeries(points){ // Use the already recorded heater-power evidence, not the unreliable raw status bit.
  var source=prepareHistorySeries(points),cached=obsHeaterActivityCache.get(source);if(cached)return cached;
  var activity=source.points.map(function(p){var valid=historyPointValid(p)&&Number(p.value)>=0;
    var activity=Object.assign({},p,{value:valid?(Number(p.value)>0?1:0):null,quality:valid?p.quality:'unavailable',unit:'bool'}); // Convert estimated power to activity without treating gaps as Off.
    if(valid&&p.plotSummary){activity.min=Number(p.min)>0?1:0;activity.max=Number(p.max)>0?1:0;activity.value=activity.lastValue=Number(p.lastValue)>0?1:0} // The last recorded state and the span of states have different meanings.
    return activity;
  });obsHeaterActivityCache.set(source,activity);return activity;
}
function graphModel(options,data,windowRange,hidden,defaultWindowSeconds,requestedWindow){var series=options.filter(function(o){return !hidden[o.id]}).map(function(o,i){var source=data[o.id]||historyEmptySeries,prepared=prepareHistorySeries(o.heaterActivity?obsHeaterActivitySeries(source):source);return {option:o,color:obsGraphColour(o,options),points:prepared.points,validPoints:prepared.valid,gap:prepared.gap}}),times=[];series.forEach(function(s){s.points.forEach(function(p){if(historyPointValid(p)&&historyFinite(p.epoch)){times.push(Number(p.epoch));if(p.plotSummary&&historyFinite(p.firstEpoch)&&historyFinite(p.lastEpoch)){times.push(Number(p.firstEpoch),Number(p.lastEpoch))}}})});var start=times.length?times.reduce(function(a,b){return Math.min(a,b)},Infinity):0,end=times.length?times.reduce(function(a,b){return Math.max(a,b)},-Infinity):1;if(requestedWindow&&requestedWindow[1]>requestedWindow[0]){start=requestedWindow[0];end=requestedWindow[1]}if(end===start)end=start+60;var full=[start,end];if(windowRange){var span=Math.min(full[1]-full[0],Math.max(1,windowRange[1]-windowRange[0]));start=Math.max(full[0],Math.min(full[1]-span,windowRange[0]));end=start+span}else if(windowRange===undefined&&defaultWindowSeconds&&times.length)start=Math.max(full[0],end-defaultWindowSeconds);var units=[];series.forEach(function(s){if(units.indexOf(s.option.unit)<0)units.push(s.option.unit)});var scales={};units.forEach(function(u){var values=[];series.filter(function(s){return s.option.unit===u}).forEach(function(s){s.points.forEach(function(p){if(p.epoch>=start&&p.epoch<=end&&historyPointValid(p)){values.push(p.value);if(p.plotSummary)values.push(p.min,p.max)}})});scales[u]=historyAxisScale(u,series.filter(function(s){return s.option.unit===u}),values)});return {series:series,units:units,scales:scales,start:start,end:end,full:full,hasTimes:times.length>0,minimumSpan:Math.min(end-start,60)}} // Bound unzoomed graphs by usable measurements. Stale samples still break the drawn line.
function graphSampleText(option,value){if(!historyFinite(value))return 'Unavailable';if(option.device==='jbd'&&(option.metric==='battery_current'||option.metric==='battery_power'))return (Number(value)>0?'Charging ':Number(value)<0?'Discharging ':'At rest ')+number(Math.abs(Number(value)),2,' '+option.unit);if(option.unit==='bool')return Number(value)?'On':'Off';return number(value,2,' '+option.unit)}
function nearestRecordedIndex(points,target,epochOf){ // Search the sorted visible timeline when scrubbing or using arrow keys.
  var low=0,high=points.length; // Caller supplies at least one recorded timestamp.
  while(low<high){var mid=(low+high)>>>1;if(epochOf(points[mid])<target)low=mid+1;else high=mid} // Locate the first reading at or after the requested time.
  if(!low)return 0;if(low===points.length)return low-1; // Clamp at either measured edge.
  return target-epochOf(points[low-1])<=epochOf(points[low])-target?low-1:low; // On a tie, keep the earlier reading.
}
// Display preferences are browser-local. No sampling, device commands or CSV records are changed.
var obsRawCharts={},obsPinnedCharts={};
function obsDisplayInterval(span,pointCount,width,raw){ // Use a shared clock interval for the visible comparisons.
  if(raw||pointCount<=42)return 0;
  var target=Math.min(width>=600?72:48,Math.max(12,Math.floor(pointCount/4))),ideal=span/target;
  return [60,120,300,600,900,1800,3600,7200,14400,21600,43200,86400,172800,345600,604800,1209600,2592000].find(function(v){return v>=ideal})||Math.ceil(ideal/86400)*86400;
}
function obsIntervalText(seconds){return seconds>=86400?number(seconds/86400,0,' d'):seconds>=3600?number(seconds/3600,seconds%3600?1:0,' h'):number(seconds/60,0,' min')}
function obsDiscreteSeries(option){return ['bool','cycles','flags'].indexOf(option.unit)>=0}
function obsChartRuns(series,model,interval,raw,nominal){ // Build valid, chronological runs and display-only bucket statistics.
  if(series.points.some(function(p){return p.plotSummary})){ // Use the controller's measured bins directly, including their true extrema and gaps.
    var runs=[],run=[],prior=null;function flush(){if(run.length)runs.push(run);run=[];prior=null}
    series.points.forEach(function(p){ // Use the actual interval edges beside a break instead of separating two bucket centres.
      if(!p.plotSummary||!historyPointValid(p)||p.lastEpoch<model.start||p.firstEpoch>model.end)return; // Only selected summary records contribute.
      var interrupted=prior&&p.firstEpoch-prior.lastEpoch>Math.max(nominal+5,nominal*1.75); // Use the controller's cadence threshold.
      if(interrupted&&run.length)run[run.length-1].until=prior.lastEpoch; // Stop the preceding average at its last confirmed sample.
      if(prior&&(interrupted||p.gap||prior.gap))flush(); // Never draw a connection across missing samples.
      if(obsDiscreteSeries(series.option)){ // Draw measured state extents, including the edges of a constant run.
        if(p.min!==p.max){flush();runs.push([{epoch:p.firstEpoch,value:p.lastValue,min:p.min,max:p.max,count:p.count,from:p.firstEpoch,until:p.lastEpoch,mixed:true}]);return} // Never extend a constant line through an interval containing multiple states.
        run.push({epoch:p.firstEpoch,value:p.value,min:p.value,max:p.value,count:p.count,from:p.firstEpoch,until:p.lastEpoch}); // First observation of this state.
        if(p.lastEpoch>p.firstEpoch)run.push({epoch:p.lastEpoch,value:p.value,min:p.value,max:p.value,count:1,from:p.lastEpoch,until:p.lastEpoch}); // Extend only through its last confirmed observation.
      }else run.push({epoch:p.epoch,value:p.value,min:p.min,max:p.max,count:p.count,from:p.firstEpoch,until:p.lastEpoch,gap:p.gap}); // Keep point inspection tied to the original average.
      prior=p;if(p.gap)flush(); // Treat an interval with unresolved internal losses conservatively.
    }); // Do not modify the stored readings or their export.
    flush();return {runs:runs,binned:true,sampled:false,summary:true}; // Publish all uninterrupted stretches.
  }
  var discrete=obsDiscreteSeries(series.option),useBins=interval>0&&!discrete,valid=series.visible,span=Math.max(1,model.end-model.start);
  var gaps=[],run=[],last=null,previous=null,bin=null,all=series.points,steps=[]; // Source rows stay unchanged for inspection and exports.
  for(var i=1;i<valid.length;i++){var dt=Number(valid[i].epoch)-Number(valid[i-1].epoch);if(dt>0)steps.push(dt)}
  steps.sort(function(a,b){return a-b});var median=steps.length?steps[Math.floor(steps.length/2)]:nominal;
  // A sparse retained history result cannot establish whether the underlying SD log is missing a reading.
  var sampled=valid.length>1&&median>nominal*1.6,spacing=sampled?Math.max(nominal,median):nominal;
  var gapLimit=PREVIEW?Math.max(nominal*1.75,median*1.75):Math.max(nominal+5,nominal*1.75); // Use actual logging cadence, not a random sampler or an averaged display interval.
  function flushBin(){if(!bin)return;run.push({epoch:bin.time/bin.n,value:bin.sum/bin.n,min:bin.min,max:bin.max,count:bin.n});bin=null}
  function flushRun(){flushBin();if(run.length)gaps.push(run);run=[];last=null;previous=null}
  all.forEach(function(p){ // Explicit stale/invalid source records always break the displayed trend.
    var t=Number(p.epoch);if(!Number.isFinite(t)||t<model.start||t>model.end)return;
    if(!historyPointValid(p)){flushRun();return}
    if(previous&&(t-Number(previous.epoch)>gapLimit||series.option.metric==='net_solar_wh'&&historyDayStart(t)!==historyDayStart(previous.epoch)))flushRun();
    var v=Number(p.value);if(useBins){var key=Math.floor((t-model.start)/interval);if(bin&&bin.key!==key)flushBin();if(!bin)bin={key:key,sum:0,time:0,n:0,min:v,max:v};bin.sum+=v;bin.time+=t;bin.n++;bin.min=Math.min(bin.min,v);bin.max=Math.max(bin.max,v)}else{run.push({epoch:t,value:v,min:v,max:v,count:1})}
    last=t;previous=p;
  });flushRun();return {runs:gaps,binned:useBins,sampled:sampled,limit:gapLimit};
}
function obsShortMetric(o){var m=o.metric;return m==='battery_current'?'Current':m==='battery_power'?'Power':m==='battery_voltage'?'Voltage':m==='soc'?'State of charge':m==='remaining_ah'?'Remaining capacity':o.label}
function obsMetricReadout(o,v){if(!historyFinite(v))return '—';if(o.unit==='bool')return (Number(v)?'On':'Off')+(o.heaterActivity?' (est.)':'');var decimals=o.unit==='cycles'||o.unit==='flags'?0:o.unit==='%'?(Number(v)%1?1:0):o.unit==='mV'?0:o.unit==='V'||o.unit==='A'?2:o.unit==='C'?1:o.unit==='W'?1:2;return number(Number(v),decimals,o.unit==='%'?'%':' '+historyAxisUnit(o.unit))}
function obsGraphColour(o,options){ // Use a coordinated Obsidian palette for measurements, retaining identifiable charger colors.
  var light=document.documentElement.dataset.theme==='light'; // Keep sufficient trace contrast in the optional light appearance.
  if(options.length&&options.every(function(x){return x.unit==='bool'}))return light?'#087e58':'#74f5cb'; // Each digital state gets its own labelled lane; use the same active color throughout.
  var singleDevice=options.filter(function(x){return x.device===o.device}).length===1;
  if(singleDevice&&solarControllerType(configuredDevice(o.device)?.type||o.device))return deviceFlowColour(o.device,'solar'); // Equipment identity is independent of the analytical palette.
  var colors=light?['#087e58','#52615a','#427850','#758042','#12766e','#384f49']:['#83f5cf','#e3e9e5','#59b67e','#b6cf98','#39c8a5','#a0b0a7']; // Mint, silver, fern, sage, jade and neutral green-grey.
  return colors[Math.max(0,options.indexOf(o))%colors.length];
}
function obsDigitalTimeline(ctx,series,model,left,width,top,rowHeight,light,nominal){
  var active=light?'#087e58':'#83f5cf',off=light?'#53635b':'#b0b9b5',ink=light?'#203b30':'#edf3ef',muted=light?'#65756c':'#9da9a2',labelWidth=31;
  var x=left+labelWidth,pw=Math.max(1,width-labelWidth),span=Math.max(1,model.end-model.start),yOn=top+29,yOff=top+52,xx=function(t){return x+(t-model.start)/span*pw};
  // Include just the neighboring records for clipping at a zoom boundary, not an extrapolation.
  var points=series.points,first=0,last=points.length;
  while(first<last){var mid=(first+last)>>>1;if(Number(points[mid].epoch)<model.start)first=mid+1;else last=mid}
  var from=Math.max(0,first-1);first=from;last=points.length;
  while(first<last){var mid=(first+last)>>>1;if(Number(points[mid].epoch)<=model.end)first=mid+1;else last=mid}
  var subset=points.slice(from,Math.min(points.length,first+1)),display=obsChartRuns(Object.assign({},series,{points:subset,visible:subset.filter(historyPointValid)}),{start:subset.length?Math.min(model.start,Number(subset[0].epoch)):model.start,end:subset.length?Math.max(model.end,Number(subset[subset.length-1].epoch)):model.end},0,true,nominal);
  var latest=series.visible[series.visible.length-1];
  ctx.save();ctx.font='600 13px -apple-system,BlinkMacSystemFont,Segoe UI,sans-serif';ctx.textAlign='left';ctx.fillStyle=ink;ctx.fillText(series.option.label,left,top+13,Math.max(20,width-95));
  ctx.font='11px -apple-system,BlinkMacSystemFont,Segoe UI,sans-serif';ctx.textAlign='right';ctx.fillStyle=latest&&Number(latest.value)===1?active:muted;ctx.fillText(latest?'Last: '+(Number(latest.value)===1?'On':'Off')+(series.option.heaterActivity?' (est.)':''):obsHistoryPending.has(series.option.id)?'Loading…':obsHistoryErrors.has(series.option.id)?'Unavailable':'No samples',left+width,top+13);
  ctx.fillStyle=muted;ctx.fillText('On',x-6,yOn+4);ctx.fillText('Off',x-6,yOff+4);
  ctx.fillStyle=light?'#e6ece8':'#ffffff05';ctx.fillRect(x,yOn-5,pw,yOff-yOn+10);
  ctx.strokeStyle=light?'#82988c66':'#ffffff24';ctx.setLineDash([2,4]);[yOn,yOff].forEach(function(y){ctx.beginPath();ctx.moveTo(x,y);ctx.lineTo(x+pw,y);ctx.stroke()});ctx.setLineDash([]);
  ctx.beginPath();ctx.rect(x,yOn-5,pw,yOff-yOn+10);ctx.clip();ctx.lineWidth=2;ctx.lineJoin='round';ctx.lineCap='butt';
  function y(v){return v===1?yOn:yOff}
  display.runs.forEach(function(run){
    for(var i=0;i<run.length;i++){var p=run[i],v=Number(p.value);if(v!==0&&v!==1)continue;var next=run[i+1];ctx.strokeStyle=v===1?active:off;ctx.fillStyle=ctx.strokeStyle;
      if(p.mixed){ctx.fillStyle=light?'#087e5844':'#83f5cf55';ctx.fillRect(xx(p.from),yOn,Math.max(1,xx(p.until)-xx(p.from)),yOff-yOn);ctx.fillStyle=v?active:off;ctx.fillRect(xx(p.until)-1,y(v)-1,2,2);continue} // Shade the span that contains both states and mark the actual last state.
      if(next&&(Number(next.value)===0||Number(next.value)===1)){ctx.beginPath();ctx.moveTo(xx(p.epoch),y(v));ctx.lineTo(xx(next.epoch),y(v));ctx.stroke();if(Number(next.value)!==v){ctx.strokeStyle=active;ctx.beginPath();ctx.moveTo(xx(next.epoch),y(v));ctx.lineTo(xx(next.epoch),y(Number(next.value)));ctx.stroke()}}
      else {ctx.beginPath();ctx.arc(xx(p.epoch),y(v),1.7,0,Math.PI*2);ctx.fill()}
    }
  });ctx.restore();return display;
}
function obsChartClock(epoch,span){var date=new Date((Number(epoch)-21600)*1000);return date.toISOString().slice(11,span<=180?19:16)}
function obsChartWindowControls(frame,id,model,options,data,digital){
  var bar=frame.previousElementSibling;if(!bar||!bar.classList.contains('obs-window-bar')){bar=document.createElement('div');bar.className='obs-window-bar';frame.before(bar)}
  var span=model.end-model.start,fullSpan=model.full[1]-model.full[0],minimum=Math.max(60,model.minimumSpan||0),canZoom=model.hasTimes&&fullSpan>minimum,fmt=function(t){return historyDate(t,-360,true)+' '+obsChartClock(t,span)};
  bar.innerHTML='<div class="obs-window-readout"><span>'+(model.hasTimes?escapeHtml(fmt(model.start)+' → '+fmt(model.end)):'Time window unavailable')+'</span><b>'+(model.hasTimes?escapeHtml(obsIntervalText(Math.max(60,span))):'')+'</b></div><div class="obs-window-actions"><button type="button" data-window="earlier">‹ Earlier</button><button type="button" data-window="in">Zoom +</button><button type="button" data-window="out">Zoom −</button>'+(id==='battery_states'?'<button type="button" data-window="six">6 h</button>':'')+'<button type="button" data-window="full">Full</button><button type="button" data-window="later">Later ›</button></div>';
  bar.querySelectorAll('[data-window]').forEach(function(button){var action=button.dataset.window;button.disabled=!canZoom||(action==='earlier'&&model.start<=model.full[0]+.5)||(action==='later'&&model.end>=model.full[1]-.5)||(['out','full'].includes(action)&&span>=fullSpan-.5)||(action==='in'&&span<=minimum+.5);button.onclick=function(){var desired=action==='in'?span/2:action==='out'?span*2:action==='full'?fullSpan:action==='six'?21600:span,center=(action==='six'?model.end-Math.min(21600,fullSpan)/2:(model.start+model.end)/2)+(action==='earlier'?-span*(id==='battery_states'?1:.6):action==='later'?span*(id==='battery_states'?1:.6):0);desired=Math.min(fullSpan,Math.max(Math.min(minimum,fullSpan),desired));var start=Math.max(model.full[0],Math.min(model.full[1]-desired,center-desired/2));var range=desired>=fullSpan-.5?null:[start,start+desired];if(id==='trendChart')trendZoom=range;else if(range||id==='battery_states')equipmentZoom[id]=range;else delete equipmentZoom[id];drawHistoryGraph(id,options,data)}});
}
function historyGraphPartial(display,options,model){ // Highlight an unprepared leading interval on any visible trace.
  return options.some(function(option){ // Different sources can have different coverage.
    var rows=display&&display[option.id],edge=rows&&Number(rows._earliest); // Only the catalog can establish a known missing interval.
    return Number.isFinite(edge)&&edge>0&&model.start<edge; // Intentional empty samples and a fully covered zoom are not loading.
  }); // Keep the graph usable while more readings become available.
} // End catalog coverage.
function drawHistoryGraph(id,options,data,explicitWindow){ // Detailed trends share one readable renderer and the existing source/zoom/export contracts.
  var equipment=id!=='trendChart',canvas=q(equipment?'#chart-'+id:'#trendChart');if(!canvas)return;var ctx=canvas.getContext&&canvas.getContext('2d');if(!ctx)return;
  var selectedWindow=explicitWindow|| (equipment?(typeof equipmentActiveRangeKey==='string'?equipmentActiveRangeKey.split('|').map(Number):null):(typeof trendReadBounds!=='undefined'?trendReadBounds:null)); // Hold the selected dates steady while coverage improves.
  var display=typeof showZoomHistory==='function'?showZoomHistory(id,options,data):data; // Retain the original source for Fit, other panels and export.
  if(display!==data&&(!selectedWindow||!(selectedWindow[1]>selectedWindow[0]))&&graphModels[id])selectedWindow=graphModels[id].full; // Keep All's full bounds when displaying a small detailed window.
  var hidden=equipment?(equipmentHidden[id]||{}):hiddenHistorySeries,model=graphModel(options,display,equipment?equipmentZoom[id]:trendZoom,hidden,id==='battery_states'&&!(selectedWindow&&selectedWindow[1]-selectedWindow[0]>86400)?21600:0,selectedWindow);graphModels[id]=model;
  var recorded=new Set(),hasSummary=options.some(function(o){return ((display[o.id]||[])._summary===true||(display[o.id]||[]).some(function(p){return p.plotSummary}))}),raw=obsRawCharts[id]===true&&!hasSummary,pointCount=0;model.series.forEach(function(series){series.visible=series.validPoints.filter(function(p){return p.epoch>=model.start&&p.epoch<=model.end});pointCount=Math.max(pointCount,series.visible.length);series.visible.forEach(function(p){recorded.add(Number(p.epoch))})});
  var digital=options.length>0&&options.every(function(o){return o.unit==='bool'}),stateRowHeight=76; // State-only plots need no vertical numeric axes.
  var stateCard=canvas.closest('.history-graph');if(stateCard)stateCard.classList.toggle('obs-state-card',digital); // Full-width digital timelines avoid an empty half of the desktop grid.
  var epochs=Array.from(recorded).sort(function(a,b){return a-b}),w=canvas.clientWidth||700,baseH=w<450?254:286,ratio=Math.min(2,window.devicePixelRatio||1),left=w<450?48:60,right=model.units.length===2?(w<450?47:60):12,top=23,bottom=37,pw=Math.max(30,w-left-right),light=document.documentElement.dataset.theme==='light',axisInk=light?'#41534e':'#c6d1d1',nominal=Number(state&&state.storage&&state.storage.interval_s)||60;
  if(digital){left=38;right=12;top=8;pw=Math.max(30,w-left-right)}
  var interval=obsDisplayInterval(model.end-model.start,pointCount,w,raw),plotSets=model.units.length>2?model.units.map(function(u){return [u]}):[model.units]; // More than two units get separately labelled lanes, not invisible axes.
  var h=digital?Math.max(1,model.series.length)*stateRowHeight+top+bottom:plotSets.length>1?plotSets.length*180+bottom:baseH,lanes=plotSets.map(function(units,i){return {units:units,top:top+i*180,ph:plotSets.length>1?142:Math.max(50,h-top-bottom)}});
  canvas.style.height=h+'px';canvas.width=Math.round(w*ratio);canvas.height=Math.round(h*ratio);ctx.setTransform(ratio,0,0,ratio,0,0);ctx.clearRect(0,0,w,h);model.plot={left:left,width:pw};
  var summary=q('#summary-'+id),inspector=q(equipment?'#inspect-'+id:'#chartInspect'),legend=q(equipment?'#legend-'+id:'#chartLegend');
  if(summary)summary.classList.toggle('obs-state-summary',digital&&model.series.length>0); // The timeline labels already include the latest readings; retain an accessible text summary.
  if(summary){ // Replace the tiny run-on latest-values sentence with clearly separated readings.
    summary.innerHTML=model.series.length?'<div class="obs-chart-values">'+model.series.map(function(series){var p=series.visible[series.visible.length-1];return '<div class="obs-chart-value" style="--trace:'+escapeHtml(series.color)+'"><span><i></i>'+escapeHtml(obsShortMetric(series.option))+'</span><strong>'+escapeHtml(p?obsMetricReadout(series.option,p.plotSummary?p.lastValue:p.value):'—')+'</strong><small>'+(p?'Last recorded '+escapeHtml(historyTime(p.plotSummary?p.lastEpoch:p.epoch)):obsHistoryPending.has(series.option.id)?'Loading…':obsHistoryErrors.has(series.option.id)?'Unavailable':'No samples')+'</small></div>'}).join('')+'</div>':escapeHtml(options.length?'All measurements hidden.':'Choose a measurement to see its history.');
  }
  ctx.font=(w<450?'11.5':'13')+'px -apple-system,BlinkMacSystemFont,Segoe UI,sans-serif';ctx.lineWidth=1;
  var anyBinned=false,anySparse=false,anyGap=false,interpolated=false; // Explain dashed segments only if this chart has any.
  if(digital){model.series.forEach(function(series,i){var display=obsDigitalTimeline(ctx,series,model,left-31,pw+31,top+i*stateRowHeight,stateRowHeight,light,nominal);anySparse=anySparse||display.sampled;anyGap=anyGap||display.runs.length>1;});}else lanes.forEach(function(lane){
    var laneTop=lane.top,ph=lane.ph;lane.units.forEach(function(unit,axis){var scale=model.scales[unit],series=model.series.find(function(s){return s.option.unit===unit}),color=lane.units.length>1&&series?series.color:axisInk;
      ctx.fillStyle=color;ctx.textAlign=axis?'left':'right';ctx.fillText(historyAxisUnit(unit),axis?left+pw+6:left-6,laneTop-9);
      scale.ticks.forEach(function(v){var yy=laneTop+(scale.max-v)/(scale.max-scale.min)*ph;ctx.fillStyle=color;ctx.fillText(unit==='bool'?(v?'On':'Off'):unit==='mV'?number(v,0,''):axisNumber(v,scale.step),axis?left+pw+6:left-6,yy+4);if(!axis){ctx.save();ctx.setLineDash(Math.abs(v)<1e-9?[]:[2,5]);ctx.strokeStyle=Math.abs(v)<1e-9?(light?'#49645f80':'#c0d0cf60'):(light?'#81918d33':'#d0e3df26');ctx.beginPath();ctx.moveTo(left,yy);ctx.lineTo(left+pw,yy);ctx.stroke();ctx.restore()}});
    });
    ctx.save();ctx.beginPath();ctx.rect(left,laneTop,pw,ph);ctx.clip();
    model.series.filter(function(series){return lane.units.includes(series.option.unit)}).forEach(function(series){var scale=model.scales[series.option.unit],discrete=obsDiscreteSeries(series.option),display=obsChartRuns(series,model,interval,raw,nominal);anyBinned=anyBinned||display.binned;anySparse=anySparse||display.sampled;anyGap=anyGap||display.runs.length>1;
      var xx=function(t){return left+(t-model.start)/(model.end-model.start)*pw},yy=function(v){return laneTop+(scale.max-v)/(scale.max-scale.min)*ph};
      function trace(run){ctx.beginPath();run.forEach(function(p,i){var x=xx(p.epoch),y=yy(p.value);if(!i){ctx.moveTo(display.summary?xx(p.from):x,y);ctx.lineTo(x,y);return}var last=run[i-1],lx=xx(last.epoch),ly=yy(last.value);if(discrete){ctx.lineTo(x,ly);ctx.lineTo(x,y)}else if(display.binned){var dx=(x-lx)*.36;ctx.bezierCurveTo(lx+dx,ly,x-dx,y,x,y)}else ctx.lineTo(x,y)});if(display.summary){var tail=run[run.length-1];ctx.lineTo(xx(tail.until),yy(tail.value))}} // Extend only over the recorded portion of a split interval. // Smooth only averaged values, with no overshoot between actual bucket values.
      var displayPoints=display.runs.reduce(function(total,run){return total+run.length},0); // Apply a single marker density across gaps in a trace.
      if(!discrete&&series.option.metric!=='net_solar_wh'&&display.runs.length>1){ // Do not bridge a daily counter reset or an unknown device state.
        ctx.save();ctx.strokeStyle=series.color;ctx.lineWidth=1.7;ctx.globalAlpha=.74;ctx.setLineDash([5,4]);ctx.beginPath(); // Give uncertain intervals a distinct stroke.
        for(var j=1;j<display.runs.length;j++){ // Join adjacent measured groups without inventing readings.
          var previous=display.runs[j-1],a=previous[previous.length-1],b=display.runs[j][0]; // Use the endpoints of the two measured runs.
          var t0=display.summary?a.until:a.epoch,t1=display.summary?b.from:b.epoch; // Keep the bridge out of the measured time spans.
          if(t1>t0){ctx.moveTo(xx(t0),yy(a.value));ctx.lineTo(xx(t1),yy(b.value));interpolated=true} // Never extend into an empty leading or trailing day.
        } // Each pair contributes only a drawing command.
        ctx.stroke();ctx.restore(); // Keep subsequent readings solid.
      } // Stored samples remain untouched for inspection and export.
      display.runs.forEach(function(run){ // Keep isolated readings visible without dotting only the short tail.
        if(display.binned&&run.some(function(p){return p.count>1&&p.max>p.min})){ // Draw observed extrema as a quiet range ribbon rather than hundreds of overlapping excursions.
          ctx.save();ctx.beginPath();run.forEach(function(p,i){var x=xx(p.epoch),y=yy(p.max);if(i)ctx.lineTo(x,y);else ctx.moveTo(x,y)});run.slice().reverse().forEach(function(p){ctx.lineTo(xx(p.epoch),yy(p.min))});ctx.closePath();ctx.fillStyle=series.color;ctx.globalAlpha=light?.09:.065;ctx.fill();if(run.length===1&&run[0].max!==run[0].min){ctx.globalAlpha=.22;ctx.strokeStyle=series.color;ctx.lineWidth=1;ctx.beginPath();ctx.moveTo(xx(run[0].epoch),yy(run[0].min));ctx.lineTo(xx(run[0].epoch),yy(run[0].max));ctx.stroke()}ctx.restore(); // Preserve the range, without drawing a vertical line for every bucket.
        }
        var isolated=!discrete&&display.summary&&run.length===1&&run[0].until>run[0].from; // Some periods contain a single measured interval.
        if(run.length>1||isolated){if(!isolated&&!discrete&&lane.units.length===1&&model.series.filter(function(s){return lane.units.includes(s.option.unit)}).length===1){var zero=scale.min<=0&&scale.max>=0?yy(0):laneTop+ph,fill=ctx.createLinearGradient(0,laneTop,0,laneTop+ph);fill.addColorStop(0,series.color+'46');fill.addColorStop(1,series.color+'05');trace(run);ctx.lineTo(xx(display.summary?run[run.length-1].until:run[run.length-1].epoch),zero);ctx.lineTo(xx(display.summary?run[0].from:run[0].epoch),zero);ctx.closePath();ctx.fillStyle=fill;ctx.fill()}
          ctx.save();if(isolated&&run[0].gap){ctx.setLineDash([5,4]);interpolated=true} // A summary can itself straddle missing readings.
          ctx.lineCap='round';ctx.lineJoin='round';trace(run);ctx.strokeStyle=series.color;ctx.lineWidth=6;ctx.globalAlpha=light?.05:.14;ctx.stroke();ctx.globalAlpha=1;ctx.lineWidth=2;ctx.stroke();ctx.restore();
        }
        // Always show isolated measurements; the previous renderer accidentally dropped them on dense traces.
        if(run.length===1||displayPoints<=(raw?90:15)){ctx.save();run.forEach(function(p){ctx.beginPath();ctx.arc(xx(p.epoch),yy(p.value),run.length===1?2.6:2,0,Math.PI*2);ctx.fillStyle=series.color;ctx.fill();ctx.strokeStyle=light?'#fff':'#edfff8';ctx.lineWidth=.6;ctx.stroke()});ctx.restore()}
      });
    });ctx.restore();
  });
  ctx.fillStyle=axisInk;(model.hasTimes?(w>=600?[0,.25,.5,.75,1]:[0,.5,1]):[]).forEach(function(f){var epoch=model.start+f*(model.end-model.start),x=left+f*pw;ctx.textAlign=f===0?'left':f===1?'right':'center';ctx.fillText(obsChartClock(epoch,model.end-model.start),x,h-19);ctx.fillText(historyDate(epoch,-360,true),x,h-5)});
  var pending=options.some(function(o){return obsHistoryPending.has(o.id)}),errorMessage=options.map(function(o){return obsHistoryErrors.get(o.id)}).find(Boolean),emptyMessage=pending?'Loading recorded samples…':errorMessage?'History could not load':options.length?'No valid readings in this period':'Select a measurement';if(!epochs.length&&!digital){ctx.textAlign='center';ctx.fillStyle=axisInk;ctx.fillText(emptyMessage,left+pw/2,h/2,Math.max(20,pw))}
  var frame=canvas.parentElement;if(!frame.classList.contains('obs-plot-frame')){frame=document.createElement('div');frame.className='obs-plot-frame';canvas.before(frame);frame.appendChild(canvas);var marker=document.createElement('i');marker.className='obs-plot-cursor';marker.setAttribute('aria-hidden','true');marker.hidden=true;frame.appendChild(marker)}
  obsChartWindowControls(frame,id,model,options,data,digital);
  var cursor=frame.querySelector('.obs-plot-cursor');if(cursor){cursor.style.top=top+'px';cursor.style.height=(h-top-bottom)+'px';cursor.hidden=true}
  // The caption explicitly distinguishes measured values from display averages and uncertain sampling gaps.
  var note=frame.nextElementSibling;if(!note||!note.classList.contains('obs-chart-caption')){note=document.createElement('div');note.className='obs-chart-caption';frame.after(note)}
  note.classList.toggle('obs-state-caption',digital);
  note.textContent=digital?'High = On · Low = Off · Break = no confirmed sample.':!epochs.length?'':(hasSummary?'Averages · shading shows the measured range':anyBinned?obsIntervalText(interval)+' averages · shading shows the measured range':raw?'Individual retained samples':'Recorded samples')+(interpolated?' · Dashed lines connect gaps':anyGap?' · Gaps in available samples':''); // Retain the existing per-chart legend.
  if(historyGraphPartial(display,model.series.map(function(series){return series.option}),model))note.textContent+=(note.textContent?' \u00b7 ':'')+'Some earlier readings are not loaded'; // Explain missing leading history on digital and analog plots.
  if(options.some(function(o){return o.heaterActivity}))note.textContent+=' Heater activity is estimated from the BMS or confirmed timed heat requests.';
  note.title='Plot summaries contain measured statistics. Raw mode and CSV request the original records; dashed connections do not add readings.';
  if(legend)legend.innerHTML=options.map(function(o){return '<button type="button" data-history-legend="'+escapeHtml(o.id)+'" data-chart="'+id+'" aria-pressed="'+(!hidden[o.id])+'" class="'+(hidden[o.id]?'off':'')+'" style="--legend-color:'+obsGraphColour(o,options)+'"><i></i>'+escapeHtml(obsShortMetric(o))+' <small>'+escapeHtml(historyAxisUnit(o.unit)+(model.units.length===2?' · '+(model.units[0]===o.unit?'left':'right'):'') )+'</small></button>'}).join('');
  var previous=obsPinnedCharts[id],chosen=-1;function clearSample(){delete obsPinnedCharts[id];chosen=-1;if(cursor)cursor.hidden=true;if(inspector){inspector.classList.remove('obs-pinned');inspector.textContent=pending?'Loading recorded samples…':errorMessage|| (epochs.length?(hasSummary?'Select a point for its average and range.':'Select a point to see the reading.'):emptyMessage)}}
  function selectSample(index){if(!epochs.length)return;chosen=Math.max(0,Math.min(epochs.length-1,index));var epoch=epochs[chosen];obsPinnedCharts[id]={epoch:epoch,start:model.start,end:model.end};if(cursor){cursor.hidden=false;cursor.style.left=(left+(epoch-model.start)/(model.end-model.start)*pw)+'px'}
    if(inspector){inspector.classList.add('obs-pinned');inspector.innerHTML='<div class="obs-inspection-title"><strong>'+escapeHtml(historyDate(epoch,-360,true)+' · '+historyTime(epoch))+'</strong><button type="button" class="obs-clear-point" aria-label="Clear selected reading">Clear</button></div><div class="obs-inspection-values">'+model.series.map(function(series){var p=series.visible.length?series.visible[nearestRecordedIndex(series.visible,epoch,function(x){return Number(x.epoch)})]:null;var close=p&&(p.plotSummary?epoch>=p.bucketStart&&epoch<p.bucketStart+p.interval:Math.abs(p.epoch-epoch)<=Math.max(1,nominal*1.5));return '<div><span style="color:'+escapeHtml(series.color)+'">'+escapeHtml(obsShortMetric(series.option))+'</span><b>'+escapeHtml(close?obsMetricReadout(series.option,p.value):'Unavailable')+'</b>'+(close&&p.plotSummary?'<small>'+(obsDiscreteSeries(series.option)?(p.min!==p.max?'Varied · last shown':'Recorded state'):'Average')+' · '+p.count+' readings · '+escapeHtml(obsMetricReadout(series.option,p.min)+' to '+obsMetricReadout(series.option,p.max))+(p.gap?' · partial coverage':'')+'</small>':close&&p.epoch!==epoch?'<small>'+escapeHtml(historyTime(p.epoch))+'</small>':'')+'</div>'}).join('')+'</div>';inspector.querySelector('.obs-clear-point').onclick=clearSample}
  }
  if(previous&&previous.epoch>=model.start&&previous.epoch<=model.end&&epochs.length&&Math.abs(previous.start-model.start)<1&&Math.abs(previous.end-model.end)<1)selectSample(nearestRecordedIndex(epochs,previous.epoch,Number));else clearSample();
  canvas.tabIndex=0;canvas.setAttribute('aria-label','Historical chart. Click or press Enter to inspect. Arrow keys move between recorded readings; Escape clears the selection.');
  // Inspection is an explicit click/tap, never a hover. A drag remains a zoom/pan gesture.
  canvas.onpointermove=null;canvas.onpointerdown=function(e){canvas._obsTap={x:e.clientX,y:e.clientY,id:e.pointerId};};
  canvas.onpointerup=function(e){var p=canvas._obsTap;canvas._obsTap=null;if(!p||p.id!==e.pointerId||Math.hypot(e.clientX-p.x,e.clientY-p.y)>7||!epochs.length)return;var rect=canvas.getBoundingClientRect(),fraction=Math.max(0,Math.min(1,(e.clientX-rect.left-left)/pw));selectSample(nearestRecordedIndex(epochs,model.start+fraction*(model.end-model.start),Number))};canvas.onpointercancel=function(){canvas._obsTap=null};
  canvas.onkeydown=function(e){if(e.key==='Escape'){clearSample();return}if(!epochs.length||!['Enter',' ','ArrowLeft','ArrowRight','Home','End'].includes(e.key))return;e.preventDefault();selectSample(e.key==='Home'?0:e.key==='End'||chosen<0?epochs.length-1:e.key==='ArrowLeft'?chosen-1:e.key==='ArrowRight'?chosen+1:chosen)};
  var modeButton=q('[data-chart-display="'+id+'"]');if(modeButton){modeButton.hidden=digital;modeButton.setAttribute('aria-pressed',String(raw));modeButton.textContent=raw?'Show averaged trend':'Show individual samples';modeButton.onclick=function(){if(hasSummary){void readExactChart(id,options,data,modeButton,false);return}obsRawCharts[id]=!raw;drawHistoryGraph(id,options,data)}};
  if(legend)legend.querySelectorAll('[data-history-legend]').forEach(function(el){el.onclick=function(){var key=el.dataset.historyLegend,store=equipment?(equipmentHidden[id]||(equipmentHidden[id]={})):hiddenHistorySeries;store[key]=!store[key];drawHistoryGraph(id,options,data)}});
}
function drawLoggedTrend(options){drawHistoryGraph('trendChart',options||[],trendData)}
function historyDownload(name,rows){var csv=rows.map(function(row){return row.map(function(v){return '"'+String(v==null?'':v).replace(/"/g,'""')+'"'}).join(',')}).join('\r\n'),url=URL.createObjectURL(new Blob([csv],{type:'text/csv'})),link=document.createElement('a');link.href=url;link.download=name;link.click();URL.revokeObjectURL(url)}
function dailyCycleExportBounds(days,now){ // Read the same reporting days that the chart is exporting, including an older final day.
  var first=Infinity,last=-Infinity;days.forEach(function(day){if(day<first)first=day;if(day>last)last=day;}); // Find the actual date span without allocating a second date list.
  return {from:first,to:Math.min(now,last+86399)}; // Include the final full day or the elapsed part of today.
}
 async function exportDailyHistory(){
  var records=dailyHistoryData.slice(),cycles=dailyCycleData,scope=historySolarScope,view=dailyViewKey(),selectedDays=new Set(dailyGroups(scope).map(function(d){return d.epoch})); // Freeze the visible date and equipment selection when export begins.
  if(dailyHistoryLoading||dailyHistoryError||dailyDataKey!==view||!selectedDays.size){notify('Load the recorded days before exporting.');return;} // Do not export a partial request or a previous period.
  if(!PREVIEW){ // Add recorded battery cycle deltas when available.
    if(cycleCounterDevice()){
      var bounds=dailyCycleExportBounds(selectedDays,Math.floor(Date.now()/1000)); // Freeze the exact exported reporting dates before awaiting any samples.
      var p=new URLSearchParams({device:cycleCounterDevice().id,metric:'cycle_count',from:String(bounds.from),to:String(bounds.to)}); // Match both ends for fixed periods and all recorded days.
      try{cycles=await requestHistoryRows(p)}catch(error){notify('Cycle data is incomplete. The export includes available readings.')}
    }
  }
  var keys=['epoch','controller','yield_kwh','charge_ah','covered_s','expected_s','partial','quality','utc_offset_minutes','max_power_w','max_pv_voltage_v','min_battery_v','max_battery_v','bulk_s','absorption_s','float_s','faults','native_yield_kwh','native_resets','battery_cycle_delta'];historyDownload('Solstice-'+(state&&state.version||'unknown-version')+'-daily.csv',[keys].concat(dailyUniqueRows(records).filter(function(d){return selectedDays.has(Number(d.epoch))&&!isDailyBoundary(d.controller)&&(scope==='all'||scope===d.controller)}).map(function(d){return keys.map(function(k){return k==='battery_cycle_delta'?historyCycleDelta(d.epoch,cycles):d[k]})})))}
function previewHistorySamples(o,range){var now=Math.floor(Date.now()/1000),end=range?range[1]:now,start=range?range[0]:now-86400;if(o.metric==='heater_power'){return Array.from({length:96},function(_,i){return {epoch:start+(end-start)*i/95,value:i%30<15?108:0,unit:'W',quality:'simulated'}})}if(o.metric==='heater_wh'){var count=Math.max(2,Math.min(200000,Math.floor((end-start)/60)+1));return Array.from({length:count},function(_,i){return {epoch:start+(end-start)*i/(count-1),value:5000+Math.floor(i/30)*27+Math.min(i%30,15)*1.8,unit:'Wh',quality:'simulated'}})}return Array.from({length:96},function(_,i){var base=o.unit==='mV'?(o.metric==='cell_delta'?5:3300):o.unit==='V'?13.2:o.unit==='%'?62:o.unit==='C'?24:o.unit==='Ah'?280:o.unit==='A'?8:o.unit==='cycles'?12:o.unit==='flags'?0:220,v=o.unit==='bool'?(i%30<20?1:0):o.unit==='flags'?(i%31===0?1:0):base+Math.sin(i*.14+o.id.charCodeAt(o.id.length-1))*(o.unit==='mV'&&o.metric!=='cell_delta'?4:base*.08);if(o.device==='jbd'&&(o.unit==='W'||o.unit==='A'))v*=Math.sin(i*.075);if(o.unit==='cycles')v+=i/24;return {epoch:start+(end-start)*i/95,value:v,unit:o.unit,quality:'simulated'}})}
