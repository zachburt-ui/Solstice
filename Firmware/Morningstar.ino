/*
 * Morningstar controller support.
 *
 * Configured device records select the transport, model-specific register map,
 * stable identity, and enabled state. Compiled support does not imply that any
 * Morningstar controller is installed.
 */

/*
 * TriStar60 MPPT over its configured native Ethernet/Modbus TCP path.
 *
 * The target board provides the wired Ethernet path. Wi-Fi remains a fallback
 * when the wired link is absent. The ProStar40 UMC-1 transport is independent
 * and is not gated by this Ethernet status. Register addresses,
 * scaling, charge states, faults, alarms, and charge-disconnect control follow
 * TriStar60 MPPT MODBUS specification MS-002582 v11. Every stale or
 * failed session removes the controller from the live power-flow UI. The
 * charger retains authority over its locally commissioned hardware profile;
 * Solstice's normal charging policy is still based on JBD SOC, cells,
 * temperature, protections, and relay state.
 */
#include <esp_heap_caps.h> // Prepare detached charger-protocol records in external RAM.
#include <esp_memory_utils.h> // Verify prepared vector allocations remain in PSRAM.
#include <mbedtls/platform_util.h> // Clear detached owner storage before release.
#include <new> // Handle checked allocation and placement construction.
#include <climits> // Bound prepared identity lengths before converting to the String API.
#include <sdkconfig.h> // Use the installed allocator's external-memory threshold.
#include <utility> // Move existing protocol evidence without allocating during the live exchange.
bool setSmartSolar30ChargeEnabled(const char *id, bool enabled, String &readback); // Route SmartSolar30 start/stop to its Victron transport consumer.

static constexpr uint32_t TRISTAR60_POLL_MS = 2000UL; // Preserve the existing telemetry/policy cadence.
static constexpr uint32_t TRISTAR60_READ_RETRY_MS = 10000UL; // Reuse the existing failed-connection retry interval.
static constexpr bool triStarPollDue(uint32_t now, uint32_t lastPoll, uint32_t interval) {
  return now - lastPoll >= interval;
}
static_assert(triStarPollDue(2902000000UL, 0, TRISTAR60_POLL_MS), "A new TriStar peer must poll after long uptime");
static_assert(!triStarPollDue(9743, 0xffffff00UL, TRISTAR60_READ_RETRY_MS), "A wrapped retry must wait for its full interval");
static_assert(triStarPollDue(9744, 0xffffff00UL, TRISTAR60_READ_RETRY_MS), "A wrapped retry must resume on schedule");
static void observeAdditionalSolarControl(const char *id,bool enabled);
static void invalidateDirectControllerConfirmation(const char *id); // Other control callers invalidate automation's earlier confirmation.

static String triStarJsonText(const String &text) {
  String output("\"");
  for (size_t i = 0; i < text.length(); ++i) {
    const char c = text[i];
    if (c == '"' || c == '\\') output += '\\';
    output += static_cast<unsigned char>(c) >= 0x20 ? c : ' ';
  }
  return output + '"';
}

String triStarDiagnosticsJson() {
  String output = String("{\"service_enabled\":") + (controllerConfig.chargerServiceEnabled ? "true" : "false") + ",\"configured\":[";
  bool first = true;
  for (const auto &record : modularDevices) {
    if (!record.used || strcmp(record.type,"TriStar60") || record.transport!=ModularDeviceTransport::ETHERNET) continue;
    bool chargeEnabled = false;
    const ControllerState *state = findController(record.id);
    const bool readbackKnown = additionalTriStarChargingEnabled(record.id, chargeEnabled);
    if (!first) output += ','; first = false;
    output += String("{\"id\":") + triStarJsonText(record.id) + ",\"peer\":" + triStarJsonText(record.address) +
        ",\"port\":502,\"unit\":1,\"enabled\":" + (record.enabled ? "true" : "false") +
        ",\"fresh\":" + (state && state->lastSeenMs && millis()-state->lastSeenMs<=CONTROLLER_STALE_MS ? "true" : "false") +
        ",\"charging_enabled\":" + (readbackKnown ? String(chargeEnabled ? "true" : "false") : String("null")) + "}";
  }
  return output + "]}";
}

static float signedScaled(uint16_t raw, float scale, uint8_t divisorPower) {
  return static_cast<int16_t>(raw) * scale / static_cast<float>(1UL << divisorPower);
}

static ChargeStage TriStar60Stage(uint16_t raw) {
  switch (raw) { // Select the behavior for the current state or protocol value.
    case 0: case 1: case 2: case 3: return ChargeStage::OFF; // Handle this specific protocol or state value.
    case 4: return ChargeStage::FAULT; // Handle this specific protocol or state value.
    case 5: return ChargeStage::BULK; // Handle this specific protocol or state value.
    case 6: return ChargeStage::ABSORPTION; // Handle this specific protocol or state value.
    case 7: return ChargeStage::FLOAT; // Handle this specific protocol or state value.
    case 8: return ChargeStage::EQUALIZE; // Handle this specific protocol or state value.
    case 9: return ChargeStage::ABSORPTION; // Handle this specific protocol or state value.
    default: return ChargeStage::UNKNOWN; // Handle a value that has no dedicated case.
  }
}

