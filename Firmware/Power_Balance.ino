/*
 * Synchronized whole-bus accounting from direct controller telemetry.
 *
 * Positive battery current means charging. The directly metered SmartShunt is
 * the camper DC-load branch, while JBD current is the whole-bank boundary.
 * Unknown source attribution is invalidated instead of being turned into a
 * believable zero. A fresh battery boundary plus measured load and direct
 * controller power may calculate the combined natural DC contribution when a
 * charger-presence input is active. The result stays labeled calculated or
 * inferred and is never split across simultaneous sources.
 */

static uint32_t powerBalanceLastServiceMs = 0;
static void integrateEnergyCounters();
static float previousNetSourceW = NAN;
static bool previousNetSourceValid = false;
static constexpr char ENERGY_SETTINGS_NAMESPACE[] = "solstice";
struct AdditionalSolarEnergyCounter {
  char id[24] = {};
  float wattHours = 0.0f;
};
struct AdditionalSolarEnergyCounterHeader {
  uint32_t magic = 0;
  uint16_t version = 0;
  uint16_t recordBytes = 0;
  uint32_t count = 0;
};
static constexpr uint32_t ADDITIONAL_SOLAR_COUNTER_MAGIC = 0x534F4C45UL;
static constexpr uint16_t ADDITIONAL_SOLAR_COUNTER_VERSION = 1;
static constexpr char ADDITIONAL_SOLAR_COUNTER_KEY[] = "solar_id_wh";
static std::vector<AdditionalSolarEnergyCounter> additionalSolarEnergyCounters;
static bool additionalSolarCounterStorageReadable = true;


static bool canonicalSolarCounterId(const char *id) {
  return id && (!strcmp(id, "TriStar60") || !strcmp(id, "SmartSolar30") || !strcmp(id, "ProStar40"));
}

static bool supportedSolarEnergyRecord(const ModularDeviceRecord *record) {
  if (!record || !record->used || !record->id[0]) return false;
  if (record->family == ModularDeviceFamily::MORNINGSTAR)
    return !strcmp(record->type, "TriStar60") || !strcmp(record->type, "ProStar40");
  return record->family == ModularDeviceFamily::VICTRON_SMARTSOLAR && !strcmp(record->type, "SmartSolar30");
}

static AdditionalSolarEnergyCounter *findAdditionalSolarEnergyCounter(const char *id) {
  if (!id || !id[0]) return nullptr;
  for (auto &counter : additionalSolarEnergyCounters) if (!strcmp(counter.id, id)) return &counter;
  return nullptr;
}

static AdditionalSolarEnergyCounter *ensureAdditionalSolarEnergyCounter(const char *id) {
  if (!id || !id[0] || strlen(id) >= sizeof(AdditionalSolarEnergyCounter{}.id) || canonicalSolarCounterId(id)) return nullptr;
  if (AdditionalSolarEnergyCounter *counter = findAdditionalSolarEnergyCounter(id)) return counter;
  additionalSolarEnergyCounters.emplace_back();
  AdditionalSolarEnergyCounter &counter = additionalSolarEnergyCounters.back();
  strlcpy(counter.id, id, sizeof(counter.id));
  return &counter;
}

static bool restoreAdditionalSolarEnergyCounters() {
  additionalSolarEnergyCounters.clear();
  const size_t length = preferences.getBytesLength(ADDITIONAL_SOLAR_COUNTER_KEY);
  if (!length) return true;
  if (length < sizeof(AdditionalSolarEnergyCounterHeader)) return false;
  std::vector<uint8_t> bytes(length);
  if (preferences.getBytes(ADDITIONAL_SOLAR_COUNTER_KEY, bytes.data(), length) != length) return false;
  AdditionalSolarEnergyCounterHeader header{};
  memcpy(&header, bytes.data(), sizeof(header));
  if (header.magic != ADDITIONAL_SOLAR_COUNTER_MAGIC || header.version != ADDITIONAL_SOLAR_COUNTER_VERSION ||
      header.recordBytes != sizeof(AdditionalSolarEnergyCounter) ||
      header.count != (length - sizeof(header)) / sizeof(AdditionalSolarEnergyCounter) ||
      (length - sizeof(header)) % sizeof(AdditionalSolarEnergyCounter)) return false;
  std::vector<AdditionalSolarEnergyCounter> restored;
  restored.reserve(header.count);
  for (uint32_t index = 0; index < header.count; ++index) {
    AdditionalSolarEnergyCounter counter{};
    memcpy(&counter, bytes.data() + sizeof(header) + index * sizeof(counter), sizeof(counter));
    if (!memchr(counter.id, '\0', sizeof(counter.id)) || !counter.id[0] || canonicalSolarCounterId(counter.id) ||
        !isfinite(counter.wattHours) || counter.wattHours < 0.0f) return false;
    for (const auto &prior : restored) if (!strcmp(prior.id, counter.id)) return false;
    restored.push_back(counter);
  }
  additionalSolarEnergyCounters.swap(restored);
  return true;
}

static String solarEnergyCounterJsonString(const char *value) {
  String output = "\"";
  if (value) for (const unsigned char *at = reinterpret_cast<const unsigned char *>(value); *at; ++at) {
    if (*at == '"' || *at == '\\') { output += '\\'; output += static_cast<char>(*at); }
    else if (*at == '\n') output += "\\n";
    else if (*at == '\r') output += "\\r";
    else if (*at == '\t') output += "\\t";
    else if (*at >= 0x20) output += static_cast<char>(*at);
  }
  return output + '"';
}

