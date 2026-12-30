/*
 * One RS485 scheduler for PZEM meters and dedicated temperature and humidity sensors.
 *
 * The PZEM-016 is a read-only RS485 Modbus-RTU measurement device.  Its
 * complete input-register block is requested as one bounded transaction so
 * voltage, current, active power, energy, frequency, power factor and alarm
 * share one response timestamp.  A contact input can describe source
 * availability; it cannot substitute for this measured AC boundary.
 */

static constexpr uint32_t PZEM_AC_POLL_INTERVAL_MS = 1000UL;
static constexpr uint32_t PZEM_AC_RESPONSE_TIMEOUT_MS = 3000UL;
static constexpr uint8_t PZEM_AC_READ_FUNCTION = 0x04;
static constexpr uint16_t PZEM_AC_REGISTER_START = 0x0000;
static constexpr uint16_t PZEM_AC_REGISTER_COUNT = 10;
static constexpr size_t PZEM_AC_RESPONSE_LENGTH = 25;
static constexpr uint32_t ENVIRONMENT_POLL_INTERVAL_MS = 1000UL; // Each instrument has its own due time.
static constexpr uint16_t JRTH424_REGISTER_START = 0x0300; // Holding registers for JRTH424 devices.
static constexpr uint16_t XY_MD02_REGISTER_START = 0x0001; // XY-MD02 input registers 1 and 2 contain temperature and humidity.
static constexpr size_t ENVIRONMENT_RESPONSE_LENGTH = 9; // Unit, function, count, two words and CRC.

static char pzemDcLoadOwnerId[24] = {};
static bool pzemAcAwaitingResponse = false;
static bool pzemAcPendingValid = false, pzemAcPendingDc = false; // Separate a pending wire transaction from its still-valid registry ownership.
static bool pzemAcPendingEnvironment = false; // Keep the climate response parser separate from both PZEM maps.
static char pzemAcPendingId[24] = {};
static uint8_t pzemAcPendingUnit = 0;
static uint32_t pzemAcRequestStartedMs = 0;
static uint32_t pzemAcNextPollMs = 0;
static size_t pzemAcNextIndex = 0;
static size_t environmentNextIndex = 0;
static bool pzemAcPreferEnvironment = false;
static uint32_t pzemAcReconcileMs = 0;

static uint16_t pzemAcCrc16(const uint8_t *bytes, size_t length) {
  uint16_t crc = 0xFFFF;
  for (size_t index = 0; index < length; ++index) {
    crc ^= bytes[index];
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc & 1U) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001U) : static_cast<uint16_t>(crc >> 1);
    }
  }
  return crc;
}

static uint16_t pzemAcWord(const uint8_t *bytes, size_t offset) {
  return static_cast<uint16_t>(static_cast<uint16_t>(bytes[offset]) << 8 | bytes[offset + 1]);
}

static uint32_t pzemAcDword(const uint8_t *bytes, size_t offset) {
  // PZEM-016 stores 32-bit current, power, and energy as low register then high register.
  const uint32_t lowWord = pzemAcWord(bytes, offset);
  const uint32_t highWord = pzemAcWord(bytes, offset + 2);
  return lowWord | (highWord << 16);
}

static bool pzemAcRecord(const ModularDeviceRecord &record) {
  return record.used && record.enabled && (record.family == ModularDeviceFamily::PZEM_AC || record.family == ModularDeviceFamily::PZEM_DC) &&
      record.transport == ModularDeviceTransport::RS485 && record.modbusUnitId >= 1 && record.modbusUnitId <= 247;
}

static bool environmentSensorRecord(const ModularDeviceRecord &record) { // Require an enabled RS485 climate sensor with a documented role and unit.
  return record.used && record.enabled && isEnvironmentFamily(record.family) &&
      record.transport == ModularDeviceTransport::RS485 && environmentRoleIsValid(record.role) && record.modbusUnitId >= 1 && record.modbusUnitId <= 247;
}

EnvironmentSensorState *configuredEnvironmentSensor(const char *id) { // Resolve one climate sensor runtime state by stable identity.
  if (!id || !id[0]) return nullptr;
  for (EnvironmentSensorState &state : environmentSensors) if (!strcmp(state.id, id)) return &state;
  return nullptr;
}

static uint8_t environmentReadFunction(ModularDeviceFamily family) { // Select the configured protocol without trial reads.
  if (family == ModularDeviceFamily::XY_MD02_ENVIRONMENT) return 0x04; // Senzooe XY-MD02 reads input registers.
  if (family == ModularDeviceFamily::JRTH424_ENVIRONMENT) return 0x03; // Preserve existing JRTH424 holding-register assignments.
  return 0; // An unrelated device has no climate protocol.
} // End sensor function selection.

