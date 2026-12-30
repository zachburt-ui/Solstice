#pragma once
// Network events, hostname recovery and saved radio trial state.
static void stopMdnsResponder(const char *reason) { // Release a responder tied to a lost or unhealthy network interface.
  if (!mdnsStarted) return; // Leave the already-stopped responder state unchanged.
  MDNS.end(); // Release the responder before the next network path starts it again.
  mdnsStarted = false; // Make the stopped state visible to the cooperative service loop.
  nextMdnsHealthCheckMs = 0; // Force a fresh health gate after the next successful network connection.
  nextMdnsAnnounceMs = 0; // Force an immediate announcement after the next successful start.
  logEvent("warning", "mdns", String("HTTP discovery stopped: ") + reason); // Preserve the exact recovery reason in the event record.
}

static bool startMdnsResponder() { // Start the responder only after a measured network path is available.
  if (mdnsStarted) return true; // Do not create a second responder on a still-valid path.
  if (!wifiOnline && !ethernetOnline && !wifiHotspotOnline()) return false;
  mdnsStarted = MDNS.begin(SOLSTICE_HOSTNAME); // Register the fixed product hostname with the ESP32 responder.
  if (!mdnsStarted) { // Preserve a failed startup as an explicit diagnostic state.
    logEvent("warning", "mdns", "HTTP discovery start failed"); // Record the failed start without claiming hostname access.
    return false; // Let the bounded service loop retry the start later.
  }
  MDNS.addService("http", "tcp", 80); // Advertise the actual embedded HTTP listener to service-discovery clients.
  nextMdnsHealthCheckMs = millis() + 2000UL; // Give the responder a short interval before its first health read.
  nextMdnsAnnounceMs = 0; // Ask the service loop to send an IPv4 announcement immediately.
  Serial.printf("mDNS online: http://%s.local/\n", SOLSTICE_HOSTNAME); // Report the exact user-facing hostname.
  logEvent("info", "mdns", String("HTTP discovery online at ") + SOLSTICE_HOSTNAME + ".local"); // Preserve the measured startup event.
  return true; // Report that the responder and HTTP service registration completed.
}

static void serviceMdnsResponder() { // Keep mDNS healthy after startup and re-announce the current station address.
  if (!wifiOnline && !ethernetOnline && !wifiHotspotOnline()) {
    /* Preserve the working responder across brief Wi-Fi status churn. The
     * reference controller keeps the mDNS instance alive until its own health
     * check proves it unusable; tearing it down on one transient status sample
     * creates the discovery gap this path is meant to prevent. */
    return; // Do not probe or announce while every path is offline.
  }
  if (!mdnsStarted) { // Start the responder from the cooperative loop instead of an asynchronous network callback.
    startMdnsResponder(); // Use the single guarded startup path.
    return; // Let the next pass perform the first health and announcement actions.
  }
  const uint32_t now = millis(); // Capture one monotonic time value for both bounded gates.
  if (static_cast<int32_t>(now - nextMdnsHealthCheckMs) >= 0) { // Check the responder health at a bounded cadence.
    nextMdnsHealthCheckMs = now + 3000UL; // Schedule the next health read before touching the responder.
    char runtimeHost[64] = {}; // Hold the hostname that the running responder reports.
    const esp_err_t hostReadResult = mdns_hostname_get(runtimeHost); // Read the actual responder identity instead of assuming it.
    if (hostReadResult != ESP_OK || String(runtimeHost) != SOLSTICE_HOSTNAME) { // Recover from an unhealthy or stale responder identity.
      stopMdnsResponder("responder health check failed"); // Tear down the stale stack before rebuilding it.
      startMdnsResponder(); // Restore the fixed hostname and HTTP service through the guarded path.
      return; // Avoid announcing through the responder that just failed its health gate.
    }
  }
  if (wifiOnline && static_cast<int32_t>(now - nextMdnsAnnounceMs) >= 0) { // Refresh the IPv4 announcement for clients that joined the network late.
    esp_netif_t *stationInterface = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF"); // Select the actual Wi-Fi station interface.
    if (stationInterface) { // Only call the low-level announce hook when the interface is present.
      const esp_err_t announceResult = mdns_netif_action(stationInterface, MDNS_EVENT_ANNOUNCE_IP4); // Send the same explicit announcement used by the working controller.
      Serial.printf("MDNS_ANNOUNCE result=%d address=%s uptime_ms=%lu\n", static_cast<int>(announceResult), WiFi.localIP().toString().c_str(), static_cast<unsigned long>(now)); // Expose the real announcement attempt during correlated serial diagnosis.
      if (announceResult != ESP_OK) logEvent("warning", "mdns", String("IPv4 announcement failed: ") + static_cast<int>(announceResult)); // Record a real stack error without hiding it.
    } else { // Keep a missing interface handle visible rather than claiming multicast coverage.
      logEvent("warning", "mdns", "Wi-Fi station interface unavailable for IPv4 announcement"); // Record the missing interface evidence.
    }
    nextMdnsAnnounceMs = now + 15000UL; // Repeat periodically so a client that joined later can discover the board.
  }
}

