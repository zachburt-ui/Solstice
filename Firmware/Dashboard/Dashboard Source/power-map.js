function configuredBankMonitor(){ // Resolve only the chosen enabled bank instrument, preserving a stale explicit selection.
 var id=settings&&settings.battery_monitor_id||'auto',connectedJbd=configuredBattery(),meters=configuredType('SmartShunt').filter(function(d){return d.role==='Battery bank'}); // Battery displays and controls resolve the same paired device.
 if(id==='auto'||id==='voltage_only')return connectedJbd||meters[0]||null; // Keep only the actual JBD owner eligible for automatic selection.
 return (Array.isArray(state?.battery?.packs)?configuredType('JBD').find(function(d){return d.id===id}):connectedJbd&&connectedJbd.id===id?connectedJbd:null)||meters.find(function(d){return d.id===id})||null; // A named non-owner JBD cannot display the singleton stream.
} // End configured bank selection.
function batteryBankReadings(){ // One source for the overview, battery page and instantaneous flow.
 var source=configuredBankMonitor(),battery=state&&state.battery||{},bms=jbdReadingsFor(source)||{},cfg=settings||{},limited=cfg.battery_monitor_id==='voltage_only'; // Retain battery-specific probes separately.
 if(!source)return null; // No configured meter or battery means no bank view.
 var isBms=source.type==='JBD',meter=(state&&state.device_meters||[]).find(function(x){return x.id===source.id}); // Resolve per-instance readings on earlier firmware.
 var data=battery.bank&&battery.bank.id===source.id&&battery.bank.voltage_only===limited?battery.bank:isBms?bms:meter||{}; // Never show a different instrument behind a newly edited name.
 var live=!stateLoadError&&data.fresh===true,detail=Object.assign({},isBms?bms:{}); // A selected shunt does not own BMS permissions or cells.
 detail.id=source.id;detail.name=source.name||'Battery';detail.fresh=live;detail.voltage_only=limited; // Keep identity visible while waiting for the first reading.
 detail.voltage_v=live?(data.voltage_v??data.voltage_sense_v??null):null; // Keep the real reading's original units.
 detail.current_a=live&&!limited?data.current_a??null:null;detail.power_w=live&&!limited?data.power_w??null:null; // Unknown current is not idle.
 detail.soc_pct=live&&!limited&&historyFinite(data.soc_pct)&&data.soc_pct>=0&&data.soc_pct<=100?Number(data.soc_pct):null; // Never derive a percentage from voltage alone.
 detail.nominal_capacity_ah=Number(cfg.battery_capacity_ah)>0?Number(cfg.battery_capacity_ah):isBms&&bms.fresh?bms.nominal_capacity_ah??null:null; // Use configured capacity or a real pack report.
 detail.remaining_ah=isBms&&live&&!limited?bms.remaining_ah??null:null; // A shunt percentage is not a measured amp-hour count.
 detail.flow_state=isBms&&live&&!limited&&['Charging','Discharging','Idle'].includes(bms.flow_state)?bms.flow_state:!historyFinite(detail.current_a)?'Unavailable':detail.current_a>.05?'Charging':detail.current_a<-.05?'Discharging':'Idle'; // Maintain the same dead band as the controller.
 return detail; // Keep source snapshot immutable.
} // End bank view model.
function deviceFlowColour(id,kind){
  var device=configuredDevice(id),type=device&&device.type;
  // Use one charger palette across live flow, daily energy and legends.
  if(type==='SmartSolar30'||/^smartsolar/i.test(id))return '#69bcff'; // Keep the charger colour stable across cards and charts.
  if(type==='TriStar60'||/^tristar/i.test(id))return '#62e7c0'; // Keep the charger colour stable across cards and charts.
  if(type==='ProStar40'||/^prostar/i.test(id))return '#ffc265'; // Keep the charger colour stable across cards and charts.
  if(type==='SunSaverMPPT'||/^sunsaver/i.test(id))return '#e3e9e5';
  if(kind==='solar')return '#8fdec2';
  if(type==='AC Charger'||kind==='line_power'||kind==='shore')return '#f495bd'; // Apply the shared AC source colour.
  if(type==='Renogy')return '#c373ff';
  if(type==='Generator'||kind==='generator')return '#b6cf98';
  if(kind==='loads'||id==='inverter_ac_route'||id==='inverter_load_meter')return '#54a5ff';
  return '';
}
function mapEquipmentColour(id,kind,ac){ // Keep equipment identity independent from conductor colour.
  if(kind==='solar')return '#91ffdf'; // DC has one colour on the schematic, independent of chart series.
  if(ac)return '#62adff'; // Blue identifies the AC equipment and load endpoints.
  return '#b2ffe4'; // DC battery and charging equipment use the Solstice emerald family.
}
function flowWireColour(domain,powered){ // Use the electrical domain, not the connected device's icon.
  var light=document.documentElement.dataset.theme==='light'; // Keep lines readable in both display themes.
  return powered?(domain==='ac'?(light?'#205c9e':'#62adff'):(light?'#087e58':'#b2ffe4')):(light?'#9ba6a1':'#42484a'); // Static graphite does not imply measured power.
}
function flowWattsText(watts){ // Distinguish an active sub-watt reading from a measured zero in the diagram.
 if(!historyFinite(watts))return ''; // Missing power uses the device state instead.
 var value=Math.abs(Number(watts));return value>0&&value<0.1?'Less than 0.1 W':number(value,value>0&&value<100&&value%1?1:0,' W'); // Direction has its own label.
}
function liveSolarSum(items){ // Match the DC diagram and both battery summaries at the same displayed precision.
 return items.reduce(function(sum,c){var value=liveFlowWatts(c.id);return sum+(historyFinite(value)?Math.round(value*10):0)},0)/10; // Never accumulate an inactive-stage register as delivered watts.
} // End displayed solar sum.
function flowTotals(){ // Use only the measurements that belong to the visible system.
 var pack=batteryBankReadings()||{},live=!stateLoadError&&pack.fresh===true; // Never imply that a previous pack is still online.
 var pct=live&&historyFinite(pack.soc_pct)?number(pack.soc_pct,0,'%'):'—',watts=live&&historyFinite(pack.power_w)?Number(pack.power_w):null; // A missing reading differs from zero.
 var solar=stateLoadError?[]:powerFlowSolarControllers().filter(function(d){return historyFinite(d.charge_power_w)}); // Exclude controllers without a fresh sample.
 var total=solar.length?flowWattsText(liveSolarSum(solar)):'—'; // Preserve a measured night-time zero.
 var direction=watts===null?'Battery power':watts>0?'Charging':watts<0?'Discharging':'Battery power'; // Direction names convey the sign even without colour.
 var cells=[['Battery',pct,'battery'],[direction,watts===null?'—':flowWattsText(watts),'battery'],[solar.length&&solar.length<configuredSolarDevices().length?'Solar · partial':'Solar',total,'controllers']]; // Keep a partial sum distinct from a fleet total.
 return '<div class="flow-totals">'+cells.map(function(cell){return '<button type="button" data-page="'+cell[2]+'"><span>'+cell[0]+'</span><b>'+escapeHtml(cell[1])+'</b></button>'}).join('')+'</div>'; // Give the three readings direct links to their detail pages.
} // The detailed daily balances remain available below the schematic.
function overviewNow(){ // Put the live energy balance ahead of daily counters and equipment setup.
 var b=batteryBankReadings()||{},hasPower=b.fresh&&historyFinite(b.power_w),pack=hasPower?Number(b.power_w):null; // Use the same signed battery sample as the Battery tab.
 var reporting=powerFlowSolarControllers().filter(function(c){return historyFinite(c.charge_power_w)}),solar=liveSolarSum(reporting); // Count only fresh measurements.
 var direction=hasPower?(pack>0?'Battery charging':pack<0?'Battery discharging':'Battery reading'):(reporting.length?'Solar generation':'Power unavailable'); // Never attribute the whole balance to one charger or heater.
 var value=hasPower?pack:reporting.length?solar:null,headline=historyFinite(value)?flowWattsText(value):'—'; // Preserve the measured zero and sub-watt precision.
 var hasBattery=!!configuredBankMonitor(),facts=[]; // Show context only when the underlying reading exists.
 if(hasBattery&&b.fresh&&historyFinite(b.voltage_v))facts.push(['Voltage',number(b.voltage_v,2,' V')]);
 if(hasBattery&&b.fresh&&historyFinite(b.current_a))facts.push(['Current',number(b.current_a,2,' A')]); // The gauge already shows state of charge.

 if(hasPower&&reporting.length)facts.push([reporting.length===configuredSolarDevices().length?'Solar':'Reporting solar',flowWattsText(solar)]); // Identify incomplete coverage without implying zero.
 if(heaterDrawReading()!==null)facts.push(['Heater','\u2248'+flowWattsText(heaterDrawReading()/10)]); // Keep the live estimate beside the actual battery reading.
 var readings=facts.map(function(f){return '<div><dt>'+escapeHtml(f[0])+'</dt><dd>'+escapeHtml(f[1])+'</dd></div>'}).join(''); // Keep label and value paired on all screen sizes.
 return '<section class="energy-now" aria-labelledby="now-title">'+(hasBattery?reserveGauge(false,false,false,true):'<span class="energy-now-icon" aria-hidden="true">'+glyph('solar')+'</span>')+'<div class="now-head"><h2 id="now-title">'+direction+'</h2><strong class="now-reading">'+escapeHtml(headline)+'</strong></div><dl>'+readings+'</dl>'+(hasBattery?overviewBatteryTemperature(b):'')+(hasBattery?chargeTargetSummary(b.fresh&&historyFinite(b.soc_pct)?Number(b.soc_pct):null):'')+'</section>'; // All headline information is available without opening a detail.
}
function mapDevice(id,kind,label,watts,status,displayLabel,estimated,permission){ // Render the saved equipment identity, its measured power and its operating state.
  var configured=devicePresentation(id),name=displayLabel||configured.name||label,colour=mapEquipmentColour(id,kind,false),fault=kind==='solar'&&!!status; // The solar status argument is the existing charger-fault result.
  var reading=(estimated&&watts>0?'\u2248':'')+flowWattsText(watts),idle=historyFinite(watts)&&Math.abs(Number(watts))<(kind==='solar'?0.1:0.000001),zero=historyFinite(watts)&&Number(watts)===0,secondary=zero&&status&&id!=='battery'?status:reading||status||'Unavailable'; // Prefer the specific idle or fault indication when a zero would repeat it.
  var enable=permission===undefined?'':chargerEnableMark(permission); // Instrument-only devices keep their existing reading.
  var value=enable&&!reading&&!status?'':'<span class="flow-reading'+(reading&&!(zero&&status&&id!=='battery')?' flow-watts':'')+'">'+liveStatusText(secondary)+'</span>'; // Omit duplicate activity text for an unmetered enable relay.
  return '<button class="map-device" data-device="'+escapeHtml(id)+'"'+(idle?' data-idle':historyFinite(watts)&&Math.abs(Number(watts))>0?' data-producing':'')+(fault?' data-flow-fault':'')+(colour?' style="--device-color:'+colour+'"':'')+' title="'+escapeHtml(deviceHoverText(id))+'" type="button"><span class="object" aria-hidden="true">'+glyph(configured.icon||kind)+'</span><strong>'+escapeHtml(name)+'</strong>'+value+enable+(reading&&status&&(!zero||id==='battery')?'<em>'+liveStatusText(status)+'</em>':id==='loads'&&!reading&&status?'<em>Watts unknown</em>':'')+'</button>'; // The entire equipment cell opens its existing details.
}
function chargerFault(c){
  if(!c||!c.fresh)return '';
  var kind=c.kind||c.type,bits=Number(c.fault_bits)>>>0;
  if(kind==='ProStar40'||kind==='TriStar60'){
    if(bits&8)return 'High battery voltage';
    if(bits&16)return 'High solar voltage';
    if(kind==='ProStar40'){
      if(bits&32)return 'Charger settings changed';
      if(!(bits&65535)&&bits>>>16)return (bits>>>16)&16?'High load voltage':'Load output fault';
    }
  }
  return bits||c.health==='faulted'||c.stage==='Fault'?'Charger fault':'';
}
function chargerProtectionText(c){
  switch(chargerFault(c)){
    case 'High battery voltage':return 'Charging paused until battery voltage falls below the reconnect setting.';
    case 'High solar voltage':return 'Charging paused because the solar input voltage is too high.';
    case 'High load voltage':return 'The charger disconnected its load output.';
    case 'Charger settings changed':return 'The charger reports a settings change. A charger restart may be required.';
    default:return '';
  }
}
function sourceStatus(controller){
  if(controller.enabled===false)return 'Disabled';
  if(controller.fresh)return chargerFault(controller)||'Online';
  return controller.age_s>=0?'Readings out of date':'Offline';
}
function measuredDcBalance(){ // Compare observed branches in one received snapshot without solving for an unmeasured device.
  if(!state||stateLoadError)return null; // Never label a previous response as live.
  var b=batteryBankReadings()||{},meters=powerFlowSolarControllers(),ages=[],sources=0,loads=0,inputs=0,outputs=0,onlySolar=true,inverterOnly=false; // Keep battery current independent of the measured branches.
  function age(m){if(m&&historyFinite(m.power_age_ms))ages.push(Number(m.power_age_ms))} // Older controllers may omit acquisition times.
  function add(w,m,source){ // Calculate in displayed tenths so every visible equation adds up.
    if(!historyFinite(w))return; // Missing readings never contribute zero.
    var units=Math.round(Math.abs(Number(w))*10); // Retain the same precision for each side of the comparison.
    if(source){sources+=units;inputs++}else{loads+=units;outputs++} // Count even a measured zero separately from an unknown branch.
    age(m); // Compare these readings only.
  } // End measurement accumulation.
  meters.forEach(function(c){add(liveFlowWatts(c.id),c,true)}); // Match the actual solar nodes, including inactive stages and ProStar filtering.
  var solarCount=inputs,partial=solarCount<configuredSolarDevices().length; // Count solar before adding any other measured source.
  var inv=state.inverter_load_meter,dc=state.dc_load_meter; // Use only the measured DC input of the inverter, never the downstream AC meter.
  if(inv&&inv.enabled&&inv.fresh&&configuredShunt('Inverter AC loads')){add(inv.load_power_w,inv,false);inverterOnly=outputs===1} // Resolve the circuit by role, not by an old device ID.
  if(dc&&dc.fresh&&configuredDcLoad())add(dc.load_power_w,dc,false); // A logical relay alone contributes no watts.
  additionalShuntDevices().forEach(function(d){ // Count only independent circuits, excluding duplicate bank and solar observations.
    var m=shuntMeter(d.id),role=shuntCircuit(d.role);if(!m||!m.fresh)return; // Exclude stale and unassigned observations.
    if(role==='Additional DC circuit')add(m.load_power_w,m,false); // A load-only branch reports magnitude.
    if(role==='Custom DC branch'&&historyFinite(m.power_w)){add(m.power_w,m,m.power_w>0);if(m.power_w>0)onlySolar=false} // Preserve the actual current direction.
  }); // End dedicated branch readings.
  configuredType('PZEM-017').forEach(function(d){ // Count each additional DC meter separately from the main camper branch.
    var m=(state.pzem_dc||[]).find(function(m){return m.id===d.id}); // Match the saved meter identity.
    if(d.role==='Additional DC circuit'&&m&&m.fresh)add(m.power_w,m,false); // A missing response cannot represent an idle load.
  }); // Do not add a heater estimate or a charger inferred from the battery to either side.
  if((!inputs&&!partial)||!outputs)return null; // Retain battery and load readings through a complete solar outage.
  var battery=b.fresh&&!b.voltage_only&&historyFinite(b.power_w)?Math.sign(b.power_w)*Math.round(Math.abs(b.power_w)*10):null; // The selected bank is an independent signed observation.
  if(battery!==null)age(state.battery&&state.battery.bank); // A stale bank contributes no timing comparison.
  var net=sources-loads,gap=battery===null?null:battery-net,span=ages.length>1?Math.max(...ages)-Math.min(...ages):null; // Keep sign on the net, including discharging.
  var flow=state.ac_flow||{},charging=(flow.ac_charger_enabled===true&&flow.ac_charger_source_permitted===true)||(flow.renogy_enabled===true&&flow.vehicle_power_available===true); // An enabled charger without a DC reading cannot be counted as measured supply.
  return {sources:inputs?sources:null,loads:loads,net:partial?null:net,battery:battery,gap:partial?null:gap,span:span,partial:partial,sourceName:onlySolar?(partial?'Partial solar':'Solar'):'DC input',loadName:inverterOnly&&outputs===1?'Inverter':'DC loads',charging:charging}; // Unknown production cannot support a residual or net estimate.
} // End snapshot comparison.
function missingSolarNote(){ // Explain the partial reading without interrupting independent controls.
  var missing=installedSolarControllers().filter(function(c){return !c.fresh||!historyFinite(c.charge_power_w)}); // Resolve each device by its saved identity.
  if(missing.length===1)return (missing[0].name||missing[0].id)+(missing[0].fresh?' power unavailable':' offline'); // Distinguish an absent meter value from a lost connection.
  return missing.length?missing.length+' solar chargers unavailable':'Some solar readings unavailable'; // Keep long equipment lists on the Solar page.
} // End solar coverage message.
function heaterDrawReading(){ // Older controllers only sent a configured value and must not supply live watts.
  var pack=state&&state.battery&&state.battery.jbd||{}; // The heater belongs to the house pack, not an optional bank shunt.
  if(stateLoadError||!pack.fresh||pack.heater_estimate_method!=='draw_change'||pack.heater_estimate_active!==true)return null; // Hide uncertain, inactive and stale observations.
  return historyFinite(pack.heater_power_w_estimate)&&pack.heater_power_w_estimate>0?Math.round(pack.heater_power_w_estimate*10):null; // Use tenths throughout the comparison.
} // End heater estimate.
function dcPowerHeading(){ // Group the actual sources and destinations around the battery's direction.
  var v=measuredDcBalance(),title='<h3 class="circuit-heading">DC power</h3>'; // Keep the diagram available when measurements are missing.
  if(!v||v.battery===null)return title; // A missing bank reading cannot be balanced as idle.
  var pack=state.battery&&state.battery.jbd||{},heat=heaterDrawReading(),active=pack.fresh&&(pack.heater_estimate_active===true||pack.heater_timed_accepted===true||lineLive().heat_accepted===true); // An accepted pulse is distinct from estimated watts.
  var incoming=[],outgoing=[],delta=v.partial?null:-v.gap,partial=v.partial; // Calculate residuals only with complete coverage.
  function item(group,label,t,estimated){ // Every term is either reported or explicitly approximate.
    var amount=number(Math.abs(t)/10,t%10?1:0,' W'); // Use the precision of the shared diagram.
    group.push('<div><dt>'+escapeHtml(label)+'</dt><dd>'+(estimated?'\u2248':'')+escapeHtml(amount)+'</dd></div>'); // Keep values aligned, including a measured zero.
  } // End reading pair.
  if(v.battery<0)item(incoming,'Battery',-v.battery,false); // A discharging battery supplies power.
  if(v.battery>0)item(outgoing,'Battery',v.battery,false); // A charging battery stores power.
  if(v.sources!==null)item(incoming,v.sourceName,v.sources,false); // Report actual sources only.
  else incoming.push('<div><dt>Solar</dt><dd aria-label="Unavailable">\u2014</dd></div>'); // An outage cannot become zero production.
  item(outgoing,v.loadName,v.loads,false); // Never count downstream AC again.
  if(heat!==null){item(outgoing,'Heater',heat,true);if(!partial)delta-=heat} // Keep an available heater estimate independent of solar coverage.
  var unsplit=active&&heat===null; // A pending heater must never turn into an unmetered load.
  if(unsplit){ // Keep both positions stable until comparable reports arrive.
    outgoing.push('<div><dt>Heater</dt><dd>'+(pack.heater_estimate_pending?'Estimating\u2026':'Unavailable')+'</dd></div>'); // A missing reference cannot produce a separate estimate.
    outgoing.push('<div><dt>Unmetered loads</dt><dd aria-label="Unavailable">\u2014</dd></div>'); // Never publish the combined draw as panel power.
  }else if(!partial&&!v.charging&&delta>0)item(outgoing,'Unmetered loads',delta,true); // Remove the heater before showing the remaining draw.
  if(v.charging&&!partial&&delta<0)item(incoming,'Charger',-delta,true); // Unmetered charger power remains a net estimate.
  var note=partial?missingSolarNote():v.charging&&delta>=0?'Charger output unknown':!v.charging&&delta<0?'Readings differ by '+number(-delta/10,delta%10?1:0,' W'):''; // Show the missing device without blaming the operating chargers.
  if(!note&&v.span>=3000)note='Updating readings'; // Keep device timing details in diagnostics.
  function column(name,rows){return '<section><h3>'+name+'</h3><dl>'+rows.join('')+'</dl></section>'} // Match the existing heading and value rhythm.
  return '<header class="dc-balance">'+column('Power in',incoming)+column('Power used',outgoing)+(note?'<p>'+escapeHtml(note)+'</p>':'')+'</header>'; // The summary stays separate from the animated circuits.
} // End source and use summary.
function powerNodes(){ // Compose the diagram from installed equipment and available feedback.
  if(stateLoadError)return '<p class="flow-empty">Current power readings are unavailable.</p>'; // Stop presenting the previous snapshot as live after a failed refresh.
  var solar=powerFlowSolarControllers(),local=configuredLocalDevices(),sinks='',b=batteryBankReadings()||{}; // Use the same registry and snapshot that feed the equipment pages.
  var chargers=local.filter(function(d){return (d.type==='Renogy'||d.type==='AC Charger')&&deviceVisible(d.id)&&(d.system_role===true?localChargerState(d).inputKnown:localEquipmentFeedbackActive(d))}); // Include idle physical inputs with known feedback.
  var solarNodes=solar.map(function(c){return mapDevice(c.id,'solar',c.name||c.id,liveFlowWatts(c.id),chargerFault(c)||'',null,false,solarControllerChargeState(c))}).join(''); // Show a fresh zero without manufacturing missing watts.
  var localNodes=chargers.map(function(d){ // Show the same value as the conductor and mark the net battery estimate.
    var sample=localChargerState(d),estimate=d.system_role===true?chargerContribution(d.type):null; // Resolve the commissioned function, regardless of the saved name.
    var reason=estimate&&estimate.combined?'Shared':sample.active?'':!sample.inputActive?'Input off':d.system_role===true&&d.type==='AC Charger'?chargerMapStatus(lineLive()):''; // Keep heat, supply and current waits independent of the relay state.
    var permission=sample.enableKnown&&typeof sample.enabled==='boolean'?sample.enabled:null; // A source indication alone cannot establish enablement.
    return mapDevice(d.id,d.icon||(d.type==='Renogy'?'truck':'charger'),d.name||d.id,estimate&&!estimate.combined?estimate.watts:null,reason==='Available'?'':reason,null,estimate&&estimate.net,permission); // One enable indicator per source, including an unmetered charger.
  }); // End configured local charging sources.
  var branches=additionalShuntDevices().filter(function(d){var meter=shuntMeter(d.id);return deviceVisible(d.id)&&meter&&meter.fresh===true}); // Only current instruments can take a position on the diagram.
  var extraSolar=0; // A branch reports measured power, not an additional controller yield.
  branches.forEach(function(d){ // Place each independently measured circuit on its physical side of the bus.
    var section=shuntCategory(d.role); // Use the same purpose as the history selection.
    if(section==='battery'&&b.fresh)return; // A BMS and its bank meter share one battery symbol. Both readings remain on the detail sheet.
    var node=mapDevice(d.id,d.icon||'loads',d.name,liveFlowWatts(d.id),shuntCircuitTitle(d.role)); // The configured name still opens the individual instrument.
    if(section==='performance'){solarNodes+=node;extraSolar++;} // Group solar supply above the bus.
    else if(section==='sources')localNodes.push(node); // Use the charger input banks.
    else sinks+=node; // Standalone banks and independent loads use the lower row.
  }); // Aggregates continue to use only their own measurement boundary.
  var sources=chargerFlowRow(solarNodes,solar.length+extraSolar,'solar-chargers'),localBanks=[0,1].map(function(side){return '<div class="local-bank '+(side?'right':'left')+'">'+localNodes.filter(function(_,index){return index%2===side}).join('')+'</div>'}).join(''); // Preserve the two source families in their saved order.
  if(b.fresh){var battery=configuredBankMonitor();sinks+=mapDevice('battery',battery.icon||'battery',battery.name,liveFlowWatts('battery'),batteryCurrentDirection(b))} // Report signed current as direction and display the magnitude of measured power.
  var inverterMeter=state&&state.inverter_load_meter,shunt=configuredShunt('Inverter AC loads'),inverter=configuredLocalType('Inverter'); // The inverter's DC input and AC output are distinct observations.
  var measured=!!(shunt&&deviceVisible(shunt.id)&&inverterMeter&&inverterMeter.enabled!==false&&inverterMeter.fresh===true),output=acFlowState().source_a_available; // Accept a fresh shunt even when AC feedback is missing.
  if((inverter&&deviceVisible(inverter.id))||measured)sinks+=mapDevice('inverter','inverter','Inverter',measured?liveFlowWatts('inverter'):null,output===true?'AC on':output===false?'AC off':'Status unknown',inverter&&inverter.name); // Show measured DC watts independently of the output contact.
  if(camperDcLoadsVisible()){var loads=configuredDcLoad()||{};sinks+=mapDevice('loads',loads.icon||'loads',loads.name||'Camper DC loads',liveFlowWatts('loads'),loadsLive()?'':state.ac_flow.camper_dc_master_enabled?'Output on':'Output off')} // Preserve direct measurement and independent switch feedback.
  additionalLocalEquipment().filter(function(d){return d.type==='Inverter'&&d.system_role!==true&&deviceVisible(d.id)}).forEach(function(d){sinks+=mapDevice(d.id,d.icon||'inverter',d.name,null,'Active')}); // Each additional inverter owns its own feedback.

  return '<section class="dc-flow-extension" id="dcFlowExtension" aria-label="DC power">'+dcPowerHeading()+'<div class="sourcebank">'+(sources||'<span class="flow-empty">No live solar readings</span>')+'</div>'+localBanks+'<div class="junction"><div class="junction-mark">'+glyph('bus')+'</div><span>DC bus</span></div><div class="sinkbank">'+sinks+'</div></section>'+acPowerFlowExtension(); // Keep a single electrical bus with a bidirectional battery branch.
}
function chargeTargetSummary(soc){ // Share one range display between Overview and Battery.
  var automation=state&&state.solar_automation||{},active=automation.mode==='active',low=automation.soc_low_pct,high=automation.soc_high_pct,target=automation.active_soc_target_pct; // Show the current controller policy even when an editor has an unsaved draft.
  var known=historyFinite(low)&&historyFinite(high)&&Number(low)>=0&&Number(high)<=100&&Number(low)<Number(high),position=historyFinite(soc)&&Number(soc)>=0&&Number(soc)<=100; // Never pin an unknown reading to zero.
  var goal=active&&historyFinite(target)?'Active target '+number(target,0,'%'):active?'Active':'',range=known?number(low,0,'%')+' – '+number(high,0,'%'):'Unavailable'; // Keep the saved limits visible while Active uses its own target.
  var note=active?goal:!known||!position?'':Number(soc)<Number(low)?'Below storage band':Number(soc)>Number(high)?'Above storage band':'Within storage band'; // Do not imply that the Storage limits constrain Active.
  var label='Storage limits '+(known?number(low,0,'%')+' to '+number(high,0,'%'):range)+(position?', battery '+number(soc,0,'%'):', battery reading unavailable')+(note?', '+note:''); // Read the marker and the current policy together.
  var track=known?'<div class="band-track" role="img" aria-label="'+escapeHtml(label)+'"><span></span>'+(position?'<i></i>':'')+'</div>':''; // Keep the range and marker in the same coordinates in both modes.
  return '<div class="storage-band obs-storage-band"'+(known?' style="--low:'+Number(low)+';--high:'+Number(high)+';--soc:'+(position?Number(soc):0)+'"':'')+'><header><h3 class="rail-title">Storage band</h3><b>'+range+'</b></header>'+track+'<div class="obs-band-label"><span>'+(position?'Battery '+number(soc,0,'%'):'Battery unavailable')+'</span><span>'+note+'</span></div></div>'; // Reuse the existing compact layout without a second card.
} // End shared band.
function liveStatusText(value,label){ // Use the same mint mark for live On readings in the diagram and detail rows.
  var text=String(value??''),on=/^(?:(?:Heater|AC|Camper AC|Inverter AC|Output) on|On)(?:$| \u00b7 )/.test(text); // Match positive states only, never captions such as Manual On or On requested.
  var signal=!stateLoadError&&on&&!/(?:command|request|demand|mode|selection|schedule)/i.test(label||''); // A requested state is separate from measured equipment feedback.
  return (signal?'<i class="live-on-dot" aria-hidden="true"></i>':'')+escapeHtml(text); // Keep the original accessible wording and escape any external label.
} // Existing switch feedback already carries its own charge dot.
function overviewBatteryTemperature(b){ // Pair the heater status with its current target.
  var s=lineLive();if(s.heat_requested==null)return ''; // A heater reading is independent of whether an AC charger was installed.
  var label=heaterReason(s); // Share the heater's current state across battery controls and Overview.
  var value='Cells '+lineValue(s.heater_c,' \u00b0C')+(historyFinite(s.target_c)?' \u00b7 '+(s.heat_for_charge?'Preheat':'Target')+' '+lineValue(s.target_c,' \u00b0C'):''); // Separate the actual reading from the target in force.
  var charger=acChargerWait(s); // Surface only an actual pending AC request.
  var reason=charger?'<span class="heat-wait ac-charge-wait">AC charger · '+escapeHtml(charger)+'</span>':''; // Name the equipment that needs attention.
  return '<div class="reserve-temperature"><span>'+liveStatusText(label)+'</span><b>'+escapeHtml(value)+'</b>'+reason+'</div>'; // Never put the charger reason in the heater label.
} // End Overview heating.
function reserveGauge(includeTargets,includeChargers,readOnly,gaugeOnly){ // Use one measured charge dial in each battery summary.
  var b=batteryBankReadings()||{},available=b.fresh===true,soc=available&&historyFinite(b.soc_pct)?Math.max(0,Math.min(100,Number(b.soc_pct))):0; // Bound the arc while the centre distinguishes missing charge from zero.
  var measures=available?'<div class="reserve-measures"><div><b>'+number(b.voltage_v,2," V")+'</b><span>Voltage</span></div><div><b>'+number(batteryCurrentMagnitude(b),1," A")+'</b><span>'+batteryCurrentDirection(b)+'</span></div><div><b>'+number(b.cell_delta_mv,0," mV")+'</b><span>Cell spread</span></div></div>':''; // Keep signed-current context beside the voltage and spread.
  var gauge=(readOnly?'<div class="reserve-gauge"':'<button class="reserve-gauge" data-page="battery" type="button"')+' style="--soc:'+soc+'"><svg viewBox="0 0 160 160" aria-hidden="true"><defs><linearGradient id="reserveLight" x1="0" x2="1"><stop stop-color="#9ce4c8"/><stop offset="1" stop-color="#37bd82"/></linearGradient></defs><circle class="gauge-track" cx="80" cy="80" r="64"/><circle class="gauge-fill" cx="80" cy="80" r="64" stroke-dasharray="402" stroke-dashoffset="'+(402-(402*soc/100))+'" transform="rotate(-90 80 80)"/><circle class="gauge-ticks" cx="80" cy="80" r="72"/></svg><span class="gauge-number"><b>'+(available&&historyFinite(b.soc_pct)?number(b.soc_pct,0,"%"):'—')+'</b><span>State of charge</span></span>'+(readOnly?'</div>':'</button>'); // Link the charge gauge directly to the Battery tab.
  return gaugeOnly?gauge:gauge+measures+(includeChargers?overviewBatteryTemperature(b):'')+(includeTargets?chargeTargetSummary(historyFinite(b.soc_pct)?soc:null):'')+(includeChargers?chargerStatusRows():''); // Use the compact dial alone when Overview supplies its own context.
}
function environmentSample(device){ // A replacement sensor must establish its own readings.
 var sample=(state&&state.environment_sensors||[]).find(function(r){return r.id===device.id&&r.role===device.role&&Number(r.unit_id)===Number(device.modbus_unit_id)}); // Match the entire active assignment.
 var fresh=!!(sample&&sample.fresh===true&&!stateLoadError&&historyFinite(sample.temperature_c)&&historyFinite(sample.humidity_pct)); // A fresh response has both quantities.
 return {fresh:fresh,temperature:fresh?number(sample.temperature_c,1,' \u00b0C'):'Unavailable',humidity:fresh?number(sample.humidity_pct,1,'%'):'Unavailable'}; // A legitimate zero stays visible.
} // Both entry points apply the same freshness checks.
function cabinThermostatState(){ // The page remains available on an empty installation.
  var device=climateLocation('Cabin'); // The thermostat uses the single enabled inside instrument regardless of model.
  var sample=device?environmentSample(device):{fresh:false,temperature:'Unavailable',humidity:'Unavailable'}; // Never imply that a missing thermometer reads zero.
  var thermostat=state&&state.thermostat||{},demand=sample.fresh&&thermostat.demand_available===true; // Demand is distinct from the temperature reading.
  return {device:device,sample:sample,demand_available:demand,heat_requested:demand&&thermostat.heat_requested===true,mode:thermostat.mode||settings&&settings.furnace_mode||'off'}; // Keep old installations readable during the upgrade.
} // End inside measurements.
function environmentLabel(sample,empty){ // Keep fresh readings compact beside the sun and distinguish an unavailable sensor from initial setup.
  var short=sample.fresh?escapeHtml(sample.temperature.replace(/\s+\u00b0C$/,'\u00b0')):empty==='Unavailable'?'&mdash;':''; // Retain the live precision and degree mark on phones.
  return '<span class="environment-caption">'+escapeHtml(sample.fresh?sample.temperature:empty)+'</span>'+(short?'<span class="environment-brief" aria-hidden="true">'+short+'</span>':''); // The icon alone identifies the thermostat before setup.
} // End the shared heading label.
function thermostatSymbol(room){ // Render the same live values on the initial and subsequent readings.
  var label=environmentLabel(room.sample,room.device?'Unavailable':'Thermostat'); // Keep the full label available on larger displays.
  var flame=room.heat_requested?'<span class="thermostat-flame" aria-label="Heat requested">'+glyph('flame')+'</span>':''; // Only a confirmed call earns the amber mark.
  return '<span class="thermostat-symbol" aria-hidden="true">'+glyph('temperature')+'</span>'+label+flame; // Keep the room reading and confirmed heat request together.
} // End thermostat content.
function cabinThermostatIndicator(){ // One compact entry on every main page.
  return '<button type="button" class="cabin-thermostat-indicator" data-cabin-thermostat aria-label="Open thermostat">'+thermostatSymbol(cabinThermostatState())+'</button>'; // Leave humidity and demand detail on the full page.
} // End thermostat accessory.
function environmentHeading(){ // Do not let optional devices change the first panel position.
  // The shared page heading supplies these destinations only on the six main tabs.
  var fan=climateLocation('Cabinet'); // A fan shortcut appears only after its own sensor is configured.
  var extra=fan?'<button type="button" class="environment-fan" data-device="'+escapeHtml(fan.id)+'" aria-label="Cabinet fan"><span class="thermostat-symbol">'+glyph('fan')+'</span>'+environmentLabel(environmentSample(fan),'Unavailable')+'</button>':''; // Keep the fan shortcut out of the furnace controls.
  return '<div class="environment-heading">'+extra+cabinThermostatIndicator()+'</div>'; // No separate primary tab.
} // End climate shortcuts.
function sectionTitle(kicker,title,description,accessory,back){ // Use one heading hierarchy across the dashboard and its reports.
  var heading='<h1 tabindex="-1">'+escapeHtml(title)+'</h1>'; // Every page uses the same title treatment.
  if(back)heading='<div class="device-title">'+back+heading+'</div>'; // Put the return control before the device name in reading and keyboard order.
  return '<header class="sectionhead page-heading">'+heading+(description?'<p>'+escapeHtml(description)+'</p>':'')+(accessory||'')+(back?'':environmentHeading())+'</header>'; // Keep the shared scene and temperature controls in their original positions.
}

