#pragma once
// Telemetry, equipment evidence and health serialized for dashboard readers.
static String countersJson() {
  return String("{\"TriStar60_wh\":") + String(energyCounters.TriStar60Wh, 3) + ",\"SmartSolar30_wh\":" + String(energyCounters.SmartSolar30Wh, 3) +
      ",\"ProStar40_wh\":" + String(energyCounters.ProStar40Wh, 3) + ",\"total_solar_wh\":" + String(energyCounters.totalSolarWh, 3) +
      ",\"battery_charge_wh\":" + String(energyCounters.batteryChargeWh, 3) + ",\"battery_discharge_wh\":" + String(energyCounters.batteryDischargeWh, 3) +
      ",\"dc_load_wh\":" + String(energyCounters.dcLoadWh, 3) + ",\"inverter_ac_load_wh\":" + String(energyCounters.inverterAcLoadWh, 3) +
      ",\"renogy_wh\":" + String(energyCounters.renogyWh, 3) + ",\"ac_charger_wh\":" + String(energyCounters.acChargerWh, 3) +
      ",\"generator_wh\":" + String(energyCounters.generatorWh, 3) + ",\"heater_wh\":" + String(energyCounters.heaterWh, 3) +
      ",\"surplus_heating_wh\":" + String(energyCounters.surplusHeatingWh, 3) + ",\"solar_by_id_wh\":" + solarEnergyCountersByIdJson() + ",\"solar_period_base_wh\":" + solarPeriodBaseJson() + '}';
}

static String firmwareImageIdentity(const esp_partition_t *partition) {
  esp_app_desc_t description{};
  if (!partition || esp_ota_get_partition_description(partition, &description) != ESP_OK) return String();
  char value[65];
  for (size_t i = 0; i < 32; ++i) snprintf(value + i * 2, 3, "%02x", description.app_elf_sha256[i]);
  return String(value);
}

static String firmwareBootIdentity() {
  static const String identity = String(esp_random(), HEX) + String(esp_random(), HEX);
  return identity; // Remains stable within one boot, even when reinstalling the same image.
}

static bool readStorageUsage(uint64_t &total, uint64_t &used) { // Only the full reports and the dedicated storage page need allocation data.
  const bool card=solsticeLogStorage.isMicroSd(); // Reject a mount transition while waiting.
  { WebResponseStateRelease release; // Drop control state before taking the card mutex.
    if (!release.didRelease()) return false; // Never wait under the state mutex in the fallback service path.
    HistoryStorageGuard guard(100); // Leave the writer and verified saves ahead of diagnostics.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || card!=solsticeLogStorage.isMicroSd()) return false; // Report unavailable on contention.
    total=solsticeLogStorage.totalBytes(); used=solsticeLogStorage.usedBytes(); // Measure this volume only once per explicit request.
  } // Release storage before reacquiring the live-state mutex.
  return total && used<=total && flashLoggingOnline && card==solsticeLogStorage.isMicroSd(); // Ignore an unavailable or changed volume.
}
static String storageJson(bool includeUsage) { // Poll live status without scanning FAT for free space.
  uint64_t total=0, used=0; // Never ask FAT for usage during an Overview poll.
  const bool measured=includeUsage && flashLoggingOnline && readStorageUsage(total, used); // Complete blocking work before taking a live sample.
  int cardClockKhz = 0;
  const bool clockKnown = sdCardOnline &&
      sdmmc_host_get_real_freq(SDMMC_HOST_SLOT_1, &cardClockKhz) == ESP_OK;
  String output = String("{\"online\":") + (flashLoggingOnline ? "true" : "false") +
      ",\"type\":\"" + String(solsticeLogStorage.type()) + "\",\"sd_online\":" + (solsticeLogStorage.isMicroSd() ? "true" : "false") +
      ",\"raw_card_bytes\":" + (solsticeLogStorage.isMicroSd() ? String(sdCardBytes) : String("null")) +
      ",\"bounded\":true,\"interval_s\":" + controllerConfig.loggingIntervalSeconds;
  if (measured) output += ",\"total_bytes\":" + String(total) + ",\"used_bytes\":" + String(used);
  else if (includeUsage && flashLoggingOnline) output += ",\"total_bytes\":null,\"used_bytes\":null"; // Unknown while busy, never report a fictitious empty volume.
  output += ",\"sdmmc_clock_khz\":" + (clockKnown ? String(cardClockKhz) : String("null"));
  return output + '}';
}

static String healthJson() {
  const String storage=storageJson(true); // Sample usage before serializing live state.
  const esp_reset_reason_t reason = esp_reset_reason();
  return String("{\"image_id\":\"") + firmwareImageIdentity(esp_ota_get_running_partition()) + "\",\"boot_id\":\"" + firmwareBootIdentity() + "\",\"version\":\"" + SOLSTICE_VERSION + "\",\"board\":\"Waveshare ESP32-S3-POE-ETH-8DI-8RO\",\"uptime_s\":" +
      millis() / 1000UL + ",\"reset_reason\":{\"code\":" + static_cast<int>(reason) + ",\"name\":\"" + resetReasonText(reason) +
      "\"},\"programming\":\"password-free local OTA; USB data interface reserved for host\",\"wifi\":" + wifiJson() + ",\"ethernet\":" + ethernetJson() + ",\"hotspot\":" + hotspotJson() + ",\"mdns\":" + mdnsJson() + ",\"rgb_status\":" + rgbStatusJson() + ",\"storage\":" + storage + ",\"settings_storage\":" + settingsStorageHealthJson() +
      ",\"hotspot_radio\":" + wifiHotspotRadioJson() + ",\"wired_route\":" + wiredRouteJson() + ",\"wired_probe\":" + wiredProbeJson() +
      ",\"page_writes\":" + dashboardWriteMetricsJson() + ",\"last_panic\":" + retainedPanicJson() + ",\"prostar_control_diagnostics\":" + proStarControlDiagnosticsJson() + // Keep ProStar protocol observations in Health without duplicating them in dashboard state.
      ",\"memory\":{\"free_heap\":" + ESP.getFreeHeap() + ",\"minimum_free_heap\":" + ESP.getMinFreeHeap() + ",\"web_task_min_free_stack_bytes\":" + (webServerTaskHandle ? String(uxTaskGetStackHighWaterMark(webServerTaskHandle)) : String("null")) + // Report the measured HTTP task margin, not a guessed stack requirement.
      ",\"internal_dma\":" + internalDmaMemoryJson() + ",\"event_log\":" + eventLogMemoryJson() + "}}";
}

static const char *jbdHeaterPathText(JbdHeaterCommandPath path) { // Describe the documented heater path that last established control.
  switch (path) { // Select the user-facing name for the recorded command path.
    case JbdHeaterCommandPath::DIRECT_TEMPERATURE: return "direct_0xfc_temperature"; // Full start and stop temperature control.
    case JbdHeaterCommandPath::TIMED_E4: return "timed_e4";
    default: return "none"; // No command path has been proven in this BLE session.
  }
}