bool mdnsResponderOnline() { // Expose the measured responder state to serial status and HTTP diagnostics.
  return mdnsStarted; // Return only the state maintained by the guarded responder lifecycle.
}

const char *wifiStatusText(wl_status_t status) {
  switch (status) { // Select the behavior for the current state or protocol value.
    case WL_IDLE_STATUS: return "idle"; // Handle this specific protocol or state value.
    case WL_NO_SSID_AVAIL: return "ssid_unavailable"; // Handle this specific protocol or state value.
    case WL_SCAN_COMPLETED: return "scan_complete"; // Handle this specific protocol or state value.
    case WL_CONNECTED: return "connected"; // Handle this specific protocol or state value.
    case WL_CONNECT_FAILED: return "connect_failed"; // Handle this specific protocol or state value.
    case WL_CONNECTION_LOST: return "connection_lost"; // Handle this specific protocol or state value.
    case WL_DISCONNECTED: return "disconnected"; // Handle this specific protocol or state value.
    default: return "unknown"; // Handle a value that has no dedicated case.
  }
}

bool wifiStationPaused() { // Report only explicit hotspot pause so existing hotspot callers retain their original meaning.
  return savedHotspot.enabled || (hotspotApplyMs && pendingHotspot.enabled && // Keep a pending hotspot role from starting station work early.
      static_cast<int32_t>(millis() - hotspotApplyMs) >= 0); // Wired cutover idling is reported separately by wifiStationIdleReason.
}

const char *wifiStationIdleReason() { // Expose the current station-idle reason without changing hotspot-only pause semantics.
  if (savedHotspot.enabled || (hotspotApplyMs && pendingHotspot.enabled && static_cast<int32_t>(millis() - hotspotApplyMs) >= 0)) return "hotspot"; // Identify an explicit access-point role.
  if (ethernetStationIdle) return "wired_gateway"; // Identify fresh wired gateway ownership.
  return ""; // Report no station-idle reason while station service is allowed.
}

static uint32_t wifiRetryDelayMs() {
  size_t index = wifiFailureStreak ? wifiFailureStreak - 1 : 0;
  if (index >= WIFI_RETRY_BACKOFF_MS.size()) index = WIFI_RETRY_BACKOFF_MS.size() - 1;
  return WIFI_RETRY_BACKOFF_MS[index];
}

static void startWifiAttempt(const char *origin) {
  if (ethernetStationIdle || wifiStationPaused() || (WiFi.getMode() & WIFI_MODE_AP)) return; // Keep a queued retry from waking the station during wired operation.
  ++wifiDiagnostics.attemptCount; // Advance this counter for the next item or sample.
  wifiDiagnostics.lastAttemptMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
  wifiDiagnostics.lastTransitionMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
  logEvent("info", "wifi", String("Connection attempt ") + wifiDiagnostics.attemptCount + " started by " + origin); // Record this event so it can be inspected later.
  WiFi.begin(controllerConfig.wifiSsid, controllerConfig.wifiPassword); // Join the owner's fixed network using the private saved credentials.
  nextWifiRetryMs = millis() + wifiRetryDelayMs(); // Use elapsed milliseconds since boot to track timing without waiting.
}

bool wifiConfigurationChangePending() { return wifiProfileTrial; }

