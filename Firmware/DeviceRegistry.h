#pragma once
// Configured identities, channel ownership, peer validation and equipment lifecycle.
static String modularJsonEscape(const String &value) { // Escape optional hardware text before returning it through the API.
  String escaped; // Keep the bounded result separate from the source text.
  escaped.reserve(value.length() + 8); // Reserve only a small amount for common identity strings.
  for (size_t index = 0; index < value.length(); ++index) { // Visit every byte so descriptors cannot break JSON.
    const char character = value[index]; // Preserve the current source byte.
    if (character == '\\' || character == '"') escaped += '\\'; // Quote JSON control characters.
    if (character == '\n') escaped += "\\n"; // Encode a line break explicitly.
    else if (character == '\r') escaped += "\\r"; // Encode a carriage return explicitly.
    else if (character == '\t') escaped += "\\t"; // Encode a tab explicitly.
    else escaped += character; // Preserve ordinary printable identity text.
  }
  return escaped; // Return the JSON-safe value.
}

static bool validDeviceIcon(const String &icon) { // Accept only the existing reviewed silhouettes.
  return !icon.length() || icon == "charger" || icon == "inverter" || icon == "solar" || icon == "battery" || icon == "loads" || icon == "truck" || icon == "line_power" || icon == "shore" || icon == "generator" || icon == "system";
}

static bool modularMacAddress(const String &value) { // Validate a Bluetooth identity without accepting a malformed transport key.
  if (value.length() != 17) return false; // Require the canonical six-byte address form.
  for (size_t index = 0; index < value.length(); ++index) { // Check every address character.
    if ((index + 1) % 3 == 0) { if (value[index] != ':') return false; } // Require separators at each byte boundary.
    else if (!isxdigit(value[index])) return false; // Require hexadecimal digits everywhere else.
  }
  return true; // Accept only the complete canonical address.
}

static const char *puhAddress(const ModularDeviceRecord &record) { // Model and peer travel together in the existing local record.
  return record.family == ModularDeviceFamily::LOCAL_IO && !strcmp(record.type,"Inverter") && // Other relay devices never own a PUH connection.
    !strncmp(record.address,"puh:",4) ? record.address + 4 : nullptr; // Ordinary board records remain Generic without migration.
} // The serial field continues to hold only the remote and feedback wiring.
static bool validInverterEndpoint(const ModularDeviceRecord &record) { // Use the same validation at setup and on card reload.
  if (strcmp(record.type,"Inverter") || !strcmp(record.address,"board")) return true; // Keep existing wired profiles unchanged.
  const char *mac=puhAddress(record); // A model tag alone cannot authorize a connection.
  return mac && modularMacAddress(mac) && strcasecmp(mac,"00:00:00:00:00:00") && strcasecmp(mac,"FF:FF:FF:FF:FF:FF"); // Accept real six-octet addresses only.
} // Only the selected inverter may claim its Bluetooth identity.
static const char *radioEndpoint(const ModularDeviceRecord &record) { // Some wired equipment also owns a radio connection.
  return record.transport == ModularDeviceTransport::BLUETOOTH_LE ? record.address : puhAddress(record); // Normalize the peer for duplicate checks.
} // The owner still controls the wired function independently.
static bool modularHexKey(const String &value) { // Validate a Victron encrypted-advertisement key when one is supplied.
  if (value.length() != 32) return false; // Require the complete 128-bit hexadecimal key.
  for (size_t index = 0; index < value.length(); ++index) if (!isxdigit(value[index])) return false; // Reject non-hexadecimal key bytes.
  return true; // Accept only a complete hexadecimal key.
}

static bool modularPairingPin(const String &value) {
  if (value.length() != 6) return false;
  for (size_t index = 0; index < value.length(); ++index) if (!isdigit(value[index])) return false;
  return true;
}

static bool isPzemType(const char *type) { return type && (!strcmp(type, "PZEM-016") || !strcmp(type, "PZEM-017")); }
static bool isEnvironmentType(const char *type) { return type && (!strcmp(type, "XY-MD02") || !strcmp(type, "JRTH424")); } // Both models share the cabinet and furnace roles.
static bool isEnvironmentFamily(ModularDeviceFamily family) { return family == ModularDeviceFamily::JRTH424_ENVIRONMENT || family == ModularDeviceFamily::XY_MD02_ENVIRONMENT; } // Only these two wire maps supply climate readings.
static bool isRs485MeasurementType(const char *type) { return isPzemType(type) || isEnvironmentType(type); } // Reserve one Modbus unit across every shared-bus measurement family.
static bool environmentRoleIsValid(const char *role) { return role && (!strcmp(role, "Cabinet") || !strcmp(role, "Cabin")); } // Require an explicit independent climate role.

static bool modularFamilyForName(const String &name, ModularDeviceFamily &family) { // Map the supported product identities into their existing driver families.
  if (name == "TriStar60" || name == "ProStar40" || name == "SunSaverMPPT") { family = ModularDeviceFamily::MORNINGSTAR; return true; } // Keep Morningstar products on their named family.
  if (name == "SmartSolar30") { family = ModularDeviceFamily::VICTRON_SMARTSOLAR; return true; } // Keep the Victron product on its named family.
  if (name == "JBD") { family = ModularDeviceFamily::JBD_BATTERY; return true; }
  if (name == "SmartShunt") { family = ModularDeviceFamily::VICTRON_SMARTSHUNT; return true; }
  if (name == "PZEM-016") { family = ModularDeviceFamily::PZEM_AC; return true; }
  if (name == "PZEM-017") { family = ModularDeviceFamily::PZEM_DC; return true; }
  if (name == "JRTH424") { family = ModularDeviceFamily::JRTH424_ENVIRONMENT; return true; } // Accept only the documented sensor family.
  if (name == "XY-MD02") { family = ModularDeviceFamily::XY_MD02_ENVIRONMENT; return true; } // Select the input-register protocol using the saved product.
  if (name == "Renogy" || name == "AC Charger" || name == "Generator" || name == "Inverter") { family = ModularDeviceFamily::LOCAL_IO; return true; }
  return false; // Reject every unsupported product identity.
}

static bool modularTransportForText(const String &text, ModularDeviceTransport &transport) { // Parse only the public transport labels.
  if (text == "Ethernet") { transport = ModularDeviceTransport::ETHERNET; return true; } // Accept the TriStar60 wired path.
  if (text == "Bluetooth LE" || text == "Bluetooth Low Energy") { transport = ModularDeviceTransport::BLUETOOTH_LE; return true; } // Accept the SmartSolar30 encrypted BLE path.
  if (text == "USB") { transport = ModularDeviceTransport::USB; return true; } // Accept the FTDI or VE.Direct USB path.
  if (text == "Board I/O") { transport = ModularDeviceTransport::BOARD_IO; return true; }
  if (text == "RS485") { transport = ModularDeviceTransport::RS485; return true; }
  return false; // Reject an unrecognized transport label.
}

static bool parseModbusUnitId(const String &text, uint8_t fallback, uint8_t &unitId) { // Accept a decimal Modbus unit from 1 through 247 without signed or partial values.
  if (!text.length()) { if (fallback < 1 || fallback > 247) return false; unitId = fallback; return true; } // Never let an invalid saved address fall back to the default during an edit.
  if (text.length() > 3) return false;
  uint16_t parsed = 0;
  for (size_t index = 0; index < text.length(); ++index) {
    const char digit = text[index];
    if (digit < '0' || digit > '9') return false;
    parsed = static_cast<uint16_t>(parsed * 10U + static_cast<uint8_t>(digit - '0'));
  }
  if (parsed < 1 || parsed > 247) return false;
  unitId = static_cast<uint8_t>(parsed);
  return true;
}

static bool isMorningstarUsbType(const char *type) { // Keep the two implemented UMC-1 register maps distinct.
  return type && (!strcmp(type, "ProStar40") || !strcmp(type, "SunSaverMPPT"));
}

static bool morningstarTransportSupported(const char *type, ModularDeviceTransport transport) {
  return transport == ModularDeviceTransport::USB ||
      (!strcmp(type, "ProStar40") && transport == ModularDeviceTransport::ETHERNET);
}

static bool isProStarEthernet(const char *type, ModularDeviceTransport transport) {
  return transport == ModularDeviceTransport::ETHERNET && !strcmp(type, "ProStar40");
}

bool parseProStarEthernetEndpoint(const char *endpoint, IPAddress &host, uint16_t &port) {
  const char *separator = strchr(endpoint, ':');
  const size_t length = separator ? static_cast<size_t>(separator - endpoint) : strlen(endpoint);
  char ip[16] = {};
  if (!length || length >= sizeof(ip)) return false;
  memcpy(ip, endpoint, length);
  if (!host.fromString(ip) || host[0] == 0 || host[0] == 127 || host[0] >= 224 ||
      host.toString() != ip) return false;
  port = 502;
  if (!separator) return true;
  uint32_t value = 0;
  for (const char *digit = separator + 1; *digit; ++digit) {
    if (*digit < '0' || *digit > '9') return false;
    value = value * 10 + (*digit - '0');
    if (value > 65535) return false;
  }
  if (!value) return false;
  port = value;
  return true;
}

static bool normalizeProStarEthernetEndpoint(String &address) {
  IPAddress host;
  uint16_t port;
  if (!parseProStarEthernetEndpoint(address.c_str(), host, port)) return false;
  address = host.toString();
  if (port != 502) address += String(':') + port;
  return true;
}

static bool isPendingProStar40Usb(const char *type, ModularDeviceFamily family,
                                  ModularDeviceTransport transport, const char *address) {
  return type && !strcmp(type, "ProStar40") && family == ModularDeviceFamily::MORNINGSTAR &&
      transport == ModularDeviceTransport::USB && (!address || !address[0]);
} // Allow only an explicit ProStar40 setup record to wait for its UMC-1 identity.

static bool isPendingSmartShunt(const char *type, ModularDeviceFamily family,
                                ModularDeviceTransport transport, const char *address,
                                const char *key, bool enabled) {
  return type && !strcmp(type, "SmartShunt") && family == ModularDeviceFamily::VICTRON_SMARTSHUNT &&
      transport == ModularDeviceTransport::BLUETOOTH_LE && !enabled &&
      (!address || !address[0]) && (!key || !key[0]);
}

static bool smartShuntRoleIsCamperDc(const char *role) { // Keep the commissioned camper branch spelling stable.
  return role && !strcmp(role, "Camper DC loads"); // Match only the existing camper-load assignment.
}

static bool smartShuntRoleIsInverterDc(const char *role) { // Accept the new inverter-DC label and the legacy AC-load label.
  return role && (!strcmp(role, "Inverter DC") || !strcmp(role, "Inverter AC loads")); // Preserve old saved records while exposing the corrected monitored role.
}

static bool smartShuntRoleIsIndependent(const char *role) { // Identify shunt roles that own only their own measured branch.
  return role && (!strcmp(role, "Battery bank") || !strcmp(role, "Solar branch") ||
      !strcmp(role, "AC charger DC") || !strcmp(role, "DC-DC charger") ||
      !strcmp(role, "Custom DC branch") || !strcmp(role, "Additional DC circuit") ||
      !strcmp(role, "Additional AC circuit")); // Keep legacy additional roles valid beside the new named roles.
}

static bool smartShuntRoleIsValid(const char *role) { // Validate every supported SmartShunt monitored role in one place.
  return smartShuntRoleIsCamperDc(role) || smartShuntRoleIsInverterDc(role) || smartShuntRoleIsIndependent(role); // Reject arbitrary text that could create an unowned measurement path.
}

constexpr float SMARTSHUNT_UNKNOWN_RATING_A = 0.0f; // Keep an absent rating explicitly unknown instead of inventing a hardware limit.
constexpr float SMARTSHUNT_MAX_RATING_A = 100000.0f; // Bound the user-entered rating before it reaches persistence or diagnostics.

static bool validSmartShuntRating(float ratingA) { // Accept zero as unknown and reject non-finite or implausibly large input.
  return isfinite(ratingA) && ratingA >= SMARTSHUNT_UNKNOWN_RATING_A && ratingA <= SMARTSHUNT_MAX_RATING_A; // Preserve a real entered rating without assuming one for legacy records.
}

