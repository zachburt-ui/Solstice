#pragma once
// Authorized pause, recovery, verified file restoration and resumption.
// CARD_MAINTENANCE_API_BEGIN: bounded owner-authorized pause, format, and restore interface.
struct CardRestoreRecord {
  uint8_t schema = 1, used = 0, pending = 0, reserved = 0;
  char name[40] = {};
  uint64_t expectedBytes = 0, writtenBytes = 0, pendingOffset = 0, lastChunkOffset = 0;
  uint32_t pendingLength = 0, pendingCrc = 0, lastChunkLength = 0, lastChunkCrc = 0;
};

static void cardRestoreKey(size_t slot, char *key, size_t capacity) {
  snprintf(key, capacity, "cf%02u", static_cast<unsigned>(slot));
}

static bool readCardRestoreRecord(Preferences &store, size_t slot, CardRestoreRecord &record) {
  char key[8]; cardRestoreKey(slot, key, sizeof(key));
  if (store.getBytesLength(key) != sizeof(record) || store.getBytes(key, &record, sizeof(record)) != sizeof(record)) return false;
  record.name[sizeof(record.name) - 1] = 0;
  return record.schema == 1 && record.used == 1 && record.name[0];
}

static bool saveCardRestoreRecord(size_t slot, const CardRestoreRecord &record) {
  char key[8]; cardRestoreKey(slot, key, sizeof(key));
  Preferences store;
  if (!store.begin("solstice", false)) return false;
  const bool written = store.putBytes(key, &record, sizeof(record)) == sizeof(record);
  CardRestoreRecord verify;
  const bool verified = written && store.getBytes(key, &verify, sizeof(verify)) == sizeof(verify) &&
      verify.schema == record.schema && verify.used == record.used && verify.pending == record.pending &&
      !strcmp(verify.name, record.name) && verify.expectedBytes == record.expectedBytes &&
      verify.writtenBytes == record.writtenBytes && verify.pendingOffset == record.pendingOffset &&
      verify.pendingLength == record.pendingLength && verify.pendingCrc == record.pendingCrc &&
      verify.lastChunkOffset == record.lastChunkOffset && verify.lastChunkLength == record.lastChunkLength &&
      verify.lastChunkCrc == record.lastChunkCrc;
  store.end();
  return verified;
}

static bool clearCardRestoreRecords() {
  Preferences store;
  if (!store.begin("solstice", false)) return false;
  bool ok = true;
  for (size_t slot = 0; slot < CARD_RESTORE_FILE_CAPACITY; ++slot) {
    char key[8]; cardRestoreKey(slot, key, sizeof(key));
    if (store.getBytesLength(key) && !store.remove(key)) ok = false;
  }
  store.end();
  return ok;
}

static bool validCardRestoreName(String name, String &path) {
  if (name.startsWith("/")) name.remove(0, 1);
  if (!name.length() || name.length() >= 40 || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 ||
      name == "." || name == "..") return false;
  if (name == "events.jsonl" || name == "events.1.jsonl" || name == "trends.csv" ||
      name == "trends.1.csv" || name == "daily.csv" || name == "daily.1.csv") {
    path = String("/") + name; return true;
  }
  if(name.startsWith("archive-day-")&&name.length()==32&&name.endsWith("-daily.csv")){for(size_t i=12;i<22;++i)if(name[i]<'0'||name[i]>'9')return false;path=String("/")+name;return true;} // Permit a verified whole-day archive in normal backup and restore.
  if (!name.startsWith("archive-") || name.length() < 28 || name[18] != '-') return false;
  for (size_t index = 8; index < 18; ++index) if (name[index] < '0' || name[index] > '9') return false;
  const String suffix = name.substring(19);
  if (suffix != "events.jsonl" && suffix != "trends.csv" && suffix != "daily.csv") return false;
  path = String("/") + name;
  return true;
}