bool stageWifiConfigurationChange(const ControllerConfiguration &previous) {
  if (wifiProfileTrial || ethernetConfigurationChangePending() || hotspotConfigurationChangePending() ||
      otaDiagnostics.updateActive || (!previous.wifiSsid[0] && !savedHotspot.enabled)) return false;
  // Journal both credentials before marking the trial. A reset during any later save recovers these values.
  if (!preferences.begin(SETTINGS_NAMESPACE, false)) return false;
  const bool savedSsid = preferences.putString("wifi_prev_ssid", previous.wifiSsid) == strlen(previous.wifiSsid);
  const bool savedPassword = preferences.putString("wifi_prev_pass", previous.wifiPassword) == strlen(previous.wifiPassword);
  const bool verified = preferences.getString("wifi_prev_ssid", "") == previous.wifiSsid && preferences.getString("wifi_prev_pass", "") == previous.wifiPassword;
  const bool journaled = savedSsid && savedPassword && verified && preferences.putBool("wifi_trial", true) == 1;
  preferences.end();
  if (!journaled) return false;
  strlcpy(wifiPreviousSsid, previous.wifiSsid, sizeof(wifiPreviousSsid));
  strlcpy(wifiPreviousPassword, previous.wifiPassword, sizeof(wifiPreviousPassword));
  wifiProfileTrial = true; wifiProfileTrialStartedMs = 0;
  strlcpy(wifiDiagnostics.profileChange, "scheduled", sizeof(wifiDiagnostics.profileChange));
  return true;
}

static bool clearWifiProfileTrialJournal() {
  if (!preferences.begin(SETTINGS_NAMESPACE, false)) return false;
  const bool cleared = preferences.putBool("wifi_trial", false) == 1 && !preferences.getBool("wifi_trial", true);
  preferences.end();
  return cleared;
}

bool requestWifiConfigurationApply() {
  if (savedHotspot.enabled) {
    if (!clearWifiProfileTrialJournal()) {
      restoreWifiConfigurationAfterSaveFailure();
      return false;
    }
    wifiProfileTrial = false;
    strlcpy(wifiDiagnostics.profileChange, "saved-for-station", sizeof(wifiDiagnostics.profileChange));
    return true;
  }
  wifiConfigurationApplyMs = millis() + 1500UL;
  logEvent("info", "wifi", "Trying new Wi-Fi settings; previous profile retained for recovery");
  return true;
}

static bool persistCommissioningWifiProfile() {
  if (!preferences.begin(SETTINGS_NAMESPACE, false)) return false;
  const bool ssidSaved = preferences.putString("wifi_ssid", controllerConfig.wifiSsid) == strlen(controllerConfig.wifiSsid) &&
      preferences.isKey("wifi_ssid") && preferences.getString("wifi_ssid", "") == controllerConfig.wifiSsid;
  const bool passwordSaved = preferences.putString("wifi_password", controllerConfig.wifiPassword) == strlen(controllerConfig.wifiPassword) &&
      preferences.isKey("wifi_password") && preferences.getString("wifi_password", "") == controllerConfig.wifiPassword;
  const bool revisionSaved = preferences.putUShort("wifi_rev", WIFI_COMMISSIONING_PROFILE_REVISION) == sizeof(uint16_t);
  preferences.end();
  return ssidSaved && passwordSaved && revisionSaved;
}