static void decodeTriStarMeasurements(ControllerState *state, const uint16_t *registers, float voltageScale, float currentScale, uint32_t observedMs = 0) { // Decode the complete block using its actual acquisition time.
  state->batteryVoltageV.setAt(signedScaled(registers[0x18], voltageScale, 15), observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->pvVoltageV.setAt(signedScaled(registers[0x1B], voltageScale, 15), observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->chargeCurrentA.setAt(signedScaled(registers[0x1C], currentScale, 15), observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->pvCurrentA.setAt(signedScaled(registers[0x1D], currentScale, 15), observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->chargePowerW.setAt(registers[0x3A] * voltageScale * currentScale / 131072.0f, observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->pvPowerW.setAt(registers[0x3B] * voltageScale * currentScale / 131072.0f, observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->controllerTemperatureC.setAt(static_cast<int16_t>(registers[0x23]), observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->stage = TriStar60Stage(registers[0x32]);
  state->faultBits = registers[0x2C];
  state->alarmBits = (static_cast<uint32_t>(registers[0x2E]) << 16) | registers[0x2F];
  state->dailyYieldKwh.setAt(registers[0x44] / 1000.0f, observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  state->maximumPowerTodayW.setAt(registers[0x46] * voltageScale * currentScale / 131072.0f, observedMs ? observedMs : millis()); // Store the decoded reading together with its freshness information.
  if (observedMs) state->noteValidResponseAt(observedMs); else state->noteValidResponse(); // Use elapsed milliseconds since boot to track timing without waiting.
}
struct AdditionalTriStarRuntime {
  String id, peer, error;
  uint32_t profileAttemptMs=0;
  float profileScale=0;
  uint32_t polledMs=0, pollIntervalMs=TRISTAR60_POLL_MS, coilMs=0;
  bool coilKnown=false, disconnected=false;
};
static std::vector<AdditionalTriStarRuntime> additionalTriStars;
#include <lwip/sockets.h> // Submit the already connected FC5 frame without waiting on TCP.
// Keep Ethernet poll requests separate from live controller and registry objects. //
enum class MorningstarPollKind : uint8_t { TRI_SAMPLE, TRI_PROFILE, PRO_IDENTITY, PRO_REGISTERS, PRO_COIL }; // Identify one bounded protocol request.
struct MorningstarPollRequest { // Copy only immutable values while the state owner holds its lock.
  MorningstarPollKind kind = MorningstarPollKind::TRI_SAMPLE; // Retain the requested model operation.
  char id[sizeof(((ModularDeviceRecord *)nullptr)->id)] = {}; // Preserve the complete configured identity.
  char peer[sizeof(((ModularDeviceRecord *)nullptr)->address)] = {}; // Preserve the complete configured endpoint.
  uint8_t unit = 1; // Preserve the model-specific Modbus unit.
  uint16_t address = 0, count = 0; // Bound register or coil selections.
  uint32_t registryEpoch = 0, networkEpoch = 0, controlEpoch = 0; // Bind the read to the exact live ownership interval.
};
struct MorningstarPollResult { // Return values without retaining a pointer to live state.
  MorningstarPollRequest request; // Return the original identity and operation with each result.
  bool success = false, coilKnown = false, coilValue = false; // Keep register and coil outcomes distinct.
  uint16_t words[71] = {}; // Bound data to the largest existing Morningstar read.
  char product[32] = {}; // Retain the bounded product identity response.
  char error[160] = {}; // Preserve a bounded protocol failure description.
  char coilError[160] = {}; // Preserve an independent coil readback failure.
  uint32_t completedMs = 0, measurementMs = 0, coilMs = 0; // Preserve the acquisition time of each independently observed value.
};
struct ProStarControlDiagnostic { // Retain only bounded protocol facts needed to reconcile a command with later polling.
  uint32_t commandCount=0, stopCount=0, startCount=0, lastCommandMs=0; // Count actual submitted command results, not UI requests.
  bool writeAttempted=false, writeSucceeded=false, writeEchoKnown=false, coilReadAttempted=false, coilReadSucceeded=false, coilValue=false; // Keep each protocol outcome independent.
  uint16_t writeAddress=0, writeValue=0, echoAddress=0, echoValue=0; // Preserve exact FC05 request and response fields.
  uint32_t commandCoilReadMs=0, ordinaryPollMs=0; // Bind command and later polling values to controller uptime.
  bool ordinaryCoilKnown=false, ordinaryCoilValue=false; uint16_t ordinaryStage=UINT16_MAX; // Keep subsequent FC01 and FC03 observations separate.
  float ordinaryPowerW = NAN; // Retain the unmodified output register alongside the last ordinary poll.
  float ordinaryChargeA = NAN, ordinaryArrayA = NAN; // Keep unfiltered current evidence for both sides of the charger.
  bool identityKnown=false; char identity[32]={}; // Retain only the public product code, never credentials.
};
static SemaphoreHandle_t morningstarPollMutex = nullptr; // Protect only the small request/result handoff.
static TaskHandle_t morningstarPollTask = nullptr; // Track the optional single transport worker.
static MorningstarPollRequest morningstarPollRequest; // Hold at most one unpublished worker request.
static MorningstarPollResult morningstarPollResult; // Hold at most one completed worker result.
static bool morningstarPollQueued = false, morningstarPollInFlight = false, morningstarPollReady = false; // Bound the handoff to one operation.
static uint32_t morningstarPollStartedMs = 0; // Retain when the current request entered the bounded handoff.
static uint32_t morningstarControlEpoch = 1; // Invalidate reads begun before a newer charger command.
static bool morningstarPreferProStar = false; // Alternate eligible model families when a detached response frees the queue.
static const MorningstarPollResult *morningstarReplay = nullptr; // Expose a completed response only during the state-owned ProStar decoder call.
static uint32_t morningstarProSampleMs = 0; // Preserve the oldest acquisition time of a multi-block ProStar sample.
uint32_t morningstarRegistryEpoch(); // Read the registry revision without retaining a device pointer.
uint32_t morningstarNetworkEpoch(); // Read the transport revision without touching network state.
bool prepareModbusTcpOwner(); // Require a shared transaction owner before starting a concurrent reader.
bool morningstarControlWaiting(); // Let detached reads yield between protocol transactions when control is waiting.
static bool enqueueMorningstarPoll(const ModularDeviceRecord &record, MorningstarPollKind kind, uint16_t address, uint16_t count); // Declare the typed handoff after its record definitions for Arduino's sketch preprocessor.
static bool takeMorningstarPollResult(MorningstarPollResult &result); // Declare the result transfer after its type exists so automatic prototypes cannot precede it.
static void invalidateMorningstarPolls() { if (++morningstarControlEpoch == 0) ++morningstarControlEpoch; } // Retire older responses before a control write.
bool morningstarEthernetPollWorkerActive() { return morningstarPollTask != nullptr; } // Report the actual worker rather than assumed availability.
uint32_t morningstarEthernetPollWorkerStackFree() { return morningstarPollTask ? uxTaskGetStackHighWaterMark(morningstarPollTask) : 0; } // Report the observed stack margin only when a worker exists.
String morningstarEthernetPollDiagnosticsJson() { // Describe the detached owner without blocking the network or control loop.
  if (!morningstarPollTask || !morningstarPollMutex) return "{\"worker_active\":false,\"state\":\"synchronous fallback\"}"; // Report the established fallback when the worker could not start.
  if (xSemaphoreTake(morningstarPollMutex, 0) != pdTRUE) return "{\"worker_active\":true,\"state\":\"handoff busy\"}"; // Avoid waiting for an in-progress handoff.
  const char *state = morningstarPollQueued ? "queued" : morningstarPollInFlight ? "reading" : morningstarPollReady ? "awaiting application" : "idle"; // Describe only the currently owned operation.
  const uint32_t age = (morningstarPollQueued || morningstarPollInFlight || morningstarPollReady) ? static_cast<uint32_t>(millis() - morningstarPollStartedMs) : 0; // Measure request age without assuming a physical device response.
  xSemaphoreGive(morningstarPollMutex); // Release the handoff before constructing the response.
  return String("{\"worker_active\":true,\"state\":\"") + state + "\",\"request_age_ms\":" + age + ",\"stack_free_bytes\":" + morningstarEthernetPollWorkerStackFree() + '}'; // Return bounded progress and measured stack margin.
}
String proStarControlDiagnosticsJson(); // Serialize ProStar protocol evidence after the runtime type is defined.
static bool enqueueMorningstarPoll(const ModularDeviceRecord &record, MorningstarPollKind kind, uint16_t address = 0, uint16_t count = 0) { // Queue one copied poll while the caller owns live state.
  if (!morningstarPollTask || !morningstarPollMutex || count > 71 || xSemaphoreTake(morningstarPollMutex, 0) != pdTRUE) return false; // Leave existing state untouched when the handoff is unavailable.
  const bool available = !morningstarPollQueued && !morningstarPollInFlight && !morningstarPollReady; // Never overwrite a request or an unapplied result.
  if (available) { // Publish only a complete fixed-size request.
    MorningstarPollRequest next; // Start with bounded default values.
    strlcpy(next.id, record.id, sizeof(next.id)); strlcpy(next.peer, record.address, sizeof(next.peer)); // Copy configured identity and address without sharing pointers.
    next.kind = kind; next.unit = (kind == MorningstarPollKind::TRI_SAMPLE || kind == MorningstarPollKind::TRI_PROFILE) ? 1 : record.modbusUnitId; next.address = address; next.count = count; // Preserve TriStar unit 1 and the configured ProStar unit.
    next.registryEpoch = morningstarRegistryEpoch(); next.networkEpoch = morningstarNetworkEpoch(); next.controlEpoch = morningstarControlEpoch; // Record every state change that can invalidate this read.
    morningstarPollRequest = next; morningstarPollStartedMs = millis(); morningstarPollQueued = true; // Publish the complete request and its enqueue time under the handoff mutex.
  }
  xSemaphoreGive(morningstarPollMutex); // Release the handoff before waking another task.
  if (available) xTaskNotifyGive(morningstarPollTask); // Wake the worker only after the request is visible.
  return available; // Tell the state machine whether its request was actually accepted.
}
static bool takeMorningstarPollResult(MorningstarPollResult &result) { // Move one finished result into state-owner storage.
  if (!morningstarPollMutex || xSemaphoreTake(morningstarPollMutex, 0) != pdTRUE) return false; // Never block control on a worker handoff.
  const bool ready = morningstarPollReady; // Capture whether a complete result is present.
  if (ready) { result = morningstarPollResult; morningstarPollReady = false; } // Free the single result slot only after copying it.
  xSemaphoreGive(morningstarPollMutex); return ready; // Release ownership before the caller inspects live state.
}
static void serviceMorningstarAutomaticResult(); // Apply completed physical evidence only under the live state lock.

enum class MorningstarRequestPhase : uint8_t { Idle, Queued, Opening, Ready, Submitted, Finished, Cancelled }; // Separate socket ownership from permission to send.
struct MorningstarAutomaticRequest { // One bounded operation shared with the existing Morningstar worker.
  MorningstarRequestPhase phase=MorningstarRequestPhase::Idle; char id[sizeof(ModularDeviceRecord::id)]={},peer[sizeof(ModularDeviceRecord::address)]={}; // Copy identity without retaining live pointers.
  uint32_t registry=0,network=0,queuedMs=0,readyMs=0,coilMs=0; uint8_t unit=1; // Bind the operation to this exact ownership interval.
  bool triStar=false,enabled=false,high=false,paused=false,attempted=false,sent=false,coilKnown=false,disconnected=false,writeEchoKnown=false,writeVerified=false; uint16_t stage=UINT16_MAX,echoAddress=0,echoValue=0; // Keep acknowledgement, latch, echo and stage independent.
  int fd=-1; uint8_t frame[12]={}; char error[96]={}; // Offer only one complete FC5 frame on the worker's connected socket.
};
static MorningstarAutomaticRequest morningstarAutomatic; // Access only under the short handoff mutex used by the poll worker.
static std::atomic<bool> morningstarPolicyDue{false}; // Request one fresh control decision when a socket becomes writable.
static bool morningstarAutomaticCurrent(const MorningstarAutomaticRequest &r); // Declare the typed ownership check after the request definition for the sketch preprocessor.
static bool morningstarAutomaticCurrent(const MorningstarAutomaticRequest &r) { return r.registry==morningstarRegistryEpoch() && r.network==morningstarNetworkEpoch(); } // Reject changed configuration and links irrespective of address reuse.
static void cancelAutomaticMorningstar(const char *id) { // Retire an older request before an explicit command to this peer.
  if (!morningstarPollMutex || xSemaphoreTake(morningstarPollMutex,portMAX_DELAY)!=pdTRUE) return; // The worker holds this mutex only to copy state.
  auto &r=morningstarAutomatic; if (r.phase!=MorningstarRequestPhase::Idle && (!id || !strcmp(id,r.id))) { // Preserve requests for unrelated equipment.
    r.phase=(r.phase==MorningstarRequestPhase::Queued || r.phase==MorningstarRequestPhase::Finished) ? MorningstarRequestPhase::Idle : MorningstarRequestPhase::Cancelled; // An active worker still owns its local socket.
  } xSemaphoreGive(morningstarPollMutex); // No socket wait on the main state owner.
}
static bool offerMorningstarWrite(NetworkClient &client,const uint8_t *frame,size_t length) { // Called by the transport worker after TCP connection and MBAP assembly.
  if (length!=sizeof(morningstarAutomatic.frame) || xSemaphoreTake(morningstarPollMutex,portMAX_DELAY)!=pdTRUE) return false; // An incomplete FC5 frame may never be sent.
  auto &r=morningstarAutomatic; bool offered=r.phase==MorningstarRequestPhase::Opening && morningstarAutomaticCurrent(r) && millis()-r.queuedMs<4000U; // Drop delayed or superseded operations.
  if (offered) { memcpy(r.frame,frame,length); r.fd=client.fd(); r.readyMs=millis(); r.phase=MorningstarRequestPhase::Ready; morningstarPolicyDue.store(true,std::memory_order_release); } // Let a fresh policy pass decide whether these bytes leave the controller.
  xSemaphoreGive(morningstarPollMutex); // Release the handoff throughout scheduling and socket response waits.
  uint32_t lastPrompt=millis(); // Recover a transient busy handoff without repeatedly running policy on each worker tick.
  while (offered) { // A pending manual transaction never needs the main state mutex to cancel this offer.
    vTaskDelay(1); xSemaphoreTake(morningstarPollMutex,portMAX_DELAY); // Allow the controller and other services to run.
    const bool sent=r.phase==MorningstarRequestPhase::Submitted && r.sent; // Only one nonblocking send can submit the frame.
    offered=r.phase==MorningstarRequestPhase::Ready && millis()-r.readyMs<1200U && morningstarAutomaticCurrent(r); // Expire abandoned offers.
    if (offered && millis()-lastPrompt>=100U) { lastPrompt=millis(); morningstarPolicyDue.store(true,std::memory_order_release); } // A fresh pass can retry the decision until this offer expires.
    if (!offered) r.fd=-1; xSemaphoreGive(morningstarPollMutex); if (sent) return true; // Only the worker owns close and response handling.
  } return false; // Expired, superseded and partial writes never replay.
}
static bool runAutomaticMorningstar() { // Run one queued operation ahead of ordinary polling on its existing stack.
  xSemaphoreTake(morningstarPollMutex,portMAX_DELAY); auto &r=morningstarAutomatic; // Transfer only immutable endpoint information before leaving the handoff.
  if (r.phase!=MorningstarRequestPhase::Queued) { xSemaphoreGive(morningstarPollMutex); return false; } // No automatic work was pending.
  const auto request=r; r.phase=MorningstarRequestPhase::Opening; xSemaphoreGive(morningstarPollMutex); // Other tasks may revoke authorization while the connection opens.
  String error; IPAddress host; uint16_t port=502,stage=UINT16_MAX; bool coilKnown=false,disconnected=false; uint32_t coilMs=0; // Keep physical replies local until the transaction is complete.
  const uint32_t since=micros(); // Include time waiting for the physical transport.
  uint16_t echoAddress=UINT16_MAX,echoValue=0; bool writeVerified=false; // Keep exchange evidence private until the guarded result is published.
  if (morningstarAutomaticCurrent(request) && (request.triStar || parseProStarEthernetEndpoint(request.peer,host,port))) { // Never open an unowned or invalid peer.
    ModbusTcpOwnerGuard owner(true,true); // Serialize write, echo and independent reads with other physical operations.
    if (owner) { ModbusCommandConnection connection(true,request.enabled,since); connection.triStar=request.triStar; connection.submitWrite=offerMorningstarWrite; const String address=request.triStar ? String(request.peer) : host.toString(); // Keep the same peer and stream across the full operation.
      const bool writeOk=request.triStar ? modbusWriteCoil(address.c_str(),port,request.unit,2,!request.enabled,error) : modbusWriteCoilObserved(address.c_str(),port,request.unit,2,!request.enabled,echoAddress,echoValue,error); // Capture the observed acknowledgement separately from the command.
      writeVerified=writeOk; // Only a matching echo establishes an accepted write.
      if (writeOk) { // Record the command exchange independently from measured output.
        coilKnown=modbusReadCoils(address.c_str(),port,request.unit,2,1,&disconnected,error); if (coilKnown) coilMs=millis(); // Preserve independent latch evidence and its acquisition time.
        xSemaphoreTake(morningstarPollMutex,portMAX_DELAY); const bool readStage=r.phase==MorningstarRequestPhase::Submitted && !r.paused; xSemaphoreGive(morningstarPollMutex); // A stopped or cancelled session never starts optional work.
        if (!request.triStar && coilKnown && !disconnected && readStage) { uint16_t value; if (modbusReadHolding(address.c_str(),port,request.unit,0x21,1,&value,error)) stage=value; } // Never substitute a pre-command stage.
      } // Complete the actual write and readbacks.
    } else error="Charger communication is busy"; // No transport was acquired.
  } else error="Charger connection changed"; // The endpoint cannot be used.
  xSemaphoreTake(morningstarPollMutex,portMAX_DELAY); // Publish the complete observation after releasing the transport.
  if (r.phase==MorningstarRequestPhase::Cancelled) r.phase=MorningstarRequestPhase::Idle; // A newer request or manual command owns the device.
  else { r.phase=MorningstarRequestPhase::Finished; r.fd=-1; r.writeVerified=writeVerified; r.writeEchoKnown=echoAddress!=UINT16_MAX; r.echoAddress=echoAddress; r.echoValue=echoValue; r.coilKnown=coilKnown; r.coilMs=coilMs; r.disconnected=disconnected; r.stage=stage; strlcpy(r.error,error.c_str(),sizeof(r.error)); } // The controller decides whether this result is still applicable.
  xSemaphoreGive(morningstarPollMutex); return true; // Let the worker service any older poll notification next.
}

static void morningstarEthernetPollWorker(void *) { // Run bounded socket operations without holding live state.
  for (;;) { // Keep the optional owner available for later configured devices.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY); // Sleep until a copied request is ready.
    if (runAutomaticMorningstar()) { xTaskNotifyGive(morningstarPollTask); continue; } // Service any queued ordinary poll after the command even if the notifications coalesced.
    if (xSemaphoreTake(morningstarPollMutex, portMAX_DELAY) != pdTRUE) continue; // Obtain the short handoff boundary.
    if (!morningstarPollQueued) { xSemaphoreGive(morningstarPollMutex); continue; } // Ignore a spurious notification without fabricating data.
    const MorningstarPollRequest request = morningstarPollRequest; morningstarPollQueued = false; morningstarPollInFlight = true; // Transfer the immutable request to this task.
    xSemaphoreGive(morningstarPollMutex); // Release the queue before any network I/O.
    MorningstarPollResult result; result.request = request; String error, coilError; // Keep all worker data independent of the device registry.
    IPAddress host; uint16_t port = 502; String hostText; // Decode the copied ProStar endpoint without accessing live configuration.
    const bool proStar = request.kind == MorningstarPollKind::PRO_IDENTITY || request.kind == MorningstarPollKind::PRO_REGISTERS || request.kind == MorningstarPollKind::PRO_COIL; // Identify operations that may contain an explicit port.
    const bool endpointValid = !proStar || (parseProStarEthernetEndpoint(request.peer, host, port) && (hostText = host.toString()).length()); // Preserve the existing endpoint parser and port.
    const char *peer = proStar && endpointValid ? hostText.c_str() : request.peer; // Use only the detached endpoint for this transaction.
    if (!endpointValid) error = "Invalid EMC-1 endpoint"; // Report invalid endpoint data without attempting I/O.
    else if (request.kind == MorningstarPollKind::TRI_SAMPLE) { // Keep TriStar measurements and charge readback as distinct results.
      result.success = modbusReadHolding(peer, port, request.unit, 0, 71, result.words, error); // Fetch the original complete measurement block.
      if (result.success) { result.measurementMs = millis(); if (!morningstarControlWaiting()) result.coilKnown = modbusReadCoils(peer, port, request.unit, 2, 1, &result.coilValue, coilError); if (result.coilKnown) result.coilMs = millis(); } // Yield before a second read when control is waiting and timestamp each real response.
    } else if (request.kind == MorningstarPollKind::TRI_PROFILE) result.success = modbusReadHolding(peer, port, request.unit, 0xe000, 2, result.words, error); // Read only the optional TriStar profile.
    else if (request.kind == MorningstarPollKind::PRO_IDENTITY) { String product; result.success = modbusReadProductCode(peer, port, request.unit, product, error); if (result.success) product.toCharArray(result.product, sizeof(result.product)); } // Retain the existing EMC-1 product-identification request.
    else if (request.kind == MorningstarPollKind::PRO_REGISTERS) result.success = modbusReadHolding(peer, port, request.unit, request.address, request.count, result.words, error); // Preserve the selected ProStar register block.
    else if (request.kind == MorningstarPollKind::PRO_COIL) result.success = modbusReadCoils(peer, port, request.unit, request.address, 1, &result.coilValue, error); // Preserve the ProStar charge-state request.
    strlcpy(result.error, error.c_str(), sizeof(result.error)); strlcpy(result.coilError, coilError.c_str(), sizeof(result.coilError)); result.completedMs = millis(); // Publish bounded error and acquisition time with the result.
    if (xSemaphoreTake(morningstarPollMutex, portMAX_DELAY) != pdTRUE) continue; // Reacquire the handoff only after network calls finish.
    morningstarPollResult = result; morningstarPollInFlight = false; morningstarPollReady = true; // Publish exactly one complete immutable result.
    xSemaphoreGive(morningstarPollMutex); // Let the state owner receive the result on a later control pass.
  } // Continue until normal controller shutdown.
}
static AdditionalTriStarRuntime &additionalTriStar(const ModularDeviceRecord &record) {
  for (auto &runtime : additionalTriStars) if (runtime.id==record.id) {
    if (runtime.peer!=record.address) { runtime=AdditionalTriStarRuntime{}; runtime.id=record.id; runtime.peer=record.address; }
    return runtime;
  }
  additionalTriStars.emplace_back(); auto &runtime=additionalTriStars.back(); runtime.id=record.id; runtime.peer=record.address; return runtime;
}
static void clearAdditionalTriStarMeasurements(ControllerState *state) {
  if (!state) return;
  state->absorptionSettingV.set(NAN); state->floatSettingV.set(NAN);
  state->pvVoltageV.set(NAN); state->pvCurrentA.set(NAN); state->pvPowerW.set(NAN);
  state->batteryVoltageV.set(NAN); state->chargeCurrentA.set(NAN); state->chargePowerW.set(NAN);
  state->controllerTemperatureC.set(NAN); state->dailyYieldKwh.set(NAN); state->maximumPowerTodayW.set(NAN);
  state->stage=ChargeStage::UNKNOWN; state->faultBits=0; state->alarmBits=0;
  state->controlOnline=false; state->health=DeviceHealth::OFFLINE; state->lastSeenMs=0;
}
static void applyMorningstarProStarResult(const MorningstarPollResult &result); // Reuse the existing ProStar state machine for detached responses.
static void serviceMorningstarPollResult() { // Apply one completed result only while live state is owned.
  static MorningstarPollResult result; if (!takeMorningstarPollResult(result)) return; // Keep the copied result off the control stack and leave control unblocked when none is ready.
  const MorningstarPollRequest &request = result.request; // Inspect the copied request rather than a worker-owned pointer.
  morningstarPreferProStar = request.kind == MorningstarPollKind::TRI_SAMPLE || request.kind == MorningstarPollKind::TRI_PROFILE; // Give the other model first opportunity after each completed request.
  const ModularDeviceRecord *record = findModularDevice(request.id); // Resolve the current registry identity under the state lock.
  if (!record || !record->used || !record->enabled || !controllerConfig.chargerServiceEnabled || record->family != ModularDeviceFamily::MORNINGSTAR || record->transport != ModularDeviceTransport::ETHERNET || strcmp(record->address, request.peer)) return; // Reject removed, changed or disabled device paths.
  if (request.registryEpoch != morningstarRegistryEpoch() || request.networkEpoch != morningstarNetworkEpoch() || request.controlEpoch != morningstarControlEpoch || static_cast<uint32_t>(millis() - result.completedMs) > CONTROLLER_STALE_MS) return; // Reject responses predating configuration, link, control or freshness changes.
  const bool tri = request.kind == MorningstarPollKind::TRI_SAMPLE || request.kind == MorningstarPollKind::TRI_PROFILE; // Select the model-specific existing handling.
  if (!tri) { if (!strcmp(record->type, "ProStar40") && ethernetOnline && request.unit == record->modbusUnitId) applyMorningstarProStarResult(result); return; } // Send only an exact connected ProStar result to its own state machine.
  if (strcmp(record->type, "TriStar60") || request.unit != 1 || (!wifiOnline && !ethernetOnline)) return; // Keep TriStar identity and its established route availability gate.
  ControllerState *state = findController(record->id); if (!state) return; // Never recreate a removed runtime controller from a response.
  AdditionalTriStarRuntime &runtime = additionalTriStar(*record); // Resolve this exact current runtime only after identity validation.
  if (request.kind == MorningstarPollKind::TRI_PROFILE) { // Keep optional profile failure separate from telemetry health.
    if (result.success && runtime.profileScale > 0) { state->absorptionSettingV.setAt(signedScaled(result.words[0], runtime.profileScale, 15), result.completedMs); state->floatSettingV.setAt(signedScaled(result.words[1], runtime.profileScale, 15), result.completedMs); } // Apply profile values with the real read timestamp.
    return; // A missing profile never marks a fresh charger offline.
  }
  if (!result.success || static_cast<uint32_t>(millis() - result.measurementMs) > CONTROLLER_STALE_MS) { // Preserve failed or expired telemetry as unavailable.
    runtime.error = result.success ? "TriStar telemetry expired before it could be applied" : result.error; runtime.coilKnown = false; runtime.polledMs = millis(); runtime.pollIntervalMs = TRISTAR60_READ_RETRY_MS; // Schedule the established retry without publishing stale values.
    state->health = DeviceHealth::OFFLINE; state->controlOnline = false; return; // Keep failure visible and do not report fabricated charger state.
  }
  const float voltage = result.words[0] + result.words[1] / 65536.0f, current = result.words[2] + result.words[3] / 65536.0f; // Restore the device-provided engineering scales.
  if (voltage < 1 || current < 1) { runtime.error = "Invalid engineering scale"; state->controlOnline = false; state->health = DeviceHealth::FAULTED; return; } // Preserve the original scale validation.
  decodeTriStarMeasurements(state, result.words, voltage, current, result.measurementMs); // Apply current measurements with their acquisition timestamp.
  runtime.profileScale = (result.words[0x30] & 0x38U) == 0x38U ? voltage : 0; // Preserve the native custom-profile eligibility check.
  if (!runtime.profileScale) { state->absorptionSettingV.set(NAN); state->floatSettingV.set(NAN); } // Clear settings that the device does not expose.
  runtime.coilKnown = result.coilKnown && static_cast<uint32_t>(millis() - result.coilMs) <= CONTROLLER_STALE_MS; // Do not turn a delayed coil response into fresh readback.
  runtime.coilMs = runtime.coilKnown ? result.coilMs : 0; runtime.error = result.coilError; // Preserve actual readback timing and its own failure message.
  if (runtime.coilKnown) { runtime.disconnected = result.coilValue; observeAdditionalSolarControl(record->id, !runtime.disconnected); } // Apply only a real current coil observation.
  state->controlOnline = runtime.coilKnown; state->health = state->faultBits ? DeviceHealth::FAULTED : DeviceHealth::ONLINE; // Keep telemetry health independent of an unavailable coil read.
}
static void serviceAdditionalTriStars() {
  for (auto current=additionalTriStars.begin(); current!=additionalTriStars.end();) {
    const ModularDeviceRecord *record=findModularDevice(current->id.c_str());
    const bool sameModel=record && record->used && record->family==ModularDeviceFamily::MORNINGSTAR &&
        !strcmp(record->type,"TriStar60");
    const bool sameConfiguredPath=sameModel && record->transport==ModularDeviceTransport::ETHERNET &&
        current->peer==record->address;
    if (sameConfiguredPath && record->enabled && controllerConfig.chargerServiceEnabled) { ++current; continue; }
    if (!record || sameModel) {
      ControllerState *state=findController(current->id.c_str());
      if (state) {
        state->enabled=record ? record->enabled : false;
        clearAdditionalTriStarMeasurements(state);
      }
    }
    current=additionalTriStars.erase(current);
  }
  if (!wifiOnline && !ethernetOnline) return;
  static size_t nextRecord=0;
  for (size_t attempt=0;attempt<modularDevices.size();++attempt) {
    const auto &record=modularDevices[(nextRecord++)%modularDevices.size()];
    if (!record.used || !record.enabled || record.family!=ModularDeviceFamily::MORNINGSTAR ||
        strcmp(record.type,"TriStar60") || record.transport!=ModularDeviceTransport::ETHERNET ||
        !controllerConfig.chargerServiceEnabled) continue;
    auto &runtime=additionalTriStar(record);
    const uint32_t now = millis();
    if (!triStarPollDue(now, runtime.polledMs, runtime.pollIntervalMs)) {
      if (runtime.profileScale > 0 && (!runtime.profileAttemptMs || now - runtime.profileAttemptMs >= 60000UL)) { // Keep the existing optional profile cadence.
        if (morningstarPollTask) { if (enqueueMorningstarPoll(record, MorningstarPollKind::TRI_PROFILE)) runtime.profileAttemptMs = now; return; } // Retry a busy handoff without marking an unqueued profile attempt.
        runtime.profileAttemptMs = now; // Preserve the synchronous fallback cadence.
        uint16_t words[2]; String error;
        ControllerState *state = findController(record.id);
        if (state && modbusReadHolding(record.address,502,1,0xe000,2,words,error)) {
          state->absorptionSettingV.set(signedScaled(words[0],runtime.profileScale,15));
          state->floatSettingV.set(signedScaled(words[1],runtime.profileScale,15));
        }
        return;
      }
      continue;
    }
    if (morningstarPollTask) { // Run normal Ethernet telemetry away from the shared state lock when the owner is available.
      if (enqueueMorningstarPoll(record, MorningstarPollKind::TRI_SAMPLE)) { runtime.polledMs = now; runtime.pollIntervalMs = TRISTAR60_POLL_MS; } // Advance cadence only for an accepted request.
      return; // Let a busy worker finish without performing a competing synchronous read.
    } // Keep the original synchronous polling path below if startup allocation failed.
    runtime.polledMs = now;
    runtime.pollIntervalMs = TRISTAR60_POLL_MS;
    ControllerState *state=findController(record.id); if (!state) continue;
    uint16_t registers[71]={}; String error;
    if (!modbusReadHolding(record.address,502,1,0,71,registers,error)) {
      runtime.error=error; runtime.coilKnown=false;
      runtime.polledMs = millis();
      runtime.pollIntervalMs = TRISTAR60_READ_RETRY_MS;
      state->health=DeviceHealth::OFFLINE; state->controlOnline=false; return;
    }
    const float voltage=registers[0]+registers[1]/65536.0f,current=registers[2]+registers[3]/65536.0f;
    if (voltage<1 || current<1) { runtime.error="Invalid engineering scale"; state->controlOnline=false; state->health=DeviceHealth::FAULTED; return; }
    decodeTriStarMeasurements(state,registers,voltage,current);
    runtime.profileScale = (registers[0x30] & 0x38U) == 0x38U ? voltage : 0;
    if (!runtime.profileScale) { state->absorptionSettingV.set(NAN); state->floatSettingV.set(NAN); }
    runtime.coilKnown=modbusReadCoils(record.address,502,1,2,1,&runtime.disconnected,error);
    runtime.coilMs=runtime.coilKnown?millis():0; runtime.error=error;
    if(runtime.coilKnown) observeAdditionalSolarControl(record.id,!runtime.disconnected);
    state->controlOnline=runtime.coilKnown; state->health=state->faultBits?DeviceHealth::FAULTED:DeviceHealth::ONLINE;
    return; // At most one additional peer per service pass.
  }
}
bool additionalTriStarChargingEnabled(const char *id,bool &enabled) {
  const ModularDeviceRecord *record=findModularDevice(id);
  if(!record || !record->used || !record->enabled || !controllerConfig.chargerServiceEnabled ||
      record->family!=ModularDeviceFamily::MORNINGSTAR || strcmp(record->type,"TriStar60") ||
      record->transport!=ModularDeviceTransport::ETHERNET) return false;
  for(const auto &runtime : additionalTriStars) if(runtime.id==id && runtime.peer==record->address && runtime.coilKnown && runtime.coilMs && millis()-runtime.coilMs<=CONTROLLER_STALE_MS) {
    enabled=!runtime.disconnected; return true;
  }
  return false;
}
static bool setAdditionalTriStarChargeEnabled(const ModularDeviceRecord &record, bool enabled, String &readback) {
  if (!record.used || !record.enabled || !controllerConfig.chargerServiceEnabled ||
      record.family!=ModularDeviceFamily::MORNINGSTAR || strcmp(record.type,"TriStar60") ||
      record.transport!=ModularDeviceTransport::ETHERNET) {
    readback="Configured TriStar Ethernet transport is unavailable or disabled";
    return false;
  }
  ModbusTcpOwnerGuard transport(true, true); if (!transport) { readback = "Charger communication is busy"; return false; } // Give control priority and keep write and verification together without blocking indefinitely.
  if (morningstarPollTask) serviceMorningstarPollResult(); // Apply an already completed current reading before checking control readiness.
  invalidateMorningstarPolls(); // Retire any measurement begun before this control transaction.
  const ControllerState *stateAfterDrain=findController(record.id); // Resolve controller state again after result application may grow its runtime vector.
  if(!stateAfterDrain || !stateAfterDrain->lastSeenMs || millis()-stateAfterDrain->lastSeenMs>CONTROLLER_STALE_MS) { readback="Fresh telemetry from this configured charger is required"; return false; } // Recheck freshness after draining the completed result.
  auto &runtime=additionalTriStar(record); runtime.coilKnown=false; // Acquire the vector reference only after all result-driven growth is complete.
  if (!record.enabled || !modbusWriteCoil(record.address,502,1,2,!enabled,readback)) return false;
  runtime.coilKnown=modbusReadCoils(record.address,502,1,2,1,&runtime.disconnected,readback);
  runtime.coilMs=runtime.coilKnown?millis():0;
  if (!runtime.coilKnown || runtime.disconnected==enabled) { if (!readback.length()) readback="Charge-disconnect readback mismatch"; return false; }
  readback="Charge-disconnect write acknowledged and readback matched"; return true;
}

void beginInstalledChargers() { // Prepare configured charger transports and the optional detached Ethernet owner.
  constexpr uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT; constexpr size_t stackBytes = 8192, reserveBytes = 32768; // Keep the worker stack internal and leave working memory for the radio and controls.
  if (prepareModbusTcpOwner() && heap_caps_get_free_size(caps) >= stackBytes + reserveBytes && heap_caps_get_largest_free_block(caps) >= stackBytes) { // Do not create a concurrent reader without transport ownership and measured memory headroom.
    morningstarPollMutex = xSemaphoreCreateMutex(); // Allocate the bounded request/result handoff.
    if (morningstarPollMutex && xTaskCreatePinnedToCoreWithCaps(morningstarEthernetPollWorker, "morningstar_tcp", stackBytes, nullptr, 1, &morningstarPollTask, 0, caps) != pdPASS) morningstarPollTask = nullptr; // Keep network waits outside the state owner when the worker starts successfully.
    if (!morningstarPollTask && morningstarPollMutex) { vSemaphoreDelete(morningstarPollMutex); morningstarPollMutex = nullptr; } // Return the unused handoff allocation when startup fails.
  } // Leave the original synchronous polling and controls active on any allocation failure.
  for (const auto &record : modularDevices) {
    ControllerState *state = record.enabled ? findController(record.id) : nullptr;
    if (state) { state->health = DeviceHealth::OFFLINE; state->controlOnline = false; }
  }
  beginProStar40(); // Initialize configured ProStar and SunSaver paths.
}

void serviceInstalledChargers() { // Poll every configured Morningstar model while preserving its state ownership.
  if (morningstarPollTask) serviceMorningstarAutomaticResult(); // Apply completed control readback before ordinary polling or policy runs.
  if (morningstarPollTask) serviceMorningstarPollResult(); // Apply a completed detached response before either family queues its next request.
  if (morningstarPollTask && morningstarPreferProStar) { serviceProStar40(); serviceAdditionalTriStars(); } // Give ProStar first opportunity after TriStar completes.
  else { serviceAdditionalTriStars(); serviceProStar40(); } // Preserve the original order without a worker and alternate after ProStar completes.
}

static bool setInstalledChargerChargeEnabledTransport(const char *id, bool enabled, String &readback) {
  invalidateDirectControllerConfirmation(id); // Manual/safety writes must not leave an older automation decision cached.
  const ModularDeviceRecord *record=findModularDevice(id);
  if (record && !strcmp(record->type,"TriStar60") && record->transport==ModularDeviceTransport::ETHERNET) return setAdditionalTriStarChargeEnabled(*record,enabled,readback);
  if (record && record->family==ModularDeviceFamily::VICTRON_SMARTSOLAR) return setSmartSolar30ChargeEnabled(id,enabled,readback);
  if (record && !strcmp(record->type,"ProStar40")) return setProStar40ChargeEnabledFor(id,enabled,readback);
  if (record && !strcmp(record->type,"SunSaverMPPT") && record->transport==ModularDeviceTransport::USB) return setSunSaverMpptChargeEnabledFor(id,enabled,readback);
  readback = "Unknown configured charger target";
  return false;

}

// Retain the last actual command transaction by configured instance, independent of automation slots.
struct ChargerCommandEvidence {
  String id, peer, message;
  uint32_t completedMs=0;
  bool requestedOn=false, confirmed=false;
};
static std::vector<ChargerCommandEvidence> chargerCommandEvidence;
static String chargerCommandPeer(const ModularDeviceRecord &record) { return String(record.address)+"|"+record.serial; }
bool getChargerCommandEvidence(const char *id,bool &requestedOn,bool &confirmed,uint32_t &completedMs,String &message) {
  const auto *record=findModularDevice(id);
  if (!record) return false;
  for(const auto &evidence : chargerCommandEvidence) if(evidence.id==id && evidence.peer==chargerCommandPeer(*record)) {
    requestedOn=evidence.requestedOn; confirmed=evidence.confirmed; completedMs=evidence.completedMs; message=evidence.message; return true;
  }
  return false;
}
static void recordChargerCommand(const ModularDeviceRecord &record,const char *id,bool enabled,bool confirmed,const String &readback) { // Record only this exact instance and its real transaction outcome.
  auto found=std::find_if(chargerCommandEvidence.begin(),chargerCommandEvidence.end(),[&](const ChargerCommandEvidence &item){return item.id==id;});
  if(found==chargerCommandEvidence.end()) { chargerCommandEvidence.emplace_back(); found=chargerCommandEvidence.end()-1; found->id=id; }
  found->peer=chargerCommandPeer(record); found->requestedOn=enabled; found->confirmed=confirmed; found->completedMs=millis(); found->message=readback;
} // Preserve the latest result for Controls and Health.
bool setInstalledChargerChargeEnabled(const char *id,bool enabled,String &readback) {
  const auto *record=id?findModularDevice(id):nullptr;
  if (!record || !findController(id)) { readback="Charger is not configured"; return false; }
  if (enabled && (!record->enabled || record->controlMode < 0 || findController(id)->safetyInhibited || batteryChargeProtectionLatched())) { readback="Charging held off"; return false; } // Check ownership immediately before a direct start.
  if (enabled && batteryChargeVoltageBlocked()) { readback="Charging paused by battery voltage"; return false; }
  cancelAutomaticMorningstar(id); // A newer manual or safety transaction supersedes an older automatic request.
  const bool confirmed=setInstalledChargerChargeEnabledTransport(id,enabled,readback);
  recordChargerCommand(*record,id,enabled,confirmed,readback); // Keep direct and automatic evidence on the same surface.
  return confirmed;
}


/*
 * Morningstar UMC-1 FTDI USB transport.
 *
 * The UMC-1 is a USB serial bridge to a Morningstar controller's Modbus RTU interface.
 * The shared USB-host implementation owns FTDI enumeration and supplies
 * per-controller link and transfer hooks. This module owns protocol framing,
 * distinct ProStar40 and SunSaverMPPT register maps, freshness, and the verified
 * charge-control surface. Ordinary polling is read-only; charge enable/disable
 * uses the verified disconnect-coil path. The separate serviceChargerVoltageEdit
 * flow in State_Control.ino may write absorption/float profile values only after
 * charger identity, range, expected-value and readback checks.
 *
 * Commissioned serial settings: 9600 baud, 8 data bits, no parity, 2 stop
 * bits, Modbus unit 1. The adapter must reject non-FTDI devices and remove any
 * FTDI modem-status bytes before handing the RTU response to this module.
 */

/* Morningstar USB role and transaction state. The generic USB owner supplies
 * descriptor snapshots and callback dispatch; this module owns only
 * Morningstar identity matching and Modbus RTU response capture. */
struct ProStar40UsbRole { char controllerId[24] = {}; };
static std::array<ProStar40UsbRole, USB_HOST_SLOT_COUNT> proStar40UsbRoles{};
static std::array<uint8_t, 255> proStar40UsbResponse{};
static size_t proStar40UsbResponseLength = 0;
static uint32_t proStar40UsbLastByteMs = 0;
static portMUX_TYPE proStar40UsbMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t proStar40UsbGeneration = 0;
static uint32_t proStar40UsbTransactionGeneration = 0;
static int8_t proStar40UsbTransactionSlot = -1;
static bool proStar40UsbTransactionActive = false;
static bool proStar40UsbTransactionSafetyStop = false;

static size_t configuredProStar40UsbCount() {
  size_t count = 0;
  for (const auto &record : modularDevices)
    if (record.used && record.enabled && record.family == ModularDeviceFamily::MORNINGSTAR &&
        (!strcmp(record.type, "ProStar40") || !strcmp(record.type, "SunSaverMPPT")) &&
        record.transport == ModularDeviceTransport::USB && record.address[0]) ++count;
  return count;
}

static bool matchesConfiguredProStar40Identity(const char *controllerId, const String &product, const String &serial) {
  if (!controllerId || !controllerId[0]) return false;
  const ModularDeviceRecord *record = findModularDevice(controllerId);
  if (record) {
    if (!record->used || !record->enabled || record->family != ModularDeviceFamily::MORNINGSTAR ||
        (strcmp(record->type, "ProStar40") && strcmp(record->type, "SunSaverMPPT")) ||
        record->transport != ModularDeviceTransport::USB || !record->address[0] ||
        record->modbusUnitId < 1 || record->modbusUnitId > 247) return false;
    if (configuredProStar40UsbCount() > 1) {
      if (!serial.length() || !serial.equalsIgnoreCase(record->address)) return false;
      size_t matchingRecords = 0;
      for (const auto &candidate : modularDevices)
        if (candidate.used && candidate.enabled && candidate.family == ModularDeviceFamily::MORNINGSTAR &&
            (!strcmp(candidate.type, "ProStar40") || !strcmp(candidate.type, "SunSaverMPPT")) &&
            candidate.transport == ModularDeviceTransport::USB && candidate.address[0] &&
            serial.equalsIgnoreCase(candidate.address)) ++matchingRecords;
      return matchingRecords == 1;
    }
    return product.equalsIgnoreCase(record->address) || serial.equalsIgnoreCase(record->address);
  }
  return false;
}

static int8_t proStar40SlotForId(const char *controllerId) {
  if (!controllerId || !controllerId[0]) return -1;
  for (size_t index = 0; index < proStar40UsbRoles.size(); ++index) {
    char assignedId[24] = {};
    portENTER_CRITICAL(&proStar40UsbMux);
    strlcpy(assignedId, proStar40UsbRoles[index].controllerId, sizeof(assignedId));
    portEXIT_CRITICAL(&proStar40UsbMux);
    if (strcmp(assignedId, controllerId)) continue;
    String product, serial; bool attached = false;
    if (usbPortSnapshot(static_cast<uint8_t>(index), product, serial, attached) && attached &&
        usbPortOnline(static_cast<uint8_t>(index)) && matchesConfiguredProStar40Identity(controllerId, product, serial))
      return static_cast<int8_t>(index);
  }
  return -1;
}

static bool identifyConfiguredProStar40(const String &product, const String &serial, char *controllerId, size_t capacity) {
  if (!controllerId || !capacity) return false;
  const bool multipleConfiguredAdapters = configuredProStar40UsbCount() > 1;
  const ModularDeviceRecord *matchedRecord = nullptr;
  size_t matchingRecords = 0;
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled || record.family != ModularDeviceFamily::MORNINGSTAR ||
        (strcmp(record.type, "ProStar40") && strcmp(record.type, "SunSaverMPPT")) ||
        record.transport != ModularDeviceTransport::USB || !record.address[0] ||
        record.modbusUnitId < 1 || record.modbusUnitId > 247 ||
        (multipleConfiguredAdapters ? (!serial.length() || !serial.equalsIgnoreCase(record.address)) :
          (!product.equalsIgnoreCase(record.address) && !serial.equalsIgnoreCase(record.address)))) continue;
    matchedRecord = &record;
    ++matchingRecords;
  }
  if (matchingRecords > 1) return false;
  if (!matchedRecord) return false;
  for (size_t index = 0; index < proStar40UsbRoles.size(); ++index) {
    char assignedId[24] = {};
    portENTER_CRITICAL(&proStar40UsbMux);
    strlcpy(assignedId, proStar40UsbRoles[index].controllerId, sizeof(assignedId));
    portEXIT_CRITICAL(&proStar40UsbMux);
    if (strcmp(assignedId, matchedRecord->id)) continue;
    String assignedProduct, assignedSerial; bool assignedAttached = false;
    if (usbPortSnapshot(static_cast<uint8_t>(index), assignedProduct, assignedSerial, assignedAttached) && assignedAttached &&
        usbPortOnline(static_cast<uint8_t>(index)) && matchesConfiguredProStar40Identity(matchedRecord->id, assignedProduct, assignedSerial)) return false;
  }
  strlcpy(controllerId, matchedRecord->id, capacity);
  return true;
}

static void releaseAmbiguousMorningstarSlot(uint8_t slot) {
  if (slot >= proStar40UsbRoles.size()) return;
  char controllerId[24] = {};
  portENTER_CRITICAL(&proStar40UsbMux);
  strlcpy(controllerId, proStar40UsbRoles[slot].controllerId, sizeof(controllerId));
  proStar40UsbRoles[slot].controllerId[0] = '\0';
  if (proStar40UsbTransactionActive && proStar40UsbTransactionSlot == static_cast<int8_t>(slot)) {
    proStar40UsbResponseLength = 0; proStar40UsbTransactionActive = false;
    proStar40UsbTransactionSafetyStop = false; proStar40UsbTransactionSlot = -1; ++proStar40UsbGeneration;
  }
  portEXIT_CRITICAL(&proStar40UsbMux);
  if (controllerId[0]) resetMorningstarUsbDeviceState(controllerId);
}

static bool invalidateAmbiguousMorningstarIdentity(uint8_t attachingSlot) {
  String candidateProduct, candidateSerial; bool candidateAttached = false;
  if (!usbPortSnapshot(attachingSlot, candidateProduct, candidateSerial, candidateAttached) || !candidateAttached) return false;
  for (size_t index = 0; index < proStar40UsbRoles.size(); ++index) {
    if (index == attachingSlot) continue;
    char assignedId[24] = {};
    portENTER_CRITICAL(&proStar40UsbMux);
    strlcpy(assignedId, proStar40UsbRoles[index].controllerId, sizeof(assignedId));
    portEXIT_CRITICAL(&proStar40UsbMux);
    if (!assignedId[0]) continue;
    String priorProduct, priorSerial; bool priorAttached = false;
    if (!usbPortSnapshot(static_cast<uint8_t>(index), priorProduct, priorSerial, priorAttached) || !priorAttached) continue;
    const ModularDeviceRecord *record = findModularDevice(assignedId);
    const String configuredIdentity = record ? String(record->address) : String(controllerConfig.ProStar40UsbIdentity);
    const bool duplicateSerial = priorSerial.length() && candidateSerial.length() && priorSerial.equalsIgnoreCase(candidateSerial);
    const bool reusedGenericProduct = priorProduct.equalsIgnoreCase(candidateProduct) &&
        priorProduct.equalsIgnoreCase(configuredIdentity) && !priorSerial.equalsIgnoreCase(configuredIdentity);
    if (!duplicateSerial && !reusedGenericProduct) continue;
    releaseAmbiguousMorningstarSlot(static_cast<uint8_t>(index));
    return true;
  }
  return false;
}

uint32_t morningstarUsbAttached(uint8_t slot, const char *productText, const char *serialText) {
  if (slot >= proStar40UsbRoles.size() || !productText) return 0;
  if (invalidateAmbiguousMorningstarIdentity(slot)) {
    logEvent("warning", "devices", "UMC-1 identity is ambiguous: duplicate cable serial or generic product descriptor; charger links remain offline");
    return 0;
  }
  char controllerId[24] = {};
  if (!identifyConfiguredProStar40(productText, serialText ? String(serialText) : String(), controllerId, sizeof(controllerId))) {
    logEvent("warning", "devices", String("Morningstar UMC-1 identity rejected; product=") + productText + ", serial=" + (serialText ? serialText : ""));
    return 0;
  }
  bool roleAvailable = false;
  portENTER_CRITICAL(&proStar40UsbMux);
  roleAvailable = !proStar40UsbRoles[slot].controllerId[0];
  if (roleAvailable) strlcpy(proStar40UsbRoles[slot].controllerId, controllerId, sizeof(proStar40UsbRoles[slot].controllerId));
  portEXIT_CRITICAL(&proStar40UsbMux);
  if (!roleAvailable) return 0;
  const ModularDeviceRecord *record = findModularDevice(controllerId);
  const uint8_t unitId = record ? record->modbusUnitId : 1;
  logEvent("info", controllerId, String(controllerId) + " configured UMC-1 identity accepted; Modbus unit " + String(static_cast<unsigned int>(unitId)) + " response pending");
  return 9600;
}

void morningstarUsbData(uint8_t slot, const uint8_t *data, size_t length) {
  if (slot >= proStar40UsbRoles.size() || !data || !length) return;
  char controllerId[24] = {};
  bool transactionActiveForSlot = false;
  bool transactionSafetyStop = false;
  uint32_t transactionGeneration = 0;
  portENTER_CRITICAL(&proStar40UsbMux);
  strlcpy(controllerId, proStar40UsbRoles[slot].controllerId, sizeof(controllerId));
  transactionActiveForSlot = proStar40UsbTransactionActive && proStar40UsbTransactionSlot == static_cast<int8_t>(slot);
  transactionSafetyStop = proStar40UsbTransactionSafetyStop;
  transactionGeneration = proStar40UsbTransactionGeneration;
  portEXIT_CRITICAL(&proStar40UsbMux);
  if (!controllerId[0] || !transactionActiveForSlot) return;
  String product, serial; bool attached = false;
  if (!usbPortSnapshot(slot, product, serial, attached) || !attached) return;
  const bool currentIdentity = matchesConfiguredProStar40Identity(controllerId, product, serial);
  const ModularDeviceRecord *record = findModularDevice(controllerId);
  const bool roleEnabled = record ? record->enabled : !strcmp(controllerId, "ProStar40") && controllerConfig.ProStar40Enabled;
  if (!currentIdentity || !roleEnabled || (!controllerConfig.chargerServiceEnabled && !transactionSafetyStop)) return;
  portENTER_CRITICAL(&proStar40UsbMux);
  if (proStar40UsbTransactionActive && proStar40UsbTransactionSlot == static_cast<int8_t>(slot) &&
      proStar40UsbTransactionGeneration == transactionGeneration &&
      (controllerConfig.chargerServiceEnabled || proStar40UsbTransactionSafetyStop) &&
      !strcmp(proStar40UsbRoles[slot].controllerId, controllerId)) {
    const size_t available = proStar40UsbResponse.size() - proStar40UsbResponseLength;
    const size_t copied = min(available, length);
    memcpy(proStar40UsbResponse.data() + proStar40UsbResponseLength, data, copied);
    proStar40UsbResponseLength += copied;
    proStar40UsbLastByteMs = millis();
  }
  portEXIT_CRITICAL(&proStar40UsbMux);
}

void morningstarUsbDetached(uint8_t slot, const char *, const char *) {
  if (slot >= proStar40UsbRoles.size()) return;
  char controllerId[24] = {};
  portENTER_CRITICAL(&proStar40UsbMux);
  strlcpy(controllerId, proStar40UsbRoles[slot].controllerId, sizeof(controllerId));
  proStar40UsbRoles[slot].controllerId[0] = '\0';
  if (proStar40UsbTransactionActive && proStar40UsbTransactionSlot == static_cast<int8_t>(slot)) {
    proStar40UsbResponseLength = 0; proStar40UsbTransactionActive = false;
    proStar40UsbTransactionSafetyStop = false; proStar40UsbTransactionSlot = -1; ++proStar40UsbGeneration;
  }
  portEXIT_CRITICAL(&proStar40UsbMux);
  if (controllerId[0]) resetMorningstarUsbDeviceState(controllerId);
}

bool morningstarUsbLinkAvailableFor(const char *controllerId) {
  if (proStar40SlotForId(controllerId) < 0) return false;
  const ModularDeviceRecord *record = findModularDevice(controllerId);
  if (record) return record->used && record->enabled && record->family == ModularDeviceFamily::MORNINGSTAR &&
      (!strcmp(record->type, "ProStar40") || !strcmp(record->type, "SunSaverMPPT")) && record->transport == ModularDeviceTransport::USB &&
      record->modbusUnitId >= 1 && record->modbusUnitId <= 247;
  return controllerId && !strcmp(controllerId, "ProStar40") && controllerConfig.ProStar40Enabled;
}


static uint16_t morningstarUsbRequestCrc16(const uint8_t *data, size_t length) {
  uint16_t crc = 0xFFFF;
  for (size_t index = 0; index < length; ++index) {
    crc ^= data[index];
    for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc & 1U) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001U) : static_cast<uint16_t>(crc >> 1);
  }
  return crc;
}

static bool morningstarUsbSafetyStopRequest(const char *controllerId, const uint8_t *request, size_t requestLength) {
  const ModularDeviceRecord *record = controllerId ? findModularDevice(controllerId) : nullptr;
  if (!record || !record->used || !record->enabled || record->family != ModularDeviceFamily::MORNINGSTAR ||
      (strcmp(record->type, "ProStar40") && strcmp(record->type, "SunSaverMPPT")) ||
      record->transport != ModularDeviceTransport::USB || record->modbusUnitId < 1 || record->modbusUnitId > 247 ||
      !request || requestLength != 8 || request[0] != record->modbusUnitId ||
      morningstarUsbRequestCrc16(request, 6) != static_cast<uint16_t>(request[6] | (static_cast<uint16_t>(request[7]) << 8))) return false;
  const bool chargeDisconnectOff = request[1] == 0x05 && request[2] == 0x00 && request[3] == 0x02 && request[4] == 0xFF && request[5] == 0x00;
  const bool matchingChargeDisconnectReadback = request[1] == 0x01 && request[2] == 0x00 && request[3] == 0x02 && request[4] == 0x00 && request[5] == 0x01;
  return chargeDisconnectOff || matchingChargeDisconnectReadback;
}

bool morningstarUsbModbusTransferFor(const char *controllerId, const uint8_t *request, size_t requestLength, uint8_t *response, size_t responseCapacity, size_t &responseLength, String &error, bool allowSafetyStopDuringPause) {
  responseLength = 0;
  const int8_t selectedSlot = proStar40SlotForId(controllerId);
  if (selectedSlot < 0 || !request || !requestLength || !response || !responseCapacity || !morningstarUsbLinkAvailableFor(controllerId)) {
    error = String(controllerId ? controllerId : "Morningstar") + " UMC-1 USB identity or bounded request is unavailable";
    return false;
  }
  const bool safetyStopTransaction = allowSafetyStopDuringPause && !controllerConfig.chargerServiceEnabled && morningstarUsbSafetyStopRequest(controllerId, request, requestLength);
  if (!controllerConfig.chargerServiceEnabled && !safetyStopTransaction) { error = String(controllerId) + " UMC-1 polling is paused; only a charge-disable transaction is permitted"; return false; }
  const uint8_t slot = static_cast<uint8_t>(selectedSlot); uint32_t generation = 0;
  portENTER_CRITICAL(&proStar40UsbMux);
  if (proStar40UsbTransactionActive || strcmp(proStar40UsbRoles[slot].controllerId, controllerId) || (!controllerConfig.chargerServiceEnabled && !safetyStopTransaction)) {
    portEXIT_CRITICAL(&proStar40UsbMux); error = String(controllerId) + " UMC-1 Modbus transport is busy, paused, or changed"; return false;
  }
  generation = ++proStar40UsbGeneration; proStar40UsbTransactionGeneration = generation; proStar40UsbTransactionSlot = static_cast<int8_t>(slot);
  proStar40UsbResponseLength = 0; proStar40UsbLastByteMs = millis(); proStar40UsbTransactionSafetyStop = safetyStopTransaction; proStar40UsbTransactionActive = true;
  portEXIT_CRITICAL(&proStar40UsbMux);
  String product, serial; bool attached = false;
  if (!usbPortSnapshot(slot, product, serial, attached) || !attached || !matchesConfiguredProStar40Identity(controllerId, product, serial) ||
      !morningstarUsbLinkAvailableFor(controllerId) || !usbPortSend(slot, request, requestLength)) {
    portENTER_CRITICAL(&proStar40UsbMux);
    if (proStar40UsbTransactionGeneration == generation) { proStar40UsbTransactionActive = false; proStar40UsbTransactionSafetyStop = false; proStar40UsbTransactionSlot = -1; }
    portEXIT_CRITICAL(&proStar40UsbMux);
    error = String(controllerId) + " UMC-1 Modbus request could not be submitted";
    return false;
  }
  const uint32_t startedMs = millis();
  while (millis() - startedMs < 800UL) {
    serviceUsbCallbacks();
    size_t received = 0; uint32_t lastByte = 0; bool active = false;
    portENTER_CRITICAL(&proStar40UsbMux);
    active = proStar40UsbTransactionActive && proStar40UsbTransactionGeneration == generation;
    received = proStar40UsbResponseLength; lastByte = proStar40UsbLastByteMs;
    portEXIT_CRITICAL(&proStar40UsbMux);
    if (!active) break;
    if (received >= 5 && millis() - lastByte >= 10UL) break;
    delay(1);
  }
  portENTER_CRITICAL(&proStar40UsbMux);
  if (proStar40UsbTransactionGeneration == generation) {
    responseLength = min(responseCapacity, proStar40UsbResponseLength);
    if (responseLength) memcpy(response, proStar40UsbResponse.data(), responseLength);
    proStar40UsbTransactionActive = false; proStar40UsbTransactionSafetyStop = false; proStar40UsbTransactionSlot = -1;
  }
  portEXIT_CRITICAL(&proStar40UsbMux);
  if (!responseLength) { error = String(controllerId) + " UMC-1 Modbus response unavailable"; return false; }
  return true;
}

bool ProStar40UsbModbusTransferFor(const char *controllerId, const uint8_t *request, size_t requestLength, uint8_t *response, size_t responseCapacity, size_t &responseLength, String &error, bool allowSafetyStopDuringPause) {
  return morningstarUsbModbusTransferFor(controllerId, request, requestLength, response, responseCapacity, responseLength, error, allowSafetyStopDuringPause);
}

struct ProStarStopObservation { // A Stop write, operation and the separate disconnect coil have different meanings.
  uint32_t acknowledgedMs = 0, observedMs = 0; // Bind evidence to this connection and a subsequent complete poll.
  uint8_t readings = 0; // Require two distinct measurements following the successful write.
  void reset() { acknowledgedMs = observedMs = 0; readings = 0; } // Never reuse a prior device, mode or failed poll.
  void commanded(bool enable, bool coilSet, uint16_t stage, bool fault, uint32_t stamp) { // Called only after the write echo and its matching read.
    reset(); // Supersede the former request before collecting new evidence.
    if (!enable && !coilSet && stage == 2 && !fault) acknowledgedMs = stamp; // Some ProStars report Disconnect while the coil reads clear.
  } // End command capture.
  void sample(uint32_t stamp, uint32_t limit, bool valid, uint16_t stage, bool coilSet, uint32_t faults, float power, float charge, float input) { // Use independent, coherent register and coil reads.
    if (!acknowledgedMs) return; // Disconnected before a request is not proof that a stop worked.
    const uint32_t last = observedMs ? observedMs : acknowledgedMs; // Reject replayed samples and extended observation gaps.
    if (!valid || !stamp || stage != 2 || coilSet || faults || !(fabsf(power) < 0.5f && fabsf(charge) <= 0.05f && fabsf(input) <= 0.05f)) { reset(); return; } // Apply the same idle noise limits as the power display.
    if (static_cast<int32_t>(stamp - last) <= 0) return; // A reused status block is still a single reading.
    if (stamp - last > limit) { reset(); return; } // A long gap must be followed by a new verified command.
    observedMs = stamp; // Store acquisition time rather than the time of presentation.
    if (readings < 2) ++readings; // A valid subsequent sample refreshes the observation without overflow.
  } // End poll verification.
  bool active(uint32_t now, uint32_t limit) const { return readings == 2 && now - observedMs <= limit; } // Only fresh evidence can suppress a repeated normal Stop.
}; // This observation never asserts an independent retained latch.

struct ProStar40RuntimeState {
  ProStarStopObservation stopObservation; // Store evidence separately for each commissioned charger.
  ProStarControlDiagnostic controlDiagnostic; // Keep exact command and subsequent poll observations for Health only.
  uint32_t profileAttemptMs = 0;
  float profileMultiplier = 0;
  uint32_t ethernetIdentityAttemptMs = 0;
  bool ethernetIdentityMatches = false;
  bool ethernetIdentityMismatch = false;
  char id[24] = {};
  uint32_t lastPollMs = 0;
  uint32_t nextAttemptMs = 0;
  uint32_t chargeReadbackMs = 0;
  uint32_t serviceGeneration = 0;
  uint16_t chargeStateAtReadback = UINT16_MAX; // Keep the operating state paired with the latest successful coil reading.
  uint16_t registerBlock[22] = {}; // Hold the first block until this polling cycle completes.
  uint16_t statusBlock[31] = {};
  bool unconfirmedStopDuringHighVoltage = false;
  uint8_t pollPhase = 0;
  uint32_t ethernetBatchSampleMs = 0; // Keep the oldest acquisition time while a detached multi-block sample is assembled.
  uint32_t ethernetBatchRegistryEpoch = 0, ethernetBatchNetworkEpoch = 0, ethernetBatchControlEpoch = 0; // Bind multi-block measurements and profiles to one unchanged ownership interval.
  bool wasOnline = false;
  bool chargeReadbackKnown = false;
  bool chargingEnabled = false;
};
static std::vector<ProStar40RuntimeState> proStar40RuntimeStates; // Keep polling and verified charge-state evidence independent for each stable controller ID.
String proStarControlDiagnosticsJson() { // Expose bounded ProStar protocol evidence through Health without changing controls or dashboard models.
  String output="["; bool first=true; const uint32_t now=millis(); // Record the command exchange independently from measured output.
  for (const auto &runtime : proStar40RuntimeStates) { // Keep each observation with its configured charger.
    const ModularDeviceRecord *record=findModularDevice(runtime.id); if (!record || !record->used || !record->enabled || strcmp(record->type,"ProStar40")) continue; // Keep each observation with its configured charger.
    const ProStarControlDiagnostic &d=runtime.controlDiagnostic; if (!first) output+=','; first=false; // Keep each observation with its configured charger.
    output += String("{\"id\":\"") + jsonEscape(String(runtime.id)) + "\",\"uptime_s\":" + String(now/1000UL) + // Keep each observation with its configured charger.
      ",\"identity\":" + (d.identityKnown ? String("\"")+jsonEscape(String(d.identity))+"\"" : String("null")) + // Expose only the escaped public product identity.
      ",\"command_count\":" + String(d.commandCount) + ",\"stop_count\":" + String(d.stopCount) + ",\"start_count\":" + String(d.startCount) + // Report completed attempts by direction.
      ",\"last_command_uptime_s\":" + (d.lastCommandMs ? String(d.lastCommandMs/1000UL) : String("null")) + // Expose controller-relative timing for the observation.
      ",\"fc05\":{\"attempted\":" + String(d.writeAttempted ? "true" : "false") + ",\"succeeded\":" + String(d.writeSucceeded ? "true" : "false") + // Record the command exchange independently from measured output.
      ",\"address\":" + String(d.writeAttempted ? d.writeAddress : 0) + ",\"value\":" + String(d.writeAttempted ? d.writeValue : 0) + // Preserve the requested register and wire value.
      ",\"echo_known\":" + String(d.writeEchoKnown ? "true" : "false") + ",\"echo_address\":" + String(d.writeEchoKnown ? d.echoAddress : 0) + ",\"echo_value\":" + String(d.writeEchoKnown ? d.echoValue : 0) + "}" + // Capture the observed acknowledgement separately from the command.
      ",\"same_session_fc01\":{\"attempted\":" + String(d.coilReadAttempted ? "true" : "false") + ",\"succeeded\":" + String(d.coilReadSucceeded ? "true" : "false") + // Retain the independent charge-disconnect read.
      ",\"value\":" + String(d.coilReadAttempted && d.coilReadSucceeded ? (d.coilValue ? 1 : 0) : -1) + ",\"uptime_s\":" + (d.commandCoilReadMs ? String(d.commandCoilReadMs/1000UL) : String("null")) + "}" + // Retain the independent charge-disconnect read.
      ",\"ordinary_poll\":{\"fc01_known\":" + String(d.ordinaryCoilKnown ? "true" : "false") + ",\"fc01_value\":" + String(d.ordinaryCoilKnown ? (d.ordinaryCoilValue ? 1 : 0) : -1) + // Retain the independent charge-disconnect read.
      ",\"output_register_w\":" + (d.ordinaryPollMs && isfinite(d.ordinaryPowerW) ? String(d.ordinaryPowerW, 4) : String("null")) + // Show raw output separately from delivered solar energy.
      ",\"charge_register_a\":" + (d.ordinaryPollMs && isfinite(d.ordinaryChargeA) ? String(d.ordinaryChargeA, 4) : String("null")) + // Original battery-side current from register 0x0010.
      ",\"array_register_a\":" + (d.ordinaryPollMs && isfinite(d.ordinaryArrayA) ? String(d.ordinaryArrayA, 4) : String("null")) + // Original panel-side current from register 0x0011.
      ",\"charge_state_0x0021\":" + String(d.ordinaryStage == UINT16_MAX ? -1 : d.ordinaryStage) + ",\"uptime_s\":" + (d.ordinaryPollMs ? String(d.ordinaryPollMs/1000UL) : String("null")) + "}"; // Report the measured charge state with its poll.
    output += "}"; // Record the command exchange independently from measured output.
  }
  return output+"]"; // Record the command exchange independently from measured output.
}
static uint32_t proStar40ServiceGeneration = 0; // Find removed configured IDs without retaining stale session records indefinitely.
static size_t proStar40ServiceCursor = 0; // Rotate one RTU request at a time across registered ProStar40 devices.

struct SunSaverMPPTRuntimeState { // Keep SunSaver polling and verified coil state separate from the ProStar40 register map.
  char id[24] = {};
  uint32_t lastPollMs = 0;
  uint32_t nextAttemptMs = 0;
  uint32_t chargeReadbackMs = 0;
  uint32_t serviceGeneration = 0;
  uint16_t registers[43] = {}; // Registers 0x0008 through 0x0032 from the official SunSaver MPPT map.
  uint8_t pollPhase = 0;
  bool wasOnline = false;
  bool chargeReadbackKnown = false;
  bool chargingEnabled = false;
};
static std::vector<SunSaverMPPTRuntimeState> sunSaverRuntimeStates; // Keep all exact-model SunSaver instances independent by stable ID.
static size_t sunSaverServiceCursor = 0;
static bool nextMorningstarUsbPollIsSunSaver = false; // Share one bounded UMC-1 request slot across both model-specific pollers.

struct PreparedMorningstarRuntime { // Own detached model-specific polling and command-evidence vectors.
  std::vector<AdditionalTriStarRuntime> triStars; // Reserve one network polling record per enabled TriStar.
  std::vector<ProStar40RuntimeState> proStars; // Reserve one ProStar polling record per enabled device.
  std::vector<SunSaverMPPTRuntimeState> sunSavers; // Reserve one SunSaver polling record per enabled device.
  std::vector<ChargerCommandEvidence> evidence; // Reserve command-evidence capacity for each enabled charger.
  bool captured = false; // Prevent moving live records more than once.
};
static bool preparedCharger(const ModularDeviceRecord &record) { return record.used && record.enabled && (record.family == ModularDeviceFamily::MORNINGSTAR || record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR); } // Match the common enabled charger inventory.
static bool preparedTriStar(const ModularDeviceRecord &record) { return preparedCharger(record) && record.family == ModularDeviceFamily::MORNINGSTAR && !strcmp(record.type, "TriStar60") && record.transport == ModularDeviceTransport::ETHERNET; } // Match the existing network TriStar polling path.
static bool preparedProStar(const ModularDeviceRecord &record) { return preparedCharger(record) && record.family == ModularDeviceFamily::MORNINGSTAR && !strcmp(record.type, "ProStar40") && morningstarTransportSupported(record.type, record.transport); } // Match the supported ProStar transport paths.
static bool preparedSunSaver(const ModularDeviceRecord &record) { return preparedCharger(record) && record.family == ModularDeviceFamily::MORNINGSTAR && !strcmp(record.type, "SunSaverMPPT") && morningstarTransportSupported(record.type, record.transport); } // Match the supported SunSaver transport path.
struct MorningstarPsramReserve { template <typename T> static bool reserve(std::vector<T> &values, size_t count) { // Keep the template inside a type so Arduino does not generate an invalid prototype.
  if (!count) return true; // An empty vector needs no allocation.
#if defined(CONFIG_SPIRAM_USE_MALLOC) && defined(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) // Require the commissioned external-memory allocation policy.
  const size_t minimum = static_cast<size_t>(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) / sizeof(T) + 1U, capacity = count > minimum ? count : minimum; // Make the allocation large enough to prefer PSRAM.
  if (capacity > values.max_size() || capacity > SIZE_MAX / sizeof(T) || heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < capacity * sizeof(T)) return false; // Reject overflow or insufficient external memory.
  try { values.reserve(capacity); } catch (const std::bad_alloc &) { return false; } // Leave every live polling vector unchanged when allocation fails.
  return values.data() && esp_ptr_external_ram(values.data()); // Refuse fallback into scarce internal network memory.
#else // Do not assume a different board core's allocation policy.
  return false; // Keep the existing runtime intact until PSRAM behavior is known.
#endif
} };
static bool assignPreparedText(String &target, const char *value) { // Populate a bounded existing identity before publication.
  if (!value) return false; const size_t length = strlen(value); if (length > UINT_MAX || !target.reserve(static_cast<unsigned>(length))) return false; // Refuse an unrepresentable or unavailable string allocation.
  target = value; return target.length() == length && !strcmp(target.c_str(), value); // Require the exact text after assignment.
}
PreparedMorningstarRuntime *prepareMorningstarRuntime(const ModularDeviceRecord *records, size_t count) { // Allocate all required polling records and evidence capacity.
  if (!records && count) return nullptr; // Reject an inconsistent proposed registry.
  void *memory = heap_caps_malloc(sizeof(PreparedMorningstarRuntime), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!memory) return nullptr; // Keep the detached owner outside internal network RAM.
  PreparedMorningstarRuntime *prepared = new (memory) PreparedMorningstarRuntime(); // Construct isolated empty vectors.
  size_t triCount = 0, proCount = 0, sunCount = 0, chargerCount = 0; // Count configured model-specific records and all command owners.
  for (size_t index = 0; index < count; ++index) { if (preparedCharger(records[index])) ++chargerCount; if (preparedTriStar(records[index])) ++triCount; if (preparedProStar(records[index])) ++proCount; if (preparedSunSaver(records[index])) ++sunCount; } // Count actual enabled configured devices only.
  if (!MorningstarPsramReserve::reserve(prepared->triStars, triCount) || !MorningstarPsramReserve::reserve(prepared->proStars, proCount) || !MorningstarPsramReserve::reserve(prepared->sunSavers, sunCount) || !MorningstarPsramReserve::reserve(prepared->evidence, chargerCount)) { destroyMorningstarRuntime(prepared); return nullptr; } // Reject the complete candidate if any required vector cannot be reserved.
  for (size_t index = 0; index < count; ++index) { // Create offline polling slots before any live swap.
    const ModularDeviceRecord &record = records[index]; // Read the next validated configured device.
    if (preparedTriStar(record)) { prepared->triStars.emplace_back(); AdditionalTriStarRuntime &runtime = prepared->triStars.back(); if (!assignPreparedText(runtime.id, record.id) || !assignPreparedText(runtime.peer, record.address)) { destroyMorningstarRuntime(prepared); return nullptr; } } // Prepare exact TriStar identity strings while allocations are still allowed.
    if (preparedProStar(record)) { prepared->proStars.emplace_back(); strlcpy(prepared->proStars.back().id, record.id, sizeof(prepared->proStars.back().id)); } // Prepare an offline ProStar polling identity.
    if (preparedSunSaver(record)) { prepared->sunSavers.emplace_back(); strlcpy(prepared->sunSavers.back().id, record.id, sizeof(prepared->sunSavers.back().id)); } // Prepare an offline SunSaver polling identity.
  }
  return prepared; // Return only a fully reserved candidate.
}
void captureMorningstarRuntime(PreparedMorningstarRuntime *prepared, const ModularDeviceRecord *records, size_t count) { // Move still-current protocol evidence while the caller holds the state mutex.
  if (!prepared || prepared->captured || (!records && count)) return; // Never move live records twice or accept an invalid registry.
  for (size_t index = 0; index < count; ++index) { // Check each proposed charger against the current physical identity.
    const ModularDeviceRecord &next = records[index]; if (!preparedCharger(next)) continue; // Ignore disabled and noncharger devices.
    const ModularDeviceRecord *old = findModularDevice(next.id); if (!old || !sameModularTransportIdentity(*old, next) || strcmp(old->role, next.role)) continue; // Discard evidence for replaced or repurposed equipment.
    if (preparedTriStar(next)) for (AdditionalTriStarRuntime &destination : prepared->triStars) if (destination.id == next.id) { for (AdditionalTriStarRuntime &source : additionalTriStars) if (source.id == next.id && source.peer == next.address) { destination = std::move(source); break; } break; } // Move unchanged TriStar polling state without allocating.
    if (preparedProStar(next)) for (ProStar40RuntimeState &destination : prepared->proStars) if (!strcmp(destination.id, next.id)) { for (const ProStar40RuntimeState &source : proStar40RuntimeStates) if (!strcmp(source.id, next.id)) { destination = source; break; } break; } // Preserve matching ProStar polling and verified readback.
    if (preparedSunSaver(next)) for (SunSaverMPPTRuntimeState &destination : prepared->sunSavers) if (!strcmp(destination.id, next.id)) { for (const SunSaverMPPTRuntimeState &source : sunSaverRuntimeStates) if (!strcmp(source.id, next.id)) { destination = source; break; } break; } // Preserve matching SunSaver polling and verified readback.
    for (ChargerCommandEvidence &source : chargerCommandEvidence) if (source.id == next.id) { // Preserve only evidence recorded for this exact current endpoint.
      const size_t addressBytes = strlen(next.address), serialBytes = strlen(next.serial); const char *peer = source.peer.c_str(); // Compare the existing evidence key without creating another String.
      if (source.peer.length() == addressBytes + 1U + serialBytes && !memcmp(peer, next.address, addressBytes) && peer[addressBytes] == '|' && !memcmp(peer + addressBytes + 1U, next.serial, serialBytes)) prepared->evidence.push_back(std::move(source)); // Move the original command and message only for the same transport identity.
      break; // Stable IDs are unique in the candidate registry.
    }
  }
  prepared->captured = true; // Prevent a later retry from moving the same live records again.
}
void swapMorningstarRuntime(PreparedMorningstarRuntime *prepared) { if (!prepared || !prepared->captured) return; additionalTriStars.swap(prepared->triStars); proStar40RuntimeStates.swap(prepared->proStars); sunSaverRuntimeStates.swap(prepared->sunSavers); chargerCommandEvidence.swap(prepared->evidence); } // Exchange all prepared protocol vectors under the state mutex.
void destroyMorningstarRuntime(PreparedMorningstarRuntime *prepared) { if (!prepared) return; prepared->~PreparedMorningstarRuntime(); mbedtls_platform_zeroize(prepared, sizeof(PreparedMorningstarRuntime)); heap_caps_free(prepared); } // Release old or cancelled detached protocol state.

/* The shared FTDI host owns these hooks. Keeping the boundary explicit lets
 * this protocol module compile and report a truthful unavailable state while
 * the UMC-1 cable is not physically connected. */
bool ProStar40UsbModbusTransferFor(const char *controllerId,
                                   const uint8_t *request,
                                size_t requestLength,
                                uint8_t *response,
                                size_t responseCapacity,
                                size_t &responseLength,
                                String &error,
                                bool allowSafetyStopDuringPause = false);

static ProStar40RuntimeState *proStar40RuntimeState(const char *controllerId, bool create) {
  if (!controllerId || !controllerId[0] || strlen(controllerId) >= sizeof(ProStar40RuntimeState{}.id)) return nullptr;
  for (auto &runtime : proStar40RuntimeStates) if (!strcmp(runtime.id, controllerId)) return &runtime;
  if (!create) return nullptr;
  proStar40RuntimeStates.emplace_back();
  ProStar40RuntimeState &runtime = proStar40RuntimeStates.back();
  strlcpy(runtime.id, controllerId, sizeof(runtime.id));
  return &runtime;
}

static const ModularDeviceRecord *configuredProStar40(const char *controllerId) {
  const ModularDeviceRecord *record = controllerId && controllerId[0] ? findModularDevice(controllerId) : nullptr;
  if (!record || !record->used || record->family != ModularDeviceFamily::MORNINGSTAR || strcmp(record->type, "ProStar40") ||
      (record->transport != ModularDeviceTransport::USB && record->transport != ModularDeviceTransport::ETHERNET) ||
      record->modbusUnitId < 1 || record->modbusUnitId > 247) return nullptr;
  return record;
}

static bool proStarLinkAvailable(const ModularDeviceRecord &record) {
  return record.transport == ModularDeviceTransport::ETHERNET ? ethernetOnline : morningstarUsbLinkAvailableFor(record.id);
}

static bool proStarEthernetEndpoint(const ModularDeviceRecord &record, IPAddress &host, uint16_t &port, String &error) {
  if (!ethernetOnline) { error = "Solstice Ethernet is unavailable"; return false; }
  if (!parseProStarEthernetEndpoint(record.address, host, port)) { error = "Invalid EMC-1 endpoint"; return false; }
  return true;
}

static SunSaverMPPTRuntimeState *sunSaverRuntimeState(const char *controllerId, bool create) {
  if (!controllerId || !controllerId[0] || strlen(controllerId) >= sizeof(SunSaverMPPTRuntimeState{}.id)) return nullptr;
  for (auto &runtime : sunSaverRuntimeStates) if (!strcmp(runtime.id, controllerId)) return &runtime;
  if (!create) return nullptr;
  sunSaverRuntimeStates.emplace_back();
  SunSaverMPPTRuntimeState &runtime = sunSaverRuntimeStates.back();
  strlcpy(runtime.id, controllerId, sizeof(runtime.id));
  return &runtime;
}

static bool configuredSunSaverMPPT(const char *controllerId, bool &enabled, uint8_t &unitId) {
  const ModularDeviceRecord *record = findModularDevice(controllerId);
  if (!record || !record->used || record->family != ModularDeviceFamily::MORNINGSTAR ||
      strcmp(record->type, "SunSaverMPPT") || record->transport != ModularDeviceTransport::USB ||
      record->modbusUnitId < 1 || record->modbusUnitId > 247) return false;
  enabled = record->enabled;
  unitId = record->modbusUnitId;
  return true;
}

static uint16_t ProStar40Crc16(const uint8_t *data, size_t length) {
  uint16_t crc = 0xFFFFU;
  for (size_t index = 0; index < length; ++index) {
    crc ^= data[index];
    for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc & 1U) ? (crc >> 1) ^ 0xA001U : crc >> 1;
  }
  return crc;
}

static bool MorningstarValidResponse(const uint8_t *response, size_t length,
                                     uint8_t unitId, uint8_t function, const char *model, String &error) {
  if (length < 5 || response[0] != unitId) {
    error = String(model) + " UMC-1 response has the wrong unit or length";
    return false;
  }
  const uint16_t receivedCrc = static_cast<uint16_t>(response[length - 2]) |
                               (static_cast<uint16_t>(response[length - 1]) << 8);
  if (ProStar40Crc16(response, length - 2) != receivedCrc) {
    error = String(model) + " UMC-1 Modbus CRC mismatch";
    return false;
  }
  if (response[1] == static_cast<uint8_t>(function | 0x80U)) {
    error = String(model) + " UMC-1 Modbus exception " + String(static_cast<unsigned int>(response[2]));
    return false;
  }
  if (response[1] != function) {
    error = String(model) + " UMC-1 response function mismatch";
    return false;
  }
  return true;
}

static bool ProStar40Transfer(const char *controllerId, const uint8_t *request, size_t requestLength,
                              uint8_t *response, size_t responseCapacity,
                              size_t &responseLength, String &error,
                              bool allowSafetyStopDuringPause = false) {
  if (!morningstarUsbLinkAvailableFor(controllerId)) {
    error = String(controllerId ? controllerId : "ProStar40") + " UMC-1 USB cable is not enumerated";
    responseLength = 0;
    return false;
  }
  return morningstarUsbModbusTransferFor(controllerId, request, requestLength, response,
                                         responseCapacity, responseLength, error,
                                         allowSafetyStopDuringPause);
}

static bool readProStar40Block(const char *controllerId, uint16_t address, uint16_t count,
                               uint16_t *values, String &error) {
  if (morningstarReplay) { // Replay one completed detached response through the original protocol state machine.
    const MorningstarPollResult &r = *morningstarReplay; // Inspect only the state-owned copied result.
    if (!controllerId || strcmp(controllerId, r.request.id) || r.request.kind != MorningstarPollKind::PRO_REGISTERS || r.request.address != address || r.request.count != count || !values) { error = "Detached ProStar response does not match the requested block"; return false; } // Refuse mismatched block identity.
    if (!r.success) { error = r.error; return false; } // Preserve the real protocol failure for the original caller.
    memcpy(values, r.words, count * sizeof(uint16_t)); return true; // Deliver only the exact completed register block.
  } // Preserve the ordinary synchronous implementation below for commands and fallback.
  if (!values || !count || count > 125) {
    error = String(controllerId ? controllerId : "ProStar40") + " UMC-1 read range is invalid";
    return false;
  }
  const ModularDeviceRecord *record = configuredProStar40(controllerId);
  if (!record || !record->enabled) { error = "ProStar Modbus device is unavailable or disabled"; return false; }
  const uint8_t unitId = record->modbusUnitId;
  if (record->transport == ModularDeviceTransport::ETHERNET) {
    IPAddress host;
    uint16_t port;
    return proStarEthernetEndpoint(*record, host, port, error) &&
        modbusReadHolding(host.toString().c_str(), port, unitId, address, count, values, error);
  }
  uint8_t request[8] = {unitId, 0x03, static_cast<uint8_t>(address >> 8),
                        static_cast<uint8_t>(address), static_cast<uint8_t>(count >> 8),
                        static_cast<uint8_t>(count), 0, 0};
  const uint16_t crc = ProStar40Crc16(request, 6);
  request[6] = static_cast<uint8_t>(crc);
  request[7] = static_cast<uint8_t>(crc >> 8);
  uint8_t response[255] = {};
  size_t responseLength = 0;
  if (!ProStar40Transfer(controllerId, request, sizeof(request), response, sizeof(response), responseLength, error) ||
      !MorningstarValidResponse(response, responseLength, unitId, 0x03, "ProStar40", error)) return false;
  const size_t expectedBytes = static_cast<size_t>(count) * 2;
  if (responseLength != expectedBytes + 5 || response[2] != expectedBytes) {
    error = "ProStar40 UMC-1 read byte count mismatch";
    return false;
  }
  for (uint16_t index = 0; index < count; ++index)
    values[index] = static_cast<uint16_t>(response[3 + index * 2] << 8) | response[4 + index * 2];
  return true;
}

static bool writeProStar40Coil(const char *controllerId, uint16_t address, bool on, String &error,
                               bool allowSafetyStopDuringPause = false) {
  const ModularDeviceRecord *record = configuredProStar40(controllerId);
  if (!record || !record->enabled) { error = "ProStar Modbus device is unavailable or disabled"; return false; }
  ProStar40RuntimeState *runtime = proStar40RuntimeState(controllerId, false); // Keep protocol facts with the configured charger session.
  if (runtime) { runtime->controlDiagnostic.writeAttempted=true; runtime->controlDiagnostic.writeSucceeded=false; runtime->controlDiagnostic.writeEchoKnown=false; runtime->controlDiagnostic.writeAddress=address; runtime->controlDiagnostic.writeValue=on ? 0xFF00 : 0x0000; } // Record the actual FC05 direction before transport I/O.
  const uint8_t unitId = record->modbusUnitId;
  if (record->transport == ModularDeviceTransport::ETHERNET) {
    IPAddress host;
    uint16_t port;
    uint16_t echoAddress=UINT16_MAX, echoValue=0; // Capture the observed acknowledgement separately from the command.
    const bool ok=proStarEthernetEndpoint(*record, host, port, error) && modbusWriteCoilObserved(host.toString().c_str(), port, unitId, address, on, echoAddress, echoValue, error); // Capture the observed acknowledgement separately from the command.
    if (runtime) { runtime->controlDiagnostic.writeSucceeded=ok; runtime->controlDiagnostic.writeEchoKnown=echoAddress!=UINT16_MAX; runtime->controlDiagnostic.echoAddress=echoAddress; runtime->controlDiagnostic.echoValue=echoValue; } // Preserve even a returned but mismatching FC05 echo.
    return ok; // Record the command exchange independently from measured output.
  }
  uint8_t request[8] = {unitId, 0x05, static_cast<uint8_t>(address >> 8),
                        static_cast<uint8_t>(address), static_cast<uint8_t>(on ? 0xFF : 0),
                        0, 0, 0};
  const uint16_t crc = ProStar40Crc16(request, 6);
  request[6] = static_cast<uint8_t>(crc);
  request[7] = static_cast<uint8_t>(crc >> 8);
  uint8_t response[32] = {};
  size_t responseLength = 0;
  const bool transferOk=ProStar40Transfer(controllerId, request, sizeof(request), response, sizeof(response), responseLength, error, // Record the command exchange independently from measured output.
                         allowSafetyStopDuringPause);
  if (runtime && transferOk && responseLength >= 6 && response[1] == 0x05) { runtime->controlDiagnostic.writeEchoKnown=true; runtime->controlDiagnostic.echoAddress=static_cast<uint16_t>(response[2] << 8) | response[3]; runtime->controlDiagnostic.echoValue=static_cast<uint16_t>(response[4] << 8) | response[5]; } // Capture returned RTU FC05 fields before echo comparison.
  if (!transferOk || // Record the command exchange independently from measured output.
      !MorningstarValidResponse(response, responseLength, unitId, 0x05, "ProStar40", error) || responseLength != 8 ||
      memcmp(request, response, 6) != 0) {
    if (!error.length()) error = String(controllerId ? controllerId : "ProStar40") + " UMC-1 charge command was not echoed";
    return false;
  }
  if (runtime) runtime->controlDiagnostic.writeSucceeded=true; // Mark the command successful only after exact RTU echo validation.
  return true;
}

static bool readProStar40Coil(const char *controllerId, uint16_t address, bool &on, String &error,
                              bool allowSafetyStopDuringPause = false) {
  if (morningstarReplay) { // Replay only the completed charge-state read selected by the state machine.
    const MorningstarPollResult &r = *morningstarReplay; // Use the copied response while state is owned.
    if (!controllerId || strcmp(controllerId, r.request.id) || r.request.kind != MorningstarPollKind::PRO_COIL || r.request.address != address) { error = "Detached ProStar response does not match the requested coil"; return false; } // Reject a response from any other operation.
    if (!r.success) { error = r.error; return false; } // Preserve the actual readback failure.
    on = r.coilValue; return true; // Return the real completed coil value without network I/O.
  } // Keep synchronous control readback unchanged below.
  const ModularDeviceRecord *record = configuredProStar40(controllerId);
  if (!record || !record->enabled) { error = "ProStar Modbus device is unavailable or disabled"; return false; }
  const uint8_t unitId = record->modbusUnitId;
  if (record->transport == ModularDeviceTransport::ETHERNET) {
    IPAddress host;
    uint16_t port;
    return proStarEthernetEndpoint(*record, host, port, error) &&
        modbusReadCoils(host.toString().c_str(), port, unitId, address, 1, &on, error);
  }
  uint8_t request[8] = {unitId, 0x01, static_cast<uint8_t>(address >> 8),
                        static_cast<uint8_t>(address), 0, 1, 0, 0};
  const uint16_t crc = ProStar40Crc16(request, 6);
  request[6] = static_cast<uint8_t>(crc);
  request[7] = static_cast<uint8_t>(crc >> 8);
  uint8_t response[32] = {};
  size_t responseLength = 0;
  if (!ProStar40Transfer(controllerId, request, sizeof(request), response, sizeof(response), responseLength, error,
                         allowSafetyStopDuringPause) ||
      !MorningstarValidResponse(response, responseLength, unitId, 0x01, "ProStar40", error) || responseLength != 6 ||
      response[2] != 1) {
    if (!error.length()) error = String(controllerId ? controllerId : "ProStar40") + " UMC-1 charge state readback was invalid";
    return false;
  }
  on = (response[3] & 0x01U) != 0;
  return true;
}

static bool readSunSaverBlock(const char *controllerId, uint8_t unitId, uint16_t address, uint16_t count, uint16_t *values, String &error) {
  if (!values || !count || count > 125) { error = "SunSaver MPPT UMC-1 read range is invalid"; return false; }
  uint8_t request[8] = {unitId, 0x04, static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address), static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count), 0, 0};
  const uint16_t crc = ProStar40Crc16(request, 6); request[6] = static_cast<uint8_t>(crc); request[7] = static_cast<uint8_t>(crc >> 8);
  uint8_t response[255] = {}; size_t responseLength = 0;
  if (!morningstarUsbModbusTransferFor(controllerId, request, sizeof(request), response, sizeof(response), responseLength, error) ||
      !MorningstarValidResponse(response, responseLength, unitId, 0x04, "SunSaver MPPT", error)) return false;
  const size_t expectedBytes = static_cast<size_t>(count) * 2;
  if (responseLength != expectedBytes + 5 || response[2] != expectedBytes) { error = "SunSaver MPPT UMC-1 read byte count mismatch"; return false; }
  for (uint16_t index = 0; index < count; ++index) values[index] = static_cast<uint16_t>(response[3 + index * 2] << 8) | response[4 + index * 2];
  return true;
}

static bool writeSunSaverChargeDisconnect(const char *controllerId, uint8_t unitId, bool disconnected, String &error,
                                          bool allowSafetyStopDuringPause = false) {
  // Official SunSaver MPPT coil 0x0002 is Charge disconnect; no profile or setpoint is written.
  uint8_t request[8] = {unitId, 0x05, 0x00, 0x02, static_cast<uint8_t>(disconnected ? 0xFF : 0), 0, 0, 0};
  const uint16_t crc = ProStar40Crc16(request, 6); request[6] = static_cast<uint8_t>(crc); request[7] = static_cast<uint8_t>(crc >> 8);
  uint8_t response[32] = {}; size_t responseLength = 0;
  if (!morningstarUsbModbusTransferFor(controllerId, request, sizeof(request), response, sizeof(response), responseLength, error,
                                       allowSafetyStopDuringPause) ||
      !MorningstarValidResponse(response, responseLength, unitId, 0x05, "SunSaver MPPT", error) ||
      responseLength != 8 || memcmp(request, response, 6) != 0) {
    if (!error.length()) error = "SunSaver MPPT charge-disconnect command was not echoed";
    return false;
  }
  return true;
}

static bool readSunSaverChargeDisconnect(const char *controllerId, uint8_t unitId, bool &disconnected, String &error,
                                         bool allowSafetyStopDuringPause = false) {
  uint8_t request[8] = {unitId, 0x01, 0x00, 0x02, 0, 1, 0, 0};
  const uint16_t crc = ProStar40Crc16(request, 6); request[6] = static_cast<uint8_t>(crc); request[7] = static_cast<uint8_t>(crc >> 8);
  uint8_t response[32] = {}; size_t responseLength = 0;
  if (!morningstarUsbModbusTransferFor(controllerId, request, sizeof(request), response, sizeof(response), responseLength, error,
                                       allowSafetyStopDuringPause) ||
      !MorningstarValidResponse(response, responseLength, unitId, 0x01, "SunSaver MPPT", error) ||
      responseLength != 6 || response[2] != 1) {
    if (!error.length()) error = "SunSaver MPPT charge-disconnect readback was invalid";
    return false;
  }
  disconnected = (response[3] & 0x01U) != 0;
  return true;
}

static ChargeStage SunSaverMPPTStage(uint16_t raw) { // Decode only the SunSaver MPPT state table from its official register map.
  switch (raw) {
    case 0: return ChargeStage::UNKNOWN; // START is not yet a named steady charge stage.
    case 1: case 2: case 3: return ChargeStage::OFF; // Night check, disconnect, or night.
    case 4: return ChargeStage::FAULT;
    case 5: return ChargeStage::BULK;
    case 6: return ChargeStage::ABSORPTION;
    case 7: return ChargeStage::FLOAT;
    case 8: return ChargeStage::EQUALIZE;
    default: return ChargeStage::UNKNOWN;
  }
}

static float SunSaverVoltage(uint16_t raw) { return static_cast<float>(raw) * 100.0f / 32768.0f; }
static float SunSaverCurrent(uint16_t raw) { return static_cast<float>(raw) * 79.16f / 32768.0f; }
static float SunSaverPower(uint16_t raw) { return static_cast<float>(raw) * 989.5f / 65536.0f; }

static void clearSunSaverMeasurements(ControllerState *state) {
  if (!state) return;
  state->pvVoltageV.set(NAN); state->pvCurrentA.set(NAN); state->pvPowerW.set(NAN);
  state->batteryVoltageV.set(NAN); state->chargeCurrentA.set(NAN); state->chargePowerW.set(NAN);
  state->controllerTemperatureC.set(NAN); state->dailyYieldKwh.set(NAN); state->maximumPowerTodayW.set(NAN);
}

static float ProStar40HalfToFloat(uint16_t value) {
  const uint32_t sign = static_cast<uint32_t>(value & 0x8000U) << 16;
  const uint32_t exponent = (value >> 10) & 0x1FU;
  const uint32_t mantissa = value & 0x03FFU;
  uint32_t bits = 0;
  if (!exponent) bits = sign;
  else if (exponent == 31U) bits = sign | 0x7F800000UL | (mantissa << 13);
  else {
    const int32_t adjustedExponent = static_cast<int32_t>(exponent) - 15 + 127;
    bits = sign | (static_cast<uint32_t>(adjustedExponent) << 23) | (mantissa << 13);
  }
  union { uint32_t u; float f; } result{bits};
  return result.f;
}

static ChargeStage ProStar40Stage(uint16_t raw) { // Decode the operating state from holding register 0x0021.
  switch (raw) { // Preserve the charger's explicit disconnect and low-light states.
    case 1: return ChargeStage::NIGHT_CHECK; // The charger is checking for usable sunlight.
    case 2: return ChargeStage::DISCONNECTED; // The charger reports disconnect independently of the remote-stop coil.
    case 3: return ChargeStage::NIGHT; // Darkness does not establish a remote stop.
    case 4: return ChargeStage::FAULT; // The controller reports a fault.
    case 5: return ChargeStage::BULK; // Maximum power point tracking is active.
    case 6: return ChargeStage::ABSORPTION; // The controller is holding the absorption target.
    case 7: return ChargeStage::FLOAT; // The controller is maintaining float voltage.
    case 8: return ChargeStage::EQUALIZE; // The controller reports equalization.
    case 9: case 10: return ChargeStage::ABSORPTION; // Preserve the existing presentation of slave and fixed operation.
    default: return ChargeStage::UNKNOWN; // A startup or reserved value has no established operating stage.
  }
}

// Remove only corroborated sub-watt sensor offset in a non-producing state.
// Preserve genuine low production and contradictory significant measurements for diagnosis.
struct ProStarDelivery { // Carry one result into the live measurements, logs and both daily totals.
  float watts, chargeA, arrayA; // Return the three channels together so their idle decision cannot diverge.
  static ProStarDelivery from(ChargeStage stage, float power, float chargeCurrent, float pvCurrent, float batteryVoltage, float pvVoltage) { // Use one validated pair of ProStar register blocks.
    const bool inactive = stage == ChargeStage::NIGHT || stage == ChargeStage::NIGHT_CHECK || stage == ChargeStage::DISCONNECTED; // Preserve real tapering and dawn production.
    const bool idleCurrents = fabsf(chargeCurrent) <= 0.05f && fabsf(pvCurrent) <= 0.05f; // Both sides must agree with the idle current window.
    const bool darkArray = fabsf(pvVoltage) < batteryVoltage && fabsf(pvVoltage * pvCurrent) < 0.5f; // Require independent evidence from the panel before extending the watt window.
    const bool idleWatts = fabsf(power) < 0.5f || (darkArray && fabsf(power) <= batteryVoltage * 0.05f); // Account for the same 50 mA offset at the measured battery voltage.
    if (inactive && idleCurrents && idleWatts) return {0.0f, 0.0f, 0.0f}; // A confirmed idle sample advances coverage without creating watt-hours or amp-hours.
    return {max(0.0f, power), chargeCurrent, pvCurrent}; // Keep real tapering, negative currents and conflicting readings available.
  } // End sample classification.
}; // Keep this conversion specific to the ProStar.

static void clearProStar40Measurements(ControllerState *state) {
  if (!state) return;
  state->absorptionSettingV.set(NAN); state->floatSettingV.set(NAN);
  state->pvVoltageV.set(NAN);
  state->pvCurrentA.set(NAN);
  state->pvPowerW.set(NAN);
  state->batteryVoltageV.set(NAN);
  state->chargeCurrentA.set(NAN);
  state->chargePowerW.set(NAN);
  state->controllerTemperatureC.set(NAN);
  state->dailyYieldKwh.set(NAN);
  state->maximumPowerTodayW.set(NAN);
}

static void invalidateProStar40(const char *controllerId, const String &reason, bool removed = false) {
  ControllerState *state = findController(controllerId);
  ProStar40RuntimeState *runtime = proStar40RuntimeState(controllerId, false);
  if (!state) return;
  state->controlOnline = false;
  if (removed) {
    state->enabled = false;
    state->health = DeviceHealth::OFFLINE;
    state->lastSeenMs = 0;
    clearProStar40Measurements(state);
    state->stage=ChargeStage::UNKNOWN; state->faultBits=0; state->alarmBits=0;
  } else if (!state->lastSeenMs || millis() - state->lastSeenMs > CONTROLLER_STALE_MS) {
    state->health = DeviceHealth::STALE;
    clearProStar40Measurements(state);
  }
  if (runtime) {
    if (runtime->wasOnline) logEvent("warning", controllerId, String(controllerId) + " disconnected: " + reason);
    runtime->wasOnline = false;
    runtime->unconfirmedStopDuringHighVoltage = false; // Allow a fresh safety request after recovery.
    runtime->stopObservation.reset(); // A lost charger cannot retain evidence of a stopped output.
    runtime->chargeReadbackKnown = false; // Await a fresh paired reply.
    runtime->pollPhase = 0;
    runtime->nextAttemptMs = millis() + 10000UL;
  }
}

static void invalidateSunSaverMPPT(const char *controllerId, const String &reason, bool removed = false) {
  ControllerState *state = findController(controllerId);
  SunSaverMPPTRuntimeState *runtime = sunSaverRuntimeState(controllerId, false);
  if (!state) return;
  state->controlOnline = false;
  if (removed) {
    state->enabled = false; state->health = DeviceHealth::OFFLINE; state->lastSeenMs = 0;
    clearSunSaverMeasurements(state);
    state->stage=ChargeStage::UNKNOWN; state->faultBits=0; state->alarmBits=0;
  } else if (!state->lastSeenMs || millis() - state->lastSeenMs > CONTROLLER_STALE_MS) {
    state->health = DeviceHealth::STALE;
    clearSunSaverMeasurements(state);
  }
  if (runtime) {
    if (runtime->wasOnline) logEvent("warning", controllerId, String("SunSaver MPPT disconnected: ") + reason);
    runtime->wasOnline = false; runtime->chargeReadbackKnown = false; runtime->pollPhase = 0;
    runtime->nextAttemptMs = millis() + 10000UL;
  }
}

static void serviceProStar40PollStep(const char *controllerId, ProStar40RuntimeState &runtime) {
  const ModularDeviceRecord *record = configuredProStar40(controllerId);
  if (!record) return;
  const bool ethernet = record->transport == ModularDeviceTransport::ETHERNET;
  if (ethernet && morningstarPollTask && !morningstarReplay) { // Queue the same next ProStar operation without holding state over network I/O.
    if ((runtime.pollPhase == 1 || runtime.pollPhase == 2 || runtime.pollPhase == 4) && (!runtime.ethernetBatchSampleMs || static_cast<uint32_t>(millis() - runtime.ethernetBatchSampleMs) > CONTROLLER_STALE_MS || runtime.ethernetBatchRegistryEpoch != morningstarRegistryEpoch() || runtime.ethernetBatchNetworkEpoch != morningstarNetworkEpoch() || runtime.ethernetBatchControlEpoch != morningstarControlEpoch)) { runtime.pollPhase = 0; runtime.nextAttemptMs = 0; return; } // Discard the first block if its ownership interval or freshness changed before the second read.
    MorningstarPollKind kind = MorningstarPollKind::PRO_REGISTERS; uint16_t address = 0, count = 0; // Keep the selected operation bounded and explicit.
    if (runtime.pollPhase == 0 && (!runtime.ethernetIdentityAttemptMs || millis() - runtime.ethernetIdentityAttemptMs >= 60000UL)) kind = MorningstarPollKind::PRO_IDENTITY; // Preserve periodic identity checks even after a mismatch.
    else if (runtime.ethernetIdentityMismatch) return; // Preserve the existing stop on a mismatched product between checks.
    else if (runtime.pollPhase == 0) { address = 0x0010; count = 22; } // Queue the existing telemetry block.
    else if (runtime.pollPhase == 1) { address = 0x002E; count = 31; } // Queue the existing status block.
    else if (runtime.pollPhase == 2) { kind = MorningstarPollKind::PRO_COIL; address = 0x0002; count = 1; } // Queue the existing charge-state read.
    else if (runtime.pollPhase == 3) { address = 0x0001; count = 1; } // Queue the existing profile multiplier read.
    else if (runtime.pollPhase == 4) { address = 0xe000; count = 2; } // Queue the existing custom-profile read.
    else { runtime.pollPhase = 0; return; } // Reset an invalid phase without inventing a response.
    if (enqueueMorningstarPoll(*record, kind, address, count) && !runtime.pollPhase) runtime.lastPollMs = millis(); // Advance the poll cadence only when phase zero was actually queued.
    return; // Let the original state machine run when the copied response arrives.
  } // Keep synchronous USB, commands and allocation-failure recovery below.
  if (ethernet && runtime.pollPhase == 0 &&
      (morningstarReplay ? morningstarReplay->request.kind == MorningstarPollKind::PRO_IDENTITY : (!runtime.ethernetIdentityAttemptMs || millis() - runtime.ethernetIdentityAttemptMs >= 60000UL))) { // Preserve the operation selected when the request was queued.
    String productCode, error;
    IPAddress host;
    uint16_t port;
    const bool identified = morningstarReplay ? (productCode = morningstarReplay->product, error = morningstarReplay->error, morningstarReplay->success) : // Reuse the copied result when the detached owner performed the identity read.
        proStarEthernetEndpoint(*record, host, port, error) && modbusReadProductCode(host.toString().c_str(), port, record->modbusUnitId, productCode, error); // Preserve the original synchronous path otherwise.
    runtime.ethernetIdentityAttemptMs = millis();
    runtime.controlDiagnostic.identityKnown=identified; if (identified) { strlcpy(runtime.controlDiagnostic.identity, productCode.c_str(), sizeof(runtime.controlDiagnostic.identity)); } // Retain only the public product identity from this verified session.
    runtime.ethernetIdentityMatches = identified && (productCode == "PS-MPPT-40" || productCode == "PS-MPPT-40M");
    if (identified && !runtime.ethernetIdentityMatches) {
      invalidateProStar40(controllerId, "EMC-1 returned a different controller product code");
      runtime.ethernetIdentityAttemptMs = millis();
      runtime.ethernetIdentityMismatch = true;
      return;
    }
    if (identified) runtime.ethernetIdentityMismatch = false;
    if (!identified) logEvent("warning", controllerId, String("EMC-1 identification unavailable: ") + error);
    return;
  }
  if (ethernet && runtime.ethernetIdentityMismatch) return;
  if (runtime.pollPhase == 3 || runtime.pollPhase == 4) {
    String error;
    uint16_t words[2] = {};
    if (runtime.pollPhase == 3) {
      runtime.profileMultiplier = readProStar40Block(controllerId, 0x0001, 1, words, error) ?
          ProStar40HalfToFloat(words[0]) : 0;
      runtime.pollPhase = (runtime.profileMultiplier == 1 || runtime.profileMultiplier == 2) ? 4 : 0;
    } else {
      ControllerState *state = findController(controllerId);
      if (state && readProStar40Block(controllerId, 0xe000, 2, words, error)) {
        state->absorptionSettingV.setAt(ProStar40HalfToFloat(words[0]) * runtime.profileMultiplier, morningstarProSampleMs ? morningstarProSampleMs : millis()); // Preserve the sample acquisition time.
        state->floatSettingV.setAt(ProStar40HalfToFloat(words[1]) * runtime.profileMultiplier, morningstarProSampleMs ? morningstarProSampleMs : millis()); // Preserve the sample acquisition time.
      }
      runtime.pollPhase = 0;
    }
    return;
  }
  if (runtime.pollPhase == 0) {
    String error;
    if (!readProStar40Block(controllerId, 0x0010, 22, runtime.registerBlock, error)) {
      runtime.pollPhase = 0;
      invalidateProStar40(controllerId, error);
      return;
    }
    runtime.ethernetBatchSampleMs = morningstarProSampleMs ? morningstarProSampleMs : millis(); // Date the state register on both Ethernet and USB.
    runtime.pollPhase = 1; // Proceed to the matching status block.
    return; // Read the next block on the next service pass.
  }
  if (runtime.pollPhase == 1) {
    String error;
    if (!readProStar40Block(controllerId, 0x002E, 31, runtime.statusBlock, error)) {
      runtime.pollPhase = 0;
      invalidateProStar40(controllerId, error);
      return;
    }
    ControllerState *state = findController(controllerId);
    if (!state) { runtime.pollPhase = 0; return; }
    const uint16_t *block = runtime.registerBlock;
    const uint16_t *status = runtime.statusBlock;
    const float batteryVoltage = ProStar40HalfToFloat(block[2]);
    const float chargeCurrent = ProStar40HalfToFloat(block[0]);
    const float pvVoltage = ProStar40HalfToFloat(block[3]);
    const float pvCurrent = ProStar40HalfToFloat(block[1]);
    const float outputPower = ProStar40HalfToFloat(status[14]);
    const float dailyChargeAh = ProStar40HalfToFloat(status[21]);
    const float maximumPower = ProStar40HalfToFloat(status[16]);
    if (!isfinite(batteryVoltage) || batteryVoltage < 5.0f || batteryVoltage > 20.0f ||
        !isfinite(chargeCurrent) || !isfinite(pvVoltage) || !isfinite(pvCurrent) ||
        !isfinite(outputPower)) {
      runtime.pollPhase = 0;
      invalidateProStar40(controllerId, "Invalid ProStar measurement");
      return;
    }
    // Use the controller's direct output register; only suppress corroborated idle offset.
    const ChargeStage stage = ProStar40Stage(block[17]);
    const auto delivered = ProStarDelivery::from(stage, outputPower, chargeCurrent, pvCurrent, batteryVoltage, pvVoltage); // Use the measured voltages from the same poll.
    const uint32_t telemetryMs = runtime.ethernetBatchSampleMs ? runtime.ethernetBatchSampleMs : millis(); // First block has its own acquisition time.
    state->batteryVoltageV.setAt(batteryVoltage, telemetryMs); // Preserve the sample acquisition time.
    state->chargeCurrentA.setAt(delivered.chargeA, telemetryMs); // Preserve the sample acquisition time.
    state->chargePowerW.setAt(delivered.watts, morningstarProSampleMs ? morningstarProSampleMs : millis()); // Preserve the sample acquisition time.
    state->pvVoltageV.setAt(pvVoltage, telemetryMs); // Preserve the sample acquisition time.
    state->pvCurrentA.setAt(delivered.arrayA, telemetryMs); // Preserve the sample acquisition time.
    state->pvPowerW.setAt(delivered.watts, morningstarProSampleMs ? morningstarProSampleMs : millis()); // Preserve the sample acquisition time.
    state->controllerTemperatureC.setAt(ProStar40HalfToFloat(block[10]), telemetryMs); // Preserve the sample acquisition time.
    state->dailyYieldKwh.setAt(isfinite(dailyChargeAh) && dailyChargeAh >= 0.0f ? dailyChargeAh * 12.8f / 1000.0f : NAN, morningstarProSampleMs ? morningstarProSampleMs : millis()); // Preserve the daily sample acquisition time.
    state->maximumPowerTodayW.setAt(isfinite(maximumPower) && maximumPower >= 0.0f ? maximumPower : NAN, morningstarProSampleMs ? morningstarProSampleMs : millis()); // Preserve the maximum-power sample acquisition time.
    state->stage = stage;
    if ((status[12] & 0x38U) != 0x38U) {
      state->absorptionSettingV.set(NAN); state->floatSettingV.set(NAN);
    }
    state->faultBits = static_cast<uint32_t>(block[18]) | (static_cast<uint32_t>(status[1]) << 16);
    if (!(block[18]&0x0008)) runtime.unconfirmedStopDuringHighVoltage=false;
    state->alarmBits = (static_cast<uint32_t>(status[10]) << 16) | status[11];
    if (morningstarProSampleMs) state->noteValidResponseAt(morningstarProSampleMs); else state->noteValidResponse(); // Keep the recorded response time tied to the acquired sample.
    state->controlOnline = ethernet ? runtime.ethernetIdentityMatches && runtime.chargeReadbackKnown : true;
    state->health = (state->faultBits || state->stage == ChargeStage::FAULT) ? DeviceHealth::FAULTED : DeviceHealth::ONLINE;
    if (!runtime.wasOnline) logEvent("info", controllerId, String(controllerId) + (ethernet ? " connected through EMC-1 Ethernet" : " connected through UMC-1 USB at 9600 8N2"));
    runtime.wasOnline = true;
    runtime.pollPhase = 2;
    return;
  }

  bool disconnected = false;
  String error;
  runtime.controlDiagnostic.ordinaryPollMs = millis(); runtime.controlDiagnostic.ordinaryCoilKnown = false; runtime.controlDiagnostic.ordinaryStage = runtime.registerBlock[17]; // Start a new ordinary-poll observation before the FC01 exchange. // Associate the raw stage with this control poll.
  runtime.controlDiagnostic.ordinaryPowerW = ProStar40HalfToFloat(runtime.statusBlock[14]); // Keep the register value even when delivered power is zero.
  runtime.controlDiagnostic.ordinaryChargeA = ProStar40HalfToFloat(runtime.registerBlock[0]); // Retain the original current for the stop check.
  runtime.controlDiagnostic.ordinaryArrayA = ProStar40HalfToFloat(runtime.registerBlock[1]); // Retain the corresponding array sample.
  if (readProStar40Coil(controllerId, 0x0002, disconnected, error)) {
    runtime.chargingEnabled = !disconnected; // Preserve the actual coil independently of the charger's stage.
    runtime.controlDiagnostic.ordinaryCoilKnown = true; runtime.controlDiagnostic.ordinaryCoilValue = disconnected; // Preserve the raw FC01 value from the subsequent ordinary poll.
    runtime.chargeStateAtReadback = runtime.registerBlock[17]; // Associate register 0x0021 with the coil from this same cycle.
    runtime.chargeReadbackMs = runtime.ethernetBatchSampleMs; // Bound freshness by the oldest reading, including on USB.
    runtime.chargeReadbackKnown = runtime.chargeReadbackMs && millis() - runtime.chargeReadbackMs <= CONTROLLER_STALE_MS; // Suppress an expired pair.
  } else {
    runtime.chargeReadbackKnown = false;
    logEvent("warning", controllerId, String("Charge state readback unavailable: ") + error);
  }
  if (ethernet) {
    if (ControllerState *state = findController(controllerId)) {
      state->controlOnline = runtime.ethernetIdentityMatches && runtime.chargeReadbackKnown;
    }
  }
  const ControllerState *observed = findController(controllerId); // Use the decoded state from the matching status block.
  const bool paired = observed && observed->controlOnline && runtime.chargeReadbackKnown && observed->chargeCurrentA.sampleMs == runtime.chargeReadbackMs; // Reject mixed-age samples.
  const float rawPower = runtime.controlDiagnostic.ordinaryPowerW; // Keep reverse or invalid output from being treated as a verified zero.
  const float observedPower = paired && rawPower >= 0.0f ? observed->chargePowerW.value : rawPower; // Only the matching poll may contribute its filtered delivered watts.
  runtime.stopObservation.sample(runtime.chargeReadbackMs, CONTROLLER_STALE_MS, paired, runtime.chargeStateAtReadback, disconnected, observed ? observed->faultBits : UINT32_MAX, // Bind to the exact coil reading.
      observedPower, runtime.controlDiagnostic.ordinaryChargeA, runtime.controlDiagnostic.ordinaryArrayA); // Require the raw measured watts and both currents. // Check both raw currents independently of the watt reading.
  const bool custom = (runtime.statusBlock[12] & 0x38U) == 0x38U;
  if (custom && (!ethernet || runtime.ethernetIdentityMatches) &&
      (!runtime.profileAttemptMs || millis() - runtime.profileAttemptMs >= 60000UL)) {
    runtime.profileAttemptMs = millis();
    runtime.pollPhase = 3;
  } else runtime.pollPhase = 0;
  runtime.nextAttemptMs = 0;
}
 
static void applyMorningstarProStarResult(const MorningstarPollResult &result) { // Replay a current detached response through the original ProStar handlers.
  ProStar40RuntimeState *runtime = proStar40RuntimeState(result.request.id, false); // Resolve current runtime only after registry validation.
  if (!runtime) return; // Never recreate a removed device from a delayed response.
  const uint8_t phase = runtime->pollPhase; // Remember which original state-machine branch should consume the response.
  const bool identity = phase == 0 && result.request.kind == MorningstarPollKind::PRO_IDENTITY; // Identify a product-code response.
  const bool first = phase == 0 && result.request.kind == MorningstarPollKind::PRO_REGISTERS && result.request.address == 0x0010 && result.request.count == 22; // Identify the first telemetry block.
  const bool second = phase == 1 && result.request.kind == MorningstarPollKind::PRO_REGISTERS && result.request.address == 0x002E && result.request.count == 31; // Identify the second telemetry block.
  const bool coil = phase == 2 && result.request.kind == MorningstarPollKind::PRO_COIL && result.request.address == 0x0002; // Identify the charge readback phase.
  const bool multiplier = phase == 3 && result.request.kind == MorningstarPollKind::PRO_REGISTERS && result.request.address == 0x0001 && result.request.count == 1; // Identify the optional multiplier phase.
  const bool profile = phase == 4 && result.request.kind == MorningstarPollKind::PRO_REGISTERS && result.request.address == 0xe000 && result.request.count == 2; // Identify the optional profile phase.
  if (!(identity || first || second || coil || multiplier || profile)) return; // Reject a response for a state machine that has already moved on.
  if ((second || coil || profile) && (!runtime->ethernetBatchSampleMs || static_cast<uint32_t>(millis() - runtime->ethernetBatchSampleMs) > CONTROLLER_STALE_MS || runtime->ethernetBatchRegistryEpoch != morningstarRegistryEpoch() || runtime->ethernetBatchNetworkEpoch != morningstarNetworkEpoch() || runtime->ethernetBatchControlEpoch != morningstarControlEpoch)) { runtime->pollPhase = 0; runtime->nextAttemptMs = 0; return; } // Never combine blocks across an expired or changed ownership interval.
  morningstarReplay = &result; morningstarProSampleMs = (second || profile) ? runtime->ethernetBatchSampleMs : result.completedMs; // Bind the original handlers to this copied response and its oldest sample time.
  serviceProStar40PollStep(result.request.id, *runtime); // Preserve the existing identity, fault, retry, profile and control-readback behavior.
  morningstarReplay = nullptr; morningstarProSampleMs = 0; // Retire the temporary replay before another state operation.
  if (result.success && ((first && runtime->pollPhase == 1) || (multiplier && runtime->pollPhase == 4))) { runtime->ethernetBatchSampleMs = result.completedMs; runtime->ethernetBatchRegistryEpoch = result.request.registryEpoch; runtime->ethernetBatchNetworkEpoch = result.request.networkEpoch; runtime->ethernetBatchControlEpoch = result.request.controlEpoch; } // Bind the first accepted block to its actual acquisition and ownership interval.
}

static void serviceSunSaverMPPTPollStep(const char *controllerId, SunSaverMPPTRuntimeState &runtime, uint8_t unitId) {
  if (runtime.pollPhase == 0) {
    String error;
    if (!readSunSaverBlock(controllerId, unitId, 0x0008, 43, runtime.registers, error)) {
      runtime.pollPhase = 0; invalidateSunSaverMPPT(controllerId, error); return;
    }
    const uint16_t *r = runtime.registers;
    const float batteryVoltage = SunSaverVoltage(r[0]);
    const float arrayVoltage = SunSaverVoltage(r[1]);
    const float chargeCurrent = SunSaverCurrent(r[3]);
    const float outputPower = SunSaverPower(r[31]);
    const int16_t heatsinkTemperature = static_cast<int16_t>(r[5]);
    if (!isfinite(batteryVoltage) || batteryVoltage < 5.0f || batteryVoltage > 60.0f ||
        !isfinite(arrayVoltage) || arrayVoltage < 0.0f || !isfinite(chargeCurrent) ||
        !isfinite(outputPower) || r[9] > 8 || heatsinkTemperature < -128 || heatsinkTemperature > 127) {
      runtime.pollPhase = 0; invalidateSunSaverMPPT(controllerId, "invalid SunSaver MPPT UMC-1 engineering value"); return;
    }
    ControllerState *state = findController(controllerId);
    if (!state) { runtime.pollPhase = 0; return; }
    state->batteryVoltageV.set(batteryVoltage);
    state->pvVoltageV.set(arrayVoltage); // Array voltage is direct; this map has no direct array current or instantaneous array watts.
    state->pvCurrentA.set(NAN); state->pvPowerW.set(NAN);
    state->chargeCurrentA.set(chargeCurrent);
    state->chargePowerW.set(max(0.0f, outputPower)); // Official Power_out is battery charge output power.
    state->controllerTemperatureC.set(static_cast<float>(heatsinkTemperature));
    state->dailyYieldKwh.set(NAN); // Ahc_daily is amp-hours and is not presented as energy without measured voltage integration.
    state->maximumPowerTodayW.set(NAN);
    state->stage = SunSaverMPPTStage(r[9]);
    state->faultBits = static_cast<uint32_t>(r[10]) | (static_cast<uint32_t>(r[19]) << 16);
    state->alarmBits = (static_cast<uint32_t>(r[27]) << 16) | r[28];
    state->noteValidResponse();
    state->controlOnline = true;
    state->health = (state->faultBits || state->stage == ChargeStage::FAULT) ? DeviceHealth::FAULTED : DeviceHealth::ONLINE;
    if (!runtime.wasOnline) logEvent("info", controllerId, "SunSaver MPPT connected through UMC-1 USB at 9600 8N2");
    runtime.wasOnline = true; runtime.pollPhase = 1;
    return;
  }

  bool disconnected = false; String error;
  if (readSunSaverChargeDisconnect(controllerId, unitId, disconnected, error)) {
    runtime.chargingEnabled = !disconnected; runtime.chargeReadbackKnown = true; runtime.chargeReadbackMs = millis();
  } else {
    runtime.chargeReadbackKnown = false;
    logEvent("warning", controllerId, String("SunSaver charge state readback unavailable: ") + error);
  }
  runtime.pollPhase = 0; runtime.nextAttemptMs = 0;
}

void beginProStar40() {
  proStar40RuntimeStates.clear();
  sunSaverRuntimeStates.clear();
  proStar40ServiceCursor = sunSaverServiceCursor = 0;
  nextMorningstarUsbPollIsSunSaver = false;
  ControllerState *state = nullptr;
  for (const auto &record : modularDevices) {
    if (!record.used || record.family != ModularDeviceFamily::MORNINGSTAR || !isMorningstarUsbType(record.type) ||
        !morningstarTransportSupported(record.type, record.transport)) continue;
    state = findController(record.id);
    if (state) { state->health = DeviceHealth::OFFLINE; state->controlOnline = false; }
  }
}

void serviceProStar40() {
  ++proStar40ServiceGeneration;
  auto prepareProStar40 = [&](const ModularDeviceRecord &record) {
    const char *controllerId = record.id;
    const bool configuredEnabled = record.enabled;
    ProStar40RuntimeState *runtime = proStar40RuntimeState(controllerId, true);
    ControllerState *state = findController(controllerId);
    if (!runtime || !state) return;
    runtime->serviceGeneration = proStar40ServiceGeneration;
    state->enabled = configuredEnabled;
    if (!controllerConfig.chargerServiceEnabled || !configuredEnabled) {
      runtime->pollPhase = 0;
      if (runtime->wasOnline || state->controlOnline) invalidateProStar40(controllerId, "ProStar40 charger service is disabled");
      else runtime->chargeReadbackKnown = false;
      return;
    }
    if (!proStarLinkAvailable(record)) {
      runtime->pollPhase = 0;
      runtime->ethernetIdentityAttemptMs = 0;
      runtime->ethernetIdentityMatches = false;
      runtime->ethernetIdentityMismatch = false;
      if (runtime->wasOnline || state->controlOnline) {
        invalidateProStar40(controllerId, record.transport == ModularDeviceTransport::ETHERNET ?
            "Solstice Ethernet is unavailable" : "configured UMC-1 USB cable is not connected");
      } else runtime->chargeReadbackKnown = false;
    }
  };
  auto prepareSunSaver = [&](const char *controllerId, bool configuredEnabled, uint8_t unitId) {
    SunSaverMPPTRuntimeState *runtime = sunSaverRuntimeState(controllerId, true);
    ControllerState *state = findController(controllerId);
    if (!runtime || !state) return;
    runtime->serviceGeneration = proStar40ServiceGeneration;
    state->enabled = configuredEnabled;
    if (!controllerConfig.chargerServiceEnabled || !configuredEnabled) {
      runtime->pollPhase = 0;
      if (runtime->wasOnline || state->controlOnline) invalidateSunSaverMPPT(controllerId, "SunSaver MPPT charger service is disabled");
      else runtime->chargeReadbackKnown = false;
      return;
    }
    if (unitId < 1 || unitId > 247 || !morningstarUsbLinkAvailableFor(controllerId)) {
      runtime->pollPhase = 0;
      if (runtime->wasOnline || state->controlOnline) invalidateSunSaverMPPT(controllerId, "configured UMC-1 identity or Modbus unit is unavailable");
      else runtime->chargeReadbackKnown = false;
    }
  };

  for (const auto &record : modularDevices) {
    if (!record.used || record.family != ModularDeviceFamily::MORNINGSTAR ||
        !morningstarTransportSupported(record.type, record.transport)) continue;
    if (!strcmp(record.type, "ProStar40")) {
      if (!record.enabled) {
        if (ControllerState *state=findController(record.id)) state->enabled=false;
        continue;
      }
      prepareProStar40(record);
    } else if (!strcmp(record.type, "SunSaverMPPT")) {
      if (!record.enabled) {
        if (ControllerState *state=findController(record.id)) state->enabled=false;
        continue;
      }
      prepareSunSaver(record.id, true, record.modbusUnitId);
    }
  }

  for (auto current = proStar40RuntimeStates.begin(); current != proStar40RuntimeStates.end();) {
    if (current->serviceGeneration == proStar40ServiceGeneration) { ++current; continue; }
    const char *removedId = current->id;
    invalidateProStar40(removedId, "device registration was removed", true);
    current = proStar40RuntimeStates.erase(current);
  }
  for (auto current = sunSaverRuntimeStates.begin(); current != sunSaverRuntimeStates.end();) {
    if (current->serviceGeneration == proStar40ServiceGeneration) { ++current; continue; }
    const char *removedId = current->id;
    invalidateSunSaverMPPT(removedId, "device registration was removed", true);
    current = sunSaverRuntimeStates.erase(current);
  }

  auto nextProStarPoll = [&]() -> ProStar40RuntimeState * {
    const size_t count = proStar40RuntimeStates.size();
    for (size_t checked = 0; checked < count; ++checked) {
      const size_t index = proStar40ServiceCursor++ % count;
      ProStar40RuntimeState &runtime = proStar40RuntimeStates[index];
      const ModularDeviceRecord *record = configuredProStar40(runtime.id);
      if (runtime.serviceGeneration != proStar40ServiceGeneration || !record || !record->enabled ||
          !controllerConfig.chargerServiceEnabled || !proStarLinkAvailable(*record)) continue;
      const uint32_t now = millis();
      if ((runtime.nextAttemptMs && static_cast<int32_t>(now - runtime.nextAttemptMs) < 0) ||
          (!runtime.pollPhase && now - runtime.lastPollMs < 2000UL)) continue;
      runtime.nextAttemptMs = 0;
      if (!runtime.pollPhase && (record->transport != ModularDeviceTransport::ETHERNET || !morningstarPollTask)) runtime.lastPollMs = now; // Detached phase-zero cadence advances only after its request is queued.
      return &runtime;
    }
    return nullptr;
  };
  auto nextSunSaverPoll = [&]() -> SunSaverMPPTRuntimeState * {
    const size_t count = sunSaverRuntimeStates.size();
    for (size_t checked = 0; checked < count; ++checked) {
      const size_t index = sunSaverServiceCursor++ % count;
      SunSaverMPPTRuntimeState &runtime = sunSaverRuntimeStates[index];
      bool enabled = false; uint8_t unitId = 0;
      if (runtime.serviceGeneration != proStar40ServiceGeneration || !configuredSunSaverMPPT(runtime.id, enabled, unitId) || !enabled ||
          !controllerConfig.chargerServiceEnabled || !morningstarUsbLinkAvailableFor(runtime.id)) continue;
      const uint32_t now = millis();
      if ((runtime.nextAttemptMs && static_cast<int32_t>(now - runtime.nextAttemptMs) < 0) || (!runtime.pollPhase && now - runtime.lastPollMs < 2000UL)) continue;
      if (!runtime.pollPhase) runtime.lastPollMs = now;
      return &runtime;
    }
    return nullptr;
  };

  // Service one ProStar or SunSaver transaction per pass to bound the response wait.
  if (nextMorningstarUsbPollIsSunSaver) {
    if (SunSaverMPPTRuntimeState *runtime = nextSunSaverPoll()) {
      bool enabled = false; uint8_t unitId = 1;
      if (configuredSunSaverMPPT(runtime->id, enabled, unitId)) serviceSunSaverMPPTPollStep(runtime->id, *runtime, unitId);
      nextMorningstarUsbPollIsSunSaver = false;
    } else if (ProStar40RuntimeState *runtime = nextProStarPoll()) {
      serviceProStar40PollStep(runtime->id, *runtime);
      nextMorningstarUsbPollIsSunSaver = true;
    }
  } else {
    if (ProStar40RuntimeState *runtime = nextProStarPoll()) {
      serviceProStar40PollStep(runtime->id, *runtime);
      nextMorningstarUsbPollIsSunSaver = true;
    } else if (SunSaverMPPTRuntimeState *runtime = nextSunSaverPoll()) {
      bool enabled = false; uint8_t unitId = 1;
      if (configuredSunSaverMPPT(runtime->id, enabled, unitId)) serviceSunSaverMPPTPollStep(runtime->id, *runtime, unitId);
      nextMorningstarUsbPollIsSunSaver = false;
    }
  }
}

bool proStarOutputStopped(const char *id) { // Report an observed stop separately from the hardware latch.
  const auto *record = configuredProStar40(id); // A removed or replaced device must lose its observation.
  if (!record || !record->enabled || !proStarLinkAvailable(*record)) return false; // Require the current route and identity.
  const auto *runtime = proStar40RuntimeState(id, false); // Never create state while reading a dashboard.
  const auto *state = findController(id); // Reject a changed stage as soon as the status phase arrives.
  return state && state->controlOnline && state->stage == ChargeStage::DISCONNECTED && !state->faultBits && // No fault may impersonate a remote stop.
         runtime && runtime->chargingEnabled && runtime->chargeReadbackKnown && runtime->chargeStateAtReadback == 2 && // A set coil remains independently verified.
         runtime->stopObservation.active(millis(), CONTROLLER_STALE_MS) && state->chargePowerW.fresh(CONTROLLER_STALE_MS) && // Retire stale evidence immediately.
         fabsf(state->chargePowerW.value) < 0.5f && state->chargeCurrentA.fresh(CONTROLLER_STALE_MS) && fabsf(state->chargeCurrentA.value) <= 0.05f && // Require measured idle output.
         state->pvCurrentA.fresh(CONTROLLER_STALE_MS) && fabsf(state->pvCurrentA.value) <= 0.05f; // Confirm the input current is also negligible.
} // Never substitute a command echo or a dark panel for an observed stop.

bool proStarChargeEnabled(const char *controllerId, bool &enabled, ChargeStage *sampledStage, int *disconnectCoil) { // Publish one acquisition to automation and Controls.
  enabled = false; // Unknown mode selects neither control.
  if (disconnectCoil) *disconnectCoil = -1; // Missing or expired data cannot establish the remote latch.
  const ModularDeviceRecord *record = configuredProStar40(controllerId); // Resolve the selected charger and transport.
  if (!record || !record->enabled || !proStarLinkAvailable(*record)) return false; // Require a connected configured device.
  const ProStar40RuntimeState *runtime = proStar40RuntimeState(controllerId, false); // Read the live session without creating one.
  if (!runtime || !runtime->chargeReadbackKnown || !runtime->chargeReadbackMs || millis() - runtime->chargeReadbackMs > CONTROLLER_STALE_MS) return false; // Expire the complete readback together.
  if (disconnectCoil) *disconnectCoil = runtime->chargingEnabled ? 0 : 1; // Expose the independent remote-stop latch.
  const uint16_t raw = runtime->chargeStateAtReadback; // The poll or command acquired this register with that same coil.
  if (sampledStage && raw <= 10) *sampledStage = ProStar40Stage(raw); // Replace older telemetry when a more recent command read the stage.
  if (!runtime->chargingEnabled) return true; // A latched stop confirms Off, irrespective of instantaneous power.
  if (raw == 2 || raw > 10) return false; // A disconnected device or missing operating state cannot confirm On.
  enabled = true; // The charger permits normal operation, including standby at night.
  return true; // Return the mode corresponding to the reported stage and coil.
}

bool sunSaverMpptChargeEnabled(const char *controllerId, bool &enabled) {
  enabled = false;
  bool configuredEnabled = false; uint8_t unitId = 1;
  if (!configuredSunSaverMPPT(controllerId, configuredEnabled, unitId) || !configuredEnabled ||
      !controllerConfig.chargerServiceEnabled || !morningstarUsbLinkAvailableFor(controllerId)) return false;
  const SunSaverMPPTRuntimeState *runtime = sunSaverRuntimeState(controllerId, false);
  if (!runtime || !runtime->chargeReadbackKnown || !runtime->chargeReadbackMs ||
      millis() - runtime->chargeReadbackMs > CONTROLLER_STALE_MS) return false;
  enabled = runtime->chargingEnabled;
  return true;
}

bool setSunSaverMpptChargeEnabledFor(const char *controllerId, bool enabled, String &readback) {
  const bool safetyStopDuringPause = !enabled && !controllerConfig.chargerServiceEnabled;
  bool configuredEnabled = false; uint8_t unitId = 1;
  if (!configuredSunSaverMPPT(controllerId, configuredEnabled, unitId) || !configuredEnabled ||
      (!controllerConfig.chargerServiceEnabled && enabled) || !morningstarUsbLinkAvailableFor(controllerId)) {
    readback = String(controllerId ? controllerId : "SunSaverMPPT") + " UMC-1 identity is unavailable or disabled";
    return false;
  }
  SunSaverMPPTRuntimeState *runtime = sunSaverRuntimeState(controllerId, true);
  if (!runtime) { readback = "SunSaver MPPT controller identity is invalid"; return false; }
  String error;
  if (!writeSunSaverChargeDisconnect(controllerId, unitId, !enabled, error, safetyStopDuringPause)) {
    runtime->chargeReadbackKnown = false; readback = error; return false;
  }
  bool disconnected = false;
  if (!readSunSaverChargeDisconnect(controllerId, unitId, disconnected, error, safetyStopDuringPause)) {
    runtime->chargeReadbackKnown = false; readback = error; return false;
  }
  if (disconnected != !enabled) {
    runtime->chargeReadbackKnown = false; readback = "SunSaver MPPT charge-disconnect readback mismatch"; return false;
  }
  runtime->chargingEnabled = !disconnected; runtime->chargeReadbackKnown = true; runtime->chargeReadbackMs = millis();
  readback = String("SunSaver MPPT ") + (enabled ? "charging enabled and verified" : "charging disabled and verified");
  return true;
}

void resetMorningstarUsbDeviceState(const char *controllerId) {
  if (!controllerId || !controllerId[0]) return;
  if (ProStar40RuntimeState *runtime = proStar40RuntimeState(controllerId, false)) {
    runtime->pollPhase = 0; runtime->chargeReadbackKnown = false; runtime->chargeReadbackMs = 0; runtime->nextAttemptMs = 0;
    runtime->unconfirmedStopDuringHighVoltage=false;
    runtime->ethernetIdentityAttemptMs = 0; runtime->ethernetIdentityMatches = false; runtime->ethernetIdentityMismatch = false;
    runtime->wasOnline = false;
  }
  if (SunSaverMPPTRuntimeState *runtime = sunSaverRuntimeState(controllerId, false)) {
    runtime->pollPhase = 0; runtime->chargeReadbackKnown = false; runtime->chargeReadbackMs = 0; runtime->nextAttemptMs = 0;
  }
  ControllerState *state = findController(controllerId);
  const ModularDeviceRecord *record = findModularDevice(controllerId);
  if (!state || (!record && strcmp(controllerId, "ProStar40"))) return;
  state->controlOnline = false; state->health = DeviceHealth::OFFLINE; state->lastSeenMs = 0;
  state->firstResponseMs = state->lastResponseMs = state->sampleRecoveries = 0;
  state->stage=ChargeStage::UNKNOWN; state->faultBits=0; state->alarmBits=0;
  if (record && !strcmp(record->type, "SunSaverMPPT")) clearSunSaverMeasurements(state);
  else if (!record || !strcmp(record->type, "ProStar40")) clearProStar40Measurements(state);
}

static int proStarCommandPermission(const char *id,const ModularDeviceRecord *record,ProStar40RuntimeState *runtime,bool enabled,bool &high,String &message) { // Return zero to send, positive for an independently confirmed stop, or negative for a refused command.
  if (!record || !runtime || !record->enabled || (!controllerConfig.chargerServiceEnabled && enabled) || !proStarLinkAvailable(*record)) { message="ProStar connection is unavailable or disabled"; return -1; } // Never command an unavailable peer or start during a service pause.
  const ControllerState *state=findController(id); // Resolve the current controller under the live state owner.
  if (record->transport==ModularDeviceTransport::ETHERNET && (!state || !state->controlOnline || !state->lastResponseMs || millis()-state->lastResponseMs>CONTROLLER_STALE_MS || !runtime->ethernetIdentityMatches || !runtime->chargeReadbackKnown || millis()-runtime->chargeReadbackMs>CONTROLLER_STALE_MS)) { message="Fresh ProStar identity and charge state are required"; return -1; } // Require fresh feedback from this commissioned route.
  high=state && state->lastSeenMs && millis()-state->lastSeenMs<=CONTROLLER_STALE_MS && (state->faultBits & 0x0008); // Use the recorded hardware fault only while current.
  if (enabled || !high) runtime->unconfirmedStopDuringHighVoltage=false; // Resume normal attempts after recovery.
  if (!enabled && runtime->unconfirmedStopDuringHighVoltage) { // Avoid repeatedly writing a previously rejected stop during the same fault.
    if (runtime->chargeReadbackKnown && millis()-runtime->chargeReadbackMs<=CONTROLLER_STALE_MS && !runtime->chargingEnabled) { runtime->unconfirmedStopDuringHighVoltage=false; message="Charge disconnect confirmed on a later reading"; return 1; } // A later latched stop is independent evidence.
    message="High battery voltage protection active; remote stop unconfirmed"; return -1; // Device protection alone cannot confirm a remote command.
  } return 0; // The current peer and state permit one attempt.
}
static bool applyProStarCommandReading(const char *controllerId,ProStar40RuntimeState *runtime,bool enabled,bool highVoltage,bool disconnected,uint16_t stage,uint32_t coilMs,String &readback) { // Apply identical physical evidence for synchronous and detached commands.
  runtime->stopObservation.commanded(enabled, disconnected, stage, highVoltage, coilMs); // Start fresh observation only after a matching write reply and readback.
  runtime->chargingEnabled=!disconnected; runtime->chargeReadbackMs=coilMs; runtime->chargeReadbackKnown=true; runtime->chargeStateAtReadback=stage; // Preserve the independent latch, its acquisition time and only the paired stage.
  if (disconnected == enabled) { // A write echo never overrides a contradictory latch reading.
    runtime->unconfirmedStopDuringHighVoltage = !enabled && highVoltage; // Preserve high-voltage retry suppression.
    readback = runtime->chargeStateAtReadback == 2 ? "Charger disconnected; remote stop unconfirmed" : "Charge switch did not confirm the request"; // Separate a current Disconnect from a latched stop.
    return false; // Let the existing policy verify later readings.
  }
  if (enabled && (runtime->chargeStateAtReadback == 2 || runtime->chargeStateAtReadback > 10)) { // A released latch alone cannot confirm the device has left Disconnect.
    readback = "Charging enabled state unconfirmed"; // Allow polling to establish recovery after the command.
    return false; // Preserve the existing paced retry.
  }
  readback = String(controllerId) + (enabled ? " charging enabled and verified" : " charging disabled and verified");
  return true; // Confirm only the matching latch and applicable stage.
}

bool setProStar40ChargeEnabledFor(const char *controllerId, bool enabled, String &readback) {
  const bool safetyStopDuringPause = !enabled && !controllerConfig.chargerServiceEnabled;
  const ModularDeviceRecord *record = configuredProStar40(controllerId);
  const uint32_t commandStartedUs=micros(); // Include time waiting for exclusive access in this command measurement.
  ModbusTcpOwnerGuard transport(record && record->transport == ModularDeviceTransport::ETHERNET, true); // Give this Ethernet write and its readback priority over detached polling.
  if (!transport) { readback = "Charger communication is busy"; return false; } // Preserve a clear failed command when the transport owner cannot be acquired.
  if (morningstarPollTask) serviceMorningstarPollResult(); // Apply any already completed response before validating current ProStar control readiness.
  ModbusCommandConnection connection(record && record->transport==ModularDeviceTransport::ETHERNET,enabled,commandStartedUs); // Reuse this command socket for its independent coil and stage reads.
  if (record && record->transport == ModularDeviceTransport::ETHERNET) invalidateMorningstarPolls(); // Reject readings that began before this ProStar command.
  auto *runtime=record ? proStar40RuntimeState(controllerId,true) : nullptr; bool highVoltage=false; // Obtain only the configured runtime while state is owned.
  const int permission=proStarCommandPermission(controllerId,record,runtime,enabled,highVoltage,readback); if (permission) return permission>0; // Apply the same interlocks for either transport.
  runtime->pollPhase=0; bool disconnected=false; uint16_t stage=UINT16_MAX; // Discard feedback begun before the command.
  runtime->controlDiagnostic.coilReadAttempted=false; runtime->controlDiagnostic.coilReadSucceeded=false; runtime->controlDiagnostic.commandCoilReadMs=0; // Do not mistake a previous command read for the current one if the write fails.
  ++runtime->controlDiagnostic.commandCount; if (enabled) ++runtime->controlDiagnostic.startCount; else ++runtime->controlDiagnostic.stopCount; runtime->controlDiagnostic.lastCommandMs=millis(); // Count this actual command transaction by direction.
  if (!writeProStar40Coil(controllerId,0x0002,!enabled,readback,safetyStopDuringPause)) { runtime->chargeReadbackKnown=false; return false; } // Keep a failed FC05 echo distinct from FC01 feedback.
  runtime->controlDiagnostic.coilReadAttempted=true; runtime->controlDiagnostic.coilReadSucceeded=false; runtime->controlDiagnostic.commandCoilReadMs=millis(); // Start the same-session FC01 observation.
  if (!readProStar40Coil(controllerId,0x0002,disconnected,readback,safetyStopDuringPause)) { runtime->chargeReadbackKnown=false; return false; } // Never treat a missing FC01 response as Off.
  runtime->controlDiagnostic.coilReadSucceeded=true; runtime->controlDiagnostic.coilValue=disconnected; // Preserve the raw same-session FC01 value.
  const uint32_t coilMs=millis(); // Date the older observation before reading the operating stage.
  if (!disconnected && !safetyStopDuringPause) { uint16_t value; if (readProStar40Block(controllerId,0x0021,1,&value,readback)) stage=value; } // The pause permits only the stop and coil read.
  return applyProStarCommandReading(controllerId,runtime,enabled,highVoltage,disconnected,stage,coilMs,readback); // Publish the two independent readbacks.
}


static bool servicePendingMorningstar(const char *id,bool desired,bool &superseded) { // Reevaluate an offered write from within the current full solar policy.
  if (!morningstarPollTask || xSemaphoreTake(morningstarPollMutex,0)!=pdTRUE) return false; // Retry on a later pass if the worker is copying its result.
  auto &r=morningstarAutomatic; const bool same=r.phase!=MorningstarRequestPhase::Idle && !strcmp(r.id,id); // Bind validation to the exact configured charger.
  if (same && (r.enabled!=desired || !morningstarAutomaticCurrent(r))) { // A changed decision retires the old offer before another physical write.
    r.phase=(r.phase==MorningstarRequestPhase::Finished || r.phase==MorningstarRequestPhase::Queued) ? MorningstarRequestPhase::Idle : MorningstarRequestPhase::Cancelled; superseded=true; // Permit the new policy to act without the stale retry timer.
  } else if (same && r.phase==MorningstarRequestPhase::Ready) { // The worker has connected but has sent no command.
    const auto *record=findModularDevice(id); // Resolve the live registry after the worker connects.
    const auto *state=findController(id); // A previously queued request can outlive its control sample.
    auto *runtime=r.triStar ? nullptr : proStar40RuntimeState(id,false); // The TriStar uses its own disconnect latch.
    String reason; bool high=false; // Only ProStar applies its extra high-voltage stop evidence.
    const bool peer=record && record->used && record->enabled && record->family==ModularDeviceFamily::MORNINGSTAR && record->transport==ModularDeviceTransport::ETHERNET && !strcmp(record->address,r.peer); // Never send a frame to a replaced device.
    const bool current=state && state->controlOnline && state->lastSeenMs && millis()-state->lastSeenMs<=CONTROLLER_STALE_MS && (!desired || (state->enabled && !state->safetyInhibited)); // Revalidate the device and stop policy immediately before sending.
    const bool fresh=peer && current && (r.triStar ? (!strcmp(record->type,"TriStar60") && controllerConfig.chargerServiceEnabled) : // Preserve TriStar service permission and its fixed unit.
      (!strcmp(record->type,"ProStar40") && record->modbusUnitId==r.unit && proStarCommandPermission(id,record,runtime,desired,high,reason)==0)); // Recheck ProStar state without polling the bus here.
    if (fresh && r.fd>=0 && millis()-r.readyMs<1200U && millis()-r.queuedMs<4000U && (!desired || (record->enabled && record->controlMode >= 0 && !batteryChargeProtectionLatched() && !batteryChargeVoltageBlocked()))) { // The current full policy must still authorize this exact direction.
      invalidateMorningstarPolls(); if (r.triStar) additionalTriStar(*record).coilKnown=false; else runtime->pollPhase=0; r.high=high; r.paused=!desired && !controllerConfig.chargerServiceEnabled; // Retire older telemetry before the first command byte.
      r.attempted=true; r.sent=::send(r.fd,r.frame,sizeof(r.frame),MSG_DONTWAIT)==sizeof(r.frame); r.phase=MorningstarRequestPhase::Submitted; // A partial or unavailable send is ambiguous and is never replayed.
    } else { r.phase=MorningstarRequestPhase::Cancelled; } // Withhold the entire write after stale, disabled or replaced equipment.
  } xSemaphoreGive(morningstarPollMutex); return same && !superseded; // Pending work cannot count as confirmed.
}
static SolarCommandDispatch queueAutomaticMorningstar(const ModularDeviceRecord &record,bool enabled,String &readback,bool &confirmed) { // Prepare only automatic Ethernet commands for the installed ProStar model.
  const bool triStar=!strcmp(record.type,"TriStar60"); // Both installed Ethernet families use the existing worker.
  if (record.family!=ModularDeviceFamily::MORNINGSTAR || record.transport!=ModularDeviceTransport::ETHERNET || (!triStar && strcmp(record.type,"ProStar40"))) return SolarCommandDispatch::Direct; // Leave USB and other transports with their own drivers.
  if (!morningstarPollTask || !morningstarPollMutex) { confirmed=false; readback="Charger worker unavailable"; recordChargerCommand(record,record.id,enabled,false,readback); return SolarCommandDispatch::Complete; } // Do not spend a socket timeout inside transfer monitoring.
  bool high=false; // The TriStar has no ProStar stage exception.
  const int permission=triStar ? 0 : proStarCommandPermission(record.id,&record,proStar40RuntimeState(record.id,false),enabled,high,readback); // Keep the existing ProStar permission check before opening a socket.
  if (permission || (enabled && batteryChargeVoltageBlocked())) { confirmed=permission>0; if (!permission) readback="Charging paused by battery voltage"; recordChargerCommand(record,record.id,enabled,confirmed,readback); return SolarCommandDispatch::Complete; } // A later confirmed stop or an interlock needs no socket.
  if (xSemaphoreTake(morningstarPollMutex,0)!=pdTRUE) return SolarCommandDispatch::Busy; // An unqueued operation must not consume the retry interval.
  auto &r=morningstarAutomatic; const bool idle=r.phase==MorningstarRequestPhase::Idle; // Never overwrite an unapplied result or a worker-owned connection.
  if (idle) { r=MorningstarAutomaticRequest{}; strlcpy(r.id,record.id,sizeof(r.id)); strlcpy(r.peer,record.address,sizeof(r.peer)); r.triStar=triStar; r.unit=triStar ? 1 : record.modbusUnitId; r.enabled=enabled; r.registry=morningstarRegistryEpoch(); r.network=morningstarNetworkEpoch(); r.queuedMs=millis(); r.phase=MorningstarRequestPhase::Queued; } // Snapshot physical identity and desired direction for the connection step.
  xSemaphoreGive(morningstarPollMutex); if (idle) xTaskNotifyGive(morningstarPollTask); // Wake the existing worker outside its short handoff.
  return idle ? SolarCommandDispatch::Pending : SolarCommandDispatch::Busy; // Neither status confirms a physical action.
}
static void serviceMorningstarAutomaticResult() { // Publish only real current readbacks under the state lock.
  if (xSemaphoreTake(morningstarPollMutex,0)!=pdTRUE) return; auto &r=morningstarAutomatic; // Keep every control pass independent of network waits.
  if (r.phase!=MorningstarRequestPhase::Finished) { xSemaphoreGive(morningstarPollMutex); return; } // Leave pending work with its owner.
  const auto result=r; r.phase=MorningstarRequestPhase::Idle; xSemaphoreGive(morningstarPollMutex); // Release the handoff before touching registry or automation state.
  const auto *record=findModularDevice(result.id); // Match the registry and both connection epochs before publishing a result.
  if (!record || !record->used || !record->enabled || record->family!=ModularDeviceFamily::MORNINGSTAR || record->transport!=ModularDeviceTransport::ETHERNET || strcmp(record->address,result.peer) || !morningstarAutomaticCurrent(result)) return; // Discard data from obsolete peers.
  if (strcmp(record->type,result.triStar ? "TriStar60" : "ProStar40") || (!result.triStar && record->modbusUnitId!=result.unit)) return; // Never apply one protocol's evidence to the other.
  bool confirmed=false; String readback=result.error; // An accepted request is not proof of charging.
  if (result.triStar && result.attempted) { // Only an actual write invalidates the previous latch.
    invalidateMorningstarPolls(); // Reject any overlapping sample obtained before the command.
    auto &tri=additionalTriStar(*record); // Publish the worker result under the state owner.
    tri.coilKnown=result.coilKnown && millis()-result.coilMs<=CONTROLLER_STALE_MS; // Do not promote a delayed observation to a fresh one.
    tri.coilMs=tri.coilKnown ? result.coilMs : 0; // Keep the actual read time.
    if (tri.coilKnown) { // Coil 2 reports disconnect, the inverse of the charge request.
      tri.disconnected=result.disconnected; // Keep even a mismatch visible.
      confirmed=tri.disconnected!=result.enabled; // Confirm only when the physical latch matches.
      readback=confirmed ? "Charge-disconnect write acknowledged and readback matched" : "Charge-disconnect readback mismatch"; // Explain the measured outcome.
    } // A lost reply remains unknown.
  } else if (result.attempted) { // ProStar requires its existing stage and coil checks.
    auto *runtime=proStar40RuntimeState(result.id,false); if (!runtime) return; // A removed device cannot receive this sample.
    ++runtime->controlDiagnostic.commandCount; if (result.enabled) ++runtime->controlDiagnostic.startCount; else ++runtime->controlDiagnostic.stopCount; runtime->controlDiagnostic.lastCommandMs=millis(); runtime->controlDiagnostic.writeAttempted=true; runtime->controlDiagnostic.writeSucceeded=result.writeVerified; runtime->controlDiagnostic.writeEchoKnown=result.writeEchoKnown; runtime->controlDiagnostic.writeAddress=2; runtime->controlDiagnostic.writeValue=result.enabled ? 0 : 0xFF00; runtime->controlDiagnostic.echoAddress=result.echoAddress; runtime->controlDiagnostic.echoValue=result.echoValue; runtime->controlDiagnostic.coilReadAttempted=result.writeVerified; runtime->controlDiagnostic.coilReadSucceeded=result.coilKnown; runtime->controlDiagnostic.coilValue=result.disconnected; runtime->controlDiagnostic.commandCoilReadMs=result.coilMs; // Publish the same-session FC05/FC01 facts only after the worker result is current.
    invalidateMorningstarPolls(); runtime->pollPhase=0; // Resume normal ProStar polling after the command.
    if (result.coilKnown && millis()-result.coilMs<=CONTROLLER_STALE_MS) confirmed=applyProStarCommandReading(result.id,runtime,result.enabled,result.high,result.disconnected,result.stage,result.coilMs,readback); // Apply only fresh measurements from this transaction.
    else runtime->chargeReadbackKnown=false; // Old feedback can no longer confirm the current latch.
  } // A connection failure ahead of any send leaves the earlier independent measurement intact.
  if (!readback.length()) readback="Charger request unconfirmed"; recordChargerCommand(*record,result.id,result.enabled,confirmed,readback); // Publish independent evidence by configured identity.
  finishSolarAutomaticCommand(result.id,result.enabled,confirmed,readback); // Carry the measured result into the same per-charger event history as direct commands.
}

bool morningstarProfileIdentity(const ModularDeviceRecord &record, String &error) {
  String product;
  if (record.transport == ModularDeviceTransport::ETHERNET) {
    IPAddress host; uint16_t port = 502;
    String address=record.address;
    if (!strcmp(record.type,"ProStar40")) {
      if (!proStarEthernetEndpoint(record,host,port,error)) return false;
      address=host.toString();
    }
    if (!modbusReadProductCode(address.c_str(),port,record.modbusUnitId,product,error)) return false;
  } else if (record.transport == ModularDeviceTransport::USB && !strcmp(record.type,"ProStar40")) {
    uint8_t request[] = {record.modbusUnitId,0x2b,0x0e,1,0,0,0};
    const uint16_t crc = ProStar40Crc16(request,5);
    request[5] = crc; request[6] = crc >> 8;
    uint8_t reply[128]; size_t count = 0;
    if (!ProStar40Transfer(record.id,request,sizeof(request),reply,sizeof(reply),count,error) ||
        !MorningstarValidResponse(reply,count,record.modbusUnitId,0x2b,record.id,error) ||
        !decodeModbusProductCode(reply+1,count-3,product,error)) return false;
  } else return false;
  return !strcmp(record.type,"TriStar60") ? product=="TS-MPPT-60" || product=="TS-MPPT-60M" :
      !strcmp(record.type,"ProStar40") && (product=="PS-MPPT-40" || product=="PS-MPPT-40M");
}

bool readMorningstarProfile(const ModularDeviceRecord &record, float values[2], float &scale, String &error) {
  const bool tri = !strcmp(record.type,"TriStar60");
  auto read = [&](uint16_t address, uint16_t count, uint16_t *words) {
    return tri ? modbusReadHolding(record.address,502,record.modbusUnitId,address,count,words,error) :
        readProStar40Block(record.id,address,count,words,error);
  };
  uint16_t words[2] = {};
  if (!read(tri ? 0x30 : 0x3a,1,words)) return false;
  if ((words[0] & 0x38) != 0x38) { error="The charger is using a preset. Select its custom battery profile to edit voltages."; return false; }
  if (!read(tri ? 0 : 1,tri ? 2 : 1,words)) return false;
  scale = tri ? (words[0] + words[1]/65536.0f)/32768.0f : ProStar40HalfToFloat(words[0]);
  if (!isfinite(scale) || scale <= 0 || (!tri && scale != 1 && scale != 2)) return false;
  if (!read(0xe000,2,words)) return false;
  for (unsigned i=0;i<2;++i) values[i] = (tri ? words[i] : ProStar40HalfToFloat(words[i])) * scale;
  return isfinite(values[0]) && values[0]>0 && isfinite(values[1]) && values[1]>=0;
}

bool writeMorningstarProfile(const ModularDeviceRecord &record, uint8_t field, float value, float scale, String &error) { // Apply the original model-specific profile write.
  cancelAutomaticMorningstar(record.id); // Never interleave a staged automatic write with a newly requested configuration change.
  ModbusTcpOwnerGuard transport(record.transport == ModularDeviceTransport::ETHERNET, true); // Give this profile write priority over detached Ethernet reads.
  if (!transport) { error = "Charger communication is busy"; return false; } // Report contention rather than claiming a successful write.
  if (record.transport == ModularDeviceTransport::ETHERNET) invalidateMorningstarPolls(); // Retire observations that predate this profile change.
  if (field>1 || !(value>0) || !(scale>0)) return false;
  const uint16_t address=0xe000+field;
  uint16_t word;
  if (!strcmp(record.type,"TriStar60")) {
    const long encoded=lroundf(value/scale);
    if (encoded<1 || encoded>32767) return false;
    word=static_cast<uint16_t>(encoded);
  } else {
    int exponent;
    const float fraction=frexpf(value/scale,&exponent);
    if (exponent < -13 || exponent > 15) return false;
    word=static_cast<uint16_t>((exponent+14)*1024 + lroundf((fraction*2-1)*1024));
  }
  if (record.transport==ModularDeviceTransport::ETHERNET) {
    IPAddress host; uint16_t port=502;
    if (!strcmp(record.type,"ProStar40")) {
      if (!proStarEthernetEndpoint(record,host,port,error)) return false;
      return modbusWriteRegister(host.toString().c_str(),port,record.modbusUnitId,address,word,error);
    }
    return modbusWriteRegister(record.address,port,record.modbusUnitId,address,word,error);
  }
  uint8_t request[]={record.modbusUnitId,6,0xe0,field,static_cast<uint8_t>(word>>8),static_cast<uint8_t>(word),0,0};
  const uint16_t crc=ProStar40Crc16(request,6); request[6]=crc; request[7]=crc>>8;
  uint8_t reply[16]; size_t count=0;
  return ProStar40Transfer(record.id,request,sizeof(request),reply,sizeof(reply),count,error) &&
      count==sizeof(request) && !memcmp(request,reply,count);
}

bool setProStar40ChargeEnabled(bool enabled, String &readback) {
  return setProStar40ChargeEnabledFor("ProStar40", enabled, readback);
}
