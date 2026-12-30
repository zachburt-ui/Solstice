/*
 * Waveshare local I/O, TCA9554 output-expander, and temperature fan control.
 *
 * The saved installation owns all channels. Dual contactors are written together.
 * Unconfirmed wiring cannot inherit legacy assist or charger commands.
 * The TCA9554 latch proves only the command
 * reached the board output driver; it does not prove a field device operated.
 */

static constexpr uint8_t TCA9554_INPUT_REGISTER = 0x00;
static constexpr uint8_t TCA9554_OUTPUT_REGISTER = 0x01;
static constexpr uint8_t TCA9554_POLARITY_REGISTER = 0x02; // Pin readback must reflect the actual pin levels without inversion.
static constexpr uint8_t TCA9554_CONFIG_REGISTER = 0x03; // Each bit must still be configured as an output to retain a contactor.
static constexpr uint32_t I2C_EXPANDER_RETRY_MS = 5000UL; // Keep failed output-expander retries bounded and nonblocking.
// Owner-selected relay overrides are volatile: a restart returns every channel to Auto.
static std::array<int8_t,8> boardOutputModes{};
int8_t boardOutputMode(uint8_t channel) { return channel >= 1 && channel <= 8 ? boardOutputModes[channel-1] : 0; }
bool boardOutputLogicalEnabled(uint8_t channel, bool activeHigh, bool &known) {
  known = channel >= 1 && channel <= 8 && localIoState.outputLatchKnown;
  return known && localIoState.outputLatchHigh[channel - 1] == activeHigh;
}

static bool configuredOutputActiveHigh(uint8_t channel) {
  if (controllerConfig.transfer.owns(channel) || controllerConfig.transfer.design == TransferDesign::UNCONFIRMED) return PinMap::OUTPUT_ACTIVE_HIGH; // Unconfirmed wiring must not pick up relays at boot.
  if (channel == controllerConfig.furnace.outputChannel) return PinMap::OUTPUT_ACTIVE_HIGH; // A heat request uses the board relay in its normal, released-off orientation.
  if (channel == controllerConfig.fanOutputChannel) return controllerConfig.fanOutputActiveHigh;
  if (channel == controllerConfig.generatorOutputChannel) return controllerConfig.generatorCommandActiveHigh;
  if (channel == controllerConfig.acChargerOutputChannel) return controllerConfig.acChargerOutputActiveHigh;
  if (channel == controllerConfig.camperDcMasterOutputChannel) return controllerConfig.camperDcMasterOutputActiveHigh;
  if (channel == controllerConfig.atsTransferAssistOutputChannel) return controllerConfig.atsTransferAssistOutputActiveHigh;
  for (const auto &record : modularDevices) {
    uint8_t input = 0, output = 0;
    if (record.enabled && localDeviceChannels(record, input, output) && output == channel)
      return localDeviceOutputActiveHigh(record);
  }
  return true;
}
bool boardOutputActiveHigh(uint8_t channel) { return configuredOutputActiveHigh(channel); } // Share the configured output polarity with the Controls relay rows.

static uint8_t tca9554OutputLatch = 0;
static bool tca9554Online = false; // Keep expander communication validity separate from output command state.
static uint32_t tca9554LastRetryMs = 0;

static uint32_t fanStartedMs = 0; // Start the minimum cooling run at confirmed relay pickup.
static uint32_t localIoLastServiceMs = 0;
static constexpr uint32_t DIGITAL_INPUT_SAMPLE_MS = 50;
static constexpr uint32_t OUTPUT_READBACK_SAMPLE_MS = 100;
static constexpr uint32_t FAN_POLICY_SAMPLE_MS = 1000;
static uint32_t outputReadbackLastSampleMs = 0;
static uint32_t fanPolicyLastServiceMs = 0;
static bool renogyCandidate = false;
static uint8_t renogyCandidateSamples = 0;
static bool generatorCandidate = false;
static uint8_t generatorCandidateSamples = 0;

bool validIoAssignmentChannels(const ControllerConfiguration &configuration) {
  if (!configuration.validTransferMap()) return false; // Reject invalid transfer dependencies before driving any channel.
  const uint8_t outputs[] = {configuration.transfer.inverter, configuration.transfer.linePower, configuration.inverterOutputChannel, configuration.atsTransferAssistOutputChannel,
    configuration.acChargerOutputChannel, configuration.camperDcMasterOutputChannel, configuration.fanOutputChannel,
    configuration.renogyOutputChannel, configuration.generatorOutputChannel, configuration.spareOutputChannel, configuration.furnace.outputChannel}; // Count every furnace assignment against the same eight physical outputs.
  const uint8_t inputs[] = {configuration.aAcPresentInputChannel, configuration.bAcPresentInputChannel,
    configuration.atsPositionAInputChannel, configuration.atsPositionBInputChannel, configuration.vehiclePowerAvailableInputChannel,
    configuration.generatorRunningInputChannel, configuration.spareInput1Channel, configuration.spareInput2Channel,
    configuration.camperAcPresentInputChannel};
  for (size_t i = 0; i < sizeof(outputs); ++i) {
    if (outputs[i] > 8) return false;
    for (size_t j = i + 1; j < sizeof(outputs); ++j) if (outputs[i] && outputs[i] == outputs[j]) return false;
  }
  for (size_t i = 0; i < sizeof(inputs); ++i) {
    if (inputs[i] > 8) return false;
    for (size_t j = i + 1; j < sizeof(inputs); ++j) if (inputs[i] && inputs[i] == inputs[j]) return false;
  }
  return registeredDeviceIoCompatible(configuration); // Include every configured external-device assignment.
}

