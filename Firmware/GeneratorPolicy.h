#pragma once
// Generator start, manual handover, stop thresholds, feedback and timing.
const char *generatorPhaseText(GeneratorPhase phase) { // Return the public generator sequencing name.
  switch (phase) {
    case GeneratorPhase::OFF: return "off";
    case GeneratorPhase::STARTING: return "starting";
    case GeneratorPhase::WARMUP: return "warmup";
    case GeneratorPhase::RUNNING: return "running";
    case GeneratorPhase::COOLDOWN: return "cooldown";
    case GeneratorPhase::STOPPING: return "stopping";
    case GeneratorPhase::FAULT: return "fault";
    case GeneratorPhase::MANUAL: return "manual";
  }
  return "off";
}

static uint32_t generatorAge(uint32_t startMs) { // Return an elapsed time without allowing an unstarted timer to look old.
  return startMs ? static_cast<uint32_t>(millis() - startMs) : 0;
}

static bool setGeneratorCommand(bool desired) { // Drive the assigned output and verify the controller-side latch.
  if (!controllerConfig.generatorOutputChannel) return false; // None is unavailable, never a successful command.
  const bool pulseInterface = controllerConfig.generatorInterface == GeneratorInterface::PULSE;
  const bool physicalRequest = pulseInterface ? true : desired;
  if (pulseInterface) {
    if (generatorState.pulseActive) return false;
    generatorState.pulseActive = true; // Arm release before a write whose readback could fail.
    generatorState.pulseSinceMs = millis();
  }
  const bool wrote = writeBoardOutput(controllerConfig.generatorOutputChannel, physicalRequest, controllerConfig.generatorCommandActiveHigh);
  bool level = false;
  const bool read = readBoardOutput(controllerConfig.generatorOutputChannel, level);
  const bool expected = physicalRequest == controllerConfig.generatorCommandActiveHigh;
  if (!wrote || !read || level != expected) return false;
  generatorState.commandOn = desired;
  return true;
}

static bool generatorSocBand(float &low, float &high) { // Generator Auto requires its own explicit ultra-low recovery thresholds.
  if (!controllerConfig.generatorSocConfigured) return false;
  low = controllerConfig.generatorStartSocPct;
  high = controllerConfig.generatorRecoverySocPct;
  return isfinite(low) && isfinite(high) && low >= 0.0f && high <= 100.0f && low < high;
}

static bool generatorCanStart() { // Resolve installation, restart and battery evidence before an automatic start.
  if (!controllerConfig.generatorInstalled) return false; // A saved Auto preference cannot start uninstalled equipment.
  const auto bank=BatteryBankReading::read(); if (!bank.usableSoc()) return false; // Never start a generator on an unknown battery percentage.
  float lowSoc = NAN, highSoc = NAN;
  if (!generatorSocBand(lowSoc, highSoc)) return false;
  (void)highSoc; // This gate only needs the selected mode's low threshold.
  if (!bank.canDischarge() && bank.soc>lowSoc) return false; // Retain the low-charge recovery exception for the selected monitor.
  if (generatorState.lastStoppedMs && generatorAge(generatorState.lastStoppedMs) < controllerConfig.generatorMinimumOffMs) return false;
  if (generatorState.fault && generatorState.lastStoppedMs && generatorAge(generatorState.lastStoppedMs) < controllerConfig.generatorRestartLockoutMs) return false;
  return true;
}

