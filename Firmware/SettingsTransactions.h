#pragma once
// Prepared private edits, generation checks and verified settings exchange.
class SettingsPreparedUpload { // Validate a complete private edit before its network trial and publication.
 public:
  explicit SettingsPreparedUpload() : document_(&allocator_) {} // Allocate the private input document from PSRAM.
  SettingsPreparedUpload(const SettingsPreparedUpload &) = delete; // Keep candidate state and credentials under one owner.
  SettingsPreparedUpload &operator=(const SettingsPreparedUpload &) = delete; // Prevent accidental shared transaction ownership.
  ~SettingsPreparedUpload() { SettingsSnapshot::destroy(candidate_); SettingsSnapshot::destroy(live_); SettingsRuntimePlan::destroy(runtime_); mbedtls_platform_zeroize(candidateDigest_, sizeof(candidateDigest_)); } // Clear temporary identities, prepared records and their fingerprint.
  static SettingsPreparedUpload *create() { void *memory = heap_caps_malloc(sizeof(SettingsPreparedUpload), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); return memory ? new (memory) SettingsPreparedUpload() : nullptr; } // Allocate transaction state outside internal network RAM.
  static bool destroy(SettingsPreparedUpload *transaction) { if (!transaction) return true; if (transaction->staged_) return false; transaction->~SettingsPreparedUpload(); mbedtls_platform_zeroize(transaction, sizeof(SettingsPreparedUpload)); heap_caps_free(transaction); return true; } // Release only a transaction whose staged files were safely resolved.
  bool prepare(const SettingsPrivatePayload &payload, String &error) { // Validate and preallocate an edit without writing a settings stage.
    if (staged_ || candidate_ || live_ || runtime_) { error = "A settings change is already being prepared."; return false; } // Refuse reuse of a transaction object.
    if (!SettingsJsonFraming::valid(payload.data(), payload.size()) || deserializeJson(document_, payload.data(), payload.size()) || document_.overflowed()) { error = "The settings file is incomplete or invalid."; return false; } // Parse exactly one bounded JSON object into PSRAM.
    SettingsKeyCounter supplied, parsed; supplied.write(reinterpret_cast<const uint8_t *>(payload.data()), payload.size()); const size_t serialized = serializeJson(document_, parsed); // Compare property counts before and after the JSON parser normalizes the document.
    if (!supplied.complete() || !parsed.complete() || !serialized || supplied.count() != parsed.count()) { error = "The settings file contains duplicate or invalid fields."; return false; } // Reject keys discarded by parsing instead of silently accepting the last duplicate.
    if (document_["Settings"]["VPN profile"].size()) { error = "Download a fresh settings file before editing."; return false; } // Never import an old tunnel identity through a new private write.
    return prepareParsed(error); // Validate the parsed document through the shared settings transaction.
  }
  bool prepareDocument(const JsonDocument &document, String &error, bool policyOnly = false) { // Internal policy choices can retain an unchanged equipment inventory.
    if (staged_ || candidate_ || live_ || runtime_ || !document_.set(document) || document_.overflowed()) { error = "The settings change could not be prepared."; return false; } // Reject reuse or an incomplete document copy.
    return prepareParsed(error, policyOnly); // Apply the same complete validation, with optional verified registry reuse.
  }
  bool prepareParsed(String &error, bool policyOnly = false) { // Validate a complete document regardless of its authorized source.
    if (!document_.is<JsonObject>() || document_.size() != 4 || !document_["Format"].is<unsigned>() || document_["Format"].as<unsigned>() != 1 || !document_["Generation"].is<uint32_t>() || !document_["Generation"].as<uint32_t>() || !document_["Checksum"].is<uint32_t>() || !document_["Settings"].is<JsonObjectConst>()) { error = "The settings file has invalid version information."; return false; } // Require the complete supported document envelope.
    SettingsPsramAllocator oldAllocator; JsonDocument committed(&oldAllocator); // Inspect the currently committed document without using internal network RAM.
    if (!settingsJournal.copyCandidate(committed) || committed["Generation"].as<uint32_t>() != document_["Generation"].as<uint32_t>() || committed["Checksum"].as<uint32_t>() != document_["Checksum"].as<uint32_t>() || settingsActiveGeneration() != committed["Generation"].as<uint32_t>() || committed["Generation"].as<uint32_t>() == UINT32_MAX) { error = "Settings changed or cannot accept another version. Read them again before saving."; return false; } // Reject stale, unapplied or exhausted generations before any trial.
    candidate_ = SettingsSnapshot::create(); live_ = SettingsSnapshot::create(); // Allocate independent snapshots; defer a replacement device inventory until it is needed.
    if (!candidate_ || !live_) { error = "Not enough memory to validate the settings."; return false; } // Keep the committed and live state intact on allocation failure.
    SettingsSnapshot *previous = SettingsSnapshot::create(); if (!previous) { error = "Not enough memory to compare the settings."; return false; } // Allocate the committed snapshot for network-change detection.
    String candidateError; const bool candidateDecoded = SettingsDocumentCodec::read(document_["Settings"], *candidate_, &candidateError); // Give the owner a safe group-level reason when an edit is invalid.
    const bool decoded = candidateDecoded && SettingsDocumentCodec::read(committed["Settings"], *previous); // Validate both complete settings documents without touching hardware.
    if (decoded && candidate_->controller.activeSocTargetPct != previous->controller.activeSocTargetPct && candidate_->controller.activeSocTargetPct != 100.0f) { SettingsSnapshot::destroy(previous); error = "Active mode charges to 100%."; return false; } // Preserve a legacy value without accepting a new target that Active mode does not use.
    if (decoded) { wiredChanged_ = encodeEthernetProfile(previous->ethernet) != encodeEthernetProfile(candidate_->ethernet); wifiChanged_ = !sameWifi(previous->wifi, candidate_->wifi); networkTrial_ = wiredChanged_ || wifiChanged_; } // Only wired and wireless network changes require connection trials.
    if (!decoded) { SettingsSnapshot::destroy(previous); error = candidateDecoded ? "The saved settings could not be verified." : candidateError; return false; } // Reject the whole edit with a useful non-secret reason.
    // Policy commands do not change equipment or network ownership. Verify that fact from the same
    // complete documents, not just the caller's assertion. If it cannot be proved, use the full path.
    preserveRuntime_ = policyOnly && !wiredChanged_ && !wifiChanged_ &&
        SettingsMigrationSource::sameRuntimeProjection(*previous, *candidate_, nullptr) &&
        sameDeviceDocument(committed["Settings"]["Devices"].as<JsonVariantConst>(), document_["Settings"]["Devices"].as<JsonVariantConst>());
    if (!SettingsMigrationSource::captureLive(*live_, SETTINGS_CONTROL_LOCK_WAIT_MS) || !SettingsMigrationSource::verifyWifiSnapshot(*live_)) { SettingsSnapshot::destroy(previous); error = "The current settings or network are changing. Try again."; return false; } // Capture the confirmed live settings and connector identity before staging.
    originalEthernet_ = live_->ethernet; originalWifi_ = live_->wifi; // Keep the original network available until every trial and the final save finish.
    const int comparison = compareSavedAndLiveSettings(*previous, *live_); SettingsSnapshot::destroy(previous); // Check the complete pre-existing live state before releasing the committed snapshot.
    if (comparison < 0) { error = "Current settings could not be compared. Try again."; return false; } if (!comparison) { error = "Current settings differ from saved settings and must be synchronized before editing."; return false; } // Never overwrite an already changed live choice, including an unsynchronized startup Auto transition.
    if (!SettingsLiveSafety::check(*candidate_, error)) return false; // Reuse physical-output and interface safety checks before any write.
    if (!preserveRuntime_) {
      runtime_ = SettingsRuntimePlan::create();
      if (!runtime_ || !runtime_->prepare(candidate_->devices)) { error = "Not enough memory to prepare the device registry."; return false; }
    } // Only equipment-changing edits need replacement transport, controller, meter and solar-command inventories.
    if (!SettingsMigrationSource::fingerprint(*candidate_, candidateDigest_)) { error = "The prepared settings could not be checked."; return false; } // Bind the complete decoded candidate before staging either copy.
    expectedGeneration_ = committed["Generation"].as<uint32_t>() + 1U; validated_ = true; return true; // Allow a required network trial while the old committed file remains untouched.
  }
  bool stage(String &error) { // Stage the validated edit after its coordinator has completed any required network trial.
    if (networkTrial_) { error = "The network trial is not ready to verify this change."; return false; } // Keep network-changing publication closed until the coordinator can prove its trial and rollback.
    if (!validated_ || staged_ || !candidateUnchanged() || !expectedGeneration_ || settingsActiveGeneration() != expectedGeneration_ - 1U || settingsJournal.reportedGeneration() != expectedGeneration_ - 1U) { error = "Settings changed while the edit was prepared. Read them again."; return false; } // Reject a changed candidate or displaced committed generation before writing.
    if (!live_ || !SettingsMigrationSource::stillMatchesLive(*live_, wifiWasTrialled_, false, SETTINGS_CONTROL_LOCK_WAIT_MS)) { error = "Live settings changed while the edit was prepared. Read them again."; return false; } // Avoid staging an already superseded edit after any confirmed Wi-Fi trial.
    if (!SettingsLiveSafety::check(*candidate_, error)) return false; // Repeat physical-output safety checks immediately before creating temporary files.
    if (!settingsJournal.prepare(document_, SettingsDocumentCodec::validate)) { validated_ = false; error = "The settings file could not be staged and verified. Read it again before retrying."; return false; } // A failed attempt may have changed its isolated envelope, so require a fresh upload.
    staged_ = true; return true; // Retain both verified temporary copies until publication or safe cancellation.
  }
  bool recheck(String &error) const { // Detect stale live state and repeat physical-output checks after staging.
    if (!staged_ || !candidate_ || !live_ || !SettingsMigrationSource::stillMatchesLive(*live_, wifiWasTrialled_, false, SETTINGS_CONTROL_LOCK_WAIT_MS)) { error = "Live settings changed while the file was prepared. Read them again."; return false; } // Refuse to overwrite a concurrent change.
    if (!candidateUnchanged()) { error = "Prepared settings changed. Read them again."; return false; } // Refuse to apply a snapshot that no longer matches the staged edit.
    return SettingsLiveSafety::check(*candidate_, error); // Recheck the existing physical safeguards immediately before reservation.
  }
  bool recheckLocked(String &error) const { // Recheck a non-network edit immediately before its guarded live exchange.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || networkTrial_ || !staged_ || !candidate_ || !live_ || !expectedGeneration_ || settingsActiveGeneration() != expectedGeneration_ - 1U || settingsJournal.reportedGeneration() != expectedGeneration_ - 1U || !candidateUnchanged()) { error = "Settings are not ready to apply. Read them again."; return false; } // Require the exact prior generation, unchanged candidate and control-lock owner.
    SettingsSnapshot *current = SettingsSnapshot::create(); if (!current) { error = "Not enough memory to check current settings."; return false; } // Keep the isolated comparison outside scarce internal networking memory.
    const bool captured = SettingsMigrationSource::captureLiveLocked(*current); // Capture live values without storage I/O under the checked generation.
    const int comparison = captured ? compareSavedAndLiveSettings(*live_, *current) : -1; SettingsSnapshot::destroy(current); // Compare complete values and derived wiring while the caller still holds the lock.
    if (comparison != 1) { error = comparison < 0 ? "Current settings could not be checked." : "Live settings changed while the edit was prepared. Read them again."; return false; } // Never exchange a stale or uncheckable snapshot.
    return SettingsLiveSafety::checkLocked(*candidate_, error); // Recheck physical safety under the same uninterrupted control boundary.
  }
  bool applyLiveLocked(String &error) { // Apply one staged non-network edit under the existing shared control boundary.
    if ((!runtime_ && !preserveRuntime_) || liveApplied_ || !recheckLocked(error)) return false; // Require the unchanged, physically safe candidate and its prepared device runtime.
    const ControllerConfiguration &next = candidate_->controller; const bool enteringStorage = StorageEntry::starts(controllerConfig.operatingMode, next.operatingMode); // Detect the established Storage transition before changing any live value.
    if (enteringStorage && !StorageEntry::matches(next)) { error = "Storage mode requires the existing automatic control selections."; return false; } // Reject conflicting file values instead of silently rewriting them.
    if (!settingsJournal.beginLiveExchange(expectedGeneration_)) { error = "Another settings operation is active."; return false; } // Reserve this exact staged generation before touching live state.
    if (!preserveRuntime_ && !runtime_->swapIntoLive()) { settingsJournal.abortUnchangedLiveExchange(expectedGeneration_); error = "Equipment state could not be applied."; return false; } // Release the claim only when the prepared runtime did not change live state.
    ControllerConfiguration previous = controllerConfig; const bool inputChanged = ioInputAssignmentsChanged(previous, next), atsChanged = atsWiringChanged(previous, next), generatorAutoChanged = previous.generatorAutomaticEnabled != next.generatorAutomaticEnabled, generatorStopRequested = previous.generatorManualMode != next.generatorManualMode && next.generatorManualMode < 0; // Preserve the prior values needed by established runtime reset paths.
    if (previous.fanOutputChannel != next.fanOutputChannel) localIoState.fanPinKnown = false; if (previous.surplusHeatingChannel != next.surplusHeatingChannel) solarAutomationState.surplusHeatingChannelKnown = false; // Require fresh output evidence after a channel moves.
    controllerConfig = next; refreshChargePolicy(previous); // Invalidate old charging permissions on the same exchange as the SD settings.
    resetInverterRemoteRuntimeAfterConfigurationApplied(previous); // Install the complete validated settings and invalidate changed inverter observations.
    if (inputChanged) resetLocalIoInputEvidence(); if (atsChanged) applyAtsWiringChange(); // Refresh affected input and transfer state through the existing owners.
    if (enteringStorage) applyOperatingModeSelection(OperatingMode::STORAGE); if (generatorAutoChanged) setGeneratorAutomaticMode(next.generatorAutomaticEnabled); // Reuse the established mode-transition behavior without changing the validated selection.
    generatorRequestAccepted_ = !generatorStopRequested || requestGeneratorStop("Settings change requested Stop"); // Keep generator command acceptance distinct from the settings transaction.
    mbedtls_platform_zeroize(&previous, sizeof(previous)); // Clear the temporary copy of private controller identity data.
    if (!settingsJournal.finishLiveExchange(expectedGeneration_)) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Settings changed in memory but the transaction could not be confirmed; recovery is required."; return false; } // Expose recovery without claiming a completed exchange when journal ownership is lost.
    liveApplied_ = true; return true; // The coordinator must now publish and verify both storage copies before reporting a save.
  }
  bool activateAppliedLocked(String &error) const { // Confirm the new file still matches the running settings before activating its generation.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !liveApplied_ || !candidate_ || !settingsJournal.liveExchangeApplied(expectedGeneration_) || settingsJournal.reportedGeneration() != expectedGeneration_ || !candidateUnchanged()) { error = "The applied settings could not be confirmed; recovery is required."; settingsJournal.reportUnconfirmedLiveExchange(); return false; } // Require the exact applied stage, verified files and control-lock owner.
    SettingsSnapshot *current = SettingsSnapshot::create(); if (!current) { error = "Not enough memory to confirm applied settings."; settingsJournal.reportUnconfirmedLiveExchange(); return false; } // Refuse activation if the complete current state cannot be captured.
    const bool captured = SettingsMigrationSource::captureLiveLocked(*current); // Capture current state without storage I/O under the checked generation.
    const int comparison = captured ? compareSavedAndLiveSettings(*candidate_, *current) : -1; SettingsSnapshot::destroy(current); // Compare the entire running configuration and derived device connections.
    if (comparison != 1 || !activateUnifiedSettingsGeneration(expectedGeneration_)) { error = comparison < 0 ? "Applied settings could not be checked; recovery is required." : "Applied settings changed before confirmation; recovery is required."; settingsJournal.reportUnconfirmedLiveExchange(); return false; } // Retain the interruption marker rather than activating stale settings.
    return true; // The exact applied generation may proceed to checked marker cleanup.
  }
  bool publishApplied(String &error) {
    if (!liveApplied_ || !staged_ || !settingsJournal.liveExchangeApplied(expectedGeneration_)) { error = "The settings edit is not ready to save."; return false; } // Refuse publication before the exact live exchange completes.
    if (!settingsJournal.publishLiveCard(SettingsDocumentCodec::validate) || !settingsJournal.finishLivePublication(SettingsDocumentCodec::validate)) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Settings changed in memory but storage could not be confirmed; recovery is required."; return false; } // Keep the old recovery or interruption marker if either storage phase fails.
    if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(SETTINGS_CONTROL_LOCK_WAIT_MS)) != pdTRUE) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Applied settings could not be confirmed; recovery is required."; return false; } // Never wait indefinitely for the final control-state comparison.
    const bool activated = activateAppliedLocked(error); xSemaphoreGiveRecursive(stateMutex); // Confirm and activate only while the same control-state boundary is held.
    if (!activated) return false; // Preserve the stage when the running settings differ or cannot be checked.
    if (!settingsJournal.confirmLivePublication(expectedGeneration_, SettingsDocumentCodec::validate)) { settingsJournal.reportUnconfirmedLiveExchange(); error = "Settings were applied but final storage confirmation failed; recovery is required."; return false; } // Do not report success while the interruption marker remains.
    const bool published = markPublished(); return published; // Complete publication without starting a removed controller tunnel.
  }
  bool markPublished() { if (!staged_ || settingsJournal.preparationActive() || settingsJournal.reportedGeneration() != expectedGeneration_ || settingsJournal.recoveryOnly()) return false; staged_ = false; validated_ = false; return true; } // Retire the one-shot edit only after the intended generation is verified.
  bool cancel() { if (!staged_) { validated_ = false; return true; } if (!settingsJournal.discardPrepared(SettingsDocumentCodec::validate)) return false; staged_ = false; validated_ = false; return true; } // Remove a staged edit only while the old committed copies remain intact, then require a fresh upload.
  bool needsNetworkTrial() const { return networkTrial_; } // Keep changed network paths on the existing trial-and-recovery workflow.
  bool onlyWiredChange() const { // Identify a full-file edit that changes only the wired network.
    if (!validated_ || !wiredChanged_ || wifiChanged_ || !candidate_ || !live_) return false; // Leave all mixed changes for the complete network coordinator.
    SettingsSnapshot *comparison = SettingsSnapshot::create(); if (!comparison) return false; // Compare in an isolated private snapshot.
    const bool decoded = SettingsDocumentCodec::read(document_["Settings"], *comparison); if (decoded) comparison->ethernet = live_->ethernet; // Remove only the requested wired change from the comparison.
    const bool same = decoded && compareSavedAndLiveSettings(*comparison, *live_) == 1; SettingsSnapshot::destroy(comparison); return same; // Accept only an otherwise identical full settings file.
  }
  bool onlyWifiChange() const { // Identify a full-file edit that changes only the wireless profile.
    if (!validated_ || wiredChanged_ || !wifiChanged_ || !candidate_ || !live_) return false; // Leave mixed changes for the complete network coordinator.
    SettingsSnapshot *comparison = SettingsSnapshot::create(); if (!comparison) return false; // Compare in an isolated private snapshot.
    const bool decoded = SettingsDocumentCodec::read(document_["Settings"], *comparison); if (decoded) { comparison->wifi = live_->wifi; strlcpy(comparison->controller.wifiSsid, live_->controller.wifiSsid, sizeof(comparison->controller.wifiSsid)); strlcpy(comparison->controller.wifiPassword, live_->controller.wifiPassword, sizeof(comparison->controller.wifiPassword)); } // Remove only the requested wireless change from the comparison.
    const bool same = decoded && compareSavedAndLiveSettings(*comparison, *live_) == 1; SettingsSnapshot::destroy(comparison); return same; // Accept only an otherwise identical full settings file.
  }
  bool wifiTrialReadyLocked(String &error) const { // Recheck the complete live state before starting a wireless trial.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !onlyWifiChange() || settingsActiveGeneration() + 1U != expectedGeneration_) { error = "Settings changed before the Wi-Fi trial."; return false; } // Require the original generation and owning control boundary.
    SettingsSnapshot *current = SettingsSnapshot::create(); if (!current) { error = "Not enough memory to check settings."; return false; } // Capture a separate live snapshot.
    const bool captured = SettingsMigrationSource::captureLiveLocked(*current); const bool same = captured && compareSavedAndLiveSettings(*live_, *current) == 1; SettingsSnapshot::destroy(current); // Compare every live value without filesystem I/O under the control lock.
    if (!same) error = "Settings changed before the Wi-Fi trial."; return same; // Refuse a request based on stale settings.
  }
  bool wiredTrialReadyLocked(String &error) const { // Recheck the full live state before starting the wired trial.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !onlyWiredChange() || settingsActiveGeneration() + 1U != expectedGeneration_) { error = "Settings changed before the Ethernet trial."; return false; } // Require the original generation and owning control boundary.
    SettingsSnapshot *current = SettingsSnapshot::create(); if (!current) { error = "Not enough memory to check settings."; return false; } // Capture a separate live snapshot.
    const bool captured = SettingsMigrationSource::captureLiveLocked(*current); const bool same = captured && compareSavedAndLiveSettings(*live_, *current) == 1; SettingsSnapshot::destroy(current); // Compare every live value without filesystem I/O under the control lock.
    if (!same) error = "Settings changed before the Ethernet trial."; return same; // Do not trial a request based on a stale file.
  }
  bool wiredChanged() const { return wiredChanged_; } bool wifiChanged() const { return wifiChanged_; } // Let the coordinator select only the trials and reconnects actually required.
  bool rebaseNetworkTrialLocked(bool wifi, String &error) { // Bind the previous live snapshot to one successfully tested network change.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !candidate_ || !live_ || externalNetworkTrial.load() != 2) { error = "The network trial is not ready."; return false; } // Require the completed trial and its state owner.
    if (wifi) { if (!wifiChanged_ || !sameWifi(WifiProfileJournal::capture(), candidate_->wifi)) { error = "The tested Wi-Fi profile changed."; return false; } live_->wifi = candidate_->wifi; strlcpy(live_->controller.wifiSsid, candidate_->controller.wifiSsid, sizeof(live_->controller.wifiSsid)); strlcpy(live_->controller.wifiPassword, candidate_->controller.wifiPassword, sizeof(live_->controller.wifiPassword)); wifiChanged_ = false; wifiWasTrialled_ = true; } // Retain the tested radio settings in the live baseline.
    else { if (!wiredChanged_ || encodeEthernetProfile(savedEthernetProfile) != encodeEthernetProfile(candidate_->ethernet)) { error = "The tested wired profile changed."; return false; } live_->ethernet = candidate_->ethernet; wiredChanged_ = false; } // Retain the tested Ethernet settings in the live baseline.
    networkTrial_ = wiredChanged_ || wifiChanged_; return true; // Keep any remaining network trial pending.
  }
  bool networkTrialStartReadyLocked(String &error) const { // Confirm that the live baseline has not changed before starting the next trial.
    if (!stateMutex || xSemaphoreGetMutexHolder(stateMutex) != xTaskGetCurrentTaskHandle() || !validated_ || !live_ || settingsActiveGeneration() + 1U != expectedGeneration_) { error = "Settings changed before the network trial."; return false; } // Require the same active generation and control owner.
    SettingsSnapshot *current = SettingsSnapshot::create(); if (!current) { error = "Not enough memory to check settings."; return false; } // Capture a separate live snapshot.
    const bool captured = SettingsMigrationSource::captureLiveLocked(*current); const bool same = captured && compareSavedAndLiveSettings(*live_, *current) == 1; SettingsSnapshot::destroy(current); // Compare all current settings without storage I/O.
    if (!same) error = "Settings changed before the network trial."; return same; // Refuse to apply a stale edit.
  }
  const EthernetProfile &originalEthernet() const { return originalEthernet_; } const WifiProfileJournal::Profile &originalWifi() const { return originalWifi_; } // Keep exact rollback profiles available while the old file remains committed.
  bool generatorRequestAccepted() const { return generatorRequestAccepted_; } // Report command acceptance separately from a verified settings save.
  uint32_t expectedGeneration() const { return expectedGeneration_; } // Bind final activation and readback to the exact staged generation.
  const SettingsSnapshot *candidate() const { return candidate_; } // Expose the validated candidate without allowing the coordinator to mutate it.
  SettingsRuntimePlan *runtime() const { return runtime_; } // Give the transaction owner the preallocated registry plan.
 private:
  static bool sameDeviceDocument(JsonVariantConst first, JsonVariantConst second) { // Exact full registry comparison, including private identities and order.
    if (!first.is<JsonArrayConst>() || !second.is<JsonArrayConst>()) return false;
    SettingsDigestWriter left, right; uint8_t a[32]{}, b[32]{};
    const bool same = serializeJson(first, left) && serializeJson(second, right) && left.finish(a) && right.finish(b) && !memcmp(a,b,sizeof(a));
    mbedtls_platform_zeroize(a,sizeof(a)); mbedtls_platform_zeroize(b,sizeof(b)); return same;
  }
  bool candidateUnchanged() const { uint8_t digest[32]{}; const bool same = candidate_ && SettingsMigrationSource::fingerprint(*candidate_, digest) && memcmp(digest, candidateDigest_, sizeof(digest)) == 0; mbedtls_platform_zeroize(digest, sizeof(digest)); return same; } // Recheck all candidate fields and clear the temporary fingerprint.
  static bool sameWifi(const WifiProfileJournal::Profile &first, const WifiProfileJournal::Profile &second) { return first.ap.enabled == second.ap.enabled && first.ap.channel == second.ap.channel && !strcmp(first.ap.ssid, second.ap.ssid) && !strcmp(first.ap.password, second.ap.password) && !strcmp(first.name, second.name) && !strcmp(first.password, second.password); } // Compare the complete saved radio role and credentials without exposing them.
  SettingsPsramAllocator allocator_; JsonDocument document_; // Keep the uploaded settings document in PSRAM.
  SettingsSnapshot *candidate_ = nullptr, *live_ = nullptr; SettingsRuntimePlan *runtime_ = nullptr; // Retain only explicitly owned candidate state.
  uint8_t candidateDigest_[32]{}; uint32_t expectedGeneration_ = 0; EthernetProfile originalEthernet_{}; WifiProfileJournal::Profile originalWifi_{}; bool preserveRuntime_ = false, validated_ = false, staged_ = false, liveApplied_ = false, generatorRequestAccepted_ = true, networkTrial_ = false, wiredChanged_ = false, wifiChanged_ = false, wifiWasTrialled_ = false; // Track the exact candidate, prior network and required trials.
};
static SettingsRemoteAuth settingsRemoteAuth; // Keep private request authentication owned by the web service.
static SettingsPrivateUpload settingsPrivateUpload; // Keep one bounded private upload owned by the web service.
static constexpr uint32_t INITIAL_MIGRATION_STACK_BYTES = 16384U; // Give the migration its own internal task stack for SD and JSON work.
enum class InitialMigrationState : uint8_t { IDLE, RUNNING, SAVED, FAILED }; // Describe the bounded one-time migration lifecycle.
static std::atomic<bool> initialMigrationBusy{false}; // Admit only one migration worker at a time.
static std::atomic<bool> initialMigrationCleanupReady{false}; static TaskHandle_t initialMigrationTaskHandle = nullptr; // Let the web task retire the worker's internal stack from a different task context.
static std::atomic<uint8_t> initialMigrationState{static_cast<uint8_t>(InitialMigrationState::IDLE)}; // Publish worker state without exposing private settings.
static std::atomic<uint32_t> initialMigrationStackFreeBytes{0}, initialMigrationRestartAt{0}; // Report the worker's measured stack margin and schedule a confirmed reboot.
static char initialMigrationError[160]{}; // Retain one bounded error under the existing state mutex.
static void initialMigrationTask(void *); // Run migration away from the HTTP task's stack.
static void servicePrivateSettingsUpload() { if (webServerTaskHandle && xTaskGetCurrentTaskHandle() == webServerTaskHandle && initialMigrationCleanupReady.exchange(false, std::memory_order_acq_rel)) { if (initialMigrationTaskHandle) vTaskDeleteWithCaps(initialMigrationTaskHandle); initialMigrationTaskHandle = nullptr; initialMigrationBusy.store(false, std::memory_order_release); } const uint32_t restart = initialMigrationRestartAt.load(std::memory_order_acquire); if (restart && static_cast<int32_t>(millis() - restart) >= 0) ESP.restart(); settingsPrivateUpload.service(); if (webServerTaskHandle && xTaskGetCurrentTaskHandle() == webServerTaskHandle) { servicePendingNetworkSettingsEdit(); serviceInitialSettingsMigration(); serviceUnifiedEthernetSave(); serviceUnifiedWifiSave(); serviceDeferredSettingsSave(); } } // Retire the finished worker on its pinned core and reboot only after a confirmed save.
class SettingsPrivateHttp { // Keep credential-bearing settings access on the authenticated private network path.
 public:
  static bool challenge() { // Issue a one-use challenge bound to the requesting network peer.
    if (!webServerTaskHandle) { sendJson(503, "{\"error\":\"Private settings access is temporarily unavailable.\"}"); return false; } // Keep private file transfers off the control-loop fallback.
    const uint32_t peer = uint32_t(webServer.client().remoteIP()); // Read the source of this HTTP connection.
    if (!peer || peer == 0xFFFFFFFFUL) { sendJson(403, "{\"error\":\"Private settings authentication failed.\"}"); return false; } // Refuse an unusable socket peer without guessing a router or tunnel prefix.
    if (!ensureKey()) { sendJson(503, "{\"error\":\"Private settings access is unavailable.\"}"); return false; } // Serve only a provisioned management identity.
    uint8_t clientNonce[16]{}; if (!decodeHex(webServer.arg("client_nonce"), clientNonce, sizeof(clientNonce))) { sendJson(400, "{\"error\":\"Private settings challenge is invalid.\"}"); return false; } // Require a complete client challenge so an old proof cannot be replayed.
    uint8_t nonce[16]{}; if (!settingsRemoteAuth.issue(peer, nonce)) { mbedtls_platform_zeroize(clientNonce, sizeof(clientNonce)); sendJson(503, "{\"error\":\"Private settings access is unavailable.\"}"); return false; } // Require a provisioned key and an available challenge slot.
    uint8_t proof[32]{}; if (!settingsRemoteAuth.serverProof(clientNonce, nonce, proof)) { mbedtls_platform_zeroize(clientNonce, sizeof(clientNonce)); mbedtls_platform_zeroize(nonce, sizeof(nonce)); mbedtls_platform_zeroize(proof, sizeof(proof)); sendJson(503, "{\"error\":\"Private settings access is unavailable.\"}"); return false; } // Refuse a challenge that cannot prove the current profile key.
    mbedtls_platform_zeroize(clientNonce, sizeof(clientNonce)); // Clear the temporary client challenge after generating the proof.
    char encoded[33], encodedProof[65]; encodeHex(nonce, sizeof(nonce), encoded); encodeHex(proof, sizeof(proof), encodedProof); mbedtls_platform_zeroize(nonce, sizeof(nonce)); mbedtls_platform_zeroize(proof, sizeof(proof)); // Format the challenge and its proof without retaining binary copies.
    char point[131]; encodeHex(settingsRemoteAuth.publicPoint(), 65, point); // Return a public identity for laptop pinning without exposing either secret.
    webServer.sendHeader("Cache-Control", "no-store"); sendJson(200, String("{\"nonce\":\"") + encoded + "\",\"proof\":\"" + encodedProof + "\",\"board_key\":\"" + point + "\"}"); // Bind fresh client and server nonces to this device.
    return true; // Report that a challenge was issued.
  }
  static bool authorized(const char *operation, const uint8_t *body, size_t length) { // Authenticate one specific bounded request from the same network peer.
    if (!webServerTaskHandle) { sendJson(503, "{\"error\":\"Private settings access is temporarily unavailable.\"}"); return false; } // Never read or write private files on the control-loop fallback.
    const uint32_t peer = uint32_t(webServer.client().remoteIP()); // Bind the request to its observed network peer.
    if (!peer || peer == 0xFFFFFFFFUL) { sendJson(403, "{\"error\":\"Private settings authentication failed.\"}"); return false; } // Refuse an unusable socket peer without guessing a router or tunnel prefix.
    if (!ensureKey()) { sendJson(503, "{\"error\":\"Private settings access is unavailable.\"}"); return false; } // Require an active, provisioned management identity.
    uint8_t nonce[16]{}, tag[32]{}; // Keep decoded authentication fields bounded.
    const bool decoded = decodeHex(webServer.header("X-Solstice-Settings-Nonce"), nonce, sizeof(nonce)) && decodeHex(webServer.header("X-Solstice-Settings-Tag"), tag, sizeof(tag)); // Require complete hexadecimal authentication fields.
    const bool ok = decoded && settingsRemoteAuth.verify(peer, nonce, tag, operation, body, length); // Check the one-use request tag and exact body.
    mbedtls_platform_zeroize(nonce, sizeof(nonce)); mbedtls_platform_zeroize(tag, sizeof(tag)); // Clear temporary authentication data.
    if (!ok) sendJson(403, "{\"error\":\"Private settings authentication failed.\"}"); // Avoid revealing which authentication check failed.
    return ok; // Only a valid request may access private settings.
  }
  static void initialMigration(const String &body) { // Migrate legacy settings only after a request authenticated with the management key.
    if (!authorized("initial-migrate", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; // Require the same one-use private request proof as later settings operations.
    if (!settingsStartupRecoveryHold) { sendJson(409, "{\"saved\":false,\"restart_required\":false,\"error\":\"Initial migration is only available during settings recovery.\"}"); return; } // Never expose the legacy loader as an ordinary settings fallback.
    if (settingsHasUnifiedGeneration()) { sendJson(409, "{\"saved\":false,\"restart_required\":false,\"error\":\"Settings already use the card generation.\"}"); return; } // Reject duplicate first migrations.
    bool expected = false; if (!initialMigrationBusy.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) { sendJson(409, "{\"pending\":true,\"error\":\"Settings migration is already running.\"}"); return; } // Reserve the only migration owner before starting work.
    initialMigrationError[0] = 0; initialMigrationStackFreeBytes.store(0, std::memory_order_release); initialMigrationState.store(static_cast<uint8_t>(InitialMigrationState::RUNNING), std::memory_order_release); // Clear the previous result while the web state lock is held.
    if (xTaskCreatePinnedToCoreWithCaps(initialMigrationTask, "settings-migrate", INITIAL_MIGRATION_STACK_BYTES, nullptr, 1, &initialMigrationTaskHandle, 0, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) { initialMigrationTaskHandle = nullptr; initialMigrationState.store(static_cast<uint8_t>(InitialMigrationState::FAILED), std::memory_order_release); initialMigrationBusy.store(false, std::memory_order_release); sendJson(503, "{\"pending\":false,\"error\":\"Not enough memory to start settings migration.\"}"); return; } // Allocate an internal stack or leave the existing connection available if memory is insufficient.
    sendJson(202, "{\"saved\":false,\"pending\":true}"); // Return promptly while the dedicated worker prepares and verifies the file.
  }
  static void initialMigrationStatus(const String &body) { // Report the signed worker status without returning private settings.
    if (!authorized("mig-status", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; // Require the same one-use key authentication as migration.
    const InitialMigrationState state = static_cast<InitialMigrationState>(initialMigrationState.load(std::memory_order_acquire)); const char *label = state == InitialMigrationState::RUNNING ? "running" : state == InitialMigrationState::SAVED ? "saved" : state == InitialMigrationState::FAILED ? "failed" : "idle"; // Translate the published worker state into a bounded result.
    sendJson(200, String("{\"state\":\"") + label + "\",\"pending\":" + (initialMigrationBusy.load(std::memory_order_acquire) ? "true" : "false") + ",\"stack_free_bytes\":" + initialMigrationStackFreeBytes.load(std::memory_order_acquire) + ",\"error\":\"" + jsonEscape(initialMigrationError) + "\"}"); // Read the error under the web task's existing state lock.
  }
  static void readFile() { // Stream the current committed settings document to an authenticated management client.
    if (!settingsHasUnifiedGeneration()) { sendJson(409, "{\"error\":\"No committed settings generation exists.\"}"); return; } // Never expose legacy state through the unified private-file endpoint.
    if (!authorized("read", nullptr, 0)) return; // Authenticate before loading any credential-bearing document.
    SettingsPsramAllocator allocator; JsonDocument document(&allocator); // Keep the private response document out of internal network memory.
    { WebResponseStateRelease release; if (!settingsJournal.copyCandidate(document) || !document["Generation"].is<uint32_t>() || document["Generation"].as<uint32_t>() != keyGeneration_ || settingsActiveGeneration() != keyGeneration_) { sendJson(503, "{\"error\":\"Saved settings changed. Try again.\"}"); return; } } // Copy only the applied generation authorized by the current key.
    if (!document["Settings"]["VPN profile"].is<JsonArrayConst>()) { sendJson(503, "{\"error\":\"Saved settings are unavailable.\"}"); return; } // Only a verified format-1 document can be exported.
    document["Settings"]["VPN profile"].as<JsonArray>().clear(); // Keep the on-card checksum as a concurrency token. Exclude old credentials from this private response.
    const size_t bytes = measureJsonPretty(document); if (!bytes || bytes > 262144U) { sendJson(503, "{\"error\":\"Saved settings are unavailable.\"}"); return; } // Bound the complete response before sending headers.
    WebResponseStateRelease release; // Never hold the control mutex while sending private settings over the network.
    webServer.sendHeader("Cache-Control", "no-store"); webServer.setContentLength(bytes); webServer.send(200, "application/json", ""); // Send an explicit bounded, non-cacheable response.
    Writer writer; const size_t written = serializeJsonPretty(document, writer); if (written != bytes || !writer.finish()) webServer.client().stop(); // Close incomplete transfers without claiming a complete file.
  }
  static void startUpload(const String &body) { // Reserve a bounded private upload after authenticating its metadata.
    if (body.length() > 256U) { sendJson(413, "{\"error\":\"Private settings request is too large.\"}"); return; } // Refuse oversized metadata with an explicit response.
    if (!authorized("upload-start", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; // Require an authenticated request.
    cJSON *object = parseObject(body); const char *const fields[] = {"size", "sha256"}; // Parse only a complete upload metadata object.
    const cJSON *size = object ? cJSON_GetObjectItemCaseSensitive(object, "size") : nullptr, *hash = object ? cJSON_GetObjectItemCaseSensitive(object, "sha256") : nullptr; // Select the required metadata.
    uint8_t digest[32]{}, token[16]{}; // Keep decoded metadata and the random session token bounded.
    const bool parsed = exactFields(object, fields, 2) && cJSON_IsNumber(size) && isfinite(size->valuedouble) && size->valuedouble >= 1 && size->valuedouble <= 262144 && floor(size->valuedouble) == size->valuedouble && cJSON_IsString(hash) && decodeHex(String(hash->valuestring), digest, sizeof(digest)); // Reject malformed, duplicate or out-of-range metadata.
    const bool started = parsed && settingsPrivateUpload.begin(uint32_t(webServer.client().remoteIP()), static_cast<size_t>(size->valuedouble), digest, token); // Reserve PSRAM only for a valid authenticated request.
    cJSON_Delete(object); mbedtls_platform_zeroize(digest, sizeof(digest)); // Release parsed metadata and clear the temporary hash.
    if (!started) { mbedtls_platform_zeroize(token, sizeof(token)); sendJson(parsed ? 409 : 400, "{\"error\":\"Private settings upload could not start.\"}"); return; } // Leave the committed settings untouched on failure.
    char encoded[33]; encodeHex(token, sizeof(token), encoded); mbedtls_platform_zeroize(token, sizeof(token)); // Return only the random transfer capability.
    webServer.sendHeader("Cache-Control", "no-store"); sendJson(200, String("{\"token\":\"") + encoded + "\",\"chunk_bytes\":512}"); // Report the bounded private upload chunk size.
  }
  static void uploadChunk(const String &body) { // Accept one authenticated ordered private settings chunk.
    if (body.length() > 1024U) { sendJson(413, "{\"error\":\"Private settings request is too large.\"}"); return; } // Refuse oversized chunks with an explicit response.
    if (!authorized("upload-chunk", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; // Require an authenticated request.
    cJSON *object = parseObject(body); const char *const fields[] = {"token", "offset", "data"}; // Parse one complete token, offset and encoded-byte object.
    const cJSON *tokenValue = object ? cJSON_GetObjectItemCaseSensitive(object, "token") : nullptr, *offset = object ? cJSON_GetObjectItemCaseSensitive(object, "offset") : nullptr, *data = object ? cJSON_GetObjectItemCaseSensitive(object, "data") : nullptr; // Select the required chunk fields.
    uint8_t token[16]{}, chunk[512]{}; size_t count = 0; // Keep decoded credentials and chunk bytes bounded.
    const bool parsed = exactFields(object, fields, 3) && cJSON_IsString(tokenValue) && decodeHex(String(tokenValue->valuestring), token, sizeof(token)) && cJSON_IsNumber(offset) && isfinite(offset->valuedouble) && offset->valuedouble >= 0 && offset->valuedouble <= 262144 && floor(offset->valuedouble) == offset->valuedouble && cJSON_IsString(data) && strlen(data->valuestring) <= 684 && mbedtls_base64_decode(chunk, sizeof(chunk), &count, reinterpret_cast<const uint8_t *>(data->valuestring), strlen(data->valuestring)) == 0 && count; // Reject invalid tokens, offsets and encoded bytes.
    const bool accepted = parsed && settingsPrivateUpload.append(uint32_t(webServer.client().remoteIP()), token, static_cast<size_t>(offset->valuedouble), chunk, count); // Add only the next chunk for the owning peer.
    if (cJSON_IsString(data)) mbedtls_platform_zeroize(data->valuestring, strlen(data->valuestring)); cJSON_Delete(object); mbedtls_platform_zeroize(token, sizeof(token)); mbedtls_platform_zeroize(chunk, sizeof(chunk)); // Clear the decoded and parsed private bytes.
    if (!accepted) { sendJson(parsed ? 409 : 400, "{\"error\":\"Private settings chunk was not accepted.\"}"); return; } // Never claim a settings save from an invalid chunk.
    sendJson(200, String("{\"received\":") + count + "}"); // Acknowledge only this bounded chunk.
  }
  static void abortUpload(const String &body) { // Erase an authenticated private upload without changing saved settings.
    if (body.length() > 128U) { sendJson(413, "{\"error\":\"Private settings request is too large.\"}"); return; } // Refuse oversized cancellation requests explicitly.
    if (!authorized("upload-abort", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return; // Require an authenticated request.
    cJSON *object = parseObject(body); const char *const fields[] = {"token"}; const cJSON *tokenValue = object ? cJSON_GetObjectItemCaseSensitive(object, "token") : nullptr; // Parse one complete session-token object.
    uint8_t token[16]{}; const bool parsed = exactFields(object, fields, 1) && cJSON_IsString(tokenValue) && decodeHex(String(tokenValue->valuestring), token, sizeof(token)); // Reject invalid or duplicate fields.
    const bool aborted = parsed && settingsPrivateUpload.abort(uint32_t(webServer.client().remoteIP()), token); // Clear only the owning peer's transfer.
    cJSON_Delete(object); mbedtls_platform_zeroize(token, sizeof(token)); // Release parsed data and clear the temporary token.
    if (!aborted) { sendJson(parsed ? 409 : 400, "{\"error\":\"Private settings upload could not be cancelled.\"}"); return; } // Preserve unrelated transfers and settings.
    sendJson(200, "{\"cancelled\":true}"); // Confirm that the temporary upload was erased.
  }
  static SettingsPrivatePayload *finishUpload(const String &body) { // Verify and transfer a complete upload to an isolated worker.
    if (body.length() > 128U) { sendJson(413, "{\"error\":\"Private settings request is too large.\"}"); return nullptr; } // Refuse oversized completion requests explicitly.
    if (!authorized("upload-finish", reinterpret_cast<const uint8_t *>(body.c_str()), body.length())) return nullptr; // Require an authenticated request.
    cJSON *object = parseObject(body); const char *const fields[] = {"token"}; const cJSON *tokenValue = object ? cJSON_GetObjectItemCaseSensitive(object, "token") : nullptr; // Parse the owning session token.
    uint8_t token[16]{}; const bool parsed = exactFields(object, fields, 1) && cJSON_IsString(tokenValue) && decodeHex(String(tokenValue->valuestring), token, sizeof(token)); // Reject invalid or duplicate fields.
    const uint32_t peer = uint32_t(webServer.client().remoteIP()); const bool verified = parsed && settingsPrivateUpload.finish(peer, token); // Require the complete matching upload hash.
    cJSON_Delete(object); // Release the small completion request.
    if (!verified) { mbedtls_platform_zeroize(token, sizeof(token)); sendJson(parsed ? 409 : 400, "{\"error\":\"Private settings upload is incomplete or invalid.\"}"); return nullptr; } // Leave the committed file untouched on failure.
    SettingsPrivatePayload *payload = SettingsPrivatePayload::create(); // Allocate a separate owner for the verified private document.
    if (!payload) { mbedtls_platform_zeroize(token, sizeof(token)); sendJson(503, "{\"error\":\"Not enough memory to validate settings.\"}"); return nullptr; } // Leave the upload available for a later retry.
    const bool transferred = settingsPrivateUpload.take(peer, token, *payload); mbedtls_platform_zeroize(token, sizeof(token)); // Transfer exclusive ownership and clear the temporary token.
    if (!transferred) { SettingsPrivatePayload::destroy(payload); sendJson(409, "{\"error\":\"Private settings upload is no longer available.\"}"); return nullptr; } // Refuse a stale or expired session.
    return payload; // The caller must validate and commit it before reporting a saved change.
  }
 private:
  static bool ensureKey() { // Use a cached device agreement independently of the settings and network files.
    WebResponseStateRelease release; // Release the control mutex before any key or storage work.
    if (!settingsRemoteAuth.initialize()) return false; // Keep all protected routes closed without a verified key.
    const uint32_t generation = settingsActiveGeneration(); // Zero denotes recovery or pre-migration, where authorized recovery remains possible.
    if (generation != keyGeneration_) { settingsRemoteAuth.expireChallenges(); keyGeneration_ = generation; } // Invalidate old requests after a settings commit.
    return true; // Individual operations still enforce generation, recovery, and transaction gates.
  }
  class Writer final : public Print { // Send small chunks without building a second large response buffer.
   public:
    ~Writer() override { mbedtls_platform_zeroize(buffer_, sizeof(buffer_)); } // Clear any remaining private settings bytes.
    size_t write(uint8_t value) override { return write(&value, 1); } // Route single-byte output through the bounded buffer.
    size_t write(const uint8_t *data, size_t size) override { // Buffer serialized bytes for the existing client connection.
      if (failed_ || (!data && size)) return 0; // Refuse invalid input or writes after a failed transfer.
      size_t offset = 0; while (offset < size) { const size_t available = sizeof(buffer_) - used_, remaining = size - offset, count = remaining < available ? remaining : available; memcpy(buffer_ + used_, data + offset, count); used_ += count; offset += count; if (used_ == sizeof(buffer_) && !flushChunk()) return offset - count; } // Send full bounded chunks and stop on a short write.
      return offset; // Report accepted bytes to the serializer.
    }
    bool finish() { return !failed_ && flushChunk(); } // Require the final partial chunk to reach the client.
   private:
    bool flushChunk() { // Write one bounded chunk without conflicting with Arduino Print::flush.
      if (!used_) return !failed_; // No pending data needs a write.
      const size_t sent = webServer.client().connected() ? webServer.client().write(buffer_, used_) : 0; // Write only while the requesting client remains connected.
      const bool ok = sent == used_; mbedtls_platform_zeroize(buffer_, used_); used_ = 0; if (!ok) failed_ = true; return ok; // Clear private bytes and retain short-write failure.
    }
    uint8_t buffer_[512]{}; size_t used_ = 0; bool failed_ = false; // Bound private response buffering.
  };
  static void encodeHex(const uint8_t *bytes, size_t size, char *out) { static const char digits[] = "0123456789abcdef"; for (size_t index = 0; index < size; ++index) { out[index * 2U] = digits[bytes[index] >> 4U]; out[index * 2U + 1U] = digits[bytes[index] & 15U]; } out[size * 2U] = 0; } // Encode a fixed-size nonce without logging it.
  static int hexDigit(char value) { if (value >= '0' && value <= '9') return value - '0'; if (value >= 'a' && value <= 'f') return value - 'a' + 10; if (value >= 'A' && value <= 'F') return value - 'A' + 10; return -1; } // Decode only hexadecimal input.
  static bool decodeHex(const String &text, uint8_t *out, size_t size) { if (text.length() != size * 2U) return false; for (size_t index = 0; index < size; ++index) { const int high = hexDigit(text[index * 2U]), low = hexDigit(text[index * 2U + 1U]); if (high < 0 || low < 0) return false; out[index] = static_cast<uint8_t>((high << 4) | low); } return true; } // Reject malformed or truncated authentication fields.
  static cJSON *parseObject(const String &body) { if (memchr(body.c_str(), 0, body.length())) return nullptr; return cJSON_ParseWithLengthOpts(body.c_str(), body.length() + 1U, nullptr, 1); } // Reject embedded NULs and trailing non-JSON content.
  static bool exactFields(const cJSON *object, const char *const *names, size_t count) { // Reject duplicate and unknown request properties.
    if (!cJSON_IsObject(object) || count > 8) return false; // Require a small JSON object with a bounded schema.
    unsigned seen = 0; for (const cJSON *field = object->child; field; field = field->next) { size_t index = 0; while (index < count && field->string && strcmp(field->string, names[index])) ++index; if (index == count || !field->string || (seen & (1U << index))) return false; seen |= 1U << index; } // Match each supplied field exactly once.
    return seen == (1U << count) - 1U; // Require every expected field.
  }
   static uint32_t keyGeneration_; // Remember which generation owns outstanding one-use challenges.
};
uint32_t SettingsPrivateHttp::keyGeneration_ = 0; // Start in the pre-activation generation.
static void initialMigrationTask(void *) { // Keep SD and settings conversion off the HTTP task's smaller stack.
  String error; const bool saved = migrateLegacySettingsToCard(error); // Run the complete checked legacy capture and card publication.
  initialMigrationStackFreeBytes.store(uxTaskGetStackHighWaterMark(nullptr), std::memory_order_release); // Record the worker's lowest remaining stack space in bytes.
  if (stateMutex && xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(250)) == pdTRUE) { strlcpy(initialMigrationError, error.c_str(), sizeof(initialMigrationError)); xSemaphoreGiveRecursive(stateMutex); } // Publish a bounded result under the same lock used by the web task.
  initialMigrationState.store(static_cast<uint8_t>(saved ? InitialMigrationState::SAVED : InitialMigrationState::FAILED), std::memory_order_release); // Expose success only after verified publication returns.
  if (saved) initialMigrationRestartAt.store(millis() + 5000UL, std::memory_order_release); // Leave time for the status response before restarting into the saved settings.
  initialMigrationCleanupReady.store(true, std::memory_order_release); vTaskSuspend(nullptr); // Let the web task safely delete this finished worker and its capability-allocated stack.
}
static SettingsPreparedUpload *settingsInterruptedUpload = nullptr; // Retain an unresolved staged edit and its recovery ownership.
static SettingsPreparedUpload *settingsNetworkTrialEdit = nullptr; static uint32_t settingsNetworkTrialStart = 0; static uint8_t settingsNetworkStep = 0; static bool settingsTrialWired = false, settingsTrialWifi = false; // Retain one complete file edit while its network paths are tested.