struct TransferTrace { // Capture observations only, with no dependency from control policy back to diagnostics.
  enum Kind : uint8_t { RAW, QUALIFIED, REQUEST, CONFIRMED, FAILED }; // Distinguish the driver from the downstream contacts.
  struct Entry { // Retain a fixed allocation and no strings in the control loop.
    uint64_t atUs; // Use controller uptime across the 32-bit micros rollover.
    uint32_t gapUs; // Bound a sampled edge by the actual interval between observations.
    uint8_t kind, active, known; // Keep unknown readings separate from an open indication.
  }; // One event requires at most sixteen bytes.
  static constexpr uint8_t capacity = 32; // Keep enough events for a complete exchange including contact chatter.
  Entry entries[capacity]{}; // Overwrite oldest observations without storage operations.
  uint64_t lastUs[2]{}; // Track raw observations and filtered samples independently.
  uint32_t maxGapUs[2]{}; // A long gap can hide movement even if no edge is seen.
  uint8_t lastActive[2]{}, lastKnown[2]{}; // Suppress repeated unchanged readings.
  uint32_t lost = 0; // Report how many early events have been overwritten.
  uint8_t head = 0, count = 0; // Track the next write and number of valid entries.
  void add(Kind kind, uint8_t active, uint8_t known, uint64_t now) { // No allocation, logging or network work.
    uint32_t gap = 0; // Driver events are timestamped directly.
    if (kind <= QUALIFIED) { // Update sampling bounds even when the inputs are unchanged.
      const bool first = !lastUs[kind]; // An initial state has no preceding observation.
      const uint64_t elapsed = first ? 0 : now - lastUs[kind]; // Preserve realistic control stalls.
      gap = elapsed > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(elapsed); // Saturate exceptionally long gaps.
      lastUs[kind] = now; // Start the next sample interval.
      if (gap > maxGapUs[kind]) maxGapUs[kind] = gap; // Make missed short transitions detectable as a limitation.
      active &= known; // Ignore stale values when a role becomes unknown.
      if (!first && active == lastActive[kind] && known == lastKnown[kind]) return; // Keep only changes.
      lastActive[kind] = active; lastKnown[kind] = known; // Remember both state and validity.
    } // The command path always records an attempt, even for another release.
    entries[head] = {now, gap, kind, active, known}; // Preserve the observation in time order.
    head = (head + 1U) % capacity; // Wrap only the bounded event index.
    if (count < capacity) ++count; else ++lost; // Disclose incomplete history after wrap.
  } // End of capture.
}; // Keep transfer evidence separate from operating state.
static bool lineRetainedAtBoot = false; // Record an observed handover separately from a later normal pickup.
static TransferTrace transferTrace; // Local I/O and the existing state lock own access.
static void resetTransferTrace() { transferTrace = TransferTrace{}; } // Do not compare readings across wiring changes.
static void observeTransferInputs(bool qualified) { // Sample independently of the slower control qualification window.
  if (!controllerConfig.transfer.dual()) return; // Leave other transfer designs untouched.
  const auto &c = controllerConfig; // Resolve each role from the current wiring.
  const uint8_t channels[] = {c.aAcPresentInputChannel,c.bAcPresentInputChannel,c.camperAcPresentInputChannel,c.atsPositionAInputChannel,c.atsPositionBInputChannel}; // Fixed role order, configurable pins.
  const bool low[] = {c.aAcPresentInputActiveLow,c.bAcPresentInputActiveLow,c.camperAcPresentInputActiveLow,c.atsPositionAInputActiveLow,c.atsPositionBInputActiveLow}; // Convert input levels to active indications.
  uint8_t active = 0, known = 0; // Missing channels are never treated as open evidence.
  for (uint8_t i = 0; i < 5; ++i) { // Limit the sample to transfer-related indications.
    const uint8_t channel = channels[i]; // Use the assigned board channel.
    if (!channel || channel > 8) continue; // Avoid any out-of-range access during configuration changes.
    if (qualified && (!localIoState.inputDebouncedKnown[channel-1] || localIoState.inputStableSamples[channel-1] < 3)) continue; // Report pending debounce as unknown.
    const bool high = qualified ? localIoState.inputDebouncedHigh[channel-1] : digitalRead(PinMap::inputGpio(channel)) == HIGH; // Never modify a control input.
    known |= 1U << i; // This role has a sample.
    if (high != low[i]) active |= 1U << i; // Normalize active-high and active-low wiring.
  } // All selected pins use their existing input mode.
  atsState.pair.inputs.observe(qualified, active, known); // Carry short observed changes into the next control decision.
  transferTrace.add(qualified ? TransferTrace::QUALIFIED : TransferTrace::RAW, active, known, esp_timer_get_time()); // Timestamp on the board, before network transfer.
} // No actuation or delay.
static void recordPairWrite(AtsSource source, uint8_t kind) { // Keep the request and driver-readback timestamps separate.
  const uint8_t mask = source == AtsSource::INVERTER ? 1 : source == AtsSource::LINE_POWER ? 2 : 0; // Identify the requested pair independent of relay numbering.
  transferTrace.add(static_cast<TransferTrace::Kind>(kind), mask, 3, esp_timer_get_time()); // Record the requested target even on failure.
} // This observation cannot grant permission.

static String transferTimingJson() { // Assemble the bounded record only when explicitly requested.
  const auto &t = transferTrace; // The normal task state lock keeps records stable during formatting.
  static const char *names[] = {"raw","qualified","requested","driver_confirmed","driver_failed"}; // Driver confirmation is not contactor feedback.
  String text; // No per-sample formatting on the control path.
  if (!text.reserve(256 + 158 * t.count)) return String("null"); // Do not return partial records when allocation fails.
  text = "{\"dual\":"; text += controllerConfig.transfer.dual() ? "true" : "false"; // Distinguish a missing installation from an empty record.
  text += ",\"line_retained_at_boot\":"; text += lineRetainedAtBoot ? "true" : "false"; // Never infer uninterrupted voltage from a retained driver.
  text += ",\"overwritten\":"; text += t.lost; // Report the event count displaced from the ring.
  text += ",\"raw_max_gap_us\":"; text += t.maxGapUs[0]; // Expose scheduling stalls without guessing the sampling rate.
  text += ",\"qualified_max_gap_us\":"; text += t.maxGapUs[1]; // Preserve the independent debounce cadence.
  text += ",\"events\":["; // Oldest first, including the initial levels if retained.
  for (uint8_t i = 0; i < t.count; ++i) { // Limit the response even after prolonged chatter.
    const auto &e = t.entries[(t.head + TransferTrace::capacity - t.count + i) % TransferTrace::capacity]; // Recover chronological order after wrap.
    if (i) text += ','; // Separate adjacent events.
    text += "{\"at_us\":"; text += String(e.atUs); // Monotonic time since controller boot.
    text += ",\"event\":\""; text += names[e.kind]; text += '"'; // Identify the observation boundary.
    if (e.kind <= TransferTrace::QUALIFIED) { // Name all five indications rather than exposing a bit mask.
      text += ",\"gap_us\":"; text += e.gapUs; // A transition may have happened anywhere in this interval.
      static const char *roles[] = {"inverter","line_power","output","inverter_contact","line_power_contact"}; // Match the input sampler order.
      for (uint8_t j = 0; j < 5; ++j) { // Unknown includes an input that is still settling.
        text += ",\""; text += roles[j]; text += "\":"; // Preserve every field in each observation.
        text += !(e.known & (1U << j)) ? "null" : (e.active & (1U << j)) ? "1" : "0"; // Encode unknown independently from inactive.
      } // End of the input snapshot.
    } else { // A failed driver transaction reports its intended target only.
      text += ",\"target\":\""; text += e.active == 1 ? "inverter" : e.active == 2 ? "line_power" : "off"; text += '"'; // Neither source is requested for release.
    } // End of observation-specific data.
    text += '}'; // Finish the event.
  } // End of retained events.
  text += "]}"; return text; // Return a read-only report to the existing health handler.
} // No commands, I/O bus transactions or disk operations.

void resetLocalIoInputEvidence() {
  resetTransferTrace(); // Do not combine observations across new input assignments.
  atsState.pair.inputs = {}; // Require new levels and qualification after reassignment.
  renogyCandidateSamples = generatorCandidateSamples = 0;
  localIoState.vehiclePowerAvailableKnown = localIoState.generatorRunningKnown = false;
  localIoState.inputDebouncedKnown.fill(false); localIoState.inputStableSamples.fill(0);
  localIoState.aAcPresentKnown = false;
  localIoState.bAcPresentKnown = false;
  localIoState.atsPositionBKnown = false;
  localIoState.atsPositionAKnown = false;
  localIoState.camperAcPresentKnown = false;
  localIoState.camperAcPresentSampleMs = 0;
  generatorState.runningKnown = false; // The previous input binding is no longer current generator evidence.
  localIoState.vehiclePowerSampleMs = localIoState.generatorSampleMs = localIoState.aAcPresentSampleMs = 0;
  localIoState.bAcPresentSampleMs = localIoState.atsPositionBSampleMs = localIoState.atsPositionASampleMs = 0;
}