bool generatorFaultResetReady(String &reason) { // Recheck every stopped and inactive condition before exposing a fault reset.
  if (!generatorState.fault || generatorState.phase != GeneratorPhase::FAULT) { reason = "No generator control fault is active"; return false; } // A reset must target an actual latched sequencing fault.
  if (!controllerConfig.generatorInstalled) { reason = "Generator is not installed or enabled"; return false; } // Do not reset removed equipment.
  if (!controllerConfig.generatorOutputChannel || controllerConfig.generatorOutputChannel > 8) { reason = "Generator control output is not configured"; return false; } // The assigned output is required for readback.
  if (boardOutputMode(controllerConfig.generatorOutputChannel)) { reason = "Return the generator relay to Auto in Output status first"; return false; } // Manual output ownership must remain separate.
  if (generatorState.pulseActive) { reason = "Generator output pulse is still active"; return false; } // Never acknowledge during a native pulse transition.
  if (generatorState.commandOn) { reason = "Generator output is still requested on"; return false; } // Reset must not release an active command.
  if (!localIoState.generatorRunningKnown || !localIoState.generatorSampleMs || static_cast<uint32_t>(millis() - localIoState.generatorSampleMs) > CONTROLLER_STALE_MS) { reason = "Fresh stopped generator feedback is required"; return false; } // Do not trust the cached runningKnown bit after its sample expires.
  if (localIoState.generatorRunning) { reason = "Generator running feedback is still active"; return false; } // Require an independently observed stopped engine.
  if (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown || !localIoState.relaySampleMs || static_cast<uint32_t>(millis() - localIoState.relaySampleMs) > CONTROLLER_STALE_MS) { reason = "Fresh generator output feedback is required"; return false; } // Metadata uses the existing complete latch/pin sample without a synchronous I2C read.
  const bool expectedInactive = false == controllerConfig.generatorCommandActiveHigh; // Match the existing active-high/active-low physical polarity.
  const uint8_t outputIndex = controllerConfig.generatorOutputChannel - 1; // Convert the validated channel to the cached output arrays.
  if (localIoState.outputLatchHigh[outputIndex] != expectedInactive || localIoState.outputPinHigh[outputIndex] != expectedInactive) { reason = "Generator output latch or pin is still active"; return false; } // Require both cached board indications to be inactive.
  reason = "Generator fault can be reset while stopped"; return true; // Readiness does not alter restart lockout timing.
}

bool resetGeneratorFault(String &reason) { // Clear only a verified stopped fault and leave all restart timers intact.
  if (!generatorFaultResetReady(reason)) return false; // Repeat the safety boundary immediately before mutating the fault state.
  bool level = false; // Perform a fresh command-boundary latch read before clearing the fault.
  if (!readBoardOutput(controllerConfig.generatorOutputChannel, level)) { reason = "Generator output feedback is unavailable"; return false; } // Do not acknowledge a changed or unreadable output.
  const bool expectedInactive = false == controllerConfig.generatorCommandActiveHigh; // Match the assigned output polarity for the fresh readback.
  if (level != expectedInactive) { reason = "Generator output latch is still active"; return false; } // Execution must independently recheck the inactive latch.
  generatorState.fault = false; // Retire the acknowledged sequencing fault.
  generatorState.phase = GeneratorPhase::OFF; // Return to the normal stopped phase without issuing a command.
  generatorState.automaticRequest = false; // Prevent the retired request from being reused by this state.
  generatorState.manualRequest = false; // Keep the reset from becoming a manual start request.
  generatorState.acSourceUnavailable = false; // Clear only the fault-associated source warning after stopped verification.
  reason = "Generator fault cleared; output remains off"; // State explicitly that reset did not start the generator.
  logEvent("info", "generator", reason); // Preserve the acknowledgement in the existing event stream.
  return true; // No output write or restart-timer change occurred.
}

bool requestGeneratorStart(const char *reason, bool manual) { // Start the configured remote-start sequence.
  if (!controllerConfig.generatorInstalled) { strlcpy(generatorState.reason, "Generator is not installed/enabled", sizeof(generatorState.reason)); return false; }
  if (boardOutputMode(controllerConfig.generatorOutputChannel)) { strlcpy(generatorState.reason, "Generator relay is selected manually in Output status; choose Auto there first", sizeof(generatorState.reason)); return false; }
  if (generatorState.phase == GeneratorPhase::COOLDOWN || generatorState.phase == GeneratorPhase::STOPPING) {
    strlcpy(generatorState.reason, "Generator stop sequence is in progress; wait until the output is off", sizeof(generatorState.reason));
    return false; // Do not acknowledge a start that the existing stop sequence would discard.
  }
  if (!controllerConfig.generatorOutputChannel) { strlcpy(generatorState.reason, "Generator control output is not configured", sizeof(generatorState.reason)); return false; }
  if (generatorState.commandOn && generatorState.phase != GeneratorPhase::FAULT) {
    if (manual) generatorState.manualRequest = true;
    return true;
  }
  if (!controllerConfig.generatorFeedbackEnabled || !controllerConfig.generatorRunningInputChannel || controllerConfig.generatorRunningInputChannel > 8) { strlcpy(generatorState.reason, "Configure running feedback before starting", sizeof(generatorState.reason)); return false; } // Never energize a start that cannot be confirmed.
  if (!manual && !generatorCanStart()) return false;
  if (manual) generatorState.fault = false;
  if (!setGeneratorCommand(true)) { generatorState.fault = true; generatorState.phase = GeneratorPhase::FAULT; strlcpy(generatorState.reason, "Generator output command could not be verified", sizeof(generatorState.reason)); return false; }
  generatorState.acSourceUnavailable = false;
  generatorState.recoveryTargetReached = false;
  generatorState.manualRequest = manual;
  generatorState.automaticRequest = !manual;
  generatorState.phase = GeneratorPhase::STARTING;
  generatorState.commandSinceMs = millis();
  strlcpy(generatorState.reason, reason ? reason : "Start requested", sizeof(generatorState.reason));
  logEvent("info", "generator", String("Start command accepted: ") + generatorState.reason);
  return true;
}