String solarEnergyCountersByIdJson() {
  String output = String("{\"TriStar60\":") + String(energyCounters.TriStar60Wh, 3) +
      ",\"SmartSolar30\":" + String(energyCounters.SmartSolar30Wh, 3) +
      ",\"ProStar40\":" + String(energyCounters.ProStar40Wh, 3);
  for (const auto &counter : additionalSolarEnergyCounters)
    output += String(",") + solarEnergyCounterJsonString(counter.id) + ":" + String(counter.wattHours, 3);
  return output + '}';
}

float systemLoadPowerW() { // Sum only fresh measured branches that are configured in the physical system.
  const float dcLoads = dcLoadMeterState.powerW();
  if (!isfinite(dcLoads)) return NAN;
  float total = dcLoads;
  if (controllerConfig.inverterShuntEnabled) {
    const float inverterLoads = inverterLoadMeterState.powerW();
    if (!isfinite(inverterLoads)) return NAN;
    total += inverterLoads;
  }
  return total;
}

static bool summedFreshSolarPower(float &watts) {
  watts=0.0f; bool any=false;
  for (const auto &controller : controllers) {
    const ModularDeviceRecord *record=findModularDevice(controller.id);
    if (record ? !record->enabled : !controller.enabled) continue;
    any=true;
    // Telemetry freshness, not command availability, establishes measured solar power.
    if (controller.safetyInhibited || !controller.chargePowerW.fresh(CONTROLLER_STALE_MS) || !isfinite(controller.chargePowerW.value)) return false;
    watts+=max(0.0f,controller.chargePowerW.value);
  }
  return any;
}

float measuredNetSolarPowerW() { // Use only solar output and the camper load branches, independent of other charging sources.
  float solarW; // The solar sum requires fresh output from every enabled charger.
  const float dcW = dcLoadMeterState.powerW(); // The configured DC branch accounts for camper DC consumption.
  const PzemAcMeterState *ac = freshConfiguredPzemAcMeter(); // The switched AC output measures loads on inverter, generator or Line Power.
  if (!isfinite(dcW) || !ac || !ac->activePowerW.fresh(CONTROLLER_STALE_MS) || !isfinite(ac->activePowerW.value)) return NAN; // Never interpret a missing branch as a load of zero.
  return summedFreshSolarPower(solarW) ? solarW - dcW - max(0.0f, ac->activePowerW.value) : NAN; // Count the AC output once and preserve negative balances.
}

void beginPowerBalance() {
  powerBalanceLastServiceMs = 0;
  powerBalanceState = PowerBalanceState{};
  naturalSourceObservations = {};
  previousNetSourceW = NAN;
  previousNetSourceValid = false;
  energyCounters = EnergyCounters{};
  loadEnergyCounters();
  energyCounters.lastUpdateMs = millis();
}

static bool validLifetimeEnergyRecord(const LifetimeEnergyRecord &record) {
  if (record.magic != 0x53455748 || record.version != 1 || record.count != 13) return false;
  for (float value : record.values) if (!isfinite(value) || value < 0.0f) return false;
  return true;
}

static bool readLifetimeEnergyRecord(LifetimeEnergyRecord &record) {
  return preferences.getBytesLength("energy_wh_v1") == sizeof(record) &&
      preferences.getBytes("energy_wh_v1", &record, sizeof(record)) == sizeof(record) &&
      validLifetimeEnergyRecord(record);
}

