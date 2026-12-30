/*
 * Waveshare ESP32-S3-POE-ETH-8DI-8RO board, Preferences, Ethernet, Wi-Fi,
 * and time services.
 *
 * The onboard W5500 Ethernet interface is the preferred wired transport for
 * the embedded UI and TriStar60 Modbus path. Wi-Fi remains available for local
 * commissioning and fallback. Both network paths are nonblocking so BLE and
 * onboard logging continue when either network is absent.
 */
#include <ESPmDNS.h> // Bring in ESPmDNS.h so this file can use its declarations.
#include <mdns.h> // Expose the responder health and IPv4 announcement hooks used by the working controller.
#include <esp_netif.h> // Expose the Wi-Fi station interface handle used for multicast announcements.
#include <esp_netif_net_stack.h> // Expose the SDK mapping from an esp-netif handle to its live lwIP netif.
#include <lwip/def.h> // Convert the SDK's network-byte-order IPv4 masks before validating contiguous bits.
#include <lwip/netif.h> // Verify Wi-Fi route candidates against the TCP/IP thread's active interface list.
#include <atomic> // Publish Wi-Fi route candidates without calling Arduino networking from the lwIP route hook.
#include <esp_wifi.h>
#include <dhcpserver/dhcpserver.h>
#include <freertos/queue.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <mbedtls/sha256.h>
#include <freertos/idf_additions.h>
#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <esp_sntp.h> // Receive confirmation of a successful time exchange from lwIP.
#include <esp_timer.h> // Measure elapsed time across 32-bit millisecond rollover.
#include <time.h> // Read synchronized UTC.
static std::atomic<bool> networkTimePending{false}; // Multiple updates before the next control pass coalesce into the latest system time.
#include <nvs.h>
#include <nvs_flash.h>
#include <esp_random.h> // Generate candidate SD probe names, with exclusive creation resolving collisions.
#include <esp_memory_utils.h> // Require internal DMA-capable buffers for the SD probe.
#include <fcntl.h> // Create the probe exclusively instead of truncating a fixed filename.
#include <unistd.h> // Check probe writes, reads, synchronization and cleanup.
#include <errno.h> // Distinguish a name collision from a filesystem failure.

static bool mdnsStarted = false;
static uint32_t nextMdnsHealthCheckMs = 0; // Keep the next responder health check bounded and nonblocking.
static uint32_t nextMdnsAnnounceMs = 0; // Keep periodic IPv4 announcements active for clients that join late.
static bool ethernetStarted = false; // Keep W5500 startup state separate from link state.
static bool ethernetStationIdle = false; // Keep the station radio idle only after a fresh wired gateway result.
static bool ethernetGatewayReachable = false; // Keep the latest bounded gateway result separate from the configured address.
static uint8_t ethernetGatewaySuccesses = 0, ethernetGatewayFailures = 0; // Require hysteresis before changing radio ownership.
static int ethernetGatewayProbeSocket = -1; // Keep one nonblocking gateway-only probe socket in the network service.
static uint32_t ethernetGatewayProbeStartedMs = 0, nextEthernetGatewayProbeMs = 0; // Bound probe lifetime and retry cadence.
static uint32_t ethernetGatewayProbeAddress = 0; // Invalidate old reachability proof when DHCP or manual gateway changes.
static constexpr uint32_t ETHERNET_GATEWAY_PROBE_INTERVAL_MS = 1500UL; // Avoid repeated gateway traffic while retaining prompt fallback.
static constexpr uint32_t ETHERNET_GATEWAY_PROBE_STABLE_INTERVAL_MS = 15000UL; // Reduce stable-route probe traffic after cutover.
static constexpr uint32_t ETHERNET_GATEWAY_PROBE_TIMEOUT_MS = 800UL; // Bound one gateway connect attempt without blocking the service loop.
static constexpr uint8_t ETHERNET_GATEWAY_HYSTERESIS = 2; // Require two fresh results before each radio transition.
static constexpr uint32_t WIRED_STARTUP_WINDOW_MS = 2U * (ETHERNET_GATEWAY_PROBE_INTERVAL_MS + ETHERNET_GATEWAY_PROBE_TIMEOUT_MS) + ETHERNET_GATEWAY_PROBE_INTERVAL_MS; // Allow link negotiation and both gateway checks before spending memory on the emergency station.
static uint32_t firstStationAttempt(uint32_t now, bool wired, bool recovery) { // Keep missing hardware and recovery boots independent of the normal Ethernet preference.
  return wired && !recovery ? now + WIRED_STARTUP_WINDOW_MS : 0U; // Reuse the existing nonblocking retry clock, including across a tick wrap.
} // The normal route owner cancels this wait after actual wired service is lost.
static uint32_t nextSdRetryMs = 0; // Retry a missing or removed card on a bounded cadence.
static bool sdFormatAttempted = false; // Allow one owner-authorized fresh-card format attempt per boot.
static bool sdPinsConfigured = false; // Configure the SDMMC pin matrix once before the first mount attempt.
static constexpr char SETTINGS_NAMESPACE[] = "solstice"; // Keep the current product settings namespace separate from the old project name.
static constexpr char LEGACY_SETTINGS_NAMESPACE[] = "energyhub"; // Read the retired namespace once so commissioned BLE identities survive the rename.
static constexpr uint8_t CONFIG_SCHEMA_REVISION = 8; // Add configurable final source/position senses and CENYB transfer assist, and ATS auxiliary feedback without reinterpreting saved custom maps.
struct SmartSolar30PersistedRecord { // Keep canonical SmartSolar30 field names inside one Preferences record because ESP32 NVS keys are limited to 15 bytes.
  char SmartSolar30_bluetooth_address[18] = {}; // Preserve the canonical encrypted-Bluetooth identity field.
  char SmartSolar30_bluetooth_key[33] = {}; // Preserve the canonical encrypted-advertisement key field.
  char SmartSolar30_ve_direct_serial[24] = {}; // Preserve the canonical VE.Direct cable serial field.
};
/* Optional hardware registration is deliberately kept separate from the
 * commissioned defaults. A registered record selects an allow-listed
 * identity and transport; its controller state remains visible as offline
 * until that transport supplies a measured response. */
static std::vector<ModularDeviceRecord> modularDevices; // Size the configured-device registry from real persisted instances instead of four fixed slots.
static constexpr uint8_t MODULAR_RECORD_SCHEMA = 2; // Decoded/legacy layout; schema 3 storage requires the verified pre-migration backup for rollback.
static bool registryLastWriteOk = true;
static String configurationSaveFailure; // Retain the last common-save failure while control state is owned.
static bool configurationSaveAttempted = false; // Distinguish a completed attempt from initial defaults.
static esp_err_t registryLastStorageError = ESP_OK;
static bool registrySchemaMigrationNeeded = false;
static bool registryPersistenceSafe = true;
static bool chargeCurrentLimitRecordShapeValid = true;
static bool configurationLoadCompleted = false;
static std::atomic<uint32_t> morningstarNetworkEpochValue{1}; // Keep a nonzero network-generation marker safe for early readers.
static std::atomic<uint32_t> morningstarRegistryEpochValue{1}; // Keep a nonzero registry-generation marker safe for early readers.

static void advanceMorningstarEpoch(std::atomic<uint32_t> &epoch) { // Advance one generation without ever publishing zero after wrap.
  uint32_t current = epoch.load(std::memory_order_relaxed); // Read the current generation before the compare-exchange loop.
  for (;;) { // Retry only when another owner advances the same generation concurrently.
    uint32_t next = current + 1U; // Move to the next generation using uint32 wrap semantics.
    if (!next) next = 1U; // Reserve zero as an uninitialized value even after uint32 wrap.
    if (epoch.compare_exchange_weak(current, next, std::memory_order_release, std::memory_order_relaxed)) return; // Publish one complete generation atomically.
  } // Continue until this owner publishes its generation.
}

uint32_t morningstarNetworkEpoch() { return morningstarNetworkEpochValue.load(std::memory_order_acquire); } // Bind detached reads to the current network generation.
uint32_t morningstarRegistryEpoch() { return morningstarRegistryEpochValue.load(std::memory_order_acquire); } // Bind detached reads to the current registry generation.
void invalidateMorningstarRegistryEpoch() { advanceMorningstarEpoch(morningstarRegistryEpochValue); } // Invalidate responses whenever the owned registry changes.