const ModularDeviceRecord *climateDevice(const char *role) { // Select the single enabled instrument for this location.
  const ModularDeviceRecord *owner = nullptr; // A sensor is optional until the owner adds it.
  for (const auto &device : modularDevices) { // Use saved identities so either sensor can be installed first.
    if (!environmentSensorRecord(device) || strcmp(device.role, role)) continue; // Exclude the other room and every component probe.
    if (owner) return nullptr; // Never pick an arbitrary sensor if two records claim a location.
    owner = &device; // Use the same record for display and control.
  } // Finish checking ownership before returning a reading.
  return owner; // Missing assignments stay unavailable.
} // End location lookup.

const EnvironmentSensorState *freshClimateSensor(const ModularDeviceRecord *device) { // Check both the saved identity and the last complete reply.
  if (!device || !environmentSensorRecord(*device)) return nullptr; // A disabled or removed instrument cannot make a request.
  const auto *sample = configuredEnvironmentSensor(device->id); // ID alone is insufficient after replacement.
  if (!sample || sample->unitId != device->modbusUnitId || sample->readFunction != environmentReadFunction(device->family)) return nullptr; // Reject a changed address or model.
  if (!sample->fresh() || !sample->temperatureC.fresh(CONTROLLER_STALE_MS) || !isfinite(sample->temperatureC.value)) return nullptr; // Zero is a valid temperature.
  return sample; // The fan, thermostat and display share this exact rule.
} // End shared eligibility check.

static EnvironmentSensorState *ensureEnvironmentSensorState(const ModularDeviceRecord &record) {
  EnvironmentSensorState *state = configuredEnvironmentSensor(record.id);
  if (!state) {
    EnvironmentSensorState created{}; strlcpy(created.id, record.id, sizeof(created.id)); created.unitId = record.modbusUnitId;
    environmentSensors.push_back(created); state = &environmentSensors.back();
  } else if (state->unitId != record.modbusUnitId || (state->readFunction && state->readFunction != environmentReadFunction(record.family))) { // A changed address or wire map owns no earlier response.
    if (pzemAcPendingEnvironment && !strcmp(state->id, pzemAcPendingId)) pzemAcPendingValid = false; // Discard any reply still arriving for the previous instrument.
    char id[sizeof(state->id)]{}; strlcpy(id, state->id, sizeof(id)); *state = EnvironmentSensorState{}; strlcpy(state->id, id, sizeof(state->id)); state->unitId = record.modbusUnitId;
  }
  return state;
}

static void reconcileEnvironmentSensorStates() {
  for (auto state = environmentSensors.begin(); state != environmentSensors.end();) {
    const ModularDeviceRecord *record = findModularDevice(state->id);
    if (!record || !environmentSensorRecord(*record)) { if (pzemAcAwaitingResponse && pzemAcPendingEnvironment && !strcmp(state->id, pzemAcPendingId)) pzemAcPendingValid = false; state = environmentSensors.erase(state); }
    else ++state;
  }
  for (const ModularDeviceRecord &record : modularDevices) if (environmentSensorRecord(record)) ensureEnvironmentSensorState(record);
  if (environmentNextIndex >= environmentSensors.size()) environmentNextIndex = 0;
}

void forgetEnvironmentSensor(const char *id) {
  if (!id) return;
  for (auto state = environmentSensors.begin(); state != environmentSensors.end();) {
    if (!strcmp(state->id, id)) state = environmentSensors.erase(state); else ++state;
  }
  if (pzemAcPendingEnvironment && !strcmp(pzemAcPendingId, id)) pzemAcPendingValid = false;
  if (environmentNextIndex >= environmentSensors.size()) environmentNextIndex = 0;
}

PzemAcMeterState *configuredPzemAcMeter(const char *id) {
  if (!id || !id[0]) return nullptr;
  for (PzemAcMeterState &state : pzemAcMeters) if (!strcmp(state.id, id)) return &state;
  return nullptr;
}

PzemAcMeterState *linePowerMeter() { // Bind the budget to the installed AC monitor, never a DC meter or an inverter estimate.
  const ModularDeviceRecord *selected=nullptr; // With a single installed AC meter, selection is automatic.
  const auto &config=controllerConfig.chargeCurrentLimit; // Use a saved device identity for multiple meters.
  for (const auto &d:modularDevices) { // Follow registry removals and replacements.
    if (!d.used || !d.enabled || d.family!=ModularDeviceFamily::PZEM_AC || d.transport!=ModularDeviceTransport::RS485) continue; // Exclude disabled instruments.
    if (config.lineMeterId[0] && strcmp(config.lineMeterId,d.id)) continue; // A different meter cannot take over silently.
    if (selected) return nullptr; // Multiple candidates need an explicit measurement boundary.
    selected=&d; // Keep the device identity even when its reading is stale.
  } // End monitor selection.
  auto *m=selected?configuredPzemAcMeter(selected->id):nullptr; // Never fall through to the next fresh meter.
  return m && !m->dc && m->unitId==selected->modbusUnitId ? m : nullptr; // A changed address needs a new response.
} // End installed meter lookup.