static String solarPeriodBase = "null"; // The period is unset until the operator explicitly starts one.
static constexpr char energyFile[] = "/Energy totals.json"; // Measured quantities are separate from the settings document.
static constexpr char energyPrevious[] = "/Energy totals.previous"; // Recover a power interruption between FAT renames.
static constexpr char energyTemporary[] = "/Energy totals.tmp"; // Verify the replacement before publishing its name.
static bool energyCardWritable = false; // Never replace unreadable accounting with defaults.
static bool energyUsingPrevious = false; // Preserve the last valid file when recovering an invalid primary.
String solarPeriodBaseJson() { return solarPeriodBase; } // Every client reads the same period baseline.
struct MeasuredEnergyField { const char *key; const char *metric; float EnergyCounters::*field; }; // Map each stored unit to its unique runtime counter.
static constexpr MeasuredEnergyField energyFields[] = {
  {"TriStar60", "TriStar60_wh", &EnergyCounters::TriStar60Wh}, // Persist TriStar60 in watt-hours.
  {"SmartSolar30", "SmartSolar30_wh", &EnergyCounters::SmartSolar30Wh}, // Persist SmartSolar30 in watt-hours.
  {"ProStar40", "ProStar40_wh", &EnergyCounters::ProStar40Wh}, // Persist ProStar40 in watt-hours.
  {"Solar total", "total_solar_wh", &EnergyCounters::totalSolarWh}, // Persist Solar total in watt-hours.
  {"Battery charge", "battery_charge_wh", &EnergyCounters::batteryChargeWh}, // Persist Battery charge in watt-hours.
  {"Battery discharge", "battery_discharge_wh", &EnergyCounters::batteryDischargeWh}, // Persist Battery discharge in watt-hours.
  {"Camper DC loads", "dc_load_wh", &EnergyCounters::dcLoadWh}, // Persist Camper DC loads in watt-hours.
  {"Inverter loads", "inverter_ac_load_wh", &EnergyCounters::inverterAcLoadWh}, // Persist Inverter loads in watt-hours.
  {"Vehicle charging", "renogy_wh", &EnergyCounters::renogyWh}, // Persist Vehicle charging in watt-hours.
  {"AC charging", "ac_charger_wh", &EnergyCounters::acChargerWh}, // Persist AC charging in watt-hours.
  {"Generator", "generator_wh", &EnergyCounters::generatorWh}, // Persist Generator in watt-hours.
  {"Battery heating", "heater_wh", &EnergyCounters::heaterWh}, // Persist Battery heating in watt-hours.
  {"Surplus heating", "water_heating_wh", &EnergyCounters::surplusHeatingWh}, // Persist Surplus heating in watt-hours.
}; // Complete the stable accounting schema.
static bool energyObjectValid(JsonObjectConst values) { // Reject malformed, negative or non-finite meter readings.
  if (values.isNull()) return false; // Missing measurements are not a zero-valued object.
  for (JsonPairConst item : values) if (!item.key().size() || item.key().size() >= sizeof(AdditionalSolarEnergyCounter{}.id) || !item.value().is<double>() || !isfinite(item.value().as<double>()) || item.value().as<double>() < 0) return false; // Validate every identity and value.
  return true; // Empty maps are valid for installations without extra sources.
}
static bool validCardEnergy(const JsonDocument &doc) { // Validate the complete snapshot before changing file or runtime ownership.
  if (doc["Version"]!=1) return false; // Reject unknown schemas.
  if (doc.containsKey("Storage cycle") && (!doc["Storage cycle"].is<uint32_t>() || !doc["Storage monitor"].is<const char *>() || strlen(doc["Storage monitor"].as<const char *>())>=sizeof(energyCounters.storageMonitor))) return false; // Reject a corrupt schedule without changing older counter formats.
  auto measured=doc["Watt hours"].as<JsonObjectConst>(); // Resolve the named meter values.
  if (!energyObjectValid(measured) || measured.size()!=sizeof(energyFields)/sizeof(*energyFields) || !energyObjectValid(doc["Other solar"].as<JsonObjectConst>())) return false; // Require every counter section.
  for (auto &field:energyFields) if (!measured[field.key].is<double>()) return false; // Detect duplicates or missing quantities.
  for (JsonPairConst item:doc["Other solar"].as<JsonObjectConst>()) if (canonicalSolarCounterId(item.key().c_str())) return false; // A duplicate canonical source would otherwise overwrite a restored quantity.
  return doc["Period started"].is<bool>() && energyObjectValid(doc["Period baseline"].as<JsonObjectConst>()) && (doc["Period started"]==true || !doc["Period baseline"].size()); // Absence of a reset must remain explicit.
}
static bool readEnergyCard(const char *path, JsonDocument &doc) { // Read only a bounded and complete accounting record.
  File f=SD_MMC.open(path,FILE_READ); if (!f || !f.size() || f.size()>32768) return false; // Bound damaged or unrelated files.
  return !deserializeJson(doc,f) && validCardEnergy(doc); // Restore only after checking every quantity.
} // Release the file after validating the whole document.
static bool restoreCardEnergy() { // Called after early SD startup, before integrating the first sample.
  HistoryStorageGuard guard; if (!guard.acquired() || !sdCardOnline) return false; // Legacy import is read-only if the card is absent.
  const bool current=SD_MMC.exists(energyFile),previous=SD_MMC.exists(energyPrevious); // Distinguish absent data from an unreadable existing record.
  if (!current && !previous) { energyCardWritable=true; return false; } // A first install may seed from the old verified meter values.
  JsonDocument doc; if (!current || !readEnergyCard(energyFile,doc)) { if (!previous || !readEnergyCard(energyPrevious,doc)) { logEvent("warning","energy_counters","Recorded energy needs card recovery"); return true; } energyUsingPrevious=true; } // Preserve both files when neither is valid.
  for (auto &field:energyFields) energyCounters.*(field.field)=doc["Watt hours"][field.key].as<float>(); // Restore every measured lifetime counter.
  energyCounters.storageCycleEpoch=doc["Storage cycle"]|0U; // Reboot does not initiate a new full charge.
  strlcpy(energyCounters.storageMonitor,doc["Storage monitor"]|"",sizeof(energyCounters.storageMonitor)); // Older cards begin with no schedule.
  additionalSolarEnergyCounters.clear(); // Replace all auxiliary sources as one record.
  for (JsonPairConst item:doc["Other solar"].as<JsonObjectConst>()) { auto *counter=ensureAdditionalSolarEnergyCounter(item.key().c_str()); if (!counter) return true; counter->wattHours=item.value().as<float>(); } // Preserve exact device identities.
  if (doc["Period started"]==true) { String encoded; if (!serializeJson(doc["Period baseline"],encoded)) return true; solarPeriodBase=std::move(encoded); } // Publish the verified baseline.
  energyCardWritable=true; return true; // A verified SD record takes precedence over older NVS readings.
}
static bool encodeCardEnergy(const String &period, String &encoded) { // Freeze the meter values and period from the same control state.
  if (!energyCardWritable || !additionalSolarCounterStorageReadable) return false; // Never prepare default data over unreadable measurements.
  JsonDocument doc,base; doc["Version"]=1; auto measured=doc["Watt hours"].to<JsonObject>(); // Write a human-readable versioned snapshot.
  for (auto &field:energyFields) measured[field.key]=energyCounters.*(field.field); // Preserve all existing lifetime quantities.
  if (energyCounters.storageCycleEpoch) {doc["Storage cycle"]=energyCounters.storageCycleEpoch;doc["Storage monitor"]=energyCounters.storageMonitor;} // Use the existing measured-data checkpoint without saving settings in the control loop.
  auto other=doc["Other solar"].to<JsonObject>(); for (const auto &counter:additionalSolarEnergyCounters) other[counter.id]=counter.wattHours; // Preserve extra charger identities.
  doc["Period started"]=period!="null"; if (period=="null") doc["Period baseline"].to<JsonObject>(); else { if (deserializeJson(base,period) || !energyObjectValid(base.as<JsonObjectConst>())) return false; doc["Period baseline"].set(base.as<JsonObjectConst>()); } // Store the baseline in the same transaction.
  if (doc.overflowed() || !validCardEnergy(doc)) return false; // Invalid quantities or allocation failure must not replace the last good record.
  encoded = ""; const size_t expected=measureJson(doc); if (!expected || expected>32768 || !encoded.reserve(expected+1) || serializeJson(doc,encoded)!=expected) return false; // Preserve exact bytes for readback without comparing rounded floats.
  return true; // The caller owns the complete validated JSON bytes.
}
bool captureLifetimeEnergy(String &encoded) { return encodeCardEnergy(solarPeriodBase, encoded); } // Snapshot the current period without an SD operation.
bool writeCapturedLifetimeEnergy(const String &encoded) { // Caller owns the recursive storage guard throughout write, verification and replacement.
  if (!sdCardOnline || !energyCardWritable || cardMaintenanceBlocksWrites()) return false; // Refuse unavailable or paused storage.
  const size_t expected = encoded.length(); if (!expected || expected > 32768) return false; // Reject incomplete captures before opening the temporary file.
  File f=SD_MMC.open(energyTemporary,FILE_WRITE); if (!f) return false; bool written=f.print(encoded)==expected; f.close(); // Flush the candidate before reading it back.
  if (!written) return false; // Leave the previous record intact after a partial write.
  File verify=SD_MMC.open(energyTemporary,FILE_READ); if (!verify || verify.size()!=expected) return false; // Detect partial or trailing bytes.
  for (size_t offset=0; offset<expected;) { uint8_t chunk[128]; size_t count=std::min(sizeof(chunk),expected-offset); if (verify.read(chunk,count)!=count || memcmp(chunk,encoded.c_str()+offset,count)) return false; offset+=count; } // Compare all bytes without a second large allocation.
  verify.close(); // Release the FAT file before its rename.
  if (SD_MMC.exists(energyFile)) { if (energyUsingPrevious) { if (!SD_MMC.remove(energyFile)) return false; } else { if (SD_MMC.exists(energyPrevious) && !SD_MMC.remove(energyPrevious)) return false; if (!SD_MMC.rename(energyFile,energyPrevious)) return false; } } // Maintain a valid copy while publishing.
  if (!SD_MMC.rename(energyTemporary,energyFile)) return false; // Startup can still restore the previous complete record.
  energyUsingPrevious=false; if (SD_MMC.exists(energyPrevious)) SD_MMC.remove(energyPrevious); return true; // Only the committed accounting file remains after success.
} // Complete stored measurement replacement.
static bool writeCardEnergy(const String &period) { // Explicit saves and period resets must publish after any older periodic request.
  HistoryStorageGuard guard(5000); if (!guard.acquired()) return false; // Wait for a previous writer without admitting overlapping file replacement.
  finishPeriodicEnergyLocked(); // Publish an earlier complete snapshot before writing the newer state.
  String encoded; return encodeCardEnergy(period, encoded) && writeCapturedLifetimeEnergy(encoded); // Commit the same verified format used by periodic saves.
}
bool resetSolarPeriod() { // Capture a user-selected baseline without changing charger hardware.
  const String base=solarEnergyCountersByIdJson(); if (!writeCardEnergy(base)) return false; // Commit the baseline with its matching live totals.
  solarPeriodBase=base; return true; // Publish only the durable baseline.
}
static void recoverLoggedEnergyTail() { // Import the last fully recorded legacy accounting samples on the first SD checkpoint only.
  HistoryStorageGuard guard; if (!guard.acquired() || !sdCardOnline || !energyCardWritable) return; // Never read an unavailable or suspect card during migration.
  File file=SD_MMC.open("/trends.csv",FILE_READ); if (!file || !file.size()) return; // A fresh installation may have no logged samples.
  const size_t length=std::min<size_t>(file.size(),32768U),offset=file.size()-length; // Limit first boot work to the end of the current minute log.
  std::unique_ptr<char,decltype(&free)> buf(static_cast<char *>(ps_malloc(length+1)),&free); // Keep the migration read out of the network heap.
  if (!buf || !file.seek(offset) || file.read(reinterpret_cast<uint8_t *>(buf.get()),length)!=length) return; // Do not apply partial card reads.
  buf.get()[length]=0; char *line=buf.get(); if (offset) { line=strchr(line,'\n'); if (!line) return; ++line; } // Discard a row that began before the selected tail.
  while (char *end=strchr(line,'\n')) { *end=0; char *metric=strstr(line,",counters,"); // Only existing Solstice accounting records can seed life totals.
    if (metric) { metric+=10; char *value=strchr(metric,','); if (value) { *value++=0; char *unit=nullptr; float wh=strtof(value,&unit); // Match numeric watt-hour data exactly.
      if (unit!=value && !strncmp(unit,",Wh,",4) && isfinite(wh) && wh>=0) for (const auto &field:energyFields) if (!strcmp(metric,field.metric)) energyCounters.*(field.field)=std::max(energyCounters.*(field.field),wh); // Never roll back a higher valid legacy reading.
    } } line=end+1; // Advance to the next complete CSV row.
  } // Ignore an incomplete final row.
}
void loadEnergyCounters() { // Prefer the measured SD record and import legacy readings on first use.
  if (restoreCardEnergy()) return; // Loading a damaged card never restores stale settings or totals.
  if (!preferences.begin(ENERGY_SETTINGS_NAMESPACE, true)) { recoverLoggedEnergyTail(); return; } // Import logged values when no previous NVS record exists.
  LifetimeEnergyRecord saved;
  const bool packed = readLifetimeEnergyRecord(saved);
  energyCounters.TriStar60Wh = packed ? saved.values[0] : preferences.getFloat("wh_ts60", 0.0f);
  energyCounters.SmartSolar30Wh = packed ? saved.values[1] : preferences.getFloat("wh_ss30", 0.0f);
  energyCounters.ProStar40Wh = packed ? saved.values[2] : preferences.getFloat("wh_ps40", 0.0f);
  energyCounters.totalSolarWh = packed ? saved.values[3] : preferences.getFloat("wh_solar_total", 0.0f);
  energyCounters.batteryChargeWh = packed ? saved.values[4] : preferences.getFloat("wh_batt_charge", 0.0f);
  energyCounters.batteryDischargeWh = packed ? saved.values[5] : preferences.getFloat("wh_batt_out", 0.0f);
  energyCounters.dcLoadWh = packed ? saved.values[6] : preferences.getFloat("counter_dc_load", 0.0f);
  energyCounters.inverterAcLoadWh = packed ? saved.values[7] : preferences.getFloat("wh_inverter", 0.0f);
  energyCounters.renogyWh = packed ? saved.values[8] : preferences.getFloat("counter_renogy", 0.0f);
  energyCounters.acChargerWh = packed ? saved.values[9] : preferences.getFloat("counter_shore", 0.0f); // Recover AC charger energy from pre-packed installations.
  energyCounters.generatorWh = packed ? saved.values[10] : preferences.getFloat("wh_generator", 0.0f);
  energyCounters.heaterWh = packed ? saved.values[11] : preferences.getFloat("counter_heater", 0.0f);
  energyCounters.surplusHeatingWh = packed ? saved.values[12] : preferences.getFloat("wh_water_heat", 0.0f);
  additionalSolarCounterStorageReadable = restoreAdditionalSolarEnergyCounters();
  preferences.end();
  recoverLoggedEnergyTail(); // Preserve recent committed minute readings even where legacy NVS writes failed.
}

