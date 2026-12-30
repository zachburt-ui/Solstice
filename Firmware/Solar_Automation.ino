/*
 * SOC-based charger policy with direct controller commands.
 *
 * The Waveshare relay bank is reserved for local loads and generator I/O. PV
 * chargers are no longer switched through three array relays. Each configured
 * charger receives its own enable/disable command over its live transport;
 * missing telemetry or a failed readback leaves that charger unavailable.
 */

#include <esp_heap_caps.h> // Prepare policy records without consuming the network's internal-memory reserve.
#include <esp_memory_utils.h> // Verify that the detached command vector resides in external RAM.
#include <mbedtls/platform_util.h> // Clear the detached owner before releasing it.
#include <sdkconfig.h> // Check the commissioned external-memory allocation threshold.
#include <new> // Handle allocation failure before changing live policy state.

static AcTransferPosition observedAtsSupply(); // Read the actual transfer position and output before counting AC demand.
static bool freshSolarTotal(float &watts); // Separate the reporting subtotal from complete fleet coverage.
static constexpr uint32_t SURPLUS_HEATING_DWELL_MS = 120000UL;
static uint32_t surplusHeatingChangedMs = 0;
static uint32_t solarAutomationLastServiceMs = 0;
static bool storageChargeRequested = false;
static bool solarPolicyInitialized = false, solarPolicyChargeRequested = false, solarBalanceOverride = false;
static bool directSolarPermitted = false; // Wait for an evaluated charging decision at startup.
static OperatingMode solarPolicyMode = OperatingMode::ACTIVE;
static const char *solarPolicyReason = "Waiting for battery data";
static const char *waterHeatingReason = "Waiting for battery data";
static bool chargeLimitHolding = false, chargeLimitFeedbackFresh = false;
static bool chargeLimitStopsConfirmed = false, chargeLimitManualExcluded = false;
static uint32_t chargeLimitStoppedSinceMs = 0;
static const char *chargeLimitReason = "Not configured";

static uint32_t lastVoltageSettings = 0, voltageRecoverySinceMs = 0, lastPackSampleMs = 0;
static bool voltageHolding = true, voltageStopsConfirmed = false;


struct BankChargeCycle { // Integrate only actual monitor observations, independent of browser refresh rate.
  ControllerConfiguration::ChargeProfile curve{}; // Reset timers if any manufacturer setting changes.
  unsigned chemistry=ControllerConfiguration::profileCount; // Never carry a completed cycle into another chemistry.
  char identity[48]{}; // Capture the physical instrument and registry ID without credentials.
  uint32_t last=0, start=0; // All taper intervals use monotonic sample time.
  bool full=false, due=false; // Measured completion and a scheduled charge request are independent.
  float absorption=NAN, maintenance=NAN, threshold=NAN, maximum=NAN; // Publish available whole-bank targets in volts.
  bool matches(const BatteryBankReading &bank) const { // Detect replacement before allowing a manual or automatic command.
    if (!bank.device || chemistry!=controllerConfig.profileIndex() || !curve.same(controllerConfig.chargeProfile())) return false; // Sender or curve changed.
    char key[sizeof(identity)]{}; const int n=snprintf(key,sizeof(key),"%s/%s",bank.device->id,bank.device->address); // Use the complete device identity.
    return n>0 && size_t(n)<sizeof(key) && !strcmp(key,identity); // A truncated address is never a match.
  } // End monitor comparison.
  bool update(const BatteryBankReading &bank) { // Evaluate the complete policy before any start in this control pass.
    const bool changed=!matches(bank); // A different monitor restarts both the taper interval and voltage recovery.
    if (changed) { // Forget completion evidence associated with another instrument.
      curve=controllerConfig.chargeProfile(); chemistry=controllerConfig.profileIndex(); // Read the committed chemistry, not an editor draft.
      last=start=0; full=due=false; identity[0]=0; // Reset even if the selected monitor is currently unavailable.
      if (bank.device) snprintf(identity,sizeof(identity),"%s/%s",bank.device->id,bank.device->address); // No private pairing data.
    } // End selection transition.
    const float c=curve.coefficient==0 ? NAN : bank.compensationC(curve.coefficient); // Avoid temperature work for uncompensated settings.
    absorption=curve.target(curve.absorptionV,c); maintenance=curve.target(curve.floatV,c); // Reference targets do not rewrite charger memory.
    threshold=curve.target(curve.chargedV,c); maximum=curve.target(curve.ceilingV,c); // Never raise the ceiling during a cold spell.
    const uint32_t now=millis(), epoch=curve.intervalDays?systemEpoch():0; // Read the synchronized clock only for requested maintenance.
    const bool schedule=epoch && curve.intervalDays && bank.device && !bank.voltageOnly && matches(bank); // Never schedule on a missing or unrelated instrument.
    if (schedule && (!energyCounters.storageCycleEpoch || strcmp(energyCounters.storageMonitor,identity))) { // Begin a new interval after selecting a new battery.
      energyCounters.storageCycleEpoch=epoch; strlcpy(energyCounters.storageMonitor,identity,sizeof(energyCounters.storageMonitor)); // Capture at the existing accounting cadence.
    } // No immediate unscheduled full charge.
    due=schedule && epoch>=energyCounters.storageCycleEpoch && (epoch-energyCounters.storageCycleEpoch)/86400UL>=curve.intervalDays; // Elapsed whole days survive a reboot and a clock correction.
    if (!curve.qualifyS || !isfinite(threshold) || threshold<=curve.resumeV || !bank.canCharge() || !bank.voltsMs || !bank.ampsMs || batteryChargeProtectionLatched() || jbdOvervoltageHolding()) { // Missing or protected data cannot demonstrate completion.
      full=false; last=start=0; due=false; return changed; // Require a new uninterrupted interval after a gap.
    } // End unavailable measurement.
    const uint32_t sample=now-max(uint32_t(now-bank.ampsMs),uint32_t(now-bank.voltsMs)); // Require both signals to have advanced.
    if (last && sample-last>BATTERY_STALE_MS) {start=0;full=false;} // Never integrate a telemetry outage.
    last=sample; // Repeated polls of one sample earn no additional qualification.
    if (bank.volts<=curve.resumeV) full=false; // Re-arm the cycle only below the selected recovery voltage.
    if (bank.volts<threshold || bank.amps<=0 || bank.amps>curve.tailA || !isfinite(maximum) || bank.volts>=maximum) start=0; // A stopped charger and discharge current cannot simulate taper.
    else if (!start) start=sample; // Record the beginning of a real taper.
    else if (!full && sample-start>=uint32_t(curve.qualifyS)*1000UL) { // Both readings remained in band for the entire owner-selected interval.
      full=true; logEvent("info","battery","Measured charge completion"); // Emit one event per cycle.
      if (schedule) energyCounters.storageCycleEpoch=epoch; // Schedule the next maintenance charge from an observed result.
    } // End taper measurement.
    if (full) due=false; // Never request another full charge while still full.
    return changed; // Let the voltage guard reset its recovery interval.
  } // End charge cycle.
  const char *status() const { // Measured completion is distinct from the SOC target.
    if (!curve.qualifyS) return "unset"; // Do not claim a result without complete manufacturer input.
    if (!last || millis()-last>BATTERY_STALE_MS || !isfinite(threshold)) return "waiting"; // Never leave a stale confirmation on screen.
    return full?"complete":start?"taper":"incomplete"; // Keep percent and charge completion separate.
  } // End current result.
}; // End charge-state tracking.
static BankChargeCycle bankCycle; // One explicitly selected whole-bank instrument.

static bool freshChargeVoltage() { // Retain pack checks even when a separate instrument supplies the displayed voltage.
  return isfinite(BatteryBankReading::read().protectedVolts()); // A missing identity or instrument yields unavailable.
} // End reading check.

bool batteryChargeVoltageBlocked() { // Apply protection on the command path as well as in automation.
  if (jbdOvervoltageHolding()) return true; // Preserve independent cell protection for every enabled BMS.
  const auto &limits=controllerConfig.chargeVoltage; const auto &profile=controllerConfig.chargeProfile(); // Evaluate both ceilings.
  if (!limits.enabled && !profile.configured()) return false; // Retain the configured installation when no supervisory thresholds apply.
  const auto bank=BatteryBankReading::read(); const float volts=bank.protectedVolts(); // The highest protected reading wins.
  if (!limits.valid() || !isfinite(volts) || !bankCycle.matches(bank) || limits.packed()!=lastVoltageSettings || voltageHolding) return true; // Do not authorize a start from old recovery evidence.
  if (limits.enabled && lroundf(volts*100.0f)>=limits.pauseCv) return true; // A new reading can demand an immediate stop.
  if (!profile.configured()) return false; // Normal pause and recovery remain independent from the charge profile.
  const float maximum=profile.target(profile.ceilingV,profile.coefficient==0 ? NAN : bank.compensationC(profile.coefficient)); // Recheck temperature at the command.
  return !isfinite(maximum) || maximum<=profile.resumeV || volts>=maximum; // Missing compensation or a high voltage requires a stop.
} // End synchronous voltage guard.

static void updateChargeVoltageHold() { // Advance hysteresis on actual monitor timestamps, never timer ticks alone.
  const auto &limits=controllerConfig.chargeVoltage; const auto &profile=controllerConfig.chargeProfile(); // Respect tighter constraints from either control.
  const auto bank=BatteryBankReading::read(); // Use one selected reading for the entire update.
  if (bankCycle.update(bank) || lastVoltageSettings!=limits.packed()) { // Requalify when the source or its configuration changes.
    lastVoltageSettings=limits.packed(); voltageHolding=true; voltageRecoverySinceMs=lastPackSampleMs=0; // Discard stale recovery credit.
  } // End configuration change.
  if (!limits.enabled && !profile.configured()) return; // No evaluator is needed for a display-only bank.
  const float volts=bank.protectedVolts(); // Use all protected pack voltages for a common stop and recovery.
  if (!limits.valid() || !isfinite(volts) || !bank.voltsMs || (profile.configured() && (!isfinite(bankCycle.maximum) || bankCycle.maximum<=profile.resumeV))) { // Require enough measurements for the active policy.
    voltageHolding=true; voltageRecoverySinceMs=lastPackSampleMs=0; return; // Repeat the full recovery after a gap.
  } // End unavailable feedback.
  const uint32_t sample=bank.voltsMs; // Use the selected monitor's observation time.
  if (lastPackSampleMs && sample-lastPackSampleMs>BATTERY_STALE_MS) {voltageHolding=true;voltageRecoverySinceMs=0;} // Reject stale intervals even if data returned before this pass.
  lastPackSampleMs=sample; const long cv=lroundf(volts*100.0f); // Keep the existing centivolt rule for the installed hold.
  if ((limits.enabled && cv>=limits.pauseCv) || (profile.configured() && volts>=bankCycle.maximum)) voltageHolding=true; // Stop at the first applicable ceiling.
  if (!voltageHolding || (limits.enabled && cv>limits.resumeCv) || (profile.configured() && volts>profile.resumeV)) {voltageRecoverySinceMs=0;return;} // Every limit must allow recovery.
  if (!voltageRecoverySinceMs) voltageRecoverySinceMs=sample; // Begin measured recovery.
  if (sample-voltageRecoverySinceMs>=30000UL) voltageHolding=false; // Preserve the existing 30-second recovery rule.
} // End voltage update.

