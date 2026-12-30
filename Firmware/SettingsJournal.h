#pragma once
// Capture a migration candidate, commit checked generations and recover interrupted saves.
class SettingsMigrationSource { // Capture legacy private material without mutating the installed settings.
 public:
  static bool captureLive(SettingsSnapshot &snapshot, uint32_t lockWaitMs = 25, bool *lockUnavailable = nullptr, String *failure = nullptr) { // Copy current configured state while excluding in-flight network changes.
    if (lockUnavailable) *lockUnavailable = false; // Distinguish a failed lock acquisition from invalid captured settings.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(lockWaitMs)) != pdTRUE) { if (lockUnavailable) *lockUnavailable = true; return false; } // Bound and identify a failed control-state wait.
    const bool valid = captureLiveLocked(snapshot, failure); // Capture the same complete state and any non-secret failure reason.
    xSemaphoreGiveRecursive(stateMutex); // Release control state before reading files or serializing settings.
    return valid; // The caller must separately verify the confirmed Wi-Fi journal before committing.
  }
  static bool captureLiveLocked(SettingsSnapshot &snapshot, String *failure = nullptr) { // Capture one installation while the caller owns the control boundary.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle()) return false; // Never inspect a live registry without its owning mutex.
    const char *reason = !configurationLoadCompleted ? "Settings are still loading." : !registryPersistenceSafe ? "Device settings need recovery." : !sdCardOnline ? "The settings card is unavailable." : cardMaintenanceBlocksWrites() ? "Card maintenance is active." : wifiConfigurationChangePending() ? "A Wi-Fi change is in progress." : ethernetConfigurationChangePending() ? "An Ethernet change is in progress." : hotspotConfigurationChangePending() ? "A Wi-Fi mode change is in progress." : nullptr; // SD control preferences can be saved while a separate inactive firmware slot receives data.
    bool valid = reason == nullptr; if (failure && reason) *failure = reason; // Keep the existing readiness gate while exposing its specific reason.
    size_t count = 0; if (valid) for (const ModularDeviceRecord &record : modularDevices) if (record.used) ++count; // Count the actual configured devices without fixed slots.
    if (valid && !snapshot.devices.allocate(count)) { valid = false; if (failure) *failure = "Not enough memory to capture devices."; } // Keep the live registry untouched when PSRAM is unavailable.
    if (valid) { // Copy only while the existing state boundary is held.
      snapshot.controller = controllerConfig; snapshot.ethernet = savedEthernetProfile; snapshot.wifi.ap = savedHotspot; snapshot.usbHostStartPending = settingsUsbHostStartPending.load(std::memory_order_acquire); // Capture controller, wired, hotspot and persistent USB-host recovery state together.
      if (!snapshot.pairing.copyFrom(iphonePairingSettings)) { valid = false; if (failure) *failure = "Pairing settings could not be captured."; } // Capture the applied pairing identity into the same guarded snapshot.
      strlcpy(snapshot.wifi.name, controllerConfig.wifiSsid, sizeof(snapshot.wifi.name)); strlcpy(snapshot.wifi.password, controllerConfig.wifiPassword, sizeof(snapshot.wifi.password)); // Copy the current station identity directly into the private snapshot.
      size_t index = 0; // Preserve the exact configured device order.
      for (const ModularDeviceRecord &record : modularDevices) if (record.used) { // Copy every configured device without fixed slots.
        ModularDeviceRecord &copy = snapshot.devices.data()[index++]; copy = record; // Keep this record isolated in PSRAM.
        if (copy.family == ModularDeviceFamily::LOCAL_IO) { // Freeze effective polarity while the state boundary is still held.
          uint8_t inputChannel = 0, outputChannel = 0; if (!effectiveLocalDeviceChannels(record, inputChannel, outputChannel)) { valid = false; if (failure) *failure = "Device channel settings could not be captured."; break; } // Capture active canonical channels without guessing or accepting an invalid record.
          const int used = snprintf(copy.serial, sizeof(copy.serial), "%u,%u,%u,%u", unsigned(inputChannel), unsigned(outputChannel), unsigned(localDeviceInputActiveLow(record)), unsigned(localDeviceOutputActiveHigh(record))); // Preserve the actual effective polarity even when an older record contains stale fields.
          if (used <= 0 || static_cast<size_t>(used) >= sizeof(copy.serial)) { valid = false; if (failure) *failure = "Device wiring settings could not be captured."; break; } // Do not continue with a truncated wiring record.
        }
      }
    }
    return valid; // Leave the caller's mutex owned and require separate network-profile verification.
  }
  static bool verifyWifiSnapshot(const SettingsSnapshot &snapshot) { // Confirm that the captured network matches the newest stable card profile.
    WifiProfileJournal::Profile confirmed{}; bool present = false; // Keep the confirmed credentials in a temporary private record.
    const bool unified = settingsHasUnifiedGeneration(); const bool read = unified ? copyUnifiedWifiProfile(confirmed) : WifiProfileJournal::readStableForMigration(confirmed, present); if (unified) present = true; // Compare against unified settings after migration, otherwise inspect the legacy card banks.
    bool matches = read && WifiProfileJournal::validProfile(snapshot.wifi); // Refuse invalid captured credentials or unavailable storage.
    if (matches && present) matches = confirmed.ap.enabled == snapshot.wifi.ap.enabled && confirmed.ap.channel == snapshot.wifi.ap.channel && !strcmp(confirmed.ap.ssid, snapshot.wifi.ap.ssid) && !strcmp(confirmed.ap.password, snapshot.wifi.ap.password) && !strcmp(confirmed.name, snapshot.wifi.name) && !strcmp(confirmed.password, snapshot.wifi.password); // Require the exact confirmed radio role and credentials.
    mbedtls_platform_zeroize(&confirmed, sizeof(confirmed)); // Erase the temporary copy of private Wi-Fi data.
    return matches; // The caller must retry after an in-flight change rather than copying stale values.
  }
  static bool fingerprint(const SettingsSnapshot &snapshot, uint8_t digest[32]) { // Compare saved settings without exposing credentials in logs.
    SettingsPsramAllocator allocator; JsonDocument document(&allocator); // Keep all temporary settings and strings in PSRAM.
    if (!SettingsDocumentCodec::write(document.to<JsonObject>(), snapshot) || document.overflowed()) return false; // Fingerprint the same fields the journal writes, including pairing and USB recovery.
    SettingsDigestWriter writer; // Calculate SHA-256 without allocating a second large serialized buffer.
    if (!serializeJson(document, writer)) return false; // Require every mutable setting to contribute to the digest.
    return writer.finish(digest); // Return only a completed fingerprint.
  }
  static bool sameRuntimeProjection(const SettingsSnapshot &captured, const SettingsSnapshot &decoded, const char **problem) { // Check derived runtime values that the file stores through device records.
    const ControllerConfiguration &a = captured.controller, &b = decoded.controller; // Compare isolated snapshots without reading mutable live state.
    if (problem) *problem = "device wiring"; // Identify a mismatch category without exposing settings or credentials.
    if (a.inverterOutputChannel != b.inverterOutputChannel || a.acChargerOutputChannel != b.acChargerOutputChannel || a.renogyOutputChannel != b.renogyOutputChannel || a.generatorOutputChannel != b.generatorOutputChannel || a.aAcPresentInputChannel != b.aAcPresentInputChannel || a.vehiclePowerAvailableInputChannel != b.vehiclePowerAvailableInputChannel || a.generatorRunningInputChannel != b.generatorRunningInputChannel) return false; // Preserve each device-owned active channel.
    if (a.aAcPresentInputActiveLow != b.aAcPresentInputActiveLow || a.vehiclePowerAvailableInputActiveLow != b.vehiclePowerAvailableInputActiveLow || a.generatorRunningInputActiveLow != b.generatorRunningInputActiveLow || a.acChargerOutputActiveHigh != b.acChargerOutputActiveHigh || a.generatorCommandActiveHigh != b.generatorCommandActiveHigh || a.generatorInstalled != b.generatorInstalled) return false; // Preserve electrical meaning and generator ownership.
    if (problem) *problem = "equipment connections"; // Separate connection mismatches from wiring and radio mismatches.
    if (a.TriStar60Enabled != b.TriStar60Enabled || a.ProStar40Enabled != b.ProStar40Enabled || a.inverterShuntEnabled != b.inverterShuntEnabled || strcmp(a.jbdMac, b.jbdMac) || strcmp(a.TriStar60Ip, b.TriStar60Ip) || strcmp(a.ProStar40UsbIdentity, b.ProStar40UsbIdentity) || strcmp(a.smartShuntMac, b.smartShuntMac) || strcmp(a.smartShuntKeyHex, b.smartShuntKeyHex) || strcmp(a.inverterShuntMac, b.inverterShuntMac) || strcmp(a.inverterShuntKeyHex, b.inverterShuntKeyHex) || strcmp(a.SmartSolar30PairingPin, b.SmartSolar30PairingPin)) return false; // Preserve the exact battery and commissioned connection mirrors.
    for (size_t index = 0; index < SMARTSOLAR30_COUNT; ++index) if (strcmp(a.SmartSolar30Mac[index], b.SmartSolar30Mac[index]) || strcmp(a.SmartSolar30KeyHex[index], b.SmartSolar30KeyHex[index]) || strcmp(a.SmartSolar30VeSerial[index], b.SmartSolar30VeSerial[index])) return false; // Preserve each existing solar connection mirror without assuming a fixed instance count.
    if (problem) *problem = "Wi-Fi"; // Report only the affected category if station mirrors differ.
    const bool matches = !strcmp(a.wifiSsid, b.wifiSsid) && !strcmp(a.wifiPassword, b.wifiPassword); if (matches && problem) *problem = nullptr; return matches; // Confirm station mirrors without revealing their values.
  }
  static bool stillMatchesLive(const SettingsSnapshot &snapshot, bool confirmedWifiChange = false, bool ignorePairing = false, uint32_t lockWaitMs = 25, const ChargerSelection *selection = nullptr) { // Detect changes since an earlier live-state capture while allowing one owned pairing replacement.
    SettingsSnapshot *current = SettingsSnapshot::create(); // Allocate a second candidate in PSRAM.
    if (!current) return false; // Retry later when the complete comparison cannot be allocated.
    uint8_t before[32]{}, after[32]{}; // Keep only bounded fingerprints on the stack.
    const bool ready = captureLive(*current, lockWaitMs) && (!selection || selection->stage(current->devices)) && (confirmedWifiChange || verifyWifiSnapshot(*current)) && (!ignorePairing || current->pairing.copyFrom(snapshot.pairing)) && fingerprint(snapshot, before) && fingerprint(*current, after) && sameRuntimeProjection(snapshot, *current, nullptr); // Compare every live setting with the transaction's bounded lock wait.
    unsigned difference = 0; if (ready) for (size_t index = 0; index < sizeof(before); ++index) difference |= before[index] ^ after[index]; // Compare every digest byte without an early exit.
    mbedtls_platform_zeroize(before, sizeof(before)); mbedtls_platform_zeroize(after, sizeof(after)); SettingsSnapshot::destroy(current); // Clear fingerprints and the temporary credentials.
    return ready && difference == 0; // Reject changed or unavailable live settings rather than overwriting them.
  }
};
class SettingsJournal { // Keep one authoritative card settings file and a checked SD recovery generation.
 public:
  enum class RecoveryState : uint8_t { NONE, CARD_MISSING, CARD_INVALID, INCONSISTENT }; // Distinguish normal operation from recovery-only data.
  enum class LivePhase : uint8_t { NONE, STAGED, APPLYING, APPLIED, CANCELING, STARTUP_PUBLISHING }; // Serialize cancellation, startup publication and a guarded live exchange.
  class PhaseGuard { // Hold one exclusive staged-operation claim while storage work runs.
   public:
    PhaseGuard(std::atomic<uint8_t> &phase, LivePhase target) : phase_(phase) { uint8_t expected = static_cast<uint8_t>(LivePhase::STAGED); owned_ = phase_.compare_exchange_strong(expected, static_cast<uint8_t>(target), std::memory_order_acq_rel); } // Claim only a still-untouched stage.
    ~PhaseGuard() { if (owned_) phase_.store(static_cast<uint8_t>(LivePhase::STAGED), std::memory_order_release); } // Preserve a failed attempt for safe retry or recovery.
    bool acquired() const { return owned_; } // Report whether another operation already owns this stage.
    void complete() { if (owned_) { phase_.store(static_cast<uint8_t>(LivePhase::NONE), std::memory_order_release); owned_ = false; } } // Retire the phase only after the operation finishes.
   private:
    std::atomic<uint8_t> &phase_; bool owned_ = false; // Retain exactly one atomic phase claim.
  };
  explicit SettingsJournal(SettingsPsramAllocator &allocator) : allocator_(allocator), active_(&allocator), prepared_(&allocator) {} // Place active and staged documents in PSRAM.
  RecoveryState recoveryState() const { return static_cast<RecoveryState>(recoveryState_.load(std::memory_order_acquire)); } // Report the actual recovery state without exposing private settings.
  bool recoveryOnly() const { const RecoveryState state = recoveryState(); return state == RecoveryState::CARD_MISSING || state == RecoveryState::CARD_INVALID || state == RecoveryState::INCONSISTENT; } // Prevent a backup-only boot from being mistaken for a verified current card.
  uint32_t reportedGeneration() const { return reportedGeneration_.load(std::memory_order_acquire); } // Report the last loaded generation without waiting on storage.
  bool preparationActive() const { return preparationActive_.load(std::memory_order_acquire); } // Report a staged change without exposing its contents.
  bool liveExchangeApplied(uint32_t generation) const { return generation && preparationActive() && preparedGeneration_.load(std::memory_order_acquire) == generation && livePhase_.load(std::memory_order_acquire) == static_cast<uint8_t>(LivePhase::APPLIED); } // Identify the exact staged generation already exchanged into live state.
  bool beginLiveExchange(uint32_t generation) { // Reserve a staged generation while holding the existing control mutex.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !generation || !preparationActive() || preparedGeneration_.load(std::memory_order_acquire) != generation) return false; // Require the control owner and the exact verified stage.
    uint8_t expected = static_cast<uint8_t>(LivePhase::STAGED); if (!livePhase_.compare_exchange_strong(expected, static_cast<uint8_t>(LivePhase::APPLYING), std::memory_order_acq_rel)) return false; // Exclude cancellation and startup publication before touching live state.
    liveExchangeOwner_.store(xTaskGetCurrentTaskHandle(), std::memory_order_release); return true; // Bind completion to the task that owns the control boundary.
  }
  bool finishLiveExchange(uint32_t generation) { // Mark a completed live exchange before either storage publication phase.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || liveExchangeOwner_.load(std::memory_order_acquire) != xTaskGetCurrentTaskHandle() || preparedGeneration_.load(std::memory_order_acquire) != generation) return false; // Require the same locked owner and staged generation.
    uint8_t expected = static_cast<uint8_t>(LivePhase::APPLYING); if (!livePhase_.compare_exchange_strong(expected, static_cast<uint8_t>(LivePhase::APPLIED), std::memory_order_acq_rel)) return false; // Do not authorize publication from any other phase.
    liveExchangeOwner_.store(nullptr, std::memory_order_release); return true; // Retire the task claim while retaining applied-stage ownership.
  }
  bool abortUnchangedLiveExchange(uint32_t generation) { // Release a claim only when the caller has not changed live state.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || liveExchangeOwner_.load(std::memory_order_acquire) != xTaskGetCurrentTaskHandle() || preparedGeneration_.load(std::memory_order_acquire) != generation) return false; // Require the same task, lock and staged generation.
    uint8_t expected = static_cast<uint8_t>(LivePhase::APPLYING); if (!livePhase_.compare_exchange_strong(expected, static_cast<uint8_t>(LivePhase::STAGED), std::memory_order_acq_rel)) return false; // Never cancel an applied or separately owned transaction.
    liveExchangeOwner_.store(nullptr, std::memory_order_release); return true; // Permit ordinary cancellation only after an unchanged exchange attempt.
  }
  void reportUnconfirmedLiveExchange() { // Preserve a visible recovery fault if changed live state cannot be acknowledged.
    if (preparationActive()) recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); // Never present an unconfirmed exchange as a healthy committed generation.
  }
  uint32_t generation() const { HistoryStorageGuard guard; if (!guard.acquired() || cardMaintenanceBlocksWrites()) return 0; return active_["Generation"] | 0U; } // Read the verified generation without exposing credentials.
  // A snapshot save needs only the committed envelope, not a second copy of every private setting.
  bool copyBaseIdentity(uint32_t expectedGeneration, uint32_t &checksum) const {
    HistoryStorageGuard guard(stateMutex && xSemaphoreGetMutexHolder(stateMutex) == xTaskGetCurrentTaskHandle() ? 50U : 2000U);
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !expectedGeneration || recoveryOnly() || preparationActive()) return false;
    if (!active_["Generation"].is<uint32_t>() || active_["Generation"].as<uint32_t>() != expectedGeneration || !active_["Checksum"].is<uint32_t>()) return false;
    checksum = active_["Checksum"].as<uint32_t>(); return true;
  } // The subsequent journal prepare still verifies the full authoritative file.
  bool copyCandidate(JsonDocument &candidate) const { // Give an editor an isolated generation to validate.
    HistoryStorageGuard guard(stateMutex && xSemaphoreGetMutexHolder(stateMutex) == xTaskGetCurrentTaskHandle() ? 50U : 2000U); // Allow persistence to wait outside the control boundary, never extend a locked read.
    if (!guard.acquired() || cardMaintenanceBlocksWrites()) return false; // Do not access storage during card maintenance.
    candidate.set(active_); // Copy the complete generation into the caller's document.
    return !candidate.overflowed(); // Reject an incomplete allocation.
  }
  bool readWifiProfile(uint32_t expected, WifiProfileJournal::Profile &candidate) const { // Decode only the two small Wi-Fi groups on save and recheck.
    HistoryStorageGuard guard(stateMutex && xSemaphoreGetMutexHolder(stateMutex) == xTaskGetCurrentTaskHandle() ? 50U : 2000U); // Use the same bounded read policy as a full candidate.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !expected || reportedGeneration() != expected || settingsActiveGeneration() != expected) return false; // Reject a generation displaced during the wait.
    if (!active_["Generation"].is<uint32_t>() || active_["Generation"].as<uint32_t>() != expected) return false; // Require the verified document to agree with the published generation.
    JsonVariantConst settings = active_["Settings"]; // Keep every JSON reference under the journal guard.
    return SettingsNetworkCodec::readHotspot(settings["Wi-Fi hotspot"].as<JsonObjectConst>(), candidate.ap) && SettingsNetworkCodec::readStation(settings["Wi-Fi station"].as<JsonObjectConst>(), candidate) && WifiProfileJournal::validProfile(candidate); // Copy only checked, fixed-size fields into the caller's temporary.
  }
  bool load(bool (*validate)(JsonVariantConst)) { // Load only the authoritative SD settings file and retained transaction candidates.
    HistoryStorageGuard guard(2000); // Serialize startup reads with card operations.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || hasPrepared_ || pendingCard_ || !validate) return false; // Refuse unsafe or overlapping storage access.
    recoveryState_.store(static_cast<uint8_t>(RecoveryState::NONE), std::memory_order_release); // Clear the prior recovery indication before inspection.
    JsonDocument current(&allocator_); // Allocate the authoritative candidate in PSRAM.
    if (sdCardOnline && readDocument(SD_MMC, cardPath(), current, validate)) { // Prefer the complete authoritative settings file.
      const bool hasStage = SD_MMC.exists(cardCandidatePath()) || SD_MMC.exists(recoveryCandidatePath()); // Detect a power-interrupted transaction.
      if (hasStage) { // Inspect every retained candidate before cleanup.
        JsonDocument cardStage(&allocator_), recoveryStage(&allocator_); // Keep each temporary candidate independently validated.
        const bool cardMatches = readDocument(SD_MMC, cardCandidatePath(), cardStage, validate) && sameGeneration(current, cardStage); // Require a matching card candidate when present.
        const bool recoveryValid = readDocument(SD_MMC, recoveryCandidatePath(), recoveryStage, validate); const bool recoveryMatches = recoveryValid && sameGeneration(current, recoveryStage); // Identify a verified prior generation separately from the new card file.
        if ((SD_MMC.exists(cardCandidatePath()) && !cardMatches) || (SD_MMC.exists(recoveryCandidatePath()) && !recoveryMatches)) { if (recoveryValid) active_ = std::move(recoveryStage); else active_ = std::move(current); reportedGeneration_.store(active_["Generation"].as<uint32_t>(), std::memory_order_release); recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); return !active_.overflowed(); } // Keep controls held and use the verified prior network for explicit recovery when available.
        if (SD_MMC.exists(cardCandidatePath()) && !SD_MMC.remove(cardCandidatePath())) { recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); return false; } // Remove only a verified duplicate card candidate.
        if (SD_MMC.exists(recoveryCandidatePath()) && !SD_MMC.remove(recoveryCandidatePath())) { recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); return false; } // Remove only a verified duplicate recovery candidate.
      }
      active_ = std::move(current); prepared_.clear(); hasPrepared_ = false; preparationActive_.store(false, std::memory_order_release); reportedGeneration_.store(active_["Generation"].as<uint32_t>(), std::memory_order_release); return !active_.overflowed(); // Publish the checked authoritative generation.
    }
    JsonDocument staged(&allocator_); // Inspect retained candidates only when the authoritative file is absent.
    const bool stagedValid = readDocument(SD_MMC, recoveryCandidatePath(), staged, validate) || readDocument(SD_MMC, cardCandidatePath(), staged, validate); // Preserve a complete candidate for explicit recovery without treating it as committed.
    if (stagedValid) { active_ = std::move(staged); prepared_.clear(); hasPrepared_ = false; preparationActive_.store(false, std::memory_order_release); reportedGeneration_.store(active_["Generation"].as<uint32_t>(), std::memory_order_release); recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); return !active_.overflowed(); } // Expose candidate-only recovery and never claim normal startup.
    return false; // Leave the established-missing and first-migration cases to the explicit startup gate.
  }
  bool restoreRecoveryToCard(bool (*validate)(JsonVariantConst)) { // Restore the verified old generation after explicit recovery authorization.
    HistoryStorageGuard guard(2000); // Serialize restoration with card operations.
    if (!guard.acquired() || !settingsStartupRecoveryHold || !sdCardOnline || cardMaintenanceBlocksWrites() || !recoveryOnly() || !validate) return false; // Require explicit recovery hold and candidate-only state.
    JsonDocument candidate(&allocator_); // Allocate the retained recovery generation in PSRAM.
    const char *source = recoveryCandidatePath(); bool valid = readDocument(SD_MMC, source, candidate, validate); // Prefer the verified previous generation for an interrupted replacement.
    if (!valid && !SD_MMC.exists(cardPath())) { source = cardCandidatePath(); valid = readDocument(SD_MMC, source, candidate, validate); } // Allow explicit recovery of a first migration when no committed file exists.
    if (!valid || !candidate["Generation"].is<uint32_t>() || !candidate["Generation"].as<uint32_t>()) return false; // Require a complete checked candidate before changing any file.
    const char *displaced = "/private/Solstice Settings before recovery.json"; // Preserve any current authoritative bytes before rollback.
    bool moved = false; // Track ownership of the displaced current file.
    if (SD_MMC.exists(cardPath())) { if (SD_MMC.exists(displaced) || !SD_MMC.rename(cardPath(), displaced)) return false; moved = true; } // Never overwrite current bytes during explicit recovery.
    bool created = false; // Track ownership of the restored authoritative file.
    if (!copyFile(SD_MMC, source, SD_MMC, cardPath(), created)) { if (created) SD_MMC.remove(cardPath()); if (moved && !SD_MMC.exists(cardPath())) SD_MMC.rename(displaced, cardPath()); return false; } // Remove an owned partial copy before restoring the displaced file on failure.
    JsonDocument restored(&allocator_); // Reopen the restored file for exact verification.
    if (!readDocument(SD_MMC, cardPath(), restored, validate) || !sameGeneration(candidate, restored)) { SD_MMC.remove(cardPath()); if (moved && !SD_MMC.exists(cardPath())) SD_MMC.rename(displaced, cardPath()); return false; } // Never report rollback without complete readback.
    if (SD_MMC.exists(cardCandidatePath()) && !SD_MMC.remove(cardCandidatePath())) return false; // Do not report completed recovery if the new-generation stage remains.
    if (SD_MMC.exists(recoveryCandidatePath()) && !SD_MMC.remove(recoveryCandidatePath())) return false; // Do not report completed recovery if the old-generation stage remains.
    recoveryState_.store(static_cast<uint8_t>(RecoveryState::NONE), std::memory_order_release); return true; // Retain displaced bytes for review and require restart for activation.
  }
  bool prepare(JsonDocument &next, bool (*validate)(JsonVariantConst)) { // Stage a complete candidate on both filesystems without changing the committed generation.
    HistoryStorageGuard guard(2000); // Serialize staging with history and card maintenance.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !sdCardOnline || recoveryOnly() || hasPrepared_ || &next == &active_ || &next == &prepared_ || !validate) return false; // Refuse quarantined recovery, recovery-only, overlapping or incomplete transactions.
    const uint32_t generation = active_["Generation"] | 0U; // Read the generation on which the candidate must be based.
    if (generation == UINT32_MAX) return false; // Never wrap a generation into an ambiguous value.
    if (generation && (!next["Generation"].is<uint32_t>() || next["Generation"].as<uint32_t>() != generation || !next["Checksum"].is<uint32_t>() || next["Checksum"].as<uint32_t>() != active_["Checksum"].as<uint32_t>())) return false; // Reject stale edits instead of overwriting another save.
    next["Format"] = 1; next["Generation"] = generation + 1U; // Assign the next explicit document format and generation.
    JsonVariantConst settings = next["Settings"]; // Validate only the candidate settings payload.
    if (!settings.is<JsonObjectConst>() || next.overflowed() || !validate(settings)) return false; // Reject invalid or incomplete settings before any write.
    JsonArray retired = next["Settings"]["VPN profile"].as<JsonArray>(); // A policy edit or old private file can still contain the retired section.
    if (retired.isNull()) return false; // Never replace a malformed or missing group with an invented value.
    retired.clear(); // Remove old credentials only from the validated new generation, leaving the original and its recovery copy intact.
    SettingsIntegrityWriter hash; hashGeneration(hash, generation + 1U); // Bind the corruption check to this generation.
    if (!serializeJson(settings, hash)) return false; // Include the complete canonical payload in the check.
    next["Checksum"] = hash.value(); // Store the resulting integrity value with the document.
    if (next.overflowed()) return false; // Do not publish a document whose metadata could not be allocated.
    if (!SD_MMC.exists("/private") && !SD_MMC.mkdir("/private")) return false; // Create the private card directory before the first migration.
    const bool hadCurrent = SD_MMC.exists(cardPath()); // Distinguish migration from replacement.
    if (hadCurrent != (generation != 0)) return false; // Never overwrite an existing recovery as a first migration.
    if (hadCurrent) { // Check the authoritative generation before replacing an installed generation.
      JsonDocument disk(&allocator_); // Read the authoritative card file into PSRAM.
      if (!readDocument(SD_MMC, cardPath(), disk, validate) || !sameGeneration(active_, disk)) return false; // Preserve the prior generation on disagreement.
    }
    if (SD_MMC.exists(cardCandidatePath()) || SD_MMC.exists(recoveryCandidatePath())) { recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); return false; } // Preserve and report earlier interrupted staging instead of replacing its evidence.
    struct StagingCleanup { std::atomic<uint8_t> *recovery; uint8_t interrupted; bool keep = false, cardOwned = false, recoveryOwned = false; ~StagingCleanup() { if (!keep) { const bool cardClean = !cardOwned || SD_MMC.remove("/private/Solstice Settings.tmp"); const bool recoveryClean = !recoveryOwned || (SD_MMC.remove("/private/Solstice Settings.recovery.tmp")); if (!cardClean || !recoveryClean) recovery->store(interrupted, std::memory_order_release); } } } cleanup{&recoveryState_, static_cast<uint8_t>(RecoveryState::INCONSISTENT)}; // Preserve owned internal evidence after quarantine and report incomplete cleanup.
    const size_t expected = measureJsonPretty(next); // Bound the complete human-readable file before writing.
    if (!expected || expected > maximumBytes()) return false; // Refuse empty or oversized documents.
    const String path = String("/sdcard") + cardCandidatePath(); // Use only the fixed private staging path.
    SettingsDurableWriter file(path.c_str()); // Open the SD candidate with checked synchronization.
    if (!file.opened()) return false; cleanup.cardOwned = true; // Own the temporary file only after its exclusive creation succeeded.
    const bool wrote = serializeJsonPretty(next, file) == expected; // Write the entire candidate without a large internal buffer.
    const bool synced = file.finish(); // Check synchronization and close even after a short write.
    if (!wrote || !synced) return false; // Never accept an incomplete card candidate.
    JsonDocument cardCandidate(&allocator_); // Read back the candidate before replacing the committed file.
    if (!readDocument(SD_MMC, cardCandidatePath(), cardCandidate, validate) || !sameGeneration(next, cardCandidate)) return false; // Require exact checked metadata and payload integrity.
    if (generation && !copyFile(SD_MMC, cardPath(), SD_MMC, recoveryCandidatePath(), cleanup.recoveryOwned)) return false; // Preserve the verified old generation before replacing an established authoritative file.
    if (generation) { JsonDocument oldCandidate(&allocator_); if (!readDocument(SD_MMC, recoveryCandidatePath(), oldCandidate, validate) || !sameGeneration(active_, oldCandidate)) return false; } // Require the temporary recovery to contain the exact old generation.
    preparedOldChecksum_ = generation ? active_["Checksum"].as<uint32_t>() : 0U; prepared_ = std::move(next); preparedBase_ = generation; hasPrepared_ = true; preparedGeneration_.store(generation + 1U, std::memory_order_release); livePhase_.store(static_cast<uint8_t>(LivePhase::STAGED), std::memory_order_release); preparationActive_.store(true, std::memory_order_release); cleanup.keep = true; // Publish the verified new stage while retaining old-generation recovery.
    return !prepared_.overflowed(); // Report preparation only for a complete staged document.
  }
  bool discardPrepared(bool (*validate)(JsonVariantConst)) { // Cancel a staged edit only while the old committed generation is intact.
    HistoryStorageGuard guard(2000); // Serialize cleanup with card operations and maintenance.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !sdCardOnline || !hasPrepared_ || pendingCard_ || !validate) return false; // Preserve staging once card publication starts or cleanup safety cannot be checked.
    PhaseGuard claim(livePhase_, LivePhase::CANCELING); if (!claim.acquired()) return false; // Never cancel a stage owned by a live exchange or startup publication.
    if (preparedBase_) { JsonDocument disk(&allocator_); if (!readDocument(SD_MMC, cardPath(), disk, validate) || !sameGeneration(active_, disk)) return false; } // Keep staged recovery when the old committed copies are no longer both intact.
    else if (SD_MMC.exists(cardPath()) || SD_MMC.exists(recoveryCandidatePath())) return false; // Never discard a partially published first migration.
    const bool cardRemoved = !SD_MMC.exists(cardCandidatePath()) || SD_MMC.remove(cardCandidatePath()); // Remove only the reserved card staging file.
    const bool recoveryRemoved = !SD_MMC.exists(recoveryCandidatePath()) || SD_MMC.remove(recoveryCandidatePath()); // Remove only the reserved SD recovery staging file.
    if (!cardRemoved || !recoveryRemoved) return false; // Keep the transaction visible if cleanup could not finish.
    prepared_.clear(); hasPrepared_ = false; preparationActive_.store(false, std::memory_order_release); preparedGeneration_.store(0, std::memory_order_release); claim.complete(); return true; // Wipe and retire the stage only after both temporary files are removed.
  }
  bool publish(bool (*validate)(JsonVariantConst)) { // Publish only a previously staged generation after the caller's live-state reservation.
    HistoryStorageGuard guard(2000); // Serialize publication with history and card maintenance.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !sdCardOnline || recoveryOnly() || !hasPrepared_ || pendingCard_ || !validate) return false; // Require usable recovery and exclude a live-save publication already in progress.
    PhaseGuard claim(livePhase_, LivePhase::STARTUP_PUBLISHING); if (!claim.acquired()) return false; // Exclude cancellation and live exchange while startup or migration publishes.
    if ((active_["Generation"] | 0U) != preparedBase_) return false; // Refuse publication if the committed generation changed.
    const bool hadCurrent = SD_MMC.exists(cardPath()); // Determine whether an existing card generation must be replaced.
    if (hadCurrent != (preparedBase_ != 0)) return false; // Preserve recovery when the previous card file disappeared.
    JsonDocument cardCandidate(&allocator_), internalCandidate(&allocator_); // Reopen both staged copies before publication.
    if (!readDocument(SD_MMC, cardCandidatePath(), cardCandidate, validate) || !sameGeneration(prepared_, cardCandidate)) return false; // Require the new staged settings to remain valid and unchanged.
    if (preparedBase_ && (!readDocument(SD_MMC, recoveryCandidatePath(), internalCandidate, validate) || !sameGeneration(active_, internalCandidate))) return false; // Require the old-generation recovery to remain valid before replacement.
    if (hadCurrent) { JsonDocument disk(&allocator_); if (!readDocument(SD_MMC, cardPath(), disk, validate) || !sameGeneration(active_, disk)) return false; } // Recheck the prior committed copies immediately before replacing them.
    if (hadCurrent && !SD_MMC.remove(cardPath())) { if (!SD_MMC.exists(cardPath())) return interruptedPublication(); return false; } // Report an interrupted save if removal failed after the old entry disappeared.
    if (!SD_MMC.rename(cardCandidatePath(), cardPath())) return hadCurrent || SD_MMC.exists(cardPath()) ? interruptedPublication() : false; // Report recovery if the old entry disappeared or a first-generation destination appeared.
    JsonDocument committed(&allocator_); // Reopen the published card file for verification.
    if (!readDocument(SD_MMC, cardPath(), committed, validate) || !sameGeneration(prepared_, committed)) return interruptedPublication(); // Report an interrupted save when card readback fails after replacement.
    active_ = std::move(committed); prepared_.clear(); hasPrepared_ = false; preparationActive_.store(false, std::memory_order_release); reportedGeneration_.store(active_["Generation"].as<uint32_t>(), std::memory_order_release); preparedGeneration_.store(0, std::memory_order_release); claim.complete(); // Publish the verified settings and retire the exclusive staging claim.
    recoveryState_.store(static_cast<uint8_t>(RecoveryState::NONE), std::memory_order_release); // A verified commit has left recovery mode.
    return !active_.overflowed(); // Report success only for a complete in-memory generation.
  }
  bool confirmPublished(uint32_t generation, bool (*validate)(JsonVariantConst)) { // Retire old-generation recovery only after the caller confirms the new generation is active.
    HistoryStorageGuard guard(2000); // Serialize final startup confirmation with card operations.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !sdCardOnline || !generation || reportedGeneration() != generation || !settingsActiveGeneration() || settingsActiveGeneration() != generation || !validate) return false; // Require explicit activation of the exact published generation.
    if (!preparedBase_) return true; // First migration has no old-generation recovery candidate to retire.
    JsonDocument recovery(&allocator_); // Reopen the old-generation recovery candidate before deletion.
    if (!readDocument(SD_MMC, recoveryCandidatePath(), recovery, validate) || recovery["Generation"].as<uint32_t>() != preparedBase_ || recovery["Checksum"].as<uint32_t>() != preparedOldChecksum_) return false; // Preserve recovery when the old bytes changed or became unreadable.
    if (!SD_MMC.remove(recoveryCandidatePath())) return false; // Retire only the verified temporary recovery after explicit activation.
    preparedBase_ = 0; preparedOldChecksum_ = 0; return true; // Complete the publication only after the old generation is safely retired.
  }
  bool publishLiveCard(bool (*validate)(JsonVariantConst)) { // Publish only the card phase after the coordinator's guarded live exchange.
    HistoryStorageGuard guard(2000); // Serialize the card phase with logging and maintenance.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !sdCardOnline || recoveryOnly() || !hasPrepared_ || pendingCard_ || !validate || (active_["Generation"] | 0U) != preparedBase_ || livePhase_.load(std::memory_order_acquire) != static_cast<uint8_t>(LivePhase::APPLIED) || preparedGeneration_.load(std::memory_order_acquire) != preparedBase_ + 1U) return false; // Require the exact staged generation and a completed guarded live exchange.
    const bool hadCurrent = SD_MMC.exists(cardPath()); if (hadCurrent != (preparedBase_ != 0)) return false; // Never replace an unexpected card file or treat it as a first migration.
    JsonDocument cardCandidate(&allocator_), internalCandidate(&allocator_); // Reopen each private staged copy before touching the committed card entry.
    if (!readDocument(SD_MMC, cardCandidatePath(), cardCandidate, validate) || !sameGeneration(prepared_, cardCandidate)) return false; // Preserve the new staged settings when a stage is invalid or changed.
    if (preparedBase_ && (!readDocument(SD_MMC, recoveryCandidatePath(), internalCandidate, validate) || !sameGeneration(active_, internalCandidate))) return false; // Preserve the verified old generation before the live replacement.
    if (hadCurrent) { JsonDocument disk(&allocator_); if (!readDocument(SD_MMC, cardPath(), disk, validate) || !sameGeneration(active_, disk)) return false; } // Require only the authoritative prior generation or an empty first migration.
    if (hadCurrent && !SD_MMC.remove(cardPath())) { if (!SD_MMC.exists(cardPath())) return interruptedPublication(); return false; } // Mark an interrupted transaction if a failed removal nevertheless changed the card.
    bool created = false; if (!copyFile(SD_MMC, cardCandidatePath(), SD_MMC, cardPath(), created)) return hadCurrent || created || SD_MMC.exists(cardPath()) ? interruptedPublication() : false; // Keep the staged card file as the interruption marker while writing the replacement exclusively.
    JsonDocument committed(&allocator_); if (!readDocument(SD_MMC, cardPath(), committed, validate) || !sameGeneration(prepared_, committed)) return interruptedPublication(); // Require exact card readback before advancing the transaction.
    pendingCard_ = true; return true; // Keep the prior active generation and recovery while the new card copy awaits finalization.
  }
  bool finishLivePublication(bool (*validate)(JsonVariantConst)) { // Finalize the recovery copy after the caller has applied the prepared live state.
    HistoryStorageGuard guard(2000); // Serialize the independent recovery phase with all filesystem users.
    if (!guard.acquired() || !pendingCard_) return false; // Retry a busy storage boundary and reject calls without a published card phase.
    if (cardMaintenanceBlocksWrites() || !sdCardOnline || recoveryOnly() || !hasPrepared_ || !validate || (active_["Generation"] | 0U) != preparedBase_ || livePhase_.load(std::memory_order_acquire) != static_cast<uint8_t>(LivePhase::APPLIED) || preparedGeneration_.load(std::memory_order_acquire) != preparedBase_ + 1U) return interruptedPublication(); // Report an interrupted transaction if the applied generation can no longer be finalized safely.
    JsonDocument committed(&allocator_), staged(&allocator_); // Recheck the published card and still-unpromoted SD recovery candidate.
    if (!readDocument(SD_MMC, cardPath(), committed, validate) || !sameGeneration(prepared_, committed)) return interruptedPublication(); // Never finalize a changed or unreadable new authoritative copy.
    if (preparedBase_ && (!readDocument(SD_MMC, recoveryCandidatePath(), staged, validate) || staged["Generation"].as<uint32_t>() != preparedBase_ || staged["Checksum"].as<uint32_t>() != preparedOldChecksum_)) return interruptedPublication(); // Retain and recheck the verified old generation until final confirmation.
    active_ = std::move(committed); pendingCard_ = false; awaitingLiveConfirmation_ = true; reportedGeneration_.store(active_["Generation"].as<uint32_t>(), std::memory_order_release); // Keep the card stage and ownership until the applied generation is explicitly confirmed.
    return !active_.overflowed(); // Accept only a complete in-memory committed document.
  }
  bool confirmLivePublication(uint32_t generation, bool (*validate)(JsonVariantConst)) { // Remove the interruption marker only after the coordinator confirms the applied generation.
    HistoryStorageGuard guard(2000); // Serialize final confirmation with card operations and maintenance.
    if (!guard.acquired() || cardMaintenanceBlocksWrites() || !sdCardOnline || recoveryOnly() || !hasPrepared_ || !awaitingLiveConfirmation_ || !validate || livePhase_.load(std::memory_order_acquire) != static_cast<uint8_t>(LivePhase::APPLIED) || preparedGeneration_.load(std::memory_order_acquire) != generation || reportedGeneration() != generation || settingsActiveGeneration() != generation) return false; // Require the exact applied generation before cleaning any stage.
    JsonDocument card(&allocator_), recovery(&allocator_), stage(&allocator_); // Reopen all three independently retained copies before deleting the marker.
    if (!readDocument(SD_MMC, cardPath(), card, validate) || !sameGeneration(active_, card) || (preparedBase_ && (!readDocument(SD_MMC, recoveryCandidatePath(), recovery, validate) || recovery["Generation"].as<uint32_t>() != preparedBase_ || recovery["Checksum"].as<uint32_t>() != preparedOldChecksum_)) || !readDocument(SD_MMC, cardCandidatePath(), stage, validate) || !sameGeneration(active_, stage)) return interruptedPublication(); // Preserve the markers and report a mismatch or unreadable copy.
    if (!SD_MMC.remove(cardCandidatePath())) return interruptedPublication(); // Never report a completed save while the card interruption marker remains.
    if (preparedBase_ && !SD_MMC.remove(recoveryCandidatePath())) return interruptedPublication(); // Never report a completed save while the old-generation recovery marker remains.
    prepared_.clear(); hasPrepared_ = false; awaitingLiveConfirmation_ = false; preparationActive_.store(false, std::memory_order_release); preparedGeneration_.store(0, std::memory_order_release); livePhase_.store(static_cast<uint8_t>(LivePhase::NONE), std::memory_order_release); recoveryState_.store(static_cast<uint8_t>(RecoveryState::NONE), std::memory_order_release); return true; // Retire staged ownership only after checked confirmation and cleanup.
  }
 private:
  bool retireDuplicateStage(fs::FS &storage, const char *path, const JsonDocument &committed, bool (*validate)(JsonVariantConst)) { // Remove only a verified temporary duplicate of the committed generation.
    if (!storage.exists(path)) return true; // There is no staging file to reconcile.
    JsonDocument staged(&allocator_); if (!readDocument(storage, path, staged, validate) || !sameGeneration(committed, staged)) return false; // Preserve unreadable, incomplete or different staging data.
    return storage.remove(path); // Report a removal failure instead of silently losing recovery visibility.
  }
  bool interruptedPublication() { recoveryState_.store(static_cast<uint8_t>(RecoveryState::INCONSISTENT), std::memory_order_release); return false; } // Retain staged evidence and expose any partially published transaction.
  static constexpr size_t maximumBytes() { return 262144U; } // Bound settings files independently of SD card capacity.
  static const char *cardPath() { return "/private/Solstice Settings.json"; } // Name the single authoritative card file.
  static const char *cardCandidatePath() { return "/private/Solstice Settings.tmp"; } // Reserve a temporary card staging file.
  static const char *recoveryCandidatePath() { return "/private/Solstice Settings.recovery.tmp"; } // Reserve a temporary old-generation recovery file.
  static bool sameGeneration(const JsonDocument &first, const JsonDocument &second) { // Compare the complete private payload, not only its short corruption check.
    if (first["Generation"].as<uint32_t>() != second["Generation"].as<uint32_t>() || first["Checksum"].as<uint32_t>() != second["Checksum"].as<uint32_t>()) return false; // Reject mismatched generation or stored integrity metadata immediately.
    SettingsDigestWriter firstHash, secondHash; uint8_t firstDigest[32]{}, secondDigest[32]{}; // Keep both streaming SHA-256 checks in bounded temporary memory.
    const bool complete = serializeJson(first["Settings"], firstHash) && serializeJson(second["Settings"], secondHash) && firstHash.finish(firstDigest) && secondHash.finish(secondDigest); // Require both complete serialized payloads to be hashed successfully.
    const bool matches = complete && memcmp(firstDigest, secondDigest, sizeof(firstDigest)) == 0; // Accept only the same full settings payload.
    mbedtls_platform_zeroize(firstDigest, sizeof(firstDigest)); mbedtls_platform_zeroize(secondDigest, sizeof(secondDigest)); return matches; // Clear fingerprints before returning the comparison result.
  }
  static void hashGeneration(SettingsIntegrityWriter &hash, uint32_t generation) { for (unsigned shift = 0; shift < 32; shift += 8) hash.write(static_cast<uint8_t>(generation >> shift)); } // Include all generation bytes in the integrity check.
  static bool readDocument(fs::FS &storage, const char *path, JsonDocument &document, bool (*validate)(JsonVariantConst)) { // Read, validate and check one bounded settings document.
    File file = storage.open(path, FILE_READ); // Open only the requested fixed private path.
    if (!file) return false; // An unavailable file is not a valid generation.
    const size_t total = file.size(); if (!total || total > maximumBytes()) { file.close(); return false; } // Refuse empty or oversized data before parsing.
    SettingsKeyCounter supplied; SettingsDmaScratch scratch; uint8_t *buffer = scratch.data(); size_t scanned = 0; // Count properties using a single explicit DMA sector.
    const bool internalBuffer = scratch.valid(); // Require an internal DMA-capable buffer regardless of task stack location.
    while (internalBuffer && scanned < total) { const size_t wanted = total - scanned < SettingsDmaScratch::BYTES ? total - scanned : SettingsDmaScratch::BYTES; const size_t count = file.read(buffer, wanted); if (count != wanted || supplied.write(buffer, count) != count) break; scanned += count; } // Scan only complete bounded chunks.
    if (scanned != total || !supplied.complete() || !file.seek(0)) { file.close(); return false; } // Reject read failures and unterminated strings before parsing.
    const DeserializationError error = deserializeJson(document, file); // Parse directly into the PSRAM-backed document.
    bool trailingValid = true; while (file.position() < total) { const int value = file.read(); if (value < 0 || (value != ' ' && value != '\t' && value != '\r' && value != '\n')) { trailingValid = false; break; } } // Permit only JSON whitespace after the complete parsed object.
    file.close(); // Release the file before performing semantic checks.
    SettingsKeyCounter parsed; const size_t serialized = error || document.overflowed() ? 0 : serializeJson(document, parsed); // Count the normalized document's properties without retaining another copy.
    if (error || !trailingValid || !serialized || !parsed.complete() || supplied.count() != parsed.count() || document.overflowed() || !document.is<JsonObject>() || document.size() != 4 || !document["Format"].is<unsigned>() || document["Format"].as<unsigned>() != 1 || !document["Generation"].is<uint32_t>() || !document["Generation"].as<uint32_t>() || !document["Checksum"].is<uint32_t>() || !document["Settings"].is<JsonObjectConst>() || !validate || !validate(document["Settings"])) return false; // Reject duplicate, trailing, malformed, unknown or unsafe settings.
    SettingsIntegrityWriter hash; hashGeneration(hash, document["Generation"].as<uint32_t>()); // Start the check with the stored generation.
    if (!serializeJson(document["Settings"], hash)) return false; // Include every settings value in canonical order.
    return hash.value() == document["Checksum"].as<uint32_t>(); // Accept only the stored matching check.
  }
  static bool copyFile(fs::FS &source, const char *from, fs::FS &destination, const char *to, bool &created) { // Copy one candidate with checked internal synchronization and explicit staging ownership.
    File input = source.open(from, FILE_READ); // Open the already bounded source file.
    if (!input) return false; // Refuse a missing source.
    const char *mount = &destination == &SD_MMC ? "/sdcard" : nullptr; // Accept only the SD settings destination.
    if (!mount) { input.close(); return false; } // Reject unexpected storage destinations.
    const String path = String(mount) + to; // Construct the fixed private staging path.
    SettingsDurableWriter output(path.c_str()); // Check writes and synchronization on the destination.
    if (!output.opened()) { input.close(); return false; } created = true; // Own the recovery staging file only after its exclusive creation succeeded.
    SettingsDmaScratch scratch; uint8_t *buffer = scratch.data(); const size_t total = input.size(); size_t copied = 0; // Bound temporary private data in an internal DMA-capable sector.
    if (!scratch.valid()) { input.close(); return false; } // Refuse the copy when the required sector cannot be allocated.
    while (copied < total) { // Copy the source in bounded pieces.
      const size_t wanted = min(SettingsDmaScratch::BYTES, total - copied); // Limit each read to the remaining data.
      const size_t count = input.read(buffer, wanted); // Read the next private chunk.
      if (count != wanted || output.write(buffer, count) != count) break; // Stop at the first read or write failure.
      copied += count; // Count only fully copied bytes.
    }
    const bool synced = output.finish(); input.close(); // Check destination sync and close before releasing the source.
    return copied == total && synced; // Accept only a complete synchronized copy.
  }
  SettingsPsramAllocator &allocator_; // Reuse the private PSRAM allocator for all document generations.
  JsonDocument active_; // Retain the currently verified document in PSRAM.
  JsonDocument prepared_; uint32_t preparedBase_ = 0; bool hasPrepared_ = false, pendingCard_ = false, awaitingLiveConfirmation_ = false; // Retain the stage through card publication and final live confirmation.
  std::atomic<uint8_t> recoveryState_{static_cast<uint8_t>(RecoveryState::NONE)}; // Publish the precise recovery status safely to diagnostics.
  std::atomic<uint32_t> reportedGeneration_{0}; std::atomic<bool> preparationActive_{false}; // Expose bounded transaction state without taking the storage mutex.
    std::atomic<uint32_t> preparedGeneration_{0}; uint32_t preparedOldChecksum_ = 0; std::atomic<uint8_t> livePhase_{static_cast<uint8_t>(LivePhase::NONE)}; std::atomic<TaskHandle_t> liveExchangeOwner_{nullptr}; // Serialize staged generation ownership without holding the storage lock during control work.
};
