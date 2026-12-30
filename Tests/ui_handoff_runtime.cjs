// Final control-handoff renderer and bounded-request regressions.
const fs=require('node:fs'),vm=require('node:vm'),assert=require('node:assert/strict'),path=require('node:path');
const root=path.join(__dirname,'../Firmware');
const html=fs.readFileSync(path.join(root,'Dashboard/Dashboard.html'),'utf8'); // Run the signed SD dashboard input.
assert.match(html, /@media\(max-width:760px\)\{\s*\.commandgrid \.busboard \.map-device \.object,\.commandgrid \.busboard \.junction-mark\{width:38px;height:38px;border-radius:11px\}\s*\.commandgrid \.busboard \.map-device \.icon-glyph,\.commandgrid \.busboard \.junction-mark \.icon-glyph\{width:22px;height:22px\}/);
const js=html.split('<script>').slice(1).map(block=>block.split('</script>')[0]).join('\n'); // Evaluate both ordered parts of the signed dashboard without the network prefetch.
const element={addEventListener(){},removeEventListener(){},classList:{toggle(){},add(){},remove(){},contains(){return false}},style:{setProperty(){},removeProperty(){}},dataset:{},attributes:{},innerHTML:'',textContent:'',
 focus(){},setAttribute(k,v){this.attributes[k]=v},getAttribute(k){return this.attributes[k]},querySelector(){return element},querySelectorAll(){return []},
 getBoundingClientRect(){return {left:0,top:0,width:800,height:600}},getContext(){return new Proxy({},{get(){return ()=>{}},set(){return true}})},blur(){},closest(){return null}};
const browserEvents={}; // Capture browser lifecycle events for the close-page regression.
const context={console,AbortController,location:{protocol:'file:'},document:{documentElement:element,hidden:false,getElementById(){return null},activeElement:element,body:element,querySelector(){return element},querySelectorAll(){return []},addEventListener(){}},
 window:{addEventListener(name,listener){browserEvents[name]=listener},setTimeout(){},clearTimeout(){},setInterval(){}},performance:{now(){return 1000}},devicePixelRatio:1,requestAnimationFrame(){return 1},cancelAnimationFrame(){},
 setTimeout(){},clearTimeout(){},setInterval(){},URLSearchParams};
{ // Exercise the first streamed script without loading any equipment page code.
 const initial=vm.createContext({...context}); // A quick live response can arrive before the second script.
 vm.runInContext(html.split('<script>')[1].split('</script>')[0],initial); // Match the initial browser execution boundary.
 assert.match(vm.runInContext("state={line_charge:{heat_requested:true,heater_on:false,heater_c:5,target_c:10}};stateLoadError=false;settings.line_supply_a=15;overviewBatteryTemperature({})",initial),/Waiting for battery/); // Every helper for the initial paint must already exist.
} // The full-page checks start in their own context.
vm.createContext(context);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),context);
(async()=>{
  { // Exercise the eight physical positions through their assigned command routes.
    const pageEvents={},box=vm.createContext({...context,window:{...context.window,addEventListener(name,listener){pageEvents[name]=listener}}}),run=x=>vm.runInContext(x,box); // Capture this page's real close handler in its isolated browser window.
    vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),box); // Run the assembled dashboard in isolation.
    await run('loadSettings()');run('state=mock;stateLoadError=false'); // Avoid all network and device activity.
    box.settings.modular_devices=[{id:'inverter',type:'Inverter',serial:'1,1,1,1',enabled:true},{id:'ac_charger',type:'AC Charger',serial:'0,8,1,1',enabled:true}]; // Both registered outputs have explicit addresses.
    const outputs=Array.from({length:8},(_,i)=>({channel:i+1,mode:'auto',temporary:'auto',active_high:true,pin_known:true,pin_high:i===2})); // Only Line Power is asserted.
    box.state.local_io={assignments_valid:true,relay_view:'boot-1',relay_timeout_ms:12000,transfer_design:'Dual contactor',inverter_do:1,inverter_contactor_do:2,line_power_contactor_do:3,camper_dc_do:4,fan_do:5,renogy_do:6,furnace_do:7,ac_charger_do:8,outputs}; // Use the active map, independent of the saved defaults.
    box.state.ats={hardware:'Dual contactor',requested:'auto',commissioned:true,off_supported:true,phase:'confirmed',contact_a:false,contact_b:true,output_ac_valid:true,effective:'source-b'}; // The contactors share one automatic mode.
    box.state.ac_flow={source_a_available:false,source_b_available:true,ats_position:'b',ats_output_ac_valid:true,supplying_source:'source-b'}; // Line Power is confirmed.
    box.state.inverter_remote={automatic:true,mode:'maintained',target_on:false,feedback_fresh:true,ac_present:false}; // The remote is separate from the inverter contactor.
    box.state.thermostat={output:7,mode:'off'}; // No installed sensor in this example.
    outputs[7].temporary='on'; // A temporary request must stay distinct from actual relay feedback.
    box.state.line_charge={installed:true,requested:true,permitted:false,commanded:false,auto:false,reason:'Set full AC draw'}; // An accepted request is distinct from an energized terminal.
    const cards=()=>run('outputCommandCards()').split('<section ').slice(1),rows=cards(); // Inspect the rendered rows and accessible controls.
    assert.equal(rows.length,8);rows.forEach((row,i)=>{ // All assignments deserve a control.
      assert.equal((row.match(/role="switch"/g)||[]).length,2,'RO'+(i+1));assert.ok(row.includes('aria-label="RO'+(i+1)+' ')); // Each output has its own named Output and Auto switches.
      assert.ok(row.includes('data-relay-channel="'+(i+1)+'"'));assert.match(row,/aria-label="RO\d+ automatic control"[^>]+data-relay-channel="\d+" data-relay-mode="(?:on|off|auto)"/);assert.doesNotMatch(row,/data-command-target=|<input/); // The second switch returns only this relay to Auto.
    }); // Finish the channel count.
    assert.match(rows[4],/Cabinet sensor not configured/);assert.match(rows[6],/Inside sensor not configured/); // No sensor configured on either circuit.
    const monitors=['Cabinet','Cabin'].map((role,i)=>({id:'T'+i,role,type:'XY-MD02',enabled:true,modbus_unit_id:i+1})); // Use a different identity for each location.
    box.settings.modular_devices.push(...monitors);let offline=cards();assert.match(offline[4],/Cabinet sensor unavailable/);assert.match(offline[6],/Inside sensor unavailable/); // Missing responses differ from missing assignments.
    box.state.environment_sensors=monitors.map(d=>({...d,unit_id:d.modbus_unit_id,fresh:true,temperature_c:0,humidity_pct:40})); // A zero temperature is still a reading.
    let recovered=cards();assert.doesNotMatch(recovered[4],/Cabinet sensor unavailable/);assert.match(recovered[6],/Thermostat off/); // Recovery clears the fault and identifies normal Off.
    box.settings.modular_devices.splice(-2);delete box.state.environment_sensors; // Return the fixture to the installed layout.
    const order=['inverter-remote','inverter-contactor','line-power-contactor','camper-dc','fan','renogy-enable','furnace','ac-charger-enable']; // Current assignment under test.
    order.forEach((role,i)=>assert.ok(rows[i].includes('data-relay-role="'+role+'"'))); // Each click includes the exact role visible to the operator.
    assert.match(rows[1],/data-relay-channel="2" data-relay-mode="on"/);assert.match(rows[2],/data-relay-channel="3" data-relay-mode="off"/); // Active line power and inactive inverter remain distinct.
    assert.doesNotMatch(rows[6],/Inside sensor needed|Check inside sensor/);assert.match(rows[7],/Manual On · Output off/); // Manual relay intent stays separate from automatic charger conditions and pin feedback.
    for(const [index,row] of rows.entries()){ // The first tap on an Auto row is already a direct command.
      assert.ok(row.includes('data-relay-warning>'+box.relayAutoWarning(order[index])+'</span>')); // Every warning follows its assigned role.
      assert.equal(row.split('aria-describedby="relay-note-'+(index+1)+'"').length-1,2); // Both switches describe the same advisory.
    } // End bank check.
    assert.match(rows[1],/Do not energize while the Line Power contactor is closed/); // The inverter contactor warns about the opposite supply.
    assert.match(rows[2],/Do not energize while the inverter contactor is closed/); // Reverse the warning for Line Power.
    const savedTransfer={...box.state.ats},savedFlow={...box.state.ac_flow}; // Retain the known-good Line Power state.
    for(const i of [1,2]){ // Delayed contacts must not turn high relay readings into another start command.
      const before={...outputs[i]},contact=i===1?'contact_a':'contact_b'; // Test the assigned inverter and Line Power terminals separately.
      Object.assign(box.state.ats,{phase:'closing',output_ac_valid:false,contact_a:false,contact_b:false,effective:'unknown'}); // Neither contact is confirmed.
      Object.assign(box.state.ac_flow,{ats_output_ac_valid:false,ats_position:'open',supplying_source:'unknown'}); // No camper voltage yet.
      Object.assign(outputs[i],{pin_high:true,latch_known:true,latch_high:true,temporary:'auto'}); // The controller has energized this output.
      assert.match(cards()[i],/Output on · Contactor open/);assert.match(cards()[i],/aria-checked="true"[^>]+data-relay-mode="off"/); // Keep Off available before the contact moves.
      box.state.ats[contact]=true;assert.match(cards()[i],/Output on · Contactor closed/); // A closed contact does not establish live AC.
      outputs[i].temporary='off';assert.match(cards()[i],/aria-checked="true"[^>]+data-relay-mode="off"/); // A repeat stop must not start the other supply.
      outputs[i].pin_high=outputs[i].latch_high=false;assert.match(cards()[i],/Output off · Contactor still closed/); // A low driver does not establish release.
      outputs[i]=before; // Restore this terminal before the next case.
    } // End separate contact and relay checks.
    box.state.ats=savedTransfer;box.state.ac_flow=savedFlow; // Restore steady readings for normal switching.
    for(const n of [5,6]){ // Check both owner-reported terminal switches without claiming equipment operation.
      Object.assign(outputs[n],{temporary:'on',latch_known:true,latch_high:true,pin_high:true}); // Feed the actual switch result to the renderer.
      assert.match(cards()[n],/Output on/);assert.match(cards()[n],/aria-checked="true"[^>]+data-relay-mode="off"/); // Each held output offers a direct Off.
      Object.assign(outputs[n],{temporary:'auto',latch_high:false,pin_high:false}); // Restore the untouched automatic case.
    } // End per-role readback.
    const delay={...box.state.line_charge,reason:'Charger restart delay',restart_remaining_s:12}; // Match the qualified restart state.
    assert.equal(box.acChargerWait(delay),'Checking AC current \u00b7 12 s');assert.equal(box.acChargerWait({...delay,reason:'Checking AC current'}),box.acChargerWait(delay));assert.equal(box.acChargerWait({...delay,commanded:true}),''); // Do not show a countdown after pickup.
    const appliance={...delay,reason:'Appliances using Line Power',relay_on:false,heat_for_charge:false,full_draw_a:14.6,supply_a:15,reserve_a:0,current_a:1.67}; // Simulate any appliance using the remaining AC budget.
    assert.equal(box.acChargerWait(appliance),'Paused for appliances');assert.equal(box.chargerMapStatus(appliance),'Paused for appliances'); // The diagram and details agree.
    assert.match(box.lineHeadroomRows(appliance),/Maximum before charging.*0\.4 A/); // Preserve the fractional amount available to other loads.
    assert.equal(box.acChargerWait({...delay,reason:'Line Power unavailable'}),'Line Power unavailable'); // Only the actual restart delay is counted down.
    assert.match(rows[7],/aria-checked="false"[^>]+data-relay-mode="off"/);assert.match(rows[7],/Return this relay to Auto/); // A pending request can be cancelled without painting the relay on.
    Object.assign(outputs[7],{latch_known:true,latch_high:true,pin_high:true}); // Simulate a matching electrical response.
    const priorLine=box.state.line_charge;box.state.line_charge={...priorLine,commanded:true,permitted:true,relay_on:true,reason:'Charger on'}; // Complete the same request.
    assert.match(cards()[7],/aria-checked="true"[^>]+data-relay-mode="off"/);assert.match(cards()[7],/Output on/); // Show the measured result when it arrives.
    outputs[7].pin_known=false;assert.doesNotMatch(cards()[7],/aria-checked="true"|Output on/); // A written latch alone is insufficient.
    outputs[7].pin_known=true;outputs[7].pin_high=false;assert.match(cards()[7],/Output mismatch/);assert.doesNotMatch(cards()[7],/aria-checked="true"/); // Conflicting feedback remains visible.
    outputs[7].latch_high=false;box.state.line_charge=priorLine; // Return the fixture to a pending manual request.
    box.page='controls';box.controlSection='relays';box.render=()=>{};box.window.crypto={getRandomValues:b=>b.fill(37)}; // Test preview interaction in a headless context.
    { // A fast reading can arrive between pressing and releasing either switch.
      const originalDocument=box.document,command=box.relayCommand,taps=[]; // Isolate this check from the preview and transport cases below.
      const node=(name,attrs={})=>({nodeType:1,nodeName:name,getAttributeNames:()=>Object.keys(attrs),hasAttribute:k=>k in attrs, // Keep the attributes that the real live view updates in place.
        getAttribute:k=>attrs[k],setAttribute:(k,v)=>{attrs[k]=v},removeAttribute:k=>{delete attrs[k]},isEqualNode:()=>false, // Always exercise a changed reading.
        get dataset(){return {relayChannel:attrs['data-relay-channel'],relayMode:attrs['data-relay-mode'],relayRole:attrs['data-relay-role']}}}); // Match the browser's live data attributes.
      function switches(markup){ // Extract the real pair of rendered buttons for the existing DOM updater.
        const buttons=Array.from(markup.matchAll(/<button\b([^>]*)>/g),m=>node('BUTTON',Object.fromEntries(Array.from(m[1].matchAll(/([\w-]+)="([^"]*)"/g),a=>[a[1],a[2]])))); // Use the actual command fields and checked states.
        assert.equal(buttons.length,2);const group=node('DIV');group.firstChild=buttons[0];buttons[0].nextSibling=buttons[1]; // Retain the two sibling targets across refresh.
        group.querySelectorAll=()=>buttons;group.replaceWith=()=>assert.fail('Polling detached a relay switch during a tap');return group; // Replacing the parent would also detach both buttons.
      } // End the minimal relay DOM.
      box.relayCommand=(...args)=>taps.push(args); // Observe real click bindings without sending commands to equipment.
      for(const sample of outputs){ // Refresh every row with Auto focused and a previous reference to its Output button.
        const ch=sample.channel,saved={...sample},group=switches(cards()[ch-1]),output=group.firstChild,auto=output.nextSibling; // Simulate pressing the existing switch before polling.
        const card={id:'relay-output-'+ch,dataset:{},querySelector:s=>s==='.relay-switches'?group:null}; // Render just the affected row.
        box.document={...originalDocument,activeElement:auto,querySelectorAll:s=>s==='.output-command[id]'?[card]:[],createElement:()=>({set innerHTML(value){this.firstElementChild=switches(value)}})}; // Supply the actual new markup to the updater.
        box.bindRelayCommands(group);Object.assign(sample,{temporary:'off',pin_high:false,latch_high:false});box.refreshRelayReadbacks(); // A low output and Manual Off now offer On and Auto.
        assert.equal(box.document.activeElement,auto);assert.equal(group.firstChild,output);assert.equal(output.nextSibling,auto); // Preserve both original buttons and keyboard focus.
        output.onclick();auto.onclick();assert.deepEqual(taps.splice(0),[[ch,'on',order[ch-1]],[ch,'auto',order[ch-1]]]); // Each deliberate click reaches the same row exactly once.
        outputs[ch-1]=saved; // Keep the next fixture independent of this poll.
      } // End all eight switch pairs.
      box.document=originalDocument;box.relayCommand=command; // Restore the real browser command path.
    } // End the tap and keyboard regression.
    await box.relayCommand(2,'on','inverter-contactor'); // The preview records a request without changing real or simulated feedback.
    assert.equal(outputs[1].temporary,'on');assert.equal(outputs[2].temporary,'auto');assert.equal(outputs[1].pin_high,false); // One output changes while the other remains independently in Auto.
    await box.relayCommand(8,'off','ac-charger-enable');assert.equal(outputs[7].temporary,'off'); // Output address, not a second charger preference.
    pageEvents.pagehide();assert.ok(outputs.every(o=>o.temporary==='auto'));assert.ok(box.state.line_charge.requested); // Closing the page returns each relay to Auto and preserves equipment settings.
    box.state.ats.fault=true;assert.equal((cards()[1].match(/role="switch"/g)||[]).length,2);assert.doesNotMatch(cards()[1],/data-relay-mode="on" disabled/); // An ATS fault does not disable either manual switch.
    box.state.local_io.ac_charger_do=5;box.state.local_io.fan_do=8; // A replacement may move outputs between requests.
    await box.relayCommand(8,'on','ac-charger-enable');assert.equal(outputs[7].temporary,'on'); // The channel switch remains directly operable after its assignment changes.
    assert.match(cards()[4],/data-relay-role="ac-charger-enable"/); // A new reading moves the command with the assignment.
    box.PREVIEW=false;box.hasLiveDashboardState=true;box.state.ats.fault=false; // Check the production path with an isolated controller stand-in.
    const writes=[],gets=[];let overviewReads=0; // The tap must not redownload unrelated equipment or issue a second write.
    box.loadOverviewState=async()=>{overviewReads++;return box.state}; // Count any unexpected fallback.
    box.refresh=async()=>{};box.refreshInputReadbacks=()=>{};box.refreshRelayReadbacks=()=>{}; // No mounted controls in this host test.
    box.fetchWithTimeout=async(url,opts)=>{ // Exercise the real request formatting, read and session release.
      if(opts.method==='POST'){writes.push(JSON.parse(opts.body));return {ok:true,json:async()=>({accepted:true})}} // Simulate an acknowledgement without any output claim.
      gets.push(url);const last=writes.at(-1),sample=structuredClone(box.state.local_io); // Move the test terminal only in the readback.
      sample.relay_view='boot-'+(writes.length+1); // Each manual action must use the latest controller revision.
      Object.assign(sample.outputs[7],{temporary:last.value,pin_high:last.value==='on',latch_high:last.value==='on'}); // The fan assignment now follows RO8.
      return {ok:true,json:async()=>({local_io:sample,local_devices:[]})}; // The compact controller route is sufficient.
    }; // End host transport.
    await box.relayCommand(8,'on','fan');assert.match(cards()[7],/aria-checked="true"[^>]+data-relay-mode="off"/); // Read back the high pin.
    await box.relayCommand(8,'off','fan');assert.match(cards()[7],/aria-checked="false"[^>]+data-relay-mode="on"/); // Verify the next direction follows the low pin.
    pageEvents.pagehide();assert.deepEqual(writes.map(w=>w.operation),['temporary','temporary','release']); // The browser close event releases this page's temporary relay ownership.
    assert.deepEqual(writes.slice(0,2).map(w=>w.view),['boot-1','boot-2']);assert.deepEqual(gets,Array(2).fill('/api/v1/control-readings'));assert.equal(overviewReads,0); // Use one compact read per command.
    const refusals=[];let revision=4; // Firmware changes this number even for an empty page release.
    box.state.local_io.outputs[7].temporary='auto'; // The previous page has exited.
    box.loadOverviewState=async()=>{box.state.local_io.relay_view='boot-'+revision;return box.state}; // Read the new revision exactly once on a refusal.
    box.fetchWithTimeout=async(url,opts)=>{ // Reject the first tap and accept the next deliberate tap with the current view.
      if(opts.method!=='POST')return {ok:true,json:async()=>({local_io:structuredClone(box.state.local_io),local_devices:[]})}; // Keep readback separate from the command.
      const q=JSON.parse(opts.body);refusals.push(q); // A second write must require another operator tap.
      if(q.operation==='release')revision++; // Simulate the real cancellation of a possible late command.
      const accepted=refusals.length>1&&q.view==='boot-'+revision; // An extra release would stale the new tap.
      return {ok:accepted,status:accepted?200:409,json:async()=>({accepted,request_id:q.request_id,message:'Check output'})}; // Link the denial to its own command.
    }; // End refusal transport.
    await box.relayCommand(8,'on','fan');assert.equal(refusals.length,1);assert.equal(box.relayPageSession,null); // No ownership and no extra release on a confirmed refusal.
    await box.relayCommand(8,'on','fan');assert.equal(refusals.length,2);assert.equal(refusals[1].view,'boot-'+revision); // The second tap uses the post-refusal view.
    for(const stage of ['reply','readback','recovery']){ // Close Relays while each part of a command is stalled.
      const traffic=[];let started,waiting,refreshed=0;const entered=new Promise(resolve=>started=resolve); // Observe the stalled request without sleeping.
      box.refresh=async()=>{assert.equal(box.controlCommandPending,false);refreshed++;box.state.local_io.relay_view='boot-'+revision}; // Simulate the first reading after release.
      const stall=signal=>new Promise((resolve,reject)=>{ // Emulate the same cancellation behavior as the browser.
        waiting=signal;started();signal?.addEventListener('abort',()=>setImmediate(()=>reject(Object.assign(Error('Page closed'),{name:'AbortError'}))),{once:true}); // Deliver the release before the old request finishes unwinding.
      }); // End stalled transport.
      box.loadOverviewState=stall; // A failed compact read can be waiting for a full status reply.
      box.fetchWithTimeout=async(url,opts)=>{ // Never contact an actual controller.
        if(opts.method==='POST'){ // Track exactly which writes were submitted.
          const request=JSON.parse(opts.body);traffic.push(request); // The page must release its own session only.
          if(request.operation==='release'){assert.ok(opts.keepalive);assert.equal(opts.signal,undefined);revision++} // Leaving must not cancel the release or preserve the old revision.
          else if(stage==='reply')return stall(opts.signal); // The controller may have received the first write already.
          return {ok:true,json:async()=>({accepted:true})}; // Continue to the normal post-command reading.
        } // End write handler.
        if(stage==='recovery')throw Error('Incomplete reading'); // Reach the real fallback.
        return stall(opts.signal); // The compact output reading can also stall.
      }; // End delayed reply fixture.
      const pending=box.relayCommand(8,'off','fan');await entered;assert.ok(box.controlCommandPending); // Reproduce a switch still busy on exit.
      pageEvents.pagehide();assert.ok(waiting?.aborted,stage);await pending; // A new visit must not wait for the old network timeout.
      assert.deepEqual(traffic.map(x=>x.operation),['temporary','release']);assert.equal(traffic[0].session,traffic[1].session); // No repeated actuation and one independent release.
      assert.equal(box.relayPageSession,null);assert.equal(box.controlCommandPending,false);assert.equal(box.stateLoadError,''); // The next visit begins available and connected.
      assert.equal(refreshed,1);assert.equal(box.state.local_io.relay_view,'boot-'+revision); // The first tap after reopening must use the new revision even when release wins the race.
    } // End page-exit tests.
    { // A status poll started before the release cannot stand in for a reading of the new Auto state.
      const poll=box.backgroundRead=new AbortController();let reads=0; // Hold a single pre-release poll open.
      box.refreshTask=new Promise((resolve,reject)=>poll.signal.addEventListener('abort',()=>reject(Error('Old poll cancelled')),{once:true})); // Simulate a poll on the reopened page.
      box.refresh=async()=>{reads++;assert.ok(poll.signal.aborted)}; // A fresh read must start after cancellation.
      await box.refreshReleasedRelays({busy:false});assert.equal(reads,1); // No stale revision and no command replay.
      box.backgroundRead=null;box.refreshTask=null; // Discard the isolated transport fixture.
    } // End release overtaking a poll.
  } // End manual control coverage.
  { // Match the five December operating outcomes to existing page owners.
    const box=vm.createContext({...context}), invoke=x=>vm.runInContext(x,box); // Keep test state isolated from the historical workflows.
    vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),box); // Execute the fully assembled dashboard.
    await invoke('loadSettings()');invoke('state=mock;stateLoadError=false'); // Only use preview data.
    assert.deepEqual(Array.from(invoke('lineConnectionMarkup()').matchAll(/data-line-amps value="(\d+)"/g),m=>Number(m[1])),[15,20,30,50]); // No inferred camper limit.
    assert.doesNotMatch(invoke("chargingLimitRows({minimum_c:10,required_c:10})"),/Charger needs/); // Show an identical temperature minimum once.
    assert.match(invoke("chargingLimitRows({minimum_c:10,required_c:15})"),/Charger needs/); // Keep a higher full-output requirement visible.
    assert.match(invoke("chargingLimitRows({minimum_c:10,required_c:10,exclusive:true})"),/Charger needs/); // Strict and inclusive boundaries are distinct.
    const charger=invoke("equipmentPolicyFields('lineCharger',settings)"),battery=invoke("equipmentPolicyFields('charging',settings)"); // Verify per-device ownership.
    for(const name of ['charge_limit_ac_a','line_full_draw_a','line_reserve_a','line_restart_ms']){assert.ok(charger.includes('name="'+name+'"'));assert.ok(!battery.includes('name="'+name+'"'))} // Keep AC quantities separate from cell limits.
    assert.match(battery,/name="charge_limit_profile"/);assert.match(battery,/name="charge_limit_cells"/); // Custom settings are inline.
    assert.deepEqual(JSON.parse(invoke('JSON.stringify([settings.charge_limit_ac_a,settings.line_full_draw_a,settings.line_reserve_a,settings.line_supply_a,settings.line_restart_ms])')),[65,14.6,0,15,5000]); // The planned AC estimate and DC output stay distinct.
    const p=JSON.parse(invoke('JSON.stringify(settings.charge_limit_preset)'));assert.equal(box.cellTableError(p,8),''); // The exact preset can seed a draft.
    const clone=JSON.parse(JSON.stringify(p));clone.bands[0].from_c=-5;clone.bands[0].rates[0]=0; // Cold temperatures and zero limits are legitimate.
    assert.equal(box.cellTableError(clone,8),'');assert.ok(!box.cellTableMatches(clone,p));assert.ok(box.cellTableMatches(p,p)); // Detect a different readback.
    clone.bands[0].rates[0]=-1;assert.ok(box.cellTableError(clone,8));clone.bands[0].rates[0]=0;clone.bands[1].from_c=-5;assert.ok(box.cellTableError(clone,8)); // Reject negative rates and duplicate boundaries.
    invoke("Object.assign(state.line_charge,{requested:true,commanded:true,relay_on:true,permitted:true,heat_requested:true,heat_accepted:true,heat_for_charge:true,heater_on:null,heater_c:6,target_c:12,heat_reason:'Heat requested',reason:'Set full AC draw'})"); // Reproduce the installed timed reply while the charger needs its own setting.
    const overview=invoke('overviewBatteryTemperature({})'),chargerStatus=invoke('lineChargerGroups(lineLive())'),heatRows=invoke('heatingRows(lineLive())'); // Exercise all shared status surfaces.
    assert.match(overview,/Heater on/);assert.match(overview,/Cells 6.0 °C · Preheat 12.0 °C/);assert.equal(invoke('heaterRequestStatus(state.battery.jbd)'),'Heater on'); // The original 6 to 12 reading is explicit.
    assert.match(heatRows,/Heater on/);assert.match(heatRows,/Unconfirmed/);assert.match(heatRows,/Preheat target/);assert.match(chargerStatus,/Set full AC draw/); // Charger setup stays in Operation.
    assert.doesNotMatch(overview+heatRows,/>Heating<|Heat requested|Set full AC draw|>Off</);assert.equal(chargerStatus.split('Set full AC draw').length,2); // No duplicate or contradictory heater rows.
    assert.match(invoke("lineChargerGroups({...lineLive(),full_draw_a:6.606})"),/6\.606 A/); // Preserve all three decimal places in the charger allowance.
    for(const reason of ['Appliances using Line Power','Line Power unavailable','Line Power overload']){ // A charger restriction does not stop a battery-powered heater.
      box.state.line_charge.reason=reason;assert.ok(invoke('lineChargerGroups(lineLive())').includes(box.acChargerWait(box.state.line_charge)||reason));assert.equal(overview,invoke('overviewBatteryTemperature({})')); // The battery status stays unchanged.
    } // End charger reason sweep.
    assert.equal(invoke("heaterRequestStatus({fresh:true,heater_state_known:true,heater_on:false,heater_timed_requested:false})"),'Heater off'); // Another pack cannot borrow the primary reply.
    invoke("Object.assign(state.line_charge,{heater_on:true,heat_reason:'Heating'})"); // Positive independent feedback.
    assert.match(invoke('overviewBatteryTemperature({})'),/>Heater on</);assert.equal(invoke('heaterRequestStatus(state.battery.jbd)'),'Heater on');assert.match(invoke('heatingRows(lineLive())'),/>Heating</); // Every page agrees.
    invoke("Object.assign(state.line_charge,{heater_on:null,heat_accepted:false,heat_reason:'Waiting for battery'})"); // No accepted reply yet.
    assert.match(invoke('overviewBatteryTemperature({})'),/Waiting for battery/);assert.doesNotMatch(invoke('heatingRows(lineLive())'),/Heater on|>Heating</); // A lost reply is not operation.
    const beforeTarget={...box.state.line_charge}; // Keep later heater tests independent of the AC example.
    invoke("Object.assign(state.line_charge,{installed:true,requested:true,permitted:false,commanded:false,relay_on:false,reason:'Set full AC draw',heater_on:false,heat_requested:false,heat_accepted:false,heat_for_charge:false,heater_c:11.25,target_c:10,minimum_c:10,heat_reason:'Target reached'})"); // Reproduce the owner’s warm battery with no AC rating.
    for(const auto of [true,false]){ // Automatic and manual requests share the same final permissions.
      box.state.line_charge.auto=auto; // Do not simulate a bypass for manual requests.
      const warm=invoke('overviewBatteryTemperature({})'); // Inspect the live component.
      assert.match(warm,/Heater off/);assert.match(warm,/AC charger · Set full AC draw/); // Both decisions remain legible together.
      assert.match(invoke('solsticeChargingStatus()'),/AC charger · Set full AC draw/); // Battery also explains why the AC charger is waiting.
      assert.match(invoke('chargingLimitRows(lineLive())'),/Charging minimum/); // Cell temperature alone cannot promise a start.
      assert.doesNotMatch(invoke('heatingRows(lineLive())'),/Set full AC draw/); // Keep AC setup outside the heater group.
    } // End mode examples.
    for(const changed of [{requested:false},{installed:false},{permitted:true},{commanded:true}])assert.equal(box.acChargerWait({...box.state.line_charge,...changed}),''); // No stale AC warning after a state change.
    Object.assign(box.state.line_charge,beforeTarget); // Restore the prior heat request.
    box.refresh=async()=>{box.state=box.mock}; // This isolated command fixture has no DOM. Render its shared status explicitly below.
    invoke("Object.assign(state.battery.jbd,{temperatures_c:[1,8,9],heater_on:false,heater_timed_requested:false});Object.assign(settings,{heater_target_c:10,heater_stop_c:15,heater_start_c:5})"); // Cold board alone cannot trigger heat.
    await invoke("dispatchCommand('heater','set','automatic')");assert.equal(box.state.line_charge.heat_requested,false);assert.equal(box.state.line_charge.heater_c,8); // Match the two selected probes in preview.
    await invoke("dispatchCommand('heater','set','on')");assert.equal(box.state.line_charge.heat_accepted,true);assert.equal(box.state.line_charge.heater_on,null); // Preview acknowledges the request only.
    await invoke("dispatchCommand('heater','set','off')");assert.equal(box.state.line_charge.heat_reason,'Stopping'); // Release preserves the last pulse window.
    assert.match(invoke('heatingRows(lineLive())'),/Stopping/);assert.match(invoke('overviewBatteryTemperature({})'),/Stopping/); // Release is visible in both renderers.
    console.log('PASS: Line Power supply, charger ownership, Custom validation, heating and wait state'); // Keep dashboard results distinct from hardware evidence.
  }
 { // Exercise confirmation, stale recording rejection and the one-write clear transaction in the actual dashboard.
  const env={...context,window:{...context.window,confirm:()=>false},AbortController};vm.createContext(env);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),env); // Keep this test separate from the real browser and card.
  vm.runInContext("state={history_cache_id:'old'};PREVIEW=false",env); // Give the test a live-shaped recording.
  const calls=[];let fresh='old',retired='';env.q=()=>null; // Navigation may leave the History page before completion.
  env.forgetClearedHistory=async id=>{retired=id}; // Record the commit only after the worker confirms it.
  env.recorderStatus=async (url,opts)=>{calls.push([url,opts]);return url.endsWith('snapshot')?{history_cache_id:fresh}:opts?{state:'clearing'}:{state:'complete',history_cache_id:'new'}}; // Capture all requests and simulate an asynchronous worker.
  env.window.setTimeout=fn=>fn();await env.clearHistoryFromDashboard();assert.equal(calls.length,0); // Cancel is entirely local.
  env.window.confirm=()=>true;fresh='other';await env.clearHistoryFromDashboard();assert.equal(calls.length,1);assert.equal(retired,''); // Stale views cannot wipe a different recording.
  fresh='old';await env.clearHistoryFromDashboard();assert.equal(calls.length,4);assert.equal(retired,'new'); // Snapshot, single POST, then GET only.
  assert.equal(calls[2][1].method,'POST');assert.deepEqual(JSON.parse(calls[2][1].body),{confirm:'Clear History',history_cache_id:'old'});assert.equal(calls[2][1].headers['X-Solstice-Request'],'1'); // No general file API or admin key in the browser.
  console.log('PASS: History cancellation, stale recording rejection and one confirmed clear'); // Keep the reset contract explicit.
 } // End of local recording reset checks.

 { // Exercise paged and legacy source directories through the actual browser reader.
  const env={...context,AbortController};vm.createContext(env);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),env); // Isolate directory ownership from graph fixtures.
  env.historyDisplayIdentity=()=> 'paged-recording'; // Keep all metadata pages on one current installation.
  const baseId=2**52,maximumId=baseId+4294967295*65536+65535;assert.ok(Number.isSafeInteger(maximumId)); // The full raw sequence and window ordinal fit without precision loss.
  const sources=Array.from({length:300},(_,i)=>[i===299?maximumId:baseId+(i+1)*65536,1000+i*3600,4599+i*3600,i+1]); // Exceed the old256window limit with exact opaque keys.
  let calls=[];env.fetchWithTimeout=async url=>{const params=new URLSearchParams(url.split('?')[1]),cursor=Number(params.get('cursor')||0);assert.equal(params.get('paged'),'1');calls.push(cursor);if(cursor)assert.equal(params.get('revision'),'4294967295');const next=cursor+64;return {ok:true,status:200,json:async()=>({version:1,complete:true,revision:4294967295,sources:sources.slice(cursor,next),next_cursor:next<sources.length?next:null})}}; // Serve only bounded revision-bound pages.
  const [a,b]=await Promise.all([env.preparedManifest(true),env.preparedManifest(true)]); // Simultaneous graphs must join one metadata reader.
  assert.equal(a,b);assert.equal(a.sources.length,300);assert.ok(a.sources.some(s=>s[0]===maximumId));assert.deepEqual(calls,[0,64,128,192,256]); // No truncation or duplicate page read.
  env.graphCatalog=null;env.fetchWithTimeout=async()=>({ok:true,status:200,json:async()=>({version:1,complete:false,sources:[[1,1000,2000,7]]})}); // Model installed v4.0.0's unpaged v1 response.
  const legacy=await env.preparedManifest(true);assert.equal(legacy.sources.length,1);assert.equal(legacy.complete,false); // Old firmware remains usable without paging fields.
  env.graphCatalog=null;env.fetchWithTimeout=async url=>{const cursor=new URLSearchParams(url.split('?')[1]).get('cursor');return {ok:true,status:200,json:async()=>({version:1,complete:true,revision:cursor?18:17,sources:[sources[cursor?1:0]],next_cursor:cursor?null:1})}}; // Change the immutable directory between pages.
  await assert.rejects(env.preparedManifest(true),error=>error.status===409);assert.equal(env.graphCatalog,null);assert.equal(env.graphCatalogRead,null); // Partial or mixed metadata is never committed.
  for(const page of [{version:1,complete:true,revision:1,sources:[sources[0]],next_cursor:0},{version:1,complete:true,sources:[[Number.MAX_SAFE_INTEGER+1,1000,2000,1]]},{version:1,complete:true,sources:[[-1,1000,2000,1]]}]){ // Reject stalled cursors and unsafe IDs before any binary request.
   env.fetchWithTimeout=async()=>({ok:true,status:200,json:async()=>page});await assert.rejects(env.preparedManifest(true),/History changed/); // No fallback scan can hide malformed metadata.
  } // End malformed pages.
  calls=[];env.fetchWithTimeout=async url=>{const cursor=new URLSearchParams(url.split('?')[1]).get('cursor');return {ok:true,status:200,json:async()=>({version:1,complete:true,revision:1,sources:[sources[0]],next_cursor:cursor?null:1})}}; // Repeat a source on the next page.
  await assert.rejects(env.preparedManifest(true),/History changed/);assert.equal(env.graphCatalogRead,null); // Duplicate IDs cannot overwrite coverage.
  console.log('PASS: paged History catalog keeps safe window IDs, shares requests, rejects mixed revisions and accepts legacy firmware'); // Source verification only.
 } // End directory paging.

 { // Exercise the actual prepared-block first paint without any controller request.
  const graph={...context,AbortController,structuredClone};vm.createContext(graph);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),graph); // Isolate graph caches and the real pure reducer.
  graph.historyDisplayIdentity=()=> 'recording-A';graph.graphTask=input=>Promise.resolve(graph.runGraphTask(input)); // Keep identity fixed while executing production reduction.
  let disk=new Map(),diskReads=0; // Model persistent validated blocks after memory eviction.
  const db={transaction(){let pending=0;const tx={objectStore(){return {get(key){const request={result:disk.get(key)};pending++;diskReads++;queueMicrotask(()=>{if(request.onsuccess)request.onsuccess();if(--pending===0&&tx.oncomplete)tx.oncomplete()});return request}}}};return tx}}; // Complete one asynchronous local transaction.
  graph.graphDatabase=()=>Promise.resolve(db); // No HTTP or physical storage is involved.
  const sources=[[2,44201,87400,22],[1,1000,44200,11]],catalog={identity:'recording-A',sources,complete:true}; // Two stable source segments cover the requested day.
  const options=[{device:'jbd',metric:'battery_voltage',unit:'V'},{device:'jbd',metric:'temperature_3',unit:'C'},{device:'jbd',metric:'charge_fet',unit:'bool'}]; // Analog and discrete measurements use the same path.
  function record(source,value,flags=0){return {sum:value*2,firstValue:value,min:value,max:value,lastValue:value,firstEpoch:source[1]+10,lastEpoch:source[2]-10,count:2,flags}} // Retain actual source bounds and sample counts.
  function retain(source,step,option,value,flags=0){const key=graph.graphBlockKey(source,step,option);disk.set(key,{key,rows:[record(source,value,flags)],identity:'recording-A'})} // Use the production unit-qualified key.
  { // An identical archive key can occur on a different controller or card.
   const key=graph.graphBlockKey(sources[0],86400,options[0]),kept=new Map(); // Retain the exact requested interval.
   disk.set(key,{key,rows:[record(sources[0],200)],identity:'recording-B'}); // A plausible foreign row must never enter the current graph.
   await graph.graphStoreBlocks(db,[key],null,kept,kept);assert.equal(kept.size,0); // Require actual recording ownership on exact hits.
   retain(sources[0],86400,options[0],13);const pending=graph.graphStoreBlocks(db,[key],null,kept,kept); // The card can change before the disk callback.
   graph.historyDisplayIdentity=()=> 'recording-B';await pending;assert.equal(kept.size,0); // The late reply must not seed the replacement recording.
   graph.historyDisplayIdentity=()=> 'recording-A';disk.clear();diskReads=0; // The positive case below uses the same key and correct identity.
  }
  { // A restart invalidates the active file but leaves checksum-identical closed recordings usable.
   const live=[0,87401,88200,31],key=graph.graphBlockKey(sources[0],86400,options[0]),activeKey=graph.graphBlockKey(live,86400,options[0]); // Use one live and one closed segment.
   graph.alignGraphMemory('recording-A');graph.rememberGraphBlock(activeKey,[record(live,13)]);retain(sources[0],86400,options[0],13); // The earlier browser had an in-memory live sample and a saved day.
   disk.set(activeKey.replace(/^1:0:\d+:\d+:\d+:/,'1:live:'),{key:activeKey,identity:'recording-A',rows:[record(live,13)]}); // Simulate the prior active-file slot.
   graph.historyDisplayIdentity=()=> 'recording-B';graph.URLSearchParams=URLSearchParams; // Begin a fresh controller boot with the same physical archive.
   graph.fetchWithTimeout=async url=>{assert.match(url,/catalog=1/);return {ok:true,status:200,json:async()=>({version:1,complete:true,sources:[live,sources[0]]})}}; // Any binary redownload fails this case.
   const manifest=await graph.preparedManifest(true); // Require the new controller's current source checksums.
   const reused=await graph.graphSeries([sources[0]],[options[0]],86400,()=>true); // An exact saved source needs no network data.
   assert.equal(reused[0][0].sum,26);assert.equal(graph.graphTiming.requests,0);assert.ok(!graph.graphMemory.has(activeKey)); // A new boot must drop the previous live tail.
   const retained=new Map();await graph.graphStoreBlocks(db,[activeKey],null,retained,retained);assert.equal(retained.size,0); // IndexedDB cannot reintroduce stale live readings.
   graph.graphMemory.clear();graph.fetchWithTimeout=async()=>({ok:true,status:200,json:async()=>({version:1,complete:true,sources:[[2,44201,87400,99]]})}); // Change only the contents of the closed segment.
   await graph.preparedManifest(true);await graph.graphStoreBlocks(db,[key],null,retained,retained);assert.equal(retained.size,0); // Reject the old key even with matching boundaries.
   graph.graphCatalog=null;graph.historyDisplayIdentity=()=> 'recording-A';disk.clear();diskReads=0; // Keep subsequent range tests independent.
   console.log('PASS: new boot reuses matching archives only after catalog verification and discards changed or live blocks'); // Keep the acceptance result visible.
  } // End restart replay.
  for(const source of sources)for(const option of options)retain(source,86400,option,option.unit==='bool'?1:12,option.unit==='bool'?2:0); // Only daily analog data and canonical state data are initially cached.
  let frames=[];const first=await graph.paintSavedBlocks(catalog,options,1000,87400,()=>true,rows=>frames.push(rows)); // Restore cached data before waiting for network detail.
  assert.ok(first&&first._summary&&first.length);assert.equal(new Set(first.map(p=>p.metric)).size,3); // Every available graph receives a first drawing.
  assert.ok(first.filter(p=>p.metric==='battery_voltage').every(p=>p.interval===86400)); // Daily summaries never masquerade as hourly samples.
  assert.ok(first.filter(p=>p.metric==='charge_fet').every(p=>p.interval===3600&&p.value===1)); // Preserve canonical state steps.
  assert.ok(diskReads>0);assert.equal(graph.graphTiming.requests,0); // Persistent reuse performs no controller request.
  for(const source of sources)retain(source,3600,options[0],13.4);graph.graphMemory.clear(); // Add complete finer coverage with a different value.
  const finer=await graph.paintSavedBlocks(catalog,options,1000,87400,()=>true,()=>{}); // Prefer hourly coverage when the whole range is available.
  assert.ok(finer.filter(p=>p.metric==='battery_voltage').every(p=>p.interval===3600&&p.value===13.4)); // Do not double-count daily and hourly representations.
  disk=new Map();graph.graphMemory.clear(); // Prove the request remains complete beyond the global LRU size.
  const largeSources=Array.from({length:100},(_,i)=>[i+1,1000+i*86400,1000+(i+1)*86400-1,i+1]).reverse(); // One hundred immutable reporting segments.
  const many=Array.from({length:8},(_,i)=>({device:'jbd',metric:'trace_'+i,unit:'V'})); // Eight independent measurements need eight hundred keys.
  for(const source of largeSources)for(const option of many){const key=graph.graphBlockKey(source,86400,option),p=record(source,12);p.lastEpoch=p.firstEpoch;p.count=1;p.sum=12;disk.set(key,{key,rows:[p],identity:'recording-A'})} // Keep each day independently identifiable.
  const large=await graph.paintSavedBlocks({identity:'recording-A',sources:largeSources},many,1000,1000+100*86400-1,()=>true,()=>{}); // The local working set must survive global eviction.
  assert.equal(large.length,800);assert.equal(graph.graphMemory.size,720); // Retain the full drawing without enlarging the normal cache.
  disk=new Map();graph.graphMemory.clear();frames=[]; // Exercise progressive replacement with more than one foreground batch.
  const spans=[[2,100001,260000,22],[1,1000,100000,11]],nine=Array.from({length:9},(_,i)=>({device:'jbd',metric:'series_'+i,unit:'V'})); // Nine traces cross the eight-series batch boundary.
  for(const source of spans)for(const option of nine)retain(source,86400,option,12); // All neighbors have a coarse measured first frame.
  let timing='';graph.sessionStorage={setItem:(key,value)=>{assert.equal(key,'SolsticeHistoryReadTiming');timing=value},getItem:()=>timing}; // Retain only bounded local timing metadata for Health.
  graph.graphCatalog={identity:'recording-A',sources:spans,complete:true};graph.preparedManifest=async()=>graph.graphCatalog; // Keep source identity unchanged during refinement.
  graph.graphSeries=async(selected,plain)=>plain.map(()=>[record(spans[1],14)]); // Complete one selected batch at a time using current measured values.
  const refined=await graph.readPreparedGraphs(1000,260000,nine,new AbortController().signal,rows=>frames.push(rows),false,false); // Run the production refinement loop.
  assert.equal(new Set(frames[0].map(p=>p.metric)).size,9);assert.equal(new Set(frames[1].map(p=>p.metric)).size,9); // Updating eight traces cannot blank the ninth.
  assert.ok(frames[1].some(p=>p.metric==='series_8'&&p.value===12));assert.ok(refined.every(p=>p.value===14)); // Replace each neighbor only when its own finer values arrive.
  const diagnostic=JSON.parse(timing);assert.equal(diagnostic.status,'ready');assert.ok(Number.isFinite(diagnostic.first_values_ms)&&Number.isFinite(diagnostic.complete_ms));assert.equal(diagnostic.cached_first_values,true);assert.equal(diagnostic.controller_requests,0); // First data and completion remain separate from visible paint.
  assert.match(graph.networkPerformanceOverview({page_writes:{}}),/History first values.*Browser cache/); // Existing Health can read the same-tab timing after navigation.
  graph.graphCatalog.complete=false;const unfinished=await graph.readPreparedGraphs(1000,260000,nine,new AbortController().signal,()=>{},false,false);assert.equal(unfinished._earliest,1000);assert.equal(JSON.parse(timing).status,'partial');graph.graphCatalog.complete=true; // An unknown internal archive gap cannot be certified as complete merely because the range starts after the oldest known source.
  const cancelled=new AbortController();cancelled.abort();await assert.rejects(graph.readPreparedGraphs(1000,260000,nine,cancelled.signal,()=>{},false,false));assert.equal(JSON.parse(timing).status,'cancelled'); // A cancelled read cannot leave diagnostic Loading behind.
  const partialRows=[{epoch:120000,value:12}];partialRows._storage='recording-A';partialRows._bounds=[1000,260000];partialRows._earliest=1000;assert.equal(graph.coveredHistoryPeriod(partialRows,[1000,260000],'recording-A'),null);assert.equal(graph.historyWindowPreview(partialRows,[1000,260000])._earliest,1000); // A partial catalog can remain visible but cannot certify a later range hit or lose its marker during a crop.
  const boundaryRows=[{plotSummary:true,epoch:1200,firstEpoch:1000,lastEpoch:1200,firstValue:11,lastValue:12,value:11.5,min:11,max:12,count:2,interval:600},{plotSummary:true,epoch:2000,firstEpoch:1800,lastEpoch:2200,firstValue:13,lastValue:14,value:13.5,min:13,max:14,count:2,interval:600}];boundaryRows._summary=true;const clipped=graph.historyWindowPreview(boundaryRows,[1100,2000]);assert.deepEqual(Array.from(clipped,p=>p.value),[12,13]); // A 7D to 24H crop keeps only measured boundary values and never imports an out-of-range extrema.
  assert.equal(graph.graphOldestReading([[9,1000,6000,2],[10,2000,4000,3]]),1000); // All-time charts must retain the left edge of a longer overlapping source.
  boundaryRows._storage="recording-A";boundaryRows._bounds=[1000,2200]; // Reuse the same broad aggregate that supplied the visible graph.
  assert.equal(graph.coveredHistoryPeriod(boundaryRows,[1100,1150],"recording-A"),null); // A range inside one wide bin needs finer data, not a certified blank.
  const noSample=graph.coveredHistoryPeriod(boundaryRows,[1300,1700],"recording-A");assert.ok(noSample&&noSample.length===0); // A genuine empty interval between measured segments stays empty.
  const trace={id:'sensor',device:'dev',metric:'volts',label:'Battery',unit:'V'};let visits=0; // Use a selection independent of installed equipment.
  Object.assign(graph,{page:'history',historyTab:'trends',historyRange:'7d',trendDate:'',PREVIEW:false,trendOptions:()=>[trace],historySelection:()=>[trace],q:()=>null,syncHistoryControls(){},bindHistoryControls(){},drawLoggedTrend(){},showHistoryProgress(){},cancelExactChart(){},historyDisplayWindow:()=>[1000,2200]}); // Exercise the visible Trends path without the DOM.
  graph.requestDisplayHistoryRows=async()=>{const points=[{device:'dev',metric:'volts',epoch:2000,value:13}];if(++visits===1)points._earliest=1000;else points.unshift({device:'dev',metric:'volts',epoch:1500,value:12});return points}; // The second pass can see a previously missing archive in the middle.
  await graph.loadTrendData(false);assert.equal(graph.completedTrendKey,'');assert.equal(graph.trendData.sensor.length,1); // Keep the visible partial while letting a later request complete it.
  await graph.loadTrendData(false);assert.equal(visits,2);assert.equal(graph.trendData.sensor.length,2);assert.ok(graph.completedTrendKey); // Revisit immediately without waiting for the sixty-second cache to expire.
  await graph.loadTrendData(false);assert.equal(visits,2); // A complete view is still reused without any new fetch.
  let resumeVisibility=null,reschedules=0;graph.window={...context.window,setTimeout(){throw Error('Hidden warm work must wait for visibility')}};graph.document={...context.document,hidden:true,addEventListener:(name,callback)=>{resumeVisibility=callback},removeEventListener(){}};graph.scheduleDashboardWarm=()=>{reschedules++};const sleeping=new AbortController();graph.pendingDashboardPlot={controller:sleeping,visible:false};sleeping.abort();await assert.rejects(graph.readPreparedGraphs(1000,260000,nine,sleeping.signal,()=>{},false,false),/cancelled/);graph.document.hidden=false;resumeVisibility();assert.equal(reschedules,1);graph.pendingDashboardPlot=null; // A hidden-tab abort queues exactly one warm retry after the current owner unwinds.
  const available={a:partialRows,b:[]},traces=[{id:'b'},{id:'a'}]; // An incomplete trace can share a chart with a fully prepared one.
  assert.equal(graph.historyGraphPartial(available,traces,{start:900}),true);assert.equal(graph.historyGraphPartial(available,traces,{start:1000}),false);assert.equal(graph.historyGraphPartial(available,[{id:'b'}],{start:900}),false); // Only label a view that really crosses a marked boundary.
 assert.equal(graph.dailyCoverageText([{covered_s:3599,expected_s:3600}],false),'1 s missing'); // Keep precise diagnostic counts.
 assert.equal(graph.dailyCoverageText([{covered_s:3600,expected_s:3600}],false),'Full coverage'); // A complete day needs no invented gap.
 assert.doesNotMatch(graph.conceptMain.toString()+graph.dailyDayDetails.toString()+graph.obsDailyReadout.toString(),/Recording gaps|daily average|dailyCoverageText|Recorded coverage/i); // Keep diagnostics off the energy display.
 assert.match(graph.chargerCoverageReport({controllers:[{id:'demo',name:'Roof'}],daily_energy:{controllers:[{controller:'demo',covered_s:3571,expected_s:3600}]}}),/Roof[\s\S]+29 s missing/); // Preserve the original measurement in Health.
 const sampleWatch={clock:{epoch:176},storage:{interval_s:60,online:true},control_timing:{trend_log:{samples_saved:3,samples_missed:0,queue_depth:0,last_sample_epoch:160,previous_sample_epoch:40,first_sample_epoch:100}}}; // Compare actual saved timestamps on either side of the restart.
 assert.match(graph.recordingHealth(sampleWatch),/On schedule[\s\S]*60 s between saves/); // Use saved points for the recorder, independent of solar integration.
 sampleWatch.clock.epoch=230;assert.match(graph.recordingHealth(sampleWatch),/Save overdue/); // Detect an overdue save even if the counters have not advanced.
 sampleWatch.control_timing.trend_log.queue_depth=1;assert.match(graph.recordingHealth(sampleWatch),/Writing to card/); // A pending save is not a dropped measurement.
 assert.equal(graph.recordingHealth({}),""); // Do not manufacture a healthy status without the logging counters.

  assert.match(graph.dailyCoverageText([{covered_s:43200,expected_s:86400},{yield_kwh:1}],true),/12(?:\.0)? h missing.*some coverage unavailable/); // Daily coverage remains explicit when one charger has no measured coverage fields.
  console.log('PASS: prepared daily/hourly first paint, persistent reuse, bounded memory and stable progressive refinement'); // This is browser-code proof only.
 } // End prepared graph first-paint regressions.
 context.state=structuredClone(context.mock);await context.loadSettings();
 { // Exercise independent SmartShunt records without creating any Bluetooth control session.
   const shuntEnv={...context,AbortController,structuredClone}; // Keep four-meter and mixed-BMS cases out of the shared dashboard fixture.
   vm.createContext(shuntEnv);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),shuntEnv); // Load the real registry, flow and History helpers.
   const shunts=[
     {id:'shunt-bank',name:'Bank meter',type:'SmartShunt',role:'Battery bank',address:'AA:BB:CC:DD:EE:01',connection:'Bluetooth LE',transport:'Bluetooth LE',enabled:true,shunt_rating_a:500,shunt_orientation:'normal'},
     {id:'shunt-inverter',name:'Inverter meter',type:'SmartShunt',role:'Inverter DC',address:'AA:BB:CC:DD:EE:02',connection:'Bluetooth LE',transport:'Bluetooth LE',enabled:true,shunt_rating_a:400,shunt_orientation:'reversed'},
     {id:'shunt-camper',name:'Camper meter',type:'SmartShunt',role:'Camper DC loads',address:'AA:BB:CC:DD:EE:03',connection:'Bluetooth LE',transport:'Bluetooth LE',enabled:true,shunt_rating_a:300,shunt_orientation:'normal'},
     {id:'shunt-solar',name:'Solar branch meter',type:'SmartShunt',role:'Solar branch',address:'AA:BB:CC:DD:EE:04',connection:'Bluetooth LE',transport:'Bluetooth LE',enabled:true,shunt_rating_a:200,shunt_orientation:'normal'}
   ]; // Give every physical meter a distinct stable address and measurement purpose.
   const jbds=[
     {id:'jbd-primary',name:'House battery',type:'JBD',role:'House battery',address:'AA:BB:CC:DD:EE:11',connection:'Bluetooth LE',transport:'Bluetooth LE',enabled:true},
     {id:'jbd-secondary',name:'Aux battery',type:'JBD',role:'Auxiliary battery',address:'AA:BB:CC:DD:EE:12',connection:'Bluetooth LE',transport:'Bluetooth LE',enabled:true}
   ]; // Two BMS records must not cause a shunt or an arbitrary BMS to become the bank authority.
   const meter=(id,role,voltage,current,power,load)=>({id,monitored_role:role,fresh:true,voltage_sense_v:voltage,current_a:current,power_w:power,load_current_a:current,load_power_w:load}); // Keep each synthetic reading tied to one registry identity.
   const meters=shunts.map((d,index)=>meter(d.id,d.role,12+index/10,index+1,(index+1)*10,(index+1)*10)); // Supply distinct values so accidental cross-routing is observable.
   const baseState={modular_devices:shunts,device_meters:[meters[0],meters[3]],battery:{jbd:{fresh:true,voltage_v:13.2,current_a:2,power_w:26,soc_pct:70}},controllers:[],dc_load_meter:meters[2],inverter_load_meter:{...meters[1],enabled:true},ac_flow:{source_a_available:false,source_b_available:true,vehicle_power_available:false,camper_ac_present:false},daily_energy:{}}; // The controller sends dedicated meters separately from the other circuits.
   for(const records of [shunts,shunts.slice(0,3).concat(jbds)]){ // Cover four concurrent shunts and three shunts with two JBD records.
     shuntEnv.settings={modular_devices:structuredClone(records),jbd_mac:'AA:BB:CC:DD:EE:11'}; // Select the primary BMS explicitly in the mixed case.
     shuntEnv.state={...structuredClone(baseState),modular_devices:structuredClone(records),device_meters:baseState.device_meters.filter(m=>records.some(r=>r.id===m.id)).map(m=>structuredClone(m))}; // Never create a second copy of a dedicated sample.
     assert.equal(new Set(records.filter(d=>d.type==='SmartShunt').map(d=>d.address)).size,records.filter(d=>d.type==='SmartShunt').length,'each SmartShunt keeps a unique Bluetooth address'); // Address identity cannot collapse two meters.
     assert.equal(shuntEnv.configuredBattery()?.id,records===shunts?undefined:'jbd-primary','a shunt-only system has no implicit JBD and a mixed system uses the selected address'); // A second JBD never silently replaces the selected primary.
     assert.deepEqual(shuntEnv.configuredShunt('Battery bank').id,'shunt-bank'); // Bank role resolves by purpose, not display name.
     assert.equal(shuntEnv.configuredShunt('Inverter DC').id,'shunt-inverter'); // Inverter DC remains on its dedicated branch.
     assert.equal(shuntEnv.configuredShunt('Camper DC loads').id,'shunt-camper'); // Camper DC remains on its dedicated branch.
     const activeShunts=records.filter(d=>d.type==='SmartShunt'&&d.enabled!==false); // Disabled records are not current measurement owners.
     for(const device of activeShunts){ // Check every active record against its own fresh reply.
       const reading=shuntEnv.shuntMeter(device.id); // Use the dashboard's lookup without repairing its result in the test.
       assert.equal(reading&&reading.id,device.id,'measurement remains bound to its SmartShunt ID'); // No record may borrow a neighbor's sample.
     }
     assert.deepEqual(shuntEnv.additionalShuntDevices().map(d=>d.id).sort(),activeShunts.filter(d=>!['Inverter DC','Camper DC loads'].includes(d.role)).map(d=>d.id).sort(),'only independent roles become additional nodes'); // Dedicated boundaries are not duplicated as extra branches.
     assert.equal(new Set(shuntEnv.additionalShuntDevices().map(d=>d.id)).size,shuntEnv.additionalShuntDevices().length,'one flow node per independent shunt'); // Prevent duplicate aggregate counting.
     if(records!==shunts){assert.equal(shuntEnv.configuredShunt('Solar branch'),null);continue;} // Only the four-shunt example includes this solar meter.
   const solar=shuntEnv.configuredDevice('shunt-solar');const solarMeter=shuntEnv.state.device_meters.find(d=>d.id===solar.id);solarMeter.fresh=false;assert.equal(shuntEnv.liveFlowWatts(solar.id),null,'stale shunt data cannot animate or contribute power');solarMeter.fresh=true; // Freshness gates visible flow.
     solarMeter.monitored_role='Custom DC branch';assert.equal(shuntEnv.shuntMeter(solar.id),null,'a role-changed snapshot cannot satisfy the current shunt');solarMeter.monitored_role=solar.role; // Role metadata prevents stale assignment reuse.
     const oldRecords=shuntEnv.settings.modular_devices;shuntEnv.settings.modular_devices=oldRecords.filter(d=>d.id!==solar.id);assert.equal(shuntEnv.configuredShunt('Solar branch'),null,'removed shunt leaves no active selector');assert.equal(shuntEnv.shuntMeter(solar.id),null,'removed shunt leaves no current reading');shuntEnv.settings.modular_devices=oldRecords; // Historical rows are outside this current-live ownership check.
   }
   const assigned={...shunts[1],id:'dc_load_meter',name:'Inverter DC Input',role:'Inverter AC loads'}; // A saved ID can outlive its original wiring assignment.
   const metersInUse=[assigned,{id:'meter-ac',type:'PZEM-016',role:'AC power monitoring',name:'AC Power Monitor',modbus_unit_id:1,connection:'RS485'},{id:'meter-dc',type:'PZEM-017',role:'Camper DC loads',name:'Camper DC Loads',modbus_unit_id:2,connection:'RS485'}]; // Use the installed name and role combinations.
   shuntEnv.settings.modular_devices=metersInUse; // Supply the three independent meter assignments.
   const directory=shuntEnv.hardwareRegistry(shuntEnv.settings); // Use the same directory markup on desktop and phone.
   for(const [i,product] of ['Victron SmartShunt','Peacefair PZEM-016','Peacefair PZEM-017'].entries())assert.ok(directory.includes('<strong>'+metersInUse[i].name+'</strong><small>'+product+'</small>')); // Matching names and roles must not suppress the model.
   assert.match(shuntEnv.equipmentPolicyFields('lineMeter',shuntEnv.settings),/name="line_meter_id".*AC Power Monitor · 1/); // Show the actual unit even when there is only one AC monitor.
   assert.match(shuntEnv.equipmentEditorFields(metersInUse[2]),/name="setup_role".*Camper DC loads.*name="setup_name"/); // The measurement choice precedes optional naming.
   assert.match(directory,/Cabinet temperature.*Add sensor for fan.*Inside temperature.*Add sensor for furnace/); // Unassigned channels stay visible without fake readings.
   assert.match(directory,/data-equipment-settings="cabin"[^>]*>.*?<strong>Furnace<\/strong><small>Thermostat<\/small>/); // The furnace is a permanent route, even with no assigned output or inside sensor.
   assert.match(directory,/data-add-temperature="Cabinet"/);assert.match(directory,/data-add-temperature="Cabin"/); // Temperature setup is separate from operating the equipment.

   const setup=shuntEnv.temperatureEditor('Cabinet',null); // Prepare an inline editor with no registry write.
   assert.match(setup,/name="setup_type".*XY-MD02.*JRTH424/);assert.match(setup,/value="Cabinet" selected>Cabinet fan/); // Prefer the fan when entering from the cabinet row.
   assert.match(setup,/value="" selected>Select address/);assert.doesNotMatch(setup,/value="[12]" [^>]*>[12]<\/option>/); // No assumed sensor address and no conflicts with either PZEM.
   assert.equal(metersInUse.length,3); // Merely opening setup must not configure a device.
   const assignedClimate=shuntEnv.hardwareRegistry({modular_devices:[...metersInUse,{id:'sensor-test',type:'XY-MD02',role:'Cabinet',name:'Cabinet temperature',connection:'RS485',modbus_unit_id:3}]}); // Show the first saved sensor and leave the other location available.
   assert.match(assignedClimate,/Cabinet temperature<\/strong><small>Senzooe XY-MD02/);assert.doesNotMatch(assignedClimate,/Add sensor for fan/);assert.match(assignedClimate,/Add sensor for furnace/); // Replace only the location that has been configured.
   console.log('PASS: meter names and product captions, AC assignment and two direct temperature setup paths'); // UI contract, not connected sensor evidence.
   shuntEnv.settings.modular_devices=[assigned]; // Open the meter under the same name as the installed directory entry.
   const input={enabled:true,fresh:true,voltage_sense_v:13.04,load_current_a:0.746,load_power_w:9.7278}; // Dedicated readings have no device ID or signed power field.
   shuntEnv.state={...baseState,modular_devices:[assigned],device_meters:[],inverter_load_meter:input,daily_energy:{boundaries:[{controller:assigned.id,energy_wh:235}]}}; // A separate camper sample must never be substituted.
   const openMeter=()=>{shuntEnv.detail(assigned.id,null,false);return vm.runInContext('devicePageState',shuntEnv)}; // Exercise the actual Settings device page.
   const liveMeter=openMeter(); // The heading and all three measurement rows must use a single fresh sample.
   assert.equal(liveMeter.reading,'9.7 W');assert.match(liveMeter.body,/13\.04 V.*0\.75 A.*9\.7 W/s); // Match the precision used by the device page.
   assert.match(shuntEnv.deviceToday(liveMeter),/235/);assert.match(shuntEnv.deviceHoverText(assigned.id),/13\.04 V.*0\.7 A/); // Preserve today's energy and match the shared hover.
   input.fresh=false;assert.equal(openMeter().reading,'Unavailable');assert.doesNotMatch(openMeter().body,/13\.04 V|9\.7 W/); // No old watts after the radio goes quiet.
   Object.assign(input,{fresh:true,load_current_a:0,load_power_w:0});assert.equal(openMeter().reading,'0.0 W'); // A measured zero is available.
   input.enabled=false;assert.equal(openMeter().reading,'Unavailable'); // The disabled inverter channel cannot borrow a camper sample.
   assigned.role='Camper DC loads';assert.equal(openMeter().reading,'30.0 W'); // Reassign by role without changing the meter ID.
   console.log('PASS: dedicated inverter and camper SmartShunt device pages, stale, zero, disabled and reassigned readings'); // Keep this separate from hardware proof.
   {
  const ui={...context,AbortController,structuredClone}; // Start the saved registry empty for a real wizard lifecycle.
  vm.createContext(ui);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),ui); // Run the same dashboard source shipped to the browser.
  const errorNode={textContent:''}; // Retain any validation reason for a failed save.
  Object.assign(ui,{settings:{modular_devices:[],battery_monitor_id:'auto'},state:{modular_devices:[],controllers:[],battery:{packs:[]}},wizardRead(){},q:id=>id==='#wizardError'?errorNode:null,render(){},closeHardwareWizard(){ui.hardwareWizard=null},notify(){}}); // Replace only the form inputs and redraw.
  for(let n=1;n<=12;n++){ // Exercise the owner-requested four- and eight-pack inventories.
    ui.hardwareWizard={type:'JBD',name:'Pack '+n,role:'Battery '+n,icon:'battery',transport:'Bluetooth LE',serial:'',key:'',enabled:true,address:'AA:BB:CC:DD:81:'+n.toString(16).padStart(2,'0').toUpperCase(),jbd_hardware_id:'PackModel'+n,jbd_software_version:'98'}; // Identity is supplied by the dashboard.
    await ui.saveHardwareWizard({preventDefault(){},currentTarget:{querySelector:key=>key==='#wizardError'?errorNode:null}}); // Scope the submission to its own form. // Use the production branch up to the editor's local persistence boundary.
    assert.equal(ui.settings.modular_devices.length,n,errorNode.textContent||'all batteries must be addable from an empty list'); // No single-stream enrollment restriction.
    assert.equal(new Set(ui.settings.modular_devices.map(d=>d.id)).size,n); // Every entry retains a unique key.
  } // Publish a copy as if the serialized records had been returned by the controller.
  const records=JSON.parse(JSON.stringify(ui.settings.modular_devices)); // Simulate the next dashboard read without a firmware flash.
  const readings=records.map((d,i)=>({id:d.id,address:d.address,soc_pct:45+i,voltage_v:13+i/100,charge_fet:i%2===0,discharge_fet:true,control_ready:true,connected:true,fresh:true,hardware_id_live:true,hardware_id_known:true,hardware_id:d.jbd_hardware_id,software_version:d.jbd_software_version,cells_mv:[3244,3245+i],temperatures_c:[19,20+i],cells_fresh:true})); // Two independent live examples are enough to exercise identity separation.
  ui.state.modular_devices=records;ui.state.battery={jbd:readings[0],packs:readings.slice(1)};ui.mock=structuredClone(ui.state); // Reproduce the wire format.
  ui.settings.battery_monitor_id=records[1].id; // Select another pack without changing the house device.
  assert.equal(ui.batteryBankReadings().soc_pct,46);assert.equal(ui.devicePresentation('battery').name,'Pack 2'); // Summary values and presentation must agree.
  assert.equal(ui.matchingJbdLiveIdentity(records[1]).hardware_id,'PackModel2'); // Pair only with the selected live device.
  assert.equal(ui.equipmentDefinitions('battery').filter(p=>p.options.some(o=>o.device===records[7].id)).length,5); // Last pack receives the full detail chart set.
  assert.equal(ui.batteryPageOptions().every(o=>o.device===records[1].id),true); // Cell spread and level cannot mix batteries.
  assert.ok(ui.batterySwitchControls().includes('data-command-target="jbd-8"')); // All configured controls are available by name.
  await ui.dispatchCommand('jbd-2','charge_fet','true@'+records[1].address); // Route a form submission to the selected simulated pack only.
  assert.equal(ui.mock.battery.packs[0].charge_fet,true);assert.equal(ui.mock.battery.packs[2].charge_fet,false); // Preserve every other session.
  assert.equal(ui.jbdReadingsFor({...records[1],address:records[2].address}),null); // A replaced peer must not inherit the old readings.
  ui.settings.modular_devices=[shunts[0]];ui.state.modular_devices=[shunts[0]];ui.settings.battery_monitor_id='shunt-bank'; // A battery shunt needs no BMS.
  assert.equal(ui.devicePresentation('battery').name,'Bank meter');assert.ok(ui.equipmentDefinitions('battery').some(p=>p.options.some(o=>o.device==='shunt-bank'&&o.metric==='bank_soc'))); // Confirm the existing shunt panels and the corrected title.
  console.log('PASS: twelve JBD records from blank setup, exact pack identity, controls and History, and a shunt-only bank'); // Distinguish local editor proof from hardware.
}
const victronSource=fs.readFileSync(path.join(root,'Victron.ino'),'utf8');const privateTarget=victronSource.slice(victronSource.indexOf('static const ModularDeviceRecord *privateSolarTarget'),victronSource.indexOf('void serviceSmartSolar30Control')); // Inspect the actual authenticated worker selector.
   assert.match(privateTarget,/VICTRON_SMARTSOLAR/);assert.doesNotMatch(privateTarget,/SMARTSHUNT|SmartShunt/,'SmartShunts do not consume the private SmartSolar BLE slot'); // Shunts use passive advertisement decoding only.
   console.log('PASS: four SmartShunts and three-shunt/two-JBD inventories preserve roles, unique addresses, stale/removal ownership and no duplicate flow nodes'); // Keep this host-only acceptance distinct from physical pairing.
 } // End independent SmartShunt and mixed-BMS fixtures.
 { // Run in an isolated dashboard instance so no device requests reach the camper.
   const env={...context,AbortController,structuredClone}; // Keep the browser primitives from this fixture.
   vm.createContext(env);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),env); // Load the actual assembled product.
   env.state=structuredClone(env.mock);await env.loadSettings();env.render=()=>{}; // Isolate navigation side effects.
   const fixture=JSON.parse(JSON.stringify(env.settings.modular_devices.slice(0,11))); // Use the public preview inventory, independent of private commissioning records.
   assert.equal(fixture.length,11); // Check the eleven sample registrations.
   env.PREVIEW=false; // Exercise the real dashboard request and response handling against an in-memory receiver.
   for(const existing of [false,true]){ // Cover both empty and previously commissioned installations.
     let records=existing?structuredClone(fixture):[];env.settings.modular_devices=records;env.state.modular_devices=records; // Reset test ownership.
     env.fetchWithTimeout=async(url,opts)=>{ // Simulate successful storage replies only and refuse other endpoints.
       assert.match(url,/^\/api\/v1\/devices/);const body=JSON.parse(opts.body); // All writes use the same device owner.
       if(opts.method==='DELETE')records=records.filter(d=>d.id!==body.id); // Remove exactly one identity.
       else if(opts.method==='POST'){assert(!records.find(d=>d.id===body.id));records=records.concat(body)} // Re-add its original profile.
       else{assert.equal(opts.method,'PUT');records=records.map(d=>d.id===body.id?{...d,...body}:d)} // Change only the selected device.
       return {ok:true,json:async()=>({saved:true,devices:structuredClone(records)})}; // The dashboard must consume returned state.
     }; // No live API is reachable in this context.
     const write=(op,d)=>env.writeDeviceRecord('/api/v1/devices',op,d); // Call the production transport with an isolated backend.
     if(!existing)for(const d of fixture)await write('POST',d); // Seed one device at a time from an empty registry.
     const spare={id:'test-sunsaver',name:'SunSaver MPPT',enabled:true,type:'SunSaverMPPT',fresh:false}; // Additional supported profile absent from the camper.
     await write('POST',spare); // Exercise the same registry API without describing a physical installation.
     for(const enabled of [false,true]){await write('PUT',{id:spare.id,enabled});assert.equal(env.configuredDevice(spare.id)?.enabled===true,enabled)} // Check selector visibility.
     await write('DELETE',{id:spare.id});assert(!env.state.modular_devices.some(r=>r.id===spare.id)); // Keep the real fixture intact for the following cases.
     for(const d of fixture){ // Exercise all identities without manually touching production.
       for(const enabled of [false,true]){await write('PUT',{id:d.id,enabled});assert.equal(env.settings.modular_devices.find(r=>r.id===d.id).enabled,enabled)} // Preserve unrelated registrations.
       await write('DELETE',{id:d.id});assert(!env.state.modular_devices.some(r=>r.id===d.id)); // A deletion must be observable.
       await write('POST',d);assert.deepEqual(env.settings.modular_devices.slice().sort((a,b)=>a.id.localeCompare(b.id)),fixture.slice().sort((a,b)=>a.id.localeCompare(b.id))); // Exact identity and field round trip.
     } // End eleven device cycles.
   } // End both registry origins.
   const supportedProfiles=['TriStar60','SmartSolar30','ProStar40','SunSaverMPPT','JBD','SmartShunt','PZEM-016','PZEM-017','XY-MD02','JRTH424','Renogy','AC Charger','Generator','Inverter']; // Keep the catalogue contract sourced from the real wizard profile list.
   env.settings.modular_devices=structuredClone(fixture);env.state.modular_devices=structuredClone(fixture); // Restore the complete commissioned registry before rendering selectors.
   env.savedSettingsReady=true;env.settingsSection='devices';env.controlSection='equipment';env.page='settings'; // Select the actual installation pages used for registry edits.
   const settingsMarkup=env.settingsView(); // Render the maintained Settings page rather than a hand-built selector fixture.
   assert.match(settingsMarkup,/id="addHardware"[^>]*>(?:(?!<\/button>)[\s\S])*?Add device/); // Keep the add action available with installed records.
   for(const record of fixture){assert.match(settingsMarkup,new RegExp('data-equipment-detail="'+record.id+'"'));assert.doesNotMatch(settingsMarkup,/data-remove-device=/)} // Navigate straight into settings for one device.
   env.document.querySelector('#modal').removeAttribute=()=>{};env.openHardwareWizard(); // Open the real Add-device catalogue without committing a record.
   const catalogue=env.document.querySelector('#modalbody').innerHTML; // Read the rendered wizard body from the existing DOM shim.
   for(const profile of supportedProfiles)assert(catalogue.includes('data-choose-device="'+profile+'"'),profile); // Require every supported choice in the actual Add device wizard.
   env.closeHardwareWizard(); // Leave the modal closed before the lifecycle cases.
   const retainedEpoch=env.historyDayStart(Date.now()/1000)-86400; // Use a real reporting boundary for retained history.
   const retainedRecord={epoch:retainedEpoch,controller:'TriStar60',yield_kwh:1.25,quality:'calculated',current:false}; // Keep one actual device history row across registry removal.
   env.dailyHistoryData=[retainedRecord];env.dailyHistoryRange='7d';env.dailyHistoryLoaded=true;env.dailyDataKey='all';env.dailyFailedKey='';env.dailyHistoryError=''; // Make the real daily reducer consume the retained row.
   const dated=env.dailyCalendarRows([{epoch:retainedEpoch-2*86400,utc_offset_minutes:-360,yield_kwh:0},retainedRecord]); // Exercise a measured zero, an empty day and a real reading.
   assert.equal(dated.length,7);assert.equal(dated[3].yield_kwh,0);assert.equal(dated[4].yield_kwh,null);assert.equal(dated[5].yield_kwh,1.25); // Missing dates must not collapse the calendar.
   const beforeChart={dailyDataKey:env.dailyDataKey,dailyHistoryError:env.dailyHistoryError,dailyHistoryLoading:env.dailyHistoryLoading}; // Exercise the calendar without changing the device lifecycle fixture.
   env.dailyDataKey=env.dailyViewKey();env.dailyHistoryLoading=true; // Keep the selected period while the first source is pending.
   const emptyGraph=()=>env.dailyGraph('all','Solar',{days:[]});assert.match(emptyGraph(),/aria-busy="true"/); // Reserve the chart area without rendering a single live bar.
   env.dailyHistoryLoading=false;env.dailyHistoryError='failed';assert.match(emptyGraph(),/History unavailable/); // A failed period must explain the absence of data.
   env.dailyHistoryError='';assert.match(emptyGraph(),/No recorded solar energy/); // An empty period is different from an inaccessible one.
   assert.equal(env.dailyCalendarRows([retainedRecord]).length,7);Object.assign(env,beforeChart); // One retained day occupies one column of the selected week.

   const beforeHistory=env.dailyGroups('all');assert.equal(beforeHistory[0].rows[0].controller,'TriStar60'); // Confirm the history row is visible before removal.
   const removed=fixture.find(record=>record.id==='TriStar60');const unrelated=fixture.find(record=>record.id==='SmartSolar30'); // Choose one solar owner and one unaffected solar owner from the fixture.
   let commandPosts=0;let records=structuredClone(fixture);env.fetchWithTimeout=async(url,opts)=>{ // Mock only the production device endpoint and command endpoint.
     if(url==='/api/v1/commands'){commandPosts++;return {ok:true,json:async()=>({accepted:true})};} // Count commands while leaving the command receiver successful.
     assert.match(url,/^\/api\/v1\/devices/);const body=JSON.parse(opts.body); // Keep lifecycle writes tied to the device receiver.
     if(opts.method==='DELETE')records=records.filter(record=>record.id!==body.id); // Apply the selected removal to the in-memory registry.
     else if(opts.method==='POST')records=records.concat(body); // Restore the exact submitted identity on re-add.
     else records=records.map(record=>record.id===body.id?{...record,...body}:record); // Apply only the requested edit fields.
     return {ok:true,json:async()=>({saved:true,devices:structuredClone(records)})}; // Return the same confirmed shape as the real endpoint.
   }; // End the lifecycle receiver.
   env.settings.modular_devices=records;env.state.modular_devices=records; // Reset the receiver to the commissioned inventory.
   const historySectionsBefore=env.historySections();assert(historySectionsBefore.some(section=>section[0]==='daily')); // Keep the solar History section while the registry is complete.
   await env.writeDeviceRecord('/api/v1/devices','DELETE',{id:removed.id}); // Remove one configured solar device through the production writer.
   assert.equal(env.settings.modular_devices.some(record=>record.id===removed.id),false); // Removed equipment leaves the active registry.
   assert.equal(env.configuredDevice(removed.id),undefined);assert(env.configuredDevice(unrelated.id)); // Removal must not orphan or remove an unrelated device.
   assert.equal(env.configuredLocalType('Generator')?.id,'generator'); // Generator ownership remains available after unrelated removal.
   assert.equal(env.dailyGroups('all')[0].rows[0].controller,removed.id); // Historical rows remain addressable after current removal.
   assert(env.historySections().some(section=>section[0]==='daily')); // Retained history keeps its section even when the device is absent.
   assert(!env.settingsView().includes('data-equipment-detail="'+removed.id+'"'));assert.match(env.settingsView(),new RegExp('data-equipment-detail="'+unrelated.id+'"')); // Rendered selectors follow the current registry, not stale fallbacks.
   const removedControls=env.controlsView();assert(!removedControls.includes('data-command-target="'+removed.id+'"')); // Removed equipment cannot retain a command owner.
   const unrelatedControls=env.controlsView();assert(unrelatedControls.length>100); // Remaining equipment still has a usable command surface.
   await env.writeDeviceRecord('/api/v1/devices','POST',removed); // Restore the exact saved profile through the normal add writer.
   assert.deepEqual(env.settings.modular_devices.map(record=>record.id).sort(),fixture.map(record=>record.id).sort()); // Re-add restores all identities without creating a duplicate.
   assert.equal(env.configuredDevice(removed.id).type,removed.type); // Restoration returns the original profile type.
   const restoredSections=env.historySections();assert(restoredSections.some(section=>section[0]==='performance')); // A restored solar profile returns its supported History section.
   const batteryRecord=fixture.find(record=>record.type==='JBD'); // Use the installed battery record to exercise a missing dependency.
   await env.writeDeviceRecord('/api/v1/devices','DELETE',{id:batteryRecord.id}); // Remove the battery through the same confirmed registry writer.
   assert.equal(env.configuredBattery(),null);assert(!env.historySections().some(section=>section[0]==='battery')); // Battery-dependent selectors disappear instead of inventing a battery.
   assert(env.configuredDevice(unrelated.id));assert(env.historySections().some(section=>section[0]==='daily')); // Solar history and unrelated equipment remain available without the battery accessory.
   await env.writeDeviceRecord('/api/v1/devices','POST',batteryRecord); // Restore the dependency after checking its absence.
   assert(env.configuredBattery()); // Restoration returns the battery-backed path.
   const savedRegistry=structuredClone(records);const chargers=env.configuredSolarDevices().map(device=>fixture.find(record=>record.id===device.id));assert.equal(chargers.length,3); // Use every installed charger identity represented by the fixture.
   env.dailyHistoryData=chargers.map((record,index)=>({epoch:retainedEpoch-index*86400,controller:record.id,yield_kwh:index+1,quality:'calculated',current:false})); // Give each charger an independent retained row.
   for(const charger of chargers){ // Remove each configured charger independently while retaining its historical row.
     await env.writeDeviceRecord('/api/v1/devices','DELETE',{id:charger.id}); // Use the production removal writer for this charger.
     assert.equal(env.configuredDevice(charger.id),undefined); // The removed charger leaves the active registry.
     assert(env.dailyGroups('all').some(day=>day.rows.some(row=>row.controller===charger.id))); // Its retained history remains addressable while absent.
     assert(env.configuredDevice(batteryRecord.id));assert(!env.settingsView().includes('data-equipment-detail="'+charger.id+'"')); // The unrelated battery remains available during charger removal.
   } // Finish the per-charger missing-history cycle.
   assert.equal(env.configuredSolarDevices().length,0); // All installed chargers are absent from the active registry.
   for(const record of [...records])await env.writeDeviceRecord('/api/v1/devices','DELETE',{id:record.id}); // Remove remaining non-charger records before testing an empty installation.
   assert.equal(records.length,0); // Check the simulated persistent registry as well as the projected controls.
   assert.match(env.settingsView(),/id="addHardware"[^>]*>(?:(?!<\/button>)[\s\S])*?Add device/);assert(!env.settingsView().includes('data-equipment-detail=')); // Empty Settings keeps Add device and no stale edit selectors.
   assert.equal(env.dailyGroups('all').length,chargers.length); // The empty active registry does not erase retained charger days.
   for(const record of savedRegistry)await env.writeDeviceRecord('/api/v1/devices','POST',record); // Restore every original record through confirmed saved responses.
   assert.deepEqual(env.settings.modular_devices.map(record=>record.id).sort(),savedRegistry.map(record=>record.id).sort()); // Saved reload state restores the original identities without duplicates.
   assert.deepEqual(env.state.modular_devices.map(record=>record.id).sort(),env.settings.modular_devices.map(record=>record.id).sort()); // Runtime and saved registry projections agree after restoration.
   assert.equal(commandPosts,0); // Reconfiguring simulated devices must never send an equipment command.
   const rejectedBefore=structuredClone(env.settings.modular_devices);let rejectedCalls=0;env.fetchWithTimeout=async(url,opts)=>{rejectedCalls++;return {ok:false,status:409,json:async()=>({error:'That device identity is already configured.'})};}; // Exercise a real validation rejection without mutating the registry.
   await assert.rejects(env.writeDeviceRecord('/api/v1/devices','PUT',{id:removed.id,name:'Rejected edit'}),/Save unconfirmed|already configured/); // Rejected edits surface uncertainty and do not claim success.
   assert.deepEqual(env.settings.modular_devices,rejectedBefore);assert.equal(rejectedCalls,1); // The rejected edit leaves the previous registry intact and sends once.
   env.inventoryNeedsRead=false;env.fetchWithTimeout=async(url,opts)=>{ // Supply a read-only reconciliation for a lost-save recovery attempt.
     if(opts&&opts.method){return {ok:false,status:503,json:async()=>({error:'storage unavailable'})};} // A subsequent write is not replayed while storage is unavailable.
     if(url==='/api/v1/devices')return {ok:true,json:async()=>({devices:structuredClone(rejectedBefore)})}; // Reconcile the current device list first.
     return {ok:true,json:async()=>({saved:true})}; // Confirm the storage probe without changing device records.
   }; // End the recovery receiver.
   await assert.rejects(env.writeDeviceRecord('/api/v1/devices','PUT',{id:removed.id,enabled:false}),/Save unconfirmed|Device list refreshed/); // A failed write remains blocked until the list is rechecked.
   assert.deepEqual(env.settings.modular_devices,rejectedBefore); // Recovery cannot silently apply an unconfirmed edit.
   assert.equal(commandPosts,0); // Registry removal does not issue a physical command or claim ownership transfer.
   let attemptedWrites=0,reads=0; // Count a lost reply and failed read without replaying the write.
   env.fetchWithTimeout=async(url,opts)=>{ // Only the second inventory read can reconcile the interrupted update.
     if(opts?.method){attemptedWrites++;throw Error('reply lost')} // Do not assume the controller rejected the request.
     if(url==='/api/v1/devices'){reads++;return {ok:reads>1,json:async()=>({devices:structuredClone(rejectedBefore)})}} // Hold until recovery.
     assert.equal(url,'/api/v1/configuration-storage');return {ok:true,json:async()=>({saved:true})}; // Confirm storage separately.
   }; // The fake transport cannot reach an installed device.
   const trySave=()=>env.writeDeviceRecord('/api/v1/devices','PUT',{id:removed.id,enabled:false}); // The edit must never replay automatically.
   await assert.rejects(trySave(),/Save unconfirmed/);assert.equal(env.inventoryNeedsRead,true); // An unavailable list keeps the barrier.
   await assert.rejects(trySave(),/Device list refreshed/);assert.equal(attemptedWrites,1);assert.equal(reads,2); // The second click only reconciles.
   assert.equal(env.inventoryNeedsRead,false);assert.deepEqual(env.settings.modular_devices,rejectedBefore); // Confirm the recovered inventory.
   console.log('PASS: isolated clean and migrated device round trips, all chooser profiles, retained history, rejection and interrupted save recovery'); // Print after all assertions complete.
   env.page='history';env.historyTab='daily';env.dailyGroups=()=>[]; // Hold daily solar at its real empty state.
   { // An abandoned event response must never suppress the next visit.
     let calls=0,finish; // Delay the original response until its replacement has finished.
     env.fetchWithTimeout=async(url)=>{ // Never contact the live controller.
       assert.equal(url,'/api/v1/history/events?limit=25');calls++; // A new visit must be able to issue another request.
       if(calls===1)await new Promise(resolve=>{finish=resolve}); // Model an old read that ignores cancellation.
       return {ok:true,json:async()=>({events:[{source:'Battery',message:'Recorded'}]})}; // Use the real event reader.
     }; // Restore normal behavior in the next isolated VM.
     const old=env.conceptLoadContext(true);assert(env.conceptBoundaryBusy); // Start with an in-flight read.
     env.stopDashboardSharedReads(null,false);assert(!env.conceptBoundaryBusy); // Navigation releases the loading state.
     await env.conceptLoadContext(false);assert.equal(calls,2);assert(env.conceptEventsAt>0); // The new read finishes immediately.
     const confirmed=env.conceptEventRows;finish();await old; // Let the cancelled request arrive last.
     assert.equal(env.conceptEventRows,confirmed);assert(!env.conceptEventError); // No stale error or overwritten result.
     const graph=env.dailyGraph,main=env.conceptMain,compare=env.dailySolarComparison;let builds=0; // Count the optional graph work.
     env.conceptMain=()=>'';env.dailySolarComparison=()=>({});env.dailyGraph=()=>{builds++;return 'record-plot'}; // Isolate secondary plots from the main view.
     env.expandedPanels['concept-details']=false;assert(!env.renderDailyHistoryMarkup().includes('record-plot'));assert.equal(builds,0); // Nothing hidden is constructed.
     env.expandedPanels['concept-details']=true;assert(env.renderDailyHistoryMarkup().includes('record-plot'));assert(builds>0); // Expanding the panel still provides the plots.
     env.expandedPanels['concept-details']=false;env.dailyGraph=graph;env.conceptMain=main;env.dailySolarComparison=compare; // Restore the real drawing helpers.
     console.log('PASS: cancelled events release retry, late responses stay isolated and hidden daily plots are lazy'); // Report completed checks only.
   } // The calendar tests exercise independently selected periods.
   { // The retained Storage wait brackets three complete days.
     const originalBattery=env.pageCharts.battery;const savedFetch=env.fetchWithTimeout;const priorRender=env.render; // Isolate policy loading from the rest of the fixture.
     const savedConfiguredBattery=env.configuredBattery;env.configuredBattery=()=>({id:'jbd'});env.PREVIEW=false;env.page='history';env.historyTab='daily';env.dailyHistoryLoaded=true;env.dailyDataKey=env.dailyViewKey(); // Exercise the real live calendar branch.
     let holdReads=0;env.render=()=>{};env.fetchWithTimeout=async()=>{holdReads++;return {ok:true,json:async()=>({ready:true,holds:[]})}}; // Count the low-priority request.
     env.pageCharts.battery={busy:true,rangeStart:env.conceptPeriodDays().start,at:1};env.loadChargeHolds();assert.equal(holdReads,0); // No storage competition while a page is pending.
     env.pageCharts.battery.busy=false;env.loadChargeHolds();env.loadChargeHolds();assert.equal(holdReads,1); // Finishing the selected graph releases exactly one policy request.
     await new Promise(resolve=>setImmediate(resolve));env.pageCharts.battery=originalBattery;env.fetchWithTimeout=savedFetch;env.render=priorRender;env.configuredBattery=savedConfiguredBattery; // Restore the regular chart fixture.
     const events=[[1797228000],[1797832800]]; // Model a recorded Storage hold across the test dates.
     const from=events.at(-2)[0],until=events.at(-1)[0],day=1797400800; // Use the start and resume decisions, never a wattage guess.
     const dates=[0,.002,.003].map((value,i)=>({epoch:day+i*86400,value})); // The display rounds these samples to zero Wh.
     env.chargeHoldRanges=[[from,until,1]];assert(dates.every(d=>env.recordedHoldReason(d)==='Storage mode')); // Include the complete held dates.
     const markup=env.chargeHoldCaption([{days:dates}]);assert.match(markup,/Charging paused/);assert.equal(markup.split('Storage mode').length,2); // One continuous caption.
     for(const d of [{epoch:day-86400,value:0},{epoch:day+259200,value:0},{epoch:day,value:1},{epoch:day,value:null}])assert.equal(env.recordedHoldReason(d),'Storage mode'); // Day boundaries and positive output do not erase a recorded hold.
     env.chargeHoldRanges=[];assert(!env.recordedHoldReason(dates[0])); // A zero without a policy record carries no stop flag.
   }
   const today=env.historyDayStart(Date.now()/1000); // Use the same reporting boundary as the dashboard.
   for(const days of [7,30,90,365]){ // Every fixed period must affect labels, buckets and outgoing bounds together.
     env.dailyHistoryRange=days+'d';const from=today-(days-1)*86400;assert.equal(env.pageChartRange('battery')[0],from); // A period change must move the first day.
     const c=env.pageCharts.battery;c.rangeStart=from;c.rows=[from,today].map((epoch,i)=>({device:'jbd',metric:'soc',unit:'%',quality:'measured',value:i*41,epoch})); // A zero reading is real.
     const stats=env.batteryDailyInsights();assert.equal(stats.levels.length,days);assert.equal(stats.known.length,2);assert.equal(stats.levels[0].value,0); // Missing days are not zero.
     assert(!env.batteryLevelPanel('test').includes('class="insight-line"')); // Do not connect across a real outage.
   } // End fixed periods.
   env.dailyHistoryRange='all';env.dailyGroups=()=>[{epoch:today-94*86400}];assert.equal(env.batteryDailyInsights().pending,true);env.pageCharts.battery.rangeStart=today-94*86400;assert.equal(env.batteryDailyInsights().levels.length,95); // Bound All by actual ledger dates.
   env.page='battery';assert.equal(env.pageChartRange()[0],today-6*86400); // The equipment page remains weekly.
   const current=env.state,guard={holding:false,pending:false}; // Keep displayed decisions tied to the live snapshot.
   env.state={battery:{jbd:{fresh:true,voltage_v:13.12,charge_fet:true}},charge_voltage:{backstop:guard},solar_policy:{charge_requested:false,reason:'Storage waiting for its lower SOC threshold'},solar_automation:{soc_low_pct:55},controllers:[],modular_devices:fixture}; // Simulate the recorded Storage hold.
   assert.match(env.chartPauseMarkup(),/Storage mode . Charging resumes at 55%/);assert.equal(env.chargeGuardReading(),'Within limit'); // Use the selected threshold.
   assert.match(env.equipmentFaultRecoveryMarkup('battery'),/equipment-recovery\" hidden/); // No latch must not expose a reset.
   Object.assign(env.state.battery.jbd,{charge_protection_latched:true,charge_protection_reset_ready:false,charge_protection_reset_reason:'Charge switch is off'}); // Model a continuing fault without changing equipment.
   assert.match(env.equipmentFaultRecoveryMarkup('battery'),/Charge switch is off.* disabled>Reset battery protection/); // Keep the cause visible beside an unavailable reset.
   env.state.battery.jbd.charge_protection_reset_ready=true;assert.doesNotMatch(env.equipmentFaultRecoveryMarkup('battery'),/ disabled/); // Resolved evidence enables the normal acknowledgement command.
   env.stateLoadError='Disconnected';assert.match(env.equipmentFaultRecoveryMarkup('battery'),/ disabled/);env.stateLoadError=''; // Lost status must not expose a stale reset.
   env.state.generator={fault:true,fault_reset_ready:true,fault_reset_reason:'Generator stopped'};assert.match(env.equipmentFaultRecoveryMarkup('generator'),/data-command-target=\"generator\" data-command-operation=\"reset_fault\"/); // A generator reset is never a Start command.
   guard.cell_limit_mv=3650;assert.equal(env.chargeGuardReading(),'Cell readings unavailable'); // A configured cell cutoff cannot be called safe without fresh cells.
   env.state.battery.jbd.cells_fresh=true;guard.cell_high=true;assert.equal(env.chargeGuardReading(),'Cell above limit · Check battery'); // A high cell must remain visible below the pack cutoff.
   guard.cell_high=false;assert.equal(env.chargeGuardReading(),'Within limit');env.state.battery.jbd.voltage_v=14.61;assert.equal(env.chargeGuardReading(),'Above limit · Check battery');env.state.battery.jbd.voltage_v=13.12; // Cover independent pack, cell and normal cases.
   guard.holding=true;assert.equal(env.chargeGuardReading(),'Stop unconfirmed');env.state.battery.jbd.charge_fet=false;assert.equal(env.chargeGuardReading(),'Charging blocked'); // Require readback before claiming a stop.
   env.state.solar_policy.charge_requested=true;assert.equal(env.chartChargePause(),''); // Zero solar alone does not establish a policy stop.
   env.conceptEventRows=[{epoch:today-1,source:'solar_policy',message:'Active 100% target satisfied'}]; // Last second of the previous reporting day.
   assert.equal(env.recordedChargePause({epoch:today,end:today}),'');assert.match(env.recordedChargePause({epoch:today-86400,end:today-86400}),/Charge target reached/); // No carry into today.
   env.state=current;env.state.history_queries={battery_days:true,exact_pages:true,battery_week:true}; // Enable the exact week route.
   const calls=[];env.requestExactHistoryPages=async(q,s,p,mode)=>{calls.push([+q.get('from'),+q.get('to'),mode]);return [{epoch:+q.get('from'),metric:'soc'}]}; // Record the dates actually requested.
   const calendar={identity:'A',start:today-29*86400,end:today,rows:[{epoch:today-22*86400,metric:'soc'}]}; // Reuse the previously completed month.
   const range=[today-89*86400,today+15],signal=new AbortController().signal; // Verify all boundaries against the same clock.
   let readyBeforeRead=false;const display=rows=>{readyBeforeRead=!calls.length&&rows[0].epoch===today-22*86400}; // Visible points must precede the first transport operation.
   const extended=await env.readBatteryPageRows(range,signal,display,calendar,'A'); // Request only the missing prefix.
   assert(readyBeforeRead);assert.deepEqual(calls,[[range[0],calendar.start-1,'battery-levels']]);assert.equal(extended.length,2); // No second seven-day read.
   calls.length=0;await env.readBatteryPageRows([range[0],today+90],signal,null,calendar,'A'); // An old open day still refreshes after the first paint.
   assert.deepEqual(calls,[[today-6*86400,today+90,true],[range[0],calendar.start-1,'battery-levels']]); // Preserve earlier days and refresh the newest.
   calls.length=0;await env.readBatteryPageRows(range,signal,null,calendar,'B');assert.deepEqual(calls,[[range[0],range[1],'battery-levels']]); // Never use another controller's calendar.
   const instant=Math.floor(Date.now()/1000),dayNow=env.historyDayStart(instant); // The arrival cutoff follows the real clock.
   const liveCalls=[];env.requestExactHistoryPages=async(q)=>{liveCalls.push([+q.get('from'),+q.get('to')]);return [dayNow-3*86400,instant-1,instant+90].map(epoch=>({epoch,metric:'soc'}))}; // Simulate a later sample and a future timestamp.
   const live=await env.readBatteryPageRows([dayNow-86400,instant-2],signal,null,null,'A',true); // A rolling refresh must reuse the complete week.
   assert.deepEqual(liveCalls,[[dayNow-6*86400,dayNow+86399]]);assert.deepEqual(Array.from(live,r=>r.epoch),[instant-1]); // Only the newly available sample belongs in the refreshed window.
   await env.readBatteryPageRows([dayNow-86400,instant-2],signal);assert.deepEqual(liveCalls[1],[dayNow-86400,instant-2]); // An exact historical request keeps both endpoints.
   calls.length=0;env.requestExactHistoryPages=async(q,s,p,mode)=>{calls.push([+q.get('from'),+q.get('to'),mode]);return [{epoch:+q.get('from'),metric:'soc'}]}; // Capture both calendar requests.
   for(const days of [30,90,365]){ // Verify all cold live ranges split before the prepared week.
    calls.length=0;let early=false;const start=dayNow-(days-1)*86400; // Keep the same reporting day across the simulated requests.
    await env.readBatteryPageRows([start,instant],signal,rows=>{if(calls.length===1)early=rows.length===1},null,'A',true); // A direct visit has no saved calendar yet.
    assert(early);assert.deepEqual(calls[0],[dayNow-6*86400,dayNow+86399,true]); // The ready response includes spread and level.
    assert.equal(calls.at(-1)[0],start);for(let i=1;i<calls.length;++i){assert.equal(calls[i][2],'battery-levels');assert.equal(calls[i][1]+1,calls[i-1][0])} // No date crosses the split or repeats.
   } // A fresh week needs only missing dates.
   calls.length=0;const liveCalendar={identity:'A',start:dayNow-6*86400,end:instant,rows:[]}; // Empty dates still count as verified.
   await env.readBatteryPageRows([dayNow-29*86400,instant],signal,null,liveCalendar,'A',true); // Open 30D after a completed 7D calendar.
   assert.deepEqual(calls,[[dayNow-29*86400,dayNow-6*86400-1,'battery-levels']]); // Request just the 23 preceding dates.
   const oldId=env.state.history_cache_id;env.state.history_cache_id='joined-week';calls.length=0; // Verify the real screen-to-screen week handoff.
   await env.readBatteryPageRows([dayNow-29*86400,instant],signal,null,null,'joined-week',true); // Read the cold month as week plus prefix.
   await env.readBatteryPageRows([dayNow-6*86400,instant],signal,null,null,'joined-week',true); // Return to the week in the current minute.
   assert.equal(calls.length,2);env.state.history_cache_id=oldId;env.readyBatteryWeek=null; // Returning to seven dates performs no additional read.
   const pages=[];env.requestExactHistoryPages=async(q,s,p,mode)=>{assert.equal(mode,'battery-levels');pages.push([+q.get('from'),+q.get('to')]);return []}; // Collect real query boundaries.
   await env.readBatteryPageRows([today-364*86400,today+10],new AbortController().signal);assert.equal(pages.length,5); // Cover a full year without overlapping windows.
   for(let i=1;i<pages.length;++i)assert.equal(pages[i][1]+1,pages[i-1][0]); // No midnight can be lost or repeated.
   const controller=new AbortController();controller.abort();await assert.rejects(env.readBatteryPageRows([today-89*86400,today],controller.signal),/cancelled/); // Abandoned requests cannot become completed views.
 } // End isolated registry and period tests.
 { // A delayed settings failure and late cycle samples must preserve the user's current work.
   const liveMode=context.PREVIEW,snapshot=context.state;context.PREVIEW=false;context.state=context.disconnectedState(); // Exercise a cold live connection with the existing preview registry.
   assert.doesNotMatch(context.controlsView(),/data-command-target|data-output-command/);assert.match(context.controlsView(),/Loading equipment/); // Offer no hardware command while awaiting the first snapshot.
   context.state=snapshot;context.PREVIEW=liveMode; // Resume the normal connected fixture.
   const saved={preview:context.PREVIEW,fetch:context.fetchWithTimeout,page:context.page,render:context.render,settings:context.settings}; // Restore the independent live and preview fixtures.
   let calls=0,paints=0,resolveRead;context.PREVIEW=false;context.page='battery';context.render=()=>paints++; // An unrelated tab must keep its current view.
   context.fetchWithTimeout=async()=>{calls++;if(calls===1)throw Error('startup timeout');return new Promise(resolve=>{resolveRead=resolve})}; // Delay the recovery through a real overlapping read.
   await context.loadSettings();context.settingsRecoveryPending=true;context.hasLiveDashboardState=false;context.recoverDashboardSettings();assert.equal(calls,1); // A failed settings request alone never spins.
   context.hasLiveDashboardState=true;context.recoverDashboardSettings();const joined=context.loadSettings();context.recoverDashboardSettings();assert.equal(calls,2); // Exactly one automatic request is shared with a manual read.
   resolveRead({ok:true,json:async()=>({marker:'saved',modular_devices:saved.settings.modular_devices||[]})});await joined;assert.equal(context.settings.marker,'saved');assert.equal(context.settingsLoadError,'');assert.equal(paints,0); // Publish the complete response without replacing fields.
   Object.assign(context,{PREVIEW:saved.preview,fetchWithTimeout:saved.fetch,page:saved.page,render:saved.render,settings:saved.settings}); // Restore the dashboard fixture.
   const prior={query:context.document.querySelectorAll,page:context.page,tab:context.historyTab,delta:context.historyCycleDelta}; // Keep other chart tests independent.
   const counter={},note={},selectors=[];context.page='history';context.historyTab='daily';context.historyCycleDelta=()=>0; // A measured zero belongs in the existing selected row.
   context.document.querySelectorAll=s=>{selectors.push(s);return s.includes('status')?[note]:[counter]};context.refreshDailyCycleText(123); // Only two day-scoped text nodes may change.
   assert.deepEqual(selectors,['[data-cycle-day="123"]','[data-cycle-status-day="123"]']);assert.match(counter.textContent,/0 charge cycles/);assert.equal(note.textContent,''); // The evidence panel is never selected for replacement.
   context.document.querySelectorAll=prior.query;context.page=prior.page;context.historyTab=prior.tab;context.historyCycleDelta=prior.delta; // Restore the existing chart fixture.
 } // End recovery regressions.
 if(process.argv.includes('--network')){await checkNetworkSettings();return}
 checkIdleSolarFlow(); // Keep idle meters and the new balance in agreement.
 { // Replay the owner's measured low-load case and both directions without any charger or relay command.
  const original=context.state,err=context.stateLoadError;context.state=JSON.parse(JSON.stringify(original));context.stateLoadError=false; // Isolate the paired preview.
  const s=context.state,j=s.battery.jbd;delete s.battery.bank; // Exercise readback from the configured pack on an older controller too.
  Object.assign(j,{fresh:true,current_a:1.48,power_w:19.76,voltage_v:13.35}); // Signed battery power is independent from branch estimates.
  s.battery.packs=undefined;s.battery.bank={id:'jbd',fresh:true,current_a:1.48,power_w:19.76,voltage_only:false,power_age_ms:40}; // Supply the selected bank.
  for(const c of s.controllers)Object.assign(c,{fresh:true,health:'online',charge_power_w:c.id==='TriStar60'?23.9502:c.id==='ProStar40'?.301:0,stage:'Bulk',power_age_ms:600}); // Actual controller outputs, excluding the unavailable DC loads meter.
  s.inverter_load_meter={enabled:true,fresh:true,load_power_w:9.8049,power_age_ms:250};s.dc_load_meter={fresh:false,load_power_w:84}; // Never use retained stale watts.
  s.ac_flow.ac_charger_enabled=false;s.ac_flow.renogy_enabled=false; // No active vehicle or Line Power charger.
  const balance=()=>context.measuredDcBalance();let b=balance(); // Compare in tenths of a watt to avoid display rounding discrepancies.
  assert.deepEqual([b.sources,b.loads,b.net,b.battery,b.gap,b.span],[243,98,145,198,53,560]); // 24.3 minus 9.8 leaves 14.5 while the battery reports 19.8.
  assert.match(context.dcPowerHeading(),/Readings differ by 5.3 W/); // The unexplained power stays visible.
  s.battery.bank.power_w=0;assert.equal(balance().gap,-145); // A true reported zero remains visible even with surplus.
  for(const c of s.controllers)c.charge_power_w=0; // Exercise a steady ten watt discharge with no solar.
  s.battery.bank.power_w=-9.8049;assert.equal(balance().gap,0);assert.match(context.dcPowerHeading(),/Power in.*Battery.*9.8 W.*Power used/); // The inverter is counted once.
  for(const lost of s.controllers){ // Exercise each configured identity through the same view.
    lost.fresh=false;lost.charge_power_w=999;const partial=context.dcPowerHeading(); // Last-known power must not leak through a stale sample.
    assert.match(partial,/Partial solar/);assert.match(partial,/offline/);assert.doesNotMatch(partial,/999 W|Unmetered loads|Readings differ/);assert.equal(balance().gap,null); // Preserve all independent measurements.
    lost.fresh=true;lost.charge_power_w=0;assert.equal(balance().gap,0); // Reconnect without replacing the saved device.
  } // End individual disconnects.
  for(const c of s.controllers)c.fresh=false; // Simulate loss of every solar controller with the battery and inverter intact.
  assert.match(context.dcPowerHeading(),/Battery.*9.8 W.*Solar.*Unavailable.*Power used.*Inverter.*9.8 W.*solar chargers unavailable/); // No fleet reading is not zero watts.
  for(const c of s.controllers)c.fresh=true; // Continue with the original fully connected fixture.
  s.battery.bank.power_w=null;assert.equal(balance().gap,null); // A missing reading does not stand for discharge or idle.
  Object.assign(s.battery.bank,{power_w:-90.24,current_a:-6.78}); // Replay the reported 97 W gap.
  s.controllers.find(c=>c.id==='TriStar60').charge_power_w=16.5894;s.inverter_load_meter.load_power_w=9.7356; // Use the same display precision as live power flow.
  Object.assign(j,{heater_timed_accepted:true,heater_power_w_estimate:108}); // An older controller's saved nominal rating must stay hidden.
  assert.match(context.dcPowerHeading(),/Heater.*Unavailable.*Unmetered loads/);assert.doesNotMatch(context.dcPowerHeading(),/97.1 W/);assert.doesNotMatch(context.overviewNow(),/108 W/); // No fixed watts or invented heater measurement.
  Object.assign(j,{heater_estimate_active:true,heater_estimate_pending:true,heater_estimate_method:'draw_change',heater_power_w_estimate:null}); // A freezing reference takes several reports.
  assert.match(context.dcPowerHeading(),/Heater.*Estimating.*Unmetered loads/);assert.doesNotMatch(context.dcPowerHeading(),/97.1 W/); // No combined number.
  Object.assign(j,{heater_estimate_pending:false,heater_power_w_estimate:91.1}); // Separate a supported estimate from the remaining draw.
  assert.match(context.dcPowerHeading(),/Heater.*91.1 W.*Unmetered loads.*6 W/);assert.doesNotMatch(context.dcPowerHeading(),/Left over|Shortfall/); // Both sides add up without changing net amps.
  const flow=s.ac_flow;Object.assign(flow,{source_b_available:true,ats_position:'b',ats_output_ac_valid:true,supplying_source:'source-b',ac_charger_source_permitted:true,ac_charger_enabled:false,ac_charger_enable_known:true,ats_fault:false}); // Match Line Power during actual charge preheat.
  s.ats={...s.ats,confirmed:'source-b',output_ac_valid:true,contact_b:true,contact_a:false}; // No equipment writes.
  s.local_devices=[{id:'ac_charger',latch_on:false}]; // Clear the simulated enabled relay while the battery is preheating.
  s.line_charge={installed:true,auto:true,commanded:false,relay_on:false,heat_requested:true,heat_for_charge:true,requested:false}; // The independent solar decision can leave the charger unrequested.
  assert.match(context.powerNodes(),/data-enable="off"[^>]*>[^]*Disabled/); // Keep the relay state visible while the battery warms.
  assert.match(context.powerNodes(),/Waiting for heat/);s.line_charge.relay_on=true;assert.equal(context.lineChargerWaitingForHeat(s.line_charge),false); // Running equipment takes priority.
  s.line_charge.relay_on=false;flow.ac_charger_source_permitted=false;assert.equal(context.lineChargerWaitingForHeat(s.line_charge),false); // No charger heat message on the inverter.
  Object.assign(s.line_charge,{requested:true,heat_requested:false,heat_for_charge:false,permitted:false,reason:'Charge current limit',output_a:30}); // Match the 91 percent pack before priority changed.
  s.charge_limit={effective_a:55.2,reserved_a:0,adaptive:true,feedback_fresh:true,solar_a:40,solar_output:[{id:'TriStar60',amps:39.8},{id:'ProStar40',amps:.2}]}; // Two actual contributions in a high-solar example.
  assert.match(context.chargerRoomRows(s.line_charge),/Solar output now.*40.00 A.*39.80 A.*0.20 A.*15.2 A/);assert.match(context.acChargerWait(s.line_charge),/charger can supply 30 A.*battery has room for 15.2 A more/); // Explain the shortfall in amps.
  s.charge_limit.solar_a=.39;s.charge_limit.solar_output=[{id:'TriStar60',amps:.39}]; // A cold 91 percent bank can accept this solar and a 30 A VEVOR.
  assert.equal(context.chargerRoom(s.line_charge),null);assert.match(context.chargerRoomRows(s.line_charge),/0.39 A/); // Never report the controller rating as production.
  s.charge_limit.solar_a=null;assert.equal(context.chargerRoomRows(s.line_charge),''); // Incomplete data must not become zero.
  s.charge_limit.feedback_fresh=false;assert.equal(context.chargerRoom(s.line_charge),null); // Drop stale commitments.
  Object.assign(s.line_charge,{reason:'Checking AC current',supply_a:15,full_draw_a:6.6,reserve_a:1,current_a:.028,restart_remaining_s:18}); // Test the actual AC allowance.
  assert.match(context.lineHeadroomRows(s.line_charge),/Other appliances.*Maximum before charging.*7.4 A/);assert.match(context.acChargerWait(s.line_charge),/Checking AC current.*18 s/); // The timer is not a promise of pickup.
  s.charge_voltage={holding:true,battery_fresh:true,reason:'Checking battery voltage'};s.line_charge.reason=s.charge_voltage.reason; // Distinguish a cold start from high voltage.
  assert.equal(context.chartChargePause(),'Checking battery voltage');assert.match(context.solsticeChargingStatus(),/Checking battery voltage/); // Match the chart and status.
  s.inverter_load_meter.fresh=false;assert.equal(balance(),null); // No equation when both load readings are absent.
  s.line_charge={heat_requested:true,heat_accepted:true,heat_reason:'Heat requested',heater_on:null}; // The accepted interval is the existing positive state.
  assert.match(context.overviewBatteryTemperature(j),/live-on-dot.*Heater on/); // Match the dot in Quick controls.
  s.line_charge.heat_accepted=false;assert.doesNotMatch(context.overviewBatteryTemperature(j),/live-on-dot/); // Pending requests remain unlit.
  for(const v of ['AC on','Output on','On','Heater on'])assert.match(context.liveStatusText(v),/live-on-dot/); // Share the status treatment across live readings.
  for(const v of ['Manual On','Heater off','On requested','Unavailable'])assert.doesNotMatch(context.liveStatusText(v),/live-on-dot/); // Never decorate a command or stale text.
  assert.doesNotMatch(context.row('Command','On'),/live-on-dot/);context.stateLoadError=true;assert.equal(balance(),null); // Stale data never produces a comparison.
  context.state=original;context.stateLoadError=err; // Restore the untouched fixture.
  console.log('PASS: metered net, missing and zero watts, signed bank, source ages and active status dots'); // Retain the exercised cases.
 } // End low-load comparison.
 if(process.argv.includes('--idle-flow'))return;
 const inverterIcon=context.glyph('inverter');
 assert.ok(inverterIcon.includes('<rect x="4" y="5" width="16" height="14" rx="2"/>'));
 for(const other of ['solar','loads','system'])assert.notEqual(inverterIcon,context.glyph(other));
 assert.match(context.equipmentEditorFields({type:'Inverter',icon:'inverter',name:'Inverter',address:'board',transport:'Local'}),/<option value="inverter" selected>Inverter<\/option>/,'Settings offers and restores the inverter glyph'); // Check the visible selection rather than internal data notation.
 const iconDevice=context.configuredLocalType('Inverter');
 const iconShunt=context.settings.modular_devices.find(d=>d.role==='Inverter AC loads');
 const savedShuntEnabled=iconShunt.enabled,savedShuntIcon=iconShunt.icon;
 iconShunt.enabled=true;iconShunt.icon='solar';
 assert.equal(iconDevice.icon,'inverter','Preview selects the real inverter icon');
 assert.ok(context.mapDevice('inverter','loads','Inverter',null,'').includes(inverterIcon),'Measurement shunt cannot override equipment icon');
 iconDevice.icon='battery';
 assert.ok(context.mapDevice('inverter','inverter','Inverter',null,'').includes(context.glyph('battery')),'Respect an explicit configured icon choice');
 iconDevice.icon='inverter';iconShunt.enabled=savedShuntEnabled;iconShunt.icon=savedShuntIcon;
 console.log('PASS: inverter glyph, Settings choice and equipment icon ownership');
 const chargerGlyph=context.glyph('charger'),lineGlyph=context.glyph('line_power');
 assert.ok(chargerGlyph.includes('<rect x="5" y="7" width="14" height="14" rx="2"/>'));
 assert.ok(chargerGlyph.includes('M13 10l-4 5h3l-1 3 5-5h-3z'),'Charging bolt inside battery');
 assert.notEqual(chargerGlyph,lineGlyph);
 assert.notEqual(chargerGlyph,context.glyph('battery'));
 const batteryGlyph=context.glyph('battery');
 assert.equal(batteryGlyph.match(/<rect[^>]+\/>/)[0],chargerGlyph.match(/<rect[^>]+\/>/)[0],'Battery and charger share the identical rounded enclosure');
 for(const icon of [batteryGlyph,chargerGlyph])assert.ok(icon.includes('M9 7V4h6v3'),'Same top terminal');
 assert.ok(batteryGlyph.includes('M9 14h6m-3-3v6'),'Main battery retains its plus sign');
 assert.ok(!batteryGlyph.includes('M13 10l-4 5h3l-1 3 5-5h-3z'),'Charging bolt belongs to the charger');
 assert.ok(lineGlyph.includes('M7 4v8m10-8v8M4 12h16M6 12v3a6 6 0 0 0 12 0v-3M12 20v-4'),'Line Power plug unchanged');
 assert.match(context.equipmentEditorFields({type:'AC Charger',icon:'charger',name:'AC charger',address:'board',transport:'Local'}),/<option value="charger" selected>AC charger<\/option>/); // Check the rendered device option.
 const chargerPresentation=context.configuredLocalType('AC Charger'),savedChargerIcon=chargerPresentation.icon;
 assert.equal(chargerPresentation.icon,'charger');
 assert.ok(context.mapDevice(chargerPresentation.id,'line_power',chargerPresentation.name,null,'').includes(chargerGlyph));
 assert.ok(context.acFlowMapNode('','line_power','Line Power','Available',true,[]).includes(lineGlyph));
 assert.equal(context.deviceFlowColour(chargerPresentation.id),'#f495bd','Charger legend retains its identity'); // Legend colour is independent of node type.
 assert.ok(context.mapDevice(chargerPresentation.id,'line_power',chargerPresentation.name,null,'').includes('--device-color:'+context.mapEquipmentColour(chargerPresentation.id,'line_power',false)),'Use the equipment family colour'); // Keep the node consistent with the DC layer.
 chargerPresentation.icon='battery';
 assert.ok(context.mapDevice(chargerPresentation.id,'charger',chargerPresentation.name,null,'').includes(context.glyph('battery')),'Saved icon choices remain configurable');
 chargerPresentation.icon=savedChargerIcon;
 console.log('PASS: separate AC charger and Line Power icons with unchanged colour');
 const pickupGlyph=context.glyph('truck'),solarGlyph=context.glyph('solar');
 assert.ok(pickupGlyph.includes('M8 6l-3 5h3l-1 2 3-4H8z'),'Pickup bed charging bolt');
 assert.ok(pickupGlyph.includes('translate(-2.4 -4) scale(1.2 1.3)'),'Existing pickup optical sizing');
 assert.equal((pickupGlyph.match(/<circle/g)||[]).length,2,'Pickup keeps both wheels');
 assert.ok(solarGlyph.includes('M6 12h12l2 6H4zM10 12l-1 6m5-6 1 6M5 15h14'),'Panel and cell grid');
 assert.ok(solarGlyph.includes('<circle cx="17" cy="6" r="2"/>'),'Solar sun');
 const vehicleCharger=context.configuredLocalType('Renogy');
 assert.ok(context.mapDevice(vehicleCharger.id,'truck',vehicleCharger.name,null,'').includes(pickupGlyph));
 assert.equal(context.deviceFlowColour(vehicleCharger.id),'#c373ff','Vehicle charger colour preserved');
 for(const solarDevice of context.configuredSolarDevices()){
   assert.ok(context.mapDevice(solarDevice.id,'solar',solarDevice.name,null,'').includes(solarGlyph));
 }
 console.log('PASS: pickup charging bolt and gridded solar panel/sun in configured device nodes');
 const sidebarState=structuredClone(context.state);
 const savedSupply=context.settings.line_supply_a;context.settings.line_supply_a=15; // The shared policy reports controlling probes independently of the board.
 for(const [cell,expected] of [[21.5,'21.5 °C'],[-4,'-4.0 °C'],[null,'Unavailable'],[NaN,'Unavailable'],[Infinity,'Unavailable']]){
   context.state.line_charge={heater_c:cell,heater_on:false,heat_requested:false,target_c:12}; // Keep the target distinct from current conditions.
   assert.ok(context.overviewBatteryTemperature({fresh:true,temperatures_c:[44]}).includes('>Cells '+expected+' · Target 12.0 °C</b>')); // The board probe cannot override the control temperature.
 }
 context.state.line_charge={heat_requested:true,heater_on:null,heater_c:4,target_c:10}; // A request is not confirmation.
 context.state.battery.jbd.fresh=true;context.state.battery.jbd.temperatures_c=[20,22];
 context.state.solar_automation={...context.state.solar_automation,mode:'storage',soc_low_pct:55,soc_high_pct:75,active_soc_target_pct:100};
 const reserve=context.reserveGauge(true,true),upper=context.chargerStatusRows();
 assert.ok(reserve.includes('Waiting for battery')&&reserve.indexOf('Waiting for battery')<reserve.indexOf('Storage band'));context.settings.line_supply_a=savedSupply; // The shared heat state precedes the target band.
 assert.ok(reserve.indexOf('Storage band')<reserve.indexOf('>Solstice</h3>'));
 assert.ok(upper.includes('<h3 class="rail-title">Solstice</h3>'));
 assert.ok(reserve.includes('<h3 class="rail-title">Storage band</h3>'),'Identical shared heading class');
 assert.equal((upper.match(/class="charger-charge-row /g)||[]).length,1,'Upper group has only Solstice status');
 assert.ok(!upper.includes('Solstice:'));
 for(const d of context.configuredSolarDevices())assert.ok(!upper.includes(d.name));
 assert.ok(!context.reserveGauge(true).includes('Battery temperature'),'Do not duplicate Battery page probe rows');
 context.state.solar_automation.mode='active';
 const activeReserve=context.reserveGauge(true,true);
 assert.ok(activeReserve.includes('Active target 100%')); // Distinguish the selected target from the saved storage thresholds.
 assert.match(activeReserve,/Storage limits 55% to 75%/);assert.ok(activeReserve.indexOf('>Storage band</h3>')<activeReserve.indexOf('>Solstice</h3>')); // Keep the same range and vertical order when Active is selected.
 const sidebarFlow=context.acFlowState;
 for(const [valid,label,tone] of [[true,'On · ','charging'],[false,'Off','stopped'],[null,'Output unknown','unavailable']]){
   context.acFlowState=()=>({ats_output_ac_valid:valid});
   const markup=context.acTransferControlMarkup();
   assert.ok(markup.includes('<h3 class="rail-title">AC source</h3>'));
   assert.ok(valid===true?markup.includes('<span>'+label):markup.includes('>'+label+'</span>')); // An energized output also identifies the supplying source.
   assert.ok(markup.includes('charger-charge-row '+tone));
 }
 context.acFlowState=sidebarFlow;context.state=sidebarState;
 assert.ok(html.includes('<span>Transfer</span>')&&html.includes('aria-label="Open AC transfer switch status"'),'Compact transfer label keeps the detailed accessible name'); // Match the December schematic.
 console.log('PASS: grouped sidebar headings, status reduction, temperature, target order and AC output labels');
 const beforeInverterMotion=context.acFlowState;
 context.acFlowState=()=>({source_a_available:true});
 assert.equal(context.localFlowMotion('inverter',null).energized,true);
 assert.equal(context.localFlowMotion('inverter',0).energized,false);
 context.acFlowState=()=>({source_a_available:null});
 assert.equal(context.localFlowMotion('inverter',null).energized,false);
 assert.equal(context.localFlowMotion('inverter',100).watts,100);
 context.acFlowState=()=>({source_a_available:false});
 assert.equal(context.localFlowMotion('inverter',100).watts,null,'Off stops motion even while the last watt sample remains');
 context.acFlowState=beforeInverterMotion;
 assert.equal(context.flowWireColour('ac',true),'#62adff'); // AC uses its own conductor colour.
 assert.equal(context.flowWireColour('dc',true),'#b2ffe4'); // DC is consistent across equipment types.
 assert.equal(context.flowWireColour('ac',false),context.flowWireColour('dc',false)); // Both domains show static idle conductors.
 assert.ok(js.includes('color=flowWireColour(options.domain,powered)')); // Exercise the renderer's actual palette lookup.
 const savedGenerator=structuredClone(context.state.generator);
 for(const [running,tone,label] of [[false,'stopped','Stopped'],[true,'charging','Running']]){
   context.state.generator={running_known:true,running,fault:false};
   const status=context.overviewGeneratorControl();
   assert.ok(status.indexOf('data-generator="start"')<status.indexOf('data-generator="stop"'));
   assert.ok(status.indexOf('data-generator="stop"')<status.indexOf('data-generator="automatic"'));
   assert.ok(status.includes('charger-charge-row '+tone));assert.ok(status.includes('>'+label+'</span>'));
   assert.ok(!status.includes('role="alert"'),'Stopped is red, not a generator fault');
 }
 context.state.generator={running_known:false,running:false};
 assert.ok(context.overviewGeneratorControl().includes('charger-charge-row unavailable'));
 context.state.generator=savedGenerator;
 const bFlow={ats_source:'line_power',ats_output_ac_valid:true,source_a_available:false,source_b_available:true,generator_running:false,ac_meter:null};
 for(const kind of ['line_power','load'])assert.equal(context.acFlowMotion(kind,bFlow).energized,true);
 for(const kind of ['inverter','generator'])assert.equal(context.acFlowMotion(kind,bFlow).energized,false);
 assert.equal(context.acSupplyLabel(bFlow),'Line Power');
 assert.equal(context.acSupplyLabel({...bFlow,generator_running:true}),'Generator');
 assert.equal(context.acFlowMotion('generator',{...bFlow,generator_running:true}).energized,true);
 assert.equal(context.acFlowMotion('line_power',{...bFlow,generator_running:true}).energized,false);
 for(const output of [false,null,undefined])assert.equal(context.acFlowMotion('load',{...bFlow,ats_output_ac_valid:output}).energized,false);
 assert.equal(context.acFlowMotion('load',{...bFlow,ats_source:'unknown'}).energized,false);
 assert.equal(context.acFlowMotion('load',{...bFlow,ac_meter:{fresh:true,power_w:0}}).energized,false,'Measured zero overrides fallback');
 assert.equal(context.acFlowMotion('load',{...bFlow,ac_meter:{fresh:true,power_w:420}}).watts,420);
 assert.equal(context.acFlowMotion('inverter',{...bFlow,ats_source:'inverter',source_a_available:true,source_b_available:false}).energized,true);
 const m=context.acSourceBMerge([{from:{x:100,y:90}},{from:{x:100,y:150}}],{x:320,y:180}); // Offset the switch from the true midpoint of the two sources.
 assert.ok(m.x>100&&m.x<320);assert.equal(m.y,120,'Source branches have equal rises and falls even when the switch is lower'); // The common trunk absorbs the difference.
 let particles=0,strokes=0;
 const lineCtx=new Proxy({arc(){particles++},stroke(){strokes++}}, {get(obj,key){return key in obj?obj[key]:(()=>{})},set(obj,key,value){obj[key]=value;return true}});
 const oldAcState=context.acFlowState,oldRibbon=context.ribbon;
 const rect=(left,top,width,height)=>({left,top,right:left+width,bottom:top+height,width,height});
 const el=r=>({getBoundingClientRect:()=>r});
 const icon=el(rect(300,180,34,34)),loadIcon=el(rect(300,280,34,34));
 const source=(kind,x)=>({dataset:{acKind:kind},getBoundingClientRect:()=>rect(x-25,80,90,85),querySelector:selector=>selector==='strong'?el(rect(x-10,135,64,15)):el(rect(x,90,34,34))});
 const branchNodes=[source('line_power',40),source('generator',190)];
 const stage={querySelector:s=>s.includes('junction')?{querySelector:()=>icon}:{querySelector:()=>loadIcon},querySelectorAll:()=>branchNodes};
 const board={getBoundingClientRect:()=>rect(0,0,500,400),querySelector:s=>s==='#acFlowExtension'?stage:null};
 const calls=[];context.acFlowState=()=>bFlow;context.ribbon=(...args)=>calls.push(args);
 context.drawAcEnergy(lineCtx,board);
 const originalStyle=context.getComputedStyle; // Reproduce the browser's interpolated lift without moving a caption.
 for(const lift of [0,-2.75,-5,-1.25]){ // Check both edges of the transition as well as the fully lifted state.
   context.getComputedStyle=()=>({translate:lift?'0px '+lift+'px':'none'}); // Supply the offset applied to the symbol.
   const shifted={nodeType:1,getBoundingClientRect:()=>rect(31,80+lift,34,34)}; // Only the icon moves on hover or keyboard focus.
   const socket=context.flowSocketRect(shifted); // Both AC alignment and DC conductors use this position.
   assert.equal(socket.top,80);assert.equal(socket.bottom,114);assert.equal(socket.left,31); // The label and cable anchors stay put.
 }
 context.getComputedStyle=originalStyle; // Restore the rest of the rendering fixture.
 assert.equal(calls.filter(c=>c[5]==='ac_source_b_trunk').length,1);
 const branches=calls.filter(c=>c[5].endsWith('_branch')),trunk=calls.find(c=>c[5]==='ac_source_b_trunk');
 assert.equal(branches.length,2);for(const branch of branches)assert.deepEqual(branch[2],trunk[1]);
 assert.equal(branches[0][6].energized,true);assert.equal(branches[1][6].energized,false);
 context.ribbon=oldRibbon;context.acFlowState=oldAcState;
 strokes=0;particles=0;context.ribbon(lineCtx,{x:0,y:0},{x:100,y:100},null,2,'voltage-test',{energized:true});assert.ok(strokes>0);assert.equal(particles,0,'Contact evidence illuminates the wire without inventing moving particles');
 strokes=0;const reduced=context.motionReduced.matches;context.motionReduced.matches=true;
 context.ribbon(lineCtx,{x:0,y:0},{x:100,y:100},null,2,'voltage-test',{energized:true});assert.ok(strokes>0,'Reduced motion keeps the energized conductor visible');assert.equal(particles,0);context.motionReduced.matches=reduced;
 for(const type of ['Renogy','AC Charger']){
   const d=context.settings.modular_devices.find(d=>d.type===type),savedSerial=d.serial;d.serial='0,3,1,1';
   const record=context.state.local_devices.find(item=>item.id===d.id),savedLatch=record.latch_on;
   context.state.ac_flow.vehicle_power_available=true;context.state.ac_flow.source_b_available=true;
   context.state.ac_flow.supplying_source='source-b';context.state.ac_flow.ats_output_ac_valid=true;
   record.latch_on=true;
   assert.equal(context.localFlowMotion(d.id,null).energized,true,type+' enabled without watts');
   assert.equal(context.localFlowMotion(d.id,0).energized,false,type+' measured zero');
   context.state.local_io.outputs[2].latch_high=false;
   record.latch_on=false;
   assert.equal(context.localFlowMotion(d.id,100).watts,null,type+' disabled ignores power');
   record.latch_on=true;
   context.state.ac_flow.vehicle_power_available=false;context.state.ac_flow.source_b_available=false;
   context.state.ac_flow.source_a_available=true;
   assert.equal(context.localFlowMotion(d.id,null).energized,false,type+' absent source stays static');
   if(type==='AC Charger'){
     assert.equal(context.localFlowMotion(d.id,100).watts,null,'A alone cannot animate Vevor even with an enable latch and a leftover power value');
     context.state.ac_flow.source_b_available=true;context.state.ac_flow.supplying_source='source-a';
     assert.equal(context.localFlowMotion(d.id,null).energized,false,'Vevor must not charge while ATS loads use A even when B exists');
     assert.equal(context.localFlowMotion(d.id,100).watts,null,'A suppresses leftover measured charger power too');
     const chargerState=context.localChargerState(d); // Use the current registry-backed charger state renderer.
     assert.equal(context.localChargerActive(d),false);
     const chargerText=context.localChargerStatusText(chargerState); // Render the current registry-backed explanation without relying on source encoding.
     assert.ok(chargerText.includes('Not charging')&&chargerText.includes('Source B is not supplying camper AC')); // Explain why the charger is idle without inventing output.
     assert.equal(context.localChargerTone(chargerState),'not-charging'); // Keep the visible status tone paired with the explanation.
     context.state.ac_flow.supplying_source='unknown';
     assert.equal(context.localFlowMotion(d.id,null).energized,false,'Unknown supply cannot enable animation');
     context.state.ac_flow.supplying_source='source-b';
     assert.equal(context.localFlowMotion(d.id,null).energized,true,'B supplying permits animation');
     context.state.ac_flow.ats_output_ac_valid=false;
     assert.equal(context.localFlowMotion(d.id,null).energized,false,'Dead camper output cannot animate');
     context.state.ac_flow.ats_output_ac_valid=true;context.state.ac_flow.ac_charger_source_permitted=false;
     assert.equal(context.localFlowMotion(d.id,null).energized,false,'Firmware stale-evidence gate wins');
     delete context.state.ac_flow.ac_charger_source_permitted;
     context.state.ac_flow.source_b_available=null;
     assert.equal(context.localFlowMotion(d.id,null).energized,false,'Unknown B cannot animate Vevor');
   }
   if(type==='Renogy'){
     context.state.ac_flow.vehicle_power_available=true;context.state.ac_flow.supplying_source='source-a';
     assert.equal(context.localFlowMotion(d.id,null).energized,true,'Vehicle charger is independent of ATS supply');
   }
   context.state.local_io.outputs[2].latch_high=true;record.latch_on=savedLatch;d.serial=savedSerial;
 }
 context.state=structuredClone(context.mock);
 console.log('PASS: Source B merge; active-only AC/charger motion; zero/unknown/reduced-motion suppression');
 assert.equal(context.liveFlowWatts('ac_charger'),0); // The public preview starts with the AC charger resting.
 context.state.power_balance.ac_charger_power_w=1347; // Exercise the same measured power path with a positive sample.
 assert.equal(context.liveFlowWatts('ac_charger'),1347,'AC Charger preview has simulated positive power for animation');
 context.PREVIEW=false;context.state.power_balance.ac_charger_power_w=null;
 assert.equal(context.liveFlowWatts('ac_charger'),null,'A charger enable alone must not animate live power');
 context.PREVIEW=true;context.state=structuredClone(context.mock);
 const savedRender=context.render,savedRefresh=context.loadOverviewState;
 context.render=()=>{};
 const sourceBefore=context.acFlowState().ats_source;
 await context.command('ats','source','source-a');
 assert.equal(element.textContent,'Switching to inverter');
 assert.equal(context.state.inverter_remote.target_on,true);
 assert.equal(context.state.inverter_remote.automatic,false);
 assert.equal(context.acFlowState().ats_source,'inverter','Preview alone simulates the confirmed source transition');
 await context.command('ats','source','source-b');
 assert.equal(element.textContent,'Switching to Line Power');
 assert.equal(context.state.inverter_remote.target_on,false);
 await context.command('ats','source','auto');
 assert.equal(context.state.inverter_remote.automatic,true);
 assert.ok(context.acTransferControlMarkup().includes('aria-label="Use inverter for Camper AC Loads')); // Identify the source rather than a load disconnect.
 assert.equal((context.acTransferControlMarkup().match(/data-command-operation="source"/g)||[]).length,1); // No duplicate source buttons.
 await context.command('inverter','power','on');
 assert.equal(context.state.inverter_remote.target_on,true);
 assert.equal(context.state.inverter_remote.automatic,false);
 assert.equal(context.state.inverter_remote.ac_present,true,'Preview alone simulates inverter AC feedback');
 await context.command('inverter','power','off');
 assert.equal(context.state.inverter_remote.target_on,false);
 await context.command('inverter','automatic',true);
 assert.equal(context.state.inverter_remote.automatic,true);
 assert.equal(context.controlCommandPending,false);
 const charger=context.settings.modular_devices.find(d=>d.type==='AC Charger');
 const chargerId=charger.id;charger.id='custom-ac-device';
 const mappedCharger=context.mapDevice(charger.id,'line_power',charger.name,null,''); // Map the custom registry id through the current equipment-family colour policy.
 assert.ok(mappedCharger.includes('--device-color:'+context.mapEquipmentColour(charger.id,'line_power',false)));
 let stroke; // Capture the solid conductor before its brighter moving tip.
 const canvas=new Proxy({},{get(obj,key){if(key==='stroke')return ()=>{if(!obj.dashed)stroke=obj.strokeStyle;};if(key==='setLineDash')return parts=>{obj.dashed=parts.length>0;};return ()=>{};}}); // Sample the same undashed wire as the real canvas.
 context.ribbon(canvas,{x:0,y:0},{x:100,y:100},100,2,charger.id);
 assert.equal(stroke,context.flowWireColour('dc',true));charger.id=chargerId;
 context.ribbon(canvas,{x:0,y:0},{x:100,y:100},100,2,'line_power',{domain:'ac'});
 assert.equal(stroke,context.flowWireColour('ac',true)); // Test the explicit AC domain.
 assert.ok(context.acFlowMapNode('','line_power','Line Power','Available',true,[]).includes('--device-color:'+stroke));
 context.PREVIEW=false;context.page='overview';
 let releaseOld,loads=0,posts=0;
 const stale=structuredClone(context.mock),fresh=structuredClone(context.mock);fresh.inverter_remote.target_on=true;
 context.loadOverviewState=()=>{loads++;return loads===1?new Promise(resolve=>releaseOld=()=>resolve(stale)):Promise.resolve(fresh)};
 context.fetchWithTimeout=async()=>{posts++;return {ok:true,json:async()=>({accepted:true,message:'accepted'})}};
 const background=context.refresh(),press=context.command('inverter','power','on');
 assert.equal(context.controlCommandPending,true);assert.equal(posts,1); // The write must start while the previous status request is unresolved.
 await context.command('inverter','power','on');assert.equal(posts,1,'No duplicate overlapping commands');
 releaseOld();await Promise.all([background,press]);
 assert.equal(posts,1);assert.equal(loads,2,'Command must obtain a newer snapshot after background refresh');
 assert.equal(context.state.inverter_remote.target_on,true);assert.equal(context.controlCommandPending,false);
 { // A lost reply must reconcile feedback without replaying the physical command.
   { // A transfer reply must not trigger another snapshot or replace either page.
     const before=context.state,fetchBefore=context.fetchWithTimeout,renderBefore=context.render; // Save the surrounding fixture.
     const ats={hardware:'Dual contactor',requested:'source-b',phase:'confirmed',effective:'source-b',position:'b',contact_a:false,contact_b:true,output_ac_valid:true,source_b_available:true,source_a_available:false,commissioned:true}; // Supply independent confirmation.
     context.state={...before,local_io:{},ats:{...ats,requested:'auto'}}; // Enter manual mode without assuming pickup.
     let writes=0,redraws=0;context.render=()=>{redraws++}; // Count whole-screen work.
     context.fetchWithTimeout=async(path,options)=>{assert.equal(path,'/api/v1/commands');assert.equal(options.method,'POST');writes++;return {ok:true,json:async()=>({accepted:true,ats})}}; // Return production-shaped feedback.
     const reads=loads;await context.command('ats','source','source-b'); // Exercise the actual transfer handler.
     assert.equal(writes,1);assert.equal(redraws,0);assert.equal(loads,reads);assert.equal(context.state.ats.requested,'source-b'); // No hidden status download.
     assert.equal(context.acSupplyLabel({ats_source:'line_power',generator_running:null}),'Line Power'); // Missing generator data never changes the source label.
     assert.ok(!context.stateLoadError);context.state=before;context.fetchWithTimeout=fetchBefore;context.render=renderBefore;context.followTransfer=false; // Restore the rest of the workflow.
   }
   const savedFetch=context.fetchWithTimeout,savedPage=context.page,savedSection=context.controlSection,savedRange=context.equipmentRange,savedTab=context.historyTab; // Preserve the shared UI fixture.
   const savedDrafts=context.settingsTabDrafts,savedFirst=context.window.solsticeFirstSnapshot; // Keep unsaved Settings edits and startup state independent.
   try{ // Exercise equipment and unrestricted legacy relay controls through their normal handlers.
     context.hasLiveDashboardState=true;context.refreshTask=null;context.page='controls';context.controlSection='relays';context.equipmentRange='30d';context.historyTab='battery'; // Hold the user's current selection.
     const drafts=new Map([['network','unsaved-owner-edit']]);context.settingsTabDrafts=drafts; // A readback cannot discard another tab's draft.
     for(const kind of ['equipment','relay'])for(const failure of ['TypeError','AbortError','SyntaxError']){ // Network, timeout and truncated-body failures are all ambiguous.
       let posts=0,reads=0,aborts=0,finishRead,readStarted;const reading=new Promise(resolve=>readStarted=resolve); // Inspect the actual pending interval.
       const current=structuredClone(fresh);current.local_io={assignments_valid:true,relay_view:'test-1',relay_timeout_ms:12000,spare_do:8,outputs:[{channel:8,mode:'off',reserved:false}]};context.state=current;context.stateLoadError='';context.window.crypto={getRandomValues:b=>b.fill(1)}; // Bind an actual role for temporary actions.
       const after=structuredClone(current);after.inverter_remote.target_on=true;after.local_io.outputs[0].mode='on'; // Emulate equipment acting before its reply is lost.
       context.window.solsticeFirstSnapshot={controller:{abort(){aborts++}}}; // This earlier snapshot must not establish a command's result.
       context.fetchWithTimeout=async(url,options)=>{assert.equal(url,'/api/v1/commands');assert.equal(options.method,'POST');if(JSON.parse(options.body).operation==='release')return {ok:true,json:async()=>({accepted:true})};posts++;const error=Object.assign(Error('reply interrupted'),{name:failure});if(failure==='SyntaxError')return {ok:true,json:async()=>{throw error}};throw error}; // Fail only the command response.
       context.loadOverviewState=()=>{reads++;assert.equal(context.window.solsticeFirstSnapshot,null);readStarted();return new Promise(resolve=>finishRead=resolve)}; // Hold one fresh read-only reconciliation.
       const act=()=>kind==='relay'?context.relayCommand(8,'on','spare-output'):context.command('inverter','power','on'); // Use the same action for the overlapping tap.
       const pending=act();await reading;assert.ok(context.controlCommandPending);await act();assert.equal(posts,1);assert.equal(reads,1); // A second click cannot resend while the result is being checked.
       finishRead(after);await pending;assert.equal(context.state,after);assert.equal(aborts,1);assert.ok(!context.controlCommandPending); // Feedback replaces the unknown outcome and releases the normal indicator.
       assert.equal(context.page,'controls');assert.equal(context.controlSection,'relays');assert.equal(context.equipmentRange,'30d');assert.equal(context.historyTab,'battery');assert.equal(context.settingsTabDrafts,drafts); // Keep all navigation and drafts.
     } // End interrupted reply cases.
     context.stateLoadError='';context.fetchWithTimeout=async()=>{throw Object.assign(Error('reply interrupted'),{name:'TypeError'})}; // A second read failure must remain a read failure.
     const retained=context.state;context.loadOverviewState=async()=>{throw Error('snapshot unavailable')};await context.command('inverter','power','on'); // No command retry can resolve missing feedback.
     assert.equal(context.state,retained);assert.match(context.stateLoadError,/snapshot unavailable/);assert.ok(!context.controlCommandPending); // Keep the last data marked unavailable and allow the usual poll to recover.
   }finally{context.fetchWithTimeout=savedFetch;context.loadOverviewState=savedRefresh;context.page=savedPage;context.controlSection=savedSection;context.equipmentRange=savedRange;context.historyTab=savedTab;context.settingsTabDrafts=savedDrafts;context.window.solsticeFirstSnapshot=savedFirst;context.stateLoadError=''} // Restore every fixture seam.
 } // End ambiguous command readback.
 context.PREVIEW=true;context.loadOverviewState=savedRefresh;context.render=savedRender;context.state=structuredClone(context.mock);
 console.log('PASS: shared AC icon/flow colours, preview inverter controls, serialized commands and post-command readback');
 assert.equal(context.disconnectedState().version,'');
 for(const text of ['Vevor65','Renogy60','Inverter',context.configuredDcLoad()?.name||'Camper DC Loads'])assert.ok(context.powerNodes().includes(text),text);
 assert.deepEqual(Array.from(context.configuredSolarDevices(),d=>d.name),['Smartsolar30','Tristar60','Prostar40']);
 const savedFlowState=structuredClone(context.state);
 context.state.controllers.forEach(c=>{c.fresh=false;c.health='offline';c.charge_power_w=900});
 context.state.ac_flow.vehicle_power_available=false;context.state.ac_flow.source_b_available=false;
 for(const d of context.configuredSolarDevices()){
   assert.ok(!context.powerNodes().includes('data-device="'+d.id+'"'),'Offline solar stays inspectable on Solar and leaves live flow');
   assert.equal(context.liveFlowWatts(d.id),null,'Offline solar ignores stale watts');
 }
 for(const id of ['ac_charger','renogy']){
   assert.ok(context.powerNodes().includes('data-device="'+id+'"'),'Inactive local charger remains visible');
   assert.equal(context.localFlowMotion(id,null).energized,false);
 }
 const nodes=context.powerNodes();context.state.controllers=savedFlowState.controllers;const liveNodes=context.powerNodes(); // Restore the live samples before comparing equipment order.
 assert.ok(liveNodes.indexOf('data-device="SmartSolar30"')<liveNodes.indexOf('data-device="TriStar60"'));
 assert.ok(liveNodes.indexOf('data-device="TriStar60"')<liveNodes.indexOf('data-device="ProStar40"'));
 assert.ok(nodes.indexOf('data-device="ac_charger"')<nodes.indexOf('data-device="renogy"'));
 for(const id of ['ProStar40','ac_charger','renogy']){
   const device=context.settings.modular_devices.find(d=>d.id===id);device.enabled=false;
   assert.ok(!context.powerNodes().includes('data-device="'+id+'"'),'Disabled charger leaves the diagram');
   device.enabled=true;
 }
 context.state=savedFlowState;
 const savedInverterMeter=context.state.inverter_load_meter;
 context.state.inverter_load_meter={enabled:false,fresh:false};
 context.state.local_devices=(context.state.local_devices||[]).filter(d=>d.id!=='inverter');
 context.state.ac_flow.source_a_available=false;
 context.state.inverter_remote.target_on=true;
 assert.ok(context.powerNodes().includes('data-device="inverter"'),'Configured inverter stays visible while off');
 assert.equal(context.localFlowMotion('inverter',context.liveFlowWatts('inverter')).energized,false,'Command alone cannot animate');
 context.state.ac_flow.source_a_available=true;
 assert.equal((context.powerNodes().match(/data-device="inverter"/g)||[]).length,1,'AC presence shows one inverter without a shunt');
 assert.equal(context.liveFlowWatts('inverter'),null,'AC present must not manufacture watts');
 context.state.inverter_load_meter={enabled:true,fresh:true,load_power_w:null};
 assert.equal(context.liveFlowWatts('inverter'),null,'Null watts are unavailable, not measured zero');
 assert.equal(context.localFlowMotion('inverter',context.liveFlowWatts('inverter')).energized,true);
 const savedDraw={q:context.q,ribbon:context.ribbon,ac:context.drawAcEnergy};
 const dcIcon={getBoundingClientRect:()=>rect(600,300,60,60)};
 const dcNode={dataset:{device:'inverter'},querySelector:()=>dcIcon};
 const dcStage={querySelector:()=>el(rect(350,180,40,40)),querySelectorAll:()=>[dcNode]};
 const dcBoard={getBoundingClientRect:()=>rect(0,0,800,600),querySelector:()=>dcStage};
 const dcCanvas={style:{},getContext:()=>lineCtx},dcCalls=[];
 context.q=selector=>selector==='#energyCanvas'?dcCanvas:dcBoard;
 context.ribbon=(...args)=>dcCalls.push(args);context.drawAcEnergy=()=>{};
 context.drawEnergy();
 assert.equal(dcCalls[0][5],'inverter');
 assert.equal(dcCalls[0][6].energized,true,'Full DC draw passes voltage-confirmed motion to the ribbon');
 context.state.ac_flow.source_a_available=false;context.drawEnergy();
 assert.equal(dcCalls[1][6].energized,false,'Off keeps the DC path but stops animation');
 context.state.ac_flow.source_a_available=true;
 context.q=savedDraw.q;context.ribbon=savedDraw.ribbon;context.drawAcEnergy=savedDraw.ac;
 context.state.inverter_load_meter={enabled:true,fresh:true,load_power_w:0};
 assert.equal(context.localFlowMotion('inverter',context.liveFlowWatts('inverter')).energized,false,'Measured zero stays static');
 context.state.inverter_load_meter={enabled:false,fresh:false};
 context.state.ac_flow.source_a_available=null;context.state.local_io.source_a_known=false;
 assert.ok(context.powerNodes().includes('data-device="inverter"'),'Unknown feedback does not remove configured inverter');
 assert.match(context.powerNodes(),/class="map-device" data-device="inverter"[^>]*>[\s\S]*?Status unknown/); // Keep the configured inverter visible with unknown feedback.
 assert.equal((context.powerNodes().match(/data-device="inverter"/g)||[]).length,1); // Render a single inspectable inverter.
 assert.equal(context.localFlowMotion('inverter',context.liveFlowWatts('inverter')).energized,false);
 const configuredInverter=context.settings.modular_devices.find(d=>d.type==='Inverter');
 configuredInverter.enabled=false;
 assert.ok(!context.powerNodes().includes('data-device="inverter"'),'Disabled inverter is not recreated');
 configuredInverter.enabled=true;
 context.state=structuredClone(context.mock);
 const expectedInputs=['Source A AC Present','Source B AC Present','Camper AC Output Present','ATS A Contact','ATS B Contact','Vehicle Power Available','Generator Feedback','Unassigned'];
 const expectedOutputs=['Inverter Remote','B→A Transfer Assist','AC Charger SSR Enable','Camper DC Loads','Cabinet Fan','Renogy Enable','Generator Start','Spare'];
 for(let i=1;i<=8;i++){
   assert.equal(context.localChannelRole('inputs',i)?.name||'Unassigned',expectedInputs[i-1]);
   assert.equal(context.localChannelRole('outputs',i).name,expectedOutputs[i-1]);
 }
 { // Exercise the dual transfer installation without inheriting any legacy role from Settings.
   const previous=context.state,oldSettings=context.settings; // Restore the legacy form after the dual checks.
   const live={assignments_valid:true,transfer_design:'Dual contactor',inverter_do:1,inverter_contactor_do:2,line_power_contactor_do:3,ats_transfer_assist_do:0,camper_dc_do:4,fan_do:5,renogy_do:6,generator_do:0,spare_do:0,ac_charger_do:8, // Current relay assignments.
     source_a_di:1,source_b_di:2,camper_ac_di:3,ats_position_a_di:4,ats_position_b_di:5,vehicle_power_di:6,generator_feedback_di:7,source_a_known:true,source_a_present:false,ats_position_a_known:true,ats_position_a:false, // Use measured booleans independently of pin levels.
     outputs:Array.from({length:8},(_,i)=>({channel:i+1,mode:'auto',pin_known:true,pin_high:i===3,latch_known:true,latch_high:i===3,reserved:[2,3,7,8].includes(i+1)})).reverse()}; // Confirm channel lookup works in either order.
   context.state={...previous,local_io:live,ats:{requested:'auto',phase:'locked',commissioned:false}}; // Start with a saved legacy map and a newer live map.
   const expected=['Inverter remote','Inverter contactor','Line Power contactor','Camper DC loads','Cabinet fan','Renogy enable','Unassigned','AC charger SSR']; // Check all eight board outputs.
   assert.deepEqual(expected.map((_,i)=>context.terminalOutputReading(i+1,live).name),expected); // A removed assignment must stay removed.
   assert.deepEqual(expected.map((_,i)=>context.inputCardPresentation(i+1,live,[]).name),['Inverter AC','Line Power','Camper AC output','Inverter contactor','Line Power contactor','Vehicle power','Generator running','Unassigned']); // Both contactor feedback signals have separate labels.
   assert.equal(context.inputCardPresentation(4,live,[]).label,'No closed signal'); // Absence of feedback does not prove physical separation.
   assert.equal(context.inputCardPresentation(5,live,[]).label,'Unavailable'); // Missing sensor data remains unknown.
   assert.equal(context.terminalOutputReading(4,live).label,'Output on'); // The board driver does not prove that a load operated.
   assert.equal(context.terminalOutputReading(4,{...live,outputs:[{channel:4,pin_known:true,pin_high:false,latch_known:true,latch_high:true}]}).tone,'fault'); // Retain a failed driver check.
   live.inputs=[{channel:1,debounced_known:true,debounced_high:true},{channel:2,debounced_known:true,debounced_high:false}]; // Model a quiet input and a powered input.
   assert.equal(context.inputCardPresentation(1,live,[]).signal,'No voltage'); // A high board signal is a quiet field terminal.
   assert.equal(context.inputCardPresentation(2,live,[]).signal,'Voltage present'); // An energized terminal reads low at the processor.
   assert.equal(context.inputCardPresentation(3,live,[]).signal,'Unavailable'); // Missing data cannot assert an unpowered circuit.
   assert.doesNotMatch(context.terminalDetails(2,live,[])+context.inputStateCards()+context.terminalOutputs(live),/\b(?:high|low|latch|polarity|pin|debounced)\b/i); // Keep board levels in diagnostics.
   assert.match(context.transferIoStatus(live),/Transfer unavailable.*Auto requested/); // Preserve the saved request while distinguishing unavailable feedback from an operator lock.
   const legacyPanel=context.acTransferControlMarkup(true); // Older firmware reports a lock without implementing Off.
   assert.match(legacyPanel,/data-transfer-recovery hidden>.*data-command-operation="reset_transfer" data-command-value="" disabled/); // Older hardware must not expose an actionable reset.
   const held=legacyPanel.split('<div class="transfer-recovery"')[0]; // Count only the visible selection controls.
   assert.equal((held.match(/data-command-target="ats"/g)||[]).length,3); // Do not advertise unsupported commands.
   assert.equal((held.match(/ disabled/g)||[]).length,3); // A selected request does not imply pickup permission.
   const heldState=context.state; // Restore the real installation shape after a healthy synthetic sequence.
   context.state={...heldState,ats:{hardware:'Dual contactor',requested:'off',off_supported:true,phase:'open',commissioned:true,position_a:false,position_b:false},ac_flow:{ats_output_ac_valid:false,ats_position:'neither',source_a_available:true,source_b_available:true}}; // No previous delivery, both inputs available.
   const idlePanel=context.acTransferControlMarkup(false),idleStatus=context.transferIoStatus(live),priorOta=context.state.ota; // Capture the operator view before reception.
   context.firmwareUpload.active=true;context.state.ota={update_active:true}; // Model both a local upload and a second client reading its status.
   assert.equal(context.acTransferControlMarkup(false),idlePanel); // Normal commands and Auto retain their exact availability.
   assert.equal(context.transferIoStatus(live),idleStatus); // An upload is not an electrical fault or loss of supply.
   assert.ok(html.includes(':is(.transfer-actions,.inverter-switches){display:grid!important;grid-template-columns:var(--output) var(--toggle)!important')); // Transfer must share both switch centers with the inverter.
   for(const token of ['--switch-height:31px','--switch-width:51px','--switch-thumb:25px','--switch-hit:44px'])assert.equal(html.split(token).length,2,'one Overview source for '+token); // Prevent local track dimensions.
   assert.ok(html.includes('class="sheet equipment-readings"')&&html.includes('data-device-page-back')); // A complete page keeps readings together and a clear way back.
    function transferSwitches(panel){ // Read the three shared source switches without depending on CSS pill markup.
      const switches=panel.match(/<button(?=[^>]*role="switch")(?=[^>]*class="[^"]*quick-power-switch)[^>]*>/g)||[]; // Restrict the match to native switch controls.
      assert.equal(switches.length,3,'dual transfer exposes two sources and Auto as switches'); // Keep the source order stable on both surfaces.
      const linePower=switches[0],automatic=switches[1],inverter=switches[2]; // The owner-facing order is Line Power, Inverter, Auto.
      assert.match(linePower,/data-transfer-source="source-b"/);assert.match(inverter,/data-transfer-source="source-a"/);assert.match(automatic,/data-transfer-auto/); // Each switch retains its stable semantic identity.
      for(const button of switches){ // Every switch must dispatch through the protected ATS source path.
        assert.match(button,/data-command-target="ats"/);assert.match(button,/data-command-operation="source"/);assert.match(button,/data-command-value="[^"]+"/); // Keep command routing explicit.
      } // End shared command attributes.
      return {linePower,inverter,automatic}; // Let each state assertion inspect the same three controls.
    } // End shared transfer switch reader.
    const dualSourceBase=structuredClone(context.state); // Hold the no-supply dual fixture while testing both feedback arrangements.
    for(const quick of [false,true]){ // Both dashboard surfaces use the same source switches.
      const panel=context.acTransferControlMarkup(quick),switches=transferSwitches(panel); // Read the rendered command attributes.
      assert.match(panel,/AC off/); // Confirmed readings stay independent of requested selection.
      assert.doesNotMatch(switches.linePower,/disabled/);assert.doesNotMatch(switches.inverter,/disabled/);assert.doesNotMatch(switches.automatic,/disabled/); // All three choices are available while the known transfer is open.
      assert.match(switches.linePower,/data-command-value="source-b"/);assert.match(switches.inverter,/data-command-value="source-a"/);assert.match(switches.automatic,/data-command-value="auto"/); // Manual choices request their source and Auto enters automatic ownership.
      for(const button of [switches.linePower,switches.inverter,switches.automatic])assert.match(button,/aria-checked="false"/); // No source is green without confirmed delivery.
    } // End both dashboard surfaces.
    for(const scenario of [{source:'source-a',position:'a',contact_a:true,contact_b:false,active:'inverter',other:'linePower'},{source:'source-b',position:'b',contact_a:false,contact_b:true,active:'linePower',other:'inverter'}]){ // Test Auto against each physically confirmed source.
      context.state={...dualSourceBase,ats:{...dualSourceBase.ats,requested:'auto',phase:'confirmed',contact_a:scenario.contact_a,contact_b:scenario.contact_b,position:scenario.position},ac_flow:{...dualSourceBase.ac_flow,source_a_available:true,source_b_available:true,ats_output_ac_valid:true,ats_position:scenario.position,supplying_source:scenario.source}}; // Supply one confirmed contact and output.
      const switches=transferSwitches(context.acTransferControlMarkup(true)); // Auto must use the same controls as the full card.
      const activeSwitch=scenario.source==='source-a'?switches.inverter:switches.linePower,otherSwitch=scenario.source==='source-a'?switches.linePower:switches.inverter; // Map the confirmed source to its shared switch.
      assert.match(switches.automatic,/aria-checked="true"/); // Automatic ownership is explicit.
      assert.match(activeSwitch,/disabled/);assert.match(otherSwitch,/disabled/); // Auto owns both manual source switches.
      assert.match(activeSwitch,/aria-checked="true"/); // The physically confirmed source is the only green manual switch.
      assert.match(otherSwitch,/aria-checked="false"/); // The other source never looks active.
    } // End both confirmed Auto arrangements.
    for(const scenario of [{source:'source-a',position:'a',contact_a:true,contact_b:false,active:'inverter',other:'linePower'},{source:'source-b',position:'b',contact_a:false,contact_b:true,active:'linePower',other:'inverter'}]){ // Manual behavior covers both confirmed source arrangements.
      context.state={...dualSourceBase,ats:{...dualSourceBase.ats,requested:scenario.source,phase:'confirmed',contact_a:scenario.contact_a,contact_b:scenario.contact_b,position:scenario.position},ac_flow:{...dualSourceBase.ac_flow,source_a_available:true,source_b_available:true,ats_output_ac_valid:true,ats_position:scenario.position,supplying_source:scenario.source}}; // Leave one source physically confirmed.
      for(const quick of [false,true]){ // Manual behavior is shared by Overview and Controls.
        const switches=transferSwitches(context.acTransferControlMarkup(quick)),activeSwitch=scenario.source==='source-a'?switches.inverter:switches.linePower,otherSwitch=scenario.source==='source-a'?switches.linePower:switches.inverter; // Read both surfaces after the same measured supply.
        assert.match(activeSwitch,/aria-checked="true"/);assert.match(activeSwitch,/data-command-value="off"/); // The active source toggles Off explicitly.
        const opposite=scenario.source==='source-a'?'source-b':'source-a';assert.match(otherSwitch,/aria-checked="false"/);assert.match(otherSwitch,new RegExp('data-command-value="'+opposite+'"')); // The opposite source requests only its own path.
        assert.match(switches.automatic,/aria-checked="false"/); // Auto remains off in manual ownership.
      } // End both dashboard surfaces.
    } // End both manual source arrangements.
    context.state={...dualSourceBase,ats:{...dualSourceBase.ats,requested:'off',phase:'open',contact_a:false,contact_b:false,position:'neither'},ac_flow:{...dualSourceBase.ac_flow,source_a_available:true,source_b_available:true,ats_output_ac_valid:false,ats_position:'neither',supplying_source:'off'}}; // Both contacts and the output are known released.
    const released=transferSwitches(context.acTransferControlMarkup(true)); // A known open transfer has no active source.
    assert.doesNotMatch(released.linePower,/aria-checked="true"/);assert.doesNotMatch(released.inverter,/aria-checked="true"/);assert.doesNotMatch(released.automatic,/aria-checked="true"/); // Do not paint a false green state.
    assert.match(released.linePower,/data-command-value="source-b"/);assert.match(released.inverter,/data-command-value="source-a"/); // Both manual sources remain available after release.
    context.state=dualSourceBase; // Restore the no-supply fixture before the pending and fault cases.
   assert.match(context.transferDetailReadings(),/Requested source.*Off.*No closed signal/); // Do not turn a quiet input into mechanical proof.
   context.firmwareUpload.active=false;context.state.ota=priorOta; // Finish the cancelled session with the same selection.
   const manualFixture=context.state.ats; // Keep all cases isolated from other tests.
   context.state.ats={...manualFixture,phase:'fault',fault:true,commissioned:false,requested:'source-a',reason:'Pickup not confirmed'}; // Older releases do not support operator recovery.
   assert.match(context.acTransferControlMarkup(true),/data-transfer-recovery hidden/); // Do not offer a control the installed release cannot accept.
   Object.assign(context.state.ats,{transfer_reset_id:'boot-00001000',transfer_reset_ready:false,transfer_reset_reason:'Checking release',last_missed_pickup:{source:'source-a',position_seen:false,output_seen:false}}); // Current telemetry still shows unsettled release.
   assert.match(context.transferDetailReadings(),/Last missed pickup.*Inverter.*Position seen during attempt.*No.*Camper AC seen during attempt.*No/); // Keep the last result independent of live output.
   for(const quick of [true,false]){ // Both views share the same first segment.
     context.state.ats.transfer_reset_ready=false; // Only a stop may be sent before release.
      const waitingPanel=context.acTransferControlMarkup(quick),waitingSwitches=transferSwitches(waitingPanel); // Read pending state from the shared switch controls.
      assert.match(waitingPanel,/Checking release.*data-command-operation="reset_transfer" data-command-value="" disabled/); // Explain missing release without exposing a usable reset command.
      assert.doesNotMatch(waitingSwitches.linePower,/aria-checked="true"/);assert.doesNotMatch(waitingSwitches.inverter,/aria-checked="true"/); // A pending fault never paints a false green source.
      const waitingCancel=waitingPanel.match(/<button[^>]*data-transfer-cancel[^>]*>/)?.[0];assert.ok(waitingCancel&&!waitingCancel.includes('hidden')&&!waitingCancel.includes('disabled'),'pending transfer keeps explicit Off cancellation'); // Stop remains available through the dedicated cancel action.
     context.state.ats.transfer_reset_ready=true; // Stable release of this specific pickup.
     const panel=context.acTransferControlMarkup(quick); // Firmware advertises the eligible fault.
      const faultSwitches=transferSwitches(panel); // The source switches remain neutral while the fault is unresolved.
      assert.doesNotMatch(faultSwitches.linePower,/aria-checked="true"/);assert.doesNotMatch(faultSwitches.inverter,/aria-checked="true"/); // A fault has no confirmed source.
      const faultCancel=panel.match(/<button[^>]*data-transfer-cancel[^>]*>/)?.[0];assert.ok(faultCancel&&!faultCancel.includes('hidden')&&!faultCancel.includes('disabled'),'fault keeps explicit Off cancellation'); // The dedicated reset never replaces the normal stop.
     assert.match(panel,/data-command-operation="reset_transfer" data-command-value="boot-00001000"[^>]*>Reset transfer</); // Bind the displayed acknowledgement to one trip.
      assert.match(faultSwitches.linePower,/disabled/);assert.match(faultSwitches.inverter,/disabled/); // A timer cannot retry either failed pickup.
      assert.match(faultSwitches.automatic,/disabled/); // Automatic ownership cannot hide the fault.
   } // Restore the ordinary source selector fixture.
   context.state.ats=manualFixture; // Keep the remaining checks independent.
   for(const [phase,left,right,output,source,next] of [['confirmed',true,false,true,'inverter','source-a'],['confirmed',false,true,true,'line_power','source-b'],['open',false,false,false,'neither','off'],['opening',false,false,false,'neither',null],['confirmed',null,true,true,'line_power',null],['confirmed',false,true,true,'inverter',null]]){ // Keep the actual source or refuse ambiguous feedback.
     context.state.ats={...manualFixture,requested:'auto',phase,contact_a:left,contact_b:right}; // Auto ownership is separate from source presence.
     const view=context.transferControlState({source_a_available:true,source_b_available:true,ats_output_ac_valid:output,ats_source:source}); // Simulate fresh AC indications.
     assert.equal(view.supplying,output&&phase==='confirmed'?next:null); // Automatic tint requires measured pickup, the right contact and actual AC.
     assert.equal(view.next,next);assert.equal(view.autoDisabled,next===null); // Never start a different source when switching to manual.
   } // End manual handoff checks.
   context.state.ats=manualFixture; // Restore the open state.
   const priorAts=context.mock.ats,priorRemote=JSON.stringify(context.mock.inverter_remote); // Watch for legacy inverter side effects.
   context.mock.ats={...context.state.ats};await context.dispatchCommand('ats','source','source-b'); // Only request Line Power in the isolated preview.
   assert.equal(context.mock.ats.requested,'source-b');assert.equal(context.mock.ats.phase,'open'); // A request cannot fake a completed transfer.
   assert.equal(JSON.stringify(context.mock.inverter_remote),priorRemote);context.mock.ats=priorAts; // No change to independent inverter ownership.
    context.state.ats={...manualFixture,phase:'fault',fault:true,requested:'source-a',reason:'Transfer fault'};const faultPanel=context.acTransferControlMarkup(true); // Keep the source controls independent from the new recovery button.
    const faultSwitches=transferSwitches(faultPanel),faultCancel=faultPanel.match(/<button[^>]*data-transfer-cancel[^>]*>/)?.[0]; // Read the fault through the shared switches and explicit cancel.
    assert.ok(faultCancel&&!faultCancel.includes('hidden')&&!faultCancel.includes('disabled'),'fault exposes an enabled Off cancellation'); // The operator must still be able to request Off.
    assert.doesNotMatch(faultSwitches.linePower,/aria-checked="true"/);assert.doesNotMatch(faultSwitches.inverter,/aria-checked="true"/); // Fault feedback cannot create a confirmed source.
    for(const button of [faultSwitches.linePower,faultSwitches.inverter,faultSwitches.automatic])assert.match(button,/disabled/); // Never accept a new selection during a fault.
   const originalFlow=context.state.ac_flow; // Exercise the same source-loss rule on the map and the control tiles.
   const originalAts=manualFixture; // Start the next case from the functioning manual controller, outside the fault case. // Keep the fault test independent from startup.
   context.state.ac_flow={...originalFlow,source_a_available:false,source_b_available:false}; // A cold start has no source and no delivered AC.
   context.state.ats={...originalAts,fault:false,requested:'source-a',inverter_starting:true}; // Use the same controller fields as fast Controls reads.
   for(const quick of [false,true]){ // Check both the Overview tile and the Controls card.
     const panel=context.acTransferControlMarkup(quick); // The request remains usable when no AC is present.
      const button=panel.match(/<button(?=[^>]*class="[^"]*quick-power-switch)(?=[^>]*data-transfer-source="source-a")[^>]*>/)?.[0]; // Only the requested source matters here.
     assert.ok(button&&!button.includes('disabled')); // AC availability must not gate startup.
     assert.match(panel,/Starting inverter · No AC source/); // A selected target is not proof of supply.
   } // Verify the shared status for the other states below.
   context.state.ats.inverter_starting=false;context.state.ats.inverter_start_timeout=true; // No confirmation from the AC input.
   assert.match(context.acTransferControlMarkup(true),/Inverter start timed out/); // Do not leave the spinner running.
   context.state.ats.inverter_start_timeout=false;context.state.ats.phase='qualifying'; // The inverter is now supplying its input.
   context.state.ac_flow={...originalFlow,ats_output_ac_valid:true,supplying_source:'source-b',ats_position:'b'}; // Keep line_power visible while warming up.
   context.state.ats.inverter_starting=true; // Retain a single status until the controller begins transfer.
   for(const quick of [true,false]){ // Apply the same wording on both controls.
     const panel=context.acTransferControlMarkup(quick); // Keep actual supply visible separately.
     assert.match(panel,/Starting inverter · Line Power/); // Never imply the load has already moved.
     assert.doesNotMatch(panel,/Checking inverter|\d+\s*s\b|countdown/i); // No visual timer.
   } // Return the fixtures to the no-AC colour checks.
   context.state.ats=originalAts;context.state.ac_flow=originalFlow; // Restore the initial sample.
   for(const [inverter,line_power,absent] of [[false,false,true],[false,true,false],[true,false,false],[true,true,false],[null,false,false],[false,null,false]]){ // Missing data is never a loss indication.
     context.state.ac_flow={...originalFlow,source_a_available:inverter,source_b_available:line_power}; // An open transfer alone is insufficient.
     const map=context.acPowerFlowExtension(),tile=context.acTransferControlMarkup(true); // Include the actual buttons used by the dashboard.
     assert.equal((map.match(/data-no-ac="true"/g)||[]).length,absent?2:0); // Transfer and load icons change together.
     assert.equal(tile.includes('transfer-selection no-ac'),absent);assert.equal(tile.includes('No AC source'),absent); // The tile provides the same cue and a text description.
   } // End source loss cases.
   context.state.ac_flow=originalFlow; // Resume normal feedback checking.
   const sample={local_io:{...live,source_b_known:true,source_b_present:true},ats:{...context.state.ats,requested:'source-b',fault:false,phase:'confirmed',position:'b',source_a_available:false,source_b_available:true,effective:'source-b',output_ac_valid:true}}; // A subsequent fast reading independently verifies line_power.
   context.refreshTransferReadbacks(sample); // No full dashboard request or form rebuild.
   assert.equal(context.acFlowState().ats_source,'line_power');assert.equal(context.transferIoLabels().status,'Supply confirmed'); // Both views show the new supply.
   context.refreshTransferReadbacks({...sample,ats:{...sample.ats,requested:'off',phase:'opening',effective:'unknown',output_ac_valid:null}}); // Remove stale proof as the supply releases.
   assert.equal(context.acFlowState().ats_source,'unknown');assert.equal(context.transferIoLabels().selection,'Off requested'); // A release request is not evidence that the contacts opened.
   assert.match(context.transferControlState(context.acFlowState()).status,/Opening.*Output unknown/); // Never report a stale output as Off.
   context.refreshTransferReadbacks({local_io:live});assert.equal(context.transferIoLabels().selection,'Off requested'); // Older firmware retains the last full selection until its next dashboard read.
   context.state=heldState; // Continue terminal coverage on the original fixture.
   const cards=context.outputCommandCards(); // Check the actual switch markup on an older controller.
   for(const n of [1,2,3,7,8])assert.ok(cards.includes('id="relay-output-'+n+'"')); // A managed channel also keeps its row.
   for(const n of [4,5,6])assert(cards.includes('data-relay-channel="'+n+'"')); // Ordinary outputs retain their original UI.
   context.settings={...oldSettings,...live}; // Display the saved dual form.
   const form=context.settingsView().split('data-settings-panel="io"')[1].split('</section>')[0]; // Check the Inputs and outputs panel itself.
   assert.match(form,/Inverter contactor[\s\S]*RO2[\s\S]*Line Power contactor[\s\S]*RO3/); // Both protected outputs are visible here.
   assert(!form.includes('ats_transfer_assist_do')); // Never display the legacy assist on this wiring.
   assert.match(form,/name="ac_charger_do"[^>]*>[\s\S]*?value="8" selected/); // Keep the assigned AC charger selection.
   context.settings=oldSettings;context.state=previous; // Restore the other installation before continuing.
 } // End current dual mapping checks.
 const controls=context.controlsView();
 assert.equal(context.validateIoAssignments(context.settings),'');
 assert.match(context.validateIoAssignments({...context.settings,camper_ac_di:2}),/Input 2 is assigned more than once/);
 assert.equal(context.acFlowState().ats_position,'unknown');
 assert.equal(context.acFlowState().ats_source,'line_power');
 context.state.ac_flow.supplying_source='source-b';context.state.ats.confirmed='source-b';
 assert.equal(context.acFlowState().ats_source,'line_power','Decode the actual firmware source name');
 assert.ok(context.acTransferControlMarkup().includes('Line Power'));
 assert.ok(context.acTransferControlMarkup().includes('charger-charge-row charging'));
 assert.ok(!context.acTransferControlMarkup().includes('Camper AC on'));
 context.state.inverter_remote.automatic=true;
 const autoControls=context.acTransferControlMarkup();
 assert.equal((autoControls.match(/aria-pressed="true"/g)||[]).length,0,'Automatic ownership is shown once in the inverter group');
 assert.match(autoControls,/aria-checked="false"[^>]*data-command-value="source-a"/); // Auto with line power still reflects line power.
 assert.doesNotMatch(autoControls,/data-command-operation="automatic"/);
 context.state.ac_flow.supplying_source='source-a';context.state.ats.confirmed='source-a';
 assert.equal(context.acFlowState().ats_source,'inverter','Decode the actual firmware source name');
 assert.match(context.acTransferControlMarkup(),/aria-checked="true"[^>]*data-command-value="source-b"/); // Auto with inverter power still reflects inverter power.
 context.state.inverter_remote.automatic=false;
 const manualControls=context.acTransferControlMarkup();
 assert.match(manualControls,/aria-checked="true"[^>]*data-command-value="source-b"/); // Source feedback is independent of ownership.
 const priorB=context.state.ac_flow.source_b_available;context.state.ac_flow.source_b_available=false; // Simulate the other supply disappearing.
 assert.match(context.acTransferControlMarkup(),/data-command-value="source-b"[^>]*disabled/); // Never transfer to a dead source.
 context.state.ac_flow.source_b_available=priorB; // Restore the ordinary preview.
 assert.doesNotMatch(manualControls,/data-command-operation="automatic"/);
 context.state.inverter_remote.automatic=true;
 context.state.ac_flow.supplying_source='off';context.state.ats.confirmed='off';
 assert.equal(context.acFlowState().ats_source,'unknown');
 assert.equal(context.acFlowState().ats_output_ac_valid,true);
 assert.match(context.acTransferControlMarkup(),/data-unknown="true"[^>]*disabled/); // Energized with unknown source cannot be inferred.
 context.state.ac_flow.ats_output_ac_valid=false;assert.equal(context.acFlowState().ats_source,'neither');
 assert.equal((context.acTransferControlMarkup().match(/aria-pressed="true"/g)||[]).length,0,'Unknown or dead output does not indicate a supplying source');
 context.state=structuredClone(context.mock);
 assert.equal(context.inputRoleState(context.localChannelRole('inputs',3),context.state.local_io,[]).active,true);
 assert.ok(context.equipmentPolicyFields('transfer',context.settings).includes('name="ats_output_feedback"'));
 assert.ok(context.settingsView().includes('name="camper_ac_di"'));
 context.controlSection='relays';const relaySection=context.controlsView();context.controlSection='equipment'; // Exercise the actual relay segment.
 for(let i=1;i<=8;i++)assert.ok(relaySection.includes('id="relay-output-'+i+'"')); // Each switch stays in Controls while names live in Settings.
 assert.equal((relaySection.match(/aria-label="RO[1-8] [^"]*"/g)||[]).length,16); // Each relay has its own named Output and Auto switches.
 for(const render of ['batteryView','controlsView','historyView','settingsView'])assert.ok(context[render]().length>100,render);
  function inverterSwitches(markup){ // Read the shared Manual power and Auto switches from either surface.
    const switches=markup.match(/<button(?=[^>]*role="switch")(?=[^>]*class="[^"]*quick-power-switch)[^>]*>/g)||[]; // Restrict the match to the native switches.
    assert.equal(switches.length,2,'inverter detail exposes shared power and Auto switches'); // Keep both controls present in the detailed card.
    const manual=switches[0],automatic=switches[1]; // The shared order is Manual power followed by Auto.
    assert.match(manual,/data-command-target="inverter"/);assert.match(manual,/data-command-operation="power"/); // Manual power dispatches through the inverter target.
    assert.match(automatic,/data-command-target="inverter"/);assert.match(automatic,/data-command-operation="automatic"/); // Auto uses the same command path on both surfaces.
    return {manual,automatic}; // Let state assertions inspect the same button attributes.
  } // End shared inverter switch reader.
  const acSwitches=inverterSwitches(context.inverterPowerControlMarkup());assert.match(acSwitches.automatic,/data-command-operation="automatic"/); // The detailed card uses the shared switch component.
 const beforeIndicators=structuredClone(context.state); // Restore live-style samples after testing controls.
 assert.equal(typeof context.cabinetFanControl,'undefined'); // The fan has no manual mode or pending timer.
 for(const on of [false,true]){
   Object.assign(context.state.inverter_remote,{automatic:true,target_on:!on,feedback_fresh:true,ac_present:on});
   const inverter=context.inverterPowerControlMarkup(); // Keep the detailed controls independent of the compact layout.
   const compactPower=context.inverterPowerControlMarkup(true); // Compare the power request with opposite AC feedback.
    const detailedSwitches=inverterSwitches(inverter),compactSwitches=inverterSwitches(compactPower); // Both equipment surfaces must expose the same controls.
    assert.equal(detailedSwitches.manual,compactSwitches.manual);assert.equal(detailedSwitches.automatic,compactSwitches.automatic); // Keep detailed and Quick command semantics identical.
     assert.match(compactSwitches.manual,new RegExp('data-command-value="'+(on?'on':'off')+'"'));assert.match(compactSwitches.manual,new RegExp('aria-checked="'+String(!on)+'"')); // Manual power remains based on target_on.
    assert.match(compactSwitches.manual,/disabled/); // Automatic ownership disables manual power.
    assert.match(compactSwitches.automatic,/aria-checked="true"/);assert.match(compactSwitches.automatic,/data-command-value="false"/); // Auto is the selected owner.
   assert.ok(compactPower.includes('>'+(on?'AC on':'AC off')+'</span>')); // Keep the real output visible.
   assert.ok(inverter.includes('charger-charge-row '+(on?'charging':'stopped')));
   assert.ok(inverter.includes('>'+(on?'AC on':'AC off')+'</span>'));
   Object.assign(context.state.local_io,{camper_dc_mode:'auto'});
   Object.assign(context.state.ac_flow,{camper_dc_master_known:true,camper_dc_master_enabled:on});
   const loads=context.camperDcLoadsControl();
   assert.match(loads,new RegExp('aria-checked="'+String(on)+'"[^>]*data-command-value="'+(on?'off':'on')+'"[^>]*disabled')); // Only a confirmed output renders on. Auto owns it.
   assert.match(loads,/aria-checked="true"[^>]*data-command-operation="automatic" data-command-value="false"/); // Auto can return to manual.
   assert.equal((loads.match(/role="switch"/g)||[]).length,2); // One switch per persistent setting.
   assert.ok(loads.includes('charger-charge-row '+(on?'charging':'stopped')));
   assert.ok(loads.includes(on?'Output on':'Output off')); // Output feedback cannot certify power at the loads.
   const gen=context.generatorControlButtons({running_known:true,running:on,command_on:!on,automatic_enabled:true},true);
   assert.match(gen,new RegExp('data-generator="'+(on?'start':'stop')+'"[^>]*aria-pressed="false"'));
   assert.equal((gen.match(/aria-checked="true"/g)||[]).length,1);
 }
  for(const targetOn of [false,true]){ // Manual mode keeps the target switch enabled in both requested states.
    Object.assign(context.state.inverter_remote,{automatic:false,target_on:targetOn,feedback_fresh:true,ac_present:targetOn}); // Separate requested power from the observed output.
    const manualInverter=inverterSwitches(context.inverterPowerControlMarkup()); // Read the detailed equipment card.
     assert.match(manualInverter.manual,new RegExp('data-command-value="'+(targetOn?'off':'on')+'"'));assert.match(manualInverter.manual,new RegExp('aria-checked="'+String(targetOn)+'"')); // The manual switch toggles the saved target.
    assert.doesNotMatch(manualInverter.manual,/disabled/);assert.match(manualInverter.automatic,/aria-checked="false"/); // Auto off enables manual power.
  } // End manual inverter target states.
  context.state.inverter_remote.feedback_fresh=false; // Expire the physical feedback while retaining the requested target.
  const staleInverter=inverterSwitches(context.inverterPowerControlMarkup()); // Stale feedback still uses the shared controls.
  assert.match(staleInverter.manual,/aria-checked="true"/);assert.match(staleInverter.automatic,/aria-checked="false"/); // Requested manual state remains explicit without a false Auto selection.
  assert.ok(context.inverterPowerControlMarkup().includes('charger-charge-row unavailable')); // Stale AC feedback is visibly unavailable.
 context.state.ac_flow.camper_dc_master_known=false;
 context.state.local_io.outputs=[];
 assert.equal((context.camperDcLoadsControl().match(/aria-checked="true"/g)||[]).length,1);
 assert.ok(context.camperDcLoadsControl().includes('charger-charge-row unavailable'));
 context.state.local_io.camper_dc_mode="manual-off";context.settings.camper_dc_active_high=false;
 context.state.local_io.outputs=[{channel:Number(context.settings.camper_dc_do),latch_known:true,latch_high:true}];
 assert.match(context.camperDcLoadsControl(),/aria-checked="false"[^>]*data-command-operation="mode" data-command-value="on"/);
 context.settings.camper_dc_active_high=true;
 assert.equal((context.generatorControlButtons({running_known:false,command_on:true,automatic_enabled:true},true).match(/aria-checked="true"/g)||[]).length,1);
 context.state=beforeIndicators;
 context.settings.mode='active';context.mock.solar_automation.mode='active'; // Exercise entry into Storage, not a repeated save.
 const renderBeforeStorage=context.render;context.render=()=>{};context.PREVIEW=true;
 await context.command('camper_dc_loads','mode','on');
 await context.command('inverter','power','on');
 await context.saveBatteryMode({currentTarget:{value:'storage',disabled:false}});
 assert.equal(context.state.local_io.camper_dc_mode,'auto');
 assert.equal(context.state.ac_flow.camper_dc_master_enabled,false);
 assert.equal(context.state.inverter_remote.automatic,true);
 assert.equal(context.state.inverter_remote.ac_present,false);
 assert.equal(context.state.ac_flow.supplying_source,'b');
 for(const on of [false,true]){
   await context.command('inverter','power',on?'on':'off');
   await context.command('camper_dc_loads','mode',on?'on':'off');
   await context.command('generator',on?'start':'stop');
   const before=[context.state.inverter_remote.ac_present,context.state.ac_flow.camper_dc_master_enabled,context.state.generator.running];
   await context.command('inverter','automatic',false);
   await context.command('camper_dc_loads','automatic',false);
   await context.command('generator','automatic',false);
   assert.deepEqual([context.state.inverter_remote.ac_present,context.state.ac_flow.camper_dc_master_enabled,context.state.generator.running],before,'Auto-off is not an output command');
   assert.equal(context.state.local_io.camper_dc_mode,'manual');
   assert.equal(context.state.inverter_remote.automatic,false);
   assert.equal(context.state.generator.automatic_enabled,false);
    assert.match(inverterSwitches(context.inverterPowerControlMarkup()).automatic,/(?=[^>]*data-command-value="true")(?=[^>]*aria-checked="false")/); // Inverter Auto-off remains a shared switch.
    assert.match(context.camperDcLoadsControl(),/aria-checked="false"[^>]*data-command-operation="automatic" data-command-value="true"/); // Preserve the existing DC control fixture.
 }
 await context.command('inverter','automatic',true);
 await context.command('camper_dc_loads','automatic',true);
 await context.command('generator','automatic',true);
 context.render=renderBeforeStorage;
 assert.ok(!context.settingsView().includes('Recovery lockout'));
 console.log('PASS: final I/O map, all eight raw output groups/names, shared inverter controls and major page renderers');
 assert.ok(html.includes('select option,select optgroup{background-color:#191d21;color:#f5f7fa}'));
 const choiceCount=(context.historyView().match(/<option /g)||[]).length;
 assert.ok(choiceCount>10,'History keeps its populated selectors');
 const inputDots=Array.from({length:8},(_,i)=>({dataset:{inputChannel:String(i+1)},querySelector(key){return key==='[data-input-signal]'?this.signal:this.dot},signal:{},dot:{className:'',setAttribute(k,v){this[k]=v}}}));
 context.document.querySelectorAll=selector=>selector==='[data-input-channel]'?inputDots:[];
 context.state.local_io.source_a_known=true;context.state.local_io.source_a_present=true;
 context.refreshInputReadbacks();assert.equal(inputDots[0].dot.textContent,'Active');
 context.state.local_io.source_a_present=false;
 context.refreshInputReadbacks();assert.equal(inputDots[0].dot.textContent,'Inactive');
 context.state.local_io.source_a_known=false;
 context.refreshInputReadbacks();assert.equal(inputDots[0].dot.textContent,'Unavailable');
 context.page='controls';context.PREVIEW=false;let requests=0;
 context.lastDashboardReadAt=Date.now();context.state.version='v3.4.1';context.readControlSamples=async()=>{requests++;return {local_io:context.state.local_io,local_devices:context.state.local_devices||[]}}; // Only local readings travel on the fast control path.
 const inputTestRender=context.render;context.render=()=>{throw new Error('Fast input refresh must not rebuild the form')}; // Fail a full repaint during the input-only poll.
 await context.refreshControlsInputs();assert.equal(requests,1);
 context.refreshInFlight=true;await context.refreshControlsInputs();assert.equal(requests,1);context.refreshInFlight=false;
 context.page='history';await context.refreshControlsInputs();assert.equal(requests,1);context.render=inputTestRender; // Normal navigation must render full device pages.
 console.log('PASS: readable native menu row styles; fast input updates preserve forms and serialize requests');
 await checkNetworkSettings();
 // Execute the production timeout helper with a server that delivers headers
 // promptly but never completes its response body.
 const begin=js.indexOf('async function fetchWithTimeout');
 const end=js.indexOf('\n}',begin)+2;
 const request={AbortController,setTimeout,clearTimeout,window:{AbortController,setTimeout,clearTimeout},
  fetch:async(url,options)=>({ok:true,status:200,headers:new Map(),text:()=>new Promise((resolve,reject)=>options.signal.addEventListener('abort',()=>reject(new Error('body aborted')),{once:true}))})};
 vm.createContext(request);vm.runInContext(js.slice(begin,end),request);
 await assert.rejects(request.fetchWithTimeout('/stalled-body',{},15),/body aborted/);
 request.fetch=async()=>({ok:true,status:200,headers:new Map(),text:async()=>'{"ok":true}'});
 const response=await request.fetchWithTimeout('/valid',{},100);
 assert.equal((await response.json()).ok,true);assert.equal(await response.text(),'{"ok":true}');
 console.log('PASS: stalled response bodies abort; completed JSON responses remain readable');
})().catch(e=>{console.error(e);process.exitCode=1});

// Change recorders while the browser is decoding an earlier graph page.
(async()=>{
 const source=js,start=source.indexOf('async function graphPage('),end=source.indexOf('\nasync function graphSeries(',start); // Isolate the production network and cache boundary.
 let identity='recording-A',resolveDecode,remembered=0,writes=0;const page={...context,URLSearchParams,performance:{now(){return 100}},graphTiming:{requests:0,bytes:0,readMs:0,workerMs:0},historyDisplayIdentity:()=>identity}; // Keep the recording identity mutable during decode.
 page.fetchWithTimeout=async()=>({ok:true,headers:{get(name){return name==='X-History-Sources'?'1':name==='X-History-Checksum'?'0':'0'},has(name){return name==='X-History-Checksum'}},arrayBuffer:async()=>new ArrayBuffer(0)}); // Return one checked empty wire page.
 page.graphTask=()=>new Promise(resolve=>{resolveDecode=resolve});page.rememberGraphBlock=()=>{remembered++};page.graphDatabase=async()=>({});page.graphStoreBlocks=()=>{writes++}; // Hold the decoder before publication.
 vm.createContext(page);vm.runInContext(source.slice(start,end),page);const pending=page.graphPage([[1,100,200,7]],[{device:'jbd',metric:'voltage',unit:'V'}],86400);await new Promise(resolve=>setImmediate(resolve));assert.equal(typeof resolveDecode,'function');identity='recording-B';resolveDecode([[[]]]); // Simulate a replacement recording before the old response decodes.
 await assert.rejects(pending,error=>error.status===409);assert.equal(remembered,0);assert.equal(writes,0); // Interrupted data cannot enter memory or IndexedDB.
 console.log('PASS: interrupted prepared graph pages cannot populate the replacement recording cache');
})().catch(e=>{console.error(e);process.exitCode=1});
// Exercise a full month of battery measurements and actual gaps without reconstructing readings.
(async()=>{
 const graph={...context,AbortController,structuredClone};vm.createContext(graph);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),graph); // Load the production graph reader and renderer without a browser or controller.
 graph.PREVIEW=false;graph.state={history_cache_id:'card',storage:{interval_s:60}};graph.historyDisplayIdentity=()=> 'card';graph.graphTask=input=>Promise.resolve(graph.runGraphTask(input)); // Keep the real worker reducer on its fallback path.
 const start=1700000000,end=start+30*86400,options=Array.from({length:13},(_,i)=>({id:'battery-'+i,device:'jbd',metric:'trace_'+i,label:'Trace '+i,unit:'V'})); // Model every Battery trace in a 30-day selection.
 graph.graphCatalog={identity:'card',complete:true,sources:[[1,start,end,7]]};graph.preparedManifest=async()=>graph.graphCatalog; // Supply one verified retained month.
 const batches=[];const record=(option,step)=>({device:option.device,metric:option.metric,unit:option.unit,firstEpoch:start+step,lastEpoch:start+step,firstValue:12,min:12,max:12,lastValue:12,sum:12,count:1,flags:0}); // One measured block per trace.
 graph.graphSeries=async(sources,plain,step)=>{batches.push([step,plain.length]);return plain.map(option=>[record(option,step)])}; // Observe only the bounded production batches.
 const result=await graph.readPreparedGraphs(start,end,options,new AbortController().signal,()=>{},false,false); // Exercise the actual month scheduler.
 assert.deepEqual(batches,[[86400,8],[86400,5],[3600,8],[3600,5]]);assert.equal(new Set(result.map(p=>p.metric)).size,13); // Every measurement receives both tiers without exceeding its batch budget.
 const one=graph.graphModel([options[0]],{[options[0].id]:[{epoch:start+123,value:13.2,unit:'V',quality:'measured'}]},null,{},0,[start,start+3600]);one.series[0].visible=one.series[0].validPoints;const isolated=graph.obsChartRuns(one.series[0],one,0,false,60);assert.equal(isolated.runs.length,1);assert.equal(isolated.runs[0].length,1); // A one-point analog trace remains visible.
 const sparse=graph.graphModel([options[0]],{[options[0].id]:[{epoch:start+100,value:13.2,unit:'V',quality:'measured'},{epoch:start+1900,value:13.4,unit:'V',quality:'measured'}]},null,{},0,[start,start+3600]);sparse.series[0].visible=sparse.series[0].validPoints;const gaps=graph.obsChartRuns(sparse.series[0],sparse,0,false,60);assert.equal(gaps.sampled,true);assert.equal(gaps.runs.length,2); // Sparse analog groups remain separate so the renderer can dash only their missing interval.
 console.log('PASS: 13-trace month stays within per-measurement batches; one-point and sparse analog traces remain drawable');
})().catch(e=>{console.error(e);process.exitCode=1});