static uint32_t cardRestoreCrc32(const uint8_t *bytes, size_t length) {
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t index = 0; index < length; ++index) {
    crc ^= bytes[index];
    for (uint8_t bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xEDB88320UL & (0UL - (crc & 1UL)));
  }
  return ~crc;
}

static bool cardRestoreFileCrc(const String &path, uint64_t offset, uint32_t length, uint32_t &crc) {
  File file = SD_MMC.open(path.c_str(), FILE_READ);
  if (!file || offset > UINT32_MAX || !file.seek(static_cast<uint32_t>(offset))) { if (file) file.close(); return false; }
  uint8_t buffer[256]; uint32_t remaining = length, value = 0xFFFFFFFFUL;
  while (remaining) {
    const size_t request = min<size_t>(sizeof(buffer), remaining);
    const size_t count = file.read(buffer, request);
    if (count != request) { file.close(); return false; }
    for (size_t index = 0; index < count; ++index) {
      value ^= buffer[index];
      for (uint8_t bit = 0; bit < 8; ++bit) value = (value >> 1) ^ (0xEDB88320UL & (0UL - (value & 1UL)));
    }
    remaining -= static_cast<uint32_t>(count);
  }
  file.close(); crc = ~value; return true;
}

static bool cardRestoreFileMatches(const String &path, uint64_t offset, const uint8_t *bytes, size_t length) {
  File file = SD_MMC.open(path.c_str(), FILE_READ);
  if (!file || offset > UINT32_MAX || !file.seek(static_cast<uint32_t>(offset))) { if (file) file.close(); return false; }
  uint8_t buffer[256]; size_t compared = 0;
  while (compared < length) {
    const size_t request = min(sizeof(buffer), length - compared);
    const size_t count = file.read(buffer, request);
    if (count != request || memcmp(buffer, bytes + compared, count)) { file.close(); return false; }
    compared += count;
  }
  file.close(); return true;
}

static bool recoverCardRestorePending(CardRestoreRecord &record, size_t slot, const String &path) {
  if (!record.pending) return true;
  File file = SD_MMC.open(path.c_str(), FILE_READ);
  if (!file) return false;
  const uint64_t size = file.size(); file.close();
  if (size == record.pendingOffset) {
    record.pending = 0; record.pendingLength = record.pendingCrc = 0;
    return saveCardRestoreRecord(slot, record);
  }
  if (size != record.pendingOffset + record.pendingLength) return false;
  uint32_t actualCrc = 0;
  if (!cardRestoreFileCrc(path, record.pendingOffset, record.pendingLength, actualCrc) || actualCrc != record.pendingCrc) return false;
  record.writtenBytes = record.pendingOffset + record.pendingLength;
  record.lastChunkOffset = record.pendingOffset; record.lastChunkLength = record.pendingLength; record.lastChunkCrc = record.pendingCrc;
  record.pending = 0; record.pendingLength = record.pendingCrc = 0;
  return saveCardRestoreRecord(slot, record);
}

static bool findCardRestoreRecord(const String &name, CardRestoreRecord &record, size_t &slot) {
  Preferences store;
  if (!store.begin("solstice", true)) return false;
  bool found = false;
  for (size_t index = 0; index < CARD_RESTORE_FILE_CAPACITY; ++index) {
    CardRestoreRecord candidate;
    if (!readCardRestoreRecord(store, index, candidate)) continue;
    if (name == candidate.name) { record = candidate; slot = index; found = true; break; }
  }
  store.end(); return found;
}

static void retireTrendHistoryForMaintenance() {
  if (trendHistoryScanner.active) {
    TrendHistoryJob &job = trendHistoryJobs[trendHistoryScanner.jobIndex];
    job.state = TrendHistoryJobState::FAILED; job.error = "Storage maintenance paused History reads"; job.completedMs = millis();
    resetTrendHistoryScanner();
  }
  for (TrendHistoryJob &job : trendHistoryJobs) {
    if (job.state == TrendHistoryJobState::QUEUED || job.state == TrendHistoryJobState::SCANNING ||
        job.state == TrendHistoryJobState::SERIALIZING) {
      job.state = TrendHistoryJobState::FAILED; job.error = "Storage maintenance paused History reads"; job.completedMs = millis();
    }
  }
}

