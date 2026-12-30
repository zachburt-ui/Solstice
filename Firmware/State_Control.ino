/*
 * Unified charger-control policy and safety checks.
 *
 * The JBD is the only battery/control authority. Every enable or profile write
 * requires fresh JBD state of charge/current, protection flags, safe cell and
 * temperature data, and an actual device control path. An unavailable charger
 * remains read-only. Writes are routed to protocol modules, verified by acknowledgement
 * or readback, assigned a request ID, and logged with manual/automatic/safety
 * origin so the owner can reconstruct exactly what changed and why.
 */

static constexpr uint16_t JBD_CHARGE_BLOCK_FLAGS = 0x2D35; // Charge switch state handles bit 12 independently. Bit 13 is a charge MOS fault.
static constexpr uint16_t JBD_DISCHARGE_BLOCK_FLAGS = 0x4ECF; // Preserve the available direction of a software lock and block a failed discharge MOS.
static constexpr uint32_t LOW_TEMPERATURE_CLEAR_MS = 60000;
bool validBalanceChargeSettings(uint32_t startMv, uint32_t clearMv, uint32_t delaySeconds) {
  return startMv >= 1 && startMv <= 65535 && clearMv < startMv &&
      delaySeconds >= 1 && delaySeconds <= 2147483;
}
static bool chargeProtectionLatched = false; // Keep the battery charge-protection latch explicit and descriptive.

// Share the latched protection state without exposing its private storage.
static bool lowTemperatureInhibit = false;
bool batteryChargeProtectionLatched() { return chargeProtectionLatched || lowTemperatureInhibit; } // Share both restart holds with manual and automatic charge paths.
static uint32_t lowTemperatureClearSinceMs = 0;
static uint32_t balanceRequestSinceMs = 0;
static uint32_t balanceClearSinceMs = 0;
// One owner-requested native setting at a time. HTTP and the control loop share stateMutex.
struct ChargerVoltageEdit {
  uint32_t request=0, startedMs=0, workerSequence=0;
  String id, peer, message;
  uint8_t field=0, phase=0;
  uint16_t targetCv=0, expectedCv=0;
  float scale=0, actual=NAN;
  bool wrote=false, verified=false;
};
static ChargerVoltageEdit voltageEdit;

static String voltageEditPeer(const ModularDeviceRecord &record) {
  return String(record.type)+"|"+static_cast<unsigned>(record.transport)+"|"+record.address+"|"+record.serial+"|"+record.modbusUnitId;
}

static void finishVoltageEdit(bool verified, const String &message) {
  voltageEdit.verified=verified; voltageEdit.phase=0; voltageEdit.message=message;
  logEvent(verified?"info":"warning",voltageEdit.id.c_str(),message);
}

bool queueChargerVoltageEdit(const String &id, uint8_t field, uint16_t target, uint16_t expected, String &error) {
  if (voltageEdit.phase) { error="Another charger setting is being checked."; return false; }
  if (smartSolarPresetPending(id.c_str())) { error="Wait for the charge profile check to finish."; return false; }
  const auto *record=findModularDevice(id.c_str());
  const auto *state=findController(id.c_str());
  if (!record || !record->enabled || !state || !state->lastSeenMs || millis()-state->lastSeenMs>CONTROLLER_STALE_MS ||
      !controllerConfig.chargerServiceEnabled || field>1 ||
      (state->kind!=ChargerKind::TRISTAR60 && state->kind!=ChargerKind::PROSTAR40 && state->kind!=ChargerKind::SMARTSOLAR30)) {
    error="A fresh reading from the configured charger is required."; return false;
  }
  if (target!=expected && (!controllerConfig.chargerCeilingCv(field) || target>controllerConfig.chargerCeilingCv(field))) {
    error="Check the battery profile and maximum voltage in Charging."; return false;
  }
  const uint32_t sequence=voltageEdit.request+1;
  voltageEdit=ChargerVoltageEdit{};
  voltageEdit.request=sequence?sequence:1; voltageEdit.id=id; voltageEdit.peer=voltageEditPeer(*record);
  voltageEdit.field=field; voltageEdit.targetCv=target; voltageEdit.expectedCv=expected;
  voltageEdit.startedMs=millis(); voltageEdit.phase=1;
  return true;
}

String chargerVoltageEditJson() {
  return String("{\"request\":")+voltageEdit.request+",\"pending\":"+(voltageEdit.phase?"true":"false")+
      ",\"verified\":"+(voltageEdit.verified?"true":"false")+",\"voltage_v\":"+
      (isfinite(voltageEdit.actual)?String(voltageEdit.actual,4):String("null"))+
      ",\"message\":\""+jsonEscape(voltageEdit.message)+"\"}";
}

// Re-read, range-check and verify a charger profile write against the queued identity and expected value.
void serviceChargerVoltageEdit() {
  auto &job=voltageEdit;
  if (!job.phase) return;
  const auto *record=findModularDevice(job.id.c_str());
  auto *state=findController(job.id.c_str());
  if (!record || !record->enabled || !state || job.peer!=voltageEditPeer(*record) || !controllerConfig.chargerServiceEnabled ||
      !state->lastSeenMs || millis()-state->lastSeenMs>CONTROLLER_STALE_MS || millis()-job.startedMs>16000) {
    finishVoltageEdit(false,job.wrote?"Readback unavailable. Check the charger before saving again.":"The configured charger is unavailable."); return;
  }
  const bool victron=state->kind==ChargerKind::SMARTSOLAR30;
  String error;
  if (job.phase==1) {
    if (!victron && !morningstarProfileIdentity(*record,error)) { finishVoltageEdit(false,"Could not confirm the charger model."); return; }
    job.phase=2; return;
  }
  if (job.phase==3) {
    const int result=smartSolarProfileWriteResult(record->id,job.workerSequence);
    if (!result) return;
    if (result<0) { finishVoltageEdit(false,"The charger did not confirm the new voltage. Check its settings."); return; }
    job.phase=4;
  }
  float values[2]; bool editable=false;
  const bool read=victron ? readSmartSolarProfile(record->id,values,editable) : readMorningstarProfile(*record,values,job.scale,error);
  if (!read) { finishVoltageEdit(false,error.length()?error:String("Charge settings could not be read from this charger.")); return; }
  state->absorptionSettingV.set(values[0]); state->floatSettingV.set(values[1]);
  job.actual=values[job.field];
  const long current=lroundf(job.actual*100);
  if (job.phase==4 || current==job.targetCv) {
    const bool matches=current==job.targetCv || (job.phase==4 && !victron &&
        fabsf(job.actual-job.targetCv/100.0f)<=max(0.005f,state->kind==ChargerKind::TRISTAR60?job.scale/2:job.actual/2048.0f));
    finishVoltageEdit(matches,!matches?"The read-back voltage differs. Check the charger and its write lock.":
        !job.wrote?"Confirmed on the charger.":victron?"Saved and confirmed on the charger.":
        "Saved in charger memory. Restart the charger if it reports a settings-change fault."); return;
  }
  if (current!=job.expectedCv) { finishVoltageEdit(false,"The charger setting changed. Reopen Charging to see the current value."); return; }
  if (!controllerConfig.chargerCeilingCv(job.field) || job.targetCv>controllerConfig.chargerCeilingCv(job.field)) {
    finishVoltageEdit(false,"Voltage exceeds the configured limit for this setting."); return;
  }
  const uint16_t partner=lroundf(values[1-job.field]*100);
  if ((job.field==0 && job.targetCv<partner) || (job.field==1 && job.targetCv>partner)) {
    finishVoltageEdit(false,"Float voltage must be at or below absorption."); return;
  }
  if (victron && !editable) { finishVoltageEdit(false,"Select Enable voltage editing for this charger first."); return; }
  if (victron) {
    uint16_t minimumCv, maximumCv;
    if (!smartSolarProfileRange(record->id, minimumCv, maximumCv)) {
      finishVoltageEdit(false,"Waiting for the charger's adjustable voltage range."); return;
    }
    if (job.targetCv < minimumCv || job.targetCv > maximumCv) {
      finishVoltageEdit(false,"Voltage is outside the charger's adjustable range."); return;
    }
    if (!startSmartSolarProfileWrite(record->id,job.field,job.targetCv,job.workerSequence)) {
      finishVoltageEdit(false,"SmartSolar is busy or its settings are locked."); return;
    }
    job.wrote=true; job.phase=3;
  } else {
    // Even a lost echo can follow a successful EEPROM write. Read back once; never replay the write.
    writeMorningstarProfile(*record,job.field,job.targetCv/100.0f,job.scale,error);
    job.wrote=true; job.phase=4;
  }
}

static bool heaterPolicyTargetKnown = false; // Keep the last automatic heater target separate from BMS telemetry.
static bool heaterPolicyTargetOn = false;
static uint32_t heaterPolicyRetryMs = 0;
static String safetyReason = "Starting";
static uint32_t lastSafetyRunMs = 0;

// Allow charging only while fresh JBD data show the charge FET on and no charge-block flags.
bool BatteryState::chargeAllowed() const {
  return jbdFresh() && chargeFet && !(protectionFlags & JBD_CHARGE_BLOCK_FLAGS);
}

// Allow discharge only while fresh JBD data show the discharge FET on and no discharge-block flags.
bool BatteryState::dischargeAllowed() const {
  return jbdFresh() && dischargeFet && !(protectionFlags & JBD_DISCHARGE_BLOCK_FLAGS);
}

// Return the highest cell reading in volts; an empty cell list is unavailable.
float BatteryState::maximumCellV() const {
  if (!cellCount) return NAN;
  uint16_t value = 0;
  for (size_t index = 0; index < cellCount; ++index) value = max(value, cellMv[index]);
  return value / 1000.0f;
}

// Return the lowest cell reading in volts; an empty cell list is unavailable.
float BatteryState::minimumCellV() const {
  if (!cellCount) return NAN;
  uint16_t value = UINT16_MAX;
  for (size_t index = 0; index < cellCount; ++index) value = min(value, cellMv[index]);
  return value / 1000.0f;
}

float BatteryState::cellDeltaV() const { // Calculate the difference between the highest and lowest reported cells.
  if (!cellsFresh()) return NAN; // Do not expose a cell spread from stale telemetry.
  uint16_t low = UINT16_MAX, high = 0; // Cell measurements arrive as integer millivolts.
  for (size_t index = 0; index < cellCount; ++index) { low = min(low, cellMv[index]); high = max(high, cellMv[index]); } // Avoid subtraction after conversion to volts.
  return (high - low) / 1000.0f; // Convert once for display.
}

bool BatteryState::temperaturesFresh() const { // Report whether current JBD temperature telemetry is usable.
  return jbdFresh() && temperatureCount > 0 && heaterSampleMs && // Require a current basic-info frame and at least one sensor.
         static_cast<uint32_t>(millis() - heaterSampleMs) <= BATTERY_STALE_MS; // Reject stale temperature authority.
}

float BatteryState::minimumTemperatureC() const { // Return the coldest valid JBD temperature.
  if (!temperaturesFresh()) return NAN; // Do not invent a temperature when the BMS is stale.
  float value = INFINITY;
  for (size_t index = 0; index < temperatureCount; ++index) if (isfinite(temperaturesC[index])) value = min(value, temperaturesC[index]); // Use every valid probe.
  return isfinite(value) ? value : NAN; // Return unknown when no probe was valid.
}

float BatteryState::maximumTemperatureC() const { // Return the hottest valid JBD temperature.
  if (!temperaturesFresh()) return NAN; // Do not invent a temperature when the BMS is stale.
  float value = -INFINITY;
  for (size_t index = 0; index < temperatureCount; ++index) if (isfinite(temperaturesC[index])) value = max(value, temperaturesC[index]); // Use every valid probe.
  return isfinite(value) ? value : NAN; // Return unknown when no probe was valid.
}

const char *healthText(DeviceHealth health) {
  switch (health) { // Select the behavior for the current state or protocol value.
    case DeviceHealth::OFFLINE: return "offline"; // Handle this specific protocol or state value.
    case DeviceHealth::CONNECTING: return "connecting"; // Handle this specific protocol or state value.
    case DeviceHealth::ONLINE: return "online"; // Handle this specific protocol or state value.
    case DeviceHealth::STALE: return "stale"; // Handle this specific protocol or state value.
    case DeviceHealth::FAULTED: return "faulted"; // Handle this specific protocol or state value.
    case DeviceHealth::INHIBITED: return "inhibited"; // Handle this specific protocol or state value.
  }
  return "unknown";
}

const char *stageText(ChargeStage stage) {
  switch (stage) { // Select the behavior for the current state or protocol value.
    case ChargeStage::DISCONNECTED: return "Disconnected"; // The charger explicitly reports a disconnected solar input.
    case ChargeStage::NIGHT: return "Night"; // Report darkness separately from a commanded stop.
    case ChargeStage::NIGHT_CHECK: return "Checking sunlight"; // The charger is checking whether enough sunlight is available.
    case ChargeStage::OFF: return "Off"; // Handle this specific protocol or state value.
    case ChargeStage::BULK: return "Bulk"; // Handle this specific protocol or state value.
    case ChargeStage::ABSORPTION: return "Absorption"; // Handle this specific protocol or state value.
    case ChargeStage::FLOAT: return "Float"; // Handle this specific protocol or state value.
    case ChargeStage::STORAGE: return "Storage"; // Handle this specific protocol or state value.
    case ChargeStage::EQUALIZE: return "Equalize"; // Handle this specific protocol or state value.
    case ChargeStage::FAULT: return "Fault"; // Handle this specific protocol or state value.
    default: return "Unknown"; // Handle a value that has no dedicated case.
  }
}

ControllerState *findController(const char *id) {
  for (size_t index = 0; index < controllerCount; ++index) {
    if (!strcmp(controllers[index].id, id)) return &controllers[index];
  }
  return nullptr;
}

ControllerState *upsertController(const char *id, ChargerKind kind, const char *name) {
  ControllerState *existing = findController(id);
  if (existing) return existing;
  // The commissioned SDK can fall back to PSRAM; internal-only free bytes are not its allocation limit.
  // Account for a deque node and growth of its pointer map before admitting another runtime record.
  const size_t nodeBytes=max(sizeof(ControllerState),static_cast<size_t>(512));
  const size_t mapBytes=(controllers.size()+2)*sizeof(void*)*2;
  const size_t largest=max(static_cast<size_t>(ESP.getMaxAllocHeap()),static_cast<size_t>(ESP.getMaxAllocPsram()));
  const uint64_t available=static_cast<uint64_t>(ESP.getFreeHeap())+ESP.getFreePsram();
  if (largest<max(nodeBytes,mapBytes) || available<nodeBytes+mapBytes) return nullptr;
  controllers.emplace_back(); controllerCount = controllers.size();
  ControllerState &created = controllers.back();
  created = ControllerState{}; // Clear a reused slot so removed devices cannot leave stale telemetry behind.
  strlcpy(created.id, id, sizeof(created.id)); // Copy or format text while respecting the destination buffer size.
  strlcpy(created.name, name, sizeof(created.name)); // Copy or format text while respecting the destination buffer size.
  created.kind = kind;
  return &created;
}

/* Create configured inventory before transports connect. Offline controllers
 * remain diagnosable without appearing as live solar production. */
void beginControlEngine() {
  // loadConfiguration() already reconciled the runtime controller inventory
  // from enabled modular-device records. No model is installed implicitly.
}

static bool isChargeProtectionActive(uint16_t flags) { // Identify charge-protection flags that require an inhibit.
  // Charge undertemperature (bit 5) is deliberately excluded because the
  // The controller-managed JBD heater path handles the charge-low-temperature condition.
  return (flags & (JBD_CHARGE_BLOCK_FLAGS & ~0x0020U)) != 0;
}

bool batteryChargeProtectionLatchActive() { return chargeProtectionLatched; } // Expose only the genuine charge-protection latch, excluding automatic low-temperature recovery.
bool batteryChargeProtectionResetReady(String &reason) { // Report the same independent evidence used by the acknowledgement operation.
  if (!chargeProtectionLatched) { reason = "No battery charge-protection latch is active"; return false; } // Do not present a reset for an already-cleared latch.
  if (!batteryState.jbdFresh()) { reason = "Fresh battery feedback is required"; return false; } // Never clear a latch from stale telemetry.
  if (isChargeProtectionActive(batteryState.protectionFlags)) { reason = "Battery charge protection is still active"; return false; } // Keep the protection until the BMS flags clear.
  // Acknowledgement leaves both FETs unchanged; deliberate charge restore checks the independent recovery conditions.
  reason = "Battery charge protection can be reset"; return true; // Return readiness without starting or enabling a charger.
}

static void serviceBalancePolicy() { // Evaluate persistent imbalance for lithium only.
  if (strcmp(controllerConfig.batteryChemistry, "lifepo4")) { // Different chemistries never inherit the lithium balance request.
    balanceRequestSinceMs = balanceClearSinceMs = 0; // Discard elapsed times on a profile change.
    batteryState.balanceChargeRequired = batteryState.balanceChargeComplete = false; // Clear only advisory state, leaving all BMS protection intact.
    return; // No automatic cell balancing for uncharacterized chemistry.
  } // Track persistent cell condition and request a full balancing charge when needed.
  static uint32_t previousStart = 0, previousClear = 0, previousDelay = 0;
  if (previousStart != controllerConfig.balanceStartMv || previousClear != controllerConfig.balanceClearMv ||
      previousDelay != controllerConfig.balanceDelaySeconds) {
    balanceRequestSinceMs = balanceClearSinceMs = 0;
    previousStart = controllerConfig.balanceStartMv;
    previousClear = controllerConfig.balanceClearMv;
    previousDelay = controllerConfig.balanceDelaySeconds;
  }
  const int requestDeltaMv = controllerConfig.balanceStartMv;
  const int clearDeltaMv = controllerConfig.balanceClearMv;
  const uint32_t persistenceMs = controllerConfig.balanceDelaySeconds * 1000UL;
  if (!batteryState.cellsFresh() || !batteryState.jbdSocPct.fresh(BATTERY_STALE_MS)) {
    balanceRequestSinceMs = balanceClearSinceMs = 0; // Stale gaps do not count as persistent measured cell condition.
    return;
  }
  const float delta = batteryState.cellDeltaV();
  if (!isfinite(delta)) { balanceRequestSinceMs = balanceClearSinceMs = 0; return; } // Invalid gaps cannot establish persistence.
  const int spreadMv = lroundf(delta * 1000.0f); // Compare both thresholds in the same integer unit as the cells.
  if (spreadMv >= requestDeltaMv) { // Check whether the cell spread needs balancing.
    balanceClearSinceMs = 0; // Clear the completion timer while imbalance remains.
    if (!balanceRequestSinceMs) balanceRequestSinceMs = millis(); // Start persistence timing.
    if (!batteryState.balanceChargeRequired && millis() - balanceRequestSinceMs >= persistenceMs) { // Require a persistent spread.
      batteryState.balanceChargeRequired = true; // Allow the solar manager to override the storage ceiling.
      batteryState.balanceChargeComplete = false; // Prevent intentional auxiliary discharge until balance completes.
      logEvent("warning", "balance", String("Cell balance charge required; delta is ") + String(delta * 1000.0f, 0) + " mV"); // Record the request.
    }
  } else { // Handle a cell spread below the request threshold.
    balanceRequestSinceMs = 0; // Reset the imbalance persistence timer.
    if (batteryState.balanceChargeRequired && spreadMv <= clearDeltaMv && batteryState.jbdSocPct.value >= 100.0f) { // A full-charge exception cannot complete merely at the ordinary storage ceiling.
      if (!balanceClearSinceMs) balanceClearSinceMs = millis(); // Start completion persistence timing.
      if (millis() - balanceClearSinceMs >= persistenceMs) { // Require stable completion.
        batteryState.balanceChargeRequired = false; // Release the storage ceiling override.
        batteryState.balanceChargeComplete = true; // Permit explicitly enabled post-balance auxiliary use.
        logEvent("info", "balance", String("Balance request cleared at 100% SOC; sustained cell spread ") + String(delta * 1000.0f, 0) + " mV"); // Describe measured completion evidence, not an assumed BMS balancing mechanism.
      }
    } else { // Loss of either completion condition restarts the measured persistence interval.
      balanceClearSinceMs = 0; // Reset completion persistence timing.
    }
  }
}

static void serviceBatteryHeater() {
  if (!controllerConfig.batteryHeaterControlEnabled || controllerConfig.batteryHeaterMode == BatteryHeaterMode::OFF) {
    if (batteryState.heaterTimedRequested || batteryState.heaterTimedWaiting) {
      String released;
      requestJbdHeater(false, controllerConfig.batteryHeaterStartC, controllerConfig.batteryHeaterStopC, released);
    }
    heaterPolicyTargetKnown = heaterPolicyTargetOn = false;
    heaterPolicyRetryMs = 0;
    return;
  }
  String result;
  if (!batteryState.jbdFresh() ||
      !batteryState.temperaturesFresh() || !batteryState.hardwareIdLive || !batteryState.heaterProtocolSupported) {
    requestJbdHeater(false, controllerConfig.batteryHeaterStartC, controllerConfig.batteryHeaterStopC, result);
    heaterPolicyTargetKnown = false;
    heaterPolicyTargetOn = false;
    heaterPolicyRetryMs = 0;
    return;
  }
  bool desiredOn = false; // Release the timed request unless a valid policy asks to heat.
  const char *thermalStop = nullptr; // Keep a thermal stop distinct from the operator selecting Off.
  if (controllerConfig.batteryHeaterMode == BatteryHeaterMode::ON) desiredOn = true;
  else if (controllerConfig.batteryHeaterMode == BatteryHeaterMode::AUTOMATIC) {
    thermalStop = automaticHeaterStopReason(); // Decide with the same live input the timed worker checks before transmission.
    desiredOn = thermalStop == nullptr; // Let only the shared decision start or continue Auto.
  } // Manual and released operation have no thermostat demand.
  const bool changed = !heaterPolicyTargetKnown || heaterPolicyTargetOn != desiredOn;
  const bool ok = requestJbdHeater(desiredOn, controllerConfig.batteryHeaterStartC, controllerConfig.batteryHeaterStopC, result);
  heaterPolicyTargetKnown = true;
  heaterPolicyTargetOn = desiredOn; // Preserve policy hysteresis, not a claim that the actuator is running.
  heaterPolicyRetryMs = 0;
  if (!ok || thermalStop) { // Refresh an obsolete status even when the selected mode has not changed.
    const char *reason = thermalStop ? thermalStop : result.c_str(); // Keep the reason that actually prevented a request.
    if (strcmp(batteryState.heaterControlResult, reason)) { // Keep a stable timestamp for an ongoing block.
      strlcpy(batteryState.heaterControlResult, reason, sizeof(batteryState.heaterControlResult)); // Replace the previous cycle's message.
      batteryState.heaterControlSampleMs = millis(); // Expose when the new block began.
    } // Avoid repeated log or timestamp churn.
  } // Acknowledgements remain owned by the timed worker. // Preserve the reason on the diagnostic page when policy releases a cycle.
  if (changed) logEvent(ok ? "info" : "warning", "jbd_heater", thermalStop ? String(thermalStop) : result); // Record the actual thermal limit or the operator request.
}