const PzemAcMeterState *freshConfiguredPzemAcMeter() { // Use the same input for charging, transfer measurements and flow.
  const auto *state=linePowerMeter(); // Never accept the first unrelated meter on a shared bus.
  return state && state->fresh() && (!state->alarmKnown || !state->alarmStatus) ? state : nullptr; // Preserve the existing display freshness and alarm requirements.
} // End the selected AC reading.


static PzemAcMeterState *ensurePzemAcState(const ModularDeviceRecord &record) {
  PzemAcMeterState *state = configuredPzemAcMeter(record.id);
  if (!state) {
    PzemAcMeterState created{};
    strlcpy(created.id, record.id, sizeof(created.id));
    created.unitId = record.modbusUnitId;
    created.dc = record.family == ModularDeviceFamily::PZEM_DC;
    pzemAcMeters.push_back(created);
    state = &pzemAcMeters.back();
  } else if (state->unitId != record.modbusUnitId || state->dc != (record.family == ModularDeviceFamily::PZEM_DC)) {
    if (!strcmp(pzemDcLoadOwnerId, record.id)) { dcLoadMeterState = DcLoadMeterState{}; pzemDcLoadOwnerId[0] = 0; }
    *state = PzemAcMeterState{};
    strlcpy(state->id, record.id, sizeof(state->id));
    state->unitId = record.modbusUnitId;
    state->dc = record.family == ModularDeviceFamily::PZEM_DC;
  }
  return state;
}

static void clearPzemDcLoad(const char *id) {
  if (pzemDcLoadOwnerId[0] && (!id || !strcmp(id, pzemDcLoadOwnerId))) {
    dcLoadMeterState = DcLoadMeterState{};
    pzemDcLoadOwnerId[0] = 0;
  }
}

static void publishPzemDcLoad(const PzemAcMeterState &state) {
  const ModularDeviceRecord *record = findModularDevice(state.id);
  if (!record || !pzemAcRecord(*record) || !state.dc || strcmp(record->role, "Camper DC loads")) return;
  dcLoadMeterState.voltageSenseV = state.voltageV;
  dcLoadMeterState.currentA = state.currentA;
  dcLoadMeterState.currentA.value = -state.currentA.value;
  dcLoadMeterState.measuredPowerW = state.activePowerW;
  dcLoadMeterState.noteValidResponse();
  strlcpy(pzemDcLoadOwnerId, state.id, sizeof(pzemDcLoadOwnerId));
}

static void reconcilePzemAcStates() {
  reconcileEnvironmentSensorStates();
  if (pzemDcLoadOwnerId[0]) {
    const ModularDeviceRecord *owner = findModularDevice(pzemDcLoadOwnerId);
    if (!owner || !pzemAcRecord(*owner) || owner->family != ModularDeviceFamily::PZEM_DC || strcmp(owner->role, "Camper DC loads")) clearPzemDcLoad(nullptr);
  }

  for (auto state = pzemAcMeters.begin(); state != pzemAcMeters.end();) {
    const ModularDeviceRecord *record = findModularDevice(state->id);
    if (!record || !pzemAcRecord(*record)) { if (pzemAcAwaitingResponse && !strcmp(state->id, pzemAcPendingId)) pzemAcPendingValid = false; state = pzemAcMeters.erase(state); } // Retire ownership but allow the pending wire response to drain.
    else ++state;
  }
  for (const ModularDeviceRecord &record : modularDevices) if (pzemAcRecord(record)) ensurePzemAcState(record);
  if (pzemAcNextIndex >= pzemAcMeters.size()) pzemAcNextIndex = 0;
}

void forgetPzemAcMeter(const char *id) {
  if (!id) return;
  clearPzemDcLoad(id);
  for (auto state = pzemAcMeters.begin(); state != pzemAcMeters.end();) {
    if (!strcmp(state->id, id)) state = pzemAcMeters.erase(state);
    else ++state;
  }
  if (!strcmp(pzemAcPendingId, id)) {
    pzemAcPendingValid = false; // Keep the wire transaction pending so its response cannot be assigned to a replacement.
  }
  if (pzemAcNextIndex >= pzemAcMeters.size()) pzemAcNextIndex = 0;
}

