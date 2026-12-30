#pragma once
// Reporting-day rollover, recovery, measured totals and checkpoints.
static bool validDailyCheckpoint(const std::vector<uint8_t> &bytes) {
  if (bytes.size() < 16 || bytes.size() > 32768) return false;
  uint32_t header[4];
  memcpy(header, bytes.data(), sizeof(header));
  return header[0] == 0x53440101 && header[1] == sizeof(DailyAccumulator) &&
      (bytes.size() - sizeof(header)) % sizeof(DailyAccumulator) == 0 &&
      reportingDayStart(header[2]) == header[2];
}

static bool readDailyCheckpointFile(const char *path, std::vector<uint8_t> &bytes) {
  File file = solsticeLogStorage.openCheckpoint(path, FILE_READ);
  if (!file) return false;
  const size_t length = file.size();
  if (length < 16 || length > 32768) { file.close(); return false; }
  bytes.resize(length);
  const bool complete = file.read(bytes.data(), length) == length;
  file.close();
  return complete && validDailyCheckpoint(bytes);
}


static int dailyCardBank = -1; // Select the bank whose bytes were last verified.
static uint32_t dailyCardGeneration = 0, dailyRecoveredThrough = 0; // Track snapshot order and the imported historical prefix.
static bool dailyStorageReady = false, dailyBootStartedEmpty = false; // Neither unreadable storage nor a previous durable day is a fresh start.
static uint32_t dailyRestoreRetryMs = 0; // Limit card recovery attempts after late mounting or a read failure.
static const char *dailyBankPath(int bank) { return bank ? "/private/Daily Energy B.bin" : "/private/Daily Energy A.bin"; } // Alternate files so power loss leaves the previous record intact.
static constexpr size_t dailyFooterBytes = 40; // Two metadata words and a SHA-256 over the entire preceding record.

static int readDailyCardBank(int bank, std::vector<uint8_t> &bytes, uint32_t &generation, uint32_t &through) { // Distinguish absent, malformed and temporarily unreadable files.
  const char *path = dailyBankPath(bank); // Check only this bank in the private SD directory.
  if (!SD_MMC.exists(path)) return 0; // No committed or partial record at this path.
  File file = SD_MMC.open(path, FILE_READ); if (!file) return -2; // A present but inaccessible file may be newer.
  const size_t n = file.size(); if (n < 16 + dailyFooterBytes || n > 32768 + dailyFooterBytes) return -1; // Reject torn or unexpectedly large records.
  bytes.resize(n); if (file.read(bytes.data(), n) != n) return -2; // Retry an incomplete read before choosing a bank.
  uint8_t digest[32]; if (mbedtls_sha256(bytes.data(), n - sizeof(digest), digest, 0) || memcmp(digest, bytes.data() + n - sizeof(digest), sizeof(digest))) return -1; // Validate counters, sequence and recovery marker together.
  memcpy(&generation, bytes.data() + n - dailyFooterBytes, 4); memcpy(&through, bytes.data() + n - dailyFooterBytes + 4, 4); // Decode metadata without unaligned reads.
  bytes.resize(n - dailyFooterBytes); return generation && validDailyCheckpoint(bytes) ? 1 : -1; // Return only the original accumulator payload to its decoder.
}