String cardMaintenanceJson() {
  HistoryStorageGuard storageGuard;
  String output = String("{\"state\":\"") + cardMaintenanceStateText(cardMaintenanceState) +
      "\",\"loaded\":" + (cardMaintenanceStateLoaded ? "true" : "false") +
      ",\"logging_paused\":" + (cardMaintenanceBlocksWrites() ? "true" : "false") +
      ",\"format_attempted\":" + (cardMaintenanceFormatAttempted ? "true" : "false") +
      ",\"format_reboot_pending\":" + (cardMaintenanceRebootAtMs ? "true" : "false") +
      ",\"card_online\":" + (sdCardOnline ? "true" : "false") +
      ",\"raw_card_bytes\":" + (sdCardOnline ? String(static_cast<unsigned long long>(SD_MMC.cardSize())) : String("null")) +
      ",\"restore_files\":[";
  if (!storageGuard.acquired()) return output + "],\"storage_busy\":true}";
  Preferences store;
  if (!store.begin("solstice", true)) return output + "],\"preferences_online\":false}";
  bool first = true;
  for (size_t slot = 0; slot < CARD_RESTORE_FILE_CAPACITY; ++slot) {
    CardRestoreRecord record;
    if (!readCardRestoreRecord(store, slot, record)) continue;
    if (!first) output += ','; first = false;
    output += String("{\"name\":\"") + record.name + "\",\"expected_bytes\":" +
        static_cast<unsigned long long>(record.expectedBytes) + ",\"written_bytes\":" +
        static_cast<unsigned long long>(record.writtenBytes) + ",\"complete\":" +
        (record.writtenBytes == record.expectedBytes && !record.pending ? "true" : "false") + "}";
  }
  store.end();
  output += "],\"checkpoint_storage\":{\"mounted\":";
  output += solsticeLogStorage.fallbackAvailable() ? "true" : "false"; // Report only an accessible internal fallback.
  const esp_partition_t *checkpointPartition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spiffs");
  output += String(",\"partition_present\":") + (checkpointPartition ? "true" : "false");
  if (checkpointPartition) output += String(",\"partition_offset\":") + checkpointPartition->address +
      ",\"partition_bytes\":" + checkpointPartition->size;
  output += String(",\"total_bytes\":") + solsticeLogStorage.checkpointTotalBytes() +
      ",\"used_bytes\":" + solsticeLogStorage.checkpointUsedBytes() +
      ",\"failure\":\"" + dailyCheckpointFailure + "\"},\"storage_busy\":false}";
  return output;
}