void beginPzemAc() {
  clearPzemDcLoad(nullptr);
  for (PzemAcMeterState &state : pzemAcMeters) { char id[sizeof(state.id)]{}; strlcpy(id, state.id, sizeof(id)); const uint8_t unit = state.unitId; const bool dc = state.dc; state = PzemAcMeterState{}; strlcpy(state.id, id, sizeof(state.id)); state.unitId = unit; state.dc = dc; } // Keep prepared identity slots while discarding all pre-startup readings.
  pzemAcAwaitingResponse = false;
  pzemAcPendingValid = false; pzemAcPendingDc = false; // Start without an attributable pending response.
  pzemAcPendingEnvironment = false;
  pzemAcPendingId[0] = 0;
  pzemAcPendingUnit = 0;
  pzemAcRequestStartedMs = 0;
  pzemAcNextPollMs = millis() + 250UL;
  pzemAcNextIndex = 0;
  environmentNextIndex = 0;
  pzemAcPreferEnvironment = false;
  pzemAcReconcileMs = 0;
  for (EnvironmentSensorState &state : environmentSensors) { char id[sizeof(state.id)]{}; strlcpy(id, state.id, sizeof(id)); const uint8_t unit = state.unitId; state = EnvironmentSensorState{}; strlcpy(state.id, id, sizeof(state.id)); state.unitId = unit; } // Keep configured climate identities while discarding pre-startup values.
  reconcilePzemAcStates();
}

// Peacefair PZEM-003/017 manual: FC04 registers 0..7, low-word-first dwords.
static bool pzemDcDecode(const uint8_t *frame, size_t length, PzemAcMeterState &state) {
  if (!frame || !state.dc || length != 21 || frame[0] != state.unitId || frame[1] != 0x04 || frame[2] != 16) return false;
  const uint16_t crc = static_cast<uint16_t>(frame[length-2]) | static_cast<uint16_t>(frame[length-1]) << 8;
  if (pzemAcCrc16(frame, length-2) != crc) return false;
  const float voltage = pzemAcWord(frame,3) / 100.0f;
  const float current = pzemAcWord(frame,5) / 100.0f;
  const float power = pzemAcDword(frame,7) / 10.0f;
  const float energy = static_cast<float>(pzemAcDword(frame,11));
  const uint16_t highAlarm = pzemAcWord(frame,15), lowAlarm = pzemAcWord(frame,17);
  if (voltage > 300.0f || current > 300.0f || power > 90000.0f || energy > 9999990.0f ||
      (highAlarm != 0 && highAlarm != 0xFFFF) || (lowAlarm != 0 && lowAlarm != 0xFFFF)) return false;
  state.voltageV.set(voltage); state.currentA.set(current);
  state.activePowerW.set(power); state.energyWh.set(energy);
  state.frequencyHz.valid = false; state.powerFactor.valid = false;
  state.alarmStatus = highAlarm | lowAlarm; state.alarmKnown = true;
  state.connected = true; state.lastResponseMs = millis();
  publishPzemDcLoad(state);
  return true;
}

static bool pzemAcDecode(const uint8_t *frame, size_t length, PzemAcMeterState &state) {
  if (state.dc) return pzemDcDecode(frame, length, state);
  if (!frame || length != PZEM_AC_RESPONSE_LENGTH || frame[0] != state.unitId ||
      frame[1] != PZEM_AC_READ_FUNCTION || frame[2] != PZEM_AC_REGISTER_COUNT * 2) return false;
  const uint16_t receivedCrc = static_cast<uint16_t>(frame[length - 2]) |
      static_cast<uint16_t>(static_cast<uint16_t>(frame[length - 1]) << 8);
  if (pzemAcCrc16(frame, length - 2) != receivedCrc) return false;

  const uint16_t voltageRaw = pzemAcWord(frame, 3);
  const uint32_t currentRaw = pzemAcDword(frame, 5);
  const uint32_t powerRaw = pzemAcDword(frame, 9);
  const uint32_t energyRaw = pzemAcDword(frame, 13);
  const uint16_t frequencyRaw = pzemAcWord(frame, 17);
  const uint16_t powerFactorRaw = pzemAcWord(frame, 19);
  const uint16_t alarmRaw = pzemAcWord(frame, 21);
  const float voltage = voltageRaw / 10.0f;
  const float current = currentRaw / 1000.0f;
  const float power = powerRaw / 10.0f;
  const float energy = static_cast<float>(energyRaw);
  const float frequency = frequencyRaw / 10.0f;
  const float powerFactor = powerFactorRaw / 100.0f;
  if (!isfinite(voltage) || voltage < 0.0f || voltage > 260.0f ||
      !isfinite(current) || current < 0.0f || current > 100.0f ||
      !isfinite(power) || power < 0.0f || power > 23000.0f ||
      !isfinite(energy) || energy > 9999990.0f ||
      !isfinite(frequency) || frequency > 65.0f ||
      !isfinite(powerFactor) || powerFactor > 1.0f) return false;
  state.voltageV.set(voltage);
  state.currentA.set(current);
  state.activePowerW.set(power);
  state.energyWh.set(energy);
  state.frequencyHz.set(frequency);
  state.powerFactor.set(powerFactor);
  state.alarmStatus = alarmRaw;
  state.alarmKnown = true;
  state.connected = true;
  const uint32_t receivedMs=millis(); // Timestamp only a complete valid AC response.
  if (state.validReplies) { // A first reading has no measured interval.
    state.replyIntervalMs=receivedMs-state.lastResponseMs; // Unsigned subtraction survives timer rollover.
    if (state.replyIntervalMs>state.longestReplyIntervalMs) state.longestReplyIntervalMs=state.replyIntervalMs; // Keep the worst observed bus delay.
  } // Retain the interval across a failed poll until the next valid reading arrives.
  ++state.validReplies; // A repeated register value can still be a separate successful transaction.
  state.lastResponseMs=receivedMs; // The Line Power check consumes the new sample on this pass.
  return true;
}