struct __attribute__((packed)) ChargeCurrentLimitPersistedRecordV1 {
  uint8_t schema = 1;
  uint8_t configured = 0;
  uint8_t overrideManual = 0;
  uint8_t ceilingA[sizeof(float)] = {};
  uint8_t recoveryA[sizeof(float)] = {};
  uint8_t minimumOffMs[sizeof(uint32_t)] = {};
};

struct ModularDevicePersistedRecordV1 { // Preserve the installed schema so normal firmware updates migrate without losing configuration.
  uint8_t schema = 1, used = 0, enabled = 1, family = 0, transport = 0;
  char id[24] = {}, name[48] = {}, address[48] = {}, keyHex[33] = {}, serial[24] = {};
};

struct ModularDevicePersistedRecord { // Keep Preferences storage independent from compiler enum and bool layout.
  uint8_t schema = MODULAR_RECORD_SCHEMA; // Identify the fixed persisted record layout.
  uint8_t used = 0; // Preserve whether this slot contains a registered identity.
  uint8_t enabled = 1; // Preserve the user's service choice separately from live health.
  uint8_t family = 0; // Store the allow-listed product family value.
  uint8_t transport = 0; // Store the allow-listed transport value.
  char id[24] = {}; // Store the exact canonical controller identity.
  char name[48] = {}; // Store the exact user-visible canonical name.
  char type[32] = {}; // Store the implemented driver/device type independently.
  char role[32] = {}; // Store the installation role independently.
  char address[48] = {}; // Store the peer, Bluetooth address, or USB descriptor.
  char keyHex[33] = {}; // Store the optional encrypted Bluetooth key.
  char serial[24] = {}; // Store the optional cable or controller serial.
  uint8_t meter[sizeof(float) + 1] = {}; // Carry the rating bytes followed by one direction byte without changing the legacy prefix.
}; // Older fixed records end immediately before the optional meter values.
static constexpr size_t FIXED_DEVICE_BYTES = sizeof(ModularDevicePersistedRecord) - sizeof(ModularDevicePersistedRecord::meter); // The original schema contains only single-byte fields.
static size_t encodeModularRecord(const ModularDevicePersistedRecord &record, uint8_t *bytes, size_t capacity) { // Encode the original compact layout unless the meter needs extra fields.
  const uint8_t defaults[sizeof(record.meter)]{}; // No rating and normal direction are implicit on older installations.
  const bool extra = memcmp(record.meter, defaults, sizeof(defaults)) != 0; // Do not expand unrelated records.
  if (capacity < 5 || (extra && (strncmp(record.type,"SmartShunt",sizeof(record.type)) || record.meter[sizeof(float)] > 1))) return 0; // Reject a mismatched extension or unknown orientation.
  bytes[0]=extra ? 4 : 3; bytes[1]=record.used; bytes[2]=record.enabled; bytes[3]=record.family; bytes[4]=record.transport; // Keep the same compact header for both encodings.
  size_t offset=5; // Begin the length-prefixed text after the header.
  const char *fields[]={record.id,record.name,record.type,record.role,record.address,record.keyHex,record.serial}; // Maintain the original field order.
  const size_t limits[]={sizeof(record.id),sizeof(record.name),sizeof(record.type),sizeof(record.role),sizeof(record.address),sizeof(record.keyHex),sizeof(record.serial)}; // Match each destination's capacity.
  for (size_t i=0;i<7;++i) { // Store only meaningful bytes for each string.
    const size_t length=strnlen(fields[i],limits[i]); // Look for the terminator inside the fixed buffer.
    if (length>=limits[i] || offset+1+length>capacity) return 0; // Reject invalid strings or insufficient space.
    bytes[offset++]=static_cast<uint8_t>(length); // Prefix each field with its byte count.
    memcpy(bytes+offset,fields[i],length); offset+=length; // Advance to the next compact field.
  } // All original identity fields are present.
  if (extra) { // Extend only meters with explicit settings.
    if (capacity-offset<sizeof(record.meter)) return 0; // Never emit a truncated meter configuration.
    memcpy(bytes+offset,record.meter,sizeof(record.meter)); offset+=sizeof(record.meter); // Include all option bytes in the existing readback.
  } // Leave plain version 3 records unchanged.
  return offset; // Report the exact number of bytes to persist.
} // End compact device encoding.
static bool decodeModularRecord(const uint8_t *bytes, size_t length, ModularDevicePersistedRecord &record) { // Accept both compact encodings and the original fixed record.
  record=ModularDevicePersistedRecord{}; // Clear previously read options even when switching to a legacy meter.
  if (!length) return false; // Require at least a schema byte.
  if (bytes[0]==2 && length==FIXED_DEVICE_BYTES) memcpy(&record,bytes,length); // Copy only the historical byte layout.
  else { // Validate every compact field before using it.
    if ((bytes[0]!=3 && bytes[0]!=4) || length<12) return false; // Require a known header and all seven length bytes.
    record.used=bytes[1]; record.enabled=bytes[2]; record.family=bytes[3]; record.transport=bytes[4]; // Restore the common device flags.
    size_t offset=5; // Start at the first text field.
    char *fields[]={record.id,record.name,record.type,record.role,record.address,record.keyHex,record.serial}; // Decode the fields in stored order.
    const size_t limits[]={sizeof(record.id),sizeof(record.name),sizeof(record.type),sizeof(record.role),sizeof(record.address),sizeof(record.keyHex),sizeof(record.serial)}; // Preserve room for string terminators.
    for (size_t i=0;i<7;++i) { // Decode each compact string exactly once.
      if (offset>=length) return false; // Reject an absent field length.
      const size_t fieldLength=bytes[offset++]; // Read the number of following bytes.
      if (fieldLength>=limits[i] || offset+fieldLength>length || memchr(bytes+offset,0,fieldLength)) return false; // Reject truncated or ambiguous text.
      memcpy(fields[i],bytes+offset,fieldLength); offset+=fieldLength; // Leave the initialized terminator in place.
    } // All common text fields now have valid boundaries.
    if (bytes[0]==4) { // The meter suffix belongs only to SmartShunt records.
      if (strcmp(record.type,"SmartShunt") || length-offset!=sizeof(record.meter) || bytes[length-1]>1) return false; // Require one complete and well-formed option set.
      memcpy(record.meter,bytes+offset,sizeof(record.meter)); offset+=sizeof(record.meter); // Carry the stored rating into registry range validation.
    } // Older slots keep their implicit defaults.
    if (offset!=length) return false; // Reject any unknown suffix.
  } // Apply identical decoded-record validation to all layouts.
  return record.used<=1 && record.enabled<=1 && // Accept only boolean presence and enable values.
      memchr(record.id,0,sizeof(record.id)) && memchr(record.name,0,sizeof(record.name)) && // Bound both identifiers.
      memchr(record.type,0,sizeof(record.type)) && memchr(record.role,0,sizeof(record.role)) && // Bound product and circuit text.
      memchr(record.address,0,sizeof(record.address)) && memchr(record.keyHex,0,sizeof(record.keyHex)) && // Protect connection data against missing terminators.
      memchr(record.serial,0,sizeof(record.serial)); // Require a bounded serial even on legacy records.
} // End the shared device decoder.
static uint32_t nextWifiRetryMs = 0;
static uint32_t wifiConfigurationApplyMs = 0; // Delay a requested credential reconnect until the settings response is delivered.
static bool wifiProfileTrial = false;
static uint32_t wifiProfileTrialStartedMs = 0;
static char wifiPreviousSsid[33] = {}, wifiPreviousPassword[65] = {};
static constexpr uint32_t WIFI_PROFILE_TRIAL_MS = 45000; // Return to the prior saved network after a failed connection trial.
static constexpr uint32_t ETHERNET_PROFILE_TRIAL_MS = 45000;
static constexpr char ETHERNET_PROFILE_KEY[] = "eth_ipv4";
struct EthernetProfile {
  IPAddress ip, subnet, gateway, dns;
};
static bool parseEthernetProfile(const String &encoded, EthernetProfile &profile);
static String encodeEthernetProfile(const EthernetProfile &profile);
static bool persistEthernetProfile(const EthernetProfile &profile);
static bool applyEthernetProfile(const EthernetProfile &profile);
static EthernetProfile savedEthernetProfile, pendingEthernetProfile;
static EthernetProfile ethernetBeforeCardSave; static std::atomic<bool> ethernetCardSavePending{false}; // Preserve the previous wired profile until its card save completes.
static std::atomic<int> externalNetworkTrial{0}; // Let a full-file edit test network changes before its single final save.
static uint32_t ethernetApplyMs = 0, ethernetTrialStartedMs = 0, ethernetAddressReadyMs = 0;
static const char *ethernetProfileChange = "unchanged";
static constexpr char HOTSPOT_PROFILE_KEY[] = "wifi_hotspot";
static const IPAddress HOTSPOT_IP(192, 168, 4, 1), HOTSPOT_SUBNET(255, 255, 255, 0);
struct HotspotProfile {
  uint8_t enabled = 0;
  char ssid[33] = {}, password[64] = {};
  uint8_t channel = 0; // 0 selects a channel before the hotspot starts.
};
// The original NVS blob ends after the password and has no channel preference.
static constexpr size_t LEGACY_HOTSPOT_PROFILE_BYTES = offsetof(HotspotProfile, channel);
static bool validHotspotProfile(const HotspotProfile &profile);
static bool persistHotspotProfile(const HotspotProfile &profile);
static bool persistHotspotChannelOnly(const HotspotProfile &profile);
static HotspotProfile savedHotspot, pendingHotspot;
static constexpr char HOTSPOT_TRIAL_KEY[] = "wifi_mode_trial";
static constexpr char HOTSPOT_SELECTION_KEY[] = "wifi_ap_role", HOTSPOT_PREVIOUS_KEY[] = "wifi_ap_prev";
static constexpr const char *HOTSPOT_CREDENTIAL_KEYS[] = {HOTSPOT_PROFILE_KEY, "wifi_ap_a", "wifi_ap_b"};
static constexpr const char *HOTSPOT_CHANNEL_KEYS[] = {nullptr, "wifi_ap_a_ch", "wifi_ap_b_ch"};
static constexpr char HOTSPOT_CHANNELS_KEY[] = "wifi_channels";
static uint8_t savedChannelNibble(Preferences &storage, uint8_t bank);
struct HotspotModeTrial { uint8_t revision, attempted; HotspotProfile requested; };
static bool hotspotTrialNeedsPhone=false; // A router migration must confirm the phone-facing link before retiring the recovery hotspot.
static constexpr size_t LEGACY_HOTSPOT_TRIAL_BYTES = offsetof(HotspotModeTrial, requested) + LEGACY_HOTSPOT_PROFILE_BYTES;
static bool readHotspotSelection(Preferences &storage, uint8_t selection, HotspotProfile &profile);
static bool readCommittedHotspot(Preferences &storage, uint8_t &selection, HotspotProfile &profile);
static bool sameHotspotCredentials(const HotspotProfile &first, const HotspotProfile &second);
static bool prepareHotspotSelection(Preferences &storage, const HotspotProfile &profile, uint8_t &selection);
static bool storeHotspotModeTrial(const HotspotModeTrial &trial);
// Only remembers the diagnostic state of an interrupted trial. NVS owns all credentials and rollback.
RTC_NOINIT_ATTR static uint32_t retainedHotspotTrial;
RTC_NOINIT_ATTR static uint32_t retainedAutoChannelRequest;
static constexpr uint32_t HOTSPOT_AUTO_REQUEST = 0x41504348;
static constexpr uint32_t HOTSPOT_TRIAL_ACTIVE = 0x48535432;
static bool hotspotBootTrial = false;
static uint32_t hotspotTrialStartedMs = 0, hotspotRestartAtMs = 0;
static bool hotspotOnline = false, hotspotForwarding = false;
static constexpr char HOTSPOT_LAST_CHANNEL_KEY[] = "wifi_ap_last_ch";
struct HotspotRadioPreferences {
  uint8_t version = 1, bank[3] = {255, 255, 255}, lastAutomatic = 0;
};
static HotspotRadioPreferences hotspotRadioPreferences;
static constexpr uint8_t HOTSPOT_AUTO_CHANNELS[] = {1, 6, 11};
static uint8_t hotspotAutoChannel = 0, hotspotLastGoodChannel = 1;
static uint32_t hotspotSurveyDeadline = 0, hotspotChannelScores[3] = {};
static int hotspotSurveyStatus = -1;
static uint16_t hotspotSurveyNetworks = 0;
static const char *hotspotSurveyResult = "idle";
static uint32_t hotspotApplyMs = 0, hotspotStartDeadlineMs = 0, nextHotspotRetryMs = 0, nextHotspotUplinkCheckMs = 0;
static constexpr uint32_t HOTSPOT_START_TIMEOUT_MS = 3000;
static constexpr uint32_t HOTSPOT_BEACON_PERIOD_MS = (100 * 1024 + 999) / 1000; // Arduino AP config uses 100 time units.
enum class HotspotSetupPhase : uint8_t { Idle, Starting, Settling };
enum class HotspotSetupResult : uint8_t { Waiting, Ready, Failed };
static HotspotSetupPhase hotspotSetupPhase = HotspotSetupPhase::Idle;
static bool hotspotSetupForPendingProfile = false;
static bool hotspotDhcpApplied = false, hotspotDhcpAppliedWithDns = false;
static uint32_t hotspotSettleSinceMs = 0, hotspotSetupStopCount = 0;
static IPAddress hotspotDns;
static const char *hotspotProfileChange = "unchanged";
struct HotspotRadioEvents {
  uint32_t starts = 0, stops = 0, clientJoins = 0, clientDisconnects = 0, leasesIssued = 0, lastLeaseMs = 0;
  uint32_t lastStartMs = 0, lastStopMs = 0, lastClientJoinMs = 0, lastClientDisconnectMs = 0;
  uint16_t lastClientDisconnectCode = 0;
};
static HotspotRadioEvents hotspotRadioEvents;
static portMUX_TYPE hotspotRadioEventsMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t hotspotConfiguredAtStopCount = UINT32_MAX;
static const char *hotspotSetupStage = nullptr, *hotspotLastSetupFailure = nullptr;
static bool stationModeNeedsConnection = false;
static uint32_t nextHotspotDhcpAttemptMs = 0;
struct PendingNetworkEvent { arduino_event_id_t id; uint16_t reason; uint32_t dns[2]; }; // Capture the resolver addresses when Wi-Fi receives its lease.
static uint32_t stationLeaseDns[2]{}; // Restore the station lease's resolvers when Wi-Fi takes over from Ethernet.
static constexpr size_t NETWORK_EVENT_CAPACITY = 16;
static StaticQueue_t networkEventQueueState;
static uint8_t networkEventStorage[NETWORK_EVENT_CAPACITY * sizeof(PendingNetworkEvent)];
static QueueHandle_t networkEventQueue = nullptr;
static uint32_t networkEventsDropped = 0;
static constexpr int WIRED_PROBE_BYTES = 64 * 1024;
static constexpr uint32_t WIRED_PROBE_READ_BUDGET_MS = 12000;
static constexpr uint32_t WIRED_MEDIA_BYTES = 375229;
static constexpr uint8_t WIRED_MEDIA_SHA256[32] = {
  0xa3, 0x91, 0x51, 0x7d, 0xc3, 0x96, 0x2a, 0xea, 0x18, 0x16, 0x9a, 0x1d, 0xa0, 0xdc, 0x2c, 0x21,
  0x14, 0xde, 0xc2, 0xe0, 0x48, 0x58, 0xea, 0xef, 0x33, 0x89, 0x2d, 0x0a, 0x70, 0x45, 0x2e, 0x0d
};
struct WiredProbeResult {
  const char *state = "idle";
  esp_err_t error = ESP_OK;
  int httpStatus = 0, socketError = 0;
  uint32_t targetBytes = WIRED_PROBE_BYTES, headerMs = 0, longestBodyGapMs = 0;
  uint32_t startedMs = 0, elapsedMs = 0, bodyMs = 0, bytes = 0, stackFreeBytes = 0;
  char peerIpv4[16] = {};
  bool running = false, googleMedia = false, station = false; // Identify the chosen interface while preserving the existing result fields.
};
static WiredProbeResult wiredProbe;
static portMUX_TYPE wiredProbeMux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t wiredProbeWorker = nullptr;
static HotspotRadioEvents readHotspotRadioEvents();
static HotspotRadioEvents readHotspotRadioEvents() {
  portENTER_CRITICAL(&hotspotRadioEventsMux);
  const HotspotRadioEvents events = hotspotRadioEvents;
  portEXIT_CRITICAL(&hotspotRadioEventsMux);
  return events;
}
static uint8_t wifiFailureStreak = 0;
static constexpr std::array<uint32_t, 4> WIFI_RETRY_BACKOFF_MS = {5000, 10000, 20000, 30000};