uint16_t cardMaintenanceCommand(const String &operation, String &response) {
  HistoryStorageGuard storageGuard;
  if (!storageGuard.acquired()) { response = "{\"error\":\"Card storage is busy\"}"; return 503; }
  if (operation == "discard_legacy_daily_checkpoint") {
    // Explicit maintenance action, never an automatic NVS reset. No settings,
    // device, network or other logging keys are erased.
    nvs_handle_t handle;
    esp_err_t error = nvs_open("solstice-daily", NVS_READWRITE, &handle);
    if (error == ESP_ERR_NVS_NOT_FOUND) {
      response = "{\"deleted\":false,\"already_absent\":true}"; return 200;
    }
    if (error != ESP_OK) {
      response = String("{\"error\":\"") + esp_err_to_name(error) + "\"}"; return 503;
    }
    error = nvs_erase_key(handle, "checkpoint");
    const bool absent = error == ESP_ERR_NVS_NOT_FOUND;
    if (error == ESP_OK) error = nvs_commit(handle);
    if (error == ESP_OK) {
      size_t remaining = 0;
      error = nvs_get_blob(handle, "checkpoint", nullptr, &remaining) == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : ESP_FAIL;
    }
    nvs_close(handle);
    if (!absent && error != ESP_OK) {
      response = String("{\"error\":\"") + esp_err_to_name(error) + "\"}"; return 503;
    }
    if (!absent) logEvent("info", "storage", "Legacy daily NVS checkpoint discarded by explicit maintenance request");
    response = String("{\"deleted\":") + (absent ? "false" : "true") +
        ",\"namespace\":\"solstice-daily\",\"key\":\"checkpoint\",\"settings_untouched\":true}";
    return 200;
  }
  if (operation == "pause") {
    if (cardMaintenanceState == CardMaintenanceState::PAUSED || cardMaintenanceState == CardMaintenanceState::RESTORING) {
      response = String("{\"state\":\"") + cardMaintenanceStateText(cardMaintenanceState) + "\",\"already_paused\":true}"; return 200;
    }
    if (cardMaintenanceState != CardMaintenanceState::NORMAL) { response = "{\"error\":\"Only normal logging can be paused\"}"; return 409; }
    if (!serviceQueuedLogs(true)) { response="{\"error\":\"Captured logs are still waiting for storage. Retry pause after the write completes.\"}"; return 503; } // Keep normal logging active while an incomplete append needs service.
    if (!saveDailyCheckpoint()) { response = "{\"error\":\"Daily totals could not be saved. Logging is still active.\"}"; return 503; } // Keep unsaved totals in service.
    saveEnergyCounters(); // Preserve lifetime counters before pausing.
    retireTrendHistoryForMaintenance();
    if (!storeCardMaintenanceState(CardMaintenanceState::PAUSED, cardMaintenanceFormatAttempted)) {
      response = "{\"error\":\"Paused state could not be persisted and verified\"}"; return 503;
    }
    flashLoggingOnline = false;
    response = "{\"state\":\"paused\",\"logging_paused\":true}"; return 200;
  }
  if (operation == "delete_doom" || operation == "delete_history_benchmark" || operation == "queue_format") { // Retire destructive shortcuts that can address production data.
    response = "{\"error\":\"This maintenance operation has been retired.\"}"; return 410; // Never identify disposable archives by sequence number.
  } // Existing readers and verified restores remain available.
  if (operation == "resume") {
    if (cardMaintenanceState == CardMaintenanceState::NORMAL) { response = "{\"state\":\"normal\",\"already_resumed\":true}"; return 200; }
    if (cardMaintenanceState != CardMaintenanceState::PAUSED) { response = "{\"error\":\"Only a paused logging session can resume directly\"}"; return 409; }
    Preferences store;
    if (!store.begin("solstice", true)) { response = "{\"error\":\"Could not verify temporary file progress\"}"; return 503; }
    for (size_t slot = 0; slot < CARD_RESTORE_FILE_CAPACITY; ++slot) {
      CardRestoreRecord record;
      if (readCardRestoreRecord(store, slot, record) && (record.pending || record.writtenBytes != record.expectedBytes)) {
        store.end(); response = String("{\"error\":\"Temporary file is incomplete: ") + record.name + "\"}"; return 409;
      }
    }
    store.end();
    if (!sdCardOnline || !solsticeLogStorage.begin(false)) { response = "{\"error\":\"Storage is unavailable. Logging remains paused.\"}"; return 503; } // Prove availability before changing persisted state.
    if (!clearCardRestoreRecords()) { response = "{\"error\":\"Temporary file progress could not be cleared safely\"}"; return 503; }
    if (!storeCardMaintenanceState(CardMaintenanceState::NORMAL, false)) {
      response = "{\"error\":\"Normal logging state could not be persisted and verified\"}"; return 503;
    }
    solsticeLogStorage.noteHistoryChange(); recoverArchiveSequence();
    flashLoggingOnline = true; lastLogMs = millis(); // Restore logging without formatting the recovery filesystem.
    response = String("{\"state\":\"normal\",\"logging_paused\":false,\"logging_online\":") + (flashLoggingOnline ? "true" : "false") + "}"; return flashLoggingOnline ? 200 : 503;
  }
  if (operation == "begin_restore") {
    if (cardMaintenanceState == CardMaintenanceState::RESTORING) { response = "{\"state\":\"restoring\",\"already_restoring\":true}"; return 200; }
    if (cardMaintenanceState != CardMaintenanceState::PAUSED && cardMaintenanceState != CardMaintenanceState::FAILED) {
      response = "{\"error\":\"Restore can begin only while paused or after a failed maintenance attempt\"}"; return 409;
    }
    if (!sdCardOnline) { response = "{\"error\":\"microSD memory card must be mounted before restore\"}"; return 503; }
    if (!clearCardRestoreRecords()) { response = "{\"error\":\"Old restore progress could not be cleared safely\"}"; return 503; }
    if (!storeCardMaintenanceState(CardMaintenanceState::RESTORING, cardMaintenanceFormatAttempted)) {
      response = "{\"error\":\"Restoring state could not be persisted and verified\"}"; return 503;
    }
    response = "{\"state\":\"restoring\"}"; return 200;
  }
  if (operation == "finish_restore") {
    if (cardMaintenanceState != CardMaintenanceState::RESTORING) { response = "{\"error\":\"Restore is not active\"}"; return 409; }
    if (!sdCardOnline) { response = "{\"error\":\"microSD memory card is offline\"}"; return 503; }
    static const char *required[] = {"events.jsonl", "events.1.jsonl", "trends.csv", "trends.1.csv", "daily.csv"};
    for (const char *name : required) {
      CardRestoreRecord record; size_t slot = 0;
      if (!findCardRestoreRecord(name, record, slot) || record.pending || record.writtenBytes != record.expectedBytes) {
        response = String("{\"error\":\"Required backup file is not fully restored: ") + name + "\"}"; return 409;
      }
      const String path = String("/") + name; File file = SD_MMC.open(path.c_str(), FILE_READ);
      const bool valid = file && file.size() == record.expectedBytes; if (file) file.close();
      if (!valid) { response = String("{\"error\":\"Restored file size does not match: ") + name + "\"}"; return 409; }
    }
    for (size_t slot = 0; slot < CARD_RESTORE_FILE_CAPACITY; ++slot) {
      CardRestoreRecord record;
      Preferences store;
      if (!store.begin("solstice", true)) { response = "{\"error\":\"Could not verify restore progress\"}"; return 503; }
      const bool present = readCardRestoreRecord(store, slot, record); store.end();
      if (present && (record.pending || record.writtenBytes != record.expectedBytes)) {
        response = String("{\"error\":\"Restore file is incomplete: ") + record.name + "\"}"; return 409;
      }
    }
    // Index files are derived from CSV byte offsets and are deliberately not
    // part of the required backup set. Rebuild them from restored data rather
    // than trusting metadata from a different card image.
    invalidateTrendHistoryIndexes();
    if (!storeCardMaintenanceState(CardMaintenanceState::NORMAL, false)) {
      response = "{\"error\":\"Normal logging state could not be persisted and verified\"}"; return 503;
    }
    if (!clearCardRestoreRecords())
      logEvent("warning", "configuration", "Completed restore progress could not be retired; startup will retry");
    solsticeLogStorage.noteHistoryChange(); recoverArchiveSequence();
    flashLoggingOnline = solsticeLogStorage.begin(false); // Preserve recovery data if the fallback filesystem cannot be mounted.
    lastLogMs = millis();
    response = "{\"state\":\"normal\",\"logging_paused\":false,\"archive_sequence_recovered\":true}"; return 200;
  }
  response = "{\"error\":\"Unknown storage maintenance operation\"}"; return 400;
}