bool saveEnergyCounters() { // Save the existing accounting cadence to its measured-data file.
  static bool reported=false; const bool saved=writeCardEnergy(solarPeriodBase); // Persist every counter with its shared period.
  if (!saved && !reported && !cardMaintenanceBlocksWrites()) logEvent("warning","energy_counters","Recorded energy could not be saved to the memory card"); // Report the first failure without flooding Events.
  reported=!saved; return saved; // A later successful checkpoint clears the fault episode.
}

const char *naturalSourceName(size_t index) { // Return the stable name of a naturally transitioning source.
  static const char *const names[] = {"renogy", "ac_charger", "generator"};
  return index < 3 ? names[index] : "unknown";
}

static bool localInputFresh(bool known, uint32_t sampleMs) {
  return known && sampleMs && static_cast<uint32_t>(millis() - sampleMs) <= BATTERY_STALE_MS;
}

static bool renogyInputFresh() {
  return localInputFresh(localIoState.vehiclePowerAvailableKnown, localIoState.vehiclePowerSampleMs);
}

static bool sourceBInputFresh() {
  return localInputFresh(localIoState.bAcPresentKnown, localIoState.bAcPresentSampleMs);
}

static bool acChargerOutputFresh(bool *enabled = nullptr) {
  const uint8_t channel = controllerConfig.acChargerOutputChannel;
  if (!channel || channel > 8 || !localIoState.outputLatchKnown) return false;
  const bool active = localIoState.outputLatchHigh[channel - 1] == controllerConfig.acChargerOutputActiveHigh;
  if (enabled) *enabled = active;
  return true;
}