bool requestGeneratorStop(const char *reason) { // Stop after the configured cool-down interval.
  if (boardOutputMode(controllerConfig.generatorOutputChannel)) { strlcpy(generatorState.reason, "Generator relay is selected manually in Output status; choose Auto there first", sizeof(generatorState.reason)); return false; }
  if (!controllerConfig.generatorOutputChannel) { strlcpy(generatorState.reason, "Generator control output is not configured", sizeof(generatorState.reason)); return false; }
  generatorState.manualRequest = false;
  generatorState.automaticRequest = false;
  if (generatorState.phase == GeneratorPhase::COOLDOWN || generatorState.phase == GeneratorPhase::STOPPING) return true; // Repeated Stop must not restart the cool-down timer or repeat a pulse.
  if (!generatorState.commandOn && generatorState.phase == GeneratorPhase::OFF) return true;
  strlcpy(generatorState.reason, reason ? reason : "Stop requested", sizeof(generatorState.reason));
  if (generatorState.phase == GeneratorPhase::STARTING || generatorState.phase == GeneratorPhase::WARMUP) {
    if (!setGeneratorCommand(false)) return false;
    generatorState.phase = GeneratorPhase::STOPPING;
    generatorState.commandSinceMs = millis();
    return true;
  }
  generatorState.phase = GeneratorPhase::COOLDOWN;
  generatorState.commandSinceMs = millis();
  logEvent("info", "generator", String("Cool-down requested: ") + generatorState.reason);
  return true;
}

void beginGeneratorManager() { // Initialize generator output and feedback state.
  generatorState = GeneratorState{};
  if (!controllerConfig.generatorOutputChannel) { strlcpy(generatorState.reason, "Generator control output is not configured", sizeof(generatorState.reason)); return; }
  bool level = false;
  if (!writeBoardOutput(controllerConfig.generatorOutputChannel, false, controllerConfig.generatorCommandActiveHigh) ||
      !readBoardOutput(controllerConfig.generatorOutputChannel, level)) {
    generatorState.fault = true;
    generatorState.phase = GeneratorPhase::FAULT;
    strlcpy(generatorState.reason, "Generator output unavailable", sizeof(generatorState.reason));
  }
}