static bool tca9554WriteRegister(uint8_t reg, uint8_t value) { // Write one register without blocking on a missing expander.
  Wire.beginTransmission(PinMap::TCA9554_ADDRESS); // Select the onboard TCA9554 at its fixed seven-bit address.
  Wire.write(reg); // Select the register that will receive the value.
  Wire.write(value); // Send the requested register value to the expander.
  const bool acknowledged = Wire.endTransmission() == 0; // Treat an I2C acknowledgement as communication proof.
  if (!acknowledged) tca9554Online = false; // Invalidate output control when the expander stops acknowledging.
  return acknowledged; // Return the transport result to the caller.
}

static bool tca9554ReadRegister(uint8_t reg, uint8_t &value) { // Read one register and reject short I2C responses.
  Wire.beginTransmission(PinMap::TCA9554_ADDRESS); // Select the onboard TCA9554 at its fixed seven-bit address.
  Wire.write(reg); // Select the register that will be read.
  if (Wire.endTransmission(false) != 0) { tca9554Online = false; return false; } // Stop safely when the register pointer was not accepted.
  if (Wire.requestFrom(static_cast<int>(PinMap::TCA9554_ADDRESS), 1) != 1) { tca9554Online = false; return false; } // Reject a missing register byte.
  const int received = Wire.read(); // Read the one returned register byte.
  if (received < 0) { tca9554Online = false; return false; } // Reject an invalid read result.
  value = static_cast<uint8_t>(received); // Store the returned register byte for the caller.
  return true; // Return a valid register result to the caller.
}

static bool initializeTca9554() { // Boot and bus recovery use the same readback sequence.
  tca9554Online = false; // No individual register response can establish output readiness.
  localIoState.relaySampleMs = 0; // Discard evidence from the previous session.
  localIoState.outputLatchKnown = localIoState.outputPinsKnown = false; // Publish only a complete observation.
  tca9554OutputLatch = 0; // Start from the inactive value for active-high loads.
  for (uint8_t channel = 1; channel <= 8; ++channel) { // Account for every configured output polarity.
    const bool inactiveHigh = !configuredOutputActiveHigh(channel); // Active-low devices require a high electrical level at rest.
    localIoState.outputRequestedHigh[channel - 1] = inactiveHigh; // Record intended levels separately from readback.
    if (inactiveHigh) tca9554OutputLatch |= 1U << (channel - 1); // Assemble one write for the full bank.
  } // End inactive level selection.
  uint8_t latch = 0, direction = 0, pins = 0; // Keep all evidence local until every register agrees.
  if (!tca9554WriteRegister(TCA9554_OUTPUT_REGISTER, tca9554OutputLatch) || // Program the latch before enabling any new output.
      !tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latch) || latch != tca9554OutputLatch) return false; // Leave direction untouched on missing or incorrect readback.
  if (!tca9554WriteRegister(TCA9554_CONFIG_REGISTER, 0x00) || // All eight pins drive relay inputs on this board.
      !tca9554ReadRegister(TCA9554_CONFIG_REGISTER, direction) || direction != 0 || // A responding input pin is not a configured output.
      !tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latch) || latch != tca9554OutputLatch || // Detect a changed latch across the direction write.
      !tca9554ReadRegister(TCA9554_INPUT_REGISTER, pins) || pins != latch) return false; // Verify pin levels independently of the stored command.
  for (uint8_t index = 0; index < 8; ++index) { // Publish the coherent startup sample.
    localIoState.outputLatchHigh[index] = (latch >> index) & 1U; // Stored output command.
    localIoState.outputPinHigh[index] = (pins >> index) & 1U; // Pin level, independent of mechanical contact position.
  } // End startup readback.
  localIoState.outputLatchKnown = localIoState.outputPinsKnown = true; // Both fields describe this initialization.
  localIoState.relaySampleMs = millis(); // Age the sample from the final register read.
  tca9554Online = true; // Only a fully verified initialization can restore readiness.
  return true; // The controller can now evaluate the ordinary equipment requests.
}

bool boardOutputExpanderOnline() { // Report whether the onboard TCA9554 currently responds.
  return tca9554Online; // Require a verified setup and no later transport or paired-output error.
}

bool writeContactorPair(AtsSource selected) { // Automatic changeover owns only contactors currently in Auto.
  const auto &pair = controllerConfig.transfer; // Use only the active, validated pair.
  if (!pair.dual() || !pair.valid() || selected == AtsSource::AUTO) return false; // Never map an unresolved request to a physical command.
  const uint8_t a = 1U << (pair.inverter - 1), b = 1U << (pair.linePower - 1); // Convert the two validated channels to bit positions.
  const uint8_t held = (boardOutputMode(pair.inverter) ? a : 0) | (boardOutputMode(pair.linePower) ? b : 0); // Preserve either independent supervised selection.
  const uint8_t mask = (a | b) & ~held; // A stop or configuration reload may release only the automatic side.
  if (!mask || (held && selected != AtsSource::OFF)) return false; // Keep automatic pickup paired and interlocked.
  const uint8_t target = selected == AtsSource::INVERTER ? a : selected == AtsSource::LINE_POWER ? b : 0; // There is no both-on value.
  if (target && (!installedTransferTiming.valid() || selected != atsState.pair.command || atsState.pair.step != ContactorSequence::Step::PICKUP)) return false; // Only a qualified transition may energize a coil.
  if (target && (!tca9554Online || !validIoAssignmentChannels(controllerConfig) || // Never close on an invalid map.
      (tca9554OutputLatch & mask))) return false; // A direct reversal is prohibited independently of the sequencer.
  const uint8_t next = (tca9554OutputLatch & ~mask) | target; // Preserve unrelated requested loads.
  if (mask & a) localIoState.outputRequestedHigh[pair.inverter - 1] = target == a; // Leave a held inverter request unchanged.
  if (mask & b) localIoState.outputRequestedHigh[pair.linePower - 1] = target == b; // Leave a held Line Power request unchanged.
  localIoState.relaySampleMs = 0; // Prevent evidence from the previous command from proving this one.
  recordPairWrite(selected, TransferTrace::REQUEST); // Time the request just before the existing bus operation.
  if (!target) tca9554OutputLatch = next; // Never replay a withdrawn pickup via a later unrelated bank write, even if this release fails.
  if (!tca9554WriteRegister(TCA9554_OUTPUT_REGISTER, next)) { // Distinguish a failed transaction from physical failure.
    recordPairWrite(selected, TransferTrace::FAILED); // Preserve the target attempted.
    return false; // Never treat a write failure as a release.
  } // Proceed only to the original readback.
  tca9554OutputLatch = next; // Retain command intent for unrelated relay updates.
  uint8_t latch = 0, pins = 0; // Verify the expander rather than treating a write as mechanical proof.
  if (!tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latch) || !tca9554ReadRegister(TCA9554_INPUT_REGISTER, pins) || // Require both electrical readbacks.
      (latch & mask) != target || (pins & mask) != target) { // Either discrepancy prevents confirmation.
    recordPairWrite(selected, TransferTrace::FAILED); // The board did not prove the commanded state.
    tca9554Online = false; return false; // Preserve the original recovery path.
  } // Only a matching latch and pins qualify as driver confirmation.
  recordPairWrite(selected, TransferTrace::CONFIRMED); // This excludes mechanical travel and feedback delay.
  for (uint8_t i = 0; i < 8; ++i) { // Keep the shared evidence snapshot consistent across the full bank.
    localIoState.outputLatchHigh[i] = (latch >> i) & 1U; // Record what the latch actually retained.
    localIoState.outputPinHigh[i] = (pins >> i) & 1U; // Record electrical output, independent of DI position.
  } // End readback copy.
  localIoState.outputLatchKnown = localIoState.outputPinsKnown = true; // Both reads succeeded.
  localIoState.relaySampleMs = millis(); // Age this sample independently of the debounced position signals.
  return true; // Mechanical proof still belongs to the transfer sequence.
} // End paired output transaction.

