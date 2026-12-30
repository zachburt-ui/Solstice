/*
 * Victron controller and inverter support.
 *
 * Configured device records select each transport, protocol capability, stable
 * identity, and enabled state. Compiled support does not imply that any Victron
 * device is installed.
 */

/*
 * Victron encrypted BLE instant-readout receiver.
 *
 * Advertisements are accepted only from configured MAC addresses and decoded
 * with their pinned 128-bit advertisement keys. SmartSolar30 advertisements add
 * telemetry and reconnect resilience. SmartShunt data are
 * routed to the canonical DC-load/inverter branches or to an independent
 * stable-ID meter according to its monitored role: raw negative current means
 * load consumption and voltage is the branch's battery sense. Advertisement SOC
 * or temperature fields are consumed for frame alignment but intentionally never
 * enter BatteryState, because whole-bank battery measurements come from JBD. The
 * physical SmartShunt may still share its sensed voltage directly with native
 * SmartSolar30s over VE.Smart; that charger-to-charger feature requires no custom
 * ESP32 transport or control implementation here.
 */
#include <BLEDevice.h> // Bring in BLEDevice.h so this file can use its declarations.
#include <atomic>
#include <esp_heap_caps.h> // Prepare detached Victron runtime records in external RAM.
#include <esp_memory_utils.h> // Verify prepared vector allocations are actually in PSRAM.
#include <mbedtls/platform_util.h> // Clear prepared owner storage before releasing it.
#include <new> // Handle checked placement construction and allocation failure.
#include <sdkconfig.h> // Use the installed core's external-allocation threshold.
#include <tinycrypt/aes.h> // Decode small Victron advertisements without the shared hardware DMA path.
#include <host/ble_gap.h> // Use the installed ESP32-S3 NimBLE host without blocking BLEClient waits.
#include <host/ble_sm.h> // Supply the owner's PIN only to this connection's pairing request.
#include <host/ble_gatt.h>
#include <host/ble_att.h>
#include <host/ble_hs.h>
#include <host/ble_hs_id.h>
#include <host/ble_uuid.h>
#include <nimble/nimble_port.h>
#include <os/os_mbuf.h>
#include <freertos/queue.h>
#include <freertos/task.h>

bool smartSolar30ControlConnecting();
void observeSmartSolar30Address(const char *address, uint8_t type);

static BLEScan *sharedBleScanner = nullptr;
static std::atomic<bool> scanActive{false}; // Shared by the service loop and NimBLE scan completion.
enum class VictronScanAction : uint8_t { None, StartActive, StartPassive, StopForConnection, StopForWifi };
static std::atomic<VictronScanAction> pendingScanAction{VictronScanAction::None};
static ble_npl_event scanControlEvent{};
static ble_npl_eventq *scanHostQueue = nullptr;
static std::atomic<uint32_t> lastScanStartMs{0}, hotspotScanQuietSinceMs{0};
static std::atomic<uint32_t> hotspotFreshSamplesUntilMs{0};
static uint32_t lastHotspotScanCheckMs = 0;
static bool hotspotQuietExtensionCounted = false;
static void queueVictronScanAction(VictronScanAction action);
static uint32_t advertisementCount = 0;
static uint32_t lastAdvertisementMs = 0;
// Keep discovery listening continuously except for its bounded restart. The
// former two-second scan every five seconds produced measured >12-second
// SmartSolar packet gaps even though the receive queue dropped nothing.
constexpr uint32_t VICTRON_SCAN_CADENCE_MS = 1000;
constexpr uint32_t VICTRON_SCAN_DURATION_S = 10;
constexpr uint32_t VICTRON_SCAN_DURATION_MS = VICTRON_SCAN_DURATION_S * 1000UL;
constexpr uint32_t VICTRON_HOTSPOT_SCAN_QUIET_MS = VICTRON_SCAN_CADENCE_MS;
constexpr uint32_t VICTRON_HOTSPOT_SCAN_CHECK_MS = VICTRON_SCAN_CADENCE_MS / 4;
constexpr uint32_t VICTRON_HOTSPOT_MAX_SAMPLE_AGE_MS = CONTROLLER_STALE_MS / 4;
constexpr uint16_t VICTRON_BLE_ATT_MTU = 185;
static_assert(VICTRON_SCAN_CADENCE_MS < CONTROLLER_STALE_MS,
              "Victron scanner restart gate must stay inside telemetry freshness");
static_assert(VICTRON_SCAN_DURATION_MS + VICTRON_HOTSPOT_SCAN_QUIET_MS < CONTROLLER_STALE_MS,
              "A full Victron scan and its Wi-Fi interval must fit inside telemetry freshness");
// Reception evidence follows enabled configured Bluetooth identities.
struct VictronReceptionObservation {
  char id[24] = {};
  uint32_t packets = 0, encrypted = 0, decoded = 0, rejected = 0, otherPackets = 0;
  uint32_t shortPackets = 0, invalidKey = 0, keyMismatch = 0, recordTypeMismatch = 0; // Count wrong advertised layouts separately from invalid keys.
  uint32_t lastPacketMs = 0, lastDecodedMs = 0;
};
static std::vector<VictronReceptionObservation> victronReceptionObservations;
struct VictronScanObservation {
  uint32_t attempts = 0, started = 0, failed = 0, completed = 0;
  uint32_t hotspotAirtimeBreaks = 0, hotspotAirtimeExtendedBreaks = 0;
  uint32_t lastAttemptMs = 0, lastStartedMs = 0, lastCompletedMs = 0;
  uint32_t queueRepeated = 0; // Count identical retransmissions absorbed while the receive queue is full.
  uint32_t callbackStateLockRejections = 0;
  uint32_t queueEnqueued = 0, queueProcessed = 0, queueOverflow = 0, queueExpired = 0, queueOversized = 0, queueIdentityDrops = 0; // Distinguish device-change discards from expiry and overflow.
  uint32_t queueDepth = 0, queueHighWater = 0, queueLastAgeMs = 0, queueMaximumAgeMs = 0; // Retain the queue occupancy and packet-age evidence.
  uint32_t queueServiceCalls = 0, queueLastServiceMs = 0, queueMaximumServiceGapMs = 0; // Measure the actual serialized owner cadence independently from History worker timing.
};
static VictronScanObservation victronScanObservation;
static portMUX_TYPE victronReceptionMux = portMUX_INITIALIZER_UNLOCKED;
struct VictronQueuedAdvertisement {
  char address[18] = {};
  uint32_t receivedMs = 0;
  int16_t rssi = 0;
  uint8_t length = 0;
  uint8_t manufacturer[64] = {};
};
static std::array<VictronQueuedAdvertisement, 32> victronReceiveQueue{}; // Buffer the observed burst without allocating in the callback.
static size_t victronReceiveHead = 0;
static bool refreshQueuedRepeat(const VictronQueuedAdvertisement &incoming) { // Only called under the reception lock when all slots are occupied.
  for(size_t i=victronReceiveQueue.size();i>0;--i){ // Look for this sender's newest observation first, including across wraparound.
    auto &queued=victronReceiveQueue[(victronReceiveHead+i-1)%victronReceiveQueue.size()]; // Bound the callback to one pass over the existing ring.
    if(strcmp(queued.address,incoming.address))continue; // Other devices retain their place.
    if(queued.length!=incoming.length||memcmp(queued.manufacturer,incoming.manufacturer,queued.length))return false; // Do not suppress a change or a return to an older value.
    queued.receivedMs=incoming.receivedMs;queued.rssi=incoming.rssi; // Equivalent bytes were heard again with a newer time and signal level.
    return true; // Leave depth and displacement counts unchanged.
  } // Never conflate senders based on matching payloads.
  return false; // The normal admission path retains new data.
} // End the bounded duplicate check.
struct VictronQueueOverflowObservation { // Keep bounded sender attribution without retaining advertisement payloads.
  char address[18] = {}; // Retain only the normalized sender address needed for configured-device matching.
  uint32_t drops = 0; // Count packets displaced from this sender's queue slot.
}; // Do not retain keys, manufacturer bytes, or other private advertisement content.
static std::array<VictronQueueOverflowObservation, 16> victronQueueOverflowObservations{}; // Track the last sixteen distinct senders independently of queue depth.
static size_t victronQueueOverflowNext = 0; // Reuse the oldest sender slot when nearby traffic exceeds the table.
static void rememberVictronQueueOverflow(const char *address) { // Record the sender of the packet displaced by an overflow.
  if (!address || !address[0]) return; // Ignore malformed sender identities without changing queue behavior.
  for (VictronQueueOverflowObservation &entry : victronQueueOverflowObservations) { // Prefer an existing bounded sender record.
    if (!strcasecmp(entry.address, address)) { ++entry.drops; return; } // Attribute another displacement to the same sender.
  } // Allocate a slot only for a new sender.
  VictronQueueOverflowObservation &entry = victronQueueOverflowObservations[victronQueueOverflowNext]; // Select the bounded replacement slot.
  strlcpy(entry.address, address, sizeof(entry.address)); // Preserve only the normalized sender address for later registry matching.
  entry.drops = 1; // Start the displacement count for this sender.
  victronQueueOverflowNext = (victronQueueOverflowNext + 1) % victronQueueOverflowObservations.size(); // Advance the replacement cursor.
} // The caller holds victronReceptionMux while this table is updated.
static uint32_t victronQueueOverflowDropsForAddress(const char *address) { // Sum displaced packets for one configured sender.
  if (!address || !address[0]) return 0; // Treat an empty configured address as having no attributable drops.
  uint32_t drops = 0; // Accumulate only the bounded sender-table counts.
  for (const VictronQueueOverflowObservation &entry : victronQueueOverflowObservations) // Inspect each retained sender attribution.
    if (!strcasecmp(entry.address, address)) drops += entry.drops; // Match without exposing the address in the diagnostic response.
  return drops; // Return the sender-specific overflow count to the caller.
} // This helper requires victronReceptionMux when called against live table state.
struct VictronIgnoredSenders { // Remember a few nearby senders already ruled out by the configured device registry.
  struct Entry { char address[18] = {}; uint32_t generation = 0; }; // A settings change immediately makes an old rejection inapplicable.
  std::array<Entry, 8> entries{}; // An uncached or evicted address always proceeds through normal discovery and decoding.
  size_t next = 0; // Replace the oldest remembered sender on a miss.
  uint32_t skipped = 0; // Count packets kept out of the receive queue before decoding.
  bool contains(const char *address, uint32_t generation) const { // Caller holds the reception lock for both reads and writes.
    for (const Entry &entry : entries) if (entry.generation == generation && !strcmp(entry.address, address)) return true; // The host consistently supplies the same normalized address text.
    return false; // Allow any identity that was not excluded by this registry generation.
  }
  void remember(const char *address, uint32_t generation) { // Learn only from a lookup under the device registry's state mutex.
    if (contains(address, generation)) return; // An existing queued packet can arrive after the first lookup.
    Entry &entry = entries[next]; // Reuse bounded storage without allocating on either core.
    strlcpy(entry.address, address, sizeof(entry.address)); // Preserve the callback's exact address representation.
    entry.generation = generation; // Limit this exclusion to the current registry.
    next = (next + 1) % entries.size(); // Advance the replacement slot.
  }
}; // This filter is only an admission optimization and never authenticates a device.
static VictronIgnoredSenders victronIgnoredSenders; // Protect this shared filter with the same lock as the advertisement queue.
constexpr uint32_t VICTRON_RECEIVE_MAX_AGE_MS = 1000;
constexpr size_t VICTRON_RECEIVE_MAX_PER_PASS = 8;
static void scanComplete(BLEScanResults results);

class LsbBitReader { // Define the shared lsb bit reader data layout.
 public:
  LsbBitReader(const uint8_t *data, size_t length) : data_(data), length_(length) {}
  uint32_t readUnsigned(uint8_t bits) {
    uint32_t result = 0;
    for (uint8_t position = 0; position < bits; ++position) {
      if ((bitIndex_ >> 3) >= length_) return result;
      result |= ((data_[bitIndex_ >> 3] >> (bitIndex_ & 7)) & 1U) << position;
      ++bitIndex_; // Advance this counter for the next item or sample.
    }
    return result;
  }
  int32_t readSigned(uint8_t bits) {
    uint32_t value = readUnsigned(bits);
    return value & (1UL << (bits - 1)) ? static_cast<int32_t>(value - (1UL << bits)) : static_cast<int32_t>(value);
  }
 private:
  const uint8_t *data_;
  size_t length_;
  size_t bitIndex_ = 0;
};

static bool parseHexKey(const char *hex, uint8_t key[16]) {
  if (strlen(hex) != 32) return false;
  for (size_t index = 0; index < 16; ++index) {
    char part[3] = {hex[index * 2], hex[index * 2 + 1], 0};
    char *end = nullptr;
    long value = strtol(part, &end, 16);
    if (!end || *end) return false;
    key[index] = static_cast<uint8_t>(value);
  }
  return true;
}

static bool decryptVictron(const uint8_t *data, size_t length, const char *keyHex,
                           uint8_t *plain, size_t &plainLength) {
  if (length < 9 || data[0] != 0x10) return false;
  uint8_t key[16];
  if (!parseHexKey(keyHex, key) || data[7] != key[0]) return false;
  const uint16_t iv = data[5] | (data[6] << 8);
  const uint8_t *encrypted = data + 8;
  plainLength = min(length - 8, static_cast<size_t>(32));
  uint8_t counter[16] = {};
  counter[0] = static_cast<uint8_t>(iv);
  counter[1] = static_cast<uint8_t>(iv >> 8);
  struct tc_aes_key_sched_struct aes = {}; // Keep the software AES-128 schedule local to this advertisement.
  bool valid = tc_aes128_set_encrypt_key(&aes, key) == 1; // Prepare the pinned key using the SDK Bluetooth crypto implementation.
  for (size_t offset = 0; offset < plainLength; offset += 16) {
    uint8_t stream[16];
    if (!valid || tc_aes_encrypt(stream, counter, &aes) != 1) { valid = false; break; } // Stop decoding if the software AES block fails.
    size_t blockLength = min(static_cast<size_t>(16), plainLength - offset);
    for (size_t index = 0; index < blockLength; ++index) plain[offset + index] = encrypted[offset + index] ^ stream[index];
    for (size_t byte = 0; byte < sizeof(counter) && ++counter[byte] == 0; ++byte) {}
  }
  mbedtls_platform_zeroize(&aes, sizeof(aes)); // Erase the expanded advertisement key from the stack.
  mbedtls_platform_zeroize(key, sizeof(key)); // Erase the temporary raw advertisement key from the stack.
  return valid; // Publish a decoded advertisement only after every AES block succeeded.
}

static bool decodeObservedVictron(const uint8_t *data, size_t length, const ModularDeviceRecord &record,
                                 uint8_t *plain, size_t &plainLength, size_t minimumLength, uint32_t receivedMs) {
  // The caller owns stateMutex. Retired identities cannot accumulate across edits.
  auto found = std::find_if(victronReceptionObservations.begin(), victronReceptionObservations.end(),
      [&](const VictronReceptionObservation &entry) { return !strcmp(entry.id, record.id); });
  if (found == victronReceptionObservations.end()) {
    victronReceptionObservations.erase(std::remove_if(victronReceptionObservations.begin(), victronReceptionObservations.end(),
        [](const VictronReceptionObservation &entry) {
          const ModularDeviceRecord *current = findModularDevice(entry.id);
          return !current || !current->enabled || current->transport != ModularDeviceTransport::BLUETOOTH_LE ||
              (current->family != ModularDeviceFamily::VICTRON_SMARTSOLAR && current->family != ModularDeviceFamily::VICTRON_SMARTSHUNT);
        }), victronReceptionObservations.end());
    victronReceptionObservations.push_back(VictronReceptionObservation{});
    found = victronReceptionObservations.end() - 1;
    strlcpy(found->id, record.id, sizeof(found->id));
  }
  VictronReceptionObservation &observation = *found;
  ++observation.packets;
  observation.lastPacketMs = receivedMs;
  // Product announcements are radio evidence, not failed or fresh telemetry.
  if (!length || data[0] != 0x10) { ++observation.otherPackets; return false; }
  ++observation.encrypted;
  if (length >= 9) { // A complete header and at least one payload byte are present.
    const uint8_t expected = record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR ? 0x01 : 0x02; // The caller admits only configured solar chargers and battery monitors.
    if (data[4] != expected) { // The extra-data type selects the bit layout independently of the assigned device identity.
      ++observation.recordTypeMismatch; // Keep wrong layouts visible in Bluetooth diagnostics.
      ++observation.rejected; // Exclude these packets from accepted telemetry and freshness.
      return false; // Leave the last good decoder timestamp intact.
    } // The advertised layout matches the configured device.
  } // Let the existing short-header path count truncated frames.
  const bool decrypted = decryptVictron(data, length, record.keyHex, plain, plainLength); // Decrypt only a matching supported layout.
  if (!decrypted || plainLength < minimumLength) {
    ++observation.rejected;
    if (length < 9 || (decrypted && plainLength < minimumLength)) ++observation.shortPackets;
    else {
      uint8_t key[16];
      if (!parseHexKey(record.keyHex, key)) ++observation.invalidKey;
      else if (data[7] != key[0]) ++observation.keyMismatch;
    }
    return false;
  }
  ++observation.decoded;
  observation.lastDecodedMs = receivedMs;
  return true;
}

String victronReceptionJson() {
  portENTER_CRITICAL(&victronReceptionMux);
  const VictronScanObservation scan = victronScanObservation;
  const uint32_t unconfiguredSkipped = victronIgnoredSenders.skipped; // Read the admission counter in the same snapshot as the queue totals.
  portEXIT_CRITICAL(&victronReceptionMux);
  String result = String("{\"callback_state_lock_rejections\":") + scan.callbackStateLockRejections +
      ",\"scan\":{\"start_attempts\":" + scan.attempts + ",\"started\":" + scan.started +
      ",\"failed\":" + scan.failed + ",\"completed\":" + scan.completed +
      ",\"hotspot_airtime_breaks\":" + scan.hotspotAirtimeBreaks +
      ",\"hotspot_airtime_extended_breaks\":" + scan.hotspotAirtimeExtendedBreaks +
      ",\"wifi_airtime_breaks\":" + scan.hotspotAirtimeBreaks + ",\"wifi_airtime_extended_breaks\":" + scan.hotspotAirtimeExtendedBreaks + // Expose the same counters for either station or hotspot without breaking older diagnostics.
      ",\"last_attempt_ms\":" + (scan.lastAttemptMs ? String(scan.lastAttemptMs) : String("null")) +
      ",\"last_started_ms\":" + (scan.lastStartedMs ? String(scan.lastStartedMs) : String("null")) +
      ",\"last_completed_ms\":" + (scan.lastCompletedMs ? String(scan.lastCompletedMs) : String("null")) +
      "},\"queue\":{\"capacity\":" + String(victronReceiveQueue.size()) + ",\"depth\":" + scan.queueDepth +
      ",\"high_water\":" + scan.queueHighWater + ",\"enqueued\":" + scan.queueEnqueued +
      ",\"processed\":" + scan.queueProcessed + ",\"unconfigured_skipped\":" + unconfiguredSkipped + ",\"overflow_drops\":" + scan.queueOverflow + // Distinguish deliberate exclusions from displaced packets.
      ",\"repeated_packets\":" + scan.queueRepeated + // Separate identical retransmissions from lost observations.
      ",\"expired_drops\":" + scan.queueExpired + ",\"oversized_drops\":" + scan.queueOversized + ",\"identity_change_drops\":" + scan.queueIdentityDrops + // Report packets discarded at a device identity change separately.
      ",\"maximum_allowed_age_ms\":" + VICTRON_RECEIVE_MAX_AGE_MS +
      ",\"last_age_ms\":" + scan.queueLastAgeMs + ",\"maximum_age_ms\":" + scan.queueMaximumAgeMs +
      ",\"service_calls\":" + scan.queueServiceCalls + ",\"last_service_ms\":" + (scan.queueLastServiceMs ? String(scan.queueLastServiceMs) : String("null")) +
      ",\"maximum_service_gap_ms\":" + scan.queueMaximumServiceGapMs + "},\"devices\":{";
  bool first = true;
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled || record.transport != ModularDeviceTransport::BLUETOOTH_LE ||
        (record.family != ModularDeviceFamily::VICTRON_SMARTSOLAR && record.family != ModularDeviceFamily::VICTRON_SMARTSHUNT)) continue;
    VictronReceptionObservation observation;
    uint32_t queueOverflowDrops = 0; // Read sender attribution under the same lock used by the BLE callback.
    portENTER_CRITICAL(&victronReceptionMux); // Protect the bounded overflow attribution table during the snapshot.
    queueOverflowDrops = victronQueueOverflowDropsForAddress(record.address); // Map the retained sender to this configured device without exposing its address.
    portEXIT_CRITICAL(&victronReceptionMux); // Release the callback lock before constructing the response text.
    for (const auto &entry : victronReceptionObservations) if (!strcmp(entry.id, record.id)) { observation = entry; break; }
    if (!first) result += ','; first = false;
    result += String('"') + jsonEscape(record.id) + "\":{\"manufacturer_packets\":" + observation.packets +
        ",\"encrypted_packets\":" + observation.encrypted + ",\"decoded\":" + observation.decoded +
        ",\"rejected\":" + observation.rejected + ",\"other_packets\":" + observation.otherPackets +
        ",\"short_packets\":" + observation.shortPackets + ",\"invalid_key\":" + observation.invalidKey +
        ",\"key_mismatch\":" + observation.keyMismatch + ",\"record_type_mismatch\":" + observation.recordTypeMismatch + // Separate wrong layouts from wrong key bytes.
        ",\"queue_overflow_drops\":" + queueOverflowDrops + // Attribute displaced receive packets to this configured sender where its address remains configured.
        ",\"last_packet_ms\":" + (observation.lastPacketMs ? String(observation.lastPacketMs) : String("null")) +
        ",\"last_decoded_ms\":" + (observation.lastDecodedMs ? String(observation.lastDecodedMs) : String("null")) +
        ",\"decoded_age_s\":" + (observation.lastDecodedMs ? String((millis() - observation.lastDecodedMs) / 1000UL) : String("null")) + '}';
  }
  return result + "}}";
}

static DcLoadMeterState *smartShuntState(size_t role) { // Return the configured branch state for one SmartShunt role.
  return role == 0 ? &dcLoadMeterState : &inverterLoadMeterState;
}

static const char *smartShuntMacForRole(size_t role) { // Return the configured identity for one SmartShunt role.
  return role == 0 ? controllerConfig.smartShuntMac : controllerConfig.inverterShuntMac;
}

static const char *smartShuntKey(size_t role) { // Return the configured advertisement key for one SmartShunt role.
  return role == 0 ? controllerConfig.smartShuntKeyHex : controllerConfig.inverterShuntKeyHex;
}

static void setVictronReceivedValue(TimedValue &value, float nextValue, uint32_t receivedMs) {
  value.set(nextValue);
  value.sampleMs = receivedMs; // Queue processing never makes an earlier radio sample newer.
}
static bool victronSampleIsNewer(uint32_t candidateMs, uint32_t currentMs) {
  return candidateMs && (!currentMs || static_cast<int32_t>(candidateMs - currentMs) > 0);
}
static bool setVictronReceivedValueIfNewer(TimedValue &value, float nextValue, uint32_t receivedMs) {
  if (!isfinite(nextValue) || (value.valid && !victronSampleIsNewer(receivedMs, value.sampleMs))) return false;
  setVictronReceivedValue(value, nextValue, receivedMs);
  return true;
}
static uint32_t victronOlderSampleMs(uint32_t nowMs, uint32_t firstMs, uint32_t secondMs) {
  return static_cast<uint32_t>(nowMs - firstMs) >= static_cast<uint32_t>(nowMs - secondMs) ? firstMs : secondMs;
}

static void decodeShuntMeasurements(const uint8_t *plain, size_t length, DcLoadMeterState *meter, uint32_t receivedMs, bool reversed) {
  if (!meter || length < 15) return;
  LsbBitReader bits(plain, length);
  const uint32_t remainingMinutes = bits.readUnsigned(16);
  const int32_t voltage = bits.readSigned(16);
  const uint32_t alarm = bits.readUnsigned(16);
  const uint32_t auxiliary = bits.readUnsigned(16);
  const uint32_t auxiliaryMode = bits.readUnsigned(2);
  // Preserve the unsigned wire value long enough to detect Victron's all-ones
  // unavailable sentinel before sign extension turns it into -1.
  const uint32_t rawCurrent = bits.readUnsigned(22);
  const int32_t wireCurrent = (rawCurrent & (1UL << 21))
                              ? static_cast<int32_t>(rawCurrent) - (1L << 22)
                              : static_cast<int32_t>(rawCurrent);
  const int32_t current = reversed ? -wireCurrent : wireCurrent; // Apply the configured direction exactly once to instantaneous current.
  const uint32_t consumedAh = bits.readUnsigned(20);
  const uint32_t soc = bits.readUnsigned(10);
  (void)remainingMinutes; (void)alarm; (void)auxiliary; (void)auxiliaryMode;
  (void)consumedAh; // This counter is distinct from measured battery percentage.
  if (soc<=1000U) setVictronReceivedValue(meter->socPct, soc/10.0f, receivedMs); // Record a measured 0 to 100 percent only.
  else meter->socPct.valid=false; // An unsynchronised monitor cannot supply a current charge level.
  if (voltage != 0x7FFF) setVictronReceivedValue(meter->voltageSenseV, voltage / 100.0f, receivedMs);
  if (voltage != 0x7FFF && rawCurrent != 0x3FFFFF) {
    if (!meter->firstResponseMs) meter->firstResponseMs = receivedMs;
    if (meter->lastResponseMs && receivedMs - meter->lastResponseMs > BATTERY_STALE_MS) ++meter->sampleRecoveries;
    meter->lastResponseMs = receivedMs;
  }
  if (rawCurrent != 0x3FFFFF) setVictronReceivedValue(meter->currentA, current / 1000.0f, receivedMs);
}

// Extra circuits retain their own physical identity and never replace the whole-camper load boundary.
struct AdditionalShuntState {
  char id[24] = {};
  DcLoadMeterState meter;
  RadioSignal signal;
  uint32_t decoded = 0, rejected = 0;
};
static std::vector<AdditionalShuntState> additionalShunts;

struct ConfiguredVictronSignal {
  char id[24] = {};
  RadioSignal signal;
};
static std::vector<ConfiguredVictronSignal> configuredVictronSignals;