#include "DeviceRegistry.h" // Configured identities, channel ownership, peer validation and equipment lifecycle.
static bool verifyMicroSdFileAccess() { // Prove the mounted card can write and read before publishing it as active storage.
  char token[48]{}, readback[48]{}, path[80]{}; alignas(4) char transfer[48]{}; // Keep probe data bounded and use one aligned internal transfer buffer.
  if (!esp_ptr_internal(transfer) || !esp_ptr_dma_capable(transfer)) return false; // Never send an unsuitable stack buffer to the SD driver.
  int descriptor = -1; uint32_t nonce = 0; // Own no file until an exclusive creation succeeds.
  for (unsigned attempt = 0; attempt < 4; ++attempt) { // Bound retries when a random temporary name already exists.
    nonce = esp_random(); const int length = snprintf(path, sizeof(path), "/sdcard/solstice-card-probe-%08lx.tmp", static_cast<unsigned long>(nonce)); // Name this attempt without touching the historical fixed probe file.
    if (length <= 0 || static_cast<size_t>(length) >= sizeof(path)) return false; // Reject a truncated probe path.
    descriptor = ::open(path, O_WRONLY | O_CREAT | O_EXCL, 0600); if (descriptor >= 0) break; if (errno != EEXIST) return false; // Never overwrite a pre-existing file or retry a real storage error.
  }
  if (descriptor < 0) return false; // Do not inspect or delete any collision file.
  const int length = snprintf(token, sizeof(token), "solstice-%08lx-%lu", static_cast<unsigned long>(nonce), static_cast<unsigned long>(millis())); // Bind readback to this exact probe attempt.
  bool ok = length > 0 && static_cast<size_t>(length) + 1U <= sizeof(readback); size_t sent = 0; // Refuse an invalid token before writing.
  while (ok && sent < static_cast<size_t>(length)) { const size_t remaining = static_cast<size_t>(length) - sent; memcpy(transfer, token + sent, remaining); const ssize_t count = ::write(descriptor, transfer, remaining); if (count < 0 && errno == EINTR) continue; if (count <= 0) { ok = false; break; } sent += static_cast<size_t>(count); } // Handle interrupted and short writes from an aligned buffer without accepting incomplete contents.
  if (ok && ::fsync(descriptor) != 0) ok = false; if (::close(descriptor) != 0) ok = false; // Check synchronization and release the write descriptor even after a failure.
  descriptor = ok ? ::open(path, O_RDONLY) : -1; if (ok && descriptor < 0) ok = false; // Reopen only this newly created probe for readback.
  size_t received = 0; while (ok && received < static_cast<size_t>(length) + 1U) { const ssize_t count = ::read(descriptor, transfer, static_cast<size_t>(length) + 1U - received); if (count < 0 && errno == EINTR) continue; if (count < 0) { ok = false; break; } if (!count) break; memcpy(readback + received, transfer, static_cast<size_t>(count)); received += static_cast<size_t>(count); } // Detect incomplete or extra data while handling short reads into an aligned buffer.
  if (descriptor >= 0 && ::close(descriptor) != 0) ok = false; // Treat an unreadable or uncloseable probe as unavailable storage.
  const bool matches = ok && received == static_cast<size_t>(length) && !memcmp(token, readback, static_cast<size_t>(length)); // Require exact synchronized bytes without claiming card durability beyond this test.
  if (::unlink(path) != 0) logEvent("warning", "storage", String("Could not remove temporary card test file: ") + (path + 8)); // Identify only the owned root file when cleanup fails.
  return matches; // Publish a mounted card only after a complete checked write and readback.
}


