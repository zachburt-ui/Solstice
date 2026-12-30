/* Run renderer checks, or serve the isolated browser preview with --serve-preview. */
const fs = require('node:fs');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const path = require('node:path');
const runtimeChecks=[]; // Run shared-VM asynchronous fixtures only after synchronous setup completes.

if (['--measure-dashboard','--check-overview-layout','--check-controls-layout','--check-mint-contrast','--check-router-phone','--check-solar-flow'].includes(process.argv[2])) { // Use the installed dashboard through a clean Edge session.
  measureDashboard(process.argv[3]).catch(error => { console.error(error.message); process.exitCode=1; }); // Report a missing visible result as a failed run.
  return; // Preview-only renderer tests have no part in measured startup.
}

async function measureDashboard(address) { // Correlate one cold browser interaction with the installed controller's Health counters.
  const childProcess=require('node:child_process'),os=require('node:os'),{once}=require('node:events'); // Use the laptop's installed Edge and Node runtime.
  const url=new URL(address); // Require an explicit origin so LAN and VPN runs cannot be confused.
  if (!['http:','https:'].includes(url.protocol)||url.pathname!=='/'||url.search||url.hash||url.username||url.password) throw Error('Supply the dashboard root URL, including its actual port.'); // Keep credentials and unrelated routes out of evidence.
  const http=require(url.protocol==='https:'?'node:https':'node:http'); // Use the same origin for the flanking Health observations.
  async function health() { // Retain only boot, firmware, route and dashboard-write measurements.
    return new Promise((resolve,reject)=>{ // Capture the local address on a real connection to this collector's target.
      const req=http.get(new URL('/api/v1/health?format=json',url),{agent:false},res=>{ // Allow no cross-origin redirects.
        const local=res.socket.localAddress,parts=[]; // Never log the entire engineering response.
        res.on('data',chunk=>parts.push(chunk)); res.on('error',reject); // Collect this one bounded controller response.
        res.on('end',()=>{try{if(res.statusCode!==200)throw Error('Health HTTP '+res.statusCode);const h=JSON.parse(Buffer.concat(parts));resolve({local,version:h.version,boot:h.boot_id,write:h.page_writes?.local_or_other,overview:h.page_writes?.overview_recent??[]});}catch(e){reject(e);}}); // Read the deployed schema without assuming a write was already recorded.
      }); // The Health request uses a separate connection from the browser.
      req.setTimeout(12000,()=>req.destroy(Error('Health request timed out')));req.on('error',reject); // Bound a failed relay independently of Edge.
    }); // Finish the Health capture.
  } // End the controller-side sample.
  const before=await health(),exe=path.join(process.env['ProgramFiles(x86)'],'Microsoft','Edge','Application','msedge.exe'); // Verify management access before creating a disposable profile.
  fs.accessSync(exe,fs.constants.X_OK); // Fail clearly if the installed browser is unavailable.
  const profile=fs.mkdtempSync(path.join(os.tmpdir(),'solstice-speed-')),pending=new Map(); // Each run starts with empty caches and storage.
  const edge=childProcess.spawn(exe,['--headless=new','--no-first-run','--disable-extensions','--disable-background-networking','--remote-debugging-pipe','--user-data-dir='+profile,'about:blank'],{windowsHide:true,stdio:['ignore','ignore','ignore','pipe','pipe']}); // Keep the owner's open browser untouched.
  const exited=once(edge,'exit').catch(()=>{});let serial=0,buffer='',session,asset={},stage='starting Edge'; // Label errors with the interaction that failed.
  edge.stdio[4].setEncoding('utf8'); // Preserve multibyte characters split between pipe reads.
  edge.stdio[4].on('data',chunk=>{buffer+=chunk;let at;while((at=buffer.indexOf('\0'))>=0){ // Parse Edge's null-terminated DevTools protocol.
    const m=JSON.parse(buffer.slice(0,at));buffer=buffer.slice(at+1); // Remove each complete message exactly once.
    if(m.sessionId===session&&m.method==='Network.responseReceived'&&m.params.type==='Document'&&m.params.response.url===url.href){ // Identify the main page itself.
      const h=Object.fromEntries(Object.entries(m.params.response.headers).map(([k,v])=>[k.toLowerCase(),v]));asset={etag:h.etag,encoding:h['content-encoding'],source:h['x-solstice-ui'],status:m.params.response.status,transfer_id:h['x-solstice-page-write-id']??null,server_timing:h['server-timing']??null,content_length:Number(h['content-length']),remote_ip:m.params.response.remoteIPAddress,remote_port:m.params.response.remotePort}; // Exclude unrelated or private headers.
    } // End main-response identification.
    const p=pending.get(m.id);if(p){pending.delete(m.id);clearTimeout(p.timer);if(m.error)p.reject(Error(m.error.message));else p.resolve(m.result);} // Deliver only the matching command.
  }}); // End the CDP reader.
  function request(method,params={},sid=session){return new Promise((resolve,reject)=>{ // Bound every browser command, including visible-state waits.
    const id=++serial,timer=setTimeout(()=>{pending.delete(id);reject(Error(method+' timed out'));},45000); // Control stalled or failed browser interactions.
    pending.set(id,{resolve,reject,timer});edge.stdio[3].write(JSON.stringify({id,method,params,sessionId:sid})+'\0'); // Send on this private pipe only.
  });} // End one CDP command.
  const evaluate=async expression=>{const {result,exceptionDetails}=await request('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(exceptionDetails)throw Error(exceptionDetails.exception?.description||exceptionDetails.text);return result.value;}; // Propagate browser-side exceptions to the evidence collector.
  const waitFor=(condition,action)=>evaluate(`new Promise((resolve,reject)=>{const deadline=performance.now()+30000;function check(){if(${condition}){resolve(${action});return}if(performance.now()>deadline){reject(Error('Visible result timed out'));return}requestAnimationFrame(check)}check()})`); // Resolve on the first available display frame.
  try { // Always release this run's browser and temporary files.
    const {targetId}=await request('Target.createTarget',{url:'about:blank'});({sessionId:session}=await request('Target.attachToTarget',{targetId,flatten:true})); // Select the new tab without navigating any other window.
    await request('Page.enable');await request('Network.enable');await request('Network.setCacheDisabled',{cacheDisabled:true}); // Capture the actual fresh response.
    await request('Emulation.setDeviceMetricsOverride',{width:1536,height:864,deviceScaleFactor:1,mobile:false}); // Keep the desktop breakpoint stable across releases.
    const browser=(await request('Browser.getVersion')).product;stage='first live Overview';await request('Page.navigate',{url:url.href}); // Start at the dashboard root with no priming tab.
    const overview=await waitFor("window.hasLiveDashboardState && document.querySelector('#app .page-heading h1')?.textContent==='Power flow' && (!configuredBattery() || document.querySelector('.energy-now .reserve-gauge b')?.textContent.includes('%'))",'performance.now()'); // Require live readings when a pack is installed.
    if(process.argv[2]==='--check-solar-flow'){ // Measure the installed wire endpoints and exercise Solar on both layouts.
      const results=[]; // Retain the rendered ports and actual charger list.
      for(const width of [390,1536]){ // Exercise the phone stack and the wide laptop layout.
        await request('Emulation.setDeviceMetricsOverride',{width,height:width===390?844:864,deviceScaleFactor:1,mobile:width===390}); // Set a real viewport before collecting positions.
        await evaluate("document.querySelector('#nav [data-page=overview]').click()"); // Start at the actual power flow.
        const ports=await waitFor("document.querySelectorAll('.ac-source-nodes [data-ac-kind] .object').length===2","(()=>{const p=Array.from(document.querySelectorAll('.ac-source-nodes [data-ac-kind] .object'),n=>{const r=n.getBoundingClientRect();return {x:r.right,y:r.top+r.height/2}});const j=document.querySelector('.ac-flow-switch .junction-mark').getBoundingClientRect(),m=acSourceBMerge(p.map(from=>({from})),{x:j.left,y:j.top+j.height/2});return {p,m}})()"); // Use the same source ports and merge function as the wire renderer.
        assert.ok(Math.abs(ports.p[0].x-ports.p[1].x)<=1&&ports.p[1].y>ports.p[0].y&&Math.abs(ports.p[0].y+ports.p[1].y-2*ports.m.y)<=1,'Mirrored line and generator ports at '+width+': '+JSON.stringify(ports)); // One CSS pixel allows rounding.
        ports.alignment=await evaluate("(()=>{drawEnergy();const centre=s=>{const r=document.querySelector(s).getBoundingClientRect();return r.top+r.height/2},mid=(centre('[data-ac-kind=line_power] .object')+centre('[data-ac-kind=generator] .object'))/2;return {switchOffset:centre('.ac-flow-switch .junction-mark')-mid,loadOffset:centre('[data-ac-kind=load] .object')-mid}})()"); // Measure icon centres after the layout settles.
        assert.ok(Math.abs(ports.alignment.switchOffset)<.5&&Math.abs(ports.alignment.loadOffset)<.5,'AC centreline at '+width+': '+JSON.stringify(ports.alignment)); // Captions must not move either icon off its wire.
        ports.details=await evaluate("Array.from(document.querySelectorAll('#busboard [data-transfer-details]'),el=>{el.click();const title=document.querySelector('#modal.open #deviceDetailTitle')?.textContent;closeDeviceDetail();return title})"); // Open every read-only entry without issuing a source command.
        assert.ok(ports.details.length>=2&&ports.details.every(title=>title==='AC transfer switch'),'Each transfer link opens its own report'); // Include the junction even when Line Power appears first.
        await evaluate("document.querySelector('#nav [data-page=controllers]').click()"); // Open Solar using normal navigation.
        const solar=await waitFor("document.querySelector('.solar-workspace .solar-summary')","(()=>({rows:Array.from(document.querySelectorAll('.solar-summary'),n=>n.innerText),overflow:document.documentElement.scrollWidth-innerWidth,heading:document.querySelector('.solar-lead').innerText}))()"); // Retain the real numbers and actual page width.
        assert.ok(solar.overflow<=1&&solar.rows.length>0,'Solar should fit the viewport'); // Keep all configured chargers reachable on mobile.
        await evaluate("document.querySelector('[data-solar-history]').click()"); // Use the visible shortcut without changing any control setting.
        await waitFor("document.querySelector('#historySolarScope')?.value==='all' && historyTab==='daily'","true"); // Verify the daily view opens with all chargers selected.
        results.push({width,ports,solar}); // Retain both installed layouts.
      } // End the viewport checks.
      console.log(JSON.stringify({browser,source:before.local,asset:asset.etag,results}));return; // No hardware commands were issued.
    } // End installed Solar and branch check.
    if(process.argv[2]==='--check-router-phone'){ // Open the router accessory using the normal dashboard links.
      await waitFor("document.querySelector('.flow-accessories [data-phone-open]:not([hidden]) [data-phone-brief]')?.textContent.includes('%')","true"); // Require a fresh connected phone for this installation check.
      for(const width of [390,1536]){ // Verify that the phone and controller stay individually reachable when the header wraps.
        await request('Emulation.setDeviceMetricsOverride',{width,height:width===390?844:700,deviceScaleFactor:1,mobile:width===390}); // Exercise the normal phone and laptop layouts.
        const accessible=await evaluate("new Promise(resolve=>requestAnimationFrame(()=>{const group=document.querySelector('.flow-accessories'),phone=group.querySelector('[data-phone-open]').getBoundingClientRect(),board=group.querySelector('[data-device=system]').getBoundingClientRect();resolve(phone.width>0&&phone.height>=44&&phone.left>=0&&phone.right<=innerWidth&&(phone.left>=board.right-1||phone.top>=board.bottom-1))}))"); // Compare the actual separate tap rectangles.
        assert.ok(accessible,'Phone accessory should fit beside the controller at '+width); // Preserve one-tap access without overlapping either target.
      } // End responsive accessory checks.
      const phone=await evaluate("(()=>{const link=document.querySelector('[data-phone-open]');const group=link.parentElement;const label=link.innerText;link.click();return {label,besideController:!!group.querySelector('[data-device=system]'),title:document.querySelector('#deviceDetailTitle')?.textContent,rows:document.querySelector('[data-phone-sheet]')?.innerText,sampled_at:phoneSample.sampled_at}})()"); // Read what the owner can see from Overview.
      assert.ok(phone.besideController&&phone.title==='iPhone'&&phone.rows.includes('Battery cycles')&&phone.rows.includes('USB link rate'),'Phone sheet should show the connected phone beside the controller'); // Validate real telemetry and placement.
      await evaluate("closeDeviceDetail();document.querySelector('#nav [data-page=settings]').click()"); // Close the sheet and inspect the corresponding read-only settings group.
      await waitFor("document.querySelector('[data-phone-network]:not([hidden]) [data-phone-network-rows]')?.innerText.includes('Battery cycles')","true"); // Require independently rendered Network rows.
      console.log(JSON.stringify({browser,source:before.local,asset:asset.etag,phone,network:true}));return; // Save the live result without collecting phone identifiers.
    } // End router accessory check.
    if(process.argv[2]==='--check-mint-contrast'){ // Measure painted control colors without sending commands or changing saved appearance.
      await evaluate("document.querySelector('#nav [data-page=controls]').click()"); // Use the installed Controls tab and its normal selected relay buttons.
      await waitFor("document.querySelector('.controls-workspace .overview-action.selected')","true"); // Require real reported relay state.
      const samples=[]; // Compare both supported appearances using the same installed stylesheet and snapshot.
      for(const theme of ['dark','light']){ // Use the private browser document only.
        const rows=await evaluate(`(()=>{document.documentElement.dataset.theme=${JSON.stringify(theme)};const rows=[];const get=(node,pseudo)=>getComputedStyle(node,pseudo);const add=(name,fg,bg)=>rows.push({name,fg,bg});const workspace=document.querySelector('.controls-workspace');const chosen=workspace.querySelector('.overview-action.selected:not(:disabled)')||workspace.querySelector('.overview-action.selected');add('Selected relay',get(chosen).color,get(chosen,'::before').backgroundColor);const locked=chosen.cloneNode(true);locked.disabled=true;chosen.after(locked);add('Locked selected relay',get(locked).color,get(locked,'::before').backgroundColor);locked.remove();const track=workspace.querySelector('[role=switch][aria-checked=true]:not(:disabled) .quick-switch-track');if(track)add('Enabled switch thumb',get(track,'::before').backgroundColor,get(track).backgroundColor);const demo=document.createElement('div');demo.innerHTML='<div class="settings-save"><button class="action primary">Save</button></div><div class="history-ranges"><button class="on">30 days</button></div><label class="row"><input type="checkbox" checked></label>';document.querySelector('#app').append(demo);for(const [selector,name] of [['.action','Settings save'],['.history-ranges button','History period']]){const style=get(demo.querySelector(selector));add(name,style.color,style.backgroundColor)}const box=demo.querySelector('input');add('Settings switch thumb',get(box,'::before').backgroundColor,get(box).backgroundColor);demo.remove();return rows})()`); // Sample a real relay and switch plus isolated representatives of the shared selectors.
        for(const row of rows){ // Evaluate color luminance from the browser-resolved sRGB pair.
          const luminance=css=>{const rgb=css.match(/[\d.]+/g).slice(0,3).map(x=>Number(x)/255).map(x=>x<=.04045?x/12.92:((x+.055)/1.055)**2.4);return .2126*rgb[0]+.7152*rgb[1]+.0722*rgb[2]}; // Convert sRGB to linear light before weighting.
          const a=luminance(row.fg),b=luminance(row.bg);samples.push({theme,...row,ratio:+((Math.max(a,b)+.05)/(Math.min(a,b)+.05)).toFixed(2)}); // Preserve actual color values and ratios in the acceptance record.
        } // End appearance samples.
      } // End both dashboard appearances.
      console.log(JSON.stringify({browser,source:before.local,version:before.version,asset:asset.etag,samples})); // Keep failures measurable as well as successful publication.
      assert.ok(samples.every(s=>s.ratio>=7),'Mint controls must reach a 7:1 ratio');return; // Check the contrast requested for this dashboard.
    } // End the targeted contrast check.
    if(process.argv[2]==='--check-overview-layout'){ // Compare the visible edges in the installed Overview at known problem widths.
      const samples=[]; // Keep the actual coordinates for each viewport in the commissioning record.
      for(const width of [1536,1280,820,390]){ // Exercise laptop, tablet and phone column placement.
        await request('Emulation.setDeviceMetricsOverride',{width,height:width===390?844:width===1536?700:width===1280?720:900,deviceScaleFactor:1,mobile:width===390}); // Resize the same live document.
        await evaluate("new Promise(resolve=>requestAnimationFrame(()=>requestAnimationFrame(resolve)))"); // Allow the responsive grid to settle.
        const boxes=await evaluate(`(()=>{const box=s=>{const el=document.querySelector(s);if(!el)return null;const {left,right,top,bottom}=el.getBoundingClientRect();return {left,right,top,bottom}};return {pageHeight:document.documentElement.scrollHeight,viewportHeight:innerHeight,now:box('.energy-now'),today:box('.overview-energy'),map:box('.flow-home'),board:box('#busboard'),title:box('.page-heading'),quick:box('.overview-quick'),overflow:document.documentElement.scrollWidth-document.documentElement.clientWidth}})()`); // Measure visible cards instead of inferring layout from CSS.
        const equalEdges=(a,b)=>Math.max(Math.abs(a.left-b.left),Math.abs(a.right-b.right)); // Measure the worse edge in CSS pixels.
        assert.ok(boxes.now&&boxes.map&&boxes.quick,'Expected the installed camper Overview'); // A loading screen cannot pass.
        let offset=0; // Record the largest displacement for this viewport.
        assert.ok(boxes.board&&equalEdges(boxes.map,boxes.board)<=3,'The diagram must use its whole column'); // Catch a nested panel inheriting a narrow width.
        if(width<=720){ // Each available card must use the same full mobile column.
          const cards=[boxes.map,boxes.quick,boxes.now,boxes.today].filter(Boolean); // Follow the diagram-first order on narrow screens. // Optional equipment can be absent.
          for(const [i,card] of cards.entries()){offset=Math.max(offset,equalEdges(boxes.now,card));if(i)assert.ok(cards[i-1].bottom<=card.top+1,'Mobile cards overlap');} // Verify horizontal alignment and reading order.
        }else if(width>=1080){ // The shared heading sits over the three desktop columns.
          offset=boxes.today?equalEdges(boxes.now,boxes.today):0; // Align both energy cards.
          offset=Math.max(offset,Math.abs(boxes.title.left-boxes.now.left),Math.abs(boxes.title.right-boxes.quick.right),Math.abs(boxes.now.top-boxes.map.top),Math.abs(boxes.quick.top-boxes.map.top),Math.abs(boxes.quick.bottom-boxes.map.bottom)); // Require the heading to span the full dashboard.
          assert.ok(boxes.title.bottom<=boxes.map.top,'The landscape overlaps Power flow'); // Keep the diagram clear of the page heading.
          assert.ok(boxes.now.right<boxes.map.left&&boxes.map.right<boxes.quick.left,'Summary, map and controls need separate columns');assert.ok(boxes.pageHeight<=boxes.viewportHeight+1,'The installed laptop Overview requires scrolling'); // Keep a clear gutter between live equipment and controls.
        }else{ // The narrower tablet retains summary and equipment rows on shared tracks.
          offset=equalEdges(boxes.now,boxes.map);if(boxes.today)offset=Math.max(offset,equalEdges(boxes.today,boxes.quick)); // Compare the actual card boundaries.
        } // End breakpoint-specific measurement.
        assert.ok(offset<=1&&boxes.overflow<=0,'Overview alignment at '+width+' px: '+JSON.stringify(boxes)); // One CSS pixel accommodates rounding.
        samples.push({width,maximum_edge_offset_px:offset,boxes}); // Retain the successful measurement.
      } // End viewport measurements.
      console.log(JSON.stringify({url:url.href,browser,source:before.local,asset:asset.etag,samples}));return; // Finish without navigating away or touching controls.
    } // End the focused layout regression check.
    if(process.argv[2]==='--check-controls-layout'){ // Check the actual Controls cards and the text beside their switches.
      await evaluate("document.querySelector('#nav [data-page=controls]').click()"); // Navigate through the normal tab without operating equipment.
        await waitFor("document.querySelector('.command-lists .quick-item')",'true'); // Wait for the installed equipment rather than a retired card grid.
      const sizes=[]; // Retain the geometry from this browser and route.
      for(const width of [1536,820,390]){ // Check each equipment-grid breakpoint.
        await request('Emulation.setDeviceMetricsOverride',{width,height:844,deviceScaleFactor:1,mobile:width===390}); // Resize the page without altering a device.
        const groups=await evaluate(`Array.from(document.querySelectorAll('.command-lists > *'),grid=>Array.from(grid.querySelectorAll('.quick-item'),card=>{ // Inspect command rows in each group.
          const rect=el=>{const {top,left,right,bottom}=el.getBoundingClientRect();return {top,left,right,bottom}}; // Preserve fractional track sizes.
          const switches=Array.from(card.querySelectorAll('button[role=switch]'),sw=>({box:rect(sw.querySelector('.quick-switch-track')||sw),label:rect(sw.closest('.quick-ownership-row')?.querySelector('span')||sw)})); // Measure the actual track rather than its expanded hit area.
          return {name:(card.querySelector('h3,strong')||card).textContent.slice(0,40),box:rect(card),switches}; // Rows can have their names in a shared heading.
        }))`); // End measurements in the browser.
        assert.ok(groups.length>0,'at least one configured command group is visible'); // Empty controls are not layout proof.
        const aligned=(a,b)=>Math.abs(a-b)<=1; // Allow pixel rounding.
        const overlaps=(a,b)=>Math.min(a.right,b.right)-Math.max(a.left,b.left)>.5&&Math.min(a.bottom,b.bottom)-Math.max(a.top,b.top)>.5; // Exclude touching edges.
        for(const group of groups)for(const [i,card] of group.entries()){ // Check rows, columns and label hit areas separately.
          if(i)assert.ok(!overlaps(group[i-1].box,card.box),card.name+' overlaps its previous command at '+width); // A stacked row needs independent space.
          for(const sw of card.switches){ // Compare real rendered controls against Overview.
            assert.ok(aligned(sw.box.right-sw.box.left,51)&&aligned(sw.box.bottom-sw.box.top,31),card.name+' switch size at '+width); // A track can have a larger hit area.
            assert.ok(!card.switches.some(other=>other!==sw&&overlaps(other.box,sw.box)),card.name+' switches overlap'); // Source selectors must remain independently reachable.
          } // Only renderable commands contribute geometry.
        } // End each installed card.
        sizes.push({width,groups}); // Retain the same measurements used for the assertions.
      } // End responsive Controls layout.
      console.log(JSON.stringify({url:url.href,browser,source:before.local,asset:asset.etag,sizes}));return; // Leave the normal timing workflow untouched.
    } // End the targeted Controls regression.
    const nav=await evaluate("(()=>{const b=document.querySelector('#nav [data-page=history]'),r=b.getBoundingClientRect(),x=r.left+r.width/2,y=r.top+r.height/2;if(!b.contains(document.elementFromPoint(x,y)))throw Error('History tab is covered');b.addEventListener('click',()=>performance.mark('solstice-capture-history-click'),{once:true,capture:true});return{x,y}})()"); // Measure a physical click on the visible tab.
    stage='first selectable History day';await request('Input.dispatchMouseEvent',{type:'mousePressed',...nav,button:'left',clickCount:1});await request('Input.dispatchMouseEvent',{type:'mouseReleased',...nav,button:'left',clickCount:1}); // Use the installed desktop interaction.
    const history=await waitFor("document.querySelector('#app .page-heading h1')?.textContent==='History' && document.querySelector('[data-history-day]')?.getClientRects().length","performance.now()-performance.getEntriesByName('solstice-capture-history-click')[0].startTime"); // End on a visible day with the default cold History selection.
    const timings=await evaluate(`(()=>{ // Collect absolute browser timestamps from the same navigation clock.
      const n=performance.getEntriesByType('navigation')[0],round=Math.round;
      const fields=x=>({start_ms:round(x.startTime),request_start_ms:round(x.requestStart),response_start_ms:round(x.responseStart),response_end_ms:round(x.responseEnd),queue_to_request_ms:round(x.requestStart-x.fetchStart),wait_ms:round(x.responseStart-x.requestStart),body_ms:round(x.responseEnd-x.responseStart),encoded_bytes:x.encodedBodySize,decoded_bytes:x.decodedBodySize,server:x.serverTiming.map(y=>({name:y.name,duration_ms:y.duration,description:y.description}))});
      const resourcePath=value=>{const u=new URL(value),p=new URLSearchParams();for(const key of ['overview_state','view','format','days'])if(u.searchParams.has(key))p.set(key,u.searchParams.get(key));return u.pathname+(p.size?'?'+p.toString():'')}; // Identify the actual requested chart and period.
      const requests=performance.getEntriesByType('resource').filter(x=>/overview_state|api\\/v1\\/(snapshot|settings|history\\/daily)/.test(x.name)).map(x=>({path:resourcePath(x.name),...fields(x)}));
      return{...fields(n),ttfb_ms:round(n.responseStart-n.startTime),download_ms:round(n.responseEnd-n.responseStart),dom_ready_ms:round(n.domContentLoadedEventEnd),first_contentful_paint_ms:performance.getEntriesByName('first-contentful-paint')[0]?.startTime??null,requests};
    })()`); // Browser download and controller writing may overlap.
    stage='matching controller write';const after=await health(),w=after.write??{}; // Read only after the visible result is present.
    const sameBoot=Boolean(before.boot&&before.boot===after.boot&&before.local===after.local); // Exclude reboots and changes to the Health route.
    const sameBody=asset.status===200&&asset.source==='sd'&&w.all_bytes_offered&&w.offered_bytes===timings.encoded_bytes&&asset.content_length===timings.encoded_bytes&&w.compressed===(asset.encoding==='gzip'); // Require the exact complete response representation.
    const matched=Boolean(sameBoot&&sameBody&&asset.transfer_id!=null&&String(w.transfer_id)===asset.transfer_id); // Other viewers may overwrite Health after the measured response.
    const attribution=matched?'exact':asset.transfer_id==null?'no response ID':'unmatched'; // Never present an older firmware's count-based inference as an identified write.
    const first=timings.requests.find(x=>x.path==='/?overview_state=1'),tag=first?.server.find(x=>x.name==='overview_transfer')?.description; // The parallel live-state request has an independent transfer and wire size.
    const sample=sameBoot&&tag?.startsWith('id=')?after.overview.find(x=>String(x.transfer_id)===tag.slice(3)&&x.bytes===first.encoded_bytes):null; // Never attribute an evicted, truncated or replaced compact response.
    const routeCommand="(Get-NetIPAddress -AddressFamily IPv4 -IPAddress $env:SOLSTICE_CAPTURE_IP -ErrorAction Stop).InterfaceAlias"; // Resolve the observed connection without changing laptop routing.
    const adapter=childProcess.spawnSync('powershell.exe',['-NoProfile','-NonInteractive','-Command',routeCommand],{encoding:'utf8',windowsHide:true,timeout:5000,env:{...process.env,SOLSTICE_CAPTURE_IP:after.local}});
    const device=matched?{transfer_id:w.transfer_id,offered_bytes:w.offered_bytes,duration_ms:w.duration_ms,prepare_us:w.prepare_us,card_load_us:w.card_load_us,all_bytes_offered:w.all_bytes_offered,compressed:w.compressed,connected_at_end:w.connected_at_end}:null; // Return a device sample only when its browser transfer can be identified.
    console.log(JSON.stringify({utc:new Date().toISOString(),url:url.href,health_socket_local:after.local,health_interface:adapter.status===0?adapter.stdout.trim():null,browser,version:after.version,boot:after.boot,asset,first_live_overview_ms:Math.round(overview),first_selectable_history_ms:Math.round(history),...timings,attribution,device,overview_device:sample||null,transfers_before:before.write?.transfers,transfers_after:w.transfers})); // Keep one shareable record without user or device secrets.
  } catch(error){throw Error(stage+': '+error.message);} finally { // Clean up even after a missed lookup or disconnected VPN.
    if(edge.exitCode===null&&!edge.killed){try{await request('Browser.close')}catch{}if(edge.exitCode===null)edge.kill();} // Close only the headless instance created here.
    await exited;for(const p of pending.values())clearTimeout(p.timer); // Finish before removing the exclusively owned profile.
    fs.rmSync(profile,{recursive:true,force:true,maxRetries:8,retryDelay:150}); // Remove exactly the directory returned by mkdtemp.
  } // End the cold browser capture.
} // End dashboard performance measurement.

const previewPath = path.join(__dirname, '../Firmware/Dashboard/Dashboard.html'); // Same artifact as the SD publisher.
const html = fs.readFileSync(previewPath, 'utf8'); // Load the assembled dashboard.
const js=html.split('<script>').slice(1).map(block=>block.split('</script>')[0]).join('\n'); // Evaluate both ordered parts of the signed dashboard without the network prefetch.
const preview = html; // Serve these exact bytes in loopback mode.

if (process.argv.includes('--serve-preview')) {
  const http = require('node:http');
  const route = '/solstice-preview/';
  const server = http.createServer((request, response) => {
    const allowedHost = `127.0.0.1:${server.address().port}`;
    response.setHeader('Cache-Control', 'no-store');
    response.setHeader('X-Content-Type-Options', 'nosniff');
    response.setHeader('Content-Security-Policy', [
      "default-src 'none'", "script-src 'unsafe-inline'", "style-src 'unsafe-inline'",
      "img-src data: blob:", "connect-src 'none'", "form-action 'none'",
      "base-uri 'none'", "frame-ancestors 'none'", "object-src 'none'"
    ].join('; '));
    if (request.headers.host !== allowedHost) {
      response.writeHead(403); response.end('Loopback preview only'); return;
    }
    if (request.method !== 'GET' && request.method !== 'HEAD') {
      response.writeHead(405, {Allow: 'GET, HEAD'}); response.end('Read-only preview'); return;
    }
    if (request.url !== route) {
      response.writeHead(404); response.end('Preview route only'); return;
    }
    const preview = fs.readFileSync(previewPath, 'utf8');
    response.writeHead(200, {
      'Content-Type': 'text/html; charset=utf-8',
      'Content-Length': Buffer.byteLength(preview)
    });
    response.end(request.method === 'HEAD' ? undefined : preview);
  });
  server.on('error', error => { console.error(error.message); process.exitCode = 1; });
  server.listen(0, '127.0.0.1', () => {
    console.log(`Solstice simulated preview: http://127.0.0.1:${server.address().port}${route}`);
    console.log('Only this page is served. Browser network connections and form submissions are blocked.');
    console.log('Stop with Ctrl+C. Firmware and board settings are not changed.');
  });
  for (const signal of ['SIGINT', 'SIGTERM']) process.on(signal, () => server.close());
  return;
}

const previewDeclaration = js.match(/^var PREVIEW=.*;$/m)[0];
for (const [location, expected] of [
  [{protocol:'file:'}, true],
  [{protocol:'http:',hostname:'127.0.0.1',pathname:'/solstice-preview/'}, true],
  [{protocol:'http:',hostname:'127.0.0.1',pathname:'/'}, false],
  [{protocol:'http:',hostname:'solstice.local',pathname:'/'}, false],
  [{protocol:'http:',hostname:'solstice.local',pathname:'/solstice-preview/'}, false],
  [{protocol:'https:',hostname:'127.0.0.1',pathname:'/solstice-preview/'}, false]
]) {
  assert.equal(vm.runInNewContext(previewDeclaration + '\nPREVIEW;', {location}), expected,
    `preview detection for ${JSON.stringify(location)}`);
}
console.log('PASS: paired preview matches; only the approved loopback route or file URL enables simulated data');
{
  const css=html.replace(/\r\n/g,'\n'); // Compare the same CSS on Windows and Unix checkouts.
  const start=css.indexOf('@media(min-width:1120px){\n .app-toolbar{display:grid'); // Read the laptop toolbar's actual layout definition.
  assert.notEqual(start,-1,'desktop toolbar exists');
  const desktop=css.slice(start,css.indexOf('\n}',start)); // Limit this check to the desktop navigation breakpoint.
  assert.match(desktop,/grid-template:"logo brand tabs refresh status"/,'navigation owns a separate horizontal track');
  assert.match(desktop,/\.app-toolbar \.topbar\{display:contents\}/,'header cannot put a full-width hit box above the tabs');
  assert.match(desktop,/#nav:not\(\[hidden\]\)\{[^}]*grid-area:tabs/,'tab hit targets stay inside the navigation track');
}
{
  const navigation=js.slice(js.indexOf('  var destinations=pages()'),js.indexOf('  } // End navigation update')+3); // Exercise the actual navigation code.
  let writes=0;const buttons=['overview','settings'].map(page=>({dataset:{page},classList:{toggle(){}},setAttribute(name,value){this[name]=value},removeAttribute(name){delete this[name]}})); // Keep the original nodes.
  const nav={set innerHTML(value){++writes},querySelectorAll(){return buttons}}; // Count structural replacements.
  const fixture={nav,navigationSymbol:()=>'<svg></svg>',page:'overview',pages:()=>[{id:'overview',label:'Overview'},{id:'settings',label:'Settings'}]}; // A telemetry refresh keeps the same destinations.
  vm.runInNewContext(navigation,fixture);vm.runInNewContext(navigation,fixture);assert.equal(writes,1); // Refresh preserves the selected tab.
  fixture.page='settings';vm.runInNewContext(navigation,fixture);assert.equal(writes,1);assert.equal(buttons[1]['aria-current'],'page');assert(!buttons[0]['aria-current']); // Selection never remounts the strip.
  fixture.pages=()=>[{id:'settings',label:'Settings'}];vm.runInNewContext(navigation,fixture);assert.equal(writes,2); // Changed equipment can still change destinations.
}
assert.ok(html.includes('ProStar40'));
assert.ok(html.includes('id="version">Connecting'));
assert.ok(html.includes('VERSION_UNAVAILABLE_LABEL="Unavailable"'), 'UI must use an explicit unavailable state until the live snapshot supplies the firmware version');
assert.ok(!html.includes('v1.4'));
assert.ok(!html.slice(html.indexOf('</script>')+9).includes('mock.solar_automation.surplus_heating_command_on'),'preview assignments cannot appear as orphan visible text outside the script');
assert.equal((html.match(/<\/html>/g) || []).length, 1);
assert.ok(!/Energy Hub|dump load|WROOM|iSolar/i.test(html));

const element = {
  addEventListener() {}, removeEventListener() {}, // Device pages register shared change events on the host element.
  classList: {toggle() {}, add() {}, remove() {}, contains() { return false; }},
  focus() {}, // Allow modal entry in the isolated content fixture.
  style: {setProperty(){},removeProperty(){}}, dataset: {}, attributes: {}, innerHTML: '', textContent: '',
  setAttribute(name,value) { this.attributes[name]=value; }, getAttribute(name) { return this.attributes[name]; }, removeAttribute(name) { delete this.attributes[name]; }, // Native range clears its reading on an empty interval.
  querySelector() { return element; }, querySelectorAll() { return []; },
  getBoundingClientRect() { return {left: 0, top: 0, width: 800, height: 600}; },
  getContext() { return new Proxy({}, {get() { return () => {}; }, set() { return true; }}); },
  blur() {}, closest() { return null; }
};
const context = {
  console,
  location: {protocol: 'file:'},
  document: {documentElement:{dataset:{}}, hidden: false, activeElement: element, body: element, querySelector() { return element; }, querySelectorAll() { return []; }, addEventListener() {}},
  window: {addEventListener() {}, setTimeout() {}, clearTimeout() {}, setInterval() {}},
  performance: {now() { return 1000; }},
  devicePixelRatio: 1, requestAnimationFrame() { return 1; }, cancelAnimationFrame() {},
  setTimeout() {}, clearTimeout() {}, setInterval() {}, queueMicrotask() {}, URLSearchParams // Leave deferred History styling queued while retaining synchronous control binding.
};
vm.createContext(context);
vm.runInContext(js.slice(0, js.lastIndexOf('(async function()')), context);
{ // Open every offline report through the same entry as the directory links.
  const originalQuery=context.q, nodes={}; // Keep diagnostic markup separate from the ordinary test fixture.
  context.q=selector=>nodes[selector]??={...element}; // Capture the report content and its example label independently.
  for(const key of Object.keys(context.diagnosticReports)){ // New reports also require a meaningful offline example.
    context.location.search='?health=1&report='+key; // Select the report just as a preview link does.
    context.beginDiagnosticPage(); // No live requests are allowed in this offline context.
    assert.equal(nodes['#healthStamp'].textContent,'Example readings',key); // Reject exceptions and missing preview objects.
    const html=nodes['#healthReadings'].innerHTML; // Inspect rendered rows rather than the source declaration.
    assert.ok(html.length>50,key); // Fail empty objects and missing diagnostics.
    if(key==='storage')assert.match(html,/events[.]jsonl/); // Verify nested file inventory.
    if(key==='maintenance')assert.match(html,/checkpoint storage/i); // Include checkpoint capacity.
    if(key==='battery')assert.match(html,/Example reply/); // Keep the communications report visibly simulated.
  } // Finish the diagnostic fixtures before the main dashboard tests.
  context.q=originalQuery;delete context.location.search; // Restore the normal simulated page.
} // End report coverage.
{ // Every chart uses the same ordered period choices and actual durations.
  const periods=['24h','7d','30d','90d','365d','all']; // Include the full rolling day on Energy.
  for(const key of periods){ // Exercise the same selector through each possible active range.
    const html=context.historyPeriodOptions(key); // Read the native source of the segmented bar.
    assert.deepEqual([...html.matchAll(/value="(\w+)"/g)].map(m=>m[1]),periods); // Keep every option in the same position.
    assert.ok(html.includes('value="'+key+'" selected')); // Preserve the specific graph's current choice.
    const range=context.historyDisplayWindow(key,'',true); // Resolve the actual data bound as well as the label.
    if(key==='all')assert.equal(range,null);else assert.equal(range[1]-range[0],(key==='24h'?1:parseInt(key))*86400); // Only All removes the lower bound.
  } // End period alignment checks.
  const p={epoch:1100,device:'jbd',metric:'heater_power',value:54,min:0,max:108,lastValue:0,firstEpoch:1000,lastEpoch:1200,count:4,quality:'summary',unit:'W',plotSummary:true}; // An interval records both On and Off.
  const activity=context.obsHeaterActivitySeries([p])[0]; // Do not infer a steady On state from the average watts.
  assert.deepEqual([activity.value,activity.min,activity.max,activity.lastValue],[0,0,1,0]); // Show the final Off reading and both observed states.
} // End chart regressions.
assert.match(context.healthOverview({wifi:{online:true,ssid:'DemoLAN'}}),/DemoLAN/); // Show the reported connected Wi-Fi network.
assert.equal(context.networkPerformanceOverview({}),''); // Firmware without page measurements must not invent performance values.
let networkPerformance=context.networkPerformanceOverview({wifi:{rssi_dbm:-72},page_writes:{local_or_other:{transfers:0}}}); // Supply an unmeasured page and an actual signal sample.
assert.match(networkPerformance,/No full-page sample yet/); // Never show zero throughput as a measurement.
networkPerformance=context.networkPerformanceOverview({page_writes:{local_or_other:{transfers:1,all_bytes_offered:false,offered_bytes:4096,duration_ms:500,offered_kbps:65.5}}}); // Exercise interrupted local delivery after removal of the controller VPN.
assert.match(networkPerformance,/Interrupted after 4096 bytes/); // Preserve partial-transfer evidence.
assert.match(networkPerformance,/Server writes do not prove browser delivery/); // Distinguish server timing from browser delivery.
context.performance.getEntriesByType=()=>[{requestStart:100,responseEnd:1350}]; // Supply an independently observed browser response.
assert.match(context.networkPerformanceOverview({page_writes:{}}),/This browser response[\s\S]*1\.25 s/); // Show the browser's measured response separately from server timing.
assert.match(context.healthOverview({wifi:{online:true,dns:'192.0.2.1'}}),/192\.0\.2\.1/); // Make the active Wi-Fi resolver readable.
assert.equal(context.diagnosticDisplay('wifi_ssid','camper-wifi'),'camper-wifi'); // Keep user-defined network names unchanged.
assert.equal(context.diagnosticDisplay('free_heap',0),'0 bytes'); // Zero available memory is a real reading.
assert.equal(context.diagnosticDisplay('psram_bytes',2097152),'2.0 MiB'); // Make large memory allocations readable in binary units.
assert.match(context.diagnosticTree('events',[{message:'<unsafe>'}],0),/&lt;unsafe&gt;/); // Escape labels derived from controller messages.
const compactHistory=context.decodeHistoryRows([[2000,20000,'battery','battery_voltage',7,'V','measured']]); // Decode one compact point using the actual dashboard helper.
assert.deepEqual(JSON.parse(JSON.stringify(compactHistory)),[{epoch:2000,monotonic_ms:20000,device:'battery',metric:'battery_voltage',value:7,unit:'V',quality:'measured'}]); // Preserve every field used by graphs and exports.
const legacyHistory=[{epoch:1,metric:'soc',value:50}];assert.equal(context.decodeHistoryRows(legacyHistory),legacyHistory); // Continue accepting object responses from older firmware.
assert.throws(()=>context.decodeHistoryRows([[1,2],{epoch:3}]),/Invalid History response/); // Reject truncated or mixed compact results.
const wiredPages=context.equipmentDirectory([{id:'x',name:'Roof',type:'ProStar40',transport:'Ethernet',address:'192.168.168.252:502'},{id:'bad',type:'TriStar60',transport:'Ethernet',address:'javascript:alert(1)'},{id:'old',type:'TriStar60',transport:'Ethernet',address:'192.168.168.253',enabled:false}]); // Cover configured ports, unsafe addresses and disabled devices.
assert.equal(wiredPages.length,2);assert.match(wiredPages[1],/192\.168\.168\.252\/network\.html/); // Require both equipment pages to use the saved host and HTTP port.
{ // Check the real Network settings renderer as configured equipment changes.
  const priorSettings=context.settings,priorState=context.state; // Restore the shared fixture after the settings-specific check.
  context.settings={modular_devices:[{id:'solar-a',name:'Roof charger',type:'TriStar60',transport:'Ethernet',address:'192.168.50.4',enabled:true},{id:'disabled',name:'Old charger',type:'ProStar40',transport:'Ethernet',address:'192.168.50.5',enabled:false}]}; // Provide one current device and one removed from active use.
  context.state={ethernet:{online:true},controllers:[{id:'solar-a',fresh:true,enabled:true}]}; // Give the active device real connection evidence.
  let rendered=context.networkSettingsMarkup(context.settings); // Render the same settings markup used by the dashboard.
  assert.match(rendered,/href="http:\/\/192\.168\.50\.4\/network\.html" target="_blank" rel="noopener noreferrer"/); // Put the current device page directly in Settings.
  assert.doesNotMatch(rendered,/192\.168\.50\.5/); // Do not show a disabled device or its links.
  assert.match(rendered,/id="networkEthernet"[\s\S]*<h4>Ethernet devices<\/h4>[\s\S]*id="networkWifi"/); // Keep device addresses with the primary wired connection.
  context.settings.modular_devices[0].address='192.168.50.9'; // Model an address change in the saved registry.
  rendered=context.networkSettingsMarkup(context.settings); // Re-render using the updated configuration.
  assert.match(rendered,/192\.168\.50\.9\/network\.html/); // Follow the new address.
  assert.doesNotMatch(rendered,/192\.168\.50\.4/); // Do not retain a stale management link.
  context.settings.modular_devices=[]; // Model removal of the last device.
  assert.doesNotMatch(context.networkSettingsMarkup(context.settings),/network-device-links/); // Remove former device links.
  context.settings=priorSettings;context.state=priorState; // Leave other renderer tests unchanged.
} // End registry-driven settings link coverage.
assert.equal(new URL(context.directoryDashboardUrl('history',false),'http://solstice.local/pages').href,'http://solstice.local/?page=history'); // A live dashboard link must leave the directory.
assert.equal(new URL(context.directoryDashboardUrl('settings',true),'http://127.0.0.1/solstice-preview/?directory=1').href,'http://127.0.0.1/solstice-preview/?page=settings'); // The isolated preview must keep its existing document path.
{ // Exercise the reorganized Settings view without replacing its editable fields.
  const previousSettings=context.settings,previousState=context.state,previousSection=context.settingsSection; // Preserve the shared renderer fixture.
  context.state=structuredClone(context.mock);context.loadSettings();context.settingsSection='network'; // Populate the actual preview settings and select the initial section.
  const view=context.settingsView(); // Render all settings groups through the production view function.
  for(const id of ['network','devices','io','logging','updates']) assert.match(view,new RegExp(`data-settings-panel="${id}"`)); // Keep every settings section available.
  for(const name of ['wifi_ssid','ethernet_ip','logging_interval_s'])assert.match(view,new RegExp('name="'+name+'"')); // Installation fields stay in Settings.
  for(const [key,name] of [['battery','soc_low_pct'],['charging','charge_pause_v'],['generator','generator_start_ms'],['heater','heater_start_c'],['inverter','inverter_cutoff_soc_pct'],['temperature','fan_on_c']]){ // Exercise each actual editor.
    assert(!view.includes('name="'+name+'"'));assert(context.equipmentPolicyFields(key,context.settings).includes('name="'+name+'"'),key+' owns '+name); // No hidden duplicate editor in Settings.
  } // End policy ownership.
  assert.match(view,/Solstice System<\/strong><small>Add or manage devices<\/small>/);assert.doesNotMatch(view,/\d+ of \d+ enabled/); // Name the action instead of exposing the registry count.
  assert.match(view,/Solstice System[\s\S]*Connections[\s\S]*System/i);assert.match(view,/class="[^"]*settings-system-hero/);assert.ok((view.match(/class="settings-family"/g)||[]).length>=2); // Preserve the approved Settings structure. // Keep the installation index concise.
  const panelA={dataset:{settingsPanel:'network'},hidden:false},panelB={dataset:{settingsPanel:'io'},hidden:true}; // Model existing panel nodes rather than rebuilding the form.
  const button={dataset:{settingsCategory:'io'},classList:{toggle(){}},setAttribute(){}}; // Provide a selectable navigation control.
  const draft={value:'68'},form={hidden:true,elements:[draft]},save={hidden:false}; // Keep an unsaved input in the existing form.
  const originalQuery=context.document.querySelector,originalAll=context.document.querySelectorAll; // Preserve the real document fixture.
  context.document.querySelector=selector=>selector==='#settingsForm'?form:selector==='#settingsSave'?save:null; // Resolve only the controls the switch updates.
  context.document.querySelectorAll=selector=>selector==='.settings-layout [data-settings-panel]'?[panelA,panelB]:selector==='[data-settings-category]'?[button]:[]; // Supply stable panel and button nodes.
  context.selectSettingsSection('io'); // Switch sections using the production handler.
  assert.equal(panelA.hidden,true);assert.equal(panelB.hidden,false);assert.equal(context.settingsSection,'io');assert.equal(form.hidden,false);assert.equal(form.elements[0],draft);assert.equal(draft.value,'68'); // Keep the existing form and unsaved input intact.
  context.document.querySelector=originalQuery;context.document.querySelectorAll=originalAll; // Restore the shared document stub.
  context.settings=previousSettings;context.state=previousState;context.settingsSection=previousSection; // Restore other test state.
} // End Settings navigation coverage.
{ // Verify pack-only and pack-plus-cell cutoff wording from the controller capability fields.
  const previousSettings=context.settings,previousState=context.state,previousLoadError=context.stateLoadError; // Restore the shared seeded fixture after both firmware shapes.
  const settingsFixture={battery_charge_max_v:14.6,charge_voltage_enabled:true,charge_pause_v:14.4,charge_resume_v:13.6,modular_devices:[{id:'test-bank',type:'JBD',enabled:true,address:'01:23:45:67:89:AB'}],jbd_mac:'01:23:45:67:89:AB'}; // Supply a paired BMS for both protection readouts. // Keep the editable pack limits present in both cases.
  context.settings=settingsFixture;context.stateLoadError=''; // Render only fresh controller protection metadata.
  context.state={battery:{jbd:{fresh:true,voltage_v:13.72,cells_fresh:false}},charge_voltage:{backstop:{cell_limit_mv:3650,cell_high:false,holding:false,pending:false}}}; // A modern response advertises the independent cell cutoff even before fresh cell readings arrive.
  const modern=context.chargeVoltageSettingsMarkup(settingsFixture); // Use the production Settings renderer rather than duplicating its labels.
  assert.match(modern,/Pack cutoff[\s\S]*Above 14\.60 V/,'modern firmware keeps the pack cutoff'); // Preserve the fixed pack protection wording.
  assert.match(modern,/Highest group cutoff[\s\S]*3\.650 V or higher/,'modern firmware shows the advertised cell cutoff'); // Capability comes from cell_limit_mv, not current cell freshness.
  context.state={battery:{jbd:{fresh:true,voltage_v:13.72}},charge_voltage:{backstop:{holding:false,pending:false}}}; // A legacy response has no cell-limit capability field.
  const legacy=context.chargeVoltageSettingsMarkup(settingsFixture); // Render the compatibility path from the same saved limits.
  assert.match(legacy,/Pack cutoff[\s\S]*Above 14\.60 V/,'legacy firmware keeps the pack-only cutoff'); // Do not hide the supported pack protection.
  assert.doesNotMatch(legacy,/Highest group cutoff/,'legacy firmware does not claim a cell cutoff'); // Never invent the newer limit for old firmware.
  context.settings=previousSettings;context.state=previousState;context.stateLoadError=previousLoadError; // Leave the seeded registry and later checks unchanged.
} // End charge cutoff capability coverage.
assert.match(js,/if\(result\.pending\)\{settingsNotice="Applying network settings\.\.\.";notify\(settingsNotice\);await monitorNetworkChange\("wifi"\);return\}/); // A combined settings save must report the network trial as pending.
if (process.argv.includes('--vpn-checks')) { console.log('PASS: paired UI, network measurements, escaped events and registry-based equipment links'); process.exit(0); } // Allow scoped checks to run independently of older equipment fixtures.
assert.equal(context.disconnectedState().version, '', 'disconnected UI state cannot invent a firmware version');
assert.equal(context.mock.version, 'Preview', 'preview identifies simulated state instead of presenting an old firmware version');
context.state = structuredClone(context.mock);
context.loadSettings();
assert.deepEqual(Array.from(context.configuredSolarDevices(), d=>d.id), ['SmartSolar30','TriStar60','ProStar40']); // Follow the current commissioned display order.
assert.ok(context.powerNodes().includes('>AC loads</strong>'));
for(const type of ['AC Charger','Renogy']){ // Look up the installed preview devices by function rather than a retired camper name.
  const device=context.configuredLocalType(type);assert.ok(device&&context.powerNodes().includes(device.name)); // Require the configured identity to appear on its power path.
} // End configured charger checks.
assert.equal(context.localChannelRole('inputs',6).name,'Generator Feedback'); // Follow the current preview input assignment.
assert.equal(context.localChannelRole('outputs',7).name,'Generator Start'); // Verify the configured start relay without actuating it.
assert.equal(context.localChannelRole('inputs',2).name,'Source B AC Present'); // Input two senses line or generator AC.
assert.equal(context.localChannelRole('outputs',6).name,'Renogy Enable'); // Use the current vehicle-charger relay in the paired preview.
const truckReference=fs.readFileSync(path.join(__dirname,'../Firmware/Documents/Engineering/UI_ICON_REFERENCE.md'),'utf8').split('\n').find(line=>line.startsWith('| '+String.fromCharCode(96)+'truck'+String.fromCharCode(96)+' |')); // Use the approved pickup silhouette as the independent reference.
assert.ok(truckReference&&context.glyph('truck').includes(truckReference.split(String.fromCharCode(96))[3]),'vehicle icon matches the maintained pickup drawing'); // Keep the renderer and the icon reference paired.
for(const [type,key] of [['AC Charger','ac_charger_power_w'],['Renogy','renogy_power_w']]){ // Check the sample measurements for the registry-defined units.
  const reading=context.state.power_balance[key];assert.equal(context.liveFlowWatts(context.configuredLocalType(type).id),reading>=0&&reading!==null?reading:null); // Preserve a measured zero in the public preview.
} // End sample power checks.
assert.ok(context.powerNodes().includes('ProStar40'));
const previewChargeRows=context.chargerStatusRows();
assert.ok(previewChargeRows.includes('Charging requested')); // The general request alone cannot authorize the line charger.
assert.match(context.solsticeChargingStatus(), /charger-charge-row charging-permission charging/);
context.state.solar_policy.charge_requested=false;
assert.match(context.solsticeChargingStatus(), /charging-permission not-charging/);
assert.ok(!context.solsticeChargingStatus().includes('class="online'));
delete context.state.solar_policy.charge_requested;
assert.match(context.solsticeChargingStatus(), /charging-permission unavailable/);
assert.ok(context.installedSolarControllers().every(device=>context.controllersView().includes(device.name))); // Find individual charger readings on Solar.
// Remaining scenarios exercise a configured, previously seen charger with stale readings.
context.mock=context.mockState(); // Start from the same commissioned preview inventory as the dashboard.
context.mock.version='Preview'; // Mark the simulated device response.
context.state=structuredClone(context.mock); // Apply the offline scenario to the new active state.
Object.assign(context.state.controllers.find(c=>c.id==='ProStar40'),{fresh:false,health:'stale',age_s:120,control_online:false,charge_current_a:null,charge_power_w:null}); // Preserve identity while expiring the actual telemetry.
context.state.inverter_load_meter={enabled:false,fresh:false}; // Remove evidence for the uncommissioned branch in this scenario.
const configuredSample = [
  {id:'TriStar60',type:'TriStar60',name:'TriStar60',role:'Solar charging',icon:'solar',enabled:true},
  {id:'SmartSolar30',type:'SmartSolar30',name:'SmartSolar30',role:'Solar charging',icon:'solar',enabled:true},
  {id:'ProStar40',type:'ProStar40',name:'ProStar40',role:'Solar charging',icon:'solar',enabled:true},
  {id:'jbd',type:'JBD',name:'Battery',role:'House battery',icon:'battery',enabled:true},
  {id:'dc_load_meter',type:'SmartShunt',name:'Camper DC loads',role:'Camper DC loads',icon:'loads',enabled:true},
  {id:'line_power',type:'AC Charger',system_role:true,name:'Line Power',role:'Line Power charging',icon:'line_power',serial:'2,0,1,1',enabled:true},
  {id:'renogy',type:'Renogy',system_role:true,name:'Vehicle charging',role:'Vehicle charging',icon:'truck',serial:'1,4,1,1',enabled:true}
];
context.settings = {soc_low_pct: 55, soc_high_pct: 75, soc_ceiling_pct: 80, modular_devices:structuredClone(configuredSample)};
context.settings.ats_line_power_do=6;
context.settings.ats_inverter_do=7;
const overviewLayout = context.commandDeck();
assert.equal((overviewLayout.match(/class="reserve-gauge"/g)||[]).length,1); // Show one charge gauge in the live summary.
assert.doesNotMatch(overviewLayout,/class="overview-reserve"|class="reserve-rail"/); // A second pack panel duplicates the same readings.
{ // Check the Overview switch against actual renderer inputs without changing live equipment.
  for(const [isOn,expected] of [[true,'off'],[false,'on']]){ // Clicking requests the opposite of the current measured state.
    const group=context.overviewPowerSwitch('Inverter power','inverter','power',isOn,false); // Auto must remain available independently.
    assert.match(group,new RegExp('role="switch"[^>]*aria-checked="'+isOn+'"[^>]*data-command-value="'+expected+'"')); // Verify keyboard semantics and the dispatched command together.
    assert.match(context.overviewOwnershipSwitch('Test inverter',' data-command-operation="automatic"',true,false),/role="switch"[^>]*aria-checked="true"/); // A checked switch can coexist with automatic ownership.
  } // End both physical state cases.
  assert.match(context.overviewPowerSwitch('Power','inverter','power',true,true),/role="switch"[^>]* disabled/); // Preserve the inverter's existing readiness gate.
  const previous=context.state, stale=context.stateLoadError; // Restore the surrounding preview after exercising unavailable telemetry.
  context.stateLoadError='';context.state={...previous,local_io:{camper_dc_mode:'auto'},ac_flow:{camper_dc_master_known:true,camper_dc_master_enabled:false}}; // Present a known off output.
  assert.match(context.camperDcLoadsControl(true),/role="switch"[^>]*aria-checked="false"/); // Overview shows a real power switch.
  assert.equal((context.camperDcLoadsControl(false).match(/role="switch"/g)||[]).length,2); // Both layouts have manual power and automatic ownership.
  context.state.ac_flow={}; const unknown=context.camperDcLoadsControl(true); // Remove both physical feedback sources.
  assert.match(unknown,/aria-label="[^"]*state unavailable"[^>]*data-unknown="true"[^>]* disabled/); // Missing readback has an explicit disabled label.
  assert.doesNotMatch(unknown,/<button[^>]*aria-checked="false"[^>]*data-unknown/); // An unknown output must never be announced as switched off.
  assert.match(unknown,/<a [^>]*class="accessory-detail"[^>]*data-device="loads"/); // Detail remains available independently of the disabled power switch.
  assert.doesNotMatch(unknown,/class="overview-action /); // A lost reading never changes the interaction to segmented buttons.
  assert.match(context.overviewOwnershipSwitch('Test inverter','',true,false),/aria-label="Test inverter automatic control"/); // Equipment names distinguish otherwise identical switch rows.
  for(const button of overviewLayout.split('class="quick-equipment">')[1].split('class="overview-summary"')[0].matchAll(/<button [^>]+>/g))assert.match(button[0],/role="switch"|data-unknown="true"[^>]* disabled|aria-pressed="(?:true|false)"/); // Commands use a confirmed switch or an explicit mode selection.
  context.state=previous;context.stateLoadError=stale; // Leave the fixture as found.
}
assert.ok(overviewLayout.indexOf('class="overview-quick"')>overviewLayout.indexOf('</aside>'),'Quick controls have their own responsive grid area beside the desktop map'); // Preserve room for battery information.
assert.ok(overviewLayout.indexOf('aria-label="Use inverter for Camper AC Loads')>overviewLayout.indexOf('class="quick-equipment"'),'The transfer switch lives in the common quick controls panel'); // A single accessible AC surface remains on Overview.
assert.equal((overviewLayout.match(/aria-label="Use inverter for Camper AC Loads/g)||[]).length, 1, 'Overview has exactly one AC command surface');
assert.doesNotMatch(overviewLayout,/data-command-target="inverter"/,'Quick controls leave the remote in Controls'); // The Inverter source remains under Camper AC Loads.
delete context.settings.ats_line_power_do;
delete context.settings.ats_inverter_do;

for (const item of context.pages()) {
  const rendered = context.views[item.id]();
  assert.equal(typeof rendered, 'string', item.id);
  assert.ok(!/hot[ -]?plug|heating water|autopilot/i.test(rendered), item.id);
}
assert.match(context.dcPowerHeading(),/ProStar40 offline/,'name the missing source beside the partial reading'); // The explanation is separate from the circuit.
assert.ok(!context.powerNodes().replace(context.dcPowerHeading(),'').includes('ProStar40'),'offline ProStar stays out of the live power-flow diagram'); // An offline device cannot animate.
{
  const savedState=context.state; // Keep the surrounding charger registry fixture intact.
  context.state={...savedState,controllers:[{id:'TriStar60',kind:'TriStar60',name:'TriStar',enabled:true,fresh:true,charge_power_w:0.4}]}; // Exercise real trickle charging below one watt.
  assert.match(context.controllersView(),/<h2>Charge power<\/h2><strong>0\.4 W<\/strong>/); // Solar must agree with the Overview power reading.
  context.state=savedState; // Restore the original event and telemetry samples.
}
assert.match(context.controllersView(),/data-device="ProStar40"(?:(?!<\/button>)[\s\S])*?Readings out of date/,'Solar identifies the configured charger whose readings expired'); // Check the device status where operators see it.
assert.ok(context.installedSolarControllers().some(item => item.id === 'ProStar40'));
assert.ok(context.trendsOptions().some(item => item.id === 'ProStar40_charge_power' && item.device === 'ProStar40'));
const savedControllersForRegistry = structuredClone(context.state.controllers);
const savedRegistryForRegistry = context.settings.modular_devices;
context.settings.modular_devices = [];
assert.equal(context.installedSolarControllers().length, 0, 'an explicitly empty equipment registry removes unconfigured solar devices from current views');
assert.ok(!context.trendsOptions().some(item => item.id === 'TriStar60_charge_power'));
assert.deepEqual(Array.from(context.pages(), item => item.id), ['overview','history','controls','settings'], 'empty equipment registry removes device-specific pages');
assert.ok(!context.powerNodes().includes('TriStar60'));
context.state.controllers = savedControllersForRegistry.filter(item => item.id !== 'ProStar40');
context.settings.modular_devices = [{id:'ProStar40',type:'ProStar40',name:'Registered ProStar',enabled:true}];
const registeredOffline = context.installedSolarControllers();
assert.deepEqual(Array.from(registeredOffline, item => item.id), ['ProStar40']);
assert.equal(registeredOffline[0].health, 'offline', 'registered chargers remain available when the current snapshot has no sample');
assert.ok(context.controllersView().includes('Registered ProStar'), 'registered offline chargers remain enumerated in the Solar view');
assert.ok(context.trendsOptions().some(item => item.id === 'ProStar40_charge_power'), 'registered offline chargers keep their history parameters');
context.state.controllers = savedControllersForRegistry;
if (savedRegistryForRegistry === undefined) delete context.settings.modular_devices;
else context.settings.modular_devices = savedRegistryForRegistry;
console.log('PASS: explicit equipment registry controls current solar devices and keeps registered offline devices in Solar and History');
for (const id of ['cell_1', 'cell_2', 'cell_3', 'cell_4']) {
  assert.ok(context.trendsOptions().some(item => item.id === id), `${id} history trace is present`);
}
context.historyTab = 'summary';
assert.ok(context.historyView().includes('Total solar today'));
assert.ok(context.historyView().includes('Charged today'));
assert.ok(context.historyView().includes('Camper DC loads'));
context.historyTab = 'trends';
assert.ok(context.historyView().includes('historyPrimary'));
assert.ok(context.historyView().includes('historyComparison'));
assert.match(context.historyView(),/id="exportTrend"[^>]*>Export CSV<\/button>/); // Trends exports the selected chart; the full CSV belongs to Downloads.
assert.ok(context.historySections().some(item => item[0] === 'trends' && item[1] === 'Trends'), 'History uses the official Trends label');
assert.ok(!context.historyTrendMarkup().includes('Flexible trends'), 'retired Flexible trends label is absent');
assert.ok(html.includes('installHistoryGraphInteraction'), 'History installs the touch interaction surface');
assert.ok(html.includes("document.addEventListener('pointerdown'"), 'History listens for direct pointer gestures');
assert.ok(html.includes("document.addEventListener('pointermove'"), 'History listens for drag and pinch movement');
assert.ok(html.includes('touch-action:none'), 'History canvases claim touch gestures without disabling page zoom elsewhere');
assert.ok(!html.includes('No firmware-update password is required'), 'Settings does not expose the removed firmware password sentence');
for (const attribute of ['data-chart-zoom="trendChart"', 'data-chart-pan="trendChart"', 'data-chart-reset="trendChart"']) {
  assert.ok(context.historyTrendMarkup().includes(attribute), `global Trends exposes ${attribute}`);
}
assert.ok(context.trendsOptions().some(item => item.id === 'cycle_count' && item.unit === 'cycles'), 'battery cycle history is selectable');
assert.equal(context.liveFlowWatts('ProStar40'), null, 'stale ProStar40 must not animate');
const solarSample = context.state.controllers.find(item => item.id === 'SmartSolar30');
const savedSolarSample = structuredClone(solarSample);
solarSample.fresh = true;
solarSample.charge_power_w = 0;
assert.ok(context.powerFlowSolarControllers().some(item => item.id === 'SmartSolar30'), 'fresh nighttime zero remains available telemetry');
assert.equal(context.liveFlowWatts('SmartSolar30'), 0, 'fresh zero retains its measured value'); // Preserve the distinction between zero and a missing sample.
assert.equal(context.localFlowMotion('SmartSolar30',0).energized, false, 'measured zero stays stationary'); // The renderer determines animation independently from the reading.
solarSample.charge_power_w = 120;
assert.equal(context.liveFlowWatts('SmartSolar30'), 120, 'fresh solar power reaches animation');
solarSample.fresh = false;
assert.equal(context.liveFlowWatts('SmartSolar30'), null, 'stale solar power cannot animate');
Object.assign(solarSample, savedSolarSample);

const originalBatteryCurrent = context.state.battery.jbd.current_a;
context.state.battery.jbd.current_a = -12.3;
assert.equal(context.batteryCurrentText(context.state.battery.jbd), 'Discharging 12.3 A');
assert.ok(context.reserveGauge().includes('Discharging'));
assert.ok(!context.batteryView().includes('-12.3 A'));
assert.ok(!context.historySummary().includes('-12.3 A'));
assert.equal(context.batteryCurrentText({fresh:true,current_a:4}), 'Charging 4.0 A');
assert.equal(context.batteryCurrentText({fresh:true,current_a:0}), 'No current detected 0.0 A'); // Keep zero telemetry distinct from both charging and discharging.
assert.equal(context.batteryCurrentText({fresh:true,current_a:null}), 'Unavailable');
assert.equal(context.batteryCurrentText({fresh:false,current_a:-12.3}), 'Unavailable');
assert.equal(context.state.battery.jbd.current_a, -12.3, 'presentation preserves signed telemetry');
context.state.battery.jbd.current_a = originalBatteryCurrent;
context.state.battery.jbd.power_w = -309.2;
context.state.battery.jbd.flow_state = 'Discharging';
assert.equal(context.liveFlowWatts('battery'), 309.2, 'battery flow magnitude remains measured');
const batteryPoint = {x: 10, y: 20}, busPoint = {x: 30, y: 40}, batteryTop = {x: 10, y: 10};
let batteryFlow = context.flowEndpoints('battery', batteryPoint, batteryTop, busPoint, -309.2);
assert.deepEqual(batteryFlow.from, batteryTop, 'battery discharge leaves the same terminal that receives charging power');
assert.deepEqual(batteryFlow.to, busPoint, 'battery discharge ends at the DC bus');
context.state.battery.jbd.flow_state = 'Charging';
batteryFlow = context.flowEndpoints('battery', batteryPoint, batteryTop, busPoint, 309.2);
assert.deepEqual(batteryFlow.from, busPoint, 'battery charging starts at the DC bus');
assert.deepEqual(batteryFlow.to, batteryTop, 'battery charging ends at the battery');
assert.ok(context.historyTrendMarkup().includes('Add comparison'));
assert.ok(context.historyTrendMarkup().includes('Clear comparisons'));
assert.match(context.historyTrendMarkup(),/id="historyPrimary"[\s\S]*id="trendChart"/); // The measurement selectors precede the recorded chart.
// Adding a comparison through the actual History handler must retain three distinct traces.
const historyNodes = {
  '#historyPrimary': {value: '', innerHTML: ''},
  '#historyComparison': {value: '', innerHTML: ''},
  '#historyRange': {value: '24h'},
  '#historyApply': {},
  '#historyAdd': {},
  '#historyClear': {},
  '#chartStatus': {textContent: ''}
};
const previousQuerySelector = context.document.querySelector;
context.document.querySelector = selector => historyNodes[selector] || element;
context.page = 'history';
context.historyTab = 'trends';
context.trendData = {};
context.selectedHistoryMetrics = ['battery_power', 'dc_load_power'];
let trendRenderIds = [];
context.drawLoggedTrend = selected => { trendRenderIds = selected.map(option => option.id); };
context.loadTrendData();
historyNodes['#historyComparison'].value = 'TriStar60_charge_power';
assert.equal(typeof historyNodes['#historyAdd'].onclick, 'function', 'Add comparison has a live handler');
historyNodes['#historyAdd'].onclick();
assert.deepEqual(Array.from(context.selectedHistoryMetrics), ['battery_power', 'dc_load_power', 'TriStar60_charge_power']);
assert.deepEqual(Array.from(trendRenderIds), ['battery_power', 'dc_load_power', 'TriStar60_charge_power'], 'all three traces reach the graph renderer');
context.document.querySelector = previousQuerySelector;
context.historyTab = 'daily';
console.log('PASS: History comparison handler sends three selected measurements to the graph renderer');
context.historyTab = 'daily';
context.dailyHistoryData = [{epoch: context.conceptPeriodDays().start+3600, controller: 'SmartSolar30', yield_kwh: 1.5, max_power_w: 420, bulk_s: 3600, absorption_s: 1800, float_s: 7200}];
assert.ok(context.historyView().includes('Daily solar generation')); // Daily History leads with the current concept chart title.
context.dailyDataKey=context.dailyViewKey(); // Only the completed period owns the visible graph.
assert.ok(context.historyView().includes('concept-plot')); // The active chart is the compact concept plot, not the retired bar chart.
assert.ok(context.trendsOptions().some(item => item.unit === 'A'), 'amp trends are exposed');
assert.ok(context.trendsOptions().some(item => item.unit === 'Ah'), 'amp-hour state is exposed');
assert.ok(context.trendsOptions().some(item => item.metric === 'maximum_power_today' && item.unit === 'W'), 'charger daily peak is exposed');
assert.ok(!context.trendsOptions().some(item => ['fault_bits','alarm_bits'].includes(item.metric)), 'retired error series are absent from Trends');
context.historyTab = 'performance';
assert.ok(!context.historyView().includes(' - errors'), 'solar performance has no Errors graph');
context.historyTab = 'daily';
assert.match(js, /params\.set\("device",group\.device\)/, 'trend requests identify the selected device');
assert.match(js, /preserve=page==="history"\|\|page==="settings"/, 'background refresh preserves active History and Settings controls');
async function verifyLiveRefreshKeepsEdits() { // Exercise each completed live request in its own DOM fixture.
  const app={innerHTML:''}; // Keep the editable page distinct from status and navigation elements.
  let reads=0, updates=0, pending=false; // Observe requests, partial updates and initial registry readiness.
  const view={AbortController,firmwareUpload:{active:false},controlCommandPending:false,refreshInFlight:false,refreshTask:null,PREVIEW:false,state:{},document:{activeElement:null},batteryModeSaving:false,sidebarPointerActive:false,
    loadOverviewState:async()=>({sample:++reads}),recoverDashboardSettings(){},refreshTransferReadbacks(){},availableDeviceRegistry:()=>true,q:selector=>selector==='#historyDevicesPending'&&pending?{}:null,
    render:()=>{app.innerHTML='rendered';},refreshVisibleState:()=>{++updates;}}; // Repainting the page replaces the owner's draft; a partial update preserves it.
  vm.runInNewContext(js.slice(js.indexOf('async function refresh(){'),js.indexOf('var firstDashboardPage=',js.indexOf('async function refresh(){'))),view); // Run the shipped refresh dispatcher.
  for(const page of ['history','settings']) { // Both editable pages must preserve their contents through successive snapshots.
    view.page=page;app.innerHTML='owner-edit-'+page; // Represent an already loaded page with an unsaved value.
    for(let i=0;i<3;++i)await view.refresh(); // Wait for each response so these are three distinct cycles.
    assert.equal(app.innerHTML,'owner-edit-'+page); // The user's open page should retain its contents.
  } // Finish the loaded-page cases.
  assert.equal(reads,6);assert.equal(updates,6); // Every live snapshot reached the partial update path.
  view.page='history';pending=true;await view.refresh();assert.equal(app.innerHTML,'rendered'); // Initial registry arrival completes the waiting page.
} // Finish the isolated refresh scenarios.
runtimeChecks.push(verifyLiveRefreshKeepsEdits); // Surface asynchronous failures in the host test result.
context.page = 'overview';
context.motionReduced.matches = false;
assert.equal(context.flowSpeed(0),0);
assert.equal(context.flowSpeed(null),0);
assert.equal(context.flowSpeed(NaN),0);
assert.ok(context.flowSpeed(160)>2*context.flowSpeed(13),'charging is visibly faster than small loads');
assert.ok(context.flowSpeed(900)>context.flowSpeed(160));
assert.ok(context.flowSpeed(1400)>context.flowSpeed(900));
assert.equal(context.flowSpeed(2000),115);
assert.equal(context.flowSpeed(10000),115,'high power stays capped, not frantic');
const flowShort=context.flowAdvance('test-short',20,100,1000);
context.flowAdvance('test-long',20,200,1000);
const shortAdvance=context.flowAdvance('test-short',20,100,1100);
const longAdvance=context.flowAdvance('test-long',20,200,1100);
assert.equal(shortAdvance*100,longAdvance*200,'equal watts have equal average physical speed across path lengths');
assert.equal(context.flowAdvance('test-short',48,100,1100),shortAdvance,'power changes do not jump phase');
assert.equal(context.flowAdvance('test-short',0,100,1200),shortAdvance,'static flow does not advance');
context.drawEnergy();
assert.ok(context.energyFrame, 'preview must schedule the measured-flow animation frame');
context.settings.logging_interval_s=90;
context.settings.logging_reserve_mib=256;
const settingsMarkup = context.settingsView();
assert.ok(settingsMarkup.includes('aria-label="Settings sections"')); // The section navigation is the Settings entry point.
assert.ok(js.includes('setup_role')&&js.includes('saveHardwareWizard'),'the device editor exposes role and save'); // Device edits belong to the equipment wizard.
assert.ok(settingsMarkup.includes('Add device')); // Preserve the new-equipment entry point.
  const allBattery=context.batteryView(); // Inspect the complete page, including the policy sections.
  assert.ok(allBattery.includes('for="heater_control"')); // The heater is immediately editable on Battery.
  for(const policy of ['battery','charging','heater'])assert.equal(allBattery.split('data-battery-inline data-equipment-panel="'+policy+'"').length,2,policy+' appears inline only once'); // No launcher or submenu.
  assert.doesNotMatch(allBattery,/data-equipment-settings=|battery-setup-actions|<details\b/); // No nested settings or shortcut bars.
  assert.equal((settingsMarkup.match(/class="wide channel-assignment"/g)||[]).length,context.settings.transfer_design==='Dual contactor'?16:17); // Keep every approved field in the single wiring list.
  assert.doesNotMatch(settingsMarkup,/On connects|COM to N[OC]|\bActive when\b/i); // Show one field convention in all wiring rows.
  assert.match(settingsMarkup,/Polarity[\s\S]*Active high[\s\S]*Active low/); // Both directions are available for terminals with configurable polarity.
  assert.match(context.wiringPair('Line Power','source_b_di',2,'Input','source_b_active_low',false),/DI2<[\s\S]+value="false" selected>Active low/); // No external voltage activates the reverse input.
  assert.match(context.wiringPair('Line Power','source_b_di',2,'Input','source_b_active_low',true),/DI2<[\s\S]+value="true" selected>Active high/); // A powered input reads low inside the board.
  assert.match(context.wiringPair('Fan','fan_do',5,'Output','fan_active_high',false),/RO5<[\s\S]+value="false" selected>Active low/); // A reversed output remains reversed.
  assert.match(context.wiringPair('Fan','fan_do',5,'Output','fan_active_high',true),/RO5<[\s\S]+value="true" selected>Active high/); // The normal output energizes on demand.
  assert.ok(settingsMarkup.indexOf('id="networkEthernet"')<settingsMarkup.indexOf('id="networkWifi"')); // The commissioned connection comes first.
assert.ok(settingsMarkup.includes('name="wifi_ssid"')&&settingsMarkup.includes('name="wifi_password"')); // A station connection can be configured from Network.
assert.ok(settingsMarkup.includes('Keep recorded days until space is needed')); // Describe retention in plain language.
const loggingStart=settingsMarkup.indexOf('data-settings-panel="logging"'); // Locate the recording section specifically.
const recordingSection=settingsMarkup.slice(loggingStart,settingsMarkup.indexOf('</section>',loggingStart)); // Exclude unrelated settings fields.
assert.match(recordingSection,/id="logging_interval_s" name="logging_interval_s" type="number" min="10" max="3600" step="1" value="90"/); // Match the stored interval and supported limits.
assert.match(recordingSection,/id="logging_reserve_mib" name="logging_reserve_mib" type="number" min="16" max="4096" step="1" value="256"/); // Match the stored free-space target and supported limits.
assert.ok(recordingSection.includes('Keep free on the SD card (MiB)')); // Use the user-visible storage label.
assert.ok(!recordingSection.replace(/<[^>]*>/g,'').toLowerCase().includes('reserve')); // Keep internal field names out of the visible recording controls.
assert.match(recordingSection,/^data-settings-panel="logging"\s+hidden/); // Logging stays out of view while Network is selected.
assert.equal(settingsMarkup.split('name="inverter_do"').length-1,1); // The relay assignment has one owner in the I/O panel.
assert.ok(!settingsMarkup.includes('Firmware managed')); // Keep internal ownership wording out of Settings.
context.saveSettings({preventDefault(){},currentTarget:{elements:[{name:'logging_interval_s',type:'number',value:'120'},{name:'logging_reserve_mib',type:'number',value:'1024'}]}});
assert.equal(context.settings.logging_interval_s,120,'preview Settings saves the recording interval as a number');
assert.equal(context.settings.logging_reserve_mib,1024,'preview Settings saves the memory-card free-space amount as a number');
context.settings.logging_interval_s=90;
context.settings.logging_reserve_mib=256;
console.log('PASS: Logging shows saved values, enforces declared bounds, and saves numeric values');
// A saved device label and icon must follow its stable identity across views.
context.settings.modular_devices = [{id:'SmartSolar30',type:'SmartSolar30',name:'Roof charger',role:'Solar charging',icon:'line_power',connection:'Bluetooth LE',address:'AA:BB:CC:DD:EE:30'}];
assert.equal(context.installedSolarControllers().find(c => c.id === 'SmartSolar30').name, 'Roof charger');
assert.ok(context.powerNodes().includes('Roof charger'));
assert.ok(context.mapDevice('SmartSolar30','solar','SmartSolar30',0,'').includes(context.glyph('line_power')));
assert.ok(context.trendsOptions().some(o => o.device === 'SmartSolar30' && o.label.startsWith('Roof charger ')));
assert.equal(context.validateHardwareRecord('SmartSolar30','Bluetooth LE','AA:BB:CC:DD:EE:30','','','HQ0000X0000',true,true), '');
assert.notEqual(context.validateHardwareRecord('SmartSolar30','Bluetooth LE','AA:BB:CC:DD:EE:30','','','HQ0000X0000',false,false), '');
assert.notEqual(context.validateHardwareRecord('SmartSolar30','Bluetooth LE','bad-address','','','HQ0000X0000',true,true), '');
assert.notEqual(context.validateHardwareRecord('SmartSolar30','Bluetooth LE','AA:BB:CC:DD:EE:30','wrong','123456','HQ0000X0000',true,true), '');
assert.notEqual(context.validateHardwareRecord('SmartSolar30','Bluetooth LE','AA:BB:CC:DD:EE:30','','bad','HQ0000X0000',true,false), '');
assert.equal(context.validateHardwareRecord('ProStar40','Ethernet','192.0.2.1','','','',false,false), ''); // The ProStar supports its commissioned EMC-1 Ethernet gateway.
assert.notEqual(context.validateHardwareRecord('ProStar40','Ethernet','not-an-address','','','',false,false), ''); // Reject an invalid gateway address.
context.settings.modular_devices = [];
context.settingsLoadError = 'Connection failed';
assert.ok(context.settingsView().includes('retrySettings'));
assert.ok(!context.settingsView().includes('settingsForm'), 'failed settings load cannot expose fallback values for saving');
context.settingsLoadError = '';
context.settings.modular_devices = structuredClone(configuredSample);
context.settings.battery_chemistry='lifepo4'; // Check storage targets only on an explicitly selected lithium profile.


context.state.solar_automation.surplus_heating_command_on = true;
assert.ok(!context.commandDeck().includes('Surplus water heating'));
assert.equal(context.controlsView().includes('Water Heating'),false,'the final relay map has no dedicated water-heating command'); // The unassigned solar policy cannot commandeer a board output.
assert.match(context.equipmentPolicyFields('battery',context.settings),/name="soc_low_pct"[^>]*step="0\.1"/); // Storage starts at the editable lower percentage.
assert.match(context.equipmentPolicyFields('battery',context.settings),/name="soc_high_pct"[^>]*step="0\.1"/); // The upper control independently sets the stop threshold.

const previousAcContactReadings=context.state.ac_flow;context.state.ac_flow={...previousAcContactReadings,source_b_available:false,vehicle_power_available:false}; // Supply confirmed idle contacts for the two configured charging inputs.
const preservedFlowRecords = structuredClone(context.settings.modular_devices); // Restore the registry after checking visibility through real configured identities.
assert.ok(context.commandDeck().includes('data-device="line_power"') && context.commandDeck().includes('data-device="renogy"')); // The AC charger and Renogy are selected from their configured records.
assert.ok(context.reserveGauge().includes('data-page="battery"')); // The gauge opens the battery view.
for (const device of context.settings.modular_devices.filter(d => d.id === 'line_power' || d.id === 'renogy')) device.enabled = false; // Disable both local chargers without replacing the full registry.
assert.ok(!context.commandDeck().includes('data-device="line_power"') && !context.commandDeck().includes('data-device="renogy"')); // Removing their authorization removes them from the diagram.
context.state.ac_flow=previousAcContactReadings; // Restore the previous contact snapshot.
context.settings.modular_devices = preservedFlowRecords; // Preserve the following tests' independent fixture.

const savedGeneratorForVisibility = context.state.generator;
const savedGeneratorInstallSetting = context.settings.generator_installed;
const savedGeneratorRegistry = context.settings.modular_devices;
context.settings.generator_installed = true;
context.settings.modular_devices = [{id:'generator',type:'Generator',system_role:true,name:'Portable generator',enabled:true}];
const savedAcFlowForVisibility = context.state.ac_flow; // The diagram reads its measured generator input from the AC snapshot.
const generatorVisible = () => context.powerNodes().includes('data-device="generator"'); // Inspect the configured source in the rendered diagram.
context.state.ac_flow = Object.assign({}, savedAcFlowForVisibility, {generator_running:false}); // A confirmed stop is still valid local feedback.
for (const phase of ['OFF','off','FAULT','fault','idle','']) { // Uncommanded inactive phases carry no generator activity.
  context.state.generator = {installed:true,phase,command_on:false,running_known:true,running:false}; // Supply the independent controller state.
  assert.equal(context.generatorLive(), false); // A stopped source is inactive.
  assert.equal(generatorVisible(), true); // Preserve the configured, measured Source B alternative.
}
for (const phase of ['starting','warmup','running','cooldown','stopping']) { // Check every active phase with normalized case.
  context.state.generator = {installed:true,phase:phase.toUpperCase(),command_on:false,running:false}; // Do not synthesize AC feedback from a phase.
  assert.equal(context.generatorLive(), true); // Active controller phases remain inspectable.
}
context.state.ac_flow.generator_running = null; // Explicitly withhold running feedback from the diagram.
assert.equal(generatorVisible(), false); // A command or phase cannot invent measured AC presence.
context.state.generator = {installed:true,phase:'FAULT',command_on:true,running:false}; // A start command remains active through a fault.
assert.equal(context.generatorLive(),true); // The state helper retains the commanded activity.
context.state.ac_flow.generator_running = true; // Publish physical running feedback.
context.state.generator = {installed:true,phase:'OFF',command_on:false,running:true}; // Test a contradictory phase independently.
assert.ok(context.generatorLive() && generatorVisible()); // Measured running remains visible.
context.flags.generator = false; // Hide the registered generator.
assert.equal(generatorVisible(), false); // Visibility settings still apply with fresh feedback.
context.flags.generator = true; // Restore normal per-device visibility.
context.state.ac_flow = savedAcFlowForVisibility; // Avoid leaking the AC evidence into other fixtures.
context.state.generator = savedGeneratorForVisibility;
if (savedGeneratorInstallSetting === undefined) delete context.settings.generator_installed;
else context.settings.generator_installed = savedGeneratorInstallSetting;
if (savedGeneratorRegistry === undefined) delete context.settings.modular_devices;
else context.settings.modular_devices = savedGeneratorRegistry;
console.log('PASS: generator activity and measured AC diagram presence track their respective inputs');

context.state = context.disconnectedState();
assert.equal(context.powerFlowSolarControllers().length, 0);
assert.equal(context.batteryLive(), false);
assert.equal(context.loadsLive(), false);
assert.equal(context.renogyLive(), false);
assert.ok(!context.powerNodes().includes('data-device="battery"'), 'disconnected battery is hidden from live Power Flow');
assert.ok(!context.powerNodes().includes('data-device="loads"'), 'unmeasured loads remain hidden');

let particles = 0;
const drawing = new Proxy({}, {get(target, name) { if (name === 'arc') return () => particles++; return () => {}; }, set() { return true; }});
context.ribbon(drawing, {x: 0, y: 0}, {x: 200, y: 100}, 0, 2, 'battery');
assert.equal(particles, 0, 'zero watts must not animate');
context.ribbon(drawing, {x: 0, y: 0}, {x: 200, y: 100}, 400, 2, 'battery');
assert.ok(particles > 0, 'positive watts must animate');
{ // Every bright trail should wrap at a whole number of periods, including on a curved wire.
 const lengths=[],curve={c1:{x:0,y:65},c2:{x:200,y:35}},start={x:0,y:0},end={x:200,y:100}; // Use an asymmetric screen distance to expose phase discontinuities.
 const context2d=new Proxy({setLineDash(parts){if(parts.length)lengths.push(parts[0]+parts[1]);}},{get(obj,key){return key in obj?obj[key]:()=>{};}}); // Observe native dash geometry without touching a real device.
 context.ribbon(context2d,start,end,400,2,'curved-test',{route:curve}); // Use the live renderer with an explicit path.
 assert.equal(lengths.length,3);for(const spacing of lengths){const periods=context.flowRouteLength(start,end,curve)/spacing;assert.ok(Math.abs(Math.round(periods)-periods)<1e-6);} // A reset should be invisible at the end of a cycle.
} // End trail continuity check.
particles = 0;
context.motionReduced.matches = true;
context.ribbon(drawing, {x: 0, y: 0}, {x: 200, y: 100}, 400, 2, 'battery');
assert.equal(particles, 0, 'reduced motion must suppress particles');

// Exercise every dedicated history panel and real numeric/time axes.
context.state=structuredClone(context.mock);
context.settings.modular_devices=[
  {id:'TriStar60',type:'TriStar60',name:'TriStar60',enabled:true},
  {id:'SmartSolar30',type:'SmartSolar30',name:'SmartSolar30',enabled:true},
  {id:'ProStar40',type:'ProStar40',name:'ProStar40',enabled:true},
  {id:'jbd',type:'JBD',name:'Battery',role:'House battery',enabled:true},
  {id:'dc_load_meter',type:'SmartShunt',name:'Camper DC loads',role:'Camper DC loads',enabled:true}
];
context.historyTab='cells';
assert.equal(context.equipmentDefinitions()[0].options.length,4);
assert.equal(context.equipmentDefinitions().length,2);
context.historyTab='battery'; assert.ok(context.equipmentDefinitions().length>=4);
context.historyTab='performance'; assert.ok(context.equipmentDefinitions().length>=6);
context.historyTab='loads'; assert.equal(context.equipmentDefinitions().length,2);
context.historyTab='daily';
context.dailyHistoryData=[{epoch:1800000000,controller:'SmartSolar30',yield_kwh:1,quality:'calculated',partial:false},{epoch:1800000000,controller:'SmartSolar30',yield_kwh:2,quality:'calculated',partial:false},{epoch:1800000000,controller:'TriStar60',yield_kwh:null,quality:'calculated',partial:true}];
assert.equal(context.dailyGroups('all')[0].yield_kwh,2,'duplicate rollover rows do not double energy');
assert.equal(context.dailyGroups('all')[0].partial,true,'missing controller cannot become a measured zero');
assert.ok(context.dailyHistoryMarkup().includes('Daily solar generation')); // The active daily surface names its chart directly.
assert.ok(context.dailyHistoryMarkup().includes('concept-plot')); // The current chart keeps its accessible compact plot.
let chargeReport='';const realReport=context.showDeviceDetail; // Use the equipment sheet consumed by Overview.
context.showDeviceDetail=(title,body)=>{chargeReport=body}; // Capture only rendered detail.
try{context.detail(context.installedSolarControllers()[0].id)}finally{context.showDeviceDetail=realReport} // Restore the real presenter.
assert.ok(chargeReport.includes('Battery voltage')); // Confirm battery readings remain in the charger sheet.
assert.match(chargeReport,/<h3>Solar input<\/h3>[\s\S]*?<span>Voltage<\/span>\s*<b>[^<]+<\/b>/); // The group heading names this circuit and its first row contains the independent input voltage.
assert.ok(context.controllersView().includes('class="solar-summary"'),'each charger has a native summary button'); // Complete readings are in the selected equipment sheet.
{ // Cover the existing battery and transfer detail reports without fabricating an environment device.
  const savedDetailState=context.state,savedDetailSettings=context.settings,savedDetailPresenter=context.showDeviceDetail; // Restore both registry and telemetry after the read-only reports.
  const detailReports={}; // Keep each production sheet body for focused assertions.
  context.showDeviceDetail=(title,body,opener,icon,reading,label)=>{detailReports[title]=[label,reading,body].join(' ')}; // Capture the same presenter used by the dashboard modal.
  try { // Exercise fresh, stale and transfer feedback through production renderers.
    context.state=structuredClone(savedDetailState); // Start with the current preview snapshot and configured records.
    context.detail('battery'); // Open the configured Battery report through the normal detail dispatcher.
    assert.ok(detailReports.Battery.includes('State of charge'),'Battery details retain the configured pack reading'); // Preserve the existing Battery detail surface.
    assert.ok(detailReports.Battery.includes('Pack readings'),'Battery details keep the electrical group separate'); // Keep the report hierarchy stable.
    context.state.battery.jbd.fresh=false; // Expire only the live pack sample while retaining its configured identity.
    context.detail('battery'); // Re-render the same report with stale telemetry.
    assert.match(detailReports.Battery,/Voltage[\s\S]*Unavailable/,'stale Battery telemetry is not presented as current'); // Keep stale readings explicit.
    const transfer=context.transferDetailReadings(); // Read the transfer report without sending a source command.
    assert.match(transfer,/Supplying source[\s\S]*Camper AC output/,'transfer details include source and output feedback'); // Keep the two supervised sides together.
    assert.match(transfer,/Inverter input[\s\S]*Line Power input/,'transfer details distinguish both source inputs'); // Preserve independent input evidence.
    context.settings=structuredClone(savedDetailSettings); // Return to the installed registry before checking optional climate visibility.
    assert.equal(context.configuredType('JRTH424').length,0,'uncommissioned climate sensors are not added to the registry'); // Do not invent an environment identity.
 assert.equal(context.configuredType('XY-MD02').length,0,'a supported sensor is not an installed sensor'); // Empty registries stay empty.
    const climateView=context.settingsView(); // Render the current Settings surface from that registry.
    assert.doesNotMatch(climateView,/XY-MD02|JRTH424|Humidity|Cabin temperature|Freeze protection/,'absent climate readings stay hidden');assert.match(climateView,/data-cabin-thermostat/,'thermostat setup is reachable with no sensor'); // Keep the entry, not a fabricated measurement.
  } finally { // Leave later runtime checks on their original state and presenter.
    context.state=savedDetailState;context.settings=savedDetailSettings;context.showDeviceDetail=savedDetailPresenter; // Restore shared fixtures even if an assertion fails.
  }
} // End installed detail and absent-climate coverage.
for(const title of ['Overview','Battery','Solar','History','Controls','Settings'])assert.match(context.sectionTitle('',title,''),new RegExp('<h1[^>]*>'+title+'</h1>')); // Every tab uses the visible navigation title.
for(const id of ['overview','battery','controllers','history','controls','settings']) assert.match(context.navigationSymbol(id),/<svg[^>]+aria-hidden="true"[^>]*>[\s\S]+<\/svg>/); // Each labeled tab has its own decorative navigation symbol.
for(const [sample,text,tone] of [[{pin_known:true,pin_high:true},'Output on','charging'],[{pin_known:true,pin_high:false},'Output off','stopped'],[{pin_known:true,pin_high:false,requested_high:true},'Output off · Commanded on','stopped'],[{latch_known:true,latch_high:true,requested_high:false},'Output unknown · Commanded off','unavailable'],[{},'Output unknown','unavailable']]){ // Exercise independent request, latch and pin evidence.
  const feedback=context.relayOutputFeedback(sample);assert.equal(feedback.label,text);assert.equal(feedback.tone,tone); // Every state has text and a shape.
} // End relay evidence scenarios.
const savedHistoryRows=context.dailyHistoryData,savedHistoryKey=context.dailyDataKey;context.dailyHistoryData=[];context.dailyDataKey=''; // Model a cold selected period without discarding the test fixture.
assert.equal(context.dailyGroups('all').length,0);assert.match(context.dailyHistoryMarkup(),/concept-empty[\s\S]*Loading recorded solar energy/);assert.doesNotMatch(context.dailyHistoryMarkup(),/class="daily-column/); // A cold view shows bounded loading copy and no fabricated day bars.
context.dailyHistoryData=savedHistoryRows;context.dailyDataKey=savedHistoryKey; // Restore the observed records.
{ // A dropped Year request must not report an empty solar history.
 const keys=['page','historyTab','dailyHistoryRange','dailyDataKey','dailyHistoryError','dailyFailedKey','dailyRetryAt','dailyHistoryLoading','dailyHistoryData','PREVIEW','loadDailyHistory','dashboardSettingsRead','refreshInFlight','historySolarScope']; // Isolate the simulated outage.
 const prior=Object.fromEntries(keys.map(k=>[k,context[k]])); // Preserve subsequent fixtures.
 Object.assign(context,{page:'history',historyTab:'daily',dailyHistoryRange:'365d',dailyDataKey:'solar|7d',dailyHistoryError:true,dailyFailedKey:'solar|365d',dailyHistoryLoading:false,dailyHistoryData:[],historySolarScope:'all'}); // The old week is not a year.
 const failed=context.dailyHistoryMarkup();assert.match(failed,/load solar history/);assert.doesNotMatch(failed,/No recorded solar energy/); // A failed transfer says why the chart is missing.
 let attempts=0;Object.assign(context,{PREVIEW:false,dashboardSettingsRead:null,refreshInFlight:false,dailyRetryAt:Date.now()+30000,loadDailyHistory(){attempts++;}}); // Count retries without contacting a controller.
 context.retryVisibleCalendar();assert.equal(attempts,0);context.dailyRetryAt=0;context.retryVisibleCalendar();assert.equal(attempts,1); // Recover without leaving History.
 context.dailyHistoryLoading=true;context.retryVisibleCalendar();assert.equal(attempts,1); // A pending read owns its request.
 Object.assign(context,{PREVIEW:true,dailyHistoryLoading:false,dailyDataKey:'solar|365d',dailyFailedKey:'',dailyHistoryError:false}); // A successful response can genuinely be empty.
 assert.match(context.dailyHistoryMarkup(),/No recorded solar energy/); // An empty year is distinct from a failed transfer.
 context.dailyHistoryData=[{epoch:context.historyDayStart(Date.now()/1000)-180*86400,controller:'TriStar60',yield_kwh:0.25,quality:'calculated'}]; // One older day outside the 90-day range.
 assert.equal(context.conceptPlot().total,250);assert.match(context.dailyHistoryMarkup(),/data-obs-bar-start/); // Confirm the annual bar and watt-hours.
 Object.assign(context,prior); // Restore the earlier data and selection.
} // End recovery regression.
const archivedDay=1700028000,daySeconds=86400; // Model a selected range entirely before the workstation's current date.
const priorBounds=context.dailyCycleExportBounds(new Set([archivedDay+daySeconds,archivedDay]),archivedDay+20*daySeconds); // Pass the dates out of order to exercise the endpoint calculation.
assert.equal(priorBounds.from,archivedDay);assert.equal(priorBounds.to,archivedDay+daySeconds*2-1); // Both archived days are included exactly.
assert.equal(context.dailyCycleExportBounds(new Set([archivedDay]),archivedDay+423).to,archivedDay+423); // An unfinished day ends at the current sample time.
{ // Returning from History cannot replace section navigation with a disconnect message.
  const preview=context.PREVIEW, previousError=context.stateLoadError; // Preserve the other control fixtures.
  context.PREVIEW=false;context.stateLoadError='Refreshing live readings'; // Hold back the next fresh response.
  const pending=context.controlsView(); // Render exactly the first frame after leaving History.
  assert.equal((pending.match(/data-control-section=/g)||[]).length,3); // All three selectors stay visible.
  assert.doesNotMatch(pending,/disconnected|data-relay-detail|data-command=|data-override-mode/); // Avoid false alarms and stale commands.
  context.stateLoadError='read failed';assert.match(context.controlsView(),/Controls unavailable while disconnected/); // Preserve actual failure feedback.
  context.PREVIEW=preview;context.stateLoadError=previousError; // Restore normal controls.
} // End the refresh regression case.
const primaryControls=['equipment','terminals','relays'].map(section=>{context.controlSection=section;return context.controlsView()}).join(''); // Read the three independent views.
context.controlSection='equipment'; // Render the installed-equipment workflow.
assert.equal((primaryControls.match(/class="equipment-bank"/g)||[]).length,1); // Use one aligned bank for equipment switches.
const priorities=context.controlsView().split('class="equipment-bank"')[0]; // Inspect the controls before the equipment list.
assert.match(priorities,/mode-summary[\s\S]*source-choice[\s\S]*class="battery-bank"[\s\S]*>Battery<\/h2>[\s\S]*Charge FET[\s\S]*Discharge FET/); // Keep the same source order at every width.
assert.equal((primaryControls.match(/class="battery-bank"/g)||[]).length,1); // The equipment tab owns a single Battery group.
assert.equal((primaryControls.match(/data-input-lamp=/g)||[]).length,24); // Each view has the same eight indicators.
  assert.equal((primaryControls.match(/class="solar-bank"/g)||[]).length,1); // One aligned list includes all chargers.
  assert.equal((primaryControls.match(/class="obs-history-context"><span>Digital inputs/g)||[]).length,3); // Match History across all Controls sections.
context.selectedInput=1;assert.match(context.controlsView(),/id="inputDetail"><strong>DI1 .*Equipment state.*Input.*Updated/);context.selectedInput=0; // Lamp details are read-only and channel-specific.
assert.equal((primaryControls.match(/class="control-row output-command"/g)||[]).length,8); // Preserve all eight override rows.
assert.equal((primaryControls.match(/data-relay-channel="[1-8]" data-relay-mode=/g)||[]).length,16); // Every row renders both Output and Auto actions.
assert.equal((primaryControls.match(/data-input-channel=/g)||[]).length,8); // Preserve all eight digital inputs.
assert.ok(primaryControls.includes('Relay overrides')&&primaryControls.includes('Digital inputs')&&!primaryControls.includes('<details')); // All normal and service commands are directly accessible.
for(let channel=1;channel<=8;channel++){assert.ok(primaryControls.includes('aria-label="RO'+channel+' '));assert.ok(primaryControls.includes('Input '+channel))} // Check the actual switch label and its matching input.
assert.ok(!primaryControls.includes('Relay evidence'));
assert.doesNotMatch(html,/Physical wiring still needs field verification/,'field-wiring verification caveat is not normal UI copy');
const savedSolarManualSettings = structuredClone(context.settings);
const savedSolarManualState = structuredClone(context.state);
context.settings.modular_devices = [
  {id:'TriStar60',type:'TriStar60',name:'TriStar60',role:'Solar charging',enabled:true},
  {id:'SmartSolar30',type:'SmartSolar30',name:'SmartSolar30',role:'Solar charging',enabled:true},
  {id:'ProStar40',type:'ProStar40',name:'ProStar40',role:'Solar charging',enabled:true}
];
context.state = structuredClone(context.mock);
context.state.controllers[0].charging_enabled = true;
context.state.controllers[1].charging_enabled = true;
context.state.controllers[2].charging_enabled = null;
context.state.controllers[2].fresh = false;
context.state.controllers[2].control_online = false;
context.state.controllers[2].health = 'stale';
const solarManualControls = context.solarControllerControlCards();
assert.equal((solarManualControls.match(/class="quick-item solar-controller-command"/g)||[]).length,3,'each enabled configured solar controller gets one manual card');
assert.equal((solarManualControls.match(/data-solar-controller=/g)||[]).length,3,'each configured solar charger has one permission switch');
assert.equal((solarManualControls.match(/>Auto<\/button>/g)||[]).length,0,'solar controller cards do not inherit relay Auto');
assert.match(solarManualControls,/aria-checked="true"[^>]*data-solar-controller="TriStar60" data-solar-value="false"/,'an enabled live charger offers to turn off');
assert.doesNotMatch(solarManualControls,/data-solar-controller="TriStar60"[^>]* disabled/,'verified live controller controls are actionable');
assert.match(solarManualControls,/data-solar-controller="SmartSolar30"[^>]* disabled/,'monitoring-only controller controls are unavailable');
assert.equal((solarManualControls.match(/data-solar-controller="SmartSolar30"[^>]* disabled/g)||[]).length,1,'the switch is disabled on a monitoring-only charger'); // Check the capability expressed by the controls.
assert.match(solarManualControls,/data-solar-controller="ProStar40"[^>]* disabled/,'offline controller controls are unavailable');
context.settings.modular_devices = [{id:'TriStar60',type:'TriStar60',name:'TriStar60',role:'Solar charging',enabled:true},{id:'SmartSolar30',type:'SmartSolar30',name:'SmartSolar30',role:'Solar charging',enabled:false}];
assert.equal(context.solarControllerControlCards().match(/solar-controller-command/g).length,1,'disabled configured controllers do not receive a control card');
context.settings = savedSolarManualSettings;
context.state = savedSolarManualState;
const savedSettingsForCanonicalRoles = structuredClone(context.settings); // Restore the selected equipment after exercising the board map.
const savedStateForCanonicalRoles = structuredClone(context.state); // Keep the preview feedback isolated.
context.settings = Object.assign({}, context.settings, { // Configure the commissioned single-assist topology with an editable generator channel.
  inverter_do:1, ats_transfer_assist_do:2, ac_charger_do:3, camper_dc_do:4, fan_do:5, renogy_do:6, generator_do:7, spare_do:8, // Assign distinct outputs.
  source_a_di:1, source_b_di:2, camper_ac_di:3, ats_position_a_di:4, ats_position_b_di:5, vehicle_power_di:6, generator_feedback_di:7, spare_di1:8, spare_di2:0, // Assign distinct feedback inputs.
  ats_output_feedback:false, modular_devices:[{id:'jbd',type:'JBD',name:'Battery',enabled:true},{id:'inverter',type:'Inverter',system_role:true,name:'Inverter',enabled:true}] // Exercise board roles independently of optional device cards.
}); // Finish the independent settings fixture.
context.state=structuredClone(context.mock); // Supply normal board samples.
context.controlSection='terminals';const canonicalControls=context.controlsView(), canonicalOutputCards=context.outputCommandCards(); // Inspect the terminal list.
context.controlSection='equipment'; // Render through the ordinary Controls entry point.
for (const [channel,name] of ['Source A AC Present','Source B AC Present','Camper AC Output Present','ATS Position A','ATS Position B','Vehicle Power Available','Generator Feedback','Spare'].entries()) { // Map every input to its saved channel.
  assert.equal(context.localChannelRole('inputs',channel+1).name,name); // Resolve the current feedback label.
  assert.ok(canonicalControls.includes(name)); // The input is visible without opening another menu.
}
for (const [index,role] of ['inverter-remote','ats-transfer-assist','ac-charger-enable','camper-dc','fan','renogy-enable','generator','spare-output'].entries()) { // Retain each independent output role.
  const channel=index+1; // Relay channels are one-based.
  assert.equal(context.localChannelRole('outputs',channel).builtIn,role); // Labels follow configured assignment.
  for (const mode of ['on','off','auto']) { // Check all three states through their available actions.
    const card=context.relayOutputButtons(channel,mode,false,{mode,pin_known:true,pin_high:true}); // A high terminal offers one manual Off action in automatic mode.
    assert.equal((card.match(/role="switch"/g)||[]).length,2);assert.ok(card.includes('data-relay-channel="'+channel+'" data-relay-mode="'+(mode==='auto'?'on':'auto')+'"')); // Every output has an independent Auto switch.
    assert.match(card,/aria-label="RO\d+ automatic control"/); // Auto remains visible and named beside the output switch.
    assert.match(card,/aria-checked="true"[^>]+data-relay-mode="off"/); // A relay still high after Off must never send On on the next tap.
    const low=context.relayOutputButtons(channel,mode,false,{mode,pin_known:true,pin_high:false}); // Supply an independent measured low terminal.
    assert.ok(low.includes('aria-checked="false"')&&low.includes('data-relay-mode="'+(mode==='on'?'off':'on')+'"')); // Cancel pending starts, otherwise switch a low relay on.
  } // End channel mode checks.
}
assert.ok(primaryControls.includes('Equipment')&&primaryControls.includes('Relay overrides')); // The Equipment and Relays views both have titles.
context.settings.generator_do=0;context.settings.generator_feedback_di=0; // Explicitly unassign both configurable roles.
assert.equal(context.localChannelRole('outputs',7),null);assert.equal(context.localChannelRole('inputs',7),null); // Unassigned channels no longer acquire a device role.
context.settings.ats_output_feedback=true; // Use camper output voltage as the physical transfer confirmation.
assert.equal(context.localChannelRole('inputs',4).name,'ATS A Contact'); // Contacts are described separately from output feedback.
context.state.ac_flow=Object.assign({},context.state.ac_flow,{feedback_basis:'output_voltage',supplying_source:'source-b',source_b_available:true,ats_output_ac_valid:true,generator_running:false}); // Model a confirmed line supply.
context.state.inverter_remote={automatic:false}; // Keep manual selection feedback independent.
let acCard=context.acTransferControlMarkup(true); // Both AC destinations share one switch.
assert.ok(acCard.indexOf('Line Power</span>')<acCard.indexOf('role="switch"')&&acCard.indexOf('role="switch"')<acCard.lastIndexOf('Inverter</span>')); // Render actual transfer controls.
assert.match(acCard,/role="switch"[^>]*aria-checked="false"[^>]*data-command-value="source-a"/); // Line Power can be switched to inverter power.
assert.doesNotMatch(acCard,/>Off<\/button>/); // The source selector has no isolation command.
assert.ok(context.controlsView().includes(context.acTransferControlMarkup(true))); // Controls uses the same transfer component.
context.state.ac_flow.source_b_available=false;context.state.ac_flow.ats_output_ac_valid=false; // Lose physical AC feedback.
acCard=context.acTransferControlMarkup(true); // Rerender using the changed state.
assert.match(acCard,/aria-checked="false"[^>]*data-command-value="source-a"/); // Confirmed AC off can still request the inverter.
assert.doesNotMatch(acCard,/data-command-value="source-b"/); // A dead input is never requested.
context.settings=savedSettingsForCanonicalRoles;context.state=savedStateForCanonicalRoles; // Restore the following editor fixture.
console.log('PASS: saved board channels, direct relay overrides and feedback-based AC source selection'); // Identify the covered user flows.
assert.equal(context.validateHardwareRecord('Renogy','Board I/O','board','','','0,8,1,1',false,false),'');
assert.ok(context.validateHardwareRecord('Renogy','Board I/O','board','','','9,0,1,1',false,false),'out-of-range local channel is rejected');
assert.ok(context.validateHardwareRecord('Renogy','Ethernet','board','','','1,1,1,1',false,false),'local equipment cannot use a network transport');
const previousSettingsForLocal = context.settings;
const previousStateForLocal = context.state;
const reservedLocalSettings = { ...structuredClone(previousSettingsForLocal),
  renogy_di:0,line_power_di:0,generator_running_di:0,inverter_ac_di:0,
  renogy_do:0,generator_do:0,inverter_do:0,fan_do:0,surplus_heating_do:0,
  modular_devices:[]
};
context.settings = reservedLocalSettings;
context.state = structuredClone(context.mock);
context.page = 'settings';
const savedLocalQuerySelector=context.document.querySelector;
const wizardErrorElement={textContent:''},wizardSubmitElement={disabled:false,textContent:''};
const controlsForm={querySelectorAll:()=>[],querySelector:selector=>selector==='#wizardError'?wizardErrorElement:selector==='button[type=submit]'?wizardSubmitElement:null}; // The open editor owns these fields.
context.document.querySelector=selector=>selector==='#modal.open form#hardwareWizard'?controlsForm:selector==='[data-device-page] form#hardwareWizard'?null:element; // Expose only one hardware editor.
context.hardwareWizard = {id:'',step:1,type:'Renogy',name:'Vehicle charger',role:'Vehicle charging',icon:'truck',transport:'Board I/O',address:'board',serial:'',key:'',enabled:true,input:6,output:8,input_low:true,output_high:true};
context.saveHardwareWizard({preventDefault(){}});
assert.equal(context.settings.modular_devices.length,1,'the actual preview wizard handler adds local equipment');
assert.equal(context.settings.modular_devices[0].serial,'6,8,1,1','input/output channels and polarities are saved together');
const renogyRecord=context.settings.modular_devices[0];
assert.match(context.localAssignmentError({id:'line_power',type:'AC Charger',system_role:true,enabled:true,input:6,output:0},context.settings.modular_devices),/assigned to another device/,'input channel collision is rejected');
assert.match(context.localAssignmentError({id:'generator',type:'Generator',system_role:true,enabled:true,input:0,output:8},context.settings.modular_devices),/assigned to another device/,'a second supported Board I/O output cannot reuse Renogy channel 8');
assert.equal(context.localAssignmentError({id:'line_power',type:'AC Charger',system_role:true,enabled:true,input:8,output:0},context.settings.modular_devices),'','input and output channel numbers belong to separate banks');
assert.equal(context.localAssignmentError({id:'renogy',type:'Renogy',system_role:true,enabled:true,input:6,output:8},context.settings.modular_devices),'','editing a device may retain its own assigned channels');
context.hardwareWizard = {id:'',step:1,type:'AC Charger',name:'Line Power charger',role:'Line Power charging',icon:'line_power',transport:'Board I/O',address:'board',serial:'',key:'',enabled:true,input:6,output:0,input_low:true,output_high:true};
context.saveHardwareWizard({preventDefault(){}});
assert.match(wizardErrorElement.textContent,/assigned to another device/,'the preview save handler reports an occupied channel');
assert.equal(context.settings.modular_devices.length,1,'a rejected preview save does not add a conflicting device');
context.hardwareWizard.input=8;
context.saveHardwareWizard({preventDefault(){}});
assert.equal(context.settings.modular_devices.length,2,'the preview save handler accepts an input channel whose number matches another output');
context.hardwareWizard = {id:'',step:1,type:'Inverter',name:'AC loads',role:'Inverter monitoring',icon:'loads',transport:'Board I/O',address:'board',serial:'',key:'',enabled:true,input:0,output:6,input_low:true,output_high:true};
context.renderHardwareWizard();
const inverterWizardMarkup=element.innerHTML;
const inverterOutputStart=inverterWizardMarkup.indexOf('name="setup_output"');
const inverterOutputMarkup=inverterWizardMarkup.slice(inverterOutputStart,inverterWizardMarkup.indexOf('</select>',inverterOutputStart));
assert.match(inverterOutputMarkup,/<option value="6" selected>RO6<\/option>/); // Preserve the actual selected inverter output.
assert.equal((inverterOutputMarkup.match(/<option /g)||[]).length,9,'Offer the same eight physical outputs and None as other board equipment'); // All supported assignments remain available.
assert.equal(context.validateHardwareRecord('Inverter','Board I/O','board','','','0,6,1,1',false,false),''); // Identity edits can preserve a valid existing channel.
context.hardwareWizard.output=8; // Attempt to steal the previously assigned Renogy output.
context.saveHardwareWizard({preventDefault(){}});
assert.match(wizardErrorElement.textContent,/assigned to another device/,'the preview rejects a conflicting inverter output'); // Shared ownership is enforced for the inverter too.
assert.equal(context.settings.modular_devices.length,2,'output conflict does not alter configured hardware');
context.settings.modular_devices[1].name='Dock charger';
context.settings.modular_devices.push({id:'generator',type:'Generator',system_role:true,name:'Portable generator',role:'Generator',serial:'3,3,1,1',enabled:true});
context.settings.modular_devices.push({id:'inverter',type:'Inverter',system_role:true,name:'AC loads',role:'Inverter monitoring',serial:'4,7,1,1',enabled:true});
const extraLocalRecords=[
  {id:'vehicle-extra',type:'Renogy',name:'Second vehicle charger',icon:'truck',serial:'5,0,1,1',enabled:true},
  {id:'line_power-extra',type:'AC Charger',name:'Dock charger 2',icon:'line_power',serial:'7,0,1,1',enabled:true},
  {id:'generator-extra',type:'Generator',name:'Backup generator contact',icon:'generator',serial:'2,1,1,1',enabled:true},
  {id:'inverter-extra',type:'Inverter',name:'Auxiliary inverter',icon:'loads',serial:'1,0,1,1',enabled:true}
];
context.settings.modular_devices.push(...extraLocalRecords);
context.state.local_devices=[
  {id:'vehicle-extra',enabled:true,input:5,output:0,feedback_known:true,active:true,command_on:null,latch_on:null,pin_on:null},
  {id:'line_power-extra',enabled:true,input:7,output:0,feedback_known:true,active:false,command_on:null,latch_on:null,pin_on:null},
  {id:'generator-extra',enabled:true,input:2,output:1,feedback_known:false,active:null,command_on:false,latch_on:null,pin_on:null},
  {id:'inverter-extra',enabled:true,input:1,output:0,feedback_known:true,active:true,command_on:null,latch_on:null,pin_on:null}
];
let extraPowerNodes=context.powerNodes();
assert.ok(extraPowerNodes.includes('data-device="vehicle-extra"')&&extraPowerNodes.includes('Second vehicle charger'));
assert.ok(extraPowerNodes.includes(context.glyph('truck')),'extra local equipment uses its configured icon');
assert.ok(extraPowerNodes.includes('data-device="inverter-extra"')&&extraPowerNodes.includes('Auxiliary inverter'),'active inverter feedback adds a named local node');
assert.ok(!extraPowerNodes.includes('data-device="line_power-extra"'),'inactive local feedback stays hidden from Power Flow');
assert.ok(!extraPowerNodes.includes('data-device="generator-extra"'),'unknown local feedback stays hidden from Power Flow');
assert.equal(context.liveFlowWatts('vehicle-extra'),null,'contact-only equipment has no measured power value to animate');
const inverterFlow=context.flowEndpoints('inverter-extra',{x:1,y:2},{x:3,y:4},{x:5,y:6},context.liveFlowWatts('inverter-extra'));
assert.deepEqual(JSON.parse(JSON.stringify(inverterFlow)),{from:{x:5,y:6},to:{x:3,y:4},watts:0},'unmeasured inverter feedback has no watt flow or animation');
assert.ok(context.outputCommandCards().includes('data-relay-channel="1"')); // Independent devices use numbered override controls.
const previousEquipmentPage=context.page;context.page='overview'; // Open the equipment detail through the dashboard.
function inspectDevicePage(id){ // These assertions exercise the sheet content; the interaction suite owns browser event bindings.
  const bind=context.bindDynamic;context.bindDynamic=()=>{}; // The fixture supplies a modal without a full document.
  try{context.detail(id);element.innerHTML=context.devicePageMarkup();assert.match(element.innerHTML,/data-device-page-back/);assert.doesNotMatch(element.innerHTML,/View history/i)}finally{context.bindDynamic=bind;} // Read the full page rendered by the real device route. // Restore binding even when a detail assertion fails.
}
inspectDevicePage('generator-extra');
assert.ok(element.innerHTML.includes('Backup generator contact')&&element.innerHTML.includes(context.glyph('generator')),'local detail uses the saved name and icon');
assert.match(element.innerHTML,/Feedback[\s\S]*Unavailable/); // Unknown feedback cannot masquerade as an active circuit.
assert.match(element.innerHTML,/Requested[\s\S]*Off/); // Display the actual command independently.
assert.doesNotMatch(element.innerHTML,/Output latch|Output pin/); // Engineering-only terms stay in diagnostics.
assert.ok(!element.innerHTML.includes('data-command-target="generator"')); // An independent contact cannot operate the system generator.
inspectDevicePage('inverter-extra');
assert.ok(element.innerHTML.includes('Auxiliary inverter')&&element.innerHTML.includes(context.glyph('loads')),'inverter detail uses the saved name and configured icon');
assert.match(element.innerHTML,/Feedback[\s\S]*Active/); // Keep the independent circuit status.
assert.doesNotMatch(element.innerHTML,/Requested/); // Input-only equipment has no output to claim.
context.state.daily_energy={controllers:[],boundaries:[]};context.state.daily_energy.boundaries=[{controller:'_renogy',energy_wh:432},{controller:'_line_power',energy_wh:187},{controller:'_inverter_ac_load',energy_wh:53}]; // Distinguish meters by different totals.
const independent=extraLocalRecords[0];independent.display_order=0;renogyRecord.display_order=20; // Move the contact ahead of its system counterpart.
assert.equal(context.configuredLocalType('Renogy').id,renogyRecord.id); // Ordering cannot change measurement ownership.
for(const record of extraLocalRecords){ // Exercise both additional chargers, the generator and the inverter.
  assert.equal(context.liveFlowWatts(record.id),null); // No contact supplies measured watts.
  assert.match(context.deviceDailyRows(record.id),/Unavailable/); // No contact has an energy meter.
  assert.match(context.deviceHoverText(record.id),/Today: Unavailable/); // Hover and details agree on missing readings.
}
assert.match(context.deviceDailyRows(renogyRecord.id),/432 Wh/); // Preserve the primary circuit's actual reading.
assert.match(context.historySummary(),/Second vehicle charger.{0,80}Unavailable/); // Suppress unrelated energy in the summary.
context.historyTab='sources';assert.ok(!context.equipmentDefinitions().find(x=>x.id==='vehicle-extra_source').options.some(o=>o.metric==='calculated_power')); // Independent contacts have only the parameters actually logged.
context.historyTab='inverter';assert.ok(context.equipmentDefinitions().find(x=>x.id==='inverter-extra_contacts').options.some(o=>o.metric==='device_active')); // The additional inverter has a separate input series.
renogyRecord.enabled=false;assert.equal(context.configuredLocalType('Renogy'),null);assert.equal(context.liveFlowWatts(independent.id),null);renogyRecord.enabled=true; // Removing the owner never promotes the next unit.
const inverterExtra=extraLocalRecords[3];inverterExtra.enabled=false;assert.ok(!context.powerNodes().includes('data-device="inverter-extra"'));inverterExtra.enabled=true; // Removing the additional inverter hides its path.
context.page=previousEquipmentPage; // Restore the previous view.
context.state.local_devices[0].active=false;
extraPowerNodes=context.powerNodes();
assert.ok(!extraPowerNodes.includes('data-device="vehicle-extra"'),'a formerly active device disappears when input feedback turns inactive');
assert.ok(extraPowerNodes.includes('data-device="inverter-extra"'),'active independent feedback remains visible after another device turns inactive');
context.state.local_devices[0].feedback_known=false;
assert.ok(!context.powerNodes().includes('data-device="vehicle-extra"'),'unknown feedback cannot retain a local Power Flow node');
context.state.local_devices[3].active=false;
assert.ok(!context.powerNodes().includes('data-device="inverter-extra"'),'inactive inverter feedback is hidden from Power Flow');
context.state.local_devices[0].active=true;context.state.local_devices[0].feedback_known=true;context.state.local_devices[3].active=true;
console.log('PASS: additional local equipment appears in Power Flow only for known active feedback, keeps true detail states, and adds no unmeasured watt flow');
const localOutputCards=context.outputCommandCards();
assert.ok(!localOutputCards.includes('Reserved for inverter'),'removed fixed inverter reservations do not survive without a valid configured output');
assert.ok(localOutputCards.includes('Unassigned'),'channels without an enabled configured owner return to Unassigned');
assert.equal((localOutputCards.match(/class="control-row output-command"/g)||[]).length,8,'all eight numbered output cards appear exactly once');
assert.ok(!localOutputCards.includes('Electrical details'),'raw electrical diagnostics stay off the Controls page');
assert.ok(!localOutputCards.includes('AC loads'),'an invalid legacy inverter output does not claim a relay card');
context.historyTab='sources';
const localDeviceHistory=context.equipmentDefinitions().find(panel=>panel.id==='renogy_source');
assert.ok(localDeviceHistory.options.some(option=>option.metric==='device_active'&&option.unit==='bool'));
assert.ok(localDeviceHistory.options.some(option=>option.metric==='output_on'&&option.unit==='bool'));
assert.ok(context.trendsOptions().some(option=>option.id==='renogy_device_active'&&option.device==='renogy'));
assert.ok(context.trendsOptions().some(option=>option.id==='renogy_output_on'&&option.device==='renogy'));
assert.ok(context.trendsOptions().some(option=>option.id==='ac_charger_device_active'&&option.device==='ac_charger'));
context.state.daily_energy={boundaries:[{controller:'_renogy',energy_wh:432,partial:false},{controller:'_generator',energy_wh:0,partial:false}],current_day:true};
context.state.daily_energy.boundaries.forEach(record=>{record.epoch=1800000000});
assert.match(context.deviceHoverText('renogy'),/Voltage: Unavailable.*Current: Unavailable.*Today: 432 Wh/);
assert.match(context.deviceHoverText('ac_charger'),/Voltage: Unavailable.*Current: Unavailable.*Today: Unavailable/);
assert.match(context.deviceHoverText('inverter'),/Voltage: Unavailable.*(?:Load current|Current): Unavailable.*Today: Unavailable/);
assert.match(context.deviceDailyRows('generator'),/0 Wh/,'a recorded zero remains distinct from unavailable energy');
context.dailyDataKey='totals';context.dailyHistoryLoaded=true; // Mark the full ledger received before checking today's merged values.
assert.ok(context.dailyTotalsMarkup().includes('Vehicle charger'));
assert.ok(context.dailyTotalsMarkup().includes('432 Wh'));
assert.ok(context.dailyTotalsMarkup().includes('0 Wh'));
inspectDevicePage('renogy');
assert.ok(element.innerHTML.includes('Vehicle charger'),'device details use the configured local name');
assert.match(element.innerHTML,/Feedback[\s\S]*Unavailable/); // An unmetered contact exposes feedback rather than a fabricated voltmeter.
inspectDevicePage('ac_charger');
assert.ok(element.innerHTML.includes('Dock charger'),'line_power details use the configured local name');
inspectDevicePage('generator');
assert.ok(element.innerHTML.includes('Portable generator'),'generator details use the configured local name');
{ // Verify the equipment sheet's own Edit setup link routes to its saved registry record.
  const link={dataset:{device:'generator'},onclick:null};let opened=''; // Use the existing configured Generator identity without exposing credentials.
  const oldQueryAll=context.document.querySelectorAll,oldQ=context.q,oldOpen=context.detail; // Preserve the shared fixture seams.
  context.document.querySelectorAll=selector=>selector==='[data-device]'?[link]:[];context.q=()=>null;context.detail=id=>{opened=id}; // Bind only the equipment-owned setup selector.
  context.bindDynamic();assert.equal(typeof link.onclick,'function');link.onclick();assert.equal(opened,'generator'); // A detail edit opens the same device, never a generic or first record.
  context.document.querySelectorAll=oldQueryAll;context.q=oldQ;context.detail=oldOpen; // Restore the dashboard fixture.
}
console.log('PASS: local equipment history exposes configured names, explicit unavailable voltage/current, and recorded daily watt-hours');
context.hardwareWizard=null;
context.state.local_devices=[{id:renogyRecord.id,enabled:true,input:6,output:8,feedback_known:false,active:null,command_on:null}];
const localControls=['equipment','terminals','relays'].map(section=>{context.controlSection=section;return context.controlsView()}).join(''); // Read all three controls pages.
context.controlSection='equipment'; // Leave the primary controls active.
assert.ok(!localControls.includes('Device feedback unknown'),'input telemetry stays off the Controls page');
assert.ok(!localControls.includes('Input status')&&!localControls.includes('Output status'),'telemetry sections stay off the Controls page');
assert.equal((localControls.match(/class="control-row output-command"/g)||[]).length,8,'Controls keeps one numbered card per relay output');
assert.equal((localControls.match(/data-input-channel=/g)||[]).length,8,'Inputs use their own matching eight-card section'); // Count by physical input identity, independent of shared styling.
assert.equal((localControls.match(/data-terminal-output=/g)||[]).length,8,'Readback includes all eight outputs'); // Each relay receives incremental readings.
assert.equal((context.inputStateCards().match(/role="status"/g)||[]).length,8);assert.equal((context.outputCommandCards().match(/role="status"/g)||[]).length,8); // Every physical channel exposes its own status.
assert.ok(!context.settingsView().includes('Device feedback unknown'),'hardware setup does not absorb live status');
assert.ok(!context.settingsView().includes('Readback unavailable'),'hardware setup does not absorb output readback');
console.log('PASS: preview wizard accepts Board I/O setup, rejects input/output collisions, separates channels from controls, and preserves unknown feedback');
if(process.argv.includes('--local-equipment'))process.exit(0); // Run the complete local ownership and History scenarios independently of later editor fixtures.
context.settings=previousSettingsForLocal;
context.state=previousStateForLocal;
context.document.querySelector=savedLocalQuerySelector;
context.page='overview';
assert.equal(context.controllerTemperatureText({id:'SmartSolar30',type:'SmartSolar30',fresh:true,temperature_c:null}),'Not supplied by current connection');
const opt=[{id:'p',unit:'W',label:'Power'},{id:'v',unit:'V',label:'Voltage'}],points={p:[{epoch:100,value:0},{epoch:110,value:null},{epoch:200,value:200}],v:[{epoch:150,value:13}]};
const model=context.graphModel(opt,points,null,{});
{ // An invalid timestamp outside the measured month must never squeeze the valid traces.
 const end=1800000000,begin=end-30*86400,signals=Array.from({length:13},(_,i)=>({id:'t'+i,unit:'V',metric:'voltage',label:'Input '+i})); // Model the measured month with all thirteen channels visible.
 const month=Object.fromEntries(signals.map(o=>[o.id,[{epoch:begin-86400,value:3,quality:'stale'},{epoch:begin,value:12,quality:'fresh'},{epoch:end,value:13,quality:'fresh'}]])); // Discard only the stale outlier.
 const visible=context.graphModel(signals,month,null,{});assert.deepEqual(Array.from(visible.full),[begin,end]);assert.equal(visible.series.length,13); // Keep the endpoints for every trace.
}
assert.equal(model.start,100); assert.equal(model.end,200);
assert.equal(model.units.length,2); assert.ok(model.scales.W.max>=200);
assert.equal(context.historyPointValid({epoch:100,value:null}),false);
assert.equal(context.historyPointValid({epoch:100,value:5,quality:'stale'}),false);
// Axis policies preserve measured values and make direction/range explicit.
function axisFor(unit,metric,values){const o={id:'a',unit,metric,label:'Test'};return context.graphModel([o],{a:values.map((value,i)=>({epoch:100+i*60,value,quality:'fresh'}))},null,{}).scales[unit]}
assert.deepEqual(JSON.parse(JSON.stringify(axisFor('%','soc',[50,51]))),{min:0,max:100,step:25,ticks:[0,25,50,75,100]});
assert.deepEqual(JSON.parse(JSON.stringify(axisFor('bool','active',[0,1]))),{min:0,max:1,step:1,ticks:[0,1]});
for(const unit of ['A','W','Ah','Wh','kWh']){
  for(const values of [[-20,-10],[-20,30],[200,210],[0,0],[null,null],[1e6,2e6]]){
    const axis=axisFor(unit,'power',values);
    assert.ok(Number.isFinite(axis.min)&&Number.isFinite(axis.max)&&axis.max>axis.min);
    assert.ok(axis.min<=0&&axis.max>=0,'zero visible for '+unit);
    for(const value of values.filter(v=>v!==null))assert.ok(value>=axis.min&&value<=axis.max,'no clipped data');
  }
}
assert.equal(axisFor('mV','cell_delta',[2,4]).min,0);
assert.ok(axisFor('mV','cell_1',[3283,3285]).min>3200,'cell detail remains visible');
assert.equal(axisFor('V','battery_voltage',[13.13,13.17]).zoomed,true);
assert.ok(axisFor('C','temperature_1',[-12,-8]).max<0,'subzero temperature stays signed');
assert.equal(context.axisNumber(2.5,2.5),'2.5');
assert.equal(context.axisNumber(0.025,0.025),'0.025');
assert.equal(context.axisNumber(-0,0.1),'0');
assert.ok(context.axisNumber(2000000,500000).includes('M'));
assert.equal(context.historyAxisUnit('bool'),'State');
assert.equal(model.units[1],opt[1].unit); // The overlay retains the second series axis after zoom.
assert.equal(context.graphModel(opt,{},null,{}).hasTimes,false,'empty history cannot show 1970');
element.parentElement={nextElementSibling:{classList:{contains:()=>true,toggle:()=>{}}},classList:{contains:()=>true},querySelector:()=>null,previousElementSibling:{classList:{contains:()=>true},querySelectorAll:()=>[]}}; // Provide the chart frame and window controls for canvas checks.
const drawnText=[];
element.getContext=()=>new Proxy({}, {get(target,name){if(name==='fillText')return text=>drawnText.push(String(text));return ()=>{}},set(){return true}});
context.drawHistoryGraph('proof',opt,points);
assert.ok(drawnText.includes('W')&&drawnText.includes('V'));
{ // Keyboard selection moves only between recorded timestamps inside the visible interval.
 const lookup=context.document.querySelector,readout={...element,querySelector:()=>({})}; // Provide the real inline point inspector and its Clear button.
 context.document.querySelector=s=>s==='#inspect-proof'?readout:lookup(s); // Keep the canvas distinct from its selected value.
 const select=key=>element.onkeydown({key,preventDefault(){}}); // Drive the dashboard's chart navigation.
 context.equipmentZoom.proof=[105,155];context.drawHistoryGraph('proof',opt,points);select('Enter'); // Only the voltage sample is inside this window.
 assert.equal(context.obsPinnedCharts.proof.epoch,150);assert.match(readout.innerHTML,/Power<\/span><b>Unavailable/); // A missing value must stay missing.
 context.equipmentZoom.proof=[100,200];context.drawHistoryGraph('proof',opt,points);select('End'); // Select the last recorded sample after zooming out.
 assert.equal(context.obsPinnedCharts.proof.epoch,200); // The last point coincides with the right edge.
 context.equipmentZoom.proof=[105,120];context.drawHistoryGraph('proof',opt,points);select('Enter'); // No valid sample is available.
 assert.equal(context.obsPinnedCharts.proof,undefined); // Never carry the old selection into an empty window.
 delete context.equipmentZoom.proof;context.document.querySelector=lookup; // Restore the fixture after the regression.
} // End shared sample-inspection coverage.
assert.ok(drawnText.some(t=>/^[0-9]+$/.test(t)),'numeric axis tick labels drawn');
assert.ok(drawnText.some(t=>/^[0-9]{2}:[0-9]{2}(:[0-9]{2})?$/.test(t)),'timestamp labels drawn'); // Short windows include seconds.
const receipt=fs.readFileSync(path.join(path.dirname(previewPath),'Dashboard.sha256'),'utf8').trim(); // Load the assembler's record alongside the actual page.
assert.equal(require('node:crypto').createHash('sha256').update(html).digest('hex'),receipt,'assembled dashboard digest matches the published input'); // Catch a stale or manually edited output.

assert.match(context.channelField('Fan','fan_do',0,1,'Output'), /value="0" selected/);
assert.equal(context.validateIoAssignments({fan_do:0,generator_do:0,inverter_do:0}), '');
assert.match(context.validateIoAssignments({fan_do:5,inverter_do:5}), /Output 5/);
assert.match(context.validateIoAssignments({source_a_di:4,source_b_di:4}), /Input 4/);
assert.equal(context.validateIoAssignments({fan_do:1,source_b_di:1}), '');
assert.ok(context.validateIoAssignments({fan_do:1.5}));
assert.ok(context.validateIoAssignments({source_a_di:9}));
// A live transport is not evidence that charging is enabled.
const proofController=context.state.controllers.find(c=>c.id==='SmartSolar30');
assert.ok(proofController);
for(const held of [true,false]){ // Independently vary the saved permission while the controller is idle.
 proofController.control_online=true;proofController.fresh=true;proofController.charging_enabled=false;proofController.manual_stop_requested=held; // Policy can stop a permitted device.
 inspectDevicePage('SmartSolar30'); // Use the same registered equipment route as a tap on Solar.
 const toggle=element.innerHTML.match(/<button [^>]*data-solar-controller="SmartSolar30"[^>]*>/); // Match this charger's actual permission switch.
 assert.ok(toggle,'device page has its charging preference'); // Check that controls are directly accessible.
 assert.ok(toggle[0].includes('aria-checked="'+!held+'"')&&toggle[0].includes('data-solar-value="'+held+'"')); // The next action reverses only the manual choice.
} // Preserve independent live status on all controller types.
delete proofController.manual_stop_requested; // Leave the test record compatible with legacy samples below.
assert.ok(!context.commandDeck().includes('Mode: '),'redundant mode label removed');
assert.ok(context.equipmentPolicyFields('battery',context.settings).includes('Operating mode'),'actual operating mode remains configurable');
assert.ok(!context.commandDeck().includes('class="live-label"><i>'));
console.log('PASS: embedded UI pages, ProStar40 history identity, parameter controls, conditional sources, storage range, stale-data handling, measured flow animation');

runtimeChecks.push(async()=>{
  context.PREVIEW=false;
  context.AbortController=AbortController;
  context.page='history';context.historyTab='cells';context.equipmentData={};
  context.equipmentPanels=[{id:'cell-proof',options:[
    {id:'a',device:'jbd',metric:'cell_1',label:'Cell 1',unit:'mV'},
    {id:'b',device:'jbd',metric:'cell_2',label:'Cell 2',unit:'mV'}]}];
  let requests=0;
  const priorCapabilities=context.state.history_queries,originalPages=context.requestExactHistoryPages,originalRaw=context.requestHistoryRows; // Restore the page transport after simulating a failure.
  context.state.history_queries={state_intervals:true}; // Use the installed capability for state intervals.
  for(const o of [{unit:'cycles'},{unit:'bool'},{unit:'flags'},{unit:'bool',heaterActivity:true}])assert(context.displaySummaryOption(o)); // These traces should share a plot request.
  const runs=context.obsChartRuns({option:{unit:'bool'},points:[0,1].map((v,i)=>({plotSummary:true,value:v,epoch:130+i*120,firstEpoch:100+i*120,lastEpoch:160+i*120,count:2,quality:'summary',time_quality:'synced'}))},{start:100,end:300},0,false,60); // Keep real edges at both ends of a state.
  assert.deepEqual(Array.from(runs.runs[0],p=>p.epoch),[100,160,220,280]); // Draw the measured On transition at 220 seconds.
  let plotRequests=0,rawRetries=0; // Count actual reader entries.
  context.state.history_queries={plot_summary:true,exact_pages:true}; // Enable the production plot route.
  context.requestExactHistoryPages=async()=>{plotRequests++;throw Error('Timeout')}; // A failed page must not trigger a second scan.
  context.requestHistoryRows=async()=>{rawRetries++;return []}; // Detect any silent full-resolution retry.
  for(const days of [7,30]){ // Both rolling ranges must terminate on the original error.
    const params=new URLSearchParams({device:'jbd',metric:'cell_1',from:'100',to:String(100+days*86400)}); // Preserve the real selector shape.
    await assert.rejects(context.requestDisplayHistoryRows(params,null,null,[context.equipmentPanels[0].options[0]]),e=>e.noRawFallback===true); // Keep the failure visible.
  } // End rolling-range checks.
  assert.equal(plotRequests,2);assert.equal(rawRetries,0); // Keep failed display reads off the expensive raw path.
  const previousIdentity=context.state.history_cache_id,previousStorage=context.localStorage,stored=new Map(),intervals=[]; // Use an isolated browser storage fixture.
  context.localStorage={getItem:key=>stored.get(key),setItem:(key,value)=>stored.set(key,value)}; // Simulate this browser across reloads.
  context.state.history_cache_id='boot:card'; // Bind measured samples to one installation.
  const option={device:'jbd',metric:'cell_1',unit:'V'},readSpan=(from,to)=>context.requestDisplayHistoryRows(new URLSearchParams({device:'jbd',metric:'cell_1',from:String(from),to:String(to)}),null,null,[option]); // Select one measured trace.
  context.requestExactHistoryPages=async params=>{ // Return a complete measured interval, like the checked plot receiver.
    const a=Number(params.get('from')),b=Number(params.get('to'));intervals.push([a,b]); // Record actual requested dates.
    return [{...option,plotSummary:true,firstEpoch:a,lastEpoch:b,epoch:a,value:3,min:3,max:3,lastValue:3,count:1,gap:false,bucketStart:a,interval:b-a+1}]; // Include all stored fields.
  }; // End fixture.
  const stop=4000000,week=stop-7*86400,month=stop-30*86400; // Share an exact right endpoint.
  await readSpan(week,stop);context.displayHistoryCache.clear();context.displayHistoryCacheIdentity=''; // Reopen with no memory-only hits.
  const browserKey=context.displayHistoryStorage,valid=JSON.parse(stored.get(browserKey)); // Reopen on both sides of an invalid entry.
  stored.set(browserKey,JSON.stringify([null,...valid,['{',0,'broken']])); // A corrupt neighbor cannot evict the week.
  assert.equal((await readSpan(month,stop)).length,2); // Only the missing interval needs another read. // Retain the last week and add the missing older dates.
  await readSpan(month,stop);assert.deepEqual(intervals,[[week,stop],[month,week-1]]); // A second visit downloads no overlapping readings.
  const narrowed=await readSpan(stop-86400,stop);assert.equal(intervals.length,2);assert.equal(narrowed.length,1);assert.equal(narrowed[0].firstEpoch,stop); // Reuse only the recorded closing endpoint of a crossing summary.
  const weekKey=context.displayHistoryKey('boot:card',week,stop,'plot',option,'V'); // Replace the synthetic broad bucket with measured hourly intervals.
  const hourly=Array.from({length:168},(_,i)=>{const a=week+i*3600;return {...option,plotSummary:true,epoch:a+1800,firstEpoch:a,lastEpoch:a+3540,value:i,lastValue:i,count:60}}); // Simulate the browser already holding the week.
  context.putDisplayHistory(weekKey,hourly,Date.now());const day=await readSpan(stop-86400,stop); // The 24-hour button must not open another job.
  assert.equal(day.length,24);assert.equal(day[0].value,144);assert.equal(intervals.length,2);assert.equal(hourly.length,168); // Keep the original week available.
  const clipped=await readSpan(week,week+2*3600+180);assert.equal(clipped.length,3);assert.deepEqual(intervals.at(-1),[week+2*3600,week+2*3600+180]); // A cut right bucket needs only its unresolved seconds.
  const keep=intervals.length;await readSpan(week,week+2*3600+180);assert.equal(intervals.length,keep); // Retain the completed right edge for the next request.
  context.state.history_cache_id='boot:newcard';await readSpan(month,stop);assert.deepEqual(intervals.at(-1),[month,stop]); // A different card needs fresh data.
  const priorDefs=context.equipmentDefinitions,priorBattery=context.configuredBattery,priorError=context.stateLoadError,priorView=context.historyTab; // Isolate this pending request from other UI fixtures.
  { // Exercise the production binary decoder and weighted reducer on one complete interval.
    const buffer=new ArrayBuffer(60),b=new DataView(buffer),options=[{device:'pack',metric:'volts',unit:'V'}]; // One series and one fixed-width record.
    b.setUint16(2,1,true);b.setUint8(4,86);b.setFloat64(20,39,true); // Three observations totaling 39 volts.
    [12,12,14,14].forEach((v,i)=>b.setFloat32(28+i*4,v,true));[3600,3720,3].forEach((v,i)=>b.setUint32(44+i*4,v,true)); // Keep measured extrema and real endpoints.
    const checksum=new Uint8Array(buffer).reduce((h,v)=>Math.imul(h^v,16777619)>>>0,2166136261); // Match the controller checksum.
    const req={operation:'decode',buffer,checksum,count:1,sources:[[1,3600,3720,9]],options}; // Bind records to the correct range.
    const decoded=context.runGraphTask(req)[0][0][0]; // Read the wire format directly.
    const points=context.runGraphTask({options,from:3600,to:7199,step:300,width:3600,series:[[decoded,{...decoded,sum:15,count:1,firstEpoch:3900,lastEpoch:3900,max:15,lastValue:15}]]}); // Merge two unequal sample counts.
    assert.equal(points.length,1);assert.equal(points[0].value,13.5);assert.equal(points[0].max,15); // Retain the weighted result and the spike.
    const weekRows=Object.assign([{epoch:1},{epoch:590000}],{_bounds:[0,604800],_storage:'test',_summary:true}); // Retain a verified week from one storage identity.
    const localDay=context.coveredHistoryPeriod(weekRows,[518400,604800],'test');assert.equal(localDay.length,1); // No worker or HTTP is needed for covered data.
    assert.equal(context.coveredHistoryPeriod(localDay,[0,604800],'test'),weekRows);assert.equal(context.coveredHistoryPeriod(weekRows,[518400,604800],'other'),null); // Preserve back navigation and invalidate changed cards.
    const archive=Object.assign([{epoch:40000000}],{_bounds:[0,40000000],_storage:'test',_summary:true}); // Simulate a loaded full archive.
    let windowRows=archive;for(const days of [365,90,30,7,1,7,30,90,365]){windowRows=context.coveredHistoryPeriod(windowRows,[40000000-days*86400,40000000],'test');assert.equal(windowRows.length,1)} // Reuse every nested range in both directions.
    assert.equal(context.coveredHistoryPeriod(windowRows,null,'test'),archive); // All still owns every measurement.
    const crop=context.historyWindowPreview([{epoch:20},{epoch:100},{epoch:102,plotSummary:true,firstEpoch:96,lastEpoch:110},{epoch:120}],[100,115]); // Simulate the shorter view before any promises resolve.
    assert.equal(crop.length,1);assert.equal(crop[0].epoch,100); // Exclude samples and extrema outside the new bounds.
    b.setUint8(56,1);assert.throws(()=>context.runGraphTask(req),/checksum/); // A changed body cannot enter the persistent cache.
    const counter=(epoch,value)=>({firstEpoch:epoch,lastEpoch:epoch,firstValue:value,lastValue:value,min:value,max:value,flags:0}); // Model two intervals with a reset between them.
    const changes=context.rollingCounterPoints([[counter(100,2),counter(160,3),counter(220,0),counter(280,2),counter(9000,5)]],['solar'],100,9000);
    assert.deepEqual(Array.from(changes,p=>p.value),[1,2]); // Reject the rollback and the long gap without suppressing the resumed counter.
    const before=context.chargeHoldRanges;context.chargeHoldRanges=[[3600,90000,1]]; // Partial holds belong on both dates.
    for(const value of [0,null,2])assert.equal(context.recordedHoldReason({epoch:0,value}),'Storage mode'); // Production and policy are independent.
    assert.equal(context.recordedHoldReason({epoch:86400}),'Storage mode');assert.equal(context.recordedHoldReason({epoch:90000}),''); // Do not mark the interval starting precisely at release.
    assert.match(context.insightGraph('solar-week',[{value:0,label:'Mon',hold:'Storage mode'}],'kWh','line'),/charge-hold-marker/);context.chargeHoldRanges=before; // The same pause mark appears on the weekly line.
  } // End prepared measurement checks.
  context.state.history_cache_id='boot:idle';context.stateLoadError='';context.configuredBattery=()=>true; // Model a fresh controller response.
  context.state.history_queries={plot_summary:true,exact_pages:true,state_intervals:true,full_resolution_pairs:16}; // Only compact plot reads are eligible.
  const savedSections=context.historySections,savedTrends=context.trendOptions,savedEquipment=context.isEquipmentHistorySection; // Isolate a minimal installation.
  context.historySections=()=>[['performance'],['battery'],['trends']];context.isEquipmentHistorySection=s=>s!=='trends'; // Exercise a non-Battery default.
  const solar={device:'solar',metric:'pv_power',unit:'W'},extra={device:'other',metric:'load_voltage',unit:'V'}; // Include devices seen in two views.
  context.equipmentDefinitions=(section,all)=>{assert.equal(all,true);return [{options:[section==='battery'?option:solar]}]}; // Ensure a charger filter cannot shrink background coverage.
  context.trendOptions=()=>[solar,option,extra,{metric:'net_solar_wh'}]; // Derived totals cannot become raw background reads. // One real requested identity.
  context.historyTab='daily';context.dailyHistoryRange='7d'; // A weekly view must never start a separate day query.
  let finishWarm,reads=0,frames=0; // Hold the first graph while a visible subscriber arrives.
  context.requestExactHistoryPages=async(params,signal,partial)=>{ // Return one complete sample when released.
    const a=Number(params.get('from')),b=Number(params.get('to'));assert.equal(b-a,7*86400);reads++; // One week only.
    const row={...option,plotSummary:true,firstEpoch:a,lastEpoch:b,epoch:a,value:3,min:3,max:3,lastValue:3,count:1,gap:false,bucketStart:a,interval:b-a+1}; // Verified example.
    partial([row]);await new Promise(resolve=>{finishWarm=resolve});return [row]; // Emulate a pending transfer.
  }; // End delayed response.
  const preparing=context.prepareDashboardPlots(()=>reads===0);assert.equal(reads,1); // Background starts without selecting Battery.
  const running=context.pendingDashboardPlot,visible=new AbortController(); // Take over an exact match.
  const foreground=context.requestDisplayHistoryRows(new URLSearchParams(running.key),visible.signal,()=>frames++,[option]); // Reuse the first frame.
  assert.equal(frames,1);assert.equal(reads,1);context.stopDashboardPlot();assert(!running.controller.signal.aborted); // Foreground now owns cancellation.
  finishWarm();await preparing;assert.equal((await foreground).length,1);assert.equal(context.pendingDashboardPlot,null); // The queue has released its owner.
  assert.equal((await context.requestDisplayHistoryRows(new URLSearchParams(running.key),null,null,[option])).length,1);assert.equal(reads,1); // No duplicate fetch.
  context.state.history_queries.plot_days=365;const queued=[]; // Verify progressive month and year coverage, including empty intervals.
  context.requestExactHistoryPages=async(params,signal,partial,format)=>{assert.equal(format,'plot');queued.push([params.get('device'),Number(params.get('from')),Number(params.get('to'))]);return []}; // No original samples may be requested.
  await context.prepareDashboardPlots(()=>true);assert.equal(queued.length,11);assert.equal(queued[0][2],Number(new URLSearchParams(running.key).get('from'))-1); // The first remaining job supplies just the older month.
  for(const d of [option.device,solar.device,extra.device])assert(queued.some(x=>x[0]===d)); // Every configured measurement participates.
  await context.prepareDashboardPlots(()=>true);assert.equal(queued.length,11); // A new pass cannot reread previously verified empty periods.
  { // Adopt a running week before opening a different contained or containing period.
    const savedReader=context.requestExactHistoryPages; // Keep the earlier queue fixture independent.
    for(const target of ['day','month','cancel','unit']){ // Cover both range directions and two non-reuse boundaries.
      context.state.history_cache_id='boot:adopt-'+target;context.displayHistoryCache.clear();context.displayHistoryCacheIdentity=''; // Give each case a clean recording.
      let finish,started=0;const spans=[]; // Count controller reads rather than promise callbacks.
      context.requestExactHistoryPages=async(params,signal,partial)=>{ // Emulate one pending weekly transfer and immediate gap reads.
        const a=Number(params.get('from')),b=Number(params.get('to'));spans.push([a,b]);started++; // Retain the actual requested dates.
        const unit=target==='unit'&&started>1?'A':'V'; // An incompatible unit must start a separate verified read.
        const rows=Array.from({length:Math.ceil((b-a)/3600)},(_,i)=>{const first=a+i*3600,last=Math.min(b,first+3540);return {...option,unit,plotSummary:true,epoch:first,firstEpoch:first,lastEpoch:last,value:3,min:3,max:3,lastValue:3,count:1,bucketStart:first,interval:3600,gap:false}}); // Supply whole hourly observations with no outside extrema.
        if(started===1){partial(rows);await new Promise((resolve,reject)=>{finish=resolve;signal.addEventListener('abort',()=>reject(Error('History request cancelled')),{once:true})})} // Hold only the original background read.
        return rows; // Completed reads enter the production cache.
      }; // End controlled transport.
      const preparing=context.prepareDashboardPlots(()=>started===0),active=context.pendingDashboardPlot,controller=new AbortController(); // Start from an unselected equipment tab.
      const params=new URLSearchParams(active.key),end=active.range[1],from=target==='month'?end-30*86400:end-86400;params.set('from',String(from)); // Share the exact closing time.
      const selection=[target==='unit'?{...option,unit:'A'}:option],previews=[]; // Keep physical units part of compatibility.
      const foreground=context.requestDisplayHistoryRows(params,controller.signal,rows=>previews.push(rows),selection); // The real client decides whether to adopt or cancel.
      if(target==='cancel'){controller.abort();await assert.rejects(foreground,/cancelled|Could not load/);await preparing;assert.ok(active.controller.signal.aborted);assert.equal(started,1);continue} // Cancelling an adopted day aborts only its original job.
      if(target==='unit'){await preparing;const result=await foreground;assert.ok(active.controller.signal.aborted);assert.equal(started,2);assert.ok(result.every(p=>p.unit==='A'));continue} // An incompatible source unit cannot borrow the old response.
      assert.equal(started,1);assert.ok(!active.controller.signal.aborted);assert.ok(previews.length>0); // Neither period direction creates a competing scan.
      assert.ok(previews.flat().every(p=>p.firstEpoch>=from&&p.lastEpoch<=end)); // A shorter chart never receives outside extrema.
      finish();await preparing;const result=await foreground; // Let the single transfer commit before computing remaining gaps.
      assert.equal(started,target==='day'?1:2); // The month reads only the dates before the running week.
      if(target==='day')assert.equal(result.length,24);else assert.deepEqual(spans[1],[from,active.range[0]-1]); // Verify the actual retained day and missing month prefix.
    } // End handoff cases.
    context.requestExactHistoryPages=savedReader; // Leave the surrounding cache fixture's transport intact.
  } // End compatibility-reader adoption.
  context.historySections=savedSections;context.trendOptions=savedTrends;context.isEquipmentHistorySection=savedEquipment; // Restore the regular registry.
  context.equipmentDefinitions=priorDefs;context.configuredBattery=priorBattery;context.stateLoadError=priorError;context.historyTab=priorView; // Restore registry readers.
  context.localStorage=previousStorage;context.state.history_cache_id=previousIdentity;context.displayHistoryCache.clear();context.displayHistoryCacheIdentity=''; // Restore the shared test context. // Exactly one plot job per requested range.
  context.state.history_queries=priorCapabilities;context.requestExactHistoryPages=originalPages;context.requestHistoryRows=originalRaw; // Restore original behavior.
  { // A first visit to 90D after idle must be drawable before the directory can respond.
    const source=[4,100,200,15],stamp=context.graphBlockKey(source,86400,option); // Use a verified daily block for the requested measurement.
    context.rememberGraphBlock(stamp,[{sum:85,firstValue:85,min:85,max:85,lastValue:85,count:1,firstEpoch:135,lastEpoch:135,flags:0}]); // Keep a single measured point.
    let priorPaint=null; // A pending network request cannot be the reason this passes.
    assert.ok(await context.paintSavedBlocks({sources:[source]},[option],100,100+90*86400,()=>true,rows=>{priorPaint=rows})); // No fetch hook is involved.
    assert.equal(priorPaint[0].value,85);context.graphMemory.delete(stamp); // Verify the actual reading and release the test block.
  } // End idle-window coverage.
  const sparse=[null,0,null,null,80,82,null].map((value,i)=>({label:String(i),value})); // Keep both empty end dates unpainted.
  const svg=context.insightGraph('battery-level',sparse,'%','line',{},100); // Verify the separate Energy card renderer.
  assert.equal((svg.match(/class="insight-bridge"/g)||[]).length,1);assert.equal((svg.match(/<circle /g)||[]).length,3); // One internal gap and exactly three measured values.
  assert(!context.insightGraph('solar',sparse.map(p=>({...p,parts:{}})),'Wh','bars',{}).includes('insight-bridge')); // Never estimate an energy bar.
  const samples=Array.from({length:13},(_,i)=>({device:'battery',metric:'m'+i})); // Exercise a full Battery group across multiple pages.
  const detailed=context.createPlotHistorySampler(samples,1000,1000+30*86400,'plot-detail'); // A checked receiver accepts more than the legacy aggregate limit.
  for(let i=0;i<13;i++){const lines=Array.from({length:90},(_,j)=>{const t=1000+j*28800;return ['P',i,t,t,t,t,28800,13,13,13,13,1,0,'V'].join(',')});detailed.push(lines.join('\n')+'\n')} // Retain ninety independent periods per metric.
  detailed.finish();assert.equal(detailed.result().length,13*90); // No series drops another series.
  const originalRange=context.dailyHistoryRange,sections=['daily','battery','performance','trends']; // Test one period across the supported chart families.
  for(const key of ['24h','7d','30d','90d','365d','all']){ // No section can silently switch period.
    context.chooseHistoryPeriod(key); // Simulate a selection without accessing a controller.
    const bars=sections.map(tab=>{context.historyTab=tab;return context.historyPeriodBar().replace(/id="[^"]+"/,'')}); // Compare actual markup apart from the native handler ID.
    assert.equal(new Set(bars).size,1);assert(bars[0].includes('value="'+key+'" selected')); // Same geometry and selected button.
    assert.equal(context.equipmentRange,key);assert.equal(context.historyRange,key); // Readers agree with the selection.
  } // End date bar coverage.
  context.historyTab=priorView;context.chooseHistoryPeriod(originalRange); // Restore the selected section.
  const detailCalls=[],signal=new AbortController().signal; // Log only the dates requested during a pan and return.
  const zoomMetric={id:'cell',device:'jbd',metric:'cell_1',unit:'V'}; // Use one independently selectable trace.
  context.requestHistoryRows=async params=>{ // Model the production raw reader with a pair and exact inclusive dates.
    const from=Number(params.get('from')),to=Number(params.get('to'));detailCalls.push([from,to]); // Record the missing span.
    return Array.from({length:to-from+1},(_,i)=>({...zoomMetric,epoch:from+i,value:i})); // One measurement each second.
  }; // End raw fixture.
  for(const range of [[100,199],[150,249],[100,199],[50,299]]){ // Overlap, return, then extend in both directions.
    const detail=await context.requestZoomHistory('fixture',range,[zoomMetric],signal);context.rememberZoomHistory('fixture',detail); // Hold the union in the browser.
    assert.deepEqual(Array.from(detail.data.cell,v=>v.epoch),Array.from({length:detail.to-detail.from+1},(_,i)=>detail.from+i)); // Preserve chronological samples without duplicate edges.
  } // End repeated pan.
  assert.deepEqual(detailCalls,[[100,199],[200,249],[50,99],[250,299]]); // No second transfer for dates already read.
  context.zoomHistoryReads.clear();context.requestHistoryRows=originalRaw; // Release the independent fixture.
  const requestRows=context.requestDisplayHistoryRows; // Isolate grouping from the transport and its capabilities request.
  context.requestDisplayHistoryRows=async params=>{ // Inspect the same grouped parameters that reach the display reader.
    requests++; // Count reads of the equipment data only.
    assert.equal(params.get('device'),'jbd'); // Both series belong to the battery.
    assert.equal(params.get('metric'),'cell_1,cell_2'); // Keep their order in the request.
    return [{epoch:1790155000,metric:'cell_1',value:3285,quality:'measured'}, // First cell reading.
      {epoch:1790155000,metric:'cell_2',value:3287,quality:'measured'}]; // Second cell reading.
  }; // End fixture response.
  await context.loadEquipmentHistory();
  assert.equal(requests,1,'one grouped request loads related traces');
  assert.equal(context.equipmentData.a[0].value,3285);
  assert.equal(context.equipmentData.b[0].value,3287);
  await context.loadEquipmentHistory();
  assert.equal(requests,1,'revisiting within the logging interval reuses data');
  context.requestDisplayHistoryRows=requestRows; // Release this fixture after both reads.
  console.log('PASS: grouped History requests preserve trace identity and cached revisit');
}); // This shared-context fixture runs serially below.

assert.equal(context.validateHardwareRecord('JBD','Bluetooth LE','AA:BB:CC:DD:EE:40','','','',false,false),'');
assert.ok(context.validateHardwareRecord('JBD','Ethernet','192.0.2.1','','','',false,false));
assert.ok(context.validateHardwareRecord('SmartShunt','Bluetooth LE','AA:BB:CC:DD:EE:50','','','',false,false));
assert.equal(context.validateHardwareRecord('SmartShunt','Bluetooth LE','AA:BB:CC:DD:EE:50','','','',true,false),'');
assert.equal(context.validateHardwareRecord('SmartShunt','Bluetooth LE','','','','',false,false),'','a future shunt may be saved without credentials');
assert.ok(context.validateHardwareRecord('SmartShunt','Bluetooth LE','','02020202020202020202020202020202','','',false,false),'a key alone is not a valid setup');

// A moved shunt keeps physical identity while its role selects the displayed circuit.
const previousRegistry=context.settings.modular_devices;
context.settings.modular_devices=[{id:'dc_load_meter',type:'SmartShunt',name:'Inverter measurement',role:'Inverter AC loads',icon:'loads',enabled:true},{id:'dc_load_meter-2',type:'SmartShunt',name:'Cabin measurement',role:'Camper DC loads',icon:'loads',enabled:true}];
assert.equal(context.devicePresentation('inverter').id,'dc_load_meter');
assert.equal(context.devicePresentation('loads').id,'dc_load_meter-2');
context.settings.modular_devices=previousRegistry;


// Execute the real uploader with controlled HTTP responses: transfer completion alone is not proof.
runtimeChecks.push(async function browserFirmwareUpdateContract(){
  const elements=new Map();
  function node(id){if(!elements.has(id))elements.set(id,{value:'',textContent:'',files:[],disabled:false,hidden:false,inert:false});return elements.get(id)}
  const updateContext={console,atob:value=>Buffer.from(value,'base64').toString('binary'),location:{protocol:'http:'},AbortController,Uint8Array,
    btoa:value=>Buffer.from(value,'binary').toString('base64'),
    document:{querySelector:node,querySelectorAll:()=>[],addEventListener(){}},
    window:{addEventListener(){},setTimeout:(fn,ms)=>ms>=4000?null:setTimeout(fn,0),clearTimeout:id=>clearTimeout(id)}};
  vm.createContext(updateContext);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),updateContext);
  const bytes=Buffer.alloc(5000,0);bytes[0]=233;
  node('#firmwareFile').files=[{name:'solstice.bin',size:bytes.length,slice:(start,end)=>({arrayBuffer:async()=>Uint8Array.from(bytes.subarray(start,end)).buffer})}];
  assert.ok(!context.firmwareUpdatePanel().includes('firmwarePassword'),'firmware update does not render a password field');let received=0,healthChecks=0,finished=false;
  updateContext.fetch=async(url,options)=>{
    if(url==='/api/v1/health'){
      assert.equal(finished,true);healthChecks++;
      return {ok:true,json:async()=>healthChecks===1?{boot_id:'old',image_id:'expected'}:healthChecks===2?{boot_id:'new',image_id:'wrong'}:{boot_id:'new',image_id:'expected',version:'test-version'}};
    }
    const body=JSON.parse(options.body);
    if(url.endsWith('/start')){assert.equal(body.size,5000);assert.equal(Object.prototype.hasOwnProperty.call(body,'password'),false);return {ok:true,json:async()=>({token:'session',chunk_bytes:4096,boot_id:'old'})}}
    assert.equal(options.headers['X-Solstice-Update'],'session');
    if(url.endsWith('/chunk')){assert.equal(body.offset,received);const chunk=Buffer.from(body.data,'base64');assert.ok(chunk.length<=4096);assert.deepEqual(chunk,bytes.subarray(received,received+chunk.length));received+=chunk.length;return {ok:true,json:async()=>({received})}}
    assert.ok(url.endsWith('/finish'));assert.equal(received,5000);finished=true;return {ok:true,json:async()=>({image_id:'expected',restarting:true})};
  };
  await updateContext.installFirmware();
  assert.equal(healthChecks,3,'old boot and wrong image must not pass confirmation');
  assert.match(node('#firmwareUpdateStatus').textContent,/firmware image is confirmed/);
  assert.equal(node('#settingsForm').inert,false);assert.equal(updateContext.firmwareUpload.active,false);
  let calls=0;
  updateContext.fetch=async()=>{calls++;return {ok:false,json:async()=>({error:'Local firmware update unavailable.'})}};
  await updateContext.installFirmware();assert.equal(calls,1,'start failure sends no chunks');
  assert.match(node('#firmwareUpdateStatus').textContent,/Local firmware update unavailable/);
  console.log('PASS: browser firmware chunks retain bytes; completion requires new boot and matching image; local start failure stops upload');
  const base='a'.repeat(64),sha256='b'.repeat(64),total=6; // Model separate installed and signed targets.
  const chunks=[0,3].map(offset=>({body:JSON.stringify({sha256,total,offset,data:'YWJj'}),signature:'30'+'ab'.repeat(69)})); // Keep receipt boundaries deterministic.
  const pkg={base,sha256,total,chunks,format:'solstice-dashboard-v1'}; // Exercise the publisher's envelope.
  function selectPackage(value){const data=JSON.stringify(value);node('#dashboardFile').files=[{name:'test.solstice',size:data.length,text:async()=>data}]} // Emulate the file picker.
  const status=()=>node('#dashboardUpdateStatus').textContent; // Check the visible result of each transfer.
  selectPackage({...pkg,chunks:[chunks[1]]});await updateContext.installDashboard();assert.equal(calls,1);assert.match(status(),/offset/); // Reject a missing first segment offline.
  selectPackage(pkg);let current=base,attempts=0,mode='reject',cancelled=false; // Drive multiple installs from the same selected file.
  const reply=(status,data)=>({ok:status===200,status,json:async()=>data}); // Simulate JSON responses.
  updateContext.fetch=async(url,options)=>{ // Enforce exact request and header ownership in this fixture.
    if(url==='/api/v1/dashboard/identity')return reply(200,{sha256:current,bytes:total}); // Return a real-looking installed identity.
    assert.equal(url.split('&')[0],'/api/v1/settings?private=dashboard-package');assert.equal(options.method,'PUT'); // Never write to firmware or settings storage.
    assert.equal(options.headers['X-Solstice-Update'],base);assert.equal(options.headers['X-Solstice-Request'],'1'); // Bind each payload to its prior page.
    assert.equal(options.headers['X-Solstice-Settings-Tag'],chunks[0].signature);assert.ok(chunks.some(c=>c.body===options.body)); // Preserve the exact signed bytes.
    if(url.endsWith('&cancel=1')){cancelled=true;return reply(200,{cancelled:true})} // Acknowledge releasing the stage.
    attempts++;if(mode==='reject')return reply(403,{error:'Invalid signature.'}); // Do not retry permanent rejection.
    if(mode==='cancel')updateContext.firmwareUpload.cancel=true; // Stop the upload between acknowledgements.
    if(!JSON.parse(options.body).offset)return reply(200,{received:3}); // First accepted prefix.
    if(current===sha256)return reply(409,{error:'Stale base.'}); // Replaying the lost final request conflicts.
    current=sha256;throw Error('Lost final receipt'); // The client must verify publication separately.
  }; // End simulated controller.
  const pending=updateContext.installDashboard();assert.equal(node('#installFirmware').disabled,true);await updateContext.installFirmware();await pending; // Lock before the file read.
  assert.equal(attempts,1);assert.match(status(),/Invalid signature/);assert.ok(node('#reloadDashboard').hidden); // A refusal must not look successful.
  mode='cancel';await updateContext.installDashboard();assert.ok(cancelled);assert.match(status(),/cancelled/); // Explicitly clear an interrupted upload.
  mode='lost';await updateContext.installDashboard();assert.match(status(),/Dashboard installed/);assert.equal(node('#reloadDashboard').hidden,false); // Recover through verified readback.
  const previous=attempts;await updateContext.installDashboard();assert.equal(attempts,previous);assert.match(status(),/already installed/); // Avoid writing an identical page.
  current='c'.repeat(64);await updateContext.installDashboard();assert.equal(attempts,previous);assert.match(status(),/current dashboard/); // A stale base never reaches staging.
  console.log('PASS: dashboard package selection, rejection, cancellation, exclusive transfer, stale base and lost receipt recovery'); // Record the new gate.
}); // This shared-context fixture runs serially below.

assert.equal(context.chargerOperatingStatus({fresh:true,stage:'Bulk',charging_enabled:true}),'Online · Bulk'); // Preserve the charging stage.
assert.equal(context.chargerOperatingStatus({fresh:true,stage:'Disconnected',charging_enabled:false}),'Online · Off'); // A disabled charger can still report live data.
assert.equal(context.chargerOperatingStatus(null),'Unavailable'); // Do not invent a connection.
assert.equal(context.solarControllerChargeState({fresh:false,charging_enabled:true}),null); // Discard a permission that can no longer be verified.
for(const [stage,enabled,expected] of [['Night',true,'Enabled'],['Off',true,'Enabled'],['Disconnected',false,'Disabled'],['Unknown',null,'Unconfirmed']]){ // A stopped output does not imply a disabled charger.
 const charger={fresh:true,stage,charging_enabled:enabled,charge_power_w:0}; // Set the same zero output for every permission.
 assert.match(context.chargerEnableMark(context.solarControllerChargeState(charger)),new RegExp('>'+expected+'<')); // Require a readable status beside the dot.
 if(stage==='Off')assert.equal(context.solarStageSummary(charger),'Idle'); // Avoid contradicting a fresh enable reading on SmartSolar.
} // End idle state matrix.
assert.equal(context.solarControllerChargeState({kind:'ProStar40',fresh:true,charge_disconnect_coil:false,stage:'Disconnected',charging_enabled:true}),null); // A clear coil alone cannot prove permission.
assert.equal(context.chargerEnableLabel(context.solarControllerChargeState({fresh:false,charging_enabled:true})),'Unconfirmed'); // Never reuse stale permission.
assert.ok(context.shuntReadings({fresh:true,voltage_sense_v:13.42,load_current_a:2,load_power_w:26.84},false).includes('13.42 V'));
assert.ok(!context.shuntReadings({fresh:false,voltage_sense_v:13.42},false).includes('13.42'));

assert.ok(context.glyph('system').includes('<rect x="4" y="13" width="16" height="7" rx="2"/>'));
{ // Expired, unreadable and unplugged equipment must never show previous battery values.
 const now=Date.now(),sample={sampled_at:Math.floor(now/1000),status:'connected',battery_pct:0,charging:false,external_power:true}; // Zero charge is a valid phone reading.
 const saved=context.phoneSample;context.phoneSample=sample; // Isolate these checks from the preview snapshot.
 assert.equal(context.phoneRows().brief,'0%');assert.ok(context.phoneRows().body.includes('Not charging')); // External power and active charging remain distinct.
 for(const bars of [0,1,4]){const read=context.phoneCellular({cell_bars:bars,cell_reported_at:sample.sampled_at},now);assert.equal(read.label,bars+' of 4 bars');} // Exercise zero, singular and full-strength reports.
 assert.equal(context.phoneCellular({cell_bars:5,cell_reported_at:sample.sampled_at},now).brief,'');assert.equal(context.phoneCellular({cell_bars:3,cell_reported_at:sample.sampled_at-301},now).label,'Last reported 3 of 4 bars'); // Remove invalid and old observations from the Overview label.
 for(const [status,label] of [['disconnected','Disconnected'],['unreadable','Phone unavailable'],['waiting','Waiting for readings']]){context.phoneSample={...sample,status};assert.equal(context.phoneRows().brief,label);assert.ok(!context.phoneRows().body.includes('0%'));} // Remove stale measurements in each non-live state.
 context.phoneSample={...sample,sampled_at:sample.sampled_at-160};assert.equal(context.phoneRows().brief,'Reading unavailable');assert.ok(!context.phoneRows().body.includes('0%'));context.phoneSample=saved; // Expire the cached phone while preserving its observation time.
} // End stale phone test.
assert.ok(context.commandDeck().includes('State of charge'));
assert.ok(!context.commandDeck().includes('Battery reserve'));
assert.ok(context.commandDeck().includes('overview_battery_mode'));
{ // Exercise the Overview balances with the same current-day records used in History.
 const previous=context.state.daily_energy; // Restore the original fixture for following tests.
 for(const [wattHours,covered,expected] of [[-12,3600,'Deficit'],[21,1800,'Surplus'],[0,120,'Balanced'],[0,0,'Solar generated']]){ // A missing interval and a measured zero are different.
  context.state.daily_energy={current_day:true,controllers:[],boundaries:[{controller:'_net_solar',energy_wh:wattHours,covered_s:covered,partial:true}]}; // Use real wire field names.
  const summary=context.ledger(); // Exercise the same renderer used on a cold Overview.
  assert.match(summary,new RegExp(expected)); // Keep meaning visible without subtracting other totals.
  assert.equal((summary.match(/class="ledger-item"/g)||[]).length,2); // Each configured subsystem has one summary.
  assert.match(summary,/data-energy="net-battery" data-page="battery"/);assert.match(summary,/data-energy="net" data-page="controllers"/); // Each daily reading opens the page that accounts for it.
 } // End the four signed and missing-data cases.
 for(const [charged,discharged,current,expected] of [[42,425,true,'383 Wh out'],[58,25,true,'33 Wh in'],[3,3,true,'0 Wh balanced'],[0,0.2,true,'0 Wh balanced'],[0,undefined,true,'Unavailable'],[42,425,false,'Unavailable']]){ // Exercise both directions, a balanced day, missing data and midnight rollover.
  context.state.daily_energy={current_day:current,boundaries:[{controller:'_battery_charge',energy_wh:charged},{controller:'_battery_discharge',energy_wh:discharged}]}; // Seed the counters independently.
  assert.equal(context.batteryDayText(context.batteryDayBalance()),expected); // Details use the same net as Overview.
  const tile=context.ledger().split('data-energy="net-battery"')[1].split('</strong>')[0].split('<strong>')[1].replace(/<[^>]+>/g,''); // Read the value on the visible gauge.
  assert.equal(tile,expected==='Unavailable'?'—':expected); // An absent counter must never appear as zero.
 } // End net battery cases.
 context.state.daily_energy=previous; // Preserve later tests.
 const dashboard=context.commandDeck(); // Inspect the published entry point.
 assert.ok(dashboard.indexOf('class="flow-totals"')>0&&dashboard.indexOf('class="flow-totals"')<dashboard.indexOf('id="busboard"')); // Preserve the phone shortcuts above the diagram.
 assert.ok(dashboard.indexOf('class="flow-accessories"')>dashboard.indexOf('id="busboard"')&&dashboard.indexOf('overview-energy-title')>dashboard.indexOf('class="flow-accessories"')); // Put the accessory shortcuts before Today.
 assert.deepEqual(['smartsolar','tristar','prostar'].map(id=>context.deviceFlowColour(id,'solar')),['#69bcff','#62e7c0','#ffc265']); // All three series stay distinguishable.
 const morningstars=[{device:'TriStar60',unit:'W'},{device:'ProStar40',unit:'W'}]; // Compare two devices on one set of axes.
 assert.deepEqual(morningstars.map(o=>context.obsGraphColour(o,morningstars)),['#62e7c0','#ffc265']); // Match the charger cards and daily legend.
 assert.equal(context.mapEquipmentColour('smartsolar','solar',false),context.mapEquipmentColour('tristar','solar',false)); // The DC schematic stays mint.
 assert.equal((dashboard.match(/class="quick-item(?: [^"]*)?"/g)||[]).length,(dashboard.match(/class="quick-choices"/g)||[]).length); // Every visible equipment group uses the same command slot.
} // Finish the Overview contract.

for(const mode of ['active','storage']){ // Both pages edit exactly the same saved preference.
  const markup=context.operatingModeChoice(mode); // Both mode labels share one physical switch.
  assert.ok(markup.indexOf('Active mode')<markup.indexOf('role="switch"')&&markup.indexOf('role="switch"')<markup.indexOf('Storage mode</span>')); // Match the direction of the switch thumb.
  assert.ok(markup.includes('switch-end selected">'+(mode==='active'?'Active mode':'Storage mode')+'</span>')); // Highlight only the reported setting.
  assert.equal((markup.match(/role="switch"/g)||[]).length,1); // Only the opposite operating mode is requested.
  assert.ok(markup.includes('aria-checked="'+String(mode==='storage')+'"')); // Storage is the on position.
  assert.ok(markup.includes('value="'+(mode==='storage'?'active':'storage')+'"')); // Verify both directions.
} // End of the mode cases.
assert.match(context.batteryModeControl(),/aria-label="Storage mode/); // Use an explicit accessible switch name.
assert.equal((context.batteryModeControl().match(/<button /g)||[]).length,1); // One action per row.
assert.match(context.operatingModeChoice(null),/data-unknown="true"[^>]*disabled/); // An unavailable mode cannot be switched.
assert.ok(!context.batteryModeControl().includes('<select'));
assert.equal(context.validateInverterSocSettings({inverter_cutoff_soc_pct:2,inverter_restart_soc_pct:50,inverter_reserve_soc_pct:2}), '');
for(const [reserve,cutoff,restart] of [[3,2,50],[2,2,2],[-1,2,50],[2,2,101],[null,2,50],[2,'',50],[2,2,Infinity]])assert.ok(context.validateInverterSocSettings({inverter_reserve_soc_pct:reserve,inverter_cutoff_soc_pct:cutoff,inverter_restart_soc_pct:restart}));
assert.equal(context.validateGeneratorSocSettings({generator_soc_configured:true,generator_start_soc_pct:25.5,generator_recovery_soc_pct:85}), '');
for(const [low,high] of [[null,85],[25,null],['',85],[85,85],[90,25],[-1,85],[25,101]])assert.ok(context.validateGeneratorSocSettings({generator_soc_configured:true,generator_start_soc_pct:low,generator_recovery_soc_pct:high}));
const savedChargingPolicy=context.state.solar_policy;
context.state.solar_policy={charge_requested:true};
assert.match(context.batteryView(),/Charging requested/); // Battery uses the same request label.
context.state.solar_policy={charge_requested:false};
assert.match(context.batteryView(),/Charging paused/); // Preserve the disabled policy readout beside the pack details.
delete context.state.solar_policy;
assert.match(context.batteryView(),/Charging status unavailable/); // Missing policy data must remain explicit on the Battery page.
context.state.solar_policy=savedChargingPolicy;
const savedAutomation=context.state.solar_automation;
context.state.solar_automation={mode:'storage',soc_low_pct:55,soc_high_pct:75};
assert.match(context.batteryView(),/class="band-track"/); // Keep the storage range visible with the other pack targets.
assert.match(context.batteryView(),/Storage limits 55% to 75%/); // Preserve both configured thresholds.
assert.doesNotMatch(context.deviceDailyRows('battery')+context.batteryView(),/Partial day|Recording gaps/); // Both energy directions share one compact summary without diagnostic rows.
context.state.solar_automation=savedAutomation;

assert.ok(!context.commandDeck().includes('<i></i>Solstice controller'));

// Daily UI must never substitute a lifetime total or mix boundary records into solar yield.
context.state.energy_counters={total_solar_wh:987654321,dc_load_wh:987654321};
context.state.daily_energy={controllers:[{controller:'SmartSolar30',yield_kwh:1.25}],boundaries:[{controller:'_dc_load',energy_wh:123,epoch:100000,partial:true}]};
assert.equal(context.todayEnergy().total_solar_wh,1250);
assert.equal(context.todayEnergy().dc_load_wh,123);
assert.equal(context.todayEnergy().battery_charge_wh,null);
assert.ok(!context.ledger().includes('987654321'));
context.dailyHistoryData=[{epoch:100000,controller:'SmartSolar30',yield_kwh:1.25,quality:'calculated'},{epoch:100000,controller:'_dc_load',yield_kwh:10,energy_wh:10000,quality:'calculated'}];
assert.equal(context.dailyGroups('all')[0].yield_kwh,1.25);
assert.ok(!context.configuredSolarHistoryNames().includes('_dc_load'));
assert.ok(context.dailyTotalsMarkup().includes('Camper DC loads'));
context.state.dc_load_meter={fresh:true,voltage_sense_v:13.42,load_current_a:2};
assert.match(context.deviceHoverText('loads'),/13.42 V.*2.0 A.*123 Wh/);
context.state.dc_load_meter.fresh=false;
assert.ok(!context.deviceHoverText('loads').includes('13.42'));
console.log('PASS: daily totals are independent of lifetime counters; boundary energy cannot inflate solar history; hover readings honor freshness');

// Additional physical circuits may repeat a purpose without replacing either whole-load boundary.
const savedDeviceRecords=context.settings.modular_devices,savedHistoryTab=context.historyTab;
context.settings.modular_devices=Array.from({length:8},(_,i)=>({id:'SmartShunt-'+(i+2),type:'SmartShunt',name:'Circuit '+(i+1),role:i%2?'Additional AC circuit':'Additional DC circuit',enabled:true,icon:'loads'}));
context.state.device_meters=[{id:'SmartShunt-2',fresh:true,voltage_sense_v:13.4,load_current_a:2,load_power_w:26.8}];
assert.equal(context.additionalShuntDevices().length,8);
assert.ok(!context.powerNodes().includes('SmartShunt-9'),'disconnected configured shunts are hidden from live Power Flow');
assert.ok(context.powerNodes().includes('SmartShunt-2'));
assert.equal(context.liveFlowWatts('SmartShunt-2'),26.8);
context.historyTab='loads';assert.equal(context.equipmentDefinitions().filter(p=>p.id.startsWith('SmartShunt-')).length,8);
assert.equal(context.trendsOptions().filter(p=>p.device.startsWith('SmartShunt-')).length,24);
assert.ok(context.isDailyBoundary('SmartShunt-2'));
context.state.device_meters[0].fresh=false;assert.equal(context.liveFlowWatts('SmartShunt-2'),null);
{
  const roles=['Battery bank','Solar branch','AC charger DC','DC-DC charger','Custom DC branch']; // Each measured circuit must retain its own history.
  const groups=['battery','performance','sources','sources','loads']; // Exercise equipment pages without hardware names.
  const metrics=['bank_power','solar_dc_power','charger_dc_power','vehicle_dc_power','branch_power']; // Match the actual logger.
  context.settings.modular_devices=roles.map((role,i)=>({id:'SmartShunt-'+(i+1),type:'SmartShunt',name:'Meter '+i,role,enabled:true,icon:'loads'})); // No JBD, chargers or local relay records.
  context.state.device_meters=context.settings.modular_devices.map((d,i)=>({id:d.id,monitored_role:d.role,fresh:true,voltage_sense_v:13,current_a:i===0?-2:1,power_w:i===0?-26:13})); // Signed bank discharge with multiple charging branches.
  assert.equal(context.shuntChoices('Battery bank').length,7); // Every requested purpose can be selected.
    assert.equal(context.configuredBattery(),null);assert.match(context.batteryView(),/Meter 0/);assert.doesNotMatch(context.batteryView().split('class="sheet battery-inline-settings')[0],/Charge cycles|Protect|Cell 1|State of charge/); // A shunt does not supply BMS data. Configuration remains accessible.
  const oldMode=context.settings.battery_monitor_id;context.settings.battery_monitor_id='SmartShunt-1'; // Choose the configured battery bank explicitly.
  context.state.device_meters[0].soc_pct=78;assert.equal(context.batteryLevelOption().metric,'bank_soc');assert.match(context.batteryView(),/State of charge/); // Use the shunt level when actually measured.
  const cached=context.bankChartCache();cached.rows=[{epoch:444,value:78}];context.settings.battery_monitor_id='voltage_only'; // Remove the measured-level source.
  assert.equal(context.bankChartCache().rows.length,0);assert.equal(context.batteryLevelOption(),null);assert.doesNotMatch(context.batteryView(),/State of charge|Battery charge cycles/); // Never reuse a graph or protection report for the wrong profile.
  context.settings.battery_monitor_id=oldMode;delete context.state.device_meters[0].soc_pct; // Restore the independent circuit fixtures.
  assert.match(context.controllersView(),/Meter 1/); // Solar branches do not require a configured controller.
  for(const [index,d] of context.settings.modular_devices.entries()){ // Exercise all measurement groups and custom overlays.
    assert.ok(context.historySections().some(choice=>choice[0]===groups[index])); // A meter-only category stays reachable.
    assert.ok(context.equipmentDefinitions(groups[index]).some(panel=>panel.options.some(o=>o.device===d.id&&o.metric===metrics[index]))); // Use the correct device and circuit key.
    assert.ok(context.trendsOptions().some(o=>o.device===d.id&&o.metric===metrics[index])); // Trends and equipment must point at the same measurement.
    assert.equal(context.liveFlowWatts(d.id),index===0?26:13); // Use magnitude only for the animation speed.
  } // All instances retain their own readings.
  const from={},to={},bus={}; // Distinguish the two directions at the same anchor.
  assert.equal(context.flowEndpoints('SmartShunt-1',from,to,bus,26).to,bus); // A discharging bank supplies the bus.
  assert.equal(context.flowEndpoints('SmartShunt-2',from,to,bus,13).from,from); // A solar branch starts at the supply icon.
  context.state.device_meters[0].monitored_role='Solar branch';assert.equal(context.liveFlowWatts('SmartShunt-1'),null); // Reject an old assignment's otherwise fresh sample.
  context.settings.modular_devices[1].enabled=false;assert.equal(context.shuntMeter('SmartShunt-2'),null); // Removing one owner never moves its reading.
  context.state.device_meters=[]; // Do not carry synthetic samples into later fixtures.
} // End independent measurement coverage.
context.settings.modular_devices=savedDeviceRecords;context.historyTab=savedHistoryTab;
console.log('PASS: eight independent shunt circuits appear in flow and scoped history, preserve stable identities, and honor stale telemetry');

// The visible target must follow the active policy, not always show Storage.
const targetState=context.state,targetSettings=context.settings;
context.state={solar_automation:{mode:'active',active_soc_target_pct:100,soc_low_pct:55,soc_high_pct:75}};context.settings={}; // Use the live policy fields as the source of truth.
assert.match(context.chargeTargetSummary(50),/Active target 100%/);assert.match(context.chargeTargetSummary(50),/Storage limits 55% to 75%, battery 50%/); // Active retains the saved band with its own target.
context.state.solar_automation.mode='storage';assert.match(context.chargeTargetSummary(50),/Storage limits 55% to 75%, battery 50%/);assert.doesNotMatch(context.chargeTargetSummary(50),/Active target/); // Storage applies its own thresholds.
assert.doesNotMatch(html,/winter_storage|winter_policy_configured|Winter storage|Winter range/);
context.state=targetState;context.settings=targetSettings;
console.log('PASS: charge target follows Active and Storage; Winter policy is removed.');
assert.equal(context.validateBalanceSettings({balance_start_mv:15,balance_clear_mv:5,balance_delay_s:60}),'');
for(const invalid of [{balance_start_mv:5,balance_clear_mv:5,balance_delay_s:60},{balance_start_mv:15,balance_clear_mv:5,balance_delay_s:0},{balance_start_mv:15.5,balance_clear_mv:5,balance_delay_s:60},{balance_start_mv:15,balance_clear_mv:-1,balance_delay_s:60}])assert.ok(context.validateBalanceSettings(invalid));
assert.ok(html.includes('Start spread (mV)')&&html.includes('Completion spread (mV)')&&html.includes('Delay (seconds)'));

// Model-specific Morningstar setup uses an explicit unit address and USB path.
assert.equal(context.morningstarUsbType('SunSaverMPPT'),true);
assert.equal(context.morningstarUsbType('ProStar40'),true);
assert.equal(context.morningstarUsbType('TriStar60'),false);
assert.match(context.validateHardwareRecord('SunSaverMPPT','Ethernet','cable','','','',false,false),/transport/);
assert.equal(context.validateHardwareRecord('SunSaverMPPT','USB','UMC-exact-serial','','','',false,false),'');
assert.ok(html.includes("id:'SunSaverMPPT',name:'Morningstar SunSaver MPPT'"));
assert.ok(html.includes("body.modbus_unit_id=Number(w.modbus_unit_id)"));
console.log('PASS: SunSaver setup uses its own identity, USB connection and explicit Modbus address.');

// Exercise the real asynchronous History client without the board or real waiting.
runtimeChecks.push(async function incrementalHistoryContract(){
  const nodes=new Map();const node=selector=>{if(!nodes.has(selector))nodes.set(selector,{...element,innerHTML:'',textContent:''});return nodes.get(selector)};
  const historyContext={...context,AbortController,location:{protocol:'http:'},
    document:{...context.document,querySelector:node},
    setTimeout(fn,ms){if(ms===250||ms===2000)queueMicrotask(fn);return 1},clearTimeout(){}}; // Advance polling and cleanup backoff without firing transport deadlines.
  vm.createContext(historyContext);vm.runInContext(js.slice(0,js.lastIndexOf('(async function()')),historyContext);
  historyContext.PREVIEW=false;historyContext.page='history';historyContext.historyTab='cells';
  let next=1;const jobs=new Map(),calls=[];
  historyContext.fetch=async url=>{
    const params=new URLSearchParams(url.split('?')[1]);calls.push(params.toString());
    if(params.has('release_job_id')){jobs.get(Number(params.get('release_job_id'))).released=true;return {ok:true,status:200}}
    if(!params.has('job_id')){const id=next++;jobs.set(id,{metric:params.get('metric'),polls:0});return {ok:true,status:202,json:async()=>({job_id:id,status:'queued'})}}
    const id=Number(params.get('job_id')),job=jobs.get(id);assert.ok(job);
    if(++job.polls===1)return {ok:false,status:503,json:async()=>({error:'History storage is busy; retry shortly'})};
    if(job.polls===2)return {ok:true,status:202,json:async()=>({job_id:id,status:'scanning',rows:20})};
    return {ok:true,status:200,json:async()=>job.metric.split(',').map((metric,i)=>({metric,epoch:100,value:id*10+i}))};
  };
  const requests=['cell_1','cell_2'].map(metric=>historyContext.requestHistoryRows(new URLSearchParams({device:'jbd',metric})));
  const rows=await Promise.all(requests);
  assert.equal(rows[0][0].metric,'cell_1');assert.equal(rows[1][0].metric,'cell_2');
  assert.equal(jobs.get(1).polls,3);assert.equal(jobs.get(2).polls,3);assert.ok(jobs.get(1).released&&jobs.get(2).released);
  assert.ok(calls.filter(call=>call.startsWith('job_id=')).length===6);
  // Completed readings are usable even while the cleanup request is stalled.
  let finishCleanup;let cleanupStarted=false;
  historyContext.fetch=async url=>{
    if(url.includes('release_job_id=')){cleanupStarted=true;return new Promise(resolve=>finishCleanup=resolve)}
    if(url.includes('job_id='))return {ok:true,status:200,json:async()=>[{metric:'cell_1',epoch:100,value:3300}]};
    return {ok:true,status:202,json:async()=>({job_id:88})};
  };
  const readyBeforeCleanup=await historyContext.requestHistoryRows(new URLSearchParams({metric:'cell_1'}));
  assert.equal(readyBeforeCleanup[0].value,3300);assert.ok(cleanupStarted);
  finishCleanup({ok:true,status:200});
  // An old completed response must not replace readings selected during the request.
  historyContext.equipmentPanels=[{id:'proof',options:[{id:'a',metric:'cell_1',device:'jbd',unit:'mV'}]}];
  historyContext.equipmentData={a:[{value:3200,epoch:100}]};
  let release;historyContext.fetch=()=>new Promise(resolve=>{release=resolve});
  const obsolete=historyContext.loadEquipmentHistory();
  historyContext.equipmentRequest++;historyContext.equipmentData={a:[{value:3300,epoch:101}]};
  release({ok:true,status:200,json:async()=>[{metric:'cell_1',value:9999,epoch:102}]});await obsolete;
  assert.equal(historyContext.equipmentData.a[0].value,3300);
  // Cancellation during pending work exits before another poll.
  const abort=new AbortController();let cancelCalls=0,cancelledJob=0;
  historyContext.fetch=async url=>{
    if(url.includes('cancel_job_id=')){cancelledJob=Number(new URLSearchParams(url.split('?')[1]).get('cancel_job_id'));return {ok:true,status:200}}
    cancelCalls++;abort.abort();return {ok:true,status:202,json:async()=>({job_id:99,status:'queued'})}
  };
  await assert.rejects(historyContext.requestHistoryRows(new URLSearchParams({metric:'cell_1'}),abort.signal),/cancelled/);
  assert.equal(cancelCalls,1);
  assert.equal(cancelledJob,99,'known cancelled jobs are removed from the board queue');
  let cleanupRetries=0;
  historyContext.fetch=async()=>({status:++cleanupRetries<3?503:200});
  await historyContext.releaseHistoryRows(99,true);
  assert.equal(cleanupRetries,3,'busy cleanup retries without blocking the chart');
  historyContext.dailyCycleController=new AbortController();
  const oldCycleSignal=historyContext.dailyCycleController.signal;
  historyContext.dailyCycleLoading=true;historyContext.dailyCycleRangeKey='30d';
  historyContext.cancelInactiveHistoryRequests();
  assert.ok(oldCycleSignal.aborted);
  assert.equal(historyContext.dailyCycleLoading,false);
  assert.equal(historyContext.dailyCycleRangeKey,'');
  historyContext.historyTab='daily';historyContext.dailyCycleLoading=true;historyContext.dailyCycleRangeKey='30d';
  const oldGeneration=historyContext.dailyCycleRequest;
  await historyContext.loadBatteryCycleHistory();
  assert.equal(historyContext.dailyCycleRequest,oldGeneration,'duplicate daily load must not invalidate its in-flight result');
  console.log('PASS: incremental History polls retain job identity, preserve newer selections, and cancel obsolete requests');
}); // This shared-context fixture runs serially below.

const beforeSunSaver=context.settings.modular_devices;
context.settings.modular_devices=[{id:'SunSaverMPPT-2',type:'SunSaverMPPT',name:'Portable solar',enabled:true}];
assert.equal(context.installedSolarControllers()[0].id,'SunSaverMPPT-2');
assert.ok(context.trendsOptions().some(o=>o.device==='SunSaverMPPT-2'));
assert.ok(context.controllersView().includes('Portable solar'));
context.settings.modular_devices=beforeSunSaver;

// Generator controls must expose sequencing, not confuse output command with engine feedback.
const beforeGeneratorDevices=context.settings.modular_devices;
context.settings.modular_devices=[{id:'generator',type:'Generator',system_role:true,name:'Generator',role:'Generator',icon:'generator',connection:'Board I/O',serial:'0,3,1,1',enabled:true}];
const beforeOverviewGenerator=context.state.generator;
context.state.generator={running_known:true,running:true,phase:'running',command_on:true};
assert.match(context.overviewGeneratorControl(),/charger-charge-row charging.*<span>Running<\/span>/);
assert.match(context.overviewGeneratorControl(),/data-generator="stop"/);
context.state.generator={running_known:true,running:false,phase:'off',command_on:false};
assert.match(context.overviewGeneratorControl(),/charger-charge-row stopped.*<span>Stopped<\/span>/);
context.state.generator={running_known:false,running:true,phase:'running',command_on:true};
assert.match(context.overviewGeneratorControl(),/charger-charge-row unavailable.*<span>Unknown<\/span>/);
context.settings.modular_devices=[];
assert.equal(context.overviewGeneratorControl(),'');
context.settings.modular_devices=[{id:'generator',type:'Generator',system_role:true,name:'Generator',role:'Generator',icon:'generator',connection:'Board I/O',serial:'0,3,1,1',enabled:true}];
context.state.generator=beforeOverviewGenerator;
assert.match(context.generatorControlSummary({phase:'cooldown',command_on:true}),/Cooling down - output on/);
assert.match(context.generatorControlSummary({phase:'running',command_on:true,running_known:false}),/running unconfirmed/);
assert.match(context.generatorControlSummary({phase:'fault',reason:'Generator failed to start'}),/Generator failed to start/);
assert.match(context.generatorControlSummary({phase:'fault',reason:'Generator start not confirmed - feedback unavailable'}),/feedback unavailable/);
assert.match(context.generatorControlButtons({phase:'cooldown',command_on:true}),/data-generator="start"[^>]* disabled/);
assert.match(context.generatorControlButtons({phase:'cooldown',command_on:true}),/Stopping/);
assert.doesNotMatch(context.generatorControlButtons({phase:'off',command_on:false}),/data-generator="start"[^>]* disabled/);
context.settings.modular_devices=beforeGeneratorDevices;
console.log('PASS: generator controls distinguish command, sequence and running feedback; repeated actions are unavailable while stopping');

// Cached registry health cannot resurrect a disconnected device on Power Flow.
const flowState=context.state,flowSettings=context.settings;
context.settings={modular_devices:[{id:'SmartSolar30',type:'SmartSolar30',name:'Roof charger',enabled:true,fresh:true,health:'online'}]};
context.state={controllers:[{id:'SmartSolar30',fresh:false,health:'offline'}],local_io:{},battery:{jbd:{connected:false,fresh:false}}};
assert.ok(!context.powerNodes().includes('data-device="SmartSolar30"'));
assert.ok(!context.powerNodes().includes('data-device="battery"'));
assert.match(context.solarControllerControlCards(),/Roof charger[\s\S]*Offline[\s\S]*data-unknown="true"[^>]* disabled/); // An offline solar contact is unavailable in Controls.
assert.ok(context.controllersView().includes('Roof charger')); // Solar retains the configured identity.
context.state.controllers[0]={id:'SmartSolar30',fresh:true,health:'online',charge_power_w:0,charging_enabled:false}; // Supply command readback separately from measured watts.
assert.ok(context.powerNodes().includes('data-device="SmartSolar30"')); // A connected idle source remains inspectable.
assert.equal(context.liveFlowWatts('SmartSolar30'),0);assert.match(context.solarControllerControlCards(),/Roof charger allow charging" aria-checked="false"[^>]* disabled/); // Preserve a measured zero alongside Off.
Object.assign(context.state.controllers[0],{charge_power_w:100,charging_enabled:true}); // Exercise charging under load.
assert.equal(context.liveFlowWatts('SmartSolar30'),100);assert.match(context.solarControllerControlCards(),/Roof charger[\s\S]*100 W/); // Both readings reach their respective views.
context.state.controllers[0].fresh=false;assert.ok(!context.powerNodes().includes('data-device="SmartSolar30"'));
context.state=flowState;context.settings=flowSettings;
console.log('PASS: Power Flow hides disconnected devices despite stale settings, retains connected zero-watt devices and keeps configured diagnostics');

// Generator policy Auto must be directly available on its card and detail dialog.
const savedGeneratorDevices=context.settings.modular_devices;
context.settings.modular_devices=[];
assert.doesNotMatch(context.generatorControlButtons({phase:'off',command_on:false},true),/class="selected"/,'an absent generator cannot have a selected command');
context.settings.modular_devices=[{id:'generator',type:'Generator',system_role:true,name:'Generator',role:'Generator',icon:'generator',connection:'Board I/O',serial:'0,3,1,1',enabled:true}];
function genButton(g,action){return context.generatorControlButtons(g,true).match(/<button\b[^>]*>/g).find(tag=>tag.includes('data-generator="'+action+'"'));} // Check a specific action independently of markup order.
assert.match(genButton({phase:'off',command_on:false,running_known:true,running:false},'stop'),/aria-pressed="true" disabled/); // Confirmed stopped selects Stop.
assert.match(genButton({phase:'running',command_on:true,running_known:true,running:true},'start'),/aria-pressed="true" disabled/); // Confirmed running selects Start.
assert.match(genButton({phase:'running',command_on:true,running_known:false},'start'),/aria-pressed="false"/); // A command alone supplies no running feedback.
assert.match(genButton({phase:'running',automatic_enabled:true,running_known:true,running:true},'automatic'),/role="switch"[^>]*aria-checked="true"/); // The automatic policy owns its selection.
assert.match(genButton({phase:'manual',automatic_enabled:false},'automatic'),/aria-checked="false"[^>]* disabled/); // Relay ownership prevents enabling the automatic sequence.
assert.doesNotMatch(genButton({phase:'manual',automatic_enabled:true},'automatic'),/ disabled/); // An active policy can be released.
assert.match(context.outputCommandCards(),/aria-label="RO3 [^"]*"[^>]*data-relay-channel="3" data-relay-mode="(?:off|on)"/); // One switch controls output 3.
const bankBeforeRelay=context.state.local_io;context.state.local_io={assignments_valid:true,ac_charger_do:3,relay_view:'boot-1',relay_timeout_ms:12000}; // Supply a valid current role independent of the generator fixture.
assert.match(context.relayOutputButtons(3,'auto',false,{mode:'auto',pin_known:true,pin_high:false}),/aria-checked="false"[^>]*data-relay-channel="3" data-relay-mode="on"/); // Starting a low output needs only one action.
assert.match(context.relayOutputButtons(3,'off',false,{mode:'off',pin_known:true,pin_high:false}),/data-relay-channel="3" data-relay-mode="auto"/); // An overridden relay must offer a return to automatic control.
context.state.local_io=bankBeforeRelay; // Resume the generator fixture.
assert.match(context.overviewGeneratorControl(),/data-generator="start"/); // The generator operating card uses its sequenced command.
context.settings.modular_devices=savedGeneratorDevices;
console.log('PASS: generator Auto is directly selectable, reflects measured policy, and distinguishes manual relay ownership');

runtimeChecks.push(async()=>{
  const recent=context.graphBlockKey([0,100,200,1],3600,{device:'jbd',metric:'heater_power',unit:'W'}); // The same transitions serve every period.
  assert.equal(recent,context.graphBlockKey([0,100,200,1],300,{device:'jbd',metric:'heater_power',unit:'W'})); // Do not download states again for finer points.
  assert(context.olderGraphBlock(recent,recent.replace(':200:1:',':260:2:'))); // A newer end can use earlier samples while refreshing.
  for(const key of [recent,recent.replace(':100:',':130:'),recent.replace('jbd','other'),recent.replace(':200:',':180:')])assert(!context.olderGraphBlock(recent,key)); // Do not preview a reset, a replacement or another device.
  const statuses={},batch=vm.createContext({controlCommandPending:false,firmwareUpload:{active:false}, // Model an idle controller.
    historyDisplayWindow:()=>null,historyDisplayIdentity:()=>'card',displaySummaryOption:()=>false,cancelExactChart(){}, // Group readings from one storage generation.
    obsHistoryPending:new Set(),obsHistoryErrors:new Map(),showHistoryProgress(){},PREVIEW:false,equipmentFetchController:null,equipmentRequest:0,
    historyTab:'battery',page:'history',equipmentRange:'all',equipmentDate:'',equipmentData:{},
    AbortController,URLSearchParams,Date,
    q:id=>statuses[id]||(statuses[id]={textContent:''}),
    drawHistoryGraph:id=>{(statuses['#inspect-'+id]||(statuses['#inspect-'+id]={})).textContent='Tap for readings.';}});
  vm.runInContext(js.slice(js.indexOf('async function loadEquipmentHistory(){'),js.indexOf('// Redraw at the actual viewport')),batch);
  const options=Array.from({length:10},(_,i)=>({id:'m'+i,device:'jbd',metric:'metric_'+i}));
  batch.equipmentPanels=[{id:'battery',options:options.slice(0,9)}];let calls=[];
  batch.requestDisplayHistoryRows=async params=>{const metrics=params.get('metric').split(',');calls.push(metrics);return metrics.map(metric=>({metric,value:1,epoch:1}));};
  await batch.loadEquipmentHistory();assert.equal(calls.length,1);assert.equal(calls[0].length,9);assert.equal(batch.equipmentData.m8.length,1);
  await batch.loadEquipmentHistory();assert.equal(calls.length,1,'nine-metric cache avoids repeated scan');
  batch.equipmentData={};batch.equipmentZoom={}; // Exercise a later failure after first visible measurements.
  batch.requestDisplayHistoryRows=async(_,signal,show)=>{show([{device:'jbd',metric:'metric_0',value:14,epoch:1}]);throw Object.assign(Error('History page unavailable'),{noRawFallback:true})}; // Fail after a valid page.
  await batch.loadEquipmentHistory();assert.equal(batch.equipmentData.m0[0].value,14);assert.equal(batch.equipmentData.m0._range,undefined); // Preserve the visible reading without marking it complete.
  batch.equipmentData={};batch.equipmentPanels=[{id:'battery',options:[{id:'first',device:'jbd',metric:'__proto__'},{id:'second',device:'jbd',metric:'__proto__'}]}]; // Exercise duplicate and object-like metric names.
  batch.requestDisplayHistoryRows=async()=>[{metric:'__proto__',value:2,epoch:2},{metric:'other',value:9,epoch:2},{metric:'__proto__',value:1,epoch:1}]; // Keep input order visible to each trace.
  await batch.loadEquipmentHistory(); // Populate both traces from the same response.
  assert.deepEqual(Array.from(batch.equipmentData.first,p=>p.value),[2,1]);assert.deepEqual(Array.from(batch.equipmentData.second,p=>p.value),[2,1]); // Preserve values and order for each trace.
  assert.notEqual(batch.equipmentData.first,batch.equipmentData.second);assert.notEqual(batch.equipmentData.first._range,batch.equipmentData.second._range); // Preserve per-trace cache metadata.
  batch.equipmentData={};batch.equipmentPanels=[{id:'battery',options:options.slice(0,9)},{id:'extra',options:options.slice(8)}];
  let release,entered;const waiting=new Promise(r=>entered=r);calls=[];
  batch.requestDisplayHistoryRows=async params=>{const metrics=params.get('metric').split(',');calls.push(metrics);if(calls.length===2){entered();await new Promise(r=>release=r)}return metrics.map(metric=>({metric,value:1,epoch:1}));};
  const pending=batch.loadEquipmentHistory();await waiting;
  assert.equal(statuses['#inspect-extra'].textContent,'Loading recorded samples...','partial panel cannot claim finished before final metric');
  const activeGeneration=batch.equipmentRequest;await batch.loadEquipmentHistory();
  assert.equal(calls.length,2,'rebuilding the same pending view must not enqueue duplicate scans');
  assert.equal(batch.equipmentRequest,activeGeneration,'same-view refresh retains the active request');
  release();await pending;assert.equal(batch.equipmentData.m9.length,1);assert.equal(statuses['#inspect-extra'].textContent,'Tap for readings.');
  console.log('PASS: all nine battery metrics use one scan; partial multi-group panels stay loading until every metric arrives');
}); // This shared-context fixture runs serially below.

runtimeChecks.push(async()=>{
  const saved={page:context.page,state:context.state,settings:context.settings,stateLoadError:context.stateLoadError,hasLiveDashboardState:context.hasLiveDashboardState,controlCommandPending:context.controlCommandPending,firmwareUpload:context.firmwareUpload,dashboardWarmArmed:context.dashboardWarmArmed,dashboardWarmComplete:context.dashboardWarmComplete,dashboardWarmRunning:context.dashboardWarmRunning,refreshInFlight:context.refreshInFlight,documentQuery:context.document.querySelector,fetchWithTimeout:context.fetchWithTimeout,preparedManifest:context.preparedManifest,sharedRollingEnergy:context.sharedRollingEnergy,prepareDashboardPlots:context.prepareDashboardPlots,conceptLoadContext:context.conceptLoadContext,batteryLevelOption:context.batteryLevelOption,configuredSolarDevices:context.configuredSolarDevices,availableDeviceRegistry:context.availableDeviceRegistry}; // Restore the shared preview after exercising each independent History owner.
  const calls={manifest:0,rolling:0,plots:0,context:0}; // Count only the production warm stages needed by a direct Controls landing.
  try{
    context.page='controls';context.state={history_cache_id:'card',history_queries:{history_blocks:1,exact_pages:true,plot_summary:false,state_intervals:true,daily_summary:false,battery_week:false}};context.settings={modular_devices:[]};context.stateLoadError='';context.hasLiveDashboardState=true;context.controlCommandPending=false;context.firmwareUpload={active:false};context.dashboardWarmArmed=true;context.dashboardWarmComplete=false;context.dashboardWarmRunning=false;context.refreshInFlight=false;context.document.querySelector=()=>null; // Make the idle admission represent a direct Controls page with no editable overlay.
    context.availableDeviceRegistry=()=>true;context.batteryLevelOption=()=>null;context.configuredSolarDevices=()=>[];context.preparedManifest=async()=>{++calls.manifest;return {identity:'card',complete:true,sources:[]}};context.sharedRollingEnergy=async()=>{++calls.rolling;return {rows:[]}};context.prepareDashboardPlots=async()=>{++calls.plots;return true};context.conceptLoadContext=async()=>{++calls.context;return true}; // Stub only controller/network boundaries; the warm scheduler and admission remain production code.
    await context.warmDashboardHistory(); // Exercise the same queue used after startup and after navigation.
    assert.deepEqual(calls,{manifest:1,rolling:1,plots:1,context:1},'direct Controls should admit the warm History queue');assert.equal(context.dashboardWarmComplete,true,'direct Controls should finish the compatible warm queue'); // Controls must not require a History tab visit before background preparation begins.

    context.graphMemory.clear();context.graphMemoryIdentity='';context.state.history_cache_id='card'; // Start a clean first-paint cache for the Battery detail.
    const source=[9,1000,90000,123],option={device:'jbd',metric:'soc',unit:'%'},from=90000-86400,to=90000; // Supply one complete daily source overlapping a 24-hour detail.
    const dailyKey=context.graphBlockKey(source,86400,option);context.rememberGraphBlock(dailyKey,[{firstEpoch:50000,lastEpoch:80000,sum:240,firstValue:60,min:55,max:65,lastValue:62,count:4,flags:0}]); // Hold only coarse verified data; hourly remains absent.
    const catalog={identity:'card',sources:[source],complete:true};let painted=null;const early=await context.paintSavedBlocks(catalog,[option],from,to,()=>true,rows=>{painted=rows}); // Call the real first-paint selector, not a string fixture.
    assert.equal(early,painted,'daily coverage should provide a 24H first frame');assert.ok(painted&&painted.length&&painted[0].plotSummary,'first Battery 24H frame should be a measured summary');assert.equal(painted[0].value,60,'coarse daily value should be visible before hourly refinement'); // Finer reads may replace this projection later.

    context.graphMemory.clear();const warmRows=[{epoch:70000,value:71}],warmKey=context.graphBlockKey([9,1000,90000,123],3600,option),slots=new Map([[warmKey,{key:warmKey,rows:warmRows,identity:'card'}]]),retained=new Map(); // Seed one exact IndexedDB record from the same recording.
    const db={transaction(){const tx={oncomplete:null,onabort:null,onerror:null,objectStore(){return {get(slot){const request={result:slots.get(slot)};Promise.resolve().then(()=>{if(request.onsuccess)request.onsuccess();if(tx.oncomplete)tx.oncomplete()});return request}}}};return tx}}; // Model the asynchronous IndexedDB transaction boundary only.
    context.graphCatalog={identity:'card',closedKeys:new Set()};const hits=context.graphTiming.diskHits;await context.graphStoreBlocks(db,[warmKey],null,null,retained);assert.deepEqual(retained.get(warmKey),warmRows);assert.deepEqual(context.graphMemory.get(warmKey),warmRows);assert.equal(context.graphTiming.diskHits,hits+1,'warm IndexedDB restore should populate the working set'); // A warm view must not need a controller request.
    context.state.history_cache_id='replacement';context.graphMemory.clear();await context.graphStoreBlocks(db,[warmKey],null,null,new Map());assert.equal(context.graphMemory.has(warmKey),false,'a replacement recording cannot adopt an old warm block'); // Identity rejection prevents stale first frames.

    context.state.history_cache_id='card';context.graphMemory.clear();const bytes=new Uint8Array(60),view=new DataView(bytes.buffer);view.setUint8(0,0);view.setUint8(1,0);view.setUint16(2,1,true);for(let i=0;i<16;i++)view.setUint8(4+i,i===0?37:0);view.setFloat64(20,70,true);view.setFloat32(28,70,true);view.setFloat32(32,68,true);view.setFloat32(36,72,true);view.setFloat32(40,71,true);view.setUint32(44,70000,true);view.setUint32(48,70000,true);view.setUint32(52,1,true);view.setUint32(56,0,true);let checksum=2166136261;for(const byte of bytes)checksum=Math.imul(checksum^byte,16777619)>>>0; // Build one valid production page, then interrupt it before publication.
    const priorFetch=context.fetchWithTimeout;context.fetchWithTimeout=async()=>({ok:true,headers:{has:()=>true,get:name=>name==='X-History-Sources'?'1':String(checksum)},arrayBuffer:async()=>{context.state.history_cache_id='replacement';return bytes.buffer}}); // Replace the recording only after the full body arrives.
    await assert.rejects(()=>context.graphPage([[0,70000,70000,1]],[option],3600),/History recording changed/);assert.equal(context.graphMemory.size,0,'an interrupted response must not enter the cache');context.fetchWithTimeout=priorFetch; // Restore the transport seam after proving late data is discarded.
    console.log('PASS: direct Controls warm admission, Battery 24H coarse first paint, warm IndexedDB identity reuse, and interrupted page discard');
  }finally{Object.assign(context,saved);context.document.querySelector=saved.documentQuery;context.fetchWithTimeout=saved.fetchWithTimeout} // Restore dashboard state even if a focused regression fails.
}); // This graph persistence fixture runs serially below.

(async function finishRuntimeChecks(){ // An unresolved fixture must fail instead of silently ending Node.
 const deadline=setTimeout(()=>{console.error('FAIL: asynchronous runtime fixture did not finish');process.exitCode=1},15000); // Keep a bounded event-loop owner until completion.
 try{for(let i=0;i<runtimeChecks.length;i++){console.log('RUN: asynchronous runtime fixture '+(i+1));await runtimeChecks[i]()}console.log('PASS: all '+runtimeChecks.length+' asynchronous runtime fixtures completed')} // Shared state cannot race between fixtures.
 catch(error){console.error(error);process.exitCode=1} // Preserve the actual failing assertion.
 finally{clearTimeout(deadline)} // Completed work must not keep the host process alive.
})(); // Measurement flags return before entering this offline-only harness.
