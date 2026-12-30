var diagnosticReports = { // List each diagnostic report and its read-only data source.
  health: ['Health', '/api/v1/health', 'Connections, storage and controller status.'], // Use the live health endpoint for connection and controller measurements.
  snapshot: ['Current readings', '/api/v1/snapshot', 'The latest measurements and operating state for each device.'], // Show the same measurements consumed by the dashboard.
  devices: ['Equipment and controls', '/api/v1/diagnostics', 'Live measurements, control decisions and device communication.'], // Keep equipment communications together with the affected controls.
  checks: ['System checks', '/api/v1/diagnostics/selftest', 'Read-only checks. An unverified result means Solstice has no independent confirmation.'], // Separate source checks from independent physical confirmation.
  storage: ['Storage inventory', '/api/v1/diagnostics/storage', 'Card capacity, partitions and files.'], // Show which files and partitions occupy the card.
  maintenance: ['Card maintenance', '/api/v1/diagnostics/storage/maintenance', 'Card backup, format and restore status.'], // Keep backup and restore progress visible without issuing a maintenance command.
  events: ['Recent events', '/api/v1/events', 'Messages recorded by Solstice in the order returned by the controller.'], // Show recorded messages in controller order.
  battery: ['Battery communications', '/api/v1/diagnostics?jbd_console=1', 'Battery connection, command results and recent messages.'] // Expose battery communication details on demand.
};
var diagnosticGroups = [ // Group common readings by the task a reader is troubleshooting.
  ['Network', 'wifi ethernet hotspot hotspot_radio wired_route wired_probe mdns radio_signals page_writes'], // Group network and page performance measurements.
  ['Battery and charging', 'battery cells protection jbd jbd_console bms controllers solar_automation charge_voltages smartsolar victron solar'], // Keep battery protection and charger details together.
  ['Power and controls', 'ats ac_flow power_balance local_io dc_load_meter inverter_load_meter generator heater relays outputs inputs pzem_dc pzem_ac'], // Associate power measurements with the corresponding controls.
  ['Equipment and communications', 'modular_devices configured_devices devices usb ble bluetooth diagnostics morningstar_poll'], // Group equipment registration and communication interfaces.
  ['Storage and resources', 'storage settings_storage memory history history_queries control_timing logging event_log'], // Place settings recovery and History timing beside storage and RAM use.
  ['Controller', 'version board uptime_s reset_reason clock ota programming rgb_status last_panic boot_id image_id'] // Separate board identity, clock, resets and recovery.
];
var diagnosticNames = { // Translate firmware fields into user-facing labels.
  wifi:'Wi-Fi connection',ethernet:'Ethernet connection',hotspot:'Solstice hotspot',hotspot_radio:'Hotspot radio and clients',wired_route:'Wired network route',wired_probe:'Last wired download test', // Identify each physical and wireless connection.
  mdns:'Local hostname',rs485:'RS-485',ota:'Firmware updates',last_panic:'Last recorded crash',reset_reason:'Reason for restart',image_id:'Firmware fingerprint',boot_id:'Boot identifier', // Explain connection and controller identification fields.
  transfer_id:'Dashboard response ID',prepare_us:'Dashboard preparation (microseconds)',card_load_us:'SD load within preparation (microseconds)', // Match this record to the browser timing for the same page.
  page_writes:'Dashboard page writes',local_or_other:'Local or other connection',offered_bytes:'Bytes offered to socket',offered_kbps:'Server write rate',duration_ms:'Server write duration',age_s:'Age of last measurement',transfers:'Full-page responses',cached_responses:'Cached responses',compressed:'Compressed response',all_bytes_offered:'Entire body offered to socket',connected_at_end:'Client connected at end of write', // Distinguish server-side writes from end-to-end delivery.
  rssi_dbm:'Received signal strength',ntp_synchronized:'Network time received',dhcp:'Address assignment',dns:'DNS server',ip:'IP address',ipv4:'IPv4 address',subnet:'Subnet mask',dhcp_ipv4:'Assigned IP address', // Name addresses, signal readings and clock status.
  phy_11n:'Supports Wi-Fi 4',wired_is_default:'Ethernet is the default route',gateway:'Gateway address',ssid:'Network name',link_mbps:'Ethernet link speed',tx_power_limit_dbm:'Transmit power limit', // Explain radio capabilities and routing choices.
  free_heap:'Available working memory',minimum_free_heap:'Lowest available working memory',web_task_min_free_stack_bytes:'Lowest free HTTP task stack',internal_dma:'Memory available for hardware transfers',allocation_failures:'Memory requests that failed',largest_block_bytes:'Largest available block', // Distinguish heap, worker stack and usable contiguous allocations.
  morningstar_poll:'Charger communication worker',worker_active:'Worker active',request_age_ms:'Current request age',stack_free_bytes:'Worker stack available', // Describe the detached polling owner's health and memory.
  cpu_runtime:'Processor scheduler counters',idle_core_0:'Core 0 recorded idle time',idle_core_1:'Core 1 recorded idle time',counter_unit:'Counter units',counter_bits:'Counter width',counter_note:'How to read these counters',utilization_available:'CPU utilization available', // Explain that scheduler counters are raw measurements rather than utilization percentages.
  psram_total_bytes:'External RAM capacity',psram_free_bytes:'External RAM available',psram_minimum_bytes:'Lowest available external RAM',psram_largest_bytes:'Largest available external RAM block', // Make the external-memory measurements understandable on the diagnostics page.
  history_queries:'History query timing',state_lock_wait_us:'Latest History lock wait',state_lock_max_wait_us:'Longest History lock wait',state_lock_acquisitions:'History lock acquisitions',state_lock_timeouts:'History lock timeouts', // Explain worker contention without suggesting its cause has already been proven.
  active_lock_timeouts:'Lock timeouts during History work',active_lock_max_wait_us:'Longest lock wait during History work', // Distinguish active scans from idle background checks.
  prostar_command_timing:'ProStar command timing',control_passes_during_command:'Control passes during charger request',owner_wait_us:'Time waiting for the charger connection (µs)',connections_opened:'TCP connections opened',connections_reused:'TCP connections reused',exchanges:'Modbus exchanges',open_us:'Battery connection time (µs)',control_passes_during_open:'Control passes during connection',connection_stack_free_bytes:'Connection worker free stack (bytes)',synchronous_fallbacks:'Connections handled by control', // Explain the measured startup work.
  trend_log:'Trends recording',samples_saved:'Samples saved',samples_missed:'Samples missed',write_retries:'Write retries',last_sample_bytes:'Last sample size (bytes)',last_sample_epoch:'Last sample time',index_scans:'Full index checks',index_reuses:'Consecutive indexed writes', // Describe the physical Trends writer.
  events_queued:'Events accepted',events_saved:'Events saved',events_dropped:'Events lost',event_write_retries:'Event write retries', // Distinguish durable event progress from the live list.
  energy_save:'Energy save',capture_us:'Time to capture energy readings',card_write_us:'SD write and verification time',control_passes_during_write:'Control passes during the SD write',foreground_logging_us:'Time logging on the control loop',lifetime_saved:'Lifetime totals saved', // Explain the measured effect of keeping SD waits off the control loop.
  control_timing:'Control timing',longest_pass:'Longest control pass',latest_slow_pass:'Latest pass over 250 ms',slow_pass_count:'Passes of 250 ms or longer',service_us:'Time in slowest service',hold_us:'Time holding control state', // Explain the same-pass timing measurements in Health.
  control_lock_hold_us:'Latest control-loop lock duration',control_lock_max_hold_us:'Longest control-loop lock duration',charger_service_us:'Latest charger service duration',charger_service_max_us:'Longest charger service duration', // Present the measured control and charger timing alongside the worker waits.
  jbd_console:'Battery communications',ats:'Transfer switch',ac_flow:'AC power sources',dc_load_meter:'DC load meter',local_io:'Wired inputs and outputs',rgb_status:'Indicator light', // Use familiar equipment and input names.
  settings_storage:'Settings storage',generation:'Settings revision',settings_active:'Saved settings active',recovery_mounted:'Recovery storage mounted',recovery_quarantined:'Recovery storage paused after an error',recovery_only:'Using recovery settings only',change_prepared:'Settings change awaiting completion', // Explain settings persistence without exposing its contents.
  identity_change_drops:'Advertisements discarded after equipment changes', // Distinguish queued old-device packets from ordinary radio failures.
  safe_authority:'Fresh battery data available for control',io_assignments_valid:'Input and output assignments valid',device_ids_unique:'Each device has a unique identifier',physical_actuation_verified:'Physical output operation verified', // Explain which safety and consistency checks passed.
  client_mdns_verified:'Local hostname verified from a client',battery_basic_fresh:'Battery readings up to date',battery_cells_fresh:'Cell readings up to date',camper_load_meter_fresh:'Load meter readings up to date', // Separate observed operation from recent device readings.
  retained:'Retained record',fresh:'Readings up to date',readback_matched:'Device confirmed the requested value',acknowledged:'Device acknowledged the request',epoch:'Clock time', // Identify communication acknowledgement and measurement freshness.
  bms:'Battery management system',jbd:'Battery management system',ble:'Bluetooth Low Energy',soc:'State of charge',soh:'State of health',nvs:'Saved settings',psram:'External RAM', // Expand battery and storage abbreviations.
  rx:'Received',tx:'Transmitted',do:'Relay output',di:'Digital input',irq:'Interrupt',pcb:'Circuit board',mac:'Hardware address',crc:'Checksum',pdu:'Protocol message',uart:'Serial port' // Expand common communication and wiring abbreviations.
};
var diagnosticUnits={dbm:'dBm',db:'dB',pct:'%',mv:'mV',ma:'mA',ah:'Ah',wh:'Wh',kwh:'kWh',kw:'kW',w:'W',v:'V',a:'A',c:'°C',hz:'Hz',khz:'kHz',mhz:'MHz',mbps:'Mbps',ms:'ms',us:'µs',s:'s',bytes:'bytes'}; // Attach measurement units only to recognized key suffixes.
function diagnosticLabel(key){ // Build a readable field label while preserving approved equipment names.
  if(Object.prototype.hasOwnProperty.call(diagnosticNames,key))return diagnosticNames[key]; // Prefer a field-specific translation when available.
  var words=String(key).replace(/([a-z])([A-Z])/g,'$1 $2').toLowerCase().split(/[_\s-]+/); // Split firmware and camel-case names into individual words.
  if(words.length>1 && diagnosticUnits[words[words.length-1]])words.pop(); // Move the unit next to the measured value.
  var text=words.map(function(w){return diagnosticNames[w]||({ac:'AC',dc:'DC',usb:'USB',tcp:'TCP',http:'HTTP',id:'ID',sd:'SD',spi:'SPI',rtc:'Clock',ram:'RAM',led:'LED'}[w])||w}).join(' '); // Preserve conventional capitalization of electrical and networking terms.
  return text.charAt(0).toUpperCase()+text.slice(1); // Capitalize only the first character of the resulting label.
}
function diagnosticDisplay(key,value){ // Format one measurement according to its type and source.
  if(key==='recovery_mounted'&&(value===null||value===undefined))return 'Not checked'; // Distinguish an untested recovery filesystem from a failed mount.
  if(value===null||value===undefined||value==='')return /verified|confirmed/.test(key)?'Unverified':'Unavailable'; // Distinguish missing verification from an unavailable reading.
  if(typeof value==='boolean')return value?'Yes':'No'; // Render boolean observations consistently.
  if(typeof value==='number'){ // Handle numeric units without treating zero as missing.
    if(key==='epoch'&&value>0)return new Date(value*1000).toLocaleString(); // Display measured Unix time using the reader's local clock.
    var unit=diagnosticUnits[key.split('_').pop()]; // Look up the unit embedded in a measured field name.
    if(key==='free_heap'||key==='minimum_free_heap')unit='bytes'; // Recognize the legacy heap fields that omit a byte suffix.
    if(unit==='bytes'&&value>=1048576)return number(value/1048576,1,' MiB'); // Make large capacities readable in binary megabytes.
    if(unit==='bytes'&&value>=1024)return number(value/1024,1,' KiB'); // Show smaller allocations in binary kilobytes.
    return String(value)+(unit?' '+unit:''); // Retain the supplied precision for other values.
  }
  if(/^[a-z][a-z0-9]*(?:[_-][a-z0-9]+)+$/.test(value)&&/(?:state|status|mode|phase|result|reason_code)$/.test(key))return diagnosticLabel(value); // Translate known state codes while preserving names, identifiers and messages.
  return String(value); // Keep arbitrary textual measurements exactly as supplied.
}
function diagnosticTree(key,value,depth,caption){ // Render a nested object or a single measurement.
  var title=caption||diagnosticLabel(key); // Prefer the identity attached to a device or event record.
  if(value===null||typeof value!=='object')return row(title,diagnosticDisplay(key,value)); // Use escaped measurement rows for leaf values.
  var entries=Object.entries(value).filter(function(pair){return pair[0]!=='public_log'}); // Represent file access with its link instead of a separate metadata row.
  if(!entries.length)return row(title,Array.isArray(value)?'None reported':'No readings'); // Explain an empty result without hiding the group.
  var isArray=Array.isArray(value); // Treat list entries differently from named object fields.
  var children=entries.map(function(pair){ // Expand each nested value only under its corresponding group.
    var child=pair[1],name=pair[0]; // Keep the original object key for value formatting.
    if(isArray)name=child&&typeof child==='object'?(child.name||child.message||child.id||child.dhcp_ipv4||child.timestamp||('Item '+(Number(name)+1))):'Item '+(Number(name)+1); // Use device names and event messages before falling back to entry position.
    var detail=diagnosticTree(String(name),child,depth+1,isArray?String(name):null); // Render the inventory entry using its own identity.
    if(!PREVIEW&&key==='files'&&child&&child.public_log===true&&typeof child.name==='string')detail+='<div class="health-links">'+directoryLink('Read first 16 KiB of '+child.name,'/api/v1/diagnostics/storage/file?offset=0&name='+encodeURIComponent(child.name))+'</div>'; // Offer bounded read-only access to public measurement logs.
    return detail; // Preserve the original spelling of an equipment or event caption.
  }).join(''); // Join nested readings in their reported order.
  return '<details class="diagnostic-detail"><summary>'+escapeHtml(title)+(isArray?' ('+entries.length+')':'')+'</summary><div class="rows">'+children+'</div></details>'; // Offer expandable detail and show the size of a reported list.
}
function diagnosticSections(data){ // Place the measurements into the same sections for each report.
  if(Array.isArray(data))return diagnosticTree('Entries',data,0); // Retain a top-level array in controller order.
  var remaining=new Set(Object.keys(data).filter(function(k){return k!=='next_cursor'})); // Track every key so unknown fields remain visible.
  var sections=diagnosticGroups.map(function(group){ // Walk the supported diagnostic group definitions.
    var keys=group[1].split(' ').filter(function(k){return remaining.delete(k)}); // Claim only keys present in this response.
    return keys.length?card(group[0],keys.map(function(k){return diagnosticTree(k,data[k],0)}).join('')):''; // Skip empty headings and render every matched field.
  });
  if(remaining.size)sections.push(card(sections.some(Boolean)?'Additional readings':'Results',Array.from(remaining,function(k){return diagnosticTree(k,data[k],0)}).join(''))); // Retain additional measurements introduced by newer firmware.
  return sections.join(''); // Return the complete grouped report.
}
function healthOverview(h){ // Build the short connection summary from reported values.
  var wifi=h.wifi||{},eth=h.ethernet||{},ap=h.hotspot||{},store=h.storage||{}; // Allow older firmware to omit individual types of readings.
  function link(value){return value===true?'Connected':value===false?'Disconnected':'Unavailable'} // Keep disconnected and unavailable distinct.
  var rows=row('Wi-Fi',wifi.idle_reason==='wired_gateway'?'Standby · Ethernet connected':wifi.paused?'Paused while hotspot is on':wifi.online&&wifi.ssid?wifi.ssid:link(wifi.online))+ // Show the actual Wi-Fi network or reason the station is paused.
    row('Ethernet',eth.online&&eth.ip?'Connected · '+eth.ip:link(eth.online))+ // Identify the wired controller address when Ethernet is online.
    row('Solstice hotspot',ap.online===true?(ap.forwarding?'On · sharing internet':'On · local access'):ap.online===false?'Off':'Unavailable')+ // Distinguish a local hotspot from active internet sharing.
    (wifi.online&&wifi.dns?row('Wi-Fi DNS server',wifi.dns):'')+ // Identify where the controller sends hostname lookups.
    row('Log storage connection',store.online===true?'Connected':store.online===false?'Unavailable':'Unknown')+ // Display the current storage availability.
    (h.settings_storage&&h.settings_storage.state?row('Settings storage',h.settings_storage.state):'')+ // Make a missing card or recovery state visible without opening details.
    row('Firmware',h.version||'Unavailable'); // Show the running firmware identity as reported.
  return card('At a glance',rows); // Keep the essential measurements above the detailed groups.
}
function networkPerformanceOverview(h){ // Summarize actual network measurements without implying internet speed or confirmed browser delivery.
  var writes=h.page_writes||{},wifi=h.wifi||{}; // Support firmware that has not yet published these readings.
  if(!h.page_writes)return ''; // Avoid an empty performance card without a page measurement.
  function writeText(sample){ // Describe one last observed full-body server write.
    if(!sample||!sample.transfers)return 'No full-page sample yet'; // Leave unmeasured routes explicitly unavailable.
    var seconds=Number(sample.duration_ms)/1000; // Convert the recorded server duration into readable seconds.
    return (sample.all_bytes_offered?'All bytes offered':'Interrupted after '+sample.offered_bytes+' bytes')+' · '+seconds.toFixed(2)+' s · '+Number(sample.offered_kbps).toFixed(1)+' kbps'; // Describe the write without claiming the browser received it.
  }
  var rows=row('Page write',writeText(writes.local_or_other)); // Show the most recent server-side page measurement.
  var navigation=typeof performance!=='undefined'&&typeof performance.getEntriesByType==='function'?performance.getEntriesByType('navigation')[0]:null; // Read this browser's existing page-navigation timing without another request.
  if(navigation&&Number.isFinite(navigation.responseEnd)&&Number.isFinite(navigation.requestStart)&&navigation.responseEnd>navigation.requestStart)rows+=row('This browser response',((navigation.responseEnd-navigation.requestStart)/1000).toFixed(2)+' s'); // Show observed network response time separately from server write timing.
  try{const raw=sessionStorage.getItem('SolsticeHistoryReadTiming'),last=raw&&raw.length<=4096?JSON.parse(raw):null; // Read timing from the same tab before it navigated to Health.
   if(last&&last.format===1){ // Older dashboards simply omit this local measurement.
    const status={loading:'Loading',ready:'Ready',partial:'Partial coverage',cancelled:'Cancelled',interrupted:'Interrupted',unavailable:'Unavailable'}[last.status]||'Unavailable'; // Keep internal status codes out of the report.
    rows+=row('Last History read',status); // Distinguish active work from a completed graph read.
    if(Number.isFinite(last.first_values_ms))rows+=row('History first values',(last.first_values_ms/1000).toFixed(3)+' s'+(last.cached_first_values?' · Browser cache':'')); // This measures data availability, not canvas presentation.
    if(Number.isFinite(last.complete_ms))rows+=row('History read finished',(last.complete_ms/1000).toFixed(3)+' s'); // Keep complete coverage separate from the first usable result.
    if(Number.isSafeInteger(last.controller_requests))rows+=row('Prepared requests observed',String(last.controller_requests)); // Shared requests remain observations rather than exclusive attribution.
    rows+=row('History timing scope','This browser tab; values ready before chart painting'); // State the practical boundary of these local timings.
   } // Timing metadata contains no commands, credentials or measurement samples.
  }catch(error){} // Unavailable browser storage must not hide controller diagnostics.
  if(typeof wifi.rssi_dbm==='number')rows+=row('Wi-Fi signal',wifi.rssi_dbm+' dBm'); // Show the current measured signal when available.
  return card('Network performance',rows+row('Page measurements','Server writes do not prove browser delivery; browser response excludes rendering')); // State the practical limit of both readings.
}
function recordingHealth(data){ // Use the controller's counters, with no extra requests while navigating or drawing graphs.
  var counters=data.control_timing&&data.control_timing.trend_log||data.trend_log; // Support the full diagnostic response and a compact health response.
  if(!counters)return ''; // Do not manufacture an all-clear when a controller did not supply its readings.
  var interval=Number(data.storage&&data.storage.interval_s),now=Number(data.clock&&data.clock.epoch),last=Number(counters.last_sample_epoch); // Compare the two timestamps only when both came from this snapshot.
  var age=now>=last&&last>0?now-last:null,pending=Number(counters.queue_depth); // A waiting SD write is distinct from a dropped capture.
  var status=data.storage&&data.storage.online===false?'Storage offline':pending>0?'Writing to card':last<=0?'Waiting for first sample':age==null||!(interval>0)?'Timing unavailable':age>interval+1?'Save overdue':'On schedule'; // Describe current service separately from previous events.
  var rows=row('Recorder',status)+row('Last saved',age==null?'Unavailable':age+' s ago')+row('Sample interval',interval>0?interval+' s':'Unavailable'); // Use seconds to reveal a late write before another full cycle passes.
  var names={samples_saved:'Saved',samples_missed:'Missed',schedule_missed:'Deadlines missed',capture_failures:'Capture failures',queue_overflows:'Queue overflows',write_retries:'Write retries',queue_depth:'Waiting to write'}; // Keep the counters comparable with the firmware.
  Object.keys(names).forEach(function(key){if(Number.isSafeInteger(counters[key]))rows+=row(names[key],String(counters[key]))}); // Never report an absent value as zero.
  var prior=Number(counters.previous_sample_epoch),first=Number(counters.first_sample_epoch); // Both values identify stored timestamps, without inferring power through restart.
  if(prior>0&&first>prior)rows+=row('Across restart',(first-prior)+' s between saves'); // Show real continuity on a warm boot.
  return card('History recorder',rows+'<p class="concept-foot">Counts since restart. Delayed card writes retry automatically.</p>'); // Leave technical detail on the diagnostics page.
} // End recorder health summary.
function chargerCoverageReport(data){ // Use the exact counters from this diagnostic snapshot without another history request.
  var source=data.daily_energy&&data.daily_energy.controllers; // Daily records remain independent of current charger availability.
  if(!Array.isArray(source)||!source.length)return ''; // An unconfigured installation has no charger report.
  var readings=source.map(function(entry){ // Report each charger independently instead of labeling an entire week incomplete.
    var device=(data.controllers||[]).find(function(c){return c.id===entry.controller}); // Resolve the name from the same snapshot.
    return row(device&&device.name||entry.controller,dailyCoverageText([entry],false)); // Show actual missing time only in diagnostics.
  }).join(''); // Keep disabled records identifiable by their stored identity.
  return card('Solar energy measurement today',readings+'<p class="concept-foot">Time without a power reading since midnight. The graph stores separate samples.</p>'); // Keep energy integration distinct from missing graph records.
} // No estimator or change to the stored data.
function beginDiagnosticPage(){ // Open one report on demand without dashboard polling.
  q('#version').textContent='Diagnostics';document.title='Health · Solstice'; // Identify the health view in the browser tab.
  document.body.classList.add('reading-health'); // Apply the established report layout.
  var params=new URLSearchParams(location.search), selected=params.get('report')||'health'; // Read the requested report from its navigation URL.
  if(!Object.prototype.hasOwnProperty.call(diagnosticReports,selected))selected='health'; // Fall back to Health for unknown report names.
  var report=diagnosticReports[selected],app=q('#app'),cursor=selected==='storage'?params.get('cursor'):null; // Keep the current storage page in the URL for refresh and browser Back.
  var endpoint=report[1]+(cursor&&/^\d{1,10}$/.test(cursor)?'?cursor='+encodeURIComponent(cursor):''); // Resolve the report endpoint and shared content container.
  var back=PREVIEW?location.pathname:'/',base=PREVIEW?'?health=1&report=':'/health?report='; // Keep offline previews within the preview document.
  q('#nav').hidden=true;q('#previewtools').hidden=true; // Use the report links in place of the normal dashboard controls.
  app.innerHTML=directoryLink('‹ Dashboard',back)+sectionTitle('',report[0],report[2])+ // Reuse the dashboard's page heading and explanatory text.
    '<nav aria-label="Diagnostic reports" class="health-links">'+Object.keys(diagnosticReports).map(function(k){return '<a '+(k===selected?'aria-current="page" ':'')+'href="'+base+k+'">'+escapeHtml(diagnosticReports[k][0])+'</a>'}).join('')+'</nav>'+ // Provide an accessible link for every diagnostic report.
    '<p id="healthStamp" role="status" class="muted">Loading readings…</p><div id="healthReadings" class="health-readings"></div>'+ // Expose loading and refresh feedback to assistive technology.
    '<div class="health-links"><a href="'+(PREVIEW?'?directory=1':'/pages')+'">All pages</a>'+(PREVIEW?'':'<a href="'+escapeHtml(endpoint+(endpoint.includes('?')?'&':'?')+'format=json')+'">Raw data</a>')+'</div>'; // Keep the dashboard, directory and raw API accessible from the report.
  var reading=false,lastGood=''; // Track the latest successful refresh while another one is pending.
  async function read(){ // Fetch only the selected report.
    if(reading)return;reading=true;q('#refresh').disabled=true; // Prevent duplicate requests from repeated refresh clicks.
    try{ // Handle transport failures without discarding existing readings.
      var data; // Keep the selected response scoped to this request.
      if(PREVIEW){ // Provide isolated examples when rendering the offline preview.
        var previews={health:{version:'Preview',wifi:{online:true,ssid:'Camper Wi-Fi',rssi_dbm:-62},ethernet:{online:true,ip:'192.168.0.1'},hotspot:{online:false},page_writes:{local_or_other:{transfers:1,duration_ms:850,offered_bytes:100000,offered_kbps:941.2,all_bytes_offered:true}},storage:{online:true},settings_storage:{state:'Memory card',generation:1,settings_active:true,recovery_mounted:true,recovery_quarantined:false,recovery_only:false,change_prepared:false}}, // Use synthetic status fields only in the offline dashboard.
          devices:mock,snapshot:mock,checks:{device_ids_unique:true,physical_actuation_verified:null}, // Share the example inventory across both equipment reports.
          events:[{sequence:1,epoch:1728000000,monotonic_ms:1250,severity:'info',source:'Storage',message:'Example card mounted'}], // Exercise the event list with an explicitly simulated entry.
          storage:{raw_card_bytes:64000000000,filesystem_bytes:63900000000,used_bytes:1048576,sector_zero_read:true,boot_signature:true,fat_boot_at_sector_zero:false, // Show capacity and the partitioned layout.
            partition_entries:[{type:12,first_sector:2048,sector_count:124997952}],files:[{name:'events.jsonl',directory:false,bytes:512,public_log:true}],scope:'logs',listing_complete:true,next_cursor:null}, // Show a completed public file listing.
          maintenance:{state:'normal',loaded:true,logging_paused:false,format_attempted:false,format_reboot_pending:false,card_online:true,raw_card_bytes:64000000000,restore_files:[], // Represent ordinary logging without a pending format.
            checkpoint_storage:{mounted:true,partition_present:true,total_bytes:1048576,used_bytes:8192,failure:''},storage_busy:false}, // Include nested checkpoint readings.
          battery:{busy:false,result:'Example reply',tx_ms:1000,rx_ms:1040,response_received:true,response_status:0,tx_hex:'DD A5 05 00 FF FB 77',rx_hex:'DD 05 00 02 01 41 FF BC 77', // Simulate a read-only exchange with a fictional identity.
            trace:[{sequence:1,ms:1000,direction:'tx',hex:'DD A5 05 00 FF FB 77'},{sequence:2,ms:1040,direction:'rx',hex:'DD 05 00 02 01 41 FF BC 77'}]}}; // Render both directions without opening a transport.
        data=previews[selected]; // Select the example for the current report.
      }else{ // Fetch real hardware measurements only in the embedded application.
        var response=await fetchWithTimeout(endpoint,{cache:'no-store',headers:{Accept:'application/json'}},12000); // Bound the request and explicitly select machine-readable data.
        if(!response.ok)throw Error('Controller returned HTTP '+response.status);data=await response.json(); // Check the HTTP result before rendering measurements.
      }
      if(!data||typeof data!=='object')throw Error('Invalid response'); // Reject invalid or missing response bodies.
      var root=q('#healthReadings'),open=new Set(Array.from(root.querySelectorAll('details[open]'),function(d){return d.dataset.path})); // Remember which details were open before refreshing.
      var recorder=selected==='snapshot'?data:null; // The snapshot already contains the recorder and charger details.
      if(selected==='health'&&!PREVIEW){ // Supplement Health only when the operator opens it, never on a dashboard visit.
        try{ // Preserve the rest of Health if a separate diagnostic response fails.
          var snapshot=await fetchWithTimeout(diagnosticReports.snapshot[1],{cache:'no-store',headers:{Accept:'application/json'}},5000); // Read the bounded live snapshot without scanning the log.
          if(snapshot.ok){var latest=await snapshot.json();if(latest&&(!latest.boot_id||!data.boot_id||latest.boot_id===data.boot_id))recorder=latest} // Ignore a reply from a different boot.
        }catch(error){recorder=null} // Leave unavailable diagnostics distinct from healthy readings.
      } // Other reports keep their original single request.
      var monitoring=recorder?recordingHealth(recorder)+chargerCoverageReport(recorder):selected==='health'&&!PREVIEW?card('History recorder',row('Recorder','Unavailable')):''; // Keep troubleshooting details out of the equipment workflow.
      root.innerHTML=(selected==='health'?healthOverview(data)+monitoring+networkPerformanceOverview(data):monitoring)+diagnosticSections(data); // Display recorder service and energy coverage as separate results.
      if(selected==='storage'&&data.listing_complete===false&&Number.isSafeInteger(data.next_cursor)&&data.next_cursor>Number(cursor||0))root.insertAdjacentHTML('beforeend','<nav class="health-links">'+directoryLink('Next files',base+'storage&cursor='+data.next_cursor)+'</nav>'); // Continue the exact bounded inventory and preserve browser Back. // Build the summaries and full detail from the same response.
      Array.from(root.querySelectorAll('details')).forEach(function(d){ // Restore the user's open sections after a refresh.
        var parent=d.parentElement.closest('details'); // Find the parent section for nested groups.
        d.dataset.path=(parent?parent.dataset.path:'/')+'/'+d.firstElementChild.textContent; // Track nested sections by their full label path.
        d.open=open.has(d.dataset.path); // Reopen previously expanded readings.
      });
      lastGood=new Date().toLocaleTimeString();q('#healthStamp').textContent=PREVIEW?'Example readings':'Updated '+lastGood; // Timestamp only successfully refreshed readings.
      q('#onlineText').textContent=PREVIEW?'Preview':'Connected';q('#online').classList.add('live');if(data.version)q('#version').textContent=data.version; // Update the header after a successful fetch.
    }catch(e){ // Keep the previous readings on a failed retry.
      q('#healthStamp').textContent=(lastGood?'Showing readings from '+lastGood+'. ':'')+'Could not refresh. '+(e.name==='AbortError'?'Request timed out':e.message)+'.'; // Report the failure and identify any retained measurements.
      q('#onlineText').textContent='Unavailable';q('#online').classList.remove('live'); // Reflect the failed refresh in the connection indicator.
    }finally{reading=false;q('#refresh').disabled=false} // Release the refresh control on every completion path.
  }
  q('#refresh').onclick=read;read(); // Wire the refresh action and request the initial readings.
}