/* Automatic safety state machine: serious JBD flags latch inhibition and low
 * temperature needs continuous safe data before clearing. Only real
 * controlOnline paths receive writes; unavailable charger paths stay read-only. */
struct CabinHeatCycle { // Calculate only thermostat demand. This value never asserts that the furnace is running.
  bool valid=false,requested=false; // A new or invalidated sensor must establish a fresh rest interval.
  uint32_t changedMs=0; // Unsigned elapsed milliseconds tolerate rollover.
  const char *manualReason="Furnace output unavailable"; // Explain the current equipment decision on the relay control.
  uint32_t stoppedMs=0; // Preserve the last real heat release across thermostat changes for manual rest timing.
  char mode[7]={},owner[24]={}; // Never inherit another instrument's duty cycle.
  uint8_t channel=0; // A changed relay must start its own minimum rest interval.
  uint8_t unit=0; // Re-addressing a sensor retires the previous cycle.
  void update(const ControllerConfiguration::CabinProfile &profile, const char *id, uint8_t address, float ambient, bool assigned, uint32_t now){ // A missing sample is represented by NaN.
    if (!assigned || !id || !*id || !address || !profile.valid() || !strcmp(profile.mode,"off") || !isfinite(ambient) || ambient < -40.0f || ambient > 85.0f) { // Off and invalid readings override both minimum times.
      valid=false;requested=false;changedMs=now;return; // A recovered instrument must start again at rest.
    } // End unavailable release.
    if (!valid || channel!=profile.outputChannel || strcmp(owner,id) || address!=unit || strcmp(mode,profile.mode)){ // Mode and identity changes cannot carry a previous heat request.
      channel=profile.outputChannel; // Retain the exact mapping for demand and readback.
      strlcpy(owner,id,sizeof(owner));unit=address;strlcpy(mode,profile.mode,sizeof(mode)); // Bind one sensor and heat policy.
      changedMs=now;valid=true;requested=false;return; // Start with the full off interval.
    } // End restart of thermostat timing.
    const float target=!strcmp(mode,"freeze")?profile.freezeC:profile.targetC; // Each mode uses only its own target.
    const uint32_t minimumMs=1000UL*(requested?profile.minimumOnS:profile.minimumOffS); // Convert once without narrowing delays.
    if (uint32_t(now-changedMs)<minimumMs) return; // Suppress short cycles while the sample remains valid.
    const bool next=requested ? ambient<target : lroundf(ambient*10.0f)<=lroundf((target-profile.differentialC)*10.0f); // The instrument resolves tenths, including negative values.
    if (next!=requested){requested=next;changedMs=now;} // A stable measurement cannot restart either timer.
  } // End cycle evaluation.
}; // End independent cabin policy.
static CabinHeatCycle cabinCycle; // State belongs to the normal control task.
bool cabinHeatOutputAvailable(){ // Firmware supports an optional heat call without assuming a particular output.
  const uint8_t relay=controllerConfig.furnace.outputChannel; // Zero is an unassigned function.
  return relay>=1 && relay<=8 && controllerConfig.transfer.design!=TransferDesign::UNCONFIRMED && !controllerConfig.transfer.owns(relay) && !boardOutputMode(relay); // Exclude reserved relays and manual overrides.
} // End furnace ownership check.
static bool furnaceDriverCurrent(uint8_t relay,uint32_t now){ // Require the same fresh expander evidence as the AC command paths.
  if (!relay || relay>8 || !boardOutputExpanderOnline() || !localIoState.outputLatchKnown || !localIoState.outputPinsKnown) return false; // Missing feedback never substitutes for an inactive output.
  if (!localIoState.relaySampleMs || uint32_t(now-localIoState.relaySampleMs)>350UL) return false; // Ignore an old image after a bus outage.
  const uint8_t i=relay-1; // The configuration counts from one.
  return localIoState.outputRequestedHigh[i]==localIoState.outputLatchHigh[i] && localIoState.outputLatchHigh[i]==localIoState.outputPinHigh[i]; // Confirm only the board driver, never combustion.
} // End driver check.
static ControllerConfiguration::CabinProfile activeFurnaceProfile(){ // Keep the selected temperature, feedback and minimum cycle times intact.
  auto p=controllerConfig.furnace;const int8_t demand=relayOverrides.mode(p.outputChannel); // Temporary heat uses the assigned thermostat.
  if(demand<0)strlcpy(p.mode,"off",sizeof(p.mode)); // Off overrides a scheduled call without writing a thermostat mode.
  return p; // Never write temporary operation to settings.
} // End temporary thermostat selection.
static void serviceCabinHeat(uint32_t now){ // Run under the existing control lock, without another task or timer.
  const auto profile=activeFurnaceProfile(); // Use the active request for this heat cycle.
  const uint8_t relay=profile.outputChannel; // An unconfigured installation never touches the expander here.
  const bool assigned=cabinHeatOutputAvailable(); // Never drive another function's relay.
  const auto *inside=assigned?climateDevice("Cabin"):nullptr; // Resolve the configured temperature source only once for this relay cycle.
  const auto *sample=inside?freshClimateSensor(inside):nullptr; // Keep a disconnected sensor distinct from an installation without a thermostat.
  const bool usable=assigned && furnaceDriverCurrent(relay,now); // A changed or failed driver must earn a fresh rest period.
  const bool prior=cabinCycle.requested; // Record transitions only.
  if(relayOverrides.mode(relay)>0){ // Manual heat bypasses the thermostat schedule, never its temperature or restart limits.
    const bool terminalOnly=!strcmp(profile.mode,"off") && !inside && isnan(profile.targetC) && isnan(profile.freezeC); // An assigned output can be operated before a thermostat has been set up.
    const bool temperatureKnown=sample && isfinite(sample->temperatureC.value) && sample->temperatureC.value>=-40.0f && sample->temperatureC.value<=85.0f; // A configured thermostat still requires a fresh valid reading.
    const bool warmEnough=temperatureKnown && isfinite(profile.targetC) && sample->temperatureC.value>=profile.targetC; // Keep the installed temperature stop in manual operation.
    const bool rested=prior || uint32_t(now-cabinCycle.stoppedMs)>=1000UL*profile.minimumOffS; // A temporary switch cannot shorten the equipment rest interval.
    const bool valid=usable && profile.valid() && (terminalOnly || (temperatureKnown && isfinite(profile.targetC))); // An unset schedule is independent of the relay, a lost sensor is not.
    cabinCycle.manualReason=!usable?"Furnace output unavailable":!terminalOnly&&!temperatureKnown?"Check inside sensor":!valid?"Check furnace settings":!rested?"Furnace cooling down":warmEnough?"Inside at target":"Relay stayed off"; // Explain an actual denied operation.
    cabinCycle.valid=valid && !terminalOnly; // A relay indication alone never establishes a valid thermostat cycle.
    cabinCycle.requested=valid && rested && !warmEnough; // Drive only while the operator's temporary On is held.
    if(cabinCycle.requested && sample){ // Only measured heating has temperature-source identity.
      cabinCycle.channel=relay; cabinCycle.unit=sample->unitId; // Keep the thermostat bound to the active sensor and relay.
      strlcpy(cabinCycle.owner,sample->id,sizeof(cabinCycle.owner)); // Reject a later sensor change as a continuation of this cycle.
      strlcpy(cabinCycle.mode,profile.mode,sizeof(cabinCycle.mode)); // Do not rewrite the saved thermostat mode.
    } // Leave a manual terminal without a sensor independent of automatic heat demand.
    if(prior!=cabinCycle.requested)cabinCycle.changedMs=now; // Preserve the last transition when handing back to Auto.
  }else{ // All non-manual decisions continue through the installed thermostat.
    cabinCycle.update(profile, sample ? sample->id : nullptr, sample ? sample->unitId : 0, sample ? sample->temperatureC.value : NAN, usable, now); // Run automatic demand or release for explicit Off.
  } // Both paths share the same guarded output driver.
  if(prior && !cabinCycle.requested)cabinCycle.stoppedMs=now; // Record an actual stop only once.
  if (!assigned) return; // Reassignment itself requires the old and new outputs to be released.
  const bool level=cabinCycle.requested==PinMap::OUTPUT_ACTIVE_HIGH; // A released relay is the off state.
  const uint8_t i=relay-1; // Access hardware feedback only for a validated relay.
  if (localIoState.outputRequestedHigh[i]!=level || !usable) { // Suppress redundant I2C writes in stable operation.
    if (!writeBoardOutput(relay,cabinCycle.requested,PinMap::OUTPUT_ACTIVE_HIGH)) { // Use the same single-owner output driver as other equipment.
      cabinCycle.valid=false; cabinCycle.requested=false; // Retry only a release until valid feedback and rest time return.
      if (prior || level==PinMap::OUTPUT_ACTIVE_HIGH) logEvent("warning","furnace","Heat request output unavailable"); // Report a lost transition once.
      return; // Failed writes cannot establish heat demand.
    } // Wait for the ordinary expander readback before reporting heat.
  } // End transition or release.
  if (prior!=cabinCycle.requested) logEvent("info","furnace",cabinCycle.requested?"Heat requested":"Heat request released"); // Distinguish requests from burner feedback.
} // End thermostat service.
String thermostatStatusJson(){ // Also available when the installation has no temperature sensor yet.
  const auto profile=activeFurnaceProfile(); // Report the exact decision being applied.
  const auto *sample = freshClimateSensor(climateDevice("Cabin")); // Match the input used by the heating cycle.
  const bool enabled = cabinHeatOutputAvailable(), current = sample != nullptr; // Separate unavailable measurements from an idle furnace.
  const bool sameCycle=current && cabinCycle.valid && cabinCycle.channel==profile.outputChannel && !strcmp(cabinCycle.mode,profile.mode) && !strcmp(cabinCycle.owner,sample->id) && cabinCycle.unit==sample->unitId; // Do not reuse demand from a replacement instrument.
  const bool available=enabled && current && furnaceDriverCurrent(profile.outputChannel,millis()) && (sameCycle || !strcmp(profile.mode,"off")); // Separate an unavailable output from an idle thermostat.
  const bool heating=available && sameCycle && cabinCycle.requested && localIoState.outputPinHigh[profile.outputChannel-1]==PinMap::OUTPUT_ACTIVE_HIGH; // A lit flame means the board confirmed the heat request.
  return String("{\"enabled\":")+(enabled?"true":"false")+",\"output\":"+profile.outputChannel+",\"mode\":\""+profile.mode+"\",\"demand_available\":"+(available?"true":"false")+",\"heat_requested\":"+(heating?"true":"false")+",\"freeze_protection\":"+((available&&!strcmp(profile.mode,"freeze"))?"true":"false")+"}"; // No running feedback is inferred.
} // End live thermostat state.
void serviceControlEngine() {
  if (millis() - lastSafetyRunMs < 500) return;
  lastSafetyRunMs = millis();
  serviceCabinHeat(lastSafetyRunMs); // Service the separate Cabin policy on the existing control cadence. // Use elapsed milliseconds since boot to track timing without waiting.

  if (!batteryState.jbdFresh()) lowTemperatureClearSinceMs = 0; // Missing evidence breaks the continuous safe interval.
  serviceBalancePolicy(); // Update cell-driven balance policy before solar decisions use it.
  if (batteryState.jbdFresh()) {
    if (isChargeProtectionActive(batteryState.protectionFlags)) {
      if (!chargeProtectionLatched) logEvent("critical", "jbd", "Battery charge protection active"); // Record this event so it can be inspected later.
      chargeProtectionLatched = true; // Latch the measured battery charge-protection condition.
      safetyReason = "Battery charge protection active";
    }
    const bool lowTemperature = batteryState.protectionFlags & 0x0020U;
    if (lowTemperature) {
      lowTemperatureInhibit = true;
      lowTemperatureClearSinceMs = 0;
      safetyReason = "Battery charge blocked by low temperature";
    } else if (lowTemperatureInhibit) { // Handle the alternative case when the preceding condition does not apply.
      if (!lowTemperatureClearSinceMs) lowTemperatureClearSinceMs = millis();
      if (millis() - lowTemperatureClearSinceMs >= LOW_TEMPERATURE_CLEAR_MS) {
        lowTemperatureInhibit = false;
        logEvent("info", "jbd", "Low-temperature charge block cleared after 60 seconds"); // Record this event so it can be inspected later.
      }
    }
  }

  const bool inhibit = chargeProtectionLatched || lowTemperatureInhibit ||
                       (batteryState.jbdFresh() && !batteryState.chargeFet);
  if (inhibit) {
    for (size_t index = 0; index < controllerCount; ++index) {
      ControllerState &controller = controllers[index];
      if (!controller.controlOnline || !controller.enabled || controller.safetyInhibited) continue;
      String readback;
      bool ok = (controller.kind == ChargerKind::TRISTAR60 || controller.kind == ChargerKind::PROSTAR40 || controller.kind == ChargerKind::SUNSAVER_MPPT || controller.kind == ChargerKind::SMARTSOLAR30) && // Keep each supported direct charger on the same verified safety path.
                setInstalledChargerChargeEnabled(controller.id, false, readback); // Stop the installed charger through its verified transport.
      if (ok) {
        controller.safetyInhibited = true; // Keep the configured source enabled while recording the temporary battery-safety inhibit.
        controller.health = DeviceHealth::INHIBITED;
        logEvent("warning", controller.id, String("Safety disabled charging: ") + safetyReason); // Record this event so it can be inspected later.
      }
    }
  } else if (BatteryBankReading::read().canCharge() && !batteryChargeVoltageBlocked()) { // Clear a stale suspension only after bank and pack checks agree.
    for (size_t index = 0; index < controllerCount; ++index) {
      ControllerState &controller = controllers[index];
      if (!controller.safetyInhibited || !controller.controlOnline || !controller.enabled) continue;
      controller.safetyInhibited = false; // Release only the temporary hold. The normal policy owns all starts.
      if (controller.health == DeviceHealth::INHIBITED) controller.health = DeviceHealth::ONLINE; // Preserve independent faults.
      logEvent("info", controller.id, "Battery protection cleared. Charging follows the selected mode."); // Never report an unissued command.
    }
  }
  serviceBatteryHeater(); // Run the native JBD heater policy after safety state and charger protections are current.
}

void serviceCamperDcLoadsPolicy() {
  const uint8_t channel = controllerConfig.camperDcMasterOutputChannel;
  if (!channel || channel > 8) return;
  if (boardOutputMode(channel) != 0) return; // Controls-tab raw override owns RO4 until returned to Auto.

  static bool criticalShedLatched = false;
  static bool commandKnown = false;
  static bool lastCommandOn = false;
  static bool failureReported = false;

  const auto bank=BatteryBankReading::read(); // The selected bank supplies both the load thresholds and recovery.
  const bool socFresh=bank.usableSoc(); const float soc=socFresh?bank.soc:NAN; // A missing reading cannot clear a shed load.

  const bool sourceBFresh = localIoState.bAcPresentKnown && localIoState.bAcPresentSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.bAcPresentSampleMs) <= CONTROLLER_STALE_MS;
  const bool vehicleFresh = localIoState.vehiclePowerAvailableKnown && localIoState.vehiclePowerSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.vehiclePowerSampleMs) <= CONTROLLER_STALE_MS;
  const bool solarFresh = powerBalanceState.directSolarPowerW.fresh(CONTROLLER_STALE_MS) &&
      isfinite(powerBalanceState.directSolarPowerW.value);

  bool acChargerKnown = false, renogyKnown = false;
  const bool acChargerEnabled = boardOutputLogicalEnabled(controllerConfig.acChargerOutputChannel,
      controllerConfig.acChargerOutputActiveHigh, acChargerKnown);
  const bool renogyEnabled = boardOutputLogicalEnabled(controllerConfig.renogyOutputChannel,
      controllerConfig.automationOutputsActiveHigh, renogyKnown);

  const bool chargingMeasured=isfinite(bank.amps) && bank.amps>1.0f; // Net charging at the bank can justify keeping loads available.
  const bool usableAcChargePath = sourceBFresh && localIoState.bAcPresent && acChargerKnown && acChargerEnabled;
  const bool usableVehicleChargePath = vehicleFresh && localIoState.vehiclePowerAvailable && renogyKnown && renogyEnabled;
  const bool usableSolar = solarFresh && powerBalanceState.directSolarPowerW.value > 25.0f;
  const bool usableCharging = chargingMeasured || usableAcChargePath || usableVehicleChargePath || usableSolar;
  const bool availabilityKnown = chargingMeasured || solarFresh ||
      (sourceBFresh && (!localIoState.bAcPresent || acChargerKnown)) ||
      (vehicleFresh && (!localIoState.vehiclePowerAvailable || renogyKnown));

  bool heldOutputKnown = false;
  const int8_t mode=relayOverrides.effective(channel,controllerConfig.camperDcMode); // Keep critical discharge shedding in the manual path.
  const bool heldOutputOn = mode == 2 &&
      boardOutputLogicalEnabled(channel, controllerConfig.camperDcMasterOutputActiveHigh, heldOutputKnown);
  if (mode == 2 && !heldOutputKnown) return;
  bool desiredOn = mode == 2 ? heldOutputOn : mode > 0 ||
      (mode == 0 && controllerConfig.operatingMode == OperatingMode::ACTIVE);
  if (!desiredOn) {
    criticalShedLatched = false;
    desiredOn = false;
  } else {
    if (criticalShedLatched) {
      if (socFresh && soc >= controllerConfig.criticalLoadRestoreSocPct) {
        criticalShedLatched = false;
        logEvent("info", "camper_dc_loads", String("Camper DC Loads restored after battery recovery to ") + String(soc, 1) + "% SOC");
      }
    } else if (socFresh && soc <= controllerConfig.criticalLoadShedSocPct && availabilityKnown && !usableCharging) {
      criticalShedLatched = true;
      logEvent("warning", "camper_dc_loads", String("Camper DC Loads shed at critical battery SOC ") + String(soc, 1) + "% with no usable charging source");
    }
    desiredOn = !criticalShedLatched;
  }

  bool known = false;
  const bool currentlyOn = boardOutputLogicalEnabled(channel, controllerConfig.camperDcMasterOutputActiveHigh, known);
  if (known && currentlyOn == desiredOn) {
    commandKnown = true;
    lastCommandOn = desiredOn;
    failureReported = false;
    return;
  }
  if (!writeBoardOutput(channel, desiredOn, controllerConfig.camperDcMasterOutputActiveHigh)) {
    if (!failureReported) {
      logEvent("error", "camper_dc_loads", "Camper DC Loads output command was not confirmed");
      failureReported = true;
    }
    return;
  }
  failureReported = false;
  if (!commandKnown || lastCommandOn != desiredOn) {
    logEvent("info", "camper_dc_loads", String("Camper DC Loads -> ") + (desiredOn ? "ON" : "OFF") +
        (controllerConfig.operatingMode == OperatingMode::STORAGE ? " (Storage)" : criticalShedLatched ? " (critical battery shed)" : " (Active Camping)"));
  }
  commandKnown = true;
  lastCommandOn = desiredOn;
}

bool acknowledgeSafetyLatch(String &reason) { // Clear only the genuine charge-protection latch after independent safe feedback.
  if (!batteryChargeProtectionResetReady(reason)) { logEvent("warning", "controls", String("Safety latch acknowledgement refused: ") + reason); return false; } // Return the concrete blocked condition to Controls.
  chargeProtectionLatched = false; // Clear the measured protection latch after safe operator acknowledgement.
  safetyReason = "Safe; operator acknowledged latch"; // Update the status without sending a battery command.
  logEvent("info", "controls", "Battery charge protection acknowledged"); // Record this event so it can be inspected later.
  reason = "Battery charge protection latch cleared"; // Report the acknowledged result without implying charger startup.
  return true; // The reset changes only the latch state.
}

static String controlJsonField(const String &body, const char *field) {
  String needle = String('"') + field + "\"";
  int start = body.indexOf(needle);
  if (start < 0) return "";
  start = body.indexOf(':', start + needle.length());
  if (start < 0) return "";
  while (++start < static_cast<int>(body.length()) && isspace(body[start])) {} // Continue only while this condition holds.
  if (body[start] == '"') {
    int end = body.indexOf('"', start + 1);
    return end > start ? body.substring(start + 1, end) : "";
  }
  int end = start;
  while (end < static_cast<int>(body.length()) && body[end] != ',' && body[end] != '}') ++end; // Continue only while this condition holds.
  String value = body.substring(start, end);
  value.trim();
  return value;
}

/* Manual lifecycle: parse narrow command, apply JBD safety checks, route the protocol
 * write, require acknowledgement/readback, and log request ID plus outcome. */
static void setGeneratorAutomaticMode(bool enabled) {
  generatorState.recoveryTargetReached = false; // A handover starts a fresh demand decision.
  controllerConfig.generatorAutomaticEnabled = enabled;
  const bool stopping = generatorState.phase == GeneratorPhase::COOLDOWN || generatorState.phase == GeneratorPhase::STOPPING;
  if (enabled) {
    generatorState.manualRequest = false;
    // Selecting Auto changes ownership; it does not acknowledge an existing sequencing fault.
  }
  else {
    generatorState.automaticRequest = false;
    if (generatorState.commandOn && !stopping && generatorState.phase != GeneratorPhase::FAULT) generatorState.manualRequest = true;
  }
}