const char *chargeVoltageWaitReason(){ // Read only the same limits and measurements as the voltage supervisor.
  if(jbdOvervoltageHolding())return "Battery cell protection"; // Never call an independent pack trip a startup check.
  const auto &limits=controllerConfig.chargeVoltage;const auto &profile=controllerConfig.chargeProfile(); // Both ceilings apply.
  if(!limits.valid())return "Check the charge voltage settings"; // A configuration error cannot clear with time.
  const auto bank=BatteryBankReading::read();const float volts=bank.protectedVolts(); // Include every protected pack.
  if(!isfinite(volts)||!bank.voltsMs)return "Waiting for battery voltage"; // An absent reading is not high voltage.
  const long cv=lroundf(volts*100.0f); // Match the installed centivolt comparison.
  if((limits.enabled&&cv>=limits.pauseCv)||(profile.configured()&&bankCycle.matches(bank)&&isfinite(bankCycle.maximum)&&volts>=bankCycle.maximum))return "Battery voltage limit"; // A measured ceiling has actually been reached.
  if((limits.enabled&&cv>limits.resumeCv)||(profile.configured()&&volts>profile.resumeV))return "Waiting for battery voltage to fall"; // Above the release threshold while held.
  return "Checking battery voltage"; // The controller requires steady samples even when voltage is already low enough.
} // This explanation never grants charge permission.

String chargeVoltageStatusJson() {
  const bool holding = batteryChargeVoltageBlocked();
  const auto number=[](float v){return isfinite(v)?String(v,3):String("null");}; // Represent an unavailable reference honestly.
  const auto selected=BatteryBankReading::read(); const bool current=bankCycle.matches(selected); // Do not display another chemistry's limits during a change.
  return String("{\"enabled\":") + (controllerConfig.chargeVoltage.enabled ? "true" : "false") +
      ",\"reason\":\"" + (holding ? chargeVoltageWaitReason() : "") + "\"" + // Distinguish a measured trip from the initial qualification interval.
      ",\"holding\":" + (holding ? "true" : "false") + ",\"stops_confirmed\":" +
      (holding && voltageStopsConfirmed ? "true" : "false") + ",\"battery_fresh\":" +
    (freshChargeVoltage() ? "true" : "false")+",\"completion\":\""+(current?bankCycle.status():"waiting")+"\",\"storage_due\":"+(current && bankCycle.due?"true":"false")+ // Report measured completion and maintenance separately.
    ",\"absorption_v\":"+number(current?bankCycle.absorption:NAN)+",\"float_v\":"+number(current?bankCycle.maintenance:NAN)+ // Publish reference targets without applying programming commands.
    ",\"charged_v\":"+number(current?bankCycle.threshold:NAN)+",\"maximum_v\":"+number(current?bankCycle.maximum:NAN)+",\"backstop\":"+jbdOvervoltageJson()+"}"; // Keep independent pack protection visible.
}

// EVE LF230 Rev D tables 9 and 10. These policy bands use the lower adjacent temperature allowance and step down early at high SOC.
struct CellCurrentWindow { // Keep the chemistry curve separate from source selection and actual current.
  float limitA=NAN,coldC=NAN,hotC=NAN,soc=NAN; // Unknown temperature or current must not look like a warm, empty battery.
  float capacityAh=NAN,controllingC=NAN,minimumC=NAN,requiredC=NAN; // Keep thermal decisions beside the whole-bank current allowance.
  bool warmingNeeded=false,coolingNeeded=false,exclusive=false,minimumExclusive=false; // Distinguish achievable temperatures from current or charge-level restrictions.
  void selectRange(const ChargeCurrentLimitSettings &limit,float requestedA) { // Search the user table in both directions, without assuming monotonic current limits.
    const auto &table=limit.cells(); const uint8_t col=soc>table.highPct?2:soc>table.midPct?1:0; // The highest pack charge level governs every band.
    float closest=INFINITY; // Pick the closest qualifying interval to the most restricted cell.
    for (uint8_t i=0;i<table.count;++i) { // No extrapolation below or above the programmed temperatures.
      const auto &band=table.bands[i]; const float possible=min(limit.ceilingA,band.rates[col]*capacityAh); // Use DC amps, never AC input.
      if (!(possible>0) || soc>=100) continue; // A zero-current band cannot permit charging.
      if (!isfinite(minimumC)) { minimumC=band.fromC; minimumExclusive=band.above; } // The first permitted temperature can depend on charge level.
      if (!(requestedA>limitA) || possible<requestedA) continue; // The current temperature already supports this rating, or this band cannot.
      const bool last=i+1==table.count; const float upper=last?table.throughC:table.bands[i+1].fromC; // A shared boundary has one owner.
      const bool heat=controllingC<band.fromC || (band.above && controllingC==band.fromC); // Cell must move above the lower edge.
      const float target=heat?band.fromC:upper; // On the warm side a cooler cell is required.
      const float distance=fabsf(controllingC-target); // Never offer a hidden or invented threshold.
      if (distance>=closest) continue; // Keep the nearest feasible band.
      closest=distance; requiredC=target; warmingNeeded=heat; coolingNeeded=!heat; // Report direction separately from the temperature.
      exclusive=heat?band.above:(!last && !table.bands[i+1].above); // Tell the user when equality is insufficient.
    } // End qualifying-range search.
  } // End thermal decision.
  bool read(const BatteryBankReading &bank) { // Check every enabled battery even when the net reading comes from a shunt.
    *this=CellCurrentWindow{}; // Never inherit a previously valid allowance across a lost reading.
    const auto &limit=controllerConfig.chargeCurrentLimit; // Read the currently active settings, including the installation rating.
    if (!limit.adaptive()||!limit.valid()||(!limit.custom && strcmp(controllerConfig.batteryChemistry,"lifepo4"))||!(controllerConfig.batteryCapacityAh>0)||!bank.usableSoc()||!isfinite(bank.amps)||!bank.ampsMs) return false; // Current-only and voltage-only monitors cannot qualify this profile.
    float cold=bank.compensationC(1),hot=bank.compensationC(-1); // This shared selector uses probes 2 and 3 of every recognized, fresh JBD.
    if (!isfinite(cold)||!isfinite(hot)||cold>hot) return false; // No thermally qualified pack means no current allocation.
    float capacity=controllerConfig.batteryCapacityAh,highest=bank.soc; // Never scale a limit up by counting BMS addresses.
    for (const auto &device:modularDevices) { // A smaller or more charged parallel pack can be the limiting one.
      if (!device.used||!device.enabled||device.family!=ModularDeviceFamily::JBD_BATTERY) continue; // A removed battery cannot supply data.
      const auto *pack=jbdReadingFor(device.id); // Use this device's own identification and samples.
      if (!pack||!pack->jbdFresh()||!pack->hardwareIdKnown||!pack->hardwareIdLive||(device.jbdHardwareId[0]&&strcmp(pack->hardwareId,device.jbdHardwareId))) return false; // Fail closed on changed identities.
      const float ah=BatteryBankReading::currentValue(pack->nominalCapacityAh),level=BatteryBankReading::currentValue(pack->jbdSocPct); // Read the paired BMS sample.
      if (!isfinite(ah)||ah<=0||!isfinite(level)||level<0||level>100) return false; // No fallback to a configured percentage or capacity.
      capacity=min(capacity,ah); highest=max(highest,level); // Bound the net allowance without assuming equal current sharing.
    } // End installed battery checks.
    coldC=cold; hotC=hot; soc=highest; // Expose the inputs used for the decision.
    capacityAh=capacity; controllingC=cold; const auto &profile=limit.cells(); // Start with the coldest of the designated cell probes.
    float rate=profile.rate(cold,highest); // Evaluate all actual readings for non-monotonic custom tables.
    if (profile.rate(hot,highest)<rate) { controllingC=hot; rate=profile.rate(hot,highest); } // Report the hot end when it is limiting.
    for (const auto &device:modularDevices) { // An intermediate pack can be the limiting one too.
      if (!device.used || !device.enabled || device.family!=ModularDeviceFamily::JBD_BATTERY) continue; // Match the identity and freshness checks above.
      const auto *pack=jbdReadingFor(device.id); if (!pack) return false; // Never guess a missing pack's temperature.
      for (unsigned i=1;i<=2;++i) { // Cell probes 2 and 3 only. The board remains a separate heater stop.
        const float c=pack->temperaturesC[i],candidate=profile.rate(c,highest); // Compare at the strictest bank charge level.
        if (candidate<rate) { rate=candidate; controllingC=c; } // Keep the actual restricting probe.
      } // End pack lookup.
    } // End bank scan.
    limitA=min(limit.ceilingA,capacity*rate); // A grant applies to the whole bank across all enabled sources.
    selectRange(limit,limit.lineChargerA); // Report the condition needed by the fixed-output AC charger.
    return true; // A zero current decision is a valid reading.
  } // End live input selection.
}; // End EVE profile.
static CellCurrentWindow chargeWindow; // Last control decision for status, never a substitute for live safety checks.
static bool requestedBeforeLimits=false; // Keep demand visible after a protective stop clears the output request.
static bool chargeWarming=false; // Distinguish cold cells from an actual opportunity to charge.
static uint32_t chargeBudgetSampleMs=0,chargeStageChangedMs=0; // Pace source additions by measurement time, not by HTTP requests.
static uint8_t chargeOutputs=0; // Granted switch-only outputs, rebuilt from the enabled device registry.
static float reservedChargeA=0,solarOutputA=0; // Sum switched output and positive measured solar independently of net bank current.
static bool solarOutputKnown=false; // Only a full set of measurements can supply the fleet total.
static float chargeRetryCapA=NAN; // After a real trip retry a smaller combination, never every previous source at once.

bool chargePreheatRequested() { // Recheck current data whenever the JBD worker is about to renew the timed request.
  return controllerConfig.chargeCurrentLimit.adaptive() && chargeWarming && chargeBudgetSampleMs && millis()-chargeBudgetSampleMs<=BATTERY_STALE_MS && !batteryChargeVoltageBlocked() && !jbdOvervoltageHolding(); // The normal heater still owns Off, freshness, protection and thermal stops.
} // No heater commands originate in the charger scheduler.

bool adaptiveChargerAllowed(uint8_t channel) { // Enforce a granted local budget at the actual point of use.
  const auto &limit=controllerConfig.chargeCurrentLimit; // Use the saved enforcement scope in fixed mode too.
  if (!limit.adaptive()) return !(limit.configured&&limit.overrideManual&&chargeLimitHolding); // Include manual outputs only when selected on a fixed profile.
  return channel>=1 && channel<=8 && (chargeOutputs&(1U<<(channel-1))) && !chargeLimitHolding && chargeBudgetSampleMs && millis()-chargeBudgetSampleMs<=BATTERY_STALE_MS; // Never start from an expired grant.
} // End local grant lookup.