static const char *writeDailyBank(const std::vector<uint8_t> &payload, uint32_t through, int target, uint32_t next) { // Write a sealed day to its reserved inactive bank; caller owns storage.
  if (!sdCardOnline || cardMaintenanceBlocksWrites()) return "card_unavailable"; // Keep the preceding committed bank when storage is unavailable.
  if (!next || !validDailyCheckpoint(payload)) return "invalid_record"; // Reject invalid bytes or a wrapped sequence before opening a file.
  std::vector<uint8_t> bytes(payload); const size_t n=bytes.size(); bytes.resize(n+dailyFooterBytes); // Store the established accumulator format plus integrity metadata.
  memcpy(bytes.data()+n,&next,4); memcpy(bytes.data()+n+4,&through,4); // Include ordering and one-time recovery in the digest.
  uint8_t digest[32]; if(mbedtls_sha256(bytes.data(),n+8,digest,0)) return "checksum"; memcpy(bytes.data()+n+8,digest,sizeof(digest)); // Protect the complete record.
  File file=SD_MMC.open(dailyBankPath(target),FILE_WRITE,true); if(!file)return "card_open"; // Create the private directory if required by a fresh card.
  const bool wrote=file.write(bytes.data(),bytes.size())==bytes.size(); file.close(); if(!wrote)return "card_write"; // Close the FAT handle before verifying the result.
  bytes.clear();uint32_t sequence=0,recovered=0; // Reuse the encoding buffer for checked readback.
  if(readDailyCardBank(target,bytes,sequence,recovered)!=1 || sequence!=next || recovered!=through || bytes!=payload)return "card_verify"; // Keep the previous bank authoritative after any error.
  return nullptr; // Only exact readback succeeds.
}
static bool encodeDailyRecord(const std::vector<DailyAccumulator> &values, uint32_t epoch, std::vector<uint8_t> &bytes) { // Snapshot all measured rows under control ownership.
  if (currentDay == UINT32_MAX || values.size() > (32768 - 16) / sizeof(DailyAccumulator)) return false; // Reject a missing day or out-of-format capture.
  const uint32_t header[] = {0x53440101, sizeof(DailyAccumulator), currentDay, epoch}; // Retain the established on-card layout.
  bytes.resize(sizeof(header) + values.size() * sizeof(DailyAccumulator)); // Reuse the allocation across ordinary saves.
  memcpy(bytes.data(), header, sizeof(header)); // Copy the day identity and time as one snapshot.
  if (!values.empty()) memcpy(bytes.data() + sizeof(header), values.data(), values.size() * sizeof(DailyAccumulator)); // Exclude any later live mutations.
  return true; // The caller now owns an independent complete payload.
}
enum class EnergySavePhase : uint8_t { Idle, Ready, Written }; // The owner hands one immutable request to the existing storage worker.
static std::atomic<EnergySavePhase> energySavePhase{EnergySavePhase::Idle}; // Allow fast checks without taking either mutex.
struct PeriodicEnergySave { // State owns capture and publication; only the storage owner writes the sealed bytes.
  std::vector<uint8_t> dailyBytes; String lifetimeBytes; // Reuse the storage buffers at the configured logging cadence.
  uint32_t day = 0, epoch = 0, through = 0, generation = 0; int target = 0; // Reserve one inactive bank and record the captured reporting identity.
  bool dailyCaptured = false, lifetimeCaptured = false, lifetimeWritten = false; // Keep independent write outcomes visible.
  const char *dailyError = nullptr; // The writer returns a permanent reason string on failure.
  uint32_t captureUs = 0, storageUs = 0, otherPasses = 0; // Retain timings for this particular job.
};
static PeriodicEnergySave periodicEnergy; // Reuse this slot only after the control owner publishes the result.
static bool periodicEnergyRequested = false, lastPeriodicLifetimeOk = false; // Store demand and the last completed lifetime result on the control owner.
static uint32_t energyCaptureRetryMs = 0, periodicCaptureUs = 0, periodicStorageUs = 0, periodicOtherPasses = 0, periodicWrites = 0, periodicLogPassUs = 0; // Publish completed measurements without using the worker's mutable fields.
static void writePendingEnergyLocked() { // Storage ownership orders ordinary writes, explicit saves, period resets and maintenance.
  if (energySavePhase.load(std::memory_order_acquire) != EnergySavePhase::Ready) return; // Ignore uncommitted or already-written jobs.
  const uint32_t started = micros(), passes = completedControlPasses.load(std::memory_order_relaxed); // Measure actual concurrent control progress.
  periodicEnergy.dailyError = periodicEnergy.dailyCaptured ? writeDailyBank(periodicEnergy.dailyBytes, periodicEnergy.through, periodicEnergy.target, periodicEnergy.generation) : "invalid_record"; // Write only the captured daily payload.
  periodicEnergy.lifetimeWritten = periodicEnergy.lifetimeCaptured && writeCapturedLifetimeEnergy(periodicEnergy.lifetimeBytes); // The writer reads no live meter or period values.
  periodicEnergy.storageUs = micros() - started; periodicEnergy.otherPasses = completedControlPasses.load(std::memory_order_relaxed) - passes; // Associate elapsed time and controls with the same writes.
  energySavePhase.store(EnergySavePhase::Written, std::memory_order_release); // Publish the complete pair before releasing storage.
}
static std::atomic<EnergySavePhase> dailyArchivePhase{EnergySavePhase::Idle}; // Transfer the frozen day to the same card worker independently of periodic saves.
static bool archiveDaily(); // Only the storage worker writes and checks the closed day.
void servicePeriodicEnergyStorage() { // Drain completed days even when no regular checkpoint is due.
  static uint32_t lastFailureMs=0; // Limit retries after an actual file error without delaying ordinary samples.
  if (dailyArchivePhase.load(std::memory_order_acquire)==EnergySavePhase::Ready && (!lastFailureMs || millis()-lastFailureMs>=1000U)) { // Consume only a complete frozen interval.
    HistoryStorageGuard guard(0); // Serialize the whole transaction with manual recording resets.
    if (guard.acquired() && !historyClearActive() && !settingsStoragePriority() && dailyArchivePhase.load(std::memory_order_acquire)==EnergySavePhase::Ready) { // Recheck ownership after taking the card.
      const bool written=archiveDaily(); // Verify the complete file before releasing the old measurements.
      lastFailureMs=written ? 0U : millis(); // A busy or offline card leaves the same day queued.
      if (written) dailyArchivePhase.store(EnergySavePhase::Written,std::memory_order_release); // Signal the control owner after all reads have finished.
    } // The worker never changes the live daily accumulators.
  } // Continue servicing queued periodic energy even when the archive must retry.
  if (energySavePhase.load(std::memory_order_acquire) != EnergySavePhase::Ready) return; // Idle passes do no storage work.
  HistoryStorageGuard storage(0); if (storage.acquired() && !cardMaintenanceBlocksWrites() && !settingsStoragePriority()) writePendingEnergyLocked(); // Leave the sealed checkpoint queued during maintenance or settings publication.
}
void finishPeriodicEnergyLocked() { // Caller owns control state and storage, including before any synchronous energy writer.
  writePendingEnergyLocked(); // On explicit save, finish an older queued write before publishing newer values.
  if (energySavePhase.load(std::memory_order_acquire) != EnergySavePhase::Written) return; // Ordinary callers only publish completed results.
  if (periodicEnergy.day != UINT32_MAX) { // A missing reporting day need not prevent a valid lifetime checkpoint.
    if (!periodicEnergy.dailyError) { dailyCardBank = periodicEnergy.target; dailyCardGeneration = periodicEnergy.generation; } // Preserve physical bank order even across a reporting-day boundary.
    if (periodicEnergy.day == currentDay) { // Never transfer an old day's status or watermark into a new accumulator.
      dailyCheckpointOk = !periodicEnergy.dailyError; dailyCheckpointFailure = dailyCheckpointOk ? "none" : periodicEnergy.dailyError; // Report checked media results.
      if (dailyCheckpointOk) dailyCheckpointEpoch = periodicEnergy.epoch; // Date the persisted measurements rather than the time they were published.
    }
  }
  periodicCaptureUs = periodicEnergy.captureUs; periodicStorageUs = periodicEnergy.storageUs; periodicOtherPasses = periodicEnergy.otherPasses; ++periodicWrites; // Record this pair's actual durations and overlap.
  lastPeriodicLifetimeOk = periodicEnergy.lifetimeWritten; // Distinguish a failed lifetime replacement from a durable day.
  if (!lastPeriodicLifetimeOk || (periodicEnergy.day != UINT32_MAX && periodicEnergy.dailyError)) { periodicEnergyRequested = true; energyCaptureRetryMs = millis() + 5000U; } // Retry a failed periodic write using current data and bounded backoff.
  energySavePhase.store(EnergySavePhase::Idle, std::memory_order_release); // Return both buffers to the control owner.
}
static void servicePeriodicEnergyCapture() { // Fast control-side handoff for a scheduled sample or completed result.
  if (historyClearActive()) return; // Do not move old readings across the requested recording boundary.
  const auto phase = energySavePhase.load(std::memory_order_acquire); // A job being written requires no control work.
  if (phase == EnergySavePhase::Ready || (phase == EnergySavePhase::Idle && !periodicEnergyRequested)) return; // Avoid per-pass card access.
  if (energyCaptureRetryMs && static_cast<int32_t>(millis() - energyCaptureRetryMs) < 0 && phase != EnergySavePhase::Written) return; // Bound retries without delaying completed publication.
  HistoryStorageGuard storage(0); if (!storage.acquired()) return; // Never wait for the card inside ordinary control.
  if (phase == EnergySavePhase::Written) finishPeriodicEnergyLocked(); // Publish only after the worker has released storage.
  if (!periodicEnergyRequested || (energyCaptureRetryMs && static_cast<int32_t>(millis() - energyCaptureRetryMs) < 0)) return; // Defer unavailable media or the next scheduled interval.
  if (cardMaintenanceBlocksWrites() || !sdCardOnline) { energyCaptureRetryMs = millis() + 5000U; return; } // Maintain ordinary sampling while storage is unavailable.
  const uint32_t start = micros(); periodicEnergy.day = closedDailyDay == UINT32_MAX ? currentDay : UINT32_MAX; periodicEnergy.epoch = systemEpoch(); periodicEnergy.through = dailyRecoveredThrough; // Freeze the complete reporting identity.
  periodicEnergy.target = dailyCardBank == 0 ? 1 : 0; periodicEnergy.generation = dailyCardGeneration + 1; // An intervening explicit commit must drain this request first.
  periodicEnergy.dailyCaptured = closedDailyDay == UINT32_MAX && dailyStorageReady && encodeDailyRecord(daily, periodicEnergy.epoch, periodicEnergy.dailyBytes); // Freeze live accumulators without touching the volume.
  periodicEnergy.lifetimeCaptured = captureLifetimeEnergy(periodicEnergy.lifetimeBytes); // Freeze lifetime totals and period baseline together.
  periodicEnergy.captureUs = micros() - start; periodicEnergyRequested = false; energyCaptureRetryMs = 0; // Record the time spent preparing this request.
  energySavePhase.store(EnergySavePhase::Ready, std::memory_order_release); // Make the frozen pair available on the other core.
}
static bool commitDailyCard(const std::vector<uint8_t> &payload, uint32_t through) { // Explicit durability requests share the same disk transaction as the worker.
  HistoryStorageGuard guard(5000); if (!guard.acquired() || !dailyStorageReady) { dailyCheckpointFailure = "card_unavailable"; return false; } // Reserve storage before choosing a bank.
  finishPeriodicEnergyLocked(); // Order this commit after any older captured reporting interval.
  const int target = dailyCardBank == 0 ? 1 : 0; const uint32_t next = dailyCardGeneration + 1; // Choose the inactive bank after completion is published.
  const char *error = writeDailyBank(payload, through, target, next); dailyCheckpointFailure = error ? error : "none"; // Surface the exact verification outcome.
  if (error) return false; // Keep the last complete bank and recovery watermark.
  dailyCardBank = target; dailyCardGeneration = next; dailyRecoveredThrough = through; return true; // Publish the verified immediate replacement.
}