static void appendLocalIoJson(String &output) { // Share the same digital input and relay representation between full and fast reads.
  const auto *cabinet = climateDevice("Cabinet"); // Resolve the current assignment even before its first reading.
  const auto *fanSample = freshClimateSensor(cabinet); // Expose only a sample eligible for automatic control.
  output += "{\"assignments_valid\":" + String(validIoAssignmentChannels(controllerConfig) ? "true" : "false") + // Encode assignments valid from the current controller state.
      ",\"relay_view\":\"" + relayViewId() + "\",\"relay_timeout_ms\":" + RelayOverrides::timeoutMs + // Clients may only update the generation they actually saw.
      ",\"inverter_do\":" + controllerConfig.inverterOutputChannel + // Encode inverter do from the current controller state.
      ",\"transfer_design\":\"" + String(controllerConfig.transfer.name()) + "\"" + // Identify the active hardware without inferring it from channels.
      ",\"inverter_contactor_do\":" + controllerConfig.transfer.inverter + // Bind the first requested output to the configured inverter.
      ",\"line_power_contactor_do\":" + controllerConfig.transfer.linePower + // Keep the Line Power output separate from AC charging.
      ",\"shore_contactor_do\":" + controllerConfig.transfer.linePower + // Supply the same state to dashboards installed before v4.0.5.
      ",\"ats_transfer_assist_do\":" + controllerConfig.atsTransferAssistOutputChannel + // Encode ats transfer assist do from the current controller state.
      ",\"ac_charger_do\":" + controllerConfig.acChargerOutputChannel + // Encode ac charger do from the current controller state.
      ",\"camper_dc_do\":" + controllerConfig.camperDcMasterOutputChannel + // Encode camper dc do from the current controller state.
      ",\"camper_dc_mode\":\"" + (controllerConfig.camperDcMode == 2 ? "manual" : controllerConfig.camperDcMode > 0 ? "on" : controllerConfig.camperDcMode < 0 ? "off" : "auto") + "\"" + // Encode camper dc mode from the current controller state.
      ",\"furnace_do\":" + controllerConfig.furnace.outputChannel + // Report ownership independently of heating demand.
      ",\"fan_do\":" + controllerConfig.fanOutputChannel + // Encode fan do from the current controller state.
      ",\"renogy_do\":" + controllerConfig.renogyOutputChannel + // Encode renogy do from the current controller state.
      ",\"generator_do\":" + controllerConfig.generatorOutputChannel + // Encode generator do from the current controller state.
      ",\"spare_do\":" + controllerConfig.spareOutputChannel + // Encode spare do from the current controller state.
      ",\"source_a_di\":" + controllerConfig.aAcPresentInputChannel + // Encode source a di from the current controller state.
      ",\"source_a_known\":" + (localIoState.aAcPresentKnown ? "true" : "false") + // Encode source a known from the current controller state.
      ",\"source_a_present\":" + (localIoState.aAcPresentKnown ? (localIoState.aAcPresent ? "true" : "false") : "null") + // Encode source a present from the current controller state.
      ",\"source_b_di\":" + controllerConfig.bAcPresentInputChannel + // Encode source b di from the current controller state.
      ",\"source_b_known\":" + (localIoState.bAcPresentKnown ? "true" : "false") + // Encode source b known from the current controller state.
      ",\"source_b_present\":" + (localIoState.bAcPresentKnown ? (localIoState.bAcPresent ? "true" : "false") : "null") + // Encode source b present from the current controller state.
      ",\"ats_output_feedback\":" + (controllerConfig.atsUseOutputVoltageFeedback ? "true" : "false") + // Encode ats output feedback from the current controller state.
      ",\"ats_a_priority\":" + (controllerConfig.atsAutomaticAPriority ? "true" : "false") + // Encode ats a priority from the current controller state.
      ",\"camper_ac_di\":" + controllerConfig.camperAcPresentInputChannel + // Encode camper ac di from the current controller state.
      ",\"camper_ac_known\":" + (localIoState.camperAcPresentKnown ? "true" : "false") + // Encode camper ac known from the current controller state.
      ",\"camper_ac_present\":" + (localIoState.camperAcPresentKnown ? (localIoState.camperAcPresent ? "true" : "false") : "null") + // Encode camper ac present from the current controller state.
      ",\"ats_position_a_di\":" + controllerConfig.atsPositionAInputChannel + // Encode ats position a di from the current controller state.
      ",\"ats_position_a_known\":" + (localIoState.atsPositionAKnown ? "true" : "false") + // Encode ats position a known from the current controller state.
      ",\"ats_position_a\":" + (localIoState.atsPositionAKnown ? (localIoState.atsPositionA ? "true" : "false") : "null") + // Encode ats position a from the current controller state.
      ",\"ats_position_b_di\":" + controllerConfig.atsPositionBInputChannel + // Encode ats position b di from the current controller state.
      ",\"ats_position_b_known\":" + (localIoState.atsPositionBKnown ? "true" : "false") + // Encode ats position b known from the current controller state.
      ",\"ats_position_b\":" + (localIoState.atsPositionBKnown ? (localIoState.atsPositionB ? "true" : "false") : "null") + // Encode ats position b from the current controller state.
      ",\"vehicle_power_di\":" + controllerConfig.vehiclePowerAvailableInputChannel + // Encode vehicle power di from the current controller state.
      ",\"vehicle_power_known\":" + (localIoState.vehiclePowerAvailableKnown ? "true" : "false") + // Encode vehicle power known from the current controller state.
      ",\"vehicle_power_available\":" + (localIoState.vehiclePowerAvailableKnown ? (localIoState.vehiclePowerAvailable ? "true" : "false") : "null") + // Encode vehicle power available from the current controller state.
      ",\"generator_feedback_di\":" + controllerConfig.generatorRunningInputChannel + // Encode generator feedback di from the current controller state.
      ",\"generator_feedback_known\":" + (localIoState.generatorRunningKnown ? "true" : "false") + // Encode generator feedback known from the current controller state.
      ",\"generator_running\":" + (localIoState.generatorRunningKnown ? (localIoState.generatorRunning ? "true" : "false") : "null") + // Encode generator running from the current controller state.
      ",\"fan_command_on\":" + (localIoState.fanCommandOn ? "true" : "false") + // Encode fan command on from the current controller state.
      ",\"fan_do_known\":" + (localIoState.fanPinKnown ? "true" : "false") + // Encode fan do known from the current controller state.
      ",\"fan_override\":" + (boardOutputMode(controllerConfig.fanOutputChannel) ? "true" : "false") + // Report the general wiring override independently.
      ",\"fan_mismatch\":" + (localIoState.fanMismatch ? "true" : "false") + // Report a failed latch separately from a pending command.
      ",\"fan_minimum_remaining_ms\":" + localIoState.fanMinimumRemainingMs + // Explain the minimum run interval.
      ",\"fan_sensor_c\":" + (fanSample ? String(fanSample->temperatureC.value, 1) : String("null")) + // Never substitute a component reading.
      ",\"fan_sensor_name\":\"" + jsonEscape(cabinet ? cabinet->name : "") + "\"" + // An empty name means no cabinet sensor is assigned.
      ",\"fan_sensor_age_ms\":" + (fanSample ? String(millis() - fanSample->temperatureC.sampleMs) : String("null")) + // Show only the current sensor's age.
      ",\"source_a_sample_ms\":" + localIoState.aAcPresentSampleMs + // Encode source a sample ms from the current controller state.
      ",\"source_b_sample_ms\":" + localIoState.bAcPresentSampleMs + // Encode source b sample ms from the current controller state.
      ",\"ats_position_a_sample_ms\":" + localIoState.atsPositionASampleMs + // Encode ats position a sample ms from the current controller state.
      ",\"ats_position_b_sample_ms\":" + localIoState.atsPositionBSampleMs + // Encode ats position b sample ms from the current controller state.
      ",\"vehicle_power_sample_ms\":" + localIoState.vehiclePowerSampleMs + // Encode vehicle power sample ms from the current controller state.
      ",\"generator_sample_ms\":" + localIoState.generatorSampleMs; // Encode generator sample ms from the current controller state.
  output+=String(",\"charger_restart_s\":")+linePowerControl.restartSeconds(controllerConfig.chargeCurrentLimit.line.restartMs,millis()); // Send the remaining delay alongside the latest relay sample.
  output += ",\"inputs\":["; // Encode inputs from the current controller state.
  for (size_t index = 0; index < 8; ++index) { if (index) output += ','; output += String("{\"channel\":") + (index + 1) + ",\"raw_high\":" + (localIoState.inputRawHigh[index] ? "true" : "false") + ",\"debounced_known\":" + (localIoState.inputDebouncedKnown[index] ? "true" : "false") + ",\"debounced_high\":" + (localIoState.inputDebouncedHigh[index] ? "true" : "false") + '}'; } // Encode channel from the current controller state.
  output += "],\"outputs\":["; // Encode outputs from the current controller state.
  for (size_t index = 0; index < 8; ++index) { // Visit each physical output in channel order.
    if (index) output += ','; // Separate adjacent channel records.
    const uint8_t channel=static_cast<uint8_t>(index+1); // Keep both override and feedback tied to this physical output.
    const int8_t mode=boardOutputMode(channel),temporary=relayOverrides.mode(channel); // Ordinary policy and temporary operator intent are distinct.
    const char *modeText = mode > 0 ? "on" : (mode < 0 ? "off" : "auto"); // Translate the mode into its dashboard value.
    output += String("{\"channel\":") + (index + 1) + ",\"mode\":\"" + modeText + // Encode channel from the current controller state.
        "\",\"temporary\":\"" + (temporary>0?"on":temporary<0?"off":"auto") + // Indicate the operator request without claiming the terminal changed.
        "\",\"requested_high\":" + (localIoState.outputRequestedHigh[index] ? "true" : "false") + // Encode requested high from the current controller state.
        ",\"active_high\":" + (boardOutputActiveHigh(channel) ? "true" : "false") + // Translate physical output samples into logical relay state.
        ",\"latch_known\":" + (localIoState.outputLatchKnown ? "true" : "false") + // Encode latch known from the current controller state.
        ",\"latch_high\":" + (localIoState.outputLatchHigh[index] ? "true" : "false") + // Encode latch high from the current controller state.
        ",\"pin_known\":" + (localIoState.outputPinsKnown ? "true" : "false") + // Encode pin known from the current controller state.
        ",\"pin_high\":" + (localIoState.outputPinHigh[index] ? "true" : "false") + '}'; // Encode pin high from the current controller state.
  }
  output += "]}";
}