void loadModularDevices() { // Load optional hardware registrations from the already-open settings namespace.
  modularDevices.clear(); invalidateMorningstarRegistryEpoch(); // Start every boot from only records that pass schema and invalidate any prior runtime identity.
  registrySchemaMigrationNeeded = false;
  registryPersistenceSafe = true;
  bool sawLegacyRegistryRecord = false;
  bool registryMigrationSafe = true;
  const bool dynamicRegistryPresent = preferences.isKey("dev_count"); // Distinguish compact dynamic storage from the former sparse four-slot layout.
  const uint16_t count = dynamicRegistryPresent ? preferences.getUShort("dev_count", 0) : 4; // Scan all four legacy slots because its active count did not identify the last occupied slot.
  modularDevices.reserve(count); // Reserve the measured persisted count without imposing an arbitrary product limit.
  for (size_t index = 0; index < count; ++index) { // Scan every persisted record so sparse or invalid entries cannot hide later valid devices.
    ModularDevicePersistedRecord persisted{}; // Keep the read buffer fixed and versioned.
    const String key = String("mod_") + index; // Keep each Preferences key below the 15-byte NVS limit.
    const size_t storedLength = preferences.getBytesLength(key.c_str()); // Inspect the exact schema size before reading it.
    if (!storedLength) continue;
    uint8_t storedBytes[sizeof(persisted)]{};
    if (storedLength>sizeof(storedBytes) || preferences.getBytes(key.c_str(),storedBytes,storedLength)!=storedLength) { registryMigrationSafe=false; continue; }
    const bool legacyLayout = storedBytes[0]==1 && storedLength == sizeof(ModularDevicePersistedRecordV1);
    if (legacyLayout) { // Migrate the former fixed controller record without changing its stable identity.
      ModularDevicePersistedRecordV1 legacy{};
      if (preferences.getBytes(key.c_str(), &legacy, sizeof(legacy)) != sizeof(legacy)) { registryMigrationSafe = false; continue; }
      persisted.schema = MODULAR_RECORD_SCHEMA; persisted.used = legacy.used; persisted.enabled = legacy.enabled;
      persisted.family = legacy.family; persisted.transport = legacy.transport;
      strlcpy(persisted.id, legacy.id, sizeof(persisted.id)); strlcpy(persisted.name, legacy.name, sizeof(persisted.name));
      strlcpy(persisted.type, legacy.name, sizeof(persisted.type));
      strlcpy(persisted.role, legacy.name, sizeof(persisted.role));
      strlcpy(persisted.address, legacy.address, sizeof(persisted.address)); strlcpy(persisted.keyHex, legacy.keyHex, sizeof(persisted.keyHex)); strlcpy(persisted.serial, legacy.serial, sizeof(persisted.serial));
    } else if (!decodeModularRecord(storedBytes,storedLength,persisted)) { registryMigrationSafe = false; continue; }
    if (persisted.schema != MODULAR_RECORD_SCHEMA) { registryMigrationSafe = false; continue; } // Preserve unknown record schemas without rewriting them.
    if (!persisted.used) continue;
    ModularDeviceFamily family = ModularDeviceFamily::MORNINGSTAR; // Start persisted validation from a safe family value.
    ModularDeviceTransport transport = ModularDeviceTransport::ETHERNET; // Start persisted validation from a safe transport value.
    const String name = String(persisted.name); // Preserve the user-visible name independently from stable identity.
    String type = persisted.type[0] ? String(persisted.type) : name;
    if (type == "Shore charger" && persisted.family == static_cast<uint8_t>(ModularDeviceFamily::LOCAL_IO)) {
      type = "AC Charger"; // Recognize the old type before validation can discard the saved device.
      if (!strcmp(persisted.id, "shore")) strlcpy(persisted.id, "ac_charger", sizeof(persisted.id));
      strlcpy(persisted.type, "AC Charger", sizeof(persisted.type));
      sawLegacyRegistryRecord = true;
    }
    String address = String(persisted.address); // Validate the stored physical identity before exposing it.
    const String keyHex = String(persisted.keyHex); // Validate the stored encrypted key when the transport requires it.
    const String serial = String(persisted.serial); // Validate the stored cable or controller serial when required.
    if (!modularFamilyForName(type, family) || persisted.family != static_cast<uint8_t>(family) || !modularTransportForText(modularDeviceTransportText(static_cast<ModularDeviceTransport>(persisted.transport)), transport) || persisted.transport != static_cast<uint8_t>(transport)) { registryMigrationSafe = false; continue; } // Reject unknown or mismatched persisted family and transport values.
    const bool pendingShunt = isPendingSmartShunt(type.c_str(), family, transport, address.c_str(), keyHex.c_str(), persisted.enabled != 0);
    if (!persisted.id[0] || !name.length() || (!address.length() && !pendingShunt && !isPendingProStar40Usb(type.c_str(), family, transport, address.c_str())) || address.length() >= 48) { registryMigrationSafe = false; continue; }
    if ((type == "TriStar60" && (family != ModularDeviceFamily::MORNINGSTAR || transport != ModularDeviceTransport::ETHERNET)) || (type == "SmartSolar30" && (family != ModularDeviceFamily::VICTRON_SMARTSOLAR || transport == ModularDeviceTransport::ETHERNET)) || (isMorningstarUsbType(type.c_str()) && (family != ModularDeviceFamily::MORNINGSTAR || !morningstarTransportSupported(type.c_str(), transport)))) { registryMigrationSafe = false; continue; } // Preserve each implemented driver and connection allow-list after reboot.
    if (isProStarEthernet(type.c_str(), transport) && !normalizeProStarEthernetEndpoint(address)) { registryMigrationSafe = false; continue; }
    uint8_t modbusUnitId = 1; // Missing sidecar keys preserve the documented factory default and every earlier registry record.
    bool invalidModbusUnitId = false;
    if (isMorningstarUsbType(type.c_str()) || isRs485MeasurementType(type.c_str())) { // Read a unit address for the configured Modbus device family.
      const String unitKey = String("unit_") + index; // Keep sidecar identity attached to its compact registry slot.
      modbusUnitId = preferences.getUChar(unitKey.c_str(), 1);
      invalidModbusUnitId = modbusUnitId < 1 || modbusUnitId > 247; // Keep a corrupt saved value visible while preventing protocol use.
    }
    if ((family == ModularDeviceFamily::LOCAL_IO) != (transport == ModularDeviceTransport::BOARD_IO)) { registryMigrationSafe = false; continue; }
    if (isPzemType(type.c_str()) && transport != ModularDeviceTransport::RS485) { registryMigrationSafe = false; continue; }
    if (isEnvironmentType(type.c_str()) && (!isEnvironmentFamily(family) || transport != ModularDeviceTransport::RS485 || !environmentRoleIsValid(persisted.role))) { registryMigrationSafe = false; continue; }
    if ((type == "JBD" || type == "SmartShunt") && transport != ModularDeviceTransport::BLUETOOTH_LE) { registryMigrationSafe = false; continue; }
    if (!pendingShunt && transport == ModularDeviceTransport::BLUETOOTH_LE && !modularMacAddress(address)) { registryMigrationSafe = false; continue; }
    if (!pendingShunt && (type == "SmartSolar30" || type == "SmartShunt") && transport == ModularDeviceTransport::BLUETOOTH_LE && !modularHexKey(keyHex)) { registryMigrationSafe = false; continue; }
    if (type == "SmartSolar30" && transport == ModularDeviceTransport::USB && !serial.length()) { registryMigrationSafe = false; continue; } // Reject a USB SmartSolar record without its cable serial.
    bool duplicate = false; // Keep duplicate persisted identities from creating ambiguous runtime ownership.
    for (const ModularDeviceRecord &prior : modularDevices) if (!strcmp(prior.id, persisted.id)) duplicate = true; // Compare only records already accepted in this scan.
    if (duplicate) { registryMigrationSafe = false; continue; } // Ignore a later duplicate without changing the first valid registration.
    ModularDeviceRecord record{}; // Build a validated record before adding it to the dynamic registry.
    record.used = persisted.used != 0; record.enabled = persisted.enabled != 0 && !invalidModbusUnitId; // Disable a Morningstar record with a corrupt address instead of silently using unit 1.
    record.family = static_cast<ModularDeviceFamily>(persisted.family); record.transport = static_cast<ModularDeviceTransport>(persisted.transport); // Restore the allow-listed enum values.
    strlcpy(record.id, persisted.id, sizeof(record.id)); strlcpy(record.name, persisted.name, sizeof(record.name)); // Restore the canonical identity and visible name.
    strlcpy(record.type, type.c_str(), sizeof(record.type)); // Preserve device type separately after migration.
    record.controlMode = preferences.getChar((String("ctrl_") + index).c_str(), 0);
    if (record.controlMode < -1 || record.controlMode > 1) record.controlMode = 0;
    record.displayOrder = preferences.getUShort((String("order_") + index).c_str(), UINT16_MAX);
    strlcpy(record.role, persisted.role[0] ? persisted.role : persisted.name, sizeof(record.role)); // Preserve installation role separately after migration.
    if (family == ModularDeviceFamily::VICTRON_SMARTSHUNT && !smartShuntRoleIsValid(record.role)) { registryMigrationSafe = false; continue; } // Do not load an unowned shunt branch that could misroute telemetry after reboot.
    if (family == ModularDeviceFamily::VICTRON_SMARTSHUNT) { // Preserve explicit pre-migration meter settings through restart.
      memcpy(&record.shuntRatingA, persisted.meter, sizeof(record.shuntRatingA)); // Avoid unaligned float access.
      if (!validSmartShuntRating(record.shuntRatingA)) { registryMigrationSafe = false; continue; } // Refuse to import corrupt calibration metadata.
      record.shuntReversed = persisted.meter[sizeof(float)] != 0; // Restore the selected polarity once.
    } // Other device families have no shunt settings.
    record.modbusUnitId = modbusUnitId; // Retain the saved unit address independently of meter configuration.
    strlcpy(record.address, address.c_str(), sizeof(record.address)); strlcpy(record.keyHex, persisted.keyHex, sizeof(record.keyHex)); strlcpy(record.serial, persisted.serial, sizeof(record.serial)); // Restore bounded transport identity values.
    if (record.family == ModularDeviceFamily::JBD_BATTERY && !strcmp(record.id, "jbd")) { strlcpy(record.jbdHardwareId, controllerConfig.jbdHardwareId, sizeof(record.jbdHardwareId)); record.jbdSoftwareVersion = controllerConfig.jbdSoftwareVersion; } // Keep the protected legacy primary identity attached to the canonical record during NVS migration.
    strlcpy(record.pairingPin, preferences.getString((String("pin_") + index).c_str(), "").c_str(), sizeof(record.pairingPin)); // Keep private-session credentials beside the rollback-compatible registry record.
    const String savedIcon = preferences.getString((String("icon_") + index).c_str(), "solar");
    if (validDeviceIcon(savedIcon)) strlcpy(record.icon, savedIcon.c_str(), sizeof(record.icon));
      if (!validInverterEndpoint(record)) { registryMigrationSafe=false; continue; } // Never recover a malformed link as a different device.
    if (family == ModularDeviceFamily::LOCAL_IO) { uint8_t in=0,out=0; if (!localDeviceChannels(record,in,out)) { registryMigrationSafe = false; continue; } }
    if (invalidModbusUnitId) logEvent("warning", "devices", String(record.id) + " has an invalid saved Modbus unit and is disabled"); // Preserve the invalid address for correction without opening a control path.
    modularDevices.push_back(record); invalidateMorningstarRegistryEpoch(); // Add only the fully validated instance and publish its new generation.
    if (legacyLayout) sawLegacyRegistryRecord = true;
  }
  registryPersistenceSafe = registryMigrationSafe;
  registrySchemaMigrationNeeded = sawLegacyRegistryRecord && registryMigrationSafe;
}

void saveModularDevices() { // Persist the bounded optional hardware registry in the already-open settings namespace.
  registryLastWriteOk = true;
#ifdef ARDUINO
  registryLastStorageError = ESP_OK;
#endif
  auto removeMetadata = [&](const String &key) {
    if (preferences.isKey(key.c_str()) && !preferences.remove(key.c_str())) registryLastWriteOk = false;
  };
  auto saveText = [&](const String &key, const char *value) {
    const size_t written = preferences.putString(key.c_str(), value);
    if (written != strlen(value) || !preferences.isKey(key.c_str()) ||
        !(preferences.getString(key.c_str(), "") == value)) registryLastWriteOk = false;
  };
  const uint16_t previousCount = preferences.isKey("dev_count") ? preferences.getUShort("dev_count", 0) : 4; // Include every legacy sparse slot when removing stale records and unit sidecars.
  uint16_t count = 0; // Count active records so removed entries cannot reappear after reboot.
  for (size_t index = 0; index < modularDevices.size(); ++index) { // Visit every fixed slot.
    const ModularDeviceRecord &record = modularDevices[index]; // Keep the selected record readable in this pass.
    ModularDevicePersistedRecord persisted{}; // Start with an empty slot image.
    if (record.used) { // Persist only a validated registered identity.
      persisted.schema = MODULAR_RECORD_SCHEMA; // Mark this record with the current fixed layout.
      persisted.used = 1; // Preserve that the slot is occupied.
      persisted.enabled = record.enabled ? 1 : 0; // Preserve the service choice.
      persisted.family = static_cast<uint8_t>(record.family); // Persist the product family value.
      persisted.transport = static_cast<uint8_t>(record.transport); // Persist the transport value.
      strlcpy(persisted.id, record.id, sizeof(persisted.id)); // Persist the canonical identity.
      strlcpy(persisted.name, record.name, sizeof(persisted.name)); // Persist the canonical visible name.
      strlcpy(persisted.type, record.type, sizeof(persisted.type)); // Persist the implemented driver/device type.
      strlcpy(persisted.role, record.role, sizeof(persisted.role)); // Persist the installation role.
      strlcpy(persisted.address, record.address, sizeof(persisted.address)); // Persist the peer or cable identity.
      strlcpy(persisted.keyHex, record.keyHex, sizeof(persisted.keyHex)); // Persist the optional encrypted key.
      strlcpy(persisted.serial, record.serial, sizeof(persisted.serial)); // Retain the original controller identity.
      if (record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT) { // Include meter metadata in the same atomic record and byte comparison.
        if (!validSmartShuntRating(record.shuntRatingA)) { registryLastWriteOk = false; return; } // Never persist an invalid rating.
        memcpy(persisted.meter, &record.shuntRatingA, sizeof(record.shuntRatingA)); // Retain the exact float representation on this controller.
        persisted.meter[sizeof(float)] = record.shuntReversed ? 1 : 0; // Store one explicit orientation byte.
      } // Keep all other compact records unchanged.
      ++count; // Count this active registration.
    }
    const String key = String("mod_") + index; // Keep each Preferences key below the NVS key limit.
    const String unitKey = String("unit_") + index; // Keep the UMC-1 address beside the compacted registry slot.
    if (record.used && (isMorningstarUsbType(record.type) || isRs485MeasurementType(record.type))) {
      if (preferences.putUChar(unitKey.c_str(), record.modbusUnitId) != sizeof(record.modbusUnitId) ||
          !preferences.isKey(unitKey.c_str()) ||
          preferences.getUChar(unitKey.c_str(), 0) != record.modbusUnitId) registryLastWriteOk = false;
    } else removeMetadata(unitKey);
    const String pinKey = String("pin_") + index;
    if (record.used && record.pairingPin[0]) saveText(pinKey, record.pairingPin);
    else removeMetadata(pinKey);
    saveText(String("icon_") + index, record.icon); // Check metadata persistence too.
    const String orderKey = String("order_") + index;
    if (record.used && record.displayOrder != UINT16_MAX) {
      if (preferences.putUShort(orderKey.c_str(), record.displayOrder) != sizeof(record.displayOrder) ||
          preferences.getUShort(orderKey.c_str(), UINT16_MAX) != record.displayOrder) registryLastWriteOk = false;
    } else removeMetadata(orderKey);
    const String controlKey = String("ctrl_") + index;
    if (record.used && (record.family == ModularDeviceFamily::LOCAL_IO || record.controlMode != 0 || preferences.isKey(controlKey.c_str()))) { // Preserve manual charger policy without allocating a key for every default device.
      if (preferences.putChar(controlKey.c_str(), record.controlMode) != sizeof(int8_t) ||
          preferences.getChar(controlKey.c_str(), 127) != record.controlMode) registryLastWriteOk = false;
    } else removeMetadata(controlKey);
    uint8_t encoded[sizeof(persisted)]{},verified[sizeof(persisted)]{};
    const size_t encodedLength=encodeModularRecord(persisted,encoded,sizeof(encoded));
    const bool recordWritten = encodedLength && preferences.putBytes(key.c_str(), encoded, encodedLength) == encodedLength;
    const bool recordVerified = recordWritten &&
        preferences.getBytesLength(key.c_str()) == encodedLength &&
        preferences.getBytes(key.c_str(), verified, encodedLength) == encodedLength &&
        memcmp(encoded, verified, encodedLength) == 0;
    if (!recordVerified) {
      registryLastWriteOk = false;
      logEvent("error", "configuration", String("Device record write/readback failed: ") + key);
#ifdef ARDUINO
      // Retry the identical record through the native API to retain its exact error.
      // Never erase settings or reinterpret a failed write as a successful save.
      nvs_handle_t handle;
      esp_err_t result = nvs_open(SETTINGS_NAMESPACE, NVS_READWRITE, &handle);
      if (result == ESP_OK) {
        result = encodedLength ? nvs_set_blob(handle, key.c_str(), encoded, encodedLength) : ESP_ERR_INVALID_ARG;
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
      }
      registryLastStorageError = result;
      logEvent("error", "configuration", String("Device storage result: ") + esp_err_to_name(result));
#endif
    }
  }
  if (!registryLastWriteOk) return; // Preserve the previous count and trailing records after a partial failure.
  if (preferences.putUShort("dev_count", count) != sizeof(count) ||
      !preferences.isKey("dev_count") || preferences.getUShort("dev_count", 0) != count) {
    registryLastWriteOk = false;
    logEvent("error", "configuration", "Device count write/readback failed");
    return;
  }
  for (size_t index = modularDevices.size(); index < previousCount; ++index) {
    removeMetadata(String("mod_") + index); removeMetadata(String("icon_") + index);
    removeMetadata(String("unit_") + index); removeMetadata(String("pin_") + index);
    removeMetadata(String("ctrl_") + index);
    removeMetadata(String("order_") + index);
  }
  removeMetadata("mod_count"); // Retire the former count only after the dynamic count is durable.
}