String chargeCurrentLimitJson() {
  const bool fresh=chargeLimitFeedbackFresh && (!controllerConfig.chargeCurrentLimit.adaptive() || (chargeBudgetSampleMs && millis()-chargeBudgetSampleMs<=BATTERY_STALE_MS)); // Never display the old limit after a profile change or stale sample.
  return String("{\"configured\":") + (controllerConfig.chargeCurrentLimit.configured ? "true" : "false") +
      ",\"holding\":" + (chargeLimitHolding ? "true" : "false") +
      ",\"feedback_fresh\":" + (fresh ? "true" : "false") +
      ",\"adaptive\":" + (controllerConfig.chargeCurrentLimit.adaptive()?"true":"false") + // Identify the active strategy independently of the fixed ceiling.
      ",\"effective_a\":" + (controllerConfig.chargeCurrentLimit.adaptive()?(fresh&&isfinite(chargeWindow.limitA)?String(chargeWindow.limitA,2):String("null")):(controllerConfig.chargeCurrentLimit.configured?String(controllerConfig.chargeCurrentLimit.ceilingA,2):String("null"))) + // The operating allowance can be zero or unavailable.
      ",\"cell_min_c\":" + (isfinite(chargeWindow.coldC)?String(chargeWindow.coldC,1):String("null")) + // Show the limiting cold probe.
      ",\"cell_max_c\":" + (isfinite(chargeWindow.hotC)?String(chargeWindow.hotC,1):String("null")) + // Expose the high-temperature side too.
      ",\"preheat_requested\":" + (chargePreheatRequested()?"true":"false") + // Actual heater feedback stays under the JBD reading.
      ",\"solar_output\":" + (fresh&&controllerConfig.chargeCurrentLimit.adaptive()?solarOutputJson():String("[]")) + // Keep individual contributions when a peer stops reporting.
      ",\"solar_complete\":" + (fresh&&solarOutputKnown?"true":"false") + // Distinguish partial coverage from a known fleet total.
      ",\"solar_a\":" + (fresh&&solarOutputKnown?String(solarOutputA,2):String("null")) + // Report all solar current apart from switched output.
      ",\"reserved_a\":" + String(max(0.0f,reservedChargeA-solarOutputA),1) + // Switched chargers need their full configured allowance.
      ",\"stops_confirmed\":" + (chargeLimitStopsConfirmed ? "true" : "false") +
      ",\"manual_excluded\":" + (chargeLimitManualExcluded ? "true" : "false") +
      ",\"reason\":\"" + chargeLimitReason + "\"}";
}

static const char *chargeDemandReason="Waiting for battery data"; // Store the mode decision separately from higher priority protections.
static bool selectingChargeDemand=false; // Do not log intermediate reasons during a single pass.
static void describeSolarPolicy(const char *reason) {
  if (selectingChargeDemand) { chargeDemandReason=reason; return; } // Defer the message until current and voltage decisions are known.
  if (strcmp(solarPolicyReason, reason)) logEvent("info", "solar_policy", reason);
  solarPolicyReason = reason;
}

static void describeWaterHeating(const char *reason) {
  if (strcmp(waterHeatingReason, reason)) logEvent("info", "water_heating", reason);
  waterHeatingReason = reason;
}

static bool solarModeRequestsCharging(float soc) {
  const bool lithium = !strcmp(controllerConfig.batteryChemistry,"lifepo4"); // Only this profile owns the lithium storage band and cell balancing.
  static bool previousLithium = false; // A chemistry change must clear the old storage hysteresis.
  if (!solarPolicyInitialized || solarPolicyMode != controllerConfig.operatingMode || lithium != previousLithium) { // Re-evaluate from fresh measurements.
    previousLithium = lithium; // Bind retained demand to this profile.
    solarPolicyInitialized = true; solarPolicyMode = controllerConfig.operatingMode;
    storageChargeRequested = false; // A new mode starts inside its band without requesting an unnecessary charge.
    logEvent("info", "solar_policy", String("Operating policy selected: ") + operatingModeText(solarPolicyMode));
  }
  solarBalanceOverride = false; // Recompute an override on each control pass.
  if (!isfinite(soc) || soc<0.0f || soc>100.0f) { describeSolarPolicy("Waiting for the selected battery monitor"); return false; } // A stale or absent monitor cannot request charging.
  if (!lithium && solarPolicyMode==OperatingMode::STORAGE) { // The lithium storage window is not a lead-acid or custom charge profile.
    describeSolarPolicy("Storage charging paused for this battery profile"); // Never infer float or maintenance voltages from chemistry alone.
    return false; // Automatic maintenance needs an explicitly configured charging strategy.
  } // End non-lithium storage behavior.
  if (solarPolicyMode == OperatingMode::STORAGE) {
    if (!isfinite(controllerConfig.storageSocLowPct) || !isfinite(controllerConfig.storageSocHighPct) ||
        controllerConfig.storageSocLowPct < 0 || controllerConfig.storageSocHighPct > 100 ||
        controllerConfig.storageSocLowPct >= controllerConfig.storageSocHighPct) {
      describeSolarPolicy("Storage charging paused: SOC band is invalid"); return false;
    }
    if (soc <= controllerConfig.storageSocLowPct) storageChargeRequested = true;
    else if (soc >= controllerConfig.storageSocHighPct) storageChargeRequested = false;
  }
  if (lithium && batteryState.balanceChargeRequired) { // Only fresh lithium cells can request an override.
    if (!batteryState.cellsFresh() || !isfinite(batteryState.cellDeltaV())) {
      describeSolarPolicy("Balance-charge request paused: fresh cell measurements are required"); return false;
    }
    solarBalanceOverride = true;
    describeSolarPolicy("Measured cell imbalance requests full charging; normal SOC policy resumes when the balance request clears");
    return true; // Existing BMS protection and commissioned charger profiles remain authoritative.
  }
  if (solarPolicyMode == OperatingMode::STORAGE) {
    if (bankCycle.due && soc<100.0f) {describeSolarPolicy("Scheduled storage charge");return true;} // Respect every normal current, voltage, temperature and SOC stop.
    describeSolarPolicy(storageChargeRequested ? "Storage charging to its upper SOC threshold" : "Storage waiting for its lower SOC threshold");
    return storageChargeRequested;
  }
  const bool charging = soc < 100.0f;
  describeSolarPolicy(charging ? "Active charging to 100%" : "Active 100% target satisfied");
  return charging;
}

struct ActiveSolarLoad { // Determine support from measured branches, independent of current into or out of the bank.
  float watts=NAN,solarW=NAN; // Unknown is distinct from a measured zero.
  bool priority=false,covered=false,complete=false; // Keep normal charging separate from automatic load support.
  void update(bool ordinaryActive) { // Refresh the inputs before allocating chargers.
    *this=ActiveSolarLoad{}; // Never carry a previous source or meter reading across a change.
    if (!ordinaryActive) return; // Storage, balancing and generator recovery keep their priorities.
    priority=true; // Harvesting available sunlight needs no minimum discharge.
    const float dc=dcLoadMeterState.powerW(); // The camper branch excludes the heater inside the battery.
    float inverter=controllerConfig.inverterShuntEnabled?inverterLoadMeterState.powerW():NAN; // Use measured inverter input when available.
    if (observedAtsSupply()==AcTransferPosition::INVERTER) { // Never treat appliances on Line Power as inverter demand.
      const auto *meter=freshConfiguredPzemAcMeter(); // Respect the assigned meter, identity, alarm and connection state.
      if (meter && meter->activePowerW.fresh(CONTROLLER_STALE_MS) && isfinite(meter->activePowerW.value) && meter->activePowerW.value>=0) { // Reject invalid output readings.
        inverter=isfinite(inverter)?max(inverter,meter->activePowerW.value):meter->activePowerW.value; // Count this path just once.
      } // Missing AC data cannot erase measured inverter input.
    } // Only confirmed inverter supply contributes AC watts.
    if (isfinite(dc)||isfinite(inverter)) watts=(isfinite(dc)?dc:0.0f)+(isfinite(inverter)?inverter:0.0f); // Retain each measured branch even when the other meter is absent.
    complete=freshSolarTotal(solarW); // A measured subset can cover the load while the fleet total remains unknown.
    covered=watts>0 && isfinite(solarW) && solarW>=watts; // With no measured load, keep the existing battery charge target.
  } // Finish the comparison without changing battery limits.
  bool supplement(bool demand) const { return demand && !covered; } // Request automatic support when solar falls short.
}; // This decision owns no persistent settings.
static ActiveSolarLoad activeSolarLoad; // Use the same evidence for allocation, relay commands and reporting.

String solarPolicyJson() { // Publish the independent load and solar measurements.
  return String("{\"charge_requested\":") + (solarPolicyChargeRequested ? "true" : "false") +
      ",\"balance_override\":" + (solarBalanceOverride ? "true" : "false") +
      ",\"active_load_w\":" + (isfinite(activeSolarLoad.watts)?String(activeSolarLoad.watts,2):String("null")) + // Exclude internal heating.
      ",\"active_solar_w\":" + (activeSolarLoad.complete?String(activeSolarLoad.solarW,2):String("null")) + // Keep the fleet total unknown while a source is missing.
      ",\"reporting_solar_w\":" + (isfinite(activeSolarLoad.solarW)?String(activeSolarLoad.solarW,2):String("null")) + // Report the subtotal used to assess the measured load.
      ",\"solar_covers_load\":" + (activeSolarLoad.covered?"true":"false") + // Explain when solar supplies the measured demand.
      ",\"reason\":\"" + solarPolicyReason + "\",\"water_heating_reason\":\"" + waterHeatingReason + "\"}";
}

struct SolarControllerCommand { // One slot for each installed solar charger.
  bool candidate=false,daylight=false,running=false,accounted=false; float outputA=NAN; // Each solar charger reports its own delivered current.
  float retryA=0; // A measured overload must not be forgotten just because all chargers stopped.
  bool budgeted=false,selected=false; // Keep an existing grant only while this pass still has room for it. // Keep each configured charger’s command state and event history together.
  String id; bool known=false,on=false; uint32_t attemptedMs=0; // Track readback and retries independently of availability.
  struct WarningHistory { // Keep only the current unconfirmed automatic result for this device.
    char reason[104]={}; // Compare complete short readbacks exactly; long reasons are always reported.
    uint32_t reportedMs=0,repeats=0; // Count identical attempts since the previous warning reached Events.
    bool active=false,requestedOn=false; // Match the failed command direction as well as its returned reason.
  } warning; // Store this bounded state alongside the charger record in the existing inventory.
};
static std::vector<SolarControllerCommand> solarControllerCommands;

