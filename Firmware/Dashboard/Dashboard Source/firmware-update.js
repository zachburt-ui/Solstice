var firmwareUpload={active:false,cancel:false,percent:0,message:"",token:"",kind:""}; // Share one exclusive update lock across firmware and dashboard installation.
function firmwareUpdatePanel(){ // Group separate update choices on the same Settings page.
  return '<section class="sheet"><header><h3>Firmware</h3><p class="muted">Choose a firmware file to update Solstice. Your settings are kept.</p></header><div class="settings-fields">'+ // Describe what changes with an application update.
    '<label class="field">Firmware file<input id="firmwareFile" type="file" accept=".bin" style="width:100%;min-width:0" /></label>'+ // Restrict the firmware chooser to application images.
    '<div class="wide"><button class="action primary" type="button" id="installFirmware">Install firmware</button> <button class="action" type="button" id="cancelFirmware" hidden>Cancel</button></div>'+ // Keep start and cancellation in the firmware group.
    '<div class="wide"><progress id="firmwareProgress" max="100" value="0" hidden style="width:100%;accent-color:var(--mint)"></progress><p id="firmwareUpdateStatus" role="status" aria-live="polite">'+escapeHtml(firmwareUpload.message)+'</p></div></div></section>'+dashboardUpdatePanel(); // Keep dashboard installation alongside Firmware within Software Update.
} // End the update groups.
function dashboardUpdatePanel(){ // Render the signed dashboard installer beside the existing firmware controls.
  return '<section class="sheet"><header><h3>Dashboard</h3><p class="muted">Choose a signed .solstice dashboard package. Firmware and settings stay unchanged.</p></header><div class="settings-fields">'+ // Keep dashboard publication separate from firmware reboot controls.
    '<label class="field">Dashboard package<input id="dashboardFile" type="file" accept=".solstice" style="width:100%;min-width:0" /></label>'+ // Restrict the picker to the signed package format.
    '<div class="wide"><button class="action primary" type="button" id="installDashboard">Install dashboard</button> <button class="action" type="button" id="cancelDashboard" hidden>Cancel</button> <button class="action" type="button" id="reloadDashboard" hidden>Reload dashboard</button></div>'+ // Offer explicit cancel, retry and verified reload outcomes.
    '<div class="wide"><progress id="dashboardProgress" max="100" value="0" hidden style="width:100%;accent-color:var(--mint)"></progress><p id="dashboardUpdateStatus" role="status" aria-live="polite"></p></div></div></section>'; // Keep progress accessible and bounded to this installer.
} // End the dashboard picker.
function lockUpdatePickers(){ // Keep both file choices stable until this transfer finishes.
  ['#firmwareFile','#dashboardFile','#installFirmware','#installDashboard'].forEach(function(id){var el=q(id);if(el)el.disabled=firmwareUpload.active}); // Exclude a second update during asynchronous file reads.
  ['#settingsForm','#allSettings','#networkWifi','#networkEthernet','#networkHotspot'].forEach(function(id){var form=q(id);if(form)form.inert=firmwareUpload.active}); // Keep unsaved drafts intact.
} // End the shared lock.
function showFirmwareProgress(message,percent){ // Show firmware status independently of dashboard progress.
  firmwareUpload.message=message;firmwareUpload.percent=percent; // Retain the last firmware receipt for the current page.
  var label=q('#firmwareUpdateStatus'),progress=q('#firmwareProgress'),install=q('#installFirmware'),cancel=q('#cancelFirmware'); // Find the mounted firmware controls.
  lockUpdatePickers(); // Keep firmware transfer exclusive.
  if(label)label.textContent=message; // Announce update progress in place.
  if(progress){progress.hidden=!firmwareUpload.active&&percent===0;progress.value=percent} // Hide the empty progress track while idle.
  if(cancel){cancel.hidden=!firmwareUpload.active;cancel.disabled=firmwareUpload.cancel||!!firmwareUpload.finalizing} // Prevent cancellation after application commit starts.
} // Finish firmware progress.
function showDashboardProgress(message,percent,verified){ // Show confirmation only for a matching page served by the controller.
  if(firmwareUpload.kind==='dashboard'){firmwareUpload.message=message;firmwareUpload.percent=percent;firmwareUpload.verified=!!verified} // Keep progress when the owner switches tabs.
  var label=q('#dashboardUpdateStatus'),progress=q('#dashboardProgress'),cancel=q('#cancelDashboard'),reload=q('#reloadDashboard'); // Update only the dashboard group.
  lockUpdatePickers(); // Prevent a firmware update from starting mid-install.
  if(label)label.textContent=message; // Announce the current operation in place.
  if(progress){progress.hidden=!firmwareUpload.active&&!verified;progress.value=percent} // Show accepted bytes through verification.
  if(cancel){cancel.hidden=!firmwareUpload.active||firmwareUpload.finalizing;cancel.disabled=firmwareUpload.cancel} // The last signed chunk can publish immediately.
  if(reload)reload.hidden=!verified; // Leave the existing page visible until the owner reloads it.
} // Finish rendering upload feedback.
function dashboardHex(value){ // Accept only canonical lowercase SHA-256 text from the signed package.
  return typeof value==='string'&&/^[0-9a-f]{64}$/.test(value); // Reject alternate casing and malformed identities.
} // End digest format validation.
function dashboardBase64Bytes(value){ // Decode one bounded chunk without accepting non-canonical data.
  if(typeof value!=='string'||!value||!/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(value))throw Error('The dashboard package contains invalid chunk data.'); // Reject malformed or empty base64.
  var decoded=atob(value);if(!decoded.length)throw Error('The dashboard package contains an empty chunk.'); // Require bytes for every addressed range.
  return decoded.length; // Return the exact decoded byte count used for offset validation.
} // Finish measuring the decoded payload.
function validateDashboardPackage(value){ // Validate the complete signed package before any network request starts.
  if(!value||typeof value!=='object'||Array.isArray(value))throw Error('Choose a valid signed dashboard package.'); // Require one package object.
  var keys=Object.keys(value).sort().join(',');if(keys!=='base,chunks,format,sha256,total')throw Error('The dashboard package fields are invalid.'); // Reject unknown or missing top-level fields.
  if(value.format!=='solstice-dashboard-v1'||!dashboardHex(value.base)||!dashboardHex(value.sha256)||!Number.isInteger(value.total)||value.total<1||value.total>262144)throw Error('The dashboard package identity or size is invalid.'); // Enforce the published format and gzip limit.
  if(!Array.isArray(value.chunks)||!value.chunks.length||value.chunks.length>256)throw Error('The dashboard package chunks are invalid.'); // Bound the number of signed requests.
  var offset=0;value.chunks.forEach(function(chunk){ // Check every signed chunk in upload order.
    if(!chunk||typeof chunk!=='object'||Object.keys(chunk).sort().join(',')!=='body,signature'||typeof chunk.body!=='string'||chunk.body.length>4096||typeof chunk.signature!=='string'||!/^[0-9a-f]+$/.test(chunk.signature)||chunk.signature.length<16||chunk.signature.length>144||chunk.signature.length%2)throw Error('The dashboard package signature is invalid.'); // Require a bounded DER signature hex value.
    var body;try{body=JSON.parse(chunk.body)}catch(error){throw Error('The dashboard package chunk body is invalid.')} // Parse without rewriting the signed body.
    if(!body||typeof body!=='object'||Array.isArray(body)||Object.keys(body).join(',')!=='sha256,total,offset,data'||JSON.stringify(body)!==chunk.body)throw Error('The dashboard package chunk body is not canonical.'); // Require the exact signed JSON representation.
    if(body.sha256!==value.sha256||body.total!==value.total||body.offset!==offset||!Number.isInteger(body.offset))throw Error('The dashboard package offsets are invalid.'); // Bind every chunk to the package identity and next offset.
    var bytes=dashboardBase64Bytes(body.data);if(offset+bytes>value.total)throw Error('The dashboard package exceeds its declared size.'); // Reject overflow before sending bytes.
    offset+=bytes; // Advance only by the decoded bytes represented by this body.
  }); // Finish validation before exposing the install operation.
  if(offset!==value.total)throw Error('The dashboard package is incomplete.'); // Require contiguous chunks to cover the complete gzip.
  return value; // Return the unchanged parsed object so signatures remain exact.
} // Finish validation before sending a request.
async function dashboardRequest(pkg,chunk,cancel){ // Preserve the exact signed JSON on every attempt.
  var path=chunk?'/api/v1/settings?private=dashboard-package'+(cancel?'&cancel=1':''):'/api/v1/dashboard/identity'; // Query the served file without downloading it again.
  for(var attempt=0;attempt<3;attempt++){ // Retry only transient failures with the same bytes.
    if(chunk&&!cancel&&firmwareUpload.cancel)throw Error('Update cancelled.'); // Stop before the next write.
    var controller=new AbortController(),timer=window.setTimeout(function(){controller.abort()},15000),status=0; // Limit stalled connections.
    try{ // Read the response body within the same deadline.
      var options={cache:'no-store',signal:controller.signal}; // Never trust a cached installation result.
      if(chunk)Object.assign(options,{method:'PUT',headers:{'Content-Type':'application/json','X-Solstice-Update':pkg.base,'X-Solstice-Settings-Tag':chunk.signature,'X-Solstice-Request':'1'},body:chunk.body}); // The private key stays on the signing computer.
      var response=await fetch(path,options);status=response.status; // Distinguish lost connections from permanent refusal.
      var result=await response.json(); // A complete receipt is required.
      if(!response.ok)throw Error(result.error||'Update declined.'); // Present the controller's explanation.
      if(!chunk&&(!result||!dashboardHex(result.sha256)||!Number.isInteger(result.bytes)))throw Error('Unable to check the installed dashboard.'); // Require both identity fields before continuing.
      return result; // Return the checked receipt to the caller.
    }catch(error){ // Preserve the original refusal on the first failed attempt.
      if(status>=400&&status<500&&status!==408&&status!==429)throw error; // Invalid files cannot improve through repetition.
      if(attempt===2)throw Error('Unable to confirm the update. Try again.'); // A later install can resume from verified bytes.
    }finally{window.clearTimeout(timer)} // Release the deadline before backing off.
    await new Promise(function(resolve){window.setTimeout(resolve,400*(attempt+1))}); // Give the busy controller time to recover.
  } // End bounded attempts.
} // End package transport.
async function installDashboard(){ // Install the selected package without rebooting the controller.
  if(firmwareUpload.active)return; // A firmware or dashboard upload already owns the page.
  var picker=q('#dashboardFile'),file=picker&&picker.files[0]; // Read the current selection on every retry.
  if(!file||!/[.]solstice$/i.test(file.name)||!file.size||file.size>524288){showDashboardProgress('Choose a signed .solstice file up to 512 KB.',0);return} // Bound the read before parsing.
  firmwareUpload={active:true,cancel:false,finalizing:false,kind:'dashboard',message:'',percent:0,token:''}; // Reserve both pickers before the asynchronous read.
  showDashboardProgress('Checking dashboard…',0); // Keep the operator informed during validation.
  var pkg,started=false,verified=false,already=false,message=''; // Keep the package and its receipt local to this install.
  function matches(info){return info.sha256===pkg.sha256&&info.bytes===pkg.total} // Verify the exact compressed page served.
  try{ // Release the shared lock even on an invalid file.
    var parsed;try{parsed=JSON.parse(await file.text())}catch(error){throw Error('Choose a valid signed dashboard file.')} // Avoid exposing parser details.
    pkg=validateDashboardPackage(parsed); // Check every offset and the full envelope before contacting Solstice.
    if(PREVIEW){message='Package checked in preview. Open Solstice to install it.';return} // Preview must never send a live write.
    var current=await dashboardRequest(); // Reject stale files before staging.
    if(matches(current)){verified=already=true;return} // A repeated install needs no writes.
    if(current.sha256!==pkg.base)throw Error('Choose a package prepared for the current dashboard.'); // Protect newer releases.
    for(var i=0;i<pkg.chunks.length;i++){ // Send one bounded chunk at a time.
      if(firmwareUpload.cancel)throw Error('Update cancelled.'); // Leave the running page untouched.
      var chunk=pkg.chunks[i],part=JSON.parse(chunk.body),end=part.offset+dashboardBase64Bytes(part.data); // Verify each acknowledgement independently.
      firmwareUpload.finalizing=end===pkg.total;started=true; // Publication begins with the last write.
      if(firmwareUpload.finalizing)showDashboardProgress('Verifying dashboard…',firmwareUpload.percent); // Disable late cancellation.
      var receipt=await dashboardRequest(pkg,chunk,false); // Send the original body without reformatting it.
      if(receipt.received!==end)throw Error('Upload interrupted. Try installing again.'); // Stop if the accepted range is unexpected.
      firmwareUpload.percent=Math.floor(end*100/pkg.total); // Count confirmed bytes only.
      showDashboardProgress('Installing dashboard '+firmwareUpload.percent+'%',firmwareUpload.percent); // Keep progress visible in this group.
    } // End sequential transfer.
    verified=matches(await dashboardRequest()); // A successful write alone does not confirm the new page.
    if(!verified)message='Could not verify the dashboard. Try again.'; // Keep reload hidden until confirmed.
  }catch(error){ // Recover a dropped final acknowledgement without republishing.
    message=error.message; // Preserve a useful validation or transport explanation.
    if(firmwareUpload.finalizing){try{verified=matches(await dashboardRequest())}catch(ignored){}} // Trust only the exact served identity.
    if(firmwareUpload.cancel&&!firmwareUpload.finalizing){ // Release this browser's unfinished stage when possible.
      message='Dashboard update cancelled.'; // The original dashboard remains available.
      if(started){try{await dashboardRequest(pkg,pkg.chunks[0],true)}catch(ignored){message='Upload stopped. The temporary file will expire.'}} // Idle cleanup handles lost connections.
    } // End cancellation.
  }finally{ // Keep the file selected for a manual retry.
    firmwareUpload.active=false;firmwareUpload.cancel=false; // Resume normal page navigation and polling.
    showDashboardProgress(verified?(already?'This dashboard is already installed.':'Dashboard installed.'):message,verified?100:0,verified); // Offer reload only after readback.
  } // End exclusive install.
} // Finish dashboard installation.
async function firmwareRequest(path,body,token){ // Send one step of the controller application update.
  var controller=new AbortController(),timeout=window.setTimeout(function(){controller.abort()},12000); // Interrupt stalled firmware requests.
  try{ // Keep the deadline active through response parsing.
    var response=await fetch('/api/v1/firmware/'+path,{method:'POST',cache:'no-store',headers:{'Content-Type':'application/json','X-Solstice-Update':token||''},body:JSON.stringify(body||{}),signal:controller.signal}); // Bind each request to its application update session.
    var result=await response.json();if(!response.ok)throw new Error(result.error||'Firmware update failed.');return result; // Require a successful controller response.
  }finally{window.clearTimeout(timeout)} // Clear the request timer on every exit.
} // End application transport.
async function installFirmware(){ // Install a firmware image and verify its new boot.
  if(firmwareUpload.active)return; // Respect an ongoing dashboard or firmware update.
  var picker=q('#firmwareFile'),file=picker&&picker.files[0]; // Read the file explicitly selected for firmware.
  if(!file||!/\.bin$/i.test(file.name)){showFirmwareProgress('Choose a Solstice .bin application file.',0);return} // Reject files intended for the dashboard.
  if(file.size<256||file.size>3145728){showFirmwareProgress('The firmware file must fit the 3 MB update slot.',0);return} // Protect the update slot limit.
  firmwareUpload={active:true,cancel:false,percent:0,message:'',token:'',kind:'firmware'};showFirmwareProgress('Reading firmware image...',0); // Claim the shared lock before the asynchronous firmware read begins.
  var first;try{first=new Uint8Array(await file.slice(0,1).arrayBuffer())}catch(error){firmwareUpload.active=false;showFirmwareProgress('The firmware file could not be read. Choose it again.',0);return} // Release the lock when the picker cannot provide its bytes.
  if(first[0]!==233){firmwareUpload.active=false;showFirmwareProgress('This is not an application firmware image.',0);return} // Reject a non-ESP application without leaving the dashboard locked.
  if(firmwareUpload.cancel){firmwareUpload.active=false;showFirmwareProgress('Update cancelled.',0);return} // Respect cancellation while reading the firmware header.
  showFirmwareProgress(PREVIEW?'Preview: simulating an update.':'Starting firmware upload...',0); // Identify simulation before showing any progress.
  var accepted=false; // Distinguish staging from a committed restart.
  try{ // Keep cancellation available until firmware commit.
    if(PREVIEW){ // Simulate locally without requesting a reboot.
      for(var step=0;step<=100;step+=20){if(firmwareUpload.cancel)throw new Error('Update cancelled.');showFirmwareProgress('Preview: uploading '+step+'%',step);await new Promise(function(resolve){window.setTimeout(resolve,160)})} // Exercise progress and cancellation in preview.
      showFirmwareProgress('Preview: restart and image confirmation simulated. No firmware was installed.',100);return; // Describe the simulated result accurately.
    } // End preview handling.
    var session=await firmwareRequest('start',{size:file.size});firmwareUpload.token=session.token; // Acquire the controller firmware transfer token.
    for(var offset=0;offset<file.size;){ // Respect negotiated chunk boundaries.
      if(firmwareUpload.cancel)throw new Error('Update cancelled.'); // Stop at the next safe boundary.
      var bytes=new Uint8Array(await file.slice(offset,offset+session.chunk_bytes).arrayBuffer()),binary=''; // Read only the next application block.
      for(var i=0;i<bytes.length;i++)binary+=String.fromCharCode(bytes[i]); // Convert the binary bytes losslessly before encoding.
      var result=await firmwareRequest('chunk',{offset:offset,data:btoa(binary)},session.token); // Address the exact current offset.
      if(result.received!==offset+bytes.length)throw new Error('The controller did not confirm this upload chunk.'); // Require the corresponding firmware receipt.
      offset=result.received;showFirmwareProgress('Uploading '+Math.floor(offset*100/file.size)+'%',Math.floor(offset*100/file.size)); // Display only acknowledged application bytes.
    } // Finish the sequential application upload.
    if(firmwareUpload.cancel)throw new Error('Update cancelled.'); // Allow one last cancellation before commit.
    firmwareUpload.cancel=true;showFirmwareProgress('Checking firmware...',100); // Block cancellation during firmware verification.
    var finished=await firmwareRequest('finish',{},session.token);accepted=true; // Record that the controller accepted the update.
    showFirmwareProgress('Restarting. Waiting for Solstice...',100); // Show the reboot separately from the transfer.
    var deadline=Date.now()+90000,health=null; // Bound the wait for a matching boot identity.
    while(Date.now()<deadline){ // Continue until confirmed or timed out.
      await new Promise(function(resolve){window.setTimeout(resolve,2000)}); // Give the network stack time to reconnect.
      var timeoutController=new AbortController(),timer=window.setTimeout(function(){timeoutController.abort()},4000); // Limit each health query independently.
      try{var response=await fetch('/api/v1/health',{cache:'no-store',signal:timeoutController.signal});if(response.ok){health=await response.json();if(health.boot_id!==session.boot_id&&health.image_id===finished.image_id&&finished.image_id)break;health=null}}catch(error){}finally{window.clearTimeout(timer)} // Require both a changed boot and the expected running image.
    } // End restart checks.
    if(!health)throw new Error('Upload accepted; the restarted image is not confirmed yet. Reconnect to Solstice before trying another update.'); // Report uncertainty if the new boot remains unreachable.
    showFirmwareProgress('Installed '+health.version+'. Solstice restarted and the firmware image is confirmed.',100); // Display the verified firmware version.
  }catch(error){ // Handle transport and application errors.
    if(firmwareUpload.token&&!accepted){try{await firmwareRequest('abort',{},firmwareUpload.token)}catch(abortError){}} // Abort only an uncommitted transfer.
    showFirmwareProgress(error.name==='AbortError'?'The update connection timed out. Reconnect to Solstice to check its state.':error.message,firmwareUpload.percent); // Keep a useful error visible on the page.
  }finally{firmwareUpload.active=false;firmwareUpload.token='';showFirmwareProgress(firmwareUpload.message,firmwareUpload.percent)} // Restore the controls after success or failure.
} // End firmware installation.
window.addEventListener('beforeunload',function(event){if(firmwareUpload.active){event.preventDefault();event.returnValue=''}}); // Protect both uploads from accidental page closure.