String configurationStorageJson() {
  Preferences stored;
  if (!stored.begin(SETTINGS_NAMESPACE, true)) return "{\"namespace_open\":false}";
  const uint16_t count = stored.getUShort("dev_count", 0);
  String result = String("{\"namespace_open\":true,\"free_entries\":") + stored.freeEntries() +
      ",\"last_storage_error\":\"" + esp_err_to_name(registryLastStorageError) + "\"" +
      ",\"last_registry_write_ok\":" + (registryLastWriteOk ? "true" : "false") +
      ",\"stored_count\":" + count + ",\"live_count\":" + modularDevices.size() +
      ",\"truncated\":" + (count > 32 ? "true" : "false") + ",\"records\":[";
  for (uint16_t index = 0; index < count && index < 32; ++index) {
    if (index) result += ',';
    const String key = String("mod_") + index;
    const size_t length = stored.getBytesLength(key.c_str());
    result += String("{\"slot\":") + index + ",\"bytes\":" + length;
    ModularDevicePersistedRecord record{};
    uint8_t bytes[sizeof(record)]{};
    if (length && length<=sizeof(bytes) && stored.getBytes(key.c_str(),bytes,length)==length && decodeModularRecord(bytes,length,record)) {
      record.id[sizeof(record.id)-1] = 0; record.type[sizeof(record.type)-1] = 0; record.name[sizeof(record.name)-1] = 0;
      result += String(",\"schema\":") + bytes[0] + ",\"used\":" + record.used +
          ",\"enabled\":" + record.enabled + ",\"family\":" + record.family + ",\"transport\":" + record.transport +
          ",\"id\":\"" + modularJsonEscape(record.id) + "\",\"type\":\"" + modularJsonEscape(record.type) +
          "\",\"name\":\"" + modularJsonEscape(record.name) + "\"";
    }
    result += '}';
  }
  const uint8_t selection = stored.isKey(HOTSPOT_PREVIOUS_KEY) ? stored.getUChar(HOTSPOT_PREVIOUS_KEY, 255) :
                            stored.getUChar(HOTSPOT_SELECTION_KEY, 0);
  const uint8_t nvsChannel = selection < 6 ? savedChannelNibble(stored, selection >> 1) : 15;
  const bool channelInNvs = nvsChannel <= 11;
  stored.end();
  HotspotRadioPreferences radio{};
  const bool channelOnFlash = selection < 6 &&
      readOnboardRadioRecord(reinterpret_cast<uint8_t *>(&radio), sizeof(radio)) && radio.version == 1 && radio.bank[selection >> 1] <= 11;
  nvs_stats_t storageStats{};
  const esp_err_t statisticsResult = nvs_get_stats("nvs", &storageStats);
  result += String("],\"hotspot_channel_on_flash\":") + (channelOnFlash ? String(radio.bank[selection >> 1]) : String("null"));
  result += String(",\"hotspot_saved_channel\":") + (channelInNvs ? String(nvsChannel) : channelOnFlash ? String(radio.bank[selection >> 1]) : String("null")) +
      ",\"hotspot_channel_storage\":\"" + (channelInNvs ? "settings" : channelOnFlash ? "onboard" : "default") + "\"";
  if (statisticsResult == ESP_OK) {
    result += String(",\"partition_used_entries\":") + storageStats.used_entries +
        ",\"partition_free_entries\":" + storageStats.free_entries +
        ",\"partition_available_entries\":" + storageStats.available_entries +
        ",\"partition_total_entries\":" + storageStats.total_entries;
  }
  result += ",\"allocation\":[";
  nvs_iterator_t iterator = nullptr;
  esp_err_t next = nvs_entry_find("nvs", nullptr, NVS_TYPE_ANY, &iterator);
  bool first = true;
  while (next == ESP_OK) {
    nvs_entry_info_t info{};
    nvs_entry_info(iterator, &info);
    if (!first) result += ',';
    first = false;
    result += String("{\"namespace\":\"") + modularJsonEscape(info.namespace_name) +
        "\",\"key\":\"" + modularJsonEscape(info.key) + "\",\"type\":" + static_cast<unsigned>(info.type);
    if (info.type == NVS_TYPE_BLOB || info.type == NVS_TYPE_STR) {
      nvs_handle_t allocationHandle;
      esp_err_t sizeResult = nvs_open(info.namespace_name, NVS_READONLY, &allocationHandle);
      size_t valueBytes = 0;
      if (sizeResult == ESP_OK) {
        sizeResult = info.type == NVS_TYPE_BLOB
            ? nvs_get_blob(allocationHandle, info.key, nullptr, &valueBytes)
            : nvs_get_str(allocationHandle, info.key, nullptr, &valueBytes);
        nvs_close(allocationHandle);
      }
      if (sizeResult == ESP_OK) result += String(",\"bytes\":") + valueBytes;
      else result += String(",\"size_error\":\"") + esp_err_to_name(sizeResult) + '"';
    }
    result += '}';
    next = nvs_entry_next(&iterator);
  }
  nvs_release_iterator(iterator);
  return result + "]}";
}

bool sameModularTransportIdentity(const ModularDeviceRecord &first, const ModularDeviceRecord &second) { // Compare the complete physical and authenticated identity without exposing credentials.
  return first.used && first.enabled && first.family == second.family && first.transport == second.transport && first.shuntReversed == second.shuntReversed && first.modbusUnitId == second.modbusUnitId && !strcmp(first.id, second.id) && !strcmp(first.type, second.type) && !strcmp(first.address, second.address) && !strcmp(first.serial, second.serial) && !strcmp(first.keyHex, second.keyHex) && !strcmp(first.pairingPin, second.pairingPin); // Treat a changed endpoint or credential as a different live identity.
}
const ModularDeviceRecord *findModularDevice(const char *id) { // Find a registered canonical identity without exposing its private key.
  if (!id || !id[0]) return nullptr; // Reject an empty lookup.
  for (const ModularDeviceRecord &record : modularDevices) if (record.used && !strcmp(record.id, id)) return &record; // Return only an active exact identity match.
  return nullptr; // Report that no registered record owns this identity.
}

const ModularDeviceRecord *findModularBluetoothDevice(const char *address) { // Find an enabled optional Victron Bluetooth identity.
  if (!address || !address[0]) return nullptr; // Reject an empty Bluetooth lookup.
  for (const ModularDeviceRecord &record : modularDevices) if (record.used && record.enabled && record.transport == ModularDeviceTransport::BLUETOOTH_LE && !strcasecmp(record.address, address)) return &record; // Return only an enabled exact BLE identity.
  return nullptr; // Report that no optional BLE record owns this address.
}

const char *modularDeviceFamilyText(ModularDeviceFamily family) { // Return the stable family label used by the settings API.
  switch (family) {
    case ModularDeviceFamily::VICTRON_SMARTSOLAR: return "Victron SmartSolar";
    case ModularDeviceFamily::LOCAL_IO: return "Local equipment";
    case ModularDeviceFamily::JBD_BATTERY: return "JBD";
    case ModularDeviceFamily::VICTRON_SMARTSHUNT: return "Victron SmartShunt";
    case ModularDeviceFamily::PZEM_AC: return "PZEM AC meter";
    case ModularDeviceFamily::PZEM_DC: return "PZEM DC meter";
    case ModularDeviceFamily::JRTH424_ENVIRONMENT: return "JRTH424 environment sensor";
    case ModularDeviceFamily::XY_MD02_ENVIRONMENT: return "XY-MD02 environment sensor"; // Keep setup and readback model names identical.
    default: return "Morningstar";
  }
}

const char *modularDeviceTransportText(ModularDeviceTransport transport) { // Return the stable transport label used by the settings API.
  switch (transport) { // Select the configured transport label.
    case ModularDeviceTransport::ETHERNET: return "Ethernet"; // Format the wired network path.
    case ModularDeviceTransport::BLUETOOTH_LE: return "Bluetooth LE"; // Format the encrypted Bluetooth path.
    case ModularDeviceTransport::BOARD_IO: return "Board I/O";
    case ModularDeviceTransport::USB: return "USB"; // Format the FTDI or VE.Direct path.
    case ModularDeviceTransport::RS485: return "RS485"; // Format the PZEM-016 bus path.
    default: return "Unavailable"; // Keep an invalid persisted value visibly unavailable.
  }
}

String modularDeviceTelemetrySource(const char *id) { // Describe the configured source without claiming a live response.
  const ModularDeviceRecord *record = findModularDevice(id); // Select the exact registered identity.
  if (!record) return "hardware registration unavailable"; // Keep an unregistered default explicit.
  if (puhAddress(*record)) return "Renogy PUH Bluetooth"; // Keep the radio name separate from the wired remote.
  if (record->family == ModularDeviceFamily::LOCAL_IO) return "Configured board input/output";
  if (record->family == ModularDeviceFamily::JBD_BATTERY) return "Bluetooth battery readings";
  if (record->family == ModularDeviceFamily::VICTRON_SMARTSHUNT) return "Bluetooth shunt measurements";
  if (record->family == ModularDeviceFamily::PZEM_AC) return "RS485 Modbus PZEM-016 measurements";
  if (record->family == ModularDeviceFamily::PZEM_DC) return "RS485 Modbus PZEM-017 measurements";
  if (record->family == ModularDeviceFamily::JRTH424_ENVIRONMENT) return "RS485 Modbus JRTH424 temperature and humidity; response required";
  if (record->family == ModularDeviceFamily::XY_MD02_ENVIRONMENT) return "RS485 Modbus XY-MD02 temperature and humidity"; // Identify the connected instrument in diagnostics.
  if (isProStarEthernet(record->type, record->transport)) return "EMC-1 Ethernet Modbus TCP; response required";
  if (record->transport == ModularDeviceTransport::ETHERNET) return "Ethernet Modbus TCP; response required"; // Describe the measured-response boundary.
  if (record->transport == ModularDeviceTransport::BLUETOOTH_LE) return "Bluetooth LE telemetry; response required"; // Describe the encrypted-Bluetooth boundary.
  return record->family == ModularDeviceFamily::VICTRON_SMARTSOLAR ? "VE.Direct USB; response required" : "UMC-1 USB Modbus RTU; response required"; // Keep USB roles distinct.
}

static bool canonicalLocalOutput(const char *id); // Resolve the registered owner of each system-wide local function.
String modularDevicesJson() { // Serialize registered hardware records and explicit offline state for the API and UI.
  String output = "[";
  bool first = true; // Track commas without producing malformed JSON.
  for (const ModularDeviceRecord &record : modularDevices) { // Visit each active registration.
    if (!record.used) continue; // Skip empty slots while preserving fixed storage bounds.
    const ControllerState *state = findController(record.id); // Read the matching controller state when the inventory exists.
    const BatteryState *pack = record.family==ModularDeviceFamily::JBD_BATTERY ? jbdReadingFor(record.id) : nullptr; // Resolve this instrument against its own transport.
    const bool fresh = record.family==ModularDeviceFamily::JBD_BATTERY ? pack && pack->jbdFresh() :
        puhAddress(record) ? record.enabled && renogyReadingFresh(record) : // A working relay board does not establish a radio connection.
        record.family == ModularDeviceFamily::LOCAL_IO ? record.enabled && boardOutputExpanderOnline() :
        record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT ? configuredShuntMeter(record.id) && configuredShuntMeter(record.id)->fresh() :
        (record.family == ModularDeviceFamily::PZEM_AC || record.family == ModularDeviceFamily::PZEM_DC) ? configuredPzemAcMeter(record.id) && configuredPzemAcMeter(record.id)->fresh() :
        isEnvironmentFamily(record.family) ? configuredEnvironmentSensor(record.id) && configuredEnvironmentSensor(record.id)->fresh() :
        state && state->lastSeenMs && millis() - state->lastSeenMs <= CONTROLLER_STALE_MS; // Distinguish live evidence from a configured identity.
    const float shuntRatingA = record.shuntRatingA; const bool shuntReversed = record.shuntReversed; // Read the authoritative per-instance fields already loaded from Settings.
    if (!first) output += ','; first = false; // Separate records in the array.
    const char *jbdHardwareId = record.family == ModularDeviceFamily::JBD_BATTERY ? record.jbdHardwareId : ""; // Publish each configured pack's own non-secret hardware identity.
    const uint8_t jbdSoftwareVersion = record.family == ModularDeviceFamily::JBD_BATTERY ? record.jbdSoftwareVersion : 0; // Publish each configured pack's own reported software revision.
    output += String("{\"id\":\"") + modularJsonEscape(record.id) + "\",\"name\":\"" + modularJsonEscape(record.name) + "\",\"type\":\"" + modularJsonEscape(record.type) + "\",\"role\":\"" + modularJsonEscape(record.role) + "\",\"monitored_role\":\"" + modularJsonEscape(record.role) + "\",\"icon\":\"" + modularJsonEscape(record.icon) + "\",\"family\":\"" + modularDeviceFamilyText(record.family) + "\",\"connection\":\"" + modularDeviceTransportText(record.transport) + "\",\"transport\":\"" + modularDeviceTransportText(record.transport) + "\",\"modbus_unit_id\":" + String(static_cast<unsigned int>(record.modbusUnitId)) + ",\"display_order\":" + String(record.displayOrder) + ",\"address\":\"" + modularJsonEscape(record.address) + "\",\"serial\":\"" + modularJsonEscape(record.serial) + "\",\"key_set\":" + (record.keyHex[0] ? "true" : "false") + (record.family==ModularDeviceFamily::JBD_BATTERY ? String(",\"jbd_hardware_id\":\"")+modularJsonEscape(jbdHardwareId)+"\",\"jbd_software_version\":"+String(static_cast<unsigned>(jbdSoftwareVersion)) : String()) + ",\"pairing_pin_set\":" + (record.pairingPin[0] ? "true" : "false") + ",\"controller_serial_set\":" + (record.serial[0] ? "true" : "false") + ",\"enabled\":" + (record.enabled ? "true" : "false") + (record.family == ModularDeviceFamily::LOCAL_IO ? (canonicalLocalOutput(record.id) ? ",\"system_role\":true" : ",\"system_role\":false") : "") + (record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT ? ",\"shunt_rating_a\":" + String(shuntRatingA, 3) + ",\"shunt_orientation\":\"" + String(shuntReversed ? "reversed" : "normal") + "\"" : "") + ",\"health\":\"" + (fresh ? (state ? healthText(state->health) : "online") : "offline") + "\",\"fresh\":" + (fresh ? "true" : "false") + ",\"telemetry_source\":\"" + modularJsonEscape(modularDeviceTelemetrySource(record.id)) + "\"}"; // Return public identity, monitored role, calibration and credential presence without exposing private values.
  }
  output += "]"; // Close the bounded registry array.
  return output; // Return the complete API fragment.
}