struct BatteryBankReading { // Capture exactly one enabled whole-bank instrument under the existing state lock.
  const ModularDeviceRecord *device=nullptr; // A removed or unknown selection has no device.
  bool voltageOnly=false; // Suppress all unsupported observations when only voltage was selected.
  float volts=NAN,amps=NAN,watts=NAN,soc=NAN; // A missing input is never a zero reading.
  uint32_t voltsMs=0, ampsMs=0; // Qualification advances on monitor samples rather than control loop calls.
  bool usableSoc() const {return isfinite(volts) && volts>0 && isfinite(soc) && !voltageOnly;} // Percentage control requires a fresh whole-bank monitor.
  bool canDischarge() const {return usableSoc() && packsPermit(false);} // Keep every configured pack's discharge protection in the decision.
  bool canCharge() const {return usableSoc() && isfinite(amps) && packsPermit(true);} // A branch meter or voltage-only installation cannot supply missing net current.
  static bool packsPermit(bool charge) { // The monitor choice must never override a BMS protection.
    for (const auto &item:modularDevices) { // Every enabled BMS retains its independent vote.
      if (!item.used || !item.enabled || item.family!=ModularDeviceFamily::JBD_BATTERY) continue; // A bank shunt does not require a communicating BMS.
      const auto *pack=jbdReadingFor(item.id); // Resolve the current session including its configured radio address.
      if (!pack || !(charge?pack->chargeAllowed():pack->dischargeAllowed())) return false; // Missing or stale pack status cannot authorize a start.
      if (item.jbdHardwareId[0] && (!pack->hardwareIdKnown || !pack->hardwareIdLive || strcmp(item.jbdHardwareId,pack->hardwareId))) return false; // Preserve any required identity check across selection changes.
    } // End independent pack protection.
    return true; // With no paired BMS the caller still needs actual bank measurements.
  } // End pack permission.
  float protectedVolts() const { // Use the highest fresh protected voltage for stopping, without changing displayed measurements.
    if (!isfinite(volts) || volts<=0) return NAN; // Never replace a missing selection with another instrument.
    float high=volts; // Begin with the bank monitor.
    for (const auto &item:modularDevices) { // Include every enabled pack in the voltage ceiling.
      if (!item.used || !item.enabled || item.family!=ModularDeviceFamily::JBD_BATTERY) continue; // Skip unrelated equipment.
      const auto *pack=jbdReadingFor(item.id); // Resolve the current configured session only.
      const char *required=!strcmp(item.id,"jbd")?controllerConfig.jbdHardwareId:item.jbdHardwareId; // Keep the original identity pin for the existing installation.
      if (!pack || !pack->jbdFresh() || !pack->hardwareIdKnown || !pack->hardwareIdLive || (required[0] && strcmp(required,pack->hardwareId)) || (!required[0] && !strcmp(item.id,"jbd") && controllerConfig.chargeVoltage.enabled)) return NAN; // Do not treat a reconnect as a verified voltage.
      const float v=currentValue(pack->jbdVoltageV); if (!isfinite(v) || v<=0) return NAN; // Invalid data restarts recovery.
      high=max(high,v); // A lower bank shunt reading cannot mask a higher pack reading.
    } // End pack ceiling scan.
    return high; // Recovery requires every contributing voltage to have fallen.
  } // End protected voltage.
  float compensationC(float coefficient) const { // Only known cell probes may provide input to charge compensation.
    float temperature=NAN; // Do not infer a battery temperature from the camper or the charger.
    for (const auto &item:modularDevices) { // The most restrictive compensated voltage wins across the bank.
      if (!item.used || !item.enabled || item.family!=ModularDeviceFamily::JBD_BATTERY) continue; // Shunt-only banks may run an uncompensated profile.
      const auto *pack=jbdReadingFor(item.id); // Get fresh temperatures for the actual pack.
      if (!pack || !pack->temperaturesFresh() || !pack->hardwareIdLive || !pack->heaterProtocolSupported || pack->softwareVersion!=98 || pack->temperatureCount!=3) return NAN; // This installation's two cell probes have a known layout.
      for (unsigned i=1;i<3;++i) { // Exclude the first, board-side probe.
        const float c=pack->temperaturesC[i]; if (!isfinite(c)) return NAN; // A missing probe disables adjustment.
        if (!isfinite(temperature) || (coefficient<0 ? c>temperature : c<temperature)) temperature=c; // Never raise a target past another pack's adjusted limit.
      } // End probe selection.
    } // End thermal input scan.
    return temperature; // A missing value remains missing.
  } // End bank temperature.
  static float currentValue(const TimedValue &sample) { // Keep each instrument's own measurement timestamp.
    return sample.fresh(BATTERY_STALE_MS) && isfinite(sample.value)?sample.value:NAN; // Ignore disconnected or expired measurements.
  } // End the shared freshness check.
  static const ModularDeviceRecord *source(const char *id) { // Selection stays stable through disconnects and never follows the last packet received.
    const bool selectAutomatically=!strcmp(id,"auto") || !strcmp(id,"voltage_only"); // Prefer configured JBD measurements on installations predating selection.
    const ModularDeviceRecord *bank=nullptr; // Remember only a genuine whole-bank shunt.
    const ModularDeviceRecord *onlyPack=nullptr; unsigned packs=0; // A single independent pack is usable without a legacy ID.
    for (const auto &item:modularDevices) { // Resolve physical instances rather than fixed installation names.
      if (!item.used || !item.enabled || (!selectAutomatically && strcmp(item.id,id))) continue; // Preserve an explicit choice when another unit is available.
      if (item.family==ModularDeviceFamily::JBD_BATTERY && (!selectAutomatically || !strcmp(item.id,"jbd"))) return &item; // Resolve the named pack directly and keep automatic selection on the house pack.
      if (item.family==ModularDeviceFamily::JBD_BATTERY) {onlyPack=&item;++packs;} // Never silently pick one of several unnamed candidates.
      if (!bank && item.family==ModularDeviceFamily::VICTRON_SMARTSHUNT && !strcmp(item.role,"Battery bank")) bank=&item; // Never promote a branch to a bank.
    } // A removed meter cannot silently hand measurements to an unrelated unit.
    return bank?bank:(packs==1?onlyPack:nullptr); // Prefer a bank shunt to an ambiguous set of additional packs.
  } // End bank lookup.
  static BatteryBankReading read() { // Keep the raw JBD protection stream independent of monitoring.
    BatteryBankReading bank; bank.device=source(controllerConfig.batteryMonitorId); // Select once for all four quantities.
    bank.voltageOnly=!strcmp(controllerConfig.batteryMonitorId,"voltage_only"); // A voltage reading alone cannot establish charge level.
    if (!bank.device) return bank; // An empty installation reports no fabricated readings.
    if (bank.device->family==ModularDeviceFamily::JBD_BATTERY) { // Read only this session's measurements.
      const auto *selected=jbdReadingFor(bank.device->id); // The selected BMS can differ from the house automation pack.
      if (!selected || !selected->jbdFresh()) return bank; // Suppress stale values even while a new connection is being established.
      bank.volts=currentValue(selected->jbdVoltageV); // Voltage remains available for a limited monitor.
      bank.voltsMs=selected->jbdVoltageV.sampleMs; bank.ampsMs=selected->jbdCurrentA.sampleMs; // Date the actual pack readings.
      if (!bank.voltageOnly) { // Preserve independently measured power and current.
        bank.soc=currentValue(selected->jbdSocPct); bank.amps=currentValue(selected->jbdCurrentA); bank.watts=currentValue(selected->jbdPowerW); // A bank total never includes branch currents a second time.
      } // Do not infer state of charge from voltage.
    } else if (const auto *meter=configuredShuntMeter(bank.device->id)) { // Use the matched bank shunt, never the inverter draw.
      bank.volts=currentValue(meter->voltageSenseV); // Voltage can be present independently of a current.
      bank.voltsMs=meter->voltageSenseV.sampleMs; bank.ampsMs=meter->currentA.sampleMs; // Date the actual shunt readings.
      if (!bank.voltageOnly) { // The rated current is metadata, not a scale factor.
        bank.amps=currentValue(meter->currentA); bank.soc=currentValue(meter->socPct); // Orientation was applied once at decode time.
        if (isfinite(bank.volts) && isfinite(bank.amps)) bank.watts=bank.volts*bank.amps; // Preserve discharge as negative.
      } // Never reuse a previous battery's remaining capacity.
    } // The selected instrument alone can publish these measurements.
    if (bank.soc<0 || bank.soc>100) bank.soc=NAN; // Preserve unavailable sentinel values as unknown.
    return bank; // The device reference is consumed synchronously under the state lock.
  } // End bank reading.
}; // Measurement routing never grants charger or inverter permission.
static bool mountMicroSd(bool formatIfMountFails) { // Mount the commissioned one-bit TF socket without touching the isolated inputs.
  if (!sdPinsConfigured) { // Configure the SDMMC matrix only before the first begin call.
    if (!SD_MMC.setPins(PinMap::SD_MMC_CLK, PinMap::SD_MMC_CMD, PinMap::SD_MMC_D0)) { // Require the board-specific pin setup before opening the card.
      logEvent("error", "storage", "microSD pin setup failed on documented SDMMC pins"); // Preserve the exact hardware-map failure.
      return false; // Keep the controller running without claiming storage is ready.
    }
    sdPinsConfigured = true; // Keep later card retries from calling setPins after SDMMC owns the bus.
  }
  const bool mounted = SD_MMC.begin("/sdcard", true, formatIfMountFails, 40000, 5); // SDMMC takes kHz: request the owner's 40 MHz clock.
  if (formatIfMountFails) sdFormatAttempted = true; // Prevent repeated formatting on later retry passes.
  if (!mounted) return false; // Keep an unmounted card unavailable.
  if (cardMaintenanceBlocksWrites()) return true; // Do not create and delete a probe file while the owner is backing up or restoring this card.
  if (!verifyMicroSdFileAccess()) { // Require a real write/read result before accepting the mount.
    Serial.println("[error] [storage] microSD mount reported ready but file write/read verification failed"); // Preserve the measured failure in the serial record.
    SD_MMC.end(); // Release the failed card session before the next bounded retry.
    return false; // Keep the API and policy from treating an unusable card as active.
  }
  return true; // Report only a mounted card that passed write/read verification.
}