struct PreparedSolarCommands { std::vector<SolarControllerCommand> commands; bool captured = false; }; // Own a detached, fully populated charger policy inventory.
static bool solarCommandOwner(const ModularDeviceRecord &record) { return record.used && record.enabled && (record.family == ModularDeviceFamily::MORNINGSTAR || record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR); } // Match the configured charger inventory without inventing equipment.
PreparedSolarCommands *prepareSolarCommands(const ModularDeviceRecord *records, size_t count) { // Allocate every command record while the live policy remains untouched.
  if (!records && count) return nullptr; // Refuse an inconsistent device list.
  void *memory = heap_caps_malloc(sizeof(PreparedSolarCommands), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!memory) return nullptr; // Keep the detached owner outside internal network RAM.
  PreparedSolarCommands *prepared = new (memory) PreparedSolarCommands(); size_t chargers = 0; // Construct the isolated inventory and count only enabled chargers.
  for (size_t i = 0; i < count; ++i) if (solarCommandOwner(records[i])) ++chargers; // Bound the number of command slots before reserving memory.
#if defined(CONFIG_SPIRAM_USE_MALLOC) && defined(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) // Require the commissioned allocation behavior before relying on PSRAM.
  if (chargers) { // An empty charger inventory needs no vector allocation.
    const size_t minimum = static_cast<size_t>(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) / sizeof(SolarControllerCommand) + 1U; const size_t capacity = chargers > minimum ? chargers : minimum; // Request enough capacity for the allocator to prefer external RAM.
    if (capacity > prepared->commands.max_size() || capacity > SIZE_MAX / sizeof(SolarControllerCommand) || heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < capacity * sizeof(SolarControllerCommand)) { destroySolarCommands(prepared); return nullptr; } // Reject overflow or insufficient external memory before touching live state.
    try { prepared->commands.reserve(capacity); } catch (const std::bad_alloc &) { destroySolarCommands(prepared); return nullptr; } // Treat allocation failure as an unsuccessful settings preparation.
    if (!prepared->commands.data() || !esp_ptr_external_ram(prepared->commands.data())) { destroySolarCommands(prepared); return nullptr; } // Preserve the internal network-memory reserve.
  }
  for (size_t i = 0; i < count; ++i) { // Populate exact configured identities while allocations remain allowed.
    if (!solarCommandOwner(records[i])) continue; // Nonchargers and disabled records own no policy-command slot.
    prepared->commands.emplace_back(); SolarControllerCommand &slot = prepared->commands.back(); const size_t length = strlen(records[i].id); // Create an initially unconfirmed command slot.
    if (!slot.id.reserve(length) || (slot.id = records[i].id, slot.id.length() != length) || strcmp(slot.id.c_str(), records[i].id)) { destroySolarCommands(prepared); return nullptr; } // Reject an incomplete identity rather than allocating during the live swap.
  }
  return prepared; // Return a complete, detached candidate.
#else // A different allocator policy must be explicitly established before use.
  destroySolarCommands(prepared); return nullptr; // Leave live commands unchanged when PSRAM behavior is unknown.
#endif
}
void captureSolarCommands(PreparedSolarCommands *prepared, const ModularDeviceRecord *records, size_t count) { // Copy current confirmation under the shared control-state boundary.
  if (!prepared || prepared->captured || (!records && count)) return; // Never capture an invalid or already captured transaction.
  for (size_t i = 0; i < count; ++i) { // Compare each proposed charger with the current physical device.
    const ModularDeviceRecord &next = records[i]; if (!solarCommandOwner(next)) continue; // Disabled and noncharger records have no command state.
    const ModularDeviceRecord *old = findModularDevice(next.id); if (!old || !old->enabled || !sameModularTransportIdentity(*old, next) || strcmp(old->role, next.role)) continue; // Do not transfer confirmation or dwell times to a replacement.
    for (SolarControllerCommand &destination : prepared->commands) if (destination.id == next.id) { for (const SolarControllerCommand &source : solarControllerCommands) if (source.id == next.id) { destination.known = source.known; destination.on = source.on; destination.attemptedMs = source.attemptedMs; destination.warning = source.warning; break; } break; } // Copy only bounded scalar evidence for the unchanged charger.
  }
  prepared->captured = true; // Mark this candidate ready for its allocation-free exchange.
}
void swapSolarCommands(PreparedSolarCommands *prepared) { if (prepared && prepared->captured) solarControllerCommands.swap(prepared->commands); } // Exchange the complete command inventory under the state mutex.
void destroySolarCommands(PreparedSolarCommands *prepared) { if (!prepared) return; prepared->~PreparedSolarCommands(); mbedtls_platform_zeroize(prepared, sizeof(PreparedSolarCommands)); heap_caps_free(prepared); } // Release the detached or retired policy inventory.

static bool measuredSolarControl(const ControllerState &controller, bool &enabled) {
  if (controller.kind == ChargerKind::TRISTAR60) return additionalTriStarChargingEnabled(controller.id, enabled);
  if (controller.kind == ChargerKind::SMARTSOLAR30) return smartSolarChargingEnabledFor(controller.id, enabled);
  if (controller.kind == ChargerKind::PROSTAR40) return proStarChargeEnabled(controller.id, enabled);
  if (controller.kind == ChargerKind::SUNSAVER_MPPT) return sunSaverMpptChargeEnabled(controller.id, enabled);
  return false;
}

static void logSolarCommandResult(SolarControllerCommand &command,bool enabled,bool confirmed,const String &readback) { // Summarize only repeated automatic failures; manual command records use their own path.
  auto &warning=command.warning; // Keep separate history for each configured device.
  const uint32_t now=millis(); // Use unsigned elapsed time so the reminder survives the millisecond wrap.
  const bool same=!confirmed && warning.active && warning.requestedOn==enabled && !strcmp(warning.reason,readback.c_str()); // A different reason or direction must be visible immediately.
  if (same) { // The physical command and independent readback have already run.
    ++warning.repeats; // Count this real attempt even when its duplicate warning is suppressed.
    if (now-warning.reportedMs<600000UL) return; // Publish an ongoing warning at most once per ten minutes.
  } // The first, changed, recovered or due result is ready for Events.
  String message=String(enabled?"Charging requested: ":"Charging stop requested: ")+readback; // Preserve the actual current readback in the event.
  if (warning.repeats) { // Reveal the attempts represented by a reminder or the transition away from a failure.
    message+=same?" (matching retries: ":" (prior matching retries: "; // Keep the previous failure distinct from a new result.
    message+=String(warning.repeats); message+=')';
  } // A single first attempt needs no extra detail.
  logEvent(confirmed?"info":"warning",command.id.c_str(),message); // Preserve normal severity and exact registered identity.
  warning.active=!confirmed && readback.length()<sizeof(warning.reason); // Never merge different long messages sharing a prefix.
  if (warning.active) memcpy(warning.reason,readback.c_str(),readback.length()+1); // Save the entire reason and its terminator.
  warning.requestedOn=enabled; warning.reportedMs=now; warning.repeats=0; // Start the next reporting interval only when a result was emitted.
}

static void finishSolarAutomaticCommand(const char *id,bool enabled,bool confirmed,const String &readback) { // Receive the final asynchronous transport result under control-state ownership.
  for (auto &slot:solarControllerCommands) if (slot.id==id) { // Use only the matching configured charger’s state.
    if (slot.on==enabled) slot.known=confirmed; // An older direction cannot confirm the current request.
    logSolarCommandResult(slot,enabled,confirmed,readback); return; // Record the physical result even when the desired direction has since changed.
  } // The worker validates the live registry before it publishes a result.
}

