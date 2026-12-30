var sunFrame=0,sunObserver=null; // Use one outstanding paint request and one geometry observer for the active page.
function scheduleSunlight(){ // Coalesce navigation and resize events before paint.
  if(!sunFrame&&typeof requestAnimationFrame==='function'&&typeof window!=='undefined'&&window.getComputedStyle)sunFrame=requestAnimationFrame(positionSunlight); // Leave headless data-only callers alone.
}
function positionSunlight(){ // Project the actual WebP sun onto the visible glass.
  sunFrame=0; // Allow later changes to request a fresh projection.
  var root=document.querySelector('#app .view'),title=root&&root.querySelector('.page-heading'); // Follow the active page after a render.
  if(!title||document.documentElement.dataset.theme==='light')return; // Keep the light theme on its solid surfaces.
  var box=title.getBoundingClientRect(),view=root.getBoundingClientRect(); // Use the same page frame on every tab regardless of card count or title length.
  var width=Math.max(0,Math.round(Math.min(view.width*.51,box.height*(view.width>=960?2.17:1.74),295))); // Fit the original landscape at the shared phone and desktop proportions.
  if(!width)return; // Wait for the rendered heading after a hidden page opens.
  root.parentElement.style.setProperty('--ray-floor',Math.max(0,Math.floor(document.documentElement.clientHeight-view.top-window.scrollY))+'px'); // Fill the visible space below a short page without adding scroll.
  root.parentElement.style.setProperty('--scene-width',width+'px'); // Size the source image and the light cone together.
  root.parentElement.style.setProperty('--sun-x',(box.right-view.left-width*167/295)+'px'); // Locate the actual sun within the landscape.
  var sunY=box.top+box.height/2-width*20/295; // Compute the visible centre from the actual artwork on each page.
  root.parentElement.style.setProperty('--ray-visibility',String(Math.max(0,Math.min(1,(sunY+6)/18)))); // Extinguish the projection as its sun leaves the viewport.
  root.parentElement.style.setProperty('--sun-y',(sunY-view.top)+'px'); // Use document coordinates so the image and every ray scroll together.
} // The shared layer crosses card boundaries without inspecting individual surfaces.
if(typeof window!=='undefined'&&window.addEventListener&&window.getComputedStyle){ // Data-only consumers need no layout observer.
  window.addEventListener('scroll',scheduleSunlight,{passive:true}); // Limit sunlight updates to one per frame without blocking scrolling.
  window.addEventListener('resize',scheduleSunlight,{passive:true}); // Recenter after rotation or desktop resizing.
  if(typeof ResizeObserver==='function')sunObserver=new ResizeObserver(scheduleSunlight); // Resolve later changes in layout and type.
}
function navigationSymbol(id){ // Give each destination its own recognizable outline without reusing equipment controls.
  var marks={overview:'<rect x="3" y="3" width="7" height="7" rx="2"/><rect x="14" y="3" width="7" height="7" rx="2"/><rect x="3" y="14" width="7" height="7" rx="2"/><rect x="14" y="14" width="7" height="7" rx="2"/>',battery:'<rect x="2" y="6.5" width="18" height="11" rx="3"/><path d="M22 10v4M6 10v4m4-4v4"/>',controllers:'<circle cx="12" cy="12" r="4"/><path d="M12 2v2m0 16v2M2 12h2m16 0h2M5 5l1.5 1.5m11 11L19 19M5 19l1.5-1.5m11-11L19 5"/>',history:'<path d="M3 4v16h18M6 15l4-5 4 2 6-7"/>',controls:'<path d="M3 7h6m4 0h8M3 17h12m4 0h2"/><circle cx="11" cy="7" r="2.5"/><circle cx="17" cy="17" r="2.5"/>',settings:'<path d="m10 3 4 0 .7 2.4 2 .9 2.3-.7 2 3.4-1.7 1.8v2.4l1.7 1.8-2 3.4-2.3-.7-2 .9L14 21h-4l-.7-2.4-2-.9-2.3.7-2-3.4 1.7-1.8v-2.4L3 9l2-3.4 2.3.7 2-.9z"/><circle cx="12" cy="12" r="3"/>'}; // Keep navigation symbols visually independent from the frozen equipment icon registry.
  return '<svg class="tab-symbol" aria-hidden="true" width="21" height="21" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">'+(marks[id]||'')+'</svg>'; // The adjacent text supplies the accessible name.
}
function pages(){var list=[{id:"overview",label:"Overview"}];if(configuredBatteryDestination())list.push({id:"battery",label:"Battery"});if(configuredSolarDevices().length)list.push({id:"controllers",label:"Solar"});return list.concat([{id:"history",label:"History"},{id:"controls",label:"Controls"},{id:"settings",label:"Settings"}])} // Show Battery for either the installed BMS or the selected bank monitor.
var views={overview:function(){return commandDeck()},battery:()=>batteryView(),controllers:()=>controllersView(),history:()=>historyView(),controls:controlsView,settings:()=>settingsView()};
var expandedPanels={},settingsTabDrafts=new Map(); // Keep disclosure positions and unsubmitted settings for this page session only.
function draftValue(el){return el.type==='password'?null:el.type==='checkbox'?el.checked:el.value} // Retain ordinary edits only; private credentials never enter the session draft map.
function clearDashboardDraft(id,value){ // A save that finishes after a tab change must still clear only its own submission.
  if(settingsTabDrafts.get(id)===value)settingsTabDrafts.delete(id); // Keep newer edits made during the request.
  var el=document.getElementById(id);if(el&&draftValue(el)===value){delete el.dataset.settingDraft;if(el.type==='password')el.value=''} // Clear a matching field even if the original form has been replaced.
  updateDraftNotice(); // Keep feedback in sync with the surviving edits.
}
function updateDraftNotice(){var label=q('#draftNotice');if(label)label.hidden=!q('#app [data-setting-draft]')} // Expose unsaved changes without revealing their values.
var dashboardScrollPositions=Object.create(null); // Keep a separate reading position for each tab during this dashboard session.
var dashboardWarmRunning=false,dashboardWarmComplete=false,dashboardWarmTimer=null,dashboardWarmArmed=false; // One queue per mounted log.
function dashboardWarmAvailable(){ // Check again after each asynchronous stage.
  if(document.hidden||controlCommandPending||firmwareUpload.active||(dashboardSettingsRead&&!(state.history_queries&&state.history_queries.history_blocks===1))||stateLoadError)return false; // User actions and recovery come first.
  if(document.querySelector&&document.querySelector('input:focus,textarea:focus,select:focus,[contenteditable=true]:focus,[data-setting-draft],dialog[open]'))return false; // Keep the owner in control while editing.
  return !(typeof zoomHistoryRequest!=='undefined'&&zoomHistoryRequest)&&!equipmentFetchController&&!trendFetchController&&!chartExactOwner&&!dailyHistoryLoading&&!dailyCycleController&&!dayEvidenceController&&!conceptBoundaryBusy&&!pageChartRequest; // Wait for the displayed chart.
} // End idle admission.
function scheduleDashboardWarm(){
  if(!PREVIEW&&dashboardWarmArmed&&typeof watchGraphImports==='function')watchGraphImports(); // A visible month can extend as the writer finishes earlier dates. // Queue the work after the current render yields.
  if(dashboardWarmComplete&&typeof preparedHistoryEnabled==='function'&&preparedHistoryEnabled()){ // Refresh aging summaries even if the owner leaves Overview open for hours.
    const saved=pageCharts.battery.calendar,daily=dashboardDailyCache.get('0|true'); // Read the age of each successful response independently.
    if(saved&&Date.now()-saved.end*1000>=240000||daily&&Date.now()-daily.at>=540000)dashboardWarmComplete=false; // Start before the visible chart would reject the cached day.
  } // A busy reader resumes on its existing completion or refresh callback.
  if(PREVIEW||!dashboardWarmArmed||dashboardWarmRunning||dashboardWarmComplete||dashboardWarmTimer!==null||!hasLiveDashboardState||!dashboardWarmAvailable()||!availableDeviceRegistry())return; // Wait for equipment identity.
  dashboardWarmTimer=window.setTimeout(function(){dashboardWarmTimer=null;void warmDashboardHistory()},0); // Yield to the first paint without a fixed delay.
} // End scheduling.
async function warmDashboardHistory(){ // Use the ordinary readers so visible charts can keep their work.
  if(dashboardWarmRunning||dashboardWarmComplete||refreshInFlight||!dashboardWarmAvailable())return; // The tab may have changed since scheduling.
  dashboardWarmRunning=true; // Serialize work with render callbacks.
  var origin=page,eligible=function(){return dashboardWarmAvailable()}; // Recheck after each stage.
  try{ // A direct History visit has already started its own visible charts.
    var cap=state.history_queries||{}; // Older devices can still prepare their landing charts.
    if(cap.history_blocks===1){ // The new controller serves the compact directory independently of legacy page charts.
      if(!await preparedManifest(false)||!eligible())return; // Retry on the next live poll during boot.
      if(cap.daily_summary)void readDashboardDaily(0,false).catch(()=>{}); // Load the calendar without delaying the first equipment group.
      void sharedRollingEnergy(null,false).catch(()=>{}); // Prepare the two-hour energy intervals while the other panels fill independently.
      if(cap.battery_week&&batteryLevelOption()&&!await prepareBatteryCalendar(historyDisplayIdentity(),eligible))return; // One compact calendar supplies every Energy period before any detail jobs.
      if(!await prepareDashboardPlots(eligible))return; // Preload approved measurements only while the foreground is free.
    }else if(cap.plot_summary&&cap.daily_summary){ // Fetch the compact calendar once rather than each period separately.
      try{await readDashboardDaily(0,false)}catch(error){if(!eligible())return} // A visible chart retains its own retry.
      if(!eligible())return; // The calendar can be adopted by a new visible Energy view.
    } // The cached calendar also covers the Solar tab.
    if(origin==='overview'&&historyTab==='daily'&&dailyHistoryRange==='7d')await loadDailyHistory(false,true); // Resolve the default week from available dates.
    if(!eligible()||page!==origin)return; // A changed tab will request its own visible data first.
    if(page!=='history'){ // History owns its own date range and foreground page charts.
      if(batteryLevelOption())await loadPageCharts('battery',true); // Reuse the battery measurements and events.
      if(!eligible())return; // Let a new visible read finish first.
      if(configuredSolarDevices().length)await loadPageCharts('controllers',true); // Include the installed Solar charts from every landing tab.
      if(!eligible())return; // Prioritize a new user action.
      await conceptLoadContext(false); // Reuse the shared event log.
    } // All visible tabs may prepare the remaining chart families.
    if(!eligible())return; // Pause while the owner changes a setting.
    if(cap.plot_summary){ // Preserve hourly Energy separately from equipment measurements.
      try{await sharedRollingEnergy(null,false)}catch(error){if(!eligible())return} // A visible chart can join this promise.
      if(!eligible())return; // A foreground request now owns the reader.
    } // A week already covers the ordinary rolling equipment day.
    if(cap.history_blocks!==1&&cap.plot_summary&&!await prepareDashboardPlots(eligible))return; // Resume only unfinished work.
    if(eligible())dashboardWarmComplete=true; // Never repeat a finished queue on a polling tick.
  }finally{dashboardWarmRunning=false} // Release ownership after cancellation too.
} // End chart preparation.
function cancelDashboardWarm(next){ // Leave a compatible reader available when the owner opens History.
  if(next===null&&typeof stopDashboardPlot==='function')stopDashboardPlot(); // Retain compatible in-flight work on navigation and yield to commands.
  if(dashboardWarmTimer!==null){window.clearTimeout(dashboardWarmTimer);dashboardWarmTimer=null}
  var keepDefault=next==='history'&&historyTab==='daily'&&dailyHistoryRange==='7d';
  var chartTarget=next==='history'&&historyTab==='daily'?'battery':next; // Keep the same battery graph read on either page.
  if(pageChartRequest&&pageChartRequest.solsticeTab!==chartTarget&&next!=='overview'&&!(next==='controllers'&&pageChartRequest.solsticeTab==='battery'))cancelPageCharts();
  if(!keepDefault&&dailyReadController){++dailyLoadSequence;dailyReadController.abort();dailyReadController=null;dailyReadTask=null;dailyHistoryLoading=false}
  stopDashboardSharedReads(keepDefault||next==='controllers'?7:null,keepDefault||next==='battery',next!==null); // Keep a shared calendar during navigation.
}
function navigateDashboard(next,push){
  if(typeof devicePageState!=='undefined'&&devicePageState&&typeof allowDeviceExit==='function'&&!allowDeviceExit())return; // Keep an incomplete edit on its original page.
  if(typeof stopThermostatHistory==='function')stopThermostatHistory(); // A tab change releases the inside temperature chart.
  if(!pages().some(function(item){return item.id===next}))next='overview'; // Removed equipment has no active page.
  if(typeof devicePageState!=='undefined'&&devicePageState){devicePageState=null;detailOpener=null;if(typeof hardwareWizard!=='undefined'&&hardwareWizard&&hardwareWizard.inline)hardwareWizard=null;if(next===page){render();window.scrollTo({top:0,behavior:'instant'});return}} // Return to the normal tab when its selected destination is tapped from a device page.
  if(next===page){if(push)window.scrollTo({top:0,behavior:'instant'});return} // Tapping the active tab returns to its start without adding a history entry.
  if(push){var url=new URL(location.href);url.searchParams.set('page',next);try{window.history.pushState(null,'',url)}catch(error){if(!PREVIEW)throw error}} // Keep unrelated query parameters and the same management route.
  var previousPage=page;cancelDashboardWarm(next);var nextChart=next==='history'&&historyTab==='daily'?'battery':next;if(pageCharts[nextChart]&&pageCharts[nextChart].error&&!pageCharts[nextChart].busy){pageCharts[nextChart].retryAt=0;pageCharts[nextChart].retried=false;} // A new visit may retry a failed background read.
  if(next==='history'){dailyFailedKey='';dailyHistoryError=false;conceptEventError=false} // A fresh visit can retry a failed request immediately.
  if(previousPage==='history'&&next!=='history'&&!PREVIEW)stateLoadError='Refreshing live readings';
  dashboardScrollPositions[page]=window.scrollY; // Save the departure point before replacing the current page.
  page=next; // Change the active page before restoring its controls.
  if(next==='settings')settingsIndexOpen=true; // Return to the directory on tab entry.
  render(); // Measure the destination only after replacing the old content.
  window.scrollTo({top:push?0:dashboardScrollPositions[next]||0,behavior:'instant'}); // Tab taps align the first card. Browser Back retains the reading position.
  if(previousPage==='history'&&page!=='history'&&!PREVIEW)void refresh();
  scheduleDashboardWarm();
  var heading=q('#app .page-heading h1');if(heading)heading.focus({preventScroll:true}); // Announce the selected page while retaining its reading position.
}
window.addEventListener('popstate',function(){if(!document.body.classList.contains('reading-health'))navigateDashboard(new URLSearchParams(location.search).get('page')||'overview',false)}); // Restore the actual tab on Back and Forward.
var dashboardHistoryIdentity='';
function reconcileHistoryIdentity(reset=false){
 var identity=historyDisplayIdentity();if(!identity||(!reset&&identity===dashboardHistoryIdentity))return;
 if(reset||dashboardHistoryIdentity){stopDashboardPlot();cancelPageCharts();stopDashboardSharedReads(null,false);cancelExactChart();if(equipmentFetchController){++equipmentRequest;equipmentFetchController.abort();equipmentFetchController=null}if(trendFetchController){++trendRequest;trendFetchController.abort();trendFetchController=null}if(dailyReadController){++dailyLoadSequence;dailyReadController.abort();dailyReadController=null;dailyReadTask=null;dailyHistoryLoading=false}if(dailyCycleController){++dailyCycleRequest;dailyCycleController.abort();dailyCycleController=null;dailyCycleLoading=false;dailyCycleRangeKey=''}
  rollingEnergy=null;readyBatteryWeek=null;zoomHistoryReads.clear();displayHistoryCache.clear();historyDisplayAnchors.clear();dashboardDailyCache.clear();dashboardEventsCache=null;equipmentData={};trendData={};completedTrendKey='';obsHistoryPending.clear();obsHistoryErrors.clear();dailyHistoryLoaded=false;dailyHistoryData=[];dailyHistoryError=false;dailyDataKey='';dailyCycleData=[];dailyCycleRangeKey='';dailyCycleError='';selectedDailyEpoch=0;conceptBoundaryRows=[];conceptBoundaryAt=0;conceptEventRows=[];conceptEventsAt=0;++eventReadGeneration;conceptBoundaryBusy=false;conceptEventError=false;dailyFailedKey='';++retainedEventsRequest;retainedEventsPage=null;retainedEventsLoading=false;retainedEventsError='';retainedEventsBack=[];dashboardWarmComplete=false;pageCharts.battery.at=0;pageCharts.battery.rows=[];pageCharts.battery.verifiedWindow=null;pageCharts.battery.calendar=null;pageCharts.battery.events=[];pageCharts.battery.error='';pageCharts.battery.retryAt=0;pageCharts.battery.retried=false;pageCharts.controllers.at=0;pageCharts.controllers.rows=[];pageCharts.controllers.daily=[];pageCharts.controllers.error='';pageCharts.controllers.retryAt=0;pageCharts.controllers.retried=false;
 }dashboardHistoryIdentity=identity;
}
function updateLiveView(current,next){ // Keep the current view and its controls mounted while data changes.
  if(current.nodeType!==next.nodeType||current.nodeName!==next.nodeName||current.id!==next.id){current.replaceWith(next);return} // A different device or element needs its own node.
  if(current.nodeType!==1){if(current.nodeValue!==next.nodeValue)current.nodeValue=next.nodeValue;return} // Only touch text that changed.
  if(current.nodeName==='CANVAS')return; // The power-flow renderer owns its drawing buffer and scale.
  if(current.isEqualNode(next))return; // Preserve unchanged switches, symbols, focus and animations.
  for(var name of current.getAttributeNames())if(!next.hasAttribute(name))current.removeAttribute(name); // Drop obsolete states such as disabled.
  for(var key of next.getAttributeNames())if(current.getAttribute(key)!==next.getAttribute(key))current.setAttribute(key,next.getAttribute(key)); // Allow existing switch transitions to finish.
  if(current.localName==='input'&&current.type==='checkbox')current.checked=next.checked; // The live property can differ from the HTML attribute.
  var before=current.firstChild,after=next.firstChild; // Walk matching siblings once without replacing their container.
  while(before&&after){var left=before.nextSibling,right=after.nextSibling;updateLiveView(before,after);before=left;after=right} // Retain matching node identities.
  while(before){var obsolete=before;before=before.nextSibling;obsolete.remove()} // Remove uninstalled equipment.
  while(after){var added=after;after=after.nextSibling;current.appendChild(added)} // Insert only new rows.
}
function render(firstFrame){ // Use the same Overview tree before and after all sections have arrived.
  if(typeof relayPageVisible==='function'&&!relayPageVisible())leaveRelayPage(); // Release when leaving Relays, including browser Back or a device page.
  var streaming=firstFrame===true&&typeof bindDynamic!=='function'; // Only the initial read-only Overview can precede the command handlers.
  if(!streaming&&!PREVIEW)reconcileHistoryIdentity();
  if(!streaming)cancelInactiveHistoryRequests(); // End superseded visible reads before presenting a new period.
  if(!streaming&&page==='history')presentSavedCalendar();

  var nav=q("#nav"),app=q("#app");if(!nav||!app)return;
 if(page==='battery'&&!(typeof devicePageState!=='undefined'&&devicePageState)&&document.activeElement&&document.activeElement.closest&&document.activeElement.closest('form[data-battery-inline]')&&document.activeElement.type!=='checkbox')return; // Do not replace the focused editor when graph data arrives.
  if(!pages().some(function(p){return p.id===page}))page='overview';
  var destinations=pages(),navKey=destinations.map(function(p){return p.id}).join('|'); // Only equipment changes can alter the list.
  if(nav.solsticePages!==navKey){ // A tab selection must preserve focus and the strip's scroll position.
    nav.innerHTML=destinations.map(function(p){return '<button type="button" data-page="'+p.id+'">'+navigationSymbol(p.id)+'<span>'+p.label+'</span></button>'}).join(''); // Mount each destination once.
    nav.solsticePages=navKey;nav.solsticePage=null; // Apply the selected state after a registry change too.
  } // End structural update.
  if(nav.solsticePage!==page){ // Do not restart selection effects during live refresh.
    nav.querySelectorAll('[data-page]').forEach(function(button){ // Keep each destination in place.
      var selected=button.dataset.page===page;button.classList.toggle('on',selected); // Match the shared highlighted state.
      if(selected)button.setAttribute('aria-current','page');else button.removeAttribute('aria-current'); // Announce the current page.
    }); // End selection refresh.
    nav.solsticePage=page; // Preserve the active button through data refreshes.
  } // End navigation update.
  // Keep owner-opened electrical panels stable while live readings refresh.
  app.querySelectorAll('details[data-panel-state]').forEach(function(panel){expandedPanels[panel.dataset.panelState]=panel.open});
  if(q('#settingsForm')){settingsTabDrafts.clear();app.querySelectorAll('[data-setting-draft]').forEach(function(el){if(el.id&&el.type!=='password')settingsTabDrafts.set(el.id,draftValue(el))})} // Capture ordinary mounted edits before replacement while excluding password fields.
  var focused=page==='controls'&&app.contains&&app.contains(document.activeElement)?document.activeElement:null; // Remember the specific focused control, never just its old position.
  var focusKey=focused&&['data-input-lamp','data-control-section','aria-label'].find(function(key){return focused.hasAttribute(key)}); // These keys are stable across telemetry renders.
  // Relay names are edited in Settings, so no relay drafts are held in Controls.
  // Never render a fabricated zero-value Overview while the first real snapshot is pending.
  if(!PREVIEW&&!hasLiveDashboardState&&page==='overview'){
    app.innerHTML='<div class="startup-connection" role="status"'+(stateLoadError?' data-offline':'')+'><span class="startup-spinner" aria-hidden="true"></span><span>'+(stateLoadError?'Controller not responding. Retrying…':'Connecting to controller…')+'</span></div>';
  }else{ // Keep the live pages stable as contact, meter and source samples arrive.
    var deviceOpen=typeof devicePageState!=='undefined'&&devicePageState; // Device editing owns its drafts and rendering.
    var markup='<div class="view">'+(deviceOpen?devicePageMarkup():(views[page]||views.overview)())+'</div>'; // Render the established markup once.
    var reuse=!deviceOpen&&(page==='overview'||page==='controls')&&app.dataset.titlePage===page&&app.firstElementChild&&app.firstElementChild.classList.contains('view'); // Navigation still opens a new page.
    if(reuse){var template=document.createElement('template');template.innerHTML=markup;updateLiveView(app.firstElementChild,template.content.firstElementChild)} // Update data without a page-wide repaint.
    else app.innerHTML=markup; // First open or a different destination.
  }
  if(page==='settings')settingsTabDrafts.forEach(function(value,id){var el=document.getElementById(id);if(!el||el.type==='file')return;if(el.type==='checkbox')el.checked=value;else el.value=value;el.dataset.settingDraft='1'}); // Restore only saved draft identities into installed fields.
  if(focusKey){var same=Array.from(app.querySelectorAll('['+focusKey+']')).find(function(el){return el.tagName===focused.tagName&&el.getAttribute(focusKey)===focused.getAttribute(focusKey)});if(same)same.focus({preventScroll:true})} // Restore keyboard focus without moving the viewport.
  // Normal Settings drafts are preserved by the shared form path above.
  updateDraftNotice(); // Report retained changes when Settings is reopened.
  app.querySelectorAll('details[data-panel-state]').forEach(function(panel){panel.open=expandedPanels[panel.dataset.panelState]===true});
  q("#online").classList.toggle("live",!!(state&&!stateLoadError&&((state.wifi&&state.wifi.online)||(state.ethernet&&state.ethernet.online)||(state.hotspot&&state.hotspot.online))));
  q("#onlineText").textContent=PREVIEW?"Preview":stateLoadError?"Offline - last update failed":!hasLiveDashboardState?"Connecting":state&&((state.wifi&&state.wifi.online)||(state.ethernet&&state.ethernet.online)||(state.hotspot&&state.hotspot.online))?"Connected":"Offline";
  q("#version").textContent=!PREVIEW&&!hasLiveDashboardState?(stateLoadError?VERSION_UNAVAILABLE_LABEL:"Connecting"):(state&&state.version||VERSION_UNAVAILABLE_LABEL);
  var previewToggles=q('#previewDeviceToggles');if(previewToggles)previewToggles.innerHTML=configuredDevices().map(function(d){return '<button data-toggle="'+escapeHtml(d.id)+'" class="'+(deviceVisible(d.id)?'on':'')+'">'+escapeHtml(d.name||d.id)+'</button>'}).join('');
  var titleKey=page+(typeof devicePageState!=='undefined'&&devicePageState?':device:'+String(devicePageState.sourceId||devicePageState.title):''); // Include the open equipment identity so a detail route cannot reuse its originating tab title.
  if(app.dataset.titlePage!==titleKey){var current=app.querySelector('.page-heading h1');if(current){document.title=current.textContent.trim()+' | Solstice';app.dataset.titlePage=titleKey}} // Identify the active destination or device in the browser tab and window switcher.
  if(sunObserver){sunObserver.disconnect();var surfaceRoot=app.querySelector('.view');if(surfaceRoot)sunObserver.observe(surfaceRoot)} // Release the old layout on each page replacement.
  scheduleSunlight(); // Reproject the shared sun after rendering this page.
  if(streaming){ // Do not accept equipment actions without the installed handlers.
   app.inert=true;app.setAttribute('aria-busy','true'); // Preserve the actual telemetry while navigation finishes loading.
   nav.querySelectorAll('[data-page]').forEach(function(button){button.onclick=function(){firstDashboardPage=button.dataset.page}}); // Only a page destination can be deferred.
   drawEnergy();return; // Draw the normal power diagram without starting another request.
  }
  if(app.inert){app.inert=false;app.removeAttribute('aria-busy')} // Enable interaction only with the normal command bindings.
  bindDynamic();if(typeof bindDevicePage==='function')bindDevicePage();if(pageCharts[page])void loadPageCharts(); // A tab may reuse a graph completed while its event read was cancelled.
  if(page==='battery'&&!PREVIEW&&pageCharts.battery.at&&!pageCharts.battery.busy&&!conceptEventsAt&&!conceptEventError)void conceptLoadContext(); // Load pending events independently of chart freshness.
  if(page==="history"){solsticeHistoryChoices();}if(page==="overview"){var board=q("#busboard"),count=additionalShuntDevices().length+3;if(board&&count>3){var columns=window.innerWidth<=760?2:3;board.style.minHeight=Math.max(740,480+Math.ceil(count/columns)*100)+"px"}}if(page==="history"&&(historyTab==="daily"||historyTab==="totals")){
    var records=q('[data-records-pending]'); // Detailed rows are outside the initial visible chart.
    if(records)records.ontoggle=function(){if(records.open&&records.isConnected){render();var summary=q('.history-more summary');if(summary)summary.focus({preventScroll:true})}}; // Restore keyboard focus after mounting the records.
    if(dailyFailedKey!==dailyViewKey()&&(!dailyHistoryLoaded||dailyDataKey!==dailyViewKey()||Date.now()-dailyLoadAt>=600000))void loadDailyHistory(); // Reuse only a successful current period.
    if(historyTab==='daily'&&dailyHistoryRange!=='24h'){ // The rolling view owns its solar and battery intervals.
      void loadPageCharts('battery'); // Begin the selected calendar independently of the rolling view.
      if(!PREVIEW&&preparedHistoryEnabled()&&!document.hidden&&!controlCommandPending&&!firmwareUpload.active&&!rollingRead&&!rollingDayReady())void sharedRollingEnergy(null,false).catch(()=>{}); // Prime the day even on a direct History landing. // Let the browser request both independent graphs without serializing their round trips.
      if(!dailyHistoryLoading&&!pageCharts.battery.busy&&!conceptEventError&&(!conceptEventsAt||Date.now()-conceptEventsAt>=600000))void conceptLoadContext(); // Recent events can wait for the visible graphs.
    } // Keep full totals independent of the battery plot.
  }if(page==="history"&&historyTab==="trends")loadTrendData();if(page==="history"&&isEquipmentHistorySection(historyTab))loadEquipmentHistory();if(page==="overview")drawEnergy()
}
