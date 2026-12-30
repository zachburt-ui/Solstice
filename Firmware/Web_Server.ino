#include <cJSON.h> // Use the JSON parser already supplied by the ESP32 core.
#include <sys/stat.h> // Read FAT directory-entry sizes without opening each data file.
#include <Update.h> // Write only the inactive application slot, using the same validated updater as ArduinoOTA.
#include <esp_image_format.h> // Use the core application's image-header magic and validation definitions.
#include <mbedtls/base64.h> // Carry bounded binary chunks safely through WebServer's text-body parser.
#include <mbedtls/md.h> // Authenticate each private request.
#include <mbedtls/ecp.h> // Establish a dedicated controller and owner key.
#include <fcntl.h> // Create only an exclusive, checked management key file.
#include <bootloader_random.h> // Use physical entropy before ADC and radio initialization.
#include <mbedtls/sha256.h> // Bind each private settings request to its exact body.
#include <esp_random.h> // Generate unpredictable one-use settings challenges.
/*
 * Embedded local dashboard and JSON API for the Waveshare ESP32-S3-POE-ETH-8DI-8RO.
 *
 * The overview receives a live snapshot over either Ethernet or Wi-Fi. Device
 * detail, configuration, logs, generator control, and reserved heater status
 * remain available through the same local interface. Secrets are never
 * returned by read endpoints.
 */
#include <miniz.h> // Inflate a dashboard for clients that request plain HTML.
#include <esp_rom_crc.h> // Check the gzip trailer before publishing card content.
#include <mbedtls/pk.h> // Verify releases using the public half of the dashboard publisher key.

#include <esp_system.h>
#include <freertos/FreeRTOS.h> // Use the board scheduler for the isolated web-service task.
#include <freertos/task.h> // Expose task creation and cooperative delay for HTTP servicing.
#include <freertos/idf_additions.h> // Keep the migration worker stack in internal DMA-capable memory.

uint16_t createTrendExactHistoryJob(const String &pairsJson, uint32_t fromEpoch, uint32_t toEpoch, String &responseBody);
uint16_t createTrendPlotJob(const String &pairsJson,uint32_t fromEpoch,uint32_t toEpoch,uint8_t mode,String &responseBody); // Bounded display-only History job.
uint16_t createTrendBatteryLevelsJob(uint32_t fromEpoch,uint32_t toEpoch,String &responseBody); // Request daily closing levels on the shared worker.
uint16_t createTrendBatteryDaysJob(uint32_t fromEpoch,uint32_t toEpoch,String &responseBody); // The existing History worker owns the daily battery reduction.
uint16_t pollTrendExactHistoryPage(uint32_t id, uint32_t ack, String &body, uint32_t &page, bool &complete);

static std::atomic<bool> browserFirmwareActive{false}; // HTTP session ownership is shared with the control task timeout.
static TaskHandle_t webServerTaskHandle = nullptr; // Keep the dedicated core-0 HTTP task handle for fallback decisions.
static volatile bool webServerListening = false; // Keep the measured TCP bind state separate from task creation.
static uint32_t nextWebServerAttemptMs = 0; // Retry a failed bind without blocking the controller startup.
static constexpr uint32_t WEB_SERVER_RETRY_MS = 5000; // Keep listener retries bounded while a network interface comes online.
static constexpr uint32_t SETTINGS_CONTROL_LOCK_WAIT_MS = 5000; // Allow bounded charger exchanges to finish before refusing a settings transaction.
static constexpr size_t DASHBOARD_RESPONSE_CHUNK_BYTES = 1024; // Keep each flash-to-network write below the Wi-Fi send-buffer pressure measured on the large dashboard.
static constexpr UBaseType_t WEB_SERVER_TASK_PRIORITY = tskIDLE_PRIORITY; // Share core 0 with its idle task while Arduino Stream parsing can spin without a cooperative yield.
static uint32_t webStateWaitMs = 0, webLongestStateWaitMs = 0, webStateTimeouts = 0; // Only the HTTP task owns and reports these request counters.
static uint32_t webHoldStartUs = 0, webMaxHoldUs = 0, webMaxHoldAtMs = 0; // Measure uninterrupted HTTP ownership, excluding unlocked work and lock reacquisition.
static const char *webHoldRoute = nullptr, *webLongestRoute = "none"; // Only fixed route labels enter the diagnostics.
static uint32_t dashboardMaxVerifyUs = 0, dashboardVerifyPasses = 0, dashboardVerifyCount = 0; // Report progress through the longest dashboard verification.
static void recordWebHold() { // Called by the HTTP worker immediately before it releases controller state.
  if (!webHoldRoute) return; // Outside the parsed request handler there is no interval to attribute.
  const uint32_t elapsed = micros() - webHoldStartUs; // Unsigned subtraction handles timer wrap.
  if (elapsed > webMaxHoldUs) { webMaxHoldUs = elapsed; webMaxHoldAtMs = millis(); webLongestRoute = webHoldRoute; } // Keep duration and identity from the same hold.
} // Never log to storage from the request lock.
static void servicePrivateSettingsUpload(); // Retire abandoned private upload buffers on the owning web task.
static void serviceDashboardStage(); // Expire abandoned dashboard uploads on the same serialized worker.
static void servicePendingNetworkSettingsEdit();
static void serviceDeferredSettingsSave(); // Persist serial-origin settings after the control loop releases its lock.
uint16_t pollTrendHistoryJobProgressive(uint32_t id, String &responseBody, const String *&completedArray); // Expose the opt-in provisional History poll without changing the shared declaration set.
static std::atomic<uint32_t> deferredSettingsRequested{0}, deferredSettingsCompleted{0}; // Keep later serial-origin saves pending when one is already in progress.

static void webServerTask(void *) { // Keep HTTP servicing independent from slow BLE and charger polling passes.
  for (;;) { // Continue serving requests for the lifetime of the firmware.
    serviceWebTaskDiagnostics(); // Record actual HTTP-task liveness before waiting for shared state.
    servicePrivateSettingsUpload(); // Clear an abandoned private settings upload even if the listener goes offline.
    serviceDashboardStage(); // Reclaim a temporary file even when no more browser requests arrive.
    if (!browserFirmwareActive) serviceOtaTransport(); // One worker serializes HTTP and command-line updates without blocking control.
    if (webServerListening) webServer.handleClient(); // Service user requests before considering wired path recovery.
    serviceWiredChargerRecovery(browserFirmwareActive.load() || Update.isRunning()); // The network task owns the existing driver and cannot interrupt an upload. // Let parser waits run without the application-state mutex; the request middleware locks only after parsing.
    vTaskDelay(pdMS_TO_TICKS(2)); // Yield at the same short cadence as the proven working controller web task.
  }
}

static void startWebServerListener() { // Bind the HTTP listener only after a real network interface has an address.
  if (webServerListening || (!wifiOnline && !ethernetOnline && !wifiHotspotOnline())) return;
  webServer.begin(); // Ask the underlying NetworkServer to bind and listen on port 80.
  webServerListening = webServer.listening(); // Capture the actual bind/listen result instead of assuming begin() succeeded.
  nextWebServerAttemptMs = millis() + WEB_SERVER_RETRY_MS; // Keep a bounded retry point for a failed bind.
  if (webServerListening) logEvent("info", "web", String("HTTP listener bound on port 80 via ") + (wifiOnline ? "Wi-Fi" : ethernetOnline ? "Ethernet" : "Wi-Fi hotspot"));
  else logEvent("error", "web", "HTTP listener bind failed; retry scheduled"); // Preserve the failure evidence for serial and logs.
  if (webServerListening && !webServerTaskHandle) { // Start the proven core-0 service only after the listener is real.
    const BaseType_t taskResult = xTaskCreatePinnedToCore(webServerTask, "solstice-web", 12288, nullptr, WEB_SERVER_TASK_PRIORITY, &webServerTaskHandle, 0); // Keep HTTP on core 0 at idle priority so higher-priority control and OTA work remain schedulable during parser waits.
    if (taskResult == pdPASS) logEvent("info", "web", "HTTP service task started on core 0"); // Record the scheduling boundary used by the working reference sketch.
    else { webServerTaskHandle = nullptr; logEvent("error", "web", "HTTP service task could not start; loop fallback remains active"); } // Preserve a working fallback if task memory is unavailable.
  }
}

// Use the JSON parser shipped with the ESP32 core so quoted names and passwords
// retain their exact bytes and nested text cannot masquerade as a settings key.
static String jsonField(const String &body, const char *field) {
  cJSON *object = cJSON_Parse(body.c_str());
  if (!object) return "";
  const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, field);
  String result;
  if (cJSON_IsString(value) && value->valuestring) result = value->valuestring;
  else if (cJSON_IsBool(value)) result = cJSON_IsTrue(value) ? "true" : "false";
  else if (cJSON_IsNumber(value)) {
    char *number = cJSON_PrintUnformatted(value);
    if (number) { result = number; cJSON_free(number); }
  }
  cJSON_Delete(object);
  return result;
}

static bool readBatteryPairing(const String &body,bool battery,String &model,uint8_t &revision,bool &supplied) { // Read both JBD identity fields as a single optional change.
  cJSON *doc=cJSON_Parse(body.c_str()); // Do not coerce text, booleans or fractional versions to numbers.
  if (!doc || !cJSON_IsObject(doc)) { cJSON_Delete(doc); return false; } // No partial updates from damaged request bodies.
  const cJSON *id=cJSON_GetObjectItemCaseSensitive(doc,"jbd_hardware_id"); // The hardware identifier comes from the battery.
  const cJSON *version=cJSON_GetObjectItemCaseSensitive(doc,"jbd_software_version"); // Use the byte reported by that device.
  supplied=id||version; // Omission preserves a same-device pairing on a name change.
  bool valid=!supplied; // Other devices cannot change this battery's expected identity.
  if (battery && cJSON_IsString(id) && id->valuestring && cJSON_IsNumber(version)) { // Require a complete pair or the explicit empty pair.
    size_t length=strlen(id->valuestring); // Compare the encoded length with the actual destination.
    valid=length<sizeof(controllerConfig.jbdHardwareId) && version->valuedouble==version->valueint && version->valueint<256 && (length?version->valueint>0:version->valueint==0); // A blank pair is monitoring only.
    for (size_t i=0;valid && i<length;++i) valid=id->valuestring[i]>=32 && id->valuestring[i]<=126; // Match the printable live hardware field.
    if(valid){ model=id->valuestring; revision=static_cast<uint8_t>(version->valueint); valid=model.length()==length; } // Reject a truncated allocation.
  } // An invalid pair cannot alter a saved record.
  cJSON_Delete(doc); return valid; // Release the request before entering the settings transaction.
} // End the optional identity update.
static bool readMeterOptions(const String &body, bool shunt, float &rating, bool &reversed, bool &hasRating, bool &hasDirection) { // Read both optional fields from one request object.
  cJSON *object = cJSON_Parse(body.c_str()); // Use the same decoder as the rest of the device API.
  if (!object) return false; // No allocation or parse error can silently erase an existing setting.
  const cJSON *amps = cJSON_GetObjectItemCaseSensitive(object, "shunt_rating_a"); // Distinguish absent from zero.
  const cJSON *direction = cJSON_GetObjectItemCaseSensitive(object, "shunt_orientation"); // Preserve legacy clients with no orientation control.
  hasRating = amps != nullptr; hasDirection = direction != nullptr; // Apply only values the editor actually submitted.
  bool valid = shunt || (!hasRating && !hasDirection); // These fields are meaningful only for SmartShunts.
  if (hasRating) { // The numeric setting is descriptive and never a protection limit.
    valid = valid && cJSON_IsNumber(amps) && amps->valuedouble >= 0 && amps->valuedouble <= SMARTSHUNT_MAX_RATING_A; // Reject null, strings and invalid numbers.
    if (valid) rating = static_cast<float>(amps->valuedouble); // Store in the same precision as the SD document.
  } // A missing rating stays unchanged.
  if (hasDirection) { // Reject arbitrary strings instead of silently changing current direction.
    valid = valid && cJSON_IsString(direction) && direction->valuestring && (!strcmp(direction->valuestring,"normal") || !strcmp(direction->valuestring,"reversed")); // Accept just the two editor choices.
    if (valid) reversed = !strcmp(direction->valuestring,"reversed"); // Carry the sign policy into the atomic registry edit.
  } // Older clients never change polarity.
  cJSON_Delete(object); return valid; // Release the temporary request tree before allocating the save document.
} // Both POST and PUT use exactly the same validation.

static bool applyBatteryConfigurationFields(const String &body, ControllerConfiguration &candidate, String &error) { // Apply only explicitly supplied battery profile fields to the isolated settings candidate.
  const bool hasChemistry = body.indexOf("\"battery_chemistry\"") >= 0, hasCapacity = body.indexOf("\"battery_capacity_ah\"") >= 0, hasMonitor = body.indexOf("\"battery_monitor_id\"") >= 0; // Preserve omitted edit fields instead of replacing them with defaults.
  const bool hasCabin=body.indexOf("\"furnace_")>=0; // Include thermostat patches even when the battery settings are unchanged.
  const bool hasProfile=body.indexOf("\"bank_profile_")>=0; // An explicit profile edit owns only the stated chemistry.
  if (!hasChemistry && !hasCapacity && !hasMonitor && !hasCabin && !hasProfile) return true; // Keep other settings on their existing path.
  if (!settingsHasUnifiedGeneration()) { error="Save the controller settings to the SD card before editing profiles."; return false; } // Legacy storage has no profile data and cannot confirm a durable edit. // Leave an unrelated settings edit unchanged.
  cJSON *object = cJSON_Parse(body.c_str()); // Parse the grouped fields with type checks rather than permissive numeric conversion.
  if (!object || !cJSON_IsObject(object)) { cJSON_Delete(object); error = "Battery profile fields are invalid."; return false; } // Reject malformed input without changing the candidate.
  if (hasCabin) { // Apply only the named controls to the same transaction as other settings.
    auto &profile=candidate.furnace; // A rejected patch leaves the installed profile untouched.
    auto temperature=[&](const char *key,float &out){ // Decode a target, threshold or switching differential.
      const cJSON *v=cJSON_GetObjectItemCaseSensitive(object,key);if (!v) return true; // Omission keeps the existing value.
      if (cJSON_IsNull(v)) {out=NAN;return true;} // Explicit clearing is different from zero degrees.
      if (!cJSON_IsNumber(v)||!isfinite(v->valuedouble)||fabs(v->valuedouble)>125.0) return false; // Reject malformed values before narrowing.
      out=static_cast<float>(v->valuedouble);return true; // The profile validates each field's range and precision together.
    }; // End temperature patch.
    auto timing=[&](const char *key,uint16_t &out){ // Cycle durations are positive whole seconds when present.
      const cJSON *v=cJSON_GetObjectItemCaseSensitive(object,key);if (!v) return true; // Preserve unedited durations.
      if (cJSON_IsNull(v)) {out=0;return true;} // An unconfigured delay never permits automatic heat.
      if (!cJSON_IsNumber(v)||!isfinite(v->valuedouble)||v->valuedouble<1||v->valuedouble>65535||floor(v->valuedouble)!=v->valuedouble) return false; // Prevent narrowing or wrapping.
      out=static_cast<uint16_t>(v->valuedouble);return true; // Retain the supplied whole seconds.
    }; // End duration patch.
    const cJSON *relay=cJSON_GetObjectItemCaseSensitive(object,"furnace_do"); // Zero releases ownership, never infer a channel from the sensor.
    if (relay) { // Use the same candidate as the temperature and timing updates.
      if (!cJSON_IsNumber(relay) || !isfinite(relay->valuedouble) || relay->valuedouble<0 || relay->valuedouble>8 || floor(relay->valuedouble)!=relay->valuedouble) { cJSON_Delete(object);error="Choose a furnace output or Unassigned.";return false; } // Reject aliases and fractional channels.
      profile.outputChannel=static_cast<uint8_t>(relay->valuedouble); // The common board map validation below checks competing claims.
    } // End optional mapping change.
    const cJSON *mode=cJSON_GetObjectItemCaseSensitive(object,"furnace_mode"); // Heat selection is independent of battery heating.
    if (mode && (!cJSON_IsString(mode)||!mode->valuestring||strlen(mode->valuestring)>=sizeof(profile.mode))) { cJSON_Delete(object);error="Choose Off, Auto or Freeze protection.";return false; } // Never truncate a mode name.
    if (mode) strlcpy(profile.mode,mode->valuestring,sizeof(profile.mode)); // The shared profile validator checks the actual value.
    if (!temperature("furnace_target_c",profile.targetC)||!temperature("furnace_freeze_c",profile.freezeC)||!temperature("furnace_hysteresis_c",profile.differentialC)|| // Reject partial or invalid automatic settings.
        !timing("furnace_min_on_s",profile.minimumOnS)||!timing("furnace_min_off_s",profile.minimumOffS)||!profile.valid()) { cJSON_Delete(object);error="Check the thermostat temperatures and minimum cycle times.";return false; } // Do not apply a subset.
    if ((mode || relay) && strcmp(profile.mode,"off")) { // A room sensor must be explicitly associated before heat requests can be armed.
      bool inside=false; for (const auto &sensor:modularDevices) if (sensor.used && sensor.enabled && isEnvironmentFamily(sensor.family) && !strcmp(sensor.role,"Cabin")) inside=true; // Count only enabled inside measurements.
      if (!inside) {cJSON_Delete(object);error="Add an inside sensor before enabling the furnace.";return false;} // Allow the relay and a disabled policy to be saved separately.
    } // Enforce the same eligibility as the thermostat form.
    if ((mode || relay) && strcmp(profile.mode,"off") && !profile.outputChannel) { cJSON_Delete(object);error="Choose a furnace output or turn heating off.";return false; } // Validate the proposed profile rather than the previous assignment.
  } // End optional thermostat patch.
  if (hasProfile) { // Require a complete curve so an old client cannot partially clear an inactive chemistry.
    const auto *kind=cJSON_GetObjectItemCaseSensitive(object,"bank_profile_kind"); // Match the form's original device settings.
    if (!cJSON_IsString(kind) || !kind->valuestring || strcmp(candidate.batteryChemistry,kind->valuestring) || candidate.profileIndex()>=candidate.profileCount) {cJSON_Delete(object);error="Battery type changed. Reopen Battery setup.";return false;} // Do not move a draft to another type.
    auto &p=candidate.chargeProfiles[candidate.profileIndex()]; // This is a copy until validation and SD persistence finish.
    auto value=[&](const char *key,float &out) { // Only explicit numeric settings are accepted here.
      const auto *v=cJSON_GetObjectItemCaseSensitive(object,key); if (!cJSON_IsNumber(v)||!isfinite(v->valuedouble)) return false; // Strings, nulls and partial updates are invalid.
      out=static_cast<float>(v->valuedouble);return isfinite(out) && fabs(double(out)-v->valuedouble)<0.0001; // Preserve the accuracy the dashboard verifies.
    }; // End profile decimal input.
    auto whole=[&](const char *key,uint16_t &out) { // Never truncate seconds or schedule days.
      const auto *v=cJSON_GetObjectItemCaseSensitive(object,key); if (!cJSON_IsNumber(v)||!isfinite(v->valuedouble)||v->valuedouble<0||v->valuedouble>65535||floor(v->valuedouble)!=v->valuedouble) return false; // Reject invalid intervals.
      out=static_cast<uint16_t>(v->valuedouble);return true; // Zero explicitly turns an optional schedule off.
    }; // End interval input.
    if (!value("bank_profile_max_v",p.ceilingV)||!value("bank_profile_resume_v",p.resumeV)||!value("bank_profile_absorption_v",p.absorptionV)||!value("bank_profile_float_v",p.floatV)|| // Require a complete set of voltage references.
        !value("bank_profile_mv_c",p.coefficient)||!value("bank_profile_charged_v",p.chargedV)||!value("bank_profile_tail_a",p.tailA)|| // The thermal and taper inputs must be finite.
        !whole("bank_profile_seconds",p.qualifyS)||!whole("bank_profile_days",p.intervalDays)||!p.valid(!strcmp(candidate.batteryChemistry,"lifepo4"))) { // Check recovery, timing and storage eligibility in the same validator used for SD edits.
      cJSON_Delete(object);error="Check the battery voltage limits, taper current and charge times.";return false; // Leave the saved curve intact on rejection.
    } // End full profile edit.
  } // End controller-owned charge settings.
  const cJSON *chemistry = cJSON_GetObjectItemCaseSensitive(object, "battery_chemistry"); // Select the optional chemistry choice.
  const cJSON *capacity = cJSON_GetObjectItemCaseSensitive(object, "battery_capacity_ah"); // Select the optional numeric capacity.
  const cJSON *monitor = cJSON_GetObjectItemCaseSensitive(object, "battery_monitor_id"); // Select the optional measurement source.
  if ((hasChemistry && (!chemistry || !cJSON_IsString(chemistry) || !chemistry->valuestring)) || (hasCapacity && (!capacity || !cJSON_IsNumber(capacity) || !isfinite(capacity->valuedouble))) || (hasMonitor && (!monitor || !cJSON_IsString(monitor) || !monitor->valuestring))) { cJSON_Delete(object); error = "Battery chemistry, capacity and monitor ID have invalid types."; return false; } // Refuse null, object, array and text-number substitutions.
  if (hasProfile && chemistry && (!cJSON_IsString(chemistry) || !chemistry->valuestring || strcmp(chemistry->valuestring,candidate.batteryChemistry))) { cJSON_Delete(object);error="Save the new battery type before entering its limits.";return false; } // Never apply an old chemistry draft to a new choice.
  if (hasChemistry) { if (strlen(chemistry->valuestring) >= sizeof(candidate.batteryChemistry)) { cJSON_Delete(object); error = "Battery chemistry is too long."; return false; } strlcpy(candidate.batteryChemistry, chemistry->valuestring, sizeof(candidate.batteryChemistry)); } // Copy only the bounded chemistry selection.
  if (hasCapacity) { if (capacity->valuedouble < 0.0 || capacity->valuedouble > 100000.0) { cJSON_Delete(object); error = "Battery capacity must be 0 through 100000 Ah."; return false; } candidate.batteryCapacityAh = static_cast<float>(capacity->valuedouble); } // Preserve zero as explicitly unspecified.
  if (hasMonitor) { if (strlen(monitor->valuestring) >= sizeof(candidate.batteryMonitorId)) { cJSON_Delete(object); error = "Battery monitor ID is too long."; return false; } strlcpy(candidate.batteryMonitorId, monitor->valuestring, sizeof(candidate.batteryMonitorId)); } // Copy only the stable monitor identity.
  cJSON_Delete(object); // Release the request tree before checking the selected source.
  if (!SettingsControllerCodec::validBatteryConfiguration(candidate)) { error = "Choose lifepo4, flooded, agm, gel or custom, a capacity from 0 through 100000 Ah, and a valid monitor ID."; return false; } // Reject unsupported chemistry, capacity or monitor syntax.
  if (strcmp(candidate.batteryMonitorId, "auto") && strcmp(candidate.batteryMonitorId, "voltage_only")) { const ModularDeviceRecord *monitorRecord = findModularDevice(candidate.batteryMonitorId); const bool bankMonitor = monitorRecord && monitorRecord->used && monitorRecord->enabled && (monitorRecord->family == ModularDeviceFamily::JBD_BATTERY || (monitorRecord->family == ModularDeviceFamily::VICTRON_SMARTSHUNT && !strcmp(monitorRecord->role, "Battery bank"))); if (!bankMonitor) { error = "Battery monitor ID must be auto, voltage_only, or an enabled JBD or Battery bank SmartShunt."; return false; } } // Require a real live registry owner for named bank measurement.
  return true; // Publish only the complete validated candidate fields to the settings transaction.
}

static String jsonEscape(String value) {
  value.replace("\\", "\\\\");
  value.replace("\"", "\\\"");
  value.replace("\r", "\\r");
  value.replace("\n", "\\n");
  return value;
}

static String numberJson(const TimedValue &value) {
  return value.valid && isfinite(value.value) ? String(value.value, 4) : "null";
}
static String freshNumberJson(const TimedValue &value, uint32_t maximumAgeMs) {
  return value.fresh(maximumAgeMs) ? String(value.value, 4) : "null";
}

static String floatJson(float value, uint8_t decimals) {
  return isfinite(value) ? String(value, static_cast<unsigned int>(decimals)) : String("null");
}

static const char *controllerKindText(ChargerKind kind) {
  return kind == ChargerKind::SMARTSOLAR30 ? "SmartSolar30" : kind == ChargerKind::TRISTAR60 ? "TriStar60" : kind == ChargerKind::SUNSAVER_MPPT ? "SunSaverMPPT" : "ProStar40";
}

const char *qualityText(MeasurementQuality quality) {
  switch (quality) {
    case MeasurementQuality::MEASURED: return "measured";
    case MeasurementQuality::CALCULATED: return "calculated";
    case MeasurementQuality::INFERRED: return "inferred";
    case MeasurementQuality::INVALID: return "invalid";
    default: return "unknown";
  }
}

static const char *resetReasonText(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "power_on";
    case ESP_RST_EXT: return "external";
    case ESP_RST_SW: return "software";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt_watchdog";
    case ESP_RST_TASK_WDT: return "task_watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep_sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    default: return "unknown";
  }
}

static String wifiJson() {
  const uint32_t age = wifiDiagnostics.lastTransitionMs ? (millis() - wifiDiagnostics.lastTransitionMs) / 1000UL : UINT32_MAX;
  return String("{\"configured\":") + (controllerConfig.wifiSsid[0] ? "true" : "false") +
      ",\"online\":" + (wifiOnline ? "true" : "false") +
      ",\"paused\":" + (wifiStationPaused() ? "true" : "false") +
      ",\"idle_reason\":\"" + String(wifiStationIdleReason()) + "\"" + // Distinguish a deliberately idle station from a disconnected radio.
      ",\"ssid\":\"" + jsonEscape(controllerConfig.wifiSsid) + "\",\"state\":\"" + wifiStatusText(WiFi.status()) +
      "\",\"ip\":\"" + (wifiOnline ? WiFi.localIP().toString() : String()) + "\",\"dns\":\"" + (wifiOnline ? WiFi.STA.dnsIP().toString() : String()) + "\",\"rssi_dbm\":" + // Identify the resolver actually used by the SDK.
      (wifiOnline ? String(WiFi.RSSI()) : String("null")) + ",\"attempt_count\":" + wifiDiagnostics.attemptCount +
      ",\"profile_change\":\"" + wifiDiagnostics.profileChange + "\",\"disconnect_count\":" + wifiDiagnostics.disconnectCount + ",\"last_disconnect_code\":" + wifiDiagnostics.lastDisconnectReason +
      ",\"last_disconnect_reason\":\"" + jsonEscape(wifiDiagnostics.lastDisconnectReasonName) +
      "\",\"last_transition_age_s\":" + (age == UINT32_MAX ? String("null") : String(age)) + '}';
}

static String ethernetJson() {
  return String("{\"started\":") + (ethernetStarted ? "true" : "false") + ",\"online\":" + (ethernetOnline ? "true" : "false") +
      ",\"path_recovery_attempts\":" + wiredRecoveryAttempts.load() + ",\"path_recovery_errors\":" + wiredRecoveryErrors.load() + // Separate driver transitions from observed charger response.
      ",\"last_path_recovery_ms\":" + wiredRecoveryLastMs.load() + // Mark the start of the most recent driver recovery in this boot.
      ",\"link\":" + ((ethernetStarted && ETH.linkUp()) ? "true" : "false") + ",\"ip\":\"" +
      (ethernetOnline ? ETH.localIP().toString() : String()) +
      "\",\"profile_change\":\"" + ethernetConfigurationState() + "\"}";
}

static String hotspotJson() {
  const bool online = wifiHotspotOnline();
  return String("{\"online\":") + (online ? "true" : "false") +
      ",\"forwarding\":" + (wifiHotspotForwarding() ? "true" : "false") +
      ",\"ip\":\"" + (online ? WiFi.AP.localIP().toString() : String()) +
      "\",\"profile_change\":\"" + wifiHotspotConfigurationState() + "\"}";
}

static String mdnsJson() { // Publish the measured hostname responder separately from the transport addresses.
  return String("{\"online\":") + (mdnsResponderOnline() ? "true" : "false") +
      ",\"hostname\":\"" + SOLSTICE_HOSTNAME + ".local\",\"http_service\":true}"; // Keep the fixed hostname and advertised HTTP service explicit.
}

// Read-only card inspection separates physical capacity, filesystem size and retained files.

static bool cardRootName(const String &name) { // Accept one ordinary FAT root basename for a signed backup.
  const size_t n=name.length(); if (!n || n>120 || name=="." || name==".." || name[n-1]=='.' || name[n-1]==' ') return false; // Reject empty names and FAT aliases.
  for (size_t i=0;i<n;++i) { const unsigned char c=name[i]; if (c<32 || c==127 || strchr("/\\:*?\"<>|",c)) return false; } // Reject separators, device paths and invalid FAT characters.
  return true; // The caller still decides whether this name is publicly readable.
}
static bool publicCardLog(const String &name) { // Share the backup allowlist with the existing log restore grammar.
  if (!cardRootName(name)) return false; String path; if (validCardRestoreName(name,path)) return true; // Include current, rotated and whole-day measurements and events.
  const int dot=name.lastIndexOf('.'); if (dot<0) return false; const String ext=name.substring(dot+1); // Consider only final published History sidecars.
  if (ext!="idx" && ext!="rng" && ext!="cblk" && ext!="cdir" && ext!="cseal") return false; // Temporary indexes and unrelated extensions stay private.
  const String csv=name.substring(0,dot)+".csv"; return (csv=="trends.csv" || csv=="trends.1.csv" || csv.endsWith("-trends.csv")) && validCardRestoreName(csv,path); // Require a real Trends stream basename behind each index.
}
static bool cardUnsignedArgument(const String &text,uint32_t &value) { // Parse a bounded decimal cursor or offset independent of native word size.
  value=0; if (text.length()>10) return false; // Preserve the legacy omitted offset as zero.
  for (size_t i=0;i<text.length();++i) { const char c=text[i]; if (c<'0' || c>'9' || value>(UINT32_MAX-static_cast<uint32_t>(c-'0'))/10U) return false; value=value*10U+static_cast<uint32_t>(c-'0'); } // Check overflow before multiplying.
  return true; // Produce the canonical integer used in the signed request.
}

static String cardInventoryJson(uint32_t cursor,bool owner,int &status) { // Return one authorized page of card information.
  if (!sdCardOnline) return "{\"error\":\"microSD memory card is offline\"}";
  String output; output.reserve(8192);
  output = String("{\"raw_card_bytes\":") + SD_MMC.cardSize() +
      ",\"filesystem_bytes\":" + SD_MMC.totalBytes() + ",\"used_bytes\":" + SD_MMC.usedBytes();
  uint8_t sector[512];
  const bool sectorRead = SD_MMC.readRAW(sector, 0);
  output += String(",\"sector_zero_read\":") + (sectorRead ? "true" : "false");
  if (sectorRead) {
    const bool signature = sector[510] == 0x55 && sector[511] == 0xaa;
    const bool fatBoot = !memcmp(sector + 54, "FAT", 3) || !memcmp(sector + 82, "FAT", 3);
    output += String(",\"boot_signature\":") + (signature ? "true" : "false") +
        ",\"fat_boot_at_sector_zero\":" + (fatBoot ? "true" : "false") + ",\"partition_entries\":[";
    if (signature && !fatBoot) {
      for (uint8_t slot = 0; slot < 4; ++slot) {
        const uint8_t *entry = sector + 446 + slot * 16;
        auto little32 = [](const uint8_t *p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); };
        if (slot) output += ',';
        output += String("{\"type\":") + entry[4] + ",\"first_sector\":" + little32(entry + 8) +
            ",\"sector_count\":" + little32(entry + 12) + '}';
      }
    }
    output += ']';
  }
  output += ",\"files\":[";

  DIR *directory=opendir("/sdcard"); if (!directory) { status=503; return "{\"error\":\"Card directory is unavailable\"}"; } // Read the commissioned FAT mount independently of other requests.
  bool first=true,complete=false; uint32_t index=0,visited=0,started=millis(); // The cursor counts all physical entries including ones hidden in public mode.
  for (;;) { // Do not seek to an untrusted offset past the actual directory.
    if (visited && (visited>=64 || millis()-started>=100U)) break; // Bound each returned page independently of the number of private entries.
    errno=0; const dirent *entry=readdir(directory); if (!entry) { if (errno) status=503; else if (index<cursor) status=416; else complete=true; break; } // Distinguish end of directory, invalid continuation and a media failure.
    if (index++<cursor) continue; if (!visited) started=millis(); ++visited; // Skipping a prefix uses directory metadata only, without opening individual files.
    const String name(entry->d_name); if (name=="." || name=="..") continue; // Never offer parent or self entries.
    const bool isDirectory=entry->d_type==DT_DIR,available=!isDirectory && publicCardLog(name); if (!owner && !available) continue; // Publish only supported logs to ordinary clients.
    struct stat metadata{}; const String absolute=String("/sdcard/")+name; if (stat(absolute.c_str(),&metadata)!=0) { status=503; break; } // Return an actual size or a retryable error if the directory changed.
    if (!first) output+=','; first=false; // Delimit only entries visible to this caller.
    output+=String("{\"name\":\"")+jsonEscape(name)+"\",\"directory\":"+(isDirectory?"true":"false")+",\"bytes\":"+String(static_cast<uint64_t>(metadata.st_size))+",\"public_log\":"+(available?"true":"false")+'}'; // Health can link the same file class the API admits.
  } closedir(directory); // Release the FAT handle at the end of every page or error.
  if (status!=200) return status==416 ? "{\"error\":\"Card inventory cursor is outside the directory\"}" : "{\"error\":\"Card directory changed or could not be read\"}"; // The caller can restart an interrupted inventory.
  return output+"],\"scope\":\""+(owner?"owner":"logs")+"\",\"listing_complete\":"+(complete?"true":"false")+",\"next_cursor\":"+(complete?String("null"):String(index))+'}'; // Make a time-limited inventory resumable even when this page has no public entries.
}


