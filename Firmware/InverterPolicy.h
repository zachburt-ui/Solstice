#pragma once
// Inverter feedback, automatic takeover, battery cutoff and protection priority.
inline void ContactorSequence::enter(Step next, uint32_t now, const char *why) { step = next; since = now; reason = why; } // Reset the timer only at an actual transition.
inline void ContactorSequence::trip(uint32_t now, const char *why) { // A fault never triggers an automatic second closure.
  pending = command = confirmed = AtsSource::OFF; // Request both outputs off immediately.
  inverterRunRequested = false; // A fault retires temporary startup demand.
  ++faultSequence; // A second event invalidates an old acknowledgement even in the same clock tick.
  releasedSinceMs = lastReleasedMs = 0; // Never reuse samples collected before a trip.
  enter(Step::FAULT, now, why); // Preserve the initiating fault until a deliberate recovery.
} // End fault handling.
inline void ContactorSequence::advance(uint32_t now, const Sample &s, const Timing &t) { // Called once per complete input sample.
  if (step == Step::FAULT) return; // A stale or failed command remains disarmed.
  if (s.fresh && s.inverterClosed && s.linePowerClosed) { trip(now, "Both contactors indicate closed"); return; } // Surface a contradiction even with the transfer lock active.
  if (s.inhibit || !t.valid()) { // Suppress pickup for an invalid wiring map or invalid timing.
    pending = command = confirmed = pickupRequest = AtsSource::OFF; // Discard any interrupted qualification or closing sequence.
    enter(Step::LOCKED, now, s.inhibit ? "Check transfer wiring map" : "Invalid transfer timing"); return; // Require fresh release evidence before leaving this state.
  } // End transfer availability check.
  if (!s.fresh || !s.relayMatches) { // Stale electrical samples cannot validate a transition.
    if (step != Step::LOCKED) trip(now, s.fresh ? "Relay command did not match" : "Transfer feedback lost"); // Wait for first boot readings without latching a startup fault.
    else reason = s.fresh ? "Waiting for relay readback" : "Waiting for transfer feedback"; // Explain a startup hold without implying a failed contact.
    return; // A missing input cannot count toward an interval.
  } // End evidence checks.
  const bool inverterReady = s.inverter && s.inverterPermitted; // A locally powered inverter can remain live through a battery cutoff.
  auto available = [&](AtsSource source) { return source == AtsSource::INVERTER ? inverterReady : source == AtsSource::LINE_POWER && s.linePower; }; // Apply permission to both manual and automatic selection.
  const AtsSource desired = request == AtsSource::AUTO ? (s.linePower ? AtsSource::LINE_POWER : inverterReady ? AtsSource::INVERTER : AtsSource::OFF) : request; // Prefer Line Power when both inputs are live.
  const bool open = !s.inverterClosed && !s.linePowerClosed && !s.outputLive; // Output absence alone cannot establish release.
  if (step == Step::LOCKED) enter(Step::OPENING, now, "Checking both contactors"); // Reconstruct the physical state from scratch.
  if (step == Step::OPENING) { // Check even at startup and after a loss of supply.
    if (now - since >= t.releaseLimit) { trip(now, "Release not confirmed"); return; } // Late service cannot prove on-time release.
    const uint8_t incoming = pending == AtsSource::INVERTER ? 1U : pending == AtsSource::LINE_POWER ? 2U : 0U; // Track the selected source during release.
    if ((s.unsettled & incoming) || pending != desired || !available(pending)) pending = AtsSource::OFF; // A withdrawn request or permission must qualify again after release.
    if (!open || s.unsettled) return; // The release deadline continues while feedback is unsettled.
    enter(pending == AtsSource::OFF ? Step::OPEN : Step::DEAD, now, pending == AtsSource::OFF ? "Both contactors open" : "Waiting with both open"); // Start the interval only after observing release.
    return; // Require a later independent sample.
  } // End release verification.
  if (command != AtsSource::OFF) { // Supervise pickup and continued operation using the same proof.
    const bool onA = command == AtsSource::INVERTER; // Select the two appropriate position inputs.
    if (onA ? s.linePowerClosed : s.inverterClosed) { trip(now, "Unexpected contactor closed"); return; } // A wrong contact blocks both.
    const bool cancelled = request == AtsSource::OFF || (step == Step::PICKUP && pickupRequest != request && desired != command); // Off releases a steady supply as well as a pending pickup.
    if (!available(command) || cancelled) { // A stop never waits for another source to become available.
      command = confirmed = pending = AtsSource::OFF; // The pair writer releases both outputs on this pass.
      enter(Step::OPENING, now, request == AtsSource::OFF ? "Stopping transfer" : cancelled ? "Selection changed" : onA && s.inverter ? "Inverter supply blocked" : "Supply lost"); return; // Subsequent Off requests cannot restart the release deadline.
    } // End source loss.
    if ((onA || step == Step::PICKUP) && !s.chargerReleased) { trip(now, "Charger release not confirmed"); return; } // Never retain an unverified charger during pickup or inverter delivery.
    const bool proved = (onA ? s.inverterClosed : s.linePowerClosed) && s.outputLive; // Both measurements are mandatory.
    if (step == Step::PICKUP) { // Limit the time permitted to achieve full proof.
      if (now - since >= t.pickupLimit) { // Late samples cannot turn an expired attempt into success.
        missedSource = command; missedEvidence = pickupEvidence; // Save what was actually observed before the deadline.
        trip(now, "Pickup not confirmed"); return; // Release the pair before offering any acknowledgement.
      } // No extra pickup time is granted for missing feedback.
      if (!s.unsettled) pickupEvidence |= ((onA ? s.inverterClosed : s.linePowerClosed) ? 1U : 0U) | (s.outputLive ? 2U : 0U); // Track each indication separately, never combine these bits to prove supply.
      if (!proved || s.unsettled) return; // Never extend the pickup deadline or confirm delivery through chatter.
      confirmed = command; pending = AtsSource::OFF; // Promote only an observed transfer.
      enter(Step::SUPPLY, now, "Supply confirmed"); return; // No second transfer in this sample.
    } // End pickup.
    if (!proved) { trip(now, "Supply feedback lost"); return; } // Avoid chatter when the position or output indication drops.
  } else if (!open) { trip(now, "Unexpected position or live output"); return; } // The entire open interval must be uninterrupted.
  if (request == AtsSource::OFF) { // Opening and contradictory feedback were handled above.
    pending = confirmed = AtsSource::OFF; // Discard a selection during qualification or dead time.
    if (step != Step::OPEN) enter(Step::OPEN, now, "No supply selected"); // Remain idle until another explicit request.
    return; // Never fall back to Auto while Off is selected.
  } // The next selection must qualify from scratch.
  if (s.unsettled) { // An observed edge invalidates elapsed proof even if the filtered state looks unchanged.
    if (step == Step::DEAD || step == Step::QUALIFY) { // Keep an existing healthy source until a replacement qualifies again.
      pending = AtsSource::OFF; // Do not resume an interrupted selection.
      enter(command == AtsSource::OFF ? Step::OPEN : Step::SUPPLY, now, "Waiting for stable feedback"); // Restart qualification from fresh evidence.
    } // Settling does not reset a release or pickup timeout.
    return; // Do not use previous levels to authorize a new command.
  } // The remaining transitions require uninterrupted indications.
  if (step == Step::DEAD) { // Close only the previously qualified source.
    if (pending != desired || !available(pending)) { pending = AtsSource::OFF; enter(Step::OPEN, now, "Waiting for source"); return; } // Cancel on any change.
    if (now - since < t.openInterval) return; // Keep both coils off until the validated interval has elapsed.
    if (!s.chargerReleased) { trip(now, "Charger release not confirmed"); return; } // Block pickup before publishing a new command.
    pickupEvidence = 0; // A previous contact or voltage indication cannot describe a new attempt.
    pickupRequest = request; // Distinguish an operator change from Line Power returning during automatic pickup.
    command = pending; enter(Step::PICKUP, now, "Checking position and output"); return; // One command followed by independent feedback.
  } // End break-before-make.
  if (desired == command || !available(desired)) { // Keep a healthy supply until a replacement qualifies.
    pending = AtsSource::OFF; // Even a short loss restarts qualification.
    if (step == Step::QUALIFY) enter(command == AtsSource::OFF ? Step::OPEN : Step::SUPPLY, now, "Waiting for source"); // Cancel a pending change.
    return; // Never interrupt a good source to await missing AC.
  } // End idle or cancelled selection.
  if (step != Step::QUALIFY || pending != desired) { // Start only after current, steady AC and operating permission.
    pending = desired; // Keep the existing supply while the incoming source settles.
    enter(Step::QUALIFY, now, desired == AtsSource::INVERTER ? "Checking inverter AC" : "Checking Line Power"); return; // Do not count inverter startup time.
  } // Any interrupted sample above forces this interval to begin again.
  const uint32_t qualifyMs = pending == AtsSource::INVERTER ? t.inverterStabilize : t.stabilize; // Select the interval for the incoming source in either mode.
  if (now - since < qualifyMs) return; // Leave a healthy outgoing contactor alone until the full dwell has elapsed.
  if (!s.chargerReleased) { // Keep the charger release deadline separate from AC qualification.
    if (now - since - qualifyMs >= t.releaseLimit) trip(now, "Charger release not confirmed"); // Never count the extra inverter warmup against release.
    else reason = "Waiting for charger to switch off"; // Preserve the qualification clock through a delayed readback.
    return; // Emergency loss and contradictory position checks take precedence above.
  } // End planned charger shutdown.
  command = confirmed = AtsSource::OFF; // Release before the other contactor can ever be selected.
  enter(Step::OPENING, now, "Releasing outgoing supply"); // Confirm position and output loss on a later sample.
} // End sequence step.