static bool writeRelayLatch(uint8_t channel, bool physicalHigh) {
  if (controllerConfig.transfer.design == TransferDesign::UNCONFIRMED || controllerConfig.transfer.owns(channel)) return false; // Auto writes still protect the paired transfer outputs.
  if (channel < 1 || channel > 8) return false; // Reject a channel outside DO1-DO8.
  if (!tca9554Online) { // No incidental write can establish board readiness.
    if (physicalHigh == configuredOutputActiveHigh(channel)) return false; // Reject a new load until initialization passes.
    const auto &pair = controllerConfig.transfer; // A stop for another load must never repeat a stale pickup.
    if (pair.dual() && (!pair.valid() || (tca9554OutputLatch & ((1U << (pair.inverter - 1)) | (1U << (pair.linePower - 1)))))) return false; // The paired writer must release first.
  } // An inactive single-channel command may still proceed after paired release.
  if (channel == controllerConfig.acChargerOutputChannel && physicalHigh == controllerConfig.acChargerOutputActiveHigh && // Gate even an indirect request in the final driver.
      (!acChargerSourcePermitted() || !acChargerBatteryPermitted() || !acChargerCapacityPermitted() || !lineChargerRatingPermitted())) return false; // Never inhibit an off command.
  const auto &currentLimit=controllerConfig.chargeCurrentLimit; // Apply the selected scope at the final relay write.
  if (currentLimit.adaptive() || (currentLimit.configured&&currentLimit.overrideManual)) { // A raw manual start cannot bypass a supervised limit.
    for (const auto &device:modularDevices) { // Match the current assignment instead of assuming a relay number.
      uint8_t input=0,output=0; // Read the current supply input and output mapping together.
      if (!device.enabled || (strcmp(device.type,"AC Charger")&&strcmp(device.type,"Renogy")) || !localDeviceChannels(device,input,output) || output!=channel || physicalHigh!=localDeviceOutputActiveHigh(device)) continue; // A stop or an unrelated load is never suppressed.
      if (!adaptiveChargerAllowed(channel)||!acChargerBatteryPermitted()) return false; // Cancel an expired or unbudgeted charger start.
      const bool known=input && input<=8 && localIoState.inputDebouncedKnown[input-1]; // Validate the actual assigned input before indexing it.
      if (!strcmp(device.type,"AC Charger") ? (!acChargerSourcePermitted() || !acChargerCapacityPermitted()) : !relayOverrides.vehicleEnable(output,known,known && localIoState.inputDebouncedHigh[input-1]!=localDeviceInputActiveLow(device))) return false; // Match the scheduler at the physical write, including all prior current checks.
    } // End the registry check.
  } // Remaining output handling is unchanged.
  if (channel==controllerConfig.acChargerOutputChannel && physicalHigh!=controllerConfig.acChargerOutputActiveHigh && localIoState.outputRequestedHigh[channel-1]!=physicalHigh) linePowerControl.stoppedAt(millis()); // Prevent an immediate restart between two control passes.
  localIoState.outputRequestedHigh[channel - 1] = physicalHigh; // Preserve the requested electrical state before attempting the transaction.
  const uint8_t mask = static_cast<uint8_t>(1U << (channel - 1)); // Convert one-based channel numbering to a TCA9554 bit.
  const uint8_t nextLatch = physicalHigh ? static_cast<uint8_t>(tca9554OutputLatch | mask) : static_cast<uint8_t>(tca9554OutputLatch & ~mask); // Build the next complete latch without disturbing other outputs.
  if (!tca9554WriteRegister(TCA9554_OUTPUT_REGISTER, nextLatch)) return false; // Leave the previous state in memory after a failed write.
  tca9554OutputLatch = nextLatch; // Retain the command that the expander acknowledged.
  for (size_t index = 0; index < 8; ++index) localIoState.outputLatchHigh[index] = (nextLatch & (1U << index)) != 0; // Publish every acknowledged latch bit.
  localIoState.outputLatchKnown = true; // Mark the bank-wide latch sample current after acknowledgement.
  return true; // Report that the output command reached the TCA9554.
}

static bool writeManualRelayLatch(uint8_t channel, bool enabled, bool activeHigh) { // Manual sends one logical output level straight to its assigned expander bit.
  if (channel < 1 || channel > 8 || !boardOutputExpanderOnline()) return false; // A relay command still needs its actual controller connection.
  const bool physicalHigh = enabled == activeHigh; // Convert the selected relay level using the configured terminal polarity.
  const uint8_t mask = static_cast<uint8_t>(1U << (channel - 1)); // Address exactly one output and preserve all other relay bits.
  const uint8_t nextLatch = physicalHigh ? static_cast<uint8_t>(tca9554OutputLatch | mask) : static_cast<uint8_t>(tca9554OutputLatch & ~mask); // Build the direct output level.
  localIoState.outputRequestedHigh[channel - 1] = physicalHigh; // Publish the manual command separately from its readback.
  if (!tca9554WriteRegister(TCA9554_OUTPUT_REGISTER, nextLatch)) return false; // Report a failed board write without routing through Auto.
  uint8_t latch = 0, pins = 0; // Read the expander and terminal immediately after the direct command.
  if (!tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latch) || !tca9554ReadRegister(TCA9554_INPUT_REGISTER, pins) || (latch & mask) != (physicalHigh ? mask : 0) || (pins & mask) != (physicalHigh ? mask : 0)) { // Keep failed electrical readback visible.
    tca9554Online = false; // A failed output readback marks the driver unavailable until normal recovery succeeds.
    localIoState.outputLatchKnown = localIoState.outputPinsKnown = false; // Do not paint an unconfirmed command as physical output.
    return false; // The caller reports an unconfirmed relay.
  } // End physical readback check.
  tca9554OutputLatch = latch; // Keep the bank shadow aligned with the board.
  for (uint8_t index = 0; index < 8; ++index) { localIoState.outputLatchHigh[index] = (latch & (1U << index)) != 0; localIoState.outputPinHigh[index] = (pins & (1U << index)) != 0; } // Refresh all output readbacks without changing other relays.
  localIoState.outputLatchKnown = localIoState.outputPinsKnown = true; // Both independent reads succeeded.
  localIoState.relaySampleMs = millis(); // Timestamp the new physical evidence.
  return true; // Only a matching pin confirms the direct manual output.
} // End direct manual relay write.

bool writeBoardOutput(uint8_t channel, bool enabled, bool activeHigh) { // Equipment requests use this path, separate from the eight direct switches.
  if (channel < 1 || channel > 8 || boardOutputMode(channel)) return false; // A held relay takes no writes from Auto, even at the same level.
  if (!validIoAssignmentChannels(controllerConfig)) return false; // Preserve assignment checks for automatic operation.
  return writeRelayLatch(channel, enabled == activeHigh); // Convert the requested state once for the configured wiring.
} // End equipment output control.