static String radioSignalJson(const RadioSignal &signal) { // Expose measured dBm and age without converting signal strength into a claimed location.
  return String("{\"seen\":") + (signal.valid ? "true" : "false") + ",\"rssi_dbm\":" +
      (signal.valid ? String(signal.rssiDbm) : String("null")) + ",\"age_s\":" +
      (signal.valid ? String((millis() - signal.sampleMs) / 1000UL) : String("null")) + "}";
}

// Network transmission must not hold the controller's state lock. The HTTP
// task remains the sole WebServer owner; handlers reacquire state before return.
class WebResponseStateRelease { // Only the dedicated HTTP task can release its own request lock.
 public: // Guard lifetime encloses the detached work.
  WebResponseStateRelease() { // Leave the cooperative fallback unchanged.
    if (!stateMutex || !webServerTaskHandle || xTaskGetCurrentTaskHandle() != webServerTaskHandle || xSemaphoreGetMutexHolder(stateMutex) != webServerTaskHandle) return; // A nested guard may already be detached.
    recordWebHold(); // Finish only the interval actually spent holding state.
    released = xSemaphoreGiveRecursive(stateMutex) == pdTRUE; // Pair a successful release with reacquisition on every exit.
  } // End of detachment.
  bool didRelease() const { return released; } // Expose whether this request actually released the control mutex.
  ~WebResponseStateRelease() { // Restore the caller's ownership before it inspects controller state.
    if (released) { xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); webHoldStartUs = micros(); } // Exclude waiting and detached work from the next hold.
  } // End of the unlocked region.
 private: // The guard records only its own release.
  bool released = false; // Never take an extra lock when running on the cooperative path.
}; // End of the HTTP state guard.
bool saveChargerSelectionToCard(const ChargerSelection &selection,String &error) { // Caller owns state before and after the web transaction.
  WebResponseStateRelease release; // Automatic control continues to see the last confirmed permission.
  if(!release.didRelease()){error="Charger settings are busy.";return false;} // Do not write from an unowned control context.
  SettingsSaveSlot slot; // Serialize against private imports and equipment changes.
  if(!slot.acquire()){error="Another settings save is in progress.";return false;} // No candidate was applied.
  return slot.measured(SettingsSnapshotSave::run(error,false,5000,nullptr,&selection)); // Use the same verified generation as other settings.
} // Reacquire state before the command publishes anything.
bool saveUnifiedSettingsFromCurrentTask(String &error) { // Save from the HTTP owner without blocking the control loop on storage.
  if (stateMutex && xSemaphoreGetMutexHolder(stateMutex) == xTaskGetCurrentTaskHandle() && xTaskGetCurrentTaskHandle() != webServerTaskHandle) { deferredSettingsRequested.fetch_add(1U, std::memory_order_acq_rel); error = "Settings are applied; the card save is pending."; return false; } // Queue control-loop changes without blocking safety service on card I/O.
  if (!stateMutex || !webServerTaskHandle || xTaskGetCurrentTaskHandle() != webServerTaskHandle || xSemaphoreGetMutexHolder(stateMutex) != webServerTaskHandle) { error = "Settings are not ready to save."; return false; } // Do not perform card I/O while another task owns control execution.
  WebResponseStateRelease release; // Let the control loop continue while the settings file is saved.
  return saveCurrentSettingsToCard(error); // Return only the checked result of the shared card save.
}

static bool acceptsDashboardGzip(const String &header) {
  float gzip=-1, wildcard=-1, identity=-1;
  for (int start=0; start<int(header.length());) {
    int end=header.indexOf(',',start);
    if (end<0) end=header.length();
    String token=header.substring(start,end);
    start=end+1; token.trim(); token.toLowerCase();
    const int separator=token.indexOf(';');
    float weight=1;
    if (separator>=0) {
      String parameter=token.substring(separator+1); parameter.trim();
      token.remove(separator); token.trim();
      char *tail=nullptr;
      weight=parameter.startsWith("q=")?strtof(parameter.c_str()+2,&tail):0;
      if (!tail || *tail || !isfinite(weight) || weight<0 || weight>1) weight=0;
    }
    if (token=="gzip") gzip=weight;
    else if (token=="*") wildcard=weight;
    else if (token=="identity") identity=weight;
  }
  const float selected=gzip>=0?gzip:wildcard;
  return selected>0 && selected>=identity;
}

static bool dashboardTagMatches(const String &condition, const String &tag) {
  for (int start=0; start<int(condition.length());) {
    int end=condition.indexOf(',',start);
    if (end<0) end=condition.length();
    String item=condition.substring(start,end); item.trim();
    if (item.startsWith("W/")) item.remove(0,2);
    if (item=="*" || item==tag) return true;
    start=end+1;
  }
  return false;
}

struct DashboardWriteMetrics { uint32_t transfers=0, cached=0, offered=0, expected=0, durationMs=0, finishedAtMs=0, prepareUs=0, cardUs=0; bool gzip=false, allOffered=false, connected=false; }; // Keep one bounded server-side observation for local access.
static DashboardWriteMetrics dashboardWriteMetrics; // Retain no controller-VPN access category after its removal.
struct OverviewTransferSample { uint32_t id=0, bytes=0, prepareUs=0, bodyUs=0; }; // Retain only the bounded compact-state timings needed to join browser and device evidence.
static OverviewTransferSample overviewRecent[4]; // Keep the last four compact responses for one boot.
static uint8_t overviewRecentNext=0; // Advance the bounded ring without allocating on the request path.
static uint32_t overviewTransferSequence=0; // Identify compact responses monotonically within the current boot.
static void recordOverviewTransfer(uint32_t id,size_t bytes,uint32_t prepareUs,uint32_t bodyUs) { // Save the completed compact response after its body write returns.
  OverviewTransferSample &sample=overviewRecent[overviewRecentNext]; // Reuse one fixed ring slot.
  sample.id=id; sample.bytes=static_cast<uint32_t>(bytes); sample.prepareUs=prepareUs; sample.bodyUs=bodyUs; // Keep the actual response length and both measured server intervals.
  overviewRecentNext=static_cast<uint8_t>((overviewRecentNext+1U)%4U); // Retain exactly four recent samples.
}
static void recordDashboardWrite(bool gzip, size_t offered, size_t expected, uint32_t started, bool connected, uint32_t prepareUs, uint32_t cardUs) { // Retain only aggregate write observations, never client identity.
  DashboardWriteMetrics &sample=dashboardWriteMetrics; // Select the single remaining local access sample.
  ++sample.transfers; sample.offered=offered; sample.expected=expected; sample.durationMs=millis()-started; sample.finishedAtMs=millis(); // Record bytes offered and the actual server-side interval.
  sample.prepareUs=prepareUs; sample.cardUs=cardUs; // Keep the exact pre-header and nested card times with this completed write.
  sample.gzip=gzip; sample.allOffered=offered==expected; sample.connected=connected; // Do not claim the client received or rendered the body.
}
static String dashboardWriteMetricsJson() { // Expose the latest server-side measurements without logging payloads or peers.
  String out="{"; // Keep the health object compatible with older clients.
  const DashboardWriteMetrics &sample=dashboardWriteMetrics; // Read the single remaining local access sample.
  out+="\"local_or_other\":{"; // Keep the route label stable for existing diagnostics consumers.
  out+=String("\"transfers\":")+sample.transfers+",\"cached_responses\":"+sample.cached; // Keep cumulative request counts since boot.
  if (sample.transfers) { // Add timing only when a full-body response was actually attempted.
    out+=String(",\"transfer_id\":")+sample.transfers+",\"prepare_us\":"+sample.prepareUs+",\"card_load_us\":"+sample.cardUs; // Match the full response header to this most recent write on the current boot.
    const uint32_t elapsed=sample.durationMs ? sample.durationMs : 1; // Avoid dividing by zero on a very fast write.
    const char *termination = !sample.transfers ? "unrecorded" : sample.allOffered ? "complete" : sample.connected ? "write_stopped" : "socket_disconnected"; // Derive the cause from one coherent write sample.
    out+=String(",\"expected_bytes\":")+sample.expected+",\"termination\":\""+termination+"\""; // Record the actual wire size of the representation sent.
    out+=String(",\"offered_bytes\":")+sample.offered+",\"duration_ms\":"+sample.durationMs+",\"age_s\":"+((millis()-sample.finishedAtMs)/1000UL); // Explain size, duration and freshness.
    out+=String(",\"offered_kbps\":")+String((sample.offered*8.0f)/elapsed,1)+",\"compressed\":"+(sample.gzip?"true":"false")+",\"all_bytes_offered\":"+(sample.allOffered?"true":"false")+",\"connected_at_end\":"+(sample.connected?"true":"false"); // Label throughput as socket-offered, not end-to-end delivery.
  } // Leave absent measurements unavailable rather than inventing zero throughput.
  out+='}';
  out+=",\"overview_recent\":["; // Keep compact first-state timings beside the full-page write sample.
  const uint8_t count=overviewTransferSequence<4?static_cast<uint8_t>(overviewTransferSequence):4; // Report only samples that exist during this boot.
  const uint8_t first=overviewTransferSequence<4?0:overviewRecentNext; // Start at the oldest retained ring entry.
  for(uint8_t i=0;i<count;++i){if(i)out+=',';const OverviewTransferSample &sample=overviewRecent[static_cast<uint8_t>((first+i)%4U)];out+=String("{\"transfer_id\":")+sample.id+",\"bytes\":"+sample.bytes+",\"prepare_us\":"+sample.prepareUs+",\"body_us\":"+sample.bodyUs+'}';} // Serialize the bounded samples in chronological order.
  out+="]}";
  return out; // Return a small structured health object.
}
// Only the HTTP worker accesses these buffers. The card owns the dashboard across boots.
static constexpr size_t DASHBOARD_MAX_PACKED = 256 * 1024, DASHBOARD_MAX_HTML = 1024 * 1024; // Bound card and request allocations.
static constexpr char DASHBOARD_PATH[]="/Dashboard.html.gz", DASHBOARD_STAGE[]="/Dashboard.upload", DASHBOARD_PREVIOUS[]="/Dashboard.previous"; // The latter two names exist only during publication or interrupted recovery.
struct DashboardFree { void operator()(void *value) const { heap_caps_free(value); } }; // Release external RAM through the allocator that supplied it.
using DashboardBytes=std::unique_ptr<uint8_t,DashboardFree>; // Retain exclusive ownership of a bounded byte buffer.
struct CardDashboard { // Hold the active compressed representation and its verified identity.
  DashboardBytes packed; size_t size=0,htmlSize=0; String hash; // Keep the HTML itself on the card and serve its hot copy from PSRAM.
  struct Reader { // The same bounded decoder handles card validation and clients requesting uncompressed HTML.
    static constexpr size_t carry=16; // Preserve enough prefix to find an HTML tag split between dictionary windows.
    DashboardBytes workspace; // Keep the dictionary outside the HTTP stack and internal network heap.
    std::unique_ptr<tinfl_decompressor,DashboardFree> decoder; // The ESP32 ROM retains the inflate state across windows.
    bool prepare() { // Allocate before sending HTTP headers so unavailable memory can still return a clean error.
      workspace.reset(static_cast<uint8_t *>(heap_caps_calloc(1,TINFL_LZ_DICT_SIZE+carry+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))); // Reserve the dictionary, split-tag prefix and terminator.
      decoder.reset(static_cast<tinfl_decompressor *>(heap_caps_malloc(sizeof(tinfl_decompressor),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))); // Never request a page-sized buffer.
      return workspace && decoder; // Both allocations have automatic cleanup on a partial failure.
    }
    template<class Sink> bool decode(const CardDashboard &page,Sink sink) { // The published gzip has a fixed ten-byte header and eight-byte trailer.
      if(!workspace || !decoder || !page.packed || page.size<18 || !page.htmlSize || page.htmlSize>DASHBOARD_MAX_HTML)return false; // Reject invalid bounds before parsing.
      uint8_t *window=workspace.get()+carry; const auto *data=page.packed.get(); // Keep the full DEFLATE dictionary intact between passes.
      const size_t compressed=page.size-18; size_t consumed=0,produced=0,prefix=0; // Count only payload, excluding framing and prefix.
      uint32_t crc=0,expected=0; memcpy(&expected,data+page.size-8,4); // Read the little-endian gzip CRC without an alignment assumption.
      bool start=false,end=false; tinfl_init(decoder.get()); // Inspect a single gzip member, never a second appended stream.
      for(;;){ // Give the ROM all remaining compressed bytes and exactly one wrapping dictionary.
        size_t input=compressed-consumed,output=TINFL_LZ_DICT_SIZE; // The decoder reports actual byte counts on return.
        const auto status=tinfl_decompress(decoder.get(),data+10+consumed,&input,window,window,&output,0); // No further input is available.
        if(status!=TINFL_STATUS_DONE && status!=TINFL_STATUS_HAS_MORE_OUTPUT)return false; // Reject malformed or truncated streams.
        if(input>compressed-consumed || output>page.htmlSize-produced || (status!=TINFL_STATUS_DONE && output!=TINFL_LZ_DICT_SIZE))return false; // Continue only at a complete dictionary boundary.
        consumed+=input; produced+=output; // Bound all output by the advertised length even on a malformed card file.
        if(output){ // An exact dictionary multiple may finish on an empty decoder step.
          window[output]=0; const char *part=reinterpret_cast<const char *>(window-prefix); // Terminate the scan outside the bytes sent.
          if(memchr(window,0,output))return false; // NUL cannot occur inside the text dashboard.
          start=start || strstr(part,"<!doctype html>"); end=end || strstr(part,"</html>"); // Accept markers that span two output windows.
          crc=esp_rom_crc32_le(crc,window,output); // Extend the same CRC over this window alone.
          if(!sink(window,output))return false; // Stop immediately if the client no longer accepts data.
        }
        if(status==TINFL_STATUS_DONE)return start && end && consumed==compressed && produced==page.htmlSize && crc==expected; // Require a complete, exact document.
        memcpy(workspace.get(),window+output-carry,carry); prefix=carry; // Save the tail outside the dictionary before it wraps.
      }
    }
  };
  bool read(const char *path){ // Read and verify a card file before exposing it to a browser.
    File file=SD_MMC.open(path,FILE_READ); if(!file)return false; // A missing file can be repaired through the private publisher.
    size=file.size(); if(size<18||size>DASHBOARD_MAX_PACKED)return false; // Bound the compressed allocation independently of card metadata.
    packed.reset(static_cast<uint8_t *>(heap_caps_malloc(size,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))); // Never consume scarce DMA-capable RAM for the asset.
    if(!packed||file.read(packed.get(),size)!=size)return false; file.close(); // Require the whole file.
    const uint8_t *data=packed.get(); if(data[0]!=31||data[1]!=139||data[2]!=8||data[3]!=0)return false; // Accept the publisher's fixed gzip framing.
    uint32_t original=0; memcpy(&original,data+size-4,4); htmlSize=original; // Read gzip's uncompressed length.
    Reader reader; // Validate without allocating the entire expanded page beside the current and incoming dashboards.
    if(!htmlSize || htmlSize>DASHBOARD_MAX_HTML || !reader.prepare() || !reader.decode(*this,[](const uint8_t*,size_t){return true;}))return false; // Check length, markers, deflate and CRC before publication.
    uint8_t digest[32]; char tag[65]; if(mbedtls_sha256(data,size,digest,0)!=0)return false; // Bind the cache identity to exactly the compressed bytes.
    for(size_t i=0;i<32;++i)snprintf(tag+2*i,3,"%02x",digest[i]); hash=tag; return hash.length()==64; // Use the same SHA-256 identity as the uploader.
  }
};
static CardDashboard activeDashboard; // Owned by the serialized HTTP worker.
static bool ensureDashboardLoaded(){ // Share cold SD recovery between normal browsing and update checks.
  if(activeDashboard.packed)return true; // Keep ordinary reads off the card.
  WebResponseStateRelease releaseState; HistoryStorageGuard guard(500); CardDashboard candidate; // Limit storage waits without holding control state.
  if(guard.acquired()&&sdCardOnline&&(candidate.read(DASHBOARD_PATH)||candidate.read(DASHBOARD_PREVIOUS)))activeDashboard=std::move(candidate); // Accept only validated content after a reboot.
  return bool(activeDashboard.packed); // A missing page still permits direct provisioning.
} // Finish loading the page used for both serving and identity.
static void sendDashboardPage(){ // Send the live SD asset, or the small management page before it is installed.
  const uint32_t entered=micros(); uint32_t cardUs=0; // Include all dashboard preparation starting at handler entry.
  if(!activeDashboard.packed){const uint32_t cardStart=micros();ensureDashboardLoaded();cardUs=micros()-cardStart;} // Measure cold card work only.
  WebResponseStateRelease releaseState; // Send the buffered response outside the control lock.
  if(!activeDashboard.packed){ // Keep diagnostics and provisioning reachable on an empty or unreadable card.
    webServer.sendHeader("Cache-Control","no-store"); webServer.sendHeader("X-Solstice-UI","recovery"); // Identify the recovery state during commissioning.
    webServer.send(200,"text/html; charset=utf-8",F("<!doctype html><html lang=en><meta name=viewport content='width=device-width,initial-scale=1'><title>Solstice recovery</title><h1>Solstice recovery</h1><p>The dashboard on the SD card is unavailable. Publish the dashboard file to restore it.</p><a href='/api/v1/health?format=json'>Controller health</a></html>")); return; // This is the only dashboard markup stored in flash.
  }
  const bool gzip=acceptsDashboardGzip(webServer.header("Accept-Encoding")); const String tag=String("\"")+activeDashboard.hash+(gzip?"-gz\"":"\""); // Revalidate by the SD content identity.
  webServer.sendHeader("Vary","Accept-Encoding"); webServer.sendHeader("Cache-Control","private, no-cache"); webServer.sendHeader("ETag",tag); // The same firmware can serve a different UI after publishing.
  webServer.sendHeader("X-Solstice-UI","sd"); if(gzip)webServer.sendHeader("Content-Encoding","gzip"); // Advertise the selected representation.
  const size_t pageBytes=gzip?activeDashboard.size:activeDashboard.htmlSize; // Use its validated byte count.
  if(dashboardTagMatches(webServer.header("If-None-Match"),tag)){++dashboardWriteMetrics.cached;webServer.setContentLength(pageBytes);webServer.send(304,"text/html","");return;} // A matching copy requires no body.
  CardDashboard::Reader reader; // A normal gzip request needs no decode allocations.
  if(!gzip && !reader.prepare()){webServer.send(503,"text/plain","Please retry the dashboard request.");return;} // Keep a failed identity request out of the response body.
  auto client=webServer.client(); // Only the serial HTTP worker can replace the active page during a request.
  const size_t block=client.localIP()==ETH.localIP()?8192:DASHBOARD_RESPONSE_CHUNK_BYTES; // Coalesce Ethernet writes and retain the proven Wi-Fi limit.
  webServer.sendHeader("X-Solstice-Page-Write-Id",String(dashboardWriteMetrics.transfers+1U)); // The serialized HTTP worker assigns one per-boot ID per body.
  const uint32_t prepareUs=micros()-entered; // Capture preparation immediately before response emission.
  webServer.sendHeader("Server-Timing",String("dashboard_prepare;dur=")+String(prepareUs/1000.0f,3)+", dashboard_card;dur="+String(cardUs/1000.0f,3)); // Card loading is part of preparation.
  size_t sent=0; webServer.setContentLength(pageBytes); webServer.send(200,"text/html; charset=utf-8",""); // Emit headers before starting the separate body interval.
  const uint32_t started=millis(); // Time the body write loop, including backpressure and its yields.
  auto writeBody=[&](const uint8_t *bytes,size_t length){ // Drain one buffer before the next decode can reuse it.
    size_t offset=0; // Count accepted bytes once for each partial socket write.
    while(offset<length && client.connected()){ // Honor disconnects without re-sending a partial window.
      const size_t n=client.write(bytes+offset,min(block,length-offset)); if(!n)return false; // A stalled socket ends this request.
      offset+=n; sent+=n; vTaskDelay(1); // Yield to the network stack at the existing cadence.
    }
    return offset==length; // Abort inflation when the client leaves.
  };
  const bool complete=gzip?writeBody(activeDashboard.packed.get(),pageBytes):reader.decode(activeDashboard,writeBody); // Serve the verified cached asset in either representation.
  recordDashboardWrite(gzip,sent,pageBytes,started,client.connected(),prepareUs,cardUs); if(!complete||sent!=pageBytes)client.stop(); // Count actual socket accepts and terminate a truncated response.
}

#include "DashboardReadModels.h" // Telemetry, equipment evidence and health serialized for dashboard readers.
static void sendJson(int status, String body) {
  // Own the serialized response before letting live state change during send.
  WebResponseStateRelease releaseState;
  webServer.sendHeader("Cache-Control", "no-store");
  webServer.send(status, "application/json", body);
}

static void sendStorageSnapshot() { // A single request when the storage panel is opened, with no live polling.
  const String storage=storageJson(true); // Read allocation once before capturing the remaining fields.
  const String retention=storageRetentionJson(), counters=trendWriterJson(); // Share the same counters with the full snapshot.
  if (!storage.endsWith("}") || !retention.endsWith("}") || !counters.endsWith("}")) { sendJson(503,"{\"error\":\"Storage details unavailable.\"}"); return; } // Decline partial objects.
  sendJson(200,String("{\"storage\":") + storage + ",\"storage_retention\":" + retention + ",\"control_timing\":{\"trend_log\":" + counters + "}}"); // Keep the original field names for older dashboard compatibility.
}

// Each request finishes before the next chunk, releasing the shared control-state mutex.
static bool browserFirmwareFlashBusy = false; // Guard the updater buffer from timeout cleanup while flash work runs outside the mutex.
static size_t browserFirmwareSize = 0, browserFirmwareReceived = 0; // Own exactly one bounded upload.
static uint32_t browserFirmwareActivityMs = 0, browserFirmwareRestartMs = 0;
static String browserFirmwareToken;
static const esp_partition_t *browserFirmwarePartition = nullptr;
static constexpr size_t BROWSER_FIRMWARE_CHUNK_BYTES = 4096;
static std::unique_ptr<uint8_t, decltype(&free)> browserFirmwareBuffer{nullptr, &free};

static void stopBrowserFirmwareUpdate(const char *state) {
  if (browserFirmwareActive) Update.abort();
  browserFirmwareBuffer.reset();
  browserFirmwareActive = false;
  browserFirmwareToken = String();
  otaDiagnostics.updateActive = false;
  strlcpy(otaDiagnostics.state, state, sizeof(otaDiagnostics.state));
  logEvent("info", "ota", String("Browser firmware update ") + state);
}

bool serviceBrowserFirmwareUpdate() {
  if (!browserFirmwareActive) return false; // No HTTP session needs attention.
  if (browserFirmwareFlashBusy) return true; // The writer still owns the buffer even if the last packet was delayed.
  if (browserFirmwareRestartMs) { // Only a verified image may schedule a restart.
    if (static_cast<int32_t>(millis() - browserFirmwareRestartMs) >= 0 && checkpointEnergyBeforeRestart()) ESP.restart(); // Observe the final worker save after the browser has received the update result.
  } else if (millis() - browserFirmwareActivityMs > 30000) stopBrowserFirmwareUpdate("upload-timeout");
  return browserFirmwareActive;
}

static bool browserFirmwareAuthorized() {
  if (!browserFirmwareActive || browserFirmwareToken != webServer.header("X-Solstice-Update")) {
    sendJson(403, "{\"error\":\"Firmware upload session is not valid. Start again.\"}"); return false;
  }
  if (browserFirmwareRestartMs) {
    sendJson(409, "{\"error\":\"The image is already accepted and the controller is restarting.\"}"); return false;
  }
  return true;
}