static String trendWriterJson() { // Serialize only the measured logging counters.
  return String("{\"samples_saved\":") + trendSamplesSaved.load() + ",\"samples_missed\":" + trendSamplesMissed.load() + ",\"write_retries\":" + trendWriteRetries.load() + ",\"queue_depth\":" + trendPending.depth() + ",\"queue_capacity\":" + TREND_PENDING_CAPACITY + ",\"queue_high_water\":" + trendQueueHighWater.load() + ",\"queue_overflows\":" + trendQueueOverflows.load() + ",\"capture_failures\":" + trendCaptureFailures.load() + ",\"schedule_missed\":" + trendScheduleMissed.load() + ",\"jbd_stale_samples\":" + trendJbdStaleSamples.load() + ",\"jbd_cell_stale_samples\":" + trendJbdCellStaleSamples.load() + ",\"jbd_temperature_stale_samples\":" + trendJbdTemperatureStaleSamples.load() + ",\"previous_sample_epoch\":" + previousTrendEpoch + ",\"first_sample_epoch\":" + firstRecordedTrendEpoch.load() + ",\"last_sample_bytes\":" + trendBytesSaved.load() + ",\"last_sample_epoch\":" + trendEpochSaved.load() + ",\"index_scans\":" + trendIndexScans.load() + ",\"index_reuses\":" + trendIndexReuses.load() + "}"; // Separate worker persistence, missed intervals and index work.
}
static String snapshotJson(bool compactOverview) { // The first-page projection omits diagnostics while the public snapshot stays complete.
  const String storage=storageJson(!compactOverview); // A compact request never reads the filesystem.
  String output;
  output.reserve(12000);
  output = String("{\"version\":\"") + SOLSTICE_VERSION + "\",\"board\":\"Waveshare ESP32-S3-POE-ETH-8DI-8RO\",\"uptime_s\":" + millis() / 1000UL;
  output += ",\"wifi\":" + wifiJson() + ",\"ethernet\":" + ethernetJson() + ",\"hotspot\":" + hotspotJson() + ",\"mdns\":" + mdnsJson() + ",\"clock\":{\"source\":\"" + controllerClockSource + "\",\"synchronized\":" + (clockSynchronized ? "true" : "false") + ",\"epoch\":" + systemEpoch() + "}";
  output += ",\"storage\":" + storage + ",\"rgb_status\":" + rgbStatusJson();
  const esp_partition_t *runningPartition = esp_ota_get_running_partition();
  output += String(",\"ota\":{\"service_online\":") + (otaDiagnostics.serviceOnline ? "true" : "false") +
      ",\"update_active\":" + (otaDiagnostics.updateActive ? "true" : "false") + ",\"progress_pct\":" + otaDiagnostics.progressPercent +
      ",\"last_error\":" + otaDiagnostics.lastError + ",\"state\":\"" + jsonEscape(otaDiagnostics.state) + "\",\"running_partition\":\"" +
      (runningPartition ? jsonEscape(runningPartition->label) : String("unknown")) + "\"}";
  output += String(",\"radio_signals\":{\"wifi\":{\"connected\":") + (wifiOnline ? "true" : "false") +
      ",\"rssi_dbm\":" + (wifiOnline ? String(WiFi.RSSI()) : String("null")) + "},\"bluetooth\":{\"scanner_active\":" +
      (bleScannerActive() ? "true" : "false") + ",\"any\":" + radioSignalJson(anyBluetoothSignal) +
       ",\"JBD\":" + radioSignalJson(jbdBluetoothSignal) + ",\"configured_devices\":" + configuredVictronRadioSignalsJson() + "}}";
  output += ",\"local_io\":"; // Keep the original snapshot field for every existing consumer.
  appendLocalIoJson(output); // Serialize the exact same input and relay samples as the live controls reader.
  output += ",\"ats\":" + atsStatusJson();
  output += ",\"ac_flow\":" + acPowerFlowJson();
  output += ",\"power_balance\":{\"direct_solar_power_w\":" + numberJson(powerBalanceState.directSolarPowerW) +
      ",\"renogy_power_w\":" + numberJson(powerBalanceState.calculatedRenogyPowerW) + ",\"ac_charger_power_w\":" + numberJson(powerBalanceState.calculatedAcChargerPowerW) +
      ",\"generator_power_w\":" + numberJson(powerBalanceState.calculatedGeneratorPowerW) +
      ",\"natural_power_w\":" + numberJson(powerBalanceState.calculatedNaturalPowerW) +
      ",\"source_attribution\":\"" + powerBalanceState.naturalSourceAttribution + "\",\"basis\":\"battery_power_plus_measured_loads_minus_direct_controller_power\",\"quality\":\"" + qualityText(powerBalanceState.quality) + "\"}";
  output += String(",\"solar_automation\":{\"mode\":\"") + operatingModeText(controllerConfig.operatingMode) + "\",\"safe_authority\":" + (solarAutomationState.safeAuthority ? "true" : "false") +
      ",\"active_soc_target_pct\":" + String(100.0f, 1) + ",\"soc_low_pct\":" + String(controllerConfig.storageSocLowPct, 1) + ",\"soc_high_pct\":" + String(controllerConfig.storageSocHighPct, 1) +
      ",\"soc_ceiling_pct\":" + String(controllerConfig.storageSocCeilingPct, 1) + ",\"surplus_heating_minimum_w\":" + String(controllerConfig.surplusHeatingMinimumW, 0) + ",\"direct_commands\":[";
  bool firstCommand=true;
  for(const auto &controller : controllers) {
    if(!findModularDevice(controller.id)) continue;
    bool requestedOn=false,confirmed=false; uint32_t completedMs=0; String message;
    const bool attempted=getChargerCommandEvidence(controller.id,requestedOn,confirmed,completedMs,message);
    const bool stopped = attempted && !requestedOn && controller.kind == ChargerKind::PROSTAR40 && proStarOutputStopped(controller.id); // Distinguish observed output from a retained coil.
    if(!firstCommand) output+=','; firstCommand=false;
    output+=String("{\"controller_id\":\"")+jsonEscape(controller.id)+"\",\"command_on\":"+
      (attempted?(requestedOn?"true":"false"):"null")+",\"acknowledged\":"+((confirmed || stopped)?"true":"false")+ // Only paired feedback or an observed stop following the echo confirms receipt.
      ",\"stop_observed\":"+(stopped?"true":"false")+ // Expose operational evidence independently of readback_matched.
      ",\"readback_matched\":"+(confirmed?"true":"false")+",\"attempted\":"+(attempted?"true":"false")+
      ",\"age_ms\":"+(attempted?String(millis()-completedMs):String("null"))+",\"message\":\""+jsonEscape(stopped ? String("Output stopped. Remote stop unconfirmed.") : message)+"\"}"; // Never let an observed idle stage imply that the hardware stop coil is latched.
  }
  output += String("],\"water_heating_do\":") + controllerConfig.surplusHeatingChannel + ",\"water_heating_command_on\":" + (solarAutomationState.surplusHeatingCommandOn ? "true" : "false") +
      ",\"water_heating_do_known\":" + (solarAutomationState.surplusHeatingChannelKnown ? "true" : "false") + ",\"action\":\"" + jsonEscape(solarAutomationState.action) +
      "\",\"reason\":\"" + jsonEscape(solarAutomationState.reason) + "\"}";
  const uint32_t powerSnapshotMs=millis(); // Date all input, load and battery reports against one controller clock.
  const auto powerAge=[powerSnapshotMs](uint32_t stamp,bool valid)->String{ // Keep missing timestamps different from a sample received this millisecond.
    return valid && stamp ? String(uint32_t(powerSnapshotMs-stamp)) : String("null"); // Unsigned subtraction handles timer rollover.
  }; // Keep measurement timing separate from controller contact and command feedback.
  const auto branchAge=[&](const DcLoadMeterState &meter)->String{ // Match the power source selected by powerW().
    const auto &sample=meter.measuredPowerW.fresh(BATTERY_STALE_MS)?meter.measuredPowerW:meter.currentA; // Use the direct watts timestamp or the shunt current frame.
    return powerAge(sample.sampleMs,meter.fresh() && sample.valid); // An absent load meter supplies no timestamp.
  }; // Never infer watts or reading time from a relay.
  output+=String(",\"power_snapshot_ms\":")+powerSnapshotMs; // Let clients distinguish two displays of the same measurement.
  TimedValue loadPower; loadPower.set(dcLoadMeterState.powerW()); // Keep measured consumption separate from the switch.
  TimedValue loadCurrent; loadCurrent.set(dcLoadMeterState.currentA.valid ? max(0.0f, -dcLoadMeterState.currentA.value) : NAN);
  output += ",\"dc_load_meter\":{\"fresh\":" + String(dcLoadMeterState.fresh() ? "true" : "false") + ",\"voltage_sense_v\":" + numberJson(dcLoadMeterState.voltageSenseV) +
      ",\"power_age_ms\":" + branchAge(dcLoadMeterState) + // Compare only the assigned load circuit.
      ",\"first_response_ms\":" + dcLoadMeterState.firstResponseMs + ",\"sample_recoveries\":" + dcLoadMeterState.sampleRecoveries + // Preserve existing device diagnostics.
      ",\"raw_current_a\":" + numberJson(dcLoadMeterState.currentA) + ",\"load_current_a\":" + numberJson(loadCurrent) + ",\"load_power_w\":" + numberJson(loadPower) + "}";
  if (controllerConfig.inverterShuntEnabled) {
    TimedValue inverterPower; inverterPower.set(inverterLoadMeterState.powerW());
    TimedValue inverterCurrent; inverterCurrent.set(inverterLoadMeterState.currentA.valid ? max(0.0f, -inverterLoadMeterState.currentA.value) : NAN);
    output += ",\"inverter_load_meter\":{\"enabled\":true,\"fresh\":" + String(inverterLoadMeterState.fresh() ? "true" : "false") +
        ",\"power_age_ms\":" + branchAge(inverterLoadMeterState) + // Time the DC input independently of AC feedback.
        ",\"first_response_ms\":" + inverterLoadMeterState.firstResponseMs + ",\"sample_recoveries\":" + inverterLoadMeterState.sampleRecoveries + // Preserve existing device diagnostics.
        ",\"voltage_sense_v\":" + numberJson(inverterLoadMeterState.voltageSenseV) + ",\"raw_current_a\":" + numberJson(inverterLoadMeterState.currentA) +
        ",\"load_current_a\":" + numberJson(inverterCurrent) + ",\"load_power_w\":" + numberJson(inverterPower) + "}";
  } else output += ",\"inverter_load_meter\":{\"enabled\":false}";
  String batteryResetReason, generatorResetReason; // Keep reset explanations tied to this same state snapshot.
  const bool batteryResetReady = batteryChargeProtectionResetReady(batteryResetReason); // Read current battery reset eligibility without changing it.
  const bool generatorResetReady = generatorFaultResetReady(generatorResetReason); // Reuse cached fresh generator feedback on the read path.
  const auto bank=BatteryBankReading::read(); // Use the saved monitor for the dashboard and energy accounts alike.
  output += String(",\"battery\":{\"bank\":{\"id\":\"") + (bank.device?modularJsonEscape(bank.device->id):String()) + // Keep identity separate from the built-in battery-management data.
      "\",\"name\":\"" + (bank.device?modularJsonEscape(bank.device->name):String()) + "\",\"fresh\":" + (isfinite(bank.volts)?"true":"false") + // Expose disconnected instruments without stale readings.
      ",\"voltage_v\":" + floatJson(bank.volts,3) + ",\"current_a\":" + floatJson(bank.amps,3) + ",\"power_w\":" + floatJson(bank.watts,2) + // Preserve the signed direction of the selected bank.
      ",\"power_age_ms\":" + powerAge(bank.ampsMs,isfinite(bank.watts)) + // Time the selected monitor even when it is a whole-bank shunt.
      ",\"soc_pct\":" + floatJson(bank.soc,1) + ",\"voltage_only\":" + (bank.voltageOnly?"true":"false") + "},"; // Do not substitute a branch reading for a missing gauge.
  auto appendPack=[&](const char *id,const char *address,bool primary){ // Bind each record to its own telemetry and control evidence.
    const auto view=jbdPackView(id); // A retired session cannot lend measurements to a replacement.
    output+=String("{\"id\":\"")+modularJsonEscape(id)+"\",\"address\":\""+modularJsonEscape(address)+"\",\"control_ready\":"+(view.canControl?"true":"false"); // Commands must target the same identity shown.
    output+=String(",\"age_s\":")+(view.lastMs?String((millis()-view.lastMs)/1000U):String("null")); // Show sample age even while a rotated pack is away.
    if(!view.sample){ // Never label a previous observation as fresh.
      output+=String(",\"connected\":false,\"fresh\":false,\"cells_fresh\":false,\"last_voltage_v\":")+floatJson(view.lastVolts,3)+",\"last_soc_pct\":"+floatJson(view.lastSoc,1)+"}"; // Preserve missing values without enabling controls.
      return; // No session owns readings for this address.
    } // A live session supplies every subsequent field.
    const auto &batteryState=*view.sample; // Each telemetry field below belongs to the selected record.
    output+=String(",\"basic_interval_ms\":")+(batteryState.jbdSampleMs && batteryState.jbdIntervalMs ? String(batteryState.jbdIntervalMs) : String("null")); // Report observed arrivals instead of assuming successful requests.
    if(!compactOverview && batteryState.jbdFresh()){ // Keep the signed register and scaling evidence in the full diagnostic response.
      output+=String(",\"current_counts\":")+String(int(batteryState.jbdCurrentCounts))+",\"ma_per_count\":"+String(unsigned(batteryState.jbdMaPerCount)); // Expose a reported zero and its unit without using a default on disconnect.
    } // No extra telemetry requests are issued here.
    const auto &draw=batteryState.heaterDraw; // Tell clients when a matched heating interval is still filling.
    output+=String(",\"heater_estimate_pending\":")+(draw.heating && !draw.mixed && isfinite(draw.baseline) && draw.samples.count<3 ? "true":"false"); // Do not promise an estimate when a reference is missing.
    const float heaterPowerEstimateW = view.heaterW; // Use only the observed change in battery power.
    output+=String(",\"heater_estimate_method\":\"draw_change\",\"heater_estimate_active\":")+((batteryState.heaterEnergyAccepted && millis()-batteryState.heaterEnergyTxMs<JbdSession::JBD_TIMED_HEATER_WINDOW_MS) || (batteryState.heaterStateKnown && batteryState.heaterOn) ? "true":"false"); // Distinguish unavailable watts during heating from an idle interval.
    const float preheatC = view.preheatC; // Report the exact decision input without recomputing the probe selection in clients.
    const char *batteryFlowState = !batteryState.jbdFresh() || !batteryState.jbdCurrentA.valid ? "Unavailable" : batteryState.jbdCurrentA.value > 0.05f ? "Charging" : batteryState.jbdCurrentA.value < -0.05f ? "Discharging" : "Idle"; // Translate measured current into a named flow state without changing the measured amps.
    output += ",\"connected\":" + String(batteryState.jbdConnected ? "true" : "false") + ",\"fresh\":" + (batteryState.jbdFresh() ? "true" : "false") +
        ",\"cells_fresh\":" + (batteryState.cellsFresh() ? "true" : "false") + ",\"voltage_v\":" + numberJson(batteryState.jbdVoltageV) + ",\"current_a\":" + numberJson(batteryState.jbdCurrentA) +
        ",\"power_w\":" + numberJson(batteryState.jbdPowerW) + ",\"flow_state\":\"" + batteryFlowState + "\",\"remaining_ah\":" + numberJson(batteryState.remainingAh) + ",\"nominal_capacity_ah\":" + numberJson(batteryState.nominalCapacityAh) +
        ",\"soc_pct\":" + numberJson(batteryState.jbdSocPct) + ",\"charge_fet\":" + (batteryState.chargeFet ? "true" : "false") + ",\"discharge_fet\":" + (batteryState.dischargeFet ? "true" : "false") +
        ",\"charge_protection_latched\":" + ((primary ? batteryChargeProtectionLatchActive() : view.holding) ? "true" : "false") + // Only the genuine battery latch exposes Reset.
        ",\"charge_protection_reset_ready\":" + (primary && batteryResetReady ? "true" : "false") + ",\"charge_protection_reset_reason\":\"" + (primary?jsonEscape(batteryResetReason):String()) + "\"" + // Use the same current conditions as command execution.
        ",\"heater_on\":" + (batteryState.heaterOn ? "true" : "false") + ",\"heater_state_known\":" + (batteryState.heaterFeedbackFresh(millis()) ? "true" : "false") + // Keep the raw indication with its own freshness.
        ",\"heater_timed_accepted\":" + (batteryState.timedHeatAccepted(millis()) ? "true" : "false") + // Each pack owns its replies, independent of the primary pack.
        ",\"heater_control\":" + (controllerConfig.batteryHeaterControlEnabled ? "true" : "false") + ",\"heater_control_reserved\":false,\"heater_control_evidence_gated\":" + (batteryState.heaterProtocolSupported && batteryState.heaterCommandPath != JbdHeaterCommandPath::TIMED_E4 && !batteryState.heaterControlVerified ? "true" : "false") + ",\"heater_control_verified\":" + (batteryState.heaterControlVerified ? "true" : "false") + ",\"heater_command_retry_suppressed\":" + (batteryState.heaterCommandRetrySuppressed ? "true" : "false") + ",\"heater_command_retry_status\":" + batteryState.heaterCommandRetryStatus +
        ",\"heater_last_command_verified\":" + (batteryState.heaterLastCommandVerified ? "true" : "false") + ",\"heater_last_command_acknowledged\":" + (batteryState.heaterLastCommandAcknowledged ? "true" : "false") +
        ",\"heater_last_command\":" + batteryState.heaterLastCommand + ",\"heater_last_status\":" + batteryState.heaterLastStatus + ",\"heater_command_path\":\"" + jbdHeaterPathText(batteryState.heaterCommandPath) +
        "\",\"heater_control_result\":\"" + jsonEscape(batteryState.heaterControlResult) + "\",\"heater_control_sample_ms\":" + batteryState.heaterControlSampleMs +
        ",\"heater_mode\":\"" + (!primary ? (batteryState.heaterTimedRequested?"on":"off") : controllerConfig.batteryHeaterMode == BatteryHeaterMode::ON ? "on" : controllerConfig.batteryHeaterMode == BatteryHeaterMode::OFF ? "off" : "automatic") +
        "\",\"heater_timed_supported\":" + (batteryState.heaterProtocolSupported && batteryState.softwareVersion == 98 ? "true" : "false") +
        ",\"heater_timed_requested\":" + (batteryState.heaterTimedRequested ? "true" : "false") + // Demand remains visible while the battery is replying.
        ",\"heater_timed_pending\":" + (batteryState.heaterTimedPending ? "true" : "false") +
        ",\"heater_timed_waiting\":" + (batteryState.heaterTimedWaiting ? "true" : "false") +
        ",\"heater_timed_window_open\":" + (batteryState.heaterTimedWindowOpen ? "true" : "false") +
        ",\"heater_preheat_c\":" + (isfinite(preheatC) ? String(preheatC, 1) : String("null")) + // Keep a missing pair distinct from zero degrees.
        ",\"heater_power_w_estimate\":" + (isfinite(heaterPowerEstimateW) ? String(heaterPowerEstimateW, 1) : String("null")) +
        ",\"heater_energy_estimated\":true" +
        ",\"heater_timed_last_tx_ms\":" + batteryState.heaterTimedLastTxMs + ",\"heater_timed_last_ack_ms\":" + batteryState.heaterTimedLastAckMs +
        ",\"heater_profile\":\"Timed E4 heating; Off stops refreshes\",\"hardware_id\":\"" + jsonEscape(batteryState.hardwareId) + "\",\"hardware_id_known\":" + (batteryState.hardwareIdKnown ? "true" : "false") + ",\"hardware_id_live\":" + (batteryState.hardwareIdLive ? "true" : "false") +
        ",\"software_version\":" + batteryState.softwareVersion + ",\"cycle_count\":" + batteryState.cycleCount + ",\"balancing\":" + (batteryState.balancing ? "true" : "false") +
        ",\"balance_required\":" + (batteryState.balanceChargeRequired ? "true" : "false") + ",\"balance_complete\":" + (batteryState.balanceChargeComplete ? "true" : "false") +
        ",\"cell_delta_mv\":" + (isfinite(batteryState.cellDeltaV()) ? String(batteryState.cellDeltaV() * 1000.0f, 1) : String("null")) + ",\"protection_flags\":" + batteryState.protectionFlags + ",\"cells_mv\":[";
    for (size_t i = 0; i < batteryState.cellCount; ++i) { if (i) output += ','; output += batteryState.cellMv[i]; }
    output += "],\"temperatures_c\":[";
    for (size_t i = 0; i < batteryState.temperatureCount; ++i) { if (i) output += ','; output += String(batteryState.temperaturesC[i], 1); }
    output += "]}"; // Complete only this pack, leaving the bank and peers independent.
  }; // Share the same field layout for primary and additional packs.
  const auto *houseRecord=findModularDevice("jbd"); // Preserve the primary API for existing dashboards.
  output+="\"jbd\":"; appendPack("jbd",houseRecord && houseRecord->enabled?houseRecord->address:"",true); // Never substitute an additional battery for a missing primary.
  output+=",\"packs\":["; bool firstPeer=true; // Emit additional packs once each, in registration order.
  for (const auto &record:modularDevices) { // Include a waiting battery so the operator can inspect its connection.
    if(!record.used || !record.enabled || record.family!=ModularDeviceFamily::JBD_BATTERY || !strcmp(record.id,"jbd")) continue; // Exclude removed, inactive and primary records.
    if (!firstPeer) output+=','; // Separate adjacent JSON objects.
    firstPeer=false; appendPack(record.id,record.address,false); // Only this address supplies its cell and heater readings.
  } // No fixed per-installation slots.
  output+="]}"; // End the battery group.
  output += String(",\"generator\":{\"installed\":") + (controllerConfig.generatorInstalled ? "true" : "false") + ",\"phase\":\"" + generatorPhaseText(generatorState.phase) + "\",\"command_on\":" + (generatorState.commandOn ? "true" : "false") +
      ",\"running_known\":" + (generatorState.runningKnown ? "true" : "false") + ",\"running\":" + (generatorState.running ? "true" : "false") +
      ",\"automatic_enabled\":" + (controllerConfig.generatorAutomaticEnabled ? "true" : "false") + ",\"fault\":" + (generatorState.fault ? "true" : "false") + ",\"ac_source_unavailable\":" + (generatorState.acSourceUnavailable ? "true" : "false") +
      ",\"runtime_s\":" + generatorState.runtimeMs / 1000UL + ",\"power_w\":" + (isfinite(generatorState.characterizedPowerW) ? String(generatorState.characterizedPowerW, 1) : String("null")) +
      ",\"fault_reset_ready\":" + (generatorResetReady ? "true" : "false") + ",\"fault_reset_reason\":\"" + jsonEscape(generatorResetReason) + "\"" + // Explain a stopped fault without requesting output.
      ",\"reason\":\"" + jsonEscape(generatorState.reason) + "\"}";
  output += ",\"natural_sources\":[";
  for (size_t index = 0; index < naturalSourceObservations.size(); ++index) {
    if (index) output += ',';
    const NaturalSourceObservation &observation = naturalSourceObservations[index];
    output += String("{\"source\":\"") + naturalSourceName(index) + "\",\"active\":" + (observation.active ? "true" : "false") +
        ",\"pending\":" + (observation.pending ? "true" : "false") + ",\"pre_w\":" + floatJson(observation.preNetSourceW, 1) +
        ",\"post_w\":" + floatJson(observation.postNetSourceW, 1) + ",\"delta_w\":" + floatJson(observation.deltaW, 1) +
        ",\"confidence\":" + floatJson(observation.confidence, 2) + ",\"quality\":\"" + qualityText(observation.quality) +
        "\",\"last_epoch\":" + String(observation.lastTestEpoch) + ",\"count\":" + String(observation.count) +
        ",\"result\":\"" + jsonEscape(observation.result) + "\"}";
  }
  output += "]";
  output += ",\"energy_counters\":" + countersJson();
  { // The worker may now own the mutable index while the web task holds controller state.
  HistoryStorageGuard historyView(0); // Never queue telemetry behind a long card read.
  const bool browserHistoryIndexReady = historyView.acquired() && std::any_of(trendFastHistoryReady.begin(), trendFastHistoryReady.end(), [&](const TrendFastHistoryReady &ready) { return ready.generation == solsticeLogStorage.historyGeneration() && ready.path == "/trends.csv"; }); // Compute the only History flag consumed before the first chart request.
  output += String(",\"history_cache_id\":\"") + firmwareBootIdentity() + ":" + String(solsticeLogStorage.historyGeneration()) + "\""; // Invalidate completed display caches when storage or the boot changes.
  if (compactOverview || !historyView.acquired()) output += String(",\"history_queries\":{\"browser_index_ready\":") + (browserHistoryIndexReady ? "true" : "false") + ",\"exact_pages\":true,\"daily_summary\":true,\"battery_days\":true,\"battery_week\":true,\"plot_summary\":true,\"plot_detail\":true,\"history_blocks\":1,\"state_intervals\":true,\"plot_days\":365,\"full_resolution_pairs\":" + String(TREND_FULL_RESOLUTION_MAX_METRICS) + "}"; // Preserve the prepared-index fast path without serializing worker counters.
  else { // Serialize the full timing and transport records only for engineering clients.
    output += String(",\"history_queries\":{\"count\":") + historyQueryCount +
        ",\"exact_pages\":true,\"daily_summary\":true,\"battery_days\":true,\"battery_week\":true,\"plot_summary\":true,\"plot_detail\":true,\"history_blocks\":1,\"state_intervals\":true,\"plot_days\":365,\"full_resolution_pairs\":" + String(TREND_FULL_RESOLUTION_MAX_METRICS) + ",\"browser_index_ready\":" + (browserHistoryIndexReady ? "true" : "false") + // Advertise only an active prefix prepared for the current storage generation.
        ",\"fast_failed_archive\":" + String(trendFailedArchive) + ",\"fast_failed_stage\":\"" + trendFailedStage + "\"" + // Explain archive failures independently from memory skips.
        ",\"block_pages\":"+String(preparedGraphPages)+",\"block_sources\":"+String(preparedGraphSources)+",\"block_bytes\":"+String(preparedGraphBytes)+ // Separate direct graph traffic from scanned rows.
        ",\"plot_prepared_rows\":"+String(plotPreparedRows)+",\"plot_live_samples\":"+String(plotLiveRows)+",\"plot_prepare_failures\":"+String(plotPreparationFailures)+ // Distinguish offline backfill, committed updates and skipped files.
        ",\"plot_failure_stage\":\""+plotFailureStage+"\",\"plot_failure_archive\":"+String(plotFailureArchive)+",\"plot_failure_offset\":"+String(plotFailureOffset)+ // Identify the actual recording and position of the last failed preparation.
        ",\"plot_read_busy\":"+String(plotReadBusy)+",\"plot_state_rejects\":"+String(plotStateRejects)+ // Separate card waits from incomplete transitions.
        ",\"plot_hours_eligible\":"+String(plotHoursEligible)+",\"plot_write_skipped\":"+String(plotWriteSkipped)+",\"plot_write_pauses\":"+String(plotWritePauses)+",\"plot_write_errors\":"+String(plotWriteFailures)+",\"plot_write_issue\":\""+plotWriteIssue+"\""+ // Identify publication failures independently of ordinary edge reads.
        ",\"plot_hours_hits\":"+String(plotHourHits)+",\"plot_hours_written\":"+String(plotHourWrites)+",\"plot_hours_misses\":"+String(plotHourMisses)+",\"plot_rows_reused\":"+String(plotHourRows)+",\"plot_write_budget\":"+String(plotWriteBudget)+ // Separate reuse from first-time preparation and raw reads.
        ",\"plot_index_files\":"+String(plotIndexFiles)+",\"plot_index_frames\":"+String(plotIndexFrames)+",\"plot_index_bytes\":"+String(plotIndexBytes)+",\"plot_scan_files\":"+String(plotScanFiles)+ // Distinguish selected compressed graph reads from unprepared files.
        ",\"fast_capacity_checks\":" + String(trendFastCapacityChecks.load(std::memory_order_relaxed)) + ",\"fast_capacity_check_us\":" + String(trendFastCapacityUs.load(std::memory_order_relaxed)) + ",\"fast_preparing\":" + (trendFastHistoryWriter.active ? "true" : "false") + ",\"fast_segments\":" + String(trendFastHistoryReady.size()) + ",\"fast_progress_bytes\":" + String(trendFastHistoryWriter.reader.logicalOffset) + ",\"fast_source_bytes\":" + String(trendFastHistoryWriter.reader.endBytes) + ",\"fast_stack_rejections\":" + String(trendFastStackRejects) + ",\"fast_preparation_failures\":" + String(trendFastPreparationFailures) + ",\"fast_directory_bytes\":" + String(trendFastDirectoryMemory) + ",\"fast_budget_skips\":" + String(trendFastBudgetSkips) + ",\"fast_bypassed_bytes\":" + String(static_cast<unsigned long long>(trendFastBypassedBytes)) + // Expose preparation progress and resource-related fallback causes.
        ",\"last_ms\":" + historyLastQueryMs + ",\"maximum_ms\":" + historyMaximumQueryMs +
        ",\"last_rows_scanned\":" + historyRowsScanned + ",\"last_points\":" + historyLastPoints +
        ",\"last_read_wait_us\":" + historyReadWaitUs + ",\"last_read_calls\":" + historyReadCalls +
        ",\"read_buffer_bytes\":" + String(historyReadBufferBytes) +
        ",\"read_buffer_dma\":" + (historyReadBufferDma ? "true" : "false") +
        ",\"read_direct\":" + (historyReadDirect ? "true" : "false") +
        ",\"cache_hit\":" + (historyCacheHit ? "true" : "false") +
        ",\"cache_bytes\":" + String(historyDeviceCache.used) +
        ",\"cache_ready\":" + (historyDeviceCache.ready ? "true" : "false") +
        ",\"week_positions_restored\":" + (batteryWeek.restored ? "true" : "false") + ",\"week_positions_verified\":" + (batteryWeek.verified ? "true" : "false") + // Distinguish startup retrieval from first publication.
        ",\"week_positions_ms\":" + String(batteryWeek.verifyMs) + // Measure source validation against the full weekly scan.
        ",\"calendar_hits\":" + String(closedBatteryCalendar.hits) + ",\"calendar_points\":" + String(closedBatteryCalendar.points) + // Count served ranges separately from their valid dates.
        ",\"calendar_prepare_ms\":" + String(closedBatteryCalendar.buildMs) + ",\"calendar_prepare_rows\":" + String(closedBatteryCalendar.rowsRead) + // Charge first preparation to the worker.
        ",\"week_request_direct\":" + (batteryWeek.requestDirect ? "true" : "false") + // Confirm the weekly chart skipped the scan queue.
        ",\"week_request_ms\":" + String(batteryWeek.requestMs) + ",\"week_request_rows\":" + String(batteryWeek.requestRows) + // Keep battery timing separate from other jobs.
        ",\"week_request_points\":" + String(batteryWeek.requestPoints) + ",\"week_request_reused\":" + (batteryWeek.requestReused ? "true" : "false") + // Show the actual foreground result.
        ",\"cache_tail_bytes\":" + String(historyCacheTailBytes) +
        ",\"last_serialize_ms\":" + historySerializeMs +
        ",\"last_open_calls\":" + historyFileOpenCalls + ",\"last_seek_calls\":" + historyFileSeekCalls +
        ",\"last_close_calls\":" + historyFileCloseCalls + ",\"last_metadata_us\":" + historyMetadataUs +
        ",\"last_service_us\":" + historyServiceUs + ",\"last_processing_us\":" + historyProcessingUs +
        ",\"worker_active\":" + (historyWorkerActive() ? "true" : "false") + ",\"worker_stack_free_bytes\":" + historyWorkerStackFree() + // Expose the actual History scheduling path and stack margin.
        ",\"last_service_gap_ms\":" + historyServiceGapMs + ",\"max_service_gap_ms\":" + historyMaximumServiceGapMs +
        ",\"index_hits\":" + historyIndexHits + ",\"index_misses\":" + historyIndexMisses +
        ",\"index_invalid\":" + historyIndexInvalid + ",\"index_files_skipped\":" + historyIndexFilesSkipped +
        ",\"index_blocks_matched\":" + historyIndexBlocksMatched +
        ",\"index_bytes_skipped\":" + static_cast<unsigned long long>(historyIndexBytesSkipped) +
        ",\"index_bytes_scanned\":" + static_cast<unsigned long long>(historyIndexBytesScanned) +
        ",\"index_backfill_files\":" + historyIndexBackfillFiles +
        ",\"index_backfill_blocks\":" + historyIndexBackfillBlocks +
        ",\"index_backfill_ms\":" + historyIndexBackfillMs +
        ",\"storage_lock_failures\":" + historyStorageLockFailures.load(std::memory_order_relaxed) +
        ",\"max_history_slice_us\":" + historyMaximumSliceUs +
        ",\"state_lock_wait_us\":" + historyStateLockWaitUs.load(std::memory_order_relaxed) + // Report the latest History worker state-lock wait.
        ",\"state_lock_max_wait_us\":" + historyMaximumStateLockWaitUs.load(std::memory_order_relaxed) + // Retain the largest worker wait seen since startup.
        ",\"state_lock_acquisitions\":" + historyStateLockAcquisitions.load(std::memory_order_relaxed) + // Count successful worker acquisitions.
        ",\"state_lock_timeouts\":" + historyStateLockTimeouts.load(std::memory_order_relaxed) + // Count worker attempts that timed out.
        ",\"active_lock_timeouts\":" + historyActiveLockTimeouts.load(std::memory_order_relaxed) + // Count waits that timed out while History work was pending.
        ",\"active_lock_max_wait_us\":" + historyActiveMaximumLockWaitUs.load(std::memory_order_relaxed) + // Report the largest active-job worker wait.
        ",\"control_lock_hold_us\":" + controlLockHoldUs.load(std::memory_order_relaxed) + // Report the most recent control-loop lock duration.
        ",\"control_lock_max_hold_us\":" + controlMaximumLockHoldUs.load(std::memory_order_relaxed) + // Retain the longest observed control-loop lock duration.
        ",\"charger_service_us\":" + chargerServiceUs.load(std::memory_order_relaxed) + // Report the latest synchronous charger-service duration.
        ",\"charger_service_max_us\":" + chargerMaximumServiceUs.load(std::memory_order_relaxed) + "}"; // Retain the longest charger-service duration.
  } // End detailed reader counters.
  } // Release the card before composing controller diagnostics.
  if (!compactOverview) { // Always include the contention evidence, even during a slow read.
    output += String(",\"control_scheduling\":{\"maximum_wait_us\":") + controlMaximumWaitUs.load(std::memory_order_relaxed) + // Time waiting for state, distinct from time spent servicing inputs.
        ",\"web_hold_us\":" + webMaxHoldUs + ",\"web_hold_at_ms\":" + webMaxHoldAtMs + ",\"web_route\":\"" + webLongestRoute + "\"" + // Exclude detached work from the longest web lock.
        ",\"dashboard_checks\":" + dashboardVerifyCount + ",\"dashboard_check_us\":" + dashboardMaxVerifyUs + ",\"passes_during_check\":" + dashboardVerifyPasses + // Show progress while verifying the longest signed chunk.
        ",\"longest_history_us\":" + historyLongestDetachedUs.load(std::memory_order_acquire) + ",\"passes_during_history\":" + historyConcurrentPasses.load(std::memory_order_relaxed) + "}"; // Show whether control actually progressed.
    output += String(",\"reset_reason\":{\"code\":") + static_cast<int>(esp_reset_reason()) +
        ",\"name\":\"" + resetReasonText(esp_reset_reason()) + "\"}";
    output += String(",\"web_stack_high_water_bytes\":") +
        (webServerTaskHandle ? uxTaskGetStackHighWaterMark(webServerTaskHandle) : 0);
    output += ",\"prostar_command_timing\":" + morningstarCommandTimingJson(false); // Show independently measured stop and start transport durations.
    output += ",\"tristar_command_timing\":" + morningstarCommandTimingJson(true); // Track TriStar delays independently of the ProStar stage read.
    output += ",\"morningstar_poll\":" + morningstarEthernetPollDiagnosticsJson(); // Expose detached charger-owner state and measured stack margin.
    ControlServiceSample longestPass, recentSlowPass; uint32_t slowPasses; // Capture the diagnostic records without holding the lock while building JSON.
    portENTER_CRITICAL(&controlTimingMux); // Synchronize with the control task publishing a completed pass.
    longestPass = slowestControlPass; recentSlowPass = latestSlowControlPass; slowPasses = slowControlPassCount; // Copy both timestamps and their matching service durations.
    portEXIT_CRITICAL(&controlTimingMux); // Release before formatting or allocating memory.
    auto passJson = [](const ControlServiceSample &sample) -> String { // Keep an unobserved pass distinct from a zero-time service.
      if (!sample.holdUs) return "null"; // No qualifying pass has been recorded this boot.
      return String("{\"service\":\"") + sample.service + "\",\"service_us\":" + sample.serviceUs + ",\"hold_us\":" + sample.holdUs + ",\"uptime_ms\":" + sample.uptimeMs + "}"; // Service names are fixed firmware literals.
    };
    output += String(",\"http_state_wait\":{\"last_ms\":") + webStateWaitMs + ",\"maximum_ms\":" + webLongestStateWaitMs + ",\"timeouts\":" + webStateTimeouts + "}"; // Show actual HTTP admission delay separately from charger and card activity.
    output += String(",\"control_timing\":{\"longest_pass\":") + passJson(longestPass) + ",\"latest_slow_pass\":" + passJson(recentSlowPass) + ",\"slow_pass_count\":" + slowPasses; // Report the bottleneck and total from the same pass.
    output += String(",\"trend_log\":") + trendWriterJson(); // Reuse the same counters for the storage-only query and public report.
    output += String(",\"energy_save\":{\"completed\":") + periodicWrites + ",\"capture_us\":" + periodicCaptureUs + ",\"card_write_us\":" + periodicStorageUs + ",\"control_passes_during_write\":" + periodicOtherPasses + ",\"foreground_logging_us\":" + periodicLogPassUs + ",\"lifetime_saved\":" + (periodicWrites ? (lastPeriodicLifetimeOk ? "true" : "false") : "null") + "}}"; // Expose the completed storage result and its measured effect on control.
    output += ",\"runtime_context\":" + runtimeDiagnosticsJson();
    output += ",\"usb_host\":" + usbHostStatusJson();
    output += ",\"jbd_connection\":" + jbdConnectionDiagnosticsJson();
    output += ",\"jbd_console\":" + jbdConsoleDiagnosticsJson(false);
    output += ",\"smartsolar_control\":" + smartSolar30ControlDiagnosticsJson();
  }
  output += ",\"storage_retention\":" + storageRetentionJson();
  output += ",\"solar_policy\":" + solarPolicyJson();
  output += ",\"charge_limit\":" + chargeCurrentLimitJson();
  output += ",\"line_charge\":" + lineChargeStatusJson(); // Use the same operating state for Overview and device pages.
  output += ",\"charge_voltage\":" + chargeVoltageStatusJson();
  output += ",\"inverter_remote\":" + inverterRemoteStatusJson();
  output += ",\"inverter_readings\":" + renogyInverterJson(!compactOverview); // Keep inverter measurements separate from contactor and remote state.
  output += ",\"daily_energy\":" + currentDailyJson();
  output += ",\"local_devices\":" + localDevicesJson();
  output += ",\"device_meters\":" + additionalShuntsJson();
  output += ",\"pzem_ac\":" + pzemAcMetersJson();
  output += ",\"pzem_dc\":" + pzemDcMetersJson();
  bool environmentConfigured = false; // Publish the optional environment contract as soon as a saved climate sensor exists.
  for (const ModularDeviceRecord &record : modularDevices) { // Inspect the authoritative registry before runtime polling has run.
    if (record.used && record.enabled && isEnvironmentFamily(record.family)) { environmentConfigured = true; break; } // A configured sensor is distinct from a fresh reading.
  } // End of enabled sensor lookup.
  if (environmentConfigured) { // Keep absent optional instruments off the normal snapshot while exposing newly saved sensors immediately.
    output += ",\"environment_sensors\":" + environmentSensorsJson(); // One fresh reading per configured unit.

  } // End optional environment data.
  output += ",\"thermostat\":" + thermostatStatusJson(); // Keep the thermostat reachable before either instrument is installed.
  output += ",\"modular_devices\":" + modularDevicesJson();
  output += ",\"controllers\":[";
  bool first = true;
  for (size_t i = 0; i < controllerCount; ++i) {
    const ControllerState &state = controllers[i];
    const ModularDeviceRecord *configuredRecord = findModularDevice(state.id);
    if (!configuredRecord || !configuredRecord->enabled) continue; // Removed or disabled hardware stays in settings and retained history, not the current live inventory.
    const bool fresh = state.lastSeenMs && millis() - state.lastSeenMs <= CONTROLLER_STALE_MS;
    ChargeStage reportedStage = state.stage; // Use ordinary telemetry when there is no newer paired control sample.
    int disconnectCoil = -1; // Leave the ProStar-specific latch unknown until its fresh readback is available.
    bool measuredChargingEnabled = false;
    uint16_t minimumCv=0, maximumCv=0;
    const bool hasVoltageRange = fresh && state.kind==ChargerKind::SMARTSOLAR30 && smartSolarProfileRange(state.id,minimumCv,maximumCv);
    const bool chargingModeKnown = state.kind==ChargerKind::SMARTSOLAR30 ? smartSolarChargingEnabledFor(state.id, measuredChargingEnabled) :
        state.kind==ChargerKind::TRISTAR60 ? additionalTriStarChargingEnabled(state.id,measuredChargingEnabled) :
        state.kind==ChargerKind::PROSTAR40 ? proStarChargeEnabled(state.id, measuredChargingEnabled, &reportedStage, &disconnectCoil) : // Resolve stage, switch and mode together.
        state.kind==ChargerKind::SUNSAVER_MPPT ? sunSaverMpptChargeEnabled(state.id,measuredChargingEnabled) : false;
    const bool observedStop = state.kind==ChargerKind::PROSTAR40 && fresh && proStarOutputStopped(state.id); // A fresh pair of measured disconnected samples describes the output, never the raw bit.
    const ModularDeviceRecord *device = configuredRecord; // Keep permission tied to the same record as this reading.
    const bool hardwareRegistered = device != nullptr; // Keep configured hardware identity separate from live response evidence.
    if (!first) output += ','; first = false;
    output += String("{\"id\":\"") + jsonEscape(state.id) + "\",\"name\":\"" + jsonEscape(state.name) + "\",\"kind\":\"" + controllerKindText(state.kind) +
        "\",\"health\":\"" + healthText(fresh ? state.health : state.lastSeenMs ? DeviceHealth::STALE : DeviceHealth::OFFLINE) + "\",\"fresh\":" + (fresh ? "true" : "false") +
        ",\"stage\":\"" + stageText(reportedStage) + "\",\"enabled\":" + (state.enabled ? "true" : "false") + ",\"hardware_registered\":" + (hardwareRegistered ? "true" : "false") +
        ",\"manual_stop_requested\":" + (device && device->controlMode < 0 ? "true" : "false") + // Report the operator hold independently of the live switch.
      ",\"telemetry_source\":\"" + jsonEscape(modularDeviceTelemetrySource(state.id)) +
        "\",\"control_online\":" + (state.controlOnline ? "true" : "false") + ",\"age_s\":" + (state.lastSeenMs ? String((millis() - state.lastSeenMs) / 1000UL) : String(-1)) +
        ",\"first_response_ms\":" + state.firstResponseMs + ",\"sample_recoveries\":" + state.sampleRecoveries +
        (state.kind == ChargerKind::PROSTAR40 ? String(",\"charge_disconnect_coil\":") + (disconnectCoil < 0 ? "null" : disconnectCoil ? "true" : "false") : String()) + // Expose contradictory or unavailable evidence to diagnostics.
        (state.kind == ChargerKind::PROSTAR40 ? String(",\"charge_stop_observed\":") + (observedStop ? "true" : "false") : String()) + // Expose measured output separately from the physical latch.
        ",\"charging_enabled\":" + (observedStop ? String("false") : chargingModeKnown ? String(measuredChargingEnabled ? "true" : "false") : String("null")) + // A witnessed stop is off even when the converter reports a clear bit.
        ",\"battery_voltage_v\":" + freshNumberJson(state.batteryVoltageV, CONTROLLER_STALE_MS) +
        ",\"absorption_setting_v\":" + (fresh ? freshNumberJson(state.absorptionSettingV, 90000UL) : String("null")) +
        ",\"float_setting_v\":" + (fresh ? freshNumberJson(state.floatSettingV, 90000UL) : String("null")) +
        (hasVoltageRange ? String(",\"voltage_setting_min_v\":")+String(minimumCv/100.0f,2)+",\"voltage_setting_max_v\":"+String(maximumCv/100.0f,2) : String()) +
        (state.kind==ChargerKind::SMARTSOLAR30 ? String(",\"charge_preset\":")+smartSolarPresetStatus(state.id) : String()) +
        ",\"pv_power_w\":" + freshNumberJson(state.pvPowerW, CONTROLLER_STALE_MS) +
        ",\"pv_voltage_v\":" + freshNumberJson(state.pvVoltageV, CONTROLLER_STALE_MS) + ",\"pv_current_a\":" + freshNumberJson(state.pvCurrentA, CONTROLLER_STALE_MS) +
        ",\"charge_current_a\":" + freshNumberJson(state.chargeCurrentA, CONTROLLER_STALE_MS) + ",\"charge_power_w\":" + freshNumberJson(state.chargePowerW, CONTROLLER_STALE_MS) +
        ",\"power_age_ms\":" + powerAge(state.chargePowerW.sampleMs,state.chargePowerW.fresh(CONTROLLER_STALE_MS)) + // A later control reply cannot make the solar reading younger.
        ",\"temperature_c\":" + freshNumberJson(state.controllerTemperatureC, CONTROLLER_STALE_MS) + ",\"yield_kwh\":" + freshNumberJson(state.dailyYieldKwh, CONTROLLER_STALE_MS) +
        ",\"fault_bits\":" + state.faultBits + ",\"alarm_bits\":" + state.alarmBits + '}';
  }
  output += "]";
  if (compactOverview) { // The normal UI has already received all its readings.
    output += "}"; // Close the root without generating radio, controller or memory diagnostics.
  } else { // Full API and operator diagnostic requests retain their previous response shape.
    output += ",\"diagnostics\":{\"free_heap\":" + String(ESP.getFreeHeap()) + ",\"minimum_free_heap\":" + String(ESP.getMinFreeHeap()) +
        ",\"flash_size\":" + String(ESP.getFlashChipSize()) + ",\"programming\":\"password-free local OTA; USB data interface reserved for host\",\"ble\":{\"scanning\":" + (bleScannerActive() ? "true" : "false") +
        ",\"advertisements_seen\":" + String(bleAdvertisementsSeen()) + ",\"last_advertisement_age_s\":" + String(bleLastAdvertisementAgeSeconds()) +
        ",\"victron_reception\":" + victronReceptionJson() + "},\"tristar\":" + triStarDiagnosticsJson() + "}}";
  }
  return output;
}