static void restoreDailyCheckpoint() { // Load a verified SD snapshot before accepting any new daily samples.
  HistoryStorageGuard guard; if(!guard.acquired()||!sdCardOnline||cardMaintenanceBlocksWrites()){dailyCheckpointOk=false;dailyCheckpointFailure="card_unavailable";return;} // Retry when the commissioned SD becomes usable.
  std::vector<uint8_t> bytes,other;uint32_t seq[2]={},through[2]={}; // Load both generations so an interrupted replacement cannot displace the last valid one.
  const int a=readDailyCardBank(0,bytes,seq[0],through[0]),b=readDailyCardBank(1,other,seq[1],through[1]); // Separate transient access errors from a torn inactive write.
  if(a==-2||b==-2||((a<0||b<0)&&a!=1&&b!=1)){dailyCheckpointOk=false;dailyCheckpointFailure="card_restore";return;} // Preserve unreadable evidence instead of overwriting it.
  dailyStorageReady=true; // All existing card snapshots have a known disposition.
  if(a==1||b==1){ // Prefer the highest valid generation.
    dailyCardBank=b==1&&(a!=1||seq[1]>seq[0])?1:0;if(dailyCardBank==1)bytes.swap(other); // Select a full snapshot independently of directory order.
    dailyCardGeneration=seq[dailyCardBank];dailyRecoveredThrough=through[dailyCardBank];dailyCheckpointFailure="none";dailyCheckpointOk=true; // Keep the recovered prefix idempotent after reboot.
  }else if(!readDailyCheckpointFile("/daily-checkpoint.bin",bytes)){ // Import the old internal format only on a card without a daily record.
    Preferences store; bool valid=false; // Retain the legacy namespace as a migration source.
    if(store.begin("solstice-daily",true)){const size_t n=store.getBytesLength("checkpoint");if(n>=16&&n<=32768){bytes.resize(n);valid=store.getBytes("checkpoint",bytes.data(),n)==n&&validDailyCheckpoint(bytes);}store.end();} // Never erase the only legacy copy.
    if(!valid){dailyBootStartedEmpty=true;dailyCheckpointOk=false;dailyCheckpointFailure="awaiting_first_save";return;} // An empty installation can now start its reporting day.
  }
  uint32_t header[4];memcpy(header,bytes.data(),sizeof(header));currentDay=header[2];dailyCheckpointEpoch=header[3]; // Recover the day before clock synchronization and integration.
  if(dailyRecoveredThrough && dailyRecoveredThrough<=86400U) dailyRecordingStart=currentDay+dailyRecoveredThrough-1U; // A small footer value records the first retained second plus one. Historical recovery uses absolute Unix time.
  daily.resize((bytes.size()-sizeof(header))/sizeof(DailyAccumulator));if(!daily.empty())memcpy(daily.data(),bytes.data()+sizeof(header),bytes.size()-sizeof(header)); // Restore every device and measured boundary.
  for(auto &v:daily){v.id[sizeof(v.id)-1]=0;v.previousPowerW=v.previousCurrentA=NAN;} // Never interpolate across the reboot gap.
  if(dailyCardBank<0)dailyCheckpointOk=commitDailyCard(bytes,0); // Verify the migration on SD while retaining the original legacy bytes.
}