uint16_t beginCardRestoreFile(const String &rawName, uint64_t expectedBytes, String &response) {
  HistoryStorageGuard storageGuard;
  if (!storageGuard.acquired()) { response = "{\"error\":\"Card storage is busy\"}"; return 503; }
  if (cardMaintenanceState != CardMaintenanceState::PAUSED && cardMaintenanceState != CardMaintenanceState::RESTORING) {
    response = "{\"error\":\"Restore files require paused or restoring state\"}"; return 409;
  }
  if (!sdCardOnline) { response = "{\"error\":\"microSD memory card is offline\"}"; return 503; }
  String path;
  if (!validCardRestoreName(rawName, path) || expectedBytes > UINT32_MAX) { response = "{\"error\":\"Filename or file size is outside the restore allow-list\"}"; return 400; }
  const String name = path.substring(1);
  CardRestoreRecord record; size_t slot = 0;
  if (findCardRestoreRecord(name, record, slot)) {
    if (record.expectedBytes != expectedBytes) { response = "{\"error\":\"Restore size differs from the saved file transaction\"}"; return 409; }
    if (!recoverCardRestorePending(record, slot, path)) { response = "{\"error\":\"Saved restore progress does not match the card file; refusing overwrite\"}"; return 409; }
    File file = SD_MMC.open(path.c_str(), FILE_READ);
    if (!file) { response = "{\"error\":\"Saved restore file is missing\"}"; return 409; }
    const uint64_t actualSize = file.size(); file.close();
    if (actualSize != record.writtenBytes) { response = "{\"error\":\"Card file length differs from the verified restore offset\"}"; return 409; }
    response = String("{\"name\":\"") + name + "\",\"expected_bytes\":" + static_cast<unsigned long long>(expectedBytes) +
        ",\"next_offset\":" + static_cast<unsigned long long>(record.writtenBytes) + ",\"resumed\":true}"; return 200;
  }
  if (SD_MMC.exists(path.c_str())) {
    response = "{\"error\":\"Card file already exists without a matching restore transaction; refusing to truncate or adopt it\"}"; return 409;
  }
  size_t freeSlot = CARD_RESTORE_FILE_CAPACITY;
  Preferences store;
  if (!store.begin("solstice", true)) { response = "{\"error\":\"Restore progress storage is unavailable\"}"; return 503; }
  for (size_t index = 0; index < CARD_RESTORE_FILE_CAPACITY; ++index) {
    char key[8]; cardRestoreKey(index, key, sizeof(key));
    if (!store.getBytesLength(key)) { freeSlot = index; break; }
  }
  store.end();
  if (freeSlot == CARD_RESTORE_FILE_CAPACITY) { response = "{\"error\":\"Restore transaction capacity is full\"}"; return 503; }
  File created = SD_MMC.open(path.c_str(), FILE_WRITE);
  if (!created) { response = "{\"error\":\"Could not create the missing restore file\"}"; return 500; }
  created.close();
  File verify = SD_MMC.open(path.c_str(), FILE_READ);
  const bool empty = verify && verify.size() == 0; if (verify) verify.close();
  if (!empty) { response = "{\"error\":\"New restore file did not verify as empty\"}"; return 500; }
  record = CardRestoreRecord{}; record.used = 1; record.expectedBytes = expectedBytes;
  strlcpy(record.name, name.c_str(), sizeof(record.name));
  if (!saveCardRestoreRecord(freeSlot, record)) {
    SD_MMC.remove(path.c_str()); // Remove only the empty file this request just created when its progress record cannot be committed.
    response = "{\"error\":\"Restore progress could not be persisted; empty file creation was rolled back\"}"; return 503;
  }
  solsticeLogStorage.noteHistoryChange();
  response = String("{\"name\":\"") + name + "\",\"expected_bytes\":" + static_cast<unsigned long long>(expectedBytes) +
      ",\"next_offset\":0,\"resumed\":false}"; return 201;
}