static const char *inverterRemoteModeText() {
  switch (controllerConfig.inverterRemote.mode) {
    case InverterRemoteMode::MAINTAINED: return "maintained";
    case InverterRemoteMode::PULSE_TOGGLE: return "pulse_toggle";
    case InverterRemoteMode::UNCONFIGURED: return "unconfigured";
  }
  return "unconfigured";
}

static bool inverterRemoteGate(const ModularDeviceRecord *&record, uint8_t &input, uint8_t &output, String &reason) {
  record = findModularDevice("inverter");
  input = output = 0;
  if (!controllerConfig.inverterRemote.valid() || controllerConfig.inverterRemote.mode == InverterRemoteMode::UNCONFIGURED) {
    reason = "Inverter remote mode, pulse duration, or feedback timeout is invalid or unconfigured";
    return false;
  }
  if (!record || !record->enabled || record->family != ModularDeviceFamily::LOCAL_IO || strcmp(record->type, "Inverter") ||
      !localDeviceChannels(*record, input, output) || !input || !output ||
      input != controllerConfig.aAcPresentInputChannel || output != controllerConfig.inverterOutputChannel ||
      !controllerConfig.inverterFeedbackEnabled) {
    reason = "Enabled inverter record needs assigned remote output and AC-present feedback";
    return false;
  }
  if (output == controllerConfig.generatorOutputChannel || isAtsOutputChannel(output) ||
      !validIoAssignmentChannels(controllerConfig) || !boardOutputExpanderOnline()) {
    reason = "Inverter remote output is unavailable or conflicts with another configured function";
    return false;
  }
  return true;
}

static bool inverterAcFeedbackFresh() {
  inverterRemoteState.feedbackFresh = controllerConfig.inverterFeedbackEnabled &&
      controllerConfig.aAcPresentInputChannel && localIoState.aAcPresentKnown &&
      localIoState.aAcPresentSampleMs && static_cast<uint32_t>(millis() - localIoState.aAcPresentSampleMs) <= 1000UL;
  inverterRemoteState.feedbackOn = inverterRemoteState.feedbackFresh && localIoState.aAcPresent;
  return inverterRemoteState.feedbackFresh;
}

static bool inverterStartAllowedByTransfer() { // Share one start decision between the direct command and the periodic policy.
  if (!controllerConfig.transfer.dual()) return controllerConfig.transfer.design == TransferDesign::LEGACY; // Preserve the commissioned legacy interface only.
  const auto step = atsState.pair.step; // Use the same phase as the contactor writer.
  if (step == ContactorSequence::Step::OPENING && atsState.pair.pending == AtsSource::OFF) return false; // Initial release has not yet proved both positions open and output clear.
  return installedTransferTiming.valid() && controllerConfig.validTransferMap() && // Validate the electrical map independently of network activity.
      !atsState.releaseUnverified && step != ContactorSequence::Step::FAULT && step != ContactorSequence::Step::LOCKED; // Keep uncertain releases and faults from starting a second supply.
} // Shutdown and pulse release remain independent of the start gate.

static bool requestInverterRemotePower(bool desiredOn, ControlResult &result, bool switchingOnly) {
  const ModularDeviceRecord *record = nullptr;
  uint8_t input = 0, output = 0;
  String reason;
  if (!inverterRemoteGate(record, input, output, reason)) {
    result.message = reason;
    strlcpy(inverterRemoteState.reason, reason.c_str(), sizeof(inverterRemoteState.reason));
    return false;
  }
  const bool activeHigh = localDeviceOutputActiveHigh(*record);
  if (boardOutputMode(output) != 0) {
    result.message = "Return the inverter remote output to Auto before using inverter control";
    strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
    return false;
  }
  if (desiredOn && !inverterStartAllowedByTransfer()) { // Stop a direct start before changing the target or asserting a toggle.
    result.message = "Inverter start unavailable. Check the transfer switch."; // Explain the refusal at the point of use.
    strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason)); // Match the equipment status to the rejected request.
    return false; // Leave the saved mode and the output untouched.
  } // Existing battery checks still apply to permitted starts.
  const float minimumSocForRequest = switchingOnly ? controllerConfig.inverterSoc.reservePct : controllerConfig.inverterSoc.cutoffPct;
  const auto bank=BatteryBankReading::read(); // Use the same SOC source as the automatic inverter policy.
  if (desiredOn && (!controllerConfig.inverterSoc.valid() || !bank.canDischarge() || bank.soc<=minimumSocForRequest)) { // Refuse a start below the configured reserve or under pack protection.
    result.message = switchingOnly ?
        "Fresh safe battery data above the emergency ATS reserve are required before inverter transfer" :
        "Fresh safe battery data above the configured inverter cutoff are required before On";
    strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
    return false;
  }
  const bool feedbackFresh = inverterAcFeedbackFresh();
  if (controllerConfig.inverterRemote.mode == InverterRemoteMode::PULSE_TOGGLE) {
    if (!feedbackFresh) {
      result.message = "Fresh inverter AC-present feedback is required before a toggle pulse";
      strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
      return false;
    }
    if (inverterRemoteState.pulseActive) {
      if (inverterRemoteState.targetKnown && inverterRemoteState.targetOn == desiredOn) {
        result.accepted = true;
        result.message = "Inverter toggle pulse is active; waiting for feedback";
      } else result.message = "Wait for the active inverter toggle pulse to finish";
      return result.accepted;
    }
    if (inverterRemoteState.pulseAwaitingFeedback) {
      if (inverterRemoteState.feedbackOn == inverterRemoteState.targetOn) {
        inverterRemoteState.pulseAwaitingFeedback = false;
        inverterRemoteState.feedbackWaitActive = false;
        inverterRemoteState.feedbackFailureNotified = false;
      } else {
        result.message = "Previous inverter toggle pulse is not confirmed; no repeat pulse was sent";
        strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
        return false;
      }
    }
    inverterRemoteState.targetKnown = true;
    inverterRemoteState.targetOn = desiredOn;
    if (inverterRemoteState.feedbackOn == desiredOn) {
      result.accepted = result.acknowledged = result.readbackMatched = true;
      result.message = desiredOn ? "Inverter AC is already confirmed on" : "Inverter AC is already confirmed off";
      strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
      return true;
    }
    // Own a bounded release before attempting assertion: even a failed write
    // or readback may have changed the physical output.
    inverterRemoteState.pulseActive = true;
    inverterRemoteState.pulseStartedMs = millis();
    inverterRemoteState.pulseDurationMs = controllerConfig.inverterRemote.pulseDurationMs;
    inverterRemoteState.pulseOutputChannel = output;
    inverterRemoteState.pulseOutputActiveHigh = activeHigh;
    inverterRemoteState.outputRequestedOn = true;
    inverterRemoteState.outputKnown = false;
    inverterRemoteState.pulseAwaitingFeedback = false;
    inverterRemoteState.feedbackWaitActive = false;
    inverterRemoteState.feedbackFailureNotified = false;
    bool level = false;
    const bool wrote = writeBoardOutput(output, true, activeHigh);
    const bool read = readBoardOutput(output, level);
    inverterRemoteState.outputKnown = read && level == activeHigh;
    if (!wrote || !read || level != activeHigh) {
      result.message = "Inverter toggle assertion/readback is uncertain; bounded release is armed and another pulse is blocked";
      strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
      return false;
    }
    result.accepted = result.readbackMatched = true;
    result.message = "Inverter toggle pulse output confirmed; bounded release is armed and inverter AC feedback is pending";
    strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
    return true;
  }

  const bool targetChanged = !inverterRemoteState.targetKnown || inverterRemoteState.targetOn != desiredOn;
  inverterRemoteState.targetKnown = true;
  inverterRemoteState.targetOn = desiredOn;
  if (targetChanged || !inverterRemoteState.feedbackWaitActive) {
    inverterRemoteState.feedbackWaitStartedMs = millis();
    inverterRemoteState.feedbackWaitActive = true;
    inverterRemoteState.feedbackFailureNotified = false;
  }
  bool level = false;
  const bool currentKnown = readBoardOutput(output, level);
  const bool currentOn = currentKnown && level == activeHigh;
  const bool wrote = currentKnown && currentOn == desiredOn ? true : writeBoardOutput(output, desiredOn, activeHigh);
  const bool read = readBoardOutput(output, level);
  const bool matched = wrote && read && level == (desiredOn == activeHigh);
  inverterRemoteState.outputKnown = matched;
  inverterRemoteState.outputRequestedOn = desiredOn;
  result.accepted = result.readbackMatched = matched;
  result.acknowledged = matched && feedbackFresh && inverterRemoteState.feedbackOn == desiredOn;
  if (result.acknowledged) {
    inverterRemoteState.feedbackWaitActive = false;
    inverterRemoteState.feedbackFailureNotified = false;
  }
  result.message = !matched ? "Inverter maintained output could not be confirmed" :
      result.acknowledged ? (desiredOn ? "Inverter AC on is confirmed" : "Inverter AC off is confirmed") :
      "Inverter output latch is confirmed; fresh AC-present feedback has not confirmed the state";
  strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
  return matched;
}

#include "InverterPolicy.h" // Inverter feedback, automatic takeover, battery cutoff and protection priority.
static void retainInverterTargetWithoutAuto() {
  // Keep the current request under normal battery protection; do not switch it.
  if (inverterRemoteState.targetKnown)
    controllerConfig.inverterManualMode = inverterRemoteState.targetOn ? 1 : -1;
  else if (inverterAcFeedbackFresh())
    controllerConfig.inverterManualMode = inverterRemoteState.feedbackOn ? 1 : -1;
}

void initializeControlModesFor(ControllerConfiguration &configuration) { // Keep the owner's startup Auto policy shared by live startup and detached settings reconciliation.
  configuration.camperDcMode = 0; // Return camper DC control to Auto at startup.
  configuration.inverterManualMode = 0; // Clear the previous inverter manual selection.
  configuration.inverterRemote.automaticSocEnabled = configuration.inverterRemote.configured(); // Select Auto only for an assigned mode with valid timing.
  configuration.generatorManualMode = 0; // Clear a previous generator manual request.
  configuration.generatorAutomaticEnabled = true; // Restore generator Auto under its existing safety gates.
}
void initializeControlModes() { initializeControlModesFor(controllerConfig); } // Apply the same policy to the running controller during ordinary boot.

void applyOperatingModeSelection(OperatingMode mode) {
  controllerConfig.operatingMode = mode;
  if (mode != OperatingMode::STORAGE) return;
  StorageEntry::release(controllerConfig); // Both normal overrides end before the next policy pass.
  atsState.pair.inverterRunRequested = false; // Retire the temporary inverter demand when Storage takes over.
  if (controllerConfig.transfer.dual() && atsState.pair.request == AtsSource::INVERTER) atsState.pair.request = AtsSource::AUTO; // Let Storage choose Line Power or no supply.
  inverterRemoteState.targetKnown = false;
  inverterRemoteState.feedbackFailureNotified = false;
  atsState.returnToBPending = false;
  atsState.returnToBFailed = false;
}

bool translateAtsSourceCommand(String &target, String &operation, String &value, String &error) {
  if (target != "ats" || operation != "source") return true;
  if (value != "source-a" && value != "source-b" && value != "auto") {
    error = "Choose Source A, Source B or Auto"; return false;
  }
  if (value == "source-b" && !(localIoState.bAcPresentKnown && localIoState.bAcPresentSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.bAcPresentSampleMs) <= 1500UL && localIoState.bAcPresent)) {
    error = "Source B AC must be present before requesting transfer to B"; return false;
  }
  target = "inverter";
  operation = value == "auto" ? "automatic" : "power";
  value = value == "auto" ? "true" : value == "source-a" ? "on" : "off";
  return true;
}

static bool saveChargerChoice(const String &target,int8_t requested) { // One commit boundary for solar, AC and vehicle chargers.
  auto *item=findModularDevice(target.c_str()); // Capture by stable identity before releasing control state.
  if(!item||!item->enabled||!configurationLoadCompleted){configurationSaveFailure="Charger settings are unavailable.";return false;} // Reject changes without a loaded owner.
  ChargerSelection change;strlcpy(change.id,item->id,sizeof(change.id)); // Copy only the identity and modes, never a live registry pointer.
  change.previous=item->controlMode;change.requested=requested; // Stops take effect immediately. Releases wait for confirmation.
  if(requested<0||!settingsHasUnifiedGeneration()){ // Legacy persistence is synchronous under the state lock.
    for(auto &entry:modularDevices)if(change.matches(entry)){entry.controlMode=requested;break;} // Publish a stop before card access.
    const bool saved=saveConfiguration(); // Preserve the established journal and legacy save path.
    if(!saved&&requested>=0)for(auto &entry:modularDevices)if(entry.used&&target==entry.id){entry.controlMode=change.previous;break;} // Restore a rejected legacy selection.
    return saved; // A failed stop remains in effect in memory.
  } // The active card path below never exposes a pending enable.
  String error;configurationSaveAttempted=true; // Record a separate storage outcome from physical feedback.
  const bool saved=saveChargerSelectionToCard(change,error); // Keep the previous setting throughout the unlocked interval.
  if(saved)for(auto &entry:modularDevices)if(change.matches(entry)){ // Reacquire the matching device after storage.
    entry.controlMode=requested;registryLastWriteOk=true;configurationSaveFailure="";return true; // This is the first instant automatic control may observe the release.
  } // A concurrent change cannot turn an old request into an enable.
  registryLastWriteOk=false;configurationSaveFailure=error.length()?error:"Charger changed while saving. Refresh to check its status."; // Do not report success for an unmatched device.
  return false; // The prior control setting remains in force.
} // Only the normal battery and charger policies can authorize a start.
static String firmwareBootIdentity(); // Share the boot identity already used by the dashboard.
static String transferResetId(); // Bind a deliberate Off acknowledgement to a single transfer fault.
static bool transferResetReady(); // Reject an old observation at the command boundary.

static String relayViewId(){ // Bind a temporary command to the boot and the switch state the operator saw.
  return firmwareBootIdentity()+"-"+String(relayOverrides.revision); // Never persist a page identity.
} // End relay view identifier.
static const char *relayAssignment(uint8_t ch){ // Resolve equipment by the same physical map used by local_io.
  const auto &c=controllerConfig; // Do not infer the equipment from its factory channel.
  if(!ch || ch>8 || c.transfer.design==TransferDesign::UNCONFIRMED)return ""; // A disconnected output has no operating function.
  if(c.transfer.owns(ch))return ch==c.transfer.inverter?"inverter-contactor":"line-power-contactor"; // Both contactors use a single source choice.
  if(ch==c.inverterOutputChannel)return "inverter-remote"; // Remote power is independent of contactor position.
  if(ch==c.acChargerOutputChannel)return "ac-charger-enable"; // Charger permission still evaluates the measured supply.
  if(ch==c.renogyOutputChannel)return "renogy-enable"; // Vehicle power remains a charger input.
  if(ch==c.camperDcMasterOutputChannel)return "camper-dc"; // Keep load shedding active.
  if(ch==c.fanOutputChannel)return "fan"; // Use the installed fan polarity.
  if(ch==c.furnace.outputChannel)return "furnace"; // Keep the thermostat and its feedback together.
  if(ch==c.generatorOutputChannel)return "generator"; // Retain any configured generator control.
  if(ch==c.atsTransferAssistOutputChannel && !c.transfer.dual())return "ats-transfer-assist"; // Only the older hardware uses this role.
  if(ch==c.spareOutputChannel)return "spare-output"; // A configured spare is a board output.
  return ""; // An old page must not operate a reassigned channel.
} // End assignment lookup.
static void releaseRelayRequest(uint8_t ch){ // Return one physical relay to Auto without changing saved settings.
  if(!ch || ch>8 || (!relayOverrides.mode(ch) && !boardOutputMode(ch)))return; // A duplicate exit is harmless.
  const char *role=relayAssignment(ch); // Refresh the current assignment without moving the manual output.
  if (controllerConfig.transfer.owns(ch)) relayOverrides.contactorReturned=true; // A Manual change is not a failed automatic pickup.
  relayOverrides.set(ch,0,"",nullptr,0); // Clear only this channel's page ownership.
  if(boardOutputMode(ch)){ // Release the current page's direct output level.
    String reply; // Keep the existing output handback result local to this row.
    setBoardOutputMode(ch,0,reply); // Assigned outputs resume policy and an unused output returns inactive.
  } // End physical ownership release.
  if(role && !strcmp(role,"fan"))fanPolicyLastServiceMs=millis()-FAN_POLICY_SAMPLE_MS; // Recheck the fan policy on the next normal pass.
  if(role && (!strcmp(role,"ac-charger-enable") || !strcmp(role,"renogy-enable")))morningstarPolicyDue.store(true,std::memory_order_release); // Recalculate automatic charger demand after handback.
} // End independent relay handback.
static void serviceRelayOverrides(uint32_t now,const char *leaving){ // Called on every control pass and immediately for an explicit exit.
  bool released=false; // Emit one transition even when the page held several outputs.
  for(uint8_t ch=1;ch<=8;++ch){ // Walk only eight bounded slots with no allocation in the idle path.
    const auto &r=relayOverrides.rows[ch-1]; // Slot ownership is independent of the client connection.
    if(!r.mode)continue; // Inactive channels have no work.
    if(r.expired(now)||r.ownedBy(leaving)){releaseRelayRequest(ch);released=true;} // Only page exit or loss of its heartbeat ends a manual output.
  } // End channel sweep.
  if(leaving&&!released)++relayOverrides.revision; // Invalidate an in-flight click even if the exit message overtakes it.
  if(released)logEvent("info","relay_control","Temporary relay control ended"); // Never log the page identifier or heartbeat.
} // End normal and lost-page release.
static ControlResult selectTransferSource(const String &value,ControlResult result,bool temporary){ // Both Controls surfaces use the same interlocked transfer request.
    if (!controllerConfig.transfer.dual()) { result.message = "Transfer unavailable."; return result; } // Reject an unknown installation.
    if (value != "off" && value != "source-a" && value != "source-b" && value != "auto") { result.message = "Choose Off, Line Power, Inverter or Auto."; return result; } // A bad request must never default to automatic pickup.
    auto &pair = atsState.pair; // Keep one owner for transfer demand and feedback.
    const bool stop = value == "off"; // A stop takes effect even if its restart preference cannot be saved.
    auto canResume = [&]() { // Recheck the same operating conditions after the card transaction releases the state lock.
      if (!controllerConfig.transfer.dual()) { result.message = "Transfer unavailable."; return false; } // Recheck the hardware selection after saving.
      if (!installedTransferTiming.valid()) { result.message = "Invalid transfer timing."; return false; } // Never allow a missing qualification or separation interval.
      if (atsState.releaseUnverified || pair.step == ContactorSequence::Step::FAULT) { result.message = "Check the transfer switch before restarting."; return false; } // A new request cannot clear a transfer fault.
      return true; // The sequencer still checks physical feedback before pickup.
    }; // End of source request validation.
    if (stop) { pair.request = AtsSource::OFF; pair.inverterRunRequested = false; } // Cancel transfer demand before any slow card access.
    else if (!canResume()) return result; // Never persist a rejected Auto request.
    if (!temporary && (stop || value == "auto") && (pair.restartSaveFailed || controllerConfig.transfer.keepOffOnRestart != stop)) { // Temporary manual source requests never become boot instructions.
      const bool saved = saveUnifiedControlSetting(3, stop ? 1 : 0, result.settingsError); // Save in the existing complete SD document.
      result.settingsSaved = saved ? 1 : 0; // The dashboard distinguishes a live request from a durable setting.
      pair.restartSaveFailed = !saved; // A failed final publication can leave the candidate in memory.
      if (!saved) { // Retain the live stop and report uncertain persistence without asserting contact position.
        result.accepted = result.acknowledged = stop; // Never resume after an unsuccessful Auto save.
        result.message = stop ? "Transfer stop requested. Restart setting not saved." : "Auto could not be saved."; // Explain which part failed.
        logEvent("warning", "ats", result.message.c_str()); return result; // Keep the failure visible in diagnostics.
      } // End failed card publication.
      if (!stop && !canResume()) return result; // A fault during saving still takes priority.
    } // End of startup preference update.
    if (!stop) pair.request = value == "source-a" ? AtsSource::INVERTER : value == "source-b" ? AtsSource::LINE_POWER : AtsSource::AUTO; // Queue a normal interlocked source selection.
    if (value == "source-a") pair.inverterRunRequested = true; // Retain inverter demand during the later handback.
    // The source request belongs to Auto. Only the relay page and its timeout release Manual rows.
    result.accepted = result.acknowledged = true; // No contact movement is implied by accepting a request.
    result.message = value == "off" ? "Transfer stop requested" : "Source requested"; // Status polling reports the observed result.
    logEvent("info", "ats", value.c_str()); return result; // Retain the explicit stop separately from unknown supply.
} // End normal and temporary source selection.
static ControlResult temporaryRelayCommand(const String &body,ControlResult result,const String &operation,const String &value){ // Route every Controls relay switch to one independent output level.
  const String id=controlJsonField(body,"session"); // The page identifier owns temporary commands but grants no network access.
  if(!RelayOverrides::validId(id.c_str())){result.message="Invalid relay session";return result;} // Reject malformed ownership before changing an output.
  const uint32_t now=millis(); // Use one time reference for this request.
  serviceRelayOverrides(now,operation=="release"?id.c_str():nullptr); // Expire old sessions before processing a late action.
  if(operation=="release" || operation=="renew"){ // Page maintenance never creates or refreshes a relay level.
    result.accepted=result.acknowledged=operation=="release"||relayOverrides.renew(id.c_str(),now); // Release only this page's rows.
    result.message=result.accepted?"OK":"Manual control ended";return result; // The output bank remains available for separate readback.
  } // End page maintenance.
  const String view=controlJsonField(body,"view"); // On, Off and Auto must match the exact output view the operator saw.
  if(view!=relayViewId()){result.message="Relay outputs changed; read the current state";return result;} // A request from a page closed or superseded cannot retake control.
  const String channel=controlJsonField(body,"channel"); // Address one physical relay per switch.
  if(channel.length()!=1 || channel[0]<'1' || channel[0]>'8' || (value!="on" && value!="off" && value!="auto")){result.message="Choose RO1 to RO8 and On, Off or Auto";return result;} // Bound channel and action before indexing.
  const uint8_t ch=channel[0]-'0'; // Convert the displayed RO number to its one-based channel.
  const char *role=relayAssignment(ch); // Retain the displayed assignment for later policy handback only.
  if(value=="auto"){ // Release only the selected output to its current Auto owner.
    releaseRelayRequest(ch); // A cleared channel remains independent of every other relay.
    result.accepted=result.acknowledged=true;result.message="RO"+String(ch)+" returned to Auto";return result; // No saved settings are changed.
  } // End individual Auto action.
  if(!boardOutputExpanderOnline()){result.message="Relay controller is unavailable";return result;} // A physical relay command requires the output expander.
  const bool on=value=="on";const int8_t mode=on?1:-1; // Translate the switch choice to one logical relay level.
  if(!setBoardOutputMode(ch,mode,result.message))return result; // Set this board output directly without equipment or ATS policy.
  relayOverrides.set(ch,mode,role,id.c_str(),now); // Hold only this physical relay for the current page session.
  result.accepted=result.acknowledged=result.readbackMatched=true; // The direct writer confirmed both latch and output pin.
  result.message=String("RO")+ch+(on?" output on":" output off"); // Describe the relay level without claiming connected equipment operation.
  logEvent("info","relay_control",result.message); // Keep one trace of the operator's direct output command.
  return result; // Report the terminal separately from equipment feedback.
} // End direct temporary relay controls.


