#pragma once
// Network and device codecs, live runtime plans and the format-1 configuration document.
class SettingsNetworkCodec { // Preserve the commissioned wired and Wi-Fi settings in readable groups.
 public:
  static bool writeEthernet(JsonObject out, const EthernetProfile &profile) { // Export the current wired address selection.
    if (out.isNull()) return false; // Refuse a missing document object.
    const bool manual = ethernetAddressBits(profile.ip) != 0; // Follow the existing DHCP versus manual representation.
    out["Address mode"] = manual ? "Manual" : "DHCP"; // Preserve the selected addressing mode.
    out["IP address"] = manual ? profile.ip.toString() : String(); // Show the static address when configured.
    out["Subnet mask"] = manual ? profile.subnet.toString() : String(); // Show the static network mask when configured.
    out["Gateway"] = manual && ethernetAddressBits(profile.gateway) ? profile.gateway.toString() : String(); // Show the optional static gateway.
    out["DNS server"] = manual && ethernetAddressBits(profile.dns) ? profile.dns.toString() : String(); // Show the optional static resolver.
    return out.containsKey("Address mode") && out.containsKey("IP address") && out.containsKey("Subnet mask") && out.containsKey("Gateway") && out.containsKey("DNS server"); // Detect allocation failure for every field.
  }
  static bool readEthernet(JsonObjectConst in, EthernetProfile &profile) { // Validate one complete wired-address candidate.
    if (in.isNull() || in.size() != 5 || !in.containsKey("Address mode") || !in.containsKey("IP address") || !in.containsKey("Subnet mask") || !in.containsKey("Gateway") || !in.containsKey("DNS server")) return false; // Refuse missing and unknown fields.
    char mode[8]{}, ip[16]{}, mask[16]{}, gateway[16]{}, dns[16]{}; // Bound every mode and IPv4 value.
    if (!SettingsValueCodec::readText(in["Address mode"], mode, sizeof(mode)) || !SettingsValueCodec::readText(in["IP address"], ip, sizeof(ip)) || !SettingsValueCodec::readText(in["Subnet mask"], mask, sizeof(mask)) || !SettingsValueCodec::readText(in["Gateway"], gateway, sizeof(gateway)) || !SettingsValueCodec::readText(in["DNS server"], dns, sizeof(dns))) return false; // Reject invalid types and truncation.
    EthernetProfile candidate{}; // Keep rejected addresses away from the caller's candidate.
    if (!strcmp(mode, "DHCP")) { if (*ip || *mask || *gateway || *dns || !parseEthernetProfile("dhcp", candidate)) return false; } // Do not silently discard static values in DHCP mode.
    else if (strcmp(mode, "Manual") || !parseEthernetProfile(String("manual,") + ip + ',' + mask + ',' + (*gateway ? gateway : "0.0.0.0") + ',' + (*dns ? dns : "0.0.0.0"), candidate)) return false; // Reuse the existing address, mask and gateway checks.
    profile = candidate; return true; // Return only the complete validated profile.
  }
  static bool writeHotspot(JsonObject out, const HotspotProfile &profile) { // Export the local wireless network profile.
    if (out.isNull()) return false; // Refuse a missing document object.
    out["Enabled"] = bool(profile.enabled); out["Network name"] = ArduinoJson::JsonString(profile.ssid, false); out["Password"] = ArduinoJson::JsonString(profile.password, false); out["Channel"] = profile.channel; // Copy the selected mode, credentials and automatic-channel value.
    return out.containsKey("Enabled") && out.containsKey("Network name") && out.containsKey("Password") && out.containsKey("Channel"); // Detect incomplete document allocation.
  }
  static bool readHotspot(JsonObjectConst in, HotspotProfile &profile) { // Validate one complete hotspot candidate.
    if (in.isNull() || in.size() != 4 || !in.containsKey("Enabled") || !in.containsKey("Network name") || !in.containsKey("Password") || !in.containsKey("Channel")) return false; // Refuse missing and unknown fields.
    HotspotProfile candidate{}; bool enabled = false; // Keep invalid values away from the caller's profile.
    if (!SettingsValueCodec::readScalar(in["Enabled"], enabled) || !SettingsValueCodec::readText(in["Network name"], candidate.ssid, sizeof(candidate.ssid)) || !SettingsValueCodec::readText(in["Password"], candidate.password, sizeof(candidate.password)) || !SettingsValueCodec::readScalar(in["Channel"], candidate.channel)) { mbedtls_platform_zeroize(&candidate, sizeof(candidate)); return false; } // Reject invalid input and erase the temporary credential.
    candidate.enabled = enabled ? 1 : 0; // Preserve the existing hotspot representation.
    if (!validHotspotProfile(candidate)) { mbedtls_platform_zeroize(&candidate, sizeof(candidate)); return false; } // Reuse existing validation and erase an invalid credential.
    profile = candidate; mbedtls_platform_zeroize(&candidate, sizeof(candidate)); return true; // Return the validated profile and erase its temporary copy.
  }
  static bool writeStation(JsonObject out, const WifiProfileJournal::Profile &profile) { // Export the saved upstream Wi-Fi identity.
    if (out.isNull()) return false; // Refuse a missing document object.
    out["Network name"] = ArduinoJson::JsonString(profile.name, false); out["Password"] = ArduinoJson::JsonString(profile.password, false); // Copy both credentials into the private settings document.
    return out.containsKey("Network name") && out.containsKey("Password"); // Detect incomplete document allocation.
  }
  static bool readStation(JsonObjectConst in, WifiProfileJournal::Profile &profile) { // Restore the upstream identity into an isolated network candidate.
    if (in.isNull() || in.size() != 2 || !in.containsKey("Network name") || !in.containsKey("Password")) return false; // Refuse missing and unknown settings.
    char name[sizeof(profile.name)]{}, password[sizeof(profile.password)]{}; // Bound the temporary identity and credential buffers.
    const bool valid = SettingsValueCodec::readText(in["Network name"], name, sizeof(name)) && SettingsValueCodec::readText(in["Password"], password, sizeof(password)) && (!password[0] || strlen(password) >= 8U); // Match the existing station password rule while allowing an open network.
    if (valid) { strlcpy(profile.name, name, sizeof(profile.name)); strlcpy(profile.password, password, sizeof(profile.password)); } // Copy both values together only when they fit.
    mbedtls_platform_zeroize(password, sizeof(password)); mbedtls_platform_zeroize(name, sizeof(name)); // Clear temporary private identity data.
    return valid; // The caller must also validate the combined station and hotspot profile.
  }
};
class SettingsDeviceCodec { // Preserve one configured device without a second saved identity.
 public:
  static bool write(JsonObject out, const ModularDeviceRecord &record) { // Export a registered device in readable fields.
    if (out.isNull() || !record.used || !strcmp(modularDeviceTransportText(record.transport), "Unavailable")) return false; // Refuse an unused or unknown transport record.
    ModularDeviceFamily expected; if (!modularFamilyForName(record.type, expected) || expected != record.family) return false; // Do not silently reinterpret a device family.
    out["Enabled"] = record.enabled; out["ID"] = ArduinoJson::JsonString(record.id, false); out["Name"] = ArduinoJson::JsonString(record.name, false); out["Type"] = ArduinoJson::JsonString(record.type, false); // Preserve the stable ID and displayed identity.
    out["Purpose"] = ArduinoJson::JsonString(record.role, false); out["Icon"] = ArduinoJson::JsonString(record.icon, false); out["Connection"] = modularDeviceTransportText(record.transport); // Preserve the configured role, icon and transport.
    out["Address"] = ArduinoJson::JsonString(record.address, false); out["Encryption key"] = ArduinoJson::JsonString(record.keyHex, false); out["Pairing PIN"] = ArduinoJson::JsonString(record.pairingPin, false); // Copy private connection information into the protected document.
    if (record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT) { out["Shunt rating (A)"] = record.shuntRatingA; out["Shunt orientation"] = record.shuntReversed ? "reversed" : "normal"; } // Export per-instance calibration only for SmartShunt records.
    if (record.family == ModularDeviceFamily::JBD_BATTERY) { out["JBD hardware identity"] = ArduinoJson::JsonString(record.jbdHardwareId, false); out["JBD software version"] = record.jbdSoftwareVersion; } // Persist each pack's identity in its own protected SD record.
    if (record.family == ModularDeviceFamily::LOCAL_IO) { // Show local wiring as named settings instead of an encoded serial string.
      uint8_t input = 0, output = 0; if (!localDeviceChannels(record, input, output)) return false; // Require an existing valid wiring record.
      unsigned storedInput = 0, storedOutput = 0, low = 0, high = 0; // Decode explicit candidate polarities without consulting stale live state.
      if (sscanf(record.serial, "%u,%u,%u,%u", &storedInput, &storedOutput, &low, &high) != 4) { low = localDeviceInputActiveLow(record); high = localDeviceOutputActiveHigh(record); } // Preserve effective polarity when migrating an older two-field record.
      out["Input channel"] = input; out["Output channel"] = output; out["Input active low"] = bool(low); out["Output active high"] = bool(high); // Preserve the candidate's channel and polarity values.
    } else out["Serial"] = ArduinoJson::JsonString(record.serial, false); // Keep cable and controller serials on their applicable devices.
    out["Modbus unit"] = record.modbusUnitId; out["Manual mode"] = record.controlMode; out["Display order"] = record.displayOrder; // Preserve existing protocol, control and display settings.
    return out.size() == (record.family == ModularDeviceFamily::LOCAL_IO ? 17U : 14U) + (record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT ? 2U : 0U) + (record.family == ModularDeviceFamily::JBD_BATTERY ? 2U : 0U); // Detect allocation failure for any required field.
  }
  static bool read(JsonObjectConst in, ModularDeviceRecord &record, const ControllerConfiguration *legacy = nullptr) { // Validate one complete device without touching live transports.
    if (in.isNull() || (in.size() != 14 && in.size() != 16 && in.size() != 17)) return false; // Accept old records plus the two-field SmartShunt and JBD extensions.
    const char *const names[] = {"Enabled", "ID", "Name", "Type", "Purpose", "Icon", "Connection", "Address", "Encryption key", "Pairing PIN", "Modbus unit", "Manual mode", "Display order"}; // Enumerate the fields shared by all device types.
    for (const char *name : names) if (!in.containsKey(name)) return false; // Require each field explicitly.
    struct PrivateCandidate { ModularDeviceRecord value{}; ~PrivateCandidate() { mbedtls_platform_zeroize(&value, sizeof(value)); } } candidate; // Erase private identity and key material on every return.
    ModularDeviceRecord &value = candidate.value; char transport[24]{}; // Keep validation separate from the caller's record.
    if (!SettingsValueCodec::readScalar(in["Enabled"], value.enabled) || !SettingsValueCodec::readText(in["ID"], value.id, sizeof(value.id)) || !SettingsValueCodec::readText(in["Name"], value.name, sizeof(value.name)) || !SettingsValueCodec::readText(in["Type"], value.type, sizeof(value.type)) || !SettingsValueCodec::readText(in["Purpose"], value.role, sizeof(value.role)) || !SettingsValueCodec::readText(in["Icon"], value.icon, sizeof(value.icon))) return false; // Validate bounded identity and presentation fields.
    if (!SettingsValueCodec::readText(in["Connection"], transport, sizeof(transport)) || !SettingsValueCodec::readText(in["Address"], value.address, sizeof(value.address)) || !SettingsValueCodec::readText(in["Encryption key"], value.keyHex, sizeof(value.keyHex)) || !SettingsValueCodec::readText(in["Pairing PIN"], value.pairingPin, sizeof(value.pairingPin))) return false; // Validate complete connection identity and credential fields.
    if (!SettingsValueCodec::readScalar(in["Modbus unit"], value.modbusUnitId) || !SettingsValueCodec::readScalar(in["Manual mode"], value.controlMode) || !SettingsValueCodec::readScalar(in["Display order"], value.displayOrder)) return false; // Reject invalid numeric types and ranges.
    if (!value.id[0] || !value.name[0] || !modularFamilyForName(value.type, value.family) || !modularTransportForText(transport, value.transport) || !validDeviceIcon(value.icon) || value.controlMode < -1 || value.controlMode > 1) return false; // Preserve the supported identity, transport and control choices.
    const size_t expectedSize = (value.family == ModularDeviceFamily::LOCAL_IO ? 17U : 14U) + (value.family == ModularDeviceFamily::VICTRON_SMARTSHUNT ? 2U : 0U) + (value.family == ModularDeviceFamily::JBD_BATTERY ? 2U : 0U); // Derive the record shape from its validated family instead of accepting ambiguous extras.
    const bool legacyJbd = value.family == ModularDeviceFamily::JBD_BATTERY && in.size() == 14U; // Keep old canonical JBD SD records readable during migration.
    const bool legacyShunt = value.family == ModularDeviceFamily::VICTRON_SMARTSHUNT && in.size() == 14U; // Keep old SmartShunt records readable with unknown calibration defaults.
    if (in.size() != expectedSize && !legacyJbd && !legacyShunt) return false; // Reject unknown or truncated per-record fields.
    if (value.family == ModularDeviceFamily::VICTRON_SMARTSHUNT && in.size() == 16U) { // Legacy 14-field meters retain their existing sign and unknown rating.
      char orientation[10]{}; // Bound the two supported spellings.
      if (!SettingsValueCodec::readScalar(in["Shunt rating (A)"], value.shuntRatingA) || !validSmartShuntRating(value.shuntRatingA)) return false; // Require finite numeric metadata.
      if (!SettingsValueCodec::readText(in["Shunt orientation"], orientation, sizeof(orientation)) || (strcmp(orientation, "normal") && strcmp(orientation, "reversed"))) return false; // Reject partial and ambiguous assignments.
      value.shuntReversed = !strcmp(orientation, "reversed"); // Apply only after validation of the complete device record.
    } else if (value.family == ModularDeviceFamily::JBD_BATTERY && in.size() == 16U) { // New JBD records retain identity independently for every pack.
      if (!in.containsKey("JBD hardware identity") || !in.containsKey("JBD software version") || !SettingsValueCodec::readText(in["JBD hardware identity"], value.jbdHardwareId, sizeof(value.jbdHardwareId)) || !SettingsValueCodec::readScalar(in["JBD software version"], value.jbdSoftwareVersion)) return false; // Reject an incomplete or truncated pack identity.
    } else if (legacyJbd && legacy && !strcmp(value.id,"jbd")) { // Only the old house entry owned the identity stored alongside these records.
      strlcpy(value.jbdHardwareId,legacy->jbdHardwareId,sizeof(value.jbdHardwareId)); value.jbdSoftwareVersion=legacy->jbdSoftwareVersion; // Never inherit a different installation's live identity.
    } // Additional unpaired records remain monitoring-only.
    if (value.family == ModularDeviceFamily::LOCAL_IO) { // Reconstruct the existing local wiring representation from named settings.
      if (in.size() != 17 || !in.containsKey("Input channel") || !in.containsKey("Output channel") || !in.containsKey("Input active low") || !in.containsKey("Output active high")) return false; // Require the complete local wiring layout.
      uint8_t input = 0, output = 0; bool activeLow = false, activeHigh = false; // Validate channels and polarities before encoding them.
      if (!SettingsValueCodec::readScalar(in["Input channel"], input) || !SettingsValueCodec::readScalar(in["Output channel"], output) || !SettingsValueCodec::readScalar(in["Input active low"], activeLow) || !SettingsValueCodec::readScalar(in["Output active high"], activeHigh) || input > 8 || output > 8) return false; // Reject invalid channel or polarity values.
      const int written = snprintf(value.serial, sizeof(value.serial), "%u,%u,%u,%u", unsigned(input), unsigned(output), unsigned(activeLow), unsigned(activeHigh)); // Preserve the existing local driver representation.
      if (written <= 0 || static_cast<size_t>(written) >= sizeof(value.serial)) return false; // Reject an incomplete local wiring record.
    } else if (!in.containsKey("Serial") || !SettingsValueCodec::readText(in["Serial"], value.serial, sizeof(value.serial))) return false; // Require the complete serial after the family-specific shape check.
    const String type(value.type), address(value.address); // Reuse existing device validation without copying private keys into temporary strings.
    const bool pendingShunt = isPendingSmartShunt(value.type, value.family, value.transport, value.address, value.keyHex, value.enabled); // Retain the supported uncommissioned shunt state.
    if ((!address.length() && !pendingShunt && !isPendingProStar40Usb(value.type, value.family, value.transport, value.address)) || (type == "TriStar60" && value.transport != ModularDeviceTransport::ETHERNET) || (type == "SmartSolar30" && value.transport == ModularDeviceTransport::ETHERNET) || (isMorningstarUsbType(value.type) && !morningstarTransportSupported(value.type, value.transport))) return false; // Preserve the existing device and connection allow-list.
    if ((value.family == ModularDeviceFamily::LOCAL_IO) != (value.transport == ModularDeviceTransport::BOARD_IO) || (isRs485MeasurementType(value.type) && value.transport != ModularDeviceTransport::RS485) || ((type == "JBD" || type == "SmartShunt") && value.transport != ModularDeviceTransport::BLUETOOTH_LE)) return false; // Keep each supported device on its actual transport.
    if (isEnvironmentType(value.type) && (!isEnvironmentFamily(value.family) || !environmentRoleIsValid(value.role))) return false; // Require a documented independent climate role.
    if (!pendingShunt && value.transport == ModularDeviceTransport::BLUETOOTH_LE && !modularMacAddress(address)) return false; // Reject malformed Bluetooth identities.
    if (!validInverterEndpoint(value)) return false; // Check the model and peer before accepting a restored registry.
    if (!pendingShunt && (type == "SmartSolar30" || type == "SmartShunt") && value.transport == ModularDeviceTransport::BLUETOOTH_LE) { if (strlen(value.keyHex) != 32) return false; for (const char *p = value.keyHex; *p; ++p) if (!isxdigit(static_cast<unsigned char>(*p))) return false; } // Validate the complete Victron key without copying it into a temporary String.
    if (value.pairingPin[0]) { if (strlen(value.pairingPin) != 6) return false; for (const char *p = value.pairingPin; *p; ++p) if (*p < '0' || *p > '9') return false; } // Preserve the existing six-digit pairing credential rule without copying the PIN.
    if (type == "SmartSolar30" && value.transport == ModularDeviceTransport::USB && !value.serial[0]) return false; // Keep VE.Direct cable identity explicit.
    if (isProStarEthernet(value.type, value.transport)) { String canonical(address); if (!normalizeProStarEthernetEndpoint(canonical) || canonical != address) return false; } // Require the established canonical EMC-1 endpoint.
    if (!isMorningstarUsbType(value.type) && !isRs485MeasurementType(value.type) && value.modbusUnitId != 1) return false; // Match the existing editor's rule for devices without a configurable Modbus unit.
    if (value.enabled && (isMorningstarUsbType(value.type) || isRs485MeasurementType(value.type)) && (value.modbusUnitId < 1 || value.modbusUnitId > 247)) return false; // Never enable a device with an invalid Modbus unit.
    value.used = true; // A file entry represents a configured registry record.
    if (value.family == ModularDeviceFamily::LOCAL_IO) { uint8_t input = 0, output = 0; if (!localDeviceChannels(value, input, output)) return false; } // Preserve the existing local I/O record checks.
    record = value; return true; // Return the complete validated device while the temporary is wiped.
  }
};
class SettingsRegistryCandidate { // Hold an isolated dynamic registry in PSRAM until all records are validated.
 public:
  ~SettingsRegistryCandidate() { clear(); } // Erase private device information before releasing the candidate.
  SettingsRegistryCandidate(const SettingsRegistryCandidate &) = delete; // Keep one owner for the private record buffer.
  SettingsRegistryCandidate &operator=(const SettingsRegistryCandidate &) = delete; // Prevent duplicate ownership of credentials.
  SettingsRegistryCandidate() = default; // Start with an empty candidate.
  bool allocate(size_t count) { // Allocate exactly the number of file records without imposing a fixed device-slot limit.
    if (records_ || count > SIZE_MAX / sizeof(ModularDeviceRecord)) return false; // Refuse reuse and arithmetic overflow.
    if (!count) return true; // An empty registry needs no allocation.
    records_ = static_cast<ModularDeviceRecord *>(heap_caps_malloc(count * sizeof(ModularDeviceRecord), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Keep the candidate out of internal network memory.
    if (!records_) return false; // Leave the current registry untouched when memory is unavailable.
    count_ = count; for (size_t index = 0; index < count_; ++index) new (&records_[index]) ModularDeviceRecord{}; // Initialize each complete candidate record.
    return true; // Confirm all record slots are available.
  }
  ModularDeviceRecord *data() { return records_; } // Give the validator access to the isolated records.
  const ModularDeviceRecord *data() const { return records_; } // Permit read-only use after validation.
  size_t size() const { return count_; } // Report the actual number of configured records.
 private:
  void clear() { // Release the private record buffer without leaving credentials behind.
    if (!records_) return; // An empty candidate needs no cleanup.
    for (size_t index = 0; index < count_; ++index) records_[index].~ModularDeviceRecord();
    mbedtls_platform_zeroize(records_, count_ * sizeof(ModularDeviceRecord)); heap_caps_free(records_); // Erase and release the complete PSRAM allocation.
    records_ = nullptr; count_ = 0; // Leave the candidate empty after cleanup.
  }
  ModularDeviceRecord *records_ = nullptr; size_t count_ = 0; // Retain the exact allocated registry size.
};
class SettingsRegistryCodec { // Serialize and validate the complete configured-device registry.
 public:
  static bool write(JsonArray out, const std::vector<ModularDeviceRecord> &records) { // Export all configured records in their existing order.
    if (out.isNull()) return false; // Refuse a missing device array.
    for (const ModularDeviceRecord &record : records) { if (record.used && !SettingsDeviceCodec::write(out.add<JsonObject>(), record)) return false; } // Preserve every used device without inventing fixed slots.
    return true; // The caller must also check the containing document for allocation failure.
  }
  static bool write(JsonArray out, const SettingsRegistryCandidate &records) { // Export an isolated candidate without consulting live devices.
    if (out.isNull()) return false; // Refuse a missing device array.
    for (size_t index = 0; index < records.size(); ++index) if (!SettingsDeviceCodec::write(out.add<JsonObject>(), records.data()[index])) return false; // Preserve each validated device in order.
    return true; // The caller must also check the containing document for allocation failure.
  }
  static bool read(JsonArrayConst in, SettingsRegistryCandidate &candidate, const ControllerConfiguration *legacy = nullptr) { // Decode and check every configured record before applying any device changes.
    if (in.isNull() || !candidate.allocate(in.size())) return false; // Require a valid array and enough PSRAM for its exact size.
    size_t index = 0; for (JsonVariantConst item : in) { if (!item.is<JsonObjectConst>() || !SettingsDeviceCodec::read(item.as<JsonObjectConst>(), candidate.data()[index++], legacy)) return false; } // Reject any incomplete or unsafe device record.
    if (candidate.size() < 2) return true; // Zero or one record cannot contain a duplicate identity.
    if (candidate.size() > SIZE_MAX / sizeof(ModularDeviceRecord *)) return false; // Refuse pointer-array arithmetic overflow.
    auto **order = static_cast<ModularDeviceRecord **>(heap_caps_malloc(candidate.size() * sizeof(ModularDeviceRecord *), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); // Sort references in PSRAM without changing device order.
    if (!order) return false; // Do not accept a registry whose uniqueness cannot be checked.
    for (size_t i = 0; i < candidate.size(); ++i) order[i] = &candidate.data()[i]; // Point to each isolated candidate record.
    qsort(order, candidate.size(), sizeof(*order), compareIds); // Group identical stable IDs for a bounded duplicate check.
    bool unique = true; for (size_t i = 1; i < candidate.size(); ++i) if (!strcmp(order[i - 1]->id, order[i]->id)) { unique = false; break; } // Refuse duplicate stable identities.
    if (unique) for (size_t i = 0; i < candidate.size(); ++i) for (size_t j = i + 1; j < candidate.size(); ++j) if (candidate.data()[i].enabled && candidate.data()[j].enabled && isEnvironmentType(candidate.data()[i].type) && isEnvironmentType(candidate.data()[j].type) && !strcmp(candidate.data()[i].role, candidate.data()[j].role)) { unique = false; break; } // Keep each documented Cabinet or Cabin environment role unambiguous.
    if (unique) { // Check physical transport ownership only after IDs are unique.
      size_t enabledCount = 0; for (size_t i = 0; i < candidate.size(); ++i) if (candidate.data()[i].enabled) order[enabledCount++] = &candidate.data()[i]; // Ignore disabled records without letting them separate active duplicates.
      qsort(order, enabledCount, sizeof(*order), compareEndpoints); // Group matching enabled transport addresses and Modbus units.
      for (size_t i = 1; i < enabledCount; ++i) { // Compare adjacent active records in each endpoint group.
        const ModularDeviceRecord &previous = *order[i - 1], &current = *order[i]; // Inspect both candidate owners without copying credentials.
        if (!modularTransportOwnershipConflicts(previous,current)) continue; // Match runtime peer ownership, including PUH radios on wired records.
        if (!(isRs485MeasurementType(previous.type) && isRs485MeasurementType(current.type) && previous.modbusUnitId != current.modbusUnitId)) { unique = false; break; } // Permit shared RS485 only for distinct measurement units.
      }
    }
    if (unique) { // Match the existing shared-bus rule independently of textual address labels.
      size_t pzemCount = 0; for (size_t i = 0; i < candidate.size(); ++i) { ModularDeviceRecord &record = candidate.data()[i]; if (record.enabled && isRs485MeasurementType(record.type) && record.transport == ModularDeviceTransport::RS485) order[pzemCount++] = &record; } // Select active PZEM and climate sensor owners on the shared RS485 bus.
      qsort(order, pzemCount, sizeof(*order), comparePzemUnits); // Group identical Modbus unit numbers without changing device order.
      for (size_t i = 1; i < pzemCount; ++i) if (order[i - 1]->modbusUnitId == order[i]->modbusUnitId) { unique = false; break; } // Reject one physical unit claimed by multiple configured meters.
    }
    heap_caps_free(order); // Release the non-secret pointer array.
    return unique; // Accept only a registry with unambiguous identities and transport ownership.
  }
  static bool validBatteryMonitor(const ControllerConfiguration &configuration, const SettingsRegistryCandidate &registry, String &error) { // Bind a named battery monitor only to the decoded enabled registry candidate.
    const char *monitorId = configuration.batteryMonitorId; // Inspect the persisted monitor selection after controller decoding.
    if (!monitorId || !monitorId[0] || !strcmp(monitorId, "auto") || !strcmp(monitorId, "voltage_only")) return true; // Keep automatic and voltage-only selections independent of registry order.
    const ModularDeviceRecord *selected = nullptr; // Retain only the matching candidate identity, never a live fallback.
    for (size_t index = 0; index < registry.size(); ++index) { // Search every decoded record, including independently configured shunts.
      const ModularDeviceRecord &record = registry.data()[index]; // Inspect one isolated device without changing it.
      if (!strcmp(record.id, monitorId)) { selected = &record; break; } // Match the exact stable ID supplied by the settings file.
    }
    const bool allowed = selected && selected->used && selected->enabled && (selected->family == ModularDeviceFamily::JBD_BATTERY || (selected->family == ModularDeviceFamily::VICTRON_SMARTSHUNT && !strcmp(selected->role, "Battery bank"))); // Require an enabled JBD or Battery bank SmartShunt owner.
    if (allowed) return true; // Accept only the actual candidate owner and preserve atomic upload validation.
    error = "Battery monitor ID must be auto, voltage_only, or an enabled JBD or Battery bank SmartShunt."; // Explain the rejected stale or wrong-family selection without exposing credentials.
    return false; // Reject the complete settings candidate before it can reach storage or runtime.
  }
  static bool ioCompatible(const ControllerConfiguration &configuration, const SettingsRegistryCandidate &registry) { // Check the complete candidate wiring without consulting the live registry.
    bool inputs[9] = {}, outputs[9] = {}; // Track ownership of each existing board channel.
    auto claim = [](bool *bank, uint8_t channel) { if (!channel) return true; if (channel > 8 || bank[channel]) return false; bank[channel] = true; return true; }; // Accept None and reject invalid or multiply claimed channels.
    bool inside=false; // A restored heat request requires an enabled inside sensor in the same document.
    if (!configuration.validTransferMap() || !claim(outputs, configuration.transfer.inverter) || !claim(outputs, configuration.transfer.linePower)) return false; // Reserve the pair before checking registry owners.
    for (uint8_t channel : {configuration.inverterOutputChannel, configuration.atsTransferAssistOutputChannel, configuration.acChargerOutputChannel, configuration.camperDcMasterOutputChannel, configuration.fanOutputChannel, configuration.renogyOutputChannel, configuration.generatorOutputChannel, configuration.spareOutputChannel, configuration.furnace.outputChannel}) if (!claim(outputs, channel)) return false; // Count every furnace assignment against the same eight physical outputs.
    for (uint8_t channel : {configuration.aAcPresentInputChannel, configuration.bAcPresentInputChannel, configuration.atsPositionAInputChannel, configuration.atsPositionBInputChannel, configuration.vehiclePowerAvailableInputChannel, configuration.generatorRunningInputChannel, configuration.spareInput1Channel, configuration.spareInput2Channel, configuration.camperAcPresentInputChannel}) if (!claim(inputs, channel)) return false; // Check built-in input assignments.
    for (size_t index = 0; index < registry.size(); ++index) { // Visit the complete proposed device registry.
      const ModularDeviceRecord &record = registry.data()[index]; // Inspect one isolated device candidate.
      if (record.enabled && isEnvironmentFamily(record.family) && !strcmp(record.role,"Cabin")) inside=true; // Cabinet temperature must never call for furnace heat.
      if (!record.enabled || record.family != ModularDeviceFamily::LOCAL_IO) continue; // Disabled and nonlocal devices do not claim board channels.
      uint8_t input = 0, output = 0; if (!localDeviceChannels(record, input, output)) return false; // Require a valid local wiring record.
      if ((!canonicalLocalInput(record.id) && !claim(inputs, input)) || (!canonicalLocalOutput(record.id) && !claim(outputs, output))) return false; // Avoid double-counting canonical mirrors while rejecting additional conflicts.
    }
    return !configuration.furnace.outputChannel || !strcmp(configuration.furnace.mode,"off") || inside; // Preserve older unassigned cards while refusing an armed restore without a room sensor.
  }
  static bool projectLocalWiring(ControllerConfiguration &configuration, const SettingsRegistryCandidate &registry, String &error) { // Rebuild existing local runtime mirrors from the candidate registry.
    const bool inverterFeedback = configuration.inverterFeedbackEnabled, generatorFeedback = configuration.generatorFeedbackEnabled; // Preserve the owner's independent feedback enable selections.
    configuration.inverterOutputChannel = 0; configuration.acChargerOutputChannel = 0; configuration.renogyOutputChannel = 0; configuration.generatorOutputChannel = 0; // Release device-owned outputs before applying configured records.
    configuration.aAcPresentInputChannel = 0; configuration.vehiclePowerAvailableInputChannel = 0; configuration.generatorRunningInputChannel = 0; // Release device-owned inputs before applying configured records.
    configuration.inverterFeedbackEnabled = false; configuration.generatorFeedbackEnabled = false; configuration.generatorInstalled = false; // Do not recreate removed equipment from old runtime values.
    for (size_t index = 0; index < registry.size(); ++index) { // Visit every configured device without adding permanent slots.
      const ModularDeviceRecord &record = registry.data()[index]; // Inspect the next isolated record.
      if (record.family != ModularDeviceFamily::LOCAL_IO) continue; // Only local equipment owns board mappings.
      uint8_t input = 0, output = 0; unsigned low = 0, high = 0; // Resolve the existing mapping without touching physical I/O.
      if (!projectLocalDeviceMapping(record, configuration, input, output, low, high, error)) return false; // Preserve existing validation for each mapping.
    }
    configuration.inverterFeedbackEnabled = inverterFeedback; configuration.generatorFeedbackEnabled = generatorFeedback; // An assigned input must not silently re-enable disabled feedback.
    if (!ioCompatible(configuration, registry)) { error = "Two configured functions use the same board channel."; return false; } // Reject conflicting assignments before applying the candidate.
    return true; // The caller may continue validating the complete isolated snapshot.
  }
  static bool projectConnections(ControllerConfiguration &configuration, const SettingsRegistryCandidate &registry, String &error) { // Rebuild legacy connection mirrors from the configured registry.
    configuration.jbdMac[0] = 0; configuration.jbdHardwareId[0] = 0; configuration.jbdSoftwareVersion = 0; configuration.smartShuntMac[0] = 0; configuration.smartShuntKeyHex[0] = 0; // Clear prior primary battery and DC-meter identities before projection.
    configuration.inverterShuntEnabled = false; configuration.inverterShuntMac[0] = 0; configuration.inverterShuntKeyHex[0] = 0; // Clear the prior optional inverter-meter identity.
    configuration.TriStar60Enabled = false; configuration.TriStar60Ip[0] = 0; configuration.ProStar40Enabled = false; configuration.ProStar40UsbIdentity[0] = 0; // Clear the prior canonical Morningstar connection mirrors.
    configuration.SmartSolar30Mac[0][0] = 0; configuration.SmartSolar30KeyHex[0][0] = 0; configuration.SmartSolar30PairingPin[0] = 0; configuration.SmartSolar30VeSerial[0][0] = 0; // Clear the prior canonical Victron connection mirrors.
    bool dcMeter = false, inverterMeter = false, battery = false; // Prevent conflicting enabled measurements and battery ownership.
    for (size_t index = 0; index < registry.size(); ++index) { // Inspect every configured device without inventing new instances.
      const ModularDeviceRecord &record = registry.data()[index]; // Read the next isolated device candidate.
      if (record.family == ModularDeviceFamily::PZEM_DC && strcmp(record.role, "Camper DC loads") && strcmp(record.role, "Additional DC circuit")) { error = "Choose a supported DC meter purpose."; return false; } // Preserve the existing PZEM purpose rules.
      if (record.enabled && record.family == ModularDeviceFamily::JBD_BATTERY && !strcmp(record.id, "jbd")) { if (battery) { error = "The canonical house battery identity is duplicated."; return false; } battery = true; } // Only the canonical primary owns the protected controller connection mirror.
      if (record.enabled && !strcmp(record.role, "Camper DC loads") && (record.family == ModularDeviceFamily::PZEM_DC || record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT)) { if (dcMeter) { error = "Another meter already measures Camper DC loads."; return false; } dcMeter = true; } // Keep the existing shared DC-meter ownership check.
      if (record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT) { // Project all supported shunt roles without creating fixed device slots.
        const bool inverter = smartShuntRoleIsInverterDc(record.role), additional = smartShuntRoleIsIndependent(record.role); // Resolve the configured monitored role and independent branch ownership.
        if (!smartShuntRoleIsValid(record.role)) { error = "Choose what this shunt measures."; return false; } // Reject an unsupported shunt purpose before credentials are projected.
        if (!record.enabled || additional) continue; // Disabled and additional shunts remain represented only by their own registry records.
        if (inverter) { // Project the optional inverter meter.
          if (inverterMeter) { error = "Another shunt already measures the inverter DC input."; return false; } inverterMeter = true; // Reject ambiguous inverter-meter ownership.
          strlcpy(configuration.inverterShuntMac, record.address, sizeof(configuration.inverterShuntMac)); strlcpy(configuration.inverterShuntKeyHex, record.keyHex, sizeof(configuration.inverterShuntKeyHex)); configuration.inverterShuntEnabled = true; // Copy the configured identity into its runtime mirrors.
        } else { // Project the selected camper DC-load meter.
          strlcpy(configuration.smartShuntMac, record.address, sizeof(configuration.smartShuntMac)); strlcpy(configuration.smartShuntKeyHex, record.keyHex, sizeof(configuration.smartShuntKeyHex)); // Copy the configured identity into its runtime mirrors.
        }
        continue; // Do not treat a shunt as a different canonical device.
      }
      if (!record.enabled && !strcmp(record.id, "SmartSolar30")) continue; // Disabled solar records must not recreate live connection ownership; the primary JBD still restores its protected identity.
      if (!projectCanonicalDeviceConnection(record, configuration, error)) return false; // Reuse the existing canonical identity mapping without physical side effects.
      if (record.enabled && record.family == ModularDeviceFamily::JBD_BATTERY && !strcmp(record.id, "jbd") && !configuration.jbdMac[0]) { error = "The primary battery identity is not supported by the configured connection."; return false; } // Reject only the canonical battery record when it cannot own the existing transport.
    }
    return true; // The isolated candidate now reflects only configured identities.
  }
  static bool localChangesSafe(const SettingsRegistryCandidate &registry, const ControllerConfiguration &configuration, String &error) { // Apply existing physical output gates to the entire proposed registry.
    for (size_t index = 0; index < registry.size(); ++index) { // Inspect each proposed local mapping.
      const ModularDeviceRecord &record = registry.data()[index]; if (record.family != ModularDeviceFamily::LOCAL_IO) continue; // Other transports do not own board output mappings.
      const ModularDeviceRecord *old = findModularDevice(record.id); if (old && old->family != ModularDeviceFamily::LOCAL_IO) old = nullptr; // Compare only a previous local owner.
      uint8_t input = 0, output = 0; if (!localDeviceChannels(record, input, output)) { error = "Choose None or a channel from 1 to 8."; return false; } // Require a valid proposed mapping.
      unsigned parsedInput = 0, parsedOutput = 0, low = localDeviceInputActiveLow(record), high = localDeviceOutputActiveHigh(record); sscanf(record.serial, "%u,%u,%u,%u", &parsedInput, &parsedOutput, &low, &high); // Resolve the same proposed polarity as the existing control path.
      bool changed = false; if (!inspectLocalMappingSafety(record, old, input, output, low, high, changed, error)) return false; // Require the existing inactive-output checks.
      if (changed && !strcmp(record.id, "inverter") && configuration.inverterRemote.automaticSocEnabled) { error = "Turn off Auto before changing the inverter connections."; return false; } // A different output must start under manual control.
    }
    for (const ModularDeviceRecord &old : modularDevices) { // Check outputs owned by local records removed from the candidate.
      if (!old.used || old.family != ModularDeviceFamily::LOCAL_IO) continue; // Ignore unconfigured and nonlocal records.
      bool retained = false; for (size_t index = 0; index < registry.size(); ++index) if (!strcmp(registry.data()[index].id, old.id) && registry.data()[index].family == ModularDeviceFamily::LOCAL_IO) { retained = true; break; } // Find the same local owner in the proposed registry.
      if (retained) continue; // Its transition was already checked above.
      struct PrivateRecord { ModularDeviceRecord value{}; ~PrivateRecord() { mbedtls_platform_zeroize(&value, sizeof(value)); } } removed; removed.value = old; removed.value.enabled = false; // Model removal without changing the live registry.
      uint8_t input = 0, output = 0; if (!localDeviceChannels(removed.value, input, output)) { error = "The existing device wiring is invalid."; return false; } // Refuse to bypass an invalid old mapping.
      unsigned parsedInput = 0, parsedOutput = 0, low = localDeviceInputActiveLow(old), high = localDeviceOutputActiveHigh(old); sscanf(old.serial, "%u,%u,%u,%u", &parsedInput, &parsedOutput, &low, &high); // Preserve the existing output polarity during removal.
      bool changed = false; if (!inspectLocalMappingSafety(removed.value, &old, input, output, low, high, changed, error)) return false; // Apply the same inactive-output check as ordinary removal.
      if (changed && !strcmp(old.id, "inverter") && configuration.inverterRemote.automaticSocEnabled) { error = "Turn off Auto before changing the inverter connections."; return false; } // A different output must start under manual control.
    }
    return true; // The caller must hold the control-state mutex and recheck before publishing.
  }
 private:
  static int compareIds(const void *first, const void *second) { return strcmp((*static_cast<ModularDeviceRecord *const *>(first))->id, (*static_cast<ModularDeviceRecord *const *>(second))->id); } // Sort by stable ID without changing it.
  static int comparePzemUnits(const void *first, const void *second) { return int((*static_cast<ModularDeviceRecord *const *>(first))->modbusUnitId) - int((*static_cast<ModularDeviceRecord *const *>(second))->modbusUnitId); } // Sort shared-bus meter identities by Modbus unit.
  static int compareEndpoints(const void *first, const void *second) { // Sort by transport, address and unit for duplicate detection.
    const ModularDeviceRecord &a = **static_cast<ModularDeviceRecord *const *>(first), &b = **static_cast<ModularDeviceRecord *const *>(second); // Inspect the two existing records.
    const char *peerA=radioEndpoint(a), *peerB=radioEndpoint(b); // Keep all radio peers adjacent even on mixed transports.
    const int transport=int(peerA ? ModularDeviceTransport::BLUETOOTH_LE : a.transport)-int(peerB ? ModularDeviceTransport::BLUETOOTH_LE : b.transport); // Sort by the effective endpoint.
    if (transport) return transport; // Different buses may reuse a name.
    const int address=strcasecmp(peerA ? peerA : a.address,peerB ? peerB : b.address); if (address) return address; // Ignore only the model prefix.
    return int(a.modbusUnitId) - int(b.modbusUnitId); // Place identical PZEM units next to each other.
  }
};
struct IPhonePairingSettingsRecord { // Own the complete private iPhone pairing identity inside the settings transaction.
  static constexpr size_t IDENTITY_MAX = 256; // Bound HostID and SystemBUID storage.
  static constexpr size_t BLOB_MAX = 16384; // Bound each certificate or private-key PEM value.
  char hostId[IDENTITY_MAX]{}; // Retain the configured HostID without exposing it through diagnostics.
  char systemBuid[IDENTITY_MAX]{}; // Retain the configured SystemBUID without exposing it through diagnostics.
  char deviceUdid[IDENTITY_MAX]{}; // Retain the actual USB-captured device UDID bound to this record.
  char *deviceCertificate = nullptr; size_t deviceCertificateBytes = 0; // Own the device certificate in PSRAM.
  char *hostCertificate = nullptr; size_t hostCertificateBytes = 0; // Own the host certificate in PSRAM.
  char *rootCertificate = nullptr; size_t rootCertificateBytes = 0; // Own the root certificate in PSRAM.
  char *hostPrivateKey = nullptr; size_t hostPrivateKeyBytes = 0; // Own the host private key in PSRAM.
  char *rootPrivateKey = nullptr; size_t rootPrivateKeyBytes = 0; // Own the root private key in PSRAM.
  char *escrowBag = nullptr; size_t escrowBagBytes = 0; // Own the optional successful-pairing escrow bag in PSRAM.
  bool present = false; // Distinguish an absent legacy record from a complete saved record.
  ~IPhonePairingSettingsRecord() { clear(); } // Erase all private material when the owner leaves scope.
  void clear() { clearBlob(deviceCertificate, deviceCertificateBytes); clearBlob(hostCertificate, hostCertificateBytes); clearBlob(rootCertificate, rootCertificateBytes); clearBlob(hostPrivateKey, hostPrivateKeyBytes); clearBlob(rootPrivateKey, rootPrivateKeyBytes); clearBlob(escrowBag, escrowBagBytes); mbedtls_platform_zeroize(hostId, sizeof(hostId)); mbedtls_platform_zeroize(systemBuid, sizeof(systemBuid)); mbedtls_platform_zeroize(deviceUdid, sizeof(deviceUdid)); present = false; } // Clear every identity field and owned allocation.
  static void clearBlob(char *&data, size_t &bytes) { if (data) { mbedtls_platform_zeroize(data, bytes + 1U); heap_caps_free(data); } data = nullptr; bytes = 0; } // Zero and release one PSRAM-owned private blob.
  static bool copyBinaryBlob(char *&destination, size_t &destinationBytes, const uint8_t *source, size_t sourceBytes) { if ((!source && sourceBytes) || sourceBytes == 0 || sourceBytes > BLOB_MAX) return false; char *replacement = static_cast<char *>(heap_caps_malloc(sourceBytes + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!replacement) return false; memcpy(replacement, source, sourceBytes); replacement[sourceBytes] = 0; clearBlob(destination, destinationBytes); destination = replacement; destinationBytes = sourceBytes; return true; } // Replace one binary escrow value without treating NUL as a terminator while retaining a wipe sentinel.
  static bool copyBlob(char *&destination, size_t &destinationBytes, const char *source, size_t sourceBytes) { if ((!source && sourceBytes) || sourceBytes == 0 || sourceBytes > BLOB_MAX || memchr(source, 0, sourceBytes)) return false; char *replacement = static_cast<char *>(heap_caps_malloc(sourceBytes + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!replacement) return false; memcpy(replacement, source, sourceBytes); replacement[sourceBytes] = 0; clearBlob(destination, destinationBytes); destination = replacement; destinationBytes = sourceBytes; return true; } // Replace one blob only after complete bounded allocation and copy.
  bool copyFrom(const IPhonePairingSettingsRecord &source) { IPhonePairingSettingsRecord replacement; if (!source.present) { clear(); return true; } if (!source.hostId[0] || !source.systemBuid[0] || !source.deviceUdid[0] || strnlen(source.hostId, sizeof(hostId)) >= sizeof(hostId) || strnlen(source.systemBuid, sizeof(systemBuid)) >= sizeof(systemBuid) || strnlen(source.deviceUdid, sizeof(deviceUdid)) >= sizeof(deviceUdid)) return false; strlcpy(replacement.hostId, source.hostId, sizeof(replacement.hostId)); strlcpy(replacement.systemBuid, source.systemBuid, sizeof(replacement.systemBuid)); strlcpy(replacement.deviceUdid, source.deviceUdid, sizeof(replacement.deviceUdid)); if (!copyBlob(replacement.deviceCertificate, replacement.deviceCertificateBytes, source.deviceCertificate, source.deviceCertificateBytes) || !copyBlob(replacement.hostCertificate, replacement.hostCertificateBytes, source.hostCertificate, source.hostCertificateBytes) || !copyBlob(replacement.rootCertificate, replacement.rootCertificateBytes, source.rootCertificate, source.rootCertificateBytes) || !copyBlob(replacement.hostPrivateKey, replacement.hostPrivateKeyBytes, source.hostPrivateKey, source.hostPrivateKeyBytes) || !copyBlob(replacement.rootPrivateKey, replacement.rootPrivateKeyBytes, source.rootPrivateKey, source.rootPrivateKeyBytes) || (source.escrowBagBytes && !copyBinaryBlob(replacement.escrowBag, replacement.escrowBagBytes, reinterpret_cast<const uint8_t *>(source.escrowBag), source.escrowBagBytes))) return false; replacement.present = true; swapExtended(replacement); return true; } // Copy a complete record atomically while retaining the prior record on allocation failure.
  bool setFromBuffers(const char *udid, size_t udidBytes, const char *host, size_t hostBytes, const char *system, size_t systemBytes, const uint8_t *device, size_t deviceBytes, const uint8_t *hostCertificateBytes, size_t hostCertificateLength, const uint8_t *root, size_t rootBytes, const uint8_t *hostKey, size_t hostKeyBytes, const uint8_t *rootKey, size_t rootKeyBytes, const uint8_t *escrow, size_t escrowBytes = 0) { IPhonePairingSettingsRecord replacement; if (!udid || !host || !system || udidBytes == 0 || udidBytes >= sizeof(replacement.deviceUdid) || hostBytes == 0 || hostBytes >= sizeof(replacement.hostId) || systemBytes == 0 || systemBytes >= sizeof(replacement.systemBuid) || !device || !hostCertificateBytes || !root || !hostKey || !rootKey || memchr(udid, 0, udidBytes) || memchr(host, 0, hostBytes) || memchr(system, 0, systemBytes)) return false; memcpy(replacement.deviceUdid, udid, udidBytes); replacement.deviceUdid[udidBytes] = 0; memcpy(replacement.hostId, host, hostBytes); replacement.hostId[hostBytes] = 0; memcpy(replacement.systemBuid, system, systemBytes); replacement.systemBuid[systemBytes] = 0; if (!copyBlob(replacement.deviceCertificate, replacement.deviceCertificateBytes, reinterpret_cast<const char *>(device), deviceBytes) || !copyBlob(replacement.hostCertificate, replacement.hostCertificateBytes, reinterpret_cast<const char *>(hostCertificateBytes), hostCertificateLength) || !copyBlob(replacement.rootCertificate, replacement.rootCertificateBytes, reinterpret_cast<const char *>(root), rootBytes) || !copyBlob(replacement.hostPrivateKey, replacement.hostPrivateKeyBytes, reinterpret_cast<const char *>(hostKey), hostKeyBytes) || !copyBlob(replacement.rootPrivateKey, replacement.rootPrivateKeyBytes, reinterpret_cast<const char *>(rootKey), rootKeyBytes) || (escrowBytes && !copyBinaryBlob(replacement.escrowBag, replacement.escrowBagBytes, escrow, escrowBytes))) return false; replacement.present = true; swapExtended(replacement); return true; } // Atomically stage caller-owned USB-bound identity, certificates, keys and optional binary escrow bytes.
  void swap(IPhonePairingSettingsRecord &other) { char host[IDENTITY_MAX], system[IDENTITY_MAX]; memcpy(host, hostId, sizeof(host)); memcpy(system, systemBuid, sizeof(system)); memcpy(hostId, other.hostId, sizeof(hostId)); memcpy(systemBuid, other.systemBuid, sizeof(systemBuid)); memcpy(other.hostId, host, sizeof(host)); memcpy(other.systemBuid, system, sizeof(system)); char *device = deviceCertificate; size_t deviceBytes = deviceCertificateBytes; deviceCertificate = other.deviceCertificate; deviceCertificateBytes = other.deviceCertificateBytes; other.deviceCertificate = device; other.deviceCertificateBytes = deviceBytes; char *hostCert = hostCertificate; size_t hostCertBytes = hostCertificateBytes; hostCertificate = other.hostCertificate; hostCertificateBytes = other.hostCertificateBytes; other.hostCertificate = hostCert; other.hostCertificateBytes = hostCertBytes; char *root = rootCertificate; size_t rootBytes = rootCertificateBytes; rootCertificate = other.rootCertificate; rootCertificateBytes = other.rootCertificateBytes; other.rootCertificate = root; other.rootCertificateBytes = rootBytes; char *hostKey = hostPrivateKey; size_t hostKeyBytes = hostPrivateKeyBytes; hostPrivateKey = other.hostPrivateKey; hostPrivateKeyBytes = other.hostPrivateKeyBytes; other.hostPrivateKey = hostKey; other.hostPrivateKeyBytes = hostKeyBytes; char *rootKey = rootPrivateKey; size_t rootKeyBytes = rootPrivateKeyBytes; rootPrivateKey = other.rootPrivateKey; rootPrivateKeyBytes = other.rootPrivateKeyBytes; other.rootPrivateKey = rootKey; other.rootPrivateKeyBytes = rootKeyBytes; bool state = present; present = other.present; other.present = state; mbedtls_platform_zeroize(host, sizeof(host)); mbedtls_platform_zeroize(system, sizeof(system)); } // Exchange complete ownership without allocating or publishing a partial record.
  void swapExtended(IPhonePairingSettingsRecord &other) { swap(other); char udid[IDENTITY_MAX]; memcpy(udid, deviceUdid, sizeof(udid)); memcpy(deviceUdid, other.deviceUdid, sizeof(deviceUdid)); memcpy(other.deviceUdid, udid, sizeof(udid)); char *escrow = escrowBag; size_t escrowBytes = escrowBagBytes; escrowBag = other.escrowBag; escrowBagBytes = other.escrowBagBytes; other.escrowBag = escrow; other.escrowBagBytes = escrowBytes; mbedtls_platform_zeroize(udid, sizeof(udid)); } // Exchange the added device binding and optional escrow value alongside the original record fields.
};

static IPhonePairingSettingsRecord iphonePairingSettings; // Keep the applied pairing identity in the same firmware-owned settings domain.
static std::atomic<bool> settingsUsbHostStartPending{false}; // Keep the recovered USB-host startup marker in the live settings projection.
static std::atomic<bool> settingsUsbHostMarkerPresent{false}; // Distinguish an old settings file from one that explicitly saved the SD marker.

class SettingsSnapshot { // Hold one complete proposed installation separately from live control state.
 public:
  ControllerConfiguration controller{}; // Retain controller policies and wiring while validating the candidate.
  EthernetProfile ethernet{}; // Keep the proposed wired settings separate from the active interface.
  WifiProfileJournal::Profile wifi{}; // Keep the proposed station and hotspot settings together.
  IPhonePairingSettingsRecord pairing; // Keep the optional iPhone identity in the same complete snapshot.
  bool usbHostStartPending = false; // Keep the persistent USB-host interrupted-start marker in the same settings document.
  bool usbHostMarkerPresent = false; // Preserve whether the loaded file explicitly included the recovery marker.
  SettingsRegistryCandidate devices; // Retain the complete dynamic registry in checked PSRAM storage.
  SettingsSnapshot() = default; // Construct an isolated candidate before filling it from saved data.
  static SettingsSnapshot *create() { // Allocate the complete snapshot outside the internal networking heap.
    void *memory = heap_caps_malloc(sizeof(SettingsSnapshot), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); // Reserve an aligned PSRAM block for the candidate.
    return memory ? new (memory) SettingsSnapshot() : nullptr; // Construct only after allocation succeeds.
  }
  static void destroy(SettingsSnapshot *snapshot) { // Release a candidate created in PSRAM.
    if (!snapshot) return; // Permit cleanup of an unavailable allocation.
    snapshot->~SettingsSnapshot(); mbedtls_platform_zeroize(snapshot, sizeof(SettingsSnapshot)); heap_caps_free(snapshot); // Run private cleanup, clear the object and free its memory.
  }
  SettingsSnapshot(const SettingsSnapshot &) = delete; // Keep private network and device buffers under one owner.
  SettingsSnapshot &operator=(const SettingsSnapshot &) = delete; // Prevent copying private credentials accidentally.
  ~SettingsSnapshot() { // Erase private settings after validation or application finishes.
    mbedtls_platform_zeroize(&wifi, sizeof(wifi)); mbedtls_platform_zeroize(&controller, sizeof(controller)); // Clear temporary Wi-Fi credentials and controller identity data.
  }
};
class SettingsRuntimePlan { // Prepare a complete replacement registry before publishing settings.
 public:
  SettingsRuntimePlan() = default; // Start without a prepared runtime registry.
  SettingsRuntimePlan(const SettingsRuntimePlan &) = delete; // Keep one owner for prepared device credentials.
  SettingsRuntimePlan &operator=(const SettingsRuntimePlan &) = delete; // Prevent accidental registry copies.
  ~SettingsRuntimePlan() { clear(); } // Erase whichever registry remains owned after a swap or failure.
  static SettingsRuntimePlan *create() { void *memory = heap_caps_malloc(sizeof(SettingsRuntimePlan), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); return memory ? new (memory) SettingsRuntimePlan() : nullptr; } // Allocate the plan object outside internal network RAM.
  static void destroy(SettingsRuntimePlan *plan) { if (!plan) return; plan->~SettingsRuntimePlan(); mbedtls_platform_zeroize(plan, sizeof(SettingsRuntimePlan)); heap_caps_free(plan); } // Clear and release the plan.
  bool prepare(const SettingsRegistryCandidate &candidate) { // Build a replacement with enough checked capacity before any commit.
    if (prepared_) return false; // Do not reuse a plan that already owns a registry.
    if (!candidate.size()) return prepareInventory(); // Prepare an empty controller inventory before an empty registry can be committed.
#if defined(CONFIG_SPIRAM_USE_MALLOC) && defined(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) // Use the installed core's documented external-allocation threshold.
    const size_t minimum = static_cast<size_t>(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) / sizeof(ModularDeviceRecord) + 1U; // Request enough capacity for ordinary malloc to prefer PSRAM.
    const size_t capacity = candidate.size() > minimum ? candidate.size() : minimum; // Preserve dynamic growth without imposing a device count limit.
    if (capacity > records_.max_size() || capacity > SIZE_MAX / sizeof(ModularDeviceRecord) || heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < capacity * sizeof(ModularDeviceRecord)) return false; // Refuse an overflowing or unavailable external allocation.
    try { records_.reserve(capacity); } catch (const std::bad_alloc &) { return false; } // Reject allocation failure before changing live devices.
    if (!records_.data() || !esp_ptr_external_ram(records_.data())) { clear(); return false; } // Never accept a replacement that consumed scarce internal network RAM.
    for (size_t index = 0; index < candidate.size(); ++index) records_.push_back(candidate.data()[index]); // Copy each validated record without further allocation.
    if (!prepareInventory()) { clear(); return false; } // Reserve every required controller state before touching the live registry.
    return true; // The caller may later swap both complete inventories under the control-state mutex.
#else // A different core must not silently guess its malloc policy.
    return false; // Keep the current registry intact until external allocation behavior is established.
#endif
  }
  bool swapIntoLive() { // Replace the registry only after the caller has acquired its live-state reservation.
    if (!prepared_ || !inventory_ || !meterInventory_ || !victronInventory_ || !morningstarInventory_ || !solarCommands_) return false; // Refuse an incomplete device, transport or policy runtime inventory.
    size_t index = 0; // Match prepared controller states to their configured records in order.
    for (const ModularDeviceRecord &record : records_) { // Preserve live readings only for an unchanged physical charger identity.
      if (!isCharger(record)) continue; // Other configured devices do not own controller-state records.
      ControllerState &destination = (*inventory_)[index++]; const ModularDeviceRecord *oldRecord = findModularDevice(record.id); ControllerState *oldState = findController(record.id); // Inspect the still-live state before exchanging ownership.
      if (oldRecord && oldState && oldState->kind == destination.kind && sameIdentity(*oldRecord, record) && !strcmp(oldRecord->role, record.role)) destination = *oldState; // Keep telemetry only when the same enabled identity and measurement purpose remain assigned.
      strlcpy(destination.id, record.id, sizeof(destination.id)); strlcpy(destination.name, record.name, sizeof(destination.name)); destination.enabled = true; // Apply the configured identity and name without allocating.
    }
    size_t meterIndex = 0; // Match prepared meter states to their configured records in order.
    for (const ModularDeviceRecord &record : records_) { // Preserve readings only for the same physical meter and purpose.
      if (!isMeter(record)) continue; // Other records do not own a PZEM runtime state.
      PzemAcMeterState &destination = (*meterInventory_)[meterIndex++]; const ModularDeviceRecord *oldRecord = findModularDevice(record.id); PzemAcMeterState *oldState = configuredPzemAcMeter(record.id); // Inspect the still-live identity before swapping containers.
      if (oldRecord && oldState && sameIdentity(*oldRecord, record) && !strcmp(oldRecord->role, record.role)) destination = *oldState; // Keep observations only for an unchanged meter.
      strlcpy(destination.id, record.id, sizeof(destination.id)); destination.unitId = record.modbusUnitId; destination.dc = record.family == ModularDeviceFamily::PZEM_DC; // Apply the validated meter identity without allocating.
    }
    captureVictronRuntime(victronInventory_, records_.data(), records_.size()); // Preserve only still-current Bluetooth observations before retiring old identities.
    for (const ModularDeviceRecord &old : modularDevices) { // Retire caches belonging to devices removed or reconfigured by this transaction.
      if (!old.used || !old.enabled) continue; // Disabled records do not own live telemetry.
      const ModularDeviceRecord *next = nullptr; for (const ModularDeviceRecord &record : records_) if (!strcmp(record.id, old.id)) { next = &record; break; } // Find the same stable identity in the proposed registry.
      if (next && next->enabled && sameIdentity(old, *next) && !strcmp(old.role, next->role)) continue; // Keep fresh data only for the same physical identity and measurement purpose.
      if (old.family == ModularDeviceFamily::PZEM_AC || old.family == ModularDeviceFamily::PZEM_DC) forgetPzemAcMeter(old.id); // Drop removed meter state and any pending response ownership.
      if (isEnvironmentFamily(old.family)) forgetEnvironmentSensor(old.id); // Discard in-flight samples after a restore changes the address or role.
      if (old.family == ModularDeviceFamily::MORNINGSTAR) resetMorningstarUsbDeviceState(old.id); // Retire prior polling and control readback before the new identity is used.
      if (old.family == ModularDeviceFamily::VICTRON_SMARTSHUNT) { // Clear only the measured branches and additional-shunt cache owned by this identity.
        forgetAdditionalShunt(old.id); // Remove any separately tracked shunt readings.
        if (!strcmp(old.role, "Camper DC loads")) { dcLoadMeterState = DcLoadMeterState{}; smartShuntBluetoothSignals[0] = RadioSignal{}; } // Do not attribute old DC-load data to a replacement.
        if (smartShuntRoleIsInverterDc(old.role)) { inverterLoadMeterState = InverterLoadMeterState{}; smartShuntBluetoothSignals[1] = RadioSignal{}; } // Do not attribute old inverter-load data to a replacement.
      }
      if (old.family == ModularDeviceFamily::JBD_BATTERY && !strcmp(old.id, "jbd")) requestJbdConnectionRefresh(); // Let only the protected primary BLE owner retire a changed identity after this guarded exchange.
    }
    for (const ModularDeviceRecord &next : records_) { // Initialize new measurement ownership without borrowing an earlier device's readings.
      if (!next.used || !next.enabled) continue; // Disabled records do not claim live measurements.
      const ModularDeviceRecord *old = findModularDevice(next.id); // Compare the proposed identity with the current registry.
      if (old && old->enabled && sameIdentity(*old, next) && !strcmp(old->role, next.role)) continue; // Preserve unchanged live state.
      if (next.family == ModularDeviceFamily::VICTRON_SMARTSHUNT && !strcmp(next.role, "Camper DC loads")) { dcLoadMeterState = DcLoadMeterState{}; smartShuntBluetoothSignals[0] = RadioSignal{}; } // Start a new DC-load owner without old readings.
      if (next.family == ModularDeviceFamily::VICTRON_SMARTSHUNT && smartShuntRoleIsInverterDc(next.role)) { inverterLoadMeterState = InverterLoadMeterState{}; smartShuntBluetoothSignals[1] = RadioSignal{}; } // Start a new inverter-load owner without old readings.
      if (next.family == ModularDeviceFamily::JBD_BATTERY && !strcmp(next.id, "jbd")) requestJbdConnectionRefresh(); // Schedule only the canonical primary identity on the existing BLE owner.
    }
    captureMorningstarRuntime(morningstarInventory_, records_.data(), records_.size()); captureSolarCommands(solarCommands_, records_.data(), records_.size()); // Capture unchanged charger protocol and policy evidence immediately before the allocation-free exchange.
    modularDevices.swap(records_); invalidateMorningstarRegistryEpoch(); controllers.swap(*inventory_); pzemAcMeters.swap(*meterInventory_); controllerCount = controllers.size(); // Exchange the complete registry and invalidate stale Morningstar responses before publishing runtime inventories.
    swapMorningstarRuntime(morningstarInventory_); // Exchange model-specific polling and command-evidence state for the new registry.
    swapSolarCommands(solarCommands_); // Exchange policy-command confirmation without transferring it to a replacement charger.
    swapVictronRuntime(victronInventory_); // Exchange Bluetooth observations and retire pre-change packets after the registry changes.
    rebindVictronUsbControllerStates(); // Redirect retained USB pointers before the old controller states can be released.
    prepared_ = false; return true; // Keep the old containers owned by this plan until its safe destruction.
  }
 private:
  static bool isCharger(const ModularDeviceRecord &record) { return record.used && record.enabled && (record.family == ModularDeviceFamily::MORNINGSTAR || record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR); } // Match the established runtime inventory's supported charger families.
  static bool isMeter(const ModularDeviceRecord &record) { return record.used && record.enabled && (record.family == ModularDeviceFamily::PZEM_AC || record.family == ModularDeviceFamily::PZEM_DC) && record.transport == ModularDeviceTransport::RS485 && record.modbusUnitId >= 1 && record.modbusUnitId <= 247; } // Match the existing enabled PZEM transport ownership rule.
  static bool sameIdentity(const ModularDeviceRecord &first, const ModularDeviceRecord &second) { return sameModularTransportIdentity(first, second); } // Share the physical-identity comparison with the Bluetooth runtime owner.
  bool prepareInventory() { // Allocate every charger state before the live-state exchange.
    const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT; const size_t reserve = 12288U; // Preserve the network and control memory margin.
    size_t count = 0; for (const ModularDeviceRecord &record : records_) if (isCharger(record) || isMeter(record)) ++count; // Count both charger and PZEM runtime records.
    const size_t largestState = sizeof(ControllerState) > sizeof(PzemAcMeterState) ? sizeof(ControllerState) : sizeof(PzemAcMeterState); const size_t nodeEstimate = largestState > 512U ? largestState : 512U; // Conservatively estimate each default-allocator deque node.
    if (count > (SIZE_MAX - reserve - 1024U) / (nodeEstimate + 2U * sizeof(void *))) return false; // Reject an overflowing reservation calculation for both deque owners.
    const size_t estimate = reserve + 1024U + count * (nodeEstimate + 2U * sizeof(void *)); // Keep the network margin outside both estimated inventory allocations.
    if (heap_caps_get_free_size(internal) < estimate) return false; // Avoid consuming the measured network reserve while preparing the replacement.
    void *memory = heap_caps_malloc(sizeof(std::deque<ControllerState>), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!memory) return false; // Keep the container owner outside scarce internal network RAM.
    void *meterMemory = heap_caps_malloc(sizeof(std::deque<PzemAcMeterState>), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!meterMemory) { heap_caps_free(memory); return false; } // Allocate the detached meter-container owner in PSRAM.
    try { // Treat container or node allocation failure as a rejected settings change.
      inventory_ = new (memory) std::deque<ControllerState>(); // Construct an independent runtime inventory.
      meterInventory_ = new (meterMemory) std::deque<PzemAcMeterState>(); // Construct an independent PZEM runtime inventory.
      for (const ModularDeviceRecord &record : records_) { // Create one offline state for every configured enabled charger.
        if (!isCharger(record)) continue; // Noncharger records do not require a controller-state node.
        inventory_->emplace_back(); ControllerState &state = inventory_->back(); // Allocate the node while the live inventory is still untouched.
        state.kind = record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR ? ChargerKind::SMARTSOLAR30 : !strcmp(record.type, "TriStar60") ? ChargerKind::TRISTAR60 : !strcmp(record.type, "SunSaverMPPT") ? ChargerKind::SUNSAVER_MPPT : ChargerKind::PROSTAR40; // Match the established device-to-protocol mapping.
        strlcpy(state.id, record.id, sizeof(state.id)); strlcpy(state.name, record.name, sizeof(state.name)); state.enabled = true; // Initialize a distinct offline identity without inventing telemetry.
      }
      for (const ModularDeviceRecord &record : records_) { if (isMeter(record)) { meterInventory_->emplace_back(); PzemAcMeterState &state = meterInventory_->back(); strlcpy(state.id, record.id, sizeof(state.id)); state.unitId = record.modbusUnitId; state.dc = record.family == ModularDeviceFamily::PZEM_DC; } } // Prepare each enabled meter as offline until a real response arrives.
    } catch (const std::bad_alloc &) { if (meterInventory_) { meterInventory_->~deque(); meterInventory_ = nullptr; } if (inventory_) { inventory_->~deque(); inventory_ = nullptr; } heap_caps_free(meterMemory); heap_caps_free(memory); return false; } // Leave live devices unchanged if any allocation fails.
    victronInventory_ = prepareVictronRuntime(records_.data(), records_.size()); // Prepare all configured Bluetooth observations before the transaction can publish.
    morningstarInventory_ = victronInventory_ ? prepareMorningstarRuntime(records_.data(), records_.size()) : nullptr; // Prepare model-specific charger polling and command-evidence storage.
    solarCommands_ = morningstarInventory_ ? prepareSolarCommands(records_.data(), records_.size()) : nullptr; // Prepare independent policy-command records before publication.
    if (!victronInventory_ || !morningstarInventory_ || !solarCommands_ || heap_caps_get_free_size(internal) < reserve) { destroySolarCommands(solarCommands_); solarCommands_ = nullptr; destroyMorningstarRuntime(morningstarInventory_); morningstarInventory_ = nullptr; destroyVictronRuntime(victronInventory_); victronInventory_ = nullptr; meterInventory_->~deque(); heap_caps_free(meterInventory_); meterInventory_ = nullptr; inventory_->~deque(); heap_caps_free(inventory_); inventory_ = nullptr; return false; } // Release candidates on allocation failure or loss of the network margin.
    prepared_ = true; return true; // Permit a later allocation-free exchange under the shared state boundary.
  }
  void clear() { // Erase private identity data before releasing the owned registry allocation.
    static_assert(std::is_trivially_destructible<ModularDeviceRecord>::value, "Device records must be safe to erase before release"); // Ensure wiping cannot invalidate a nontrivial destructor.
    if (records_.data() && records_.capacity()) mbedtls_platform_zeroize(records_.data(), records_.capacity() * sizeof(ModularDeviceRecord)); // Clear used and formerly used private record slots.
    std::vector<ModularDeviceRecord>().swap(records_); // Release the allocation without retaining old records.
    if (inventory_) { inventory_->~deque(); heap_caps_free(inventory_); inventory_ = nullptr; } prepared_ = false; // Release the detached inventory only after USB pointers have been rebound.
    if (meterInventory_) { meterInventory_->~deque(); heap_caps_free(meterInventory_); meterInventory_ = nullptr; } // Release the detached PZEM inventory after the guarded exchange.
    destroyVictronRuntime(victronInventory_); victronInventory_ = nullptr; // Release detached Bluetooth runtime storage after the guarded exchange.
    destroyMorningstarRuntime(morningstarInventory_); morningstarInventory_ = nullptr; // Release detached charger-protocol storage after the guarded exchange.
    destroySolarCommands(solarCommands_); solarCommands_ = nullptr; // Release detached policy-command storage after the guarded exchange.
  }
  std::vector<ModularDeviceRecord> records_; std::deque<ControllerState> *inventory_ = nullptr; std::deque<PzemAcMeterState> *meterInventory_ = nullptr; PreparedVictronRuntime *victronInventory_ = nullptr; PreparedMorningstarRuntime *morningstarInventory_ = nullptr; PreparedSolarCommands *solarCommands_ = nullptr; bool prepared_ = false; // Own detached device, transport and policy runtime inventories.
};
class SettingsIPhonePairingCodec { // Encode and validate the optional private iPhone pairing section.
  static int base64Value(uint8_t value) { // Decode one standard base64 alphabet byte without accepting alternate alphabets.
    if (value >= 'A' && value <= 'Z') return int(value - 'A'); // Decode uppercase alphabet values.
    if (value >= 'a' && value <= 'z') return int(value - 'a' + 26); // Decode lowercase alphabet values.
    if (value >= '0' && value <= '9') return int(value - '0' + 52); // Decode decimal alphabet values.
    if (value == '+') return 62; // Decode the standard plus symbol.
    if (value == '/') return 63; // Decode the standard slash symbol.
    return -1; // Reject whitespace, URL-safe variants and malformed bytes.
  }
  static bool writeEscrowBag(JsonObject out, const IPhonePairingSettingsRecord &record) { // Serialize binary escrow as bounded printable base64.
    if (!record.escrowBagBytes) return true; // Omit the optional field when pairing did not return escrow data.
    if (!record.escrowBag || record.escrowBagBytes > IPhonePairingSettingsRecord::BLOB_MAX) return false; // Reject missing or oversized source data; the fixed bound makes the arithmetic below safe.
    const size_t encodedBytes = ((record.escrowBagBytes + 2U) / 3U) * 4U; // Bound the exact encoded representation before allocating it.
    if (encodedBytes > ((IPhonePairingSettingsRecord::BLOB_MAX + 2U) / 3U) * 4U) return false; // Keep the serialized value within the documented binary bound.
    char *encoded = static_cast<char *>(heap_caps_malloc(encodedBytes + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!encoded) return false; // Allocate the full bounded encoded secret in PSRAM or fail without a partial save.
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; // Use the standard base64 alphabet.
    const uint8_t *source = reinterpret_cast<const uint8_t *>(record.escrowBag); size_t written = 0; // Read binary escrow and track exact output bytes.
    for (size_t offset = 0; offset < record.escrowBagBytes; offset += 3U) { const size_t remaining = record.escrowBagBytes - offset; const uint32_t block = (uint32_t(source[offset]) << 16U) | (uint32_t(remaining > 1U ? source[offset + 1U] : 0U) << 8U) | uint32_t(remaining > 2U ? source[offset + 2U] : 0U); encoded[written++] = alphabet[(block >> 18U) & 0x3FU]; encoded[written++] = alphabet[(block >> 12U) & 0x3FU]; encoded[written++] = remaining > 1U ? alphabet[(block >> 6U) & 0x3FU] : '='; encoded[written++] = remaining > 2U ? alphabet[block & 0x3FU] : '='; } // Encode all binary bytes into the preallocated exact-size buffer.
    encoded[written] = 0; const bool stored = written == encodedBytes && out["EscrowBag"].set(ArduinoJson::JsonString(encoded, written, false)); mbedtls_platform_zeroize(encoded, encodedBytes + 1U); heap_caps_free(encoded); return stored; // Copy the complete value into the private document and wipe the temporary secret.
  }
  static bool readEscrowBag(JsonObjectConst in, IPhonePairingSettingsRecord &replacement) { // Decode and validate one optional base64 escrow value into owned binary storage.
    if (!in.containsKey("EscrowBag")) return true; // Preserve the valid no-escrow pairing result.
    JsonString encoded = in["EscrowBag"].as<JsonString>(); const size_t encodedBytes = encoded.size(); // Read only the JSON string representation.
    if (!encoded.c_str() || encodedBytes == 0 || (encodedBytes & 3U) != 0 || encodedBytes > ((IPhonePairingSettingsRecord::BLOB_MAX + 2U) / 3U) * 4U) return false; // Require bounded complete base64 quartets.
    size_t padding = 0; if (encoded.c_str()[encodedBytes - 1U] == '=') padding = 1; if (encodedBytes > 1U && encoded.c_str()[encodedBytes - 2U] == '=') padding++; if (padding > 2U || padding > encodedBytes / 4U) return false; // Count only terminal padding and reject impossible forms.
    const size_t decodedBytes = (encodedBytes / 4U) * 3U - padding; if (!decodedBytes || decodedBytes > IPhonePairingSettingsRecord::BLOB_MAX) return false; // Reject empty or oversized decoded values.
    char *decoded = static_cast<char *>(heap_caps_malloc(decodedBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!decoded) return false; // Allocate the exact binary length without a terminator assumption.
    size_t output = 0; bool valid = true; // Track decoding separately so no partial length is published.
    for (size_t offset = 0; offset < encodedBytes && valid; offset += 4U) { const uint8_t a = encoded.c_str()[offset]; const uint8_t b = encoded.c_str()[offset + 1U]; const uint8_t c = encoded.c_str()[offset + 2U]; const uint8_t d = encoded.c_str()[offset + 3U]; const int va = base64Value(a); const int vb = base64Value(b); const bool finalQuartet = offset + 4U == encodedBytes; const bool cPadding = c == '='; const bool dPadding = d == '='; const int vc = cPadding ? 0 : base64Value(c); const int vd = dPadding ? 0 : base64Value(d); if (va < 0 || vb < 0 || (cPadding && !finalQuartet) || (dPadding && !finalQuartet) || (!cPadding && vc < 0) || (!dPadding && vd < 0) || (cPadding && !dPadding) || (cPadding && ((vb & 0x0FU) != 0)) || (dPadding && !cPadding && ((vc & 0x03) != 0))) { valid = false; break; } const uint32_t block = (uint32_t(va) << 18U) | (uint32_t(vb) << 12U) | (uint32_t(vc) << 6U) | uint32_t(vd); if (output < decodedBytes) decoded[output++] = char((block >> 16U) & 0xFFU); if (!cPadding && output < decodedBytes) decoded[output++] = char((block >> 8U) & 0xFFU); if (!dPadding && output < decodedBytes) decoded[output++] = char(block & 0xFFU); } // Validate every alphabet byte, padding position and unused low bits before committing bytes.
    if (!valid || output != decodedBytes) { mbedtls_platform_zeroize(decoded, decodedBytes); heap_caps_free(decoded); return false; } // Erase any rejected candidate and never report a partial value.
    char *owned = static_cast<char *>(heap_caps_malloc(decodedBytes + 1U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); if (!owned) { mbedtls_platform_zeroize(decoded, decodedBytes); heap_caps_free(decoded); return false; } memcpy(owned, decoded, decodedBytes); owned[decodedBytes] = 0; mbedtls_platform_zeroize(decoded, decodedBytes); heap_caps_free(decoded); IPhonePairingSettingsRecord::clearBlob(replacement.escrowBag, replacement.escrowBagBytes); replacement.escrowBag = owned; replacement.escrowBagBytes = decodedBytes; return true; // Publish the exact binary escrow only after complete validation.
  }
 public:
  static bool write(JsonObject out, const IPhonePairingSettingsRecord &record) { // Export all five private PEM values only inside the private settings document.
    if (out.isNull() || !record.present || !record.hostId[0] || !record.systemBuid[0] || !record.deviceUdid[0]) return false; // Require a complete record and an actual device binding before serialization.
    if (!out["HostID"].set(record.hostId) || !out["SystemBUID"].set(record.systemBuid) || !out["DeviceUDID"].set(record.deviceUdid)) return false; // Preserve caller-selected identities and the USB-captured phone identity without inventing defaults.
    const char *names[] = { "DeviceCertificate", "HostCertificate", "RootCertificate", "HostPrivateKey", "RootPrivateKey" }; // Keep field names stable for migration and later lockdown use.
    const char *values[] = { record.deviceCertificate, record.hostCertificate, record.rootCertificate, record.hostPrivateKey, record.rootPrivateKey }; // Enumerate only the owned record buffers.
    const size_t sizes[] = { record.deviceCertificateBytes, record.hostCertificateBytes, record.rootCertificateBytes, record.hostPrivateKeyBytes, record.rootPrivateKeyBytes }; // Preserve exact byte lengths independently of string parsing.
    for (size_t index = 0; index < 5; ++index) { if (!values[index] || !sizes[index] || sizes[index] > IPhonePairingSettingsRecord::BLOB_MAX || !out[names[index]].set(ArduinoJson::JsonString(values[index], sizes[index], false))) return false; } // Reject missing, oversized or allocation-failed private values.
    if (!writeEscrowBag(out, record)) return false; // Preserve optional binary escrow through a safe printable encoding.
    return out.size() == (record.escrowBagBytes ? 9 : 8); // Detect missing fields while allowing escrow to be absent.
  }
  static bool read(JsonObjectConst in, IPhonePairingSettingsRecord &record) { // Decode and validate one optional pairing section without changing the old record on failure.
    if (in.isNull() || (in.size() != 8 && in.size() != 9) || !in["HostID"].is<const char *>() || !in["SystemBUID"].is<const char *>() || !in["DeviceUDID"].is<const char *>()) return false; // Require a bound device identity and five PEM fields, with optional escrow.
    IPhonePairingSettingsRecord replacement; // Stage every decoded value before replacing the candidate.
    const char *host = in["HostID"].as<const char *>(); const char *system = in["SystemBUID"].as<const char *>(); const char *udid = in["DeviceUDID"].as<const char *>(); // Read only validated string nodes.
    if (!host || !system || !udid || strlen(host) == 0 || strlen(host) >= sizeof(replacement.hostId) || strlen(system) == 0 || strlen(system) >= sizeof(replacement.systemBuid) || strlen(udid) == 0 || strlen(udid) >= sizeof(replacement.deviceUdid)) return false; // Bound all identities before copying and reject unbound records.
    strlcpy(replacement.hostId, host, sizeof(replacement.hostId)); strlcpy(replacement.systemBuid, system, sizeof(replacement.systemBuid)); strlcpy(replacement.deviceUdid, udid, sizeof(replacement.deviceUdid)); // Copy identities into the isolated candidate.
    const char *names[] = { "DeviceCertificate", "HostCertificate", "RootCertificate", "HostPrivateKey", "RootPrivateKey" }; // Enumerate the required PEM keys.
    char **destinations[] = { &replacement.deviceCertificate, &replacement.hostCertificate, &replacement.rootCertificate, &replacement.hostPrivateKey, &replacement.rootPrivateKey }; // Point at staged ownership slots.
    size_t *sizes[] = { &replacement.deviceCertificateBytes, &replacement.hostCertificateBytes, &replacement.rootCertificateBytes, &replacement.hostPrivateKeyBytes, &replacement.rootPrivateKeyBytes }; // Point at staged lengths.
    for (size_t index = 0; index < 5; ++index) { JsonString value = in[names[index]].as<JsonString>(); if (!value.c_str() || !IPhonePairingSettingsRecord::copyBlob(*destinations[index], *sizes[index], value.c_str(), value.size())) return false; } // Validate every private value and retain no malformed partial record.
    if (!readEscrowBag(in, replacement)) return false; // Decode optional escrow without treating binary bytes as text.
    replacement.present = true; record.swapExtended(replacement); return true; // Publish only after every field has passed validation.
  }
};

class SettingsDocumentCodec { // Encode and validate the one complete private settings document.
 public:
  static bool validLegacyProfile(JsonArrayConst lines) { // Check old format-1 files in place without reconstructing any connector credential.
    if (lines.isNull()) return false; // A missing or mistyped section still indicates an invalid file.
    const size_t count = lines.size(); // Include exactly one separator between adjacent lines.
    if (count > 16385U) return false; // Bound the separators even when every saved line is empty.
    size_t remaining = 16384U - (count ? count - 1U : 0U); // Retain the original 16 KiB decoded limit.
    for (JsonVariantConst item : lines) { // Preserve legacy shape validation before accepting the generation.
      if (!item.is<const char *>()) return false; // Reject null, numbers and nested values.
      const JsonString line = item.as<JsonString>(); // Count all bytes, including those after a possible encoded NUL.
      if (!line.c_str() || line.size() > remaining || memchr(line.c_str(), 0, line.size()) || memchr(line.c_str(), '\n', line.size())) return false; // Protect the newline-delimited representation.
      remaining -= line.size(); // Consume each line only after confirming its length.
    }
    return true; // Older files may have entries, while new files always have an empty array.
  }
  static bool write(JsonObject out, const SettingsSnapshot &snapshot) { // Export the complete isolated installation.
    if (out.isNull()) return false; // Refuse a missing settings object.
    if (!SettingsControllerCodec::write(out["Controller"].to<JsonObject>(), snapshot.controller)) return false; // Preserve controller policies and independent wiring.
    if (!SettingsRegistryCodec::write(out["Devices"].to<JsonArray>(), snapshot.devices)) return false; // Preserve each configured device as one record.
    if (!SettingsNetworkCodec::writeEthernet(out["Wired network"].to<JsonObject>(), snapshot.ethernet)) return false; // Preserve the wired network profile.
    if (!SettingsNetworkCodec::writeHotspot(out["Wi-Fi hotspot"].to<JsonObject>(), snapshot.wifi.ap)) return false; // Preserve the local wireless profile.
    if (!SettingsNetworkCodec::writeStation(out["Wi-Fi station"].to<JsonObject>(), snapshot.wifi)) return false; // Preserve the upstream wireless profile.
    if (out["VPN profile"].to<JsonArray>().isNull()) return false; // Keep an empty format-1 section so previous firmware can read the other settings.
    out["USB host recovery"] = snapshot.usbHostStartPending; // Serialize the startup marker in the existing settings document rather than a separate NVS key.
    if (snapshot.pairing.present && !SettingsIPhonePairingCodec::write(out["iPhone pairing"].to<JsonObject>(), snapshot.pairing)) return false; // Serialize the optional complete pairing record only when explicitly present.
    return out.size() == (snapshot.pairing.present ? 8 : 7); // Detect a missing group after allocation failure while preserving old six-section files on read.
  }
  static bool read(JsonVariantConst input, SettingsSnapshot &snapshot, String *reason = nullptr) { // Build and validate a complete isolated settings candidate.
    auto reject = [&](const char *message) { if (reason) *reason = message; return false; }; // Return a useful group-level error without exposing a setting value.
    JsonObjectConst in = input.as<JsonObjectConst>(); // Require one top-level settings object.
    if (in.isNull() || in.size() != 6U + (in.containsKey("USB host recovery") ? 1U : 0U) + (in.containsKey("iPhone pairing") ? 1U : 0U) || !in.containsKey("Controller") || !in.containsKey("Devices") || !in.containsKey("Wired network") || !in.containsKey("Wi-Fi hotspot") || !in.containsKey("Wi-Fi station") || !in.containsKey("VPN profile")) return reject("The settings file has missing or unknown sections."); // Accept only the six required groups and the two known optional groups.
    if (!SettingsControllerCodec::read(in["Controller"].as<JsonObjectConst>(), snapshot.controller) || !SettingsControllerCodec::validPolicies(snapshot.controller)) return reject("Check the controller settings and protection limits."); // Validate all independent controller policies.
    if (!SettingsRegistryCodec::read(in["Devices"].as<JsonArrayConst>(), snapshot.devices, &snapshot.controller)) return reject("Check the equipment settings and unique device addresses."); // Validate the complete dynamic registry before using its identities.
    String monitorError; // Keep the named battery-monitor check separate from generic controller policy errors.
    if (!SettingsRegistryCodec::validBatteryMonitor(snapshot.controller, snapshot.devices, monitorError)) return reject(monitorError.length() ? monitorError.c_str() : "Check the selected battery monitor."); // Reject a named monitor that is absent, disabled or assigned to another purpose.
    if (!SettingsNetworkCodec::readEthernet(in["Wired network"].as<JsonObjectConst>(), snapshot.ethernet)) return reject("Check the wired network settings."); // Validate the complete Ethernet profile.
    if (!SettingsNetworkCodec::readHotspot(in["Wi-Fi hotspot"].as<JsonObjectConst>(), snapshot.wifi.ap)) return reject("Check the Wi-Fi hotspot settings."); // Validate the local wireless profile.
    if (!SettingsNetworkCodec::readStation(in["Wi-Fi station"].as<JsonObjectConst>(), snapshot.wifi) || !WifiProfileJournal::validProfile(snapshot.wifi)) return reject("Check the upstream Wi-Fi settings and selected mode."); // Validate the upstream identity and combined radio role.
    if (!validLegacyProfile(in["VPN profile"].as<JsonArrayConst>())) return reject("Check the legacy network section."); // Accept valid old files without importing credentials.
    if (in.containsKey("USB host recovery") && !in["USB host recovery"].is<bool>()) return reject("Check the USB host recovery marker format."); // Require the marker to remain an explicit boolean when present.
    snapshot.usbHostMarkerPresent = in.containsKey("USB host recovery"); snapshot.usbHostStartPending = snapshot.usbHostMarkerPresent && in["USB host recovery"].as<bool>(); // Distinguish an old file from an explicit saved marker while preserving its value.
    if (in.containsKey("iPhone pairing") && !SettingsIPhonePairingCodec::read(in["iPhone pairing"].as<JsonObjectConst>(), snapshot.pairing)) return reject("Check the iPhone pairing record format."); // Validate the optional record without inventing one for older files.
    if (!in.containsKey("iPhone pairing")) snapshot.pairing.clear(); // Explicitly preserve absent-record compatibility when decoding an older six-section file.
    String error; // Keep validation errors separate from live controls and credentials.
    if (!SettingsRegistryCodec::projectLocalWiring(snapshot.controller, snapshot.devices, error) || !SettingsRegistryCodec::projectConnections(snapshot.controller, snapshot.devices, error)) { if (reason) *reason = error.length() ? error : "Check the equipment wiring and connections."; return false; } // Explain wiring conflicts without exposing private credentials.
    strlcpy(snapshot.controller.wifiSsid, snapshot.wifi.name, sizeof(snapshot.controller.wifiSsid)); strlcpy(snapshot.controller.wifiPassword, snapshot.wifi.password, sizeof(snapshot.controller.wifiPassword)); // Rebuild the existing station mirrors from the single saved profile.
    return true; // The transaction caller must still enforce current physical-output and network-trial safety gates.
  }
  static bool validate(JsonVariantConst input) { // Offer the journal a complete semantic validator.
    SettingsSnapshot *snapshot = SettingsSnapshot::create(); // Allocate candidate data outside internal network RAM.
    if (!snapshot) return false; // Refuse a save if its full candidate cannot be checked.
    const bool valid = read(input, *snapshot); // Check every group without changing live state.
    SettingsSnapshot::destroy(snapshot); // Erase all temporary credentials and candidate records.
    return valid; // Accept only a complete validated installation.
  }
};
