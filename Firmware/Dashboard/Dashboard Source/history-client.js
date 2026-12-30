// History scans run in short board-side steps; polling leaves normal controls responsive.
function historyPollDelay(signal){return new Promise(function(resolve,reject){
  var timer=setTimeout(done,250);
  function done(){signal.removeEventListener('abort',cancel);resolve()}
  function cancel(){clearTimeout(timer);signal.removeEventListener('abort',cancel);reject(Error('History request cancelled'))}
  signal.addEventListener('abort',cancel,{once:true});if(signal.aborted)cancel();
})}
async function releaseHistoryRows(jobId,cancelled){
  var deadline=Date.now()+(cancelled?120000:30000); // Retry only while the corresponding server job can still exist.
  while(Date.now()<deadline){ // Keep cleanup bounded without blocking the user's next graph.
    var controller=new AbortController(),timer=setTimeout(function(){controller.abort()},5000); // Bound each individual network attempt.
    try{var response=await fetch('/api/v1/trends?'+(cancelled?'cancel_job_id=':'release_job_id=')+encodeURIComponent(jobId),{cache:'no-store',signal:controller.signal});if(response.status!==503)return}catch(error){}finally{clearTimeout(timer)} // Retry a busy or temporarily unreachable controller while preserving other responses.
    var remaining=deadline-Date.now();if(remaining>0)await new Promise(function(resolve){setTimeout(resolve,Math.min(2000,remaining))}); // Back off between attempts until the server's existing job lifetime expires.
  } // Let the server's abandonment policy finish cleanup if the connection never returns.
}
async function decodeBrowserHistoryBlock(compressed,rawBytes,checksum,compressedChecksum,signal){ // Decode one independently compressed History block on the browser.
  if(typeof DecompressionStream!=='function'||!(compressed instanceof Uint8Array)||compressed.length<1||compressed.length>6144||!Number.isInteger(rawBytes)||rawBytes<1||rawBytes>4096||!Number.isInteger(checksum)||checksum<0||checksum>4294967295||!Number.isInteger(compressedChecksum)||compressedChecksum<0||compressedChecksum>4294967295)throw Error('Compressed History block is unavailable'); // Keep unsupported browsers and invalid block bounds on the existing fallback.
  var compressedHash=2166136261;for(var byte of compressed)compressedHash=Math.imul(compressedHash^byte,16777619)>>>0;if(compressedHash!==(compressedChecksum>>>0))throw Error('Compressed History data failed verification'); // Check the exact encoded bytes, including any trailing corruption.
  var output=new Uint8Array(rawBytes),used=0,hash=2166136261,reader=new Blob([compressed]).stream().pipeThrough(new DecompressionStream('deflate')).getReader(); // Bound decompressed storage to the recorded block size.
  try{for(;;){if(signal&&signal.aborted)throw Error('History request cancelled');var part=await reader.read();if(signal&&signal.aborted)throw Error('History request cancelled');if(part.done)break;if(!part.value||used+part.value.length>rawBytes)throw Error('Compressed History block exceeds its size');output.set(part.value,used);for(var i=0;i<part.value.length;i++)hash=Math.imul(hash^part.value[i],16777619)>>>0;used+=part.value.length}if(used!==rawBytes||hash!==(checksum>>>0))throw Error('Compressed History block failed verification');return output}catch(error){try{await reader.cancel()}catch(ignored){}throw error}finally{reader.releaseLock()} // Refuse incomplete, oversized, corrupted or cancelled output before parsing any rows.
}
async function consumeBrowserHistoryBatch(batch,pairs,sampler,signal){ // Decode a bounded batch of exact device/measurement frames on the browser.
  if(!(batch instanceof Uint8Array)||batch.length>65536||!Array.isArray(pairs)||!sampler||typeof sampler.push!=='function'||typeof TextDecoder!=='function')throw Error('History block batch is invalid'); // Reject unsupported or oversized batches before reading their headers.
  var allowed=new Set(pairs.map(function(pair){return JSON.stringify([pair.device,pair.metric])})),view=new DataView(batch.buffer,batch.byteOffset,batch.byteLength),cursor=0,decoder=new TextDecoder('utf-8',{fatal:true}); // Preserve exact requested identities and reject malformed UTF-8.
  while(cursor<batch.length){ // Process each complete frame in the source-provided order.
    if(signal&&signal.aborted)throw Error('History request cancelled');if(batch.length-cursor<24||view.getUint16(cursor,true)!==0x4849||view.getUint16(cursor+2,true)!==1)throw Error('History block header is invalid'); // Refuse stale, truncated or incompatible frames.
    var deviceBytes=view.getUint16(cursor+4,true),metricBytes=view.getUint16(cursor+6,true),rawBytes=view.getUint32(cursor+8,true),compressedBytes=view.getUint32(cursor+12,true),rawChecksum=view.getUint32(cursor+16,true),compressedChecksum=view.getUint32(cursor+20,true),end=cursor+24+deviceBytes+metricBytes+compressedBytes; // Read the bounded little-endian frame envelope.
    if(!deviceBytes||deviceBytes>32||!metricBytes||metricBytes>48||!rawBytes||rawBytes>4096||!compressedBytes||compressedBytes>6144||end>batch.length)throw Error('History block length is invalid'); // Check every field before slicing the response.
    var device=decoder.decode(batch.subarray(cursor+24,cursor+24+deviceBytes)),metric=decoder.decode(batch.subarray(cursor+24+deviceBytes,cursor+24+deviceBytes+metricBytes)); // Decode complete identity fields without normalizing them.
    if(!allowed.has(JSON.stringify([device,metric])))throw Error('History block identity is unexpected'); // Never accept data belonging to another device or measurement.
    var compressed=batch.subarray(cursor+24+deviceBytes+metricBytes,end),raw=await decodeBrowserHistoryBlock(compressed,rawBytes,rawChecksum,compressedChecksum,signal); // Verify and decompress the frame before exposing any records.
    if(raw[raw.length-1]!==10)throw Error('History block ends inside a record');var text=decoder.decode(raw),lines=text.split('\n');lines.pop();if(lines.some(function(line){var fields=line.split(',');return fields.length<8||fields[3]!==device||fields[4]!==metric}))throw Error('History block contains mismatched records'); // Require complete rows belonging to the declared identity.
    if(signal&&signal.aborted)throw Error('History request cancelled');sampler.push(text);cursor=end; // Feed verified rows only while this browser request remains active.
  }
}
function createBrowserHistorySampler(pairs,fromEpoch,toEpoch,perDeviceDensity,reduction){ // Keep bounded History sampling on the browser while preserving the controller's final data rules.
  if(typeof TextEncoder!=='function'||typeof BigInt!=='function')throw Error('Browser History processing is unavailable'); // Leave older browsers on the existing server path.
  var encoder=new TextEncoder(),states=[],lookup=new Map(),pending=''; // Keep only the requested series and an unfinished recorded line.
  if(!Array.isArray(pairs)||pairs.length<1||pairs.length>16||pairs.some(function(pair){return !pair||typeof pair.device!=='string'||typeof pair.metric!=='string'||!pair.device||!pair.metric||pair.device.trim()!==pair.device||pair.metric.trim()!==pair.metric||/[\x00\r\n\t]/.test(pair.device)||/[\x00,\r\n\t]/.test(pair.metric)||encoder.encode(pair.device).length>32||encoder.encode(pair.metric).length>48})||new Set(pairs.map(function(pair){return JSON.stringify([pair.device,pair.metric])})).size!==pairs.length)throw Error('Invalid browser History selection'); // Keep browser requests inside the controller's exact pair and identity bounds.
  function numeric(text){if(!/^-?(?:0|[1-9]\d*)(?:\.\d+)?(?:[eE][+-]?\d+)?$/.test(text))return null;var n=Number(text);return Number.isFinite(n)&&Number.isFinite(Math.fround(n))?n:null} // Match the firmware's finite JSON-number rule.
  var total=0,limit=200000; // Bounded exact retrieval, not a random subset. Shorten long periods if the limit is reached.
  pairs.forEach(function(pair){var entry={device:pair.device,metric:pair.metric,rows:[]};states.push(entry);lookup.set(JSON.stringify([pair.device,pair.metric]),entry)});
  function retain(entry,point){if(reduction){reduction.add(point);return}if(total>=limit){var error=Error('History contains over 200,000 records. Choose a shorter period. No records were silently dropped.');error.exactHistoryLimit=true;throw error}entry.rows.push(point);total++}
  function consume(line){if(line.length>512||(/[^\x00-\x7f]/.test(line)&&encoder.encode(line).length>512))throw Error('History row exceeds its supported length');var fields=line.split(',');if(fields.length<8)return;var state=lookup.get(JSON.stringify([fields[3],fields[4]]));if(!state)return;if(!/^\d+$/.test(fields[0]))throw Error('History timestamp needs the controller fallback');var epoch=Number(fields[0]);if(epoch>4294967295)epoch=4294967295;if((fromEpoch&&epoch<fromEpoch)||(toEpoch&&epoch>toEpoch))return;var point={epoch:numeric(fields[0]),monotonic_ms:numeric(fields[1]),device:fields[3],metric:fields[4],value:numeric(fields[5]),unit:fields[6],quality:fields.slice(7).join(',').trim(),time_quality:fields[2]};retain(state,point)} // Filter exact recorded identities and retain the original fields without inventing measurements.
  return {push:function(text){pending+=text;var split=pending.split('\n');pending=split.pop();if(pending.length>512||(/[^\x00-\x7f]/.test(pending)&&encoder.encode(pending).length>512))throw Error('History row exceeds its supported length');split.forEach(consume)},finish:function(){if(pending)throw Error('History ends inside a record')},result:function(){if(reduction)return reduction.result();var rows=[];states.forEach(function(entry){entry.rows.forEach(function(point){rows.push(point)})});return rows}}; // Raw reads retain all observations; an explicit daily reducer retains only its real winning rows.
}
function consumeBrowserHistoryTail(bytes,sampler,decoder,signal,final){ // Process one ordered raw active-log tail without loading the whole log into memory.
  if(!(bytes instanceof Uint8Array)||bytes.length>65536||!sampler||typeof sampler.push!=='function'||!decoder)throw Error('History tail is invalid'); // Bound each transfer and require the request-owned decoder and sampler.
  if(signal&&signal.aborted)throw Error('History request cancelled'); // Refuse to publish data after this graph request is cancelled.
  var text=decoder.decode(bytes,{stream:!final}); // Carry split UTF-8 characters between chunks and reject incomplete input on the final chunk.
  if(signal&&signal.aborted)throw Error('History request cancelled');sampler.push(text);if(final)sampler.finish(); // Feed only this captured tail and reject an unfinished final record.
}
function decodeHistoryRows(rows){ // Accept both the compact dashboard format and the established object API.
  if(rows&&!Array.isArray(rows)&&rows.v===1&&Array.isArray(rows.devices)&&Array.isArray(rows.metrics)&&Array.isArray(rows.rows)){ // Decode an explicitly requested packed response without dropping point fields.
    if(rows.devices.length!==rows.metrics.length||rows.devices.some(function(v){return typeof v!=='string'})||rows.metrics.some(function(v){return typeof v!=='string'}))throw Error('Invalid History response'); // Reject malformed identity dictionaries.
    return rows.rows.map(function(row){if(!Array.isArray(row)||row.length!==6||!Number.isInteger(row[2])||row[2]<0||row[2]>=rows.devices.length)throw Error('Invalid History response');return {epoch:row[0],monotonic_ms:row[1],device:rows.devices[row[2]],metric:rows.metrics[row[2]],value:row[3],unit:row[4],quality:row[5]}}); // Restore the original point shape for graphs and exports.
  }
  if(!Array.isArray(rows))throw Error('Invalid History response'); // Refuse a malformed result before changing the chart.
  if(!rows.length)return rows; // Preserve a valid empty history without inventing points.
  if(!Array.isArray(rows[0])){if(rows.some(Array.isArray))throw Error('Invalid History response');return rows} // Keep existing object responses compatible.
  return rows.map(function(row){ // Expand each compact row without dropping recorded fields.
    if(!Array.isArray(row)||row.length!==7)throw Error('Invalid History response'); // Reject mixed or truncated rows.
    return {epoch:row[0],monotonic_ms:row[1],device:row[2],metric:row[3],value:row[4],unit:row[5],quality:row[6]}; // Restore the standard point shape for charts and exports.
  });
}
async function requestBrowserHistoryRows(params,signal,onPartial,reduction){ // Request selected prepared frames and process the captured History on this browser.
  if(typeof DecompressionStream!=='function'||typeof TextDecoder!=='function'||typeof TextEncoder!=='function'||typeof BigInt!=='function')return null; // Keep unsupported browsers on the established History path.
  var pairs;try{pairs=params.has('pairs')?JSON.parse(params.get('pairs')):(params.get('metric')||'').split(',').filter(Boolean).map(function(metric){return {device:params.get('device'),metric:metric}})}catch(error){return null} // Preserve the same exact device and metric selection.
  var sampler;try{sampler=createBrowserHistorySampler(pairs,Number(params.get('from'))||0,Number(params.get('to'))||0,params.get('density')==='device',reduction)}catch(error){return null} // Decline unsupported identities without changing the current graph.
  var controller=new AbortController(),id=null,finished=false,tailStarted=false,partialSent=false,creating=false,cancelRequested=false,decoder=new TextDecoder('utf-8',{fatal:true}); // Keep this request's session, cancellation and UTF-8 state private.
  var cancel=function(){cancelRequested=true;if(!creating)controller.abort()};if(signal){signal.addEventListener('abort',cancel,{once:true});if(signal.aborted)cancel()}var timeout=setTimeout(function(){controller.abort()},120000); // Capture the initial session ID before cancelling, but retain the hard transport timeout. // Match the existing bounded History lifetime and caller cancellation.
  try{for(;;){ // Continue until the captured suffix confirms complete coverage.
    if(cancelRequested||controller.signal.aborted)throw Error('History request cancelled'); // Stop before starting another request for an abandoned graph.
    var query=id===null?new URLSearchParams({pairs:JSON.stringify(pairs),from:params.get('from')||'0',to:params.get('to')||'0'}):new URLSearchParams({id:String(id)}); // Open the exact selection once and then continue its opaque session.
    query.set('bundle','1'); // Allow the last frames and captured rows to travel in a single response.
    creating=id===null;var response=await fetch('/api/v1/history-blocks?'+query.toString(),{cache:'no-store',signal:controller.signal});creating=false;if(!response.ok){if(id!==null)throw Error('The original readings were interrupted. Try again.');return null} // Fall back when any required source or session is unavailable.
    var receivedId=Number(response.headers.get('X-History-Id')),part=response.headers.get('X-History-Part'),done=response.headers.get('X-History-Complete'),checksumHeader=response.headers.get('X-History-Checksum'),checksum=Number(checksumHeader),declared=response.headers.get('Content-Length'); // Read the checked session and bounded response metadata.
    if(id===null&&Number.isInteger(receivedId)&&receivedId>0&&receivedId<=4294967295)id=receivedId; // Retain a valid initial session ID before validating other metadata so failure can release it.
    if(!Number.isInteger(receivedId)||receivedId<1||receivedId>4294967295||(id!==null&&id!==receivedId)||(part!=='frames'&&part!=='tail'&&part!=='bundle')||(done!=='0'&&done!=='1')||checksumHeader===null||!/^\d+$/.test(checksumHeader)||!Number.isInteger(checksum)||checksum<0||checksum>4294967295||(declared!==null&&(!/^\d+$/.test(declared)||Number(declared)>65536)))throw Error('History batch metadata is invalid'); // Reject changed sessions, invalid phases and oversized responses.
    id=receivedId;if(cancelRequested){controller.abort();throw Error('History request cancelled')}if(!response.body)throw Error('History batch is unavailable');var reader=response.body.getReader(),chunks=[],length=0; // Accumulate at most one small complete binary batch.
    try{for(;;){var next=await reader.read();if(controller.signal.aborted)throw Error('History request cancelled');if(next.done)break;if(!next.value||length+next.value.length>65536)throw Error('History batch exceeds its size');chunks.push(next.value);length+=next.value.length}}finally{reader.releaseLock()} // Bound every network chunk before copying it.
    if(declared!==null&&Number(declared)!==length)throw Error('History batch is incomplete');var bytes=new Uint8Array(length),offset=0,hash=2166136261;chunks.forEach(function(chunk){bytes.set(chunk,offset);offset+=chunk.length;for(var byte of chunk)hash=Math.imul(hash^byte,16777619)>>>0});if(hash!==(checksum>>>0))throw Error('History batch failed verification'); // Verify the complete response before processing its contents.
    var boundary=part==='bundle'?response.headers.get('X-History-Frame-Bytes'):null; // Read the envelope boundary only for a combined response.
    if(part==='bundle'&&(!boundary||!/^\d+$/.test(boundary)||Number(boundary)<1||Number(boundary)>length||done!=='1'))throw Error('History frame boundary is invalid'); // Reject incomplete or ambiguous combined responses.
    if(part!=='tail'){ // Process the requested compressed frames before any live rows.
      if(tailStarted||!length||(part==='frames'&&done==='1'))throw Error('History frame order is invalid'); // Preserve session ordering.
      await consumeBrowserHistoryBatch(part==='bundle'?bytes.subarray(0,Number(boundary)):bytes,pairs,sampler,controller.signal); // Decode only complete indexed frames.
      if(!partialSent&&done!=='1'&&typeof onPartial==='function'){partialSent=true;try{onPartial(sampler.result())}catch(ignored){}} // Paint early only when more data is pending.
    }
    if(part!=='frames'){tailStarted=true;consumeBrowserHistoryTail(part==='bundle'?bytes.subarray(Number(boundary)):bytes,sampler,decoder,controller.signal,done==='1')}
    if(done==='1'){finished=true;return sampler.result()} // Publish a complete graph only after the final captured row passes validation.
  }}finally{clearTimeout(timeout);if(signal)signal.removeEventListener('abort',cancel);if(id!==null&&!finished)void fetch('/api/v1/history-blocks?id='+encodeURIComponent(id)+'&release=1',{cache:'no-store'}).catch(function(){})} // Release abandoned sessions without delaying the next graph.
}
async function requestHistoryRows(params,signal,onPartial){ // Prefer sealed compressed frames, then one acknowledged raw scan.
  var capabilities=typeof state!=='undefined'&&state&&state.history_queries||{};
  if(capabilities.browser_index_ready){var prepared=await requestBrowserHistoryRows(params,signal,onPartial);if(prepared!==null)return prepared}
  if(capabilities.exact_pages)return requestExactHistoryPages(params,signal,onPartial);
  // Compatibility only: one unsaturated result is exact. Never recursively scan an older controller.
  var rows=await requestLegacyHistoryWindow(params,signal,onPartial),pairs=params.has('pairs')?JSON.parse(params.get('pairs')):(params.get('metric')||'').split(',').filter(Boolean).map(function(metric){return {device:params.get('device'),metric:metric}}),counts=new Map();
  rows.forEach(function(p){var key=JSON.stringify([p.device||params.get('device'),p.metric]);counts.set(key,(counts.get(key)||0)+1)});
  if(pairs.some(function(p){var n=params.get('density')==='device'?pairs.filter(function(x){return x.device===p.device}).length:pairs.length;return (counts.get(JSON.stringify([p.device,p.metric]))||0)>=Math.max(150,Math.floor(1200/Math.max(1,n)))}))throw Error('Full-resolution History requires the single-pass firmware update.');
  return rows;
}
function createPlotHistorySampler(pairs,from,to,mode){ // Decode the bounded display representation without confusing statistics with original samples.
 var rows=[],seen=new Set();
 return {push:function(text){if(text&&text.slice(-1)!=='\n')throw Error('Incomplete plot summary');text.split('\n').filter(Boolean).forEach(function(line){
  var f=line.split(','),n=f.slice(1,13).map(Number),i=n[0],epoch=n[1],first=n[2],last=n[3],start=n[4],interval=n[5],mean=n[6],minimum=n[7],maximum=n[8],latest=n[9],count=n[10],gap=n[11];
  if(f.length!==14||f[0]!=='P'||(!/^[A-Za-z0-9%/_-]{1,15}$/.test(f[13])&&!(f[13]===''&&pairs[i]&&pairs[i].metric==='power_factor'))||f.slice(1,13).some(function(v){return !v.trim()})||n.some(function(v){return !Number.isFinite(v)})||![i,epoch,first,last,start,interval,count,gap].every(Number.isSafeInteger)||i<0||i>=pairs.length||start<from||start>to||first<start||last>to||first>epoch||epoch>last||last>=start+interval||interval<1||count<1||(gap!==0&&gap!==1)||minimum>maximum||(mode!=='yield-plot'&&(mean<minimum-Math.max(1,Math.abs(minimum))*1e-8||mean>maximum+Math.max(1,Math.abs(maximum))*1e-8))||seen.has(i+'|'+start)||rows.length>=(mode==='plot-detail'?128*pairs.length:384))throw Error('Invalid plot summary'); // Refuse malformed geometry, identities and repeated bins.
  seen.add(i+'|'+start);rows.push({device:pairs[i].device,metric:pairs[i].metric,epoch:epoch,value:mean,unit:f[13],quality:'summary',time_quality:'synced',plotSummary:true,firstEpoch:first,lastEpoch:last,bucketStart:start,interval:interval,min:minimum,max:maximum,lastValue:latest,count:count,gap:!!gap,yieldIncrement:mode==='yield-plot'});
 })},finish:function(){},result:function(){var result=rows.slice();result._summary=true;return result}}; // A completed summary owns only its bounded statistics.
}
function displaySummaryOption(o){ // Keep older boards on their existing exact state reader.
 var states=typeof state!=='undefined'&&state&&state.history_queries&&state.history_queries.state_intervals===true; // The paired firmware preserves transitions and counter steps.
 return !!o&&o.metric!=='net_solar_wh'&&(states||(!o.heaterActivity&&!['bool','cycles','flags'].includes(o.unit))); // Never join a daily reset to yesterday's total.
} // Apply the same capability to equipment and comparison charts.
var displayHistoryCache=new Map(),displayHistoryCacheIdentity=''; // One browser-local owner for completed bounded plot results.
function historyDisplayIdentity(){return typeof state!=='undefined'&&state&&typeof state.history_cache_id==='string'?state.history_cache_id:''}
function displayHistoryKey(identity,from,to,mode,pair,unit){return JSON.stringify([identity,from,to,mode,pair.device,pair.metric,unit])}
function getDisplayHistory(key,now){var item=displayHistoryCache.get(key);if(!item)return null;if(now-item.at>=120000&&JSON.parse(key)[3]!=='plot'){displayHistoryCache.delete(key);return null}displayHistoryCache.delete(key);displayHistoryCache.set(key,item);return item.rows}
function putDisplayHistory(key,rows,now){ // Keep the browser cache bounded across the entire configured installation.
 displayHistoryCache.delete(key);displayHistoryCache.set(key,{at:now,rows:rows.slice()}); // Refresh recency for completed spans, including verified empty ones.
 var samples=0;for(var entry of displayHistoryCache.values())samples+=entry.rows.length; // Bound the retained measurements independently of trace count.
 while(displayHistoryCache.size>512||samples>65536){ // Evict least recently used groups when either budget is exhausted.
  var oldest=displayHistoryCache.keys().next().value;samples-=displayHistoryCache.get(oldest).rows.length;displayHistoryCache.delete(oldest); // Leave original zoom readings in their separate cache.
 } // Stop once both limits are met.
} // Never store raw archives here.
var displayHistoryStorage='solstice.chart.readings.v1'; // Keep only verified display data on this origin.
function restoreDisplayHistory(identity){ // Reopen completed readings when the controller and card still match.
 displayHistoryCache.clear();displayHistoryCacheIdentity=identity; // Never reuse measurements across storage generations.
 if(!identity)return; // Wait for the live snapshot before consulting the browser.
 try{ // Browser privacy mode may disable local storage.
  var text=localStorage.getItem(displayHistoryStorage);if(!text||text.length>1100000)return; // Bound synchronous parsing on a phone.
  var entries=JSON.parse(text);if(!Array.isArray(entries)||entries.length>512)return; // Bound the number of retained traces.
  entries.forEach(function(entry){ // Revalidate each trace through the production decoder before use.
   try{ // Isolate damage to one saved series.
    if(!Array.isArray(entry)||entry.length!==3||typeof entry[0]!=='string'||typeof entry[2]!=='string')return; // Require the stored envelope before decoding.
    var key=JSON.parse(entry[0]),id=key[0],start=key[1],end=key[2],mode=key[3],pair={device:key[4],metric:key[5]},unit=key[6]; // Rebind to the stored pair only.
    if(id!==identity||mode!=='plot'||!Number.isSafeInteger(start)||!Number.isSafeInteger(end)||start<1||start>=end||!Number.isSafeInteger(entry[1]))return; // Never import another card or a counter calculation.
    var parser=createPlotHistorySampler([pair],start,end,mode);parser.push(entry[2]);var rows=parser.result(); // Verify time bounds, units, coverage, extrema and uniqueness.
    if((rows.length||entry[2]==='')&&rows.every(function(p){return p.unit===unit}))putDisplayHistory(entry[0],rows,entry[1]); // An explicit empty record covers its verified interval. Reject malformed data.
   }catch(error){return} // Retain the other independently validated traces.
  }); // End local trace validation.
 }catch(error){displayHistoryCache.clear()} // Discard incomplete browser storage without losing live access.
} // End chart restoration.
function persistDisplayHistory(){ // Commit only fully finished display responses, never partial samples or commands.
 try{ // Local quota cannot block graph delivery.
  var output=[],used=0; // Keep at most one million characters of measured graph records.
  for(var entry of Array.from(displayHistoryCache.entries()).reverse()){ // Prefer the newest completed periods.
   var item=entry[1],rows=item.rows;if(rows.length>384||rows.some(function(p){return !p.plotSummary||p.yieldIncrement}))continue; // Exclude raw samples and counter deltas.
   var packed=rows.map(function(p){return ['P',0,p.epoch,p.firstEpoch,p.lastEpoch,p.bucketStart,p.interval,p.value,p.min,p.max,p.lastValue,p.count,p.gap?1:0,p.unit].join(',')+'\n'}).join(''); // Use the same checked format as the wire.
   used+=entry[0].length+packed.length+rows.length+40;if(used>1000000)break; // Limit the stored working set.
   output.push([entry[0],item.at,packed]); // Keep observation time and its exact query.
  } // End newest-first collection.
  localStorage.setItem(displayHistoryStorage,JSON.stringify(output.reverse())); // Replace the last complete set atomically.
 }catch(error){} // In-memory reuse remains available without persistent browser storage.
} // End browser persistence.
function reusePlotIntervals(identity,request,from,to,refine,rows){ // Plan one measurement at a time so changing the overlay never discards other work.
 var available=[],missing=[[from,to]]; // Use inclusive seconds throughout the cache and the wire protocol.
 for(var entry of displayHistoryCache){ // Consider all verified windows, even nonadjacent dates.
  var spec=JSON.parse(entry[0]),a=spec[1],b=spec[2]; // An interval belongs to a specific controller, measurement and unit.
  if(spec[0]!==identity||spec[3]!=='plot'||spec[4]!==request.pair.device||spec[5]!==request.pair.metric||spec[6]!==request.unit||a>to||b<from)continue; // Never mix counters and averages.
  if(refine&&b-a>to-from)continue; // A coarse overview cannot satisfy an explicit request for finer resolution.
  available.push({a:a,b:b,rows:entry[1].rows}); // Reuse the original objects without resampling.
 } // A verified empty response also covers its dates.
 available.sort(function(x,y){return (x.b-x.a)-(y.b-y.a)}); // Prefer the narrowest source when two windows overlap.
 for(var part of available){ // Subtract each retained interval once.
  if(!missing.length)break; // The requested dates are complete.
  var next=[]; // Preserve only uncovered intervals for the next candidate.
  for(var gap of missing){ // A previous zoom may already cover the centre of this request.
   var lo=Math.max(part.a,gap[0]),hi=Math.min(part.b,gap[1]); // Intersect the original bounds with the remaining work.
   if(hi<lo){next.push(gap);continue} // This saved window covers another gap.
   for(var k=part.rows.length-1;k>=0;k--){ // A summary crossing the right edge does not report the earlier closing value.
    var edge=part.rows[k];if(edge.firstEpoch<=hi&&edge.lastEpoch>hi)hi=edge.firstEpoch-1; // Read only the unresolved tail instead of dropping it.
   } // No out-of-range value may influence an earlier selection.
   if(hi<lo){next.push(gap);continue} // The entire gap needs detail.
   for(var p of part.rows){ // Keep every covered sample and its measured range.
    if(p.lastEpoch<lo||p.lastEpoch>hi)continue; // Exclude summary values outside the selection.
    if(p.firstEpoch>=lo)rows.push(p); // Whole intervals are unchanged.
    else rows.push(Object.assign({},p,{firstEpoch:p.lastEpoch,epoch:p.lastEpoch,bucketStart:p.lastEpoch,min:p.lastValue,max:p.lastValue,value:p.lastValue,count:1,interval:1,gap:false})); // Only the last measurement is known inside a cut left boundary.
   } // A gap in recorded data remains empty.
   if(gap[0]<lo)next.push([gap[0],lo-1]); // Missing earlier dates.
   if(gap[1]>hi)next.push([hi+1,gap[1]]); // Newly logged or partially covered dates.
  } // Keep installed range semantics on every graph.
  missing=next; // The next saved interval sees only work still needed.
 } // Never manufacture a sample for a verified empty period.
 return missing; // Callers group measurements with identical date gaps.
} // End browser range planning.
var pendingDashboardPlot=null; // At most one background graph may own a controller job.
function stopDashboardPlot(keepRolling){ // Only cancel speculative work here. A visible chart owns its cancellation.
 if(!keepRolling&&typeof stopRollingRead==='function')stopRollingRead(); // Stop the background hourly reader on a command, hidden tab or remount.
 var active=pendingDashboardPlot; // Capture the owner before abort listeners run.
 if(active&&!active.visible){pendingDashboardPlot=null;active.controller.abort()} // Release the matching History job.
} // End speculative cancellation.
async function followDashboardPlot(active,signal,onPartial){ // Hand off the same request without a second controller scan.
 active.visible=true;active.paint=onPartial; // Future provisional frames belong to the foreground chart.
 var cancel=function(){active.controller.abort()}; // Use the normal chart cancellation path on navigation.
 if(signal)signal.addEventListener('abort',cancel,{once:true}); // Propagate a superseded period.
 try{ // Retain the completed result even if the user arrived during its last frame.
  if(active.partial&&typeof onPartial==='function')onPartial(active.partial); // Draw any verified portion immediately.
  return await active.result; // Only the original reader commits completed series.
 }finally{ // Avoid retaining a closed chart or signal.
  if(signal)signal.removeEventListener('abort',cancel); // Release the forwarding listener.
  active.paint=null; // Detach the chart.
 } // End handoff.
} // End the single-reader contract.
function dashboardPlotGroups(limit){ // Build the queue from the same measurement definitions used by the visible charts.
 var seen=new Set(),groups=[]; // A measurement shared by several charts must only enter the queue once.
 function append(section,options){ // Keep each panel family together so the visible page can join an active read.
  var unique=options.filter(function(o){ // Deduplicate by source unit before any display conversions.
   if(!displaySummaryOption(o))return false; // Never start unbounded raw or computed exports in the background.
   var id=JSON.stringify([o.device,o.metric,o.sourceUnit||o.unit]);if(seen.has(id))return false; // Skip repeats across Trends and equipment.
   seen.add(id);return true; // Preserve the original panel order for identical foreground requests.
  }); // Only installed, supported traces remain.
  for(var i=0;i<unique.length;i+=limit)groups.push({section:section,options:unique.slice(i,i+limit)}); // Obey the controller's negotiated pair limit.
 } // Each group goes to a single reader.
 var sections=historySections().map(function(item){return item[0]}).filter(isEquipmentHistorySection); // Include every configured equipment view.
 sections.sort(function(a,b){return Number(b==='battery')-Number(a==='battery')}); // Start the slow Battery chart before less common views.
 sections.forEach(function(section){append(section,equipmentDefinitions(section,true).flatMap(function(panel){return panel.options}))}); // A selected charger must not hide the others from preparation.
 append('trends',trendOptions());return groups; // Fill any remaining measurements offered only by Trends.
} // Raw zoom and downloads stay on demand.
async function prepareDashboardPlots(eligible){ // Progress from the latest readings to the advertised archive depth.
 var identity=historyDisplayIdentity(),cap=state&&state.history_queries; // Capture storage identity for the complete run.
 if(!identity||!cap||!cap.exact_pages||!cap.plot_summary||!cap.state_intervals)return true; // Skip incompatible servers without starting a raw query.
 var groups=dashboardPlotGroups(Number(cap.full_resolution_pairs)===16?16:9),queue=[]; // Match the foreground batch limit.
 var calendarNeeded=cap.battery_week&&batteryLevelOption()&&cap.history_blocks!==1; // Older controllers share the exact reader with chart jobs.
 if(cap.history_blocks===1){ // Block sources already contain every period for a measurement at the selected resolution.
  for(const group of groups)queue.push(['all',group.options]); // Prepare all daily points first so even the longest time bar is usable.
  for(const group of groups)queue.push(['90d',group.options]); // The same hourly blocks cover a month, week and rolling day.
 }else{ // Legacy plot servers return a period-specific result.
 var periods=cap.plot_days===365?['7d','30d','90d','365d']:['7d','30d']; // A verified week also serves the rolling day.
 for(var period of periods)for(var group of groups){ // Prepare a usable first view before extending the same measurements.
  if(group.section==='battery'&&period==='30d')continue; // Its month follows the week immediately below.
  queue.push([period,group.options]); // Prepare the visible week first.
  if(group.section==='battery'&&period==='7d')queue.push(['30d',group.options]); // Start the slow remaining days without waiting for other equipment.
 } // The interval reader subtracts previously verified coverage from each job.
 } // Keep the existing progressive order only on period-specific servers.
 for(var job of queue){ // One speculative read at a time across all tabs.
  if(calendarNeeded&&job[1]!==queue[0][1]&&cap.history_blocks!==1){ // Let the slow first equipment month start before filling older daily endpoints.
   if(!await prepareBatteryCalendar(identity,eligible))return false;calendarNeeded=false; // Never run both readers at once.
  } // Continue with the remaining equipment after closed dates are ready.
  if(!eligible()||pendingDashboardPlot||stateLoadError||identity!==historyDisplayIdentity())return false; // Yield to a visible request, edit, command or media change.
  var range=historyDisplayWindow(job[0],'',false)||[0,0],options=job[1],device=options[0].device; // Share the foreground time anchors.
  var params=new URLSearchParams(); // Match the visible query shape for active-request adoption.
  if(options.every(function(o){return o.device===device})){params.set('device',device);params.set('metric',options.map(function(o){return o.metric}).join(','))} // Single-device charts use a metric list.
  else{params.set('pairs',JSON.stringify(options.map(function(o){return {device:o.device,metric:o.metric}})));params.set('density','device')} // Multi-device charts retain their identities.
  params.set('from',range[0]);params.set('to',range[1]); // Request only the uncovered portion of this range.
  var active={identity:identity,key:params.toString(),options:options,range:range,controller:new AbortController(),visible:false,partial:null,paint:null}; // Allow a foreground chart to take ownership.
  pendingDashboardPlot=active; // Expose the active request before starting it.
  try{ // A failed equipment read cannot prevent preparation of other equipment.
   active.result=requestDisplayHistoryRows(params,active.controller.signal,function(rows){ // Use the exact same cache and verified decoder as visible charts.
    active.partial=rows;if(typeof active.paint==='function')active.paint(rows); // Forward previews only to an interested chart.
   },options); // Keep the source units intact.
   await active.result; // Never contend for the controller's reader with another speculative job.
  }catch(error){if(cap.history_blocks===1||active.controller.signal.aborted||!eligible())return false} // Resume at the next quiet opportunity after interruption.
  finally{if(pendingDashboardPlot===active)pendingDashboardPlot=null} // Release only this job.
 } // Completed intervals survive navigation.
 return calendarNeeded?prepareBatteryCalendar(identity,eligible):true; // Also cover installations with just the Battery group.
} // All configured views use one set of verified intervals.
function runGraphTask(input){ // Self-contained so the same decoder runs in a dedicated Worker and in constrained browsers.
 const {operation,options,sources,step,from,to,width}=input; // Match a response to the requested device order and interval.
 if(operation==='decode'){ // Validate each binary page before keeping any member.
  const bytes=new Uint8Array(input.buffer),view=new DataView(input.buffer);let hash=2166136261,at=0; // Read fields without depending on CPU alignment.
  if(bytes.length>65536||!Number.isInteger(input.count)||input.count<1||input.count>sources.length)throw Error('Incomplete History page'); // Bound the binary response.
  for(const b of bytes)hash=Math.imul(hash^b,16777619)>>>0;if(hash!==input.checksum)throw Error('History checksum mismatch'); // Check the entire transfer before decoding.
  const result=Array.from({length:input.count},()=>options.map(()=>[])),seen=new Set(); // Missing devices have verified empty coverage.
  while(at<bytes.length){ // Each measurement starts with a source ordinal and its unit.
   const segment=bytes[at],pair=bytes[at+1],count=view.getUint16(at+2,true),tag=segment+':'+pair; // Ordinals refer to this request only.
   if(segment>=input.count||pair>=options.length||seen.has(tag)||at+20+count*40>bytes.length)throw Error('Invalid History directory'); // No partial rows or duplicate series.
   seen.add(tag);const o=options[pair],source=sources[segment],unit=String.fromCharCode(...bytes.slice(at+4,at+20)).split('\0')[0];at+=20; // Unit strings are NUL padded.
   if(count&&unit!==(o.sourceUnit||o.unit))throw Error('History units changed'); // Prevent mixed units from entering shared storage.
   for(let i=0;i<count;i++,at+=40){ // Decode fixed-width little-endian values.
    const sum=view.getFloat64(at,true),firstValue=view.getFloat32(at+8,true),min=view.getFloat32(at+12,true),max=view.getFloat32(at+16,true),lastValue=view.getFloat32(at+20,true); // Keep the original sum to combine unequal periods.
    const firstEpoch=view.getUint32(at+24,true),lastEpoch=view.getUint32(at+28,true),samples=view.getUint32(at+32,true),flags=view.getUint32(at+36,true); // Use actual timestamps instead of assumed cadence.
    if(!samples||firstEpoch<source[1]||lastEpoch>source[2]||lastEpoch<firstEpoch||![sum,firstValue,min,max,lastValue].every(Number.isFinite)||min>max||firstValue<min||firstValue>max||lastValue<min||lastValue>max||flags>5)throw Error('Invalid measurements'); // Refuse corrupted display data.
    result[segment][pair].push({sum,firstValue,min,max,lastValue,firstEpoch,lastEpoch,count:samples,flags}); // Persist the source block independently of chart scale.
   } // End checked records.
  } // All byte offsets are consumed exactly once.
  return result; // Cached records remain independent of the panel they were read for.
 } // End decoder.
 const output=[]; // Each display pass uses the best verified level for one set of traces.
 for(let i=0;i<options.length;i++){ // Aggregate in source order even if storage wrapped around midnight.
  const o=options[i],unit=o.sourceUnit||o.unit,rows=input.series[i].slice().sort((a,b)=>a.firstEpoch-b.firstEpoch);let current=null; // Do not reorder the persistent source.
  for(const p of rows){ // Discard out-of-view values, retaining only known endpoints on a clipped boundary.
   if(p.lastEpoch<from||p.firstEpoch>to)continue; // Entire interval lies outside the selected dates.
   let a=p.firstEpoch,b=p.lastEpoch,min=p.min,max=p.max,sum=p.sum,count=p.count,first=p.firstValue,last=p.lastValue; // Read immutable values into local accumulators.
   if(a<from&&b>to)continue; // No recorded endpoint can establish a point in this window.
   if(a<from){a=b;sum=min=max=first=last;count=1}else if(b>to){b=a;sum=min=max=last=first;count=1} // Never invent a measurement on either boundary.
   const discrete=!!(p.flags&6),offset=width>=86400?21600:0,start=discrete?a:Math.max(from,Math.floor((a-offset)/width)*width+offset); // Keep true state steps and reporting-day boundaries.
   if(!current||discrete||current.bucketStart!==start||p.flags&1||a-current.lastEpoch>step+60){ // Preserve missing data and transitions.
    current={device:o.device,metric:o.metric,unit,quality:'summary',time_quality:'synced',plotSummary:true,firstEpoch:a,firstValue:first,bucketStart:start,interval:width,min,max,count:0,sum:0,gap:!!(p.flags&1)};output.push(current); // One source point never becomes an invented interval.
   } // End bucket creation.
   if(current.lastEpoch==null||b>=current.lastEpoch){current.lastEpoch=b;current.lastValue=last} // A short clock overlap must not replace a later measured endpoint.
   current.min=Math.min(current.min,min);current.max=Math.max(current.max,max);current.count+=count;current.sum+=sum; // Retain all measured extrema and sample weights.
   current.value=discrete?last:current.sum/current.count;current.epoch=discrete?a:Math.floor((current.firstEpoch+current.lastEpoch)/2); // Actual endpoints remain available for inspection.
  } // End source interval.
 } // End measurement reduction.
 return output.sort((a,b)=>a.epoch-b.epoch); // Draw chronologically on the main thread.
} // End pure worker routine.
var graphWorker=null,graphWorkerSequence=0,graphWorkerJobs=new Map(); // A single browser worker serves every panel.
function graphTask(input){ // Keep decoding and zoom-dependent aggregation off the UI thread.
 if(graphWorker===null){ // Initialize lazily on the first prepared graph.
  try{ // An older browser may forbid Blob workers.
   const script='const run='+runGraphTask.toString()+';self.onmessage=e=>{const {id,input}=e.data;try{self.postMessage({id,value:run(input)})}catch(err){self.postMessage({id,error:err.message})}}'; // Only trusted local code enters the worker.
   const url=URL.createObjectURL(new Blob([script],{type:'text/javascript'}));try{graphWorker=new Worker(url)}finally{URL.revokeObjectURL(url)} // Release the bootstrap URL after launch.
   graphWorker.onmessage=e=>{const job=graphWorkerJobs.get(e.data.id);if(!job)return;graphWorkerJobs.delete(e.data.id);if(e.data.error)job.reject(Error(e.data.error));else job.resolve(e.data.value)}; // Route results by job, never by current tab.
   graphWorker.onerror=()=>{graphWorker.terminate();graphWorker=false;for(const task of graphWorkerJobs.values())task.reject(Error('History worker unavailable'));graphWorkerJobs.clear()}; // No stranded promises after a worker failure.
  }catch(error){graphWorker=false} // Use the identical bounded decoder if workers are unavailable.
 } // End initialization.
 if(!graphWorker)return Promise.resolve().then(()=>runGraphTask(input)); // Keep functionality when storage or parallelism is restricted.
 return new Promise((resolve,reject)=>{const id=++graphWorkerSequence;graphWorkerJobs.set(id,{resolve,reject});try{graphWorker.postMessage({id,input},input.buffer?[input.buffer]:[])}catch(error){graphWorkerJobs.delete(id);reject(error)}}); // Transfer binary buffers without copying the page.
} // End worker dispatch.
var graphStore=null,graphMemory=new Map(),graphCatalog=null,graphCatalogRead=null,graphFetch=null; // Share data across all six main tabs.
var graphTiming={interim:0,requests:0,bytes:0,reused:0,diskHits:0,first:0,complete:0,readMs:0,workerMs:0}; // Retain bounded timings for diagnostics only.
function graphDatabase(){ // The database stores derived measurements only.
 if(!graphStore)graphStore=new Promise(resolve=>{ // Open once and degrade gracefully when the device denies storage.
  try{const r=indexedDB.open('SolsticeHistory',1);r.onupgradeneeded=()=>r.result.createObjectStore('blocks');r.onerror=r.onblocked=()=>resolve(null);r.onsuccess=()=>{r.result.onversionchange=()=>{r.result.close();graphStore=null};resolve(r.result)}}catch(error){resolve(null)} // No private settings or commands in this store.
 });return graphStore; // Use a shared open request.
} // End storage setup.
var graphMemoryIdentity=''; // Only the growing file must be retired on every recording change.
function alignGraphMemory(identity){ // Keep immutable blocks keyed by the checksum in the current catalog.
 if(graphMemoryIdentity===identity)return; // The usual read has no scan.
 for(const key of graphMemory.keys())if(key.startsWith('1:0:'))graphMemory.delete(key); // The active sequence may restart on a different card.
 graphMemoryIdentity=identity; // Later requests on this boot can share the live block again.
} // IndexedDB also checks live ownership on read.
function rememberGraphBlock(key,rows){ // Keep recent decoded results in memory with a bounded working set.
 graphMemory.delete(key);graphMemory.set(key,rows);while(graphMemory.size>720)graphMemory.delete(graphMemory.keys().next().value); // Older blocks remain available in IndexedDB.
} // End memory caching.
function graphStoreBlocks(db,keys,values,interim,retained){ // Restore or commit one batch in one asynchronous transaction.
 if(!db||!keys.length)return Promise.resolve(); // Memory-only browsers can still use all graphs.
 return new Promise(resolve=>{ // Treat database failures as lost acceleration only.
  try{const tx=db.transaction('blocks',values?'readwrite':'readonly'),store=tx.objectStore('blocks');tx.oncomplete=tx.onabort=tx.onerror=()=>resolve(); // Commit all verified measurements together.
   const identity=historyDisplayIdentity(); // Scope provisional points to one mounted card and boot.
   keys.forEach((key,i)=>{ // Only the open segment changes as new measurements are recorded.
    const slot=key.replace(/^1:0:\d+:\d+:\d+:/,'1:live:'); // Keep a single disk entry for each active metric and resolution.
    if(values){store.put({key,rows:values[i],identity},slot);return} // Commit validated bytes with the session that supplied them.
    const get=store.get(slot);get.onsuccess=()=>{ // Read archived and recent data in a single transaction.
     const saved=get.result;if(!saved||!Array.isArray(saved.rows)||historyDisplayIdentity()!==identity)return; // Ignore missing or obsolete values.
     if(identity&&saved.key===key){ // Exact keys include segment, range, checksum, resolution and series identity.
      const closed=saved.identity!==identity&&graphCatalog&&graphCatalog.identity===identity&&graphCatalog.closedKeys; // A new boot must supply its own catalog first.
      if(saved.identity===identity||closed&&closed.has(key.split(':',5).join(':'))){ // Never admit an active file from another recording.
       rememberGraphBlock(key,saved.rows);if(retained)retained.set(key,saved.rows);++graphTiming.diskHits;return; // Serve verified local data without touching the controller again.
      } // A changed checksum misses even when the date range happens to match.
     } // Partial live previews below still require the same recording. // Reuse an exact block only from the same controller recording and card identity.
     if(interim&&identity&&saved.identity===identity&&olderGraphBlock(saved.key,key))interim.set(key,saved.rows); // An earlier view cannot claim the new end time.
    }; // Keep pending data out of the verified cache.
   }); // Each measurement has an independent key.
  }catch(error){resolve()} // A quota or privacy restriction must never block the active chart.
 }); // End database transaction.
} // End browser persistence.
function preparedHistoryEnabled(){return !!(state&&state.history_queries&&state.history_queries.history_blocks===1)} // Negotiate with earlier firmware without starting speculative raw scans.
var graphImportRevision='',graphImportCheck=0; // Detect newly available archive coverage without scanning individual dates.
function watchGraphImports(){ // One directory refresh per interval while initial archive preparation is in progress.
 if(!graphCatalog||graphCatalog.complete&&graphImportRevision===graphDirectoryRevision(graphCatalog)||graphCatalogRead||Date.now()<graphImportCheck)return; // No polling once all dates are prepared.
 if(!dashboardWarmAvailable()||document.hidden)return; // Never interfere with a selection or control.
 graphImportCheck=Date.now()+20000; // Source publication takes much longer than a live refresh.
 void preparedManifest(false).then(data=>{ // An existing warm read may already have the directory.
  if(!data||!dashboardWarmAvailable())return; // Retry when the page is free.
  const revision=graphDirectoryRevision(data);if(graphImportRevision===revision)return; // New minutes alone do not invalidate the week.
  graphImportRevision=revision;dashboardWarmComplete=false; // Only request missing archive segments.
  let changed=false;for(const rows of Object.values(equipmentData)){if(rows&&rows._earliest){rows._range='';rows._bounds=null;changed=true}} // Leave fully covered selections untouched.
  if(Object.values(trendData).some(rows=>rows&&rows._earliest)){completedTrendKey='';for(const rows of Object.values(trendData))if(rows&&rows._earliest)rows._bounds=null;changed=true} // Re-evaluate only partial Trends.
  if(changed&&page==='history'){if(isEquipmentHistorySection(historyTab))void loadEquipmentHistory();else if(historyTab==='trends')void loadTrendData()} // Extend the visible plot without resetting its range.
  scheduleDashboardWarm(); // Continue the rest of the installation in the background.
 }).catch(()=>{}); // Keep all previously verified coverage on a busy card.
} // End initial import watcher.
function graphDirectoryRevision(data){return String(data.complete)+'|'+data.sources.filter(s=>s[0]).map(s=>s.join(':')).join(',')} // Include changed coverage without refreshing for each incoming live sample.
function graphOldestReading(sources){return sources.reduce((first,source)=>Math.min(first,source[1]),sources[0][1])} // The archive with the earliest end can start inside another after a clock correction.
async function preparedManifest(force){ // Confirm the current card revisions before restoring graph data.
 const identity=historyDisplayIdentity(); // Every page belongs to this same controller recording.
 if(!force&&graphCatalog&&graphCatalog.identity===identity&&Date.now()-graphCatalog.at<(graphCatalog.complete?30000:3000))return graphCatalog; // Share one completed directory across rapid navigation.
 if(graphCatalogRead&&graphCatalogRead.identity===identity)return graphCatalogRead.task; // Join the same pending metadata read.
 const entry={identity};graphCatalogRead=entry; // Only this owner may release its pending task.
 entry.task=(async()=>{ // Collect bounded pages before certifying full directory coverage.
  const sources=[],seen=new Set();let cursor=0,revision=null,complete=true; // Source IDs are opaque exact integers, including packed windows.
  for(;;){ // Older firmware returns a single v1 page without the new optional fields.
   const params=new URLSearchParams({catalog:'1',paged:'1'});if(cursor){params.set('cursor',String(cursor));params.set('revision',String(revision))} // Bind later pages to the first immutable directory.
   const response=await fetchWithTimeout('/api/v1/history-blocks?'+params,{cache:'no-store'},6000);if(response.status===503)return null; // The normal reader retries storage contention.
   if(!response.ok)throw Object.assign(Error('History directory unavailable'),{status:response.status});const data=await response.json(); // A changed directory returns409 for the existing bounded retry.
   if(data.version!==1||identity!==historyDisplayIdentity()||typeof data.complete!=='boolean'||!Array.isArray(data.sources)||data.sources.length>257||data.sources.some(s=>s.length!==4||!s.every(Number.isSafeInteger)||s[0]<0||s[1]<1||s[2]<s[1]||s[2]>4294967295||s[3]<0||s[3]>4294967295))throw Error('History changed'); // Validate each small page before adopting any descriptor.
   const tagged=data.revision!==undefined;if(tagged&&(!Number.isInteger(data.revision)||data.revision<1||data.revision>4294967295))throw Error('History changed'); // Zero is reserved for an unbound initial request.
   if(cursor&&(!tagged||data.revision!==revision))throw Object.assign(Error('History changed'),{status:409}); // Never combine two immutable directory revisions.
   if(!cursor)revision=tagged?data.revision:null;complete=complete&&data.complete; // A partially prepared archive set stays partial for this read.
   for(const source of data.sources){if(seen.has(source[0]))throw Error('History changed');seen.add(source[0]);sources.push(source)} // A duplicated page cannot overwrite cached coverage.
   if(sources.length>16385)throw Error('History directory is too large'); // Match the controller's bounded external catalog plus its live prefix.
   const next=data.next_cursor;if(next===null||next===undefined)break; // Preserve the unpaged v1 protocol.
   if(!tagged||!Number.isInteger(next)||next<=cursor||next>16384||!data.sources.length)throw Error('History changed');cursor=next; // Every requested page must make bounded forward progress.
  } // End immutable directory collection.
  const closedKeys=new Set(sources.filter(s=>s[0]>0&&s[3]!==0).map(s=>'1:'+s.join(':'))); // Index the verified closed-source keys once per manifest.
  const data={version:1,complete,sources,revision,identity,closedKeys,at:Date.now()};sources.sort((a,b)=>b[2]-a[2]);graphCatalog=data; // Present newest actual source observations first.
  if(!graphImportRevision)graphImportRevision=graphDirectoryRevision(data);return data; // Keep exact source hashes independent of catalog paging.
 })();try{return await entry.task}finally{if(graphCatalogRead===entry)graphCatalogRead=null} // A failed or obsolete read cannot strand the pending owner.
} // End backward-compatible manifest paging.
function olderGraphBlock(older,newer){ // An old live record is useful only if the same recording advanced.
 const pattern=/^1:0:(\d+):(\d+):\d+:(.+)$/; // Compare timestamps and the complete unit-qualified selection.
 const a=pattern.exec(older),b=pattern.exec(newer); // Sealed archives never take the provisional path.
 return !!(a&&b&&a[1]===b[1]&&a[3]===b[3]&&Number(a[2])<Number(b[2])); // Reject rollover, truncation and changed content at the same timestamp.
} // The exact updated block always replaces this preview.
function graphBlockKey(source,step,o){if(o.metric==='heater_power'||['bool','cycles','flags'].includes(o.sourceUnit||o.unit))step=3600;return '1:'+source.join(':')+':'+step+':'+JSON.stringify([o.device,o.metric,o.sourceUnit||o.unit])} // Include checked content, units and resolution across controller restarts.
function graphRank(o){ // Promote visible equipment and then the nearest panel in the direction of travel.
 if(typeof equipmentPanels==='undefined'||page!=='history')return 0; // Preserve the normal order before the first visit.
 const panel=equipmentPanels.find(p=>p.options.some(item=>item.id===o.id)),canvas=panel&&q('#chart-'+panel.id); // Locate the actual chart, not a saved tab position.
 if(!canvas||!canvas.getBoundingClientRect)return 0; // Trends has one shared chart.
 const r=canvas.getBoundingClientRect(),h=window.innerHeight;return r.bottom<0?-r.bottom+h:r.top>h?r.top-h+1:0; // Visible charts remain first.
} // End viewport ordering.
async function graphPage(sources,options,step){ // Read only a contiguous group with exactly the same missing measurements.
 const requestIdentity=historyDisplayIdentity(); // Bind this transfer to the recording that selected its source catalog.
 const query=new URLSearchParams({step,segments:sources.map(s=>s[0]+':'+s[3]).join(','),pairs:JSON.stringify(options.map(o=>({device:o.device,metric:o.metric})))}); // The server validates each revision under its storage lock.
 const start=performance.now();++graphTiming.requests; // Separate queueing from physical requests.
 const r=await fetchWithTimeout('/api/v1/history-blocks?'+query,{cache:'no-store'},12000,true); // A completed response remains useful after a tab change.
 if(!r.ok)throw Object.assign(Error('History page unavailable'),{status:r.status}); // Handle a newly committed minute outside this shared fetch.
 const count=Number(r.headers.get('X-History-Sources')),checksum=Number(r.headers.get('X-History-Checksum')),buffer=await r.arrayBuffer(); // Require complete verified segments.
 if(!r.headers.has('X-History-Checksum'))throw Error('Missing History checksum'); // Do not cache an unverified proxy response.
 const received=performance.now();graphTiming.readMs+=received-start;graphTiming.bytes+=buffer.byteLength; // Record time through the last byte.
 const rows=await graphTask({operation:'decode',options,sources,count,checksum,buffer});graphTiming.workerMs+=performance.now()-received; // Transfer parsing away from touch and redraw.
 if(requestIdentity!==historyDisplayIdentity())throw Object.assign(Error('History recording changed'),{status:409}); // Never publish an interrupted response into the replacement recording cache.
 const keys=[],values=[]; // Commit a complete page as one transaction.
 rows.forEach((group,i)=>group.forEach((data,j)=>{const key=graphBlockKey(sources[i],step,options[j]);keys.push(key);values.push(data);rememberGraphBlock(key,data)})); // Publish only after validation.
 void graphDatabase().then(db=>{if(requestIdentity===historyDisplayIdentity())return graphStoreBlocks(db,keys,values)}); // A slow database open cannot relabel an old response with a new boot. // Disk writes never delay drawing.
} // End page transfer.
async function graphSeries(sources,options,step,allowed,preview){ // Share verified measurements across overlapping requests, periods and tabs.
 alignGraphMemory(historyDisplayIdentity()); // Never serve live data carried over from a previous recording.
 const keys=sources.map(s=>options.map(o=>graphBlockKey(s,step,o))),series=options.map(()=>[]); // Keep the selected working data independent of any future eviction.
 for(let start=0;start<sources.length;start+=24){ // Match the maximum directory page.
  const end=Math.min(start+24,sources.length),wanted=keys.slice(start,end).flat(); // The working set fits inside the memory limit.
  const absent=wanted.filter(k=>!graphMemory.has(k));graphTiming.reused+=wanted.length-absent.length; // Account for memory and persistent hits separately.
  const interim=preview&&start===0?new Map():null; // Preview only the first group while its new minutes arrive.
  if(absent.length)await graphStoreBlocks(await graphDatabase(),absent,null,interim); // Read the missing blocks in one disk operation.
  if(interim&&interim.size&&allowed()){ // Show recorded data before waiting for the changing file over the network.
   const cached=options.map((o,j)=>keys.slice(start,end).flatMap(group=>graphMemory.get(group[j])||interim.get(group[j])||[])); // Preserve equipment and metric order.
   ++graphTiming.interim;await preview(cached); // Do not mark this projection complete.
  } // Read only uncached keys.
  for(let i=start;i<end;){ // Completed pages may include fewer segments than requested.
   if(!allowed())throw Error('History request cancelled'); // Keep controls and foreground readings ahead of background requests.
   const missing=options.filter((o,j)=>!graphMemory.has(keys[i][j])); // Presence includes recorded empty intervals.
   if(!missing.length){keys[i].forEach((k,j)=>series[j].push(...graphMemory.get(k)));++i;continue} // Consume each segment once.
   if(graphFetch){await graphFetch.catch(()=>{});continue} // Recheck coverage when an overlapping request completes.
   let limit=i+1;while(limit<end&&keys[limit].every((k,j)=>graphMemory.has(k)===graphMemory.has(keys[i][j])))++limit; // Coalesce compatible gaps only.
   let batch=missing; // Split only a rejected oversized page and remember every accepted measurement.
   for(;;){ // A single measurement is bounded by the firmware page size.
    graphFetch=graphPage(sources.slice(i,limit),batch,step); // Share a single transfer between foreground and preparation.
    try{await graphFetch;break}catch(error){ // Leave other transport failures to the current request.
     if(error.status!==413||batch.length===1||!allowed())throw error; // Never repeat the same oversized selection.
     batch=batch.slice(0,Math.ceil(batch.length/2)); // Retry a smaller set within this source.
    }finally{graphFetch=null} // Let the next read take ownership.
   } // Keep one bounded transfer on the controller.
  } // End source selection.
 } // End persistent lookup.
 return series; // Immutable arrays are reused between detail levels.
} // End measurement selection.
function rememberPreparedGraphTiming(sample){ // Keep only bounded local timing metadata for the existing Health page.
 graphTiming.last=Object.assign({},sample);try{sessionStorage.setItem('SolsticeHistoryReadTiming',JSON.stringify(sample))}catch(error){} // Browser storage restrictions never block the chart.
} // End browser timing retention.
async function paintSavedBlocks(catalog,options,from,to,allowed,onPartial){ // Draw verified browser data before waiting for the network or finer detail.
 const end=to||catalog.sources[0][2],start=from||graphOldestReading(catalog.sources),span=end-start; // Keep the requested axis unchanged.
 const levels=from&&span<=7*86400?[3600,86400]:[86400],plain=options.map(o=>({device:o.device,metric:o.metric,unit:o.unit,sourceUnit:o.sourceUnit})); // Prefer complete hourly coverage, then a measured daily overview.
 alignGraphMemory(historyDisplayIdentity()); // The initial paint follows the same recording rule as final refinement.
 const sources=catalog.sources.filter(s=>s[2]>=start&&s[1]<=end),retained=new Map(); // Keep local references independently of the global memory limit.
 const wanted=Array.from(new Set(levels.flatMap(step=>plain.flatMap(o=>sources.map(s=>graphBlockKey(s,step,o)))))); // State series share one canonical key across both tiers.
 for(const key of wanted)if(graphMemory.has(key))retained.set(key,graphMemory.get(key)); // Reuse in-memory bytes without another database read.
 const absent=wanted.filter(key=>!retained.has(key)); // Restore only blocks not already present.
 if(absent.length)await graphStoreBlocks(await graphDatabase(),absent,null,retained,retained); // One local transaction restores exact hits and compatible older live previews.
 if(!allowed())return false; // A command, navigation or replaced recording takes priority.
 const groups=new Map(); // Reduce each chosen tier without labelling daily data as hourly.
 for(const o of plain){ // Select coverage independently for every graph measurement.
  const tiers=levels.map(step=>({step,covered:sources.filter(s=>retained.has(graphBlockKey(s,step,o))).length,series:sources.flatMap(s=>retained.get(graphBlockKey(s,step,o))||[])})); // Verified empty blocks still establish coverage.
  const selected=tiers.find(t=>t.covered===sources.length)||tiers.filter(t=>t.series.length).sort((a,b)=>b.covered-a.covered)[0]; // Favor full-range coverage over a finer fragment.
  if(!selected||!selected.series.length)continue; // Never invent values for a genuinely empty or unavailable measurement.
  if(!groups.has(selected.step))groups.set(selected.step,{options:[],series:[]}); // Keep reductions small and resolution-correct.
  const group=groups.get(selected.step);group.options.push(o);group.series.push(selected.series); // A measurement appears in exactly one first-paint tier.
 } // All chart families share the same selection policy.
 const rows=[]; // Join complete measured series without mixing units.
 for(const [step,group] of groups){ // Preserve discrete transitions through the existing pure reducer.
  rows.push(...await graphTask({operation:'reduce',options:group.options,series:group.series,step,width:step,from:start,to:end})); // Browser work stays off the controller and main render loop.
  if(!allowed())return false; // Never apply a late local render after selection changed.
 } // Fine reads will replace only their own measurements.
 if(!rows.length)return false; // The ordinary reader still owns missing coverage.
 rows.sort((a,b)=>a.epoch-b.epoch);rows._summary=true;onPartial(rows);++graphTiming.interim;return rows; // This is an immediate drawing, never certified fine coverage or an exact export.
} // End local prepared first paint.
async function readPreparedGraphs(from,to,options,signal,onPartial,force,refine){ // Draw the smallest useful screen before improving its detail.
 const active=pendingDashboardPlot,background=active&&active.controller.signal===signal,identity=historyDisplayIdentity(),start=performance.now(); // Retain the original source throughout a page.
 const allowed=()=>!(signal&&signal.aborted)&&identity===historyDisplayIdentity()&&(!background||active.visible||dashboardWarmAvailable()); // Let navigation interrupt between pages without losing received data.
 const diagnostic=background?null:{format:1,at:new Date().toISOString(),series:options.length,status:'loading',first_values_ms:null,complete_ms:null,controller_requests:0,cached_first_values:false},requestsAtStart=graphTiming.requests; // Report foreground values readiness independently of visible paint.
 const markValues=rows=>{if(diagnostic&&diagnostic.first_values_ms===null&&rows&&rows.length){diagnostic.first_values_ms=performance.now()-start;diagnostic.controller_requests=graphTiming.requests-requestsAtStart;rememberPreparedGraphTiming(diagnostic)}}; // Retain the first usable measurements once.
 const publish=rows=>{markValues(rows);if(onPartial)onPartial(rows)}; // Preserve the original render callback and data.
 const finish=status=>{if(diagnostic){diagnostic.status=status;diagnostic.complete_ms=performance.now()-start;diagnostic.controller_requests=graphTiming.requests-requestsAtStart;rememberPreparedGraphTiming(diagnostic)}}; // Counts cover requests observed by this browser reader.
 if(diagnostic)rememberPreparedGraphTiming(diagnostic); // Opening Health can distinguish an active read from its last completed predecessor.
 try{ // Every return or failure closes the same timing record.
 const saved=!background&&!force&&onPartial&&graphCatalog&&graphCatalog.identity===identity&&graphCatalog.sources.length; // Paint even when the live segment or catalog has aged.
 const early=saved&&await paintSavedBlocks(graphCatalog,options,from,to,allowed,publish); // Cover the entire cached period before any network wait.
 if(early){graphTiming.first=performance.now()-start;if(diagnostic){diagnostic.cached_first_values=true;rememberPreparedGraphTiming(diagnostic)}} // Include worker time in the first visible result.
 for(let attempt=0;attempt<3&&allowed();++attempt){ // Retry contention and active file rotation with fresh evidence.
  try{ // Every successful pass returns one consistent revision.
   const catalog=background&&!force&&!attempt&&graphCatalog&&graphCatalog.identity===identity?graphCatalog:await preparedManifest(force||attempt>0); // Refresh changes only once per owner action.
   if(!catalog||!catalog.sources.length){if(background)return null;throw Object.assign(Error('Preparing History'),{status:503})} // No speculative raw work during startup.
   const oldest=graphOldestReading(catalog.sources),end=to||catalog.sources[0][2],begin=from||oldest,span=end-begin; // All uses the full retained range.
   const partial=!catalog.complete; // Missing source windows can be inside the selected dates, not only before the oldest entry.
   const sources=catalog.sources.filter(s=>s[2]>=begin&&s[1]<=end); // Open only files that overlap the period.
   const fine=span<=86400&&begin>=catalog.sources[0][2]-25*3600; // The rolling tier has 26 hours of data.
   const levels=fine?[[3600,3600],[300,300]]:span<=7*86400?[[3600,3600]]:span<=90*86400?[[86400,86400],[3600,span<=30*86400?7200:21600]]:[[86400,from?604800:2592000],[86400,86400*Math.max(1,Math.ceil(span/(86400*Math.max(365,window.innerWidth))))]]; // The week reuses hourly bytes for both passes.
   if(background&&!active.visible)levels.splice(0,levels.length,!from?[86400,86400]:[3600,3600]); // Reused resolutions require one background read and no redraw.
   const drawn=new Map();let painted=!!early; // Replace refined series individually without clearing visible neighbors.
   if(early)for(const o of options){const rows=early.filter(p=>p.device===o.device&&p.metric===o.metric);if(rows.length)drawn.set(o,rows)} // Preserve the first drawing for every neighbor until its own refinement arrives.
   const result=()=>{const rows=Array.from(drawn.values()).flat().sort((a,b)=>a.epoch-b.epoch);rows._summary=true;return rows}; // Match the existing graph, tooltips and zoom interface.
   for(const [step,width] of levels){ // Background work only stores verified bytes. Drawing remains demand-driven.
    const pending=options.slice(); // Reconsider the viewport at each transfer boundary.
    while(pending.length){ // Limit decoded work and leave room for split intervals.
     if(!allowed())throw Error('History request cancelled'); // Do not queue more traffic for a hidden panel.
     if(!background)pending.sort((a,b)=>graphRank(a)-graphRank(b)); // The current viewport wins over static registry order.
     const selected=pending.splice(0,step===300?3:8),plain=selected.map(o=>({device:o.device,metric:o.metric,unit:o.unit,sourceUnit:o.sourceUnit})); // Send only serializable data to the worker.
     const preview=onPartial&&!painted&&!force&&(!background||active.visible)?async cached=>{ // Prioritize the screen without spending time on invisible jobs.
      const rows=await graphTask({operation:'reduce',options:plain,series:cached,step,width,from:begin,to:end}); // Reduce previous measurements using the same worker.
      if(allowed()&&rows.length){rows._summary=true;publish(rows)} // Updated blocks still determine final coverage.
     }:null; // An explicit refresh needs verified data.
     const series=await graphSeries(sources,plain,step,allowed,preview); // Reuse overlap even when the selected devices change.
     if(background&&!active.visible)continue; // Nothing to draw while the owner is on another tab.
     const rows=await graphTask({operation:'reduce',options:plain,series,step,width,from:begin,to:end}); // Merge weighted points outside the render loop.
     if(!allowed())throw Error('History request cancelled'); // Prevent a late Worker message from repainting a new selection.
     for(const o of selected)drawn.set(o,rows.filter(p=>p.device===o.device&&p.metric===o.metric)); // Changing detail replaces earlier bins only for the returned series.
     if(rows.length&&!painted){graphTiming.first=performance.now()-start;painted=true;markValues(rows)} // Record arrival of usable values separately.
     if(rows.length&&onPartial&&(pending.length||width!==levels[levels.length-1][1]||partial))publish(result()); // The caller owns the final paint.
    } // End series groups.
   } // End progressive delivery.
   if(partial){const available=result();available._earliest=oldest;markValues(available);finish('partial');return available} // Keep unprepared archives eligible for a later visit.
   graphTiming.complete=performance.now()-start;const completed=result();markValues(completed);finish('ready');return completed; // Do not request these intervals from the raw API again.
  }catch(error){ // New measurements may arrive during a long read.
   if(!allowed())throw error; // Cancellation must never start a raw request.
   if(error.status===409){graphCatalog=null;continue} // Reuse unchanged segments after rotation.
   if(error.status===503){await new Promise(resolve=>setTimeout(resolve,180*(attempt+1)));continue} // Give the logger its bounded storage slice.
   throw error; // Do not cache a malformed or truncated response.
  } // End one coherent attempt.
 } // End bounded retries.
 if(!allowed())throw Error('History request cancelled');finish('unavailable');return null; // No available prepared snapshot.
 }finally{if(diagnostic&&diagnostic.status==='loading')finish(signal&&signal.aborted?'cancelled':'interrupted');if(background&&typeof scheduleDashboardWarm==='function'){const retryWarm=function(){if(document.hidden)return;if(document.removeEventListener)document.removeEventListener('visibilitychange',retryWarm);scheduleDashboardWarm()};if(document.hidden&&document.addEventListener)document.addEventListener('visibilitychange',retryWarm);else if(typeof window!=='undefined'&&window.setTimeout)window.setTimeout(retryWarm,0)}} // A hidden-tab cancellation resumes the warm queue on the next visible transition.
} // End prepared graph reader.
async function requestDisplayHistoryRows(params,signal,onPartial,options,mode,force,refine){ // Share verified plot series; preserve exact source reads on demand.
 var cap=typeof state!=='undefined'&&state&&state.history_queries||{},from=Number(params.get('from')),to=Number(params.get('to'));
 if(signal&&signal.aborted)throw Error('History request cancelled');
 if(cap.history_blocks===1&&!mode&&options&&options.length&&options.every(displaySummaryOption)){ // All equipment and Trends share the same checked blocks.
  const prepared=await readPreparedGraphs(from,to,options,signal,onPartial,force,refine).catch(error=>{error.noRawFallback=true;throw error}); // Keep export and exact inspection on the original API.
  if(prepared!==null)return prepared; // Includes verified empty selections.
  throw Object.assign(Error('Earlier readings are still being prepared.'),{noRawFallback:true}); // Retry on the next live update during one-time migration.
 } // Older installations still use their own display endpoint.
 if(cap.plot_summary&&cap.exact_pages&&from>0&&to>=from&&(to-from<31*86400||cap.plot_days===365&&to-from<=365*86400)&&(mode==='yield-plot'||options&&options.every(displaySummaryOption))){
  try{
   var plotMode=mode||'plot',pairs=params.has('pairs')?JSON.parse(params.get('pairs')):(params.get('metric')||'').split(',').filter(Boolean).map(function(metric){return {device:params.get('device'),metric:metric}});
   var identity=historyDisplayIdentity(),now=Date.now();if(displayHistoryCacheIdentity!==identity)restoreDisplayHistory(identity); // Import only after the controller confirms its boot and storage identity.
   var cached=[],reads=new Map(); // Group only actual gaps, independently of equipment or tab.
   pairs.forEach(function(pair){ // A shared overlay can contain several different cached periods.
    var option=options&&options.find(function(o){return o.device===pair.device&&o.metric===pair.metric}); // Preserve source units when the display uses a converted value.
    var unit=mode==='yield-plot'?'kWh':option&&(option.sourceUnit||option.unit),key=displayHistoryKey(identity,from,to,plotMode,pair,unit); // Counters and plotted readings are separate representations.
    if(force)displayHistoryCache.delete(key); // Honour an explicit refresh.
    var exact=identity&&!force?getDisplayHistory(key,now):null; // Repeated views should not scan unrelated cached periods.
    if(exact!==null){cached=cached.concat(exact);return} // A complete empty period is also authoritative.
    var request={pair:pair,unit:unit},gaps=identity&&!force&&plotMode==='plot'?reusePlotIntervals(identity,request,from,to,refine,cached):[[from,to]]; // Only compatible data can replace a requested interval.
    gaps.forEach(function(gap){ // Merge shared missing dates into one controller query.
     var id=gap.join('|');if(!reads.has(id))reads.set(id,{span:gap,requests:[]});reads.get(id).requests.push(request); // Each selected measurement appears once per missing interval.
    }); // End missing-period grouping.
   }); // End selection planning.
   if(!reads.size){cached.sort(function(a,b){return a.epoch-b.epoch});cached._summary=true;return cached} // Local-only range changes finish immediately.
   var running=pendingDashboardPlot; // Check after cache lookup to avoid cancelling a useful larger selection.
   if(running&&running.controller.signal!==signal&&!running.controller.signal.aborted&&!running.visible){ // Avoid subscribing a job to itself.
    if(!force&&plotMode==='plot'&&running.identity===identity&&running.key===params.toString())return followDashboardPlot(running,signal,onPartial); // Join the identical active request.
    if(!force&&!refine&&plotMode==='plot'&&running.identity===identity&&running.range&&(running.range[0]>=from&&running.range[1]<=to||running.range[0]<=from&&running.range[1]>=to)&&running.options.every(function(o){return options.some(function(p){return p.device===o.device&&p.metric===o.metric&&(p.sourceUnit||p.unit)===(o.sourceUnit||o.unit)})})){ // Contained selections share the same in-flight work in either range direction.
     await followDashboardPlot(running,signal,typeof onPartial==='function'?function(partial){onPartial(historyWindowPreview(partial,[from,to]))}:null); // Clip provisional values to the selected dates before forwarding them.
     return requestDisplayHistoryRows(params,signal,onPartial,options,mode,false,refine); // Recompute only the holes left after the shared read.
    } // A mismatched graph takes priority.
    stopDashboardPlot(); // A different foreground interval or explicit refresh takes precedence.
   } // End background handoff.
   var progress=typeof onPartial==='function',rows=[],remaining=reads.size; // Keep completed intervals separate from provisional responses.
   function paint(partial){var joined=cached.concat(rows,partial);joined._summary=true;onPartial(joined)} // A preview is never committed as finished.
   if(progress&&cached.length)paint([]); // Draw saved dates before waiting on a new response.
   for(var read of reads.values()){ // Reuse identical date ranges across all selected measurements.
    var span=read.span,part=new URLSearchParams(params);part.set('from',String(span[0]));part.set('to',String(span[1])); // Narrow the request to the hole in coverage.
    if(read.requests.length!==pairs.length){part.delete('device');part.delete('metric');part.set('pairs',JSON.stringify(read.requests.map(function(r){return r.pair})))} // Skip every covered overlay.
    var added=await requestExactHistoryPages(part,signal,progress?paint:null,plotMode==='plot'&&cap.plot_detail?'plot-detail':plotMode); // Use the negotiated format.
    if(signal&&signal.aborted||identity!==historyDisplayIdentity())throw Error('History request cancelled'); // Never cache data after replacement.
    if(added.some(function(p){return !read.requests.some(function(r){return r.pair.device===p.device&&r.pair.metric===p.metric&&(r.unit||r.unit===''&&r.pair.metric==='power_factor')&&p.unit===r.unit})}))throw Error('Plot measurement units changed'); // Validate the whole page before adopting it.
    if(identity)read.requests.forEach(function(r){ // Retain this verified interval even if a later one is interrupted.
     var values=added.filter(function(p){return p.device===r.pair.device&&p.metric===r.pair.metric}); // Each cache entry has one identity.
     putDisplayHistory(displayHistoryKey(identity,span[0],span[1],plotMode,r.pair,r.unit),values,Date.now()); // Keep one copy, never a second assembled month.
    }); // End verified range commit.
    rows=rows.concat(added);if(progress&&--remaining)paint([]); // Draw each completed portion once.
   } // End grouped reads.
   if(identity&&identity===historyDisplayIdentity()&&plotMode==='plot'&&(!pendingDashboardPlot||pendingDashboardPlot.visible||pendingDashboardPlot.options.some(function(o){return o.metric==='soc'})))persistDisplayHistory(); // Do not save cancelled work or cross a remount.
   var combined=cached.concat(rows);combined.sort(function(a,b){return a.epoch-b.epoch});combined._summary=true;return combined;
  }catch(error){if(signal&&signal.aborted)throw error;var failed=Error('Could not load the selected chart. Try again.');failed.noRawFallback=true;throw failed} // Never turn a failed display job into a second full-resolution scan.
 }
 return requestHistoryRows(params,signal,onPartial);
}
async function requestExactHistoryPages(params,signal,onPartial,batteryDays){
  var pairs=params.has('pairs')?JSON.parse(params.get('pairs')):(params.get('metric')||'').split(',').filter(Boolean).map(function(metric){return {device:params.get('device'),metric:metric}});
  var levels=batteryDays==='battery-levels',plotMode=!levels&&typeof batteryDays==='string'?batteryDays:'',sampler=plotMode?createPlotHistorySampler(pairs,Number(params.get('from')),Number(params.get('to')),plotMode):createBrowserHistorySampler(pairs,Number(params.get('from'))||0,Number(params.get('to'))||0,false),decoder=new TextDecoder('utf-8',{fatal:true}),controller=new AbortController(),id=null,ack=0,finished=false,creating=false,cancelRequested=false,timer=null,partialSent=false,progress=0,startedAt=Date.now(); // Bound summary progress as well as the ordinary page lifetime.
  var cancel=function(){cancelRequested=true;if(!creating)controller.abort()};if(signal){signal.addEventListener('abort',cancel,{once:true});if(signal.aborted)cancel()}
  function closeReader(){if(id!==null&&!finished)void fetch('/api/v1/trends?cancel_job_id='+encodeURIComponent(id),{cache:'no-store',keepalive:true}).catch(function(){});cancel()} // Release the page promptly when navigation closes its reader.
  if(typeof window!=='undefined'&&window.addEventListener)window.addEventListener('pagehide',closeReader); // One handler belongs to this request.
  function arm(){clearTimeout(timer);var wait=batteryDays?Math.min(120000,Math.max(0,240000-(Date.now()-startedAt))):120000;timer=setTimeout(function(){controller.abort()},wait)}arm(); // Renew only on genuine progress, with a hard four-minute summary bound.
  try{for(;;){
    if(cancelRequested||controller.signal.aborted)throw Error('Exact History cancelled or timed out');
    var query=id===null?(batteryDays===true||levels?new URLSearchParams({from:params.get('from'),to:params.get('to'),format:levels?'battery-levels':'battery-days',ready:'1'}):new URLSearchParams({pairs:JSON.stringify(pairs),from:params.get('from')||'0',to:params.get('to')||'0',format:plotMode||'exact'})):new URLSearchParams({job_id:String(id),exact_page:'1',ack:String(ack)}); // Reuse the exact checked-page protocol for the optional bounded reduction.
    creating=id===null;var response=await fetch('/api/v1/trends?'+query,{cache:'no-store',signal:controller.signal}); // Keep the creation guard until the response body supplies the server job ID.
    if(response.status===503){creating=false;if(cancelRequested)throw Error('History request cancelled');await historyPollDelay(controller.signal);continue} // A rejected creation owns no job and can be cancelled immediately.
    if(response.status===202){var job=await response.json();if(!Number.isInteger(job.job_id)||job.job_id<1||(id!==null&&id!==job.job_id))throw Error('Invalid exact History job');id=job.job_id;creating=false;if(cancelRequested)throw Error('History request cancelled');if((plotMode==='plot'||plotMode==='plot-detail')&&typeof job.preview==='string'&&typeof onPartial==='function'){ // A provisional snapshot has its own decoder and cannot enter the completed page cache.
      var view=createPlotHistorySampler(pairs,Number(params.get('from')),Number(params.get('to')),plotMode);view.push(job.preview);onPartial(view.result()); // Show only actual samples already read.
    } // Never acknowledge a provisional payload as the final result.
    if(batteryDays&&Number.isSafeInteger(job.rows_scanned)&&job.rows_scanned>progress){progress=job.rows_scanned;arm()}await historyPollDelay(controller.signal);continue} // Capture the acknowledged owner before honoring cancellation so finally releases the scanner.
    creating=false; // Established pages and rejected requests do not need the creation guard.
    if(!response.ok){var detail=await response.json().catch(function(){return {}});throw Error(detail.error||('History request failed (HTTP '+response.status+')'))}
    var direct=batteryDays===true&&id===null&&response.headers.get('X-History-Id')==='0'&&response.headers.get('X-History-Complete')==='1'; // Only a complete first battery page may omit a job.
    if((!direct&&(id===null||Number(response.headers.get('X-History-Id'))!==id))||Number(response.headers.get('X-History-Exact-Page'))!==ack+1)throw Error('History page is out of sequence'); // Keep the same length, record and checksum checks below.
    var done=response.headers.get('X-History-Complete'),check=response.headers.get('X-History-Checksum'),declared=response.headers.get('Content-Length');
    if((done!=='0'&&done!=='1')||check===null||!/^\d+$/.test(check)||(declared!==null&&(!/^\d+$/.test(declared)||Number(declared)>65536)))throw Error('History page metadata is invalid');
    var bytes=new Uint8Array(await response.arrayBuffer()),hash=2166136261;if(bytes.length>65536||(declared!==null&&bytes.length!==Number(declared))||(!bytes.length&&done!=='1'))throw Error('History page is incomplete');
    for(var byte of bytes)hash=Math.imul(hash^byte,16777619)>>>0;if(hash!==Number(check))throw Error('History page checksum failed');
    if(bytes.length&&bytes[bytes.length-1]!==10)throw Error('History page ends inside a record');if(cancelRequested||controller.signal.aborted)throw Error('History request cancelled');
    sampler.push(decoder.decode(bytes));ack++;arm(); // Acknowledge only verified complete rows; retain all pages in one browser-owned reader.
    if(done==='1'){sampler.finish();finished=true;return sampler.result()}
    if((!partialSent||plotMode==='plot-detail')&&typeof onPartial==='function'){partialSent=true;try{onPartial(sampler.result())}catch(ignored){}}
  }}finally{clearTimeout(timer);if(typeof window!=='undefined'&&window.removeEventListener)window.removeEventListener('pagehide',closeReader);if(signal)signal.removeEventListener('abort',cancel);if(id!==null)void releaseHistoryRows(id,!finished)}
}
async function requestLegacyHistoryWindow(params,signal,onPartial){ // Query the established firmware API within its response capacity.
  var controller=new AbortController(),jobId=null,completed=false,creating=false,cancelRequested=false; // Keep cancellation and job ownership unchanged.
  var requestParams=new URLSearchParams(params);requestParams.set('format','packed'); // Reduce repeated device and metric text without changing other API clients.
  // A cancelled create still needs its acknowledgement so its server job can be released.
  var cancel=function(){cancelRequested=true;if(!creating)controller.abort()};
  if(signal){signal.addEventListener('abort',cancel,{once:true});if(signal.aborted)cancel()}
  var timeout=setTimeout(function(){controller.abort()},120000);
  try{
    for(;;){
      if(cancelRequested||controller.signal.aborted)throw Error('History request cancelled or timed out');
      var query=jobId===null?requestParams.toString():'job_id='+encodeURIComponent(jobId)+(typeof onPartial==='function'?'&partial=1':''); // Request provisional snapshots only when a graph can display them.
      creating=jobId===null;
      var response=await fetch('/api/v1/trends?'+query,{cache:'no-store',signal:controller.signal});
      if(response.status===503){creating=false;if(cancelRequested)throw Error('History request cancelled');await historyPollDelay(controller.signal);continue}
      var result=await response.json();
      if(!response.ok){creating=false;throw Error(result&&result.error||'History request failed')}
      if(response.status!==202){
        creating=false;
        if(cancelRequested)throw Error('History request cancelled');
        var rows=decodeHistoryRows(result); // Restore the same point objects used by every existing History view.
        completed=true; // Release the completed job after successful decoding.
        return rows; // Return all original data to the existing chart and export paths.
      }
      if(!result||!Number.isInteger(result.job_id)||result.job_id<=0)throw Error('Invalid History job');
      if(jobId!==null&&result.job_id!==jobId)throw Error('History job changed unexpectedly');
      jobId=result.job_id;creating=false;
      if(cancelRequested){controller.abort();throw Error('History request cancelled')}
      if(result.partial&&typeof onPartial==='function'){try{onPartial(decodeHistoryRows(result.partial))}catch(error){/* Keep waiting for the exact final result. */}} // A malformed provisional snapshot must not prevent the final scan.
      await historyPollDelay(controller.signal);
    }
  }finally{
    clearTimeout(timeout);if(signal)signal.removeEventListener('abort',cancel);
    if(jobId!==null)void releaseHistoryRows(jobId,!completed); // Release or cancel in the background so navigation is not held up by storage contention.
  }
}