void serviceGeneratorManager() { // Maintain automatic policy, sequencing, and actual feedback.
  static uint32_t lastServiceMs = 0;
  if (millis() - lastServiceMs < 500) return;
  lastServiceMs = millis();
  generatorState.runningKnown = localIoState.generatorRunningKnown && localIoState.generatorSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.generatorSampleMs) <= CONTROLLER_STALE_MS;
  generatorState.running = generatorState.runningKnown && localIoState.generatorRunning;
  if (boardOutputMode(controllerConfig.generatorOutputChannel)) return; // Keep feedback live while the owner holds the physical relay.
  if (generatorState.pulseActive && generatorAge(generatorState.pulseSinceMs) >= 1000UL) {
    bool level = false;
    if (writeBoardOutput(controllerConfig.generatorOutputChannel, false, controllerConfig.generatorCommandActiveHigh) &&
        readBoardOutput(controllerConfig.generatorOutputChannel, level) && level != controllerConfig.generatorCommandActiveHigh)
      generatorState.pulseActive = false;
  } // Release remains serviced even when disabled, stopped, or faulted.
  if (!controllerConfig.generatorInstalled) {
    if (generatorState.commandOn) requestGeneratorStop("Generator disabled");
    else return;
  }
  if (!controllerConfig.generatorOutputChannel) {
    generatorState.automaticRequest = false;
    strlcpy(generatorState.reason, "Generator control output is not configured", sizeof(generatorState.reason));
    return; // Optional feedback remains observable without enabling output sequencing.
  }
  if (generatorState.running && !generatorState.runningSinceMs) generatorState.runningSinceMs = millis();
  if (!generatorState.running && generatorState.phase == GeneratorPhase::OFF) generatorState.runningSinceMs = 0;

  const bool solarFresh = powerBalanceState.directSolarPowerW.fresh(CONTROLLER_STALE_MS);
  const bool solarUnavailable = !solarFresh || powerBalanceState.directSolarPowerW.value < 50.0f;
  float lowSoc = NAN, highSoc = NAN;
  const bool socBandValid = generatorSocBand(lowSoc, highSoc);
  const bool sourceBFresh = localIoState.bAcPresentKnown && localIoState.bAcPresentSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.bAcPresentSampleMs) <= CONTROLLER_STALE_MS;
  const bool sourceBUnavailable = sourceBFresh && !localIoState.bAcPresent;
  const bool renogyFresh = localIoState.vehiclePowerAvailableKnown && localIoState.vehiclePowerSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.vehiclePowerSampleMs) <= CONTROLLER_STALE_MS;
  const ModularDeviceRecord *renogyRecord = findModularDevice("renogy");
  const bool renogyInstalled = renogyRecord && renogyRecord->enabled;
  const bool renogyUnavailableOrIdle = !renogyInstalled || (renogyFresh && !localIoState.vehiclePowerAvailable);
  const auto bank=BatteryBankReading::read(); const bool batterySocFresh=bank.usableSoc(); // Use one reading through both recovery and demand decisions.
  const bool automaticPolicyReady = controllerConfig.operatingMode == OperatingMode::ACTIVE &&
      controllerConfig.generatorInstalled && controllerConfig.generatorAutomaticEnabled && socBandValid && batterySocFresh;
  const bool automaticStartConditions = automaticPolicyReady && solarUnavailable && sourceBUnavailable &&
      renogyUnavailableOrIdle;
  if (!generatorState.commandOn || generatorState.manualRequest || !controllerConfig.generatorAutomaticEnabled) generatorState.recoveryTargetReached = false; // Only automatic runs hold a target.
  else if (automaticPolicyReady && bank.soc >= highSoc) generatorState.recoveryTargetReached = true; // Retain the high crossing through minimum runtime.
  const bool automaticRecoveryPending = automaticPolicyReady && !generatorState.manualRequest && !generatorState.recoveryTargetReached; // Do not chase 100 percent after reaching the selected stop level.
  const bool automaticNeed = generatorState.commandOn ? automaticRecoveryPending :
      (automaticStartConditions && bank.soc <= lowSoc);
  generatorState.automaticRequest = automaticNeed;
  if (controllerConfig.generatorInstalled && controllerConfig.generatorManualMode > 0 &&
      !controllerConfig.generatorAutomaticEnabled && generatorState.phase == GeneratorPhase::OFF && !generatorState.fault)
    requestGeneratorStart("Restored manual Start selection", true);
  if (automaticNeed && !generatorState.commandOn && generatorState.phase != GeneratorPhase::FAULT)
    requestGeneratorStart("SOC below the configured generator threshold", false);

  if (generatorState.commandOn && generatorState.runningSinceMs) generatorState.runtimeMs = generatorAge(generatorState.runningSinceMs);
  if (generatorState.phase == GeneratorPhase::STARTING) {
    if (generatorState.runningKnown && generatorState.running) {
      generatorState.phase = GeneratorPhase::WARMUP;
      generatorState.runningSinceMs = millis();
      generatorState.commandSinceMs = millis();
      logEvent("info", "generator", "Running feedback confirmed; warm-up started");
    } else if (generatorAge(generatorState.commandSinceMs) >= controllerConfig.generatorStartTimeoutMs) {
      generatorState.fault = true; generatorState.phase = GeneratorPhase::FAULT;
      const bool stopped = setGeneratorCommand(false);
      generatorState.lastStoppedMs = millis();
      strlcpy(generatorState.reason, !stopped ? "Generator start unconfirmed; stop output could not be verified" :
          generatorState.runningKnown ? "Generator failed to start" :
          "Generator start not confirmed - feedback unavailable", sizeof(generatorState.reason));
      logEvent("error", "generator", generatorState.reason);
    }
  } else if (generatorState.phase == GeneratorPhase::WARMUP) {
    if (generatorState.runningKnown && !generatorState.running) {
      generatorState.fault = true; generatorState.phase = GeneratorPhase::FAULT; setGeneratorCommand(false);
      generatorState.lastStoppedMs = millis(); strlcpy(generatorState.reason, "Generator stopped during warm-up", sizeof(generatorState.reason));
      logEvent("error", "generator", generatorState.reason);
    } else if (!generatorState.runningKnown && generatorAge(generatorState.commandSinceMs) >= controllerConfig.generatorStartTimeoutMs) {
      generatorState.fault = true; generatorState.phase = GeneratorPhase::FAULT;
      const bool stopped = setGeneratorCommand(false);
      generatorState.lastStoppedMs = millis();
      strlcpy(generatorState.reason, stopped ? "Generator running feedback unavailable during warm-up" :
          "Generator feedback unavailable; stop output could not be verified", sizeof(generatorState.reason));
      logEvent("error", "generator", generatorState.reason);
    } else if (generatorState.runningKnown && generatorState.running && generatorAge(generatorState.commandSinceMs) >= controllerConfig.generatorWarmupMs) {
      generatorState.phase = GeneratorPhase::RUNNING;
      generatorState.runningSinceMs = millis();
      logEvent("info", "generator", "Warm-up complete; running confirmed, AC readiness is separate");
    }
  } else if (generatorState.phase == GeneratorPhase::RUNNING) {
    if (!generatorState.runningKnown || !generatorState.running) {
      generatorState.fault = true; generatorState.phase = GeneratorPhase::FAULT; setGeneratorCommand(false);
      generatorState.lastStoppedMs = millis(); strlcpy(generatorState.reason, "Running feedback lost", sizeof(generatorState.reason));
      logEvent("error", "generator", generatorState.reason);
      return;
    }
    const uint32_t runAge = generatorAge(generatorState.runningSinceMs ? generatorState.runningSinceMs : generatorState.commandSinceMs);
    const bool sourceBRequired = true; // A running generator must produce Source B AC before charging is trusted.
    const bool sourceBAvailable = sourceBFresh && localIoState.bAcPresent;
    if (sourceBRequired && runAge >= controllerConfig.generatorWarmupMs) {
      if (!sourceBAvailable && !generatorState.acSourceUnavailable) {
        generatorState.acSourceUnavailable = true;
        strlcpy(generatorState.reason, "Generator running but Source B AC is unavailable", sizeof(generatorState.reason));
        logEvent("error", "generator", generatorState.reason);
        if (!generatorState.manualRequest) {
          generatorState.fault = true;
          generatorState.phase = GeneratorPhase::FAULT;
          setGeneratorCommand(false);
          generatorState.lastStoppedMs = millis();
          return; // A failed automatic recovery must not run or restart indefinitely.
        }
      } else if (sourceBAvailable && generatorState.acSourceUnavailable) {
        generatorState.acSourceUnavailable = false;
        strlcpy(generatorState.reason, "Generator running; Source B AC is available", sizeof(generatorState.reason));
        logEvent("info", "generator", generatorState.reason);
      }
    }
    if (!generatorState.manualRequest && !generatorState.automaticRequest && runAge >= controllerConfig.generatorMinimumRuntimeMs) { // Respect warm-up and minimum runtime before the normal cooldown.
      requestGeneratorStop(generatorState.recoveryTargetReached ? "Automatic stop level reached" : "Automatic generator demand cleared"); // Keep the actual automatic stop reason.
    } // Manual runs keep their existing stop and fault handling.
  } else if (generatorState.phase == GeneratorPhase::COOLDOWN) {
    if (generatorAge(generatorState.commandSinceMs) >= controllerConfig.generatorCooldownMs) {
      if (setGeneratorCommand(false)) {
        generatorState.phase = GeneratorPhase::STOPPING;
        generatorState.commandSinceMs = millis();
      } else {
        generatorState.fault = true; generatorState.phase = GeneratorPhase::FAULT;
      }
    }
  } else if (generatorState.phase == GeneratorPhase::STOPPING) {
    if (generatorState.runningKnown && !generatorState.running) {
      generatorState.phase = GeneratorPhase::OFF;
      generatorState.lastStoppedMs = millis();
      generatorState.runningSinceMs = 0;
      strlcpy(generatorState.reason, "Generator stopped", sizeof(generatorState.reason));
      logEvent("info", "generator", generatorState.reason);
    } else if (generatorAge(generatorState.commandSinceMs) >= controllerConfig.generatorStopTimeoutMs) {
      generatorState.fault = true;
      generatorState.phase = GeneratorPhase::FAULT;
      generatorState.lastStoppedMs = millis();
      strlcpy(generatorState.reason, generatorState.runningKnown ? "Stop feedback timeout" :
          "Generator stop not confirmed - feedback unavailable", sizeof(generatorState.reason));
      logEvent("error", "generator", generatorState.reason);
    }
  } else if (generatorState.phase == GeneratorPhase::FAULT && generatorState.commandOn &&
      controllerConfig.generatorInterface != GeneratorInterface::PULSE) {
    setGeneratorCommand(false);
  }
}