static bool relayHasAutomaticOwner(uint8_t channel) { // Detect a configured policy before handing an unassigned relay back.
  const auto &c = controllerConfig; // Use the live saved wiring map and device registry.
  if (c.transfer.owns(channel) || channel == c.inverterOutputChannel || channel == c.acChargerOutputChannel || channel == c.camperDcMasterOutputChannel || channel == c.fanOutputChannel || channel == c.renogyOutputChannel || channel == c.generatorOutputChannel || channel == c.atsTransferAssistOutputChannel || channel == c.furnace.outputChannel || channel == c.surplusHeatingChannel) return true; // A spare label alone has no policy to turn the terminal back off.
  for (const auto &device : modularDevices) { uint8_t input = 0, output = 0; if (device.used && device.enabled && localDeviceChannels(device, input, output) && output == channel) return true; } // A configured modular device also resumes its own automatic control.
  return false; // An unused terminal returns to its inactive level.
} // End automatic owner lookup.

bool readBoardOutput(uint8_t channel, bool &level) { // Read one TCA9554 output latch bit for command verification.
  if (channel < 1 || channel > 8) return false; // Reject a channel outside DO1-DO8.
  uint8_t latch = 0;
  if (!tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latch)) return false; // Reject stale or missing output-latch data.
  if (tca9554Online && !controllerConfig.transfer.dual()) tca9554OutputLatch = latch; // Never propagate an unexpected contactor readback into the command bank. // Keep the local shadow synchronized with the board.
  level = (latch & static_cast<uint8_t>(1U << (channel - 1))) != 0; // Extract the requested one-based channel bit.
  return true; // Report that the requested latch bit is known.
}

bool setBoardOutputMode(uint8_t channel, int8_t mode, String &message) {
  if (channel < 1 || channel > 8 || mode < -1 || mode > 1) { message = "Choose output 1 through 8 and On, Off or Auto"; return false; }
  if (mode && !boardOutputExpanderOnline()) { message = "Relay controller is unavailable"; return false; } // Returning to Auto must also work during a bus outage.
  const int8_t previous = boardOutputModes[channel-1]; // A failed switch action cannot establish a new selection.
  boardOutputModes[channel-1] = 0; // Drop the old selection before any release attempt, even if the board is offline.
  const bool activeHigh = configuredOutputActiveHigh(channel); // One relay's saved wiring determines which electrical level means On.
  const bool desiredLogical = mode > 0; // Auto leaves unused outputs inactive.
  const bool releaseOnly = !mode && relayHasAutomaticOwner(channel) && channel != controllerConfig.generatorOutputChannel; // A generator with no remaining request must also drop its manual start signal.
  const bool wrote = releaseOnly || writeManualRelayLatch(channel, desiredLogical, activeHigh); // A scheduled output resumes on its next control pass.
  bool readback = false; // A missing reading never establishes that an output is off.
  const bool matched = wrote && boardOutputExpanderOnline() && readBoardOutput(channel, readback) && (releaseOnly || readback == (desiredLogical == activeHigh)); // Confirm physical state separately from software ownership.
  if (mode && !matched) { boardOutputModes[channel-1] = previous; message = "Could not confirm the relay position."; return false; } // Only a failed On or Off can keep an existing page selection.
  boardOutputModes[channel-1] = mode; // Never restore an expired request when a release cannot be read back.
  if (!matched) { // The next verified board initialization starts at the inactive levels.
    localIoState.outputLatchKnown = localIoState.outputPinsKnown = false; // Do not present a pre-outage sample as current.
    localIoState.relaySampleMs = 0; // Expire all consumers of the shared sample immediately.
  } // Auto ownership does not establish physical release.
  if (channel == controllerConfig.generatorOutputChannel) {
    generatorState.manualRequest = generatorState.automaticRequest = false;
    generatorState.pulseActive = false; // Stop a sequenced pulse when the raw relay row takes ownership.
    generatorState.commandOn = mode ? (desiredLogical == true) : false;
    generatorState.phase = mode ? GeneratorPhase::MANUAL : GeneratorPhase::OFF;
    generatorState.commandSinceMs = millis(); generatorState.runningSinceMs = 0;
    generatorState.runtimeMs = 0;
    strlcpy(generatorState.reason, mode ? "Relay selected manually in Output status" : "Relay returned to automatic generator control", sizeof(generatorState.reason));
  }
  if (channel == controllerConfig.fanOutputChannel) {
    const bool wasOn = localIoState.fanPinKnown && localIoState.fanCommandOn; // Preserve verified runtime through handover.
    localIoState.fanCommandOn = matched && readback == controllerConfig.fanOutputActiveHigh; // Use a confirmed latch only.
    localIoState.fanMismatch = false; // The raw owner just confirmed the latch.
    localIoState.fanPinKnown = matched; // A failed read remains unknown after returning to Auto.
    if (localIoState.fanCommandOn && !wasOn) fanStartedMs = millis(); // Start only on a verified rising edge.
  }
  if (channel == controllerConfig.surplusHeatingChannel) {
    solarAutomationState.surplusHeatingCommandOn = mode > 0; // Report the physical row selection independently of heat demand.
    solarAutomationState.surplusHeatingChannelKnown = matched; // Preserve an unknown reading until board recovery.
  }
  if (!matched) { message = "Auto selected. Relay reading unavailable."; logEvent("warning", "relay_control", String("RO") + channel + " " + message); return false; } // Record a failed physical check separately from the completed handback.
  message = String("RO") + channel + (mode > 0 ? " output on" : mode < 0 ? " output off" : " returned to Auto"); // Describe the commanded terminal without claiming attached equipment operation.
  logEvent("info", "relay_control", message);
  return true;
}

static void writeFanCommand(bool enabled) { // Set the cabinet-fan driver through its configured channel.
  const bool previousKnown = localIoState.fanPinKnown;
  const bool previousEnabled = localIoState.fanCommandOn;
  if (!controllerConfig.fanOutputChannel) { localIoState.fanPinKnown = false; localIoState.fanCommandOn = false; return; }
  if (boardOutputMode(controllerConfig.fanOutputChannel)) {
    bool high = false; localIoState.fanPinKnown = readBoardOutput(controllerConfig.fanOutputChannel, high);
    localIoState.fanCommandOn = localIoState.fanPinKnown && (high == controllerConfig.fanOutputActiveHigh);
    return; // Output status owns this channel until Auto is selected.
  }
  const bool physicalHigh = enabled == controllerConfig.fanOutputActiveHigh; // Convert the logical fan request to the configured output polarity.
  const bool wrote = writeBoardOutput(controllerConfig.fanOutputChannel, enabled, controllerConfig.fanOutputActiveHigh); // Send the command through the isolated output expander.
  bool readbackHigh = false;
  const bool read = readBoardOutput(controllerConfig.fanOutputChannel, readbackHigh); // Read the TCA9554 latch to verify only the board command.
  localIoState.fanPinKnown = wrote && read && readbackHigh == physicalHigh; // Mark command validity without claiming fan-load feedback.
  localIoState.fanMismatch = read && readbackHigh != physicalHigh; // Keep an explicit mismatch separate from an unreadable expander.
  if (localIoState.fanPinKnown && enabled && (!previousKnown || !previousEnabled)) fanStartedMs = millis(); // Track minimum fan runtime after a verified command.
  localIoState.fanCommandOn = enabled; // Retain the logical fan command for the UI and safety logic.
  if (localIoState.fanPinKnown && (!previousKnown || previousEnabled != enabled))
    logEvent("info", "cabinet_fan", enabled ? "Cabinet Fan ON" : "Cabinet Fan OFF");
}