static void registerBrowserFirmwareRoutes() {
  webServer.on("/api/v1/firmware/start", HTTP_POST, []() {
    if (webServer.arg("plain").length() > 512) { sendJson(413, "{\"error\":\"Invalid upload request.\"}"); return; }
    cJSON *body = cJSON_Parse(webServer.arg("plain").c_str());
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(body, "size");
    const double requestedSize = cJSON_IsNumber(size) ? size->valuedouble : 0;
    cJSON_Delete(body);
    if (browserFirmwareActive || otaDiagnostics.updateActive || Update.isRunning() || wifiConfigurationChangePending() || ethernetConfigurationChangePending() || hotspotConfigurationChangePending()) { sendJson(409, "{\"error\":\"Another firmware or network update is already running.\"}"); return; }
    const esp_partition_t *partition = esp_ota_get_next_update_partition(nullptr);
    if (!partition || requestedSize < 256 || requestedSize > partition->size || requestedSize != floor(requestedSize)) {
      sendJson(400, "{\"error\":\"Choose an application firmware file that fits the update slot.\"}"); return;
    }
    // Update.write copies the decoded bytes into its own flash-write buffer.
    browserFirmwareBuffer.reset(static_cast<uint8_t *>(heap_caps_malloc_prefer(BROWSER_FIRMWARE_CHUNK_BYTES, 2,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    if (!browserFirmwareBuffer || !Update.begin(static_cast<size_t>(requestedSize), U_FLASH)) {
      browserFirmwareBuffer.reset();
      sendJson(500, "{\"error\":\"The controller could not start the firmware update.\"}"); return;
    }
    browserFirmwareSize = static_cast<size_t>(requestedSize); browserFirmwareReceived = 0;
    browserFirmwarePartition = partition; browserFirmwareRestartMs = 0; browserFirmwareActivityMs = millis();
    char token[33]; for (size_t i = 0; i < 4; ++i) snprintf(token + i * 8, 9, "%08lx", static_cast<unsigned long>(esp_random()));
    browserFirmwareToken = token; browserFirmwareActive = true;
    otaDiagnostics.updateActive = true; otaDiagnostics.progressPercent = 0; otaDiagnostics.lastError = 0;
    strlcpy(otaDiagnostics.state, "browser-receiving", sizeof(otaDiagnostics.state));
    markCommissioningAction("browser-ota-start");
    logEvent("info", "ota", "Password-free browser firmware upload started");
    sendJson(200, String("{\"token\":\"") + token + "\",\"chunk_bytes\":" + BROWSER_FIRMWARE_CHUNK_BYTES + ",\"boot_id\":\"" + firmwareBootIdentity() + "\"}");
  });
  webServer.on("/api/v1/firmware/chunk", HTTP_POST, []() {
    if (!browserFirmwareAuthorized()) return;
    if (webServer.arg("plain").length() > 5600) { sendJson(413, "{\"error\":\"Upload chunk is too large.\"}"); return; }
    cJSON *body = cJSON_Parse(webServer.arg("plain").c_str());
    const cJSON *offset = cJSON_GetObjectItemCaseSensitive(body, "offset"), *data = cJSON_GetObjectItemCaseSensitive(body, "data");
    size_t decoded = 0;
    const bool valid = cJSON_IsNumber(offset) && offset->valuedouble == browserFirmwareReceived && cJSON_IsString(data) &&
        mbedtls_base64_decode(browserFirmwareBuffer.get(), BROWSER_FIRMWARE_CHUNK_BYTES, &decoded,
          reinterpret_cast<const unsigned char *>(data->valuestring), strlen(data->valuestring)) == 0 && decoded &&
        decoded <= browserFirmwareSize - browserFirmwareReceived;
    cJSON_Delete(body);
    if (!valid) { sendJson(400, "{\"error\":\"Upload position or data is invalid. Cancel and try again.\"}"); return; }
    if (!browserFirmwareReceived && browserFirmwareBuffer.get()[0] != ESP_IMAGE_HEADER_MAGIC) {
      stopBrowserFirmwareUpdate("invalid-image"); sendJson(400, "{\"error\":\"This is not an application firmware image.\"}"); return;
    }
    browserFirmwareFlashBusy = true; // Keep the timeout handler from freeing this decoded chunk.
    size_t written = 0; // Validate the full chunk after the controller mutex is reacquired.
    { WebResponseStateRelease unlocked; written = Update.write(browserFirmwareBuffer.get(), decoded); } // Allow normal sampling during partition writes.
    browserFirmwareFlashBusy = false; // The timeout handler may run again once the next activity time is committed.
    if (written != decoded) { // A short write cannot advance the client offset.
      otaDiagnostics.lastError = Update.getError(); stopBrowserFirmwareUpdate("write-failed");
      sendJson(500, "{\"error\":\"Firmware writing failed. The current firmware is still running.\"}"); return;
    }
    browserFirmwareReceived += decoded; browserFirmwareActivityMs = millis();
    otaDiagnostics.progressPercent = static_cast<uint8_t>(browserFirmwareReceived * 100ULL / browserFirmwareSize);
    sendJson(200, String("{\"received\":") + browserFirmwareReceived + "}");
  });
  webServer.on("/api/v1/firmware/abort", HTTP_POST, []() {
    if (!browserFirmwareAuthorized()) return;
    stopBrowserFirmwareUpdate("cancelled"); sendJson(200, "{\"cancelled\":true}");
  });
  webServer.on("/api/v1/firmware/finish", HTTP_POST, []() {
    if (!browserFirmwareAuthorized()) return;
    if (browserFirmwareReceived != browserFirmwareSize) { sendJson(400, "{\"error\":\"The firmware file has not finished uploading.\"}"); return; }
    browserFirmwareFlashBusy = true; // Serialize timeout cleanup with the final write and image check.
    bool accepted = false; // Preserve the SDK result across the unlocked interval.
    String image; // Keep the verified image identity ready for the caller.
    { WebResponseStateRelease unlocked; accepted = Update.end(); if (accepted) image = firmwareImageIdentity(browserFirmwarePartition); } // Avoid blocking contact monitoring during verification.
    browserFirmwareFlashBusy = false; // The HTTP worker once again owns the state mutex.
    if (!accepted) { // A failed verification leaves the running application selected.
      otaDiagnostics.lastError = Update.getError(); stopBrowserFirmwareUpdate("invalid-image");
      sendJson(400, "{\"error\":\"Firmware validation failed. The current firmware is still running.\"}"); return;
    }
    browserFirmwareBuffer.reset();
    browserFirmwareRestartMs = millis() + 1500;
    strlcpy(otaDiagnostics.state, "verified-rebooting", sizeof(otaDiagnostics.state));
    markCommissioningAction("browser-ota-accepted");
    logEvent("info", "ota", "Browser firmware image accepted; restarting into alternate slot");
    sendJson(200, String("{\"image_id\":\"") + image + "\",\"restarting\":true}");
  });
}

static bool validMacOrEmpty(const String &value) {
  if (!value.length()) return true;
  if (value.length() != 17) return false;
  for (size_t i = 0; i < value.length(); ++i) {
    if ((i + 1) % 3 == 0) { if (value[i] != ':') return false; }
    else if (!isxdigit(value[i])) return false;
  }
  return true;
}

static bool parseOptionalIoChannel(const String &text, uint8_t &channel) {
  if (!text.length()) return true; // Omitted fields preserve their existing assignment.
  if (text.length() != 1 || text[0] < '0' || text[0] > '8') return false;
  channel = static_cast<uint8_t>(text[0] - '0'); return true;
}

static bool projectedLocalOutputPolarity(const char *id, bool fallback, bool &activeHigh) { // Resolve the existing local device's configured output polarity without inventing a new device.
  const ModularDeviceRecord *record = findModularDevice(id); if (!record || !record->enabled || record->family != ModularDeviceFamily::LOCAL_IO) { activeHigh = PinMap::OUTPUT_ACTIVE_HIGH; return true; } // An unowned board output uses the board's fixed physical polarity.
  uint8_t inputChannel = 0, outputChannel = 0; if (!localDeviceChannels(*record, inputChannel, outputChannel)) return false; // Refuse an invalid saved mapping rather than guessing its electrical meaning.
  unsigned input = 0, output = 0, low = 0, high = 0; activeHigh = sscanf(record->serial, "%u,%u,%u,%u", &input, &output, &low, &high) == 4 ? high != 0 : fallback; return true; // Preserve explicit device polarity and use the candidate fallback only for a valid older record.
}
static bool ioOutputAssignmentsCanChange(const ControllerConfiguration &before, const ControllerConfiguration &after, String *reason) { // Check output transitions and distinguish invalid saved wiring from an active output.
  const uint8_t previous[] = {before.inverterOutputChannel, before.atsTransferAssistOutputChannel,
      before.acChargerOutputChannel, before.camperDcMasterOutputChannel, before.fanOutputChannel,
      before.renogyOutputChannel, before.generatorOutputChannel, before.spareOutputChannel, before.furnace.outputChannel};
  const uint8_t next[] = {after.inverterOutputChannel, after.atsTransferAssistOutputChannel,
      after.acChargerOutputChannel, after.camperDcMasterOutputChannel, after.fanOutputChannel,
      after.renogyOutputChannel, after.generatorOutputChannel, after.spareOutputChannel, after.furnace.outputChannel};
  bool inverterBefore = false, inverterAfter = false, renogyBefore = false, renogyAfter = false; if (!projectedLocalOutputPolarity("inverter", before.automationOutputsActiveHigh, inverterBefore) || !projectedLocalOutputPolarity("inverter", after.automationOutputsActiveHigh, inverterAfter) || !projectedLocalOutputPolarity("renogy", before.automationOutputsActiveHigh, renogyBefore) || !projectedLocalOutputPolarity("renogy", after.automationOutputsActiveHigh, renogyAfter)) { if (reason) *reason = "A saved device output mapping is invalid. Check Equipment settings."; return false; } // Report invalid wiring rather than guessing its polarity.
  const bool previousActiveHigh[] = {inverterBefore, before.atsTransferAssistOutputActiveHigh, // Preserve the actual inverter and transfer-assist polarities.
      before.acChargerOutputActiveHigh, before.camperDcMasterOutputActiveHigh, before.fanOutputActiveHigh, // Preserve charger, DC-load and fan polarities.
      renogyBefore, before.generatorCommandActiveHigh, PinMap::OUTPUT_ACTIVE_HIGH, PinMap::OUTPUT_ACTIVE_HIGH}; // Match actual local records and the spare board output.
  const bool nextActiveHigh[] = {inverterAfter, after.atsTransferAssistOutputActiveHigh, after.acChargerOutputActiveHigh, after.camperDcMasterOutputActiveHigh, after.fanOutputActiveHigh, renogyAfter, after.generatorCommandActiveHigh, PinMap::OUTPUT_ACTIVE_HIGH, PinMap::OUTPUT_ACTIVE_HIGH}; // Check each newly assigned output against its proposed electrical polarity.
  if (after.furnace.outputChannel && before.furnace.outputChannel != after.furnace.outputChannel && boardOutputMode(after.furnace.outputChannel)) { // Do not inherit a manual relay state.
    if (reason) *reason="Return the selected relay to Auto first."; // Describe how to release the manual owner.
    return false; // Preserve the current mapping.
  } // Check the old and the new relay before changing ownership.
  for (size_t index = 0; index < sizeof(previous)/sizeof(previous[0]); ++index) { // Include optional outputs without hardcoding an owner count.
    const bool polarityChanged = previousActiveHigh[index] != nextActiveHigh[index]; // Compare the actual projected electrical meaning for this output.
    if (previous[index] == next[index] && !polarityChanged) continue;
    if (index == 1 && atsState.assistActive) return false;
    if (index == 6 && (generatorState.commandOn || generatorState.pulseActive || generatorState.phase != GeneratorPhase::OFF)) return false;
    if (previous[index] >= 1 && previous[index] <= 8) { const size_t bit = previous[index] - 1; if (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown || localIoState.outputRequestedHigh[bit] == previousActiveHigh[index] || localIoState.outputLatchHigh[bit] == previousActiveHigh[index] || localIoState.outputPinHigh[bit] == previousActiveHigh[index]) return false; } // Release the old output only with known inactive command, latch and pin states.
    if (next[index] >= 1 && next[index] <= 8) { const size_t bit = next[index] - 1; if (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown || localIoState.outputRequestedHigh[bit] == nextActiveHigh[index] || localIoState.outputLatchHigh[bit] == nextActiveHigh[index] || localIoState.outputPinHigh[bit] == nextActiveHigh[index]) return false; } // Assign the new output only when it is also inactive under its proposed polarity.
  }
  return true;
}

static bool atsWiringChanged(const ControllerConfiguration &before, const ControllerConfiguration &after) {
  return before.transfer.design != after.transfer.design || before.transfer.inverter != after.transfer.inverter || before.transfer.linePower != after.transfer.linePower || // A mode change invalidates all previous position and command evidence.
      before.atsTransferAssistOutputChannel != after.atsTransferAssistOutputChannel ||
      before.atsUseOutputVoltageFeedback != after.atsUseOutputVoltageFeedback ||
      before.camperAcPresentInputChannel != after.camperAcPresentInputChannel ||
      before.camperAcPresentInputActiveLow != after.camperAcPresentInputActiveLow ||
      before.atsTransferAssistOutputActiveHigh != after.atsTransferAssistOutputActiveHigh ||
      before.atsPositionAInputChannel != after.atsPositionAInputChannel ||
      before.atsPositionBInputChannel != after.atsPositionBInputChannel ||
      before.atsPositionAInputActiveLow != after.atsPositionAInputActiveLow ||
      before.atsPositionBInputActiveLow != after.atsPositionBInputActiveLow ||
      before.aAcPresentInputChannel != after.aAcPresentInputChannel ||
      before.bAcPresentInputChannel != after.bAcPresentInputChannel ||
      before.aAcPresentInputActiveLow != after.aAcPresentInputActiveLow ||
      before.bAcPresentInputActiveLow != after.bAcPresentInputActiveLow ||
      before.atsNaturalTransferGraceMs != after.atsNaturalTransferGraceMs ||
      before.atsTransferTimeoutMs != after.atsTransferTimeoutMs;
}

static bool validTransferSwitchEdit(const ControllerConfiguration &before, const ControllerConfiguration &after) { // Use one transfer-wiring rule for both settings editors.
  if (!after.validTransferMap()) return false; // Require every independent input before accepting contactor wiring.
  if (before.transfer.design != TransferDesign::UNCONFIRMED && before.transfer.design != after.transfer.design) return false; // A live edit cannot turn a commissioned pair into unrelated relay outputs.
  if (after.transfer.dual()) { // Only adopt the new map from a quiescent installation.
    if (!atsWiringChanged(before, after)) return true; // An unrelated save does not operate the switch.
    if (atsState.pair.command != AtsSource::OFF || atsState.releaseUnverified || !localIoState.outputLatchKnown || !localIoState.outputPinsKnown) return false; // Require open commands and actual board readback.
    for (uint8_t ch : {before.transfer.inverter, before.transfer.linePower, after.transfer.inverter, after.transfer.linePower}) { // Check both old and proposed owners.
      if (ch && (ch > 8 || boardOutputMode(ch) || localIoState.outputRequestedHigh[ch - 1] || localIoState.outputLatchHigh[ch - 1] || localIoState.outputPinHigh[ch - 1])) return false; // Do not carry forward a manual relay.
    } // End relay bank preflight.
    return true; // Disjoint ownership is enforced by the registry and card validators.
  } // Legacy still follows its original wiring requirements.
  if (!atsWiringChanged(before, after)) return true; // Preserve unrelated settings on existing installations.
  const bool configured = after.atsTransferAssistOutputChannel || after.atsPositionAInputChannel || after.atsPositionBInputChannel || after.atsUseOutputVoltageFeedback; // Source and camper voltage inputs also serve independent monitoring.
  if (!configured) return true; // A completely unassigned switch needs no transfer wiring.
  const bool feedback = after.atsUseOutputVoltageFeedback ? after.camperAcPresentInputChannel != 0 : after.atsPositionAInputChannel && after.atsPositionBInputChannel; // Check the selected physical feedback path.
  return after.atsTransferAssistOutputChannel && after.aAcPresentInputChannel && after.bAcPresentInputChannel && after.atsTransferTimeoutMs && feedback; // An active switch needs an output, both sources, a time limit and feedback.
}

static bool ioInputAssignmentsChanged(const ControllerConfiguration &before, const ControllerConfiguration &after) { // Identify input changes that invalidate prior physical observations.
  return before.inverterFeedbackEnabled != after.inverterFeedbackEnabled || before.generatorFeedbackEnabled != after.generatorFeedbackEnabled || // Require new observations when a feedback path is enabled or disabled.
      before.aAcPresentInputChannel != after.aAcPresentInputChannel || // Recheck the Source A input channel.
      before.atsUseOutputVoltageFeedback != after.atsUseOutputVoltageFeedback || // Recheck the selected transfer feedback method.
      before.camperAcPresentInputChannel != after.camperAcPresentInputChannel || // Recheck the camper AC input channel.
      before.camperAcPresentInputActiveLow != after.camperAcPresentInputActiveLow || // Recheck camper AC input polarity.
      before.bAcPresentInputChannel != after.bAcPresentInputChannel || // Recheck the Source B input channel.
      before.atsPositionAInputChannel != after.atsPositionAInputChannel || // Recheck the Source A position input.
      before.atsPositionBInputChannel != after.atsPositionBInputChannel || // Recheck the Source B position input.
      before.vehiclePowerAvailableInputChannel != after.vehiclePowerAvailableInputChannel || // Recheck the vehicle power input.
      before.generatorRunningInputChannel != after.generatorRunningInputChannel || // Recheck the generator running input.
      before.aAcPresentInputActiveLow != after.aAcPresentInputActiveLow || // Recheck Source A input polarity.
      before.bAcPresentInputActiveLow != after.bAcPresentInputActiveLow || // Recheck Source B input polarity.
      before.atsPositionAInputActiveLow != after.atsPositionAInputActiveLow || // Recheck Source A position polarity.
      before.atsPositionBInputActiveLow != after.atsPositionBInputActiveLow || // Recheck Source B position polarity.
      before.vehiclePowerAvailableInputActiveLow != after.vehiclePowerAvailableInputActiveLow || // Recheck vehicle power input polarity.
      before.generatorRunningInputActiveLow != after.generatorRunningInputActiveLow; // Recheck generator running input polarity.
}

class SettingsLiveSafety { // Reuse existing physical safeguards before a complete settings candidate is published.
 public:
  static bool check(const SettingsSnapshot &snapshot, String &error) { // Validate live output and interface state without applying the candidate.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) != pdTRUE) { error = "Control state is busy. Try again."; return false; } // Wait a bounded interval without stopping the control owner.
    const bool safe = checkLocked(snapshot, error); // Share exactly the same checks with a guarded live exchange.
    xSemaphoreGiveRecursive(stateMutex); // Release control state before any storage transaction.
    return safe; // The transaction must still recheck these conditions before publication.
  }
  static bool checkLocked(const SettingsSnapshot &snapshot, String &error) { // Run the established physical safeguards with the caller's control lock held.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle()) { error = "Control state is busy. Try again."; return false; } // Refuse a safety decision outside the live-state boundary.
    return [&]() { // Keep all physical-state observations under the existing mutex.
      String outputReason; if (!ioOutputAssignmentsCanChange(controllerConfig, snapshot.controller, &outputReason)) { error = outputReason.length() ? outputReason : "Turn off the affected outputs and check their status. Unassign an output before reversing its polarity."; return false; } // Explain invalid wiring separately from inactive-output requirements.
      if (!SettingsRegistryCodec::localChangesSafe(snapshot.devices, snapshot.controller, error)) return false; // Preserve the existing device mapping and removal gates.
      for (size_t index = 0; index < snapshot.devices.size(); ++index) { // Inspect each proposed SmartSolar private-control identity.
        const ModularDeviceRecord &record = snapshot.devices.data()[index]; if (strcmp(record.type, "SmartSolar30") || record.transport != ModularDeviceTransport::BLUETOOTH_LE) continue; // Apply the existing Bluetooth-specific requirements only to that supported connection.
        const ModularDeviceRecord *old = findModularDevice(record.id); // Compare with the same live configured device when present.
        const bool changed = !old || strcmp(old->type, record.type) || old->transport != record.transport || strcmp(old->address, record.address) || strcmp(old->keyHex, record.keyHex) || strcmp(old->pairingPin, record.pairingPin) || strcmp(old->serial, record.serial); // Distinguish a new connection from an untouched legacy identity.
        if (changed && (strlen(record.pairingPin) != 6 || !record.serial[0])) { error = "Provide the SmartSolar pairing PIN and controller serial for this Bluetooth connection."; return false; } // Match the existing device editor without silently discarding incomplete legacy records.
      }
    if (!prepareInverterRemoteConfigurationChange(snapshot.controller, error)) return false; // Check the actual assignment directly without a second full configuration copy.
      if (!validTransferSwitchEdit(controllerConfig, snapshot.controller)) { error = "Check transfer wiring, source inputs and relay state before changing the switch."; return false; } // Apply the shared transfer validation before accepting the document.
      return true; // No checked live-output or interface gate rejected the candidate.
    }(); // Return the complete bounded live-state inspection without releasing the caller's mutex.
  }
};
bool migrateLegacySettingsToCard(String &error); // Publish the first generation only after an authenticated explicit request.
// The laptop stages its management public point only. No secret ships in an update.
static const char managementOwnerHex[] = "SOLSTICE_MANAGEMENT_P256_STAGING_MARKER"; // Unstaged sketches cannot authorize a private request.
#include "ManagementIdentity.h" // Provision the private controller identity at boot and derive the owner key on demand.
void prepareManagementIdentity() { ManagementIdentity::prepare(); } // Keep the sketch entry independent of web service types.
class SettingsRemoteAuth { // Bound private requests to the management identity and requesting peer.
 public:
  ~SettingsRemoteAuth() { clear(); } // Erase the derived key and pending challenges on shutdown.
  SettingsRemoteAuth(const SettingsRemoteAuth &) = delete; // Keep one owner for the derived authentication key.
  SettingsRemoteAuth &operator=(const SettingsRemoteAuth &) = delete; // Prevent accidental copies of the key.
  SettingsRemoteAuth() = default; // Start with no provisioned private-settings access.
  bool initialize() { // Cache the agreement result across settings changes, never across reboots.
    if (ready_) return true; // No SD reads or cryptography for an already provisioned session.
    ready_ = ManagementIdentity::derive(key_, board_); // Use only the management public key embedded by the owner.
    if (!ready_) clear(); // Remove partial results on allocation or provisioning failure.
    return ready_; // Keep private operations closed when the key is unavailable.
  }
  const uint8_t *publicPoint() const { return board_; } // The laptop pins this public point after the first trusted installation.
  void expireChallenges() { mbedtls_platform_zeroize(challenges_, sizeof(challenges_)); } // Never carry a request over to a new generation.
  bool issue(uint32_t peer, uint8_t nonce[16]) { // Issue a short-lived challenge to one requesting network peer.
    if (!ready_ || !peer || !nonce) return false; // Refuse an unconfigured key or invalid peer.
    const uint32_t now = millis(); size_t selected = capacity(); // Select only an unused or expired challenge slot.
    for (size_t index = 0; index < capacity(); ++index) if (!challenges_[index].active || now - challenges_[index].issued >= lifetimeMs()) { selected = index; break; } // Retire expired challenges without blocking active requests.
    if (selected == capacity()) return false; // Bound concurrent authentication state.
    uint8_t fresh[16]{}; bool unique = false; // Create a fresh challenge without retaining an unverified duplicate.
    for (unsigned attempt = 0; attempt < 3 && !unique; ++attempt) { // Bound the unlikely duplicate-randomness retry.
      esp_fill_random(fresh, sizeof(fresh)); unique = true; // Fill the entire nonce from the hardware random source.
      for (size_t index = 0; index < capacity(); ++index) if (challenges_[index].active && equal(challenges_[index].nonce, fresh, sizeof(fresh))) { unique = false; break; } // Never reuse a currently active challenge.
    }
    if (!unique) { mbedtls_platform_zeroize(fresh, sizeof(fresh)); return false; } // Refuse repeated randomness instead of weakening replay protection.
    Challenge &challenge = challenges_[selected]; mbedtls_platform_zeroize(&challenge, sizeof(challenge)); // Clear any expired slot before reuse.
    memcpy(challenge.nonce, fresh, sizeof(fresh)); challenge.peer = peer; challenge.issued = now; challenge.active = true; memcpy(nonce, fresh, sizeof(fresh)); // Bind the single-use challenge to this peer.
    mbedtls_platform_zeroize(fresh, sizeof(fresh)); return true; // Clear the temporary nonce and return the issued challenge.
  }
  bool verify(uint32_t peer, const uint8_t nonce[16], const uint8_t tag[32], const char *operation, const uint8_t *body, size_t length) { // Verify one bounded request and consume its challenge.
    if (!ready_ || !peer || !nonce || !tag || !operation || (!body && length) || length > 4096U || !validOperation(operation)) return false; // Reject malformed or oversized requests.
    const uint32_t now = millis(); size_t selected = capacity(); // Find the active challenge for this peer.
    for (size_t index = 0; index < capacity(); ++index) if (challenges_[index].active && challenges_[index].peer == peer && now - challenges_[index].issued < lifetimeMs() && equal(challenges_[index].nonce, nonce, 16)) { selected = index; break; } // Accept only an unexpired exact match.
    if (selected == capacity()) return false; // Reject unknown, expired or replayed challenges.
    mbedtls_platform_zeroize(&challenges_[selected], sizeof(challenges_[selected])); // Consume the challenge before checking its authentication tag.
    uint8_t bodyHash[32]{}, message[64]{}, expected[32]{}; const uint8_t empty = 0; // Keep request-authentication buffers bounded.
    bool ok = mbedtls_sha256(body ? body : &empty, length, bodyHash, 0) == 0; // Bind the tag to the exact request body.
    if (ok) { memcpy(message, operation, strlen(operation)); memcpy(message + 16, nonce, 16); memcpy(message + 32, bodyHash, 32); } // Combine the fixed-width operation, challenge and body digest.
    const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256); // Select the same HMAC algorithm as key derivation.
    ok = ok && sha && mbedtls_md_hmac(sha, key_, sizeof(key_), message, sizeof(message), expected) == 0 && equal(expected, tag, sizeof(expected)); // Require a complete constant-time authentication match.
    mbedtls_platform_zeroize(bodyHash, sizeof(bodyHash)); mbedtls_platform_zeroize(message, sizeof(message)); mbedtls_platform_zeroize(expected, sizeof(expected)); // Clear transient authentication data.
    return ok; // Report only an authenticated, non-replayed request.
  }
  bool serverProof(const uint8_t clientNonce[16], const uint8_t nonce[16], uint8_t output[32]) const { // Prove management-key possession before a client sends private file contents.
    if (!ready_ || !clientNonce || !nonce || !output) return false; // Refuse proof without an initialized key and both complete challenges.
    static const char domain[] = "Solstice private settings server v1"; // Separate server proofs from signed client operations.
    uint8_t message[sizeof(domain) - 1U + 32U]{}; memcpy(message, domain, sizeof(domain) - 1U); memcpy(message + sizeof(domain) - 1U, clientNonce, 16U); memcpy(message + sizeof(domain) - 1U + 16U, nonce, 16U); // Bind this proof to fresh client and controller challenges.
    const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256); const bool ok = sha && mbedtls_md_hmac(sha, key_, sizeof(key_), message, sizeof(message), output) == 0; // Authenticate the challenge using the private settings key.
    mbedtls_platform_zeroize(message, sizeof(message)); return ok; // Erase temporary authentication material before returning.
  }
  void clear() { mbedtls_platform_zeroize(key_, sizeof(key_)); mbedtls_platform_zeroize(challenges_, sizeof(challenges_)); ready_ = false; } // Remove the derived key and every pending challenge.
 private:
  struct Challenge { uint8_t nonce[16]{}; uint32_t peer = 0, issued = 0; bool active = false; }; // Bind each pending nonce to its requesting peer and issue time.
  static constexpr size_t capacity() { return 4; } // Bound memory used by concurrent private-settings requests.
  static constexpr uint32_t lifetimeMs() { return 30000U; } // Expire unused challenges after thirty seconds.
  static bool equal(const uint8_t *first, const uint8_t *second, size_t size) { unsigned difference = 0; for (size_t index = 0; index < size; ++index) difference |= first[index] ^ second[index]; return difference == 0; } // Compare every byte without an early exit.
  static bool validOperation(const char *operation) { return !strcmp(operation, "read") || !strcmp(operation, "recover") || !strcmp(operation, "initial-migrate") || !strcmp(operation, "mig-status") || !strcmp(operation, "upload-start") || !strcmp(operation, "upload-chunk") || !strcmp(operation, "upload-finish") || !strcmp(operation, "upload-abort") || !strcmp(operation, "usb-host-cycle") || !strcmp(operation,"daily-restore") || !strcmp(operation,"card-maint") || !strcmp(operation,"restore-start") || !strcmp(operation,"restore-chunk") || !strcmp(operation,"card-list") || !strcmp(operation,"card-file"); } // Bind authentication to a specific supported action.
  uint8_t board_[65]{}, key_[32]{}; Challenge challenges_[4]{}; bool ready_ = false; // Keep one derived key and a bounded set of single-use challenges.
};
class SettingsPrivatePayload { // Own a verified upload independently while a worker validates or commits it.
 public:
  SettingsPrivatePayload() = default; // Start with no private document.
  SettingsPrivatePayload(const SettingsPrivatePayload &) = delete; // Prevent multiple owners of the same credentials.
  SettingsPrivatePayload &operator=(const SettingsPrivatePayload &) = delete; // Prevent accidental shared ownership.
  ~SettingsPrivatePayload() { clear(); } // Wipe the verified document when the worker finishes.
  static SettingsPrivatePayload *create() { void *memory = heap_caps_malloc(sizeof(SettingsPrivatePayload), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); return memory ? new (memory) SettingsPrivatePayload() : nullptr; } // Allocate the transfer owner in PSRAM.
  static void destroy(SettingsPrivatePayload *payload) { if (!payload) return; payload->~SettingsPrivatePayload(); mbedtls_platform_zeroize(payload, sizeof(SettingsPrivatePayload)); heap_caps_free(payload); } // Clear and release the transfer owner.
  const char *data() const { return data_; } // Expose the verified document only to its owning worker.
  size_t size() const { return size_; } // Preserve the exact verified byte count.
 private:
  friend class SettingsPrivateUpload; // Permit the upload owner to transfer a verified buffer exactly once.
  bool adopt(char *data, size_t size) { if (data_ || !data || !size) return false; data_ = data; size_ = size; return true; } // Take exclusive ownership of a complete buffer.
  void clear() { if (data_) { mbedtls_platform_zeroize(data_, size_ + 1U); heap_caps_free(data_); } data_ = nullptr; size_ = 0; } // Wipe and release the private document.
  char *data_ = nullptr; size_t size_ = 0; // Retain only the worker-owned buffer and its length.
};
class SettingsJsonFraming { // Reject truncated, concatenated or trailing data before parsing a private settings file.
 public:
  static bool valid(const char *data, size_t size) { // Require exactly one bounded JSON object.
    if (!data || !size || size > 262144U) return false; // Refuse absent or oversized input.
    size_t index = 0; while (index < size && whitespace(data[index])) ++index; // Skip only JSON whitespace before the document.
    if (index == size || data[index] != '{') return false; // Require the outer settings object.
    char nesting[64]{}; size_t depth = 0; bool quoted = false, escaped = false; // Bound nesting while tracking strings and escapes.
    for (; index < size; ++index) { // Scan every byte exactly once.
      const unsigned char value = static_cast<unsigned char>(data[index]); // Inspect bytes without signed-character ambiguity.
      if (quoted) { // Brackets and separators inside strings do not affect framing.
        if (value < 0x20U) return false; // JSON strings cannot contain raw control bytes.
        if (escaped) { escaped = false; continue; } // Let the JSON parser validate the escaped character.
        if (value == '\\') { escaped = true; continue; } // Track the next escaped character.
        if (value == '"') quoted = false;
        continue; // Ignore all other string contents for framing.
      }
      if (value == '"') { quoted = true; continue; }
      if (value == '{' || value == '[') { if (depth == sizeof(nesting)) return false; nesting[depth++] = static_cast<char>(value); continue; } // Track bounded object and array nesting.
      if (value == '}' || value == ']') { // Validate the matching opening delimiter.
        if (!depth || (value == '}' ? nesting[depth - 1] != '{' : nesting[depth - 1] != '[')) return false; // Reject unbalanced or mismatched delimiters.
        if (--depth == 0) { for (++index; index < size; ++index) if (!whitespace(data[index])) return false; return true; } // Accept only whitespace after the outer object closes.
        continue; // Continue inside the enclosing object or array.
      }
      if (value < 0x20U && !whitespace(static_cast<char>(value))) return false; // Reject embedded NULs and other raw control bytes.
    }
    return false; // A missing closing object or incomplete string is not a complete document.
  }
 private:
  static bool whitespace(char value) { return value == ' ' || value == '\t' || value == '\r' || value == '\n'; } // Accept only JSON's four whitespace characters.
};
class SettingsPrivateUpload { // Stage one authenticated settings-file upload in PSRAM before validation.
 public:
  ~SettingsPrivateUpload() { clear(); } // Erase all private upload data on shutdown.
  SettingsPrivateUpload(const SettingsPrivateUpload &) = delete; // Keep one owner for uploaded credentials.
  SettingsPrivateUpload &operator=(const SettingsPrivateUpload &) = delete; // Prevent accidental copies of the upload buffer.
  SettingsPrivateUpload() = default; // Start without an active private upload.
  bool begin(uint32_t peer, size_t size, const uint8_t digest[32], uint8_t token[16]) { // Reserve a bounded upload for one authenticated management peer.
    expire(); // Retire an abandoned session before accepting another upload.
    if (data_ || !peer || !size || size > maximumBytes() || !digest || !token) return false; // Reject overlapping, empty or oversized sessions.
    char *data = static_cast<char *>(heap_caps_malloc(size + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Keep the private document away from internal network RAM.
    if (!data) return false; // Leave the committed settings untouched when PSRAM is unavailable.
    esp_fill_random(token_, sizeof(token_)); memcpy(token, token_, sizeof(token_)); memcpy(digest_, digest, sizeof(digest_)); // Bind a random session token and expected content hash.
    data_ = data; size_ = size; received_ = 0; peer_ = peer; lastActivity_ = millis(); verified_ = false; // Publish the new bounded upload state.
    return true; // The caller may now send authenticated ordered chunks.
  }
  bool append(uint32_t peer, const uint8_t token[16], size_t offset, const uint8_t *data, size_t size) { // Accept one authenticated in-order chunk.
    expire(); // Discard an abandoned session before inspecting new data.
    if (!matches(peer, token) || verified_ || !data || !size || size > 2048U || offset != received_ || size > size_ - received_) return false; // Reject stale, out-of-order or oversized data.
    memcpy(data_ + received_, data, size); received_ += size; lastActivity_ = millis(); // Copy only the checked bytes into the private buffer.
    return true; // A chunk acknowledgement does not claim a settings save.
  }
  bool finish(uint32_t peer, const uint8_t token[16]) { // Verify the entire staged document before parsing or publication.
    expire(); // Refuse a session that expired before completion.
    if (!matches(peer, token) || received_ != size_) return false; // Require the exact authenticated upload and complete byte count.
    uint8_t actual[32]{}; const bool hashed = mbedtls_sha256(reinterpret_cast<const uint8_t *>(data_), size_, actual, 0) == 0; // Hash the complete private document in place.
    const bool matchesDigest = hashed && equal(actual, digest_, sizeof(actual)); mbedtls_platform_zeroize(actual, sizeof(actual)); // Compare the full hash without leaving a temporary copy.
    if (!matchesDigest) return false; // Preserve the committed settings after an incomplete or altered transfer.
    data_[size_] = 0; verified_ = true; lastActivity_ = millis(); return true; // Permit later parsing only after the complete digest matches.
  }
  bool take(uint32_t peer, const uint8_t token[16], SettingsPrivatePayload &payload) { // Transfer a verified upload to exactly one validation worker.
    expire(); if (!matches(peer, token) || !verified_ || !payload.adopt(data_, size_)) return false; // Require the owning session and an empty payload owner.
    data_ = nullptr; size_ = 0; clear(); return true; // Transfer ownership before clearing the web session and its token.
  }
  bool abort(uint32_t peer, const uint8_t token[16]) { expire(); if (!matches(peer, token)) return false; clear(); return true; } // Let the authenticated owner erase a staged upload.
  void service() { expire(); } // Clear expired uploads on the owning web task without waiting for another request.
  void clear() { // Erase the private upload and release its PSRAM allocation.
    if (data_) { mbedtls_platform_zeroize(data_, size_ + 1U); heap_caps_free(data_); } // Wipe the full allocated document before freeing it.
    data_ = nullptr; size_ = received_ = 0; peer_ = lastActivity_ = 0; verified_ = false; // Reset non-secret session state.
    mbedtls_platform_zeroize(token_, sizeof(token_)); mbedtls_platform_zeroize(digest_, sizeof(digest_)); // Erase the session token and content digest.
  }
 private:
  static constexpr size_t maximumBytes() { return 262144U; } // Match the journal's maximum private document size.
  static bool equal(const uint8_t *first, const uint8_t *second, size_t size) { unsigned difference = 0; for (size_t index = 0; index < size; ++index) difference |= first[index] ^ second[index]; return difference == 0; } // Compare every token or digest byte.
  bool matches(uint32_t peer, const uint8_t token[16]) const { return data_ && token && peer && peer == peer_ && equal(token_, token, sizeof(token_)); } // Require the owning peer and full session token.
  void expire() { if (data_ && millis() - lastActivity_ >= 120000UL) clear(); } // Clear an upload after two minutes without activity.
  char *data_ = nullptr; size_t size_ = 0, received_ = 0; uint32_t peer_ = 0, lastActivity_ = 0; bool verified_ = false; // Bound one active transfer.
  uint8_t token_[16]{}, digest_[32]{}; // Retain only the session token and expected full-document hash.
};
static int compareSavedAndLiveSettings(const SettingsSnapshot &saved, const SettingsSnapshot &live) { // Distinguish matching, conflicting and uncheckable settings without exposing their values.
  uint8_t savedDigest[32]{}, liveDigest[32]{}; const bool checked = SettingsMigrationSource::fingerprint(saved, savedDigest) && SettingsMigrationSource::fingerprint(live, liveDigest); // Include the complete saved configuration, devices and network identity in both checks.
  const bool matches = checked && memcmp(savedDigest, liveDigest, sizeof(savedDigest)) == 0 && SettingsMigrationSource::sameRuntimeProjection(saved, live, nullptr); mbedtls_platform_zeroize(savedDigest, sizeof(savedDigest)); mbedtls_platform_zeroize(liveDigest, sizeof(liveDigest)); // Compare serialized settings and derived live connections, then clear the fingerprints.
  return !checked ? -1 : matches ? 1 : 0; // Refuse an uncheckable state rather than treating it as unchanged.
}
#include "SettingsTransactions.h" // Prepared private edits, generation checks and verified settings exchange.
bool settingsPrivateEditPending() { return settingsNetworkTrialEdit != nullptr; } // Keep ordinary saves separate from the one active full-file edit.
static bool scheduleMixedSettings(const ControllerConfiguration &candidate, String &error) { // Prepare a combined form and Wi-Fi change as one complete settings edit.
  if (settingsNetworkTrialEdit || settingsInterruptedUpload || !webServerTaskHandle || xTaskGetCurrentTaskHandle() != webServerTaskHandle) { error = "Another settings change is in progress."; return false; } // Keep one owner for the complete settings transaction.
  SettingsPreparedUpload *edit = SettingsPreparedUpload::create(); SettingsSnapshot *desired = SettingsSnapshot::create(), *decoded = SettingsSnapshot::create(); // Prepare isolated private snapshots in external RAM.
  if (!edit || !desired || !decoded) { SettingsPreparedUpload::destroy(edit); SettingsSnapshot::destroy(desired); SettingsSnapshot::destroy(decoded); error = "Not enough memory to prepare settings."; return false; } // Leave live settings unchanged on allocation failure.
  bool scheduled = false; { WebResponseStateRelease release; SettingsPsramAllocator allocator; JsonDocument document(&allocator); // Prepare the complete document without holding the control lock over storage.
    if (!SettingsMigrationSource::captureLive(*desired, SETTINGS_CONTROL_LOCK_WAIT_MS) || !SettingsMigrationSource::verifyWifiSnapshot(*desired) || !settingsJournal.copyCandidate(document)) error = "Current settings could not be read."; // Require the current confirmed settings and profile.
    else { desired->controller = candidate; strlcpy(desired->wifi.name, candidate.wifiSsid, sizeof(desired->wifi.name)); strlcpy(desired->wifi.password, candidate.wifiPassword, sizeof(desired->wifi.password)); // Combine the requested controller fields and wireless credentials.
      uint8_t before[32]{}, after[32]{}; const bool encoded = SettingsDocumentCodec::write(document["Settings"].to<JsonObject>(), *desired) && !document.overflowed() && SettingsDocumentCodec::read(document["Settings"], *decoded); const bool same = encoded && SettingsMigrationSource::fingerprint(*desired, before) && SettingsMigrationSource::fingerprint(*decoded, after) && memcmp(before, after, sizeof(before)) == 0 && SettingsMigrationSource::sameRuntimeProjection(*desired, *decoded, nullptr); mbedtls_platform_zeroize(before, sizeof(before)); mbedtls_platform_zeroize(after, sizeof(after)); // Reject a form that cannot be represented exactly in the single file.
      if (!same) error = "The requested device settings need to be changed on their device page."; // Never silently lose a device identity or wiring change.
      else if (edit->prepareDocument(document, error) && edit->needsNetworkTrial()) { settingsNetworkTrialEdit = edit; settingsNetworkTrialStart = millis() + 1500UL; settingsNetworkStep = 0; settingsTrialWired = settingsTrialWifi = false; scheduled = true; } // Run all changed network paths before one final save.
    }
  } // Reacquire the web task's original control boundary.
  SettingsSnapshot::destroy(desired); SettingsSnapshot::destroy(decoded); if (!scheduled) SettingsPreparedUpload::destroy(edit); return scheduled; // Erase unused private state and retain only an active coordinator.
}
static void serviceDeferredSettingsSave() { // Save serial-origin changes after the control owner has returned.
  static uint32_t retryAt = 0; const uint32_t requested = deferredSettingsRequested.load(std::memory_order_acquire); if (requested == deferredSettingsCompleted.load(std::memory_order_acquire) || settingsPrivateEditPending() || settingsNetworkSavePending() || static_cast<int32_t>(millis() - retryAt) < 0) return; // Wait for the active settings or network transaction to finish.
  retryAt = millis() + 5000UL; String error; if (saveCurrentSettingsToCard(error)) { deferredSettingsCompleted.store(requested, std::memory_order_release); Serial.println("Settings saved to the SD card"); } // Confirm only the requests captured before this save; later requests remain pending.
}
class WebSettingsPriorityScope { // Web-task-only scoped admission; never leave priority set while waiting for a network trial.
  bool active_,previous_;
 public:
  explicit WebSettingsPriorityScope(bool active):active_(active),previous_(active ? webSettingsWritePending.exchange(true,std::memory_order_acq_rel) : false) {}
  ~WebSettingsPriorityScope(){if(active_)webSettingsWritePending.store(previous_,std::memory_order_release);}
  WebSettingsPriorityScope(const WebSettingsPriorityScope &)=delete;
  WebSettingsPriorityScope &operator=(const WebSettingsPriorityScope &)=delete;
};
static void servicePendingNetworkSettingsEdit() { // Test each changed network path and then save the complete settings file once.
  SettingsPreparedUpload *edit = settingsNetworkTrialEdit; if (!edit) return; const uint32_t now = millis(); String error; // Leave ordinary service unchanged without a pending edit.
  if (!settingsNetworkStep) { // Choose the next required trial after the submitting response has left.
    if (static_cast<int32_t>(now - settingsNetworkTrialStart) < 0) return; const SettingsSnapshot *candidate = edit->candidate(); if (!candidate) settingsNetworkStep = 5; // Stop if the isolated candidate is unavailable.
    else if (edit->wiredChanged() || edit->wifiChanged()) { // Run the existing wired or wireless trial without saving an intermediate file.
      if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) return; // Wait for the shared control boundary.
      const bool wifi = !edit->wiredChanged(); const bool ready = edit->networkTrialStartReadyLocked(error); const bool started = ready && (wifi ? WifiProfileJournal::save(candidate->wifi, true, error) : stageEthernetConfiguration(encodeEthernetProfile(candidate->ethernet), error)); // Start only from the exact current baseline.
      if (started) { externalNetworkTrial.store(1); settingsNetworkStep = wifi ? 2 : 1; if (wifi) settingsTrialWifi = true; else settingsTrialWired = true; settingsNetworkTrialStart = now; } else { settingsNetworkStep = 5; if (error.length()) logEvent("warning", "network", String("Settings network trial failed: ") + error.substring(0, 160)); } xSemaphoreGiveRecursive(stateMutex); return; // Preserve the trial failure and leave the old file committed.
    } else settingsNetworkStep = 4; // Save after all local network trials are finished.
  }
  if (settingsNetworkStep == 1 || settingsNetworkStep == 2) { // Wait for the network owner to finish its bounded trial.
    const int state = externalNetworkTrial.load(); if (state == 1 && now - settingsNetworkTrialStart < 50000UL) return; // Allow the existing trial and rollback window to run.
    if (state == 2) { if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) return; const bool wifi = settingsNetworkStep == 2; const bool rebased = edit->rebaseNetworkTrialLocked(wifi, error); if (rebased) { if (wifi) settingsTrialWifi = true; else settingsTrialWired = true; } else if (error.length()) logEvent("warning", "network", String("Settings network verification failed: ") + error.substring(0, 160)); externalNetworkTrial.store(0); xSemaphoreGiveRecursive(stateMutex); settingsNetworkStep = rebased ? 0 : 5; settingsNetworkTrialStart = now; return; } // Bind the tested path to the candidate and retain any verification failure.
    settingsNetworkStep = 5; // Restore all previously tested paths after a failure or timeout.
  }
  WebSettingsPriorityScope storagePriority(settingsNetworkStep==4 || settingsNetworkStep==5); // Delayed commit/rollback uses the same short settings priority as a normal switch.
  bool applied = false, saved = false; // Track an actual live exchange separately from durable publication.
  if (settingsNetworkStep == 4 && edit->stage(error) && edit->recheck(error)) { if (stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) == pdTRUE) { applied = edit->applyLiveLocked(error); xSemaphoreGiveRecursive(stateMutex); } if (applied) saved = edit->publishApplied(error); } // Save all requested changes in one generation after the trials.
  if (!saved && !applied && (settingsTrialWired || settingsTrialWifi)) { // Restore all previously tested paths when the complete edit did not apply.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) { settingsNetworkStep = 5; return; } // Retry rollback when the control boundary is busy.
    if (settingsTrialWifi) { WifiProfileJournal::trial = false; WifiProfileJournal::unifiedApplyAt = 0; stopWifiHotspot(); WiFi.disconnect(false, false); wifiOnline = false; WifiProfileJournal::apply(edit->originalWifi()); hotspotProfileChange = "restored"; strlcpy(wifiDiagnostics.profileChange, "previous-network-restored", sizeof(wifiDiagnostics.profileChange)); } // Cancel any in-flight trial and restore the exact prior wireless profile.
    if (settingsTrialWired) { ethernetApplyMs = 0; savedEthernetProfile = edit->originalEthernet(); restoreEthernetProfile(); } // Cancel any in-flight trial and restore the exact prior Ethernet profile.
    xSemaphoreGiveRecursive(stateMutex); // Release the control boundary after restoring network state.
  }
  if (!saved && error.length()) logEvent("warning", "network", String("Settings network change failed: ") + error.substring(0, 160)); // Preserve the bounded failure reason once after rollback.
  if (saved && stateMutex && xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY) == pdTRUE) { if (settingsTrialWifi) { hotspotProfileChange = "saved"; strlcpy(wifiDiagnostics.profileChange, "connected", sizeof(wifiDiagnostics.profileChange)); } if (settingsTrialWired) ethernetProfileChange = "saved"; xSemaphoreGiveRecursive(stateMutex); } // Report only network paths included in a completed card save.
  externalNetworkTrial.store(0); if (!saved && !applied) edit->cancel();
  if (!SettingsPreparedUpload::destroy(edit)) settingsInterruptedUpload = edit; // Retain a staged edit if recovery is still needed.
  settingsNetworkTrialEdit = nullptr; settingsNetworkStep = 0; settingsTrialWired = settingsTrialWifi = false; // Release the coordinator after success or failure.
}
static bool saveControlCandidate(uint8_t setting,int value,const ControllerConfiguration *policy,String &error) { // Stage battery and AC policy edits using the same checked SD transaction as transfer settings.
  if (!stateMutex || !webServerTaskHandle || xTaskGetCurrentTaskHandle() != webServerTaskHandle || xSemaphoreGetMutexHolder(stateMutex) != webServerTaskHandle || settingsInterruptedUpload || (setting > 3 && !policy)) { error = "Settings are not ready to save."; return false; } // Require the owning web task and an available transaction.
  if (settingsNetworkSavePending() || settingsPrivateEditPending()) { error = "Another settings or network change is in progress."; return false; } // Do not overlap the private or network settings coordinator.
  SettingsSaveSlot slot; if (!slot.acquire()) { error = "Another settings save is in progress."; return false; } // Use the same exclusive owner as ordinary, pairing and marker saves.
  if (!settingsSaveJournalReady(error)) return false; // Preserve the common journal recovery gate before editing a saved policy.
  const bool enteringStorage = setting == 0 && StorageEntry::starts(controllerConfig.operatingMode, static_cast<OperatingMode>(value)); // Check before releasing the live state lock.
  const bool storageInverterAuto = StorageEntry::autoInverter(controllerConfig); // Capture the existing Storage-mode Auto policy while the control lock is held.
  int retainedInverterManualMode = 0; // Enabling Auto clears the previous manual request in the same saved generation.
  if (setting == 2 && !value) { // Disabling Auto retains the existing request before applying settings can invalidate its runtime evidence.
    retainedInverterManualMode = controllerConfig.inverterManualMode; // Leave an unknown request unchanged instead of inventing an On or Off state.
    if (inverterRemoteState.targetKnown) retainedInverterManualMode = inverterRemoteState.targetOn ? 1 : -1; // Prefer the established command target even when no AC feedback is configured.
    else if (inverterAcFeedbackFresh()) retainedInverterManualMode = inverterRemoteState.feedbackOn ? 1 : -1; // Use physical AC feedback only when the existing freshness check confirms it.
  } // Keep the selected manual request isolated until the settings transaction applies it.
  SettingsPreparedUpload *edit = SettingsPreparedUpload::create(); if (!edit) { error = "Not enough memory to save settings."; return false; } // Allocate the same transaction used for full-file edits.
  bool saved = false, applied = false; // Track whether the live change and its durable save actually completed.
  { WebResponseStateRelease release; SettingsPsramAllocator allocator; JsonDocument document(&allocator); // Release the control boundary while preparing the private document.
    if (!settingsJournal.copyCandidate(document)) error = "Saved settings could not be read."; // Leave the current configuration untouched if the file is unavailable.
    else { JsonObject controller = document["Settings"]["Controller"].as<JsonObject>(); // Edit only the selected control fields in the complete saved file.
      if (controller.isNull()) error = "Controller settings are unavailable."; // Refuse a missing settings group.
      else { // Build the same settings that the established control command would select.
        bool encoded=true; // Do not publish a partial controller document.
      if (policy) encoded=SettingsControllerCodec::write(document["Settings"]["Controller"].to<JsonObject>(),*policy); // Replace only controller fields after validating the candidate.
      else if (setting == 0) { controller["Operating mode"] = value == static_cast<int>(OperatingMode::STORAGE) ? "Storage" : "Active"; if (enteringStorage) { controller["Camper DC manual mode"] = 0; controller["Inverter manual mode"] = 0; controller["Inverter remote interface"]["Automatic SOC control"] = storageInverterAuto; } } // Preserve the existing Storage selection policy.
        else if (setting == 1) { controller["Generator automatic enabled"] = value != 0; controller["Generator manual mode"] = 0; } // Save generator Auto and its established manual-request reset in one complete generation.
        else if (setting == 3) { controller["Transfer hardware"]["Keep off on restart"] = value != 0; } // Change only dual transfer startup, leaving inverter policy and wiring intact.
        else { controller["Inverter remote interface"]["Automatic SOC control"] = value != 0; controller["Inverter manual mode"] = retainedInverterManualMode; } // Save inverter ownership and its retained request together so live state still matches the checked file.
        if (encoded && !document.overflowed() && edit->prepareDocument(document, error, true) && edit->stage(error) && edit->recheck(error)) { // Validate and stage the complete selected settings.
          if (xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) == pdTRUE) { applied = edit->applyLiveLocked(error); xSemaphoreGiveRecursive(stateMutex); } else error = "Control state is busy."; // Apply only under the shared control boundary.
          if (applied) saved = edit->publishApplied(error); // Confirm the card file before reporting a saved selection.
        }
      }
    }
    if (!saved && !applied) edit->cancel(); // Cancel only a stage that did not change live state.
  } // Reacquire the original web-task control boundary.
  if (!SettingsPreparedUpload::destroy(edit)) settingsInterruptedUpload = edit; // Retain any transaction whose staged settings need recovery.
  if (saved) { configurationSaveAttempted = true; registryLastWriteOk = true; configurationSaveFailure = ""; } // Clear an older save error only after this complete generation is confirmed and the web task owns state again.
  return slot.measured(saved); // Time only the fully applied and verified control save.
}
bool saveUnifiedControlSetting(uint8_t setting,int value,String &error) { // Keep existing one-action callers on the same transaction.
  return saveControlCandidate(setting,value,nullptr,error); // No unrelated policy changes for a simple command.
} // End control command save.
static void finishPrivateSettingsEdit(const String &body) { // Validate, apply and save one authenticated full-file edit on the dedicated web task.
  SettingsPrivatePayload *payload = SettingsPrivateHttp::finishUpload(body); if (!payload) return; // Require the complete authenticated transfer before touching settings.
  if (settingsInterruptedUpload || settingsNetworkTrialEdit) { SettingsPrivatePayload::destroy(payload); sendJson(409, "{\"error\":\"A settings change is already in progress or needs recovery.\"}"); return; } // Never replace an unresolved transaction or its recovery files.
  SettingsPreparedUpload *edit = SettingsPreparedUpload::create(); if (!edit) { SettingsPrivatePayload::destroy(payload); sendJson(503, "{\"error\":\"Not enough memory to prepare settings.\"}"); return; } // Keep the current configuration intact when the transaction cannot be allocated.
  String error; bool saved = false, applied = false, wiredPending = false, wifiPending = false, combinedPending = false; uint32_t generation = 0; bool generatorAccepted = true; // Keep durable-save, pending network and physical-command outcomes distinct.
  { WebResponseStateRelease release; // Let the control loop continue while the editor reads and writes private storage.
    const bool prepared = edit->prepare(*payload, error); SettingsPrivatePayload::destroy(payload); payload = nullptr; // Validate the complete file, then erase its transfer buffer.
    if (prepared && edit->onlyWiredChange()) { // Use the same wired trial for an otherwise unchanged full-file edit.
      if (stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) == pdTRUE) { if (edit->wiredTrialReadyLocked(error)) wiredPending = stageEthernetConfiguration(encodeEthernetProfile(edit->candidate()->ethernet), error); xSemaphoreGiveRecursive(stateMutex); } else error = "Control state is busy. Try again."; // Start the trial only after an exact live-state recheck.
    } else if (prepared && edit->onlyWifiChange()) { // Use the same wireless trial for an otherwise unchanged full-file edit.
      if (stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) == pdTRUE) { if (edit->wifiTrialReadyLocked(error)) wifiPending = WifiProfileJournal::save(edit->candidate()->wifi, true, error); xSemaphoreGiveRecursive(stateMutex); } else error = "Control state is busy. Try again."; // Start the trial only after an exact live-state recheck.
    } else if (prepared && edit->needsNetworkTrial()) { settingsNetworkTrialEdit = edit; settingsNetworkTrialStart = millis() + 1500UL; settingsNetworkStep = 0; settingsTrialWired = settingsTrialWifi = false; combinedPending = true; } // Keep the old file while all requested network changes are tested before one save.
    else if (prepared && edit->stage(error) && edit->recheck(error)) { // Stage only a stable, physically safe non-network edit.
      if (stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) == pdTRUE) { applied = edit->applyLiveLocked(error); xSemaphoreGiveRecursive(stateMutex); } else error = "Control state is busy. Try again."; // Exchange the complete candidate only under the control boundary.
      if (applied) { generation = edit->expectedGeneration(); generatorAccepted = edit->generatorRequestAccepted(); saved = edit->publishApplied(error); } // Confirm both storage copies and the applied generation before reporting success.
    }
    if (!saved && !applied && !combinedPending) edit->cancel(); // Cancel only an untouched stage; a pending network edit retains its owner.
  } // Reacquire the web task's original state boundary before responding.
  if (!combinedPending && !SettingsPreparedUpload::destroy(edit)) settingsInterruptedUpload = edit; // Retain any staged owner that could not be safely canceled or completed.
  if (wiredPending) { sendJson(202, "{\"saved\":false,\"pending\":true,\"network\":\"ethernet\"}"); return; } // Report the trial as pending until the shared card save finishes.
  if (wifiPending) { sendJson(202, "{\"saved\":false,\"pending\":true,\"network\":\"wifi\"}"); return; } // Report the wireless trial as pending until the shared card save finishes.
  if (combinedPending) { sendJson(202, "{\"saved\":false,\"pending\":true,\"network\":\"combined\"}"); return; } // Report the combined trials as pending until the complete file is saved.
  if (!saved) { sendJson(503, String("{\"saved\":false,\"recovery_required\":") + (settingsInterruptedUpload ? "true" : "false") + ",\"error\":\"" + jsonEscape(error.length() ? error : "Settings could not be saved.") + "\"}"); return; } // Report failure without pretending the current state is durable.
  sendJson(200, String("{\"saved\":true,\"generation\":") + generation + ",\"generator_request_accepted\":" + (generatorAccepted ? "true" : "false") + "}"); // Confirm only the verified generation and separately report generator request acceptance.
}
static String bankProfileSettingsJson() { // Return only the selected chemistry's fields, including explicitly disabled stages.
  const auto &p=controllerConfig.chargeProfile(); // Use the saved settings for response verification.
  return String(",\"bank_profile_kind\":\"")+controllerConfig.batteryChemistry+"\",\"bank_profile_max_v\":"+floatJson(p.ceilingV,4)+ // Identify the curve being edited.
    ",\"bank_profile_resume_v\":"+floatJson(p.resumeV,4)+",\"bank_profile_absorption_v\":"+floatJson(p.absorptionV,4)+ // Keep target and restart distinct.
    ",\"bank_profile_float_v\":"+floatJson(p.floatV,4)+",\"bank_profile_mv_c\":"+floatJson(p.coefficient,4)+ // Expose the whole-bank coefficient in mV per C.
    ",\"bank_profile_charged_v\":"+floatJson(p.chargedV,4)+",\"bank_profile_tail_a\":"+floatJson(p.tailA,4)+ // Read back the measured-completion criteria.
    ",\"bank_profile_seconds\":"+p.qualifyS+",\"bank_profile_days\":"+p.intervalDays; // The owner explicitly selects both durations.
} // End active battery profile response.
static String cabinSettingsJson() { // Keep readable temperatures and missing values in the public settings response.
  const auto &p=controllerConfig.furnace; // One SD-backed profile serves the header and detail editor.
  return String(",\"furnace_do\":")+p.outputChannel+",\"furnace_mode\":\""+p.mode+"\",\"furnace_target_c\":"+floatJson(p.targetC,1)+ // Unset temperatures stay null.
         ",\"furnace_freeze_c\":"+floatJson(p.freezeC,1)+",\"furnace_hysteresis_c\":"+floatJson(p.differentialC,1)+ // Keep the two heating thresholds independent.
         ",\"furnace_min_on_s\":"+(p.minimumOnS?String(p.minimumOnS):String("null"))+",\"furnace_min_off_s\":"+(p.minimumOffS?String(p.minimumOffS):String("null")); // Missing durations have no implied default.
} // End thermostat settings.
static String chargeProfileSettingsJson() { // Expose the same table used by every charger, without duplicating preset values in application code.
  const auto &p=controllerConfig.chargeCurrentLimit; // Read the applied controller configuration.
  SettingsPsramAllocator allocator; JsonDocument data(&allocator); // Keep variable-length tables off the control stack.
  data["line_meter_id"]=p.lineMeterId; // Multiple meters require an explicit input monitor.
  data["line_supply_a"]=p.line.supplyA; data["line_full_draw_a"]=p.line.fullDrawA; // Separate connection capacity from expected AC input.
  data["line_reserve_a"]=p.line.reserveA; data["line_restart_ms"]=p.line.restartMs; // Preserve fractional reserve and exact qualification time.
  data["charge_limit_profile"]=p.custom?"custom":p.lf230?"lf230":"fixed"; // Keep saved profile selection even when the current policy is disabled.
  data["charge_limit_band_max"]=p.savedCells.maxBands; // Keep the editor's capacity in step with the firmware.
  if (!SettingsControlCodec::writeCells(data["charge_limit_preset"].to<JsonObject>(),ChargeCurrentLimitSettings::CellProfile::eve())) return String(); // Supply the exact preset when copying to Custom.
  if (p.savedCells.count && !SettingsControlCodec::writeCells(data["charge_limit_cells"].to<JsonObject>(),p.savedCells)) return String(); // Include saved values even while using a preset.
  if (data.overflowed()) return String(); // Avoid partially rendered profiles on memory failure.
  String result; const size_t size=measureJson(data); // Reuse the existing settings envelope.
  if (!result.reserve(size) || serializeJson(data,result)!=size) return String(); // Require a complete response fragment.
  result.setCharAt(0,','); result.remove(result.length()-1); return result; // Append the new fields directly to the settings object.
} // End policy readback.

