function routeFor(from,to){
  var direction=to.y>=from.y?1:-1,span=Math.max(80,Math.abs(to.y-from.y)*.48),bend=Math.max(34,Math.min(150,Math.abs(to.x-from.x)*.28));
  return {c1:{x:from.x+(to.x>=from.x?bend:-bend),y:from.y+direction*span},c2:{x:to.x-(to.x>=from.x?bend:-bend),y:to.y-direction*span}};
}
function flowIntensity(watts){
  var amount=Math.max(FLOW_LOW_W,Math.min(FLOW_HIGH_W,Number(watts))); // Bound measured watts before visual encoding.
  var normalized=(amount-FLOW_LOW_W)/(FLOW_HIGH_W-FLOW_LOW_W);
  return Math.pow(normalized,FLOW_INTENSITY_EXPONENT); // Keep the scale monotonic and capped while making low and moderate measured power easier to distinguish.
}
function flowSpeed(watts){
  var value=Math.abs(Number(watts));return Number.isFinite(value)&&value>0?3+112*Math.pow(Math.min(value,2000)/2000,.66):0; // Pixels per second, independent of route length.
}
function flowRouteLength(from,to,route){
  var length=0,previous=from;
  for(var i=1;i<=16;i++){var t=i/16,u=1-t,point={x:u*u*u*from.x+3*u*u*t*route.c1.x+3*u*t*t*route.c2.x+t*t*t*to.x,y:u*u*u*from.y+3*u*u*t*route.c1.y+3*u*t*t*route.c2.y+t*t*t*to.y};length+=Math.hypot(point.x-previous.x,point.y-previous.y);previous=point}
  return Math.max(1,length);
}
var flowMotion={};
function flowAdvance(id,speed,length,now){
  var previous=flowMotion[id],elapsed=previous?Math.min(100,Math.max(0,now-previous.time))/1000:0;
  var phase=previous?previous.phase:0;
  phase=(phase+speed*elapsed/length)%1;flowMotion[id]={time:now,phase:phase};return phase;
}
function ribbon(ctx,from,to,watts,width,id,options){ // Draw a continuous wire and highlights spaced by physical distance.
  options=options||{}; // An unlabelled test path can use the default colour.
  var measured=historyFinite(watts)&&Number(watts)>=0.1,powered=measured||options.energized===true,animate=measured&&!motionReduced.matches&&!document.hidden; // Respect confirmed contact evidence and reduced motion.
  var amount=measured?Number(watts):0,intensity=measured?flowIntensity(amount):powered?.15:0; // Keep voltage-only movement at the established fixed level.
  var route=options.route||routeFor(from,to),color=flowWireColour(options.domain,powered); // All active conductors use the same domain colour; idle ones use graphite.
  var length=flowRouteLength(from,to,route),speed=animate?flowSpeed(amount):0; // Energized contacts stay illuminated without invented traffic.
  var phase=flowAdvance(id,speed,length,performance.now()),gauge=powered?(width||2)+1.8*intensity:1.35; // Encode higher measured power with a wider wire.
  ctx.save();ctx.beginPath();ctx.moveTo(from.x,from.y);ctx.bezierCurveTo(route.c1.x,route.c1.y,route.c2.x,route.c2.y,to.x,to.y); // Reuse one curve for the wire and highlights.
  ctx.lineCap='round';ctx.strokeStyle=color;ctx.setLineDash([]); // Round the ends at the terminals.
  if(powered){ctx.lineWidth=gauge+7;ctx.globalAlpha=.09+.055*intensity;ctx.stroke();} // Add a faint halo only where there is evidence of power.
  ctx.lineWidth=gauge;ctx.globalAlpha=powered?.88:.95;ctx.stroke(); // Leave the idle topology readable.
  if(animate){ // Canvas dash lengths keep the same speed around bends as on straight runs.
    var spacing=length/Math.max(1,Math.round(length/(98-44*intensity))),run=Math.min(spacing*.55,14+12*intensity); // Fit whole periods along the wire so phase wraps seamlessly.
    for(var layer=0;layer<3;layer++){ // Three co-terminating dashes make a soft trail behind a bright tip.
      var tail=run*[1,.48,.1][layer]; // Shorten the successive strokes toward the leading edge.
      ctx.setLineDash([tail,spacing-tail]);ctx.lineDashOffset=tail-phase*length; // Move toward the receiving port.
      ctx.strokeStyle=layer===2?'#fff':color;ctx.globalAlpha=layer===0?.5:.96;ctx.lineWidth=gauge+[1.6,1.1,.2][layer];ctx.stroke(); // Keep the core narrower than the colour.
    }
    ctx.beginPath();ctx.arc(to.x,to.y,1.7+intensity,0,Math.PI*2);ctx.fillStyle=color;ctx.globalAlpha=.95;ctx.fill(); // Light the receiving port.
  }
  ctx.restore(); // Keep dash and opacity settings local to each branch.
}
function chargerContribution(type){ // Both unmetered chargers share one signed DC balance.
  var ac=type==='AC Charger',balance=state&&state.power_balance||{},flow=state&&state.ac_flow||{}; // Read the snapshot used for the visible equipment.
  var attributed=ac?balance.ac_charger_power_w:balance.renogy_power_w; // Preserve controller calculations when a complete attribution is available.
  if(PREVIEW&&historyFinite(attributed))return {watts:Number(attributed),net:false}; // Use only the fixture's supplied quantities in a demonstration.
  if(!state||stateLoadError||flow.generator_running!==false)return null; // An unknown or parallel generator contribution cannot be isolated.
  var line=flow.ac_charger_enable_known===true&&flow.ac_charger_enabled===true&&flow.ac_charger_source_permitted===true&&flow.ats_fault!==true&&acChargerLive(); // Require confirmed Line Power and an enabled AC charger.
  var truck=flow.renogy_enable_known===true&&flow.renogy_enabled===true&&flow.vehicle_power_available===true&&renogyIndicated(); // The vehicle path is independent of inverter use.
  if(ac?!line:!truck)return null; // Never animate a disconnected or disabled charger.
  if(!truck&&configuredLocalType('Renogy')&&flow.vehicle_power_available!==false&&!(flow.renogy_enable_known===true&&flow.renogy_enabled===false))return null; // Do not assume an uncertain vehicle source is off.
  if(!line&&configuredLocalType('AC Charger')&&flow.ac_charger_source_permitted!==false&&!(flow.ac_charger_enable_known===true&&flow.ac_charger_enabled===false))return null; // Prevent an uncertain line source from being attributed to vehicle charging.
  var bank=batteryBankReadings(); // Use exactly one selected bank even if several monitors exist.
  if(!bank||!bank.fresh||bank.voltage_only)return null; // A stale reading or voltage alone cannot establish power.
  var signed=historyFinite(bank.power_w)?Number(bank.power_w):historyFinite(bank.voltage_v)&&historyFinite(bank.current_a)?Number(bank.voltage_v)*Number(bank.current_a):null; // Discharging is negative.
  var solar=historyFinite(balance.direct_solar_power_w)?Math.max(0,Number(balance.direct_solar_power_w)):configuredSolarDevices().length?null:0; // An absent array differs from a stale one.
  if(!historyFinite(signed)||!historyFinite(solar))return null; // Stop on incomplete input measurements.
  var total=signed-solar,partial=false,combined=line&&truck; // The bank has already absorbed production and supplied any shortfall.
  function load(m){if(m&&m.fresh===true&&historyFinite(m.load_power_w))total+=Math.max(0,Number(m.load_power_w));else partial=true} // Add only known loads once and mark partial coverage.
  load(state.dc_load_meter); // Includes the assigned DC meter regardless of its protocol.
  if(state.inverter_load_meter&&state.inverter_load_meter.enabled)load(state.inverter_load_meter); // Count DC input, never the downstream AC output again.
  additionalShuntDevices().forEach(function(d){ // Secondary bank readings, solar and charging meters overlap primary sources.
    var role=shuntCircuit(d.role);if(role!=='Custom DC branch'&&role!=='Additional DC circuit')return; // Only independently monitored DC circuits extend the balance.
    var m=shuntMeter(d.id);if(role==='Additional DC circuit'){load(m);return} // Historical load-only circuits use positive consumption.
    if(m&&m.fresh&&historyFinite(m.power_w))total-=Number(m.power_w);else partial=true; // A custom input supplies the bus and a negative branch consumes power.
  }); // No additional battery or branch can replace the selected bank.
  configuredType('PZEM-017').forEach(function(d){ // Independent voltage meters report positive load watts.
    if(d.role!=='Additional DC circuit')return; // The camper meter was counted once above.
    var m=(state.pzem_dc||[]).find(function(value){return value.id===d.id}); // Match the exact configured circuit.
    if(m&&m.fresh&&historyFinite(m.power_w))total+=Math.max(0,Number(m.power_w));else partial=true; // Missing demand cannot be manufactured.
  }); // Leave downstream AC and estimated internal heater consumption outside this DC boundary.
  return {watts:Math.max(0,total),net:true,combined:combined,partial:partial}; // Keep the combined contribution undivided and out of the energy counters.
} // A single-owner estimate drives animation only when its source is confirmed.
function liveFlowWatts(id){
  var value=null;
  var local=configuredDevice(id); // Use the saved registry to identify the measured circuit.
  if(local&&localEquipmentType(local.type)&&local.system_role!==true)return null; // Independent board contacts supply no watt measurement.
  if(id==="battery"){
    var b=batteryBankReadings(); // Follow the bank monitor shown by the gauge.
    value=b&&b.fresh&&historyFinite(b.power_w)?Math.abs(Number(b.power_w)):null; // Stale or voltage-only battery lines stay still.
  }else if(id==="loads"){
    value=loadsLive()&&historyFinite(state.dc_load_meter.load_power_w)?Number(state.dc_load_meter.load_power_w):null;
  }else if(id==="inverter"){
    var inverter=state&&state.inverter_load_meter;
    value=inverter&&inverter.enabled&&inverter.fresh&&historyFinite(inverter.load_power_w)?Number(inverter.load_power_w):null;
  }else if(local&&(local.type==='Renogy'||local.type==='AC Charger')){ // Match the source by registered function.
    var contribution=chargerContribution(local.type);value=contribution&&!contribution.combined?contribution.watts:null; // Never animate two paths with the same combined watts.
  }else if(local&&local.type==='Generator'){
    value=generatorLive()&&state.generator&&historyFinite(state.generator.power_w)?Number(state.generator.power_w):null;
  }else if(local&&localEquipmentType(local.type)){
    value=null;
  }else if(additionalShuntDevices().some(function(d){return d.id===id})){
    var meter=shuntMeter(id),watts=meter&&meter.fresh?(shuntIsSigned(local.role)?meter.power_w:meter.load_power_w):null; // Use the signed sample only for a bidirectional meter.
    value=historyFinite(watts)?Math.abs(Number(watts)):null; // Direction belongs to the path; magnitude sets its motion.
  }else{
    var controller=(state&&state.controllers||[]).find(function(c){return c.id===id});
    if(controller&&controller.fresh&&["online","faulted","inhibited"].indexOf(controller.health)>=0){
      value=solarIdleStage(controller)?0:solarDisplayWatts(controller); // Flow needs a producing stage even when the idle power register drifts.
    }
  }
  return historyFinite(value)&&Number(value)>=0?Number(value):null;
}
function localFlowMotion(id,watts){
  if(id==='inverter'){var present=acFlowState().source_a_available;return {watts:present===false?null:watts,energized:present===true&&!historyFinite(watts)};}
  var device=configuredDevice(id);
  if(device&&localEquipmentType(device.type)&&device.system_role!==true)return {watts:null,energized:false}; // Contact-only equipment has a static path.
  if(!device||!['Renogy','AC Charger'].includes(device.type))return {watts:watts,energized:false};
  var status=localChargerState(device),active=status.active;
  return {watts:active?watts:null,energized:active&&!historyFinite(watts)};
}
function flowEndpoints(id,from,to,bus,watts){
  var battery=batteryBankReadings(), batteryDischarging=id==="battery"&&battery&&battery.flow_state==="Discharging",localDevice=(settings.modular_devices||[]).find(function(d){return d.id===id&&localEquipmentType(d.type)}),localInverter=localDevice&&localDevice.type==='Inverter',source=id!=="battery"&&id!=="loads"&&id!=="inverter"&&!localInverter&&!additionalShuntDevices().some(function(d){return d.id===id});
  var measured=shuntMeter(id); // A branch can conduct in either direction without moving the device icon.
  if(measured&&measured.fresh&&historyFinite(measured.power_w)){ // Use the actual signed sample, never an assumed output state.
    var role=measured.monitored_role||devicePresentation(id).role,section=shuntCategory(role); // Match the drawing's equipment row.
    if(shuntIsSigned(role)){ // Preserve the old load-only direction for older configurations.
      var anchor=section==='sources'||section==='performance'?from:to; // Always terminate at the edge nearest the bus.
      var feeding=role==='Battery bank'?Number(measured.power_w)<0:Number(measured.power_w)>0; // A discharging battery or producing charger feeds the bus.
      return {from:feeding?anchor:bus,to:feeding?bus:anchor,watts:historyFinite(watts)?Math.abs(Number(watts)):0}; // Keep stale or zero paths still.
    } // Only signed meters select a live direction.
  } // Standard equipment uses the ordinary flow path.
  return {from:source?from:batteryDischarging?to:bus,to:source||batteryDischarging?bus:to,watts:Number.isFinite(Number(watts))?Math.abs(Number(watts)):0};
}
function flowSocketRect(icon){ // Route each wire and align each label at the icon's resting position.
  var rect=icon.getBoundingClientRect(),move=icon.nodeType===1?getComputedStyle(icon).translate:'none'; // Read the actual offset during both directions of the animation.
  if(!move||move==='none')return rect; // Touch screens and reduced motion keep the native rectangle.
  var lift=parseFloat(move.split(' ')[1])||0; // The shared lift translates only the symbol vertically in pixels.
  return {left:rect.left,right:rect.right,top:rect.top-lift,bottom:rect.bottom-lift,width:rect.width,height:rect.height}; // Exclude motion without losing the layout offset of the parent.
}
function drawEnergy(){ // Locate the rendered equipment and update the live diagram.
  var canvas=q("#energyCanvas"),board=q("#busboard");if(!canvas||!board)return;
  if(energyFrame&&typeof cancelAnimationFrame==="function")cancelAnimationFrame(energyFrame);
  var box=board.getBoundingClientRect(),ratio=window.devicePixelRatio||1;var pixelsWide=Math.round(box.width*ratio),pixelsHigh=Math.round(box.height*ratio);if(canvas.width!==pixelsWide)canvas.width=pixelsWide;if(canvas.height!==pixelsHigh)canvas.height=pixelsHigh;canvas.style.width=box.width+"px";canvas.style.height=box.height+"px";
  var ctx=canvas.getContext&&canvas.getContext("2d");if(!ctx)return;ctx.setTransform(ratio,0,0,ratio,0,0);ctx.clearRect(0,0,box.width,box.height);
  var center=board.getBoundingClientRect(),dc=board.querySelector(".dc-flow-extension")||board,busObject=dc.querySelector(".junction-mark"),busRect=busObject&&busObject.getBoundingClientRect(),bus=busRect?{x:busRect.left-center.left+busRect.width/2,y:busRect.top-center.top+busRect.height/2}:{x:box.width/2,y:box.height/2},nodes=[].slice.call(dc.querySelectorAll(".map-device"));
  nodes.forEach(function(node){ // Place a connection at the edge of each real equipment label.
    var object=node.querySelector('.object')||node,icon=flowSocketRect(object),r=node.getBoundingClientRect?node.getBoundingClientRect():icon,id=node.dataset.device; // Include text in the clearance around every node.
    var x=r.left-center.left+r.width/2,from={x:x,y:r.bottom-center.top},to={x:x,y:r.top-center.top},port={x:bus.x,y:bus.y},side=node.closest&&node.closest('.local-bank'); // Use separate input, load and local-source lanes.
    if(side){var left=x<bus.x;from={x:(left?icon.right:icon.left)-center.left,y:icon.top-center.top+icon.height/2};if(busRect)port.x=(left?busRect.left:busRect.right)-center.left} // Local chargers feed the sides of the bus without crossing another symbol.
    else if(busRect){ // Space the ports around the perimeter of the round bus.
       var above=icon.top<busRect.top,offset=Math.max(-.6,Math.min(.6,(x-bus.x)/Math.max(1,box.width*.4))); // Preserve the vertical centre lane.
       port.x+=offset*busRect.width/2;port.y+=(above?-1:1)*Math.sqrt(1-offset*offset)*busRect.height/2;
     }
    var motion=localFlowMotion(id,liveFlowWatts(id)),flow=flowEndpoints(id,from,to,port,motion.watts),a=flow.from,b=flow.to,mx=(a.x+b.x)/2,my=(a.y+b.y)/2; // Preserve measured direction, including battery discharge.
    var route=side?{c1:{x:mx,y:a.y},c2:{x:mx,y:b.y}}:{c1:{x:a.x,y:my},c2:{x:b.x,y:my}}; // Keep all bends inside the open wiring corridor.
    ribbon(ctx,a,b,flow.watts,2,id,{energized:motion.energized,domain:'dc',route:route}); // A static wire also remains visible.
  });
  drawAcEnergy(ctx,board); // Connect the inverter output to the AC transfer switch.
  if(page==="overview"&&!motionReduced.matches&&typeof requestAnimationFrame==="function")energyFrame=requestAnimationFrame(drawEnergy); // Keep measured power flow running even when the device reduces unrelated page motion.
}
function acFlowActive(kind,f){
  if(!f||f.ats_output_ac_valid!==true)return false;
  var a=f.ats_source==='inverter'&&f.source_a_available===true,b=f.ats_source==='line_power'&&f.source_b_available===true; // Route the Line Power path from observed AC feedback.
  if(kind==='inverter')return a;
  if(kind==='line_power')return b&&f.generator_running!==true; // Route the Line Power path from observed AC feedback.
  if(kind==='generator')return b&&f.generator_running===true;
  return kind==='load'&&(a||b);
}
function acFlowReading(kind,f){
  if(!acFlowActive(kind,f))return null;
  var meter=f.ac_meter,value=meter&&meter.fresh===true?meter.power_w:null;
  return historyFinite(value)&&Number(value)>=0?Number(value):null;
}
function acFlowMotion(kind,f){
  var watts=acFlowReading(kind,f);
  return {watts:watts,energized:acFlowActive(kind,f)&&watts===null};
}
function acSourceBMerge(branches,switchLeft){ // Join the source pair around its own midpoint before connecting to the switch.
  var right=Math.max.apply(null,branches.map(function(b){return b.from.x}));
  var heights=branches.map(function(b){return b.from.y}); // Use rendered ports so wrapping labels cannot skew the branch heights.
  return {x:right+(switchLeft.x-right)*.62,y:(Math.min.apply(null,heights)+Math.max.apply(null,heights))/2}; // Leave space for a common trunk into the switch.
}
function drawAcEnergy(ctx,board){ // Join AC sources at their shared transfer switch.
  var stage=board&&board.querySelector('#acFlowExtension');if(!stage||!ctx)return;
  var center=board.getBoundingClientRect(),f=acFlowState(),junction=stage.querySelector('.junction.ac-flow-switch'),load=stage.querySelector('.sinkbank .map-device[data-ac-kind="load"]'),inverter=board.querySelector('.dc-flow-extension .map-device[data-device="inverter"]'),switchIcon=junction&&junction.querySelector('.junction-mark'),loadIcon=load&&load.querySelector('.object'),inverterIcon=inverter&&(inverter.querySelector('.object .icon-glyph')||inverter.querySelector('.object'));
  function point(el,edge){var r=el&&(el===inverter?el.getBoundingClientRect():flowSocketRect(el));if(!r)return null;if(edge==='left')return {x:r.left-center.left,y:r.top-center.top+r.height/2};if(edge==='right')return {x:r.right-center.left,y:r.top-center.top+r.height/2};return {x:r.left-center.left+r.width/2,y:(edge==='bottom'?r.bottom:r.top)-center.top}}
  function draw(from,to,kind,id,route){var motion=acFlowMotion(kind,f);if(from&&to)ribbon(ctx,from,to,motion.watts,2,id,{energized:motion.energized,route:route,domain:'ac'})}
  var branches=[].slice.call(stage.querySelectorAll('.ac-source-nodes .map-device[data-ac-kind]')).map(function(node){return {kind:node.dataset.acKind,id:node.dataset.device||node.dataset.acKind,from:point(node.querySelector('.object'),'right')}}).filter(function(b){return b.from}); // Land each conductor on the tile edge, independent of the symbol inside.
  if(branches.length&&junction&&load&&junction.style&&load.style){ // Align visible icon centres independently of their caption heights.
     var targetY=acSourceBMerge(branches,point(switchIcon,'left')).y; // Use the same source midpoint as the conductor merge.
     function alignPort(button,icon){ // Compensate only for the measured difference in label layout.
       var port=point(icon,'left');if(!port)return; // Omit equipment that has not rendered its symbol.
       var delta=targetY-port.y;if(Math.abs(delta)<.05)return; // Skip style writes on steady frames.
       var shift=(button.flowOffset||0)+delta; // Remove the effect of the last offset when the viewport changes.
       button.flowOffset=shift;button.style.translate='0 '+shift+'px'; // Move the whole interactive target and its labels as a unit.
     }
     alignPort(junction,switchIcon);alignPort(load,loadIcon); // Re-read the corrected ports before drawing this frame.
   }
   var switchLeft=point(switchIcon,'left'),switchRight=point(switchIcon,'right'),switchBottom=point(switchIcon,'bottom');
  if(!switchLeft||!switchRight||!switchBottom)return;
  if(branches.length){
    var merge=acSourceBMerge(branches,switchLeft),selected=f.generator_running===true?'generator':'line_power'; // Route the Line Power path from observed AC feedback.
    branches.forEach(function(b){var bend=(merge.x-b.from.x)*.55;draw(b.from,merge,b.kind,'ac_'+b.id+'_branch',{c1:{x:b.from.x+bend,y:b.from.y},c2:{x:merge.x-bend*.45,y:merge.y}})});
    var span=(switchLeft.x-merge.x)/3;
    draw(merge,switchLeft,selected,'ac_source_b_trunk',{c1:{x:merge.x+span,y:merge.y},c2:{x:switchLeft.x-span,y:switchLeft.y}});
  }
  var acInput=point(inverter&&inverter.getBoundingClientRect?inverter:inverterIcon,'bottom'),acPort=point(switchIcon,'top'); // Clear the inverter name and reading before joining its AC output.
  if(acInput&&acPort){var middle=(acInput.y+acPort.y)/2;draw(acInput,acPort,'inverter','inverter_ac_route',{c1:{x:acInput.x,y:middle},c2:{x:acPort.x,y:middle}})}  // The inverter feeds the top of the AC transfer switch.
  var loadLeft=point(loadIcon,'left'); // Join the switch to the load across the horizontal AC stage.
  var lowerLoad=loadLeft&&loadLeft.y>switchBottom.y+12&&Math.abs(loadLeft.x-switchBottom.x)<65; // Phones place the AC load below the transfer switch.
  if(lowerLoad)draw(switchBottom,point(loadIcon,'top'),'load','inverter_load_meter',null); // Use the actual lower load port.
  else if(loadLeft)draw(switchRight,loadLeft,'load','inverter_load_meter',{c1:{x:(switchRight.x+loadLeft.x)/2,y:switchRight.y},c2:{x:(switchRight.x+loadLeft.x)/2,y:loadLeft.y}}); // A measured zero keeps the output path still.
}