static void stopWifiHotspot(); // Reuse the hotspot owner while changing the wireless profile.
class WifiProfileJournal { public: // Keep the enrolled phone uplink independent of a full NVS partition and Arduino function prototype generation.
struct Profile { HotspotProfile ap{}; char name[sizeof(controllerConfig.wifiSsid)]{},password[sizeof(controllerConfig.wifiPassword)]{}; }; // Retain the original hotspot and station credentials for rollback.
enum Stage : uint32_t { Stable=0, Pending=1, Trying=2 }; // Only Stable represents a confirmed installation.
struct Record { uint32_t magic=0,checksum=0,sequence=0,stage=0; Profile previous{},requested{}; }; // The most recent valid sequence wins across two alternating files.
static Record current; static unsigned bank; static bool loaded,trial; static uint32_t started,nextCheck; // The existing network owner serializes edits and service.
static Profile unifiedPrevious, unifiedRequested; static uint32_t unifiedApplyAt, unifiedReadySince; static std::atomic<bool> unifiedSavePending; // Keep one live trial until its settings file is saved.
static bool ownsRadio() { return settingsHasUnifiedGeneration() || (sdCardOnline && loaded && current.sequence); } // Treat an activated unified network profile as the radio owner without requiring legacy card files.
static uint32_t checksum(const Record &r) { // Cover the transition and both complete profiles, excluding trailing compiler padding.
  const auto *bytes=reinterpret_cast<const uint8_t *>(&r); uint32_t value=2166136261U; // Use the same bounded integrity scheme as configuration backups.
  for (size_t i=offsetof(Record,sequence);i<offsetof(Record,requested)+sizeof(Profile);++i) value=(value^bytes[i])*16777619U; // A partial write cannot supersede a valid bank.
  return value; // The checksum also covers the generation and trial state.
}
static bool validProfile(const Profile &p) { return validHotspotProfile(p.ap) && strnlen(p.name,sizeof(p.name))<sizeof(p.name) && strnlen(p.password,sizeof(p.password))<sizeof(p.password) && (p.ap.enabled || p.name[0]); } // Reject unterminated strings or an unusable station profile.
static bool valid(const Record &r) { return r.magic==0x53565731 && r.sequence && r.stage<=Trying && r.checksum==checksum(r) && validProfile(r.previous) && validProfile(r.requested); } // Only accept a complete known format.
static bool readStableForMigration(Profile &profile, bool &present) { // Read the actual committed card profile before copying legacy settings.
  present = false; // Distinguish an uncommissioned card from an unavailable or invalid journal.
  struct PrivateBanks { Record first{}, second{}; ~PrivateBanks() { mbedtls_platform_zeroize(this, sizeof(*this)); } } banks; // Erase both temporary credential records on every return.
  int first = 0, second = 0, presence = -1; // Preserve the status of both records and their presence.
  if (!inspectWifiJournalForMigration(&banks.first, &banks.second, sizeof(banks.first), first, second, presence)) return false; // Read a consistent journal snapshot or report unavailable storage.
  if (!first && !second) return !(presence & 6); // Inspect the legacy profile only when neither private bank exists.
  const bool firstValid = first == 1 && valid(banks.first), secondValid = second == 1 && valid(banks.second); // Accept only fully checked records.
  if (!firstValid && !secondValid) return false; // Never migrate stale NVS credentials over an invalid card journal.
  const Record &current = secondValid && (!firstValid || int32_t(banks.second.sequence - banks.first.sequence) > 0) ? banks.second : banks.first; // Use the same generation ordering as the live network service.
  if (current.stage != Stable) return false; // Let an in-progress network trial finish before taking a migration snapshot.
  profile = current.requested; present = true; // Return the confirmed credentials and radio role as one profile.
  return true; // The caller owns the copied profile and must clear it after use.
}
static Profile capture() { Profile p{}; p.ap=savedHotspot; strlcpy(p.name,controllerConfig.wifiSsid,sizeof(p.name)); strlcpy(p.password,controllerConfig.wifiPassword,sizeof(p.password)); return p; } // Start the first card transaction with the user's current settings.
static bool commit(Stage stage,const Profile &previous,const Profile &requested) { // Write into the inactive bank before switching the in-memory selection.
  Record r{}; r.magic=0x53565731; r.sequence=current.sequence+1U; if (!r.sequence) r.sequence=1; r.stage=stage; r.previous=previous; r.requested=requested; r.checksum=checksum(r); // Build the entire next generation locally.
  if (!valid(r) || !writeWifiProfileBank(bank^1U,&r,sizeof(r))) return false; // An interrupted write leaves the current bank available on reboot.
  current=r; bank^=1U; return true; // The other bank is reusable only after exact readback.
}
static void apply(const Profile &p) { // Apply on the network owner after startup storage becomes available.
  savedHotspot=p.ap; pendingHotspot=p.ap; strlcpy(controllerConfig.wifiSsid,p.name,sizeof(controllerConfig.wifiSsid)); strlcpy(controllerConfig.wifiPassword,p.password,sizeof(controllerConfig.wifiPassword)); // Restore both radio identities together.
  nextWifiRetryMs=0; nextHotspotRetryMs=0; // Re-evaluate the new role immediately.
  if (!p.ap.enabled) { if (WiFi.getMode()&WIFI_MODE_AP) WiFi.mode(WIFI_MODE_STA); stationModeNeedsConnection=true; } // Start exclusively as a station using the selected phone.
}
static bool save(const Profile &p,bool check,String &error) { // An active client needs a trial before new credentials can replace its management path.
  if (settingsHasUnifiedGeneration()) { if (trial || unifiedApplyAt || unifiedSavePending.load(std::memory_order_acquire)) { error = "Wi-Fi settings are busy."; return false; } unifiedPrevious = capture(); unifiedRequested = p; trial = true; started = 0; unifiedReadySince = 0; unifiedApplyAt = millis() + 1500UL; hotspotProfileChange = "scheduled"; strlcpy(wifiDiagnostics.profileChange, "scheduled", sizeof(wifiDiagnostics.profileChange)); return true; } // Trial the new profile while the previous card file remains intact.
  if (!loaded || trial || hotspotRestartAtMs) { error="Wi-Fi settings are busy."; return false; } // Prevent overlapping transactions.
  Profile old=capture(); if (!commit(check?Pending:Stable,old,p)) { error="Could not verify Wi-Fi settings on the memory card."; return false; } // The old profile always survives failure.
  if (check) { hotspotProfileChange="restarting"; hotspotRestartAtMs=millis()+1500U; } else apply(p); // Respond before restarting and leave a running hotspot intact for a credential-only edit.
  return true; // Confirm the exact requested bytes are on the card.
}
static bool credentials(const char *name,const char *pass,String &error) { Profile p=capture(); if (*name) strlcpy(p.name,name,sizeof(p.name)); if (*pass) strlcpy(p.password,pass,sizeof(p.password)); return save(p,!p.ap.enabled,error); } // A hotspot can safely stage the phone credentials without going offline.
static bool mode(const HotspotProfile &requested,String &error) { Profile p=capture(); p.ap=requested; return save(p,true,error); } // Keep radio mode and rollback off the full configuration partition.
static void service(uint32_t now) { // Run before the ordinary radio service, using the existing shared card guard for all I/O.
  if (settingsStartupRecoveryHold) return; // Keep the boot-selected management profile and skip every pending radio trial while controls are held.
  if (settingsHasUnifiedGeneration()) { // Service the requested wireless profile without using old card banks.
    if (trial && unifiedApplyAt && static_cast<int32_t>(now - unifiedApplyAt) >= 0) { unifiedApplyAt = 0; stopWifiHotspot(); WiFi.disconnect(false, false); wifiOnline = false; apply(unifiedRequested); started = now; hotspotProfileChange = "checking"; } // Start after the request response can leave.
    if (trial && started) { const bool ready = unifiedRequested.ap.enabled ? wifiHotspotOnline() : (wifiOnline && WiFi.STA.hasIP() && WiFi.SSID() == unifiedRequested.name); if (ready && !unifiedReadySince) unifiedReadySince = now; if (!ready) unifiedReadySince = 0; if (ready && now - unifiedReadySince >= 3000UL) { trial = false; started = 0; hotspotProfileChange = "saving"; if (externalNetworkTrial.load() == 1) externalNetworkTrial.store(2); else unifiedSavePending.store(true, std::memory_order_release); } else if (now - started >= 45000UL) { trial = false; started = 0; stopWifiHotspot(); WiFi.disconnect(false, false); wifiOnline = false; apply(unifiedPrevious); hotspotProfileChange = "restored"; strlcpy(wifiDiagnostics.profileChange, "previous-network-restored", sizeof(wifiDiagnostics.profileChange)); if (externalNetworkTrial.load() == 1) externalNetworkTrial.store(3); } } // Report the trial to a full-file coordinator or save it directly after continuous readiness.
    return; // Never replay an older card-bank profile after unified settings become active.
  }
  if (!sdCardOnline) { loaded=false; return; } // Allow a newly mounted card to be read independently.
  if (!loaded) { // A busy card is retried without changing the current network.
    if (int32_t(now-nextCheck)<0) return; nextCheck=now+1000U; // Do not poll a busy card continuously.
    Record a{},b{}; const int first=readWifiProfileBank(0,&a,sizeof(a)),second=readWifiProfileBank(1,&b,sizeof(b)); // Read both generations before choosing either.
    if (first<0 || second<0) return; loaded=true; current={}; bank=1; trial=false; // A completed read can distinguish an uncommissioned card from a valid journal.
    const bool av=first==1 && valid(a),bv=second==1 && valid(b); if (!av && !bv) return; // Preserve normal NVS settings when no card profile exists.
    bank=bv && (!av || int32_t(b.sequence-a.sequence)>0)?1U:0U; current=bank?b:a; // Handle sequence rollover while selecting the latest valid bank.
    if (current.stage==Stable) { apply(current.requested); return; } // Restore a previously confirmed profile without writing during startup.
    Profile old=current.previous,wanted=current.requested; // Keep rollback data alive across a bank commit.
    if (current.stage==Pending && commit(Trying,old,wanted)) { trial=true; started=now; apply(wanted); hotspotProfileChange="checking"; return; } // Mark an attempt before touching its radio settings.
    commit(Stable,old,old); apply(old); hotspotProfileChange="restored"; return; // A reset during a trial returns to the previously working network.
  }
  if (!trial) return; // A stable card incurs no storage or network polling overhead.
  const bool ready=current.requested.ap.enabled?wifiHotspotOnline():(wifiOnline && WiFi.STA.hasIP() && WiFi.SSID()==current.requested.name); // Ethernet cannot confirm a phone join.
  if (!ready && now-started<45000U) return; // Give association and DHCP the full normal trial window.
  Profile old=current.previous,wanted=current.requested; trial=false;
  if (ready && commit(Stable,wanted,wanted)) { hotspotProfileChange="saved"; return; } // Durably confirm the real requested network.
  commit(Stable,old,old); apply(old); hotspotProfileChange="restoring"; hotspotRestartAtMs=now+1500U; // Restore access after missing service or a failed confirmation write.
}
};
WifiProfileJournal::Record WifiProfileJournal::current{}; unsigned WifiProfileJournal::bank=1; // Bind only confirmed card data to the active generation.
bool WifiProfileJournal::loaded=false,WifiProfileJournal::trial=false; uint32_t WifiProfileJournal::started=0,WifiProfileJournal::nextCheck=0; // Start each boot with no selected journal or running trial.
WifiProfileJournal::Profile WifiProfileJournal::unifiedPrevious{}, WifiProfileJournal::unifiedRequested{}; uint32_t WifiProfileJournal::unifiedApplyAt = 0, WifiProfileJournal::unifiedReadySince = 0; std::atomic<bool> WifiProfileJournal::unifiedSavePending{false}; // Keep unified trial state independent of old profile banks.
void serviceUnifiedWifiSave() { // Publish a confirmed Wi-Fi trial from the web task.
  static bool completed = false, saved = false; // Keep one result while the control boundary is busy.
  static uint8_t attempts = 0; static uint32_t retryAt = 0; // Bound retries for transient save contention without blocking the web task.
  if (!WifiProfileJournal::unifiedSavePending.load(std::memory_order_acquire)) return; // Wait for the radio owner to confirm the requested profile.
  if (!completed && retryAt && static_cast<int32_t>(millis() - retryAt) < 0) return; // Keep the confirmed radio connection while a bounded retry is scheduled.
  if (!completed) { String error; ++attempts; saved = saveCurrentSettingsToCard(error, true); const bool busy = error == "Control state is busy. Try again." || error == "Another settings save is in progress."; if (!saved && busy && attempts < 3) { retryAt = millis() + 1000UL; return; } completed = true; if (!saved) logEvent("warning", "wifi", String("Wi-Fi settings save failed: ") + (error.length() ? error.substring(0, 160) : "No reason reported")); } // Retry only explicit pre-commit contention and retain other failure reasons.
  if (!stateMutex || xSemaphoreTakeRecursive(stateMutex, pdMS_TO_TICKS(25)) != pdTRUE) return; // Update the radio result under the control boundary.
  if (saved) { hotspotProfileChange = "saved"; strlcpy(wifiDiagnostics.profileChange, "connected", sizeof(wifiDiagnostics.profileChange)); } else { stopWifiHotspot(); WiFi.disconnect(false, false); wifiOnline = false; WifiProfileJournal::apply(WifiProfileJournal::unifiedPrevious); hotspotProfileChange = "restored"; strlcpy(wifiDiagnostics.profileChange, "previous-network-restored", sizeof(wifiDiagnostics.profileChange)); } // Report the confirmed save or restore the previous radio profile.
  completed = false; attempts = 0; retryAt = 0; WifiProfileJournal::unifiedSavePending.store(false, std::memory_order_release); xSemaphoreGiveRecursive(stateMutex); // Reset retry state after reporting the final result.
}
bool settingsNetworkSavePending() { return ethernetCardSavePending.load(std::memory_order_acquire) || WifiProfileJournal::unifiedSavePending.load(std::memory_order_acquire) || externalNetworkTrial.load(std::memory_order_acquire) != 0; } // Keep unrelated settings changes out of a pending network trial or save.
bool saveStationCredentials(const char *ssid,const char *password,String &error) { // Commit only the station settings and their existing recovery journal.
  if (settingsHasUnifiedGeneration()) return WifiProfileJournal::credentials(ssid,password,error); // Use the active card settings path for station credentials.
  if (!stageWifiConfigurationChange(controllerConfig)) { error="Could not retain the previous Wi-Fi settings."; return false; } // Keep the active profile intact when storage cannot protect it.
  if (*ssid) strlcpy(controllerConfig.wifiSsid,ssid,sizeof(controllerConfig.wifiSsid)); // A blank form field preserves the current network.
  if (*password) strlcpy(controllerConfig.wifiPassword,password,sizeof(controllerConfig.wifiPassword)); // A blank password preserves the saved credential.
  if (!persistCommissioningWifiProfile()) { restoreWifiConfigurationAfterSaveFailure(); error="Could not verify the new Wi-Fi settings in storage."; return false; } // Read back the station's own keys before accepting the edit.
  if (!requestWifiConfigurationApply()) { error="Could not confirm the saved Wi-Fi settings."; return false; } // Confirm while hosting or schedule a bounded trial in station mode.
  return true; // Charger, registry and other subsystem saves are independent of this transaction.
}