function checkIdleSolarFlow(){
 const wasReduced=context.motionReduced.matches;
 context.motionReduced.matches=false;
 const from={x:0,y:0},to={x:100,y:60};
 let particles=0;
 const canvas=new Proxy({}, {get(_,key){return key==='arc'?()=>{particles++}:()=>{};}});
 for(const id of ['ProStar40','TriStar60','SmartSolar30']){
  const controller=context.state.controllers.find(c=>c.id===id);
  const original={...controller};
  Object.assign(controller,{fresh:true,health:'online',stage:'Off',charge_power_w:0.2583});
  assert.ok(context.powerFlowSolarControllers().some(c=>c.id===id),id+' stays visible in the Off stage');
  assert.equal(context.devicePower(controller),0.2583,id+' retains the reported value');
  const draw=()=>{particles=0;context.ribbon(canvas,from,to,context.liveFlowWatts(id),2,id);return particles;};
  assert.equal(draw(),0,id+' Off stage stays static');
  for(const stage of ['Disconnected','Night','Checking sunlight']){
   Object.assign(controller,{stage,charge_power_w:0.5552,charge_current_a:0.0405,pv_voltage_v:0.1711,charging_enabled:null}); // Replay the owner's v4.1.8 ProStar reading.
   assert.equal(draw(),0,id+' '+stage+' stays static'); // Do not move the solar line on a non-producing stage.
   assert.equal(context.devicePower(controller),0.5552); // Preserve the original input in the replay.
  }
  if(id==='ProStar40'){ // Replay the live flicker and both sides of the boundary.
    controller.stage='Bulk'; // A producing stage can still report a few hundredths of a watt.
    for(const w of [0.0206,0,0.0124,0.0801,0.0999]){ // Include measured samples and a near-boundary reading.
      controller.charge_power_w=w; // Use the original numerical reading.
      assert.equal(context.liveFlowWatts(id),0);assert.equal(draw(),0); // No moving particles below 0.1 W.
      assert.equal(context.flowWattsText(context.solarDisplayWatts(controller)),'0 W'); // Do not alternate long and short labels.
      assert.equal(controller.charge_power_w,w); // Preserve the original record.
    } // End low output replay.
    controller.charge_power_w=0.1;assert.equal(context.liveFlowWatts(id),0.1); // Keep the exact cutoff visible.
    controller.charge_power_w=0.5244; // Restore real low Float delivery for the original check.
  } // Other solar chargers retain their existing readings.
  controller.stage='Float'; // Check a genuine producing stage.
  assert.ok(draw()>0,id+' active sub-watt power animates');
  controller.charge_power_w=0;
  assert.equal(draw(),0,id+' measured zero stays static');
  Object.assign(controller,{fresh:false,charge_power_w:120});
  assert.equal(draw(),0,id+' stale readings stay static');
  Object.assign(controller,original);
 }
 context.motionReduced.matches=wasReduced;
 console.log('PASS: idle solar paths stay static and fresh active paths animate');
}