static bool generatorInputFresh() {
  return localInputFresh(localIoState.generatorRunningKnown, localIoState.generatorSampleMs);
}

static bool naturalSourceEnabled(size_t index) {
  if (index == 0) {
    const ModularDeviceRecord *record = findModularDevice("renogy");
    return record && record->enabled;
  }
  if (index == 1) return controllerConfig.acChargerOutputChannel != 0;
  if (index == 2) return controllerConfig.generatorInstalled;
  return false;
}

static bool naturalSourceOutputFresh(size_t index) {
  if (index == 0) {
    const ModularDeviceRecord *record = findModularDevice("renogy");
    if (!record || !record->enabled) return false;
    uint8_t input = 0, output = 0;
    if (!localDeviceChannels(*record, input, output) || !output) return false;
    bool known = false;
    (void)boardOutputLogicalEnabled(output, localDeviceOutputActiveHigh(*record), known);
    return known;
  }
  if (index == 1 || index == 2) return acChargerOutputFresh();
  return false;
}

static bool naturalSourceFeedbackFresh(size_t index) {
  if (!naturalSourceEnabled(index)) return true;
  if (index == 0) return renogyInputFresh() && naturalSourceOutputFresh(index);
  if (index == 1) return sourceBInputFresh() && naturalSourceOutputFresh(index);
  if (index == 2) return generatorInputFresh() && sourceBInputFresh() && naturalSourceOutputFresh(index);
  return false;
}

