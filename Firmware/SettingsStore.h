#pragma once
// Startup migration, persisted operator choices and save results.
/* Preferences retain both board network paths and the installed device map. BLE MACs
 * and encrypted-advertisement keys pin Victron/JBD identity across arbitrary
 * disconnect/reconnect order. Secrets are never returned by the API. */
void loadConfiguration() {
  configurationLoadCompleted = false;
  controllerConfig.chargeCurrentLimit = ChargeCurrentLimitSettings{};
  controllerConfig.chargeVoltage = ChargeVoltageSettings{};
  controllerConfig.chargeVoltage.enabled = true; // Closed until the saved-settings namespace has been read.
  if (!preferences.begin(SETTINGS_NAMESPACE, true)) {
    chargeCurrentLimitRecordShapeValid = false;
    registryPersistenceSafe = false;
    logEvent("error", "configuration", "Settings storage could not be opened for reading; saved configuration was left unapplied");
    return;
  } // Prefer the current Solstice saved-settings area of onboard flash.
  chargeCurrentLimitRecordShapeValid = true;
  bool migratedLegacyNamespace = false; // Keep the one-time namespace migration decision explicit.
  const bool currentNamespacePresent = preferences.isKey("config_rev") || preferences.isKey("jbd_mac") ||
      preferences.isKey("pin_map") || preferences.isKey("chg_limit_v1") || preferences.isKey("dev_count"); // Recognize current settings even when only the charge-limit record or dynamic registry exists.
  preferences.end(); // Close the probe before opening either source namespace for the actual read.
  if (!currentNamespacePresent) { // Preserve settings from the retired namespace only when the current namespace is empty.
    if (!preferences.begin(LEGACY_SETTINGS_NAMESPACE, true)) {
      chargeCurrentLimitRecordShapeValid = false;
      registryPersistenceSafe = false;
      logEvent("error", "configuration", "Settings storage could not reopen the legacy namespace; saved configuration was left unapplied");
      return;
    } // Read the retired namespace as a compatibility migration source.
    migratedLegacyNamespace = preferences.isKey("jbd_mac") || preferences.isKey("pin_map") || preferences.isKey("shunt_mac"); // Require actual saved settings before copying defaults.
    if (!migratedLegacyNamespace) {
      preferences.end();
      if (!preferences.begin(SETTINGS_NAMESPACE, true)) {
        chargeCurrentLimitRecordShapeValid = false;
        registryPersistenceSafe = false;
        logEvent("error", "configuration", "Settings storage could not reopen the current namespace; saved configuration was left unapplied");
        return;
      }
    } // Use a clean current namespace when no legacy settings exist.
  } else { // Use the current namespace when it already contains a configuration.
    if (!preferences.begin(SETTINGS_NAMESPACE, true)) {
      chargeCurrentLimitRecordShapeValid = false;
      registryPersistenceSafe = false;
      logEvent("error", "configuration", "Settings storage could not reopen the current namespace; saved configuration was left unapplied");
      return;
    } // Reopen the current namespace for the actual read.
  }
  bool migratedSmartSolarKeys = false; // Keep the one-time SmartSolar30 key migration explicit without changing the live API contract.
  const bool interruptedWifiTrial = preferences.getBool("wifi_trial", false); // Recover an interrupted trial before joining any network.
  const uint8_t storedConfigRevision = preferences.getUChar("config_rev", 0); // Read the versioned configuration schema before applying migrations.
  const uint16_t storedWifiProfileRevision = preferences.getUShort("wifi_rev", 0); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.commissioned = preferences.getBool("commissioned", false); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.chargeVoltage = ChargeVoltageSettings{};
  if (preferences.isKey("chg_voltage_v1")) {
    auto &limits = controllerConfig.chargeVoltage;
    uint32_t stored[2]={0x80000000UL,0};
    const bool read=preferences.getBytesLength("chg_voltage_v1")==sizeof(stored) &&
        preferences.getBytes("chg_voltage_v1",stored,sizeof(stored))==sizeof(stored) &&
        (stored[1]>>16)==1;
    const uint32_t packed=read?stored[0]:0x80000000UL;
    limits.batteryMaxCv=read?static_cast<uint16_t>(stored[1]):0;
    limits.enabled = (packed & 0x80000000UL) != 0;
    limits.pauseCv = static_cast<uint16_t>((packed >> 16) & 0x7fff);
    limits.resumeCv = static_cast<uint16_t>(packed);
    if (!limits.valid()) {
      limits.enabled = true;
      logEvent("error", "configuration", "Stored charge voltages are invalid; charging is paused");
    }
  }
  if (preferences.isKey("chg_limit_v1")) {
    ChargeCurrentLimitPersistedRecordV1 persistedLimit{};
    if (preferences.getBytesLength("chg_limit_v1") != sizeof(persistedLimit) ||
        preferences.getBytes("chg_limit_v1", &persistedLimit, sizeof(persistedLimit)) != sizeof(persistedLimit) ||
        persistedLimit.schema != 1 || persistedLimit.configured > 1 || persistedLimit.overrideManual > 1) {
      chargeCurrentLimitRecordShapeValid = false;
      logEvent("warning", "configuration", "Saved charge-current limit record has an unknown or incomplete layout; it was not applied");
    } else {
      ChargeCurrentLimitSettings savedLimit{};
      savedLimit.configured = persistedLimit.configured != 0;
      savedLimit.overrideManual = persistedLimit.overrideManual != 0;
      memcpy(&savedLimit.ceilingA, persistedLimit.ceilingA, sizeof(savedLimit.ceilingA));
      memcpy(&savedLimit.recoveryA, persistedLimit.recoveryA, sizeof(savedLimit.recoveryA));
      memcpy(&savedLimit.minimumOffMs, persistedLimit.minimumOffMs, sizeof(savedLimit.minimumOffMs));
      if (savedLimit.valid()) controllerConfig.chargeCurrentLimit = savedLimit;
      else {
        chargeCurrentLimitRecordShapeValid = false;
        logEvent("warning", "configuration", "Saved charge-current limit values are invalid; the record was preserved and the limit remains disabled");
      }
    }
  }
  controllerConfig.loggingIntervalSeconds=constrain(preferences.getULong("log_interval",60),10UL,3600UL);
  controllerConfig.camperDcMode = preferences.getChar("camper_dc_mode", 0);
  controllerConfig.inverterManualMode = preferences.getChar("inv_manual", 0);
  controllerConfig.generatorManualMode = preferences.getChar("gen_manual", -1);
  if (controllerConfig.camperDcMode < -1 || controllerConfig.camperDcMode > 1) controllerConfig.camperDcMode = 0;
  if (controllerConfig.inverterManualMode < -1 || controllerConfig.inverterManualMode > 1) controllerConfig.inverterManualMode = 0;
  if (controllerConfig.generatorManualMode < -1 || controllerConfig.generatorManualMode > 1) controllerConfig.generatorManualMode = -1;
  controllerConfig.loggingReserveMiB=constrain(preferences.getULong("log_reserve",512),16UL,4096UL);
  controllerConfig.chargerServiceEnabled = preferences.getBool("charger_service", true); // Read the installed charger service enable setting.
  controllerConfig.TriStar60Enabled = preferences.getBool("TriStar60", true); // Keep TriStar60 control independent from ProStar40 and SmartSolar30.
  controllerConfig.ProStar40Enabled = preferences.getBool("ProStar40", true); // Keep ProStar40 enabled when its UMC-1 is present.
  preferences.getString("shunt_mac", controllerConfig.smartShuntMac, sizeof(controllerConfig.smartShuntMac)); // Read this saved setting, using the supplied default if it is absent.
  preferences.getString("shunt_key", controllerConfig.smartShuntKeyHex, sizeof(controllerConfig.smartShuntKeyHex)); // Read this saved setting, using the supplied default if it is absent.
  preferences.getString("jbd_mac", controllerConfig.jbdMac, sizeof(controllerConfig.jbdMac)); // Read this saved setting, using the supplied default if it is absent.
  if (preferences.isKey("jbd_hw")) preferences.getString("jbd_hw", controllerConfig.jbdHardwareId, sizeof(controllerConfig.jbdHardwareId)); // Restore the commissioned JBD hardware identity.
  if (preferences.isKey("jbd_sw")) controllerConfig.jbdSoftwareVersion = preferences.getUChar("jbd_sw", controllerConfig.jbdSoftwareVersion); // Restore the commissioned JBD software revision.
  if (storedWifiProfileRevision == WIFI_COMMISSIONING_PROFILE_REVISION) {
    preferences.getString("wifi_ssid", controllerConfig.wifiSsid, sizeof(controllerConfig.wifiSsid)); // Read this saved setting, using the supplied default if it is absent.
    preferences.getString("wifi_password", controllerConfig.wifiPassword, sizeof(controllerConfig.wifiPassword)); // Read this saved setting, using the supplied default if it is absent.
  }
  if (interruptedWifiTrial) {
    preferences.getString("wifi_prev_ssid", controllerConfig.wifiSsid, sizeof(controllerConfig.wifiSsid));
    preferences.getString("wifi_prev_pass", controllerConfig.wifiPassword, sizeof(controllerConfig.wifiPassword));
  }
  preferences.getString("solar_pair_pin", controllerConfig.SmartSolar30PairingPin, sizeof(controllerConfig.SmartSolar30PairingPin));
  for (size_t index = 0; index < SMARTSOLAR30_COUNT; ++index) {
    const String legacyPrefix = String("solar") + index; // Read the retired key only as a one-time migration source for existing owner settings.
    SmartSolar30PersistedRecord persisted{}; // Keep the canonical fields together under the bounded SmartSolar30 record key.
    const bool canonicalRecordPresent = preferences.getBytesLength("SmartSolar30") == sizeof(persisted); // Accept the canonical record only when its complete fixed layout is present.
    if (canonicalRecordPresent) { // Prefer the canonical record over retired individual keys.
      preferences.getBytes("SmartSolar30", &persisted, sizeof(persisted)); // Read the complete canonical identity record.
      strlcpy(controllerConfig.SmartSolar30Mac[index], persisted.SmartSolar30_bluetooth_address, sizeof(controllerConfig.SmartSolar30Mac[index])); // Restore the canonical Bluetooth address field.
      strlcpy(controllerConfig.SmartSolar30KeyHex[index], persisted.SmartSolar30_bluetooth_key, sizeof(controllerConfig.SmartSolar30KeyHex[index])); // Restore the canonical advertisement key field.
      strlcpy(controllerConfig.SmartSolar30VeSerial[index], persisted.SmartSolar30_ve_direct_serial, sizeof(controllerConfig.SmartSolar30VeSerial[index])); // Restore the canonical VE.Direct serial field.
    } else { // Preserve existing owner settings while migrating from the retired key layout.
      if (preferences.isKey((legacyPrefix + "_mac").c_str())) { preferences.getString((legacyPrefix + "_mac").c_str(), controllerConfig.SmartSolar30Mac[index], sizeof(controllerConfig.SmartSolar30Mac[index])); migratedSmartSolarKeys = true; } // Preserve an existing owner address during the one-time migration.
      if (preferences.isKey((legacyPrefix + "_key").c_str())) { preferences.getString((legacyPrefix + "_key").c_str(), controllerConfig.SmartSolar30KeyHex[index], sizeof(controllerConfig.SmartSolar30KeyHex[index])); migratedSmartSolarKeys = true; } // Preserve an existing owner key during the one-time migration.
      if (preferences.isKey((legacyPrefix + "_ser").c_str())) { preferences.getString((legacyPrefix + "_ser").c_str(), controllerConfig.SmartSolar30VeSerial[index], sizeof(controllerConfig.SmartSolar30VeSerial[index])); migratedSmartSolarKeys = true; } // Preserve an existing owner serial during the one-time migration.
    }
  }
  preferences.getString("TriStar60_ip", controllerConfig.TriStar60Ip, sizeof(controllerConfig.TriStar60Ip)); // Read only the independent TriStar60 address.
  controllerConfig.TriStar60Port = preferences.getUShort("TriStar60_port", 502); // Read the independent TriStar60 Modbus port.
  const bool migrateUsbIdentity = !preferences.isKey("ps_usb_id");
  const bool migrateUsbBaud = !preferences.isKey("ps_usb_baud");
  preferences.getString("ps_usb_id", controllerConfig.ProStar40UsbIdentity, sizeof(controllerConfig.ProStar40UsbIdentity));
  controllerConfig.ProStar40UsbBaud = preferences.getULong("ps_usb_baud", 9600);
  const bool samePinMap = storedConfigRevision >= 6 && preferences.getUInt("pin_map", 0) == PinMap::signature();
  for (uint8_t index = 0; index < 8; ++index) {
    const String key = String("ro") + String(index + 1) + "_name";
    preferences.getString(key.c_str(), controllerConfig.relayOutputNames[index], sizeof(controllerConfig.relayOutputNames[index]));
  }
  const bool finalIoSchema = storedConfigRevision >= CONFIG_SCHEMA_REVISION && samePinMap;
  if (finalIoSchema) {
    controllerConfig.inverterOutputChannel = preferences.getUChar("inverter_do", PinMap::INVERTER_REMOTE);
    controllerConfig.atsTransferAssistOutputChannel = preferences.getUChar("ats_assist_do", PinMap::ATS_B_TO_A_TRANSFER_ASSIST);
    controllerConfig.acChargerOutputChannel = preferences.getUChar("ac_charger_do", PinMap::AC_CHARGER_SSR_ENABLE);
    controllerConfig.camperDcMasterOutputChannel = preferences.getUChar("camper_dc_do", PinMap::CAMPER_DC_MASTER);
    controllerConfig.fanOutputChannel = preferences.getUChar("fan_do", PinMap::CABINET_FAN);
    controllerConfig.renogyOutputChannel = preferences.getUChar("renogy_do", PinMap::RENOGY_ENABLE);
    controllerConfig.generatorOutputChannel = preferences.getUChar("generator_do", PinMap::GENERATOR_START);
    controllerConfig.spareOutputChannel = preferences.getUChar("spare_do", PinMap::SPARE_OUTPUT);

    controllerConfig.aAcPresentInputChannel = preferences.getUChar("a_ac_di", PinMap::A_AC_PRESENT);
    controllerConfig.bAcPresentInputChannel = preferences.getUChar("b_ac_di", PinMap::B_AC_PRESENT);
    controllerConfig.atsPositionAInputChannel = preferences.getUChar("ats_pos_a_di", PinMap::ATS_POSITION_A);
    controllerConfig.atsPositionBInputChannel = preferences.getUChar("ats_pos_b_di", PinMap::ATS_POSITION_B);
    controllerConfig.atsUseOutputVoltageFeedback = preferences.getBool("ats_output_fb", false);
    controllerConfig.atsAutomaticAPriority = preferences.getBool("ats_a_priority", false);
    controllerConfig.camperAcPresentInputChannel = preferences.getUChar("camper_ac_di", 0);
    controllerConfig.camperAcPresentInputActiveLow = preferences.getBool("camper_ac_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.vehiclePowerAvailableInputChannel = preferences.getUChar("vehicle_di", PinMap::VEHICLE_POWER_AVAILABLE);
    controllerConfig.generatorRunningInputChannel = preferences.getUChar("generator_di", PinMap::GENERATOR_FEEDBACK);
    controllerConfig.spareInput1Channel = preferences.getUChar("spare_di1", PinMap::SPARE_INPUT_1);
    controllerConfig.spareInput2Channel = preferences.getUChar("spare_di2", PinMap::SPARE_INPUT_2);

    controllerConfig.aAcPresentInputActiveLow = preferences.getBool("a_ac_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.bAcPresentInputActiveLow = preferences.getBool("b_ac_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.atsPositionAInputActiveLow = preferences.getBool("ats_pos_a_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.atsPositionBInputActiveLow = preferences.getBool("ats_pos_b_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.vehiclePowerAvailableInputActiveLow = preferences.getBool("vehicle_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.generatorRunningInputActiveLow = preferences.getBool("generator_low", PinMap::INPUT_ACTIVE_LOW);

    controllerConfig.atsTransferAssistOutputActiveHigh = preferences.getBool("ats_assist_hi", PinMap::OUTPUT_ACTIVE_HIGH);
    controllerConfig.acChargerOutputActiveHigh = preferences.getBool("ac_charger_hi", PinMap::OUTPUT_ACTIVE_HIGH);
    controllerConfig.camperDcMasterOutputActiveHigh = preferences.getBool("camper_dc_hi", PinMap::OUTPUT_ACTIVE_HIGH);
    controllerConfig.fanOutputActiveHigh = preferences.getBool("fan_high", PinMap::OUTPUT_ACTIVE_HIGH);
    controllerConfig.generatorCommandActiveHigh = preferences.getBool("gen_active_hi", PinMap::OUTPUT_ACTIVE_HIGH);

    controllerConfig.atsNaturalTransferGraceMs = constrain(preferences.getULong("ats_grace_ms", 1000UL), 0UL, 30000UL);
    controllerConfig.atsTransferTimeoutMs = constrain(preferences.getULong("ats_timeout", 5000UL), 500UL, 30000UL);
  } else {
    // Schema 8 deliberately replaces the former ATO/two-contactor assignments.
    // Obsolete source-disable/contactors are never restored under renamed controls.
    // Unchanged device functions retain their commissioned electrical polarity.
    controllerConfig.aAcPresentInputActiveLow = preferences.getBool("inverter_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.bAcPresentInputActiveLow = preferences.getBool("line_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.vehiclePowerAvailableInputActiveLow = preferences.getBool("renogy_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.generatorRunningInputActiveLow = preferences.getBool("generator_low", PinMap::INPUT_ACTIVE_LOW);
    controllerConfig.fanOutputActiveHigh = preferences.getBool("fan_high", PinMap::OUTPUT_ACTIVE_HIGH);
    controllerConfig.generatorCommandActiveHigh = preferences.getBool("gen_active_hi", PinMap::OUTPUT_ACTIVE_HIGH);
    compactSeedIoMap();
  }
  controllerConfig.automationOutputsActiveHigh = preferences.getBool("auto_high", PinMap::OUTPUT_ACTIVE_HIGH);
  const uint8_t storedMode = preferences.getUChar("mode", preferences.getBool("storage", false) ? static_cast<uint8_t>(OperatingMode::STORAGE) : static_cast<uint8_t>(OperatingMode::ACTIVE)); // Migrate the former storage switch into the common mode policy.
  controllerConfig.criticalLoadShedSocPct = constrain(preferences.getFloat("load_shed_soc", 5.0f), 0.0f, 95.0f);
  controllerConfig.criticalLoadRestoreSocPct = constrain(preferences.getFloat("load_rec_soc", 15.0f), controllerConfig.criticalLoadShedSocPct + 1.0f, 100.0f);
  if (preferences.isKey("inv_soc_v1")) {
    InverterSocSettings saved;
    if (preferences.getBytesLength("inv_soc_v1") == sizeof(saved) &&
        preferences.getBytes("inv_soc_v1", &saved, sizeof(saved)) == sizeof(saved) && saved.valid()) {
      controllerConfig.inverterSoc = saved;
    } else {
      controllerConfig.inverterSoc.cutoffPct = NAN;
      controllerConfig.inverterSoc.restartPct = NAN;
      controllerConfig.inverterSoc.reservePct = NAN;
      logEvent("warning", "settings", "Inverter SOC settings are invalid; explicit repair is required");
    }
  }
  const uint8_t inverterRemoteMode = preferences.getUChar("inv_remote_mode", static_cast<uint8_t>(InverterRemoteMode::UNCONFIGURED)); // Import legacy settings only during the existing migration.
  InverterRemoteSettings remoteSettings{}; // Defaults keep an absent, invalid or formerly inactive remote off.
  if (samePinMap && preferences.getBool("inv_remote_ok", false) && inverterRemoteMode <= static_cast<uint8_t>(InverterRemoteMode::PULSE_TOGGLE)) { // Respect the old activation state on legacy NVS.
    remoteSettings.mode = static_cast<InverterRemoteMode>(inverterRemoteMode); // Restore the selected electrical behavior.
    remoteSettings.automaticSocEnabled = preferences.getBool("inv_auto_soc", false); // Restore the saved ownership.
    remoteSettings.pulseDurationMs = preferences.getUInt("inv_pulse_ms", 0); // Recover the configured push-button duration.
    remoteSettings.feedbackTimeoutMs = preferences.getUInt("inv_feedback_ms", 0); // Recover the startup timeout without a guessed default.
    if (!remoteSettings.valid()) { remoteSettings = InverterRemoteSettings{}; logEvent("warning", "settings", "Choose a valid inverter switch type and startup time."); } // Do not drive an invalid interface.
  } // End legacy switch import.
  controllerConfig.inverterRemote = remoteSettings; // Install the recovered state as one unit.
  controllerConfig.operatingMode = storedMode == 2 ? OperatingMode::STORAGE :
      storedMode <= static_cast<uint8_t>(OperatingMode::STORAGE) ? static_cast<OperatingMode>(storedMode) : OperatingMode::ACTIVE; // Migrate the retired storage variant to Storage, never to camping loads ON.
  controllerConfig.activeSocTargetPct = preferences.getFloat("active_soc", 100.0f); // Read the explicit ACTIVE-mode charge target.
  controllerConfig.storageSocLowPct = preferences.getFloat("soc_low", 55.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.storageSocHighPct = preferences.getFloat("soc_high", 75.0f); // Read this saved setting, using the supplied default if it is absent.
  const bool migrateBalancePolicy = !preferences.isKey("bal_start_mv") || !preferences.isKey("bal_clear_mv") || !preferences.isKey("bal_delay_s");
  controllerConfig.balanceStartMv = preferences.getUInt("bal_start_mv", 15);
  controllerConfig.balanceClearMv = preferences.getUInt("bal_clear_mv", 5);
  controllerConfig.balanceDelaySeconds = preferences.getUInt("bal_delay_s", 60);
  if (!validBalanceChargeSettings(controllerConfig.balanceStartMv, controllerConfig.balanceClearMv, controllerConfig.balanceDelaySeconds)) {
    controllerConfig.balanceStartMv = 15; controllerConfig.balanceClearMv = 5; controllerConfig.balanceDelaySeconds = 60;
    Serial.println("[settings] Invalid saved balance policy; using previous 15/5 mV, 60 second policy");
  }
  controllerConfig.storageSocCeilingPct = preferences.getFloat("soc_ceil", 80.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.surplusHeatingMinimumW = preferences.getFloat("surp_min_w", 250.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.surplusHeatingEstimatedW = preferences.getFloat("surp_w", 0.0f); // Keep the water-heater counter unclaimed until its actual load is known.
  controllerConfig.surplusHeatingBatteryAssist = preferences.getBool("surp_assist", false); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.surplusHeatingMinimumSocPct = preferences.getFloat("surplus_min_soc", 60.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.surplusHeatingMaximumBatteryC = preferences.getFloat("surp_max_c", 38.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.batteryHeaterControlEnabled = preferences.getBool("heater_control", true); // Read this saved setting, using the supplied default if it is absent.
  const uint8_t storedHeaterMode = preferences.getUChar("heater_mode", static_cast<uint8_t>(BatteryHeaterMode::AUTOMATIC)); // Read the persisted production heater mode.
  controllerConfig.batteryHeaterMode = storedHeaterMode <= static_cast<uint8_t>(BatteryHeaterMode::ON) ? static_cast<BatteryHeaterMode>(storedHeaterMode) : BatteryHeaterMode::AUTOMATIC; // Migrate invalid values safely.
  controllerConfig.batteryHeaterStartC = preferences.getFloat("heater_start_c", 5.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.batteryHeaterStopC = preferences.getFloat("heater_stop_c", 10.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.batteryHeaterTargetC = preferences.getFloat("heater_target_c", controllerConfig.batteryHeaterStopC); // Migrate the actual saved automatic cutoff on older installations.
  controllerConfig.batteryHeaterMaximumC = preferences.getFloat("heater_max_c", 35.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.batteryHeaterEstimatedW = preferences.getFloat("heater_w", 108.0f); // Read this saved setting, using the supplied default if it is absent.
  preferences.getString("inv_mac", controllerConfig.inverterShuntMac, sizeof(controllerConfig.inverterShuntMac)); // Read the optional second SmartShunt identity.
  preferences.getString("inv_key", controllerConfig.inverterShuntKeyHex, sizeof(controllerConfig.inverterShuntKeyHex)); // Read the optional second SmartShunt key.
  controllerConfig.inverterShuntEnabled = preferences.getBool("inv_enabled", false); // Read the optional second SmartShunt role.
  const bool migrateGeneratorPresence = !preferences.isKey("gen_installed");
  controllerConfig.generatorInstalled = preferences.getBool("gen_installed", false);
  controllerConfig.generatorAutomaticEnabled = preferences.getBool("generator_auto", false); // Read generator automatic policy.
  controllerConfig.generatorSocConfigured = preferences.getBool("gen_soc_set", false);
  controllerConfig.generatorStartSocPct = preferences.getFloat("gen_soc_start", NAN);
  controllerConfig.generatorRecoverySocPct = preferences.getFloat("gen_soc_recover", NAN);
  controllerConfig.generatorInterface = preferences.getUChar("gen_iface", static_cast<uint8_t>(GeneratorInterface::CONTACT)) <= static_cast<uint8_t>(GeneratorInterface::LATCHED) ? static_cast<GeneratorInterface>(preferences.getUChar("gen_iface", static_cast<uint8_t>(GeneratorInterface::CONTACT))) : GeneratorInterface::CONTACT; // Read the configurable remote-start interface.
  controllerConfig.generatorCommandActiveHigh = preferences.getBool("gen_active_hi", true); // Read generator command polarity.
  controllerConfig.generatorStartTimeoutMs = preferences.getULong("gen_start_ms", 60000UL); // Read generator start timeout.
  controllerConfig.generatorStopTimeoutMs = preferences.getULong("gen_stop_ms", 30000UL); // Read generator stop timeout.
  controllerConfig.generatorWarmupMs = preferences.getULong("gen_warmup", 60000UL); // Read generator warm-up time.
  controllerConfig.generatorCooldownMs = preferences.getULong("gen_cool", 180000UL); // Read generator cool-down time.
  controllerConfig.generatorMinimumRuntimeMs = preferences.getULong("gen_min_run", 600000UL); // Read generator minimum runtime.
  controllerConfig.generatorMinimumOffMs = preferences.getULong("gen_min_off", 300000UL); // Read generator minimum off time.
  controllerConfig.generatorRestartLockoutMs = preferences.getULong("gen_lockout", 600000UL); // Read generator restart lockout.
  controllerConfig.fanOnC = preferences.getFloat("fan_on", 45.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.fanOffC = preferences.getFloat("fan_off", 38.0f); // Read this saved setting, using the supplied default if it is absent.
  controllerConfig.activeSocTargetPct = constrain(controllerConfig.activeSocTargetPct, 50.0f, 100.0f); // Keep an invalid persisted ACTIVE target within the usable SOC range.
  controllerConfig.storageSocLowPct = constrain(controllerConfig.storageSocLowPct, 20.0f, 90.0f); // Keep an invalid persisted storage floor safe.
  controllerConfig.storageSocHighPct = constrain(controllerConfig.storageSocHighPct, controllerConfig.storageSocLowPct + 5.0f, 95.0f); // Preserve the configured storage band.
  controllerConfig.storageSocCeilingPct = constrain(controllerConfig.storageSocCeilingPct, controllerConfig.storageSocHighPct + 2.0f, 99.0f); // Preserve the configured storage ceiling.
  // Preserve zero as an explicit None selection. Invalid saved maps remain
  // visible for correction and are blocked by the common output write gate.
  loadModularDevices(); // Restore optional hardware registrations before closing the settings namespace.
  // A blank registry stays empty until the owner adds equipment, even when a board channel has a default function.
  if (migrateUsbIdentity) {
    const ModularDeviceRecord *usb = findModularDevice("ProStar40");
    if (usb && usb->used && !strcmp(usb->type, "ProStar40") && usb->transport == ModularDeviceTransport::USB)
      strlcpy(controllerConfig.ProStar40UsbIdentity, usb->address, sizeof(controllerConfig.ProStar40UsbIdentity));
  }
  if (migrateGeneratorPresence) {
    const ModularDeviceRecord *generator = findModularDevice("generator");
    controllerConfig.generatorInstalled = generator && generator->used && generator->enabled &&
        generator->family == ModularDeviceFamily::LOCAL_IO && !strcmp(generator->type, "Generator");
  }
  // Saved commissioned transport fields remain authoritative during this adapter migration.
  const uint16_t persistedRegistryCount = preferences.getUShort("dev_count", 0);
  const bool restoredMissingLocalRecords = restoreMissingPersistedLocalRecords(persistedRegistryCount);
  if (!finalIoSchema) {
    const ModularDeviceRecord *charger = findModularDevice("ac_charger");
    unsigned input = 0, output = 0, low = 0, high = 0;
    if (charger && sscanf(charger->serial, "%u,%u,%u,%u", &input, &output, &low, &high) == 4 && high <= 1)
      controllerConfig.acChargerOutputActiveHigh = high != 0;
  }
  const bool compactedSeedIoMap = !finalIoSchema ? compactSeedIoMap() : false; // Remap loaded records, including disabled records, exactly once on migration.
  const size_t registryCountBeforeImport = modularDevices.size();
  const bool migratedCommissionedPresentation = synchronizeCommissionedDeviceRecords();
  const bool importedCommissionedDevices = modularDevices.size() != registryCountBeforeImport;
  if (preferences.isKey("inv_feedback")) controllerConfig.inverterFeedbackEnabled = preferences.getBool("inv_feedback", controllerConfig.inverterFeedbackEnabled); // Restore the saved inverter feedback selection after legacy wiring migration.
  if (preferences.isKey("gen_feedback")) controllerConfig.generatorFeedbackEnabled = preferences.getBool("gen_feedback", controllerConfig.generatorFeedbackEnabled); // Restore the saved generator feedback selection without inferring it from the input channel.
  preferences.end(); // Close the saved-settings area after this read or write.
  configurationLoadCompleted = true;
  // Retired mode keys must be removed through a writable handle, never the
  // read-only configuration reader. Leave every other setting untouched.
  if (!settingsStartupRecoveryHold) { // Preserve all legacy settings while an explicit SD migration captures them.
  Preferences retiredSettings;
  if (retiredSettings.begin(SETTINGS_NAMESPACE, false)) {
    for (const char *retiredKey : {"winter_set", "winter_low", "winter_high", "winter_min_c"}) {
      if (retiredSettings.isKey(retiredKey) && !retiredSettings.remove(retiredKey))
        logEvent("warning", "configuration", String("Retired mode setting could not be removed: ") + retiredKey);
    }
    retiredSettings.end();
  } else {
    logEvent("warning", "configuration", "Retired mode settings cleanup could not open storage");
  }
  if (storedWifiProfileRevision != WIFI_COMMISSIONING_PROFILE_REVISION) persistCommissioningWifiProfile();
  if (interruptedWifiTrial) {
    if (persistCommissioningWifiProfile()) clearWifiProfileTrialJournal(); // A reboot during an unconfirmed trial restores the previous profile.
    strlcpy(wifiDiagnostics.profileChange, "restored-after-reboot", sizeof(wifiDiagnostics.profileChange));
    logEvent("warning", "wifi", "Interrupted network change recovered the previous saved profile");
  }
  }
  rebuildControllerInventory(); // Apply saved optional enablement while preserving explicit offline state before the control engine starts.
  if (!settingsStartupRecoveryHold && (migrateUsbIdentity || migrateUsbBaud || migrateGeneratorPresence || migrateBalancePolicy || importedCommissionedDevices || migratedCommissionedPresentation || restoredMissingLocalRecords || compactedSeedIoMap || migratedLegacyNamespace || migratedSmartSolarKeys || registrySchemaMigrationNeeded || storedConfigRevision != CONFIG_SCHEMA_REVISION || storedWifiProfileRevision != WIFI_COMMISSIONING_PROFILE_REVISION || !samePinMap)) { // Do not write legacy settings while the card migration is being prepared.
    if (saveConfiguration()) registrySchemaMigrationNeeded = false; // Retire the in-memory migration request only after checked persistence succeeds.
  }
}

bool persistOperatingMode(OperatingMode mode, String &error) {
  if (settingsHasUnifiedGeneration()) return saveUnifiedControlSetting(0, static_cast<int>(mode), error); // Save the selected mode through the complete card settings file.
  nvs_handle_t handle;
  esp_err_t status = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
  if (status != ESP_OK) {
    error = String("Mode could not be saved: ") + esp_err_to_name(status);
    return false;
  }
  const bool selectStorage = StorageEntry::starts(controllerConfig.operatingMode, mode); // Reset only on entry in the legacy store.
  const uint8_t inverterAuto = StorageEntry::autoInverter(controllerConfig) ? 1 : 0; // Persist the same interface decision as the SD file.
  // Cancel the previous Overview override as part of the checked mode save.
  // No raw-output override or wiring/configured-device field is changed here.
  if (selectStorage) status = nvs_set_i8(handle, "inv_manual", 0);
  if (selectStorage && status == ESP_OK) status = nvs_set_i8(handle, "camper_dc_mode", 0);
  if (selectStorage && status == ESP_OK) status = nvs_set_u8(handle, "inv_auto_soc", inverterAuto);
  if (status == ESP_OK) status = nvs_set_u8(handle, "mode", static_cast<uint8_t>(mode));
  if (status == ESP_OK) status = nvs_commit(handle);
  uint8_t readback = 255;
  uint8_t autoReadback = 255;
  int8_t manualReadback = 127;
  int8_t camperReadback = 127;
  if (status == ESP_OK) status = nvs_get_u8(handle, "mode", &readback);
  if (selectStorage && status == ESP_OK) status = nvs_get_u8(handle, "inv_auto_soc", &autoReadback);
  if (selectStorage && status == ESP_OK) status = nvs_get_i8(handle, "inv_manual", &manualReadback);
  if (selectStorage && status == ESP_OK) status = nvs_get_i8(handle, "camper_dc_mode", &camperReadback);
  nvs_close(handle);
  if (status != ESP_OK || readback != static_cast<uint8_t>(mode) ||
      (selectStorage && (autoReadback != inverterAuto || manualReadback != 0 || camperReadback != 0))) {
    error = String("Mode save was not verified: ") +
        (status == ESP_OK ? "readback mismatch" : esp_err_to_name(status));
    return false;
  }
  return true;
}

bool persistGeneratorAutomatic(bool enabled, String &error) {
  if (settingsHasUnifiedGeneration()) return saveUnifiedControlSetting(1, enabled ? 1 : 0, error); // Save generator Auto through the complete card settings file.
  nvs_handle_t handle;
  esp_err_t status = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
  if (status != ESP_OK) {
    error = String("Generator Auto could not be saved: ") + esp_err_to_name(status);
    return false;
  }
  status = nvs_set_u8(handle, "generator_auto", enabled ? 1 : 0);
  if (status == ESP_OK) status = nvs_commit(handle);
  uint8_t readback = 255;
  if (status == ESP_OK) status = nvs_get_u8(handle, "generator_auto", &readback);
  nvs_close(handle);
  if (status != ESP_OK || readback != (enabled ? 1 : 0)) {
    error = String("Generator Auto save was not verified: ") +
        (status == ESP_OK ? "readback mismatch" : esp_err_to_name(status));
    return false;
  }
  return true;
}

bool persistInverterRemoteAutomatic(bool enabled, String &error) {
  if (settingsHasUnifiedGeneration()) return saveUnifiedControlSetting(2, enabled ? 1 : 0, error); // Save inverter Auto through the complete card settings file.
  nvs_handle_t handle;
  esp_err_t status = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
  if (status != ESP_OK) {
    error = String("Inverter automatic policy could not be saved: ") + esp_err_to_name(status);
    return false;
  }
  status = nvs_set_u8(handle, "inv_auto_soc", enabled ? 1 : 0);
  if (status == ESP_OK) status = nvs_commit(handle);
  uint8_t readback = 255;
  if (status == ESP_OK) status = nvs_get_u8(handle, "inv_auto_soc", &readback);
  nvs_close(handle);
  if (status != ESP_OK || readback != (enabled ? 1 : 0)) {
    error = String("Inverter automatic policy save was not verified: ") +
        (status == ESP_OK ? "readback mismatch" : esp_err_to_name(status));
    return false;
  }
  return true;
}

bool saveConfiguration() {
  configurationSaveAttempted = true; configurationSaveFailure = ""; // Reset the previous result for this shared save.
  if (!configurationLoadCompleted) {
    registryLastWriteOk = false;
    configurationSaveFailure = "Saved configuration was not loaded successfully."; // Do not write an unverified configuration.
    logEvent("warning", "configuration", configurationSaveFailure);
    return false;
  }
  if (settingsHasUnifiedGeneration()) { String error; const bool saved = saveUnifiedSettingsFromCurrentTask(error); registryLastWriteOk = saved; if (!saved) { configurationSaveFailure = error.length() ? error : "Card settings could not be confirmed."; logEvent("warning", "configuration", configurationSaveFailure); } else configurationSaveFailure = ""; return saved; } // Route every ordinary settings and registry save through the single card file after migration.
  if (!preferences.begin(SETTINGS_NAMESPACE, false)) {
    registryLastWriteOk = false;
    configurationSaveFailure = "Internal settings storage could not be opened."; // Keep the reason available to the calling API.
    logEvent("warning", "configuration", configurationSaveFailure);
    return false;
  }
  bool settingsSaved = true; // Open the current Solstice saved-settings area of onboard flash.
  // Owner-approved migration must retain a verified recovery copy before any
  // saved settings change. A missing card postpones migration, not operation.
  if (registryPersistenceSafe) {
    const uint16_t savedCount=preferences.getUShort("dev_count",4);
    bool legacyRecords=false;
    for (uint16_t i=0;i<savedCount && !legacyRecords;++i) {
      const String key=String("mod_")+i;
      const size_t length=preferences.getBytesLength(key.c_str());
      uint8_t bytes[sizeof(ModularDevicePersistedRecord)]{};
      if (length && length<=sizeof(bytes) && preferences.getBytes(key.c_str(),bytes,length)==length)
        legacyRecords=bytes[0]==1 || bytes[0]==2;
    }
    String backupError;
    if (legacyRecords && !backupConfigurationBeforeCompactMigration(backupError)) {
      registryLastWriteOk=false; preferences.end();
      configurationSaveFailure = String("Compact migration paused: ") + backupError; // Preserve the verified backup prerequisite.
      logEvent("error","configuration",configurationSaveFailure);
      return false;
    }
  }
  auto persistIoChannel = [&](const char *key, uint8_t value) {
    return preferences.putUChar(key, value) == sizeof(value) &&
        preferences.isKey(key) && preferences.getUChar(key, UINT8_MAX) == value;
  };
  auto persistIoBoolean = [&](const char *key, bool value) {
    return preferences.putBool(key, value) == sizeof(value) &&
        preferences.isKey(key) && preferences.getBool(key, !value) == value;
  };
  settingsSaved = (preferences.putUInt("pin_map", PinMap::signature()) == sizeof(uint32_t)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putBool("commissioned", controllerConfig.commissioned) == sizeof(bool)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putULong("log_interval",controllerConfig.loggingIntervalSeconds) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putULong("log_reserve",controllerConfig.loggingReserveMiB) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putBool("charger_service", controllerConfig.chargerServiceEnabled) == sizeof(bool)) && settingsSaved; // Persist the installed charger service enable setting.
  settingsSaved = (preferences.putBool("TriStar60", controllerConfig.TriStar60Enabled) == sizeof(bool)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putBool("ProStar40", controllerConfig.ProStar40Enabled) == sizeof(bool)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("shunt_mac", controllerConfig.smartShuntMac) == strlen(controllerConfig.smartShuntMac) &&
      preferences.isKey("shunt_mac") && preferences.getString("shunt_mac", "") == controllerConfig.smartShuntMac) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("shunt_key", controllerConfig.smartShuntKeyHex) == strlen(controllerConfig.smartShuntKeyHex) &&
      preferences.isKey("shunt_key") && preferences.getString("shunt_key", "") == controllerConfig.smartShuntKeyHex) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("jbd_mac", controllerConfig.jbdMac) == strlen(controllerConfig.jbdMac) &&
      preferences.isKey("jbd_mac") && preferences.getString("jbd_mac", "") == controllerConfig.jbdMac) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("jbd_hw", controllerConfig.jbdHardwareId) == strlen(controllerConfig.jbdHardwareId) &&
      preferences.isKey("jbd_hw") && preferences.getString("jbd_hw", "") == controllerConfig.jbdHardwareId) && settingsSaved; // Persist the commissioned JBD hardware identity.
  settingsSaved = (preferences.putUChar("jbd_sw", controllerConfig.jbdSoftwareVersion) == sizeof(uint8_t)) && settingsSaved; // Persist the commissioned JBD software revision.
  settingsSaved = (preferences.putString("wifi_ssid", controllerConfig.wifiSsid) == strlen(controllerConfig.wifiSsid) &&
      preferences.isKey("wifi_ssid") && preferences.getString("wifi_ssid", "") == controllerConfig.wifiSsid) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("wifi_password", controllerConfig.wifiPassword) == strlen(controllerConfig.wifiPassword) &&
      preferences.isKey("wifi_password") && preferences.getString("wifi_password", "") == controllerConfig.wifiPassword) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("solar_pair_pin", controllerConfig.SmartSolar30PairingPin) == strlen(controllerConfig.SmartSolar30PairingPin) &&
      preferences.isKey("solar_pair_pin") && preferences.getString("solar_pair_pin", "") == controllerConfig.SmartSolar30PairingPin) && settingsSaved; // Preserve the private pairing credential without changing the existing device record.
  settingsSaved = (preferences.putUInt("bal_start_mv", controllerConfig.balanceStartMv) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putUInt("bal_clear_mv", controllerConfig.balanceClearMv) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putUInt("bal_delay_s", controllerConfig.balanceDelaySeconds) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putUShort("wifi_rev", WIFI_COMMISSIONING_PROFILE_REVISION) == sizeof(uint16_t)) && settingsSaved; // Persist this setting so it survives a reboot.
  for (size_t index = 0; index < SMARTSOLAR30_COUNT; ++index) {
    SmartSolar30PersistedRecord persisted{}; // Keep the canonical field names together under the bounded SmartSolar30 record key.
    strlcpy(persisted.SmartSolar30_bluetooth_address, controllerConfig.SmartSolar30Mac[index], sizeof(persisted.SmartSolar30_bluetooth_address)); // Copy the canonical Bluetooth address into the persisted record.
    strlcpy(persisted.SmartSolar30_bluetooth_key, controllerConfig.SmartSolar30KeyHex[index], sizeof(persisted.SmartSolar30_bluetooth_key)); // Copy the canonical advertisement key into the persisted record.
    strlcpy(persisted.SmartSolar30_ve_direct_serial, controllerConfig.SmartSolar30VeSerial[index], sizeof(persisted.SmartSolar30_ve_direct_serial)); // Copy the canonical VE.Direct serial into the persisted record.
    settingsSaved = (preferences.putBytes("SmartSolar30", &persisted, sizeof(persisted)) == sizeof(persisted)) && settingsSaved; // Persist one bounded canonical record under the exact device identity.
  }
  settingsSaved = (preferences.putString("TriStar60_ip", controllerConfig.TriStar60Ip) == strlen(controllerConfig.TriStar60Ip) &&
      preferences.isKey("TriStar60_ip") && preferences.getString("TriStar60_ip", "") == controllerConfig.TriStar60Ip) && settingsSaved; // Persist the independent TriStar60 address.
  settingsSaved = (preferences.putUShort("TriStar60_port", controllerConfig.TriStar60Port) == sizeof(uint16_t)) && settingsSaved; // Persist the independent TriStar60 Modbus port.
  settingsSaved = (preferences.putString("ps_usb_id", controllerConfig.ProStar40UsbIdentity) == strlen(controllerConfig.ProStar40UsbIdentity) &&
      preferences.isKey("ps_usb_id") && preferences.getString("ps_usb_id", "") == controllerConfig.ProStar40UsbIdentity) && settingsSaved;
  settingsSaved = (preferences.putULong("ps_usb_baud", controllerConfig.ProStar40UsbBaud) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = persistIoChannel("inverter_do", controllerConfig.inverterOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("ats_assist_do", controllerConfig.atsTransferAssistOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("ac_charger_do", controllerConfig.acChargerOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("camper_dc_do", controllerConfig.camperDcMasterOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("fan_do", controllerConfig.fanOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("renogy_do", controllerConfig.renogyOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("generator_do", controllerConfig.generatorOutputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("spare_do", controllerConfig.spareOutputChannel) && settingsSaved;

  settingsSaved = persistIoChannel("a_ac_di", controllerConfig.aAcPresentInputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("b_ac_di", controllerConfig.bAcPresentInputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("ats_pos_a_di", controllerConfig.atsPositionAInputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("ats_pos_b_di", controllerConfig.atsPositionBInputChannel) && settingsSaved;
  settingsSaved = persistIoBoolean("ats_output_fb", controllerConfig.atsUseOutputVoltageFeedback) && settingsSaved;
  settingsSaved = persistIoBoolean("ats_a_priority", controllerConfig.atsAutomaticAPriority) && settingsSaved;
  settingsSaved = persistIoChannel("camper_ac_di", controllerConfig.camperAcPresentInputChannel) && settingsSaved;
  settingsSaved = persistIoBoolean("camper_ac_low", controllerConfig.camperAcPresentInputActiveLow) && settingsSaved;
  settingsSaved = persistIoChannel("vehicle_di", controllerConfig.vehiclePowerAvailableInputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("generator_di", controllerConfig.generatorRunningInputChannel) && settingsSaved;
  settingsSaved = persistIoChannel("spare_di1", controllerConfig.spareInput1Channel) && settingsSaved;
  settingsSaved = persistIoChannel("spare_di2", controllerConfig.spareInput2Channel) && settingsSaved;

  settingsSaved = persistIoBoolean("a_ac_low", controllerConfig.aAcPresentInputActiveLow) && settingsSaved;
  settingsSaved = persistIoBoolean("b_ac_low", controllerConfig.bAcPresentInputActiveLow) && settingsSaved;
  settingsSaved = persistIoBoolean("ats_pos_a_low", controllerConfig.atsPositionAInputActiveLow) && settingsSaved;
  settingsSaved = persistIoBoolean("ats_pos_b_low", controllerConfig.atsPositionBInputActiveLow) && settingsSaved;
  settingsSaved = persistIoBoolean("vehicle_low", controllerConfig.vehiclePowerAvailableInputActiveLow) && settingsSaved;
  settingsSaved = persistIoBoolean("generator_low", controllerConfig.generatorRunningInputActiveLow) && settingsSaved;

  settingsSaved = persistIoBoolean("ats_assist_hi", controllerConfig.atsTransferAssistOutputActiveHigh) && settingsSaved;
  settingsSaved = persistIoBoolean("ac_charger_hi", controllerConfig.acChargerOutputActiveHigh) && settingsSaved;
  settingsSaved = persistIoBoolean("camper_dc_hi", controllerConfig.camperDcMasterOutputActiveHigh) && settingsSaved;
  settingsSaved = persistIoBoolean("fan_high", controllerConfig.fanOutputActiveHigh) && settingsSaved;
  settingsSaved = persistIoBoolean("gen_active_hi", controllerConfig.generatorCommandActiveHigh) && settingsSaved;
  settingsSaved = persistIoBoolean("gen_feedback", controllerConfig.generatorFeedbackEnabled) && settingsSaved;
  settingsSaved = persistIoBoolean("inv_feedback", controllerConfig.inverterFeedbackEnabled) && settingsSaved;

  settingsSaved = (preferences.putUInt("ats_grace_ms", controllerConfig.atsNaturalTransferGraceMs) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putUInt("ats_timeout", controllerConfig.atsTransferTimeoutMs) == sizeof(uint32_t)) && settingsSaved;
  settingsSaved = (preferences.putFloat("load_shed_soc", controllerConfig.criticalLoadShedSocPct) == sizeof(float)) && settingsSaved;
  settingsSaved = (preferences.putFloat("load_rec_soc", controllerConfig.criticalLoadRestoreSocPct) == sizeof(float)) && settingsSaved; // The former 16-character key was rejected by NVS and could never contain a saved value.
  const auto &volts = controllerConfig.chargeVoltage;
  if (volts.valid()) {
    const uint32_t desired[]={volts.packed(),0x10000UL|volts.batteryMaxCv};
    uint32_t prior[2]={};
    const bool exists=preferences.isKey("chg_voltage_v1");
    if ((exists || volts.packed() || volts.batteryMaxCv) &&
        (!exists || preferences.getBytesLength("chg_voltage_v1")!=sizeof(prior) ||
         preferences.getBytes("chg_voltage_v1",prior,sizeof(prior))!=sizeof(prior) || memcmp(prior,desired,sizeof(prior)))) {
      const bool ok=preferences.putBytes("chg_voltage_v1",desired,sizeof(desired))==sizeof(desired) &&
          preferences.getBytes("chg_voltage_v1",prior,sizeof(prior))==sizeof(prior) && !memcmp(prior,desired,sizeof(prior));
      settingsSaved=ok && settingsSaved;
    }
  } else settingsSaved = false;
  const ChargeCurrentLimitSettings &chargeLimit = controllerConfig.chargeCurrentLimit;
  if (chargeCurrentLimitRecordShapeValid && chargeLimit.valid()) {
    ChargeCurrentLimitPersistedRecordV1 persistedLimit{};
    persistedLimit.configured = chargeLimit.configured ? 1 : 0;
    persistedLimit.overrideManual = chargeLimit.overrideManual ? 1 : 0;
    memcpy(persistedLimit.ceilingA, &chargeLimit.ceilingA, sizeof(chargeLimit.ceilingA));
    memcpy(persistedLimit.recoveryA, &chargeLimit.recoveryA, sizeof(chargeLimit.recoveryA));
    memcpy(persistedLimit.minimumOffMs, &chargeLimit.minimumOffMs, sizeof(chargeLimit.minimumOffMs));
    ChargeCurrentLimitPersistedRecordV1 verifiedLimit{};
    const bool limitSaved = preferences.putBytes("chg_limit_v1", &persistedLimit, sizeof(persistedLimit)) == sizeof(persistedLimit) &&
        preferences.getBytesLength("chg_limit_v1") == sizeof(verifiedLimit) &&
        preferences.getBytes("chg_limit_v1", &verifiedLimit, sizeof(verifiedLimit)) == sizeof(verifiedLimit) &&
        memcmp(&persistedLimit, &verifiedLimit, sizeof(persistedLimit)) == 0;
    settingsSaved = limitSaved && settingsSaved;
  } else {
    settingsSaved = false;
    logEvent("warning", "configuration", "Charge-current limit settings are invalid or have an unknown stored layout; saved data was not overwritten");
  }
  InverterSocSettings inverterSocReadback;
  const bool inverterSocSaved = controllerConfig.inverterSoc.valid() &&
      preferences.putBytes("inv_soc_v1", &controllerConfig.inverterSoc, sizeof(controllerConfig.inverterSoc)) == sizeof(controllerConfig.inverterSoc) &&
      preferences.getBytes("inv_soc_v1", &inverterSocReadback, sizeof(inverterSocReadback)) == sizeof(inverterSocReadback) &&
      inverterSocReadback.valid() &&
      memcmp(&inverterSocReadback, &controllerConfig.inverterSoc, sizeof(inverterSocReadback)) == 0;
  settingsSaved = inverterSocSaved && settingsSaved;
  const bool inverterRemoteWritten = controllerConfig.inverterRemote.valid() &&
      preferences.putUChar("inv_remote_mode", static_cast<uint8_t>(controllerConfig.inverterRemote.mode)) == sizeof(uint8_t) &&
      preferences.putBool("inv_remote_ok", controllerConfig.inverterRemote.configured()) == sizeof(bool) && // Keep the legacy preference mirror readable on rollback.
      preferences.putBool("inv_auto_soc", controllerConfig.inverterRemote.automaticSocEnabled) == sizeof(bool) &&
      preferences.putUInt("inv_pulse_ms", controllerConfig.inverterRemote.pulseDurationMs) == sizeof(uint32_t) &&
      preferences.putUInt("inv_feedback_ms", controllerConfig.inverterRemote.feedbackTimeoutMs) == sizeof(uint32_t);
  const bool inverterRemoteSaved = inverterRemoteWritten &&
      preferences.getUChar("inv_remote_mode", 255) == static_cast<uint8_t>(controllerConfig.inverterRemote.mode) &&
      preferences.getBool("inv_remote_ok", false) == controllerConfig.inverterRemote.configured() && // Verify the old reader will see the selected mode.
      preferences.getBool("inv_auto_soc", false) == controllerConfig.inverterRemote.automaticSocEnabled &&
      preferences.getUInt("inv_pulse_ms", UINT32_MAX) == controllerConfig.inverterRemote.pulseDurationMs &&
      preferences.getUInt("inv_feedback_ms", UINT32_MAX) == controllerConfig.inverterRemote.feedbackTimeoutMs;
  settingsSaved = inverterRemoteSaved && settingsSaved;
  settingsSaved = (preferences.putBool("auto_high", controllerConfig.automationOutputsActiveHigh) == sizeof(bool)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putUChar("mode", static_cast<uint8_t>(controllerConfig.operatingMode)) == sizeof(uint8_t)) && settingsSaved; // Persist the common operating mode.
  settingsSaved = (preferences.putFloat("active_soc", controllerConfig.activeSocTargetPct) == sizeof(float)) && settingsSaved; // Persist the ACTIVE-mode charge target.
  settingsSaved = (preferences.putFloat("soc_low", controllerConfig.storageSocLowPct) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("soc_high", controllerConfig.storageSocHighPct) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("soc_ceil", controllerConfig.storageSocCeilingPct) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("surp_min_w", controllerConfig.surplusHeatingMinimumW) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("surp_w", controllerConfig.surplusHeatingEstimatedW) == sizeof(float)) && settingsSaved; // Persist the configured water-heater estimate only when the owner supplies it.
  settingsSaved = (preferences.putBool("surp_assist", controllerConfig.surplusHeatingBatteryAssist) == sizeof(bool)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("surplus_min_soc", controllerConfig.surplusHeatingMinimumSocPct) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("surp_max_c", controllerConfig.surplusHeatingMaximumBatteryC) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putBool("heater_control", controllerConfig.batteryHeaterControlEnabled) == sizeof(bool)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putUChar("heater_mode", static_cast<uint8_t>(controllerConfig.batteryHeaterMode)) == sizeof(uint8_t)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("heater_start_c", controllerConfig.batteryHeaterStartC) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("heater_stop_c", controllerConfig.batteryHeaterStopC) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("heater_target_c", controllerConfig.batteryHeaterTargetC) == sizeof(float)) && settingsSaved; // Preserve the target when the existing migration adapter is in use.
  settingsSaved = (preferences.putFloat("heater_max_c", controllerConfig.batteryHeaterMaximumC) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("heater_w", controllerConfig.batteryHeaterEstimatedW) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putString("inv_mac", controllerConfig.inverterShuntMac) == strlen(controllerConfig.inverterShuntMac) &&
      preferences.isKey("inv_mac") && preferences.getString("inv_mac", "") == controllerConfig.inverterShuntMac) && settingsSaved; // Persist the optional second SmartShunt identity.
  settingsSaved = (preferences.putString("inv_key", controllerConfig.inverterShuntKeyHex) == strlen(controllerConfig.inverterShuntKeyHex) &&
      preferences.isKey("inv_key") && preferences.getString("inv_key", "") == controllerConfig.inverterShuntKeyHex) && settingsSaved; // Persist the optional second SmartShunt key.
  settingsSaved = (preferences.putBool("inv_enabled", controllerConfig.inverterShuntEnabled) == sizeof(bool)) && settingsSaved; // Persist the optional second SmartShunt role.
  for (uint8_t index = 0; index < 8; ++index) {
    const String key = String("ro") + String(index + 1) + "_name";
    const char *name = controllerConfig.relayOutputNames[index];
    if (name[0]) {
      settingsSaved = (preferences.putString(key.c_str(), name) == strlen(name)) && settingsSaved;
    } else if (preferences.isKey(key.c_str())) {
      settingsSaved = preferences.remove(key.c_str()) && settingsSaved;
    }
  }
  settingsSaved = (preferences.putBool("gen_installed", controllerConfig.generatorInstalled) == sizeof(bool)) && settingsSaved; // Persist optional generator presence using a valid NVS key.
  settingsSaved = (preferences.putBool("generator_auto", controllerConfig.generatorAutomaticEnabled) == sizeof(bool)) && settingsSaved; // Persist generator automatic policy.
  settingsSaved = preferences.putChar("camper_dc_mode", controllerConfig.camperDcMode) == sizeof(int8_t) && settingsSaved;
  settingsSaved = preferences.putChar("inv_manual", controllerConfig.inverterManualMode) == sizeof(int8_t) && settingsSaved;
  settingsSaved = preferences.putChar("gen_manual", controllerConfig.generatorManualMode) == sizeof(int8_t) && settingsSaved;
  settingsSaved = (preferences.putBool("gen_soc_set", controllerConfig.generatorSocConfigured) == sizeof(bool)) && settingsSaved;
  settingsSaved = (preferences.putFloat("gen_soc_start", controllerConfig.generatorStartSocPct) == sizeof(float)) && settingsSaved;
  settingsSaved = (preferences.putFloat("gen_soc_recover", controllerConfig.generatorRecoverySocPct) == sizeof(float)) && settingsSaved;
  settingsSaved = (preferences.putUChar("gen_iface", static_cast<uint8_t>(controllerConfig.generatorInterface)) == sizeof(uint8_t)) && settingsSaved; // Persist generator interface type.
  settingsSaved = (preferences.putBool("gen_active_hi", controllerConfig.generatorCommandActiveHigh) == sizeof(bool)) && settingsSaved; // Persist generator command polarity.
  settingsSaved = (preferences.putULong("gen_start_ms", controllerConfig.generatorStartTimeoutMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator start timeout.
  settingsSaved = (preferences.putULong("gen_stop_ms", controllerConfig.generatorStopTimeoutMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator stop timeout.
  settingsSaved = (preferences.putULong("gen_warmup", controllerConfig.generatorWarmupMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator warm-up time.
  settingsSaved = (preferences.putULong("gen_cool", controllerConfig.generatorCooldownMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator cool-down time.
  settingsSaved = (preferences.putULong("gen_min_run", controllerConfig.generatorMinimumRuntimeMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator minimum runtime.
  settingsSaved = (preferences.putULong("gen_min_off", controllerConfig.generatorMinimumOffMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator minimum off time.
  settingsSaved = (preferences.putULong("gen_lockout", controllerConfig.generatorRestartLockoutMs) == sizeof(uint32_t)) && settingsSaved; // Persist generator restart lockout.
  settingsSaved = (preferences.putFloat("fan_on", controllerConfig.fanOnC) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  settingsSaved = (preferences.putFloat("fan_off", controllerConfig.fanOffC) == sizeof(float)) && settingsSaved; // Persist this setting so it survives a reboot.
  synchronizeCommissionedDeviceRecords();
  if (registryPersistenceSafe) saveModularDevices(); // Keep unknown saved record layouts untouched instead of compacting them away.
  else {
    registryLastWriteOk = false;
    logEvent("error", "configuration", "Registry save skipped because a stored device record could not be safely loaded");
  }
  settingsSaved = registryLastWriteOk && settingsSaved;
  if (settingsSaved) settingsSaved = preferences.putUChar("config_rev", CONFIG_SCHEMA_REVISION) == sizeof(uint8_t) &&
      preferences.getUChar("config_rev", 0) == CONFIG_SCHEMA_REVISION; // Commit the schema marker only after its contents are saved.
  preferences.end(); // Close the saved-settings area after this read or write.
  registryLastWriteOk = settingsSaved; // Device APIs must not conceal a related scalar-write failure.
  if (!settingsSaved) { configurationSaveFailure = String("Internal settings write or readback failed: ") + (registryLastStorageError != ESP_OK ? esp_err_to_name(registryLastStorageError) : "check configuration events"); logEvent("warning", "configuration", configurationSaveFailure); } // Keep a failed internal write distinct from successful persistence.
  return settingsSaved;
}