// Build one bounded plan per control pass. Only a confirmed stop frees a reservation for a different charger.
struct ChargeAllocation { // Select eligible chargers first, then grant starts against fresh physical evidence.
  float available=0,committed=0,measured=0; // Selected output and already active or uncertain output have independent budgets.
  uint8_t localSelected=0; // Record the physical output number only after matching an active device.
  bool sourcePresent=false,mayAdd=false,limited=false; // A real input can request heat while charging remains inhibited.
  template<class Source> static float delivered(const Source &c,float bankV){ // Read the same charging side as the bank, never the PV input current.
    if(!c.chargePowerW.fresh(CONTROLLER_STALE_MS)||!isfinite(c.chargePowerW.value)||!(bankV>0)||!isfinite(bankV))return NAN; // Unknown is not spare room.
    const float wattsA=max(0.0f,c.chargePowerW.value)/bankV; // Some supported devices publish watts without a current register.
    return c.chargeCurrentA.fresh(CONTROLLER_STALE_MS)&&isfinite(c.chargeCurrentA.value)?max(wattsA,c.chargeCurrentA.value):wattsA; // Respect the larger measured contribution when readings differ.
  } // End delivered current.
  static bool powered(const ModularDeviceRecord &device,uint8_t input) { // Use the same supply checks for planning and operation.
    if (!strcmp(device.type,"AC Charger")) return acChargerSourcePermitted(); // Line Power only, never inverter power.
    return input && input<=8 && localIoState.inputDebouncedKnown[input-1] && localIoState.inputDebouncedHigh[input-1]!=localDeviceInputActiveLow(device); // A live vehicle supply is required.
  } // End supply checks.
  static bool local(const ModularDeviceRecord &device,uint8_t &input,uint8_t &output,float &amps) { // Resolve each physical charger through its own saved record.
    if (!device.used||!device.enabled||device.family!=ModularDeviceFamily::LOCAL_IO) return false; // Ignore nonlocal equipment and disabled records.
    if (!strcmp(device.type,"AC Charger")) amps=controllerConfig.chargeCurrentLimit.lineChargerA; // Reserve the full configured Line Power rating for every unit.
    else if (!strcmp(device.type,"Renogy")) amps=controllerConfig.chargeCurrentLimit.vehicleChargerA; // Reserve the vehicle rating independently of the AC input.
    else return false; // Loads and the transfer pair are never charger channels.
    return localDeviceChannels(device,input,output) && output && output<=8; // A missing assignment cannot start.
  } // End local source discovery.
  static bool outputOff(uint8_t channel,bool high) { // A requested stop alone does not free capacity.
    return localIoState.outputLatchKnown && localIoState.outputPinsKnown && localIoState.relaySampleMs && millis()-localIoState.relaySampleMs<=350UL && localIoState.outputLatchHigh[channel-1]!=high && localIoState.outputPinHigh[channel-1]!=high; // Follow the existing local relay feedback deadline.
  } // End output evidence.
  bool reserve(float amps) { // No proportional control is assumed for a switched source.
    if (!(amps>0) || amps>available) { limited=true; return false; } // Unknown or oversized equipment must wait.
    available-=amps; return true; // Only selected devices consume the target allowance.
  } // End target reservation.
  bool reserveSolar(const SolarControllerCommand &slot){ // A stopped solar charger may start with a measured zero and positive room.
    const float need=max(slot.outputA,slot.retryA); // Keep the previous measured step only for recovery from a real overload.
    if(!isfinite(slot.outputA)||!(available>0)||need>available){limited=true;return false;} // Never grant a start from missing or over-budget telemetry.
    available-=need;return true; // Never subtract the controller model rating.
  } // End observed solar allocation.
  bool add(float amps,bool accounted=false,bool solar=false) { // Recheck actual headroom and allow one new source for each settled sample.
    if(!mayAdd||!isfinite(amps)||amps<0||(!solar&&!(amps>0)))return false; // Only solar can start at a freshly measured zero.
    const float used=max(measured,committed-(accounted?amps:0.0f)); // Count already flowing current only once.
    if(used>=chargeWindow.limitA||used+amps>chargeWindow.limitA)return false; // Require positive headroom even for a dark controller.
    mayAdd=false; chargeStageChangedMs=millis(); return true; // Wait for a later bank sample before the next addition.
  } // End staged start.
  void selectLocal(bool demand,bool line,bool manual=false) { // Reserve manual outputs before ordinary scheduling without granting extra current.
    for (const auto &device:modularDevices) { // Installation order breaks ties within each type.
      uint8_t input=0,output=0;float amps=0; // Decode the rating and channels together.
      if (!local(device,input,output,amps)||line!=(!strcmp(device.type,"AC Charger"))) continue; // Each eligible device is considered once.
      if((relayOverrides.mode(output)>0)!=manual)continue; // Consider a held On once, even if automatic charging is also requested.
      const auto mode=boardOutputMode(output); // Manual On and Off already describe logical relay state for either wiring polarity.
      const int8_t demandMode=relayOverrides.effective(output,device.controlMode); // A temporary charger request participates in the same shared current budget.
      const bool requested=mode ? mode>0 : demandMode>0||(demandMode==0&&demand); // Reserve current for an On selection without converting the pin level twice.
      if (!requested) continue; // Respect manual Off before looking at power.
      if (line && linePowerControl.tripped && amps>0) sourcePresent=true; // Keep heat demand visible during a deliberate Line Power shutdown.
      const bool supplied=powered(device,input); // Actual source feedback alone establishes whether energy is available.
      const bool known=input && input<=8 && localIoState.inputDebouncedKnown[input-1]; // Never treat an unknown vehicle input as a confirmed inactive source.
      if(line?!supplied:!relayOverrides.vehicleEnable(output,known,supplied))continue; // A manual vehicle enable is independent of the normal truck start signal.
      if (supplied && amps>0) sourcePresent=true; // Moving an enable terminal cannot demand battery heat or fabricate power.
      if (line && !acChargerCapacityPermitted()) continue; // Leave DC budget available to other chargers during appliance use.
      if (reserve(amps)) localSelected|=uint8_t(1U<<(output-1)); // Hold a whole-source reservation.
    } // End local selection.
  } // End one priority pass.
  void plan(const BatteryBankReading &bank,bool demand,bool permit) { // Select sources without changing their saved modes.
    const uint32_t now=millis(); // All comparisons in this decision use the same wrap-safe clock.
    available=permit?chargeWindow.limitA:0; // A heater request is allowed before a charger start is permitted.
    if (isfinite(chargeRetryCapA)) available=min(available,chargeRetryCapA); // A measured overload requires a smaller restart.
    float granted=0; // Restore fewer actual sources after an overload, even if others were still queued.
    const uint32_t separation=controllerConfig.chargeCurrentLimit.stageMs; // Use a measured sample after the configured settling interval.
    mayAdd=permit && (!chargeStageChangedMs || (now-chargeStageChangedMs>=separation && uint32_t(bank.ampsMs-chargeStageChangedMs)<0x80000000UL && uint32_t(bank.ampsMs-chargeStageChangedMs)>=separation)); // Require a fresh sample after the preceding stage.
    selectLocal(demand,true,true); // A temporary Line Power command still needs all source checks and the full AC allowance.
    selectLocal(demand,false,true); // Budget the full vehicle output even for an unloaded relay.
    solarOutputA=0;solarOutputKnown=true; // Rebuild production from the enabled solar devices on this pass.
    const bool support=activeSolarLoad.supplement(demand); // Reserve automatic local output only for the same demand used at dispatch.
    const bool lineSupport=activeSolarLoad.priority && support && activeSolarLoad.watts>0 && isfinite(activeSolarLoad.solarW); // A measured Active shortfall can require the full switched charger before weak solar.
    if(lineSupport)selectLocal(true,true); // Reserve only a supplied, eligible Line Power charger after all explicit requests. This does not grant pickup.
    bool firstSolar=false; // Solar still has first use of all remaining current.
    for (auto &slot:solarControllerCommands) { // Reuse the registry's per-device command memory without heap work on the control path.
      slot.selected=false; slot.candidate=false; slot.daylight=false; slot.outputA=NAN; // Never reuse a selection across a stale sample.
      const auto *device=findModularDevice(slot.id.c_str()); const auto *c=findController(slot.id.c_str()); // Match this exact charger.
      if (!device||!device->enabled||!c||!c->enabled) {slot.budgeted=false;continue;} // Removed equipment has no permission.
      if(!isfinite(chargeRetryCapA))slot.retryA=0; // Leave measured retry restrictions behind when recovery clears.
      const bool current=c->lastSeenMs && now-c->lastSeenMs<=CONTROLLER_STALE_MS; // Reject old output and array readings.
      bool on=false; const bool known=current&&measuredSolarControl(*c,on); // Read cached device evidence only.
      slot.outputA=current?delivered(*c,bank.volts):NAN; // Never reuse the last output from a missing controller.
      slot.accounted=isfinite(slot.outputA); // Re-evaluate each source on every pass, including after reconnection.
      if(!slot.accounted){ // Loss of one reading withdraws that source's grant only.
        solarOutputKnown=false;slot.budgeted=false;slot.running=false; // Leave output unknown and preserve independent stop verification.
        continue; // All other starts still require live bank current, known commitments and stage separation.
      } // Returning devices participate under the same limits.
      if(slot.budgeted && chargeStageChangedMs && uint32_t(c->chargePowerW.sampleMs-chargeStageChangedMs)>=0x80000000UL)mayAdd=false; // Wait for a settled measurement only from participating sources.
      committed+=slot.outputA;solarOutputA+=slot.outputA; // Count measured current even if the control link is unavailable.
      slot.running=known&&on; // Reuse a verified existing source without issuing a new start.
      slot.candidate=demand && device->controlMode>=0 && current && isfinite(slot.outputA) && !c->safetyInhibited && !c->faultBits && (c->controlOnline||c->kind==ChargerKind::SMARTSOLAR30); // Existing hard inhibits are still applied at dispatch.
      const bool delivering=c->chargePowerW.fresh(CONTROLLER_STALE_MS) && c->chargePowerW.value>0; // Recognize real production even after the panel voltage has settled.
      const float margin=c->kind==ChargerKind::SMARTSOLAR30 && activeSolarLoad.priority ? 5.0f : 0.0f; // SmartSolar needs five volts above the battery to start.
      const bool sun=c->pvVoltageV.fresh(CONTROLLER_STALE_MS) && isfinite(c->pvVoltageV.value) && c->pvVoltageV.value>bank.volts && c->pvVoltageV.value>=bank.volts+margin; // Avoid reserving scarce capacity for a panel at battery voltage.
      slot.daylight=slot.candidate && (sun || (activeSolarLoad.priority && delivering)); // Keep working solar ahead of idle sources.
      if (slot.daylight) sourcePresent=true; // Do not spend battery energy preheating a dark array.
      if (slot.daylight && (activeSolarLoad.priority || !firstSolar) && reserveSolar(slot)) {slot.selected=true;firstSolar=true;} // Active gives usable solar first choice within the permitted current.
    } // End collection of solar evidence.
    if(!lineSupport)selectLocal(support,true); // Preserve the existing order without a measured Active deficit. Never reserve twice.
    if (!activeSolarLoad.priority) for (auto &slot:solarControllerCommands) if (!slot.selected&&slot.daylight) slot.selected=reserveSolar(slot); // Retain the existing Storage and recovery order.
    selectLocal(support,false); // Permit Renogy only with its own valid vehicle supply.
    for (auto &slot:solarControllerCommands) if (slot.candidate&&!slot.daylight) slot.selected=reserveSolar(slot); // Dark arrays may wait in standby only if they fit.
    uint8_t next=0; // Derive all grants afresh before dispatch.
    for (const auto &device:modularDevices) { // Treat every existing local permit as potentially delivering full output until stopped.
      uint8_t input=0,output=0;float amps=0; if (!local(device,input,output,amps)) continue; // Only assigned chargers participate.
      const uint8_t bit=uint8_t(1U<<(output-1)); const bool off=outputOff(output,localDeviceOutputActiveHigh(device)); // Check driver feedback even for a manual relay.
      if (!off||(chargeOutputs&bit)) committed+=amps>0?amps:chargeWindow.limitA; // An unrated running device prevents further starts.
      if ((localSelected&bit)&&(chargeOutputs&bit)) next|=bit; // Already permitted output keeps its allocation.
    } // End committed output accounting.
    measured=max(0.0f,bank.amps); // An independent positive net measurement can only reduce available starting room.
    for (auto &slot:solarControllerCommands) { // Keep already selected sources operating, including a pending start.
      slot.budgeted=slot.selected && (slot.budgeted||slot.running); // Revoke lower-priority sources before enabling replacements.
      if(slot.budgeted && slot.outputA>0)sourcePresent=true; // Current for this source is included once in the solar total.
    }
    auto grantSolar=[&](bool daylight){ // Prefer available solar over the first utility start and leave idle arrays until last.
      for(auto &slot:solarControllerCommands) { // Respect registry order within each group.
        if(!slot.selected||slot.budgeted||slot.daylight!=daylight||!add(max(slot.outputA,slot.retryA),slot.accounted && slot.retryA<=slot.outputA,true))continue; // A source already reserved for unknown readback counts once.
        slot.budgeted=true;return; // Advance at most one start per fresh settling interval.
      }
    };
    const bool startLineFirst=lineSupport && localSelected; // Do not queue a needed Line Power start behind three quiet panels.
    if(!startLineFirst)grantSolar(true); // Preserve solar priority in other operating states.
    for(bool line:{true,false})for(const auto &device:modularDevices){ // Prefer verified Line Power, then the vehicle input.
      uint8_t input=0,output=0;float amps=0; // Use saved wiring for each local charger.
      if(!local(device,input,output,amps)||line!=(!strcmp(device.type,"AC Charger")))continue; // Do not count the same device in both passes.
      const uint8_t bit=uint8_t(1U<<(output-1)); // Match each grant to the assigned relay.
      if((localSelected&bit)&&!(next&bit)&&add(amps,!outputOff(output,localDeviceOutputActiveHigh(device))))next|=bit; // Include raw relay uncertainty exactly once.
      if(next&bit)granted+=amps; // Track actual grants for overload recovery.
    }
    if(startLineFirst)grantSolar(true); // Keep every compatible array eligible on the next settled reading.
    grantSolar(false); // Standby controllers must not delay a charger with usable input.
    chargeOutputs=next;reservedChargeA=granted+(permit?solarOutputA:0.0f); // Actual solar plus full switched commitments, with no double counting.
  } // End scheduler.
}; // End shared charge allocation.

bool solarManualStartAllowed() { // Preserve the full policy decision and current safety conditions when returning a source to service.
  return !controllerConfig.chargeCurrentLimit.adaptive() && directSolarPermitted && !chargeLimitHolding && !batteryChargeVoltageBlocked() && !batteryChargeProtectionLatched() && BatteryBankReading::read().canCharge(); // Apply the identical monitor and pack protections on manual starts.
}

static bool commandConfiguredSolar(bool enabled,bool urgent,bool ordinaryPolicy=false) { // Protective stops continue to require independent hardware confirmation.
  directSolarPermitted = enabled; // Retain the complete policy decision before applying each device inhibit.
  bool allKnown=true;
  for (auto &controller : controllers) {
    const ModularDeviceRecord *record=findModularDevice(controller.id);
    if (!record || !record->enabled) continue;
    auto found=std::find_if(solarControllerCommands.begin(),solarControllerCommands.end(),[&](const SolarControllerCommand &item){return item.id==controller.id;});
    if (found==solarControllerCommands.end()) { solarControllerCommands.emplace_back(); found=solarControllerCommands.end()-1; found->id=controller.id; }
    auto &command=*found;
    const bool adaptive=controllerConfig.chargeCurrentLimit.adaptive(); // In adaptive mode the scheduler owns all starts, including a return to Auto.
    const bool desired=enabled && record->controlMode >= 0 && controller.enabled && !controller.safetyInhibited && (!adaptive || command.budgeted); // Never bypass a withheld source reservation.
    const bool stopNow=urgent || (adaptive && !desired); // A reduced allowance preempts an outstanding start.
    bool superseded=false; if (servicePendingMorningstar(controller.id,desired,superseded)) { command.known=false; allKnown=false; continue; } // Submit an already connected command only under the live full policy.
    if (superseded) { command.known=false; command.attemptedMs=0; } // Let a reversed policy take priority over the older request.
    if ((!controller.controlOnline && controller.kind!=ChargerKind::SMARTSOLAR30) || !controller.lastSeenMs || millis()-controller.lastSeenMs>CONTROLLER_STALE_MS) { command.known=false; allKnown=false; continue; }
    if (command.known) {
      bool measuredEnabled=false;
      const bool readbackKnown=measuredSolarControl(controller,measuredEnabled);
      if (!readbackKnown || measuredEnabled!=command.on) command.known=false;
    }
    if (command.known && command.on==desired) continue; // The most recent command still matches hardware.
    if (ordinaryPolicy && !desired && !controller.safetyInhibited && (!adaptive||!enabled) && proStarOutputStopped(controller.id)) { // Stop writing while a fresh measured stop agrees with policy.
      command.attemptedMs=0; // Reassert Off on the next pass if output returns, even inside the old failed-write delay.
      command.on=false; // Keep the requested state separate from the raw coil readback.
      continue; // A stale, faulted or charging sample leaves this path and restores normal enforcement.
    } // Battery protection continues to demand its own confirmation.
    if (!command.known && command.attemptedMs && millis()-command.attemptedMs<10000UL && !(stopNow && !desired && command.on)) { allKnown=false; continue; } // Pace unresolved attempts only. A confirmed reversal proceeds immediately.
    String readback; bool confirmed=false; // Keep queue acceptance separate from a verified mode change.
    auto dispatch=queueAutomaticSmartSolar(*record,desired,readback,confirmed); // The existing Bluetooth worker owns slow mode confirmation.
    if (dispatch==SolarCommandDispatch::Direct) dispatch=queueAutomaticMorningstar(*record,desired,readback,confirmed); // Send automatic TriStar and ProStar Ethernet writes to the shared worker.
    if (dispatch==SolarCommandDispatch::Busy) { allKnown=false; continue; } // No command was scheduled and no retry interval was consumed.
    command.attemptedMs=millis(); // Pace each real attempt from its admission.
    command.known=dispatch==SolarCommandDispatch::Direct ? setInstalledChargerChargeEnabled(controller.id,desired,readback) : confirmed; // Pending network work remains unknown.
    command.on=desired; // Associate the next response with the submitted direction.
    if (dispatch==SolarCommandDispatch::Pending) { allKnown=false; continue; } // Log its eventual physical result once.
    logSolarCommandResult(command,desired,command.known,readback); // Apply the same per-device event rules to direct and immediate results.
    allKnown=allKnown && command.known;
  }
  return allKnown;
}