static bool naturalTransitionInputsFresh() {
  for (size_t index = 0; index < naturalSourceObservations.size(); ++index) {
    if (!naturalSourceFeedbackFresh(index)) return false;
  }
  return true;
}

static bool naturalSourceActive(size_t index) { // Resolve only the state that is valid for each external source.
  if (!naturalSourceEnabled(index)) return false;
  if (index == 0) return renogyInputFresh() && naturalSourceOutputFresh(index) && localIoState.vehiclePowerAvailable;
  if (index == 1) {
    bool chargerEnabled = false;
    return acChargerSourcePermitted() && acChargerOutputFresh(&chargerEnabled) && chargerEnabled &&
        !(generatorState.runningKnown && generatorState.running);
  }
  if (index == 2) {
    bool chargerEnabled = false;
    return generatorInputFresh() && acChargerSourcePermitted() &&
        generatorState.runningKnown && generatorState.running && generatorState.phase >= GeneratorPhase::WARMUP &&
        acChargerOutputFresh(&chargerEnabled) && chargerEnabled;
  }
  return false;
}

static void updateNaturalSourceTransitions(bool inputsFresh, float netSourceW) { // Measure natural source transitions after a synchronized settle interval.
  static bool initialized = false;
  if (!inputsFresh) return;
  if (!initialized) {
    for (size_t index = 0; index < naturalSourceObservations.size(); ++index) naturalSourceObservations[index].active = naturalSourceActive(index);
    initialized = true;
  }
  bool anotherPending = false;
  for (const NaturalSourceObservation &observation : naturalSourceObservations) anotherPending = anotherPending || observation.pending;
  for (size_t index = 0; index < naturalSourceObservations.size(); ++index) {
    NaturalSourceObservation &observation = naturalSourceObservations[index];
    const bool active = naturalSourceActive(index);
    if (!observation.pending && active != observation.active && !anotherPending) {
      observation.pending = true;
      observation.transitionMs = millis();
      observation.preNetSourceW = previousNetSourceValid ? previousNetSourceW : netSourceW;
      observation.quality = MeasurementQuality::UNKNOWN;
      snprintf(observation.result, sizeof(observation.result), "%s transition settling", active ? "Source on" : "Source off");
      observation.active = active;
      anotherPending = true;
      logEvent("info", "source_transition", String(naturalSourceName(index)) + (active ? " became active; measuring" : " became inactive; measuring"));
    } else if (observation.pending && active != observation.active) {
      observation.pending = false;
      observation.quality = MeasurementQuality::INVALID;
      strlcpy(observation.result, "Source changed again before settling", sizeof(observation.result));
      logEvent("warning", "source_transition", String(naturalSourceName(index)) + " transition invalidated");
    }
    if (observation.pending && millis() - observation.transitionMs >= observation.settledMs) {
      observation.postNetSourceW = netSourceW;
      const float delta = observation.active ? observation.postNetSourceW - observation.preNetSourceW : observation.preNetSourceW - observation.postNetSourceW;
      observation.deltaW = delta;
      observation.confidence = isfinite(delta) && delta >= 0.0f && delta < 10000.0f ? 0.82f : 0.0f;
      observation.quality = observation.confidence > 0.0f ? MeasurementQuality::MEASURED : MeasurementQuality::INVALID;
      observation.pending = false;
      if (observation.quality == MeasurementQuality::MEASURED) {
        if (index == 0) powerBalanceState.learnedRenogyPowerW.set(delta);
        else if (index == 1) powerBalanceState.learnedAcChargerPowerW.set(delta);
        else { powerBalanceState.learnedGeneratorPowerW.set(delta); generatorState.characterizedPowerW = delta; }
        observation.count++;
        observation.lastTestEpoch = systemEpoch();
        snprintf(observation.result, sizeof(observation.result), "Measured %.0f W after %lu ms", delta, static_cast<unsigned long>(observation.settledMs));
        logEvent("info", "source_transition", String(naturalSourceName(index)) + " step result: " + observation.result);
      } else {
        strlcpy(observation.result, "Transition result invalid", sizeof(observation.result));
        logEvent("warning", "source_transition", String(naturalSourceName(index)) + " step result invalid");
      }
    }
  }
  previousNetSourceW = netSourceW;
  previousNetSourceValid = true;
}