static bool settingsRecoveryFilesystemOnline = false; // Keep recovery availability separate from the removable card mount.
static std::atomic<bool> settingsRecoveryFilesystemQuarantined{false}; // Refuse further internal filesystem access after an ambiguous recovery write, sync, close or rename failure.
static bool settingsStorageBootstrapOpen = true; // Keep first-use storage initialization restricted to the startup phase.
static bool settingsStoragePreparationStarted = false; // Prevent repeated early mounts or repeated formatting attempts within one boot.
void sealSettingsStorageBootstrap() { settingsStorageBootstrapOpen = false; } // Close the one-use initialization gate before configuration begins.
static bool blankSettingsRecoveryPartition(const esp_partition_t *partition) { // Prove that the entire existing recovery partition contains no retained data.
  if (!settingsStorageBootstrapOpen || configurationLoadCompleted) return false; // Never scan or initialize recovery after configuration and controls have started.
  if (!partition || !partition->size || partition->encrypted) return false; // Refuse unknown, empty or encrypted partition layouts.
  alignas(4) uint8_t bytes[512]; // Keep flash-read staging bounded on the internal startup stack.
  for (size_t offset = 0; offset < partition->size; offset += sizeof(bytes)) { // Check the complete partition, not just its filesystem header.
    const size_t remaining = partition->size - offset, count = remaining < sizeof(bytes) ? remaining : sizeof(bytes); // Bound the last read within the partition.
    if (esp_partition_read(partition, offset, bytes, count) != ESP_OK) return false; // Preserve the partition if any flash read fails.
    for (size_t index = 0; index < count; ++index) if (bytes[index] != 0xff) return false; // A single programmed byte forbids automatic initialization.
    if ((offset & 0xffffU) == 0) delay(1); // Yield periodically during the first-use scan.
  }
  return true; // Only a completely erased partition is eligible for first-use initialization.
}
void prepareSettingsStorage() { // Prepare both existing filesystems before settings and controls are initialized.
  if (!settingsStorageBootstrapOpen || settingsStoragePreparationStarted) return; // Refuse late or repeated initialization without touching either filesystem.
  settingsStoragePreparationStarted = true; // Make this boot's early preparation a single bounded attempt.
  settingsRecoveryFilesystemOnline = LittleFS.begin(false); // Never format the private recovery filesystem on a mount failure.
  const esp_partition_t *recovery = settingsRecoveryFilesystemOnline ? nullptr : esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs"); // Identify the exact existing recovery partition when mount is unavailable.
  if (!settingsRecoveryFilesystemOnline && blankSettingsRecoveryPartition(recovery)) settingsRecoveryFilesystemOnline = esp_littlefs_format_partition(recovery) == ESP_OK && LittleFS.begin(false); // Initialize only the verified blank partition, then require a successful mount.
  sdCardOnline = mountMicroSd(false); // Mount the commissioned card without destructive automatic formatting.
  sdCardBytes = sdCardOnline ? SD_MMC.cardSize() : 0; // Cache physical capacity only after a successful mount.
}