// Local equipment uses the existing versioned serial field for a bounded input,output pair.
bool localDeviceChannels(const ModularDeviceRecord &record, uint8_t &input, uint8_t &output) {
  unsigned in = 0, out = 0, low = 1, high = 1; char tail;
  if (record.family != ModularDeviceFamily::LOCAL_IO) return false;
  const int extended = sscanf(record.serial, "%u,%u,%u,%u%c", &in, &out, &low, &high, &tail);
  if (extended != 4 && sscanf(record.serial, "%u,%u%c", &in, &out, &tail) != 2) return false;
  if (in > 8 || out > 8 || low > 1 || high > 1) return false;
  input = in; output = out; return true;
}
bool localDeviceInputActiveLow(const ModularDeviceRecord &record) {
  if (!strcmp(record.id,"renogy")) return controllerConfig.vehiclePowerAvailableInputActiveLow;
  if (!strcmp(record.id,"generator")) return controllerConfig.generatorRunningInputActiveLow;
  if (!strcmp(record.id,"inverter")) return controllerConfig.aAcPresentInputActiveLow;
  unsigned in=0,out=0,low=PinMap::INPUT_ACTIVE_LOW,high=1;
  sscanf(record.serial,"%u,%u,%u,%u",&in,&out,&low,&high); return low!=0;
}
bool localDeviceOutputActiveHigh(const ModularDeviceRecord &record) {
  if (!strcmp(record.id,"generator")) return controllerConfig.generatorCommandActiveHigh;
  if (!strcmp(record.id,"ac_charger")) return controllerConfig.acChargerOutputActiveHigh;
  unsigned in=0,out=0,low=1,high=controllerConfig.automationOutputsActiveHigh;
  sscanf(record.serial,"%u,%u,%u,%u",&in,&out,&low,&high); return high!=0;
}
void resetInverterRemoteRuntimeAfterConfigurationApplied(const ControllerConfiguration &previousConfiguration) {
  const bool inverterConfigurationChanged =
      previousConfiguration.inverterRemote.mode != controllerConfig.inverterRemote.mode ||
      previousConfiguration.inverterRemote.automaticSocEnabled != controllerConfig.inverterRemote.automaticSocEnabled ||
      previousConfiguration.inverterRemote.pulseDurationMs != controllerConfig.inverterRemote.pulseDurationMs ||
      previousConfiguration.inverterRemote.feedbackTimeoutMs != controllerConfig.inverterRemote.feedbackTimeoutMs ||
      previousConfiguration.inverterOutputChannel != controllerConfig.inverterOutputChannel ||
      previousConfiguration.inverterFeedbackEnabled != controllerConfig.inverterFeedbackEnabled ||
      previousConfiguration.aAcPresentInputChannel != controllerConfig.aAcPresentInputChannel ||
      previousConfiguration.aAcPresentInputActiveLow != controllerConfig.aAcPresentInputActiveLow;
  if (!inverterConfigurationChanged || inverterRemoteState.pulseActive ||
      inverterRemoteState.pulseAwaitingFeedback) return;
  inverterRemoteState.targetKnown = false;
  inverterRemoteState.feedbackWaitActive = false;
  inverterRemoteState.feedbackFailureNotified = false;
  strlcpy(inverterRemoteState.reason, "Inverter configuration applied; policy state will be re-established from current feedback", sizeof(inverterRemoteState.reason));
}
bool prepareInverterRemoteConfigurationChange(const ControllerConfiguration &next, String &error) {
  const bool interfaceChanged = next.inverterRemote.mode != controllerConfig.inverterRemote.mode ||
      next.inverterRemote.pulseDurationMs != controllerConfig.inverterRemote.pulseDurationMs ||
      next.inverterRemote.feedbackTimeoutMs != controllerConfig.inverterRemote.feedbackTimeoutMs ||
      next.inverterOutputChannel != controllerConfig.inverterOutputChannel ||
      next.inverterFeedbackEnabled != controllerConfig.inverterFeedbackEnabled ||
      next.aAcPresentInputChannel != controllerConfig.aAcPresentInputChannel ||
      next.aAcPresentInputActiveLow != controllerConfig.aAcPresentInputActiveLow; // Keep every real electrical change subject to idle-output readback.
  if (!interfaceChanged) return true;
  if (inverterRemoteState.pulseActive || inverterRemoteState.pulseAwaitingFeedback ||
      (inverterRemoteState.outputKnown && inverterRemoteState.outputRequestedOn)) {
    error = "Release the inverter remote output and wait for any pulse to finish before changing its configuration.";
    return false;
  }
  const ModularDeviceRecord *record = findModularDevice("inverter");
  uint8_t input = 0, output = 0;
  if (record && record->enabled && record->family == ModularDeviceFamily::LOCAL_IO &&
      !strcmp(record->type, "Inverter") && localDeviceChannels(*record, input, output) && output) {
    bool level = false;
    const bool activeHigh = localDeviceOutputActiveHigh(*record);
    if (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown ||
        !readBoardOutput(output, level)) {
      error = "Inverter output command, latch, or pin readback is unavailable; configuration changes are blocked until all are known.";
      return false;
    }
    if (localIoState.outputRequestedHigh[output - 1] == activeHigh ||
        level == activeHigh || localIoState.outputPinHigh[output - 1] == activeHigh) {
      error = "Release the inverter remote output and confirm its command, latch, and pin are inactive before changing its configuration.";
      return false;
    }
  }
  return true;
}
static bool canonicalLocalInput(const char *id) {
  return !strcmp(id, "renogy") || !strcmp(id, "generator") || !strcmp(id, "inverter");
}
static bool canonicalLocalOutput(const char *id) {
  return !strcmp(id, "renogy") || !strcmp(id, "ac_charger") || !strcmp(id, "generator") || !strcmp(id, "inverter");
}
static bool effectiveLocalDeviceChannels(const ModularDeviceRecord &record, uint8_t &input, uint8_t &output) { // Resolve the same active channels used by existing Settings synchronization.
  if (!localDeviceChannels(record, input, output)) return false; // Reject an invalid stored mapping before inspecting its live mirror.
  if (!record.enabled) return true; // Preserve disabled-device assignments without claiming active channels.
  if (!strcmp(record.id, "renogy")) { input = controllerConfig.vehiclePowerAvailableInputChannel; output = controllerConfig.renogyOutputChannel; } // Capture the active vehicle charger mapping.
  else if (!strcmp(record.id, "ac_charger")) { input = 0; output = controllerConfig.acChargerOutputChannel; } // Capture the active AC charger mapping.
  else if (!strcmp(record.id, "inverter")) { input = controllerConfig.aAcPresentInputChannel; output = controllerConfig.inverterOutputChannel; } // Capture the active inverter mapping.
  else if (!strcmp(record.id, "generator")) { input = controllerConfig.generatorRunningInputChannel; output = controllerConfig.generatorOutputChannel; } // Capture the active generator mapping.
  return input <= 8 && output <= 8; // Validate projected channels before reading the board feedback arrays.
}
bool registeredDeviceIoCompatible(const ControllerConfiguration &configuration, const ModularDeviceRecord *candidate) {
  bool inputs[9] = {}, outputs[9] = {};
  auto claim = [](bool *bank, uint8_t channel) {
    if (!channel) return true;
    if (channel > 8 || bank[channel]) return false;
    bank[channel] = true;
    return true;
  };
  if (!configuration.validTransferMap() || !claim(outputs, configuration.transfer.inverter) || !claim(outputs, configuration.transfer.linePower)) return false; // Reserve the pair before checking registry owners.
  for (uint8_t channel : {configuration.inverterOutputChannel, configuration.atsTransferAssistOutputChannel,
      configuration.acChargerOutputChannel, configuration.camperDcMasterOutputChannel,
      configuration.fanOutputChannel, configuration.renogyOutputChannel,
      configuration.generatorOutputChannel, configuration.spareOutputChannel, configuration.furnace.outputChannel}) { // Count every furnace assignment against the same eight physical outputs.
    if (!claim(outputs, channel)) return false;
  }
  for (uint8_t channel : {configuration.aAcPresentInputChannel, configuration.bAcPresentInputChannel,
      configuration.atsPositionAInputChannel, configuration.atsPositionBInputChannel,
      configuration.vehiclePowerAvailableInputChannel, configuration.generatorRunningInputChannel,
      configuration.spareInput1Channel, configuration.spareInput2Channel, configuration.camperAcPresentInputChannel}) {
    if (!claim(inputs, channel)) return false;
  }
  auto add = [&](const ModularDeviceRecord &record) {
    if (!record.enabled || record.family != ModularDeviceFamily::LOCAL_IO) return true;
    uint8_t input = 0, output = 0;
    if (!localDeviceChannels(record, input, output)) return false;
    return (canonicalLocalInput(record.id) || claim(inputs, input)) &&
        (canonicalLocalOutput(record.id) || claim(outputs, output));
  };
  for (const auto &record : modularDevices) {
    if ((!candidate || strcmp(record.id, candidate->id)) && !add(record)) return false;
  }
  return !candidate || add(*candidate);
}
static bool projectLocalDeviceMapping(const ModularDeviceRecord &record, ControllerConfiguration &next, uint8_t &input, uint8_t &output, unsigned &low, unsigned &high, String &error) { // Resolve the existing local mapping into an isolated configuration.
  if (!localDeviceChannels(record, input, output)) { // Reject invalid board channels before projecting them.
    error = "Choose None or a channel from 1 to 8."; // Give the caller an actionable validation result.
    return false; // Preserve the unchanged candidate on invalid input.
  }
  const uint8_t activeInput = record.enabled ? input : 0; // Disabled equipment does not claim its input.
  const uint8_t activeOutput = record.enabled ? output : 0; // Disabled equipment does not claim its output.

  if (!strcmp(record.id, "renogy")) { // Preserve the existing vehicle-charger mapping.
    next.vehiclePowerAvailableInputChannel = activeInput; // Project its availability input.
    next.renogyOutputChannel = activeOutput; // Project its enable output.
  } else if (!strcmp(record.id, "ac_charger")) { // Preserve the existing AC-charger mapping.
    if (activeInput) { // The charger shares the established Source B availability input.
      error = "AC charger uses Line Power. No separate status input is needed."; // Explain the conflicting assignment.
      return false; // Do not invent a second status input.
    }
    next.acChargerOutputChannel = activeOutput; // Project the charger enable output.
  } else if (!strcmp(record.id, "inverter")) { // Preserve the existing inverter mapping.
    next.aAcPresentInputChannel = activeInput; // Project its Source A feedback input.
    next.inverterOutputChannel = activeOutput; // Project its remote-control output.
    next.inverterFeedbackEnabled = activeInput != 0; // Keep feedback enabled only when its input is assigned.
  } else if (!strcmp(record.id, "generator")) { // Preserve the existing generator mapping.
    next.generatorRunningInputChannel = activeInput; // Project its running feedback input.
    next.generatorOutputChannel = activeOutput; // Project its start output.
    next.generatorFeedbackEnabled = activeInput != 0; // Keep feedback enabled only when assigned.
    next.generatorInstalled = record.enabled; // Reflect the configured generator's enabled state.
  }

  unsigned parsedInput = 0, parsedOutput = 0; // Retain the parsed channel fields while reading optional polarity.
  low = localDeviceInputActiveLow(record); high = localDeviceOutputActiveHigh(record); // Preserve legacy two-field polarity defaults.
  sscanf(record.serial, "%u,%u,%u,%u", &parsedInput, &parsedOutput, &low, &high); // Use explicit saved polarity when present.
  if (!strcmp(record.id, "renogy")) next.vehiclePowerAvailableInputActiveLow = low != 0; // Project vehicle-source input polarity.
  else if (!strcmp(record.id, "ac_charger")) next.acChargerOutputActiveHigh = high != 0; // Project charger output polarity.
  else if (!strcmp(record.id, "inverter")) next.aAcPresentInputActiveLow = low != 0; // Project inverter feedback polarity.
  else if (!strcmp(record.id, "generator")) { // Preserve both generator signal polarities.
    next.generatorRunningInputActiveLow = low != 0; // Project running-feedback polarity.
    next.generatorCommandActiveHigh = high != 0; // Project start-output polarity.
  }

  return true; // Leave live outputs untouched while returning the projected mapping.
}
static bool inspectLocalMappingSafety(const ModularDeviceRecord &record, const ModularDeviceRecord *old, uint8_t input, uint8_t output, unsigned low, unsigned high, bool &mappingChanged, String &error) { // Check the existing physical safeguards without changing the candidate or live outputs.
  uint8_t oldInput = 0, oldOutput = 0; if (old) localDeviceChannels(*old, oldInput, oldOutput); // Inspect the previous mapping when one exists.
  mappingChanged = !old || oldInput != input || oldOutput != output || old->enabled != record.enabled || localDeviceInputActiveLow(*old) != (low != 0) || localDeviceOutputActiveHigh(*old) != (high != 0); // Detect any channel, enable or polarity change.
  if (mappingChanged && !strcmp(record.id, "inverter")) { // Preserve the existing inverter inactivity gate.
    bool outputLevel = false; // Read actual output state only when an old output exists.
    if (inverterRemoteState.pulseActive || inverterRemoteState.pulseAwaitingFeedback || (inverterRemoteState.outputKnown && inverterRemoteState.outputRequestedOn) || (oldOutput && (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown || !readBoardOutput(oldOutput, outputLevel) || localIoState.outputRequestedHigh[oldOutput - 1] == localDeviceOutputActiveHigh(*old) || outputLevel == localDeviceOutputActiveHigh(*old) || localIoState.outputPinHigh[oldOutput - 1] == localDeviceOutputActiveHigh(*old)))) { error = "Release the inverter remote output and wait for any pulse to finish before changing its mapping."; return false; } // Require idle commands and confirmed inactive feedback.
  }
  if (mappingChanged && !strcmp(record.id, "generator") && (generatorState.commandOn || generatorState.running || (generatorState.phase != GeneratorPhase::OFF && generatorState.phase != GeneratorPhase::FAULT))) { error = "Stop the generator and wait for its sequence to finish before changing its setup."; return false; } // Keep running generator wiring fixed.
  if (old && localDeviceChannels(*old, oldInput, oldOutput) && oldOutput && (oldOutput != output || !record.enabled || localDeviceOutputActiveHigh(*old) != (high != 0)) && (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown || localIoState.outputRequestedHigh[oldOutput - 1] == localDeviceOutputActiveHigh(*old) || localIoState.outputLatchHigh[oldOutput - 1] == localDeviceOutputActiveHigh(*old) || localIoState.outputPinHigh[oldOutput - 1] == localDeviceOutputActiveHigh(*old))) { error = "Turn this device output off and verify its state before changing its assignment or disabling it."; return false; } // Require known inactive request, latch and physical-pin evidence for the previous output.
  if (record.enabled && output && (!old || !old->enabled || oldOutput != output || localDeviceOutputActiveHigh(*old) != (high != 0)) && (!localIoState.outputLatchKnown || !localIoState.outputPinsKnown || localIoState.outputRequestedHigh[output - 1] == (high != 0) || localIoState.outputLatchHigh[output - 1] == (high != 0) || localIoState.outputPinHigh[output - 1] == (high != 0))) { error = "The selected output must have a confirmed off state before assigning it or changing its polarity."; return false; } // Require inactive request, latch and physical-pin evidence under the new polarity.
  return true; // All physical checks passed without changing state.
}
static bool applyLocalDeviceMapping(const ModularDeviceRecord &record, String &error) { // Apply the existing physical safety gates before changing local wiring.
  uint8_t input = 0, output = 0; unsigned low = 0, high = 0; // Retain the proposed channels and polarities for comparison.
  ControllerConfiguration next = controllerConfig; // Work on a candidate until the existing safety checks pass.
  if (!projectLocalDeviceMapping(record, next, input, output, low, high, error)) return false; // Reject an invalid mapping without changing live state.
  const ModularDeviceRecord *old = findModularDevice(record.id); bool mappingChanged = false; // Compare against the currently registered device.
  if (!inspectLocalMappingSafety(record, old, input, output, low, high, mappingChanged, error)) return false; // Keep the existing physical output checks.
  if (!mappingChanged) { // Editing labels or icons must preserve the owner's choice to ignore wired feedback.
    next.inverterFeedbackEnabled = controllerConfig.inverterFeedbackEnabled; // Retain a deliberately disabled inverter input.
    next.generatorFeedbackEnabled = controllerConfig.generatorFeedbackEnabled; // Keep the same policy for Generator.
  } // Actual wiring edits still use the validated projection.
  if (mappingChanged && !strcmp(record.id, "inverter")) next.inverterRemote.automaticSocEnabled = false; // A wiring change returns control to manual, independent of display-name edits.
  if (!registeredDeviceIoCompatible(next, &record)) { error = "An input or output is assigned to another Solstice role. Choose a free channel or None."; return false; } // Keep the existing single-device conflict gate.
  controllerConfig = next;
  if (mappingChanged) {
    resetLocalIoInputEvidence();
    if (!strcmp(record.id, "inverter")) {
      inverterRemoteState.targetKnown = false;
      inverterRemoteState.feedbackWaitActive = false;
      inverterRemoteState.feedbackFailureNotified = false;
      strlcpy(inverterRemoteState.reason, "Inverter mapping changed; confirm its remote interface again", sizeof(inverterRemoteState.reason));
    }
  }
  return true;
}
String localDevicesJson() {
  String result="["; bool first=true;
  for (const auto &record : modularDevices) {
    uint8_t in=0,out=0; if (!effectiveLocalDeviceChannels(record,in,out)) continue; // Use the same commissioned channels as the trend recorder.
    if (!first) result+=','; first=false;
    const bool known=record.enabled && in && localIoState.inputDebouncedKnown[in-1];
    const bool active=known && (localIoState.inputDebouncedHigh[in-1] != localDeviceInputActiveLow(record));
    result+=String("{\"id\":\"")+record.id+"\",\"input\":"+in+",\"output\":"+out+
      ",\"control_mode\":\""+(record.controlMode > 0 ? "on" : record.controlMode < 0 ? "off" : "auto")+"\""+
      ",\"enabled\":"+(record.enabled?"true":"false")+",\"feedback_known\":"+(known?"true":"false")+
      ",\"active\":"+(known?(active?"true":"false"):"null")+
      ",\"command_on\":"+(record.enabled&&out?(localIoState.outputRequestedHigh[out-1]==localDeviceOutputActiveHigh(record)?"true":"false"):"null")+
      ",\"latch_on\":"+(record.enabled&&out&&localIoState.outputLatchKnown?(localIoState.outputLatchHigh[out-1]==localDeviceOutputActiveHigh(record)?"true":"false"):"null")+
      ",\"pin_on\":"+(record.enabled&&out&&localIoState.outputPinsKnown?(localIoState.outputPinHigh[out-1]==localDeviceOutputActiveHigh(record)?"true":"false"):"null")+"}";
  }
  return result+']';
}