static bool environmentDecode(const uint8_t *frame, size_t length, EnvironmentSensorState &state) { // Both sensor maps return two big-endian words.
  if (!frame || length != ENVIRONMENT_RESPONSE_LENGTH || frame[0] != state.unitId || frame[1] != state.readFunction || frame[2] != 4) return false; // Match the selected address, protocol and payload.
  if (state.readFunction != 0x03 && state.readFunction != 0x04) return false; // Reject unsolicited data before the first request.
  const uint16_t receivedCrc = static_cast<uint16_t>(frame[7]) | static_cast<uint16_t>(frame[8]) << 8; // RTU sends the low checksum byte first.
  if (pzemAcCrc16(frame, 7) != receivedCrc) return false; // A corrupt packet cannot extend freshness.
  const int16_t tenthsC = static_cast<int16_t>(static_cast<uint16_t>(frame[3]) << 8 | frame[4]); // Air temperatures can be below freezing.
  const uint16_t tenthsRh = static_cast<uint16_t>(frame[5]) << 8 | frame[6]; // Humidity uses unsigned tenths of one percent.
  if (tenthsC < -400 || tenthsC > (state.readFunction == 0x04 ? 600 : 850) || tenthsRh > 1000) return false; // Respect each model's temperature span and physical humidity limits.
  const uint32_t observedMs = millis(); // Both measurements came from one reply.
  state.temperatureC.setAt(tenthsC / 10.0f, observedMs); // Store degrees for the owning control.
  state.humidityPct.setAt(tenthsRh / 10.0f, observedMs); // Preserve the simultaneous relative humidity sample.
  state.connected = true; // The whole response passed validation.
  state.lastResponseMs = observedMs; // Advance freshness only after publishing both values.
  return true; // The scheduler may release the bus.
} // End environment reply handling.

static void pzemAcMarkFailure(PzemAcMeterState &state) {
  clearPzemDcLoad(state.id);
  state.connected = false;
  ++state.responseFailures;
}

static void environmentMarkFailure(EnvironmentSensorState &state) { state.connected = false; ++state.responseFailures; } // Retain last values but make them unavailable to climate logic.

static PzemAcMeterState *nextPzemAcState() {
  if (pzemAcMeters.empty()) return nullptr;
  for (size_t checked = 0; checked < pzemAcMeters.size(); ++checked) {
    const size_t index = (pzemAcNextIndex + checked) % pzemAcMeters.size();
    PzemAcMeterState &state = pzemAcMeters[index]; // Rotate through all enabled power monitors.
    if (state.lastRequestMs && millis()-state.lastRequestMs<PZEM_AC_POLL_INTERVAL_MS) continue; // Space this device's polls, not the entire bus.
    const ModularDeviceRecord *record = state.id[0] ? findModularDevice(state.id) : nullptr; // Recheck the registry rather than waiting for periodic inventory cleanup.
    if (record && pzemAcRecord(*record) && record->modbusUnitId == state.unitId && (record->family == ModularDeviceFamily::PZEM_DC) == state.dc) { pzemAcNextIndex = (index + 1) % pzemAcMeters.size(); return &state; } // Poll only the same enabled meter identity and protocol.
  }
  return nullptr;
}