ControlResult submitControlCommand(const String &body) {
  ControlResult result;
  result.requestId = controlJsonField(body, "request_id");
  String target = controlJsonField(body, "target"); // ATS selection uses the same protected inverter command path.
  String operation = controlJsonField(body, "operation");
  String value = controlJsonField(body, "value");
  if (!result.requestId.length() || !target.length() || !operation.length()) {
    result.message = "request_id, target, and operation are required";
    return result;
  }
  if(target=="relay" && (operation=="temporary" || operation=="renew" || operation=="release"))return temporaryRelayCommand(body,result,operation,value); // Dashboard and private remote control share one volatile path.
  if (target == "solar_history" && operation == "start_period" && value == "confirm") { // Restrict the operation to an explicit period reset.
    result.accepted = result.acknowledged = result.readbackMatched = resetSolarPeriod(); // Report storage readback before displaying success.
    result.message = result.accepted ? "New solar period started" : "The solar period could not be saved"; // Leave the previous period visible on failure.
    return result; // Never forward this accounting command to a charger.
  } // Resume ordinary hardware commands for other targets.
  if (target == "ats" && operation == "reset_transfer") { // A deliberate return to Off is separate from a normal supply selection.
    auto &pair = atsState.pair; // A reset must never call the inverter or relay writer.
    if (!value.length() || value != transferResetId() || !transferResetReady()) { result.message = "Check the transfer switch and refresh its status."; return result; } // Reject old, mismatched or unproved requests.
    pair.request = AtsSource::OFF; pair.inverterRunRequested = false; // Cancel previous demand before any operation that releases the state lock.
    if (pair.restartSaveFailed || !controllerConfig.transfer.keepOffOnRestart) { // Avoid a write when this release already has durable Off.
      const bool saved = saveUnifiedControlSetting(3, 1, result.settingsError); // Use the existing SD transaction, never a configuration restart.
      result.settingsSaved = saved ? 1 : 0; // Distinguish the restart preference from the reset.
      if (value != transferResetId()) { result.message = "Transfer status changed. Check the current supply."; return result; } // Never mutate a replacement sequence.
      pair.restartSaveFailed = !saved; // A late publication failure still requires a verified save.
      if (!saved) { result.message = "Off could not be saved. Transfer fault remains."; return result; } // Keep the original trip visible.
    } // Recheck the complete evidence following storage.
    if (pair.request != AtsSource::OFF || !controllerConfig.transfer.keepOffOnRestart || pair.restartSaveFailed || !transferResetReady()) { // Never trust a sample from before the write.
      result.message = "Transfer feedback changed. Fault remains."; return result; // Only another deliberate request may try again.
    } // Both supplies remain deselected and the charger has no permission.
    if (linePowerControl.tripped) { // Only this existing deliberate reset may release a Line Power overload.
      if (!storeLineOverload(false)) { result.message="Line Power reset could not be saved."; return result; } // Keep both outputs inhibited on a failed save.
      logEvent("info","ats",linePowerControl.memoryFault?"Line Power memory checked. Supply remains off":"Line Power overload reset. Supply remains off"); linePowerControl=LinePowerControl{}; // Require a new selection and new measurements.
    } // End overload recovery.
    pair.pickupRequest = AtsSource::OFF; // Consume this fault identity and retire the attempted source.
    pair.releasedSinceMs = pair.lastReleasedMs = 0; // Never reuse this release window for a future transition.
    pair.enter(ContactorSequence::Step::OPEN, millis(), "Reset to Off"); // A new selection must start qualification from scratch.
    atsState.fault = false; atsState.phase = AtsPhase::WAITING_OPEN; // Publish the same idle phase as normal transfer service.
    strlcpy(atsState.reason, pair.reason, sizeof(atsState.reason)); // Keep the status coherent until the next sampled pass.
    result.settingsSaved = 1; // The startup selection is verified Off whether newly written or already saved.
    result.accepted = result.acknowledged = result.readbackMatched = true; result.message = "Transfer reset to Off"; // Never claim physical pickup or power delivery.
    logEvent("info", "ats", pair.reason); return result; // Preserve the original fault and its subsequent acknowledgement.
  } // Recovery is separate from every source command.
  if(target=="ats" && operation=="source" && controllerConfig.transfer.design!=TransferDesign::LEGACY)return selectTransferSource(value,result,false); // Equipment commands retain normal startup preference handling.
  const String sourceSelection = target == "ats" && operation == "source" ? value : String();
  if (!translateAtsSourceCommand(target, operation, value, result.message)) return result;
  if (operation == "acknowledge_safety") {
    if (target != "jbd" || value.length()) { result.message = "Battery protection reset requires target jbd and an empty value"; return result; } // Keep the battery acknowledgement scoped to its owning equipment.
    String safetyMessage; // Keep the reset outcome and any refusal reason in one command result.
    const bool cleared = acknowledgeSafetyLatch(safetyMessage); // Recheck fresh BMS evidence at the command boundary.
    result.accepted = result.acknowledged = result.readbackMatched = cleared; // A refusal is not an accepted acknowledgement.
    result.message = safetyMessage; // Publish the exact current eligibility or refusal reason.
    return result;
  }
  if (target == "inverter" && (operation == "power" || operation == "enable")) {
    const bool compatibleValue = operation == "enable" ?
        (value == "true" || value == "false" || value == "1" || value == "0") :
        (value == "on" || value == "off");
    if (!compatibleValue) {
      result.message = operation == "enable" ? "Inverter enable value must be true or false" : "Inverter power value must be on or off";
      return result;
    }
    const bool desiredOn = operation == "enable" ? (value == "true" || value == "1") : value == "on";
    requestInverterRemotePower(desiredOn, result, false);
    if (result.accepted) {
      controllerConfig.inverterRemote.automaticSocEnabled = false;
      controllerConfig.inverterManualMode = desiredOn ? 1 : -1; // Only the inverter target changes in dual mode.
      atsState.pair.inverterRunRequested = false; // A newer independent inverter command supersedes any startup demand.
      if (!controllerConfig.transfer.dual()) { // Keep legacy assist recovery independent of dual-contact feedback.
        atsState.attemptUsed = false; // Permit a new legacy attempt after a deliberate selection.
        atsState.assistAttempted = false; // Clear the previous assist result.
        atsState.returnToBFailed = false; // Clear the old return failure.
        atsState.fault = false; // Preserve every dual transfer fault.
      } // The inverter switch cannot reset the paired driver.
      if (sourceSelection == "source-a") result.message = "Switching to Source A";
      else if (sourceSelection == "source-b") result.message = "Switching to Source B";
      const bool saved = saveConfiguration(); result.settingsSaved=saved?1:0;if(!saved){result.settingsError=configurationSaveFailure;result.message += "; applied in memory; settings save failed";}
    }
    logEvent(result.accepted ? "info" : "warning", "inverter", result.message);
    return result;
  }
  if (target == "inverter" && operation == "automatic") {
    if (value != "true" && value != "false" && value != "1" && value != "0") {
      result.message = "Inverter Auto must be true or false";
      return result;
    }
    const bool enabled = value == "true" || value == "1";
    if (enabled) {
      const ModularDeviceRecord *record = nullptr;
      uint8_t input = 0, output = 0;
      String gateReason;
      if (!inverterRemoteGate(record, input, output, gateReason)) {
        result.message = gateReason.length() ? gateReason : "The inverter remote interface must be configured before enabling Auto";
        return result;
      }
    }
    String saveError;
    const bool saved = persistInverterRemoteAutomatic(enabled, saveError);
    result.settingsSaved=saved?1:0;if(!saved)result.settingsError=saveError;
    if (!saved && enabled) {
      result.message = saveError; // Keep the transaction result accurate if live settings changed before storage confirmation failed.
      logEvent("warning", "inverter", result.message);
      return result;
    }
    if (!enabled && !(saved && settingsHasUnifiedGeneration())) retainInverterTargetWithoutAuto(); // A confirmed card transaction already retained the request; keep the legacy and failed-save fallback without changing a saved value afterward.
    controllerConfig.inverterRemote.automaticSocEnabled = enabled;
    atsState.pair.inverterRunRequested = false; // Return control to the selected inverter mode.
    if (enabled) {
      controllerConfig.inverterManualMode = 0; // Release manual inverter demand.
      if (!controllerConfig.transfer.dual()) { // Auto cannot reset a dual-contact fault.
        atsState.attemptUsed = false; // Legacy mode may start a new attempt.
        atsState.assistAttempted = false; // Clear the old assist result.
        atsState.returnToBFailed = false; // Restore normal legacy priority.
        atsState.fault = false; // Reset the legacy fault only.
      } // The dual sequence retains ownership of its own state.
      inverterRemoteState.feedbackFailureNotified = false;
      inverterRemoteState.targetKnown = false; // An explicit Auto selection permits one new command.
    }
    if (!enabled && !inverterRemoteState.pulseActive && !inverterRemoteState.pulseAwaitingFeedback &&
        !inverterRemoteState.feedbackWaitActive && !inverterRemoteState.outputRequestedOn) {
      inverterRemoteState.targetKnown = false;
    }
    result.accepted = result.acknowledged = true;
    result.readbackMatched = saved;
    result.message = saved ? (enabled ? "Inverter Auto enabled" : "Inverter Auto disabled") :
        "Inverter Auto disabled in memory only; saved setting may return after restart";
    strlcpy(inverterRemoteState.reason, result.message.c_str(), sizeof(inverterRemoteState.reason));
    logEvent(saved ? "info" : "warning", "inverter", result.message);
    return result;
  }
  if (target == "camper_dc_loads" && operation == "automatic") {
    if (value != "true" && value != "false" && value != "1" && value != "0") {
      result.message = "Camper DC Loads Auto must be true or false"; return result;
    }
    if (boardOutputMode(controllerConfig.camperDcMasterOutputChannel)) {
      result.message = "Return the Camper DC Loads relay to Auto in Controls -> Outputs first"; return result;
    }
    const bool enabled = value == "true" || value == "1";
    controllerConfig.camperDcMode = enabled ? 0 : 2;
    const bool saved = saveConfiguration();
    result.settingsSaved=saved?1:0;if(!saved)result.settingsError=configurationSaveFailure;
    result.accepted = result.acknowledged = true;
    result.readbackMatched = saved;
    result.message = String("Camper DC Loads Auto ") + (enabled ? "enabled" : "disabled") +
        (saved ? "" : "; applied in memory; settings save failed");
    logEvent(saved ? "info" : "warning", "camper_dc_loads", result.message);
    return result; // Auto-off sends no output command; normal protection remains serviced.
  }
  if (target == "camper_dc_loads" && operation == "mode") {
    if (value != "on" && value != "off" && value != "auto") { result.message = "Choose On, Off or Auto"; return result; }
    if (boardOutputMode(controllerConfig.camperDcMasterOutputChannel)) { result.message = "Return the Camper DC Loads relay to Auto in Controls -> Outputs first"; return result; }
    controllerConfig.camperDcMode = value == "on" ? 1 : value == "off" ? -1 : 0;
    const bool saved = saveConfiguration();
    result.settingsSaved=saved?1:0;if(!saved)result.settingsError=configurationSaveFailure;
    serviceCamperDcLoadsPolicy();
    result.accepted = result.acknowledged = true;
    result.readbackMatched = saved;
    result.message = String("Camper DC Loads policy ") + value + (saved ? "" : "; applied in memory; settings save failed");
    logEvent(saved ? "info" : "warning", "camper_dc_loads", result.message);
    return result;
  }
  if (target == "relay" && operation == "mode") {
    const String channelText = controlJsonField(body, "channel");
    if (channelText.length()!=1 || channelText[0]<'1' || channelText[0]>'8' || (value!="on" && value!="off" && value!="auto")) {
      result.message = "Choose output 1 through 8 and On, Off or Auto"; return result;
    }
    const uint8_t channel = static_cast<uint8_t>(channelText[0] - '0');
    const bool ok = setBoardOutputMode(channel, value=="on"?1:value=="off"?-1:0, result.message);
    result.accepted = result.acknowledged = result.readbackMatched = ok;
    if (ok && channel == controllerConfig.inverterOutputChannel) {
      // Controls-tab relay commands are intentionally raw physical overrides.
      // AUTO hands RO1 back to the normal inverter/source policy.
      if (value == "auto") {
        inverterRemoteState.outputKnown = false;
        if (!inverterRemoteState.feedbackWaitActive) inverterRemoteState.targetKnown = false;
      } else {
        inverterRemoteState.pulseActive = false; // Raw control supersedes the automatic pulse owner.
        inverterRemoteState.pulseAwaitingFeedback = false;
        inverterRemoteState.feedbackWaitActive = false;
        inverterRemoteState.targetKnown = false;
        inverterRemoteState.outputKnown = true;
        inverterRemoteState.outputRequestedOn = value == "on";
      }
    }
    if (ok && channel == controllerConfig.generatorOutputChannel && value != "auto")
      generatorState.pulseActive = false;
    return result;
  }
  if (target == "system" && operation == "mode") { // Apply one common manager policy to the selected operating mode.
    OperatingMode requestedMode;
    if (value == "active" || value == "camping") requestedMode = OperatingMode::ACTIVE;
    else if (value == "storage") requestedMode = OperatingMode::STORAGE;
    else { result.message = "Mode must be active or storage"; return result; }
    const bool modeChanged = controllerConfig.operatingMode != requestedMode; // Repeated commands must not reset equipment holds.
    const bool modeSaved=persistOperatingMode(requestedMode, result.message);result.settingsSaved=modeSaved?1:0;if(!modeSaved)result.settingsError=result.message;
    if (!modeSaved) {
      logEvent("warning", "controls", result.message);
      return result;
    }
    if (modeChanged && controllerConfig.operatingMode != requestedMode) applyOperatingModeSelection(requestedMode); // Unified saves already applied the transition under lock.
    result.accepted = result.acknowledged = result.readbackMatched = true;
    result.message = String("Operating mode set to ") + operatingModeText(controllerConfig.operatingMode);
    logEvent("info", "controls", result.message); // Record this event so it can be inspected later.
    return result;
  }
  if (target == "generator") { // Route generator controls through the common sequencing manager.
    if (!controllerConfig.generatorInstalled) { result.message = "Generator is not installed/enabled"; return result; }
    bool ok = false;
    if (operation == "start") ok = requestGeneratorStart("manual dashboard command", true);
    else if (operation == "stop") ok = requestGeneratorStop("manual dashboard command");
    else if (operation == "reset_fault") { // Reset is a stopped-fault acknowledgement, never a start request.
      if (value.length()) { result.message = "Reset generator fault does not accept a power value"; return result; } // Reset cannot be repurposed as an output command.
      String resetReason; // Keep the generator's independent stopped/readback eligibility reason.
      if (!generatorFaultResetReady(resetReason)) { result.message = resetReason; return result; } // Refuse without changing the fault or output.
      String saveError; // Persist the existing Auto preference through its ordinary transaction path.
      if (!persistGeneratorAutomatic(false, saveError)) { result.message = String("Generator fault remains; Auto could not be saved: ") + saveError; return result; } // Do not clear a fault when the saved policy could return it after restart.
      setGeneratorAutomaticMode(false); // Disable automatic re-entry without energizing the output.
      controllerConfig.generatorManualMode = 0; // Remove any prior manual Start selection so reset cannot restart the generator on the next service pass.
      if (!settingsHasUnifiedGeneration() && !saveConfiguration()) { result.message = "Generator fault remains; manual Start selection could not be cleared"; return result; } // Legacy storage needs the ordinary full save for the manual selection.
      ok = resetGeneratorFault(resetReason); // Clear only after the output and stopped feedback were rechecked.
      result.settingsSaved = 1; // The ordinary persistence path verified Auto=false before this reset.
      if (!ok) { result.message = resetReason; return result; } // Preserve a concrete late refusal if state changed before clearing.
    }
    else if (operation == "automatic") {
      if (value != "true" && value != "false" && value != "1" && value != "0") {
        result.message = "Generator Auto must be true or false";
        return result;
      }
      const bool enabled = value == "true" || value == "1";
      String saveError;
      ok = persistGeneratorAutomatic(enabled, saveError);result.settingsSaved=ok?1:0;if(!ok)result.settingsError=saveError;
      if (!ok && enabled) {
        result.message = saveError; // Preserve whether the transaction rejected the change or applied it before a storage failure.
        logEvent("warning", "generator", result.message);
        return result;
      }
      setGeneratorAutomaticMode(enabled);
      if (!ok) {
        result.accepted = result.acknowledged = true;
        result.readbackMatched = false;
        result.message = saveError + "; Auto disabled in memory only; saved setting may return after restart";
        logEvent("warning", "generator", result.message);
        return result;
      }
    }
    else { result.message = "Generator operation must be start, stop, reset fault, or automatic"; return result; }
    if (ok) {
      if (operation == "start" || operation == "stop") {
        controllerConfig.generatorAutomaticEnabled = false;
        controllerConfig.generatorManualMode = operation == "start" ? 1 : -1;
      } else if (operation == "automatic") controllerConfig.generatorManualMode = 0; // Auto-off is not a Stop request or a new Start request.
      const bool saved = (operation == "automatic" && settingsHasUnifiedGeneration()) || operation == "reset_fault" ? true : saveConfiguration(); // Auto and fault reset already used their ordinary saved transaction; Start and Stop still need legacy persistence.
      result.settingsSaved = saved ? 1 : 0; if (!saved) result.settingsError = configurationSaveFailure; // Report the single checked transaction without a second redundant card write.
      if (!saved) {
        result.accepted = result.acknowledged = true;
        result.message = "Generator policy applied in memory; settings save failed";
        return result;
      }
    }
    result.accepted = result.acknowledged = result.readbackMatched = ok;
    result.message = ok ? String("Generator ") + (operation == "automatic" ? (controllerConfig.generatorAutomaticEnabled ? "automatic control enabled" : "automatic control disabled") : (operation + " accepted")) : String(generatorState.reason[0] ? generatorState.reason : "Generator request rejected");
    if (ok && operation == "reset_fault") result.message = "Generator fault cleared; output remains off"; // Keep reset feedback distinct from a start or stop acknowledgement.
    if (ok && operation == "start") result.message = "Generator output is on; running feedback is separate";
    if (ok && operation == "stop" && generatorState.phase == GeneratorPhase::COOLDOWN) result.message = "Generator is cooling down; output stays on until cooldown finishes";
    logEvent(ok ? "info" : "warning", "generator", result.message);
    return result;
  }
  if (target == "jbd" && operation == "heater") { // Provide the complete production heater policy command.
    if (value == "auto" || value == "automatic") { // Select automatic battery thermal management.
      controllerConfig.batteryHeaterControlEnabled = true; // Re-enable the master heater control setting.
      controllerConfig.batteryHeaterMode = BatteryHeaterMode::AUTOMATIC; // Select the common automatic policy.
      heaterPolicyTargetKnown = true;
      heaterPolicyTargetOn = batteryState.heaterTimedRequested; // Retain the current cycle inside the automatic temperature band.
      heaterPolicyRetryMs = 0; // Make a newly selected Auto policy eligible on the next control pass.
      const bool saved = saveConfiguration(); // Persist the owner-selected heater policy without claiming physical actuation.
      result.settingsSaved=saved?1:0;if(!saved)result.settingsError=configurationSaveFailure;
      serviceBatteryHeater(); // Reconcile immediately when live BMS evidence is already available.
      result.accepted = result.acknowledged = true; // The policy selection itself was accepted.
      result.readbackMatched = saved; // Configuration persistence is separate from physical heater readback.
      result.message = String("JBD heater automatic control enabled") + (saved ? "" : "; applied in memory; settings save failed"); // Report policy acceptance without inventing actuator proof.
      logEvent(saved ? "info" : "warning", "jbd_heater", result.message); // Record this event so it can be inspected later.
      return result;
    }
    if (value != "on" && value != "off") { result.message = "Heater value must be on, off, or auto"; return result; } // Reject ambiguous commands.
    controllerConfig.batteryHeaterControlEnabled = true; // Keep manual control available after an explicit request.
    const bool desiredOn = value == "on"; // Translate the explicit command once for the native JBD request.
    controllerConfig.batteryHeaterMode = desiredOn ? BatteryHeaterMode::ON : BatteryHeaterMode::OFF; // Persist the requested policy before attempting the live command.
    heaterPolicyTargetKnown = false; // Require this explicit request to reconcile against a new BMS state.
    heaterPolicyRetryMs = 0; // Do not let an earlier automatic retry gate suppress the manual command.
    const bool saved = saveConfiguration(); // Keep the operator's desired mode across a restart even if the live BMS is temporarily unavailable.
    result.settingsSaved=saved?1:0;if(!saved)result.settingsError=configurationSaveFailure;
    String readback; // Preserve the exact native JBD command result.
    const bool ok = requestJbdHeater(desiredOn, controllerConfig.batteryHeaterStartC, controllerConfig.batteryHeaterStopC, readback); // Issue the JBD-native command; no external relay is involved.
    if (ok) { // Only set the in-memory target after matching state readback.
      heaterPolicyTargetKnown = true; // Record the verified policy target.
      heaterPolicyTargetOn = desiredOn; // Preserve the verified requested state.
    } else { // Keep the policy selected but schedule a bounded retry through normal service.
      heaterPolicyRetryMs = batteryState.heaterCommandRetrySuppressed ? 0 : millis() + 10000UL; // Avoid repeated command attempts while the BMS reports the failure.
    }
    result.accepted = ok;
    result.acknowledged = false; // Transmission/ACK occurs later on the cooperative BLE owner.
    result.readbackMatched = false; // Timed requests are not physical heater readback.
    result.message = ok ? readback : String("JBD heater request refused: ") + readback;
    if (!saved) result.message += "; applied in memory; settings save failed"; // Separate persistence failure from native-control result.
    logEvent(ok ? "info" : "warning", "jbd_heater", result.message); // Record the actual manual transaction boundary.
    return result;
  }
  if (operation == "charge_fet" || operation == "discharge_fet" || operation == "pack_heat") { // Use the requested record, including additional packs.
    String readback; // Preserve the selected battery's reason or acknowledgement.
    const bool ok=requestRegisteredJbdSwitch(target,operation,value,readback); // The registry and live session must agree.
    result.accepted=ok; result.acknowledged=ok && operation!="pack_heat"; // A scheduled heater request is not a physical acknowledgement.
    result.readbackMatched=result.acknowledged; result.message=readback; // FET commands complete only on confirmed readback.
    logEvent(ok?"info":"error",target.c_str(),String("Manual ")+operation+": "+readback); // Keep the event attached to the selected device.
    return result; // No other equipment handler can process this operation.
  } // End of per-pack switching.
  const ModularDeviceRecord *local = findModularDevice(target.c_str());
  if (local && local->family == ModularDeviceFamily::LOCAL_IO) {
    if (!strcmp(local->type,"Inverter")) { result.message="Use the configured inverter power or Auto command; raw relay commands are not an inverter control interface."; return result; }
    uint8_t input=0,output=0;
    if (!local->enabled || !localDeviceChannels(*local,input,output) || !output) { result.message="This device has no enabled control output."; return result; }
    const bool policyCommand = operation == "mode" && (value == "on" || value == "off" || value == "auto");
    if (!policyCommand && (operation!="enable" || (value!="true" && value!="false" && value!="1" && value!="0"))) { result.message="Choose On, Off or Auto."; return result; }
    if (strcmp(local->type,"Renogy") && strcmp(local->type,"AC Charger")) { result.message="Use this device's normal operating controls."; return result; }
    if (boardOutputMode(output)) { result.message="Return the relay to Auto in Controls -> Outputs first."; return result; }
    const bool enabled=value=="true" || value=="1" || value=="on";
    if (enabled && strcmp(local->type,"AC Charger") && batteryChargeVoltageBlocked()) { result.message="Charging paused by battery voltage."; return result; }
    if (enabled && strcmp(local->type,"AC Charger") && (!BatteryBankReading::read().canCharge() || batteryChargeProtectionLatched())) { // AC requests may wait. The final driver still checks all protections.
      result.message="Fresh, safe battery data are required before enabling this output."; return result; // Preserve the current vehicle request contract.
    } // End manual request validation.
    const int8_t requested=value=="auto"?0:enabled?1:-1; // Off inhibits immediately. Auto and On must survive the card write first.
    const bool saved=saveChargerChoice(target,requested); // All charger commands share the same publication boundary.
    if (saved || requested<0) morningstarPolicyDue.store(true,std::memory_order_release); // Reevaluate demand on this pass, including a pending manual request.
    result.settingsSaved=saved?1:0;if(!saved)result.settingsError=configurationSaveFailure; // Report durability separately from permission.
    result.accepted=saved||requested<0; // The immediate stop remains active even when it could not be saved.
    result.acknowledged=result.readbackMatched=saved; // Confirm only the chosen policy, never downstream power.
    result.message=saved?"Charger setting saved.":requested<0?"Stop requested but not saved.":"Charger setting unchanged. Save failed."; // Do not imply a physical start.
    logEvent(saved?"info":"warning",target.c_str(),result.message); // The original device pointer may have moved during the save.
    return result;
  }
  auto record = std::find_if(modularDevices.begin(), modularDevices.end(), [&](const ModularDeviceRecord &entry){ return entry.used && target == entry.id; }); // Resolve only the selected configured charger.
  ControllerState *controller = findController(target.c_str()); // Use its telemetry solely for current availability and protection.
  if (!controller || record == modularDevices.end() || !record->enabled) { result.message = "Charger unavailable."; return result; } // Reject unknown or removed equipment.
  if (operation != "enable" || (value != "true" && value != "1" && value != "false" && value != "0")) { result.message = "Choose On or Off."; return result; } // Reject malformed commands before changing intent.
  const bool enable = value == "true" || value == "1"; // Normalize both accepted button encodings.
  if (enable && (!BatteryBankReading::read().canCharge() || batteryChargeProtectionLatched() || batteryChargeVoltageBlocked())) { result.message="Check battery readings and charge protection."; return result; } // Stop requests never need a healthy monitor.
  if(!enable)record->controlMode=-1; // Inhibit the automation loop before asking the transport to stop.
  String readback; // Keep hardware evidence independent of settings persistence.
  bool confirmed=!enable&&setInstalledChargerChargeEnabled(target.c_str(),false,readback); // Stops never wait for storage.
  const bool saved=saveChargerChoice(target,enable?0:-1); // An enable cannot reach the live loop before confirmation.
  result.settingsSaved=saved?1:0;if(!saved)result.settingsError=configurationSaveFailure; // Report exactly which part failed.
  if (enable && saved) { // Revalidate the device and normal safety policy after the unlocked save.
    const auto *current = findModularDevice(target.c_str()); // Never reuse a registry pointer across a storage wait.
    const auto *live = findController(target.c_str()); // Use the latest source protections when returning it to service.
    if (current && current->enabled && current->controlMode >= 0 && live && !live->safetyInhibited && solarManualStartAllowed()) confirmed = setInstalledChargerChargeEnabled(target.c_str(), true, readback); // Resume only when the same charge policy permits it.
    else readback = "Automatic charging resumed. Charging is paused."; // Releasing a hold and actually starting the charger are distinct outcomes.
  }
  result.accepted = !enable || saved; // Keep an unsaved stop active in RAM and surface the save failure.
  result.acknowledged = confirmed; result.readbackMatched = confirmed; // Never infer physical confirmation from stored intent.
  result.message = !saved ? String(enable ? "Charging permission could not be saved." : "Stop requested. The setting could not be saved.") : readback; // Return an explicit durability failure when applicable.
  logEvent(saved && confirmed ? "info" : "warning", target.c_str(), String("Manual ") + operation + ": " + result.message); // Preserve the hardware result independently of the command.
  return result;
}