// Bridge the existing commissioned drivers to the shared configuration records.
// Independent SmartShunt instances route through the existing stable-ID receiver.
static bool projectCanonicalDeviceConnection(const ModularDeviceRecord &record, ControllerConfiguration &next, String &error) { // Project existing canonical connection fields without touching live transports.
  if (!strcmp(record.id, "jbd")) { // Preserve the existing battery identity mapping.
    if (record.enabled) strlcpy(next.jbdMac, record.address, sizeof(next.jbdMac)); else next.jbdMac[0] = 0; // Use the saved address only while the battery record is enabled.
    strlcpy(next.jbdHardwareId, record.jbdHardwareId, sizeof(next.jbdHardwareId)); next.jbdSoftwareVersion = record.jbdSoftwareVersion; // Keep hardware identity and software revision on the protected primary only.
  } else if (!strcmp(record.id, "TriStar60")) { // Preserve the existing TriStar connection mapping.
    if (!record.enabled) { next.TriStar60Ip[0] = 0; next.TriStar60Enabled = false; return true; } // Release the live mirror while retaining the disabled record's address.
    IPAddress peer; if (!peer.fromString(record.address)) { error = "Enter a valid TriStar network address."; return false; } // Reject malformed controller addresses.
    strlcpy(next.TriStar60Ip, record.address, sizeof(next.TriStar60Ip)); next.TriStar60Enabled = record.enabled; // Project the configured address and service selection.
  } else if (!strcmp(record.id, "ProStar40")) { // Preserve the existing ProStar connection mapping.
    if (!record.enabled) { next.ProStar40UsbIdentity[0] = 0; next.ProStar40Enabled = false; return true; } // Release the live USB mirror while retaining the disabled record's identity.
    if (record.transport == ModularDeviceTransport::USB) { // Only a USB connection owns the legacy cable mirror.
      if (strlen(record.address) >= sizeof(next.ProStar40UsbIdentity)) { error = "The UMC-1 cable identity is too long."; return false; } // Refuse a truncated cable identity.
      strlcpy(next.ProStar40UsbIdentity, record.address, sizeof(next.ProStar40UsbIdentity)); // Project the configured cable identity.
    } else next.ProStar40UsbIdentity[0] = 0; // A wired EMC-1 connection does not own the former USB identity mirror.
    next.ProStar40Enabled = record.enabled; // Project the configured service selection.
  } else if (!strcmp(record.id, "SmartSolar30")) { // Preserve the existing SmartSolar connection mapping.
    if (!record.enabled) { next.SmartSolar30Mac[0][0] = 0; next.SmartSolar30KeyHex[0][0] = 0; next.SmartSolar30PairingPin[0] = 0; next.SmartSolar30VeSerial[0][0] = 0; return true; } // Clear only live mirrors and keep the disabled registry identity intact.
    if (record.transport == ModularDeviceTransport::BLUETOOTH_LE) { // Project the private Bluetooth identity when it owns the connection.
      strlcpy(next.SmartSolar30Mac[0], record.address, sizeof(next.SmartSolar30Mac[0])); // Copy the configured radio address.
      strlcpy(next.SmartSolar30KeyHex[0], record.keyHex, sizeof(next.SmartSolar30KeyHex[0])); // Copy the configured advertisement key.
      strlcpy(next.SmartSolar30PairingPin, record.pairingPin, sizeof(next.SmartSolar30PairingPin)); // Updating Bluetooth credentials leaves a separately saved VE.Direct cable identity intact.
    } else { next.SmartSolar30Mac[0][0] = 0; next.SmartSolar30KeyHex[0][0] = 0; next.SmartSolar30PairingPin[0] = 0; strlcpy(next.SmartSolar30VeSerial[0], record.serial, sizeof(next.SmartSolar30VeSerial[0])); } // Keep only the active VE.Direct identity mirror.
  }
  return true; // A noncanonical instance remains represented by its registry record.
}
static bool applyCanonicalDeviceConnection(const ModularDeviceRecord &record, String &error) {
  if (record.family == ModularDeviceFamily::PZEM_DC && strcmp(record.role, "Camper DC loads") && strcmp(record.role, "Additional DC circuit")) {
    error = "Choose Camper DC loads or Additional DC circuit."; return false;
  }
  if (record.enabled && !strcmp(record.role, "Camper DC loads") &&
      (record.family == ModularDeviceFamily::PZEM_DC || record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT)) {
    for (const auto &other : modularDevices) if (other.used && other.enabled && strcmp(other.id, record.id) &&
        !strcmp(other.role, "Camper DC loads") && (other.family == ModularDeviceFamily::PZEM_DC || other.family == ModularDeviceFamily::VICTRON_SMARTSHUNT)) {
      error = "Another meter already measures Camper DC loads."; return false;
    }
  }
  if (record.family == ModularDeviceFamily::LOCAL_IO) return applyLocalDeviceMapping(record,error);
  if (!strcmp(record.id, "jbd")) {
    const bool changed = strcasecmp(controllerConfig.jbdMac,record.enabled ? record.address : "") || // Compare the previous address before installing the replacement.
      strcmp(controllerConfig.jbdHardwareId,record.jbdHardwareId) || controllerConfig.jbdSoftwareVersion!=record.jbdSoftwareVersion; // A model-only correction must also invalidate the old control identity.
    if (!projectCanonicalDeviceConnection(record,controllerConfig,error)) return false; // Mirror all identity fields once for the compatibility reader.
    if (!record.enabled || changed) requestJbdConnectionRefresh(); // A disabled record must also retire a pending connection even when its mirror is empty.
    return true; // Display-only edits keep the existing connection.
  } else if (record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT) {
    // Identity belongs to the physical shunt; purpose selects the existing measured branch.
    const bool inverter = smartShuntRoleIsInverterDc(record.role); // Route both inverter role spellings to the existing dedicated state.
    const bool additional = smartShuntRoleIsIndependent(record.role); // Keep every other supported role on its independent instance state.
    if (!smartShuntRoleIsValid(record.role)) { error = "Choose what this shunt measures."; return false; }
    const ModularDeviceRecord *prior = findModularDevice(record.id);
    const char *previousAddress = prior ? prior->address : record.address;
    const char *occupied = inverter ? controllerConfig.inverterShuntMac : controllerConfig.smartShuntMac;
    if (!additional && record.enabled && occupied[0] && strcasecmp(occupied, previousAddress) && strcasecmp(occupied, record.address)) {
      error = "Another shunt already measures this circuit. Change its assignment first."; return false;
    }
    const bool reversed = prior && prior->shuntReversed != record.shuntReversed; // Discard samples decoded in the old orientation.
    const bool wasDc = controllerConfig.smartShuntMac[0] && !strcasecmp(controllerConfig.smartShuntMac, previousAddress);
    const bool wasInverter = controllerConfig.inverterShuntMac[0] && !strcasecmp(controllerConfig.inverterShuntMac, previousAddress);
    if (wasDc && (inverter || additional || !record.enabled)) { controllerConfig.smartShuntMac[0] = 0; controllerConfig.smartShuntKeyHex[0] = 0; dcLoadMeterState = DcLoadMeterState{}; smartShuntBluetoothSignals[0] = RadioSignal{}; }
    if (wasInverter && (!inverter || additional || !record.enabled)) { controllerConfig.inverterShuntMac[0] = 0; controllerConfig.inverterShuntKeyHex[0] = 0; controllerConfig.inverterShuntEnabled = false; inverterLoadMeterState = InverterLoadMeterState{}; smartShuntBluetoothSignals[1] = RadioSignal{}; }
    if (additional) {
      if (reversed || !prior || !record.enabled || strcmp(prior->address, record.address) || strcmp(prior->keyHex, record.keyHex) || strcmp(prior->role, record.role)) forgetAdditionalShunt(record.id);
      return true;
    }
    forgetAdditionalShunt(record.id);
    if (record.enabled && inverter) {
      if (reversed || strcasecmp(controllerConfig.inverterShuntMac, record.address) || strcmp(controllerConfig.inverterShuntKeyHex, record.keyHex)) { inverterLoadMeterState = InverterLoadMeterState{}; smartShuntBluetoothSignals[1] = RadioSignal{}; }
      strlcpy(controllerConfig.inverterShuntMac, record.address, sizeof(controllerConfig.inverterShuntMac));
      strlcpy(controllerConfig.inverterShuntKeyHex, record.keyHex, sizeof(controllerConfig.inverterShuntKeyHex));
      controllerConfig.inverterShuntEnabled = true;
    } else if (record.enabled) {
      if (reversed || strcasecmp(controllerConfig.smartShuntMac, record.address) || strcmp(controllerConfig.smartShuntKeyHex, record.keyHex)) { dcLoadMeterState = DcLoadMeterState{}; smartShuntBluetoothSignals[0] = RadioSignal{}; }
      strlcpy(controllerConfig.smartShuntMac, record.address, sizeof(controllerConfig.smartShuntMac));
      strlcpy(controllerConfig.smartShuntKeyHex, record.keyHex, sizeof(controllerConfig.smartShuntKeyHex));
    }
    if (prior && strcmp(prior->role, record.role)) logEvent("info", "devices", String("Shunt ") + record.id + " now measures " + record.role); // Record the actual routing change without exposing credentials.
  } else return projectCanonicalDeviceConnection(record, controllerConfig, error); // Reuse the existing identity mapping for all other device families.
  return true;
}

static bool restoreMissingPersistedLocalRecords(uint16_t persistedCount) {
  if (!preferences.isKey("dev_count") || persistedCount <= modularDevices.size() || !registryPersistenceSafe) return false;
  bool restored = false;
  auto addLocal = [&](const char *id, const char *type, const char *name, const char *role, const char *icon,
                      bool enabled, uint8_t input, uint8_t output, bool inputActiveLow, bool outputActiveHigh) {
    if (!enabled || findModularDevice(id) || input > 8 || !output || output > 8) return;
    ModularDeviceRecord record{};
    record.used = true; record.enabled = true; record.family = ModularDeviceFamily::LOCAL_IO;
    record.transport = ModularDeviceTransport::BOARD_IO; record.modbusUnitId = 1;
    strlcpy(record.id, id, sizeof(record.id)); strlcpy(record.type, type, sizeof(record.type));
    strlcpy(record.name, name, sizeof(record.name)); strlcpy(record.role, role, sizeof(record.role));
    strlcpy(record.icon, icon, sizeof(record.icon)); strlcpy(record.address, "board", sizeof(record.address));
    snprintf(record.serial, sizeof(record.serial), "%u,%u,%u,%u", input, output,
             inputActiveLow ? 1U : 0U, outputActiveHigh ? 1U : 0U);
    modularDevices.push_back(record); invalidateMorningstarRegistryEpoch(); restored = true; // Mark each recovered runtime registration as a new registry generation.
  };
  // A count larger than the validated live registry is the explicit evidence
  // of a previously attempted record write. Restore only roles represented by
  // persisted configuration keys; never seed an empty installation.
  const bool linePowerKeysProveRecord = preferences.isKey("shore_do") || preferences.isKey("ac_charger_do");
  if (linePowerKeysProveRecord) {
    addLocal("ac_charger", "AC Charger", "VEVOR AC Charger", "AC battery charging", "charger", true,
             0, controllerConfig.acChargerOutputChannel,
             PinMap::INPUT_ACTIVE_LOW, controllerConfig.acChargerOutputActiveHigh);
  }
  const bool renogyKeysProveRecord = preferences.isKey("renogy_di") && preferences.isKey("renogy_do");
  if (renogyKeysProveRecord) {
    addLocal("renogy", "Renogy", "Renogy", "Vehicle charging", "truck", true,
             preferences.getUChar("renogy_di", 0), preferences.getUChar("renogy_do", 0),
             preferences.getBool("renogy_low", PinMap::INPUT_ACTIVE_LOW), controllerConfig.automationOutputsActiveHigh);
  }
  const bool inverterKeysProveRecord = preferences.isKey("inverter_di") && preferences.isKey("inverter_do");
  if (inverterKeysProveRecord) {
    addLocal("inverter", "Inverter", "Inverter", "Inverter AC", "inverter", true,
             preferences.getUChar("inverter_di", 0), preferences.getUChar("inverter_do", 0),
             preferences.getBool("inverter_low", PinMap::INPUT_ACTIVE_LOW), controllerConfig.automationOutputsActiveHigh);
  }
  const uint8_t savedGeneratorInput = preferences.getUChar("generator_di", 0);
  const uint8_t savedGeneratorOutput = preferences.getUChar("generator_do", 0);
  const bool generatorPresenceProvesRecord = preferences.isKey("gen_installed") ?
      preferences.getBool("gen_installed", false) : (savedGeneratorInput && savedGeneratorOutput);
  if (generatorPresenceProvesRecord && savedGeneratorInput && savedGeneratorOutput) {
    addLocal("generator", "Generator", "Generator", "Generator", "generator", true,
             savedGeneratorInput, savedGeneratorOutput,
             preferences.getBool("generator_low", PinMap::INPUT_ACTIVE_LOW),
             preferences.getBool("gen_active_hi", PinMap::OUTPUT_ACTIVE_HIGH));
    if (findModularDevice("generator")) {
      controllerConfig.generatorInstalled = true;
      controllerConfig.generatorFeedbackEnabled = savedGeneratorInput != 0;
    }
  }
  if (restored) registrySchemaMigrationNeeded = true;
  return restored;
}