bool remountMicroSdAfterMaintenance() { // Reopen the card through the existing Waveshare pin map after FatFs reformats its volume.
  SD_MMC.end(); // Release the old VFS mount before registering the newly-created FAT volume.
  sdCardOnline = false; sdCardBytes = 0; // Clear the old capacity before remounting.
  const bool mounted = mountMicroSd(false); // Preserve the one-bit SDMMC clock, pin map, and no-auto-format recovery policy.
  sdCardOnline = mounted;
  if (mounted) sdCardBytes = SD_MMC.cardSize(); // Publish the verified replacement volume capacity.
  else nextSdRetryMs = millis() + SD_RETRY_MS;
  return mounted;
}

#include "NetworkRecovery.h" // Network events, hostname recovery and saved radio trial state.
#include "SettingsStore.h" // Startup migration, persisted operator choices and save results.
#include "NetworkProfiles.h" // Ethernet validation, link probes, hotspot and routing profiles.
struct WiredChargerRecovery { // Recover a wedged Ethernet path without rebooting the controller.
  uint32_t failedSince = 0, lastAttempt = 0, lastHttp = 0; // All three timestamps belong to the network task.
  bool eligible(uint32_t now, bool permitted, bool gatewayFailed, unsigned established, unsigned responsive) { // Require independent evidence from the gateway and wired equipment.
    if (!permitted || !gatewayFailed || established < 2 || responsive || (lastHttp && now - lastHttp < 60000U)) { failedSince = 0; return false; } // A live client or a single failing charger rules out a general outage.
    if (!failedSince) { failedSince = now; return false; } // Start measuring only after both devices have stopped answering.
    if (now - failedSince < 60000U || (lastAttempt && now - lastAttempt < 300000U)) return false; // Resist brief outages and repeated cycling while an external switch is down.
    lastAttempt = now; failedSince = 0; return true; // Each recovery requires a new sustained failure.
  } // End the monotonic eligibility check.
}; // Pending commands, identities and saved network profiles remain untouched.
static WiredChargerRecovery wiredChargerRecovery; // One owner, the existing network worker.
static std::atomic<uint32_t> wiredRecoveryAttempts{0}, wiredRecoveryErrors{0}, wiredRecoveryLastMs{0}; // Publish bounded counters for the monitoring page.
static void serviceWiredChargerRecovery(bool browserUploading) { // Never run blocking driver transitions on the control task.
  static uint32_t lastCheck = 0; // Inspect at most once a second.
  static bool needsStart = false; // A failed start retries independently of link state.
  static EthernetProfile restore; // Copy the saved address only for an authorized driver restart.
  const uint32_t now = millis(); // Keep all tests on one monotonic sample.
  if (now - lastCheck < 1000U || !stateMutex) return; // A busy control task always wins.
  lastCheck = now; // Avoid repeatedly taking the state lock on a healthy route.
  if (xSemaphoreTakeRecursive(stateMutex, 0) != pdTRUE) return; // Never wait for the control task.
  const bool permitted = ethernetStarted && !browserUploading && !otaDiagnostics.updateActive && // Never disturb a firmware transfer.
      !ethernetConfigurationChangePending() && !wifiConfigurationChangePending() && !hotspotConfigurationChangePending() && !settingsNetworkSavePending(); // Do not race an edit.
  const bool failed = ethernetOnline && ethernetGatewayProbeAddress && !ethernetGatewayReachable && ethernetGatewayFailures >= ETHERNET_GATEWAY_HYSTERESIS; // A link LED alone does not establish a working route.
  unsigned established = 0, responsive = 0; // Require multiple independently established wired chargers.
  if (permitted && failed) for (const auto &state : controllers) { // No per-device work on the healthy path.
    const auto *record = findModularDevice(state.id); // Consult current transport ownership.
    if (!record || !record->enabled || record->transport != ModularDeviceTransport::ETHERNET || !state.enabled || !state.lastResponseMs) continue; // Ignore unrelated radios and uncommissioned devices.
    ++established; // Only peers seen on this boot can demonstrate a shared loss.
    if (now - state.lastResponseMs <= CONTROLLER_STALE_MS) ++responsive; // A single valid peer precludes recovery.
  } // End the bounded pass over installed devices.
  const bool restart = !needsStart && wiredChargerRecovery.eligible(now, permitted, failed, established, responsive); // Run the evidence check only when not restoring a stopped driver.
  if (restart) restore = savedEthernetProfile; // Use the configured profile including DHCP if selected.
  xSemaphoreGiveRecursive(stateMutex); // Release control before the Ethernet driver can wait for its state machine.
  if (!permitted || (!restart && !needsStart)) return; // No work on a healthy network.
  const esp_eth_handle_t driver = ETH.handle(); // Retain the commissioned instance and pin mapping.
  if (!driver) { ++wiredRecoveryErrors; return; } // No valid driver remains to service.
  if (restart) { // Never tear down the netif or restart the ESP32.
    ++wiredRecoveryAttempts; wiredRecoveryLastMs.store(now); // Distinguish attempted recovery from a responding charger.
    const esp_err_t result = esp_eth_stop(driver); // Stop only the stalled W5500 driver.
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) { ++wiredRecoveryErrors; return; } // Leave a running driver alone after an unexpected stop error.
    needsStart = true; // A stopped interface must not depend on a new link event for its restart.
  } // Finish the one-time stop operation.
  const esp_err_t start = esp_eth_start(driver); // Restart polling and the existing Ethernet event path.
  if (start != ESP_OK && start != ESP_ERR_INVALID_STATE) { ++wiredRecoveryErrors; return; } // Retry a failed start even when the link bit is now clear.
  needsStart = false; // Successful driver start is still separate from network recovery.
  if (ethernetAddressBits(restore.ip) && !ETH.config(restore.ip, restore.gateway, restore.subnet, restore.dns)) ++wiredRecoveryErrors; // Restore only the prior static profile.
} // Charger freshness and gateway success independently confirm recovery.

void beginBoardAndNetwork() {
  networkEventQueue = xQueueCreateStatic(NETWORK_EVENT_CAPACITY, sizeof(PendingNetworkEvent), networkEventStorage, &networkEventQueueState);
  Network.onEvent(networkEvent);
  SPI.begin(PinMap::W5500_SCLK, PinMap::W5500_MISO, PinMap::W5500_MOSI); // Start the W5500 SPI bus on the Waveshare fixed pins.
  ethernetStarted = ETH.begin(ETH_PHY_W5500, 1, PinMap::W5500_CS, PinMap::W5500_INT, PinMap::W5500_RST, SPI); // Start the onboard W5500 without waiting for link or DHCP.
  if (!ethernetStarted) logEvent("warning", "ethernet", "W5500 initialization failed; Wi-Fi remains available"); // Keep unrelated services alive when the wired path is absent.
  if (!settingsStartupRecoveryHold && !settingsHasUnifiedGeneration() && preferences.begin(SETTINGS_NAMESPACE, true)) { // In recovery use the verified card address, or wired DHCP if the card supplied none.
    const String profile = preferences.getString(ETHERNET_PROFILE_KEY, "");
    const String legacyAddress = preferences.getString("eth_local_ip", "");
    preferences.end();
    EthernetProfile loaded;
    if (parseEthernetProfile(profile, loaded) || (legacyAddress.length() &&
        parseEthernetProfile(String("manual,") + legacyAddress + ",255.255.255.0,0.0.0.0,0.0.0.0", loaded))) savedEthernetProfile = loaded;
  }
  if (ethernetStarted && ethernetAddressBits(savedEthernetProfile.ip) && !applyEthernetProfile(savedEthernetProfile)) { ethernetProfileChange = "restore-failed"; logEvent("warning", "ethernet", "Unable to apply the saved wired address at startup"); } // Apply the selected saved profile regardless of its legacy or unified source.
  if (!sdCardOnline) sdCardOnline = mountMicroSd(false); // Reuse an already verified early settings mount; never format on mount failure.
  if (sdCardOnline) {
    sdCardBytes = SD_MMC.cardSize(); // Cache physical size on successful mount.
    logEvent("info", "storage", "microSD mounted on Waveshare SDMMC pins");
  } else {
    nextSdRetryMs = millis() + SD_RETRY_MS;
    logEvent("warning", "storage", "microSD unavailable; LittleFS fallback may be used");
  }
  WiFi.persistent(false); // Saved profiles live in the Solstice Preferences namespace.
  WiFi.setHostname(SOLSTICE_HOSTNAME);
  WiFi.setAutoReconnect(false); // The application owns bounded station retries.
  nextWifiRetryMs = firstStationAttempt(millis(), ethernetStarted, settingsStartupRecoveryHold); // Let the W5500 establish its route without bringing up a second radio stack.
  // The network service starts the saved radio mode after the wired link is sampled.
  sntp_set_time_sync_notification_cb([](struct timeval *) { networkTimePending.store(true, std::memory_order_release); }); // Leave clock publication and I2C work to the control task.
  configTime(0, 0, "pool.ntp.org", "time.nist.gov"); // Config time.
}