static bool commitDailyValues(const std::vector<DailyAccumulator> &values,uint32_t through){ // Share one transaction for regular saves and a recovered historical prefix.
  const uint32_t epoch = systemEpoch(); std::vector<uint8_t> bytes; // Keep the checked snapshot independent of live accumulators.
  if (!encodeDailyRecord(values, epoch, bytes)) return false; // Use one capture format across explicit and periodic writes.
  dailyCheckpointOk = commitDailyCard(bytes, through); if (dailyCheckpointOk) dailyCheckpointEpoch = epoch; return dailyCheckpointOk; // Publish only durable values.
}
static bool saveDailyCheckpoint(){if(historyClearActive()||!flushClosedDaily())return false;return currentDay==UINT32_MAX||commitDailyValues(daily,dailyRecoveredThrough);} // Persist the current generation and its recovery watermark.
bool checkpointEnergyBeforeRestart() { // Called only by the control owner after an accepted restart request.
  static bool requested=false; // Share one final snapshot across control passes while the storage worker drains.
  static uint32_t startMs=0; // Use elapsed time so a millis rollover cannot strand an installed image.
  const uint32_t now=millis(); // Never wait for a card mutex inside this restart path.
  static bool settingsWaiting=false, settingsReported=false; // Track a slow settings commit without interrupting it.
  static uint32_t settingsSince=0; // Count the wait independently from the final energy write.
  if (settingsStoragePriority()) { // Never restart in the middle of publishing a configuration.
    if (!settingsWaiting) { settingsSince=now; settingsWaiting=true; } // Mark the first wait only.
    if (!settingsReported && now-settingsSince>=5000U) { markCommissioningAction("restart-settings-wait"); settingsReported=true; } // Record contention once.
    startMs=now; return false; // Keep the normal control service running.
  } // The settings worker has finished.
  settingsWaiting=settingsReported=false; // Allow a later transaction its own diagnostic.
  if (cardMaintenanceBlocksWrites()) return true; // A paused card was drained before maintenance began.
  if (!requested) { // Ask once even when a prior periodic write is already in progress.
    requested=true; startMs=now; // Retain the existing bounded drain while control continues.
    recordBeforeRestart(now); // Drain an imminent sample with the final energy checkpoint once per planned restart.
    if (sdCardOnline && currentDay!=UINT32_MAX) { periodicEnergyRequested=true; energyCaptureRetryMs=0; } // Capture the last measured interval using the normal writer.
  } // No queue or counter is reset to signal completion.
  if (now-startMs>=5000U) { // A permanently unavailable card must not prevent recovery through firmware updates.
    markCommissioningAction(storageWritesPending() ? "restart-log-drain-timeout" : "restart-save-timeout"); // Distinguish an unconfirmed final snapshot from a verified save.
    requested=false; return true; // Continue a verified restart without claiming storage success.
  } // Preserve the existing recovery path on storage failure.
  if (sdCardOnline && currentDay!=UINT32_MAX) { // Do not manufacture a reporting day before the clock is ready.
    if (closedDailyDay!=UINT32_MAX) return false; // Normal rollover retries the frozen day first while controls remain live.
    if (energyCaptureRetryMs && static_cast<int32_t>(energyCaptureRetryMs-now)>250) energyCaptureRetryMs=now+250U; // Retry transient failures inside the existing restart window.
    servicePeriodicEnergyCapture(); // Publish completed writes or hand a new immutable snapshot to the worker.
    if (periodicEnergyRequested || energySavePhase.load(std::memory_order_acquire)!=EnergySavePhase::Idle || !dailyCheckpointOk || !lastPeriodicLifetimeOk) return false; // An enqueued save is not a completed write.
  } // Logging continues to drain independently of the energy snapshot.
  if (storageWritesPending()) return false; // Leave the worker time to commit remaining trend and event records.
  requested=false; return true; // No uncommitted records remain for the requested restart.
} // End planned-restart checkpoint.