// Inspect the powered expander before any write. A reset expander is an input bank and cannot qualify.
static bool readRunningRelayBank(uint8_t &latch) { // Check the complete bank because every TCA9554 write replaces all eight bits.
  uint8_t direction = 0xff, polarity = 0xff, pins = 0; // Fail closed if any of the four register reads fails.
  return tca9554ReadRegister(TCA9554_CONFIG_REGISTER, direction) && direction == 0 && // Never drive a bank which lost its output configuration.
         tca9554ReadRegister(TCA9554_POLARITY_REGISTER, polarity) && polarity == 0 && // Exclude inverted input register reads.
         tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latch) && // Establish actual latch state rather than using a saved command.
         tca9554ReadRegister(TCA9554_INPUT_REGISTER, pins) && pins == latch; // Require every physical relay pin to agree.
} // A read alone never enables an output.

static bool retainConnectedLinePower() { // Enter only at boot, before publishing the controller or starting any device task.
  const auto &wiring = controllerConfig.transfer; // Use the installed contactor channels, not fixed output numbers.
  auto &pair = atsState.pair; // The transfer owner continues supervising the existing connection.
  if (!wiring.dual() || wiring.keepOffOnRestart || !validIoAssignmentChannels(controllerConfig) || // Respect saved Off, legacy hardware and conflicting assignments.
      !installedTransferTiming.valid() || boardOutputMode(wiring.inverter) || boardOutputMode(wiring.linePower)) return false; // Preserve source ownership and limits.
  const uint8_t line = 1U << (wiring.linePower - 1), other = 1U << (wiring.inverter - 1); // Both managed contactor coils are active high.
  uint8_t bank = 0; // No output register has been written at this point.
  if (!readRunningRelayBank(bank) || (bank & (line | other)) != line) return false; // Never start a stopped contactor or adopt an inverter without fresh battery permission.
  const uint32_t start = millis(); // Bound the entire observation window by the normal feedback freshness limit.
  for (uint8_t pass = 0; pass < 3; ++pass) { // Apply the ordinary three-sample debounce before touching any relay.
    if (pass) delay(DIGITAL_INPUT_SAMPLE_MS + 1UL); // Space startup readings by the normal input period.
    observeTransferInputs(false); // Sample all five roles with their configured polarity.
    if (!sampleLocalDigitalInputs()) return false; // A missed sample cannot qualify a warm supply.
    if (pass == 0) pair.inputs.take(); // Discard only the initial unknown-to-known transition before comparison.
  } // No unqualified role can pass the following comparison.
  observeTransferInputs(true); // Qualify the mapped inputs through their ordinary debounce filters.
  constexpr uint8_t supply = 0x02 | 0x04 | 0x10, contactsAndSupply = supply | 0x08; // Require Line Power, camper AC and B closed, with A open. Either inverter availability is valid.
  if (pair.inputs.take() || (pair.inputs.stable & contactsAndSupply) != supply) return false; // Reject chatter, missing roles and contradictions.
  uint8_t keep = line; // Reset every other output to its configured inactive level, including the cord charger.
  for (uint8_t channel = 1; channel <= 8; ++channel) { // Include active-low outputs on custom installations.
    if (!configuredOutputActiveHigh(channel)) keep |= 1U << (channel - 1); // Never infer polarity from the existing latch value.
  } // Only the already closed Line Power contactor may remain logically active.
  uint8_t finalBank = 0; // Require stable hardware immediately before any unrelated output changes.
  if (!readRunningRelayBank(finalBank) || finalBank != bank || millis() - start > 350UL) return false; // Reject reset, delayed or changing readback.
  observeTransferInputs(false); // Recheck raw inputs after the final bus transaction.
  if (!pair.inputs.ready()) return false; // Never preserve a changing source or contact.
  if (bank != keep && !tca9554WriteRegister(TCA9554_OUTPUT_REGISTER, keep)) return false; // No write at all if other outputs were already inactive.
  if (!readRunningRelayBank(finalBank) || finalBank != keep || millis() - start > 350UL) return false; // Keep the contactor bit high throughout or use the released start.
  observeTransferInputs(false); // Catch an input change during the register update.
  if (!pair.inputs.ready()) return false; // Let cold initialization recheck uncertain positions.
  tca9554OutputLatch = keep; // Future non-transfer writes must preserve the observed contactor command.
  for (uint8_t i = 0; i < 8; ++i) { // Seed the normal I/O model only after full pin and latch verification.
    const bool high = (keep & (1U << i)) != 0; // Reflect physical levels including inverted non-transfer channels.
    localIoState.outputRequestedHigh[i] = localIoState.outputLatchHigh[i] = localIoState.outputPinHigh[i] = high; // All three values agreed above.
  } // Do not reuse any pre-restart readback timestamps.
  localIoState.outputLatchKnown = localIoState.outputPinsKnown = true; // Publish fresh bank validity to the normal relay owner.
  localIoState.relaySampleMs = millis(); // Bound readback age from this boot.
  localIoLastServiceMs = millis() - DIGITAL_INPUT_SAMPLE_MS; // Require fresh role publication on the first control pass.
  pair.request = AtsSource::AUTO; // Preserve the same restart policy as the released start, never a manual override.
  pair.confirmed = pair.command = AtsSource::LINE_POWER; // The live B contact is already closed. Do not enter pickup.
  pair.enter(ContactorSequence::Step::SUPPLY, millis(), "Line Power retained"); // The next normal pass supervises loss and output feedback.
  atsState.confirmedSource = pair.confirmed; // Keep the shared status model aligned with the verified source.
  atsState.phase = AtsPhase::CONFIRMED; // No source transition was requested.
  atsState.outputAcValid = true; atsState.outputSampleMs = millis(); // The camper AC input passed the same debounce check as the contacts.
  strlcpy(atsState.reason, pair.reason, sizeof(atsState.reason)); // Report the observed state before ordinary control takes over.
  return true; // A warm start did not energize a contactor.
} // Reconfiguration and bus recovery always use the released startup path.

bool beginLocalIo(bool softwareRestart) { // Initialize the Waveshare I2C bus and isolated inputs.
  Wire.begin(PinMap::I2C_SDA, PinMap::I2C_SCL, 100000); // Share the commissioned bus with the RTC.
  for (uint8_t channel = 1; channel <= 8; ++channel) pinMode(PinMap::inputGpio(channel), INPUT_PULLUP); // Read contact and voltage indications before writing the expander.
  localIoState.vehiclePowerAvailableKnown = false; // Vehicle input ownership starts empty.
  localIoState.generatorRunningKnown = false; // Require fresh generator feedback.
  lineRetainedAtBoot = softwareRestart && retainConnectedLinePower(); // Never infer a live supply on a cold reset or from unverified settings.
  if (lineRetainedAtBoot) { tca9554Online = true; return true; } // Retain the verified live path without clearing either driver.
  resetLocalIoInputEvidence(); // Discard warm-start observations before qualifying a released source.
  tca9554Online = initializeTca9554(); // Start safely from released outputs when no live Line Power path qualified.
  if (!tca9554Online) logEvent("error", "local_io", "TCA9554 output expander unavailable; field outputs remain unverified"); // Preserve diagnostics and automatic bus retry.
  return false; // Normal startup confirms open contacts before transfer.
} // End boot initialization.