static bool applyChargeProfileFields(const String &body,ChargeCurrentLimitSettings &p,String &error) { // Validate the whole edit before saving or changing outputs.
  SettingsPsramAllocator allocator; JsonDocument data(&allocator); // Parse the structured table once.
  if (deserializeJson(data,body) || !data.is<JsonObject>()) { error="Check the charging settings."; return false; } // Invalid edits leave the old policy running.
  auto number=[&](const char *key,auto &value) { return !data.containsKey(key) || SettingsValueCodec::readScalar(data[key].as<JsonVariantConst>(),value); }; // Require actual numbers and lossless integer fields.
  if (data.containsKey("line_meter_id")) { // Only a currently installed AC meter may replace the selected boundary.
    const char *id=data["line_meter_id"].as<const char *>(); // An empty selection restores single-meter detection.
    const auto *meter=id && *id?findModularDevice(id):nullptr; // Check identity without using a device name.
    if (!id || strlen(id)>=sizeof(p.lineMeterId) || (*id && (!meter || !meter->enabled || meter->family!=ModularDeviceFamily::PZEM_AC))) { error="Select an enabled AC Power Monitor."; return false; } // Reject stale dashboard choices.
    strlcpy(p.lineMeterId,id,sizeof(p.lineMeterId)); p.lineConfigured=true; // Save the same source used for both AC decisions.
  } // End meter selection.
  if (data.containsKey("line_supply_a") || data.containsKey("line_full_draw_a") || data.containsKey("line_reserve_a") || data.containsKey("line_restart_ms")) { // A partial update preserves other device settings.
    if (!number("line_supply_a",p.line.supplyA) || !number("line_full_draw_a",p.line.fullDrawA) || !number("line_reserve_a",p.line.reserveA) || !number("line_restart_ms",p.line.restartMs) || !p.line.valid()) { // Check real supply choices and safe timing.
      error="Choose 15, 20, 30 or 50 A. Check full AC draw, reserve and restart delay."; return false; // Keep the last connection on malformed input.
    } // End line settings validation.
    p.lineConfigured=true; // Write the connection even when explicitly choosing the original 15 A.
  } // End connection update.
  if (data.containsKey("charge_limit_cells") && !SettingsControlCodec::readCells(data["charge_limit_cells"].as<JsonObjectConst>(),p.savedCells)) { // Keep the entire draft out of operation on any error.
    error="Enter increasing temperatures, two charge levels and three nonnegative C-rates per row."; return false; // Explain the required table shape.
  } // End Custom table update.
  if (data.containsKey("charge_limit_profile")) { // A single selector supersedes the earlier preset checkbox.
    const char *profile=data["charge_limit_profile"].as<const char *>(); // Avoid treating invalid profile names as fixed-current permission.
    if (!profile || (strcmp(profile,"custom") && strcmp(profile,"lf230") && strcmp(profile,"fixed"))) { error="Choose a cell profile."; return false; } // Only supported profiles are selectable.
    p.custom=!strcmp(profile,"custom"); p.lf230=!strcmp(profile,"lf230"); // Retain inactive Custom data.
    if (p.custom && !p.savedCells.valid()) { error="Complete the Custom cell profile first."; return false; } // No fallback to the built-in table.
  } else if (data.containsKey("charge_limit_lf230")) p.custom=false; // Read the existing preset control from older clients.
  return true; // Other current and temperature settings are validated as one candidate.
} // End charge settings parsing.

static String settingsJson() {
  String body;
  body.reserve(10500); // Include the saved and preset cell tables.
  body = String("{\"jbd_mac\":\"") + jsonEscape(controllerConfig.jbdMac) +
      "\",\"jbd_profile\":\"JBD SP04S060 L4S 300A; documented 0xFC heater control\"" +
      ",\"smartshunt_mac\":\"" + jsonEscape(controllerConfig.smartShuntMac) + "\"" +
      ",\"smartshunt_key_set\":" + (controllerConfig.smartShuntKeyHex[0] ? "true" : "false") +
      ",\"smartshunt2_mac\":\"" + jsonEscape(controllerConfig.inverterShuntMac) + "\"" +
      ",\"smartshunt2_enabled\":" + (controllerConfig.inverterShuntEnabled ? "true" : "false") +
      ",\"smartshunt2_key_set\":" + (controllerConfig.inverterShuntKeyHex[0] ? "true" : "false") +
      ",\"battery_chemistry\":\"" + jsonEscape(controllerConfig.batteryChemistry) + "\"" +
      ",\"battery_capacity_ah\":" + String(controllerConfig.batteryCapacityAh, 3) +
      ",\"battery_monitor_id\":\"" + jsonEscape(controllerConfig.batteryMonitorId) + "\"" + bankProfileSettingsJson() + cabinSettingsJson() + // Advertise the optional cabin profile to compatible dashboards.
      ",\"TriStar60_enabled\":" + (controllerConfig.TriStar60Enabled ? "true" : "false") +
      ",\"ProStar40_enabled\":" + (controllerConfig.ProStar40Enabled ? "true" : "false") +
      ",\"SmartSolar30_bluetooth_address\":\"" + jsonEscape(controllerConfig.SmartSolar30Mac[0]) + "\"" +
      ",\"SmartSolar30_bluetooth_key_set\":" + (controllerConfig.SmartSolar30KeyHex[0][0] ? "true" : "false") +
      ",\"SmartSolar30_pairing_pin_set\":" + (controllerConfig.SmartSolar30PairingPin[0] ? "true" : "false") +
      ",\"TriStar60_ip\":\"" + String(controllerConfig.TriStar60Ip) + "\"" +
      ",\"TriStar60_port\":" + controllerConfig.TriStar60Port +
      ",\"ProStar40_usb_identity\":\"" + String(controllerConfig.ProStar40UsbIdentity) + "\"" +
      ",\"ProStar40_usb_baud\":" + controllerConfig.ProStar40UsbBaud +
      ",\"mode\":\"" + operatingModeText(controllerConfig.operatingMode) + "\"" +
      ",\"active_soc_target_pct\":100.0" +
      ",\"soc_low_pct\":" + String(controllerConfig.storageSocLowPct, 1) +
      ",\"soc_high_pct\":" + String(controllerConfig.storageSocHighPct, 1) +
      ",\"soc_ceiling_pct\":" + String(controllerConfig.storageSocCeilingPct, 1) +
      ",\"critical_load_shed_soc_pct\":" + String(controllerConfig.criticalLoadShedSocPct, 1) +
      ",\"critical_load_restore_soc_pct\":" + String(controllerConfig.criticalLoadRestoreSocPct, 1) +
      ",\"inverter_do\":" + controllerConfig.inverterOutputChannel +
      ",\"transfer_design\":\"" + String(controllerConfig.transfer.name()) + "\"" + // Identify the active hardware without inferring it from channels.
      ",\"inverter_contactor_do\":" + controllerConfig.transfer.inverter + // Bind the first requested output to the configured inverter.
      ",\"line_power_contactor_do\":" + controllerConfig.transfer.linePower + // Keep the Line Power output separate from AC charging.
      ",\"shore_contactor_do\":" + controllerConfig.transfer.linePower + // Supply the same state to dashboards installed before v4.0.5.
      ",\"ats_transfer_assist_do\":" + controllerConfig.atsTransferAssistOutputChannel +
      ",\"ac_charger_do\":" + controllerConfig.acChargerOutputChannel +
      ",\"camper_dc_do\":" + controllerConfig.camperDcMasterOutputChannel +
      ",\"fan_do\":" + controllerConfig.fanOutputChannel +
      ",\"renogy_do\":" + controllerConfig.renogyOutputChannel +
      ",\"generator_do\":" + controllerConfig.generatorOutputChannel +
      ",\"spare_do\":" + controllerConfig.spareOutputChannel +
      ",\"source_a_di\":" + controllerConfig.aAcPresentInputChannel +
      ",\"source_b_di\":" + controllerConfig.bAcPresentInputChannel +
      ",\"ats_position_a_di\":" + controllerConfig.atsPositionAInputChannel +
      ",\"ats_position_b_di\":" + controllerConfig.atsPositionBInputChannel +
      ",\"vehicle_power_di\":" + controllerConfig.vehiclePowerAvailableInputChannel +
      ",\"ats_output_feedback\":" + (controllerConfig.atsUseOutputVoltageFeedback ? "true" : "false") +
      ",\"ats_a_priority\":" + (controllerConfig.atsAutomaticAPriority ? "true" : "false") +
      ",\"camper_ac_di\":" + controllerConfig.camperAcPresentInputChannel +
      ",\"camper_ac_active_low\":" + (controllerConfig.camperAcPresentInputActiveLow ? "true" : "false") +
      ",\"generator_feedback_di\":" + controllerConfig.generatorRunningInputChannel +
      ",\"spare_di1\":" + controllerConfig.spareInput1Channel +
      ",\"spare_di2\":" + controllerConfig.spareInput2Channel +
      ",\"source_a_active_low\":" + (controllerConfig.aAcPresentInputActiveLow ? "true" : "false") +
      ",\"source_b_active_low\":" + (controllerConfig.bAcPresentInputActiveLow ? "true" : "false") +
      ",\"ats_position_a_active_low\":" + (controllerConfig.atsPositionAInputActiveLow ? "true" : "false") +
      ",\"ats_position_b_active_low\":" + (controllerConfig.atsPositionBInputActiveLow ? "true" : "false") +
      ",\"vehicle_power_active_low\":" + (controllerConfig.vehiclePowerAvailableInputActiveLow ? "true" : "false") +
      ",\"generator_feedback_active_low\":" + (controllerConfig.generatorRunningInputActiveLow ? "true" : "false") +
      ",\"ats_transfer_assist_active_high\":" + (controllerConfig.atsTransferAssistOutputActiveHigh ? "true" : "false") +
      ",\"ac_charger_active_high\":" + (controllerConfig.acChargerOutputActiveHigh ? "true" : "false") +
      ",\"camper_dc_active_high\":" + (controllerConfig.camperDcMasterOutputActiveHigh ? "true" : "false") +
      ",\"fan_active_high\":" + (controllerConfig.fanOutputActiveHigh ? "true" : "false") +
      ",\"generator_active_high\":" + (controllerConfig.generatorCommandActiveHigh ? "true" : "false") +
      ",\"ats_natural_grace_ms\":" + controllerConfig.atsNaturalTransferGraceMs +
      ",\"ats_transfer_timeout_ms\":" + controllerConfig.atsTransferTimeoutMs +
      ",\"inverter_cutoff_soc_pct\":" + (isfinite(controllerConfig.inverterSoc.cutoffPct) ? String(controllerConfig.inverterSoc.cutoffPct, 2) : String("null")) +
      ",\"inverter_restart_soc_pct\":" + (isfinite(controllerConfig.inverterSoc.restartPct) ? String(controllerConfig.inverterSoc.restartPct, 2) : String("null")) +
      ",\"inverter_reserve_soc_pct\":" + (isfinite(controllerConfig.inverterSoc.reservePct) ? String(controllerConfig.inverterSoc.reservePct, 2) : String("null")) +
      ",\"inverter_remote_mode\":\"" + (controllerConfig.inverterRemote.mode == InverterRemoteMode::MAINTAINED ? "maintained" : controllerConfig.inverterRemote.mode == InverterRemoteMode::PULSE_TOGGLE ? "pulse_toggle" : "unconfigured") + "\"" +
      ",\"inverter_remote_auto_soc\":" + (controllerConfig.inverterRemote.automaticSocEnabled ? "true" : "false") +
      ",\"inverter_remote_pulse_ms\":" + controllerConfig.inverterRemote.pulseDurationMs +
      ",\"inverter_remote_feedback_timeout_ms\":" + controllerConfig.inverterRemote.feedbackTimeoutMs +
      ",\"generator_installed\":" + (controllerConfig.generatorInstalled ? "true" : "false") +
      ",\"generator_auto\":" + (controllerConfig.generatorAutomaticEnabled ? "true" : "false") +
      ",\"generator_feedback_enabled\":" + (controllerConfig.generatorFeedbackEnabled ? "true" : "false") +
      ",\"generator_interface\":" + static_cast<uint8_t>(controllerConfig.generatorInterface) +
      ",\"generator_soc_configured\":" + (controllerConfig.generatorSocConfigured ? "true" : "false") +
      ",\"generator_start_soc_pct\":" + (isfinite(controllerConfig.generatorStartSocPct) ? String(controllerConfig.generatorStartSocPct, 2) : String("null")) +
      ",\"generator_recovery_soc_pct\":" + (isfinite(controllerConfig.generatorRecoverySocPct) ? String(controllerConfig.generatorRecoverySocPct, 2) : String("null")) +
      ",\"generator_start_ms\":" + controllerConfig.generatorStartTimeoutMs +
      ",\"generator_stop_ms\":" + controllerConfig.generatorStopTimeoutMs +
      ",\"generator_warmup_ms\":" + controllerConfig.generatorWarmupMs +
      ",\"generator_cooldown_ms\":" + controllerConfig.generatorCooldownMs +
      ",\"generator_min_run_ms\":" + controllerConfig.generatorMinimumRuntimeMs +
      ",\"generator_min_off_ms\":" + controllerConfig.generatorMinimumOffMs +
      ",\"generator_lockout_ms\":" + controllerConfig.generatorRestartLockoutMs +
      ",\"fan_on_c\":" + String(controllerConfig.fanOnC, 1) +
      ",\"fan_off_c\":" + String(controllerConfig.fanOffC, 1) +
      ",\"logging_interval_s\":" + controllerConfig.loggingIntervalSeconds +
      ",\"logging_reserve_mib\":" + controllerConfig.loggingReserveMiB +
      ",\"heater_control\":" + (controllerConfig.batteryHeaterControlEnabled ? "true" : "false") +
      ",\"heater_mode\":\"" + (controllerConfig.batteryHeaterMode == BatteryHeaterMode::ON ? "on" : controllerConfig.batteryHeaterMode == BatteryHeaterMode::OFF ? "off" : "automatic") + "\"" +
      ",\"heater_start_c\":" + String(controllerConfig.batteryHeaterStartC, 1) +
      ",\"heater_stop_c\":" + String(controllerConfig.batteryHeaterStopC, 1) +
      ",\"heater_target_c\":" + String(controllerConfig.batteryHeaterTargetC, 1) + // Show the effective coldest-probe completion target beside the independent limit.
      ",\"heater_max_c\":" + String(controllerConfig.batteryHeaterMaximumC, 1) +
      ",\"heater_w\":" + String(controllerConfig.batteryHeaterEstimatedW, 1) +
      ",\"charge_voltage_enabled\":" + (controllerConfig.chargeVoltage.enabled ? "true" : "false") +
      ",\"charge_pause_v\":" + String(controllerConfig.chargeVoltage.pauseCv * 0.01f, 2) +
      ",\"battery_charge_max_v\":" + String(controllerConfig.chargeVoltage.batteryMaxCv * 0.01f, 2) +
      ",\"charge_resume_v\":" + String(controllerConfig.chargeVoltage.resumeCv * 0.01f, 2) +
      chargeProfileSettingsJson() + // Publish the same input budget to all device pages.
      ",\"charge_limit_configured\":" + (controllerConfig.chargeCurrentLimit.configured ? "true" : "false") +
      ",\"charge_limit_lf230\":" + (controllerConfig.chargeCurrentLimit.lf230 ? "true" : "false") + // Advertise support without selecting a profile for existing banks.
      ",\"charge_limit_preheat\":" + (controllerConfig.chargeCurrentLimit.preheat?"true":"false") + // Additional heating must be explicitly selected.
      ",\"charge_limit_heat_c\":" + String(controllerConfig.chargeCurrentLimit.preheatTargetC,1) + // Give the owner the actual assisted target.
      ",\"charge_limit_stage_ms\":" + controllerConfig.chargeCurrentLimit.stageMs + // Report the configured separation between charger grants.
      ",\"charge_limit_ac_a\":" + String(controllerConfig.chargeCurrentLimit.lineChargerA,3) + // Read the per-charger Line Power reservation.
      ",\"charge_limit_dc_a\":" + String(controllerConfig.chargeCurrentLimit.vehicleChargerA,3) + // Read the per-charger vehicle reservation.
      ",\"charge_limit_override_manual\":" + (controllerConfig.chargeCurrentLimit.overrideManual ? "true" : "false") +
      ",\"charge_limit_a\":" + String(controllerConfig.chargeCurrentLimit.ceilingA, 3) +
      ",\"charge_limit_recovery_a\":" + String(controllerConfig.chargeCurrentLimit.recoveryA, 3) +
      ",\"charge_limit_min_off_ms\":" + controllerConfig.chargeCurrentLimit.minimumOffMs +
      ",\"balance_start_mv\":" + controllerConfig.balanceStartMv +
      ",\"balance_clear_mv\":" + controllerConfig.balanceClearMv +
      ",\"balance_delay_s\":" + controllerConfig.balanceDelaySeconds +
      ",\"wifi_ssid\":\"" + jsonEscape(controllerConfig.wifiSsid) + "\"" +
      ",\"wifi_password_set\":" + (controllerConfig.wifiPassword[0] ? "true" : "false") +
      ",\"wifi_profile_state\":\"" + wifiDiagnostics.profileChange + "\"" +
      ",\"ethernet_settings\":" + ethernetSettingsJson() +
      ",\"hotspot_settings\":{\"enabled\":" + (wifiHotspotEnabled() ? "true" : "false") +
      ",\"ssid\":\"" + jsonEscape(wifiHotspotName()) + "\",\"channel\":" + wifiHotspotChannel() +
      ",\"password_set\":" + (wifiHotspotPasswordSet() ? "true" : "false") + "}" +
      ",\"ro1_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[0]) + "\"" +
      ",\"ro2_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[1]) + "\"" +
      ",\"ro3_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[2]) + "\"" +
      ",\"ro4_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[3]) + "\"" +
      ",\"ro5_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[4]) + "\"" +
      ",\"ro6_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[5]) + "\"" +
      ",\"ro7_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[6]) + "\"" +
      ",\"ro8_name\":\"" + jsonEscape(controllerConfig.relayOutputNames[7]) + "\"" +
      ",\"puh_monitor\":true,\"modular_devices\":" + modularDevicesJson() + "}"; // Allow the matching dashboard to offer the PUH profile.
  return body;
}