static bool compactSeedIoMap() {
  if (controllerConfig.transfer.dual()) return false; // An explicit contactor map must never regain legacy outputs.
  bool changed = false;
  auto setChannel = [&](uint8_t &current, uint8_t expected) {
    if (current != expected) { current = expected; changed = true; }
  };
  setChannel(controllerConfig.inverterOutputChannel, PinMap::INVERTER_REMOTE);
  setChannel(controllerConfig.atsTransferAssistOutputChannel, PinMap::ATS_B_TO_A_TRANSFER_ASSIST);
  setChannel(controllerConfig.acChargerOutputChannel, PinMap::AC_CHARGER_SSR_ENABLE);
  setChannel(controllerConfig.camperDcMasterOutputChannel, PinMap::CAMPER_DC_MASTER);
  setChannel(controllerConfig.fanOutputChannel, PinMap::CABINET_FAN);
  setChannel(controllerConfig.renogyOutputChannel, PinMap::RENOGY_ENABLE);
  setChannel(controllerConfig.generatorOutputChannel, PinMap::GENERATOR_START);
  setChannel(controllerConfig.spareOutputChannel, PinMap::SPARE_OUTPUT);
  setChannel(controllerConfig.surplusHeatingChannel, 0);

  setChannel(controllerConfig.aAcPresentInputChannel, PinMap::A_AC_PRESENT);
  setChannel(controllerConfig.bAcPresentInputChannel, PinMap::B_AC_PRESENT);
  setChannel(controllerConfig.atsPositionAInputChannel, PinMap::ATS_POSITION_A);
  setChannel(controllerConfig.atsPositionBInputChannel, PinMap::ATS_POSITION_B);
  setChannel(controllerConfig.vehiclePowerAvailableInputChannel, PinMap::VEHICLE_POWER_AVAILABLE);
  setChannel(controllerConfig.generatorRunningInputChannel, PinMap::GENERATOR_FEEDBACK);
  setChannel(controllerConfig.spareInput1Channel, PinMap::SPARE_INPUT_1);
  setChannel(controllerConfig.spareInput2Channel, PinMap::SPARE_INPUT_2);
  controllerConfig.inverterFeedbackEnabled = true;

  auto syncRecord = [&](const char *id, uint8_t input, uint8_t output) {
    ModularDeviceRecord *record = nullptr;
    for (auto &item : modularDevices) {
      if (item.used && !strcmp(item.id, id)) { record = &item; break; }
    }
    if (!record || record->family != ModularDeviceFamily::LOCAL_IO) return;
    const bool inputLow = localDeviceInputActiveLow(*record);
    const bool outputHigh = localDeviceOutputActiveHigh(*record);
    char serial[sizeof(record->serial)] = {};
    snprintf(serial, sizeof(serial), "%u,%u,%u,%u", input, output,
             inputLow ? 1U : 0U, outputHigh ? 1U : 0U);
    if (strcmp(record->serial, serial)) {
      strlcpy(record->serial, serial, sizeof(record->serial));
      invalidateMorningstarRegistryEpoch(); // Publish each canonical local-wiring registry update to future readers.
      changed = true;
    }
  };
  syncRecord("inverter", controllerConfig.aAcPresentInputChannel, controllerConfig.inverterOutputChannel);
  syncRecord("ac_charger", 0, controllerConfig.acChargerOutputChannel);
  syncRecord("renogy", controllerConfig.vehiclePowerAvailableInputChannel, controllerConfig.renogyOutputChannel);
  syncRecord("generator", controllerConfig.generatorRunningInputChannel, controllerConfig.generatorOutputChannel);
  return changed;
}

static bool synchronizeCommissionedDeviceRecords() {
  bool migratedPresentationDefaults = false;
  const char *const legacyRenogyNames[] = {"Renogy", "Renogy60 DC Charger", "Renogy charger", "Renogy Charger", "Renogy DC-DC charger", "Vehicle charger"};
  const char *const legacyLinePowerNames[] = {"Shore charger", "Shore Charger", "Shore", "Shore charging", "Shore power charger", "Shore power", "Vevor100 Shore Charger", "VEVOR AC Charger"};
  auto isLegacyName = [](const char *value, const char *const *names, size_t count) {
    for (size_t index = 0; index < count; ++index) if (!strcasecmp(value, names[index])) return true;
    return false;
  };
  // Keep canonical wizard mappings aligned with edits made in the existing Settings controls.
  for (auto &item : modularDevices) if (item.enabled && item.family==ModularDeviceFamily::LOCAL_IO && (canonicalLocalInput(item.id) || canonicalLocalOutput(item.id))) {
    uint8_t in=0,out=0; if (!effectiveLocalDeviceChannels(item,in,out)) continue; // Keep invalid existing records intact instead of silently rewriting them.
    snprintf(item.serial,sizeof(item.serial),"%u,%u,%u,%u",in,out,localDeviceInputActiveLow(item),localDeviceOutputActiveHigh(item));
  }
  // Migrate only the old generated presentation defaults. A custom name or
  // icon is installation data and must remain untouched.
  for (auto &item : modularDevices) {
    if (!strcmp(item.id, "renogy")) {
      if (strcmp(item.type, "Renogy")) { strlcpy(item.type, "Renogy", sizeof(item.type)); migratedPresentationDefaults = true; }
      if (isLegacyName(item.name, legacyRenogyNames, sizeof(legacyRenogyNames) / sizeof(legacyRenogyNames[0])) && strcmp(item.name, "Renogy")) { strlcpy(item.name, "Renogy", sizeof(item.name)); migratedPresentationDefaults = true; }
      if (!item.icon[0] || !strcmp(item.icon, "solar")) { strlcpy(item.icon, "truck", sizeof(item.icon)); migratedPresentationDefaults = true; }
    } else if ((!strcmp(item.id, "shore") || !strcmp(item.id, "ac_charger")) && isLegacyName(item.name, legacyLinePowerNames, sizeof(legacyLinePowerNames) / sizeof(legacyLinePowerNames[0]))) {
      if (strcmp(item.id, "ac_charger")) { strlcpy(item.id, "ac_charger", sizeof(item.id)); migratedPresentationDefaults = true; }
      if (strcmp(item.type, "AC Charger")) { strlcpy(item.type, "AC Charger", sizeof(item.type)); migratedPresentationDefaults = true; }
      if (strcmp(item.name, "VEVOR AC Charger")) { strlcpy(item.name, "VEVOR AC Charger", sizeof(item.name)); migratedPresentationDefaults = true; }
      if (strcmp(item.role, "AC battery charging")) { strlcpy(item.role, "AC battery charging", sizeof(item.role)); migratedPresentationDefaults = true; }
      if (!item.icon[0] || !strcmp(item.icon, "solar")) { strlcpy(item.icon, "line_power", sizeof(item.icon)); migratedPresentationDefaults = true; }
    }
  }
  if (migratedPresentationDefaults) invalidateMorningstarRegistryEpoch(); // Invalidate any presentation-only runtime registry edits before importing identities.
  // Import exact saved identities, never guessed addresses or compiled replacements.
  auto importBluetooth = [&](const char *id, const char *type, const char *name, const char *role, const char *icon, const char *address, const char *key, bool enabled) {
    if (!address[0] || !modularMacAddress(address) || (!strcmp(type, "SmartShunt") && !modularHexKey(key))) return;
    ModularDeviceRecord *record = nullptr;
    for (auto &item : modularDevices) if (item.used && ((!strcmp(type, "SmartShunt") && !strcmp(item.type, type) && !strcasecmp(item.address, address)) || (strcmp(type, "SmartShunt") && !strcmp(item.id, id)))) { record = &item; break; }
    if (!record) {
      ModularDeviceRecord created{}; created.used = true;
      String importedId = id;
      for (uint16_t suffix = 2; findModularDevice(importedId.c_str()); ++suffix) importedId = String(id) + "-" + suffix;
      strlcpy(created.id, importedId.c_str(), sizeof(created.id)); strlcpy(created.type, type, sizeof(created.type));
      strlcpy(created.name, name, sizeof(created.name)); strlcpy(created.role, role, sizeof(created.role));
      strlcpy(created.icon, icon, sizeof(created.icon)); modularFamilyForName(type, created.family);
      modularDevices.push_back(created); invalidateMorningstarRegistryEpoch(); record = &modularDevices.back(); // Mark an imported runtime registration before its fields are completed.
    }
    record->enabled = enabled; record->transport = ModularDeviceTransport::BLUETOOTH_LE;
    strlcpy(record->address, address, sizeof(record->address)); strlcpy(record->keyHex, key, sizeof(record->keyHex));
    if (!strcmp(record->id, "jbd") && !strcmp(record->type, "JBD")) { strlcpy(record->jbdHardwareId, controllerConfig.jbdHardwareId, sizeof(record->jbdHardwareId)); record->jbdSoftwareVersion = controllerConfig.jbdSoftwareVersion; } // Keep legacy controller identity on the canonical imported pack only.
    invalidateMorningstarRegistryEpoch(); // Mark each imported runtime record update, including an unchanged identity replay.
  };
  importBluetooth("jbd", "JBD", "Battery", "House battery", "battery", controllerConfig.jbdMac, "", true);
  importBluetooth("dc_load_meter", "SmartShunt", "Camper DC loads", "Camper DC loads", "loads", controllerConfig.smartShuntMac, controllerConfig.smartShuntKeyHex, true);
  if (controllerConfig.inverterShuntEnabled) importBluetooth("inverter_load_meter", "SmartShunt", "Inverter", "Inverter AC loads", "loads", controllerConfig.inverterShuntMac, controllerConfig.inverterShuntKeyHex, true);
  const char *ids[] = {"TriStar60", "SmartSolar30", "ProStar40"};
  for (size_t index = 0; index < 3; ++index) {
    const char *address = index == 0 ? controllerConfig.TriStar60Ip : index == 1 ? controllerConfig.SmartSolar30Mac[0] : controllerConfig.ProStar40UsbIdentity;
    ModularDeviceRecord *record = nullptr;
    for (auto &item : modularDevices) if (item.used && !strcmp(item.id, ids[index])) { record = &item; break; }
    if (index == 2 && record && record->transport == ModularDeviceTransport::ETHERNET) continue;
    if (index == 1 && record && (!record->enabled || record->transport == ModularDeviceTransport::USB)) continue; // Preserve disabled and explicitly configured USB records, including their saved cable address and serial.
    const bool solarUsb = index == 1 && !record && !address[0] && controllerConfig.SmartSolar30VeSerial[0][0]; // Import the legacy cable only when it is the sole configured connection.
    if (solarUsb) address = controllerConfig.SmartSolar30VeSerial[0];
    if (!address[0]) continue;
    if (index == 1 && !solarUsb && (!modularMacAddress(address) || !modularHexKey(controllerConfig.SmartSolar30KeyHex[0]))) continue;
    if (!record) {
      ModularDeviceRecord created{}; created.used = true;
      strlcpy(created.id, ids[index], sizeof(created.id)); strlcpy(created.type, ids[index], sizeof(created.type));
      strlcpy(created.name, ids[index], sizeof(created.name)); strlcpy(created.role, "Solar charging", sizeof(created.role));
      created.family = index == 1 ? ModularDeviceFamily::VICTRON_SMARTSOLAR : ModularDeviceFamily::MORNINGSTAR;
      modularDevices.push_back(created); invalidateMorningstarRegistryEpoch(); record = &modularDevices.back(); // Mark an imported runtime registration before its fields are completed.
    }
    record->transport = index == 0 ? ModularDeviceTransport::ETHERNET : index == 1 && !solarUsb ? ModularDeviceTransport::BLUETOOTH_LE : ModularDeviceTransport::USB;
    strlcpy(record->address, address, sizeof(record->address));
    if (index == 1) {
      strlcpy(record->keyHex, controllerConfig.SmartSolar30KeyHex[0], sizeof(record->keyHex));
      strlcpy(record->pairingPin, controllerConfig.SmartSolar30PairingPin, sizeof(record->pairingPin));
      if (solarUsb) strlcpy(record->serial, controllerConfig.SmartSolar30VeSerial[0], sizeof(record->serial)); // Only a USB cable serial is available in the legacy fields. Preserve an existing Bluetooth serial and leave a new one unknown.
    }
    else record->enabled = index == 0 ? controllerConfig.TriStar60Enabled : controllerConfig.ProStar40Enabled && record->modbusUnitId >= 1 && record->modbusUnitId <= 247;
    invalidateMorningstarRegistryEpoch(); // Mark each imported commissioned-record update before drivers consume it.
  }
  return migratedPresentationDefaults;
}

static const char *fixedDevicePurpose(const char *type) { // Derive the saved job from the driver's immutable product identity.
  if (!strcmp(type, "SmartShunt") || !strcmp(type, "PZEM-017") || isEnvironmentType(type)) return nullptr; // These three instruments need a validated user selection.
  if (!strcmp(type, "JBD")) return "House battery"; // The independent bank-monitor selection determines which readings drive charging.
  if (!strcmp(type, "PZEM-016")) return "AC power monitoring"; // The AC meter does not own a selectable DC circuit.
  if (!strcmp(type, "Inverter")) return "AC loads"; // The installed inverter owns the conversion path.
  if (!strcmp(type, "Generator")) return "Generator"; // The generator sequence has a single owner.
  if (!strcmp(type, "Renogy")) return "Vehicle charging"; // Charge from the vehicle is distinct from the cord charger.
  if (!strcmp(type, "AC Charger")) return "AC battery charging"; // Keep this source separate from solar.
  if (!strcmp(type, "TriStar60") || !strcmp(type, "SmartSolar30") || !strcmp(type, "ProStar40") || !strcmp(type, "SunSaverMPPT")) return "Solar charging"; // Known solar drivers own their production.
  return nullptr; // Never guess a purpose for a future type.
} // End immutable purposes.