void restoreWifiConfigurationAfterSaveFailure() {
  strlcpy(controllerConfig.wifiSsid, wifiPreviousSsid, sizeof(controllerConfig.wifiSsid));
  strlcpy(controllerConfig.wifiPassword, wifiPreviousPassword, sizeof(controllerConfig.wifiPassword));
  if (persistCommissioningWifiProfile()) clearWifiProfileTrialJournal();
  wifiProfileTrial = false;
  strlcpy(wifiDiagnostics.profileChange, "previous-network-restored", sizeof(wifiDiagnostics.profileChange));
}

static void networkEvent(arduino_event_id_t event, arduino_event_info_t info) {
  if (event == ARDUINO_EVENT_WIFI_AP_START || event == ARDUINO_EVENT_WIFI_AP_STOP || event == ARDUINO_EVENT_WIFI_AP_STACONNECTED ||
      event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED || event == ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED) {
    const uint32_t now = millis();
    portENTER_CRITICAL(&hotspotRadioEventsMux);
    if (event == ARDUINO_EVENT_WIFI_AP_START) {
      ++hotspotRadioEvents.starts;
      hotspotRadioEvents.lastStartMs = now;
    } else if (event == ARDUINO_EVENT_WIFI_AP_STOP) {
      ++hotspotRadioEvents.stops;
      hotspotRadioEvents.lastStopMs = now;
    } else if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
      ++hotspotRadioEvents.clientJoins;
      hotspotRadioEvents.lastClientJoinMs = now;
    } else if (event == ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED) {
      ++hotspotRadioEvents.leasesIssued;
      hotspotRadioEvents.lastLeaseMs = now;
    } else {
      ++hotspotRadioEvents.clientDisconnects;
      hotspotRadioEvents.lastClientDisconnectMs = now;
      hotspotRadioEvents.lastClientDisconnectCode = info.wifi_ap_stadisconnected.reason;
    }
    portEXIT_CRITICAL(&hotspotRadioEventsMux);
  } else if (event == ARDUINO_EVENT_ETH_START) { // Start the W5500 network interface lifecycle.
    advanceMorningstarEpoch(morningstarNetworkEpochValue); // Invalidate future reads when the Ethernet interface starts before any queue delivery.
    ETH.setHostname(SOLSTICE_HOSTNAME); // Keep the board hostname consistent on Ethernet and Wi-Fi.
  } else if (event == ARDUINO_EVENT_WIFI_STA_START || event == ARDUINO_EVENT_WIFI_STA_CONNECTED) { // Record station lifecycle and link association changes without adding queue work.
    advanceMorningstarEpoch(morningstarNetworkEpochValue); // Invalidate future reads immediately for station start or association changes.
  } else {
    switch (event) {
      case ARDUINO_EVENT_ETH_CONNECTED: case ARDUINO_EVENT_ETH_GOT_IP:
      case ARDUINO_EVENT_ETH_LOST_IP: case ARDUINO_EVENT_ETH_DISCONNECTED: case ARDUINO_EVENT_ETH_STOP:
      case ARDUINO_EVENT_WIFI_SCAN_DONE: case ARDUINO_EVENT_WIFI_STA_GOT_IP: case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      case ARDUINO_EVENT_WIFI_STA_LOST_IP: case ARDUINO_EVENT_WIFI_STA_STOP: break;
      default: return;
    }
    if (event == ARDUINO_EVENT_ETH_CONNECTED || event == ARDUINO_EVENT_ETH_GOT_IP || event == ARDUINO_EVENT_ETH_LOST_IP || event == ARDUINO_EVENT_ETH_DISCONNECTED || event == ARDUINO_EVENT_ETH_STOP || event == ARDUINO_EVENT_WIFI_STA_GOT_IP || event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED || event == ARDUINO_EVENT_WIFI_STA_LOST_IP || event == ARDUINO_EVENT_WIFI_STA_STOP) advanceMorningstarEpoch(morningstarNetworkEpochValue); // Invalidate future network reads before queue delivery can be delayed or dropped.
    uint16_t reason = 0;
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) reason = info.wifi_sta_disconnected.reason;
    if (event == ARDUINO_EVENT_WIFI_SCAN_DONE) reason = info.wifi_scan_done.status;
    PendingNetworkEvent pending{event, reason, {0,0}}; // Other network events carry no lease information.
    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) { // Read DHCP's result before a delayed consumer or Ethernet update can replace the global SDK slots.
      for (unsigned slot=0;slot<2;++slot) pending.dns[slot]=uint32_t(WiFi.STA.dnsIP(slot)); // Preserve both resolvers when the phone supplies them.
    }
    if (xQueueSend(networkEventQueue, &pending, 0) != pdTRUE) {
      portENTER_CRITICAL(&hotspotRadioEventsMux);
      ++networkEventsDropped;
      portEXIT_CRITICAL(&hotspotRadioEventsMux);
    }
  }
}