static void sendCsvExport() { // Stream every retained one-minute segment without loading the archive into heap.
  if (!flashLoggingOnline) { webServer.send(503, "text/plain", "historical logging unavailable"); return; }
  std::vector<String> paths = solsticeLogStorage.isMicroSd() ? archivedLogPaths("trends") : std::vector<String>{"/trends.1.csv"};
  paths.push_back("/trends.csv");
  bool any = false; for (const String &path : paths) if (LittleFS.exists(path.c_str())) { any = true; break; }
  if (!any) { webServer.send(404, "text/plain", "no history recorded"); return; }
  webServer.sendHeader("Content-Disposition", String("attachment; filename=solstice-") + SOLSTICE_VERSION + "-trends.csv");
  webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
  webServer.send(200, "text/csv; charset=utf-8", "");
  bool headerSent = false;
  for (const String &path : paths) {
    File file = LittleFS.open(path.c_str(), FILE_READ); if (!file) continue;
    if (headerSent) file.readStringUntil('\n');
    char buffer[1024];
    while (file.available()) { const size_t count = file.readBytes(buffer, sizeof(buffer)); if (!count) break; webServer.sendContent(buffer, count); }
    file.close(); headerSent = true;
  }
  webServer.sendContent("");
}

String readOnlySelfTestJson() {
  // Inspection only: no output command, charger write, network reconnect or storage deletion.
  const bool assignments = validIoAssignmentChannels(controllerConfig);
  const bool clockReady = clockSynchronized;
  bool unique = true;
  for (size_t i = 0; i < modularDevices.size(); ++i)
    for (size_t j = i + 1; j < modularDevices.size(); ++j)
      if (!strcmp(modularDevices[i].id, modularDevices[j].id)) unique = false;
  return String("{\"kind\":\"read_only_inspection\",\"sampled_ms\":") + millis() +
      ",\"io_assignments_valid\":" + (assignments ? "true" : "false") +
      ",\"device_ids_unique\":" + (unique ? "true" : "false") +
      ",\"clock_synchronized\":" + (clockReady ? "true" : "false") +
      ",\"logging_available\":" + (flashLoggingOnline ? "true" : "false") +
      ",\"output_expander_available\":" + (boardOutputExpanderOnline() ? "true" : "false") +
      ",\"battery_basic_fresh\":" + (batteryState.jbdFresh() ? "true" : "false") +
      ",\"battery_cells_fresh\":" + (batteryState.cellsFresh() ? "true" : "false") +
      ",\"camper_load_meter_fresh\":" + (dcLoadMeterState.fresh() ? "true" : "false") +
      ",\"physical_actuation_verified\":null,\"client_mdns_verified\":null}";
}

static bool protectBrowserWrites(WebServer &server, Middleware::Callback next) {
  const HTTPMethod method = server.method();
  if (method == HTTP_GET || method == HTTP_HEAD || method == HTTP_OPTIONS) return next();
  if (settingsNetworkTrialEdit && (server.uri() == "/api/v1/settings" || server.uri().startsWith("/api/v1/devices") || server.uri().startsWith("/api/v1/network/"))) { sendJson(409, "{\"error\":\"Wait for the current settings change.\"}"); return true; } // Keep another settings request from replacing a full-file edit between its network trials.
  const bool holdRecovery = server.uri() == "/api/v1/settings" && server.arg("private") == "recover"; // Keep the existing authenticated recovery operation available during the hold.
  const bool holdInitialMigration = server.uri() == "/api/v1/settings" && (server.arg("private") == "initial-migrate" || server.arg("private") == "mig-status"); // Admit only signed migration and its status in addition to recovery.
  if (settingsStartupRecoveryHold && !server.uri().startsWith("/api/v1/firmware/") && !holdRecovery && !holdInitialMigration && !(method == HTTP_POST && server.uri() == "/api/v1/diagnostics/storage/maintenance")) { sendJson(503, "{\"error\":\"Settings need recovery before controls can be used.\"}"); return true; } // Keep every control and ordinary settings write held until a restart proves the published generation.

  const String origin = server.header("Origin");
  const String site = server.header("Sec-Fetch-Site");
  if ((origin.length() && origin != String("http://") + server.hostHeader()) ||
      site == "cross-site" || site == "same-site") {
    sendJson(403, "{\"error\":\"Use this controller's local address\"}");
    return true;
  }
  return next();
}

static bool protectWebRequestState(WebServer &server, Middleware::Callback next) { // Acquire shared state only after WebServer has finished receiving and parsing the request.
  if (!stateMutex && !webServerTaskHandle) return next(); // The single cooperative fallback has no concurrent HTTP state owner.
  const bool worker = webServerTaskHandle && xTaskGetCurrentTaskHandle() == webServerTaskHandle; // Preserve the control task priority on the cooperative fallback.
  const String uri=server.uri();
  const bool settingsWrite=(server.method()==HTTP_POST||server.method()==HTTP_PUT||server.method()==HTTP_PATCH||server.method()==HTTP_DELETE) &&
      (uri=="/api/v1/commands"||uri=="/api/v1/settings"||uri.startsWith("/api/v1/devices")||uri.startsWith("/api/v1/network/"));
  WebSettingsPriorityScope settingsPriority(settingsWrite); // Claim priority before waiting for control state.
  if (worker) vTaskPrioritySet(nullptr, tskIDLE_PRIORITY + 1); // Let a parsed request compete fairly with History once the socket read is complete.
  const uint32_t start = millis(); // Measure the actual wait seen by a ready client.
  const bool acquired = stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) == pdTRUE; // Queue for ordinary long control passes before returning an error.
  webStateWaitMs = millis() - start; // Retain the most recent completed wait in milliseconds.
  if (webStateWaitMs > webLongestStateWaitMs) webLongestStateWaitMs = webStateWaitMs; // Record the longest wait independently of the result.
  if (!acquired) { // Leave equipment untouched when the bounded wait actually expires.
    ++webStateTimeouts; // Count failed parsed requests separately from control and History timing.
    if (worker) vTaskPrioritySet(nullptr, WEB_SERVER_TASK_PRIORITY); // Restore the watchdog-friendly parser priority on every failure.
    sendJson(503, "{\"error\":\"Controller state is busy.\"}"); // Preserve the existing explicit failure response.
    return true; // Stop dispatch after the bounded failure.
  }
  webHoldStartUs = micros(); // Track each uninterrupted interval rather than total request latency.
  webHoldRoute = uri == "/api/v1/settings" ? "settings" : uri == "/api/v1/commands" ? "commands" : uri == "/api/v1/snapshot" ? "snapshot" : uri == "/api/v1/health" ? "health" : uri.startsWith("/api/v1/history") ? "history" : uri == "/" ? "dashboard" : "other"; // Exclude request parameters and user data.
  const bool handled = next(); // Dispatch the complete request at the established HTTP service priority.
  recordWebHold(); webHoldRoute = nullptr; // Complete the final segment before surrendering controller state.
  xSemaphoreGiveRecursive(stateMutex); // Release shared state before lowering the task priority.
  if (worker) vTaskPrioritySet(nullptr, WEB_SERVER_TASK_PRIORITY); // Slow or fragmented headers share core zero with its idle task.
  return handled; // Preserve the WebServer handler result and normal response finalization.
}

// Maintenance and network changes also exclude overlapping updates.
static bool localConfigurationWriteAllowed() {
  if (browserFirmwareActive || otaDiagnostics.updateActive || Update.isRunning() || wifiConfigurationChangePending() || ethernetConfigurationChangePending() || hotspotConfigurationChangePending() || settingsNetworkSavePending()) { // Wait for an already trialed network profile to finish its card save.
    sendJson(409, "{\"error\":\"Wait for the current firmware or network update\"}"); return false;
  }
  return true;
}

static bool showDiagnosticReport(const char *report) { // Send people following existing diagnostic URLs to the readable report.
  webServer.sendHeader("Vary", "Accept"); // Browser navigation and programmatic reads can request different representations.
  if (webServer.arg("format") == "json" || !webServer.header("Accept").startsWith("text/html")) return false; // Preserve the API and the explicit raw-data link.
  webServer.sendHeader("Cache-Control", "no-store"); // Re-evaluate the requested representation on each visit.
  webServer.sendHeader("Location", String("/health?report=") + report); // Use only a report name supplied by a registered handler.
  webServer.send(302, "text/plain", "Opening report"); // Complete the redirect without building a large diagnostic payload.
  return true; // The original API handler has no further work for this request.
}

// This snippet is called only after the owner request has passed SettingsPrivateHttp authorization.
// The caller owns the web worker and holds the state mutex when entering this function.
static constexpr size_t DASHBOARD_UPLOAD_JSON_LIMIT = 4096U; // Bound one signed upload request before parsing.
static constexpr size_t DASHBOARD_UPLOAD_CHUNK_LIMIT = 4096U; // Bound decoded bytes retained in external RAM.

static int dashboardHexDigit(char value) { // Decode one hexadecimal character without accepting punctuation.
  if (value >= '0' && value <= '9') return value - '0'; // Convert decimal digits directly.
  if (value >= 'a' && value <= 'f') return value - 'a' + 10; // Convert lowercase hexadecimal digits.
  if (value >= 'A' && value <= 'F') return value - 'A' + 10; // Convert uppercase hexadecimal digits.
  return -1; // Reject every non-hexadecimal character.
}

static bool dashboardDecodeHash(const String &text, uint8_t output[32]) { // Decode the exact compressed-file SHA-256 supplied by the owner.
  if (text.length() != 64U) return false; // Require all 32 digest bytes.
  for (size_t index = 0; index < 32U; ++index) { // Decode each digest byte in order.
    const int high = dashboardHexDigit(text[index * 2U]), low = dashboardHexDigit(text[index * 2U + 1U]); // Read both nibbles.
    if (high < 0 || low < 0) return false; // Reject malformed digest text before touching the card.
    output[index] = static_cast<uint8_t>((high << 4) | low); // Store the decoded byte.
  }
  return true; // Return only a complete valid digest.
}

static bool dashboardExactFields(const cJSON *object) { // Reject duplicate and unknown upload properties before using any value.
  if (!cJSON_IsObject(object)) return false; // Require one JSON object.
  unsigned seen = 0U; // Track each required property exactly once.
  const char *const names[] = {"total", "offset", "sha256", "data"}; // Define the complete upload schema.
  for (const cJSON *field = object->child; field; field = field->next) { // Inspect every parsed property.
    size_t index = 0; while (index < 4U && field->string && strcmp(field->string, names[index])) ++index; // Find the property in the fixed schema.
    if (index == 4U || !field->string || (seen & (1U << index))) return false; // Reject unknown names and duplicate keys.
    seen |= 1U << index; // Mark the property as present.
  }
  return seen == 0x0FU; // Require all four fields and no extras.
}

static bool dashboardDigestMatches(const String &expected, const String &actual) { // Compare digest text without changing its representation.
  return expected.length() == 64U && actual.length() == 64U && expected.equalsIgnoreCase(actual); // Require a full case-insensitive hexadecimal match.
}