function row(label,value){return '<div class="row"><span>'+escapeHtml(label)+'</span><b>'+liveStatusText(value,label)+'</b></div>'} // Share the live indicator with equipment status rows.
function card(title,body,cls){return '<section class="sheet '+(cls||"")+'"><h3>'+escapeHtml(title)+'</h3>'+body+'</section>'}
function ledger(){ // Align today's solar and battery energy with the equipment below.
  var items=[]; // Render only equipment that belongs to this installation.
  function tile(key,label,value,direction,detail){ // Give both balances one common visual structure.
    var reading=historyFinite(value)?number(Math.abs(value),0,'')+' <small>Wh'+(direction?' '+escapeHtml(direction):'')+'</small>':'\u2014'; // The direction belongs to the rounded reading.
    var destination=key==='net-battery'?'battery':'controllers'; // Keep daily generation and battery energy linked to their own pages.
     return '<button type="button" class="ledger-item" data-energy="'+key+'" data-page="'+destination+'"><span>'+label+'</span><strong>'+reading+'</strong>'+(detail?'<em>'+escapeHtml(detail)+'</em>':'')+'</button>'; // Give the entire reading one touch target.
  }
  if(configuredSolarDevices().length){ // Show the recorded production even when net coverage is missing.
    var net=dailyRecord('_net_solar'),wh=net&&Number(net.covered_s)>0?dailyWh('_net_solar'):null; // Solar surplus requires overlapping solar and load readings.
    var generated=todayEnergy().total_solar_wh,detail=historyFinite(generated)?number(generated,0,' Wh generated'):'Generation unavailable'; // Keep the independent production total visible.
    var direction=historyFinite(wh)?(Math.abs(wh)<0.5?'Balanced':wh>0?'Surplus':'Deficit'):''; // State which way the daily balance went.
    if(historyFinite(wh)){ // Net energy is meaningful only for measured intervals.
      if(net.partial)detail+=' \u00b7 '+number(net.covered_s/3600,1,' h measured'); // State the duration covered by a partial day.
      items.push(tile('net','Net solar',wh,direction,detail)); // Show surplus, deficit or a measured balance.
    }else{ // Give the owner the available production reading and identify what net energy still needs.
      var heat=dailyWh('_heater'),coverage=dailyRecord('_heater'),now=heaterDrawReading(); // Keep today's saved estimate separate from the current draw.
      var use=historyFinite(heat)?'Heater \u2248'+number(heat,0,' Wh today')+(coverage&&coverage.partial?' \u00b7 Partial':''):''; // Keep incomplete coverage visible.
      if(now!==null)use+=(use?' \u00b7 ':'')+'Heating \u2248'+number(now/10,0,' W'); // Never show the old fixed setting as live heater power.
      items.push(tile('net','Solar generated',generated,'',use)); // State what is known while Net battery includes the pack's observed direction and magnitude.
    }
  }
  if(configuredBankMonitor()){ // Display the net change in battery energy alongside the measured amounts.
    var balance=batteryDayBalance(); // Use both readings from this reporting day.
    items.push(tile('net-battery','Net battery',balance.net,balance.direction,'')); // Show net energy and direction without the duplicate recording label.
  }
  return items.length?'<section class="overview-energy" aria-labelledby="overview-energy-title"><h2 id="overview-energy-title">Today</h2><div class="energy-ledger">'+items.join('')+'</div></section>':''; // Omit an empty energy section.
}
function motionNote(){return '<p class="motion-note">Motion follows measured power. Lit paths without a power reading stay still.</p>'}
function chargerStatusRows(){
  return '<div class="charger-states" aria-label="Solstice charging status"><h3 class="rail-title">Solstice</h3>'+solsticeChargingStatus()+'</div>';
}