static EnvironmentSensorState *nextEnvironmentSensorState() {
  if (environmentSensors.empty()) return nullptr;
  for (size_t checked = 0; checked < environmentSensors.size(); ++checked) {
    const size_t index = (environmentNextIndex + checked) % environmentSensors.size();
    EnvironmentSensorState &state = environmentSensors[index]; // Keep both temperature roles in the rotation.
    if (state.lastRequestMs && millis()-state.lastRequestMs<ENVIRONMENT_POLL_INTERVAL_MS) continue; // Space polls per sensor.
    const ModularDeviceRecord *record = state.id[0] ? findModularDevice(state.id) : nullptr;
    if (record && environmentSensorRecord(*record) && record->modbusUnitId == state.unitId) { environmentNextIndex = (index + 1) % environmentSensors.size(); return &state; }
  }
  return nullptr;
}

static bool pzemAcSendRequest(PzemAcMeterState &state) {
  if (!rs485SelectFraming(state.dc ? SERIAL_8N2 : SERIAL_8N1)) return false;
  uint8_t request[8] = {state.unitId, PZEM_AC_READ_FUNCTION, 0x00, 0x00, 0x00, static_cast<uint8_t>(state.dc ? 8 : PZEM_AC_REGISTER_COUNT), 0, 0};
  const uint16_t crc = pzemAcCrc16(request, 6);
  request[6] = static_cast<uint8_t>(crc & 0xFF);
  request[7] = static_cast<uint8_t>(crc >> 8);
  const bool sent = rs485WriteFrame(request, sizeof(request));
  state.lastRequestMs = millis();
  return sent;
}

static bool environmentSendRequest(EnvironmentSensorState &state) { // Share the meter UART and its existing half-duplex timing.
  const auto *device = findModularDevice(state.id); // Use the registered model, never the installation address, to choose a map.
  if (!device || !environmentSensorRecord(*device) || device->modbusUnitId != state.unitId) return false; // Skip a retired request.
  if (!rs485SelectFraming(SERIAL_8N1)) return false; // Both temperature sensors use the common bus at 9600 8N1.
  state.readFunction = environmentReadFunction(device->family); // Match the next reply to this particular model.
  if (!state.readFunction) return false; // Never send a guessed request.
  const uint16_t start = state.readFunction == 0x04 ? XY_MD02_REGISTER_START : JRTH424_REGISTER_START; // Use the documented wire addresses.
  uint8_t request[8] = {state.unitId, state.readFunction, static_cast<uint8_t>(start >> 8), static_cast<uint8_t>(start), 0, 2, 0, 0}; // Read temperature and humidity in one operation.
  const uint16_t crc = pzemAcCrc16(request, 6); // Cover the unit, function and two register fields.
  request[6] = static_cast<uint8_t>(crc); // RTU checksum low byte.
  request[7] = static_cast<uint8_t>(crc >> 8); // RTU checksum high byte.
  const bool sent = rs485WriteFrame(request, sizeof(request)); // Use only the shared port owner.
  state.lastRequestMs = millis(); // Limit retries separately for each sensor.
  return sent; // Only a successful send may own the pending response.
} // End climate polling request.