uint16_t restoreCardFileChunk(const String &rawName, uint64_t offset, const uint8_t *bytes, size_t length, String &response) {
  HistoryStorageGuard storageGuard;
  if (!storageGuard.acquired()) { response = "{\"error\":\"Card storage is busy\"}"; return 503; }
  if (cardMaintenanceState != CardMaintenanceState::PAUSED && cardMaintenanceState != CardMaintenanceState::RESTORING) {
    response = "{\"error\":\"Restore chunks require paused or restoring state\"}"; return 409;
  }
  if (!sdCardOnline) { response = "{\"error\":\"microSD memory card is offline\"}"; return 503; }
  String path;
  if (!validCardRestoreName(rawName, path) || !bytes || !length || length > CARD_RESTORE_CHUNK_LIMIT || offset > UINT32_MAX) {
    response = "{\"error\":\"Restore filename or chunk is outside the bounded allow-list\"}"; return 400;
  }
  const String name = path.substring(1);
  CardRestoreRecord record; size_t slot = 0;
  if (!findCardRestoreRecord(name, record, slot)) { response = "{\"error\":\"Restore file must be started before chunks arrive\"}"; return 404; }
  if (!recoverCardRestorePending(record, slot, path)) { response = "{\"error\":\"Interrupted restore chunk does not match the card; refusing to continue\"}"; return 409; }
  if (length > record.expectedBytes || offset > record.expectedBytes - length) { response = "{\"error\":\"Restore chunk exceeds the declared file size\"}"; return 416; }
  if (offset == record.lastChunkOffset && length == record.lastChunkLength && record.lastChunkLength) {
    if (cardRestoreFileMatches(path, offset, bytes, length)) {
      response = String("{\"name\":\"") + name + "\",\"next_offset\":" + static_cast<unsigned long long>(record.writtenBytes) + ",\"idempotent_retry\":true}"; return 200;
    }
    response = "{\"error\":\"Repeated restore chunk differs from bytes already on the card\"}"; return 409;
  }
  if (offset != record.writtenBytes) { response = "{\"error\":\"Restore chunks must be contiguous from the verified next offset\"}"; return 409; }
  record.pending = 1; record.pendingOffset = offset; record.pendingLength = static_cast<uint32_t>(length);
  record.pendingCrc = cardRestoreCrc32(bytes, length);
  if (!saveCardRestoreRecord(slot, record)) { response = "{\"error\":\"Pending chunk marker could not be persisted; card was not changed\"}"; return 503; }
  File file = SD_MMC.open(path.c_str(), FILE_APPEND);
  if (!file) { response = "{\"error\":\"Restore file could not be reopened for append\"}"; return 500; }
  const uint64_t actualSize = file.size();
  const size_t written = actualSize == offset ? file.write(bytes, length) : 0;
  file.flush(); file.close();
  if (written != length || !cardRestoreFileMatches(path, offset, bytes, length)) {
    response = "{\"error\":\"Restore chunk write or readback was incomplete; retry the same offset\"}"; return 500;
  }
  record.writtenBytes = offset + length; record.lastChunkOffset = offset;
  record.lastChunkLength = static_cast<uint32_t>(length); record.lastChunkCrc = record.pendingCrc;
  record.pending = 0; record.pendingLength = record.pendingCrc = 0;
  if (!saveCardRestoreRecord(slot, record)) { response = "{\"error\":\"Chunk is on the card but progress commit failed; retry the same offset\"}"; return 503; }
  response = String("{\"name\":\"") + name + "\",\"next_offset\":" + static_cast<unsigned long long>(record.writtenBytes) +
      ",\"expected_bytes\":" + static_cast<unsigned long long>(record.expectedBytes) +
      ",\"complete\":" + (record.writtenBytes == record.expectedBytes ? "true" : "false") + "}"; return 200;
}
// CARD_MAINTENANCE_API_END