void serviceInverterRemotePolicy() {
  if (inverterRemoteState.pulseActive &&
      static_cast<uint32_t>(millis() - inverterRemoteState.pulseStartedMs) >= inverterRemoteState.pulseDurationMs) {
    bool level = false;
    const bool wrote = writeBoardOutput(inverterRemoteState.pulseOutputChannel, false, inverterRemoteState.pulseOutputActiveHigh);
    const bool read = readBoardOutput(inverterRemoteState.pulseOutputChannel, level);
    const bool released = wrote && read && level != inverterRemoteState.pulseOutputActiveHigh;
    inverterRemoteState.outputKnown = released;
    inverterRemoteState.outputRequestedOn = !released;
    if (released) {
      inverterRemoteState.pulseActive = false;
      inverterRemoteState.pulseAwaitingFeedback = true;
      inverterRemoteState.feedbackWaitStartedMs = millis();
      inverterRemoteState.feedbackWaitActive = true;
      inverterRemoteState.feedbackFailureNotified = false;
      strlcpy(inverterRemoteState.reason, "Inverter toggle pulse released; waiting for fresh AC-present feedback", sizeof(inverterRemoteState.reason));
    } else {
      strlcpy(inverterRemoteState.reason, "Inverter toggle pulse release is not confirmed; retrying release", sizeof(inverterRemoteState.reason));
    }
  }
  const bool feedbackFresh = inverterAcFeedbackFresh();
  if (inverterRemoteState.pulseAwaitingFeedback && feedbackFresh &&
      inverterRemoteState.feedbackOn == inverterRemoteState.targetOn) {
    inverterRemoteState.pulseAwaitingFeedback = false;
    inverterRemoteState.feedbackWaitActive = false;
    inverterRemoteState.feedbackFailureNotified = false;
    strlcpy(inverterRemoteState.reason, "Inverter AC feedback confirmed the toggle target", sizeof(inverterRemoteState.reason));
  }
  if (controllerConfig.inverterRemote.mode == InverterRemoteMode::MAINTAINED &&
      inverterRemoteState.feedbackWaitActive && feedbackFresh &&
      inverterRemoteState.feedbackOn == inverterRemoteState.targetOn) {
    inverterRemoteState.feedbackWaitActive = false;
    inverterRemoteState.feedbackFailureNotified = false;
    strlcpy(inverterRemoteState.reason, "Inverter AC feedback confirmed the maintained target", sizeof(inverterRemoteState.reason));
  }
  if (inverterRemoteState.feedbackWaitActive && !inverterRemoteState.pulseActive &&
      static_cast<uint32_t>(millis() - inverterRemoteState.feedbackWaitStartedMs) >= controllerConfig.inverterRemote.feedbackTimeoutMs &&
      !inverterRemoteState.feedbackFailureNotified) {
    inverterRemoteState.feedbackFailureNotified = true;
    strlcpy(inverterRemoteState.reason, "Inverter did not confirm the requested AC state before the configured feedback timeout; no automatic retry was sent", sizeof(inverterRemoteState.reason));
    logEvent("warning", "inverter", inverterRemoteState.reason);
  }
  const int8_t manualPower=relayOverrides.mode(controllerConfig.inverterOutputChannel); // The same inverter safety policy handles a temporary switch change.
  const bool automatic=!manualPower && controllerConfig.inverterRemote.automaticSocEnabled; // Leave the saved inverter mode unchanged.
  const bool dual = controllerConfig.transfer.dual(); // Only the dual switch can request temporary inverter power.
  auto &seq = atsState.pair; // The source selection lives only for this transfer session.
  const bool hadDemand = dual && seq.inverterRunRequested; // Include the pass that must release a temporary start.
  const bool remoteRequested = dual && inverterRemoteState.targetKnown && inverterRemoteState.targetOn; // An external AC signal alone does not establish remote ownership.
  const bool returningToLinePower = seq.pending == AtsSource::LINE_POWER && localIoState.bAcPresent && // Follow an actual handback, not the first Line Power reading on boot.
      (seq.step == ContactorSequence::Step::OPENING || seq.step == ContactorSequence::Step::DEAD || seq.step == ContactorSequence::Step::PICKUP); // Finish after Line Power position and output agree.
  const bool keepRunning = remoteRequested && feedbackFresh && inverterRemoteState.feedbackOn && // Only retain a remote already running with current AC feedback.
      (seq.command == AtsSource::INVERTER || returningToLinePower); // Hold through planned release, separation and pickup.
  if (hadDemand && (seq.request == AtsSource::OFF || (seq.request != AtsSource::INVERTER && !keepRunning))) seq.inverterRunRequested = false; // Cancellation or confirmed handback retires temporary demand.
  if (!automatic && !manualPower && !controllerConfig.inverterManualMode && !hadDemand && !remoteRequested) return; // Leave an idle remote untouched.

  const ModularDeviceRecord *record = nullptr;
  uint8_t input = 0, output = 0;
  String gateReason;
  if (!inverterRemoteGate(record, input, output, gateReason)) {
    strlcpy(inverterRemoteState.reason, gateReason.c_str(), sizeof(inverterRemoteState.reason));
    return;
  }

  // Inverter AUTO follows source availability/ATS policy, not a stand-alone
  // SOC hysteresis mode. Battery SOC remains a safety gate for turning Source A
  // on, but Source B availability is what decides whether Source A is needed.
  const bool bFresh = localIoState.bAcPresentKnown && localIoState.bAcPresentSampleMs &&
      static_cast<uint32_t>(millis() - localIoState.bAcPresentSampleMs) <= 1500UL;
  bool desiredOn = automatic ? // Start with the selected owner of inverter demand.
      controllerConfig.operatingMode == OperatingMode::ACTIVE && (!localIoState.bAcPresent || atsState.returnToBFailed) : // Auto responds to loss of supply.
      (manualPower ? manualPower>0 : controllerConfig.inverterManualMode>0); // Manual Off must also win against an earlier startup request.
  const bool transferEnabled = !dual || inverterStartAllowedByTransfer(); // A safety stop takes priority over a stale availability sample.
  if (dual) { // Explicit source demand goes through the same battery and remote checks as automatic takeover.
    const bool autoTakeover = seq.request == AtsSource::AUTO && desiredOn; // Preserve automatic storage and source policy.
    if (automatic) desiredOn = seq.request != AtsSource::OFF && (seq.request == AtsSource::INVERTER || autoTakeover || keepRunning); // Never start the remote merely because both sources are present.
    else desiredOn=manualPower<0?false:desiredOn||seq.inverterRunRequested; // An explicit stop takes precedence over the transfer demand.
    desiredOn = desiredOn && transferEnabled; // The command owner cannot bypass transfer faults or an unavailable installation.
  } // End paired inverter demand.
  bool &lowSocHeld = inverterRemoteState.lowSocHeld; // Give transfer selection the same cutoff memory without a second restart threshold.
  const auto bank=BatteryBankReading::read(); // Manual and automatic starts must see the same whole-bank SOC.
  if (controllerConfig.inverterSoc.valid() && bank.usableSoc()) { // Never clear the low level hold from a stale sample.
    if (bank.soc<=controllerConfig.inverterSoc.cutoffPct) lowSocHeld=true; // Stop at the configured cutoff.
    else if (bank.soc>=controllerConfig.inverterSoc.restartPct) lowSocHeld=false; // Restore only after recovery.
  } // Preserve the last known hysteresis position across gaps.
  if (lowSocHeld) desiredOn=false; // A manual command cannot bypass the cutoff.
  const bool belowConfiguredReserve=controllerConfig.inverterSoc.valid() && bank.usableSoc() && bank.soc<=controllerConfig.inverterSoc.reservePct; // Keep reserve independent from restart hysteresis.
  if (desiredOn && (!bank.canDischarge() || belowConfiguredReserve)) { // Each enabled pack retains its own discharge protections.
    strlcpy(inverterRemoteState.reason, "Battery protection prevents inverter startup", sizeof(inverterRemoteState.reason)); // The same protection applies with or without Line Power.
    desiredOn = false; // Stop an already-running inverter as well as inhibiting a new start.
  }
  if (!bFresh && automatic && transferEnabled && (!dual || seq.request != AtsSource::OFF) && controllerConfig.operatingMode == OperatingMode::ACTIVE && // A stale Line Power reading cannot postpone an explicit transfer stop.
      !lowSocHeld && !belowConfiguredReserve && bank.canDischarge()) { // Preserve the command during source-sense uncertainty only while discharge is allowed.
    return; // Keep the output steady and derive the temporary wait from current evidence at display time.
  } // Stop decisions remain independent of source age.
  if (inverterRemoteState.pulseActive || inverterRemoteState.pulseAwaitingFeedback) return;

  bool outputLevel = false;
  const bool activeHigh = localDeviceOutputActiveHigh(*record);
  const bool outputKnown = readBoardOutput(output, outputLevel);
  const bool outputMatches = outputKnown && outputLevel == (desiredOn == activeHigh);
  const bool targetMatches = inverterRemoteState.targetKnown && inverterRemoteState.targetOn == desiredOn;
  if (controllerConfig.inverterRemote.mode == InverterRemoteMode::PULSE_TOGGLE && targetMatches && feedbackFresh && inverterRemoteState.feedbackOn == desiredOn) return; // A released pulse is expected even while AC is on.
  if (outputMatches && targetMatches) return;

  ControlResult automaticResult;
  if (desiredOn && inverterRemoteState.feedbackFailureNotified) return;
  if (requestInverterRemotePower(desiredOn, automaticResult, desiredOn)) {
    logEvent(automaticResult.acknowledged ? "info" : "warning", "inverter",
        String(automatic ? "Inverter AUTO" : "Inverter manual policy") +
        (desiredOn ? " -> ON" : " -> OFF"));
  }

}