static std::atomic<bool> otaListenerReady{false}; // The network task may enter the SDK only after the controller starts the listener.
static std::atomic<bool> otaRestartRequested{false}; // Hand completed images from the update worker to the control task.

void beginOtaUpdates() { // Configure both network paths before the web worker starts.
  ArduinoOTA.setHostname(SOLSTICE_HOSTNAME); // Advertise the same stable identity used by the normal web path.
  ArduinoOTA.setRebootOnSuccess(false); // The control task checkpoints energy immediately before reboot.
  ArduinoOTA.onStart([]() { // Publish the start without locking out controls during the transfer.
    if (stateMutex) xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); // Serialize only this short state update.
    markCommissioningAction("ota-start"); // Identify the active transport in the event stream.
    otaDiagnostics.updateActive = true; // Protect the updater and its network connection from concurrent changes.
    otaDiagnostics.progressPercent = 0; // Begin a new progress sequence.
    otaDiagnostics.lastError = 0; // Clear the preceding transport error.
    strlcpy(otaDiagnostics.state, "receiving", sizeof(otaDiagnostics.state)); // Report the current stage.
    logEvent("info", "ota", "OTA transfer started"); // Record the session independently of relay state.
    if (stateMutex) xSemaphoreGiveRecursive(stateMutex); // Return immediately to normal sampling.
  }); // End the start callback.
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) { // Limit diagnostics to ten-percent increments.
    static uint8_t lastReported = 0; // Only the web worker invokes this callback.
    const uint8_t percent = total ? static_cast<uint8_t>((static_cast<uint64_t>(progress) * 100ULL) / total) : 0; // Protect the multiplication from overflow.
    if (!progress || percent < lastReported) lastReported = 0; // Reset when a new transfer begins.
    if (percent < lastReported + 10 && percent != 100) return; // Leave the controller mutex free between reports.
    if (stateMutex) xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); // Publish a coherent percentage and log entry.
    otaDiagnostics.progressPercent = lastReported = percent; // Store the latest reported progress.
    logEvent("info", "ota", String("OTA transfer ") + percent + "%"); // Keep the regular health stream current.
    if (stateMutex) xSemaphoreGiveRecursive(stateMutex); // No network wait owns controller state.
  }); // End the progress callback.
  ArduinoOTA.onEnd([]() { // The SDK has validated the complete inactive image.
    if (stateMutex) xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); // Synchronize with the next control pass.
    markCommissioningAction("ota-verified-rebooting"); // Keep verification distinct from boot confirmation.
    otaDiagnostics.progressPercent = 100; // The full image is now accepted.
    strlcpy(otaDiagnostics.state, "verified-rebooting", sizeof(otaDiagnostics.state)); // Retain the final state until reboot.
    logEvent("info", "ota", "OTA image accepted; rebooting into alternate slot"); // Record the planned restart.
    otaRestartRequested.store(true, std::memory_order_release); // Only successful completion requests a restart.
    if (stateMutex) xSemaphoreGiveRecursive(stateMutex); // The control task now owns the restart.
  }); // End the verified-image callback.
  ArduinoOTA.onError([](ota_error_t error) { // Keep a failed download separate from equipment faults.
    if (stateMutex) xSemaphoreTakeRecursive(stateMutex, portMAX_DELAY); // Publish the failed session atomically.
    markCommissioningAction("ota-failed", static_cast<int32_t>(error)); // Record the actual SDK failure.
    otaDiagnostics.updateActive = false; // Restore normal network configuration access.
    otaDiagnostics.lastError = static_cast<uint8_t>(error); // Keep the code for diagnostics.
    strlcpy(otaDiagnostics.state, "failed", sizeof(otaDiagnostics.state)); // Leave the running image in service.
    logEvent("error", "ota", String("OTA failed with error ") + static_cast<unsigned int>(error)); // Keep the diagnostic actionable.
    if (stateMutex) xSemaphoreGiveRecursive(stateMutex); // Resume ordinary service.
  }); // End the error callback.
} // End OTA callback setup.

void serviceOtaTransport() { // Run the blocking SDK receiver on the same worker as HTTP writes, outside the control mutex.
  if (otaListenerReady.load(std::memory_order_acquire)) ArduinoOTA.handle(); // An SDK upload can take minutes while the controller continues sampling.
} // End the web worker's transport pass.

void serviceOtaUpdates() { // Own listener lifecycle, HTTP inactivity and planned restart on the control task.
  if (otaRestartRequested.load(std::memory_order_acquire)) { if (checkpointEnergyBeforeRestart()) ESP.restart(); return; } // Keep serving control while the verified image waits for pending log writes.
  if (serviceBrowserFirmwareUpdate()) return; // HTTP has sole use of the inactive slot while it is receiving.
  static bool listenerStarted = false; // Bind the listener only once.
  const bool changing = wifiProfileTrial || ethernetConfigurationChangePending() || hotspotConfigurationChangePending(); // Leave an active network trial alone.
  if (changing || (!wifiOnline && !ethernetOnline)) { // Wait for a stable network before taking the next upload.
    otaListenerReady.store(false, std::memory_order_release); // Keep the worker out of an unavailable listener.
    otaDiagnostics.serviceOnline = false; // Report the connection state independently of transfer control.
    if (!otaDiagnostics.updateActive) strlcpy(otaDiagnostics.state, "waiting-network", sizeof(otaDiagnostics.state)); // Preserve active transfer diagnostics.
    return; // Try again on the next normal pass.
  } // End network readiness handling.
  if (!listenerStarted) { // Do not reinitialize the listener on every reconnect.
    ArduinoOTA.begin(); // Finish setup before allowing the worker to poll.
    listenerStarted = true; // Remember the bound transport.
    strlcpy(otaDiagnostics.state, "ready", sizeof(otaDiagnostics.state)); // Mark the updater ready.
    logEvent("info", "ota", "OTA service ready at solstice.local"); // Retain the commissioning event.
  } // End initial listener setup.
  otaDiagnostics.serviceOnline = true; // Keep diagnostics consistent across reconnects.
  otaListenerReady.store(true, std::memory_order_release); // Publish initialization to the network worker.
} // End OTA control service.

static void serviceWifiProfileTrial() {
  if (wifiProfileTrial && wifiProfileTrialStartedMs) {
    const bool receivedNewAddress = static_cast<int32_t>(wifiDiagnostics.lastGotIpMs - wifiProfileTrialStartedMs) >= 0;
    if (wifiOnline && receivedNewAddress && WiFi.SSID() == controllerConfig.wifiSsid &&
        millis() - wifiDiagnostics.lastGotIpMs >= 3000 && clearWifiProfileTrialJournal()) {
      wifiProfileTrial = false;
      strlcpy(wifiDiagnostics.profileChange, "connected", sizeof(wifiDiagnostics.profileChange));
      logEvent("info", "wifi", "New Wi-Fi profile connected; saved configuration confirmed");
    } else if (millis() - wifiProfileTrialStartedMs >= WIFI_PROFILE_TRIAL_MS) {
      restoreWifiConfigurationAfterSaveFailure();
      logEvent("warning", "wifi", "New Wi-Fi profile did not connect; restoring the previous saved network");
      WiFi.disconnect(false, false); wifiOnline = false; wifiFailureStreak = 0;
      startWifiAttempt("previous-profile recovery");
    }
  }
}