static void observeAdditionalSolarControl(const char *id,bool enabled) {
  for (auto &command : solarControllerCommands) if (command.id==id && command.known && command.on!=enabled) command.known=false;
}

static void invalidateDirectControllerConfirmation(const char *id) {
  if (!id) return;
  for (auto &command : solarControllerCommands) if (command.id==id) command.known=false;
}

static void describeAutomation(const char *action, const String &reason) {
  strlcpy(solarAutomationState.action, action, sizeof(solarAutomationState.action));
  strlcpy(solarAutomationState.reason, reason.c_str(), sizeof(solarAutomationState.reason));
}

static void writeSurplusHeating(bool enabled, bool urgent) {
  if (boardOutputMode(controllerConfig.surplusHeatingChannel)) {
    bool high=false;
    solarAutomationState.surplusHeatingChannelKnown = readBoardOutput(controllerConfig.surplusHeatingChannel, high);
    solarAutomationState.surplusHeatingCommandOn = solarAutomationState.surplusHeatingChannelKnown && (high == controllerConfig.automationOutputsActiveHigh);
    return; // Explicit On/Off owns the water-heating relay; Auto restores the existing surplus policy.
  }
  if (!controllerConfig.surplusHeatingChannel) {
    solarAutomationState.surplusHeatingCommandOn = false;
    solarAutomationState.surplusHeatingChannelKnown = false;
    return; // No assigned water-heating output: no command or readback is claimed.
  }
  if (!urgent && solarAutomationState.surplusHeatingChannelKnown &&
      solarAutomationState.surplusHeatingCommandOn != enabled && surplusHeatingChangedMs &&
      millis() - surplusHeatingChangedMs < SURPLUS_HEATING_DWELL_MS) return;
  bool readbackHigh = false;
  const bool wrote = writeBoardOutput(controllerConfig.surplusHeatingChannel, enabled, controllerConfig.automationOutputsActiveHigh);
  const bool read = readBoardOutput(controllerConfig.surplusHeatingChannel, readbackHigh);
  const bool known = wrote && read && readbackHigh == (enabled == controllerConfig.automationOutputsActiveHigh);
  const bool changed = solarAutomationState.surplusHeatingCommandOn != enabled;
  solarAutomationState.surplusHeatingCommandOn = enabled;
  solarAutomationState.surplusHeatingChannelKnown = known;
  if (changed) {
    surplusHeatingChangedMs = millis(); solarAutomationState.lastTransitionMs = millis();
    logEvent(known ? "info" : "warning", "solar_auto", String("Surplus water-heating output ") +
             (enabled ? "on" : "off") + (known ? " (relay latch verified)" : " (relay latch unavailable)"));
  }
}

static void commandAllOff(bool urgent) {
  commandConfiguredSolar(false,urgent);
  writeSurplusHeating(false, urgent);
}

static bool freshSolarTotal(float &watts) { // Sum reporting branches without guessing at offline generation.
  watts=NAN; bool complete=true; // No reading differs from a fresh zero.
  const uint32_t now=millis(); // Compare all controller ages at one instant.
  for (const auto &controller : controllers) { // Preserve each configured identity and its normal polling schedule.
    const ModularDeviceRecord *record=findModularDevice(controller.id); // Resolve the current device selection.
    if (!controller.enabled || (record && !record->enabled)) continue; // Disabled records do not require a reading.
    if (!controller.lastSeenMs || now-controller.lastSeenMs>CONTROLLER_STALE_MS || controller.safetyInhibited || !controller.chargePowerW.fresh(CONTROLLER_STALE_MS) || !isfinite(controller.chargePowerW.value)) { // Drop unavailable production from load support.
      complete=false;continue; // A missing charger cannot erase the other measurements.
    } // Only reporting sources can establish available power.
    watts=(isfinite(watts)?watts:0.0f)+max(0.0f,controller.chargePowerW.value); // Retain measured zero as a valid result.
  } // Finish the subtotal even after the first missing controller.
  return complete && isfinite(watts); // Consumers requiring complete coverage still check it.
} // End measured solar aggregation.

void beginSolarAutomation() {
  for (SolarControllerCommand &command : solarControllerCommands) { command.known = false; command.on = false; command.attemptedMs = 0; } // Retain prepared identities while requiring fresh command evidence after startup.
  writeSurplusHeating(false, true);
  describeAutomation("Waiting for live chargers", "Fresh bank readings and charger responses are required");
}

bool lineChargerRatingPermitted() { // Compare the actual switch-only charger output with DC permission.
  const auto &limits=controllerConfig.chargeCurrentLimit; // The AC allowance cannot substitute for the battery rating.
  if (!(limits.lineChargerA>0)) return false; // Unknown output cannot be admitted against a cell limit.
  if (!limits.configured) return true; // Preserve ordinary voltage and protection controls when bank supervision is off.
  if (limits.adaptive()) return isfinite(chargeWindow.limitA) && limits.lineChargerA<=chargeWindow.limitA; // Source allocation accounts for every active charger.
  const auto bank=BatteryBankReading::read(); // A fixed ceiling still needs fresh current headroom.
  const uint8_t ch=controllerConfig.acChargerOutputChannel; // When running the current already includes the AC charger.
  const bool running=ch && ch<=8 && localIoState.outputRequestedHigh[ch-1]==controllerConfig.acChargerOutputActiveHigh; // No double counting.
  return isfinite(bank.amps) && limits.lineChargerA<=limits.ceilingA && max(0.0f,bank.amps)+(running?0:limits.lineChargerA)<=limits.ceilingA; // Enforce the full rating before startup.
} // End charger rating check.

void refreshChargePolicy(const ControllerConfiguration &before) { // Called at the existing settings publication boundary.
  const auto &old=before.chargeCurrentLimit; const auto &next=controllerConfig.chargeCurrentLimit; // Avoid disturbing an unchanged system.
  const bool inputChange=old.line.supplyA!=next.line.supplyA || old.line.fullDrawA!=next.line.fullDrawA || old.line.reserveA!=next.line.reserveA || old.line.restartMs!=next.line.restartMs || strcmp(old.lineMeterId,next.lineMeterId); // Reset timing only for relevant edits.
  if (inputChange) linePowerControl.invalidate(millis()); // Require a fresh measurement against the new budget.
  if (inputChange || memcmp(&old,&next,sizeof(old)) || before.batteryCapacityAh!=controllerConfig.batteryCapacityAh || strcmp(before.batteryChemistry,controllerConfig.batteryChemistry)) { // Do not wait for the next periodic poll after a profile change.
    chargeBudgetSampleMs=0; chargeWarming=false; // A previous temperature or heater grant cannot authorize a new policy.
    morningstarPolicyDue.store(true,std::memory_order_release); // Run the coordinator on the next control pass, outside the save handler.
  } // End policy change handling.
} // End policy refresh.

bool acChargerBatteryPermitted() { // Require fresh current, charge permission and every applicable limit before driving the SSR.
  return !chargeLimitHolding && !batteryChargeVoltageBlocked() && !batteryChargeProtectionLatched() && BatteryBankReading::read().canCharge(); // AC charging requires reliable bank data in addition to Line Power.
} // End AC charger battery permission.

static bool commandConfiguredLocalChargers(bool allowCharging, bool limitStop = false) { // Periodic operation uses saved demand only after the page releases the output.
  bool confirmed = true;
  for (const auto &record : modularDevices) {
    if (!record.enabled || record.family != ModularDeviceFamily::LOCAL_IO ||
        (strcmp(record.type, "Renogy") && strcmp(record.type, "AC Charger"))) continue;
    uint8_t input = 0, output = 0;
    if (!localDeviceChannels(record, input, output) || !output) {
      if (limitStop) confirmed = false;
      continue;
    }
    if (boardOutputMode(output)) { // Only the relay page can change a held output, including when its automatic allowance disappears.
      if (limitStop) { // Keep the battery stop report truthful for all other equipment.
        bool level = false; // Read the physical latch independently of the requested level.
        if (!readBoardOutput(output, level) || level == localDeviceOutputActiveHigh(record)) { // Unknown and energized outputs cannot confirm a stop.
          chargeLimitManualExcluded = true; // Report the outstanding Manual relay without changing its selection.
          confirmed = false; // Do not resume automatic charging on unconfirmed release.
        } // End the independent feedback check.
      } // Ordinary scheduling needs no extra bus transaction.
      continue; // Neither automatic starts nor automatic stops own this output.
    } // The remaining equipment checks apply to Auto.
    // B must supply the camper, not merely exist alongside an active inverter.
    const bool known=input && input<=8 && localIoState.inputDebouncedKnown[input-1]; // Check the configured truck signal independently from its relay.
    const bool powerPresent = !strcmp(record.type, "AC Charger") // A vehicle enable cannot borrow the Line Power policy.
        ? acChargerSourcePermitted() && acChargerCapacityPermitted() // Keep the Line Power and load-shedding interlocks in every mode.
        : relayOverrides.vehicleEnable(output,known,known && localIoState.inputDebouncedHigh[input-1]!=localDeviceInputActiveLow(record)); // Keep a temporary enable held through the next automatic pass.
    const bool safe=!batteryChargeProtectionLatched() && BatteryBankReading::read().canCharge(); // A manual request cannot bypass an enabled pack's stop.
    const int8_t selection=relayOverrides.effective(output,record.controlMode); // Resolve manual requests only in memory.
    const bool requested=selection>0 || (selection==0 && allowCharging); // Apply all battery, source and load limits below.
    const bool rated=strcmp(record.type,"AC Charger") || lineChargerRatingPermitted(); // A fixed-output charger cannot be turned down in software.
    const bool desired = requested && rated && adaptiveChargerAllowed(output) && !limitStop && !chargeLimitHolding && !batteryChargeVoltageBlocked() && safe && powerPresent;
    const bool high = localDeviceOutputActiveHigh(record);
    if (!localIoState.outputLatchKnown || localIoState.outputLatchHigh[output - 1] != (desired == high)) {
      const bool wrote = writeBoardOutput(output, desired, high);
      confirmed = wrote && confirmed;
      const char *category = !strcmp(record.type, "AC Charger") ? "ac_charger" : "renogy";
      const String label = !strcmp(record.type, "AC Charger") ? "AC Charger SSR" : "Renogy Enable";
      logEvent(wrote ? "info" : "warning", category, label + (desired ? " ON" : " OFF") +
          (wrote ? "" : " (relay write not confirmed)"));
    }
  }
  return confirmed;
}