// The CENYB C-PV-2P100 owns actual source transfer and mechanical interlocking.
// Solstice observes both sources and both auxiliary position contacts. RO2 is a
// momentary control-power assist used only when Source B is dead and a normal
// B-to-A transfer has not completed after the configured grace period.
const char *atsSourceText(AtsSource source) {
  switch (source) {
    case AtsSource::LINE_POWER: return "source-b";
    case AtsSource::INVERTER: return "source-a";
    case AtsSource::AUTO: return "auto";
    case AtsSource::OFF: default: return "unknown";
  }
}

const char *atsPhaseText(AtsPhase phase) {
  if (controllerConfig.transfer.dual()) { // Do not label a main contactor pickup as a legacy assist.
    if (boardOutputMode(controllerConfig.transfer.inverter) || boardOutputMode(controllerConfig.transfer.linePower)) return "manual"; // The automatic sequence is suspended while either contactor row is held directly.
    switch (atsState.pair.step) { // Keep phase codes stable across all AC views.
      case ContactorSequence::Step::LOCKED: return "locked"; // Pending commissioning or maintenance.
      case ContactorSequence::Step::OPENING: return "opening"; // Waiting for release.
      case ContactorSequence::Step::OPEN: return "open"; // No supply connected.
      case ContactorSequence::Step::QUALIFY: return "qualifying"; // Stabilizing an incoming source.
      case ContactorSequence::Step::DEAD: return "both-open"; // Enforcing dead time.
      case ContactorSequence::Step::PICKUP: return "closing"; // Awaiting delivery proof.
      case ContactorSequence::Step::SUPPLY: return "confirmed"; // Both position and voltage observed.
      case ContactorSequence::Step::FAULT: return "fault"; // A new request cannot force a retry.
    } // End paired progress.
  } // Legacy observation labels follow.
  switch (phase) {
    case AtsPhase::OPENING: return "observing";
    case AtsPhase::CLOSING: return "transfer-assist";
    case AtsPhase::CONFIRMED: return "confirmed";
    case AtsPhase::FAULT: return "fault";
    case AtsPhase::WAITING_OPEN: return "waiting";
    case AtsPhase::OFF: default: return "idle";
  }
}

bool isAtsOutputChannel(uint8_t channel) {
  return channel && (controllerConfig.transfer.owns(channel) || channel == controllerConfig.atsTransferAssistOutputChannel); // Cover both contactors and the legacy assist.
}

static bool acInputFresh(bool known, uint32_t sampleMs, uint32_t maximumAgeMs = 1500UL) {
  return known && sampleMs && static_cast<uint32_t>(millis() - sampleMs) <= maximumAgeMs;
}

static AcTransferPosition observedAtsPosition() {
  if (controllerConfig.atsUseOutputVoltageFeedback) return AcTransferPosition::UNKNOWN;
  const bool aFresh = acInputFresh(localIoState.atsPositionAKnown, localIoState.atsPositionASampleMs);
  const bool bFresh = acInputFresh(localIoState.atsPositionBKnown, localIoState.atsPositionBSampleMs);
  if (!aFresh || !bFresh) return AcTransferPosition::UNKNOWN;
  if (localIoState.atsPositionA && localIoState.atsPositionB) return AcTransferPosition::CONFLICT;
  if (localIoState.atsPositionA) return AcTransferPosition::INVERTER;
  if (localIoState.atsPositionB) return AcTransferPosition::LINE_POWER;
  return AcTransferPosition::NEITHER;
}

static bool camperAcOutputValid(float &voltageV, bool &known) {
  voltageV = NAN;
  known = false;
  const PzemAcMeterState *meter = freshConfiguredPzemAcMeter();
  if (meter && meter->voltageV.fresh(CONTROLLER_STALE_MS) && isfinite(meter->voltageV.value))
    voltageV = meter->voltageV.value;
  if (controllerConfig.camperAcPresentInputChannel) {
    known = acInputFresh(localIoState.camperAcPresentKnown, localIoState.camperAcPresentSampleMs);
    return known && localIoState.camperAcPresent; // Configured relay owns validity; no fabricated voltage value.
  }
  if (!meter || !meter->voltageV.fresh(CONTROLLER_STALE_MS) || !isfinite(meter->voltageV.value)) return false;
  voltageV = meter->voltageV.value;
  known = true;
  return voltageV >= 80.0f; // PZEM-016 is used only on the 120 VAC camper-output bus; current may legitimately be zero.
}

static AcTransferPosition observedAtsSupply() {
  if (controllerConfig.transfer.design == TransferDesign::UNCONFIRMED) return AcTransferPosition::UNKNOWN; // Old settings cannot prove a current supply.
  if (controllerConfig.transfer.dual()) { // Only publish delivery with three independent proofs.
    const auto position = observedAtsPosition(); // Never infer position from source presence.
    if (position == AcTransferPosition::CONFLICT || position == AcTransferPosition::UNKNOWN) return position; // Preserve invalid or missing feedback.
    if (!acInputFresh(localIoState.camperAcPresentKnown, localIoState.camperAcPresentSampleMs)) return AcTransferPosition::UNKNOWN; // Require current output sense.
    if (!localIoState.camperAcPresent) return AcTransferPosition::NEITHER; // A closed pole without power does not supply the camper.
    const bool a = position == AcTransferPosition::INVERTER && atsState.pair.confirmed == AtsSource::INVERTER && acInputFresh(localIoState.aAcPresentKnown, localIoState.aAcPresentSampleMs) && localIoState.aAcPresent; // Inverter proof.
    const bool b = position == AcTransferPosition::LINE_POWER && atsState.pair.confirmed == AtsSource::LINE_POWER && acInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs) && localIoState.bAcPresent; // Line Power proof.
    return a || b ? position : AcTransferPosition::UNKNOWN; // Unexplained voltage is never a source selection.
  } // End paired supply observation.
  if (!controllerConfig.atsUseOutputVoltageFeedback) return observedAtsPosition();
  bool outputKnown = false;
  float voltageV = NAN;
  const bool outputValid = camperAcOutputValid(voltageV, outputKnown);
  const bool aFresh = acInputFresh(localIoState.aAcPresentKnown, localIoState.aAcPresentSampleMs);
  const bool bFresh = acInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs);
  if (!outputKnown || !aFresh || !bFresh) return AcTransferPosition::UNKNOWN;
  if (!outputValid) return AcTransferPosition::NEITHER;
  if (localIoState.aAcPresent == localIoState.bAcPresent) return AcTransferPosition::UNKNOWN;
  // This identifies the supplying source, never a measured mechanical position.
  return localIoState.aAcPresent ? AcTransferPosition::INVERTER : AcTransferPosition::LINE_POWER;
}

static AtsSource supplyingAtsSource(bool &calculated) {
  calculated = false;
  const AcTransferPosition observed = observedAtsSupply();
  if (observed == AcTransferPosition::INVERTER) return AtsSource::INVERTER;
  if (observed == AcTransferPosition::LINE_POWER) return AtsSource::LINE_POWER;
  // Source availability and a priority setting cannot confirm an actual transfer.
  return AtsSource::OFF;
}

static bool transferPinsMatch(AtsSource command); // Recheck command evidence at the decision point, even between service passes.
bool acChargerSourcePermitted() {
  if (controllerConfig.transfer.dual() && (atsState.pair.request == AtsSource::OFF || atsState.pair.step != ContactorSequence::Step::SUPPLY || atsState.pair.command != AtsSource::LINE_POWER || // Cancel charger permission as soon as Off is selected.
      !atsState.pair.inputs.ready() || atsState.releaseUnverified || !installedTransferTiming.valid() || !transferPinsMatch(AtsSource::LINE_POWER))) return false; // Require settled feedback, valid timing and matching output pins.
  // Availability alone does not permit charging while the camper uses A.
  // Use observed supply, never the presentation-only automatic-A calculation.
  bool outputKnown = false;
  float voltageV = NAN;
  return acInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs) &&
      localIoState.bAcPresent && camperAcOutputValid(voltageV, outputKnown) && outputKnown &&
      observedAtsSupply() == AcTransferPosition::LINE_POWER;
}

static bool writeTransferAssist(bool enabled) {
  if (controllerConfig.transfer.design != TransferDesign::LEGACY) return false; // No B-to-A operation exists in a paired installation.
  const uint8_t channel = controllerConfig.atsTransferAssistOutputChannel;
  if (!channel || channel > 8) return !enabled;
  if (boardOutputMode(channel) != 0) return false; // A raw commissioning override owns RO2 until returned to Auto.
  const bool activeHigh = controllerConfig.atsTransferAssistOutputActiveHigh;
  if (!writeBoardOutput(channel, enabled, activeHigh)) return false;
  bool level = false;
  return readBoardOutput(channel, level) && level == (enabled == activeHigh);
}

static void releaseTransferAssist(const char *reason, const char *severity = "info") {
  if (!atsState.assistActive && !atsState.assistReleasePending) return;
  const bool released = writeTransferAssist(false);
  const bool wasPending = atsState.assistReleasePending;
  atsState.assistActive = !released;
  atsState.assistReleasePending = !released;
  if (released) atsState.assistStartedMs = 0;
  atsState.phase = released ? AtsPhase::OPENING : AtsPhase::FAULT;
  if (!released) atsState.fault = true;
  strlcpy(atsState.reason, released ? reason : "B->A Transfer Assist release could not be confirmed", sizeof(atsState.reason));
  if (released || !wasPending) logEvent(released ? severity : "error", "ats", released ? reason : atsState.reason);
}

static constexpr const char *LINE_TRIP_PATH="/sdcard/private/line.trp"; // Marker lives outside normal settings replacements and history deletion.
static int readLegacyLineTrip(bool clear) { // Read v4.1.6 without reserving any entry on an empty or full NVS partition.
  nvs_handle_t handle{}; const esp_err_t opened=nvs_open("solstice-trip",NVS_READONLY,&handle); // Read-only open cannot create a missing namespace.
  if (opened==ESP_ERR_NVS_NOT_FOUND) return 0; // Most installations have no legacy shutdown record.
  if (opened!=ESP_OK) return -1; // Do not represent a memory error as a measured overload.
  uint8_t value=0; const esp_err_t result=nvs_get_u8(handle,"line",&value); nvs_close(handle); // Read the original flag exactly.
  if (result==ESP_ERR_NVS_NOT_FOUND) return 0; // A missing flag means no retained event.
  if (result!=ESP_OK || value>1) return -1; // Preserve a malformed record for diagnosis.
  if (!clear || !value) return value; // Only deliberate reset may remove a confirmed older shutdown.
  if (nvs_open("solstice-trip",NVS_READWRITE,&handle)!=ESP_OK) return -1; // This namespace and its active flag were just verified.
  const bool erased=nvs_erase_key(handle,"line")==ESP_OK && nvs_commit(handle)==ESP_OK; nvs_close(handle); // Leave all unrelated settings intact.
  return erased?0:-1; // The caller rechecks both stores before releasing the fault.
} // End read-only compatibility check.
static int cardLineTrip() { // Use a file's presence as the trip so an interrupted write cannot decode as clear.
  struct stat entry{}; // Avoid holding any file handle while supervising the transfer.
  if (::stat(LINE_TRIP_PATH,&entry)==0) return S_ISREG(entry.st_mode)?1:-1; // A zero-length marker is sufficient.
  if (errno!=ENOENT) return -1; // Report I/O errors distinctly.
  return ::stat("/sdcard/private",&entry)==0 && S_ISDIR(entry.st_mode)?0:-1; // Confirm the parent directory is accessible before accepting absence.
} // End durable trip lookup.
bool storeLineOverload(bool active) { // Only a qualified trip or a deliberate reset changes persistent state.
  HistoryStorageGuard guard(0); if (!guard.acquired()) return false; // Do not wait behind a card transaction.
  const int current=cardLineTrip(); if (current<0) return false; // Leave an unreadable record alone.
  if (active) { // The contactor is already commanded open before touching storage.
    if (current==1) return true; // Avoid writing on every service cycle.
    FILE *marker=::fopen(LINE_TRIP_PATH,"wb"); if (!marker) return false; // Create an independent directory entry on the mounted settings card.
    const bool closed=::fclose(marker)==0; return closed && cardLineTrip()==1; // Verify durable presence through a separate lookup.
  } // End shutdown persistence.
  if (readLegacyLineTrip(true)!=0 || (current==1 && ::remove(LINE_TRIP_PATH)!=0)) return false; // Clear both formats only during supervised reset.
  return cardLineTrip()==0 && readLegacyLineTrip(false)==0; // Reset still leaves the saved transfer selection Off.
} // End Line Power marker update.
void loadLineOverload() { // Inspect the card before adopting a running contactor. A clean start performs no write.
  HistoryStorageGuard guard(0); // Startup owns the settings card before the worker tasks begin.
  const int card=guard.acquired()?cardLineTrip():-1, legacy=readLegacyLineTrip(false); // An old active marker remains valid after upgrade.
  if (!card && !legacy) return; // Continue the saved transfer selection without allocating flash entries.
  auto &p=linePowerControl; p.tripped=true; p.stored=card==1 || legacy==1; // Keep verified trips latched through every restart.
  p.memoryFault=!p.stored; p.opening=LinePowerControl::Opening::REQUESTED; p.openedAt=millis(); // Verify the release rather than assuming it.
  p.reason=p.memoryFault?"Check Line Power fault memory":"Line Power overload"; // A failed read has its own cause.
} // End startup trip check.

bool acChargerCapacityPermitted() { // Both automatic and manual writes must pass the same current check.
  return linePowerControl.allowed(millis()) && controllerConfig.chargeCurrentLimit.line.fullDrawA>0; // The DC output value cannot substitute for a missing AC rating.
} // End final AC permission check.

void beginAtsController() {
  atsState = AtsState{}; // Clear commands, proof and timers on every configuration change.
  resetTransferTrace(); // Keep command and feedback records specific to this wiring assignment.
  if (controllerConfig.transfer.design != TransferDesign::LEGACY) { // Never invoke the assist writer on dual or unconfirmed hardware.
    if (controllerConfig.transfer.dual()) { // Always start the physical pair in the released state.
      atsState.pair.request = controllerConfig.transfer.keepOffOnRestart ? AtsSource::OFF : AtsSource::AUTO; // Restore only the persistent startup choice before automatic service.
      atsState.releaseUnverified = !writeContactorPair(AtsSource::OFF); // Read back the paired release before evaluating any source.
      if (linePowerControl.tripped) { // Block Auto and manual restoration until deliberate reset.
        atsState.pair.request=AtsSource::OFF; atsState.pair.trip(millis(),linePowerControl.reason); // Use the ordinary reset path and fresh release checks.
        atsState.fault=true; atsState.phase=AtsPhase::FAULT; strlcpy(atsState.reason,atsState.pair.reason,sizeof(atsState.reason)); return; // Keep the cause visible on reboot.
      } // End retained overload.
    } // An unassigned transfer design has no output ownership.
    strlcpy(atsState.reason, atsState.releaseUnverified ? "Relay release unconfirmed" : installedTransferTiming.valid() ? "Checking both contactors" : "Invalid transfer timing", sizeof(atsState.reason)); // Distinguish physical readback from the selected startup mode.
    return; // The next regular control iteration samples all feedback.
  }
  // Never restore this transient actuator from saved state. Boot explicitly
  // removes the assist command before any automatic source policy runs.
  if (writeTransferAssist(false)) {
    atsState.phase = AtsPhase::OPENING;
    strlcpy(atsState.reason, "B->A Transfer Assist forced OFF at boot", sizeof(atsState.reason));
  } else {
    atsState.phase = AtsPhase::FAULT;
    atsState.fault = true;
    atsState.assistReleasePending = true;
    strlcpy(atsState.reason, "B->A Transfer Assist boot release could not be confirmed", sizeof(atsState.reason));
  }
}