async function checkNetworkSettings(){
 context.page='settings';
 context.settingsSection='network';
 context.state={wifi:{online:true,ip:'192.0.2.2'},ethernet:{online:true,link:true,ip:'192.0.2.10'},hotspot:{online:false,forwarding:false},
  controllers:[{id:'wired-tristar',enabled:true,fresh:true,charge_power_w:0},{id:'wired-prostar',enabled:true,fresh:false}]};
 const oldDevices=context.settings.modular_devices;
 context.settings.modular_devices=[
  {id:'wired-tristar',name:'Roof TriStar',type:'TriStar60',connection:'Ethernet',address:'192.0.2.60'},
  {id:'wired-prostar',name:'Portable ProStar',type:'ProStar40',connection:'Ethernet',address:'192.0.2.61:1502'},
  {id:'usb-charger',name:'USB charger',type:'ProStar40',connection:'USB',address:'Test cable'},
  {id:'disabled-ethernet',type:'TriStar60',name:'Disabled Ethernet',connection:'Ethernet',enabled:false}
 ];
 let network=context.settingsView();
 assert.match(network,/<h4>Ethernet devices<\/h4>/);
 assert.match(network,/Roof TriStar.*192\.0\.2\.60.*data-wired-device-status="wired-tristar">Connected/);
 assert.match(network,/Portable ProStar.*192\.0\.2\.61:1502.*data-wired-device-status="wired-prostar">Offline/);
 assert.doesNotMatch(network,/data-wired-device-status="(usb-charger|disabled-ethernet)"/);
 context.state.controllers[1].telemetry_source='unavailable; UMC-1 USB response required';
 const previousBindDynamic=context.bindDynamic;
 context.bindDynamic=()=>{};
 context.detail('wired-prostar');element.innerHTML=context.devicePageMarkup(); // Inspect the routed status and connection fields.
 context.bindDynamic=previousBindDynamic;
 assert.match(element.innerHTML,/Ethernet \(EMC-1\)/);
 assert.match(element.innerHTML,/>Offline</);
 assert.match(element.innerHTML,/<option value="Ethernet" selected>Ethernet \(EMC-1\)/);assert.doesNotMatch(element.innerHTML.replace(/<select[^>]*name="setup_transport"[\s\S]*?<\/select>/g,''),/UMC-1/); // USB is selectable, never reported as the active Ethernet path.
 const statusRow={dataset:{wiredDeviceStatus:'wired-prostar'},textContent:'Offline'};
 const priorQueryAll=context.document.querySelectorAll;
 context.document.querySelectorAll=selector=>selector==='[data-wired-device-status]'?[statusRow]:[];
 context.state.controllers[1].fresh=true;
 context.updateNetworkStatus();
 assert.equal(statusRow.textContent,'Connected');
 context.state.ethernet.online=false;
 context.updateNetworkStatus();
 assert.equal(statusRow.textContent,'Offline');
 context.state.ethernet.online=true;
 context.document.querySelectorAll=priorQueryAll;
 assert.equal(context.validateHardwareRecord('ProStar40','Ethernet','192.0.2.61:1502','','','',false,false),'');
 for(const invalid of ['192.0.2.256','192.0.2.61:0','192.0.2.61:65536','192.0.2.61:abc','192.0.2.61:502:1'])
  assert.match(context.validateHardwareRecord('ProStar40','Ethernet',invalid,'','','',false,false),/EMC-1 IPv4/);
 assert.equal(context.validateHardwareRecord('ProStar40','USB','Test cable','','','',false,false),'');
 assert.ok(context.validateHardwareRecord('SunSaverMPPT','Ethernet','192.0.2.61','','','',false,false));
 context.settings.modular_devices=oldDevices;
 assert.match(network, /data-settings-panel="network"\s*>/);
 assert.match(network, /id="settingsForm"[^>]* hidden/);
 for(const name of ['networkEthernet','networkWifi','networkHotspot'])assert.match(network,new RegExp('<form id="'+name+'"'));
 assert.ok(network.indexOf('id="networkWifiDetails"')>=0 && network.indexOf('name="hotspot_mode"')>network.indexOf('id="networkWifiDetails"'));
 assert.match(network,/Join another Wi-Fi network/);
 assert.match(network,/<h4[^>]*>Ethernet<\/h4>/);
 assert.match(network,/network-mode-fields" hidden/);
 context.PREVIEW=true;context.previewNetworkSettings.hotspot_settings={enabled:true,ssid:'Solstice',channel:11,password_set:true};
 const hotspotView=context.settingsView();
 assert.match(hotspotView,/value="hotspot" selected/);
 const channels=hotspotView.match(/<select id="hotspot_channel"[^>]*>([\s\S]*?)<\/select>/)[1];
 assert.deepEqual(Array.from(channels.matchAll(/value="(\d+)"/g),m=>Number(m[1])),Array.from({length:12},(_,i)=>i));
 assert.match(channels,/>Auto<\/option>/);assert.match(channels,/value="11" selected>11/);
 assert.doesNotMatch(hotspotView,/network-mode-fields" hidden/);
 assert.doesNotMatch(hotspotView,/id="networkWifiDetails" open/);
 context.previewNetworkSettings.hotspot_settings={enabled:false,ssid:'',password_set:false};
 assert.match(network,/Connected \u00b7 192\.0\.2\.10/);
 assert.equal(context.networkStatusValues().sharing,'Off');
 context.state.hotspot={online:true,forwarding:false,ip:'192.168.4.1'};
 assert.equal(context.networkStatusValues().sharing,'Waiting for wired internet');
 context.state.hotspot.forwarding=true;
 assert.equal(context.networkStatusValues().sharing,'Sharing modem internet');
 context.state.wifi={online:false,paused:true};
 assert.equal(context.networkStatusValues().wifi,'Paused while hotspot is on');
 assert.match(hotspotView,/Saved for when you switch to joining a network/);
 context.state.wifi={online:true,paused:false,ip:'192.0.2.2'};
 assert.match(context.networkStatusValues().wifi,/Connected/);
 context.stateLoadError='Offline';
 assert.equal(context.networkStatusValues().hotspot,'Unavailable');
 context.stateLoadError='';
 const networkForm=fields=>{const elements=Object.entries(fields).map(([id,value])=>({id,name:id,dataset:{},type:typeof value==='boolean'?'checkbox':id.endsWith('password')?'password':'text',value,checked:value===true}));for(const field of elements)elements[field.id]=field;return {elements};}; // Expose the iterable, named fields provided by a browser form.
 const hotspotFields={hidden:false},manualFields={hidden:true},wifiDetails={open:false};
 const savedPicker=context.q;
 const modeForm=networkForm({hotspot_mode:'station',hotspot_channel:'0'});
 const ethernetForm=networkForm({ethernet_mode:'dhcp',ethernet_ip:'192.0.2.10',ethernet_subnet:'255.255.255.0',ethernet_gateway:'',ethernet_dns:''});
 modeForm.querySelector=()=>hotspotFields;
 ethernetForm.querySelector=()=>manualFields;
 context.q=selector=>({'#networkHotspot':modeForm,'#networkEthernet':ethernetForm,'#networkWifiDetails':wifiDetails})[selector];
 context.bindNetworkSettings();
 modeForm.elements.hotspot_mode.onchange();
 assert.equal(hotspotFields.hidden,true);
 assert.match(network,/<section[^>]*id="networkWifiDetails"/); // Wi-Fi credentials remain directly visible in both operating modes.
 modeForm.elements.hotspot_mode.value='hotspot';
 modeForm.elements.hotspot_mode.onchange();
 assert.equal(hotspotFields.hidden,false);
 context.q=savedPicker;
 assert.equal(JSON.stringify(context.networkPayload('ethernet',ethernetForm)),'{"mode":"dhcp"}');
 ethernetForm.elements.ethernet_mode.value='manual';
 assert.equal(context.networkPayload('ethernet',ethernetForm).ip,'192.0.2.10');
 context.PREVIEW=false;
 const networkCalls=[];
 let healthChecks=0,connection='ethernet';
 context.window.setTimeout=callback=>{callback();return 1};
 context.fetchWithTimeout=async(url,options)=>{
  networkCalls.push([url,options]);
  const result=url.endsWith('/'+connection)?{pending:true}:url.endsWith('/health')?{[connection]:{profile_change:++healthChecks===1?'scheduled':connection==='ethernet'?'restored':'saved'}}:context.settings;
  return {ok:true,json:async()=>result};
 };
 await context.saveNetworkSettings('ethernet',ethernetForm);
 assert.equal(networkCalls[0][0],'/api/v1/network/ethernet');
 assert.equal(JSON.parse(networkCalls[0][1].body).ip,'192.0.2.10');
 assert.equal(healthChecks,2);
 assert.equal(context.settingsNotice,'The previous Ethernet settings were restored.');
 assert.equal(context.networkSavePending,false);
 networkCalls.length=0;connection='hotspot';healthChecks=0;
 const hotspotForm=networkForm({hotspot_mode:'hotspot',hotspot_ssid:'Camp',hotspot_channel:'11',hotspot_password:'short'});
 await context.saveNetworkSettings('hotspot',hotspotForm);
 assert.deepEqual(networkCalls,[]);
 assert.match(context.settingsNotice,/8 to 63/);
 hotspotForm.elements.hotspot_password.value='temporary-test-passphrase';
 await context.saveNetworkSettings('hotspot',hotspotForm);
 assert.equal(networkCalls[0][0],'/api/v1/network/hotspot');
 assert.equal(JSON.parse(networkCalls[0][1].body).channel,11);
 assert.equal(hotspotForm.elements.hotspot_password.value,'');
 assert.equal(context.settingsNotice,'Wi-Fi mode saved.');
 context.settings.hotspot_settings={enabled:true,ssid:'Solstice',channel:6,password_set:true};
 hotspotForm.elements.hotspot_channel.value='0';
 assert.equal(context.networkPayload('hotspot',hotspotForm).restart,true);
 hotspotForm.elements.hotspot_channel.value='2';
 assert.equal(context.networkPayload('hotspot',hotspotForm).restart,false);
 hotspotForm.elements.hotspot_mode.value='station';
 hotspotForm.elements.hotspot_password.value='unsaved-test-entry';
 assert.equal(JSON.stringify(context.networkPayload('hotspot',hotspotForm)),'{"enabled":false,"restart":true,"ssid":"Solstice","password":"","channel":6}');
 { // Exercise a delayed write on an isolated copy of the control path.
  const select=context.document.querySelectorAll,fetch=context.fetchWithTimeout,render=context.render,preview=context.PREVIEW,notify=context.notify,wasLive=context.hasLiveDashboardState; // Preserve shared fixtures.
  const choices=[{value:'active',disabled:false,dataset:{}}],power={disabled:false,dataset:{}},recovery={disabled:false,dataset:{}}; // Use the mode switch and an independent equipment control.
  const groups=[{setAttribute(){},querySelectorAll:()=>choices},{setAttribute(){},querySelectorAll:()=>[power]},{setAttribute(){},querySelectorAll:()=>[recovery]}]; // Model the actual button groups locked by the dashboard.
  try{ // Restore every seam after verifying delayed success and failure.
   context.PREVIEW=false;context.notify=()=>{};context.document.querySelectorAll=selector=>{if(selector.includes('quick-ownership-row')){assert.ok(selector.includes('.equipment-recovery'));return groups}return choices}; // Use the live save path without touching hardware.
   context.render=()=>choices.forEach(button=>{button.disabled=context.batteryModeSaving}); // The real renderer derives availability from this flag.
   for(const ok of [true,false]){ // Exercise both outcomes after a delayed request.
    let finish;let writes=0;context.hasLiveDashboardState=true;context.stateLoadError=false;context.fetchWithTimeout=(url)=>{assert.equal(url,'/api/v1/commands');writes++;return new Promise(resolve=>{finish=resolve})}; // Hold the PUT while inspecting availability.
    const pending=context.saveBatteryMode({currentTarget:choices[0]}); // Start a single mode save.
    assert.ok(choices[0].disabled&&power.disabled&&recovery.disabled&&context.controlCommandPending); // Saving Storage also locks equipment commands.
    await context.saveBatteryMode({currentTarget:choices[0]});await context.command('inverter','power','on');assert.equal(writes,1);assert.equal(typeof finish,'function'); // A second action cannot send another write.
    finish({ok,json:async()=>ok?{mode:'active',accepted:true,readback_matched:true,settings_saved:true}:{error:'Save failed'}});await pending; // Resolve the actual asynchronous save.
    assert.ok(!choices[0].disabled&&!power.disabled&&!recovery.disabled&&!context.controlCommandPending); // Both controls recover after success or failure.
   } // End outcomes.
  }finally{context.document.querySelectorAll=select;context.fetchWithTimeout=fetch;context.hasLiveDashboardState=wasLive;context.render=render;context.PREVIEW=preview;context.notify=notify} // Restore the harness.
 } // End delayed mode save.
  console.log('PASS: Wi-Fi mode selector, network details, live status, mode saves and validation');

 { // Exercise the real device wizard and Settings entry points from an isolated browser model.
  function wizardEnvironment(){ // Provide only the DOM seams used by the production wizard.
   const env={...context,AbortController,structuredClone};vm.createContext(env);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),env); // Load the assembled dashboard functions without a device request.
   const modalBody={innerHTML:'',replaceChildren(){this.innerHTML=''},setAttribute(){}};const modal={classList:{add(){},remove(){}},setAttribute(){},removeAttribute(){},onkeydown:null};const form={onsubmit:null,querySelectorAll(){return[]},querySelector:key=>controls[key]||null};modal.querySelector=key=>key==='form#hardwareWizard'?form:null;modal.querySelectorAll=()=>[];const close={onclick:null};const add={focus(){}};const error={textContent:''};const submit={disabled:false,textContent:''}; // Keep modal controls observable without a browser window.
   const controls={'[data-device-page]':{querySelector:key=>key==='form#hardwareWizard'?form:controls[key]||null},'[data-device-page] form#hardwareWizard':form,'#modal.open form#hardwareWizard':form,'button[type=submit]':submit,'#modalbody':modalBody,'#modal':modal,'#hardwareWizard':form,'#close':close,'#addHardware':add,'#wizardError':error,'#hardwareWizard button[type=submit]':submit,'#wizardAskRemove':{focus(){}},'#wizardBack':{focus(){}},'#wizardRemove':{},'#equipmentRemovalConfirm':{hidden:true},'#removeError':{}}; // Model page-local actions.
   env.document={...context.document,activeElement:{isConnected:true,focus(){}},querySelector(selector){return controls[selector]||null},querySelectorAll(){return[]}};env.q=selector=>controls[selector]||null;env.render=()=>{};env.notify=()=>{}; // Keep the save path deterministic and detached from the shared fixture.
   return {env,modalBody,error,controls}; // Exercise the actual inline removal handlers.
  }
  const wizard=wizardEnvironment(),w=wizard.env; // Use production functions in one isolated dashboard instance.
  w.PREVIEW=true;w.settings={modular_devices:[]};w.state={battery:{jbd:{fresh:false}},device_meters:[]}; // Start with a genuinely empty registry and no live secret.
  assert.match(w.hardwareRegistry(w.settings),/No devices configured/);assert.match(w.hardwareRegistry(w.settings),/id="addHardware"[^>]*>(?:(?!<\/button>)[\s\S])*?Add device/); // Empty Settings remains actionable.
  w.savedSettingsReady=true;w.settingsSection='devices';w.settingsIndexOpen=false;const settingsMarkup=w.settingsView();assert.ok(settingsMarkup.indexOf('data-settings-category="devices"')<settingsMarkup.indexOf('data-settings-category="network"'));assert.match(settingsMarkup,/No devices configured/); // Devices is the first Settings destination and the empty state is rendered in the real page.
  const profiles=Array.from(w.hardwareDeviceChoices(),device=>device.id);assert.deepEqual(profiles,['TriStar60','SmartSolar30','ProStar40','SunSaverMPPT','JBD','SmartShunt','PZEM-016','PZEM-017','XY-MD02','JRTH424','Renogy','AC Charger','Generator','Inverter']); // Keep every recognized family in the real catalogue.
  async function addFromBlank(type,index=1){ // Exercise the same saved wizard state as a completely new installation.
   const item=w.hardwareDeviceChoices().find(d=>d.id===type),transport=item.defaultConnection||item.connection.split(' or ')[0]; // Use the choices the owner actually sees.
   w.openHardwareWizard();wizard.error.textContent=''; // A rejected record must not leak into the next exercise.
   const address=transport==='Ethernet'?'192.0.2.'+index:transport==='Bluetooth LE'?'02:00:00:00:00:0'+index:transport==='USB'?'fixture-'+index:transport==='RS485'?'board-rs485':'board'; // Synthetic addresses only.
   const role=type==='SmartShunt'?(index===1?'Battery bank':'Custom DC branch'):type==='JBD'?'House battery':type==='PZEM-016'?'Camper AC loads':type==='PZEM-017'?'Camper DC loads':w.environmentType(type)?(index===2?'Cabin':'Cabinet'):w.localEquipmentType(type)?item.name:'Solar charging'; // Select a single, independent installation role.
   Object.assign(w.hardwareWizard,{type,name:'Equipment '+index,role,icon:item.icon,transport,address,modbus_unit_id:String(index),enabled:true,step:1,input:0,output:0,key:'',pairing_pin:'',serial:''}); // The fixture never assigns a physical output.
   if(type==='SmartShunt'||type==='SmartSolar30')w.hardwareWizard.key=String(index).repeat(32); // Use distinct disposable keys, never installed values.
   if(type==='SmartSolar30')Object.assign(w.hardwareWizard,{pairing_pin:String(index).repeat(6),serial:'SYNTHETIC-'+index}); // Exercise the private connection fields.
   if(type==='SmartShunt')Object.assign(w.hardwareWizard,{shunt_rating_a:'300',shunt_orientation:'reversed'}); // Preserve current sense and rating through edits.
   await w.saveHardwareWizard({preventDefault(){}});assert.equal(wizard.error.textContent,'',type+' add '+wizard.error.textContent); // Check any inline failure explicitly.
   const d=w.settings.modular_devices.at(-1);assert.equal(d.type,type);assert.equal(d.address,address);assert.equal(d.enabled,true); // No preset device should take over.
   let sheet=null;w.showDeviceDetail=(title,body)=>{sheet=w.devicePageState={title,body}};w.detail(d.id); // Click the actual Details identity used by the registry.
   assert.ok(sheet,type+' has no device page');assert.equal(sheet.title,w.environmentType(type)&&role==='Cabin'?'Thermostat':d.name,type+' used a different record'); // Verify a standalone device can be inspected when offline.
   assert.ok(sheet.body.includes('id="hardwareWizard"'),type+' needs inline setup');assert.ok(sheet.body.includes('id="wizardAskRemove"'));assert.doesNotMatch(sheet.body,/View history|data-setup-device=|<input[^>]+name="setup_role"/i);assert.equal(/<select[^>]+name="setup_role"/.test(sheet.body),['SmartShunt','PZEM-017','XY-MD02','JRTH424'].includes(type),type+' role options'); // Offer real selections only.
   assert.ok(w.hardwareRegistry(w.settings).includes(d.name));w.openHardwareWizard(d.id); // Re-enter through the same configured identity.
   assert.equal(w.hardwareWizard.address,address);assert.equal(w.hardwareWizard.transport,transport); // Verify exact connection restoration.
   if(type==='SmartShunt'||type==='SmartSolar30'){assert.equal(w.hardwareWizard.private_key_set,true);assert.equal(w.hardwareWizard.key||'','')} // Stored keys must be write-only.
   if(type==='SmartShunt'){assert.equal(w.hardwareWizard.shunt_orientation,'reversed');assert.equal(Number(w.hardwareWizard.shunt_rating_a),300)} // No orientation reset.
   w.hardwareWizard.name='Renamed '+index;await w.saveHardwareWizard({preventDefault(){}});assert.equal(wizard.error.textContent,'',type+' edit '+wizard.error.textContent); // Edit without re-entering secrets.
   assert.equal(w.settings.modular_devices.find(x=>x.id===d.id).name,'Renamed '+index);return d.id; // Preserve the original registry ID.
  }
  for(const profile of profiles){ // Check removal, replacement and same-family independence in the running dashboard code.
   w.settings={modular_devices:[]};const first=await addFromBlank(profile); // No previously configured devices.
   if(profile==='SmartShunt'||profile==='SmartSolar30'||w.environmentType(profile)){ // Two instruments must never borrow each other's reading or credential.
    const second=await addFromBlank(profile,2);assert.notEqual(first,second);const preserved=JSON.stringify(w.settings.modular_devices[1]); // Remember only a synthetic record.
    const third=profile==='SmartSolar30'?await addFromBlank(profile,3):null; // Enroll three independent solar chargers together before removing any.
    const thirdRecord=third?JSON.stringify(w.settings.modular_devices[2]):null; // Keep the last solar identity for comparison after earlier removals.
    if(third){ // Simultaneous SmartSolar records must have independent control targets and radio addresses.
     assert.equal(new Set(w.settings.modular_devices.map(d=>d.id)).size,3); // Each saved controller has its own command target.
     assert.equal(new Set(w.settings.modular_devices.map(d=>d.address)).size,3); // Each saved controller has its own connection.
    } // The other profiles retain their existing two-instrument case.
    await w.removeHardwareRecord(first);assert.equal(JSON.stringify(w.settings.modular_devices[0]),preserved);await w.removeHardwareRecord(second); // Removing one must leave the other untouched.
    if(third){ // Removing the first two controllers must preserve the third without re-enrollment.
     assert.equal(JSON.stringify(w.settings.modular_devices[0]),thirdRecord); // Check settings and identity together.
     await w.removeHardwareRecord(third); // Restore the blank installation before testing replacement.
    } // Continue through the shared re-add path.
   }else await w.removeHardwareRecord(first); // Each other family exercises the independent remove flow.
   assert.equal(w.settings.modular_devices.length,0);const replacement=await addFromBlank(profile,3);await w.removeHardwareRecord(replacement); // Repeat from an empty installation with a different endpoint.
   assert.equal(w.settings.modular_devices.length,0); // Removal must not rematerialize presets.
  }
  { // Exercise the two December 19 closure paths through the maintained UI, not only the profile loop.
   const generator={id:'generator',type:'Generator',name:'Portable generator',role:'Generator',icon:'generator',connection:'Board I/O',transport:'Board I/O',address:'board',serial:'0,7,1,1',enabled:true}; // Use a named saved Generator record with no private values.
   const cabinet={id:'cabinet-sensor',type:'JRTH424',name:'Cabinet sensor',role:'Cabinet',icon:'system',connection:'RS485',transport:'RS485',address:'board-rs485',modbus_unit_id:1,enabled:true}; // Assign the Cabinet temperature role through the real registry.
   const cabin={id:'cabin-sensor',type:'JRTH424',name:'Inside sensor',role:'Cabin',icon:'system',connection:'RS485',transport:'RS485',address:'board-rs485',modbus_unit_id:2,enabled:true}; // Keep the Furnace sensor independent from Cabinet.
   const originalSettings=w.settings,originalState=w.state; // Keep these three synthetic instruments local to the generator and temperature case.
   w.settings={...w.settings,modular_devices:[generator,cabinet,cabin]};w.state=structuredClone(w.mock);w.state.modular_devices=w.settings.modular_devices;w.state.local_io={...(w.state.local_io||{}),fan_do:5,fan_do_known:true,fan_command_on:false,fan_override:false,fan_sensor_name:'Cabinet sensor',fan_sensor_c:22.4};w.savedSettingsReady=true;w.settingsSection='devices'; // Supply only synthetic state needed to render the two entry points.
   const deviceList=w.settingsView();assert.match(deviceList,/data-equipment-detail="generator"/);assert.doesNotMatch(deviceList,/data-remove-device=/); // Keep destructive actions on their own equipment page.
   w.openHardwareWizard('generator');w.bindInlineHardware();const removal=w.equipmentRemoval();assert.match(removal,/id="equipmentRemovalConfirm" hidden/);assert.match(removal,/Recorded history will stay available/);wizard.controls['#wizardAskRemove'].onclick();assert.equal(wizard.controls['#equipmentRemovalConfirm'].hidden,false); // Ask for removal on the same page.
   await w.removeHardwareRecord('generator',true);assert.equal(w.settings.modular_devices.some(function(record){return record.id==='generator'}),false);assert.doesNotMatch(w.hardwareRegistry(w.settings),/Portable generator/); // Removal clears only the active Generator record.
   const quick=w.commandDeck(),equipment=(w.controlSection='equipment',w.controlsView());assert.doesNotMatch(quick+equipment,/data-command-target="fan"|data-fan-setup/); // Assigned sensors have one automatic policy.
   const roleSettings=w.equipmentPolicyFields('temperature',w.settings);assert.doesNotMatch(w.settingsView(),/name="fan_on_c"/);assert.match(roleSettings,/name="fan_on_c"/);assert.match(roleSettings,/name="fan_off_c"/); // Wiring remains in Settings while the fan owns its setpoints.
   w.hardwareWizard={id:'cabinet-sensor',step:1,type:'JRTH424',name:'Cabinet sensor',role:'Cabinet',icon:'system',transport:'RS485',address:'board-rs485',serial:'',modbus_unit_id:1,enabled:true};w.renderHardwareWizard(); // Reopen the actual sensor editor rather than inventing a form.
   assert.match(wizard.modalBody.innerHTML,/name="setup_role"/);assert.match(wizard.modalBody.innerHTML,/value="Cabinet" selected>Cabinet fan/);assert.match(wizard.modalBody.innerHTML,/value="Cabin"\s*>Furnace/); // Both documented temperature locations remain selectable.
   w.settings=originalSettings;w.state=originalState;w.closeHardwareWizard(); // Return to the empty installation.
  }
  console.log('PASS: blank enrollment, reopen, edit, removal and replacement for '+profiles.length+' equipment profiles including three independent SmartSolar chargers'); // Software evidence only.
  const familyMarkup={};for(const profile of profiles){ // Render each family through the production connection-field function.
   const choice=w.hardwareDeviceChoices().find(device=>device.id===profile),device={type:profile,transport:choice.defaultConnection||choice.connection.split(' or ')[0],address:'',role:'Solar charging',output:0,input:0,input_low:true,output_high:true,modbus_unit_id:1,jbd_hardware_id:'',jbd_software_version:''}; // Supply only neutral non-secret setup values.
   familyMarkup[profile]=w.wizardConnectionFields(device); // Capture the real family-specific form.
  }
  for(const profile of ['Renogy','AC Charger','Generator','Inverter']){ // All four local types share the same owner-facing relay setup.
   const choice=w.hardwareDeviceChoices().find(device=>device.id===profile); // Only these four use relay wiring.
   assert.equal(choice.connection,'Wired'); // Add device must describe the connection without naming the board interface.
   assert.equal(choice.defaultConnection,'Board I/O'); // The controller still recognizes existing wired devices.
   assert.match(familyMarkup[profile],/Relay output[\s\S]*RO8[\s\S]*Polarity[\s\S]*Active high[\s\S]*Active low/); // Outputs use the same field terminology as inputs.
   assert.doesNotMatch(familyMarkup[profile],/On connects|COM to N[OC]|Active when/i); // Device setup must agree with Settings.
   if(profile!=='AC Charger')assert.match(familyMarkup[profile],/DI8[\s\S]*Polarity[\s\S]*Active high[\s\S]*Active low/); // Inputs use field-side polarity.
  }
  assert.doesNotMatch(w.wizardConnectionFields({id:'ac_charger',type:'AC Charger',input:0,output:8}),/name="setup_input"/); // Line Power already supplies this feedback.
  assert.match(w.wizardConnectionFields({id:'ac_charger_2',type:'AC Charger',input:6,output:4}),/name="setup_input"/); // Keep independent input wiring when supported.
  const invSetup=w.wizardConnectionFields({type:'Inverter',input:4,output:5,input_low:true,output_high:false}); // A commissioned record must survive even a name-only edit.
  assert.match(invSetup,/name="setup_output"[^>]*>[^]*?value="5" selected/);assert.match(invSetup,/name="setup_output_high"/); // Show the actual output and wiring polarity.
  assert.equal(w.validateHardwareRecord('Inverter','Board I/O','board','','','4,5,1,0',true,false),'');assert.equal(w.validateHardwareRecord('Inverter','Board I/O','board','','','4,0,1,0',true,false),''); // A deliberate release and a preserved assignment are both valid.
  assert.match(familyMarkup.SmartSolar30,/Bluetooth address/);assert.match(familyMarkup.SmartSolar30,/Instant Readout key/);assert.match(familyMarkup.SmartSolar30,/Bluetooth pairing PIN/);assert.match(familyMarkup.SmartSolar30,/Controller serial number/); // Bluetooth SmartSolar shows every required identity field.
  const smartSolarUsb=w.wizardConnectionFields({type:'SmartSolar30',transport:'USB',address:'',serial:'',role:'Solar charging'});assert.match(smartSolarUsb,/Cable serial number/);assert.doesNotMatch(smartSolarUsb,/Bluetooth pairing PIN/); // USB SmartSolar does not inherit radio credentials.
  assert.match(familyMarkup.ProStar40,/Cable identity/);assert.match(familyMarkup.ProStar40,/Modbus address/); // The default USB ProStar path exposes cable and bus identity.
  const proStarEthernet=w.wizardConnectionFields({type:'ProStar40',transport:'Ethernet',address:'',tcp_port:'502'});assert.match(proStarEthernet,/Network address/);assert.match(proStarEthernet,/TCP port/); // Ethernet ProStar exposes its network bridge fields.
  assert.match(familyMarkup.SunSaverMPPT,/Cable identity/);assert.match(familyMarkup.SunSaverMPPT,/Modbus address/); // SunSaver keeps its USB bus address visible.
  assert.match(familyMarkup.JBD,/Bluetooth address/);assert.match(familyMarkup.JBD,/Battery hardware ID/);assert.match(familyMarkup.JBD,/Battery software version/); // JBD public identity is optional but directly accessible.
  assert.match(familyMarkup.SmartShunt,/Bluetooth address/);assert.match(familyMarkup.SmartShunt,/Instant Readout key/); // SmartShunt exposes its masked private-key path.
  for(const profile of ['PZEM-016','PZEM-017']){assert.doesNotMatch(familyMarkup[profile],/name="setup_address"/);assert.match(familyMarkup[profile],/<select[^>]*name="setup_modbus_unit_id"/)} // Use one board bus with selectable units.
  w.openHardwareWizard();assert.match(wizard.modalBody.innerHTML,/data-choose-device="SmartShunt"/); // From-scratch Add opens the production family chooser.
  w.hardwareWizard.type='JBD';w.hardwareWizard.name='House BMS';w.hardwareWizard.role='House battery';w.hardwareWizard.transport='Bluetooth LE';w.hardwareWizard.address='AA:BB:CC:DD:EE:01';w.hardwareWizard.jbd_hardware_id='JBD-HW-01';w.hardwareWizard.jbd_software_version='98';w.hardwareWizard.step=1;w.renderHardwareWizard(); // Enter a complete from-scratch JBD record without a real credential.
  await w.saveHardwareWizard({preventDefault(){}});assert.equal(w.settings.modular_devices.length,1);assert.equal(w.settings.modular_devices[0].jbd_hardware_id,'JBD-HW-01');assert.equal(w.settings.modular_devices[0].jbd_software_version,98); // The production save path retains the paired public identity.
  const savedJbd=w.settings.modular_devices[0];w.openHardwareWizard(savedJbd.id);assert.equal(w.hardwareWizard.jbd_hardware_id,'JBD-HW-01');assert.equal(w.hardwareWizard.jbd_software_version,'98'); // Edit reopens the saved identity fields.
  w.hardwareWizard.address='AA:BB:CC:DD:EE:02';await w.saveHardwareWizard({preventDefault(){}});assert.equal(w.settings.modular_devices[0].jbd_hardware_id,'');assert.equal(w.settings.modular_devices[0].jbd_software_version,0); // Replacement identity clears old public metadata instead of carrying it forward.
  const secretRecord={id:'shunt-secret',type:'SmartShunt',name:'Battery bank',role:'Battery bank',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:03',key:'02020202020202020202020202020202',key_set:true,enabled:true};w.settings.modular_devices=[secretRecord];w.openHardwareWizard('shunt-secret');const masked=w.equipmentEditorFields(w.hardwareWizard);assert.doesNotMatch(masked,/0123456789abcdef/);assert.match(masked,/Key saved|key saved|placeholder="Saved"/); // Edit renders only a private marker, never the saved key.
  w.hardwareWizard.address='AA:BB:CC:DD:EE:04';wizard.error.textContent='';await w.saveHardwareWizard({preventDefault(){}});assert.match(wizard.error.textContent,/new Bluetooth key|existing address/); // A changed Bluetooth identity must reject silent key reuse.
  w.settings={modular_devices:[{id:'bank-meter',type:'SmartShunt',name:'House bank shunt',role:'Battery bank',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:05',enabled:true}],battery_monitor_id:'auto'};w.state={modular_devices:w.settings.modular_devices,battery:{jbd:{fresh:false}},device_meters:[]}; // Install only a named Battery bank monitor.
  assert.equal(w.configuredBattery(),null);assert.equal(w.configuredBatteryDestination().id,'bank-meter');assert.ok(w.pages().some(page=>page.id==='battery')); // Bank-only installations still expose the Battery destination without enabling JBD controls.
  assert.equal(w.draftValue({type:'password',value:'private-entry'}),null);assert.equal(w.draftValue({type:'text',value:'ordinary-edit'}),'ordinary-edit'); // Session drafts exclude password values while retaining normal edits.
   { // Exercise profile persistence and every source-selection boundary against real dashboard functions.
    const bankA={id:'bank-a',type:'SmartShunt',name:'Bank shunt A',role:'Battery bank',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:A1',enabled:true}; // Keep the first bank instrument independent.
    const bankB={id:'bank-b',type:'SmartShunt',name:'Bank shunt B',role:'Battery bank',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:B1',enabled:true}; // Keep a second bank instrument independently selectable.
    const solarBranch={id:'solar-branch',type:'SmartShunt',name:'Solar branch shunt',role:'Solar branch',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:C1',enabled:true}; // A branch shunt must not become the pack source.
    const customBranch={id:'custom-branch',type:'SmartShunt',name:'Custom branch shunt',role:'Custom DC branch',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:D1',enabled:true}; // A custom branch remains a separate measured circuit.
    const jbdA={id:'jbd-a',type:'JBD',name:'Battery BMS A',role:'House battery',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:E1',enabled:true}; // Keep one BMS identity available for mismatch checks.
    const jbdB={id:'jbd-b',type:'JBD',name:'Battery BMS B',role:'House battery',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:F1',enabled:true}; // Pair the singleton BMS stream to this address below.
    w.settings={battery_chemistry:'lifepo4',battery_capacity_ah:0,battery_monitor_id:'auto',jbd_mac:'',modular_devices:[bankA,bankB,solarBranch,customBranch,jbdA,jbdB]}; // Start with two bank meters, two branches and two BMS identities.
    w.state={modular_devices:w.settings.modular_devices,battery:{jbd:{fresh:false}},device_meters:[]}; // Begin without any fabricated live measurement.
    const profileMarkup=w.batteryProfileFields(w.settings); // Render the maintained Battery profile form.
    for(const chemistry of ['lifepo4','flooded','agm','gel','custom'])assert.match(profileMarkup,new RegExp('value="'+chemistry+'"'),chemistry+' profile option'); // Preserve every documented chemistry choice.
    assert.match(profileMarkup,/name="battery_capacity_ah"/);assert.match(profileMarkup,/name="battery_monitor_id"/); // Keep capacity and source fields in the same saved profile.
    for(const id of ['jbd-a','jbd-b','bank-a','bank-b'])assert.match(profileMarkup,new RegExp('value="'+id+'"'),id+' source option'); // Populate source choices from enabled runtime IDs, not fixed names.
    const panel={dataset:{settingsPanel:'battery'},querySelectorAll(){return[]}}; // Supply only the active settings-panel seam used by saveSettings.
    function profileForm(values){ // Build a form with the real field names and browser-like values.
     const elements=Object.keys(values).map(name=>({id:name,name,type:name==='battery_capacity_ah'?'number':'text',value:String(values[name]),checked:false,dataset:{},closest(){return panel}})); // Preserve the production numeric conversion path.
     return {elements,querySelector(){return panel},dispatchEvent(){}}; // Keep saveSettings detached from a DOM or network.
    } // End the profile form fixture.
    w.PREVIEW=true;w.savedSettingsReady=true;w.settingsLoadError='';w.dashboardSettingsRead=false;w.settingsSection='battery'; // Permit the normal preview save path without a controller request.
    const profileFormInstance=profileForm({battery_chemistry:'flooded',battery_capacity_ah:460,battery_monitor_id:'bank-b'}); // Submit a lead-acid-compatible profile and explicit bank source.
    await w.saveSettings({preventDefault(){},currentTarget:profileFormInstance,submitter:{disabled:false,parentElement:{appendChild(){}}}}); // Use the real settings writer and its persisted-result reporting.
    assert.equal(w.settings.battery_chemistry,'flooded');assert.equal(w.settings.battery_capacity_ah,460);assert.equal(w.settings.battery_monitor_id,'bank-b'); // Confirm all three fields survive the save.
    assert.equal(w.settingsNotice,'Settings saved.'); // The owner-facing save result must report the applied profile.
     w.PREVIEW=false;const unsupportedBatteryMarkup=w.equipmentPolicyFields('battery',{}); // Model a controller that has no saved chemistry capability.
     assert.match(unsupportedBatteryMarkup,/Battery profile selection is unavailable/);assert.doesNotMatch(unsupportedBatteryMarkup,/Operating mode|Storage charging|Cell balancing/); // Missing capability must not inherit lithium-only controls.
     const lifepo4Markup=w.equipmentPolicyFields('battery',{battery_chemistry:'lifepo4'}); // Compare explicit non-lithium and lithium policies.
     for(const chemistry of ['flooded','agm','gel','custom'])assert.doesNotMatch(w.equipmentPolicyFields('battery',{battery_chemistry:chemistry}),/Operating mode|Storage charging|Cell balancing/); // Non-lithium profiles never expose lithium-only policy controls.
     assert.match(lifepo4Markup,/Operating mode|Storage charging/); // Only explicit LiFePO4 exposes the stored charging policy.
    w.state.device_meters=[{id:'bank-a',fresh:true,voltage_sense_v:12.71,current_a:4.2,power_w:53.382,soc_pct:61},{id:'bank-b',fresh:true,voltage_sense_v:13.04,current_a:-8.5,power_w:-110.84,soc_pct:58}]; // Provide distinct readings so cross-instance substitution is observable.
    let selected=w.configuredBankMonitor();assert.equal(selected.id,'bank-b'); // An explicit bank ID selects only its own configured instance.
    let readings=w.batteryBankReadings();assert.equal(readings.id,'bank-b');assert.equal(readings.voltage_v,13.04);assert.equal(readings.current_a,-8.5);assert.equal(readings.power_w,-110.84);assert.equal(readings.soc_pct,58); // The selected bank keeps signed current, power and SOC together.
    assert.equal(w.bankChartIdentity(),JSON.stringify(['bank-b',bankB.address,'Battery bank','bank-b'])); // Chart identity includes the selected ID, address and role.
    assert.deepEqual(Array.from(w.shuntsForSection('performance'),d=>d.id),['solar-branch']);assert.deepEqual(Array.from(w.shuntsForSection('loads'),d=>d.id),['custom-branch']); // Branch roles stay outside the bank aggregate.
    w.settings.battery_monitor_id='auto';w.settings.jbd_mac=jbdB.address;w.state.battery.jbd={fresh:true,voltage_v:13.28,current_a:11.5,power_w:152.72,soc_pct:72,flow_state:'Charging'}; // Pair the singleton BMS telemetry to its live Bluetooth address.
    selected=w.configuredBankMonitor();assert.equal(w.configuredBattery().id,'jbd-b');assert.equal(selected.id,'jbd-b');readings=w.batteryBankReadings();assert.equal(readings.id,'jbd-b');assert.equal(readings.voltage_v,13.28);assert.equal(readings.soc_pct,72); // Automatic selection follows the paired BMS, not the first registry entry.
    w.settings.jbd_mac='AA:BB:CC:DD:EE:99';w.settings.battery_monitor_id='jbd-b';assert.equal(w.configuredBattery(),null);assert.equal(w.configuredBankMonitor(),null);assert.equal(w.batteryBankReadings(),null); // A different or missing BMS address cannot borrow another BMS reading.
    w.settings.battery_monitor_id='bank-b';w.settings.jbd_mac='';w.state.device_meters=[];readings=w.batteryBankReadings();assert.equal(readings.id,'bank-b');assert.equal(readings.fresh,false);assert.equal(readings.voltage_v,null);assert.equal(readings.current_a,null);assert.equal(readings.flow_state,'Unavailable'); // Missing selected measurements stay unavailable instead of becoming zero or another meter.
    w.settings.battery_monitor_id='voltage_only';w.state.device_meters=[{id:'bank-a',fresh:true,voltage_sense_v:12.71,current_a:4.2,power_w:53.382,soc_pct:61}];readings=w.batteryBankReadings();assert.equal(readings.id,'bank-a');assert.equal(readings.voltage_only,true);assert.equal(readings.voltage_v,12.71);assert.equal(readings.current_a,null);assert.equal(readings.power_w,null);assert.equal(readings.soc_pct,null);assert.equal(readings.flow_state,'Unavailable'); // Voltage-only exposes voltage but never invents current, power or SOC.
    assert.equal(w.batteryLevelOption(),null);assert.equal(w.batteryPageOptions().length,0); // Voltage-only removes percentage and cell-series choices from Battery history.
    w.settings.battery_monitor_id='bank-a';w.state.device_meters=[{id:'bank-a',fresh:true,voltage_sense_v:12.71,current_a:4.2,power_w:53.382,soc_pct:61},{id:'bank-b',fresh:true,voltage_sense_v:13.04,current_a:-8.5,power_w:-110.84,soc_pct:58}];readings=w.batteryBankReadings();assert.equal(readings.id,'bank-a');assert.equal(readings.voltage_v,12.71); // Returning to the first explicit ID restores its own independent reading.
    assert.deepEqual(Array.from(w.batteryPageOptions(),option=>option.device),['bank-a']); // Battery history names the selected meter, never the other bank shunt.
   } // End battery profile, source-selection, missing-data and multi-meter coverage.
  console.log('PASS: device wizard families, empty/add/edit identity handling, masked replacement credentials and bank-only Battery navigation'); // Browser-source regression coverage is ready for the owner to run.
 }
  { // Keep one in-flight policy timeline while moving from the weekly equipment chart to daily views and charger scopes.
   const holds={...context,AbortController,structuredClone};vm.createContext(holds);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),holds); // Exercise the assembled production loader in a separate browser instance.
   holds.render=()=>{};holds.PREVIEW=false;holds.state={history_cache_id:'recording-A'};holds.page='controllers';holds.pageCharts.controllers.daily=[{epoch:1}];holds.configuredBattery=()=>null;holds.historySolarScope='charger-a'; // Start with a valid weekly equipment view and one recording identity.
   let reads=0,aborts=0,finish;holds.fetchWithTimeout=async(url,options)=>{reads++;assert.match(url,/^\/api\/v1\/history\/charge-holds\?from=/);options.signal.addEventListener('abort',()=>aborts++,{once:true});return new Promise(resolve=>{finish=()=>resolve({ok:true,json:async()=>({ready:true,holds:[[100,200,2]]})})})}; // Hold the real request before the controller reports complete coverage.
   const weeklyStart=holds.pageSevenDays()[0].epoch;holds.loadChargeHolds();assert.equal(reads,1); // The weekly chart owns the only transport.
   holds.page='history';holds.historyTab='daily';holds.dailyHistoryRange='7d';holds.dailyHistoryLoaded=true;holds.dailyDataKey=holds.dailyViewKey();holds.dailyGroups=()=>[{epoch:holds.historyDayStart(Date.now()/1000),yield_kwh:1,rows:[]}];holds.historySolarScope='charger-b';holds.loadChargeHolds(); // A day view and equipment scope change must adopt the wider in-flight request.
   holds.dailyHistoryRange='24h';holds.historySolarScope='charger-c';holds.loadChargeHolds(); // The shorter rolling day must also reuse the same policy coverage.
   assert.equal(reads,1);assert.equal(aborts,0);finish();await new Promise(resolve=>setImmediate(resolve)); // Complete the original response after all three visible selections.
   assert.deepEqual(holds.chargeHoldRanges,[[100,200,2]]);assert.equal(holds.chargeHoldCoverage.identity,'recording-A');assert.equal(holds.chargeHoldCoverage.start,weeklyStart); // The confirmed timeline keeps the wider original coverage.
   console.log('PASS: in-flight charge-hold coverage is reused across week, day and charger-scope changes'); // Isolated browser-source regression only.
  }
  { // Replay the archive95 clock-step contributions through the real browser reducer and separate event reader.
   const replay={...context,AbortController,structuredClone};vm.createContext(replay);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),replay); // Isolate this replay from prior cache state.
   replay.graphTask=input=>Promise.resolve(replay.runGraphTask(input));replay.historyDisplayIdentity=()=> 'archive95'; // Use the production reducer without starting a Worker.
   const options=[{device:'jbd',metric:'battery_voltage',unit:'V'},{device:'jbd',metric:'charge_fet',unit:'bool'}]; // Match the two exact archive95 channels used by the prepared replay.
   const archive=[1795996960,1795997020,1795997080,1795997074,1795997134,1795997194,1795997254].flatMap(epoch=>['battery_voltage','charge_fet'].map(key=>[epoch,0,0,'jbd',key,key==='battery_voltage'?13.11:1])); // Synthetic one-minute samples with a six-second backward correction.
   const measured=(key,flags)=>archive.filter(row=>row[3]==='jbd'&&row[4]===key).map(row=>{ // Replay each simulated observation once.
    const epoch=Number(row[0]),value=Number(row[5]); // Keep source ordering including the clock step.
    return {sum:value,firstValue:value,min:value,max:value,lastValue:value,firstEpoch:epoch,lastEpoch:epoch,count:1,flags}; // Match the browser's decoded record layout.
   }); // Discrete status updates stay distinct from continuous readings.
   const analog=measured('battery_voltage',0),discrete=measured('charge_fet',2); // Use both channels from the simulated archive.
   assert.equal(analog[3].firstEpoch-analog[2].firstEpoch,-6); // Retain the backward clock correction.
   const merged=await replay.graphTask({operation:'reduce',options,series:[analog,discrete],step:300,width:300,from:1795996960,to:1795997314}); // Reduce both source windows at the prepared five-minute tier.
   const voltage=merged.filter(row=>row.metric==='battery_voltage'),fet=merged.filter(row=>row.metric==='charge_fet'); // Keep metric ownership separate after reduction.
   assert.equal(voltage.reduce((total,row)=>total+row.count,0),7);assert.ok(voltage.every(row=>Math.abs(row.value-13.11)<0.0001)); // All seven voltages survive the clock correction unchanged.
   assert.deepEqual(Array.from(fet,row=>row.value),[1,1,1,1,1,1,1]);assert.deepEqual(Array.from(fet,row=>row.epoch),discrete.map(row=>row.firstEpoch).sort((a,b)=>a-b));assert.equal(fet.reduce((total,row)=>total+row.count,0),7); // Discrete archive states remain timestamped values, never an averaged value.
   const stateChange=[{sum:0,firstValue:0,min:0,max:0,lastValue:0,firstEpoch:1795997020,lastEpoch:1795997020,count:1,flags:2},{sum:1,firstValue:1,min:1,max:1,lastValue:1,firstEpoch:1795997140,lastEpoch:1795997140,count:1,flags:2}]; // Exercise a discrete transition with the production state flag, separately from archive95's all-on readings.
   const changed=await replay.graphTask({operation:'reduce',options:[options[1]],series:[stateChange],step:300,width:300,from:1795996960,to:1795997314});assert.deepEqual(Array.from(changed,row=>row.value),[0,1]); // A state change stays two exact steps.
   const gapped=[{sum:13.11,firstValue:13.11,min:13.11,max:13.11,lastValue:13.11,firstEpoch:1795997020,lastEpoch:1795997020,count:1,flags:0},{sum:13.11,firstValue:13.11,min:13.11,max:13.11,lastValue:13.11,firstEpoch:1795997140,lastEpoch:1795997140,count:1,flags:1}]; // Mark only the second persisted interval as a genuine recording gap.
   const gapRows=await replay.graphTask({operation:'reduce',options:[options[0]],series:[gapped],step:300,width:300,from:1795996960,to:1795997314}); // Run the same reducer used by prepared graph refinement.
   assert.equal(gapRows.length,2);assert.equal(gapRows[1].gap,true);assert.equal(gapRows.reduce((total,row)=>total+row.count,0),2); // Keep the gap visible without fabricating a zero or bridging the runs.
   replay.fetchWithTimeout=async(url)=>{assert.equal(url,'/api/v1/history/events?limit=25');return {ok:true,json:async()=>({events:[{epoch:1795997134,source:'Battery',message:'Recorded transition'}]})}};replay.dashboardEventsCache=null;replay.dashboardEventsPending=null; // Supply the separate retained event response at the reversal timestamp.
   const events=await replay.readDashboardRecentEvents(true);assert.equal(events.length,1);assert.equal(events[0].epoch,1795997134);assert.equal(events[0].source,'Battery'); // Preserve event time and identity independently of prepared measurement rows.
   console.log('PASS: archive95 prepared analog, discrete, gap and event timestamps remain exact'); // This isolated browser regression is ready for the owner to run.
  }
  { // Keep optional climate samples, independent history metrics and measured charger boundaries in one regression.
   const equipment={...context,AbortController,structuredClone};vm.createContext(equipment);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),equipment); // Load the real browser functions without a controller or DOM.
   const cabinet={id:'cabinet-sensor',type:'JRTH424',name:'Cabinet sensor',role:'Cabinet',transport:'RS485',connection:'RS485',address:'board-rs485',modbus_unit_id:3,enabled:true}; // Assign one physical JRTH unit to Cabinet, after the two PZEM units.
   const cabin={id:'cabin-sensor',type:'JRTH424',name:'Inside sensor',role:'Cabin',transport:'RS485',connection:'RS485',address:'board-rs485',modbus_unit_id:4,enabled:true}; // Keep Cabin on a separate unit and role.
   const bank={id:'bank-meter',type:'SmartShunt',name:'Battery bank',role:'Battery bank',transport:'Bluetooth LE',connection:'Bluetooth LE',address:'AA:BB:CC:DD:EE:61',enabled:true}; // Supply the selected battery measurement used by the charger estimate.
   const charger={id:'line-power',type:'AC Charger',system_role:true,name:'Line Power charger',role:'Line Power charging',transport:'Board I/O',connection:'Board I/O',serial:'0,8,1,1',enabled:true}; // Bind the SSR charger to its saved board output.
   const ac={id:'ac-meter',type:'PZEM-016',name:'Line Power meter',role:'AC power monitoring',transport:'RS485',connection:'RS485',address:'board-rs485',modbus_unit_id:1,enabled:true}; // Keep AC measurement on its own first RS485 unit.
   const dc={id:'dc-meter',type:'PZEM-017',name:'Camper DC meter',role:'Camper DC loads',transport:'RS485',connection:'RS485',address:'board-rs485',modbus_unit_id:2,enabled:true}; // Keep DC measurement on its own second RS485 unit.
   equipment.settings={battery_monitor_id:'bank-meter',modular_devices:[ac,dc,cabinet,cabin,bank,charger]}; // Use simultaneous AC, DC and climate identities in one isolated fixture.
   equipment.state={environment_sensors:[{id:cabinet.id,role:'Cabinet',unit_id:3,fresh:true,temperature_c:21.5,humidity_pct:41.2},{id:cabin.id,role:'Cabin',unit_id:4,fresh:false,temperature_c:19.1,humidity_pct:48.8}],device_meters:[{id:bank.id,fresh:true,voltage_sense_v:13.1,current_a:9.2,power_w:120.52}],pzem_ac:[{id:ac.id,unit_id:1,fresh:true,voltage_v:121.4,current_a:1.33,power_w:161.3,energy_wh:4820,frequency_hz:60,power_factor:.99,alarm:false}],pzem_dc:[{id:dc.id,unit_id:2,fresh:true,power_w:35.4,voltage_v:13.1,current_a:2.7,energy_wh:74.2}],dc_load_meter:{fresh:true,load_power_w:35.4,voltage_sense_v:13.1,load_current_a:2.7},local_devices:[{id:charger.id,enabled:true,latch_on:true}],battery:{jbd:{fresh:false}},power_balance:{},ac_flow:{generator_running:false,ac_charger_enable_known:true,ac_charger_enabled:true,ac_charger_source_permitted:true,ats_fault:false,source_b_available:true,source_b_known:true,source_a_available:false,source_a_known:true,supplying_source:'line_power',ats_source:'line_power',ats_output_ac_valid:true,camper_dc_master_known:true,camper_dc_master_enabled:true},ats:{confirmed:'line_power',output_ac_valid:true},local_io:{}}; // Give each boundary only its own fresh sample and confirmed SSR feedback.
   equipment.stateLoadError=false;equipment.PREVIEW=false; // Exercise live guards, not preview power fallbacks.
   const cabinetSample=equipment.environmentSample(cabinet),cabinSample=equipment.environmentSample(cabin); // Resolve the same live climate path used by headings.
   assert.equal(cabinetSample.fresh,true);assert.match(cabinetSample.temperature,/21\.5/);assert.match(cabinetSample.humidity,/41\.2/); // A complete current response remains readable.
   assert.equal(cabinSample.fresh,false);assert.equal(cabinSample.temperature,'Unavailable');assert.equal(cabinSample.humidity,'Unavailable'); // A stale response cannot leak retained values into the live surface.
   const climate=equipment.trendsOptions().filter(option=>option.device==='cabinet-sensor'||option.device==='cabin-sensor');assert.deepEqual(Array.from(climate,option=>[option.device,option.metric]),[['cabinet-sensor','temperature_c'],['cabinet-sensor','humidity_pct'],['cabin-sensor','temperature_c'],['cabin-sensor','humidity_pct']]); // Temperature and humidity retain separate History identities for both rooms.
   assert.equal(equipment.configuredPzemAc().id,'ac-meter');assert.equal(equipment.pzemAcReading('ac-meter').unit_id,1);assert.equal(equipment.configuredDcLoad().id,'dc-meter');assert.equal(equipment.state.pzem_dc[0].unit_id,2); // AC unit 1 and DC unit 2 stay distinct from both JRTH units.
   const dcHistory=equipment.trendsOptions().filter(option=>option.device==='dc-meter');assert.deepEqual(Array.from(dcHistory,option=>option.metric),['load_voltage','load_current','load_power','energy_wh']); // The configured DC meter exposes all four recorded quantities under its own ID.
   const acHistory=equipment.trendsOptions().filter(option=>option.device==='ac-meter');assert.deepEqual(Array.from(acHistory,option=>option.metric),['voltage','current','power','energy_wh','frequency_hz','power_factor']); // AC selectors use the same keys written by the logger.
   const acPanel=equipment.equipmentDefinitions('loads').find(panel=>panel.id==='ac-meter_ac_meter');assert.deepEqual(Array.from(acPanel.options,option=>option.metric),['voltage','current','power','energy_wh','frequency_hz','power_factor']); // Equipment History keeps all AC detail quantities under one stable panel.
   let acDetail=null;equipment.showDeviceDetail=(title,body)=>{acDetail={title,body}};equipment.detail('ac-meter');assert.match(acDetail.body,/121\.4 V/);assert.match(acDetail.body,/161 W/); // The configured AC meter keeps its live detail readable without borrowing the DC sample.
   equipment.state.pzem_ac[0].fresh=false;equipment.detail('ac-meter');assert.match(acDetail.body,/Unavailable/);equipment.state.pzem_ac[0].fresh=true;equipment.detail('ac-meter'); // A stale AC response hides retained values and the fresh path remains recoverable.
   assert.equal(equipment.liveFlowWatts('line-power'),155.92);assert.equal(equipment.liveFlowWatts('loads'),35.4);assert.equal(equipment.chargerContribution('AC Charger').watts,155.92); // The charger supplies the 120.52 W bank input and 35.4 W DC loads once each.
   assert.ok(equipment.powerNodes().includes('data-device="line-power"'));assert.ok(equipment.powerNodes().includes('data-device="loads"'));assert.ok(!equipment.powerNodes().includes('data-device="dc-meter"')); // PZEM-017 is represented by the configured DC-load boundary, not duplicated as a second flow node.
   equipment.state.device_meters[0].fresh=false;assert.equal(equipment.liveFlowWatts('line-power'),null);equipment.state.dc_load_meter.fresh=false;assert.equal(equipment.liveFlowWatts('loads'),null); // An enable latch or stale retained meter never manufactures watts.
   const savedSettings=equipment.settings,savedState=equipment.state;equipment.settings={modular_devices:[cabinet,cabin]};equipment.state={...savedState,modular_devices:equipment.settings.modular_devices,device_meters:[],pzem_ac:[],pzem_dc:[],dc_load_meter:{fresh:false},local_devices:[],ac_flow:{...savedState.ac_flow,ac_charger_enable_known:false,ac_charger_enabled:null}}; // Remove every meter and SSR feedback while retaining only optional sensors.
   assert.equal(equipment.configuredPzemAc(),null);assert.equal(equipment.liveFlowWatts('loads'),null);assert.equal(equipment.chargerContribution('AC Charger'),null); // No meter or confirmed charger output may create a measurement or flow node.
   equipment.settings=savedSettings;equipment.state=savedState; // Restore the complete fixture before the wiring assertion.
   const dual={assignments_valid:true,transfer_design:'Dual contactor',inverter_do:1,inverter_contactor_do:2,line_power_contactor_do:3,camper_dc_do:4,fan_do:5,renogy_do:6,generator_do:0,spare_do:0,ac_charger_do:8};assert.equal(equipment.localChannelRole('outputs',7,dual),null);assert.equal(equipment.terminalOutputReading(7,dual).name,'Unassigned'); // RO7 remains unassigned until the furnace interface is actually commissioned.
   console.log('PASS: JRTH424 stale boundary, separate climate history metrics, conditional SSR/DC readings and unassigned RO7'); // Isolated browser-source regression only.
  }

  { // Load a completely separate document with only the persistent History store shared between visits.
   const store=new Map(),localStorage={getItem(k){return store.get(k)||null},setItem(k,v){store.set(k,v)}}; // Use isolated recording data.
   function visit(){const p={...context,localStorage,AbortController,structuredClone};vm.createContext(p);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),p);return p;} // Run the actual dashboard in each page.
   const first=visit(),pairs=[{device:'jbd',metric:'battery_voltage',unit:'V'},{device:'solar-source',metric:'charge_power',unit:'W'},{device:'ac-meter',metric:'power',unit:'W'},{device:'dc-meter',metric:'load_power',unit:'W'},{device:'cabinet-sensor',metric:'temperature_c',unit:'C'},{device:'cabin-sensor',metric:'humidity_pct',unit:'%'}]; // Prove persisted History stays scoped to AC, DC and each optional sensor identity.
   first.restoreDisplayHistory('same-card'); // Open a recording with no cached data.
   for(const pair of pairs)first.putDisplayHistory(first.displayHistoryKey('same-card',1000,2000,'plot',pair,pair.unit),[],Date.now()); // Empty, verified responses still cover their dates.
   first.persistDisplayHistory();const next=visit();next.restoreDisplayHistory('same-card'); // Clear all page-local variables by constructing a new context.
   for(const pair of pairs){ // Each independently keyed empty block must satisfy only its own dates.
    const query={pair,unit:pair.unit};assert.equal(JSON.stringify(next.reusePlotIntervals('same-card',query,1200,1500,false,[])),'[]'); // A contained day needs no duplicate request.
    assert.equal(JSON.stringify(next.reusePlotIntervals('same-card',query,500,2000,false,[])),'[[500,999]]'); // Only the uncovered prefix is missing from the wider period.
    assert.equal(JSON.stringify(next.reusePlotIntervals('other-card',query,1200,1500,false,[])),'[[1200,1500]]'); // A different recording cannot borrow an empty response.
   } // Check every configured equipment stream, including the two PZEM meters and both JRTH sensors.
   assert.equal(next.batteryChargeCompletionText({fresh:true,soc_pct:100},99),'Target reached'); // SOC alone establishes only the requested target.
   assert.equal(next.batteryChargeCompletionText({fresh:false,soc_pct:100},99),'Unavailable'); // Expired charge state provides no current evidence.
   console.log('PASS: cold document reuse of completed empty Battery and Solar periods, separate target and completion'); // Report real production function coverage.
  } // End independent access to one browser store.
   { // Exercise climate navigation on the assembled dashboard.
 const env={...context,Event};vm.createContext(env);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),env); // Keep all scenario state isolated from the loader context.
 env.PREVIEW=true;env.savedSettingsReady=true;env.settingsLoadError='';env.stateLoadError='';env.page='overview';
 const cabinet={id:'cabinet-sensor',type:'XY-MD02',name:'Cabinet sensor',role:'Cabinet',connection:'RS485',transport:'RS485',address:'board-rs485',modbus_unit_id:3,enabled:true}; // Cabinet owns fan temperature only.
 const cabin={id:'cabin-sensor',type:'XY-MD02',name:'Inside sensor',role:'Cabin',connection:'RS485',transport:'RS485',address:'board-rs485',modbus_unit_id:4,enabled:true}; // Cabin owns optional room demand.
 const battery={id:'jbd',type:'JBD',name:'Battery',role:'House battery',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:01',enabled:true}; // Supply only the dependency needed to keep the six-tab navigation complete.
 const solar={id:'solar',type:'SmartSolar30',name:'Solar charger',role:'Solar charging',connection:'Bluetooth LE',transport:'Bluetooth LE',address:'AA:BB:CC:DD:EE:02',enabled:true}; // Supply one charger for the Solar tab without testing its controls.
 const inverter={id:'inverter',type:'Inverter',name:'Inverter',role:'AC loads',connection:'Board I/O',transport:'Board I/O',address:'board',enabled:true,system_role:true}; // Keep the inverter detail reachable by its configured identity.
 const acCharger={id:'ac_charger',type:'AC Charger',name:'AC charger',role:'AC battery charging',connection:'Board I/O',transport:'Board I/O',address:'board',enabled:true,system_role:true}; // Keep the charger detail separate from transfer feedback.
 env.settings={modular_devices:[battery,solar,inverter,acCharger,cabinet,cabin],fan_do:5,fan_on_c:30,fan_off_c:24,furnace_mode:'auto',furnace_target_c:20,furnace_freeze_c:5,furnace_hysteresis_c:2,furnace_min_on_s:60,furnace_min_off_s:120};
 env.state={version:'v4.0.6',modular_devices:env.settings.modular_devices,local_io:{fan_do:5,fan_do_known:true,fan_command_on:false,fan_override:false,fan_sensor_name:'Cabinet sensor',fan_sensor_c:22.4,outputs:[]},environment_sensors:[{id:cabinet.id,role:'Cabinet',unit_id:3,fresh:true,temperature_c:22.4,humidity_pct:42},{id:cabin.id,role:'Cabin',unit_id:4,fresh:true,temperature_c:18.7,humidity_pct:51}],thermostat:{enabled:true,demand_available:true,heat_requested:true},battery:{jbd:{fresh:false}},controllers:[{id:solar.id,type:'SmartSolar30',name:solar.name,enabled:true}],solar_automation:{mode:'active',active_soc_target_pct:100},inverter_remote:{automatic:true,target_on:false,feedback_fresh:true,ac_present:false},ac_flow:{ats_source:'unknown',ats_output_ac_valid:null,source_a_available:null,source_b_available:null}};
 env.render=()=>{};env.notify=()=>{};env.navigateDashboard=()=>{};env.refresh=async()=>{};env.refreshPhoneStatus=()=>{};env.bindNetworkSettings=()=>{};env.bindHistoryControls=()=>{};env.loadSettings=async()=>{};env.q=()=>null;

 const tabIds=Array.from(env.pages(),page=>page.id);assert.deepEqual(tabIds,['overview','battery','controllers','history','controls','settings']); // All six destinations remain available with the installed equipment set.
 const quick=env.commandDeck();assert.match(quick,/Quick controls/);assert.doesNotMatch(quick,/data-command-target="fan"|data-fan-setup/); // No manual fan commands.
 const heading=env.sectionTitle('','Overview','');assert.match(heading,/environment-heading/);assert.match(heading,/Cabinet fan/);assert.doesNotMatch(heading,/\bCabin\b/);assert.match(heading,/18\.7/);assert.match(heading,/thermostat-flame/);assert.match(heading,/Heat requested/); // One compact status control leads to full thermostat details.
 assert.match(heading,/data-device="cabinet-sensor"/); // The fan indicator opens its assigned device directly.
 assert.doesNotMatch(heading,/data-device="cabin-sensor"/);assert.match(heading,/data-cabin-thermostat/); // The thermostat header has only its settings action, avoiding generic device-binding overwrite.
 assert.match(env.equipmentSettingsActions(cabin.id,cabin),/data-equipment-panel="cabin"/);assert.match(env.equipmentSettingsActions(cabinet.id,cabinet),/data-equipment-panel="temperature"/); // Named equipment sheets lead to their owning policy.

 let sheet=null;env.showDeviceDetail=(title,body)=>{sheet=env.devicePageState={title,body}};env.detail(cabin.id);assert.equal(sheet.title,'Thermostat');assert.match(sheet.body,/Humidity 51\.0%/);assert.match(sheet.body,/Heat requested/);assert.match(sheet.body,/data-climate-history/);assert.match(sheet.body,/furnace_do/);assert.doesNotMatch(sheet.body,/View history/i); // A room reading opens the real page, including controls and history.
 env.detail(cabinet.id);assert.match(sheet.body,/Fan output/);assert.match(sheet.body,/name="fan_on_c"/);assert.match(sheet.body,/name="fan_off_c"/);assert.doesNotMatch(sheet.body,/data-command-target="fan"/); // Only the cabinet sensor owns the automatic thresholds.
 assert.equal(env.cabinetTemperatureMax(),60); // Only the assigned XY-MD02 sets this limit.
 env.detail('battery');assert.match(sheet.title,/Battery/);assert.match(sheet.body,/Voltage/); // Battery detail remains reachable without exercising profile or charge-completion behavior.
 env.detail(inverter.id);assert.equal(sheet.title,'Inverter');assert.match(sheet.body,/DC input/); // Inverter detail uses its own configured identity and measured input section.
 const savedBoard=Object.assign({},inverter),savedWizard=env.hardwareWizard;env.settings.puh_monitor=true; // Reuse the normal configured Inverter page.
 env.loadHardwareRecord(inverter,false);assert.equal(env.hardwareWizard.inverter_model,'generic');assert.doesNotMatch(env.wizardConnectionFields(env.hardwareWizard),/setup_puh_peer/); // Generic requires no Bluetooth setup.
 inverter.address='puh:AA:BB:CC:DD:EE:03';inverter.serial='1,1,1,1';env.loadHardwareRecord(inverter,false); // Load the saved Bluetooth choice with unchanged wiring.
 const fields=env.wizardConnectionFields(env.hardwareWizard);assert.match(fields,/Renogy PUH/);assert.match(fields,/AA:BB:CC:DD:EE:03/);assert.match(fields,/setup_output_high/); // Use existing connection fields.
 assert.match(env.validateHardwareRecord('Inverter','Board I/O','puh:00:00:00:00:00:00','','','1,1,1,1',false,false),/address/);assert.equal(env.validateHardwareRecord('Inverter','Board I/O',inverter.address,'','','1,1,1,1',false,false),''); // Validate before saving.
 env.state.inverter_readings=[{id:'inverter',address:'AA:BB:CC:DD:EE:03',model:'RIV1220PU-126',status:'Connected',fresh:true,mode:5,load_w:235,ac_out_v:120,ac_out_a:2,battery_v:13.1,battery_a:null,temperature_c:31}]; // A supported PUH with one optional field absent.
 env.detail(inverter.id);assert.match(sheet.body,/PUH 2000 W/);assert.match(sheet.body,/AC output/);assert.match(sheet.body,/Not reported/);assert.doesNotMatch(sheet.body,/NaN|undefined/); // Render the model without faking a missing reading.
 assert.ok(env.equipmentDefinitions('inverter').some(p=>p.options.some(o=>o.device==='inverter'&&o.metric==='load_w'))); // Scope history to the selected unit.
 env.state.inverter_readings[0].address='AA:BB:CC:DD:EE:04';env.detail(inverter.id);assert.doesNotMatch(sheet.body,/PUH 2000 W/); // A replacement cannot borrow the previous model.
 delete inverter.serial;Object.assign(inverter,savedBoard);delete env.settings.puh_monitor;delete env.state.inverter_readings;env.hardwareWizard=savedWizard; // Restore this page fixture for the remaining device types.
 env.detail(acCharger.id);assert.equal(sheet.title,'AC charger');assert.match(sheet.body,/hardwareWizard/);assert.doesNotMatch(sheet.body,/Battery charging limits/); // Shared charging limits belong on Battery. // Charger detail stays separate from transfer and command surfaces.
 env.showTransferDetails();assert.match(sheet.body,/Supplying source/);assert.match(sheet.body,/Camper AC output/); // Transfer detail reports source and output feedback independently.
 env.state.environment_sensors[1].fresh=false;env.state.environment_sensors[1].temperature_c=4.2;env.state.environment_sensors[1].humidity_pct=99;const staleHeading=env.sectionTitle('','Overview','');assert.match(staleHeading,/Unavailable/);assert.match(staleHeading,/data-cabin-thermostat/);assert.doesNotMatch(staleHeading,/4\.2/);assert.doesNotMatch(staleHeading,/99(?:\.0)?%/); // Stale measurements remain inspectable but cannot appear current or create demand.
 env.state.environment_sensors[1].fresh=true;env.state.thermostat.demand_available=false;const noDemand=env.cabinThermostatState();assert.equal(noDemand.demand_available,false);assert.equal(noDemand.heat_requested,false);assert.match(env.cabinCurrentRows(noDemand),/unavailable/i);assert.doesNotMatch(env.cabinThermostatIndicator(),/thermostat-flame/); // Missing demand is distinct from an observed Off request.

 const cabinMarkup=env.equipmentPolicyFields('cabin',env.settings);for(const name of ['furnace_mode','furnace_target_c','furnace_freeze_c','furnace_hysteresis_c','furnace_min_on_s','furnace_min_off_s'])assert.match(cabinMarkup,new RegExp('name="'+name+'"'));assert.match(cabinMarkup,/value="off"/);assert.match(cabinMarkup,/value="auto"/);assert.match(cabinMarkup,/value="freeze"/);assert.match(cabinMarkup,/data-cabin-range/);assert.match(cabinMarkup,/data-cabin-step="-0\.5"/);assert.match(cabinMarkup,/data-cabin-step="0\.5"/); // The real thermostat editor contains policy, slider and fine adjustment fields.
 env.state.thermostat.enabled=true;assert.equal(env.validateCabinProfile({furnace_mode:'off'}),'');assert.equal(env.validateCabinProfile({furnace_mode:'auto',furnace_target_c:20,furnace_freeze_c:5,furnace_hysteresis_c:2,furnace_min_on_s:60,furnace_min_off_s:120}),'');assert.equal(env.validateCabinProfile({furnace_mode:'freeze',furnace_target_c:20,furnace_freeze_c:5,furnace_hysteresis_c:2,furnace_min_on_s:60,furnace_min_off_s:120}),''); // Off, Auto and Freeze remain separate valid policy modes.
 env.state.thermostat.enabled=false;assert.equal(env.validateCabinProfile({furnace_mode:'off'}),'');assert.match(env.validateCabinProfile({furnace_mode:'auto',furnace_target_c:20,furnace_freeze_c:5,furnace_hysteresis_c:2,furnace_min_on_s:60,furnace_min_off_s:120}),/No furnace output/); // An absent actuator permits safe Off setup but blocks heat demand.

 const target={value:'20.0',validity:{valid:true},type:'number',name:'furnace_target_c',dataset:{},listeners:{},addEventListener(type,handler){this.listeners[type]=handler},dispatchEvent(event){if(this.listeners[event.type])this.listeners[event.type](event)}};const mode={value:'auto',options:[{value:'off',disabled:false},{value:'auto',disabled:false},{value:'freeze',disabled:false}]};const range={min:'10',max:'30',step:'0.5',value:'',hidden:true,oninput:null};const minus={dataset:{cabinStep:'-0.5'},disabled:false,onclick:null};const plus={dataset:{cabinStep:'0.5'},disabled:false,onclick:null};const submit={disabled:false};const form={elements:{furnace_target_c:target,furnace_mode:mode},querySelector(selector){return selector==='[data-cabin-range]'?range:selector==='button[type=submit]'?submit:null},querySelectorAll(selector){return selector==='[data-cabin-step]'?[minus,plus]:[]}}; // Model only the native controls consumed by the production binder.
 assert.match(cabinMarkup,/name="furnace_target_c"[^>]+min="10" max="30" step="0\.5"/); // Typing and dragging share a comfort range.
 assert.match(cabinMarkup,/name="furnace_freeze_c"[^>]+min="3" max="10" step="0\.5"/); // The frost target stays independently adjustable.
 assert.match(cabinMarkup,/type="range" min="10" max="30" step="0\.5"/); // Catch drift between the slider and the number field.
 env.state.thermostat.enabled=true;env.bindCabinTarget(form);assert.equal(range.value,'20.0'); // Start from the displayed setting.
 plus.onclick();assert.equal(target.value,'20.5');minus.onclick();assert.equal(target.value,'20.0'); // One half degree per tap.
 range.value='21.5';range.oninput();assert.equal(target.value,'21.5'); // Dragging uses the same scale.
 env.state.environment_sensors[1].fresh=false;range.value='19.5';range.oninput();assert.equal(target.value,'19.5'); // A stale reading does not change the selected target.
 range.value='10';range.oninput();assert.equal(target.value,'10.0');assert.equal(minus.disabled,true);assert.equal(plus.disabled,false); // Stop at the low end.
 range.value='30';range.oninput();assert.equal(target.value,'30.0');assert.equal(plus.disabled,true);assert.equal(minus.disabled,false); // Stop at the high end.
 target.value='';target.dispatchEvent({type:'input'});assert.equal(target.value,'');assert.equal(range.value,'20.0'); // The midpoint is not a saved target.
 minus.onclick();assert.equal(target.value,'19.5'); // First use works without typing a temperature.

 const cabinButton={dataset:{},onclick:null,tagName:'BUTTON'};const genericDevice={dataset:{device:'cabinet-sensor'},onclick:null,tagName:'BUTTON'};let destination='';env.openEquipmentSettings=(key)=>{destination=key};env.detail=()=>{destination='detail'};env.document={...env.document,querySelector(){return null},querySelectorAll(selector){if(selector==='[data-cabin-thermostat]')return[cabinButton];if(selector==='[data-device]')return[genericDevice];return[]}};env.bindDynamic();cabinButton.onclick();assert.equal(destination,'cabin'); // Generic device binding cannot replace the thermostat settings action in the staged template.
 env.settings.modular_devices=env.state.modular_devices=[battery,solar];assert.match(env.environmentHeading(),/data-cabin-thermostat/);assert.doesNotMatch(env.environmentHeading(),/thermostat-flame|Cabinet fan/); // No invented reading, but the setup route stays reachable.
 const available=env.createPlotHistorySampler([{device:'PZEM-016',metric:'power_factor'},{device:'TriStar60',metric:'pv_voltage'}],1798338805,1798339105,'plot'); // Exercise both signals in a single response.
 const block='P,0,1798338805,1798338805,1798338805,1798338805,300,0,0,0,0,1,0,\n'; // Power factor carries no unit.
 available.push(block+'P,1,1798338805,1798338805,1798338805,1798338805,300,1.4392,1.4392,1.4392,1.4392,1,0,V\n');assert.deepEqual(Array.from(available.result(),p=>p.unit),['','V']); // A following solar series remains readable.
 assert.throws(()=>env.createPlotHistorySampler([{device:'TriStar60',metric:'pv_voltage'}],1798338805,1798339105,'plot').push(block),/Invalid plot/); // Dimensioned samples still require their unit.
 const payload={battery_chemistry:'lifepo4'},bank={battery_chemistry:'lifepo4',bank_profile_kind:'lifepo4'},formBank={elements:{}}; // Exercise setup without manufacturer defaults.
 for(const [key,value] of Object.entries({max_v:14.5,resume_v:13.5,absorption_v:14.3,float_v:13.6,mv_c:0,charged_v:14.1,tail_a:5,seconds:60,days:30}))formBank.elements['bank_profile_'+key]={value:String(value)}; // Test-only reference values.
 assert.equal(env.profileSubmission(formBank,payload,bank),'');assert.equal(payload.bank_profile_kind,'lifepo4');assert.equal(payload.bank_profile_tail_a,5);assert.equal(env.bankCeiling({...payload,battery_charge_max_v:14.4}),14.4); // Use the tighter limit.
 assert.match(env.profileSubmission(formBank,{battery_chemistry:'agm'},bank),/current profile/);assert.doesNotMatch(env.manufacturerFields({battery_chemistry:'agm',bank_profile_kind:'agm'}),/bank_profile_days/); // Do not leak lithium policy to lead acid.
 console.log('PASS: six tabs, Quick Controls, equipment navigation, optional climate header, stale demand, thermostat policy and fine adjustment'); // Software-only private scenario; no equipment was contacted.
  } // End the optional instrument scenario.
}