static bool sampleLocalDigitalInputs() {
  if (millis() - localIoLastServiceMs < DIGITAL_INPUT_SAMPLE_MS) return false;
  localIoLastServiceMs = millis(); // Record the service time without blocking other subsystems.
  for (uint8_t index = 0; index < 8; ++index) { // Sample and debounce every isolated input without changing its configured meaning.
    const bool rawHigh = digitalRead(PinMap::inputGpio(index + 1)) == HIGH;
    localIoState.inputRawHigh[index] = rawHigh;
    if (localIoState.inputStableSamples[index] == 0 || localIoState.inputCandidateHigh[index] != rawHigh) { localIoState.inputCandidateHigh[index] = rawHigh; localIoState.inputStableSamples[index] = 1; }
    else if (localIoState.inputStableSamples[index] < 3) ++localIoState.inputStableSamples[index];
    if (localIoState.inputStableSamples[index] >= 3) { localIoState.inputDebouncedHigh[index] = rawHigh; localIoState.inputDebouncedKnown[index] = true; }
  }
  return true;
}

bool sampleRelayOutputs(){ // Refresh both the physical pin and the command register for a single consistent readback.
  uint8_t latchBank = 0, pinBank = 0; // Read command-latch and physical-pin registers as separate evidence layers.
  localIoState.outputLatchKnown = tca9554ReadRegister(TCA9554_OUTPUT_REGISTER, latchBank);
  localIoState.outputPinsKnown = tca9554ReadRegister(TCA9554_INPUT_REGISTER, pinBank);
  localIoState.relaySampleMs = localIoState.outputLatchKnown && localIoState.outputPinsKnown ? millis() : 0; // Invalidate the pair on either failed read.
  if (localIoState.outputLatchKnown) for (size_t index = 0; index < 8; ++index) localIoState.outputLatchHigh[index] = (latchBank & (1U << index)) != 0;
  if (localIoState.outputPinsKnown) for (size_t index = 0; index < 8; ++index) localIoState.outputPinHigh[index] = (pinBank & (1U << index)) != 0;
  return localIoState.outputLatchKnown && localIoState.outputPinsKnown; // Never confirm an output from only its command register.
} // End relay feedback sample.