static void observeBatteryHeaterDraw(){ // Reconcile the real battery reports independently of the two-second energy integrator.
  auto &draw=batteryState.heaterDraw; // The house pack alone owns this comparison.
  const uint32_t at=batteryState.jbdSampleMs,now=millis(); // A basic Bluetooth response is the trigger.
  if(!at || now-at>3000UL || !batteryState.jbdFresh() || !batteryState.hardwareIdLive){draw.reset();return;} // Reject missing, disconnected or replaced equipment.
  if(draw.stamp==at)return; // Do not poll equipment or rescan the registry on repeated control passes.
  const auto bank=BatteryBankReading::read(); // Use the selected signed current, not an inverter branch.
  const bool primary=bank.device && bank.device->family==ModularDeviceFamily::JBD_BATTERY && jbdReadingFor(bank.device->id)==&batteryState; // An external bank shunt cannot see internal heater draw.
  bool usable=primary && isfinite(bank.watts) && naturalTransitionInputsFresh(); // Do not confuse an active charger with a lost measurement.
  const bool mixed=naturalSourceActive(0)||naturalSourceActive(1)||naturalSourceActive(2); // These sources lack a dedicated metered DC contribution.
  float solar=0; // Only configured direct sources contribute.
  for(const auto &c:controllers){ // Require current readings from every enabled solar charger.
    const auto *record=findModularDevice(c.id); // Ignore unassigned slots.
    if(!record || !record->enabled)continue; // Disabled hardware plays no part.
    if(!c.chargePowerW.fresh(4500UL) || !isfinite(c.chargePowerW.value)){usable=false;break;} // Never substitute zero for a missed poll.
    solar+=max(0.0f,c.chargePowerW.value); // Sum delivered DC power once.
  } // End solar observations.
  const bool metered=dcLoadMeterState.fresh(); // A consistently unmetered panel remains in the preheat reference.
  float loads=metered?dcLoadMeterState.powerW():0.0f; // A missing meter is not published as a measured zero.
  if(controllerConfig.inverterShuntEnabled){ // Count only DC input to the inverter.
    if(!inverterLoadMeterState.currentA.fresh(3000UL))usable=false; // Avoid subtracting old demand after a change.
    loads+=inverterLoadMeterState.powerW(); // Downstream AC is already included.
  } // End metered draw.
  const bool timed=batteryState.heaterEnergyAccepted && now-batteryState.heaterEnergyTxMs<JbdSession::JBD_TIMED_HEATER_WINDOW_MS; // Keep the final accepted interval after a release.
  const bool active=timed || (batteryState.heaterStateKnown && batteryState.heaterOn); // A request without an acknowledgement is not evidence.
  if(!usable || !isfinite(loads) || (!active && !batteryState.heaterStateKnown)){draw.reset();draw.stamp=at;return;} // Invalidate ambiguous readings without waiting in the control loop.
  draw.observe(at,active,metered,solar-loads-bank.watts,mixed); // Use the change in residual, never the absolute residual, as the heat estimate.
} // The estimator has no command path.

void servicePowerBalance() {
  observeBatteryHeaterDraw(); // Process each new pack sample before the existing counter update.
  if (millis() - powerBalanceLastServiceMs < 2000UL) return;
  powerBalanceLastServiceMs = millis();
  integrateEnergyCounters();
  float solarPowerW = NAN;
  const bool solarFresh = summedFreshSolarPower(solarPowerW);
  const auto bank=BatteryBankReading::read(); // One whole-bank measurement for residual calculations.
  const bool batteryFresh=isfinite(bank.watts); // Do not estimate contribution with stale or incomplete bank feedback.
  const float loadPowerW = systemLoadPowerW();
  const bool loadFresh = isfinite(loadPowerW);
  powerBalanceState.directSolarPowerW.set(solarFresh ? solarPowerW : NAN);
  powerBalanceState.calculatedRenogyPowerW.set(NAN);
  powerBalanceState.calculatedAcChargerPowerW.set(NAN);
  powerBalanceState.calculatedGeneratorPowerW.set(NAN);
  powerBalanceState.calculatedNaturalPowerW.set(NAN);
  strlcpy(powerBalanceState.naturalSourceAttribution, "unknown", sizeof(powerBalanceState.naturalSourceAttribution));
  powerBalanceState.quality = MeasurementQuality::UNKNOWN;
  if (!solarFresh || !batteryFresh || !loadFresh) return;

  // JBD_BMS owns the battery-boundary power sample. This accounting value is
  // never used to manufacture a controller reading or to make a charge decision.
  const float batteryPowerW=bank.watts; // Branch readings are already accounted for in the load total.
  const float residualW = batteryPowerW + loadPowerW - solarPowerW;
  powerBalanceState.quality = MeasurementQuality::CALCULATED;
  const bool sourceFeedbackComplete = naturalTransitionInputsFresh();
  updateNaturalSourceTransitions(sourceFeedbackComplete, residualW);

  const bool generatorCharging = naturalSourceActive(2);
  const bool acChargerCharging = naturalSourceActive(1);
  const bool renogyCharging = naturalSourceActive(0);
  const uint8_t activeSources = static_cast<uint8_t>(generatorCharging) + static_cast<uint8_t>(acChargerCharging) + static_cast<uint8_t>(renogyCharging);
  const float naturalPowerW = max(0.0f, residualW);
  if (activeSources == 1 && sourceFeedbackComplete) {
    powerBalanceState.calculatedNaturalPowerW.set(naturalPowerW);
    powerBalanceState.quality = MeasurementQuality::INFERRED;
    if (generatorCharging) {
      powerBalanceState.calculatedGeneratorPowerW.set(naturalPowerW);
      generatorState.characterizedPowerW = naturalPowerW;
      strlcpy(powerBalanceState.naturalSourceAttribution, "generator", sizeof(powerBalanceState.naturalSourceAttribution));
    } else if (acChargerCharging) {
      powerBalanceState.calculatedAcChargerPowerW.set(naturalPowerW);
      strlcpy(powerBalanceState.naturalSourceAttribution, "ac_charger", sizeof(powerBalanceState.naturalSourceAttribution));
    } else {
      powerBalanceState.calculatedRenogyPowerW.set(naturalPowerW);
      strlcpy(powerBalanceState.naturalSourceAttribution, "renogy", sizeof(powerBalanceState.naturalSourceAttribution));
    }
  } else if (activeSources > 1) {
    powerBalanceState.calculatedNaturalPowerW.set(naturalPowerW);
    strlcpy(powerBalanceState.naturalSourceAttribution, "combined", sizeof(powerBalanceState.naturalSourceAttribution));
    powerBalanceState.quality = MeasurementQuality::INFERRED;
  } else if (activeSources == 1) {
    powerBalanceState.calculatedNaturalPowerW.set(naturalPowerW);
    strlcpy(powerBalanceState.naturalSourceAttribution, "unknown", sizeof(powerBalanceState.naturalSourceAttribution));
    powerBalanceState.quality = MeasurementQuality::INFERRED;
  }
}