static const char *inverterStatusReason() { // Derive temporary holds without overwriting the last hardware result.
  if (inverterRemoteState.feedbackFailureNotified || inverterRemoteState.pulseActive || inverterRemoteState.pulseAwaitingFeedback) return inverterRemoteState.reason; // Preserve a real fault or pending pulse.
  if (controllerConfig.transfer.dual()) { // Report dual-contactor commissioning separately from source availability.
    if (atsState.releaseUnverified || atsState.pair.step == ContactorSequence::Step::FAULT) return "Check transfer switch feedback"; // Prioritize unresolved output faults.
    if (!installedTransferTiming.valid()) return "Invalid transfer timing"; // Report incomplete timing independently of startup feedback.
    if (atsState.pair.step == ContactorSequence::Step::LOCKED) return "Waiting for transfer feedback"; // Startup still requires a complete input sample.
  } // Keep the legacy interface independent of the dual-contact timing record.
  if (!relayOverrides.mode(controllerConfig.inverterOutputChannel) && controllerConfig.inverterRemote.automaticSocEnabled && controllerConfig.operatingMode == OperatingMode::ACTIVE && // Only automatic takeover depends on the Line Power input.
      (!localIoState.bAcPresentKnown || !localIoState.bAcPresentSampleMs || static_cast<uint32_t>(millis() - localIoState.bAcPresentSampleMs) > 1500UL)) return "Waiting for Line Power sensor"; // Stop displaying a wait immediately after a fresh reading.
  return inverterRemoteState.reason; // Display the last controller decision or feedback result.
} // Reading the status never changes an inverter target.