void servicePzemAc() {
  const uint32_t now = millis();
  if (static_cast<uint32_t>(now - pzemAcReconcileMs) >= 5000UL) {
    pzemAcReconcileMs = now;
    reconcilePzemAcStates();
  }
  if (pzemAcAwaitingResponse) {
    const size_t available = rs485AvailableBytes();
    const ModularDeviceRecord *pendingRecord = findModularDevice(pzemAcPendingId); // Verify the current owner before attributing any pending result.
    const bool pendingOwnerValid = pendingRecord && (pzemAcPendingEnvironment ? environmentSensorRecord(*pendingRecord) : pzemAcRecord(*pendingRecord)) && pendingRecord->modbusUnitId == pzemAcPendingUnit && (pzemAcPendingEnvironment || (pendingRecord->family == ModularDeviceFamily::PZEM_DC) == pzemAcPendingDc);
    if (!pendingOwnerValid) pzemAcPendingValid = false; // A removed, disabled or changed identity cannot own the pending response.
    const bool completeFrame = available >= (pzemAcPendingEnvironment ? ENVIRONMENT_RESPONSE_LENGTH : (pzemAcPendingDc ? 21 : PZEM_AC_RESPONSE_LENGTH)); // Drain according to the original request, even after its owner disappears.
    const bool incompleteFrameTimedOut = available > 0 &&
        static_cast<uint32_t>(now - rs485LastByteMs()) >= 8UL;
    if (completeFrame || incompleteFrameTimedOut) {
      uint8_t response[64] = {};
      size_t length = 0;
      const bool read = rs485ReadFrame(response, sizeof(response), length);
      PzemAcMeterState *state = !pzemAcPendingEnvironment && pzemAcPendingValid ? configuredPzemAcMeter(pzemAcPendingId) : nullptr; // Never attribute an invalidated response to a replacement state.
      EnvironmentSensorState *environment = pzemAcPendingEnvironment && pzemAcPendingValid ? configuredEnvironmentSensor(pzemAcPendingId) : nullptr; // Keep climate sensor ownership separate from PZEM state.
      const bool decoded = pzemAcPendingEnvironment ? (read && environment && environment->unitId == pzemAcPendingUnit && environmentDecode(response, length, *environment)) : (read && state && state->unitId == pzemAcPendingUnit && pzemAcDecode(response, length, *state));
      if (!decoded && (state || environment)) { if (state) pzemAcMarkFailure(*state); else environmentMarkFailure(*environment); }
      pzemAcAwaitingResponse = false;
      pzemAcPendingValid = false; // Retire the response ownership after draining the frame.
      pzemAcPendingEnvironment = false;
      pzemAcPendingId[0] = 0;
      pzemAcPendingUnit = 0;
      pzemAcNextPollMs=now+10UL; // Observe the serial frame gap, then let other due devices use the bus.
      return;
    }
    const auto *pendingDc=pzemAcPendingDc && !pzemAcPendingEnvironment && pzemAcPendingValid && !available ? configuredPzemAcMeter(pzemAcPendingId) : nullptr; // Never shorten a reply already arriving.
    const bool silentDc=pendingDc && !pendingDc->connected && pendingDc->responseFailures && linePowerMeter(); // Keep the normal first attempt and every connected device's full response window.
    const uint32_t deadline=(!pzemAcPendingEnvironment && !pzemAcPendingDc) ? 900UL : silentDc ? 120UL : 450UL; // An absent DC unit has 120 ms to start its reply between consecutive AC polls.
    if (static_cast<uint32_t>(now - pzemAcRequestStartedMs) >= (pzemAcMeters.empty()?PZEM_AC_RESPONSE_TIMEOUT_MS:deadline)) { // Keep the existing standalone sensor timeout.
      if (pzemAcPendingValid) { if (pzemAcPendingEnvironment) { if (EnvironmentSensorState *state = configuredEnvironmentSensor(pzemAcPendingId)) environmentMarkFailure(*state); } else if (PzemAcMeterState *state = configuredPzemAcMeter(pzemAcPendingId)) pzemAcMarkFailure(*state); } // Do not mark a replacement identity failed for an invalidated request.
      pzemAcAwaitingResponse = false;
      pzemAcPendingValid = false; // Retire the response ownership after timeout.
      pzemAcPendingEnvironment = false;
      pzemAcPendingId[0] = 0;
      pzemAcPendingUnit = 0;
      pzemAcNextPollMs=now+10UL; // Leave the serial quiet interval without blocking the next device for a quarter second.
    }
    return;
  }
  if (!rs485TransportReady() || (pzemAcMeters.empty() && environmentSensors.empty()) || static_cast<int32_t>(now - pzemAcNextPollMs) < 0) return;
  if (rs485AvailableBytes()) {
    uint8_t discarded[64] = {};
    size_t discardedLength = 0;
    rs485ReadFrame(discarded, sizeof(discarded), discardedLength);
  }
  PzemAcMeterState *state = nullptr; EnvironmentSensorState *environment = nullptr;
  auto *line=linePowerMeter(); // Prioritize only the chosen combined-current channel.
  constexpr uint32_t lineIntervalMs=200UL; // Ask the selected combined AC meter five times per second without speeding up other devices.
  const bool lineDue=line && (!line->lastRequestMs || now-line->lastRequestMs>=lineIntervalMs); // Never overlap an outstanding transaction.
  static bool lastWasLine=false; // A slow or absent Line Power meter must not monopolize the shared port.
  if (lineDue && !lastWasLine) state=line; // Prioritize a due Line Power read after another device.
  if (!state) { if (pzemAcPreferEnvironment) environment=nextEnvironmentSensorState(); else state=nextPzemAcState(); } // Preserve fair rotation for the other devices.
  if (!state && !environment) { if (pzemAcPreferEnvironment) state = nextPzemAcState(); else environment = nextEnvironmentSensorState(); }
  if (lineDue && !state && !environment) state=line; // Use the next free slot when no other device is due.
  if (!state && !environment) { pzemAcNextPollMs=now+10UL; return; } // An idle polling slot is not a failed request.
  lastWasLine=state && state==line; // Track an attempted transaction even if transmission fails.
  const bool isEnvironment = environment != nullptr;
  const bool sent = environment ? environmentSendRequest(*environment) : state && pzemAcSendRequest(*state);
  if (!sent) {
    if (environment) environmentMarkFailure(*environment); else if (state) pzemAcMarkFailure(*state);
    pzemAcNextPollMs = now + 250UL;
    return;
  }
  pzemAcPreferEnvironment = !isEnvironment;
  pzemAcAwaitingResponse = true;
  pzemAcPendingValid = true; pzemAcPendingEnvironment = isEnvironment; pzemAcPendingDc = state ? state->dc : false; // Bind the pending transaction to its distinct protocol and registry owner.
  strlcpy(pzemAcPendingId, isEnvironment ? environment->id : state->id, sizeof(pzemAcPendingId));
  pzemAcPendingUnit = isEnvironment ? environment->unitId : state->unitId;
  pzemAcRequestStartedMs = now;
}