static uint32_t dailyRecoveryRestartAt=0; // Arm only after an authenticated recovery is durable and the caller requests a verification reboot.
static bool mergeRecoveredDailyRow(DailyAccumulator &v, JsonArrayConst row, uint32_t window){ // Decode one bounded row from disjoint pre-boot measurements.
  if(row.size()!=15)return false; // Require the exact exported column layout.
  for(size_t i=1;i<=14;++i){if(row[i].isNull()&&(i<=6||i==14))continue;if(!row[i].is<double>()||!isfinite(row[i].as<double>())||(row[i].as<double>()<0&&(strcmp(v.id,"_net_solar")||(i!=1&&i!=3)))||fabs(row[i].as<double>())>1.e12)return false;} // Validate every numeric value before resolving extrema or counts.
  for(size_t i=7;i<=13;++i)if(!row[i].is<uint32_t>()||row[i].as<uint32_t>()>window+1)return false; // No counter may exceed one day's sampled seconds plus its initial observation.
  const uint32_t covered=row[7].as<uint32_t>(),amps=row[8].as<uint32_t>(); // Keep energy and current coverage independent.
  if(amps>covered||(covered>0)==row[1].isNull()||(amps>0)==row[2].isNull()||row[9].as<uint32_t>()+row[10].as<uint32_t>()+row[11].as<uint32_t>()>covered)return false; // Reject inconsistent measured totals or overlapping stages.
  if(v.coveredSeconds+covered>86400U||v.currentCoveredSeconds+amps>86400U)return false; // Prevent a full day of overlapping data.
  v.energyWh+=row[1].as<double>();v.chargeAh+=row[2].as<double>();v.coveredSeconds+=covered;v.currentCoveredSeconds+=amps; // Null energy denotes zero covered time, never invented production.
  auto extreme=[&](float &dest,size_t i,bool minimum){if(!row[i].isNull()){const float x=row[i].as<float>();dest=!isfinite(dest)?x:minimum?std::min(dest,x):std::max(dest,x);}}; // Preserve observed peaks and minima from both intervals.
  extreme(v.maximumPowerW,3,false);extreme(v.minimumBatteryV,4,true);extreme(v.maximumBatteryV,5,false);extreme(v.maximumPvVoltageV,6,false); // Merge extrema without extrapolating across downtime.
  v.bulkSeconds+=row[9].as<uint32_t>();v.absorptionSeconds+=row[10].as<uint32_t>();v.floatSeconds+=row[11].as<uint32_t>(); // Add disjoint stage durations.
  v.faults+=row[12].as<uint32_t>();v.nativeResets+=row[13].as<uint32_t>();if(!isfinite(v.nativeYieldKwh)&&!row[14].isNull())v.nativeYieldKwh=row[14].as<float>(); // Keep the newest actual native reading and observed event counts.
  return true; // The caller publishes the copy only after the whole request passes.
}
uint16_t recoverEarlierDailyEnergy(const String &body){ // Called by the authenticated HTTP route under the control-state lock.
  SettingsPsramAllocator allocator;JsonDocument doc(&allocator);if(deserializeJson(doc,body)||!doc["day"].is<uint32_t>()||!doc["through"].is<uint32_t>()||!doc["rows"].is<JsonArray>()||!doc["verify_restart"].is<bool>())return 400; // Parse the complete bounded recovery request.
  const uint32_t day=doc["day"],through=doc["through"],now=systemEpoch();const uint64_t uptime=static_cast<uint64_t>(esp_timer_get_time())/1000000ULL; // Use monotonic uptime to establish the earliest time in this boot.
  if(closedDailyDay!=UINT32_MAX||!clockSynchronized||day!=currentDay||reportingDayStart(through)!=day||uptime>=now||through>=now-uptime||dailyRecoveredThrough||!dailyBootStartedEmpty||!dailyStorageReady||cardMaintenanceBlocksWrites())return 409; // Never import over restored or overlapping history.
  JsonArrayConst rows=doc["rows"].as<JsonArrayConst>();if(!rows.size()||rows.size()>64)return 400; // Bound signed imports independently from the number of installed devices.
  std::vector<DailyAccumulator> merged=daily;std::vector<String> seen; // Stage changes separately so a rejected request cannot partially mutate live energy.
  for(JsonArrayConst row:rows){const char *id=row[0].as<const char *>();if(!id||!*id||strlen(id)>=sizeof(DailyAccumulator::id)||std::find(seen.begin(),seen.end(),String(id))!=seen.end())return 400; // Require a unique, lossless device or boundary identifier.
    seen.emplace_back(id);auto item=std::find_if(merged.begin(),merged.end(),[&](const DailyAccumulator &v){return !strcmp(v.id,id);}); // Match historical records by identity, not their display position.
    if(item==merged.end()){merged.emplace_back();item=merged.end()-1;strlcpy(item->id,id,sizeof(item->id));} // Retain measured history from equipment removed since the archived interval.
    if(!mergeRecoveredDailyRow(*item,row,through-day))return 400; // Stop before any live mutation if a row is inconsistent.
  }
  if(!commitDailyValues(merged,through))return 503; // Commit and read back the recovered value and its idempotence marker together.
  daily.swap(merged);dailyBootStartedEmpty=false;if(doc["verify_restart"].as<bool>())dailyRecoveryRestartAt=millis()+3000U;return 200; // Reply before an explicitly requested verification restart.
}