struct PreparedVictronRuntime { // Keep detached BLE observation vectors under their protocol owner's control.
  std::vector<AdditionalShuntState> shunts; // Preallocate additional shunts before changing the device registry.
  std::vector<ConfiguredVictronSignal> signals; // Preallocate signal slots for enabled Victron Bluetooth identities.
  std::vector<VictronReceptionObservation> observations; // Preallocate reception slots for the same identities.
  bool identitiesChanged = false; // Track whether queued packets must be retired at the registry exchange.
};
static bool preparedVictronBleDevice(const ModularDeviceRecord &record) { return record.used && record.enabled && record.transport == ModularDeviceTransport::BLUETOOTH_LE && (record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR || record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT); } // Match the existing advertisement consumer's eligible devices.
static bool preparedAdditionalShunt(const ModularDeviceRecord &record) { return preparedVictronBleDevice(record) && record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT && smartShuntRoleIsIndependent(record.role); } // Select every independently tracked new or legacy shunt role.
struct VictronPsramReserve { template <typename T> static bool reserve(std::vector<T> &values, size_t count) { // Keep the template inside a type so Arduino does not generate an invalid prototype.
  if (!count) return true; // An empty vector does not need an allocation.
#if defined(CONFIG_SPIRAM_USE_MALLOC) && defined(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) // Require the installed allocator's known external-memory policy.
  const size_t minimum = static_cast<size_t>(CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) / sizeof(T) + 1U, capacity = count > minimum ? count : minimum; // Request enough storage for ordinary malloc to prefer PSRAM.
  if (capacity > values.max_size() || capacity > SIZE_MAX / sizeof(T) || heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) < capacity * sizeof(T)) return false; // Reject overflow and unavailable external memory.
  try { values.reserve(capacity); } catch (const std::bad_alloc &) { return false; } // Leave the live vectors unchanged on allocation failure.
  return values.data() && esp_ptr_external_ram(values.data()); // Refuse an allocation that fell back into internal network RAM.
#else // Do not assume another core's malloc behavior.
  return false; // Keep current runtime ownership intact until allocation policy is known.
#endif
} };
PreparedVictronRuntime *prepareVictronRuntime(const ModularDeviceRecord *records, size_t count) { // Build empty observation slots before a settings transaction can publish.
  if (!records && count) return nullptr; // Reject an inconsistent detached registry.
  void *memory = heap_caps_malloc(sizeof(PreparedVictronRuntime), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (!memory) return nullptr; // Allocate the owner itself in PSRAM.
  PreparedVictronRuntime *prepared = new (memory) PreparedVictronRuntime(); // Construct detached vectors without changing live BLE state.
  size_t devices = 0, shunts = 0; for (size_t index = 0; index < count; ++index) { if (preparedVictronBleDevice(records[index])) ++devices; if (preparedAdditionalShunt(records[index])) ++shunts; } // Count actual configured Bluetooth devices and independent shunts.
  if (!VictronPsramReserve::reserve(prepared->signals, devices) || !VictronPsramReserve::reserve(prepared->observations, devices) || !VictronPsramReserve::reserve(prepared->shunts, shunts)) { destroyVictronRuntime(prepared); return nullptr; } // Release every candidate if any required vector cannot be reserved.
  for (size_t index = 0; index < count; ++index) { // Populate bounded slots without further allocation.
    const ModularDeviceRecord &record = records[index]; if (!preparedVictronBleDevice(record)) continue; // Skip non-Victron and disabled records.
    prepared->signals.emplace_back(); strlcpy(prepared->signals.back().id, record.id, sizeof(prepared->signals.back().id)); // Start with no signal observation for this identity.
    prepared->observations.emplace_back(); strlcpy(prepared->observations.back().id, record.id, sizeof(prepared->observations.back().id)); // Start with no decoded reception evidence.
    if (preparedAdditionalShunt(record)) { prepared->shunts.emplace_back(); strlcpy(prepared->shunts.back().id, record.id, sizeof(prepared->shunts.back().id)); } // Start additional measurement state as unavailable until a real packet arrives.
  }
  return prepared; // Return only a complete detached runtime owner.
}
void captureVictronRuntime(PreparedVictronRuntime *prepared, const ModularDeviceRecord *records, size_t count) { // Refresh prepared observations while the caller holds the shared state mutex.
  if (!prepared || (!records && count)) return; // Ignore an invalid or absent detached registry.
  prepared->identitiesChanged = false; // Recalculate queue invalidation against the current live registry.
  for (const ModularDeviceRecord &old : modularDevices) { // Check whether an existing BLE identity was removed or changed.
    if (!preparedVictronBleDevice(old)) continue; // Only the Victron advertisement receiver owns these queued packets.
    const ModularDeviceRecord *next = nullptr; for (size_t index = 0; index < count; ++index) if (!strcmp(records[index].id, old.id)) { next = &records[index]; break; } // Find the same stable ID in the complete proposed registry.
    if (!next || !preparedVictronBleDevice(*next) || !sameModularTransportIdentity(old, *next) || strcmp(old.role, next->role)) prepared->identitiesChanged = true; // Retire old packets when their physical owner or purpose changes.
  }
  for (size_t index = 0; index < count; ++index) { // Compare each proposed BLE record with its currently active identity.
    const ModularDeviceRecord &next = records[index]; if (!preparedVictronBleDevice(next)) continue; // Ignore records outside the BLE receiver.
    const ModularDeviceRecord *old = findModularDevice(next.id); if (!old || !sameModularTransportIdentity(*old, next) || strcmp(old->role, next.role)) { prepared->identitiesChanged = true; continue; } // Never carry evidence across a new or changed physical identity or measurement purpose.
    for (ConfiguredVictronSignal &destination : prepared->signals) if (!strcmp(destination.id, next.id)) { for (const ConfiguredVictronSignal &source : configuredVictronSignals) if (!strcmp(source.id, next.id)) { destination = source; break; } break; } // Preserve a current signal observation when one exists.
    for (VictronReceptionObservation &destination : prepared->observations) if (!strcmp(destination.id, next.id)) { for (const VictronReceptionObservation &source : victronReceptionObservations) if (!strcmp(source.id, next.id)) { destination = source; break; } break; } // Preserve reception counters only for the unchanged device.
    for (AdditionalShuntState &destination : prepared->shunts) if (!strcmp(destination.id, next.id)) { for (const AdditionalShuntState &source : additionalShunts) if (!strcmp(source.id, next.id)) { destination = source; break; } break; } // Preserve an unchanged additional shunt's real readings.
  }
}
void swapVictronRuntime(PreparedVictronRuntime *prepared) { // Exchange prepared vectors after the registry changes under the state mutex.
  if (!prepared) return; // Ignore an absent prepared owner.
  additionalShunts.swap(prepared->shunts); configuredVictronSignals.swap(prepared->signals); victronReceptionObservations.swap(prepared->observations); // Replace all observation vectors without allocation.
  if (prepared->identitiesChanged) { portENTER_CRITICAL(&victronReceptionMux); victronScanObservation.queueIdentityDrops += victronScanObservation.queueDepth; victronReceiveHead = 0; victronScanObservation.queueDepth = 0; // Flush packets owned by the old identities.
    victronQueueOverflowObservations={};victronQueueOverflowNext=0; // Never credit a replacement device with its predecessor's drops.
    portEXIT_CRITICAL(&victronReceptionMux); // Resume reception with the new registry.
  } // Preserve loss counters when device identity is unchanged. // Drop queued pre-change packets and count them without mislabeling expiry.
}
void destroyVictronRuntime(PreparedVictronRuntime *prepared) { if (!prepared) return; prepared->~PreparedVictronRuntime(); mbedtls_platform_zeroize(prepared, sizeof(PreparedVictronRuntime)); heap_caps_free(prepared); } // Release whichever detached vectors remain after cancellation or exchange.

static RadioSignal &configuredVictronSignal(const char *id) {
  for (auto &entry : configuredVictronSignals) if (!strcmp(entry.id,id)) return entry.signal;
  configuredVictronSignals.push_back(ConfiguredVictronSignal{});
  strlcpy(configuredVictronSignals.back().id,id,sizeof(configuredVictronSignals.back().id));
  return configuredVictronSignals.back().signal;
}

String configuredVictronRadioSignalsJson() {
  String output = "{"; bool first = true;
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled || (record.family != ModularDeviceFamily::VICTRON_SMARTSOLAR && record.family != ModularDeviceFamily::VICTRON_SMARTSHUNT)) continue;
    const RadioSignal *signal = nullptr;
    for (const auto &entry : configuredVictronSignals) if (!strcmp(entry.id,record.id)) { signal=&entry.signal; break; }
    if (!first) output += ','; first = false;
    output += String('"') + record.id + "\":{\"seen\":" + (signal&&signal->valid ? "true" : "false") +
        ",\"rssi_dbm\":" + (signal&&signal->valid ? String(signal->rssiDbm) : String("null")) +
        ",\"age_s\":" + (signal&&signal->valid ? String((millis()-signal->sampleMs)/1000UL) : String("null")) + "}";
  }
  return output + '}';
}

DcLoadMeterState *configuredShuntMeter(const char *id) {
  const ModularDeviceRecord *record = findModularDevice(id);
  if (!record || !record->enabled || record->family != ModularDeviceFamily::VICTRON_SMARTSHUNT) return nullptr;
  if (record->transport!=ModularDeviceTransport::BLUETOOTH_LE || !record->address[0] || !record->keyHex[0]) return nullptr; // Skip disabled or incomplete Bluetooth connections.
  if (smartShuntRoleIsCamperDc(record->role)) return &dcLoadMeterState; // Route the enabled registry owner after matching the advertisement.
  if (smartShuntRoleIsInverterDc(record->role)) return &inverterLoadMeterState; // Do not gate the registered meter on an old settings mirror.
  for (auto &entry : additionalShunts) if (!strcmp(entry.id, id)) return &entry.meter;
  return nullptr;
}
void forgetAdditionalShunt(const char *id) {
  additionalShunts.erase(std::remove_if(additionalShunts.begin(), additionalShunts.end(),
      [&](const AdditionalShuntState &entry) { return !strcmp(entry.id, id); }), additionalShunts.end());
}
String additionalShuntsJson() {
  String output = "["; bool first = true;
  for (const auto &entry : additionalShunts) {
    const ModularDeviceRecord *record = findModularDevice(entry.id);
    if (!record || !record->enabled) continue;
    if (!first) output += ','; first = false;
    const bool fresh = entry.meter.fresh();
    const bool bankSoc = !strcmp(record->role,"Battery bank") && entry.meter.socPct.fresh(BATTERY_STALE_MS); // A circuit shunt must never become the bank gauge.
    const float signedPowerW = fresh ? entry.meter.voltageSenseV.value * entry.meter.currentA.value : NAN; // Preserve signed instantaneous power with positive charging direction.
    output += String("{\"id\":\"") + entry.id + "\",\"monitored_role\":\"" + modularJsonEscape(record->role) + "\",\"shunt_rating_a\":" + String(record->shuntRatingA, 3) + ",\"shunt_orientation\":\"" + (record->shuntReversed ? "reversed" : "normal") + "\",\"fresh\":" + (fresh ? "true" : "false") +
        ",\"voltage_sense_v\":" + (fresh ? String(entry.meter.voltageSenseV.value, 3) : String("null")) +
        ",\"soc_pct\":" + (bankSoc ? String(entry.meter.socPct.value, 1) : String("null")) + // Keep unavailable readings explicit.
        ",\"current_a\":" + (fresh ? String(entry.meter.currentA.value, 3) : String("null")) +
        ",\"power_w\":" + (fresh ? String(signedPowerW, 3) : String("null")) +
        ",\"load_current_a\":" + (fresh ? String(max(0.0f, -entry.meter.currentA.value), 3) : String("null")) +
        ",\"load_power_w\":" + (fresh ? String(entry.meter.powerW(), 3) : String("null")) +
        ",\"first_response_ms\":" + entry.meter.firstResponseMs + ",\"sample_recoveries\":" + entry.meter.sampleRecoveries +
        ",\"decoded\":" + entry.decoded + ",\"rejected\":" + entry.rejected +
        ",\"rssi_dbm\":" + (entry.signal.valid ? String(entry.signal.rssiDbm) : String("null")) + "}";
  }
  return output + ']';
}
static void decodeSmartShunt(const uint8_t *plain, size_t length, size_t role) {
  if (role >= SMARTSHUNT_COUNT || (role == 1 && !controllerConfig.inverterShuntEnabled)) return;
  const char *configuredAddress = role == 0 ? controllerConfig.smartShuntMac : controllerConfig.inverterShuntMac; const ModularDeviceRecord *owner = nullptr; // Resolve the canonical owner by its assigned role and exact configured address.
  for (const auto &record : modularDevices) if (record.used && record.enabled && record.family == ModularDeviceFamily::VICTRON_SMARTSHUNT && (role == 0 ? smartShuntRoleIsCamperDc(record.role) : smartShuntRoleIsInverterDc(record.role)) && !strcasecmp(record.address, configuredAddress)) { owner = &record; break; } // Avoid hardcoded replacement identities.
  decodeShuntMeasurements(plain, length, smartShuntState(role), millis(), owner && owner->shuntReversed); // Do not apply orientation to SOC or any other decoded fields.
}

static void decodeSolarMeasurements(const uint8_t *plain, size_t length, const char *id, const char *name, const char *serial, uint32_t receivedMs) {
  if (length < 12) return;
  LsbBitReader bits(plain, length);
  const uint32_t stage = bits.readUnsigned(8);
  const uint32_t error = bits.readUnsigned(8);
  const int32_t voltage = bits.readSigned(16);
  const int32_t current = bits.readSigned(16);
  const uint32_t yield = bits.readUnsigned(16);
  const uint32_t power = bits.readUnsigned(16);
  bits.readUnsigned(9);
  ControllerState *state = upsertController(id, ChargerKind::SMARTSOLAR30, name);
  if (!state) return;
  // BLE advertisements do not contain the product serial. Restore the
  // commissioned serial so reconnects resolve to the same pinned charger
  // identity without requiring a reboot or manual action.
  if (serial && serial[0])
    strlcpy(state->serial, serial, sizeof(state->serial)); // Copy or format text while respecting the destination buffer size.
  if (voltage != 0x7FFF) setVictronReceivedValueIfNewer(state->batteryVoltageV, voltage / 100.0f, receivedMs);
  if (current != 0x7FFF) setVictronReceivedValueIfNewer(state->chargeCurrentA, current / 10.0f, receivedMs);
  if (yield != 0xFFFF) setVictronReceivedValueIfNewer(state->dailyYieldKwh, yield * 0.01f, receivedMs);
  if (power != 0xFFFF) setVictronReceivedValueIfNewer(state->pvPowerW, power, receivedMs);
  if (state->batteryVoltageV.valid && state->chargeCurrentA.valid)
    setVictronReceivedValueIfNewer(state->chargePowerW,
      max(0.0f, state->batteryVoltageV.value * state->chargeCurrentA.value),
      victronOlderSampleMs(millis(), state->batteryVoltageV.sampleMs, state->chargeCurrentA.sampleMs));
  const bool responseIsNewer = victronSampleIsNewer(receivedMs, state->lastResponseMs);
  if (responseIsNewer) {
    switch (stage) { // Select the behavior for the current state or protocol value.
      case 0: state->stage = ChargeStage::OFF; break; // Handle this specific protocol or state value.
      case 2: state->stage = ChargeStage::FAULT; break; // Handle this specific protocol or state value.
      case 3: state->stage = ChargeStage::BULK; break; // Handle this specific protocol or state value.
      case 4: state->stage = ChargeStage::ABSORPTION; break; // Handle this specific protocol or state value.
      case 5: state->stage = ChargeStage::FLOAT; break; // Handle this specific protocol or state value.
      case 6: state->stage = ChargeStage::STORAGE; break; // Handle this specific protocol or state value.
      case 7: state->stage = ChargeStage::EQUALIZE; break; // Handle this specific protocol or state value.
      default: state->stage = ChargeStage::UNKNOWN; break; // Handle a value that has no dedicated case.
    }
    state->faultBits = error == 0xFF ? 0 : error;
    if (!state->firstResponseMs) state->firstResponseMs = receivedMs;
    if (state->lastResponseMs && receivedMs - state->lastResponseMs > CONTROLLER_STALE_MS) ++state->sampleRecoveries;
    state->lastResponseMs = state->lastSeenMs = receivedMs;
    state->health = state->faultBits ? DeviceHealth::FAULTED : DeviceHealth::ONLINE; // Valid telemetry establishes health independently of the separate authenticated-control session.
  }
}

class SolsticeAdvertisementCallbacks : public BLEAdvertisedDeviceCallbacks { // Define the shared Solstice advertisement callbacks data layout.
  void onResult(BLEAdvertisedDevice device) override {
    ++advertisementCount; // Advance this counter for the next item or sample.
    lastAdvertisementMs = millis(); // Use elapsed milliseconds since boot to track timing without waiting.
    anyBluetoothSignal.set(device.getRSSI()); // Measure general radio reach without assigning an unknown advertisement to a configured device.
    handleJbdAdvertisement(device); // Handle jbd advertisement.
    observeRenogyAdvertisement(device); // An inverter can advertise its name without a manufacturer payload.
    if (!device.haveManufacturerData()) return;
    const String address = device.getAddress().toString().c_str();
    observeSmartSolar30Address(address.c_str(), device.getAddressType()); // Copy measured address type for the dedicated control worker.
    portENTER_CRITICAL(&victronReceptionMux); // Consult only bounded callback-owned state after servicing JBD and address discovery.
    const bool skip = victronIgnoredSenders.contains(address.c_str(), morningstarRegistryEpoch()); // The shared registry epoch changes on every device addition, removal, edit or SD replacement.
    if (skip) ++victronIgnoredSenders.skipped; // Keep ignored traffic visible without charging a queue slot or copying payload bytes.
    portEXIT_CRITICAL(&victronReceptionMux); // Release the queue lock before accessing manufacturer data.
    if (skip) return; // Known unrelated senders have no Victron reception or signal consumers.
    String manufacturer = device.getManufacturerData();
    VictronQueuedAdvertisement packet;
    if (manufacturer.length() > sizeof(packet.manufacturer)) {
      portENTER_CRITICAL(&victronReceptionMux); ++victronScanObservation.queueOversized; portEXIT_CRITICAL(&victronReceptionMux);
      return;
    }
    strlcpy(packet.address, address.c_str(), sizeof(packet.address));
    packet.receivedMs = lastAdvertisementMs;
    packet.rssi = device.getRSSI();
    packet.length = manufacturer.length();
    memcpy(packet.manufacturer, manufacturer.c_str(), packet.length);
    // Copy only: the Bluetooth host never waits for the product-state owner.
    portENTER_CRITICAL(&victronReceptionMux);
    if (victronScanObservation.queueDepth == victronReceiveQueue.size()) {
      if(refreshQueuedRepeat(packet)){ // Do not discard a distinct packet for a byte-identical repeat.
        ++victronScanObservation.queueRepeated; // A refreshed slot is not another queued packet.
        portEXIT_CRITICAL(&victronReceptionMux);return; // Finish without changing head or depth.
      } // Preserve normal queue behavior for different readings.
      rememberVictronQueueOverflow(victronReceiveQueue[victronReceiveHead].address); // Attribute the exact oldest packet before it is displaced.
      victronReceiveHead = (victronReceiveHead + 1) % victronReceiveQueue.size();
      --victronScanObservation.queueDepth;
      ++victronScanObservation.queueOverflow; // Retain the newest radio evidence during a long consumer delay.
    }
    victronReceiveQueue[(victronReceiveHead + victronScanObservation.queueDepth) % victronReceiveQueue.size()] = packet;
    ++victronScanObservation.queueDepth; ++victronScanObservation.queueEnqueued;
    victronScanObservation.queueHighWater = max(victronScanObservation.queueHighWater, victronScanObservation.queueDepth);
    portEXIT_CRITICAL(&victronReceptionMux);
  }
};

static void serviceVictronAdvertisements() {
  // Called by the control loop under stateMutex; all registry lookup and decode work stays with that owner.
  const uint32_t serviceStartedMs = millis(); // Timestamp the actual queue-service entry, including any wait before this owner ran.
  portENTER_CRITICAL(&victronReceptionMux); // Protect the cadence counters shared with the BLE callback diagnostics.
  if (victronScanObservation.queueLastServiceMs) victronScanObservation.queueMaximumServiceGapMs = max(victronScanObservation.queueMaximumServiceGapMs, serviceStartedMs - victronScanObservation.queueLastServiceMs); // Capture the longest interval during which the serialized owner did not service this queue.
  victronScanObservation.queueLastServiceMs = serviceStartedMs; // Preserve the newest queue-service entry time.
  ++victronScanObservation.queueServiceCalls; // Count each bounded service entry independently from processed packets.
  portEXIT_CRITICAL(&victronReceptionMux); // Release the short instrumentation lock before decoding any packet.
  for (size_t processed = 0; processed < VICTRON_RECEIVE_MAX_PER_PASS; ++processed) {
    VictronQueuedAdvertisement packet;
    portENTER_CRITICAL(&victronReceptionMux);
    if (!victronScanObservation.queueDepth) { portEXIT_CRITICAL(&victronReceptionMux); break; }
    packet = victronReceiveQueue[victronReceiveHead];
    victronReceiveHead = (victronReceiveHead + 1) % victronReceiveQueue.size();
    --victronScanObservation.queueDepth;
    portEXIT_CRITICAL(&victronReceptionMux);
    const uint32_t ageMs = millis() - packet.receivedMs;
    const bool expired = ageMs > VICTRON_RECEIVE_MAX_AGE_MS;
    portENTER_CRITICAL(&victronReceptionMux);
    victronScanObservation.queueLastAgeMs = ageMs;
    victronScanObservation.queueMaximumAgeMs = max(victronScanObservation.queueMaximumAgeMs, ageMs);
    if (expired) ++victronScanObservation.queueExpired;
    else ++victronScanObservation.queueProcessed;
    portEXIT_CRITICAL(&victronReceptionMux);
    if (expired) continue;
    const uint8_t *raw = packet.manufacturer;
    size_t length = packet.length;
    if (length >= 2 && raw[0] == 0xE1 && raw[1] == 0x02) { raw += 2; length -= 2; }
    uint8_t plain[32]; size_t plainLength = 0;
    const ModularDeviceRecord *record = findModularBluetoothDevice(packet.address);
    if (!record || !preparedVictronBleDevice(*record)) { // Device identity lookup remains on the control task under the state mutex.
      portENTER_CRITICAL(&victronReceptionMux); // Publish a verified negative lookup to the Bluetooth host.
      victronIgnoredSenders.remember(packet.address, morningstarRegistryEpoch()); // Re-admit this address automatically if the registry changes.
      portEXIT_CRITICAL(&victronReceptionMux);
      continue; // Keep every manufacturer format from configured Victron devices on its original path.
    }
    if (record && (record->family == ModularDeviceFamily::VICTRON_SMARTSOLAR || record->family == ModularDeviceFamily::VICTRON_SMARTSHUNT)) {
      RadioSignal &signal = configuredVictronSignal(record->id);
      signal.set(packet.rssi); signal.sampleMs = packet.receivedMs;
    }
    if (record && record->family == ModularDeviceFamily::VICTRON_SMARTSOLAR) {
      if (decodeObservedVictron(raw, length, *record, plain, plainLength, 12, packet.receivedMs))
        decodeSolarMeasurements(plain, plainLength, record->id, record->name, record->serial, packet.receivedMs);
    }
    if (record && record->family == ModularDeviceFamily::VICTRON_SMARTSHUNT) {
      DcLoadMeterState *meter = configuredShuntMeter(record->id);
      AdditionalShuntState *extra = nullptr;
      if (meter != &dcLoadMeterState && meter != &inverterLoadMeterState) {
        // An existing additional meter still needs its owning signal and counters.
        auto found = std::find_if(additionalShunts.begin(), additionalShunts.end(),
            [&](const AdditionalShuntState &entry) { return !strcmp(entry.id, record->id); });
        if (found == additionalShunts.end()) { additionalShunts.push_back(AdditionalShuntState{}); found = additionalShunts.end()-1; strlcpy(found->id, record->id, sizeof(found->id)); }
        extra = &*found; meter = &extra->meter;
      }
      RadioSignal &signal = meter == &dcLoadMeterState ? smartShuntBluetoothSignals[0] :
          meter == &inverterLoadMeterState ? smartShuntBluetoothSignals[1] : extra->signal;
      signal.set(packet.rssi); signal.sampleMs = packet.receivedMs;
      if (decodeObservedVictron(raw, length, *record, plain, plainLength, 15, packet.receivedMs)) {
        decodeShuntMeasurements(plain, plainLength, meter, packet.receivedMs, record->shuntReversed); if (extra) ++extra->decoded;
      } else if (extra && length && raw[0] == 0x10) ++extra->rejected;
    }
  }
}

static SolsticeAdvertisementCallbacks advertisementCallbacks;

static void scanComplete(BLEScanResults results) {
  (void)results;
  const uint32_t completedMs = millis();
  portENTER_CRITICAL(&victronReceptionMux);
  ++victronScanObservation.completed; victronScanObservation.lastCompletedMs = completedMs;
  portEXIT_CRITICAL(&victronReceptionMux);
  scanActive = false;
}

static void runVictronScanAction(ble_npl_event *) {
  const VictronScanAction action = pendingScanAction.load();
  if (action == VictronScanAction::StartActive || action == VictronScanAction::StartPassive) {
    const bool activeDiscovery = action == VictronScanAction::StartActive;
    const uint32_t startedMs = millis();
    lastScanStartMs = startedMs;
    sharedBleScanner->setActiveScan(activeDiscovery);
    // A fresh start frees the previous results. Only the NimBLE host may do
    // that, after its preceding advertisement handler has returned.
    const bool started = sharedBleScanner->start(activeDiscovery ? 15 : VICTRON_SCAN_DURATION_S, scanComplete, false);
    scanActive = started;
    portENTER_CRITICAL(&victronReceptionMux);
    ++victronScanObservation.attempts;
    victronScanObservation.lastAttemptMs = startedMs;
    if (started) {
      ++victronScanObservation.started;
      victronScanObservation.lastStartedMs = startedMs;
    } else {
      ++victronScanObservation.failed;
    }
    portEXIT_CRITICAL(&victronReceptionMux);
  } else if ((action == VictronScanAction::StopForConnection || action == VictronScanAction::StopForWifi) &&
             scanActive && sharedBleScanner->stop()) {
    scanActive = false;
    if (action == VictronScanAction::StopForWifi) {
      hotspotScanQuietSinceMs = millis();
      portENTER_CRITICAL(&victronReceptionMux);
      ++victronScanObservation.hotspotAirtimeBreaks;
      portEXIT_CRITICAL(&victronReceptionMux);
    }
  } else if (action == VictronScanAction::StopForWifi) {
    // A failed stop or natural scan completion does not earn an extension.
    hotspotFreshSamplesUntilMs = 0;
  }
  pendingScanAction = VictronScanAction::None;
}

static void queueVictronScanAction(VictronScanAction action) {
  // The control task is the sole producer and holds the connection gate
  // from enqueue through completion, including the interval before a start.
  pendingScanAction = action;
  ble_npl_eventq_put(scanHostQueue, &scanControlEvent);
}

void beginVictronBle() {
  BLEDevice::init(SOLSTICE_HOSTNAME);
  BLEDevice::setMTU(VICTRON_BLE_ATT_MTU);
  sharedBleScanner = BLEDevice::getScan();
  // A device alternates announcements and readings; accept later packets from
  // the same address instead of letting its first announcement hide telemetry.
  sharedBleScanner->setAdvertisedDeviceCallbacks(&advertisementCallbacks, true);
  /* The commissioned JBD advertisement is intermittent and was measured at
   * approximately -96 dBm from the workstation. Use an active, near-continuous
   * scan so its scan response and service identity are not lost between short
   * passive windows; the pinned address and live 0x05 response still gate use. */
  sharedBleScanner->setActiveScan(true); // Request the scan response that carries the weak BMS identity when available.
  sharedBleScanner->setInterval(320); // Keep the shared discovery cadence compatible with the BLE host.
  sharedBleScanner->setWindow(300); // Keep the receiver listening for most of each discovery interval.
  scanHostQueue = nimble_port_get_dflt_eventq();
  if (scanHostQueue) ble_npl_event_init(&scanControlEvent, runVictronScanAction, nullptr);
}

static bool victronScanHasCurrentSamples(uint32_t now, uint32_t &remainingFreshMs) {
  bool foundBluetoothTelemetry = false;
  const uint32_t maximumAge = min(VICTRON_HOTSPOT_MAX_SAMPLE_AGE_MS, now - lastScanStartMs);
  remainingFreshMs = VICTRON_HOTSPOT_MAX_SAMPLE_AGE_MS;
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled || record.transport != ModularDeviceTransport::BLUETOOTH_LE ||
        (record.family != ModularDeviceFamily::VICTRON_SMARTSOLAR &&
         record.family != ModularDeviceFamily::VICTRON_SMARTSHUNT)) continue;
    const auto observation = std::find_if(victronReceptionObservations.begin(), victronReceptionObservations.end(),
        [&](const VictronReceptionObservation &entry) { return !strcmp(entry.id, record.id); });
    if (observation == victronReceptionObservations.end() || !observation->lastDecodedMs) return false;
    const uint32_t age = now - observation->lastDecodedMs;
    if (age > maximumAge) return false;
    remainingFreshMs = min(remainingFreshMs, VICTRON_HOTSPOT_MAX_SAMPLE_AGE_MS - age);
    foundBluetoothTelemetry = true;
  }
  return foundBluetoothTelemetry;
}