static String pzemMetersJson(bool dc) {
  // Reconcile on the API path as well as the poll path so a newly added,
  // edited, disabled, or removed registry record is reflected immediately.
  // The five-second service cadence must not leave configuration and snapshot
  // membership out of sync after a registry mutation.
  reconcilePzemAcStates();
  String result = "[";
  bool first = true;
  for (const ModularDeviceRecord &record : modularDevices) {
    if (!pzemAcRecord(record) || (record.family == ModularDeviceFamily::PZEM_DC) != dc) continue;
    const PzemAcMeterState *state = configuredPzemAcMeter(record.id);
    if (!state) continue;
    if (!first) result += ',';
    first = false;
    const bool fresh = state->fresh();
    result += String("{\"id\":\"") + jsonEscape(record.id) + "\",\"name\":\"" + jsonEscape(record.name) +
      "\",\"unit_id\":" + state->unitId + ",\"fresh\":" + (fresh ? "true" : "false") +
      ",\"connected\":" + (state->connected ? "true" : "false") +
      ",\"alarm\":" + (fresh && state->alarmKnown ? (state->alarmStatus ? "true" : "false") : String("null")) +
      // A stale sample remains retained internally for diagnostics, but it is
      // unavailable to API consumers and therefore cannot animate or drive AC
      // power-flow decisions after the freshness boundary has expired.
      ",\"voltage_v\":" + (fresh && state->voltageV.valid ? String(state->voltageV.value, dc ? 2 : 1) : String("null")) +
      ",\"current_a\":" + (fresh && state->currentA.valid ? String(state->currentA.value, 3) : String("null")) +
      ",\"power_w\":" + (fresh && state->activePowerW.valid ? String(state->activePowerW.value, 1) : String("null")) +
      ",\"energy_wh\":" + (fresh && state->energyWh.valid ? String(state->energyWh.value, 0) : String("null")) +
      ",\"frequency_hz\":" + (fresh && state->frequencyHz.valid ? String(state->frequencyHz.value, 1) : String("null")) +
      ",\"power_factor\":" + (fresh && state->powerFactor.valid ? String(state->powerFactor.value, 2) : String("null")) +
      ",\"last_request_ms\":" + state->lastRequestMs +
      ",\"last_response_ms\":" + state->lastResponseMs +
      (dc ? String("") : String(",\"valid_replies\":")+state->validReplies+",\"reply_interval_ms\":"+state->replyIntervalMs+",\"longest_reply_interval_ms\":"+state->longestReplyIntervalMs) + // Expose observed AC reply spacing without inventing a sensor conversion rate.
      ",\"response_failures\":" + state->responseFailures + "}";
  }
  return result + ']';
}

String pzemAcMetersJson() { return pzemMetersJson(false); }
String pzemDcMetersJson() { return pzemMetersJson(true); }

String environmentSensorsJson() { // Publish every configured climate sensor with fresh values only when its own response is current.
  reconcileEnvironmentSensorStates();
  String result = "["; bool first = true;
  for (const ModularDeviceRecord &record : modularDevices) {
    if (!environmentSensorRecord(record)) continue;
    const EnvironmentSensorState *state = configuredEnvironmentSensor(record.id); if (!state) continue;
    const bool fresh = state->fresh(); if (!first) result += ','; first = false;
    result += String("{\"id\":\"") + jsonEscape(record.id) + "\",\"name\":\"" + jsonEscape(record.name) + "\",\"role\":\"" + jsonEscape(record.role) + "\",\"unit_id\":" + state->unitId +
      ",\"connected\":" + (state->connected ? "true" : "false") + ",\"fresh\":" + (fresh ? "true" : "false") +
      ",\"temperature_c\":" + (fresh && state->temperatureC.valid ? String(state->temperatureC.value, 1) : String("null")) +
      ",\"humidity_pct\":" + (fresh && state->humidityPct.valid ? String(state->humidityPct.value, 1) : String("null")) +
      ",\"age_ms\":" + (state->lastResponseMs ? String(millis() - state->lastResponseMs) : String("null")) +
      ",\"last_request_ms\":" + state->lastRequestMs + ",\"last_response_ms\":" + state->lastResponseMs + ",\"response_failures\":" + state->responseFailures + "}";
  }
  return result + ']';
}