static void serviceWifiStation(uint32_t now) { // Run the saved station only for recovery or a network change.
  if (ethernetStationIdle && !savedHotspot.enabled) { // Keep the saved station profile while the proven wired route owns normal traffic.
    wifiOnline = false; // Do not expose a stopped station as current route evidence.
    return; // Leave credentials and retry state untouched for automatic wired-loss recovery.
  }
  if (wifiStationPaused() || (WiFi.getMode() & WIFI_MODE_AP)) {
    wifiOnline = false;
    return;
  }
  if (!(WiFi.getMode() & WIFI_MODE_STA)) {
    if (!controllerConfig.wifiSsid[0] && !wifiProfileTrial && !wifiConfigurationApplyMs) return; // An empty station profile cannot recover access, so leave the radio available for Bluetooth.
    if (nextWifiRetryMs && static_cast<int32_t>(now - nextWifiRetryMs) < 0 && !wifiProfileTrial && !wifiConfigurationApplyMs) return; // Respect the first wired attempt and later retry deadlines without delaying a requested profile change.
    if (!WiFi.enableSTA(true)) {
      nextWifiRetryMs = now + wifiRetryDelayMs();
      return;
    }
    stationModeNeedsConnection = true;
  }
  if (stationModeNeedsConnection) {
    stationModeNeedsConnection = false;
    WiFi.setSleep(false);
    wifiFailureStreak = 0;
    if (controllerConfig.wifiSsid[0]) startWifiAttempt("station mode");
  }
  if (wifiConfigurationApplyMs && static_cast<int32_t>(millis() - wifiConfigurationApplyMs) >= 0) {
    wifiConfigurationApplyMs = 0; wifiOnline = false; wifiFailureStreak = 0;
    wifiProfileTrialStartedMs = millis();
    strlcpy(wifiDiagnostics.profileChange, "connecting", sizeof(wifiDiagnostics.profileChange));
    WiFi.disconnect(false, false); // Disconnect the station without erasing the saved Solstice Preferences record.
    startWifiAttempt("saved configuration");
  }
  wifiOnline = WiFi.status() == WL_CONNECTED && WiFi.STA.hasIP();
  serviceWifiProfileTrial();
  if (!wifiOnline && controllerConfig.wifiSsid[0] && nextWifiRetryMs &&
      static_cast<int32_t>(millis() - nextWifiRetryMs) >= 0) startWifiAttempt("bounded retry");
}

static bool wiredRouteCurrent(uint32_t now) { // Share the existing DNS and probe deadlines instead of adding a new polling timer.
  return ethernetStationIdle && ethernetGatewayReachable && !wifiOnline && !hotspotOnline && // Only a proven wired route with the radio idle qualifies.
      ethernetGatewayProbeSocket < 0 && static_cast<int32_t>(now - nextEthernetGatewayProbeMs) < 0 && // Always service an outstanding socket and honor its timeout.
      nextHotspotUplinkCheckMs && static_cast<int32_t>(now - nextHotspotUplinkCheckMs) < 0 && // Refresh the selected interface at least once per DNS maintenance interval.
      !settingsStartupRecoveryHold && settingsHasUnifiedGeneration() && !settingsNetworkSavePending() && // Keep startup, recovery, and legacy card service on their ordinary path.
      ethernetGatewayProbeAllowed(ethernetGatewayProbeAddress); // Reject every network trial, firmware update and role change.
}

void serviceBoardAndNetwork() {
  bool networkChanged = false; // A new event or a dropped event requires fresh interface readings.
  PendingNetworkEvent pending; // Process the existing bounded event queue on its control owner.
  for (size_t i = 0; i < NETWORK_EVENT_CAPACITY && xQueueReceive(networkEventQueue, &pending, 0) == pdTRUE; ++i) { // Keep event latency independent of wired maintenance.
    networkChanged = true; // Recheck the route even if the reported address still looks valid.
    if (pending.id==ARDUINO_EVENT_WIFI_STA_GOT_IP) memcpy(stationLeaseDns,pending.dns,sizeof(stationLeaseDns)); // Install only resolvers captured with this lease.
    applyNetworkEvent(pending.id, pending.reason);
  }
  static uint32_t handledDrops = 0;
  portENTER_CRITICAL(&hotspotRadioEventsMux);
  const uint32_t drops = networkEventsDropped;
  portEXIT_CRITICAL(&hotspotRadioEventsMux);
  if (handledDrops != drops) {
    networkChanged = true; // Resample both interfaces when event delivery was incomplete.
    handledDrops = drops;
    wifiOnline = !wifiStationPaused() && WiFi.status() == WL_CONNECTED && uint32_t(WiFi.localIP());
    if (!wifiOnline && !wifiStationPaused() && !nextWifiRetryMs) nextWifiRetryMs = millis() + wifiRetryDelayMs();
  }
  const bool addressed = ethernetStarted && ETH.linkUp() && ETH.hasIP(); // Detect link or address loss each pass, including missed events.
  if (networkChanged || !addressed || !wiredRouteCurrent(millis())) { // Keep idle passes out of repeated address, gateway and route lookups.
    ethernetOnline = addressed && uint32_t(ETH.localIP()); // Confirm the current local address on any change or scheduled refresh.
    serviceEthernetProfileTrial(); // Preserve wired edits and rollback before choosing the radio role.
    WifiProfileJournal::service(millis()); // Load or verify the stored radio profile before selecting a mode.
    serviceWifiHotspot(millis()); // Keep the recovery hotspot and its channel survey responsive.
    serviceEthernetGatewayProbe(millis()); // Establish gateway reachability before idling the station.
    serviceWifiStation(millis()); // Resume the saved Wi-Fi connection in the same pass after wired loss.
    selectPreferredNetworkInterface(); // Apply the route after both interfaces have had their turn.
    serviceHotspotSharing(millis()); // Maintain the selected resolver and forward only for an active hotspot.
    serviceHotspotModeTrial(millis()); // Honor any scheduled mode confirmation or rollback.
  } // Leave SD recovery, discovery and clock corrections independent of routing.
  if (!sdCardOnline && static_cast<int32_t>(millis() - nextSdRetryMs) >= 0 && historyStorageMutex && xSemaphoreTakeRecursive(historyStorageMutex, 0)==pdTRUE) { // Retry the mount only when storage is free, and continue network service while a reader finishes.
    sdCardOnline = mountMicroSd(false); // Retry mounting without repeating a destructive format attempt.
    nextSdRetryMs = millis() + SD_RETRY_MS;
    if (sdCardOnline) {
      recoverMountedLogArchiveSequence(); // Read the retained global archive high-water before card logging can rotate a segment.
      sdCardBytes = SD_MMC.cardSize(); // Cache physical size on successful mount.
      logEvent("info", "storage", "microSD mounted on SDMMC retry");
    }
    xSemaphoreGiveRecursive(historyStorageMutex); // Publish the completed mount and archive inventory before admitting another reader.
  } // Mounted capacity is stable and current volume use is read on demand by storage diagnostics.
  serviceMdnsResponder(); // Keep hostname discovery on the same measured network path as the HTTP listener.
  if (networkTimePending.exchange(false, std::memory_order_acq_rel)) { // Accept later corrections even when the retained clock was valid at boot.
    const time_t now = time(nullptr); // Read current UTC after the SDK has applied the reply.
    if (now >= 1700000000 && now < 4102444800LL) { // The retained RTC supports calendar years through 2099.
      applyControllerTime(static_cast<uint32_t>(now), "Network time"); // Replace the previous wall-clock anchor.
      networkTimeSeen = true; // Record a confirmed network exchange on this boot.
      const bool stored = rtcWriteEpoch(static_cast<uint32_t>(now)); // Update the retained clock on its normal I2C owner.
      logEvent(stored ? "info" : "warning", "clock", stored ? "Network time applied and saved to the clock" : "Network time applied; retained clock write failed"); // Surface either hardware result.
    } // Ignore implausible replies.
  }
}

void applyControllerTime(uint32_t epoch, const char *source) { // Callers validate the UTC source before installing it.
  portENTER_CRITICAL(&clockAnchorMux); // Publish the epoch and its monotonic anchor as one pair.
  epochAtSync = epoch; monotonicAtSyncUs = esp_timer_get_time(); // Use the time of application as the elapsed-time origin.
  clockSynchronized = true; controllerClockSource = source; // Preserve validity and the source of the current anchor.
  portEXIT_CRITICAL(&clockAnchorMux); // Release before event logging or physical RTC I/O.
}

uint32_t systemEpoch() { // Obtain consistent wall time even when called by another producer.
  portENTER_CRITICAL(&clockAnchorMux); // Prevent an epoch and timer origin from different synchronizations.
  const uint32_t epoch = clockSynchronized ? epochAtSync + static_cast<uint32_t>((esp_timer_get_time() - monotonicAtSyncUs) / 1000000LL) : 0; // Use elapsed seconds from the 64-bit timer.
  portEXIT_CRITICAL(&clockAnchorMux); // Keep this critical section independent of storage and networking.
  return epoch; // Zero denotes an unavailable clock.
}

String isoTimestamp(uint32_t epoch) {
  if (!epoch) return String("boot+") + String(millis() / 1000UL) + "s";
  time_t raw = epoch; struct tm value; gmtime_r(&raw, &value);
  char output[24]; strftime(output, sizeof(output), "%Y-%m-%dT%H:%M:%SZ", &value);
  return output;
}