void serviceVictronBle() {
  serviceVictronAdvertisements();
  if (!scanHostQueue || pendingScanAction != VictronScanAction::None) return;
  const bool connectionPending = jbdConnectionPending() || smartSolar30ControlConnecting() || renogyConnectionPending(); // Give each central an idle scanner during its own connection attempt.
  if (connectionPending) {
    hotspotScanQuietSinceMs = 0;
    hotspotFreshSamplesUntilMs = 0;
    hotspotQuietExtensionCounted = false;
    if (scanActive) queueVictronScanAction(VictronScanAction::StopForConnection);
    return;
  }
  const bool scanning = scanActive;
  const uint32_t now = millis();
  if (scanning) {
    if (now - lastHotspotScanCheckMs < VICTRON_HOTSPOT_SCAN_CHECK_MS) return;
    lastHotspotScanCheckMs = now;
    // A connected station or active AP needs airtime while fresh Bluetooth samples allow it.
    uint32_t remainingFreshMs = 0;
    if (batteryState.jbdFresh() && (wifiHotspotOnline() || wifiOnline) && // Apply the same fresh-sample guard to the connected station.
        victronScanHasCurrentSamples(now, remainingFreshMs)) {
      hotspotFreshSamplesUntilMs = now + remainingFreshMs;
      queueVictronScanAction(VictronScanAction::StopForWifi);
    }
    return;
  }
  const bool hotspotCanPauseDiscovery = batteryState.jbdFresh() && (wifiHotspotOnline() || wifiOnline); // Keep existing freshness and connection priority in either Wi-Fi role.
  if (hotspotCanPauseDiscovery) {
    // A missing Victron sample gets a full scan. Leave the AP a short interval
    // at completion before restarting discovery for that sample.
    if (!hotspotScanQuietSinceMs && now - lastScanStartMs >= VICTRON_SCAN_DURATION_MS) {
      portENTER_CRITICAL(&victronReceptionMux);
      const uint32_t completedMs = victronScanObservation.lastCompletedMs;
      if (completedMs - lastScanStartMs >= VICTRON_SCAN_DURATION_MS &&
          now - completedMs < VICTRON_HOTSPOT_SCAN_QUIET_MS) {
        hotspotScanQuietSinceMs = completedMs;
        ++victronScanObservation.hotspotAirtimeBreaks;
      }
      portEXIT_CRITICAL(&victronReceptionMux);
    }
    const uint32_t quietSince = hotspotScanQuietSinceMs;
    if (quietSince && now - quietSince < VICTRON_HOTSPOT_SCAN_QUIET_MS) return;
    const uint32_t freshUntil = hotspotFreshSamplesUntilMs;
    if (quietSince && freshUntil && static_cast<int32_t>(now - freshUntil) < 0) {
      if (!hotspotQuietExtensionCounted) {
        hotspotQuietExtensionCounted = true;
        portENTER_CRITICAL(&victronReceptionMux);
        ++victronScanObservation.hotspotAirtimeExtendedBreaks;
        portEXIT_CRITICAL(&victronReceptionMux);
      }
      return;
    }
  }
  hotspotScanQuietSinceMs = 0;
  hotspotFreshSamplesUntilMs = 0;
  hotspotQuietExtensionCounted = false;
  const uint32_t scanCadenceMs = batteryState.jbdConnected ? VICTRON_SCAN_CADENCE_MS : 1000UL;
  if (now - lastScanStartMs < scanCadenceMs) return;
  markJbdDiscoveryStarted();
  queueVictronScanAction(batteryState.jbdConnected ? VictronScanAction::StartPassive : VictronScanAction::StartActive);
}

/* Read-only diagnostic accessors expose radio activity without publishing any
 * MAC address or advertisement key. A rising count proves the radio is seeing
 * nearby traffic even when every configured source is out of range. */
bool bleScannerActive() { return pendingScanAction != VictronScanAction::None || scanActive; }
uint32_t bleAdvertisementsSeen() { return advertisementCount; }
int32_t bleLastAdvertisementAgeSeconds() {
  return lastAdvertisementMs ? static_cast<int32_t>((millis() - lastAdvertisementMs) / 1000UL) : -1;
}