void serviceLocalIo() { // Fast feedback is independent of slower temperature/fan housekeeping.
  observeTransferInputs(false); // Read the inputs at control loop cadence.
  if (!sampleLocalDigitalInputs()) return; // Keep the existing control sample period.
  observeTransferInputs(true); // Record qualified inputs separately from the raw changes.
  if (!tca9554Online && millis() - tca9554LastRetryMs >= I2C_EXPANDER_RETRY_MS) { tca9554LastRetryMs = millis(); tca9554Online = initializeTca9554(); }
  if (millis() - outputReadbackLastSampleMs >= OUTPUT_READBACK_SAMPLE_MS) {
    outputReadbackLastSampleMs = millis();
  for (uint8_t channel=1;channel<=8;++channel) {
    const int8_t mode=boardOutputMode(channel);
    const bool desiredHigh = (mode > 0) == configuredOutputActiveHigh(channel); // Convert the held logical selection for this assigned channel.
    if (mode && tca9554Online && (((tca9554OutputLatch >> (channel-1)) & 1U) != desiredHigh))
      writeManualRelayLatch(channel, mode > 0, configuredOutputActiveHigh(channel)); // Reassert only the selected physical output without invoking Auto.
  }
    sampleRelayOutputs(); // Normal polling and immediate manual control share the same pin evidence.
  }

  if (controllerConfig.vehiclePowerAvailableInputChannel >= 1 && controllerConfig.vehiclePowerAvailableInputChannel <= 8) {
    const bool renogyRawHigh = digitalRead(PinMap::inputGpio(controllerConfig.vehiclePowerAvailableInputChannel)) == HIGH; // Read the Renogy isolated contact level.
    const bool vehiclePowerAvailable = controllerConfig.vehiclePowerAvailableInputActiveLow ? !renogyRawHigh : renogyRawHigh; // Apply the persisted contact polarity.
    if (!renogyCandidateSamples || vehiclePowerAvailable != renogyCandidate) { renogyCandidate = vehiclePowerAvailable; renogyCandidateSamples = 1; } else if (renogyCandidateSamples < 3) ++renogyCandidateSamples; // Reject brief Renogy contact bounce.
    if (renogyCandidateSamples >= 3) { const bool changed = localIoState.vehiclePowerAvailableKnown && localIoState.vehiclePowerAvailable != vehiclePowerAvailable; localIoState.vehiclePowerAvailableKnown = true; localIoState.vehiclePowerAvailable = vehiclePowerAvailable; localIoState.vehiclePowerSampleMs = millis(); if (changed) logEvent("info", "renogy", vehiclePowerAvailable ? "Vehicle Power Available" : "Vehicle Power Lost"); } // Publish Renogy only after three stable samples.

  } else { localIoState.vehiclePowerAvailableKnown = false; localIoState.vehiclePowerAvailable = false; localIoState.vehiclePowerSampleMs = 0; renogyCandidateSamples = 0; }

  if (controllerConfig.generatorFeedbackEnabled && controllerConfig.generatorRunningInputChannel >= 1 && controllerConfig.generatorRunningInputChannel <= 8) { // Read feedback only when explicitly enabled and assigned.
    const bool generatorRawHigh = digitalRead(PinMap::inputGpio(controllerConfig.generatorRunningInputChannel)) == HIGH; // Read the isolated generator-running contact level.
    const bool generatorActive = controllerConfig.generatorRunningInputActiveLow ? !generatorRawHigh : generatorRawHigh; // Apply the persisted generator contact polarity.
    if (!generatorCandidateSamples || generatorActive != generatorCandidate) { generatorCandidate = generatorActive; generatorCandidateSamples = 1; } else if (generatorCandidateSamples < 3) ++generatorCandidateSamples; // Reject brief generator feedback bounce.
    if (generatorCandidateSamples >= 3) { const bool changed = localIoState.generatorRunningKnown && localIoState.generatorRunning != generatorActive; localIoState.generatorRunningKnown = true; localIoState.generatorRunning = generatorActive; localIoState.generatorSampleMs = millis(); if (changed) logEvent("info", "generator", generatorActive ? "Generator running feedback active" : "Generator running feedback inactive"); } // Publish actual generator feedback independently of its command.
  } else { // An uncommissioned feedback channel is unknown rather than stopped.
    localIoState.generatorRunningKnown = false;
    localIoState.generatorSampleMs = 0;
    localIoState.generatorRunning = false;
    generatorCandidateSamples = 0;
  }

  auto updateDebouncedInputRole = [&](uint8_t channel, bool activeLow, bool &known, bool &active, uint32_t &sampleMs,
                                      const char *source, const char *onText, const char *offText) {
    const bool previousKnown = known;
    const bool previousActive = active;
    known = channel >= 1 && channel <= 8 && localIoState.inputDebouncedKnown[channel - 1]; // Retain debounced values for ordinary equipment.
    if (known && controllerConfig.transfer.dual() && localIoState.inputStableSamples[channel - 1] < 3) { // Do not refresh a previous contact state during a changing sample.
      if (static_cast<uint32_t>(millis() - sampleMs) > 250UL) { known = false; sampleMs = 0; } // Persistent bounce is not a stable signal.
      return; // Keep the age of the last complete sample until a new level qualifies.
    }
    if (known) {
      active = localIoState.inputDebouncedHigh[channel - 1] != activeLow;
      sampleMs = millis();
      if (previousKnown && previousActive != active) logEvent("info", source, active ? onText : offText);
    } else {
      active = false;
      sampleMs = 0;
    }
  };
  updateDebouncedInputRole(controllerConfig.aAcPresentInputChannel, controllerConfig.aAcPresentInputActiveLow,
      localIoState.aAcPresentKnown, localIoState.aAcPresent, localIoState.aAcPresentSampleMs, "ats", "Source A present", "Source A lost");
  updateDebouncedInputRole(controllerConfig.bAcPresentInputChannel, controllerConfig.bAcPresentInputActiveLow,
      localIoState.bAcPresentKnown, localIoState.bAcPresent, localIoState.bAcPresentSampleMs, "ats", "Source B present", "Source B lost");
  updateDebouncedInputRole(controllerConfig.atsPositionAInputChannel, controllerConfig.atsPositionAInputActiveLow,
      localIoState.atsPositionAKnown, localIoState.atsPositionA, localIoState.atsPositionASampleMs, "ats",
      controllerConfig.atsUseOutputVoltageFeedback ? "ATS A contact active" : "ATS Position A confirmed",
      controllerConfig.atsUseOutputVoltageFeedback ? "ATS A contact inactive" : "ATS Position A released");
  updateDebouncedInputRole(controllerConfig.atsPositionBInputChannel, controllerConfig.atsPositionBInputActiveLow,
      localIoState.atsPositionBKnown, localIoState.atsPositionB, localIoState.atsPositionBSampleMs, "ats",
      controllerConfig.atsUseOutputVoltageFeedback ? "ATS B contact active" : "ATS Position B confirmed",
      controllerConfig.atsUseOutputVoltageFeedback ? "ATS B contact inactive" : "ATS Position B released");
  updateDebouncedInputRole(controllerConfig.camperAcPresentInputChannel, controllerConfig.camperAcPresentInputActiveLow,
      localIoState.camperAcPresentKnown, localIoState.camperAcPresent, localIoState.camperAcPresentSampleMs,
      "ats", "Camper AC Output Present", "Camper AC Output absent");

  // Battery protection applies to normal charger operation, not raw Controls-tab overrides.
  for (const auto &record : modularDevices) {
    uint8_t input=0,output=0;
    if (!record.enabled || !localDeviceChannels(record,input,output) || !output || boardOutputMode(output) ||
        (strcmp(record.type,"Renogy") && strcmp(record.type,"AC Charger"))) continue;
    const bool high=localDeviceOutputActiveHigh(record);
    const bool safe=BatteryBankReading::read().canCharge() && !batteryChargeProtectionLatched(); // Protect every assigned charger with the selected monitor and all connected packs.
    const bool requestedOn=localIoState.outputRequestedHigh[output-1]==high;
    const bool latchMayBeOn=!localIoState.outputLatchKnown || localIoState.outputLatchHigh[output-1]==high;
    const bool acCharger = !strcmp(record.type,"AC Charger"); // Separate source-dependent AC charging from the vehicle.
    const bool sourceBlocked = acCharger && (!acChargerSourcePermitted() || !acChargerCapacityPermitted()); // Require proven delivery, even for a saved On selection.
    const bool stopAc = acCharger && (!acChargerBatteryPermitted() || !lineChargerRatingPermitted() || relayOverrides.effective(output,record.controlMode)<0); // Respect temporary Off even while a normal On request remains stored.
    if ((!safe || sourceBlocked || stopAc || batteryChargeVoltageBlocked()) && (requestedOn || latchMayBeOn)) { // Clear the request promptly when any permission disappears.
      if (writeBoardOutput(output,false,high)) logEvent(sourceBlocked ? "info" : "warning",record.id,sourceBlocked
          ? "Charger off for Line Power or capacity"
          : "Output turned off by battery charging limits");
    }
  }
  const int8_t manualFan=relayOverrides.mode(controllerConfig.fanOutputChannel); // A page can request the assigned fan without changing its thermostat.
  if(manualFan && !boardOutputMode(controllerConfig.fanOutputChannel)){ // Preserve a separately held legacy relay action.
    const bool desired=manualFan>0; // Follow the manual switch until it is released.
    if(!localIoState.fanPinKnown || desired!=localIoState.fanCommandOn)writeFanCommand(desired); // Reuse feedback and polarity handling.
    localIoState.fanMinimumRemainingMs=0;return; // The automatic temperature policy resumes on release.
  } // End temporary fan request.
  if (millis() - fanPolicyLastServiceMs < FAN_POLICY_SAMPLE_MS) return; // Keep fan decisions on their existing schedule.
  fanPolicyLastServiceMs = millis(); // A reading is obtained only from the shared bus owner.
  const uint8_t fanChannel = controllerConfig.fanOutputChannel; // Resolve the saved assignment on every pass.
  if (!fanChannel) { // Release the previous output indication after unassigning a relay.
    localIoState.fanPinKnown = localIoState.fanCommandOn = false; // An absent output has no confirmed state.
    localIoState.fanMinimumRemainingMs = 0; // Nothing remains to run.
    return; // Never index an unassigned output.
  } // A configured channel retains the normal relay checks.
  if (boardOutputMode(fanChannel)) { writeFanCommand(false); localIoState.fanMinimumRemainingMs = 0; return; } // The general relay override owns this output. Read back only.
  const bool agrees = localIoState.outputLatchKnown && localIoState.outputLatchHigh[fanChannel - 1] == (localIoState.fanCommandOn == controllerConfig.fanOutputActiveHigh); // Detect drift in the commanded level.
  if (!agrees) localIoState.fanPinKnown = false; // Recheck an uncertain latch at the next write.
  const uint32_t elapsed = millis() - fanStartedMs; // Count from verified startup across clock wrap.
  localIoState.fanMinimumRemainingMs = localIoState.fanCommandOn && localIoState.fanPinKnown && elapsed < 120000UL ? 120000UL - elapsed : 0; // Preserve the two-minute minimum run.
  const auto *cabinet = climateDevice("Cabinet"); // Only the dedicated cabinet instrument can request cooling.
  const auto *sample = freshClimateSensor(cabinet); // An expired reading cannot initiate cooling.
  bool desired = cabinet && localIoState.fanCommandOn; // Removing the assignment releases demand. A missed reading holds an existing run.
  if (sample && sample->temperatureC.value >= controllerConfig.fanOnC) desired = true; // Start at the configured cabinet air temperature.
  if (sample && sample->temperatureC.value <= controllerConfig.fanOffC && localIoState.fanPinKnown && elapsed >= 120000UL) desired = false; // Stop only after verified runtime and cooling.
  if (!localIoState.fanPinKnown || desired != localIoState.fanCommandOn) writeFanCommand(desired); // Reconcile the physical output only when needed.
}