void applyAtsWiringChange() { // Both settings handlers use this under the control lock.
  const auto previous = atsState.pair; // Preserve only fault history below, never a pending command or old contact proof.
  beginAtsController(); // Release both drivers and discard evidence from the previous wiring.
  if (!controllerConfig.transfer.dual()) return; // The legacy transfer design retains its own startup behavior.
  auto &pair = atsState.pair; // Use only the freshly initialized command state.
  pair.faultSequence = previous.faultSequence; // Keep the event counter monotonic across wiring edits.
  pair.missedSource = previous.missedSource; // Keep the last attempted source visible through a correction.
  pair.missedEvidence = previous.missedEvidence; // Historical indications are not evidence of present delivery.
  if (previous.step != ContactorSequence::Step::FAULT) return; // An ordinary edit does not introduce a fault.
  pair.request = AtsSource::OFF; // The saved Auto preference must not retry a failed pickup on save.
  pair.restartSaveFailed = previous.restartSaveFailed; // Do not turn a failed startup preference write into an acknowledgement.
  pair.trip(millis(), atsState.releaseUnverified ? "Contactor output not confirmed" : previous.reason); // Discard pre-edit acknowledgements without losing the original cause.
  atsState.fault = true; // Publish before either settings handler releases the state lock.
  atsState.phase = AtsPhase::FAULT; // Do not briefly advertise a healthy transfer.
  strlcpy(atsState.reason, pair.reason, sizeof(atsState.reason)); // Keep the existing diagnostic visible.
} // Requalification uses fresh input samples from the new map.

static bool transferPinsMatch(AtsSource command) { // Verify both pins against the single requested source.
  const auto &pair = controllerConfig.transfer; // Read the committed channel map.
  if (!pair.dual() || !pair.valid() || !boardOutputExpanderOnline() || !acInputFresh(localIoState.outputLatchKnown && localIoState.outputPinsKnown, localIoState.relaySampleMs, 350UL)) return false; // Reject missing or old expander evidence.
  auto matches = [&](uint8_t channel, bool high) { return localIoState.outputPinHigh[channel - 1] == high && localIoState.outputLatchHigh[channel - 1] == high; }; // Require pin and latch separately.
  return matches(pair.inverter, command == AtsSource::INVERTER) && matches(pair.linePower, command == AtsSource::LINE_POWER); // Neither output is a valid opposite command.
} // End command confirmation.

static bool inverterLoadPermitted() { // Evaluate the load independently of how the inverter got power.
  const auto &limits = controllerConfig.inverterSoc; // Read the same saved thresholds used by inverter control.
  const auto bank=BatteryBankReading::read(); // Load transfer must use the same monitor as the inverter start decision.
  if (!limits.valid() || !bank.canDischarge() || inverterRemoteState.lowSocHeld || bank.soc<=limits.cutoffPct || bank.soc<=limits.reservePct) return false; // Retain both SOC cutoffs and pack protections.
  const int8_t manual=relayOverrides.mode(controllerConfig.inverterOutputChannel); // The remote switch may withdraw inverter availability independently.
  if(manual)return manual>0; // Discharge protection and reserve checks above still apply.
  if (!controllerConfig.inverterRemote.automaticSocEnabled) { // The transfer request can temporarily own startup without persisting Manual On.
    const auto &pair = atsState.pair; // Reuse the current request and outgoing contactor state.
    return controllerConfig.inverterManualMode > 0 || (pair.inverterRunRequested && (pair.request == AtsSource::INVERTER || pair.command == AtsSource::INVERTER)); // Keep the supply during a planned handback.
  } // Automatic permission follows the mode and selected source.
  return controllerConfig.operatingMode == OperatingMode::ACTIVE || atsState.pair.request == AtsSource::INVERTER; // Storage must not acquire an automatic inverter load.
} // End inverter supply checks.

static bool transferChargerReleased(bool requestStop) { // Read the board first and issue a stop only when required.
  const uint8_t channel = controllerConfig.acChargerOutputChannel; // Follow the registry rather than a physical slot.
  if (!channel) return true; // Equipment may be absent.
  if (channel > 8) return false; // A missing terminal cannot establish release.
  const bool high = controllerConfig.acChargerOutputActiveHigh; // Respect the saved polarity.
  const uint8_t i = channel - 1; // Validated physical channel.
  if (acInputFresh(localIoState.outputLatchKnown && localIoState.outputPinsKnown, localIoState.relaySampleMs, 350UL) && // Require a current electrical sample.
      localIoState.outputRequestedHigh[i] != high && localIoState.outputLatchHigh[i] != high && localIoState.outputPinHigh[i] != high) return true; // Driver off is not proof of zero charging current.
  if (requestStop && !boardOutputMode(channel) && (localIoState.outputRequestedHigh[i] == high || localIoState.outputLatchHigh[i] == high)) writeBoardOutput(channel, false, high); // Observe Manual Off using the same feedback without writing either held level.
  return false; // Require the next independent readback before pickup.
} // End SSR release check.

static String transferResetId() { // Bind the action to the current boot and one transfer fault.
  const auto &seq = atsState.pair; // An unrelated subsystem cannot expose a transfer reset.
  if (!controllerConfig.transfer.dual() || seq.step != ContactorSequence::Step::FAULT) return String(); // No acknowledgement during normal operation.
  char stamp[12]; // Suffix for the boot identity.
  snprintf(stamp, sizeof(stamp), "-%08lx", static_cast<unsigned long>(seq.faultSequence)); // An old page cannot clear a subsequent event.
  return firmwareBootIdentity() + stamp; // Never reuse a request across restarts.
} // End transfer identity.

static const char *transferReleaseIssue() { // Return the first live reason the switch cannot return to Off.
  const auto &p = atsState.pair; // Inspect the normal control owner's state under the controller lock.
  if (!controllerConfig.transfer.dual() || p.step != ContactorSequence::Step::FAULT) return "No transfer fault"; // Never issue a reset during service.
  if (!controllerConfig.validTransferMap() || !installedTransferTiming.valid()) return "Check transfer settings"; // Reject incomplete assignments.
  if (atsState.releaseUnverified || p.command != AtsSource::OFF || p.pending != AtsSource::OFF || p.confirmed != AtsSource::OFF || p.inverterRunRequested) return "Waiting for release"; // No outstanding source commands.
  const auto &io = localIoState; // Require fresh physical readings, including during a settings save.
  if (!p.inputs.ready() || !acInputFresh(io.aAcPresentKnown, io.aAcPresentSampleMs, 350UL) || !acInputFresh(io.bAcPresentKnown, io.bAcPresentSampleMs, 350UL) || // Check both sources independently.
      !acInputFresh(io.camperAcPresentKnown, io.camperAcPresentSampleMs, 350UL) || !acInputFresh(io.atsPositionAKnown, io.atsPositionASampleMs, 350UL) || // Require stable output and position evidence.
      !acInputFresh(io.atsPositionBKnown, io.atsPositionBSampleMs, 350UL)) return "Waiting for fresh readings"; // Reject missing or bouncing feedback.
  if (io.atsPositionA && io.atsPositionB) return "Both contacts indicate closed"; // Never treat contradictory feedback as release.
  if (io.atsPositionA) return "Inverter contact indicates closed"; // The inverter side must be open.
  if (io.atsPositionB) return "Line Power contact indicates closed"; // The Line Power side must be open.
  if (io.camperAcPresent) return "Camper AC is still on"; // Neither contact alone proves a dead output.
  if (io.aAcPresent) return "Inverter AC is still on"; // Line Power input may remain available independently.
  const auto &pair = controllerConfig.transfer; // Use only assigned channels.
  if (!transferPinsMatch(AtsSource::OFF) || boardOutputMode(pair.inverter) || boardOutputMode(pair.linePower) || // Require two matching driver readbacks without manual overrides.
      io.outputRequestedHigh[pair.inverter - 1] || io.outputRequestedHigh[pair.linePower - 1]) return "Check contactor outputs"; // Check requests as well as the board pins.
  if (!transferChargerReleased(false)) return "Check charger output"; // Observe the charger without operating it.
  if (linePowerControl.tripped && linePowerControl.opening!=LinePowerControl::Opening::OPEN) return "Confirming Line Power release"; // Require position and camper AC confirmation.
  if ((!controllerConfig.inverterRemote.automaticSocEnabled && controllerConfig.inverterManualMode > 0) || // Do not release a retained manual start.
      inverterRemoteState.targetOn || inverterRemoteState.outputRequestedOn || inverterRemoteState.pulseActive || inverterRemoteState.pulseAwaitingFeedback) return "Inverter request active"; // Wait for the remote to settle.
  const ModularDeviceRecord *record = nullptr; uint8_t input = 0, output = 0; String reason; // Resolve the inverter using the current equipment record.
  if (!inverterRemoteGate(record, input, output, reason) || !record || !output || output > 8 || boardOutputMode(output)) return "Check inverter controls"; // Never assume an unavailable remote is inactive.
  const bool inactive = !localDeviceOutputActiveHigh(*record); // Follow the configured polarity.
  if (io.outputRequestedHigh[output - 1] != inactive || io.outputLatchHigh[output - 1] != inactive || io.outputPinHigh[output - 1] != inactive) return "Check inverter output"; // Read back the actual relay.
  return nullptr; // One valid observation is only part of the release interval.
} // No electrical output is written here.

static const char *transferResetIssue() { // Recheck current conditions at each command and status request.
  if (const char *issue = transferReleaseIssue()) return issue; // Explain the specific missing reading or active output.
  const auto &p = atsState.pair; // The fast pass records consecutive released readings.
  return p.releasedSinceMs && millis() - p.lastReleasedMs <= 350UL && p.lastReleasedMs - p.releasedSinceMs >= installedTransferTiming.openInterval ? nullptr : "Checking release"; // A gap restarts the observation window.
} // A reset never retries a transfer.

static bool transferResetReady() { return transferResetIssue() == nullptr; } // Repeat the same check after saving Off.


static bool serviceLineCurrent(uint32_t now,bool supplied,bool offConfirmed) { // Called in the transfer loop, independent of slower charging requests.
  const auto *m=linePowerMeter(); const uint8_t channel=controllerConfig.acChargerOutputChannel; // Read the configured boundary and charger.
  const bool requested=channel && channel<=8 && localIoState.outputRequestedHigh[channel-1]==controllerConfig.acChargerOutputActiveHigh; // A write request alone does not prove the charger is running.
  const bool running=requested && localIoState.outputLatchKnown && localIoState.outputLatchHigh[channel-1]==controllerConfig.acChargerOutputActiveHigh; // Never spend the input allowance twice on a failed write.
  const bool usable=m && m->connected && m->currentA.valid && m->voltageV.valid && isfinite(m->voltageV.value) && m->voltageV.value>=80 && // Match the existing AC validity threshold.
    now-m->currentA.sampleMs<=LinePowerControl::freshMs && now-m->voltageV.sampleMs<=LinePowerControl::freshMs; // Reject stale values and disconnected sensors promptly.
  auto &state=linePowerControl; const bool previouslyAllowed=state.allowed(now); // Wake the scheduler when capacity changes.
  const bool trip=state.observe(controllerConfig.chargeCurrentLimit.line,now,supplied,running,offConfirmed,usable?m->lastResponseMs:0,usable?m->currentA.value:NAN,usable && m->alarmKnown && m->alarmStatus,controllerConfig.transfer.dual()); // High-high is independent of VEVOR operation.
  if (!state.allowed(now) && (requested || trip)) { // Release an unverified command as well as a known running charger.
    if (trip && channel && channel<=8 && !boardOutputMode(channel)) writeBoardOutput(channel,false,controllerConfig.acChargerOutputActiveHigh); // Stop an automatic charger before opening the supply.
    transferChargerReleased(true); // Keep checking the latch and output pins without delaying the emergency release.
  } // End charger shedding.
  if (previouslyAllowed!=state.allowed(now) || trip) morningstarPolicyDue.store(true,std::memory_order_release); // Recompute all charger allocations at the next control pass.
  return trip; // New trips go through the installed transfer state machine.
} // End current supervision.

static void checkLineOpening(uint32_t now,const ContactorSequence::Sample &s) { // Report release separately from the open command.
  auto &p=linePowerControl; using Opening=LinePowerControl::Opening; // Use the same latched event as Controls.
  if (!p.tripped) return; // No extra transfer behavior on ordinary changes.
  if (!p.stored && !p.memoryFault) { // Do not hold up either output command for a flash write.
    static uint32_t lastAttempt=0; // Avoid repeated flash writes if storage fails.
    if (!lastAttempt || now-lastAttempt>=5000UL) { // Retry only unconfirmed event writes.
      lastAttempt=now; p.stored=storeLineOverload(true); // Persist this shutdown through a normal restart.
      if (!p.stored && !p.saveReported) { p.saveReported=true; logEvent("error","ats","Line Power shutdown could not be saved"); } // Report a failed write once per trip, keeping the original cause.
      if (p.stored) lastAttempt=0; // A later trip must be saved immediately.
    } // End event storage retry.
  } // End durable trip update.
  const bool fresh=s.fresh && !s.unsettled && now!=p.openedAt && localIoState.atsPositionBSampleMs!=p.openedAt && localIoState.atsPositionBSampleMs-p.openedAt<0x80000000UL; // Require a new position sample after the open command.
  const bool released=fresh && !s.linePowerClosed && !s.inverterClosed && !s.outputLive && !atsState.releaseUnverified && transferPinsMatch(AtsSource::OFF); // Require contacts, driver and camper AC to agree.
  const bool conflict=fresh && (s.inverterClosed || (!s.linePowerClosed && s.outputLive && now-p.openedAt>=installedTransferTiming.releaseLimit)); // Allow the normal output release interval.
  const bool failed=conflict || (!released && now-p.openedAt>=installedTransferTiming.releaseLimit); // Stale or stuck feedback remains a fault.
  const Opening next=released?Opening::OPEN:failed?Opening::FAILED:Opening::REQUESTED; // Continue observing a late release.
  if (p.opening==next) return; // Record transitions once.
  p.opening=next; // The overload itself remains latched until reset.
  if (next==Opening::OPEN) logEvent("info","ats","Line Power contactor open confirmed. Camper AC off"); // Position and output agreed.
  else if (next==Opening::FAILED) logEvent("error","ats",!fresh?"Line Power release feedback unavailable":s.inverterClosed?"Line Power release feedback conflict":s.linePowerClosed?"Line Power contactor still closed":"Check Line Power release and camper AC"); // Never equate a relay command with successful release.
} // End opening supervision.

static void serviceContactorTransfer(uint32_t now) { // Independent of the CENYB operating strategy.
  using Step = ContactorSequence::Step; // Name the progress stages for the API and event log.
  auto &seq = atsState.pair; // Keep all decisions in one owner.
  const auto previous = seq.step; const auto previousCommand = seq.command; // Detect automatic command edges and changes to the published phase.
  static uint32_t lastPairService = 0; // Detect a missed interval even if the inputs just refreshed.
  const auto &wiring=controllerConfig.transfer; // The assigned channels can change between installations.
  const bool heldA=boardOutputMode(wiring.inverter)!=0, heldB=boardOutputMode(wiring.linePower)!=0; // Test ownership independently of the requested level.
  const bool held=heldA || heldB; // A new automatic pickup requires the whole pair.
  const bool returning=relayOverrides.contactorReturned; // Consume only the handback observed on this control pass.
  relayOverrides.contactorReturned=false; // Future mismatches must still be checked as faults.
  if (lastPairService && now - lastPairService > 350UL && seq.step != Step::LOCKED && seq.step != Step::FAULT) seq.trip(now, "Transfer monitoring interrupted"); // Never use unsupervised time to satisfy a dwell.
  lastPairService = now; // Detect transition edges without repeating output writes.
  const bool sensors = acInputFresh(localIoState.aAcPresentKnown, localIoState.aAcPresentSampleMs, 350UL) && acInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs, 350UL) && // Both incoming supplies must be observable.
      acInputFresh(localIoState.atsPositionAKnown, localIoState.atsPositionASampleMs, 350UL) && acInputFresh(localIoState.atsPositionBKnown, localIoState.atsPositionBSampleMs, 350UL) && // Treat the spare poles as distinct position observations.
      acInputFresh(localIoState.camperAcPresentKnown, localIoState.camperAcPresentSampleMs, 350UL); // Output evidence cannot be replaced by calculated source priority.
  bool outputKnown = false; // Preserve unknown as distinct from no output.
  atsState.outputAcValid = camperAcOutputValid(atsState.outputVoltageV, outputKnown); // Reuse the live output reading for equipment details.
  atsState.outputSampleMs = outputKnown ? localIoState.camperAcPresentSampleMs : 0; // Preserve the real sample time.
  const bool pins = transferPinsMatch(seq.command); // Pin evidence must describe the previous command.
  if (returning && seq.step!=Step::FAULT && (!pins || seq.step!=Step::SUPPLY)) { // Requalify a changed selection rather than inheriting an old pickup or dwell.
    seq.command=seq.confirmed=seq.pending=seq.pickupRequest=AtsSource::OFF; // Preserve the requested source and any existing fault.
    seq.enter(Step::LOCKED,now,"Checking contactors after Manual"); // Require fresh opening evidence before another automatic pickup.
    atsState.releaseUnverified=true; // Release only automatic outputs through the paired writer below.
  } // A confirmed, unchanged source can remain in service.
  const bool invalidMap = !controllerConfig.validTransferMap(); // A transfer requires one valid pair of contactor assignments.
  const ContactorSequence::Sample sample{sensors && outputKnown, localIoState.aAcPresent, localIoState.bAcPresent, // Capture one coherent control sample.
      localIoState.atsPositionA, localIoState.atsPositionB, atsState.outputAcValid, pins, invalidMap, seq.inputs.take(), // Include changes that occurred between decisions.
      inverterLoadPermitted(), transferChargerReleased(false)}; // An AC-present relay cannot prove either battery permission or charger shutdown.
  const bool onLine=sample.fresh && !sample.unsettled && sample.linePower && sample.linePowerClosed && !sample.inverterClosed && sample.outputLive; // Never count inverter current against Line Power.
  if (serviceLineCurrent(now,onLine,sample.chargerReleased)) { // A sustained overload is independent of charger demand.
    seq.request=AtsSource::OFF; seq.trip(now,"Line Power overload"); // Drop both commands using the normal interlocked driver.
  } // End emergency trip.
  if (held) { // Pause changeover but continue supervising any existing Auto supply.
    const bool autoSupply=(seq.command==AtsSource::INVERTER && !heldA) || (seq.command==AtsSource::LINE_POWER && !heldB); // Never apply equipment decisions to the held side.
    if (autoSupply && wiring.valid()) { // Apply the normal loss, stop, position and pickup checks to a driven automatic contactor.
      const uint8_t index=(heldA?wiring.linePower:wiring.inverter)-1; // Ignore the other relay's deliberately independent pin level.
      auto observed=sample; // Preserve actual contacts, AC and source evidence for the automatic side.
      observed.relayMatches=boardOutputExpanderOnline() && acInputFresh(localIoState.outputLatchKnown && localIoState.outputPinsKnown,localIoState.relaySampleMs,350UL) && localIoState.outputLatchHigh[index] && localIoState.outputPinHigh[index]; // Require both readings on the driven Auto output.
      const auto requested=seq.request; // Retain any source choice for the next full Auto pass.
      if (requested!=AtsSource::OFF) seq.request=seq.command; // Supervise this supply without selecting a replacement during the test.
      seq.advance(now,observed,installedTransferTiming); // Loss of supply or feedback still withdraws an automatic command.
      seq.request=requested; // A manual relay never changes the saved source choice.
    } // No automatic pickup under mixed ownership.
    if (!(heldA && heldB) && (atsState.releaseUnverified || (previousCommand!=seq.command && seq.command==AtsSource::OFF))) { // Retry only the unheld side's release.
      atsState.releaseUnverified=!writeContactorPair(AtsSource::OFF); // The paired writer masks out both the command and intent of any held row.
      if (atsState.releaseUnverified && seq.step!=Step::FAULT) seq.trip(now,"Contactor output not confirmed"); // Keep a failed automatic release visible.
    } // Do not issue a release to either Manual row.
    atsState.fault=seq.step==Step::FAULT || atsState.releaseUnverified; // Display real faults without cancelling Manual.
    const auto observedSupply=observedAtsSupply(); // A healthy unheld source still has independently measured position and AC.
    atsState.confirmedSource=observedSupply==AcTransferPosition::LINE_POWER?AtsSource::LINE_POWER:observedSupply==AcTransferPosition::INVERTER?AtsSource::INVERTER:AtsSource::OFF; // Do not carry forward a supply that lost its feedback.
    strlcpy(atsState.reason,atsState.fault?seq.reason:"Contactor relay under Manual control",sizeof(atsState.reason)); // Explain the pause on the source selector.
    return; // Do not advance the paired changeover while a relay is held.
  } // Both rows now belong to Auto.
  if (!returning || !atsState.releaseUnverified) seq.advance(now, sample, installedTransferTiming); // Wait for the first post-release sample before qualification.
  const bool supplyB = !sample.unsettled && seq.step == Step::SUPPLY && seq.confirmed == AtsSource::LINE_POWER; // Drop the charger while proof is unsettled.
  if (!supplyB && !sample.chargerReleased) transferChargerReleased(true); // Shed the charger during qualification and require a subsequent independent sample.
  if (seq.command != previousCommand || atsState.releaseUnverified || (seq.command == AtsSource::OFF && !pins && boardOutputExpanderOnline())) { // Retry only release after an error.
    if (!writeContactorPair(seq.command)) { // Never continue after a missing command acknowledgement.
      seq.trip(now, "Contactor output not confirmed"); // Drop both logical requests.
      atsState.releaseUnverified = !writeContactorPair(AtsSource::OFF); // Try to clear a write that may have partially succeeded.
    } else atsState.releaseUnverified = false; // The pin and latch agree, positions are still checked separately.
  } // End command edge.
  if (seq.step == Step::FAULT) { // Collect new evidence of release without retrying the command.
    checkLineOpening(now,sample); // Follow contact release even after entering the latched state.
    if (transferReleaseIssue()) seq.releasedSinceMs = seq.lastReleasedMs = 0; // A change, missing sample or active output invalidates the window.
    else { // Use only repeated control samples to prove continuous release.
      if (!seq.releasedSinceMs || now - seq.lastReleasedMs > 350UL) seq.releasedSinceMs = now; // Ignore an unobserved interval.
      seq.lastReleasedMs = now; // A stalled service cannot advance readiness.
    } // No state change can energize either source here.
  } // Leave normal transfer service unchanged.
  atsState.confirmedSource = seq.confirmed; // Publish only electrically and mechanically confirmed delivery.
  atsState.fault = seq.step == Step::FAULT || atsState.releaseUnverified; // Preserve a failed release even during an inhibit.
  atsState.phase = atsState.fault ? AtsPhase::FAULT : seq.step == Step::SUPPLY ? AtsPhase::CONFIRMED : seq.step == Step::PICKUP ? AtsPhase::CLOSING : // Reuse existing status consumers.
      seq.step == Step::OPENING ? AtsPhase::OPENING : seq.step == Step::LOCKED ? AtsPhase::OFF : AtsPhase::WAITING_OPEN; // Distinguish waiting from confirmed power.
  strlcpy(atsState.reason, seq.reason, sizeof(atsState.reason)); // Show the exact current step without an inferred transfer.
  if (seq.step != previous) logEvent(atsState.fault ? "error" : "info", "ats", seq.reason); // Record phase edges once.
} // End dual-contactor service.