static bool serviceChargeCurrentLimit() {
  const auto &settings = controllerConfig.chargeCurrentLimit;
  const float netA=BatteryBankReading::read().amps; chargeLimitFeedbackFresh=isfinite(netA); // Only the selected monitor supplies the bank net-current limit.
  chargeLimitManualExcluded = false;
  if (!settings.configured) {
    chargeLimitHolding = chargeLimitStopsConfirmed = false;
    chargeLimitStoppedSinceMs = 0;
    chargeLimitReason = "Not configured";
    return false;
  }
  const bool mustHold = !settings.valid() || !chargeLimitFeedbackFresh ||
      netA >= settings.ceilingA;
  if (mustHold) chargeLimitHolding = true;
  if (!chargeLimitHolding) {
    chargeLimitReason = "Monitoring battery net current";
    return false;
  }
  const bool solarStopped = commandConfiguredSolar(false, true);
  const bool localStopped = commandConfiguredLocalChargers(false, true);
  chargeLimitStopsConfirmed = solarStopped && localStopped;
  if (!chargeLimitStopsConfirmed) chargeLimitStoppedSinceMs = 0;
  else if (!chargeLimitStoppedSinceMs) chargeLimitStoppedSinceMs = millis();
  if (!mustHold && chargeLimitStopsConfirmed && chargeLimitStoppedSinceMs &&
      netA <= settings.recoveryA &&
      static_cast<uint32_t>(millis() - chargeLimitStoppedSinceMs) >= settings.minimumOffMs) {
    chargeLimitHolding = false;
    chargeLimitStopsConfirmed = false;
    chargeLimitStoppedSinceMs = 0;
    chargeLimitReason = "Recovery current and minimum stopped duration satisfied";
    return false;
  }
  chargeLimitReason = !settings.valid() ? "Charging paused: current-limit settings are invalid" :
      !chargeLimitFeedbackFresh ? "Charging paused: battery current is unavailable" :
      chargeLimitManualExcluded ? "Automatic chargers paused; manual chargers are outside enforcement" :
      !chargeLimitStopsConfirmed ? "Current-limit stop requested; not all charger stops are confirmed" :
      "Charging paused by current limit; waiting for recovery current and stopped duration";
  return true;
}

static bool serviceAdaptiveCharging(const BatteryBankReading &bank,bool request,bool voltageBlocked,bool safe) { // Apply the lower of installation and cell limits to every charger.
  static bool tripped=false,usingCellProfile=false; static float tripLimitA=0; // Separate a measured overload from a normal cold start.
  if (!controllerConfig.chargeCurrentLimit.adaptive()) { // Returning to fixed operation cannot inherit the adaptive plan.
    if(usingCellProfile&&!tripped){chargeLimitHolding=false;chargeLimitStoppedSinceMs=0;} // Drop only the former temperature hold when leaving the profile. A real overload still needs recovery.
    usingCellProfile=false; // Subsequent fixed-mode calls keep their own hysteresis.
    tripped=false; chargeWarming=false; chargeWindow=CellCurrentWindow{}; // Remove old preheat requests and measurements.
    chargeOutputs=0; chargeBudgetSampleMs=chargeStageChangedMs=0; reservedChargeA=solarOutputA=0;solarOutputKnown=false;chargeRetryCapA=NAN; // Clear all staged permits.
    for (auto &slot:solarControllerCommands) slot.budgeted=false; // Drop old solar ownership when the profile changes.
    return serviceChargeCurrentLimit(); // Preserve the fixed supervisor.
  } // End compatibility path.
  usingCellProfile=true; // Remember the active profile across a settings change.
  const uint32_t now=millis(); const bool known=chargeWindow.read(bank); // Never rely on stale cell or bank current data.
  chargeLimitManualExcluded=false; chargeLimitFeedbackFresh=known; chargeBudgetSampleMs=known?bank.ampsMs:0; // Publish the actual source of the decision.
  const bool overload=known && chargeWindow.limitA>0 && bank.amps>=chargeWindow.limitA; // Zero allowed current is a thermal or full-charge stop, not a measured overload.
  if (overload&&!tripped) { // Shrink the combination for the next attempt before clearing the previous reservations.
    tripLimitA=chargeWindow.limitA; tripped=true; chargeLimitStoppedSinceMs=0; // The off interval only begins after driver feedback agrees.
    for(auto &slot:solarControllerCommands)if(slot.budgeted&&isfinite(slot.outputA))slot.retryA=max(slot.retryA,slot.outputA); // Preserve the last measured contribution on a real overload.
    if (reservedChargeA>0) chargeRetryCapA=max(0.0f,reservedChargeA-0.1f); // Exclude the entire previous combination on a retry.
  } // End measured overload transition.
  if (!tripped && known && chargeWindow.limitA>tripLimitA) chargeRetryCapA=NAN; // A larger real allowance can admit more sources again.
  ChargeAllocation scheduler; // No persistent plans or new relay mappings.
  const bool permitted=known && chargeWindow.limitA>0 && safe && !voltageBlocked && !tripped; // Apply the existing battery and voltage controls as well.
  scheduler.plan(bank,request,permitted); // Retain real input demand even while a cold pack cannot charge.
  if (!tripped&&!request&&!scheduler.sourcePresent) chargeRetryCapA=NAN; // A completed charge cycle ends the reduced restart budget.
  const bool heatPossible=known && scheduler.sourcePresent && !voltageBlocked && !tripped && chargeWindow.soc<100 && bank.soc>controllerConfig.criticalLoadShedSocPct && chargeWindow.hotC<controllerConfig.batteryHeaterStopC; // Keep reserve and the configured warmest-probe limit.
  if (!heatPossible || chargeWindow.coolingNeeded || !controllerConfig.chargeCurrentLimit.preheat || controllerConfig.batteryHeaterMode!=BatteryHeaterMode::AUTOMATIC || !controllerConfig.batteryHeaterControlEnabled || chargeWindow.coldC>=controllerConfig.chargeCurrentLimit.preheatTargetC) chargeWarming=false; // Stop this demand when the source disappears or both probes are warm.
  else if (isfinite(chargeWindow.minimumC) && !chargeWindow.coolingNeeded && (chargeWindow.coldC<chargeWindow.minimumC || (chargeWindow.minimumExclusive && chargeWindow.coldC==chargeWindow.minimumC) || (chargeWindow.warmingNeeded && chargeWindow.requiredC<=controllerConfig.chargeCurrentLimit.preheatTargetC))) chargeWarming=true; // Use the first nonzero EVE reference row and leave two degrees of thermal headroom.
  const bool coldOrFull=known && chargeWindow.limitA<=0; // Storage still reports its normal waiting reason when there is no demand.
  chargeLimitHolding=tripped || !known || (coldOrFull && (request||scheduler.sourcePresent||bank.amps>0)); // Prohibit starts independently of the saved equipment modes.
  chargeLimitStopsConfirmed=false; // Do not carry an old stop across a fresh permission.
  if (chargeLimitHolding) { // A real measured overload, invalid feedback or a zero allowance wins over every request.
    const bool solarOff=commandConfiguredSolar(false,true); // Use direct device commands and independent readback.
    const bool localOff=commandConfiguredLocalChargers(false,true); // Keep both charger outputs independent of the transfer pair.
    chargeLimitStopsConfirmed=solarOff&&localOff; // Require both groups rather than short-circuiting their stop attempts.
    if (tripped) { // Zero measured amps alone never clears a trip.
      if (!known||voltageBlocked||!safe||!chargeLimitStopsConfirmed||bank.amps>=chargeWindow.limitA) chargeLimitStoppedSinceMs=0; // Restart timing after any missing or competing input.
      else if (!chargeLimitStoppedSinceMs) chargeLimitStoppedSinceMs=now; // Start timing only with a known idle bank.
      else if (now-chargeLimitStoppedSinceMs>=controllerConfig.chargeCurrentLimit.minimumOffMs && bank.ampsMs-chargeLimitStoppedSinceMs>=controllerConfig.chargeCurrentLimit.minimumOffMs && bank.ampsMs-chargeLimitStoppedSinceMs<0x80000000UL) { // Observe a new sample after the entire pause.
        tripped=false; chargeLimitStoppedSinceMs=0; chargeStageChangedMs=now; // The next pass must budget the reduced combination from scratch.
      } // End confirmed pause.
    } // End measured overload recovery.
  } // End hold.
  chargeLimitReason=!known?"Waiting for fresh cell and battery readings":tripped?"Charging paused after high current": // Keep the operator informed about the actual constraint.
    chargeWindow.soc>=100?"Battery full":chargeWarming?"Preheating requested": // Follow charge demand and the currently selected table.
    chargeWindow.coolingNeeded?"Waiting for cooler cells":chargeWindow.warmingNeeded?"Waiting for warmer cells": // Avoid assuming all thermal limits need heat.
      chargeWindow.limitA<=0?"Cell profile pauses charging":scheduler.limited&&permitted?"Chargers limited by available current":"Following cell temperature and charge level"; // Keep details in the net current status.
  return chargeLimitHolding; // Normal Storage, Active and manual choices still own actual charger demand.
} // End coordinated battery supervisor.