static bool modularTransportOwnershipConflicts(const ModularDeviceRecord &first, const ModularDeviceRecord &second) { // Compare only active owners of a physical connection.
  if (!first.used || !second.used || !first.enabled || !second.enabled) return false; // Disabling a device releases its address.
  const char *left=radioEndpoint(first), *right=radioEndpoint(second); // Compare wired PUH and other Bluetooth owners together.
  if (left && right) return left[0] && !strcasecmp(left,right); // The same radio cannot report for two devices.
  if (first.transport != second.transport || first.transport == ModularDeviceTransport::BOARD_IO) return false; // Relay assignments have their own conflict checks.
  const bool firstRs485 = isRs485MeasurementType(first.type), secondRs485 = isRs485MeasurementType(second.type); // Match the shared RS485 measurement policy.
  if (firstRs485 && secondRs485 && first.transport == ModularDeviceTransport::RS485) return first.modbusUnitId == second.modbusUnitId; // A unit can have only one enabled measurement owner, regardless of address labels.
  return first.address[0] && second.address[0] && !strcasecmp(first.address, second.address); // Other active devices cannot own the same physical endpoint.
}
bool addModularDevice(const String &familyText, const String &name, const String &transportText, const String &addressText, const String &keyHex, const String &pairingPin, const String &serial, const String &displayName, const String &role, const String &icon, const String &modbusUnitIdText, String &error, bool *applied, const float *ratingA, const bool *reversed, const char *jbdModel, uint8_t jbdRevision) { // Validate and persist one allow-listed hardware identity and RTU address.
  if (applied) *applied = false; // A validation rejection leaves the live registry unchanged.
  if (displayName.length() >= 48 || role.length() >= 32 || !validDeviceIcon(icon)) { error = "Check the device name, assignment and icon."; return false; }
  ModularDeviceFamily family = ModularDeviceFamily::MORNINGSTAR; // Start with a safe family value.
  ModularDeviceTransport transport = ModularDeviceTransport::ETHERNET; // Start with a safe transport value.
  if (!modularFamilyForName(name, family)) { error = "Choose a supported device."; return false; } // Reject unsupported identities.
  if (familyText.length() && familyText != modularDeviceFamilyText(family)) { error = "family does not match the selected hardware identity"; return false; } // Reject a mismatched product-family claim.
  if (!modularTransportForText(transportText, transport)) { error = "transport must be Ethernet, Bluetooth LE, USB, Board I/O, or RS485"; return false; } // Reject unsupported transports.
  if ((name == "TriStar60" && (family != ModularDeviceFamily::MORNINGSTAR || transport != ModularDeviceTransport::ETHERNET)) || (name == "SmartSolar30" && family != ModularDeviceFamily::VICTRON_SMARTSOLAR) || (isMorningstarUsbType(name.c_str()) && (family != ModularDeviceFamily::MORNINGSTAR || !morningstarTransportSupported(name.c_str(), transport)))) { error = "identity and transport combination is not allow-listed"; return false; } // Keep product paths electrically and protocol distinct.
  if (name == "SmartSolar30" && transport == ModularDeviceTransport::ETHERNET) { error = "SmartSolar30 requires Bluetooth LE or USB"; return false; } // Reject a Victron path that cannot identify this charger.
  if (isPzemType(name.c_str()) && transport != ModularDeviceTransport::RS485) { error = "PZEM meters require RS485."; return false; }
  if (isEnvironmentType(name.c_str()) && transport != ModularDeviceTransport::RS485) { error = "Temperature sensors require RS485."; return false; }
  if (isEnvironmentType(name.c_str()) && !environmentRoleIsValid(role.c_str())) { error = "Choose Cabinet fan or Furnace for this sensor."; return false; }
  if ((family == ModularDeviceFamily::LOCAL_IO) != (transport == ModularDeviceTransport::BOARD_IO)) { error = "Choose the supported device connection."; return false; }
  if ((name == "JBD" || name == "SmartShunt") && transport != ModularDeviceTransport::BLUETOOTH_LE) { error = "This device uses Bluetooth."; return false; }
  String address = addressText;
  if (isProStarEthernet(name.c_str(), transport) && !normalizeProStarEthernetEndpoint(address)) { error = "Enter a valid EMC-1 IPv4 address and TCP port."; return false; }
  const bool pendingShunt = isPendingSmartShunt(name.c_str(), family, transport, address.c_str(), keyHex.c_str(), false);
  if ((!address.length() && !pendingShunt && !isPendingProStar40Usb(name.c_str(), family, transport, address.c_str())) || address.length() >= 48) { error = "hardware address or USB identity is required"; return false; }
  if (!pendingShunt && transport == ModularDeviceTransport::BLUETOOTH_LE && !modularMacAddress(address)) { error = "Bluetooth LE hardware address is invalid"; return false; }
  if (!pendingShunt && (name == "SmartSolar30" || name == "SmartShunt") && transport == ModularDeviceTransport::BLUETOOTH_LE && !modularHexKey(keyHex)) { error = "The Bluetooth key must contain 32 hexadecimal characters"; return false; }
  if (name == "SmartSolar30" && transport == ModularDeviceTransport::BLUETOOTH_LE && !modularPairingPin(pairingPin)) { error = "The Bluetooth pairing PIN must contain six digits"; return false; }
  if (serial.length() >= 24) { error = "Cable serial is too long."; return false; }
  if (name == "SmartSolar30" && transport == ModularDeviceTransport::BLUETOOTH_LE && !serial.length()) { error = "SmartSolar controller serial number is required for private control"; return false; }
  if (name == "SmartSolar30" && transport == ModularDeviceTransport::USB && !serial.length()) { error = "SmartSolar30 VE.Direct serial is required"; return false; } // Pin the USB role to the configured cable serial.
  uint8_t modbusUnitId = 1;
  if (isMorningstarUsbType(name.c_str()) || isRs485MeasurementType(name.c_str())) {
    if (!parseModbusUnitId(modbusUnitIdText, 1, modbusUnitId)) { error = "Modbus unit must be a whole number from 1 through 247."; return false; }
  } else if (modbusUnitIdText.length() && modbusUnitIdText != "1") { error = "A Modbus unit address applies only to Modbus devices."; return false; }
  ModularDeviceRecord record{}; // Build the new record independently before appending it.
  if (ratingA) record.shuntRatingA = *ratingA; // Apply the validated rating before the one existing save.
  if (reversed) record.shuntReversed = *reversed; // Save orientation together with the Bluetooth credentials.
  record.used = true; record.enabled = !pendingShunt; record.family = family; record.transport = transport; // Uncommissioned shunts never own a live transport.
  record.modbusUnitId = modbusUnitId; // Store the RTU address independently from the UMC-1 descriptor or serial.
  if (family == ModularDeviceFamily::JBD_BATTERY && jbdModel && strlen(jbdModel) >= sizeof(record.jbdHardwareId)) { error = "The JBD hardware identity is too long."; return false; } // Refuse a truncated per-pack identity before any live state changes.
  if (family == ModularDeviceFamily::JBD_BATTERY && jbdModel) { strlcpy(record.jbdHardwareId, jbdModel, sizeof(record.jbdHardwareId)); record.jbdSoftwareVersion = jbdRevision; } // Keep each new pack's identity separate from the protected primary mirror.
  String stableId = name; // Preserve canonical IDs for the first commissioned instance.
  if (name == "JBD") {
    stableId = "jbd";
  } else if (name == "SmartShunt") {
    if (role == "Camper DC loads") stableId = "dc_load_meter";
    else if (smartShuntRoleIsInverterDc(role.c_str())) stableId = "inverter_load_meter";
    else if (smartShuntRoleIsIndependent(role.c_str())) stableId = "SmartShunt"; // Allocate an independent stable ID for each branch.
    else { error = "Choose the measurement purpose for this shunt."; return false; }
  }
  if (family == ModularDeviceFamily::LOCAL_IO) stableId = name == "Renogy" ? "renogy" : name == "AC Charger" ? "ac_charger" : name == "Generator" ? "generator" : "inverter";
  if (name == "Generator" && findModularDevice("generator")) { error = "Edit the configured generator; its sequenced control has one owner."; return false; }
  const String baseId = stableId;
  for (uint16_t suffix = 2; findModularDevice(stableId.c_str()); ++suffix) stableId = baseId + "-" + suffix; // Give later same-type instances their own stable identity.
  if (stableId.length() >= sizeof(record.id)) { error = "generated stable device id is too long"; return false; }
  strlcpy(record.id, stableId.c_str(), sizeof(record.id)); strlcpy(record.name, name.c_str(), sizeof(record.name)); // Keep stable identity independent from the editable display name.
  strlcpy(record.type, name.c_str(), sizeof(record.type)); // Only the selected product identifies its driver.
  const char *fixedPurpose = fixedDevicePurpose(record.type); // Text supplied by an older client must never determine a fixed-purpose device's behavior.
  strlcpy(record.role, fixedPurpose ? fixedPurpose : role.c_str(), sizeof(record.role)); // Seed separate type and role fields without changing existing runtime routing.
  strlcpy(record.address, address.c_str(), sizeof(record.address)); strlcpy(record.keyHex, keyHex.c_str(), sizeof(record.keyHex)); strlcpy(record.pairingPin, pairingPin.c_str(), sizeof(record.pairingPin)); strlcpy(record.serial, serial.c_str(), sizeof(record.serial)); // Preserve bounded transport identity values.
  if (!validInverterEndpoint(record)) { error="Choose Generic or enter a valid PUH Bluetooth address."; return false; } // Do this before applying any mapping.
  for (const ModularDeviceRecord &existing : modularDevices) if (modularTransportOwnershipConflicts(existing, record)) { error = "That connection is already in use by an enabled device."; return false; } // Refuse conflicting active ownership before changing live state.
  if (displayName.length()) strlcpy(record.name, displayName.c_str(), sizeof(record.name));

  if (icon.length()) strlcpy(record.icon, icon.c_str(), sizeof(record.icon));
  else if (!strcmp(record.type, "Inverter")) strlcpy(record.icon, "inverter", sizeof(record.icon));
  else if (!strcmp(record.type, "AC Charger")) strlcpy(record.icon, "charger", sizeof(record.icon));
  for (const ModularDeviceRecord &existing : modularDevices) if (record.enabled && existing.used && existing.enabled && isEnvironmentType(record.type) && isEnvironmentType(existing.type) && !strcmp(record.role, existing.role)) { error = "That location already has an enabled sensor."; return false; } // Keep Cabinet and Cabin ownership deterministic.
  if (family==ModularDeviceFamily::MORNINGSTAR || family==ModularDeviceFamily::VICTRON_SMARTSOLAR) {
    const ChargerKind kind=!strcmp(record.type,"TriStar60")?ChargerKind::TRISTAR60:!strcmp(record.type,"ProStar40")?ChargerKind::PROSTAR40:!strcmp(record.type,"SunSaverMPPT")?ChargerKind::SUNSAVER_MPPT:ChargerKind::SMARTSOLAR30;
    // Allocate the required live state before changing saved connection settings or reporting success.
    if (!upsertController(record.id,kind,record.name)) { error="Not enough allocatable memory to add this charger. No configuration was saved."; return false; }
  }
  if (!applyCanonicalDeviceConnection(record, error)) return false;
  modularDevices.push_back(record); invalidateMorningstarRegistryEpoch(); // Grow to the actual configured instance count and invalidate stale reads.
  if (applied) *applied = true; // The new inventory is visible even when its card save subsequently fails.
  const bool saved = saveConfiguration(); // Include checked scalar, registry, sidecar, and record readback results.
  rebuildControllerInventory(); // Mark the configured controller offline until a real response arrives.
  if (!saved) { error = "configuration storage failure: device was applied in memory, but durable save/readback did not succeed"; return false; }
  error = ""; // Clear any stale error text after a successful registration.
  return true; // Report the source-side registration result.
}
bool addModularDevice(const String &familyText, const String &name, const String &transportText, const String &addressText, const String &keyHex, const String &pairingPin, const String &serial, const String &displayName, const String &role, const String &icon, const String &modbusUnitIdText, String &error) { // Preserve the existing boolean contract for non-HTTP callers.
  return addModularDevice(familyText, name, transportText, addressText, keyHex, pairingPin, serial, displayName, role, icon, modbusUnitIdText, error, nullptr); // These callers require a verified save before reporting success.
}

bool addModularDevice(const String &familyText, const String &name, const String &transportText, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &displayName, const String &role, const String &icon, String &error) { // Preserve existing callers with the vendor unit-1 default.
  return addModularDevice(familyText, name, transportText, address, keyHex, pairingPin, serial, displayName, role, icon, "1", error);
}

// Compatibility overload for existing internal tests and callers that do not configure a private SmartSolar session.
bool addModularDevice(const String &familyText, const String &name, const String &transportText, const String &address, const String &keyHex, const String &serial, const String &displayName, const String &role, const String &icon, String &error) {
  return addModularDevice(familyText, name, transportText, address, keyHex, "", serial, displayName, role, icon, "1", error);
}

bool setDeviceDisplayOrder(const String &id, const String &orderText, String &error) {
  if (!orderText.length() || orderText.length() > 5) { error = "Display order must be a whole number from 0 to 65535."; return false; }
  for (size_t i = 0; i < orderText.length(); ++i)
    if (orderText[i] < '0' || orderText[i] > '9') { error = "Display order must be a whole number from 0 to 65535."; return false; }
  const unsigned long value = strtoul(orderText.c_str(), nullptr, 10);
  if (value > UINT16_MAX) { error = "Display order must be a whole number from 0 to 65535."; return false; }
  for (size_t index = 0; index < modularDevices.size(); ++index) {
    ModularDeviceRecord &record = modularDevices[index];
    if (!record.used || id != record.id) continue;
    const String key = String("order_") + index;
    const uint16_t order = static_cast<uint16_t>(value);
    if (settingsHasUnifiedGeneration()) { const uint16_t previous = record.displayOrder; record.displayOrder = order; invalidateMorningstarRegistryEpoch(); if (saveConfiguration()) return true; for (ModularDeviceRecord &current : modularDevices) if (current.used && id == current.id && current.displayOrder == order) { current.displayOrder = previous; break; } error = "Display order could not be saved."; return false; } // Save the order in the complete card settings and invalidate reads for this runtime update.
    Preferences stored;
    if (!stored.begin(SETTINGS_NAMESPACE, false)) {
      error = "Configuration storage could not be opened."; return false;
    }
    const bool saved = stored.putUShort(key.c_str(), order) == sizeof(order) &&
        stored.isKey(key.c_str()) && stored.getUShort(key.c_str(), UINT16_MAX) == order;
    stored.end();
    if (!saved) {
      error = "Display order could not be saved and read back."; return false;
    }
    record.displayOrder = order; invalidateMorningstarRegistryEpoch(); // Publish the legacy runtime order update to future readers.
    return true;
  }
  error = "stable device id is not registered";
  return false;
}

bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transportText, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &modbusUnitIdText, String &error, bool *applied, const float *ratingA, const bool *reversed, const char *jbdModel, uint8_t jbdRevision) { // Edit one configured instance and its explicit Morningstar RTU address atomically.
  if (applied) *applied = false; // A validation rejection leaves the live registry unchanged.
  if (!id.length()) { error = "stable device id is required"; return false; }
  // Validate all editable fields before changing any part of the existing device.
  if (name.length() >= 48 || role.length() >= 32 || !validDeviceIcon(icon) ||
      (enabledText.length() && enabledText != "true" && enabledText != "false" && enabledText != "1" && enabledText != "0")) {
    error = "Check the name, assignment, icon and enabled setting."; return false;
  }
  for (ModularDeviceRecord &record : modularDevices) {
    if (!record.used || id != record.id) continue;
    // Build and validate the full connection candidate before changing saved state.
    ModularDeviceRecord candidate = record; // Preserve every omitted field for older dashboard clients.
    if (ratingA) candidate.shuntRatingA = *ratingA; // Commit the new rating only with a valid complete device edit.
    if (reversed) candidate.shuntReversed = *reversed; // Let the normal meter ownership checks retire stale readings.
    if (transportText.length() && !modularTransportForText(transportText, candidate.transport)) { error = "Choose a supported connection."; return false; }
    if ((!strcmp(record.type, "TriStar60") && candidate.transport != ModularDeviceTransport::ETHERNET) ||
        (isMorningstarUsbType(record.type) && !morningstarTransportSupported(record.type, candidate.transport)) ||
        (!strcmp(record.type, "SmartSolar30") && candidate.transport == ModularDeviceTransport::ETHERNET) ||
        (isPzemType(record.type) && candidate.transport != ModularDeviceTransport::RS485) ||
        (isEnvironmentType(record.type) && candidate.transport != ModularDeviceTransport::RS485)) { error = "This device does not support that connection."; return false; }
    if ((record.family == ModularDeviceFamily::LOCAL_IO) != (candidate.transport == ModularDeviceTransport::BOARD_IO)) { error = "Choose the supported device connection."; return false; }
    if ((!strcmp(record.type, "JBD") || !strcmp(record.type, "SmartShunt")) && candidate.transport != ModularDeviceTransport::BLUETOOTH_LE) { error = "This device uses Bluetooth."; return false; }
    if ((isPzemType(record.type) || isEnvironmentType(record.type)) && candidate.family != record.family) { error = "The measurement driver family does not match its type."; return false; }
    if (isEnvironmentType(record.type) && role.length() && !environmentRoleIsValid(role.c_str())) { error = "Choose Cabinet fan or Furnace for this sensor."; return false; }
    if (address.length() >= sizeof(candidate.address) || serial.length() >= sizeof(candidate.serial)) { error = "The address or cable identity is too long."; return false; }
    if (address.length() || isPendingProStar40Usb(candidate.type, candidate.family, candidate.transport, address.c_str())) strlcpy(candidate.address, address.c_str(), sizeof(candidate.address));
    if (isProStarEthernet(candidate.type, candidate.transport)) {
      String endpoint(candidate.address);
      if (!normalizeProStarEthernetEndpoint(endpoint)) { error = "Enter a valid EMC-1 IPv4 address and TCP port."; return false; }
      strlcpy(candidate.address, endpoint.c_str(), sizeof(candidate.address));
    }
    if (serial.length()) strlcpy(candidate.serial, serial.c_str(), sizeof(candidate.serial));
    const bool victronSolar=record.family==ModularDeviceFamily::VICTRON_SMARTSOLAR; // A replacement charger has its own pairing identity.
    const bool victronMeter=record.family==ModularDeviceFamily::VICTRON_SMARTSHUNT; // A meter needs a readout key but no charger PIN.
    const bool changedIdentity=record.transport!=candidate.transport || strcasecmp(record.address,candidate.address) || (victronSolar && strcmp(record.serial,candidate.serial)); // A label, role or address case change keeps the same unit.
    const bool jbdIdentityChanged = record.family == ModularDeviceFamily::JBD_BATTERY && (record.transport != candidate.transport || strcasecmp(record.address, candidate.address)); // A JBD replacement changes only its own saved identity.
    if (record.family == ModularDeviceFamily::JBD_BATTERY && (jbdModel || jbdIdentityChanged)) { // Refresh per-pack identity only when the caller supplied it or changed the physical pack.
      if (jbdModel && strlen(jbdModel) >= sizeof(candidate.jbdHardwareId)) { error = "The JBD hardware identity is too long."; return false; } // Refuse truncation before applying the candidate.
      strlcpy(candidate.jbdHardwareId, jbdModel ? jbdModel : "", sizeof(candidate.jbdHardwareId)); candidate.jbdSoftwareVersion = jbdModel ? jbdRevision : 0; // Clear stale identity on replacement and retain explicit readback otherwise.
    }
    if ((victronSolar || victronMeter) && changedIdentity && candidate.transport==ModularDeviceTransport::BLUETOOTH_LE) { // Never assign the previous owner's credentials to replacement equipment.
      if (!keyHex.length() || (victronSolar && (!pairingPin.length() || !serial.length()))) { error=victronSolar?"Enter the new charger's readout key, pairing PIN and serial number.":"Enter the new shunt's readout key."; return false; } // Validate before modifying saved or live state.
    } // Credential retention applies only to the unchanged identity.
    if (victronSolar && candidate.transport==ModularDeviceTransport::USB) { // Switching to a cable releases the old Bluetooth credentials.
      if (keyHex.length() || pairingPin.length()) { error="Enter only the cable details for USB."; return false; } // Never save a hidden credential from a previous step.
      memset(candidate.keyHex,0,sizeof(candidate.keyHex)); memset(candidate.pairingPin,0,sizeof(candidate.pairingPin)); // Keep the cable record independent of the former radio.
    } // The normal transport checks still validate the address and serial.

    if (isMorningstarUsbType(candidate.type) || isRs485MeasurementType(candidate.type)) {
      if (!parseModbusUnitId(modbusUnitIdText, candidate.modbusUnitId, candidate.modbusUnitId)) { error = "Modbus unit must be a whole number from 1 through 247."; return false; }
    } else if (modbusUnitIdText.length() && modbusUnitIdText != "1") { error = "A Modbus unit address applies only to Modbus devices."; return false; }
    if (keyHex.length()) {
      if (!modularHexKey(keyHex)) { error = "The Instant Readout key needs 32 hexadecimal characters."; return false; }
      strlcpy(candidate.keyHex, keyHex.c_str(), sizeof(candidate.keyHex));
    }
    if (pairingPin.length()) {
      if (!modularPairingPin(pairingPin)) { error = "The Bluetooth pairing PIN must contain six digits."; return false; }
      strlcpy(candidate.pairingPin, pairingPin.c_str(), sizeof(candidate.pairingPin));
    }
    if (enabledText.length()) candidate.enabled = enabledText == "true" || enabledText == "1";
    if (role.length() && !fixedDevicePurpose(record.type)) strlcpy(candidate.role, role.c_str(), sizeof(candidate.role)); // Existing fixed descriptions survive renames and connection edits.
    if (name.length()) strlcpy(candidate.name, name.c_str(), sizeof(candidate.name)); // Stage the name before publishing the edited record.
    if (icon.length()) strlcpy(candidate.icon, icon.c_str(), sizeof(candidate.icon)); // Keep presentation in the same validated transaction. // Apply an edited purpose before ownership and stale-state decisions.
    const bool pendingShunt = isPendingSmartShunt(candidate.type, candidate.family, candidate.transport, candidate.address, candidate.keyHex, candidate.enabled);
    if (!validInverterEndpoint(candidate)) { error="Choose Generic or enter a valid PUH Bluetooth address."; return false; } // Validate replacements before touching the running inverter.
    if (!pendingShunt && ((!candidate.address[0] && !isPendingProStar40Usb(candidate.type, candidate.family, candidate.transport, candidate.address)) || (candidate.transport == ModularDeviceTransport::BLUETOOTH_LE && !modularMacAddress(candidate.address)))) { error = "Enter a valid device address."; return false; }
    if (!strcmp(candidate.type, "SmartSolar30") && ((candidate.transport == ModularDeviceTransport::BLUETOOTH_LE && (!modularHexKey(candidate.keyHex) || strlen(candidate.pairingPin) != 6 || !candidate.serial[0])) || (candidate.transport == ModularDeviceTransport::USB && !candidate.serial[0]))) { error = "Provide the Bluetooth key, pairing PIN, and controller serial or the VE.Direct cable serial for this connection."; return false; }
    if (!pendingShunt && !strcmp(candidate.type, "SmartShunt") && !modularHexKey(candidate.keyHex)) { error = "Provide the shunt Instant Readout key."; return false; }
    for (const ModularDeviceRecord &other : modularDevices) {
      if (strcmp(other.id, record.id) && modularTransportOwnershipConflicts(other, candidate)) { error = "That connection is already in use by an enabled device."; return false; } // Recheck active ownership, including when enabling a saved record.
      if (strcmp(other.id, record.id) && candidate.enabled && other.used && other.enabled && isEnvironmentType(candidate.type) && isEnvironmentType(other.type) && !strcmp(other.role, candidate.role)) { error = "That location already has an enabled sensor."; return false; } // Keep Cabinet and Cabin ownership deterministic during edits.
    }
    const bool connectionChanged = record.transport != candidate.transport || strcmp(record.address, candidate.address) || strcmp(record.keyHex, candidate.keyHex) || strcmp(record.pairingPin, candidate.pairingPin) || strcmp(record.serial, candidate.serial) || record.modbusUnitId != candidate.modbusUnitId;
    const bool pzemOwnershipChanged = isPzemType(record.type) && (connectionChanged || record.enabled != candidate.enabled || strcmp(record.role, candidate.role)); // Identify a changed PZEM before replacing its registry record.
    const bool environmentOwnershipChanged = isEnvironmentType(record.type) && (connectionChanged || record.enabled != candidate.enabled || strcmp(record.role, candidate.role)); // Identify a changed environment owner before replacing its runtime state.
    if (!applyCanonicalDeviceConnection(candidate, error)) return false;
    if (!strcmp(controllerConfig.batteryMonitorId,record.id) && (!candidate.enabled || (candidate.family==ModularDeviceFamily::VICTRON_SMARTSHUNT && strcmp(candidate.role,"Battery bank")))) { // A disabled meter or branch cannot retain the bank assignment.
      strlcpy(controllerConfig.batteryMonitorId,"auto",sizeof(controllerConfig.batteryMonitorId)); // Resolve an eligible enabled bank monitor in this same save.
    } // Never leave a dangling named selection in the SD file.
    if (pzemOwnershipChanged) forgetPzemAcMeter(record.id); // Retire measurements and pending attribution while the old identity is still known.
    if (environmentOwnershipChanged && record.enabled && !strcmp(record.role,"Cabin")) strlcpy(controllerConfig.furnace.mode,"off",sizeof(controllerConfig.furnace.mode)); // Do not carry a live heat call to a replacement sensor.
    if (environmentOwnershipChanged) forgetEnvironmentSensor(record.id); // Retire stale climate values and pending attribution on identity changes.
    record = candidate; // Publish once. Reapplying request fields here would bypass validated role selection.
    invalidateMorningstarRegistryEpoch(); // Invalidate responses after every accepted runtime device update.
    ControllerState *state = findController(record.id);
    if (connectionChanged && state) { state->firstResponseMs=state->lastResponseMs=state->sampleRecoveries=0; state->health = DeviceHealth::OFFLINE; state->controlOnline = false; state->lastSeenMs = 0; if (isMorningstarUsbType(record.type)) resetMorningstarUsbDeviceState(record.id); } // Require fresh protocol evidence from the edited identity. // Retire stale telemetry before a save can release the control lock.
    if (state) { strlcpy(state->name, record.name, sizeof(state->name)); state->enabled = record.enabled; }
    if (applied) *applied = true; // The new inventory is visible even when its card save subsequently fails.
    const bool saved = saveConfiguration();
    if (!saved) { error = "configuration storage failure: device changes were applied in memory, but durable save/readback did not succeed"; return false; }
    error = "";
    return true;
  }
  error = "stable device id is not registered";
  return false;
}
bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transportText, const String &address, const String &keyHex, const String &pairingPin, const String &serial, const String &modbusUnitIdText, String &error) { // Preserve the existing boolean contract for non-HTTP callers.
  return updateModularDevice(id, name, role, enabledText, icon, transportText, address, keyHex, pairingPin, serial, modbusUnitIdText, error, nullptr); // These callers require a verified save before reporting success.
}

bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transportText, const String &address, const String &keyHex, const String &pairingPin, const String &serial, String &error) { // Preserve existing callers and any saved unit address.
  return updateModularDevice(id, name, role, enabledText, icon, transportText, address, keyHex, pairingPin, serial, "", error);
}

// Compatibility overload: a missing secret means retain the saved per-device PIN.
bool updateModularDevice(const String &id, const String &name, const String &role, const String &enabledText, const String &icon, const String &transportText, const String &address, const String &keyHex, const String &serial, String &error) {
  return updateModularDevice(id, name, role, enabledText, icon, transportText, address, keyHex, "", serial, "", error);
}

bool removeModularDevice(const String &id, String &error, bool *applied) { // Remove one optional registration without deleting commissioned defaults.
  if (applied) *applied = false; // A validation rejection leaves the live registry unchanged.
  for (auto record = modularDevices.begin(); record != modularDevices.end(); ++record) { // Search every configured instance.
    if (record->used && id == record->id) {
      if (record->family == ModularDeviceFamily::LOCAL_IO) {
        ModularDeviceRecord disabled=*record; disabled.enabled=false;
        if (!applyLocalDeviceMapping(disabled,error)) return false;
      }
      // Stop routing to the removed peer without sending a physical charger command.
      if (record->enabled && isEnvironmentFamily(record->family) && !strcmp(record->role,"Cabin")) strlcpy(controllerConfig.furnace.mode,"off",sizeof(controllerConfig.furnace.mode)); // Removal leaves the saved target but stops automatic demand.
      if (id==controllerConfig.batteryMonitorId) strlcpy(controllerConfig.batteryMonitorId,"auto",sizeof(controllerConfig.batteryMonitorId)); // Release the bank selection before persisting removal.
      if (id == "jbd") { controllerConfig.jbdMac[0]=0; controllerConfig.jbdHardwareId[0]=0; controllerConfig.jbdSoftwareVersion=0; requestJbdConnectionRefresh(); } // Retire the pairing and its address together.
      else if (record->family == ModularDeviceFamily::VICTRON_SMARTSHUNT) {
        if (smartShuntRoleIsCamperDc(record->role) && !strcasecmp(controllerConfig.smartShuntMac, record->address)) { controllerConfig.smartShuntMac[0] = 0; controllerConfig.smartShuntKeyHex[0] = 0; dcLoadMeterState = DcLoadMeterState{}; smartShuntBluetoothSignals[0] = RadioSignal{}; } // Clear only the canonical camper branch owned by this record.
        if (smartShuntRoleIsInverterDc(record->role) && !strcasecmp(controllerConfig.inverterShuntMac, record->address)) { controllerConfig.inverterShuntMac[0] = 0; controllerConfig.inverterShuntKeyHex[0] = 0; controllerConfig.inverterShuntEnabled = false; inverterLoadMeterState = InverterLoadMeterState{}; smartShuntBluetoothSignals[1] = RadioSignal{}; } // Clear only the canonical inverter branch owned by this record.
      }
      else if (id == "TriStar60") { controllerConfig.TriStar60Enabled = false; controllerConfig.TriStar60Ip[0] = 0; }
      else if (id == "ProStar40") { controllerConfig.ProStar40Enabled = false; controllerConfig.ProStar40UsbIdentity[0] = 0; }
      else if (id == "SmartSolar30") { controllerConfig.SmartSolar30Mac[0][0] = 0; controllerConfig.SmartSolar30VeSerial[0][0] = 0; controllerConfig.SmartSolar30KeyHex[0][0] = 0; }
      else if ((record->family == ModularDeviceFamily::PZEM_AC || record->family == ModularDeviceFamily::PZEM_DC)) forgetPzemAcMeter(record->id);
      else if (isEnvironmentFamily(record->family)) forgetEnvironmentSensor(record->id);
      forgetAdditionalShunt(record->id);
      modularDevices.erase(record); invalidateMorningstarRegistryEpoch(); // Invalidate responses after removing this runtime device identity.
      if (applied) *applied = true; // The new inventory is visible even when its card save subsequently fails.
      const bool saved = saveConfiguration();
      rebuildControllerInventory();
      if (!saved) { error = "configuration storage failure: device removal was applied in memory, but durable save/readback did not succeed"; return false; }
      error = ""; return true;
    } // Remove and compact the exact stable identity.
  }
  error = "hardware identity is not registered"; // Keep a missing removal explicit.
  return false; // Reject removal without changing any state.
}
bool removeModularDevice(const String &id, String &error) { // Preserve the existing boolean contract for non-HTTP callers.
  return removeModularDevice(id, error, nullptr); // These callers require a verified save before reporting success.
}

void rebuildControllerInventory() { // Reconcile runtime controller state with the configured registry only.
  for (auto state = controllers.begin(); state != controllers.end();) {
    const ModularDeviceRecord *record = findModularDevice(state->id);
    if (!record || !record->enabled) state = controllers.erase(state);
    else ++state;
  }
  controllerCount = controllers.size();
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled || (record.family != ModularDeviceFamily::MORNINGSTAR && record.family != ModularDeviceFamily::VICTRON_SMARTSOLAR)) continue;
    const ChargerKind kind = record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR ? ChargerKind::SMARTSOLAR30 : !strcmp(record.type, "TriStar60") ? ChargerKind::TRISTAR60 : !strcmp(record.type, "SunSaverMPPT") ? ChargerKind::SUNSAVER_MPPT : ChargerKind::PROSTAR40;
    ControllerState *state = upsertController(record.id, kind, record.name);
    if (state) { state->enabled = record.enabled; strlcpy(state->name, record.name, sizeof(state->name)); }
  }
}