static bool dashboardExistingBytesMatch(const char *path, uint64_t offset, const uint8_t *bytes, size_t length) { // Recognize an idempotent replay of a previously written chunk.
  File file = SD_MMC.open(path, FILE_READ); // Reopen only the fixed staging path.
  if (!file || !bytes || !length || offset > file.size() || length > file.size() - offset) { if (file) file.close(); return false; } // Reject a missing or incomplete prior range.
  if (!file.seek(offset)) { file.close(); return false; } // Seek to the addressed chunk without scanning earlier bytes.
  uint8_t *compare = static_cast<uint8_t *>(heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Keep comparison storage out of the task stack.
  if (!compare) { file.close(); return false; } // Refuse the replay when bounded external memory is unavailable.
  const size_t read = file.read(compare, length); file.close(); // Close the card file before comparing or returning.
  unsigned difference = read == length ? 0U : 1U; // Treat a short read as a mismatch.
  for (size_t index = 0; index < read && index < length; ++index) difference |= compare[index] ^ bytes[index]; // Compare every supplied byte.
  mbedtls_platform_zeroize(compare, length); heap_caps_free(compare); // Clear the temporary dashboard bytes.
  return difference == 0U; // Accept only an exact addressed replay.
}

static String dashboardWriteError(const char *message) { // Format bounded write errors without exposing paths or card internals.
  return String("{\"error\":\"") + jsonEscape(message ? message : "Dashboard upload failed.") + "\"}"; // Return one stable JSON error object.
}

static String uploadHash; // Track only the intended compressed asset.
static uint32_t uploadTotal=0,lastChunk=0,dashboardPeer=0; // Bind the stage to its writer until completion or timeout.
static bool dashboardBrowser=false; // Keep direct publishing separate from signed browser installs.
static void releaseDashboardStage(){ // Drop ownership without touching the active or recovery file.
  uploadTotal=0;uploadHash="";dashboardPeer=0;dashboardBrowser=false; // A future upload must start at byte zero.
} // End transaction state.
static void serviceDashboardStage(){ // Execute only on the HTTP owner.
  if(!uploadTotal||millis()-lastChunk<120000U)return; // Allow normal VPN interruptions.
  HistoryStorageGuard storageGuard(0); // Skip a busy card without delaying requests.
  if(!storageGuard.acquired()||!sdCardOnline||cardMaintenanceBlocksWrites())return; // Leave removal to the next available pass.
  if(!SD_MMC.exists(DASHBOARD_STAGE)||SD_MMC.remove(DASHBOARD_STAGE))releaseDashboardStage(); // Delete only abandoned temporary bytes.
  else lastChunk=millis(); // Avoid a tight retry loop on a failing card.
} // End idle cleanup.
static void writeCardDashboard(const String &body) { // Append one authenticated dashboard chunk and publish only a fully verified file.
  uint16_t status = 400; String response = dashboardWriteError("Invalid dashboard upload."); // Keep the HTTP response outside the storage guards.
  uint8_t requestedHash[32]{}; uint8_t *chunk = nullptr; cJSON *object = nullptr; // Keep parsed identity and bytes bounded.
  do { // Use one bounded cleanup path for every parse and card result.
    if (body.length() == 0U || body.length() > DASHBOARD_UPLOAD_JSON_LIMIT) { response = dashboardWriteError("Dashboard upload request is outside the bounded limit."); break; } // Reject oversized JSON before parsing.
    object = cJSON_ParseWithLengthOpts(body.c_str(), body.length() + 1U, nullptr, 1); // Parse only the received request bytes.
    const cJSON *totalValue = object ? cJSON_GetObjectItemCaseSensitive(object, "total") : nullptr; // Read the complete target size.
    const cJSON *offsetValue = object ? cJSON_GetObjectItemCaseSensitive(object, "offset") : nullptr; // Read the addressed offset.
    const cJSON *hashValue = object ? cJSON_GetObjectItemCaseSensitive(object, "sha256") : nullptr; // Read the expected compressed digest.
    const cJSON *dataValue = object ? cJSON_GetObjectItemCaseSensitive(object, "data") : nullptr; // Read the bounded base64 chunk.
    const bool shape = dashboardExactFields(object) && cJSON_IsNumber(totalValue) && cJSON_IsNumber(offsetValue) && cJSON_IsString(hashValue) && cJSON_IsString(dataValue); // Require all four fields with the expected types.
    if (!shape || !isfinite(totalValue->valuedouble) || totalValue->valuedouble < 1.0 || totalValue->valuedouble > 262144.0 || floor(totalValue->valuedouble) != totalValue->valuedouble || !isfinite(offsetValue->valuedouble) || offsetValue->valuedouble < 0.0 || offsetValue->valuedouble > 262144.0 || floor(offsetValue->valuedouble) != offsetValue->valuedouble || !dashboardDecodeHash(String(hashValue->valuestring), requestedHash)) { response = dashboardWriteError("Dashboard upload fields are invalid."); break; } // Reject invalid bounds or digest text before allocating chunk storage.
    const uint32_t total = static_cast<uint32_t>(totalValue->valuedouble), offset = static_cast<uint32_t>(offsetValue->valuedouble); // Normalize validated numeric fields once.
    if (offset > total || strlen(dataValue->valuestring) > 8192U) { response = dashboardWriteError("Dashboard upload offset or chunk is invalid."); break; } // Bound base64 expansion and prevent arithmetic wrap.
    chunk = static_cast<uint8_t *>(heap_caps_malloc(DASHBOARD_UPLOAD_CHUNK_LIMIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Allocate one bounded decoded chunk.
    if (!chunk) { status = 503; response = dashboardWriteError("Dashboard upload buffer is unavailable."); break; } // Leave the staged file untouched on allocation failure.
    size_t decoded = 0; const int decodedStatus = mbedtls_base64_decode(chunk, DASHBOARD_UPLOAD_CHUNK_LIMIT, &decoded, reinterpret_cast<const uint8_t *>(dataValue->valuestring), strlen(dataValue->valuestring)); // Decode without retaining a second body-sized copy.
    if (decodedStatus != 0 || decoded == 0U || decoded > DASHBOARD_UPLOAD_CHUNK_LIMIT || decoded > total - offset) { response = dashboardWriteError("Dashboard upload data is invalid."); break; } // Reject malformed, empty, or oversized chunks.
    const String expectedHash(hashValue->valuestring); // Retain only the bounded digest text needed after parsing.
    const bool browser=webServer.arg("private")=="dashboard-package"; // This request has already passed the selected signature check.
    const uint32_t peer=uint32_t(webServer.client().remoteIP()); // Restrict staging and cancellation to the original client.
    const bool cancel=browser&&webServer.arg("cancel")=="1"; // Only a signed browser chunk can release its own transfer.
    if(activeDashboard.packed&&activeDashboard.size==total&&activeDashboard.hash==expectedHash){ // A lost final acknowledgment can be replayed without republishing.
      if(memcmp(activeDashboard.packed.get()+offset,chunk,decoded)!=0){status=409;response=dashboardWriteError("Dashboard data does not match.");break;} // Never acknowledge different bytes as a retry.
      status=200;response=String("{\"received\":")+(offset+decoded)+",\"sha256\":\""+expectedHash+"\"}";break; // A duplicate publish still needs no controller restart.
    }
    WebResponseStateRelease stateRelease; HistoryStorageGuard storageGuard(500); // Keep storage ownership separate from control and socket I/O.
    if(!storageGuard.acquired()||!sdCardOnline||cardMaintenanceBlocksWrites()){status=503;response=dashboardWriteError("Dashboard card storage is unavailable.");break;} // Respect card maintenance.
    if(uploadTotal&&millis()-lastChunk>=120000U)releaseDashboardStage(); // Allow immediate reuse after expiration even on a previously busy card.
    if(uploadTotal&&(dashboardPeer!=peer||dashboardBrowser!=browser||uploadTotal!=total||uploadHash!=expectedHash)){status=409;response=dashboardWriteError("Another dashboard upload is in progress.");break;} // Serialize independent publishers.
    if(cancel){ // A repeated cancel with no remaining stage is harmless.
      if(uploadTotal&&SD_MMC.exists(DASHBOARD_STAGE)&&!SD_MMC.remove(DASHBOARD_STAGE)){status=503;response=dashboardWriteError("Could not clear the unfinished upload.");break;} // Preserve the current page.
      releaseDashboardStage();status=200;response="{\"cancelled\":true}";break; // Let the next install start immediately.
    } // Finish cancellation before the append path.
    if(!uploadTotal){if(offset){status=409;response=dashboardWriteError("Restart this upload at the first chunk.");break;} if(SD_MMC.exists(DASHBOARD_STAGE)&&!SD_MMC.remove(DASHBOARD_STAGE)){status=503;break;} dashboardPeer=peer;dashboardBrowser=browser;uploadTotal=total;uploadHash=expectedHash;} // Restart an abandoned stage safely after reboot.
    lastChunk=millis(); // Extend the active transaction only on its own requests.
    File stage = SD_MMC.open(DASHBOARD_STAGE, FILE_READ); // Inspect any retained stage before deciding whether to append.
    const uint64_t existing = stage ? stage.size() : 0U; if (stage) stage.close(); // Capture the verified current offset without keeping a file open.
    if(!existing&&offset){releaseDashboardStage();status=409;response=dashboardWriteError("Start the upload again.");break;} // A lost stage cannot resume from the middle.
    if (existing > total || offset > existing) { status = 409; response = String("{\"error\":\"Dashboard upload offset is not the next staged offset.\",\"received\":") + static_cast<unsigned long long>(existing) + "}"; break; } // Reject gaps and a stage from a larger upload.
    if (offset < existing) { // Handle a retry of bytes already acknowledged by the card.
      if (decoded > existing - offset || !dashboardExistingBytesMatch(DASHBOARD_STAGE, offset, chunk, decoded)) { status = 409; response = dashboardWriteError("Dashboard upload replay differs from the staged bytes."); break; } // Require exact addressed bytes for an idempotent retry.
    } else { // Append only at the verified end of the fixed staging file.
      File append = SD_MMC.open(DASHBOARD_STAGE, existing ? FILE_APPEND : FILE_WRITE); // Create the stage once or append to its exact current end.
      if (!append) { status = 503; response = dashboardWriteError("Dashboard upload stage could not be opened."); break; } // Preserve an existing valid stage on open failure.
      const size_t written = append.write(chunk, decoded); append.flush(); append.close(); // Flush and close before exposing the new offset.
      if (written != decoded || !dashboardExistingBytesMatch(DASHBOARD_STAGE, offset, chunk, decoded)) { releaseDashboardStage(); status = 503; response = dashboardWriteError("Dashboard upload stage write did not verify."); break; } // Require exact readback before acknowledging bytes.
    }
    const uint64_t received = offset + decoded; // Acknowledge only the exact bytes checked, even when replaying an earlier chunk.
    if (received < total) { status = 200; response = String("{\"received\":") + static_cast<unsigned long long>(received) + "}"; break; } // Return an intermediate acknowledgement without publishing.
    CardDashboard candidate; // Verify gzip structure, HTML boundaries, size and SHA-256 from the staged file.
    if (received != total || !candidate.read(DASHBOARD_STAGE) || candidate.size != total || !dashboardDigestMatches(expectedHash, candidate.hash)) { SD_MMC.remove(DASHBOARD_STAGE); releaseDashboardStage(); status = 400; response = dashboardWriteError("Dashboard upload failed gzip or digest validation."); break; } // Remove only the completed invalid stage and preserve the active dashboard.
    candidate.packed.reset(); // The staged file passed validation. Reuse that memory for the independent installed-file readback.
    if(SD_MMC.exists(DASHBOARD_PREVIOUS)){ // Reconcile a power interruption between renames before publishing another file.
      CardDashboard current; bool fixed=false; // Preserve a valid primary or move the previous generation back.
      if(current.read(DASHBOARD_PATH))fixed=SD_MMC.remove(DASHBOARD_PREVIOUS); // A verified current file makes the temporary backup redundant.
      else if(!SD_MMC.exists(DASHBOARD_PATH)||SD_MMC.remove(DASHBOARD_PATH))fixed=SD_MMC.rename(DASHBOARD_PREVIOUS,DASHBOARD_PATH); // Keep the recovery file intact if removal fails.
      if(!fixed){status=503;response=dashboardWriteError("The previous dashboard could not be recovered.");break;} // Keep the known-good copy available for another attempt.
    }
    const bool hadCurrent = SD_MMC.exists(DASHBOARD_PATH); // Record whether the active dashboard can be retained for rollback.
    if (hadCurrent && !SD_MMC.rename(DASHBOARD_PATH, DASHBOARD_PREVIOUS)) { status = 503; response = dashboardWriteError("The active dashboard could not be staged for recovery."); break; } // Preserve the known-good file before publication.
    bool published = SD_MMC.rename(DASHBOARD_STAGE, DASHBOARD_PATH); // Publish by fixed-name rename, never by arbitrary path input.
    CardDashboard installed; // Reopen the published file before deleting its recovery copy.
    published = published && installed.read(DASHBOARD_PATH) && installed.size == total && dashboardDigestMatches(expectedHash, installed.hash); // Require exact post-rename validation.
    if(!published){ // Release the failed transaction so another file can be attempted.
      const bool cleared=!SD_MMC.exists(DASHBOARD_PATH)||SD_MMC.remove(DASHBOARD_PATH); // Never overwrite the verified recovery file.
      const bool restored=cleared&&(!hadCurrent||SD_MMC.rename(DASHBOARD_PREVIOUS,DASHBOARD_PATH)); // Restore the original name if storage permits.
      releaseDashboardStage();status=503;response=dashboardWriteError(restored?"Dashboard installation failed. Try again.":"Dashboard recovery needs attention.");break; // Retain the known-good copy on failure.
    } // Finish rollback.
    if (hadCurrent) SD_MMC.remove(DASHBOARD_PREVIOUS); // Leave both verified files visible if cleanup itself fails.
    activeDashboard = std::move(installed); releaseDashboardStage(); // Replace the worker's hot copy only after durable verification.
    char digestText[65]{}; for (size_t index = 0; index < 32U; ++index) snprintf(digestText + index * 2U, 3, "%02x", requestedHash[index]); // Return canonical lowercase digest text.
    status = 200; response = String("{\"received\":") + static_cast<unsigned long long>(received) + ",\"sha256\":\"" + digestText + "\"}"; // Confirm the complete published object.
  } while (false); // Execute exactly one bounded request transaction.
  if (object) cJSON_Delete(object); // Release the parsed JSON object after all card work.
  if (chunk) { mbedtls_platform_zeroize(chunk, DASHBOARD_UPLOAD_CHUNK_LIMIT); heap_caps_free(chunk); } // Clear decoded dashboard bytes before returning.
  sendJson(status, response); // Send only after both storage guards have released their ownership.
}

static const char dashboardPublicKey[]=R"KEY(SOLSTICE_DASHBOARD_PUBLIC_KEY_STAGING_MARKER)KEY"; // The builder inserts the laptop's public PEM into the staged source.
struct DashboardChallenge { uint32_t peer=0,issued=0; char nonce[33]{}; }; // Bind short-lived challenges to the requesting network address.
static DashboardChallenge dashboardChallenges[4]; // Bound simultaneous UI release negotiations.
static void issueDashboardChallenge(){ // Supply a one-use challenge before accepting executable card content.
  uint32_t now=millis(),peer=uint32_t(webServer.client().remoteIP()); DashboardChallenge *slot=nullptr; // Identify this publish connection.
  for(auto &item:dashboardChallenges){if(!item.peer||now-item.issued>=30000){slot=&item;break;}} // Reuse free or expired slots.
  if(!slot||!peer){sendJson(503,"{\"error\":\"Please retry the dashboard challenge.\"}");return;} // Preserve other outstanding requests.
  uint8_t random[16];esp_fill_random(random,sizeof(random)); // Use the hardware random source.
  for(size_t i=0;i<sizeof(random);++i)snprintf(slot->nonce+2*i,3,"%02x",random[i]); slot->issued=now;slot->peer=peer; // Both sides sign the ASCII nonce.
  webServer.sendHeader("Cache-Control","no-store");sendJson(200,String("{\"nonce\":\"")+slot->nonce+"\"}"); // Challenges must never enter a cache.
}
static bool dashboardPayloadVerified(const String &prefix,const String &body){ // Use the same pinned public key for both dashboard delivery methods.
  const String tag=webServer.header("X-Solstice-Settings-Tag"); // Only the signature travels with a signed chunk.
  if(body.isEmpty()||body.length()>DASHBOARD_UPLOAD_JSON_LIMIT||tag.length()<16||tag.length()>144||(tag.length()%2))return false; // Bound the payload and decoded signature.
  uint8_t der[72]; // A DER encoded P-256 signature fits in this buffer.
  for(size_t i=0;i<tag.length();i+=2){auto nibble=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};int high=nibble(tag[i]),low=nibble(tag[i+1]);if(high<0||low<0)return false;der[i/2]=(high<<4)|low;} // Decode the complete hexadecimal signature.
  bool ok = false; uint32_t elapsed = 0, passes = 0; // Publish verification costs only after the state guard reacquires ownership.
  { WebResponseStateRelease release; // The worker owns the immutable request body, prefix and signature until dispatch returns.
    const uint32_t before = completedControlPasses.load(std::memory_order_relaxed), started = micros(); // Measure signature work independently from reacquisition.
    uint8_t digest[32];mbedtls_sha256_context hash;mbedtls_sha256_init(&hash); // Authenticate the domain, prior identity or challenge and exact bytes.
    ok=mbedtls_sha256_starts(&hash,0)==0&&mbedtls_sha256_update(&hash,reinterpret_cast<const uint8_t *>(prefix.c_str()),prefix.length())==0&&mbedtls_sha256_update(&hash,reinterpret_cast<const uint8_t *>(body.c_str()),body.length())==0&&mbedtls_sha256_finish(&hash,digest)==0;mbedtls_sha256_free(&hash); // Hash without duplicating the payload.
    mbedtls_pk_context key;mbedtls_pk_init(&key); // Firmware holds only the verifier.
    ok=ok&&mbedtls_pk_parse_public_key(&key,reinterpret_cast<const uint8_t *>(dashboardPublicKey),sizeof(dashboardPublicKey))==0&&mbedtls_pk_verify(&key,MBEDTLS_MD_SHA256,digest,sizeof(digest),der,tag.length()/2)==0;mbedtls_pk_free(&key); // Authenticate this bounded update.
    elapsed = micros() - started; passes = completedControlPasses.load(std::memory_order_relaxed) - before; // Pair progress with this exact verification.
  } // Resume state ownership before the caller accepts or rejects the signed chunk.
  ++dashboardVerifyCount; // Count full checks, including signatures which failed verification.
  if (elapsed > dashboardMaxVerifyUs) { dashboardMaxVerifyUs = elapsed; dashboardVerifyPasses = passes; } // Keep the longest measurement and its concurrent control passes together.
  return ok; // Only a valid signature can advance publication.
} // End shared signature verification.
static bool dashboardSignatureValid(const String &body){ // Direct Windows publishing still consumes a unique challenge.
  const String nonce=webServer.header("X-Solstice-Settings-Nonce"); // The challenge belongs to the requesting peer.
  if(nonce.length()!=32)return false; // Reject incomplete challenges.
  bool found=false;for(auto &slot:dashboardChallenges){if(slot.peer==uint32_t(webServer.client().remoteIP())&&slot.peer&&nonce==slot.nonce&&millis()-slot.issued<30000){slot.peer=0;found=true;break;}} // Consume once, even when the signature is wrong.
  return found&&dashboardPayloadVerified(String("Solstice dashboard v1\n")+nonce+"\n",body); // Preserve the original signing domain.
} // End direct publishing.
static void installDashboardPackage(const String &body){ // Only signed chunks for the running dashboard can replace it.
  const String base=webServer.header("X-Solstice-Update"); // Each signature binds the exact page the package replaces.
  if(webServer.header("X-Solstice-Request")!="1"||webServer.header("Origin")!=String("http://")+webServer.hostHeader()){sendJson(403,dashboardWriteError("Open Software Update on this controller."));return;} // Require same-origin browser installation.
  if(!ensureDashboardLoaded()||base.length()!=64||base!=activeDashboard.hash){sendJson(409,dashboardWriteError("Choose a package prepared for the current dashboard."));return;} // Reject stale releases before touching storage.
  if(browserFirmwareActive||otaDiagnostics.updateActive||Update.isRunning()){sendJson(409,dashboardWriteError("Wait for the firmware update to finish."));return;} // Leave an ongoing firmware update alone.
  if(!dashboardPayloadVerified(String("Solstice dashboard package v1\n")+base+"\n",body)){sendJson(403,dashboardWriteError("The dashboard signature is invalid."));return;} // Verify every chunk before it reaches the existing SD writer.
  writeCardDashboard(body); // Reuse exact offset, gzip, digest, readback and recovery checks.
} // End signed dashboard installation.
static void sendExactHistoryPage(uint32_t id, uint32_t page, bool complete, const String &body) { // Share framing across exact History responses.
  const uint32_t checksum=trendIdentityChecksum(reinterpret_cast<const uint8_t *>(body.c_str()),body.length()); // Check the exact bytes received by the browser.
  WebResponseStateRelease releaseState; // Never hold controller state during a slow transfer.
  webServer.sendHeader("Cache-Control","no-store"); // A new sample can change the last day.
  webServer.sendHeader("X-History-Id",String(id)); // Zero identifies a complete inline reply without a worker slot.
  webServer.sendHeader("X-History-Exact-Page",String(page)); // Preserve one-based sequence numbers.
  webServer.sendHeader("X-History-Complete",complete?"1":"0"); // Tell existing clients when to stop polling.
  webServer.sendHeader("X-History-Checksum",String(checksum)); // Validate the payload before decoding any points.
  webServer.send(200,"text/csv",body); // Publish only the bounded page owned by this request.
}
static String historyRecordingId() { // Use the same identity as the snapshot to reject stale confirmation dialogs.
  return firmwareBootIdentity()+":"+String(solsticeLogStorage.historyGeneration()); // Bind the request to this boot and recording.
} // End of recording identity.
static String historyClearStatusJson() { // Read progress without taking the filesystem lock.
  const auto stage=recorderClear.load(std::memory_order_acquire); // Observe any worker-published result before reading it.
  const char *name=stage==RecorderClear::Done ? "complete" : stage==RecorderClear::Failed ? "error" : stage==RecorderClear::Idle ? "idle" : "clearing"; // Keep transient states internal.
  String body=String("{\"state\":\"")+name+"\",\"removed\":"+String(clearRemoved.load(std::memory_order_relaxed)); // Count only files actually removed.
  body+=",\"history_cache_id\":\""+historyRecordingId()+"\""; // The dashboard checks the actual recording change.
  if (stage==RecorderClear::Failed && clearFailure) body+=String(",\"error\":\"")+clearFailure+"\""; // All messages come from fixed recorder errors.
  return body+"}"; // No filenames, configuration or secrets in this response.
} // End of progress rendering.
static void requestHistoryClear() { // Confirm the exact visible recording before handing work to the logger.
  webServer.sendHeader("Cache-Control","no-store"); // Never cache an erase acknowledgement.
  if (webServer.header("X-Solstice-Request")!="1" || webServer.header("Origin")!=String("http://")+webServer.hostHeader()) { sendJson(403,"{\"error\":\"Use History on this controller.\"}"); return; } // Require a same-origin dashboard request.
  const String body=webServer.arg("plain"); // Accept only the fixed confirmation and a recording identifier.
  JsonDocument request; // The tiny command never accepts paths or device selections.
  if (!body.length() || body.length()>192U || deserializeJson(request,body) || !request.is<JsonObject>() || request.size()!=2U || request["confirm"]!="Clear History" || !request["history_cache_id"].is<const char *>()) { sendJson(400,"{\"error\":\"Confirm Clear History first.\"}"); return; } // Reject incomplete or unrelated commands.
  int result=409; // The client must obtain a new snapshot if another request won.
  { // Limit storage ownership to the in-memory queue operation.
    HistoryStorageGuard storage(30); // Leave time-critical state available to the control loop.
    if (!storage.acquired() || !historyWorkerActive() || !solsticeLogStorage.isMicroSd() || !clockSynchronized || !dailyStorageReady || cardMaintenanceBlocksWrites() || settingsStoragePriority()) result=503; // A mounted, writable recording with a valid day is required.
    else if (!historyClearActive() && historyRecordingId()==request["history_cache_id"].as<String>()) { // Reject a stale dialog without affecting the current recording.
      finishPeriodicEnergyLocked(); // Adopt a finished save before reserving the daily generation.
      if (energySavePhase.load(std::memory_order_acquire)!=EnergySavePhase::Idle || dailyCardGeneration>UINT32_MAX-3U) result=503; // Do not race a captured checkpoint or wrap its sequence.
      else { // Bind the request to the card visible during confirmation.
        clearStartedMs=millis(); clearRecording=solsticeLogStorage.historyGeneration(); clearEpoch=systemEpoch(); clearDay=reportingDayStart(clearEpoch); // Record the day including local reporting offset.
        clearBank=dailyCardBank; clearBankGeneration=dailyCardGeneration; clearFailurePreservedOld=false; clearFailure=nullptr; // Preserve the previous checkpoint until its verified replacement.
        clearRemoved.store(0U,std::memory_order_relaxed); recorderClear.store(RecorderClear::Queued,std::memory_order_release); // Publish request metadata before notifying the worker.
        result=202; // The owner can follow the actual result independently of this response.
      } // End of queue admission.
    } // End of recording identity check.
  } // Release storage before sending the response.
  if (result==202) sendJson(result,historyClearStatusJson()); // A pending request is never reported as completion.
  else if (result==409) sendJson(result,"{\"error\":\"Recording changed. Open History again.\"}"); // Do not retry a destructive request automatically.
  else sendJson(result,"{\"error\":\"Recorder busy or unavailable. Try again.\"}"); // Preserve all data on a rejected request.
} // End of owner-requested reset.
void beginWebServer() { // Register local browser pages, API routes and write protection.
  registerBrowserFirmwareRoutes();
  webServer.on("/api/v1/dashboard/identity",HTTP_GET,[](){ // Identify the verified compressed page actually served to this browser.
    webServer.sendHeader("Cache-Control","no-store"); // Never verify against a cached receipt.
    if(!ensureDashboardLoaded()){sendJson(503,dashboardWriteError("The dashboard is unavailable."));return;} // Support a browser left open across a reboot.
    sendJson(200,String("{\"sha256\":\"")+activeDashboard.hash+"\",\"bytes\":"+activeDashboard.size+"}"); // Return the exact staged content identity.
  }); // End dashboard identity.
  webServer.on("/api/v1/dashboard/challenge",HTTP_GET,issueDashboardChallenge); // Authenticate publishing independently of retired router credentials.
  webServer.on("/", HTTP_GET, []() {
    if (webServer.hasArg("overview_state") && webServer.arg("overview_state") == "1") {
      const uint32_t overviewStarted=micros(); String snapshot=snapshotJson(true); // Time only compact-state construction before releasing the shared response state.
      const uint32_t overviewPrepareUs=micros()-overviewStarted; const uint32_t overviewId=++overviewTransferSequence; // Assign a per-boot ID before emitting the response headers.
      WebResponseStateRelease releaseState;
      webServer.sendHeader("Cache-Control","no-store");
      webServer.sendHeader("X-Solstice-Overview-Transfer-Id",String(overviewId)); // Correlate this exact compact response with Health's retained sample.
      webServer.sendHeader("Server-Timing",String("overview_prepare;dur=")+String(overviewPrepareUs/1000.0f,3)+", overview_transfer;desc=\"id="+String(overviewId)+"\""); // The exact body-write interval is retained in Health because headers precede the body.
      auto client=webServer.client(); const size_t expected=snapshot.length(); // The prepared snapshot owns the buffer until the response finishes.
      webServer.setContentLength(expected); webServer.send(200,"text/plain; charset=utf-8",""); // Keep the established wire format and separate header emission.
      size_t sent=0; const uint32_t bodyStarted=micros(); // Count bytes actually accepted by this socket.
      while(sent<expected&&client.connected()){const size_t count=client.write(reinterpret_cast<const uint8_t *>(snapshot.c_str())+sent,expected-sent);if(!count)break;sent+=count;} // Resume only a partial socket write, without a pacing delay.
      recordOverviewTransfer(overviewId,sent,overviewPrepareUs,micros()-bodyStarted); // Health keeps actual body timing under the ID in the browser response.
      if(sent!=expected)client.stop(); // Terminate an incomplete response instead of declaring it complete.
      return;
    }
    sendDashboardPage(); // Stream the embedded page in bounded pieces from program memory on the constrained board.
  });
  webServer.on("/health", HTTP_GET, []() { sendDashboardPage(); }); // Serve the shared interface with the diagnostics-only startup path.
  webServer.on("/pages", HTTP_GET, []() { sendDashboardPage(); }); // Load the directory without polling the dashboard or sending a device command.
  webServer.on("/api/v1/control-readings", HTTP_GET, []() { // A visible Controls page polls only the local contacts and relay feedback.
    if (controllerConfig.transfer.dual() && webServer.arg("transfer")=="1") { // Follow a live transfer without downloading every relay and device.
      sendJson(200,String("{\"ats\":")+atsStatusJson()+"}"); return; // The normal sequencer remains the only owner of contactor timing.
    }
    String body; body.reserve(4096); body=F("{\"local_io\":"); // Build a bounded projection of the same locked sample.
    appendLocalIoJson(body); // Preserve unknown, inactive, commanded and measured outputs.
    if (controllerConfig.transfer.dual()) { body+=F(",\"ats\":"); body+=atsStatusJson(); } // Keep the position, source request and actual supply on the same sample as the relay pins.
    body+=F(",\"local_devices\":"); body+=localDevicesJson(); body+='}'; // Include installed local equipment used for input labels.
    sendJson(200,std::move(body)); // Release controller state before sending the read-only response.
  });
  webServer.on("/api/v1/snapshot", HTTP_GET, []() { if (webServer.arg("scope")=="storage") sendStorageSnapshot(); else if (!showDiagnosticReport("snapshot")) sendJson(200, snapshotJson(false)); }); // Read the same snapshot through the browser report and the dashboard API.
  webServer.on("/api/v1/health", HTTP_GET, []() { // Keep the ordinary report unchanged for OTA and network settings.
    if (webServer.arg("transfer") == "timing") { // Retrieve the bounded timing view only on request.
      const String events = transferTimingJson(); // Read the in-memory evidence without changing the state machine.
      if (events == "null") sendJson(503, "{\"error\":\"Transfer record unavailable\"}"); // Distinguish low memory from an empty record.
      else sendJson(200, String("{\"boot_id\":\"") + firmwareBootIdentity() + "\",\"transfer\":" + events + "}"); // Never compare events across restarts.
    } else if (!showDiagnosticReport("health")) sendJson(200, healthJson()); // Retain the normal browser and API behavior.
  }); // The diagnostic route is read only.
  webServer.on("/api/v1/diagnostics/selftest", HTTP_GET, []() { if (!showDiagnosticReport("checks")) sendJson(200, readOnlySelfTestJson()); }); // Present read-only system checks without activating any equipment.

  webServer.on("/api/v1/diagnostics/storage",HTTP_GET,[](){ // List public logs by default or the full root for an authenticated owner.
    const bool owner=webServer.hasArg("owner"); if (!owner && showDiagnosticReport("storage")) return; // A human navigation opens Health without acquiring the card.
    uint32_t cursor=0; if (!cardUnsignedArgument(webServer.arg("cursor"),cursor)) { sendJson(400,"{\"error\":\"Invalid card inventory cursor\"}"); return; } // Reject malformed requests before any disk access.
    const String binding=String(cursor); if (owner && !SettingsPrivateHttp::authorized("card-list",reinterpret_cast<const uint8_t *>(binding.c_str()),binding.length())) return; // Bind the one-use proof to this exact page.
    int status=200; String body; { WebResponseStateRelease release; HistoryStorageGuard storageGuard(500); // Keep the web control-state mutex free throughout directory work.
      if (!storageGuard.acquired() || !sdCardOnline) { status=503; body="{\"error\":\"Card storage is unavailable\"}"; } else body=cardInventoryJson(cursor,owner,status); // Preserve a clear read failure or a complete bounded page.
    } webServer.sendHeader("Cache-Control","no-store"); sendJson(status,body); // A private directory response must not enter shared caches.
  });
  webServer.on("/api/v1/diagnostics/storage/file",HTTP_GET,[](){ // Read one bounded chunk without exposing arbitrary owner files.
    const String name=webServer.arg("name"); uint32_t offset=0; if (!cardRootName(name) || !cardUnsignedArgument(webServer.arg("offset"),offset)) { sendJson(400,"{\"error\":\"Invalid card filename or offset\"}"); return; } // Validate the literal root name before building a filesystem path.
    if (webServer.hasArg("owner")) { const String binding=name+'\n'+String(offset); if (!SettingsPrivateHttp::authorized("card-file",reinterpret_cast<const uint8_t *>(binding.c_str()),binding.length())) return; } // The owner proof is bound to both the exact filename and byte position.
    else if (!publicCardLog(name)) { sendJson(403,"{\"error\":\"Owner access is required for this file\"}"); return; } // Deny other names without checking their existence.
    constexpr size_t chunkBytes=16384; size_t total=0,count=0; uint8_t *bytes=nullptr; int status=200; const char *error=nullptr; // Retain just the bounded result after releasing storage.
    { WebResponseStateRelease release; HistoryStorageGuard storageGuard(500); // Never hold the control lock while reading or streaming a backup.
      if (!storageGuard.acquired() || !sdCardOnline) { status=503; error="Card storage is unavailable"; } // A busy card can be retried.
      else { File file=SD_MMC.open((String("/")+name).c_str(),FILE_READ); // Open only the already authorized root path.
        if (!file || file.isDirectory()) { status=404; error="Card file not found"; } // Directories have no byte download.
        else { total=file.size(); if (offset>total || (offset<total && !file.seek(offset))) { status=416; error="Offset outside card file"; } // Allow an exact-end request with an empty response.
          else if ((count=min(chunkBytes,total-static_cast<size_t>(offset)))!=0) { bytes=static_cast<uint8_t *>(heap_caps_malloc(count,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)); // Allocate only the bytes required by this read.
            if (!bytes || file.read(bytes,count)!=count) { status=503; error="Card chunk could not be read completely"; } // Never send a short read as a successful backup.
          }
        }
      } // Close the file before the storage guard is released.
    } // Reacquire state only after all filesystem work finishes.
    if (status!=200) { if (bytes) heap_caps_free(bytes); sendJson(status,String("{\"error\":\"")+error+"\"}"); return; } // Return a precise failure without partial data.
    { WebResponseStateRelease release; webServer.sendHeader("Cache-Control","no-store"); webServer.sendHeader("X-File-Size",String(total)); webServer.sendHeader("X-File-Offset",String(offset)); webServer.sendHeader("X-Solstice-Card-Access",webServer.hasArg("owner")?"owner":"logs"); // Send independent bounds for an owner or a public backup client.
      webServer.setContentLength(count); webServer.send(200,"application/octet-stream",""); if (count) webServer.sendContent(reinterpret_cast<const char *>(bytes),count); // Preserve the established 16 KiB wire format.
    } if (bytes) heap_caps_free(bytes); // The network no longer needs the external memory.
  });
  webServer.on("/api/v1/diagnostics/storage/maintenance", HTTP_GET, []() { if (!showDiagnosticReport("maintenance")) sendJson(200, cardMaintenanceJson()); }); // Show the card maintenance state using the same read-only report interface.
  webServer.on("/api/v1/diagnostics/storage/daily-recovery",HTTP_POST,[](){ // Restore only observed daily measurements using the commissioned private identity.
    const String body=webServer.arg("plain");if(body.isEmpty()||body.length()>4096){sendJson(413,"{\"error\":\"Daily recovery must fit in 4096 bytes\"}");return;} // Bound authentication and parsing work.
    if(!SettingsPrivateHttp::authorized("daily-restore",reinterpret_cast<const uint8_t *>(body.c_str()),body.length())||!localConfigurationWriteAllowed())return; // Require a fresh signed request and an idle controller.
    const uint16_t result=recoverEarlierDailyEnergy(body);sendJson(result,result==200?"{\"saved\":true}":result==409?"{\"error\":\"Recovery overlaps this boot, is already applied or cannot run now\"}":result==400?"{\"error\":\"Invalid daily measurements\"}":"{\"error\":\"Daily recovery could not be saved\"}"); // Distinguish invalid input from a storage or overlap boundary.
  });
  webServer.on("/api/v1/diagnostics/storage/maintenance", HTTP_POST, []() {
    if (webServer.arg("plain").length() > 512) { sendJson(413, "{\"error\":\"Maintenance request is too large\"}"); return; }
    const String &requestBody = webServer.arg("plain"); // Bind the owner's one-use proof to the exact request body.
    if (!SettingsPrivateHttp::authorized("card-maint", reinterpret_cast<const uint8_t *>(requestBody.c_str()), requestBody.length())) return; // Authenticate before any storage operation.
    cJSON *body = cJSON_Parse(requestBody.c_str()); // Parse only the signed payload.
    if (!localConfigurationWriteAllowed()) { cJSON_Delete(body); return; }
    const cJSON *operation = cJSON_GetObjectItemCaseSensitive(body, "operation");
    if (!cJSON_IsString(operation)) { cJSON_Delete(body); sendJson(400, "{\"error\":\"Maintenance operation is required\"}"); return; }
    const String requested(operation->valuestring); cJSON_Delete(body);
    if (settingsStartupRecoveryHold && requested != "resume") { sendJson(503, "{\"error\":\"Only Resume is available during recovery.\"}"); return; } // Keep origin, authorization and paused-state gates in force.
    String response; const uint16_t status = cardMaintenanceCommand(requested, response); // Verify the saved pause and card before scheduling a restart.
    if (settingsStartupRecoveryHold && status == 200 && response.indexOf("\"logging_online\":true") >= 0) initialMigrationRestartAt.store(millis() + 5000UL, std::memory_order_release); // Reload settings before permitting control.
    sendJson(status, response);
  });
  webServer.on("/api/v1/diagnostics/storage/restore/start", HTTP_POST, []() {
    if (webServer.arg("plain").length() > 512) { sendJson(413, "{\"error\":\"Restore request is too large\"}"); return; }
    const String &requestBody = webServer.arg("plain"); // Bind the owner's one-use proof to the exact request body.
    if (!SettingsPrivateHttp::authorized("restore-start", reinterpret_cast<const uint8_t *>(requestBody.c_str()), requestBody.length())) return; // Authenticate before any storage operation.
    cJSON *body = cJSON_Parse(requestBody.c_str()); // Parse only the signed payload.
    if (!localConfigurationWriteAllowed()) { cJSON_Delete(body); return; }
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(body, "name"), *size = cJSON_GetObjectItemCaseSensitive(body, "size");
    if (!cJSON_IsString(name) || !cJSON_IsNumber(size) || !isfinite(size->valuedouble) ||
        size->valuedouble < 0 || size->valuedouble > UINT32_MAX || floor(size->valuedouble) != size->valuedouble) {
      cJSON_Delete(body); sendJson(400, "{\"error\":\"Valid restore filename and size are required\"}"); return;
    }
    const String filename(name->valuestring); const uint64_t bytes = static_cast<uint64_t>(size->valuedouble); cJSON_Delete(body);
    String response; const uint16_t status = beginCardRestoreFile(filename, bytes, response); sendJson(status, response);
  });
  webServer.on("/api/v1/diagnostics/storage/restore", HTTP_POST, []() {
    if (webServer.arg("plain").length() > 22500) { sendJson(413, "{\"error\":\"Restore chunk is too large\"}"); return; }
    const String &requestBody = webServer.arg("plain"); // Bind the owner's one-use proof to the exact request body.
    if (!SettingsPrivateHttp::authorized("restore-chunk", reinterpret_cast<const uint8_t *>(requestBody.c_str()), requestBody.length())) return; // Authenticate before any storage operation.
    cJSON *body = cJSON_Parse(requestBody.c_str()); // Parse only the signed payload.
    if (!localConfigurationWriteAllowed()) { cJSON_Delete(body); return; }
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(body, "name"), *offset = cJSON_GetObjectItemCaseSensitive(body, "offset"),
        *data = cJSON_GetObjectItemCaseSensitive(body, "data");
    if (!cJSON_IsString(name) || !cJSON_IsString(data) || !cJSON_IsNumber(offset) || !isfinite(offset->valuedouble) ||
        offset->valuedouble < 0 || offset->valuedouble > UINT32_MAX || floor(offset->valuedouble) != offset->valuedouble) {
      cJSON_Delete(body); sendJson(400, "{\"error\":\"Valid restore filename, offset and data are required\"}"); return;
    }
    uint8_t *bytes = static_cast<uint8_t *>(heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!bytes) { cJSON_Delete(body); sendJson(503, "{\"error\":\"Restore buffer unavailable\"}"); return; }
    size_t count = 0;
    const int decoded = mbedtls_base64_decode(bytes, 16384, &count,
        reinterpret_cast<const unsigned char *>(data->valuestring), strlen(data->valuestring));
    if (decoded || !count) { heap_caps_free(bytes); cJSON_Delete(body); sendJson(400, "{\"error\":\"Restore data must be a bounded base64 chunk\"}"); return; }
    const String filename(name->valuestring); const uint64_t position = static_cast<uint64_t>(offset->valuedouble); cJSON_Delete(body);
    String response; const uint16_t status = restoreCardFileChunk(filename, position, bytes, count, response);
    heap_caps_free(bytes); sendJson(status, response);
  });
  webServer.on("/api/v1/events", HTTP_GET, []() { if (!showDiagnosticReport("events")) sendJson(200, eventsJson()); }); // Keep recent events available as readable entries and JSON.
  webServer.on("/api/v1/history/clear",HTTP_GET,[](){ webServer.sendHeader("Cache-Control","no-store"); sendJson(200,historyClearStatusJson()); }); // Observe the recording job without starting one.
  webServer.on("/api/v1/history/clear",HTTP_POST,requestHistoryClear); // Explicit confirmation is the only path that can queue a reset.
  webServer.on("/api/v1/history/charge-holds",HTTP_GET,[](){ // Return recorded intervals for the requested reporting window.
    uint32_t from=0; if (!cardUnsignedArgument(webServer.arg("from"),from) || !from) { sendJson(400,"{}"); return; } // Require an explicit date.
    String body; { WebResponseStateRelease release; body=recordedChargeHoldsJson(from); } // Leave the controller free while waiting for storage.
    webServer.sendHeader("Cache-Control","no-store"); sendJson(200,body); // The browser stops polling once coverage is complete.
  });
  webServer.on("/api/v1/history/events", HTTP_GET, []() {
    // A cursor names only an existing retained event file; the reader validates it.
    const String path = webServer.arg("path"), before = webServer.arg("before"), generation = webServer.arg("generation");
    auto cursorNumber = [](const String &value) {
      if (!value.length()) return true;
      if (value.length() > 10) return false;
      for (size_t i = 0; i < value.length(); ++i) if (value[i] < '0' || value[i] > '9') return false;
      return strtoull(value.c_str(), nullptr, 10) <= UINT32_MAX;
    };
    if (path.length() > 80 || !cursorNumber(before) || !cursorNumber(generation)) {
      sendJson(400, "{\"error\":\"Invalid event page cursor\"}"); return;
    }
    const uint16_t limit = constrain(webServer.hasArg("limit") ? webServer.arg("limit").toInt() : 25, 1, 50);
    sendJson(200, retainedEventsJson(limit, path, before.length() ? strtoul(before.c_str(), nullptr, 10) : UINT32_MAX,
        generation.length() ? strtoul(generation.c_str(), nullptr, 10) : UINT32_MAX));
  });
  webServer.on("/api/v1/diagnostics", HTTP_GET, []() { // Keep the opt-in battery trace separate from the equipment report.
    if (showDiagnosticReport(webServer.hasArg("jbd_console") ? "battery" : "devices")) return; // Open the same specific report the caller selected.
    sendJson(200, webServer.hasArg("jbd_console") ? jbdConsoleDiagnosticsJson(true) : snapshotJson(false));
  }); // Raw packet trace is opt-in; normal UI polling stays compact.
  webServer.on("/api/v1/diagnostics/command", HTTP_POST, []() { // Route network diagnostics through the existing serial command parser.
    const String body = webServer.arg("plain"); // Bind the recovery command authentication to the exact received bytes.
    const String command = jsonField(body, "command"); // Parse the command only after retaining its complete request body.
    const size_t commandLimit = command.startsWith("jbd tx ") ? 388U : 96U;
    if (!command.length() || command.length() > commandLimit) { sendJson(400, "{\"accepted\":false,\"error\":\"A bounded diagnostic command is required\"}"); return; }
    if (command.equalsIgnoreCase("usb host cycle") && !SettingsPrivateHttp::authorized("usb-host-cycle", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; // Permit the new remote port restart only to an authenticated management peer.
    const bool accepted = handleSerialCommand(command);
    logEvent(accepted ? "info" : "warning", "wifi_diagnostics", String("command=") +
        (command.startsWith("jbd tx ") ? String("jbd tx [frame in volatile diagnostics]") : command) +
        (accepted ? " accepted" : " rejected"));
    if (command.equalsIgnoreCase("usb host retry") || command.equalsIgnoreCase("usb host cycle")) { sendJson(accepted ? 200 : 400, String("{\"accepted\":") + (accepted ? "true" : "false") + "}"); return; } // Acknowledge asynchronous USB recovery without constructing a full device snapshot.
    sendJson(accepted ? 200 : 400, String("{\"accepted\":") + (accepted ? "true" : "false") + ",\"command\":\"" + jsonEscape(command) + "\",\"status\":" + snapshotJson(false) + "}");
  });
  webServer.on("/api/v1/history/daily", HTTP_GET, []() {
    const bool summary=webServer.arg("view")=="summary";
    const bool chart=summary||webServer.arg("view")=="solar";
    const String days=webServer.arg("days");
    if (chart && days.length() && days!="0" && days!="7" && days!="30" && days!="90" && days!="365") {
      sendJson(400,"{\"error\":\"Choose a supported day range.\"}"); return;
    }
    const String controller=webServer.arg("controller");const bool packed=chart&&webServer.arg("format")=="columns"; // Capture parameters before releasing HTTP state ownership.
    const uint32_t started=micros();DailyHistorySnapshot snapshot; // Time just the live snapshot separately from parsing and physical reads.
    if (cardMaintenanceBlocksWrites()||!captureDailyHistory(snapshot,controller)){sendJson(503,"{\"error\":\"Daily readings could not be loaded.\"}");return;} // Preserve card maintenance and incomplete snapshot boundaries.
    if(summary&&days.length()&&days!="0"&&webServer.arg("window")=="calendar"&&clockSynchronized&&currentDay!=UINT32_MAX&&currentDay==reportingDayStart(systemEpoch())){ // Keep older clients and unsynchronized clocks on the original complete reader.
      const uint32_t span=(static_cast<uint32_t>(days.toInt())-1U)*86400UL; // Count today's open reporting day in the requested period.
      if(currentDay>span)snapshot.firstDay=currentDay-span; // Capture the cutoff while control state still belongs to this request.
    } // The response rechecks the storage generation after reading.
    const uint32_t snapshotUs=micros()-started;uint32_t prepareMs=0,packMs=0,passes=0,relockAt=0;bool unlocked=false;String rows; // Keep response timings private to this request.
    { WebResponseStateRelease releaseState;unlocked=releaseState.didRelease();const uint32_t before=completedControlPasses.load(),at=millis(); // Allow normal control work throughout SD reads and chart computation.
      rows=DailyHistoryResponse::dailyHistoryJson(snapshot,controller,chart,chart?days.toInt():0,summary);prepareMs=millis()-at; // Read from the private capture with short storage ownership.
      if(rows.length()&&packed){const uint32_t packAt=millis();String columns=dailyChartColumns(rows);if(columns.length())rows=std::move(columns);packMs=millis()-packAt;} // Keep existing compact or raw response compatibility.
      relockAt=micros();passes=completedControlPasses.load()-before; // Count complete control passes inside the released interval.
    } // Reacquire state before the final source check and any shared inventory publication.
    if(!rows.length()||!dailyHistoryMatches(snapshot)||snapshot.online!=flashLoggingOnline||cardMaintenanceBlocksWrites()){sendJson(503,"{\"error\":\"Daily readings could not be loaded.\"}");return;} // Never publish a mixed-day or mixed-volume response.
    if(snapshot.refreshedInventory){HistoryStorageGuard guard(0);if(guard.acquired()&&dailyHistoryMatches(snapshot)){retainedDailyPaths=std::move(snapshot.paths);retainedDailyGeneration=snapshot.generation;}} // Publish under the same lock used to copy archive names for the background reader.
    webServer.sendHeader("Server-Timing",String("snapshot;dur=")+String(snapshotUs/1000.0,3)+", reacquire;dur="+String(static_cast<uint32_t>(micros()-relockAt)/1000.0,3)+", prepare;dur="+prepareMs+", lock_wait;dur="+(snapshot.lockWaitUs/1000)+", open_seek;dur="+(snapshot.openSeekUs/1000)+", row_parse;dur="+(snapshot.rowParseUs/1000)+", sd;dur="+(snapshot.readUs/1000)+", directory;dur="+snapshot.listingMs+", reads;desc=\""+snapshot.readCalls+"\", opens;desc=\""+snapshot.opens+"\", skipped_days;desc=\""+snapshot.skippedDays+"\", skipped_mixed_bytes;desc=\""+snapshot.skippedMixedBytes+"\", read_bytes;desc=\""+snapshot.readBytes+"\", archive_hit;desc=\""+(snapshot.reusedArchive?"yes":"no")+"\", storage_slice;dur="+String(snapshot.longestStorageUs/1000.0,3)+", pack;dur="+packMs+", state_released;desc=\""+(unlocked?"yes":"no")+"\", control_passes;desc=\""+passes+"\""); // Report lock admission, file positioning, row conversion, reads and control progress without changing the response.
    sendJson(200,std::move(rows)); // Deliver the existing compact response.
  });
  webServer.on("/api/v1/history-blocks", HTTP_GET, []() { // Deliver selected compressed frames and the captured live tail without replacing the existing History API.
    uint32_t id = 0; if (webServer.hasArg("id") && !parseHistoryTrendJobId(webServer.arg("id"), id)) { sendJson(400, "{\"error\":\"Invalid History session\"}"); return; } // Accept only an existing positive session identifier.
    WebResponseStateRelease releaseState; // Let control work continue while storage prepares or reads this bounded response.
    if(webServer.hasArg("catalog")){ // Page only the checked source directory, never original measurements.
      auto number=[](const String &text,uint32_t &value){if(!text.length()||text.length()>10)return false;uint64_t n=0;for(size_t i=0;i<text.length();++i){if(text[i]<'0'||text[i]>'9')return false;n=n*10U+static_cast<unsigned>(text[i]-'0');if(n>UINT32_MAX)return false;}value=static_cast<uint32_t>(n);return true;}; // Preserve unsigned revisions without signed conversion.
      uint32_t cursor=0,revision=0;if((webServer.hasArg("cursor")&&!number(webServer.arg("cursor"),cursor))||(webServer.hasArg("revision")&&!number(webServer.arg("revision"),revision))){sendJson(400,"{}");return;} // Reject malformed or overflowing page coordinates.
      const bool paged=webServer.hasArg("paged")&&webServer.arg("paged")=="1";if(webServer.hasArg("paged")&&!paged){sendJson(400,"{}");return;} // Legacy dashboards retain a complete single response rather than a silently truncated first page.
      String catalog;const auto status=DashboardHistoryBlocks::catalog(catalog,cursor,revision,paged);if(status!=200)catalog="{}";webServer.sendHeader("Cache-Control","no-store");sendJson(status,std::move(catalog));return; // A changed directory returns409 for a bounded metadata retry.
    } // Continue unchanged exact-session and binary block APIs.
    if(webServer.hasArg("step")){ // Direct read of complete summary blocks without a scan job.
      const auto start=micros();size_t bytes=0;unsigned served=0; // Report source count and preparation time.
      std::unique_ptr<uint8_t,decltype(&free)> data(static_cast<uint8_t *>(ps_malloc(DashboardHistoryBlocks::capacity)),&free); // Keep the response out of the internal heap.
      const auto status=data?DashboardHistoryBlocks::read(webServer.arg("pairs"),webServer.arg("segments"),webServer.arg("step").toInt(),data.get(),bytes,served):503; // Release storage before sending any bytes.
      if(status!=200){sendJson(status,"{}");return;} // A partial segment is never a valid page.
      ++preparedGraphPages;preparedGraphSources+=served;preparedGraphBytes+=bytes; // Count successful, independently verified pages.
      webServer.sendHeader("Cache-Control","no-store");webServer.sendHeader("X-History-Sources",String(served)); // Allow the client to resume at the next complete source.
      webServer.sendHeader("X-History-Checksum",String(trendIdentityChecksum(data.get(),bytes))); // Verify binary payloads before durable browser reuse.
      webServer.sendHeader("Server-Timing",String("prepared;dur=")+String((micros()-start)/1000.0,2)); // Distinguish controller work from VPN transfer.
      webServer.setContentLength(bytes);webServer.send(200,"application/octet-stream","");if(bytes)webServer.sendContent(reinterpret_cast<const char *>(data.get()),bytes);return; // Deliver one bounded binary page.
    } // Existing exact downloads still use the original route below.
    if (webServer.arg("release") == "1") { releaseTrendFastSession(id); webServer.send(200, "application/json", "{\"released\":true}"); return; } // Retire only the requested browser session.
    const uint32_t openedAt = micros(); // Measure session setup separately from SD reads and transmission.
    if (!id) { const uint16_t status = openTrendFastSession(webServer.arg("pairs"), webServer.arg("from").toInt(), webServer.arg("to").toInt(), id); if (status != 200) { webServer.send(status, "application/json", "{\"error\":\"History blocks unavailable\"}"); return; } } // Capture every requested source before returning any accelerated data.
    uint8_t *buffer = static_cast<uint8_t *>(heap_caps_malloc(TREND_IDENTITY_MAX_BATCH_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!buffer) { releaseTrendFastSession(id); webServer.send(503, "application/json", "{\"error\":\"History memory unavailable\"}"); return; } // Allocate one bounded response outside scarce internal memory.
    const uint32_t readAt = micros(); uint32_t spans = 0; size_t written = 0, frameBytes = 0; const bool bundle = webServer.arg("bundle") == "1"; bool tail = false, complete = false; const uint16_t status = readTrendFastSession(id, buffer, TREND_IDENTITY_MAX_BATCH_BYTES, written, tail, complete, spans, bundle, frameBytes); // Fetch one complete batch from the captured session.
    if (status != 200) { heap_caps_free(buffer); releaseTrendFastSession(id); webServer.send(status, "application/json", "{\"error\":\"History session unavailable\"}"); return; } // Never publish a failed or partial storage read.
    webServer.sendHeader("Server-Timing", String("snapshot;dur=") + String((readAt - openedAt) / 1000.0, 1) + ", read;dur=" + String((micros() - readAt) / 1000.0, 1)); webServer.sendHeader("X-History-Spans", String(spans)); // Expose the measured setup and coalesced read costs without another request.
    if (bundle && frameBytes && complete) webServer.sendHeader("X-History-Frame-Bytes", String(frameBytes)); // Delimit the compressed frames from the raw selected suffix.
    webServer.sendHeader("Cache-Control", "no-store"); webServer.sendHeader("X-History-Id", String(id)); webServer.sendHeader("X-History-Part", tail ? "tail" : (bundle && complete ? "bundle" : "frames")); webServer.sendHeader("X-History-Complete", complete ? "1" : "0"); webServer.sendHeader("X-History-Checksum", String(trendIdentityChecksum(buffer, written))); // Describe the exact bounded response and its checksum.
    webServer.setContentLength(written); webServer.send(200, "application/octet-stream", ""); if (written) webServer.sendContent(reinterpret_cast<const char *>(buffer), written); heap_caps_free(buffer); // Send owned bytes after releasing the storage lease.
    if (complete) releaseTrendFastSession(id); // Retire the server session after the last captured tail batch.
  });
  webServer.on("/api/v1/trends", HTTP_GET, []() {
    if (webServer.hasArg("cancel_job_id")) {
      uint32_t jobId = 0;
      if (!parseHistoryTrendJobId(webServer.arg("cancel_job_id"), jobId)) {
        sendJson(400, "{\"error\":\"History cancel_job_id must be a positive decimal integer\"}"); return;
      }
      const uint16_t status = cancelTrendHistoryJob(jobId);
      sendJson(status, status == 200 ? "{\"cancelled\":true}" : status == 503 ? "{\"error\":\"History storage is busy; retry shortly\"}" : "{\"error\":\"History job was not found\"}");
      return;
    }
    if (webServer.hasArg("release_job_id")) {
      uint32_t jobId = 0;
      if (!parseHistoryTrendJobId(webServer.arg("release_job_id"), jobId)) {
        sendJson(400, "{\"error\":\"History release_job_id must be a positive decimal integer\"}"); return;
      }
      const uint16_t status = releaseTrendHistoryJob(jobId);
      sendJson(status, status == 200 ? "{\"released\":true}" : status == 503 ? "{\"error\":\"History storage is busy; retry shortly\"}" : "{\"error\":\"Completed History job was not found\"}");
      return;
    }
    if (webServer.hasArg("job_id") && webServer.arg("exact_page") == "1") {
      uint32_t id=0, ack=0, page=0; bool complete=false; String body;
      const String ackText=webServer.arg("ack");
      if (!parseHistoryTrendJobId(webServer.arg("job_id"),id) || (ackText != "0" && !parseHistoryTrendJobId(ackText,ack))) { sendJson(400,"{\"error\":\"Invalid exact History cursor\"}"); return; }
      const uint16_t status=pollTrendExactHistoryPage(id,ack,body,page,complete);
      if (status!=200) { sendJson(status,std::move(body)); return; }
      sendExactHistoryPage(id,page,complete,body); // Use the same checksum and sequence headers for queued pages.
      return;
    }
    if (webServer.hasArg("job_id")) {
      uint32_t jobId = 0;
      if (!parseHistoryTrendJobId(webServer.arg("job_id"), jobId)) {
        sendJson(400, "{\"error\":\"History job_id must be a positive decimal integer\"}"); return;
      }
      String response; const String *completedArray = nullptr;
      const bool partial = webServer.arg("partial") == "1"; // Enable provisional snapshots only for an explicit progressive client poll.
      const uint16_t status = partial ? pollTrendHistoryJobProgressive(jobId, response, completedArray) : pollTrendHistoryJob(jobId, response, completedArray); // Preserve ordinary polling unless the client opts in.
      if (status == 200 && completedArray) sendJson(status, *completedArray);
      else sendJson(status, response);
      return;
    }
    String response;
    const bool grouped = webServer.hasArg("pairs"); // Keep explicit device/metric pairs separate from the established request shape.
    if (grouped && (webServer.hasArg("metric") || webServer.hasArg("device"))) { sendJson(400, "{\"error\":\"History pairs cannot be combined with metric or device.\"}"); return; } // Reject ambiguous requests rather than changing their meaning.
    if(webServer.arg("format")=="plot"||webServer.arg("format")=="plot-detail"||webServer.arg("format")=="yield-plot"){ // Display-only representations use the same checked page and cancellation protocol.
      uint32_t fromEpoch=0,toEpoch=0;
      if(!grouped||!parseHistoryTrendJobId(webServer.arg("from"),fromEpoch)||!parseHistoryTrendJobId(webServer.arg("to"),toEpoch)){sendJson(400,"{\"error\":\"Invalid plot History range\"}");return;}
      const uint16_t status=createTrendPlotJob(webServer.arg("pairs"),fromEpoch,toEpoch,webServer.arg("format")=="plot-detail"?3:webServer.arg("format")=="plot"?1:2,response);sendJson(status,std::move(response));return; // Keep all SD preparation on the existing worker.
    }
    if (webServer.arg("format") == "battery-days"||webServer.arg("format")=="battery-levels") { // The selected calendar and weekly spread share checked paging. // An explicit compact daily read uses the same acknowledged page protocol and settings priority.
      uint32_t fromEpoch=0,toEpoch=0; // Validate the complete decimal range instead of accepting a partially parsed timestamp.
      if(grouped||webServer.hasArg("device")||webServer.hasArg("metric")||!parseHistoryTrendJobId(webServer.arg("from"),fromEpoch)||!parseHistoryTrendJobId(webServer.arg("to"),toEpoch)){sendJson(400,"{\"error\":\"Invalid battery History range\"}");return;}
      if(webServer.arg("format")=="battery-levels"){const uint16_t status=createTrendBatteryLevelsJob(fromEpoch,toEpoch,response);sendJson(status,std::move(response));return;} // Long views never reuse seven days of results.
      if(webServer.arg("ready")=="1" && batteryWeek.ready(fromEpoch,toEpoch,response)){sendExactHistoryPage(0,1,true,response);return;} // Opted-in dashboards can read the complete week during another scan.
      const uint16_t status=createTrendBatteryDaysJob(fromEpoch,toEpoch,response);sendJson(status,std::move(response));return; // Queue the exact reduction rather than reading SD on the HTTP task.
    }
    if (webServer.arg("format") == "exact") {
      if (!grouped) { sendJson(400,"{\"error\":\"Exact History requires explicit pairs\"}"); return; }
      const uint16_t status=createTrendExactHistoryJob(webServer.arg("pairs"),webServer.arg("from").toInt(),webServer.arg("to").toInt(),response);
      sendJson(status,std::move(response)); return;
    }
    const bool packed = webServer.arg("format") == "packed"; // Select the lossless identity dictionary only for an explicit dashboard request.
    const uint16_t status = grouped ? createTrendHistoryPairJob(webServer.arg("pairs"), webServer.arg("from").toInt(), webServer.arg("to").toInt(), response, webServer.arg("format") == "compact", webServer.arg("density") == "device", packed) : createTrendHistoryJob(webServer.arg("metric"), webServer.arg("from").toInt(), webServer.arg("to").toInt(), webServer.arg("device"), response, webServer.arg("format") == "compact", packed); // Bind the requested format and density to the queued job.
    sendJson(status, response);
  });
  webServer.on("/api/v1/export.csv", HTTP_GET, []() { sendCsvExport(); });
  webServer.on("/api/v1/settings", HTTP_GET, []() { if (webServer.arg("private") == "challenge") { SettingsPrivateHttp::challenge(); return; } if (webServer.arg("private") == "file") { SettingsPrivateHttp::readFile(); return; } sendJson(200, settingsJson()); }); // Keep ordinary settings secret-free and protect full-file access.
  webServer.on("/api/v1/network/ethernet", HTTP_PUT, []() {
    if (!localConfigurationWriteAllowed()) return;
    const String raw = webServer.arg("plain");
    if (raw.length() > 256) { sendJson(400, "{\"error\":\"Invalid Ethernet settings.\"}"); return; }
    cJSON *body = cJSON_Parse(raw.c_str());
    bool valid = cJSON_IsObject(body);
    auto field = [&](const char *key) -> String {
      const cJSON *item = cJSON_GetObjectItemCaseSensitive(body, key);
      if (item && !cJSON_IsString(item)) valid = false;
      return cJSON_IsString(item) ? String(item->valuestring) : String();
    };
    const String mode = field("mode"), ip = field("ip"), subnet = field("subnet");
    const String gateway = field("gateway"), dns = field("dns");
    cJSON_Delete(body);
    if (!valid || (mode != "dhcp" && mode != "manual")) {
      sendJson(400, "{\"error\":\"Choose automatic or manual Ethernet addressing.\"}"); return;
    }
    const String encoded = mode == "dhcp" ? String("dhcp") : String("manual,") + ip + ',' + subnet + ',' +
                           (gateway.length() ? gateway : String("0.0.0.0")) + ',' + (dns.length() ? dns : String("0.0.0.0"));
    String error;
    if (!stageEthernetConfiguration(encoded, error)) {
      sendJson(400, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return;
    }
    const bool pending = ethernetConfigurationChangePending();
    sendJson(pending ? 202 : 200, pending ? "{\"pending\":true}" : "{\"pending\":false}");
  });
  webServer.on("/api/v1/network/hotspot", HTTP_PUT, []() {
    if (!localConfigurationWriteAllowed()) return;
    const String raw = webServer.arg("plain");
    if (raw.length() > 768) { sendJson(400, "{\"error\":\"Invalid hotspot settings.\"}"); return; }
    cJSON *body = cJSON_Parse(raw.c_str());
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(body, "enabled");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(body, "ssid");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(body, "password");
    const cJSON *restart = cJSON_GetObjectItemCaseSensitive(body, "restart");
    const cJSON *channel = cJSON_GetObjectItemCaseSensitive(body, "channel");
    const bool valid = cJSON_IsObject(body) && cJSON_IsBool(enabled) && cJSON_IsString(name) &&
        (!password || cJSON_IsString(password)) && (!restart || cJSON_IsBool(restart)) &&
        (!channel || (cJSON_IsNumber(channel) && channel->valuedouble == channel->valueint));
    const int requestedChannel = channel ? channel->valueint : wifiHotspotChannel();
    const bool confirmRestart = cJSON_IsTrue(restart);
    const bool requestedEnabled = cJSON_IsTrue(enabled);
    const String requestedName = cJSON_IsString(name) ? String(name->valuestring) : String();
    const String requestedPassword = cJSON_IsString(password) ? String(password->valuestring) : String();
    cJSON_Delete(body);
    if (!valid) { sendJson(400, "{\"error\":\"Invalid hotspot settings.\"}"); return; }
    String error;
    if (!stageHotspotConfiguration(requestedEnabled, requestedName, requestedPassword, requestedChannel, confirmRestart, error)) {
      sendJson(400, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return;
    }
    const bool pending = hotspotConfigurationChangePending();
    sendJson(pending ? 202 : 200, pending ? "{\"pending\":true}" : "{\"pending\":false}");
  });
  webServer.on("/api/v1/devices", HTTP_GET, []() { sendJson(200, String("{\"devices\":") + modularDevicesJson() + "}"); });
  webServer.on("/api/v1/inverters/nearby",HTTP_GET,[](){sendJson(200,nearbyInvertersJson());}); // Share recent PUH candidates without initiating a connection.
  webServer.on("/api/v1/charger-preset", HTTP_GET, []() {
    String id=webServer.arg("id");
    const auto *record=findModularDevice(id.c_str());
    if (!record || !record->enabled || record->family!=ModularDeviceFamily::VICTRON_SMARTSOLAR) {
      sendJson(404,"{\"error\":\"Charger unavailable.\"}"); return;
    }
    sendJson(200,webServer.arg("details")=="1"?smartSolarPresetReadings(id.c_str()):smartSolarPresetStatus(id.c_str()));
  });
  webServer.on("/api/v1/charger-preset", HTTP_PUT, []() {
    if (!localConfigurationWriteAllowed()) return;
    const String raw=webServer.arg("plain");
    cJSON *body=raw.length()<=192 ? cJSON_Parse(raw.c_str()) : nullptr;
    const auto *i=cJSON_GetObjectItemCaseSensitive(body,"id"), *p=cJSON_GetObjectItemCaseSensitive(body,"expected_preset");
    if (!cJSON_IsString(i) || !i->valuestring[0] || strlen(i->valuestring)>=24 || !cJSON_IsNumber(p) ||
        p->valuedouble!=p->valueint || p->valueint<1 || p->valueint>255) {
      cJSON_Delete(body); sendJson(400,"{\"error\":\"Choose a current charger preset.\"}"); return;
    }
    String id=i->valuestring, error; const unsigned preset=p->valueint; cJSON_Delete(body);
    if (voltageEdit.phase || !requestSmartSolarEditablePreset(id.c_str(),preset,error)) {
      sendJson(409,String("{\"error\":\"")+jsonEscape(error.length()?error:String("Wait for the charger setting to finish."))+"\"}"); return;
    }
    sendJson(202,smartSolarPresetStatus(id.c_str()));
  });
  webServer.on("/api/v1/charger-voltage", HTTP_GET, []() {
    if (!voltageEdit.request || webServer.arg("request")!=String(voltageEdit.request)) { sendJson(404,"{\"error\":\"This charger edit is no longer current.\"}"); return; }
    sendJson(200,chargerVoltageEditJson());
  });
  webServer.on("/api/v1/charger-voltage", HTTP_PUT, []() {
    if (!localConfigurationWriteAllowed()) return;
    const String raw=webServer.arg("plain");
    if (raw.length()>384) { sendJson(400,"{\"error\":\"Invalid charger setting.\"}"); return; }
    cJSON *body=cJSON_Parse(raw.c_str());
    const auto *id=cJSON_GetObjectItemCaseSensitive(body,"id"), *field=cJSON_GetObjectItemCaseSensitive(body,"field");
    const auto *requested=cJSON_GetObjectItemCaseSensitive(body,"voltage_v"), *previous=cJSON_GetObjectItemCaseSensitive(body,"expected_v");
    auto validValue=[](const cJSON *n) {
      return cJSON_IsNumber(n) && isfinite(n->valuedouble) && n->valuedouble>=0 && n->valuedouble<=327.67 &&
          fabs(n->valuedouble*100-round(n->valuedouble*100))<0.00001;
    };
    const bool valid=cJSON_IsString(id) && id->valuestring[0] && strlen(id->valuestring)<24 && cJSON_IsString(field) &&
        (!strcmp(field->valuestring,"float") || !strcmp(field->valuestring,"absorption")) &&
        validValue(requested) && requested->valuedouble>0 && validValue(previous);
    String error;
    const bool queued=valid && queueChargerVoltageEdit(id->valuestring,!strcmp(field->valuestring,"float"),lround(requested->valuedouble*100),lround(previous->valuedouble*100),error);
    cJSON_Delete(body);
    if (!queued) { sendJson(valid?409:400,String("{\"error\":\"")+(valid?jsonEscape(error):String("Enter a valid charger voltage to two decimal places."))+"\"}"); return; }
    sendJson(202,chargerVoltageEditJson());
  });
  webServer.on("/api/v1/devices/display-order", HTTP_PUT, []() {
    const String body = webServer.arg("plain");
    String error;
    if (!setDeviceDisplayOrder(jsonField(body, "id"), jsonField(body, "display_order"), error)) {
      sendJson(400, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return;
    }
    sendJson(200, String("{\"saved\":true,\"devices\":") + modularDevicesJson() + "}");
  });
  webServer.on("/api/v1/configuration-storage", HTTP_GET, []() { sendJson(200, configurationStorageJson()); });
  webServer.on("/api/v1/devices", HTTP_POST, []() {
    const String body = webServer.arg("plain"); // Read one bounded registry request from the existing local API.
    String error; // Preserve a descriptive validation result for the owner.
    bool applied = false; // Classify this edit using its own outcome, independent of earlier saves.
    const String name = jsonField(body, "name"); float shuntRatingA = 0; bool shuntReversed = false, hasRating = false, hasDirection = false; // Optional metadata travels with this single record.
    if (!readMeterOptions(body, name == "SmartShunt", shuntRatingA, shuntReversed, hasRating, hasDirection)) { sendJson(400, "{\"error\":\"Check the meter rating and current direction.\"}"); return; } // Reject the entire edit before any state change.
    String batteryModel; uint8_t batteryRevision=0; bool pairingSpecified=false; // Use the same transaction for identity and the registry record.
    if (!readBatteryPairing(body,name=="JBD",batteryModel,batteryRevision,pairingSpecified)) { sendJson(400,"{\"error\":\"Enter both the battery hardware ID and software revision, or leave both blank.\"}"); return; } // Reject incomplete identification before applying a change.
    const bool added = addModularDevice(jsonField(body, "family"), name, jsonField(body, "transport"), jsonField(body, "address"), jsonField(body, "key"), jsonField(body, "pairing_pin"), jsonField(body, "serial"), jsonField(body, "display_name"), jsonField(body, "role"), jsonField(body, "icon"), jsonField(body, "modbus_unit_id"), error, &applied, hasRating ? &shuntRatingA : nullptr, hasDirection ? &shuntReversed : nullptr, pairingSpecified ? batteryModel.c_str() : nullptr, batteryRevision); // Validate and persist the allow-listed identity and private credential set.
    if (!added && !applied) { sendJson(400, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return; } // Return the measured validation failure without changing other settings.
    if (!registryLastWriteOk) { sendJson(503, String("{\"saved\":false,\"applied_in_memory\":true,\"error\":\"Device settings not confirmed: ") + jsonEscape(configurationSaveFailure) + ". Runtime changes may not survive restart.\"}"); return; }
    sendJson(201, String("{\"added\":true,\"saved\":true,\"devices\":") + modularDevicesJson() + "}");
  });
  webServer.on("/api/v1/devices", HTTP_PUT, []() {
    const String body = webServer.arg("plain");
    String error;
    bool applied = false; // Classify this edit using its own outcome, independent of earlier saves.
    const String id = jsonField(body, "id"); const ModularDeviceRecord *existing = findModularDevice(id.c_str()); const bool smartShunt = existing && existing->family == ModularDeviceFamily::VICTRON_SMARTSHUNT; float shuntRatingA = 0; bool shuntReversed = false, hasRating = false, hasDirection = false; // Optional metadata travels with this single record.
    if (!readMeterOptions(body, smartShunt, shuntRatingA, shuntReversed, hasRating, hasDirection)) { sendJson(400, "{\"error\":\"Check the meter rating and current direction.\"}"); return; } // Reject the entire edit before any state change.
    String batteryModel; uint8_t batteryRevision=0; bool pairingSpecified=false; // Use the same transaction for identity and the registry record.
    if (!readBatteryPairing(body,existing && existing->family==ModularDeviceFamily::JBD_BATTERY,batteryModel,batteryRevision,pairingSpecified)) { sendJson(400,"{\"error\":\"Enter both the battery hardware ID and software revision, or leave both blank.\"}"); return; } // Reject incomplete identification before applying a change.
    if (!updateModularDevice(id, jsonField(body, "name"), jsonField(body, "role"), jsonField(body, "enabled"), jsonField(body, "icon"), jsonField(body, "transport"), jsonField(body, "address"), jsonField(body, "key"), jsonField(body, "pairing_pin"), jsonField(body, "serial"), jsonField(body, "modbus_unit_id"), error, &applied, hasRating ? &shuntRatingA : nullptr, hasDirection ? &shuntReversed : nullptr, pairingSpecified ? batteryModel.c_str() : nullptr, batteryRevision) && !applied) {
      sendJson(error.indexOf("not registered") >= 0 ? 404 : 400, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return;
    }
    if (!registryLastWriteOk) { sendJson(503, String("{\"saved\":false,\"applied_in_memory\":true,\"error\":\"Device settings not confirmed: ") + jsonEscape(configurationSaveFailure) + ". Runtime changes may not survive restart.\"}"); return; }
    sendJson(200, String("{\"updated\":true,\"saved\":true,\"devices\":") + modularDevicesJson() + "}");
  });
  webServer.on("/api/v1/devices", HTTP_DELETE, []() {
    const String body = webServer.arg("plain"), id = jsonField(body, "id").length() ? jsonField(body, "id") : webServer.arg("id"); // Accept an exact canonical identity from the body or query string.
    String error; // Preserve a descriptive removal result for the owner.
    bool applied = false; // Classify this edit using its own outcome, independent of earlier saves.
    if (!removeModularDevice(id, error, &applied) && !applied) { sendJson(error.indexOf("not registered") >= 0 ? 404 : 400, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return; } // Distinguish missing identity from a protected local-I/O removal.
    if (!registryLastWriteOk) { sendJson(503, String("{\"saved\":false,\"applied_in_memory\":true,\"error\":\"Device settings not confirmed: ") + jsonEscape(configurationSaveFailure) + ". Runtime changes may not survive restart.\"}"); return; }
    sendJson(200, String("{\"removed\":true,\"saved\":true,\"devices\":") + modularDevicesJson() + "}");
  });
  webServer.on("/api/v1/commands", HTTP_POST, []() {
    const String body=webServer.arg("plain"); // Preserve the same request for dispatch and reply selection.
    const ControlResult result=submitControlCommand(body); // Exactly one command per tap through the existing interlocked handler.
    const String target=controlJsonField(body,"target"); // Reuse the parsed target to select the smallest useful reply.
    const bool relay=target=="relay" && controlJsonField(body,"operation")=="temporary"; // Page renewal and release need only an acknowledgement.
    const bool transfer=controllerConfig.transfer.dual() && (target=="ats" || relay); // A relay reading and the contact positions belong to the same snapshot.
    String reply=String("{\"accepted\":")+(result.accepted?"true":"false")+",\"acknowledged\":"+(result.acknowledged?"true":"false")+ // Report delivery independently of physical evidence.
        ",\"readback_matched\":"+(result.readbackMatched?"true":"false")+",\"settings_saved\":"+(result.settingsSaved<0?"null":result.settingsSaved?"true":"false")+ // Preserve existing command fields.
        ",\"settings_error\":\""+jsonEscape(result.settingsError)+"\",\"request_id\":\""+jsonEscape(result.requestId)+"\",\"message\":\""+jsonEscape(result.message)+"\""; // Correlate the result with this tap.
    if(relay){ // Use the same measured bank and command revision as the compact Controls reader.
      reply.reserve(5120); // Leave room for the eight rows and the separate equipment readings.
      reply+=F(",\"local_io\":");appendLocalIoJson(reply); // Never substitute the submitted level for the measured pin.
      if(controlJsonField(body,"role")=="inverter-remote"){reply+=F(",\"inverter_remote\":");reply+=inverterRemoteStatusJson();} // Capture AC status independently of the remote.
    } // A rejected command also needs a current row and revision.
    if(transfer){reply+=F(",\"ats\":");reply+=atsStatusJson();} // A contact can still be moving after acknowledgement.
    reply+='}';sendJson(result.accepted?200:409,std::move(reply)); // Send one response and release controller ownership before transmission.
  }); // End the command endpoint.
  webServer.on("/api/v1/time", HTTP_POST, []() {
    const String text = jsonField(webServer.arg("plain"), "epoch"); // Accept a decimal UTC value in the RTC's supported range.
    char *end = nullptr; const uint64_t parsed = strtoull(text.c_str(), &end, 10); // Avoid signed 32-bit conversion in 2038.
    if (text.length() != 10 || *end || parsed < 1700000000ULL || parsed >= 4102444800ULL) { sendJson(400, "{\"error\":\"valid epoch required\"}"); return; } // Reject malformed and unsupported dates.
    const uint32_t epoch = static_cast<uint32_t>(parsed); applyControllerTime(epoch, "Browser"); // Install browser time using the same clock anchor.
    const bool retained = rtcWriteEpoch(epoch); // The HTTP handler already holds shared controller state.
    logEvent(retained ? "info" : "warning", "clock", retained ? "Browser time saved to the clock" : "Browser time applied; retained clock write failed"); // Record hardware persistence separately.
    sendJson(200, String("{\"status\":\"synchronized\",\"retained\":") + (retained ? "true}" : "false}")); // Preserve the existing success field.
  });
  webServer.on("/api/v1/settings", HTTP_PUT, []() {
    const String body = webServer.arg("plain");
    if (webServer.hasArg("private")) { // Route private file transfers through the same registered endpoint as ordinary settings.
      const String operation = webServer.arg("private"); // Select only an explicitly supported authenticated operation.
      if(operation=="dashboard-package"){installDashboardPackage(body);return;} // Keep browser packages independent of the workstation challenge endpoint.
      if(operation=="dashboard-write"){if(!dashboardSignatureValid(body)){sendJson(403,"{\"error\":\"Dashboard signature rejected.\"}");return;}writeCardDashboard(body);return;} // Publish authenticated bytes only at the fixed SD path.
      if (operation == "upload-start") { SettingsPrivateHttp::startUpload(body); return; } // Reserve a bounded authenticated transfer.
      if (operation == "upload-chunk") { SettingsPrivateHttp::uploadChunk(body); return; } // Accept only the next authenticated chunk.
      if (operation == "upload-abort") { SettingsPrivateHttp::abortUpload(body); return; } // Let the transfer owner erase its upload.
      if (operation == "upload-finish") { finishPrivateSettingsEdit(body); return; } // Validate and commit the complete edit through the settings owner.
      if (operation == "recover") { if (!SettingsPrivateHttp::authorized("recover", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; bool restored = false; { WebResponseStateRelease release; restored = settingsJournal.restoreRecoveryToCard(SettingsDocumentCodec::validate); } if (!restored) { sendJson(409, "{\"error\":\"The card cannot be restored automatically.\"}"); return; } sendJson(200, "{\"restored\":true,\"restart_required\":true,\"restart_scheduled\":true}"); initialMigrationRestartAt.store(millis() + 5000UL, std::memory_order_release); return; } // Restart only after authenticated recovery and its response, allowing the restored generation to become active.
      if (operation == "initial-migrate") { SettingsPrivateHttp::initialMigration(body); return; } // Require an authenticated explicit request before converting legacy settings.
      if (operation == "mig-status") { SettingsPrivateHttp::initialMigrationStatus(body); return; } // Return the authenticated worker result and measured stack margin.
      sendJson(404, "{\"error\":\"Unknown settings operation.\"}"); return; // Reject every other private operation without interpreting its body.
    } // Continue ordinary settings writes only when no private operation was requested.
    if (body.length() <= 768) { // Small station-only requests from the existing network form need no full controller save.
      cJSON *edit=cJSON_Parse(body.c_str()); // Parse the object once and inspect actual property names.
      bool stationOnly=cJSON_IsObject(edit) && edit->child; // Empty and mixed forms retain the general settings path below.
      bool invalid=false; const char *ssid=nullptr,*password=nullptr; // Preserve independently omitted fields and detect duplicate keys.
      for (const cJSON *field=stationOnly?edit->child:nullptr;field;field=field->next) { // Classify the complete form before changing anything.
        const bool isName=!strcmp(field->string,"wifi_ssid"); // Match only the public station network field.
        if (!isName && strcmp(field->string,"wifi_password")) { stationOnly=false; break; } // Mixed requests must still validate and save all their other fields.
        const char *&value=isName?ssid:password; // Keep the two secret and non-secret values separate.
        if (value || !cJSON_IsString(field)) invalid=true; else value=field->valuestring; // Reject duplicate or incorrectly typed input.
      }
      if (stationOnly) { // Use the isolated transaction for both the normal UI and existing API callers.
        if (!ssid) ssid=""; if (!password) password=""; // Missing fields preserve their saved value.
        if (invalid || strlen(ssid)>=sizeof(controllerConfig.wifiSsid) || strlen(password)>=sizeof(controllerConfig.wifiPassword) || (*password && strlen(password)<8)) { cJSON_Delete(edit); sendJson(400,"{\"error\":\"Check the Wi-Fi network name and password length.\"}"); return; } // Do not stage invalid input.
        if (!localConfigurationWriteAllowed()) { cJSON_Delete(edit); return; } // Serialize against firmware updates and active network trials.
        const bool changed=(*ssid && strcmp(ssid,controllerConfig.wifiSsid)) || (*password && strcmp(password,controllerConfig.wifiPassword)); // A safe retry of a confirmed request performs no writes.
        String error; const bool saved=!changed || saveStationCredentials(ssid,password,error); // Complete the journal and both credential readbacks before replying.
        cJSON_Delete(edit); // Release parsed credential storage on every outcome.
        if (!saved) { sendJson(503,String("{\"saved\":false,\"error\":\"")+jsonEscape(error)+"\"}"); return; } // Report the failing station operation without revealing the credential.
        sendJson(200,settingsJson()); return; // Preserve the form's settings response contract.
      }
      cJSON_Delete(edit); // Let the general settings path validate its complete candidate.
    }
    // All existing field handlers edit this complete candidate. No rejected
    // request can partially change the running configuration or persisted keys.
    ControllerConfiguration candidateConfiguration = controllerConfig;
    ControllerConfiguration &controllerConfig = candidateConfiguration;
    String batteryConfigurationError; if (!applyBatteryConfigurationFields(body, controllerConfig, batteryConfigurationError)) { sendJson(400, String("{\"error\":\"") + jsonEscape(batteryConfigurationError) + "\"}"); return; } // Validate the optional battery profile before any other candidate can reach live state.
    for (uint8_t index = 0; index < 8; ++index) {
      const String key = String("ro") + String(index + 1) + "_name";
      if (body.indexOf(String("\"") + key + "\"") < 0) continue;
      const String name = jsonField(body, key.c_str());
      if (name.length() >= sizeof(controllerConfig.relayOutputNames[index])) {
        sendJson(400, "{\"error\":\"Relay output names must be 31 characters or fewer\"}"); return;
      }
      strlcpy(controllerConfig.relayOutputNames[index], name.c_str(), sizeof(controllerConfig.relayOutputNames[index]));
    }
    auto boundedLoggingValue = [&](const char *key,uint32_t &destination,uint32_t minimum,uint32_t maximum) {
      const String text=jsonField(body,key); if(!text.length()) return true;
      for(size_t i=0;i<text.length();++i) if(text[i]<'0'||text[i]>'9') return false;
      if(text.length()>4) return false; const uint32_t parsed=text.toInt();
      if(parsed<minimum||parsed>maximum) return false; destination=parsed; return true;
    };
    if(!boundedLoggingValue("logging_interval_s",controllerConfig.loggingIntervalSeconds,10,3600) || !boundedLoggingValue("logging_reserve_mib",controllerConfig.loggingReserveMiB,16,4096)) {
      sendJson(400,"{\"error\":\"Recording interval must be 10-3600 seconds; space kept free must be 16-4096 MiB.\"}"); return;
    }
    if (jsonField(body,"logging_reserve_mib").length() && solsticeLogStorage.isMicroSd() &&
        static_cast<uint64_t>(controllerConfig.loggingReserveMiB)*1024ULL*1024ULL >= solsticeLogStorage.totalBytes()) {
      sendJson(400,"{\"error\":\"Keep less space free than the installed memory card capacity.\"}"); return;
    }
    const String wifiSsid = jsonField(body, "wifi_ssid"), wifiPassword = jsonField(body, "wifi_password");
    const bool wifiChanged = (wifiSsid.length() && wifiSsid != ::controllerConfig.wifiSsid) || (wifiPassword.length() && wifiPassword != ::controllerConfig.wifiPassword);
    if (wifiChanged && !localConfigurationWriteAllowed()) return;
    if (wifiSsid.length() >= sizeof(controllerConfig.wifiSsid) || wifiPassword.length() >= sizeof(controllerConfig.wifiPassword) || (wifiPassword.length() && wifiPassword.length() < 8)) { sendJson(400, "{\"error\":\"Wi-Fi network must fit 32 characters and a changed password must contain at least 8 characters\"}"); return; }
    if (wifiSsid.length()) strlcpy(controllerConfig.wifiSsid, wifiSsid.c_str(), sizeof(controllerConfig.wifiSsid));
    if (wifiPassword.length()) strlcpy(controllerConfig.wifiPassword, wifiPassword.c_str(), sizeof(controllerConfig.wifiPassword));
    const String jbdMac = jsonField(body, "jbd_mac"), shuntMac = jsonField(body, "smartshunt_mac"), shuntKey = jsonField(body, "smartshunt_key"), shunt2Mac = jsonField(body, "smartshunt2_mac"), shunt2Key = jsonField(body, "smartshunt2_key");
    if (!validMacOrEmpty(jbdMac) || !validMacOrEmpty(shuntMac) || !validMacOrEmpty(shunt2Mac) || (shuntKey.length() && shuntKey.length() != 32) || (shunt2Key.length() && shunt2Key.length() != 32)) { sendJson(400, "{\"error\":\"MAC or key format is invalid\"}"); return; }
    if (jbdMac.length()) strlcpy(controllerConfig.jbdMac, jbdMac.c_str(), sizeof(controllerConfig.jbdMac));
    if (shuntMac.length()) strlcpy(controllerConfig.smartShuntMac, shuntMac.c_str(), sizeof(controllerConfig.smartShuntMac));
    if (shuntKey.length()) strlcpy(controllerConfig.smartShuntKeyHex, shuntKey.c_str(), sizeof(controllerConfig.smartShuntKeyHex));
    if (shunt2Mac.length()) strlcpy(controllerConfig.inverterShuntMac, shunt2Mac.c_str(), sizeof(controllerConfig.inverterShuntMac));
    if (shunt2Key.length()) strlcpy(controllerConfig.inverterShuntKeyHex, shunt2Key.c_str(), sizeof(controllerConfig.inverterShuntKeyHex));
    const String smartSolar30Address = jsonField(body, "SmartSolar30_bluetooth_address"), smartSolar30Key = jsonField(body, "SmartSolar30_bluetooth_key");
    if (!validMacOrEmpty(smartSolar30Address) || (smartSolar30Key.length() && smartSolar30Key.length() != 32)) { sendJson(400, "{\"error\":\"SmartSolar30 identity format is invalid\"}"); return; }
    if (smartSolar30Address.length()) strlcpy(controllerConfig.SmartSolar30Mac[0], smartSolar30Address.c_str(), sizeof(controllerConfig.SmartSolar30Mac[0]));
    if (smartSolar30Key.length()) strlcpy(controllerConfig.SmartSolar30KeyHex[0], smartSolar30Key.c_str(), sizeof(controllerConfig.SmartSolar30KeyHex[0]));
    const String pairingPin = jsonField(body, "SmartSolar30_pairing_pin");
    if (pairingPin.length()) {
      bool validPin = pairingPin.length() == 6;
      for (size_t i = 0; i < pairingPin.length(); ++i) validPin = validPin && pairingPin[i] >= '0' && pairingPin[i] <= '9';
      if (!validPin) { sendJson(400, "{\"error\":\"Bluetooth pairing PIN must contain six digits\"}"); return; }
      strlcpy(controllerConfig.SmartSolar30PairingPin, pairingPin.c_str(), sizeof(controllerConfig.SmartSolar30PairingPin));
    }
     const String mode = jsonField(body, "mode");
    if (mode.length()) {
      if (mode == "active" || mode == "camping") controllerConfig.operatingMode = OperatingMode::ACTIVE;
      else if (mode == "storage") controllerConfig.operatingMode = OperatingMode::STORAGE;
      else { sendJson(400, "{\"error\":\"mode must be active or storage\"}"); return; }
    }
    const float nextLow = jsonField(body, "soc_low_pct").length() ? jsonField(body, "soc_low_pct").toFloat() : controllerConfig.storageSocLowPct;
    const float nextHigh = jsonField(body, "soc_high_pct").length() ? jsonField(body, "soc_high_pct").toFloat() : controllerConfig.storageSocHighPct;
    const float nextCeiling = jsonField(body, "soc_ceiling_pct").length() ? jsonField(body, "soc_ceiling_pct").toFloat() : controllerConfig.storageSocCeilingPct;
    const float nextActive = jsonField(body, "active_soc_target_pct").length() ? jsonField(body, "active_soc_target_pct").toFloat() : 100.0f;
    if (!isfinite(nextActive) || !isfinite(nextLow) || !isfinite(nextHigh) || !isfinite(nextCeiling) || nextActive != 100 || nextLow < 20 || nextLow > 90 || nextHigh < nextLow + 5 || nextHigh > 95 || nextCeiling < nextHigh + 2 || nextCeiling > 99) { sendJson(400, "{\"error\":\"ACTIVE target and storage band are outside the allowed range\"}"); return; }
    controllerConfig.activeSocTargetPct = nextActive;
    controllerConfig.storageSocLowPct = nextLow;
    controllerConfig.storageSocHighPct = nextHigh;
    controllerConfig.storageSocCeilingPct = nextCeiling;
    const String loadShedSoc = jsonField(body, "critical_load_shed_soc_pct");
    const String loadRestoreSoc = jsonField(body, "critical_load_restore_soc_pct");
    if (loadShedSoc.length()) controllerConfig.criticalLoadShedSocPct = constrain(loadShedSoc.toFloat(), 0.0f, 95.0f);
    if (loadRestoreSoc.length()) controllerConfig.criticalLoadRestoreSocPct = constrain(loadRestoreSoc.toFloat(), 1.0f, 100.0f);
    if (controllerConfig.criticalLoadRestoreSocPct <= controllerConfig.criticalLoadShedSocPct) {
      sendJson(400, "{\"error\":\"Camper DC Loads recovery SOC must be above the critical shed SOC\"}"); return;
    }
    auto setBalanceNumber = [&](const char *name, uint32_t &destination) {
      const String value = jsonField(body, name);
      if (!value.length()) return body.indexOf(String("\"") + name + "\"") < 0;
      uint64_t parsed = 0;
      if (value.length() > 10) return false;
      for (size_t index = 0; index < value.length(); ++index) {
        if (value[index] < '0' || value[index] > '9') return false;
        parsed = parsed * 10 + static_cast<uint8_t>(value[index] - '0');
        if (parsed > UINT32_MAX) return false;
      }
      destination = static_cast<uint32_t>(parsed); return true;
    };
    if (!setBalanceNumber("balance_start_mv", controllerConfig.balanceStartMv) ||
        !setBalanceNumber("balance_clear_mv", controllerConfig.balanceClearMv) ||
        !setBalanceNumber("balance_delay_s", controllerConfig.balanceDelaySeconds) ||
        !validBalanceChargeSettings(controllerConfig.balanceStartMv, controllerConfig.balanceClearMv, controllerConfig.balanceDelaySeconds)) {
      sendJson(400, "{\"error\":\"Balance settings require whole mV: start 1 to 65535, completion below start; delay 1 to 2147483 whole seconds\"}"); return;
    }
    const String requestedInverterOutput=jsonField(body,"inverter_do");
    auto setAtsBool = [&](const char *key, bool &value) {
      const String text = jsonField(body, key);
      if (!text.length()) return body.indexOf(String("\"") + key + "\"") < 0;
      if (text != "true" && text != "false") return false;
      value = text == "true"; return true;
    };
    auto setChargeCurrent = [&](const char *key, float &destination) {
      const String value = jsonField(body, key);
      if (!value.length()) return body.indexOf(String("\"") + key + "\"") < 0;
      char *end = nullptr;
      const float parsed = strtof(value.c_str(), &end);
      if (!end || end == value.c_str() || *end || !isfinite(parsed) || parsed < 0) return false;
      destination = parsed;
      return true;
    };
    auto setChargeVoltage = [&](const char *name, uint16_t &cv) {
      float volts = cv * 0.01f;
      if (!setChargeCurrent(name, volts) || volts > 327.67f) return false;
      const long rounded = lroundf(volts * 100.0f);
      if (fabsf(volts * 100.0f - rounded) > 0.003f) return false;
      cv = static_cast<uint16_t>(rounded);
      return true;
    };
    if (!setAtsBool("charge_voltage_enabled", controllerConfig.chargeVoltage.enabled) ||
        !setChargeVoltage("charge_pause_v", controllerConfig.chargeVoltage.pauseCv) ||
        !setChargeVoltage("battery_charge_max_v", controllerConfig.chargeVoltage.batteryMaxCv) ||
        !setChargeVoltage("charge_resume_v", controllerConfig.chargeVoltage.resumeCv) ||
        !controllerConfig.chargeVoltage.valid()) {
      sendJson(400, "{\"error\":\"Enter positive battery voltages to two decimal places, with resume below pause.\"}");
      return;
    }
    String profileError; // Report the rejected setting without changing the active table.
    if (!applyChargeProfileFields(body,controllerConfig.chargeCurrentLimit,profileError)) { sendJson(400,String("{\"error\":\"")+jsonEscape(profileError)+"\"}"); return; } // Validate atomic profile edits.
    if (!setAtsBool("charge_limit_configured", controllerConfig.chargeCurrentLimit.configured) ||
        !setAtsBool("charge_limit_lf230",controllerConfig.chargeCurrentLimit.lf230) || // Only explicit selection can enable the EVE curve.
        !setAtsBool("charge_limit_preheat",controllerConfig.chargeCurrentLimit.preheat) || // Preserve separate heater maintenance and charge assistance choices.
        !setChargeCurrent("charge_limit_heat_c",controllerConfig.chargeCurrentLimit.preheatTargetC) || // Validate the target against the Auto stop below.
        !setBalanceNumber("charge_limit_stage_ms",controllerConfig.chargeCurrentLimit.stageMs) || // Save the measured-current settling interval.
        !setChargeCurrent("charge_limit_ac_a",controllerConfig.chargeCurrentLimit.lineChargerA) || // A zero reservation means this output cannot be scheduled.
        !setChargeCurrent("charge_limit_dc_a",controllerConfig.chargeCurrentLimit.vehicleChargerA) || // Never infer vehicle current from a user-facing label.
        !setAtsBool("charge_limit_override_manual", controllerConfig.chargeCurrentLimit.overrideManual) ||
        !setChargeCurrent("charge_limit_a", controllerConfig.chargeCurrentLimit.ceilingA) ||
        !setChargeCurrent("charge_limit_recovery_a", controllerConfig.chargeCurrentLimit.recoveryA) ||
        !setBalanceNumber("charge_limit_min_off_ms", controllerConfig.chargeCurrentLimit.minimumOffMs) ||
        controllerConfig.chargeCurrentLimit.lineChargerA<0 || controllerConfig.chargeCurrentLimit.vehicleChargerA<0) { // Refuse partial invalid edits before applying any live setting.
      sendJson(400,"{\"error\":\"Check the maximum charge current and charger ratings.\"}"); return; // Preserve the last valid profile.
    } // Finish parsing before deriving automatic recovery settings.
    if (controllerConfig.chargeCurrentLimit.adaptive()) { // The automatic profile has no owner-entered reset threshold.
      if ((!controllerConfig.chargeCurrentLimit.custom && strcmp(controllerConfig.batteryChemistry,"lifepo4")) || !(controllerConfig.batteryCapacityAh>0)) { sendJson(400,"{\"error\":\"Enter battery capacity. The EVE preset also needs LiFePO4.\"}"); return; } // Custom uses the selected chemistry and bank size.
      controllerConfig.chargeCurrentLimit.recoveryA=0; // Staged recovery supersedes fixed-mode resume current.
      controllerConfig.chargeCurrentLimit.overrideManual=true; // Never let a manually enabled charger exceed a selected cell envelope.
    } // Fixed limits keep their prior recovery settings.
    if (!controllerConfig.chargeCurrentLimit.valid()) { // Validate the completed profile before writing it to the card.
      sendJson(400, "{\"error\":\"Configured charging limit requires a positive ceiling, a lower nonnegative recovery current, and minimum off time 1..2147483647 milliseconds\"}"); return;
    }
    if (!setBalanceNumber("ats_natural_grace_ms", controllerConfig.atsNaturalTransferGraceMs) ||
        !setBalanceNumber("ats_transfer_timeout_ms", controllerConfig.atsTransferTimeoutMs) ||
        controllerConfig.atsNaturalTransferGraceMs > 30000UL ||
        controllerConfig.atsTransferTimeoutMs < 500UL || controllerConfig.atsTransferTimeoutMs > 30000UL) {
      sendJson(400, "{\"error\":\"ATS timing must be grace 0-30000 ms and timeout 500-30000 ms\"}"); return;
    }
    const String remoteMode = jsonField(body, "inverter_remote_mode");
    if (body.indexOf("\"inverter_remote_mode\"") >= 0) {
      if (remoteMode == "unconfigured") controllerConfig.inverterRemote.mode = InverterRemoteMode::UNCONFIGURED;
      else if (remoteMode == "maintained") controllerConfig.inverterRemote.mode = InverterRemoteMode::MAINTAINED;
      else if (remoteMode == "pulse_toggle") controllerConfig.inverterRemote.mode = InverterRemoteMode::PULSE_TOGGLE;
      else { sendJson(400, "{\"error\":\"Inverter remote mode must be unconfigured, maintained or pulse_toggle\"}"); return; }
    }
    if (!setAtsBool("inverter_remote_auto_soc", controllerConfig.inverterRemote.automaticSocEnabled) || // Auto is the only inverter ownership setting.
        !setBalanceNumber("inverter_remote_pulse_ms", controllerConfig.inverterRemote.pulseDurationMs) ||
        !setBalanceNumber("inverter_remote_feedback_timeout_ms", controllerConfig.inverterRemote.feedbackTimeoutMs) ||
        controllerConfig.inverterRemote.pulseDurationMs > 2147483647UL ||
        controllerConfig.inverterRemote.feedbackTimeoutMs > 2147483647UL) {
      sendJson(400, "{\"error\":\"Inverter remote flags/timers are invalid\"}"); return;
    }

    const bool valid =
      parseOptionalIoChannel(jsonField(body, "inverter_do"), controllerConfig.inverterOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "ats_transfer_assist_do"), controllerConfig.atsTransferAssistOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "ac_charger_do"), controllerConfig.acChargerOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "camper_dc_do"), controllerConfig.camperDcMasterOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "fan_do"), controllerConfig.fanOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "renogy_do"), controllerConfig.renogyOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "generator_do"), controllerConfig.generatorOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "spare_do"), controllerConfig.spareOutputChannel) &&
      parseOptionalIoChannel(jsonField(body, "source_a_di"), controllerConfig.aAcPresentInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "source_b_di"), controllerConfig.bAcPresentInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "ats_position_a_di"), controllerConfig.atsPositionAInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "ats_position_b_di"), controllerConfig.atsPositionBInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "camper_ac_di"), controllerConfig.camperAcPresentInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "vehicle_power_di"), controllerConfig.vehiclePowerAvailableInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "generator_feedback_di"), controllerConfig.generatorRunningInputChannel) &&
      parseOptionalIoChannel(jsonField(body, "spare_di1"), controllerConfig.spareInput1Channel) &&
      parseOptionalIoChannel(jsonField(body, "spare_di2"), controllerConfig.spareInput2Channel) &&
      validIoAssignmentChannels(controllerConfig);
    if (!valid) { sendJson(400, "{\"error\":\"I/O channel selection is unsafe or conflicts\"}"); return; }

    auto optionalBool = [&](const char *key, bool &destination) {
      const String value = jsonField(body, key);
      if (!value.length()) return body.indexOf(String("\"") + key + "\"") < 0;
      if (value != "true" && value != "false" && value != "1" && value != "0") return false;
      destination = value == "true" || value == "1";
      return true;
    };
    if (!optionalBool("source_a_active_low", controllerConfig.aAcPresentInputActiveLow) ||
        !optionalBool("ats_output_feedback", controllerConfig.atsUseOutputVoltageFeedback) ||
        !optionalBool("ats_a_priority", controllerConfig.atsAutomaticAPriority) ||
        !optionalBool("camper_ac_active_low", controllerConfig.camperAcPresentInputActiveLow) ||
        !optionalBool("source_b_active_low", controllerConfig.bAcPresentInputActiveLow) ||
        !optionalBool("ats_position_a_active_low", controllerConfig.atsPositionAInputActiveLow) ||
        !optionalBool("ats_position_b_active_low", controllerConfig.atsPositionBInputActiveLow) ||
        !optionalBool("vehicle_power_active_low", controllerConfig.vehiclePowerAvailableInputActiveLow) ||
        !optionalBool("generator_feedback_active_low", controllerConfig.generatorRunningInputActiveLow) ||
        !optionalBool("ats_transfer_assist_active_high", controllerConfig.atsTransferAssistOutputActiveHigh) ||
        !optionalBool("ac_charger_active_high", controllerConfig.acChargerOutputActiveHigh) ||
        !optionalBool("camper_dc_active_high", controllerConfig.camperDcMasterOutputActiveHigh) ||
        !optionalBool("fan_active_high", controllerConfig.fanOutputActiveHigh) ||
        !optionalBool("generator_active_high", controllerConfig.generatorCommandActiveHigh) ||
        !optionalBool("generator_feedback_enabled", controllerConfig.generatorFeedbackEnabled)) {
      sendJson(400, "{\"error\":\"I/O polarity values require true or false\"}"); return;
    }
    const String smartShunt2 = jsonField(body, "smartshunt2_enabled"); if (smartShunt2.length()) controllerConfig.inverterShuntEnabled = smartShunt2 == "true" || smartShunt2 == "1";
      // Read the same canonical ProStar40 UMC-1 baud key emitted by settingsJson().
      const String triIp = jsonField(body, "TriStar60_ip"), triPort = jsonField(body, "TriStar60_port"), proIdentity = jsonField(body, "ProStar40_usb_identity"), proBaud = jsonField(body, "ProStar40_usb_baud"), triEnabled = jsonField(body, "TriStar60_enabled"); if (triIp.length() && triIp.length() < sizeof(controllerConfig.TriStar60Ip)) strlcpy(controllerConfig.TriStar60Ip, triIp.c_str(), sizeof(controllerConfig.TriStar60Ip)); if (triPort.length()) controllerConfig.TriStar60Port = constrain(triPort.toInt(), 1, 65535); if (proIdentity.length() && proIdentity.length() < sizeof(controllerConfig.ProStar40UsbIdentity)) strlcpy(controllerConfig.ProStar40UsbIdentity, proIdentity.c_str(), sizeof(controllerConfig.ProStar40UsbIdentity)); if (proBaud.length()) controllerConfig.ProStar40UsbBaud = constrain(proBaud.toInt(), 1200, 115200); if (triEnabled.length()) controllerConfig.TriStar60Enabled = triEnabled == "true" || triEnabled == "1";
     const String proEnabled = jsonField(body, "ProStar40_enabled"); if (proEnabled.length()) controllerConfig.ProStar40Enabled = proEnabled == "true" || proEnabled == "1";
    const String heaterControl = jsonField(body, "heater_control"), heaterMode = jsonField(body, "heater_mode"); if (heaterControl.length()) controllerConfig.batteryHeaterControlEnabled = heaterControl == "true" || heaterControl == "1"; if (heaterMode == "on") controllerConfig.batteryHeaterMode = BatteryHeaterMode::ON; else if (heaterMode == "off") controllerConfig.batteryHeaterMode = BatteryHeaterMode::OFF; else if (heaterMode == "automatic") controllerConfig.batteryHeaterMode = BatteryHeaterMode::AUTOMATIC;
    const String heaterStart = jsonField(body, "heater_start_c"), heaterStop = jsonField(body, "heater_stop_c"), heaterMax = jsonField(body, "heater_max_c"), heaterW = jsonField(body, "heater_w");
    const bool linkedLegacyTarget = controllerConfig.batteryHeaterTargetC == controllerConfig.batteryHeaterStopC; // Preserve older clients that adjust their one automatic cutoff.
    const String heaterTarget = jsonField(body, "heater_target_c"); // New clients can set the completion temperature separately.
    if (heaterStart.length()) controllerConfig.batteryHeaterStartC = constrain(heaterStart.toFloat(), -40.0f, 20.0f); if (heaterStop.length()) controllerConfig.batteryHeaterStopC = constrain(heaterStop.toFloat(), -30.0f, 40.0f); if (heaterMax.length()) controllerConfig.batteryHeaterMaximumC = constrain(heaterMax.toFloat(), 5.0f, 60.0f); if (heaterW.length()) controllerConfig.batteryHeaterEstimatedW = constrain(heaterW.toFloat(), 1.0f, 1000.0f);
    if (heaterTarget.length()) { // Validate a supplied target before the settings candidate can be saved.
      char *end = nullptr; // Detect partially parsed numbers as well as empty values.
      const float targetC = strtof(heaterTarget.c_str(), &end); // Keep the submitted precision until all thresholds are checked.
      if (end == heaterTarget.c_str() || *end || !isfinite(targetC)) { sendJson(400, "{\"error\":\"Enter a numeric preheat target\"}"); return; } // Reject invalid temperatures.
      controllerConfig.batteryHeaterTargetC = targetC; // Apply only to the pending settings candidate.
    } else if (heaterStop.length() && linkedLegacyTarget) controllerConfig.batteryHeaterTargetC = controllerConfig.batteryHeaterStopC; // Preserve existing one-cutoff clients.
    if (controllerConfig.batteryHeaterTargetC <= controllerConfig.batteryHeaterStartC || controllerConfig.batteryHeaterTargetC > controllerConfig.batteryHeaterStopC || controllerConfig.batteryHeaterMaximumC <= controllerConfig.batteryHeaterStopC) { sendJson(400, "{\"error\":\"Set the target above start, the automatic limit at or above target, and the manual limit above both\"}"); return; } // Reject conflicting settings before committing.
    const auto &chargeProfile=controllerConfig.chargeCurrentLimit; // Validate the combined heater and charge settings after both groups have been applied.
    if(chargeProfile.adaptive()&&chargeProfile.preheat&&(chargeProfile.preheatTargetC>controllerConfig.batteryHeaterStopC || chargeProfile.preheatTargetC<controllerConfig.batteryHeaterTargetC)){ // Reject an unreachable assisted target.
      sendJson(400,"{\"error\":\"Keep charge preheat at or above the normal target and at or below the warmest probe limit.\"}");return; // Explain both fields on Battery.
    }
     const String assist = jsonField(body, "surplus_battery_assist"), minSoc = jsonField(body, "surplus_min_soc"), maxBatteryC = jsonField(body, "surplus_max_battery_c"), minSurplus = jsonField(body, "surplus_heating_minimum_w"), surplusW = jsonField(body, "surplus_heating_estimated_w");
     if (assist.length()) controllerConfig.surplusHeatingBatteryAssist = assist == "true" || assist == "1"; if (minSoc.length()) controllerConfig.surplusHeatingMinimumSocPct = constrain(minSoc.toFloat(), 20.0f, 99.0f); if (maxBatteryC.length()) controllerConfig.surplusHeatingMaximumBatteryC = constrain(maxBatteryC.toFloat(), 5.0f, 60.0f); if (minSurplus.length()) controllerConfig.surplusHeatingMinimumW = constrain(minSurplus.toFloat(), 25.0f, 5000.0f); if (surplusW.length()) controllerConfig.surplusHeatingEstimatedW = constrain(surplusW.toFloat(), 0.0f, 5000.0f);
    const String generatorInstalled = jsonField(body, "generator_installed"), generatorAuto = jsonField(body, "generator_auto"), generatorInterface = jsonField(body, "generator_interface"); // Generator availability belongs to the configured device. Preserve its existing identity and channels.
    if (generatorInstalled.length() && (generatorInstalled == "true" || generatorInstalled == "1") != controllerConfig.generatorInstalled) { sendJson(409, "{\"error\":\"Enable or disable Generator in Devices.\"}"); return; } // Refuse a conflicting legacy flag before publishing any fields.
    if (generatorAuto.length()) controllerConfig.generatorAutomaticEnabled = generatorAuto == "true" || generatorAuto == "1"; if (generatorInterface.length()) controllerConfig.generatorInterface = constrain(generatorInterface.toInt(), 0, 2) == 1 ? GeneratorInterface::PULSE : constrain(generatorInterface.toInt(), 0, 2) == 2 ? GeneratorInterface::LATCHED : GeneratorInterface::CONTACT;
    const String generatorActiveHigh = jsonField(body, "generator_active_high"); if (generatorActiveHigh.length()) controllerConfig.generatorCommandActiveHigh = generatorActiveHigh != "false" && generatorActiveHigh != "0";
    const auto fanTenths = [](const String &text, float current, int low, int high) -> int { // Decode a whole field without narrowing out-of-range temperatures.
      char *end = nullptr; const float value = text.length() ? strtof(text.c_str(), &end) : current; // Keep an absent partner on partial saves.
      if ((text.length() && (end == text.c_str() || *end)) || !isfinite(value) || value < low || value > high) return -1; // Reject trailing text and non-numbers.
      const float scaled = value * 10.0f; return fabsf(scaled - roundf(scaled)) < 0.001f ? static_cast<int>(roundf(scaled)) : -1; // Accept tenths only.
    }; // Both inputs use the same scale.
    const auto *cabinetSensor = climateDevice("Cabinet"); // Respect the model on the fan input only.
    if (cabinetSensor && cabinetSensor->family == ModularDeviceFamily::XY_MD02_ENVIRONMENT && (jsonField(body, "fan_on_c").length() || jsonField(body, "fan_off_c").length()) && fanTenths(jsonField(body, "fan_on_c"), controllerConfig.fanOnC, 20, 60) < 0) { // Apply the narrower range only to an explicit fan edit.
      sendJson(400, "{\"error\":\"Set fan on between 20 and 60 °C for the XY-MD02.\"}"); return; // A device replacement cannot silently change its thresholds.
    } // Keep unrelated saves available.
    const int fanOn = fanTenths(jsonField(body, "fan_on_c"), controllerConfig.fanOnC, 20, 80); // Upper threshold in tenths.
    const int fanOff = fanTenths(jsonField(body, "fan_off_c"), controllerConfig.fanOffC, 15, 75); // Lower threshold in tenths.
    if (fanOn < 0 || fanOff < 0 || fanOn - fanOff <= 10) { sendJson(400, "{\"error\":\"Fan On must be 20–80 °C and Off 15–75 °C, more than 1 °C apart. Use one decimal place.\"}"); return; } // Refuse unsafe or ambiguous pairs.
    controllerConfig.fanOnC = fanOn / 10.0f; controllerConfig.fanOffC = fanOff / 10.0f; // Update the candidate together.
     const String startMs = jsonField(body, "generator_start_ms"), stopMs = jsonField(body, "generator_stop_ms"), warmupMs = jsonField(body, "generator_warmup_ms"), cooldownMs = jsonField(body, "generator_cooldown_ms"), minRunMs = jsonField(body, "generator_min_run_ms"), minOffMs = jsonField(body, "generator_min_off_ms"), lockoutMs = jsonField(body, "generator_lockout_ms"); if (startMs.length()) controllerConfig.generatorStartTimeoutMs = constrain(startMs.toInt(), 1000, 3600000); if (stopMs.length()) controllerConfig.generatorStopTimeoutMs = constrain(stopMs.toInt(), 1000, 3600000); if (warmupMs.length()) controllerConfig.generatorWarmupMs = constrain(warmupMs.toInt(), 0, 3600000); if (cooldownMs.length()) controllerConfig.generatorCooldownMs = constrain(cooldownMs.toInt(), 0, 3600000); if (minRunMs.length()) controllerConfig.generatorMinimumRuntimeMs = constrain(minRunMs.toInt(), 0, 86400000); if (minOffMs.length()) controllerConfig.generatorMinimumOffMs = constrain(minOffMs.toInt(), 0, 86400000); if (lockoutMs.length()) controllerConfig.generatorRestartLockoutMs = constrain(lockoutMs.toInt(), 0, 86400000);
    controllerConfig.commissioned = strlen(controllerConfig.jbdMac) == 17;
    String inverterConfigurationError;
    if (!prepareInverterRemoteConfigurationChange(controllerConfig, inverterConfigurationError)) {
      sendJson(409, String("{\"error\":\"") + jsonEscape(inverterConfigurationError) + "\"}"); return;
    }
    if (!controllerConfig.inverterRemote.valid()) {
      sendJson(400, "{\"error\":\"Inverter remote requires a valid interface, feedback timeout, pulse duration for pulse mode, and confirmation before Auto\"}"); return;
    }
    auto setGeneratorSoc = [&](const char *key, float &value) {
      const String text = jsonField(body, key);
      if (!text.length()) return body.indexOf(String("\"") + key + "\"") < 0;
      char *end = nullptr;
      const float parsed = strtof(text.c_str(), &end);
      if (!end || end == text.c_str() || *end || !isfinite(parsed) || parsed < 0 || parsed > 100) return false;
      value = parsed; return true;
    };
    if (!setGeneratorSoc("inverter_cutoff_soc_pct", controllerConfig.inverterSoc.cutoffPct) ||
        !setGeneratorSoc("inverter_restart_soc_pct", controllerConfig.inverterSoc.restartPct) ||
        !setGeneratorSoc("inverter_reserve_soc_pct", controllerConfig.inverterSoc.reservePct) ||
        !controllerConfig.inverterSoc.valid()) {
      sendJson(400, "{\"error\":\"Inverter SOC settings require 0 <= reserve <= cutoff < restart <= 100\"}"); return;
    }
    if (!setAtsBool("generator_soc_configured", controllerConfig.generatorSocConfigured) ||
        !setGeneratorSoc("generator_start_soc_pct", controllerConfig.generatorStartSocPct) ||
        !setGeneratorSoc("generator_recovery_soc_pct", controllerConfig.generatorRecoverySocPct) ||
        (controllerConfig.generatorSocConfigured &&
         (!isfinite(controllerConfig.generatorStartSocPct) || !isfinite(controllerConfig.generatorRecoverySocPct) ||
          controllerConfig.generatorStartSocPct >= controllerConfig.generatorRecoverySocPct))) {
      sendJson(400, "{\"error\":\"Generator targets must be percentages from 0 to 100 with start below recovery\"}"); return;
    }
    String outputReason; if (!ioOutputAssignmentsCanChange(::controllerConfig, controllerConfig, &outputReason)) { // Distinguish invalid wiring from an output that needs to be turned off.
      if (!outputReason.length()) outputReason = "Turn off the affected outputs and check their status. Unassign an output before reversing its polarity."; sendJson(409, String("{\"error\":\"") + jsonEscape(outputReason) + "\"}"); return; // Explain how to resolve the actual validation failure.
    }
    if (!validTransferSwitchEdit(::controllerConfig, controllerConfig)) { // Validate changes to the switch while allowing an installation to omit it.
      sendJson(400, "{\"error\":\"Check transfer wiring, source inputs and relay state before changing the switch.\"}"); return; // Reject an incomplete edit before storage and output changes.
    } // The complete candidate passed transfer-wiring validation.
    const bool enteringStorage = StorageEntry::starts(::controllerConfig.operatingMode, controllerConfig.operatingMode); // Re-saving Storage preserves subsequent manual selections.
    if (wifiChanged && settingsHasUnifiedGeneration()) { // Keep a combined form and wireless change in the same card-file transaction.
      if (enteringStorage) StorageEntry::release(candidateConfiguration); // Preserve the existing Storage-mode selection policy in the candidate.
      String error; if (!scheduleMixedSettings(candidateConfiguration, error)) { sendJson(409, String("{\"error\":\"") + jsonEscape(error) + "\"}"); return; } // Do not change live settings when the complete candidate cannot be scheduled.
      sendJson(202, "{\"pending\":true,\"network\":\"wifi\"}"); return; // Report a pending network trial rather than a completed save.
    }
    const bool chargeEdit=body.indexOf("\"line_meter_id\"")>=0 || body.indexOf("\"charge_limit_")>=0 || body.indexOf("\"line_supply_a\"")>=0 || body.indexOf("\"line_full_draw_a\"")>=0 || body.indexOf("\"line_reserve_a\"")>=0 || body.indexOf("\"line_restart_ms\"")>=0; // Verify the complete selection on the SD card before applying it.
    if (chargeEdit && settingsHasUnifiedGeneration()) { // Use the journal's verified stage and compare-and-apply check.
      if (enteringStorage) StorageEntry::release(candidateConfiguration); // Preserve normal mode changes in a combined request.
      String error; // Report a rejected edit directly on the device page.
      if (!saveControlCandidate(4,0,&candidateConfiguration,error)) { sendJson(409,String("{\"error\":\"")+jsonEscape(error.length()?error:String("Charging settings could not be saved."))+"\"}"); return; } // Never fall through to the in-memory-first path.
      sendJson(200,settingsJson()); return; // Send the committed values and the full table.
    } // End staged charge edits.
    if (wifiChanged && !stageWifiConfigurationChange(::controllerConfig)) {
      sendJson(409, "{\"error\":\"Another network or firmware update is active, or the previous network could not be saved for recovery.\"}"); return;
    }
    const bool inputsChanged = ioInputAssignmentsChanged(::controllerConfig, controllerConfig);
    const bool atsInterfaceChanged = atsWiringChanged(::controllerConfig, controllerConfig);
    if (::controllerConfig.fanOutputChannel != controllerConfig.fanOutputChannel) localIoState.fanPinKnown = false;
    if (::controllerConfig.surplusHeatingChannel != controllerConfig.surplusHeatingChannel) solarAutomationState.surplusHeatingChannelKnown = false;
    const ControllerConfiguration previousConfiguration = ::controllerConfig;
    if (previousConfiguration.generatorAutomaticEnabled != candidateConfiguration.generatorAutomaticEnabled) candidateConfiguration.generatorManualMode = 0; // Do not replay a previous manual command after restart.
    ::controllerConfig = candidateConfiguration;
    refreshChargePolicy(previousConfiguration); // Reevaluate changed bank limits on the legacy settings path too.
    if (previousConfiguration.generatorAutomaticEnabled != ::controllerConfig.generatorAutomaticEnabled) setGeneratorAutomaticMode(::controllerConfig.generatorAutomaticEnabled); // Match the direct control handover.
    resetInverterRemoteRuntimeAfterConfigurationApplied(previousConfiguration);
    if (atsInterfaceChanged) applyAtsWiringChange(); // A channel correction is not a reset request.
    if (inputsChanged) resetLocalIoInputEvidence();
    if (enteringStorage)
      applyOperatingModeSelection(OperatingMode::STORAGE);
    if (!saveConfiguration()) { // Save through the active settings store and report failures truthfully.
      if (wifiChanged) restoreWifiConfigurationAfterSaveFailure();
      sendJson(503, String("{\"saved\":false,\"applied_in_memory\":true,\"error\":\"Settings not confirmed: ") + jsonEscape(configurationSaveFailure) + ". Runtime changes may not survive restart.\"}"); // Report the actual failure, not a generic warning.
      return;
    }
    logEvent("info", "settings", "Settings saved; input evidence refreshes after assignment changes");
    const bool saveForStationMode = wifiChanged && wifiHotspotEnabled();
    if (saveForStationMode && !requestWifiConfigurationApply()) {
      sendJson(503, "{\"error\":\"Wi-Fi settings could not be confirmed. The previous network was restored.\"}");
      return;
    }
    sendJson(200, settingsJson());
    if (wifiChanged && !saveForStationMode) requestWifiConfigurationApply();
  });
  webServer.onNotFound([]() { sendJson(404, "{\"error\":\"not found\"}"); });
  const char *headers[] = {"X-Solstice-Request", "Origin", "Sec-Fetch-Site", "X-Solstice-Update", "X-Solstice-Settings-Nonce", "X-Solstice-Settings-Tag", "Accept-Encoding", "If-None-Match", "Accept"}; // Read private authentication and existing browser security headers.
  webServer.collectHeaders(headers, sizeof(headers) / sizeof(headers[0]));
  webServer.addMiddleware([](WebServer &server, Middleware::Callback next) { // A live wired request disproves complete wired failure.
    if (server.client().localIP() == ETH.localIP()) wiredChargerRecovery.lastHttp = millis(); // Only the current Ethernet address counts as an independent peer.
    return next(); // Retain all normal authorization and request handling.
  }); // End passive route observation.
  webServer.addMiddleware(protectWebRequestState); // Lock parsed route execution while leaving Stream::timedRead outside the application mutex.
  webServer.addMiddleware(protectBrowserWrites); // Preserve the existing write-origin and startup-recovery gate inside the state lock.
  startWebServerListener(); // Bind immediately only when setup already has a usable network path.
}

void serviceWebServer() {
  if (!webServerListening && (wifiOnline || ethernetOnline || wifiHotspotOnline()) && static_cast<int32_t>(millis() - nextWebServerAttemptMs) >= 0) startWebServerListener();
  if (!webServerTaskHandle) { servicePrivateSettingsUpload(); serviceDashboardStage(); } // Retire abandoned uploads on the fallback worker.
  if (!webServerTaskHandle && webServerListening) { // Keep the original loop path only when the dedicated task could not be created.
    const bool locked = !stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) == pdTRUE; // Preserve the shared-state boundary for the fallback handler.
    if (locked) {
      webServer.handleClient(); // Process one fallback request after the control loop has released its long state lock.
      if (stateMutex) xSemaphoreGiveRecursive(stateMutex); // Release the fallback handler's state boundary.
    }
  }
}