// Pack the browser's daily chart by column. A row with a different schema
// stays an object, so older cards and future measurement fields round-trip.
static String dailyChartColumns(const String &rows) {
  using Json = std::unique_ptr<cJSON,decltype(&cJSON_Delete)>;
  using Printed = std::unique_ptr<char,decltype(&cJSON_free)>;
  const char *cursor=rows.c_str(), *end=cursor+rows.length();
  if (cursor==end || *cursor++!='[') return {};
  String result;
  if (!result.reserve(rows.length()+128)) return {};
  std::vector<String> keys;
  while (cursor<end && *cursor!=']') {
    const char *next=nullptr;
    Json object(cJSON_ParseWithLengthOpts(cursor,end-cursor,&next,false),cJSON_Delete);
    if (!cJSON_IsObject(object.get()) || !object->child || !next || next<=cursor || next>=end) return {};
    if (keys.empty()) {
      Json header(cJSON_CreateArray(),cJSON_Delete);
      if (!header) return {};
      for (auto *item=object->child;item;item=item->next) {
        if (!item->string) return {};
        auto *key=cJSON_CreateString(item->string);
        if (!key) return {};
        cJSON_AddItemToArray(header.get(),key);
        keys.emplace_back(item->string);
      }
      Printed names(cJSON_PrintUnformatted(header.get()),cJSON_free);
      if (!names || !result.concat("{\"columns\":") || !result.concat(names.get()) || !result.concat(",\"rows\":[")) return {};
    } else if (!result.concat(',')) return {};
    size_t column=0;
    auto *item=object->child;
    while (item && column<keys.size() && item->string && keys[column]==item->string) { ++column; item=item->next; }
    if (item || column!=keys.size()) {
      if (!result.concat(cursor,next-cursor)) return {};
    } else {
      Json values(cJSON_CreateArray(),cJSON_Delete);
      if (!values) return {};
      while (object->child) cJSON_AddItemToArray(values.get(),cJSON_DetachItemViaPointer(object.get(),object->child));
      Printed text(cJSON_PrintUnformatted(values.get()),cJSON_free);
      if (!text || !result.concat(text.get())) return {};
    }
    cursor=next;
    if (*cursor==',') ++cursor;
    else if (*cursor!=']') return {};
  }
  if (cursor>=end || *cursor!=']' || end-cursor!=1 || keys.empty() || !result.concat("]}")) return {};
  return result;
}