static bool archivedDayMatches(const char *path,bool compareValues){ // Check the complete closed-day file before accepting it or retrying rollover.
  File file=SD_MMC.open(path,FILE_READ);if(!file)return false; // Reopen the actual card file independently.
  const auto &records = closedDailyDay != UINT32_MAX ? closedDaily : daily;
  const uint32_t day = closedDailyDay != UINT32_MAX ? closedDailyDay : currentDay;
  for(size_t i=0;i<records.size();++i){if(!file.available())return false;String line=file.readStringUntil('\n'); // Read exactly one row per expected accumulator.
    if(compareValues){if(line!=dailyRowJson(i,false))return false;} // Require byte-for-byte equality for the staged archive.
    else{JsonDocument doc;if(deserializeJson(doc,line)||doc["epoch"].as<uint32_t>()!=day||strcmp(doc["controller"]|"",records[i].id)||!doc["covered_s"].is<uint32_t>())return false;} // Accept a previously published full day even when the reboot checkpoint precedes its final measurements.
  }
  return !file.available(); // Reject trailing or duplicate rows.
}
static bool archiveDaily(){ // Publish a whole reporting day once; a power loss cannot partially append it to History.
  if (closedDailyDay==UINT32_MAX || !sdCardOnline || cardMaintenanceBlocksWrites() || !flashLoggingOnline || settingsStoragePriority()) return false; // Caller holds the card and owns the frozen vector.
  const uint32_t day=closedDailyDay; // Never serialize the mutable day during background work.
  const auto &records=closedDaily; // Main keeps every record immutable until publication succeeds.
  char path[46];snprintf(path,sizeof(path),"/archive-day-%010lu-daily.csv",static_cast<unsigned long>(day)); // A deterministic day name makes a retry after publication idempotent.
  if(SD_MMC.exists(path))return archivedDayMatches(path,false); // Never append a second copy of a published day.
  const char *scratch="/private/Daily Archive.tmp";File file=SD_MMC.open(scratch,FILE_WRITE,true);if(!file)return false; // Stage out of sight of History and archive discovery.
  bool complete=true;for(size_t i=0;complete&&i<records.size();++i){const String line=dailyRowJson(i,false);complete=line.length()&&file.print(line)==line.length()&&file.write('\n')==1;} // Keep field names and historical measurements in their existing format.
  file.close();if(!complete||!archivedDayMatches(scratch,true)||!SD_MMC.rename(scratch,path))return false; // Publish only a fully re-read candidate, never the partial staging file.
  ++dailyFileRevision;solsticeLogStorage.noteHistoryChange();return true; // Invalidate cached rows and archive paths after successful publication.
}
static bool flushClosedDaily() {
  if (closedDailyDay==UINT32_MAX) return true; // No previous day needs publication.
  const auto phase=dailyArchivePhase.load(std::memory_order_acquire); // Observe completed card work without waiting for the card.
  if (phase==EnergySavePhase::Idle) dailyArchivePhase.store(EnergySavePhase::Ready,std::memory_order_release); // Publish the completed day exactly once.
  if (phase!=EnergySavePhase::Written) { dailyCheckpointOk=false; dailyCheckpointFailure="daily_archive_pending"; return false; } // Keep sampling while the worker writes or retries.
  closedDaily.clear(); closedDailyDay=UINT32_MAX; dailyArchiveOk=true; // Reclaim only after the worker has finished using the rows.
  dailyArchivePhase.store(EnergySavePhase::Idle,std::memory_order_release); // Allow the next reporting day to take this slot.
  dailyCheckpointOk=false; dailyCheckpointFailure="awaiting_first_save"; // Require a checkpoint for the new day before claiming durability.
  periodicEnergyRequested=true;energyCaptureRetryMs=0; // The next queued checkpoint can now safely publish the new day.
  return true;
}

// Match monotonic elapsed time to reporting time. Allow a short scheduler slip only for fresh charger endpoint measurements.
static bool dailyIntervalContinuous(uint32_t previousEpoch,uint32_t epoch,uint32_t previousMs,uint32_t nowMs) {
  return previousEpoch && epoch>previousEpoch && epoch-previousEpoch<=12U &&
      abs(static_cast<int64_t>(nowMs-previousMs)-static_cast<int64_t>(epoch-previousEpoch)*1000)<=1500;
}

static void integrateDailyInterval(uint32_t start, uint32_t end, uint32_t originalStart, uint32_t originalEnd) {
  if (end <= start || originalEnd <= originalStart) return;
  const float startRatio = float(start - originalStart) / (originalEnd - originalStart);
  const float endRatio = float(end - originalStart) / (originalEnd - originalStart);
  for (auto &value : daily) {
    if(originalEnd-originalStart>5U && dailyBoundaryId(value.id))continue; // Never extend estimated or composite boundaries across a delayed service.
    float watts = NAN, amps = NAN;
    bool signedMeter = false; // Preserve direction only when this record is a bidirectional instrument.
    if (!dailyBoundarySample(value.id, watts, amps, &signedMeter)) {
      const ControllerState *state = findController(value.id);
      if (!state || !state->enabled || !state->chargePowerW.fresh(CONTROLLER_STALE_MS)) continue;
      watts = state->chargePowerW.value;
      amps = state->chargeCurrentA.fresh(CONTROLLER_STALE_MS) ? state->chargeCurrentA.value : NAN;
    }
    if (!strcmp(value.id, "_net_solar")) netSolarIntervalMeasured = isfinite(value.previousPowerW) && isfinite(watts); // Mark gaps when either endpoint is missing.
    value.integrate(end - start,
        value.previousPowerW + (watts - value.previousPowerW) * startRatio,
        value.previousPowerW + (watts - value.previousPowerW) * endRatio,
        value.previousCurrentA + (amps - value.previousCurrentA) * startRatio,
        value.previousCurrentA + (amps - value.previousCurrentA) * endRatio,
        value.previousStage, signedMeter); // Integrate bank direction once without altering the whole-system total.
  }
}

