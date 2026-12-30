function bindRelayCommands(root){ // Fast readbacks can replace one switch between full views.
  root.querySelectorAll('[data-relay-channel]').forEach(function(el){ // Each action addresses exactly one RO.
    el.onclick=function(){return relayCommand(Number(el.dataset.relayChannel),el.dataset.relayMode,el.dataset.relayRole)}; // Recheck the assignment at the controller.
  }); // End switch bindings.
} // End relay command binding.
function bindDynamic(){ // Bind actions in the currently rendered dashboard view.
 document.querySelectorAll('[data-insight-retry]').forEach(function(button){button.onclick=function(){retryPageCharts(button.dataset.insightRetry)}}); // Let the operator retry a failed chart without reloading the whole dashboard.
 function openControls(section,channel){ // Keep section switches in the same frame as History.
  controlSection=section; // Render the requested set of controls.
  if(page==='controls')render();else navigateDashboard('controls',true); // Reuse the active view when possible.
  if(!channel){window.scrollTo({top:0,behavior:'instant'});return} // A section change should leave the title visible.
  requestAnimationFrame(function(){ // Only a direct output link should scroll beyond the heading.
   var target=page==='controls'&&controlSection===section&&q('#relay-output-'+channel); // Ignore navigation that superseded the jump.
   if(target)target.scrollIntoView({block:'start'}); // Reveal the requested relay after layout.
  }); // End the explicit relay jump.
 } // End section navigation.
 document.querySelectorAll('[data-input-lamp]').forEach(function(button){button.onclick=function(){ // A lamp only reveals its electrical and interpreted readings.
  var channel=Number(button.dataset.inputLamp);selectedInput=channel===selectedInput?0:channel; // Tapping the same lamp dismisses the explanation.
  refreshInputReadbacks(); // Redraw in place so keyboard focus and pending commands survive.
 }}); // Use the same action in Equipment, Terminals and Relays.
 document.querySelectorAll('[data-control-section]').forEach(function(b){b.onclick=function(){openControls(b.dataset.controlSection)}}); // Keep selection on refresh.
 document.querySelectorAll('[data-relay-detail],[data-open-relay-overrides]').forEach(function(b){b.onclick=function(e){e.preventDefault();openControls('relays',Number(b.dataset.relayDetail))}}); // Always resolve the assigned terminal.
 document.querySelectorAll('[data-equipment-settings],[data-power-settings]').forEach(function(link){link.onclick=function(){openEquipmentSettings(link.dataset.equipmentSettings||link.dataset.powerSettings,link)}}); // Every entry uses its device's single editor.
 document.querySelectorAll('[data-add-temperature]').forEach(function(link){link.onclick=function(){openTemperatureSetup(link.dataset.addTemperature,link)}}); // Open only the selected temperature setup on the shared device page.

 document.querySelectorAll('[data-cabin-thermostat]').forEach(function(link){link.onclick=function(){openEquipmentSettings('cabin',link)}}); // Open the thermostat directly from the optional instrument.
 var editor=q('#equipmentPolicyForm');if(editor)bindEquipmentPolicy(editor); // Bind the current sheet once, even on a live refresh.
 document.querySelectorAll('form[data-battery-inline]').forEach(bindEquipmentPolicy); // Battery uses the same controls and validation without opening another page.
 document.querySelectorAll('[data-charge-preset]').forEach(function(button){button.onclick=function(){enableChargePreset(button)}}); // Keep preset activation with its controller.
 refreshPhoneStatus(); // Bind the router accessory after normal page and sheet rendering.
 bindNetworkSettings();
 var directory=q('.settings-navigation'),allSettings=q('#allSettings'),search=q('#settingsSearch'); // Bind the shared desktop and phone directory only on Settings.
 if(directory&&allSettings&&search){ // Leave the other pages independent of Settings.
  var layout=directory.closest('.settings-layout'),buttons=Array.from(directory.querySelectorAll('[data-settings-category]')),panels=Array.from(layout.querySelectorAll('[data-settings-panel]')); // Reuse mounted panels so switching keeps drafts.
  function searchable(value){return value.toLocaleLowerCase().replace(/[\s\u2010-\u2015-]+/g,'')} // Match common spellings such as Wi-Fi, wifi and wi fi.
  function filterSettings(){var term=searchable(search.value); // Compare plain labels and device names without reading input values.
   buttons.forEach(function(button){var panel=panels.find(function(item){return item.dataset.settingsPanel===button.dataset.settingsCategory}); // Match by persistent section identity.
    var entries=Array.from(panel.querySelectorAll('label,h3,h4,.equipment-entry strong')),match=term&&entries.find(function(entry){return searchable(entry.textContent).includes(term)}); // Include named devices and individual preferences.
    var aliases=button.dataset.settingsCategory==='devices'?configuredDevices().map(function(d){return [d.name,d.type,d.connection,d.transport].filter(Boolean).join(' ')}).join(' '):''; // Search installed model and transport descriptions as well as labels.
    button.hidden=!!term&&!searchable(button.textContent+' '+aliases).includes(term)&&!match;button._settingMatch=match||null; // Keep the matching label for navigation.
   }); // Each section appears once, even with several matches.
   directory.querySelectorAll('.settings-family').forEach(function(family){family.hidden=!family.querySelector('button:not([hidden])')}); // Remove empty groups during search.
   q('#settingsEmpty').hidden=buttons.some(function(button){return !button.hidden}); // Show feedback for unmatched terms.
  }
  function markDraft(event){var el=event.target;if(el.id&&el.name&&el.type!=='file'&&el.closest('#settingsForm,.network-form')){el.dataset.settingDraft='1';updateDraftNotice()}} // Keep editable settings attached to their originating control.
  layout.addEventListener('input',markDraft);layout.addEventListener('change',markDraft); // Cover typing, selection and touch switches.
  search.oninput=filterSettings; // Search immediately as the owner types.
  buttons.forEach(function(button){button.onclick=function(){var match=button._settingMatch;selectSettingsSection(button.dataset.settingsCategory);settingsIndexOpen=false;layout.classList.remove('show-index'); // Open the detail without replacing its inputs.
   var target=match&&match.getClientRects().length?match:panels.find(function(panel){return panel.dataset.settingsPanel===settingsSection}).querySelector('h3'); // Focus a visible match or its section heading.
   if(target){target.tabIndex=-1;target.focus({preventScroll:true});target.scrollIntoView({block:'nearest'})} // Support keyboard and touch navigation at the current position.
  }}); // Route every destination through the same action.
  allSettings.onclick=function(){settingsIndexOpen=true;layout.classList.add('show-index');var current=buttons.find(function(button){return !button.hidden&&button.dataset.settingsCategory===settingsSection});(current||search).focus({preventScroll:true});directory.scrollIntoView({block:'nearest'})}; // Return to the directory with drafts and the current query intact.
  search.onkeydown=function(event){if(event.key==='Enter'){var first=buttons.find(function(button){return !button.hidden});if(first){event.preventDefault();first.click()}}}; // Open the first match from the keyboard.
 }
  // Optional output labels are edited in the existing Settings form.

  document.querySelectorAll("[data-page]").forEach(function(el){el.onclick=function(){navigateDashboard(el.dataset.page||"overview",true)}}); // Let the owner operate the transfer switch while the file continues in the background.
  document.querySelectorAll("[data-toggle]").forEach(function(el){el.onclick=function(){var key=el.dataset.toggle;flags[key]=!flags[key];render()}});
  document.querySelectorAll("[data-device]").forEach(function(el){el.onclick=function(event){if(event&&el.tagName==="A")event.preventDefault();detail(el.dataset.device,el)}}); // A device name opens its sheet and leaves the selected tab in place.
  bindRelayCommands(document); // Bind all eight temporary commands.
  document.querySelectorAll("[data-generator]").forEach(function(el){el.onclick=function(){command("generator",el.dataset.generator,el.dataset.generatorValue)}});
  // Direct charger start/stop actions are exposed from the controls page.
  document.querySelectorAll("[data-local-output]").forEach(function(el){el.onclick=function(){command(el.dataset.localOutput,"enable",el.dataset.value)}});
  document.querySelectorAll("[data-solar-controller]").forEach(function(el){el.onclick=function(){command(el.dataset.solarController,"enable",el.dataset.solarValue)}});
  document.querySelectorAll("[data-command-target]").forEach(function(el){el.onclick=function(){var operation=el.dataset.commandOperation||"set",value=el.dataset.commandValue;if(operation==="automatic")value=value==="true";command(el.dataset.commandTarget,operation,value)}}); // Device pages keep their normal persistent commands.
  bindHistoryControls();
  document.querySelectorAll('[data-transfer-details]').forEach(function(transfer){transfer.onclick=function(){showTransferDetails(transfer)};}); // Each inlet, switch and unmetered load opens the read-only transfer report.
  var close=q('#close');if(close&&!hardwareWizard)close.onclick=closeDeviceDetail; // Preserve the setup wizard's own dismissal and focus handling.
  var retry=q("#retrySettings");if(retry)retry.onclick=async function(){retry.disabled=true;retry.textContent="Loading...";await loadSettings();render()};var form=q("#settingsForm");if(form)form.onsubmit=saveSettings; // Settings retains installation, wiring, network, logging and updates.
  var add=q("#addHardware");if(add)add.onclick=function(){openHardwareWizard()};document.querySelectorAll("[data-setup-device]").forEach(function(button){button.onclick=function(){openHardwareWizard(button.dataset.setupDevice)}});document.querySelectorAll("[data-remove-device]").forEach(function(button){button.onclick=function(){openHardwareWizard(button.dataset.removeDevice,true)}});document.querySelectorAll(".save-hardware").forEach(function(button){button.onclick=function(){updateHardwareRecord(button)}});document.querySelectorAll(".remove-hardware").forEach(function(button){button.onclick=function(){removeHardwareRecord(button.dataset.hardwareId)}});
  var generatorDevices=q('[data-generator-devices]');if(generatorDevices)generatorDevices.onclick=function(){selectSettingsSection('devices');window.scrollTo(0,0)}; // Keep the configurable record as the single enable switch.
  var install=q("#installFirmware");if(install)install.onclick=installFirmware;var cancel=q("#cancelFirmware");if(cancel)cancel.onclick=function(){firmwareUpload.cancel=true;showFirmwareProgress("Cancelling...",firmwareUpload.percent)}; // Start or cancel only the controller application transfer.
  var installDashboardButton=q("#installDashboard");if(installDashboardButton)installDashboardButton.onclick=installDashboard; // Bind the signed dashboard installer without changing the firmware route.
  var cancelDashboardButton=q("#cancelDashboard");if(cancelDashboardButton)cancelDashboardButton.onclick=function(){if(firmwareUpload.kind!=="dashboard")return;firmwareUpload.cancel=true;showDashboardProgress("Cancelling dashboard installation...",firmwareUpload.percent)}; // Cancel only the active dashboard transaction and keep its shared lock.
  if(q('#installFirmware')&&firmwareUpload.kind==='firmware')showFirmwareProgress(firmwareUpload.message,firmwareUpload.percent); // Restore the active receipt on return.
  if(q('#installDashboard')&&firmwareUpload.kind==='dashboard')showDashboardProgress(firmwareUpload.message,firmwareUpload.percent,firmwareUpload.verified); // Restore progress without starting a second request.
  var dashboardFile=q('#dashboardFile');if(dashboardFile)dashboardFile.onchange=function(){if(!firmwareUpload.active)showDashboardProgress('',0)}; // Clear the last receipt on a new selection.
  var reloadDashboardButton=q("#reloadDashboard");if(reloadDashboardButton)reloadDashboardButton.onclick=function(){if(firmwareUpload.active)return;window.location.reload()}; // Reload only after the installer has exposed a verified served identity.
  document.querySelectorAll("#overview_battery_mode button").forEach(function(button){button.onclick=saveBatteryMode});
  var refreshButton=q("#refresh");if(refreshButton)refreshButton.onclick=function(){
    if(page!=='history'){if(pageCharts[page])retryPageCharts(page);void refresh();return} // Explicit Refresh renews the visible graph as well as live values.
    if(historyTab==='daily'||historyTab==='totals'){ // Refresh the current range without racing an older response.
      void loadDailyHistory(true); // Join any identical read in progress.
      if(historyTab==='daily'){conceptEventError=false;conceptEventsAt=0;dashboardEventsCache=null;retryPageCharts('battery')} // Give both visible graphs priority over events.
    }
    else if(historyTab==='trends')void loadTrendData(true);
    else if(isEquipmentHistorySection(historyTab))void loadEquipmentHistory(true);
    else if(historyTab==='events')void loadRetainedEvents();else if(historyTab==='storage')void readObsLoggerHealth();else render();
  };
}
