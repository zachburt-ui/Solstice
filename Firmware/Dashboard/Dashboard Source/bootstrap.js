(async function(){
  if(location.pathname==='/pages'||(PREVIEW&&new URLSearchParams(location.search).has('directory'))){await beginDirectory();return} // Open the directory without starting dashboard polling.
  if(location.pathname==='/health'||(PREVIEW&&new URLSearchParams(location.search).has('health'))){beginDiagnosticPage();return} // Open only the requested report; skip dashboard polls and hardware readbacks.
  var requestedPage=new URLSearchParams(location.search).get('page'); // Read a dashboard destination from the directory.
  function openRequestedPage(){if(pages().some(function(p){return p.id===(new URLSearchParams(location.search).get("page"))}))page=new URLSearchParams(location.search).get("page")} // Validate the requested destination against configured equipment.
  if(PREVIEW){
    await loadSettings();
    syncPreviewOperatingState();
    state=JSON.parse(JSON.stringify(mock));
    // Retained History events load on selection; no startup event request is needed.
    openRequestedPage(); // Resolve device-dependent links after preview configuration loads.
    render();
    return;
  }
  var painted=firstDashboardAt&&performance.now()-firstDashboardAt<=3000; // Only reuse a fresh first frame.
  if(painted){window.solsticeFirstSnapshot=null;lastDashboardReadAt=Date.now();if(firstDashboardPage)page=firstDashboardPage} // Consume the one snapshot and requested destination.
  else{hasLiveDashboardState=false;state=disconnectedState()} // A slow or failed transfer uses ordinary bounded recovery.
  render();
  var dashboardTick=0; // Preserve the existing three second background and recovery cadence.
  window.setInterval(function(){ // Keep only the visible live power pages close to the battery reporting rate.
    dashboardTick=(dashboardTick+1)%3; // Allow slower pages and offline retries on every third tick.
    if(!dashboardTick||fastPowerRefresh())scheduledDashboardRefresh(); // Existing command, visibility, history and concurrency checks still run.
  },1000); // Never queue a second poll behind a slow request.
  window.setInterval(refreshControlsInputs,500);
  var firstRefresh=(painted?Promise.resolve():refresh()).then(function(){ // Give the live snapshot exclusive startup priority.
    if(page==="overview"&&firstDashboardPage&&!painted&&hasLiveDashboardState){page=firstDashboardPage;render()} // A slow tail must not discard a tab selection.
    else if(page==="overview"&&requestedPage){openRequestedPage();if(page!=="overview")render()}
  });
  await firstRefresh;
  if(hasLiveDashboardState&&preparedHistoryEnabled()){dashboardWarmArmed=true;void preparedManifest(false).catch(()=>{});if(!document.hidden&&availableDeviceRegistry())void sharedRollingEnergy(null,false).catch(()=>{});scheduleDashboardWarm()} // Start the first directory read alongside Settings.
  var firstSettings=loadSettings().then(function(){settingsRecoveryPending=!!settingsLoadError;recoverDashboardSettings()});
  await firstSettings;dashboardWarmArmed=true;
  if(page==="overview"){openRequestedPage();render()} // Resolve the requested page before scheduling secondary work.
  else if(page==="settings"&&!q("#settingsForm"))render(); // Replace only a loading or failed Settings placeholder, never an editable form.
  else if(page==="history"&&q("#historyDevicesPending")&&availableDeviceRegistry())render(); // Resolve a History placeholder when settings supplies the first registry.
  scheduleDashboardWarm(); // Include direct History links after the initial visible reads start.
})();