struct ChargerVoltagePeakProvenance { // Keep transient over-limit evidence outside the persisted accumulator layout.
  char id[24] = {}; // Bind pending evidence to the enabled registry identity.
  bool emitted = false, pending = false; // Distinguish the immediate first event from a coalesced later peak.
  uint32_t lastEmitMs = 0; // Limit subsequent diagnostic events to one per minute.
  uint32_t observationEpoch = 0, chargerSampleMs = 0, chargerAgeMs = 0; // Preserve the winning charger observation timing.
  uint32_t bmsSampleMs = 0, bmsAgeMs = 0; // Preserve contemporaneous JBD timing when available.
  float peakV = NAN, limitV = NAN, bmsV = NAN; // Retain only the latest winning diagnostic values.
  bool bmsAvailable = false; // Make an unavailable JBD observation explicit in the event text.
}; // End transient provenance state.
static std::vector<ChargerVoltagePeakProvenance> chargerVoltagePeakProvenance; // Bound entries to enabled chargers in the current registry.
static bool enabledChargerId(const char *id) { // Check current registry ownership before retaining transient state.
  for (size_t i = 0; i < controllerCount; ++i) if (controllers[i].enabled && !strcmp(controllers[i].id, id)) return true; // Accept only an enabled configured charger.
  return false; // Retire removed or disabled identities.
}
static void retireChargerVoltageProvenance() { // Remove transient evidence for equipment no longer in the registry.
  chargerVoltagePeakProvenance.erase(std::remove_if(chargerVoltagePeakProvenance.begin(), chargerVoltagePeakProvenance.end(), [](const ChargerVoltagePeakProvenance &item) { return !enabledChargerId(item.id); }), chargerVoltagePeakProvenance.end()); // Keep memory bounded by enabled chargers.
}
static ChargerVoltagePeakProvenance &chargerVoltageProvenanceFor(const char *id) { // Resolve or create one transient slot for this registry charger.
  for (auto &item : chargerVoltagePeakProvenance) if (!strcmp(item.id, id)) return item; // Reuse the existing identity slot.
  chargerVoltagePeakProvenance.emplace_back(); // Allocate only for a currently observed enabled charger.
  auto &item = chargerVoltagePeakProvenance.back(); // Name the new bounded slot.
  strlcpy(item.id, id, sizeof(item.id)); // Preserve the stable registry identity without changing records.
  return item; // Return the transient owner to the caller.
}
static String chargerVoltageProvenanceText(const ChargerVoltagePeakProvenance &item) { // Format evidence without adding a new event or storage schema.
  String message = String("Fresh charger battery-voltage maximum ") + String(item.peakV, 3) + " V exceeded configured limit " + String(item.limitV, 3) + " V; observed_epoch=" + String(item.observationEpoch) + ", charger_sample_ms=" + String(item.chargerSampleMs) + ", charger_age_ms=" + String(item.chargerAgeMs); // Include the charger observation and configured threshold.
  if (item.bmsAvailable) message += String(", jbd_voltage_v=") + String(item.bmsV, 3) + ", jbd_sample_ms=" + String(item.bmsSampleMs) + ", jbd_age_ms=" + String(item.bmsAgeMs); // Include contemporaneous fresh JBD evidence.
  else message += ", jbd_voltage_v=unavailable, jbd_sample_ms=unavailable, jbd_age_ms=unavailable"; // Preserve an explicit unavailable BMS result.
  return message; // Let the existing event queue own publication and SD handling.
}
static void emitChargerVoltageProvenance(ChargerVoltagePeakProvenance &item, uint32_t nowMs) { // Publish one diagnostic event through the existing nonblocking logger.
  logEvent("warning", item.id, chargerVoltageProvenanceText(item)); // Queue evidence without touching control or SD directly.
  item.emitted = true; // The first accepted peak has now established the event cadence.
  item.pending = false; // The emitted observation no longer needs coalescing.
  item.lastEmitMs = nowMs; // Start the one-event-per-minute interval.
}
static void flushChargerVoltageProvenance(bool force, uint32_t nowMs) { // Release a pending higher peak when its cadence permits or the day closes.
  for (auto &item : chargerVoltagePeakProvenance) if (item.pending && (force || !item.emitted || nowMs - item.lastEmitMs >= 60000U)) emitChargerVoltageProvenance(item, nowMs); // Flush at most one retained observation per charger.
}
static void observeChargerVoltageMaximum(const ControllerState &state, float voltage, uint32_t limitVx100, uint32_t epoch, uint32_t nowMs) { // Capture only a newly accepted fresh maximum above a configured positive limit.
  if (!state.enabled || !state.batteryVoltageV.fresh(CONTROLLER_STALE_MS) || !enabledChargerId(state.id) || !isfinite(voltage) || !limitVx100 || voltage <= float(limitVx100) / 100.0f) return; // Disabled or unregistered chargers and unconfigured limits produce no provenance.
  auto &item = chargerVoltageProvenanceFor(state.id); // Scope evidence to this actual enabled registry charger.
  const bool bmsFresh = batteryState.jbdVoltageV.fresh(BATTERY_STALE_MS) && isfinite(batteryState.jbdVoltageV.value); // Use only a fresh contemporaneous JBD voltage.
  item.observationEpoch = epoch; item.chargerSampleMs = state.batteryVoltageV.sampleMs; item.chargerAgeMs = nowMs - state.batteryVoltageV.sampleMs; // Preserve charger sample timing at acceptance.
  item.bmsAvailable = bmsFresh; item.bmsV = bmsFresh ? batteryState.jbdVoltageV.value : NAN; item.bmsSampleMs = bmsFresh ? batteryState.jbdVoltageV.sampleMs : 0; item.bmsAgeMs = bmsFresh ? nowMs - batteryState.jbdVoltageV.sampleMs : 0; // Preserve JBD timing or explicit unavailability.
  item.peakV = voltage; item.limitV = float(limitVx100) / 100.0f; // Retain the winning values without changing the daily extrema.
  if (!item.emitted) { emitChargerVoltageProvenance(item, nowMs); return; } // Emit the first qualifying peak immediately.
  if (nowMs - item.lastEmitMs >= 60000U) { emitChargerVoltageProvenance(item, nowMs); return; } // Emit a later peak immediately only after the cadence window.
  item.pending = true; // Coalesce a higher peak until the one-minute window or rollover.
}