String inverterRemoteStatusJson() { // Publish the configured remote mode alongside the current evidence.
  const bool feedbackFresh = inverterAcFeedbackFresh();
  const char *target = !inverterRemoteState.targetKnown ? "null" : inverterRemoteState.targetOn ? "true" : "false";
  const char *feedback = !feedbackFresh ? "null" : inverterRemoteState.feedbackOn ? "true" : "false";
  return String("{\"mode\":\"") + inverterRemoteModeText() + "\"" + // The actual mode and live feedback describe inverter readiness.
      ",\"automatic\":" + (!relayOverrides.mode(controllerConfig.inverterOutputChannel) && controllerConfig.inverterRemote.automaticSocEnabled ? "true" : "false") +
      ",\"automatic_soc\":" + (controllerConfig.inverterRemote.automaticSocEnabled ? "true" : "false") +
      ",\"pulse_active\":" + (inverterRemoteState.pulseActive ? "true" : "false") +
      ",\"pulse_waiting_feedback\":" + (inverterRemoteState.pulseAwaitingFeedback ? "true" : "false") +
      ",\"feedback_timeout_ms\":" + String(controllerConfig.inverterRemote.feedbackTimeoutMs) +
      ",\"feedback_timed_out\":" + (inverterRemoteState.feedbackFailureNotified ? "true" : "false") +
      ",\"target_on\":" + target + ",\"output_active\":" +
      (inverterRemoteState.outputKnown ? (inverterRemoteState.outputRequestedOn ? "true" : "false") : "null") +
      ",\"feedback_fresh\":" + (feedbackFresh ? "true" : "false") +
      ",\"ac_present\":" + feedback + ",\"reason\":\"" + jsonEscape(inverterStatusReason()) + "\"}"; // Do not retain an obsolete sensor wait.
}