// SmartSolar30's commissioned private GATT mode lane. Only the worker owns
// this GATT application; callbacks copy fixed records and never touch product
// state. Device mode 0x0200 controls charging (1 on / 4 off). Explicit owner edits
// use the absorption and float registers after live identity, preset and range checks.
namespace {
enum SolarPrivateEventKind : uint16_t { SOLAR_OPEN, SOLAR_CLOSED, SOLAR_SECURED, SOLAR_PASSKEY, SOLAR_SERVICE, SOLAR_SERVICE_DONE,
  SOLAR_CHARACTERISTIC, SOLAR_CHARACTERISTICS_DONE, SOLAR_DESCRIPTOR, SOLAR_DESCRIPTORS_DONE,
  SOLAR_SUBSCRIBED, SOLAR_NOTIFICATION, SOLAR_AUTHENTICATION_BLOCKED, SOLAR_CONN_TIMING, SOLAR_MTU_READY };
constexpr uint32_t SOLAR_MODE_FRESH_MS = 12000, SOLAR_RETRY_MS = 30000, SOLAR_REFRESH_INTERVAL_MS = 4000, SOLAR_COMMAND_TIMEOUT_MS = 1200;
// These are replayed after each completed session refresh, not only during the
// first identity gate, so every decoded field keeps a measured receipt age.
constexpr uint16_t SOLAR_STARTUP_TELEMETRY_REGISTERS[] = {
  0xedbb, 0xedbc, 0xedbd, 0xedd5, 0xedd7, 0xeddb, 0xedd3, 0xedd2, 0xedda, 0x0201
};
// Exact bounded GET-only stream start from the commissioned Venus Bridge v3.7.
// Run once before identity queries; it does not authorize commands or identity.
constexpr uint16_t SOLAR_STREAM_START_REGISTERS[] = {
  0xedbb, 0xedbd, 0xedbc, 0xeddc, 0xeddd, 0xedd0, 0xedd1, 0xedd2, 0xedd3
};
enum SolarPrivatePhase : uint8_t { SOLAR_REGISTERING, SOLAR_WAITING, SOLAR_CONNECTING,
  SOLAR_AUTHENTICATING, SOLAR_DISCOVERING, SOLAR_SUBSCRIBING, SOLAR_BOOTSTRAP, SOLAR_IDENTITY, SOLAR_READY };
struct SolarPrivateConfig { uint32_t generation; char id[24]; char mac[18]; char serial[32]; char pairingPin[7]; bool mayConnect; uint8_t addressType; };
struct SolarPrivateCommand {
  uint32_t generation, sequence, deadline;
  uint8_t mode;
  uint16_t settingReg=0, settingCv=0, expectedCv=0;
  uint8_t presetField=0; // One-based index, only for restoring a saved charge profile.
};
struct SolarPrivateEvent {
  // ATT notifications use three header bytes; accept the full configured payload.
  uint32_t generation, receivedMs; uint16_t event, connection, handle, status, length; uint8_t bytes[VICTRON_BLE_ATT_MTU - 3];
};
struct SolarPrivateReceiveStats {
  uint32_t emptyNotifications = 0;
  uint32_t headerlessNotifications = 0, headerLengthMismatches = 0;
  uint32_t queueDrops = 0, oversizedDrops = 0, copyFailures = 0;
  uint32_t maximumNotificationBytes = 0, queueHighWater = 0;
  uint32_t lastFailureKind = 0, lastFailureBytes = 0, lastFailureMs = 0;
};
struct SolarPrivateTelemetry {
  uint16_t presetValues[16]{};
  uint32_t presetSampleMs[16]{};
  uint32_t profileSweepMs=0;
  float absorptionSettingV = NAN, floatSettingV = NAN;
  uint32_t absorptionSettingMs = 0, floatSettingMs = 0;
  uint32_t batteryTypeMs = 0;
  uint16_t batteryType = 0;
  uint16_t minimumSettingCv = 0, maximumSettingCv = 0;
  uint32_t minimumSettingMs = 0, maximumSettingMs = 0;
  float pvVoltageV = NAN, pvCurrentA = NAN, pvPowerW = NAN, batteryVoltageV = NAN, chargeCurrentA = NAN;
  float controllerTemperatureC = NAN, dailyYieldKwh = NAN, maximumPowerTodayW = NAN;
  uint32_t pvVoltageMs = 0, pvCurrentMs = 0, pvPowerMs = 0, batteryVoltageMs = 0, chargeCurrentMs = 0;
  uint32_t controllerTemperatureMs = 0, dailyYieldMs = 0, maximumPowerTodayMs = 0;
  uint8_t dailyYieldReplyBytes = 0, maximumPowerReplyBytes = 0; // Report the observed private wire widths, including replies declined by the decoder.
  uint32_t chargerErrorCode = 0, chargerStateCode = 0, chargerErrorMs = 0, chargerStateMs = 0;
  uint32_t recordCount = 0, lastRecordMs = 0;
};
// Fields shared by the rotary charge algorithm and its editable equivalent.
// The values are compared as wire integers, including signed temperatures.
struct SolarPresetField { uint16_t reg; uint8_t bytes; };
static constexpr SolarPresetField SOLAR_PRESET_FIELDS[] = {
  {0xedf7,2},{0xedf6,2},{0xedf4,2},{0xedf2,2},{0xedfd,1},{0xede4,1},
  {0xedfb,2},{0xedfe,1},{0xedf0,2},{0xede0,2},{0xede7,2},{0xed2e,2},
  {0xede3,2},{0xede5,1},{0xede6,2},{0xedca,2}
};
static constexpr unsigned SOLAR_PRESET_COUNT=sizeof(SOLAR_PRESET_FIELDS)/sizeof(SOLAR_PRESET_FIELDS[0]);
static_assert(SOLAR_PRESET_COUNT==16);
struct SolarPrivateSnapshot {
  uint32_t verifiedProfileSequence = 0;
  SolarPrivateReceiveStats receive;
  uint32_t retryAtMs;
  uint32_t generation, heartbeatMs, stackBytes, attempts, connectedMs, modeMs, identityMs;
  uint32_t modeSequence, sequence, completedSequence, overflows, receivedBytes, sentBytes, refreshCount, refreshedMs;
  uint32_t commandSetSubmittedMs, commandGetSubmittedMs, commandModeNotificationMs, commandModeNotificationSequence, commandDeadlineMs, commandTimedOutMs;
  uint32_t phaseDeadlineMs, failureMs, lastPrivateNotificationMs, productResponseCount, serialResponseCount, modeResponseCount;
  uint32_t channelTwoNotificationCount, channelTwoRefreshAckCount, channelThreeNotificationCount, channelFourNotificationCount, parserErrorCount, parserBufferedBytes, parserExpectedBytes, parserIncompleteAgeMs, parserCandidateRegister, modeRequestCount, lastModeRequestMs, lastChannelThreeMs, lastChannelFourMs, identityGetFailureCount, telemetryGetFailureCount, refreshWriteFailureCount, bootstrapWriteFailureCount, modeGetFailureCount, lastDisconnectMs;
  int32_t core, error; uint16_t product; uint8_t mode, phase, peerAddressType;
  uint16_t connectionIntervalUnits, connectionLatency, supervisionTimeoutUnits, negotiatedMtu; uint8_t commandModeNotificationValue, streamStartIndex;
  uint16_t lastPrivateRegister, lastDisconnectStatus; uint8_t failedPhase, failedBootstrapIndex, failedQueryIndex, failedRefreshIndex, bootstrapIndex, queryIndex, refreshIndex, channelDiscoveryMask, lastPrivateRecordCompletionChannel;
  bool connected, identity, pending, sent, readbackMatched, authenticationRequired, refreshing, modeReadbackStale;
  char id[24], serial[32], lastWrite[25], lastReadback[49], condition[88];
  SolarPrivateTelemetry telemetry;
};
static portMUX_TYPE solarPrivateMux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t solarPrivateEvents = nullptr, solarPrivateCommands = nullptr;
static TaskHandle_t solarPrivateTask = nullptr;
static SolarPrivateConfig solarPrivateConfig{};
static SolarPrivateSnapshot solarPrivatePublished{};
static uint32_t solarPrivateOverflow = 0;
static SolarPrivateReceiveStats solarPrivateReceiveStats;
static uint32_t solarPrivateRequestSequence = 0, solarPrivateAcceptedSequence = 0;
static char solarPrivateRequestedId[24]{}; // A commissioning record or a per-device command selects the connection.
static char solarPrivateObservedMac[18]{};
static uint8_t solarPrivateObservedType = 0;
static uint32_t solarPrivateObservedMs = 0;

// Keep Arduino's generated declarations from moving private types out of this namespace.
static SolarPrivateSnapshot solarPrivateSnapshot();
static bool solarPrivateFresh(const SolarPrivateSnapshot &state);
static bool solarPrivateRangeFresh(const SolarPrivateTelemetry &t, uint32_t now);

static bool solarPrivateRangeFresh(const SolarPrivateTelemetry &t, uint32_t now) {
  return t.minimumSettingMs && t.maximumSettingMs &&
      now - t.minimumSettingMs <= 90000 && now - t.maximumSettingMs <= 90000 &&
      t.minimumSettingCv > 0 && t.minimumSettingCv < t.maximumSettingCv;
}

static SolarPrivateSnapshot solarPrivateSnapshot() {
  portENTER_CRITICAL(&solarPrivateMux); const auto result = solarPrivatePublished;
  portEXIT_CRITICAL(&solarPrivateMux); return result;
}
static bool solarPrivateModeEvidenceStale(uint32_t nowMs, const SolarPrivateSnapshot &state) {
  const uint32_t evidenceMs = state.modeMs ? state.modeMs : (state.error == -21 ? state.commandTimedOutMs : 0);
  // A callback on the other core may be newer than the caller's clock sample.
  // It is not 49 days old. Signed bounded ages also preserve millis rollover.
  return evidenceMs && static_cast<int32_t>(nowMs - evidenceMs) > static_cast<int32_t>(SOLAR_MODE_FRESH_MS);
}
static bool solarPrivateSessionTrafficStale(uint32_t nowMs, const SolarPrivateSnapshot &state) {
  return state.lastPrivateNotificationMs &&
    static_cast<int32_t>(nowMs - state.lastPrivateNotificationMs) > static_cast<int32_t>(SOLAR_MODE_FRESH_MS);
}
static bool solarPrivateExpireCommandReadback(SolarPrivateSnapshot &state, const SolarPrivateCommand &command, uint32_t nowMs) {
  if (!state.pending || static_cast<int32_t>(nowMs - command.deadline) < 0) return false;
  state.pending = false; state.completedSequence = command.sequence; state.error = -21;
  state.commandTimedOutMs = nowMs;
  if (!command.settingReg) state.modeMs = 0;
  strlcpy(state.condition, command.settingReg ? "Charger voltage readback timed out" : "Mode write submitted but newer readback timed out", sizeof(state.condition));
  return true;
}
static bool solarPrivateIdentityGateSatisfied(bool serialMatches, bool productMatches,
                                              uint32_t modeSequence, uint32_t modeBoundary,
                                              uint32_t modeMs, uint8_t mode, uint32_t nowMs) {
  const bool newerMode = static_cast<int32_t>(modeSequence - modeBoundary) > 0;
  return serialMatches && productMatches && newerMode && modeMs &&
    nowMs - modeMs <= SOLAR_MODE_FRESH_MS && (mode == 1 || mode == 4);
}
// Anchor the next private-session renewal to a completed seven-frame sequence.
static uint32_t solarPrivateNextRefreshDeadline(uint32_t completedMs) {
  return completedMs + SOLAR_REFRESH_INTERVAL_MS;
}
static bool solarPrivateRefreshDue(uint32_t nowMs, uint32_t deadlineMs) {
  return static_cast<int32_t>(nowMs - deadlineMs) >= 0;
}
static void solarPrivateHex(const uint8_t *bytes, size_t length, char *out, size_t capacity) {
  static const char digits[] = "0123456789abcdef";
  length = min(length, (capacity - 1) / 2);
  for (size_t i = 0; i < length; ++i) { out[i * 2] = digits[bytes[i] >> 4]; out[i * 2 + 1] = digits[bytes[i] & 15]; }
  out[length * 2] = 0;
}
static bool solarPrivateUnsignedValue(const uint8_t *bytes, size_t length, uint32_t &value) {
  if (!bytes || !length || length > sizeof(value)) return false;
  value = 0;
  for (size_t index = 0; index < length; ++index) value |= static_cast<uint32_t>(bytes[index]) << (index * 8);
  return true;
}
static bool solarPrivateSignedValue(const uint8_t *bytes, size_t length, int32_t &value) {
  uint32_t raw = 0;
  if (!solarPrivateUnsignedValue(bytes, length, raw)) return false;
  if (length < sizeof(raw) && (raw & (1UL << (length * 8 - 1))))
    raw |= ~((1UL << (length * 8)) - 1UL);
  value = static_cast<int32_t>(raw);
  return true;
}
static bool solarPrivateDecodeTelemetry(SolarPrivateTelemetry &telemetry, uint16_t reg,
                                        const uint8_t *bytes, size_t length, uint32_t receivedMs) {
  uint32_t raw = 0;
  int32_t signedRaw = 0;
  for (size_t i=0; i<SOLAR_PRESET_COUNT; ++i) {
    if (reg != SOLAR_PRESET_FIELDS[i].reg) continue;
    if (length != SOLAR_PRESET_FIELDS[i].bytes || !solarPrivateUnsignedValue(bytes,length,raw)) return false;
    telemetry.presetValues[i] = raw;
    telemetry.presetSampleMs[i] = receivedMs;
    if (i>=2) return true;
    break;
  }
  switch (reg) {
    case 0x2211:
    case 0x2212:
      if (length != 2 || !solarPrivateUnsignedValue(bytes, length, raw) || !raw || raw == 0xffff) return false;
      if (reg == 0x2211) { telemetry.minimumSettingCv = raw; telemetry.minimumSettingMs = receivedMs; }
      else { telemetry.maximumSettingCv = raw; telemetry.maximumSettingMs = receivedMs; }
      return true;
    case 0xedf1:
      if (length != 1 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Preset selection is an unsigned byte.
      telemetry.batteryType=raw; telemetry.batteryTypeMs=receivedMs; return true;
    case 0xedf7:
    case 0xedf6:
      if (length != 2 || !solarPrivateUnsignedValue(bytes, length, raw) || raw == 0xffff) return false;
      if (reg == 0xedf7) { telemetry.absorptionSettingV = raw * 0.01f; telemetry.absorptionSettingMs = receivedMs; }
      else { telemetry.floatSettingV = raw * 0.01f; telemetry.floatSettingMs = receivedMs; }
      return true; // A settings reply cannot refresh live charger measurements.
    case 0xedbb: // Decode PV voltage in the register’s published format.
      if (length != 2 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.pvVoltageV = raw * 0.01f; telemetry.pvVoltageMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0xedbc: // Decode PV power in the register’s published format.
      if (length != 4 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.pvPowerW = raw * 0.01f; telemetry.pvPowerMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0xedbd: // Decode PV current in the register’s published format.
      if (length != 2 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.pvCurrentA = raw * 0.1f; telemetry.pvCurrentMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0xedd5: // Decode charger voltage in the register’s published format.
      if (length != 2 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.batteryVoltageV = raw * 0.01f; telemetry.batteryVoltageMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0xedd7: // Decode charger current in the register’s published format.
      if (length != 2 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.chargeCurrentA = raw * 0.1f; telemetry.chargeCurrentMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0xeddb: // Decode signed charger temperature in the register’s published format.
      if (length != 2 || !solarPrivateSignedValue(bytes, length, signedRaw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.controllerTemperatureC = signedRaw * 0.01f; telemetry.controllerTemperatureMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0xedd3: // Victron defines 16- and 32-bit representations of the daily yield.
      telemetry.dailyYieldReplyBytes = static_cast<uint8_t>(length); // Preserve the private reply width for diagnostics even if the value is unavailable.
      if ((length != 2 && length != 4) || !solarPrivateUnsignedValue(bytes, length, raw) || raw == UINT32_MAX) return false; // A 32-bit all-ones value explicitly means unavailable.
      telemetry.dailyYieldKwh = raw * 0.01f; telemetry.dailyYieldMs = receivedMs; break; // Store measured kWh and its own timestamp.
    case 0xedd2: // VE.Direct HEX uses two bytes and the wider Victron register representation uses four.
      telemetry.maximumPowerReplyBytes = static_cast<uint8_t>(length); // Show the actual framed width received on this private connection.
      if ((length != 2 && length != 4) || !solarPrivateUnsignedValue(bytes, length, raw) || raw == UINT32_MAX) return false; // Reject malformed widths and the explicit 32-bit unavailable value.
      telemetry.maximumPowerTodayW = raw; telemetry.maximumPowerTodayMs = receivedMs; break; // Store measured watts and its own timestamp.
    case 0xedda: // Decode charger error code in the register’s published format.
      if (length != 1 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.chargerErrorCode = raw; telemetry.chargerErrorMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    case 0x0201: // Decode charger state in the register’s published format.
      if (length != 1 || !solarPrivateUnsignedValue(bytes, length, raw)) return false; // Reject incomplete and oversized values before updating telemetry.
      telemetry.chargerStateCode = raw; telemetry.chargerStateMs = receivedMs; break; // Publish the measurement with its own receive timestamp.
    default: return false;
  }
  ++telemetry.recordCount;
  telemetry.lastRecordMs = receivedMs;
  return true;
}
static ChargeStage solarPrivateChargeStage(uint32_t code) {
  switch (code) {
    case 0: return ChargeStage::OFF;
    case 2: return ChargeStage::FAULT;
    case 3: return ChargeStage::BULK;
    case 4: return ChargeStage::ABSORPTION;
    case 5: return ChargeStage::FLOAT;
    case 6: return ChargeStage::STORAGE;
    case 7: case 247: return ChargeStage::EQUALIZE;
    default: return ChargeStage::UNKNOWN;
  }
}
static bool applySolarPrivateValue(TimedValue &destination, float value, uint32_t sampleMs, uint32_t nowMs) {
  if (!sampleMs || !isfinite(value) || nowMs - sampleMs > CONTROLLER_STALE_MS) return false;
  return setVictronReceivedValueIfNewer(destination, value, sampleMs);
}
static bool applySolarPrivateTelemetry(ControllerState &destination, const SolarPrivateTelemetry &telemetry,
                                       uint32_t nowMs) {
  bool changed = false;
  applySolarPrivateValue(destination.absorptionSettingV, telemetry.absorptionSettingV, telemetry.absorptionSettingMs, nowMs);
  applySolarPrivateValue(destination.floatSettingV, telemetry.floatSettingV, telemetry.floatSettingMs, nowMs);
  changed |= applySolarPrivateValue(destination.pvVoltageV, telemetry.pvVoltageV, telemetry.pvVoltageMs, nowMs);
  changed |= applySolarPrivateValue(destination.pvCurrentA, telemetry.pvCurrentA, telemetry.pvCurrentMs, nowMs);
  changed |= applySolarPrivateValue(destination.pvPowerW, telemetry.pvPowerW, telemetry.pvPowerMs, nowMs);
  changed |= applySolarPrivateValue(destination.batteryVoltageV, telemetry.batteryVoltageV, telemetry.batteryVoltageMs, nowMs);
  changed |= applySolarPrivateValue(destination.chargeCurrentA, telemetry.chargeCurrentA, telemetry.chargeCurrentMs, nowMs);
  changed |= applySolarPrivateValue(destination.controllerTemperatureC, telemetry.controllerTemperatureC,
                                   telemetry.controllerTemperatureMs, nowMs);
  changed |= applySolarPrivateValue(destination.dailyYieldKwh, telemetry.dailyYieldKwh, telemetry.dailyYieldMs, nowMs);
  changed |= applySolarPrivateValue(destination.maximumPowerTodayW, telemetry.maximumPowerTodayW,
                                   telemetry.maximumPowerTodayMs, nowMs);
  if (destination.batteryVoltageV.fresh(CONTROLLER_STALE_MS) &&
      destination.chargeCurrentA.fresh(CONTROLLER_STALE_MS)) {
    const uint32_t powerMs = victronOlderSampleMs(nowMs, destination.batteryVoltageV.sampleMs, destination.chargeCurrentA.sampleMs);
    changed |= applySolarPrivateValue(destination.chargePowerW,
        max(0.0f, destination.batteryVoltageV.value * destination.chargeCurrentA.value), powerMs, nowMs);
  }
  const bool stateIsNewer = telemetry.chargerStateMs && nowMs - telemetry.chargerStateMs <= CONTROLLER_STALE_MS &&
    victronSampleIsNewer(telemetry.chargerStateMs, destination.lastResponseMs);
  if (stateIsNewer) { destination.stage = solarPrivateChargeStage(telemetry.chargerStateCode); changed = true; }
  const bool errorIsNewer = telemetry.chargerErrorMs && nowMs - telemetry.chargerErrorMs <= CONTROLLER_STALE_MS &&
    victronSampleIsNewer(telemetry.chargerErrorMs, destination.lastResponseMs);
  if (errorIsNewer) { destination.faultBits = telemetry.chargerErrorCode; changed = true; }
  if (telemetry.lastRecordMs && nowMs - telemetry.lastRecordMs <= CONTROLLER_STALE_MS &&
      victronSampleIsNewer(telemetry.lastRecordMs, destination.lastResponseMs)) {
    if (!destination.firstResponseMs) destination.firstResponseMs = telemetry.lastRecordMs;
    if (destination.lastResponseMs && telemetry.lastRecordMs - destination.lastResponseMs > CONTROLLER_STALE_MS)
      ++destination.sampleRecoveries;
    destination.lastResponseMs = destination.lastSeenMs = telemetry.lastRecordMs;
    destination.health = destination.faultBits ? DeviceHealth::FAULTED : DeviceHealth::ONLINE;
    changed = true;
  }
  return changed;
}
static bool solarPrivateFresh(const SolarPrivateSnapshot &s) {
  return s.phase == SOLAR_READY && s.connected && s.identity && s.modeMs &&
    millis() - s.modeMs <= SOLAR_MODE_FRESH_MS && millis() - s.identityMs <= 60000 &&
    millis() - s.heartbeatMs < 1000 && (s.mode == 1 || s.mode == 4);
}
// NimBLE gives every connection and GATT procedure its own callback context.
// A generation value, rather than a pointer to mutable state, travels with it.
static void solarPrivateReceiveFailure(uint32_t kind, uint32_t length) {
  portENTER_CRITICAL(&solarPrivateMux);
  ++solarPrivateOverflow;
  if (kind == 1) ++solarPrivateReceiveStats.queueDrops;
  else if (kind == 2) ++solarPrivateReceiveStats.oversizedDrops;
  else ++solarPrivateReceiveStats.copyFailures;
  solarPrivateReceiveStats.lastFailureKind = kind;
  solarPrivateReceiveStats.lastFailureBytes = length;
  solarPrivateReceiveStats.lastFailureMs = millis();
  portEXIT_CRITICAL(&solarPrivateMux);
  if (solarPrivateTask) xTaskNotifyGive(solarPrivateTask);
}
static bool solarPrivateCopyNotification(SolarPrivateEvent &copy, struct os_mbuf *packet) {
  if (!packet) { solarPrivateReceiveFailure(3, 0); return false; }
  // GAP supplies an mbuf chain, not necessarily a packet-header mbuf.
  // OS_MBUF_PKTLEN is valid only with that header; measure the actual chain.
  copy.length = os_mbuf_len(packet);
  portENTER_CRITICAL(&solarPrivateMux);
  if (!OS_MBUF_IS_PKTHDR(packet)) ++solarPrivateReceiveStats.headerlessNotifications;
  else if (OS_MBUF_PKTLEN(packet) != copy.length) ++solarPrivateReceiveStats.headerLengthMismatches;
  portEXIT_CRITICAL(&solarPrivateMux);
  // Empty bulk-channel notifications carry no stream bytes or state evidence.
  // Do not let a burst displace discovery, disconnect or real telemetry events.
  if (!copy.length) {
    portENTER_CRITICAL(&solarPrivateMux); ++solarPrivateReceiveStats.emptyNotifications; portEXIT_CRITICAL(&solarPrivateMux);
    return false;
  }
  portENTER_CRITICAL(&solarPrivateMux);
  if (copy.length > solarPrivateReceiveStats.maximumNotificationBytes)
    solarPrivateReceiveStats.maximumNotificationBytes = copy.length;
  portEXIT_CRITICAL(&solarPrivateMux);
  if (copy.length > sizeof(copy.bytes)) {
    solarPrivateReceiveFailure(2, copy.length); return false;
  }
  if (os_mbuf_copydata(packet, 0, copy.length, copy.bytes)) {
    solarPrivateReceiveFailure(3, copy.length); return false;
  }
  return true;
}
static void solarPrivateQueueEvent(SolarPrivateEvent &event, void *context) {
  event.generation = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(context));
  event.receivedMs = millis();
  if (!solarPrivateEvents || xQueueSend(solarPrivateEvents, &event, 0) != pdTRUE) {
    solarPrivateReceiveFailure(1, event.length);
  } else {
    const uint32_t depth = uxQueueMessagesWaiting(solarPrivateEvents);
    portENTER_CRITICAL(&solarPrivateMux);
    if (depth > solarPrivateReceiveStats.queueHighWater) solarPrivateReceiveStats.queueHighWater = depth;
    portEXIT_CRITICAL(&solarPrivateMux);
    if (solarPrivateTask) xTaskNotifyGive(solarPrivateTask);
  }
}
static int solarPrivateGapEvent(struct ble_gap_event *event, void *context) {
  SolarPrivateEvent copy{};
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      copy.event = SOLAR_OPEN; copy.connection = event->connect.conn_handle; copy.status = event->connect.status; break;
    case BLE_GAP_EVENT_DISCONNECT:
      copy.event = SOLAR_CLOSED; copy.connection = event->disconnect.conn.conn_handle; copy.status = event->disconnect.reason; break;
    case BLE_GAP_EVENT_CONN_UPDATE:
      copy.event = SOLAR_CONN_TIMING; copy.connection = event->conn_update.conn_handle; break;
    case BLE_GAP_EVENT_NOTIFY_RX:
      copy.event = SOLAR_NOTIFICATION; copy.connection = event->notify_rx.conn_handle; copy.handle = event->notify_rx.attr_handle;
      if (!solarPrivateCopyNotification(copy, event->notify_rx.om)) return 0;
      break;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
      copy.event = SOLAR_PASSKEY; copy.connection = event->passkey.conn_handle; copy.bytes[0] = event->passkey.params.action; break;
    case BLE_GAP_EVENT_ENC_CHANGE:
      copy.event = SOLAR_SECURED; copy.connection = event->enc_change.conn_handle; copy.status = event->enc_change.status; break;
    default: return 0;
  }
  solarPrivateQueueEvent(copy, context); return 0;
}
static int solarPrivateServiceFound(uint16_t connection, const struct ble_gatt_error *error,
                                    const struct ble_gatt_svc *service, void *context) {
  SolarPrivateEvent event{}; event.connection = connection;
  event.event = error->status ? SOLAR_SERVICE_DONE : SOLAR_SERVICE;
  event.status = error->status == BLE_HS_EDONE ? 0 : error->status;
  if (!error->status && service) { event.handle = service->start_handle; event.length = service->end_handle; }
  solarPrivateQueueEvent(event, context); return 0;
}
static int solarPrivateMtuExchanged(uint16_t connection, const struct ble_gatt_error *error,
                                    uint16_t mtu, void *context) {
  SolarPrivateEvent event{}; event.event = SOLAR_MTU_READY; event.connection = connection;
  event.status = error->status; event.length = mtu;
  solarPrivateQueueEvent(event, context); return 0;
}
static ble_uuid128_t solarPrivateUuid(uint8_t channel);
static uint8_t solarPrivateChannelIndex(uint8_t channel) {
  return channel >= 2 && channel <= 4 ? static_cast<uint8_t>(channel - 2) : 0xff;
}
static uint16_t solarPrivateIdentityQueryRegister(uint8_t queryIndex) {
  static const uint16_t registers[] = {0x0100,0x010a,0x0200};
  return queryIndex < sizeof(registers) / sizeof(registers[0]) ? registers[queryIndex] : 0;
}
static int solarPrivateCharacteristicFound(uint16_t connection, const struct ble_gatt_error *error,
                                           const struct ble_gatt_chr *characteristic, void *context) {
  SolarPrivateEvent event{}; event.connection = connection;
  event.event = error->status ? SOLAR_CHARACTERISTICS_DONE : SOLAR_CHARACTERISTIC;
  event.status = error->status == BLE_HS_EDONE ? 0 : error->status;
  if (!error->status && characteristic) {
    event.handle = characteristic->val_handle; event.length = characteristic->def_handle;
    event.bytes[1] = characteristic->properties;
    for (uint8_t channel = 2; channel <= 4; ++channel) {
      const auto uuid = solarPrivateUuid(channel);
      if (!ble_uuid_cmp(&characteristic->uuid.u, &uuid.u)) event.bytes[0] = channel;
    }
  }
  solarPrivateQueueEvent(event, context); return 0;
}
static int solarPrivateDescriptorFound(uint16_t connection, const struct ble_gatt_error *error,
                                       uint16_t characteristic, const struct ble_gatt_dsc *descriptor, void *context) {
  SolarPrivateEvent event{}; event.connection = connection; event.length = characteristic;
  event.event = error->status ? SOLAR_DESCRIPTORS_DONE : SOLAR_DESCRIPTOR;
  event.status = error->status == BLE_HS_EDONE ? 0 : error->status;
  if (!error->status) {
    if (!descriptor || ble_uuid_u16(&descriptor->uuid.u) != 0x2902) return 0;
    event.handle = descriptor->handle;
  }
  solarPrivateQueueEvent(event, context); return 0;
}
static int solarPrivateSubscribed(uint16_t connection, const struct ble_gatt_error *error,
                                  struct ble_gatt_attr *attribute, void *context) {
  SolarPrivateEvent event{}; event.event = SOLAR_SUBSCRIBED; event.connection = connection;
  event.status = error->status; event.handle = attribute ? attribute->handle : 0;
  solarPrivateQueueEvent(event, context); return 0;
}

// Parse only complete bounded VREG byte strings, retaining fragmented magic.
// This mirrors the verified Venus Bridge decoder, with a smaller fixed cap.
struct SolarPrivateParser {
  uint8_t bytes[256]{}; size_t used = 0;
  bool append(const uint8_t *data, size_t length) {
    if (used + length > sizeof(bytes)) { used = 0; return false; }
    memcpy(bytes + used, data, length); used += length; return true;
  }
  void discard(size_t count) { memmove(bytes, bytes + count, used - count); used -= count; }
  size_t expectedRecordBytes() const {
    if (!used || bytes[0] != 8) return 0;
    if (used < 3) return used == 1 || bytes[1] == 3 ? 3 : 0;
    if (bytes[1] != 3 || bytes[2] != 0x19) return 0;
    if (used < 6) return 6;
    const uint8_t marker = bytes[5];
    if (marker >= 0x40 && marker <= 0x57) return 6 + (marker & 31);
    if (marker == 0x58) return used < 7 ? 7 : 7 + bytes[6];
    if (marker == 0x59) return used < 8 ? 8 : 8 + (static_cast<size_t>(bytes[6]) << 8) + bytes[7];
    return 0;
  }
  uint16_t candidateRegister() const {
    return used >= 5 && bytes[0] == 8 && bytes[1] == 3 && bytes[2] == 0x19
      ? static_cast<uint16_t>(bytes[3] << 8 | bytes[4]) : 0;
  }
  bool next(uint16_t &reg, uint8_t *value, size_t &length) {
    while (used >= 3) {
      if (bytes[0] != 8 || bytes[1] != 3 || bytes[2] != 0x19) { discard(1); continue; }
      if (used < 6) return false;
      size_t prefix = 6; const uint8_t marker = bytes[5];
      if (marker >= 0x40 && marker <= 0x57) length = marker & 31;
      else if (marker == 0x58) { if (used < 7) return false; length = bytes[6]; prefix = 7; }
      else if (marker == 0x59) { if (used < 8) return false; length = (bytes[6] << 8) | bytes[7]; prefix = 8; }
      else { discard(1); continue; }
      if (length > 64) { discard(1); continue; }
      if (used < prefix + length) return false;
      reg = (bytes[3] << 8) | bytes[4]; memcpy(value, bytes + prefix, length); discard(prefix + length); return true;
    }
    return false;
  }
};

static ble_uuid128_t solarPrivateUuid(uint8_t channel) {
  ble_uuid128_t uuid{}; uuid.u.type = BLE_UUID_TYPE_128;
  const uint8_t base[16] = {0xd0,0xdf,0x3c,0xcc,0x9f,0xe5,0xdc,0x83,0x37,0x40,0x81,0xb0,0x00,0x00,0x6b,0x30};
  memcpy(uuid.value, base, sizeof(base)); uuid.value[12] = channel; return uuid;
}
static bool solarPrivateAddress(const char *text, uint8_t address[6]) {
  if (strlen(text) != 17) return false;
  for (size_t i = 0; i < 6; ++i) {
    char pair[] = {text[i * 3], text[i * 3 + 1], 0}; char *end = nullptr;
    long value = strtol(pair, &end, 16);
    if (!end || *end || (i < 5 && text[i * 3 + 2] != ':')) return false;
    address[i] = static_cast<uint8_t>(value);
  }
  return true;
}

static bool solarPrivateRetryDue(uint32_t nowMs, uint32_t retryAtMs) {
  return static_cast<int32_t>(nowMs - retryAtMs) >= 0;
}

static void solarPrivateWorker(void *) {
  SolarPrivateSnapshot state{}; SolarPrivateConfig config{}; SolarPrivateParser parser;
  SolarPrivateCommand command{}; uint8_t address[6]{};
  uint16_t connection = BLE_HS_CONN_HANDLE_NONE, handles[3]{}, descriptors[3]{}, ends[3]{}, serviceStart = 0, serviceEnd = 0;
  bool openOutstanding = false, serialSeen = false, productSeen = false, mtuRequested = false;
  uint8_t subscribeIndex = 0, bootstrapIndex = 0, queryIndex = 0, telemetryQueryIndex = 0, commandPhase = 0, refreshIndex = 0;
  uint32_t nextProfileRead = 0;
  uint8_t profileReadIndex = 0;
  uint32_t deadline = 0, nextAttempt = 0, nextWrite = 0, nextPoll = 0, nextRefresh = 0, refreshWrite = 0;
  uint32_t seenOverflow = 0, modeBoundary = 0, identityModeBoundary = 0, modeGetMs = 0, sessionGeneration = 0, lastStackMs = 0, parserIncompleteSinceMs = 0;
  state.phase = SOLAR_WAITING; strlcpy(state.condition, "Waiting for configured charger advertisement and a scan gap", sizeof(state.condition));
  auto publish = [&]() {
    state.heartbeatMs = millis(); state.core = xPortGetCoreID();
    state.bootstrapIndex = bootstrapIndex; state.queryIndex = queryIndex; state.refreshIndex = refreshIndex;
    state.parserBufferedBytes = parser.used; state.parserExpectedBytes = parser.expectedRecordBytes();
    state.parserCandidateRegister = parser.candidateRegister();
    const bool parserIncomplete = state.parserExpectedBytes && parser.used < state.parserExpectedBytes;
    if (parserIncomplete && !parserIncompleteSinceMs) parserIncompleteSinceMs = millis();
    else if (!parserIncomplete) parserIncompleteSinceMs = 0;
    state.parserIncompleteAgeMs = parserIncompleteSinceMs ? millis() - parserIncompleteSinceMs : 0;
    if (!state.stackBytes || millis() - lastStackMs >= 1000) { state.stackBytes = uxTaskGetStackHighWaterMark(nullptr); lastStackMs = millis(); }
    state.retryAtMs = state.phase == SOLAR_WAITING ? nextAttempt : 0;
    portENTER_CRITICAL(&solarPrivateMux);
    state.overflows = solarPrivateOverflow; state.receive = solarPrivateReceiveStats;
    solarPrivatePublished = state;
    portEXIT_CRITICAL(&solarPrivateMux);
  };
  auto fail = [&](int32_t error, const char *reason) {
    state.failedPhase = state.phase; state.failureMs = millis();
    state.failedBootstrapIndex = bootstrapIndex; state.failedQueryIndex = queryIndex; state.failedRefreshIndex = refreshIndex;
    state.error = error; state.modeReadbackStale = false; strlcpy(state.condition, reason, sizeof(state.condition));
    state.identity = false; state.phase = SOLAR_WAITING; state.phaseDeadlineMs = 0; state.readbackMatched = false; state.refreshing = false;
    if (state.pending) { state.completedSequence = command.sequence; state.pending = false; }
    commandPhase = 0; nextAttempt = millis() + SOLAR_RETRY_MS;
    if (state.connected) ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
    // A pending initiation has its own ten-second NimBLE deadline. Do not
    // cancel the global initiation procedure: JBD owns its separate recovery.
  };
  auto send = [&](uint16_t handle, const uint8_t *bytes, size_t length) -> bool {
    const int result = ble_gattc_write_no_rsp_flat(connection, handle, bytes, length);
    if (result != 0) { fail(result, "Bluetooth write could not be queued"); return false; }
    state.sentBytes += length; return true; // Local submission only; no peer acknowledgement exists for this write type.
  };
  auto get = [&](uint16_t reg, uint16_t handle) -> bool {
    const uint8_t frame[] = {5,3,0x81,0x19,static_cast<uint8_t>(reg >> 8),static_cast<uint8_t>(reg)};
    const bool queued = send(handle, frame, sizeof(frame));
    if (queued && reg == 0x0200) { ++state.modeRequestCount; state.lastModeRequestMs = millis(); }
    return queued;
  };
  for (;;) {
    uint32_t now = millis(); SolarPrivateConfig desired{}; uint32_t overflow; bool targetChanged = false; // Track one serialized-client retarget through stale close/open callbacks.
    portENTER_CRITICAL(&solarPrivateMux); desired = solarPrivateConfig; overflow = solarPrivateOverflow; portEXIT_CRITICAL(&solarPrivateMux);
    if (overflow != seenOverflow) {
      seenOverflow = overflow;
      uint32_t kind;
      portENTER_CRITICAL(&solarPrivateMux); kind = solarPrivateReceiveStats.lastFailureKind; portEXIT_CRITICAL(&solarPrivateMux);
      fail(-10, kind == 1 ? "Bluetooth event queue full; session invalidated" :
        kind == 2 ? "Bluetooth notification exceeds receive capacity; session invalidated" :
                    "Bluetooth notification copy failed; session invalidated");
    }
    if (desired.generation != config.generation) {
      targetChanged = true; // The configured identity changed and the old session must not retain its backoff.
      if (state.connected || openOutstanding) fail(-11, "Configured charger identity changed; closing old session");
      config = desired; state.generation = config.generation;
      strlcpy(state.id, config.id, sizeof(state.id));
      state.authenticationRequired = false;
      state.identity = false; state.modeMs = 0; state.modeReadbackStale = false; state.telemetry = SolarPrivateTelemetry{}; telemetryQueryIndex = 0;
      nextProfileRead = 0; profileReadIndex = 0;
      serialSeen = productSeen = false;
      if (!state.connected && !openOutstanding) nextAttempt = now;
    } else {
      config.mayConnect = desired.mayConnect;
      // The first advertisement arrives after the initial identity copy.
      // Refresh its measured address type before initiating a connection.
      config.addressType = desired.addressType;
    }
    SolarPrivateEvent event{};
    for (unsigned drained = 0; drained < 12 && xQueueReceive(solarPrivateEvents, &event, 0) == pdTRUE; ++drained) {
      now = millis(); // Sample after dequeue: this event may postdate the loop's first clock read.
      if (event.event == SOLAR_OPEN) {
        openOutstanding = false;
        if (event.status != 0) { fail(event.status, "SmartSolar30 Bluetooth connection failed"); continue; }
        connection = event.connection; state.connected = true;
        if (state.phase != SOLAR_CONNECTING || event.generation != sessionGeneration) { fail(-12, "Late Bluetooth connection discarded"); continue; }
        ble_gap_conn_desc connectionDescription{};
        if (!ble_gap_conn_find(connection, &connectionDescription)) {
          state.connectionIntervalUnits = connectionDescription.conn_itvl;
          state.connectionLatency = connectionDescription.conn_latency;
          state.supervisionTimeoutUnits = connectionDescription.supervision_timeout;
        } else {
          state.connectionIntervalUnits = state.connectionLatency = state.supervisionTimeoutUnits = 0;
        }
        state.negotiatedMtu = ble_att_mtu(connection); mtuRequested = false; state.streamStartIndex = 0;
        state.telemetry.absorptionSettingMs = state.telemetry.floatSettingMs = state.telemetry.batteryTypeMs = 0;
        state.telemetry.minimumSettingMs = state.telemetry.maximumSettingMs = 0;
        memset(state.telemetry.presetSampleMs,0,sizeof(state.telemetry.presetSampleMs));
        state.telemetry.profileSweepMs=0;
        nextProfileRead = 0; profileReadIndex = 0;
        state.connectedMs = now; state.phase = SOLAR_AUTHENTICATING; deadline = now + 15000; state.phaseDeadlineMs = deadline;
        strlcpy(state.condition, "Authenticating the configured charger", sizeof(state.condition));
        const int pairingResult = ble_gap_security_initiate(connection);
        if (pairingResult == BLE_HS_EALREADY) {
          ble_gap_conn_desc existing{};
          if (!ble_gap_conn_find(connection, &existing) && existing.sec_state.encrypted && existing.sec_state.authenticated) {
            SolarPrivateEvent secured{}; secured.event = SOLAR_SECURED; secured.connection = connection;
            solarPrivateQueueEvent(secured, reinterpret_cast<void *>(static_cast<uintptr_t>(sessionGeneration)));
          } // Otherwise the already-running procedure must finish before the same deadline.
        } else if (pairingResult) { state.authenticationRequired = true; fail(pairingResult, "Bluetooth pairing could not start"); }
        continue;
      }
      if (event.event == SOLAR_PASSKEY && event.connection == connection && event.generation == sessionGeneration) {
        if (event.bytes[0] != BLE_SM_IOACT_INPUT || strlen(config.pairingPin) != 6) {
          state.authenticationRequired = true; fail(BLE_HS_EAUTHEN, "Configured pairing PIN required for this charger"); continue;
        }
        ble_sm_io supplied{}; supplied.action = BLE_SM_IOACT_INPUT;
        supplied.passkey = strtoul(config.pairingPin, nullptr, 10);
        const int result = ble_sm_inject_io(connection, &supplied);
        if (result) { state.authenticationRequired = true; fail(result, "Bluetooth pairing PIN was not accepted"); }
        continue;
      }
      if (event.event == SOLAR_SECURED && event.connection == connection && event.generation == sessionGeneration && state.phase == SOLAR_AUTHENTICATING) {
        ble_gap_conn_desc secured{};
        if (event.status || ble_gap_conn_find(connection, &secured) || !secured.sec_state.encrypted || !secured.sec_state.authenticated) {
          state.authenticationRequired = true; fail(event.status ? event.status : BLE_HS_EAUTHEN, "Bluetooth pairing did not authenticate the charger"); continue;
        }
        if (!mtuRequested) {
          mtuRequested = true;
          const int result = ble_gattc_exchange_mtu(connection, solarPrivateMtuExchanged,
            reinterpret_cast<void *>(static_cast<uintptr_t>(sessionGeneration)));
          if (result) fail(result, "Private Bluetooth packet-size negotiation could not start");
          else strlcpy(state.condition, "Negotiating private Bluetooth packet size", sizeof(state.condition));
        }
        continue;
      }
      if (event.event == SOLAR_MTU_READY && event.connection == connection && event.generation == sessionGeneration && state.phase == SOLAR_AUTHENTICATING) {
        if (event.status || event.length < 23 || event.length > VICTRON_BLE_ATT_MTU) {
          fail(event.status ? event.status : -13, "Private Bluetooth packet-size negotiation failed"); continue;
        }
        state.negotiatedMtu = event.length;
        state.phase = SOLAR_DISCOVERING; deadline = now + 8000; state.phaseDeadlineMs = deadline;
        strlcpy(state.condition, "Discovering private charger channels", sizeof(state.condition));
        serviceStart = serviceEnd = 0; memset(handles, 0, sizeof(handles)); memset(descriptors, 0, sizeof(descriptors)); memset(ends, 0, sizeof(ends));
        const auto uuid = solarPrivateUuid(1);
        const int result = ble_gattc_disc_svc_by_uuid(connection, &uuid.u, solarPrivateServiceFound, reinterpret_cast<void *>(static_cast<uintptr_t>(sessionGeneration)));
        if (result != 0) fail(result, "Bluetooth service discovery could not start");
        continue;
      }
      if (event.connection != connection) continue;
      if (event.event == SOLAR_CONN_TIMING) {
        ble_gap_conn_desc connectionDescription{};
        if (!ble_gap_conn_find(connection, &connectionDescription)) {
          state.connectionIntervalUnits = connectionDescription.conn_itvl;
          state.connectionLatency = connectionDescription.conn_latency;
          state.supervisionTimeoutUnits = connectionDescription.supervision_timeout;
        }
        continue;
      }
      if (event.event == SOLAR_CLOSED) {
        if (event.generation != sessionGeneration) continue;
        state.connected = false; openOutstanding = false;
        state.lastDisconnectMs = event.receivedMs; state.lastDisconnectStatus = event.status;
        // Closing after a failed discovery/subscription must preserve its
        // original reason instead of replacing it with our local disconnect.
        if (state.phase != SOLAR_WAITING) fail(event.status, "SmartSolar30 Bluetooth disconnected");
        continue;
      }
      if (event.generation != sessionGeneration || !state.connected || state.phase == SOLAR_WAITING) continue;
      void *context = reinterpret_cast<void *>(static_cast<uintptr_t>(sessionGeneration));
      if (event.event == SOLAR_SERVICE && state.phase == SOLAR_DISCOVERING) {
        serviceStart = event.handle; serviceEnd = event.length;
      } else if (event.event == SOLAR_SERVICE_DONE && state.phase == SOLAR_DISCOVERING) {
        if (event.status || !serviceStart || !serviceEnd) { fail(event.status ? event.status : -13, "Private Bluetooth service unavailable"); continue; }
        const int result = ble_gattc_disc_all_chrs(connection, serviceStart, serviceEnd, solarPrivateCharacteristicFound, context);
        if (result) fail(result, "Private characteristic discovery could not start");
      } else if (event.event == SOLAR_CHARACTERISTIC && state.phase == SOLAR_DISCOVERING) {
        for (uint8_t i = 0; i < 3; ++i)
          if (handles[i] && ends[i] == serviceEnd && event.length > handles[i]) ends[i] = event.length - 1;
        if (event.bytes[0] >= 2 && event.bytes[0] <= 4) {
          if (!(event.bytes[1] & BLE_GATT_CHR_PROP_NOTIFY) || !(event.bytes[1] & BLE_GATT_CHR_PROP_WRITE_NO_RSP)) { fail(-13, "Required private channel properties unavailable"); continue; }
          const uint8_t index = solarPrivateChannelIndex(event.bytes[0]); handles[index] = event.handle; ends[index] = serviceEnd;
          state.channelDiscoveryMask |= static_cast<uint8_t>(1U << index);
        }
      } else if (event.event == SOLAR_CHARACTERISTICS_DONE && state.phase == SOLAR_DISCOVERING) {
        if (event.status || !handles[0] || !handles[1] || !handles[2]) { fail(event.status ? event.status : -13, "Required private Bluetooth channels unavailable"); continue; }
        state.phase = SOLAR_SUBSCRIBING; subscribeIndex = 0; deadline = now + 5000; state.phaseDeadlineMs = deadline;
        const int result = ble_gattc_disc_all_dscs(connection, handles[0], ends[0], solarPrivateDescriptorFound, context);
        if (result) fail(result, "Private descriptor discovery could not start");
      } else if (event.event == SOLAR_DESCRIPTOR && state.phase == SOLAR_SUBSCRIBING && event.length == handles[subscribeIndex]) {
        descriptors[subscribeIndex] = event.handle;
      } else if (event.event == SOLAR_DESCRIPTORS_DONE && state.phase == SOLAR_SUBSCRIBING) {
        if (event.status || !descriptors[subscribeIndex]) { fail(event.status ? event.status : -13, "Private notification descriptor unavailable"); continue; }
        const uint8_t enabled[] = {1,0};
        const int result = ble_gattc_write_flat(connection, descriptors[subscribeIndex], enabled, sizeof(enabled), solarPrivateSubscribed, context);
        if (result) fail(result, "Private notification subscription could not start");
      } else if (event.event == SOLAR_SUBSCRIBED && state.phase == SOLAR_SUBSCRIBING) {
        if (event.status) {
          state.authenticationRequired = event.status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHEN);
          fail(event.status, state.authenticationRequired ? "Bluetooth pairing required before charger control" : "Private subscription rejected");
          continue;
        }
        if (++subscribeIndex < 3) {
          const int result = ble_gattc_disc_all_dscs(connection, handles[subscribeIndex], ends[subscribeIndex], solarPrivateDescriptorFound, context);
          if (result) fail(result, "Private descriptor discovery could not start");
        } else { state.phase = SOLAR_BOOTSTRAP; bootstrapIndex = 0; nextWrite = now; deadline = now + 5000; state.phaseDeadlineMs = deadline; }
      } else if (event.event == SOLAR_AUTHENTICATION_BLOCKED) {
        state.authenticationRequired = true;
        fail(event.status, "Charger requires authentication; no configured credentials supplied");
      } else if (event.event == SOLAR_NOTIFICATION && event.handle == handles[0]) {
        ++state.channelTwoNotificationCount;
        state.lastPrivateNotificationMs = event.receivedMs;
        if (event.length == 2 && event.bytes[0] == 0xf9 && event.bytes[1] == 0x01) ++state.channelTwoRefreshAckCount;
      } else if (event.event == SOLAR_NOTIFICATION && (event.handle == handles[1] || event.handle == handles[2])) {
        const bool fromBulkChannel = event.handle == handles[2];
        if (fromBulkChannel) { ++state.channelFourNotificationCount; state.lastChannelFourMs = event.receivedMs; }
        else { ++state.channelThreeNotificationCount; state.lastChannelThreeMs = event.receivedMs; }
        state.receivedBytes += event.length;
        if (!parser.append(event.bytes, event.length)) { ++state.parserErrorCount; fail(-14, "Private response exceeded bounded parser"); continue; }
        uint16_t reg; uint8_t value[64]; size_t length;
        while (parser.next(reg, value, length)) {
          state.lastPrivateRegister = reg; state.lastPrivateNotificationMs = event.receivedMs;
          state.lastPrivateRecordCompletionChannel = fromBulkChannel ? 4 : 3;
          solarPrivateDecodeTelemetry(state.telemetry, reg, value, length, event.receivedMs);
          const bool presetSelection = command.settingReg==0xedf1;
          if (state.pending && command.settingReg && reg==command.settingReg && length==(presetSelection?1:(command.presetField?SOLAR_PRESET_FIELDS[command.presetField-1].bytes:2)) &&
              static_cast<int32_t>(event.receivedMs-modeGetMs)>0 && (commandPhase==3 || commandPhase==5)) {
            const uint16_t actual=length==1 ? value[0] : value[0]|(static_cast<uint16_t>(value[1])<<8);
            if (commandPhase==3 && actual==command.expectedCv) {
              commandPhase=4;
            } else {
              state.readbackMatched=commandPhase==5 && state.sent && actual==command.settingCv;
              if (state.readbackMatched) state.verifiedProfileSequence=command.sequence;
              if (presetSelection || command.presetField) { nextProfileRead=0; profileReadIndex=0; }
              state.completedSequence=command.sequence; state.pending=false; commandPhase=0;
            }
          }
          if (reg == 0x010a && length && length < sizeof(state.serial)) {
            ++state.serialResponseCount;
            memset(state.serial, 0, sizeof(state.serial)); memcpy(state.serial, value, length);
            size_t textLength = length;
            while (textLength && !value[textLength - 1]) --textLength;
            serialSeen = textLength == strlen(config.serial) && !memcmp(value, config.serial, textLength);
            if (!serialSeen) { fail(-15, "Live charger serial does not match configured identity"); break; }
          } else if (reg == 0x0100 && length >= 3) {
            ++state.productResponseCount;
            state.product = value[1] | (value[2] << 8); productSeen = state.product == 0xa056;
            if (!productSeen) { fail(-16, "Charger product has not been commissioned for private control"); break; }
          } else if (reg == 0x0200 && length == 1) {
            ++state.modeResponseCount;
            state.mode = value[0]; state.modeMs = event.receivedMs; ++state.modeSequence;
            // Pin the verified identity to this authenticated connection. Fresh valid mode replies
            // keep that connection proof usable; a failed or replaced connection clears identity.
            if (state.identity && (state.mode == 1 || state.mode == 4)) state.identityMs = event.receivedMs;
            if (state.modeReadbackStale && state.identity && (state.mode == 1 || state.mode == 4)) {
              state.modeReadbackStale = false;
              state.error = 0;
              strlcpy(state.condition, "Fresh device mode readback restored charger control", sizeof(state.condition));
            }
            if (state.pending && !command.settingReg) {
              state.commandModeNotificationMs = event.receivedMs;
              state.commandModeNotificationSequence = state.modeSequence;
              state.commandModeNotificationValue = value[0];
            }
            solarPrivateHex(value, length, state.lastReadback, sizeof(state.lastReadback));
            if (state.pending && commandPhase == 1 && state.modeSequence > modeBoundary &&
                state.commandSetSubmittedMs && static_cast<int32_t>(event.receivedMs - state.commandSetSubmittedMs) >= 0 &&
                state.mode == command.mode) {
              state.readbackMatched = true;
              state.completedSequence = command.sequence; state.pending = false; commandPhase = 0;
              state.error = 0;
              strlcpy(state.condition, "Device mode confirmed by newer notification after command SET", sizeof(state.condition));
            }
            if (state.pending && commandPhase == 2 && state.modeSequence > modeBoundary && static_cast<int32_t>(event.receivedMs - modeGetMs) > 0) {
              state.readbackMatched = state.mode == command.mode;
              state.completedSequence = command.sequence; state.pending = false; commandPhase = 0;
              state.error = state.readbackMatched ? 0 : -17;
              strlcpy(state.condition, state.readbackMatched ? "Device mode confirmed by newer readback" : "Device mode readback did not match command", sizeof(state.condition));
            }
          }
        }
        if (state.phase == SOLAR_IDENTITY && solarPrivateIdentityGateSatisfied(serialSeen, productSeen,
            state.modeSequence, identityModeBoundary, state.modeMs, state.mode, now)) {
          state.identity = true; state.identityMs = now;
          state.phase = SOLAR_READY; state.phaseDeadlineMs = 0; state.error = 0; state.modeReadbackStale = false;
          telemetryQueryIndex = 0; nextWrite = now; nextPoll = now + 2000;
          strlcpy(state.condition, "Exact charger identity and device mode verified", sizeof(state.condition));
        }
      }
    }
    if (targetChanged) nextAttempt = now; // Make the newly selected charger eligible after any stale callback is drained.
    now = millis(); // Evaluate expiry after processing callbacks, never against a pre-event clock.
    if (state.phase >= SOLAR_CONNECTING && state.phase <= SOLAR_IDENTITY && static_cast<int32_t>(now - deadline) >= 0)
      fail(-18, "Private Bluetooth stage timed out; bounded retry pending");
    if (state.phase == SOLAR_WAITING && !state.connected && !openOutstanding && !state.authenticationRequired &&
        config.mayConnect && !bleScannerActive() &&
        config.serial[0] && strlen(config.pairingPin) == 6 && solarPrivateAddress(config.mac, address) && solarPrivateRetryDue(now, nextAttempt)) {
      parser.used = 0; serialSeen = productSeen = false; state.identity = false; state.modeMs = 0; state.modeReadbackStale = false;
      state.channelDiscoveryMask = 0;
      state.serial[0] = 0; state.product = 0; ++state.attempts; state.phase = SOLAR_CONNECTING;
      ++sessionGeneration;
      deadline = now + 10000; state.phaseDeadlineMs = deadline; openOutstanding = true;
      strlcpy(state.condition, "Connecting to configured SmartSolar", sizeof(state.condition));
      ble_addr_t peer{}; peer.type = config.addressType; state.peerAddressType = peer.type;
      for (uint8_t i = 0; i < 6; ++i) peer.val[5 - i] = address[i]; // NimBLE stores the address least-significant byte first.
      uint8_t ownAddressType = 0;
      int result = ble_hs_id_infer_auto(0, &ownAddressType);
      if (!result) result = ble_gap_connect(ownAddressType, &peer, 10000, nullptr, solarPrivateGapEvent,
        reinterpret_cast<void *>(static_cast<uintptr_t>(sessionGeneration)));
      if (result != 0) { openOutstanding = false; fail(result, "SmartSolar30 Bluetooth open could not start"); }
    }
    if (state.phase == SOLAR_BOOTSTRAP && static_cast<int32_t>(now - nextWrite) >= 0) {
      static const uint8_t frames[][12] = {{0xfa,0x80,0xff},{0xf9,0x80},{1},{1},{3,0},{6,0,0x82,0x18,0x93,0x42,0x10,0x27,3,1,3,3},{0xf9,0x41}};
      static const uint8_t lengths[] = {3,2,1,1,2,12,2};
      const uint8_t channel = bootstrapIndex >= 3 && bootstrapIndex <= 5 ? 1 : 0;
      if (send(handles[channel], frames[bootstrapIndex], lengths[bootstrapIndex])) {
        if (++bootstrapIndex == 7) { state.phase = SOLAR_IDENTITY; queryIndex = 0; identityModeBoundary = state.modeSequence; nextRefresh = solarPrivateNextRefreshDeadline(now); deadline = now + 6000; state.phaseDeadlineMs = deadline; }
      } else ++state.bootstrapWriteFailureCount;
      nextWrite = now + 100;
    }
    if (state.phase == SOLAR_IDENTITY && state.streamStartIndex < sizeof(SOLAR_STREAM_START_REGISTERS) / sizeof(SOLAR_STREAM_START_REGISTERS[0]) &&
        static_cast<int32_t>(now - nextWrite) >= 0) {
      if (!get(SOLAR_STREAM_START_REGISTERS[state.streamStartIndex], handles[1])) ++state.telemetryGetFailureCount;
      ++state.streamStartIndex; nextWrite = now + 80;
    }
    if (state.phase == SOLAR_IDENTITY && state.streamStartIndex == sizeof(SOLAR_STREAM_START_REGISTERS) / sizeof(SOLAR_STREAM_START_REGISTERS[0]) &&
        queryIndex < 3 && static_cast<int32_t>(now - nextWrite) >= 0) {
      // Keep the proven single-register request format on 0003. Both 0003 and
      // 0004 notifications feed the same ordered response parser.
      if (!get(solarPrivateIdentityQueryRegister(queryIndex), handles[1])) ++state.identityGetFailureCount;
      ++queryIndex; nextWrite = now + 120;
    }
    // A missed startup identity response gets a bounded read-only retry.
    if (state.phase == SOLAR_IDENTITY && queryIndex == 3 && static_cast<int32_t>(now - nextWrite) >= 1000) queryIndex = 0;
    if (!state.pending && !state.refreshing && xQueueReceive(solarPrivateCommands, &command, 0) == pdTRUE) {
      state.sequence = command.sequence; state.sent = false; state.readbackMatched = false;
      const bool validProfile = (command.settingReg==0xedf7 || command.settingReg==0xedf6) &&
          state.telemetry.batteryType==0xff && state.telemetry.batteryTypeMs && now-state.telemetry.batteryTypeMs<=90000 &&
          solarPrivateRangeFresh(state.telemetry, now) && command.settingCv >= state.telemetry.minimumSettingCv &&
          command.settingCv <= state.telemetry.maximumSettingCv;
      const bool presetSelection = command.settingReg==0xedf1 && state.mode==4 &&
          state.product==0xa056 && ((command.settingCv==255 && command.expectedCv>=1 && command.expectedCv<=8) ||
          (command.expectedCv==255 && command.settingCv>=1 && command.settingCv<=8));
      const bool copying=command.presetField && command.presetField<=SOLAR_PRESET_COUNT && state.mode==4 &&
          state.product==0xa056 && state.telemetry.batteryTypeMs && now-state.telemetry.batteryTypeMs<=90000 &&
          state.telemetry.batteryType==255 && command.settingReg==SOLAR_PRESET_FIELDS[command.presetField-1].reg;
      if (command.generation != config.generation || !solarPrivateFresh(state) || static_cast<int32_t>(now - command.deadline) >= 0 ||
          (command.settingReg ? (command.presetField ? !copying : (!validProfile && !presetSelection)) : (command.mode != 1 && command.mode != 4))) {
        state.completedSequence = command.sequence; state.error = -20;
        strlcpy(state.condition, "Command rejected: fresh exact identity and mode required", sizeof(state.condition));
      } else if (command.settingReg) {
        state.pending=true; modeGetMs=now; commandPhase=3;
        get(command.settingReg,handles[1]);
      } else {
        state.pending = true;
        modeBoundary = state.modeSequence;
        state.commandSetSubmittedMs = state.commandGetSubmittedMs = state.commandModeNotificationMs = 0;
        state.commandModeNotificationSequence = 0; state.commandModeNotificationValue = 0;
        state.commandDeadlineMs = command.deadline; state.commandTimedOutMs = 0;
        const uint8_t frame[] = {6,3,0x82,0x19,2,0,0x41,command.mode};
        solarPrivateHex(frame, sizeof(frame), state.lastWrite, sizeof(state.lastWrite));
        state.commandSetSubmittedMs = millis();
        if (send(handles[1], frame, sizeof(frame))) { state.sent = true; commandPhase = 1; nextWrite = now + 120; }
      }
    }
    if (state.pending && commandPhase==4 && static_cast<int32_t>(now-command.deadline)<0) {
      const bool presetSelection=command.settingReg==0xedf1;
      if ((presetSelection || command.presetField) && (!solarPrivateFresh(state) || state.mode!=4)) {
        state.completedSequence=command.sequence; state.pending=false; commandPhase=0; continue;
      }
      const uint8_t width=presetSelection?1:(command.presetField?SOLAR_PRESET_FIELDS[command.presetField-1].bytes:2);
      const uint8_t frame[]={6,3,0x82,0x19,static_cast<uint8_t>(command.settingReg>>8),static_cast<uint8_t>(command.settingReg),
          static_cast<uint8_t>(0x40|width),static_cast<uint8_t>(command.settingCv),static_cast<uint8_t>(command.settingCv>>8)};
      state.sent=send(handles[1],frame,7+width); commandPhase=6; nextWrite=now+120;
      if (presetSelection || command.presetField) { nextProfileRead=0; profileReadIndex=0; state.telemetry.profileSweepMs=0; memset(state.telemetry.presetSampleMs,0,sizeof(state.telemetry.presetSampleMs)); }
    }
    if (state.pending && commandPhase==6 && static_cast<int32_t>(now-nextWrite)>=0) {
      modeGetMs=now; commandPhase=5; get(command.settingReg,handles[1]);
    }
    if (state.pending && commandPhase == 1 && static_cast<int32_t>(now - nextWrite) >= 0) {
      modeBoundary = state.modeSequence;
      modeGetMs = millis();
      if (get(0x0200, handles[1])) { state.commandGetSubmittedMs = millis(); commandPhase = 2; }
      else ++state.modeGetFailureCount;
    }
    if (solarPrivateExpireCommandReadback(state, command, now)) commandPhase = 0; // An uncertain command invalidates prior mode freshness without turning its timeout into a second transport error.
    // The commissioned Venus Bridge client renews all seven read-session frames
    // every four seconds; its shorter two-frame keepalive was measured ineffective.
    // Serialize renewal with mode commands so a command cannot split the sequence.
    if (state.phase == SOLAR_READY && !state.pending) {
      if (!state.refreshing && telemetryQueryIndex < sizeof(SOLAR_STARTUP_TELEMETRY_REGISTERS) / sizeof(SOLAR_STARTUP_TELEMETRY_REGISTERS[0]) &&
          static_cast<int32_t>(now - nextWrite) >= 0) {
        if (!get(SOLAR_STARTUP_TELEMETRY_REGISTERS[telemetryQueryIndex], handles[1])) ++state.telemetryGetFailureCount;
        ++telemetryQueryIndex;
        nextWrite = now + 80;
      }
      if (!state.refreshing && telemetryQueryIndex >= sizeof(SOLAR_STARTUP_TELEMETRY_REGISTERS) / sizeof(SOLAR_STARTUP_TELEMETRY_REGISTERS[0]) &&
          !solarPrivateRefreshDue(now, nextRefresh) && static_cast<int32_t>(now - nextWrite) >= 0 &&
          (!nextProfileRead || static_cast<int32_t>(now - nextProfileRead) >= 0)) {
        static constexpr uint16_t profileMeta[]={0xedf1,0x2211,0x2212};
        const uint16_t reg=profileReadIndex<3 ? profileMeta[profileReadIndex] : SOLAR_PRESET_FIELDS[profileReadIndex-3].reg;
        get(reg, handles[1]);
        profileReadIndex=(profileReadIndex+1)%(3+SOLAR_PRESET_COUNT);
        if (!profileReadIndex) state.telemetry.profileSweepMs=now;
        nextProfileRead = now + (profileReadIndex ? 160UL : 60000UL);
        nextWrite = now + 80;
      }
      if (telemetryQueryIndex >= sizeof(SOLAR_STARTUP_TELEMETRY_REGISTERS) / sizeof(SOLAR_STARTUP_TELEMETRY_REGISTERS[0]) &&
          !state.refreshing && solarPrivateRefreshDue(now, nextRefresh)) {
        state.refreshing = true; refreshIndex = 0; refreshWrite = now;
      }
      if (state.refreshing && static_cast<int32_t>(now - refreshWrite) >= 0) {
        static const uint8_t frames[][12] = {{0xfa,0x80,0xff},{0xf9,0x80},{1},{1},{3,0},{6,0,0x82,0x18,0x93,0x42,0x10,0x27,3,1,3,3},{0xf9,0x41}};
        static const uint8_t lengths[] = {3,2,1,1,2,12,2};
        const uint8_t channel = refreshIndex >= 3 && refreshIndex <= 5 ? 1 : 0;
        if (send(handles[channel], frames[refreshIndex], lengths[refreshIndex])) {
          if (++refreshIndex == 7) { state.refreshing = false; telemetryQueryIndex = 0; ++state.refreshCount; state.refreshedMs = now;
            nextRefresh = solarPrivateNextRefreshDeadline(now); nextWrite = now + 120; nextPoll = now + 120; }
        } else ++state.refreshWriteFailureCount;
        refreshWrite = now + 100;
      }
      if (state.phase != SOLAR_READY) { publish(); ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10)); continue; }
      if (!state.refreshing && static_cast<int32_t>(now - nextPoll) >= 0) {
        if (!get(0x0200, handles[1])) ++state.modeGetFailureCount;
        nextPoll = now + 2000;
      }
      if (solarPrivateModeEvidenceStale(now, state)) {
        if (state.error == -21 && !state.modeMs) {
          // Keep the specific unconfirmed-command result when mode evidence
          // stays unavailable through the normal freshness window.
          state.identity = false; state.phase = SOLAR_WAITING; state.refreshing = false;
          commandPhase = 0; nextAttempt = now + SOLAR_RETRY_MS;
          if (state.connected) ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
        } else if (solarPrivateSessionTrafficStale(now, state)) {
          fail(-22, "Private charger session stopped responding; reconnect required");
          nextAttempt = now + 1000;
        } else if (!state.modeReadbackStale) {
          state.failedPhase = state.phase; state.failureMs = now; state.modeReadbackStale = true;
          strlcpy(state.condition, "Device mode readback stale; active telemetry session retained", sizeof(state.condition));
        }
      }
    }
    publish(); ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
  }
}
} // The private worker publishes fixed snapshots; only the normal state owner applies them to ControllerState.

// A rotary selection can load previous custom values. Keep the charger stopped
// across a lost reply or controller reboot until the measured settings agree.
struct SmartSolarPresetRecord {
  uint8_t version=2, original=0, restoring=0;
  char id[24]{}, serial[32]{}, mac[18]{};
  uint16_t mask=0, values[16]{};
};
static SmartSolarPresetRecord presetRecord;
static_assert(sizeof(SmartSolarPresetRecord)<=128);
static constexpr size_t SOLAR_LEGACY_PRESET_BYTES=offsetof(SmartSolarPresetRecord,values)+12*sizeof(uint16_t);
static uint32_t presetCopySession=0,presetCopyStartMs=0;
static uint16_t presetAttemptedFields=0,presetDifferentFields=0;
static uint16_t presetOriginalValues[16]{},presetCustomValues[16]{};
static uint16_t presetOriginalMask=0,presetCustomMask=0;
static int8_t presetProblemField=-1;
static const char *presetOutcome="idle";
static constexpr uint16_t SOLAR_REQUIRED_PRESET_FIELDS=0x0fff;
static bool presetStorageReady=false, presetRestoreSent=false;
static uint8_t presetFileSlot=0;
static uint32_t presetStorageReadMs=0;
static const char *presetStorageState="unread";
static constexpr uint64_t SOLAR_PRESET_FILE_TAG=0x5343000000000000ULL;
static uint32_t presetCheckAfterMs=0, presetLastStopMs=0;
static String presetResultId, presetResult;
static bool storeSmartSolarPresetRecord(const SmartSolarPresetRecord &record);
static uint16_t solarPresetMeasuredFields(const SolarPrivateTelemetry &t,uint32_t after);
static bool queueSmartSolarPresetType(const SolarPrivateSnapshot &state,uint8_t expected,uint8_t desired);
static bool queueSavedSolarField(const SolarPrivateSnapshot &s,unsigned field);
static bool lithiumPresetWithoutEqualization(const SmartSolarPresetRecord &r);
static uint16_t customPresetTarget(const SmartSolarPresetRecord &r,unsigned field);
static bool dormantLithiumField(const SmartSolarPresetRecord &r,unsigned field);
static void serviceSmartSolarPreset(const SolarPrivateSnapshot &s);

static void loadSmartSolarPresetRecord() {
  presetStorageReadMs=millis();
  presetStorageReady=false;
  presetStorageState="read_settings";
  nvs_handle_t h;
  esp_err_t result=nvs_open(SETTINGS_NAMESPACE,NVS_READONLY,&h);
  SmartSolarPresetRecord saved{};
  uint64_t selector=0;
  uint8_t slot=0;
  size_t storedBytes=sizeof(saved);
  if (result==ESP_OK) {
    result=nvs_get_u64(h,"solar_preset",&selector);
    if (result==ESP_ERR_NVS_TYPE_MISMATCH) {
      result=nvs_get_blob(h,"solar_preset",&saved,&storedBytes);
    } else if (result==ESP_OK) {
      slot=uint8_t(selector);
      uint32_t hash=0;
      bool read=false;
      if ((selector>>40)==(SOLAR_PRESET_FILE_TAG>>40) && (slot==1 || slot==2)) {
        read=readChargerPresetBackup(slot,&saved,storedBytes,hash);
        if (!read) { storedBytes=SOLAR_LEGACY_PRESET_BYTES; read=readChargerPresetBackup(slot,&saved,storedBytes,hash); }
      }
      if (!read || hash!=uint32_t(selector>>8)) {
        nvs_close(h); presetStorageState="check_card_copy"; return;
      }
    }
    nvs_close(h);
  }
  if (result==ESP_ERR_NVS_NOT_FOUND) {
    presetRecord={}; presetFileSlot=0; presetStorageReady=true; presetStorageState="idle"; return;
  }
  const bool format=(saved.version==1 && storedBytes==SOLAR_LEGACY_PRESET_BYTES && saved.mask<=0xfff) ||
      (saved.version==2 && storedBytes==sizeof(saved));
  if (result!=ESP_OK || !format || saved.original<1 || saved.original>8 || saved.restoring>1 ||
      !saved.id[0] || !memchr(saved.id,0,sizeof(saved.id)) || !memchr(saved.mac,0,sizeof(saved.mac)) ||
      !memchr(saved.serial,0,sizeof(saved.serial)) || !saved.mask) return;
  saved.version=2;
  presetCopySession=0; // Recovery after an interruption never authorizes another profile write.
  presetRecord=saved; presetFileSlot=slot; presetStorageReady=true;
  presetStorageState=slot?"verified_card":"verified_settings";
}

static bool storeSmartSolarPresetRecord(const SmartSolarPresetRecord &record) {
  nvs_handle_t h;
  presetStorageState="write_settings";
  if (nvs_open(SETTINGS_NAMESPACE,NVS_READWRITE,&h)!=ESP_OK) return false;
  esp_err_t result=ESP_OK;
  uint8_t slot=0;
  uint64_t selector=0;
  if (!record.original) {
    result=nvs_erase_key(h,"solar_preset");
    if (result==ESP_ERR_NVS_NOT_FOUND) result=ESP_OK;
  } else {
    // Never overwrite the selected file before the replacement selector commits.
    const bool useLegacy=presetRecord.original && !presetFileSlot;
    slot=presetFileSlot==1?2:1;
    uint32_t hash=0;
    if (!useLegacy && writeChargerPresetBackup(slot,&record,sizeof(record),hash)) {
      selector=SOLAR_PRESET_FILE_TAG | (uint64_t(hash)<<8) | slot;
      result=nvs_set_u64(h,"solar_preset",selector);
    } else if (!presetFileSlot) {
      slot=0;
      result=nvs_set_blob(h,"solar_preset",&record,sizeof(record));
    } else {
      nvs_close(h); presetStorageState="write_card_copy"; return false;
    }
  }
  if (result==ESP_OK) result=nvs_commit(h);
  if (result==ESP_OK) {
    uint64_t actual=0;
    if (!record.original) {
      result=nvs_get_u64(h,"solar_preset",&actual)==ESP_ERR_NVS_NOT_FOUND?ESP_OK:ESP_FAIL;
    } else if (slot) {
      result=nvs_get_u64(h,"solar_preset",&actual);
      if (result==ESP_OK && actual!=selector) result=ESP_FAIL;
    } else {
      SmartSolarPresetRecord actualRecord{};
      size_t size=sizeof(actualRecord);
      result=nvs_get_blob(h,"solar_preset",&actualRecord,&size);
      if (result==ESP_OK && (size!=sizeof(record) || memcmp(&actualRecord,&record,size))) result=ESP_FAIL;
    }
  }
  nvs_close(h);
  if (result!=ESP_OK) { presetStorageReady=false; presetStorageReadMs=millis(); return false; }
  presetRecord=record; presetFileSlot=slot;
  presetStorageState=!record.original?"idle":(slot?"verified_card":"verified_settings");
  return true;
}

bool smartSolarPresetPending(const char *id) {
  const auto *device=id ? findModularDevice(id) : nullptr;
  if (!presetStorageReady) return device && device->family==ModularDeviceFamily::VICTRON_SMARTSOLAR;
  return device && presetRecord.original && !strcmp(presetRecord.id,id) &&
      !strcmp(presetRecord.serial,device->serial) && !strcasecmp(presetRecord.mac,device->address);
}

static uint16_t solarPresetMeasuredFields(const SolarPrivateTelemetry &t,uint32_t after) {
  const uint32_t now=millis();
  if (!t.profileSweepMs || (after && int32_t(t.profileSweepMs-after)<=0) || now-t.profileSweepMs>90000) return 0;
  uint16_t mask=0;
  for (unsigned i=0;i<SOLAR_PRESET_COUNT;++i) {
    const uint32_t stamp=t.presetSampleMs[i];
    if (stamp && (!after || int32_t(stamp-after)>0) && now-stamp<=90000) mask |= 1U<<i;
  }
  return mask;
}

static bool queueSmartSolarPresetType(const SolarPrivateSnapshot &state,uint8_t expected,uint8_t desired) {
  if (!solarPrivateCommands || state.pending || state.mode!=4 || !solarPrivateFresh(state)) return false;
  SolarPrivateCommand command{state.generation,++solarPrivateRequestSequence,millis()+3500,0};
  command.settingReg=0xedf1; command.expectedCv=expected; command.settingCv=desired;
  return xQueueSend(solarPrivateCommands,&command,0)==pdTRUE;
}

bool requestSmartSolarEditablePreset(const char *id,unsigned expectedPreset,String &error) {
  const auto *device=findModularDevice(id);
  const auto s=solarPrivateSnapshot();
  if (!presetStorageReady || !device || !device->enabled || !smartSolarControlReadyFor(id) ||
      s.product!=0xa056 || !controllerConfig.chargerServiceEnabled || !solarPrivateFresh(s) || !batteryState.jbdFresh()) {
    error="Waiting for the battery and the paired charger."; return false;
  }
  if (presetRecord.original) {
    if (smartSolarPresetPending(id) && presetRecord.restoring && s.mode==4) {
      presetRestoreSent=false; return true;
    }
    error="A charge profile is already being checked."; return false;
  }
  if (s.mode!=4) { error="Stop this charger before enabling voltage editing."; return false; }
  const auto &t=s.telemetry;
  const uint16_t mask=solarPresetMeasuredFields(t,0);
  // Voltage, equalization, temperature compensation, absorption time and current limit.
  if (!solarPrivateRangeFresh(t,millis()) || (mask&SOLAR_REQUIRED_PRESET_FIELDS)!=SOLAR_REQUIRED_PRESET_FIELDS || !t.batteryTypeMs ||
      millis()-t.profileSweepMs<400 || millis()-t.batteryTypeMs>90000 || t.batteryType!=expectedPreset || expectedPreset<1 || expectedPreset>8) {
    error="Waiting for the current rotary preset and charge settings."; return false;
  }
  if (expectedPreset==8 && ((mask&0x4fff)!=0x4fff || t.presetValues[4]!=0)) {
    error="Waiting for the lithium temperature and equalization settings."; return false;
  }
  if (!controllerConfig.chargerCeilingCv(0) || t.presetValues[0]>controllerConfig.chargerCeilingCv(0) || // Check absorption against the selected bank.
      t.presetValues[1]>controllerConfig.chargerCeilingCv(1) || // Check float before committing the preset.
      t.presetValues[0]<t.presetValues[1] || t.presetValues[1]<t.minimumSettingCv || t.presetValues[0]>t.maximumSettingCv ||
      (t.presetValues[4] && t.presetValues[2]>controllerConfig.chargerCeilingCv(2))) {
    error="Check the existing voltages and battery maximum before changing presets."; return false;
  }
  SmartSolarPresetRecord saved;
  saved.original=expectedPreset; saved.mask=mask;
  memcpy(saved.values,t.presetValues,sizeof(saved.values));
  strlcpy(saved.id,id,sizeof(saved.id)); strlcpy(saved.serial,device->serial,sizeof(saved.serial));
  strlcpy(saved.mac,device->address,sizeof(saved.mac));
  if (!storeSmartSolarPresetRecord(saved)) { error="Could not save the original charger settings."; return false; }
  presetResultId=id; presetResult="Checking charge settings."; presetCheckAfterMs=millis(); presetRestoreSent=false;
  presetCopySession=s.connectedMs; presetCopyStartMs=millis(); presetAttemptedFields=presetDifferentFields=0;
  presetOriginalMask=mask; presetCustomMask=0; presetProblemField=-1; presetOutcome="checking";
  memcpy(presetOriginalValues,saved.values,sizeof(presetOriginalValues));
  if (!queueSmartSolarPresetType(s,expectedPreset,255)) {
    if (storeSmartSolarPresetRecord(SmartSolarPresetRecord{})) presetResult="The charger is busy. Try again.";
    error=presetResult; return false;
  }
  return true;
}

// Rotary type 8 has no equalization stage. In user mode both automatic and
// manual equalization must stay inactive: zero interval, zero current and
// a voltage cap equal to the pack's measured normal absorption setting.
static bool lithiumPresetWithoutEqualization(const SmartSolarPresetRecord &r) {
  return r.original==8 && (r.mask&0x4fff)==0x4fff && r.values[4]==0;
}
static uint16_t customPresetTarget(const SmartSolarPresetRecord &r,unsigned field) {
  if (lithiumPresetWithoutEqualization(r)) {
    if (field==2) return r.values[0];
    if (field==5) return 0;
  }
  return r.values[field];
}
static bool dormantLithiumField(const SmartSolarPresetRecord &r,unsigned field) {
  return lithiumPresetWithoutEqualization(r) && (field==12 || field==13);
}

static bool queueSavedSolarField(const SolarPrivateSnapshot &s,unsigned field) {
  if (field>=SOLAR_PRESET_COUNT || !batteryState.jbdFresh() || !controllerConfig.chargerServiceEnabled ||
      !smartSolarControlReadyFor(s.id) || s.mode!=4 || !solarPrivateFresh(s) || s.product!=0xa056) return false;
  const auto &t=s.telemetry;
  const uint16_t value=customPresetTarget(presetRecord,field),reg=SOLAR_PRESET_FIELDS[field].reg;
  if (field<3 && (!solarPrivateRangeFresh(t,millis()) || value<t.minimumSettingCv || value>t.maximumSettingCv ||
      ((field!=2 || presetRecord.values[4]) && value>controllerConfig.chargerCeilingCv(field)))) return false;
  if (reg==0xedf2 && (int16_t(value)<-2100 || int16_t(value)>2100)) return false;
  SolarPrivateCommand cmd{s.generation,++solarPrivateRequestSequence,millis()+3500,0};
  cmd.presetField=field+1; cmd.settingReg=reg; cmd.expectedCv=t.presetValues[field]; cmd.settingCv=value;
  if (xQueueSend(solarPrivateCommands,&cmd,0)!=pdTRUE) return false;
  return true;
}

static void serviceSmartSolarPreset(const SolarPrivateSnapshot &s) {
  if (!presetRecord.original || !smartSolarPresetPending(s.id) || !solarPrivateFresh(s)) return;
  if (s.mode!=4) {
    if (millis()-presetLastStopMs>=10000) {
      String reason; presetLastStopMs=millis(); setSmartSolarChargeEnabledBleFor(s.id,false,reason);
    }
    return;
  }
  const auto &t=s.telemetry;
  if (s.pending || !t.batteryTypeMs || (presetCheckAfterMs && int32_t(t.batteryTypeMs-presetCheckAfterMs)<=0) ||
      millis()-t.batteryTypeMs>90000 ||
      (solarPresetMeasuredFields(t,presetCheckAfterMs)&presetRecord.mask)!=presetRecord.mask) return;
  const bool editable=t.batteryType==255 && !presetRecord.restoring;
  uint16_t difference=0;
  for (unsigned i=0;i<SOLAR_PRESET_COUNT;++i) {
    if (!(presetRecord.mask&(1U<<i)) || (editable && dormantLithiumField(presetRecord,i))) continue;
    const uint16_t desired=editable?customPresetTarget(presetRecord,i):presetRecord.values[i];
    if (t.presetValues[i]!=desired) difference|=1U<<i;
  }
  if (editable) {
    memcpy(presetCustomValues,t.presetValues,sizeof(presetCustomValues));
    presetCustomMask=presetRecord.mask;
  }
  presetResultId=s.id;
  if (!difference && (t.batteryType==presetRecord.original || (t.batteryType==255 && !presetRecord.restoring))) {
    const bool lithium=editable && lithiumPresetWithoutEqualization(presetRecord);
    if (storeSmartSolarPresetRecord(SmartSolarPresetRecord{})) {
      if (editable) presetOutcome="confirmed";
      presetResult=editable?(lithium?"Voltage editing enabled. Lithium settings confirmed.":"Voltage editing enabled. Existing settings confirmed.")
          :"Original rotary preset confirmed.";
      logEvent("info",s.id,presetResult);
    }
    return;
  }
  if (t.batteryType!=255) { presetResult="Check the rotary preset. Charging is on hold."; return; }
  if (!presetRecord.restoring && difference) {
    presetDifferentFields|=difference;
    // Every attempted field was read again after the last change. A missed
    // immediate reply is harmless only if this later full sweep confirms it.
    const bool sameSession=presetCopySession && presetCopySession==s.connectedMs;
    const bool inTime=millis()-presetCopyStartMs<240000;
    const bool canCopy=sameSession && inTime && !(difference&presetAttemptedFields);
    if (canCopy) {
      // Disable automatic equalization first. Lower float ahead of absorption
      // if the previously stored custom float is above the target absorption.
      unsigned field=0;
      if ((difference&(1U<<4)) && !presetRecord.values[4]) field=4;
      else if (lithiumPresetWithoutEqualization(presetRecord) && (difference&(1U<<5))) field=5;
      else if ((difference&3)==3 && t.presetValues[1]>presetRecord.values[0]) field=1;
      else while (!(difference&(1U<<field))) ++field;
      if (!batteryState.jbdFresh() || !solarPrivateRangeFresh(t,millis()) || !smartSolarControlReadyFor(s.id)) {
        presetOutcome="waiting_for_readings"; return;
      }
      presetProblemField=field;
      if (queueSavedSolarField(s,field)) {
        presetAttemptedFields|=1U<<field; presetCheckAfterMs=millis();
        presetOutcome="checking_field"; presetResult="Preserving the original charge settings."; return;
      }
      presetOutcome="field_could_not_be_submitted";
    } else if (difference&presetAttemptedFields) {
      unsigned field=0;while (!(difference&presetAttemptedFields&(1U<<field))) ++field;
      presetProblemField=field; presetOutcome="field_readback_differs";
    } else presetOutcome=sameSession?"time_expired":"session_interrupted";
  }
  if (!presetRecord.restoring) {
    auto restore=presetRecord; restore.restoring=1;
    if (!storeSmartSolarPresetRecord(restore)) return;
  }
  presetResult="Restoring the original rotary preset. Charging is on hold.";
  if (!presetRestoreSent && queueSmartSolarPresetType(s,255,presetRecord.original)) {
    presetRestoreSent=true; presetCheckAfterMs=millis();
  }
}

String smartSolarPresetStatus(const char *id) {
  const auto s=solarPrivateSnapshot();
  const auto &t=s.telemetry;
  const bool current=!strcmp(s.id,id) && solarPrivateFresh(s) && t.batteryTypeMs && millis()-t.batteryTypeMs<=90000;
  const bool pending=smartSolarPresetPending(id);
  const uint16_t measured=current && (pending || millis()-t.profileSweepMs>=400)?solarPresetMeasuredFields(t,pending?presetCheckAfterMs:0):0;
  uint16_t changed=0;
  if (pending) for (unsigned i=0;i<SOLAR_PRESET_COUNT;++i) {
    if ((measured&presetRecord.mask&(1U<<i)) && t.presetValues[i]!=presetRecord.values[i]) changed|=1U<<i;
  }
  return String("{\"type\":")+(current?String(t.batteryType):String("null"))+",\"pending\":"+(pending?"true":"false")+
      ",\"measured_fields\":"+measured+",\"required_fields\":"+SOLAR_REQUIRED_PRESET_FIELDS+
      ",\"saved_fields\":"+(pending?presetRecord.mask:0)+",\"changed_fields\":"+changed+
      ",\"observed_differences\":"+(presetResultId==id?presetDifferentFields:0)+",\"attempted_fields\":"+(presetResultId==id?presetAttemptedFields:0)+",\"recovery_storage\":\""+presetStorageState+"\""+
      ",\"restoring\":"+(pending&&presetRecord.restoring?"true":"false")+",\"message\":\""+
      jsonEscape(presetResultId==id?presetResult:String())+"\"}";
}

String smartSolarPresetReadings(const char *id) {
  const auto s=solarPrivateSnapshot();
  const bool live=!strcmp(id,s.id) && solarPrivateFresh(s);
  const uint16_t measured=live?solarPresetMeasuredFields(s.telemetry,0):0;
  const bool recorded=presetResultId==id && presetOriginalMask;
  String out=String("{\"outcome\":\"")+(recorded?presetOutcome:"idle")+"\",\"problem_register\":"+
      (recorded && presetProblemField>=0 && strcmp(presetOutcome,"confirmed") ? String(SOLAR_PRESET_FIELDS[presetProblemField].reg) : String("null"))+
      ",\"fields\":[";
  for (unsigned i=0;i<SOLAR_PRESET_COUNT;++i) {
    if (i) out+=',';
    const uint16_t bit=1U<<i;
    out+=String("{\"register\":")+SOLAR_PRESET_FIELDS[i].reg+",\"width\":"+SOLAR_PRESET_FIELDS[i].bytes+
        ",\"current\":"+((measured&bit)?String(s.telemetry.presetValues[i]):String("null"))+
        ",\"original\":"+((recorded && (presetOriginalMask&bit))?String(presetOriginalValues[i]):String("null"))+
        ",\"last_custom\":"+((recorded && (presetCustomMask&bit))?String(presetCustomValues[i]):String("null"))+"}";
  }
  return out+"]}";
}

void beginSmartSolar30Control() {
  if (solarPrivateTask) return;
  loadSmartSolarPresetRecord();
  // NimBLE's device-wide capability allows passkey input. The credential is
  // injected only by our connection callback; JBD's telemetry path is unchanged.
  ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_KEYBOARD_ONLY;
  ble_hs_cfg.sm_mitm = 1;
  ble_hs_cfg.sm_bonding = 1;
  solarPrivateEvents = xQueueCreate(12, sizeof(SolarPrivateEvent));
  solarPrivateCommands = xQueueCreate(1, sizeof(SolarPrivateCommand));
  if (!solarPrivateEvents || !solarPrivateCommands) {
    if (solarPrivateEvents) vQueueDelete(solarPrivateEvents);
    if (solarPrivateCommands) vQueueDelete(solarPrivateCommands);
    solarPrivateEvents = solarPrivateCommands = nullptr;
    solarPrivatePublished.error = -30; strlcpy(solarPrivatePublished.condition, "Insufficient memory for Bluetooth event queues", sizeof(solarPrivatePublished.condition)); return;
  }
  if (xTaskCreatePinnedToCore(solarPrivateWorker, "SmartSolar30", 4608, nullptr, 1, &solarPrivateTask, 0) != pdPASS) {
    vQueueDelete(solarPrivateEvents); vQueueDelete(solarPrivateCommands);
    solarPrivateEvents = solarPrivateCommands = nullptr;
    solarPrivatePublished.error = -31; strlcpy(solarPrivatePublished.condition, "Insufficient memory for Bluetooth worker", sizeof(solarPrivatePublished.condition));
  }
}

static SolarPrivateCommand automaticSolarMode{}; // The single Bluetooth worker accepts one mode transaction at a time.
static void consumeAutomaticSolarMode(const SolarPrivateConfig &config,const SolarPrivateSnapshot &s,const ModularDeviceRecord *record) { // Called by the existing control loop under its state lock.
  if (!automaticSolarMode.mode) return; // No work on the normal polling path.
  const auto command=automaticSolarMode; // Retain the exact request that must be confirmed.
  const bool same=config.generation==command.generation && s.generation==command.generation && record && !strcmp(s.id,record->id) && !strcmp(config.id,record->id); // Discard a replaced charger or private session.
  const bool finished=s.completedSequence==command.sequence && s.sequence==command.sequence; // Never borrow readback from an unrelated command.
  if (same && !finished && static_cast<int32_t>(millis()-command.deadline)<50) return; // Yield to the next control cycle while the worker runs.
  automaticSolarMode={};solarAutomaticResultDue=true; // Reevaluate the current charge policy once after completion or timeout.
  if (!same || solarPrivateAcceptedSequence!=command.sequence) return; // A later accepted command or identity now owns the result.
  const bool enabled=command.mode==1; // Convert the requested device mode back to policy intent.
  const bool matched=finished && s.sent && s.readbackMatched && s.mode==command.mode && solarPrivateFresh(s); // Require the current, verified mode.
  String reason=finished?s.condition:"SmartSolar mode confirmation timed out"; // A timeout never counts as success.
  recordChargerCommand(*record,record->id,enabled,matched,reason); // Record once, after the worker responds.
  finishSolarAutomaticCommand(record->id,enabled,matched,reason); // Do not overwrite a superseding policy request.
} // No delays, transport calls or second worker.
static const ModularDeviceRecord *privateSolarTarget(const char *requested) { // Keep one authenticated client and address it by registered identity.
  const ModularDeviceRecord *first=nullptr; // No implicit charger exists on a blank installation.
  for (const auto &item:modularDevices) { // Preserve the existing registry order when no command owns the connection.
    if (!item.used || !item.enabled || item.family!=ModularDeviceFamily::VICTRON_SMARTSOLAR || item.transport!=ModularDeviceTransport::BLUETOOTH_LE) continue; // USB and removed devices have no Bluetooth worker.
    if (!item.address[0] || !item.pairingPin[0] || !item.serial[0]) continue; // Skip telemetry-only devices lacking a complete control identity.
    if (requested && *requested && !strcmp(item.id,requested)) return &item; // An explicit configured target wins.
    if (!first) first=&item; // Resolve replacement devices without requiring a command after reboot.
  } // A different credential set is never borrowed for a missing device.
  return first; // The worker still verifies the advertised address, serial and supported model.
} // End configured SmartSolar target resolution.
void serviceSmartSolar30Control() { // Caller owns the product state mutex; worker receives only fixed copies.
  if (!presetStorageReady && millis()-presetStorageReadMs>=5000) loadSmartSolarPresetRecord();
  SolarPrivateConfig next{};
  char requestedId[24]{};
  portENTER_CRITICAL(&solarPrivateMux); strlcpy(requestedId, solarPrivateRequestedId, sizeof(requestedId)); portEXIT_CRITICAL(&solarPrivateMux);
  const ModularDeviceRecord *record = privateSolarTarget(requestedId); // Follow the configured charger even after replacement.
  if (record) { // Copy all authenticated settings from this one registry owner.
    strlcpy(next.id, record->id, sizeof(next.id)); strlcpy(next.mac, record->address, sizeof(next.mac));
    strlcpy(next.pairingPin, record->pairingPin, sizeof(next.pairingPin)); strlcpy(next.serial, record->serial, sizeof(next.serial));
  }
  next.mayConnect = !jbdConnectionPending() && !bleScannerActive() && !renogyOpening(); // Allow normal reads while the PUH is connected.
  portENTER_CRITICAL(&solarPrivateMux);
  next.mayConnect = next.mayConnect && !strcasecmp(next.mac, solarPrivateObservedMac) && millis() - solarPrivateObservedMs < 30000;
  next.addressType = solarPrivateObservedType;
  next.generation = solarPrivateConfig.generation;
  if (strcmp(next.id, solarPrivateConfig.id) || strcmp(next.mac, solarPrivateConfig.mac) || strcmp(next.serial, solarPrivateConfig.serial) || strcmp(next.pairingPin, solarPrivateConfig.pairingPin)) ++next.generation;
  solarPrivateConfig = next;
  portEXIT_CRITICAL(&solarPrivateMux);
  const SolarPrivateSnapshot state = solarPrivateSnapshot();
  consumeAutomaticSolarMode(next,state,record); // Reuse the same worker snapshot before processing other equipment settings.
  if (record && state.connected && state.identity && state.heartbeatMs && millis() - state.heartbeatMs < 1000 &&
      state.generation == next.generation && !strcmp(state.id, record->id)) {
    ControllerState *controller = upsertController(record->id, ChargerKind::SMARTSOLAR30, record->name);
    if (controller) {
      if (record->serial[0]) strlcpy(controller->serial, record->serial, sizeof(controller->serial));
      applySolarPrivateTelemetry(*controller, state.telemetry, millis());
    }
    if (presetStorageReady) serviceSmartSolarPreset(state);
  }
}

void observeSmartSolar30Address(const char *address, uint8_t type) {
  portENTER_CRITICAL(&solarPrivateMux);
  if (!strcasecmp(address, solarPrivateConfig.mac)) {
    strlcpy(solarPrivateObservedMac, address, sizeof(solarPrivateObservedMac));
    solarPrivateObservedType = type; solarPrivateObservedMs = millis();
  }
  portEXIT_CRITICAL(&solarPrivateMux);
}

bool smartSolar30ControlConnecting() {
  const auto state = solarPrivateSnapshot();
  if (millis() - state.heartbeatMs >= 1000) return false;
  if (state.phase >= SOLAR_CONNECTING && state.phase <= SOLAR_IDENTITY) return true;
  if (state.phase != SOLAR_WAITING) return false;
  // Discovery must run until the configured charger has actually been seen.
  // Once its current address type is known, create the scan gap that lets the
  // waiting worker open the private control connection.
  portENTER_CRITICAL(&solarPrivateMux);
  const bool matchingAdvertisement = solarPrivateConfig.mac[0] &&
    !strcasecmp(solarPrivateConfig.mac, solarPrivateObservedMac) &&
    solarPrivateObservedMs && millis() - solarPrivateObservedMs < 30000;
  portEXIT_CRITICAL(&solarPrivateMux);
  // Passive telemetry must continue during backoff; yield only for a due retry.
  return matchingAdvertisement && !state.connected && solarPrivateRetryDue(millis(), state.retryAtMs);
}
bool smartSolar30ControlReady() {
  return smartSolarControlReadyFor("SmartSolar30");
}

static bool currentSolarSession(const char *id,const SolarPrivateSnapshot &state) { // Validate the same sample that supplies the measurement or reply.
  if (!id || !*id || strcmp(state.id,id) || !solarPrivateFresh(state)) return false; // Another charger's control session cannot supply this request.
  portENTER_CRITICAL(&solarPrivateMux); // Read the binding and version as a pair.
  const bool selected=state.generation==solarPrivateConfig.generation && !strcmp(id,solarPrivateConfig.id); // Reject data for a replaced device even if the visible ID is the same.
  portEXIT_CRITICAL(&solarPrivateMux); // Never hold the worker lock while decoding values.
  return selected; // Both the connection and its reading belong to the requested charger.
} // End session check.
bool smartSolarControlReadyFor(const char *id) { // Use the same identity rules for the availability indicator.
  return currentSolarSession(id,solarPrivateSnapshot()); // Read the published session once.
}
bool smartSolar30ChargingEnabled(bool &enabled) {
  return smartSolarChargingEnabledFor("SmartSolar30", enabled);
}
bool smartSolarChargingEnabledFor(const char *id, bool &enabled) { // Read only the requested charger.
  const auto state=solarPrivateSnapshot(); // Tie mode and identity to the same publication.
  if (!currentSolarSession(id,state)) return false; // Unknown is distinct from charging disabled.
  enabled=state.mode==1; return true; // The worker validated both supported modes.
} // End charging state.
static bool solarProfileValues(const char *id,const SolarPrivateSnapshot &s,float values[2],bool &userDefined) { // Reuse this snapshot when calculating the expected register value.
  if (!currentSolarSession(id,s)) return false; // No cross-device setpoints.
  const auto &t=s.telemetry; const auto now=millis(); // Compare both fields to the same clock.
  if (!t.absorptionSettingMs || !t.floatSettingMs || now-t.absorptionSettingMs>90000 || now-t.floatSettingMs>90000) return false; // Both setpoints must be current.
  values[0]=t.absorptionSettingV; values[1]=t.floatSettingV; // Keep native order for the two-field editor.
  userDefined=t.batteryTypeMs && now-t.batteryTypeMs<=90000 && t.batteryType==0xff; // Built-in profiles remain read-only.
  return isfinite(values[0]) && values[0]>0 && isfinite(values[1]) && values[1]>=0; // Retain the hardware validation.
} // End voltage pair.
bool readSmartSolarProfile(const char *id,float values[2],bool &userDefined) { // Dashboard readback.
  return solarProfileValues(id,solarPrivateSnapshot(),values,userDefined); // Match the current profile to its device.
} // End public reader.
bool smartSolarProfileRange(const char *id,uint16_t &minimumCv,uint16_t &maximumCv) { // Expose only the selected device's allowed range.
  const auto s=solarPrivateSnapshot(); // One published state per lookup.
  if (!currentSolarSession(id,s) || !solarPrivateRangeFresh(s.telemetry,millis())) return false; // Never reuse a previous charger range.
  minimumCv=s.telemetry.minimumSettingCv; maximumCv=s.telemetry.maximumSettingCv; // Preserve native centivolts.
  return true; // Both bounds passed the existing freshness check.
} // End range reading.
bool startSmartSolarProfileWrite(const char *id,uint8_t field,uint16_t cv,uint32_t &sequence) { // Bind the write to the profile actually read.
  const auto before=solarPrivateSnapshot(); // Consume a single generation for compare and write.
  float values[2]; bool editable=false; // Require live user-defined settings.
  if (field>1 || !solarPrivateCommands || before.pending || !solarProfileValues(id,before,values,editable) || !editable) return false; // Reject stale, busy or read-only profiles.
  SolarPrivateCommand cmd{before.generation,++solarPrivateRequestSequence,millis()+2500,0}; // The worker also checks generation before transmission.
  cmd.settingReg=field?0xedf6:0xedf7; cmd.settingCv=cv; cmd.expectedCv=lroundf(values[field]*100); // Preserve the on-device comparison.
  if (xQueueSend(solarPrivateCommands,&cmd,0)!=pdTRUE) return false; // Keep the control loop nonblocking.
  sequence=cmd.sequence; return true; // This confirms queue acceptance only.
} // End requested profile change.
int smartSolarProfileWriteResult(const char *id,uint32_t sequence) { // Match the verified write to its current session.
  const auto s=solarPrivateSnapshot(); // Check device and result together.
  if (!sequence || !currentSolarSession(id,s)) return -1; // A reconnected or replaced charger cannot confirm another's work.
  if (s.verifiedProfileSequence==sequence) return 1; // Require the independent register readback.
  return s.completedSequence==sequence ? -1 : 0; // Preserve pending versus rejected.
}
bool setSmartSolar30ChargeEnabledBle(bool enabled, String &readback) {
  return setSmartSolarChargeEnabledBleFor("SmartSolar30", enabled, readback);
}
static bool submitSmartSolarMode(const char *id,bool enabled,String &readback,SolarPrivateCommand &command) { // Share identity, preset, freshness and queue checks with the direct control.
  if (enabled && smartSolarPresetPending(id)) { readback="Charging is on hold while the charge profile is checked."; return false; } // Keep preset writes isolated from charge starts.
  const ModularDeviceRecord *record = findModularDevice(id); // Match the configured Bluetooth instance.
  if (!record || !record->enabled || record->family != ModularDeviceFamily::VICTRON_SMARTSOLAR || record->transport != ModularDeviceTransport::BLUETOOTH_LE || !record->pairingPin[0] || !record->serial[0]) { readback = "Configured SmartSolar Bluetooth identity, pairing PIN, and controller serial are required"; return false; } // Request a private session before any write.
  const auto before=solarPrivateSnapshot(); // Resolve device identity, generation and mode once per request.
  if (!currentSolarSession(id,before)) { // Ask the worker for this charger without sending commands to its previous peer.
    portENTER_CRITICAL(&solarPrivateMux); strlcpy(solarPrivateRequestedId, id, sizeof(solarPrivateRequestedId)); portEXIT_CRITICAL(&solarPrivateMux); // Leave the command unconfirmed until connected.
    readback = "Authenticated SmartSolar session is connecting; command was not sent"; return false; // End connection handling.
  } // No queue means no accepted transaction.
  if (!solarPrivateCommands) { readback = "SmartSolar Bluetooth command worker is unavailable"; return false; } // Capture one generation for the whole operation.

  if (!before.pending && before.mode == (enabled ? 1 : 4)) { // Avoid sending a duplicate mode write.
    readback = enabled ? "Charging already enabled; fresh device readback matches" : "Charging already disabled; fresh device readback matches"; // Report the confirmed device state.
    return true; // An empty command means the request already matches.
  } // A mode change still requires a worker transaction.
  command=SolarPrivateCommand{before.generation,++solarPrivateRequestSequence,millis()+SOLAR_COMMAND_TIMEOUT_MS,static_cast<uint8_t>(enabled?1:4)}; // Keep the existing worker deadline.
  if (before.pending || xQueueSend(solarPrivateCommands,&command,0)!=pdTRUE) { readback="SmartSolar control is busy"; return false; } // Never block waiting for queue capacity.
  solarPrivateAcceptedSequence=command.sequence; // Only a queued request can later own a result.
  return true; // The caller chooses how to collect the matching worker result.
} // No transport waiting in this shared path.
static SolarCommandDispatch queueAutomaticSmartSolar(const ModularDeviceRecord &record,bool enabled,String &readback,bool &confirmed) { // Automatic Bluetooth transactions must not stall the transfer monitor.
  if (record.family!=ModularDeviceFamily::VICTRON_SMARTSOLAR || record.transport!=ModularDeviceTransport::BLUETOOTH_LE) return SolarCommandDispatch::Direct; // Leave other transports on their existing paths.
  if (automaticSolarMode.mode) return SolarCommandDispatch::Busy; // Only the outstanding worker result may release this slot.
  const auto *controller=findController(record.id); // Read the current registered device before submitting.
  SolarPrivateCommand cmd{};confirmed=false; // A queued mode command is not an acknowledgement.
  if (!record.enabled || !controller) readback="Charger is not configured"; // No operation on a removed instance.
  else if (enabled && (record.controlMode<0 || controller->safetyInhibited || batteryChargeProtectionLatched() || batteryChargeVoltageBlocked())) readback="Charging held off"; // Preserve every automatic start restriction.
  else if (submitSmartSolarMode(record.id,enabled,readback,cmd)) { // Reuse the direct mode decision without its wait loop.
    if (cmd.mode) { automaticSolarMode=cmd;return SolarCommandDispatch::Pending; } // Let the next control passes consume the reply.
    confirmed=true; // An already matching fresh mode is an immediate confirmation.
  } // Immediate rejection and immediate confirmation both need a result.
  recordChargerCommand(record,record.id,enabled,confirmed,readback); // Do not publish pending transactions as completed.
  return SolarCommandDispatch::Complete; // Caller updates the matching policy slot.
} // Automatic mode control ends here.
bool setSmartSolarChargeEnabledBleFor(const char *id, bool enabled, String &readback) { // Keep explicit manual transactions synchronous for their existing callers.
  SolarPrivateCommand command{}; // A zero mode identifies a matching device readback.
  if (!submitSmartSolarMode(id,enabled,readback,command)) return false; // No write was accepted.
  if (!command.mode) return true; // The device already reports the requested mode.
  while (static_cast<int32_t>(millis() - command.deadline) < 50) { // Wait only in the existing direct command path.
    const auto current = solarPrivateSnapshot(); // Inspect the current private session.
    if (current.completedSequence == command.sequence) { // Match the submitted instance of this request.
      readback = current.condition; // Report the worker result.
      return current.generation==command.generation && current.sequence==command.sequence && current.sent && current.readbackMatched && // Require this command's completed reply.
             current.mode==command.mode && currentSolarSession(id,current); // A late reply for another device cannot confirm this switch.
    } // End matching response.
    vTaskDelay(pdMS_TO_TICKS(5)); // Yield while awaiting a direct reply.
  } // The existing bounded deadline has elapsed.
  readback = "SmartSolar charge change is unconfirmed"; return false; // An unconfirmed command is not a success.
}
String smartSolar30ControlDiagnosticsJson() {
  const auto s = solarPrivateSnapshot(); String json; json.reserve(2400);
  auto quoted = [](const char *text) { String out = "\""; for (; *text; ++text) { const uint8_t c = *text; if (c == '"' || c == '\\') out += '\\'; if (c >= 32 && c < 127) out += static_cast<char>(c); } out += '"'; return out; };
  json = "{\"worker\":"; json += solarPrivateTask ? "true" : "false";
  json += ",\"device_id\":" + quoted(s.id) + ",\"phase\":"; json += s.phase; json += ",\"ready\":"; json += smartSolarControlReadyFor(s.id) ? "true" : "false";
  json += ",\"connected\":"; json += s.connected ? "true" : "false";
  json += ",\"generation\":"; json += s.generation; json += ",\"core\":"; json += s.core;
  json += ",\"heartbeat_age_ms\":"; json += millis() - s.heartbeatMs; json += ",\"stack_bytes\":"; json += s.stackBytes;
  json += ",\"attempts\":"; json += s.attempts; json += ",\"error\":"; json += s.error;
  json += ",\"mode_readback_stale\":"; json += s.modeReadbackStale ? "true" : "false";
  json += ",\"peer_address_type\":"; json += s.peerAddressType;
  json += ",\"authentication_required\":"; json += s.authenticationRequired ? "true" : "false";
  json += ",\"condition\":" + quoted(s.condition) + ",\"serial\":" + quoted(s.serial);
  json += ",\"product\":"; json += s.product; json += ",\"mode\":"; json += s.modeMs ? String(s.mode) : "null";
  json += ",\"mode_age_ms\":"; json += s.modeMs ? String(millis() - s.modeMs) : "null";
  json += ",\"identity_verified\":"; json += s.identity ? "true" : "false";
  json += ",\"private_channel_discovery_mask\":"; json += s.channelDiscoveryMask;
  json += ",\"phase_deadline_ms\":"; json += s.phaseDeadlineMs ? String(s.phaseDeadlineMs) : "null";
  json += ",\"bootstrap_index\":"; json += s.bootstrapIndex; json += ",\"identity_query_index\":"; json += s.queryIndex;
  json += ",\"refresh_index\":"; json += s.refreshIndex;
  json += ",\"failed_phase\":"; json += s.failedPhase;
  json += ",\"failure_age_ms\":"; json += s.failureMs ? String(millis() - s.failureMs) : "null";
  json += ",\"failed_bootstrap_index\":"; json += s.failedBootstrapIndex;
  json += ",\"failed_identity_query_index\":"; json += s.failedQueryIndex;
  json += ",\"failed_refresh_index\":"; json += s.failedRefreshIndex;
  json += ",\"last_private_register\":"; json += s.lastPrivateNotificationMs ? String(s.lastPrivateRegister) : "null";
  json += ",\"last_private_notification_age_ms\":"; json += s.lastPrivateNotificationMs ? String(millis() - s.lastPrivateNotificationMs) : "null";
  json += ",\"identity_product_responses\":"; json += s.productResponseCount;
  json += ",\"identity_serial_responses\":"; json += s.serialResponseCount;
  json += ",\"mode_responses\":"; json += s.modeResponseCount;
  json += ",\"last_private_record_completion_channel\":"; json += s.lastPrivateRecordCompletionChannel ? String(s.lastPrivateRecordCompletionChannel) : "null";
  json += ",\"channel_0002_notifications\":"; json += s.channelTwoNotificationCount;
  json += ",\"channel_0002_refresh_acknowledgements\":"; json += s.channelTwoRefreshAckCount;
  json += ",\"channel_0003_notifications\":"; json += s.channelThreeNotificationCount;
  json += ",\"channel_0003_age_ms\":"; json += s.lastChannelThreeMs ? String(millis() - s.lastChannelThreeMs) : "null";
  json += ",\"channel_0004_notifications\":"; json += s.channelFourNotificationCount;
  json += ",\"channel_0004_age_ms\":"; json += s.lastChannelFourMs ? String(millis() - s.lastChannelFourMs) : "null";
  json += ",\"private_parser_errors\":"; json += s.parserErrorCount;
  json += ",\"private_parser_buffered_bytes\":"; json += s.parserBufferedBytes;
  json += ",\"private_parser_expected_bytes\":"; json += s.parserExpectedBytes;
  json += ",\"private_parser_candidate_register\":"; json += s.parserCandidateRegister ? String(s.parserCandidateRegister) : "null";
  json += ",\"private_parser_incomplete_age_ms\":"; json += s.parserIncompleteAgeMs ? String(s.parserIncompleteAgeMs) : "null";
  json += ",\"mode_requests\":"; json += s.modeRequestCount;
  json += ",\"last_mode_request_age_ms\":"; json += s.lastModeRequestMs ? String(millis() - s.lastModeRequestMs) : "null";
  json += ",\"identity_get_failures\":"; json += s.identityGetFailureCount;
  json += ",\"telemetry_get_failures\":"; json += s.telemetryGetFailureCount;
  json += ",\"private_telemetry_records\":"; json += s.telemetry.recordCount;
  json += ",\"private_telemetry_age_ms\":"; json += s.telemetry.lastRecordMs ? String(millis() - s.telemetry.lastRecordMs) : "null";
  json += ",\"private_pv_voltage_age_ms\":"; json += s.telemetry.pvVoltageMs ? String(millis() - s.telemetry.pvVoltageMs) : "null";
  json += ",\"private_pv_current_age_ms\":"; json += s.telemetry.pvCurrentMs ? String(millis() - s.telemetry.pvCurrentMs) : "null";
  json += ",\"private_pv_power_age_ms\":"; json += s.telemetry.pvPowerMs ? String(millis() - s.telemetry.pvPowerMs) : "null";
  json += ",\"private_battery_voltage_age_ms\":"; json += s.telemetry.batteryVoltageMs ? String(millis() - s.telemetry.batteryVoltageMs) : "null";
  json += ",\"private_charge_current_age_ms\":"; json += s.telemetry.chargeCurrentMs ? String(millis() - s.telemetry.chargeCurrentMs) : "null";
  json += ",\"private_temperature_age_ms\":"; json += s.telemetry.controllerTemperatureMs ? String(millis() - s.telemetry.controllerTemperatureMs) : "null";
  json += ",\"private_daily_yield_age_ms\":"; json += s.telemetry.dailyYieldMs ? String(millis() - s.telemetry.dailyYieldMs) : "null";
  json += ",\"private_daily_yield_reply_bytes\":"; json += s.telemetry.dailyYieldReplyBytes; // Expose the received yield representation.
  json += ",\"private_maximum_power_reply_bytes\":"; json += s.telemetry.maximumPowerReplyBytes; // Expose the received peak representation.
  json += ",\"private_maximum_power_today_age_ms\":"; json += s.telemetry.maximumPowerTodayMs ? String(millis() - s.telemetry.maximumPowerTodayMs) : "null";
  json += ",\"private_charger_state_age_ms\":"; json += s.telemetry.chargerStateMs ? String(millis() - s.telemetry.chargerStateMs) : "null";
  json += ",\"private_charger_error_age_ms\":"; json += s.telemetry.chargerErrorMs ? String(millis() - s.telemetry.chargerErrorMs) : "null";
  json += ",\"mode_get_failures\":"; json += s.modeGetFailureCount;
  json += ",\"bootstrap_write_failures\":"; json += s.bootstrapWriteFailureCount;
  json += ",\"refresh_write_failures\":"; json += s.refreshWriteFailureCount;
  json += ",\"last_disconnect_status\":"; json += s.lastDisconnectStatus;
  json += ",\"last_disconnect_age_ms\":"; json += s.lastDisconnectMs ? String(millis() - s.lastDisconnectMs) : "null";
  json += ",\"pending\":"; json += s.pending ? "true" : "false";
  json += ",\"queue_accepted_sequence\":"; json += solarPrivateAcceptedSequence;
  json += ",\"command_sequence\":"; json += s.sequence; json += ",\"completed_sequence\":"; json += s.completedSequence;
  json += ",\"command_set_submitted_ms\":"; json += s.commandSetSubmittedMs ? String(s.commandSetSubmittedMs) : "null";
  json += ",\"command_get_submitted_ms\":"; json += s.commandGetSubmittedMs ? String(s.commandGetSubmittedMs) : "null";
  json += ",\"command_mode_notification_ms\":"; json += s.commandModeNotificationMs ? String(s.commandModeNotificationMs) : "null";
  json += ",\"command_set_to_get_ms\":"; json += s.commandSetSubmittedMs && s.commandGetSubmittedMs ? String(s.commandGetSubmittedMs - s.commandSetSubmittedMs) : "null";
  json += ",\"command_get_to_mode_notification_ms\":"; json += s.commandModeNotificationMs && s.commandGetSubmittedMs ? String(static_cast<int32_t>(s.commandModeNotificationMs - s.commandGetSubmittedMs)) : "null";
  json += ",\"command_mode_notification_sequence\":"; json += s.commandModeNotificationMs ? String(s.commandModeNotificationSequence) : "null";
  json += ",\"command_mode_notification_value\":"; json += s.commandModeNotificationMs ? String(s.commandModeNotificationValue) : "null";
  json += ",\"command_deadline_ms\":"; json += s.commandDeadlineMs ? String(s.commandDeadlineMs) : "null";
  json += ",\"command_timed_out_ms\":"; json += s.commandTimedOutMs ? String(s.commandTimedOutMs) : "null";
  json += ",\"connection_interval_1_25ms\":"; json += s.connectionIntervalUnits ? String(s.connectionIntervalUnits) : "null";
  json += ",\"connection_latency_events\":"; json += s.connectionIntervalUnits ? String(s.connectionLatency) : "null";
  json += ",\"supervision_timeout_10ms\":"; json += s.supervisionTimeoutUnits ? String(s.supervisionTimeoutUnits) : "null";
  json += ",\"write_submitted\":"; json += s.sent ? "true" : "false";
  json += ",\"gatt_peer_acknowledged\":false,\"readback_matched\":"; json += s.readbackMatched ? "true" : "false";
  json += ",\"last_mode_write\":" + quoted(s.lastWrite) + ",\"last_mode_readback\":" + quoted(s.lastReadback);
  json += ",\"mode_read_request\":\"050381190200\"";
  json += ",\"session_refresh_count\":"; json += s.refreshCount;
  json += ",\"session_refreshing\":"; json += s.refreshing ? "true" : "false";
  json += ",\"session_refresh_age_ms\":"; json += s.refreshedMs ? String(millis() - s.refreshedMs) : "null";
  json += ",\"event_overflows\":"; json += s.overflows;
  json += ",\"event_queue_drops\":"; json += s.receive.queueDrops;
  json += ",\"empty_notifications_ignored\":"; json += s.receive.emptyNotifications;
  json += ",\"headerless_notifications\":"; json += s.receive.headerlessNotifications;
  json += ",\"notification_header_length_mismatches\":"; json += s.receive.headerLengthMismatches;
  json += ",\"negotiated_att_mtu\":"; json += s.negotiatedMtu;
  json += ",\"stream_start_reads\":"; json += s.streamStartIndex;
  json += ",\"notification_oversized_drops\":"; json += s.receive.oversizedDrops;
  json += ",\"notification_copy_failures\":"; json += s.receive.copyFailures;
  json += ",\"maximum_notification_bytes\":"; json += s.receive.maximumNotificationBytes;
  json += ",\"notification_capacity_bytes\":"; json += VICTRON_BLE_ATT_MTU - 3;
  json += ",\"event_queue_high_water\":"; json += s.receive.queueHighWater;
  json += ",\"receive_failure_kind\":"; json += s.receive.lastFailureKind;
  json += ",\"receive_failure_bytes\":"; json += s.receive.lastFailureBytes;
  json += ",\"receive_failure_age_ms\":"; json += s.receive.lastFailureMs ? String(millis() - s.receive.lastFailureMs) : "null";
  const uint32_t retryNow = millis();
  json += ",\"retry_wait_ms\":"; json += s.phase == SOLAR_WAITING && !solarPrivateRetryDue(retryNow, s.retryAtMs) ? String(s.retryAtMs - retryNow) : "0";
  json += ",\"received_bytes\":"; json += s.receivedBytes;
  json += ",\"sent_bytes\":"; json += s.sentBytes; json += '}'; return json;
}


#include "Victron_USB.h" // Use the Victron protocol boundary without owning generic USB transport.

/* The owner enabled USB host mode on 2026-09-23 after OTA and Wi-Fi diagnostics
 * were commissioned. Native USB serial is released before the shared PHY is
 * handed to the host. A delayed start and interrupted-start guard keep the
 * wireless recovery window available without requiring the development cable. */

/*
 * SmartSolar30 VE.Direct and Morningstar UMC-1 protocol consumers for the shared FTDI USB host.
 *
 * USB.ino owns descriptors, endpoints, line configuration, and hot-plug
 * lifetime. This module owns VE.Direct text/HEX framing and SmartSolar30
 * state mapping. Configured serials pin physical roles; USB enumeration order
 * never assigns a charger identity.
 *
 * The sole write path is direct start/stop with checksum and readback checks.
 * No charge profile, voltage, current, or equalization setpoint is written.
 */

static std::array<VeDirectPort, USB_HOST_SLOT_COUNT> veDirectPorts; // Keep protocol records bounded to the neutral host capacity.
static uint32_t veDirectAdvertisementCount = 0; // Keep transport activity visible to diagnostics.
static int8_t mk3UsbSlot = -1; // Keep the read-only MK3 cable pinned to its enumerated host slot.
static const ModularDeviceRecord *uniqueConfiguredSmartSolarUsbRecord(const String &serial, bool &ambiguous); // Resolve configured USB ownership before dereferencing retained port state.
static VeDirectPort *vePort(uint8_t slot) { return slot < veDirectPorts.size() ? &veDirectPorts[slot] : nullptr; } // Select one Victron protocol record without exposing the host table.
static ChargeStage veDirectStage(int value) { // Decode the commissioned VE.Direct CS value.
  switch (value) { case 0: return ChargeStage::OFF; case 2: return ChargeStage::FAULT; case 3: return ChargeStage::BULK; case 4: return ChargeStage::ABSORPTION; case 5: return ChargeStage::FLOAT; case 6: return ChargeStage::STORAGE; case 7: case 247: return ChargeStage::EQUALIZE; default: return ChargeStage::UNKNOWN; } // Keep unknown wire values explicit.
}

static bool smartSolarPortIsCurrent(const VeDirectPort *port) {
  if (!port || !port->attached || port->isMk3 || !port->state ||
      !(port->product.equalsIgnoreCase("VE Direct cable") || port->product.equalsIgnoreCase("VE_Direct_cable"))) return false;
  bool ambiguous = false;
  const ModularDeviceRecord *matchedRecord = uniqueConfiguredSmartSolarUsbRecord(port->serial, ambiguous);
  if (ambiguous) return false;
  const ModularDeviceRecord *record = findModularDevice(port->state->id);
  if (record) return matchedRecord == record && record->used && record->enabled &&
      record->family == ModularDeviceFamily::VICTRON_SMARTSOLAR &&
      record->transport == ModularDeviceTransport::USB && record->serial[0] &&
      port->serial.equalsIgnoreCase(record->serial);
  return false;
}

static bool smartSolarPortAlreadyAssigned(const char *controllerId, uint8_t attachingSlot) {
  if (!controllerId || !controllerId[0]) return false;
  for (size_t index = 0; index < veDirectPorts.size(); ++index) {
    if (index == attachingSlot) continue;
    const VeDirectPort &existing = veDirectPorts[index];
    if (existing.state && !strcmp(existing.state->id, controllerId) && smartSolarPortIsCurrent(&existing)) return true;
  }
  return false;
}

static void resetFrame(VeDirectPort *port) { // Clear pending fields after a complete or invalid text frame.
  if (!port) return; // Ignore a missing protocol record.
  port->line = ""; // Discard the current line buffer.
  port->frameSum = 0; // Restart checksum accumulation at the next frame.
  port->frameVoltage = NAN; // Clear pending battery voltage.
  port->frameCurrent = NAN; // Clear pending charge current.
  port->framePanelVoltage = NAN; // Clear pending PV voltage.
  port->framePower = NAN; // Clear pending measured PV power.
  port->frameYieldWh = NAN; // Clear pending daily yield.
  port->frameState = -1; // Clear pending charge stage.
  port->frameError = 0; // Clear pending error code.
}

void rebindVictronUsbControllerStates() { // Reconnect USB port pointers after a guarded controller-inventory exchange.
  for (size_t index = 0; index < veDirectPorts.size(); ++index) { // Revisit each existing USB protocol slot under the shared state boundary.
    VeDirectPort &port = veDirectPorts[index]; // Keep the host slot and its physical descriptor unchanged.
    if (!port.attached || port.isMk3) continue; // MK3 and detached ports do not own a charger-state pointer.
    bool ambiguous = false; const ModularDeviceRecord *record = uniqueConfiguredSmartSolarUsbRecord(port.serial, ambiguous); // Resolve the currently configured charger by its actual cable serial.
    ControllerState *replacement = !ambiguous && record && record->enabled && record->family == ModularDeviceFamily::VICTRON_SMARTSOLAR && record->transport == ModularDeviceTransport::USB ? findController(record->id) : nullptr; // Bind only an enabled unique USB charger with an allocated state.
    for (size_t previous = 0; replacement && previous < index; ++previous) if (veDirectPorts[previous].attached && veDirectPorts[previous].state == replacement) replacement = nullptr; // Never assign two ports to one controller state.
    port.state = replacement; resetFrame(&port); port.lastHexResponse = ""; // Retire old pointers and partial responses before any later USB callback.
  }
}

static void commitTextFrame(VeDirectPort *port) { // Publish one checksum-valid engineering frame.
  if (!smartSolarPortIsCurrent(port)) return; // Discard frames from a removed, disabled, or reconfigured USB identity.
  ControllerState &state = *port->state; // Keep a short reference to the pinned role.
  if (isfinite(port->frameVoltage)) state.batteryVoltageV.set(port->frameVoltage); // Store direct VE.Direct V telemetry.
  if (isfinite(port->frameCurrent)) state.chargeCurrentA.set(port->frameCurrent); // Store direct VE.Direct I telemetry.
  if (isfinite(port->framePanelVoltage)) state.pvVoltageV.set(port->framePanelVoltage); // Store direct VE.Direct VPV telemetry.
  if (isfinite(port->framePower)) state.pvPowerW.set(port->framePower); // Prefer direct PPV over any derived value.
  if (isfinite(port->frameVoltage) && isfinite(port->frameCurrent)) state.chargePowerW.set(max(0.0f, port->frameVoltage * port->frameCurrent)); // Derive charge watts only from same-frame measured V and I.
  if (isfinite(port->frameYieldWh)) state.dailyYieldKwh.set(port->frameYieldWh / 1000.0f); // Store the direct yield counter.
  if (port->frameState >= 0) state.stage = veDirectStage(port->frameState); // Store the direct charge stage.
  state.faultBits = port->frameError; // Preserve the direct controller error code.
  state.noteValidResponse(); // Record the checksum-valid frame and recovery after a telemetry gap.
  state.controlOnline = true; // A valid frame proves the read transport is online.
  state.health = state.faultBits ? DeviceHealth::FAULTED : DeviceHealth::ONLINE; // Surface direct faults distinctly.
  port->lastDataMs = millis(); // Keep the protocol freshness boundary.
}

static void parseTextLine(VeDirectPort *port, String line) { // Decode one VE.Direct key/value line.
  if (!smartSolarPortIsCurrent(port)) return; // Discard responses from a removed, disabled, or reconfigured cable role.
  line.trim(); // Remove framing CR/LF characters while retaining value text.
  if (!line.length()) return; // Ignore blank lines.
  if (line[0] == ':') { port->lastHexResponse = line; return; } // Preserve HEX replies for direct command readback.
  const int separator = line.indexOf('\t'); // VE.Direct text fields use a tab separator.
  if (separator < 1) return; // Ignore malformed diagnostic lines.
  const String key = line.substring(0, separator); // Keep the stable field identifier.
  const String value = line.substring(separator + 1); // Keep the field's ASCII value.
  if (key == "V") port->frameVoltage = value.toFloat() / 1000.0f; // Decode millivolts into volts.
  else if (key == "I") port->frameCurrent = value.toFloat() / 1000.0f; // Decode milliamps into amps.
  else if (key == "VPV") port->framePanelVoltage = value.toFloat() / 1000.0f; // Decode PV millivolts into volts.
  else if (key == "PPV") port->framePower = value.toFloat(); // Decode direct PV watts.
  else if (key == "H20") port->frameYieldWh = value.toFloat() * 10.0f; // Decode the VE.Direct daily-yield unit.
  else if (key == "CS") port->frameState = value.toInt(); // Preserve the direct charger stage.
  else if (key == "ERR") port->frameError = value.toInt(); // Preserve the direct error code.
  else if (key == "SER#") { if (smartSolarPortIsCurrent(port)) strlcpy(port->state->serial, value.c_str(), sizeof(port->state->serial)); } // Keep cable identity separate from the controller serial and discard retired roles.
  // The byte after Checksum and its tab is binary. It is consumed before line parsing.
}

static void feedVeDirectBytes(VeDirectPort *port, const uint8_t *data, size_t length) { // Feed raw FTDI payload into the bounded text parser.
  if (!port || !data) return; // Ignore malformed receive callbacks.
  for (size_t index = 0; index < length; ++index) { // Consume each byte in order.
    const uint8_t value = data[index]; // Preserve the raw byte for checksum and text parsing.
    port->frameSum = static_cast<uint8_t>(port->frameSum + value); // Include every wire byte in the frame sum.
    if (port->line == "Checksum\t") { // Include the binary checksum even when it equals CR, LF or zero.
      if (!port->frameSum && (isfinite(port->frameVoltage) || isfinite(port->framePower))) commitTextFrame(port); // Publish a coherent block for this adapter.
      resetFrame(port); continue; // The next frame starts with its own CR and LF.
    } // Only textual fields use line delimiters.
    if (value == '\n') { parseTextLine(port, port->line); port->line = ""; } // Drain the parsed line so the next field cannot inherit it.
    else if (value != '\r' && port->line.length() < 180) port->line += static_cast<char>(value); // Keep the line bounded and ASCII-compatible.
    else if (port->line.length() >= 180) resetFrame(port); // Drop an overlong frame rather than retaining partial state.
  }
}

static bool isMk3Product(const String &product) { return product.equalsIgnoreCase("MK3-USB Interface") || product.equalsIgnoreCase("MK3-USB_Interface"); } // Match only the commissioned MK3 product identities.
static bool isVeDirectProduct(const String &product) { return product.equalsIgnoreCase("VE Direct cable") || product.equalsIgnoreCase("VE_Direct_cable"); } // Match only the commissioned VE.Direct product identities.
static size_t configuredSmartSolarUsbCount() {
  size_t count = 0;
  for (const auto &record : modularDevices)
    if (record.used && record.enabled && record.family == ModularDeviceFamily::VICTRON_SMARTSOLAR && !strcmp(record.type, "SmartSolar30") &&
        record.transport == ModularDeviceTransport::USB && record.serial[0]) ++count;
  return count;
}

static const ModularDeviceRecord *uniqueConfiguredSmartSolarUsbRecord(const String &serial, bool &ambiguous) {
  const ModularDeviceRecord *matched = nullptr;
  size_t matchCount = 0;
  ambiguous = false;
  if (!serial.length()) return nullptr;
  for (const auto &record : modularDevices) {
    if (!record.used || !record.enabled || record.family != ModularDeviceFamily::VICTRON_SMARTSOLAR || strcmp(record.type, "SmartSolar30") ||
        record.transport != ModularDeviceTransport::USB || !record.serial[0] || !serial.equalsIgnoreCase(record.serial)) continue;
    matched = &record;
    if (++matchCount > 1) { ambiguous = true; return nullptr; }
  }
  return matchCount == 1 ? matched : nullptr;
}

uint32_t victronUsbAttached(uint8_t slot, const char *productText, const char *serialText) { // Classify only Victron descriptors and select their line baud.
  VeDirectPort *port = vePort(slot); // Select the protocol record for the shared host slot.
  if (!port || !productText) return 0; // Reject a malformed descriptor.
  *port = VeDirectPort{}; // Clear stale protocol data on hot-plug reuse.
  port->slot = slot; // Preserve the shared host slot.
  port->product = productText; // Preserve the product descriptor for evidence.
  port->serial = serialText ? serialText : ""; // Preserve the cable serial descriptor.
  if (isMk3Product(port->product)) {
    port->attached = true; // Claim only the read-only Victron MK3 protocol.
    port->isMk3 = true; // Route binary payloads to the MK3 consumer.
    mk3UsbSlot = static_cast<int8_t>(slot); // Pin the read-only MK3 cable to this host slot.
    mk3UsbTransportAttached(port->product.c_str(), port->serial.c_str()); // Notify the protocol consumer after classification.
    logEvent("info", "MK3", "MK3 USB descriptor accepted; read-only protocol pending"); // Record source-side acceptance without claiming a hardware response.
    return 2400; // Select the evidence-backed MK3 line rate.
  }
  if (!isVeDirectProduct(port->product)) return 0; // Leave Morningstar and unknown descriptors to their protocol owners.
  port->attached = true; // Claim only a VE.Direct descriptor.
  bool ambiguous = false;
  const ModularDeviceRecord *record = uniqueConfiguredSmartSolarUsbRecord(port->serial, ambiguous);
  if (ambiguous || !record) {
    port->attached = false;
    logEvent("warning", "devices", ambiguous ? "VE.Direct cable serial matches multiple configured SmartSolar30 records" : "VE.Direct cable has no unique enabled configured serial");
    return 0;
  }
  const char *controllerId = record->id;
  if (smartSolarPortAlreadyAssigned(controllerId, slot)) {
    port->attached = false;
    logEvent("warning", "devices", String("VE.Direct serial is already assigned to ") + controllerId);
    return 0;
  }
  ControllerState *state = upsertController(controllerId, ChargerKind::SMARTSOLAR30, record->name);
  port->state = state; // Associate incoming frames with the canonical state.
  if (state) {
    state->health = DeviceHealth::CONNECTING;
    state->controlOnline = false;
    if (port->serial.length()) strlcpy(state->serial, port->serial.c_str(), sizeof(state->serial));
  } // Preserve descriptor identity before VE.Direct SER# arrives.
  logEvent("info", "SmartSolar30", "VE.Direct USB descriptor accepted; checksum-valid frame pending"); // Record source-side acceptance without claiming hardware response.
  return 19200; // Select the evidence-backed VE.Direct line rate.
}

void victronUsbData(uint8_t slot, const uint8_t *data, size_t length) { // Route only classified Victron payloads.
  VeDirectPort *port = vePort(slot); // Select the protocol record for this host slot.
  if (!port || !port->attached || !data || !length) return; // Ignore unclassified or empty payloads.
  ++veDirectAdvertisementCount; // Count payload activity for diagnostics.
  if (port->isMk3) { mk3UsbReceiveBytes(data, length); return; } // Keep MK3 binary parsing read-only and separate.
  feedVeDirectBytes(port, data, length); // Feed VE.Direct text/HEX bytes to its consumer.
}

void victronUsbDetached(uint8_t slot, const char *, const char *) { // Invalidate only the classified Victron protocol state.
  VeDirectPort *port = vePort(slot); // Select the protocol record for this host slot.
  if (!port) return; // Ignore an invalid slot.
  if (port->isMk3) { mk3UsbSlot = -1; mk3UsbTransportDetached(); } // Invalidate read-only MK3 telemetry before releasing its slot.
  if (smartSolarPortIsCurrent(port)) { port->state->controlOnline = false; port->state->health = DeviceHealth::STALE; } // Invalidate only the still-registered SmartSolar30 role.
  *port = VeDirectPort{}; // Release the protocol record for the next Victron descriptor.
}

bool mk3UsbTransmitBytes(const uint8_t *data, size_t length) { // Keep MK3 writes read-only by allowing inquiry frames only through the generic host boundary.
  if (mk3UsbSlot < 0) return false; // Refuse a request when no identified MK3 cable is attached.
  return usbPortSend(static_cast<uint8_t>(mk3UsbSlot), data, length); // Submit the bounded inquiry frame without exposing the driver to this module.
}

void serviceVictronUsbProtocol() { // Maintain only Victron protocol freshness; generic host lifecycle belongs to USB.ino.
  for (VeDirectPort &port : veDirectPorts)
    if (smartSolarPortIsCurrent(&port) && millis() - port.lastDataMs > CONTROLLER_STALE_MS)
      port.state->health = DeviceHealth::STALE;
}
static String hexByte(uint8_t value) { // Format one byte for a VE.Direct HEX request.
  const char digits[] = "0123456789ABCDEF"; // Keep HEX output stable and ASCII-only.
  String output; output += digits[value >> 4]; output += digits[value & 15]; return output; // Return the two-character byte.
}

static String buildHexCommand(uint8_t command, uint16_t id, const uint8_t *payload, size_t length) { // Build one checksum-bearing VE.Direct HEX frame.
  uint8_t checksum = 0x55 - command - static_cast<uint8_t>(id) - static_cast<uint8_t>(id >> 8); // Start at the protocol checksum seed.
  String frame = ":" + String(command, HEX); frame.toUpperCase(); // Start the ASCII HEX envelope.
  frame += hexByte(id & 0xFF); frame += hexByte(id >> 8); frame += "00"; // Add little-endian register and flags fields.
  for (size_t index = 0; index < length; ++index) { frame += hexByte(payload[index]); checksum -= payload[index]; } // Append payload and fold it into the checksum.
  frame += hexByte(checksum); frame += '\n';
  return frame; // Return the immutable request text.
}

static VeDirectPort *smartSolarPort(const char *id) { // Select the VE.Direct port pinned to SmartSolar30.
  if (!id) return nullptr; // Route only a configured live port with the exact stable identity.
  for (VeDirectPort &port : veDirectPorts) if (port.attached && !port.isMk3 && port.state && !strcmp(port.state->id, id) && smartSolarPortIsCurrent(&port)) return &port; // Return only the enabled, registered serial identity.
  return nullptr; // Report the cable as unavailable when no descriptor is online.
}

static bool waitForHexResponse(VeDirectPort *port, char command, String &error) { // Wait briefly for a command acknowledgement without hiding failure.
  const uint32_t deadline = millis() + 1500UL; // Bound the response wait.
  while (!port->lastHexResponse.length() && static_cast<int32_t>(deadline - millis()) > 0) { if (!smartSolarPortIsCurrent(port) || !usbPortOnline(port->slot)) { error = "SmartSolar30 USB identity changed during the command"; return false; } serviceUsbCallbacks(); delay(2); } // Yield while the generic USB owner receives bytes and stop if its saved serial changes.
  if (!smartSolarPortIsCurrent(port)) { error = "SmartSolar30 USB identity changed during the command"; return false; }
  if (!port->lastHexResponse.startsWith(String(":") + command)) { error = "VE.Direct command acknowledgement was not received"; return false; } // Require the expected response command.
  return true; // Return only after the response prefix matches.
}

bool smartSolar30UsbControlReady() {
  return smartSolarUsbControlReadyFor("SmartSolar30");
}

bool smartSolarUsbControlReadyFor(const char *id) {
  VeDirectPort *port = smartSolarPort(id);
  return port && usbPortOnline(port->slot) && port->lastDataMs && millis() - port->lastDataMs <= CONTROLLER_STALE_MS;
}

bool setSmartSolar30ChargeEnabled(const char *id, bool enabled, String &readback) { // Issue only direct SmartSolar30 start/stop with response evidence.
  const ModularDeviceRecord *record = findModularDevice(id);
  if (record && record->transport == ModularDeviceTransport::BLUETOOTH_LE) return setSmartSolarChargeEnabledBleFor(id, enabled, readback);
  VeDirectPort *port = smartSolarPort(id); // Select the configured live VE.Direct transport.
  if (!port || !usbPortOnline(port->slot)) { readback = "SmartSolar30 VE.Direct USB cable is offline"; return false; } // Refuse writes without a claimed endpoint.
  const uint8_t remoteMask[] = {0x02, 0x00, 0x00, 0x00}; // Preserve the reference direct-enable prerequisite payload.
  if (enabled) { // Apply the prerequisite only for a start request.
    port->lastHexResponse = ""; // Clear stale response text.
    const String mask = buildHexCommand(8, 0x0202, remoteMask, sizeof(remoteMask)); // Build the direct remote-enable request.
    if (!smartSolarPortIsCurrent(port) || !usbPortSend(port->slot, reinterpret_cast<const uint8_t *>(mask.c_str()), mask.length()) || !waitForHexResponse(port, '8', readback)) return false; // Recheck the saved serial before sending the prerequisite.
  }
  const uint8_t mode = enabled ? 1 : 4; // Use the direct start or stop mode only.
  port->lastHexResponse = ""; // Clear stale response text.
  const String request = buildHexCommand(8, 0x0200, &mode, 1); // Build the direct start/stop request.
  if (!smartSolarPortIsCurrent(port) || !usbPortSend(port->slot, reinterpret_cast<const uint8_t *>(request.c_str()), request.length()) || !waitForHexResponse(port, '8', readback)) return false; // Recheck the saved serial before issuing start or stop.
  port->lastHexResponse = ""; // Clear acknowledgement before readback.
  const String get = buildHexCommand(7, 0x0200, nullptr, 0); // Build a readback request for the command register.
  if (!smartSolarPortIsCurrent(port) || !usbPortSend(port->slot, reinterpret_cast<const uint8_t *>(get.c_str()), get.length()) || !waitForHexResponse(port, '7', readback)) return false; // Recheck the saved serial before reading the result back.
  const String expectedMode = hexByte(mode); // Keep the requested direct start/stop value for readback comparison.
  if (port->lastHexResponse.indexOf(expectedMode, 8) != 8) { readback = "SmartSolar30 direct start/stop readback mismatch"; return false; } // Refuse to claim success when the controller echoed another mode.
  readback = String("SmartSolar30 direct charging ") + (enabled ? "start" : "stop") + " acknowledged; profile unchanged"; // Describe exactly what was requested.
  return true; // The caller may record this as command evidence, not physical panel output.
}

/*
 * MultiPlus-II read-only telemetry over a genuine Victron MK3-USB interface.
 *
 * This module implements the published MK2/MK3 framing and the deliberately
 * narrow Winmon read path needed by the Solstice. USB enumeration, FTDI
 * status-byte removal, hot-plug ownership, and binary transmission live in
 * Victron_USB.ino so the ESP32-S3 has exactly one USB-host owner behind the
 * powered hub. This file never sends remote-panel, setting-write, RAM-write,
 * force-state, BOL, or VE.Bus reset-device commands.
 *
 * Protocol references and commissioning evidence are maintained in
 * Documents/USB_TRANSPORT_IMPLEMENTATION.md. This implementation is ready for hardware capture
 * testing but is not represented as hardware-proven until that work is done.
 */
#include <Arduino.h> // Use the firmware core types and cooperative transport APIs.
#include <array> // Keep bounded MK3 parser and metadata tables.

static constexpr uint32_t MK3_SERIAL_BAUD = 2400;
static constexpr uint32_t VICtron_MK3_STALE_MS = 10000UL; // Keep read-only MK3 telemetry freshness bounded.
static constexpr uint32_t MK3_RESPONSE_TIMEOUT_MS = 600;
static constexpr uint32_t MK3_REQUEST_SPACING_MS = 180;
static constexpr size_t MK3_RX_CAPACITY = 512;
static constexpr size_t MK3_MAX_FRAME_BYTES = 258;

/* These are the direct engineering variables published by Victron. IDs 14
 * and 16 are signed power values; ID 14 is positive AC-to-DC charging and
 * negative DC-to-AC inversion. ID 16 is power delivered at AC output. */
static constexpr uint8_t MK3_RAM_IDS[] = {0, 1, 2, 3, 4, 5, 7, 8, 14, 16};
enum class Mk3ChargeStage : uint8_t { OFF, BULK, ABSORPTION, FLOAT, STORAGE, EQUALIZE, UNKNOWN }; // Keep MK3 charge stages local to the read-only protocol consumer.
struct Mk3TimedValue { // Keep one MK3 engineering value with its own freshness boundary.
  float value = NAN;
  uint32_t sampleMs = 0;
  bool valid = false;
  bool fresh(uint32_t ageMs) const { return valid && static_cast<uint32_t>(millis() - sampleMs) <= ageMs; }
  void set(float nextValue) { value = nextValue; sampleMs = millis(); valid = isfinite(nextValue); }
};
struct VictronMk3State { // Keep MK3 telemetry isolated from charge and whole-bank battery state.
  bool transportConnected = false;
  bool protocolReady = false;
  bool linePowerPresent = false; // Track measured AC input separately from its freshness.
  bool linePowerPresentValid = false; // A new sample must establish availability.
  uint32_t lastRxMs = 0;
  uint32_t mk3FirmwareVersion = 0;
  uint8_t selectedAddress = 0xFF;
  uint8_t deviceState = 0xFF;
  uint8_t deviceSubState = 0xFF;
  uint32_t faultBits = 0;
  char product[32] = {};
  char serial[32] = {};
  char mode[24] = "unavailable";
  char lastError[96] = {};
  Mk3ChargeStage chargeStage = Mk3ChargeStage::UNKNOWN;
  Mk3TimedValue dcVoltageV;
  Mk3TimedValue dcCurrentA;
  Mk3TimedValue dcPowerW;
  Mk3TimedValue acInputVoltageV;
  Mk3TimedValue acInputCurrentA;
  Mk3TimedValue acInputPowerW;
  Mk3TimedValue acInputFrequencyHz;
  Mk3TimedValue acOutputVoltageV;
  Mk3TimedValue acOutputCurrentA;
  Mk3TimedValue acOutputPowerW;
  Mk3TimedValue acOutputFrequencyHz;
  bool fresh() const { return transportConnected && protocolReady && lastRxMs && static_cast<uint32_t>(millis() - lastRxMs) <= VICtron_MK3_STALE_MS; }
};
static VictronMk3State victronMk3State; // Keep the read-only MK3 state local until the API contract exposes it.
extern void logEvent(const char *severity, const char *source, const String &message); // Use the shared event sink without owning logging.
extern bool mk3UsbTransmitBytes(const uint8_t *data, size_t length); // Use the shared FTDI host bridge for binary inquiry frames.

enum class Mk3Phase : uint8_t { DETACHED, WAIT_VERSION, WAIT_ADDRESS, READ_METADATA, POLLING };
enum class Mk3Pending : uint8_t { NONE, VERSION, ADDRESS, METADATA, STATE, RAM, LEDS };

struct Mk3RamScale {
  int16_t encodedScale = 0;
  int16_t offset = 0;
  bool scaleKnown = false;
  bool offsetKnown = false;
  bool supported = true;

  bool ready() const { return supported && scaleKnown && offsetKnown; }
};

static std::array<Mk3RamScale, 20> mk3RamScales;
static std::array<uint8_t, MK3_RX_CAPACITY> mk3Rx{};
static size_t mk3RxLength = 0;
static portMUX_TYPE mk3RxMux = portMUX_INITIALIZER_UNLOCKED;
static Mk3Phase mk3Phase = Mk3Phase::DETACHED;
static Mk3Pending mk3Pending = Mk3Pending::NONE;
static uint8_t mk3PendingRamId = 0;
static size_t mk3MetadataIndex = 0;
static size_t mk3PollIndex = 0;
static uint32_t mk3LastRequestMs = 0;
static uint32_t mk3LastLedRequestMs = 0;
static bool mk3TelemetryWasFresh = false;

static bool requestMk3Frame(char command, const uint8_t *data, size_t dataLength);
static void requestMk3Version();
static void parseMk3Frame(const uint8_t *frame, size_t frameLength);

static void invalidateMultiPlusMeasurements() {
  victronMk3State.protocolReady = false;
  victronMk3State.linePowerPresentValid = false; // Drop stale Line Power state on disconnect.
  victronMk3State.chargeStage = Mk3ChargeStage::UNKNOWN;
  strlcpy(victronMk3State.mode, "unavailable", sizeof(victronMk3State.mode));
  victronMk3State.dcVoltageV.valid = false;
  victronMk3State.dcCurrentA.valid = false;
  victronMk3State.dcPowerW.valid = false;
  victronMk3State.acInputVoltageV.valid = false;
  victronMk3State.acInputCurrentA.valid = false;
  victronMk3State.acInputPowerW.valid = false;
  victronMk3State.acInputFrequencyHz.valid = false;
  victronMk3State.acOutputVoltageV.valid = false;
  victronMk3State.acOutputCurrentA.valid = false;
  victronMk3State.acOutputPowerW.valid = false;
  victronMk3State.acOutputFrequencyHz.valid = false;
}

static bool mk3ChecksumValid(const uint8_t *frame, size_t frameLength) {
  if (!frame || frameLength < 4 || frameLength != static_cast<size_t>(frame[0]) + 2) return false;
  uint8_t sum = 0;
  for (size_t index = 0; index < frameLength; ++index) sum = static_cast<uint8_t>(sum + frame[index]);
  return sum == 0;
}

static uint8_t mk3Checksum(const uint8_t *frameWithoutChecksum, size_t length) {
  uint8_t sum = 0;
  for (size_t index = 0; index < length; ++index) sum = static_cast<uint8_t>(sum + frameWithoutChecksum[index]);
  return static_cast<uint8_t>(0U - sum);
}

/* Marshal one ordinary MK frame: Length, FF, command, optional data, checksum.
 * Length counts FF+command+data and excludes itself and the checksum. */
static bool requestMk3Frame(char command, const uint8_t *data, size_t dataLength) {
  if (!victronMk3State.transportConnected || dataLength > 253) return false;
  uint8_t frame[258];
  frame[0] = static_cast<uint8_t>(dataLength + 2);
  frame[1] = 0xFF;
  frame[2] = static_cast<uint8_t>(command);
  if (dataLength) memcpy(frame + 3, data, dataLength);
  const size_t withoutChecksum = dataLength + 3;
  frame[withoutChecksum] = mk3Checksum(frame, withoutChecksum);
  if (!mk3UsbTransmitBytes(frame, withoutChecksum + 1)) return false;
  mk3LastRequestMs = millis();
  return true;
}

static void requestMk3Version() {
  if (requestMk3Frame('V', nullptr, 0)) mk3Pending = Mk3Pending::VERSION;
}

static bool requestMk3AddressZero() {
  const uint8_t payload[] = {0x01, 0x00};
  if (!requestMk3Frame('A', payload, sizeof(payload))) return false;
  mk3Pending = Mk3Pending::ADDRESS;
  return true;
}

static bool requestMk3Metadata(uint8_t ramId) {
  /* Winmon 0x36 returns scaling and offset metadata as replies 0x8E/0x8F.
   * Engineering values are withheld until both values are known. */
  const uint8_t payload[] = {0x36, ramId, 0x00};
  mk3PendingRamId = ramId;
  if (!requestMk3Frame('W', payload, sizeof(payload))) return false;
  mk3Pending = Mk3Pending::METADATA;
  return true;
}

static bool requestMk3Ram(uint8_t ramId) {
  /* Two RAM IDs are requested for compatibility with older units. The second
   * slot is zero and ignored; the first returned LE16 value belongs to ramId. */
  const uint8_t payload[] = {0x30, ramId, 0x00};
  mk3PendingRamId = ramId;
  if (!requestMk3Frame('W', payload, sizeof(payload))) return false;
  mk3Pending = Mk3Pending::RAM;
  return true;
}

static bool requestMk3State() {
  /* The first data byte is hard-coded to zero, meaning inquiry. Values 1..3
   * force charge states and are intentionally impossible through this API. */
  const uint8_t payload[] = {0x0E, 0x00, 0x00};
  if (!requestMk3Frame('W', payload, sizeof(payload))) return false;
  mk3Pending = Mk3Pending::STATE;
  return true;
}

static bool requestMk3Leds() {
  if (!requestMk3Frame('L', nullptr, 0)) return false;
  mk3Pending = Mk3Pending::LEDS;
  return true;
}

/* `F` system frames are documented but their replies use a different VE.Bus
 * envelope. The initial production reader intentionally uses scaled Winmon W
 * RAM values instead. Retaining this named constant documents the boundary and
 * prevents somebody from feeding an `'F'` reply into the ordinary FF parser. */
static constexpr char MK3_SYSTEM_FRAME_COMMAND = 'F';

static float decodeMk3EngineeringValue(uint8_t ramId, uint16_t raw, bool &valid) {
  valid = false;
  if (ramId >= mk3RamScales.size()) return NAN;
  const Mk3RamScale &metadata = mk3RamScales[ramId];
  if (!metadata.ready() || metadata.offset == static_cast<int16_t>(0x8000)) return NAN;
  const int16_t signedScale = metadata.encodedScale;
  const bool signedRaw = signedScale < 0;
  float scale = abs(static_cast<float>(signedScale));
  if (scale >= 0x4000) scale = 1.0f / (0x8000 - scale);
  if (scale == 0 || !isfinite(scale)) return NAN;
  const float source = signedRaw ? static_cast<float>(static_cast<int16_t>(raw)) : static_cast<float>(raw);
  const float result = scale * (source + metadata.offset);
  valid = isfinite(result);
  return result;
}

static void updateDerivedMultiPlusValues() {
  /* These are calculations from simultaneous direct measurements, not learned
   * or assumed values. Direct signed RAM power remains preferred when present. */
  if (victronMk3State.acInputVoltageV.fresh(VICtron_MK3_STALE_MS) &&
      victronMk3State.acInputCurrentA.fresh(VICtron_MK3_STALE_MS))
    victronMk3State.acInputPowerW.set(max(0.0f, victronMk3State.acInputVoltageV.value *
                                              victronMk3State.acInputCurrentA.value));
  if (!victronMk3State.dcPowerW.fresh(VICtron_MK3_STALE_MS) &&
      victronMk3State.dcVoltageV.fresh(VICtron_MK3_STALE_MS) &&
      victronMk3State.dcCurrentA.fresh(VICtron_MK3_STALE_MS))
    victronMk3State.dcPowerW.set(victronMk3State.dcVoltageV.value * victronMk3State.dcCurrentA.value);

  victronMk3State.linePowerPresentValid = victronMk3State.acInputVoltageV.fresh(VICtron_MK3_STALE_MS); // Require a current AC input measurement.
  if (victronMk3State.linePowerPresentValid) victronMk3State.linePowerPresent = victronMk3State.acInputVoltageV.value >= 80.0f; // Apply the existing voltage threshold only to fresh readings.
}

static void storeMk3RamValue(uint8_t ramId, uint16_t raw) {
  bool valid = false;
  const float value = decodeMk3EngineeringValue(ramId, raw, valid);
  if (!valid) return;
  switch (ramId) {
    case 0: victronMk3State.acInputVoltageV.set(value); break;
    case 1: victronMk3State.acInputCurrentA.set(value); break;
    case 2: victronMk3State.acOutputVoltageV.set(value); break;
    case 3: victronMk3State.acOutputCurrentA.set(value); break;
    case 4: victronMk3State.dcVoltageV.set(value); break;
    case 5: victronMk3State.dcCurrentA.set(value); break;
    case 7:
      if (value >= 10.0f && value <= 30.0f) victronMk3State.acOutputFrequencyHz.set(1000.0f / value);
      break;
    case 8:
      if (value >= 10.0f && value <= 30.0f) victronMk3State.acInputFrequencyHz.set(1000.0f / value);
      break;
    case 14: victronMk3State.dcPowerW.set(value); break;
    case 16: victronMk3State.acOutputPowerW.set(value); break;
  }
  victronMk3State.lastRxMs = millis();
  victronMk3State.protocolReady = victronMk3State.dcPowerW.valid && victronMk3State.dcVoltageV.valid;
  updateDerivedMultiPlusValues();
}

static void updateMk3OperatingState(uint8_t state, uint8_t subState) {
  victronMk3State.deviceState = state;
  victronMk3State.deviceSubState = subState;
  const char *mode = "Unknown";
  switch (state) {
    case 0: mode = "Down"; break;
    case 1: mode = "Starting"; break;
    case 2: mode = "Off"; break;
    case 3: mode = "Slave"; break;
    case 4: mode = "Inverting"; break;
    case 5: mode = "Inverting half"; break;
    case 6: mode = "Inverting AES"; break;
    case 7: mode = "PowerAssist"; break;
    case 8: mode = "Bypass"; break;
    case 9: mode = "Charging"; break;
  }
  strlcpy(victronMk3State.mode, mode, sizeof(victronMk3State.mode));
  victronMk3State.chargeStage = Mk3ChargeStage::UNKNOWN;
  if (state == 9) {
    switch (subState) {
      case 1: victronMk3State.chargeStage = Mk3ChargeStage::BULK; break;
      case 2: victronMk3State.chargeStage = Mk3ChargeStage::ABSORPTION; break;
      case 3: victronMk3State.chargeStage = Mk3ChargeStage::FLOAT; break;
      case 4: victronMk3State.chargeStage = Mk3ChargeStage::STORAGE; break;
      case 7: victronMk3State.chargeStage = Mk3ChargeStage::EQUALIZE; break;
      default: break;
    }
  } else if (state == 2 || state == 0) {
    victronMk3State.chargeStage = Mk3ChargeStage::OFF;
  }
  victronMk3State.lastRxMs = millis();
}

static void parseMk3Frame(const uint8_t *frame, size_t frameLength) {
  if (!mk3ChecksumValid(frame, frameLength) || frame[1] != 0xFF) return;
  const uint8_t command = frame[2];
  const size_t dataLength = frame[0] >= 2 ? frame[0] - 2 : 0;
  const uint8_t *data = frame + 3;

  if (command == 'V' && dataLength >= 5) {
    victronMk3State.mk3FirmwareVersion = static_cast<uint32_t>(data[0]) |
        static_cast<uint32_t>(data[1]) << 8 | static_cast<uint32_t>(data[2]) << 16 |
        static_cast<uint32_t>(data[3]) << 24;
    const uint8_t interfaceMode = data[4];
    mk3Pending = Mk3Pending::NONE;
    /* The interface-mode byte may report a legacy detector state. Solstice
     * keeps this path read-only and does not send the reference driver's R
     * reset command; it proceeds with the normal address inquiry instead. */
    (void)interfaceMode;
    mk3Phase = Mk3Phase::WAIT_ADDRESS;
    requestMk3AddressZero();
    return;
  }

  if (command == 'A' && dataLength >= 2 && data[0] == 0x01 && data[1] <= 31) {
    victronMk3State.selectedAddress = data[1];
    mk3Pending = Mk3Pending::NONE;
    mk3MetadataIndex = 0;
    mk3Phase = Mk3Phase::READ_METADATA;
    return;
  }

  if (command == 'L' && dataLength >= 2) {
    /* LED bits: mains, absorption, bulk, float, inverter, overload,
     * low-battery, temperature. Fault bits retain only the final three. */
    const uint8_t onMask = data[0];
    const uint8_t blinkMask = data[1];
    victronMk3State.faultBits = (onMask | blinkMask) & 0xE0;
    mk3Pending = Mk3Pending::NONE;
    victronMk3State.lastRxMs = millis();
    return;
  }

  if (command != 'W' || dataLength < 1) return;
  const uint8_t reply = data[0];
  const uint8_t *payload = data + 1;
  const size_t payloadLength = dataLength - 1;
  if (reply == 0x94 && payloadLength >= 2) {
    updateMk3OperatingState(payload[0], payload[1]);
    mk3Pending = Mk3Pending::NONE;
  } else if (reply == 0x85 && payloadLength >= 2 && mk3Pending == Mk3Pending::RAM) {
    const uint16_t raw = payload[0] | static_cast<uint16_t>(payload[1]) << 8;
    storeMk3RamValue(mk3PendingRamId, raw);
    mk3Pending = Mk3Pending::NONE;
  } else if (reply == 0x90 && mk3Pending == Mk3Pending::RAM) {
    if (mk3PendingRamId < mk3RamScales.size()) mk3RamScales[mk3PendingRamId].supported = false;
    mk3Pending = Mk3Pending::NONE;
  } else if ((reply == 0x8E || reply == 0x8F) && payloadLength >= 2 &&
             mk3Pending == Mk3Pending::METADATA && mk3PendingRamId < mk3RamScales.size()) {
    const int16_t value = static_cast<int16_t>(payload[0] | static_cast<uint16_t>(payload[1]) << 8);
    Mk3RamScale &metadata = mk3RamScales[mk3PendingRamId];
    if (reply == 0x8E) { metadata.encodedScale = value; metadata.scaleKnown = true; }
    else { metadata.offset = value; metadata.offsetKnown = true; }
    if (metadata.ready()) mk3Pending = Mk3Pending::NONE;
  }
}

/* RX is called from the USB client task. It only copies into a bounded buffer;
 * parsing remains in the Arduino loop. On overflow, oldest noise is discarded
 * and the checksum resynchronizer finds the next Length/FF frame. */
void mk3UsbReceiveBytes(const uint8_t *data, size_t length) {
  if (!data || !length) return;
  portENTER_CRITICAL(&mk3RxMux);
  for (size_t index = 0; index < length; ++index) {
    if (mk3RxLength == mk3Rx.size()) {
      memmove(mk3Rx.data(), mk3Rx.data() + 1, mk3Rx.size() - 1);
      --mk3RxLength;
    }
    mk3Rx[mk3RxLength++] = data[index];
  }
  portEXIT_CRITICAL(&mk3RxMux);
}

static void serviceMk3Parser() {
  uint8_t local[MK3_RX_CAPACITY];
  size_t localLength = 0;
  portENTER_CRITICAL(&mk3RxMux);
  localLength = mk3RxLength;
  memcpy(local, mk3Rx.data(), localLength);
  mk3RxLength = 0;
  portEXIT_CRITICAL(&mk3RxMux);

  static std::array<uint8_t, MK3_RX_CAPACITY> assembly{};
  static size_t assemblyLength = 0;
  for (size_t index = 0; index < localLength; ++index) {
    if (assemblyLength < assembly.size()) assembly[assemblyLength++] = local[index];
    else assemblyLength = 0;
  }
  while (assemblyLength >= 4) {
    while (assemblyLength && assembly[0] == 0x00) {
      memmove(assembly.data(), assembly.data() + 1, --assemblyLength);
    }
    if (assemblyLength < 4) break;
    if (assembly[1] != 0xFF || assembly[0] < 2 || assembly[0] > MK3_MAX_FRAME_BYTES - 2) {
      memmove(assembly.data(), assembly.data() + 1, --assemblyLength);
      continue;
    }
    const size_t required = static_cast<size_t>(assembly[0]) + 2;
    if (assemblyLength < required) break;
    if (mk3ChecksumValid(assembly.data(), required)) parseMk3Frame(assembly.data(), required);
    const size_t consumed = mk3ChecksumValid(assembly.data(), required) ? required : 1;
    memmove(assembly.data(), assembly.data() + consumed, assemblyLength - consumed);
    assemblyLength -= consumed;
  }
}

void mk3UsbTransportAttached(const char *product, const char *serial) {
  victronMk3State = VictronMk3State{};
  victronMk3State.transportConnected = true;
  strlcpy(victronMk3State.product, product ? product : "MK3-USB Interface", sizeof(victronMk3State.product));
  strlcpy(victronMk3State.serial, serial ? serial : "", sizeof(victronMk3State.serial));
  mk3Phase = Mk3Phase::WAIT_VERSION;
  mk3Pending = Mk3Pending::NONE;
  mk3MetadataIndex = mk3PollIndex = 0;
  for (Mk3RamScale &metadata : mk3RamScales) metadata = Mk3RamScale{};
  portENTER_CRITICAL(&mk3RxMux); mk3RxLength = 0; portEXIT_CRITICAL(&mk3RxMux);
}

void mk3UsbTransportDetached() {
  const bool wasConnected = victronMk3State.transportConnected;
  victronMk3State.transportConnected = false;
  invalidateMultiPlusMeasurements();
  mk3Phase = Mk3Phase::DETACHED;
  mk3Pending = Mk3Pending::NONE;
  if (wasConnected) logEvent("warning", "MK3", "MK3 telemetry invalidated after USB disconnect");
}

void beginVictronMk3Usb() {
  victronMk3State = VictronMk3State{};
  (void)MK3_SERIAL_BAUD;
  (void)MK3_SYSTEM_FRAME_COMMAND;
}

void serviceVictronMk3Usb() {
  serviceMk3Parser();
  if (!victronMk3State.transportConnected) return;

  const uint32_t nowMs = millis();
  if (mk3Pending != Mk3Pending::NONE && nowMs - mk3LastRequestMs > MK3_RESPONSE_TIMEOUT_MS) {
    mk3Pending = Mk3Pending::NONE;
    strlcpy(victronMk3State.lastError, "MK3 inquiry response timeout", sizeof(victronMk3State.lastError));
  }
  if (mk3Pending != Mk3Pending::NONE || nowMs - mk3LastRequestMs < MK3_REQUEST_SPACING_MS) return;

  if (mk3Phase == Mk3Phase::WAIT_VERSION) {
    requestMk3Version();
  } else if (mk3Phase == Mk3Phase::WAIT_ADDRESS) {
    requestMk3AddressZero();
  } else if (mk3Phase == Mk3Phase::READ_METADATA) {
    while (mk3MetadataIndex < sizeof(MK3_RAM_IDS) &&
           mk3RamScales[MK3_RAM_IDS[mk3MetadataIndex]].ready()) ++mk3MetadataIndex;
    if (mk3MetadataIndex < sizeof(MK3_RAM_IDS)) requestMk3Metadata(MK3_RAM_IDS[mk3MetadataIndex]);
    else { mk3Phase = Mk3Phase::POLLING; mk3PollIndex = 0; }
  } else if (mk3Phase == Mk3Phase::POLLING) {
    if (mk3PollIndex == 0) requestMk3State();
    else if (mk3PollIndex <= sizeof(MK3_RAM_IDS)) requestMk3Ram(MK3_RAM_IDS[mk3PollIndex - 1]);
    else if (nowMs - mk3LastLedRequestMs >= 5000) {
      mk3LastLedRequestMs = nowMs;
      requestMk3Leds();
    }
    mk3PollIndex = (mk3PollIndex + 1) % (sizeof(MK3_RAM_IDS) + 2);
  }

  const bool freshNow = victronMk3State.fresh();
  if (mk3TelemetryWasFresh && !freshNow) {
    invalidateMultiPlusMeasurements();
    logEvent("warning", "MK3", "MK3 telemetry became stale");
  } else if (!mk3TelemetryWasFresh && freshNow) {
    logEvent("info", "MK3", "Checksum-valid MultiPlus-II telemetry online");
  }
  mk3TelemetryWasFresh = freshNow;
}