static void updateDaily() {
  if (historyClearActive()) return; // Do not move old readings across the requested recording boundary.
  const uint32_t nowMs = millis();
  if (nowMs - previousDailyMs < 1000) return;
  netSolarIntervalMeasured = false; // A clock jump or unavailable card must never emit the previous interval again.
  if (!dailyStorageReady) { if (!dailyRestoreRetryMs || nowMs-dailyRestoreRetryMs>=5000U) { dailyRestoreRetryMs=nowMs;restoreDailyCheckpoint(); } if(!dailyStorageReady)return; } // Retry recovery before new samples can replace an unreadable day.
  if (!clockSynchronized) { previousDailyEpoch = 0; previousDailyMs = nowMs; return; }
  const uint32_t epoch = systemEpoch(), day = reportingDayStart(epoch);
  if (currentDay == UINT32_MAX) currentDay = day;
  retireChargerVoltageProvenance(); // Retire transient evidence for removed or disabled registry chargers.
  flushChargerVoltageProvenance(false, nowMs); // Release any eligible coalesced peak without touching storage.
  // Bound interpolation to fresh endpoint measurements and reject clock corrections or a reboot gap.
  if (previousDailyEpoch && epoch < previousDailyEpoch) { previousDailyMs = nowMs; return; } // Keep the high-water mark so a clock correction cannot replay measured energy.
  const bool continuous = dailyIntervalContinuous(previousDailyEpoch,epoch,previousDailyMs,nowMs);
  const bool closedFlushed=flushClosedDaily(); // Collect a worker acknowledgement without issuing any SD operations.
  if (day < currentDay) { previousDailyEpoch = 0; previousDailyMs = nowMs; return; }
  if (day > currentDay) {
    flushChargerVoltageProvenance(true, nowMs); // Publish pending provenance before the completed day changes ownership.
    if (continuous && previousDailyEpoch < currentDay + 86400UL && previousDailyEpoch >= currentDay)
      integrateDailyInterval(previousDailyEpoch, min(epoch, currentDay + 86400UL), previousDailyEpoch, epoch);
    if(!closedFlushed){previousDailyEpoch=0;previousDailyMs=nowMs;return;} // An outage spanning another midnight cannot displace the retained older day.
    closedDaily=daily;closedDailyDay=currentDay;dailyArchiveOk=false; // Freeze the completed reporting day exactly once.
    currentDay = day;dailyRecordingStart=0;dailyRecoveredThrough=0;dailyBootStartedEmpty=false;dailyCheckpointOk=false;dailyCheckpointFailure="awaiting_first_save"; // Continue accumulating immediately in the new day.
    for (auto &value : daily) value.nextDay();
    daily.erase(std::remove_if(daily.begin(),daily.end(),[](const DailyAccumulator &value){if(dailyBoundaryId(value.id))return false;const ControllerState *state=findController(value.id);return !state||!state->enabled;}),daily.end()); // Only currently enabled chargers start a new day.
    if (continuous && epoch > day) integrateDailyInterval(max(previousDailyEpoch, day), epoch, previousDailyEpoch, epoch);
    flushClosedDaily(); // Publish the frozen day to the background worker and resume sampling immediately.
    periodicEnergyRequested=true; // Use the existing deferred checkpoint writer instead of a synchronous midnight write.
  } else if (continuous) {
    integrateDailyInterval(previousDailyEpoch, epoch, previousDailyEpoch, epoch);
  }
  for (size_t i = 0; i < controllerCount; ++i) {
    const ControllerState &state = controllers[i];
    auto found = std::find_if(daily.begin(), daily.end(), [&](const DailyAccumulator &value) { return !strcmp(value.id, state.id); });
    if (found == daily.end()) {
      if(!state.enabled)continue; // No measurement is expected from a disabled charger.
      daily.push_back(DailyAccumulator{}); found = daily.end() - 1;
      strlcpy(found->id, state.id, sizeof(found->id));
    }
    DailyAccumulator &value = *found;
    value.previousPowerW = state.enabled && state.chargePowerW.fresh(CONTROLLER_STALE_MS) ? state.chargePowerW.value : NAN;
    value.previousCurrentA = state.enabled && state.chargeCurrentA.fresh(CONTROLLER_STALE_MS) ? state.chargeCurrentA.value : NAN;
    const bool fresh = state.enabled && state.lastSeenMs && nowMs - state.lastSeenMs <= CONTROLLER_STALE_MS;
    value.previousStage = fresh ? state.stage : ChargeStage::UNKNOWN;
    if (fresh && state.faultBits && state.faultBits != value.previousFaultBits) { // Record each observed transition once per charger.
      ++value.faults; // Preserve the count in the existing daily format.
      logEvent("warning", state.id, String("Solar charger reported fault value ") + String(state.faultBits)); // Retain the actual device value and event time for investigation.
    } // A stable fault does not generate repeat events.
    if (fresh) value.previousFaultBits = state.faultBits;
    if (state.enabled && state.dailyYieldKwh.fresh(CONTROLLER_STALE_MS)) value.observeNative(state.dailyYieldKwh.value);
    if (state.enabled && state.pvVoltageV.fresh(CONTROLLER_STALE_MS))
      value.maximumPvVoltageV = isfinite(value.maximumPvVoltageV) ? max(value.maximumPvVoltageV, state.pvVoltageV.value) : state.pvVoltageV.value;
    if (state.enabled && state.batteryVoltageV.fresh(CONTROLLER_STALE_MS)) {
      const float voltage = state.batteryVoltageV.value;
      const bool acceptedMaximum = !isfinite(value.maximumBatteryV) || voltage > value.maximumBatteryV; // Identify only a newly accepted daily maximum.
      value.minimumBatteryV = isfinite(value.minimumBatteryV) ? min(value.minimumBatteryV, voltage) : voltage;
      value.maximumBatteryV = isfinite(value.maximumBatteryV) ? max(value.maximumBatteryV, voltage) : voltage;
      if (acceptedMaximum) observeChargerVoltageMaximum(state, voltage, controllerConfig.chargerCeilingCv(), epoch, nowMs); // Record diagnostic provenance without changing the accumulator.
    }
  }
  for (const char *id : dailyBoundaryIds) {
    auto found = std::find_if(daily.begin(), daily.end(), [&](const DailyAccumulator &value) { return !strcmp(value.id, id); });
    if (found == daily.end()) { daily.push_back(DailyAccumulator{}); found = daily.end() - 1; strlcpy(found->id, id, sizeof(found->id)); }
    dailyBoundarySample(id, found->previousPowerW, found->previousCurrentA);
  }
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled) continue; // A disabled meter retains history but no longer owns new samples.
    if (record.family != ModularDeviceFamily::VICTRON_SMARTSHUNT && record.family != ModularDeviceFamily::PZEM_DC) continue; // Add the remaining independent DC circuits.
    if (record.family == ModularDeviceFamily::PZEM_DC && !strcmp(record.role, "Camper DC loads")) continue; // The shared DC boundary already owns this reading.
    auto found = std::find_if(daily.begin(), daily.end(), [&](const DailyAccumulator &value) { return !strcmp(value.id, record.id); });
    if (found == daily.end()) { daily.push_back(DailyAccumulator{}); found = daily.end()-1; strlcpy(found->id, record.id, sizeof(found->id)); }
    dailyBoundarySample(record.id, found->previousPowerW, found->previousCurrentA);
  }
  previousDailyEpoch = epoch; previousDailyMs = nowMs;
}