struct LineChargeDecision { // One decision serves the equipment pages, Overview and event history.
  bool installed=false,requested=false,automatic=false,permission=false,commanded=false,relayKnown=false,relayOn=false; // Command, feedback and battery current are distinct.
  bool heating=false,heatRequested=false,heatAccepted=false,heatKnown=false,preheating=false; // Distinguish demand, reply and independent operation.
  float cellC=NAN,heaterC=NAN,heatTargetC=NAN,netA=NAN; // Missing values remain unknown.
  const char *reason="Charger unavailable",*heatReason="Off"; // Compact plain-language conditions.
  void read(uint32_t now) { // Capture under the same lock as local outputs and the bank policy.
    const auto &limit=controllerConfig.chargeCurrentLimit; const auto &ac=linePowerControl; // Use one set of line and DC settings.
    const auto bank=BatteryBankReading::read(); netA=bank.amps; // A bank reading includes all sources and loads.
    heaterC=jbdPreheatTemperatureC(); // The primary heater uses the colder of its two cell probes.
    cellC=limit.adaptive()?chargeWindow.controllingC:heaterC; // The charging limit can be controlled by another cell.
    preheating=chargePreheatRequested(); heatRequested=preheating || (heaterPolicyTargetKnown && heaterPolicyTargetOn) || batteryState.heaterTimedRequested; // Preserve demand through a shed.
    heatAccepted=batteryState.timedHeatAccepted(now); // The battery can accept a request while the AC charger is unavailable.
    const bool freshFlag=batteryState.heaterFeedbackFresh(now); // A stale flag cannot confirm heating or its absence.
    heating=freshFlag && batteryState.heaterOn; // Only actual positive feedback can confirm operation.
    heatKnown=heating || (freshFlag && !heatRequested && !batteryState.heaterTimedWindowOpen); // A clear bit during a timed pulse did not establish Off on this pack.
    heatTargetC=controllerConfig.batteryHeaterMode==BatteryHeaterMode::ON?controllerConfig.batteryHeaterMaximumC:preheating?max(limit.preheatTargetC,controllerConfig.batteryHeaterTargetC):controllerConfig.batteryHeaterTargetC; // Match the active stop logic.
    const float hottest=batteryState.maximumTemperatureC(); // The board probe is still part of the warmest-probe stop.
    const float stop=controllerConfig.batteryHeaterMode==BatteryHeaterMode::ON?controllerConfig.batteryHeaterMaximumC:controllerConfig.batteryHeaterStopC; // Automatic and manual thermal limits differ.
    const bool releasing=!batteryState.heaterTimedRequested && batteryState.heaterTimedWindowOpen; // The final pulse may outlast the request.
    if (heating) heatReason="Heating"; // The pack explicitly reports operation.
    else if (!isfinite(heaterC)) heatReason="Waiting for temperatures"; // The active probe pair needs a fresh reading.
    else if (isfinite(hottest) && hottest>=stop) heatReason="Heater temperature limit"; // A thermal stop takes priority over an old reply.
    else if (batteryState.heaterCommandRetrySuppressed) heatReason="Heater unavailable"; // A rejection is not a pending start.
    else if (heatRequested && (!batteryState.dischargeAllowed() || !batteryState.hardwareIdLive)) heatReason="Battery protection"; // Keep this independent of AC permission.
    else if (releasing) heatReason="Stopping"; // Do not claim an immediate stop.
    else if (!controllerConfig.batteryHeaterControlEnabled || controllerConfig.batteryHeaterMode==BatteryHeaterMode::OFF) heatReason="Battery managed"; // Off releases control to the pack.
    else if (heatRequested) heatReason=heatAccepted?"Heat requested":"Waiting for battery"; // Do not present an acknowledgement as heat.
    else heatReason=heaterC>=heatTargetC?"Target reached":"Standby"; // Being below the target alone does not start another cycle.
    const uint8_t channel=controllerConfig.acChargerOutputChannel; if (!channel || channel>8) return; // No fictitious device on an empty installation.
    for (const auto &d:modularDevices) { // Resolve the actual enabled AC charger by output ownership.
      uint8_t input=0,out=0; if (!d.used || !d.enabled || strcmp(d.type,"AC Charger") || !localDeviceChannels(d,input,out) || out!=channel) continue; // Ignore unassigned records.
      installed=true; const uint8_t i=channel-1; const bool high=localDeviceOutputActiveHigh(d); // Respect configured polarity.
      const int8_t mode=relayOverrides.effective(channel,d.controlMode); // Use the same request as the charger scheduler.
      automatic=mode==0;requested=mode>0 || (automatic && requestedBeforeLimits); // Neither heating nor policy can overwrite a temporary Off.
      commanded=localIoState.outputRequestedHigh[i]==high; // Software request, distinct from the physical load.
      relayKnown=acInputFresh(localIoState.outputLatchKnown && localIoState.outputPinsKnown,localIoState.relaySampleMs,350UL) && localIoState.outputLatchHigh[i]==localIoState.outputPinHigh[i]; // Require matching latch and pin.
      relayOn=relayKnown && localIoState.outputPinHigh[i]==high; // Never present these signals as measured charger output.
      permission=acChargerCapacityPermitted() && acChargerSourcePermitted() && acChargerBatteryPermitted() && lineChargerRatingPermitted() && adaptiveChargerAllowed(channel) && mode>=0 && !boardOutputMode(channel); // Match the final output checks.
      // The battery powers the heater. A Line Power restriction explains the charger alone.
      if (ac.tripped) reason=ac.reason; // Shutdown dominates lower-priority conditions.
      else if (mode<0) reason="Manual Off"; // Selecting Active cannot override a device stop.
      else if (boardOutputMode(channel)) reason="Relay under manual control"; // Explain the current output owner.
      else if (!bank.usableSoc()) reason="Waiting for battery data"; // Never substitute a zero SOC.
      else if (!requested && activeSolarLoad.covered) reason="Solar is supplying the measured load"; // Distinguish load coverage from a full battery.
      else if (!requested) reason=controllerConfig.operatingMode==OperatingMode::STORAGE?"Within storage range":"Target reached"; // No outstanding charge request.
      else if (!acChargerSourcePermitted()) reason="Line Power unavailable"; // Source feedback is required.
      else if (!acChargerCapacityPermitted()) reason=ac.reason; // Keep capacity and restart reasons visible during preheat.
      else if (!relayKnown || relayOn!=commanded) reason="Checking charger output"; // Missing output cannot imply charging.
      else if (batteryChargeVoltageBlocked()) reason=chargeVoltageWaitReason(); // Use the precise reason for this hold.
      else if (limit.adaptive() && !chargeLimitFeedbackFresh) reason="Waiting for cell readings"; // Unknown telemetry cannot authorize charging.
      else if (!(limit.lineChargerA>0)) reason="Set charger output"; // The rated DC output is required.
      else if (limit.adaptive() && chargeWindow.soc>=100) reason="Battery full"; // One full pack limits the bank.
      else if (limit.adaptive() && chargeWindow.coolingNeeded) reason="Waiting for cooler cells"; // Heat would increase this restriction.
      else if (limit.adaptive() && chargeWindow.warmingNeeded) reason=heating?"Heating battery":"Waiting for warmer cells"; // Charge and heat are separate conditions.
      else if (!lineChargerRatingPermitted()) reason="Battery limit below charger output"; // A switched charger cannot follow a lower setpoint.
      else if (chargeLimitHolding) reason="Battery current recovery"; // Retain any existing measured-current hold.
      else if (!bank.canCharge() || batteryChargeProtectionLatched()) reason="Battery protection"; // Remaining pack permissions.
      else if (!permission && limit.adaptive() && !adaptiveChargerAllowed(channel) && reservedChargeA+limit.lineChargerA>chargeWindow.limitA) reason="Charge current limit"; // Current committed to other sources is not a full battery.
      else if (!permission) reason="Checking charger current"; // Do not claim insufficient current while waiting for a settled measurement.
      else reason=commanded?"Charger on":"Ready to charge"; // On describes the output, never an unmetered DC contribution.
      break; // This controller has one configured Line Power charger output.
    } // End configured charger selection.
  } // End decision capture.
}; // End shared charger and heater state.

String lineChargeStatusJson() { // Keep controls, status and chart entry points on one decision.
  const uint32_t now=millis(); LineChargeDecision v; v.read(now); // Read without commanding equipment.
  const auto &p=linePowerControl; const auto &s=controllerConfig.chargeCurrentLimit; const auto *meter=linePowerMeter(); // Respect the chosen meter even after a trip.
  const auto number=[](float x){return isfinite(x)?String(x,3):String("null");}; // Preserve missing measurements.
  const auto flag=[](bool x){return x?"true":"false";}; // Emit JSON booleans.
  const bool fresh=meter && meter->connected && meter->lastResponseMs && now-meter->lastResponseMs<=LinePowerControl::freshMs && (!p.tripped || (meter->lastResponseMs-p.openedAt<0x80000000UL && meter->lastResponseMs!=p.openedAt)); // Do not display a pre-trip reading as post-trip evidence.
  const bool adaptive=s.adaptive() && chargeBudgetSampleMs && now-chargeBudgetSampleMs<=BATTERY_STALE_MS; // Expired limits cannot grant new starts.
  String out; out.reserve(1120); // Bounded operational state, no profile table in each live update.
  out=String("{\"supply_a\":")+s.line.supplyA+",\"full_draw_a\":"+number(s.line.fullDrawA)+",\"reserve_a\":"+number(s.line.reserveA)+",\"output_a\":"+number(s.lineChargerA); // Both sides of the charger.
  out+=String(",\"monitor_id\":\"")+(meter?jsonEscape(meter->id):String())+"\",\"current_a\":"+number(fresh && meter->currentA.valid?meter->currentA.value:NAN)+",\"voltage_v\":"+number(fresh && meter->voltageV.valid?meter->voltageV.value:NAN); // Measurements are independent of contact position.
  out+=String(",\"overload\":")+flag(p.tripped && !p.memoryFault)+",\"memory_fault\":"+flag(p.memoryFault)+",\"trip_a\":"+number(p.tripA)+",\"trip_limit_a\":"+number(p.tripLimitA)+",\"release\":\""+(p.opening==LinePowerControl::Opening::OPEN?"open":p.opening==LinePowerControl::Opening::FAILED?"failed":p.tripped?"requested":"idle")+"\""; // Preserve the latched cause.
  out+=String(",\"installed\":")+flag(v.installed)+",\"auto\":"+flag(v.automatic)+",\"requested\":"+flag(v.requested)+",\"permitted\":"+flag(v.permission)+",\"commanded\":"+flag(v.commanded)+",\"relay_on\":"+(v.relayKnown?flag(v.relayOn):"null"); // Keep each permission layer distinct.
  out+=String(",\"restart_remaining_s\":")+p.restartSeconds(s.line.restartMs,now); // Share the controller's real restart interval with every display.
  out+=String(",\"reason\":\"")+v.reason+"\",\"capacity_reason\":\""+p.reason+"\",\"net_a\":"+number(v.netA)+",\"capacity_ah\":"+number(adaptive?chargeWindow.capacityAh:NAN)+",\"cell_c\":"+number(s.adaptive()&&!adaptive?NAN:v.cellC); // Report the actual limiting bank inputs.
  out+=String(",\"minimum_c\":")+number(adaptive?chargeWindow.minimumC:NAN)+",\"minimum_exclusive\":"+flag(chargeWindow.minimumExclusive)+",\"required_c\":"+number(adaptive?chargeWindow.requiredC:NAN)+",\"exclusive\":"+flag(chargeWindow.exclusive)+",\"cooling\":"+flag(adaptive && chargeWindow.coolingNeeded); // Explain the next applicable temperature step.
  out+=String(",\"heat_requested\":")+flag(v.heatRequested)+",\"heat_accepted\":"+flag(v.heatAccepted)+",\"heat_for_charge\":"+flag(v.preheating)+",\"heater_on\":"+(v.heatKnown?flag(v.heating):"null"); // Requests and replies cannot prove the pads are running.
  out+=String(",\"heater_c\":")+number(v.heaterC)+",\"target_c\":"+number(v.heatTargetC)+",\"heat_reason\":\""+v.heatReason+"\"}"; // All pages share this probe pair, target and status.
  return out; // One shared decision per live snapshot.
} // End charging read model.

void recordLineChargeTransitions() { // Event recording never depends on a dashboard being open.
  static uint32_t lastMs=0; const uint32_t now=millis(); // Coalesce fast control passes.
  if (now-lastMs<200UL) return; lastMs=now; // Use the current live decision, including short sheds.
  static const char *prior=nullptr,*priorHeat=nullptr; static bool hadRequest=false,hadHeat=false,wasHeating=false; // Observe the end of autonomous heating too.
  LineChargeDecision v; v.read(now); // Share the actual permissions with all displays.
  if (v.installed && (v.requested || hadRequest) && (!prior || strcmp(prior,v.reason) || v.requested!=hadRequest)) { // A steady prohibition is not a stream of events.
    const char *label=!v.requested?"Request ended":v.commanded && v.permission?"Charging enabled":hadRequest?"Charging paused":"Charging waiting"; // Report command permission honestly.
    logEvent("info","ac_charger",String(label)+" - "+v.reason); // Include the actual limitation or resume condition.
  } // End charger transition.
  if ((v.heatRequested || hadHeat || v.heating || wasHeating) && (!priorHeat || strcmp(priorHeat,v.heatReason) || hadHeat!=v.heatRequested)) { // Ignore routine renewals and unrelated charger changes.
    const char *label=hadHeat && !v.heatRequested?"Heat request ended":v.heating?"Heater confirmed":!strcmp(v.heatReason,"Heat requested")?"Battery accepted heat request":v.heatReason; // Describe the change without duplicating the reason.
    logEvent("info","jbd_heater",label); // The heater event never contains charger setup text.
  } // End of heat transition.
  prior=v.reason; priorHeat=v.heatReason; hadRequest=v.requested; hadHeat=v.heatRequested; wasHeating=v.heating; // Suppress identical events.
} // End transition log.