void serviceSolarAutomation() {
  if (!morningstarPolicyDue.exchange(false,std::memory_order_acq_rel) && !solarAutomaticResultDue && millis()-solarAutomationLastServiceMs<2000UL) return; // Do not defer a changed charging decision after a worker reply.
  solarAutomaticResultDue=false; // Consume the completion signal under the normal controller state lock.
  solarAutomationLastServiceMs = millis();
  updateChargeVoltageHold();
  const bool voltageBlocked=batteryChargeVoltageBlocked(); // Use one voltage decision for demand, preheat and shutdown.
  const auto bank=BatteryBankReading::read(); const bool safe=!batteryChargeProtectionLatched() && bank.canCharge(); // All managed sources share the selected monitor and pack constraints.
  selectingChargeDemand=true; // Select the final reason once to avoid alternating events during preheat.
  const float soc = bank.soc; // Supply the selected bank level only after independent BMS protection checks.
  const bool solarPolicyRequested = bank.usableSoc() && solarModeRequestsCharging(soc); // Preserve charge intent while the battery warms up.
  const bool generatorAutoRunning = controllerConfig.generatorInstalled && controllerConfig.generatorAutomaticEnabled &&
      generatorState.runningKnown && generatorState.running;
  const bool generatorAutoChargeRequest = generatorAutoRunning && controllerConfig.operatingMode == OperatingMode::ACTIVE && // Generator demand belongs to Active camping only.
      controllerConfig.generatorSocConfigured && !generatorState.recoveryTargetReached && soc < controllerConfig.generatorRecoverySocPct; // Never extend generator demand past its selected stop level.
  solarPolicyChargeRequested = solarPolicyRequested || generatorAutoChargeRequest;
  if (generatorAutoChargeRequest && !solarPolicyRequested)
    describeSolarPolicy("Automatic generator charging to the selected SOC target");
  selectingChargeDemand=false; // Publish the underlying mode only when no higher priority condition holds.
  activeSolarLoad.update(controllerConfig.operatingMode==OperatingMode::ACTIVE && solarPolicyRequested && !solarBalanceOverride && !generatorAutoChargeRequest); // Reset the comparison outside ordinary Active charging.
  requestedBeforeLimits=activeSolarLoad.supplement(solarPolicyChargeRequested); // Keep local demand separate from the solar request.
  const bool currentLimitHold=serviceAdaptiveCharging(bank,solarPolicyChargeRequested,voltageBlocked,safe); // Include every power source in one calculation.
  solarAutomationState.safeAuthority = safe;
  voltageStopsConfirmed = false;
  if (voltageBlocked) {
    if (currentLimitHold) voltageStopsConfirmed = chargeLimitStopsConfirmed;
    else {
      const bool solarStopped = commandConfiguredSolar(false, true);
      const bool localStopped = commandConfiguredLocalChargers(false, true);
      voltageStopsConfirmed = solarStopped && localStopped;
    }
    const char *reason=chargeVoltageWaitReason(); // Keep solar, charger and chart reasons together.
    solarPolicyChargeRequested = solarBalanceOverride = false;
    writeSurplusHeating(false, true);
    describeWaterHeating("Water heating paused");
    describeSolarPolicy(reason);
    describeAutomation("Charging paused", reason);
    return;
  }
  if (currentLimitHold) {
    solarPolicyChargeRequested = solarBalanceOverride = false;
    writeSurplusHeating(false, true);
    commandConfiguredLocalChargers(false);
    describeWaterHeating("Water heating off: charging current limit is holding");
    describeSolarPolicy(chargeLimitReason);
    describeAutomation("Charging current limit", chargeLimitReason);
    return;
  }
  if (!safe) {
    solarPolicyChargeRequested = solarBalanceOverride = false;
    describeSolarPolicy("Charging paused: battery SOC/current is stale or charge protection is active");
    describeWaterHeating("Water heating off: fresh safe battery data are required");
    commandAllOff(true);
    commandConfiguredLocalChargers(false);
    describeAutomation("Charging paused", "Battery readings are stale or charge protection is active");
    return;
  }

  describeSolarPolicy(activeSolarLoad.covered?"Solar is supplying the measured load":chargeDemandReason); // Keep the operator informed when solar alone supplies the load.
  const bool localChargersConfirmed = commandConfiguredLocalChargers(requestedBeforeLimits); // Apply the same decision at the output.
  if (!localChargersConfirmed) describeSolarPolicy("Local charger output was not confirmed");
  float directSolarW = NAN;
  const bool directSolarFresh = freshSolarTotal(directSolarW);
  const float loadW = systemLoadPowerW();
  bool surplus = false;
  if (controllerConfig.operatingMode != OperatingMode::ACTIVE) describeWaterHeating("Water heating off: available only in Active mode");
  else if (!controllerConfig.surplusHeatingChannel || !validIoAssignmentChannels(controllerConfig) || !boardOutputExpanderOnline())
    describeWaterHeating("Water heating off: assigned output is unavailable");
  else if (batteryState.balanceChargeRequired) describeWaterHeating("Water heating off: battery balance charge has priority");
  else if (soc < 100.0f) describeWaterHeating("Water heating off: battery charge target is not yet satisfied");
  else if (batteryState.protectionFlags) describeWaterHeating("Water heating off: battery protection is active");
  else if (!isfinite(controllerConfig.surplusHeatingMinimumW) || controllerConfig.surplusHeatingMinimumW < 0 ||
           !isfinite(controllerConfig.surplusHeatingMaximumBatteryC)) describeWaterHeating("Water heating off: configured limits are invalid");
  else if (!batteryState.temperaturesFresh() || !isfinite(batteryState.maximumTemperatureC()) ||
           batteryState.maximumTemperatureC() >= controllerConfig.surplusHeatingMaximumBatteryC)
    describeWaterHeating("Water heating off: battery temperature is unavailable or above its configured limit");
  else if (!directSolarFresh || !isfinite(loadW)) describeWaterHeating("Water heating off: fresh measured solar and load power are required");
  else if (directSolarW - loadW < controllerConfig.surplusHeatingMinimumW || bank.amps <= 0.5f)
    describeWaterHeating("Water heating off: measured surplus and positive battery charge current are insufficient");
  else { surplus = true; describeWaterHeating("Water heating requested: Active target satisfied and fresh measured solar surplus is available"); }
  // Keep supplying an evidenced useful surplus after the Active target; never enable from SOC alone.
  const bool allowCharging = solarPolicyChargeRequested || surplus;
  const bool commandOk = commandConfiguredSolar(allowCharging,!allowCharging,true); // Only routine policy can use independently observed idle output.
  // Missing data, changed mode or safety/temperature limits must stop this optional load immediately.
  writeSurplusHeating(surplus, !surplus);
  if (!commandOk) {
    String unavailable;
    for (const auto &command : solarControllerCommands) {
      const ControllerState *controller = findController(command.id.c_str());
      if (command.known || (controller && !command.on && proStarOutputStopped(controller->id))) continue; // Omit observed stopped outputs from the unavailable list.
      if (unavailable.length()) unavailable += "; ";
      unavailable += command.id;
      unavailable += !controller || !controller->lastSeenMs || millis() - controller->lastSeenMs > CONTROLLER_STALE_MS
          ? ": offline" : !controller->controlOnline ? ": monitoring only" : ": command not confirmed";
    }
    size_t confirmed = 0;
    for (const auto &command : solarControllerCommands) if (command.known || (!command.on && proStarOutputStopped(command.id.c_str()))) ++confirmed; // Include monitored stops in ordinary policy status only.
    describeAutomation(confirmed ? "Managing available chargers" : "Charger control unavailable", unavailable); // Missing hardware does not erase verified control of connected chargers.

  } else if (surplus) {
    describeAutomation("Managing measured surplus", String("Direct charger readings show ") + String(directSolarW - loadW, 0) + " W spare");
  } else {
    describeAutomation(allowCharging ? "Charging under selected policy" : "Charging paused by selected policy", solarPolicyReason);
  }
}

bool applyManualCharger(uint8_t channel,bool on,bool activeHigh,bool line,ControlResult &result){ // Act on only the selected charger and report driver feedback separately from charging current.
  if(!channel || channel>8){result.message="Charger output is not assigned";return false;} // Reject invalid channels before indexing the hardware state.
  const uint8_t index=channel-1; // The dashboard uses RO1 through RO8.
  const bool wasOn=localIoState.outputRequestedHigh[index]==activeHigh; // Never cycle an existing automatic output on an inconclusive manual read.
  if(on){ // Manual Off must remain available even with no power or battery measurements.
    if(line && !acChargerSourcePermitted()){result.message="Line Power unavailable";return false;} // Never start the AC charger from the inverter.
    if(line && !acChargerCapacityPermitted()){ // Keep the reason tied to the reading used to grant this request.
      result.message=!strcmp(linePowerControl.reason,"Capacity available")?"Waiting for AC reading":linePowerControl.reason; // A cached grant can expire between samples.
      return false; // A denied tap must not queue a future start.
    } // End Line Power check.
    updateChargeVoltageHold(); // Use current voltage evidence before requesting a new battery allocation.
    const auto bank=BatteryBankReading::read(); // Share the bank and temperature policy with every charging source.
    const bool safe=!batteryChargeProtectionLatched() && bank.canCharge(); // An override replaces demand only.
    if(serviceAdaptiveCharging(bank,requestedBeforeLimits||activeSolarLoad.covered,batteryChargeVoltageBlocked(),safe)){result.message=chargeLimitReason;return false;} // Refresh the budget with the temporary request already active.
    if(!acChargerBatteryPermitted()){result.message="Battery protection";return false;} // A normal permission cannot defeat a battery stop.
    if(line && !lineChargerRatingPermitted()){result.message="Battery limit below charger output";return false;} // Respect the full fixed DC output.
    if(!adaptiveChargerAllowed(channel)){result.message="Battery charge limit";return false;} // A refused allocation alone does not mean a failed battery reading.
  } // The normal output decision below also checks the source immediately before writing.
  if(on && !line){ // Confirm the same vehicle connection used by the final charger driver.
    bool inputKnown=false; // No input reading is distinct from a measured absence of vehicle power.
    for(const auto &record:modularDevices){ // Read the physical input assigned to this charger alone.
      uint8_t input=0,output=0; // Resolve the mapping from the current installation.
      if(!record.enabled || record.family!=ModularDeviceFamily::LOCAL_IO || strcmp(record.type,"Renogy") || !localDeviceChannels(record,input,output) || output!=channel)continue; // Ignore other outputs.
      const bool known=input && input<=8 && localIoState.inputDebouncedKnown[input-1]; // Preserve the existing source feedback requirement.
      inputKnown=relayOverrides.vehicleEnable(output,known,known && localIoState.inputDebouncedHigh[input-1]!=localDeviceInputActiveLow(record)); // A supervised enable is independent of automatic vehicle demand.
      break; // A valid map has just one owner for this output.
    } // The selected charger is the only possible write target.
    if(!inputKnown){result.message="Check vehicle input";return false;} // Do not invent an absent input.
  } // All equipment limits have been evaluated before the requested level reaches the driver.
  const bool alreadyOn=on && wasOn && localIoState.outputLatchKnown && localIoState.outputLatchHigh[index]==activeHigh; // Avoid another pickup edge when verifying an existing On.
  const bool wrote=alreadyOn || writeBoardOutput(channel,on,activeHigh); // Drive the selected output directly without running the automatic demand loop or touching another charger.
  const bool known=sampleRelayOutputs(); // Read the command register and output pins after the driver has run.
  const bool conflict=known && localIoState.outputPinHigh[index]!=localIoState.outputLatchHigh[index]; // Remember the initial failure even if withdrawing the output succeeds.
  const bool matches=known && localIoState.outputLatchHigh[index]==(on==activeHigh) && localIoState.outputPinHigh[index]==(on==activeHigh); // Do not treat a log entry as a pickup.
  if(!wrote || !matches){ // Do not leave a failed manual start armed.
    if(on && !wasOn && localIoState.outputRequestedHigh[index]==activeHigh){ // Withdraw only this request's unconfirmed start.
      writeBoardOutput(channel,false,activeHigh); // Use the assigned output and polarity for the stop.
      sampleRelayOutputs(); // Publish the result of the stop instead of the earlier reading.
    } // Preserve pre-existing automatic service.
    if(!wrote || !known || conflict)result.message="Relay output unconfirmed"; // Never report a match on a failed read or write.
    else if(on && !line && !localIoState.vehiclePowerAvailable)result.message="Check vehicle input"; // A command still needs a known input and a confirmed terminal.
    else result.message=on?"Relay stayed off":"Relay stayed on"; // State exactly what the pin reported.
    return false; // Leave readback unmatched on failure.
  } // Both observations agree.
  result.message=String("RO")+channel+(on?" output on":" output off"); // Report the verified driver only, without assuming current at the load.
  return true; // The command result can now confirm the terminal.
} // End manual charger operation.

String solarOutputJson(){ // Report the same measured solar inputs used by the allocator.
  String result="["; // Never infer an allocation from instantaneous solar watts.
  for(const auto &slot:solarControllerCommands){ // Read actual output from the last completed scheduling pass.
    if(!isfinite(slot.outputA))continue; // Include fresh zeros without inventing missing production.
    if(result.length()>1)result+=","; // Separate reported controllers only.
    result+=String("{\"id\":\"")+jsonEscape(slot.id.c_str())+"\",\"amps\":"+String(slot.outputA,2)+"}"; // Show delivered DC current for this identity.
  } // End current grants.
  return result+"]"; // An empty array carries no production claim.
} // No writes to the scheduler or equipment.