static void integrateHeaterEnergyCounter(float hours) {
  const float watts = batteryHeaterEstimatedPowerW();
  if (isfinite(watts) && isfinite(hours) && hours > 0.0f) energyCounters.heaterWh += watts * hours;
}

static void integrateEnergyCounters() {
  const uint32_t now = millis();
  if (!energyCounters.lastUpdateMs) { energyCounters.lastUpdateMs = now; return; }
  const uint32_t elapsed = now - energyCounters.lastUpdateMs;
  energyCounters.lastUpdateMs = now;
  if (elapsed == 0 || elapsed > 10000UL) return;
  const float hours = elapsed / 3600000.0f;
  // Energy counters accept only fresh direct controller readings. A missing
  // transport contributes zero for this interval and stays visibly unavailable
  // in the live state; learned and residual values are never substituted.
  float solar[3] = {0, 0, 0};
  static const char *const ids[] = {"TriStar60", "SmartSolar30", "ProStar40"};
  for (size_t index = 0; index < 3; ++index) {
    ControllerState *controller = findController(ids[index]);
    const ModularDeviceRecord *record=findModularDevice(ids[index]);
    if (controller && record && record->enabled && controller->chargePowerW.fresh(CONTROLLER_STALE_MS) && isfinite(controller->chargePowerW.value)) {
      solar[index] = max(0.0f, controller->chargePowerW.value); // Measured energy does not require an available command connection.
    }
  }
  energyCounters.TriStar60Wh += solar[0] * hours;
  energyCounters.SmartSolar30Wh += solar[1] * hours;
  energyCounters.ProStar40Wh += solar[2] * hours;
  float additionalSolarW = 0.0f;
  for (const ControllerState &controller : controllers) {
    if (canonicalSolarCounterId(controller.id)) continue;
    const ModularDeviceRecord *record = findModularDevice(controller.id);
    if (!supportedSolarEnergyRecord(record) || !record->enabled) continue;
    AdditionalSolarEnergyCounter *counter = ensureAdditionalSolarEnergyCounter(controller.id);
    if (!counter || !controller.chargePowerW.fresh(CONTROLLER_STALE_MS) || !isfinite(controller.chargePowerW.value)) continue;
    const float watts = max(0.0f, controller.chargePowerW.value);
    counter->wattHours += watts * hours;
    additionalSolarW += watts;
  }
  energyCounters.totalSolarWh += (solar[0] + solar[1] + solar[2] + additionalSolarW) * hours;
  const float bankPower=BatteryBankReading::read().watts; // Integrate only the selected signed bank measurement.
  if (isfinite(bankPower)) { // A missing measurement contributes no fabricated energy.
    if (bankPower>=0) energyCounters.batteryChargeWh+=bankPower*hours; // Charging enters the bank.
    else energyCounters.batteryDischargeWh-=bankPower*hours; // Report discharged energy as a positive quantity.
  } // Existing lifetime counters survive a sensor change.
  const float dcLoads = dcLoadMeterState.powerW();
  if (isfinite(dcLoads)) energyCounters.dcLoadWh += dcLoads * hours;
  if (controllerConfig.inverterShuntEnabled) {
    const float inverterLoads = inverterLoadMeterState.powerW();
    if (isfinite(inverterLoads)) energyCounters.inverterAcLoadWh += inverterLoads * hours;
  }
  if (powerBalanceState.calculatedRenogyPowerW.fresh(CONTROLLER_STALE_MS)) energyCounters.renogyWh += powerBalanceState.calculatedRenogyPowerW.value * hours;
  if (powerBalanceState.calculatedAcChargerPowerW.fresh(CONTROLLER_STALE_MS)) energyCounters.acChargerWh += powerBalanceState.calculatedAcChargerPowerW.value * hours;
  if (powerBalanceState.calculatedGeneratorPowerW.fresh(CONTROLLER_STALE_MS)) energyCounters.generatorWh += powerBalanceState.calculatedGeneratorPowerW.value * hours;
  integrateHeaterEnergyCounter(hours);
}