void serviceAtsController() {
  static uint32_t lastServiceMs = 0;
  static bool outputStateInitialized = false;
  static bool priorOutputValid = false;
  static uint32_t lastUrgentReplyMs=0; // One new combined-current observation can advance the next scheduled check once.
  const uint32_t now=millis(); // Use the same clock for the scheduled pass and early meter check.
  if (now-lastServiceMs<100UL) { // Keep normal transfer supervision at its established cadence.
    const uint8_t channel=controllerConfig.acChargerOutputChannel; // Follow the assigned AC charger rather than a fixed output number.
    if (!channel || channel>8 || localIoState.outputRequestedHigh[channel-1]!=controllerConfig.acChargerOutputActiveHigh || boardOutputMode(channel)) return; // Only automatic charger outputs can need an immediate drop.
    const auto *meter=linePowerMeter(); // A second AC meter must not control this charger's budget.
    if (!meter || !meter->connected || !meter->lastResponseMs || meter->lastResponseMs==linePowerControl.lastSample || meter->lastResponseMs==lastUrgentReplyMs) return; // Do not count one response twice.
    lastUrgentReplyMs=meter->lastResponseMs; // Consume the wakeup even when the normal decision rejects a reading.
  } // Use the ordinary source, meter, trip and feedback logic for the new reading.
  lastServiceMs=now; // The full control pass below replaces the pending scheduled pass.
  if (controllerConfig.transfer.dual()) { serviceContactorTransfer(now); return; } // The legacy observer is never a second transfer owner.
  if (controllerConfig.transfer.design==TransferDesign::LEGACY) serviceLineCurrent(now,acChargerSourcePermitted(),transferChargerReleased(false)); // An assisted switch can shed charging but cannot drive a separate contactor.
  if (controllerConfig.transfer.design != TransferDesign::LEGACY) return; // Unknown hardware remains inactive.

  const bool aFresh = acInputFresh(localIoState.aAcPresentKnown, localIoState.aAcPresentSampleMs);
  const bool bFresh = acInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs);
  const bool aAvailable = aFresh && localIoState.aAcPresent;
  const bool bAvailable = bFresh && localIoState.bAcPresent;
  const AcTransferPosition position = observedAtsSupply();
  atsState.confirmedSource = position == AcTransferPosition::INVERTER ? AtsSource::INVERTER :
      position == AcTransferPosition::LINE_POWER ? AtsSource::LINE_POWER : AtsSource::OFF;

  // A can arrive after a failed startup, but a dropout caused by an attempted
  // transfer must never rearm that physical attempt. A timer alone never can.
  if (aFresh && bFresh) {
    const bool bChanged = atsState.sourceStateKnown && bAvailable != atsState.lastBAvailable;
    const bool aReturned = atsState.sourceStateKnown && aAvailable && !atsState.lastAAvailable;
    if (bChanged || (aReturned && !atsState.assistAttempted)) {
      atsState.attemptUsed = false;
      atsState.fault = false;
      atsState.aPresentSinceMs = 0;
    }
    if (bChanged) {
      atsState.assistAttempted = false;
      atsState.returnToBPending = false;
      atsState.returnToBFailed = false;
    }
    atsState.sourceStateKnown = true;
    atsState.lastAAvailable = aAvailable;
    atsState.lastBAvailable = bAvailable;
  }

  float outputVoltageV = NAN;
  bool outputKnown = false;
  const bool outputValid = camperAcOutputValid(outputVoltageV, outputKnown);
  atsState.outputAcValid = outputValid;
  atsState.outputVoltageV = outputVoltageV;
  atsState.outputSampleMs = outputKnown ? now : 0;
  if (outputKnown) {
    if (outputStateInitialized && outputValid != priorOutputValid)
      logEvent(outputValid ? "info" : "warning", "ats", outputValid ?
          (isfinite(outputVoltageV) ? String("Camper AC restored, ") + String(outputVoltageV, 1) + " V" :
          String("Camper AC restored; output voltage relay confirmed")) : String("Camper AC output lost"));
    priorOutputValid = outputValid;
    outputStateInitialized = true;
  }

  // Only Controls -> Outputs may hold the physical relay regardless of policy.
  if (boardOutputMode(controllerConfig.atsTransferAssistOutputChannel) != 0) {
    atsState.rawAssistOverride = true;
    atsState.assistActive = false;
    atsState.assistReleasePending = false;
    strlcpy(atsState.reason, "B->A Transfer Assist is under manual RO override", sizeof(atsState.reason));
    return;
  }
  if (atsState.rawAssistOverride) {
    atsState.rawAssistOverride = false;
    atsState.assistReleasePending = true;
    atsState.attemptUsed = false;
    atsState.assistAttempted = false;
  }
  if (atsState.assistReleasePending) {
    releaseTransferAssist("B->A Transfer Assist OFF confirmed");
    return;
  }

  if (position == AcTransferPosition::CONFLICT) {
    if (atsState.assistActive) releaseTransferAssist("Invalid ATS position feedback; Transfer Assist OFF", "error");
    atsState.confirmedSource = AtsSource::OFF;
    atsState.phase = AtsPhase::FAULT;
    if (!atsState.fault) logEvent("error", "ats", "Invalid ATS position feedback: A and B both active");
    atsState.fault = true;
    strlcpy(atsState.reason, "Invalid ATS position feedback: A and B both active", sizeof(atsState.reason));
    return;
  }
  if (position == AcTransferPosition::INVERTER) atsState.confirmedSource = AtsSource::INVERTER;
  else if (position == AcTransferPosition::LINE_POWER) atsState.confirmedSource = AtsSource::LINE_POWER;
  else atsState.confirmedSource = AtsSource::OFF;

  if (atsState.assistActive) {
    if (controllerConfig.operatingMode != OperatingMode::ACTIVE) {
      releaseTransferAssist("Storage selected; B->A Transfer Assist OFF");
      atsState.attemptUsed = true;
      atsState.bLossSinceMs = 0;
      return;
    }
    if (!aAvailable || !bFresh || bAvailable || position == AcTransferPosition::UNKNOWN ||
        (!controllerConfig.inverterRemote.automaticSocEnabled && controllerConfig.inverterManualMode < 0)) {
      releaseTransferAssist("Source/position evidence changed; B->A Transfer Assist OFF", "warning");
      atsState.attemptUsed = true;
      atsState.bLossSinceMs = 0;
      return;
    }
    if (position == AcTransferPosition::INVERTER) {
      releaseTransferAssist(controllerConfig.atsUseOutputVoltageFeedback ? "Source A supplies camper AC; B->A Transfer Assist OFF" :
          outputValid ? "ATS Position A and camper AC confirmed; B->A Transfer Assist OFF" :
          outputKnown ? "ATS Position A confirmed; assist OFF; camper output AC absent" :
          "ATS Position A confirmed; Transfer Assist OFF; camper AC measurement unavailable");
      if (atsState.assistReleasePending) return;
      if (outputKnown && !outputValid) {
        atsState.phase = AtsPhase::FAULT;
        atsState.fault = true;
        strlcpy(atsState.reason, "ATS on A but camper output AC is absent; assist OFF, no repeat transfer", sizeof(atsState.reason));
        logEvent("error", "ats", atsState.reason);
        return;
      }
      atsState.phase = AtsPhase::CONFIRMED;
      atsState.fault = false;
      strlcpy(atsState.reason, outputKnown ? "Source A takeover confirmed" :
          "ATS on A; camper AC output not measured", sizeof(atsState.reason));
      logEvent("info", "ats", atsState.reason);
      return;
    }
    if (static_cast<uint32_t>(now - atsState.assistStartedMs) >= controllerConfig.atsTransferTimeoutMs) {
      releaseTransferAssist("B->A Transfer Assist timed out and was released", "error");
      atsState.fault = true;
      atsState.phase = AtsPhase::FAULT;
      strlcpy(atsState.reason, "B->A transfer failed before configured timeout", sizeof(atsState.reason));
      logEvent("error", "ats", atsState.reason);
      return;
    }
    return;
  }

  if (bAvailable) {
    atsState.bLossSinceMs = 0;
    if (atsState.returnToBFailed) return; // Keep recovered A available; never bounce on a timer.
    if (controllerConfig.atsUseOutputVoltageFeedback && position != AcTransferPosition::LINE_POWER) {
      atsState.phase = AtsPhase::OPENING;
      strlcpy(atsState.reason, !outputKnown ? "Camper AC output sensing unavailable" :
          outputValid ? "Camper AC live; supplying source unknown" :
          "Camper AC absent; observing transfer to B", sizeof(atsState.reason));
    }
    if (position == AcTransferPosition::LINE_POWER && (outputValid || !outputKnown)) {
      atsState.returnToBPending = false;
      atsState.fault = false;
      atsState.phase = AtsPhase::CONFIRMED;
      strlcpy(atsState.reason, outputKnown ? "Source B and camper AC confirmed" :
          "ATS on B; camper AC output not measured", sizeof(atsState.reason));
    } else if (controllerConfig.inverterRemote.automaticSocEnabled &&
        inverterRemoteState.targetKnown && !inverterRemoteState.targetOn) {
      if (!atsState.returnToBPending) {
        atsState.returnToBPending = true;
        atsState.returnToBSinceMs = now;
      }
      if (static_cast<uint32_t>(now - atsState.returnToBSinceMs) >= controllerConfig.atsTransferTimeoutMs) {
        atsState.returnToBPending = false;
        atsState.returnToBFailed = true;
        atsState.fault = true;
        atsState.phase = AtsPhase::FAULT;
        strlcpy(atsState.reason, controllerConfig.operatingMode == OperatingMode::STORAGE ?
            "Return to B failed; Storage keeps inverter OFF" :
            "Return to B failed; recovering inverter A without repeated transfers", sizeof(atsState.reason));
        logEvent("error", "ats", atsState.reason);
      }
    }
    return;
  }

  if (!bFresh) {
    atsState.bLossSinceMs = 0;
    atsState.phase = AtsPhase::OPENING;
    strlcpy(atsState.reason, "Source B state unknown; Transfer Assist inhibited", sizeof(atsState.reason));
    return;
  }

  // A normal manual ON still permits assistance; manual OFF does not.
  const bool inverterPermitted = controllerConfig.inverterRemote.automaticSocEnabled ||
      (inverterRemoteState.targetKnown && inverterRemoteState.targetOn);
  if (controllerConfig.operatingMode != OperatingMode::ACTIVE || !inverterPermitted) {
    atsState.bLossSinceMs = 0;
    atsState.phase = AtsPhase::OPENING;
    strlcpy(atsState.reason, "Source B is absent; inverter automatic takeover is not enabled", sizeof(atsState.reason));
    return;
  }
  if (!atsState.bLossSinceMs) atsState.bLossSinceMs = now;

  if (!aAvailable) {
    atsState.aPresentSinceMs = 0;
    if (inverterRemoteState.feedbackFailureNotified && inverterRemoteState.targetOn) {
      if (!atsState.attemptUsed) logEvent("error", "ats", "Inverter start failed: Source A AC absent; Transfer Assist remains OFF");
      atsState.attemptUsed = true;
      atsState.fault = true;
      atsState.phase = AtsPhase::FAULT;
      strlcpy(atsState.reason, "No Source A AC; automatic transfer stopped", sizeof(atsState.reason));
    } else if (!atsState.attemptUsed) {
      strlcpy(atsState.reason, "Waiting for actual Source A AC; Transfer Assist OFF", sizeof(atsState.reason));
    }
    return;
  }
  if (!atsState.aPresentSinceMs) atsState.aPresentSinceMs = now;

  // The CENYB gets the first opportunity to transfer naturally. RO2 is used
  // only after Source A actually exists and the camper bus is still not restored.
  if (position == AcTransferPosition::INVERTER) {
    if (outputKnown && !outputValid) {
      if (!atsState.fault) logEvent("error", "ats", "Source A present and ATS on A, but camper output AC is absent; no transfer attempted");
      atsState.fault = true;
      atsState.phase = AtsPhase::FAULT;
      atsState.attemptUsed = true;
      strlcpy(atsState.reason, "ATS on A; camper output AC absent", sizeof(atsState.reason));
      return;
    }
    atsState.phase = AtsPhase::CONFIRMED;
    atsState.fault = false;
    strlcpy(atsState.reason, outputKnown ? "Source A supplies camper AC; Transfer Assist OFF" :
        "ATS on A; camper AC output not measured", sizeof(atsState.reason));
    return;
  }
  if (atsState.attemptUsed) {
    atsState.phase = AtsPhase::FAULT;
    strlcpy(atsState.reason, "Transfer attempt used; waiting for a source change or explicit retry", sizeof(atsState.reason));
    return;
  }
  if (position == AcTransferPosition::UNKNOWN) {
    strlcpy(atsState.reason, controllerConfig.atsUseOutputVoltageFeedback ?
        "Camper output/source sensing unavailable; Transfer Assist inhibited" :
        "ATS position feedback unavailable; Transfer Assist inhibited", sizeof(atsState.reason));
    return;
  }
  if (static_cast<uint32_t>(now - atsState.aPresentSinceMs) < controllerConfig.atsNaturalTransferGraceMs) {
    atsState.phase = AtsPhase::OPENING;
    strlcpy(atsState.reason, "Source A present; allowing normal CENYB transfer", sizeof(atsState.reason));
    return;
  }

  atsState.attemptUsed = true;
  atsState.assistAttempted = true;
  atsState.assistActive = true; // Track a potentially accepted write even if its readback fails.
  atsState.assistStartedMs = now;
  if (!writeTransferAssist(true)) {
    releaseTransferAssist("Transfer Assist assertion unconfirmed; cancelling attempt", "error");
    atsState.fault = true;
    atsState.phase = AtsPhase::FAULT;
    strlcpy(atsState.reason, "B->A Transfer Assist assertion could not be confirmed", sizeof(atsState.reason));
    logEvent("error", "ats", atsState.reason);
    return;
  }
  atsState.assistActive = true;
  atsState.assistStartedMs = now;
  atsState.phase = AtsPhase::CLOSING;
  atsState.fault = false;
  strlcpy(atsState.reason, controllerConfig.atsUseOutputVoltageFeedback ?
      "B->A Transfer Assist ON; waiting for camper output voltage" :
      "B->A Transfer Assist ON; waiting for Position A and camper AC", sizeof(atsState.reason));
  logEvent("info", "ats", "B->A Transfer Assist ON");
}

String atsStatusJson() {
  const String resetId = transferResetId(); // Omit recovery during normal service.
  const char *resetIssue = resetId.length() ? transferResetIssue() : nullptr; // Use the same observation for the reason and button.
  bool sourceCalculated = false; // Distinguish measured delivery from an inferred source.
  const AtsSource supplyingSource = supplyingAtsSource(sourceCalculated);
  const AcTransferPosition position = observedAtsPosition();
  const char *positionText = position == AcTransferPosition::INVERTER ? "a" :
      position == AcTransferPosition::LINE_POWER ? "b" : position == AcTransferPosition::NEITHER ? "neither" :
      position == AcTransferPosition::CONFLICT ? "invalid" : "unknown";
  const auto &pair = atsState.pair; // Expose confirmed source independently of the command.
  const bool dual = controllerConfig.transfer.dual(); // Preserve existing legacy responses where applicable.
  const bool aKnown = acInputFresh(localIoState.atsPositionAKnown, localIoState.atsPositionASampleMs); // Expire old contact indications even if a prior reading was valid.
  const bool bKnown = acInputFresh(localIoState.atsPositionBKnown, localIoState.atsPositionBSampleMs); // Apply the same age rule to the other contactor.
  const bool outputKnown = acInputFresh(atsState.outputSampleMs != 0, atsState.outputSampleMs); // Keep a missing or stale AC reading distinct from Off.
  const bool aFresh = acInputFresh(localIoState.aAcPresentKnown, localIoState.aAcPresentSampleMs, 350UL); // Only current source feedback can describe startup.
  const bool starting = dual && (pair.request == AtsSource::INVERTER || pair.request == AtsSource::AUTO) && aFresh && !localIoState.aAcPresent && // Never infer a start from a selected button alone.
      inverterRemoteState.targetKnown && inverterRemoteState.targetOn && pair.step != ContactorSequence::Step::FAULT && pair.step != ContactorSequence::Step::LOCKED; // Show the actual remote target.
  const bool checking = dual && aFresh && localIoState.aAcPresent && pair.step == ContactorSequence::Step::QUALIFY && pair.pending == AtsSource::INVERTER; // Continue the startup label while the AC signal settles.
  return String("{\"hardware\":\"") + controllerConfig.transfer.name() + // Show the fitted design for wiring review.
      "\",\"requested\":\"" + (dual && pair.request == AtsSource::OFF ? "off" : atsSourceText(dual ? pair.request : AtsSource::AUTO)) + // Explicit Off is different from unknown delivered power.
      "\",\"off_supported\":" + (dual ? "true" : "false") + // Older controllers do not recognize Off as a transfer request.
      ",\"restart_selection\":" + (!dual || pair.restartSaveFailed ? "null" : controllerConfig.transfer.keepOffOnRestart ? "\"off\"" : "\"auto\"") + // Report the saved selection independently of the current command.
      ",\"last_missed_pickup\":" + (dual && pair.missedSource != AtsSource::OFF ? String("{\"source\":\"") + atsSourceText(pair.missedSource) + // Keep the command target distinct from measured power.
      "\",\"position_seen\":" + ((pair.missedEvidence & 1U) ? "true" : "false") + ",\"output_seen\":" + ((pair.missedEvidence & 2U) ? "true" : "false") + "}" : String("null")) + // Report only qualified samples during the attempt.
      ",\"transfer_reset_id\":\"" + resetId + "\",\"transfer_reset_ready\":" + (resetId.length() && !resetIssue ? "true" : "false") + // An active fault and confirmed release are both required.
      ",\"transfer_reset_reason\":\"" + jsonEscape(resetIssue ? resetIssue : "") + "\"" + // Explain the remaining condition without replacing the fault cause.
      ",\"inverter_starting\":" + (checking || (starting && !inverterRemoteState.feedbackFailureNotified) ? "true" : "false") + // Cover startup and qualification with one state.
      ",\"inverter_start_timeout\":" + (starting && inverterRemoteState.feedbackFailureNotified ? "true" : "false") + // A failed start is not delivery.
      ",\"source_a_available\":" + (acInputFresh(localIoState.aAcPresentKnown, localIoState.aAcPresentSampleMs) ? (localIoState.aAcPresent ? "true" : "false") : "null") + // A stale inverter indication is unknown.
      ",\"source_b_available\":" + (acInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs) ? (localIoState.bAcPresent ? "true" : "false") : "null") + // Read Line Power availability with the same clock as transfer status.
      ",\"inverter_command\":" + (dual && pair.command == AtsSource::INVERTER ? "true" : "false") + // Report demand independently of position feedback.
      ",\"line_power_command\":" + (dual && pair.command == AtsSource::LINE_POWER ? "true" : "false") + // Line Power contactor intent.
      ",\"shore_command\":" + (dual && pair.command == AtsSource::LINE_POWER ? "true" : "false") + // Supply the same state to dashboards installed before v4.0.5.
      ",\"commissioned\":" + (controllerConfig.transfer.design == TransferDesign::LEGACY || (dual && controllerConfig.validTransferMap() && installedTransferTiming.valid() && !atsState.releaseUnverified && pair.step != ContactorSequence::Step::LOCKED && pair.step != ContactorSequence::Step::FAULT) ? "true" : "false") + // Compatibility status reports operating readiness, never manual approval.
      ",\"effective\":\"" + atsSourceText(supplyingSource) +
      "\",\"confirmed\":\"" + atsSourceText(atsState.confirmedSource) + "\",\"phase\":\"" + atsPhaseText(atsState.phase) +
      "\",\"fault\":" + (atsState.fault ? "true" : "false") + ",\"reason\":\"" + jsonEscape(atsState.reason) +
      "\",\"position\":\"" + positionText + "\",\"transfer_assist_active\":" + (atsState.assistActive ? "true" : "false") +
      ",\"feedback_basis\":\"" + (controllerConfig.atsUseOutputVoltageFeedback ? "output_voltage" : "position_contacts") + "\"" +
      ",\"source_calculated\":" + (sourceCalculated ? "true" : "false") +
      ",\"source_basis\":\"" + (sourceCalculated ? "automatic_a_priority" : "observed_feedback") + "\"" +
      ",\"camper_ac_di\":" + controllerConfig.camperAcPresentInputChannel +
      ",\"transfer_assist_do\":" + controllerConfig.atsTransferAssistOutputChannel +
      ",\"position_a_di\":" + controllerConfig.atsPositionAInputChannel + ",\"position_b_di\":" + controllerConfig.atsPositionBInputChannel +
      ",\"position_a\":" + (!controllerConfig.atsUseOutputVoltageFeedback && aKnown ? (localIoState.atsPositionA ? "true" : "false") : "null") + // Report only recent direct inverter position feedback.
      ",\"position_b\":" + (!controllerConfig.atsUseOutputVoltageFeedback && bKnown ? (localIoState.atsPositionB ? "true" : "false") : "null") + // Report only recent direct Line Power position feedback.
      ",\"contact_a\":" + (aKnown ? (localIoState.atsPositionA ? "true" : "false") : "null") + // Keep the inverter contact input separate from the selected source.
      ",\"contact_b\":" + (bKnown ? (localIoState.atsPositionB ? "true" : "false") : "null") + // Keep the Line Power contact input separate from the selected source.
      ",\"output_ac_valid\":" + (outputKnown ? (atsState.outputAcValid ? "true" : "false") : "null") + // Null means that delivery is unknown.
      ",\"output_voltage_v\":" + (isfinite(atsState.outputVoltageV) ? String(atsState.outputVoltageV, 1) : String("null")) + "}";
}

String acPowerFlowJson() {
  bool sourceCalculated = false;
  const AtsSource supplyingSource = supplyingAtsSource(sourceCalculated);
  const uint32_t now = millis();
  auto fresh = [&](uint32_t sampleMs, uint32_t maximumAge) {
    return sampleMs && static_cast<uint32_t>(now - sampleMs) <= maximumAge;
  };
  const bool aFresh = localIoState.aAcPresentKnown && fresh(localIoState.aAcPresentSampleMs, 1500UL);
  const bool bFresh = localIoState.bAcPresentKnown && fresh(localIoState.bAcPresentSampleMs, 1500UL);
  const bool vehicleFresh = localIoState.vehiclePowerAvailableKnown && fresh(localIoState.vehiclePowerSampleMs, CONTROLLER_STALE_MS);
  const bool generatorFresh = localIoState.generatorRunningKnown && fresh(localIoState.generatorSampleMs, CONTROLLER_STALE_MS);
  const bool inverterLoadFresh = controllerConfig.inverterShuntEnabled && inverterLoadMeterState.fresh();
  const PzemAcMeterState *acMeter = freshConfiguredPzemAcMeter();
  const ModularDeviceRecord *acMeterRecord = acMeter ? findModularDevice(acMeter->id) : nullptr;

  bool acChargerEnableKnown = false, renogyEnableKnown = false, camperDcKnown = false;
  const bool acChargerEnabled = boardOutputLogicalEnabled(controllerConfig.acChargerOutputChannel,
      controllerConfig.acChargerOutputActiveHigh, acChargerEnableKnown);
  const bool renogyEnabled = boardOutputLogicalEnabled(controllerConfig.renogyOutputChannel,
      controllerConfig.automationOutputsActiveHigh, renogyEnableKnown);
  const bool camperDcEnabled = boardOutputLogicalEnabled(controllerConfig.camperDcMasterOutputChannel,
      controllerConfig.camperDcMasterOutputActiveHigh, camperDcKnown);

  const AcTransferPosition observed = observedAtsPosition();
  const char *position = observed == AcTransferPosition::INVERTER ? "a" :
      observed == AcTransferPosition::LINE_POWER ? "b" : observed == AcTransferPosition::NEITHER ? "neither" :
      observed == AcTransferPosition::CONFLICT ? "invalid" : "unknown";

  const String acMeterJson = acMeter && acMeterRecord ? String("{\"id\":\"") + jsonEscape(acMeterRecord->id) + "\",\"name\":\"" + jsonEscape(acMeterRecord->name) +
      "\",\"fresh\":true,\"voltage_v\":" + String(acMeter->voltageV.value, 1) +
      ",\"current_a\":" + String(acMeter->currentA.value, 3) + ",\"power_w\":" + String(acMeter->activePowerW.value, 1) +
      ",\"energy_wh\":" + String(acMeter->energyWh.value, 0) + ",\"frequency_hz\":" + String(acMeter->frequencyHz.value, 1) +
      ",\"power_factor\":" + String(acMeter->powerFactor.value, 2) + "}" : String("null");

  return String("{\"source_a_available\":") + (aFresh ? (localIoState.aAcPresent ? "true" : "false") : "null") +
      ",\"source_b_available\":" + (bFresh ? (localIoState.bAcPresent ? "true" : "false") : "null") +
      ",\"ats_position\":\"" + position + "\",\"ats_phase\":\"" + atsPhaseText(atsState.phase) + "\",\"ats_fault\":" + (atsState.fault ? "true" : "false") +
      ",\"supplying_source\":\"" + atsSourceText(supplyingSource) + "\"" +
      ",\"source_calculated\":" + (sourceCalculated ? "true" : "false") +
      ",\"source_basis\":\"" + (sourceCalculated ? "automatic_a_priority" : "observed_feedback") + "\"" +
      ",\"feedback_basis\":\"" + (controllerConfig.atsUseOutputVoltageFeedback ? "output_voltage" : "position_contacts") + "\"" +
      ",\"transfer_assist_active\":" + (atsState.assistActive ? "true" : "false") +
      ",\"ats_output_ac_valid\":" + (acInputFresh(atsState.outputSampleMs != 0, atsState.outputSampleMs) ? (atsState.outputAcValid ? "true" : "false") : "null") + // Use the same freshness rule as the transfer card.
      ",\"vehicle_power_available\":" + (vehicleFresh ? (localIoState.vehiclePowerAvailable ? "true" : "false") : "null") +
      ",\"renogy_enable_known\":" + (renogyEnableKnown ? "true" : "false") +
      ",\"renogy_enabled\":" + (renogyEnableKnown ? (renogyEnabled ? "true" : "false") : "null") +
      ",\"ac_charger_enable_known\":" + (acChargerEnableKnown ? "true" : "false") +
      ",\"ac_charger_source_permitted\":" + (acChargerSourcePermitted() ? "true" : "false") +
      ",\"ac_charger_enabled\":" + (acChargerEnableKnown ? (acChargerEnabled ? "true" : "false") : "null") +
      ",\"generator_running\":" + (generatorFresh ? (localIoState.generatorRunning ? "true" : "false") : "null") +
      ",\"camper_dc_master_known\":" + (camperDcKnown ? "true" : "false") +
      ",\"camper_dc_master_enabled\":" + (camperDcKnown ? (camperDcEnabled ? "true" : "false") : "null") +
      ",\"camper_dc_load_fresh\":" + (dcLoadMeterState.fresh() ? "true" : "false") +
      ",\"camper_dc_load_w\":" + (dcLoadMeterState.fresh() ? String(dcLoadMeterState.powerW(), 2) : String("null")) +
      ",\"inverter_load_fresh\":" + (inverterLoadFresh ? "true" : "false") +
      ",\"inverter_load_w\":" + (inverterLoadFresh ? String(inverterLoadMeterState.powerW(), 2) : String("null")) +
      ",\"ac_meter\":" + acMeterJson + "}";
}

const char *operatingModeText(OperatingMode mode) { // Return the public operating-mode name.
  switch (mode) {
    case OperatingMode::ACTIVE: return "active";
    case OperatingMode::STORAGE: return "storage";
  }
  return "active";
}

#include "GeneratorPolicy.h" // Generator start, manual handover, stop thresholds, feedback and timing.