static void applyNetworkEvent(arduino_event_id_t event, uint16_t disconnectReason) {
  if (event == ARDUINO_EVENT_WIFI_SCAN_DONE) {
    if (hotspotSurveyDeadline) hotspotSurveyStatus = disconnectReason;
    return;
  }
  if (event == ARDUINO_EVENT_ETH_CONNECTED) { // Record a physical Ethernet link.
    logEvent("info", "ethernet", "W5500 link connected"); // Record the physical link transition.
  } else if (event == ARDUINO_EVENT_ETH_GOT_IP) { // Record usable Ethernet addressing.
    ethernetOnline = true; // Update Ethernet authority for routing and UI.
    Serial.printf("Ethernet online: %s\n", ETH.localIP().toString().c_str());
    logEvent("info", "ethernet", String("W5500 address ") + ETH.localIP().toString()); // Record the assigned Ethernet address.
  } else if (event == ARDUINO_EVENT_ETH_LOST_IP || event == ARDUINO_EVENT_ETH_DISCONNECTED || event == ARDUINO_EVENT_ETH_STOP) { // Record loss of Ethernet service.
    ethernetOnline = false; // Invalidate Ethernet routing without affecting Wi-Fi.
    logEvent("warning", "ethernet", "W5500 network path unavailable"); // Record the network loss.
  } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
    if (wifiStationPaused()) return;
    wifiOnline = true;
    wifiFailureStreak = 0;
    nextWifiRetryMs = 0;
    wifiDiagnostics.lastGotIpMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    wifiDiagnostics.lastTransitionMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    Serial.printf("Wi-Fi online: %s\n", WiFi.localIP().toString().c_str());
    logEvent("info", "wifi", String("Wi-Fi connected to ") + controllerConfig.wifiSsid); // Record this event so it can be inspected later.
  } else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    stationLeaseDns[0]=stationLeaseDns[1]=0; // Discard resolvers from a departed station network.
    wifiOnline = false;
    if (wifiStationPaused()) return;
    ++wifiDiagnostics.disconnectCount; // Advance this counter for the next item or sample.
    wifiDiagnostics.lastTransitionMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    wifiDiagnostics.lastDisconnectReason = disconnectReason;
    strlcpy(wifiDiagnostics.lastDisconnectReasonName, // Copy or format text while respecting the destination buffer size.
            WiFi.disconnectReasonName(static_cast<wifi_err_reason_t>(disconnectReason)),
            sizeof(wifiDiagnostics.lastDisconnectReasonName)); // Sizeof.
    if (wifiFailureStreak < UINT8_MAX) ++wifiFailureStreak;
    nextWifiRetryMs = millis() + wifiRetryDelayMs(); // Use elapsed milliseconds since boot to track timing without waiting.
    logEvent("warning", "wifi", String("Disconnected: ") + wifiDiagnostics.lastDisconnectReasonName + // Record this event so it can be inspected later.
             " (code " + wifiDiagnostics.lastDisconnectReason + ")"); // Continue assembling this response or message without changing device outputs.
  } else if (event == ARDUINO_EVENT_WIFI_STA_LOST_IP || event == ARDUINO_EVENT_WIFI_STA_STOP) {
    stationLeaseDns[0]=stationLeaseDns[1]=0; // A later lease supplies its own resolver addresses.
    wifiOnline = false;
    if (wifiStationPaused()) return;
    wifiDiagnostics.lastTransitionMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    nextWifiRetryMs = millis() + wifiRetryDelayMs(); // Use elapsed milliseconds since boot to track timing without waiting.
  }
}
